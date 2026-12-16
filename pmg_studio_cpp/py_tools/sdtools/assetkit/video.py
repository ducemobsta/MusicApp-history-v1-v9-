"""Video -> dense sprite frames (the deterministic half of the old `video2dsprite` skill).

Needs ffmpeg on PATH. Video *generation* is a backend capability (`image_to_video`), not done here.
"""
from __future__ import annotations

import json
import math
import shutil
import subprocess
from pathlib import Path
from typing import Any, Sequence

import numpy as np
from PIL import Image

from . import imaging as im


def parse_counts(text: str | Sequence[int]) -> list[int]:
    parts = text.split(",") if isinstance(text, str) else list(text)
    counts = [int(str(p).strip()) for p in parts if str(p).strip()]
    if not counts or any(c < 1 for c in counts):
        raise ValueError("frame counts must be positive integers, e.g. '8,16,24'")
    return counts


def sample_indices(n_total: int, n_want: int) -> list[int]:
    if n_total <= 0:
        return []
    if n_want >= n_total:
        return list(range(n_total))
    if n_want == 1:
        return [0]
    return [int(round(i * (n_total - 1) / (n_want - 1))) for i in range(n_want)]


def extract_frames(video: str | Path, out_dir: str | Path, fps: float = 0.0) -> list[Path]:
    out = Path(out_dir)
    out.mkdir(parents=True, exist_ok=True)
    for old in out.glob("frame_*.png"):
        old.unlink()
    ffmpeg = shutil.which("ffmpeg")
    if not ffmpeg:
        raise RuntimeError("ffmpeg not found on PATH - install ffmpeg to extract video frames.")
    pattern = str(out / "frame_%04d.png")
    # (Shattered Dreams) a local file only (no network / concat protocols), no stdin; capped run time
    base = [ffmpeg, "-nostdin", "-y", "-loglevel", "error", "-protocol_whitelist", "file", "-i", str(video)]
    attempts = ([base + ["-vf", f"fps={fps}", pattern]] if fps and fps > 0 else
                [base + ["-fps_mode", "passthrough", pattern], base + ["-vsync", "0", pattern]])
    last = ""
    for cmd in attempts:
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=600)
        if p.returncode == 0:
            break
        last = p.stderr or p.stdout
    else:
        raise RuntimeError("ffmpeg failed:\n" + last)
    frames = sorted(out.glob("frame_*.png"))
    if not frames:
        raise RuntimeError(f"no frames extracted into {out}")
    return frames


def video_chroma_key(img: Image.Image, dist: float = 55.0) -> Image.Image:
    """Key a *video* frame (softer magenta than a still: compression smears it).

    Magenta-ish pixels connected to the image border are removed; magenta-ish pixels trapped
    inside the subject keep their colour but are de-spilled and made partly transparent.
    """
    arr = np.array(im.to_rgba(img))
    d = im.magenta_distance(arr)
    f = arr[..., :3].astype(np.float32)
    r, g, b = f[..., 0], f[..., 1], f[..., 2]
    pinkish = (r > 160) & (b > 160) & (g < 140) & ((r + b) / 2 - g > 40)
    key = (d <= dist) | pinkish
    labels, _ = im.label_mask(key, 4)
    border = np.unique(np.concatenate([labels[0], labels[-1], labels[:, 0], labels[:, -1]]))
    border = border[border > 0]
    bg = np.isin(labels, border)
    out = arr.copy()
    out[bg, 3] = 0
    fringe = key & ~bg
    if fringe.any():
        fr = out[fringe].astype(np.float32)
        rr, gg, bb, aa = fr[:, 0], fr[:, 1], fr[:, 2], fr[:, 3]
        spill = np.maximum(0.0, (rr + bb) / 2.0 - gg)
        fr[:, 0] = np.clip(rr - spill * 0.35, 0, 255)
        fr[:, 2] = np.clip(bb - spill * 0.35, 0, 255)
        fr[:, 1] = np.clip(gg + spill * 0.15, 0, 255)
        fr[:, 3] = np.clip(aa * np.clip(1.0 - spill / 180.0, 0.15, 1.0), 0, 255)
        out[fringe] = fr.astype(np.uint8)
    out[out[..., 3] == 0, :3] = 0
    return Image.fromarray(out, "RGBA")


