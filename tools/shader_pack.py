"""Container checks for committed shader resources; full artifact decoding lives in RadRay."""
import hashlib
import json
import re
import struct
import zlib

RESOURCE_PATH = 'assets/raynium/shaderpacks/default.rnsp'
INPUT_INDEX_PATH = 'assets/raynium/shaderpacks/vanilla-inputs.json'
LEGACY_RESOURCE_PATHS = (RESOURCE_PATH, 'assets/raynium/shaderpacks/default.json', 'assets/raynium/shaderpacks/terrain-programs.json')
SRP_DEFAULT_PATH = 'assets/raynium/raynium/shaders/default.rnsp'
PER_VIEW_PATH = 'assets/raynium/raynium/shaders/common/per_view.hlsli'
SRP_PROGRAMS_PATH = 'assets/raynium/shaderpacks/srp-programs.json'
TERRAIN_PROGRAMS = ('terrain', 'terrain_cutout', 'terrain_translucent', 'terrain_oit_bounds',
                    'terrain_oit_transmittance', 'terrain_oit_accumulate')
PROGRAMS = TERRAIN_PROGRAMS + ('output',)
HEADER = struct.Struct('<6I')
RECORD = struct.Struct('<64s4I16s')


def verify_shader_pack(data):
    def require(condition, message):
        if not condition:
            raise ValueError('Invalid shader pack: ' + message)

    require(HEADER.size <= len(data) <= 64 << 20, 'size')
    magic, version, size, count, directory, reserved = HEADER.unpack_from(data)
    require(magic == 0x50534e52 and version == 1 and size == len(data)
            and directory == HEADER.size and reserved == 0 and 0 < count <= 4096, 'header/version')
    end = directory + count * RECORD.size
    require(end <= len(data), 'truncated directory')
    keys, ranges = set(), []
    for index in range(count):
        raw_name, target, offset, length, checksum, identity = RECORD.unpack_from(data, directory + index * RECORD.size)
        name, separator, padding = raw_name.partition(b'\0')
        require(separator and not any(padding) and re.fullmatch(rb'[a-z0-9_./-]+', name), 'program name')
        require(target in (0, 1) and (name, target) not in keys, 'target/duplicate entry')
        keys.add((name, target))
        require(offset >= end and offset % 8 == 0 and length >= 152 and offset + length <= len(data), 'artifact range')
        ranges.append((offset, offset + length))
        artifact = data[offset:offset + length]
        require(zlib.crc32(artifact) == checksum, 'artifact checksum')
        artifact_magic, schema, header_size, artifact_size, artifact_target = struct.unpack_from('<IHHIB', artifact)
        require(artifact_magic == 0x59524452 and schema == 10 and header_size == 152
                and artifact_size == length and artifact_target == target, 'artifact envelope')
        require(artifact[136:152] == identity, 'artifact identity')
        for section in range(16, 80, 8):
            start, extent = struct.unpack_from('<II', artifact, section)
            require(start + extent <= length and (not extent or start >= header_size), 'artifact section range')
    ranges.sort()
    require(all(a[1] <= b[0] for a, b in zip(ranges, ranges[1:])), 'overlapping artifacts')
    require({(name.encode('ascii'), target) for name in PROGRAMS for target in (0, 1)} <= keys, 'missing required program/backend')
    return keys


def program_key(sources, identity):
    stages = [hashlib.sha256(sources[stage].encode('utf-8')).hexdigest() for stage in ('VERTEX', 'FRAGMENT')]
    defines = {**dict.fromkeys(identity['defineFlags'], ''), **identity['defineValues']}
    fields = stages + [field for pair in sorted(defines.items()) for field in pair]
    return 'p_' + hashlib.sha256(chr(0).join(fields).encode('utf-8')).hexdigest()


def verify_vanilla_inputs(data, srp_programs):
    index = json.loads(data)
    fields, files, variants = index['fields'], index['files'], index['variants']
    if not fields or fields != sorted(set(fields)) or not all(re.fullmatch(r'[A-Z][A-Z0-9_]*', name) for name in fields):
        raise ValueError('Invalid vanilla pipeline field list')
    if not files or not index['chains'] or not all(re.fullmatch(r'[0-9a-f]{64}', digest)
                                                  for digest in (*files.values(), *index['chains'].values())):
        raise ValueError('Invalid vanilla shader source digests')
    known = {record['program'] for record in variants.values()}
    if not known or json.loads(srp_programs).keys() != known:
        raise ValueError('Vanilla SRP program coverage differs from the source index')
    for signature, record in variants.items():
        if not re.fullmatch(r'p_[0-9a-f]{64}', signature) or record['includes'] != sorted(set(record['includes'])):
            raise ValueError(f'Invalid vanilla input signature or include list: {signature}')
        for name in record['includes']:
            namespace, path = name.split(':', 1)
            if f'{namespace}:shaders/include/{path}' not in files:
                raise ValueError(f'Missing vanilla include digest: {name}')


