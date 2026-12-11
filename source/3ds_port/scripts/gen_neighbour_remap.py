#!/usr/bin/env python3
"""
Neighbouring-map metatile remap for the widened 3DS field view.

The field draws the map across a connection with the CURRENT map's tilesets,
as the GBA does. The GBA only ever shows about 7 metatiles past the edge, and
maps are made so that strip looks right; the 3DS top screen reaches further,
into the neighbour's own art (rocks, roofs, ponds), which then shows as the
wrong tiles. For every pair of connected layouts whose tilesets differ, this
renders each metatile the neighbour uses as it looks in its own tilesets, and
picks the metatile of the current tilesets that looks the same or closest.
fieldmap.c draws neighbouring cells through that table.

Writes src/data/ctr_neighbour_remap.h.
"""
import argparse
import json
import os
import re
import sys

import numpy as np

SPLIT = {"emerald": (512, 512, 6), "frlg": (640, 640, 7), "hns": (640, 640, 7)}
VERSION_ENUM = {"emerald": 0, "frlg": 1, "hns": 2}
POOR_RMS = float(os.environ.get("CTR_REMAP_POOR", "38"))
FLAT_STD = 14.0
CLOSE = 40.0
RAW_OK = float(os.environ.get("CTR_REMAP_RAW", "12"))
GOOD = float(os.environ.get("CTR_REMAP_GOOD", "20"))
GROUND_COUNT = 12
PRIMARY_OK = 60.0
SECONDARY_OK = 4.0
GOOD_FULL = 25.0
DETAIL_STD = 40.0


def parse_tilesets(root):
    # Only the tilesets the game builds: those outside the per-game blocks and
    # those in the HnS one (#if !IS_FRLG && !IS_HNS / #elif IS_FRLG / #elif IS_HNS).
    kept, section = [], "common"
    for line in open(os.path.join(root, "src/data/tilesets/headers.h")):
        stripped = line.strip()
        if stripped.startswith("#if !IS_FRLG && !IS_HNS"):
            section = "emerald"
        elif stripped.startswith("#elif IS_FRLG"):
            section = "frlg"
        elif stripped.startswith("#elif IS_HNS"):
            section = "hns"
        elif stripped.startswith("#endif") and section != "common":
            section = "common"
        elif section in ("common", "hns"):
            kept.append(line)
    text = "".join(kept)
    tilesets = {}
    for m in re.finditer(r"const struct Tileset (\w+) =\s*\{(.*?)\};", text, re.S):
        body = m.group(2)
        field = lambda k: (re.search(r"\.%s\s*=\s*([\w]+)" % k, body) or [None, None])[1]
        tilesets[m.group(1)] = {
            "secondary": field("isSecondary") == "TRUE",
            "tiles": field("tiles"), "palettes": field("palettes"),
            "metatiles": field("metatiles"),
        }
    gfx = open(os.path.join(root, "src/data/tilesets/graphics.h")).read()
    tiles_path = {m.group(1): m.group(2) for m in re.finditer(
        r"const u32 (\w+)\[\]\s*=\s*INCBIN_U32\(\"([^\"]+)\"\)", gfx)}
    pal_paths = {}
    for m in re.finditer(r"const u16 (\w+)\[\]\[16\]\s*=\s*\{(.*?)\};", gfx, re.S):
        pal_paths[m.group(1)] = re.findall(r"INCBIN_U16\(\"([^\"]+)\"\)", m.group(2))
    meta = open(os.path.join(root, "src/data/tilesets/metatiles.h")).read()
    meta_path = {m.group(1): m.group(2) for m in re.finditer(
        r"const u16 (\w+)\[\]\s*=\s*INCBIN_U16\(\"([^\"]+)\"\)", meta)}
    for name, ts in tilesets.items():
        tp = tiles_path.get(ts["tiles"])
        ts["tiles_file"] = None
        if tp:
            base = os.path.join(root, os.path.dirname(tp), "tiles.4bpp")
            ts["tiles_file"] = base if os.path.exists(base) else None
        ts["pal_files"] = [os.path.join(root, p) for p in pal_paths.get(ts["palettes"], [])]
        mp = meta_path.get(ts["metatiles"])
        ts["meta_file"] = os.path.join(root, mp) if mp else None
    return tilesets


