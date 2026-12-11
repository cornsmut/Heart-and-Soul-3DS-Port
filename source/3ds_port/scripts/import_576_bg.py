#!/usr/bin/env python3
"""The painted battle backgrounds, 576 x 176 layout (hns638).

Input: 3ds_port/art/HnS_painted_backgrounds_576x176.zip, read as it is (never
unzipped): one PNG per background and time of day, full colour.

  battle screen  = columns 0-287,  the GBA battle picture (tilemap x 0-239,
                   rows 0-111) at x 24-263, y 32-143
  caught screen  = columns 288-575, the GBA caught picture (tilemap x 256-495)
                   at x 312-551, y 32-143

The PNGs hold the ROM's own pictures in those two boxes. Nothing of them is
shipped: the release's romfs gets only the painted surroundings, the boxes
blanked (`--bins`, run by the build); the console puts the ROM's pictures in
them from the player's ROM once, after it has made the game's data
(battle_bg.c, CtrBattleBg_BuildFinished), and the battles read the finished
pictures from the SD card (sdmc:/3ds/hns3ds/battle_bg.bin).

Faded boxes (hns640): the user's fade paintings
(art/HnS_painted_backgrounds_fade_576x176.zip, <Name>[_morning|_night]_fade_
576x176.png) run the painting over the box's edges. The console blends them
over the ROM's picture in a band 16 pixels wide inside each box, alpha by
distance from the box's edge (BAND, a half cosine: the painting at the edge,
the ROM's picture alone from 16 pixels in). Those band pixels' colours are
the painting's and are kept; the rest of the box stays blank.

romfs:/battle/bg/<Tileset>.bin ('HBG4'; 'HBG3' is the same with no band):
  u16 cells (72 x 22 = 1584: the 576 x 176 picture's 8 x 8 cells), u16 pictures
  (3: day, twilight, night; 1 for the caves, Volcano and Snow Cave)
  per picture: s8  delta[16][3]   the boxes' colours: the game's palette for
                                  that time plus this (5-bit steps), so the
                                  colour table the paintings give - not a
                                  copy of the ROM's palette (zero today: the
                                  paintings' boxes are the ROM's colours)
               u16 colors[cells][64]  GBA BGR555 | 0x8000 by row; 0 in the boxes
                                      but for their band (HBG4)
               u8  refs[cells][32]    each pixel's reference entry of BG
                                      palette 2 (two a byte, low nibble first)

The art files (sides, caught, strip: `--codes`) hold codes, not colours: each
8 x 8 tile names the picture's cell it shows (import_direct_bg.py, hns637;
DirectDecode in 3ds_video.c), so the generators' maps, slides and mirrors
work as before.

romfs:/battle/bg/<Tileset>.bin ('HBG8', hns693; `--bins8`, the build): the
user's finished pictures whole, boxes included, in their own 8-bit colours:
  u16 width (576), u16 height (176), u16 pictures, u16 0
  per picture: u8 rgb[height][width][3]   by row, as the PNG
               u8 refs[height * width / 2] each pixel's reference entry of BG
                                           palette 2, by row, two a byte, low
                                           nibble first
The console no longer finishes them (no battle_bg.bin): a battle reads them.

usage: import_576_bg.py --bins8 ZIP OUTDIR    (the build since hns693: HBG8)
       import_576_bg.py --bins ZIP OUTDIR     (before: a *_fade_* zip makes HBG4)
       import_576_bg.py --codes                (art files and the header; once)
"""
import io, os, re, struct, sys, zipfile
import numpy as np
from PIL import Image
from skimage.color import rgb2lab

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bg_variants as V

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..')
ART = os.path.join(ROOT, '3ds_port', 'art')
W, H = 576, 176
CY, CX = H // 8, W // 8
# The two boxes the ROM's pictures go in: (x0, x1), rows 32-143.
BOXES = ((24, 264), (312, 552))
NAMES = ['RockModern', 'SandModern', 'RockSnowModern', 'MountainSnowModern', 'TallGrassModern',
         'LongGrassModern', 'PondWaterModern', 'WaterModern', 'VolcanoModern', 'SnowCaveModern',
         'CaveModern', 'GrayCaveModern', 'CaveWaterModern', 'GrayCaveWaterModern']
