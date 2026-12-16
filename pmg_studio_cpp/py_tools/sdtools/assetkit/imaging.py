"""Low-level, deterministic image operations shared by every gamekit tool.

Everything here is vectorised numpy/Pillow. scipy is used for connected-component
labelling when installed, with a pure-python fallback so the package works anywhere.

Ported from the Grok `generate2dsprite` / `video2dsprite` / `generate2dmap` scripts, whose
per-pixel python loops were replaced; chroma-key semantics are preserved (see `chroma_key`).
"""
from __future__ import annotations

from collections import deque
from typing import Iterable

import numpy as np
from PIL import Image, ImageFilter

try:  # optional accelerator
    from scipy import ndimage as _ndi
except Exception:  # pragma: no cover - exercised only when scipy is absent
    _ndi = None

MAGENTA = (255, 0, 255)
BBox = tuple[int, int, int, int]


# --------------------------------------------------------------------------- basics
def to_rgba(img: Image.Image) -> Image.Image:
    return img if img.mode == "RGBA" else img.convert("RGBA")


def magenta_distance(rgb: np.ndarray) -> np.ndarray:
    """Euclidean RGB distance to pure magenta (#FF00FF) for an HxWx(3|4) array."""
    f = rgb[..., :3].astype(np.float32)
    return np.sqrt((f[..., 0] - 255.0) ** 2 + f[..., 1] ** 2 + (f[..., 2] - 255.0) ** 2)


def label_mask(mask: np.ndarray, connectivity: int = 4) -> tuple[np.ndarray, int]:
    """Label connected True regions. Returns (labels[H,W] int32, count)."""
    if connectivity not in (4, 8):
        raise ValueError("connectivity must be 4 or 8")
    if _ndi is not None:
        structure = np.ones((3, 3), dtype=int) if connectivity == 8 else None
        labels, n = _ndi.label(mask, structure=structure)
        return labels.astype(np.int32), int(n)
    return _label_fallback(mask, connectivity)


def _label_fallback(mask: np.ndarray, connectivity: int) -> tuple[np.ndarray, int]:
    h, w = mask.shape
    labels = np.zeros((h, w), dtype=np.int32)
    steps = [(1, 0), (-1, 0), (0, 1), (0, -1)]
    if connectivity == 8:
        steps += [(1, 1), (1, -1), (-1, 1), (-1, -1)]
    n = 0
    for sy, sx in zip(*np.nonzero(mask)):
        if labels[sy, sx]:
            continue
        n += 1
        labels[sy, sx] = n
        q: deque[tuple[int, int]] = deque([(int(sy), int(sx))])
        while q:
            y, x = q.popleft()
            for dy, dx in steps:
                ny, nx = y + dy, x + dx
                if 0 <= ny < h and 0 <= nx < w and mask[ny, nx] and not labels[ny, nx]:
                    labels[ny, nx] = n
                    q.append((ny, nx))
    return labels, n


# --------------------------------------------------------------------------- chroma key
def chroma_key(
    img: Image.Image,
    threshold: float = 100,
    edge_threshold: float = 150,
    despill: bool = False,
) -> Image.Image:
    """Remove a solid #FF00FF background. Returns a new RGBA image.

    Two stages (same semantics as the original sprite scripts):
      1. every pixel closer than `threshold` to magenta becomes transparent;
      2. any pixel closer than `edge_threshold` that is connected (8-neighbour) to the
         image border through such pixels is also removed - this eats anti-aliased pink
         fringes without punching holes in magenta-ish pixels *inside* the subject.
    `despill=True` additionally neutralises pink tint on opaque pixels hugging the cut.
    """
    arr = np.array(to_rgba(img))
    already = arr[..., 3] == 0
    dist = magenta_distance(arr)
    core = (dist < threshold) & ~already
    reachable = (dist < max(edge_threshold, threshold)) | already
    labels, _ = label_mask(reachable, 8)
    border = np.unique(np.concatenate([labels[0], labels[-1], labels[:, 0], labels[:, -1]]))
    border = border[border > 0]
    clear = core | (np.isin(labels, border) & ~already)
    arr[clear] = 0
    out = Image.fromarray(arr, "RGBA")
    return despill_magenta(out) if despill else out


