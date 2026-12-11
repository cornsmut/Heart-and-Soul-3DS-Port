#!/usr/bin/env python3
"""Static scene audit for the HnS 3DS port.

For every script reachable from a map's events (trigger tiles, people, signs,
frame scripts) it follows the commands in order, tracks where each object and
the player stand (movement scripts parsed step by step), and reports the
moments that look different on the 3DS's wider view (25x15 tiles round the
player) than on the GBA's (15x10):

  REMOVE_VISIBLE   removeobject on someone who did not walk there in the
                   scene and stands where only the 3DS shows them: they
                   vanish in plain sight (the run-off fix doesn't apply).
  REMOVE_WALKED    removeobject after walking out of the GBA view into the
                   3DS-only band: the run-off fix should take them away.
  LEFT_STANDING    walked out of the GBA view during the scene and left
                   standing in the 3DS-only band (GBA: out of sight).
  WAITING_VISIBLE  stood in the 3DS-only band before walking in: on the GBA
                   they came in from off screen, on the 3DS they were seen
                   waiting.
  ADDED_VISIBLE    addobject placing someone in the 3DS-only band.

Usage: scene_audit.py <repo root> <out dir>
"""
import json, os, re, sys, glob, collections

ROOT, OUT = sys.argv[1], sys.argv[2]

# --- every label in the data sources: script lines and movement lists -------
LABEL_RE = re.compile(r'^([A-Za-z_][A-Za-z0-9_]*)::?\s*$')
labels = {}          # name -> (file, [lines])
for path in glob.glob(os.path.join(ROOT, 'data/**/*.inc'), recursive=True) + \
            glob.glob(os.path.join(ROOT, 'data/**/*.s'), recursive=True):
    cur = None
    with open(path, errors='replace') as f:
        for raw in f:
            line = raw.split('@')[0].rstrip()
            m = LABEL_RE.match(line.strip())
            if m and not raw.startswith((' ', '\t')):
                cur = m.group(1)
                labels[cur] = (path, [])
                continue
            if cur and line.strip():
                labels[cur][1].append(line.strip())

DIRS = {'down': (0, 1), 'up': (0, -1), 'left': (-1, 0), 'right': (1, 0),
        'northwest': (-1, -1), 'northeast': (1, -1), 'southwest': (-1, 1), 'southeast': (1, 1)}

def step_delta(action):
    """(dx, dy) one movement action moves its object, or None for no move."""
    a = action
    if a.startswith(('face_', 'delay_', 'emote_', 'walk_in_place', 'jump_in_place',
                     'acro_wheelie_in_place', 'acro_wheelie_face', 'acro_pop_wheelie_down',
                     'acro_pop_wheelie_up', 'acro_pop_wheelie_left', 'acro_pop_wheelie_right',
                     'acro_end_wheelie_face')):
        return None
    d = a.rsplit('_', 1)[-1]
    if d not in DIRS:
        return None
    dx, dy = DIRS[d]
    if a.startswith(('jump_2_', 'jump_special_')):
        return (dx * 2, dy * 2)
    if a.startswith(('walk_', 'jump_', 'slide_', 'player_run_', 'ride_water_current_',
                     'acro_pop_wheelie_move', 'acro_wheelie_move', 'acro_end_wheelie_move',
                     'acro_wheelie_hop_', 'acro_wheelie_jump_')):
        return (dx, dy)
    return None

def movement(label, seen=None):
    """The actions of a movement list, following nothing (lists are flat)."""
    if label not in labels:
        return None
    acts = []
    for line in labels[label][1]:
        tok = re.split(r'[\s,]+', line)[0]
        if tok == 'step_end':
            break
        if tok.startswith('.'):
            continue
        acts.append(tok)
    return acts

# --- the maps ----------------------------------------------------------------
def gba_zone(dx, dy):
    """'gba' well inside the GBA view, 'edge' its outermost ring,
    '3ds' only the 3DS shows it, 'off' neither."""
    if -6 <= dx <= 6 and -4 <= dy <= 4:
        return 'gba'
    if -7 <= dx <= 7 and -5 <= dy <= 5:
        return 'edge'
    if -12 <= dx <= 12 and -7 <= dy <= 8:
        return '3ds'
    return 'off'

findings = []

