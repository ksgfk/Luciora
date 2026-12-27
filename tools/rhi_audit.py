"""Run gated RenderPearl comparisons on the original benchmark save, one JVM at a time."""
import argparse
from contextlib import contextmanager
import csv
from datetime import datetime
import hashlib
import math
import os
from pathlib import Path
import re
from statistics import fmean, median
import subprocess
import time

from benchmark import (ROOT, OUTPUT, SOURCES, aggregate, cleanup_game_sandbox, matrix,
                       normalize_run_name, run_one, vanilla_modules)
from host_platform import HOST, process_options, terminate_process_tree
from native import check_distribution, current_snapshot, read_json, verify_snapshot, write_json

BACKENDS = ('vulkan', 'd3d12') if HOST.windows else ('vulkan',)


def terrain_flight(path):
    """Bucket build-free frames over the full route. Retired draw counters are window averages."""
    elapsed = 0
    previous = None
    buckets = {1030: [], 1040: []}
    middle = []
    with path.open(encoding='utf-8', newline='') as stream:
        for row in csv.DictReader(stream):
            ns = int(row['frameNs'])
            elapsed += ns
            draws = int(row['drawCalls']) - int(row['terrainMdi'])
            bucket = buckets.get(draws // 5 * 5)
            if previous == row['builds'] and bucket is not None:
                bucket.append(ns)
            previous = row['builds']
            if 15_000_000_000 <= elapsed < 30_000_000_000:
                row['nonMdiDraws'] = draws
                middle.append(row)
    if elapsed < 30_000_000_000 or not middle:
        return None
    times = sorted(int(row['frameNs']) for row in middle)
    result = dict(frames=len(times), fps=1e9 / fmean(times), p99Ms=times[math.ceil(.99 * len(times)) - 1] / 1e6,
                  low1Fps=1e9 / fmean(times[-math.ceil(.01 * len(times)):]),
                  buildFreeBuckets={str(k): dict(frames=len(v), medianMs=median(v) / 1e6 if v else None)
                                    for k, v in buckets.items()})
    for field in ('mainCpuNs', 'gpuNs', 'allocatedBytes', 'nonMdiDraws', 'bindCalls', 'terrainMdi', 'translucentGpuNs'):
        result[field + 'Mean'] = fmean(int(row[field]) for row in middle)
    for field in ('translucentMdi', 'translucentIndices', 'translucentRecords'):
        if field in middle[0]:
            result[field + 'Mean'] = fmean(int(row[field]) for row in middle)
    if 'translucentMdi' in middle[0] and 'gpuBatches' in middle[0]:
        batches = sum(int(row['gpuBatches']) for row in middle)
        if batches:
            result['translucentMdiPerBatch'] = sum(int(row['translucentMdi']) for row in middle) / batches
    for field in ('tapePooled', 'tapeFull', 'tapeBytesRejected', 'tapeRefsRejected',
                  'translucentIndexBytes', 'translucentOrderBytes', 'translucentUploadNs'):
        if field in middle[0]:
            result[field] = sum(int(row[field]) for row in middle)
    return result


def check_terrain(sample, managed, layered=True):
    """Compare totals over the window. A Java frame can retire zero or several GPU batches."""
    for layer in ('solid', 'cutout'):
        for field in ('Indices', 'Records') + (('GpuNs',) if layered else ()):
            if not sample.get(layer + field + 'Mean', 0) > 0:
                raise ValueError(f'Missing terrain {layer} {field}')
    parts = sum(sample[name + 'GpuNsMean'] for name in ('solid', 'cutout', 'translucent', 'otherWorld'))
    if not sample.get('worldGpuNsMean', 0) > 0 or not math.isclose(parts, sample['worldGpuNsMean']) or sample['otherWorldGpuNsMean'] < 0:
        raise ValueError('Inconsistent world GPU timings')
    if managed and not math.isclose(sample['solidRecordsMean'] + sample['cutoutRecordsMean'] + sample.get('translucentRecordsMean', 0), sample['terrainRecordsMean']):
        raise ValueError('Managed terrain subdraw count mismatch')


def pipeline_evidence(log, pipeline, oit):
    """Require the selected canvas to run and preserve registration time for comparison."""
    status = re.search(r'pipeline=luciora:' + re.escape(pipeline) + r' .*?pipelines=(\d+) registerNs=(\d+)', log)
    if not status:
        raise ValueError(f'Missing registration record for luciora:{pipeline}')
    linear = 'World canvas 0A linear' in log
    if pipeline == 'vanilla':
        expected = 'canvas=LDR passthrough'
    elif oit:
        expected = 'canvas=0B LDR Tiled OIT'
    else:
        expected = 'World canvas 0A linear'
    if expected not in log or linear != (pipeline == 'titan' and not oit):
        raise ValueError(f'Expected {expected}')
    return dict(pipeline='luciora:' + pipeline, pipelines=int(status[1]), registerNs=int(status[2]), linear=linear)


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
    pipeline = renderer if renderer in ('vanilla', 'titan') else None
    managed = renderer == 'm2' or pipeline is not None
    suffix = f'-k{args.depth}' if args.depth else ''
    root = OUTPUT / args.name
    session = root / f'{run}-{source}-{mode}{suffix}'
    config = dict(preset, source=source, mode='luciora-native' if backend else 'reference')
    flags = ['-Dluciora.harness.timings=true']
    identity = dict(config=config, mode=mode, jfr=args.jfr, profiler=bool(args.capture and backend),
                    depth=args.depth, classes=spec['classDigest'])
    local_spec = spec
    if backend:
        stage_root = args.stage.resolve()
        snapshot = current_snapshot(stage_root)
        manifest = verify_snapshot(snapshot)
        if manifest['configuration'] != 'Release' or manifest['profilerEnabled'] != bool(args.capture):
            raise ValueError('Expected a Release stage with profiling matched to --capture')
        runtime = manifest['components'].get('runtime')
        if runtime is None:
            raise ValueError('Expected a native stage containing components.runtime')
        identity.update(rhiBuildId=runtime['buildId'],
                        revision=runtime['dependencies']['radray']['commit'],
                        luisaCommit=runtime['dependencies']['luisa']['commit'])
        local_spec = dict(spec, nativeStageDirs={**spec['nativeStageDirs'], 'Release': str(stage_root)})
        flags.extend(['-Dluciora.rhi=' + backend, '-Dluciora.world.managed=' + str(managed).lower()])
    if pipeline:
        flags.append('-Dluciora.world.pipeline=luciora:' + pipeline)
    if args.exclusive or (pipeline and source == 'vanilla'):
        identity['exclusive'] = args.exclusive
        flags.append('-Dluciora.harness.exclusive=true')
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
    local = dict(local_spec, commonJvmArgs=[*local_spec['commonJvmArgs'], *flags])
    with capture(args.capture if backend else None, session):
        result = run_one(local, config, session, args.timeout, trace=True, cleanup_sandbox=False)
    log = (session / 'client.log').read_text(encoding='utf-8', errors='replace')
    if backend and (f'backend={backend} driver validation=false' not in log or '[error]' in log
                    or 'Cannot register pipeline' in log or 'Cannot prepare pipeline' in log):
        raise RuntimeError(f'Incorrect backend or pipeline error in {session}')
    if backend and source == 'sodium' and 'Sodium draw backend VK_INDIRECT' not in log:
        raise RuntimeError(f'Unexpected Sodium backend in {session}')
    if managed and source == 'vanilla' and 'Luciora WorldRenderer active' not in log:
        raise RuntimeError(f'Missing managed scene in {session}')
    if pipeline:
        evidence = pipeline_evidence(log, pipeline, config['improvedTransparency'])
        write_json(session / 'pipeline.json', evidence)
        print(f"{evidence['pipelines']} pipelines registered in {evidence['registerNs']/1e6:.3f} ms", flush=True)
    if managed and (args.exclusive or (pipeline and source == 'vanilla')) and 'Terrain epoch L3=true veto=none' not in log:
        raise RuntimeError(f'Missing L3 epoch in {session}')
    if args.jfr and not (session / 'frame.jfr').stat().st_size:
        raise RuntimeError(f'Missing JFR profile in {session}')
    if args.rebuild_only:
        burst = result['burst']
        if managed and source == 'vanilla' and (args.exclusive or pipeline):
            if not burst['stageCount'] or not burst['stageBytes'] or burst['stageLiveBytes']:
                raise RuntimeError(f'Incomplete L3 staging counters in {session}')
        print(f"rebuild {burst['rebuildWallMs']:.1f} ms  upload {burst['uploadMs']:.2f} ms  "
              f"staged {burst['stageCount']}  pooled {burst['stagePooled']}  "
              f"release {burst['stageReleaseNs']/1e6:.2f} ms  closes {burst['arenaCloses']}", flush=True)
    for window in (() if args.rebuild_only else ('steady', 'flight')):
        sample = result[window]
        if backend and not sample['gpuBatchesMean']:
            raise RuntimeError(f'Missing {window} GPU timings in {session}')
        if pipeline and source == 'vanilla' and not config['improvedTransparency']:
            check_terrain(sample, True, layered=pipeline == 'vanilla')
            if not 0 < sample['translucentMdiMean'] <= sample['translucentRecordsMean'] or not sample['translucentIndicesMean']:
                raise RuntimeError(f'Incomplete {window} translucent terrain coverage in {session}')
        if backend and source == 'sodium':
            check_terrain(sample, False, layered=True)
            print(f"{window}  " + "  ".join(
                f"{layer} {sample[layer + 'GpuNsMean']/1000:.1f} us "
                f"{sample[layer + 'IndicesMean']:.0f} indices / {sample[layer + 'RecordsMean']:.1f} subdraws"
                for layer in ('solid', 'cutout')), flush=True)
        if args.depth and not sample['depthGpuNsMean']:
            raise RuntimeError(f'Missing {window} depth timings in {session}')
        print(f"{window}  {sample['fps']:.1f} FPS  1% {sample['low1Fps']:.1f}  "
              f"CPU {sample['mainCpuNsMean']/1e6:.3f} ms  GPU {sample['gpuNsMean']/1e6:.3f} ms", flush=True)
    if pipeline and source == 'vanilla' and not args.rebuild_only:
        flight = terrain_flight(session / 'flight.csv')
        if flight:
            write_json(session / 'terrain-flight.json', flight)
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
    if not getattr(args, 'keep_sandbox', False):
        cleanup_game_sandbox(session)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--spec', type=Path, default=ROOT / 'build/native/launch-spec.json')
    parser.add_argument('--preset', type=Path, default=ROOT / 'tools/benchmarks/tideworn.json')
    parser.add_argument('--stage', type=Path, required=True)
    parser.add_argument('--name', default=None,
                        help='Run slug or canonical YYYY-MM-DD-<audit|trace|abba>-<slug> under benchmarks/')
    parser.add_argument('--rounds', type=int, default=2)
    parser.add_argument('--source', choices=SOURCES)
    parser.add_argument('--modes', nargs='+', choices=['reference', *[f'{m}-{b}' for m in ('m1', 'm2', 'vanilla', 'titan') for b in BACKENDS]],
                        default=['reference', *[f'm1-{b}' for b in BACKENDS]])
    parser.add_argument('--timeout', type=int, default=420)
    parser.add_argument('--capture', type=Path)
    parser.add_argument('--exclusive', action='store_true', help='Use the same pure vanilla classpath for all modes')
    parser.add_argument('--rebuild-only', action='store_true', help='Stop after the confirmed full-distance rebuild')
    parser.add_argument('--jfr', action='store_true')
    parser.add_argument('--depth', type=int, choices=[0, 1, 2, 4], default=0)
    parser.add_argument('--keep-sandbox', action='store_true',
                        help='Keep per-session game/ sandbox directories after successful verification')
    args = parser.parse_args()
    if args.capture:
        args.capture = args.capture.resolve(strict=True)
    default_kind = 'trace' if (args.capture or args.jfr) else 'audit'
    try:
        run_name = normalize_run_name(args.name, default_kind)
    except ValueError as failure:
        parser.error(str(failure))
    args.name = run_name
    root = (OUTPUT / run_name).resolve()
    if args.rounds <= 0 or root.parent != OUTPUT.resolve() or root.name != run_name:
        parser.error('Specify a valid run name under benchmarks and positive rounds')
    if args.depth and any(not m.startswith(('m2-', 'titan-')) for m in args.modes):
        parser.error('Depth runs require M2 or titan')
    root.mkdir(parents=True, exist_ok=True)
    spec = read_json(args.spec)
    if args.exclusive:
        if args.source != 'vanilla':
            parser.error('Pure vanilla runs require --source vanilla')
        vanilla_modules(spec)
    digest = hashlib.sha256()
    for role in ('luciora', 'lucioraHarness', 'sodium'):
        for entry in spec['mods'][role]:
            path = Path(entry)
            for file in [path] if path.is_file() else sorted(path.rglob('*')):
                if file.is_file():
                    digest.update(file.read_bytes())
    spec['classDigest'] = digest.hexdigest()
    stage_root = args.stage.resolve()
    stage = current_snapshot(stage_root)
    manifest = verify_snapshot(stage)
    if args.capture:
        if manifest['configuration'] != 'Release' or manifest['profilerEnabled'] is not True:
            raise ValueError('Expected a Release stage with profiling matched to --capture')
    else:
        check_distribution(manifest)
    if any('-' in m for m in args.modes) and 'runtime' not in manifest['components']:
        raise ValueError('Expected a native stage containing components.runtime')
    preset = read_json(args.preset)
    if not preset.get('commands') or len(preset.get('route', [])) < 2:
        raise ValueError('Expected fixed weather/time commands and a route')
    preset['save'] = str((ROOT / preset['save']).resolve(strict=True))
    if args.rebuild_only:
        preset['rebuildOnly'] = True
    preset['nativeBuildId'] = manifest['components']['scene']['buildId']
    runs = []
    for run, source, mode in matrix(args.rounds, [args.source] if args.source else SOURCES, args.modes):
        if current_snapshot(stage_root) != stage:
            raise RuntimeError('Native stage changed during the benchmark')
        runs.append((source, mode, measure(args, spec, preset, run, source, mode)))
        write_json(root / 'audit.json', {f'{s}-{m}': value for (s, m), value in aggregate(runs).items()})


if __name__ == '__main__':
    main()
