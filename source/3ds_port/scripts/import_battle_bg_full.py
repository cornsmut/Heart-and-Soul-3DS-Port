#!/usr/bin/env python3
"""Take a battle background the user extended in Midjourney on all sides
(from its canvas: 1216 x 608, the picture at 4x in it 128 pixels from the
left and the top, i.e. 304 x 152 in the GBA's pixels with the picture at
32, 32) into the game's 3DS strips:
  - the top strip (lines 0-31 over the picture), across the picture and the
    3 columns each side the 3DS shows: 3ds_port/art/strips/<Tileset>_top.png
  - the sides (24 pixels each side) and the row under the picture (map row
    14, the lines the 3DS shows above its text box): 3ds_port/art/sides/
    <Tileset>_sides.png
The picture itself is kept as the game has it (MJ_PICTURE=1 takes
Midjourney's redrawing of it instead: it came out the same, 1.3% of the
cave's pixels apart). Midjourney's image may be
any size of the canvas's shape; where the picture sits in it is found by
matching it against the game's. Colours are fitted to the background's 16
(row 2, day) with a light ordered dither. Where several of them are (nearly)
the same by day - Pond Water's sky and water blues, one dark at night and
one not - the one the picture uses nearest by is taken, so the strips change
with the picture at night and in the morning.

A taller canvas (1216 x 816, 3:2: the same with 3 rows or more of room
under the picture) carries the art on down to the bottom of the 3DS's
screen: map rows 14-17 (lines 112-143), beside and under the text box,
the sides' image 176 high (gen_battle_bg_sides.py).

usage: [NO_GEN=1] [BELOW=1] import_battle_bg_full.py TILESET IMAGE [EXPORTDIR]
  NO_GEN: leave gen_battle_bg_sides.py and gen_battle_bg_tops_painted.py for
  later (several imports at once)
  BELOW: take only what is under the picture (lines 144-175), the top strip
  and the sides above it kept as they were imported
"""
import os, shutil, subprocess, sys, tempfile
import numpy as np
from PIL import Image
from scipy.ndimage import distance_transform_edt

ROOT = os.path.join(os.path.dirname(__file__), '..', '..')
BAYER = [[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]]


# Colours this close by day (8-bit RGB distance) count as the same choice.
ALIKE = 14
# Colours this close by day (and to the pixel) can stand in for one another
# where another time of day sets them apart.
APART = 30
# Ordered dither's strength (8-bit levels): none by default - between two of
# the background's colours it came out a checkerboard, noise on detailed art.
DITHER = float(os.environ.get('DITHER', 0))
# The sides' image: 32 lines of top strip, 112 of picture, 32 under it.
HIGH = 176
# The picture's outermost lines and columns taken from Midjourney's redrawing
# of it too (map rows 0 and 13, columns 0 and 29, drawn by the 3DS from the sides' tiles): it joined
# its strips onto a picture it had retouched along the edges, and against the
# game's own those lines showed a seam - broken outlines, a row of dashes.
JOIN = 8


