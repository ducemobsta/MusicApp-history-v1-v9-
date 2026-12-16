"""Comic / cartoon 2D overlay effects: impact bursts with sound-effect words (POW!), speed lines, halftone corners,
panel borders + captions, speech bubbles, screen flashes.

Each effect is built ONCE as a list of vector primitives and can be written as
  * SVG   (to_svg)  - a real vector overlay for a WebView / any SVG-capable UI; optional SMIL pop-in animation
  * RGBA  (to_pil)  - rasterised with Pillow (supersampled) for engines/tools without SVG, e.g. sprite2video
so both look the same.  Pure Python + Pillow, no other dependencies.

    from comicfx import build, to_svg, to_pil
    prims = build({"type": "burst", "text": "POW!", "pos": [0.5, 0.45], "size": 0.4}, 540, 960, t=0.5)
    open("pow.svg", "w").write(to_svg(prims, 540, 960))
    to_pil(prims, 540, 960).save("pow.png")

Effect spec keys (all optional except type):   t = time inside the effect, 0..1  (start..start+duration)
  burst      text, pos [x,y] (fraction of the frame), size (outer radius, fraction of min(w,h)), spikes, fill, fill2, ink, textcolor, rot, seed
  speedlines pos, size (clear radius), lines, color, alpha, seed, fps(flicker)
  halftone   origin [x,y], spacing (fraction of min side), radius (0..1 of half spacing), reach (fraction of diagonal), color, alpha, angle
  panel      width (fraction), color, caption (text), caption_pos "tl|tr|bl|br", caption_fill
  bubble     text, pos, width (fraction of w), tail [x,y], fill, ink, kind "speech"|"thought"
  flash      color, alpha
"""
import io
import math
import os
import random

from PIL import Image, ImageDraw, ImageFont

FONT_CANDIDATES = [
    "/data/data/com.termux/files/usr/share/fonts/TTF/DejaVuSans-Bold.ttf",
    "/system/fonts/Roboto-Bold.ttf",
    "/system/fonts/DroidSans-Bold.ttf",
    "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
    "/usr/share/fonts/dejavu/DejaVuSans-Bold.ttf",
]
SVG_FONT = "Impact, 'Arial Black', 'Anton', 'DejaVu Sans', sans-serif"


# --------------------------------------------------------------------------- small helpers
def rgba(c, a=1.0):
    if isinstance(c, (list, tuple)):
        r, g, b = c[:3]
        return (int(r), int(g), int(b), int(255 * (c[3] if len(c) > 3 else a)))
    c = c.lstrip("#")
    if len(c) == 3:
        c = "".join(x * 2 for x in c)
    return (int(c[0:2], 16), int(c[2:4], 16), int(c[4:6], 16), int(255 * a))


def hexa(c, a=1.0):
    r, g, b, al = rgba(c, a)
    return f"#{r:02x}{g:02x}{b:02x}", al / 255.0


def ease_out_back(x, s=1.9):
    x = min(1.0, max(0.0, x)) - 1.0
    return 1.0 + x * x * ((s + 1.0) * x + s)


def envelope(t, pop=0.18, out=0.2):
    """(scale, alpha) of an overlay at effect time t in 0..1: springy pop-in, hold, quick fade/shrink."""
    if t < pop:
        return max(0.001, ease_out_back(t / pop)), 1.0
    if t > 1.0 - out:
        u = min(1.0, (t - (1.0 - out)) / out)
        return 1.0 - 0.25 * u, 1.0 - u
    return 1.0, 1.0


def _fit_font(size):
    for p in FONT_CANDIDATES:
        if os.path.exists(p):
            try:
                return ImageFont.truetype(p, max(6, int(size)))
            except Exception:
                pass
    try:
        return ImageFont.load_default(size=max(6, int(size)))
    except TypeError:
        return ImageFont.load_default()


def text_width(s, size):
    f = _fit_font(size)
    b = f.getbbox(s)
    return b[2] - b[0]


def wrap(text, size, max_w):
    lines = []
    for para in text.split("\n"):
        cur = ""
        for w in para.split():
            trial = w if not cur else cur + " " + w
            if text_width(trial, size) <= max_w or not cur:
                cur = trial
            else:
                lines.append(cur)
                cur = w
        lines.append(cur)
    return lines


