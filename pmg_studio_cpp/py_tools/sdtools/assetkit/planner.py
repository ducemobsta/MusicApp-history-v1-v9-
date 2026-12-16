"""Deterministic planning helpers that encode the decision rules of the sprite/map skills.

Nothing here writes art or creative prompts. `plan_asset` / `plan_map_props` / `suggest_map_mode`
answer *structural* questions (sheet shape, component mode, packing strategy); `build_constraints`
appends only the invariant technical clauses (magenta, grid, containment) to a prompt the caller wrote.
"""
from __future__ import annotations

from typing import Any

from .sprites import GRID_SHAPES

ASSET_TYPES = ("player", "npc", "creature", "character", "spell", "projectile", "impact", "prop", "summon", "fx")
ACTIONS = ("single", "idle", "cast", "attack", "shoot", "jump", "hurt", "combat", "walk", "run", "hover", "charge",
           "projectile", "impact", "explode", "death")
VIEWS = ("topdown", "side", "3/4")
ART_STYLES = ("pixel_art", "clean_hd", "pixel_inspired", "retro_pixel", "project-native")
BODY_TYPES = {"player", "npc", "creature", "character", "summon"}
FX_TYPES = {"spell", "projectile", "impact", "fx"}

FRAMES_TO_GRID = {1: (1, 1), 4: (2, 2), 6: (2, 3), 8: (2, 4), 9: (3, 3), 12: (3, 4), 16: (4, 4)}
DEFAULT_FRAMES = {"single": 1, "idle": 4, "cast": 6, "attack": 4, "shoot": 4, "jump": 4, "hurt": 4, "combat": 4,
                  "walk": 4, "run": 4, "hover": 4, "charge": 4, "projectile": 4, "impact": 4, "explode": 4,
                  "death": 6}

PHASE_HINTS = {
    "idle": ["neutral stance", "subtle breath / aura pulse", "weight shift", "strongest idle accent, then loops to frame 1"],
    "cast": ["readiness", "energy gather", "stronger gather", "release start", "release peak", "settle / hold"],
    "attack": ["wind-up", "strike", "follow-through", "recovery"],
    "shoot": ["aim", "fire", "recoil", "recover"],
    "hurt": ["impact", "recoil", "stagger", "recovery"],
    "combat": ["attack wind-up", "attack strike", "hurt impact", "hurt recovery"],
    "jump": ["crouch / takeoff", "rise", "apex / fall", "landing"],
    "projectile": ["same projectile identity every frame", "constant travel direction", "small loopable shape change", "glow/trail stays inside the cell"],
    "impact": ["ignition / contact", "expansion", "peak burst", "fade / collapse"],
    "explode": ["ignition", "expansion", "peak burst", "fade / debris settles"],
    "walk": ["contact", "passing", "contact (other side)", "passing (other side)"],
    "run": ["contact", "flight", "contact (other side)", "flight (other side)"],
    "death": ["hit", "stagger", "collapse", "settle", "fade", "gone / final"],
}
FX_COMPANIONS = {  # body-only hero actions -> separate FX sheets
    "attack": [("fx", "slash arc / weapon trail", "fx"), ("impact", "hit spark", "impact")],
    "shoot": [("projectile", "projectile loop", "projectile"), ("fx", "muzzle flash", "fx")],
    "cast": [("projectile", "spell projectile loop", "projectile"), ("impact", "spell impact burst", "impact")],
    "charge": [("fx", "charge aura / dust", "fx")],
}
STYLE_TEXT = {
    "pixel_art": "Classic 2D game pixel art, crisp dark outlines, readable silhouette, limited saturated palette.",
    "clean_hd": ("Clean hand-painted HD 2D game asset style, crisp silhouettes, smooth painted surfaces, low texture "
                 "noise, controlled accent lighting. Do not make pixel art; no chunky pixels."),
    "pixel_inspired": ("Clean modern pixel-art-inspired style, crisp readable shapes; no heavy dithering and no noisy "
                       "microtexture."),
    "retro_pixel": "16-bit retro JRPG pixel art, chunky readable pixels, crisp dark outlines.",
    "project-native": "Match the art style of the provided reference image exactly (palette, line weight, shading, level of detail).",
}
VIEW_TEXT = {"topdown": "Top-down / 3/4-from-above view, full body visible.",
             "side": "Strict side view, full body visible.",
             "3/4": "Three-quarter view, full body visible."}


