"""Measure isolated Release scenes; opt into Tracy/JFR for separate diagnostic runs."""

import argparse
from contextlib import contextmanager, ExitStack
from datetime import datetime
import json
import math
import os
from pathlib import Path
import re
import shutil
import socket
import subprocess
import sys
import time
from gpu_memory import GpuMemory
from host_platform import (HOST, capture_connected, file_lock, link_directory, process_memory,
                           process_options, supported_backends, terminate_process_tree, unlink_directory)

ROOT = Path(__file__).resolve().parents[1]
LAUNCH_SPEC_PATH = ROOT / 'build/native/launch-spec.json'
DEFAULTS = {
    'outputDir': str(ROOT / 'build/benchmarks'), 'backend': supported_backends()[0],
    'warmupSeconds': 20, 'startupTimeoutSeconds': 180, 'shutdownTimeoutSeconds': 60,
    'captureTimeoutSeconds': 120, 'width': 1280, 'height': 720,
    'renderDistance': 32, 'simulationDistance': 8, 'jfrEnabled': False, 'terrainSubmission': 'auto',
    'vsync': False, 'maxFps': 260, 'presentationLatency': 'auto',
    'vanillaTerrainTiming': False, 'urpPreset': None, 'renderScale': None,
    'profilerEnabled': False, 'renderer': 'luciora', 'renderPipeline': None, 'hdrMode': 'auto', 'commands': [], 'clearBenchmarkEntities': False, 'screen': 'none', 'oit': False, 'playerMode': 'spectator',
}
PATH_KEYS = ('tracyCapture', 'world', 'optionsFile', 'outputDir')


def read_json(path):
    return json.loads(path.read_text(encoding='utf-8-sig'))


def write_json(path, value):
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')


def write_luciora_config(game_dir, *, rhi_validation, terrain_submission='auto', render_pipeline=None, presentation_latency=None, world_renderers=None):
    config_path = Path(game_dir) / 'config/luciora.json'
    config_path.parent.mkdir(parents=True, exist_ok=True)
    write_json(config_path, {
        'rhiValidation': bool(rhi_validation),
        'terrainSubmission': terrain_submission,
        **({'presentationLatency': presentation_latency} if presentation_latency is not None else {}),
        **({'renderPipeline': render_pipeline} if render_pipeline else {}),
        **({'worldRenderers': world_renderers} if world_renderers else {}),
    })
    return config_path


def resolve_mod_classpath(spec, include_luciora):
    harness_paths = list(spec['mods']['lucioraHarness'])
    if include_luciora:
        luciora_paths = list(spec['mods']['luciora'])
        classpath = list(spec['baseClasspath']) + luciora_paths + harness_paths
        groups = os.pathsep.join(luciora_paths) + (os.pathsep * 2) + os.pathsep.join(harness_paths)
    else:
        classpath = list(spec['baseClasspath']) + harness_paths
        groups = os.pathsep.join(harness_paths)
    return classpath, groups


def write_classpath_argfile(path, classpath):
    joined = os.pathsep.join(classpath).replace('\\', '\\\\').replace('"', '\\"')
    Path(path).write_text(f'-cp\n"{joined}"\n', encoding='utf-8')


def build_jvm_launch_command(spec, *, include_luciora, native_config=None, extra_jvm_args=(),
                             extra_system_properties=None, extra_program_args=(), classpath_argfile=None):
    if spec.get('schemaVersion') != 1:
        raise RuntimeError(f"Unsupported launch-spec schemaVersion: {spec.get('schemaVersion')}")
    classpath, groups = resolve_mod_classpath(spec, include_luciora)
    system_properties = dict(spec.get('commonSystemProperties', {}))
    system_properties['fabric.classPathGroups'] = groups
    if include_luciora and native_config is not None:
        system_properties['luciora.native.dir'] = spec['nativeStageDirs'][native_config]
    if extra_system_properties:
        system_properties.update(extra_system_properties)
    command = [spec['javaExecutable'], *spec.get('commonJvmArgs', ()), *extra_jvm_args]
    for key, value in system_properties.items():
        command.append(f'-D{key}={value}')
    if classpath_argfile is not None:
        write_classpath_argfile(classpath_argfile, classpath)
        command.append('@' + str(classpath_argfile))
    else:
        command.extend(['-cp', os.pathsep.join(classpath)])
    command.append(spec['mainClass'])
    command.extend(spec.get('commonProgramArgs', ()))
    command.extend(extra_program_args)
    return command


