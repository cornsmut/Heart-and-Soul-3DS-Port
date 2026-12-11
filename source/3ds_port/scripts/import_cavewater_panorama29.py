#!/usr/bin/env python3
"""A Cave Water panorama painted by the user into the 3DS art with two
palette rows (hns632): row 2, the background's own colours (14-15 of them),
and row 3, fifteen picked from the painting. Every 8 x 8 tile takes its
colours from one row (its map entry says which), so the rows are fitted to
the tiles: rock tiles and water tiles each get the shades they need, and
the tiles where they meet take whichever row serves them better.

Row 3 keeps the line colour as its first entry, so outlines run on through
tiles of either row; the other 14 are fitted (k-means over the pixels of the
tiles that use row 3, in the GBA's 5-bit colours), alternating with the
tiles' choice of row a few times.

As import_cave_panorama15.py otherwise: shrunk by area, a pixel a quarter
covered by the line colour a line, the openings' dark (entry 5) kept off
the rims round the openings.

Art indices 16-31 are row 3's (gen_battle_bg_sides.py and the others take
them as bank 3); the art files' palettes hold both rows (0-31).

usage: import_cavewater_panorama29.py PANORAMA.png NAME   (CaveWaterModern or GrayCaveWaterModern)
"""
import os, sys
import numpy as np
from PIL import Image
from scipy import ndimage as nd
from scipy.cluster.vq import kmeans2
from skimage.color import rgb2lab, lab2rgb

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bg_variants as V
from import_cave_panorama15 import shrink, lab, ART, ROOT, W, H, LINE, OPENING, GRAY_LINE


def game_colours(name):
    folder = os.path.join(ROOT, 'graphics', 'battle_environment', 'cave_water_modern')
    f = os.path.join(folder, V.VARIANTS[name][2] if name in V.VARIANTS else 'palette.pal')
    L = open(f).read().split('\n')
    pal = [tuple(int(v) & 0xF8 for v in L[3 + i].split()) for i in range(16)]
    if name in V.VARIANTS:
        pal[LINE] = GRAY_LINE
    return pal


# A tile takes row 3 only when it is that much nearer the painting with it
# (summed squared Lab error over its 64 pixels): not for a hair's difference.
MARGIN = 64 * 4


def q5(lab_c):
    return tuple(int(v) & 0xF8 for v in np.clip(lab2rgb(np.asarray(lab_c)[None, None])[0, 0] * 255, 0, 255))