def clean_frames(raw_dir: str | Path, clean_dir: str | Path, dist: float = 55.0) -> list[Path]:
    raws = sorted(Path(raw_dir).glob("frame_*.png"))
    if not raws:
        raise RuntimeError(f"no raw frames in {raw_dir}")
    Path(clean_dir).mkdir(parents=True, exist_ok=True)
    outs = []
    for i, p in enumerate(raws):
        o = Path(clean_dir) / f"clean_{i:04d}.png"
        video_chroma_key(Image.open(p), dist).save(o)
        outs.append(o)
    return outs


def normalize_sprite(img: Image.Image, cell: int = 128, body_height: int = 100, foot_y: int = 118,
                     anchor: str = "feet") -> Image.Image:
    """Crop to content, scale to `body_height`, drop onto a cell with feet on `foot_y`."""
    canvas = Image.new("RGBA", (cell, cell), (0, 0, 0, 0))
    bb = im.alpha_bbox(img, 32)
    if not bb:
        return canvas
    crop = img.crop(bb)
    cw, ch = crop.size
    s = body_height / float(ch)
    nw, nh = max(1, round(cw * s)), max(1, round(ch * s))
    if nw > cell - 4:
        s = (cell - 4) / float(cw)
        nw, nh = max(1, round(cw * s)), max(1, round(ch * s))
    if nh > cell - 4:
        s = (cell - 4) / float(ch)
        nw, nh = max(1, round(cw * s)), max(1, round(ch * s))
    rs = crop.resize((nw, nh), Image.Resampling.LANCZOS)
    x = (cell - nw) // 2
    y = (cell - nh) // 2 if anchor == "center" else min(max(0, foot_y - nh), max(0, cell - nh))
    canvas.paste(rs, (x, y), rs)
    return canvas


def _gif_ms(n: int) -> int:
    return 25 if n >= 40 else 40 if n >= 20 else 60 if n >= 12 else 80


def build_exports(sprites: Sequence[Image.Image], sprite_dir: Path, tag: str, n_frames: int,
                  action: str = "run", gif_ms: int | None = None) -> dict[str, Any]:
    sub = sprite_dir / tag if tag else sprite_dir
    sub.mkdir(parents=True, exist_ok=True)
    paths = []
    for i, sp in enumerate(sprites):
        p = sub / f"sprite_{i + 1:02d}.png"
        sp.save(p)
        paths.append(str(p))
    size = sprites[0].width
    strip = im.compose_grid(sprites, 1, len(sprites), size)
    strip_p = sprite_dir / f"{action}-strip-{n_frames}.png"
    strip.save(strip_p)
    cols = 8 if n_frames >= 16 else 4
    grid = im.compose_grid(sprites, math.ceil(len(sprites) / cols), cols, size)
    grid_p = sprite_dir / f"{action}-grid-{n_frames}.png"
    grid.save(grid_p)
    ms = gif_ms or _gif_ms(n_frames)
    gifs = []
    for sp in sprites:
        bg = Image.new("RGBA", sp.size, (30, 30, 40, 255))
        bg.paste(sp, (0, 0), sp)
        gifs.append(bg.convert("P", palette=Image.Palette.ADAPTIVE, colors=255))
    gif_p = sprite_dir / f"{action}-preview-{n_frames}.gif"
    gifs[0].save(gif_p, save_all=True, append_images=gifs[1:], duration=ms, loop=0, disposal=2)
    return {"count": n_frames, "tag": tag, "sprites": paths, "strip": str(strip_p), "grid": str(grid_p),
            "gif": str(gif_p), "gif_ms": ms}


def sample_and_export(clean_dir: str | Path, out_dir: str | Path, frame_counts: Sequence[int], *,
                      cell: int = 128, body_height: int = 100, foot_y: int = 118, anchor: str = "feet",
                      action: str = "run", index_range: tuple[int, int] | None = None) -> dict[str, Any]:
    """Evenly sample cleaned frames into normalised sets (optionally only within [start, end))."""
    cleans = sorted(Path(clean_dir).glob("clean_*.png"))
    if not cleans:
        raise RuntimeError(f"no cleaned frames in {clean_dir}")
    lo, hi = index_range if index_range else (0, len(cleans))
    if not (0 <= lo < hi <= len(cleans)):
        raise ValueError(f"index_range {index_range} invalid for {len(cleans)} frames")
    window = cleans[lo:hi]
    sprite_dir = Path(out_dir) / "sprite"
    sprite_dir.mkdir(parents=True, exist_ok=True)
    sets = []
    for n_want in frame_counts:
        idxs = sample_indices(len(window), n_want)
        sprites = [normalize_sprite(Image.open(window[i]).convert("RGBA"), cell, body_height, foot_y, anchor) for i in idxs]
        info = build_exports(sprites, sprite_dir, f"x{n_want}", n_want, action)
        info["indices"] = [lo + i for i in idxs]
        sets.append(info)
    return {"total_clean": len(cleans), "window": [lo, hi], "sets": sets}


