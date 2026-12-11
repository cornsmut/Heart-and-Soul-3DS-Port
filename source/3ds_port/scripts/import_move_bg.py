#!/usr/bin/env python3
"""Move backgrounds painted out to the 3DS's battle view.

A move's own background (LoadMoveBg: Aurora Beam's sky, the impact lines...)
is a GBA screen, 240 x 160 or only its top 112 lines; the 3DS shows 24 more
columns each side, a strip above and, for the short ones, the lines under
them down to the text box. These are the user's Midjourney extensions of each
(the canvases: the picture at 4x, 128 pixels from the left and the top of
1216 x 816), fitted to the background's 16 colours:

  3ds_port/art/move_bg/<Name>.png   288 x 192, the picture at 24, 32 - its
      own pixels inside, but for its outer 8, which are Midjourney's
  src/data/ctr_move_bg_art.h        per background the view's cells (the
      layout of CtrVideo_SetBattleSideArt) and the strip above
      (CtrVideo_SetBattleTopArt), and the table by BG_ id; a background that
      is another's picture in other colours uses that one's art.

usage: import_move_bg.py IMAGEDIR     (IMAGEDIR/<Name>.png, then the header)
       import_move_bg.py              (the header from art/move_bg)
"""
import glob, os, re, struct, sys
from PIL import Image
import numpy as np

ROOT = os.path.join(os.path.dirname(__file__), '..', '..')
ART = os.path.join(ROOT, '3ds_port', 'art', 'move_bg')
OUT = os.path.join(ROOT, 'src', 'data', 'ctr_move_bg_art.h')
JOIN = 8
HIGH = 192
# Not extended from the game's picture (a new image): left as the game has it.
SKIP = {'Cosmic'}


def table():
    src = open(os.path.join(ROOT, 'src/data/battle_anim.h')).read()
    tab = src[src.index('gBattleAnimBackgroundTable[]'):]
    tab = tab[:tab.index('};')]
    g = open(os.path.join(ROOT, 'src/graphics.c')).read()

    def path(sym):
        p = re.search(r'\b' + sym + r'\[\]\s*=\s*INCBIN_\w+\("([^"]+)"\)', g).group(1)
        for suf in ('.smolTM', '.smol', '.lz'):
            if p.endswith(suf):
                p = p[:-len(suf)]
        return os.path.join(ROOT, p)
    groups, order = {}, []
    for bg, img, pal, tm in re.findall(r'\[(BG_\w+)\]\s*=\s*\{(\w+),\s*(\w+),\s*(\w+)\}', tab):
        if bg == 'BG_NONE' or 'CONTEST' in bg:
            continue
        key = (path(img), path(tm))
        if key not in groups:
            groups[key] = []
            order.append(key)
        groups[key].append((bg, ''.join(w.capitalize() for w in bg[3:].split('_')), path(pal)))
    return [(k, groups[k]) for k in order]


