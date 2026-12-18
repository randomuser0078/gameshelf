"""tools/swr-python (2026-12-02): which Python the tools, run-game and the runtime use. Fake interpreters (shell scripts that pass
or fail the version check) in a temporary copy of the layout. python3 -m unittest tests/test_swr_python.py"""
import os, shutil, subprocess, sys, tempfile, unittest

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


@unittest.skipIf(sys.platform == 'win32', 'bash script')
class SwrPython(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix='s2r-swrpython-test-')
        self.repo = os.path.join(self.tmp, 'repo'); os.makedirs(os.path.join(self.repo, 'tools'))
        shutil.copy2(os.path.join(REPO, 'tools', 'swr-python'), os.path.join(self.repo, 'tools'))
        self.home = os.path.join(self.tmp, 'home'); os.makedirs(os.path.join(self.home, '.config', 'switchrecomp'))
        self.bin = os.path.join(self.tmp, 'bin'); os.makedirs(self.bin)

    def tearDown(self): shutil.rmtree(self.tmp)

    def fake(self, path, ok=True):
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, 'w') as f: f.write('#!/bin/sh\nexit %d\n' % (0 if ok else 1))   # the version check's answer
        os.chmod(path, 0o755); return path

    def config(self, text):
        with open(os.path.join(self.home, '.config', 'switchrecomp', 'paths.env'), 'w') as f: f.write(text)

    def run_it(self, env_py=None, why=False):
        env = {'HOME': self.home, 'PATH': self.bin + ':/usr/bin:/bin'}
        if env_py is not None: env['SWR_PYTHON'] = env_py
        # /usr/bin and /bin are needed for the script's own tools (sed, readlink); a python3 there would be found last: hide it by
        # putting a failing fake python3 first on the PATH unless a test puts a working one
        if not os.path.exists(os.path.join(self.bin, 'python3')): self.fake(os.path.join(self.bin, 'python3'), ok=False)
        r = subprocess.run([os.path.join(self.repo, 'tools', 'swr-python')] + (['--why'] if why else []), env=env, capture_output=True, text=True)
        return r.returncode, r.stdout.strip(), r.stderr

    def test_bundled_before_path(self):
        b = self.fake(os.path.join(self.repo, 'python', 'bin', 'python3'))
        p = self.fake(os.path.join(self.bin, 'python3'))
        self.assertEqual(self.run_it(why=True)[1], b + '\tbundled')

    def test_path_python_when_nothing_bundled(self):
        p = self.fake(os.path.join(self.bin, 'python3'))
        self.assertEqual(self.run_it()[1], p)

    def test_environment_wins(self):
        self.fake(os.path.join(self.repo, 'python', 'bin', 'python3'))
        e = self.fake(os.path.join(self.tmp, 'mine', 'python3'))
        self.assertEqual(self.run_it(env_py=e)[1], e)

    def test_config_with_tilde_quotes_and_comment(self):
        c = self.fake(os.path.join(self.home, 'py', 'bin', 'python3'))
        self.config('# mine\nSWR_GAMES=~/games\nSWR_PYTHON="~/py/bin/python3"   # portable\n')
        self.assertEqual(self.run_it(why=True)[1], c + '\tSWR_PYTHON (paths.env)')

    def test_unusable_setting_is_said_and_skipped(self):
        bad = self.fake(os.path.join(self.tmp, 'old', 'python3'), ok=False)   # e.g. a 3.12
        b = self.fake(os.path.join(self.repo, 'python', 'bin', 'python3'))
        rc, out, err = self.run_it(env_py=bad)
        self.assertEqual((rc, out), (0, b)); self.assertIn('not a working Python 3.14', err)

    def test_missing_setting_is_said_and_skipped(self):
        b = self.fake(os.path.join(self.repo, 'python', 'bin', 'python3'))
        rc, out, err = self.run_it(env_py=os.path.join(self.tmp, 'nothing-here'))
        self.assertEqual((rc, out), (0, b)); self.assertIn('skipped', err)

    def test_none_at_all(self):
        rc, out, err = self.run_it()
        self.assertEqual((rc, out), (1, '')); self.assertIn('no Python 3.14 or newer', err)

    def test_real_interpreter_passes_the_check(self):
        # the real check, with this test's own interpreter (3.14+ on this machine) as the bundled one
        if sys.version_info < (3, 14): self.skipTest('needs 3.14')
        os.makedirs(os.path.join(self.repo, 'python', 'bin'))
        os.symlink(sys.executable, os.path.join(self.repo, 'python', 'bin', 'python3'))
        self.assertEqual(self.run_it(why=True)[1].split('\t')[1], 'bundled')


if __name__ == '__main__':
    unittest.main()
