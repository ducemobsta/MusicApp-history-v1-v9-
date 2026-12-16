"""Layered-map tooling: QA preview compositor + a machine-checkable bundle validator.

The bundle manifest (`map-bundle.json`) is *gamekit's* contract for the doctrine in the
generate2dmap skill - the model writes it as it produces assets, `validate_map_bundle` enforces it.
See skills/generate2dmap/references/bundle-manifest.md for the schema.
"""
from __future__ import annotations

import json
from pathlib import Path
from typing import Any

from PIL import Image

MAP_MODES = ("tile_mode", "scene_mode", "side_scroll_mode", "grid_mode", "room_chunk_mode", "baked_scene_mode")


# --------------------------------------------------------------------------- preview
def _resolve(value: str, roots: list[Path]) -> Path:
    p = Path(value)
    if p.is_absolute():
        return p
    for r in roots:
        if (r / p).exists():
            return r / p
    return roots[0] / p


def load_placements(data: Any) -> list[dict[str, Any]]:
    """List, or object with props/foreground/objects lists (all merged; 'foreground' items tagged)."""
    if isinstance(data, list):
        return data
    if isinstance(data, dict):
        merged: list[dict[str, Any]] = []
        for key in ("props", "foreground", "objects"):
            v = data.get(key)
            if isinstance(v, list):
                merged += [{**i, "layer": "foreground"} for i in v] if key == "foreground" else v
        if merged:
            return merged
    raise ValueError("Placement JSON must be a list or an object with a 'props', 'foreground' and/or 'objects' list.")


def placement_xy(p: dict[str, Any], w: int, h: int) -> tuple[int, int]:
    anchor = str(p.get("anchor", "center-bottom"))
    x, y = float(p.get("x", 0)), float(p.get("y", 0))
    if anchor == "top-left":
        l, t = x, y
    elif anchor == "center":
        l, t = x - w / 2, y - h / 2
    elif anchor == "bottom-left":
        l, t = x, y - h
    else:  # center-bottom (default)
        l, t = x - w / 2, y - h
    return round(l), round(t)


def compose_layered_preview(base: str | Path, placements: str | Path, output: str | Path, *,
                            report: str | Path | None = None, project_root: str | Path = ".") -> dict[str, Any]:
    """Flatten base + placed props (y-sorted, foreground last) into a QA-only preview PNG."""
    base_p, plc_p = Path(base), Path(placements)
    canvas = Image.open(base_p).convert("RGBA")
    props = load_placements(json.loads(plc_p.read_text(encoding="utf-8")))
    roots = [plc_p.parent, base_p.parent, Path(project_root)]
    key = lambda i: float(i.get("sortY", i.get("y", 0)))  # noqa: E731
    mid = sorted([p for p in props if str(p.get("layer", "props")) != "foreground"], key=key)
    fg = sorted([p for p in props if str(p.get("layer", "props")) == "foreground"], key=key)
    pasted, offmap = [], []
    for prop in mid + fg:
        ref = prop.get("image") or prop.get("path")
        if not ref:
            raise ValueError(f"Prop is missing image/path: {prop}")
        ip = _resolve(str(ref), roots)
        if not ip.exists():
            raise FileNotFoundError(f"Prop image not found: {ip}")
        img = Image.open(ip).convert("RGBA")
        w, h = int(prop.get("w", prop.get("width", img.width))), int(prop.get("h", prop.get("height", img.height)))
        if w <= 0 or h <= 0:
            raise ValueError(f"Invalid prop size for {ip}: {w}x{h}")
        if (w, h) != img.size:
            img = img.resize((w, h), Image.Resampling.LANCZOS)
        op = float(prop.get("opacity", 1.0))
        if op < 1:
            img.putalpha(img.getchannel("A").point(lambda v: int(v * max(0.0, min(1.0, op)))))
        l, t = placement_xy(prop, w, h)
        if l < canvas.width and t < canvas.height and l + w > 0 and t + h > 0:  # clip to the canvas
            clip = img.crop((max(0, -l), max(0, -t), min(w, canvas.width - l), min(h, canvas.height - t)))
            canvas.alpha_composite(clip, (max(0, l), max(0, t)))
        if l < 0 or t < 0 or l + w > canvas.width or t + h > canvas.height:
            offmap.append(prop.get("id", ip.stem))
        pasted.append({"id": prop.get("id", ip.stem), "image": str(ip), "left": l, "top": t, "w": w, "h": h,
                       "sortY": prop.get("sortY", prop.get("y", t + h)), "layer": prop.get("layer", "props")})
    Path(output).parent.mkdir(parents=True, exist_ok=True)
    canvas.save(output)
    res = {"output": str(output), "pasted": pasted, "count": len(pasted), "partly_off_map": offmap, "size": list(canvas.size)}
    if report:
        Path(report).parent.mkdir(parents=True, exist_ok=True)
        Path(report).write_text(json.dumps({"base": str(base), "placements": str(placements), **res}, indent=2), encoding="utf-8")
    return res


