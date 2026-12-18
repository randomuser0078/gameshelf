#!/usr/bin/env python3
"""Light Mode (2026-12-16): wrap the interface files' colour literals in Theme.c(...), once. Dark Mode is unchanged by it
(Theme.c gives back what it is given). Leaves out: the drawn objects (the cases and cartridges; hand-edited), the old room's
files no screen uses (RoomBack, RoomFront, TvSet), shadows (shadowColor / styleColor lines) and colours inside rich text
(hand-edited with Theme.hex). Prints what it changed per file; --dry-run changes nothing."""
import os, re, sys
SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'src')
SKIP = {'Theme.qml', 'RoomBack.qml', 'RoomFront.qml', 'TvSet.qml', 'GameCase.qml', 'CaseSpine.qml', 'CaseTray.qml', 'CaseInsideCover.qml'}
HEX = re.compile(r'(?<![\\(\w])"(#[0-9a-fA-F]{3,8})"')
NAMED = re.compile(r'(?<![\\(\w])"(white|black)"')
dry = '--dry-run' in sys.argv
total = 0
for name in sorted(os.listdir(SRC)):
    if not name.endswith('.qml') or name in SKIP: continue
    p = os.path.join(SRC, name); lines = open(p, encoding='utf-8').read().split('\n'); n = 0
    for i, l in enumerate(lines):
        if 'shadowColor' in l or 'styleColor' in l or 'joycon(' in l: continue   # (a Joy-Con's own colours: a drawn object)
        new, k = HEX.subn(lambda m: 'Theme.c("%s")' % m.group(1), l)
        if 'olor' in l or '?' in l:
            new, k2 = NAMED.subn(lambda m: 'Theme.c("%s")' % m.group(1), new); k += k2
        if k: lines[i] = new; n += k
    if n:
        s = '\n'.join(lines)
        if 'import GameShelfTheme' not in s:
            s = re.sub(r'^(import QtQuick\s*\n)', r'\1import GameShelfTheme\n', s, count=1, flags=re.M)
            assert 'import GameShelfTheme' in s, name
        if not dry: open(p, 'w', encoding='utf-8').write(s)
    print('%-24s %d' % (name, n)); total += n
print('total', total)
