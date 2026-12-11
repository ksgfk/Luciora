"""Refresh Luciora's tracked shader catalogs from a Minecraft pipeline export."""

import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from shader_pack import (INPUT_INDEX_PATH, SRP_BUILD_PATH, SRP_PROGRAMS_PATH, add_build_arguments,
                         build_default_pack, build_shader_tool, family_interfaces, program_interface,
                         program_key, verify_default_catalogs)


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
            if shader == 'luciora:terrain' and mask == 1:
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
                draw_bases = descriptor.get('tags', {}).get('luciora:draw_bases') == 'd3d12'
                compiled[geometry] = program_interface(variant, lanes, mapping['attributes'][geometry], draw_bases, mapping.get('resourceTypes'),
                                                       variant == descriptor.get('tags', {}).get('luciora:point_variant'))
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
                    for interface in [entry] + ([entry['instanced']] if 'instanced' in entry else []):
                        for name, resource in interface['resources'].items():
                            if name not in declared:
                                raise ValueError(f'{field} uses undeclared {name}')
                            uniform = declared[name]
                            if resource['type'] == 'samplerBuffer' and uniform['gpuFormat'] != resource['texelFormat']:
                                raise ValueError(f'Texel format differs from the Minecraft declaration for {field} / {name}')
                            if uniform['type'] == 'INPUT_ATTACHMENT':
                                resource['inputAttachment'] = vanilla_inputs['variants'][program_key(identity['shaders'], identity)]['inputAttachments'][name]
                signature = program_key(identity['shaders'], identity)
                key = vanilla_inputs['variants'][signature]['program']
                if key in programs or compiled:
                    raise ValueError(f'Ambiguous vanilla program for {field}')
                programs[key] = entry
    return programs


def translated_programs(pipelines, inputs, programs):
    translated = set()
    for pipeline in pipelines:
        identity = pipeline['identity']
        shaders = identity['shaders']
        key = inputs['variants'][program_key(shaders, identity)]['program']
        if key in programs:
            continue
        vertex, fragment = (shaders[stage].removeprefix('minecraft:core/') for stage in ('VERTEX', 'FRAGMENT'))
        packed_or_procedural = vertex == fragment and vertex in ('terrain', 'sky_occluder', 'stars')
        alpha_only = vertex == fragment and vertex in ('entity', 'item') and 'OIT_ALPHA_ONLY' in identity['defineFlags']
        if not (packed_or_procedural or alpha_only or (vertex, fragment) == ('screentriangle', 'blit_clouds')):
            raise ValueError(f"Missing native or translated shader route for {pipeline['location']}")
        translated.add(key)
    return sorted(translated)


def publish_catalog(path, content):
    if path.is_file() and path.read_bytes() == content:
        return
    path.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='.srp-', dir=path.parent) as directory:
        staged = Path(directory) / path.name
        staged.write_bytes(content)
        os.replace(staged, path)


def main():
    root = Path(__file__).resolve().parent.parent
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('vanilla_export_dir', type=Path, help='Directory produced by exportVanillaPipelines')
    add_build_arguments(parser, root)
    args = parser.parse_args()

    inputs = json.loads((args.vanilla_export_dir / 'vanilla-inputs.json').read_bytes())
    pipelines = json.loads((args.vanilla_export_dir / 'pipelines.json').read_bytes())

    radray = args.radray_source.resolve()
    tool, env = build_shader_tool(root, radray, args.toolchain, args.parallel, args.clean)
    output = args.output.resolve() if args.output else root / SRP_BUILD_PATH
    resources = root / 'src/client/resources'

    with build_default_pack(tool, root, radray, env, output) as (pack, descriptors):
        programs = build_programs(pack, [json.loads(path.read_bytes()) for path in descriptors], pipelines, inputs)
        inputs['translatedPrograms'] = translated_programs(pipelines, inputs, programs)
        origins = (json.dumps(inputs, indent=2, sort_keys=True) + '\n').encode('utf-8')
        catalog = (json.dumps(programs, indent=2, sort_keys=True) + '\n').encode('utf-8')
        verify_default_catalogs(pack, origins, catalog)
        publish_catalog(resources / SRP_PROGRAMS_PATH, catalog)
        publish_catalog(resources / INPUT_INDEX_PATH, origins)


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, KeyError, RuntimeError, subprocess.CalledProcessError) as failure:
        print(f'error: {failure}', file=sys.stderr)
        sys.exit(1)


