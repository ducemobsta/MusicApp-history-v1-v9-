"""Extract transparent props from a solid-magenta prop-pack sheet (one prop per grid cell)."""
from __future__ import annotations

import json
from pathlib import Path
from typing import Any

from PIL import Image

from . import imaging as im
from .sprites import slugify


def parse_labels(labels: list[str] | None, expected: int) -> list[str]:
    labels = list(labels or [])
    if len(labels) > expected:
        raise ValueError(f"Got {len(labels)} labels for {expected} cells.")
    labels += [f"prop-{i + 1}" for i in range(len(labels), expected)]
    return ["" if l.strip().lower() in {"empty", "skip", "-"} else slugify(l, "prop") for l in labels]


def extract_prop_pack(
    input_path: str | Path, rows: int, cols: int, output_dir: str | Path, *, labels: list[str] | None = None,
    manifest: str | Path | None = None, threshold: int = 100, edge_threshold: int = 150, trim_border: int = 4,
    edge_clean_depth: int = 2, component_mode: str = "largest", component_padding: int = 8,
    min_component_area: int = 100, edge_touch_margin: int = 0, reject_edge_touch: bool = False,
    keep_empty: bool = False, despill: bool = False,
) -> dict[str, Any]:
    """Cut a prop pack into <output_dir>/<label>/prop.png + a manifest (accepted/rejected + QC).

    With reject_edge_touch=True, edge-touching props are NOT written as accepted and the call
    reports ok=False via the returned `edge_touch_props` (a ValueError is raised after the manifest
    is written so the caller still has the evidence).
    """
    if component_mode not in ("all", "largest"):
        raise ValueError("component_mode must be 'all' or 'largest'")
    out = Path(output_dir)
    out.mkdir(parents=True, exist_ok=True)
    names = parse_labels(labels, rows * cols)
    cleaned = im.chroma_key(Image.open(input_path), threshold, edge_threshold, despill)
    W, H = cleaned.size
    cw, ch = W // cols, H // rows
    accepted: list[dict] = []
    rejected: list[dict] = []
    for idx in range(rows * cols):
        r, c = divmod(idx, cols)
        box = (c * cw, r * ch, (c + 1) * cw, (r + 1) * ch)
        rec: dict[str, Any] = {"index": idx, "label": names[idx], "grid": [r, c], "source_box": list(box)}
        if not names[idx]:
            rec["status"] = "skipped-label"
            rejected.append(rec)
            continue
        frame = im.clean_edges(im.trim_border(cleaned.crop(box), trim_border), edge_clean_depth)
        comps, labels_img = im.components(frame, min_area=min_component_area)
        bbox = im.alpha_bbox(frame)
        sel = None
        if component_mode == "largest" and comps:
            sel = comps[0]
            frame = im.keep_component(frame, labels_img, sel["id"])
            bbox = sel["bbox"]
        padded = im.pad_bbox(bbox, component_padding, frame.width, frame.height) if bbox else None
        edge = im.bbox_touches_edge(bbox, frame.width, frame.height, edge_touch_margin)
        prop = frame.crop(padded) if padded else None
        rec.update(
            component_mode=component_mode, component_count=len(comps),
            selected_component_area=sel["area"] if sel else None,
            crop_bbox=list(bbox) if bbox else None, padded_crop_bbox=list(padded) if padded else None,
            edge_touch=edge, output_size=list(prop.size) if prop else [0, 0],
        )
        if prop is None:
            rec["status"] = "empty"
            if not keep_empty:
                rejected.append(rec)
                continue
            prop = Image.new("RGBA", (1, 1), (0, 0, 0, 0))
        if reject_edge_touch and edge:
            rec["status"] = "edge_touch"
            rejected.append(rec)
            continue
        pdir = out / names[idx]
        pdir.mkdir(parents=True, exist_ok=True)
        prop.save(pdir / "prop.png")
        rec.update(status="accepted", image=str(pdir / "prop.png"))
        accepted.append(rec)
    edge_props = [x["label"] for x in accepted + rejected if x.get("edge_touch") and x.get("status") in {"accepted", "edge_touch"}]
    man = {"input": str(input_path), "rows": rows, "cols": cols, "component_mode": component_mode,
           "component_padding": component_padding, "min_component_area": min_component_area,
           "accepted": accepted, "rejected": rejected, "edge_touch_props": edge_props}
    mpath = Path(manifest) if manifest else out / "prop-pack.json"
    mpath.parent.mkdir(parents=True, exist_ok=True)
    mpath.write_text(json.dumps(man, indent=2), encoding="utf-8")
    man["manifest"] = str(mpath)
    if reject_edge_touch and edge_props:
        raise ValueError(f"Props touch a cell edge (not accepted): {edge_props}. Reclassify "
                         "(one-by-one / strip / wide pack) and regenerate; do not loosen QC.")
    return man
