#!/usr/bin/env python3
"""A painted battle background in colours of its own (hns636, prototype on
Rock): the user's panorama (any size of the 544 x 176 template's shape) as
the whole picture, in 16 palettes of 15 colours (CTR_ART_PALETTES), each 8x8
tile in the one that suits it - up to 240 colours, so the painting keeps its
shades instead of being fitted to the background's own 15.

  - shrunk to game pixels by area; a game pixel a quarter or more covered by
    the painting's darkest strokes takes their colour (a plain average loses
    thin lines);
  - palettes: the tiles grouped by their colours (k-means on each tile's
    mean and spread), 15 colours fitted to each group (k-means on its
    pixels, in the GBA's 5-bit colours), then each tile moved to the palette
    that fits it best and the palettes fitted again, a few rounds;
  - each colour's reference entry: the nearest of the background's own
    palette (BG palette 2), through which the game's effects reach it;
  - twilight and night versions: the reference entry's own change added
    (c + P_t[r] - P_day[r]); colours whose reference is a cloud or far-hill
    entry follow the sky instead, as battle_bg_sky_times.py has them.

Art files: index = palette * 16 + colour (bg_variants.FULL: the generators
give each tile palette index >> 4), palettes in their PNG palettes (day).
Writes <Tileset>_artpal.json beside the sides art for gen_battle_bg_artpal.py.

usage: import_full_colour_bg.py PANORAMA.png NAME
"""
import json, os, sys
import numpy as np
from PIL import Image
from scipy.cluster.vq import kmeans2
from skimage.color import rgb2lab, lab2rgb

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from battle_bg_sky_times import SKIES, FILES, TIMES, pal, lab, rgb

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..')
ART = os.path.join(ROOT, '3ds_port', 'art')
W, H, NP, NC = 544, 176, 16, 15


def shrink(a):
    L = rgb2lab(a / 255)
    h, w = L.shape[:2]
    dark = L[..., 0] < np.percentile(L[..., 0], 3) + 4
    ys = np.linspace(0, h, H + 1).round().astype(int)
    xs = np.linspace(0, w, W + 1).round().astype(int)
    out = np.zeros((H, W, 3))
    for j in range(H):
        for i in range(W):
            b = L[ys[j]:ys[j + 1], xs[i]:xs[i + 1]].reshape(-1, 3)
            d = dark[ys[j]:ys[j + 1], xs[i]:xs[i + 1]].ravel()
            out[j, i] = b[d].mean(0) if d.mean() >= 0.25 else b.mean(0)
    return out


def q5lab(lab_pts):
    """Lab points to the GBA's 5-bit colours, and back to Lab."""
    rgbs = np.clip(lab2rgb(lab_pts[None])[0] * 255, 0, 255).astype(int) & 0xF8
    return rgbs, rgb2lab(rgbs[None].astype(float) / 255)[0]


