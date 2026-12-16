"""Tile tools: the mandatory 'real 2x2 repeat' seam check, repeat previews, tileset slicing."""
from __future__ import annotations

from pathlib import Path
from typing import Any

import numpy as np
from PIL import Image

from . import imaging as im


def _mad(a: np.ndarray, b: np.ndarray) -> float:
    return float(np.abs(a.astype(np.float32) - b.astype(np.float32)).mean())


def tile_seam_check(tile_path: str | Path, output_dir: str | Path, *, repeat: int = 2,
                    seam_ratio_limit: float = 1.6, tone_limit: float = 0.06) -> dict[str, Any]:
    """Tile a texture `repeat`x`repeat` and quantify visible seams + large-scale tone drift.

    seam_ratio  = mean |pixel difference| across the wrap-around joins / mean |difference| between
                  neighbouring pixels *inside* the tile. ~1.0 = seamless; >seam_ratio_limit = visible seam.
    tone_spread = relative spread of the four quadrant mean colours (>tone_limit => checkerboarding risk).
    Motif repetition (one recognisable clump repeating) cannot be measured - LOOK at repeat-preview.png.
    """
    out = Path(output_dir)
    out.mkdir(parents=True, exist_ok=True)
    img = Image.open(tile_path).convert("RGBA")
    a = np.array(img).astype(np.float32)[..., :3]
    h, w = a.shape[:2]
    if h < 4 or w < 4:
        raise ValueError("tile too small")
    inner_x = np.abs(np.diff(a, axis=1)).mean()
    inner_y = np.abs(np.diff(a, axis=0)).mean()
    inner = max(float((inner_x + inner_y) / 2), 1e-3)
    seam_x = _mad(a[:, 0], a[:, -1])   # right edge meets next tile's left edge
    seam_y = _mad(a[0], a[-1])
    ratio_x, ratio_y = seam_x / inner, seam_y / inner
    quads = [a[:h // 2, :w // 2], a[:h // 2, w // 2:], a[h // 2:, :w // 2], a[h // 2:, w // 2:]]
    means = np.array([q.reshape(-1, 3).mean(axis=0) for q in quads])
    tone = float(means.std(axis=0).mean() / max(means.mean(), 1.0))
    comp = Image.new("RGBA", (w * repeat, h * repeat))
    for y in range(repeat):
        for x in range(repeat):
            comp.paste(img, (x * w, y * h))
    comp_path = out / "repeat-preview.png"
    comp.save(comp_path)
    issues = []
    if ratio_x > seam_ratio_limit:
        issues.append(f"visible vertical seam on the left/right join (ratio {ratio_x:.2f})")
    if ratio_y > seam_ratio_limit:
        issues.append(f"visible horizontal seam on the top/bottom join (ratio {ratio_y:.2f})")
    if tone > tone_limit:
        issues.append(f"large-scale tone gradient (quadrant spread {tone:.3f}) - will checkerboard")
    return {"passed": not issues, "issues": issues, "seam_ratio_x": round(ratio_x, 3), "seam_ratio_y": round(ratio_y, 3),
            "tone_spread": round(tone, 4), "preview": str(comp_path),
            "note": "Also inspect the preview for any motif you can point at in more than one quadrant."}


def slice_tileset(image_path: str | Path, rows: int, cols: int, output_dir: str | Path, *,
                  labels: list[str] | None = None, tile_size: int | None = None) -> dict[str, Any]:
    """Cut an edge-to-edge tileset image into equal tiles (no keying - tiles are opaque).

    Default labels are row-major `tile-<r>-<c>`; pass `labels` (len rows*cols) e.g. for a 3x3
    transition set: [NW,N,NE,W,C,E,SW,S,SE]. Optionally resample to tile_size (nearest neighbour).
    """
    img = Image.open(image_path).convert("RGBA")
    W, H = img.size
    cw, ch = W // cols, H // rows
    if labels and len(labels) != rows * cols:
        raise ValueError(f"need {rows * cols} labels")
    out = Path(output_dir)
    out.mkdir(parents=True, exist_ok=True)
    tiles = []
    for r in range(rows):
        for c in range(cols):
            name = labels[r * cols + c] if labels else f"tile-{r}-{c}"
            t = img.crop((c * cw, r * ch, (c + 1) * cw, (r + 1) * ch))
            if tile_size:
                t = t.resize((tile_size, tile_size), Image.Resampling.NEAREST)
            p = out / f"{name}.png"
            t.save(p)
            tiles.append({"label": name, "grid": [r, c], "file": str(p), "size": list(t.size)})
    leftover = [W - cw * cols, H - ch * rows]
    return {"tiles": tiles, "cell": [cw, ch], "leftover_px": leftover,
            "warning": "image size is not an exact multiple of the grid; edge pixels were dropped" if any(leftover) else None}


def rotation_variants(tile_path: str | Path, output_dir: str | Path, *, stem: str | None = None) -> dict[str, Any]:
    """Write 0/90/180/270 rotations of an edge/corner tile. Only valid when the art encodes no
    direction (no directional light, no gravity cues, no text) - see the game-tilesets skill."""
    img = Image.open(tile_path).convert("RGBA")
    if img.width != img.height:
        raise ValueError("rotation needs a square tile")
    out = Path(output_dir)
    out.mkdir(parents=True, exist_ok=True)
    stem = stem or Path(tile_path).stem
    files = {}
    for deg in (0, 90, 180, 270):
        p = out / f"{stem}-r{deg}.png"
        img.rotate(-deg, expand=False).save(p)  # clockwise
        files[str(deg)] = str(p)
    return {"files": files}