def resolve_id(tok, objs_by_name):
    if tok in ('OBJ_EVENT_ID_PLAYER', 'LOCALID_PLAYER'):
        return 'PLAYER'
    if tok == 'OBJ_EVENT_ID_CAMERA':
        return 'CAMERA'
    if tok in objs_by_name:
        return tok
    if tok.isdigit():
        n = int(tok)
        for name, o in objs_by_name.items():
            if o['index'] == n:
                return name
    return None

class State:
    def __init__(self, objs, player):
        self.pos = {n: [o['x'], o['y']] for n, o in objs.items()}
        self.present = {n: o['present'] for n, o in objs.items()}
        self.moved = set()
        self.waited = set()
        self.ppos = list(player) if player else None
        self.camera = None
        self.vars = {}
        self.out = []
        self.dark = False
    def copy(self):
        c = State.__new__(State)
        c.pos = {k: list(v) for k, v in self.pos.items()}
        c.present = dict(self.present)
        c.moved = set(self.moved); c.waited = set(self.waited)
        c.ppos = list(self.ppos) if self.ppos else None
        c.camera = list(self.camera) if self.camera else None
        c.vars = dict(self.vars)
        c.out = list(self.out)
        c.dark = self.dark
        return c
    def centre(self):
        return self.camera if self.camera else self.ppos
    def zone(self, name):
        c = self.centre()
        if c is None:
            return None
        return gba_zone(self.pos[name][0] - c[0], self.pos[name][1] - c[1])

COND = re.compile(r'^(goto|call)_if')
STATS = collections.Counter()
UNRES = collections.Counter()

