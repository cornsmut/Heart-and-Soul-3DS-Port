#!/usr/bin/env python3
"""The GBA build's map tour pictures, drawn from what it logged.

The GBA reference ROM (built with MAP_TOUR, src/map_tour.c) writes, for each
picture, its display registers (R), palette (P), OAM (O) and VRAM (V) to
mGBA's debug log as hex lines. This draws each as the GBA's display would:
modes 0-2, text and affine backgrounds, regular and affine sprites, the
windows and the colour effects. Not drawn: mosaic, and effects that change
registers line by line (they are logged as they stood for the frame).

    render_gba.py gba_tour.txt out_dir
    render_gba.py 3ds_tour_dir out_dir   (the 3DS tour's NNNN.state files: the
                                          game's state there, drawn the GBA's way)
"""
import os
import sys

import numpy as np
from PIL import Image

W, H = 240, 160


def parse(path):
    shot = None
    with open(path, errors="replace") as f:
        for line in f:
            line = line.rstrip("\n")
            if line.startswith("TOUR SHOT "):
                n = [int(v) for v in line.split()[2:]]
                shot = {"index": n[0], "group": n[1], "num": n[2], "at": (n[3], n[4]), "pos": (n[5], n[6]),
                        "R": bytearray(0x60), "P": bytearray(0x400), "O": bytearray(0x400), "V": bytearray(0x18000),
                        "S": bytearray(8 + 160 * 4)}
            elif line.startswith("TOUR END SHOT"):
                if shot is not None:
                    yield shot
                shot = None
            elif shot is not None and len(line) > 8 and line[0] in "RPOVS" and line[1] == " ":
                offset = int(line[2:7], 16)
                data = bytes.fromhex(line[8:])
                shot[line[0]][offset:offset + len(data)] = data


def parse_states(folder):
    """The 3DS tour's own record of the game's state (NNNN.state, 3ds_tour.c)."""
    import glob
    for f in sorted(glob.glob(os.path.join(folder, "*.state"))):
        data = open(f, "rb").read()
        if data[:4] != b"HTS1":
            continue
        index = int(os.path.basename(f)[:4])
        o = 4
        shot = {"index": index, "group": 0, "num": 0, "at": (0, 0), "pos": (0, 0)}
        for key, size in (("R", 0x60), ("P", 0x400), ("O", 0x400), ("V", 0x18000)):
            shot[key] = bytearray(data[o:o + size])
            o += size
        yield shot


def u16(buf, offset):
    return buf[offset] | buf[offset + 1] << 8


def s16(value):
    return value - 0x10000 if value & 0x8000 else value


def reg_lines(shot, offset):
    """A display register's value on each of the 160 lines: what the game
    set, or, where a scanline effect writes it line by line (map_tour.c's S
    block: the register, 16 or 32 bits a line, the values), the effect's."""
    R, S = shot["R"], shot.get("S")
    lines = np.full(H, u16(R, offset), np.int32)
    if S is None or not any(S[:8]):
        return lines
    dest, wide = int.from_bytes(S[0:4], "little"), int.from_bytes(S[4:8], "little")
    step = 4 if wide else 2
    if dest <= offset < dest + step:
        for y in range(H):
            lines[y] = u16(S, 8 + y * step + (offset - dest))
    return lines


def rgb_table(palette):
    """The 512 colours as 8-bit RGB, (c << 3) | (c >> 2) a channel."""
    c = np.frombuffer(bytes(palette), dtype="<u2").astype(np.int32)
    out = np.zeros((512, 3), np.uint8)
    for i, shift in enumerate((0, 5, 10)):
        v = (c >> shift) & 31
        out[:, i] = (v << 3) | (v >> 2)
    return out, c


class Layer:
    def __init__(self):
        self.index = np.zeros((H, W), np.int32)   # palette index, 0..511
        self.opaque = np.zeros((H, W), bool)
        self.priority = np.zeros((H, W), np.int32)


