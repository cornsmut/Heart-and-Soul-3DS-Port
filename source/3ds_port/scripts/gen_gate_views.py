#!/usr/bin/env python3
"""Generate src/data/ctr_gate_views.h: art drawn where a map runs out.

East-west gatehouses whose far door leads to another map were only ever
drawn on this side: the GBA's view never reached past the building, so the
map runs into forest (or its border, or the neighbouring map's own copy of
the gate) right behind it, some buildings without their far end at all. The
3DS's wider view shows that. For the gates below the building is finished
and the road drawn on past it, in the style of the map's own. Other art that
runs into a map edge with nothing joined on (Route 32's overpass) is drawn on
the same way. Drawn only: the grid, collision and all, is untouched, and none
of those cells can be reached.

Run from the repository root:  python3 3ds_port/scripts/gen_gate_views.py
"""
import json, os, struct

KEEP = 0xffff  # draw what is there

# Metatiles the tilesets hold no copy of, as their 8 tile entries (bottom
# layer, then top); a cell names one as custom(i).
CUSTOM = [
    # Johto South: the gate's west pillar foot, a tree top leaning over it
    # from the left (205's bottom layer, the even column's tree-top half)
    (0x5820, 0x2114, 0x5825, 0x5c05, 0x0006, 0x0007, 0x0016, 0x0017),
    # Johto South: the building's bottom-left corner, the odd column's
    # tree-top half over it (064's bottom layer, 25d's top)
    (0x2105, 0x5106, 0x2115, 0x5116, 0x0407, 0x0000, 0x0417, 0x0416),
]


def custom(i):
    return 0xc000 | i

# A route's road: rows relative to the door, as (even column, odd column).
ROUTE = {-3: (0x024, 0x025),   # tree bottoms
         -2: (0x005, 0x005),   # shrubs
         -1: (0x0d4, 0x0d4),   # path
         0: (0x0dc, 0x0dc),
         1: (0x1e6, 0x271),    # path, tree tops over its lower edge
         2: (0x01a, 0x01b)}    # tree tops
# The National Park's: the forest's last tree bottoms, the fences either side
# of the gate (tree tops over the lower one, as under the building), grass,
# path.
PARK = {-4: (0x024, 0x025), -3: (0x0e7, 0x0e7), -2: (0x010, 0x011), -1: (0x0d4, 0x0d4),
        0: (0x0dc, 0x0dc), 1: (0x0e4, 0x0e4), 2: (0x0d6, 0x0d7)}

# Ecruteak's west gate: its own forest above and below (Route 38's, joined on
# there, is another kind of tree), tree bottoms, shrubs, path, the log fence
# that runs under the building, tree tops and the forest on down.
ECRUTEAK_W = {r: ((0x014, 0x015) if r % 2 else (0x01c, 0x01d)) for r in range(-9, -3)}
ECRUTEAK_W.update({-3: (0x024, 0x025), -2: (0x005, 0x005), -1: (0x0d4, 0x0d4), 0: (0x0dc, 0x0dc),
                   1: (0x0e4, 0x0e4), 2: (0x020, 0x021), 3: (0x01a, 0x01b), 4: (0x202, 0x203)})
ECRUTEAK_W.update({r: ((0x01c, 0x01d) if r % 2 else (0x014, 0x015)) for r in range(5, 10)})

# Route 38's east gate: its pine forest above and below (Ecruteak's, joined
# on there, is round trees), its grass, path with tree tops over the edge.
ROUTE38_E = {r: ((0x014, 0x015) if r % 2 else (0x01c, 0x01d)) for r in range(-9, -3)}
ROUTE38_E.update({-3: (0x024, 0x025), -2: (0x000, 0x001), -1: (0x0d4, 0x0d4), 0: (0x0dc, 0x0dc),
                  1: (0x1e6, 0x271), 2: (0x01a, 0x01b)})
ROUTE38_E.update({r: ((0x014, 0x015) if r % 2 else (0x01c, 0x01d)) for r in range(3, 10)})

# Ecruteak's east gate and Route 42's west gate face each other across the
# join: each carries its own forest on past it.
def forest(rows, odd_is_014):
    return {r: ((0x014, 0x015) if (r % 2 == 1) == odd_is_014 else (0x01c, 0x01d)) for r in rows}