# --------------------------------------------------------------------------- geometry checks
def _in_rect(x, y, r) -> bool:
    if isinstance(r, dict):
        rx, ry, rw, rh = r["x"], r["y"], r["w"], r["h"]
    else:
        rx, ry, rw, rh = r
    return rx <= x < rx + rw and ry <= y < ry + rh


def _in_poly(x, y, pts) -> bool:
    inside = False
    n = len(pts)
    for i in range(n):
        x1, y1 = pts[i]
        x2, y2 = pts[(i + 1) % n]
        if (y1 > y) != (y2 > y) and x < (x2 - x1) * (y - y1) / (y2 - y1 + 1e-12) + x1:
            inside = not inside
    return inside


def _shapes(doc: dict, key_rect: str = "rects", key_poly: str = "polygons"):
    for r in doc.get(key_rect, []) or []:
        yield r, lambda x, y, r=r: _in_rect(x, y, r)
    for p in doc.get(key_poly, []) or []:
        yield p, lambda x, y, p=p: _in_poly(x, y, p["points"])


def point_state(x: float, y: float, collision: dict | None, zones: dict | None) -> dict[str, Any]:
    """Which solid shapes / zones contain (x, y). Collision: {rects:[{id,x,y,w,h,kind}], polygons:[{id,points,kind}]};
    zones: {zones:[{id,type,rect:[x,y,w,h]|points:[[x,y]..]}]}. kind defaults to 'solid'."""
    solids, hazards = [], []
    for shape, hit in _shapes(collision or {}):
        if hit(x, y):
            (hazards if shape.get("kind") == "hazard" else solids).append(shape.get("id", "?"))
    in_zones = []
    for z in (zones or {}).get("zones", []) or []:
        hit = _in_rect(x, y, z["rect"]) if "rect" in z else _in_poly(x, y, z["points"]) if "points" in z else False
        if hit:
            in_zones.append(z.get("id", "?"))
    return {"solid": solids, "hazard": hazards, "zones": in_zones}


