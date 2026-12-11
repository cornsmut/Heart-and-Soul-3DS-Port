#!/usr/bin/env python3
"""The HOME Menu icon and banner from the user's art, and a preview of both.

usage: make_home_art.py [--icon ART] [--banner ART] [--colors N] [--install] OUT_DIR

--icon ART    any size, square or not (centred, fitted inside a 48x48 square):
              written as OUT_DIR/icon.png (48x48) and icon_24.png (how the
              HOME Menu's small icon looks).
--banner ART  any size, fitted to 256x128 (cropped to 2:1 around the centre,
              transparency kept): OUT_DIR/banner.png.
--colors N    reduce to N colours (default: keep them).
--install     also copy them where the build takes them
              (assets/artwork/icon.png, cia/banner.png).

Pixel art already at 48x48 or 256x128 is taken as it is. Bigger art is
scaled down smoothly, then sharpened back to whole pixels.

OUT_DIR/home_preview.png: the 3DS's two screens as the HOME Menu shows them
(banner on the top screen, the icon among others on the bottom), at real size
and doubled.
"""
import argparse, os, shutil
from PIL import Image, ImageDraw, ImageFilter

HERE = os.path.dirname(os.path.abspath(__file__))
PORT = os.path.dirname(HERE)


def fit(img, w, h, crop):
    img = img.convert('RGBA')
    if img.size == (w, h):
        return img
    if crop:  # fill the frame, cropping the longer side around the centre
        s = max(w / img.width, h / img.height)
    else:     # fit inside, transparent around
        s = min(w / img.width, h / img.height)
    nw, nh = max(1, round(img.width * s)), max(1, round(img.height * s))
    small = img.resize((nw, nh), Image.LANCZOS).filter(ImageFilter.UnsharpMask(1, 60, 2))
    out = Image.new('RGBA', (w, h), (0, 0, 0, 0))
    out.paste(small, ((w - nw) // 2, (h - nh) // 2))
    # Whole pixels: no half-transparent edges.
    a = out.getchannel('A').point(lambda v: 255 if v >= 128 else 0)
    out.putalpha(a)
    return out


def reduce(img, colors):
    if not colors:
        return img
    a = img.getchannel('A')
    q = img.convert('RGB').quantize(colors, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE)
    out = q.convert('RGBA')
    out.putalpha(a)
    return out


def flat(img, bg):
    base = Image.new('RGBA', img.size, bg + (255,))
    base.alpha_composite(img)
    return base.convert('RGB')


def preview(icon, banner, path):
    top = Image.new('RGB', (400, 240), (60, 64, 72))
    d = ImageDraw.Draw(top)
    for y in range(240):  # the HOME Menu's soft gradient
        c = 200 - y // 3
        d.line([(0, y), (400, y)], fill=(c, c, c + 8))
    if banner is not None:
        top.paste(flat(banner, (255, 255, 255)) if banner.getchannel('A').getextrema()[0] == 255 else banner,
                  (72, 40), banner)
    bot = Image.new('RGB', (320, 240), (236, 236, 236))
    d = ImageDraw.Draw(bot)
    cells = [(16 + c * 74, 24 + r * 74) for r in range(3) for c in range(4)]
    for i, (x, y) in enumerate(cells):
        d.rounded_rectangle([x, y, x + 64, y + 64], 8, fill=(250, 250, 250), outline=(200, 200, 200))
        if i == 5:
            d.rounded_rectangle([x - 3, y - 3, x + 67, y + 67], 10, outline=(80, 170, 255), width=3)
            if icon is not None:
                bot.paste(flat(icon, (250, 250, 250)), (x + 8, y + 8))
        else:
            d.rectangle([x + 8, y + 8, x + 56, y + 56], fill=(215, 215, 220))
    # The small icon (24x24): the HOME Menu's list view and the top bar.
    if icon is not None:
        small = flat(icon, (250, 250, 250)).resize((24, 24), Image.LANCZOS)
        bot.paste(small, (8, 2))
    real = Image.new('RGB', (400 + 8 + 320, 240), (30, 30, 30))
    real.paste(top, (0, 0)); real.paste(bot, (408, 0))
    big = real.resize((real.width * 2, real.height * 2), Image.NEAREST)
    sheet = Image.new('RGB', (big.width, real.height + 8 + big.height), (30, 30, 30))
    sheet.paste(real, (0, 0)); sheet.paste(big, (0, real.height + 8))
    sheet.save(path)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--icon'); ap.add_argument('--banner')
    ap.add_argument('--colors', type=int, default=0)
    ap.add_argument('--install', action='store_true')
    ap.add_argument('out')
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    icon = banner = None
    if a.icon:
        icon = reduce(fit(Image.open(a.icon), 48, 48, crop=False), a.colors)
        icon.save(os.path.join(a.out, 'icon.png'))
        flat(icon, (250, 250, 250)).resize((24, 24), Image.LANCZOS).save(os.path.join(a.out, 'icon_24.png'))
    else:
        icon = Image.open(os.path.join(PORT, 'assets/artwork/icon.png')).convert('RGBA')
    if a.banner:
        banner = reduce(fit(Image.open(a.banner), 256, 128, crop=True), a.colors)
        banner.save(os.path.join(a.out, 'banner.png'))
    else:
        banner = Image.open(os.path.join(PORT, 'cia/banner.png')).convert('RGBA')
    preview(icon, banner, os.path.join(a.out, 'home_preview.png'))
    if a.install:
        if a.icon:  # smdhtool takes a 48x48 RGB picture
            flat(icon, (255, 255, 255)).save(os.path.join(PORT, 'assets/artwork/icon.png'))
        if a.banner:
            banner.save(os.path.join(PORT, 'cia/banner.png'))
    print('written to', a.out)


if __name__ == '__main__':
    main()
