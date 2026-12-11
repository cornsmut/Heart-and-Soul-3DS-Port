#!/usr/bin/env python3
"""Every painted battle background in colours of its own (hns637; Rock's
prototype was hns636, import_full_colour_bg.py): the user's paintings, not
fitted to the background's 15 colours, in 16 palettes of 15 (up to 240).

Where a background's painting comes from:
  - a panorama of the 544 x 176 template (the caves: <Tileset>_mj_source.png,
    Rock: <Tileset>_mj_full_source.png in art/caught): shrunk to game pixels
    as import_full_colour_bg.py does;
  - otherwise the pieces it was imported from: the battle screen from
    art/sides/<Tileset>_sides_source.png (its lines under the picture from
    <Tileset>_below_source.png where there is one), the caught screen from
    art/caught/<Tileset>_caught_source.png - each placed by
    import_battle_bg_full.locate, which finds the GBA's picture in it - into
    the same 544 x 176 panorama (the battle screen columns 0-287, the caught
    screen 256-543). The picture is the painting's own redrawing of it: a
    release holds none of the ROM's art.

Twilight and night: each colour's reference entry's change between the
background's palettes added to it; clouds and far hills (colours whose
reference entry barely changes, used where the sky is) follow the sky as
battle_bg_sky_times.py has them. Backgrounds with no time palettes (caves,
Volcano, Snow Cave) keep their day colours.

usage: import_full_colour_all.py EXPORTDIR [NAME...]
  EXPORTDIR: export_battle_bg_strips.py's (the GBA pictures, for locating)
"""
import json, os, re, sys
import numpy as np
from PIL import Image
from skimage.color import rgb2lab, lab2rgb

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bg_variants as V
import import_battle_bg_full as I
import import_full_colour_bg as F
from battle_bg_sky_times import SKIES, TIMES, lab, rgb

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..')
ART = os.path.join(ROOT, '3ds_port', 'art')
NAMES = ['CaveModern', 'GrayCaveModern', 'CaveWaterModern', 'GrayCaveWaterModern', 'RockModern',
         'RockSnowModern', 'SandModern', 'PondWaterModern', 'WaterModern', 'TallGrassModern',
         'LongGrassModern', 'MountainSnowModern', 'SnowCaveModern', 'VolcanoModern',
         'RockModernTwilight', 'RockModernNight', 'TallGrassModernTwilight', 'TallGrassModernNight',
         'LongGrassModernTwilight', 'LongGrassModernNight']


def folder(name):
    return os.path.join(ROOT, 'graphics', 'battle_environment',
                        re.sub(r'(?<!^)(?=[A-Z])', '_', V.base(name)).lower())


def pal(f):
    L = open(f).read().split('\n')
    return [tuple(int(v) & 0xF8 for v in L[3 + i].split()) for i in range(16)]


def palettes(name):
    D = folder(name)
    day = pal(os.path.join(D, V.VARIANTS[name][2] if name in V.VARIANTS else 'palette.pal'))
    out = {'day': day}
    for t, f in (('twilight', 'palette_morning.pal'), ('night', 'palette_night.pal')):
        p = os.path.join(D, f)
        out[t] = pal(p) if os.path.exists(p) and name not in V.VARIANTS else day
    return out


# Backgrounds shown with another's painting (the user's choice): Tall Grass
# with Long Grass's. Their own palettes still give the times of day.
# (hns637: Tall Grass has its own painting now - it was Long Grass's)
PAINTING = {}


def panorama(name, exp):
    """The painting as 176 x 544 Lab, game pixels."""
    if name in PAINTING:
        print(f'{name}: painted as {PAINTING[name]}', file=sys.stderr)
        return panorama(PAINTING[name], exp)
    for f in (f'{name}_mj_full_source.png', f'{name}_mj_source.png'):
        p = os.path.join(ART, 'caught', f)
        if os.path.exists(p):
            print(f'{name}: from {f}', file=sys.stderr)
            return F.shrink(np.array(Image.open(p).convert('RGB')).astype(float))
    base = Image.open(os.path.join(exp, V.base(name) + '.png'))
    ref2 = base.copy()
    ref2.paste(base.crop((256, 0, 496, base.height)), (0, 0))
    rgbs = np.zeros((176, 544, 3), float)

    def screen(path, ref, lines):
        src, ox, oy, e = I.locate(Image.open(path).convert('RGB'), ref)
        a = np.asarray(src, float)
        out = np.zeros((176, 288, 3))
        for y in lines:
            sy = min(max(oy + y - 32, 0), src.height - 1)
            for x in range(288):
                out[y, x] = a[sy, min(max(ox + x - 24, 0), src.width - 1)]
        print(f'{name}: {os.path.basename(path)} picture at {ox}, {oy} (match {e:.1f})', file=sys.stderr)
        return out

    sides = os.path.join(ART, 'sides', f'{name}_sides_source.png')
    below = os.path.join(ART, 'sides', f'{name}_below_source.png')
    b = screen(sides, base, range(144 if os.path.exists(below) else 176))
    if os.path.exists(below):
        b[144:] = screen(below, base, range(144, 176))[144:]
    c = screen(os.path.join(ART, 'caught', f'{name}_caught_source.png'), ref2, range(176))
    rgbs[:, :272] = b[:, :272]
    rgbs[:, 272:] = c[:, 16:]
    return rgb2lab(rgbs / 255)


