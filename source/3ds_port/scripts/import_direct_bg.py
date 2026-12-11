#!/usr/bin/env python3
"""Painted battle backgrounds with no limit on colours (hns637).

Until hns637 the painted art went through the GBA's tiles and palettes: each
8 x 8 tile in one palette of 15 colours, 16 palettes (240 colours at most,
import_full_colour_all.py). Here every game pixel keeps the painting's own
colour (the GBA's 5 bits a channel, as the 3DS's atlas holds them).

For each background, its pictures - day, and twilight and night where its
palettes change with the time of day - go to art/direct/<Tileset>.bin, which
the build copies to romfs:/battle/bg/ and the console reads when a battle
starts (3ds_video.c, CtrVideo_SetBattleDirectArt):

  'HBG2', u16 cells (68 x 22, the 544 x 176 panorama's), u16 pictures (1 or 3)
  per picture: u16 colors[cells][64]   GBA BGR555 | 0x8000, by row
               u8  refs[cells][32]     each pixel's reference entry of row 2
                                       (two a byte, low nibble first), through
                                       which the game's palette effects reach it

The renderer still draws the art through the map the generators make
(gen_battle_bg_sides.py, import_battle_bg_caught.py,
gen_battle_bg_tops_painted.py) - their slides, mirrors and margins as before
- but each art tile is a code naming the panorama's cell it shows, not
colours: the art files written here hold the codes. A cell's code is in its
two lowest rows (the strip's top rows, repeated from its row 6 by the
generators, keep it): row 7 starts with 1 and ends with 2, row 6 starts with
3 and ends with 4, the cell's number in row 6's pixels 1-4 (4 bits each); the
rest 0. A flipped tile is known by where the 1 is.

Twilight and night: the user's own paintings where there are (Rock, Tall
Grass, Long Grass: bg_variants.TIME_ART; Sand's night), otherwise worked out
per pixel as import_full_colour_all.py does (pixel_times).

usage: import_direct_bg.py EXPORTDIR [NAME...]
"""
import json, os, struct, sys
import numpy as np
from PIL import Image
from skimage.color import rgb2lab, lab2rgb

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bg_variants as V
import import_full_colour_all as M
import import_full_colour_bg as F

ROOT = M.ROOT
ART = M.ART
OUT = os.path.join(ART, 'direct')
H, W = 176, 544
CY, CX = H // 8, W // 8
BASES = [n for n in M.NAMES if n not in V.TIME_ART]
GRAY = [v for i in range(16) for v in (i * 17,) * 3]


def gba5(lab_img):
    """Lab -> the GBA's 5 bits a channel (nearest)."""
    rgb = np.clip(lab2rgb(lab_img) * 255, 0, 255)
    return np.clip(np.round(rgb * 31 / 255), 0, 31).astype(np.uint16)


def picture(lab_img, ref, own):
    c5 = gba5(lab_img)
    word = c5[..., 0] | c5[..., 1] << 5 | c5[..., 2] << 10 | 0x8000
    colors = word.reshape(CY, 8, CX, 8).transpose(0, 2, 1, 3).reshape(-1, 64)
    r = np.clip(ref, 0, 15).astype(np.uint8).reshape(CY, 8, CX, 8).transpose(0, 2, 1, 3).reshape(-1, 64)
    refs = r[:, 0::2] | r[:, 1::2] << 4
    # The palette the picture goes with is not stored (it is the ROM's: a
    # release holds none of it); battle_bg.c hands the renderer the game's own
    # (ctr_battle_bg_direct.h).
    return colors.astype('<u2').tobytes() + refs.astype(np.uint8).tobytes(), c5


def codes():
    """The code image: each cell's number in its two lowest rows."""
    a = np.zeros((H, W), np.uint8)
    for cy in range(CY):
        for cx in range(CX):
            n = cy * CX + cx
            y, x = cy * 8, cx * 8
            a[y + 7, x] = 1
            a[y + 7, x + 7] = 2
            a[y + 6, x] = 3
            a[y + 6, x + 7] = 4
            for k in range(4):
                a[y + 6, x + 1 + k] = (n >> (4 * k)) & 15
                a[y + 7, x + 1 + k] = (n >> (4 * k)) & 15
    return a


