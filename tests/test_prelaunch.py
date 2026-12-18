#!/usr/bin/env python3
"""tools/prelaunch.py's runtime swap decision (swap_due) and the translator it implies for work done ahead of a start (a19,
2026-12-04), in a made-up folder (no games needed): python3 tests/test_prelaunch.py"""
import json, os, sys, tempfile, time, unittest
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'tools'))
import prelaunch


class SwapDue(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(); root = self.tmp.name
        os.makedirs(os.path.join(root, 'bin')); os.makedirs(os.path.join(root, 'games'))
        self.saved = prelaunch.HERE, prelaunch.RUNTIME
        prelaunch.HERE = root; prelaunch.RUNTIME = os.path.join(root, 'bin', 'runtime_linux_x11')
        self.exe = os.path.join(root, 'games', 'Game')
        self.write(self.exe, b'old runtime', age=3600)
        self.write(prelaunch.RUNTIME, b'new runtime', age=600)
        self.old, self.new = prelaunch.md5(self.exe), prelaunch.md5(prelaunch.RUNTIME)
        os.environ.pop('PRELAUNCH_ANY_RUNTIME', None)

    def tearDown(self):
        prelaunch.HERE, prelaunch.RUNTIME = self.saved; self.tmp.cleanup()

    def write(self, path, data, age):
        with open(path, 'wb') as f: f.write(data)
        t = time.time() - age; os.utime(path, (t, t))

    def checks(self, verdict, games=('Game',)):
        with open(os.path.join(prelaunch.HERE, 'bin', 'runtime-checks.json'), 'w') as f:
            json.dump({self.new: {'verdict': verdict, 'games': {g: {'verdict': verdict} for g in games}}}, f)

    def test_not_checked(self):
        old, new, why = prelaunch.swap_due(self.exe)
        self.assertEqual((old, new), (self.old, None)); self.assertIn('not checked yet', why)

    def test_failed(self):
        self.checks('fail'); self.assertIn('failed its check', prelaunch.swap_due(self.exe)[2])

    def test_checked_without_this_game(self):
        self.checks('pass', games=('Other',)); self.assertIsNone(prelaunch.swap_due(self.exe)[1])

    def test_due(self):
        self.checks('warn'); self.assertEqual(prelaunch.swap_due(self.exe), (self.old, self.new, None))

    def test_settling_build_and_newer_game_copy(self):
        self.checks('pass')
        self.write(prelaunch.RUNTIME, b'new runtime', age=5)          # still being written
        self.assertIsNone(prelaunch.swap_due(self.exe)[1])
        self.write(prelaunch.RUNTIME, b'new runtime', age=600)
        self.write(self.exe, b'old runtime', age=60)                  # a test build put in the game folder by hand
        self.assertIsNone(prelaunch.swap_due(self.exe)[1])

    def test_release_takes_its_runtime(self):   # no check record, the game's copy newer by time: still due, and only for that runtime
        self.write(self.exe, b'old runtime', age=5)
        with open(os.path.join(prelaunch.HERE, 'bin', 'release-runtime.json'), 'w') as f: json.dump({'md5': self.new}, f)
        self.assertEqual(prelaunch.swap_due(self.exe)[:2], (self.old, self.new))
        with open(os.path.join(prelaunch.HERE, 'bin', 'release-runtime.json'), 'w') as f: json.dump({'md5': 'other'}, f)
        self.assertIsNone(prelaunch.swap_due(self.exe)[1])

    def test_rolled_back(self):
        self.checks('pass')
        with open(self.exe + '.swap.json', 'w') as f: json.dump({'rolledBack': 'x', 'newMd5': self.new}, f)
        self.assertIsNone(prelaunch.swap_due(self.exe)[1])

    def test_swap_runtime_still_swaps(self):
        self.checks('pass')
        msg = prelaunch.swap_runtime(self.exe)
        self.assertIn('runtime updated', msg)
        self.assertEqual(prelaunch.md5(self.exe), self.new)
        self.assertTrue(os.path.isfile(self.exe + '.prev-' + self.old[:8]))
        self.assertIsNone(prelaunch.swap_due(self.exe)[1])            # done: nothing due any more

    def test_translator_for_upcoming(self):
        import translator
        seen = []
        saved = translator.for_runtime
        translator.for_runtime = lambda game, rmd5: (seen.append(rmd5) or '/t', 'translator x')
        try:
            self.checks('pass')
            prelaunch.translator_for(self.exe)
            path, why = prelaunch.translator_for(self.exe, upcoming=True)
            self.assertEqual(seen, [self.old, self.new]); self.assertIn('next start brings', why)
            os.remove(os.path.join(prelaunch.HERE, 'bin', 'runtime-checks.json'))
            prelaunch.translator_for(self.exe, upcoming=True)
            self.assertEqual(seen[-1], self.old)                       # no swap due: the runtime it has
        finally:
            translator.for_runtime = saved



class SaveExport(unittest.TestCase):
    """b28: --export-save / --import-save, in a made-up game folder"""
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(); root = self.tmp.name
        self.exe = os.path.join(root, 'ShelfTestGameQ')
        self.save = self.exe + '_data/save'
        os.makedirs(os.path.join(self.save, 'slot'))
        self.put('slot/data.bin', b'progress 1'); self.put('meta', b'm')
        self.out = os.path.join(root, 'out.tar.gz')

    def tearDown(self): self.tmp.cleanup()

    def put(self, rel, data):
        with open(os.path.join(self.save, rel), 'wb') as f: f.write(data)

    def read(self, rel):
        with open(os.path.join(self.save, rel), 'rb') as f: return f.read()

    def test_round_trip_keeps_the_replaced_save(self):
        prelaunch.export_save(self.exe, self.out, '0400ABC', 'Test')
        self.assertFalse(os.path.exists(self.out + '.part'))
        self.put('slot/data.bin', b'progress 2')
        msg = prelaunch.import_save(self.exe, self.out, '0400abc')
        self.assertEqual(self.read('slot/data.bin'), b'progress 1')
        self.assertIn('kept as', msg)
        saves = prelaunch.list_saves(self.exe)
        self.assertEqual(len(saves), 2)          # the import, and the save it replaced
        self.assertEqual(sum(s['current'] for s in saves), 1)
        snaps = self.exe + '_data/save-snapshots'
        self.assertFalse([n for n in os.listdir(snaps) if n.endswith('.importing')])

    def test_other_game_refused(self):
        prelaunch.export_save(self.exe, self.out, '0400abc', 'Some Game')
        with self.assertRaises(SystemExit) as e: prelaunch.import_save(self.exe, self.out, '0400def')
        self.assertIn('another game (Some Game)', str(e.exception))
        self.assertEqual(self.read('slot/data.bin'), b'progress 1')

    def test_no_save_to_export(self):
        os.remove(os.path.join(self.save, 'slot/data.bin')); os.remove(os.path.join(self.save, 'meta')); os.rmdir(os.path.join(self.save, 'slot'))
        with self.assertRaises(SystemExit): prelaunch.export_save(self.exe, self.out, '0400abc')
        self.assertFalse(os.path.exists(self.out))

    def bad_archive(self, add):
        import io, tarfile
        with tarfile.open(self.out, 'w:gz') as t:
            m = json.dumps({'format': 1, 'title_id': '0400abc'}).encode()
            i = tarfile.TarInfo(prelaunch.EXPORT_MANIFEST); i.size = len(m); t.addfile(i, io.BytesIO(m))
            add(t)

    def test_links_and_escapes_refused(self):
        import io, tarfile
        def link(t):
            i = tarfile.TarInfo('save/x'); i.type = tarfile.SYMTYPE; i.linkname = '/etc/passwd'; t.addfile(i)
        def escape(t):
            i = tarfile.TarInfo('save/../../evil'); i.size = 1; t.addfile(i, io.BytesIO(b'x'))
        def outside(t):
            i = tarfile.TarInfo('other/file'); i.size = 1; t.addfile(i, io.BytesIO(b'x'))
        for add in (link, escape, outside):
            self.bad_archive(add)
            with self.assertRaises(SystemExit) as e: prelaunch.import_save(self.exe, self.out, '0400abc')
            self.assertIn('something other than a save', str(e.exception))
        self.assertEqual(self.read('slot/data.bin'), b'progress 1')
        self.assertFalse(os.path.exists(os.path.join(self.tmp.name, 'evil')))

    def test_not_an_export(self):
        with open(self.out, 'wb') as f: f.write(b'not a tar at all')
        with self.assertRaises(SystemExit) as e: prelaunch.import_save(self.exe, self.out, '0400abc')
        self.assertIn('not a save exported', str(e.exception))
        prelaunch.export_save(self.exe, self.out, '0400abc')
        with open(self.out, 'rb') as f: whole = f.read()
        with open(self.out, 'wb') as f: f.write(whole[:len(whole) // 2])
        with self.assertRaises(SystemExit): prelaunch.import_save(self.exe, self.out, '0400abc')
        self.assertEqual(self.read('slot/data.bin'), b'progress 1')


if __name__ == '__main__':
    unittest.main()
