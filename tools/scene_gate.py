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

from benchmark import ROOT, SOURCES, launch, sample, vanilla_modules
from host_platform import file_lock
from native import read_json, verify_snapshot, current_snapshot

GAME = ROOT / 'runs/scene'


def run(spec, directory, source, mode, oit, backend, stage, managed):
    config = dict(mode={'java': 'luciora-java', 'reference': 'reference'}.get(mode, 'luciora-native'),
                  source=source, width=854, height=480)
    args = launch(spec, config, GAME, directory)
    args = [arg for arg in args if not arg.startswith('-Dluciora.harness.benchmark=')]
    args[args.index('--username') + 1] = 'LucioraProbe'
    props = ['-Dluciora.harness.scene=true', '-Dluciora.verify=true',
             '-Dluciora.harness.oit=' + str(oit).lower(), '-Dluciora.harness.pbr=' + str(mode == 'pbr').lower(),
             '-Dluciora.harness.sodium=' + str(source == 'sodium').lower()]
    gpu = backend != 'mojang' and mode in ('native', 'pbr')
    conflict = spec.get('conflict')
    if conflict:
        props.append('-Dluciora.harness.conflict=' + conflict)
    if gpu and spec.get('exclusive'):
        props.append('-Dluciora.harness.exclusive=true')
    if gpu:
        props.extend(['-Dluciora.rhi=' + backend, '-Dluciora.rhi.dir=' + str(stage), '-Dluciora.rhi.validation=true',
                      '-Dluciora.world.managed=' + str(managed).lower()])
    log = directory / f'{source}-{mode}-{oit}.log'
    print(log, flush=True)
    started = time.time()
    sample([args[0], *props, *args[1:]], GAME, log, 330)
    text = log.read_text(encoding='utf-8', errors='replace')
    if 'Scene probe complete' not in text or (gpu and f'backend={backend} driver validation=true' not in text):
        raise RuntimeError(f'Incomplete probe or incorrect backend: {log}')
    if gpu and spec.get('exclusive') and 'Terrain epoch L3=true' not in text:
        raise RuntimeError(f'L3 lock not granted: {log}')
    if gpu and source == 'sodium' and 'Sodium draw backend VK_INDIRECT' not in text:
        raise RuntimeError(f'Missing Sodium indirect commands in {log}')
    if conflict and f'Conflict {conflict} verified' not in text:
        raise RuntimeError(f'Conflict assertion missing: {log}')
    if gpu and managed and source == 'vanilla' and conflict != 'source' and 'Luciora WorldRenderer active' not in text:
        raise RuntimeError(f'Missing managed scene in {log}')
    if re.search(r'\[error\]|\[critical\]|VUID-|Validation Error:|D3D12 ERROR:|Cannot (register|prepare) pipeline|Scene rejected', text):
        raise RuntimeError(f'Validation or pipeline error: {log}')
    prefix = 'sodium-' if source == 'sodium' else ''
    name = {'native': 'scene', 'pbr': 'scene-pbr'}.get(mode, mode)
    for phase in range(1, 10):
        for tick in (15, 26):
            path = GAME / 'screenshots' / f'{prefix}{name}{"-oit" if oit else ""}-{phase}-{tick}.png'
            if path.stat().st_mtime < started:
                raise RuntimeError(f'Stale screenshot: {path}')
            shutil.copyfile(path, directory / path.name)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--spec', type=Path, default=ROOT / 'build/native/launch-spec.json')
    parser.add_argument('--name', required=True)
    parser.add_argument('--fixture', default='scene')
    parser.add_argument('--backend', default='mojang', choices=['mojang', 'd3d12', 'vulkan'])
    parser.add_argument('--stage', type=Path)
    parser.add_argument('--managed', action='store_true')
    parser.add_argument('--depth', type=int, choices=(0, 1, 2, 4), default=0)
    parser.add_argument('--source', choices=SOURCES)
    parser.add_argument('--single', choices=['reference', 'native', 'pbr', 'java'])
    parser.add_argument('--oit', action='store_true')
    parser.add_argument('--conflict', choices=('source', 'sodium-source', 'layout', 'hot', 'hook', 'reload', 'rtt', 'blend', 'invert'))
    parser.add_argument('--exclusive', action='store_true', help='Require L3 without the dispatcher observer')
    parser.add_argument('--lut', choices=('full', 'gcd'), default='full')
    parser.add_argument('--resume', action='store_true', help='Reuse only verified samples with an identical fixture and runtime')
    opts = parser.parse_args()
    if opts.backend != 'mojang' and not opts.stage:
        parser.error('Select the RHI stage directory')
    if opts.managed and opts.backend == 'mojang':
        parser.error('Managed rendering requires an RHI stage')
    spec = read_json(opts.spec)
    spec['nativeStageDirs']['Release'] = spec['nativeStageDirs']['Debug']
    verify_snapshot(current_snapshot(Path(spec['nativeStageDirs']['Debug'])))
    directory = (ROOT / 'build/probes' / opts.name).resolve()
    if directory.parent != (ROOT / 'build/probes').resolve():
        parser.error('Specify a single run name')
    directory.mkdir(exist_ok=True, parents=True)
    global GAME
    GAME = (ROOT / 'runs' / opts.fixture).resolve()
    if GAME.parent != (ROOT / 'runs').resolve() or not re.fullmatch('scene[-a-z0-9]*', opts.fixture):
        parser.error('Expected a dedicated scene probe directory')
    GAME.mkdir(exist_ok=True, parents=True)
    stage = opts.stage.resolve() if opts.stage else None
    digest = hashlib.sha256()
    for group in ('luciora', 'lucioraHarness'):
        for path in spec['mods'][group]:
            for binary in sorted(Path(path).rglob('*')):
                if binary.is_file():
                    digest.update(binary.read_bytes())
    identity = dict(classes=digest.hexdigest(), fixture=str(GAME), backend=opts.backend, managed=opts.managed,
                    scene=str(current_snapshot(Path(spec['nativeStageDirs']['Debug']))),
                    rhi=read_json(stage / 'native-manifest.json')['buildId'] if stage else None)
    if stage:
        identity['luisaCommit'] = read_json(stage / 'native-manifest.json')['luisaCommit']
    if opts.conflict:
        expected = 'sodium' if opts.conflict == 'sodium-source' else 'vanilla'
        if opts.source != expected or opts.single != 'native' or not opts.managed or not stage:
            parser.error(f'Conflict requires --source {expected} --single native --managed and a native stage')
        if opts.exclusive != (opts.conflict == 'reload'):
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
                for mode in ('reference', 'native', 'pbr'):
                    client(mode, oit)
            if opts.backend == 'mojang':
                client('java', False)
            with (directory / f'{source}-screens.log').open('wb') as log:
                subprocess.run([spec['javaExecutable'], '-Dluciora.harness.pbr=true',
                                '-Dluciora.harness.sodium=' + str(source == 'sodium').lower(),
                                '-cp', os.pathsep.join(spec['mods']['lucioraHarness']),
                                'dev.luciora.harness.SceneVisualCheck', str(directory)],
                               check=True, stdout=log, stderr=subprocess.STDOUT)


if __name__ == '__main__':
    main()