TIMED = NAMES[:8]
GRAY = {'GrayCaveModern': 'cave_modern', 'GrayCaveWaterModern': 'cave_water_modern'}
PAL_FILES = {'day': 'palette.pal', 'twilight': 'palette_morning.pal', 'night': 'palette_night.pal'}


def folder(name):
    return os.path.join(ROOT, 'graphics', 'battle_environment',
                        GRAY.get(name, re.sub(r'(?<!^)(?=[A-Z])', '_', name).lower()))


def palette(name, time):
    """The game's palette (row 2) a picture goes with, in 8 bits a channel."""
    f = os.path.join(folder(name), 'gray_cave.pal' if name in GRAY else PAL_FILES[time])
    if not os.path.exists(f):
        f = os.path.join(folder(name), 'palette.pal')
    L = open(f).read().split('\n')
    return np.array([[int(v) & 0xF8 for v in L[3 + i].split()] for i in range(16)], int)


# The band's alpha by distance from the box's edge, 0-255 (battle_bg.c's
# sCtrBgfBand is the same table).
BAND = [254, 250, 240, 226, 208, 188, 165, 140, 115, 90, 67, 47, 29, 15, 5, 1]


def band_alpha():
    """Each pixel's alpha in the boxes' band (0 elsewhere in the boxes)."""
    a = np.zeros((H, W), np.int32)
    for x0, x1 in BOXES:
        for y in range(32, 144):
            for x in range(x0, x1):
                d = min(x - x0, x1 - 1 - x, y - 32, 143 - y)
                if d < len(BAND):
                    a[y, x] = BAND[d]
    return a


def fade_files(name):
    """The fade paintings' names in their zip."""
    day = 'LongGrassModern_day_fade_576x176.png' if name == 'LongGrassModern' else f'{name}_fade_576x176.png'
    if name not in TIMED:
        return [('day', day)]
    return [('day', day), ('twilight', f'{name}_morning_fade_576x176.png'),
            ('night', f'{name}_night_fade_576x176.png')]


def files(name):
    day = 'LongGrassModern_day_seamfixed_576x176.png' if name == 'LongGrassModern' else f'{name}_seamfixed_576x176.png'
    if name not in TIMED:
        return [('day', day)]
    return [('day', day), ('twilight', f'{name}_morning_seamfixed_576x176.png'),
            ('night', f'{name}_night_seamfixed_576x176.png')]


def box_mask():
    m = np.zeros((H, W), bool)
    for x0, x1 in BOXES:
        m[32:144, x0:x1] = True
    return m


