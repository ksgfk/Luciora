"""Run the same mounted world in isolated clients, then summarize per-run frame traces."""

import argparse
from contextlib import contextmanager
import csv
from datetime import datetime
import math
import os
import re
from pathlib import Path
from statistics import fmean, median
import subprocess
import time

from host_platform import (GpuMemory, file_lock, link_directory, process_memory, process_options,
                           remove_tree_safe, terminate_process_tree, unlink_directory)
from native import check_distribution, current_snapshot, read_json, verify_snapshot, write_json

ROOT = Path(__file__).resolve().parents[1]
OUTPUT = ROOT / 'benchmarks'
SOURCES = ('vanilla',)
MODES = ('reference', 'luciora-java', 'luciora-native')
BENCHMARK_KINDS = ('bypass', 'audit', 'trace', 'abba')
CANONICAL_RUN_NAME_RE = re.compile(r'^[0-9]{4}-[0-9]{2}-[0-9]{2}-(?:' + '|'.join(BENCHMARK_KINDS) + r')-[a-z0-9]+(?:-[a-z0-9]+)*$')
RUN_SLUG_RE = re.compile(r'^[a-z0-9]+(?:-[a-z0-9]+)*$')


def normalize_run_name(raw, default_kind, *, now=None):
    """Normalize a run name to YYYY-MM-DD-<kind>-<slug> using lowercase kebab-case."""
    if default_kind not in BENCHMARK_KINDS:
        raise ValueError(f'Unsupported benchmark kind: {default_kind}')
    stamp = now or datetime.now()
    if raw is None:
        return f"{stamp.strftime('%Y-%m-%d')}-{default_kind}-{stamp.strftime('%H%M%S')}"
    name = raw.strip()
    if CANONICAL_RUN_NAME_RE.fullmatch(name):
        return name
    if not RUN_SLUG_RE.fullmatch(name):
        raise ValueError(
            f'Invalid benchmark run name {raw!r}. '
            f'Use lowercase kebab-case slug or YYYY-MM-DD-<{"|".join(BENCHMARK_KINDS)}>-<slug>.'
        )
    for kind in BENCHMARK_KINDS:
        prefix = kind + '-'
        if name.startswith(prefix) and len(name) > len(prefix):
            return f"{stamp.strftime('%Y-%m-%d')}-{name}"
    return f"{stamp.strftime('%Y-%m-%d')}-{default_kind}-{name}"


def matrix(rounds, sources=SOURCES, modes=MODES):
    for number in range(1, rounds + 1):
        order = modes if number % 2 else modes[::-1]
        for mode in order:
            for source in sources if number % 2 else sources[::-1]:
                yield number, source, mode


@contextmanager
def mounted(save, game):
    if not (save / 'level.dat').is_file():
        raise ValueError(f'Missing original save: {save}')
    # Minecraft validates each world root and rejects a junction there. Mount the parent instead.
    link = game / 'saves'
    link.parent.mkdir(parents=True, exist_ok=True)
    with file_lock(save.parent / (save.name + '.luciora.lock')):
        # The game itself must take the session lock while running.
        with file_lock(save / 'session.lock', java_lock=True):
            link_directory(save.parent, link)
        try:
            if not (link / save.name).samefile(save):
                raise RuntimeError('Wrong benchmark mount')
            yield
        finally:
            unlink_directory(link)


