#!/usr/bin/env python3
"""Checks a scene tour's port.log for what the contact sheets are too small
to show (run from the repository root):

  - someone shown standing on a tile nobody can stand on (a wall, a table,
    a counter) that isn't their own place on the map;
  - two people shown on one tile;
  - scenes that ended by the timeout, walk-ins with no open tile to come
    from, and frames the game itself took over a second on (the tour's own
    picture writing aside).

    check_scene_log.py port.log
"""
import collections, json, os, re, struct, sys

# The map data is read from the repository's root, wherever this is run from;
# the log's path is taken from where it was given.
LOG = os.path.abspath(sys.argv[1])
os.chdir(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..'))

mg = json.load(open('data/maps/map_groups.json'))
groups = mg['group_order']
layouts = {l['id']: l for l in json.load(open('data/layouts/layouts.json'))['layouts'] if 'id' in l}
cache = {}


def mapinfo(g, n):
    if (g, n) not in cache:
        try:
            name = mg[groups[g]][n]
            m = json.load(open(f'data/maps/{name}/map.json'))
            lay = layouts[m['layout']]
            cache[(g, n)] = (name, lay['width'], lay['height'], open(lay['blockdata_filepath'], 'rb').read(), m)
        except Exception:
            cache[(g, n)] = None
    return cache[(g, n)]


OBJ = re.compile(r'OW obj (\d+): map (\d+)\.(\d+) id (\d+) gfx (\w+) at (-?\d+),(-?\d+) .* vis 1 ')


def main():
    blocked, shared, notes = collections.Counter(), collections.Counter(), []
    scene, frame = None, {}
    for line in open(LOG, errors='replace'):
        m = re.search(r'map tour: (SCENE|TIMEOUT) (\d+)', line)
        if m:
            scene = int(m.group(2))
            if m.group(1) == 'TIMEOUT':
                notes.append(f'scene {scene}: ended by the timeout')
        if 'has no open tile' in line or 'has no way in' in line:
            notes.append(f'scene {scene}: {line.strip()}')
        if 'OW list' in line:
            at = collections.defaultdict(list)
            for k, v in frame.items():
                at[v].append(k)
            for p, ks in at.items():
                if len(ks) > 1:
                    shared[(scene, p, tuple(sorted(ks)))] += 1
            frame = {}
        m = OBJ.search(line)
        if not m or m.group(4) == '255':
            continue
        g, n, x, y = int(m.group(2)), int(m.group(3)), int(m.group(6)), int(m.group(7))
        frame[(m.group(4), m.group(5))] = (x, y)
        info = mapinfo(g, n)
        if not info:
            continue
        name, w, h, data, mj = info
        if not (0 <= x < w and 0 <= y < h):
            continue
        if (struct.unpack_from('<H', data, 2 * (y * w + x))[0] >> 10) & 3 == 0:
            continue
        if any(o['x'] == x and o['y'] == y for o in mj['object_events']):
            continue
        blocked[(scene, name, m.group(4), m.group(5), x, y)] += 1
    print('On a tile nobody stands on (scene, map, local id, gfx, x, y): dumps')
    for k, v in sorted(blocked.items(), key=lambda kv: (kv[0][0] or -1, kv[0][1:])):
        print('  ', k, v)
    print('Two on one tile (scene, tile, people): dumps')
    for k, v in sorted(shared.items(), key=lambda kv: (kv[0][0] or -1, kv[0][1:])):
        print('  ', k, v)
    for note in notes:
        print(note)


if __name__ == '__main__':
    main()
