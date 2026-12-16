"""LLM-facing tool registry: JSON schemas + a sandboxed dispatcher.

    tb = Toolbox("/path/to/project", backend=my_backend)
    tb.schemas("openai")            # or "anthropic" / "generic"
    tb.call("plan_asset", {"asset_type": "player", "actions": ["idle", "run"]})
        -> {"ok": True, "tool": "plan_asset", "result": {...}}
        -> {"ok": False, "tool": ..., "error": {"type", "message", "hint"}}   # never raises

All file arguments are paths *inside the workspace* (relative, or absolute-but-inside). Anything
that escapes the workspace is rejected, so a model cannot read or overwrite arbitrary files.
"""
from __future__ import annotations

import json
import shutil
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Callable

from . import backends as B
from . import imgtools, maps, planner, qc, rigtools, sprites, tiles, video
from .guides import make_layout_guide
from .jobs import run_sprite_sheet_job
from .props import extract_prop_pack

S = str  # shorthand for readability in schemas


def _t(type_: str, desc: str = "", **kw: Any) -> dict[str, Any]:
    d: dict[str, Any] = {"type": type_}
    if desc:
        d["description"] = desc
    d.update(kw)
    return d


def _obj(props: dict[str, Any], required: list[str] | None = None) -> dict[str, Any]:
    return {"type": "object", "properties": props, "required": required or [], "additionalProperties": False}


PATH = lambda d="": _t("string", d or "Path inside the workspace.")  # noqa: E731
PATHS = lambda d="": _t("array", d, items={"type": "string"})  # noqa: E731
ART = _t("string", "Art style.", enum=list(planner.ART_STYLES))

_PROCESS_PROPS = {
    "mode": _t("string", "Named grid mode (idle, run, attack, player_sheet, ...) or 'sheet'/'single'; use rows+cols for custom grids."),
    "rows": _t("integer", minimum=1), "cols": _t("integer", minimum=1),
    "cell_size": _t("integer", "Output cell px (default 128, 96 for 4x4).", minimum=16),
    "label_prefix": _t("string"), "labels": _t("array", "Explicit frame names (len rows*cols).", items={"type": "string"}),
    "threshold": _t("integer", "Hard magenta key distance (default 100).", minimum=0),
    "edge_threshold": _t("integer", "Border-connected key distance (default 150).", minimum=0),
    "fit_scale": _t("number", "Fraction of the cell the largest frame may fill (default 0.85).", minimum=0.1, maximum=1),
    "trim_border": _t("integer", "px trimmed from each source cell first (default 4).", minimum=0),
    "edge_clean_depth": _t("integer", minimum=0),
    "align": _t("string", "feet/bottom pin the bbox bottom; center centres; preserve keeps each frame's vertical offset (jumps).", enum=list(sprites.ALIGNS)),
    "shared_scale": _t("boolean", "One scale for all frames (default true)."),
    "component_mode": _t("string", "largest = drop detached specks (body sheets); all = keep detached FX.", enum=["all", "largest"]),
    "component_padding": _t("integer", minimum=0), "min_component_area": _t("integer", minimum=1),
    "edge_touch_margin": _t("integer", minimum=0), "reject_edge_touch": _t("boolean"),
    "despill": _t("boolean", "Neutralise pink tint along the cut edge."), "duration_ms": _t("integer", minimum=10),
}


@dataclass
class ToolSpec:
    name: str
    description: str
    parameters: dict[str, Any]
    fn: Callable[["Toolbox", dict[str, Any]], Any]
    needs_backend: bool = False


# --------------------------------------------------------------------------- validation
def _validate(schema: dict[str, Any], value: Any, path: str = "args") -> None:
    t = schema.get("type")
    py = {"string": str, "integer": int, "number": (int, float), "boolean": bool, "array": list, "object": dict}.get(t)
    if py is not None:
        if isinstance(value, bool) and t in ("integer", "number"):
            raise ValueError(f"{path}: expected {t}, got boolean")
        if not isinstance(value, py):
            raise ValueError(f"{path}: expected {t}, got {type(value).__name__}")
    if "enum" in schema and value not in schema["enum"]:
        raise ValueError(f"{path}: must be one of {schema['enum']}, got {value!r}")
    if "minimum" in schema and isinstance(value, (int, float)) and value < schema["minimum"]:
        raise ValueError(f"{path}: must be >= {schema['minimum']}")
    if "maximum" in schema and isinstance(value, (int, float)) and value > schema["maximum"]:
        raise ValueError(f"{path}: must be <= {schema['maximum']}")
    if t == "array" and "items" in schema:
        for i, v in enumerate(value):
            _validate(schema["items"], v, f"{path}[{i}]")
    if t == "object" and "properties" in schema:
        props = schema["properties"]
        for r in schema.get("required", []):
            if r not in value:
                raise ValueError(f"{path}: missing required '{r}'")
        if schema.get("additionalProperties") is False:
            extra = set(value) - set(props)
            if extra:
                raise ValueError(f"{path}: unknown argument(s) {sorted(extra)}; allowed: {sorted(props)}")
        for k, v in value.items():
            if k in props:
                _validate(props[k], v, f"{path}.{k}")