def picture(rgb, pal, mask, band=None):
    """One picture's bytes: the boxes' colour table, the surroundings' colours
    (the boxes blanked) and each pixel's reference entry."""
    # The GBA's 5 bits as the game's palettes give them in 8 (value & 0xF8:
    # 248 is 31): the nearest step of 8.
    c5 = np.clip(np.round(rgb.astype(float) / 8), 0, 31).astype(np.int32)
    # The boxes: the painting's colour for each of the game's entries there
    # (the ROM's picture's index under each pixel is not known here: the
    # colour the box shows for the palette entry nearest it), as a change
    # from the game's palette. Measured, not stored: the box itself.
    pal5 = pal >> 3
    delta = np.zeros((16, 3), np.int8)
    box = c5[mask]
    if len(box):
        d = ((box[:, None, :] - pal5[None, 1:]) ** 2).sum(-1)
        near = 1 + d.argmin(1)
        for e in range(1, 16):
            sel = box[near == e]
            if len(sel):
                v, n = np.unique(sel, axis=0, return_counts=True)
                delta[e] = np.clip(v[n.argmax()] - pal5[e], -31, 31)
    # Each surrounding pixel's reference entry: the nearest of the palette's
    # own colours (Lab), through which the game's palette effects reach it.
    own = [i for i in range(1, 16) if tuple(pal[i]) != (0, 0, 0)] or list(range(1, 16))
    OL = rgb2lab(pal[own][None].astype(float) / 255)[0]
    L = rgb2lab(rgb.astype(float) / 255).reshape(-1, 3)
    ref = np.array(own)[((L[:, None, :] - OL[None]) ** 2).sum(-1).argmin(1)].reshape(H, W)
    word = (c5[..., 0] | c5[..., 1] << 5 | c5[..., 2] << 10 | 0x8000).astype(np.uint16)
    # The boxes are the ROM's on the console: blank, but for the band the
    # painting fades over them in (its colours, blended there).
    word[mask if band is None else mask & (band == 0)] = 0
    ref[mask] = 0
    colors = word.reshape(CY, 8, CX, 8).transpose(0, 2, 1, 3).reshape(-1, 64)
    r = ref.astype(np.uint8).reshape(CY, 8, CX, 8).transpose(0, 2, 1, 3).reshape(-1, 64)
    refs = r[:, 0::2] | r[:, 1::2] << 4
    return delta.tobytes() + colors.astype('<u2').tobytes() + refs.astype(np.uint8).tobytes()


def bins(zip_path, outdir):
    os.makedirs(outdir, exist_ok=True)
    z = zipfile.ZipFile(zip_path)
    mask = box_mask()
    fade = '_fade_' in os.path.basename(zip_path)
    band = band_alpha() if fade else None
    for name in NAMES:
        times = fade_files(name) if fade else files(name)
        blob = (b'HBG4' if fade else b'HBG3') + struct.pack('<HH', CY * CX, len(times))
        for time, f in times:
            rgb = np.array(Image.open(io.BytesIO(z.read(f))).convert('RGB'))
            assert rgb.shape == (H, W, 3), (f, rgb.shape)
            blob += picture(rgb, palette(name, time), mask, band)
        open(os.path.join(outdir, name + '.bin'), 'wb').write(blob)
        print(f'{name}: {len(times)} picture(s), {len(blob)} bytes', file=sys.stderr)


def picture8(rgb, pal):
    """One finished picture (HBG8, hns693): the painting's own 8-bit colours,
    every pixel of it, boxes included, and each pixel's reference entry (the
    nearest of the palette's own colours, Lab), through which the game's
    palette effects reach it."""
    own = [i for i in range(1, 16) if tuple(pal[i]) != (0, 0, 0)] or list(range(1, 16))
    OL = rgb2lab(pal[own][None].astype(float) / 255)[0]
    L = rgb2lab(rgb.astype(float) / 255).reshape(-1, 3)
    ref = np.array(own)[((L[:, None, :] - OL[None]) ** 2).sum(-1).argmin(1)].astype(np.uint8)
    refs = ref[0::2] | ref[1::2] << 4
    return rgb.astype(np.uint8).tobytes() + refs.astype(np.uint8).tobytes()


def bins8(zip_path, outdir):
    """The finished pictures as the user painted them (hns693): the release
    carries them whole, the boxes' pictures too, by the user's decision
    (2026-12-01; release_audit_allow.toml [painted_backgrounds])."""
    os.makedirs(outdir, exist_ok=True)
    z = zipfile.ZipFile(zip_path)
    for name in NAMES:
        times = fade_files(name)
        blob = b'HBG8' + struct.pack('<HHHH', W, H, len(times), 0)
        for time, f in times:
            rgb = np.array(Image.open(io.BytesIO(z.read(f))).convert('RGB'))
            assert rgb.shape == (H, W, 3), (f, rgb.shape)
            blob += picture8(rgb, palette(name, time))
        open(os.path.join(outdir, name + '.bin'), 'wb').write(blob)
        print(f'{name}: {len(times)} picture(s), {len(blob)} bytes', file=sys.stderr)


