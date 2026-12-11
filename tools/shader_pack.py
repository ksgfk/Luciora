"""Build and verify Luciora LCSP v2 shader packs."""

import argparse
from contextlib import contextmanager
from dataclasses import dataclass
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile
import zlib


INPUT_INDEX_PATH = 'assets/luciora/shaderpacks/vanilla-inputs.json'
SRP_DEFAULT_PATH = 'assets/luciora/luciora/shaders/default.lcsp'
SRP_BUILD_PATH = 'build/generated/shader-pack/' + SRP_DEFAULT_PATH
COMMON_SHADER_HEADERS = ('per_view', 'lc_target')
SRP_PROGRAMS_PATH = 'assets/luciora/shaderpacks/srp-programs.json'


HEADER = struct.Struct('<4s3IQ2I')
RANGE = struct.Struct('<2I')
SHADER = struct.Struct('<4I')
PASS = struct.Struct('<4IQ')
CODE = struct.Struct('<II16s')
STAGE = struct.Struct('<5I')
U32 = struct.Struct('<I')
TOOLCHAIN = 0x10a0219
LIMIT = 64 << 20


def require(condition, message):
    if not condition:
        raise ValueError('Invalid LCSP v2: ' + message)


def stage_digest(blob):
    import xxhash
    return xxhash.xxh3_128_intdigest(blob).to_bytes(16, 'little')


@dataclass
class ShaderFamilyPack:
    shaders: list  # (id, tag pairs, passes), each pass = (mode, JSON state, family, keyword mask)
    families: list  # WriteShaderFamilyLayoutBinary payloads
    code: list  # (target, stage bytes)
    stages: list  # (family, variant, stage, entry, code index)


class Cursor:
    def __init__(self, data):
        self.data = memoryview(data)
        self.pos = 0

    def __bool__(self):
        return self.pos < len(self.data)

    def take(self, size):
        require(0 <= size <= len(self.data) - self.pos, 'short segment')
        start = self.pos
        self.pos += size
        return self.data[start:self.pos]

    def read(self, record):
        return record.unpack(self.take(record.size))

    def u32(self):
        return self.read(U32)[0]

    def string(self):
        return bytes(self.take(self.u32())).decode('utf-8')

    def flag(self):
        value = self.take(1)[0]
        require(value <= 1, 'layout boolean')
        return bool(value)

    def optional_words(self, count):
        present = self.flag()
        if present:
            self.take(4 * count)
        return present


def family_interfaces(data, vulkan_slots=None):
    """Walk RadRay layout wire v1 in VisitLayoutFields order and resolve each target interface."""
    c = Cursor(data)
    require(c.read(struct.Struct('<3I')) == (0x4C535252, 1, 3), 'family layout header')
    bindings, pushes, declarations = {}, {}, {}
    for _ in range(c.u32()):
        c.string()  # group name
        group = c.u32()
        for _ in range(c.u32()):
            binding_name = c.string()
            ident, kind, count, stages = c.read(struct.Struct('<4I'))
            d3d = c.optional_words(4)
            vk = c.read(struct.Struct('<3I')) if c.flag() else None
            targets = (d3d, vk is not None)
            if vk is not None and vulkan_slots is not None:
                vulkan_slots[group, ident] = vk[:2]
            if c.flag():  # immutable SamplerDescriptor
                c.take(8 * 4)
                c.optional_words(1)
                c.take(4 * 4)
                c.flag()
            c.optional_words(1)  # TypeIndex
            c.u32()  # BufferByteSize
            require(count and any(targets) and (group, ident) not in bindings, 'layout binding')
            bindings[group, ident] = (stages, targets)
            declarations[group, ident] = (binding_name, kind, group, ident)
    for _ in range(c.u32()):
        c.string()
        ident, size, stages = c.read(struct.Struct('<3I'))
        targets = (c.optional_words(2), c.optional_words(1))
        c.optional_words(1)
        require(size and any(targets) and ident not in pushes, 'layout push constant')
        pushes[ident] = (stages, targets, size)
    for _ in range(c.u32()):  # ShaderTypeRecord
        c.string()
        c.optional_words(1)
        c.take(8 * 4)  # kind through matrix stride
        c.optional_words(1)
        c.take(3 * 4)  # scalar kind, rows, columns
        c.flag()
    variants = []
    names = set()
    for _ in range(c.u32()):
        name = c.string()
        require(name and name not in names, 'layout variant name')
        names.add(name)
        lanes = []
        for target in range(2):
            require(c.flag(), 'missing target interface')
            mask = c.u32()
            require(0 < mask <= 7, 'invalid target stages')
            attributes = []
            active = []
            constants = []
            for _ in range(c.u32()):
                semantic_name = c.string()
                semantic, location, component, width = c.read(struct.Struct('<4I'))
                require(mask & 1 and component <= 2 and 1 <= width <= 4, 'vertex input')
                attributes.append((semantic_name, semantic, component, width))
            for table in (bindings, pushes):
                used = set()
                for _ in range(c.u32()):
                    key = c.read(RANGE) if table is bindings else c.u32()
                    require(key not in used and key in table and table[key][0] & mask and table[key][1][target],
                            'inactive or duplicate interface binding')
                    used.add(key)
                    if table is bindings:
                        active.append(declarations[key])
                    else:
                        constants.append((key, pushes[key][2]))
            lanes.append((mask, attributes, active, constants))
        variants.append((name, lanes))
    require(variants and not c, 'empty family or trailing layout bytes')
    return variants


