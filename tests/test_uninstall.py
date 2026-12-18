#!/usr/bin/env python3
"""tests/test_uninstall.py: tools/storage.py remove (b45): exactly the game's own files go, in both folder layouts, with and
without its saves; another game in the same folder, a stranger's file and the dump are never touched.
Run: python3 tests/test_uninstall.py"""
import json, os, subprocess, sys, tempfile, unittest

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(HERE, '..', 'tools', 'storage.py')
sys.path.insert(0, os.path.join(HERE, '..', 'tools'))
import gamepaths


def write(path, text='x'):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'w', encoding='utf-8') as f: f.write(text)


def files(root):
    return sorted(os.path.relpath(os.path.join(b, n), root) for b, _, ns in os.walk(root) for n in ns)


class Uninstall(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(); t = self.t = os.path.realpath(self.tmp.name)
        self.shelf = os.path.join(t, 'shelf', 'games.json'); self.games = os.path.join(t, 'games')
        self.env = dict(os.environ, HOME=os.path.join(t, 'home'), SWR_GAMES=self.games, XDG_DATA_HOME=os.path.join(t, 'home/.local/share'))
        write(os.path.join(t, 'dump', 'Game.nup'), 'the dump')

    def tearDown(self): self.tmp.cleanup()

    def old_game(self, folder, n, gid):
        d = os.path.join(self.games, folder)
        for rel in (n, n + '_code.so', n + '.ini', n + '.log', n + '.prev-0123abcd', n + '_build/a.o', n + '_data/exefs/main', n + '_data/romfs.nup',
                    n + '_data/save/user/a.sav', n + '_data/save-snapshots/20261201-101010/user/a.sav', n + '_nvn/cache/LAYOUT'):
            write(os.path.join(d, rel))
        write(os.path.join(self.t, 'shelf', 'art', gid + '-cover.jpg'))
        return {'id': gid, 'title': n, 'exe': os.path.join(d, n), 'cover': 'art/%s-cover.jpg' % gid}

    def new_game(self, title, n, gid):
        p = gamepaths.new_game(self.games, title, n)
        for path in (p.exe, p.code, p.ini, p.log, p.data + '/exefs/main', p.save + '/user/a.sav', p.snapshots + '/20261201-101010/user/a.sav',
                     p.shaders + '/LAYOUT', p.screenshots + '/screenshot_1.png', p.prev('0123abcd')):
            write(path)
        return {'id': gid, 'title': title, 'exe': p.exe}

    def list_(self, entries):
        write(self.shelf, json.dumps({'gpu': 'auto', 'games': entries}))

    def run_tool(self, *args):
        r = subprocess.run([sys.executable, TOOL] + list(args) + ['--shelf', self.shelf], env=self.env, capture_output=True, text=True)
        return r.returncode, json.loads(r.stdout)

    def test_old_layout_everything(self):
        a = self.old_game('mkw', 'MKW', 'mkw'); b = self.old_game('dkb', 'DKB', 'dkb')
        write(os.path.join(self.games, 'mkw', 'captures', 's.png')); write(os.path.join(self.games, 'mkw', 'my-notes.txt'))
        self.list_([a, b])
        before_b = files(os.path.join(self.games, 'dkb'))
        rc, out = self.run_tool('remove', a['exe'], '--dry-run'); self.assertEqual(rc, 0); self.assertTrue(os.path.isfile(a['exe']))
        rc, out = self.run_tool('remove', a['exe']); self.assertEqual((rc, out['ok'], out['keptSaves']), (0, True, ''), out)
        self.assertEqual(files(os.path.join(self.games, 'mkw')), ['my-notes.txt'])          # a stranger's file stays, so its folder too
        self.assertEqual(files(os.path.join(self.games, 'dkb')), before_b)
        self.assertEqual([g['id'] for g in json.load(open(self.shelf))['games']], ['dkb'])
        self.assertEqual(json.load(open(self.shelf))['gpu'], 'auto')
        self.assertEqual(files(os.path.join(self.t, 'shelf')), ['art/dkb-cover.jpg', 'games.json', 'games.json.before-uninstall'])
        self.assertEqual(files(os.path.join(self.t, 'dump')), ['Game.nup'])

    def test_old_layout_keep_saves(self):
        a = self.old_game('mkw', 'MKW', 'mkw'); self.list_([a])
        rc, out = self.run_tool('remove', a['exe'], '--keep-saves'); self.assertEqual(rc, 0, out)
        self.assertEqual(files(os.path.join(self.games, 'mkw')), ['MKW_data/save-snapshots/20261201-101010/user/a.sav', 'MKW_data/save/user/a.sav'])
        self.assertEqual(out['keptSaves'], os.path.join(self.games, 'mkw', 'MKW_data'))

    def test_two_games_in_one_folder(self):
        a = self.old_game('', 'Ocarina', 'oca'); b = self.old_game('', 'OcarinaTwo', 'two'); write(os.path.join(self.games, 'captures', 's.png'))
        self.list_([a, b])
        rc, out = self.run_tool('remove', a['exe']); self.assertEqual(rc, 0, out)
        left = files(self.games)
        self.assertTrue(all(f.startswith('OcarinaTwo') or f == 'captures/s.png' for f in left), left)
        self.assertEqual(len([f for f in left if f.startswith('OcarinaTwo')]), 11)

    def test_new_layout(self):
        a = self.new_game('Mario Kart World', 'MKW', 'mkw'); b = self.new_game('Star Fox', 'StarFox', 'sf'); self.list_([a, b])
        rc, out = self.run_tool('remove', a['exe'], '--keep-saves'); self.assertEqual(rc, 0, out)
        self.assertEqual(files(os.path.join(self.games, 'Mario Kart World')), ['Saves/Current/user/a.sav', 'Saves/Earlier saves/20261201-101010/user/a.sav'])
        self.assertEqual(out['keptSaves'], os.path.join(self.games, 'Mario Kart World', 'Saves'))
        rc, out = self.run_tool('remove', b['exe']); self.assertEqual(rc, 0, out)
        self.assertFalse(os.path.exists(os.path.join(self.games, 'Star Fox')))
        self.assertEqual(json.load(open(self.shelf))['games'], [])

    def test_not_on_the_shelf(self):
        a = self.old_game('mkw', 'MKW', 'mkw'); self.list_([])
        rc, out = self.run_tool('remove', a['exe']); self.assertEqual((rc, out['ok']), (1, False))
        self.assertTrue(os.path.isfile(a['exe']))


if __name__ == '__main__':
    unittest.main()
