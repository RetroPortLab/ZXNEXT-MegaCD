#!/usr/bin/env python3
"""Turn a photo of the real machine (on a plain white background) into the
258x108 cores-screen picture, ready for tools/mknxi.py.

  python3 tools/photo_nxi.py photo.jpg picture.png [--tol 18] [--height 100]
  python3 tools/mknxi.py picture.png sdcard/machines/<name>/core.nxi

The white background is cut away (flood fill from the photo's edges), the
machine is scaled to fit and stood on the same navy floor as the other cores'
pictures, then dithered to at most 211 of the Next's 9-bit colours, so
mknxi.py keeps every colour exactly.
"""
import argparse
from PIL import Image, ImageChops, ImageDraw, ImageEnhance, ImageFilter

W, H = 258, 108
SKY, FLOOR, FLOOR_Y = (36, 36, 109), (0, 0, 72), 84


def cutout(im, tol):
    """Mask of the machine: everything not reached from the edges through
    near-white pixels."""
    rgb = im.convert("RGB")
    # how far each pixel is from white (its darkest channel)
    dist = ImageChops.invert(rgb).convert("L").point(lambda v: 0 if v <= tol else 255)
    w, h = dist.size
    seed = dist.copy()
    for x, y in [(0, 0), (w - 1, 0), (0, h - 1), (w - 1, h - 1)] + \
                [(x, 0) for x in range(0, w, 16)] + [(x, h - 1) for x in range(0, w, 16)] + \
                [(0, y) for y in range(0, h, 16)] + [(w - 1, y) for y in range(0, h, 16)]:
        if seed.getpixel((x, y)) == 0:
            ImageDraw.floodfill(seed, (x, y), 128)
    mask = seed.point(lambda v: 0 if v == 128 else 255)
    # close pinholes inside the machine, then soften the edge
    mask = mask.filter(ImageFilter.MaxFilter(5)).filter(ImageFilter.MinFilter(5))
    if im.mode == "RGBA":
        mask = ImageChops.multiply(mask, im.getchannel("A"))
    return rgb, mask


def next_palette_image(img, ncol=211):
    """Dither to at most ncol colours, each one of the Next's 512."""
    snap = lambda v: round(round(v * 7 / 255) * 255 / 7)
    # the 9-bit colours the picture uses most, after rounding it to the Next's
    sn = img.point(snap)
    cols = [c for _, c in sorted(sn.getcolors(W * H), reverse=True)][:ncol - 2]
    # make sure the background colours are exact
    for c in (SKY, FLOOR):
        if c not in cols:
            cols.append(c)
    cols = cols[:ncol]
    flat = [v for c in cols for v in c]
    flat += flat[:3] * (256 - len(cols))
    p = Image.new("P", (1, 1))
    p.putpalette(flat)
    return img.quantize(palette=p, dither=Image.Dither.FLOYDSTEINBERG).convert("RGB")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("photo")
    ap.add_argument("png")
    ap.add_argument("--tol", type=int, default=18, help="how near white counts as background")
    ap.add_argument("--height", type=int, default=100, help="tallest the machine may be")
    ap.add_argument("--width", type=int, default=250, help="widest the machine may be")
    ap.add_argument("--base", type=int, default=104, help="row the machine stands on")
    ap.add_argument("--sat", type=float, default=1.15)
    ap.add_argument("--contrast", type=float, default=1.1)
    a = ap.parse_args()

    rgb, mask = cutout(Image.open(a.photo), a.tol)
    box = mask.getbbox()
    rgb, mask = rgb.crop(box), mask.crop(box)
    s = min(a.height / rgb.height, a.width / rgb.width)
    size = (max(1, round(rgb.width * s)), max(1, round(rgb.height * s)))
    rgb = rgb.resize(size, Image.LANCZOS)
    mask = mask.resize(size, Image.LANCZOS)
    rgb = ImageEnhance.Color(rgb).enhance(a.sat)
    rgb = ImageEnhance.Contrast(rgb).enhance(a.contrast)

    bg = Image.new("RGB", (W, H), SKY)
    ImageDraw.Draw(bg).rectangle((0, FLOOR_Y, W - 1, H - 1), fill=FLOOR)
    x, y = (W - size[0]) // 2, a.base - size[1]
    bg.paste(rgb, (x, y), mask)
    next_palette_image(bg).save(a.png)
    print(f"{a.png}: machine {size[0]}x{size[1]} at {x},{y}")


if __name__ == "__main__":
    main()