def text_bg(shot, bg):
    R, V = shot["R"], shot["V"]
    cnt = u16(R, 0x08 + bg * 2)
    hofs = (reg_lines(shot, 0x10 + bg * 4) & 511)[:, None]
    vofs = (reg_lines(shot, 0x12 + bg * 4) & 511)[:, None]
    char = ((cnt >> 2) & 3) * 0x4000
    screen = ((cnt >> 8) & 31) * 0x800
    bpp8 = bool(cnt & 0x80)
    size = cnt >> 14
    width = 512 if size in (1, 3) else 256
    height = 512 if size in (2, 3) else 256
    ys, xs = np.mgrid[0:H, 0:W]
    tx = (xs + hofs) % width
    ty = (ys + vofs) % height
    block = (tx >> 8) + (ty >> 8) * (width >> 8)
    entry_at = screen + block * 0x800 + (((ty & 255) >> 3) * 32 + ((tx & 255) >> 3)) * 2
    vram = np.frombuffer(bytes(V), np.uint8)
    entry_at = np.clip(entry_at, 0, len(vram) - 2)
    entry = vram[entry_at].astype(np.int32) | vram[entry_at + 1].astype(np.int32) << 8
    tile = entry & 0x3FF
    px = np.where(entry & 0x400, 7 - (tx & 7), tx & 7)
    py = np.where(entry & 0x800, 7 - (ty & 7), ty & 7)
    layer = Layer()
    if bpp8:
        at = char + tile * 64 + py * 8 + px
        ok = at < 0x10000
        index = np.where(ok, vram[np.clip(at, 0, len(vram) - 1)], 0).astype(np.int32)
        layer.index = index
    else:
        at = char + tile * 32 + py * 4 + (px >> 1)
        ok = at < 0x10000
        byte = np.where(ok, vram[np.clip(at, 0, len(vram) - 1)], 0).astype(np.int32)
        nib = np.where(px & 1, byte >> 4, byte & 15)
        layer.index = np.where(nib != 0, (entry >> 12) * 16 + nib, 0)
    layer.opaque = layer.index != 0
    layer.priority[:] = cnt & 3
    return layer


def affine_bg(shot, bg):
    R, V = shot["R"], shot["V"]
    cnt = u16(R, 0x08 + bg * 2)
    base = 0x20 if bg == 2 else 0x30
    pa, pb, pc, pd = (s16(u16(R, base + i * 2)) for i in range(4))
    rx = u16(R, base + 8) | u16(R, base + 10) << 16
    ry = u16(R, base + 12) | u16(R, base + 14) << 16
    rx = rx - (1 << 28) if rx & (1 << 27) else rx
    ry = ry - (1 << 28) if ry & (1 << 27) else ry
    char = ((cnt >> 2) & 3) * 0x4000
    screen = ((cnt >> 8) & 31) * 0x800
    size = 128 << (cnt >> 14)
    wrap = bool(cnt & 0x2000)
    ys, xs = np.mgrid[0:H, 0:W]
    tx = (rx + pa * xs + pb * ys) >> 8
    ty = (ry + pc * xs + pd * ys) >> 8
    inside = (tx >= 0) & (tx < size) & (ty >= 0) & (ty < size)
    if wrap:
        tx, ty, inside = tx % size, ty % size, np.ones_like(inside)
    tx, ty = np.clip(tx, 0, size - 1), np.clip(ty, 0, size - 1)
    vram = np.frombuffer(bytes(V), np.uint8)
    tile = vram[np.clip(screen + (ty >> 3) * (size >> 3) + (tx >> 3), 0, len(vram) - 1)].astype(np.int32)
    at = np.clip(char + tile * 64 + (ty & 7) * 8 + (tx & 7), 0, 0xFFFF)
    layer = Layer()
    layer.index = np.where(inside, vram[at], 0).astype(np.int32)
    layer.opaque = layer.index != 0
    layer.priority[:] = cnt & 3
    return layer


SIZES = {(0, 0): (8, 8), (0, 1): (16, 16), (0, 2): (32, 32), (0, 3): (64, 64),
         (1, 0): (16, 8), (1, 1): (32, 8), (1, 2): (32, 16), (1, 3): (64, 32),
         (2, 0): (8, 16), (2, 1): (8, 32), (2, 2): (16, 32), (2, 3): (32, 64)}