def codes():
    """The code image: each cell's number in its two lowest rows."""
    a = np.zeros((H, W), np.uint8)
    for cy in range(CY):
        for cx in range(CX):
            n = cy * CX + cx
            y, x = cy * 8, cx * 8
            a[y + 7, x], a[y + 7, x + 7], a[y + 6, x], a[y + 6, x + 7] = 1, 2, 3, 4
            for k in range(4):
                a[y + 6, x + 1 + k] = a[y + 7, x + 1 + k] = (n >> (4 * k)) & 15
    return a


GRAYPAL = [v for i in range(16) for v in (i * 17,) * 3]


def save_p(path, a):
    o = Image.fromarray(np.ascontiguousarray(a), 'P')
    o.putpalette(GRAYPAL + [0] * (768 - len(GRAYPAL)))
    o.save(path)


def write_codes():
    code = codes()
    for name in NAMES:
        save_p(os.path.join(ART, 'sides', name + '_sides.png'), code[:, 0:288])
        save_p(os.path.join(ART, 'caught', name + '_caught.png'), code[:, 288:576])
        # The strip: column x is the battle screen's x + 24 (x -24..263); the
        # rest (264-487: the map's columns 33-60, the second screen's when
        # not fused) the caught screen's own columns.
        strip = np.zeros((144, 512), np.uint8)
        for x in range(-24, 488):
            strip[0:32, x % 512] = code[0:32, x + 24 if x < 264 else x + 56]
        save_p(os.path.join(ART, 'strips', name + '_top.png'), strip)
        for f in ('_artpal.json', '_row3.json'):
            p = os.path.join(ART, 'sides', name + f)
            if os.path.exists(p):
                os.remove(p)
    # hns637's time-of-day variants: their pictures are their background's now.
    for v in list(V.TIME_ART):
        for p in (os.path.join(ART, 'sides', v + '_sides.png'), os.path.join(ART, 'caught', v + '_caught.png'),
                  os.path.join(ART, 'strips', v + '_top.png'), os.path.join(ART, 'sides', v + '_artpal.json')):
            if os.path.exists(p):
                os.remove(p)
    header()


def header():
    """src/data/ctr_battle_bg_direct.h: the backgrounds with pictures, by the
    key the generated tables find their art by, with the game's own tiles,
    map and palettes (day, twilight, night) their boxes are made from."""
    have = open(os.path.join(ROOT, 'src', 'data', 'graphics', 'battle_environment.h')).read()
    rows = []
    for name in NAMES:
        base = V.base(name)
        if name in GRAY:
            pals = [V.VARIANTS[name][1]] * 3
        else:
            p = 'gBattleEnvironmentPalette_' + name
            pals = [p] + [p + s if f'{p}{s}[]' in have else p for s in ('Morning', 'Night')]
        rows.append(f'    {{(const void *){V.key(name)}, "{name}", gBattleEnvironmentTiles_{base}, '
                    f'gBattleEnvironmentTilemap_{base}, {{{", ".join(pals)}}}}},')
    lines = ['/* Generated by 3ds_port/scripts/import_576_bg.py --codes. Do not edit. */',
             'static const struct CtrBattleBgDirect sCtrBattleBgDirect[] = {'] + rows + ['};']
    open(os.path.join(ROOT, 'src', 'data', 'ctr_battle_bg_direct.h'), 'w').write('\n'.join(lines) + '\n')


if __name__ == '__main__':
    if sys.argv[1:2] == ['--bins8']:
        bins8(sys.argv[2], sys.argv[3])
    elif sys.argv[1:2] == ['--bins']:
        bins(sys.argv[2], sys.argv[3])
    elif sys.argv[1:2] == ['--codes']:
        write_codes()
    else:
        sys.exit(__doc__)