def list_options() -> dict[str, Any]:
    from .maps import MAP_MODES
    return {
        "asset_types": ASSET_TYPES, "actions": ACTIONS, "views": VIEWS, "art_styles": ART_STYLES,
        "frames_to_grid": {str(k): list(v) for k, v in FRAMES_TO_GRID.items()},
        "named_grid_modes": {k: list(v) for k, v in GRID_SHAPES.items()},
        "align": ["center", "bottom", "feet", "preserve"], "component_mode": ["all", "largest"],
        "map_modes": MAP_MODES,
        "prop_strategies": ["prop_pack_2x2", "prop_pack_3x3", "one_by_one", "platform_strip_1x3", "platform_strip_1x4",
                            "custom_wide_pack", "tile_or_object_layer"],
    }


# --------------------------------------------------------------------------- plan_asset
def _grid_for(frames: int, warnings: list[str]) -> tuple[int, int, int]:
    if frames in FRAMES_TO_GRID:
        r, c = FRAMES_TO_GRID[frames]
        return r, c, frames
    bigger = sorted(k for k in FRAMES_TO_GRID if k > frames)
    if not bigger:
        raise ValueError(f"{frames} frames is more than the largest supported grid (16). Split into several sheets.")
    r, c = FRAMES_TO_GRID[bigger[0]]
    warnings.append(f"{frames} frames has no exact grid; using {r}x{c} ({bigger[0]} cells). Ask for {frames} distinct "
                    f"frames and drop the {bigger[0] - frames} spare cell(s) after processing, or choose {bigger[0]}.")
    return r, c, bigger[0]


def _sheet(asset_type: str, action: str, *, hero: bool, view: str, size: str, frames: int | None, directions: int | None,
           role: str = "body", name: str | None = None, cell_size: int = 128, warnings: list[str]) -> dict[str, Any]:
    is_fx = asset_type in FX_TYPES or role == "fx"
    mode = action
    if action == "single":
        r, c, n = 1, 1, 1
        mode = "single"
    elif action == "walk" and view == "topdown" and asset_type in ("player", "npc", "character") and directions in (None, 4):
        r, c, n, mode = 4, 4, 16, "player_sheet"
    elif directions and directions != 1 and action in ("walk", "run"):
        warnings.append("Only 4-direction topdown walk has a canonical raw sheet. For other direction sets, generate each "
                        "direction as its own multi-row grid and assemble the atlas.")
        r, c, n = _grid_for(frames or DEFAULT_FRAMES[action], warnings)
    elif action == "idle" and size == "large" and frames is None:
        r, c, n = 3, 3, 9
    else:
        r, c, n = _grid_for(frames or DEFAULT_FRAMES.get(action, 4), warnings)
    if mode not in GRID_SHAPES and mode != "single":
        mode = "sheet"
    if action == "jump":
        align = "preserve"
    elif action == "hover" or is_fx:
        align = "center"
    else:
        align = "feet"
    comp = "all" if is_fx else "largest"
    body_only = (not is_fx) and action in ("attack", "shoot", "cast", "charge") and (hero or asset_type == "player")
    sheet = {
        "name": name or f"{asset_type}-{action}", "asset_type": asset_type, "action": action, "role": role,
        "rows": r, "cols": c, "frames": n, "mode": mode, "body_only": body_only,
        "layout_guide": "none", "phase_hints": PHASE_HINTS.get(action, []),
        "process_args": {"mode": mode, "rows": r, "cols": c, "cell_size": 96 if (r, c) == (4, 4) else cell_size,
                         "align": align, "component_mode": comp, "shared_scale": True,
                         "fit_scale": 0.85 if action != "single" else 0.9,
                         **({"component_padding": 8, "min_component_area": 200} if action == "single" else {})},
    }
    if mode == "player_sheet":
        sheet["layout_guide"] = "none"
        sheet["notes"] = ["Rows: down, left, right, up. Columns: neutral, left foot, neutral, right foot. Try WITHOUT a layout "
                          "guide first; only add one if the first run fails layout or edge safety."]
    elif (r, c) == (4, 4) and not is_fx:
        sheet["layout_guide"] = "recommended"
    elif (r, c) == (3, 3):
        sheet["layout_guide"] = "optional"
    if asset_type in BODY_TYPES and action == "idle" and (r, c) == (3, 3):
        sheet.setdefault("notes", []).append("Subject should fill only ~55-65% of each cell.")
    return sheet


