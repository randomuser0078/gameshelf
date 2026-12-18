#!/usr/bin/env python3
"""content_guard.py: keep game data, keys and generated game code out of commits and releases (checklist d7, 2026-12-09).

    python3 tools/content_guard.py --staged          what `git commit` is about to record (the pre-commit hook runs this)
    python3 tools/content_guard.py --tree [REV]      every file of a commit (default HEAD), as `git archive` would export it
    python3 tools/content_guard.py PATH...           files or folders on disk

Exit 0 = clean, 1 = something that must never be committed or shipped (each finding printed with the reason).
Install the hook once per clone: git config core.hooksPath tools/hooks (the same file is in the recompiler and Game Shelf; keep them equal).

What it refuses:
  names    console keys (prod.keys, title.keys ...), game packages and executables (.nsp .xci .nca .nsz .xcz .nup .nro .nso .npdm
           .nacp), ExeFS files (main, rtld, sdk, subsdk0-9 by themselves), game folders (romfs/, exefs/), shader and pipeline
           caches, a game's build output (<Name>_code.so, <Name>_nvn/, <Name>_data/, <Name>_build/), saves (*.sav)
  content  the file formats game data comes in (by their first bytes: PFS0/HFS0 packages, NSO0/NRO0 executables, SARC, Yaz0,
           BNTX textures, BFRES models, BARS/BWAV/BFSAR sound, BYML), console key lines (header_key = <hex> ...), and C code
           the recompiler generated from a game (#include "cpu.h" then F_<address>(CPU* RESTRICT c, u64 e) functions)
A file the project itself needs that looks like one of these goes in ALLOW below, with the reason.
"""
import os, re, subprocess, sys, tarfile, io

NAME_RULES = [
    (re.compile(r'(^|/)(prod|title|dev)\.keys(\.txt)?$', re.I), 'console keys'),
    (re.compile(r'\.(nsp|xci|nca|nsz|xcz|ncz|nup|nro|nso|npdm|nacp|kip)$', re.I), 'a game package or console executable'),
    (re.compile(r'(^|/)(main|rtld|sdk|subsdk[0-9])$'), 'an ExeFS file (game code)'),
    (re.compile(r'(^|/)(romfs|exefs)(/|$)', re.I), 'a game\'s romfs/exefs folder'),
    (re.compile(r'(^|/)[^/]*(shader|vk|pipeline|astc)_?cache(/|$)', re.I), 'a shader, pipeline or texture cache'),
    (re.compile(r'(^|/)[A-Z][A-Za-z0-9]*_(code\.so|nvn|data|build)(/|$)'), 'a game\'s build output'),   # games are named in CamelCase
    (re.compile(r'\.sav$', re.I), 'a game save'),
    # the extensions romfs files carry (counted in Ocarina's romfs 2026-12-09; most are zstd-compressed .<format>.zs)
    (re.compile(r'\.(zs|szs|pack|sarc|bntx|bfres|bars|bwav|bfsar|bfstm|bfwav|byml|bgyml|bcul|extm|ainb|asb|baev|bfevfl|bkres|bkprb|'
                r'bphsh|bphsc|bphnm|bphcl|bpvsts|hght|mate|flnt|bfsha|bnsh|bflyt|bflan|bflim|msbt|msbp)$', re.I), 'a game data file'),
]
# first bytes of the formats game data comes in (offset, bytes, what)
MAGIC = [(0, b'PFS0', 'a PFS0 package (NSP/ExeFS)'), (0, b'HFS0', 'an HFS0 package (XCI)'), (0, b'NSO0', 'an NSO executable'),
         (0x10, b'NRO0', 'an NRO executable'), (0, b'SARC', 'a SARC archive'), (0, b'Yaz0', 'Yaz0-compressed game data'),
         (0, b'BNTX', 'a BNTX texture'), (0, b'FRES', 'a BFRES model'), (0, b'BARS', 'a BARS sound archive'),
         (0, b'BWAV', 'a BWAV sound'), (0, b'FSAR', 'a BFSAR sound archive'), (0, b'BY\x00\x02', 'BYML game data'),
         (0, b'YB\x02\x00', 'BYML game data'), (0, b'BY\x00\x03', 'BYML game data'), (0, b'YB\x03\x00', 'BYML game data'),
         (0, b'BY\x00\x07', 'BYML game data'), (0, b'YB\x07\x00', 'BYML game data'),
         (0, b'\x28\xb5\x2f\xfd', 'zstd-compressed data (how most romfs files are stored)')]
