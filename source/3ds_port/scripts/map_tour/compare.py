#!/usr/bin/env python3
"""Compares the map tour's 3DS pictures with the GBA build's.

Each 3DS picture (400x240, the top screen) holds the GBA's 240x160 view
somewhere near its middle; it is found by trying the places around it, and
the two are compared pixel by pixel there. A pixel differs when a channel is
more than THRESHOLD apart (the two builds' colours are converted from the
same 15-bit values, so only real differences pass that).

    compare.py gba_dir 3ds_dir map_tour_list.tsv out_dir

out_dir gets results.tsv (every map, worst first) and, for each map that
differs, NNNN.jpg: the GBA picture, the 3DS one, and the differences in red.
"""
import os
import sys

import numpy as np
from PIL import Image

THRESHOLD = 24
# The share of the view that may differ before a map is listed.
LISTED = 0.005
GW, GH = 240, 160
SEARCH_X = range(64, 97)
SEARCH_Y = range(24, 65)


ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))


def map_shapes():
    """Each map constant's folder and layout size (data/maps, layouts.json)."""
    import glob
    import json
    layouts = {l["id"]: (l["width"], l["height"])
               for l in json.load(open(os.path.join(ROOT, "data", "layouts", "layouts.json")))["layouts"]
               if "width" in l}
    out = {}
    for f in glob.glob(os.path.join(ROOT, "data", "maps", "*", "map.json")):
        d = json.load(open(f))
        out[d.get("id")] = (os.path.basename(os.path.dirname(f)), layouts.get(d.get("layout")))
    return out


def painted_cells(folder):
    """The cells painted by hand in the edge painter (scripts/painted): the
    3DS shows them as painted, which comes first, whatever the GBA shows."""
    import glob
    import json
    cells = set()
    for f in glob.glob(os.path.join(ROOT, "3ds_port", "scripts", "painted", folder + "_*.json")):
        d = json.load(open(f))
        for key in ("paintText", "paint"):
            v = d.get(key) or {}
            if isinstance(v, str):
                v = json.loads(v)
            for k in v:
                x, y = k.split(",")
                cells.add((int(x), int(y)))
    return cells


def own_ground(shape, folder, px, py):
    """The GBA view's pixels to compare: the map's own cells, not the 3DS's
    painted ones or what lies past the map's edge (the 3DS's edge art, made
    to be different from the GBA's border)."""
    keep = np.ones((GH, GW), bool)
    if shape is None:
        return keep, 0
    painted = painted_cells(folder)
    w, h = shape
    left, top = px - 7, py - 4
    for row in range(10):
        for col in range(15):
            cx, cy = left + col, top + row
            if (cx, cy) in painted or not (0 <= cx < w and 0 <= cy < h):
                keep[row * 16:row * 16 + 16, col * 16:col * 16 + 16] = False
    return keep, len(painted)


def read_index(path):
    rows = {}
    if not os.path.exists(path):
        return rows
    for line in open(path):
        parts = line.rstrip("\n").split("\t")
        if parts[0] == "SHOT":
            parts = parts[1:]
        elif not parts[0].isdigit():
            continue
        if len(parts) >= 7:
            rows[int(parts[0])] = [int(v) for v in parts[:7]]
    return rows


def notes(path):
    out = {}
    if not os.path.exists(path):
        return out
    for line in open(path):
        parts = line.rstrip("\n").split("\t")
        if parts[0] in ("CRASH", "GAVEUP", "NOMAP") and len(parts) > 1:
            out[int(parts[1])] = parts[0]
    return out


def gba_notes(tour_txt):
    out = {}
    if not os.path.exists(tour_txt):
        return out
    for line in open(tour_txt, errors="replace"):
        parts = line.split()
        if len(parts) >= 3 and parts[0] == "TOUR" and parts[1] in ("CRASH", "GAVEUP", "NOMAP"):
            out[int(parts[2])] = parts[1]
    return out


def place(gba, top):
    """Where the GBA view sits in the 3DS picture: the offset that matches it
    best, searched coarse to fine."""
    g = gba.astype(np.int16)
    t = top.astype(np.int16)
    best = None
    for dy in SEARCH_Y[::2]:
        for dx in SEARCH_X[::2]:
            d = np.abs(t[dy:dy + GH:2, dx:dx + GW:2] - g[::2, ::2]).mean()
            if best is None or d < best[0]:
                best = (d, dx, dy)
    _, bx, by = best
    for dy in range(by - 2, by + 3):
        for dx in range(bx - 2, bx + 3):
            if dy < 0 or dx < 0 or dy + GH > t.shape[0] or dx + GW > t.shape[1]:
                continue
            d = np.abs(t[dy:dy + GH, dx:dx + GW] - g).mean()
            if d < best[0]:
                best = (d, dx, dy)
    return best[1], best[2]


