#!/usr/bin/env python3
"""Runs the GBA reference ROM's map tour in the headless mGBA, to the end.

The ROM (built with MAP_TOUR) logs each map's picture to mGBA's debug log.
A map that resets or hangs the game is noted CRASH and the tour started
again past it: the start is patched into the ROM's gMapTourRange.

    run_gba_tour.py pokehns.gba pokehns.elf mgba-rom-test out.txt [start] [end]
"""
import os
import select
import subprocess
import sys
import tempfile

HANG_SECONDS = 120


def symbol_offset(elf, name):
    nm = os.environ.get("NM", "arm-none-eabi-nm")
    for line in subprocess.run([nm, elf], capture_output=True, text=True, check=True).stdout.splitlines():
        parts = line.split()
        if len(parts) == 3 and parts[2] == name:
            return int(parts[0], 16) - 0x08000000
    sys.exit("no %s in %s" % (name, elf))


def run_once(rom, mgba, start, end, out):
    """One run from `start`: the lines it logged up to its end or its fault,
    and how it ended: DONE, or (CRASH, index)."""
    data = bytearray(open(rom, "rb").read())
    offset = symbol_offset(sys.argv[2], "gMapTourRange")
    data[offset:offset + 4] = bytes([start & 255, start >> 8, end & 255, end >> 8])
    with tempfile.NamedTemporaryFile(suffix=".gba", delete=False) as patched:
        patched.write(data)
    proc = subprocess.Popen([mgba, "-l", "8", patched.name], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            bufsize=1, text=True, errors="replace")
    starts, last_warp, last_done = 0, None, None
    ended = None

    def stopped():
        # Entering a map: that map. Pictured already: the game stopped
        # after it, and the tour goes on with the next.
        if last_warp is not None:
            return ("CRASH", last_warp)
        return ("AFTER", last_done if last_done is not None else start - 1)

    try:
        while True:
            ready, _, _ = select.select([proc.stdout], [], [], HANG_SECONDS)
            if not ready:
                ended = stopped()
                break
            line = proc.stdout.readline()
            if not line:
                ended = stopped()
                break
            if "GBA Debug: " not in line:
                continue
            text = line.split("GBA Debug: ", 1)[1].rstrip("\n")
            if text.startswith("TOUR START"):
                starts += 1
                if starts > 1:
                    # The game was reset: the map it was entering did it.
                    ended = stopped()
                    break
            elif text.startswith("TOUR WARP "):
                last_warp = int(text.split()[2])
            elif text.startswith(("TOUR SHOT ", "TOUR GAVEUP ", "TOUR NOMAP ")):
                last_done = int(text.split()[2])
                last_warp = None
            elif text.startswith("TOUR DONE"):
                out.write(text + "\n")
                ended = ("DONE", None)
                break
            out.write(text + "\n")
    finally:
        proc.kill()
        proc.wait()
        os.unlink(patched.name)
    return ended


def main():
    rom, elf, mgba, out_path = sys.argv[1:5]
    start = int(sys.argv[5]) if len(sys.argv) > 5 else 0
    end = int(sys.argv[6]) if len(sys.argv) > 6 else 0xFFFF
    with open(out_path, "w") as out:
        while True:
            how, index = run_once(rom, mgba, start, end, out)
            if how == "DONE":
                break
            if how == "CRASH":
                out.write("TOUR CRASH %d\n" % index)
                print("map %d stopped the game on entering; going on past it" % index, flush=True)
            else:
                out.write("TOUR STOPPED_AFTER %d\n" % index)
                print("the game stopped after map %d's picture; going on" % index, flush=True)
            out.flush()
            # Always onward, even when a run stopped before its first map.
            start = max(index + 1, start + 1) if index + 1 <= start else index + 1
            if start >= end:
                break


if __name__ == "__main__":
    main()
