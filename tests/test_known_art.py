#!/usr/bin/env python3
"""tools/addgame.py known-art (d2 2026-12-11): info.json from the first folder that has one, each picture from the first folder that has
it, so a package with no pictures does not hide a repository copy's: python3 tests/test_known_art.py"""
import json, os, shutil, sys, tempfile, unittest
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'tools'))
import addgame

TID = '0400486024DEC000'


class KnownArt(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix='s2r-knownart-test-'); self.addCleanup(shutil.rmtree, self.tmp)
        self.saved = addgame.KNOWN_ART; self.addCleanup(setattr, addgame, 'KNOWN_ART', self.saved)
        self.pkg, self.repo, self.art = (os.path.join(self.tmp, n) for n in ('pkg', 'repo', 'art'))
        for d in (os.path.join(self.pkg, TID), os.path.join(self.repo, TID), self.art): os.makedirs(d)
        self.write(self.pkg, 'info.json', json.dumps({'spineTop': 'FROM PACKAGE', 'description': 'package words', 'title': 'ignored'}))
        self.write(self.repo, 'info.json', json.dumps({'spineTop': 'FROM REPO'}))
        self.write(self.repo, 'cover.jpg', 'C'); self.write(self.repo, 'shot.jpg', 'S')

    def write(self, root, name, data):
        with open(os.path.join(root, TID, name), 'w') as f: f.write(data)

    def test_package_info_with_the_repository_pictures(self):
        addgame.KNOWN_ART = [self.pkg, self.repo]
        e = {'title': 'Mine', 'description': 'Added with Add Game on December 11, 2026.'}
        self.assertTrue(addgame.apply_known_art(e, TID, 'oca', self.art, 'OCARINA'))
        self.assertEqual((e['spineTop'], e['description'], e['title']), ('FROM PACKAGE', 'package words', 'Mine'))
        self.assertEqual((e['cover'], e['screenshot']), ('art/oca-cover.jpg', 'art/oca-shot.jpg'))
        self.assertEqual(open(os.path.join(self.art, 'oca-cover.jpg')).read(), 'C')

    def test_a_package_alone_gives_no_pictures(self):
        addgame.KNOWN_ART = [self.pkg]
        e = {}
        self.assertTrue(addgame.apply_known_art(e, TID, 'oca', self.art, 'OCARINA'))
        self.assertNotIn('cover', e); self.assertEqual(os.listdir(self.art), [])

    def test_the_persons_own_picture_stays(self):
        addgame.KNOWN_ART = [self.pkg, self.repo]
        e = {'cover': 'art/mine.jpg'}
        addgame.apply_known_art(e, TID, 'oca', self.art, 'OCARINA')
        self.assertEqual(e['cover'], 'art/mine.jpg'); self.assertEqual(e['screenshot'], 'art/oca-shot.jpg')

    def test_unknown_game(self):
        addgame.KNOWN_ART = [self.pkg, self.repo]
        self.assertFalse(addgame.apply_known_art({}, '0400000000000000', 'x', self.art, 'X'))


if __name__ == '__main__':
    unittest.main()