class Fitter:
    """Colours to the background's palette, in the sides' frame (288 x 152,
    the picture at 24, 32): among colours alike by day, the one the picture
    uses nearest the pixel."""

    def __init__(self, pal, base, name=None):
        self.pal = np.array(pal[:16], float)
        idx = np.zeros((HIGH, 288), int) - 1
        for y in range(32, 144):
            for x in range(24, 264):
                idx[y, x] = base.getpixel((x - 24, y)) & 15
        self.far = np.full((16, HIGH, 288), 1e9)
        self.count = np.array([(idx == i).sum() for i in range(16)], float)
        for i in range(1, 16):
            if (idx == i).any():
                # Up and down counts 3 times as far as sideways: the scenes lie
                # in bands (sky, far shore, water), and a colour belongs to
                # its band's lines before it belongs to the band above.
                self.far[i] = distance_transform_edt(idx != i, sampling=(3, 1))
        # Pairs of colours close by day that the night's or the morning's
        # palette sets apart (the rock scene's three sky blues: one gold at
        # dawn, one orange): between those the picture decides, see __call__.
        day = np.sqrt(((self.pal[:, None] - self.pal[None]) ** 2).sum(2))
        self.apart = np.zeros((16, 16), bool)
        for other in times(name):
            t = np.sqrt(((other[:, None] - other[None]) ** 2).sum(2))
            self.apart |= t >= 1.5 * day + 10
        self.day = day
        self.used = self.count > 0
        # A colour counts as often as its most used double by day.
        self.count = np.array([max(self.count[j] for j in range(16) if day[i, j] <= 6) for i in range(16)])

    def __call__(self, rgb, x, y):
        d = (BAYER[y & 3][x & 3] / 16 - 0.5) * DITHER
        err = np.sqrt(((self.pal[1:] - (np.array(rgb, float) + d)) ** 2).sum(1))
        # Only colours the picture itself uses: the others can be anything -
        # a double of the sky's among the pond's, gold at dawn.
        err = np.where(self.used[1:], err, 1e9)
        best = err.min()
        first = 1 + int(err.argmin())
        # A choice only between the nearest colour and those like it by day
        # that another time of day tells apart: the one the picture uses
        # nearest by, so the art changes with the picture at night and in the
        # morning. Any colour nearly as near (the next shade of the sea) used
        # to be a choice too, and under the picture that drew upright bands.
        alike = [i for i in range(1, 16) if i == first or (
            self.apart[i, first] and self.day[i, first] <= APART and err[i - 1] <= best + APART)]
        # With their doubles by day (the pond's rim blue, the same as a sky blue).
        alike = [j for j in range(1, 16) if self.used[j] and any(self.day[j, i] <= 6 for i in alike)]
        # But not one whose place in the picture is far off next to the
        # nearest colour's own (a sky blue for a highlight on the pond).
        fy, fx = min(max(y, 0), HIGH - 1), min(max(x, 0), 287)
        alike = [i for i in alike if self.day[i, first] <= 6
                 or self.far[i, fy, fx] <= 2 * self.far[first, fy, fx] + 8]
        if len(alike) == 1:
            return first
        # The rarer of them in the picture has to be much the nearer (up to 9
        # times): a small patch of it against the picture's edge - a
        # platform's highlight, a glow in the sky - closes over just outside
        # it, where it used to run on to the screen's edge as a band.
        most = max(self.count[i] for i in alike) or 1.0
        # (Not between the nearest colour and its double by day - the pond's
        # water and sky blues - which only the picture can tell apart.)
        # The less so the plainer the colours are to tell apart by day: there
        # Midjourney's own choice between them stands (the pond's band of
        # lower sky, which runs on to the sides).
        gap = max(self.day[i, first] for i in alike)
        scale = 8.0 * max(0.0, 1.0 - gap / APART)

        def weight(i):
            return 1.0 + scale * (1.0 - self.count[i] / most)
        return min(alike, key=lambda i: (self.far[i, min(max(y, 0), HIGH - 1), min(max(x, 0), 287)]
                                         * weight(i), err[i - 1]))


def times(name):
    """The background's night and morning palettes (16 x 3 arrays), if it has them."""
    import re
    out = []
    if name:
        folder = re.sub(r'(?<!^)(?=[A-Z])', '_', name).lower()
        for t in ('night', 'morning'):
            f = os.path.join(ROOT, 'graphics', 'battle_environment', folder, f'palette_{t}.pal')
            if os.path.exists(f):
                rows = open(f).read().split('\n')[3:19]
                out.append(np.array([list(map(int, r.split())) for r in rows], float))
    return out


def destreak(out, pal, keep=None):
    """Thin upright streaks of a shade close to the one round them taken out
    of a fitted image (a P image, changed in place): where Midjourney's soft
    shading crosses from one of the background's colours to the next, the
    nearer colour came out in slivers a few pixels wide down a tree's crown,
    plain to see once the night's palette set the two shades apart. Outlines
    (far from their surroundings' colour) stay. keep(x, y): pixels left alone."""
    from scipy.ndimage import label, find_objects
    w, h = out.size
    idx = np.array(out).reshape(h, w) & 15
    rgb = np.array(pal[:16], float)
    done = 0
    for c in range(1, 16):
        lab, n = label(idx == c)
        for k, sl in enumerate(find_objects(lab), 1):
            hh, ww = sl[0].stop - sl[0].start, sl[1].stop - sl[1].start
            if ww > 4 or hh < 3 * ww or hh < 4:
                continue
            ys, xs = np.nonzero(lab[sl] == k)
            ys += sl[0].start; xs += sl[1].start
            if keep is not None and any(keep(int(x), int(y)) for x, y in zip(xs, ys)):
                continue
            # The colours beside it, left and right.
            beside = []
            for x, y in zip(xs, ys):
                for dx in (-1, 1):
                    if 0 <= x + dx < w and idx[y, x + dx] != c:
                        beside.append(idx[y, x + dx])
            if not beside:
                continue
            most = int(np.bincount(beside).argmax())
            if beside.count(most) < 0.6 * len(beside) or np.sqrt(((rgb[most] - rgb[c]) ** 2).sum()) > 56:
                continue
            idx[ys, xs] = most
            done += len(ys)
    out.putdata([int(v) for v in idx.reshape(-1)])
    return done


