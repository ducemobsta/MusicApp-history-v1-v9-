"""Rig route: bare humanoid GLB -> Mixamo armature -> rendered sprite sheets -> gamekit sheet dirs.

Wraps the bundled `armature_gen` package (gamekit/third_party/armature_gen; numpy + Pillow only) with
allow-listed arguments, captured output and path-confined file access, and bridges rig2sprites clip JSON
(plain / trimmed / mirrored / palette-indexed) into the `pipeline-meta.json` + frame-PNG layout that
`qc_sprite_sheet`, `make_contact_sheet` and `assemble_atlas` already understand.
"""
from __future__ import annotations

import contextlib
import io
import json
import re
import struct
from pathlib import Path
from typing import Any, Callable

from PIL import Image

from .sprites import slugify

# ------------------------------------------------------------------ lazy access to the bundled package
def _ag():
    from .. import armature_gen  # noqa: F401
    return armature_gen


def _r2s():
    from ..armature_gen.vendor import rig2sprites_v3 as rig2sprites
    return rig2sprites


def _s2v():
    from ..armature_gen.vendor import sprite2video
    return sprite2video


def _atlas_cls():
    from ..armature_gen.vendor.sprite_atlas import ClipAtlas
    return ClipAtlas


def _run_captured(fn: Callable[[], Any]) -> tuple[Any, str]:
    """Run a CLI-style entry point, capturing stdout/stderr; turn SystemExit(msg) into a ValueError."""
    buf = io.StringIO()
    with contextlib.redirect_stdout(buf), contextlib.redirect_stderr(buf):
        try:
            res = fn()
        except SystemExit as e:
            if e.code not in (0, None):
                raise ValueError(str(e.code) if isinstance(e.code, str) else f"tool exited with code {e.code}\n{buf.getvalue()[-600:]}") from None
            res = None
    return res, buf.getvalue()


# ------------------------------------------------------------------ GLB inspection (no heavy deps)
def read_glb_json(path: str | Path) -> dict[str, Any]:
    data = Path(path).read_bytes()
    if data[:4] == b"glTF":
        _, _, total = struct.unpack("<4sII", data[:12])
        off = 12
        while off + 8 <= min(total, len(data)):
            clen, ctype = struct.unpack("<II", data[off:off + 8])
            if ctype == 0x4E4F534A:
                return json.loads(data[off + 8:off + 8 + clen].decode("utf-8"))
            off += 8 + clen + (-clen % 4)
        raise ValueError("GLB has no JSON chunk")
    return json.loads(data.decode("utf-8"))  # plain .gltf


def list_rig_clips(glb: str | Path) -> dict[str, Any]:
    """Animation clips, skinning and mesh facts of a GLB - tells you whether it still needs rig_character."""
    j = read_glb_json(glb)
    clips = []
    for i, an in enumerate(j.get("animations", [])):
        clips.append({"index": i, "name": an.get("name") or f"anim_{i}", "channels": len(an.get("channels", []))})
    skins = j.get("skins", [])
    joints = len(skins[0]["joints"]) if skins else 0
    nodes = j.get("nodes", [])
    jn = {nodes[k].get("name", "") for k in (skins[0]["joints"] if skins else [])}
    return {
        "has_skin": bool(skins), "joint_count": joints, "mixamo_names": any(n.startswith("mixamorig") for n in jn),
        "meshes": len(j.get("meshes", [])), "clips": clips, "clip_names": [c["name"] for c in clips],
        "needs_rigging": not skins,
        "next": ("render_rig_sprites" if skins and clips else "rig_character" if not skins else "rig_character (adds the clip library) or render a static pose"),
    }


# ------------------------------------------------------------------ rig / gear
def rig_character(src: Path, dst: Path, *, clips: Any = "all", fingers: bool = True, sigma: float = 0.020,
                  overrides: dict | None = None, library=()) -> dict[str, Any]:
    dst.parent.mkdir(parents=True, exist_ok=True)
    from ..armature_gen.rig import rig_character as _rig
    lib = [str(x).strip() for x in (library or ()) if str(x).strip()]
    if lib:                                 # (Shattered Dreams) unknown clips fail before the rig is built
        from ..armature_gen.library_bridge import Library
        Library().select(lib)
    rep, log = _run_captured(lambda: _rig(str(src), str(dst), clips=clips, fingers=fingers, overrides=overrides or None,
                                          sigma=sigma, verbose=False, library=lib))
    rep = rep if isinstance(rep, dict) else {}
    out = {"rigged_glb": str(dst), "warnings": list(rep.get("warnings", []))}
    for k, v in rep.items():
        if k != "warnings" and isinstance(v, (int, float, str, bool)):
            out[k] = v
    info = list_rig_clips(dst)
    out.update({"clips": info["clip_names"], "joint_count": info["joint_count"]})
    return out