def read_pack(data):
    require(80 <= len(data) <= LIMIT, 'size')
    magic, version, total, crc, toolchain, flags, reserved = HEADER.unpack_from(data)
    require((magic, version, total, toolchain, flags, reserved) == (b'LCSP', 2, len(data), TOOLCHAIN, 0, 0),
            'header or toolchain')
    checksum = zlib.crc32(bytes(4), zlib.crc32(data[:12]))
    require(zlib.crc32(memoryview(data)[16:], checksum) == crc, 'whole-pack CRC32')
    ranges = list(RANGE.iter_unpack(data[32:80]))
    end = 80
    for offset, size in sorted(ranges):
        require(size and end <= offset and offset % 8 == 0 and offset + size <= len(data), 'range or overlap')
        end = offset + size
    strings, shaders, passes, families, code, stages = [Cursor(memoryview(data)[a:a+b]) for a, b in ranges]
    pool = bytes(strings.data)
    require(pool.endswith(bytes(1)), 'unterminated string')
    names = {}
    start = 0
    for value in pool[:-1].split(bytes(1)):
        names[start] = value.decode('utf-8')
        start += len(value) + 1

    def string(offset):
        require(offset in names, 'unknown string')
        return names[offset]

    result = ShaderFamilyPack([], [], [], [])
    expected_stages = set()
    while families:
        length, = families.read(U32)
        layout = bytes(families.take(length))
        for variant, (_, lanes) in enumerate(family_interfaces(layout)):
            for target, (mask, _, _, _) in enumerate(lanes):
                for stage in range(3):
                    if mask & (1 << stage):
                        expected_stages.add((len(result.families), variant, stage, target))
        result.families.append(layout)
    seen_code = set()
    while code:
        target, length, digest = code.read(CODE)
        blob = bytes(code.take(length))
        require(target < 2 and length and stage_digest(blob) == digest, 'stage bytecode')
        require(blob.startswith((b'DXBC', b'\x03\x02\x23\x07')[target]), 'bytecode target')
        require((target, digest) not in seen_code, 'duplicate stage bytecode')
        seen_code.add((target, digest))
        result.code.append((target, blob))
    used_stages = set()
    while stages:
        family, variant, stage, entry, index = stages.read(STAGE)
        require(family < len(result.families) and index < len(result.code) and stage < 3 and string(entry), 'stage binding')
        key = (family, variant, stage, result.code[index][0])
        require(key not in used_stages, 'duplicate stage binding')
        used_stages.add(key)
        result.stages.append((family, variant, stage, string(entry), index))
    require(used_stages == expected_stages, 'stage bindings differ from target interfaces')
    next_pass = 0
    ids = set()
    while shaders:
        ident, first, count, tags = shaders.read(SHADER)
        ident = string(ident)
        require(ident and ident not in ids and first == next_pass and count, 'shader or pass slice')
        ids.add(ident)
        pairs = [tuple(string(off) for off in shaders.read(RANGE)) for _ in range(tags)]
        require(len(dict(pairs)) == len(pairs) and all(k and v for k, v in pairs), 'tags')
        records = []
        for _ in range(count):
            mode, state, family, reserved, mask = passes.read(PASS)
            require(not reserved and family < len(result.families) and string(mode) and isinstance(json.loads(string(state)), dict), 'pass')
            records.append((string(mode), string(state), family, mask))
        require(len({(mode, mask) for mode, _, _, mask in records}) == count, 'duplicate pass light mode and mask')
        next_pass += count
        result.shaders.append((ident, pairs, records))
    require(not passes and result.shaders and result.families and result.stages, 'unused passes or empty pack')
    return result