def plan_asset(asset_type: str, action: str = "idle", *, view: str = "side", frames: int | None = None,
               actions: list[str] | None = None, is_hero: bool = False, size: str = "normal",
               art_style: str = "pixel_art", has_reference: bool = False, directions: int | None = None,
               engine_layout: str | None = None, cell_size: int = 128) -> dict[str, Any]:
    """Return the sheet plan (grid shape, component mode, alignment, FX split) for an asset request.

    - A controllable hero (asset_type 'player' or is_hero=True) with several `actions` becomes a
      `hero_action_bundle`: one multi-row grid per action, body-only attack/shoot/cast, wide FX as separate
      sheets, atlas assembled only after QC.
    - Raw single-row sheets and mixed-action raw atlases are never planned for animated bodies.
    """
    if asset_type not in ASSET_TYPES:
        raise ValueError(f"asset_type must be one of {ASSET_TYPES}")
    if view not in VIEWS:
        raise ValueError(f"view must be one of {VIEWS}")
    if art_style not in ART_STYLES:
        raise ValueError(f"art_style must be one of {ART_STYLES}")
    for a in [action, *(actions or [])]:
        if a not in ACTIONS:
            raise ValueError(f"action '{a}' unknown; use one of {ACTIONS}")
    warnings: list[str] = []
    hero = is_hero or asset_type == "player"
    sheets: list[dict[str, Any]] = []
    todo = list(actions) if actions else [action]
    if actions and len(actions) > 1 and not hero:
        warnings.append("Several actions requested for a non-hero asset: planned as separate sheets (never one mixed raw atlas).")
    for a in todo:
        sheets.append(_sheet(asset_type, a, hero=hero, view=view, size=size, frames=frames if len(todo) == 1 else None,
                             directions=directions, cell_size=cell_size, warnings=warnings))
        if sheets[-1]["body_only"]:
            for fx_action, label, fx_type in FX_COMPANIONS.get(a, []):
                s = _sheet(fx_type, fx_action if fx_action != "fx" else "fx", hero=False, view=view, size="normal", frames=None,
                           directions=None, role="fx", name=f"{asset_type}-{a}-{label.split(' ')[0]}", cell_size=cell_size, warnings=warnings)
                s["notes"] = [f"Separate {label}: layer it over the body sheet in the runtime."]
                sheets.append(s)
    # order: idle first, then run/walk, so later sheets can be QC'd against an accepted scale reference
    pri = {"idle": 0, "run": 1, "walk": 1}
    sheets.sort(key=lambda s: (s["role"] == "fx", pri.get(s["action"], 5)))
    ref = next((s["name"] for s in sheets if s["role"] == "body" and s["action"] in ("idle", "run", "walk")), None)
    multi_body = [s for s in sheets if s["role"] == "body"]
    bundle = "single_asset"
    if hero and len(multi_body) > 1:
        bundle = "hero_action_bundle"
    elif len(sheets) > 1:
        bundle = "spell_bundle" if any(s["action"] in ("projectile", "impact") for s in sheets) else "unit_bundle"
    atlas = None
    if bundle == "hero_action_bundle" or engine_layout in ("row_strip", "atlas"):
        atlas = {"after": "every sheet passes qc_sprite_sheet and visual review",
                 "tool": "assemble_atlas", "layout": engine_layout or "row_per_action",
                 "note": "Row-strip / mixed atlases are delivery formats assembled from QC'd multi-row grids - never generated raw."}
    for s in sheets:
        s["reference_for_qc"] = ref if (ref and s["name"] != ref and s["role"] == "body") else None
    workflow = [
        "For each sheet: write the creative prompt yourself, then call build_constraints to append the technical clauses.",
        "generate_image (add image=<accepted base> or images=[...] whenever identity/style must match).",
        "inspect/look at the raw sheet; then process_sprite_sheet with the sheet's process_args.",
        "qc_sprite_sheet (pass reference_dir = the accepted idle/run output for body actions) + make_contact_sheet for the flip test.",
        "Fix by regenerating the raw sheet (or reprocessing with better settings) - never by loosening QC.",
    ]
    if atlas:
        workflow.append("assemble_atlas from the QC'd sheet dirs.")
    return {"bundle": bundle, "view": view, "art_style": art_style, "has_reference": has_reference, "sheets": sheets,
            "assemble_atlas": atlas, "warnings": warnings, "workflow": workflow}