# --------------------------------------------------------------------------- validator
def validate_map_bundle(manifest: str | Path | dict, *, project_root: str | Path = ".") -> dict[str, Any]:
    """Validate a map bundle against the doctrine. Returns {passed, issues[], summary}.

    Errors block 'done'; warnings are judgement calls to review. Never raises on bad content -
    problems are reported as issues so the calling model can fix them.
    """
    issues: list[dict[str, str]] = []

    def add(level: str, code: str, msg: str) -> None:
        issues.append({"level": level, "code": code, "message": msg})

    root = Path(project_root)
    if isinstance(manifest, (str, Path)):
        mp = Path(manifest)
        try:
            m = json.loads(mp.read_text(encoding="utf-8"))
        except Exception as e:  # noqa: BLE001
            return {"passed": False, "issues": [{"level": "error", "code": "manifest_unreadable", "message": str(e)}], "summary": {}}
        roots = [root, mp.parent]
    else:
        m, roots = manifest, [root]

    def path_of(v: str) -> Path:
        return _resolve(v, roots)

    def load_json(key: str, required: bool = False):
        v = m.get(key)
        if not v:
            if required:
                add("error", f"missing_{key}", f"Bundle needs `{key}` for map_mode={mode}.")
            return None
        p = path_of(v)
        if not p.exists():
            add("error", f"{key}_not_found", f"`{key}` file not found: {v}")
            return None
        try:
            return json.loads(p.read_text(encoding="utf-8"))
        except Exception as e:  # noqa: BLE001
            add("error", f"{key}_bad_json", f"`{key}` does not parse: {e}")
            return None

    sizes: dict[str, tuple[int, int]] = {}

    def image(key: str, path_str: str | None = None, required: bool = False):
        v = path_str or m.get(key)
        if not v:
            if required:
                add("error", f"missing_{key}", f"Bundle needs `{key}` for map_mode={mode}.")
            return None
        p = path_of(v)
        if not p.exists():
            add("error", f"{key}_not_found", f"Image not found: {v}")
            return None
        try:
            with Image.open(p) as i:
                sizes[key] = i.size
                return i.copy()
        except Exception as e:  # noqa: BLE001
            add("error", f"{key}_unreadable", f"Cannot open {v}: {e}")
            return None

    mode = m.get("map_mode")
    if mode not in MAP_MODES:
        add("error", "bad_map_mode", f"map_mode must be one of {MAP_MODES}, got {mode!r}.")
        return {"passed": False, "issues": issues, "summary": {}}

    generated: list[str] = []
    for key in ("base", "background", "tileset"):
        if image(key, required=(key == "base" and mode in ("scene_mode", "baked_scene_mode")) or (key == "tileset" and mode == "tile_mode")):
            generated.append(m[key])
    refs = m.get("references") or {}
    for rk, rv in refs.items():
        if image(f"ref:{rk}", rv):
            generated.append(rv)
    if m.get("preview"):
        image("preview")
    elif mode != "baked_scene_mode":
        add("error", "missing_preview", "A flattened QA `preview` image is required.")

    # parallax
    layers = m.get("parallax_layers") or []
    if mode == "side_scroll_mode":
        canvas = m.get("stage_canvas")
        if not (isinstance(canvas, list) and len(canvas) == 2):
            add("error", "missing_stage_canvas", "side_scroll_mode needs `stage_canvas: [w, h]`.")
            canvas = None
        if not layers and not m.get("flat_background_requested"):
            add("error", "missing_parallax", "Playable side-scroll stages need named parallax_layers (sky, far_bg, mid_bg, near_bg, optional foreground_overlay) - a single background is only allowed with flat_background_requested=true.")
        seen_orders = set()
        for L in layers:
            lid = L.get("id", "?")
            img = image(f"layer:{lid}", L.get("image"))
            if img is None:
                continue
            generated.append(L["image"])
            for need in ("order", "scroll_factor"):
                if need not in L:
                    add("error", f"layer_missing_{need}", f"parallax layer {lid} needs `{need}`.")
            if L.get("order") in seen_orders:
                add("warning", "duplicate_layer_order", f"parallax layer order {L.get('order')} used twice.")
            seen_orders.add(L.get("order"))
            is_strip = bool(L.get("repeat") in ("x", "y", "xy") and L.get("display_size"))
            if canvas and not is_strip and list(img.size) != list(canvas):
                add("error", "layer_size_mismatch", f"parallax layer {lid} is {img.size[0]}x{img.size[1]} but stage_canvas is {canvas[0]}x{canvas[1]} (regenerate or normalise).")
            if L.get("repeat") and not L.get("display_size"):
                add("warning", "strip_missing_display_size", f"repeatable layer {lid} should declare display_size/anchor/scale.")
        if canvas:
            for k in [k for k in sizes if k.startswith("ref:") or k in ("preview", "background")]:
                if list(sizes[k]) != list(canvas):
                    add("error", "stage_size_mismatch", f"`{k}` is {sizes[k][0]}x{sizes[k][1]} but stage_canvas is {canvas[0]}x{canvas[1]}.")
        if "stage_reference" not in refs and not m.get("flat_background_requested"):
            add("error", "missing_stage_reference", "Playable side-scroll stages need references.stage_reference (in-world mockup) before objects.")
        hooks = load_json("scene_hooks", required=True)
        if hooks is not None:
            for need in ("player_spawn", "camera_bounds"):
                if need not in hooks:
                    add("warning", f"hooks_missing_{need}", f"scene_hooks has no `{need}`.")
        load_json("objects", required=True)
        load_json("collision", required=True)

    # background must never be a reference/preview
    runtime_bg = m.get("background")
    if runtime_bg and runtime_bg in ([*refs.values(), m.get("preview")]):
        add("error", "background_is_reference", "`background` points at a reference/preview artifact; runtime must use the scenery-only plate.")

    # reference size parity
    if mode in ("scene_mode", "tile_mode") and "base" in sizes:
        for k in [k for k in sizes if k.startswith("ref:") or k == "preview"]:
            if sizes[k] != sizes["base"]:
                add("error", "size_mismatch", f"`{k}` is {sizes[k]} but base is {sizes['base']}.")

    # reference object budget
    ro = m.get("reference_objects")
    if isinstance(ro, list) and len({str(x) for x in ro}) > 9:
        add("error", "too_many_reference_objects", f"Reference mockup lists {len(set(map(str, ro)))} distinct objects; the limit is 9 (repeat the rest in placement metadata).")

    # placements & props
    plc = load_json("placements", required=(mode == "scene_mode"))
    if plc is not None:
        try:
            plist = load_placements(plc)
        except ValueError as e:
            add("error", "placements_shape", str(e))
            plist = []
        for p in plist:
            ref = p.get("image") or p.get("path")
            if not ref:
                add("error", "placement_no_image", f"placement {p.get('id', '?')} has no image/path")
                continue
            ip = _resolve(str(ref), [path_of("."), *roots])
            if not ip.exists():
                add("error", "prop_not_found", f"placement {p.get('id', '?')}: image not found: {ref}")
                continue
            with Image.open(ip) as pi:
                if "A" not in pi.convert("RGBA").getbands() or pi.convert("RGBA").getchannel("A").getextrema()[0] == 255:
                    add("error", "prop_no_alpha", f"{ref} has no transparent pixels (background not removed?).")
            if not p.get("id"):
                add("warning", "placement_no_id", f"placement for {ref} has no id")
            generated.append(str(ref))
    for pm in m.get("prop_pack_manifests") or []:
        pp = path_of(pm)
        if not pp.exists():
            add("error", "prop_pack_not_found", f"prop pack manifest not found: {pm}")
            continue
        try:
            pack = json.loads(pp.read_text(encoding="utf-8"))
            if pack.get("edge_touch_props"):
                add("error", "prop_pack_edge_touch", f"{pm}: accepted props touch a cell edge: {pack['edge_touch_props']}")
        except Exception as e:  # noqa: BLE001
            add("error", "prop_pack_bad_json", f"{pm}: {e}")

    collision = load_json("collision", required=False)
    zones = load_json("zones", required=False)
    if mode == "scene_mode" and collision is None and zones is None:
        add("warning", "no_gameplay_metadata", "scene_mode bundle has neither collision nor zones.")
    if mode != "side_scroll_mode":
        load_json("objects")
    if mode == "tile_mode":
        load_json("tile_layers", required=True)
    if mode == "grid_mode":
        g = m.get("grid") or {}
        for need in ("cols", "rows", "cell_size"):
            if need not in g:
                add("error", f"grid_missing_{need}", f"grid_mode needs grid.{need}.")
        load_json("cells", required=True)
    if mode == "room_chunk_mode":
        ch = load_json("chunks", required=True)
        for c in (ch.get("chunks", ch) if isinstance(ch, dict) else ch or []):
            for need in ("chunk_id", "size", "sockets"):
                if need not in c:
                    add("error", f"chunk_missing_{need}", f"chunk {c.get('chunk_id', '?')} lacks `{need}`.")

    # prompts for generated visible assets
    existing = set(m.get("existing_assets") or [])
    prompts = m.get("prompts") or {}
    for a in dict.fromkeys(generated):
        if a in existing:
            continue
        ap = path_of(a)
        sidecar = ap.with_suffix("").with_name(ap.stem + ".prompt.txt")
        listed = prompts.get(a)
        if not (sidecar.exists() or (listed and path_of(listed).exists())):
            add("error", "missing_prompt", f"No prompt saved for generated asset {a} (expected {sidecar.name} or a `prompts` entry).")

    # critical points
    for cp in m.get("check_points") or []:
        st = point_state(cp["x"], cp["y"], collision, zones)
        exp = str(cp.get("expect", "free"))
        ok = (exp == "free" and not st["solid"]) or (exp == "solid" and bool(st["solid"])) or \
             (exp.startswith("zone:") and exp[5:] in st["zones"]) or (exp == "hazard" and bool(st["hazard"]))
        if not ok:
            add("error", "check_point_failed", f"point '{cp.get('name', (cp['x'], cp['y']))}' expected {exp}, got {st}.")

    errors = [i for i in issues if i["level"] == "error"]
    return {"passed": not errors, "issues": issues,
            "summary": {"map_mode": mode, "errors": len(errors), "warnings": len(issues) - len(errors), "images": {k: list(v) for k, v in sizes.items()}}}
