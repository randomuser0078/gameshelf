"""addgame.shelf (2026-12-02): putting a game on Game Shelf's list on a new PC. python3 -m unittest tests/test_addgame_shelf.py"""
import json, os, shutil, sys, tempfile, unittest
from types import SimpleNamespace

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(REPO, 'tools'))
import addgame


class Shelf(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix='s2r-shelf-test-')
        self.saved = addgame.SHELF, addgame.apply_known_art
        # since b45 the list's backup goes to swrpaths.BACKUPS: without this the test replaced the real shelf's games.json.bak
        self.saved_backups = addgame.swrpaths.BACKUPS; addgame.swrpaths.BACKUPS = os.path.join(self.tmp, 'gameshelf')
        addgame.SHELF = os.path.join(self.tmp, 'gameshelf', 'games.json')
        os.makedirs(os.path.dirname(addgame.SHELF))
        addgame.apply_known_art = lambda *a, **k: False   # no pictures: this is about the list
        self.info = {'exeName': 'Alpha', 'titleId': '0400000000000000', 'name': 'Alpha Game', 'exe': os.path.join(self.tmp, 'Alpha')}
        self.a = SimpleNamespace(cover=None)

    def tearDown(self):
        addgame.SHELF, addgame.apply_known_art = self.saved
        addgame.swrpaths.BACKUPS = self.saved_backups
        shutil.rmtree(self.tmp)

    def add(self):
        addgame.shelf(self.info, self.a, None, None)
        with open(addgame.SHELF) as f: return json.load(f)

    def test_no_list_yet(self):
        root = self.add()
        self.assertEqual([g['id'] for g in root['games']], ['alpha'])
        self.assertNotIn('runGame', root)   # Game Shelf's default: the repository's run-game (a wrapper path broke new PCs)

    def test_list_without_games_made_by_options(self):
        with open(addgame.SHELF, 'w') as f: json.dump({'gpu': 'amd'}, f)
        root = self.add()
        self.assertEqual(root['gpu'], 'amd')
        self.assertEqual(len(root['games']), 1)

    def test_same_game_again_replaces_it(self):
        self.add(); root = self.add()
        self.assertEqual(len(root['games']), 1)

    def test_broken_list_is_left_alone(self):
        with open(addgame.SHELF, 'w') as f: f.write('{ not json')
        with self.assertRaises(addgame.Failed): self.add()
        with open(addgame.SHELF) as f: self.assertEqual(f.read(), '{ not json')


if __name__ == '__main__':
    unittest.main()