def write_pack(pack):
    segments = [bytearray() for _ in range(6)]
    strings, shaders, passes, families, code, stages = segments
    offsets = {}

    def intern(name):
        if name not in offsets:
            offsets[name] = len(strings)
            strings.extend(name.encode('utf-8') + bytes(1))
        return offsets[name]

    for ident, tags, records in pack.shaders:
        shaders.extend(SHADER.pack(intern(ident), len(passes) // PASS.size, len(records), len(tags)))
        for key, value in tags:
            shaders.extend(RANGE.pack(intern(key), intern(value)))
        for mode, state, family, mask in records:
            passes.extend(PASS.pack(intern(mode), intern(state), family, 0, mask))
    for layout in pack.families:
        families.extend(U32.pack(len(layout)))
        families.extend(layout)
    unique = {}
    remap = []
    for target, blob in pack.code:
        digest = stage_digest(blob)
        key = (target, digest)
        if key not in unique:
            unique[key] = len(unique), blob
            code.extend(CODE.pack(target, len(blob), digest))
            code.extend(blob)
        index, original = unique[key]
        require(original == blob, 'stage digest collision')
        remap.append(index)
    for family, variant, stage, entry, index in pack.stages:
        stages.extend(STAGE.pack(family, variant, stage, intern(entry), remap[index]))
    result = bytearray(80)
    for i, segment in enumerate(segments):
        result.extend(bytes(-len(result) % 8))
        require(len(result) + len(segment) <= LIMIT, 'size')
        RANGE.pack_into(result, 32 + i * RANGE.size, len(result), len(segment))
        result.extend(segment)
    HEADER.pack_into(result, 0, b'LCSP', 2, len(result), 0, TOOLCHAIN, 0, 0)
    U32.pack_into(result, 12, zlib.crc32(result))
    read_pack(result)
    return bytes(result)


def program_key(sources, identity):
    stages = [hashlib.sha256(sources[stage].encode('utf-8')).hexdigest() for stage in ('VERTEX', 'FRAGMENT')]
    defines = {**dict.fromkeys(identity['defineFlags'], ''), **identity['defineValues']}
    fields = stages + [field for pair in sorted(defines.items()) for field in pair]
    return 'p_' + hashlib.sha256(chr(0).join(fields).encode('utf-8')).hexdigest()


def spirv_images(blob):
    """Resolve the dimension and format of sampled images at their SPIR-V set and binding."""
    if len(blob) < 20 or len(blob) % 4:
        raise ValueError('Invalid SPIR-V module length')
    words = struct.unpack(f'<{len(blob) // 4}I', blob)
    images, pointers, variables, sets, bindings = {}, {}, {}, {}, {}
    position = 5  # SPIR-V module header.
    while position < len(words):
        instruction = words[position]
        length, opcode = instruction >> 16, instruction & 0xffff
        if length == 0 or position + length > len(words):
            raise ValueError('Invalid SPIR-V instruction length')
        if opcode == 25 and length >= 9:  # OpTypeImage
            ident, _, dimension, _, arrayed, multisampled, sampled, fmt = words[position + 1:position + 9]
            images[ident] = dimension, arrayed, multisampled, sampled, fmt
        elif opcode == 32 and length == 4:  # OpTypePointer
            pointers[words[position + 1]] = words[position + 3]
        elif opcode == 59 and length >= 4 and words[position + 3] == 0:  # OpVariable, UniformConstant
            variables[words[position + 2]] = words[position + 1]
        elif opcode == 71 and length == 4:  # OpDecorate
            ident, decoration, value = words[position + 1:position + 4]
            if decoration == 33:
                bindings[ident] = value
            elif decoration == 34:
                sets[ident] = value
        position += length
    return {(sets[var], bindings[var]): images[pointers[ptr]] for var, ptr in variables.items()
            if var in sets and var in bindings and pointers.get(ptr) in images}


def program_interface(variant, lanes, attributes, draw_bases=False, resource_types=None, point_pull=False):
    if point_pull:
        system = {'LcDrawParams': 0, 'LcPointIndices': 3, 'LcPointVertex0': 3}
        filtered = []
        for stages, inputs, bindings, constants in lanes:
            slots = {name: kind for name, kind, group, _ in bindings if group == 3}
            if slots != system or inputs:
                raise ValueError(f'Invalid point pull interface in {variant}')
            filtered.append((stages, inputs, [b for b in bindings if b[2] != 3], constants))
        lanes = filtered
    elif draw_bases:
        stages, inputs, bindings, constants = lanes[0]
        private = [b for b in bindings if b[0] in ('LcDrawBases', 'LcDrawParams')]
        if len(private) != 1 or private[0][1:3] != (0, 3):
            raise ValueError(f'Missing D3D12 draw bases in {variant}')
        lanes = [(stages, inputs, [b for b in bindings if b not in private], constants), lanes[1]]
    signatures = [(stages, sorted(inputs), sorted(bindings), sorted(constants)) for stages, inputs, bindings, constants in lanes]
    if signatures[0] != signatures[1] or signatures[0][0] != 3:
        raise ValueError(f'Incompatible dual-target graphics interface for {variant}')
    _, vertex, bindings, constants = signatures[0]
    if len(constants) > 1:
        raise ValueError(f'Minecraft supplies one push constant block for {variant}')
    inputs, resources = {}, {}
    for semantic, index, component, width in vertex:
        if semantic.upper() != 'TEXCOORD':
            raise ValueError(f'Unknown vertex semantic {semantic}{index} for {variant}')
        try:
            attribute = attributes[index]
        except (KeyError, IndexError) as error:
            raise ValueError(f'Unknown vertex semantic {semantic}{index} for {variant}') from error
        scalar, vector = [('float', 'vec'), ('int', 'ivec'), ('uint', 'uvec')][component]
        inputs[attribute] = {'location': index, 'type': scalar if width == 1 else vector + str(width)}
    samplers = {name: (group, slot) for name, kind, group, slot in bindings if kind == 9}
    for name, kind, group, slot in bindings:
        if kind == 9:
            continue
        sampler_group, sampler = samplers.pop(name + 'State', (group, -1))
        hint = (resource_types or {}).get(name, {})
        resource_type = hint.get('type', {0: 'ubo', 7: 'sampler2D'}.get(kind))
        expected_kind = {'ubo': 0, 'samplerBuffer': 5, 'sampler2D': 7, 'samplerCube': 7}.get(resource_type)
        if expected_kind != kind or sampler_group != group or (kind != 7 and sampler != -1):
            raise ValueError(f'Unsupported vanilla resource {name} in {variant}')
        resources[name] = {'type': resource_type, 'group': group, 'binding': slot, 'sampler': sampler}
        if kind == 5:
            if not hint.get('texelFormat'):
                raise ValueError(f'Missing vanilla texel format for {name}')
            resources[name]['texelFormat'] = hint['texelFormat']
        if 'inputAttachment' in hint:
            resources[name]['inputAttachment'] = hint['inputAttachment']
    if samplers:
        raise ValueError(f'Unpaired sampler in {variant}')
    return {'program': variant, 'inputs': inputs, 'resources': resources, 'pushBytes': constants[0][1] if constants else 0}


def verify_vanilla_inputs(data, srp_programs):
    index = json.loads(data)
    fields, files, variants = index['fields'], index['files'], index['variants']
    if not fields or fields != sorted(set(fields)) or not all(re.fullmatch(r'[A-Z][A-Z0-9_]*', name) for name in fields):
        raise ValueError('Invalid vanilla pipeline field list')
    if not files or not index['chains'] or not all(re.fullmatch(r'[0-9a-f]{64}', digest)
                                                  for digest in (*files.values(), *index['chains'].values())):
        raise ValueError('Invalid vanilla shader source digests')
    known = {record['program'] for record in variants.values()}
    native = json.loads(srp_programs).keys()
    if not known or native != known:
        raise ValueError('Vanilla SRP program coverage differs from the source index')
    for signature, record in variants.items():
        if not re.fullmatch(r'p_[0-9a-f]{64}', signature) or record['includes'] != sorted(set(record['includes'])):
            raise ValueError(f'Invalid vanilla input signature or include list: {signature}')
        for name in record['includes']:
            namespace, path = name.split(':', 1)
            if f'{namespace}:shaders/include/{path}' not in files:
                raise ValueError(f'Missing vanilla include digest: {name}')


LINEAR_WORLD_MASK = 1 << 31


def verify_srp_default(pack, catalog):
    image_types = {}
    stage_images = {}
    interfaces = []
    for family in pack.families:
        slots = {}
        variants = family_interfaces(family, slots)
        interfaces.append(({name: (i, lanes) for i, (name, lanes) in enumerate(variants)}, slots))
    image_formats = {('sampler2D', None): (1, 0), ('samplerCube', None): (3, 0),
                     ('samplerBuffer', 'R8_SINT'): (5, 29), ('samplerBuffer', 'R32_SINT'): (5, 24),
                     ('samplerBuffer', 'RGBA32_UINT'): (5, 30)}
    for family_id, variant_id, _, _, index in pack.stages:
        target, blob = pack.code[index]
        if target != 1:
            continue
        if index not in stage_images:
            stage_images[index] = spirv_images(blob)
        images = image_types.setdefault((family_id, variant_id), {})
        for slot, image in stage_images[index].items():
            if images.setdefault(slot, image) != image:
                raise ValueError('Conflicting SPIR-V image declarations across stages')
    shaders = {name: {(mode, mask): family for mode, _, family, mask in passes} for name, _, passes in pack.shaders}
    if ('luciora:immediate', 0) not in shaders.get('luciora:output', {}):
        raise ValueError('Missing luciora:output immediate pass')
    copy = shaders.get('luciora:urp_scene_color', {})
    if set(copy) != {('luciora:immediate', 0)}:
        raise ValueError('Missing URP SceneColor transfer pass')
    world_shaders = {'luciora:entity_shadow': 'shadow', 'luciora:particle': 'particle', 'luciora:entity': 'entity'}
    world_modes = {name: set() for name in world_shaders}
    mapped_variants = set()
    immediate = {
        'luciora:gui': {'TEXTURE=SOLID', 'TEXTURE=SAMPLED'},
        'luciora:animate_sprite': {'ANIMATION=BLIT', 'ANIMATION=INTERPOLATE'},
        'luciora:lightmap': {'Default'},
        'luciora:panorama': {'Default'},
        'luciora:oit_fullscreen': {f'OPERATION={name}' for name in ('BLIT_COLOR', 'BLIT_SCREEN', 'INTEGRATE_DEPTH', 'CULL_BOUNDS', 'COMPOSITE')},
        'luciora:post_effect': {f'EFFECT={name}' for name in ('BITS', 'BLIT', 'BOX_BLUR', 'COLOR_CONVOLVE', 'OUTLINE_BLUR', 'SOBEL', 'INVERT', 'SPIDERCLIP')},
    }
    mapped_immediate = {shader: set() for shader in immediate}
    point_variants = {name: dict(tags).get('luciora:point_variant') for name, tags, _ in pack.shaders}
    draw_bases = {name for name, tags, _ in pack.shaders if dict(tags).get('luciora:draw_bases') == 'd3d12'}
    for key, program in json.loads(catalog).items():
        if not re.fullmatch(r'p_[a-f0-9]{64}', key):
            raise ValueError('Invalid vanilla SRP source key')
        material = program['material']
        mode, mask = material['mode'], material['mask']
        family_id = shaders[material['shader']][mode, mask]
        variants, slots = interfaces[family_id]
        for item in [program] + ([program['instanced']] if 'instanced' in program else []):
            mapped_variants.add((material['shader'], mode, mask, item['program']))
            attributes = {v['location']: k for k, v in item['inputs'].items()}
            variant_id, lanes = variants[item['program']]
            reflected = program_interface(item['program'], lanes, attributes, material['shader'] in draw_bases, item['resources'],
                                          item['program'] == point_variants[material['shader']])
            if any(item[k] != v for k, v in reflected.items()):
                raise ValueError('Vanilla SRP program differs from the reflected variant')
            images = image_types[family_id, variant_id]
            for name, resource in item['resources'].items():
                if resource['type'] == 'ubo':
                    continue
                expected = image_formats.get((resource['type'], resource.get('texelFormat')))
                image = images.get(slots.get((resource['group'], resource['binding'])))
                if not expected or image != (expected[0], 0, 0, 1, expected[1]):
                    raise ValueError(f'SRP resource {name} differs from its SPIR-V image declaration')
        shader = material['shader']
        if shader in immediate and mode == 'luciora:immediate' and mask == 0:
            mapped_immediate[shader].add(program['program'])
        if shader in world_shaders:
            companion = program.get('instanced', {})
            if companion.get('mode') != world_shaders[shader] or companion['program'] != program['program'].replace('GEOMETRY=IMMEDIATE', 'GEOMETRY=INSTANCED'):
                raise ValueError(f'Mismatched instanced geometry for {shader} / {mode}')
            world_modes[shader].add(mode)
    for shader, variants in immediate.items():
        if mapped_immediate[shader] != variants:
            raise ValueError(f'Incomplete vanilla program mapping for {shader}')
    for shader, modes in world_modes.items():
        if modes != {'luciora:vanilla_forward', 'luciora:oit_bounds', 'luciora:oit_transmittance', 'luciora:oit_accumulate'}:
            raise ValueError(f'Missing {shader} stage or instanced companion')
    phases = {(mode, 0) for mode in ('luciora:vanilla_forward', 'luciora:oit_bounds', 'luciora:oit_transmittance', 'luciora:oit_accumulate')}
    for shader in ('luciora:text', 'luciora:item', 'luciora:block', 'luciora:primitive', 'luciora:sky_environment',
                   'luciora:clouds', 'luciora:strokes', 'luciora:terrain'):
        expected = phases | {('luciora:immediate', 0)} if shader == 'luciora:text' else phases
        if shader == 'luciora:terrain':
            expected = {(mode, 1) for mode, _ in phases}
        expected |= {(mode, mask | LINEAR_WORLD_MASK) for mode, mask in expected
                     if mode in ('luciora:vanilla_forward', 'luciora:oit_accumulate')}
        if set(shaders.get(shader, {})) != expected:
            raise ValueError(f'Incomplete vanilla pass coverage for {shader}')
    for shader, passes in shaders.items():
        if shader in ('luciora:output', 'luciora:urp_scene_color'):
            continue
        for (mode, mask), family in passes.items():
            if mask & LINEAR_WORLD_MASK:
                base = passes[mode, mask ^ LINEAR_WORLD_MASK]
                if dict(family_interfaces(pack.families[family])).keys() != dict(family_interfaces(pack.families[base])).keys():
                    raise ValueError(f'Incomplete linear world variants in {shader} / {mode}')
                continue
            if shader == 'luciora:packed_terrain' and mask == 1:
                immediate_family = passes[mode, 0]
                expected = {','.join(k for k in v.split(',') if not k.startswith('SOURCE=')) for v, _ in family_interfaces(pack.families[immediate_family]) if 'SOURCE=MULTIDRAW' in v}
                if expected != {v for v, _ in family_interfaces(pack.families[family])}:
                    raise ValueError(f'Incomplete packed resident terrain variants in {mode}')
                continue
            if shader == 'luciora:terrain' and mask == 1:
                resident = dict(family_interfaces(pack.families[family]))
                expected = {'SURFACE=SOLID', 'SURFACE=CUTOUT', 'SURFACE=TRANSLUCENT'} if mode == 'luciora:vanilla_forward' else {'Default'}
                if set(resident) != expected:
                    raise ValueError(f'Missing resident terrain variant in {mode}')
                for lanes in resident.values():
                    for stages, inputs, bindings, pushes in lanes:
                        names = {name: (kind, group) for name, kind, group, _ in bindings}
                        required = {'Frame': (0, 0), 'Atlas': (7, 2), 'AtlasSampler': (9, 2)}
                        shaded = mode in ('luciora:vanilla_forward', 'luciora:oit_accumulate')
                        if shaded:
                            required.update(Lightmap=(7, 2), LightSampler=(9, 2))
                        if mode in ('luciora:oit_transmittance', 'luciora:oit_accumulate'):
                            required['DepthBounds'] = (7, 1)
                        if mode == 'luciora:oit_accumulate':
                            required.update(Coeff0=(7, 1), Coeff1=(7, 1))
                        if stages != 3 or pushes or len(inputs) != (6 if shaded else 4) or names != required:
                            raise ValueError(f'Invalid resident terrain interface in {mode}')
                continue
            for variant, _ in family_interfaces(pack.families[family]):
                if (shader, mode, mask, variant) not in mapped_variants:
                    raise ValueError(f'Unmapped vanilla variant {shader} / {mode} / {variant}')


def verify_output_pack(pack):
    for name, _, passes in pack.shaders:
        if name == 'luciora:output' and any(mode == 'luciora:immediate' and mask == 0 for mode, _, _, mask in passes):
            return
    raise ValueError('Missing luciora:output immediate pass')


def compile_descriptors(tool, root, radray, descriptors, output, env, shader_root=None):
    from native import run

    shader_root = shader_root or root / 'native/shaders'
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='.shader-pack-', dir=output.parent) as directory:
        temporary = Path(directory) / 'pack.tmp'
        command = [tool, '--root', shader_root, '--include', shader_root,
                   '--include', radray / 'shaderlib', '--output', temporary]
        for descriptor in descriptors:
            command.extend(['--descriptor', descriptor.resolve()])
        run(list(map(str, command)), root, env)
        pack = read_pack(temporary.read_bytes())
        os.replace(temporary, output)
    return pack


@contextmanager
def build_default_pack(tool, root, radray, env, output):
    """Publish the compiled pack once the caller has accepted its catalogs."""
    descriptors = sorted((root / 'native/shaders').rglob('*.shader.json'))
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='.srp-', dir=output.parent) as directory:
        # Resource reload matches .lcsp files recursively under the generated asset directory.
        binary = Path(directory) / 'pack.tmp'
        compiled = []
        for path in descriptors:
            definition = json.loads(path.read_text(encoding='utf-8'))
            passes = definition['passes']
            companions = [dict(entry, linearWorld=True, keywordMask=entry.get('keywordMask', 0) | LINEAR_WORLD_MASK)
                          for entry in passes if entry['lightMode'] in ('luciora:vanilla_forward', 'luciora:oit_accumulate')]
            if companions:
                passes.extend(companions)
                path = Path(directory) / f'{len(compiled)}.shader.json'
                path.write_text(json.dumps(definition), encoding='utf-8')
            compiled.append(path)
        pack = compile_descriptors(tool, root, radray, compiled, binary, env)
        yield pack, descriptors
        os.replace(binary, output)
    print(f'SRP shader pack ready: {output}')


