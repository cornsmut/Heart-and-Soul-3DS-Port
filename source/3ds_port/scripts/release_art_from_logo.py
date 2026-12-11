#!/usr/bin/env python3
"""The release's HOME Menu banner and icon from the user's logo (the gold and
grey ball over "HEART & SOUL 3DS", on black).

usage: release_art_from_logo.py LOGO.png OUT_DIR

Writes OUT_DIR/logo.png (the logo with its black background removed: the
black reached from the picture's edges; dark parts inside the outline stay),
banner.png (256x128, the whole logo) and icon.png (48x48: the ball alone on
black; the lettering covers the ball's lowest part, which is
drawn back from the ball's own rings, as at its lower left), on black.

The development builds keep their own icon and banner (assets/artwork/icon.png,
cia/banner.png); the release takes assets/artwork/release/.
"""
import math
import os
import sys
from collections import deque

import numpy as np
from PIL import Image

DARK = 48        # brighter than this in no channel: background
CUT_ABOVE_TEXT = 0.77   # the ball is taken as drawn above this share of its diameter


def remove_background(img):
    a = np.asarray(img.convert("RGB")).astype(int)
    h, w, _ = a.shape
    dark = a.max(axis=2) < DARK
    bg = np.zeros((h, w), bool)
    q = deque()
    for x in range(w):
        for y in (0, h - 1):
            if dark[y, x] and not bg[y, x]:
                bg[y, x] = True
                q.append((y, x))
    for y in range(h):
        for x in (0, w - 1):
            if dark[y, x] and not bg[y, x]:
                bg[y, x] = True
                q.append((y, x))
    while q:
        y, x = q.popleft()
        for ny, nx in ((y + 1, x), (y - 1, x), (y, x + 1), (y, x - 1)):
            if 0 <= ny < h and 0 <= nx < w and dark[ny, nx] and not bg[ny, nx]:
                bg[ny, nx] = True
                q.append((ny, nx))
    # The two pixels next to the background: alpha from their brightness
    # (the black was blended into the outline's edge).
    near = bg.copy()
    for _ in range(2):
        grown = near.copy()
        grown[1:] |= near[:-1]
        grown[:-1] |= near[1:]
        grown[:, 1:] |= near[:, :-1]
        grown[:, :-1] |= near[:, 1:]
        near = grown
    near &= ~bg
    alpha = np.where(bg, 0.0, 255.0)
    alpha[near] = np.clip((a.max(axis=2)[near] - 20) / 80 * 255, 0, 255)
    out = Image.fromarray(np.dstack([a, alpha]).astype(np.uint8), "RGBA")
    return out.crop(out.getbbox())


def crisp(img):
    img.putalpha(img.getchannel("A").point(lambda v: 255 if v >= 128 else 0))
    return img


def make_banner(logo):
    s = min(256 / logo.width, 128 / logo.height)
    w, h = round(logo.width * s), round(logo.height * s)
    banner = Image.new("RGBA", (256, 128), (0, 0, 0, 0))
    banner.alpha_composite(logo.resize((w, h), Image.LANCZOS), ((256 - w) // 2, (128 - h) // 2))
    return crisp(banner)


def ball_geometry(logo):
    """The ball: its widest row in the top half, and its top."""
    al = np.asarray(logo)[:, :, 3] > 128
    top = int(np.argmax(al.any(axis=1)))
    best = (0, 0, 0, 0)
    for y in range(top, top + logo.height // 2):
        xs = np.where(al[y])[0]
        if len(xs) and xs.max() - xs.min() > best[0] and xs.max() - xs.min() < logo.width * 0.6:
            best = (xs.max() - xs.min(), y, xs.min(), xs.max())
    width, y, x0, x1 = best
    r = width / 2
    return (x0 + x1) / 2, top + r, r


def make_ball(logo):
    lo = np.asarray(logo).astype(float)
    cx, cy, r = ball_geometry(logo)
    cut = cy - r + 2 * r * CUT_ABOVE_TEXT
    ux, uy = -math.cos(math.radians(33)), math.sin(math.radians(33))
    size = int(2 * r) + 4
    out = np.zeros((size, size, 4))
    for j in range(size):
        for i in range(size):
            x, y = cx - r - 2 + i, cy - r - 2 + j
            d = math.hypot(x - cx, y - cy)
            if d > r + 1:
                continue
            if y < cut and 0 <= x < lo.shape[1] - 1 and 0 <= y < lo.shape[0] - 1:
                out[j, i] = lo[int(y), int(x)]
            else:
                sx, sy = cx + ux * d, cy + uy * d
                x0, y0 = int(sx), int(sy)
                fx, fy = sx - x0, sy - y0
                p = lo[y0:y0 + 2, x0:x0 + 2]
                out[j, i] = (p[0, 0] * (1 - fx) * (1 - fy) + p[0, 1] * fx * (1 - fy)
                             + p[1, 0] * (1 - fx) * fy + p[1, 1] * fx * fy)
    return Image.fromarray(out.clip(0, 255).astype(np.uint8), "RGBA")


def make_icon(ball):
    big = Image.new("RGBA", (192, 192), (0, 0, 0, 255))   # black to the corners, as the logo's ground
    big.alpha_composite(ball.resize((180, 180), Image.LANCZOS), (6, 6))
    return big.resize((48, 48), Image.LANCZOS).convert("RGB")


def main() -> int:
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    out = sys.argv[2]
    os.makedirs(out, exist_ok=True)
    logo = remove_background(Image.open(sys.argv[1]))
    logo.save(os.path.join(out, "logo.png"))
    make_banner(logo).save(os.path.join(out, "banner.png"))
    make_icon(make_ball(logo)).save(os.path.join(out, "icon.png"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
