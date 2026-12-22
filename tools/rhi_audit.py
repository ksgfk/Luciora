"""Run gated RenderPearl comparisons on the original benchmark save, one JVM at a time."""
import argparse
from contextlib import contextmanager
from datetime import datetime
import hashlib
import math
import os
from pathlib import Path
import subprocess
import time

from benchmark import ROOT, OUTPUT, SOURCES, aggregate, matrix, run_one
from host_platform import HOST, process_options, terminate_process_tree
from native import check_distribution, current_snapshot, read_json, verify_snapshot, write_json

BACKENDS = ('vulkan', 'd3d12') if HOST.windows else ('vulkan',)


def check_terrain(sample, managed):
    """Compare totals over the window. A Java frame can retire zero or several GPU batches."""
    for layer in ('solid', 'cutout'):
        for field in ('GpuNs', 'Indices', 'Records'):
            if not sample.get(layer + field + 'Mean', 0) > 0:
                raise ValueError(f'Missing Sodium {layer} {field}')
    parts = sum(sample[name + 'GpuNsMean'] for name in ('solid', 'cutout', 'translucent', 'otherWorld'))
    if not math.isclose(parts, sample['worldGpuNsMean']) or sample['otherWorldGpuNsMean'] < 0:
        raise ValueError('Inconsistent world GPU timings')
    if managed and not math.isclose(sample['solidRecordsMean'] + sample['cutoutRecordsMean'], sample['terrainRecordsMean']):
        raise ValueError('Managed terrain subdraw count mismatch')


@contextmanager
def capture(tool, folder):
    if not tool:
        yield
        return
    with (folder / 'capture.log').open('wb') as log:
        process = subprocess.Popen([str(tool), '-a', '127.0.0.1', '-p', '8086', '-o', 'frame.tracy'],
                                   cwd=folder, stdout=log, stderr=subprocess.STDOUT, **process_options())
        try:
            yield
            if process.wait(timeout=90) or not (folder / 'frame.tracy').stat().st_size:
                raise RuntimeError(f'Missing profiler trace in {folder}')
        finally:
            terminate_process_tree(process)