def detect_cycle(clean_dir: str | Path, *, min_len: int = 8, max_len: int | None = None, probe: int = 64,
                 anchor: str = "feet") -> dict[str, Any]:
    """Find the best single loop (start, end) in a multi-cycle clip.

    Compares normalised, downscaled frames pairwise and picks the (start, end) with the smallest
    difference, i.e. the frame at `end` looks like the frame at `start`. Frames [start, end) are
    one cycle; pass `index_range=[start, end]` to sample_and_export for a seamless loop.
    """
    cleans = sorted(Path(clean_dir).glob("clean_*.png"))
    n = len(cleans)
    if n < min_len + 1:
        raise ValueError(f"need at least {min_len + 1} frames, have {n}")
    arrs = []
    for p in cleans:
        s = normalize_sprite(Image.open(p).convert("RGBA"), probe, int(probe * 0.78), int(probe * 0.92), anchor)
        a = np.array(s).astype(np.float32) / 255.0
        a[..., :3] *= a[..., 3:4]
        arrs.append(a)
    stack = np.stack(arrs)
    max_len = min(max_len or n - 1, n - 1)
    start_limit = max(1, n - min_len)
    cands = []
    for s in range(0, start_limit):
        for e in range(s + min_len, min(n, s + max_len + 1)):
            cands.append((float(np.abs(stack[s] - stack[e]).mean()), s, e))
    best_d = min(c[0] for c in cands)
    # shortest loop whose closure is near the best one (multiples of the true period tie on closure)
    ok = [c for c in cands if c[0] <= best_d * 1.5 + 1e-4]
    d, s, e = min(ok, key=lambda c: (c[2] - c[1], c[1]))
    steps = float(np.mean([np.abs(stack[i] - stack[i + 1]).mean() for i in range(s, e)]))
    return {"start": s, "end": e, "length": e - s, "closure_diff": round(d, 5), "mean_step_diff": round(steps, 5),
            "closure_ratio": round(d / steps, 2) if steps > 0 else None,
            "note": "Frames [start, end) form one loop; end ~ start. Ratio near/below 1 = good loop."}


def video_to_sprite(video: str | Path, out_dir: str | Path, *, name: str = "clip", frame_counts: str | Sequence[int] = "8,16,24,48",
                    cell_size: int = 128, body_height: int = 100, foot_y: int = 118, fps: float = 0.0, dist: float = 55.0,
                    anchor: str = "feet", action: str = "run", cycle: str = "none", min_cycle_len: int = 8) -> dict[str, Any]:
    """extract -> chroma -> (optionally detect one loop) -> sample/normalise/export. Writes pipeline-meta.json."""
    video = Path(video)
    if not video.is_file():
        raise FileNotFoundError(video)
    out = Path(out_dir)
    raws = extract_frames(video, out / "frames-raw", fps)
    clean_frames(out / "frames-raw", out / "frames-clean", dist)
    counts = parse_counts(frame_counts)
    rng = None
    cyc = None
    if cycle == "auto":
        cyc = detect_cycle(out / "frames-clean", min_len=min_cycle_len, anchor=anchor)
        rng = (cyc["start"], cyc["end"])
    sampled = sample_and_export(out / "frames-clean", out, counts, cell=cell_size, body_height=body_height,
                                foot_y=foot_y, anchor=anchor, action=action, index_range=rng)
    meta = {"name": name, "video": str(video), "raw_frames": len(raws), "chroma_dist": dist, "cell_size": cell_size,
            "body_height": body_height, "foot_y": foot_y, "anchor": anchor, "action": action, "cycle": cyc, **sampled}
    (out / "pipeline-meta.json").write_text(json.dumps(meta, indent=2), encoding="utf-8")
    return meta
