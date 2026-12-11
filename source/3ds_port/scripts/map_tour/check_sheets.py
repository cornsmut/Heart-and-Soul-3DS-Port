#!/usr/bin/env python3
"""Contact sheets of a fix-check run (tour.txt's check=1).

    check_sheets.py TOUR_DIR OUT_DIR

TOUR_DIR is the run's tour/ folder (index.tsv and the NNNN.png pictures).
Part one's pictures (3000 on) are grouped by the move in use (the SHOT line's
x field) into one sheet a move, every picture labelled with its number; part
two's (6000 on) make one sheet of every battle background, a row each,
morning / day / night across.
"""
import os
import sys

from PIL import Image, ImageDraw

HOURS = {7: "morning", 12: "day", 22: "night"}


def shots(tour):
    out = []
    for line in open(os.path.join(tour, "index.tsv")):
        f = line.rstrip("\n").split("\t")
        if f[0] == "SHOT" and len(f) >= 8:
            out.append((int(f[1]), int(f[2]), int(f[3]), int(f[6]), int(f[7])))
    return out


def sheet(paths, labels, cols, scale=0.5):
    ims = [Image.open(p).convert("RGB") for p in paths]
    w, h = ims[0].size
    tw, th = int(w * scale), int(h * scale)
    rows = (len(ims) + cols - 1) // cols
    out = Image.new("RGB", (cols * tw, rows * (th + 14)), (40, 40, 48))
    d = ImageDraw.Draw(out)
    for i, (im, lab) in enumerate(zip(ims, labels)):
        x, y = (i % cols) * tw, (i // cols) * (th + 14)
        out.paste(im.resize((tw, th)), (x, y + 14))
        d.text((x + 2, y + 1), lab, fill=(255, 255, 255))
    return out


def main():
    tour, out = sys.argv[1], sys.argv[2]
    os.makedirs(out, exist_ok=True)
    moves = {}
    bgs = []
    for idx, a, b, x, y in shots(tour):
        p = os.path.join(tour, "%04u.png" % idx)
        if not os.path.exists(p):
            continue
        if 3000 <= idx < 6000:
            moves.setdefault(x, []).append((idx, p, y))
        elif idx >= 6000:
            bgs.append((a, b, p, x))
    for move, items in moves.items():
        for part in range(0, len(items), 48):
            chunk = items[part:part + 48]
            im = sheet([p for _, p, _ in chunk], ["%d t%d" % (i, t) for i, _, t in chunk], 6)
            im.save(os.path.join(out, "move_%03d_%02d.png" % (move, part // 48)))
    if bgs:
        bgs.sort()
        for part in range(0, len(bgs), 30):
            chunk = bgs[part:part + 30]
            im = sheet([p for *_, p, _ in chunk],
                       ["env %d %s" % (e, HOURS.get(h, h)) for e, _, _, h in chunk], 3, 0.6)
            im.save(os.path.join(out, "bgs_%02d.png" % (part // 30)))
    print("moves:", {m: len(v) for m, v in moves.items()}, "backgrounds:", len(bgs))


if __name__ == "__main__":
    main()
