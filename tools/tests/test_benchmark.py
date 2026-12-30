from contextlib import nullcontext
import csv
from datetime import datetime
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import benchmark
from benchmark import (JAVA_ENV_STRIP, MODES, OUTPUT, ROOT, SOURCES, aggregate, cleanup_game_sandbox,
                       java_env, launch, matrix, mounted, normalize_run_name, options, report,
                       run_one, summarize, window)
from native import read_json
from rhi_audit import check_terrain, pipeline_evidence, terrain_flight


class BenchmarkTest(unittest.TestCase):
    def test_terrain_buckets_and_middle_window_use_distinct_populations(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'flight.csv'
            with path.open('w', newline='', encoding='utf-8') as stream:
                out = csv.writer(stream)
                out.writerow('frameNs,builds,drawCalls,terrainMdi,bindCalls,mainCpuNs,gpuNs,allocatedBytes,translucentGpuNs,tapeRefsRejected,'
                             'translucentIndexBytes,translucentOrderBytes,translucentUploadNs,gpuBatches,translucentMdi'.split(','))
                for ms, builds, draws in ((14998, 1, 0), (1, 1, 1030), (1, 2, 1044), (3, 2, 1040), (14997, 3, 1040)):
                    out.writerow([ms * 1_000_000, builds, draws + 35, 35, 0, 0, 0, 0, 0, 1, 12, 2, 37, builds, builds])
            result = terrain_flight(path)
            self.assertEqual(result['tapeRefsRejected'], 2)
            self.assertEqual(result['translucentIndexBytes'], 24)
            self.assertEqual(result['translucentOrderBytes'], 4)
            self.assertEqual(result['translucentUploadNs'], 74)
            self.assertEqual(result['translucentMdiPerBatch'], 1)
            self.assertEqual(result['nonMdiDrawsMean'], 1042)
            self.assertEqual(result['buildFreeBuckets']['1030'], dict(frames=1, medianMs=1))
            self.assertEqual(result['buildFreeBuckets']['1040'], dict(frames=1, medianMs=3))

    def test_rebuild_only_preserves_upload_breakdown_without_fabricating_frame_windows(self):
        with tempfile.TemporaryDirectory() as temp:
            folder = Path(temp)
            rebuild = dict(workerSections=12, workerFaces=60, workerCpuNs=120000, uploadCalls=4,
                           uploadNs=24000, stageCount=25, stagePooled=24, stagePeakBytes=4096, stageReleaseNs=3000)
            data = dict(rebuild=rebuild, chunks=10, rebuildWallMs=1.0, confirmationMs=2000)
            (folder / 'measurements.json').write_text(json.dumps(data), encoding='utf-8')
            result = summarize(folder, 'luciora-native', {}, rebuild_only=True)
            self.assertEqual(set(result), {'burst', 'memory'})
            self.assertEqual(result['burst']['stagePooled'], 24)
            self.assertEqual(result['burst']['uploadMs'], 0.024)
            self.assertEqual(result['burst']['stageReleaseNs'], 3000)

    def test_world_pipeline_evidence(self):
        modes = ['vanilla-d3d12', 'titan-d3d12']
        self.assertEqual([mode for _, _, mode in matrix(2, ['vanilla'], modes)], modes + modes[::-1])
        status = 'pipeline=luciora:vanilla terrain=VanillaTerrainAdapter L3 pipelines=118 registerNs=25812000 canvas=LDR passthrough'
        self.assertEqual(pipeline_evidence(status, 'vanilla', False)['registerNs'], 25812000)
        titan = status.replace('luciora:vanilla', 'luciora:titan').replace('LDR passthrough', '0B observation')
        with self.assertRaises(ValueError):
            pipeline_evidence(titan, 'titan', False)
        with self.assertRaises(ValueError):
            pipeline_evidence(status + '\nWorld canvas 0A linear', 'vanilla', False)
        self.assertTrue(pipeline_evidence(titan + '\nWorld canvas 0A linear', 'titan', False)['linear'])
        self.assertFalse(pipeline_evidence(titan.replace('0B observation', '0B LDR Tiled OIT'), 'titan', True)['linear'])

    def test_paired_order_and_classpath(self):
        self.assertEqual(SOURCES, ('vanilla',))
        order = list(matrix(2))
        self.assertEqual(len(order), 6)
        self.assertEqual([pair[1:] for pair in order[:3]], [pair[1:] for pair in reversed(order[3:])])
        spec = dict(javaExecutable='java', mainClass='Knot', baseClasspath=['mc'],
                    commonJvmArgs=['--enable-native-access=ALL-UNNAMED', '-XX:StackShadowPages=32'],
                    commonSystemProperties={}, commonProgramArgs=[], nativeStageDirs={'Release': 'release'},
                    mods={'luciora': ['production', 'resources'], 'lucioraHarness': ['harness']})
        for source in SOURCES:
            for mode in MODES:
                args = launch(spec, dict(source=source, mode=mode, width=1920, height=1080), 'game', 'config')
                paths = args[args.index('-cp') + 1].split(os.pathsep)
                self.assertEqual('production' in paths, mode != 'reference')
                self.assertIn('harness', paths)
                self.assertIn('--enable-native-access=ALL-UNNAMED', args)
                self.assertEqual('-Dluciora.native.dir=release' in args, mode == 'luciora-native')
                self.assertIn('-Dluciora.harness.benchmark=config', args)
        with_extra = launch(spec, dict(mode='luciora-native', width=1920, height=1080), 'game', 'config',
                            extra_jvm_args=['-Dluciora.harness.timings=true'])
        self.assertIn('-Dluciora.harness.timings=true', with_extra)
        legacy_spec = dict(spec, mods={**spec['mods'], 'sodium': ['sodium.jar']})
        args = launch(legacy_spec, dict(source='vanilla', mode='luciora-native', width=1920, height=1080), 'game', 'config')
        self.assertNotIn('sodium.jar', args[args.index('-cp') + 1].split(os.pathsep))
        for bad_source in ('sodium', None):
            with self.subTest(bad_source=bad_source), self.assertRaises(ValueError):
                launch(legacy_spec, dict(source=bad_source, mode='reference', width=1920, height=1080), 'game', 'config')
        for bad_arg in ('-Dluciora.materialLut=gcd', '-Dluciora.materialLut',
                        '-Dluciora.harness.sodium=true', '-Dluciora.rhi=d3d12',
                        '@jvm-options.txt', '@@escaped-options.txt', '@'):
            poisoned = dict(spec, commonJvmArgs=[*spec['commonJvmArgs'], bad_arg])
            with self.subTest(bad_jvm_arg=bad_arg), self.assertRaises(ValueError):
                launch(poisoned, dict(source='vanilla', mode='luciora-native', width=1920, height=1080), 'game', 'config')
        with self.assertRaises(ValueError):
            launch(dict(spec, mainClass='@evil.txt'),
                   dict(source='vanilla', mode='luciora-native', width=1920, height=1080), 'game', 'config')
        with self.assertRaises(ValueError):
            launch(dict(spec, baseClasspath=['@evil.txt']),
                   dict(source='vanilla', mode='luciora-native', width=1920, height=1080), 'game', 'config')
        for bad_prop in ('luciora.materialLut', 'luciora.harness.sodium'):
            poisoned = dict(spec, commonSystemProperties={bad_prop: 'true'})
            with self.subTest(bad_prop=bad_prop), self.assertRaises(ValueError):
                launch(poisoned, dict(source='vanilla', mode='luciora-native', width=1920, height=1080), 'game', 'config')
        for retired_extra in ('-Dluciora.materialLut=gcd', '-Dluciora.harness.sodium=true',
                              '-Dluciora.harness.sodium', '@extra-options.txt'):
            with self.subTest(retired_extra=retired_extra), self.assertRaises(ValueError):
                launch(spec, dict(source='vanilla', mode='luciora-native', width=1920, height=1080), 'game', 'config',
                       extra_jvm_args=[retired_extra])
        spec['baseClasspath'].append('production')
        with self.assertRaises(ValueError):
            launch(spec, {}, 'game', 'config')

    def test_java_env_strips_inherited_jvm_options(self):
        poison = {key: f'poison-{key}' for key in JAVA_ENV_STRIP}
        poison['LUCIORA_KEEP_ENV'] = 'preserved'
        with patch.dict(os.environ, poison, clear=False):
            cleaned = java_env()
        for key in JAVA_ENV_STRIP:
            self.assertNotIn(key, cleaned)
        self.assertEqual(cleaned['LUCIORA_KEEP_ENV'], 'preserved')

    def test_run_one_persists_normalized_vanilla_source_and_fails_fast(self):
        spec = dict(javaExecutable='java', mainClass='Knot', baseClasspath=['mc'],
                    commonJvmArgs=['--enable-native-access=ALL-UNNAMED'],
                    commonSystemProperties={}, commonProgramArgs=[], nativeStageDirs={'Release': 'release'},
                    mods={'luciora': ['production'], 'lucioraHarness': ['harness']})
        preset = dict(save='world', mode='reference', width=1920, height=1080,
                      distance=16, simulation=8, improvedTransparency=False)
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            run_dir = root / 'run-default-source'
            launched = {}

            def fake_sample(command, *_args, **_kwargs):
                launched['command'] = command
                return {'peakWorkingSetBytes': 1}

            with (patch.object(benchmark, 'mounted', return_value=nullcontext()),
                  patch.object(benchmark, 'sample', side_effect=fake_sample),
                  patch.object(benchmark, 'summarize', return_value={'burst': {}, 'memory': {}})):
                run_one(spec, preset, run_dir, 60, cleanup_sandbox=False)
            self.assertNotIn('source', preset)
            persisted = read_json(run_dir / 'config.json')
            self.assertEqual(persisted['source'], 'vanilla')
            self.assertEqual(persisted['mode'], 'reference')
            self.assertIn(f'-Dluciora.harness.benchmark={run_dir / "config.json"}', launched['command'])

            bad_source_dir = root / 'run-bad-source'
            with self.assertRaises(ValueError):
                run_one(spec, dict(preset, source='sodium'), bad_source_dir, 60)
            self.assertFalse(bad_source_dir.exists())

            for label, bad_jvm_args in (
                ('retired-prop', ['--enable-native-access=ALL-UNNAMED', '-Dluciora.materialLut=gcd']),
                ('arg-file', ['--enable-native-access=ALL-UNNAMED', '@jvm.args']),
            ):
                bad_spec = dict(spec, commonJvmArgs=bad_jvm_args)
                bad_spec_dir = root / f'run-bad-spec-{label}'
                with self.subTest(bad_spec=label), self.assertRaises(ValueError):
                    run_one(bad_spec, preset, bad_spec_dir, 60)
                self.assertFalse(bad_spec_dir.exists())

    def test_retired_timings_belong_to_window(self):
        names = ('frameNs,allocatedBytes,extractNs,submitNs,heaps,sections,faces,builds,'
                 'mainCpuNs,syncNs,enqueueNs,gpuBatches,gpuNs,waitNs,prepareNs,rdgNs,presentNs')
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'flight.csv'
            with path.open('w', encoding='utf-8', newline='') as stream:
                out = csv.writer(stream)
                out.writerow(names.split(','))
                for batches in (0, 2):
                    out.writerow([2_000_000, 128, 800, 200, 4, 3, 120, 0, 5000, 0, 10,
                                  batches, batches * 1234, batches * 35, 0, 250, 0])
            sample = window(path, {}, 'luciora-native')
            self.assertEqual(sample['fps'], 500)
            self.assertEqual(sample['mainCpuNsMean'], 5000)
            self.assertEqual(sample['gpuBatchesMean'], 1)
            self.assertEqual(sample['gpuNsMean'], 1234)
            self.assertEqual(sample['waitNsP99'], 70)
            self.assertEqual(sample['sideP50Us'], 1)

    def test_preset(self):
        config = read_json(Path(__file__).resolve().parents[1] / 'benchmarks/tideworn.json')
        self.assertEqual(config['save'], 'run/saves/§bTideworn_v4.1 1.20+')
        self.assertIn('renderDistance:32\n', options(config))
        self.assertIn('inactivityFpsLimit:"minimized"', options(config))
        self.assertEqual(config['route'][0], [-920, 170, -350])
        self.assertIn('time of minecraft:overworld set 6000', config['commands'])
        self.assertIn('weather clear', config['commands'])
        self.assertIn('tp @a -920.0 170.0 -350.0 90 20', config['commands'])

    def test_additional_presets_reset_world_state_and_match_start_pose(self):
        presets = [
            ('metcalf-city.json', 'run/saves/MetcalfCity'),
            ('newisle-stress.json', 'run/saves/Newisle 1.3.1 - stress'),
        ]
        for filename, expected_save in presets:
            with self.subTest(preset=filename):
                config = read_json(Path(__file__).resolve().parents[1] / 'benchmarks' / filename)
                self.assertEqual(config['save'], expected_save)
                self.assertIn('renderDistance:32\n', options(config))
                self.assertIn('inactivityFpsLimit:"minimized"', options(config))
                self.assertGreaterEqual(len(config['route']), 2)
                self.assertFalse(any(a == b for a, b in zip(config['route'], config['route'][1:])))
                self.assertGreater(config['steadySeconds'], 0)
                self.assertGreaterEqual(config['flightSeconds'], 30)
                commands = config['commands']
                for required in (
                    'difficulty peaceful',
                    'gamerule minecraft:advance_weather false',
                    'weather clear',
                    'gamerule minecraft:advance_time false',
                    'time of minecraft:overworld set 6000',
                    'gamerule minecraft:random_tick_speed 0',
                    'gamerule minecraft:fire_spread_radius_around_player 0',
                    'gamerule minecraft:spread_vines false',
                    'gamerule minecraft:mob_griefing false',
                    'gamerule minecraft:spawn_mobs false',
                    'gamerule minecraft:spawner_blocks_work false',
                    'gamerule minecraft:spectators_generate_chunks true',
                    'effect clear @a',
                    'gamemode spectator @a',
                ):
                    self.assertIn(required, commands)
                x, y, z = config['route'][0]
                expected_tp = f"execute in minecraft:overworld run tp @a {float(x)} {float(y)} {float(z)} {config['yaw']} {config['pitch']}"
                self.assertIn(expected_tp, commands)

    def test_layer_timings_and_indirect_counts(self):
        sample = dict(solidGpuNsMean=700, cutoutGpuNsMean=300, translucentGpuNsMean=100,
                      otherWorldGpuNsMean=200, worldGpuNsMean=1300, solidIndicesMean=120,
                      cutoutIndicesMean=42, solidRecordsMean=5.5, cutoutRecordsMean=2.5, terrainRecordsMean=8)
        check_terrain(sample, True)
        check_terrain(dict(sample, translucentRecordsMean=4.25, terrainRecordsMean=12.25), True)
        check_terrain(dict(sample, terrainRecordsMean=0), False)
        for field in ('solidGpuNsMean', 'cutoutIndicesMean', 'solidRecordsMean', 'worldGpuNsMean', 'terrainRecordsMean'):
            with self.subTest(field=field), self.assertRaises(ValueError):
                check_terrain(dict(sample, **{field: 0}), True)
        titan = dict(sample, solidGpuNsMean=0, cutoutGpuNsMean=0, translucentGpuNsMean=0, otherWorldGpuNsMean=50, worldGpuNsMean=50)
        check_terrain(titan, True, layered=False)
        with self.assertRaises(ValueError):
            check_terrain(titan, True)
        with self.assertRaises(ValueError):
            check_terrain(dict(titan, cutoutRecordsMean=0), True, layered=False)
        with self.assertRaises(ValueError):
            check_terrain(dict(titan, solidGpuNsMean=100, otherWorldGpuNsMean=-50, worldGpuNsMean=50), True, layered=False)
        with self.assertRaises(ValueError):
            check_terrain(dict(titan, worldGpuNsMean=0, otherWorldGpuNsMean=0), True, layered=False)

    def test_mount_uses_original_and_unlinks_on_failure(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            world = root / 'saves/§bWorld'
            world.mkdir(parents=True)
            data = world / 'level.dat'
            data.write_bytes(b'fixture')
            game = root / 'game'
            link = game / 'saves'
            with self.assertRaisesRegex(RuntimeError, 'interrupted'):
                with mounted(world, game):
                    self.assertTrue((link / world.name / 'level.dat').samefile(data))
                    with self.assertRaises(OSError):
                        with mounted(world, root / 'other'):
                            self.fail('Concurrent benchmark acquired save lock')
                    raise RuntimeError('interrupted')
            self.assertFalse(link.exists())
            self.assertEqual(data.read_bytes(), b'fixture')

    def test_report_uses_reference_baseline_and_keeps_missing_measurements_empty(self):
        def sample(source, mode, ms):
            return source, mode, {'burst': {'rebuildWallMs': ms}, 'memory': {},
                                  'steady': {'meanMs': ms, 'bytesFrame': 100 * ms}, 'flight': {}}

        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            report(root, [sample('vanilla', 'reference', 2),
                          sample('vanilla', 'luciora-java', 3), sample('vanilla', 'luciora-java', 5)])
            rows = read_json(root / 'summary.json')
            row = next(r for r in rows if r['phase'] == 'steady' and r['mode'] == 'luciora-java')
            self.assertEqual(row['meanMsDelta'], 2)
            self.assertEqual(row['meanMsDeltaPct'], 100)
            self.assertEqual(row['bytesFrameDelta'], 200)
            self.assertNotIn('visibleHeaps', row)
            self.assertIn('—', (root / 'report.md').read_text(encoding='utf-8'))
            with (root / 'summary.csv').open(encoding='utf-8') as stream:
                self.assertEqual(len(list(csv.DictReader(stream))), 8)

    def test_per_frame_tails_and_run_median(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'steady.csv'
            with path.open('w', newline='', encoding='utf-8') as stream:
                writer = csv.writer(stream)
                writer.writerow('frameNs,allocatedBytes,extractNs,submitNs,heaps,sections,faces,builds'.split(','))
                for i in range(100):
                    writer.writerow([10_000_000 if i < 99 else 20_000_000, 101, 500, 250, 9, 42, 1001, 20])
            metrics = window(path, {'sections': 0}, 'luciora-java')
            self.assertEqual(metrics['frames'], 100)
            self.assertAlmostEqual(metrics['meanMs'], 10.1)
            self.assertEqual(metrics['p99Ms'], 10)
            self.assertEqual(metrics['low1Fps'], 50)
            self.assertEqual(metrics['sideP50Us'], .75)
            self.assertEqual(metrics['visibleSections'], 42)
            self.assertEqual(metrics['bytesFrame'], 101)
            self.assertAlmostEqual(metrics['mbSecond'], .01)
            results = aggregate([('vanilla', 'reference', {'steady': {'fps': fps}}) for fps in (10, 20, 200)])
            self.assertEqual(results['vanilla', 'reference']['steady']['fps'], 20)

    def test_canonical_output_root_and_sandbox_cleanup(self):
        self.assertEqual(OUTPUT, ROOT / 'benchmarks')
        with tempfile.TemporaryDirectory() as directory:
            session = Path(directory) / '1-vanilla-titan-d3d12'
            sandbox = session / 'game'
            (sandbox / '.luciora/natives').mkdir(parents=True)
            (sandbox / '.luciora/natives/dxcompiler.dll').write_bytes(b'dll')
            tracy = session / 'frame.tracy'
            jfr = session / 'frame.jfr'
            tracy.write_bytes(b'tracy')
            jfr.write_bytes(b'jfr')
            cleanup_game_sandbox(session)
            self.assertFalse(sandbox.exists())
            self.assertEqual(tracy.read_bytes(), b'tracy')
            self.assertEqual(jfr.read_bytes(), b'jfr')

            # Never remove sandbox if saves mount is still present.
            (sandbox / 'saves').mkdir(parents=True)
            with self.assertRaises(RuntimeError):
                cleanup_game_sandbox(session)
            self.assertTrue(sandbox.exists())

    def test_normalize_run_name_enforces_canonical_kebab_case(self):
        fixed = datetime(2026, 12, 25, 23, 35, 12)
        self.assertEqual(normalize_run_name(None, 'bypass', now=fixed), '2026-12-25-bypass-233512')
        self.assertEqual(normalize_run_name(None, 'trace', now=fixed), '2026-12-25-trace-233512')
        self.assertEqual(normalize_run_name('w4-bindless', 'audit', now=fixed), '2026-12-25-audit-w4-bindless')
        self.assertEqual(normalize_run_name('audit-w4-bindless', 'audit', now=fixed), '2026-12-25-audit-w4-bindless')
        self.assertEqual(normalize_run_name('abba-w4-titan-d3d12-a1', 'audit', now=fixed),
                         '2026-12-25-abba-w4-titan-d3d12-a1')
        self.assertEqual(normalize_run_name('2026-12-22-trace-m2-final', 'audit', now=fixed),
                         '2026-12-22-trace-m2-final')
        for bad in ('', 'UpperCase', 'bad_underscore', 'has space', '../escape', '-leading', 'trailing-'):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                normalize_run_name(bad, 'audit', now=fixed)
