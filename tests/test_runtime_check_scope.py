#!/usr/bin/env python3
"""tools/runtime_check.py's scoped checks (--proof, 2026-12-04): proof matching, the smoke recipe and the smoke verdict, no games run:
python3 tests/test_runtime_check_scope.py"""
import json, os, sys, tempfile, unittest
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'tools'))
import runtime_check as rc


def m(**k):
    d = {'hard': [], 'red': {}, 'brightness': 40.0, 'frames': 3000, 'fps': 60.0}; d.update(k); return d


class Scope(unittest.TestCase):
    def proof(self, data):
        f = tempfile.NamedTemporaryFile('w', suffix='.json', delete=False); json.dump(data, f); f.close(); self.addCleanup(os.remove, f.name); return f.name

    def test_proof_for_another_runtime_is_refused(self):
        p = self.proof({'runtime': 'a' * 32, 'games': {'DKB': {'reached': False}}})
        with self.assertRaises(SystemExit): rc.load_proof(p, 'b' * 32)

    def test_only_games_shown_unreached(self):
        p = self.proof({'runtime': 'a' * 32, 'games': {'DKB': {'reached': False, 'evidence': 'x'}, 'Splatoon': {'reached': True}, 'MKW': {}}})
        self.assertEqual(rc.load_proof(p, 'a' * 32), {'DKB': 'x'})   # no "reached" at all is not a proof

    def test_smoke_recipe(self):
        r = rc.smoke_recipe(rc.RECIPES['StarFox'])
        self.assertEqual(r['seconds'], rc.SMOKE_S); self.assertTrue(r['smoke'])
        self.assertNotIn('expect', r); self.assertNotIn('measure_from', r); self.assertEqual(r['replay'], rc.RECIPES['StarFox']['replay'])   # the replay kept (replay-flight.txt since 12-08)
        self.assertNotIn('smoke', rc.RECIPES['StarFox'])   # the full recipe is untouched

    def test_smoke_verdicts(self):
        b = {'frames': 10500, 'ran_s': 181, 'red': {'old kind': 1}}
        self.assertEqual(rc.compare_smoke(m(), b)[0], 'pass')
        self.assertEqual(rc.compare_smoke(m(fps=20.0), b)[0], 'pass')              # no FPS comparison in 60 s
        self.assertEqual(rc.compare_smoke(m(frames=1000), b)[0], 'fail')           # under half the baseline's rate (1740)
        self.assertEqual(rc.compare_smoke(m(hard=['svcBreak']), b)[0], 'fail')
        self.assertEqual(rc.compare_smoke(m(brightness=2.0), b)[0], 'fail')
        self.assertEqual(rc.compare_smoke(m(red={'old kind': 3, 'new kind': 1}), b)[0], 'warn')


if __name__ == '__main__':
    unittest.main()
