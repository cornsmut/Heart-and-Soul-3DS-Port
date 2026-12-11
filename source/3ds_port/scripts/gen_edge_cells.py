#!/usr/bin/env python3
"""Cells past a map's edge drawn as the map going on, for the spots marked as
looking wrong on the map-edge gallery (edge_marks.txt, cluster ids from
edge_audit.py).

Each marked spot is the filler (the border block) the 3DS shows past an edge.
Its cells are drawn instead as the map's own edge rows (or columns) repeated
outwards, with the repeat length - 1 to 4 lines - picked per side as the one
that looks most continuous across the edge. Cells beside it past the same
edge that the GBA could see are drawn the same way, so the two don't meet in
a seam. Written as views (like the gatehouse views) to
src/data/ctr_edge_cells.h; with --preview, a before/after sheet as well.

Run from the repository root: gen_edge_cells.py [--preview out.png]
"""
import collections, json, os, sys
import numpy as np

sys.path.insert(0, os.path.dirname(__file__))
import edge_audit as EA

MARKS = os.path.join(os.path.dirname(__file__), 'edge_marks.txt')
OUT = 'src/data/ctr_edge_cells.h'
MAXP = 4

def img(L, mid):
    return np.asarray(EA.mtimg(L, mid)).astype(int)

def border_cells(m, L, per, ctr):
    """Past-the-edge cells the 3DS sees that the port draws as the border."""
    cells = set()
    P = EA.PAD
    ys, xs = np.nonzero(ctr)
    for by, bx in zip(ys, xs):
        x, y = int(bx) - P, int(by) - P
        if 0 <= x < L.W and 0 <= y < L.H:
            continue
        if EA.drawn(m, L, per, x, y)[2] == 'border':
            cells.add((x, y))
    return cells

def clusters_of(cells, band):
    """edge_audit's clusters: band cells drawn as border, 4-connected, largest
    first."""
    left = set(c for c in cells if band(c))
    out = []
    while left:
        st = left.pop(); comp = [st]; q = [st]
        while q:
            cx, cy = q.pop()
            for n in ((cx + 1, cy), (cx - 1, cy), (cx, cy + 1), (cx, cy - 1)):
                if n in left:
                    left.remove(n); comp.append(n); q.append(n)
        out.append(comp)
    out.sort(key=len, reverse=True)
    return out

def fold(v, size, p):
    if 0 <= v < size:
        return v
    if v < 0:
        return ((v % p) + p) % p
    return size - p + (v - (size - p)) % p

def fill_at(L, x, y, px, py):
    return L.mid(fold(x, L.W, px), fold(y, L.H, py))

def side_of(L, x, y):
    s = []
    if y < 0: s.append('N')
    if y >= L.H: s.append('S')
    if x < 0: s.append('W')
    if x >= L.W: s.append('E')
    return s

def pick_period(L, side, cells):
    """The repeat length past `side` that jumps least across the edge and on."""
    lines = L.H if side in 'NS' else L.W
    best = None
    for p in range(1, MAXP + 1):
        if p > lines // 2:
            break
        total, n = 0.0, 0
        for x, y in cells:
            if side_of(L, x, y) != [side]:
                continue
            # The cell against the edge and the one beyond it.
            if side == 'N' and y == -1: inner, a, b = (x, 0), (x, -1), (x, -2)
            elif side == 'S' and y == L.H: inner, a, b = (x, L.H - 1), (x, L.H), (x, L.H + 1)
            elif side == 'W' and x == -1: inner, a, b = (0, y), (-1, y), (-2, y)
            elif side == 'E' and x == L.W: inner, a, b = (L.W - 1, y), (L.W, y), (L.W + 1, y)
            else: continue
            pp = dict(N=(1, p), S=(1, p), W=(p, 1), E=(p, 1))[side]
            im_in = img(L, L.mid(*inner))
            im_a = img(L, fill_at(L, a[0], a[1], *pp))
            im_b = img(L, fill_at(L, b[0], b[1], *pp))
            for u, v in ((im_in, im_a), (im_a, im_b)):
                if side == 'N': total += np.abs(u[0] - v[15]).mean()
                elif side == 'S': total += np.abs(u[15] - v[0]).mean()
                elif side == 'W': total += np.abs(u[:, 0] - v[:, 15]).mean()
                else: total += np.abs(u[:, 15] - v[:, 0]).mean()
                n += 1
        sc = total / n if n else 1e9
        # A shorter repeat wins near-ties.
        if best is None or sc < best[0] - 0.5:
            best = (sc, p)
    return best[1] if best else 1

