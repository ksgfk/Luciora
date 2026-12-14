"""Build and verify Luciora LCSP v3 shader packs."""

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


INPUT_INDEX_PATH = 'assets/luciora/shaderpacks/vanilla-inputs.json'
SRP_DEFAULT_PATH = 'assets/luciora/luciora/shaders/default.lcsp'
SRP_BUILD_PATH = 'build/generated/shader-pack/' + SRP_DEFAULT_PATH
COMMON_SHADER_HEADERS = ('per_view', 'lc_target')
SRP_PROGRAMS_PATH = 'assets/luciora/shaderpacks/srp-programs.json'
LIMIT = 64 << 20


@dataclass
class ShaderFamilyPack:
    shaders: list
    families: list
    code: list
    stages: list
    data: bytes
    toolchain: int
    pairs: dict


def reflection_tool():
    from host_platform import HOST
    if tool := os.environ.get('LUCIORA_SHADER_PACK_TOOL'):
        return Path(tool)
    root = Path(__file__).resolve().parents[1] / 'build/shader-tools'
    for compiler in HOST.toolchains:
        exe = root / HOST.triplet(compiler, 'Release') / 'Release/bin' / HOST.executable_name('luciora_shader_pack')
        if exe.is_file():
            return exe
    raise FileNotFoundError('Build luciora_shader_pack first or set LUCIORA_SHADER_PACK_TOOL')


def reflected_variants(family, vulkan_slots=None):
    layout = family['SharedLayout']
    bindings = {}
    kinds = ('CBuffer', 'StructuredBuffer', 'RWStructuredBuffer', 'RawBuffer', 'RWRawBuffer',
             'TypedBuffer', 'RWTypedBuffer', 'Texture', 'RWTexture', 'Sampler', 'InputAttachment')
    for group in layout['Groups']:
        for item in group['Bindings']:
            b = item['Binding']
            key = (group['GroupSlot'], b['BindingId'])
            bindings[key] = (item['Name'], kinds.index(b['Kind']), *key)
            if vulkan_slots is not None and (vk := b.get('Vulkan')):
                vulkan_slots[key] = (vk['Set'], vk['Binding'])
    pushes = {p['Push']['PushId']: p['Push']['Size'] for p in layout['PushConstants']}
    components = ('Float', 'Sint', 'Uint')
    for variant in family['Variants']:
        lanes = []
        for target in ('DXIL', 'SPIRV'):
            if not variant.get(target):
                continue
            lane = variant[target]
            inputs = [(v['Semantic'], v['SemanticIndex'], components.index(v['ComponentKind']), v['ComponentCount'])
                      for v in lane['VertexInputs']]
            active = [bindings[b['GroupSlot'], b['BindingId']] for b in lane['ActiveBindings']]
            constants = [(i, pushes[i]) for i in lane['ActivePushConstants']]
            lanes.append((lane['Stages'], inputs, active, constants))
        yield variant['Name'], lanes


def read_pack(data, tool=None):
    with tempfile.TemporaryDirectory() as folder:
        path = Path(folder) / 'input.lcsp'
        path.write_bytes(data)
        result = subprocess.run([tool or reflection_tool(), '--inspect-json', path], capture_output=True, timeout=90)
        if result.returncode:
            raise ValueError('Invalid LCSP: ' + (result.stderr or result.stdout).decode(errors='replace')[-1000:])
        doc = json.loads(result.stdout)
    shaders = [(s['id'], s['tags'], [(p['lightMode'], p['state'], p['family'], p['keywordMask']) for p in s['passes']])
               for s in doc['shaders']]
    code = [(entry['target'], data[entry['offset']:entry['offset'] + entry['size']]) for entry in doc['bytecode']]
    pairs = {p['family']: p['pixelLocalFamily'] for s in doc['shaders'] for p in s['passes'] if p['hasPixelLocalFamily']}
    return ShaderFamilyPack(shaders, [f['Data'] for f in doc['families']], code, doc['stages'], data, doc['toolchain'], pairs)


