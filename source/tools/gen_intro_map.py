#!/usr/bin/env python3
"""The intro's leaves margins (romfs/stage/leaves.bin) as a pixel map.

3ds_port/scripts/gen_intro_margins.py draws the art round the intro's leaves
scene for the wider 3DS view. Most of it is the port's own drawing (leaves,
grass, hills, clouds, from fixed colours); the rest carries the scene's own
pixels on past its edges. A release may not hold those scene pixels, and the
builder should not have to run the generator (its sines and its random
numbers would have to match Python's on every computer to the last bit). So
the generator is run once here, every pixel the scene supplies is traced to
where it came from, and the result is a map with one u32 per output byte:

    bit 31 set   the byte itself (bits 0-7): the port's drawing, or no pixel
    bit 31 clear a scene pixel: layer << 16 | y << 8 | x, written as
                 bank << 4 | index, or 0xFF where the scene is transparent

The builder applies the map to the scene it rebuilds from the player's ROM
(builder/emerald3ds_builder/introscene.py; recipe op "I"). This tool checks
that the map gives back the generator's output exactly.
"""

from __future__ import annotations

import argparse
import importlib.util
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "builder"))
from emerald3ds_builder import introscene  # noqa: E402

CONST = 0x80000000


class Src(tuple):
    """A scene pixel that remembers where it came from."""

    ref: tuple


def load_generator():
    spec = importlib.util.spec_from_file_location("gen_intro_margins",
                                                  ROOT / "3ds_port" / "scripts" / "gen_intro_margins.py")
    g = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(g)
    return g


def traced_map(scene_dir: Path) -> tuple[bytes, bytes]:
    """(the generator's output, its map) for the scene in scene_dir."""
    g = load_generator()
    g.SCENE = scene_dir
    real = g.encode(g.generate())

    g = load_generator()
    g.SCENE = scene_dir
    original_pic = g.pic

    def pic(L):
        first = L not in g.PICS
        out = original_pic(L)
        if first:
            for y, row in enumerate(out):
                for x, c in enumerate(row):
                    if c is not None:
                        s = Src(c)
                        s.ref = (L, y, x)
                        row[x] = s
        return out

    g.pic = pic
    prov = {}

    def put(self, x, y, color, ref=None):
        if ref is None and isinstance(color, Src):
            ref = color.ref
        if not (0 <= y < g.H):
            return
        if 0 <= x < 240:
            if self.patchable(x, y):
                self.patch[(x, y)] = color
                prov[(id(self), "patch", x, y)] = ref
            return
        if x < 0:
            side, cx = "left", -1 - x
        else:
            side, cx = "right", x - 240
        if 0 <= cx < g.W:
            self.c[side].set(cx, y, color)
            prov[(id(self.c[side]), cx, y)] = ref

    g.Margins.put = put

    def continue_texture(m, y0, y1, sides=("left", "right"), span=32):
        # gen_intro_margins.continue_texture, with the transparent pixels it
        # copies traced too
        P = g.pic(m.L)
        for side in sides:
            for y in range(y0, y1):
                p = g.row_period(P[y], side, span) or 2
                for x in m.xs(side):
                    if side == "right":
                        src = 240 - p + ((x - 240) % p)
                    else:
                        src = (x % p + p) % p
                    m.put(x, y, P[y][src], (m.L, y, src))

    g.continue_texture = continue_texture

    margins = {}
    for L, fn in ((3, g.layer3), (2, g.layer2), (1, g.layer1), (0, g.layer0)):
        margins[L] = fn()

    words = [CONST | b for b in g.MAGIC]

    def word(c, ref):
        if ref is not None:
            return ref[0] << 16 | ref[1] << 8 | ref[2]
        return CONST | (0xFF if c is None else (c[0] << 4) | c[1])

    for L in range(4):
        m = margins[L]
        sky_ref = (3, 0, 0) if L == 3 else None  # layer3(): m.sky = pic(3)[0][0]
        words.append(word(m.sky, sky_ref))
        left, right = m.c["left"], m.c["right"]
        for y in range(g.H):
            for x in range(-g.W, g.PATCH):
                if x < 0:
                    words.append(word(left.get(-1 - x, y), prov.get((id(left), -1 - x, y))))
                else:
                    c = m.patch.get((x, y))
                    words.append(word(c, prov.get((id(m), "patch", x, y)) if (x, y) in m.patch else None))
        for y in range(g.H):
            for x in range(g.W):
                words.append(word(right.get(x, y), prov.get((id(right), x, y))))
    mapping = struct.pack("<%dI" % len(words), *words)

    rebuilt = introscene.apply_map(mapping, introscene.load_scene_dir(scene_dir))
    if rebuilt != real:
        bad = next(i for i in range(min(len(rebuilt), len(real))) if rebuilt[i] != real[i])
        raise SystemExit("gen_intro_map: the map does not give the generator's output (%d/%d bytes, "
                         "first difference at %d)" % (len(rebuilt), len(real), bad))
    return real, mapping


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--scene", type=Path, default=ROOT / "graphics" / "intro" / "scene_1")
    ap.add_argument("--out", type=Path, required=True)
    args = ap.parse_args()
    real, mapping = traced_map(args.scene)
    words = struct.unpack("<%dI" % (len(mapping) // 4), mapping)
    refs = sum(1 for w in words if not w & CONST)
    args.out.write_bytes(mapping)
    print("gen_intro_map: %d bytes, %d from the scene, %d the port's own -> %s"
          % (len(real), refs, len(real) - refs, args.out))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
