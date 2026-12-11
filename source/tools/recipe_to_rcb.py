#!/usr/bin/env python3
"""Turn a recipe (builder/emerald3ds_builder/recipe.py) into the compact
binary form the console reads (romfs:/hns3ds.rcb): no JSON and no zlib, so
the game itself can build its data pack from a ROM on the SD card
(3ds_port/src/3ds_rombuild.c).

    python3 tools/recipe_to_rcb.py --recipe hns3ds.recipe --out hns3ds.rcb

Layout (little endian):

    header, 64 bytes
        0   magic        b"EM3DRCB1"
        8   version      u32 1
        12  engine_abi   u32
        16  rom_sha1     20 bytes
        36  n_inputs     u32  files the "I" operation reads, in INPUT_ORDER
        40  n_entries    u32  pack files, in the order the console writes them
        44  n_bitmaps    u32
        48  literals     u32  size of the literal pool
        52  body         u32  size of everything after the header
        56  body_crc32   u32
        60  header_crc32 u32  CRC-32 of bytes 0..59
    bitmaps: per bitmap varint count, then count varints: each source bit
        (-1 = constant 0, -2 = constant 1) as zigzag(value - previous - 1),
        previous starting at -1, so a run of consecutive bits is all zeros
        (stored as i32 the runs read as counting tables, which a ROM also has)
    literal pool
    files (inputs, then entries): varint path length, path, varint type,
        varint size, u32 crc32, varint op count, ops, varint patch count,
        patches (varint dst, literal offset, length; sorted by dst)
    op: one byte (C F L Z S I R), then its arguments as varints

Entries come in the order of the first ROM byte they read: a console without
32 MiB to spare reads the ROM from the SD card through a small cache, and in
this order its reads are nearly sequential. The console writes the payloads in
this order and sorts the index by id, so its pack holds the same files as
pak.write_pak's in another order (tools/build_hns_release.py compares them).
"""

from __future__ import annotations

import argparse
import struct
import sys
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "builder"))
from emerald3ds_builder import pak  # noqa: E402
from emerald3ds_builder.recipe import Recipe  # noqa: E402

MAGIC = b"EM3DRCB1"
VERSION = 1
INPUT_ORDER = ["graphics/intro/scene_1/bg.4bpp"] + [
    "graphics/intro/scene_1/bg%d_map.bin" % i for i in range(4)]
ARGS = {"C": 2, "F": 2, "L": 2, "Z": 1, "S": 1, "I": 2, "R": 5}


def varint(value: int) -> bytes:
    if value < 0:
        raise ValueError("negative varint %d" % value)
    out = bytearray()
    while True:
        byte = value & 0x7F
        value >>= 7
        if value:
            out.append(byte | 0x80)
        else:
            out.append(byte)
            return bytes(out)


def first_rom_offset(entry: dict) -> int:
    offsets = [op[1] for op in entry["ops"] if op[0] in "CZSR"]
    return min(offsets) if offsets else 1 << 40


def file_record(entry: dict) -> bytes:
    path = entry["path"].encode("utf-8")
    out = bytearray(varint(len(path)) + path)
    out += varint(pak.entry_type(entry["path"])) + varint(entry["size"]) + struct.pack("<I", entry["crc"])
    out += varint(len(entry["ops"]))
    for op in entry["ops"]:
        kind = op[0]
        if kind not in ARGS or len(op) != ARGS[kind] + 1:
            raise SystemExit("recipe_to_rcb: %s: unsupported operation %r" % (entry["path"], op))
        out += kind.encode("ascii")
        for arg in op[1:]:
            out += varint(arg)
    patches = sorted(entry.get("patches", ()))
    for (d0, _, l0), (d1, _, _) in zip(patches, patches[1:]):
        if d0 + l0 > d1:
            raise SystemExit("recipe_to_rcb: %s: overlapping patches" % entry["path"])
    out += varint(len(patches))
    for dst, off, length in patches:
        out += varint(dst) + varint(off) + varint(length)
    return bytes(out)


def convert(recipe: Recipe) -> bytes:
    if recipe.generated:
        raise SystemExit("recipe_to_rcb: the recipe runs generators; make it with --intro-map")
    inputs = {e["path"]: e for e in recipe.inputs}
    if sorted(inputs) != sorted(INPUT_ORDER) and inputs:
        raise SystemExit("recipe_to_rcb: unexpected inputs %s" % sorted(inputs))
    ordered_inputs = [inputs[p] for p in INPUT_ORDER] if inputs else []
    entries = sorted(recipe.entries, key=lambda e: (first_rom_offset(e), pak.path_id(e["path"])))
    ids = [pak.path_id(e["path"]) for e in entries]
    if len(set(ids)) != len(ids):
        raise SystemExit("recipe_to_rcb: pack id collision")

    body = bytearray()
    for bitmap in recipe.bitmaps:
        body += varint(len(bitmap))
        previous = -1
        for value in bitmap:
            delta = value - previous - 1
            body += varint(delta * 2 if delta >= 0 else -delta * 2 - 1)
            previous = value
    body += recipe.literals
    for entry in ordered_inputs + entries:
        body += file_record(entry)

    head = struct.pack("<8sII20sIIIII", MAGIC, VERSION, recipe.engine_abi, bytes.fromhex(recipe.rom_sha1),
                       len(ordered_inputs), len(entries), len(recipe.bitmaps), len(recipe.literals), len(body))
    head += struct.pack("<I", zlib.crc32(body) & 0xFFFFFFFF)
    head += struct.pack("<I", zlib.crc32(head) & 0xFFFFFFFF)
    assert len(head) == 64
    return head + bytes(body)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--recipe", type=Path, required=True)
    ap.add_argument("--out", type=Path, required=True)
    args = ap.parse_args()
    data = convert(Recipe.load(args.recipe))
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_bytes(data)
    print("recipe_to_rcb: %s (%.1f MiB)" % (args.out, len(data) / 1048576))
    return 0


if __name__ == "__main__":
    sys.exit(main())
