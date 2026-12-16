"""CPU version of shaders/cartoon_post.frag (numpy only) - same maths, same parameter names, so a shot rendered offline with
sprite2video --cartoon looks like the game running the shader.   img: (H,W,3|4) uint8 -> same shape uint8.

Stages: ink edges (Sobel on luminance) -> cel bands -> saturation -> [palette snap] -> halftone shadows -> [paper grain] -> ink.
"""
import numpy as np

DEFAULTS = dict(levels=4.0, band_soft=0.06, band_floor=0.35, sat=1.25, ink=1.0, edge_lo=0.45, edge_hi=0.90, ink_color=(0.05, 0.04, 0.08),
                half_period=6.0, half_angle=45.0, half_start=0.5, half_amt=0.55, half_tint=(0.25, 0.20, 0.45),
                paper=0.0, palette=None, edge=True, posterize=True, halftone=True)

# named looks: "comic" is the default; each only overrides what differs
PRESETS = {
    "comic": {},
    "cel": dict(halftone=False, sat=1.35, levels=5),
    "noir": dict(sat=0.0, levels=4, half_amt=0.7, half_tint=(0.1, 0.1, 0.1), ink_color=(0.0, 0.0, 0.0), paper=0.06),
    "pop": dict(sat=1.6, levels=4, band_soft=0.04, half_amt=0.4, half_tint=(0.45, 0.3, 0.7)),
    "ink": dict(posterize=False, halftone=False, sat=1.0, ink=2.0),
}


def smoothstep(e0, e1, x):
    t = np.clip((x - e0) / (e1 - e0), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def resolve(params):
    p = dict(DEFAULTS)
    if isinstance(params, str):
        params = {"preset": params}
    params = dict(params or {})
    p.update(PRESETS.get(params.pop("preset", "comic"), {}))
    p.update(params)
    return p


_GRID = {}


def _halftone_r(H, W, angle, period):
    """Distance of every pixel centre to its halftone-cell centre (cached: it only depends on size/angle/period)."""
    key = (H, W, angle, period)
    if key not in _GRID:
        if len(_GRID) > 4:
            _GRID.clear()
        ys, xs = np.mgrid[0:H, 0:W].astype(np.float32)
        px, py = xs + 0.5, (H - 1 - ys) + 0.5                              # gl_FragCoord: pixel centre, y up
        ang = np.radians(angle)
        rx = (np.cos(ang) * px + np.sin(ang) * py) / period
        ry = (-np.sin(ang) * px + np.cos(ang) * py) / period
        _GRID[key] = np.sqrt((rx - np.floor(rx) - 0.5) ** 2 + (ry - np.floor(ry) - 0.5) ** 2).astype(np.float32)
    return _GRID[key]


def cartoon(img, params=None):
    p = resolve(params)
    a = np.asarray(img)
    H, W = a.shape[:2]
    src = a[..., :3].astype(np.float32) / 255.0
    lum = lambda c: c[..., 0] * 0.299 + c[..., 1] * 0.587 + c[..., 2] * 0.114
    c, l = src.copy(), lum(src)

    edge = np.zeros((H, W), np.float32)
    if p["edge"]:
        k = max(1, int(p["ink"] + 0.5))
        pad = np.pad(l, k, mode="edge")
        S = lambda dy, dx: pad[k + dy:k + dy + H, k + dx:k + dx + W]      # dy>0 = up in GL terms; image y is flipped, see below
        # image rows grow downwards, GL rows upwards: "top" in the shader (+y) is dy = -k here
        tl, t, tr = S(-k, -k), S(-k, 0), S(-k, k)
        ml, mr = S(0, -k), S(0, k)
        bl, b, br = S(k, -k), S(k, 0), S(k, k)
        gx = (tr + 2 * mr + br) - (tl + 2 * ml + bl)
        gy = (tl + 2 * t + tr) - (bl + 2 * b + br)
        edge = smoothstep(p["edge_lo"], p["edge_hi"], np.sqrt(gx * gx + gy * gy))

    lq = l
    if p["posterize"]:
        x = l * p["levels"]
        fr = x - np.floor(x)
        lq = (np.floor(x) + smoothstep(0.5 - p["band_soft"], 0.5 + p["band_soft"], fr)) / p["levels"]
        c = np.clip(c * ((p["band_floor"] + (1.0 - p["band_floor"]) * lq) / np.maximum(l, 0.02))[..., None], 0, 1)

    g = lum(c)[..., None]
    c = np.clip(g + (c - g) * p["sat"], 0, 1)

    if p["palette"] is not None:
        pal = np.asarray(p["palette"], np.float32)
        if pal.max() > 1.5:
            pal = pal / 255.0
        d = ((c[:, :, None, :] - pal[None, None]) ** 2).sum(-1)
        c = pal[d.argmin(-1)]

    if p["halftone"]:
        r = _halftone_r(H, W, p["half_angle"], p["half_period"])
        hd = np.clip(((1.0 - lq) - p["half_start"]) / (1.0 - p["half_start"]), 0, 1)
        radius = 0.7071 * np.sqrt(hd)
        aa = 0.5 / p["half_period"]
        dots = (1.0 - smoothstep(radius - aa, radius + aa, r)) * smoothstep(0.0, 0.05, hd)
        c = c + (c * np.asarray(p["half_tint"], np.float32) - c) * (dots * p["half_amt"])[..., None]

    if p["paper"]:
        rng = np.random.default_rng(7)                                      # not bit-identical to the shader's hash noise
        c = c * (1.0 + (rng.random((H, W), np.float32)[..., None] - 0.5) * p["paper"])

    c = c + (np.asarray(p["ink_color"], np.float32) - c) * edge[..., None]
    out = np.clip(c, 0, 1) * 255.0 + 0.5
    res = a.copy()
    res[..., :3] = out.astype(np.uint8)
    return res