def equip_gear(body: Path, gear: list[Path], out: Path, *, hide_body: bool = True, hide_margin: float = 0.02,
               scale: float = 1.0, offset: tuple[float, float, float] = (0, 0, 0)) -> dict[str, Any]:
    out.parent.mkdir(parents=True, exist_ok=True)
    from ..armature_gen.gear import equip
    rep, _ = _run_captured(lambda: equip(str(body), [str(g) for g in gear], str(out), hide_body=hide_body,
                                         hide_margin=hide_margin, scale=scale, offset=tuple(offset), verbose=False))
    return {"equipped_glb": str(out), "report": json.loads(json.dumps(rep, default=str)) if rep is not None else None}


def list_library_clips(query: str = "", group: str = "", game: str = "", limit: int = 50) -> dict[str, Any]:
    """(Shattered Dreams) The animation library's body clips (the built-in ones and the studio home's anim layer)."""
    from sdtools import studio_link
    animlib = studio_link.import_studio("animlib")
    q = str(query).lower()
    rows = [c for c in animlib.catalog().get("clips", []) if c.get("rig") == "body"
            and (not group or c.get("group") == group) and (not game or game in (c.get("games") or []))
            and (not q or q in (str(c.get("name")) + " " + c["id"]).lower())]
    return {"total": len(rows), "clips": [{"id": c["id"], "name": c.get("name"), "group": c.get("group"),
                                           "games": c.get("games"), "seconds": round(float(c.get("duration", 0)), 2)}
                                          for c in rows[:max(1, min(int(limit), 200))]],
            "next": "rig_character with library: [ids]"}


# ------------------------------------------------------------------ render
# allow-listed rig2sprites flags: python name -> (flag, kind)   kind: v=value, b=store_true
_RENDER_FLAGS: dict[str, tuple[str, str]] = {
    "view": ("--view", "v"), "dirs": ("--dirs", "v"), "yaw0": ("--yaw0", "v"), "elev": ("--elev", "v"),
    "height": ("--height", "v"), "ppm": ("--ppm", "v"), "size": ("--size", "v"), "pad": ("--pad", "v"),
    "fps": ("--fps", "v"), "clip_fps": ("--clip-fps", "v"), "frames": ("--frames", "v"), "ssaa": ("--ssaa", "v"),
    "cols": ("--cols", "v"), "max_sheet": ("--max-sheet", "v"),
    "trim": ("--trim", "b"), "mirror": ("--mirror", "b"), "mirror_clips": ("--mirror-clips", "v"),
    "pot": ("--pot", "b"), "low_end": ("--low-end", "b"),
    "format": ("--format", "v"), "colors": ("--colors", "v"),
    "style": ("--style", "v"), "shader": ("--shader", "v"), "matcap": ("--matcap", "v"), "ao": ("--ao", "v"),
    "shadow_blob": ("--shadow-blob", "v"), "cel": ("--cel", "v"), "rim": ("--rim", "v"), "pop": ("--pop", "v"),
    "palette": ("--palette", "v"), "ink": ("--ink", "v"), "outline": ("--outline", "v"),
    "outline_color": ("--outline-color", "v"), "pixel": ("--pixel", "v"), "hard_alpha": ("--hard-alpha", "b"),
    "posterize": ("--posterize", "v"), "dither": ("--dither", "b"), "hue": ("--hue", "v"),
    "root_motion": ("--root-motion", "b"), "parts": ("--parts", "b"), "gif": ("--gif", "b"), "sockets": ("--sockets", "b"),
    # delta 180: the renderers were merged, so the controls that used to live only in v2 are reachable here too.
    # Without these the merge would be real but invisible to anything driving the rig through assetkit.
    "gamma": ("--gamma", "v"), "lift": ("--lift", "v"), "sat": ("--sat", "v"), "val": ("--val", "v"),
    "contrast": ("--contrast", "v"), "auto_level": ("--auto-level", "v"), "grade": ("--grade", "v"),
    "quantize": ("--quantize", "v"), "quantize_colors": ("--quantize-colors", "v"),
    "toon_bias": ("--toon-bias", "v"), "rim_width": ("--rim-width", "v"), "light": ("--light", "v"),
    "lod": ("--lod", "v"),
    # v3's own controls that were never allow-listed either
    "cel_soft": ("--cel-soft", "v"), "cel_shadow": ("--cel-shadow", "v"), "cel_hi": ("--cel-hi", "v"),
    "shadow_tint": ("--shadow-tint", "v"), "light_ramp": ("--light-ramp", "v"), "light_x": ("--light-x", "v"),
    "halftone": ("--halftone", "v"), "spec": ("--spec", "v"), "shine": ("--shine", "v"),
    "pop_bright": ("--pop-bright", "v"), "matcap_mix": ("--matcap-mix", "v"),
    "shadow_size": ("--shadow-size", "v"), "shadow_tint_blob": ("--shadow-tint", "v"),
    "fps_scale": ("--fps-scale", "v"), "downscale": ("--downscale", "v"), "align": ("--align", "v"),
    "spacing": ("--spacing", "v"), "variant": ("--variant", "v"), "compress": ("--compress", "v"),
}