def number(value, name, minimum, maximum):
    if type(value) not in (int, float) or not math.isfinite(value) or not minimum <= value <= maximum:
        raise ValueError(f'{name} must be a finite number in [{minimum}, {maximum}]')
    return value


def load_config(path, capture_override=None, *, profiler_override=None, renderer_override=None):
    raw = read_json(path)
    if not isinstance(raw, dict):
        raise ValueError('Configuration must be a JSON object')
    unknown = raw.keys() - (DEFAULTS.keys() | set(PATH_KEYS) | {'route'})
    if unknown:
        raise ValueError(f'Unknown settings: {sorted(unknown)}')
    config = {**DEFAULTS, **raw}
    if capture_override:
        config['tracyCapture'] = str(Path(capture_override).resolve())
    if profiler_override is not None:
        config['profilerEnabled'] = profiler_override
    if renderer_override is not None:
        config['renderer'] = renderer_override
    for key in ('world', 'route') + (('tracyCapture',) if config['profilerEnabled'] else ()):
        if key not in config:
            raise ValueError(f'Missing setting: {key}')
    for key in PATH_KEYS:
        if key in config:
            if not isinstance(config[key], str) or not config[key].strip():
                raise ValueError(f'{key} must be a nonempty path')
            config[key] = str((path.parent / config[key]).resolve())
    if not (Path(config['world']) / 'level.dat').is_file():
        raise ValueError('world must name an existing singleplayer save directory containing level.dat')
    if Path(config['outputDir']).is_relative_to(Path(config['world'])):
        raise ValueError('outputDir cannot be inside the source world')
    for key in ('tracyCapture', 'optionsFile'):
        if key in config and (key != 'tracyCapture' or config['profilerEnabled']) and not Path(config[key]).is_file():
            raise ValueError(f'{key} does not exist: {config[key]}')
    if config['backend'] not in supported_backends():
        raise ValueError(f'Unsupported benchmark backend {config["backend"]!r} for {HOST.id}; choose from {supported_backends()}')
    if config['terrainSubmission'] not in ('auto', 'direct', 'indirect'):
        raise ValueError('terrainSubmission must be auto, direct or indirect')
    if config['presentationLatency'] not in ('auto', 'low', 'off', 'reflex', 'reflex_boost'):
        raise ValueError('presentationLatency must be auto, low, off, reflex or reflex_boost')
    if config['hdrMode'] not in ('auto', 'off', 'scrgb', 'hdr10'):
        raise ValueError('hdrMode must be auto, off, scrgb or hdr10')
    if config['renderPipeline'] == 'luciora:modern':
        config['renderPipeline'] = 'luciora:urp'
    if config['renderPipeline'] not in (None, 'luciora:vanilla', 'luciora:urp'):
        raise ValueError('renderPipeline must be luciora:vanilla or luciora:urp')
    if config['urpPreset'] is not None or config['renderScale'] is not None:
        if config['renderPipeline'] != 'luciora:urp':
            raise ValueError('urpPreset and renderScale require renderPipeline luciora:urp')
        if config['urpPreset'] not in (None, 'high', 'ultra', 'cinematic'):
            raise ValueError('urpPreset must be high, ultra or cinematic')
        if config['renderScale'] is not None:
            number(config['renderScale'], 'renderScale', 0.25, 1.0)
    if config['renderer'] not in ('luciora', 'vanilla'):
        raise ValueError('renderer must be luciora or vanilla')
    if config['renderer'] == 'vanilla' and config['backend'] != 'vulkan':
        raise ValueError('Vanilla reference uses Vulkan')
    if config['screen'] not in ('none', 'inventory', 'pause') or not isinstance(config['commands'], list) or any(not isinstance(c, str) for c in config['commands']):
        raise ValueError('Invalid benchmark scene screen or commands')
    if config['playerMode'] not in ('spectator', 'creative', 'survival'):
        raise ValueError('playerMode must be spectator, creative or survival')
    for key in ('jfrEnabled', 'profilerEnabled', 'oit', 'clearBenchmarkEntities', 'vsync', 'vanillaTerrainTiming'):
        if type(config[key]) is not bool:
            raise ValueError(f'{key} must be a boolean')
    if config['vanillaTerrainTiming'] and config['renderer'] != 'vanilla':
        raise ValueError('vanillaTerrainTiming requires the vanilla renderer')
    for key in ('warmupSeconds', 'startupTimeoutSeconds', 'shutdownTimeoutSeconds', 'captureTimeoutSeconds'):
        number(config[key], key, 0 if key == 'warmupSeconds' else 1, 86400)
    for key, minimum, maximum in (('width', 320, 7680), ('height', 240, 4320),
                                  ('renderDistance', 2, 32), ('simulationDistance', 5, 32), ('maxFps', 10, 260)):
        number(config[key], key, minimum, maximum)
        if type(config[key]) is not int:
            raise ValueError(f'{key} must be an integer')
    route = config['route']
    if not isinstance(route, list) or len(route) < 2:
        raise ValueError('route needs at least two points')
    previous = -1
    for index, point in enumerate(route):
        if not isinstance(point, dict) or point.keys() != {'seconds', 'x', 'y', 'z', 'yaw', 'pitch'}:
            raise ValueError(f'route[{index}] must contain seconds, x, y, z, yaw, pitch')
        seconds = number(point['seconds'], f'route[{index}].seconds', 0, 86400)
        if (index == 0 and seconds != 0) or seconds <= previous:
            raise ValueError('Route must start at 0 with strictly increasing seconds')
        previous = seconds
        for axis in ('x', 'z'):
            number(point[axis], f'route[{index}].{axis}', -29_999_984, 29_999_984)
        number(point['y'], f'route[{index}].y', -20_000_000, 20_000_000)
        number(point['yaw'], f'route[{index}].yaw', -360, 360)
        number(point['pitch'], f'route[{index}].pitch', -90, 90)
    return config


