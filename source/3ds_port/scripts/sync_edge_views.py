#!/usr/bin/env python3
"""Make two joined maps' hand-painted views agree where they overlap.

Usage (from the repository root):
    python3 3ds_port/scripts/sync_edge_views.py MASTER FOLLOWER
e.g. Route48_hns SafariZoneGate_hns

Each map painted on the edge painter has its own view of what lies past its
edges (3ds_port/scripts/painted/<Map>_10.json), and the game shows the view of
the map you stand on. Where the two views cover the same ground they can
disagree, and the scenery jumps as you cross from one map to the other.

This rewrites the FOLLOWER's view so that everywhere the MASTER's view or
the MASTER map itself covers, it shows the same tile:
  - cells inside the master map: the master's own tile, its painting included;
  - cells the master's view paints past its edges: that tile.
Past the master's view the follower keeps its own cells, with its forest
turned a row where needed so the trees continue without a seam.
Cells inside the follower map are never changed (the map draws those).
"""
import json, os, struct, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import edge_audit as EA

PAINTED = '3ds_port/scripts/painted'
# The forest of the Johto primary tileset: a tree is a top row over a bottom row.
TOP_TO_BOTTOM = {0x14: 0x1c, 0x15: 0x1d}
FLIP = {**TOP_TO_BOTTOM, **{b: t for t, b in TOP_TO_BOTTOM.items()}}


def find_map(name):
    for k, m in EA.MAPS.items():
        if m.get('_dir') == name or k == name:
            return m
    sys.exit(f'no map {name}')


def load_view(name):
    path = os.path.join(PAINTED, name + '_10.json')
    doc = json.load(open(path))
    return path, doc, {tuple(map(int, k.split(','))): int(v) for k, v in json.loads(doc['paintText']).items()}


def blockdata(L):
    d = open(L.l['blockdata_filepath'], 'rb').read()
    return lambda x, y: struct.unpack_from('<H', d, (y * L.W + x) * 2)[0] & 0x3ff


def offset_of(master, follower):
    """Where the master's (0, 0) sits in the follower's coordinates."""
    Lf = EA.layout(follower['layout'])
    Lm = EA.layout(master['layout'])
    for c in follower.get('connections') or []:
        if EA.MAPS.get(c['map']) is not master:
            continue
        o, d = c['offset'], c['direction']
        if d == 'down':  return o, Lf.H
        if d == 'up':    return o, -Lm.H
        if d == 'right': return Lf.W, o
        if d == 'left':  return -Lm.W, o
    sys.exit('the two maps are not joined')


def main():
    mname, fname = sys.argv[1], sys.argv[2]
    master, follower = find_map(mname), find_map(fname)
    Lm, Lf = EA.layout(master['layout']), EA.layout(follower['layout'])
    ox, oy = offset_of(master, follower)
    _, _, mview = load_view(mname)
    fpath, fdoc, fview = load_view(fname)
    mcell = blockdata(Lm)
    shared_primary = Lm.l['primary_tileset'] == Lf.l['primary_tileset']
    limit = 512 if Lf.l.get('layout_version') == 'emerald' else 640

    def master_value(fx, fy):
        mx, my = fx - ox, fy - oy
        if 0 <= mx < Lm.W and 0 <= my < Lm.H:
            return mview.get((mx, my), mcell(mx, my))
        return mview.get((mx, my))

    changed = 0
    synced = set()
    for (fx, fy) in list(fview):
        if 0 <= fx < Lf.W and 0 <= fy < Lf.H:
            continue
        v = master_value(fx, fy)
        if v is None:
            continue
        synced.add((fx, fy))
        # Only a tile both maps' tilesets draw the same can be copied across.
        if not (v < limit and shared_primary):
            mx, my = fx - ox, fy - oy
            if 0 <= mx < Lm.W and 0 <= my < Lm.H:
                del fview[(fx, fy)]     # let the game draw the master map there
                synced.discard((fx, fy))
                changed += 1
            continue
        if fview[(fx, fy)] != v:
            fview[(fx, fy)] = v
            changed += 1
    # Cells the master covers that the follower's view left to the game's own
    # drawing of the master map (its connection) need nothing: that drawing
    # is the master's map, painting aside. Add the master's painting there.
    for (mx, my), v in mview.items():
        fx, fy = mx + ox, my + oy
        if (fx, fy) in fview or (0 <= fx < Lf.W and 0 <= fy < Lf.H):
            continue
        if 0 <= mx < Lm.W and 0 <= my < Lm.H and v < limit and shared_primary:
            fview[(fx, fy)] = v
            synced.add((fx, fy))
            changed += 1

    # Past the master's view, keep the follower's forest in step with the
    # synced cells next to it: per column, if the tree rows meet out of step,
    # turn the unsynced run a row.
    turned = 0
    cols = {}
    for (fx, fy) in fview:
        cols.setdefault(fx, []).append(fy)
    for fx, ys in cols.items():
        ys = sorted(ys)
        for step in (-1, 1):
            edge = [y for y in ys if (fx, y) in synced]
            if not edge:
                continue
            start = min(edge) if step == -1 else max(edge)
            run, y = [], start + step
            while (fx, y) in fview and (fx, y) not in synced and not (0 <= fx < Lf.W and 0 <= y < Lf.H):
                run.append(y)
                y += step
            a, b = fview[(fx, start)], fview.get((fx, start + step))
            if run and a in FLIP and b in FLIP and ((a in TOP_TO_BOTTOM) == (b in TOP_TO_BOTTOM)):
                for y in run:
                    if fview[(fx, y)] in FLIP:
                        fview[(fx, y)] = FLIP[fview[(fx, y)]]
                        turned += 1
    fdoc['paintText'] = json.dumps({f'{x},{y}': v for (x, y), v in fview.items()})
    fdoc['cells'] = len(fview)
    json.dump(fdoc, open(fpath, 'w'))
    print(f'{fname}: {changed} cells now as {mname} has them, {turned} forest cells turned to meet them')


if __name__ == '__main__':
    main()