def put_codes(name, code):
    for path, part in ((os.path.join(ART, 'sides', name + '_sides.png'), code[:, 0:288]),
                       (os.path.join(ART, 'caught', name + '_caught.png'), code[:, 256:544])):
        o = Image.fromarray(np.ascontiguousarray(part), 'P')
        o.putpalette(GRAY + [0] * (768 - len(GRAY)))
        o.save(path)
    path = os.path.join(ART, 'strips', name + '_top.png')
    a = np.zeros((144, 512), np.uint8)
    for x in range(-24, 488):
        a[0:32, x % 512] = code[0:32, x + 24]
    o = Image.fromarray(a, 'P')
    o.putpalette(GRAY + [0] * (768 - len(GRAY)))
    o.save(path)
    for f in ('_artpal.json', '_row3.json'):
        p = os.path.join(ART, 'sides', name + f)
        if os.path.exists(p):
            os.remove(p)


def times_of(name, exp):
    """[(lab, ref, own)] for day, twilight, night - or day alone."""
    px = M.panorama(name, exp)
    tm, ref, P, sky, nf = M.pixel_times(name, px)
    for k in ('twilight', 'night'):
        o = os.path.join(ART, 'caught', f'{name}_{k}_override.png')
        if os.path.exists(o):
            im = Image.open(o).convert('RGB')
            tm[k] = rgb2lab(np.array(im).astype(float) / 255) if im.size == (W, H) else F.shrink(np.array(im).astype(float))
            print(f'{name}: {k} from {os.path.basename(o)}', file=sys.stderr)
    out = [(px, ref, P['day'])]
    own = {t: P[t] for t in ('twilight', 'night')}
    variants = {t: v for v, (b, t) in V.TIME_ART.items() if b == name}
    if not variants and own['twilight'] == P['day'] and own['night'] == P['day']:
        return out
    for t in ('twilight', 'night'):
        if t in variants:
            vpx = M.panorama(variants[t], exp)
            _, vref, vP, _, _ = M.pixel_times(variants[t], vpx)
            out.append((vpx, vref, vP['day']))
        else:
            out.append((tm[t], ref, own[t]))
    return out


def header():
    """src/data/ctr_battle_bg_direct.h: the backgrounds with pictures, by the
    key the generated tables find their art by (battle_bg.c, CtrDirectArt)."""
    import glob
    rows = []
    for f in sorted(glob.glob(os.path.join(OUT, '*.bin'))):
        name = os.path.basename(f)[:-4]
        # The palettes each picture goes with (day, twilight, night): the
        # game's own, by symbol (src/data/graphics/battle_environment.h).
        if name in V.VARIANTS:
            pals = [V.VARIANTS[name][1]] * 3
        else:
            base = 'gBattleEnvironmentPalette_' + name
            have = open(os.path.join(ROOT, 'src', 'data', 'graphics', 'battle_environment.h')).read()
            pals = [base] + [base + s if f'{base}{s}[]' in have else base for s in ('Morning', 'Night')]
        rows.append(f'    {{(const void *){V.key(name)}, "{name}", {{{", ".join(pals)}}}}},')
    lines = ['/* Generated by 3ds_port/scripts/import_direct_bg.py. Do not edit. */',
             'static const struct CtrBattleBgDirect sCtrBattleBgDirect[] = {'] + (rows or ['    {NULL, NULL, {NULL, NULL, NULL}},']) + ['};']
    open(os.path.join(ROOT, 'src', 'data', 'ctr_battle_bg_direct.h'), 'w').write('\n'.join(lines) + '\n')


def main():
    exp = M.EXP = sys.argv[1]
    os.makedirs(OUT, exist_ok=True)
    code = codes()
    for name in sys.argv[2:] or BASES:
        pics = times_of(name, exp)
        blob = b'HBG2' + struct.pack('<HH', CY * CX, len(pics))
        labels = ('day', 'twilight', 'night')
        for k, (lab, ref, own) in enumerate(pics):
            data, c5 = picture(lab, ref, own)
            blob += data
            Image.fromarray((c5 * 255 // 31).astype(np.uint8)).save(
                os.path.join(ART, 'caught', f'{name}_direct_{labels[k]}.png'))
        open(os.path.join(OUT, name + '.bin'), 'wb').write(blob)
        put_codes(name, code)
        print(f'{name}: {len(pics)} picture(s), {len(blob)} bytes', file=sys.stderr)
    header()
    # The time variants' own art files: their pictures are their background's now.
    for v in V.TIME_ART:
        for p in (os.path.join(ART, 'sides', v + '_sides.png'), os.path.join(ART, 'caught', v + '_caught.png'),
                  os.path.join(ART, 'strips', v + '_top.png'), os.path.join(ART, 'sides', v + '_artpal.json')):
            if os.path.exists(p):
                os.remove(p)


if __name__ == '__main__':
    main()