def gradle_command(*arguments, offline=False):
    java_home = os.environ.get('JAVA_HOME')
    java = str(Path(java_home) / 'bin' / HOST.executable_name('java')) if java_home else shutil.which('java')
    if not java:
        raise RuntimeError('Java is missing; configure JAVA_HOME or PATH')
    # Invoke the wrapper main directly so paths never pass through cmd.exe expansion.
    command = [java, '-Xmx64m', '-classpath', str(ROOT / 'gradle/wrapper/gradle-wrapper.jar'),
               'org.gradle.wrapper.GradleWrapperMain', '--console=plain', '--no-parallel',
               '--no-configuration-cache', '--no-daemon']
    if offline:
        command.append('--offline')
    return [*command, *arguments]


def build_gradle_args(config):
    args = ['harnessClasses']
    if config.get('renderer', 'luciora') == 'luciora':
        args.extend(['classes', 'clientClasses', 'generateShaderPack', 'nativeStageRelease'])
    args.append('writeLaunchSpec')
    if config.get('profilerEnabled', False):
        args.append('-Pluciora.build.profiler=true')
    return args


def build_benchmark_command(spec, config, session, run, *, classpath_argfile=None):
    is_luciora = config['renderer'] == 'luciora'
    extra_jvm_args = ['-da']
    if config.get('jfrEnabled', False):
        extra_jvm_args.append(
            '-XX:StartFlightRecording=name=Luciora,settings=profile,disk=true,dumponexit=true,maxsize=1g,filename='
            + str(session / 'session.jfr')
        )
    extra_system_properties = {
        'org.lwjgl.util.NoChecks': 'true',
        'org.lwjgl.util.NoFunctionChecks': 'true',
        'luciora.benchmark.config': str(session / 'benchmark.json'),
        'MC_DEBUG_ENABLED': 'true',
        'MC_DEBUG_DONT_SAVE_WORLD': 'true',
    }
    if config.get('vanillaTerrainTiming', False):
        extra_system_properties['luciora.benchmark.vanillaTerrainTiming'] = 'true'
    if is_luciora:
        # Explicit benchmark policies include the generic one-frame queue on Reflex-capable GPUs.
        extra_system_properties['luciora.presentation.hdrMode'] = config.get('hdrMode', 'auto')
        extra_system_properties['luciora.presentation.latency'] = config.get('presentationLatency', 'auto')
    extra_program_args = ['--gameDir', str(run), '--username', 'LucioraTest', '--quickPlaySingleplayer', Path(config['world']).name]
    backend = 'LUCIORA_' + config['backend'].upper() if is_luciora else 'VULKAN'
    extra_program_args.extend(['--graphicsBackend', backend])
    return build_jvm_launch_command(
        spec,
        include_luciora=is_luciora,
        native_config='Release' if is_luciora else None,
        extra_jvm_args=extra_jvm_args,
        extra_system_properties=extra_system_properties,
        extra_program_args=extra_program_args,
        classpath_argfile=classpath_argfile,
    )