ECRUTEAK_E = forest(range(-9, -3), True)
ECRUTEAK_E.update({-3: (0x024, 0x025), -2: (0x000, 0x000), -1: (0x0d4, 0x0d4), 0: (0x0dc, 0x0dc),
                   1: (0x1e6, 0x271)})
ECRUTEAK_E.update(forest(range(2, 10), True))
ROUTE42_W = forest(range(-9, -3), False)
ROUTE42_W.update({-3: (0x024, 0x025), -2: (0x000, 0x000), -1: (0x0d1, 0x0d1), 0: (0x0d9, 0x0d9),
                  1: (0x258, 0x259), 2: (0x01a, 0x01b)})
ROUTE42_W.update(forest(range(3, 10), False))


def road(style, dy):
    def f(x, y):
        r = y - dy
        return style[r][x % 2] if r in style else KEEP
    return f


def gate(mapname, dx, dy, side, style=ROUTE, far=7, extra=None):
    """The road past the gate whose near door is at dx, dy, continuing to
    `side` (-1 west, +1 east) from `far` columns past the door (its far
    pillar); `extra` maps (x, y) to the building's missing cells."""
    f = road(style, dy)
    extra = extra or {}
    start = dx + side * (far + 1)
    xs = [start + side * k for k in range(15)]
    rows = [dy + r for r in style] + [y for _, y in extra]
    x0 = min(xs + [x for x, _ in extra])
    x1 = max(xs + [x for x, _ in extra])
    y0, y1 = min(rows), max(rows)

    def cell(x, y):
        if (x, y) in extra:
            return extra[(x, y)]
        return f(x, y) if x in xs else KEEP
    return (mapname, x0, y0, x1 - x0 + 1, y1 - y0 + 1, cell)


# Azalea's gate is wider than the routes', its west end past the map's edge:
# the end of its roof and wall, and its far pillar as short as the near one
# (Johto South's primary holds no roof fins). The tree below leans over its
# feet: the tileset has no such pieces for these two columns, so they are put
# together (CUSTOM).
AZALEA_END = {(-1, 13): 0x044, (-1, 14): 0x04c, (-1, 15): 0x183, (-1, 16): 0x1a8, (-1, 17): custom(1),
              (-2, 16): 0x138, (-2, 17): custom(0)}


# Ilex Forest's gate runs nine columns, its east end without a pillar, in a
# clearing of the forest's own: canopy edges above and below, grass, its
# dirt path.
def ilex(x, y):
    phase = (x - 20) % 3
    if x == 32 and y in (63, 64):  # the far pillar, short as the near one
        return {63: 0x13c, 64: 0x14c}[y]
    return {58: 0x2a0 + phase, 59: 0x2a8 + phase, 60: 0x28f, 61: 0x286, 62: 0x28c, 63: 0x294,
            64: 0x285, 65: 0x288 + phase}[y]


def route32_overpass(x, y):
    # Route 32's overpass runs into both edges (rows 49-53): its rail over
    # the trees on top, its deck every 3 columns, a pillar every 12.
    if y == 49:
        return 0x2e0 if x % 2 == 0 else 0x2e1
    row = y - 50
    if (x - 15) % 12 == 0:
        return 0x2e8 + row * 8
    return 0x2eb + (x - 8) % 3 + row * 8


VIEWS = [
    gate('AzaleaTown_hns', 8, 16, -1, far=9, extra=AZALEA_END),
    gate('EcruteakCity_hns', 8, 35, -1, ECRUTEAK_W),
    gate('EcruteakCity_hns', 55, 42, 1, ECRUTEAK_E),
    gate('NationalPark_Normal_hns', 40, 19, 1, PARK),
    gate('NationalPark_BugContest_hns', 40, 19, 1, PARK),
    gate('Route38_hns', 43, 16, 1, ROUTE38_E),
    gate('Route42_hns', 8, 15, -1, ROUTE42_W),
    gate('RuinsOfAlph_Outside_hns', 38, 27, 1),
    ('IlexForest_hns', 32, 58, 16, 8, ilex),
    ('Route32_hns', -16, 49, 16, 5, route32_overpass),
    ('Route32_hns', 42, 49, 16, 5, route32_overpass),
]


