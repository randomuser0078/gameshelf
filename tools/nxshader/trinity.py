"""trinity: Game Freak's Trinity file packs (Pokemon Legends Z-A: arc/data.trpfs, 4.4 GB), read in place for the shader prebuild.

data.trpfs: 'ONEPACK\\0', a u64 offset of its pack table (a FlatBuffer at the end: pack name hashes [u64], pack offsets [u64]); each
pack (a 'trpak') is a FlatBuffer table { file hashes [u64], files [entry] }, entry = { u32, s8 compression, u8 level, u64 size,
[u8] data }: compression -1 = stored, 3 = Oodle. File names are only hashes; nxs_prebuild finds shaders by content, so none
are needed. Layout read from the game's own files (2026-12-01).

Oodle is decoded by oozd (tools/oodle/oozd.cpp, with ooz: third_party/ooz, GPL-3.0-or-later), built from this repository's
copy the first time it is needed into bin/oozd; it runs as a separate process, so a block it cannot decode ends that process,
not the prebuild (the pack is reported and the scan goes on)."""
import os, shutil, struct, subprocess, sys, threading

MAGIC = b'ONEPACK\0'
STORED, OODLE = -1, 3
ENGINE = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
OOZ_DIR = os.path.join(ENGINE, 'third_party', 'ooz')
OOZD_SRC = os.path.join(ENGINE, 'tools', 'oodle', 'oozd.cpp')
OOZD = os.path.join(ENGINE, 'bin', 'oozd' + ('.exe' if os.name == 'nt' else ''))
MAX_ENTRY = 1 << 30


class Error(Exception):
    """a pack or entry this reader cannot follow"""


# ---------- FlatBuffers, the little this format needs, bounds-checked ----------
def _u32(b, p):
    if p < 0 or p + 4 > len(b): raise Error('offset %#x outside the %d-byte table' % (p, len(b)))
    return struct.unpack_from('<I', b, p)[0]


