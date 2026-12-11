#!/usr/bin/env python3
"""A cave panorama painted by the user (Midjourney, any size of the 544 x 176
template's shape) into the cave's 3DS art with 15 colours (hns632): the
background's own seven (palette row 2, entries 1-7) and eight more picked
from the painting, which the game loads into the row's unused entries 8-15
(battle_bg.c, CtrPaintedExtraColours; gen_battle_bg_extra.py writes them).

  - shrunk to game pixels by area; a game pixel a quarter or more covered by
    the painting's line colour is a line (a plain average loses thin lines);
  - the eight extra colours: one at a time, the colour that brings the
    pixels furthest from the colours so far closest (k-means on them), in the
    GBA's 5-bit colours, none a copy of another;
  - every pixel the nearest of the fifteen (CIE Lab);
  - the dark inside the openings (entry 5) only in the openings themselves:
    rims shaded between it and the rock, matched to it, take their next
    nearest colour instead (the darkened rims the user circled, hns629).

Writes the battle screen's art (columns 0-287), the caught screen's
(256-543) and the strip above the picture (rows 0-31) of each NAME, with
the extra colours in the art files' palettes, entries 8-15.

usage: import_cave_panorama15.py PANORAMA.png NAME [NAME...]
       (NAME: CaveModern or GrayCaveModern; one palette for all the names)
"""
import os, sys
import numpy as np
from PIL import Image
from scipy import ndimage as nd
from scipy.cluster.vq import kmeans2
from skimage.color import rgb2lab, lab2rgb

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bg_variants as V

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..')
ART = os.path.join(ROOT, '3ds_port', 'art')
W, H = 544, 176
LINE, OPENING = 4, 5
# The gray caves' lines as the game shows them (battle_bg.c, hns626).
GRAY_LINE = (0x29, 0x31, 0x41)


def game_colours(name):
    """Entries 0-7 of row 2 as the game shows them (5-bit)."""
    folder = os.path.join(ROOT, 'graphics', 'battle_environment', 'cave_modern')
    f = os.path.join(folder, V.VARIANTS[name][2] if name in V.VARIANTS else 'palette.pal')
    L = open(f).read().split('\n')
    pal = [tuple(int(v) & 0xF8 for v in L[3 + i].split()) for i in range(8)]
    if name in V.VARIANTS:
        pal[LINE] = GRAY_LINE
    return pal


def lab(rgb):
    return rgb2lab(np.asarray(rgb, float)[None] / 255)[0]


def shrink(a, line_rgb, open_rgb):
    """Area average to W x H in Lab, and each pixel's share of line."""
    h, w = a.shape[:2]
    L = rgb2lab(a / 255)
    # darker than halfway from the line colour to the openings' dark
    dark = L[..., 0] < (lab([line_rgb])[0][0] + lab([open_rgb])[0][0]) / 2
    ys = np.linspace(0, h, H + 1).round().astype(int)
    xs = np.linspace(0, w, W + 1).round().astype(int)
    out = np.zeros((H, W, 3))
    cover = np.zeros((H, W))
    for j in range(H):
        for i in range(W):
            b = L[ys[j]:ys[j + 1], xs[i]:xs[i + 1]].reshape(-1, 3)
            out[j, i] = b.mean(0)
            cover[j, i] = dark[ys[j]:ys[j + 1], xs[i]:xs[i + 1]].mean()
    return out, cover


def pick_extra(px, fixed, n=8):
    """n more colours (5-bit RGB) for the pixels the fixed ones fit worst."""
    pal = [tuple(c) for c in fixed[1:]]
    pts = px.reshape(-1, 3)
    while len(pal) < 7 + n:
        PL = lab(pal)
        d = ((pts[:, None] - PL[None]) ** 2).sum(-1).min(1)
        far = pts[d > np.percentile(d, 80)]
        c, lbl = kmeans2(far, 4, minit='++', seed=len(pal))
        for k in np.argsort(-np.bincount(lbl, minlength=4)):
            rgb = tuple(int(v) & 0xF8 for v in np.clip(lab2rgb(c[k][None, None])[0, 0] * 255, 0, 255))
            if rgb not in pal:
                pal.append(rgb)
                break
        else:
            break
    return pal[7:]


def convert(src, name):
    fixed = game_colours(name)
    a = np.array(Image.open(src).convert('RGB')).astype(float)
    px, cover = shrink(a, fixed[LINE], fixed[OPENING])
    extra = pick_extra(px, fixed)
    pal = fixed + extra                     # entries 0-15 (0 unused)
    PL = lab(pal)
    d = ((px[..., None, :] - PL[None, None]) ** 2).sum(-1)
    d[..., 0] = np.inf
    idx = d.argmin(-1)
    idx[cover >= 0.25] = LINE
    # The openings' dark only in the openings (bodies a disc of radius 5
    # fits in, and the pixel round them); near them, elsewhere, the next
    # nearest colour that is neither it nor the line.
    op = idx == OPENING
    y, x = np.ogrid[-5:6, -5:6]
    body = nd.binary_opening(op, structure=x * x + y * y <= 25)
    lbl, n = nd.label(body)
    sizes = nd.sum(body, lbl, range(1, n + 1))
    big = np.isin(lbl, 1 + np.where(sizes > 600)[0])
    rim = op & ~nd.binary_dilation(body, iterations=1) & (nd.distance_transform_edt(~big) < 12)
    d2 = d.copy()
    d2[..., OPENING] = np.inf
    d2[..., LINE] = np.inf
    idx[rim] = d2.argmin(-1)[rim]
    print(f'{name}: extra colours ' + ' '.join('#%02X%02X%02X' % c for c in extra)
          + f'; lines {int((cover >= 0.25).sum())} px, rims to rock {int(rim.sum())} px', file=sys.stderr)
    return idx.astype(np.uint8), pal


def put(path, idx, pal, x0=0, rows=None):
    im = Image.open(path)
    a = np.array(im).astype(np.uint8)
    if rows is None:
        a[:idx.shape[0], :idx.shape[1]] = idx
    else:
        for x in range(-24, 264):
            a[0:32, x % 512] = idx[0:32, x + 24]
    p = im.getpalette()[:48]
    for i in range(8, 16):
        p[i * 3:i * 3 + 3] = list(pal[i]) if i < len(pal) else [0, 0, 0]
    o = Image.fromarray(a, 'P')
    o.putpalette(p + [0] * (768 - 48))
    o.save(path)


def main():
    src = sys.argv[1]
    for name in sys.argv[2:]:
        idx, pal = convert(src, name)
        put(os.path.join(ART, 'sides', name + '_sides.png'), idx[:, 0:288], pal)
        put(os.path.join(ART, 'caught', name + '_caught.png'), idx[:, 256:544], pal)
        put(os.path.join(ART, 'strips', name + '_top.png'), idx, pal, rows=32)
        prev = Image.fromarray(np.array(pal, np.uint8)[idx])
        prev.save(os.path.join(ART, 'caught', name + '_panorama15.png'))


if __name__ == '__main__':
    main()
