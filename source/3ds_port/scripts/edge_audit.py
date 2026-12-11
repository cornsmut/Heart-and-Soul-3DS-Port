#!/usr/bin/env python3
"""Map edge audit for the HnS 3DS port.

For every map, the cells the 3DS's wider view (25x15 tiles round the player)
shows from somewhere the player can stand, and the GBA's (15x10) never does,
and what the port draws there - emulating fieldmap.c's
MapGridGetCameraDrawMetatileAt: gate views, the edge's repeating rows past an
unconnected side the GBA never saw, connected maps, else the border block.

Reported:
  BORDER   cells past the map's edge drawn as its border block (not black):
           the repeating filler the GBA never showed.
  CORNER   the same past a connection's end - beside the neighbour, outside
           both maps.
Images of each finding (the 3DS-only band shaded, the GBA's reach outlined)
are written for review.

Run from the repository root: edge_audit.py <out dir>
"""
import collections, glob, json, os, re, struct, sys
import numpy as np
from PIL import Image, ImageDraw


# The views, as the port's: the GBA's reach (CTR_GBA_REACH_*: partly scrolled
# rows included) and the 3DS's (12 columns each side plus a scrolling one,
# 7 rows up and 7 down plus one).
GBA_UP, GBA_DOWN, GBA_SIDE = 6, 5, 8
CTR_UP, CTR_DOWN, CTR_SIDE = 8, 8, 13
PAD = 16

LAYOUTS = {l['id']: l for l in json.load(open('data/layouts/layouts.json'))['layouts'] if 'id' in l}
MAPS, BYDIR = {}, {}
for f in glob.glob('data/maps/*/map.json'):
    m = json.load(open(f))
    m['_dir'] = os.path.basename(os.path.dirname(f))
    MAPS[m['id']] = m
    BYDIR[m['_dir']] = m

# Gate views: layout -> list of (x, y, w, h, cells).
GATES = collections.defaultdict(list)
gv = open('src/data/ctr_gate_views.h').read()
arrays = {}
for name, body in re.findall(r'static const u16 (sCtrGateView\d+)\[\] = \{(.*?)\};', gv, re.S):
    arrays[name] = [int(v, 16) for v in re.findall(r'0x[0-9a-fA-F]+', body)]
for lay, x, y, w, h, name in re.findall(r'\{(LAYOUT_\w+), (-?\d+), (-?\d+), (\d+), (\d+), (sCtrGateView\d+)\}', gv):
    GATES[lay].append((int(x), int(y), int(w), int(h), arrays[name]))

LISTED_FILLS = []
if os.path.exists('src/data/ctr_edge_fill.h') and os.environ.get('EDGE_AUDIT_NO_FILLS') != '1':
    LISTED_FILLS = [(lid, int(si), int(p)) for lid, si, p in
                    re.findall(r'\{(LAYOUT_\w+), (\d), (\d)\}', open('src/data/ctr_edge_fill.h').read())]

def gate_cell(lay, x, y):
    for gx, gy, w, h, cells in GATES.get(lay, []):
        cx, cy = x - gx, y - gy
        if 0 <= cx < w and 0 <= cy < h and cells[cy * w + cx] != 0xFFFF:
            return True
    return False

