#!/usr/bin/env python3
"""tools/storage.py (b18) on made-up game folders: python3 tests/test_storage.py"""
import json, os, shutil, subprocess, sys, tempfile, time, unittest
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'tools'))
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'tools', 'nxshader'))
import storage

KB = 1024


def put(path, size=4 * KB, data=None):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'wb') as f: f.write(data if data is not None else os.urandom(size))   # random: no compression or holes


def shader_cache(exe, published, stale):
    """a cache in nxs_cache's layout: vk/<key>.json names d1/d2, xlate/ and final/ hold those plus `stale` older ones"""
    root = exe + '_nvn/cache'
    put(root + '/LAYOUT', data=b'nxshader-cache 2\n')
    for i, (d1, d2) in enumerate(published):
        put('%s/vk/k%d.spv' % (root, i), 8 * KB); put('%s/vk/k%d.json' % (root, i), data=json.dumps({'cache': {'d1': d1, 'd2': d2}}).encode())
        put('%s/xlate/%s/%s.spv.z' % (root, d1[:2], d1), 8 * KB); put('%s/xlate/%s/%s.res.json' % (root, d1[:2], d1), KB)
        put('%s/final/%s/%s.spv.z' % (root, d2[:2], d2), 8 * KB); put('%s/final/%s/%s.json' % (root, d2[:2], d2), KB)
    for d in stale:
        put('%s/xlate/%s/%s.spv.z' % (root, d[:2], d), 64 * KB); put('%s/final/%s/%s.json' % (root, d[:2], d), KB)


class Base(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix='s2r-storage-test-'); self.addCleanup(shutil.rmtree, self.tmp)

    def game(self, folder, name, **kw):
        exe = os.path.join(self.tmp, folder, name)
        put(exe, 64 * KB); put(exe + '_code.so', 256 * KB); put(exe + '.ini', KB)
        put(exe + '_data/exefs/main', 128 * KB); put(exe + '_data/save/0/file', 32 * KB); put(exe + '_data/save-snapshots/1/file', 32 * KB)
        put(exe + '_nvn/vk/pipelines-10de-2c59.bin', 512 * KB)
        put(exe + '.prev-12345678', 64 * KB); put(exe + '.log', 16 * KB)
        return dict({'id': name.lower(), 'title': name, 'exe': exe}, **kw)


class Parts(Base):
    def test_own_folder(self):
        g = self.game('dkb', 'DKB')
        put(os.path.join(self.tmp, 'dkb', 'captures', 'a.png'), 40 * KB)
        put(os.path.join(self.tmp, 'dkb', 'notes.txt'), 8 * KB)
        put(os.path.join(self.tmp, 'dkb', 'astc_cache', 'pack2.bin'), 300 * KB)
        put(g['exe'] + '_nvn/prepare.json', data=json.dumps({'textures': {'identity': {'pack': os.path.join(self.tmp, 'dkb', 'astc_cache')}}}).encode())
        u = storage.game_use(g, [g])
        p = u['parts']
        self.assertTrue(u['ownFolder'])
        self.assertGreaterEqual(p['game'], (64 + 256 + 1 + 128) * KB); self.assertLess(p['game'], (64 + 256 + 1 + 128 + 40) * KB)
        self.assertGreaterEqual(p['saves'], 64 * KB); self.assertLess(p['saves'], 80 * KB)
        self.assertGreaterEqual(p['graphics'], (512 + 300) * KB)                       # the pack counts, once
        self.assertGreaterEqual(p['older'], 64 * KB); self.assertGreaterEqual(p['logs'], 16 * KB)
        self.assertGreaterEqual(p['pictures'], 40 * KB); self.assertGreaterEqual(p['other'], 8 * KB)
        self.assertEqual(u['total'], sum(p.values()))

    def test_shared_folder_counts_only_the_games_own_files(self):
        a, b = self.game('shared', 'Alpha'), self.game('shared', 'Beta')
        put(os.path.join(self.tmp, 'shared', 'captures', 'x.png'), 400 * KB)
        put(os.path.join(self.tmp, 'shared', 'unrelated.bin'), 400 * KB)
        ua, ub = storage.game_use(a, [a, b]), storage.game_use(b, [a, b])
        for u in (ua, ub):
            self.assertFalse(u['ownFolder']); self.assertEqual(u['parts']['pictures'], 0); self.assertEqual(u['parts']['other'], 0)
        self.assertAlmostEqual(ua['total'], ub['total'], delta=64 * KB)   # Alpha never counts Beta's files

    def test_a_folder_above_another_game_is_not_its_own(self):   # the developer's Ocarina sits above every other game's folder
        top = self.game('', 'Ocarina'); sub = self.game('dkb', 'DKB')
        u = storage.game_use(top, [top, sub])
        self.assertFalse(u['ownFolder'])
        self.assertLess(u['total'], 2 * 1024 * KB)

    def test_name_prefixes_need_a_separator(self):
        self.assertEqual(storage.part_of('MKW', 'MKW'), 'game')
        self.assertIsNone(storage.part_of('MKW2', 'MKW')); self.assertIsNone(storage.part_of('MKWorld_nvn', 'MKW'))
        self.assertEqual(storage.part_of('MKW_code.so.before-steady', 'MKW'), 'older')
        self.assertEqual(storage.part_of('MKW.log.first-run', 'MKW'), 'logs')

    def test_hard_link_counts_once(self):
        g = self.game('a', 'A')
        os.link(g['exe'] + '_code.so', g['exe'] + '_code.so.kept')
        u = storage.game_use(g, [g])
        self.assertLess(u['parts']['older'], 100 * KB)   # the link's blocks are the code's, counted under game already

    def test_missing_folder(self):
        u = storage.game_use({'exe': os.path.join(self.tmp, 'gone', 'X')}, [])
        self.assertEqual(u['total'], 0); self.assertEqual(u['cleanable'], 0)