def seam(u, v, how):
    """Mean jump between metatile images u and v placed v right of (how='h')
    or below (how='v') u."""
    return np.abs(u[:, 15] - v[:, 0]).mean() if how == 'h' else np.abs(u[15] - v[0]).mean()

def pick_block(L, side, comp):
    """The 2x2 block of the map near this stretch of edge that tiles with
    itself and meets the edge most smoothly: (x, y, ids) - the block's place
    in the map sets its phase."""
    xs = [c[0] for c in comp]; ys = [c[1] for c in comp]
    if side in 'NS':
        a0, a1 = max(0, min(xs) - 2), min(L.W - 2, max(xs) + 2)
        rows = range(0, min(8, L.H - 1)) if side == 'N' else range(max(0, L.H - 9), L.H - 1)
        spots = [(a, r) for a in range(a0, a1 + 1) for r in rows]
    else:
        a0, a1 = max(0, min(ys) - 2), min(L.H - 2, max(ys) + 2)
        cols = range(0, min(8, L.W - 1)) if side == 'W' else range(max(0, L.W - 9), L.W - 1)
        spots = [(c, a) for a in range(a0, a1 + 1) for c in cols]
    seen_b = {}
    for bx, by in spots:
        ids = (L.mid(bx, by), L.mid(bx + 1, by), L.mid(bx, by + 1), L.mid(bx + 1, by + 1))
        solid = all(L.coll(bx + i, by + j) != 0 for i in (0, 1) for j in (0, 1))
        key = (ids, bx % 2, by % 2)
        e = seen_b.setdefault(key, [0, bx, by, solid])
        e[0] += 1
    best = None
    # Past the edge is scenery: a block one can't walk on (trees, rock) when
    # the edge has one; else (open sea) whatever block the edge has most.
    items = [(k, v) for k, v in seen_b.items() if v[3]] or list(seen_b.items())
    for (ids, _, _), (count, bx, by, solid) in items:
        I = [img(L, i) for i in ids]
        # Tiling with itself: across and down, both columns and rows.
        self_j = (seam(I[0], I[1], 'h') + seam(I[1], I[0], 'h') + seam(I[2], I[3], 'h') + seam(I[3], I[2], 'h')
                  + seam(I[0], I[2], 'v') + seam(I[2], I[0], 'v') + seam(I[1], I[3], 'v') + seam(I[3], I[1], 'v')) / 8
        # Meeting the edge where the spot touches it.
        edge_j, n = 0.0, 0
        for x, y in comp:
            if side == 'N' and y == -1 and 0 <= x < L.W: e, how, first = (x, 0), 'v', False
            elif side == 'S' and y == L.H and 0 <= x < L.W: e, how, first = (x, L.H - 1), 'v', True
            elif side == 'W' and x == -1 and 0 <= y < L.H: e, how, first = (0, y), 'h', False
            elif side == 'E' and x == L.W and 0 <= y < L.H: e, how, first = (L.W - 1, y), 'h', True
            else: continue
            f = I[((x - bx) % 2) + 2 * ((y - by) % 2)]
            E = img(L, L.mid(*e))
            edge_j += seam(E, f, how) if first else seam(f, E, how)
            n += 1
        edge_j = edge_j / n if n else 0.0
        sc = edge_j + 2 * self_j - 1.0 * min(count, 20)
        if best is None or sc < best[0]:
            best = (sc, bx, by, ids)
    return best[1:] if best else None

