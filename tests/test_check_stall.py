#!/usr/bin/env python3
"""tools/runtime_check.py's standstill and late-input rules (2026-12-30), no games run: python3 tests/test_check_stall.py"""
import json, os, sys, tempfile, unittest
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'tools'))
import runtime_check as rc


def pace(t, frame, mx): return '[%7.2f] [nvn] frame pacing up to frame %d: 60.00 presents/s; present interval p50 16.67 / p95 16.72 / p99 20.91 / max %.2f ms; vsyncs' % (t, frame, mx)
def m(**k):
    d = {'hard': [], 'red': {}, 'brightness': 40.0, 'frames': 9000, 'fps': 60.0, 'p99_ms': 17, 'gpu_ms': 5, 'zero_runs': 0}; d.update(k); return d
B = dict(m(), longest_frame_ms=2000, replay_end=3472)


class Stall(unittest.TestCase):
    def test_numbers(self):
        log = [pace(10, 600, 146.06), pace(20, 1200, 16.82), 'x', pace(102.18, 1800, 67201.97), '[ 110.00] input: replay finished at guest frame 2099', pace(112.2, 2400, 17)]
        self.assertEqual(rc.stall_numbers(log), (67202, 2099))
        self.assertEqual(rc.stall_numbers(['[   3.87] FATAL: crashed']), (None, None))

    def test_a_standstill_at_the_end(self):
        log = [pace(10, 600, 17), pace(20, 1200, 17), pace(30, 1800, 17), '[  95.00] audio: sink']   # no frame for 65 s, the run ended in it
        self.assertEqual(rc.stall_numbers(log)[0], 45000)
        self.assertIsNone(rc.stall_numbers([pace(10, 600, 17), pace(20, 1200, 17), '[  29.00] audio'])[0] if False else None)
        self.assertEqual(rc.stall_numbers([pace(10, 600, 17), pace(20, 1200, 17), '[  29.00] audio'])[0], 17)

    def test_verdicts(self):
        v = lambda **k: rc.compare(m(**k), B)[0]
        self.assertEqual(v(longest_frame_ms=2300, replay=True, replay_end=3472), 'pass')
        self.assertEqual(v(longest_frame_ms=67204), 'fail')                                # Ocarina on AMD, 2026-12-30
        self.assertEqual(v(longest_frame_ms=7296), 'warn')                                 # 5 s over and more than twice
        self.assertEqual(v(longest_frame_ms=3900), 'pass')                                 # a slower load
        self.assertEqual(v(longest_frame_ms=2000, replay=True, replay_end=5257), 'fail')   # Sports Resort that day: input held up, "passed"
        self.assertEqual(v(longest_frame_ms=2000, replay=True, replay_end=3700), 'warn')
        self.assertEqual(v(longest_frame_ms=2000, replay=True, replay_end=None), 'warn')
        self.assertEqual(v(longest_frame_ms=2000, replay=False, replay_end=None), 'pass')  # a game without a recording
        self.assertIn('stood still for 67.2 s', ' '.join(rc.compare(m(longest_frame_ms=67204), B)[1]))

    def test_without_a_figure(self):
        b = m()   # an old baseline, its log gone, no reference
        self.assertEqual(rc.compare(m(longest_frame_ms=8000, replay=True, replay_end=9), b)[0], 'pass')
        self.assertEqual(rc.compare(m(longest_frame_ms=12000), b)[0], 'warn')
        self.assertEqual(rc.compare(m(longest_frame_ms=30000), b)[0], 'fail')
        self.assertEqual(rc.compare(m(longest_frame_ms=30000), None)[0], 'fail')            # a baseline run is not recorded with one
        self.assertEqual(rc.compare(m(), b)[0], 'pass')                                      # results from before the rule

    def test_smoke(self):
        self.assertEqual(rc.compare_smoke(m(longest_frame_ms=67204, replay=True, replay_end=None), B)[0], 'fail')
        self.assertEqual(rc.compare_smoke(m(longest_frame_ms=2100, replay=True, replay_end=None), B)[0], 'pass')   # a minute does not end the recording

    def test_where_the_baseline_figures_come_from(self):
        with tempfile.TemporaryDirectory() as d:
            old = rc.BUILDS, rc.STALL_REF
            rc.BUILDS, rc.STALL_REF = d, os.path.join(d, 'checks', 'stall-ref.json')
            try:
                run = os.path.join(d, 'checks', 'runtime-abcdef12-20261228-123140'); os.makedirs(run)
                b = dict(m(), runtime='abcdef12' + '0' * 24, date='20261228-123140')
                self.assertIsNone(rc.base_stall(b, 'MKW', 'nvidia')['longest_frame_ms'])                     # nothing known
                with open(os.path.join(run, 'DKB.log'), 'w') as f: f.write('[   1.00] [vk] device: AMD Radeon\n' + pace(10, 600, 250) + '\n[  40.00] input: replay finished at guest frame 2099\n')
                rc.stall_ref([run])
                self.assertEqual(json.load(open(rc.STALL_REF))['amd']['DKB']['replay_end'], 2099)
                other = dict(b, date='20261201-000000')                                                       # its run's log is gone
                self.assertEqual(rc.base_stall(other, 'DKB', 'amd')['longest_frame_ms'], 250)
                self.assertIsNone(rc.base_stall(other, 'DKB', 'nvidia')['longest_frame_ms'])                  # the other chip's is not its
                with open(os.path.join(run, 'MKW.log'), 'w') as f: f.write(pace(10, 600, 2200) + '\n')
                self.assertEqual(rc.base_stall(b, 'MKW', 'nvidia')['longest_frame_ms'], 2200)                 # the log of the run that made it
                self.assertEqual(rc.base_stall(dict(b, longest_frame_ms=5, replay_end=7), 'MKW', 'nvidia')['replay_end'], 7)   # its own
                self.assertIsNone(rc.base_stall(None, 'MKW', 'nvidia'))
            finally: rc.BUILDS, rc.STALL_REF = old


if __name__ == '__main__': unittest.main()
