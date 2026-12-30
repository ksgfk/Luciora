from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from rhi_report import coverage, slopes


class AuditTest(unittest.TestCase):
    def test_source_packets_are_not_gpu_draws(self):
        self.assertEqual(coverage(dict(rigidQuadsMean=3)), {})
        self.assertEqual(coverage(dict(rigidQuadsMean=4, gpuRigidQuadsMean=1,
                                       particleQuadsMean=0, gpuParticleQuadsMean=0)), dict(rigidInstancedPct=25))

    def test_depth_gate_is_strict_and_requires_every_view_count(self):
        points = {k: [dict(depthCpuUs=75*k, depthGpuUs=220*k)] for k in (1, 2, 4)}
        key = ('vanilla', 'm2-vulkan', 'flight', False, 'abc')
        row, = slopes({key: points})
        self.assertEqual(row['source'], 'vanilla')
        self.assertIs(row['profiled'], False)
        self.assertEqual(row['buildId'], 'abc')
        self.assertFalse(row['cpuUnder300us'])
        self.assertEqual(row['depthCpuUsSlope'], 75)
        self.assertEqual(row['depthGpuUsSlope'], 220)
        del points[2]
        self.assertEqual(slopes({key: points}), [])
