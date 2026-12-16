"""Quantitative QC for processed sprite output. These checks back the *visual* review the
skills require; they do not replace looking at the contact sheet/GIF."""
from __future__ import annotations

import json
from pathlib import Path
from statistics import median
from typing import Any

import numpy as np
from PIL import Image

from . import imaging as im


def _load(sheet_dir: Path):
    meta = json.loads((sheet_dir / "pipeline-meta.json").read_text(encoding="utf-8"))
    names = meta.get("frame_labels", [])
    return meta, names, [Image.open(sheet_dir / f"{n}.png").convert("RGBA") for n in names]


def _body_heights(frames: list[Image.Image]) -> list[int]:
    out = []
    for f in frames:
        bb = im.alpha_bbox(f, 32)
        out.append(0 if not bb else bb[3] - bb[1])
    return out


def _frame_diff(a: Image.Image, b: Image.Image) -> float:
    """Mean abs difference over premultiplied RGBA, 0..1."""
    def pm(x):
        arr = np.array(x).astype(np.float32) / 255.0
        arr[..., :3] *= arr[..., 3:4]
        return arr
    return float(np.abs(pm(a) - pm(b)).mean())


def qc_sprite_sheet(
    sheet_dir: str | Path, *, reference_dir: str | Path | None = None, cyclic: bool = True,
    max_scale_drift: float = 0.15, max_residue: float = 0.002, loop_ratio_limit: float = 2.5,
    min_body_ratio: float = 0.85, edge_margin_px: int = 0,
) -> dict[str, Any]:
    """QC a process_sheet() output directory. Returns {passed, issues[], metrics{}}.

    Checks: empty frames, cell-edge contact, magenta residue, frame-to-frame scale drift,
    body-height vs an accepted reference action (the '10-15% smaller' hero rule), frozen
    (duplicate) frames and loop closure (last->first jump vs typical frame step).
    """
    d = Path(sheet_dir)
    meta, names, frames = _load(d)
    issues: list[dict[str, str]] = []
    metrics: dict[str, Any] = {"frames": len(frames)}

    def bad(code: str, msg: str, level: str = "error") -> None:
        issues.append({"level": level, "code": code, "message": msg})

    if not frames:
        bad("no_frames", "No frames found in pipeline-meta.json")
        return {"passed": False, "issues": issues, "metrics": metrics}

    empties = [names[i] for i, f in enumerate(frames) if im.alpha_bbox(f, 32) is None]
    if empties:
        bad("empty_frame", f"Frames with no visible content: {empties}. Regenerate the sheet.")
    touch = meta.get("edge_touch_frames") or []
    if touch:
        bad("edge_touch", f"Subject touched the source-cell edge in grid cells {touch}; likely cropped. "
            "Regenerate with more margin (do NOT relax thresholds).")

    heights = _body_heights(frames)
    nz = [h for h in heights if h]
    if nz:
        drift = (max(nz) - min(nz)) / max(nz)
        metrics.update(body_heights=heights, scale_drift=round(drift, 3))
        # grounded cycles legitimately vary a bit (jump); hold to the limit but report as warning-able
        if drift > max_scale_drift:
            bad("scale_drift", f"Body height varies {drift:.0%} across frames (limit {max_scale_drift:.0%}). "
                "Use shared_scale/align=feet, or regenerate if the model changed subject size.", "warning")

    res = [im.magenta_residue(f)["fraction"] for f in frames]
    metrics["magenta_residue_max"] = max(res)
    if max(res) > max_residue:
        bad("magenta_residue", f"Magenta left in opaque pixels (max {max(res):.2%}). "
            "Re-run with despill=true or a higher edge_threshold; check the background was pure #FF00FF.")

    if reference_dir:
        _, _, ref_frames = _load(Path(reference_dir))
        ref_h = [h for h in _body_heights(ref_frames) if h]
        if ref_h and nz:
            ratio = median(nz) / median(ref_h)
            metrics["body_height_vs_reference"] = round(ratio, 3)
            if ratio < min_body_ratio:
                bad("body_shrunk", f"Body is {1 - ratio:.0%} smaller than the reference action "
                    "(wide FX probably shrank it). Regenerate body-only and move FX to a separate sheet.")
            elif ratio > 1 / min_body_ratio:
                bad("body_grown", f"Body is {ratio - 1:.0%} larger than the reference action.", "warning")

    if len(frames) >= 2:
        steps = [_frame_diff(frames[i], frames[i + 1]) for i in range(len(frames) - 1)]
        typical = float(np.mean(steps)) if steps else 0.0
        metrics["mean_step_diff"] = round(typical, 5)
        frozen = [i for i, s in enumerate(steps) if s < 1e-4]
        if frozen:
            bad("frozen_frames", f"Frames {frozen} are identical to their successor (no motion).", "warning")
        if cyclic:
            closure = _frame_diff(frames[-1], frames[0])
            metrics["loop_closure_diff"] = round(closure, 5)
            if typical > 0:
                metrics["loop_closure_ratio"] = round(closure / typical, 2)
                if closure / typical > loop_ratio_limit:
                    bad("loop_pop", f"Last->first jump is {closure / typical:.1f}x a normal frame step; "
                        "the loop will visibly pop. Re-pick frames or regenerate.", "warning")

    errors = [i for i in issues if i["level"] == "error"]
    return {"passed": not errors, "issues": issues, "metrics": metrics}