def vanilla_modules(spec):
    # The Fabric rendering extensions attach to LevelRenderer even without Indigo.
    rendering = ('fabric-renderer-api-v1-', 'fabric-renderer-indigo-', 'fabric-rendering-v1-', 'fabric-model-loading-api-v1-')
    spec['baseClasspath'] = [p for p in spec['baseClasspath'] if not Path(p).name.startswith(rendering) and not re.match(r'fabric-api-[0-9]', Path(p).name)]
    # Loom's development jars already implement the missing optional rendering interfaces.
    loom = Path(os.environ.get('GRADLE_USER_HOME', Path.home() / '.gradle')) / 'caches' / 'fabric-loom'
    for i, path in enumerate(spec['baseClasspath']):
        match = re.fullmatch(r'minecraft-(clientOnly|common)-.*[.]jar', Path(path).name)
        if match:
            name = 'client-only' if match[1] == 'clientOnly' else 'common'
            vanilla = loom / Path(path).parent.name / f'minecraft-{name}.jar'
            if not vanilla.is_file():
                raise ValueError(f'Missing vanilla split jar: {vanilla}')
            spec['baseClasspath'][i] = str(vanilla)
            key = 'fabric.gameJarPath' + ('.client' if match[1] == 'clientOnly' else '')
            spec['commonSystemProperties'][key] = str(vanilla)


JAVA_ENV_STRIP = ('JAVA_TOOL_OPTIONS', 'JDK_JAVA_OPTIONS', '_JAVA_OPTIONS', 'CLASSPATH')
RETIRED_JVM_PROPERTIES = ('luciora.materialLut', 'luciora.harness.sodium')


def java_env():
    env = os.environ.copy()
    for key in JAVA_ENV_STRIP:
        env.pop(key, None)
    return env


def validate_launch_spec(spec):
    properties = spec.get('commonSystemProperties', {})
    if not isinstance(properties, dict) or any(not isinstance(key, str) or key.startswith('luciora.') for key in properties):
        raise ValueError('Unexpected launch properties')
    jvm_args = spec.get('commonJvmArgs', ())
    if (not isinstance(jvm_args, (list, tuple))
            or any(not isinstance(arg, str) or arg.startswith(('-Dluciora.', '@')) for arg in jvm_args)):
        raise ValueError('Unexpected Luciora or option-file JVM arguments in launch spec')
    main_class = spec.get('mainClass')
    if main_class is not None and (not isinstance(main_class, str) or main_class.startswith('@')):
        raise ValueError('Unexpected mainClass in launch spec')
    base_cp = spec.get('baseClasspath', ())
    if (not isinstance(base_cp, (list, tuple))
            or any(not isinstance(entry, str) or entry.startswith('@') for entry in base_cp)):
        raise ValueError('Unexpected baseClasspath entry in launch spec')
    mods = spec.get('mods', {})
    if (not isinstance(mods, dict)
            or any(not isinstance(paths, (list, tuple))
                   or any(not isinstance(path, str) or path.startswith('@') for path in paths)
                   for paths in mods.values())):
        raise ValueError('Unexpected mods entry in launch spec')
    return spec


def launch(spec, config, game, config_path, *, extra_jvm_args=()):
    mods = spec['mods']
    base = spec['baseClasspath']
    if any(set(base).intersection(paths) for paths in mods.values()):
        raise ValueError('Mod leaked onto base classpath')
    validate_launch_spec(spec)
    if any(not isinstance(arg, str) or arg.startswith('@')
           or any(arg == f'-D{prop}' or arg.startswith(f'-D{prop}=') for prop in RETIRED_JVM_PROPERTIES)
           for arg in extra_jvm_args):
        raise ValueError('Unsupported or retired JVM argument')
    source = config.get('source', 'vanilla')
    if source not in SOURCES:
        raise ValueError(f'Unsupported terrain source: {source}')
    groups = [mods['lucioraHarness']]
    if config['mode'] != 'reference':
        groups.append(mods['luciora'])
    classpath = base + [path for group in groups for path in group]
    properties = dict(spec['commonSystemProperties'])
    properties['fabric.classPathGroups'] = (os.pathsep * 2).join(os.pathsep.join(paths) for paths in groups)
    properties['luciora.harness.benchmark'] = str(config_path)
    if config['mode'] == 'luciora-native':
        properties['luciora.native.dir'] = spec['nativeStageDirs']['Release']
    return [spec['javaExecutable'], *spec['commonJvmArgs'], *extra_jvm_args, '-Xms4G', '-Xmx10G', '-XX:+UseG1GC',
            *[f'-D{k}={v}' for k, v in properties.items()], '-cp', os.pathsep.join(classpath),
            spec['mainClass'], *spec['commonProgramArgs'], '--gameDir', str(game), '--graphicsBackend', 'VULKAN',
            '--username', 'LucioraBench', '--width', str(config['width']), '--height', str(config['height'])]