class TilesetData:
    def __init__(self, ts):
        raw = np.fromfile(ts["tiles_file"], dtype=np.uint8) if ts["tiles_file"] else np.zeros(0, np.uint8)
        n = len(raw) // 32
        lo, hi = raw[: n * 32] & 15, raw[: n * 32] >> 4
        px = np.stack([lo, hi], axis=1).reshape(n, 8, 8)
        self.tiles = px
        self.pals = []
        for f in ts["pal_files"]:
            c = np.fromfile(f, dtype="<u2")[:16] if os.path.exists(f) else np.zeros(16, np.uint16)
            if len(c) < 16:
                c = np.pad(c, (0, 16 - len(c)))
            rgb = np.stack([(c & 31), (c >> 5) & 31, (c >> 10) & 31], axis=1).astype(np.float64) * 8.0
            self.pals.append(rgb)
        self.meta = np.fromfile(ts["meta_file"], dtype="<u2").reshape(-1, 8) if ts["meta_file"] and os.path.exists(ts["meta_file"]) else np.zeros((0, 8), np.uint16)


_cache = {}


def load(tilesets, name):
    if name not in _cache:
        _cache[name] = TilesetData(tilesets[name]) if name in tilesets and tilesets[name]["tiles_file"] else None
    return _cache[name]


class Pair:
    """A primary + secondary tileset as one layout version shows them."""

    def __init__(self, pri, sec, version):
        self.pri, self.sec = pri, sec
        self.ntiles, self.nmeta, self.npals = SPLIT[version]
        black = np.zeros((16, 3), np.float64)
        self.pals = [(pri.pals[i] if i < len(pri.pals) else black) for i in range(self.npals)]
        self.pals += [(sec.pals[i] if i < len(sec.pals) else black) for i in range(self.npals, 16)]
        self.backdrop = self.pals[0][0]
        self.count_pri = min(len(pri.meta), self.nmeta)
        self.count_sec = min(len(sec.meta), 1024 - self.nmeta)
        self._renders = {}

    def ids(self):
        return list(range(self.count_pri)) + list(range(self.nmeta, self.nmeta + self.count_sec))

    def tile(self, index):
        if index < self.ntiles:
            src, i = self.pri.tiles, index
        else:
            src, i = self.sec.tiles, index - self.ntiles
        if i < len(src):
            return src[i]
        return np.zeros((8, 8), np.uint8)

    def render(self, mid):
        if mid in self._renders:
            return self._renders[mid]
        if mid < self.nmeta:
            entries = self.pri.meta[mid] if mid < len(self.pri.meta) else None
        else:
            j = mid - self.nmeta
            entries = self.sec.meta[j] if j < len(self.sec.meta) else None
        img = np.empty((16, 16, 3), np.float64)
        img[:] = self.backdrop
        if entries is not None:
            for layer in range(2):
                for k in range(4):
                    e = int(entries[layer * 4 + k])
                    t = self.tile(e & 0x3FF)
                    if e & 0x400:
                        t = t[:, ::-1]
                    if e & 0x800:
                        t = t[::-1, :]
                    pal = self.pals[(e >> 12) & 15]
                    oy, ox = (k >> 1) * 8, (k & 1) * 8
                    mask = t != 0
                    block = img[oy:oy + 8, ox:ox + 8]
                    block[mask] = pal[t[mask]]
        self._renders[mid] = img
        return img


def shape(img):
    luma = img @ np.array([0.299, 0.587, 0.114])
    luma = luma.reshape(8, 2, 8, 2).mean(axis=(1, 3))
    return (luma - luma.mean()).ravel()


