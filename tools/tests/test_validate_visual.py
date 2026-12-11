from contextlib import ExitStack
import importlib.util
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from validate_visual import (
    build_gradle_args,
    build_validation_command,
    check_capture_log,
    compare,
    link_region_storage,
)


class VisualInputTest(unittest.TestCase):
    def test_original_regions_are_linked_and_metadata_is_isolated(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            world, save = root / 'world', root / 'session/save'
            region = Path('dimensions/minecraft/overworld/region/r.0.0.mca')
            (world / region).parent.mkdir(parents=True)
            (world / region).write_bytes(b'region fixture')
            (world / 'level.dat').write_bytes(b'original')
            with ExitStack() as cleanup:
                link_region_storage(world, save, cleanup)
                self.assertTrue((world / region).samefile(save / region))
                (save / 'level.dat').write_bytes(b'session')
                self.assertEqual(b'original', (world / 'level.dat').read_bytes())
                self.assertFalse((save / 'session.lock').exists())
            self.assertFalse((save / region).exists())
            self.assertEqual(b'region fixture', (world / region).read_bytes())

    def test_decoding_failures_and_gpu_validation_cannot_pass_as_visual_evidence(self):
        for text in ['Serialization errors:\nInvalid block state', 'Failed to decode value',
                     'Validation Error: VUID-command-buffer', '[error] d3d12 validation message', '[critical] Device lost',
                     '[error] native/source.cpp:10\nd3d12 validation message: bad binding',
                     '[error] native/source.cpp:10\nRHI validation: missing parameter']:
            with self.subTest(text=text), self.assertRaises(RuntimeError):
                check_capture_log(text)
        check_capture_log('WARNING-Shader-OutputNotConsumed\nMinecraft started')

    def test_render_scale_requires_urp_and_a_valid_range(self):
        command = [sys.executable, str(Path(__file__).resolve().parents[1] / 'validate_visual.py'),
                   '--compare-only', '--output', '.', '--render-scale']
        for args in (['0.67'], ['0.24', '--render-pipeline', 'luciora:urp'], ['nan', '--render-pipeline', 'luciora:urp']):
            with self.subTest(args=args):
                result = subprocess.run([*command, *args], capture_output=True, text=True)
                self.assertEqual(2, result.returncode)
                self.assertIn('--render-scale requires', result.stderr)

    def test_build_gradle_args_and_direct_validation_commands(self):
        self.assertEqual(['harnessClasses', 'writeLaunchSpec'], build_gradle_args(['reference'], 'Debug'))
        self.assertEqual(['harnessClasses', 'classes', 'clientClasses', 'generateShaderPack', 'nativeStageDebug', 'writeLaunchSpec'],
                         build_gradle_args(['reference', 'd3d12', 'vulkan'], 'Debug'))
        self.assertEqual(['harnessClasses', 'classes', 'clientClasses', 'generateShaderPack', 'nativeStageRelease', 'writeLaunchSpec'],
                         build_gradle_args(['vulkan'], 'Release'))

        spec = {
            'schemaVersion': 1,
            'javaExecutable': 'C:/jdk25/bin/java.exe',
            'mainClass': 'net.fabricmc.loader.impl.launch.knot.KnotClient',
            'commonJvmArgs': ['--enable-native-access=ALL-UNNAMED'],
            'commonSystemProperties': {'fabric.development': 'true'},
            'commonProgramArgs': ['--version', '26.3'],
            'baseClasspath': ['C:/libs/mc.jar'],
            'mods': {
                'luciora': ['C:/repo/build/classes/java/client'],
                'lucioraHarness': ['C:/repo/build/classes/java/harness'],
            },
            'nativeStageDirs': {'Debug': 'C:/stage/Debug', 'Release': 'C:/stage/Release'},
        }
        ref_cmd = build_validation_command(spec, Path('C:/out/ref/game'), Path('C:/out/ref/scenes.json'), 'reference', 'Debug',
                                           tracy_images=True, in_place_world=True)
        self.assertIn('--graphicsBackend', ref_cmd)
        self.assertIn('VULKAN', ref_cmd)
        self.assertIn('--tracy', ref_cmd)
        self.assertIn('-DMC_DEBUG_ENABLED=true', ref_cmd)
        self.assertIn('-DMC_DEBUG_DONT_SAVE_WORLD=true', ref_cmd)
        self.assertFalse(any(a.startswith('-Dluciora.native.dir=') for a in ref_cmd))
        self.assertNotIn('build/classes/java/client', ref_cmd[ref_cmd.index('-cp') + 1])

        native_cmd = build_validation_command(spec, Path('C:/out/d3d12/game'), Path('C:/out/d3d12/scenes.json'), 'd3d12', 'Debug')
        self.assertIn('-Dluciora.native.dir=C:/stage/Debug', native_cmd)
        self.assertEqual('LUCIORA_D3D12', native_cmd[native_cmd.index('--graphicsBackend') + 1])
        self.assertIn('build/classes/java/client', native_cmd[native_cmd.index('-cp') + 1])


@unittest.skipUnless(importlib.util.find_spec('numpy') and importlib.util.find_spec('PIL'), 'Image comparison requires NumPy and Pillow')
class VisualComparisonTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        for mode in ('reference', 'vulkan'):
            (self.root / mode).mkdir()
        (self.root / 'reference/visual-result.json').write_text('{"scenes": [{"name": "edge"}]}', encoding='utf-8')

    def measure(self, reference, candidate, limit=16):
        reference.save(self.root / 'reference/edge.png')
        candidate.save(self.root / 'vulkan/edge.png')
        return compare(self.root, ['vulkan'], limit)['vulkan']

    def test_edge_shift_across_tile_boundary_and_gate_exit(self):
        from PIL import Image
        left = Image.new('L', (67, 16))
        right = left.copy()
        left.paste(255, (64, 0, 67, 16))
        right.paste(255, (65, 0, 67, 16))
        report = self.measure(left, right)
        image, = report['images']
        self.assertEqual(('passed', 1, []), (report['status'], report['passedImages'], report['failedImages']))
        self.assertTrue(image['passed'])
        self.assertEqual((16, 16, 0), (image['pixelsAbove2'], image['edgeJitterPixels'], image['outlierPixels']))
        self.assertEqual([{'x': 64, 'y': 0, 'max': 255, 'pixelsAbove2': 16, 'edgeJitterPixels': 16,
                           'texelBoundaryPixels': 0, 'outlierPixels': 0}], image['tiles'])
        for limit, code in [(16, 0), (15, 1), (0, 1)]:
            command = [sys.executable, str(Path(__file__).resolve().parents[1] / 'validate_visual.py'),
                       '--compare-only', '--modes', 'vulkan', '--output', str(self.root), '--enforce-gate', '--max-edge-jitter', str(limit)]
            result = subprocess.run(command, capture_output=True, text=True)
            self.assertEqual(code, result.returncode, result.stderr)
            if code:
                self.assertIn('vulkan edge: outlierPixels=0 edgeJitterPixels=16 maximumChannelError=255', result.stderr)
                report = json.loads((self.root / 'vulkan/differences/report.json').read_bytes())
                self.assertEqual(('failed', limit, 1, 0, ['edge']), (report['status'], report['maxEdgeJitter'], report['totalImages'],
                                                                     report['passedImages'], report['failedImages']))

    def texel_pair(self, centers=(64,), before=(104, 70, 160, 255), after=(128, 76, 168, 255)):
        from PIL import Image
        left = Image.new('RGBA', (73, 4), (32, 32, 32, 255))
        for x in centers:
            left.putpixel((x, 0), before)
            left.putpixel((x - 2, 1), before)
            left.putpixel((x - 3, 0), after)
        right = left.copy()
        for x in centers:
            right.putpixel((x, 0), after)
        return left, right

    def test_single_texel_uses_shared_colors_across_tile_boundary_and_counts_toward_limit(self):
        left, right = self.texel_pair()
        for reference, candidate in ((left, right), (right, left)):
            image, = self.measure(reference, candidate, limit=1)['images']
            self.assertTrue(image['passed'])
            self.assertEqual((1, 1, 1, 0), (image['pixelsAbove2'], image['edgeJitterPixels'],
                                            image['texelBoundaryPixels'], image['outlierPixels']))
            self.assertEqual(1, image['tiles'][0]['texelBoundaryPixels'])
            self.assertFalse(self.measure(reference, candidate, limit=0)['images'][0]['passed'])

    def test_texel_exception_requires_one_isolated_rgb_difference_with_both_colors_supported(self):
        unsupported = self.texel_pair()
        for image in unsupported:
            image.putpixel((61, 0), (32, 32, 32, 255))
        adjacent = self.texel_pair()
        for image in adjacent:
            image.putpixel((66, 0), (32, 32, 32, 245))
        adjacent[0].putpixel((65, 0), (32, 32, 32, 245))
        cases = {
            'one color missing': unsupported,
            'adjacent mismatching pixel': adjacent,
            'two isolated pixels in separate tiles': self.texel_pair(centers=(3, 67)),
            'large RGB jump': self.texel_pair(after=(160, 76, 168, 255)),
            'alpha change': self.texel_pair(after=(118, 76, 168, 240)),
        }
        for label, (left, right) in cases.items():
            with self.subTest(label=label):
                image, = self.measure(left, right)['images']
                self.assertFalse(image['passed'])
                self.assertEqual(0, image['texelBoundaryPixels'])
                self.assertGreater(image['outlierPixels'], 0)

    def test_isolated_alpha_change_is_an_outlier_in_both_directions(self):
        from PIL import Image
        blank = Image.new('RGBA', (4, 4))
        spot = blank.copy()
        spot.putpixel((0, 0), (0, 0, 0, 255))
        for left, right in [(spot, blank), (blank, spot)]:
            image, = self.measure(left, right)['images']
            self.assertFalse(image['passed'])
            self.assertEqual((1, 0, 1), (image['pixelsAbove2'], image['edgeJitterPixels'], image['outlierPixels']))

    def test_interior_color_shift_exceeds_tolerance(self):
        from PIL import Image
        left = Image.new('RGBA', (6, 6), (180, 16, 0, 255))
        right = left.copy()
        right.paste((180, 19, 0, 255), (1, 1, 5, 5))
        image, = self.measure(left, right)['images']
        self.assertEqual((16, 0, 16), (image['pixelsAbove2'], image['edgeJitterPixels'], image['outlierPixels']))
        self.assertFalse(image['passed'])
        right.paste((180, 18, 0, 255), (1, 1, 5, 5))
        self.assertTrue(self.measure(left, right, 0)['images'][0]['passed'])

    def test_alpha_only_difference_is_measured_and_visible(self):
        from PIL import Image
        self.measure(Image.new('RGBA', (2, 1), (40, 50, 60, 0)), Image.new('RGBA', (2, 1), (40, 50, 60, 255)))
        report = json.loads((self.root / 'vulkan/differences/report.json').read_bytes())['images'][0]
        self.assertEqual([0, 0, 0, 255], report['maximumRgbaErrors'])
        self.assertEqual(2, report['pixelsAbove2'])
        with Image.open(self.root / 'vulkan/differences/edge.png') as image:
            self.assertEqual((255, 255, 255), image.getpixel((0, 0)))