def verify_default_catalogs(pack, origins, catalog):
    try:
        verify_vanilla_inputs(origins, catalog)
        verify_srp_default(pack, catalog)
    except (KeyError, ValueError) as failure:
        raise ValueError(f'Shader pack and program catalog validation failed: {failure}. '
                         'Run exportVanillaPipelines and tools/update_shader_catalog.py to refresh catalogs.') from failure


def build_shader_tool(root, radray, toolchain, parallel, clean):
    from host_platform import HOST, dxc_environment, dxc_root, native_environment, run

    if parallel < 1:
        raise ValueError('--parallel must be positive')
    sdk = dxc_root(root, radray)
    if not (sdk / HOST.library_dir / HOST.compiler_library_name).is_file():
        raise RuntimeError('Restore the pinned RadRay DXC SDK explicitly: python external/RadRay/tools/fetch_sdks.py restore --only radray_dxc')
    env = dxc_environment(sdk, native_environment(toolchain))
    binary = root / 'build/shader-tools' / HOST.triplet(toolchain, 'Release') / 'Release'
    run(['cmake', '--preset', HOST.preset(toolchain, 'Release'), '-B', str(binary), *(['--fresh'] if clean else []),
         '-DRADRAY_SOURCE_DIR=' + str(radray), '-DRADRAY_DXC_ROOT=' + str(sdk),
         '-DLUCIORA_BUILD_SHADER_TOOLS=ON', '-DLUCIORA_ENABLE_PROFILER=OFF'], root / 'native', env)
    run(['cmake', '--build', str(binary), '--target', 'luciora_shader_pack', '--parallel', str(parallel),
         *(['--clean-first'] if clean else [])], root, env)
    return binary / 'bin' / HOST.executable_name('luciora_shader_pack'), env