class Clean(Base):
    PUB = [('aa' + '1' * 62, 'bb' + '2' * 62), ('ac' + '3' * 62, 'bd' + '4' * 62)]
    STALE = ['ee' + '5' * 62, 'ef' + '6' * 62, 'aa' + '7' * 62]

    def cache(self):
        g = self.game('m', 'M'); shader_cache(g['exe'], self.PUB, self.STALE); return g['exe']

    def files(self, exe):
        out = set()
        for r, _, fs in os.walk(exe + '_nvn/cache'):
            out |= {os.path.relpath(os.path.join(r, f), exe + '_nvn/cache') for f in fs}
        return out

    def test_drops_only_what_no_published_shader_names(self):
        exe = self.cache()
        before = self.files(exe)
        self.assertGreaterEqual(storage.cleanable(exe), 3 * 64 * KB)
        dry = storage.clean(exe, dry_run=True)
        self.assertTrue(dry['ok']); self.assertEqual(self.files(exe), before)   # a dry run removes nothing
        r = storage.clean(exe)
        self.assertTrue(r['ok']); self.assertGreaterEqual(r['freed'], 3 * 64 * KB)
        after = self.files(exe)
        gone = before - after
        self.assertTrue(gone and all(any(s in f for s in self.STALE) for f in gone), gone)
        self.assertTrue(all(f in after for f in before if f.startswith('vk/') or f == 'LAYOUT'))
        for d1, d2 in self.PUB:
            self.assertIn('xlate/%s/%s.spv.z' % (d1[:2], d1), after); self.assertIn('final/%s/%s.spv.z' % (d2[:2], d2), after)
        self.assertEqual(storage.cleanable(exe), 0)
        self.assertTrue(os.path.isfile(exe + '_data/save/0/file'))

    def test_no_cache_nothing_to_do(self):
        g = self.game('n', 'N')
        self.assertEqual(storage.clean(g['exe']), {'ok': True, 'freed': 0, 'files': 0, 'note': 'no shader cache'})

    def test_unknown_layout_is_refused(self):
        exe = self.cache()
        put(exe + '_nvn/cache/LAYOUT', data=b'nxshader-cache 9\n')
        r = storage.clean(exe)
        self.assertFalse(r['ok']); self.assertIn('layout', r['error'])
        self.assertTrue(any(s in f for f in self.files(exe) for s in self.STALE))   # nothing removed

    def test_refused_while_in_use(self):
        exe = self.cache()
        before = self.files(exe)
        # a program started as the game (its /proc exe is the game's file)
        shutil.copy('/bin/sleep', exe)
        p = subprocess.Popen([exe, '30']); self.addCleanup(p.kill)
        time.sleep(0.3)
        r = storage.clean(exe)
        self.assertEqual((r['ok'], r.get('error')), (False, 'the game is running'))
        p.kill(); p.wait()
        # a translation of its shaders (its _nvn folder as an argument)
        q = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(30)', 'nxs_live.py', '--cache', exe + '_nvn/cache']); self.addCleanup(q.kill)
        time.sleep(0.3)
        r = storage.clean(exe)
        self.assertEqual((r['ok'], r.get('error')), (False, 'the game\'s shaders are being translated'))
        q.kill(); q.wait()
        self.assertEqual(self.files(exe), before)

    def test_a_log_viewer_is_no_reason(self):
        exe = self.cache()
        p = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(30)', exe + '.log']); self.addCleanup(p.kill)
        time.sleep(0.3)
        self.assertEqual(storage.busy(exe), '')

    def test_its_own_caller_is_no_reason(self):   # Game Shelf or a shell starts it with the game's path in their command line
        exe = self.cache()
        out = subprocess.run(['sh', '-c', '%s %s clean "%s" --dry-run; true' % (sys.executable, storage.__file__, exe)], capture_output=True, text=True)
        self.assertTrue(json.loads(out.stdout)['ok'], out.stdout + out.stderr)


class Cli(Base):
    def test_json(self):
        g = self.game('a', 'A')
        shelf = os.path.join(self.tmp, 'games.json'); put(shelf, data=json.dumps({'games': [g]}).encode())
        out = subprocess.run([sys.executable, storage.__file__, 'json', '--shelf', shelf], capture_output=True, text=True, check=True)
        d = json.loads(out.stdout)
        self.assertEqual(len(d['games']), 1); self.assertEqual(set(d['games'][0]['parts']), set(storage.PARTS))
        self.assertEqual(d['total'], d['games'][0]['total'])


if __name__ == '__main__':
    unittest.main()
