"""The intro's leaves scene, decoded from its tiles and maps, and the pixel
map that turns it into the art round it (romfs/stage/leaves.bin).

tools/gen_intro_map.py makes the map from 3ds_port/scripts/gen_intro_margins.py;
the recipe carries it as op ["I", literal_offset, length] over the scene's
input files (recipe "inputs"). Integer work only, so every computer gets the
same bytes. The Go builder (builder/go) does the same.
"""

from __future__ import annotations

import struct
from pathlib import Path

SCENE = "graphics/intro/scene_1/"
TILES = SCENE + "bg.4bpp"
MAPS = [SCENE + "bg%d_map.bin" % i for i in range(4)]
WIDTH, HEIGHT = 240, 256
CONST = 0x80000000


def decode_layer(tiles: bytes, tilemap: bytes) -> list[int]:
    """One layer's pixels, 256 rows of 240: bank << 4 | index, or 0xFF."""
    entries = list(struct.unpack("<%dH" % (len(tilemap) // 2), tilemap))
    entries += [0] * (32 * 32 - len(entries))
    out = [0xFF] * (WIDTH * HEIGHT)
    for r in range(32):
        for c in range(30):
            e = entries[r * 32 + c]
            base = (e & 1023) * 32
            bank = e >> 12
            for y in range(8):
                for x in range(8):
                    b = tiles[base + y * 4 + x // 2] if base + 32 <= len(tiles) else 0
                    v = (b >> ((x & 1) * 4)) & 15
                    sx = 7 - x if e & 0x400 else x
                    sy = 7 - y if e & 0x800 else y
                    if v:
                        out[(r * 8 + sy) * WIDTH + c * 8 + sx] = (bank << 4) | v
    return out


def load_scene(files: dict[str, bytes]) -> list[list[int]]:
    return [decode_layer(files[TILES], files[MAPS[L]]) for L in range(4)]


def load_scene_dir(scene_dir: Path) -> list[list[int]]:
    scene_dir = Path(scene_dir)
    return load_scene({TILES: (scene_dir / "bg.4bpp").read_bytes(),
                       **{MAPS[L]: (scene_dir / ("bg%d_map.bin" % L)).read_bytes() for L in range(4)}})


def apply_map(mapping: bytes, scene: list[list[int]]) -> bytes:
    out = bytearray()
    for (w,) in struct.iter_unpack("<I", mapping):
        if w & CONST:
            out.append(w & 0xFF)
        else:
            L, y, x = w >> 16, (w >> 8) & 0xFF, w & 0xFF
            out.append(scene[L][y * WIDTH + x])
    return bytes(out)