def despill_magenta(img: Image.Image, radius: int = 2, min_spill: float = 20.0) -> Image.Image:
    """Pull pink tint out of opaque pixels within `radius` px of transparency."""
    arr = np.array(to_rgba(img)).astype(np.float32)
    transparent = (arr[..., 3] == 0).astype(np.uint8) * 255
    grown = np.array(Image.fromarray(transparent, "L").filter(ImageFilter.MaxFilter(2 * radius + 1))) > 0
    near = grown & (arr[..., 3] > 0)
    r, g, b = arr[..., 0], arr[..., 1], arr[..., 2]
    spill = np.maximum(0.0, (r + b) / 2.0 - g)
    sel = near & (spill > min_spill)
    r[sel] -= spill[sel] * 0.5
    b[sel] -= spill[sel] * 0.5
    g[sel] += spill[sel] * 0.1
    arr[..., :3] = np.clip(arr[..., :3], 0, 255)
    return Image.fromarray(arr.astype(np.uint8), "RGBA")


def magenta_residue(img: Image.Image, alpha_min: int = 128) -> dict:
    """How much magenta is left in the opaque part of a *keyed* image (QC)."""
    arr = np.array(to_rgba(img))
    opaque = arr[..., 3] >= alpha_min
    n_opaque = int(opaque.sum())
    if n_opaque == 0:
        return {"opaque_pixels": 0, "magenta_pixels": 0, "fraction": 0.0}
    f = arr[..., :3].astype(np.float32)
    r, g, b = f[..., 0], f[..., 1], f[..., 2]
    pink = (magenta_distance(arr) < 120) | ((r > 200) & (b > 200) & (g < 90))
    m = int((pink & opaque).sum())
    return {"opaque_pixels": n_opaque, "magenta_pixels": m, "fraction": round(m / n_opaque, 5)}


# --------------------------------------------------------------------------- geometry
def alpha_bbox(img: Image.Image, alpha_min: int = 0) -> BBox | None:
    """Bounding box of pixels with alpha > alpha_min, as (x0, y0, x1, y1) exclusive."""
    a = np.array(to_rgba(img))[..., 3]
    ys, xs = np.nonzero(a > alpha_min)
    if ys.size == 0:
        return None
    return int(xs.min()), int(ys.min()), int(xs.max()) + 1, int(ys.max()) + 1


def pad_bbox(bbox: BBox, padding: int, width: int, height: int) -> BBox:
    x0, y0, x1, y1 = bbox
    return max(0, x0 - padding), max(0, y0 - padding), min(width, x1 + padding), min(height, y1 + padding)


def bbox_touches_edge(bbox: BBox | None, width: int, height: int, margin: int = 0) -> bool:
    if not bbox:
        return False
    x0, y0, x1, y1 = bbox
    return x0 <= margin or y0 <= margin or x1 >= width - margin or y1 >= height - margin


def trim_border(img: Image.Image, px: int = 4) -> Image.Image:
    w, h = img.size
    if px > 0 and w > px * 2 and h > px * 2:
        return img.crop((px, px, w - px, h - px))
    return img