def run_script(mapname, entry_label, kind, player, objs, objs_by_name, note, talked=None):
    finals = []
    budget = [96]

    def resolve(tok, s=None):
        if tok == 'VAR_LAST_TALKED' and talked:
            return talked
        if s is not None and tok in s.vars:
            tok = s.vars[tok]
        return resolve_id(tok, objs_by_name)

    def execute(lab, st, depth, stack):
        """Runs label lab; returns ('return', st) list of continuations or
        terminal states appended to finals."""
        if depth > 8 or lab not in labels or lab in stack:
            return [st]
        lines = labels[lab][1]
        cur = [st]
        for line in lines:
            parts = [p for p in re.split(r'[\s,]+', line) if p]
            if not parts:
                continue
            cmd, args = parts[0], parts[1:]
            nxt = []
            for s in cur:
                r = step(cmd, args, s, depth, stack + [lab])
                nxt.extend(r)
            cur = [s for s in nxt if not getattr(s, 'done', False)]
            for s in nxt:
                if getattr(s, 'done', False):
                    finals.append(s)
            if cmd in ('return',):
                return cur
            if not cur:
                return []
        return cur  # fell off the end: treated as return

    def step(cmd, args, s, depth, stack):
        if cmd in ('end', 'releaseall_end', 'goto_if_unset_end') or cmd.startswith('warp'):
            # A warp ends the scene behind a fade: whoever it left standing
            # is never seen there.
            s.warped = cmd.startswith('warp') or getattr(s, 'warped', False)
            s.done = True
            return [s]
        if cmd == 'return':
            return [s]
        if cmd == 'goto' and args:
            res = execute(args[0], s, depth + 1, stack)
            for r in res:
                r.done = True
            return res
        if cmd == 'call' and args:
            return execute(args[0], s, depth + 1, stack)
        if COND.match(cmd) and args:
            target = args[-1]
            if budget[0] <= 0:
                return [s]
            budget[0] -= 1
            branch = execute(target, s.copy(), depth + 1, stack)
            if cmd.startswith('goto'):
                for r in branch:
                    r.done = True
            return branch + [s] if cmd.startswith('goto') else branch + [s]
        if cmd in ('setvar', 'copyvar') and len(args) >= 2:
            if cmd == 'setvar':
                s.vars[args[0]] = args[1]
            elif args[1] in s.vars:
                s.vars[args[0]] = s.vars[args[1]]
            return [s]
        if cmd in ('applymovement', 'applymovement2') and len(args) >= 2:
            STATS['applymovement'] += 1
            who = resolve(args[0], s)
            acts = movement(args[1])
            if who is None or acts is None:
                STATS['unresolved'] += 1
                UNRES[(args[0] if who is None else 'MOVE:' + args[1])] += 1
                return [s]
            steps = [step_delta(a) for a in acts]
            if who == 'CAMERA':
                if s.camera is None and s.ppos:
                    s.camera = list(s.ppos)
                if s.camera:
                    for d in steps:
                        if d:
                            s.camera[0] += d[0]; s.camera[1] += d[1]
                return [s]
            if who == 'PLAYER':
                if s.ppos:
                    for d in steps:
                        if d:
                            s.ppos[0] += d[0]; s.ppos[1] += d[1]
                return [s]
            if not s.present.get(who):
                return [s]
            if any(steps) and who not in s.moved and who not in s.waited:
                s.waited.add(who)
                z = s.zone(who)
                c = s.centre()
                if z == '3ds' and c and not s.dark:
                    end = list(s.pos[who])
                    for d in steps:
                        if d:
                            end[0] += d[0]; end[1] += d[1]
                    if gba_zone(end[0] - c[0], end[1] - c[1]) in ('gba', 'edge'):
                        s.out.append(('WAITING_VISIBLE', who, tuple(s.pos[who]), tuple(end), z, tuple(c)))
            for d in steps:
                if d:
                    s.pos[who][0] += d[0]; s.pos[who][1] += d[1]
                    s.moved.add(who)
            return [s]
        if cmd in ('setobjectxy', 'setobjectxyperm') and len(args) >= 3:
            who = resolve(args[0], s)
            try:
                xy = [int(args[1], 0), int(args[2], 0)]
            except ValueError:
                return [s]
            if who == 'PLAYER':
                s.ppos = xy
            elif who and who != 'CAMERA':
                s.pos[who] = xy
            return [s]
        if cmd == 'addobject' and args:
            who = resolve(args[0], s)
            if who == 'CAMERA':
                s.camera = list(s.ppos) if s.ppos else None
            elif who and who != 'PLAYER':
                s.present[who] = True
                if s.zone(who) == '3ds' and not s.dark:
                    s.out.append(('ADDED_VISIBLE', who, tuple(s.pos[who]), None, '3ds', tuple(s.centre())))
            return [s]
        if cmd == 'removeobject' and args:
            who = resolve(args[0], s)
            if who == 'CAMERA':
                s.camera = None
            elif who and who != 'PLAYER' and s.present.get(who):
                z = s.zone(who)
                if who in s.moved and z in ('edge', '3ds'):
                    s.out.append(('REMOVE_WALKED', who, tuple(s.pos[who]), None, z, tuple(s.centre())))
                elif who not in s.moved and z == '3ds' and not s.dark:
                    s.out.append(('REMOVE_VISIBLE', who, tuple(s.pos[who]), None, z, tuple(s.centre())))
                s.present[who] = False
            return [s]
        # A faded-out screen: whoever is added, taken away or moved then is
        # not seen doing it, on either screen.
        if cmd in ('fadescreen', 'fadescreenswapbuffers', 'fadescreenspeed') and args:
            if 'TO_BLACK' in args[0] or 'TO_WHITE' in args[0]:
                s.dark = True
            elif 'FROM' in args[0]:
                s.dark = False
            return [s]
        if cmd == 'special' and args:
            if args[0] == 'SpawnCameraObject' and s.ppos:
                s.camera = list(s.ppos)
            elif args[0] == 'RemoveCameraObject':
                s.camera = None
        return [s]

    st = State(objs, player)
    rest = execute(entry_label, st, 0, [])
    finals.extend(rest)
    seen = set()
    for s in finals:
        if s.centre() and not getattr(s, 'warped', False) and not s.dark:
            for who in s.moved:
                if s.present.get(who) and s.zone(who) == '3ds':
                    s.out.append(('LEFT_STANDING', who, tuple(s.pos[who]), None, '3ds', tuple(s.centre())))
        for kindf, who, a, b, z, c in s.out:
            key = (kindf, who, a, b, c)
            if key in seen:
                continue
            seen.add(key)
            findings.append(dict(map=mapname, script=entry_label, trigger=kind, note=note,
                                 issue=kindf, object=who, at=a, to=b, zone=z,
                                 view=c, player=tuple(player) if player else None))

