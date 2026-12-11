#!/usr/bin/env python3
"""The scene tour's list: every scene the 3DS can play on its own, for
checking on the wider screen (tour.txt's scenes=1; src/map_tour.c).

A scene is a trigger tile's script (coord event with a variable), a map's
frame script (MAP_SCRIPT_ON_FRAME_TABLE) or, for the scenes scene_audit.py
flags, talking to someone. Each gets:

  - its map, and where the player stands: the trigger tile, the person's
    tile below them, or for a frame script the guess scene_audit.py made
    (else the map's first warp, or on a map with no warp tile the place a
    script's warp puts the player);
  - the variable and value that start it;
  - who must be there: the people its script moves or takes away and never
    adds have their hide flags cleared, the ones it adds have them set, so
    the scene's cast is on the map as the story would have it.

The scenes scene_audit.py flags come first (the ones the wider view can
show wrongly), then the rest. Writes src/data/map_tour_scenes.h and
3ds_port/scripts/map_tour/scene_tour_list.tsv.

    gen_scene_tour.py [findings.json]      (run from the repository root)
"""
import glob, json, os, re, sys

sys.path.insert(0, os.path.dirname(__file__))
from gen_same_character import local_ids

OUT = 'src/data/map_tour_scenes.h'
LIST = '3ds_port/scripts/map_tour/scene_tour_list.tsv'
KIND = {'trigger': 0, 'frame': 1, 'talk': 2, 'challenge': 3}
STORY_STEPS = [
    ('OlivineCity_Lighthouse_hns', 'OlivineLighthouse_EventScript_Jasmine', 'talk', 156, 10, 12,
     'VAR_OLIVINE_CITY_STATE', 4, [12]),
    ('OlivineCity_hns', 'OlivineCity_EventScript_BaobaCall', 'frame', 39, 49, 0,
     'VAR_SAFARI_ZONE_GATE_STATE', 1, []),
]
CHALLENGES = [
    ('BattleFrontier_BattleTowerLobby_hns', 6, 5, 6, 7, 0),
    ('BattleFrontier_BattleArenaLobby_hns', 7, 7, 7, 9, 0),
    ('BattleFrontier_BattleDomeLobby_hns', 5, 10, 5, 12, 0),
    ('BattleFrontier_BattleFactoryLobby_hns', 4, 7, 4, 9, 0),
    ('BattleFrontier_BattlePalaceLobby_hns', 5, 6, 5, 8, 0),
    ('BattleFrontier_BattlePikeLobby_hns', 5, 5, 5, 7, 1),
    ('BattleFrontier_BattlePyramidLobby_hns', 7, 12, 7, 14, 2),
    ('TrainerHill_Entrance_hns', None, None, 9, 6, 2),   # its entry tile, not its attendant
    ('LilycoveCity_ContestLobby_hns', 14, 2, 14, 4, 0),
]
FACILITIES = ('BattleFrontier', 'BattleColosseum', 'TrainerHill', 'UnionRoom', 'TradeCenter', 'RecordCorner')

LABEL_RE = re.compile(r'^([A-Za-z_][A-Za-z0-9_]*)::?\s*$')
labels = {}
for path in glob.glob('data/**/*.inc', recursive=True):
    cur = None
    for raw in open(path, errors='replace'):
        line = raw.split('@')[0].rstrip()
        m = LABEL_RE.match(line.strip())
        if m and not raw.startswith((' ', '\t')):
            cur = m.group(1)
            labels[cur] = []
            continue
        if cur and line.strip():
            labels[cur].append(line.strip())


DEFINES = {}
for path in glob.glob('include/constants/*.h'):
    for line in open(path, errors='replace'):
        m = re.match(r'\s*#define\s+([A-Z][A-Z0-9_]*)\s+(\S+)', line)
        if m:
            DEFINES.setdefault(m.group(1), m.group(2))


def number(tok, depth=0):
    """A scene's value as a number (its #define followed), or None."""
    tok = tok.strip('()')
    try:
        return int(tok, 0)
    except ValueError:
        pass
    if depth < 6 and tok in DEFINES:
        return number(DEFINES[tok], depth + 1)
    return None


