import importlib.util
import json
from pathlib import Path
import sys
import tempfile
import unittest
import zipfile


sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
if importlib.util.find_spec('numpy') and importlib.util.find_spec('PIL'):
    import validate_urp
else:
    validate_urp = None


@unittest.skipIf(validate_urp is None, 'Image validation needs NumPy and Pillow')
class UrpValidationTest(unittest.TestCase):
    def test_every_checked_scene_is_captured_once(self):
        for suite, (_, names) in validate_urp.check_urp.SCENES.items():
            with self.subTest(suite=suite):
                _, captured = validate_urp.scenes(suite)
                self.assertTrue(names)
                self.assertEqual(len(set(names)), len(names))
                self.assertTrue(set(names) <= set(captured))

    def test_display_checks_record_fallback_and_detect_ui_or_mode_regressions(self):
        def frames(supports, rgb, pq):
            frames = []
            for keys, mode, peak, paper, ui in [
                    (('automatic', 'reset', 'restored'), rgb, 550, 215, 203),
                    (('off-controls', 'sdr'), 0, 1250, 290, 320),
                    (('scrgb-controls', 'scrgb'), rgb, 900, 220, 220),
                    (('pq-controls', 'pq', 'aces', 'neutral'), pq, 2550, 370, 150)]:
                for name in keys:
                    frames.append({'name': name, 'display': {
                        'outputMode': mode, 'hdrSupported': supports, 'effectivePeakNits': peak,
                        'effectivePaperWhiteNits': paper, 'effectiveUiNits': ui}})
            return frames

        check = validate_urp.check_urp.check_display_status
        self.assertEqual((0, 0), check(frames(False, 0, 0), ''))
        self.assertEqual((1, 2), check(frames(True, 1, 2), ''))
        self.assertEqual((1, 1), check(frames(True, 1, 1), 'Unsupported presentation format BT2020_G2084_10BIT'))
        self.assertEqual((2, 2), check(frames(True, 2, 2), 'Unsupported presentation format BT709_G10_16BIT'))
        with self.assertRaisesRegex(ValueError, 'output mode'):
            check(frames(True, 1, 1), '')
        broken = frames(False, 0, 0)
        broken[-1]['display']['effectiveUiNits'] = 370
        with self.assertRaisesRegex(ValueError, 'calibration'):
            check(broken, '')

    def test_labpbr_uses_the_prepared_client_asset_archive(self):
        with tempfile.TemporaryDirectory() as root:
            common = Path(root) / 'minecraft-common.jar'
            client = Path(root) / 'minecraft-clientOnly.jar'
            for path in (common, client):
                with zipfile.ZipFile(path, 'w') as jar:
                    jar.writestr('version.json', '{}')
                    if path == client:
                        jar.writestr('assets/minecraft/textures/block/bricks.png', 'tile')
            with self.assertRaises(FileNotFoundError):
                validate_urp.client_jar([common])
            self.assertEqual(client, validate_urp.client_jar([common, client]))

    def test_rejects_stale_scenes_wrong_backend_and_synchronization_hazards(self):
        with tempfile.TemporaryDirectory() as root:
            directory = Path(root)
            path, names = validate_urp.scenes('ripples')
            manifest = directory / 'scenes.json'
            manifest.write_bytes(path.read_bytes())
            (directory / 'visual-result.json').write_text(json.dumps({
                'renderer': 'luciora', 'backend': 'vulkan', 'status': 'completed', 'index': len(names),
                'scenes': [{'name': name} for name in names],
            }), encoding='utf-8')
            log = directory / 'game.log'
            log.write_text('', encoding='utf-8')
            validate_urp.check_session(directory, 'vulkan', names, path)
            with self.assertRaisesRegex(ValueError, 'backend'):
                validate_urp.check_session(directory, 'd3d12', names, path)
            log.write_text('SYNC-HAZARD-READ-AFTER-WRITE', encoding='utf-8')
            with self.assertRaisesRegex(ValueError, 'synchronization'):
                validate_urp.check_session(directory, 'vulkan', names, path)
            manifest.write_text('{}', encoding='utf-8')
            with self.assertRaisesRegex(ValueError, 'scene change'):
                validate_urp.check_session(directory, 'vulkan', names, path)