# --------------------------------------------------------------------------- map props
_WIDE_STRIP = ("floor", "platform", "ledge", "bridge", "wall", "rail", "pipe", "road", "conveyor", "ramp", "slope", "ground", "terrain", "fence row")
_TALL = ("building", "house", "gate", "tree", "tower", "door", "banner", "statue", "shrine", "temple", "castle", "pillar")
_COLLIDE = ("checkpoint", "exit", "build pad", "hazard", "spike", "ladder", "trap", "door", "gate", "pickup", "chest", "switch")


def classify_map_prop(kind: str, *, aspect: float | None = None, collision: bool = False,
                      repeatable: bool = False) -> dict[str, str]:
    k = kind.lower()
    if repeatable or any(w in k for w in _WIDE_STRIP) or (aspect and aspect > 1.6):
        cls = "tileset_or_strip_piece" if (repeatable or any(w in k for w in _WIDE_STRIP[:9])) else "wide_or_long_object"
        strat = "platform_strip_1x3" if cls == "tileset_or_strip_piece" else "custom_wide_pack"
    elif any(w in k for w in _TALL) or (aspect and aspect < 1 / 1.6):
        cls, strat = "tall_or_large_object", "one_by_one"
    elif collision or any(w in k for w in _COLLIDE):
        cls, strat = "collision_bearing_object", "one_by_one"
    else:
        cls, strat = "compact_prop", "prop_pack"
    return {"class": cls, "strategy": strat}


def plan_map_props(props: list[dict[str, Any]]) -> dict[str, Any]:
    """Classify map objects and group compact ones into square packs (<=9 per sheet).

    props: [{"id": "mossy-rock", "kind": "rock", "aspect": 1.0, "collision": false, "repeatable": false}]
    Square packs hold ONLY compact props; everything else gets one-by-one / strip / wide-pack / tile layer.
    """
    if not props:
        raise ValueError("props is empty")
    compact, other = [], []
    for p in props:
        c = classify_map_prop(str(p.get("kind") or p.get("id", "")), aspect=p.get("aspect"),
                              collision=bool(p.get("collision")), repeatable=bool(p.get("repeatable")))
        rec = {"id": p.get("id") or p.get("kind"), **c}
        (compact if c["strategy"] == "prop_pack" else other).append(rec)
    packs = []
    i = 0
    while i < len(compact):
        chunk = compact[i:i + 9]
        n = len(chunk)
        if n == 1:
            chunk[0]["strategy"] = "one_by_one"
            other.append(chunk[0])
            i += 1
            continue
        r, c = (2, 2) if n <= 4 else (3, 3)
        labels = [x["id"] for x in chunk] + ["empty"] * (r * c - n)
        packs.append({"strategy": f"prop_pack_{r}x{c}", "rows": r, "cols": c, "labels": labels,
                      "layout_guide": "recommended" if r * c >= 9 else "optional",
                      "extract_args": {"rows": r, "cols": c, "labels": labels, "component_mode": "largest",
                                       "component_padding": 8, "min_component_area": 200, "reject_edge_touch": True}})
        i += 9
    return {"packs": packs, "individual": other,
            "rules": ["Never mix compact props with platforms/gates/doors/hazards in one sheet.",
                      "If a square pack fails on edge-touch, reclassify the offending object - do not relax QC.",
                      "Reference mockups may show at most 9 distinct object candidates."]}


# --------------------------------------------------------------------------- map mode
_MODE_KEYWORDS = {
    "baked_scene_mode": ("title screen", "menu", "battle background", "battle backdrop", "visual novel", "cutscene", "concept art", "splash"),
    "side_scroll_mode": ("side-scroll", "side scroll", "platformer", "runner", "metroidvania", "mega man", "megaman", "castlevania",
                         "contra", "brawler", "beat 'em up", "parallax", "side-view", "side view", "shooter"),
    "room_chunk_mode": ("roguelike", "procedural room", "room chunk", "chunk", "dungeon rooms", "modular room"),
    "grid_mode": ("tactical", "srpg", "strategy rpg", "factory", "automation", "card battler", "board game", "build grid", "grid-based"),
    "tile_mode": ("pokemon", "monster-tam", "monster tam", "top-down rpg", "topdown rpg", "tilemap", "tiled", "ldtk", "overworld", "town", "route"),
    "scene_mode": ("tower defense", "tower-defense", "survivors", "vampire survivors", "cozy", "arena", "base map plus props", "showcase"),
}


