#!/usr/bin/env python3
"""tests/test_move_root.py: tools/move_root.py (b47): a moved Game Shelf folder has every path its files hold put right, by the
move itself or by adopt after a move by hand; refusals leave everything as it was."""
import json, os, shutil, sys, tempfile, unittest
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'tools'))
import move_root, swrpaths


def make(root, apps):
    swrpaths.make_root(root)
    g = os.path.join(root, 'Games', 'Alpha Game'); exe = os.path.join(g, 'Game', 'Alpha')
    for d in ('Game', 'Saves/Current', 'Settings', 'Prepared graphics/prebuild-view/Alpha_nvn', 'Prepared graphics/Shaders'): os.makedirs(os.path.join(g, d))
    with open(exe, 'w') as f: f.write('x' * 1000)
    with open(os.path.join(g, 'Game', 'layout'), 'w') as f: f.write('2\n')
    with open(os.path.join(g, 'Saves', 'Current', 'slot'), 'w') as f: f.write('save')
    os.makedirs(os.path.join(g, 'Game', 'data'))
    os.symlink(os.path.join(g, 'Game', 'data'), os.path.join(g, 'Prepared graphics', 'prebuild-view', 'Alpha_data'))
    os.symlink(os.path.join(g, 'Prepared graphics', 'Shaders'), os.path.join(g, 'Prepared graphics', 'prebuild-view', 'Alpha_nvn', 'cache'))
    with open(os.path.join(g, 'Prepared graphics', 'prepare.json'), 'w') as f:
        json.dump({'textures': {'identity': {'pack': os.path.join(g, 'Prepared graphics', 'Textures'), 'sources': [['romfs', ['nup', ['/elsewhere/a.nup', 5]]]]}}}, f)
    with open(os.path.join(g, 'Prepared graphics', 'Shaders', 'prebuild.json'), 'w') as f:   # found on the real release folder, 12-15
        json.dump({'identity': {'sources': [['exefs', os.path.join(g, 'Prepared graphics', 'prebuild-view', 'Alpha_data', 'exefs')]]}, 'keys': {}}, f)
    with open(os.path.join(root, 'Shelf', 'games.json'), 'w') as f:
        json.dump({'games': [{'id': 'alpha', 'exe': exe, 'cover': 'Covers/alpha-cover.jpg'}], 'memory': 'full'}, f)
    with open(os.path.join(root, 'System', 'Add Game', 'addgame.json'), 'w') as f: json.dump({'exe': exe, 'state': 'done'}, f)
    os.makedirs(apps, exist_ok=True)
    with open(os.path.join(apps, 'gameshelf-game-alpha.desktop'), 'w') as f:
        f.write('[Desktop Entry]\nExec=gameshelf --play alpha\nIcon=%s/Shelf/Covers/alpha-cover.jpg\nX-GameShelf-Data=%s/Shelf\n' % (root, root))
    with open(os.path.join(apps, 'gameshelf-game-other.desktop'), 'w') as f:
        f.write('[Desktop Entry]\nIcon=%s/x.jpg\nX-GameShelf-Data=/another/shelf\n' % root)
    return exe