def sprites(shot, mode):
    R, O, V = shot["R"], shot["O"], shot["V"]
    dispcnt = u16(R, 0)
    one_d = bool(dispcnt & 0x40)
    vram = np.frombuffer(bytes(V), np.uint8)
    layer = Layer()
    layer.priority[:] = 4
    semi = np.zeros((H, W), bool)
    objwin = np.zeros((H, W), bool)
    drawn = np.zeros((H, W), bool)   # a lower OAM entry is already there
    for n in range(128):
        a0, a1, a2 = u16(O, n * 8), u16(O, n * 8 + 2), u16(O, n * 8 + 4)
        affine = bool(a0 & 0x100)
        if not affine and a0 & 0x200:
            continue
        shape, size = a0 >> 14, a1 >> 14
        if shape == 3:
            continue
        w, h = SIZES[(shape, size)]
        bw, bh = (w * 2, h * 2) if affine and a0 & 0x200 else (w, h)
        y0, x0 = a0 & 255, a1 & 511
        if y0 >= 160 + 0 and y0 + bh > 256:
            y0 -= 256
        if x0 >= 240 and x0 + bw > 512:
            x0 -= 512
        mode_bits = (a0 >> 10) & 3
        bpp8 = bool(a0 & 0x2000)
        tile0 = a2 & 0x3FF
        if mode >= 3 and tile0 < 512:
            continue
        prio, pal = (a2 >> 10) & 3, a2 >> 12
        ys, xs = np.mgrid[0:bh, 0:bw]
        if affine:
            g = ((a1 >> 9) & 31) * 4
            pa, pb, pc, pd = (s16(u16(O, (g + i) * 8 + 6)) for i in range(4))
            cx, cy = xs - bw // 2, ys - bh // 2
            sx = ((pa * cx + pb * cy) >> 8) + w // 2
            sy = ((pc * cx + pd * cy) >> 8) + h // 2
            inside = (sx >= 0) & (sx < w) & (sy >= 0) & (sy < h)
            sx, sy = np.clip(sx, 0, w - 1), np.clip(sy, 0, h - 1)
        else:
            sx = np.where(a1 & 0x1000, w - 1 - xs, xs)
            sy = np.where(a1 & 0x2000, h - 1 - ys, ys)
            inside = np.ones((bh, bw), bool)
        tiles_wide = w // 8
        if bpp8:
            row = tiles_wide * 2 if one_d else 32
            tile = tile0 + (sy >> 3) * row + (sx >> 3) * 2
            at = 0x10000 + (tile & 0x3FF) * 32 + (sy & 7) * 8 + (sx & 7)
            index = vram[np.clip(at, 0, len(vram) - 1)].astype(np.int32)
            colour = np.where(index != 0, 256 + index, 0)
        else:
            row = tiles_wide if one_d else 32
            tile = tile0 + (sy >> 3) * row + (sx >> 3)
            at = 0x10000 + (tile & 0x3FF) * 32 + (sy & 7) * 4 + ((sx & 7) >> 1)
            byte = vram[np.clip(at, 0, len(vram) - 1)].astype(np.int32)
            nib = np.where(sx & 1, byte >> 4, byte & 15)
            colour = np.where(nib != 0, 256 + pal * 16 + nib, 0)
        colour = np.where(inside, colour, 0)
        # Onto the screen.
        py, px = ys + y0, xs + x0
        on = (py >= 0) & (py < H) & (px >= 0) & (px < W) & (colour != 0)
        py, px, colour = py[on], px[on], colour[on]
        if mode_bits == 2:
            objwin[py, px] = True
            continue
        # A lower OAM entry wins over a higher one of the same or a lower
        # priority; a higher entry of a better priority still shows.
        better = ~drawn[py, px] | (prio < layer.priority[py, px])
        py, px, colour = py[better], px[better], colour[better]
        layer.index[py, px] = colour
        layer.priority[py, px] = prio
        semi[py, px] = mode_bits == 1
        drawn[py, px] = True
    layer.opaque = drawn
    return layer, semi, objwin


