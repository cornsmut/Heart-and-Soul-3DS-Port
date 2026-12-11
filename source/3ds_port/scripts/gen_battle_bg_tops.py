#!/usr/bin/env python3
"""Battle background top strips (3DS): art for the lines the top screen shows
above a battle background's picture.

A source picture covers the background's whole 512-pixel width and ends with
the background's own picture (it is scaled to 512 wide and `above` rows above
the picture are taken). Its lowest ROWS*8 lines above the picture become map
rows 32-ROWS..31; the rows above them repeat the highest one. Colours go to
palette row 2 (the background's own) or row 3 (spare in battle, filled with
up to 15 colours of the art's own); tiles that differ by a few pixels are
merged until the strip fits in the character block after the tileset.
Writes a C header for battle_bg.c.
"""
import random, struct, sys
from PIL import Image

ROWS = 4

def gba(c):
    return (c[0] >> 3) | (c[1] >> 3) << 5 | (c[2] >> 3) << 10

def q5(c):
    return tuple(min(248, int(round(ch / 8)) * 8) for ch in c)

def dist(a, b):
    return sum((p - q) ** 2 for p, q in zip(a, b))

def palette(path):
    b = open(path, 'rb').read()
    return [((c & 31) << 3, ((c >> 5) & 31) << 3, ((c >> 10) & 31) << 3) for c in struct.unpack('<%dH' % (len(b) // 2), b)]

def variants(t):
    return [(t, 0), (tuple(t[y * 8 + 7 - x] for y in range(8) for x in range(8)), 0x400),
            (tuple(t[(7 - y) * 8 + x] for y in range(8) for x in range(8)), 0x800),
            (tuple(t[(7 - y) * 8 + 7 - x] for y in range(8) for x in range(8)), 0xC00)]

def pack(t):
    out = bytearray(32)
    for i, v in enumerate(t):
        out[(i // 8) * 4 + (i % 8) // 2] |= v << (4 * (i & 1))
    return bytes(out)

def build(src, above, tileset, palpath, mapfile=None):
    img = Image.open(src)
    # Art drawn on the exported strip (512 wide, the background's own palette)
    # is taken pixel for pixel; anything else is scaled to the width.
    exact = img.mode == 'P' and img.width == 512
    img = img.convert('RGB')
    if not exact:
        img = img.resize((512, round(img.height * 512 / img.width)), Image.BOX)
    H = ROWS * 8
    px = img.load()
    strip = [[px[x, max(above - H + y, 0)] for x in range(512)] for y in range(H)]
    day = palette(palpath)[:16]
    # The picture's own top lines (tile walk over the background's map): the
    # strip's lowest two lines become them mirrored where the picture's top
    # is not open sky, so the redrawn trees join the picture without a seam.
    if mapfile:
        tdata = open(tileset, 'rb').read()
        m = struct.unpack('<2048H', open(mapfile, 'rb').read())
        def orig(x, y):
            e = m[(x >> 8) * 1024 + (y >> 3) * 32 + ((x >> 3) & 31)]
            sx = 7 - (x & 7) if e & 0x400 else x & 7
            sy = 7 - (y & 7) if e & 0x800 else y & 7
            o = (e & 1023) * 32 + sy * 4 + sx // 2
            return (tdata[o] >> (4 * (sx & 1))) & 15
        _ = orig  # kept for later art that needs the picture's edge
    # Smooth parts of the art (sky): one flat colour per tile, so neither
    # noise in the picture nor tile merging leaves patterns in it.
    # Each line of the flat tiles takes that line's average over the flat
    # tiles of its stretch of sky, so the sky stays a smooth gradient.
    for ty in range(ROWS if not exact else 0):
        flat = []
        for tx in range(64):
            cs = [strip[ty * 8 + y][tx * 8 + x] for y in range(8) for x in range(8)]
            flat.append(all(max(c[i] for c in cs) - min(c[i] for c in cs) <= 28 for i in range(3)))
        tx = 0
        while tx < 64:
            if not flat[tx]:
                tx += 1
                continue
            end = tx
            while end < 64 and flat[end]:
                end += 1
            for y in range(ty * 8, ty * 8 + 8):
                cs = [strip[y][x] for x in range(tx * 8, end * 8)]
                avg = tuple(sum(c[i] for c in cs) // len(cs) for i in range(3))
                for x in range(tx * 8, end * 8):
                    strip[y][x] = avg
            tx = end
    p0 = day[1:]
    pts = [strip[y][x] for y in range(H) for x in range(512)]
    rnd = random.Random(1)
    p1 = [q5(c) for c in rnd.sample(pts, 15)]
    for _ in range(25):
        groups = [[] for _ in p1]
        for c in pts[::3]:
            groups[min(range(15), key=lambda i: dist(c, p1[i]))].append(c)
        p1 = [q5(tuple(sum(ch) / len(g) for ch in zip(*g))) if g else p1[i] for i, g in enumerate(groups)]
    cells = []
    for ty in range(ROWS):
        for tx in range(64):
            best = None
            for bank, pal in ((2, p0), (3, p1)):
                idx, err = [], 0
                for y in range(8):
                    for x in range(8):
                        c = strip[ty * 8 + y][tx * 8 + x]
                        i = min(range(15), key=lambda k: dist(c, pal[k]))
                        idx.append(i + 1)
                        err += dist(c, pal[i])
                if best is None or err < best[0]:
                    best = (err, bank, tuple(idx))
            cells.append((best[1], best[2]))
    # existing tiles (bank 2 only) are free to reuse
    existing = {}
    data = open(tileset, 'rb').read()
    base = len(data) // 32
    for i in range(base):
        t = tuple((data[i * 32 + (k // 8) * 4 + (k % 8) // 2] >> (4 * (k & 1))) & 15 for k in range(64))
        existing.setdefault(t, i)
    budget = 512 - base
    # canonical tiles and how often each is used
    def canon(t):
        return min(v for v, _ in variants(t))
    use = {}
    for bank, t in cells:
        key = (bank, canon(t))
        use[key] = use.get(key, 0) + 1
    def needs_slot(key):
        bank, t = key
        return not (bank == 2 and any(v in existing for v, _ in variants(t)))
    kept = [k for k in sorted(use, key=lambda k: -use[k])]
    merged = {k: k for k in kept}
    def count():
        return sum(1 for k in set(merged.values()) if needs_slot(k))
    pals = {2: [(0, 0, 0)] + p0, 3: [(0, 0, 0)] + p1}
    def diff(a, b):
        pal = pals[a[0]]
        return min(sum(dist(pal[p], pal[q]) for p, q in zip(v, b[1])) for v, _ in variants(a[1]))
    limit = 64
    while count() > budget:
        roots = [k for k in kept if merged[k] == k]
        for k in sorted(roots, key=lambda k: use[k]):
            if merged[k] != k or not needs_slot(k):
                continue
            cands = [r for r in roots if r != k and merged[r] == r and r[0] == k[0]]
            if not cands:
                continue
            r = min(cands, key=lambda r: diff(k, r))
            if diff(k, r) <= limit:
                for j in kept:
                    if merged[j] == k:
                        merged[j] = r
            if count() <= budget:
                break
        limit *= 2
    slots, new = {}, []
    entries = []
    for bank, t in cells:
        root = merged[(bank, canon(t))]
        target = root[1]
        entry = None
        for v, bits in variants(target):
            # the flip that turns the stored tile into this cell's (closest) one
            pass
        # find stored tile and flip for the root, then the flip from root to this cell
        stored = None
        if bank == 2:
            for v, bits in variants(target):
                if v in existing:
                    stored = (existing[v], bits)
                    break
        if stored is None:
            if root not in slots:
                slots[root] = base + len(new)
                new.append(pack(target))
            stored = (slots[root], 0)
        # flip of the cell relative to its canonical form
        cbits = next(bits for v, bits in variants(t) if v == canon(t))
        # cell = flip(cbits)^-1 of canon; canon ~ target; target = flip(stored bits) of stored tile
        entry = stored[0] | (stored[1] ^ cbits) | bank << 12
        entries.append(entry)
    assert base + len(new) <= 512
    ref = [min(range(1, 16), key=lambda k: dist(c, day[k])) for c in p1]
    return base, new, entries, p1, ref, day

def main(out, specs):
    lines = ['/* Generated by 3ds_port/scripts/gen_battle_bg_tops.py. Do not edit. */', '']
    rows = []
    for spec in specs:
        name, src, above, tileset, pal, mapfile = spec.split(':')
        base, new, entries, p1, ref, day = build(src, int(above), tileset, pal, mapfile)
        words = [w for t in new for w in struct.unpack('<8I', t)]
        lines.append(f'static const u32 sCtrTopTiles_{name}[] = {{')
        for i in range(0, len(words), 8):
            lines.append('    ' + ', '.join(f'0x{w:08x}' for w in words[i:i + 8]) + ',')
        lines.append('};')
        lines.append(f'static const u16 sCtrTopMap_{name}[{ROWS}][64] = {{')
        for r in range(ROWS):
            lines.append('    {' + ', '.join(f'0x{e:04x}' for e in entries[r * 64:r * 64 + 64]) + '},')
        lines.append('};')
        lines.append(f'static const u16 sCtrTopColors_{name}[15] = {{' + ', '.join(f'0x{gba(c):04x}' for c in p1) + '};')
        lines.append(f'static const u8 sCtrTopRefs_{name}[15] = {{' + ', '.join(str(r) for r in ref) + '};')
        lines.append(f'static const u16 sCtrTopDay_{name}[16] = {{' + ', '.join(f'0x{gba(c):04x}' for c in day) + '};')
        lines.append('')
        rows.append(f'    {{gBattleEnvironmentTiles_{name}, {base}, {len(new)}, sCtrTopTiles_{name}, sCtrTopMap_{name}, '
                    f'sCtrTopColors_{name}, sCtrTopRefs_{name}, sCtrTopDay_{name}}},')
        print(f'{name}: {len(new)} new tiles after {base}', file=sys.stderr)
    lines.append(f'#define CTR_TOP_ROWS {ROWS}')
    lines.append('static const struct CtrBattleBgTop sCtrBattleBgTops[] = {')
    lines += rows
    lines.append('};')
    open(out, 'w').write('\n'.join(lines) + '\n')

if __name__ == '__main__':
    main(sys.argv[1], sys.argv[2:])