# --------------------------------------------------------------------------- toolbox
class Toolbox:
    def __init__(self, workspace: str | Path = ".", backend: B.ImageBackend | None = None,
                 extra_read_roots: list[str | Path] | None = None):
        self.root = Path(workspace).resolve()
        self.root.mkdir(parents=True, exist_ok=True)
        self.backend = backend
        self.read_roots = [Path(p).resolve() for p in (extra_read_roots or [])]
        self._tools = {t.name: t for t in _build_specs()}

    @classmethod
    def from_env(cls, workspace: str | Path = ".") -> "Toolbox":
        return cls(workspace, backend=B.load_backend())

    # ---- paths
    def p(self, value: str, *, write: bool = False, must_exist: bool = False) -> Path:
        q = Path(value)
        q = (q if q.is_absolute() else self.root / q).resolve()
        roots = [self.root] + ([] if write else self.read_roots)
        if not any(q == r or r in q.parents for r in roots):
            raise PermissionError(f"path '{value}' is outside the workspace ({self.root.name}/)")
        if must_exist and not q.exists():
            raise FileNotFoundError(f"not found: {value}")
        return q

    def _rel(self, obj: Any) -> Any:
        if isinstance(obj, str):
            pre = str(self.root) + "/"
            return obj[len(pre):] if obj.startswith(pre) else ("." if obj == str(self.root) else obj)
        if isinstance(obj, dict):
            return {k: self._rel(v) for k, v in obj.items()}
        if isinstance(obj, (list, tuple)):
            return [self._rel(v) for v in obj]
        return obj

    # ---- schemas
    @property
    def names(self) -> list[str]:
        return list(self._tools)

    def schemas(self, fmt: str = "generic", *, include_backend_tools: bool | None = None) -> list[dict[str, Any]]:
        if include_backend_tools is None:
            include_backend_tools = True
        out = []
        for t in self._tools.values():
            if t.needs_backend and not include_backend_tools:
                continue
            if fmt == "openai":
                out.append({"type": "function", "function": {"name": t.name, "description": t.description, "parameters": t.parameters}})
            elif fmt == "anthropic":
                out.append({"name": t.name, "description": t.description, "input_schema": t.parameters})
            elif fmt == "generic":
                out.append({"name": t.name, "description": t.description, "parameters": t.parameters})
            else:
                raise ValueError("fmt must be openai|anthropic|generic")
        return out

    # ---- dispatch
    def call(self, name: str, args: dict[str, Any] | str | None = None) -> dict[str, Any]:
        try:
            if isinstance(args, str):
                args = json.loads(args) if args.strip() else {}
            args = args or {}
            if name not in self._tools:
                raise KeyError(name)
            spec = self._tools[name]
            _validate(spec.parameters, args)
            result = spec.fn(self, args)
            return {"ok": True, "tool": name, "result": self._rel(result)}
        except KeyError as e:
            return self._err(name, "unknown_tool", f"no tool named {e}", f"available: {', '.join(self._tools)}")
        except PermissionError as e:
            return self._err(name, "forbidden_path", str(e), "Use paths inside the project workspace.")
        except FileNotFoundError as e:
            return self._err(name, "not_found", str(e), "Check the path; list/inspect files you created earlier.")
        except B.NotSupported as e:
            return self._err(name, "unsupported_capability", str(e), "Call `capabilities` to see what the configured backend can do.")
        except B.BackendError as e:
            return self._err(name, "backend_error", str(e), "Retry once; if it repeats, change the prompt/reference or report it. Never paraphrase to evade a safety block.")
        except (ValueError, json.JSONDecodeError) as e:
            return self._err(name, "invalid_input", str(e), "Fix the arguments and call again (see the tool schema).")
        except Exception as e:  # noqa: BLE001
            return self._err(name, "internal_error", f"{type(e).__name__}: {e}", "Report this; do not retry blindly.")

    @staticmethod
    def _err(tool: str, typ: str, msg: str, hint: str) -> dict[str, Any]:
        return {"ok": False, "tool": tool, "error": {"type": typ, "message": msg, "hint": hint}}