def main():
    gba_dir, ctr_dir, list_path, out_dir = sys.argv[1:5]
    os.makedirs(out_dir, exist_ok=True)
    names = {}
    for line in open(list_path):
        i, g, n, name = line.rstrip("\n").split("\t")
        names[int(i)] = name
    gba_rows = read_index(os.path.join(gba_dir, "index.tsv"))
    ctr_rows = read_index(os.path.join(ctr_dir, "index.tsv"))
    ctr_notes = notes(os.path.join(ctr_dir, "index.tsv"))
    g_notes = gba_notes(os.path.join(gba_dir, "..", "gba_tour.txt"))
    shapes = map_shapes()
    results = []
    for index in sorted(names):
        name = names[index]
        g_png = os.path.join(gba_dir, "%04d.png" % index)
        c_png = os.path.join(ctr_dir, "%04d.png" % index)
        if index not in gba_rows or index not in ctr_rows or not os.path.exists(g_png) or not os.path.exists(c_png):
            why = []
            if index not in gba_rows:
                why.append("GBA: " + g_notes.get(index, "no picture"))
            if index not in ctr_rows or not os.path.exists(c_png):
                why.append("3DS: " + ctr_notes.get(index, "no picture"))
            results.append((index, name, -1.0, "; ".join(why), None))
            continue
        gba = np.asarray(Image.open(g_png).convert("RGB"))
        top = np.asarray(Image.open(c_png).convert("RGB"))
        dx, dy = place(gba, top)
        view = top[dy:dy + GH, dx:dx + GW]
        differs = (np.abs(view.astype(np.int16) - gba.astype(np.int16)).max(axis=2) > THRESHOLD)
        folder, shape = shapes.get(name, (None, None))
        keep, _ = own_ground(shape, folder, ctr_rows[index][5], ctr_rows[index][6]) if folder else (np.ones((GH, GW), bool), 0)
        differs &= keep
        share = differs.sum() / max(keep.sum(), 1)
        what = []
        if not keep.all():
            what.append("%d%% of the view is painted or past the map's edge (not compared)" % round(100 * (1 - keep.mean())))
        g_at, c_at = gba_rows[index][3:5], ctr_rows[index][3:5]
        if g_at != c_at:
            what.append("ended on another map (GBA %d.%d, 3DS %d.%d)" % (g_at[0], g_at[1], c_at[0], c_at[1]))
        if (dx, dy) != (80, 40):
            what.append("view at %d,%d" % (dx, dy))
        results.append((index, name, share, "; ".join(what), (gba, view, differs, top, dx, dy)))
    # Worst first; maps without both pictures last.
    results.sort(key=lambda r: -r[2] if r[2] >= 0 else 1.0)
    with open(os.path.join(out_dir, "results.tsv"), "w") as out:
        out.write("index\tmap\tdiffering\tnote\n")
        for index, name, share, note, data in results:
            out.write("%d\t%s\t%s\t%s\n" % (index, name, "%.4f" % share if share >= 0 else "-", note))
            if data is None or share < LISTED:
                continue
            gba, view, differs, top, dx, dy = data
            marked = (view * 0.35).astype(np.uint8)
            marked[differs] = (255, 40, 40)
            sheet = np.zeros((GH + 8 + 240, 3 * GW + 16, 3), np.uint8)
            sheet[:GH, :GW] = gba
            sheet[:GH, GW + 8:2 * GW + 8] = view
            sheet[:GH, 2 * GW + 16:] = marked
            # The whole 3DS picture under them, the GBA's view outlined.
            whole = top.copy()
            whole[dy, dx:dx + GW] = whole[dy + GH - 1, dx:dx + GW] = (255, 220, 0)
            whole[dy:dy + GH, dx] = whole[dy:dy + GH, dx + GW - 1] = (255, 220, 0)
            sheet[GH + 8:, (3 * GW + 16 - 400) // 2:(3 * GW + 16 - 400) // 2 + 400] = whole
            Image.fromarray(sheet).save(os.path.join(out_dir, "%04d.jpg" % index), quality=88)
    listed = sum(1 for r in results if r[2] >= LISTED)
    missing = sum(1 for r in results if r[2] < 0)
    print("%d maps: %d differ, %d without both pictures" % (len(results), listed, missing))


if __name__ == "__main__":
    main()