# --------------------------------------------------------------------------- primitives (dicts)
def poly(pts, fill=None, stroke=None, sw=0, alpha=1.0):
    return {"k": "poly", "pts": [(float(x), float(y)) for x, y in pts], "fill": fill, "stroke": stroke, "sw": sw, "a": alpha}


def circle(cx, cy, r, fill=None, stroke=None, sw=0, alpha=1.0):
    return {"k": "circle", "c": (cx, cy), "r": r, "fill": fill, "stroke": stroke, "sw": sw, "a": alpha}


def text(x, y, s, size, fill, stroke=None, sw=0, rot=0.0, alpha=1.0):
    return {"k": "text", "xy": (x, y), "s": s, "size": size, "fill": fill, "stroke": stroke, "sw": sw, "rot": rot, "a": alpha}


def rect(x, y, w, h, fill=None, stroke=None, sw=0, rot=0.0, alpha=1.0):
    return {"k": "rect", "xywh": (x, y, w, h), "fill": fill, "stroke": stroke, "sw": sw, "rot": rot, "a": alpha}


def _xform(pts, cx, cy, scale, rot_deg):
    c, s = math.cos(math.radians(rot_deg)), math.sin(math.radians(rot_deg))
    return [(cx + scale * (x * c - y * s), cy + scale * (x * s + y * c)) for x, y in pts]


# --------------------------------------------------------------------------- effects
def star_points(r_out, r_in, spikes, jitter, rnd):
    pts = []
    for i in range(spikes * 2):
        a = math.pi * i / spikes
        r = (r_out if i % 2 == 0 else r_in) * (1.0 + jitter * (rnd.random() * 2 - 1))
        pts.append((r * math.cos(a), r * math.sin(a)))
    return pts


def fx_burst(sp, W, H, t):
    m = min(W, H)
    cx, cy = (sp.get("pos", [0.5, 0.5])[0] * W, sp.get("pos", [0.5, 0.5])[1] * H)
    R = sp.get("size", 0.38) * m
    sc, al = envelope(t)
    rnd = random.Random(sp.get("seed", 3))
    spikes = int(sp.get("spikes", 14))
    ink, fill, fill2 = sp.get("ink", "#111111"), sp.get("fill", "#ffd400"), sp.get("fill2", "#ff3b30")
    rot = sp.get("rot", -8.0) + 3.0 * math.sin(t * 18.0) * (1.0 - t)      # little wobble that settles
    sw = max(2.0, 0.018 * m)
    outer = star_points(R, R * 0.66, spikes, 0.10, rnd)
    inner = star_points(R * 0.80, R * 0.55, spikes, 0.08, rnd)
    off = 0.035 * m * sc
    P = []
    P.append(poly(_xform(outer, cx + off, cy + off, sc, rot), fill=ink, alpha=al))                      # hard offset shadow
    P.append(poly(_xform(outer, cx, cy, sc, rot), fill=fill, stroke=ink, sw=sw, alpha=al))
    P.append(poly(_xform(inner, cx, cy, sc, rot + 360.0 / (4 * spikes)), fill=fill2, stroke=ink, sw=sw * 0.6, alpha=al))
    word = sp.get("text")
    if word:
        r_in = R * 0.55
        size = min(r_in * 1.15, 1.5 * r_in / max(1, 0.62 * len(word)))
        size *= sc
        tc = sp.get("textcolor", "#ffffff")
        P.append(text(cx + 0.02 * m * sc, cy + 0.02 * m * sc, word, size, ink, ink, size * 0.12, rot * 0.6, al))
        P.append(text(cx, cy, word, size, tc, ink, size * 0.12, rot * 0.6, al))
    return P


def fx_speedlines(sp, W, H, t):
    m = min(W, H)
    cx, cy = sp.get("pos", [0.5, 0.5])[0] * W, sp.get("pos", [0.5, 0.5])[1] * H
    r0 = sp.get("size", 0.30) * m
    n = int(sp.get("lines", 56))
    _, al = envelope(t, pop=0.05, out=0.25)
    rnd = random.Random(sp.get("seed", 5) * 1000 + int(t * sp.get("fps", 12)))   # re-rolled a few times a second = anime flicker
    far = math.hypot(W, H)
    col = sp.get("color", "#ffffff")
    P = []
    for i in range(n):
        a = 2 * math.pi * (i + rnd.random() * 0.8) / n
        w = (0.004 + 0.018 * rnd.random())
        inner = r0 * (0.9 + 0.5 * rnd.random())
        pts = [(cx + inner * math.cos(a), cy + inner * math.sin(a)),
               (cx + far * math.cos(a - w), cy + far * math.sin(a - w)),
               (cx + far * math.cos(a + w), cy + far * math.sin(a + w))]
        P.append(poly(pts, fill=col, alpha=sp.get("alpha", 0.85) * al))
    return P