def render(shot):
    R = shot["R"]
    dispcnt = u16(R, 0)
    mode = dispcnt & 7
    colours, raw = rgb_table(shot["P"])
    if dispcnt & 0x80:
        return np.full((H, W, 3), 255, np.uint8)
    layers = {}
    for bg in range(4):
        if not dispcnt & (0x100 << bg):
            continue
        if mode == 0 or (mode == 1 and bg < 2):
            layers[bg] = text_bg(shot, bg)
        elif (mode == 1 and bg == 2) or (mode == 2 and bg >= 2):
            layers[bg] = affine_bg(shot, bg)
    obj, semi, objwin = (sprites(shot, mode) if dispcnt & 0x1000 else (None, np.zeros((H, W), bool), np.zeros((H, W), bool)))
    if obj is not None:
        layers[4] = obj

    # Windows: which layers (bits 0-4) and whether effects (bit 5) per pixel.
    enable = np.full((H, W), 0x3F, np.int32)
    if dispcnt & 0xE000:
        winin, winout = u16(R, 0x48), u16(R, 0x4A)
        enable[:] = winout & 0x3F
        if dispcnt & 0x8000:
            enable[objwin] = (winout >> 8) & 0x3F
        ys, xs = np.mgrid[0:H, 0:W]
        for win, shift, bit in ((1, 8, 0x4000), (0, 0, 0x2000)):
            if not dispcnt & bit:
                continue
            # Per line: Dark Cave's and the Pyramid's lit circle is WIN0H
            # rewritten every line by a scanline effect.
            hreg, vreg = reg_lines(shot, 0x40 + win * 2)[:, None], u16(R, 0x44 + win * 2)
            x1, x2, y1, y2 = hreg >> 8, hreg & 255, vreg >> 8, vreg & 255
            inx = np.where(x1 <= x2, (xs >= x1) & (xs < x2), (xs >= x1) | (xs < x2))
            iny = (ys >= y1) & (ys < y2) if y1 <= y2 else (ys >= y1) | (ys < y2)
            enable[inx & iny] = (winin >> shift) & 0x3F

    # The two front layers at each pixel: key = priority * 8 + order (OBJ
    # before BG0..BG3 at the same priority), the backdrop behind all.
    BIG = 1000
    keys, ids = [], []
    for lid, layer in layers.items():
        order = 0 if lid == 4 else lid + 1
        k = np.where(layer.opaque & ((enable >> lid) & 1).astype(bool), layer.priority * 8 + order, BIG)
        keys.append(k)
        ids.append(lid)
    keys.append(np.full((H, W), BIG - 1))
    ids.append(5)
    keys = np.stack(keys)
    order = np.argsort(keys, axis=0, kind="stable")
    first, second = order[0], order[1]
    ids = np.array(ids)
    first_id, second_id = ids[first], ids[second]

    def colour_of(lid_map):
        index = np.zeros((H, W), np.int32)
        for lid, layer in layers.items():
            m = lid_map == lid
            index[m] = layer.index[m]
        return index

    top_index = colour_of(first_id)
    under_index = colour_of(second_id)
    top = colours[top_index].astype(np.int32)
    under = colours[under_index].astype(np.int32)
    out = top.copy()

    bldcnt, bldalpha, bldy = u16(R, 0x50), u16(R, 0x52), u16(R, 0x54)
    effect = (bldcnt >> 6) & 3
    eva, evb, evy = min(bldalpha & 31, 16), min((bldalpha >> 8) & 31, 16), min(bldy & 31, 16)
    first_target = (bldcnt >> first_id) & 1
    second_target = (bldcnt >> (8 + second_id)) & 1
    effects_on = ((enable >> 5) & 1).astype(bool)

    def blend(a, b, ea, eb):
        return np.minimum((a * ea + b * eb) >> 4, 255)

    # A semi-transparent sprite blends with a second target even where the
    # window turns colour effects off (the overworld keeps WIN0 over the
    # whole screen without them; reflections and fog are see-through).
    semi_top = (first_id == 4) & semi & second_target.astype(bool)
    alpha = (effects_on & (effect == 1) & first_target.astype(bool) & second_target.astype(bool)) | semi_top
    out = np.where(alpha[..., None], blend(top, under, eva, evb), out)
    if effect in (2, 3):
        bright = effects_on & first_target.astype(bool) & ~semi_top
        if effect == 2:
            lit = top + (((255 - top) * evy) >> 4)
        else:
            lit = top - ((top * evy) >> 4)
        out = np.where(bright[..., None], lit, out)
    return out.clip(0, 255).astype(np.uint8)


def main():
    src, out_dir = sys.argv[1], sys.argv[2]
    os.makedirs(out_dir, exist_ok=True)
    count = 0
    with open(os.path.join(out_dir, "index.tsv"), "w") as index:
        for shot in (parse_states(src) if os.path.isdir(src) else parse(src)):
            image = render(shot)
            Image.fromarray(image).save(os.path.join(out_dir, "%04d.png" % shot["index"]))
            index.write("%d\t%d\t%d\t%d\t%d\t%d\t%d\n" % (shot["index"], shot["group"], shot["num"],
                                                         shot["at"][0], shot["at"][1], shot["pos"][0], shot["pos"][1]))
            count += 1
    print("%d pictures" % count)


if __name__ == "__main__":
    main()
