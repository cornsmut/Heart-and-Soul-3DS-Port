#!/usr/bin/env python3
"""Where a GBA build's symbols lie in a ROM built from the same source by
another compiler, as an `nm -S` listing for tools/gen_recipe.py --gba-elf.

    python tools/relocate_gba_syms.py --elf pokehns.elf --rom-built pokehns.gba \
        --rom pokemonHnS.gba --out pokemonHnS.syms

The official Heart & Soul 2.0.6 ROM is built from the Release-v2.0.6 source,
but not by our compiler: its code is a different size, so everything after it
moves - by a few hundred bytes that change from one object file to the next.
Walking the symbols in address order, each data object is looked for at the
running offset and, failing that, within a window round it; it counts as
found where every byte that is not a pointer (a word the built ROM holds as a
ROM address) matches. Objects that cannot be told apart (small, or all
pointers) take the running offset: gen_recipe uses these addresses only as
hints and checks everything it builds, so a wrong one costs coverage, never
correctness.
"""

from __future__ import annotations

import argparse
import subprocess
from pathlib import Path

ROM_BASE = 0x08000000
ROM_END = 0x0A000000
WINDOW = 4096
MIN_VERIFY = 8


def pointer_mask(data: bytes, start: int, size: int) -> list[bool]:
    """True where a byte belongs to an aligned word holding a ROM address."""
    mask = [False] * size
    first = (-start) % 4
    for k in range(first, size - 3, 4):
        value = int.from_bytes(data[start + k:start + k + 4], "little")
        if ROM_BASE <= value < ROM_END:
            mask[k:k + 4] = [True] * 4
    return mask


def matches(built: bytes, src: int, rom: bytes, dst: int, size: int, mask: list[bool]) -> bool:
    if dst < 0 or dst + size > len(rom):
        return False
    a = built[src:src + size]
    b = rom[dst:dst + size]
    if a == b:
        return True
    return all(m or x == y for x, y, m in zip(a, b, mask))


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--elf", type=Path, required=True, help="the GBA build's ELF")
    ap.add_argument("--rom-built", type=Path, required=True, help="the ROM that ELF made")
    ap.add_argument("--rom", type=Path, required=True, help="the reference ROM")
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--nm", default="arm-none-eabi-nm")
    args = ap.parse_args()

    built = args.rom_built.read_bytes()
    rom = args.rom.read_bytes()
    rows = []
    for line in subprocess.check_output([args.nm, "-S", "--defined-only", "-n", str(args.elf)],
                                        text=True, errors="ignore").splitlines():
        parts = line.split()
        if len(parts) == 4:
            rows.append((int(parts[0], 16), int(parts[1], 16), parts[2], parts[3]))
        elif len(parts) == 3:
            rows.append((int(parts[0], 16), 0, parts[1], parts[2]))

    delta = 0
    found = guessed = 0
    out = []
    for addr, size, kind, name in rows:
        if not ROM_BASE <= addr < ROM_END:
            out.append((addr, size, kind, name))
            continue
        src = addr - ROM_BASE
        mask = pointer_mask(built, src, size) if size else []
        meaningful = size - sum(mask)
        if kind in "rRdD" and meaningful >= MIN_VERIFY and src + size <= len(built):
            if not matches(built, src, rom, src + delta, size, mask):
                for step in range(4, WINDOW + 1, 4):
                    if matches(built, src, rom, src + delta + step, size, mask):
                        delta += step
                        break
                    if matches(built, src, rom, src + delta - step, size, mask):
                        delta -= step
                        break
                else:
                    guessed += 1
                    out.append((addr + delta, size, kind, name))
                    continue
            found += 1
        else:
            guessed += 1
        out.append((addr + delta, size, kind, name))

    with args.out.open("w", encoding="ascii", errors="replace") as f:
        for addr, size, kind, name in out:
            f.write("%08x %08x %s %s\n" % (addr, size, kind, name))
    print("relocate_gba_syms: %d data objects found in the ROM, %d placed by the running offset"
          % (found, guessed))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
