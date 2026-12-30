"""Cheats that are an edit of the save file, made at a game's start by prelaunch.cheats_prepare.

Mario Kart World, "Unlock all characters and vehicles" (research/cheats/mkw/live/results.md, runs r02-r06): the select screens show
whatever has a row with OpenState above 0 in the save's driver / vehicle tables. profiles/0400C3F00006E000/unlock.tsv lists the
columns (game data arrays of account.sav) and the rows. A missing driver row = id + OpenState 1 + flag 1, and its base-character row
(state 3) when missing; a missing vehicle row = id + OpenState 1. A row that exists is NEVER rewritten; nothing new = no write.

account.sav: u32 0x01020304, u32 version, u32 data offset; then (hash u32, word u32) pairs from 0x28 up to the data offset; an
array's word is its file offset: u32 count, then the elements (BoolArray: bits)."""
import os, shutil, struct, datetime

MKW_TID = '0400C3F00006E000'


class Refuse(Exception): pass


def _columns(d, want):
    """-> {array hash: file offset of its count word}"""
    if len(d) < 0x30 or struct.unpack_from('<I', d, 0)[0] != 0x01020304: raise Refuse('not an account.sav')
    data_at = struct.unpack_from('<I', d, 8)[0]
    if not 0x28 < data_at <= len(d): raise Refuse('bad data offset')
    out = {}
    for o in range(0x28, data_at - 7, 8):
        h, w = struct.unpack_from('<II', d, o)
        if h in want:
            if h in out or not data_at <= w <= len(d) - 4: raise Refuse('array %08x twice or outside the file' % h)
            out[h] = w
    return out


class _Table:
    def __init__(self, d, cols, at):
        """cols: {member: (hash, kind, count)}"""
        self.d, self.c = d, {}
        for m, (h, kind, n) in cols.items():
            if h not in at: raise Refuse('array %08x is not in the save' % h)
            if struct.unpack_from('<I', d, at[h])[0] != n: raise Refuse('array %08x has %d rows, not %d' % (h, struct.unpack_from('<I', d, at[h])[0], n))
            if at[h] + 4 + ((n + 7) // 8 if kind == 'BoolArray' else 4 * n) > len(d): raise Refuse('array %08x runs past the file' % h)
            self.c[m] = (at[h] + 4, kind, n)
        self.n = self.c['id'][2]
        self.ids = list(struct.unpack_from('<%dI' % self.n, d, self.c['id'][0]))

    def row_of(self, ident): return self.ids.index(ident) if ident in self.ids else None

    def free_row(self):
        used = [i for i, v in enumerate(self.ids) if v]; r = (max(used) + 1) if used else 0
        if r >= self.n: raise Refuse('a table is full')
        return r

    def put(self, member, row, value):
        at, kind, n = self.c[member]
        if not 0 <= row < n: raise Refuse('row outside its column')
        if kind == 'BoolArray':
            b = self.d[at + (row >> 3)]; self.d[at + (row >> 3)] = (b | 1 << (row & 7)) if value else (b & ~(1 << (row & 7)))
        elif kind == 'IntArray': struct.pack_into('<i', self.d, at + 4 * row, value)
        elif kind == 'UIntArray': struct.pack_into('<I', self.d, at + 4 * row, value)
        else: raise Refuse('column kind ' + kind)
        if member == 'id': self.ids[row] = value


def mkw_unlock_bytes(data, table_text):
    """the save with every missing driver / vehicle row added -> (bytes, how many rows were added); raises Refuse"""
    cols = {}; drivers = []; vehicles = []
    for line in table_text.split('\n'):
        f = line.split('#')[0].split()
        if not f: continue
        if f[0] == 'col' and len(f) == 6: cols.setdefault(f[1], {})[f[2]] = (int(f[3], 16), f[4], int(f[5]))
        elif f[0] == 'driver' and len(f) == 5: drivers.append((int(f[1], 16), int(f[3], 16)))
        elif f[0] == 'vehicle' and len(f) == 3: vehicles.append(int(f[1], 16))
        else: raise Refuse('unlock table line: ' + line[:60])
    for t, need in (('driver', ('id', 'open', 'flag')), ('vehicle', ('id', 'open')), ('base', ('id', 'state'))):
        if any(m not in cols.get(t, {}) for m in need): raise Refuse('the unlock table has no %s columns' % t)
    d = bytearray(data)
    at = _columns(d, {h for t in cols.values() for (h, _, _) in t.values()})
    drv, veh, base = (_Table(d, cols[t], at) for t in ('driver', 'vehicle', 'base'))
    added = 0
    for ident, base_id in drivers:
        if drv.row_of(ident) is None:
            r = drv.free_row(); drv.put('id', r, ident); drv.put('open', r, 1); drv.put('flag', r, 1); added += 1
        if base.row_of(base_id) is None:
            r = base.free_row(); base.put('id', r, base_id); base.put('state', r, 3); added += 1
    for ident in vehicles:
        if veh.row_of(ident) is None:
            r = veh.free_row(); veh.put('id', r, ident); veh.put('open', r, 1); added += 1
    if len(d) != len(data): raise Refuse('the size changed')
    return bytes(d), added


def mkw_unlock(save_dir, data_dir, table_path):
    """prelaunch: the game's own account.sav gets the missing rows. The file from before is kept first (once per changed file) as
    <data>/cheats-launch-backup/account.sav.<time>, compared, and the new file is put in place in one step. -> what was done, or None"""
    path = os.path.join(save_dir, 'user', 'Play', 'account.sav')
    if not os.path.isfile(path) or os.path.islink(path): return None
    try:
        with open(path, 'rb') as f: old = f.read()
        with open(table_path, encoding='utf-8') as f: new, added = mkw_unlock_bytes(old, f.read())
    except (Refuse, OSError, struct.error, ValueError) as e: return 'characters and vehicles NOT unlocked, the save is untouched (%s)' % e
    if not added: return None
    try:
        keep = os.path.join(data_dir, 'cheats-launch-backup'); os.makedirs(keep, exist_ok=True)
        bak = os.path.join(keep, 'account.sav.' + datetime.datetime.now().strftime('%Y%m%d-%H%M%S'))
        if os.path.exists(bak): return 'characters and vehicles NOT unlocked, the save is untouched (backup name taken)'
        shutil.copyfile(path, bak)
        with open(bak, 'rb') as f:
            if f.read() != old: return 'characters and vehicles NOT unlocked, the save is untouched (the backup differs)'
        tmp = path + '.unlock-tmp'
        with open(tmp, 'wb') as f: f.write(new); f.flush(); os.fsync(f.fileno())
        os.replace(tmp, path)
    except OSError as e: return 'characters and vehicles NOT unlocked (%s); the save from before: cheats-launch-backup' % e
    return '%d characters / vehicles unlocked in the save (the file from before: %s)' % (added, os.path.basename(bak))