def render_rig_sprites(glb: Path, out_dir: Path, *, clips: Any = None, character_height_m: float | None = None,
                       **opts: Any) -> dict[str, Any]:
    """Render a rigged GLB to sprite sheets + clip JSON via rig2sprites (pure numpy, no GPU)."""
    out_dir.mkdir(parents=True, exist_ok=True)
    unknown = sorted(k for k in opts if k not in _RENDER_FLAGS and opts[k] is not None)
    if unknown:
        raise ValueError(f"unknown render option(s): {unknown}. Allowed: {sorted(_RENDER_FLAGS)}")
    argv = [f"{glb}:{character_height_m}" if character_height_m else str(glb)]
    if clips:
        argv += ["--clip", ",".join(clips) if isinstance(clips, (list, tuple)) else str(clips)]
    for k, v in opts.items():
        if v is None or v is False:
            continue
        flag, kind = _RENDER_FLAGS[k]
        argv += [flag] if kind == "b" else [flag, str(v)]
    argv += ["--out", str(out_dir)]
    _, log = _run_captured(lambda: _r2s().main(argv))
    jsons = sorted(p for p in out_dir.glob("*.json") if _is_clip_json(p))
    if not jsons:
        raise RuntimeError("renderer produced no clip JSON. Output tail:\n" + log[-800:])
    summary = []
    for p in jsons:
        m = json.loads(p.read_text(encoding="utf-8"))
        summary.append({"clip": m.get("clip", p.stem), "json": str(p), "frames": m.get("frames"), "fps": m.get("fps"),
                        "loop": m.get("loop"), "frame_size": m.get("frame_size"),
                        "directions": [d["name"] for d in m.get("dirs", [])], "trimmed": bool(m.get("trimmed")),
                        "format": m.get("image_format")})
    return {"out_dir": str(out_dir), "clips": summary, "argv": argv[1:], "log_tail": log[-400:]}


def _is_clip_json(p: Path) -> bool:
    try:
        m = json.loads(p.read_text(encoding="utf-8"))
    except Exception:
        return False
    return isinstance(m, dict) and "dirs" in m and "frame_size" in m and "files" in m


