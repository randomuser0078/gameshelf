#!/usr/bin/env python3
"""The Dial look's metal (src/generated/dial-*.png): python3 tools/make-dial.py   (numpy, Pillow)
Four pictures of one instrument, centred, 1400 units wide (a unit = one stage pixel): bezel (coloured by LookDial.qml in the game's
deep colour), grip (the ridges: turns), ring (its shadow, the lip, the recessed ring, the scale; open where the lens is), glass (the
lens's rim and the light on it). The same numbers draw the pause menu's dial (the recompiler's runtime/overlay_looks.h)."""
import os
import numpy as np
from PIL import Image
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'src', 'generated')
N, K = 1960, 1.4          # the picture's side; pixels to a unit
y, x = np.mgrid[0:N, 0:N].astype(np.float32)
x = (x + .5 - N / 2) / K; y = (y + .5 - N / 2) / K
r = np.hypot(x, y); deg = np.degrees(np.arctan2(x, -y)) % 360
clip = lambda v: np.clip(v, 0, 1)
inside = lambda R: clip((R - r) * K + .5)
band = lambda a, b: inside(b) * (1 - inside(a))
def turn(start, stops): return np.interp((deg - start) % 360, [s[0] for s in stops], [s[1] for s in stops])
rgb = np.zeros((N, N, 3), np.float32); al = np.zeros((N, N), np.float32)
def new(): rgb[:] = 0; al[:] = 0
def over(c, a):
    global rgb, al
    c = np.asarray(c, np.float32); c = c[..., None] * np.ones(3, np.float32) if c.ndim in (0, 2) else c
    out = a + al * (1 - a)
    rgb = np.where(out[..., None] > 0, (c * a[..., None] + rgb * (al * (1 - a))[..., None]) / np.maximum(out, 1e-6)[..., None], 0); al = out
def cut(m):
    global al
    al = al * m
def save(name):
    noise = np.random.default_rng(1).random((N, N, 1), np.float32) - .5     # no bands in the dark metal
    v = np.concatenate([clip(rgb) * 255 + noise * (al[..., None] > .02), al[..., None] * 255], 2)
    Image.fromarray(np.clip(v + .5, 0, 255).astype(np.uint8), 'RGBA').save(os.path.join(OUT, 'dial-%s.png' % name), optimize=True)
new(); over(turn(300, [(0, .80), (26, .44), (70, .15), (120, .24), (175, .09), (220, .19), (270, .38), (325, .65), (360, .80)]), band(570, 624))
over(1.0, band(621.5, 623) * .35); save('bezel')
new(); q = (deg / 1.8) % 1; w = np.cos(q * 2 * np.pi)
over((w > 0).astype(np.float32), band(591, 622) * np.where(w > 0, w * .22, -w * .66)); save('grip')
new(); sr = np.hypot(x - 22, y - 28); s = clip((700 - sr) / 84); over(0.0, s * s * .72 * (1 - inside(623)) * clip((699 - r) / 12))
over(0.0, band(560, 589) * .75); over(1.0, band(585, 587) * .28)
f = r / 574; v = np.interp(f, [.70, .73, .84, .96, 1], [.047, .122, .152, .096, .051])
v = v * (1 - clip((np.hypot(x, y - 14) - 540) / 34) * .8) + np.where(y > 0, .10 * clip(1 - abs(r - 572) / 2.5), 0)
over(np.stack([v, v * 1.03, v * 1.12], 2), inside(574))
a2 = (deg + 1) % 2 - 1; big = np.where(np.round(deg / 2) % 5 == 0, 428, 421)
over(1.0, clip(1.5 - abs(a2) * r * .01745) * clip(r - 413) * clip(big - r + .5) * .46)
over(0.0, .5 * clip((434 - r) / 26) ** 2 * (r > 400)); cut(1 - inside(402)); save('ring')
new(); b = turn(120, [(0, .88), (40, .37), (110, .11), (190, .21), (250, .07), (320, .48), (360, .88)])
over(b, band(396, 408)); L = inside(396)
over(0.0, L * .66 * clip((r - 316) / 80) ** 2); g = clip(1 - np.hypot((x + 95) / 400, (y + 364) / 290)); over(1.0, L * .30 * g ** 1.4)
g2 = clip(1 - abs(r - 389) / 7) * clip((x + y) / 560); over(1.0, L * .16 * g2); over(0.0, band(393.5, 396) * .55); save('glass')