# --------------------------------------------------------------------------- tool implementations
def _build_specs() -> list[ToolSpec]:
    T: list[ToolSpec] = []

    def tool(name: str, desc: str, props: dict[str, Any], required: list[str] | None = None, backend: bool = False):
        def deco(fn):
            T.append(ToolSpec(name, desc, _obj(props, required), fn, backend))
            return fn
        return deco

    # ---- planning / prompts -------------------------------------------------
    @tool("list_options", "List valid asset types, actions, grid modes, art styles, map modes and prop strategies.", {})
    def _(tb, a):
        return planner.list_options()

    @tool("capabilities", "Report which generation capabilities the configured backend has, and whether ffmpeg/scipy are available.", {})
    def _(tb, a):
        try:
            import scipy  # noqa: F401
            sc = True
        except Exception:  # noqa: BLE001
            sc = False
        return {"backend": getattr(tb.backend, "name", None), "capabilities": sorted(tb.backend.capabilities) if tb.backend else [],
                "ffmpeg": shutil.which("ffmpeg") is not None, "scipy": sc, "workspace": str(tb.root)}

    @tool("plan_asset", "Plan sheet shape(s), component mode, alignment, body-only/FX split and workflow for a sprite request. Call before generating anything.",
          {"asset_type": _t("string", enum=list(planner.ASSET_TYPES)), "action": _t("string", enum=list(planner.ACTIONS)),
           "actions": _t("array", "Several actions for one character -> one sheet each (hero_action_bundle).", items={"type": "string", "enum": list(planner.ACTIONS)}),
           "view": _t("string", enum=list(planner.VIEWS)), "frames": _t("integer", minimum=1, maximum=16), "is_hero": _t("boolean"),
           "size": _t("string", "'large' for bosses (3x3 idle).", enum=["normal", "large"]), "art_style": ART,
           "has_reference": _t("boolean"), "directions": _t("integer", minimum=1, maximum=8),
           "engine_layout": _t("string", "Final delivery layout the engine needs.", enum=["row_strip", "atlas"]),
           "cell_size": _t("integer", minimum=16)}, ["asset_type"])
    def _(tb, a):
        return planner.plan_asset(a["asset_type"], a.get("action", "idle"), **{k: v for k, v in a.items() if k not in ("asset_type", "action")})

    @tool("plan_map_props", "Classify map objects (compact / wide / tall / collision / strip) and group compact ones into square prop packs; everything else gets one-by-one / strip / wide-pack.",
          {"props": _t("array", items=_obj({"id": _t("string"), "kind": _t("string"), "aspect": _t("number", "width/height"),
                                            "collision": _t("boolean"), "repeatable": _t("boolean")}, ["id"]))}, ["props"])
    def _(tb, a):
        return planner.plan_map_props(a["props"])

    @tool("suggest_map_mode", "Pick tile_mode / scene_mode / side_scroll_mode / grid_mode / room_chunk_mode / baked_scene_mode from a game description.",
          {"description": _t("string")}, ["description"])
    def _(tb, a):
        return planner.suggest_map_mode(a["description"])

    @tool("build_constraints", "Append the invariant technical clauses (magenta background, exact grid, containment, identity lock, body-only, reference role) to a creative prompt YOU wrote. Does not write creative content.",
          {"creative_prompt": _t("string"), "kind": _t("string", enum=["sheet", "prop_pack", "single", "base_map"]), "rows": _t("integer", minimum=1),
           "cols": _t("integer", minimum=1), "art_style": ART, "view": _t("string", enum=list(planner.VIEWS)), "body_only": _t("boolean"),
           "grounded": _t("boolean"), "has_reference": _t("boolean"), "reference_keep": _t("string"), "reference_change": _t("string"),
           "guide_attached": _t("boolean")}, ["creative_prompt"])
    def _(tb, a):
        return planner.build_constraints(a.pop("creative_prompt"), **a)

    @tool("make_layout_guide", "Create a geometry-only layout guide PNG (slots, centre lines, safe area) to pass as the image input of an image-to-image call.",
          {"rows": _t("integer", minimum=1), "cols": _t("integer", minimum=1), "output": PATH(), "cell_width": _t("integer", minimum=32),
           "cell_height": _t("integer", minimum=32), "safe_margin_x": _t("integer", minimum=0), "safe_margin_y": _t("integer", minimum=0),
           "label_cells": _t("boolean")}, ["rows", "cols", "output"])
    def _(tb, a):
        out = tb.p(a.pop("output"), write=True)
        return make_layout_guide(a.pop("rows"), a.pop("cols"), out, **a)

    # ---- generation ---------------------------------------------------------
    @tool("generate_image", "Generate an image via the configured backend. No refs -> text-to-image; `image` -> edit/restyle that one image; `images` (2+) -> reference composition. Saves <output>.prompt.txt beside it.",
          {"prompt": _t("string"), "output": PATH("Where to save the PNG."), "image": PATH("ONE source image to edit/keep identity from."),
           "images": PATHS("2+ reference images."), "aspect_ratio": _t("string", "e.g. 1:1, 16:9, 9:16, 3:4, 4:3.")},
          ["prompt", "output"], backend=True)
    def _(tb, a):
        return B.generate_image(tb.backend, a["prompt"], tb.p(a["output"], write=True),
                                image=tb.p(a["image"], must_exist=True) if a.get("image") else None,
                                images=[tb.p(x, must_exist=True) for x in a["images"]] if a.get("images") else None,
                                aspect_ratio=a.get("aspect_ratio"))

    @tool("generate_video", "Animate ONE still (image-to-video). Use a magenta-background base, in-place motion, locked camera. Output feeds video_to_sprite.",
          {"prompt": _t("string"), "image": PATH("Source still."), "output": PATH("Where to save the .mp4."),
           "duration": _t("integer", minimum=1, maximum=30), "resolution": _t("string", enum=["480p", "720p", "1080p"])},
          ["prompt", "image", "output"], backend=True)
    def _(tb, a):
        return B.generate_video(tb.backend, a["prompt"], tb.p(a["image"], must_exist=True), tb.p(a["output"], write=True),
                                duration=a.get("duration", 6), resolution=a.get("resolution", "480p"))

    @tool("run_sprite_sheet_job", "One-shot: generate a raw magenta sheet -> process_sprite_sheet -> qc_sprite_sheet, regenerating up to `attempts` times with technical fix hints. Always still requires visual review.",
          {"prompt": _t("string", "Full prompt (creative + build_constraints output)."), "output_dir": PATH(),
           "process_args": _obj(_PROCESS_PROPS), "image": PATH(), "images": PATHS(), "reference_dir": PATH("Accepted idle/run output dir for the body-scale check."),
           "attempts": _t("integer", minimum=1, maximum=5), "cyclic": _t("boolean"), "aspect_ratio": _t("string")},
          ["prompt", "output_dir", "process_args"], backend=True)
    def _(tb, a):
        return run_sprite_sheet_job(
            tb.backend, prompt=a["prompt"], out_dir=tb.p(a["output_dir"], write=True), process_args=a["process_args"],
            image=tb.p(a["image"], must_exist=True) if a.get("image") else None,
            images=[tb.p(x, must_exist=True) for x in a["images"]] if a.get("images") else None,
            reference_dir=tb.p(a["reference_dir"], must_exist=True) if a.get("reference_dir") else None,
            attempts=a.get("attempts", 1), cyclic=a.get("cyclic", True), aspect_ratio=a.get("aspect_ratio"))

    # ---- sprites ------------------------------------------------------------
    @tool("process_sprite_sheet", "Chroma-key a magenta-background sheet, split the grid, normalise frames, write frames/sheet/GIF/pipeline-meta.json and per-frame QC.",
          {"input": PATH("Raw generated sheet."), "output_dir": PATH(), "prompt": _t("string", "Saved as prompt-used.txt."), **_PROCESS_PROPS},
          ["input", "output_dir"])
    def _(tb, a):
        inp, out = tb.p(a.pop("input"), must_exist=True), tb.p(a.pop("output_dir"), write=True)
        return sprites.process_sheet(inp, out, **a)

    @tool("qc_sprite_sheet", "Quantitative QC of a processed sheet dir: edge contact, empty frames, magenta residue, scale drift, body-vs-reference height, frozen frames, loop closure.",
          {"sheet_dir": PATH(), "reference_dir": PATH("Accepted idle/run dir to compare body height against."), "cyclic": _t("boolean"),
           "max_scale_drift": _t("number"), "max_residue": _t("number"), "min_body_ratio": _t("number")}, ["sheet_dir"])
    def _(tb, a):
        sd = tb.p(a.pop("sheet_dir"), must_exist=True)
        rd = tb.p(a.pop("reference_dir"), must_exist=True) if a.get("reference_dir") else None
        a.pop("reference_dir", None)
        return qc.qc_sprite_sheet(sd, reference_dir=rd, **a)

    @tool("make_contact_sheet", "Labelled grid of images on a checkerboard for visual side-by-side / flip-test review. Give `images` or a processed `sheet_dir`.",
          {"images": PATHS(), "sheet_dir": PATH("process_sprite_sheet output dir (uses its frames in order)."), "output": PATH(),
           "columns": _t("integer", minimum=1), "thumb": _t("integer", minimum=32), "labels": _t("boolean")}, ["output"])
    def _(tb, a):
        if a.get("sheet_dir"):
            sd = tb.p(a["sheet_dir"], must_exist=True)
            names = json.loads((sd / "pipeline-meta.json").read_text())["frame_labels"]
            imgs = [sd / f"{n}.png" for n in names]
        elif a.get("images"):
            imgs = [tb.p(x, must_exist=True) for x in a["images"]]
        else:
            raise ValueError("give `images` or `sheet_dir`")
        return sprites.contact_sheet(imgs, tb.p(a["output"], write=True), columns=a.get("columns", 4), thumb=a.get("thumb", 160), labels=a.get("labels", True))

    @tool("assemble_atlas", "Pack QC-passed per-action sheet dirs into one engine atlas PNG + JSON (TexturePacker JSON-hash style + animations). Pads, never scales.",
          {"actions": _t("array", items=_obj({"name": _t("string"), "sheet_dir": PATH(), "frames": PATHS(), "fps": _t("number"), "loop": _t("boolean"),
                                              "anchor": _t("string", enum=["feet", "bottom", "center"])}, ["name"])),
           "output_dir": PATH(), "name": _t("string"), "columns": _t("integer", minimum=1),
           "pivot": _t("array", "[x,y] 0..1 applied to every frame.", items={"type": "number"})}, ["actions", "output_dir"])
    def _(tb, a):
        acts = []
        for x in a["actions"]:
            x = dict(x)
            if x.get("sheet_dir"):
                x["sheet_dir"] = tb.p(x["sheet_dir"], must_exist=True)
            if x.get("frames"):
                x["frames"] = [tb.p(f, must_exist=True) for f in x["frames"]]
            acts.append(x)
        return sprites.assemble_atlas(acts, tb.p(a["output_dir"], write=True), name=a.get("name", "atlas"), columns=a.get("columns"),
                                      pivot=tuple(a["pivot"]) if a.get("pivot") else None)

    # ---- video --------------------------------------------------------------
    @tool("video_to_sprite", "ffmpeg-extract a video, magenta-key the frames, optionally detect one seamless loop, then sample/normalise dense strips/grids/GIFs.",
          {"video": PATH(), "output_dir": PATH(), "name": _t("string"), "frame_counts": _t("string", "e.g. '8,16,24'."), "cell_size": _t("integer", minimum=16),
           "body_height": _t("integer", minimum=8), "foot_y": _t("integer", minimum=1), "fps": _t("number", "0 = every decoded frame."),
           "dist": _t("number"), "anchor": _t("string", enum=["feet", "center"]), "action": _t("string", "File prefix: run/walk/idle..."),
           "cycle": _t("string", "auto = find one loop and sample only that.", enum=["none", "auto"]), "min_cycle_len": _t("integer", minimum=2)},
          ["video", "output_dir"])
    def _(tb, a):
        return video.video_to_sprite(tb.p(a.pop("video"), must_exist=True), tb.p(a.pop("output_dir"), write=True), **a)

    # ---- maps ---------------------------------------------------------------
    @tool("extract_prop_pack", "Cut a magenta prop-pack sheet into transparent <label>/prop.png files + manifest. Use reject_edge_touch to refuse cropped props.",
          {"input": PATH(), "rows": _t("integer", minimum=1), "cols": _t("integer", minimum=1), "output_dir": PATH(), "labels": _t("array", items={"type": "string"}),
           "manifest": PATH(), "component_mode": _t("string", enum=["all", "largest"]), "component_padding": _t("integer", minimum=0),
           "min_component_area": _t("integer", minimum=1), "reject_edge_touch": _t("boolean"), "keep_empty": _t("boolean"), "despill": _t("boolean"),
           "trim_border": _t("integer", minimum=0), "edge_clean_depth": _t("integer", minimum=0), "threshold": _t("integer"), "edge_threshold": _t("integer")},
          ["input", "rows", "cols", "output_dir"])
    def _(tb, a):
        inp, out = tb.p(a.pop("input"), must_exist=True), tb.p(a.pop("output_dir"), write=True)
        if a.get("manifest"):
            a["manifest"] = tb.p(a["manifest"], write=True)
        return extract_prop_pack(inp, a.pop("rows"), a.pop("cols"), out, **a)

    @tool("compose_layered_preview", "Flatten base + placed props (y-sorted, foreground last) into a QA-only preview PNG.",
          {"base": PATH(), "placements": PATH("JSON list or {props/foreground/objects: [...]}"), "output": PATH(), "report": PATH()},
          ["base", "placements", "output"])
    def _(tb, a):
        return maps.compose_layered_preview(tb.p(a["base"], must_exist=True), tb.p(a["placements"], must_exist=True), tb.p(a["output"], write=True),
                                            report=tb.p(a["report"], write=True) if a.get("report") else None, project_root=tb.root)

    @tool("validate_map_bundle", "Validate a map-bundle.json against the map doctrine (dimensions, prompts, alpha, parallax, metadata, critical points). Errors block 'done'.",
          {"manifest": PATH()}, ["manifest"])
    def _(tb, a):
        return maps.validate_map_bundle(tb.p(a["manifest"], must_exist=True), project_root=tb.root)

    @tool("normalize_image", "Deterministically resize/crop/pad an image to an exact canvas (e.g. a parallax plate to stage_canvas).",
          {"input": PATH(), "output": PATH(), "width": _t("integer", minimum=1), "height": _t("integer", minimum=1),
           "fit": _t("string", enum=["cover", "contain", "stretch"]), "pad_color": _t("string", "'transparent' or '#RRGGBB'.")},
          ["input", "output", "width", "height"])
    def _(tb, a):
        return imgtools.normalize_image(tb.p(a.pop("input"), must_exist=True), tb.p(a.pop("output"), write=True), a.pop("width"), a.pop("height"), **a)

    # ---- tiles --------------------------------------------------------------
    @tool("tile_seam_check", "The mandatory real-repeat test for a seamless tile: writes repeat-preview.png and measures seam + tone-gradient problems.",
          {"tile": PATH(), "output_dir": PATH(), "repeat": _t("integer", minimum=2, maximum=6)}, ["tile", "output_dir"])
    def _(tb, a):
        return tiles.tile_seam_check(tb.p(a["tile"], must_exist=True), tb.p(a["output_dir"], write=True), repeat=a.get("repeat", 2))

    @tool("slice_tileset", "Slice an edge-to-edge tileset image into equal tiles (e.g. a 3x3 transition set).",
          {"image": PATH(), "rows": _t("integer", minimum=1), "cols": _t("integer", minimum=1), "output_dir": PATH(),
           "labels": _t("array", items={"type": "string"}), "tile_size": _t("integer", minimum=1)}, ["image", "rows", "cols", "output_dir"])
    def _(tb, a):
        return tiles.slice_tileset(tb.p(a.pop("image"), must_exist=True), a.pop("rows"), a.pop("cols"), tb.p(a.pop("output_dir"), write=True), **a)

    @tool("rotation_variants", "Write 0/90/180/270 rotations of a square edge/corner tile. Only valid if the art encodes no direction (light, gravity, text).",
          {"tile": PATH(), "output_dir": PATH(), "stem": _t("string")}, ["tile", "output_dir"])
    def _(tb, a):
        return tiles.rotation_variants(tb.p(a["tile"], must_exist=True), tb.p(a["output_dir"], write=True), stem=a.get("stem"))

    # ---- inspection / misc --------------------------------------------------
    @tool("inspect_image", "Facts about an image (size, alpha, bbox, colours, magenta background/residue) and an optional downscaled preview PNG to attach to your vision input. Use this wherever the skills say 'look at the image'.",
          {"path": PATH(), "preview": PATH("Optional preview output path."), "preview_max": _t("integer", minimum=64, maximum=2048)}, ["path"])
    def _(tb, a):
        return imgtools.inspect_image(tb.p(a["path"], must_exist=True), preview=tb.p(a["preview"], write=True) if a.get("preview") else None,
                                      preview_max=a.get("preview_max", 768))

    @tool("composite_on_magenta", "Place an existing transparent sprite on solid #FF00FF (base still for image-to-video, or to re-key).",
          {"input": PATH(), "output": PATH(), "margin": _t("integer", minimum=0)}, ["input", "output"])
    def _(tb, a):
        return imgtools.composite_on_magenta(tb.p(a["input"], must_exist=True), tb.p(a["output"], write=True), margin=a.get("margin", 0))

    # ---- rig route (armature_gen / rig2sprites / sprite2video) -----------------
    @tool("list_rig_clips", "Inspect a GLB: is it skinned, which animation clips it has, whether it needs rig_character.",
          {"glb": PATH()}, ["glb"])
    def _(tb, a):
        return rigtools.list_rig_clips(tb.p(a["glb"], must_exist=True))

    @tool("rig_character", "Auto-rig a bare humanoid mesh GLB (T/A-pose): Mixamo 65-bone armature + skin weights + the bundled animation clips. ~5-30 s, no GPU. Check `warnings` and render a test pose.",
          {"src": PATH("Unrigged .glb."), "dst": PATH("Output rigged .glb."), "clips": _t("array", "Clip names to embed; omit for all.", items={"type": "string"}),
           "fingers": _t("boolean"), "sigma": _t("number", "Skin blend softness, fraction of height (default 0.02).", minimum=0.002, maximum=0.1),
           "overrides": _t("object", "Joint position fixes in input coords, e.g. {\"LeftHand\": [0.5,1.07,0.07]}.", additionalProperties=_t("array", items={"type": "number"})),
           "library": _t("array", "Shattered Dreams animation library clips to embed too: \"set/clip\" ids or full names (find them with list_library_clips).", items={"type": "string", "maxLength": 80}, maxItems=64)},
          ["src", "dst"])
    def _(tb, a):
        clips = a.get("clips") or ("none" if a.get("library") and a.get("clips") == [] else "all")
        return rigtools.rig_character(tb.p(a["src"], must_exist=True), tb.p(a["dst"], write=True), clips=clips,
                                      fingers=a.get("fingers", True), sigma=a.get("sigma", 0.020), overrides=a.get("overrides"),
                                      library=a.get("library") or ())

    @tool("list_library_clips", "Search the Shattered Dreams animation library (1,100+ clips on the universal rig: movement, guns, melee, dance, creatures ...) for clips rig_character can embed.",
          {"query": _t("string", "Words in the clip name or id."), "group": _t("string", "move | gun | melee | react | life | dance | creature | vehicle"),
           "game": _t("string", "fps | fighter | rpg | horror | city ..."), "limit": _t("integer", minimum=1, maximum=200)}, [])
    def _(tb, a):
        return rigtools.list_library_clips(a.get("query", ""), a.get("group", ""), a.get("game", ""), int(a.get("limit", 50)))

    @tool("equip_gear", "Skin gear meshes (vest, helmet, weapon...) to a rigged body GLB so they animate with it; hides body triangles under the gear.",
          {"body": PATH("Rigged .glb."), "gear": PATHS("Gear .glb files."), "output": PATH(), "hide_body": _t("boolean"),
           "scale": _t("number", minimum=0.01, maximum=100), "offset": _t("array", "[x,y,z] applied to gear first.", items={"type": "number"}, minItems=3, maxItems=3)},
          ["body", "gear", "output"])
    def _(tb, a):
        return rigtools.equip_gear(tb.p(a["body"], must_exist=True), [tb.p(g, must_exist=True) for g in a["gear"]], tb.p(a["output"], write=True),
                                   hide_body=a.get("hide_body", True), scale=a.get("scale", 1.0), offset=tuple(a.get("offset", (0, 0, 0))))

    @tool("plan_rig_render", "Pick render options (view, directions, cell size, style) and map wanted actions to a GLB's actual clip names for a game type.",
          {"game_type": _t("string", "platformer | beat_em_up | rpg_topdown | iso | fighting | visual_novel"),
           "style": _t("string", enum=["smooth", "realistic", "cel", "toon-pop", "pixel", "comic"]),
           "actions": _t("array", "e.g. idle, walk, run, attack.", items={"type": "string"}),
           "available_clips": _t("array", "clip_names from list_rig_clips.", items={"type": "string"})}, ["game_type"])
    def _(tb, a):
        return rigtools.plan_rig_render(a["game_type"], style=a.get("style", "smooth"), actions=a.get("actions"), available_clips=a.get("available_clips"))

    @tool("render_rig_sprites", "Render a rigged GLB into transparent sprite sheets + clip JSON (orthographic, deterministic, no backend needed). Supports side/front/iso, N directions, styles, trim/mirror/indexed packing, sockets, GIFs.",
          {"glb": PATH(), "output_dir": PATH(), "clips": _t("array", "Clip names; omit for all.", items={"type": "string"}),
           "character_height_m": _t("number", "Real height; turns on world-scale (same px/metre across characters).", minimum=0.2, maximum=20),
           "view": _t("string", enum=["iso", "side", "front"]), "dirs": _t("integer", minimum=1, maximum=16), "yaw0": _t("number"), "elev": _t("number"),
           "ppm": _t("number", "world-scale pixels per metre.", minimum=8), "size": _t("string", "Cell size N or WxH."), "pad": _t("integer", minimum=0),
           "fps": _t("number", minimum=1, maximum=60), "clip_fps": _t("string", "PAT=FPS,..."), "frames": _t("integer", minimum=2, maximum=240), "ssaa": _t("integer", minimum=1, maximum=4),
           "cols": _t("integer", minimum=1), "max_sheet": _t("integer", minimum=256),
           "trim": _t("boolean"), "mirror": _t("boolean"), "mirror_clips": _t("string"), "pot": _t("boolean"), "low_end": _t("boolean"),
           "format": _t("string", enum=["rgba8", "rgba4444", "indexed", "indexed-alpha"]), "colors": _t("integer", minimum=2, maximum=256),
           "style": _t("string", enum=["smooth", "realistic", "cel", "toon-pop", "pixel", "comic"]), "shader": _t("string", enum=["lambert", "blinn", "matcap", "flat"]),
           "matcap": _t("string", enum=["clay", "chrome", "gold", "jade", "pearl"]), "ao": _t("number"), "shadow_blob": _t("number"), "cel": _t("integer"), "rim": _t("number"),
           "pop": _t("number"), "palette": _t("integer"), "ink": _t("number"), "outline": _t("integer"), "outline_color": _t("string"), "pixel": _t("integer", minimum=1),
           "hard_alpha": _t("boolean"), "posterize": _t("integer"), "dither": _t("boolean"), "hue": _t("number"),
           "root_motion": _t("boolean"), "parts": _t("boolean"), "gif": _t("boolean"), "sockets": _t("boolean")}, ["glb", "output_dir"])
    def _(tb, a):
        return rigtools.render_rig_sprites(tb.p(a.pop("glb"), must_exist=True), tb.p(a.pop("output_dir"), write=True), clips=a.pop("clips", None),
                                           character_height_m=a.pop("character_height_m", None), **a)

    @tool("import_rig_clip", "Bridge: unpack one direction of a rendered rig clip JSON into a gamekit sheet dir (frame PNGs + pipeline-meta.json + GIF) that qc_sprite_sheet, make_contact_sheet and assemble_atlas accept. Handles trimmed/mirrored/indexed clips. Omit clip_json to import every clip in `render_dir`.",
          {"clip_json": PATH("One <clip>.json from render_rig_sprites."), "render_dir": PATH("Alternative: import all clips of this render dir."),
           "output_dir": PATH(), "direction": _t("string", "Direction name (E, SE, ...) or 'first'. With render_dir: omit for all directions."),
           "clips": _t("array", "With render_dir: only these clips.", items={"type": "string"}), "name": _t("string"), "variant": _t("string", "Indexed recolour palette name."),
           "gif": _t("boolean")}, ["output_dir"])
    def _(tb, a):
        out = tb.p(a["output_dir"], write=True)
        if a.get("clip_json"):
            return rigtools.import_rig_clip(tb.p(a["clip_json"], must_exist=True), out, direction=a.get("direction", "first"), name=a.get("name"),
                                            variant=a.get("variant"), gif=a.get("gif", True))
        if a.get("render_dir"):
            dirs = [a["direction"]] if a.get("direction") and a["direction"] != "first" else None
            return rigtools.import_rig_clips(tb.p(a["render_dir"], must_exist=True), out, directions=dirs, clips=a.get("clips"))
        raise ValueError("give clip_json or render_dir")

    @tool("make_scene_video", "Render a 2.5D scene MP4 from rig sprite sheets: actors with paths, camera keyframes, shake, dialogue boxes, optional offline TTS, SFX, BGM. Needs ffmpeg. All referenced files must be inside the workspace.",
          {"scene": _t("object", "sprite2video scene: {bg, size, fps, duration, shadow, camera[], shake[], sfx[], bgm, actors[{json,dir,scale,start,end,end_time,delay,loop}], dialogue[{start,end,speaker,text,color}]}"),
           "output": PATH("Output .mp4.")}, ["scene", "output"])
    def _(tb, a):
        return rigtools.make_scene_video(a["scene"], tb.p(a["output"], write=True), lambda v: tb.p(v, must_exist=True))

    return T
