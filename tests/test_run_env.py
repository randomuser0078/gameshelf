#!/usr/bin/env python3
"""tools/addgame.py write_run_env (a26 2026-12-11): a profile's run.env (switches a game needs on every run) reaches <Name>.env beside
the game, which run-game sources after Game Shelf's choice. Sports Resort must run docked: python3 tests/test_run_env.py"""
import os, shutil, subprocess, sys, tempfile, unittest
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'tools'))
import addgame

SSR = '04008E001F098000'   # Nintendo Switch Sports Resort: profiles/<SSR>/run.env sets SWR_DOCKED=1
OCARINA = '0400486024DEC000'   # run.env: SWR_NEEDS_RAM_GB_INTEGRATED=24 (a28, 2026-12-15), as Mario Kart World's
MKW = '0400C3F00006E000'
NONE = '0400D4201C6EA000'   # no run.env


def sourced(path, var):
    """the variable as run-game gets it: the file sourced by sh with set -a, over a value already in the environment (the shelf's)"""
    env = dict(os.environ, SWR_DOCKED='0')
    return subprocess.run(['sh', '-c', 'set -a; . "$1"; set +a; printf "%%s" "${%s:-}"' % var, 'sh', path], env=env,
                          capture_output=True, text=True, check=True).stdout


class RunEnv(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix='s2r-runenv-test-'); self.addCleanup(shutil.rmtree, self.tmp)
        self.env = os.path.join(self.tmp, 'Game.env')

    def read(self):
        with open(self.env, encoding='utf-8') as f: return f.read()

    def test_new_game_gets_the_profile(self):
        self.assertEqual(addgame.write_run_env(SSR, self.env), ['SWR_DOCKED'])
        self.assertEqual(sourced(self.env, 'SWR_DOCKED'), '1')   # wins over the shelf's handheld
        with open(os.path.join(addgame.HERE, 'profiles', SSR, 'run.env'), encoding='utf-8') as f: self.assertEqual(self.read(), f.read())

    def test_profile_wins_and_other_lines_stay(self):
        with open(self.env, 'w') as f: f.write('# my notes\nNXRT_VK_SOMETHING=2\nexport SWR_DOCKED=0\n')
        addgame.write_run_env(SSR, self.env)
        text = self.read()
        self.assertIn('# my notes\nNXRT_VK_SOMETHING=2\n', text)
        self.assertNotIn('SWR_DOCKED=0', text)
        self.assertEqual(sourced(self.env, 'SWR_DOCKED'), '1')
        self.assertEqual(sourced(self.env, 'NXRT_VK_SOMETHING'), '2')

    def test_adding_again_changes_nothing(self):
        with open(self.env, 'w') as f: f.write('NXRT_VK_SOMETHING=2\n')
        addgame.write_run_env(SSR, self.env); first = self.read()
        addgame.write_run_env(SSR, self.env); addgame.write_run_env(SSR, self.env)
        self.assertEqual(self.read(), first)

    def test_this_pcs_file_is_what_add_game_writes(self):
        """the hand-made file beside the real Sports Resort says the same to run-game as the profile's"""
        import runtime_check as R
        g = next((g for g in R.shelf_games() if os.path.basename(g) == 'NintendoSwitchSportsResort'), None)
        if not g or not os.path.isfile(g + '.env'): self.skipTest('Sports Resort is not on this shelf')
        shutil.copyfile(g + '.env', self.env)
        before = sourced(self.env, 'SWR_DOCKED')
        addgame.write_run_env(SSR, self.env)
        self.assertEqual((before, sourced(self.env, 'SWR_DOCKED')), ('1', '1'))

    def test_game_without_run_env(self):
        self.assertEqual(addgame.write_run_env(NONE, self.env), [])
        self.assertFalse(os.path.exists(self.env))

    def test_memory_note_on_integrated_chips(self):
        for tid in (OCARINA, MKW):
            self.assertEqual(addgame.write_run_env(tid, self.env), ['SWR_NEEDS_RAM_GB_INTEGRATED'])
            self.assertEqual(sourced(self.env, 'SWR_NEEDS_RAM_GB_INTEGRATED'), '24')
            self.assertEqual(sourced(self.env, 'SWR_DOCKED'), '0')   # the shelf's display mode is left alone
            os.remove(self.env)


if __name__ == '__main__':
    unittest.main()
