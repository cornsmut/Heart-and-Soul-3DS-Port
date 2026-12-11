#!/usr/bin/env python3
"""Clouds and far hills that follow the sky at twilight and night (hns635).

In Rock, Rock Snow and Sand the painted clouds and far hills use colours the
background's twilight and night palettes leave as they are by day (or nearly):
the sky turned gold or navy round bright gray clouds. Here those colours get
twilight and night versions of their own, fitted to the sky:

  - lightness: the sky's at that time, plus the colour's own difference from
    the day sky (times 0.75 at twilight, 0.55 at night), plus a moonlit lift
    at night (12) so clouds and hills stay visible against the dark sky;
  - hue: the sky's at that time, with some of the colour's own kept (45% at
    twilight, 25% at night).

By day they are as before. The 8x8 tiles holding them go to palette row 3
(art indices 16-31): row 3 holds those colours (day/twilight/night each) and
copies of the other row-2 colours those tiles use (which change with the
background's own palettes). Written: the art files' indices and palettes,
and <Tileset>_row3.json beside the sides art for gen_battle_bg_extra.py.

usage: battle_bg_sky_times.py [NAME...]   (default: the three)
"""
import json, os, sys
import numpy as np
from PIL import Image
from skimage.color import rgb2lab, lab2rgb

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..')
ART = os.path.join(ROOT, '3ds_port', 'art')
# name: folder, the sky's entry, the entries to follow the sky, and the
# panorama line they stop at (Sand's 1 and 2 are the sea's foam below it).
SKIES = {
    'RockModern': ('rock_modern', 11, [13, 14], 999),
    'RockSnowModern': ('rock_snow_modern', 11, [1, 13, 14], 999),
    'SandModern': ('sand_modern', 5, [1, 2], 72),
}
# lightness kept, own hue kept, lift
TIMES = {'twilight': (0.75, 0.45, 0), 'night': (0.55, 0.25, 12)}
FILES = {'day': 'palette.pal', 'twilight': 'palette_morning.pal', 'night': 'palette_night.pal'}


def pal(f):
    L = open(f).read().split('\n')
    return [tuple(int(v) & 0xF8 for v in L[3 + i].split()) for i in range(16)]


def lab(c):
    return rgb2lab(np.asarray(c, float)[None, None] / 255)[0, 0]


def rgb(l):
    return tuple(int(v) & 0xF8 for v in np.clip(lab2rgb(np.asarray(l)[None, None])[0, 0] * 255, 0, 255))


def follow(P, sky, i):
    c, s = lab(P['day'][i]), lab(P['day'][sky])
    out = {'day': P['day'][i]}
    for t, (aL, w, k) in TIMES.items():
        st = lab(P[t][sky])
        L = np.clip(st[0] + k + (c[0] - s[0]) * aL, 0, 97)
        out[t] = rgb([L, *(st[1:] * (1 - w) + c[1:] * w)])
    return out


def art_files(name):
    return [(os.path.join(ART, 'sides', name + '_sides.png'), None),
            (os.path.join(ART, 'caught', name + '_caught.png'), None),
            (os.path.join(ART, 'strips', name + '_top.png'), 32)]


def main():
    for name in sys.argv[1:] or list(SKIES):
        folder, sky, layer, ylim = SKIES[name]
        D = os.path.join(ROOT, 'graphics', 'battle_environment', folder)
        P = {t: pal(os.path.join(D, f)) for t, f in FILES.items()}
        arrays, masks = [], []
        for path, rows in art_files(name):
            a = np.array(Image.open(path)).astype(np.uint8)
            assert a.max() < 16, f'{path} already has row-3 art'
            h = (rows or a.shape[0]) // 8 * 8
            w = a.shape[1] // 8 * 8
            m = np.zeros(a.shape, bool)
            yy = np.arange(h)[:, None]
            hit = (np.isin(a[:h, :w], layer) & (yy < ylim)).reshape(h // 8, 8, w // 8, 8).any((1, 3))
            m[:h, :w] = np.repeat(np.repeat(hit, 8, 0), 8, 1)
            arrays.append(a)
            masks.append(m)
        used = sorted(set().union(*[set(np.unique(a[m]).tolist()) for a, m in zip(arrays, masks)]) - {0})
        assert len(used) <= 15, (name, used)
        slot = {i: k + 1 for k, i in enumerate(used)}
        row3 = []
        for i in used:
            row3.append({'follow': i, **{t: list(v) for t, v in follow(P, sky, i).items()}} if i in layer
                        else {'copy': i})
        for (path, rows), a, m in zip(art_files(name), arrays, masks):
            im = Image.open(path)
            p = im.getpalette()[:48]
            a2 = a.copy()
            for i, k in slot.items():
                a2[m & (a == i)] = 16 + k
            pal32 = p + [0, 0, 0]
            for e in row3:
                pal32 += list(e['day']) if 'day' in e else list(P['day'][e['copy']])
            pal32 += [0, 0, 0] * (16 - 1 - len(row3))
            o = Image.fromarray(a2, 'P')
            o.putpalette(pal32 + [0] * (768 - len(pal32)))
            o.save(path)
        json.dump({'row3': row3}, open(os.path.join(ART, 'sides', name + '_row3.json'), 'w'), indent=1)
        print(f'{name}: row 3 = ' + ', '.join(f"{e['follow']} follows the sky" if 'follow' in e else f"copy of {e['copy']}" for e in row3)
              + f'; tiles {sum(int(m.sum()) // 64 for m in masks)}', file=sys.stderr)


if __name__ == '__main__':
    main()