def fit(px, rounds=6):
    tiles = px.reshape(H // 8, 8, W // 8, 8, 3).transpose(0, 2, 1, 3, 4).reshape(-1, 64, 3)
    feat = np.concatenate([tiles.mean(1), tiles.std(1)], 1)
    _, group = kmeans2(feat, NP, minit='++', seed=3)
    best = None
    for _ in range(rounds):
        pals = []
        for g in range(NP):
            pts = tiles[group == g].reshape(-1, 3)
            if len(pts) < NC:
                pts = tiles.reshape(-1, 3)[np.random.RandomState(g).choice(len(tiles) * 64, 64)]
            c, _ = kmeans2(pts, NC, minit='++', seed=g)
            rgbs, labs = q5lab(c)
            pals.append((rgbs, labs))
        # each tile to the palette that fits it best
        err = np.zeros((len(tiles), NP))
        for g, (_, labs) in enumerate(pals):
            d = ((tiles[:, :, None, :] - labs[None, None]) ** 2).sum(-1).min(-1)
            err[:, g] = d.sum(1)
        group = err.argmin(1)
        total = err.min(1).sum()
        if best is None or total < best[0]:
            best = (total, pals, group.copy())
    total, pals, group = best
    idx = np.zeros((len(tiles), 64), np.uint8)
    for t in range(len(tiles)):
        labs = pals[group[t]][1]
        idx[t] = 1 + ((tiles[t][:, None] - labs[None]) ** 2).sum(-1).argmin(1)
    full = (group[:, None] * 16 + idx).astype(np.uint8)
    full = full.reshape(H // 8, W // 8, 8, 8).transpose(0, 2, 1, 3).reshape(H, W)
    print(f'mean error (squared Lab) {total / (H * W):.1f}', file=sys.stderr)
    return full, [p[0] for p in pals]


def times(name, pals):
    folder, sky, layer, ylim = SKIES[name]
    D = os.path.join(ROOT, 'graphics', 'battle_environment', folder)
    P = {t: pal(os.path.join(D, f)) for t, f in FILES.items()}
    own = [i for i in range(1, 16) if P['day'][i] != (0, 0, 0)]
    OL = np.array([lab(P['day'][i]) for i in own])
    out = {'day': [], 'twilight': [], 'night': [], 'refs': []}
    for g in range(NP):
        for k in range(16):
            if k == 0:
                for t in ('day', 'twilight', 'night'):
                    out[t].append([0, 0, 0])
                out['refs'].append(0)
                continue
            c = tuple(int(v) for v in pals[g][k - 1])
            cl = lab(c)
            r = own[int(((OL - cl) ** 2).sum(1).argmin())]
            out['day'].append(list(c))
            out['refs'].append(r)
            if r in layer:
                s = lab(P['day'][sky])
                for t, (aL, w, kk) in TIMES.items():
                    st = lab(P[t][sky])
                    Lv = np.clip(st[0] + kk + (cl[0] - s[0]) * aL, 0, 97)
                    out[t].append(list(rgb([Lv, *(st[1:] * (1 - w) + cl[1:] * w)])))
            else:
                for t in ('twilight', 'night'):
                    out[t].append([int(np.clip(c[ch] + P[t][r][ch] - P['day'][r][ch], 0, 248)) & 0xF8 for ch in range(3)])
    return out


def put(path, idx, palette, strip=False):
    im = Image.open(path)
    a = np.array(im).astype(np.uint8)
    if strip:
        # strip column x is the panorama's x + 24; its 512 columns wrap round,
        # the battle screen's own (-24 to 263) taking the overlap
        for x in range(264, 488):
            a[0:32, x] = idx[0:32, x + 24]
        for x in range(-24, 264):
            a[0:32, x % 512] = idx[0:32, x + 24]
    else:
        a[:idx.shape[0], :idx.shape[1]] = idx
    o = Image.fromarray(a, 'P')
    o.putpalette([v for c in palette for v in c])
    o.save(path)


def main():
    src, name = sys.argv[1], sys.argv[2]
    a = np.array(Image.open(src).convert('RGB')).astype(float)
    px = shrink(a)
    idx, pals = fit(px)
    t = times(name, pals)
    palette = [tuple(c) for c in t['day']]
    put(os.path.join(ART, 'sides', name + '_sides.png'), idx[:, 0:288], palette)
    put(os.path.join(ART, 'caught', name + '_caught.png'), idx[:, 256:544], palette)
    put(os.path.join(ART, 'strips', name + '_top.png'), idx, palette, strip=True)
    json.dump(t, open(os.path.join(ART, 'sides', name + '_artpal.json'), 'w'))
    P = np.array(palette, np.uint8)
    for k in ('day', 'twilight', 'night'):
        Image.fromarray(np.array(t[k], np.uint8)[idx]).save(os.path.join(ART, 'caught', f'{name}_full_{k}.png'))


if __name__ == '__main__':
    main()
