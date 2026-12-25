import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from host_platform import HOST, default_parallel, default_toolchain, local_property
import rhi_overlap
from rhi_report import reduce_runs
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