def write_pack(pack):
    with tempfile.TemporaryDirectory() as folder:
        src, dst = Path(folder) / 'input.lcsp', Path(folder) / 'result.lcsp'
        src.write_bytes(pack.data)
        subprocess.run([reflection_tool(), '--verify', src, '--output', dst], check=True, timeout=90)
        return dst.read_bytes()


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
        system = {'LcDrawParams': 0, 'LcPointIndices': 5, 'LcPointVertex0': 5}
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


URP_PHASES = {'luciora:urp_unlit': 'luciora:immediate',
              'luciora:urp_forward': 'luciora:vanilla_forward',
              'luciora:urp_oit_bounds': 'luciora:oit_bounds',
              'luciora:urp_oit_transmittance': 'luciora:oit_transmittance',
              'luciora:urp_oit_accumulate': 'luciora:oit_accumulate'}
WEATHER_PHASES = {key.replace('urp_', 'urp_weather_'): base for key, base in URP_PHASES.items() if base != 'luciora:immediate'}


def verify_urp_lighting(lighting, interfaces):
    lighting_modes = {
        'sky', 'ripples', 'ggx_energy', 'transmittance', 'multi_scattering', 'sky_view', 'end_nebula', 'aerial',
        'cloud_volume', 'cloud_extinction', 'sky_probe', 'prefilter_sky', 'shadow_caster', 'shadow_transmission',
        'hi_z', 'occluders', 'occlusion', 'cluster_clear', 'cluster_build', 'local_lighting', 'froxel_light',
        'froxel_integrate', 'reflections', 'scattering', 'integrate_light', 'heat', 'lens', 'motes', 'motion_motes',
        'bubbles', 'motion_bubbles', 'temporal', 'taau', 'rcas', 'motion_snapshot', 'opaque_snapshot', 'diagnostic',
        'histogram', 'exposure', 'bloom_down', 'bloom_up',
    }
    expected = {(f'luciora:{mode}', 0) for mode in lighting_modes}
    if lighting.keys() != expected:
        missing = sorted(expected - lighting.keys())
        unexpected = sorted(lighting.keys() - expected)
        raise ValueError(f'URP lighting pass mismatch, missing {missing}, unexpected {unexpected}')
    specialized = {
        'shadow_caster': {'STORAGE=PACKED', 'STORAGE=VERTICES'},
        'sky': {'RETURN_PATH=BACKGROUND', 'RETURN_PATH=SUBMERGED'},
        'local_lighting': {'RESOLVE=DIRECT', 'RESOLVE=DIRECT_CONTACT', 'RESOLVE=INDIRECT', 'RESOLVE=INDIRECT_CONTACT'},
        'froxel_light': {'HISTORY=BLEND', 'HISTORY=BLEND_DEPTH', 'HISTORY=RESET', 'HISTORY=RESET_DEPTH'},
        'lens': {'HEAT=OFF', 'HEAT=ON'},
    }
    for (mode, _), family in lighting.items():
        variants, _ = interfaces[family]
        expected = specialized.get(mode.removeprefix('luciora:'), {'Default'})
        if variants.keys() != expected:
            raise ValueError(f'URP variants for {mode} differ by {sorted(variants.keys() ^ expected)}')
        for name, (_, lanes) in variants.items():
            signatures = {(stages, frozenset(bindings), frozenset(pushes)) for stages, _, bindings, pushes in lanes}
            if len(lanes) != 2 or len(signatures) != 1:
                raise ValueError(f'URP DXIL and SPIR-V interfaces disagree for {mode} / {name}')
            if mode in ('luciora:local_lighting', 'luciora:integrate_light'):
                # Resolve the atmospheric path exactly once. A later
                # indirect resolve consumes unattenuated surface radiance.
                names = {b[0] for b in lanes[0][2]}
                path = {'UrpAerialLut', 'UrpFogVolume'}
                deferred = name.startswith('RESOLVE=INDIRECT')
                if (names & path) != (set() if deferred else path):
                    raise ValueError(f'Invalid URP eye path bindings for {mode} / {name}')