@contextmanager
def locked_world(world):
    with ExitStack() as cleanup:
        try:
            cleanup.enter_context(file_lock(world / 'session.lock', java_lock=True))
        except OSError as error:
            raise RuntimeError('Source world is in use or cannot be locked') from error
        yield


def prepare_run(config, session):
    world = Path(config['world'])
    run = session / 'game'
    saves = run / 'saves'
    run.mkdir(parents=True)
    with locked_world(world):
        link_directory(world.parent, saves)
    options = {}
    if 'optionsFile' in config:
        for line in Path(config['optionsFile']).read_text(encoding='utf-8').splitlines():
            key, separator, value = line.partition(':')
            if separator:
                options[key] = value
    options.update({
        'enableVsync': str(config.get('vsync', False)).lower(), 'maxFps': str(config.get('maxFps', 260)),
        'pauseOnLostFocus': 'false', 'inactivityFpsLimit': '"minimized"',
        'fullscreen': 'false', 'exclusiveFullscreen': 'false', 'onboardAccessibility': 'false',
        'tutorialStep': 'none', 'startedCleanly': 'true', 'glDebugVerbosity': '0',
        'resourcePacks': '["vanilla"]', 'incompatibleResourcePacks': '[]',
        'overrideWidth': str(config['width']), 'overrideHeight': str(config['height']),
        'renderDistance': str(config['renderDistance']), 'simulationDistance': str(config['simulationDistance']),
    })
    (run / 'options.txt').write_text(''.join(f'{key}:{value}\n' for key, value in options.items()), encoding='utf-8')
    shutil.copyfile(run / 'options.txt', session / 'options.txt')
    if config.get('renderer', 'luciora') == 'luciora':
        urp = {field: config[key] for field, key in (('preset', 'urpPreset'), ('renderScale', 'renderScale'))
               if config.get(key) is not None}
        write_luciora_config(run, rhi_validation=False, terrain_submission=config['terrainSubmission'], render_pipeline=config.get('renderPipeline'),
                             presentation_latency=config.get('presentationLatency', 'auto'), world_renderers={'luciora:urp': urp} if urp else None)
    write_json(session / 'benchmark.json', config)
    return run


