"""Map exported Minecraft pipeline fields to the active interfaces of baked SRP variants."""
import struct

from shader_pack import program_key
from srp_shader_pack import family_interfaces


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
        system = {'RnDrawParams': 0, 'RnPointIndices': 3, 'RnPointVertex0': 3}
        filtered = []
        for stages, inputs, bindings, constants in lanes:
            slots = {name: kind for name, kind, group, _ in bindings if group == 3}
            if slots != system or inputs:
                raise ValueError(f'Invalid point pull interface in {variant}')
            filtered.append((stages, inputs, [b for b in bindings if b[2] != 3], constants))
        lanes = filtered
    elif draw_bases:
        stages, inputs, bindings, constants = lanes[0]
        private = [b for b in bindings if b[0] in ('RnDrawBases', 'RnDrawParams')]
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
    if samplers:
        raise ValueError(f'Unpaired sampler in {variant}')
    return {'program': variant, 'inputs': inputs, 'resources': resources, 'pushBytes': constants[0][1] if constants else 0}


def build_programs(pack, descriptors, pipelines, vanilla_inputs):
    fields = {name: p['identity'] for p in pipelines for name in p['names']}
    shaders = {name: passes for name, _, passes in pack.shaders}
    programs = {}
    for descriptor in descriptors:
        mapping = descriptor.get('minecraft')
        if not mapping:
            continue
        shader = descriptor['id']
        families = {(mode, mask): family for mode, _, family, mask in shaders[shader]}
        for definition in descriptor['passes']:
            mode, mask = definition['lightMode'], definition.get('keywordMask', 0)
            if mode == 'raynium:urp_forward':
                continue  # Selected by the native world renderer, outside the Minecraft pipeline catalog.
            if shader == 'raynium:terrain' and mask == 1:
                continue  # The resident mesh has its own native vertex stream and bindings.
            family = families[mode, mask]
            by_field = {}
            variant_fields = definition.get('minecraftVariants')
            for variant, lanes in family_interfaces(pack.families[family]):
                keywords = {} if variant == 'Default' else dict(pair.split('=', 1) for pair in variant.split(','))
                geometry = keywords.pop('GEOMETRY', 'IMMEDIATE')
                material_variant = ','.join(f'{k}={v}' for k, v in keywords.items()) or 'Default'
                field = definition['minecraftField'] if variant_fields is None else variant_fields[material_variant]
                if isinstance(field, list):
                    field = tuple(field)
                compiled = by_field.setdefault(field, {})
                if geometry in compiled:
                    raise ValueError(f'Ambiguous geometry variant for {field} in {shader} / {mode}')
                draw_bases = descriptor.get('tags', {}).get('raynium:draw_bases') == 'd3d12'
                compiled[geometry] = program_interface(variant, lanes, mapping['attributes'][geometry], draw_bases, mapping.get('resourceTypes'),
                                                       variant == descriptor.get('tags', {}).get('raynium:point_variant'))
            for field, compiled in by_field.items():
                entry = compiled.pop('IMMEDIATE')
                entry['material'] = {'shader': shader, 'mode': mode, 'mask': mask}
                if 'INSTANCED' in compiled:
                    entry['instanced'] = {'mode': mapping['instanceMode'], **compiled.pop('INSTANCED')}
                if isinstance(field, tuple):
                    vs, fs = field
                    identity = {'shaders': {'VERTEX': vs, 'FRAGMENT': fs}, 'defineFlags': [], 'defineValues': {}}
                else:
                    identity = fields[field]
                    declared = {u['name']: u for u in identity['uniforms']}
                    for name, resource in entry['resources'].items():
                        if resource['type'] == 'samplerBuffer' and declared[name]['gpuFormat'] != resource['texelFormat']:
                            raise ValueError(f'Texel format differs from the Minecraft declaration for {field} / {name}')
                signature = program_key(identity['shaders'], identity)
                key = vanilla_inputs['variants'][signature]['program']
                if key in programs or compiled:
                    raise ValueError(f'Ambiguous vanilla program for {field}')
                programs[key] = entry
    return programs
