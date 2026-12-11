#!/usr/bin/env python3
"""The fill drawn past each unconnected map side the GBA's view never reaches.

fieldmap.c draws past such a side the side's own last rows again when they
repeat (CtrEdgeFindPeriod), else the layout's border block - often unlike the
map's edge: lighter water beside the deep sea, grass in a forest's corner, a
road ending in trees. For each side the port leaves to the border, this picks
whichever looks most like the map going on - the border, or the last 1 to 4
rows repeated - by how much the picture jumps across the edge and between the
repeated rows, and writes the sides where repeating looks better:
src/data/ctr_edge_fill.h. Run from the repository root.
"""
import os, sys
import numpy as np

sys.path.insert(0, os.path.dirname(__file__))
os.environ['EDGE_AUDIT_NO_FILLS'] = '1'
import edge_audit as EA

OUT = 'src/data/ctr_edge_fill.h'
# Looked at and kept as the border: carried on, a building there would stand
# on and on (a roof, a wall), or a tower's roof edge would run out into the sky.
EXCLUDE = {
    ('CeladonCity_Apartments_RoofDay_hns', 'S'), ('CeladonCity_Apartments_RoofNight_hns', 'S'),
    ('IndigoPlateau_hns', 'N'), ('Route26North_hns', 'N'), ('SafariZone1_hns', 'S'),
    ('TinTower_RoofDay_hns', 'W'), ('TinTower_RoofNight_hns', 'W'),
}
SIDES = 'NSWE'

def img(L, mid):
    return np.asarray(EA.mtimg(L, mid)).astype(int)

def side_lines(L, side):
    lines = L.H if side in 'NS' else L.W
    length = L.W if side in 'NS' else L.H
    def at(k, a):          # line k from the edge, inwards; position a
        ln = k if side in 'NW' else lines - 1 - k
        return L.mid(a, ln) if side in 'NS' else L.mid(ln, a)
    return lines, length, at

def facing(side, im, outer):
    """The pixel line of a metatile image facing outwards (outer) or inwards."""
    if side == 'N':
        return im[0] if outer else im[15]
    if side == 'S':
        return im[15] if outer else im[0]
    if side == 'W':
        return im[:, 0] if outer else im[:, 15]
    return im[:, 15] if outer else im[:, 0]

def score(L, side, fill, positions):
    """How much the picture jumps going out across the edge and on over three
    filled lines. fill(k, a): the metatile drawn k lines past the edge."""
    lines, length, at = side_lines(L, side)
    total = 0.0
    n = 0
    for a in positions:
        prev = img(L, at(0, a))
        for k in range(3):
            cur = img(L, fill(k, a))
            total += np.abs(facing(side, prev, True) - facing(side, cur, False)).mean()
            n += 1
            prev = cur
    return total / max(n, 1)

def border_fill(L, side):
    def f(k, a):
        lines, length, _ = side_lines(L, side)
        # Map coordinates of the cell k lines past the edge at a.
        if side == 'N': x, y = a, -1 - k
        elif side == 'S': x, y = a, L.H + k
        elif side == 'W': x, y = -1 - k, a
        else: x, y = L.W + k, a
        return L.border[(y % L.bh) * L.bw + (x % L.bw)] & 0x3FF
    return f

def period_fill(L, side, p):
    lines, length, at = side_lines(L, side)
    # Past the edge: lines p-1, ..., 0 of the edge's last p, over and over
    # (fieldmap.c's CtrEdgeFold).
    def f(k, a):
        return at((p - 1) - (k % p), a)
    return f

def main():
    rows = []
    for mdir in sorted(EA.BYDIR):
        if not mdir.endswith('_hns'):
            continue
        m = EA.BYDIR[mdir]
        lid = m.get('layout')
        if lid not in EA.LAYOUTS or not os.path.exists(EA.LAYOUTS[lid].get('blockdata_filepath', '')):
            continue
        L = EA.layout(lid)
        if EA.tileset(L.l['primary_tileset']) is None or EA.tileset(L.l['secondary_tileset']) is None:
            continue
        seen = EA.reach(m, L)
        if not seen.any():
            continue
        per = EA.edge_periods(m, L, seen)
        conns = {c['direction'] for c in m.get('connections') or []}
        ctr = EA.dilate(seen, EA.CTR_UP, EA.CTR_DOWN, EA.CTR_SIDE)
        for side, d in zip(SIDES, ('up', 'down', 'left', 'right')):
            if d in conns or per[side] != 0 or (mdir, side) in EXCLUDE:
                continue
            lines, length, at = side_lines(L, side)
            # The GBA mustn't ever see past it, the 3DS must.
            st = (lambda ln, a: seen[ln, a]) if side in 'NS' else (lambda ln, a: seen[a, ln])
            nearest = next((k for k in range(lines)
                            if any(st(k if side in 'NW' else lines - 1 - k, a) for a in range(length))), None)
            reach = EA.GBA_UP if side == 'N' else EA.GBA_DOWN if side == 'S' else EA.GBA_SIDE
            if nearest is None or nearest < reach:
                continue
            P = EA.PAD
            if side == 'N': vis = [a for a in range(length) if ctr[P - 1, P + a]]
            elif side == 'S': vis = [a for a in range(length) if ctr[P + L.H, P + a]]
            elif side == 'W': vis = [a for a in range(length) if ctr[P + a, P - 1]]
            else: vis = [a for a in range(length) if ctr[P + a, P + L.W]]
            if not vis:
                continue
            base = score(L, side, border_fill(L, side), vis)
            best = (base, 0)
            for p in range(1, 5):
                if p > lines // 2:
                    break
                # Mostly repeating already, inwards (a roof on the edge isn't:
                # carried out it would stand on and on above the building).
                same = sum(at(k, a) == at(k + p, a) for k in range(p) for a in vis)
                if same < 0.5 * p * len(vis):
                    continue
                sc = score(L, side, period_fill(L, side, p), vis)
                # A shorter period wins ties: fewer lines carried out.
                if sc < best[0] - 0.5:
                    best = (sc, p)
            if best[1] and best[0] < base * 0.6:
                rows.append((lid, side, best[1], mdir, round(base, 1), round(best[0], 1)))
                print(f'{mdir:44s} {side} period {best[1]}  jump {base:5.1f} -> {best[0]:5.1f}')
    with open(OUT, 'w') as f:
        f.write('/* Generated by 3ds_port/scripts/gen_edge_fill.py. Do not edit. */\n\n')
        f.write('/* Sides drawn on as their last rows repeated, not as the border:\n')
        f.write(' * layout, side (0 north, 1 south, 2 west, 3 east), period. */\n')
        f.write('static const struct CtrEdgeFill sCtrEdgeFills[] = {\n')
        for lid, side, p, mdir, a, b in rows:
            f.write(f'    {{{lid}, {SIDES.index(side)}, {p}}}, // {mdir}: jump {a} -> {b}\n')
        if not rows:
            f.write('    {0, 0, 0},\n')
        f.write('};\n')
    print(len(rows), 'sides')

if __name__ == '__main__':
    main()
