"""rig2sprites -- the one sprite renderer (delta 180).

For a while there were two: this file (v2) and rig2sprites_v3.py. They were never old-and-new. v2 had the
colour-grading stack, k-means and fixed-palette quantising, the LOD bundles and a full light vector; v3 had the
style presets, matcap shaders, light ramps, AO, ground shadows, halftone and the trimmed / indexed / compressed
atlases. Sixteen flags existed only in v2 and forty only in v3, so whichever you picked, you gave something up,
and `--engine v2|v3` made that a choice nobody should have had to make.

This is both of them. v3's renderer is the body; v2's unique work is ported in (look for the delta 180 block).
Every flag from both still works, including the four v2 spellings v3 renamed -- `--toon`, `--toon-soft`,
`--shade-tint` and `--fps-map` are accepted silently and mapped onto `--cel`, `--cel-soft`, `--shadow-tint` and
`--clip-fps`, so old commands and saved scripts keep running.

rig2sprites_v3 is now a thin alias of this module, so `--engine v3` and anything importing that name get the
same renderer.
"""
import argparse, fnmatch, hashlib, io, json, math, os, struct, sys, types
import numpy as np
from PIL import Image, ImageDraw, ImageFilter

CT = {5120: np.int8, 5121: np.uint8, 5122: np.int16, 5123: np.uint16, 5125: np.uint32, 5126: np.float32}
NC = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}
NAMES8 = ["S", "SE", "E", "NE", "N", "NW", "W", "SW"]
PIVOTS = {"head": "Head", "torso": "Hips", "arm_l": "LeftArm", "arm_r": "RightArm", "leg_l": "LeftUpLeg", "leg_r": "RightUpLeg"}