def candidates(L, comp):
    """Ways to draw the spot: A the edge's last lines repeated (the length
    that looks smoothest), B a 2x2 block from near the edge tiled, C the last
    two lines repeated."""
    out = {}
    sides_here = sorted({sd for c in comp for sd in side_of(L, *c)})
    pp = {sd: pick_period(L, sd, comp) for sd in 'NSWE'}
    for name, per_side in (('A', pp), ('C', {sd: 2 for sd in 'NSWE'})):
        f = {}
        for x, y in comp:
            px = per_side['W'] if x < 0 else per_side['E']
            py = per_side['N'] if y < 0 else per_side['S']
            f[(x, y)] = fill_at(L, x, y, px, py)
        out[name] = f
    if all(pp[sd] == 2 for sd in sides_here):
        del out['C']
    blocks = {sd: pick_block(L, sd, comp) for sd in sides_here}
    f = {}
    for x, y in comp:
        sd = side_of(L, x, y)
        dist = {'N': -y, 'S': y - L.H + 1, 'W': -x, 'E': x - L.W + 1}
        b = blocks[min(sd, key=lambda q: -dist[q])] if sd else None
        if b is None:
            continue
        bx, by, ids = b
        f[(x, y)] = ids[((x - bx) % 2) + 2 * ((y - by) % 2)]
    out['B'] = f
    # D: the map's commonest solid 2x2 block (its trees, its rock), tiled in
    # the phase it has on the map - the scenery the map is made of, rather
    # than whatever stands at the edge.
    counts = {}
    for by in range(L.H - 1):
        for bx in range(L.W - 1):
            if all(L.coll(bx + i, by + j) != 0 for i in (0, 1) for j in (0, 1)):
                ids = (L.mid(bx, by), L.mid(bx + 1, by), L.mid(bx, by + 1), L.mid(bx + 1, by + 1))
                key = (ids, bx % 2, by % 2)
                e = counts.setdefault(key, [0, bx, by])
                e[0] += 1
    if counts:
        (ids, _, _), (cnt, bx, by) = max(counts.items(), key=lambda kv: kv[1][0])
        if cnt >= 4:
            f = {}
            for x, y in comp:
                f[(x, y)] = ids[((x - bx) % 2) + 2 * ((y - by) % 2)]
            out['D'] = f
    return out

def fill_score(m, L, per, comp, fill):
    """How seamless a fill looks: the mean pixel jump across every edge
    between a filled cell and its neighbour (filled, or the map's own)."""
    total, n = 0.0, 0
    cache = {}
    def im(x, y):
        if (x, y) in fill:
            k = ('f', fill[(x, y)])
        else:
            DL, mid, how = EA.drawn(m, L, per, x, y)
            if how == 'border' and (x, y) not in comp:
                return None
            k = (DL.id, mid)
        if k not in cache:
            cache[k] = np.asarray(EA.mtimg(L if k[0] == 'f' else EA.layout(k[0]), k[1])).astype(int)
        return cache[k]
    for x, y in comp:
        a = im(x, y)
        if a is None:
            continue
        for dx, dy, how in ((1, 0, 'h'), (0, 1, 'v')):
            b = im(x + dx, y + dy)
            if b is None:
                continue
            total += seam(a, b, how); n += 1
        # Also the neighbour on the other side, when it isn't in comp (the map).
        for dx, dy, how in ((-1, 0, 'h'), (0, -1, 'v')):
            if (x + dx, y + dy) in comp:
                continue
            b = im(x + dx, y + dy)
            if b is None:
                continue
            total += seam(b, a, how); n += 1
    return total / n if n else 1e9

def auto_choice(m, L, per, comp, fills):
    """The candidate that looks most seamless; the border itself competes."""
    # The spot was marked as looking wrong, so the border itself is out.
    best = None
    for name in ('A', 'B', 'C', 'D'):
        f = fills.get(name)
        if not f:
            continue
        sc = fill_score(m, L, per, comp, f)
        if best is None or sc < best[1] - 0.5:
            best = (name, sc)
    return best or ('keep', 0.0)

