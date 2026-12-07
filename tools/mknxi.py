#!/usr/bin/env python3
"""Make or view a core.nxi: the picture the Next's extra-cores screen shows
for a core.

  python3 tools/mknxi.py picture.png core.nxi      PNG/BMP -> core.nxi
  python3 tools/mknxi.py -d core.nxi preview.png   core.nxi -> PNG

Format (worked out from the cores in the SpecNext 26.11a distribution):
  512 bytes   palette, 256 entries x 2 bytes as nextreg 0x44 takes them
              (RRRGGGBB, then bit 0 = the low blue bit)
  27,864      pixels, 8 bits each, 258 wide x 108 high, stored column by
              column, each column from the top.
Entries 0-15 are the screen's fixed colours and 227 is transparent; this
tool keeps those and puts the picture's own colours in 16-226.
"""
import sys
from PIL import Image

W, H = 258, 108
FIXED = bytes.fromhex("000001002a01ff01920125017b01e40159000301fd00f000fc01b70055001700")
FIRST, LAST = 16, 226


def rgb333(c):
    r, g, b = c[:3]
    return (round(r * 7 / 255), round(g * 7 / 255), round(b * 7 / 255))


def encode(src, dst):
    im = Image.open(src).convert("RGB")
    if im.size != (W, H):
        im = im.resize((W, H), Image.LANCZOS)
    # snap to the Next's 9-bit colours, then cut to the free entries
    im = im.point(lambda v: round(round(v * 7 / 255) * 255 / 7))
    cols = {rgb333(c) for _, c in im.getcolors(W * H)}
    n = LAST - FIRST + 1
    if len(cols) > n:
        im = im.quantize(n, dither=Image.Dither.NONE).convert("RGB")
        im = im.point(lambda v: round(round(v * 7 / 255) * 255 / 7))
        cols = {rgb333(c) for _, c in im.getcolors(W * H)}
    cols = sorted(cols)
    idx = {c: FIRST + i for i, c in enumerate(cols)}
    pal = bytearray(512)
    pal[:32] = FIXED
    for c, i in idx.items():
        r, g, b = c
        pal[2 * i] = (r << 5) | (g << 2) | (b >> 1)
        pal[2 * i + 1] = b & 1
    pal[454:456] = b"\xe3\x01"
    px = im.load()
    out = bytearray(pal)
    for x in range(W):
        for y in range(H):
            out.append(idx[rgb333(px[x, y])])
    open(dst, "wb").write(out)
    print(f"{dst}: {len(out)} bytes, {len(cols)} colours")


def decode(src, dst):
    d = open(src, "rb").read()
    pal = []
    for i in range(256):
        a, b = d[2 * i], d[2 * i + 1]
        r, g, bl = a >> 5, (a >> 2) & 7, ((a & 3) << 1) | (b & 1)
        pal.append((r * 255 // 7, g * 255 // 7, bl * 255 // 7))
    im = Image.new("RGB", (W, H))
    for i, v in enumerate(d[512:512 + W * H]):
        im.putpixel((i // H, i % H), pal[v])
    im.save(dst)


if __name__ == "__main__":
    a = sys.argv[1:]
    if len(a) == 3 and a[0] == "-d":
        decode(a[1], a[2])
    elif len(a) == 2:
        encode(a[0], a[1])
    else:
        sys.exit(__doc__)