# ------------------------------------------------------------------ bridge: clip JSON -> gamekit sheet dir
def import_rig_clip(clip_json: Path, out_dir: Path, *, direction: str = "first", name: str | None = None,
                    variant: str | None = None, gif: bool = True) -> dict[str, Any]:
    """Unpack one direction of a rig2sprites clip into <out_dir>/<name>-<n>.png + pipeline-meta.json (+ animation.gif).

    Works for plain, trimmed, mirrored and indexed clips (ClipAtlas undoes them). The result is a normal gamekit
    sheet dir, so qc_sprite_sheet / make_contact_sheet / assemble_atlas accept it directly. Rig frames are
    consistent by construction (one camera, one scale), so cells are NOT re-normalised here.
    """
    atlas = _atlas_cls()(str(clip_json), variant=variant)
    names = atlas.dir_names
    if str(direction).lower() == "first":
        di = 0
    elif str(direction).lower() == "all":
        raise ValueError("pass one direction name (use import_rig_clip once per direction); available: " + ", ".join(names))
    else:
        try:
            di = [n.lower() for n in names].index(str(direction).lower())
        except ValueError:
            if len(names) == 1:
                di = 0
            else:
                raise ValueError(f"direction '{direction}' not in clip. Available: {', '.join(names)}") from None
    dname = names[di]
    meta_in = atlas.meta
    clip = meta_in.get("clip", Path(clip_json).stem)
    base = slugify(name or f"{clip}-{dname}")
    out_dir.mkdir(parents=True, exist_ok=True)
    frames = atlas.frames(di)
    labels = []
    edge = []
    for i, im in enumerate(frames):
        lab = f"{base}-{i + 1}"
        im.save(out_dir / f"{lab}.png")
        labels.append(lab)
        a = im.getchannel("A")
        bb = a.getbbox()
        if bb and (bb[0] <= 0 or bb[1] <= 0 or bb[2] >= im.width or bb[3] >= im.height):
            edge.append(lab)
    fps = float(meta_in.get("fps", 12))
    if gif and frames:
        frames[0].save(out_dir / "animation.gif", save_all=True, append_images=frames[1:], duration=int(round(1000 / fps)),
                       loop=0, disposal=2, transparency=0)
    gp = meta_in.get("ground_pivot") or meta_in.get("floor_pivot")
    meta = {
        "source": "rig2sprites", "clip": clip, "direction": dname, "direction_yaw": atlas.dirs[di].get("yaw"),
        "frame_labels": labels, "frame_count": len(labels), "cell_size": [atlas.W, atlas.H], "fps": fps,
        "loop": bool(meta_in.get("loop", True)), "edge_touch_frames": edge, "background": "transparent",
        "pivot_px": gp, "pivot_norm": ([gp[0] / atlas.W, gp[1] / atlas.H] if gp else None),
        "camera": meta_in.get("camera"), "origin_json": str(clip_json), "rig_clip": True,
    }
    (out_dir / "pipeline-meta.json").write_text(json.dumps(meta, indent=2), encoding="utf-8")
    return {"sheet_dir": str(out_dir), "clip": clip, "direction": dname, "frames": len(labels), "cell_size": [atlas.W, atlas.H],
            "fps": fps, "loop": meta["loop"], "pivot_norm": meta["pivot_norm"], "edge_touch_frames": edge,
            "gif": str(out_dir / "animation.gif") if gif and frames else None, "available_directions": names}


def import_rig_clips(render_dir: Path, out_root: Path, *, directions: list[str] | None = None,
                     clips: list[str] | None = None) -> dict[str, Any]:
    """Import every clip x direction of a render dir into <out_root>/<clip>/<dir>/ sheet dirs."""
    res = []
    for p in sorted(x for x in render_dir.glob("*.json") if _is_clip_json(x)):
        m = json.loads(p.read_text(encoding="utf-8"))
        cname = m.get("clip", p.stem)
        if clips and cname not in clips:
            continue
        for d in m["dirs"]:
            if directions and d["name"] not in directions:
                continue
            r = import_rig_clip(p, out_root / slugify(cname) / d["name"], direction=d["name"], gif=False)
            res.append({"clip": cname, "direction": d["name"], "sheet_dir": r["sheet_dir"], "frames": r["frames"]})
    return {"imported": res}


# ------------------------------------------------------------------ planning
VIEW_PRESETS = {
    "platformer": {"view": "side", "dirs": 1, "size": "128", "note": "Side-on, faces right (flip in engine for left)."},
    "beat_em_up": {"view": "side", "dirs": 1, "size": "160", "note": "Side-on; add an attack clip and a hurt clip."},
    "rpg_topdown": {"view": "iso", "dirs": 8, "elev": 30, "mirror": True, "size": "128",
                    "note": "8 directions; mirror renders 5 and flips 3 (37% less work)."},
    "iso": {"view": "iso", "dirs": 8, "elev": 30, "mirror": True, "size": "128", "note": "Isometric 8-way."},
    "fighting": {"view": "side", "dirs": 1, "size": "192", "note": "Large cells; render to the largest pose extent."},
    "visual_novel": {"view": "front", "dirs": 1, "size": "256", "note": "Front view; use style cel/toon-pop for a 2D look."},
}
GAME_ALIASES = {"rpg": "rpg_topdown", "rpg_top_down": "rpg_topdown", "top_down": "rpg_topdown", "topdown": "rpg_topdown",
                "isometric": "iso", "side_scroller": "platformer", "sidescroller": "platformer", "metroidvania": "platformer",
                "brawler": "beat_em_up", "fighter": "fighting", "vn": "visual_novel", "dialogue": "visual_novel"}
