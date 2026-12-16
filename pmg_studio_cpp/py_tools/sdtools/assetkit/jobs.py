"""Orchestrated jobs: generate -> process -> QC (-> regenerate with technical fix hints)."""
from __future__ import annotations

import shutil
from pathlib import Path
from typing import Any

from . import backends as B
from .qc import qc_sprite_sheet
from .sprites import process_sheet

FIX_HINTS = {
    "edge_touch": "Leave much more magenta margin: shrink the subject to about 55% of its cell and keep every part well inside.",
    "empty_frame": "Every cell must contain the full subject; no empty cells.",
    "magenta_residue": "The background must be pure flat #FF00FF with no pink gradients, glow or tinted shadow.",
    "body_shrunk": "Body only: remove every wide effect, trail, arc or flash so the body fills the same height as the idle sheet.",
    "scale_drift": "Keep the subject exactly the same size in every cell.",
}


def run_sprite_sheet_job(
    backend: B.ImageBackend | None, *, prompt: str, out_dir: Path, process_args: dict[str, Any],
    image: Path | None = None, images: list[Path] | None = None, reference_dir: Path | None = None,
    attempts: int = 1, cyclic: bool = True, aspect_ratio: str | None = None,
) -> dict[str, Any]:
    """Generate a raw sheet and process + QC it; on QC errors regenerate (up to `attempts`) with technical fix hints.

    Returns the best attempt (fewest QC errors, then warnings). The result always has
    needs_visual_review=True: QC numbers never replace looking at the contact sheet / GIF.
    """
    if attempts < 1 or attempts > 5:
        raise ValueError("attempts must be 1..5")
    out_dir.mkdir(parents=True, exist_ok=True)
    work = out_dir / "_attempts"
    log: list[dict[str, Any]] = []
    best: tuple[tuple[int, int], int] | None = None
    cur_prompt = prompt
    for n in range(1, attempts + 1):
        a_dir = work / f"{n}"
        raw = a_dir / "raw.png"
        gen = B.generate_image(backend, cur_prompt, raw, image=image, images=images, aspect_ratio=aspect_ratio)
        meta = process_sheet(raw, a_dir / "processed", prompt=cur_prompt, **process_args)
        qc = qc_sprite_sheet(a_dir / "processed", reference_dir=reference_dir, cyclic=cyclic)
        errs = [i for i in qc["issues"] if i["level"] == "error"]
        warns = [i for i in qc["issues"] if i["level"] != "error"]
        log.append({"attempt": n, "raw": str(raw), "route": gen["route"], "passed": qc["passed"],
                    "issues": qc["issues"], "metrics": qc["metrics"], "frames": meta.get("frame_labels")})
        score = (len(errs), len(warns))
        if best is None or score < best[0]:
            best = (score, n)
        if qc["passed"]:
            break
        hints = [FIX_HINTS[i["code"]] for i in errs if i["code"] in FIX_HINTS]
        if n < attempts and hints:
            cur_prompt = prompt + "\n\nCorrection from the previous attempt: " + " ".join(dict.fromkeys(hints))
    assert best is not None
    win = work / f"{best[1]}"
    final = out_dir
    shutil.copytree(win / "processed", final, dirs_exist_ok=True)
    shutil.copyfile(win / "raw.png", final / "raw-generated.png")
    chosen = log[best[1] - 1]
    return {"output_dir": str(final), "passed": chosen["passed"], "chosen_attempt": best[1], "attempts": log,
            "issues": chosen["issues"], "metrics": chosen["metrics"], "needs_visual_review": True,
            "review": "Open sheet-transparent.png / animation.gif (make_contact_sheet) and do the flip test before accepting."}
