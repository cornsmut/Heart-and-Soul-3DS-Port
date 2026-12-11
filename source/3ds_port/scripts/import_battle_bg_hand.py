#!/usr/bin/env python3
"""A battle background's art as the user fixed it by hand: their edited copy
of art/strips/<T>_top.png, art/sides/<T>_sides.png or art/caught/<T>_caught.png
(the same size; indexed in the background's colours, or RGB, each colour
taken to the nearest of the background's 16). Every pixel they changed is
taken as it is and recorded in art/hand/<file>.png, so later clean-ups
(despeck_battle_bg.py) leave it alone. The headers are made again.

usage: import_battle_bg_hand.py EDITED.png [EDITED.png ...]
       (the file name says which art it is: CaveWaterModern_sides.png, ...)
"""
import os
import subprocess
import sys

import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
ART = os.path.join(HERE, '..', 'art')
KINDS = {'_top.png': 'strips', '_sides.png': 'sides', '_caught.png': 'caught'}


def main():
    for edited in sys.argv[1:]:
        base = os.path.basename(edited)
        kind = next((k for suffix, k in KINDS.items() if base.endswith(suffix)), None)
        if kind is None:
            sys.exit(f'{base}: not a _top, _sides or _caught image')
        target = os.path.join(ART, kind, base)
        cur_img = Image.open(target)
        cur = np.array(cur_img)
        flat = cur_img.getpalette()
        pal = np.array(flat[:48], float).reshape(16, 3)
        new_img = Image.open(edited)
        if new_img.size != cur_img.size:
            sys.exit(f'{base}: {new_img.size}, the art is {cur_img.size}')
        if new_img.mode == 'P' and new_img.getpalette()[:48] == flat[:48]:
            new = np.array(new_img) & 15
        else:
            rgb = np.asarray(new_img.convert('RGB'), float)
            d = ((rgb[..., None, :] - pal[None, None]) ** 2).sum(-1)
            d[..., 0] = 1e12   # index 0 is the transparent colour
            new = d.argmin(-1)
        changed = (cur & 15) != new
        out = (cur & 0xF0) | new
        img = Image.fromarray(out.astype(np.uint8), 'P')
        img.putpalette(flat)
        img.save(target)
        hand = os.path.join(ART, 'hand', base)
        mask = changed
        if os.path.exists(hand):
            mask = mask | (np.array(Image.open(hand).convert('L')) > 0)
        os.makedirs(os.path.dirname(hand), exist_ok=True)
        Image.fromarray((mask * 255).astype(np.uint8)).convert('1').save(hand)
        print(f'{base}: {int(changed.sum())} pixels painted by hand taken, {int(mask.sum())} kept by hand in all')
    for script in ('gen_battle_bg_sides.py', 'import_battle_bg_caught.py', 'gen_battle_bg_tops_painted.py'):
        subprocess.run([sys.executable, os.path.join(HERE, script)], check=True, stdout=subprocess.DEVNULL)


if __name__ == '__main__':
    main()