for mapdir in sorted(glob.glob(os.path.join(ROOT, 'data/maps/*_hns'))):
    mapname = os.path.basename(mapdir)
    try:
        m = json.load(open(os.path.join(mapdir, 'map.json')))
    except Exception:
        continue
    objs, objs_by_name = {}, {}
    for i, o in enumerate(m.get('object_events', []), 1):
        name = o.get('local_id') or f'#{i}'
        if 'x' not in o:
            continue
        rec = dict(x=o['x'], y=o['y'], index=i, present=True, gfx=o.get('graphics_id', ''))
        objs[name] = rec
        objs_by_name[name] = rec
    entries = []
    for c in m.get('coord_events', []):
        if c.get('script'):
            entries.append((c['script'], 'trigger', (c['x'], c['y']), f"tile {c['x']},{c['y']}", None))
    for name, o in objs.items():
        src = next((e for e in m['object_events'] if (e.get('local_id') or '') == name), None)
        scr = src.get('script') if src else None
        if scr and scr != 'NULL' and scr != '0x0':
            # Talked to: the player stands beside them - below is the usual.
            entries.append((scr, 'talk', (o['x'], o['y'] + 1), f'talk to {name}', name))
    for b in m.get('bg_events', []):
        if b.get('script'):
            entries.append((b['script'], 'sign', (b['x'], b['y'] + 1), f"sign {b['x']},{b['y']}", None))
    # Frame scripts: where the player stands isn't known.
    hdr = labels.get(f'{mapname}_MapScripts')
    if hdr:
        for line in hdr[1]:
            p = [t for t in re.split(r'[\s,]+', line) if t]
            if len(p) >= 3 and p[0] == 'map_script' and p[1] == 'MAP_SCRIPT_ON_FRAME_TABLE':
                tab = labels.get(p[2])
                if tab:
                    for tl in tab[1]:
                        q = [t for t in re.split(r'[\s,]+', tl) if t]
                        if len(q) >= 4 and q[0] == 'map_script_2':
                            entries.append((q[3], 'frame', None, f'when {q[1]} == {q[2]}', None))
    seen = set()
    # Frame scripts: the player's place isn't known. Guess it: of the
    # warps, trigger tiles and people one can talk to, the one nearest the
    # people the scene moves.
    cands = [(w['x'], w['y']) for w in m.get('warp_events', [])]
    cands += [(c['x'], c['y']) for c in m.get('coord_events', [])]
    for e in m.get('object_events', []):
        if 'x' in e and e.get('script') not in (None, 'NULL', '0x0'):
            cands += [(e['x'], e['y'] + 1), (e['x'] + 1, e['y']), (e['x'] - 1, e['y'])]
    fixed = []
    for lab, kind, player, note, talked in entries:
        if kind == 'frame' and cands:
            touched = []
            def collect(l, d=0, seen_l=set()):
                if d > 4 or l in seen_l or l not in labels:
                    return
                seen_l.add(l)
                for line in labels[l][1]:
                    p = [t for t in re.split(r'[\s,]+', line) if t]
                    if len(p) >= 2 and p[0] in ('applymovement', 'applymovement2'):
                        w = resolve_id(p[1], objs_by_name)
                        if w and w in objs:
                            touched.append((objs[w]['x'], objs[w]['y']))
                    if p and (p[0] in ('call', 'goto') or p[0].startswith(('goto_if', 'call_if'))) and len(p) >= 2:
                        collect(p[-1], d + 1, seen_l)
            collect(lab, 0, set())
            if touched:
                cx = sum(t[0] for t in touched) / len(touched)
                cy = sum(t[1] for t in touched) / len(touched)
                player = min(cands, key=lambda c: (c[0] - cx) ** 2 + (c[1] - cy) ** 2)
                note += f' (player guessed at {player[0]},{player[1]})'
        fixed.append((lab, kind, player, note, talked))
    entries = fixed
    for lab, kind, player, note, talked in entries:
        if (lab, player) in seen:
            continue
        seen.add((lab, player))
        run_script(mapname, lab, kind, player, objs, objs_by_name, note, talked)

os.makedirs(OUT, exist_ok=True)
json.dump(findings, open(os.path.join(OUT, 'findings.json'), 'w'), indent=1)
cnt = collections.Counter(f['issue'] for f in findings)
print(len(findings), dict(cnt))
print(len({f['map'] for f in findings}), 'maps', dict(STATS))

print(UNRES.most_common(40))