class Move(unittest.TestCase):
    def setUp(self):
        self.t = os.path.realpath(tempfile.mkdtemp(prefix='s2r-moveroot-', dir=os.path.expanduser('~/.cache')))
        self.root = os.path.join(self.t, 'Game Shelf'); self.apps = os.path.join(self.t, 'apps')
        self.exe = make(self.root, self.apps)

    def tearDown(self): shutil.rmtree(self.t)

    def check_right(self, new):
        exe = os.path.join(new, 'Games', 'Alpha Game', 'Game', 'Alpha'); g = os.path.join(new, 'Games', 'Alpha Game')
        with open(os.path.join(new, 'Shelf', 'games.json')) as f: shelf = json.load(f)
        self.assertEqual(shelf['games'][0]['exe'], exe); self.assertEqual(shelf['games'][0]['cover'], 'Covers/alpha-cover.jpg')
        with open(os.path.join(new, 'System', 'Add Game', 'addgame.json')) as f: self.assertEqual(json.load(f)['exe'], exe)
        with open(os.path.join(g, 'Prepared graphics', 'prepare.json')) as f: ident = json.load(f)['textures']['identity']
        self.assertEqual(ident['pack'], os.path.join(g, 'Prepared graphics', 'Textures'))
        self.assertEqual(ident['sources'][0][1][1][0], '/elsewhere/a.nup')   # the game file outside is not touched
        with open(os.path.join(g, 'Prepared graphics', 'Shaders', 'prebuild.json')) as f:
            self.assertEqual(json.load(f)['identity']['sources'][0][1], os.path.join(g, 'Prepared graphics', 'prebuild-view', 'Alpha_data', 'exefs'))
        self.assertEqual(os.readlink(os.path.join(g, 'Prepared graphics', 'prebuild-view', 'Alpha_data')), os.path.join(g, 'Game', 'data'))
        self.assertEqual(os.readlink(os.path.join(g, 'Prepared graphics', 'prebuild-view', 'Alpha_nvn', 'cache')), os.path.join(g, 'Prepared graphics', 'Shaders'))
        with open(os.path.join(self.apps, 'gameshelf-game-alpha.desktop')) as f: text = f.read()
        self.assertIn('X-GameShelf-Data=%s/Shelf\n' % new, text); self.assertIn('Icon=%s/Shelf/Covers' % new, text)
        with open(os.path.join(self.apps, 'gameshelf-game-other.desktop')) as f: self.assertIn('Icon=%s/x.jpg' % self.root, f.read())   # another shelf's
        self.assertEqual(swrpaths.recorded_location(new), new)
        with open(os.path.join(g, 'Saves', 'Current', 'slot')) as f: self.assertEqual(f.read(), 'save')

    def test_same_drive_move(self):
        new = os.path.join(self.t, 'elsewhere', 'My Shelf')
        r = move_root.move(self.root, new, self.apps)
        self.assertTrue(r['same_drive']); self.assertFalse(os.path.exists(self.root)); self.check_right(new)

    def test_moved_by_hand_then_adopted(self):
        new = os.path.join(self.t, 'By Hand'); os.rename(self.root, new)
        r = move_root.adopt(new, self.apps)
        self.assertEqual(r['from'], self.root); self.check_right(new)
        self.assertEqual(move_root.adopt(new, self.apps), {'from': None, 'changed': []})   # again: nothing to do

    def test_home_spelling(self):
        with open(os.path.join(self.root, 'Shelf', 'games.json'), 'w') as f: json.dump({'games': [{'id': 'alpha', 'exe': move_root.tilde(self.exe)}]}, f)
        new = os.path.join(self.t, 'T'); move_root.move(self.root, new, self.apps)
        with open(os.path.join(new, 'Shelf', 'games.json')) as f:
            self.assertEqual(json.load(f)['games'][0]['exe'], move_root.tilde(os.path.join(new, 'Games', 'Alpha Game', 'Game', 'Alpha')))

    def test_other_drive_copy_checked(self):
        if not os.path.isdir('/dev/shm') or os.stat('/dev/shm').st_dev == os.stat(self.t).st_dev: self.skipTest('no second drive to test with')
        new = tempfile.mkdtemp(prefix='s2r-moveroot-', dir='/dev/shm'); os.rmdir(new)
        try:
            seen = []
            r = move_root.move(self.root, new, self.apps, lambda a, b: seen.append((a, b)))
            self.assertFalse(r['same_drive']); self.assertFalse(os.path.exists(self.root)); self.assertTrue(seen); self.check_right(new)
        finally:
            if os.path.isdir(new): shutil.rmtree(new)

    def test_refusals_change_nothing(self):
        before = move_root.tree(self.root)[0]
        full = os.path.join(self.t, 'full'); os.makedirs(full); open(os.path.join(full, 'x'), 'w').close()
        for dest in (self.root, os.path.join(self.root, 'inside'), full, self.t):
            with self.assertRaises(move_root.Refused): move_root.move(self.root, dest, self.apps)
        with self.assertRaises(move_root.Refused): move_root.plan(os.path.join(self.t, 'apps'), os.path.join(self.t, 'n'))   # not a Game Shelf folder
        self.assertEqual(move_root.tree(self.root)[0], before)

    def test_an_empty_folder_is_a_fine_place(self):
        new = os.path.join(self.t, 'empty'); os.makedirs(new)
        move_root.move(self.root, new, self.apps); self.check_right(new)


class Claimed(unittest.TestCase):
    def test_a_separate_installs_folder_is_nobody_elses(self):
        t = tempfile.mkdtemp(prefix='s2r-claim-')
        try:
            swrpaths.make_root(t); self.assertEqual(swrpaths.root_layout(t), 2)
            open(os.path.join(t, 'System', 'separate'), 'w').close()
            self.assertTrue(swrpaths.claimed(t)); self.assertEqual(swrpaths.root_layout(t), 1)
        finally: shutil.rmtree(t)


class DriveCheck(unittest.TestCase):
    def test_a_drive_without_links_is_refused_before_anything_is_copied(self):
        with tempfile.TemporaryDirectory() as tmp:
            root, apps = os.path.join(tmp, 'Game Shelf'), os.path.join(tmp, 'apps'); make(root, apps)
            self.assertEqual(swrpaths.drive_problem(os.path.join(tmp, 'new', 'place')), '')
            self.assertEqual(os.listdir(tmp).count('new'), 0)   # the probe makes no folder and leaves nothing
            self.assertFalse([n for n in os.listdir(tmp) if n.startswith('.gameshelf-probe')])
            real = os.symlink
            def no_links(a, b, *k, **kw): raise PermissionError(1, 'Operation not permitted')
            os.symlink = no_links
            try:
                self.assertIn("can't hold links", swrpaths.drive_problem(tmp))
                with self.assertRaises(move_root.Refused) as c: move_root.plan(root, os.path.join(tmp, 'elsewhere'))
                self.assertIn("can't hold links", str(c.exception))
            finally: os.symlink = real
            self.assertTrue(os.path.isdir(root)); self.assertFalse(os.path.exists(os.path.join(tmp, 'elsewhere')))


if __name__ == '__main__': unittest.main()