class Layout:
    def __init__(self, lid):
        l = LAYOUTS[lid]
        self.id = lid
        self.W, self.H = l['width'], l['height']
        self.g = np.array(struct.unpack('<%dH' % (self.W * self.H), open(l['blockdata_filepath'], 'rb').read()),
                          dtype=np.uint16).reshape(self.H, self.W)
        b = open(l['border_filepath'], 'rb').read()
        self.border = struct.unpack('<%dH' % (len(b) // 2), b)
        self.bw, self.bh = l.get('border_width', 2), l.get('border_height', 2)
        self.l = l
    def mid(self, x, y):
        return int(self.g[y, x]) & 0x3FF
    def coll(self, x, y):
        return (int(self.g[y, x]) >> 10) & 3

_layouts = {}
def layout(lid):
    if lid not in _layouts:
        _layouts[lid] = Layout(lid)
    return _layouts[lid]

# Metatile behaviours that matter for walking (constants/metatile_behaviors.h).
MB = {}
_mbh = open('include/constants/metatile_behaviors.h').read()
for n, name in enumerate(re.findall(r'^\s+(MB_\w+),?', _mbh, re.M)):
    MB[name] = n
IMPASSABLE = {MB['MB_IMPASSABLE_EAST']: {'E'}, MB['MB_IMPASSABLE_WEST']: {'W'}, MB['MB_IMPASSABLE_NORTH']: {'N'},
              MB['MB_IMPASSABLE_SOUTH']: {'S'}, MB['MB_IMPASSABLE_NORTHEAST']: {'N', 'E'},
              MB['MB_IMPASSABLE_NORTHWEST']: {'N', 'W'}, MB['MB_IMPASSABLE_SOUTHEAST']: {'S', 'E'},
              MB['MB_IMPASSABLE_SOUTHWEST']: {'S', 'W'}, MB['MB_IMPASSABLE_SOUTH_AND_NORTH']: {'S', 'N'},
              MB['MB_IMPASSABLE_WEST_AND_EAST']: {'W', 'E'}}
WATER = {MB[n] for n in ('MB_POND_WATER', 'MB_INTERIOR_DEEP_WATER', 'MB_DEEP_WATER', 'MB_OCEAN_WATER',
                         'MB_SOOTOPOLIS_DEEP_WATER', 'MB_EASTWARD_CURRENT', 'MB_WESTWARD_CURRENT',
                         'MB_NORTHWARD_CURRENT', 'MB_SOUTHWARD_CURRENT', 'MB_WATERFALL', 'MB_NO_SURFACING',
                         'MB_SEAWEED', 'MB_SEAWEED_NO_SURFACING') if n in MB}
JUMP = {MB['MB_JUMP_EAST']: 'E', MB['MB_JUMP_WEST']: 'W', MB['MB_JUMP_NORTH']: 'N', MB['MB_JUMP_SOUTH']: 'S'}
OPP = {'N': 'S', 'S': 'N', 'W': 'E', 'E': 'W'}
STEP = {'N': (0, -1), 'S': (0, 1), 'W': (-1, 0), 'E': (1, 0)}

_attrs = {}
def behaviours(L):
    """metatile id -> behaviour for a layout."""
    if L.id in _attrs:
        return _attrs[L.id]
    emerald = L.l.get('layout_version') == 'emerald'
    frlg = L.l.get('layout_version') == 'frlg'
    nmp = 512 if emerald else 640
    out = {}
    for base, name in ((0, L.l['primary_tileset']), (nmp, L.l['secondary_tileset'])):
        d = tsdir(name)
        if d is None or not os.path.exists(d + '/metatile_attributes.bin'):
            continue
        raw = open(d + '/metatile_attributes.bin', 'rb').read()
        if frlg:
            vals = struct.unpack('<%dI' % (len(raw) // 4), raw)
            for i, v in enumerate(vals):
                out[base + i] = v & 0x1FF
        else:
            vals = struct.unpack('<%dH' % (len(raw) // 2), raw)
            for i, v in enumerate(vals):
                out[base + i] = v & 0xFF
    _attrs[L.id] = out
    return out

def reach(m, L):
    """Cells the player can get to, walking (or surfing) from the map's warps
    and connected edges: collision, elevation changes, one-way ledges and
    the directional walls are respected, as the game's GetCollisionAtCoords
    does. CtrEdgeFindReach in the port is the plain version of this."""
    beh = behaviours(L)
    seen = np.zeros((L.H, L.W), bool)
    q = collections.deque()
    def elev(x, y):
        return (int(L.g[y, x]) >> 12) & 15
    def b(x, y):
        return beh.get(L.mid(x, y), 0)
    def inside(x, y):
        return 0 <= x < L.W and 0 <= y < L.H
    def start(x, y):
        if inside(x, y) and not seen[y, x] and L.coll(x, y) == 0 and b(x, y) not in JUMP:
            seen[y, x] = True
            q.append((x, y))
    def step(x, y, d):
        dx, dy = STEP[d]
        nx, ny = x + dx, y + dy
        if not inside(nx, ny):
            return
        if d in IMPASSABLE.get(b(x, y), ()) or OPP[d] in IMPASSABLE.get(b(nx, ny), ()):
            return
        if L.coll(nx, ny) != 0:
            return
        ea, eb = elev(x, y), elev(nx, ny)
        # Surfing on and off water changes the elevation itself.
        water = b(x, y) in WATER or b(nx, ny) in WATER
        if not water and ea != eb and ea != 0 and eb != 0 and ea != 15 and eb != 15:
            return
        if b(nx, ny) in JUMP:
            # A ledge: jumped over in its own direction only, landing beyond.
            if JUMP[b(nx, ny)] != d:
                return
            nx, ny = nx + dx, ny + dy
            if not inside(nx, ny) or L.coll(nx, ny) != 0 or b(nx, ny) in JUMP:
                return
        if not seen[ny, nx]:
            seen[ny, nx] = True
            q.append((nx, ny))
    for w in m.get('warp_events', []):
        for dx, dy in ((0, 0), (0, 1), (0, -1), (1, 0), (-1, 0)):
            start(w['x'] + dx, w['y'] + dy)
    for c in m.get('connections') or []:
        d = c['direction']
        if d in ('up', 'down'):
            for a_ in range(L.W):
                start(a_, 0 if d == 'up' else L.H - 1)
        elif d in ('left', 'right'):
            for a_ in range(L.H):
                start(0 if d == 'left' else L.W - 1, a_)
    while q:
        x, y = q.popleft()
        for d in 'NSWE':
            step(x, y, d)
    return seen

def reach_plain(m, L):
    """The port's own flood (CtrEdgeFindReach): collision only."""
    seen = np.zeros((L.H, L.W), bool)
    q = collections.deque()
    def add(x, y):
        if 0 <= x < L.W and 0 <= y < L.H and not seen[y, x] and L.coll(x, y) == 0:
            seen[y, x] = True
            q.append((x, y))
    for w in m.get('warp_events', []):
        for dx, dy in ((0, 0), (0, 1), (0, -1), (1, 0), (-1, 0)):
            add(w['x'] + dx, w['y'] + dy)
    for c in m.get('connections') or []:
        d = c['direction']
        if d in ('up', 'down'):
            for a in range(L.W):
                add(a, 0 if d == 'up' else L.H - 1)
        elif d in ('left', 'right'):
            for a in range(L.H):
                add(0 if d == 'left' else L.W - 1, a)
    while q:
        x, y = q.popleft()
        add(x + 1, y); add(x - 1, y); add(x, y + 1); add(x, y - 1)
    return seen

def dilate(mask, up, down, side):
    """Cells within [x-side, x+side] x [y-up, y+down] of a set cell, on a grid
    padded by PAD all round."""
    H, W = mask.shape
    big = np.zeros((H + 2 * PAD, W + 2 * PAD), bool)
    big[PAD:PAD + H, PAD:PAD + W] = mask
    out = np.zeros_like(big)
    # Separable: rows, then columns.
    rows = np.zeros_like(big)
    for dx in range(-side, side + 1):
        rows |= np.roll(big, dx, axis=1)
    for dy in range(-up, down + 1):
        out |= np.roll(rows, dy, axis=0)
    return out

def edge_periods(m, L, seen):
    """sCtrEdgePeriod: north, south, west, east (CtrEdgeFindPeriod), from the
    port's own plain reach (seen is ignored)."""
    seen = reach_plain(m, L)
    conns = {c['direction'] for c in m.get('connections') or []}
    border_ids = {v & 0x3FF for v in L.border} | {0}
    per = {}
    for side, d in zip('NSWE', ('up', 'down', 'left', 'right')):
        if d in conns:
            per[side] = 0
            continue
        lines = L.H if side in 'NS' else L.W
        length = L.W if side in 'NS' else L.H
        line = (lambda k: k) if side in 'NW' else (lambda k: lines - 1 - k)
        at = (lambda ln, a: L.mid(a, ln)) if side in 'NS' else (lambda ln, a: L.mid(ln, a))
        st = (lambda ln, a: seen[ln, a]) if side in 'NS' else (lambda ln, a: seen[a, ln])
        nearest = -1
        for k in range(lines):
            if any(st(line(k), a) for a in range(length)):
                nearest = k
                break
        r = GBA_UP if side == 'N' else GBA_DOWN if side == 'S' else GBA_SIDE
        p_found = 0
        if nearest >= r and any(at(line(0), a) not in border_ids for a in range(length)):
            for p in range(1, 7):
                if 2 * p > lines:
                    break
                if all(at(line(k), a) == at(line(k + p), a) for k in range(p) for a in range(length)):
                    p_found = p
                    break
        per[side] = p_found
    # The sides gen_edge_fill.py listed for the port.
    for lid, si, p in LISTED_FILLS:
        if lid == m.get('layout') and per['NSWE'[si]] == 0 and ('up', 'down', 'left', 'right')[si] not in conns:
            per['NSWE'[si]] = p
    return per

def neighbour_at(m, L, x, y):
    for c in m.get('connections') or []:
        dm = MAPS.get(c['map'])
        if not dm or dm.get('layout') not in LAYOUTS:
            continue
        N = layout(dm['layout'])
        o, d = c['offset'], c['direction']
        nx, ny = x, y
        if d == 'up': nx -= o; ny += N.H
        elif d == 'down': nx -= o; ny -= L.H
        elif d == 'left': nx += N.W; ny -= o
        elif d == 'right': nx -= L.W; ny -= o
        else: continue
        if 0 <= nx < N.W and 0 <= ny < N.H:
            return dm, N, nx, ny
    return None

# --- metatile images, for the pictures ----------------------------------------
GH = open('src/data/tilesets/graphics.h').read()
def tsdir(name):
    sym = 'gTilesetTiles_' + name.replace('gTileset_', '')
    mm = re.search(sym + r'\[\] = INCBIN_U32\("([^"]+)"', GH)
    if mm:
        return mm.group(1).rsplit('/', 1)[0]
    # Not in graphics.h (Emerald's own General): its folder by name.
    snake = re.sub(r'(?<!^)(?=[A-Z])', '_', name.replace('gTileset_', '')).lower()
    for kind in ('primary', 'secondary'):
        d = f'data/tilesets/{kind}/{snake}'
        if os.path.exists(d + '/tiles.png'):
            return d
    return None
_ts = {}
def tileset(name):
    if name in _ts:
        return _ts[name]
    d = tsdir(name)
    if d is None or not os.path.exists(d + '/tiles.png'):
        _ts[name] = None
        return None
    t = Image.open(d + '/tiles.png'); w = t.size[0] // 8; tp = t.load()
    tiles = [[[tp[(i % w) * 8 + x, (i // w) * 8 + y] & 15 for x in range(8)] for y in range(8)]
             for i in range(w * (t.size[1] // 8))]
    pals = []
    for i in range(16):
        try:
            pals.append([tuple(int(c) for c in s.split()) for s in
                         open(d + '/palettes/%02d.pal' % i).read().split('\n')[3:19]])
        except Exception:
            pals.append([(255, 0, 255)] * 16)
    mt = open(d + '/metatiles.bin', 'rb').read(); mt = struct.unpack('<%dH' % (len(mt) // 2), mt)
    _ts[name] = (tiles, pals, mt)
    return _ts[name]

_mt = {}
def mtimg(L, mid):
    key = (L.id, mid)
    if key in _mt:
        return _mt[key]
    P, S = tileset(L.l['primary_tileset']), tileset(L.l['secondary_tileset'])
    im = Image.new('RGB', (16, 16), (255, 0, 255))
    if P and S:
        emerald = L.l.get('layout_version') == 'emerald'
        NP, NPAL, nmp = (512, 6, 512) if emerald else (640, 7, 640)
        tiles = P[0][:NP] + [[[0] * 8] * 8] * max(0, NP - len(P[0])) + S[0]
        pals = P[1][:NPAL] + S[1][NPAL:]
        mt, base = (P[2], mid) if mid < nmp else (S[2], mid - nmp)
        px = im.load()
        for layer in range(2):
            for q in range(4):
                i = base * 8 + layer * 4 + q
                if i >= len(mt):
                    continue
                e = mt[i]; tid = e & 1023; pal = e >> 12
                if tid >= len(tiles) or pal >= len(pals):
                    continue
                T = tiles[tid]
                for ty in range(8):
                    for tx in range(8):
                        sx = 7 - tx if e & 0x400 else tx
                        sy = 7 - ty if e & 0x800 else ty
                        v = T[sy][sx]
                        if layer and v == 0:
                            continue
                        px[(q % 2) * 8 + tx, (q // 2) * 8 + ty] = pals[pal][v]
    _mt[key] = im
    return im

def is_dark(im):
    a = np.asarray(im).astype(int)
    return a.max() < 48

def fold(v, size, lo, hi, per):
    if 0 <= v < size:
        return v
    p = per[lo if v < 0 else hi]
    if p <= 0:
        return None
    if v < 0:
        return ((v % p) + p) % p
    return size - p + (v - (size - p)) % p

def drawn(m, L, per, x, y):
    """(layout, metatile id) the port draws at x, y, and how: 'map', 'gate',
    'period', 'neighbour' or 'border'."""
    lid = L.id
    for gx, gy, w, h, cells in GATES.get(lid, []):
        cx, cy = x - gx, y - gy
        if 0 <= cx < w and 0 <= cy < h and cells[cy * w + cx] != 0xFFFF:
            v = cells[cy * w + cx]
            return (L, v if v < 0xC000 else 0, 'gate')
    if 0 <= x < L.W and 0 <= y < L.H:
        return (L, L.mid(x, y), 'map')
    fx, fy = fold(x, L.W, 'W', 'E', per), fold(y, L.H, 'N', 'S', per)
    if fx is not None and fy is not None:
        return (L, L.mid(fx, fy), 'period')
    nb = neighbour_at(m, L, x, y)
    if nb:
        return (nb[1], nb[1].mid(nb[2], nb[3]), 'neighbour')
    return (L, L.border[(y % L.bh) * L.bw + (x % L.bw)] & 0x3FF, 'border')

# --- the audit -------------------------------------------------------------------
def main(OUT):
    os.makedirs(OUT, exist_ok=True)
    results = []
    for mdir in sorted(BYDIR):
        if not mdir.endswith('_hns'):
            continue
        m = BYDIR[mdir]
        lid = m.get('layout')
        if lid not in LAYOUTS or not os.path.exists(LAYOUTS[lid].get('blockdata_filepath', '')):
            continue
        L = layout(lid)
        if tileset(L.l['primary_tileset']) is None or tileset(L.l['secondary_tileset']) is None:
            print('no tileset art:', mdir)
            continue
        seen = reach(m, L)
        if not seen.any():
            continue
        gba = dilate(seen, GBA_UP, GBA_DOWN, GBA_SIDE)
        ctr = dilate(seen, CTR_UP, CTR_DOWN, CTR_SIDE)
        band = ctr & ~gba
        per = edge_periods(m, L, seen)
        bad = []
        ys, xs = np.nonzero(band)
        border_dark = all(is_dark(mtimg(L, v & 0x3FF)) for v in L.border)
        for by, bx in zip(ys, xs):
            x, y = int(bx) - PAD, int(by) - PAD
            if 0 <= x < L.W and 0 <= y < L.H:
                continue
            if gate_cell(lid, x, y):
                continue
            ex, ey = x, y
            cont = True
            for v, size, lo, hi, axis in ((ey, L.H, 'N', 'S', 'y'), (ex, L.W, 'W', 'E', 'x')):
                if 0 <= v < size:
                    continue
                p = per[lo if v < 0 else hi]
                if p <= 0:
                    cont = False
            if cont:
                continue
            nb = neighbour_at(m, L, x, y)
            if nb:
                continue
            if border_dark:
                continue
            # Past a connected side: a corner beside the neighbour.
            conns = {c['direction'] for c in m.get('connections') or []}
            side = ('up' if y < 0 else 'down' if y >= L.H else None, 'left' if x < 0 else 'right' if x >= L.W else None)
            kind = 'CORNER' if any(s in conns for s in side if s) else 'BORDER'
            bad.append((x, y, kind))
        if not bad:
            continue
        # Group into clusters (4-connected).
        cells = {(x, y): k for x, y, k in bad}
        clusters = []
        left = set(cells)
        while left:
            st = left.pop(); comp = [st]; q = [st]
            while q:
                cx, cy = q.pop()
                for n in ((cx + 1, cy), (cx - 1, cy), (cx, cy + 1), (cx, cy - 1)):
                    if n in left:
                        left.remove(n); comp.append(n); q.append(n)
            clusters.append(comp)
        clusters.sort(key=len, reverse=True)
        for ci, comp in enumerate(clusters):
            kinds = collections.Counter(cells[c] for c in comp)
            x0 = min(c[0] for c in comp); x1 = max(c[0] for c in comp)
            y0 = min(c[1] for c in comp); y1 = max(c[1] for c in comp)
            # The nearest standable cell from which the 3DS sees it.
            sy_, sx_ = np.nonzero(seen)
            # The flagged cell nearest a standable one, and that standable cell.
            best = None
            for (qx, qy) in comp[:: max(1, len(comp) // 200)]:
                dd = (sx_ - qx) ** 2 + (sy_ - qy) ** 2
                k = int(np.argmin(dd))
                if best is None or dd[k] < best[0]:
                    best = (int(dd[k]), (qx, qy), (int(sx_[k]), int(sy_[k])))
            (qx, qy), stand = best[1], best[2]
            # Look from there towards the cell: the view's centre between them.
            vcx = stand[0] + max(-12, min(12, qx - stand[0])) // 2
            vcy = stand[1] + max(-7, min(7, qy - stand[1])) // 2
            img = f'{mdir}_{ci}.png'
            # The 3DS view from there, with the band shaded and the bad cells red.
            vx0, vy0 = vcx - 12, vcy - 7
            im = Image.new('RGB', (25 * 16, 15 * 16))
            d = ImageDraw.Draw(im, 'RGBA')
            for j in range(15):
                for i in range(25):
                    x, y = vx0 + i, vy0 + j
                    DL, mid, how = drawn(m, L, per, x, y)
                    im.paste(mtimg(DL, mid), (i * 16, j * 16))
                    if (x, y) in cells:
                        d.rectangle([i * 16 + 1, j * 16 + 1, i * 16 + 14, j * 16 + 14], outline=(255, 0, 0, 200))
            # GBA view from the same place.
            px_, py_ = stand[0] - vx0, stand[1] - vy0
            d.rectangle([(px_ - 7) * 16 - 8, (py_ - 5) * 16, (px_ + 8) * 16 + 8, (py_ + 5) * 16 + 8], outline=(255, 255, 0, 255), width=2)
            d.rectangle([px_ * 16, py_ * 16, px_ * 16 + 15, py_ * 16 + 15], outline=(0, 128, 255, 255), width=2)
            im.save(os.path.join(OUT, img))
            # How bad: black cells (a void in sight), and whether the border
            # matches the map's own edge next to it (seamless filler) or not.
            dark = sum(is_dark(mtimg(L, drawn(m, L, per, x, y)[1])) for x, y in comp) / len(comp)
            edge_ids, touching, same = set(), 0, 0
            for x, y in comp:
                nx_, ny_ = min(max(x, 0), L.W - 1), min(max(y, 0), L.H - 1)
                if abs(nx_ - x) + abs(ny_ - y) != 1:
                    continue
                ins = {L.mid(min(max(nx_ + a, 0), L.W - 1), min(max(ny_ + b, 0), L.H - 1))
                       for a in (-1, 0, 1) for b in (-1, 0, 1)}
                touching += 1
                same += drawn(m, L, per, x, y)[1] in ins
            match = same / touching if touching else 1.0
            # The picture across the map's edge: how much the pixel lines on
            # either side of it differ, against how much they differ one line
            # inside the map (a tree cut in half shows; a forest going on doesn't).
            seam_d, base_d = [], []
            for x, y in comp:
                nx_, ny_ = min(max(x, 0), L.W - 1), min(max(y, 0), L.H - 1)
                if abs(nx_ - x) + abs(ny_ - y) != 1:
                    continue
                ix, iy = nx_ - (x - nx_), ny_ - (y - ny_)   # one further in
                if not (0 <= ix < L.W and 0 <= iy < L.H):
                    continue
                out_ = np.asarray(mtimg(L, drawn(m, L, per, x, y)[1])).astype(int)
                edge_ = np.asarray(mtimg(L, L.mid(nx_, ny_))).astype(int)
                in_ = np.asarray(mtimg(L, L.mid(ix, iy))).astype(int)
                if y != ny_:            # above or below
                    o_line = out_[15] if y < ny_ else out_[0]
                    e_line = edge_[0] if y < ny_ else edge_[15]
                    e2 = edge_[15] if y < ny_ else edge_[0]
                    i_line = in_[0] if y < ny_ else in_[15]
                else:
                    o_line = out_[:, 15] if x < nx_ else out_[:, 0]
                    e_line = edge_[:, 0] if x < nx_ else edge_[:, 15]
                    e2 = edge_[:, 15] if x < nx_ else edge_[:, 0]
                    i_line = in_[:, 0] if x < nx_ else in_[:, 15]
                seam_d.append(np.abs(o_line - e_line).mean())
                base_d.append(np.abs(e2 - i_line).mean())
            seam = (np.mean(seam_d) + 4) / (np.mean(base_d) + 4) if seam_d else 1.0
            grade = 'VOID' if dark >= 0.3 else 'SEAM' if seam >= 2.0 else 'OK'
            results.append(dict(map=mdir, layout=lid, kind=kinds.most_common(1)[0][0], cells=len(comp),
                                dark=round(dark, 2), match=round(match, 2), seam=round(float(seam), 2), grade=grade,
                                box=[x0, y0, x1, y1], stand=stand, image=img, size=[L.W, L.H],
                                type=m.get('map_type')))

    json.dump(results, open(os.path.join(OUT, 'edge_findings.json'), 'w'), indent=1)
    print(len(results), 'clusters on', len({r['map'] for r in results}), 'maps')
    print(collections.Counter(r['kind'] for r in results))
    print(collections.Counter(r['grade'] for r in results))

if __name__ == '__main__':
    main(sys.argv[1] if len(sys.argv) > 1 else 'edge_audit')