def fx_halftone(sp, W, H, t):
    m = min(W, H)
    ox, oy = sp.get("origin", [0.0, 1.0])
    ox, oy = ox * W, oy * H
    step = sp.get("spacing", 0.028) * m
    reach = sp.get("reach", 0.75) * math.hypot(W, H)
    ang = math.radians(sp.get("angle", 45.0))
    _, al = envelope(t, pop=0.1, out=0.25)
    col, alpha = sp.get("color", "#111111"), sp.get("alpha", 0.4) * al
    P = []
    n = int(math.hypot(W, H) / step) + 2
    c, s = math.cos(ang), math.sin(ang)
    for i in range(-n, n):
        for j in range(-n, n):
            x = W / 2 + (i * c - j * s) * step
            y = H / 2 + (i * s + j * c) * step
            if not (-step < x < W + step and -step < y < H + step):
                continue
            d = math.hypot(x - ox, y - oy) / reach
            r = (1.0 - d) * 0.5 * step * sp.get("radius", 0.95)
            if r > 0.35:
                P.append(circle(x, y, r, fill=col, alpha=alpha))
    return P


def fx_panel(sp, W, H, t):
    m = min(W, H)
    w = sp.get("width", 0.022) * m
    col = sp.get("color", "#111111")
    _, al = envelope(t, pop=0.08, out=0.15)
    rnd = random.Random(sp.get("seed", 11))
    j = lambda: (rnd.random() - 0.5) * w * 0.5
    # four hand-drawn-looking frame bars (slightly uneven), drawn as quads
    quads = [[(0, 0), (W, 0), (W - w + j(), w + j()), (w + j(), w + j())],
             [(W, 0), (W, H), (W - w + j(), H - w + j()), (W - w + j(), w + j())],
             [(W, H), (0, H), (w + j(), H - w + j()), (W - w + j(), H - w + j())],
             [(0, H), (0, 0), (w + j(), w + j()), (w + j(), H - w + j())]]
    P = [poly(q, fill=col, alpha=al) for q in quads]
    cap = sp.get("caption")
    if cap:
        size = sp.get("caption_size", 0.045) * m
        tw = text_width(cap, size)
        bw, bh = tw + size * 1.0, size * 1.6
        pos = sp.get("caption_pos", "tl")
        x = w * 1.5 if "l" in pos else W - w * 1.5 - bw
        y = w * 1.5 if "t" in pos else H - w * 1.5 - bh
        P.append(rect(x + size * 0.12, y + size * 0.12, bw, bh, fill=col, alpha=al))
        P.append(rect(x, y, bw, bh, fill=sp.get("caption_fill", "#ffe066"), stroke=col, sw=max(2, w * 0.35), alpha=al))
        P.append(text(x + bw / 2, y + bh / 2, cap, size, col, None, 0, 0, al))
    return P


