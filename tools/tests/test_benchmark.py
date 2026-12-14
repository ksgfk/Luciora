import json
import os
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import benchmark
import fetch_radray
import native as native_tool
from shader_pack import COMMON_SHADER_HEADERS, INPUT_INDEX_PATH, SRP_BUILD_PATH, SRP_DEFAULT_PATH, SRP_PROGRAMS_PATH


def sample_launch_spec():
    return {
        'schemaVersion': 1,
        'javaExecutable': 'C:/jdk25/bin/java.exe',
        'mainClass': 'net.fabricmc.loader.impl.launch.knot.KnotClient',
        'commonJvmArgs': ['--enable-native-access=ALL-UNNAMED'],
        'commonSystemProperties': {
            'fabric.development': 'true',
            'fabric.gameJarPath': 'C:/mc/common.jar',
        },
        'commonProgramArgs': ['--assetIndex', '26.3-34', '--assetsDir', 'C:/assets', '--version', '26.3'],
        'baseClasspath': ['C:/libs/mc.jar', 'C:/libs/loader.jar'],
        'mods': {
            'luciora': ['C:/repo/build/classes/java/client', 'C:/repo/build/resources/main'],
            'lucioraHarness': ['C:/repo/build/classes/java/harness', 'C:/repo/build/resources/harness'],
        },
        'nativeStageDirs': {
            'Debug': 'C:/repo/build/native/stage/windows-x86_64/Debug',
            'Release': 'C:/repo/build/native/stage/windows-x86_64/Release',
        },
    }


