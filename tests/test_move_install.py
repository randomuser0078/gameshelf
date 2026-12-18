#!/usr/bin/env python3
"""tests/test_move_install.py: tools/move_install.py on a made-up install (b45): every file lands where tools/gamepaths.py says,
the paths written inside follow, a plan changes nothing, and undo puts everything back. Run: python3 tests/test_move_install.py"""
import json, os, subprocess, sys, tempfile, unittest

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(HERE, '..', 'tools', 'move_install.py')
sys.path.insert(0, os.path.join(HERE, '..', 'tools'))
import gamepaths


def write(path, text=''):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'w', encoding='utf-8') as f: f.write(text)


def tree(root):
    out = {}
    for base, dirs, names in os.walk(root):
        for n in names:
            p = os.path.join(base, n)
            with open(p, encoding='utf-8', errors='replace') as f: out[os.path.relpath(p, root)] = f.read()
        for d in dirs:
            if not os.listdir(os.path.join(base, d)): out[os.path.relpath(os.path.join(base, d), root) + '/'] = ''
    return out


class MoveInstall(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(); t = self.t = os.path.realpath(self.tmp.name)
        self.home = os.path.join(t, 'home'); self.games = os.path.join(t, 'oldgames'); self.root = os.path.join(t, 'Game Shelf')
        g = os.path.join(self.games, 'mkw'); e = os.path.join(g, 'MKW')
        for rel, text in [('MKW', 'program'), ('MKW_code.so', 'code'), ('MKW_build/a.o', 'o'), ('MKW.ini', 'renderer=vulkan\n'), ('MKW.env', 'A=1\n'),
                          ('MKW.hints', '1\n'), ('MKW.log', 'log'), ('MKW.prev-0123abcd', 'old program'), ('MKW_data/exefs/main', 'm'),
                          ('MKW_data/game.tsv', 't'), ('MKW_data/save/user/a.sav', 'save'), ('MKW_data/save-snapshots/20261201-101010/user/a.sav', 'older'),
                          ('MKW_nvn/cache/LAYOUT', '1'), ('MKW_nvn/vk/pipelines.tsv', 'p'), ('MKW_nvn/played-on.json', '{}'),
                          ('MKW_nvn/pipelines-10de-2c59.log', 'pl'), ('astc_cache/pack2.bin', 'pack'), ('captures/screenshot_20261201_101010.png', 'png'),
                          ('captures/amp/x.bin', 'dev'), ('reports/MKW-1/report.txt', 'r'), ('inputs/MKW-1.txt', 'i'), ('mem-dedicated-101010.txt', 'mem'),
                          ('my-notes.txt', 'mine')]:
            write(os.path.join(g, rel), text)
        write(e + '_nvn/prepare.json', json.dumps({'textures': {'identity': {'pack': os.path.join(g, 'astc_cache')}}}))
        write(e + '_nvn/cache/prebuild.json', json.dumps({'identity': {'sources': [['exefs', ['dir', [e + '_data/exefs', 5]]]]}, 'keys': {}}))
        write(e + '.swap.json', json.dumps({'old': e + '.prev-0123abcd', 'oldMd5': 'x'}))
        write(os.path.join(self.games, 'translators', 'aaaaaaaaaaaaaaaa', 'nxs_live.py'), 'tr')
        d = os.path.join(self.home, '.local/share/gameshelf')
        write(os.path.join(d, 'games.json'), json.dumps({'gpu': 'auto', 'games': [{'id': 'mkw', 'title': 'Mario Kart: World', 'exe': e, 'cover': 'art/mkw-cover.jpg'}]}))
        write(os.path.join(d, 'games.json.bak'), '{}'); write(os.path.join(d, 'art/mkw-cover.jpg'), 'jpg')
        write(os.path.join(self.home, '.local/state/gameshelf/addgame-history.json'), '{}')
        write(os.path.join(self.home, '.cache/gameshelf-recomp/gpus.json'), '{}')
        write(os.path.join(self.home, '.local/share/applications/gameshelf-game-mkw.desktop'), 'Exec=gameshelf --play mkw\nX-GameShelf-Data=%s\n' % d)
        self.env = dict(os.environ, HOME=self.home, SWR_GAMES=self.games, SWR_ROOT=self.root, XDG_CONFIG_HOME=os.path.join(self.home, '.config'), SWR_MOVE_SKIP_BUSY='1')
        for k in ('XDG_DATA_HOME', 'XDG_STATE_HOME', 'XDG_CACHE_HOME'): self.env.pop(k, None)

    def tearDown(self): self.tmp.cleanup()

    def run_tool(self, *args):
        return subprocess.run([sys.executable, TOOL] + list(args), env=self.env, capture_output=True, text=True)

    def test_plan_changes_nothing(self):
        before = tree(self.t)
        r = self.run_tool('plan'); self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual(tree(self.t), before)
        self.assertIn('Mario Kart World', r.stdout)

    def test_move_and_undo(self):
        before = tree(self.t)
        r = self.run_tool('move'); self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        R = os.path.join(self.root, 'Games', 'Mario Kart World'); e = os.path.join(R, 'Game', 'MKW')
        p = gamepaths.of(e); self.assertEqual(p.layout, 2)
        for path, text in [(e, 'program'), (e + '_code.so', 'code'), (e + '_build/a.o', 'o'), (p.ini, 'renderer=vulkan\n'), (p.env, 'A=1\n'),
                           (p.hints, '1\n'), (p.log, 'log'), (p.prev('0123abcd'), 'old program'), (p.data + '/exefs/main', 'm'), (p.game_tsv, 't'),
                           (p.save + '/user/a.sav', 'save'), (p.snapshots + '/20261201-101010/user/a.sav', 'older'), (p.shaders + '/LAYOUT', '1'),
                           (p.pipelines + '/pipelines.tsv', 'p'), (p.played_on, '{}'), (p.logs + '/pipelines-10de-2c59.log', 'pl'),
                           (p.textures + '/pack2.bin', 'pack'), (p.screenshots + '/screenshot_20261201_101010.png', 'png'),
                           (p.logs + '/captures/amp/x.bin', 'dev'), (p.reports + '/MKW-1/report.txt', 'r'), (p.logs + '/inputs/MKW-1.txt', 'i'),
                           (p.logs + '/mem-dedicated-101010.txt', 'mem'),
                           (self.root + '/Shelf/Covers/mkw-cover.jpg', 'jpg'), (self.root + '/Shelf/Backups/games.json.bak', '{}'),
                           (self.root + '/System/Add Game/addgame-history.json', '{}'), (self.root + '/System/Cache/gpus.json', '{}'),
                           (self.root + '/System/Translators/aaaaaaaaaaaaaaaa/nxs_live.py', 'tr'), (self.root + '/layout', '2\n'),
                           (self.games + '/mkw/my-notes.txt', 'mine')]:
            self.assertTrue(os.path.isfile(path), path)
            self.assertEqual(open(path).read(), text, path)
        shelf = json.load(open(self.root + '/Shelf/games.json'))
        self.assertEqual(shelf['games'][0]['exe'], e); self.assertEqual(shelf['games'][0]['cover'], 'Covers/mkw-cover.jpg'); self.assertEqual(shelf['gpu'], 'auto')
        self.assertEqual(json.load(open(p.prepare_json))['textures']['identity']['pack'], p.textures)
        self.assertEqual(json.load(open(p.swap))['old'], p.prev('0123abcd'))
        self.assertEqual(json.load(open(p.shaders + '/prebuild.json'))['identity']['sources'][0][1][1][0], p.prepared + '/prebuild-view/MKW_data/exefs')
        self.assertIn('X-GameShelf-Data=%s/Shelf\n' % self.root, open(self.home + '/.local/share/applications/gameshelf-game-mkw.desktop').read())
        # the old small folders stay; a second move is refused
        self.assertTrue(os.path.isfile(self.home + '/.local/share/gameshelf/games.json'))
        self.assertEqual(self.run_tool('move').returncode, 1)
        r = self.run_tool('undo'); self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        after = tree(self.t)
        left = {k: v for k, v in after.items() if k not in before}
        self.assertEqual(sorted(left), ['Game Shelf/System/move-journal.json.undone'], left)
        self.assertEqual({k: v for k, v in after.items() if k in before}, before)


if __name__ == '__main__':
    unittest.main()
