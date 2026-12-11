#!/usr/bin/env python3
"""Takes the specks out of the 12 painted battle backgrounds (the art round
the game's own picture: art/strips/<T>_top.png, art/sides/<T>_sides.png,
art/caught/<T>_caught.png).

Fitting Midjourney's soft shading to a background's 16 colours left single
pixels and pairs of one colour inside an area of another: grain, two to
three times as dense as in the game's own pictures, and plainest at night
or in the morning, when colours alike by day come apart. A speck (a pixel,
or two side by side, none of its 8 neighbours its own colour, most of them
one colour) takes that colour. Lines stay: a pixel of a line has a
neighbour of its own colour. The game's own picture is left as it is, and
so is every pixel painted by hand (art/hand/<file>.png, kept by
import_battle_bg_hand.py): those come first. The art is changed by palette
index, so every time of day gets the same.

Grain (--grain NAME...): blotches bigger than a speck, where Midjourney's
flat water or sky had faint mottling that fell either side of two nearby
colours. A pixel takes the colour of its 5 x 5 neighbourhood when at least
18 of the 25 are that colour and it is a near shade of it (lines and rings
are thinner than that and keep their colour). The picture's outer 8 pixels
(Midjourney's too) are included.

usage: despeck_battle_bg.py [--check]   (--check: only count)
       [EXPORT=dir] despeck_battle_bg.py --grain CaveWaterModern ...
         (EXPORT: export_battle_bg_strips.py's images, for the game's own
         colours in the picture's outer 8 pixels)
"""
import os
import sys

import numpy as np
from PIL import Image
from scipy.ndimage import label

ART = os.path.join(os.path.dirname(__file__), '..', 'art')
NAMES = ['CaveModern', 'CaveWaterModern', 'LongGrassModern', 'MountainSnowModern', 'PondWaterModern',
         'RockModern', 'RockSnowModern', 'SandModern', 'SnowCaveModern', 'TallGrassModern',
         'VolcanoModern', 'WaterModern']
# Of a speck's neighbours, how many must be the one colour it takes.
MOST = 0.6


def hand(path, shape):
    """The pixels painted by hand in this file (art/hand), never changed here."""
    f = os.path.join(ART, 'hand', os.path.basename(path))
    if not os.path.exists(f):
        return np.zeros(shape, bool)
    return np.array(Image.open(f).convert('L')) > 0


def painted(kind, shape):
    """The pixels that are Midjourney's: all but the game's own picture."""
    h, w = shape
    mask = np.ones(shape, bool)
    if kind == 'top':
        mask[32:, :] = False          # the strip is rows 0-31; the rest is reference
    else:
        mask[32:144, 24:264] = False  # the picture, at 24, 32
    return mask


# Grain: of the 25 round a pixel, how many must be the one colour, and how
# near (day RGB, summed) that colour must be to the pixel's.
GRAIN_MOST = 18
GRAIN_MOST_7 = 39
GRAIN_NEAR = 48
JOIN = 8


def grain(idx, mask, pal, own=None):
    h, w = idx.shape
    P = np.array(pal[:48]).reshape(16, 3).astype(int)
    near = np.abs(P[:, None, :] - P[None, :, :]).sum(2) <= GRAIN_NEAR
    changed = 0
    if own is not None:
        # The picture's outer 8 pixels: the game's own colour where
        # Midjourney's is only a near shade of it (its redrawn water there
        # did not line up with the game's ripples).
        hit = mask & (own >= 0) & (own != idx) & near[idx, np.maximum(own, 0)]
        idx[hit] = own[hit]
        changed += int(hit.sum())
    for size, least in ((5, GRAIN_MOST), (7, GRAIN_MOST_7), (5, GRAIN_MOST)):
        r = size // 2
        pad = np.pad(idx, r, mode='edge')
        counts = np.zeros((16, h, w), np.int32)
        for dy in range(size):
            for dx in range(size):
                win = pad[dy:dy + h, dx:dx + w]
                for c in range(16):
                    counts[c] += win == c
        most = counts.argmax(0)
        many = counts.max(0) >= least
        hit = mask & many & (most != idx) & near[idx, most]
        n = int(hit.sum())
        idx[hit] = most[hit]
        changed += n
    return changed


