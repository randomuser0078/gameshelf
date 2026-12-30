#!/usr/bin/env python3
"""cheat_lab: find a game value's address from outside a hidden test run (never used on a game started by Game Shelf).

A script imports this, starts a game with runtime_check's run_game (hidden, a check folder, a copy of the save) and then:

    lab = cheat_lab.Lab('Ocarina', log)       # the running check-folder game, by its process name, and its log
    s = lab.search('i32', 7)                  # every place that holds 7 now
    ... the game plays on (a replay), the value becomes 12 ...
    s = lab.narrow(s, 'eq', 12)               # of those, the ones that hold 12 now
    s = lab.narrow(s, 'same')  /  'changed' / 'up' / 'down'   (against the value at the step before)
    lab.read(addr, 'i32')

Addresses here are GUEST addresses, the ones the runtime's `peek`, `poke` and cheats.tsv use. The game's memory starts at a base
inside the process (its log says "memory: base + offset, the game's memory at 0x..."; identity mapped = base 0): Lab reads the
base from the log. Only readable + writable memory of the game is searched (heaps, data, stacks), not the graphics driver's maps.
The game must be a descendant of this process (kernel.yama.ptrace_scope=1 allows exactly that)."""
import os, subprocess
import numpy as np

TYPES = {'u8': np.uint8, 'u16': np.uint16, 'i32': np.int32, 'u32': np.uint32, 'f32': np.float32, 'u64': np.uint64}
CHUNK = 64 << 20
GUEST_LO, GUEST_HI = 0x1000000, 1 << 39      # the game's address space (guest addresses)


class Search:
    """addresses (sorted uint64) and the value each held when last looked at"""
    def __init__(self, kind, addrs, vals): self.kind, self.addrs, self.vals = kind, addrs, vals
    def __len__(self): return len(self.addrs)
    def __repr__(self): return '<%d places, %s%s>' % (len(self), self.kind, ': ' + ', '.join('%#x=%s' % (a, v) for a, v in zip(self.addrs[:8], self.vals[:8])) if len(self) <= 8 else '')


