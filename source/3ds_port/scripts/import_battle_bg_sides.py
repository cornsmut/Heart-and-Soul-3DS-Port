#!/usr/bin/env python3
"""Take the side strips the user painted (Midjourney) on a battle background's
template (<Tileset>_sides_4x.png, 1152 x 608: the 3DS's view of it, the 24
pixels each side blank) into 3ds_port/art/sides/<Tileset>_sides.png, and the
top strip's corners above them into 3ds_port/art/strips/<Tileset>_top.png
where the background has a painted strip. Then run gen_battle_bg_sides.py and
gen_battle_bg_tops_painted.py.

The picture itself is kept as the game has it; only the sides are taken, fitted
to the background's 16 colours (row 2, day) with a light ordered dither.

usage: [NO_GEN=1] import_battle_bg_sides.py TILESET IMAGE [EXPORTDIR]
  NO_GEN: leave the generators for later (several imports at once)
  EXPORTDIR: export_battle_bg_strips.py's images (made in a temporary folder
  if not given)
"""
import os, shutil, subprocess, sys, tempfile
from PIL import Image

ROOT = os.path.join(os.path.dirname(__file__), '..', '..')
BAYER = [[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]]


def nearest(pal, rgb, x, y):
    d = (BAYER[y & 3][x & 3] / 16 - 0.5) * 10
    r, g, b = (c + d for c in rgb)
    return min(range(1, 16), key=lambda i: (pal[i][0] - r) ** 2 + (pal[i][1] - g) ** 2 + (pal[i][2] - b) ** 2)


def main():
    name, image = sys.argv[1], sys.argv[2]
    exp = sys.argv[3] if len(sys.argv) > 3 else None
    if exp is None:
        exp = tempfile.mkdtemp()
        subprocess.run([sys.executable, os.path.join(ROOT, '3ds_port', 'scripts', 'export_battle_bg_strips.py'), exp],
                       check=True, stdout=subprocess.DEVNULL)
    base = Image.open(os.path.join(exp, name + '.png'))
    flat = base.getpalette()
    pal = [tuple(flat[i * 3:i * 3 + 3]) for i in range(16)]
    # Scaled to the game's height; then where the picture sits across it,
    # found by matching it against the game's (Midjourney's expand need not
    # keep it centred, nor make the sides exactly 24 wide).
    raw = Image.open(image).convert('RGB')
    width = max(288, round(raw.width * 152 / raw.height))
    src = raw.resize((width, 152), Image.LANCZOS)
    ref = base.convert('RGB')
    def err(ox):
        e = 0
        for y in range(32, 152, 3):
            for x in range(0, 240, 3):
                a, b = src.getpixel((ox + x, y)), ref.getpixel((x, y))
                e += abs(a[0] - b[0]) + abs(a[1] - b[1]) + abs(a[2] - b[2])
        return e
    mid = (width - 240) // 2
    ox = min(range(max(0, mid - 12), min(width - 240, mid + 12) + 1), key=err)
    print(f'{name}: picture found at x {ox} of {width} (centred would be {mid})', file=sys.stderr)
    out = Image.new('P', (288, 152))
    out.putpalette(flat)
    px = {}
    for y in range(152):
        for x in range(288):
            if 24 <= x < 264:
                px[x, y] = base.getpixel(((x - 24) % 512, y)) & 15
            else:
                sx = min(max(ox + x - 24, 0), width - 1)
                px[x, y] = nearest(pal, src.getpixel((sx, y)), x, y)
    out.putdata([px[x, y] for y in range(152) for x in range(288)])
    os.makedirs(os.path.join(ROOT, '3ds_port', 'art', 'sides'), exist_ok=True)
    out.save(os.path.join(ROOT, '3ds_port', 'art', 'sides', name + '_sides.png'))
    shutil.copy(image, os.path.join(ROOT, '3ds_port', 'art', 'sides', name + '_sides_source' + os.path.splitext(image)[1]))
    top = os.path.join(ROOT, '3ds_port', 'art', 'strips', name + '_top.png')
    if os.path.exists(top):
        strip = Image.open(top)
        for y in range(32):
            for x in list(range(24)) + list(range(264, 288)):
                strip.putpixel(((x - 24) % 512, y), px[x, y])
        strip.save(top)
        print(f'{name}: top strip corners patched', file=sys.stderr)
    else:
        print(f'{name}: no painted top strip, the sides only', file=sys.stderr)
    if os.environ.get('NO_GEN'):
        return
    for script in ('gen_battle_bg_sides.py', 'gen_battle_bg_tops_painted.py'):
        subprocess.run([sys.executable, os.path.join(ROOT, '3ds_port', 'scripts', script)], check=True)


if __name__ == '__main__':
    main()
