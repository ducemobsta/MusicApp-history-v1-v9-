"""Pack rig2sprites sheets into small runtime atlases.

  python -m armature_gen pack sprites/ -o atlas/ --name hero --max-sheet 2048
  python -m armature_gen pack sprites/Walking.json sprites/Attack.json -o atlas/ --pot --indexed 32 --variants "red=0,blue=200,gold=40:1.2"

What it does (all offline, so the device pays nothing):
  * trims every frame to its opaque pixels (+ a small margin that keeps the edge-bleed colours) and stores the
    offset, so the frame is drawn at  cell_origin + (ox, oy)  and every pivot / socket stays valid;
  * drops duplicate frames, skips mirrored directions (they are a `flip` of a stored one);
  * packs all clips of the character into shared pages no bigger than --max-sheet (optionally power-of-two);
  * optional storage formats: indexed PNG + palette strip (one sheet, many recolours), RGBA4444 raw, ASTC (needs astcenc).
It writes <name>_atlas.json describing everything, and prints a memory table (what each format costs on the GPU).
"""
from __future__ import annotations

import hashlib
import json
import math
import os
import shutil
import subprocess
import sys

import numpy as np
from PIL import Image


# --------------------------------------------------------------------------- loading
def find_clip_jsons(inputs):
    paths = []
    for p in inputs:
        if os.path.isdir(p):
            paths += [os.path.join(p, f) for f in sorted(os.listdir(p))]
        else:
            paths.append(p)
    out = []
    for p in paths:
        if not p.endswith(".json") or p.endswith("_sockets.json") or os.path.basename(p) in ("character.json",) \
                or p.endswith("_atlas.json"):
            continue
        try:
            m = json.load(open(p))
        except Exception:
            continue
        if isinstance(m, dict) and "dirs" in m and "files" in m and "frame_size" in m:
            out.append(p)
    if not out:
        sys.exit("pack: no rig2sprites clip .json files found in " + ", ".join(inputs))
    return out


def trim_box(tile, thr, margin):
    a = tile[..., 3] > thr
    if not a.any():
        return None
    ys, xs = np.where(a)
    H, W = a.shape
    return (max(0, xs.min() - margin), max(0, ys.min() - margin), min(W, xs.max() + 1 + margin), min(H, ys.max() + 1 + margin))


