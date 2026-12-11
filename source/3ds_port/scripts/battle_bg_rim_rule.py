#!/usr/bin/env python3
"""The cave-opening colour kept for the openings themselves (hns629).

A cave background's colour 5 is the dark inside its cave mouths. The
user's paintings shade the rock round a mouth's rim in a dark tone between
it and the darkest rock colour (1); matched to the nearest of the
background's colours that shading became colour 5, and the rim read as part
of the opening - "a darker color compared to the rocks" (the user, on Cave
Water's art). Here colour 5 stays only where it makes a body (an opening:
what a disc of radius R fits in, and a pixel round it), and the rest of it
becomes colour 1, the darkest rock.

usage: battle_bg_rim_rule.py NAME [NAME...]   (art/sides, art/caught, and the
       top strip's rows 0-31 from the sides as import_battle_bg_full.py lays them)
"""
import os, sys
import numpy as np
from PIL import Image
from scipy import ndimage as nd

ART = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'art')
OPENING, ROCK, R = 5, 1, 5


def rule(idx):
    m = idx == OPENING
    p = np.pad(m, R + 1, mode='edge')
    yy, xx = np.mgrid[-R:R + 1, -R:R + 1]
    disc = xx * xx + yy * yy <= R * R
    body = nd.binary_opening(p, structure=disc)[R + 1:-R - 1, R + 1:-R - 1]
    body = nd.binary_dilation(body, np.ones((3, 3), bool)) & m
    out = idx.copy()
    out[m & ~body] = ROCK
    return out, int((m & ~body).sum())


def fix(path):
    im = Image.open(path)
    a = np.array(im).astype(np.uint8)
    lo, n = rule(a & 15)
    o = Image.fromarray(((a & 0xF0) | lo).astype(np.uint8), 'P')
    o.putpalette(im.getpalette())
    o.save(path)
    return n


def main():
    for name in sys.argv[1:]:
        sides = os.path.join(ART, 'sides', name + '_sides.png')
        n1 = fix(sides)
        n2 = fix(os.path.join(ART, 'caught', name + '_caught.png'))
        # The strip above the picture as the import wrote it: columns -24..263.
        top = os.path.join(ART, 'strips', name + '_top.png')
        s = Image.open(sides)
        t = Image.open(top)
        sa = np.array(s)
        ta = np.array(t)
        for x in range(-24, 264):
            ta[0:32, x % 512] = (ta[0:32, x % 512] & 0xF0) | (sa[0:32, x + 24] & 15)
        o = Image.fromarray(ta.astype(np.uint8), 'P')
        o.putpalette(t.getpalette())
        o.save(top)
        print(f'{name}: {n1} pixels of the battle screen, {n2} of the caught screen to the darkest rock', file=sys.stderr)


if __name__ == '__main__':
    main()
