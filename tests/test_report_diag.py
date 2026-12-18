#!/usr/bin/env python3
"""tools/report.py --diagnostics (b17, 2026-12-10): the text Game Shelf's Copy diagnostics puts on the clipboard, in a made-up game
folder (no games needed): python3 tests/test_report_diag.py"""
import os, sys, tempfile, time, unittest
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'tools'))
import report


class Scrub(unittest.TestCase):
    def test_home_user_host(self):
        t = report.scrub('/home/ann/g ann@box annie ann-2 box', home='/home/ann', user='ann', host='box')
        self.assertEqual(t, '~/g <user>@<host> annie <user>-2 <host>')

    def test_short_names_and_kernel_left(self):
        k = os.uname().release
        self.assertEqual(report.scrub('jo x ' + k, home='/home/jo', user='jo', host=k.split('-')[-1] or 'zz'), 'jo x ' + k)


class ScrubFolder(unittest.TestCase):
    def test_text_files_only(self):
        home = os.path.expanduser('~')
        with tempfile.TemporaryDirectory() as d:
            os.makedirs(os.path.join(d, 'settings'))
            with open(os.path.join(d, 'system.txt'), 'w') as f: f.write('game program %s/Games/X/Game/X md5 0\n' % home)
            with open(os.path.join(d, 'settings', 'X.ini'), 'w') as f: f.write('dir=%s/y\n' % home)
            with open(os.path.join(d, 'shot.png'), 'wb') as f: f.write(home.encode() + b'\x00\xff')
            report.scrub_folder(d)
            self.assertEqual(open(os.path.join(d, 'system.txt')).read(), 'game program ~/Games/X/Game/X md5 0\n')
            self.assertEqual(open(os.path.join(d, 'settings', 'X.ini')).read(), 'dir=~/y\n')
            self.assertEqual(open(os.path.join(d, 'shot.png'), 'rb').read(), home.encode() + b'\x00\xff')


class Diagnostics(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.exe = os.path.join(self.tmp.name, 'DiagGame')
        with open(self.exe, 'wb') as f: f.write(b'x')
        with open(self.exe + '.log', 'w') as f: f.write(''.join('[ %d.00] line %d %s\n' % (i, i, self.tmp.name) for i in range(400)))

    def tearDown(self): self.tmp.cleanup()

    def test_log_alone(self):
        t = report.diagnostics(self.exe, time.time())
        self.assertIn('the log alone', t)
        self.assertIn('line 399', t); self.assertNotIn('line 200 ', t)   # the last 150 lines

    def test_newest_report_folder(self):
        old = os.path.join(self.tmp.name, 'reports', 'DiagGame-20261201-000000-crash'); os.makedirs(old)
        new = os.path.join(self.tmp.name, 'reports', 'DiagGame-20261210-000000-crash'); os.makedirs(new)
        with open(os.path.join(old, 'summary.md'), 'w') as f: f.write('OLD')
        with open(os.path.join(new, 'summary.md'), 'w') as f: f.write('NEW summary')
        with open(os.path.join(new, 'coredump.txt'), 'w') as f: f.write('\n'.join('bt %d' % i for i in range(100)))
        t0 = time.time() - 100
        os.utime(old, (t0, t0))
        t = report.diagnostics(self.exe, time.time() - 50)
        self.assertIn('NEW summary', t); self.assertNotIn('OLD', t)
        self.assertIn('bt 59', t); self.assertNotIn('bt 60', t)   # the first 60 lines of the backtrace

    def test_capped(self):
        with open(self.exe + '.log', 'w') as f: f.write(('x' * 900 + '\n') * 150)
        t = report.diagnostics(self.exe)
        self.assertLessEqual(len(t), report.DIAG_MAX + 100)
        self.assertIn('characters left out', t)


if __name__ == '__main__':
    unittest.main()