# --------------------------------------------------------------------------- shelf packer
def shelf_pack(sizes, page_w, max_h, spacing):
    """sizes: list of (w,h). Returns (placements [(page,x,y)], page_heights) or None if something does not fit."""
    order = sorted(range(len(sizes)), key=lambda i: (-sizes[i][1], -sizes[i][0]))
    place = [None] * len(sizes)
    heights = [0]
    page, x, y, row_h = 0, 0, 0, 0
    for i in order:
        w, h = sizes[i]
        if w + spacing > page_w or h + spacing > max_h:
            return None
        if x + w + spacing > page_w:                       # next shelf
            x, y, row_h = 0, y + row_h, 0
        if y + h + spacing > max_h:                        # next page
            heights[page] = y + row_h
            page += 1
            heights.append(0)
            x, y, row_h = 0, 0, 0
        place[i] = (page, x + spacing // 2 + (spacing % 2), y + spacing // 2 + (spacing % 2))
        x += w + spacing
        row_h = max(row_h, h + spacing)
    heights[page] = y + row_h
    return place, heights


def _pot(n):
    return 1 << max(0, (int(n) - 1).bit_length())


def best_layout(sizes, max_sheet, pot, spacing):
    cands = [2 ** k for k in range(5, 16) if 2 ** k <= max_sheet] if pot else list(range(64, max_sheet + 1, 32))
    if max_sheet not in cands:
        cands.append(max_sheet)
    best = None
    for w in cands:
        r = shelf_pack(sizes, w, max_sheet, spacing)
        if r is None:
            continue
        place, hs = r
        hs = [_pot(h) if pot else h for h in hs]
        area = sum(w * h for h in hs)
        key = (area, len(hs))
        if best is None or key < best[0]:
            best = (key, w, place, hs)
    if best is None:
        sys.exit(f"pack: a frame is larger than --max-sheet {max_sheet}")
    return best[1], best[2], best[3]


# --------------------------------------------------------------------------- palette helpers
def build_palette(tiles, spec, n):
    sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "vendor"))
    from .vendor import rig2sprites as r
    if spec:
        text = r.SWATCHES.get(spec, spec)
        return np.array([r.hex_rgb(h) for h in text.replace(",", " ").split()], np.float32)
    smp = []
    for t in tiles:
        m = t[..., 3] >= 128
        px = t[..., :3][m]
        if len(px):
            smp.append(px[:: max(1, len(px) // 400)])
    smp = np.concatenate(smp).astype(np.float32)
    return r.kmeans_palette(smp, n)


def to_indices(tile, pal):
    """RGBA tile -> uint8 index image; 0 = transparent, 1.. = palette entry (hard alpha at 128)."""
    h, w = tile.shape[:2]
    rgb = tile[..., :3].reshape(-1, 3).astype(np.float32)
    out = np.zeros(len(rgb), np.uint8)
    op = np.where(tile[..., 3].reshape(-1) >= 128)[0]
    for s in range(0, len(op), 100_000):
        ii = op[s:s + 100_000]
        out[ii] = ((rgb[ii][:, None, :] - pal[None]) ** 2).sum(2).argmin(1) + 1
    return out.reshape(h, w)


def recolor(pal, spec):
    """'hue[:sat[:val]]' -> recoloured palette (hue shift in degrees, saturation / value multipliers)."""
    from .vendor import rig2sprites as r
    f = [float(v) for v in spec.split(":")]
    hue, sat, val = f[0], (f[1] if len(f) > 1 else 1.0), (f[2] if len(f) > 2 else 1.0)
    hsv = r._rgb2hsv(pal / 255.0)
    hsv[..., 0] = (hsv[..., 0] + hue / 360.0) % 1.0
    hsv[..., 1] = np.clip(hsv[..., 1] * sat, 0, 1)
    hsv[..., 2] = np.clip(hsv[..., 2] * val, 0, 1)
    return np.clip(r._hsv2rgb(hsv) * 255.0, 0, 255)


def palette_strip(pal):
    """(N+1)x1 RGBA strip: index 0 transparent, then the palette - what a shader looks the index up in."""
    arr = np.zeros((1, len(pal) + 1, 4), np.uint8)
    arr[0, 1:, :3] = np.clip(pal.round(), 0, 255)
    arr[0, 1:, 3] = 255
    return Image.fromarray(arr, "RGBA")


def rgba4444(arr, dither):
    a = arr.astype(np.float32)
    if dither:                                            # 4x4 ordered dither, +-half a quantisation step
        b = np.array([[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]], np.float32) / 16.0 - 0.47
        H, W = arr.shape[:2]
        a[..., :3] += np.tile(b, (H // 4 + 1, W // 4 + 1))[:H, :W, None] * 17.0
    q = np.clip(np.round(a / 17.0), 0, 15).astype(np.uint16)
    return ((q[..., 0] << 12) | (q[..., 1] << 8) | (q[..., 2] << 4) | q[..., 3]).astype("<u2")


# --------------------------------------------------------------------------- main
def pack(inputs, out_dir, name=None, max_sheet=2048, pot=False, spacing=2, margin=2, thr=1, indexed=0, palette=None,
         variants=None, fmt="png", dither=False, compress=None, verbose=True):
    log = print if verbose else (lambda *a: None)
    os.makedirs(out_dir, exist_ok=True)
    jsons = find_clip_jsons(inputs)
    name = name or os.path.basename(os.path.dirname(os.path.abspath(jsons[0]))) or "atlas"

    tiles, tile_key, clips = [], {}, {}
    before_px, frames_total = 0, 0
    for jp in jsons:
        m = json.load(open(jp))
        base = os.path.dirname(os.path.abspath(jp))
        W, H = m["frame_size"]
        pages = [Image.open(os.path.join(base, f)).convert("RGBA") for f in m["files"]["all"]]
        before_px += sum(p.width * p.height for p in pages)
        entry = {k: m[k] for k in ("fps", "loop", "frames", "ground_pivot", "floor_pivot", "impostor", "camera") if k in m}
        entry["dirs"] = []
        stored = {}
        for d in m["dirs"]:
            ed = {"name": d["name"], "yaw": d.get("yaw")}
            if d.get("flip"):
                ed.update(flip=True, mirror_of=d["mirror_of"])
                ed["frames"] = None                        # resolved below from the source direction
            else:
                fr = []
                for p, x, y in d["cells"]:
                    tile = np.asarray(pages[p].crop((x, y, x + W, y + H)))
                    frames_total += 1
                    box = trim_box(tile, thr, margin)
                    if box is None:
                        fr.append({"empty": True})
                        continue
                    x0, y0, x1, y1 = box
                    t = np.ascontiguousarray(tile[y0:y1, x0:x1])
                    key = hashlib.md5(t.tobytes() + str(t.shape).encode()).hexdigest()
                    if key not in tile_key:
                        tile_key[key] = len(tiles)
                        tiles.append(t)
                    fr.append({"tile": tile_key[key], "ox": int(x0), "oy": int(y0)})
                stored[d["name"]] = fr
                ed["frames"] = fr
            entry["dirs"].append(ed)
        for ed in entry["dirs"]:
            if ed["frames"] is None:
                ed["frames"] = stored[ed["mirror_of"]]
        clips[m.get("clip", os.path.splitext(os.path.basename(jp))[0])] = entry
        W0, H0 = W, H

    n_unique = len(tiles)
    log(f"{len(jsons)} clip(s): {frames_total} stored frames -> {n_unique} unique trimmed tiles")

    pal = None
    if indexed or palette:
        pal = build_palette(tiles, palette, indexed or 32)
        if len(pal) > 255:
            sys.exit("pack: an indexed sheet holds at most 255 colours (+ transparent)")
        tiles_idx = [to_indices(t, pal) for t in tiles]
        sizes = [(t.shape[1], t.shape[0]) for t in tiles_idx]
    else:
        sizes = [(t.shape[1], t.shape[0]) for t in tiles]

    pw, place, heights = best_layout(sizes, max_sheet, pot, spacing)
    page_imgs = []
    for hgt in heights:
        if pal is not None:
            page_imgs.append(np.zeros((hgt, pw), np.uint8))
        else:
            page_imgs.append(np.zeros((hgt, pw, 4), np.uint8))
    rects = []
    for i, (pg, x, y) in enumerate(place):
        w, h = sizes[i]
        src = tiles_idx[i] if pal is not None else tiles[i]
        page_imgs[pg][y:y + h, x:x + w] = src
        rects.append({"page": pg, "x": int(x), "y": int(y), "w": int(w), "h": int(h)})

    files, bytes_per_px = [], {"png": 4}
    for pi, arr in enumerate(page_imgs):
        base = f"{name}_atlas_{pi}"
        if pal is not None:
            im = Image.fromarray(arr, "P")
            flat = [0, 0, 0] + [int(round(v)) for c in pal for v in c]
            im.putpalette(flat + [0] * (768 - len(flat)))
            im.info["transparency"] = 0
            im.save(os.path.join(out_dir, base + ".png"), transparency=0, optimize=True)
            # raw index image for the GPU: 8-bit grey PNG whose pixel value IS the palette index (image loaders such as
            # stb_image expand a paletted PNG to RGBA and throw the indices away; a grey PNG loads as 1 channel -> R8)
            Image.fromarray(arr, "L").save(os.path.join(out_dir, base + "_index.png"), optimize=True)
        else:
            Image.fromarray(arr, "RGBA").save(os.path.join(out_dir, base + ".png"), optimize=True)
        rec = {"file": base + ".png", "size": [int(arr.shape[1]), int(arr.shape[0])]}
        if pal is not None:
            rec["index_file"] = base + "_index.png"
        if fmt == "rgba4444" and pal is None:
            rgba4444(arr, dither).tofile(os.path.join(out_dir, base + ".rgba4444"))
            rec["rgba4444"] = base + ".rgba4444"
        if compress == "astc" and pal is None:
            exe = next((shutil.which(n) for n in ("astcenc", "astcenc-neon", "astcenc-avx2", "astcenc-sse4.1", "astcenc-sse2") if shutil.which(n)), None)
            cmd = [exe or "astcenc", "-cl", os.path.join(out_dir, base + ".png"), os.path.join(out_dir, base + ".astc"), "6x6", "-medium"]
            if exe:
                subprocess.run(cmd, check=True)
                rec["astc"] = base + ".astc"
                rec["astc_block"] = "6x6"
            else:
                log("note: astcenc not found - run this on a machine that has it:  " + " ".join(cmd))
        files.append(rec)

    out = {"format": "armature_gen_atlas/1",
           "note": "draw frame tile (x,y,w,h) at cell_origin + (ox,oy); cell size = frame_size; pivots/sockets are in cell pixels; "
                   "a direction with flip:true is the stored direction mirror_of drawn mirrored left-right about the cell centre",
           "name": name, "frame_size": [W0, H0], "pages": files, "tiles": rects, "clips": clips,
           "spacing": spacing, "trim_margin": margin}
    if pal is not None:
        out["indexed"] = {"colors": len(pal), "index0": "transparent", "alpha": "binary (>=128)",
                          "palette": [[int(round(v)) for v in c] for c in pal]}
        pimg = palette_strip(pal)
        pimg.save(os.path.join(out_dir, f"{name}_palette.png"))
        out["indexed"]["palette_strip"] = f"{name}_palette.png"
        out["indexed"]["variants"] = {}
        for item in (variants or "").split(","):
            if item.strip():
                vn, spec = item.split("=")
                palette_strip(recolor(pal, spec)).save(os.path.join(out_dir, f"{name}_palette_{vn.strip()}.png"))
                out["indexed"]["variants"][vn.strip()] = f"{name}_palette_{vn.strip()}.png"
        # one 256-wide texture, one row per palette (row 0 = base): the shader picks a row = a recolour
        rows_ = [("base", pal)] + [(vn, recolor(pal, sp)) for vn, sp in
                                   (it.split("=") for it in (variants or "").split(",") if it.strip())]
        sheet = np.zeros((len(rows_), 256, 4), np.uint8)
        for ri, (_, pp) in enumerate(rows_):
            sheet[ri, 1:len(pp) + 1, :3] = np.clip(np.round(pp), 0, 255)
            sheet[ri, 1:len(pp) + 1, 3] = 255
        Image.fromarray(sheet, "RGBA").save(os.path.join(out_dir, f"{name}_palettes.png"))
        out["indexed"]["palette_sheet"] = {"file": f"{name}_palettes.png", "size": [256, len(rows_)],
                                           "rows": [r[0].strip() for r in rows_],
                                           "lookup": "texel = (index + 0.5) / 256 across, (row + 0.5) / rows down; index 0 is transparent"}
    elif variants:
        log("note: --variants needs an indexed atlas (use --indexed N or --palette-colors)")
    json.dump(out, open(os.path.join(out_dir, f"{name}_atlas.json"), "w"), indent=1)

    # ---- memory table (GPU memory of the uncompressed texture, what you actually pay at runtime)
    after_px = sum(int(a.shape[0]) * int(a.shape[1]) for a in page_imgs)
    mb = lambda px, b: px * b / 1048576
    log(f"\nsheets before: {before_px} px = {mb(before_px, 4):.2f} MB as RGBA8")
    rows = [("RGBA8 atlas", mb(after_px, 4))]
    if pal is not None:
        rows = [("indexed atlas (1 byte/px, palette lookup in shader)", mb(after_px, 1))]
    else:
        rows += [("RGBA4444 atlas", mb(after_px, 2)), ("ASTC 6x6 (0.44 byte/px)", mb(after_px, 0.444)),
                 ("ASTC 4x4 or BC7 (1 byte/px)", mb(after_px, 1))]
    for k, v in rows:
        log(f"  {k:55s} {v:7.2f} MB   ({100 * v / mb(before_px, 4):.0f}% of before)")
    log(f"{len(page_imgs)} page(s): " + ", ".join(f"{a.shape[1]}x{a.shape[0]}" for a in page_imgs) + f"  -> {out_dir}/{name}_atlas.json")
    out["_stats"] = {"before_mb": mb(before_px, 4), "after_rgba8_mb": mb(after_px, 4), "unique_tiles": n_unique}
    return out