def verify_srp_default(data, catalog):
    from srp_shader_pack import family_interfaces, read_pack
    from vanilla_srp import program_interface, spirv_images
    pack = read_pack(data)
    image_types = {}
    stage_images = {}
    interfaces = []
    for family in pack.families:
        slots = {}
        variants = family_interfaces(family, slots)
        interfaces.append(({name: (i, lanes) for i, (name, lanes) in enumerate(variants)}, slots))
    image_formats = {('sampler2D', None): (1, 0), ('samplerCube', None): (3, 0),
                     ('samplerBuffer', 'R8_SINT'): (5, 29), ('samplerBuffer', 'R32_SINT'): (5, 24)}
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
    if ('raynium:immediate', 0) not in shaders.get('raynium:output', {}):
        raise ValueError('Missing raynium:output immediate pass')
    world_shaders = {'raynium:entity_shadow': 'shadow', 'raynium:particle': 'particle', 'raynium:entity': 'entity'}
    world_modes = {name: set() for name in world_shaders}
    mapped_variants = set()
    immediate = {
        'raynium:gui': {'TEXTURE=SOLID', 'TEXTURE=SAMPLED'},
        'raynium:animate_sprite': {'ANIMATION=BLIT', 'ANIMATION=INTERPOLATE'},
        'raynium:lightmap': {'Default'},
        'raynium:panorama': {'Default'},
        'raynium:oit_fullscreen': {f'OPERATION={name}' for name in ('BLIT_COLOR', 'BLIT_DEPTH', 'INTEGRATE_DEPTH', 'CULL_BOUNDS', 'COMPOSITE')},
        'raynium:post_effect': {f'EFFECT={name}' for name in ('BITS', 'BLIT', 'BOX_BLUR', 'COLOR_CONVOLVE', 'OUTLINE_BLUR', 'SOBEL', 'INVERT', 'SPIDERCLIP')},
    }
    mapped_immediate = {shader: set() for shader in immediate}
    draw_bases = {name for name, tags, _ in pack.shaders if dict(tags).get('raynium:draw_bases') == 'd3d12'}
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
            reflected = program_interface(item['program'], lanes, attributes, material['shader'] in draw_bases, item['resources'])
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
        if shader in immediate and mode == 'raynium:immediate' and mask == 0:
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
        if modes != {'raynium:vanilla_forward', 'raynium:oit_bounds', 'raynium:oit_transmittance', 'raynium:oit_accumulate'}:
            raise ValueError(f'Missing {shader} stage or instanced companion')
    phases = {(mode, 0) for mode in ('raynium:vanilla_forward', 'raynium:oit_bounds', 'raynium:oit_transmittance', 'raynium:oit_accumulate')}
    for shader in ('raynium:text', 'raynium:item', 'raynium:block', 'raynium:primitive', 'raynium:sky_environment',
                   'raynium:clouds', 'raynium:strokes', 'raynium:terrain'):
        expected = phases | {('raynium:immediate', 0)} if shader == 'raynium:text' else phases
        if shader == 'raynium:terrain':
            expected = expected | {(mode, 1) for mode, _ in phases}
        if set(shaders.get(shader, {})) != expected:
            raise ValueError(f'Incomplete vanilla pass coverage for {shader}')
    for shader, passes in shaders.items():
        if shader == 'raynium:output':
            continue
        for (mode, mask), family in passes.items():
            if shader == 'raynium:terrain' and mask == 1:
                resident = dict(family_interfaces(pack.families[family]))
                expected = {'SURFACE=SOLID', 'SURFACE=CUTOUT', 'SURFACE=TRANSLUCENT'} if mode == 'raynium:vanilla_forward' else {'Default'}
                if set(resident) != expected:
                    raise ValueError(f'Missing resident terrain variant in {mode}')
                for lanes in resident.values():
                    for stages, inputs, bindings, pushes in lanes:
                        names = {name: (kind, group) for name, kind, group, _ in bindings}
                        required = {'Frame': (0, 0), 'Atlas': (7, 2), 'AtlasSampler': (9, 2)}
                        shaded = mode in ('raynium:vanilla_forward', 'raynium:oit_accumulate')
                        if shaded:
                            required.update(Lightmap=(7, 2), LightSampler=(9, 2))
                        if mode in ('raynium:oit_transmittance', 'raynium:oit_accumulate'):
                            required['DepthBounds'] = (7, 1)
                        if mode == 'raynium:oit_accumulate':
                            required.update(Coeff0=(7, 1), Coeff1=(7, 1))
                        if stages != 3 or pushes or len(inputs) != (6 if shaded else 4) or names != required:
                            raise ValueError(f'Invalid resident terrain interface in {mode}')
                continue
            for variant, _ in family_interfaces(pack.families[family]):
                if (shader, mode, mask, variant) not in mapped_variants:
                    raise ValueError(f'Unmapped vanilla variant {shader} / {mode} / {variant}')


def verify_output_pack(data):
    from srp_shader_pack import read_pack
    pack = read_pack(data)
    for name, _, passes in pack.shaders:
        if name == 'raynium:output' and any(mode == 'raynium:immediate' and mask == 0 for mode, _, _, mask in passes):
            return
    raise ValueError('Missing raynium:output immediate pass')


if __name__ == '__main__':
    import argparse
    from pathlib import Path
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('pack', type=Path, nargs='?', help='Optional v1 compatibility fixture')
    parser.add_argument('--srp-output', type=Path)
    parser.add_argument('--srp-programs', type=Path)
    parser.add_argument('--vanilla-inputs', type=Path)
    args = parser.parse_args()
    if not (args.pack or args.srp_output):
        parser.error('supply a v1 pack or --srp-output')
    if args.pack:
        verify_shader_pack(args.pack.read_bytes())
    if args.vanilla_inputs:
        if not args.srp_programs:
            parser.error('--vanilla-inputs requires --srp-programs')
        verify_vanilla_inputs(args.vanilla_inputs.read_bytes(), args.srp_programs.read_bytes())
    if args.srp_output:
        if args.srp_programs:
            verify_srp_default(args.srp_output.read_bytes(), args.srp_programs.read_bytes())
        else:
            verify_output_pack(args.srp_output.read_bytes())
    print('Shader pack container and required terrain/output artifacts OK')
