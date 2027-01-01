#!/usr/bin/env python3
"""The in-game overlay's fonts (runtime/overlay.c): Noto Sans Medium and Bold cut to the Latin range, as C arrays in
runtime/overlay_fonts.h. Run again only to change the cut. Source: Game Shelf's bundled Noto Sans (fonts/SOURCE.txt there);
the cut is a Modified Version under the SIL OFL 1.1 (Noto has no Reserved Font Name): third_party/overlay-fonts/.
   python3 tools/make_overlay_fonts.py [noto_dir]"""
import io, os, sys, hashlib
from fontTools import subset
from fontTools.ttLib import TTFont
HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = sys.argv[1] if len(sys.argv) > 1 else os.path.join((os.path.join(HERE, 'launcher') if os.path.isdir(os.path.join(HERE, 'launcher')) else os.path.join(os.path.dirname(HERE), 'gameshelf')), 'fonts')
# Basic Latin + Latin-1 + Latin Extended-A/B, general punctuation, currency, arrows, a few symbols the overlay draws
RANGES = [(0x20, 0x24F), (0x2000, 0x206F), (0x20A0, 0x20BF), (0x2190, 0x21FF), (0x2212, 0x2212), (0x2026, 0x2026), (0x25A0, 0x25FF)]
def cut(p, ranges, var, out):
    f = TTFont(p)
    o = subset.Options(); o.layout_features = ['kern']; o.hinting = False; o.name_IDs = ['*']; o.notdef_outline = True
    s = subset.Subsetter(o); s.populate(unicodes=[u for a, b in ranges for u in range(a, b + 1)]); s.subset(f)
    b = io.BytesIO(); f.save(b); data = b.getvalue()
    print('%s: %d -> %d bytes (source sha256 %s)' % (os.path.basename(p), os.path.getsize(p), len(data), hashlib.sha256(open(p, 'rb').read()).hexdigest()[:16]))
    out.append('static const unsigned char %s[%d] = {' % (var, len(data)))
    for i in range(0, len(data), 24): out.append(','.join(str(x) for x in data[i:i + 24]) + ',')
    out.append('};')
out = ['/* Noto Sans Medium + Bold cut to the Latin range (SIL Open Font License 1.1: third_party/overlay-fonts/OFL.txt), made by',
       '   tools/make_overlay_fonts.py; the in-game overlay draws its text with them (runtime/overlay.c). Generated: do not edit */']
for name, var in (('NotoSans-Medium.ttf', 'g_ovl_font_medium'), ('NotoSans-Bold.ttf', 'g_ovl_font_bold')):
    cut(os.path.join(SRC, name), RANGES, var, out)
with open(os.path.join(HERE, 'runtime', 'overlay_fonts.h'), 'w') as fh: fh.write('\n'.join(out) + '\n')
# the fonts of the looks Layers, Dial and Clean (2026-12-31), from Game Shelf's fonts folder too; what they lack is drawn in Noto Sans
LOOKS = (('BarlowCondensed-SemiBold.ttf', 'g_lkf_barlow'), ('BarlowCondensed-ExtraBold.ttf', 'g_lkf_barlow_x'), ('Lexend-Light.ttf', 'g_lkf_lexend'),
         ('Lexend-SemiBold.ttf', 'g_lkf_lexend_b'), ('Geist-Regular.ttf', 'g_lkf_geist'), ('Geist-Medium.ttf', 'g_lkf_geist_b'))
if os.path.isfile(os.path.join(SRC, LOOKS[0][0])):
    out = ['/* Barlow Condensed, Lexend and Geist cut to the Latin range (SIL Open Font License 1.1: third_party/overlay-fonts/), made by',
           '   tools/make_overlay_fonts.py for the looks (runtime/overlay_looks.h). Generated: do not edit */']
    for name, var in LOOKS: cut(os.path.join(SRC, name), [(0x20, 0x17F), (0x2010, 0x2026), (0x2212, 0x2212)], var, out)
    with open(os.path.join(HERE, 'runtime', 'overlay_look_fonts.h'), 'w') as fh: fh.write('\n'.join(out) + '\n')