def cast(label):
    """(people the script moves or removes, people it adds), by local id name."""
    moved, added, seen = set(), set(), set()

    def walk(lab, depth):
        if depth > 6 or lab in seen or lab not in labels:
            return
        seen.add(lab)
        for line in labels[lab]:
            p = [t for t in re.split(r'[\s,]+', line) if t]
            if not p:
                continue
            if p[0] in ('applymovement', 'applymovement2', 'removeobject', 'turnobject') and len(p) >= 2:
                moved.add(p[1])
            elif p[0] == 'addobject' and len(p) >= 2:
                added.add(p[1])
            if p[0] in ('call', 'goto') or p[0].startswith(('call_if', 'goto_if')):
                walk(p[-1], depth + 1)

    walk(label, 0)
    return moved - added, added


def warps_into():
    """Where the game's own scripts warp the player onto each map: {MAP_ID: (x, y)}.

    A map with no warp tile of its own (a Battle Tent's corridor, the Battle
    Tower's elevator and corridors) is only ever entered by a script's warp,
    and its frame scene plays from there: the attendant walks off a step from
    the player. A lobby's warp is taken before any other (the way in, not a
    battle room's way back)."""
    into = {}
    for path in sorted(glob.glob('data/maps/*/scripts.inc') + glob.glob('data/scripts/*.inc')):
        lobby = 'Lobby' in path
        for line in open(path, errors='replace'):
            m = re.match(r'\s*warp\w*\s+(MAP_\w+),\s*(\d+),\s*(\d+)\s*$', line)
            if m and (m.group(1) not in into or (lobby and not into[m.group(1)][2])):
                into[m.group(1)] = (int(m.group(2)), int(m.group(3)), lobby)
    return {k: v[:2] for k, v in into.items()}