def convert(src, name, rounds=6):
    row2 = game_colours(name)
    a = np.array(Image.open(src).convert('RGB')).astype(float)
    px, cover = shrink(a, row2[LINE], row2[OPENING])
    line = cover >= 0.25
    # Row 2's entries the art may use: each distinct colour once (the gray
    # palette repeats some), never 0.
    seen, ok2 = set(), []
    for i in range(1, 16):
        if row2[i] != (0, 0, 0) and row2[i] not in seen:
            seen.add(row2[i])
            ok2.append(i)
    L2 = lab([row2[i] for i in ok2])
    # The rims: where the openings' dark is not wanted (as in the caves).
    d2 = ((px[..., None, :] - L2[None, None]) ** 2).sum(-1)
    first = np.array(ok2)[d2.argmin(-1)]
    op = first == OPENING
    y, x = np.ogrid[-5:6, -5:6]
    body = nd.binary_opening(op, structure=x * x + y * y <= 25)
    lbl, n = nd.label(body)
    sizes = nd.sum(body, lbl, range(1, n + 1))
    big = np.isin(lbl, 1 + np.where(sizes > 600)[0])
    rim = op & ~nd.binary_dilation(body, iterations=1) & (nd.distance_transform_edt(~big) < 12)
    no_open = rim
    ko = ok2.index(OPENING)
    kl = ok2.index(LINE)

    def best(PL, opening_k, line_k):
        """Each pixel's nearest of PL, its error: lines as the line colour,
        rims kept off the openings' dark."""
        d = ((px[..., None, :] - PL[None, None]) ** 2).sum(-1)
        # Rims kept off the openings' dark, and off any colour as dark as it
        # (row 3's own near-copies of it darkened them the same way).
        LO = lab([row2[OPENING]])[0]
        for k in range(len(PL)):
            if k != line_k and (k == opening_k or PL[k][0] <= LO[0] + 6):
                d[..., k] = np.where(no_open, np.inf, d[..., k])
        if line_k is not None:
            d[..., line_k] = np.where(line, 0, d[..., line_k] + 1e-3)
            d = np.where(line[..., None] & (np.arange(len(PL)) != line_k), np.inf, d)
        k = d.argmin(-1)
        return k, np.take_along_axis(d, k[..., None], -1)[..., 0]

    def tiles(e):
        return e.reshape(H // 8, 8, W // 8, 8).sum((1, 3))

    k2, e2 = best(L2, ko, kl)
    T2 = tiles(e2)

    def snap(centres):
        """Row 3 from Lab centres: the line colour first; a centre within a few
        steps of one of row 2's colours is that colour exactly (flat water or
        rock then reads the same in tiles of either row)."""
        out = [row2[LINE]]
        for cc in centres:
            near = ((L2 - cc) ** 2).sum(1)
            q = row2[ok2[int(near.argmin())]] if near.min() < 5 ** 2 else q5(cc)
            if q not in out and q != (0, 0, 0):
                out.append(q)
        return out[:15]

    def score(row3):
        k3, e3 = best(lab(row3), None, 0)
        use = tiles(e3) < T2 - MARGIN
        return np.where(use, tiles(e3), T2).sum(), use, k3, e3

    # Start from the tiles row 2 serves worst (all their pixels: a tile needs
    # its common colours as well as its odd ones); then alternately let each
    # tile choose its row and fit row 3 to the tiles that chose it.
    mask = np.repeat(np.repeat(T2 > np.percentile(T2, 60), 8, 0), 8, 1)
    c, _ = kmeans2(px[mask & ~line], 14, minit='++', seed=1)
    best_row3, best_total = None, None
    for _ in range(rounds):
        row3 = snap(c)
        total, use, _, _ = score(row3)
        if best_total is None or total < best_total:
            best_row3, best_total = row3, total
        m = np.repeat(np.repeat(use, 8, 0), 8, 1) & ~line
        if m.sum() < 64:
            break
        init = lab(row3[1:])
        while len(init) < 14:
            init = np.vstack([init, px[m][np.random.RandomState(len(init)).randint(m.sum())]])
        c, _ = kmeans2(px[m], init[:14], minit='matrix', iter=15)
    row3 = best_row3
    _, use, k3, e3 = score(row3)
    use3 = np.repeat(np.repeat(use, 8, 0), 8, 1)
    idx = np.where(use3, 16 + 1 + k3, np.array(ok2)[k2]).astype(np.uint8)
    print(f'{name}: row 3 ' + ' '.join('#%02X%02X%02X' % c for c in row3)
          + f'; {int(use3.sum() // 64)} of {H * W // 64} tiles in row 3; lines {int(line.sum())} px,'
          f' rims kept off the openings {int(rim.sum())} px; error {e2.mean():.1f} with row 2 alone,'
          f' {np.where(use3, e3, e2).mean():.1f} with both', file=sys.stderr)
    pal = row2 + [(0, 0, 0)] + row3 + [(0, 0, 0)] * (15 - len(row3))
    return idx, pal


def put(path, idx, pal, strip=False):
    im = Image.open(path)
    a = np.array(im).astype(np.uint8)
    if strip:
        for x in range(-24, 264):
            a[0:32, x % 512] = idx[0:32, x + 24]
    else:
        a[:idx.shape[0], :idx.shape[1]] = idx
    p = [v for c in pal for v in c]
    o = Image.fromarray(a, 'P')
    o.putpalette(p + [0] * (768 - len(p)))
    o.save(path)


def main():
    src, name = sys.argv[1], sys.argv[2]
    idx, pal = convert(src, name)
    put(os.path.join(ART, 'sides', name + '_sides.png'), idx[:, 0:288], pal)
    put(os.path.join(ART, 'caught', name + '_caught.png'), idx[:, 256:544], pal)
    put(os.path.join(ART, 'strips', name + '_top.png'), idx, pal, strip=True)
    Image.fromarray(np.array(pal, np.uint8)[idx]).save(os.path.join(ART, 'caught', name + '_panorama29.png'))


if __name__ == '__main__':
    main()