def build_pack(root, args):
    radray = args.radray_source.resolve()
    tool, env = build_shader_tool(root, radray, args.toolchain, args.parallel, args.clean)
    output = args.output.resolve() if args.output else root / SRP_BUILD_PATH
    if args.descriptor:
        shader_root = args.shader_root.resolve() if args.shader_root else None
        compile_descriptors(tool, root, radray, args.descriptor, output, env, shader_root)
        return

    resources = root / 'src/client/resources'
    with build_default_pack(tool, root, radray, env, output) as (pack, _):
        verify_default_catalogs(pack, (resources / INPUT_INDEX_PATH).read_bytes(),
                                (resources / SRP_PROGRAMS_PATH).read_bytes())


def verify_pack_file(root, args):
    output = args.srp_output or root / SRP_BUILD_PATH
    catalog = args.srp_programs
    origins = args.vanilla_inputs
    if args.srp_output is None:
        catalog = catalog or root / 'src/client/resources' / SRP_PROGRAMS_PATH
        origins = origins or root / 'src/client/resources' / INPUT_INDEX_PATH

    pack = read_pack(output.read_bytes())
    if catalog:
        programs = catalog.read_bytes()
        if origins:
            verify_vanilla_inputs(origins.read_bytes(), programs)
        verify_srp_default(pack, programs)
    else:
        verify_output_pack(pack)
    print('Shader pack container and required terrain/output artifacts OK')


