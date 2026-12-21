#!/usr/bin/env python3
"""Print the OLED icons (25 x 16 px, one cycle, like OLED::sineIcon) for the extra oscillator shapes.
Paste the output into src/deluge/hid/display/oled_icons.cpp. Run from the repo root."""
import os
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gen_osc_shape_tables as g  # noqa: E402

W, H = 25, 16


def cz_resonant(t):
    k = 4.0
    return np.sin(2 * np.pi * k * t) * (1 - t)


SHAPES = [(c, fn) for c, _, fn in g.SHAPES] + [("czResonant", cz_resonant)]


def icon(fn):
    t = np.linspace(0, 1, W * 16, endpoint=False)
    y = fn(t)
    y = (y - y.min()) / (y.max() - y.min())
    rows = (1 - y) * (H - 2)  # 0 = top; leave a row for the 2-px thickness
    px = np.zeros((H, W), bool)
    for x in range(W):
        seg = rows[x * 16 : (x + 1) * 16 + 1] if x < W - 1 else rows[x * 16 :]
        lo, hi = int(np.floor(seg.min() + 0.5)), int(np.floor(seg.max() + 0.5))
        px[lo : hi + 2, x] = True
    return px


for name, fn in SHAPES:
    px = icon(fn)
    if "--preview" in sys.argv:
        print(name)
        print("\n".join("".join("#" if p else "." for p in row) for row in px))
        continue
    print(f"DEFINE_ICON({name}Icon, 2, //<")
    for x in range(W):
        b0 = sum(1 << r for r in range(8) if px[r, x])
        b1 = sum(1 << (r - 8) for r in range(8, 16) if px[r, x])
        print(f"            0b{b0:08b}, 0b{b1:08b}, //<")
    print(");")