def options(config):
    settings = {'renderDistance': config['distance'], 'simulationDistance': config['simulation'],
                'enableVsync': 'false', 'maxFps': 260, 'pauseOnLostFocus': 'false',
                'inactivityFpsLimit': '"minimized"', 'improvedTransparency': str(config['improvedTransparency']).lower(),
                'onboardAccessibility': 'false', 'fullscreen': 'false', 'ao': 'true'}
    return ''.join(f'{key}:{value}\n' for key, value in settings.items())


def sample(command, game, log, timeout, trace=None):
    peak = {}
    env = java_env()
    with log.open('wb') as output:
        process = subprocess.Popen(command, cwd=game, stdout=output, stderr=subprocess.STDOUT, env=env, **process_options())
        start = time.monotonic()
        deadline = start + timeout
        memory = []
        gpu = None
        try:
            if trace:
                gpu = GpuMemory(process.pid)
            while process.poll() is None:
                if time.monotonic() >= deadline:
                    raise TimeoutError(f'Client timeout, see {log}')
                values = process_memory(process.pid) or {}
                if gpu:
                    values.update(gpu.sample())
                    memory.append(dict(seconds=time.monotonic() - start, utcMs=time.time_ns() // 1_000_000, **values))
                for key, value in values.items():
                    peak[key] = max(peak.get(key, 0), value)
                time.sleep(0.2)
        finally:
            terminate_process_tree(process)
            if gpu:
                gpu.close()
                with trace.open('w', encoding='utf-8', newline='') as stream:
                    writer = csv.DictWriter(stream, list(dict.fromkeys(key for row in memory for key in row)))
                    writer.writeheader()
                    writer.writerows(memory)
    if process.returncode or not peak:
        raise RuntimeError(f'Client exit {process.returncode} or missing memory data, see {log}')
    return peak


def percentiles(values):
    ordered = sorted(values)
    return [ordered[math.ceil(len(ordered) * p / 100) - 1] for p in (50, 95, 99)]


def window(path, counters, mode):
    with path.open(encoding='utf-8', newline='') as stream:
        rows = [{key: int(value) for key, value in row.items()} for row in csv.DictReader(stream)]
    times = [row['frameNs'] / 1e6 for row in rows]
    if not times or min(times) <= 0:
        raise ValueError(f'Invalid frame timings: {path}')
    allocated = sum(row['allocatedBytes'] for row in rows)
    slow = sorted(times, reverse=True)[:math.ceil(len(times) / 100)]
    p50, p95, p99 = percentiles(times)
    result = dict(counters, frames=len(rows), seconds=sum(times) / 1000, fps=1000 / fmean(times), meanMs=fmean(times),
                  p50Ms=p50, p95Ms=p95, p99Ms=p99, low1Fps=1000 / fmean(slow), bytesFrame=allocated / len(rows),
                  mbSecond=allocated / sum(times) / 1000)
    if 'gpuBatches' in rows[0]:
        for field in list(rows[0])[list(rows[0]).index('mainCpuNs'):]:
            result[field + 'Mean'] = fmean(row[field] for row in rows)
        for field in ('waitNs', 'rdgNs', 'enqueueNs', 'syncNs', 'presentNs', 'prepareNs'):
            result[field + 'P99'] = percentiles(row[field] for row in rows)[-1]
    if mode != 'reference':
        for key in ('heaps', 'sections', 'faces'):
            result['visible' + key[0].upper() + key[1:]] = fmean(row[key] for row in rows)
        for name, fields in [('extract', ['extractNs']), ('submit', ['submitNs']), ('side', ['extractNs', 'submitNs'])]:
            values = [sum(row[key] for key in fields) / 1000 for row in rows]
            if min(values) <= 0:
                raise ValueError(f'Incomplete {name} telemetry in {path}')
            for p, value in zip((50, 95, 99), percentiles(values)):
                result[f'{name}P{p}Us'] = value
    return result


def summarize(directory, mode, peak, rebuild_only=False):
    raw = read_json(directory / 'measurements.json')
    mesh = raw['rebuild']
    if not mesh['workerSections'] or not mesh['workerFaces'] or not mesh['uploadCalls'] or not mesh['workerCpuNs']:
        raise ValueError(f'Incomplete burst counters: {directory}')
    result = {'memory': peak, 'burst': dict(mesh, chunks=raw['chunks'], rebuildWallMs=raw['rebuildWallMs'],
            confirmationMs=raw['confirmationMs'], workerMs=mesh['workerCpuNs'] / 1e6, uploadMs=mesh['uploadNs'] / 1e6,
            usSection=mesh['workerCpuNs'] / 1000 / mesh['workerSections'], usKFaces=mesh['workerCpuNs'] / mesh['workerFaces'])}
    if not rebuild_only:
        if raw['steady']['sections'] or not raw['flight']['sections']:
            raise ValueError(f'Invalid steady/streaming windows: {directory}')
        result.update({name: window(directory / (name + '.csv'), raw[name], mode) for name in ('steady', 'flight')})
    return result


def cleanup_game_sandbox(directory):
    game = directory / 'game'
    if not game.exists():
        return
    if os.path.lexists(game / 'saves'):
        raise RuntimeError(f'Refusing to remove benchmark sandbox while saves is still mounted: {game}')
    remove_tree_safe(game)


def run_one(spec, preset, directory, timeout, trace=False, *, cleanup_sandbox=True, extra_jvm_args=()):
    config = dict(preset, source=preset.get('source', 'vanilla'))
    game = directory / 'game'
    path = directory / 'config.json'
    command = launch(spec, config, game, path, extra_jvm_args=extra_jvm_args)
    game.mkdir(parents=True)
    write_json(path, config)
    (game / 'options.txt').write_text(options(config), encoding='utf-8')
    with mounted(Path(config['save']), game):
        peak = sample(command, game, directory / 'client.log', timeout,
                      directory / 'memory.csv' if trace else None)
    write_json(directory / 'memory.json', peak)
    result = summarize(directory, config['mode'], peak, config.get('rebuildOnly', False))
    if trace and (directory / 'windows.csv').is_file():
        with (directory / 'memory.csv').open(encoding='utf-8', newline='') as stream:
            samples = list(csv.DictReader(stream))
        with (directory / 'windows.csv').open(encoding='utf-8', newline='') as stream:
            for interval in csv.DictReader(stream):
                rows = [r for r in samples if int(interval['startMs']) <= int(r['utcMs']) < int(interval['endMs'])]
                for key in ('workingSetBytes', 'sampledGpuDedicatedBytes', 'sampledGpuCommittedBytes'):
                    values = [int(row[key]) for row in rows if row.get(key)]
                    if values:
                        stats = result[interval['phase']]
                        stats[key + 'Start'] = median(values[:5])
                        stats[key + 'Peak'] = max(values)
                        stats[key + 'End'] = median(values[-5:])
    write_json(directory / 'result.json', result)
    if cleanup_sandbox:
        cleanup_game_sandbox(directory)
    return result


def aggregate(runs):
    groups = {}
    for source, mode, result in runs:
        groups.setdefault((source, mode), []).append(result)
    return {key: {phase: {field: median(item[phase][field] for item in items) for field in values}
                  for phase, values in items[0].items()} for key, items in groups.items()}


def table(lines, rows, title, headings, fields):
    keys = ['source', 'mode', *fields.split()]
    lines.extend(['', '### ' + title, '', '| 来源 | 组合 | ' + headings + ' |', '|' + '---|' * len(keys)])
    for row in rows:
        values = [row.get(key, '—') for key in keys]
        lines.append('| ' + ' | '.join(f'{v:,.3f}' if isinstance(v, float) else str(v) for v in values) + ' |')


def report(directory, runs):
    summary = aggregate(runs)
    lines = ['# Tideworn 旁路开销', '', f'共 {len(runs)} 个独立进程。各列取同组运行的中位数，Δ 以同源 reference 为基准。'
             '两轮时中位数是两值的平均，帧数、GC 次数等可能出现小数。1% Low 为最慢 1% 帧平均耗时的倒数。', '',
             '详见 [CSV 汇总](summary.csv) 和 [JSON 汇总](summary.json)。每次运行的配置和逐帧数据位于对应子目录。']
    headings = {'burst': 'A 全视距重编', 'steady': 'B-1 零构网静止', 'flight': 'B-2 匀速飞行', 'memory': '进程内存'}
    rows = []
    for phase, heading in headings.items():
        lines.extend(['', '## ' + heading])
        current = []
        for (source, mode), values in summary.items():
            row = {'phase': phase, 'source': source, 'mode': mode, **values[phase]}
            baseline = summary.get((source, 'reference'))
            if baseline:
                for field in ('rebuildWallMs', 'workerMs', 'uploadMs', 'usKFaces', 'meanMs', 'fps', 'bytesFrame'):
                    if field in row:
                        ref = baseline[phase][field]
                        row[field + 'Delta'] = row[field] - ref
                        if ref:
                            row[field + 'DeltaPct'] = 100 * (row[field] / ref - 1)
            current.append(row)
        rows.extend(current)
        if phase == 'burst':
            lines.extend(['', '墙钟截至首次排空帧，另用 2 秒确认。构网 CPU 按后台工作线程累计，分母只含相应任务。'])
            table(lines, current, '重编和上传', '墙钟 ms | Δ ms | Δ % | 区段 | 面 | 上传 ms | Δ ms | Δ %',
                  'rebuildWallMs rebuildWallMsDelta rebuildWallMsDeltaPct sections faces uploadMs uploadMsDelta uploadMsDeltaPct')
            table(lines, current, '后台构网', 'CPU ms | Δ ms | Δ % | µs/段 | µs/千面 | 千面 Δ %',
                  'workerMs workerMsDelta workerMsDeltaPct usSection usKFaces usKFacesDeltaPct')
        elif phase == 'memory':
            table(lines, current, '完整进程生命周期', '峰值工作集 B | 私有内存采样峰值 B',
                  'peakWorkingSetBytes sampledPrivateBytes')
        else:
            table(lines, current, '帧循环', '帧数 | FPS | FPS Δ % | Mean ms | Δ ms | Δ % | P50 ms | P95 ms | P99 ms | 1% Low FPS',
                  'frames fps fpsDeltaPct meanMs meanMsDelta meanMsDeltaPct p50Ms p95Ms p99Ms low1Fps')
            table(lines, current, '工作量和主线程分配', '重编区段 | 重编面数 | B/帧 | Δ B/帧 | MB/s | GC 次 | GC ms',
                  'sections faces bytesFrame bytesFrameDelta mbSecond gcCount gcMs')
            side = [row for row in current if row['mode'] != 'reference']
            if side:
                table(lines, side, '可见资源（逐帧平均）', '物理缓冲 | 区段 | 面',
                      'visibleHeaps visibleSections visibleFaces')
                table(lines, side, '旁路主线程耗时（µs）', '提取 P50 | 提交 P50 | 同帧合计 P50 | P95 | P99',
                      'extractP50Us submitP50Us sideP50Us sideP95Us sideP99Us')
                lines.extend(['', '提交含帧封包和可选的同步 FFM 校验。同帧合计不含分散在绘制和模型处理中的钩子。'])
    write_json(directory / 'summary.json', rows)
    with (directory / 'summary.csv').open('w', newline='', encoding='utf-8') as stream:
        writer = csv.DictWriter(stream, fieldnames=list(dict.fromkeys(key for row in rows for key in row)))
        writer.writeheader()
        writer.writerows(rows)
    (directory / 'report.md').write_text('\n'.join(lines) + '\n', encoding='utf-8')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--spec', type=Path, default=ROOT / 'build/native/launch-spec.json')
    parser.add_argument('--preset', type=Path, default=ROOT / 'tools/benchmarks/tideworn.json')
    parser.add_argument('--rounds', type=int, default=2)
    parser.add_argument('--source', choices=SOURCES, default='vanilla')
    parser.add_argument('--mode', choices=MODES)
    parser.add_argument('--timeout', type=int, default=360)
    parser.add_argument('--name', default=None,
                        help='Run slug or canonical YYYY-MM-DD-bypass-<slug> under benchmarks/')
    parser.add_argument('--keep-sandbox', action='store_true',
                        help='Keep per-session game/ sandbox directories after successful runs')
    args = parser.parse_args()
    try:
        run_name = normalize_run_name(args.name, 'bypass')
    except ValueError as failure:
        parser.error(str(failure))
    directory = (OUTPUT / run_name).resolve()
    if args.rounds < 1 or directory.parent != OUTPUT.resolve() or directory.name != run_name:
        parser.error('Expected a positive round count and a valid run name under benchmarks')
    spec = validate_launch_spec(read_json(args.spec))
    stage = current_snapshot(Path(spec['nativeStageDirs']['Release']))
    manifest = verify_snapshot(stage)
    check_distribution(manifest)
    preset = read_json(args.preset)
    if (not preset.get('commands') or len(preset.get('route', [])) < 2
            or any(a == b for a, b in zip(preset['route'], preset['route'][1:]))
            or min(preset['steadySeconds'], preset['flightSeconds']) <= 0):
        raise ValueError('Expected world commands, a non-degenerate route and positive sampling durations')
    preset['save'] = str((ROOT / preset['save']).resolve(strict=True))
    preset['nativeBuildId'] = manifest['components']['scene']['buildId']
    directory.mkdir(parents=True, exist_ok=True)
    runs = []
    for number, source, mode in matrix(args.rounds, [args.source], [args.mode] if args.mode else MODES):
        config = dict(preset, source=source, mode=mode)
        folder = directory / f'{number}-{source}-{mode}'
        print(folder, flush=True)
        if folder.exists():
            if read_json(folder / 'config.json') != config:
                raise ValueError(f'Configuration mismatch: {folder}')
            if not (folder / 'result.json').exists():
                if folder.resolve().parent != directory or os.path.lexists(folder / 'game/saves'):
                    raise RuntimeError(f'Run directory is linked or still mounted: {folder}')
                folder.rename(directory / (folder.name + '.failed-' + str(time.time_ns())))
        if mode == 'luciora-native' and current_snapshot(Path(spec['nativeStageDirs']['Release'])) != stage:
            raise RuntimeError('Release stage changed during benchmark')
        result = (read_json(folder / 'result.json') if folder.exists()
                  else run_one(spec, config, folder, args.timeout, cleanup_sandbox=not args.keep_sandbox))
        runs.append((source, mode, result))
        report(directory, runs)
        print(f"Rebuild {result['burst']['rebuildWallMs']:.2f} ms, steady {result['steady']['fps']:.1f} FPS, "
              f"streaming {result['flight']['fps']:.1f} FPS", flush=True)


if __name__ == '__main__':
    main()