def measure(args, spec, preset, run, source, mode):
    renderer, _, backend = mode.partition('-')
    managed = renderer == 'm2'
    suffix = f'-k{args.depth}' if args.depth else ''
    root = OUTPUT / args.name
    session = root / f'{run}-{source}-{mode}{suffix}'
    config = dict(preset, source=source, mode='luciora-native' if backend else 'reference')
    flags = ['-Dluciora.harness.timings=true']
    identity = dict(config=config, mode=mode, jfr=args.jfr, profiler=bool(args.capture and backend),
                    depth=args.depth, tagPageMiB=args.page_mib if managed else 32, indexedPages=args.index_pages, classes=spec['classDigest'])
    if backend:
        stage = args.stage.resolve()
        manifest = read_json(stage / 'native-manifest.json')
        if manifest['configuration'] != 'Release' or manifest['profilerEnabled'] != bool(args.capture):
            raise ValueError('Expected a Release stage with profiling matched to --capture')
        identity.update(rhiBuildId=manifest['buildId'], revision=manifest['radrayCommit'],
                        shaderPack=manifest['shaderPack'][0]['sha256'], control=manifest.get('auditControl', 'normal'))
        if identity['control'] != 'normal' and (not managed or source != 'sodium'):
            raise ValueError('Use the control stage only with --source sodium and M2')
        flags.extend(['-Dluciora.rhi=' + backend, '-Dluciora.rhi.dir=' + str(stage),
                      '-Dluciora.world.managed=' + str(managed).lower()])
    if managed:
        flags.extend([f'-Dluciora.world.pageMiB={args.page_mib}', '-Dluciora.world.indexTagPages=' + str(args.index_pages).lower()])
    if args.jfr:
        flags.append('-XX:StartFlightRecording=filename=../frame.jfr,settings=profile,dumponexit=true')
    if args.depth:
        flags.append(f'-Dluciora.harness.depthPasses={args.depth}')
    if session.is_dir():
        if read_json(session / 'identity.json') != identity:
            raise ValueError(f'Different run with same name {session}')
        if (session / 'verified.json').exists():
            return read_json(session / 'verified.json')
        if os.path.lexists(session / 'game/saves'):
            raise RuntimeError(f'Benchmark still mounted at {session}')
        session.rename(root / f'{session.name}.failed-{time.time_ns()}')
    session.mkdir()
    write_json(session / 'identity.json', identity)
    print(session, flush=True)
    local = dict(spec, commonJvmArgs=[*spec['commonJvmArgs'], *flags])
    with capture(args.capture if backend else None, session):
        result = run_one(local, config, session, args.timeout, trace=True)
    log = (session / 'client.log').read_text(encoding='utf-8', errors='replace')
    if backend and (f'backend={backend} driver validation=false' not in log or '[error]' in log
                    or 'Cannot register pipeline' in log or 'Cannot prepare pipeline' in log):
        raise RuntimeError(f'Incorrect backend or pipeline error in {session}')
    if backend and source == 'sodium' and 'Sodium draw backend VK_INDIRECT' not in log:
        raise RuntimeError(f'Unexpected Sodium backend in {session}')
    if managed and 'Luciora WorldRenderer active' not in log:
        raise RuntimeError(f'Missing managed scene in {session}')
    if args.jfr and not (session / 'frame.jfr').stat().st_size:
        raise RuntimeError(f'Missing JFR profile in {session}')
    for window in ('steady', 'flight'):
        sample = result[window]
        if backend and not sample['gpuBatchesMean']:
            raise RuntimeError(f'Missing {window} GPU timings in {session}')
        if backend and source == 'sodium':
            check_terrain(sample, managed)
            print(f"{window}  " + "  ".join(
                f"{layer} {sample[layer + 'GpuNsMean']/1000:.1f} us "
                f"{sample[layer + 'IndicesMean']:.0f} indices / {sample[layer + 'RecordsMean']:.1f} subdraws"
                for layer in ('solid', 'cutout')), flush=True)
        if args.depth and not sample['depthGpuNsMean']:
            raise RuntimeError(f'Missing {window} depth timings in {session}')
        print(f"{window}  {sample['fps']:.1f} FPS  1% {sample['low1Fps']:.1f}  "
              f"CPU {sample['mainCpuNsMean']/1e6:.3f} ms  GPU {sample['gpuNsMean']/1e6:.3f} ms", flush=True)
    if args.jfr:
        with (session / 'jfr-samples.txt').open('wb') as samples:
            subprocess.run([spec['javaExecutable'], str(ROOT / 'tools/AuditSamples.java'), str(session / 'frame.jfr')],
                           stdout=samples, check=True)
    if args.capture and backend:
        exporter = args.capture.with_name(args.capture.name.replace('capture', 'csvexport'))
        if exporter.is_file():
            with (session / 'zones.csv').open('wb') as zones:
                subprocess.run([str(exporter), '-f', 'Luciora', str(session / 'frame.tracy')],
                               stdout=zones, check=True)
    write_json(session / 'verified.json', result)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--spec', type=Path, default=ROOT / 'build/native/launch-spec.json')
    parser.add_argument('--preset', type=Path, default=ROOT / 'tools/benchmarks/tideworn.json')
    parser.add_argument('--stage', type=Path, required=True)
    parser.add_argument('--name', default=datetime.now().strftime('audit-%Y%m%d-%H%M%S'))
    parser.add_argument('--rounds', type=int, default=2)
    parser.add_argument('--source', choices=SOURCES)
    parser.add_argument('--modes', nargs='+', choices=['reference', *[f'{m}-{b}' for m in ('m1', 'm2') for b in BACKENDS]],
                        default=['reference', *[f'm1-{b}' for b in BACKENDS]])
    parser.add_argument('--timeout', type=int, default=420)
    parser.add_argument('--capture', type=Path)
    parser.add_argument('--jfr', action='store_true')
    parser.add_argument('--page-mib', type=int, choices=[32, 64, 128], default=128)
    parser.add_argument('--index-pages', action='store_true')
    parser.add_argument('--depth', type=int, choices=[0, 1, 2, 4], default=0)
    args = parser.parse_args()
    if args.capture:
        args.capture = args.capture.resolve(strict=True)
    root = (OUTPUT / args.name).resolve()
    if args.rounds <= 0 or root.parent != OUTPUT.resolve() or root.name != args.name:
        parser.error('Specify a run name under build/benchmarks and positive rounds')
    if args.index_pages and (args.source != "sodium" or args.modes != ["m2-d3d12"]):
        parser.error("The pinned Vulkan device does not enable nonuniform storage-buffer indexing. Select --source sodium --modes m2-d3d12")
    if args.depth and any(not m.startswith('m2-') for m in args.modes):
        parser.error('Depth runs require M2')
    root.mkdir(parents=True, exist_ok=True)
    spec = read_json(args.spec)
    digest = hashlib.sha256()
    for role in ('luciora', 'lucioraHarness', 'sodium'):
        for entry in spec['mods'][role]:
            path = Path(entry)
            for file in [path] if path.is_file() else sorted(path.rglob('*')):
                if file.is_file():
                    digest.update(file.read_bytes())
    spec['classDigest'] = digest.hexdigest()
    stage = current_snapshot(Path(spec['nativeStageDirs']['Release']))
    manifest = verify_snapshot(stage)
    check_distribution(manifest)
    preset = read_json(args.preset)
    if not preset.get('commands') or len(preset.get('route', [])) < 2:
        raise ValueError('Expected fixed weather/time commands and a route')
    preset['save'] = str((ROOT / preset['save']).resolve(strict=True))
    preset['nativeBuildId'] = manifest['buildId']
    runs = []
    for run, source, mode in matrix(args.rounds, [args.source] if args.source else SOURCES, args.modes):
        if current_snapshot(Path(spec['nativeStageDirs']['Release'])) != stage:
            raise RuntimeError('Native stage changed during the benchmark')
        runs.append((source, mode, measure(args, spec, preset, run, source, mode)))
        write_json(root / 'audit.json', {f'{s}-{m}': value for (s, m), value in aggregate(runs).items()})


if __name__ == '__main__':
    main()
