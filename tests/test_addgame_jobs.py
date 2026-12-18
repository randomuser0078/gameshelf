#!/usr/bin/env python3
"""tests/test_addgame_jobs.py: Add Game's compiles at a time follow the free memory (a28, 2026-12-15)."""
import os, sys, unittest
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'tools'))
import addgame


class Jobs(unittest.TestCase):
    def test_plenty_of_memory_changes_nothing(self):
        self.assertEqual(addgame.build_jobs(12, 23000), 12)   # this 32 GB PC during a normal session
        self.assertEqual(addgame.build_jobs(4, 23000), 4)

    def test_a_16_gb_pc_gets_fewer(self):
        j = addgame.build_jobs(12, 11000)   # 16 GB with a desktop open
        self.assertLess(j, 12); self.assertGreaterEqual(j, 4)
        self.assertLessEqual(addgame.BUILD_MB_BASE + j * addgame.BUILD_MB_PER_JOB, 11000)

    def test_never_under_two_and_never_over_the_asked(self):
        self.assertEqual(addgame.build_jobs(12, 3000), 2)
        self.assertEqual(addgame.build_jobs(1, 3000), 1)
        self.assertEqual(addgame.build_jobs(12, 0), 2)

    def test_reads_this_pc(self):
        self.assertGreater(addgame.mem_available_mb(), 500)
        self.assertIn(addgame.build_jobs(12), range(2, 13))


if __name__ == '__main__': unittest.main()