def verify_srp_default(pack, catalog):
    image_types = {}
    stage_images = {}
    interfaces = []
    for family in pack.families:
        slots = {}
        variants = reflected_variants(family, slots)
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
    if set(copy) != {('luciora:tonemap', 0), ('luciora:resolve_depth', 0)}:
        raise ValueError('Missing URP SceneColor transfer pass')
    lighting = shaders.get('luciora:urp_lighting', {})
    verify_urp_lighting(lighting, interfaces)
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
        expected = phases | {('luciora:immediate', 0)} if shader == 'luciora:text' else phases.copy()
        if shader == 'luciora:terrain':
            expected = {(mode, 1) for mode, _ in phases}
        expected |= {(urp, mask) for mode, mask in expected for urp, base in URP_PHASES.items() if mode == base}
        if shader == 'luciora:block':
            expected.add(('luciora:urp_shadow', 0))
        if set(shaders.get(shader, {})) != expected:
            raise ValueError(f'Incomplete vanilla pass coverage for {shader}')
    kernels = shaders.get('luciora:world_kernels', {})
    expected = {'luciora:' + name for name in ('blit_depth_bounds', 'oit_depth_bounds_cull', 'oit_composite', 'integrate_depth')}
    if set(kernels) != {(mode, 0) for mode in expected}:
        raise ValueError('Missing built-in world kernels')
    for (mode, _), family in kernels.items():
        if (family in pack.pairs) != (mode != 'luciora:integrate_depth'):
            raise ValueError(f'Incorrect pixel-local world kernel {mode}')
    for shader, passes in shaders.items():
        if shader in ('luciora:output', 'luciora:urp_scene_color', 'luciora:urp_lighting', 'luciora:world_kernels'):
            continue
        linear_phases = URP_PHASES
        if shader == 'luciora:particle':
            linear_phases = URP_PHASES | WEATHER_PHASES
            if any((mode, 0) not in passes for mode in WEATHER_PHASES):
                raise ValueError('Missing URP weather pass')
        for (mode, mask), family in passes.items():
            if shader == 'luciora:gui' and mode in ('luciora:hdr_crosshair_ui', 'luciora:hdr_vignette_ui'):
                variants = dict(reflected_variants(pack.families[family]))
                if 'TEXTURE=SAMPLED' not in variants or mask:
                    raise ValueError(f'Invalid GUI overlay pass {mode}')
                for _, _, bindings, _ in variants['TEXTURE=SAMPLED']:
                    names = {name for name, _, _, _ in bindings}
                    if ('SceneColor' in names) != (mode == 'luciora:hdr_crosshair_ui'):
                        raise ValueError(f'Invalid GUI overlay reference in {mode}')
                continue
            if mode in ('luciora:urp_water_forward', 'luciora:urp_water_bounds') and shader == 'luciora:packed_terrain' and mask in (1, 3):
                source = 'luciora:urp_forward' if mode.endswith('_forward') else 'luciora:urp_oit_bounds'
                variants = reflected_variants(pack.families[passes[source, mask]])
                expected = {v for v, _ in variants if 'SURFACE=WATER' in v or 'SURFACE=TRANSLUCENT' in v}
                if not expected or dict(reflected_variants(pack.families[family])).keys() != expected:
                    raise ValueError(f'Invalid water coverage in {mode}')
                continue
            if mode in ('luciora:urp_geometry', 'luciora:urp_intrinsic') and shader == 'luciora:packed_terrain' and mask in (1, 3):
                base = passes['luciora:urp_forward', mask]
                expected = {v for v, _ in reflected_variants(pack.families[base])
                            if 'SURFACE=SOLID' in v or 'SURFACE=CUTOUT' in v}
                geometry = dict(reflected_variants(pack.families[family]))
                if not expected or geometry.keys() != expected:
                    raise ValueError(f'Incomplete URP geometry variants in {shader} / {mask}')
                for lanes in geometry.values():
                    for _, _, bindings, _ in lanes:
                        if not {'LcPackedTerrain', 'PerView', 'Sampler0'} <= {name for name, _, _, _ in bindings}:
                            raise ValueError('Missing packed URP geometry bindings')
                continue
            if mode == 'luciora:urp_velocity' and shader == 'luciora:entity':
                base = passes['luciora:urp_shadow', mask]
                variants = dict(reflected_variants(pack.families[family]))
                if not variants or variants.keys() != dict(reflected_variants(pack.families[base])).keys():
                    raise ValueError('Incomplete actor motion variants')
                for variant, lanes in variants.items():
                    for _, _, bindings, _ in lanes:
                        parts = 'UrpParts' in {name for name, _, _, _ in bindings}
                        if parts != ('GEOMETRY=INSTANCED' in variant):
                            raise ValueError(f'Invalid pose history binding in {variant}')
                continue
            if mode == 'luciora:urp_shadow' and shader in ('luciora:entity', 'luciora:block'):
                base = passes['luciora:vanilla_forward', mask]
                casters = dict(reflected_variants(pack.families[family]))
                if not casters or not casters.keys() <= dict(reflected_variants(pack.families[base])).keys():
                    raise ValueError(f'Invalid URP shadow caster in {shader}')
                continue
            if mode in linear_phases:
                for variant, lanes in reflected_variants(pack.families[family]):
                    for _, _, bindings, _ in lanes:
                        names = {name for name, _, _, _ in bindings}
                        if {'Projection', 'Fog'} & names or 'PerView' not in names:
                            raise ValueError(f'Expected space0 PerView in {shader} / {mode} / {variant}')
                base = passes[linear_phases[mode], mask]
                if dict(reflected_variants(pack.families[family])).keys() != dict(reflected_variants(pack.families[base])).keys():
                    raise ValueError(f'Incomplete linear world variants in {shader} / {mode}')
                continue
            if shader == 'luciora:packed_terrain' and mask in (2, 3):
                base = passes[mode, mask - 2]
                if dict(reflected_variants(pack.families[family])).keys() != dict(reflected_variants(pack.families[base])).keys():
                    raise ValueError(f'Incomplete extended terrain variants in {mode}')
                continue
            if shader == 'luciora:packed_terrain' and mask == 1:
                immediate_family = passes[mode, 0]
                expected = {','.join(k for k in v.split(',') if not k.startswith('SOURCE=')) for v, _ in reflected_variants(pack.families[immediate_family]) if 'SOURCE=MULTIDRAW' in v}
                if expected != {v for v, _ in reflected_variants(pack.families[family])}:
                    raise ValueError(f'Incomplete packed resident terrain variants in {mode}')
                continue
            if shader == 'luciora:terrain' and mask == 1:
                resident = dict(reflected_variants(pack.families[family]))
                expected = {'SURFACE=SOLID', 'SURFACE=CUTOUT', 'SURFACE=TRANSLUCENT'} if mode == 'luciora:vanilla_forward' else {'Default'}
                if set(resident) != expected:
                    raise ValueError(f'Missing resident terrain variant in {mode}')
                for lanes in resident.values():
                    for stages, inputs, bindings, pushes in lanes:
                        names = {name: (kind, group) for name, kind, group, _ in bindings}
                        required = {'PerView': (0, 0), 'LcTerrainParams': (0, 2), 'Atlas': (7, 2), 'AtlasSampler': (9, 2)}
                        shaded = mode in ('luciora:vanilla_forward', 'luciora:oit_accumulate')
                        if shaded:
                            required.update(Lightmap=(7, 2), LightmapSampler=(9, 0))
                        if mode in ('luciora:oit_transmittance', 'luciora:oit_accumulate'):
                            required['DepthBounds'] = (7, 1)
                        if mode == 'luciora:oit_accumulate':
                            required.update(Coeff0=(7, 1), Coeff1=(7, 1))
                        if stages != 3 or pushes or len(inputs) != (6 if shaded else 4) or names != required:
                            raise ValueError(f'Invalid resident terrain interface in {mode}')
                continue
            for variant, _ in reflected_variants(pack.families[family]):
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
        pack = read_pack(temporary.read_bytes(), tool)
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
        pack = compile_descriptors(tool, root, radray, descriptors, binary, env)
        yield pack, descriptors
        os.replace(binary, output)
    print(f'SRP shader pack ready: {output}')


def verify_default_catalogs(pack, origins, catalog):
    try:
        verify_vanilla_inputs(origins, catalog)
        verify_srp_default(pack, catalog)
    except (KeyError, ValueError) as failure:
        raise ValueError(f'Shader pack and program catalog validation failed: {failure}. '
                         'For stale vanilla mappings run exportVanillaPipelines and tools/update_shader_catalog.py.') from failure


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
    build.add_argument('--descriptor', action='append', type=Path, help='Compile .shader.json descriptors into one v3 pack')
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
