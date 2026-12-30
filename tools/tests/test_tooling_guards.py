from contextlib import redirect_stderr, redirect_stdout
import io
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import benchmark
from benchmark import JAVA_ENV_STRIP
from host_platform import HOST, default_parallel, default_toolchain, local_property
import rhi_audit
import rhi_overlap
from rhi_report import reduce_runs
import scene_gate
from scene_gate import classes_digest


class ToolingGuardsTest(unittest.TestCase):
    def test_local_properties_defaults_for_toolchain_and_parallel(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            self.assertEqual(default_toolchain(root), HOST.toolchains[0])
            self.assertEqual(default_parallel(root), 8)
            alt = HOST.toolchains[-1]
            (root / 'local.properties').write_text(
                f'# comment\nlucioraNativeToolchain={alt}\nparallel=12\n',
                encoding='utf-8')
            self.assertEqual(default_toolchain(root), alt)
            self.assertEqual(default_parallel(root), 12)
            self.assertEqual(local_property(root, 'missing', 'fallback'), 'fallback')
            (root / 'local.properties').write_text('lucioraNativeToolchain=bogus\nparallel=0\n', encoding='utf-8')
            with self.assertRaises(ValueError):
                default_toolchain(root)
            with self.assertRaises(ValueError):
                default_parallel(root)

    def test_rhi_report_skips_mixed_sessions_and_accepts_steady_only(self):
        with tempfile.TemporaryDirectory() as directory:
            folder = Path(directory)
            missing_id = folder / 'missing-identity'
            missing_id.mkdir()
            (missing_id / 'verified.json').write_text('{}', encoding='utf-8')

            no_source = folder / 'missing-source'
            no_source.mkdir()
            (no_source / 'identity.json').write_text(json.dumps({'mode': 'm1'}), encoding='utf-8')
            (no_source / 'verified.json').write_text(json.dumps({'steady': {'fpsMean': 60}}), encoding='utf-8')

            steady_only = folder / 'rebuild-only'
            steady_only.mkdir()
            (steady_only / 'identity.json').write_text(
                json.dumps({'config': {'source': 'vanilla'}, 'mode': 'm2-vulkan'}),
                encoding='utf-8')
            (steady_only / 'verified.json').write_text(
                json.dumps({'steady': {'rigidQuadsMean': 10, 'gpuRigidQuadsMean': 10}}),
                encoding='utf-8')

            table, memory, fits = reduce_runs([folder])
            self.assertEqual(len(table), 1)
            self.assertEqual(table[0]['window'], 'steady')
            self.assertEqual(table[0]['depth'], 0)
            self.assertIs(table[0]['profiled'], False)
            self.assertEqual(table[0]['rigidInstancedPct'], 100)
            self.assertEqual(memory, [])
            self.assertEqual(fits, [])

    def test_scene_gate_classes_digest_tracks_single_jar_files(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            jar = root / 'luciora.jar'
            harness_jar = root / 'harness.jar'
            extra_jar = root / 'extra.jar'
            jar.write_bytes(b'first-jar-bytes')
            harness_jar.write_bytes(b'harness-v1')
            extra_jar.write_bytes(b'extra-v1')
            spec = {'mods': {'luciora': [str(jar)], 'lucioraHarness': [str(harness_jar)]}}

            digest_a = classes_digest(spec)
            spec_with_extra = {'mods': {**spec['mods'], 'sodium': [str(extra_jar)]}}
            self.assertEqual(digest_a, classes_digest(spec_with_extra))
            extra_jar.write_bytes(b'extra-v2')
            self.assertEqual(digest_a, classes_digest(spec_with_extra))

            harness_jar.write_bytes(b'harness-v2')
            digest_b = classes_digest(spec)
            self.assertNotEqual(digest_a, digest_b)

            jar.write_bytes(b'second-jar-bytes')
            self.assertNotEqual(digest_b, classes_digest(spec))

    def test_rhi_overlap_skips_sessions_without_flight_window(self):
        with tempfile.TemporaryDirectory() as directory:
            folder = Path(directory)
            rebuild = folder / 'rebuild-only'
            rebuild.mkdir()
            (rebuild / 'verified.json').write_text(json.dumps({'steady': {'fpsMean': 60}}), encoding='utf-8')
            (rebuild / 'frame.tracy').write_bytes(b'dummy')
            with patch.object(sys, 'argv', ['rhi_overlap.py', 'tool', str(folder)]):
                with self.assertRaises(SystemExit) as exited:
                    rhi_overlap.main()
            self.assertEqual(exited.exception.code, 2)

    def test_rhi_audit_validates_and_records_cli_stage_only(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            cli_stage = root / 'cli-stage'
            cli_stage.mkdir()
            cli_snapshot = cli_stage / ('a' * 64)
            spec_path = root / 'spec.json'
            spec_path.write_text(json.dumps({
                'mods': {'luciora': [], 'lucioraHarness': []},
                'nativeStageDirs': {'Release': str(root / 'missing-default-release')},
            }), encoding='utf-8')
            preset_path = root / 'preset.json'
            save_dir = root / 'save'
            save_dir.mkdir()
            preset_path.write_text(json.dumps({
                'commands': ['weather clear'], 'route': [[0, 0, 0], [1, 0, 0]], 'save': str(save_dir),
            }), encoding='utf-8')
            capture_tool = root / 'capture.exe'
            capture_tool.write_bytes(b'')
            manifest = {
                'configuration': 'Release',
                'profilerEnabled': True,
                'components': {'scene': {'buildId': 'b' * 64}, 'runtime': {'buildId': 'c' * 64}},
            }
            seen = {}

            def fake_measure(parsed, _spec, preset, _run, source, _mode):
                seen['nativeBuildId'] = preset['nativeBuildId']
                seen['runName'] = parsed.name
                seen['source'] = source
                return {'burst': {}, 'memory': {}}

            with (patch.object(rhi_audit, 'OUTPUT', root / 'benchmarks'),
                  patch.object(rhi_audit, 'current_snapshot', return_value=cli_snapshot),
                  patch.object(rhi_audit, 'verify_snapshot', return_value=manifest),
                  patch.object(rhi_audit, 'measure', side_effect=fake_measure),
                  patch.object(rhi_audit, 'aggregate', return_value={}),
                  patch.object(rhi_audit, 'write_json'),
                  patch.object(sys, 'argv', [
                      'rhi_audit.py', '--spec', str(spec_path), '--preset', str(preset_path),
                      '--stage', str(cli_stage), '--name', 'audit-test-stage', '--rounds', '1',
                      '--modes', 'vanilla-vulkan', '--capture', str(capture_tool),
                  ])):
                rhi_audit.main()
            self.assertEqual(seen['nativeBuildId'], 'b' * 64)
            self.assertEqual(seen['source'], 'vanilla')
            self.assertTrue(seen['runName'].endswith('-audit-test-stage'))
            self.assertTrue((root / 'benchmarks' / seen['runName']).is_dir())

            seen.clear()
            with (patch.object(rhi_audit, 'OUTPUT', root / 'benchmarks'),
                  patch.object(rhi_audit, 'current_snapshot', return_value=cli_snapshot),
                  patch.object(rhi_audit, 'verify_snapshot', return_value=manifest),
                  patch.object(rhi_audit, 'measure', side_effect=fake_measure),
                  patch.object(rhi_audit, 'aggregate', return_value={}),
                  patch.object(rhi_audit, 'write_json'),
                  patch.object(sys, 'argv', [
                      'rhi_audit.py', '--spec', str(spec_path), '--preset', str(preset_path),
                      '--stage', str(cli_stage), '--rounds', '1',
                      '--source', 'vanilla', '--modes', 'vanilla-vulkan', '--capture', str(capture_tool),
                  ])):
                rhi_audit.main()
            self.assertIsInstance(seen['runName'], str)
            self.assertIn('-trace-', seen['runName'])
            self.assertTrue((root / 'benchmarks' / seen['runName']).is_dir())

            with (patch.object(rhi_audit, 'OUTPUT', root / 'benchmarks'),
                  patch.object(rhi_audit, 'current_snapshot', return_value=cli_snapshot),
                  patch.object(rhi_audit, 'verify_snapshot', return_value=manifest),
                  patch.object(sys, 'argv', [
                      'rhi_audit.py', '--spec', str(spec_path), '--preset', str(preset_path),
                      '--stage', str(cli_stage), '--name', 'audit-test-stage', '--rounds', '1',
                      '--source', 'vanilla', '--modes', 'vanilla-vulkan',
                  ])):
                with self.assertRaises(RuntimeError):
                    rhi_audit.main()

            with (patch.object(sys, 'argv', [
                      'rhi_audit.py', '--spec', str(spec_path), '--preset', str(preset_path),
                      '--stage', str(cli_stage), '--source', 'sodium',
                  ]),
                  redirect_stderr(io.StringIO())):
                with self.assertRaises(SystemExit) as exited:
                    rhi_audit.main()
            self.assertEqual(exited.exception.code, 2)
            with self.assertRaises(ValueError):
                rhi_audit.measure(None, {}, {}, 1, 'sodium', 'reference')

    def test_scene_gate_uses_cli_stage_without_requiring_debug_stage(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            cli_stage = root / 'rhi-stage'
            cli_stage.mkdir()
            cli_snapshot = cli_stage / ('d' * 64)
            spec_path = root / 'spec.json'
            spec_path.write_text(json.dumps({
                'mods': {'luciora': [], 'lucioraHarness': []},
                'nativeStageDirs': {'Debug': str(root / 'missing-debug-stage'), 'Release': ''},
            }), encoding='utf-8')
            manifest = {
                'components': {
                    'scene': {'buildId': '1' * 64},
                    'runtime': {'buildId': '2' * 64, 'dependencies': {'luisa': {'commit': '3' * 40}}},
                },
            }
            captured = {}

            def fake_run(spec, run_dir, source, *_args):
                captured['release'] = spec['nativeStageDirs']['Release']
                captured['marker_dir'] = run_dir
                captured['source'] = source

            with (patch.object(scene_gate, 'ROOT', root),
                  patch.object(scene_gate, 'current_snapshot', return_value=cli_snapshot) as mock_snap,
                  patch.object(scene_gate, 'verify_snapshot', return_value=manifest),
                  patch.object(scene_gate, 'run', side_effect=fake_run),
                  patch.object(sys, 'argv', [
                      'scene_gate.py', '--spec', str(spec_path), '--name', 'gate-test-stage',
                      '--fixture', 'scene-test-stage', '--backend', 'vulkan', '--pipeline', 'titan',
                      '--stage', str(cli_stage), '--single', 'native',
                  ])):
                scene_gate.main()
            mock_snap.assert_called_once_with(cli_stage.resolve())
            self.assertEqual(captured['release'], str(cli_stage.resolve()))
            self.assertEqual(captured['source'], 'vanilla')
            identity = json.loads((captured['marker_dir'] / 'vanilla-native-False.json').read_text(encoding='utf-8'))
            self.assertEqual(identity['scene'], str(cli_snapshot))
            self.assertEqual(identity['rhi'], '2' * 64)
            self.assertNotIn('lut', identity)

    def test_scene_gate_rejects_removed_sodium_and_lut_flags(self):
        for bad_args in (
            ['scene_gate.py', '--name', 'x', '--source', 'sodium'],
            ['scene_gate.py', '--name', 'x', '--conflict', 'sodium-source'],
            ['scene_gate.py', '--name', 'x', '--lut', 'gcd'],
        ):
            with self.subTest(args=bad_args), patch.object(sys, 'argv', bad_args), redirect_stderr(io.StringIO()):
                with self.assertRaises(SystemExit) as exited:
                    scene_gate.main()
                self.assertEqual(exited.exception.code, 2)

        with self.assertRaises(ValueError):
            scene_gate.run({}, Path('.'), 'sodium', 'native', False, 'mojang', None, False)

    def test_scene_gate_launch_omits_sodium_and_material_lut_properties(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            game = root / 'runs/scene-check'
            game.mkdir(parents=True)
            out_dir = root / 'out'
            out_dir.mkdir()
            stage = root / 'stage'
            stage.mkdir()
            spec = {
                'javaExecutable': 'java',
                'mainClass': 'Knot',
                'baseClasspath': ['mc.jar'],
                'commonJvmArgs': ['--enable-native-access=ALL-UNNAMED', '-XX:StackShadowPages=32'],
                'commonSystemProperties': {},
                'commonProgramArgs': [],
                'nativeStageDirs': {'Release': str(stage)},
                'mods': {'luciora': ['luciora.jar'], 'lucioraHarness': ['harness.jar']},
                'pipeline': 'titan',
                'terrainRegression': True,
                'depth': 2,
            }
            launched = {}

            def fake_sample(command, _game, log_path, _timeout):
                launched['command'] = command
                log_path.write_text(
                    'backend=vulkan driver validation=true\n'
                    'pipeline=luciora:titan\n'
                    'Terrain epoch L3=true veto=none\n'
                    'World canvas 0A linear\n'
                    'Luciora WorldRenderer active\n'
                    'Regression P1-01 verified\n'
                    'Regression P1-02 verified\n'
                    'Regression P1-03 verified\n'
                    'Regression P1-04 verified\n'
                    'Regression P2-04 verified\n'
                    'Terrain regression complete\n',
                    encoding='utf-8',
                )

            with (patch.object(scene_gate, 'GAME', game),
                  patch.object(scene_gate, 'sample', side_effect=fake_sample)):
                scene_gate.run(spec, out_dir, 'vanilla', 'native', False, 'vulkan', stage, True)
            self.assertFalse(any(arg.startswith('-Dluciora.harness.sodium=') for arg in launched['command']))
            self.assertFalse(any(arg.startswith('-Dluciora.materialLut=') for arg in launched['command']))
            self.assertIn('--enable-native-access=ALL-UNNAMED', launched['command'])
            self.assertIn('-Dluciora.world.pipeline=luciora:titan', launched['command'])
            self.assertIn('-Dluciora.harness.depthPasses=2', launched['command'])
            self.assertEqual(spec['commonJvmArgs'], ['--enable-native-access=ALL-UNNAMED', '-XX:StackShadowPages=32'])

            visual_calls = []
            spec_path = root / 'spec.json'
            spec_path.write_text(json.dumps({
                'javaExecutable': 'java',
                'mainClass': 'Knot',
                'baseClasspath': ['mc.jar'],
                'commonJvmArgs': ['--enable-native-access=ALL-UNNAMED', '-XX:StackShadowPages=32'],
                'commonSystemProperties': {},
                'commonProgramArgs': [],
                'nativeStageDirs': {'Debug': str(stage), 'Release': str(stage)},
                'mods': {'luciora': ['luciora.jar'], 'lucioraHarness': ['harness.jar']},
            }), encoding='utf-8')
            manifest = {
                'components': {
                    'scene': {'buildId': '1' * 64},
                    'runtime': {'buildId': '2' * 64, 'dependencies': {'luisa': {'commit': '3' * 40}}},
                },
            }

            def fake_subprocess_run(command, **kwargs):
                visual_calls.append((command, kwargs.get('env')))

            poison_env = {
                'JAVA_TOOL_OPTIONS': '-Dluciora.harness.sodium=true',
                'JDK_JAVA_OPTIONS': '-Dluciora.harness.pbr=false',
                '_JAVA_OPTIONS': '-Dluciora.materialLut=gcd',
                'CLASSPATH': 'poison.jar',
                'LUCIORA_KEEP_ENV': 'ok',
            }
            with (patch.dict(os.environ, poison_env, clear=False),
                  patch.object(scene_gate, 'ROOT', root),
                  patch.object(scene_gate, 'current_snapshot', return_value=stage / ('a' * 64)),
                  patch.object(scene_gate, 'verify_snapshot', return_value=manifest),
                  patch.object(scene_gate, 'run'),
                  patch.object(scene_gate.subprocess, 'run', side_effect=fake_subprocess_run),
                  patch.object(sys, 'argv', [
                      'scene_gate.py', '--spec', str(spec_path), '--name', 'gate-visual-check',
                      '--fixture', 'scene-visual-check', '--backend', 'vulkan', '--pipeline', 'titan',
                      '--stage', str(stage), '--managed',
                  ])):
                scene_gate.main()
            self.assertEqual(len(visual_calls), 1)
            visual_command, visual_env = visual_calls[0]
            self.assertFalse(any(arg.startswith('-Dluciora.harness.sodium=') for arg in visual_command))
            self.assertIn('dev.luciora.harness.SceneVisualCheck', visual_command)
            self.assertIsInstance(visual_env, dict)
            for key in JAVA_ENV_STRIP:
                self.assertNotIn(key, visual_env)
            self.assertEqual(visual_env['LUCIORA_KEEP_ENV'], 'ok')

    def test_launch_spec_rejects_retired_jvm_args_before_resume_or_launch(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            stage = root / 'stage'
            stage.mkdir()
            snapshot = stage / ('a' * 64)
            manifest = {
                'configuration': 'Release',
                'profilerEnabled': False,
                'components': {
                    'scene': {'buildId': '1' * 64},
                    'runtime': {
                        'buildId': '2' * 64,
                        'dependencies': {
                            'radray': {'commit': '4' * 40, 'dirty': False},
                            'luisa': {'commit': '3' * 40},
                        },
                    },
                },
            }
            base_spec = {
                'javaExecutable': 'java',
                'mainClass': 'Knot',
                'baseClasspath': ['mc.jar'],
                'commonJvmArgs': ['--enable-native-access=ALL-UNNAMED'],
                'commonSystemProperties': {},
                'commonProgramArgs': [],
                'nativeStageDirs': {'Debug': str(stage), 'Release': str(stage)},
                'mods': {'luciora': [], 'lucioraHarness': []},
            }
            # Seed a cached scene_gate resume marker so validation must reject the spec before --resume short-circuits.
            probe_dir = root / 'build/probes/gate-resume'
            probe_dir.mkdir(parents=True)
            fixture_dir = root / 'runs/scene-resume'
            fixture_dir.mkdir(parents=True)
            cached_identity = {
                'classes': classes_digest(base_spec),
                'pipeline': 'titan',
                'fixture': str(fixture_dir.resolve()),
                'backend': 'vulkan',
                'managed': True,
                'scene': str(snapshot),
                'rhi': '2' * 64,
                'luisaCommit': '3' * 40,
            }
            (probe_dir / 'vanilla-native-False.json').write_text(json.dumps(cached_identity), encoding='utf-8')

            for label, override in (
                ('jvm-lut', {'commonJvmArgs': [*base_spec['commonJvmArgs'], '-Dluciora.materialLut=gcd']}),
                ('jvm-sodium-true', {'commonJvmArgs': [*base_spec['commonJvmArgs'], '-Dluciora.harness.sodium=true']}),
                ('jvm-sodium-bare', {'commonJvmArgs': [*base_spec['commonJvmArgs'], '-Dluciora.harness.sodium']}),
                ('jvm-argfile', {'commonJvmArgs': [*base_spec['commonJvmArgs'], '@options.txt']}),
                ('jvm-escaped-argfile', {'commonJvmArgs': [*base_spec['commonJvmArgs'], '@@options.txt']}),
                ('prop-lut', {'commonSystemProperties': {'luciora.materialLut': 'gcd'}}),
            ):
                spec_path = root / f'poison-{label}.json'
                spec_path.write_text(json.dumps({**base_spec, **override}), encoding='utf-8')
                with (self.subTest(scene_gate=label),
                      patch.object(scene_gate, 'ROOT', root),
                      patch.object(scene_gate, 'current_snapshot', return_value=snapshot),
                      patch.object(scene_gate, 'verify_snapshot', return_value=manifest),
                      patch.object(scene_gate, 'run') as mock_run,
                      patch.object(sys, 'argv', [
                          'scene_gate.py', '--spec', str(spec_path), '--name', 'gate-resume',
                          '--fixture', 'scene-resume', '--backend', 'vulkan', '--pipeline', 'titan',
                          '--stage', str(stage), '--managed', '--single', 'native', '--resume',
                      ])):
                    with self.assertRaises(ValueError):
                        scene_gate.main()
                    mock_run.assert_not_called()

            # benchmark.main() and rhi_audit.main() must also reject poisoned specs before creating run folders.
            save_dir = root / 'save'
            save_dir.mkdir()
            preset_path = root / 'preset.json'
            preset_path.write_text(json.dumps({
                'commands': ['weather clear'], 'route': [[0, 0, 0], [1, 0, 0]], 'save': str(save_dir),
                'steadySeconds': 15, 'flightSeconds': 45,
            }), encoding='utf-8')
            for label, bad_arg in (('retired-prop', '-Dluciora.materialLut=gcd'), ('argfile', '@options.txt')):
                poison_spec_path = root / f'audit-poison-spec-{label}.json'
                poison_spec_path.write_text(json.dumps({
                    **base_spec,
                    'commonJvmArgs': ['--enable-native-access=ALL-UNNAMED', bad_arg],
                }), encoding='utf-8')
                with (self.subTest(benchmark_main=label),
                      patch.object(benchmark, 'OUTPUT', root / 'benchmarks'),
                      patch.object(sys, 'argv', [
                          'benchmark.py', '--spec', str(poison_spec_path), '--preset', str(preset_path),
                          '--name', 'bypass-poison', '--rounds', '1',
                      ])):
                    with self.assertRaises(ValueError):
                        benchmark.main()
                self.assertFalse((root / 'benchmarks').exists())
                with (self.subTest(rhi_audit_main=label),
                      patch.object(rhi_audit, 'OUTPUT', root / 'benchmarks'),
                      patch.object(sys, 'argv', [
                          'rhi_audit.py', '--spec', str(poison_spec_path), '--preset', str(preset_path),
                          '--stage', str(stage), '--name', 'audit-poison', '--rounds', '1', '--modes', 'vanilla-vulkan',
                      ])):
                    with self.assertRaises(ValueError):
                        rhi_audit.main()
                self.assertFalse((root / 'benchmarks').exists())

            # Direct rhi_audit.measure() must reject poisoned specs and otherwise forward flags via extra_jvm_args.
            for bad_arg in ('-Dluciora.harness.sodium=true', '@options.txt'):
                with self.subTest(rhi_audit_measure=bad_arg), self.assertRaises(ValueError):
                    rhi_audit.measure(None, {**base_spec, 'commonJvmArgs': [bad_arg]},
                                      {}, 1, 'vanilla', 'reference')

            audit_root = root / 'benchmarks' / 'audit-extra-flags'
            audit_root.mkdir(parents=True)
            recorded = {}

            def fake_run_one(local_spec, config, session, timeout, *, trace=False, cleanup_sandbox=True, extra_jvm_args=()):
                recorded['commonJvmArgs'] = list(local_spec['commonJvmArgs'])
                recorded['extra_jvm_args'] = list(extra_jvm_args)
                recorded['source'] = config['source']
                (session / 'client.log').write_text('', encoding='utf-8')
                (session / 'frame.jfr').write_bytes(b'jfr')
                return {
                    'burst': {
                        'rebuildWallMs': 10.0, 'uploadMs': 1.0, 'stageCount': 1,
                        'stagePooled': 1, 'stageReleaseNs': 1000, 'arenaCloses': 0,
                    },
                    'memory': {},
                }

            jfr_envs = []

            def fake_jfr_run(_command, **kwargs):
                jfr_envs.append(kwargs.get('env'))

            fake_args = type('Args', (), dict(
                name='audit-extra-flags', depth=0, jfr=True, capture=None, stage=stage,
                exclusive=False, timeout=60, rebuild_only=True, keep_sandbox=True,
            ))()
            clean_spec = {**base_spec, 'classDigest': 'abc'}
            with (patch.dict(os.environ, {'JAVA_TOOL_OPTIONS': '-Dluciora.harness.sodium=true'}, clear=False),
                  patch.object(rhi_audit, 'OUTPUT', root / 'benchmarks'),
                  patch.object(rhi_audit, 'run_one', side_effect=fake_run_one),
                  patch.object(rhi_audit.subprocess, 'run', side_effect=fake_jfr_run),
                  redirect_stdout(io.StringIO())):
                rhi_audit.measure(fake_args, clean_spec, {'improvedTransparency': False}, 1, 'vanilla', 'reference')
            self.assertEqual(recorded['commonJvmArgs'], ['--enable-native-access=ALL-UNNAMED'])
            self.assertEqual(recorded['extra_jvm_args'], [
                '-Dluciora.harness.timings=true',
                '-XX:StartFlightRecording=filename=../frame.jfr,settings=profile,dumponexit=true',
            ])
            self.assertEqual(recorded['source'], 'vanilla')
            self.assertEqual(len(jfr_envs), 1)
            self.assertNotIn('JAVA_TOOL_OPTIONS', jfr_envs[0])

    def test_scene_gate_reserves_runtime_spec_fields_and_validates_direct_run_inputs(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            stage = root / 'stage'
            stage.mkdir()
            snapshot = stage / ('a' * 64)
            manifest = {
                'components': {
                    'scene': {'buildId': '1' * 64},
                    'runtime': {'buildId': '2' * 64, 'dependencies': {'luisa': {'commit': '3' * 40}}},
                },
            }
            base_spec = {
                'javaExecutable': 'java',
                'mainClass': 'Knot',
                'baseClasspath': ['mc.jar'],
                'commonJvmArgs': ['--enable-native-access=ALL-UNNAMED'],
                'commonSystemProperties': {},
                'commonProgramArgs': [],
                'nativeStageDirs': {'Debug': str(stage), 'Release': str(stage)},
                'mods': {'luciora': ['luciora.jar'], 'lucioraHarness': ['harness.jar']},
            }
            probe_dir = root / 'build/probes/gate-reserved'
            probe_dir.mkdir(parents=True)
            fixture_dir = root / 'runs/scene-reserved'
            fixture_dir.mkdir(parents=True)
            cached_identity = {
                'classes': classes_digest(base_spec),
                'pipeline': 'titan',
                'fixture': str(fixture_dir.resolve()),
                'backend': 'vulkan',
                'managed': True,
                'scene': str(snapshot),
                'rhi': '2' * 64,
                'luisaCommit': '3' * 40,
            }
            marker = probe_dir / 'vanilla-native-False.json'
            marker.write_text(json.dumps(cached_identity), encoding='utf-8')

            # Incoming launch specs must not inject reserved scene runtime fields under omitted --depth,
            # explicit --depth 0, or --resume with a matching cached marker.
            for label, override, extra_cli in (
                ('depth-omitted', {'depth': 4}, []),
                ('depth-explicit-zero', {'depth': 4}, ['--depth', '0']),
                ('depth-zero-in-spec', {'depth': 0}, ['--depth', '0']),
                ('depth-with-resume', {'depth': 4}, ['--resume']),
                ('retired-conflict', {'conflict': 'sodium-source'}, []),
                ('retired-conflict-resume', {'conflict': 'sodium-source'}, ['--resume']),
                ('valid-conflict-in-spec', {'conflict': 'reload'}, ['--resume']),
                ('rigid-depth-in-spec', {'rigidDepth': True}, ['--resume']),
                ('translucency-in-spec', {'translucency': True}, ['--resume']),
                ('terrain-regression-in-spec', {'terrainRegression': True}, ['--resume']),
                ('packaged-in-spec', {'packaged': True}, ['--resume']),
            ):
                spec_path = root / f'reserved-{label}.json'
                spec_path.write_text(json.dumps({**base_spec, **override}), encoding='utf-8')
                with (self.subTest(reserved_spec=label),
                      patch.object(scene_gate, 'ROOT', root),
                      patch.object(scene_gate, 'current_snapshot', return_value=snapshot),
                      patch.object(scene_gate, 'verify_snapshot', return_value=manifest),
                      patch.object(scene_gate, 'run') as mock_run,
                      patch.object(sys, 'argv', [
                          'scene_gate.py', '--spec', str(spec_path), '--name', 'gate-reserved',
                          '--fixture', 'scene-reserved', '--backend', 'vulkan', '--pipeline', 'titan',
                          '--stage', str(stage), '--managed', '--single', 'native', *extra_cli,
                      ])):
                    with self.assertRaises(ValueError):
                        scene_gate.main()
                    mock_run.assert_not_called()

            # A cached marker recorded with depth=4 must NOT be reused by omitted --depth or explicit --depth 0,
            # and a clean spec with --depth 0 / omitted --depth must neither populate spec['depth'] nor write depth to marker.
            clean_spec_path = root / 'clean-spec.json'
            clean_spec_path.write_text(json.dumps(base_spec), encoding='utf-8')
            for label, extra_cli in (('omitted-depth', []), ('explicit-depth-0', ['--depth', '0'])):
                marker.write_text(json.dumps({**cached_identity, 'depth': 4}), encoding='utf-8')
                seen_specs = []

                def record_run(run_spec, *_args):
                    seen_specs.append(dict(run_spec))

                with (self.subTest(depth_resume=label),
                      patch.object(scene_gate, 'ROOT', root),
                      patch.object(scene_gate, 'current_snapshot', return_value=snapshot),
                      patch.object(scene_gate, 'verify_snapshot', return_value=manifest),
                      patch.object(scene_gate, 'run', side_effect=record_run),
                      patch.object(sys, 'argv', [
                          'scene_gate.py', '--spec', str(clean_spec_path), '--name', 'gate-reserved',
                          '--fixture', 'scene-reserved', '--backend', 'vulkan', '--pipeline', 'titan',
                          '--stage', str(stage), '--managed', '--single', 'native', '--resume', *extra_cli,
                      ])):
                    scene_gate.main()
                self.assertEqual(len(seen_specs), 1)
                self.assertNotIn('depth', seen_specs[0])
                self.assertNotIn('conflict', seen_specs[0])
                updated = json.loads(marker.read_text(encoding='utf-8'))
                self.assertNotIn('depth', updated)
                self.assertEqual(updated, cached_identity)

            # Direct scene_gate.run() must validate retired conflicts, depth bounds, managed requirements,
            # and enforce rigid-depth evidence consistently.
            game = root / 'runs/scene-direct'
            game.mkdir(parents=True)
            out_dir = root / 'out-direct'
            out_dir.mkdir()
            valid_direct = {**base_spec, 'pipeline': 'titan', 'terrainRegression': True}
            for label, spec_patch, call_args in (
                ('retired-conflict', {'conflict': 'sodium-source', 'terrainRegression': False},
                 ('vanilla', 'native', False, 'vulkan', stage, True)),
                ('empty-conflict', {'conflict': '', 'terrainRegression': False},
                 ('vanilla', 'native', False, 'vulkan', stage, True)),
                ('blend-wrong-pipeline', {'pipeline': 'vanilla', 'conflict': 'blend', 'terrainRegression': False},
                 ('vanilla', 'native', False, 'vulkan', stage, True)),
                ('conflict-unmanaged', {'conflict': 'reload', 'terrainRegression': False},
                 ('vanilla', 'native', False, 'vulkan', stage, False)),
                ('depth-invalid-count', {'depth': 3},
                 ('vanilla', 'native', False, 'vulkan', stage, True)),
                ('depth-bool', {'depth': True},
                 ('vanilla', 'native', False, 'vulkan', stage, True)),
                ('depth-unmanaged', {'depth': 4},
                 ('vanilla', 'native', False, 'vulkan', stage, False)),
                ('depth-reference', {'depth': 4, 'terrainRegression': False},
                 ('vanilla', 'reference', False, 'vulkan', stage, True)),
                ('argfile-direct', {'commonJvmArgs': ['@options.txt']},
                 ('vanilla', 'native', False, 'vulkan', stage, True)),
            ):
                with (self.subTest(direct_reject=label),
                      patch.object(scene_gate, 'GAME', game),
                      self.assertRaises(ValueError)):
                    scene_gate.run({**valid_direct, **spec_patch}, out_dir, *call_args)

            # Direct run() with depth=0 omits depthPasses; direct run() with depth=4 on titan requires rigid depth evidence.
            seen_commands = []

            def fake_sample_direct(command, _game, log_path, _timeout):
                seen_commands.append(command)
                log_path.write_text(
                    'backend=vulkan driver validation=true\n'
                    'pipeline=luciora:titan\n'
                    'Terrain epoch L3=true veto=none\n'
                    'World canvas 0A linear\n'
                    'Luciora WorldRenderer active\n'
                    'Regression P1-01 verified\n'
                    'Regression P1-02 verified\n'
                    'Regression P1-03 verified\n'
                    'Regression P1-04 verified\n'
                    'Regression P2-04 verified\n'
                    'Terrain regression complete\n'
                    'Scene probe complete\n',
                    encoding='utf-8',
                )

            with (patch.object(scene_gate, 'GAME', game),
                  patch.object(scene_gate, 'sample', side_effect=fake_sample_direct)):
                scene_gate.run({**valid_direct, 'depth': 0}, out_dir, 'vanilla', 'native', False, 'vulkan', stage, True)
                self.assertFalse(any(arg.startswith('-Dluciora.harness.depthPasses=') for arg in seen_commands[-1]))
                with self.assertRaisesRegex(RuntimeError, 'Missing rigid depth draw'):
                    scene_gate.run({**base_spec, 'pipeline': 'titan', 'depth': 4},
                                   out_dir, 'vanilla', 'native', False, 'vulkan', stage, True)
                self.assertIn('-Dluciora.harness.depthPasses=4', seen_commands[-1])