def fx_bubble(sp, W, H, t):
    m = min(W, H)
    cx, cy = sp.get("pos", [0.5, 0.2])[0] * W, sp.get("pos", [0.5, 0.2])[1] * H
    sc, al = envelope(t)
    bw = sp.get("width", 0.55) * W
    size = sp.get("text_size", 0.05) * m
    lines = wrap(sp.get("text", "..."), size, bw * 0.78)
    lh = size * 1.15
    bh = len(lines) * lh + size * 1.2
    ink, fill = sp.get("ink", "#111111"), sp.get("fill", "#ffffff")
    sw = max(2.0, 0.012 * m)
    n = 48
    rx, ry = bw / 2 * math.sqrt(2) * 0.78, bh / 2 * math.sqrt(2) * 0.9
    body = [(rx * math.cos(2 * math.pi * k / n), ry * math.sin(2 * math.pi * k / n)) for k in range(n)]
    P = []
    tx, ty = sp.get("tail", [cx / W, cy / H + 0.18])
    tx, ty = tx * W, ty * H
    kind = sp.get("kind", "speech")
    if kind == "thought":
        for k, f in enumerate((0.25, 0.5, 0.8)):
            px, py = cx + (tx - cx) * f, cy + ry * 0.7 + (ty - cy - ry * 0.7) * f
            P.append(circle(px, py, m * (0.012 + 0.008 * k) * sc, fill=fill, stroke=ink, sw=sw * 0.7, alpha=al))
    else:
        ang = math.atan2(ty - cy, tx - cx)
        b1, b2 = ang - 0.22, ang + 0.22
        base = [(cx + rx * 0.7 * math.cos(b1) * sc, cy + ry * 0.7 * math.sin(b1) * sc),
                (tx, ty),
                (cx + rx * 0.7 * math.cos(b2) * sc, cy + ry * 0.7 * math.sin(b2) * sc)]
        P.append(poly(base, fill=fill, stroke=ink, sw=sw, alpha=al))
    P.append(poly(_xform(body, cx, cy, sc, 0), fill=fill, stroke=ink, sw=sw, alpha=al))
    if kind != "thought":                                                  # hide the tail's inner stroke
        P.append(poly([(cx + rx * 0.55 * math.cos(b) * sc, cy + ry * 0.55 * math.sin(b) * sc) for b in (ang - 0.2, ang, ang + 0.2)],
                      fill=fill, alpha=al))
    y0 = cy - (len(lines) - 1) * lh / 2
    for i, ln in enumerate(lines):
        P.append(text(cx, y0 + i * lh, ln, size * sc, ink, None, 0, 0, al))
    return P


def fx_flash(sp, W, H, t):
    a = max(0.0, 1.0 - t / 0.45) * sp.get("alpha", 0.9)
    return [rect(0, 0, W, H, fill=sp.get("color", "#ffffff"), alpha=a)] if a > 0.01 else []


EFFECTS = {"burst": fx_burst, "speedlines": fx_speedlines, "halftone": fx_halftone, "panel": fx_panel,
           "bubble": fx_bubble, "flash": fx_flash}


def build(spec, W, H, t=0.5):
    if spec["type"] not in EFFECTS:
        raise ValueError(f"unknown fx '{spec['type']}'. Available: {', '.join(EFFECTS)}")
    return EFFECTS[spec["type"]](spec, W, H, min(1.0, max(0.0, t)))


# --------------------------------------------------------------------------- SVG backend
def _esc(s):
    return s.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;")


