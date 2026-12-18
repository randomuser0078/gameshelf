"""tools/nxshader/nxs_live.py work_dir (2026-12-02): the live translator's scratch folder beside the cache, not in /tmp.
python3 -m unittest tests/test_nxs_live_work.py"""
import os, shutil, subprocess, sys, tempfile, unittest

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(REPO, 'tools', 'nxshader'))
import nxs_live as L


@unittest.skipIf(sys.platform == 'win32', 'POSIX process check')
class WorkDir(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix='s2r-work-test-')
        self.saved = (tempfile.tempdir, {v: os.environ.get(v) for v in ('TMPDIR', 'TMP', 'TEMP')})
        self.said = []

    def tearDown(self):
        tempfile.tempdir = self.saved[0]
        for v, x in self.saved[1].items():
            if x is None: os.environ.pop(v, None)
            else: os.environ[v] = x
        shutil.rmtree(self.tmp)

    def dead_pid(self):
        p = subprocess.Popen([sys.executable, '-c', 'pass']); p.wait()
        return p.pid   # finished and reaped: no such process now

    def test_beside_the_cache_and_every_temp_file_inside(self):
        w = L.work_dir(self.tmp, self.said.append)
        self.assertEqual(os.path.dirname(w), os.path.join(self.tmp, 'work'))
        self.assertTrue(os.path.basename(w).startswith('nxs_live_%d_' % os.getpid()))
        self.assertEqual(tempfile.gettempdir(), w)
        self.assertEqual(os.environ['TMPDIR'], w)
        fd, p = tempfile.mkstemp(); os.close(fd)
        self.assertEqual(os.path.dirname(p), w)

    def test_dead_runs_go_live_ones_and_others_stay(self):
        root = os.path.join(self.tmp, 'work'); os.makedirs(root)
        dead = os.path.join(root, 'nxs_live_%d_abc' % self.dead_pid())
        alive = os.path.join(root, 'nxs_live_%d_def' % os.getppid())   # a running process (this test's parent)
        other = os.path.join(root, 'notes')                             # not a run folder
        for d in (dead, alive, other): os.makedirs(d)
        target = os.path.join(self.tmp, 'precious'); os.makedirs(target)
        link = os.path.join(root, 'nxs_live_%d_lnk' % self.dead_pid()); os.symlink(target, link)
        L.work_dir(self.tmp, self.said.append)
        self.assertFalse(os.path.exists(dead))
        self.assertTrue(os.path.isdir(alive)); self.assertTrue(os.path.isdir(other))
        self.assertTrue(os.path.islink(link)); self.assertTrue(os.path.isdir(target))   # a link is never followed or removed

    def test_falls_back_when_the_cache_folder_refuses(self):
        blocker = os.path.join(self.tmp, 'cache'); open(blocker, 'w').close()   # a file where the cache folder should be
        w = L.work_dir(blocker, self.said.append)
        try:
            self.assertTrue(os.path.isdir(w)); self.assertTrue(self.said and 'refused' in self.said[0])
        finally: shutil.rmtree(w, ignore_errors=True)

    def test_pid_alive(self):
        self.assertTrue(L.pid_alive(os.getpid()))
        self.assertFalse(L.pid_alive(self.dead_pid()))


if __name__ == '__main__':
    unittest.main()
