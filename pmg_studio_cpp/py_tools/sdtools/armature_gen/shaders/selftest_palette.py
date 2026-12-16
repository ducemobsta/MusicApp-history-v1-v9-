"""Run the palette-lookup shaders in a headless GLES 3 context and compare with a numpy reference.
    python -m armature_gen shadertest  atlas_folder/<name>_atlas.json
"""
import json
import os
import sys

import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))


def _read(n):
    return open(os.path.join(HERE, n)).read()


def run(atlas_json, verbose=True):
    from .gl_check import GLES
    A = json.load(open(atlas_json))
    base = os.path.dirname(os.path.abspath(atlas_json))
    page = A["pages"][0]
    idx = np.asarray(Image.open(os.path.join(base, page["index_file"])))            # (H,W) uint8
    sheet = np.asarray(Image.open(os.path.join(base, A["indexed"]["palette_sheet"]["file"])).convert("RGBA"))
    rows = sheet.shape[0]
    H, W = idx.shape
    res = {}

    def check(name, got, want, mask=None, tol=0):
        d = np.abs(got.astype(int) - want.astype(int))
        if mask is not None:
            d = d[mask]
        worst = int(d.max()) if d.size else 0
        res[name] = worst
        if verbose:
            print(f"  {'ok  ' if worst <= tol else 'FAIL'} {name:34s} max channel error {worst} (tolerance {tol})")
        return worst <= tol

    g = GLES(W, H)
    if verbose:
        print("renderer:", g.renderer, "|", g.version)
    vs3 = _read("fullscreen.vert")
    fs3 = _read("palette_lookup.frag")
    tex_i = g.texture(idx[::-1])                                                    # GL v=0 is the bottom row
    tex_p = g.texture(sheet)
    U = {"uIndexTex": (tex_i, 0), "uPalette": (tex_p, 1), "uPaletteRow": 0.0, "uPaletteRows": float(rows)}

    def ref(row, i=None):
        i = idx if i is None else i
        c = sheet[row][i].astype(np.float32)
        c[i == 0] = 0
        return c

    opaque = idx > 0
    ok = True
    # 1. base + variant rows
    for row in range(min(rows, 3)):
        out = g.render(g.program(vs3, fs3), dict(U, uPaletteRow=float(row)))
        ok &= check(f"palette row {row}", out, ref(row))
    # 2. blend
    out = g.render(g.program(vs3, fs3, ["PALETTE_BLEND"]), dict(U, uPaletteRow=0.0, uPaletteRowB=1.0, uBlend=0.5))
    want = (ref(0) + ref(1)) / 2
    ok &= check("PALETTE_BLEND 0.5 (rows 0,1)", out, want, opaque[..., None] & np.ones(4, bool), tol=2)
    # 3. flash
    out = g.render(g.program(vs3, fs3, ["HIT_FLASH"]), dict(U, uFlash=[1.0, 1.0, 1.0, 0.5]))
    want = ref(0).copy()
    want[..., :3] = want[..., :3] * 0.5 + 255 * 0.5
    ok &= check("HIT_FLASH 50% white", out, want, opaque[..., None] & np.ones(4, bool), tol=2)
    # 4. colour cycle
    out = g.render(g.program(vs3, fs3, ["COLOR_CYCLE"]), dict(U, uCycleLo=1, uCycleHi=8, uCycleShift=3))
    i2 = idx.copy()
    m = (idx >= 1) & (idx <= 8)
    i2[m] = 1 + (idx[m].astype(int) - 1 + 3) % 8
    ok &= check("COLOR_CYCLE 1..8 shift 3", out, ref(0, i2))
    # 5. attribute-driven sprite.vert (identity MVP) + per-vertex tint (white) gives the same picture
    ident = np.eye(4, dtype=np.float32)
    p = g.program(_read("sprite.vert"), fs3)
    g.gl.glUseProgram(p)
    g.gl.glUniformMatrix4fv(g.gl.glGetUniformLocation(p, b"uMVP"), 1, 0, ident.ctypes.data)
    ok &= check("sprite.vert + attributes", g.render(p, U), ref(0))
    # 6. ES 2.0 shaders
    vs1, fs1 = _read("palette_lookup_es100.vert"), _read("palette_lookup_es100.frag")
    p1 = g.program(vs1, fs1)
    g.gl.glUseProgram(p1)
    ident = np.eye(4, dtype=np.float32)
    g.gl.glUniformMatrix4fv(g.gl.glGetUniformLocation(p1, b"uMVP"), 1, 0, ident.ctypes.data)
    out = g.render(p1, dict(U, uPaletteRow=2.0))
    ok &= check("ES 1.00 palette row 2", out, ref(2))
    p1 = g.program(vs1, fs1, ["PALETTE_BLEND"])
    g.gl.glUseProgram(p1)
    g.gl.glUniformMatrix4fv(g.gl.glGetUniformLocation(p1, b"uMVP"), 1, 0, ident.ctypes.data)
    out = g.render(p1, dict(U, uPaletteRow=0.0, uPaletteRowB=1.0, uBlend=0.5))
    ok &= check("ES 1.00 PALETTE_BLEND", out, (ref(0) + ref(1)) / 2, opaque[..., None] & np.ones(4, bool), tol=2)
    # 7. bilinear at 2x scale
    g2 = GLES(2 * W, 2 * H)
    ti, tp = g2.texture(idx[::-1]), g2.texture(sheet)
    out = g2.render(g2.program(vs3, fs3, ["BILINEAR"]), {"uIndexTex": (ti, 0), "uPalette": (tp, 1), "uPaletteRow": 0.0})
    # numpy reference of the same formula
    ys, xs = np.mgrid[0:2 * H, 0:2 * W]
    u, v = (xs + 0.5) / (2 * W), (ys + 0.5) / (2 * H)             # (v measured from the top of the image after the flip)
    px, py = u * W - 0.5, v * H - 0.5
    x0, y0 = np.floor(px).astype(int), np.floor(py).astype(int)
    fx, fy = (px - x0)[..., None], (py - y0)[..., None]

    def col(xx, yy):
        i = idx[np.clip(yy, 0, H - 1), np.clip(xx, 0, W - 1)]
        c = sheet[0][i].astype(np.float32) / 255.0
        c[i == 0] = 0
        c[..., :3] *= c[..., 3:4]
        return c

    c = (col(x0, y0) * (1 - fx) + col(x0 + 1, y0) * fx) * (1 - fy) + (col(x0, y0 + 1) * (1 - fx) + col(x0 + 1, y0 + 1) * fx) * fy
    a = c[..., 3:4]
    rgb = np.where(a > 0, c[..., :3] / np.maximum(a, 1e-6), 0)
    want_b = np.concatenate([rgb, a], -1) * 255
    keep = (a[..., 0] > 0.02)[..., None] & np.ones(4, bool)
    ok &= check("BILINEAR 2x (premultiplied blend)", out, want_b, keep, tol=4)
    res["all_ok"] = bool(ok)
    return res


if __name__ == "__main__":
    r = run(sys.argv[1])
    sys.exit(0 if r["all_ok"] else 1)
