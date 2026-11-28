"""Index the locked vanilla pipeline objects and GLSL inputs used by their baked programs."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
from pathlib import Path
import re
import subprocess

from convert_vanilla_shaders import apply_vanilla_defines, expand, program_key


def build(catalog, root, glslang):
    stages = [('VERTEX', 'vsh', 'vert'), ('FRAGMENT', 'fsh', 'frag')]
    include_root = root / 'include'
    headers = sorted(path.relative_to(include_root).as_posix() for path in include_root.rglob('*.glsl'))
    header_ids = {name: i for i, name in enumerate(headers)}
    inputs = {}
    fields = set()
    chains = {}
    identities = [entry['identity'] for entry in catalog]
    for entry in catalog:
        fields.update(name.split('/')[0] for name in entry['names'] if ':' not in name)
    for chain in sorted((root.parent / 'post_effect').glob('*.json')):
        definition = json.loads(chain.read_text(encoding='utf-8'))
        compact = json.dumps(definition, ensure_ascii=False, separators=(',', ':'))
        chains['minecraft:' + chain.stem] = hashlib.sha256(compact.encode('utf-8')).hexdigest()
        for stage in definition['passes']:
            identities.append({'shaders': {'VERTEX': stage['vertex_shader'], 'FRAGMENT': stage['fragment_shader']},
                               'defineFlags': [], 'defineValues': {}})
    for identity in identities:
        inputs.setdefault(program_key(identity['shaders'], identity), identity)

    def marked(name, content):
        return f'\nRAYNIUM_INCLUDE_{header_ids[name]}\n{content}'

    def variant(item):
        signature, identity = item
        sources, files, active = {}, {}, set()
        for stage, suffix, compiler_stage in stages:
            name = identity['shaders'][stage].split(':', 1)[-1]
            path = root / f'{name}.{suffix}'
            sources[stage] = expand(path, root)
            files[f'minecraft:shaders/{name}.{suffix}'] = path
            marked_source = apply_vanilla_defines(expand(path, root, mark=marked), identity)
            result = subprocess.run([str(glslang), '--stdin', '-S', compiler_stage, '-E'],
                                    input=marked_source, capture_output=True, text=True)
            if result.returncode:
                raise ValueError(f'Cannot preprocess {path}: {result.stderr}')
            active.update(headers[int(i)] for i in re.findall(r'^\s*RAYNIUM_INCLUDE_(\d+)\s*$', result.stdout, re.M))
        files.update({f'minecraft:shaders/include/{name}': include_root / name for name in active})
        return signature, {'program': program_key(sources, identity),
                           'includes': ['minecraft:' + name for name in sorted(active)]}, files

    variants, files = {}, {}
    with ThreadPoolExecutor(max_workers=8) as executor:
        for signature, data, paths in executor.map(variant, inputs.items()):
            variants[signature] = data
            files.update(paths)
    digests = {key: hashlib.sha256(path.read_text(encoding='utf-8').encode('utf-8')).hexdigest()
               for key, path in files.items()}
    return {'fields': sorted(fields), 'files': digests, 'variants': variants, 'chains': chains}


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--catalog', required=True, type=Path)
    parser.add_argument('--shaders', required=True, type=Path)
    parser.add_argument('--glslang', default='glslangValidator')
    parser.add_argument('--output', required=True, type=Path)
    args = parser.parse_args()
    index = build(json.loads(args.catalog.read_text(encoding='utf-8')), args.shaders, args.glslang)
    args.output.write_text(json.dumps(index, indent=2, sort_keys=True) + '\n', encoding='utf-8')
