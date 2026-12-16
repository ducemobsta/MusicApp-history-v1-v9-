"""Sprite-sheet postprocessing: chroma key -> split grid -> normalise -> sheet/GIF/meta.

This is the deterministic half of the old `generate2dsprite` skill. It never invents art.
"""
from __future__ import annotations

import json
import re
from pathlib import Path
from typing import Any

import numpy as np
from PIL import Image

from . import imaging as im

# mode -> (rows, cols). Anything not listed needs explicit rows+cols.
GRID_SHAPES: dict[str, tuple[int, int]] = {
    "evolution": (2, 2), "idle": (2, 2), "cast": (2, 3), "attack": (2, 2), "shoot": (2, 2),
    "jump": (2, 2), "hurt": (2, 2), "combat": (2, 2), "actions": (2, 2), "walk": (2, 2),
    "run": (2, 2), "hover": (2, 2), "charge": (2, 2), "projectile": (2, 2), "impact": (2, 2),
    "explode": (2, 2), "death": (2, 3), "fx": (2, 2), "sheet": (2, 2), "player_walk": (2, 2),
    "player_actions": (2, 2), "npc_walk": (2, 2), "player_sheet": (4, 4),
}
SINGLE_MODES = frozenset({"single", "player", "npc"})

_N = lambda p, n: [f"{p}-{i + 1}" for i in range(n)]  # noqa: E731
FRAME_LABELS: dict[str, list[str]] = {
    "evolution": _N("stage", 4), "idle": _N("idle", 4), "cast": _N("cast", 6), "attack": _N("attack", 4),
    "shoot": _N("shoot", 4), "jump": _N("jump", 4), "hurt": _N("hurt", 4),
    "combat": ["attack-1", "attack-2", "hurt-1", "hurt-2"], "actions": ["idle-1", "idle-2", "attack", "hurt"],
    "walk": _N("walk", 4), "run": _N("run", 4), "hover": _N("hover", 4), "charge": _N("charge", 4),
    "projectile": _N("projectile", 4), "impact": _N("impact", 4), "explode": _N("explode", 4),
    "death": _N("death", 6), "fx": _N("fx", 4), "sheet": _N("frame", 4),
    "player_walk": _N("walk-down", 4), "player_actions": ["idle", "walk", "attack", "hurt"],
    "npc_walk": _N("walk-down", 4),
    "player_sheet": [f"{d}-{i}" for d in ("down", "left", "right", "up") for i in range(1, 5)],
}
DIRECTIONS = ("down", "left", "right", "up")
ALIGNS = ("center", "bottom", "feet", "preserve")


def slugify(text: str, default: str = "sprite") -> str:
    return re.sub(r"[^a-zA-Z0-9]+", "-", text.strip().lower()).strip("-") or default


# --------------------------------------------------------------------------- GIF
def save_transparent_gif(frames: list[Image.Image], out_path: Path, duration_ms: int = 200) -> None:
    """Looping GIF with a hard 1-bit alpha (GIF cannot do partial transparency)."""
    if not frames:
        raise ValueError("No frames to encode.")
    key = (255, 0, 254)
    w, h = frames[0].size
    stacked = Image.new("RGB", (w, h * len(frames)), key)
    for i, fr in enumerate(frames):
        r, g, b, a = im.to_rgba(fr).split()
        mask = a.point(lambda v: 255 if v >= 128 else 0)
        stacked.paste(Image.merge("RGB", (r, g, b)), (0, i * h), mask)
    pal = stacked.convert("P", palette=Image.Palette.ADAPTIVE, colors=256, dither=Image.Dither.NONE)
    palette = list(pal.getpalette() or [])
    palette += [0] * (768 - len(palette))
    key_idx = next((i for i in range(256) if palette[i * 3 : i * 3 + 3] == list(key)), None)
    if key_idx is None:
        key_idx = min(range(256), key=lambda i: sum((palette[i * 3 + c] - key[c]) ** 2 for c in range(3)))
    if key_idx != 0:  # transparency index must be 0: swap entries
        lut = np.arange(256, dtype=np.uint8)
        lut[0], lut[key_idx] = key_idx, 0
        pal = Image.fromarray(lut[np.array(pal)], mode="P")
        for c in range(3):
            palette[c], palette[key_idx * 3 + c] = palette[key_idx * 3 + c], palette[c]
        pal.putpalette(palette)
    outs = [pal.crop((0, i * h, w, (i + 1) * h)) for i in range(len(frames))]
    outs[0].save(out_path, format="GIF", save_all=True, append_images=outs[1:], duration=duration_ms,
                 loop=0, disposal=2, transparency=0, background=0)