def main():
    findings = json.load(open(sys.argv[1])) if len(sys.argv) > 1 else []
    into = warps_into()
    risky = {}
    for f in findings:
        risky.setdefault((f['map'], f['script']), f)
    scenes = []
    for mapdir in sorted(glob.glob('data/maps/*_hns')):
        name = os.path.basename(mapdir)
        try:
            m = json.load(open(os.path.join(mapdir, 'map.json')))
        except Exception:
            continue
        objs = m.get('object_events', [])
        ids = dict(zip([o.get('local_id') or '' for o in objs], local_ids(mapdir, objs)))
        warps = m.get('warp_events', [])
        first = (warps[0]['x'], warps[0]['y']) if warps else into.get(m['id'], (0, 0))
        done = set()
        for c in m.get('coord_events', []):
            if not c.get('script') or c.get('var') in (None, '0', '0x0') or c['script'] in done:
                continue
            done.add(c['script'])
            scenes.append(dict(map=name, id=m['id'], script=c['script'], kind='trigger', x=c['x'], y=c['y'],
                               var=c['var'], value=c['var_value'], lid=0, ids=ids))
        hdr = labels.get(name + '_MapScripts', [])
        for line in hdr:
            p = [t for t in re.split(r'[\s,]+', line) if t]
            if len(p) >= 3 and p[0] == 'map_script' and p[1] == 'MAP_SCRIPT_ON_FRAME_TABLE':
                for tl in labels.get(p[2], []):
                    q = [t for t in re.split(r'[\s,]+', tl) if t]
                    if len(q) >= 4 and q[0] == 'map_script_2' and q[3] not in done:
                        done.add(q[3])
                        x, y = first
                        f = risky.get((name, q[3]))
                        if f and f.get('player'):
                            x, y = f['player']
                        scenes.append(dict(map=name, id=m['id'], script=q[3], kind='frame', x=x, y=y,
                                           var=q[1], value=q[2], lid=0, ids=ids))
        for (fmap, fscript), f in risky.items():
            if fmap != name or f['trigger'] != 'talk' or fscript in done:
                continue
            obj = next((o for o in objs if o.get('script') == fscript), None)
            if obj is None or not ids.get(obj.get('local_id') or ''):
                continue
            done.add(fscript)
            scenes.append(dict(map=name, id=m['id'], script=fscript, kind='talk', x=obj['x'], y=obj['y'] + 1,
                               var='0', value='0', lid=ids[obj.get('local_id') or ''], ids=ids))
    # Battle facilities' scenes last: they run inside a challenge (the Battle
    # Frontier's, the Trainer Hill's, a link room's), which the tour doesn't
    # set up - played without one, the Battle Pike's rooms crashed or never
    # finished loading. The rest come before them, so a range can stop short.
    def facility(name):
        return name.startswith(FACILITIES)
    scenes.sort(key=lambda s: (0 if (s['map'], s['script']) in risky else 1, facility(s['map']), s['map'], s['script']))
    # The challenges, last: talking to a facility's attendant starts one as
    # a player would, and the tour plays it through - its rooms' scenes run
    # inside it, as they can't on their own (map_tour.c, kind 3). Map, the
    # attendant's place on it, where the player stands to talk, and how the
    # tour walks where a challenge needs walking: 0 not at all, 1 straight
    # up (the Battle Pike's doors), 2 about (the Pyramid's and the Trainer
    # Hill's floors).
    for name, ax, ay, px, py, walk in CHALLENGES:
        mapdir = os.path.join('data', 'maps', name)
        m = json.load(open(os.path.join(mapdir, 'map.json')))
        objs = m.get('object_events', [])
        lids = local_ids(mapdir, objs)
        if ax is None:
            # Begun by a trigger tile: the player is put on it (localId 0).
            lid = 0
            script = next(c['script'] for c in m.get('coord_events', []) if c['x'] == px and c['y'] == py)
        else:
            lid = next((l for o, l in zip(objs, lids) if o['x'] == ax and o['y'] == ay), None)
            script = next((o['script'] for o in objs if o['x'] == ax and o['y'] == ay), None)
        if lid is None:
            print('skipped (no attendant):', name)
            continue
        scenes.append(dict(map=name, id=m['id'], script=script,
                           kind='challenge', x=px, y=py, var='0', value=walk, lid=lid,
                           ids={}))
    # Story steps played in turn, after everything else (map_tour.c keeps a
    # scene's state for the next): Jasmine given the SecretPotion at the top
    # of the lighthouse (Olivine's story to 5, which ends the rain over
    # Olivine and the sea routes), then Olivine itself as that leaves it
    # (Baoba's call): dynamic weather's hand-over from the story's rain.
    # Map, script, kind, player x, y, person talked to, variable, value,
    # people shown (local ids).
    for name, script, kind, px, py, lid, var, value, show in STORY_STEPS:
        m = json.load(open(os.path.join('data', 'maps', name, 'map.json')))
        scenes.append(dict(map=name, id=m['id'], script=script, kind=kind, x=px, y=py,
                           var=var, value=value, lid=lid, ids={}, show=show))
    rows, lines = [], []
    for s in scenes:
        i = len(rows)
        moved, added = cast(s['script'])
        need = [s['ids'][n] for n in sorted(moved) if s['ids'].get(n)][:6]
        hide = [s['ids'][n] for n in sorted(added) if s['ids'].get(n)][:6]
        need = (need + list(s.get('show', [])))[:6]
        need += [0] * (6 - len(need))
        hide += [0] * (6 - len(hide))
        var = s['var'] if s['var'] not in ('0', '0x0') else '0'
        value = number(str(s['value']))
        if value is None:
            print('skipped (value):', s['map'], s['script'], s['value'])
            continue
        s['value'] = value
        rows.append('    {MAP_GROUP(%s), MAP_NUM(%s), %d, %d, %d, %s, %s, %s, {%s}, {%s}}, // %d %s %s'
                    % (s['id'], s['id'], s['x'], s['y'], KIND[s['kind']], s['lid'], var, s['value'],
                       ', '.join(map(str, need)), ', '.join(map(str, hide)), i, s['map'], s['script']))
        lines.append('%d\t%s\t%s\t%s\t%s' % (i, s['map'], s['script'], s['kind'],
                                            'risky' if (s['map'], s['script']) in risky else ''))
    with open(OUT, 'w') as out:
        out.write('/* Generated by 3ds_port/scripts/gen_scene_tour.py. Do not edit. */\n\n')
        out.write('// map, player x, y, kind (0 trigger, 1 frame, 2 talk), the person talked to,\n')
        out.write('// the variable and value, the people shown (hide flag cleared) and hidden.\n')
        out.write('static const struct MapTourScene sMapTourScenes[] = {\n')
        out.write('\n'.join(rows) + '\n};\n')
    with open(LIST, 'w') as out:
        out.write('index\tmap\tscript\tkind\tflagged\n' + '\n'.join(lines) + '\n')
    print(len(scenes), 'scenes,', sum(1 for s in scenes if (s['map'], s['script']) in risky), 'flagged first,',
          sum(1 for s in scenes if facility(s['map'])), 'in battle facilities last')


if __name__ == '__main__':
    main()
