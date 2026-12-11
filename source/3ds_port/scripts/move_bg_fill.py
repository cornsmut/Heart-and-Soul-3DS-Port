#!/usr/bin/env python3
"""Leave the game's own squares out of the painted move backgrounds (hns693).

The user's rule (2026-12-01, tools/release_audit_allow.toml [what_may_ship]):
Emerald's content is not in the download; it is made on the console from the
player's ROM. Where a move background's painting (src/data/ctr_move_bg_art.h,
import_move_bg.py) holds a tile that is the same as a tile of that move's own
picture in the game (in any flip, flat one-colour tiles aside), the tile's
pixels are taken out of the header and a fill entry put in their place:

  sCtrMoveBgFill_<Name>[] = { target, source, ... }
      target: the painted tile's number, bit 15 set for the strip above
              (the top tiles), clear for the side tiles
      source: the game picture's tile number (bits 0-9), flipped across
              (bit 10) and down (bit 11)

battle_bg.c (CtrBattleBg_FillMoveArt) copies those tiles from the picture
the game has just decompressed from the player's data into BG_CHAR_ADDR(2),
before the art goes to the renderer. The game's picture itself was never in
the header (the cells inside it stay the game's).

Run once over the header (it rewrites it); a header that already has fill
tables is left as it is.

usage: move_bg_fill.py [--check]   (--check: only count)
"""
import os, re, struct, sys
import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import import_move_bg as M

OUT = M.OUT


def tiles_of(words):
    out = []
    for i in range(0, len(words), 8):
        b = struct.pack('<8I', *words[i:i + 8])
        a = np.zeros((8, 8), np.uint8)
        for k in range(32):
            a[k // 4, (k % 4) * 2] = b[k] & 15
            a[k // 4, (k % 4) * 2 + 1] = b[k] >> 4
        out.append(a)
    return out


def game_tiles(image_path):
    """Every tile of the game picture's sheet, by its bytes in each flip."""
    t = open(image_path, 'rb').read()
    index = {}
    for n in range(len(t) // 32):
        a = np.zeros((8, 8), np.uint8)
        for k in range(32):
            b = t[n * 32 + k]
            a[k // 4, (k % 4) * 2] = b & 15
            a[k // 4, (k % 4) * 2 + 1] = b >> 4
        if len(set(a.reshape(-1).tolist())) <= 1:
            continue
        for hf in (0, 1):
            for vf in (0, 1):
                f = a[::-1] if vf else a
                f = f[:, ::-1] if hf else f
                index.setdefault(np.ascontiguousarray(f).tobytes(), n | hf << 10 | vf << 11)
    return index


def main():
    check = '--check' in sys.argv
    src = open(OUT).read()
    if 'sCtrMoveBgFill_' in src and not check:
        print('move_bg_fill: the header already has fill tables', file=sys.stderr)
        return
    groups = {g[0][1]: k for k, g in M.table()}
    total = 0
    fills = {}
    for name in re.findall(r'static const u32 sCtrMoveBgSideTiles_(\w+)\[\]', src):
        key = groups.get(name)
        if key is None:
            print(f'{name}: no game picture found, left as it is', file=sys.stderr)
            continue
        index = game_tiles(key[0])
        entries = []
        for part, bit in (('Side', 0), ('Top', 0x8000)):
            pat = re.compile(r'(static const u32 sCtrMoveBg%sTiles_%s\[\] = \{\n)(.*?)(\n\};)' % (part, name), re.S)
            m = pat.search(src)
            words = [int(v, 16) for v in re.findall(r'0x[0-9a-f]+', m.group(2))]
            tiles = tiles_of(words)
            for i, a in enumerate(tiles):
                if len(set(a.reshape(-1).tolist())) <= 1:
                    continue
                ref = index.get(np.ascontiguousarray(a).tobytes())
                if ref is not None:
                    entries.append((i | bit, ref))
                    words[i * 8:i * 8 + 8] = [0] * 8
            body = '\n'.join('    ' + ', '.join(f'0x{v:08x}' for v in words[i:i + 8]) + ','
                             for i in range(0, len(words), 8))
            src = src[:m.start()] + m.group(1) + body + m.group(3) + src[m.end():]
        fills[name] = entries
        total += len(entries)
        if entries:
            print(f'{name}: {len(entries)} tiles left to the game\'s picture', file=sys.stderr)
    print(f'move_bg_fill: {total} tiles in all', file=sys.stderr)
    if check:
        return
    # The fill tables before the art table, and the art table's entries.
    tables = []
    for name, entries in fills.items():
        if not entries:
            continue
        tables.append(f'static const u16 sCtrMoveBgFill_{name}[] = {{')
        for i in range(0, len(entries), 8):
            tables.append('    ' + ', '.join(f'0x{t:04x}, 0x{r:04x}' for t, r in entries[i:i + 8]) + ',')
        tables.append('};')
    head = 'static const struct CtrMoveBgArt sCtrMoveBgArt[] = {'
    src = src.replace(head, '\n'.join(tables) + '\n\n' + head)

    def entry(m):
        name = m.group(2)
        n = len(fills.get(name, []))
        fill = f'sCtrMoveBgFill_{name}' if n else 'NULL'
        return m.group(1) + f', {fill}, {n}}},'
    src = re.sub(r'(    \{BG_\w+, sCtrMoveBgSideTiles_(\w+), .*?sCtrMoveBgTopMap_\w+)\},', entry, src)
    src = src.replace('/* Generated by 3ds_port/scripts/import_move_bg.py. Do not edit. */',
                      '/* Generated by 3ds_port/scripts/import_move_bg.py, then move_bg_fill.py. Do not edit. */')
    open(OUT, 'w').write(src)


if __name__ == '__main__':
    main()
