#!/usr/bin/env python3
"""make_icons.py SOURCE_IMAGE OUT_DIR [--box L,T,R,B] [--radius FRACTION]

Turn one square app-icon artwork (e.g. a 1024px JPG with a rounded tile on black) into the icon set the studio app
ships: the tile cut out with transparent rounded corners, PNGs at 16..1024 px, a multi-size Windows .ico, Android
launcher mipmaps (square + round) and a Linux hicolor tree. Pillow only; nothing is fetched or executed.

--box      the tile's bounds in the source (default: found by scanning for the first non-black pixels)
--radius   corner radius as a fraction of the tile's side (default 0.19)
"""
import argparse
import pathlib
import sys

from PIL import Image, ImageDraw

MAX_SOURCE_PIXELS = 64_000_000
PNG_SIZES = (16, 24, 32, 48, 64, 128, 256, 512, 1024)
ICO_SIZES = (16, 24, 32, 48, 64, 128, 256)
ANDROID = {"mdpi": 48, "hdpi": 72, "xhdpi": 96, "xxhdpi": 144, "xxxhdpi": 192}


def find_box(im, threshold=60):
    """Bounds of the tile: the first/last columns and rows through the centre brighter than `threshold`."""
    w, h = im.size
    px = im.load()
    row = [sum(px[x, h // 2]) for x in range(w)]
    col = [sum(px[w // 2, y]) for y in range(h)]

    def span(v):
        lit = [i for i, s in enumerate(v) if s > threshold]
        if not lit:
            raise SystemExit("make_icons: no tile found (image is black?)")
        return lit[0], lit[-1]

    (l, r), (t, b) = span(row), span(col)
    return l, t, r + 1, b + 1


def rounded(im, radius_frac, ss=4):
    """Square crop with anti-aliased transparent rounded corners (mask drawn at ss x and downsampled)."""
    side = im.size[0]
    big = Image.new("L", (side * ss, side * ss), 0)
    ImageDraw.Draw(big).rounded_rectangle((0, 0, side * ss - 1, side * ss - 1), radius=int(radius_frac * side * ss), fill=255)
    out = im.convert("RGBA")
    out.putalpha(big.resize((side, side), Image.LANCZOS))
    return out


def circle(im, ss=4):
    side = im.size[0]
    big = Image.new("L", (side * ss, side * ss), 0)
    ImageDraw.Draw(big).ellipse((0, 0, side * ss - 1, side * ss - 1), fill=255)
    out = im.copy()
    a = out.getchannel("A")
    m = big.resize((side, side), Image.LANCZOS)
    out.putalpha(Image.composite(a, Image.new("L", a.size, 0), m))   # alpha = tile alpha inside the circle
    return out


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("source")
    ap.add_argument("out")
    ap.add_argument("--box", help="L,T,R,B of the tile in the source")
    ap.add_argument("--radius", type=float, default=0.19)
    a = ap.parse_args(argv)
    if not 0.0 <= a.radius <= 0.5:
        ap.error("--radius must be in 0..0.5")
    Image.MAX_IMAGE_PIXELS = MAX_SOURCE_PIXELS
    src = Image.open(a.source)
    src.load()
    src = src.convert("RGB")
    if a.box:
        try:
            box = tuple(int(v) for v in a.box.split(","))
        except ValueError:
            ap.error("--box takes four integers")
        if len(box) != 4 or not (0 <= box[0] < box[2] <= src.size[0] and 0 <= box[1] < box[3] <= src.size[1]):
            ap.error("--box must be L,T,R,B inside the image")
    else:
        box = find_box(src)
    l, t, r, b = box
    side = max(r - l, b - t)                       # square around the tile's centre
    cx, cy = (l + r) // 2, (t + b) // 2
    l, t = max(0, cx - side // 2), max(0, cy - side // 2)
    side = min(side, src.size[0] - l, src.size[1] - t)
    tile = rounded(src.crop((l, t, l + side, t + side)), a.radius)
    master = tile.resize((1024, 1024), Image.LANCZOS)

    out = pathlib.Path(a.out)
    (out / "png").mkdir(parents=True, exist_ok=True)
    for s in PNG_SIZES:
        master.resize((s, s), Image.LANCZOS).save(out / "png" / f"icon_{s}.png", optimize=True)
    master.save(out / "app.ico", sizes=[(s, s) for s in ICO_SIZES])
    round_master = circle(master)
    for dpi, s in ANDROID.items():
        d = out / "android" / f"mipmap-{dpi}"
        d.mkdir(parents=True, exist_ok=True)
        master.resize((s, s), Image.LANCZOS).save(d / "ic_launcher.png", optimize=True)
        round_master.resize((s, s), Image.LANCZOS).save(d / "ic_launcher_round.png", optimize=True)
    for s in (16, 32, 48, 64, 128, 256, 512):
        d = out / "hicolor" / f"{s}x{s}" / "apps"
        d.mkdir(parents=True, exist_ok=True)
        master.resize((s, s), Image.LANCZOS).save(d / "shattered-dreams-music-studio.png", optimize=True)
    print(f"tile box {box} -> side {side}px; wrote {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