AUTO = {}
CHOICES = os.path.join(os.path.dirname(__file__), 'edge_choices.txt')
# Spots laid out by hand (edge_hand_spots.txt): "<map dir>#<n> x0 y0 x1 y1",
# a rectangle of cells in map coordinates, inside the map or past its edge,
# drawn only (collision is the map's own) and painted on the edge editor page.
# Their views come first, so they win over a marked spot's where both cover a
# cell, and over a neighbouring map's cells drawn there.
HAND = os.path.join(os.path.dirname(__file__), 'edge_hand_spots.txt')
HAND_IDS = set()
HAND_STAND = {}    # hand spot -> where to stand to see it (edge_hand_spots.txt "@x,y")
DRAWN_VIEWS = {}   # layout -> {(x, y): metatile} the marked spots' views draw

def tileset_metatiles(L, have):
    """The layout's metatiles of distinct pictures, but those in `have` and
    the empty (all one colour) ones."""
    P, S = EA.tileset(L.l['primary_tileset']), EA.tileset(L.l['secondary_tileset'])
    if not P or not S:
        return set()
    nmp = 512 if L.l.get('layout_version') == 'emerald' else 640
    count = nmp + len(S[2]) // 8
    seen = {EA.mtimg(L, v).tobytes() for v in have}
    out = set()
    for mid in list(range(min(nmp, len(P[2]) // 8))) + list(range(nmp, count)):
        im = EA.mtimg(L, mid)
        if len(set(im.get_flattened_data() if hasattr(im, "get_flattened_data") else im.getdata())) <= 1:
            continue
        b = im.tobytes()
        if b in seen:
            continue
        seen.add(b)
        out.add(mid)
    return out

def main():
    choices = {}
    if os.path.exists(CHOICES):
        for line in open(CHOICES):
            p_ = line.split()
            if len(p_) >= 2 and p_[1] in ('A', 'B', 'C', 'D', 'keep'):
                choices[p_[0]] = p_[1]
    painted = {}
    if '--painted' in sys.argv:
        pdir = sys.argv[sys.argv.index('--painted') + 1]
        for fn in os.listdir(pdir):
            if fn.endswith('.json'):
                doc = json.load(open(os.path.join(pdir, fn)))
                doc = doc.get('data', doc)   # as the store tool saves it
                if 'paintText' in doc:       # the page stores its cells as text
                    doc['paint'] = json.loads(doc['paintText'] or '{}')
                stem = fn[:-5]
                sid = stem[:stem.rfind('_')] + '#' + stem[stem.rfind('_') + 1:]
                painted[sid] = doc
        print(len(painted), 'painted spots')
    marks = {}
    for line in open(MARKS):
        line = line.split()[0] if line.strip() else ''
        if '#' in line:
            mdir, k = line.split('#')
            marks.setdefault(mdir, set()).add(int(k))
    views, previews = [], []
    for mdir in sorted(marks):
        m = EA.BYDIR.get(mdir)
        if not m:
            print('no map', mdir); continue
        L = EA.layout(m['layout'])
        seen = EA.reach(m, L)
        per = EA.edge_periods(m, L, seen)
        gba = EA.dilate(seen, EA.GBA_UP, EA.GBA_DOWN, EA.GBA_SIDE)
        ctr = EA.dilate(seen, EA.CTR_UP, EA.CTR_DOWN, EA.CTR_SIDE)
        P = EA.PAD
        cells = border_cells(m, L, per, ctr)
        band = lambda c: not gba[c[1] + P, c[0] + P]
        cl = clusters_of(cells, band)
        for k in sorted(marks[mdir]):
            if k >= len(cl):
                print('no cluster', mdir, k); continue
            comp = set(cl[k])
            # And the border cells joined to it past the same edges, seen by
            # the GBA or not.
            sides = {s for c in comp for s in side_of(L, *c)}
            q = list(comp)
            while q:
                cx, cy = q.pop()
                for n in ((cx + 1, cy), (cx - 1, cy), (cx, cy + 1), (cx, cy - 1)):
                    if n in cells and n not in comp and set(side_of(L, *n)) <= sides:
                        comp.add(n); q.append(n)
            fills = candidates(L, comp)
            sid = f'{mdir}#{k}'
            choice = choices.get(sid)
            auto = None
            if choice is None and '--auto' in sys.argv:
                auto = auto_choice(m, L, per, comp, fills)
                choice = auto[0] if auto[0] != 'keep' else None
            fill = fills.get(choice, {}) if choice and choice != 'keep' else {}
            pp = (choice or 'keep') + (f' (auto {auto[1]:.1f})' if auto else '')
            # Painted on the edge editor page (--painted <dir> of its saved
            # documents): those cells win, whatever the choice.
            if sid in painted:
                doc = painted[sid]
                if doc.get('status') == 'skip':
                    print(f'{sid}: left for hand work')
                fill = dict(fill)
                for key, v in (doc.get('paint') or {}).items():
                    x, y = (int(t) for t in key.split(','))
                    if (x, y) in comp:
                        fill[(x, y)] = int(v)
                pp = (pp or '') + ' +painted' if fill else pp
            x0 = min(c[0] for c in comp); x1 = max(c[0] for c in comp)
            y0 = min(c[1] for c in comp); y1 = max(c[1] for c in comp)
            if fill:
                views.append((m['layout'], mdir, k, x0, y0, x1 - x0 + 1, y1 - y0 + 1,
                              [fill.get((x, y), 0xFFFF) for y in range(y0, y1 + 1) for x in range(x0, x1 + 1)], pp))
            previews.append((m, L, per, comp, fills, seen, f'{mdir}#{k}'))
            AUTO[sid] = choice or 'keep'
            print(f'{mdir}#{k}: {len(comp)} cells, choice {choice}')
    hand_views = []
    if os.path.exists(HAND):
        for line in open(HAND):
            p_ = line.split('//')[0].split()
            stand = None
            if p_ and p_[-1].startswith('@'):
                stand = tuple(int(v) for v in p_.pop()[1:].split(','))
            if len(p_) != 5 or '#' not in p_[0]:
                continue
            sid = p_[0]
            mdir = sid.split('#')[0]
            k = int(sid.split('#')[1])
            x0, y0, x1, y1 = (int(v) for v in p_[1:])
            m = EA.BYDIR.get(mdir)
            if not m:
                print('no map', mdir); continue
            L = EA.layout(m['layout'])
            seen = EA.reach(m, L)
            per = EA.edge_periods(m, L, seen)
            comp = {(x, y) for y in range(y0, y1 + 1) for x in range(x0, x1 + 1)}
            fill = {}
            if sid in painted:
                for key, v in (painted[sid].get('paint') or {}).items():
                    x, y = (int(t) for t in key.split(','))
                    if (x, y) in comp:
                        fill[(x, y)] = int(v)
            if fill:
                hand_views.append((m['layout'], mdir, k, x0, y0, x1 - x0 + 1, y1 - y0 + 1,
                                   [fill.get((x, y), 0xFFFF) for y in range(y0, y1 + 1) for x in range(x0, x1 + 1)],
                                   'by hand +painted'))
            HAND_IDS.add(sid)
            if stand:
                HAND_STAND[sid] = stand
            AUTO[sid] = 'keep'
            previews.append((m, L, per, comp, {}, seen, sid))
            print(f'{sid}: hand spot, {len(comp)} cells, {len(fill)} painted')
    for v in hand_views + views:   # hand spots' first: theirs win
        lid, _, _, vx, vy, vw, vh, vc, _ = v
        for r in range(vh):
            for c in range(vw):
                if vc[r * vw + c] != 0xFFFF:
                    DRAWN_VIEWS.setdefault(lid, {}).setdefault((vx + c, vy + r), vc[r * vw + c])
    views = hand_views + views
    with open(OUT, 'w') as f:
        f.write('/* Generated by 3ds_port/scripts/gen_edge_cells.py. Do not edit. */\n\n')
        for i, (lid, mdir, k, x, y, w, h, cells, pp) in enumerate(views):
            f.write(f'static const u16 sCtrEdgeCells{i}[] = {{ // {mdir}#{k}\n')
            for r in range(h):
                f.write('    ' + ', '.join('0x%04x' % v for v in cells[r * w:(r + 1) * w]) + ',\n')
            f.write('};\n')
        if not views:
            f.write('static const u16 sCtrEdgeCellsNone[] = {0xffff};\n')
        f.write('\nstatic const struct CtrGateView sCtrEdgeViews[] = {\n')
        for i, (lid, mdir, k, x, y, w, h, cells, pp) in enumerate(views):
            f.write(f'    {{{lid}, {x}, {y}, {w}, {h}, sCtrEdgeCells{i}}}, // {mdir}#{k} ({pp})\n')
        if not views:
            f.write('    {0xFFFF, 0, 0, 1, 1, sCtrEdgeCellsNone},\n')
        f.write('};\n')
        # The views painted by hand come first: these many.
        f.write(f'\n#define CTR_EDGE_HAND_VIEWS {len(hand_views)}\n')
    print(len(views), 'views,', sum(sum(v != 0xFFFF for v in vw[7]) for vw in views), 'cells')
    if '--editor-data' in sys.argv:
        editor_data(previews, sys.argv[sys.argv.index('--editor-data') + 1])
    if '--choices-page' in sys.argv:
        chooser(previews, sys.argv[sys.argv.index('--choices-page') + 1])

def editor_data(items, outdir):
    """Per spot, what the edge editor page needs: a window of the map round
    the spot (ids as drawn now), which cells may be painted, an atlas of
    the metatile images it can show, and where you'd stand to see it."""
    from PIL import Image
    os.makedirs(os.path.join(outdir, 'spots'), exist_ok=True)
    index = []
    for m, L, per, comp, fills, seen, sid in items:
        x0 = min(c[0] for c in comp) - 1; x1 = max(c[0] for c in comp) + 1
        y0 = min(c[1] for c in comp) - 1; y1 = max(c[1] for c in comp) + 1
        # Reach into the map far enough to show the edge rows (6) and a
        # bit more, but not the whole of a big map.
        M = 6
        x0 = min(x0, max(0, min(c[0] for c in comp if c[0] >= 0) if any(c[0] >= 0 for c in comp) else 0) - M)
        x0 = max(x0, min(c[0] for c in comp) - 1)
        if any(c[0] < 0 for c in comp): x1 = max(x1, M - 1)
        if any(c[0] >= L.W for c in comp): x0 = min(x0, L.W - M)
        if any(c[1] < 0 for c in comp): y1 = max(y1, M - 1)
        if any(c[1] >= L.H for c in comp): y0 = min(y0, L.H - M)
        sy_, sx_ = np.nonzero(seen)
        best = None
        # A map you only reach by a warp's script (Birth Island) has no
        # standable cells found: a hand spot says where to stand anyway.
        for (qx, qy) in (list(comp)[:: max(1, len(comp) // 200)] if sid not in HAND_STAND and len(sx_) else []):
            dd = (sx_ - qx) ** 2 + (sy_ - qy) ** 2
            k = int(np.argmin(dd))
            if best is None or dd[k] < best[0]:
                best = (int(dd[k]), (int(sx_[k]), int(sy_[k])))
        if sid in HAND_STAND:
            best = (0, HAND_STAND[sid])
        stx, sty = best[1]
        # The whole 3DS view from where you stand is in the window.
        x0 = min(x0, stx - 12); x1 = max(x1, stx + 12); y0 = min(y0, sty - 7); y1 = max(y1, sty + 7)
        x0 = max(x0, -EA.PAD); y0 = max(y0, -EA.PAD)
        x1 = min(x1, L.W + EA.PAD - 1); y1 = min(y1, L.H + EA.PAD - 1)
        W, H = x1 - x0 + 1, y1 - y0 + 1
        # What the port draws now: the chosen fill (edge_choices.txt / --auto)
        # over the plain drawing, so the page paints on top of the build.
        chosen = fills.get(AUTO.get(sid), {}) if AUTO.get(sid) not in (None, 'keep') else {}
        if sid in HAND_IDS:
            # Under a hand spot, what the other spots' views draw there now.
            chosen = DRAWN_VIEWS.get(m['layout'], {})
        ids, mask = [], []
        for y in range(y0, y1 + 1):
            for x in range(x0, x1 + 1):
                DL, mid, how = EA.drawn(m, L, per, x, y)
                if (x, y) in chosen:
                    DL, mid = L, chosen[(x, y)]
                # Under a hand spot, a neighbour's tile from the primary
                # tileset both maps share is the current map's own: the same
                # picture, and one that can be picked and painted with.
                if (sid in HAND_IDS and DL is not L and DL.l['primary_tileset'] == L.l['primary_tileset']
                        and mid < (512 if L.l.get('layout_version') == 'emerald' else 640)):
                    DL = L
                ids.append(mid if DL is L else 0x8000 | mid)   # a neighbour's: shown, not pickable
                mask.append(1 if (x, y) in comp else 0)
        own = sorted({i for i in ids if i < 0x8000})
        # The palette: tiles of this layout seen in the window, plus the
        # map's tiles near its edges (anything the fills might use).
        extra = set()
        for (fx, fy), v in list(fills.get('A', {}).items()) + list(fills.get('B', {}).items()) + list(fills.get('C', {}).items()):
            extra.add(v)
        if sid in HAND_IDS:
            # A hand spot can take any of the map's own metatiles.
            extra |= {L.mid(x, y) for y in range(L.H) for x in range(L.W)}
            # And every other metatile its two tilesets hold, one of each
            # picture, the empty ones left out: a tile the map never uses
            # (a tree's top over grass) can be what the spot needs.
            extra |= tileset_metatiles(L, set(extra))
        pal = sorted(set(own) | extra)
        nbr = sorted({i & 0x7FFF for i in ids if i >= 0x8000})
        cols = 16
        atlas = Image.new('RGB', (cols * 16, ((len(pal) + len(nbr) + cols - 1) // cols) * 16), (0, 0, 0))
        slot = {}
        for n, mid in enumerate(pal):
            atlas.paste(EA.mtimg(L, mid), ((n % cols) * 16, (n // cols) * 16)); slot[mid] = n
        # Neighbour maps' tiles: drawn with the neighbour's layout.
        nmaps = {}
        for y in range(y0, y1 + 1):
            for x in range(x0, x1 + 1):
                DL, mid, how = EA.drawn(m, L, per, x, y)
                if DL is not L: nmaps[mid] = DL
        for n, mid in enumerate(nbr, len(pal)):
            atlas.paste(EA.mtimg(nmaps[mid], mid), ((n % cols) * 16, (n // cols) * 16)); slot[0x8000 | mid] = n
        fn = sid.replace('#', '_')
        atlas.save(os.path.join(outdir, 'spots', fn + '.png'))
        cells = [slot[i] for i in ids]
        # Fill suggestions as slot indexes, for one-click use on the page.
        sugg = {}
        for name, f in fills.items():
            sugg[name] = {f'{x},{y}': slot[v] for (x, y), v in f.items() if v in slot}
        json.dump(dict(id=sid, map=m['_dir'], layout=m['layout'], x0=x0, y0=y0, w=W, h=H, mapW=L.W, mapH=L.H,
                       cells=cells, mask=mask, palette=[int(v) for v in pal], nslots=len(pal) + len(nbr),
                       cols=cols, stand=best[1], suggest=sugg),
                  open(os.path.join(outdir, 'spots', fn + '.json'), 'w'), separators=(',', ':'))
        index.append(dict(id=sid, map=m['_dir'].replace('_hns', ''), file=fn, cells=len(comp)))
    json.dump(index, open(os.path.join(outdir, 'index.json'), 'w'))


def chooser(items, outdir):
    """3DS views of each spot as drawn now and with each candidate, for the
    page that picks one."""
    from PIL import Image, ImageDraw
    os.makedirs(outdir, exist_ok=True)
    data = []
    for m, L, per, comp, fills, seen, sid in items:
        sy_, sx_ = np.nonzero(seen)
        best = None
        for (qx, qy) in list(comp)[:: max(1, len(comp) // 200)]:
            dd = (sx_ - qx) ** 2 + (sy_ - qy) ** 2
            k = int(np.argmin(dd))
            if best is None or dd[k] < best[0]:
                best = (int(dd[k]), (qx, qy), (int(sx_[k]), int(sy_[k])))
        (qx, qy), stand = best[1], best[2]
        vcx = stand[0] + max(-12, min(12, qx - stand[0])) // 2
        vcy = stand[1] + max(-7, min(7, qy - stand[1])) // 2
        vx0, vy0 = vcx - 12, vcy - 7
        names = ['now'] + sorted(fills)
        strip = Image.new('RGB', (400, 240 * len(names)))
        for n, name in enumerate(names):
            fill = fills.get(name, {})
            for j in range(15):
                for i in range(25):
                    x, y = vx0 + i, vy0 + j
                    if (x, y) in fill:
                        t = EA.mtimg(L, fill[(x, y)])
                    else:
                        DL, mid, how = EA.drawn(m, L, per, x, y)
                        t = EA.mtimg(DL, mid)
                    strip.paste(t, (i * 16, n * 240 + j * 16))
            d = ImageDraw.Draw(strip, 'RGBA')
            px_, py_ = stand[0] - vx0, stand[1] - vy0
            d.rectangle([(px_ - 7) * 16 - 8, n * 240 + (py_ - 5) * 16, (px_ + 8) * 16 + 8, n * 240 + (py_ + 5) * 16 + 8],
                        outline=(255, 255, 0, 200), width=2)
        fn = sid.replace('#', '_') + '.jpg'
        strip.save(os.path.join(outdir, fn), quality=75)
        data.append(dict(id=sid, map=m['_dir'].replace('_hns', ''), file=fn, options=names[1:]))
    for d in data:
        d['auto'] = AUTO.get(d['id'])
    json.dump(data, open(os.path.join(outdir, 'choices.json'), 'w'))

def preview(items, path):
    from PIL import Image, ImageDraw
    W, H = 20, 12
    sheet = Image.new('RGB', (2 * W * 16 + 8, len(items) * (H * 16 + 14)), (30, 30, 30))
    d = ImageDraw.Draw(sheet)
    for n, (m, L, per, comp, fill) in enumerate(items):
        # A window on the spot's middle, reaching into the map.
        cx = sorted(c[0] for c in comp)[len(comp) // 2]
        cy = sorted(c[1] for c in comp)[len(comp) // 2]
        vx0, vy0 = cx - W // 2, cy - H // 2
        top = n * (H * 16 + 14)
        d.text((2, top), f'{m["_dir"]}', fill=(255, 255, 0))
        for k in range(2):
            for j in range(H):
                for i in range(W):
                    x, y = vx0 + i, vy0 + j
                    if k and (x, y) in fill:
                        t = EA.mtimg(L, fill[(x, y)])
                    else:
                        DL, mid, how = EA.drawn(m, L, per, x, y)
                        t = EA.mtimg(DL, mid)
                    sheet.paste(t, (k * (W * 16 + 8) + i * 16, top + 12 + j * 16))
    sheet.save(path)

if __name__ == '__main__':
    main()