class BenchmarkCompletionTest(unittest.TestCase):
    def test_driver_and_device_validation_must_agree_for_each_backend(self):
        environment = '[info] Environment: ready backend=Vulkan driver validation=true\n'
        device = '[info] DeviceContext: ready backend=Vulkan GPU=test Direct queues=1 validation=true\n'
        self.assertEqual({'vulkan'}, benchmark.confirmed_backends(environment + device, validation=True))
        self.assertFalse(benchmark.confirmed_backends(environment + device, validation=False))
        for log in (device, environment, environment.replace('Vulkan', 'D3D12') + device,
                    environment.replace('true', 'false') + device, environment + device.replace('true', 'false'),
                    environment + device + environment + device.replace('true', 'false')):
            with self.subTest(log=log):
                self.assertFalse(benchmark.confirmed_backends(log, validation=True))

    def test_presentation_uses_last_configuration_of_selected_backend_before_route(self):
        log = ('[info] SurfacePresenter: backend=Vulkan pacing=Disabled vsync=true wait=off\n'
               '[info] SurfacePresenter: backend=Vulkan pacing=Enabled vsync=false wait=unavailable buffers=4\n'
               '[info] SurfacePresenter: backend=D3D12 pacing=Auto vsync=true wait=dxgi-waitable\n'
               '[INFO] Benchmark route started: 60 seconds\n'
               '[info] SurfacePresenter: backend=Vulkan pacing=Auto vsync=true wait=vulkan-present-wait2\n')
        self.assertEqual({'backend': 'Vulkan', 'pacing': 'Enabled', 'vsync': 'false', 'wait': 'unavailable', 'buffers': '4'},
                         benchmark.presentation_at_route_start(log, 'vulkan'))
        self.assertIsNone(benchmark.presentation_at_route_start('DeviceContext: ready backend=VULKAN\nBenchmark route started: 60 seconds', 'vulkan'))
        self.assertIsNone(benchmark.presentation_at_route_start('[info] SurfacePresenter: backend=Vulkan wait=off', 'vulkan'))

    def test_run_opens_source_world_and_isolates_options_and_luciora_config(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            world = root / 'maps/source map'
            world.mkdir(parents=True)
            (world / 'level.dat').write_bytes(b'world')
            session = root / 'session'
            run = benchmark.prepare_run(
                {**benchmark.DEFAULTS, 'world': str(world), 'backend': 'vulkan', 'terrainSubmission': 'indirect',
                 'vsync': True, 'presentationLatency': 'low', 'maxFps': 120, 'renderPipeline': 'luciora:urp'},
                session,
            )
            link = run / 'saves'
            self.assertTrue((link / world.name).samefile(world))
            benchmark.unlink_directory(link)
            self.assertEqual((world / 'level.dat').read_bytes(), b'world')
            self.assertEqual((session / 'options.txt').read_bytes(), (run / 'options.txt').read_bytes())
            luciora_cfg = json.loads((run / 'config/luciora.json').read_text(encoding='utf-8'))
            self.assertIn('enableVsync:true', (session / 'options.txt').read_text().splitlines())
            self.assertIn('maxFps:120', (session / 'options.txt').read_text().splitlines())
            self.assertEqual({'rhiValidation': False, 'terrainSubmission': 'indirect', 'presentationLatency': 'low', 'renderPipeline': 'luciora:urp'}, luciora_cfg)

    def test_urp_cost_controls_reach_the_isolated_client(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            world = root / 'maps/source'
            world.mkdir(parents=True)
            (world / 'level.dat').write_bytes(b'world')
            config = root / 'route.json'
            site = dict(x=0, y=64, z=0, yaw=0, pitch=0)
            options = dict(world='maps/source', outputDir='results', renderPipeline='luciora:urp',
                           urpPreset='cinematic', renderScale=.67, route=[dict(site, seconds=t) for t in (0, 1)])
            benchmark.write_json(config, options)
            run = benchmark.prepare_run(benchmark.load_config(config), root / 'session')
            try:
                applied = benchmark.read_json(run / 'config/luciora.json')
                self.assertEqual({'luciora:urp': {'preset': 'cinematic', 'renderScale': .67}}, applied['worldRenderers'])
                self.assertTrue((run / 'saves/source').samefile(world))
            finally:
                benchmark.unlink_directory(run / 'saves')
            for key, value in [('renderScale', 0), ('renderScale', True), ('renderScale', 1.01),
                               ('urpPreset', 'ulrta'), ('renderPipeline', 'luciora:vanilla')]:
                with self.subTest(key=key, value=value), self.assertRaises(ValueError):
                    benchmark.write_json(config, {**options, key: value})
                    benchmark.load_config(config)

    def test_completion_requires_frames_and_resource_shutdown_without_checkpoints(self):
        with tempfile.TemporaryDirectory() as directory:
            session = Path(directory)
            logs = session / 'game/logs'
            logs.mkdir(parents=True)
            shutdown = 'Luciora runtime destroyed\nLuciora native environment destroyed\nLuciora native library closed\n'
            (logs / 'latest.log').write_text('Using graphics backend Luciora, using drivers: test\n' + shutdown)
            backend = benchmark.DEFAULTS['backend'].upper()
            (session / 'game.log').write_text(f'Environment: ready backend={backend} driver validation=false\n'
                                              f'DeviceContext: ready backend={backend} GPU=test Direct queues=1 validation=false\n')
            result = {'status': 'completed', 'routeNativeFrames': 12, 'javaTracyLoaded': False,
                      'jfrRecording': False, 'lwjglChecks': False, 'javaAssertions': False}
            (session / 'client-result.json').write_text(json.dumps(result))
            (session / 'session.tracy').write_bytes(bytes(32))
            (session / 'capture.log').write_text('Saving trace... done!')
            self.assertEqual(result, benchmark.check_result(session, 0, 0, False))
            result['routeNativeFrames'] = 0
            (session / 'client-result.json').write_text(json.dumps(result))
            with self.assertRaisesRegex(RuntimeError, 'did not complete'):
                benchmark.check_result(session, 0, 0, False)
            result['routeNativeFrames'] = 12
            (session / 'client-result.json').write_text(json.dumps(result))
            (logs / 'latest.log').write_text('Luciora runtime destroyed\n')
            with self.assertRaisesRegex(RuntimeError, 'missing required evidence'):
                benchmark.check_result(session, 0, 0, False)

    def test_scene_decode_fallback_is_not_a_successful_benchmark(self):
        with tempfile.TemporaryDirectory() as directory:
            session = Path(directory)
            (session / 'game/logs').mkdir(parents=True)
            (session / 'game/logs/latest.log').write_text('Serialization errors: missing block id')
            (session / 'client-result.json').write_text(json.dumps({'status': 'completed', 'routeNativeFrames': 10}))
            with self.assertRaisesRegex(RuntimeError, 'invalid Minecraft input'):
                benchmark.check_result(session, 0, 0, False, False, 'vanilla')

    def test_gradle_offline_does_not_change_task_order(self):
        tasks = ['clientClasses', 'generateShaderPack', 'nativeStageDebug']
        original = benchmark.gradle_command(*tasks)
        self.assertNotIn('--offline', original)
        self.assertEqual(original[:-len(tasks)] + ['--offline', *tasks], benchmark.gradle_command(*tasks, offline=True))

    def test_build_gradle_args_and_direct_launch_isolate_vanilla_and_luciora(self):
        self.assertEqual(['harnessClasses', 'classes', 'clientClasses', 'generateShaderPack', 'nativeStageRelease', 'writeLaunchSpec'],
                         benchmark.build_gradle_args({'renderer': 'luciora', 'profilerEnabled': False}))
        self.assertEqual(['harnessClasses', 'classes', 'clientClasses', 'generateShaderPack', 'nativeStageRelease',
                          'writeLaunchSpec', '-Pluciora.build.profiler=true'],
                         benchmark.build_gradle_args({'renderer': 'luciora', 'profilerEnabled': True}))
        self.assertEqual(['harnessClasses', 'writeLaunchSpec'],
                         benchmark.build_gradle_args({'renderer': 'vanilla', 'profilerEnabled': False}))

        spec = sample_launch_spec()
        with tempfile.TemporaryDirectory() as directory:
            session = Path(directory)
            run = session / 'game'
            vanilla_cmd = benchmark.build_benchmark_command(spec, {**benchmark.DEFAULTS, 'world': str(session / 'test'), 'renderer': 'vanilla', 'backend': 'vulkan'}, session, run)
            self.assertEqual(spec['javaExecutable'], vanilla_cmd[0])
            self.assertIn('--graphicsBackend', vanilla_cmd)
            self.assertIn('VULKAN', vanilla_cmd)
            self.assertIn('-da', vanilla_cmd)
            self.assertFalse(any(arg.startswith('-Dluciora.native.dir=') for arg in vanilla_cmd))
            cp = vanilla_cmd[vanilla_cmd.index('-cp') + 1]
            self.assertNotIn('build/classes/java/client', cp)
            self.assertIn('build/classes/java/harness', cp)
            groups = next(arg for arg in vanilla_cmd if arg.startswith('-Dfabric.classPathGroups='))
            self.assertNotIn('build/classes/java/client', groups)
            self.assertNotIn(os.pathsep * 2, groups)

            luciora_cmd = benchmark.build_benchmark_command(spec, {**benchmark.DEFAULTS, 'world': str(session / 'test'), 'renderer': 'luciora', 'jfrEnabled': True, 'presentationLatency': 'low'}, session, run)
            self.assertIn('-Dluciora.native.dir=' + spec['nativeStageDirs']['Release'], luciora_cmd)
            self.assertIn('-Dluciora.presentation.latency=low', luciora_cmd)
            self.assertTrue(any(arg.startswith('-XX:StartFlightRecording=') for arg in luciora_cmd))
            for command in (vanilla_cmd, luciora_cmd):
                self.assertIn('-DMC_DEBUG_DONT_SAVE_WORLD=true', command)
                self.assertIn('-DMC_DEBUG_ENABLED=true', command)
                self.assertEqual('test', command[command.index('--quickPlaySingleplayer') + 1])
            self.assertEqual('LUCIORA_' + benchmark.DEFAULTS['backend'].upper(), luciora_cmd[luciora_cmd.index('--graphicsBackend') + 1])
            luciora_cp = luciora_cmd[luciora_cmd.index('-cp') + 1]
            self.assertIn('build/classes/java/client', luciora_cp)
            self.assertIn('build/classes/java/harness', luciora_cp)
            luciora_groups = next(arg for arg in luciora_cmd if arg.startswith('-Dfabric.classPathGroups='))
            self.assertIn(os.pathsep * 2, luciora_groups)

    def test_primary_reference_does_not_require_native_shutdown_or_tracy(self):
        with tempfile.TemporaryDirectory() as directory:
            session = Path(directory)
            (session / 'game/logs').mkdir(parents=True)
            (session / 'game/logs/latest.log').write_text('Using graphics backend Vulkan, using drivers: test\n')
            result = {'status': 'completed', 'routeNativeFrames': 10, 'javaTracyLoaded': False, 'jfrRecording': False,
                      'lwjglChecks': False, 'javaAssertions': False}
            (session / 'client-result.json').write_text(json.dumps(result))
            self.assertEqual(result, benchmark.check_result(session, 0, 0, False, False, 'vanilla'))
            (session / 'client-result.json').write_text(json.dumps({**result, 'javaTracyLoaded': True}))
            with self.assertRaisesRegex(RuntimeError, 'javaTracyLoaded'):
                benchmark.check_result(session, 0, 0, False, False, 'vanilla')
            (session / 'game/logs/latest.log').write_text('Using graphics backend OpenGL, using drivers: test\n')
            with self.assertRaisesRegex(RuntimeError, 'did not select'):
                benchmark.check_result(session, 0, 0, False, False, 'vanilla')

    def test_fetch_radray_proxy_precedence_and_direct_default(self):
        with tempfile.TemporaryDirectory() as directory:
            workspace = Path(directory)
            self.assertIsNone(fetch_radray.resolve_proxy(None, workspace, {}))
            self.assertEqual('http://env:8080', fetch_radray.resolve_proxy(None, workspace, {'HTTPS_PROXY': 'http://env:8080'}))
            (workspace / 'local.properties').write_text('# comment\nproxy=http://127.0.0.1:10808\n', encoding='utf-8')
            self.assertEqual('http://127.0.0.1:10808', fetch_radray.resolve_proxy(None, workspace, {'HTTPS_PROXY': 'http://env:8080'}))
            self.assertEqual('socks5://cli:1080', fetch_radray.resolve_proxy('socks5://cli:1080', workspace, {'HTTPS_PROXY': 'http://env:8080'}))

    def test_verify_package_rejects_profiler_enabled_release_manifest(self):
        import hashlib
        import zipfile
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            jar_path = root / 'bad-profiler.jar'
            repo = Path(__file__).resolve().parents[2]
            dll_bytes = b'fake-dll'
            lic_bytes = b'MIT'
            manifest = {
                'schemaVersion': 3,
                'platform': 'windows-x86_64',
                'abiVersion': native_tool.ABI_VERSION,
                'abiInfoSize': 248,
                'configuration': 'Release',
                'toolchain': 'Clang-test',
                'crt': 'MD',
                'radrayDirty': False,
                'profilerEnabled': True,
                'buildId': '0' * 64,
                'radrayCommit': 'a' * 40,
                'files': [{'path': 'lucioraruntime.dll', 'size': len(dll_bytes), 'sha256': hashlib.sha256(dll_bytes).hexdigest()}],
                'companions': [{'path': 'dxcompiler.dll', 'size': len(dll_bytes), 'sha256': hashlib.sha256(dll_bytes).hexdigest()}],
                'licenses': [{'path': 'licenses/' + path, 'size': len(lic_bytes), 'sha256': hashlib.sha256(lic_bytes).hexdigest()}
                             for path in ('RadRay/LICENSE', 'radray_dxc/LICENSE.TXT', 'radray_dxc/ThirdPartyNotices.txt')],
            }
            with zipfile.ZipFile(jar_path, 'w') as zf:
                zf.writestr('fabric.mod.json', json.dumps({'id': 'luciora'}))
                for header in COMMON_SHADER_HEADERS:
                    zf.write(repo / f'native/shaders/common/{header}.hlsli', f'assets/luciora/luciora/shaders/common/{header}.hlsli')
                for header in native_tool.RADRAY_SHADER_HEADERS:
                    zf.writestr(f'assets/radray/luciora/shaders/{header}.hlsli', b'// fixture')
                zf.write(repo / SRP_BUILD_PATH, SRP_DEFAULT_PATH)
                for resource in (INPUT_INDEX_PATH, SRP_PROGRAMS_PATH):
                    zf.write(repo / 'src/client/resources' / resource, resource)
                zf.writestr('natives/windows-x86_64/native-manifest.json', json.dumps(manifest))
                zf.writestr('natives/windows-x86_64/lucioraruntime.dll', dll_bytes)
                zf.writestr('natives/windows-x86_64/dxcompiler.dll', dll_bytes)
                zf.writestr('META-INF/licenses/luciora-native/RadRay/LICENSE', lic_bytes)
            with self.assertRaisesRegex(RuntimeError, 'profiler'):
                native_tool.verify_package(jar_path)