def to_svg(prims, W, H, anim=None):
    """anim = {"dur": seconds, "cx": x, "cy": y} wraps everything in a SMIL pop-in / hold / fade (browsers, Android WebView)."""
    out = [f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {W} {H}" width="{W}" height="{H}">']
    if anim:
        d, cx, cy = anim["dur"], anim.get("cx", W / 2), anim.get("cy", H / 2)
        out.append(f'<g transform="translate({cx:.1f},{cy:.1f})"><g>')
        out.append(f'<animateTransform attributeName="transform" type="scale" dur="{d}s" fill="freeze" calcMode="spline" '
                   f'keyTimes="0;0.18;0.3;0.8;1" values="0.01;1.18;1;1;0.8" keySplines="0.2 0.8 0.3 1;0.4 0 0.6 1;0 0 1 1;0.4 0 1 1"/>')
        out.append(f'<animate attributeName="opacity" dur="{d}s" fill="freeze" keyTimes="0;0.8;1" values="1;1;0"/>')
        out.append(f'<g transform="translate({-cx:.1f},{-cy:.1f})">')
    for p in prims:
        fill = "none" if not p["fill"] else hexa(p["fill"])[0]
        st = "" if not p["stroke"] else f' stroke="{hexa(p["stroke"])[0]}" stroke-width="{p["sw"]:.2f}" stroke-linejoin="round"'
        op = f' opacity="{p["a"]:.3f}"' if p["a"] < 0.999 else ""
        if p["k"] == "poly":
            pts = " ".join(f"{x:.1f},{y:.1f}" for x, y in p["pts"])
            out.append(f'<polygon points="{pts}" fill="{fill}"{st}{op}/>')
        elif p["k"] == "circle":
            out.append(f'<circle cx="{p["c"][0]:.1f}" cy="{p["c"][1]:.1f}" r="{p["r"]:.2f}" fill="{fill}"{st}{op}/>')
        elif p["k"] == "rect":
            x, y, w, h = p["xywh"]
            tr = f' transform="rotate({p["rot"]:.1f} {x + w / 2:.1f} {y + h / 2:.1f})"' if p["rot"] else ""
            out.append(f'<rect x="{x:.1f}" y="{y:.1f}" width="{w:.1f}" height="{h:.1f}" fill="{fill}"{st}{op}{tr}/>')
        elif p["k"] == "text":
            x, y = p["xy"]
            tr = f' transform="rotate({p["rot"]:.1f} {x:.1f} {y:.1f})"' if p["rot"] else ""
            po = ' paint-order="stroke"' if p["stroke"] else ""
            out.append(f'<text x="{x:.1f}" y="{y:.1f}" text-anchor="middle" dy=".35em" font-family="{SVG_FONT}" '
                       f'font-weight="900" font-size="{p["size"]:.1f}" fill="{fill}"{st}{po}{op}{tr}>{_esc(p["s"])}</text>')
    if anim:
        out.append("</g></g></g>")
    out.append("</svg>")
    return "\n".join(out)


# --------------------------------------------------------------------------- Pillow backend
def _blit(dst, im, x, y):
    """alpha_composite that tolerates negative / out-of-range positions."""
    x0, y0 = max(0, x), max(0, y)
    x1, y1 = min(dst.width, x + im.width), min(dst.height, y + im.height)
    if x1 > x0 and y1 > y0:
        dst.alpha_composite(im, (x0, y0), (x0 - x, y0 - y, x1 - x, y1 - y))


def _draw_prim(img, d, p, ss, alpha_mul=1.0):
    """Draw one primitive onto img/d (an RGBA image the prim is opaque on, or a scratch layer)."""
    fa = 1.0 if alpha_mul != 1.0 else p["a"]
    fill = rgba(p["fill"], fa) if p["fill"] else None
    stroke = rgba(p["stroke"], fa) if p["stroke"] else None
    sw = max(1, int(round(p["sw"] * ss))) if stroke else 0
    if p["k"] == "poly":
        pts = [(x * ss, y * ss) for x, y in p["pts"]]
        if fill:
            d.polygon(pts, fill=fill)
        if stroke:
            d.line(pts + [pts[0], pts[1]], fill=stroke, width=sw, joint="curve")
    elif p["k"] == "circle":
        cx, cy, r = p["c"][0] * ss, p["c"][1] * ss, p["r"] * ss
        d.ellipse((cx - r, cy - r, cx + r, cy + r), fill=fill, outline=stroke, width=max(1, sw) if stroke else 0)
    elif p["k"] == "rect":
        x, y, w, h = [v * ss for v in p["xywh"]]
        pts = _xform([(-w / 2, -h / 2), (w / 2, -h / 2), (w / 2, h / 2), (-w / 2, h / 2)], x + w / 2, y + h / 2, 1.0, p["rot"])
        if fill:
            d.polygon(pts, fill=fill)
        if stroke:
            d.line(pts + [pts[0], pts[1]], fill=stroke, width=sw, joint="curve")
    elif p["k"] == "text":
        f = _fit_font(p["size"] * ss)
        tw = int(text_width(p["s"], p["size"] * ss)) + int(2 * (p["sw"] * ss) + p["size"] * ss) + 8
        th = int(p["size"] * ss * 2.2)
        tl = Image.new("RGBA", (tw, th), (0, 0, 0, 0))
        ImageDraw.Draw(tl).text((tw / 2, th / 2), p["s"], font=f, fill=fill or (0, 0, 0, 0), anchor="mm",
                                stroke_width=sw, stroke_fill=stroke or (0, 0, 0, 0))
        if p["rot"]:
            tl = tl.rotate(-p["rot"], resample=Image.Resampling.BICUBIC, expand=True)
        _blit(img, tl, int(p["xy"][0] * ss - tl.width / 2), int(p["xy"][1] * ss - tl.height / 2))


def to_pil(prims, W, H, ss=2):
    """Rasterise to an RGBA image (supersampled by ss for smooth edges).
    Opaque primitives are drawn straight onto the canvas; consecutive translucent ones with the same colour and alpha
    (speed lines, halftone dots) are drawn opaque into ONE scratch layer that is then composited once with that alpha."""
    img = Image.new("RGBA", (W * ss, H * ss), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    i = 0
    while i < len(prims):
        p = prims[i]
        if p["a"] >= 0.999 or p["k"] == "text":
            _draw_prim(img, d, p, ss)
            i += 1
            continue
        j = i
        while j < len(prims) and prims[j]["k"] != "text" and abs(prims[j]["a"] - p["a"]) < 1e-3 \
                and prims[j]["fill"] == p["fill"] and prims[j]["stroke"] == p["stroke"]:
            j += 1
        layer = Image.new("RGBA", img.size, (0, 0, 0, 0))
        ld = ImageDraw.Draw(layer)
        for q in prims[i:j]:
            _draw_prim(layer, ld, q, ss, alpha_mul=2.0)
        if p["a"] < 0.999:
            lr = layer.getchannel("A").point(lambda v, a=p["a"]: int(v * a))
            layer.putalpha(lr)
        img.alpha_composite(layer)
        i = j
    return img.resize((W, H), Image.Resampling.LANCZOS) if ss > 1 else img


# static effects: their shape never changes, only the overall opacity -> rasterise once, scale alpha per frame
STATIC = {"halftone": (0.1, 0.25), "panel": (0.08, 0.15)}


def static_alpha(sp, t):
    return envelope(t, *STATIC[sp["type"]])[1]


# --------------------------------------------------------------------------- CLI
def _cli(argv=None):
    import argparse
    ap = argparse.ArgumentParser(prog="armature_gen fx", description="Write a comic overlay effect as SVG and/or PNG frames. Effects: " + ", ".join(EFFECTS))
    ap.add_argument("type", choices=list(EFFECTS))
    ap.add_argument("-o", "--svg", help="write an SVG (static at --t, or animated with --anim)")
    ap.add_argument("--png", help="write one PNG at --t")
    ap.add_argument("--frames", type=int, default=0, help="write N frames (PNG + SVG) of the whole effect into --dir")
    ap.add_argument("--dir", default="fx_frames")
    ap.add_argument("--size", default="540x960")
    ap.add_argument("--t", type=float, default=0.5, help="time inside the effect, 0..1 (default 0.5)")
    ap.add_argument("--anim", action="store_true", help="SVG with SMIL pop-in/out (needs --duration)")
    ap.add_argument("--duration", type=float, default=0.6)
    ap.add_argument("--set", action="append", default=[], metavar="KEY=VALUE",
                    help="effect option (repeatable): text=POW! pos=0.5,0.4 size=0.4 fill=#ffd400 ...")
    a = ap.parse_args(argv)
    W, H = (int(v) for v in a.size.lower().split("x"))
    spec = {"type": a.type}
    for kv in a.set:
        k, v = kv.split("=", 1)
        if "," in v:
            v = [float(x) if x.replace(".", "").replace("-", "").isdigit() else x for x in v.split(",")]
        else:
            try:
                v = float(v) if v.replace(".", "", 1).replace("-", "", 1).isdigit() else v
            except ValueError:
                pass
        spec[k] = v
    if a.svg:
        pr = build(spec, W, H, 0.5 if a.anim else a.t)
        anim = None
        if a.anim:
            pos = spec.get("pos", [0.5, 0.5])
            anim = {"dur": a.duration, "cx": pos[0] * W, "cy": pos[1] * H}
            pr = build(spec, W, H, 0.5)
        open(a.svg, "w").write(to_svg(pr, W, H, anim))
        print(a.svg)
    if a.png:
        to_pil(build(spec, W, H, a.t), W, H).save(a.png)
        print(a.png)
    if a.frames:
        os.makedirs(a.dir, exist_ok=True)
        for i in range(a.frames):
            tt = i / max(1, a.frames - 1)
            pr = build(spec, W, H, tt)
            to_pil(pr, W, H).save(os.path.join(a.dir, f"{a.type}_{i:03d}.png"))
            open(os.path.join(a.dir, f"{a.type}_{i:03d}.svg"), "w").write(to_svg(pr, W, H))
        print(f"{a.frames} frames -> {a.dir}/")


if __name__ == "__main__":
    _cli()
