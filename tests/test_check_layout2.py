#!/usr/bin/env python3
"""tests/test_check_layout2.py: runtime_check.check_folder for a one-folder game (b45): the check folder has the same layout, the
game's own save and ini are copied (never touched), the rest is linked."""
import os, sys, tempfile, unittest
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'tools'))
import gamepaths, runtime_check as rc


class CheckFolder(unittest.TestCase):
    def test_one_folder_game(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = os.path.join(tmp, 'Games', 'Alpha Game', 'Game', 'Alpha'); gp = gamepaths.of(exe, layout=2)
            for d in gp.folders() + [gp.shaders]: os.makedirs(d, exist_ok=True)
            w = lambda p, t='x': open(p, 'w').write(t)
            w(os.path.join(gp.exe_dir, 'layout'), '2\n'); w(exe, 'old runtime'); w(gp.code); w(gp.ini, 'renderer=vulkan\n'); w(gp.env); w(gp.hints)
            w(gp.game_tsv); w(os.path.join(gp.save, 'slot'), 'the real save'); w(os.path.join(gp.snapshots, 'older'))
            runtime = os.path.join(tmp, 'rt'); w(runtime, 'runtime under test')
            rc.RUNS = os.path.join(tmp, 'checks', 'run'); os.makedirs(rc.RUNS)
            new = gamepaths.of(rc.check_folder(exe, runtime))
            self.assertEqual(new.layout, 2)
            self.assertEqual(open(new.exe).read(), 'runtime under test')
            self.assertTrue(os.path.islink(new.code) and os.path.islink(new.game_tsv) and os.path.islink(new.env) and os.path.islink(new.prepared))
            self.assertTrue(os.path.isfile(new.ini) and not os.path.islink(new.ini))
            self.assertEqual(open(os.path.join(new.save, 'slot')).read(), 'the real save')
            self.assertFalse(os.path.islink(new.save)); self.assertFalse(os.path.exists(new.snapshots))
            self.assertTrue(os.path.isdir(new.logs) and os.path.realpath(new.shaders) == os.path.realpath(gp.shaders))
            w(os.path.join(new.save, 'slot'), 'the check wrote here')
            self.assertEqual(open(os.path.join(gp.save, 'slot')).read(), 'the real save')
            new2 = rc.check_folder(exe, runtime)   # a second check starts from a clean folder
            self.assertEqual(open(os.path.join(gamepaths.of(new2).save, 'slot')).read(), 'the real save')


if __name__ == '__main__':
    unittest.main()