def despeck(idx, mask):
    h, w = idx.shape
    changed = 0
    for _ in range(3):
        done = 0
        for c in np.unique(idx[mask]):
            lab, n = label(idx == c)
            if n == 0:
                continue
            sizes = np.bincount(lab.ravel())
            for k in np.nonzero((sizes[1:] <= 2))[0] + 1:
                ys, xs = np.nonzero(lab == k)
                if not mask[ys, xs].all():
                    continue
                # The ring round it, diagonals included.
                ring = []
                touch = False
                for y, x in zip(ys, xs):
                    for dy in (-1, 0, 1):
                        for dx in (-1, 0, 1):
                            yy, xx = y + dy, x + dx
                            if (dy or dx) and 0 <= yy < h and 0 <= xx < w and lab[yy, xx] != k:
                                if idx[yy, xx] == c:
                                    touch = True
                                ring.append(int(idx[yy, xx]))
                # A diagonal neighbour of its own colour: part of a line.
                if touch or len(ring) < 5:
                    continue
                counts = np.bincount(ring)
                most = int(counts.argmax())
                if counts[most] < MOST * len(ring):
                    continue
                idx[ys, xs] = most
                done += len(ys)
        changed += done
        if not done:
            break
    return changed


def specks(idx, mask):
    lab_total = 0
    for c in np.unique(idx[mask]):
        lab, n = label(idx == c, structure=np.ones((3, 3)))
        sizes = np.bincount(lab.ravel())
        small = np.isin(lab, np.nonzero(sizes <= 2)[0]) & (lab > 0) & mask
        lab_total += int(small.sum())
    return lab_total


def main():
    check = '--check' in sys.argv
    if '--grain' in sys.argv:
        for name in sys.argv[sys.argv.index('--grain') + 1:]:
            for kind, path in (('top', 'strips/%s_top.png'), ('sides', 'sides/%s_sides.png'),
                               ('caught', 'caught/%s_caught.png')):
                f = os.path.join(ART, path % name)
                im = Image.open(f)
                idx = np.array(im)
                mask = painted(kind, idx.shape) & ~hand(f, idx.shape)
                if kind != 'top':
                    # The picture's outer 8 pixels are Midjourney's too.
                    mask[32:144, 24:264] = True
                    mask[32 + JOIN:144 - JOIN, 24 + JOIN:264 - JOIN] = False
                low = idx & 15
                own = None
                exp = os.environ.get('EXPORT')
                if exp and kind != 'top':
                    base = np.array(Image.open(os.path.join(exp, name + '.png'))) & 15
                    own = np.full(low.shape, -1, int)
                    x0 = 0 if kind == 'sides' else 256
                    own[32:144, 24:264] = base[32:144, x0:x0 + 240]
                    own[32 + JOIN:144 - JOIN, 24 + JOIN:264 - JOIN] = -1
                n = grain(low, mask, im.getpalette(), own)
                n += despeck(low, mask)
                out = (idx & 0xF0) | low
                new = Image.fromarray(out.astype(np.uint8), 'P')
                new.putpalette(im.getpalette())
                if 'transparency' in im.info:
                    new.info['transparency'] = im.info['transparency']
                new.save(f)
                print('%-20s %-6s grain: %d pixels recoloured' % (name, kind, n))
        return
    for name in NAMES:
        for kind, path in (('top', 'strips/%s_top.png'), ('sides', 'sides/%s_sides.png'),
                           ('caught', 'caught/%s_caught.png')):
            f = os.path.join(ART, path % name)
            im = Image.open(f)
            idx = np.array(im)
            mask = painted(kind, idx.shape) & ~hand(f, idx.shape)
            before = specks(idx, mask)
            low = idx & 15
            if check:
                print('%-20s %-6s specks %5d' % (name, kind, before))
                continue
            n = despeck(low, mask)
            out = (idx & 0xF0) | low
            new = Image.fromarray(out.astype(np.uint8), 'P')
            new.putpalette(im.getpalette())
            if 'transparency' in im.info:
                new.info['transparency'] = im.info['transparency']
            new.save(f)
            print('%-20s %-6s specks %5d -> %5d (%d pixels recoloured)' % (name, kind, before, specks(out & 15, mask), n))


if __name__ == '__main__':
    main()