# --------------------------------------------------------------------------- grid split
def split_grid(
    cleaned: Image.Image, rows: int, cols: int, cell_size: int, *, fit_scale: float = 0.85,
    trim_border_px: int = 4, edge_clean_depth: int = 3, align: str = "center", shared_scale: bool = True,
    component_mode: str = "all", component_padding: int = 0, min_component_area: int = 1,
    edge_touch_margin: int = 0,
) -> tuple[list[Image.Image], list[dict[str, Any]]]:
    """Cut an already-keyed sheet into normalised cell_size x cell_size frames + per-frame QC."""
    if component_mode not in ("all", "largest"):
        raise ValueError("component_mode must be 'all' or 'largest'")
    if align not in ALIGNS:
        raise ValueError(f"align must be one of {ALIGNS}")
    W, H = cleaned.size
    cw, ch = W // cols, H // rows
    if cw < 8 or ch < 8:
        raise ValueError(f"cells would be {cw}x{ch}px - image {W}x{H} is too small for {rows}x{cols}")
    crops: list[Image.Image] = []
    offsets: list[tuple[int, int]] = []  # crop origin inside the trimmed cell
    info: list[dict[str, Any]] = []
    for r in range(rows):
        for c in range(cols):
            box = (c * cw, r * ch, (c + 1) * cw, (r + 1) * ch)
            cell = cleaned.crop(box)
            edge_touch = im.bbox_touches_edge(im.alpha_bbox(cell), cw, ch, edge_touch_margin)
            frame = im.clean_edges(im.trim_border(cell, trim_border_px), edge_clean_depth)
            comps, labels = im.components(frame, min_area=min_component_area)
            sel = None
            if component_mode == "largest" and comps:
                sel = comps[0]
                bbox = im.pad_bbox(sel["bbox"], component_padding, frame.width, frame.height)
                frame = im.keep_component(frame, labels, sel["id"])
            else:
                bbox = im.alpha_bbox(frame)
            if bbox:
                frame = frame.crop(bbox)
            crops.append(frame)
            offsets.append((bbox[0], bbox[1]) if bbox else (0, 0))
            info.append({
                "grid": [r, c], "source_box": list(box), "component_mode": component_mode,
                "component_count": len(comps),
                "selected_component_area": sel["area"] if sel else None,
                "selected_component_bbox": list(sel["bbox"]) if sel else None,
                "crop_bbox": list(bbox) if bbox else None, "edge_touch": edge_touch,
                "empty": bbox is None,
            })

    common = None
    if shared_scale:
        mw = max((f.width for f in crops), default=0)
        mh = max((f.height for f in crops), default=0)
        if mw and mh:
            common = min(cell_size / mw, cell_size / mh) * fit_scale

    frames: list[Image.Image] = []
    tw, th = cw - 2 * max(trim_border_px, 0), ch - 2 * max(trim_border_px, 0)
    for i, fr in enumerate(crops):
        if fr.width <= 0 or fr.height <= 0 or info[i]["empty"]:
            frames.append(Image.new("RGBA", (cell_size, cell_size), (0, 0, 0, 0)))
            info[i].update(output_size=[0, 0], paste_position=[0, 0], body_height=0, body_width=0)
            continue
        scale = common or min(cell_size / fr.width, cell_size / fr.height) * fit_scale
        if align == "preserve":
            nw, nh = max(1, int(fr.width * scale)), max(1, int(fr.height * scale))
            resized = fr.resize((nw, nh), Image.Resampling.LANCZOS)
            # keep the frame's centre offset from the trimmed-cell centre, scaled, clamped in-cell
            ccx = offsets[i][0] + fr.width / 2 - tw / 2
            ccy = offsets[i][1] + fr.height / 2 - th / 2
            x = int(round(cell_size / 2 + ccx * scale - nw / 2))
            y = int(round(cell_size / 2 + ccy * scale - nh / 2))
            x, y = min(max(0, x), cell_size - nw), min(max(0, y), cell_size - nh)
            cell_img = Image.new("RGBA", (cell_size, cell_size), (0, 0, 0, 0))
            cell_img.paste(resized, (x, y))
            size, pos = (nw, nh), (x, y)
        else:
            cell_img, size, pos = im.fit_into_cell(fr, cell_size, cell_size, scale, align, fit_scale)
        frames.append(cell_img)
        info[i].update(output_size=list(size), paste_position=list(pos), body_height=size[1], body_width=size[0])
    return frames, info