def add_build_arguments(parser, root):
    from host_platform import add_toolchain_option

    parser.add_argument('--radray-source', type=Path, default=root / 'external/RadRay')
    parser.add_argument('--parallel', type=int, default=8)
    add_toolchain_option(parser)
    parser.add_argument('--clean', action='store_true', help='Reconfigure and rebuild the offline tool from scratch')
    parser.add_argument('--output', type=Path)


def main():
    root = Path(__file__).resolve().parent.parent
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest='command', required=True)
    build = commands.add_parser('build', help='Compile the default pack or selected descriptors')
    add_build_arguments(build, root)
    build.add_argument('--descriptor', action='append', type=Path, help='Compile .shader.json descriptors into one v2 pack')
    build.add_argument('--shader-root', type=Path, help='Source and include root for --descriptor')

    verify = commands.add_parser('verify', help='Validate the default pack or an explicitly supplied pack')
    verify.add_argument('--srp-output', type=Path)
    verify.add_argument('--srp-programs', type=Path)
    verify.add_argument('--vanilla-inputs', type=Path)

    args = parser.parse_args()
    if args.command == 'verify':
        if args.srp_output and args.vanilla_inputs and not args.srp_programs:
            verify.error('--vanilla-inputs requires --srp-programs with an explicit --srp-output')
        verify_pack_file(root, args)
        return

    if args.descriptor and args.output is None:
        build.error('--descriptor requires --output')
    if args.shader_root and not args.descriptor:
        build.error('--shader-root requires --descriptor')
    build_pack(root, args)


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, KeyError, RuntimeError, subprocess.CalledProcessError) as failure:
        print(f'error: {failure}', file=sys.stderr)
        sys.exit(1)
