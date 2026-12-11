#!/usr/bin/env python3
"""Export each Heart & Soul battle background for painting its 3DS strips.

One indexed PNG per modern background tileset, 512 x 152, in the
background's own palette (row 2, the colours its tiles use):
  rows   0- 31  the strip above the picture (TOP): the art already painted for
                it if there is any, else the picture's top lines mirrored, a
                starting point only;
  rows  32-143  the picture itself, lines 0-111 (for reference: changes there
                are not taken);
  rows 144-151  the row under the picture (BOTTOM), the GBA's text box covered
                it: the picture's last row mirrored. On the 3DS only its top
                3-4 lines show, above the text box.
A JSON beside them records what was exported, so an import takes only the
strips that were painted over (gen_battle_bg_bottoms.py, gen_battle_bg_tops.py).

usage: export_battle_bg_strips.py OUTDIR [--blank]
  --blank: the strips left as colour 0 (nothing), to paint from scratch
"""
import json, os, re, struct, sys
from PIL import Image

ROOT = os.path.join(os.path.dirname(__file__), '..', '..')
DATA = os.path.join(ROOT, 'src', 'data', 'graphics', 'battle_environment.h')
ENV = os.path.join(ROOT, 'src', 'data', 'battle_environment.h')
TOPS = os.path.join(ROOT, 'src', 'data', 'ctr_battle_bg_tops.h')
# Painted tops already in the game: (tileset, art file).
PAINTED_TOPS = {'TallGrassModern': '3ds_port/art/tall_grass_top.png'}
# The palette a background is shown in for painting, where several share it.
PREFERRED = {'BuildingModern': 'gBattleEnvironmentPalette_BuildingGym'}


def symbols():
    paths = {}
    for m in re.finditer(r'(gBattleEnvironment\w+)\[\] = INCBIN_U(?:16|32)\("([^"]+)"\)', open(DATA).read()):
        paths[m.group(1)] = m.group(2)
    return paths


def uses():
    """tileset name -> palette symbols, in table order (sModernBattleGfx)."""
    text = open(ENV).read()
    table = text[text.index('sModernBattleGfx[BATTLE_ENVIRONMENT_COUNT]'):]
    vanilla = text[text.index('gBattleEnvironmentInfo[BATTLE_ENVIRONMENT_COUNT]'):text.index('sModernBattleGfx')]
    out = {}
    for m in re.finditer(r'\[(BATTLE_ENVIRONMENT_\w+)\] =\s*\{(.*?)\n    \},', table, re.S):
        env, body = m.group(1), m.group(2)
        bg = re.search(r'MODERN_BACKGROUND\((\w+)\)', body)
        if not bg:
            continue
        pal = re.search(r'\.palette = (\w+)', body)
        if pal:
            pal = pal.group(1)
        else:
            v = re.search(r'\[' + env + r'\] =\s*\{.*?\.palette = (\w+)', vanilla, re.S)
            pal = v.group(1) if v else None
        if pal:
            out.setdefault(bg.group(1), []).append(pal)
    return out


def palette16(path, row=0):
    b = open(os.path.join(ROOT, path), 'rb').read()
    cs = struct.unpack('<%dH' % (len(b) // 2), b)[row * 16:row * 16 + 16]
    return [((c & 31) << 3, ((c >> 5) & 31) << 3, ((c >> 10) & 31) << 3) for c in cs]


def picture(tiles, mapdata):
    """The map's lines 0-127 as palette-row-2 indices, 512 wide."""
    m = struct.unpack('<%dH' % (len(mapdata) // 2), mapdata)
    rows = []
    for y in range(128):
        line = []
        for x in range(512):
            e = m[(x >> 8) * 1024 + (y >> 3) * 32 + ((x >> 3) & 31)]
            t = e & 1023
            sx = 7 - (x & 7) if e & 0x400 else x & 7
            sy = 7 - (y & 7) if e & 0x800 else y & 7
            o = t * 32 + sy * 4 + sx // 2
            line.append((tiles[o] >> (4 * (sx & 1))) & 15 if o < len(tiles) else 0)
        rows.append(line)
    return rows


def main(outdir, blank=False):
    os.makedirs(outdir, exist_ok=True)
    paths = symbols()
    manifest = {}
    for name, pals in sorted(uses().items()):
        tiles_path = paths.get('gBattleEnvironmentTiles_' + name, '').replace('.smol', '')
        map_path = paths.get('gBattleEnvironmentTilemap_' + name, '').replace('.smolTM', '')
        if not tiles_path or not os.path.exists(os.path.join(ROOT, map_path)):
            continue
        pal = PREFERRED.get(name, pals[0])
        colours = palette16(paths[pal])
        lines = picture(open(os.path.join(ROOT, tiles_path), 'rb').read(), open(os.path.join(ROOT, map_path), 'rb').read())
        top = [lines[31 - y][:] for y in range(32)]
        if name in PAINTED_TOPS:
            art = Image.open(os.path.join(ROOT, PAINTED_TOPS[name]))
            top = [[art.getpixel((x, y)) for x in range(512)] for y in range(32)]
        bottom = [lines[111 - y][:] for y in range(8)]
        if blank:
            top = [[0] * 512 for _ in range(32)]
            bottom = [[0] * 512 for _ in range(8)]
        img = Image.new('P', (512, 152))
        flat = []
        for p in colours:
            flat += list(p)
        img.putpalette(flat + [0] * (768 - len(flat)))
        img.putdata([v for row in top + lines[:112] + bottom for v in row])
        fname = name + '.png'
        img.save(os.path.join(outdir, fname))
        manifest[name] = {'file': fname, 'palette': pal, 'tiles': tiles_path, 'map': map_path,
                          'top': [r for r in top], 'bottom': [r for r in bottom]}
        print(name, 'palette', pal, file=sys.stderr)
    json.dump(manifest, open(os.path.join(outdir, 'exported.json'), 'w'))


if __name__ == '__main__':
    main(sys.argv[1], '--blank' in sys.argv[2:])