def locate(raw, ref):
    """The canvas in GBA pixels (304 x 152 or near), and the picture's x, y in it."""
    rp = np.asarray(ref.convert('RGB'), float)[32:144, 0:240]
    best = None
    for w in range(290, 320):
        h = round(w * raw.height / raw.width)
        im = np.asarray(raw.resize((w, h), Image.BOX), float)
        for oy in range(16, min(h - 112, 48) + 1):
            for ox in range(max(0, (w - 240) // 2 - 16), min(w - 240, (w - 240) // 2 + 16) + 1):
                e = np.abs(im[oy:oy + 112:2, ox:ox + 240:2] - rp[::2, ::2]).mean()
                if best is None or e < best[0]:
                    best = (e, w, h, ox, oy)
    e, w, h, ox, oy = best
    return raw.resize((w, h), Image.BOX), ox, oy, e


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
    nearest = Fitter(pal, base, name)
    src, ox, oy, e = locate(Image.open(image).convert('RGB'), base)
    print(f'{name}: canvas {src.width} x {src.height}, picture at {ox}, {oy} (match {e:.1f})', file=sys.stderr)

    def mj(x, y):
        """Midjourney's colour at a GBA x (0 = the picture's left), line y (32 = its top)."""
        sx = min(max(ox + x, 0), src.width - 1)
        sy = min(max(oy + y - 32, 0), src.height - 1)
        return src.getpixel((sx, sy))

    below = bool(os.environ.get('BELOW'))
    sides = os.path.join(ROOT, '3ds_port', 'art', 'sides', name + '_sides.png')
    kept = Image.open(sides) if below else None
    # Lines under the picture Midjourney painted: down to 175 if the canvas
    # has them, else its row 14 only (the rest left to the generator).
    high = HIGH if src.height - oy >= 112 + 32 else 152
    if below and high < HIGH:
        sys.exit(f'{name}: the image has no room under the picture to take')
    print(f'{name}: {high - 144} lines under the picture', file=sys.stderr)
    # Sides and the rows under the picture: 288 x high, x 24 = the picture's left.
    out = Image.new('P', (288, high))
    out.putpalette(flat)
    px = []
    for y in range(high):
        for x in range(288):
            if below and y < 144 and not (24 <= x < 264 and 32 <= y and not (24 + JOIN <= x < 264 - JOIN and 32 + JOIN <= y < 144 - JOIN)):
                px.append(kept.getpixel((x, y)) & 15)
            elif 24 + JOIN <= x < 264 - JOIN and 32 + JOIN <= y < 144 - JOIN and not os.environ.get('MJ_PICTURE'):
                px.append(base.getpixel(((x - 24) % 512, y)) & 15)
            else:
                px.append(nearest(mj(x - 24, y), x, y))
    out.putdata(px)
    destreak(out, pal, lambda x, y: 24 + JOIN <= x < 264 - JOIN and 32 + JOIN <= y < 144 - JOIN)
    if high == HIGH:
        # The art's last two lines can catch the start of something
        # Midjourney put under the scene (the sea's beach, a grey rim): a
        # colour the lines above them never use is taken from the line above.
        used = {out.getpixel((x, y)) & 15 for y in range(144, HIGH - 2) for x in range(288)}
        for y in (HIGH - 2, HIGH - 1):
            for x in range(288):
                if out.getpixel((x, y)) & 15 not in used:
                    out.putpixel((x, y), out.getpixel((x, y - 1)))
    os.makedirs(os.path.join(ROOT, '3ds_port', 'art', 'sides'), exist_ok=True)
    out.save(os.path.join(ROOT, '3ds_port', 'art', 'sides', name + '_sides.png'))
    shutil.copy(image, os.path.join(ROOT, '3ds_port', 'art', 'sides',
                                    name + ('_below_source' if below else '_sides_source') + os.path.splitext(image)[1]))
    if below:
        print(f'{name}: under the picture taken', file=sys.stderr)
        if not os.environ.get('NO_GEN'):
            subprocess.run([sys.executable, os.path.join(ROOT, '3ds_port', 'scripts', 'gen_battle_bg_sides.py')], check=True)
        return

    # The top strip: 512 x 144 in the background's map's columns (x 0 = the
    # picture's left, 488-511 the 3 columns left of it); only the 36 columns
    # the 3DS shows are painted, the rest kept.
    top = os.path.join(ROOT, '3ds_port', 'art', 'strips', name + '_top.png')
    if os.path.exists(top):
        strip = Image.open(top)
    else:
        strip = base.crop((0, 0, 512, 144))
        strip.putpalette(flat)
    for y in range(32):
        for x in range(-24, 264):
            strip.putpixel((x % 512, y), out.getpixel((x + 24, y)))
    for x in range(-24, 264):
        for y in range(32):
            out.putpixel((x + 24, y), strip.getpixel((x % 512, y)) & 15)
    strip.save(top)
    out.save(os.path.join(ROOT, '3ds_port', 'art', 'sides', name + '_sides.png'))
    print(f'{name}: top strip, sides and bottom row taken', file=sys.stderr)
    if os.environ.get('NO_GEN'):
        return
    for script in ('gen_battle_bg_sides.py', 'gen_battle_bg_tops_painted.py'):
        subprocess.run([sys.executable, os.path.join(ROOT, '3ds_port', 'scripts', script)], check=True)


if __name__ == '__main__':
    main()