def pixel_times(name, px):
    """Each pixel's twilight and night colour (Lab), and its reference entry.

    Reference: the nearest of the background's own colours by day; among
    several alike by day (Pond's sky and water blues, which part at night)
    the one the GBA's picture uses most on that line. Twilight and night: the
    reference's own change added; clouds and far hills (a reference that
    barely changes, on lines where the sky is) follow the sky instead."""
    P = palettes(name)
    own = [i for i in range(1, 16) if P['day'][i] != (0, 0, 0)]
    OL = np.array([lab(P['day'][i]) for i in own])
    timed = P['night'] != P['day']
    base = np.array(Image.open(os.path.join(EXP, V.base(name) + '.png'))).astype(int) & 15
    pic = np.concatenate([base[32:144, 0:240], base[32:144, 256:496]], 1)
    # each entry's use per line, lines 32-143, spread over 12 lines either side
    use = np.zeros((176, 16))
    for i in own:
        row = (pic == i).sum(1).astype(float)
        use[32:144, i] = np.convolve(row, np.ones(25), 'same')
    use[:32] = use[32]
    use[144:] = use[143]
    flat = px.reshape(-1, 3)
    d = ((flat[:, None] - OL[None]) ** 2).sum(-1)
    alike = d <= d.min(1, keepdims=True) + 6 ** 2
    yy = np.repeat(np.arange(176), 544)
    score = np.where(alike, use[yy][:, own] + 1e-3 - d * 1e-6, -1)
    ref = np.array(own)[score.argmax(1)].reshape(176, 544)
    # Entries alike to each other by day in bands of one colour (the sky's
    # bands): a pixel among them takes its line's most common one, so a
    # slightly different column of the painting does not pick another
    # band (it showed as a bar at twilight and night).
    for i in own:
        group = [j for j in own if np.linalg.norm(lab(P['day'][j]) - lab(P['day'][i])) < 6]
        if len(group) < 2 or i != min(group):
            continue
        for y in range(176):
            row = ref[y]
            m = np.isin(row, group)
            if m.sum() > 8:
                v, n = np.unique(row[m], return_counts=True)
                row[m] = v[n.argmax()]
    out = {'twilight': px.copy(), 'night': px.copy()}
    if not timed:
        return out, ref, P, None, 0
    change = {i: np.linalg.norm(lab(P['night'][i]) - lab(P['day'][i])) for i in own}
    if name in SKIES:
        sky, layer = SKIES[name][1], set(SKIES[name][2])
        follow = np.isin(ref, list(layer))
    else:
        blues = [i for i in own if lab(P['day'][i])[0] > 55 and lab(P['day'][i])[2] < -5]
        sky = max(blues or own, key=lambda i: change[i])
        # above the sky's lowest pixel in each column (clouds in it, not the
        # snow or hills it meets)
        # (the sky's bands: the blues that change about as much as it does)
        issky = np.isin(ref, [i for i in (blues or [sky]) if change[i] > 0.6 * change[sky]])
        low = np.where(issky.any(0), 175 - np.argmax(issky[::-1], 0), -1)
        above = np.arange(176)[:, None] <= low[None, :]
        small = np.vectorize(lambda r: change[r] < 0.5 * change[sky])(ref)
        # light colours in the sky are clouds even where the entry they are
        # nearest is the snow's, which the game keeps bright at night
        light = (px[..., 0] > 78) & (np.hypot(px[..., 1], px[..., 2]) < 14) & (ref != sky)
        follow = (small | light) & above
    for t in ('twilight', 'night'):
        shift = {i: lab(P[t][i]) - lab(P['day'][i]) for i in own}
        o = px + np.stack([np.vectorize(lambda r: shift[r][c])(ref) for c in range(3)], -1)
        s, st = lab(P['day'][sky]), lab(P[t][sky])
        aL, w, kk = TIMES[t]
        f = np.empty_like(px)
        f[..., 0] = np.clip(st[0] + kk + (px[..., 0] - s[0]) * aL, 0, 97)
        f[..., 1:] = st[1:] * (1 - w) + px[..., 1:] * w
        out[t] = np.where(follow[..., None], f, o)
    return out, ref, P, sky, int(follow.sum())