def _fields(b, pos):
    """absolute positions of a table's fields (None = absent)"""
    vt = pos - struct.unpack_from('<i', b, pos)[0] if 0 <= pos <= len(b) - 4 else -1
    if vt < 0 or vt + 4 > len(b): raise Error('bad table at %#x' % pos)
    vsize = struct.unpack_from('<H', b, vt)[0]
    if vsize < 4 or vt + vsize > len(b): raise Error('bad vtable at %#x' % vt)
    out = []
    for i in range((vsize - 4) // 2):
        o = struct.unpack_from('<H', b, vt + 4 + 2 * i)[0]
        out.append(pos + o if o else None)
    return out


def _vector(b, field, width):
    """(start, count) of the vector a field points at"""
    v = field + _u32(b, field); n = _u32(b, v)
    if v + 4 + n * width > len(b): raise Error('vector at %#x runs past the end' % v)
    return v + 4, n


# ---------- the archive ----------
def is_trpfs(f):
    f.seek(0); return f.read(8) == MAGIC


def pack_ranges(f, size):
    """[(start, end)] of every pack in a data.trpfs (f: seekable, size: the file's length)"""
    f.seek(0); head = f.read(16)
    if head[:8] != MAGIC: raise Error('not a Trinity pack file')
    table = struct.unpack_from('<Q', head, 8)[0]
    if not 16 <= table < size: raise Error('pack table offset %#x outside the file' % table)
    f.seek(table); tb = f.read(size - table)
    fl = _fields(tb, _u32(tb, 0))
    if len(fl) < 2 or fl[1] is None: raise Error('pack table without offsets')
    start, n = _vector(tb, fl[1], 8)
    offs = list(struct.unpack_from('<%dQ' % n, tb, start))
    if offs != sorted(offs) or (offs and (offs[0] < 16 or offs[-1] >= table)): raise Error('pack offsets out of order or outside the file')
    return list(zip(offs, offs[1:] + [table]))


def jobs(rel, ranges, part=64 << 20):
    """packs in runs of about part bytes → [('trpfs', rel, ((start, end), ...))]"""
    out, cur, size = [], [], 0
    for r in ranges:
        cur.append(r); size += r[1] - r[0]
        if size >= part: out.append(('trpfs', rel, tuple(cur))); cur, size = [], 0
    if cur: out.append(('trpfs', rel, tuple(cur)))
    return out


def entries(pack):
    """→ [(compression, unpacked size, data)] of one pack's bytes"""
    fl = _fields(pack, _u32(pack, 0))
    if len(fl) < 2 or fl[1] is None: return []
    start, n = _vector(pack, fl[1], 4)
    out = []
    for i in range(n):
        e = start + 4 * i; e += _u32(pack, e)
        ef = _fields(pack, e) + [None] * 5
        kind = struct.unpack_from('<b', pack, ef[1])[0] if ef[1] is not None else STORED
        size = struct.unpack_from('<Q', pack, ef[3])[0] if ef[3] is not None else 0
        if ef[4] is None: continue
        d0, dn = _vector(pack, ef[4], 1)
        out.append((kind, size, pack[d0:d0 + dn]))
    return out


# ---------- Oodle, through oozd ----------
_build_lock = threading.Lock()


def build_oozd():
    """bin/oozd, built from the repository's sources when missing or older than them → its path; Error naming what is missing"""
    srcs = [OOZD_SRC] + [os.path.join(OOZ_DIR, n) for n in ('kraken.cpp', 'lzna.cpp', 'bitknit.cpp', 'stdafx.h')]
    missing = [s for s in srcs if not os.path.isfile(s)]
    if missing: raise Error('the Oodle decoder sources are missing (%s)' % ', '.join(os.path.relpath(m, ENGINE) for m in missing))
    with _build_lock:
        newest = max(os.path.getmtime(s) for s in srcs)
        if os.path.isfile(OOZD) and os.path.getmtime(OOZD) >= newest: return OOZD
        cxx = os.environ.get('CXX') or shutil.which('g++') or shutil.which('c++') or shutil.which('clang++')
        if not cxx: raise Error('no C++ compiler (g++) to build the Oodle decoder')
        os.makedirs(os.path.dirname(OOZD), exist_ok=True)
        tmp = '%s.build-%d' % (OOZD, os.getpid())
        r = subprocess.run([cxx, '-O2', '-std=c++14', '-DOOZ_NO_CLI', '-fno-strict-aliasing', '-w', '-ffile-prefix-map=%s=.' % ENGINE, '-I', OOZ_DIR, '-o', tmp, OOZD_SRC] +
                           [os.path.join(OOZ_DIR, n) for n in ('kraken.cpp', 'lzna.cpp', 'bitknit.cpp')], capture_output=True, text=True)
        if r.returncode != 0:
            try: os.remove(tmp)
            except OSError: pass
            raise Error('the Oodle decoder did not build: %s' % (r.stderr.strip().splitlines() or ['?'])[-1][:200])
        os.replace(tmp, OOZD)
    return OOZD


class Oodle:
    """one oozd process; decode() restarts it after a block that ended it"""
    def __init__(self, exe): self.exe, self.p = exe, None

    def _start(self):
        self.p = subprocess.Popen([self.exe], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)

    def decode(self, data, size):
        if not 0 < size <= MAX_ENTRY or not 0 < len(data) <= MAX_ENTRY: raise Error('Oodle entry of %d -> %d bytes refused' % (len(data), size))
        if self.p is None or self.p.poll() is not None: self._start()
        try:
            self.p.stdin.write(struct.pack('<QQ', len(data), size)); self.p.stdin.write(data); self.p.stdin.flush()
            head = self.p.stdout.read(8)
            if len(head) != 8: raise OSError('the decoder stopped')
            r = struct.unpack('<q', head)[0]
            if r != size: raise Error('Oodle data did not decode (%d of %d bytes)' % (r, size))
            out = self.p.stdout.read(size)
            if len(out) != size: raise OSError('the decoder stopped mid-answer')
            return out
        except (OSError, ValueError) as e:
            self.close(); raise Error('Oodle decoder: %s' % e)

    def close(self):
        if self.p is not None:
            try: self.p.stdin.close()
            except OSError: pass
            try: self.p.wait(5)
            except subprocess.TimeoutExpired: self.p.kill(); self.p.wait()
            self.p = None