KEY_LINE = re.compile(rb'^\s*(header_key|key_area_key_(application|ocean|system)_[0-9a-f]{2}|titlekek_[0-9a-f]{2}|master_key_[0-9a-f]{2}|'
                      rb'package[12]_key_[0-9a-f]{2}|bis_key_[0-9a-f]{2}|eticket_rsa_kek|aes_kek_generation_source|'
                      rb'key_area_key_application_source|titlekek_source|header_kek_source|sd_card_kek_source)\s*=\s*[0-9a-f]{32}', re.I | re.M)
TITLE_KEY_LINE = re.compile(rb'^\s*[0-9a-f]{32}\s*=\s*[0-9a-f]{32}\s*$', re.I | re.M)   # title.keys: rights id = title key
GENERATED = re.compile(rb'#include "cpu\.h"\s*\n(?:[^\n]*\n){0,3}?void F_[0-9A-F]+\(CPU\* RESTRICT c, u64 e\);')
# files the project needs that a rule would catch, with why they are fine (path relative to the repo root)
ALLOW = {
}
HEAD_BYTES = 64 << 10   # contents are judged on the first 64 KB


def judge(path, head):
    """[reasons] path (relative, '/'-separated) with its first bytes (None = a folder or not read) must never be committed"""
    if path in ALLOW: return []
    why = [what for rx, what in NAME_RULES if rx.search(path)]
    if head:
        why += [what for off, magic, what in MAGIC if head[off:off + len(magic)] == magic]
        if KEY_LINE.search(head): why.append('console key lines')
        if len(TITLE_KEY_LINE.findall(head)) >= 2: why.append('title key lines')
        if path.endswith(('.c', '.h', '.inc', '.cpp')) and GENERATED.search(head): why.append('C code generated from a game')
    return why


def git(args, cwd):
    return subprocess.run(['git'] + args, cwd=cwd, capture_output=True, check=True).stdout


def staged(repo):
    """(path, first bytes) of every file added, copied, modified or renamed in the index"""
    names = git(['diff', '--cached', '--name-only', '-z', '--diff-filter=ACMR'], repo).split(b'\0')
    for n in filter(None, names):
        p = n.decode('utf-8', 'surrogateescape')
        blob = subprocess.run(['git', 'cat-file', 'blob', ':' + p], cwd=repo, capture_output=True).stdout
        yield p, blob[:HEAD_BYTES]


def tree(repo, rev='HEAD'):
    data = git(['archive', '--format=tar', rev], repo)
    yield from tar_members(io.BytesIO(data))


def tar_members(fileobj):
    with tarfile.open(fileobj=fileobj) as t:
        for m in t:
            if m.isfile():
                yield m.name, t.extractfile(m).read(HEAD_BYTES)
            elif m.isdir():
                yield m.name.rstrip('/'), None


def on_disk(root):
    for top in root:
        if os.path.isfile(top):
            with open(top, 'rb') as f: yield top, f.read(HEAD_BYTES)
            continue
        for base, dirs, names in os.walk(top):
            dirs.sort()
            for d in dirs: yield os.path.relpath(os.path.join(base, d), top).replace(os.sep, '/'), None
            for n in sorted(names):
                p = os.path.join(base, n)
                if os.path.islink(p) or not os.path.isfile(p): continue
                with open(p, 'rb') as f: yield os.path.relpath(p, top).replace(os.sep, '/'), f.read(HEAD_BYTES)


def findings(items):
    return [(p, why) for p, head in items for why in [judge(p, head)] if why]


def main(argv):
    repo = subprocess.run(['git', 'rev-parse', '--show-toplevel'], capture_output=True, text=True).stdout.strip() or os.getcwd()
    if argv[:1] == ['--staged']: found, what = findings(staged(repo)), 'this commit'
    elif argv[:1] == ['--tree']: rev = argv[1] if len(argv) > 1 else 'HEAD'; found, what = findings(tree(repo, rev)), rev
    elif argv and not argv[0].startswith('-'): found, what = findings(on_disk(argv)), ', '.join(argv)
    else: print(__doc__); return 2
    for p, why in found: print('content_guard: %s: %s' % (p, '; '.join(why)))
    if found:
        print('content_guard: %d file(s) in %s must never be committed or shipped (game data, keys or generated game code).' % (len(found), what))
        if argv[:1] == ['--staged']: print('content_guard: unstage them (git restore --staged <file>); a real project file goes in ALLOW in tools/content_guard.py')
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