STYLE_HINTS = {"smooth": "3D shaded", "realistic": "3D realistic", "cel": "2D cel shaded", "toon-pop": "2D poppy",
               "pixel": "pixel art (add pixel=3-4, hard_alpha)", "comic": "comic halftone"}
CLIP_GUESS = {"idle": ["Idle"], "walk": ["Walking"], "run": ["Running"], "attack": ["Attack"], "jump": ["Jump"],
              "death": ["Dead"], "hurt": ["Hit", "Damage"]}


def plan_rig_render(game_type: str, *, style: str = "smooth", actions: list[str] | None = None,
                    available_clips: list[str] | None = None) -> dict[str, Any]:
    key = re.sub(r"[\s-]+", "_", game_type.strip().lower())
    key = GAME_ALIASES.get(key, key)
    if key not in VIEW_PRESETS:
        raise ValueError(f"unknown game_type '{game_type}'. Choose: {', '.join(VIEW_PRESETS)}")
    preset = {k: v for k, v in VIEW_PRESETS[key].items() if k != "note"}
    opts = dict(preset)
    opts["style"] = style
    if style == "pixel":
        opts.update({"pixel": 3, "hard_alpha": True, "size": "96"})
    chosen: list[str] = []
    missing: list[str] = []
    for act in (actions or ["idle", "walk", "run"]):
        cands = CLIP_GUESS.get(act.lower(), [act])
        hit = None
        if available_clips:
            low = {c.lower(): c for c in available_clips}
            for c in cands + [act]:
                if c.lower() in low:
                    hit = low[c.lower()]
                    break
            if hit is None:
                hit = next((c for c in available_clips if act.lower() in c.lower()), None)
        else:
            hit = cands[0]
        (chosen if hit else missing).append(hit or act)
    return {"render_options": opts, "clips": chosen, "missing_actions": missing, "note": VIEW_PRESETS[key]["note"],
            "style_hint": STYLE_HINTS.get(style, style),
            "next": "render_rig_sprites(glb, out_dir, clips=clips, **render_options) then import_rig_clips -> qc_sprite_sheet -> assemble_atlas"}


# ------------------------------------------------------------------ scene video
def make_scene_video(scene: dict[str, Any], out: Path, resolve: Callable[[str], Path]) -> dict[str, Any]:
    """Render a sprite2video scene. Every file the scene references is resolved through `resolve` (workspace-confined)."""
    sc = json.loads(json.dumps(scene))
    for k in ("bg", "font"):
        if sc.get(k):
            sc[k] = str(resolve(sc[k]))
    if isinstance(sc.get("bgm"), dict) and sc["bgm"].get("file"):
        sc["bgm"]["file"] = str(resolve(sc["bgm"]["file"]))
    elif isinstance(sc.get("bgm"), str):
        sc["bgm"] = str(resolve(sc["bgm"]))
    for s in sc.get("sfx", []) or []:
        s["file"] = str(resolve(s["file"]))
    for a in sc.get("actors", []) or []:
        a["json"] = str(resolve(a["json"]))
    if not sc.get("actors"):
        raise ValueError("scene needs at least one actor: {json, dir, scale, start:[x,y]}")
    out.parent.mkdir(parents=True, exist_ok=True)
    scene_file = out.with_suffix(".scene.json")
    scene_file.write_text(json.dumps(sc, indent=2), encoding="utf-8")
    _, log = _run_captured(lambda: _s2v().main(["--scene", str(scene_file), "--out", str(out)]))
    if not out.exists():
        raise RuntimeError("scene video was not produced (is ffmpeg installed?). Output tail:\n" + log[-800:])
    return {"video": str(out), "scene_file": str(scene_file), "bytes": out.stat().st_size, "log_tail": log[-300:]}