# ---------------------------------------------------------------- GLB / rig
def quat_mat(q):
    x, y, z, w = q
    return np.array([[1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
                     [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
                     [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]])


def trs(t, q, s):
    m = np.eye(4)
    m[:3, :3] = quat_mat(q) * s
    m[:3, 3] = t
    return m


def part_of(name):
    s = name.replace("mixamorig:", "")
    if s.startswith(("Head", "Neck", "headfront")):
        return "head"
    side = "l" if s.startswith("Left") else "r" if s.startswith("Right") else ""
    if side and any(k in s for k in ("Arm", "Hand", "Shoulder")):
        return "arm_" + side
    if side and any(k in s for k in ("Leg", "Foot", "Toe")):
        return "leg_" + side
    return "torso"


class Rig:
    def __init__(self, path):
        b = open(path, "rb").read()
        jl = struct.unpack("<I", b[12:16])[0]
        self.j = j = json.loads(b[20:20 + jl])
        off = 20 + jl
        self.bin = b[off + 8: off + 8 + struct.unpack("<I", b[off:off + 4])[0]]
        self.nodes = j["nodes"]
        N = len(self.nodes)
        parent = [-1] * N
        for i, n in enumerate(self.nodes):
            for c in n.get("children", []):
                parent[c] = i
        self.parent, self.order = parent, []

        def visit(i):
            self.order.append(i)
            for c in self.nodes[i].get("children", []):
                visit(c)
        for i in range(N):
            if parent[i] < 0:
                visit(i)
        self.rest = [[np.array(n.get("translation", [0, 0, 0]), float), np.array(n.get("rotation", [0, 0, 0, 1]), float),
                      np.array(n.get("scale", [1, 1, 1]), float)] for n in self.nodes]
        sk = j["skins"][0]
        self.joints = sk["joints"]
        self.jnames = [self.nodes[n].get("name", "") for n in self.joints]
        self.ibm = self.acc(sk["inverseBindMatrices"]).reshape(-1, 4, 4).transpose(0, 2, 1)
        ps = [p for m in j["meshes"] for p in m["primitives"]]
        cat = lambda key: np.concatenate([self.acc(p["attributes"][key]) for p in ps])
        base, idx = 0, []
        for p in ps:
            idx.append(self.acc(p["indices"]).astype(np.int64).reshape(-1, 3) + base)
            base += j["accessors"][p["attributes"]["POSITION"]]["count"]
        self.pos, self.nrm, self.uv = cat("POSITION"), cat("NORMAL"), cat("TEXCOORD_0")
        self.jt, self.w, self.tri = cat("JOINTS_0").astype(np.int64), cat("WEIGHTS_0"), np.concatenate(idx)
        self.w = self.w / np.maximum(self.w.sum(1, keepdims=True), 1e-8)
        # armature_gen: one texture per primitive (gear can have its own material); flat colour if no texture
        cache, self.texs, ptex = {}, [], []
        for p in ps:
            mat = j["materials"][p["material"]] if p.get("material") is not None and j.get("materials") else {}
            pbr = mat.get("pbrMetallicRoughness", {})
            key = pbr["baseColorTexture"]["index"] if "baseColorTexture" in pbr else ("flat", tuple(pbr.get("baseColorFactor", [1, 1, 1, 1])[:3]))
            if key not in cache:
                if isinstance(key, tuple):
                    img = np.array([[[min(max(c, 0), 1) * 255 for c in key[1]]]], np.float32)
                else:
                    bv = j["bufferViews"][j["images"][j["textures"][key]["source"]]["bufferView"]]
                    o = bv.get("byteOffset", 0)
                    img = np.asarray(Image.open(io.BytesIO(self.bin[o:o + bv["byteLength"]])).convert("RGB"), np.float32)
                cache[key] = len(self.texs)
                self.texs.append(img)
            ptex.append(cache[key])
        self.tex = self.texs[0]
        self.tri_tex = np.concatenate([np.full(len(i), t, np.int64) for i, t in zip(idx, ptex)])
        self.anims = {}
        for a in j.get("animations", []):
            self.anims[a.get("name", f"anim{len(self.anims)}")] = {
                (c["target"]["node"], c["target"]["path"]): (self.acc(a["samplers"][c["sampler"]]["input"]),
                                                             self.acc(a["samplers"][c["sampler"]]["output"]))
                for c in a["channels"]}
        self.dur = {k: float(max(v[0][-1] for v in ch.values())) for k, ch in self.anims.items()}
        self.part = np.array([part_of(n) for n in self.jnames])[self.jt[np.arange(len(self.jt)), self.w.argmax(1)]]
        self.hips = next((n for n in self.joints if "Hips" in self.nodes[n].get("name", "")), self.joints[0])

    def acc(self, i):
        a = self.j["accessors"][i]
        dt, n = np.dtype(CT[a["componentType"]]), NC[a["type"]]
        bv = self.j["bufferViews"][a["bufferView"]]
        stride = bv.get("byteStride") or dt.itemsize * n
        arr = np.ndarray((a["count"], n), dt, self.bin, bv.get("byteOffset", 0) + a.get("byteOffset", 0), (stride, dt.itemsize))
        if a.get("normalized"):
            arr = arr.astype(np.float32) / np.iinfo(dt).max
        return arr[:, 0].copy() if n == 1 else arr.copy()

    def pose(self, clip, t):
        loc = [[x.copy() for x in r] for r in self.rest]
        slot = {"translation": 0, "rotation": 1, "scale": 2}
        for (n, path), (ts, vs) in self.anims[clip].items():
            k = int(np.clip(np.searchsorted(ts, t, "right") - 1, 0, len(ts) - 1))
            k2 = min(k + 1, len(ts) - 1)
            f = 0.0 if k2 == k else min(max((t - ts[k]) / (ts[k2] - ts[k]), 0), 1)
            a, b = vs[k], vs[k2]
            if path == "rotation":
                b = -b if a @ b < 0 else b
                v = a * (1 - f) + b * f
                v = v / np.linalg.norm(v)
            else:
                v = a * (1 - f) + b * f
            loc[n][slot[path]] = v
        return self.glob(loc)

    def glob(self, loc):
        G = [None] * len(self.nodes)
        for i in self.order:
            L = trs(*loc[i])
            G[i] = L if self.parent[i] < 0 else G[self.parent[i]] @ L
        return G

    def skin(self, G, sel=slice(None)):
        J = np.stack([G[n] @ m for n, m in zip(self.joints, self.ibm)]).astype(np.float32)
        pos, nrm, jt, wt = self.pos[sel], self.nrm[sel], self.jt[sel], self.w[sel]
        p, nr = np.zeros_like(pos), np.zeros_like(nrm)
        for k in range(4):
            Jk = J[jt[:, k]]
            w = wt[:, k, None]
            p += w * (np.einsum("vij,vj->vi", Jk[:, :3, :3], pos) + Jk[:, :3, 3])
            nr += w * np.einsum("vij,vj->vi", Jk[:, :3, :3], nrm)
        return p, nr / np.maximum(np.linalg.norm(nr, axis=1, keepdims=True), 1e-8)

    def model_height(self):
        p, _ = self.skin(self.glob(self.rest))
        return float(p[:, 1].max() - p[:, 1].min())


# ---------------------------------------------------------------- rasterizer
def raster(P, tri, W, H, chunk=3_000_000):
    """P: (V,3) = pixel x, pixel y (down), depth (bigger = nearer). Returns nearest triangle id + barycentrics per pixel."""
    a, b, c = P[tri[:, 0]], P[tri[:, 1]], P[tri[:, 2]]
    den = (b[:, 1] - c[:, 1]) * (a[:, 0] - c[:, 0]) + (c[:, 0] - b[:, 0]) * (a[:, 1] - c[:, 1])
    x0 = np.floor(np.minimum(np.minimum(a[:, 0], b[:, 0]), c[:, 0])).astype(int)
    x1 = np.ceil(np.maximum(np.maximum(a[:, 0], b[:, 0]), c[:, 0])).astype(int)
    y0 = np.floor(np.minimum(np.minimum(a[:, 1], b[:, 1]), c[:, 1])).astype(int)
    y1 = np.ceil(np.maximum(np.maximum(a[:, 1], b[:, 1]), c[:, 1])).astype(int)
    size = np.maximum(x1 - x0, y1 - y0)
    ok = (np.abs(den) > 1e-9) & (x1 >= 0) & (y1 >= 0) & (x0 < W) & (y0 < H)
    fr = []
    lo = 0
    for hi in (2, 4, 8, 16, 32, 64, 10 ** 9):
        ids = np.nonzero(ok & (size > lo) & (size <= hi))[0] if hi < 10 ** 9 else np.nonzero(ok & (size > lo))[0]
        lo = hi
        if not len(ids):
            continue
        k = min(hi, int(size[ids].max())) + 1
        g = np.arange(k)
        step = max(1, chunk // (k * k))
        for s in range(0, len(ids), step):
            i = ids[s:s + step]
            px = x0[i, None, None] + g[None, None, :] + np.zeros((1, k, 1), int)
            py = y0[i, None, None] + g[None, :, None] + np.zeros((1, 1, k), int)
            fx, fy = px + .5, py + .5
            ax, ay, bx, by, cx, cy, d = (v[i, None, None] for v in (a[:, 0], a[:, 1], b[:, 0], b[:, 1], c[:, 0], c[:, 1], den))
            l1 = ((by - cy) * (fx - cx) + (cx - bx) * (fy - cy)) / d
            l2 = ((cy - ay) * (fx - cx) + (ax - cx) * (fy - cy)) / d
            l3 = 1 - l1 - l2
            m = (l1 >= 0) & (l2 >= 0) & (l3 >= 0) & (px >= 0) & (px < W) & (py >= 0) & (py < H)
            ti = np.broadcast_to(i[:, None, None], m.shape)[m]
            l1, l2, l3 = l1[m], l2[m], l3[m]
            z = l1 * a[ti, 2] + l2 * b[ti, 2] + l3 * c[ti, 2]
            fr.append((py[m] * W + px[m], z, ti, l1, l2))
    tid = np.full(W * H, -1, np.int64)
    bary = np.zeros((W * H, 2), np.float32)
    if fr:
        pix, z, ti, l1, l2 = (np.concatenate(v) for v in zip(*fr))
        o = np.lexsort((z, pix))
        pix, ti, l1, l2 = pix[o], ti[o], l1[o], l2[o]
        last = np.r_[pix[1:] != pix[:-1], True]
        tid[pix[last]] = ti[last]
        bary[pix[last]] = np.stack([l1[last], l2[last]], 1)
    return tid.reshape(H, W), bary.reshape(H, W, 2)


LIGHT = np.array([-0.35, 0.65, 0.67]) / np.linalg.norm([-0.35, 0.65, 0.67])
FILL = np.array([0.6, 0.2, 0.77]) / np.linalg.norm([0.6, 0.2, 0.77])


def set_light(lx, ly=0.65, lz=0.67):
    """Key light direction in view space; lx < 0 = from the top-left (default -0.35). lx = 0 lights the sprite from the
    front, which is symmetric: required when 3 of 8 directions are mirrored copies (--mirror), or the light flips sides."""
    global LIGHT, FILL
    # delta 180: v2's --light took the whole vector; v3's --light-x only its x. Both reach here now.
    LIGHT = np.array([lx, ly, lz]) / np.linalg.norm([lx, ly, lz])
    fx = 0.0 if lx == 0 else (0.6 if lx < 0 else -0.6)            # fill light comes from the opposite side
    FILL = np.array([fx, 0.2, 0.77]) / np.linalg.norm([fx, 0.2, 0.77])


# ---- look: smooth (default) | cel | toon-pop. Any individual flag overrides the preset.
# delta 180: grade/quantize/toon_bias/rim_width come from v2, which had no equivalent here. None means "the
# user did not say", so a --style preset or a --grade preset can still fill them in.
STYLE_DEFAULTS = dict(gamma=1.0, lift=0.0, sat=1.0, val=1.0, contrast=1.0, auto_level=None,
                      quantize=0, quantize_colors=None, toon_bias=0.10, rim_width=0.30,
                      cel=0, cel_soft=0.04, cel_shadow=0.55, cel_hi=1.05, shadow_tint=None, rim=0.0, spec=None, pop=1.0,
                      pop_bright=1.0, hue=0.0, palette=0, outline=0, outline_color="#14141e", ink=0.0, ink_depth=0.03,
                      ink_crease=0.55,
                      shader="lambert", matcap="clay", matcap_mix=1.0, shine=48, sky="#c8d7ff", ground="#78695f", ao=0.0,
                      halftone=0.0, light_ramp=None, pixel=0, hard_alpha=False, posterize=0, dither=False,
                      shadow_blob=0.0, shadow_size=0.2)
STYLES = {"smooth": {},
          "cel": dict(cel=3, cel_shadow=0.6, outline=1, outline_color="auto"),
          "toon-pop": dict(cel=3, shadow_tint="#9a86e0", pop=2.8, pop_bright=0.55, palette=14, rim=0.3, spec=0.3,
                           outline=1, outline_color="auto", ink=1.0),
          "realistic": dict(shader="blinn", spec=0.55, rim=0.25, ao=0.7, shadow_blob=0.45),
          "pixel": dict(cel=3, pop=1.8, pop_bright=0.7, palette=12, pixel=3, hard_alpha=True, outline=1, outline_color="auto"),
          "comic": dict(halftone=3, pop=2.2, pop_bright=0.65, palette=10, outline=2, outline_color="#111111", ink=1.5)}


# =====================================================================================================  delta 180
# The v2 renderer's own work, brought across so there is one renderer instead of two.
#
# v2 and v3 were never old-and-new: they were two renderers with overlapping jobs, and 16 flags existed only in
# v2, so choosing either one always cost you something. Everything below is v2 code that v3 had no equivalent
# for -- the colour-grading stack (gamma / lift / saturation / value / contrast / auto-level), k-means and
# fixed-palette quantising, the band helper behind --toon-bias, the grade presets and the LOD bundles. v3's own
# style presets, atlas packing, matcaps, AO and shadows are untouched; nothing here replaces any of them.
#
# _rgb2hsv / _hsv2rgb come across too. v3 has rgb2hsv / hsv2rgb, but they take and return different shapes
# (v3's hsv2rgb takes three arrays, v2's takes one packed one), so grade() keeps the pair it was written against
# instead of being rewritten around another convention and quietly changing what it does.

def _rgb2hsv(c):
    r, g, b = c[..., 0], c[..., 1], c[..., 2]
    mx, mn = c.max(-1), c.min(-1)
    d = mx - mn
    h = np.zeros_like(mx)
    nz = d > 1e-6
    rr, gg, bb = (nz & (mx == r)), (nz & (mx == g) & (mx != r)), (nz & (mx == b) & (mx != r) & (mx != g))
    h[rr] = ((g - b)[rr] / d[rr]) % 6
    h[gg] = (b - r)[gg] / d[gg] + 2
    h[bb] = (r - g)[bb] / d[bb] + 4
    return np.stack([h / 6.0, np.where(mx > 1e-6, d / np.maximum(mx, 1e-6), 0), mx], -1)


def _hsv2rgb(c):
    h, s, v = c[..., 0] % 1.0 * 6.0, c[..., 1], c[..., 2]
    i = np.floor(h).astype(int) % 6
    f = h - np.floor(h)
    p, q, t = v * (1 - s), v * (1 - s * f), v * (1 - s * (1 - f))
    r = np.choose(i, [v, q, p, p, t, v])
    g = np.choose(i, [t, v, v, q, p, p])
    b = np.choose(i, [p, p, t, v, v, q])
    return np.stack([r, g, b], -1)


def grade(img, st):
    """Saturation / contrast / value / hue grade of an (H,W,3) 0-255 image, in row chunks to save memory."""
    out = np.empty_like(img)
    gain, gamma = 1.0, st.get("gamma", 1.0)
    if st.get("auto"):                       # brighten dark textures: the 90th-percentile brightness is brought up to `auto`
        sub = img.reshape(-1, 3)[::max(1, img.shape[0] * img.shape[1] // 20000)]
        p90 = float(np.percentile(sub.max(1) / 255.0, 90))
        gain = float(np.clip(st["auto"] / max(p90, 1e-3), 1.0, 3.5))   # never darken, at most 3.5x
    for y in range(0, img.shape[0], 256):
        hsv = _rgb2hsv(img[y:y + 256] / 255.0)
        hsv[..., 2] = np.clip(hsv[..., 2] * gain, 0, 1) ** gamma
        hsv[..., 0] += st["hue"] / 360.0
        hsv[..., 1] = np.clip(hsv[..., 1] * st["sat"], 0, 1)
        v = (hsv[..., 2] - 0.5) * st["contrast"] + 0.5
        hsv[..., 2] = np.clip(v * st["val"] * (1 - st["lift"]) + st["lift"], 0, 1)
        out[y:y + 256] = np.clip(_hsv2rgb(hsv) * 255.0, 0, 255)
    return out


def kmeans_palette(samples, k, iters=12, seed=1):
    rng = np.random.default_rng(seed)
    u = np.unique(samples.round().astype(np.float32), axis=0)
    k = min(k, len(u))
    cen = [u[rng.integers(len(u))]]
    for _ in range(k - 1):                                # k-means++ seeding
        d = np.min([((samples - c) ** 2).sum(1) for c in cen], 0)
        cen.append(samples[rng.choice(len(samples), p=d / d.sum())] if d.sum() > 0 else u[rng.integers(len(u))])
    cen = np.array(cen, np.float32)
    for _ in range(iters):
        lab = ((samples[:, None, :] - cen[None]) ** 2).sum(2).argmin(1)
        for j in range(k):
            m = lab == j
            if m.any():
                cen[j] = samples[m].mean(0)
    return cen


def snap_to(img, pal):
    out = np.empty_like(img)
    flat, of = img.reshape(-1, 3), out.reshape(-1, 3)
    for y in range(0, len(flat), 200_000):
        c = flat[y:y + 200_000]
        of[y:y + 200_000] = pal[((c[:, None, :] - pal[None]) ** 2).sum(2).argmin(1)]
    return out


def _smooth(x, e0, e1):
    t = np.clip((x - e0) / max(e1 - e0, 1e-6), 0, 1)
    return t * t * (3 - 2 * t)


def band_level(ndl, n, soft):
    """Quantise lighting to n bands (0..1). soft = edge softness as a fraction of one band (0 = hard cel edge)."""
    x = np.clip(ndl, 0, 1)
    if n <= 1:
        return np.ones_like(x)
    lv = np.zeros_like(x)
    w = soft * 0.5 / n
    for k in range(1, n):
        t = k / n
        lv += (x >= t) if w <= 0 else _smooth(x, t - w, t + w)
    return lv / (n - 1)


PALETTES = {   # colour grade applied to the textures once; "tint" = shadow-band colour multiplier
    "pop":    dict(sat=1.60, contrast=1.12, val=1.05, lift=0.05, hue=0.0, tint="#9a8cff", auto=0.90),
    "candy":  dict(sat=1.50, contrast=1.00, val=1.12, lift=0.10, hue=0.0, tint="#ff9ad5", auto=0.92),
    "pastel": dict(sat=0.85, contrast=0.90, val=1.15, lift=0.15, hue=0.0, tint="#b8b0ff", auto=0.92),
    "retro":  dict(sat=1.30, contrast=1.20, val=1.00, lift=0.00, hue=0.0, tint="#8a6a9a", snap=12, auto=0.85),
}


SWATCHES = {   # fixed game-wide palettes for --snap-colors
    "pop": "#ff2e63 #ff6b35 #ffc300 #a6e22e #00c853 #00d1b2 #00b8ff #2979ff #6a3df0 #c13bff #ffffff #cfd8e3 "
           "#5b6478 #1b1f3b #f2a07b #b9694a #6b3a2a",
    "candy": "#ff77c8 #ff9ad5 #ffc4e1 #ffe36e #fff3b0 #9af0c9 #5ee6b8 #8fd3ff #b39dff #d9b8ff #ffffff #e6e0f5 "
             "#7a6f9b #3a2f5a #ffd2b8 #e0a080 #8a5a48",
}


LOD = {   # --lod presets; each only fills in options the user did not set
    "hero":  dict(ppm=128, fps=12, ssaa=3, max_sheet=4096, mirror=False),
    "npc":   dict(ppm=64,  fps=10, ssaa=2, max_sheet=2048, mirror=True),
    "crowd": dict(ppm=40,  fps=6,  ssaa=2, max_sheet=2048, mirror=True),
}


# `--cel` with no number: v2's one-flag toon look. Sentinel rather than a bool so the arg stays an int.
CEL_LOOK = -1


def _palette_arg(v):
    """--palette: a count (v3) or the name of a grade preset (v2). Returns an int or a str."""
    t = str(v).strip()
    if t.lstrip("+-").isdigit():
        return int(t)
    if t.lower() in PALETTES:
        return t.lower()
    raise argparse.ArgumentTypeError(
        f"--palette: a number of colours, or one of {', '.join(sorted(PALETTES))}")


def hexrgb(h):
    h = h.lstrip("#")
    return tuple(int(h[i:i + 2], 16) for i in (0, 2, 4))


def smoothstep(e0, e1, x):
    t = np.clip((x - e0) / (e1 - e0), 0, 1)
    return t * t * (3 - 2 * t)


def rgb2hsv(c):
    mx, mn = c.max(-1), c.min(-1)
    d = np.maximum(mx - mn, 1e-6)
    r, g, b = c[..., 0], c[..., 1], c[..., 2]
    h = np.where(mx == r, ((g - b) / d) % 6, np.where(mx == g, (b - r) / d + 2, (r - g) / d + 4))
    return np.where(mx - mn > 1e-6, h, 0) / 6 % 1, np.where(mx > 1e-6, (mx - mn) / np.maximum(mx, 1e-6), 0), mx


def hsv2rgb(h, s, v):
    i = np.floor(h * 6)
    f = h * 6 - i
    p, q, t = v * (1 - s), v * (1 - f * s), v * (1 - (1 - f) * s)
    i = i.astype(int) % 6
    return np.stack([np.choose(i, [v, q, p, p, t, v]), np.choose(i, [t, v, v, q, p, p]), np.choose(i, [p, p, t, v, v, q])], -1)


def stylize(rig, a):
    """The albedo look. v3's part (pop / brightness / hue / palette) and v2's part (grade, then quantise to a
    k-means or fixed palette) now run on the same textures, in that order: grade first because it works in HSV
    on the real colours, quantise last because it is the thing that throws colours away."""
    g = {"gamma": a.gamma, "hue": a.hue, "sat": a.sat, "val": a.val, "contrast": a.contrast,
         "lift": a.lift, "auto": a.auto_level}
    graded = (a.gamma != 1 or a.sat != 1 or a.val != 1 or a.contrast != 1 or a.lift or a.auto_level)
    quant = bool(a.quantize or a.quantize_colors)
    if a.pop == 1 and a.pop_bright == 1 and not a.hue and not a.palette and not graded and not quant:
        return
    if graded:
        for k, t in enumerate(rig.texs):
            rig.texs[k] = grade(t.astype(np.float32), g)
        rig.tex = rig.texs[0]
    for k, t in enumerate(rig.texs):
        h, s, v = rgb2hsv(t / 255)
        c = hsv2rgb((h + a.hue / 360) % 1, 1 - (1 - s) ** a.pop, np.clip(v ** a.pop_bright, 0, 1)) * 255
        if a.palette and c.shape[0] * c.shape[1] > a.palette:
            im = Image.fromarray(c.round().astype(np.uint8)).quantize(a.palette, method=Image.Quantize.MEDIANCUT, dither=0)
            c = np.asarray(im.convert("RGB"), np.float32)
        rig.texs[k] = c.astype(np.float32)
    rig.tex = rig.texs[0]
    if quant:
        pal = None
        if a.quantize_colors:                               # a fixed, game-wide palette: every character matches
            words = SWATCHES.get(str(a.quantize_colors).lower(), str(a.quantize_colors)).split()
            pal = np.array([hexrgb(w) for w in words if w.startswith("#")], np.float32)
        elif a.quantize:                                    # this character's own N most important colours
            sample = np.concatenate([t.reshape(-1, 3)[::max(1, t.size // 3 // 20000)] for t in rig.texs])
            pal = kmeans_palette(sample.astype(np.float32), int(a.quantize))
        if pal is not None and len(pal):
            for k, t in enumerate(rig.texs):
                rig.texs[k] = snap_to(t.astype(np.float32), pal)
            rig.tex = rig.texs[0]


def box_blur(x, r):
    k = 2 * r + 1
    for ax in (0, 1):
        c = np.cumsum(np.pad(x, [(r + 1, r) if i == ax else (0, 0) for i in range(2)], mode="edge"), axis=ax)
        x = (np.take(c, range(k, c.shape[ax]), axis=ax) - np.take(c, range(0, c.shape[ax] - k), axis=ax)) / k
    return x


def ao_map(m, zz, ext, a):
    """Screen-space ambient occlusion: darken pixels that have nearer surfaces around them (creases, armpits, under chins)."""
    r = max(3, int(min(m.shape) * 0.03))
    wm = box_blur(m.astype(np.float32), r)
    zb = box_blur(zz * m, r) / np.maximum(wm, 1e-4)
    return 1 - a.ao * np.clip((zb - zz) / (0.05 * ext), 0, 1) * m


def ink_lines(out, m, n, zz, ext, a):
    """Inner contour lines where depth jumps or the surface creases (drawn at supersampled resolution)."""
    H, W = m.shape
    nz = np.zeros((H, W, 3), np.float32)
    nz[m] = n
    edge = np.zeros((H, W), bool)
    for dy, dx in ((0, 1), (1, 0)):
        A, B = (slice(0, H - dy), slice(0, W - dx)), (slice(dy, H), slice(dx, W))
        both = m[A] & m[B]
        dz = zz[B] - zz[A]
        crease = both & ((nz[A] * nz[B]).sum(-1) < a.ink_crease)
        gap = both & (np.abs(dz) > a.ink_depth * ext)
        e = np.zeros((H, W), bool)
        e[A] |= crease | (gap & (dz > 0))                 # mark the farther pixel of a depth jump
        e[B] |= crease | (gap & (dz < 0))
        edge |= e
    t = max(1, round(a.ink * a.ssaa * (a.pixel or 1)))
    edge = np.asarray(Image.fromarray(edge.astype(np.uint8) * 255).filter(ImageFilter.MaxFilter(t | 1))) > 0
    edge &= m
    out[edge, :3] = np.array(hexrgb(a.outline_color), np.float32) if a.outline_color != "auto" else out[edge, :3] * 0.25
    return out


def matcap(n, kind):
    """Procedural matcaps: colour from the view-space normal alone (3D 'material' looks). Returns 0..1 RGB."""
    nx, ny, nz = n[:, 0], n[:, 1], n[:, 2]
    h = np.clip(n @ LIGHT * .5 + .5, 0, 1)[:, None]
    if kind == "jade":
        sp = np.clip(n @ (LIGHT + np.array([0, 0, 1.0])) / 1.8, 0, 1)[:, None] ** 30
        return np.array([.16, .6, .42]) * (.35 + .75 * h) + .5 * sp
    if kind == "pearl":
        fr = ((1 - np.clip(nz, 0, 1)) ** 2)[:, None]
        irid = .5 + .5 * np.cos(6.283 * (fr * 1.3 + np.array([0, .33, .67])))
        return np.clip(np.array([.9, .88, .9]) * (.5 + .5 * h) * (1 - .45 * fr) + irid * fr * .75, 0, 1)
    if kind in ("chrome", "gold"):
        ry = 2 * nz * ny                                   # reflected view vector (up component)
        sky = smoothstep(-.25, .55, ry)[:, None]
        env = np.array([.1, .09, .08]) * (1 - sky) + np.array([.72, .86, 1.0]) * sky
        env = env * (1 - .55 * np.exp(-(ry * 5) ** 2))[:, None]            # dark horizon band
        sun = (np.clip(2 * nz * nx * LIGHT[0] + ry * LIGHT[1] + (2 * nz * nz - 1) * LIGHT[2], 0, 1) ** 60)[:, None]
        tint = np.array([1, .78, .34]) if kind == "gold" else np.ones(3)
        return np.clip(env * tint + sun * 1.1, 0, 1)
    return np.array([.8, .75, .7]) * (.3 + .8 * h)                         # clay


def shade(rig, tid, bary, nrm_v, zv, a):
    m = tid >= 0
    t = tid[m]
    w0, w1 = bary[m, 0, None], bary[m, 1, None]
    w2 = 1 - w0 - w1
    ia, ib, ic = (rig.tri[t, k] for k in range(3))
    uv = w0 * rig.uv[ia] + w1 * rig.uv[ib] + w2 * rig.uv[ic]
    col = np.zeros((len(t), 3), np.float32)  # armature_gen: per-triangle texture
    tt = rig.tri_tex[t]
    for k in np.unique(tt):
        mk = tt == k
        th, tw = rig.texs[k].shape[:2]
        col[mk] = rig.texs[k][(np.mod(uv[mk, 1], 1) * (th - 1)).round().astype(int), (np.mod(uv[mk, 0], 1) * (tw - 1)).round().astype(int)]
    n = w0 * nrm_v[ia] + w1 * nrm_v[ib] + w2 * nrm_v[ic]
    n = n / np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1e-8)
    n[n[:, 2] < 0] *= -1
    d = n @ LIGHT
    hl = np.clip(d * .5 + .5, 0, 1)
    banded = a.cel >= 2
    if banded:                                             # hard light bands, softened by cel_soft
        if a.toon_bias:                                    # v2's --toon-bias: + = more of the body lit
            hl = np.clip(hl + float(a.toon_bias) * (1.0 - hl), 0, 1)
        x = hl * a.cel
        k = np.minimum(np.floor(x), a.cel - 1)
        tv = np.clip((k + smoothstep(1 - a.cel_soft, 1, x - k)) / (a.cel - 1), 0, 1)
    else:
        tv = hl
    if a.shader == "matcap":                               # 3D: material look from the normal alone
        rgb = col * (0.45 + 0.55 * np.clip(d, 0, 1))[:, None] * (1 - a.matcap_mix) + matcap(n, a.matcap) * 255 * a.matcap_mix
    else:
        if a.shader == "flat":                             # 2D: unlit albedo
            lit = 1.0
        elif a.light_ramp:                                 # multi-stop toon ramp (shadow -> light colours multiply the albedo)
            stops = np.array([hexrgb(c) for c in a.light_ramp.split(",")], np.float32) / 255
            lit = np.stack([np.interp(tv, np.linspace(0, 1, len(stops)), stops[:, i]) for i in range(3)], 1)
        elif banded:
            lit = np.array(a.shadow_rgb, np.float32) * (1 - tv[:, None]) + a.cel_hi * tv[:, None]
        elif a.shader == "blinn":                          # 3D: sky/ground ambient + key + fill
            up = (n[:, 1] * .5 + .5)[:, None]
            amb = np.array(a.ground_rgb, np.float32) * (1 - up) + np.array(a.sky_rgb, np.float32) * up
            lit = amb * .5 + .75 * np.clip(d, 0, 1)[:, None] + .2 * np.clip(n @ FILL, 0, 1)[:, None]
        else:
            lit = (0.45 + 0.55 * np.clip(d, 0, 1))[:, None]
        rgb = col * lit
        if a.halftone:                                     # 2D: comic dots in the shadows
            ys, xs = np.nonzero(m)
            c = a.halftone * a.ssaa
            u, w = (xs + ys) * .7071 / c, (ys - xs) * .7071 / c
            dots = np.hypot(u % 1 - .5, w % 1 - .5) < np.sqrt(np.clip((0.9 - hl) / 0.7, 0, 1)) * 0.6
            rgb = np.where(dots[:, None], col * np.array(a.shadow_rgb, np.float32), col)
    if a.rim:                                              # rim light on the silhouette edge
        rw = float(getattr(a, "rim_width", 0.30) or 0.30)   # v2's --rim-width; 0.30 reproduces the old .60-.70
        lo = float(np.clip(0.70 - rw / 3.0, 0.0, 0.95))
        rgb = rgb + (255 - rgb) * (smoothstep(lo, .70, 1 - np.clip(n[:, 2], 0, 1)) * a.rim)[:, None]
    if a.spec:                                             # highlight: hard blob for 2D/cel looks, soft Blinn lobe otherwise
        hv = LIGHT + np.array([0, 0, 1.0])
        hv /= np.linalg.norm(hv)
        nh = np.clip(n @ hv, 0, 1)
        k = smoothstep(.45, .55, nh ** 40) if (banded or a.halftone or a.shader == "flat") else nh ** a.shine
        rgb = rgb + (255 - rgb) * (k * a.spec)[:, None]
    zz = ext = None
    if a.ao or a.ink:
        z = w0[:, 0] * zv[ia] + w1[:, 0] * zv[ib] + w2[:, 0] * zv[ic]
        zz = np.zeros(m.shape, np.float32)
        zz[m] = z
        ext = max(float(z.max() - z.min()), 1e-6)
    if a.ao:
        rgb = rgb * ao_map(m, zz, ext, a)[m][:, None]
    out = np.zeros(tid.shape + (4,), np.float32)
    out[m, :3] = np.clip(rgb, 0, 255)
    out[m, 3] = 1
    if a.ink:
        out = ink_lines(out, m, n, zz, ext, a)
    return out


BAYER4 = (np.array([[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]], np.float32) + .5) / 16 - .5


def post(im, a):
    """2D finishing: pixel-art snapping, hard alpha, posterize (+ ordered dither)."""
    W, H = im.size
    if a.pixel and a.pixel > 1:
        n = a.pixel
        small = im.resize((math.ceil(W / n), math.ceil(H / n)), Image.BOX)
        im = small.resize((small.width * n, small.height * n), Image.NEAREST).crop((0, 0, W, H))
    if not (a.hard_alpha or a.posterize):
        return im
    arr = np.array(im)
    if a.posterize:
        L = max(2, a.posterize) - 1
        f = arr[..., :3].astype(np.float32) / 255 * L
        if a.dither:
            f = f + np.tile(BAYER4, (H // 4 + 1, W // 4 + 1))[:H, :W, None]
        arr[..., :3] = (np.floor(f + .5).clip(0, L) / L * 255).astype(np.uint8)
    if a.hard_alpha:
        arr[..., 3] = np.where(arr[..., 3] >= 128, 255, 0)
    return Image.fromarray(arr)


def make_shadow(rig, cam, a):
    """Soft elliptical contact shadow on the floor point (same in every frame of a direction set)."""
    W, H = cam["W"], cam["H"]
    cx, cy = W / 2, H - a.pad_bottom + cam["s"] * cam["ymin"]
    rx = float(a.shadow_size * cam["s"] * rig.model_height())
    ry = max(0.12, math.sin(math.radians(a.elev))) * rx
    lay = Image.new("L", (W, H), 0)
    ImageDraw.Draw(lay).ellipse((cx - rx, cy - ry, cx + rx, cy + ry), fill=int(255 * min(a.shadow_blob, 1)))
    out = Image.new("RGBA", (W, H), (10, 8, 20, 0))
    out.putalpha(lay.filter(ImageFilter.GaussianBlur(float(max(1.0, rx * .22)))))
    return out


def downsample(img, ss):
    H, W = img.shape[0] // ss, img.shape[1] // ss
    a = img[..., 3].reshape(H, ss, W, ss).sum((1, 3))
    rgb = (img[..., :3] * img[..., 3:]).reshape(H, ss, W, ss, 3).sum((1, 3)) / np.maximum(a, 1e-6)[..., None]
    return np.dstack([rgb, a / ss / ss * 255]).clip(0, 255).astype(np.uint8)


def downsample_lanczos(img, ss):
    """Alpha-correct Lanczos downscale of the supersampled render (sharper than the box filter; clipped against ringing)."""
    H, W = img.shape[0] // ss, img.shape[1] // ss
    chans = [img[..., 0] * img[..., 3], img[..., 1] * img[..., 3], img[..., 2] * img[..., 3], img[..., 3]]
    r = [np.asarray(Image.fromarray(np.ascontiguousarray(c, np.float32)).resize((W, H), Image.LANCZOS)) for c in chans]
    al = np.clip(r[3], 0, 1)
    rgb = np.stack(r[:3], -1) / np.maximum(r[3], 1e-6)[..., None]
    rgb = np.where(al[..., None] > 1e-4, rgb, 0)
    return np.dstack([rgb, al * 255]).clip(0, 255).round().astype(np.uint8)


def outline(im, px, color):
    if not px:
        return im
    if color is None:                                      # auto: darkened average sprite colour
        arr = np.asarray(im)
        op = arr[..., 3] > 128
        color = tuple(int(c * .22) for c in arr[op][:, :3].mean(0)) if op.any() else (20, 20, 30)
    big = im.getchannel("A").filter(ImageFilter.MaxFilter(2 * px + 1))
    under = Image.new("RGBA", im.size, color + (255,))
    under.putalpha(big)
    return Image.alpha_composite(under, im)


def view_matrix(yaw, elev):
    y, e = math.radians(yaw), math.radians(elev)
    Ry = np.array([[math.cos(y), 0, math.sin(y)], [0, 1, 0], [-math.sin(y), 0, math.cos(y)]])
    Rx = np.array([[1, 0, 0], [0, math.cos(e), -math.sin(e)], [0, math.sin(e), math.cos(e)]])
    return Rx @ Ry


def dname(yaw):
    return NAMES8[int(round(yaw % 360 / 45)) % 8] if yaw % 45 == 0 else f"a{round(yaw)}"


# ---------------------------------------------------------------- capture
def frame_state(rig, clip, t, hp0, a, sel=slice(None)):
    G = rig.pose(clip, t)
    p, nr = rig.skin(G, sel)
    off = np.zeros(3)
    if not a.root_motion:
        off = G[rig.hips][:3, 3] - hp0
        off[1] = 0
    return p - off, nr, G, off


def clip_fps(a, clip):
    """fps for one clip: first matching --clip-fps pattern (else --fps), times --fps-scale."""
    f = a.fps
    for pat, v in a.clip_fps_map:
        if fnmatch.fnmatchcase(clip.lower(), pat.lower()):
            f = v
            break
    return f * a.fps_scale


def nframes(rig, clip, a):
    return a.frames or max(1, round(rig.dur[clip] * clip_fps(a, clip)))


def dir_plan(a, clip):
    """One entry per direction, in output order: {name, yaw, src, mirror}. With --mirror, directions whose yaw is in
    (180, 360) are not rendered: they are the horizontal flip of the direction at -yaw (src), which needs a left/right
    symmetric direction set (iso 8-way: S SE E NE N + SW W NW mirrored)."""
    ys = [a.yaw0 + k * 360 / a.dirs for k in range(a.dirs)]
    plan = [{"name": dname(y), "yaw": y, "src": k, "mirror": False} for k, y in enumerate(ys)]
    if not (a.mirror and any(fnmatch.fnmatchcase(clip.lower(), p.lower()) for p in a.mirror_clips)):
        return plan
    key = lambda y: round(y % 360, 3) % 360
    pos = {key(y): k for k, y in enumerate(ys)}
    if any(key(-y) not in pos for y in ys):
        if not getattr(a, "_mirror_warned", False):
            print(f"  warning: --mirror needs a left/right symmetric direction set (yaw0 {a.yaw0:g}, {a.dirs} dirs); rendering all directions")
            a._mirror_warned = True
        return plan
    for k, y in enumerate(ys):
        if y % 360 > 180 + 1e-6:
            plan[k].update(mirror=True, src=pos[key(-y)])
    return plan


def make_cam(rig, clips, a):
    """One camera for every clip of this character: same scale, same cell size, same ground line."""
    Rs = [view_matrix(a.yaw0 + k * 360 / a.dirs, a.elev) for k in range(a.dirs)]
    sel = np.arange(0, len(rig.pos), 6)                 # sparse vertex subset is plenty for extents
    xmax, ymin, ymax = 1e-6, 1e9, -1e9
    for clip in clips:
        use = sorted({p["src"] for p in dir_plan(a, clip)})     # mirrored directions have the same |x| extent
        hp0 = rig.pose(clip, 0)[rig.hips][:3, 3]
        n = nframes(rig, clip, a)
        for f in range(n):
            p = frame_state(rig, clip, f * rig.dur[clip] / n, hp0, a, sel)[0]
            for k in use:
                q = p @ Rs[k].T
                xmax, ymin, ymax = max(xmax, np.abs(q[:, 0]).max()), min(ymin, q[:, 1].min()), max(ymax, q[:, 1].max())
    mh = rig.model_height()
    room = lambda sc: math.ceil(a.shadow_size * sc * mh * (max(.12, math.sin(math.radians(a.elev))) + .22)) if a.shadow_blob else 0
    a.pad_bottom = a.pad                                 # extra room under the feet when a ground shadow is baked in
    if a.height:                                         # world-scale mode: fixed pixels per metre
        s = a.ppm * a.height / mh
        a.pad_bottom = a.pad + room(s)
        W, H = a.size or (math.ceil((2 * xmax * s + 2 * a.pad) / a.snap) * a.snap,
                          math.ceil(((ymax - ymin) * s + a.pad + a.pad_bottom) / a.snap) * a.snap)
    else:                                                # fit mode: scale to fill the cell
        W, H = a.size or (128, 128)
        s = min((W - 2 * a.pad) / (2 * xmax), (H - 2 * a.pad) / (ymax - ymin))
        a.pad_bottom = a.pad + room(s)
        s = min((W - 2 * a.pad) / (2 * xmax), (H - a.pad - a.pad_bottom) / (ymax - ymin))
    return {"Rs": Rs, "s": s, "ymin": ymin, "W": W, "H": H}


# ---------------------------------------------------------------- frame prep: edge bleed, trim, dedupe
class Frame:
    """One rendered frame as stored in an atlas: uint8 RGBA pixels + where they sit inside the original W x H cell."""
    __slots__ = ("arr", "ox", "oy", "_key")

    def __init__(self, arr, ox=0, oy=0):
        self.arr, self.ox, self.oy, self._key = arr, ox, oy, None

    h = property(lambda s: s.arr.shape[0])
    w = property(lambda s: s.arr.shape[1])

    def key(self):
        if self._key is None:
            self._key = (self.arr.shape, hashlib.md5(self.arr.tobytes()).digest())
        return self._key


def bleed_edges(arr, n):
    """Give fully transparent pixels a sensible colour. The first n pixels around every sprite edge get the average
    colour of their already-coloured neighbours (so bilinear filtering and block compression never blend in black);
    everything farther out gets the sprite's mean colour (so mipmaps don't darken either). Alpha is untouched.
    Returns (array, mean_rgb)."""
    H, W = arr.shape[:2]
    known = arr[..., 3] > 0
    if not known.any():
        return arr, np.zeros(3, np.uint8)
    a = arr[..., 3:].astype(np.float32)
    mean = (arr[..., :3] * a).reshape(-1, 3).sum(0) / a.sum()
    rgb = arr[..., :3].astype(np.float32)
    done = known.copy()                                        # pixels whose colour is meaningful
    for _ in range(n):
        k = np.pad(done.astype(np.float32), 1)
        kr = np.pad(rgb * done[..., None], ((1, 1), (1, 1), (0, 0)))
        S, C = np.zeros_like(rgb), np.zeros((H, W), np.float32)
        for dy in (0, 1, 2):
            for dx in (0, 1, 2):
                if dy == 1 and dx == 1:
                    continue
                C += k[dy:dy + H, dx:dx + W]
                S += kr[dy:dy + H, dx:dx + W]
        new = ~done & (C > 0)
        rgb[new] = S[new] / C[new, None]
        done |= new
    rgb[~done] = mean
    out = arr.copy()
    out[..., :3] = rgb.round().astype(np.uint8)
    return out, mean.round().astype(np.uint8)


def make_frame(im, a):
    """Rendered cell (PIL RGBA) -> Frame: optional edge bleed, optional trim to the sprite's bounding box (+ bleed margin)."""
    arr = np.array(im)
    H, W = arr.shape[:2]
    if a.trim and a.trim_alpha:
        arr[arr[..., 3] <= a.trim_alpha, 3] = 0              # faint shadow tails would only inflate the rect
    m, mean = a.bleed_eff, None
    if m:
        arr, mean = bleed_edges(arr, m)
    if not a.trim:
        return Frame(arr)
    ys, xs = np.nonzero(arr[..., 3])
    if not len(xs):                                           # nothing visible: keep a 1 px placeholder
        x0, y0, x1, y1 = 0, 0, 1, 1
    else:
        x0, x1 = max(0, xs.min() - m), min(W, xs.max() + 1 + m)
        y0, y1 = max(0, ys.min() - m), min(H, ys.max() + 1 + m)
    crop = arr[y0:y1, x0:x1]
    ph, pw = (-crop.shape[0]) % a.align, (-crop.shape[1]) % a.align      # block alignment: no 4x4 / 6x6 block spans two frames
    if ph or pw:
        pad = np.zeros((crop.shape[0] + ph, crop.shape[1] + pw, 4), np.uint8)
        if mean is not None:
            pad[..., :3] = mean
        pad[:crop.shape[0], :crop.shape[1]] = crop
        crop = pad
    return Frame(np.ascontiguousarray(crop), int(x0), int(y0))


def flip_cell(c, W):
    """Cell entry of the horizontally mirrored copy (same pixels, drawn flipped about the cell's centre line)."""
    if len(c) == 3:
        return list(c)
    p, x, y, w, h, ox, oy = c
    return [p, x, y, w, h, W - (ox + w), oy]

# ---------------------------------------------------------------- atlas packing
class MaxRects:
    """MaxRects bin packer (best short side fit). Positions stay multiples of the item sizes' common unit."""

    def __init__(self, w, h):
        self.free = [(0, 0, w, h)]

    def place(self, rw, rh):
        best, bk = None, None
        for x, y, w, h in self.free:
            if rw <= w and rh <= h:
                k = (min(w - rw, h - rh), max(w - rw, h - rh), y, x)
                if bk is None or k < bk:
                    bk, best = k, (x, y)
        if best is None:
            return None
        x, y = best
        nf = []
        for fx, fy, fw, fh in self.free:
            if x >= fx + fw or x + rw <= fx or y >= fy + fh or y + rh <= fy:
                nf.append((fx, fy, fw, fh))
                continue
            if x > fx:
                nf.append((fx, fy, x - fx, fh))
            if x + rw < fx + fw:
                nf.append((x + rw, fy, fx + fw - x - rw, fh))
            if y > fy:
                nf.append((fx, fy, fw, y - fy))
            if y + rh < fy + fh:
                nf.append((fx, y + rh, fw, fy + fh - y - rh))
        nf.sort(key=lambda r: -r[2] * r[3])                   # drop free rects fully inside another
        keep = []
        for r in nf:
            if not any(k[0] <= r[0] and k[1] <= r[1] and k[0] + k[2] >= r[0] + r[2] and k[1] + k[3] >= r[1] + r[3] for k in keep):
                keep.append(r)
        self.free = keep
        return x, y


def next_pow2(v):
    return 1 << max(0, int(v) - 1).bit_length()


def floor_pow2(v):
    return 1 << (int(v).bit_length() - 1)


def round_dims(w, h, a):
    if a.pot:
        return next_pow2(w), next_pow2(h)
    m = a.page_mult
    return -(-w // m) * m, -(-h // m) * m


def eff_max(a):
    return floor_pow2(a.max_sheet) if a.pot else a.max_sheet


def pack_rects(sizes, a):
    """sizes: [(w, h)] -> ([(page, x, y)], [(page_w, page_h)]). Smallest single page that fits (pot / block-aligned if
    asked), else full --max-sheet pages plus a tight last page."""
    M = eff_max(a)
    sp = 0 if a.align > 1 else a.spacing                      # block-aligned rects already isolate each other
    items = [(w + sp, h + sp) for w, h in sizes]
    for (w, h), (ow, oh) in zip(items, sizes):
        if w > M or h > M:
            sys.exit(f"a trimmed frame is {ow}x{oh}px, larger than --max-sheet {a.max_sheet}; lower --ppm / --size or raise --max-sheet")
    order = sorted(range(len(items)), key=lambda i: (-max(items[i]), -items[i][0] * items[i][1]))
    pos, pages, remaining = [None] * len(items), [], order

    def try_pack(idx, w, h):
        mr, out = MaxRects(w, h), {}
        for i in idx:
            r = mr.place(*items[i])
            if r is None:
                return None, [j for j in idx if j not in out]
            out[i] = r
        return out, []

    def candidates(area):
        if a.pot:
            vals = [1 << e for e in range(3, 20) if (1 << e) <= M]
        else:
            step = a.align * max(1, 32 // a.align)
            vals = list(range(step, M + 1, step))
        c = [(w, h) for w in vals for h in vals if w * h >= area and max(w, h) <= 4 * min(w, h)]
        return sorted(c, key=lambda s: (s[0] * s[1], abs(s[0] - s[1])))

    while remaining:
        area = sum(items[i][0] * items[i][1] for i in remaining)
        done = False
        if area <= 0.92 * M * M:                               # worth looking for a smaller page
            for w, h in candidates(area * 1.02)[:60]:
                out, _ = try_pack(remaining, w, h)
                if out is not None:
                    for i, (x, y) in out.items():
                        pos[i] = (len(pages), x, y)
                    pages.append((w, h))
                    remaining, done = [], True
                    break
        if done:
            break
        mr, left = MaxRects(M, M), []                          # fill one full page, continue with the leftovers
        for i in remaining:
            r = mr.place(*items[i])
            if r is None:
                left.append(i)
            else:
                pos[i] = (len(pages), r[0], r[1])
        pages.append((M, M))
        remaining = left
    # tighten each page to what it uses
    for p in range(len(pages)):
        used_w = max((pos[i][1] + items[i][0] for i in range(len(items)) if pos[i][0] == p), default=1)
        used_h = max((pos[i][2] + items[i][1] for i in range(len(items)) if pos[i][0] == p), default=1)
        pages[p] = round_dims(used_w, used_h, a)
    return [(p, x, y) for p, x, y in pos], pages


def pack_group(fb, rdirs, n, W, H, a):
    """fb: {direction index: [Frame x n]} -> (cells {di: [cell x n]}, [page arrays], grid_cols or None).
    cell = [page, x, y] (grid) or [page, x, y, w, h, ox, oy] (trimmed)."""
    if a.trim:
        uniq, kid, ids = [], {}, {}
        for di in rdirs:
            for f, fr in enumerate(fb[di]):
                k = fr.key() if a.dedupe else (di, f)
                if k not in kid:
                    kid[k] = len(uniq)
                    uniq.append(fr)
                ids[(di, f)] = kid[k]
        pos, psz = pack_rects([(fr.w, fr.h) for fr in uniq], a)
        pages = [np.zeros((h, w, 4), np.uint8) for w, h in psz]
        for fr, (p, x, y) in zip(uniq, pos):
            pages[p][y:y + fr.h, x:x + fr.w] = fr.arr
        cells = {}
        for di in rdirs:
            cells[di] = []
            for f, fr in enumerate(fb[di]):
                p, x, y = pos[ids[(di, f)]]
                u = uniq[ids[(di, f)]]
                cells[di].append([p, x, y, u.w, u.h, fr.ox, fr.oy])
        return cells, pages, None
    M = eff_max(a)
    if W > M or H > M:
        sys.exit(f"cell {W}x{H} is larger than --max-sheet {a.max_sheet}; lower --ppm or raise --max-sheet")
    cols = a.cols or max(1, min(n, M // W))
    rpd, rpp = math.ceil(n / cols), max(1, M // H)
    total = len(rdirs) * rpd
    psz = [round_dims(cols * W, min(rpp, total - p * rpp) * H, a) for p in range(math.ceil(total / rpp))]
    pages = [np.zeros((h, w, 4), np.uint8) for w, h in psz]
    cells = {}
    for ri, di in enumerate(rdirs):
        cells[di] = []
        for f in range(n):
            row, col = ri * rpd + f // cols, f % cols
            p, x, y = row // rpp, col * W, (row % rpp) * H
            pages[p][y:y + H, x:x + W] = fb[di][f].arr
            cells[di].append([p, x, y])
    return cells, pages, cols


# ---------------------------------------------------------------- page formats: rgba8 | rgba4444 | indexed | indexed-alpha
def to4444(arr, a):
    f = arr.astype(np.float32) / 255 * 15
    if a.dither:                                               # ordered dither on colour only (hard alpha stays exact)
        H, W = arr.shape[:2]
        f[..., :3] += np.tile(BAYER4, (H // 4 + 1, W // 4 + 1))[:H, :W, None]
    return (np.floor(f + .5).clip(0, 15) * 17).astype(np.uint8)


def sample_opaque(arr, a, cap=60000):
    m = arr[..., 3] >= (128 if a.format == "indexed" else 8)
    px = arr[m][:, :3]
    if len(px) > cap:
        px = px[np.random.default_rng(len(px)).choice(len(px), cap, replace=False)]
    return px


def build_palette(samples, a):
    """Shared palette for every sheet of a character, from pixels sampled across all pages."""
    px = np.concatenate(samples) if samples else np.zeros((1, 3), np.uint8)
    K = min(a.colors, 255 if a.format == "indexed" else 256)
    packed = (px[:, 0].astype(np.int64) << 16) | (px[:, 1].astype(np.int64) << 8) | px[:, 2]
    uq = np.unique(packed)
    if len(uq) <= K:                                           # flat looks (--palette / pixel / comic) often fit exactly
        cols = np.stack([(uq >> 16) & 255, (uq >> 8) & 255, uq & 255], 1).astype(np.uint8)
    else:
        q = Image.fromarray(px.reshape(-1, 1, 3)).quantize(K, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE)
        n = len(q.getcolors())
        cols = np.array(q.getpalette()[:3 * n], np.uint8).reshape(-1, 3)
    return palette_from_colors(cols, a.format)


def palette_from_colors(cols, fmt):
    off = 1 if fmt == "indexed" else 0
    pal = np.zeros((256, 4), np.uint8)
    pal[off:off + len(cols), :3] = cols
    pal[off:off + len(cols), 3] = 255
    return {"cols": cols, "offset": off, "pal256": pal, "format": fmt}


def nearest_index(rgb, cols):
    """Index of the nearest palette colour for every pixel (exact, chunked over the page's unique colours)."""
    p = (rgb[..., 0].astype(np.int64) << 16) | (rgb[..., 1].astype(np.int64) << 8) | rgb[..., 2]
    uq, inv, cnt = np.unique(p.ravel(), return_inverse=True, return_counts=True)
    u = np.stack([(uq >> 16) & 255, (uq >> 8) & 255, uq & 255], 1).astype(np.int32)
    c = cols.astype(np.int32)
    idx, err = np.empty(len(u), np.int32), np.empty(len(u), np.float32)
    for s in range(0, len(u), 4096):
        d = ((u[s:s + 4096, None, :] - c[None]) ** 2).sum(-1)
        j = d.argmin(1)
        idx[s:s + 4096], err[s:s + 4096] = j, np.sqrt(d[np.arange(len(j)), j])
    return idx[inv].reshape(rgb.shape[:2]), err, cnt


def save_indexed(arr, path, pal, st):
    off = pal["offset"]
    alpha = arr[..., 3]
    vis = alpha >= 128 if pal["format"] == "indexed" else alpha > 0
    idx = np.zeros(alpha.shape, np.uint8)
    if vis.any():
        j, err, cnt = nearest_index(arr[vis][:, None, :3], pal["cols"])
        idx[vis] = (j[:, 0] + off).astype(np.uint8)
        st.qerr[0] += float((err * cnt).sum())
        st.qerr[1] += int(cnt.sum())
        st.qerr[2] = max(st.qerr[2], float(err.max()))
    H, W = alpha.shape
    if pal["format"] == "indexed":
        im = Image.frombytes("P", (W, H), idx.tobytes())
        im.putpalette(pal["pal256"][:, :3].reshape(-1).tolist())
        im.save(path, transparency=0, compress_level=4)
    else:
        Image.fromarray(np.dstack([idx, alpha])).save(path, compress_level=4)


def parse_variant(spec, cols, tol):
    """Recolour a palette: comma-separated items  hue:DEG  sat:X  val:X  #src>#dst  (hue-range swap that keeps the shading)."""
    h, s, v = rgb2hsv(cols.astype(np.float32) / 255)
    for item in spec.split(","):
        item = item.strip()
        if not item:
            continue
        if ">" in item:
            (sr, sg, sb), (dr, dg, db) = (hexrgb(t) for t in item.split(">"))
            hs, ss, vs = (float(x[0]) for x in rgb2hsv(np.array([[sr, sg, sb]], np.float32) / 255))
            hd, sd, vd = (float(x[0]) for x in rgb2hsv(np.array([[dr, dg, db]], np.float32) / 255))
            dist = np.abs((h - hs + .5) % 1 - .5)
            sel = (dist < tol / 360) & (s > .12) if ss > .12 else (s <= .12)         # grey source swaps greys
            h = np.where(sel, (h + (hd - hs)) % 1, h)
            s = np.where(sel, np.clip(s * np.clip(sd / max(ss, .05), .3, 3), 0, 1), s)
            v = np.where(sel, np.clip(v * np.clip(vd / max(vs, .05), .3, 3), 0, 1), v)
        else:
            k, _, val = item.partition(":")
            x = float(val)
            if k == "hue":
                h = (h + x / 360) % 1
            elif k == "sat":
                s = np.clip(s * x, 0, 1)
            elif k == "val":
                v = np.clip(v * x, 0, 1)
            else:
                sys.exit(f"--variant: unknown item '{item}' (use hue:DEG, sat:X, val:X or #src>#dst)")
    return (hsv2rgb(h, s, v) * 255).round().clip(0, 255).astype(np.uint8)


def write_palettes(pal, a, outdir):
    def strip(p256, name):
        Image.fromarray(p256.reshape(1, 256, 4)).save(os.path.join(outdir, name))
    strip(pal["pal256"], "palette.png")
    variants = {}
    for name, spec in a.variant_specs.items():
        v = palette_from_colors(parse_variant(spec, pal["cols"], a.variant_tol), pal["format"])
        strip(v["pal256"], f"palette_{name}.png")
        variants[name] = f"palette_{name}.png"
    json.dump({"format": pal["format"], "count": int(len(pal["cols"])), "index_offset": pal["offset"],
               "transparent_index": 0 if pal["format"] == "indexed" else None, "file": "palette.png", "variants": variants,
               "colors": pal["cols"].tolist()}, open(os.path.join(outdir, "palette.json"), "w"))


def load_palette(outdir, fmt):
    p = os.path.join(outdir, "palette.json")
    if not os.path.exists(p):
        return None
    j = json.load(open(p))
    return palette_from_colors(np.array(j["colors"], np.uint8), fmt) if j.get("format") == fmt else None


# ---------------------------------------------------------------- GPU texture compression (optional encoders)
ASTC_GL = {(4, 4): 0x93B0, (5, 4): 0x93B1, (5, 5): 0x93B2, (6, 5): 0x93B3, (6, 6): 0x93B4, (8, 5): 0x93B5, (8, 6): 0x93B6,
           (8, 8): 0x93B7, (10, 5): 0x93B8, (10, 6): 0x93B9, (10, 8): 0x93BA, (10, 10): 0x93BB, (12, 10): 0x93BC, (12, 12): 0x93BD}


def parse_compress(spec):
    out = []
    for item in [s.strip().lower() for s in spec.split(",") if s.strip()]:
        kind, _, arg = item.partition(":")
        if kind == "astc":
            bx, by = (int(v) for v in (arg or "6x6").split("x"))
            if (bx, by) not in ASTC_GL:
                sys.exit(f"--compress: ASTC block {bx}x{by} is not a valid size (4x4 5x4 5x5 6x5 6x6 8x5 8x6 8x8 10x5 10x6 10x8 10x10 12x10 12x12)")
            out.append(("astc", (bx, by)))
        elif kind == "bc7":
            out.append(("bc7", None))
        else:
            sys.exit(f"--compress: unknown format '{item}' (astc[:6x6], bc7)")
    return out


def ktx1(data, w, h, gl_internal):
    hdr = b"\xabKTX 11\xbb\r\n\x1a\n" + struct.pack("<13I", 0x04030201, 0, 1, 0, gl_internal, 0x1908, w, h, 0, 0, 1, 1, 0)
    return hdr + struct.pack("<I", len(data)) + data


def dds_bc7(data, w, h):
    flags = 0x1 | 0x2 | 0x4 | 0x1000 | 0x80000                 # CAPS | HEIGHT | WIDTH | PIXELFORMAT | LINEARSIZE
    hdr = b"DDS " + struct.pack("<7I11I", 124, flags, h, w, len(data), 0, 1, *([0] * 11))
    hdr += struct.pack("<2I4s5I", 32, 0x4, b"DX10", 0, 0, 0, 0, 0) + struct.pack("<5I", 0x1000, 0, 0, 0, 0)
    return hdr + struct.pack("<5I", 98, 3, 0, 1, 1) + data     # DXGI_FORMAT_BC7_UNORM, texture2D, array 1, straight alpha


def compress_page(arr, stem, a, st):
    """Write .ktx (ASTC) / .dds (BC7) next to the PNG page. Returns {kind: filename}. Needs the optional astc-encoder-py
    / etcpak packages; without them it says so once and the PNG pages are still written."""
    out, (h, w) = {}, arr.shape[:2]
    for kind, blk in a.compress_kinds:
        try:
            if kind == "astc":
                import astc_encoder as AE
                key = ("astc", blk)
                if key not in st.enc:
                    q = {"fast": AE.ASTCQualityPreset.FAST, "medium": AE.ASTCQualityPreset.MEDIUM, "thorough": AE.ASTCQualityPreset.THOROUGH}[a.compress_quality]
                    st.enc[key] = AE.ASTCContext(AE.ASTCConfig(AE.ASTCProfile.LDR, blk[0], blk[1], 1, q))
                img = AE.ASTCImage(AE.ASTCType.U8, w, h, 1, arr.tobytes())
                data = st.enc[key].compress(img, AE.ASTCSwizzle.from_str("RGBA"))
                fn = f"{stem}.ktx"
                open(fn, "wb").write(ktx1(data, w, h, ASTC_GL[blk]))
                out[f"astc{blk[0]}x{blk[1]}"] = os.path.basename(fn)
            else:
                import etcpak
                data = etcpak.compress_bc7(arr.tobytes(), w, h)
                fn = f"{stem}.dds"
                open(fn, "wb").write(dds_bc7(data, w, h))
                out["bc7"] = os.path.basename(fn)
        except ImportError:
            if kind not in st.warned:
                st.warned.add(kind)
                print(f"  warning: --compress {kind} needs `pip install {'astc-encoder-py' if kind == 'astc' else 'etcpak'}`; PNG pages written, compressed copies skipped")
    return out


# ---------------------------------------------------------------- memory report
def mem_formats(pages):
    r = {k: 0 for k in ("rgba8", "rgba4444", "index8", "astc4x4", "astc6x6", "astc8x8", "bc7")}
    for w, h in pages:
        r["rgba8"] += w * h * 4
        r["rgba4444"] += w * h * 2
        r["index8"] += w * h
        r["bc7"] += -(-w // 4) * -(-h // 4) * 16
        for k, (bx, by) in (("astc4x4", (4, 4)), ("astc6x6", (6, 6)), ("astc8x8", (8, 8))):
            r[k] += -(-w // bx) * -(-h // by) * 16
    return r


def baseline_bytes(a, W, H, n):
    """What the plain grid sheet (all directions, RGBA8, no trim) of this clip costs in texture memory."""
    cols = a.cols or max(1, min(n, a.max_sheet // W))
    rpd, rpp = math.ceil(n / cols), max(1, a.max_sheet // H)
    total = a.dirs * rpd
    return sum(cols * W * min(rpp, total - p * rpp) * H * 4 for p in range(math.ceil(total / rpp)))


def pct(new, old):
    d = 100 * (1 - new / old)
    return f"{d:.0f}% less" if d >= 0 else f"{-d:.0f}% more"


def mb(v):
    return f"{v / 1048576:.1f} MB" if v >= 104858 else f"{v / 1024:.0f} KB"

# ---------------------------------------------------------------- capture
def save_gif_frames(frames, path, fps):
    try:
        from sheet2gif import save_gif
        return save_gif(frames, path, fps)
    except ImportError:                                        # sheet2gif.py not next to this file: plain Pillow GIF
        ps = []
        for im in frames:
            q = im.convert("RGB").quantize(255, dither=Image.Dither.NONE)
            idx = np.array(q)
            idx[np.array(im)[..., 3] < 128] = 255
            p = Image.frombytes("P", q.size, idx.tobytes())
            pal = (q.getpalette() or [])[:765]
            p.putpalette(pal + [0] * (765 - len(pal)) + [0, 0, 0])
            ps.append(p)
        ps[0].save(path, save_all=True, append_images=ps[1:], duration=max(20, int(1000 / fps)), loop=0, transparency=255, disposal=2)


def write_page(arr, path, a, st):
    """One atlas page -> disk in the chosen format (+ GPU-compressed copies). Returns {kind: filename} of compressed copies."""
    if a.format == "rgba4444":
        arr = to4444(arr, a)
    if a.format in ("indexed", "indexed-alpha"):
        if st.palette is None:                                  # palette is shared by every clip: build it once all are rendered
            st.samples.append(sample_opaque(arr, a))
            st.pending.append(path)
            Image.fromarray(arr).save(path, compress_level=1)
        else:
            save_indexed(arr, path, st.palette, st)
        return {}
    Image.fromarray(arr).save(path, compress_level=4)
    return compress_page(arr, os.path.splitext(path)[0], a, st) if a.compress_kinds else {}


def capture(rig, clip, a, cam, outdir, st):
    W, H, s, ss = cam["W"], cam["H"], cam["s"], a.ssaa
    fps, n = clip_fps(a, clip), nframes(rig, clip, a)
    plan = dir_plan(a, clip)
    rdirs = sorted({p["src"] for p in plan})                    # directions that are actually rendered
    hp0 = rig.pose(clip, 0)[rig.hips][:3, 3]
    V, N, JP = [], [], []
    for f in range(n):
        p, nr, G, off = frame_state(rig, clip, f * rig.dur[clip] / n, hp0, a)
        V.append(p)
        N.append(nr.astype(np.float16))
        JP.append({nm: G[nd][:3, 3] - off for nm, nd in zip(rig.jnames, rig.joints)})
    to_px = lambda q: np.stack([(W / 2 + s * q[..., 0]) * ss, (H - a.pad_bottom - s * (q[..., 1] - cam["ymin"])) * ss], -1)
    groups = ["all"] + (sorted(set(rig.part)) if a.parts else [])
    tri_part = rig.part[rig.tri]
    tri_part = np.where((tri_part[:, 0] == tri_part[:, 1]) | (tri_part[:, 0] == tri_part[:, 2]), tri_part[:, 0], tri_part[:, 1])
    tri_ids = {g: np.arange(len(rig.tri))[tri_part == g] if g != "all" else np.arange(len(rig.tri)) for g in groups}
    down = downsample_lanczos if a.downscale == "lanczos" else downsample
    shadow = make_shadow(rig, cam, a) if a.shadow_blob else None
    frames = {g: {di: [] for di in rdirs} for g in groups}
    pmeta = {g: {di: [None] * n for di in rdirs} for g in groups if g != "all"}
    for di in rdirs:
        R, gif = cam["Rs"][di], []
        for f in range(n):
            q = V[f] @ R.T
            P = np.concatenate([to_px(q), q[:, 2:3]], 1)
            nv = N[f].astype(np.float32) @ R.T
            for g in groups:
                tri = rig.tri[tri_ids[g]]
                if not len(tri):
                    continue
                tid, bary = raster(P, tri, W * ss, H * ss)
                tid = np.where(tid >= 0, tri_ids[g][np.maximum(tid, 0)], -1)
                im = post(Image.fromarray(down(shade(rig, tid, bary, nv, q[:, 2], a), ss)), a)
                if g == "all":
                    im = outline(im, a.outline * (a.pixel or 1), a.outline_rgb)
                    if shadow is not None:
                        im = Image.alpha_composite(shadow, im)
                    gif.append(im)
                else:
                    pv = to_px(JP[f]["mixamorig:" + PIVOTS[g]] @ R.T) / ss
                    pmeta[g][di][f] = {"pivot": [round(float(pv[0]), 1), round(float(pv[1]), 1)],
                                       "depth": round(float(q[rig.part == g, 2].mean()), 3)}
                frames[g][di].append(make_frame(im, a))
        if a.gif:
            sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
            save_gif_frames(gif, os.path.join(outdir, f"{clip}_{plan[di]['name']}.gif"), fps)
            for pl in plan:                                     # mirrored directions: the same frames, flipped
                if pl["mirror"] and pl["src"] == di:
                    save_gif_frames([g_.transpose(Image.Transpose.FLIP_LEFT_RIGHT) for g_ in gif],
                                    os.path.join(outdir, f"{clip}_{pl['name']}.gif"), fps)
    # ---- pack + write every group
    files, comp, psizes, cells_g, cols = {}, {}, {}, {}, None
    for g in groups:
        cells, pages, c = pack_group(frames[g], rdirs, n, W, H, a)
        cells_g[g], cols = cells, (c if g == "all" else cols)
        suffix = "" if g == "all" else f"_{g}"
        names = [clip + suffix + (f"_p{p}" if len(pages) > 1 else "") + ".png" for p in range(len(pages))]
        for p, (arr, fn) in enumerate(zip(pages, names)):
            for kind, cf in write_page(arr, os.path.join(outdir, fn), a, st).items():
                comp.setdefault(kind, {}).setdefault(g, []).append(cf)
        files[g], psizes[g] = names, [[int(x.shape[1]), int(x.shape[0])] for x in pages]
        del frames[g]
    # ---- metadata in output direction order (mirrored directions point at their source's pixels)
    dirs_meta = []
    for pl in plan:
        cells = [flip_cell(c, W) for c in cells_g["all"][pl["src"]]] if pl["mirror"] else cells_g["all"][pl["src"]]
        d = {"name": pl["name"], "yaw": pl["yaw"], "cells": cells}
        if pl["mirror"]:
            d.update(mirror_of=plan[pl["src"]]["name"], flip_x=True)
        dirs_meta.append(d)
    parts_meta = {}
    for g in pmeta:
        parts_meta[g] = []
        for pl in plan:
            row = []
            for f in range(n):
                e = dict(pmeta[g][pl["src"]][f])
                if a.trim:
                    c = cells_g[g][pl["src"]][f]
                    e["cell"] = flip_cell(c, W) if pl["mirror"] else c
                if pl["mirror"]:
                    e["pivot"] = [round(W - e["pivot"][0], 1), e["pivot"][1]]
                row.append(e)
            parts_meta[g].append(row)
    allp = [tuple(x) for g in groups for x in psizes[g]]
    mem = mem_formats(allp)
    for kind, blk in a.compress_kinds:                          # sizes for block shapes beyond the 4x4 / 6x6 / 8x8 defaults
        if kind == "astc" and f"astc{blk[0]}x{blk[1]}" not in mem:
            mem[f"astc{blk[0]}x{blk[1]}"] = sum(-(-w // blk[0]) * -(-h // blk[1]) * 16 for w, h in allp)
    chosen = {"rgba8": mem["rgba8"], "rgba4444": mem["rgba4444"], "indexed": mem["index8"] + 1024, "indexed-alpha": mem["rgba4444"] + 1024}[a.format]
    if comp:
        chosen = mem[next(iter(comp))] if next(iter(comp)) in mem else chosen
    base = baseline_bytes(a, W, H, n) * (len(groups))
    js = {"clip": clip, "fps": fps, "loop": True, "frames": n, "frame_size": [W, H], "format": 2, "image_format": a.format,
          "trimmed": bool(a.trim), "pages": len(files["all"]), "cols": cols, "files": files, "page_sizes": psizes,
          "dirs": dirs_meta, "ground_pivot": [W / 2, H - a.pad_bottom], "floor_pivot": [W / 2, H - a.pad_bottom + s * cam["ymin"]],
          "parts": parts_meta,
          "memory": {"bytes": chosen, "baseline_rgba8_grid": base, "by_format": mem,
                     "dirs_rendered": len(rdirs), "dirs_mirrored": len(plan) - len(rdirs)}}  # floor_pivot = where world point (0,0,0) lands (true ground contact; differs from ground_pivot in tilted views)
    if comp:
        js["compressed"] = {k: {"ext": ".ktx" if k.startswith("astc") else ".dds", "files": v} for k, v in comp.items()}
    if a.format.startswith("indexed"):
        js["palette"] = {"file": "palette.png", "json": "palette.json", "index_offset": 1 if a.format == "indexed" else 0,
                         "variants": {k: f"palette_{k}.png" for k in a.variant_specs}}
    return js


SOCKETS = ["Head", "Spine2", "Hips", "LeftHand", "RightHand", "LeftFoot", "RightFoot"]  # armature_gen


def write_sockets(rig, clip, a, cam, outdir):  # armature_gen
    """<clip>_sockets.json - for every direction/frame: pixel [x, y, depth] of each socket joint, measured from the
    top-left of that frame's ORIGINAL cell (same space as the sheet's cells, also for trimmed atlases).
    depth: bigger = nearer the camera (draw order). hands also get 'aim': screen angle in degrees of forearm->hand
    (0 = right, 90 = down) for rotating a held weapon.
    Mirrored directions (--mirror) are the flipped copies: x -> W - x, aim -> 180 - aim, and `flip_x` is set, so flip the
    held weapon sprite too. Note the flipped body is a left-handed version of the character: its 'RightHand' socket now
    sits where the character's left hand would be."""
    W, H, s = cam["W"], cam["H"], cam["s"]
    n = nframes(rig, clip, a)
    plan = dir_plan(a, clip)
    by = {nm: nd for nm, nd in zip(rig.jnames, rig.joints)}
    hp0 = rig.pose(clip, 0)[rig.hips][:3, 3]
    out = {"clip": clip, "frames": n, "fps": clip_fps(a, clip), "frame_size": [W, H], "sockets": SOCKETS, "dirs": []}
    rendered = {}
    for di in sorted({p["src"] for p in plan}):
        R, frames = cam["Rs"][di], []
        for f in range(n):
            G = rig.pose(clip, f * rig.dur[clip] / n)
            off = np.zeros(3)
            if not a.root_motion:
                off = G[rig.hips][:3, 3] - hp0
                off[1] = 0
            px = lambda nm: (lambda q: np.array([W / 2 + s * q[0], H - a.pad_bottom - s * (q[1] - cam["ymin"]), q[2]]))(
                (G[by["mixamorig:" + nm]][:3, 3] - off) @ R.T)
            fr = {}
            for nm in SOCKETS:
                p = px(nm)
                fr[nm] = {"x": round(float(p[0]), 1), "y": round(float(p[1]), 1), "z": round(float(p[2]), 3)}
            for side in ("Left", "Right"):
                d = px(side + "Hand") - px(side + "ForeArm")
                fr[side + "Hand"]["aim"] = round(math.degrees(math.atan2(d[1], d[0])), 1)
            frames.append(fr)
        rendered[di] = frames
    for pl in plan:
        frames = rendered[pl["src"]]
        d = {"name": pl["name"], "frames": frames}
        if pl["mirror"]:
            flipped = []
            for fr in frames:
                nf = {}
                for nm, v in fr.items():
                    v = dict(v, x=round(W - v["x"], 1))
                    if "aim" in v:
                        v["aim"] = round((180 - v["aim"] + 180) % 360 - 180, 1)
                    nf[nm] = v
                flipped.append(nf)
            d = {"name": pl["name"], "mirror_of": plan[pl["src"]]["name"], "flip_x": True, "frames": flipped}
        out["dirs"].append(d)
    json.dump(out, open(os.path.join(outdir, f"{clip}_sockets.json"), "w"), indent=1)


def split_spec(spec, default_h, default_ppm):
    """hero.glb  |  hero.glb:1.8  |  hero.glb:1.8@64  (height in metres, optional @pixels-per-metre for this character)."""
    path, _, tail = spec.rpartition(":")
    try:
        h, _, p = tail.partition("@")
        return path, (float(h) if h else default_h), (float(p) if p else default_ppm)
    except ValueError:
        return spec, default_h, default_ppm


def finalize_character(st, a, outdir):
    """Indexed formats: build the shared palette from every page, convert the pages, write palette + recolour variants."""
    if a.format.startswith("indexed"):
        if st.palette is None:
            st.palette = build_palette(st.samples, a)
            for path in st.pending:
                save_indexed(np.array(Image.open(path).convert("RGBA")), path, st.palette, st)
            st.pending, st.samples = [], []
        write_palettes(st.palette, a, outdir)
        if st.qerr[1]:
            print(f"  palette: {len(st.palette['cols'])} colours, mean colour error {st.qerr[0] / st.qerr[1]:.2f}/255, worst {st.qerr[2]:.1f}"
                  f"  (raise --colors if that shows)")
    for path, js in st.pending_json:
        json.dump(js, open(path, "w"), indent=1)
    st.pending_json = []


def parse_args(argv=None):
    """The command line -> a fully resolved namespace, without rendering anything.

    Split out of main() in delta 181 so the argument handling can be TESTED. Both of delta 180's flag
    collisions (--cel, --palette) were in here, and the only test that exercised them needed the generator's
    soldier.glb and the clip library -- so it is skipped wherever those are absent, which is why a broken
    command line reached the phone. Parsing is now reachable on its own, with no model and no clips.
    """
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("glb", nargs="+", help="one or more .glb files; append :HEIGHT_IN_METRES to set that character's height, e.g. hero.glb:1.8 (and @PPM for its own pixels-per-metre: crowd.glb:1.7@64)")
    ap.add_argument("--list", action="store_true", help="list animation clips and exit")
    ap.add_argument("--clip", help="clip name(s), comma separated, or 'all'")
    ap.add_argument("--view", default="iso", choices=["iso", "side", "front"])
    ap.add_argument("--dirs", type=int, help="directions (iso default 8, others 1)")
    ap.add_argument("--yaw0", type=float, help="first direction's yaw: 0 faces camera, 90 faces screen-right")
    ap.add_argument("--elev", type=float, help="camera elevation degrees (iso default 30, side/front 0)")
    ap.add_argument("--height", type=float, help="default character height in metres (turns on world-scale mode)")
    ap.add_argument("--ppm", type=float, default=128, help="world-scale mode: pixels per metre, same for every character (default 128; 64 for crowds costs 4x less memory per sprite)")
    ap.add_argument("--snap", type=int, default=8, help="world-scale mode: round the cell size up to a multiple of this")
    ap.add_argument("--size", help="force the cell size, N or WxH (fit mode default 128)")
    ap.add_argument("--max-sheet", type=int, help="largest sheet/atlas page width/height in px (default 4096; 2048 for old devices); longer clips continue on _p1, _p2...")
    ap.add_argument("--cols", type=int, help="frames per sheet row (default: as many as fit --max-sheet; ignored with --trim)")
    ap.add_argument("--pad", type=int, default=4)
    ap.add_argument("--fps", type=float, default=12)
    ap.add_argument("--clip-fps", default="", metavar="PAT=FPS,...", help="fps per clip, first match wins, * wildcards, e.g. \"Idle*=8,*Walk*=12,*Attack*=15\" (rest use --fps)")
    ap.add_argument("--fps-scale", type=float, default=1.0, help="multiply every clip's fps (0.5-0.7 for crowds / background characters)")
    ap.add_argument("--frames", type=int, help="frames per clip (default duration*fps)")
    ap.add_argument("--ssaa", type=int, default=2, help="supersampling factor (anti-aliasing; 4 = cleaner edges, free at runtime)")
    ap.add_argument("--downscale", choices=["box", "lanczos"], default="box", help="how the supersampled render is shrunk: box (default, exact coverage) or lanczos (a little sharper)")
    # ---- memory / size
    ap.add_argument("--trim", action="store_true", help="pack trimmed frames into a tight atlas (MaxRects) and store each frame's offset in the cell: typically 70-90%% less texture memory than the padded grid")
    ap.add_argument("--trim-alpha", type=int, default=2, help="--trim: alpha at or below this counts as empty (default 2)")
    ap.add_argument("--spacing", type=int, default=1, help="--trim: transparent px between frames (default 1; ignored when --align > 1)")
    ap.add_argument("--align", type=int, help="--trim: round every frame rect up to a multiple of N px so GPU blocks never span two frames (default 1; 4 with --low-end; block size with --compress)")
    ap.add_argument("--no-dedupe", dest="dedupe", action="store_false", help="--trim: do not share the pixels of identical frames (e.g. the held last frames of Dead)")
    ap.add_argument("--pot", action="store_true", help="power-of-two page sizes (for GPUs that need them)")
    ap.add_argument("--low-end", action="store_true", help="preset for old devices: --trim --pot --max-sheet 2048 --align 4 (explicit flags still win)")
    ap.add_argument("--format", default="rgba8", choices=["rgba8", "rgba4444", "indexed", "indexed-alpha"],
                    help="page pixel format. rgba4444: 16-bit colour (half the memory, lossless for flat palettes). indexed / indexed-alpha: ONE palette shared by all clips, pages store palette indices (1 / 2 bytes per px); recolour with --variant. Index pages need NEAREST sampling")
    ap.add_argument("--colors", type=int, default=64, help="--format indexed*: palette size (max 255 / 256; flat looks like --style pixel or --palette 12 fit exactly)")
    ap.add_argument("--variant", action="append", default=[], metavar="NAME=SPEC", help="--format indexed*: extra recolour palette palette_NAME.png. SPEC items: hue:DEG sat:X val:X #src>#dst (swap one hue range, keeps shading), comma separated")
    ap.add_argument("--variant-tol", type=float, default=30, help="--variant #src>#dst: hue range in degrees around the source colour (default 30)")
    ap.add_argument("--compress", default="", metavar="astc[:6x6],bc7", help="also write GPU-compressed copies of every page: .ktx (ASTC, default block 6x6 = 3.6 bpp) and/or .dds (BC7, 8 bpp). Needs pip install astc-encoder-py / etcpak")
    ap.add_argument("--compress-quality", choices=["fast", "medium", "thorough"], default="medium")
    # ---- quality
    ap.add_argument("--bleed", type=int, default=2, help="extend each sprite's edge colours this many px into the transparent area (and fill the rest with the sprite's mean colour) so filtering and compression show no dark halo (default 2; 0 = off). Not used by indexed formats")
    # ---- runtime
    ap.add_argument("--mirror", action="store_true", help="render only the left half of a symmetric direction set (iso 8-way: 5 rendered, 3 mirrored = 37%% less memory and render time). Lights from the front instead of top-left, see --mirror-clips")
    ap.add_argument("--mirror-clips", default="*", metavar="PAT,...", help="--mirror: only these clips are mirrored (others render every direction, e.g. \"Idle*,*Walk*,Running\" keeps attacks correct-handed)")
    ap.add_argument("--light-x", type=float, default=-0.35, help="key light's left/right component (default -0.35 = from the top-left; 0 = from the front; forced to 0 by --mirror unless you set it)")
    ap.add_argument("--style", default="smooth", choices=list(STYLES), help="look preset; any flag below overrides it. 3D-ish: smooth (default), realistic. 2D-ish: cel, toon-pop, pixel, comic")
    ap.add_argument("--shader", choices=["lambert", "blinn", "matcap", "flat"], help="base lighting. 3D looks: lambert (default), blinn (sky/ground light + soft specular), matcap (material). 2D look: flat (unlit)")
    ap.add_argument("--matcap", choices=["clay", "chrome", "gold", "jade", "pearl"], help="--shader matcap: material")
    ap.add_argument("--matcap-mix", type=float, help="matcap blend over the texture, 0-1 (default 1)")
    ap.add_argument("--shine", type=float, help="blinn specular tightness (default 48)")
    ap.add_argument("--sky", metavar="#rrggbb", help="blinn: light from above (default #c8d7ff)")
    ap.add_argument("--ground", metavar="#rrggbb", help="blinn: bounce light from below (default #78695f)")
    ap.add_argument("--ao", type=float, help="screen-space ambient occlusion 0-1 (crease darkening, adds depth)")
    ap.add_argument("--shadow-blob", type=float, help="soft ground shadow under the sprite, 0-1 opacity (baked into the sheet)")
    ap.add_argument("--shadow-size", type=float, help="ground shadow radius as a fraction of character height (default 0.2)")
    ap.add_argument("--halftone", type=float, help="comic halftone dots in shadows; dot spacing in px (0 = off)")
    ap.add_argument("--light-ramp", metavar="#c1,#c2,...", help="multi-stop light ramp, shadow to light; colours multiply the texture (e.g. #5a4a9a,#a58fe0,#ffffff,#fff1d6)")
    ap.add_argument("--pixel", type=int, help="pixel-art snapping: block size in px (outline/ink thickness then counts in art pixels)")
    ap.add_argument("--hard-alpha", action="store_const", const=True, help="1-bit alpha (crisp pixel-art edges)")
    ap.add_argument("--posterize", type=int, help="levels per colour channel (retro palette)")
    ap.add_argument("--dither", action="store_const", const=True, help="ordered (Bayer) dithering for --posterize and --format rgba4444")
    # delta 180: --cel existed in BOTH renderers with different types -- an int in v3 (band count) and a bare
    # store_true in v2 ("the one-flag toon look"). Both spellings have to keep working, so it takes an optional
    # value: `--cel` alone is v2's look, `--cel 4` is v3's band count.
    ap.add_argument("--cel", type=int, nargs="?", const=CEL_LOOK,
                    help="hard light bands (2-5; 0 = smooth). Alone, with no number, it is the one-flag toon "
                         "look: 3 bands + rim + highlight + ink lines + outline + the 'pop' grade")
    # ---- from v2 (delta 180). The grading stack: v3 had only --pop / --pop-bright.
    ap.add_argument("--gamma", type=float, help="value curve, <1 lifts shadows (default 1)")
    ap.add_argument("--lift", type=float, help="lift the blacks 0-1 (toon palettes avoid pure black)")
    ap.add_argument("--sat", type=float, help="saturation multiplier")
    ap.add_argument("--val", type=float, help="brightness multiplier")
    ap.add_argument("--contrast", type=float, help="contrast multiplier")
    ap.add_argument("--auto-level", dest="auto_level", type=float, metavar="V",
                    help="brighten dark textures so their 90th-percentile brightness reaches V (0-1, max gain 3.5x)")
    ap.add_argument("--grade", choices=sorted(PALETTES),
                    help="a grade preset: " + ", ".join(sorted(PALETTES)) + " (any flag above overrides it)")
    ap.add_argument("--quantize", type=int, metavar="N",
                    help="reduce the character to its N most important colours (k-means) for flat colour regions")
    ap.add_argument("--quantize-colors", dest="quantize_colors", metavar="LIST",
                    help="snap to a fixed palette: " + ", ".join(sorted(SWATCHES)) + ", or '#hex #hex ...' "
                         "(the same look across every character)")
    ap.add_argument("--toon-bias", dest="toon_bias", type=float,
                    help="shift the light/shadow split, + = more lit area (default 0.10)")
    ap.add_argument("--rim-width", dest="rim_width", type=float, help="rim-light width (default 0.30)")
    ap.add_argument("--light", metavar="X,Y,Z",
                    help="light direction in camera space (default -0.35,0.65,0.67; +x right, +y up, +z to camera)")
    ap.add_argument("--lod", choices=sorted(LOD),
                    help="how much detail this character gets: " + " | ".join(sorted(LOD))
                         + " -- fills in ppm, fps, ssaa, max-sheet and mirror where you have not set them")
    # ---- v2 spellings kept working: these were renamed in v3, and old commands and scripts still use them
    ap.add_argument("--toon", type=int, metavar="BANDS", help=argparse.SUPPRESS)
    ap.add_argument("--toon-soft", dest="toon_soft", type=float, help=argparse.SUPPRESS)
    ap.add_argument("--shade-tint", dest="shade_tint", metavar="#RRGGBB", help=argparse.SUPPRESS)
    ap.add_argument("--fps-map", dest="fps_map_str", help=argparse.SUPPRESS)
    ap.add_argument("--cel-soft", type=float, help="band edge softness 0-0.5 (default 0.04; 0 = razor edge)")
    ap.add_argument("--cel-shadow", type=float, help="brightness of the darkest band (default 0.55)")
    ap.add_argument("--cel-hi", type=float, help="brightness of the lit band (default 1.05)")
    ap.add_argument("--shadow-tint", metavar="#rrggbb", help="colour multiplier for the shadow band, e.g. #8c78d2 for cool violet shadows")
    ap.add_argument("--rim", type=float, help="rim-light strength 0-1")
    ap.add_argument("--spec", type=float, help="hard specular highlight strength 0-1")
    ap.add_argument("--pop", type=float, help="saturation boost (vibrance: lifts muted colours most). 1 = unchanged, 2-3 = poppy, 0 = greyscale")
    ap.add_argument("--pop-bright", type=float, help="brightness gamma on the texture (<1 brightens dark textures)")
    ap.add_argument("--hue", type=float, help="rotate texture hue by this many degrees")
    # delta 180: the other collision. v3's --palette is a number of colours; v2's was the NAME of a grade
    # preset. A number still means colours; a name is routed to --grade.
    ap.add_argument("--palette", type=_palette_arg,
                    help="flatten each texture to this many colours (0 = off), or the name of a grade preset ("
                         + ", ".join(sorted(PALETTES)) + ") as the v2 renderer took it")
    ap.add_argument("--ink", type=float, help="inner contour line thickness in px (0 = off)")
    ap.add_argument("--outline", type=int, help="outline thickness around the silhouette in px (0 = off)")
    ap.add_argument("--outline-color", metavar="#rrggbb|auto", help="outline/ink colour; auto = dark shade of the sprite's own colours")
    ap.add_argument("--root-motion", action="store_true", help="keep the root drift (default: animate in place)")
    ap.add_argument("--parts", action="store_true", help="also render head/torso/arm/leg layers + pivots")
    ap.add_argument("--gif", action="store_true", help="also write one GIF per direction (uses sheet2gif.py if present, else Pillow)")
    ap.add_argument("--sockets", action="store_true", help="also write <clip>_sockets.json: per-frame pixel position of hands/head/hips/feet (+ hand aim angle) for attaching weapons/props")  # armature_gen
    ap.add_argument("--resume", action="store_true", help="skip clips whose .json already exists")
    ap.add_argument("--out", default="sprites")
    a = ap.parse_args(argv)
    # delta 180: --cel with no number is v2's one-flag look; --palette by name is v2's grade preset.
    if getattr(a, "cel", None) == CEL_LOOK:
        a.cel = 3
        for k, v in (("rim", 0.3), ("spec", 0.3), ("ink", 1.0), ("outline", 1),
                     ("outline_color", "auto"), ("grade", "pop")):
            if getattr(a, k, None) is None:
                setattr(a, k, v)
    if isinstance(getattr(a, "palette", None), str):
        if getattr(a, "grade", None) is None:
            a.grade = a.palette
        a.palette = 0
    # v2's spellings next, so --toon still means what it meant; then the grade preset; then --lod;
    # then v3's style defaults fill in whatever is still unset. Anything the user typed outranks all of them.
    for old, new in (("toon", "cel"), ("toon_soft", "cel_soft"), ("shade_tint", "shadow_tint")):
        if getattr(a, old, None) is not None and getattr(a, new, None) is None:
            setattr(a, new, getattr(a, old))
    if getattr(a, "grade", None):
        for k, v in PALETTES[a.grade].items():
            k = {"auto": "auto_level", "tint": "shadow_tint", "snap": "quantize"}.get(k, k)
            if getattr(a, k, None) is None:
                setattr(a, k, v)
    if getattr(a, "lod", None):
        for k, v in LOD[a.lod].items():
            k = {"max_sheet": "max_sheet"}.get(k, k)
            if getattr(a, k, None) in (None, False) or (k == "fps" and getattr(a, k, None) is None):
                if getattr(a, k, None) is None or (k == "mirror" and not getattr(a, k)):
                    setattr(a, k, v)
    for k, v in {**STYLE_DEFAULTS, **STYLES[a.style]}.items():
        if getattr(a, k, None) is None:
            setattr(a, k, v)
    if a.spec is None:
        a.spec = 0.5 if a.shader == "blinn" else 0.0
    a.sky_rgb, a.ground_rgb = (tuple(c / 255 for c in hexrgb(h)) for h in (a.sky, a.ground))
    a.shadow_rgb = tuple(c / 255 for c in hexrgb(a.shadow_tint)) if a.shadow_tint else (a.cel_shadow,) * 3
    a.outline_rgb = None if a.outline_color == "auto" else hexrgb(a.outline_color)
    iso = a.view == "iso"
    a.dirs = a.dirs or (8 if iso else 1)
    a.elev = a.elev if a.elev is not None else (30 if iso else 0)
    a.yaw0 = a.yaw0 if a.yaw0 is not None else {"iso": 0, "side": 90, "front": 0}[a.view]
    if a.size:
        v = tuple(int(x) for x in a.size.lower().split("x"))
        a.size = (v * 2)[:2] if len(v) == 1 else v
    # ---- memory / size / runtime options
    if a.low_end:
        a.trim = a.pot = True
    a.max_sheet = a.max_sheet or (2048 if a.low_end else 4096)
    a.compress_kinds = parse_compress(a.compress)
    if a.compress_kinds and a.format != "rgba8":
        sys.exit("--compress needs --format rgba8 (compressed textures replace the indexed / 4444 pages, they do not stack with them)")
    a.page_mult = 4 if a.compress_kinds else 1
    block = 1
    for kind, blk in a.compress_kinds:
        block = math.lcm(block, 4 if kind == "bc7" else math.lcm(*blk))
    a.align = a.align or (block if a.compress_kinds else (4 if a.low_end else 1))
    a.trim_alpha = max(0, a.trim_alpha)
    a.bleed_eff = 0 if a.format.startswith("indexed") else max(0, a.bleed)
    a.variant_specs = {}
    for v in a.variant:
        name, _, spec = v.partition("=")
        if not name or not spec or not name.replace("_", "").replace("-", "").isalnum():
            sys.exit(f"--variant expects NAME=SPEC (e.g. red=hue:-30), got '{v}'")
        a.variant_specs[name] = spec
    if a.variant_specs and not a.format.startswith("indexed"):
        sys.exit("--variant needs --format indexed or indexed-alpha (a recolour is a different palette for the same index pages)")
    a.clip_fps_map = []
    for item in [s for s in a.clip_fps.split(",") if s.strip()]:
        pat, _, v = item.rpartition("=")
        try:
            a.clip_fps_map.append((pat.strip(), float(v)))
        except ValueError:
            sys.exit(f"--clip-fps expects PATTERN=FPS items, got '{item}'")
    a.mirror_clips = [s.strip() for s in a.mirror_clips.split(",") if s.strip()] or ["*"]
    # delta 180: v2's --light gives the whole vector, v3's --light-x only its x. An explicit --light wins; the
    # mirror rule (light from the front, or the light flips sides on the mirrored half) still applies when the
    # user has not asked for a direction of their own.
    if getattr(a, "light", None):
        try:
            v = [float(x) for x in str(a.light).split(",")][:3]
        except ValueError:
            ap.error("--light takes x,y,z, e.g. --light -0.35,0.65,0.67")
        if len(v) != 3:
            ap.error("--light takes x,y,z, e.g. --light -0.35,0.65,0.67")
        set_light(*v)
    else:
        set_light(0.0 if (a.mirror and ap.get_default("light_x") == a.light_x) else a.light_x)
    if a.format.startswith("indexed") and not (a.hard_alpha or a.style == "pixel") and a.format == "indexed":
        print("note: --format indexed has 1-bit alpha, so silhouettes are aliased; use --format indexed-alpha (index + 8-bit alpha) or a --pixel look")
    if a.compress_kinds and (a.hard_alpha or a.pixel):
        print("note: block compression is lossy and smears hard pixel-art edges; --format indexed or rgba4444 is the better fit for pixel looks")
    return a


def main(argv=None):  # armature_gen: argv parameter so the pipeline can call this as a library
    a = parse_args(argv)
    default_h, default_ppm = a.height, a.ppm
    used = {}
    for spec in a.glb:
        path, height, ppm = split_spec(spec, default_h, default_ppm)
        a.height, a.ppm = height, ppm
        rig = Rig(path)
        if a.list or not a.clip:
            for k, d in rig.dur.items():
                print(f"{k:28s} {d:6.2f}s  ~{round(d * clip_fps(a, k))} frames @ {clip_fps(a, k):g}fps")
            print(f"\n{len(rig.pos)} verts, {len(rig.tri)} tris, {len(rig.joints)} joints, model height {rig.model_height():.3f} units."
                  " Pick clips with --clip NAME[,NAME] or --clip all")
            return
        stylize(rig, a)
        clips = list(rig.anims) if a.clip == "all" else a.clip.split(",")
        stem = os.path.splitext(os.path.basename(path))[0]
        seen = used.setdefault(stem, 0)
        used[stem] += 1
        stem = stem if not seen else f"{stem}_{seen + 1}"
        outdir = os.path.join(a.out, stem) if len(a.glb) > 1 else a.out
        os.makedirs(outdir, exist_ok=True)
        cam = make_cam(rig, clips, a)
        if max(cam["W"], cam["H"]) > eff_max(a):
            sys.exit(f"cell {cam['W']}x{cam['H']} is larger than --max-sheet {a.max_sheet}; lower --ppm or raise --max-sheet")
        print(f"{stem}: cell {cam['W']}x{cam['H']}px, {cam['s']:.2f} px/unit" + (f", {a.ppm:g} px/m at {height:g} m" if height else ""))
        st = types.SimpleNamespace(palette=None, samples=[], pending=[], pending_json=[], qerr=[0.0, 0, 0.0], enc={}, warned=set())
        if a.format.startswith("indexed") and a.resume:
            st.palette = load_palette(outdir, a.format)          # keep the palette of clips rendered earlier
        done, tot, base = [], 0, 0
        for clip in clips:
            jp = os.path.join(outdir, f"{clip}.json")
            if a.resume and os.path.exists(jp):
                print(f"  {clip}: skipped (already rendered)")
                done.append(clip)
                continue
            js = capture(rig, clip, a, cam, outdir, st)
            js.update({"source": os.path.basename(path), "height_m": height, "ppm": a.ppm if height else None,
                       "camera": {"view": a.view, "elev": a.elev, "orthographic": True, "px_per_unit": round(cam["s"], 3),
                                  "light_x": round(float(LIGHT[0]), 3)}})
            if a.format.startswith("indexed") and st.palette is None:
                st.pending_json.append((jp, js))                 # written once the pages are converted
            else:
                json.dump(js, open(jp, "w"), indent=1)
            if a.sockets:  # armature_gen
                write_sockets(rig, clip, a, cam, outdir)
            done.append(clip)
            m = js["memory"]
            tot += m["bytes"]
            base += m["baseline_rgba8_grid"]
            sizes = " + ".join(f"{w}x{h}" for w, h in js["page_sizes"]["all"][:3]) + (" ..." if js["pages"] > 3 else "")
            mir = f" ({m['dirs_rendered']} rendered + {m['dirs_mirrored']} mirrored)" if m["dirs_mirrored"] else ""
            print(f"  {clip}: {js['frames']} frames @ {js['fps']:g}fps x {len(js['dirs'])} dirs{mir}, {js['pages']} page(s) {sizes}, "
                  f"{mb(m['bytes'])} (plain grid RGBA8: {mb(m['baseline_rgba8_grid'])}, {pct(m['bytes'], m['baseline_rgba8_grid'])})")
        finalize_character(st, a, outdir)
        if tot:
            f = mem_formats([tuple(p) for c in done if os.path.exists(os.path.join(outdir, f"{c}.json"))
                             for g, ps in json.load(open(os.path.join(outdir, f"{c}.json")))["page_sizes"].items() for p in ps])
            print(f"  total texture memory: {mb(tot)} vs {mb(base)} for plain grid sheets ({pct(tot, base)}). "
                  f"Same pages as: rgba4444 {mb(f['rgba4444'])}, ASTC 6x6 {mb(f['astc6x6'])}, BC7 {mb(f['bc7'])}, 8-bit index {mb(f['index8'])}")
        json.dump({"character": stem, "height_m": height, "ppm": a.ppm if height else None, "frame_size": [cam["W"], cam["H"]],
                   "dirs": a.dirs, "clips": done, "format": 2, "image_format": a.format, "trimmed": bool(a.trim),
                   "memory": {"bytes": tot, "baseline_rgba8_grid": base}}, open(os.path.join(outdir, "character.json"), "w"), indent=1)


if __name__ == "__main__":
    main()
