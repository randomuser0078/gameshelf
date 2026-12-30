"""Cheats: the `tap` patch-site kind, the patch-table limits, the second table, and prelaunch's permanent backup."""
import os, sys, tempfile, unittest

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, HERE); sys.path.insert(0, os.path.join(HERE, 'tools'))
import gamepatch, prelaunch


class Mod:
    name = 'main'; base = 0x8021000; build_id = bytes.fromhex('e0f3ccfa') + bytes(28)
    def in_text(self, off): return off < 0x1000
    def word(self, off): return 0xaa1703e0   # mov x0, x23


class Patch(unittest.TestCase):
    def setUp(self): self.d = tempfile.mkdtemp()

    def table(self, name, text):
        p = os.path.join(self.d, name)
        with open(p, 'w') as f: f.write(text)
        return p

    def test_tap_and_second_table(self):
        a = self.table('a.tsv', 'set s1 NXRT_S1 1\nsite s1 main E0F3 10 aa1703e0 words 914006e0\n')
        b = self.table('b.tsv', 'set cheats NXRT_CHEATS 0\nsite cheats main E0F3 20 aa1703e0 tap cheat\n')
        t = gamepatch.load([a, b, os.path.join(self.d, 'none.tsv')], [Mod()], say=lambda s: None)
        self.assertEqual([s[0] for s in t.sets], ['s1', 'cheats']); self.assertEqual(t.hooks, ['cheat'])
        self.assertEqual(gamepatch.emit_site(t, 0x8021020, 'ORIG;'), '{ ORIG; } if(c->rt->patch_on[1]){ c->rt->patch_hook(c,0,0x8021020ULL); }')
        self.assertTrue(gamepatch.emit_site(t, 0x8021010, 'ORIG;').startswith('if(c->rt->patch_on[0]){'))
        self.assertEqual(len(gamepatch.load(a, [Mod()], say=lambda s: None).sites), 1)   # one path, as before

    def test_limits(self):
        many = self.table('m.tsv', ''.join('set s%d E%d 0\nsite s%d main E0F3 %x aa1703e0 words 914006e0\n' % (i, i, i, i * 4) for i in range(65)))
        with self.assertRaises(gamepatch.PatchError): gamepatch.load(many, [Mod()], say=lambda s: None)
        hooks = self.table('h.tsv', 'set s E 0\n' + ''.join('site s main E0F3 %x aa1703e0 tap h%d\n' % (i * 4, i) for i in range(65)))
        with self.assertRaises(gamepatch.PatchError): gamepatch.load(hooks, [Mod()], say=lambda s: None)


class Backup(unittest.TestCase):
    def game(self, ini):
        d = tempfile.mkdtemp(); exe = os.path.join(d, 'Game1')
        open(exe, 'w').close()
        with open(exe + '.ini', 'w') as f: f.write(ini)
        os.makedirs(os.path.join(exe + '_data', 'save', 'user'))
        with open(os.path.join(exe + '_data', 'save', 'user', 'main'), 'w') as f: f.write('save-1')
        return exe

    def test_off_does_nothing(self):
        exe = self.game('docked=1\ncheats=0\n')
        self.assertIsNone(prelaunch.cheats_prepare(exe))
        self.assertFalse(os.path.isdir(os.path.join(exe + '_data', 'save-snapshots')))

    def test_backup_once_and_restore(self):
        exe = self.game('docked=1\ncheats=1\n')
        self.assertIn('before-cheats-', prelaunch.cheats_prepare(exe))
        snaps = os.path.join(exe + '_data', 'save-snapshots')
        kept = [n for n in os.listdir(snaps) if n.startswith('before-cheats-')]
        self.assertEqual(len(kept), 1)
        self.assertIsNone(prelaunch.cheats_prepare(exe))                       # the save did not change: nothing to do
        open(os.path.join(exe + '_data', 'cheats-used'), 'w').close()          # the runtime's mark: a cheat was used
        with open(os.path.join(exe + '_data', 'save', 'user', 'main'), 'w') as f: f.write('save-with-cheats')
        self.assertIsNone(prelaunch.cheats_prepare(exe))                       # frozen from the first use on
        for _ in range(12): prelaunch.snapshot_saves(exe)                      # pruning never takes it
        self.assertEqual([n for n in os.listdir(snaps) if n.startswith('before-cheats-')], kept)
        listed = prelaunch.list_saves(exe)                                     # listed first, with its label
        self.assertEqual(listed[0]['name'], kept[0]); self.assertEqual(listed[0]['label'], 'No-cheats snapshot')
        self.assertFalse(any(s.get('label') for s in listed[1:]))
        prelaunch.restore(exe, kept[0])
        with open(os.path.join(exe + '_data', 'save', 'user', 'main')) as f: self.assertEqual(f.read(), 'save-1')
        self.assertTrue(os.path.isdir(os.path.join(snaps, kept[0])))            # still there after a restore

    def test_snapshot_follows_the_save_until_a_cheat_is_used(self):
        exe = self.game('docked=1\ncheats=1\n')
        prelaunch.cheats_prepare(exe)
        snaps = os.path.join(exe + '_data', 'save-snapshots')
        with open(os.path.join(exe + '_data', 'save', 'user', 'main'), 'w') as f: f.write('save-2-still-no-cheats')
        self.assertIn('before-cheats-', prelaunch.cheats_prepare(exe))         # no cheat used yet: taken again
        kept = [n for n in os.listdir(snaps) if n.startswith('before-cheats-')]
        self.assertEqual(len(kept), 1)                                         # the older copy is gone, one snapshot
        with open(os.path.join(snaps, kept[0], 'user', 'main')) as f: self.assertEqual(f.read(), 'save-2-still-no-cheats')


