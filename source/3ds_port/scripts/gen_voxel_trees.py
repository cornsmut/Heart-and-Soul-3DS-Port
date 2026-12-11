#!/usr/bin/env python3
"""Pack the voxel tree artwork as a small, GPU-ready RGBA5551 texture."""

import argparse
from pathlib import Path
import struct

from PIL import Image

DIM = 128
SOURCES = (("tree_crown.png", (32, 36), (0, 0)),
           ("tree_trunk.png", (32, 32), (32, 0)),
           ("tree_small_crown.png", (16, 32), (32, 32)),
           ("tree_small_trunk.png", (16, 16), (48, 32)),
           ("tree_2_small_crown.png", (16, 32), (64, 0)),
           ("tree_2_small_trunk.png", (16, 16), (80, 0)))


def texel_offset(x, y):
    """8x8 Morton tiles, matching CtrVideo_Texel (top row is v=1)."""
    morton = sum(((x >> bit) & 1) << (2 * bit) |
                 ((y >> bit) & 1) << (2 * bit + 1) for bit in range(3))
    return ((y // 8) * (DIM // 8) + x // 8) * 64 + morton


def pack(assets):
    pixels = bytearray(DIM * DIM * 2)
    for name, size, (ox, oy) in SOURCES:
        with Image.open(assets / name) as source:
            if source.size != size:
                raise ValueError(f"{name}: expected {size}, got {source.size}")
            image = source.convert("RGBA")
        for y in range(size[1]):
            for x in range(size[0]):
                r, g, b, a = image.getpixel((x, y))
                value = ((r >> 3) << 11 | (g >> 3) << 6 |
                         (b >> 3) << 1 | int(a >= 128))
                struct.pack_into("<H", pixels, 2 * texel_offset(ox + x, oy + y), value)
    return pixels


HNS_TREE = (0x14, 0x15, 0x1C, 0x1D)  # Johto General: crown rows of a pine
HNS_GRASS = 0x01
HNS_CROWN_AT = (0, 64)
HNS_TRUNK_AT = (32, 64)


def hns_art(tileset):
    """Heart & Soul's pine from its own Johto General tileset: the crown is the
    upper layer of the 2x2 tree (32x32, on a 32x36 card with the bottom rows
    clear, as the General crown); the trunk card is its grass with the stump
    the lower layer draws under the tree above. None when the tileset is not
    in the tree (an Emerald build)."""
    tileset = Path(tileset)
    if not (tileset / "metatiles.bin").exists():
        return None
    tiles = (tileset / "tiles.4bpp").read_bytes()
    metatiles = (tileset / "metatiles.bin").read_bytes()
    palettes = []
    for i in range(7):
        raw = (tileset / "palettes" / ("%02d.gbapal" % i)).read_bytes()[:32]
        palettes.append([((c & 31) << 3, ((c >> 5) & 31) << 3, ((c >> 10) & 31) << 3)
                         for c in struct.unpack("<16H", raw)])

    def layer(metatile, which):
        img = Image.new("RGBA", (16, 16), (0, 0, 0, 0))
        entries = struct.unpack("<8H", metatiles[metatile * 16:metatile * 16 + 16])
        for k in range(4):
            e = entries[which * 4 + k]
            tile, hf, vf, pal = e & 0x3FF, (e >> 10) & 1, (e >> 11) & 1, e >> 12
            for y in range(8):
                for x in range(8):
                    sx, sy = (7 - x if hf else x), (7 - y if vf else y)
                    o = tile * 32 + sy * 4 + sx // 2
                    v = (tiles[o] >> (4 * (sx & 1))) & 15 if o < len(tiles) else 0
                    if v and pal < len(palettes):
                        img.putpixel(((k % 2) * 8 + x, (k // 2) * 8 + y), palettes[pal][v] + (255,))
        return img

    crown = Image.new("RGBA", (32, 36), (0, 0, 0, 0))
    for k, m in enumerate(HNS_TREE):
        crown.alpha_composite(layer(m, 1), ((k % 2) * 16, (k // 2) * 16))
    grass = Image.new("RGBA", (16, 16), (0, 0, 0, 255))
    grass.alpha_composite(layer(HNS_GRASS, 0))
    grass.alpha_composite(layer(HNS_GRASS, 1))
    # The upper layer also draws a little open grass beside the lower crown:
    # on the standing card that would be a fringe of ground, so it goes.
    ground = {grass.getpixel((x, y)) for y in range(16) for x in range(16)}
    for y in range(36):
        for x in range(32):
            if crown.getpixel((x, y)) in ground:
                crown.putpixel((x, y), (0, 0, 0, 0))
    trunk = Image.new("RGBA", (32, 32), (0, 0, 0, 255))
    for k in range(4):
        trunk.alpha_composite(grass, ((k % 2) * 16, (k // 2) * 16))
    # The stump: the brown the lower layer of the upper row draws.
    upper = Image.new("RGBA", (32, 16), (0, 0, 0, 0))
    upper.alpha_composite(layer(HNS_TREE[0], 0), (0, 0))
    upper.alpha_composite(layer(HNS_TREE[1], 0), (16, 0))
    stump = [(x, y) for y in range(16) for x in range(32)
             if upper.getpixel((x, y))[3] and upper.getpixel((x, y))[0] > upper.getpixel((x, y))[1] + 8]
    if stump:
        bottom = max(y for _, y in stump)
        for x, y in stump:
            ty = y - bottom + 29
            if 0 <= ty < 32:
                trunk.putpixel((x, ty), upper.getpixel((x, y)))
    return crown, trunk


def main():
    port = Path(__file__).resolve().parents[1]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--assets", type=Path, default=port / "assets/voxel/trees")
    parser.add_argument("--output", type=Path, default=port / "romfs/voxel/trees.rgba5551")
    parser.add_argument("--hns-tileset", type=Path,
                        default=port.parent / "data/tilesets/primary/johto_general_hns")
    args = parser.parse_args()
    pixels = pack(args.assets)
    art = hns_art(args.hns_tileset)
    if art is not None:
        for image, (ox, oy) in zip(art, (HNS_CROWN_AT, HNS_TRUNK_AT)):
            for y in range(image.size[1]):
                for x in range(image.size[0]):
                    r, g, b, a = image.getpixel((x, y))
                    value = ((r >> 3) << 11 | (g >> 3) << 6 | (b >> 3) << 1 | int(a >= 128))
                    struct.pack_into("<H", pixels, 2 * texel_offset(ox + x, oy + y), value)
        print("voxel trees: Heart & Soul's pine packed at %s and %s" % (HNS_CROWN_AT, HNS_TRUNK_AT))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(pixels)
    print(f"voxel trees: {DIM}x{DIM}, {len(pixels)} bytes -> {args.output}")


if __name__ == "__main__":
    main()