def check_capture_tool(path):
    probe = subprocess.run([str(path)], capture_output=True, timeout=15, **process_options())
    version = re.search(rb'tracy-capture (\d+\.\d+\.\d+)', probe.stdout + probe.stderr)
    header = (ROOT / 'external/RadRay/third_party/tracy/public/common/TracyVersion.hpp').read_text(encoding='utf-8')
    expected = '.'.join(re.search(rf'{part}\s*=\s*(\d+)', header).group(1) for part in ('Major', 'Minor', 'Patch'))
    if not version or version.group(1).decode() != expected:
        raise RuntimeError(f'tracyCapture must be the Tracy {expected} command-line capture executable')
    return expected


def check_payload(session, stage, profiler):
    current = read_json(stage / 'current.json')
    payload = stage / current['contentId']
    manifest = read_json(payload / 'native-manifest.json')
    if manifest.get('configuration') != 'Release' or manifest.get('platform') != HOST.id or manifest.get('crt') != HOST.crt('Release') or manifest.get('profilerEnabled') is not profiler:
        raise RuntimeError('Staged payload configuration, CRT or profiler identity does not match the measurement')
    shutil.copyfile(payload / 'native-manifest.json', session / 'native-manifest.json')


def presentation_at_route_start(native_log, backend):
    setup, route_started, _ = native_log.partition('Benchmark route started:')
    if not route_started:
        return None
    for line in reversed(setup.splitlines()):
        _, marker, state = line.partition('SurfacePresenter: ')
        if marker:
            fields = dict(re.findall(r'(\w+)=(\S+)', state))
            if fields.get('backend', '').lower() == backend.lower():
                return fields
    return None


def confirmed_backends(native_log, *, validation):
    """Require matching driver and device validation for every session of a backend."""
    drivers = {}
    ready = set()
    mismatched = set()
    for line in native_log.splitlines():
        environment = re.search(r'Environment: ready backend=(\w+) driver validation=(true|false)\b', line)
        if environment:
            drivers[environment[1].lower()] = environment[2] == 'true'
        device = re.search(r'DeviceContext: ready backend=(\w+) .* Direct queues=\d+ validation=(true|false)\b', line)
        if device:
            backend = device[1].lower()
            if drivers.get(backend) is validation and (device[2] == 'true') is validation:
                ready.add(backend)
            else:
                mismatched.add(backend)
    return ready - mismatched