def clean_edges(img: Image.Image, depth: int = 3) -> Image.Image:
    """Clear dark / magenta-ish opaque pixels in the outer `depth` rings (grid-line residue)."""
    if depth <= 0:
        return img
    arr = np.array(to_rgba(img))
    h, w = arr.shape[:2]
    bad = ((arr[..., :3] < 40).all(axis=2)) | (magenta_distance(arr) < 150)
    bad &= arr[..., 3] > 0
    ring = np.zeros((h, w), dtype=bool)
    for d in range(min(depth, (min(h, w) + 1) // 2)):
        ring[d, :] = ring[h - 1 - d, :] = True
        ring[:, d] = ring[:, w - 1 - d] = True
    arr[bad & ring] = 0
    return Image.fromarray(arr, "RGBA")


def components(img: Image.Image, min_area: int = 1, connectivity: int = 4):
    """Connected components of the alpha channel.

    Returns (list_of_dicts_sorted_by_area_desc, label_image). Each dict has
    id, area, bbox (x0,y0,x1,y1 exclusive) and touches_edge.
    """
    alpha = np.array(to_rgba(img))[..., 3] > 0
    h, w = alpha.shape
    labels, n = label_mask(alpha, connectivity)
    out: list[dict] = []
    if n:
        ys, xs = np.nonzero(labels)
        lab = labels[ys, xs]
        order = np.argsort(lab, kind="stable")
        lab, ys, xs = lab[order], ys[order], xs[order]
        starts = np.flatnonzero(np.r_[True, lab[1:] != lab[:-1]])
        ids = lab[starts]
        areas = np.diff(np.r_[starts, lab.size])
        x0 = np.minimum.reduceat(xs, starts)
        x1 = np.maximum.reduceat(xs, starts) + 1
        y0 = np.minimum.reduceat(ys, starts)
        y1 = np.maximum.reduceat(ys, starts) + 1
        for i in range(ids.size):
            if int(areas[i]) < min_area:
                continue
            out.append(
                {
                    "id": int(ids[i]),
                    "area": int(areas[i]),
                    "bbox": (int(x0[i]), int(y0[i]), int(x1[i]), int(y1[i])),
                    "touches_edge": bool(x0[i] == 0 or y0[i] == 0 or x1[i] == w or y1[i] == h),
                }
            )
    out.sort(key=lambda c: c["area"], reverse=True)
    return out, labels


def keep_component(img: Image.Image, labels: np.ndarray, comp_id: int) -> Image.Image:
    arr = np.array(to_rgba(img))
    arr[labels != comp_id] = 0
    return Image.fromarray(arr, "RGBA")


def fit_into_cell(
    frame: Image.Image,
    cell_w: int,
    cell_h: int,
    scale: float,
    align: str = "center",
    fit_scale: float = 0.85,
) -> tuple[Image.Image, tuple[int, int], tuple[int, int]]:
    """Scale `frame` by `scale` and paste into a transparent cell. Returns (cell, size, pos)."""
    cell = Image.new("RGBA", (cell_w, cell_h), (0, 0, 0, 0))
    fw, fh = frame.size
    if fw <= 0 or fh <= 0:
        return cell, (0, 0), (0, 0)
    nw, nh = max(1, int(fw * scale)), max(1, int(fh * scale))
    resized = frame.resize((nw, nh), Image.Resampling.LANCZOS)
    x = (cell_w - nw) // 2
    if align in ("bottom", "feet"):
        pad = max(0, int(cell_h * (1 - fit_scale) * 0.5))
        y = cell_h - nh - pad
    else:
        y = (cell_h - nh) // 2
    cell.paste(resized, (x, y))
    return cell, (nw, nh), (x, y)


def compose_grid(frames: Iterable[Image.Image], rows: int, cols: int, cell_w: int, cell_h: int | None = None) -> Image.Image:
    cell_h = cell_h or cell_w
    canvas = Image.new("RGBA", (cols * cell_w, rows * cell_h), (0, 0, 0, 0))
    for i, fr in enumerate(frames):
        r, c = divmod(i, cols)
        canvas.paste(fr, (c * cell_w, r * cell_h), fr)
    return canvas


def checker_background(size: tuple[int, int], tile: int = 8) -> Image.Image:
    """Neutral checkerboard for previews/contact sheets (so transparency is visible)."""
    w, h = size
    yy, xx = np.mgrid[0:h, 0:w]
    board = (((yy // tile) + (xx // tile)) % 2) * 24 + 52
    rgb = np.stack([board, board, board + 6], axis=-1).astype(np.uint8)
    return Image.fromarray(rgb, "RGB").convert("RGBA")