class Lab:
    def __init__(self, name, log):
        self.base = None
        with open(log, encoding='utf-8', errors='replace') as f:
            for line in f:
                if 'memory: base + offset' in line: self.base = int(line.rsplit(' at ', 1)[1], 16); break
                if 'memory: identity mapped' in line: self.base = 0; break
        if self.base is None: raise RuntimeError('%s does not say where the game\'s memory is' % log)
        pids = subprocess.run(['pgrep', '-x', name[:15]], capture_output=True, text=True).stdout.split()
        if len(pids) != 1: raise RuntimeError('%d processes named %s' % (len(pids), name))
        self.pid = int(pids[0]); self.mem = open('/proc/%d/mem' % self.pid, 'rb', buffering=0)

    def close(self): self.mem.close()

    def regions(self, max_size=4 << 30):
        out = []
        with open('/proc/%d/maps' % self.pid) as f:
            for line in f:
                p = line.split()
                lo, hi = (int(x, 16) for x in p[0].split('-'))
                path = p[5] if len(p) > 5 else ''
                lo -= self.base; hi -= self.base
                if p[1][:2] != 'rw' or lo < GUEST_LO or hi > GUEST_HI or hi - lo > max_size: continue
                if path.startswith('/dev/nvidia') or path.startswith('/dev/dri') or path.startswith('[v'): continue
                out.append((lo, hi))
        return out

    def _read(self, lo, n):
        try: return os.pread(self.mem.fileno(), n, self.base + lo)
        except OSError: return b''

    def read(self, addr, kind='i32', count=1):
        dt = np.dtype(TYPES[kind]); b = self._read(addr, dt.itemsize * count)
        if len(b) != dt.itemsize * count: return None
        v = np.frombuffer(b, dt)
        return v[0].item() if count == 1 else v.copy()

    def search(self, kind, value, align=None):
        """every aligned place holding the value now"""
        dt = np.dtype(TYPES[kind]); step = align or dt.itemsize
        if step % dt.itemsize: raise ValueError('align must be a multiple of the type size')
        addrs = []
        for lo, hi in self.regions():
            at = lo
            while at < hi:
                n = min(CHUNK, hi - at); b = self._read(at, n)
                if len(b) >= dt.itemsize:
                    a = np.frombuffer(b[:len(b) // dt.itemsize * dt.itemsize], dt)
                    idx = np.nonzero(a == dt.type(value))[0]
                    if len(idx): addrs.append(at + idx.astype(np.uint64) * dt.itemsize)
                at += n
        addrs = np.concatenate(addrs) if addrs else np.zeros(0, np.uint64)
        if step != dt.itemsize: addrs = addrs[addrs % step == 0]
        return Search(kind, addrs, np.full(len(addrs), value, dt))

    def find_bytes(self, pattern, limit=64):
        """guest addresses where these bytes are now (any alignment), at most `limit`"""
        out = []; keep = len(pattern) - 1
        for lo, hi in self.regions():
            at = lo; tail = b''
            while at < hi and len(out) < limit:
                n = min(CHUNK, hi - at); b = self._read(at, n)
                if not b: break
                buf = tail + b; start = at - len(tail); i = buf.find(pattern)
                while i >= 0 and len(out) < limit:
                    out.append(start + i); i = buf.find(pattern, i + 1)
                tail = buf[-keep:] if keep else b''; at += len(b)
                if len(b) < n: break
        return out

    def read_bytes(self, addr, n): return self._read(addr, n)

    def dump(self, path):
        """the game's readable + writable memory as it is now, into <path>.mem + <path>.json, for Snapshot (searches without the game)"""
        import json
        index = []; pos = 0
        with open(path + '.mem', 'wb') as out:
            for lo, hi in self.regions():
                at = lo
                while at < hi:
                    n = min(CHUNK, hi - at); b = self._read(at, n)
                    if b:
                        out.write(b)
                        if index and index[-1][0] + index[-1][1] == at and index[-1][2] + index[-1][1] == pos: index[-1][1] += len(b)
                        else: index.append([at, len(b), pos])
                        pos += len(b)
                    at += n
        with open(path + '.json', 'w') as f: json.dump({'pid': self.pid, 'regions': index}, f)
        return pos

    def now(self, s):
        """the values at a search's places now (a place that can no longer be read: dropped by narrow)"""
        dt = np.dtype(TYPES[s.kind]); vals = np.zeros(len(s), dt); ok = np.zeros(len(s), bool)
        i = 0
        while i < len(s):   # one read per page run
            page = int(s.addrs[i]) & ~0xFFFF; j = i
            while j < len(s) and int(s.addrs[j]) < page + 0x10000: j += 1
            b = self._read(page, 0x10000 + dt.itemsize)
            for k in range(i, j):
                o = int(s.addrs[k]) - page
                if o + dt.itemsize <= len(b): vals[k] = np.frombuffer(b, dt, 1, o)[0]; ok[k] = True
            i = j
        return vals, ok

    def narrow(self, s, how, value=None):
        vals, ok = self.now(s)
        if how == 'eq': keep = vals == np.dtype(TYPES[s.kind]).type(value)
        elif how == 'same': keep = vals == s.vals
        elif how == 'changed': keep = vals != s.vals
        elif how == 'up': keep = vals > s.vals
        elif how == 'down': keep = vals < s.vals
        else: raise ValueError(how)
        keep &= ok
        return Search(s.kind, s.addrs[keep], vals[keep])


class Snapshot(Lab):
    """a Lab.dump() read back: the same searches, on the file"""
    def __init__(self, path):
        import json, bisect
        with open(path + '.json') as f: self.index = json.load(f)['regions']
        self.f = open(path + '.mem', 'rb'); self.base = 0; self.starts = [r[0] for r in self.index]; self._bisect = bisect.bisect_right

    def close(self): self.f.close()
    def regions(self, max_size=None): return [(lo, lo + n) for lo, n, _ in self.index]

    def _read(self, lo, n):
        i = self._bisect(self.starts, lo) - 1
        if i < 0: return b''
        s, size, pos = self.index[i]
        if lo >= s + size: return b''
        n = min(n, s + size - lo)
        return os.pread(self.f.fileno(), n, pos + lo - s)