def fit_times(px, tw, ni, rounds=6, wt=0.7, wn=0.7):
    """F.fit with each colour's twilight and night versions fitted along: the
    tiles grouped and the palettes made in day + twilight + night (the latter
    two weighted 0.7), so colours alike by day that part later stay apart."""
    from scipy.cluster.vq import kmeans2
    H, W, NP, NC = F.H, F.W, F.NP, F.NC
    X = np.concatenate([px, tw * wt, ni * wn], -1)
    tiles = X.reshape(H // 8, 8, W // 8, 8, 9).transpose(0, 2, 1, 3, 4).reshape(-1, 64, 9)
    feat = np.concatenate([tiles.mean(1), tiles.std(1)], 1)
    _, group = kmeans2(feat, NP, minit='++', seed=3)
    best = None
    for _ in range(rounds):
        pals = []
        for g in range(NP):
            pts = tiles[group == g].reshape(-1, 9)
            if len(pts) < NC:
                pts = tiles.reshape(-1, 9)[np.random.RandomState(g).choice(len(tiles) * 64, 64)]
            c, _ = kmeans2(pts, NC, minit='++', seed=g)
            pals.append(c)
        err = np.zeros((len(tiles), NP))
        for g, c in enumerate(pals):
            err[:, g] = ((tiles[:, :, None, :] - c[None, None]) ** 2).sum(-1).min(-1).sum(1)
        group = err.argmin(1)
        total = err.min(1).sum()
        if best is None or total < best[0]:
            best = (total, pals, group.copy())
    total, pals, group = best
    idx = np.zeros((len(tiles), 64), np.uint8)
    for t_ in range(len(tiles)):
        idx[t_] = 1 + ((tiles[t_][:, None] - pals[group[t_]][None]) ** 2).sum(-1).argmin(1)
    full = (group[:, None] * 16 + idx).astype(np.uint8)
    full = full.reshape(H // 8, W // 8, 8, 8).transpose(0, 2, 1, 3).reshape(H, W)
    print(f'mean error (squared, day+times) {total / (H * W):.1f}', file=sys.stderr)
    cols = {}
    for k, sl, wgt in (('day', slice(0, 3), 1), ('twilight', slice(3, 6), wt), ('night', slice(6, 9), wn)):
        cols[k] = [np.clip(lab2rgb((c[:, sl] / wgt)[None])[0] * 255, 0, 255).astype(int) & 0xF8 for c in pals]
    return full, cols


def times(name, idx, cols, ref, P):
    """The art's palettes (day, twilight, night) and each colour's reference
    entry: the one most of its pixels have."""
    out = {'day': [], 'twilight': [], 'night': [], 'refs': [],
           'palettes': {t: [list(c) for c in P[t]] for t in P}}
    for g in range(16):
        for k in range(16):
            if k == 0:
                for t in ('day', 'twilight', 'night'):
                    out[t].append([0, 0, 0])
                out['refs'].append(0)
                continue
            m = idx == g * 16 + k
            r = int(np.bincount(ref[m]).argmax()) if m.any() else 1
            for t in ('day', 'twilight', 'night'):
                out[t].append([int(v) for v in cols[t][g][k - 1]])
            out['refs'].append(r)
    return out


def flatten(px, near=3.5, top=48, rows=None):
    """A painting's flat areas kept flat (hns637): its faint texture and
    the generator's noise, shrunk, gave colours a hair apart that the 8 x 8
    tiles' palettes then split into blotches and bars. Each pixel within
    `near` (Lab) of one of the painting's most common colours takes the most
    common of those."""
    q = (np.clip(lab2rgb(px) * 255, 0, 255).astype(int) & 0xF8)
    key = q[..., 0] << 16 | q[..., 1] << 8 | q[..., 2]
    v, n = np.unique(key, return_counts=True)
    common = v[np.argsort(-n)[:top]]
    C = rgb2lab(np.stack([(common >> 16) & 255, (common >> 8) & 255, common & 255], -1)[None] / 255)[0]
    out = px.copy()
    flat = px.reshape(-1, 3)
    d = ((flat[:, None] - C[None]) ** 2).sum(-1)
    ok = d < near ** 2
    first = np.where(ok.any(1), ok.argmax(1), -1)
    if rows is not None:
        # only the sky's lines (its flat bands): the painting's ground keeps
        # its texture
        first = first.reshape(px.shape[:2])
        first[rows:] = -1
        first = first.ravel()
    o = out.reshape(-1, 3)
    o[first >= 0] = C[first[first >= 0]]
    print(f'flattened {int((first >= 0).mean() * 100)}% of pixels to {top} common colours', file=sys.stderr)
    return out


def main():
    global EXP
    exp = EXP = sys.argv[1]
    for name in sys.argv[2:] or NAMES:
        px = panorama(name, exp)
        # only where it was needed: elsewhere it made broad blotches of its own
        # (hns637: the grass's pictures are hns633's, taken as they are)
        if 'GrassModern' in name:
            pass
        # the grass paintings' sky bands, a hair uneven in the paintings,
        # split by the tiles' palettes into streaks: kept flat
        elif 'GrassModern' in name:
            px = flatten(px, near=6, rows=48 if 'Twilight' in name else 64)
        tm, ref, P, sky, nf = pixel_times(name, px)
        # The user's own picture of a time of day (the game's 544 x 176
        # panorama), taken pixel for pixel in place of the worked-out one.
        for k in ('twilight', 'night'):
            o = os.path.join(ART, 'caught', f'{name}_{k}_override.png')
            if os.path.exists(o):
                im = Image.open(o).convert('RGB')
                if im.size == (544, 176):
                    tm[k] = rgb2lab(np.array(im).astype(float) / 255)
                else:
                    tm[k] = F.shrink(np.array(im).astype(float))
                print(f'{name}: {k} from {os.path.basename(o)} ({im.size[0]} x {im.size[1]})', file=sys.stderr)
        # A time the user painted is matched closely (weighted 2.5): its
        # flat colours kept flat, not averaged with the day's texture.
        wts = {k: 2.5 if os.path.exists(os.path.join(ART, 'caught', f'{name}_{k}_override.png')) else 0.7
               for k in ('twilight', 'night')}
        idx, cols = fit_times(px, tm['twilight'], tm['night'], wt=wts['twilight'], wn=wts['night'])
        # A time the user painted: each colour's version is the colour of
        # theirs that most of its pixels have (their flat colours, exactly).
        for k in ('twilight', 'night'):
            o = os.path.join(ART, 'caught', f'{name}_{k}_override.png')
            if not os.path.exists(o):
                continue
            ovim = Image.open(o).convert('RGB')
            if ovim.size != (544, 176) or len(set(ovim.getdata())) > 64:
                continue
            ov = np.array(ovim).astype(int) & 0xF8
            code = (ov[..., 0] << 16) | (ov[..., 1] << 8) | ov[..., 2]
            for g in range(16):
                for kk in range(1, 16):
                    m = idx == g * 16 + kk
                    if m.any():
                        v, n = np.unique(code[m], return_counts=True)
                        c = int(v[n.argmax()])
                        cols[k][g][kk - 1] = np.array([c >> 16, (c >> 8) & 255, c & 255])
        t = times(name, idx, cols, ref, P)
        print(f'{name}: sky entry {sky}, {nf} pixels follow it', file=sys.stderr)
        palette = [tuple(c) for c in t['day']]
        F.put(os.path.join(ART, 'sides', name + '_sides.png'), idx[:, 0:288], palette)
        F.put(os.path.join(ART, 'caught', name + '_caught.png'), idx[:, 256:544], palette)
        F.put(os.path.join(ART, 'strips', name + '_top.png'), idx, palette, strip=True)
        json.dump(t, open(os.path.join(ART, 'sides', name + '_artpal.json'), 'w'))
        for f in ('_row3.json',):
            p = os.path.join(ART, 'sides', name + f)
            if os.path.exists(p):
                os.remove(p)
        for k in ('day', 'twilight', 'night'):
            Image.fromarray(np.array(t[k], np.uint8)[idx]).save(os.path.join(ART, 'caught', f'{name}_full_{k}.png'))


if __name__ == '__main__':
    main()
