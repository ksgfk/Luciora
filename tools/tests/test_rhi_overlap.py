from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from rhi_overlap import overlap, total, union


class OverlapTest(unittest.TestCase):
    def test_nested_and_adjacent_zones_are_counted_once(self):
        cpu = union([(1, 6), (8, 12), (2, 4), (6, 7), (10, 20)], 3, 13)
        gpu = union([(2, 5), (6, 9), (11, 15)], 3, 13)
        self.assertEqual(cpu, [(3, 7), (8, 13)])
        self.assertEqual(total(cpu), 9)
        self.assertEqual(overlap(cpu, gpu), 6)
        self.assertEqual(overlap(gpu, cpu), 6)
        self.assertEqual(overlap([], gpu), 0)