def features(img):
    small = img.reshape(8, 2, 8, 2, 3).mean(axis=(1, 3)).ravel()
    return np.concatenate([small * 2.0, img.ravel() * 0.5])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", required=True)
    ap.add_argument("--out", required=True)
    args = ap.parse_args()
    root = args.root

    tilesets = parse_tilesets(root)
    layouts = {l["id"]: l for l in json.load(open(os.path.join(root, "data/layouts/layouts.json")))["layouts"]
               if "primary_tileset" in l}
    maps = {}
    for d in os.listdir(os.path.join(root, "data/maps")):
        f = os.path.join(root, "data/maps", d, "map.json")
        if os.path.exists(f):
            m = json.load(open(f))
            maps[m["id"]] = m

    # (current pri, sec, version, neighbour pri, sec, version) -> metatile ids the neighbour uses
    wanted = {}
    blocks = {}
    for m in maps.values():
        cur = layouts.get(m.get("layout"))
        if not cur:
            continue
        for c in m.get("connections") or []:
            other = maps.get(c.get("map"))
            nb = layouts.get(other.get("layout")) if other else None
            if not nb or c.get("direction") not in ("up", "down", "left", "right"):
                continue
            cv, nv = cur.get("layout_version") or "emerald", nb.get("layout_version") or "emerald"
            key = (cur["primary_tileset"], cur["secondary_tileset"], cv,
                   nb["primary_tileset"], nb["secondary_tileset"], nv)
            if key[:2] == key[3:5] and cv == nv:
                continue
            blk = os.path.join(root, nb["blockdata_filepath"])
            if not os.path.exists(blk):
                continue
            grid = (np.fromfile(blk, dtype="<u2") & 0x3FF).reshape(nb["height"], nb["width"])
            wanted.setdefault(key, set()).update(int(v) for v in np.unique(grid))
            seen = blocks.setdefault(key[3:], {})
            seen[nb["id"]] = grid

    # Metatiles each tileset pair's own maps are built from, and how often.
    used = {}
    for l in layouts.values():
        blk = os.path.join(root, l["blockdata_filepath"])
        if not os.path.exists(blk):
            continue
        k = (l["primary_tileset"], l["secondary_tileset"], l.get("layout_version") or "emerald")
        ids, counts = np.unique(np.fromfile(blk, dtype="<u2") & 0x3FF, return_counts=True)
        tally = used.setdefault(k, {})
        for i, n in zip(ids.tolist(), counts.tolist()):
            tally[i] = tally.get(i, 0) + n

    tables = []
    for key in sorted(wanted):
        cp, cs, cv, np_, ns, nv = key
        parts = [load(tilesets, n) for n in (cp, cs, np_, ns)]
        if any(p is None for p in parts):
            print("neighbour remap: skipping %s (tileset data missing)" % (key,), file=sys.stderr)
            continue
        cur = Pair(parts[0], parts[1], cv)
        nb = Pair(parts[2], parts[3], nv)
        cand_ids = cur.ids()
        id_index = {m: k for k, m in enumerate(cand_ids)}
        cand = np.stack([features(cur.render(i)) for i in cand_ids])
        cand_sq = (cand ** 2).sum(axis=1)
        cand_px = np.stack([cur.render(i).reshape(-1, 3) for i in cand_ids])
        cand_mean = cand_px.mean(axis=1)
        cand_shape = np.stack([shape(cur.render(i)) for i in cand_ids])
        cand_coarse = np.stack([cur.render(i).reshape(4, 4, 4, 4, 3).mean(axis=(1, 3)).ravel() for i in cand_ids])
        # Ground: the plain metatiles these maps are most built from (grass,
        # path, water), what art with no look-alike here is drawn as.
        common = used.get(key[:3], {})
        ranked = sorted(range(len(cand_ids)), key=lambda k: -common.get(cand_ids[k], 0))
        ground = [k for k in ranked if common.get(cand_ids[k], 0) > 0
                  and cand_px[k].std(axis=0).max() < FLAT_STD][:GROUND_COUNT]

        def coarse(img):
            return img.reshape(4, 4, 4, 4, 3).mean(axis=(1, 3))

        # Where each metatile sits in the neighbour's maps, for what lies
        # around it.
        around = {}
        for grid in blocks[key[3:]].values():
            h, w = grid.shape
            for dy, dx in ((0, 1), (0, -1), (1, 0), (-1, 0)):
                src = grid[max(0, -dy):h - max(0, dy), max(0, -dx):w - max(0, dx)]
                dst = grid[max(0, dy):h - max(0, -dy), max(0, dx):w - max(0, -dx)]
                for a_id, b_id in zip(src.ravel().tolist(), dst.ravel().tolist()):
                    if a_id != b_id:
                        tally = around.setdefault(a_id, {})
                        tally[b_id] = tally.get(b_id, 0) + 1

        remap = {}
        lost = []
        kept = matched = grounded = 0
        same_primary = cp == np_ and cv == nv
        for mid in sorted(wanted[key]):
            if mid >= 1024:
                continue
            own = nb.render(mid)
            in_cur = (mid < cur.count_pri) or (cur.nmeta <= mid < cur.nmeta + cur.count_sec)
            raw = np.sqrt(((coarse(own) - coarse(cur.render(mid))) ** 2).mean()) if in_cur else 1e9
            # 1. The primary half is a family of tilesets laid out alike: drawn
            #    as it is, a neighbour's tree comes out as this map's tree.
            #    Kept, unless it is no likeness at all.
            if mid < nb.nmeta and in_cur and (same_primary or raw <= PRIMARY_OK):
                kept += 1
                continue
            # The neighbour's own art drawn as it is only where it is the same
            # picture here (a shared flower, a shared ledge).
            if in_cur and raw <= (RAW_OK if mid < nb.nmeta else SECONDARY_OK):
                kept += 1
                continue
            # 2. The neighbour's own art (its secondary half): the closest
            #    metatile here, if it is a real look-alike (a rock, a pond's
            #    edge, a fence).
            q = features(own)
            dist = cand_sq - 2.0 * cand @ q + (q ** 2).sum()
            best = int(np.argmin(dist))
            look = cur.render(cand_ids[best])
            if (np.sqrt(((coarse(own) - coarse(look)) ** 2).mean()) <= GOOD
                    and np.sqrt(((own - look) ** 2).mean()) <= GOOD_FULL):
                matched += 1
                remap[mid] = cand_ids[best]
            else:
                lost.append(mid)
        # An object goes as a whole: a piece of the neighbour's own art that
        # does have a match here (a house's door) but sits mostly among
        # pieces that don't is dropped with them, rather than left floating.
        lost_set = set(lost)
        changed = True
        while changed:
            changed = False
            for mid in sorted(remap):
                if mid < nb.nmeta or mid in lost_set:
                    continue
                # Ground (dirt between crops) stands on its own.
                if nb.render(mid).reshape(-1, 3).std(axis=0).max() < DETAIL_STD:
                    continue
                tally = around.get(mid, {})
                total = sum(tally.values())
                gone = sum(n for other, n in tally.items() if other in lost_set)
                if total and gone * 2 >= total:
                    lost.append(mid)
                    lost_set.add(mid)
                    del remap[mid]
                    matched -= 1
                    changed = True
        # 3. Nothing like it here (a house, a blossom tree): drawn as what
        #    surrounds it in the neighbour's maps - its grass, its path - so it
        #    appears as the view comes near instead of as a stray shape.
        def plain_of(mid):
            shown = remap.get(mid, mid)
            if shown in id_index:
                return cand_px[id_index[shown]].std(axis=0).max() < FLAT_STD
            return False

        lost_set = set(lost)
        for _ in range(3):
            for mid in lost:
                tally = around.get(mid, {})
                # Ground around it first (grass, path), then anything.
                known = [(n, other) for other, n in tally.items() if other not in lost_set or other in remap]
                options = sorted((n, other) for n, other in known if plain_of(other))
                if not options:
                    options = sorted(known)
                if options:
                    other = options[-1][1]
                    remap[mid] = remap.get(other, other)
            lost = [m for m in lost if m not in remap]
            lost_set = set(lost)
        for mid in lost:
            if ground:
                mean = nb.render(mid).reshape(-1, 3).mean(axis=0)
                remap[mid] = cand_ids[ground[int(np.argmin(((cand_mean[ground] - mean) ** 2).sum(axis=1)))]]
        grounded = len(lost_set) + sum(1 for m in remap if m in around and m not in lost_set) - matched
        pairs = sorted((m, t) for m, t in remap.items() if m != t)
        if pairs:
            tables.append((key, pairs))
            print("neighbour remap: %s/%s -> %s/%s: %d kept, %d look-alike, %d as their surroundings" %
                  (ns, nv, cs, cv, kept, matched, len(pairs) - matched), file=sys.stderr)

    out = ["/* Generated by 3ds_port/scripts/gen_neighbour_remap.py. Do not edit. */", ""]
    for name in sorted({n for key, _ in tables for n in (key[0], key[1], key[3], key[4])}):
        out.append("extern const struct Tileset %s;" % name)
    out.append("")
    for i, (key, pairs) in enumerate(tables):
        out.append("static const u16 sCtrNeighbourRemap%d[][2] = {" % i)
        for a in range(0, len(pairs), 8):
            out.append("    " + " ".join("{%d, %d}," % p for p in pairs[a:a + 8]))
        out.append("};")
    out.append("")
    out.append("static const struct CtrNeighbourRemap sCtrNeighbourRemaps[] = {")
    for i, (key, pairs) in enumerate(tables):
        cp, cs, cv, np_, ns, nv = key
        out.append("    {&%s, &%s, &%s, &%s, %d, %d, %d, sCtrNeighbourRemap%d}," %
                   (cp, cs, np_, ns, VERSION_ENUM[cv], VERSION_ENUM[nv], len(pairs), i))
    out.append("};")
    out.append("")
    os.makedirs(os.path.dirname(args.out), exist_ok=True)
    open(args.out, "w").write("\n".join(out))
    print("neighbour remap: %d tables, %d entries" % (len(tables), sum(len(p) for _, p in tables)), file=sys.stderr)


if __name__ == "__main__":
    main()