def suggest_map_mode(description: str) -> dict[str, Any]:
    d = description.lower()
    scores = {m: [k for k in kws if k in d] for m, kws in _MODE_KEYWORDS.items()}
    ranked = sorted(((len(v), m, v) for m, v in scores.items() if v), reverse=True)
    if not ranked:
        return {"map_mode": "scene_mode", "confidence": "low", "matched": [],
                "reason": "No genre keywords matched; scene_mode (foundation base + separate props) is the lightest playable default. Inspect the game's camera/collision/editing needs and override if needed."}
    # playable modes beat baked unless nothing else matched
    best = next((r for r in ranked if r[1] != "baked_scene_mode"), ranked[0])
    return {"map_mode": best[1], "confidence": "high" if best[0] >= 2 else "medium", "matched": best[2],
            "alternatives": [m for _, m, _ in ranked if m != best[1]],
            "reason": "baked_scene_mode is only for explicitly non-playable scenes." if best[1] != ranked[0][1] else ""}


# --------------------------------------------------------------------------- constraints
def build_constraints(creative_prompt: str, *, kind: str = "sheet", rows: int = 1, cols: int = 1,
                      art_style: str = "pixel_art", view: str | None = None, body_only: bool = False,
                      grounded: bool = True, has_reference: bool = False, reference_keep: str | None = None,
                      reference_change: str | None = None, guide_attached: bool = False) -> dict[str, Any]:
    """Append the *invariant technical clauses* to a creative prompt the caller wrote.

    kind: sheet (animation grid) | prop_pack | single (one asset) | base_map.
    The creative content is never generated or altered; clauses are appended after it.
    """
    if art_style not in ART_STYLES:
        raise ValueError(f"art_style must be one of {ART_STYLES}")
    if kind not in ("sheet", "prop_pack", "single", "base_map"):
        raise ValueError("kind must be sheet|prop_pack|single|base_map")
    c: list[str] = [STYLE_TEXT[art_style]]
    if view:
        c.append(VIEW_TEXT[view])
    if kind != "base_map":
        c.append("Background is 100% solid flat magenta #FF00FF - no gradients, no texture, no shadow, no floor plane.")
        c.append("No text, labels, UI, numbers, arrows, speech bubbles or watermark anywhere.")
    else:
        c.append("No text, labels, UI, watermark. Foundation art only: no buildings, trees, props, actors or other runtime objects.")
    if kind in ("sheet", "prop_pack") and rows * cols > 1:
        n = rows * cols
        c.append(f"EXACTLY {n} equal-size cells in a {rows}x{cols} grid ({rows} rows of {cols} columns), read left to right then top to bottom.")
        c.append("No borders, lines or frames between cells; cells are connected only by the magenta background.")
        c.append("Every cell's subject sits centered, occupying only the central 60-70% of the cell with equal magenta margin on all four sides.")
        c.append("Nothing (limb, weapon, tail, wing tip, spark, smoke, glow) may cross or touch a cell edge.")
    if kind == "sheet" and rows * cols > 1:
        c.append("Identical bounding-box scale and pixel scale in every cell - do not zoom or crop differently between cells.")
        c.append("Same subject identity, costume/markings and palette in every cell; only the pose or animation phase changes.")
        if grounded:
            c.append("Stable feet/bottom anchor line at the same height in every cell.")
        if body_only:
            c.append("Body only: no detached slash arc, muzzle flash, projectile, impact burst, dust or long trail; keep any held "
                     "weapon close so the body bounding box stays near the idle/run size.")
    if kind == "prop_pack":
        c.append("Each cell holds ONE separate static prop, fully visible, with the same camera angle, lighting and scale logic.")
    if kind in ("single",) or (kind == "sheet" and rows * cols == 1):
        c.append("Entire subject fully inside the image with generous magenta margin on all sides; nothing touches the edge.")
    if has_reference:
        keep = reference_keep or "silhouette, palette, face/eye features, costume markings, accessories, material language and art style"
        chg = reference_change or "only the requested pose / animation phase / variant"
        c.append(f"Use the provided reference image as the visual reference. Keep: {keep}. Change: {chg}.")
    if guide_attached:
        c.append("The attached layout guide is for invisible slot count, spacing, centering and safe padding ONLY - do not reproduce "
                 "any guide boxes, safe-area rectangles, center marks, labels, borders or guide background.")
    return {"prompt": creative_prompt.strip() + "\n\n" + " ".join(c), "constraints": c}
