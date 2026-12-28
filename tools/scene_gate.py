"""Exercise the dedicated probe world with the same classpath as the benchmark."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import time

import zipfile

from benchmark import ROOT, SOURCES, launch, sample, vanilla_modules
from host_platform import HOST, file_lock
from native import read_json, verify_package, verify_snapshot, current_snapshot

GAME = ROOT / 'runs/scene'


def run(spec, directory, source, mode, oit, backend, stage, managed):
    config = dict(mode={'java': 'luciora-java', 'reference': 'reference'}.get(mode, 'luciora-native'),
                  source=source, width=854, height=480)
    packaged = spec.get('packaged', False)
    if packaged:
        # Use only the mod JAR and the game's JSON file to discover native libraries and select the device.
        config['mode'] = 'luciora-java'
        (GAME / 'config').mkdir()
        (GAME / 'config/luciora.json').write_text(json.dumps(dict(
            backend=backend, worldPipeline='luciora:' + spec['pipeline'], managedWorld=managed,
            rhiValidation=True)), encoding='utf-8')
    args = launch(spec, config, GAME, directory)
    args = [arg for arg in args if not arg.startswith('-Dluciora.harness.benchmark=')]
    args[args.index('--username') + 1] = 'LucioraProbe'
    terrain_regression = spec.get('terrainRegression', False)
    props = ['-Dluciora.harness.terrainRegression=true' if terrain_regression else '-Dluciora.harness.scene=true',
             '-Dluciora.verify=true',
             '-Dluciora.harness.oit=' + str(oit).lower(), '-Dluciora.harness.pbr=' + str(mode == 'pbr').lower(),
             '-Dluciora.harness.sodium=' + str(source == 'sodium').lower()]
    gpu = backend != 'mojang' and mode in ('native', 'pbr')
    if spec.get('translucency'):
        props.append('-Dluciora.harness.translucency=true')
    conflict = spec.get('conflict')
    if conflict:
        props.append('-Dluciora.harness.conflict=' + conflict)
    if gpu and source == 'vanilla' and managed:
        props.append('-Dluciora.harness.exclusive=true')
    if packaged:
        if any(arg.startswith(('-Dluciora.native.', '-Dluciora.rhi', '-Dluciora.world.')) for arg in args):
            raise RuntimeError('Unexpected native override in packaged run')
        props.append('-Dluciora.harness.packaged=true')
    elif gpu:
        # Override the stage dir so a single -Dluciora.native.dir selects the runtime-enabled snapshot.
        args = [arg for arg in args if not arg.startswith('-Dluciora.native.dir=')]
        props.extend(['-Dluciora.native.dir=' + str(stage),
                      '-Dluciora.world.pipeline=luciora:' + spec['pipeline'],
                      '-Dluciora.rhi=' + backend,
                      '-Dluciora.rhi.validation=true',
                      '-Dluciora.world.managed=' + str(managed).lower()])
    log = directory / f'{source}-{mode}-{oit}.log'
    options_file = GAME / 'options.txt'
    opt_lines = options_file.read_text(encoding='utf-8').splitlines() if options_file.exists() else [
        'onboardAccessibility:false', 'pauseOnLostFocus:false', 'enableVsync:false']
    opt_lines = [line for line in opt_lines if not line.startswith('improvedTransparency:')]
    opt_lines.append('improvedTransparency:' + str(oit).lower())
    options_file.write_text('\n'.join(opt_lines) + '\n', encoding='utf-8')
    print(log, flush=True)
    started = time.time()
    sample([args[0], *props, *args[1:]], GAME, log, 330)
    text = log.read_text(encoding='utf-8', errors='replace')
    expected_complete = 'Terrain regression complete' if terrain_regression else 'Scene probe complete'
    if expected_complete not in text or (gpu and f'backend={backend} driver validation=true' not in text):
        raise RuntimeError(f'Incomplete probe or incorrect backend: {log}')
    if terrain_regression:
        required_markers = ['Regression P1-01 verified', 'Regression P1-02 verified',
                            'Regression P1-03 verified', 'Regression P2-04 verified']
        if gpu:
            required_markers.append('Regression P1-04 verified')
        for marker in required_markers:
            if marker not in text:
                raise RuntimeError(f'Missing regression assertion "{marker}": {log}')
    if spec.get('translucency') and gpu and not oit and 'Translucency switches verified' not in text:
        raise RuntimeError(f'Missing same-epoch translucency switches: {log}')
    if packaged:
        root = GAME / '.luciora/natives'
        if 'Native scene validation enabled' not in text or 'Scene probe complete scene' not in text:
            raise RuntimeError(f'Missing packaged scene validation: {log}')
        package_manifest = spec['packageRuntime']
        for name in (package_manifest['library']['path'], *(entry['path'] for entry in package_manifest['companions'])):
            if not any(root.rglob(name)):
                raise RuntimeError(f'Missing extracted runtime dependency {name}')
    if gpu and 'pipeline=luciora:' + spec['pipeline'] not in text:
        raise RuntimeError(f'Pipeline not selected: {log}')
    if gpu and source == 'vanilla' and managed and conflict in (None, 'reload', 'scissor', 'mid-world-submit') and 'Terrain epoch L3=true veto=none' not in text:
        raise RuntimeError(f'L3 lock not granted: {log}')
    if gpu and source == 'sodium' and 'Sodium draw backend VK_INDIRECT' not in text:
        raise RuntimeError(f'Missing Sodium indirect commands in {log}')
    if gpu and not conflict:
        linear = 'World canvas 0A linear' in text
        if spec['pipeline'] in ('vanilla', 'passthrough'):
            if linear or 'canvas=LDR passthrough' not in text:
                raise RuntimeError(f'Expected direct LDR: {log}')
        elif oit:
            if linear or 'canvas=0B LDR Tiled OIT' not in text:
                raise RuntimeError(f'Expected Tiled OIT fallback: {log}')
        elif not linear:
            raise RuntimeError(f'Missing linear world canvas: {log}')
    if spec.get('rigidDepth') and 'World rigid depth active' not in text:
        raise RuntimeError(f'Missing rigid depth draw: {log}')
    if conflict and f'Conflict {conflict} verified' not in text:
        raise RuntimeError(f'Conflict assertion missing: {log}')
    if gpu and managed and source == 'vanilla' and conflict not in ('source', 'layout', 'blend', 'hook', 'level-hook', 'draw-indirect-hook', 'draw-separate-hook') and 'Luciora WorldRenderer active' not in text:
        raise RuntimeError(f'Missing managed scene in {log}')
    if re.search(r'\[error\]|\[critical\]|VUID-|Validation Error:|D3D12 ERROR:|Cannot (register|prepare) pipeline|Scene rejected', text):
        raise RuntimeError(f'Validation or pipeline error: {log}')
    if terrain_regression:
        return
    prefix = 'sodium-' if source == 'sodium' else ''
    name = {'native': 'scene', 'pbr': 'scene-pbr'}.get(mode, mode)
    for phase in range(1, 10):
        for tick in (15, 26):
            path = GAME / 'screenshots' / f'{prefix}{name}{"-oit" if oit else ""}-{phase}-{tick}.png'
            if path.stat().st_mtime < started:
                raise RuntimeError(f'Stale screenshot: {path}')
            shutil.copyfile(path, directory / path.name)


def classes_digest(spec, source):
    digest = hashlib.sha256()
    for group in ('luciora', 'lucioraHarness', 'sodium'):
        if group == 'sodium' and source == 'vanilla':
            continue
        for path in spec['mods'].get(group, ()):
            entry = Path(path)
            if entry.is_file():
                digest.update(entry.read_bytes())
            else:
                for binary in sorted(entry.rglob('*')):
                    if binary.is_file():
                        digest.update(binary.read_bytes())
    return digest.hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--spec', type=Path, default=ROOT / 'build/native/launch-spec.json')
    parser.add_argument('--name', required=True)
    parser.add_argument('--fixture', default='scene')
    parser.add_argument('--backend', default='mojang', choices=['mojang', 'd3d12', 'vulkan'])
    parser.add_argument('--pipeline', choices=('vanilla', 'titan', 'passthrough'), default='vanilla')
    library = parser.add_mutually_exclusive_group()
    library.add_argument('--stage', type=Path)
    library.add_argument('--package', type=Path, help='Test a platform JAR in a new --fixture, using config/luciora.json')
    parser.add_argument('--managed', action='store_true')
    parser.add_argument('--depth', type=int, choices=(0, 1, 2, 4), default=0)
    parser.add_argument('--source', choices=SOURCES)
    parser.add_argument('--single', choices=['reference', 'native', 'pbr', 'java'])
    parser.add_argument('--oit', action='store_true')
    parser.add_argument('--translucency', action='store_true', help='Probe layered glass, water, a boat and live classic/OIT/wireframe/pass-through changes')
    parser.add_argument('--terrain-regression', action='store_true', help='Run live-world occlusion, publication-race, MDI-toggle and 360-degree depth regressions')
    parser.add_argument('--conflict', choices=('source', 'sodium-source', 'layout', 'hot', 'hook', 'draw-indirect-hook', 'draw-separate-hook', 'level-hook', 'reload', 'rtt', 'blend', 'invert', 'scissor', 'mid-world-submit'))
    parser.add_argument('--exclusive', action='store_true', help='Use the reduced vanilla classpath instead of the full API')
    parser.add_argument('--lut', choices=('full', 'gcd'), default='full')
    parser.add_argument('--resume', action='store_true', help='Reuse only verified samples with an identical fixture and runtime')
    opts = parser.parse_args()
    if opts.conflict == 'blend' and opts.pipeline != 'titan':
        parser.error('The blend fallback test requires --pipeline titan')
    if opts.package:
        if opts.backend == 'mojang' or opts.single != 'native' or opts.source != 'vanilla' or not opts.managed or opts.resume:
            parser.error('Packaged runs require a new managed native vanilla probe on D3D12 or Vulkan')
        verify_package(opts.package)
    if opts.backend != 'mojang' and not (opts.stage or opts.package):
        parser.error('Select the RHI stage directory')
    if opts.managed and opts.backend == 'mojang':
        parser.error('Managed rendering requires an RHI stage')
    spec = read_json(opts.spec)
    if opts.terrain_regression:
        if opts.source != 'vanilla' or opts.single != 'native' or opts.conflict or opts.translucency or opts.oit:
            parser.error('Use --source vanilla --single native without --conflict/--translucency/--oit for --terrain-regression')
        spec['terrainRegression'] = True
    if opts.translucency:
        if not opts.managed or opts.source != 'vanilla' or opts.single not in (None, 'reference', 'native') or opts.conflict:
            parser.error('Use --managed --source vanilla for the translucency probe without conflict or PBR fixtures')
        spec['translucency'] = True
    spec['pipeline'] = opts.pipeline
    stage = opts.stage.resolve() if opts.stage else None
    stage_snapshot = None
    stage_runtime = None
    if stage:
        stage_snapshot = current_snapshot(stage)
        stage_manifest = verify_snapshot(stage_snapshot)
        stage_runtime = stage_manifest['components'].get('runtime')
        if opts.backend != 'mojang' and stage_runtime is None:
            raise RuntimeError(f'Native stage does not contain components.runtime: {stage}')
    scene = None
    if opts.package:
        spec['packaged'] = True
        package_path = opts.package.resolve(strict=True)
        spec['mods']['luciora'] = [str(package_path)]
        with zipfile.ZipFile(package_path) as archive:
            packaged_manifest = json.loads(archive.read(f'natives/{HOST.id}/native-manifest.json'))
        if 'runtime' not in packaged_manifest['components']:
            raise RuntimeError(f'Packaged JAR does not contain components.runtime for {HOST.id}')
        spec['packageRuntime'] = packaged_manifest['components']['runtime']
    elif stage:
        spec['nativeStageDirs']['Release'] = str(stage)
        scene = stage_snapshot
    else:
        spec['nativeStageDirs']['Release'] = spec['nativeStageDirs']['Debug']
        scene = current_snapshot(Path(spec['nativeStageDirs']['Debug']))
        verify_snapshot(scene)
    directory = (ROOT / 'build/probes' / opts.name).resolve()
    if directory.parent != (ROOT / 'build/probes').resolve():
        parser.error('Specify a single run name')
    directory.mkdir(exist_ok=True, parents=True)
    global GAME
    GAME = (ROOT / 'runs' / opts.fixture).resolve()
    if GAME.parent != (ROOT / 'runs').resolve() or not re.fullmatch('scene[-a-z0-9]*', opts.fixture):
        parser.error('Expected a dedicated scene probe directory')
    GAME.mkdir(exist_ok=not opts.package, parents=True)
    identity = dict(classes=classes_digest(spec, opts.source), pipeline=opts.pipeline, fixture=str(GAME), backend=opts.backend, managed=opts.managed,
                    scene=str(scene) if scene else 'packaged',
                    rhi=stage_runtime['buildId'] if stage_runtime else None)
    if stage_runtime:
        identity['luisaCommit'] = stage_runtime['dependencies']['luisa']['commit']
    if opts.terrain_regression:
        identity['terrainRegression'] = True
    if opts.translucency:
        identity['translucency'] = True
    if opts.conflict:
        expected = 'sodium' if opts.conflict == 'sodium-source' else 'vanilla'
        if opts.source != expected or opts.single != 'native' or not opts.managed or not stage:
            parser.error(f'Conflict requires --source {expected} --single native --managed and a native stage')
        if opts.exclusive and opts.conflict != 'reload':
            parser.error('Only the epoch reload fixture requires --exclusive')
        identity['conflict'] = spec['conflict'] = opts.conflict
    if opts.exclusive:
        if opts.source != 'vanilla' or not opts.managed or not stage:
            parser.error('L3 requires managed vanilla on a native backend')
        identity['exclusive'] = True
        vanilla_modules(spec)
        spec['exclusive'] = True
    if opts.lut != 'full':
        identity['lut'] = opts.lut
        spec['commonJvmArgs'] = [*spec['commonJvmArgs'], f'-Dluciora.materialLut={opts.lut}']
    if opts.depth:
        if not opts.managed or opts.single not in ('native', 'pbr'):
            parser.error('Use a single managed run to check additional views')
        spec['rigidDepth'] = opts.pipeline == 'titan' and opts.source == 'vanilla' and not opts.conflict and not opts.terrain_regression
        identity.update(depth=opts.depth)
        spec['commonJvmArgs'] = [*spec['commonJvmArgs'], f'-Dluciora.harness.depthPasses={opts.depth}']
    with file_lock(GAME / '.luciora-probe.lock'):
        if not (GAME / 'options.txt').exists():
            (GAME / 'options.txt').write_text('onboardAccessibility:false\npauseOnLostFocus:false\nenableVsync:false\n',
                                              encoding='utf-8')
        if opts.conflict == 'reload':
            # A preceding always-enabled adversary can persist its selection in this test profile.
            options = GAME / 'options.txt'
            lines = options.read_text(encoding='utf-8').splitlines()
            for index, line in enumerate(lines):
                if line.startswith('resourcePacks:'):
                    packs = json.loads(line.split(':', 1)[1])
                    if 'luciora-harness:foreign' in packs:
                        packs.remove('luciora-harness:foreign')
                        lines[index] = 'resourcePacks:' + json.dumps(packs, separators=(',', ':'))
                        options.write_text('\n'.join(lines) + '\n', encoding='utf-8')
                    break
        for source in [opts.source] if opts.source else SOURCES:
            def client(mode, oit):
                marker = directory / f'{source}-{mode}-{oit}.json'
                if opts.resume and marker.exists() and read_json(marker) == identity:
                    return
                marker.unlink(missing_ok=True)
                run(spec, directory, source, mode, oit, opts.backend, stage, opts.managed)
                marker.write_text(json.dumps(identity, indent=2), encoding='utf-8')
            if opts.single:
                client(opts.single, opts.oit)
                continue
            for oit in (False, True):
                for mode in (('reference', 'native') if opts.translucency else ('reference', 'native', 'pbr')):
                    client(mode, oit)
            if opts.backend == 'mojang':
                client('java', False)
            with (directory / f'{source}-screens.log').open('wb') as log:
                subprocess.run([spec['javaExecutable'], '-Dluciora.harness.pbr=' + str(not opts.translucency).lower(),
                                '-Dluciora.harness.sodium=' + str(source == 'sodium').lower(),
                                '-cp', os.pathsep.join(spec['mods']['lucioraHarness']),
                                'dev.luciora.harness.SceneVisualCheck', str(directory)],
                               check=True, stdout=log, stderr=subprocess.STDOUT)


if __name__ == '__main__':
    main()