def picture(fi, fp, ft):
    """The game's picture as palette indices (h x 240), its palette."""
    t = open(fi, 'rb').read(); p = open(fp, 'rb').read(); mb = open(ft, 'rb').read()
    m = struct.unpack('<%dH' % (len(mb) // 2), mb)
    pal = []
    for i in range(16):
        v = struct.unpack_from('<H', p, i * 2)[0]
        pal.append(((v & 31) * 255 // 31, ((v >> 5) & 31) * 255 // 31, ((v >> 10) & 31) * 255 // 31))
    rows = min(20, len(m) // 32)
    while rows > 1 and all(not any(t[(m[(rows - 1) * 32 + cx] & 1023) * 32:][:32]) for cx in range(30)):
        rows -= 1
    idx = np.zeros((rows * 8, 240), int)
    for cy in range(rows):
        for cx in range(30):
            e = m[cy * 32 + cx]; n = e & 1023
            for y in range(8):
                for x in range(8):
                    o = n * 32 + y * 4 + x // 2
                    b = t[o] if o < len(t) else 0
                    idx[cy * 8 + (7 - y if e & 0x800 else y), cx * 8 + (7 - x if e & 0x400 else x)] = (b >> 4) if x & 1 else (b & 15)
    return idx, pal


def take(name, image, key, palfile):
    idx, pal = picture(key[0], palfile, key[1])
    h = idx.shape[0]
    used = sorted(set(int(v) for v in idx.reshape(-1)) - {0}) or [0]
    cols = np.array([pal[i] for i in used], float)
    src = np.asarray(Image.open(image).convert('RGB').resize((304, 204), Image.BOX), float)
    region = src[0:HIGH, 8:296]
    fit = np.sqrt(((region[:, :, None, :] - cols[None, None]) ** 2).sum(3)).argmin(2)
    out = np.array(used)[fit]
    game = np.asarray([[pal[i] for i in row] for row in idx], float)
    err = np.abs(src[32:32 + h, 32:272] - game).mean()
    out[32 + JOIN:32 + h - JOIN, 24 + JOIN:264 - JOIN] = idx[JOIN:h - JOIN, JOIN:240 - JOIN]
    im = Image.new('P', (288, HIGH))
    im.putpalette([c for rgb in pal for c in rgb])
    im.putdata([int(v) for v in out.reshape(-1)])
    os.makedirs(ART, exist_ok=True)
    im.save(os.path.join(ART, name + '.png'))
    print(f'{name}: picture 240 x {h}, match {err:.1f}', file=sys.stderr)


class Tiles:
    def __init__(self):
        self.tiles, self.index = [], {}

    def entry(self, img, x0, y0):
        t = tuple(img[y0 + y][x0 + x] for y in range(8) for x in range(8))
        for hf in (0, 1):
            for vf in (0, 1):
                f = tuple(t[(7 - y if vf else y) * 8 + (7 - x if hf else x)] for y in range(8) for x in range(8))
                if f in self.index:
                    return self.index[f] | hf << 10 | vf << 11 | 2 << 12
        self.index[t] = len(self.tiles)
        self.tiles.append(t)
        return self.index[t] | 2 << 12

    def words(self):
        w = []
        for t in self.tiles:
            w += struct.unpack('<8I', bytes((t[k] | t[k + 1] << 4) for k in range(0, 64, 2)))
        return w


def convert(src, key, palfile):
    im = Image.open(src)
    assert im.size == (288, HIGH) and im.mode == 'P', src
    img = np.array(im).reshape(HIGH, 288) & 15
    idx, _ = picture(key[0], palfile, key[1])
    rows_in = idx.shape[0] // 8
    side, rows = Tiles(), []
    xs = [0, 8, 16, 264, 272, 280] + [24 + 8 * k for k in range(30)]
    for r in range(20):
        row = []
        for x0 in xs:
            c = (x0 - 24) // 8
            # The picture's own cells stay the game's.
            if 24 <= x0 < 264 and 1 <= c <= 28 and 1 <= r <= rows_in - 2:
                row.append(0xFFFF)
            else:
                row.append(side.entry(img, x0, 32 + r * 8))
        rows.append(row + [0xFFFF] * 28)
    top, entries = Tiles(), []
    for ty in range(4):
        for tx in range(64):
            ax = 24 + tx * 8 if tx <= 32 else (tx - 61) * 8 if tx >= 61 else 24
            entries.append(top.entry(img, ax, ty * 8))
    return side, rows, top, entries


def header():
    lines = ['/* Generated by 3ds_port/scripts/import_move_bg.py. Do not edit. */', '']
    tab = []
    for key, group in table():
        name = group[0][1]
        src = os.path.join(ART, name + '.png')
        if name in SKIP or not os.path.exists(src):
            continue
        side, rows, top, entries = convert(src, key, group[0][2])
        for label, w in (('Side', side.words()), ('Top', top.words())):
            lines.append(f'static const u32 sCtrMoveBg{label}Tiles_{name}[] = {{')
            for i in range(0, len(w), 8):
                lines.append('    ' + ', '.join(f'0x{v:08x}' for v in w[i:i + 8]) + ',')
            lines.append('};')
        lines.append(f'static const u16 sCtrMoveBgSideMap_{name}[20][64] = {{')
        for row in rows:
            lines.append('    {' + ', '.join(f'0x{e:04x}' for e in row) + '},')
        lines.append('};')
        lines.append(f'static const u16 sCtrMoveBgTopMap_{name}[4][64] = {{')
        for r in range(4):
            lines.append('    {' + ', '.join(f'0x{e:04x}' for e in entries[r * 64:r * 64 + 64]) + '},')
        lines.append('};')
        lines.append('')
        for bg, _, _ in group:
            tab.append(f'    {{{bg}, sCtrMoveBgSideTiles_{name}, {len(side.tiles)}, sCtrMoveBgSideMap_{name}, '
                       f'sCtrMoveBgTopTiles_{name}, {len(top.tiles)}, sCtrMoveBgTopMap_{name}}},')
        print(f'{name}: {len(side.tiles)} tiles, {len(top.tiles)} in the strip, {len(group)} backgrounds', file=sys.stderr)
    lines.append('static const struct CtrMoveBgArt sCtrMoveBgArt[] = {')
    lines += tab
    lines.append('};')
    open(OUT, 'w').write('\n'.join(lines) + '\n')


def main():
    if len(sys.argv) > 1:
        for key, group in table():
            name = group[0][1]
            image = os.path.join(sys.argv[1], name + '.png')
            if name not in SKIP and os.path.exists(image):
                take(name, image, key, group[0][2])
    header()


if __name__ == '__main__':
    main()
