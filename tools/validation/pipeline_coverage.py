"""Join the current vanilla catalog, implementation routes, shader artifacts and captured selections."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tools'))
from shader_pack import (INPUT_INDEX_PATH, SRP_BUILD_PATH, SRP_PROGRAMS_PATH, program_key, read_pack,
                         verify_srp_default, verify_vanilla_inputs)

JAVA = 'src/client/java/dev/luciora/client/'
IMMEDIATE_JAVA = [JAVA+'renderpearl/LucioraRenderPassBackend.java', JAVA+'renderpearl/LucioraPrograms.java']
IMMEDIATE_NATIVE = ['native/src/pipeline/immediate_pass.cpp', 'native/src/pipeline/immediate_draw.cpp']
TERRAIN_JAVA = [JAVA+'terrain/WorldTerrainCollector.java', JAVA+'terrain/RetainedTerrain.java']
TERRAIN_NATIVE = ['native/src/scene/terrain_feature.cpp', 'native/src/scene/terrain_residency.cpp', 'native/src/scene/terrain_draw.cpp', 'native/src/scene/mesh_pass.cpp']
MODEL_JAVA = [JAVA+'world/RetainedModelManager.java', JAVA+'world/ModelFastTrack.java']
PARTICLE_JAVA = [JAVA+'world/ParticleFastTrack.java']
WORLD_NATIVE = ['native/src/scene/static_geometry_registry.cpp', 'native/src/scene/world_features.cpp']
SHADOW_JAVA = [JAVA+'world/ShadowFastTrack.java']


def read(path):
    return json.loads(path.read_text(encoding='utf-8-sig'))


def require_sources(paths):
    for path in paths:
        if not (ROOT / path).is_file():
            raise ValueError('Missing implementation: ' + path)


def references(source):
    result = {}
    for path in source.rglob('*.java'):
        if path.name == 'RenderPipelines.java':
            continue
        for number, line in enumerate(path.read_text(encoding='utf-8').splitlines(), 1):
            for name in re.findall(r'RenderPipelines\.([A-Z][A-Z_0-9]+)', line):
                result.setdefault(name, []).append({'path': path.relative_to(source).as_posix(), 'line': number})
    return result


def route(location):
    name = location.rsplit('/', 1)[-1]
    for prefix in ('oit_depth_bounds_', 'oit_transmittance_', 'oit_accumulate_'):
        name = name.removeprefix(prefix)
    return name.split('_')[0]


def observed(paths):
    selections = {}
    effects = {}
    for path in paths:
        result = read(path)
        if result.get('status') != 'completed':
            raise ValueError('Incomplete capture cannot supply coverage: '+str(path))
        for scene in result['scenes']:
            evidence = {'result': str(path.resolve()), 'scene': scene['name'], 'renderer': result['renderer'], 'backend': result['backend']}
            for pipeline in scene.get('selectedVanillaPipelines', []):
                selections.setdefault(pipeline['id'], []).append(evidence)
            for effect in scene.get('postEffects', []):
                effects.setdefault(effect, []).append(evidence)
    return selections, effects


def matched_program(identity, variants, programs):
    signature = program_key(identity['shaders'], identity)
    key = variants[signature]['program']
    return key, programs.get(key)


def artifact(material, variant):
    return {**material, 'variant': variant}


def post_definitions(path):
    data = read(path)
    if isinstance(data, dict):
        return data
    # Previously exported lists carried synthetic IDs on the chain and each pass.
    result = {}
    for chain in data:
        definition = {k: v for k, v in chain.items() if k not in ('name', 'id')}
        definition['passes'] = [{k: v for k, v in stage.items() if k != 'pipeline'} for stage in chain['passes']]
        result['minecraft:' + chain['name']] = definition
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--catalog', type=Path, default=ROOT/'build/vanilla/pipelines.json')
    parser.add_argument('--minecraft-source', type=Path, required=True)
    parser.add_argument('--shaders', type=Path, help='Directory containing exported post-chains.json (defaults to the catalog directory)')
    parser.add_argument('--captures', nargs='*', type=Path, default=[])
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    catalog = read(args.catalog)
    resources = ROOT/'src/client/resources'
    inputs = (resources/INPUT_INDEX_PATH).read_bytes()
    catalog_bytes = (resources/SRP_PROGRAMS_PATH).read_bytes()
    verify_vanilla_inputs(inputs, catalog_bytes)
    verify_srp_default(read_pack((ROOT/SRP_BUILD_PATH).read_bytes()), catalog_bytes)
    index, programs = json.loads(inputs), json.loads(catalog_bytes)
    fields = {name.split('/')[0] for entry in catalog for name in entry['names'] if ':' not in name}
    if fields != set(index['fields']):
        raise ValueError('Exported Minecraft fields differ from the packaged input index')
    consumers = references(args.minecraft_source)
    selections, effects = observed(args.captures)
    rows = []
    for entry in catalog:
        origins = [ref for name in entry['names'] for ref in consumers.get(name, [])]
        kind = route(entry['location'])
        adapters, native = list(IMMEDIATE_JAVA), list(IMMEDIATE_NATIVE)
        key, interface = matched_program(entry['identity'], index['variants'], programs)
        artifacts = []
        if interface:
            material = interface['material']
            artifacts.append(artifact(material, interface['program']))
        elif key in index['translatedPrograms']:
            adapters += [JAVA+'renderpearl/GlslTranslator.java', JAVA+'renderpearl/ShaderProgramCache.java']
        else:
            raise ValueError('Missing shader route for ' + entry['location'])
        if kind == 'terrain':
            adapters += TERRAIN_JAVA
            native += TERRAIN_NATIVE
        instanced = interface.get('instanced') if interface else None
        if instanced:
            artifacts.append(artifact(material, instanced['program']))
            extra_java = {'entity': MODEL_JAVA, 'particle': PARTICLE_JAVA, 'shadow': SHADOW_JAVA}[instanced['mode']]
            adapters = [*adapters, *extra_java]
            native = [*native, *WORLD_NATIVE]
        require_sources(adapters + native)
        rows.append({**entry, 'minecraftConsumers': origins, 'adapter': kind, 'javaSources': adapters, 'nativeSources': native,
                     'execution': 'baked-native-raster' if interface else 'translated-native-raster',
                     'sourceProgramKey': key, 'artifacts': artifacts,
                     'selectedInCaptures': selections.get(entry['id'], []), 'visualAcceptance': 'requires-review'})
    posts = []
    definitions = post_definitions((args.shaders or args.catalog.parent)/'post-chains.json')
    if definitions.keys() != index['chains'].keys():
        raise ValueError('Exported post effects differ from the packaged input index')
    for name, chain in definitions.items():
        compact = json.dumps(chain, ensure_ascii=False, separators=(',', ':')).encode('utf-8')
        if hashlib.sha256(compact).hexdigest() != index['chains'][name]:
            raise ValueError('Post effect definition differs from the packaged input index: ' + name)
        passes = []
        for stage in chain['passes']:
            shaders = {'VERTEX': stage['vertex_shader'], 'FRAGMENT': stage['fragment_shader']}
            key, program = matched_program({'shaders': shaders, 'defineFlags': [], 'defineValues': {}}, index['variants'], programs)
            passes.append({**stage, 'sourceProgramKey': key, 'artifact': artifact(program['material'], program['program'])})
        posts.append({**chain, 'name': name, 'passes': passes, 'javaSource': IMMEDIATE_JAVA[0], 'nativeSource': IMMEDIATE_NATIVE[0],
                      'requestedInCaptures': effects.get(name, []), 'visualAcceptance': 'requires-review'})
    report = {'minecraft': '26.4', 'status': 'implementation-inventory-with-selection-evidence' if args.captures else 'implementation-inventory',
              'captureCount': len(args.captures),
              'notes': ['Selection and image review are recorded independently.',
                        'Retained terrain binds its stage-specific program at the vanilla terrain draw.',
                        'Rows identify the baked material and any eligible resident or instanced companion.'],
              'pipelines': rows, 'postEffects': posts}
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, ensure_ascii=False, indent=2)+'\n', encoding='utf-8')
    print(f'{len(rows)} pipelines, {len(posts)} post effects, {sum(bool(p["selectedInCaptures"]) for p in rows)} selected in supplied captures')


if __name__ == '__main__':
    main()
