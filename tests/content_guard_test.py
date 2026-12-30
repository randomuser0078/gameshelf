#!/usr/bin/env python3
"""tests/content_guard_test.py: what tools/content_guard.py must refuse and must let through (d7). Run: python3 tests/content_guard_test.py"""
import os, sys
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'tools'))
import content_guard as g

FAKE_HEX = b'00112233445566778899aabbccddeeff'   # not a real key
bad, ok = 0, 0


def expect(path, head, refused, note=''):
    global bad, ok
    why = g.judge(path, head)
    if bool(why) != refused:
        bad += 1; print('FAIL %s %s: %s' % (path, note, why or 'let through'))
    else:
        ok += 1


# names
for p in ['prod.keys', 'keys/title.keys', 'x/dev.keys', 'Game.nsp', 'a/b.XCI', 'c.nca', 'update.nup', 'd/e.nso', 'f.nro', 'main.npdm',
          'exefs/main', 'dump/main', 'rtld', 'subsdk3', 'game/romfs/Pack/a.pack', 'romfs', 'vk_cache/x.bin', 'shader_cache',
          'nvn/pipelinecache/1', 'Ocarina_code.so', 'Ocarina_nvn/cache/a.spv', 'Ocarina_data/save/user/x.sav', 'MKW_build/code_000.o',
          'slot_05/progress.sav']:
    expect(p, b'', True)
for p in ['runtime/main.c', 'tools/main.py', 'README.md', 'runtime/svc_hid.c', 'tests/bind_edit_test.c', 'docs/romfs.md', 'domain',
          'tools/sdk_names.txt', 'python/lib/python3.14/pydoc_data/topics.py', 'lib/test_data/x', 'my_build/x', 'runtime/rtld.c', 'tools/nxshader/cache.py', 'src/main.cpp', 'tools/test_data.py', 'mainline/x']:
    expect(p, b'int x;\n', False)
# contents (as a file the project could have, e.g. a test fixture with a harmless name)
for magic, off in [(b'PFS0', 0), (b'HFS0', 0), (b'NSO0', 0), (b'NRO0', 0x10), (b'SARC', 0), (b'Yaz0', 0), (b'BNTX', 0), (b'FRES', 0),
                   (b'BARS', 0), (b'BWAV', 0), (b'FSAR', 0), (b'BY\x00\x07', 0), (b'YB\x03\x00', 0)]:
    expect('tests/fixture.bin', b'\0' * off + magic + b'\0' * 64, True, repr(magic))
expect('tests/fixture.bin', b'PFS', False, 'short')
expect('tests/fixture.bin', b'xxPFS0', False, 'not at the start')
expect('notes.txt', b'some text\nheader_key = ' + FAKE_HEX * 2 + b'\n', True, 'header_key')
expect('notes.txt', b'master_key_0a = ' + FAKE_HEX + b'\n', True, 'master_key')
expect('keys.txt', b'0100000000000000000000000000000a = ' + FAKE_HEX + b'\n0100000000000000000000000000000b = ' + FAKE_HEX + b'\n', True, 'title keys')
expect('sums.txt', b'5fb0ad8fb10728de5e0edc7d70b81626 = ' + FAKE_HEX + b'\n', False, 'one hex=hex line')
expect('tools/release/pins.json', b'"sha256": "5fb0ad8fb10728de5e0edc7d70b816263cbeed6760cea9d0bcd9846fd2039589"\n', False, 'a sha256')
expect('notes.md', b'Put header_key in prod.keys (never commit it).\n', False, 'prose about keys')
gen = b'#include "cpu.h"\nvoid F_8000000(CPU* RESTRICT c, u64 e);\nvoid F_8000100(CPU* RESTRICT c, u64 e);\n'
expect('research/code_000.c', gen, True, 'generated chunk')
expect('research/module.c', b'#include "cpu.h"\n#include "cpu_helpers.c"\nvoid F_8000000(CPU* RESTRICT c, u64 e);\n', True, 'module.c')
expect('research/notes.txt', gen, False, 'generated text in a .txt is a note, not code')
expect('runtime/cpu_helpers.c', b'#include "cpu.h"\nstatic inline u64 helper(CPU* c) { return 0; }\n', False, 'runtime code')
expect('tests/cpu_test.c', b'#include "cpu.h"\nvoid F_1000(CPU* c, u64 e);\n', False, 'a test naming one F_ (not generated shape)')

# real files on this PC, when they are here (never printed, only judged)
import swrpaths
B = swrpaths.GAMES   # the games folder (SWR_GAMES)
real = [os.path.join(B, 'pokemonlegendsza', 'PokemonLegendsZA_build', 'code_000.c'),
        os.path.join(B, 'pokemonlegendsza', 'PokemonLegendsZA_build', 'module.c')]
for p in real:
    if os.path.isfile(p):
        with open(p, 'rb') as f: expect(os.path.relpath(p, B), f.read(g.HEAD_BYTES), True, 'real generated code')
        with open(p, 'rb') as f: expect('research/x.c', f.read(g.HEAD_BYTES), True, 'real generated code under a harmless name')
# every file type in a real romfs, up to 5 files each: refused by its own name, and (compressed or a known format) by content
# under a harmless name too
romfs = os.path.join(B, 'Ocarina_data', 'romfs')
per, by_content, missed = {}, {}, []
if os.path.isdir(romfs):
    for base, dirs, names in os.walk(romfs):
        dirs.sort()
        for n in sorted(names):
            parts = n.lower().split('.')   # the format: last extension, or the one before .zs
            ext = '(none)' if len(parts) < 2 else '.' + '.'.join(parts[-2:]) if parts[-1] == 'zs' and len(parts) > 2 else '.' + parts[-1]
            if per.get(ext, 0) >= 5: continue
            per[ext] = per.get(ext, 0) + 1
            p = os.path.join(base, n)
            with open(p, 'rb') as f: head = f.read(g.HEAD_BYTES)
            if not g.judge(os.path.relpath(p, B), head): missed.append(os.path.relpath(p, romfs))
            if g.judge('tests/x.bin', head): by_content[ext] = by_content.get(ext, 0) + 1
            if ext.endswith('.zs') and not g.judge('tests/x.bin', head): missed.append('content: ' + os.path.relpath(p, romfs))
    bad += len(missed); ok += sum(per.values()) - len(missed)
    for m in missed[:20]: print('FAIL real romfs file let through:', m)
    print('real romfs: %d types, %d files; caught by content alone: %s' % (len(per), sum(per.values()),
          ', '.join('%s %d' % kv for kv in sorted(by_content.items()))))
else:
    print('real romfs: not on this PC (skipped)')
print('%d ok, %d failed' % (ok, bad))
sys.exit(1 if bad else 0)