if __name__ == '__main__':
    unittest.main()


class LaunchUnlock(unittest.TestCase):
    """Mario Kart World: the save edit made at a start (tools/cheats_launch.py), on a made-up save of the real layout"""
    TABLE = ('col driver id 000000a1 UIntArray 4\ncol driver open 000000a2 IntArray 4\ncol driver flag 000000a3 BoolArray 4\n'
             'col vehicle id 000000b1 UIntArray 3\ncol vehicle open 000000b2 IntArray 3\ncol vehicle flag 000000b3 BoolArray 3\n'
             'col base id 000000c1 UIntArray 3\ncol base state 000000c2 IntArray 3\n'
             'driver 00000011 D_A 00000091 B_A\ndriver 00000012 D_B 00000092 B_B\nvehicle 00000021 V_A\nvehicle 00000022 V_B\n')

    def save(self):
        import struct
        arrays = [(0xa1, [0x11, 0, 0, 0], 'I'), (0xa2, [3, 0, 0, 0], 'i'), (0xa3, None, 4), (0xb1, [0, 0, 0], 'I'), (0xb2, [0, 0, 0], 'i'), (0xb3, None, 3),
                  (0xc1, [0x91, 0, 0], 'I'), (0xc2, [2, 0, 0], 'i')]
        data_at = 0x28 + 8 * len(arrays); body = b''; pairs = b''
        for h, vals, f in arrays:
            pairs += struct.pack('<II', h, data_at + len(body))
            body += struct.pack('<I', f) + b'\0' if vals is None else struct.pack('<I%d%s' % (len(vals), f), len(vals), *vals)
        return struct.pack('<III', 0x01020304, 1, data_at) + bytes(0x28 - 12) + pairs + body

    def test_rows(self):
        import struct, cheats_launch as C
        old = self.save(); new, added = C.mkw_unlock_bytes(old, self.TABLE)
        self.assertEqual(added, 4)      # driver B, base B, both vehicles; driver A and base A exist and stay
        self.assertEqual(len(new), len(old))
        at = C._columns(bytearray(new), {0xa1, 0xa2, 0xa3, 0xb1, 0xb2, 0xc1, 0xc2})
        self.assertEqual(struct.unpack_from('<4I', new, at[0xa1] + 4), (0x11, 0x12, 0, 0))
        self.assertEqual(struct.unpack_from('<4i', new, at[0xa2] + 4), (3, 1, 0, 0))      # the existing row keeps its 3
        self.assertEqual(new[at[0xa3] + 4], 0b10)
        self.assertEqual(struct.unpack_from('<3I', new, at[0xb1] + 4), (0x21, 0x22, 0)); self.assertEqual(struct.unpack_from('<3i', new, at[0xb2] + 4), (1, 1, 0))
        self.assertEqual(struct.unpack_from('<3I', new, at[0xc1] + 4), (0x91, 0x92, 0)); self.assertEqual(struct.unpack_from('<3i', new, at[0xc2] + 4), (2, 3, 0))
        self.assertEqual(C.mkw_unlock_bytes(new, self.TABLE), (new, 0))
        with self.assertRaises(C.Refuse): C.mkw_unlock_bytes(b'\0' * 64, self.TABLE)
        with self.assertRaises(C.Refuse): C.mkw_unlock_bytes(old, self.TABLE.replace('UIntArray 4', 'UIntArray 5'))

    def test_file(self):
        import cheats_launch as C
        d = tempfile.mkdtemp(); play = os.path.join(d, 'save', 'user', 'Play'); os.makedirs(play); data = os.path.join(d, 'data'); os.makedirs(data)
        tab = os.path.join(d, 'unlock.tsv'); open(tab, 'w').write(self.TABLE)
        acc = os.path.join(play, 'account.sav'); old = self.save(); open(acc, 'wb').write(old)
        said = C.mkw_unlock(os.path.join(d, 'save'), data, tab)
        self.assertIn('4 characters / vehicles unlocked', said)
        keep = os.listdir(os.path.join(data, 'cheats-launch-backup')); self.assertEqual(len(keep), 1)
        self.assertEqual(open(os.path.join(data, 'cheats-launch-backup', keep[0]), 'rb').read(), old)
        self.assertEqual(os.listdir(play), ['account.sav'])
        self.assertIsNone(C.mkw_unlock(os.path.join(d, 'save'), data, tab))      # nothing new: no write, no second backup
        self.assertEqual(len(os.listdir(os.path.join(data, 'cheats-launch-backup'))), 1)
        open(acc, 'wb').write(b'junk')
        self.assertIn('NOT unlocked', C.mkw_unlock(os.path.join(d, 'save'), data, tab)); self.assertEqual(open(acc, 'rb').read(), b'junk')