# Johto's primary tilesets draw their forests differently (pines, round trees,
# spiky pines, dark pines) but hold its pieces at the same metatiles. A map
# joined on drawn with its own tilesets showed its kind of forest beside the
# current map's; the GBA drew it with the current tilesets, one forest. Its
# tree pieces are drawn as the current map's, the GBA's way; Ecruteak's
# coloured trees as the plain tree piece they stand in for (listed under the
# tileset that holds them).
FOREST_PRIMARIES = ['gTileset_Johto_General_Hns', 'gTileset_Johto_NorthWest_Hns',
                    'gTileset_Johto_NorthEast_Hns', 'gTileset_Johto_South_Hns']
FOREST_IDS = [0x012, 0x013, 0x014, 0x015, 0x01a, 0x01b, 0x01c, 0x01d, 0x01e, 0x01f,
              0x022, 0x023, 0x024, 0x025]
FOREST_STANDINS = {
    'gTileset_Ecruteak_City_Hns': dict(
        [(m, 0x01c) for m in (0x2b9, 0x2bd, 0x3d2)] + [(m, 0x01d) for m in (0x2ba, 0x2be, 0x3d3)]
        + [(m, 0x014) for m in (0x2c1, 0x3e2, 0x3e4, 0x3e6, 0x3ea, 0x3ec, 0x3ee)]
        + [(m, 0x015) for m in (0x2c2, 0x3e3, 0x3e5, 0x3e7, 0x3eb, 0x3ed, 0x3ef)]
        + [(0x3d6, 0x01a)]),
    'gTileset_Johto_NorthWest_Hns': {0x27e: 0x012},
}


def write_forest():
    out = ['/* Generated by 3ds_port/scripts/gen_gate_views.py. Do not edit. */', '']
    names = sorted(set(FOREST_PRIMARIES) | set(FOREST_STANDINS))
    out += ['extern const struct Tileset %s;' % n for n in names] + ['']
    out += ['static const struct Tileset *const sCtrForestPrimaries[] = {']
    out += ['    &%s,' % n for n in FOREST_PRIMARIES] + ['};', '']
    out += ['static const u16 sCtrForestIds[] = {', '    ' + ', '.join('0x%03x' % v for v in FOREST_IDS) + ',', '};', '']
    for n, pairs in sorted(FOREST_STANDINS.items()):
        out.append('static const u16 sCtrForestStandins_%s[][2] = {' % n)
        out += ['    {0x%03x, 0x%03x},' % kv for kv in sorted(pairs.items())]
        out.append('};')
    out += ['', 'static const struct CtrForestStandins sCtrForestStandins[] = {']
    out += ['    {&%s, ARRAY_COUNT(sCtrForestStandins_%s), sCtrForestStandins_%s},' % (n, n, n)
            for n in sorted(FOREST_STANDINS)]
    out += ['};', '']
    open('src/data/ctr_forest.h', 'w').write('\n'.join(out))


def main():
    write_forest()
    layouts = {l['id']: l for l in json.load(open('data/layouts/layouts.json'))['layouts'] if 'id' in l}
    out = ['/* Generated by 3ds_port/scripts/gen_gate_views.py. Do not edit. */', '',
           'static const u16 sCtrGateCustom[][8] = {']
    out += ['    {' + ', '.join('0x%04x' % v for v in c) + '},' for c in CUSTOM]
    out += ['};', '']
    entries = []
    for n, (mapname, x0, y0, width, height, f) in enumerate(VIEWS):
        m = json.load(open(os.path.join('data/maps', mapname, 'map.json')))
        l = layouts[m['layout']]
        w, h = l['width'], l['height']
        grid = struct.unpack('<%dH' % (w * h), open(l['blockdata_filepath'], 'rb').read())
        cells = []
        for y in range(y0, y0 + height):
            for x in range(x0, x0 + width):
                v = f(x, y)
                if v != KEEP and 0 <= x < w and 0 <= y < h and grid[y * w + x] & 0x3ff == v:
                    v = KEEP
                cells.append(v)
        out.append('static const u16 sCtrGateView%d[] = {' % n)
        for i in range(0, len(cells), width):
            out.append('    ' + ', '.join('0x%04x' % v for v in cells[i:i + width]) + ',')
        out.append('};')
        entries.append('    {%s, %d, %d, %d, %d, sCtrGateView%d}, // %s'
                       % (m['layout'], x0, y0, width, height, n, mapname))
    out += ['', 'static const struct CtrGateView sCtrGateViews[] = {'] + entries + ['};', '']
    open('src/data/ctr_gate_views.h', 'w').write('\n'.join(out))


if __name__ == '__main__':
    main()
