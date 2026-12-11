#!/usr/bin/env python3
"""The wide-screen rule for scenes, from a scene tour's port.log (build with CtrSceneWatch_Frame).

On the GBA's own screen a scene plays as the GBA's did: someone its script adds or removes there is
the scene's own doing. In the strips that only the 3DS shows, nobody may appear, vanish or be moved
more than a step while the screen is lit - the GBA hid that, the 3DS would show it.

    screen_rule.py port.log [more logs ...] [--list scene_tour_list.tsv] [--out screen_report.md]

Tiles from the player:  GBA screen  -7..+7 across, -5..+4 down;  3DS top screen  -12..+12 across, -7..+8 down.
A fault is a watch line (appeared / vanished / jumped) inside the 3DS screen, outside the GBA screen,
with the screen lit, not on a door or stairs tile.  Also a fault (11-30, the officer in Elm's lab):
anyone a script removed who is still shown when the scene ends ("runoff: removed local N still shown",
CtrRunOff_LogLeftovers), and a "stays till out of sight" line on a map that fits in the view ("beyond 0").
Exit code 0: no fault.
"""
import argparse, collections, re, sys

SCENE = re.compile(r'map tour: (SCENE|TIMEOUT|SHOT) (\d+)')
WATCH = re.compile(r'watch: slot (\d+) local (\d+) gfx (\d+) (appeared|vanished|jumped)(?: ([+-]\d+),([+-]\d+) to| at) ([+-]\d+),([+-]\d+) dark (\d) warp (\d)(?: edge (\d))?')
LEFTOVER = re.compile(r'runoff: removed local (\d+) still shown at (\d+),(\d+) \(([+-]\d+),([+-]\d+) from the player\)')
LINGER = re.compile(r'runoff: local (\d+) at its nearest to the screen.s edge, (\d+),(\d+); stays till out of sight(?: \(beyond (\d)\))?')
GBA = (-7, 7, -5, 4)
CTR = (-12, 12, -7, 8)


def inside(box, dx, dy):
    return box[0] <= dx <= box[1] and box[2] <= dy <= box[3]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('logs', nargs='+')
    ap.add_argument('--list')
    ap.add_argument('--out', default='screen_report.md')
    a = ap.parse_args()
    names = {}
    if a.list:
        for l in open(a.list).read().splitlines()[1:]:
            f = l.split('\t')
            if f and f[0].isdigit():
                names[int(f[0])] = f'{f[1]} / {f[2]}'
    faults, as_gba, scenes, lines = collections.defaultdict(list), collections.defaultdict(list), set(), 0
    by_edge = collections.defaultdict(list)
    for p in a.logs:
        scene = None
        for line in open(p, errors='replace'):
            m = SCENE.search(line)
            if m:
                if m.group(1) == 'SCENE':
                    scene = int(m.group(2))
                    scenes.add(scene)
                    faults.pop(scene, None)
                    as_gba.pop(scene, None)
                elif m.group(1) == 'SHOT':
                    # The scene is over: what follows is the tour warping to the next one
                    # (people put down on the new map before its SCENE line), not a scene.
                    scene = None
                continue
            if scene is not None:
                m = LEFTOVER.search(line)
                if m:
                    faults[scene].append(f'local {m.group(1)} removed by the script but still shown when the scene ended, '
                                         f'at {m.group(2)},{m.group(3)} ({m.group(4)},{m.group(5)} from the player)')
                    continue
                m = LINGER.search(line)
                if m:
                    if m.group(4) == '0':
                        faults[scene].append(f'local {m.group(1)} left standing at {m.group(2)},{m.group(3)} '
                                             f'("stays till out of sight" on a map that fits in the view)')
                    elif m.group(4) is None:
                        as_gba[scene].append(f'local {m.group(1)} stays till out of sight at {m.group(2)},{m.group(3)} '
                                             f'(a log from before hns677: whether the map fits the view not logged)')
                    continue
            m = WATCH.search(line)
            if not m or scene is None:
                continue
            lines += 1
            dx, dy, dark, warp = int(m.group(7)), int(m.group(8)), m.group(9) == '1', m.group(10) == '1'
            what = f'local {m.group(2)} (gfx {m.group(3)}) {m.group(4)} at {dx:+d},{dy:+d} from the player'
            if m.group(4) == 'jumped':
                what += f' (moved {m.group(5)},{m.group(6)} in one frame)'
            if dark or warp or not inside(CTR, dx, dy):
                continue
            # Walked off the map on a side with no connection (the Battle
            # Arena's opponent, hns686): the map's edge, not the wide view.
            if m.group(11) == '1' and m.group(4) == 'vanished':
                by_edge[scene].append(what)
                continue
            (as_gba if inside(GBA, dx, dy) else faults)[scene].append(what)
    with open(a.out, 'w') as f:
        f.write('# Wide-screen rule: nobody appears, vanishes or jumps in the strips only the 3DS shows\n\n')
        f.write(f'- scenes played: {len(scenes)}; watch lines read: {lines}\n')
        f.write(f'- **scenes with a fault: {len(faults)}**\n')
        f.write(f'- scenes where it happens on the GBA\'s own screen (the scene\'s own doing; compare with the GBA if in doubt): {len(as_gba)}\n')
        f.write(f'- scenes where someone left by the map\'s edge (off the map on a side with no connection; not faults): {len(by_edge)}\n\n')
        if not lines:
            f.write('No watch lines found: the build has no CtrSceneWatch_Frame, or debug.txt was missing.\n\n')
        if faults:
            f.write('## Faults\n\n')
            for n in sorted(faults):
                f.write(f'### Scene {n}  {names.get(n, "")}\n\n')
                for w in faults[n][:12]:
                    f.write(f'- {w}\n')
                f.write(f'- sheet: `tour/scene_{n:03d}_a.png`\n\n')
        if by_edge:
            f.write('## Left by the map\'s edge (not faults)\n\n')
            for n in sorted(by_edge):
                f.write(f'- scene {n} {names.get(n, "")}: {len(by_edge[n])} (first: {by_edge[n][0]})\n')
            f.write('\n')
        if as_gba:
            f.write('## On the GBA\'s own screen (not faults)\n\n')
            for n in sorted(as_gba):
                f.write(f'- scene {n} {names.get(n, "")}: {len(as_gba[n])} (first: {as_gba[n][0]})\n')
    print(f'{len(scenes)} scenes, {lines} watch lines, {len(faults)} scenes with a fault -> {a.out}')
    sys.exit(1 if faults else 0)


if __name__ == '__main__':
    main()