def _resolve_grid(mode: str, rows: int | None, cols: int | None) -> tuple[int, int] | None:
    if (rows is None) != (cols is None):
        raise ValueError("Custom grids require both rows and cols.")
    if rows is not None:
        return rows, cols  # type: ignore[return-value]
    if mode in GRID_SHAPES:
        return GRID_SHAPES[mode]
    if mode in SINGLE_MODES:
        return None
    raise ValueError(
        f"Mode '{mode}' has no default grid. Pass rows and cols, use one of "
        f"{sorted(GRID_SHAPES)}, or a single-frame mode {sorted(SINGLE_MODES)}."
    )


def process_sheet(
    input_path: str | Path, output_dir: str | Path, *, mode: str = "sheet", rows: int | None = None,
    cols: int | None = None, cell_size: int | None = None, label_prefix: str | None = None,
    labels: list[str] | None = None, threshold: int = 100, edge_threshold: int = 150, fit_scale: float = 0.85,
    trim_border: int = 4, edge_clean_depth: int = 3, align: str = "center", shared_scale: bool = True,
    component_mode: str = "all", component_padding: int = 0, min_component_area: int = 1,
    edge_touch_margin: int = 0, reject_edge_touch: bool = False, despill: bool = False,
    duration_ms: int = 200, prompt: str | None = None,
) -> dict[str, Any]:
    """Key a magenta-background sheet, split it, normalise frames, and write the bundle.

    Writes: raw-sheet.png, raw-sheet-clean.png, <label>.png per frame, sheet-transparent.png,
    animation.gif (or per-direction strips/GIFs for player_sheet), prompt-used.txt, pipeline-meta.json.
    Returns the metadata dict (also saved). Raises ValueError on bad input; with
    reject_edge_touch=True also when any frame touches its cell edge (files are still written first).
    """
    out = Path(output_dir)
    out.mkdir(parents=True, exist_ok=True)
    raw = Image.open(input_path).convert("RGBA")
    shape = _resolve_grid(mode, rows, cols)
    custom = rows is not None
    meta: dict[str, Any] = {
        "mode": mode, "input": str(input_path), "threshold": threshold, "edge_threshold": edge_threshold,
        "duration_ms": duration_ms, "despill": despill, "size_in": list(raw.size),
    }
    if shape is None:
        size = cell_size or 256
        raw.save(out / "raw.png")
        cleaned = im.chroma_key(raw, threshold, edge_threshold, despill)
        bb = im.alpha_bbox(cleaned)
        canvas = Image.new("RGBA", (size, size), (0, 0, 0, 0))
        if bb:
            crop = cleaned.crop(bb)
            s = min(size / crop.width, size / crop.height) * 0.9
            nw, nh = max(1, int(crop.width * s)), max(1, int(crop.height * s))
            crop = crop.resize((nw, nh), Image.Resampling.LANCZOS)
            canvas.paste(crop, ((size - nw) // 2, (size - nh) // 2))
        canvas.save(out / "clean.png")
        meta.update(single_size=size, files=["raw.png", "clean.png"], frame_labels=["clean"], empty=bb is None)
    else:
        rows_, cols_ = shape
        cell = cell_size or (96 if (rows_, cols_) == (4, 4) else 128)
        raw.save(out / "raw-sheet.png")
        cleaned = im.chroma_key(raw, threshold, edge_threshold, despill)
        cleaned.save(out / "raw-sheet-clean.png")
        frames, qc = split_grid(
            cleaned, rows_, cols_, cell, fit_scale=fit_scale, trim_border_px=trim_border,
            edge_clean_depth=edge_clean_depth, align=align, shared_scale=shared_scale,
            component_mode=component_mode, component_padding=component_padding,
            min_component_area=min_component_area, edge_touch_margin=edge_touch_margin,
        )
        n = rows_ * cols_
        if labels:
            if len(labels) != n:
                raise ValueError(f"Need {n} labels for a {rows_}x{cols_} grid, got {len(labels)}")
            names = [slugify(x, "frame") for x in labels]
        elif custom or mode not in FRAME_LABELS or len(FRAME_LABELS[mode]) != n:
            names = _N(label_prefix or mode, n)
        else:
            names = FRAME_LABELS[mode]
        for nm, fr in zip(names, frames):
            fr.save(out / f"{nm}.png")
        im.compose_grid(frames, rows_, cols_, cell).save(out / "sheet-transparent.png")
        if mode == "player_sheet" and (rows_, cols_) == (4, 4):
            for ri, d in enumerate(DIRECTIONS):
                rf = frames[ri * 4 : ri * 4 + 4]
                im.compose_grid(rf, 1, 4, cell).save(out / f"{d}-strip.png")
                save_transparent_gif(rf, out / f"{d}.gif", duration_ms)
            meta["directions"] = list(DIRECTIONS)
        else:
            save_transparent_gif(frames, out / "animation.gif", duration_ms)
        meta.update(
            rows=rows_, cols=cols_, cell_size=cell, fit_scale=fit_scale, trim_border=trim_border,
            edge_clean_depth=edge_clean_depth, align=align, shared_scale=shared_scale,
            component_mode=component_mode, component_padding=component_padding,
            min_component_area=min_component_area, edge_touch_margin=edge_touch_margin,
            frame_labels=names, frames=qc,
            edge_touch_frames=[f["grid"] for f in qc if f["edge_touch"]],
            empty_frames=[f["grid"] for f in qc if f["empty"]],
        )
    if prompt:
        (out / "prompt-used.txt").write_text(prompt, encoding="utf-8")
    (out / "pipeline-meta.json").write_text(json.dumps(meta, indent=2), encoding="utf-8")
    if reject_edge_touch and meta.get("edge_touch_frames"):
        raise ValueError(f"Frames touch a cell edge: {meta['edge_touch_frames']} (regenerate with more margin)")
    return meta


# --------------------------------------------------------------------------- atlas
def load_sheet_frames(sheet_dir: str | Path) -> tuple[list[str], list[Image.Image]]:
    """Frame names + images of a process_sheet() output dir, in play order."""
    d = Path(sheet_dir)
    meta = json.loads((d / "pipeline-meta.json").read_text(encoding="utf-8"))
    names = meta["frame_labels"]
    return names, [Image.open(d / f"{n}.png").convert("RGBA") for n in names]


def assemble_atlas(
    actions: list[dict[str, Any]], output_dir: str | Path, *, name: str = "atlas",
    columns: int | None = None, pivot: tuple[float, float] | None = None,
) -> dict[str, Any]:
    """Deterministically pack QC-passed per-action sheets into one engine atlas.

    actions: [{"name": "run", "sheet_dir": "...", "fps": 12, "loop": true,
               "frames": [optional explicit list of png paths], "anchor": "feet|center"}]
    Each action starts on a new row. Writes <name>.png and <name>.json (TexturePacker
    "JSON hash" layout - frames/meta - plus an `animations` block with fps/loop).
    All frames are padded (never scaled) to the largest cell so pixel art stays crisp.
    """
    if not actions:
        raise ValueError("assemble_atlas needs at least one action")
    out = Path(output_dir)
    out.mkdir(parents=True, exist_ok=True)
    loaded: list[tuple[dict, list[str], list[Image.Image]]] = []
    for a in actions:
        if "name" not in a:
            raise ValueError("every action needs a name")
        if a.get("frames"):
            imgs = [Image.open(p).convert("RGBA") for p in a["frames"]]
            names = [f"{slugify(a['name'])}-{i + 1}" for i in range(len(imgs))]
        elif a.get("sheet_dir"):
            names, imgs = load_sheet_frames(a["sheet_dir"])
            names = [f"{slugify(a['name'])}-{i + 1}" for i in range(len(imgs))]
            try:  # rig clips carry their own ground pivot (pixels in the cell)
                _m = json.loads((Path(a["sheet_dir"]) / "pipeline-meta.json").read_text(encoding="utf-8"))
                if _m.get("pivot_px") and "pivot_px" not in a:
                    a = {**a, "pivot_px": _m["pivot_px"]}
            except Exception:
                pass
        else:
            raise ValueError(f"action '{a['name']}' needs sheet_dir or frames")
        loaded.append((a, names, imgs))
    cw = max(i.width for _, _, imgs in loaded for i in imgs)
    ch = max(i.height for _, _, imgs in loaded for i in imgs)
    cols = columns or max(len(imgs) for _, _, imgs in loaded)
    rows_needed = sum(-(-len(imgs) // cols) for _, _, imgs in loaded)
    sheet = Image.new("RGBA", (cols * cw, rows_needed * ch), (0, 0, 0, 0))
    frames_meta: dict[str, Any] = {}
    anims: dict[str, Any] = {}
    row = 0
    px, py = pivot if pivot else (0.5, 0.5)
    for a, names, imgs in loaded:
        anchor = a.get("anchor", "feet")
        apy = 0.5 if (pivot is None and anchor == "center") else (py if pivot else 0.9)
        own = a.get("pivot_px") if pivot is None else None
        if own:  # keep the cell layout as rendered (centred padding) and report the true ground pivot
            anchor = "center"
        for i, (nm, img) in enumerate(zip(names, imgs)):
            r, c = row + i // cols, i % cols
            ox = (cw - img.width) // 2
            oy = (ch - img.height) if anchor in ("feet", "bottom") else (ch - img.height) // 2
            if own:
                px_i, apy_i = (own[0] + ox) / cw, (own[1] + oy) / ch
            else:
                px_i, apy_i = px, apy
            sheet.paste(img, (c * cw + ox, r * ch + oy), img)
            frames_meta[nm] = {
                "frame": {"x": c * cw, "y": r * ch, "w": cw, "h": ch}, "rotated": False, "trimmed": False,
                "spriteSourceSize": {"x": 0, "y": 0, "w": cw, "h": ch}, "sourceSize": {"w": cw, "h": ch},
                "pivot": {"x": round(px_i, 5), "y": round(apy_i, 5)},
            }
        anims[a["name"]] = {"frames": names, "fps": a.get("fps", 12), "loop": bool(a.get("loop", True))}
        row += -(-len(imgs) // cols)
    sheet.save(out / f"{name}.png")
    doc = {
        "frames": frames_meta, "animations": anims,
        "meta": {"app": "gamekit", "version": "1", "image": f"{name}.png", "format": "RGBA8888",
                 "size": {"w": sheet.width, "h": sheet.height}, "scale": "1", "cell": {"w": cw, "h": ch}},
    }
    (out / f"{name}.json").write_text(json.dumps(doc, indent=2), encoding="utf-8")
    return {"image": str(out / f"{name}.png"), "json": str(out / f"{name}.json"), "cell": [cw, ch],
            "size": [sheet.width, sheet.height], "animations": {k: len(v["frames"]) for k, v in anims.items()}}


# --------------------------------------------------------------------------- contact sheet
def contact_sheet(images: list[str | Path], output: str | Path, *, columns: int = 4, thumb: int = 160,
                  labels: bool = True) -> dict[str, Any]:
    """Labelled grid of images on a checkerboard - for the visual 'flip test' / side-by-side QC."""
    from PIL import ImageDraw

    paths = [Path(p) for p in images]
    if not paths:
        raise ValueError("no images")
    cols = max(1, min(columns, len(paths)))
    rows = -(-len(paths) // cols)
    pad, lab = 6, 14 if labels else 0
    sheet = Image.new("RGBA", (cols * (thumb + pad) + pad, rows * (thumb + lab + pad) + pad), (24, 24, 28, 255))
    d = ImageDraw.Draw(sheet)
    for i, p in enumerate(paths):
        img = Image.open(p).convert("RGBA")
        img.thumbnail((thumb, thumb), Image.Resampling.NEAREST if max(img.size) <= thumb else Image.Resampling.LANCZOS)
        tile = im.checker_background((thumb, thumb))
        tile.alpha_composite(img, ((thumb - img.width) // 2, (thumb - img.height) // 2))
        r, c = divmod(i, cols)
        x, y = pad + c * (thumb + pad), pad + r * (thumb + lab + pad)
        sheet.paste(tile, (x, y))
        if labels:
            d.text((x + 2, y + thumb + 1), f"{i}: {p.stem}"[:26], fill=(220, 220, 230, 255))
    Path(output).parent.mkdir(parents=True, exist_ok=True)
    sheet.save(output)
    return {"output": str(output), "count": len(paths), "size": list(sheet.size)}
