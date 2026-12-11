#!/usr/bin/env python3
"""Painted side strips for HnS battle backgrounds (3DS).

The 3DS shows a battle background 288 pixels across at CTR_BATTLE_ZOOM, 24
more on each side than the GBA's 240: map columns 61-63 on the left and 30-32
on the right. On the GBA those columns hold the picture's mirrored copy (for
the intro's slide), so beside the picture the 3DS showed a mirror image.

3ds_port/art/sides/<Tileset>_sides.png: 288 x 152, indexed in the
background's colours (palette row 2), as import_battle_bg_sides.py makes it
from the user's Midjourney image of the template:
  x   0- 23  columns 61-63 (left of the picture)
  x  24-263  the picture (not taken)
  x 264-287  columns 30-32 (right of it)
  y   0- 31  the top strip (taken into art/strips/<Tileset>_top.png on import)
  y  32-151  map rows 0-14; rows 15-19, behind the text box, the sides
            mirrored up from line 119 (under the picture, row 14 repeated).
Or 176 high (import_battle_bg_full.py from a taller canvas): down to y 175,
map rows 14-17 under the picture across it too, to the bottom of the 3DS's
screen; rows 18-19 mirrored up from row 17.
The picture's columns are taken too (x 24-263, map columns 0-29), every
row: the picture as Midjourney redrew it, over the GBA's; and under it the
lines the 3DS shows above and beside its text box.
Written to src/data/ctr_battle_bg_sides.h for battle_bg.c, which hands them
to CtrVideo_SetBattleSideArt.

usage: gen_battle_bg_sides.py
"""
import re
import glob, os, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bg_variants as V
from PIL import Image

ROOT = os.path.join(os.path.dirname(__file__), '..', '..')
ART = os.path.join(ROOT, '3ds_port', 'art', 'sides')
OUT = os.path.join(ROOT, 'src', 'data', 'ctr_battle_bg_sides.h')
# The template's x for each side column, in the order of the map's [6].
# Then map columns 0-29 (the picture), for rows 14-19 only.
SIDE_X = [0, 8, 16, 264, 272, 280]
BOTTOM_X = [24 + 8 * k for k in range(30)]
# Then map columns 33-60, the picture's mirror image the intro's sliding
# halves show beside them (column 32 + k is column 31 - k flipped): column c
# is the art of column 63 - c (x 24 + 8 * (63 - c)) flipped; column 33 (the
# right side's first, mirrored) on every row, the others under the picture.
MIRROR_C = list(range(33, 61))
WIDTH = len(SIDE_X) + len(BOTTOM_X) + len(MIRROR_C)
ROWS = 20
BOTTOM = 14


def game_map(name):
    """The terrain's own tilemap (two 32x32 screens), or None."""
    path = os.path.join(ROOT, 'graphics', 'battle_environment',
                        re.sub(r'(?<!^)(?=[A-Z])', '_', V.base(name)).lower(), 'map.bin')
    if not os.path.exists(path) or os.path.getsize(path) < 4096:
        return None
    return struct.unpack('<2048H', open(path, 'rb').read()[:4096])


def convert(src, game=None):
    img = Image.open(src)
    assert img.size in ((288, 152), (288, 176)) and img.mode == 'P', src
    # 176 high: painted on down under the picture, map rows 14-17 (lines
    # 112-143, to the bottom of the 3DS's screen), across it as well; else
    # only row 14 under it.
    last = 17 if img.height == 176 else BOTTOM
    tiles, index, rows = [], {}, []
    for r in range(ROWS):
        row = []
        for x0 in SIDE_X + BOTTOM_X + [-c for c in MIRROR_C]:
            mirror = x0 < 0
            if mirror:
                c = -x0
                # Only where the game's second screen is the picture's mirror
                # image. Where it is not - the platforms, which that screen
                # leaves out (the caught Pokemon is shown on it) - the art of
                # the first would put a bit of one there: the far platform's
                # tip beside the picture, a mark sliding in with the intro.
                if game and r < BOTTOM and game[r * 32 + 63 - c] ^ 0x400 != game[1024 + r * 32 + c - 32]:
                    row.append(0xFFFF)
                    continue
                x0 = 24 + 8 * (63 - c)
            centre = 24 <= x0 < 264 and not mirror
            if (centre or mirror) and r > last and last == BOTTOM:
                row.append(0xFFFF)
                continue
            if r > last and (centre or mirror or x0 in SIDE_X):
                # Past the art's last line: mirrored back up from it, so it
                # carries on instead of repeating a row in streaks.
                end = 32 + (last + 1) * 8
                t = tuple(img.getpixel((x0 + x, end - 1 - (r * 8 + y - (last + 1) * 8)))
                          for y in range(8) for x in range(8))
            else:
                y0 = 32 + r * 8
                t = tuple(img.getpixel((x0 + x, y0 + y)) for y in range(8) for x in range(8))
            # Indices 16-31: the art's second palette row (row 3, hns632).
            bank = V.tile_bank(t, img)
            t = tuple(v & 15 for v in t)
            found = None
            for h in (0, 1):
                for v in (0, 1):
                    f = tuple(t[(7 - y if v else y) * 8 + (7 - x if h else x)] for y in range(8) for x in range(8))
                    if f in index:
                        found = (index[f], h, v)
                        break
                if found:
                    break
            if not found:
                index[t] = len(tiles)
                tiles.append(t)
                found = (index[t], 0, 0)
            row.append(found[0] | (found[1] ^ mirror) << 10 | found[2] << 11 | bank << 12)
        rows.append(row)
    words = []
    for t in tiles:
        words += struct.unpack('<8I', bytes((t[k] | t[k + 1] << 4) for k in range(0, 64, 2)))
    return words, len(tiles), rows


def main():
    lines = ['/* Generated by 3ds_port/scripts/gen_battle_bg_sides.py. Do not edit. */', '']
    table = []
    for src in sorted(glob.glob(os.path.join(ART, '*_sides.png'))):
        name = os.path.basename(src)[:-len('_sides.png')]
        words, count, rows = convert(src, game_map(name))
        lines.append(f'static const u32 sCtrSideTiles_{name}[] = {{')
        for i in range(0, len(words), 8):
            lines.append('    ' + ', '.join(f'0x{w:08x}' for w in words[i:i + 8]) + ',')
        lines.append('};')
        lines.append(f'static const u16 sCtrSideMap_{name}[{ROWS}][{WIDTH}] = {{')
        for row in rows:
            lines.append('    {' + ', '.join(f'0x{e:04x}' for e in row) + '},')
        lines.append('};')
        lines.append('')
        table.append(f'    {{{V.key(name)}, sCtrSideTiles_{name}, {count}, sCtrSideMap_{name}}},')
        print(f'{name}: {count} tiles', file=sys.stderr)
    lines.append('static const struct CtrBattleBgSides sCtrBattleBgSides[] = {')
    lines += table or ['    {NULL, NULL, 0, NULL},']
    lines.append('};')
    open(OUT, 'w').write('\n'.join(lines) + '\n')


if __name__ == '__main__':
    main()
