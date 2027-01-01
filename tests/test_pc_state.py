"""tools/pc_state.py and what runtime_check.py makes of it."""
import os, sys, tempfile, unittest
sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'tools'))
import pc_state as S
import runtime_check as C

class State(unittest.TestCase):
    def test_rows(self):
        r = S.nv_row('P3, 1200, 6001, 45.30, 50, 37, 0x0000000000000004')
        self.assertEqual((r['pstate'], r['gpu_mhz'], r['watt']), ('P3', 1200.0, 45.3)); self.assertEqual(S.nv_row('garbage'), {})
        self.assertIsNone(S.nv_row('P0, 1, 2, [N/A], 3, 4, 0x0')['watt'])
        self.assertEqual(S.vmstat('compact_stall 5\nallocstall_normal 2\nallocstall_movable 3\npgmajfault 9\n'), {'compact': 5, 'allocstall': 5, 'majfault': 9})
        self.assertEqual(S.pressure('some avg10=0.00 avg60=0.00 avg300=0.00 total=2500\nfull avg10=0 total=9\n'), 2.5)
    def test_summary(self):
        with tempfile.TemporaryDirectory() as d:
            p = os.path.join(d, 'x.tsv')
            with open(p, 'w') as f:
                f.write('# nvidia\n' + '\t'.join(S.COLS) + '\n')
                for t in range(10): f.write('\t'.join([str(t), 'P0' if t else 'P8', str(1000 + (t > 4) * 1000), '6001', '80', '50', '30', '0x4' if t > 7 else '0x0', str(t * 2), '0', '0', '10', '0']) + '\n')
            s = S.summary(p, 5, 9)
            self.assertEqual((s['gpu_mhz'], s['pstate'], s['compact'], s['limits']), (2000, 'P0', 8, {'power cap': 0.4}))
            self.assertIn('2000 MHz', S.words(s)); self.assertEqual(S.summary(p, 50, 60), {}); self.assertEqual(S.summary(p + 'none', 0, 9), {})
    def test_prewarm(self):
        line = '[vk] pipeline prewarm done: %d of 3628 listed made ahead (%s s of creation on 2 background threads), 0 skipped'
        self.assertEqual(C.prewarm_ms([line % (3627, '0.1')]), 0.03); self.assertEqual(C.prewarm_ms([line % (1000, '45.0')]), 45.0); self.assertIsNone(C.prewarm_ms([line % (3, '1.0')])); self.assertIsNone(C.prewarm_ms([]))
    def test_compare(self):
        m = dict(hard=[], brightness=50, frames=100, fps=60, p99_ms=17, gpu_ms=3.4, zero_runs=0, red={}, moving=True, report=True, pc={'gpu_mhz': 900, 'pstate': 'P5'}, prewarm_ms_each=0.1)
        v, why = C.compare(m, dict(m, gpu_ms=1.6, pc={}))
        self.assertEqual(v, 'warn'); self.assertTrue(any('900 MHz, P5' in w for w in why))
        self.assertTrue(any('compiled its pipelines anew' in w for w in C.compare(dict(m, prewarm_ms_each=40.0), m)[1]))

if __name__ == '__main__': unittest.main()
