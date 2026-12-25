import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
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
            missing_id = folder / 'sodium-legacy'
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
            sodium_jar = root / 'sodium.jar'
            jar.write_bytes(b'first-jar-bytes')
            sodium_jar.write_bytes(b'sodium-v1')
            spec = {'mods': {'luciora': [str(jar)], 'lucioraHarness': [], 'sodium': [str(sodium_jar)]}}

            vanilla_a = classes_digest(spec, 'vanilla')
            sodium_jar.write_bytes(b'sodium-v2')
            self.assertEqual(vanilla_a, classes_digest(spec, 'vanilla'))

            sodium_a = classes_digest(spec, 'sodium')
            sodium_jar.write_bytes(b'sodium-v3')
            self.assertNotEqual(sodium_a, classes_digest(spec, 'sodium'))

            jar.write_bytes(b'second-jar-bytes')
            self.assertNotEqual(vanilla_a, classes_digest(spec, 'vanilla'))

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
                'mods': {'luciora': [], 'lucioraHarness': [], 'sodium': []},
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

            def fake_measure(parsed, _spec, preset, _run, _source, _mode):
                seen['nativeBuildId'] = preset['nativeBuildId']
                seen['runName'] = parsed.name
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
                      '--source', 'vanilla', '--modes', 'vanilla-vulkan', '--capture', str(capture_tool),
                  ])):
                rhi_audit.main()
            self.assertEqual(seen['nativeBuildId'], 'b' * 64)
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

    def test_scene_gate_uses_cli_stage_without_requiring_debug_stage(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            cli_stage = root / 'rhi-stage'
            cli_stage.mkdir()
            cli_snapshot = cli_stage / ('d' * 64)
            spec_path = root / 'spec.json'
            spec_path.write_text(json.dumps({
                'mods': {'luciora': [], 'lucioraHarness': [], 'sodium': []},
                'nativeStageDirs': {'Debug': str(root / 'missing-debug-stage'), 'Release': ''},
            }), encoding='utf-8')
            manifest = {
                'components': {
                    'scene': {'buildId': '1' * 64},
                    'runtime': {'buildId': '2' * 64, 'dependencies': {'luisa': {'commit': '3' * 40}}},
                },
            }
            captured = {}

            def fake_run(spec, run_dir, *_args):
                captured['release'] = spec['nativeStageDirs']['Release']
                captured['marker_dir'] = run_dir

            with (patch.object(scene_gate, 'ROOT', root),
                  patch.object(scene_gate, 'current_snapshot', return_value=cli_snapshot) as mock_snap,
                  patch.object(scene_gate, 'verify_snapshot', return_value=manifest),
                  patch.object(scene_gate, 'run', side_effect=fake_run),
                  patch.object(sys, 'argv', [
                      'scene_gate.py', '--spec', str(spec_path), '--name', 'gate-test-stage',
                      '--fixture', 'scene-test-stage', '--backend', 'vulkan', '--pipeline', 'modern',
                      '--stage', str(cli_stage), '--source', 'vanilla', '--single', 'native',
                  ])):
                scene_gate.main()
            mock_snap.assert_called_once_with(cli_stage.resolve())
            self.assertEqual(captured['release'], str(cli_stage.resolve()))
            identity = json.loads((captured['marker_dir'] / 'vanilla-native-False.json').read_text(encoding='utf-8'))
            self.assertEqual(identity['scene'], str(cli_snapshot))
            self.assertEqual(identity['rhi'], '2' * 64)