def check_result(session, game_code, capture_code, jfr_enabled, profiler=True, renderer='luciora', backend=supported_backends()[0]):
    if game_code != 0 or capture_code != 0:
        raise RuntimeError(f'Process failed: game={game_code}, Tracy={capture_code}')
    client = read_json(session / 'client-result.json')
    if client.get('status') != 'completed' or client.get('routeNativeFrames', 0) <= 0:
        raise RuntimeError('Client did not complete native benchmark: ' + client.get('message', 'missing completion'))
    game_log = (session / 'game/logs/latest.log').read_text(encoding='utf-8', errors='replace')
    for marker in (('Luciora runtime destroyed', 'Luciora native environment destroyed', 'Luciora native library closed') if renderer == 'luciora' else ()):
        if marker not in game_log:
            raise RuntimeError(f'Game log is missing required evidence: {marker}')
    if 'Shutdown failure!' in game_log:
        raise RuntimeError('Native shutdown failed; inspect game log')
    for marker in ('Serialization errors:', 'Failed to decode value'):
        if marker in game_log:
            raise RuntimeError('Benchmark scene has invalid Minecraft input: ' + marker)
    native_log = (session / 'game.log').read_text(encoding='utf-8', errors='replace') if (session / 'game.log').exists() else ''
    expected = 'Vulkan' if renderer == 'vanilla' else 'Luciora'
    if f'Using graphics backend {expected},' not in game_log:
        raise RuntimeError(f'Client did not select the requested graphics backend {expected}')
    if renderer == 'luciora':
        if backend.lower() not in confirmed_backends(native_log, validation=False):
            raise RuntimeError(f'Missing device confirmation for {backend} with both validation layers off')
        applied = presentation_at_route_start(native_log, backend)
        if applied is not None:
            client['presentationApplied'] = applied
    for flag, expected in (('javaTracyLoaded', False), ('jfrRecording', jfr_enabled),
                           ('lwjglChecks', False), ('javaAssertions', False)):
        if client.get(flag) is not expected:
            raise RuntimeError(f'Benchmark requires {flag}={expected} in the client result')
    if '[critical]' in native_log or re.search(r'\[error\][^\n]*\r?\n(?:d3d12 validation|vk Validation|RHI validation)', native_log):
        raise RuntimeError('Native validation or abort in benchmark log')
    if profiler:
        trace = session / 'session.tracy'
        if not trace.is_file() or trace.stat().st_size < 16:
            raise RuntimeError('Tracy did not save a nonempty trace')
        capture_log = (session / 'capture.log').read_text(encoding='utf-8', errors='replace')
        if 'Instrumentation failure:' in capture_log:
            raise RuntimeError('Tracy reported an instrumentation failure; inspect capture.log')
        if 'Saving trace...' not in capture_log or 'done!' not in capture_log:
            raise RuntimeError('Tracy did not report successful trace serialization')
    if jfr_enabled:
        recording = session / 'session.jfr'
        if not recording.is_file() or recording.stat().st_size < 68:
            raise RuntimeError('JFR did not save a nonempty recording; inspect game.log')
        with recording.open('rb') as stream:
            if stream.read(4) != b'FLR\x00':
                raise RuntimeError('JFR recording has an invalid header; inspect game.log')
    return client


def run_benchmark(config, *, offline=False):
    profiler = config['profilerEnabled']
    version = check_capture_tool(Path(config['tracyCapture'])) if profiler else None
    session = Path(config['outputDir']) / datetime.now().strftime('%Y%m%d-%H%M%S-%f')
    session.mkdir(parents=True, exist_ok=False)
    print(f'Session: {session}', flush=True)
    summary = {'status': 'running', 'tracyVersion': version, 'configuration': 'Release',
               'nativeProfiler': profiler, 'rhiValidation': False, 'renderer': config['renderer'],
               'measurement': 'diagnostic' if profiler or config['jfrEnabled'] or config['vanillaTerrainTiming'] else 'primary',
               'jfrEnabled': config['jfrEnabled'], 'terrainSubmission': config['terrainSubmission']}
    game = capture = build = gpu_memory = None
    try:
        print('Opening source world and preparing isolated options...', flush=True)
        run = prepare_run(config, session)
        print('Building Release native payload, Java classes and launch spec (build.log)...', flush=True)
        with (session / 'build.log').open('wb') as log:
            build = subprocess.Popen(gradle_command(*build_gradle_args(config), offline=offline),
                                     cwd=ROOT, stdout=log, stderr=subprocess.STDOUT, **process_options())
            if build.wait(timeout=1800) != 0:
                raise RuntimeError('Build failed; see build.log (dependencies must be prepared explicitly)')
        spec = read_json(LAUNCH_SPEC_PATH)
        if config['renderer'] == 'luciora':
            check_payload(session, Path(spec['nativeStageDirs']['Release']), profiler)
        environment = os.environ.copy()
        if profiler:
            with socket.socket() as reservation:
                reservation.bind(('127.0.0.1', 0))
                port = reservation.getsockname()[1]
            environment['TRACY_PORT'] = str(port)
            summary['port'] = port
        for name in ('VK_INSTANCE_LAYERS', 'VK_LOADER_LAYERS_ENABLE', 'VK_LOADER_LAYERS_ALLOW'):
            environment.pop(name, None)
        environment['VK_LOADER_LAYERS_DISABLE'] = '~all~'
        summary['vulkanLayerFilter'] = environment['VK_LOADER_LAYERS_DISABLE']
        command = build_benchmark_command(spec, config, session, run, classpath_argfile=session / 'classpath.args')
        write_json(session / 'commands.json', {'game': command, 'capture': [config['tracyCapture'], '-a', '127.0.0.1',
                                                                        '-p', str(port), '-o', 'session.tracy'] if profiler else None})
        print(f'Starting {config["renderer"]}; profiler={profiler}...', flush=True)
        with (session / 'capture.log').open('wb') as capture_log, (session / 'game.log').open('wb') as game_log:
            # A relative ASCII trace name also works with Tracy's Windows narrow-character fopen.
            if profiler:
                capture = subprocess.Popen([config['tracyCapture'], '-a', '127.0.0.1', '-p', str(port), '-o', 'session.tracy'],
                                           cwd=session, stdout=capture_log, stderr=subprocess.STDOUT, **process_options())
            game = subprocess.Popen(command, cwd=run, env=environment, stdout=game_log,
                                    stderr=subprocess.STDOUT, **process_options())
            deadline = time.monotonic() + config['startupTimeoutSeconds'] + config['warmupSeconds'] + config['route'][-1]['seconds'] + config['shutdownTimeoutSeconds']
            connected = not profiler
            stopping = False
            client_pid = None
            summary['processMemory'] = {}
            while game.poll() is None:
                if client_pid is None and (session / 'client-start.json').exists():
                    try:
                        client_pid = read_json(session / 'client-start.json')['pid']
                        try:
                            gpu_memory = GpuMemory(client_pid)
                        except OSError as error:
                            summary['gpuMemoryUnavailable'] = str(error)
                    except (json.JSONDecodeError, KeyError):
                        pass
                if client_pid:
                    for name, value in (process_memory(client_pid) or {}).items():
                        summary['processMemory'][name] = max(value, summary['processMemory'].get(name, 0))
                    if gpu_memory:
                        for name, value in gpu_memory.sample().items():
                            summary['processMemory'][name] = max(value, summary['processMemory'].get(name, 0))
                if not connected and capture_connected(capture.pid, port):
                    connected = True
                    (session / 'capture.ready').touch()
                    print('Tracy connected; waiting for warmup and route completion...', flush=True)
                if profiler and capture.poll() is not None and not (session / 'client-result.json').exists():
                    raise RuntimeError('Tracy exited before the route completed; see capture.log')
                if not stopping and (session / 'client-result.json').exists():
                    stopping = True
                    deadline = min(deadline, time.monotonic() + config['shutdownTimeoutSeconds'])
                if time.monotonic() >= deadline:
                    raise TimeoutError('Game startup, route or shutdown timed out')
                time.sleep(0.25)
            if not connected:
                raise RuntimeError('Game exited before Tracy connected; see game.log')
            if profiler:
                print('Game exited; waiting for Tracy to finish saving...', flush=True)
                capture.wait(timeout=config['captureTimeoutSeconds'])
        summary['client'] = check_result(session, game.returncode, capture.returncode if profiler else 0,
                                         config['jfrEnabled'], profiler, config['renderer'], config['backend'])
        if config['vanillaTerrainTiming'] and not summary['client'].get('referenceTerrainSamples', 0):
            raise RuntimeError('The vanilla benchmark did not collect paired terrain timings')
        if summary['client'].get('vsync') is not config['vsync']:
            raise RuntimeError('Game applied a different VSync setting')
        if config['renderer'] == 'luciora':
            latency = config['presentationLatency']
            vsync = str(config['vsync']).lower()
            if f'latency={latency} vsync={vsync} ' not in summary['client'].get('presentationRequest', ''):
                raise RuntimeError('Window surface requested different presentation settings')
            applied = summary['client'].get('presentationApplied')
            pacing = {'auto': 'Auto', 'low': 'Enabled', 'off': 'Disabled', 'reflex': 'Reflex', 'reflex_boost': 'ReflexBoost'}[latency]
            effective = (pacing, 'Enabled') if latency in ('reflex', 'reflex_boost') else (pacing,)
            if applied is not None and (applied.get('requested', pacing) != pacing or applied.get('pacing') not in effective or applied.get('vsync') != vsync):
                raise RuntimeError(f'RadRay applied different presentation settings: {applied}')
        if profiler:
            summary['traceBytes'] = (session / 'session.tracy').stat().st_size
        if config['jfrEnabled']:
            summary['jfrBytes'] = (session / 'session.jfr').stat().st_size
        summary['status'] = 'completed'
        print(f"Saved: {session / 'client-result.json'}", flush=True)
        if config['jfrEnabled']:
            print(f"Saved: {session / 'session.jfr'}", flush=True)
    except (Exception, KeyboardInterrupt) as error:
        summary['status'] = 'failed'
        summary['error'] = str(error) or 'Interrupted'
        print(f"Benchmark failed: {summary['error']}", file=sys.stderr, flush=True)
        if game is not None and game.poll() is None:
            (session / 'stop.request').touch()
            print('Requesting normal game shutdown...', flush=True)
            try:
                game.wait(timeout=config['shutdownTimeoutSeconds'])
            except subprocess.TimeoutExpired:
                summary['forcedGameTermination'] = True
                terminate_process_tree(game)
        if capture is not None and capture.poll() is None:
            try:
                capture.wait(timeout=config['captureTimeoutSeconds'] if (session / 'capture.ready').exists() else 2)
            except subprocess.TimeoutExpired:
                summary['forcedCaptureTermination'] = True
                terminate_process_tree(capture)
    finally:
        if gpu_memory is not None:
            summary['gpuMemorySamples'] = gpu_memory.samples
            if not gpu_memory.samples:
                summary['gpuMemoryUnavailable'] = 'GPU Process Memory counters returned no valid samples for this client'
            gpu_memory.close()
        terminate_process_tree(build)
        terminate_process_tree(game)
        terminate_process_tree(capture)
        link = session / 'game/saves'
        if link.is_dir() and link.resolve() == Path(config['world']).parent:
            unlink_directory(link)
        summary['finishedAt'] = datetime.now().astimezone().isoformat()
        write_json(session / 'summary.json', summary)
    return 0 if summary['status'] == 'completed' else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--config', type=Path, required=True, help='JSON config; relative paths resolve against its directory')
    parser.add_argument('--tracy-capture', help='Override capture executable path (relative to current directory)')
    parser.add_argument('--profiler', action=argparse.BooleanOptionalAction, default=None, help='Override Tracy instrumentation; enable only for a diagnostic run')
    parser.add_argument('--renderer', choices=['luciora', 'vanilla'], help='Override renderer; vanilla requires Vulkan')
    parser.add_argument('--jfr', action=argparse.BooleanOptionalAction, default=None, help='Override JVM profile recording in session.jfr')
    parser.add_argument('--offline', action='store_true', help='Use only the local Gradle dependency cache')
    parser.add_argument('--check', action='store_true', help='Validate configuration and print resolved settings without building or launching')
    args = parser.parse_args()
    try:
        config = load_config(args.config.resolve(), args.tracy_capture, profiler_override=args.profiler, renderer_override=args.renderer)
        if args.jfr is not None:
            config['jfrEnabled'] = args.jfr
        if args.check:
            print(json.dumps(config, ensure_ascii=False, indent=2))
            return 0
        return run_benchmark(config, offline=args.offline)
    except (OSError, ValueError, RuntimeError, subprocess.SubprocessError) as error:
        print(f'Benchmark error: {error}', file=sys.stderr)
        return 1


if __name__ == '__main__':
    sys.exit(main())
