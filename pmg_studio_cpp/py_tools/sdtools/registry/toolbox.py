"""The toolbox: the Python tools behind the game's assets, callable by the app and by the studio's models.

Every analysis and edit tool written for this project -- reading GLBs, cutting the gunsmith's parts, building and
checking maps, importing, rigging and posing characters, the first-person hands and their gestures, the map maker's
folder -- listed in one place with what each is for, so a model deciding how to change something ("the hands
should hold the gun differently", "a monster with four arms instead of a zombie") can find the tool, read its
usage and run it.

    studio toolbox list [--area glb|gunsmith|maps|characters|hands|creatures|mapmaker|audio|engine]
    studio toolbox help ID              # the tool's own documentation and its --help
    studio toolbox run ID [ARGS...]     # run it (its own interpreter, a time limit, output kept)
    studio toolbox find WORDS           # the tools whose descriptions share the most words

Where the tools come from: the studio itself (studio/*.py), the engine's tools (engine/tools in the kit,
native/sd_engine/tools in the repository) and the repository's tools/ (gun sheets, MapForge). Tools that build
the shipped game from its source art (build_*) need the repository on the phone (config "repo", SD_REPO, or
~/ShatteredDreams/engine_project): the toolbox runs them from there; the others take files you name.

A run is `python3 -E -s TOOL ARGS` with the tool's folder first on the path, in <home>/toolbox/runs/<id>-<time>/
(its working folder: relative outputs land there), stdin closed, 30 minutes at most; stdout and stderr are kept
there as out.txt / err.txt and the last lines come back. Arguments are passed as a list, never through a shell.
"""
from __future__ import annotations

import ast
import shutil
import json
import os
import pathlib
import re
import subprocess
import sys
import time

AREAS = {
    "glb": "read, convert and preview 3D files",
    "gunsmith": "the gun sheets, parts, attachments and first-person guns",
    "maps": "map specs, level building, checks and placement",
    "mapmaker": "MapForge: its assets folder, your own models in it",
    "characters": "bodies, rigs, skins and the universal skeleton",
    "hands": "first-person arms and hands: rigs, poses, gestures, viewmodels",
    "creatures": "zombies, bosses and monsters",
    "audio": "sound and music checks",
    "generators": "offline generators: decals, pictures, effects; and the checks on what a vision model learns from",
    "engine": "everything else the engine's tools do",
}

# id -> (area, where, file or module, what it is for in a line, takes files (True) or the repository (False))
CURATED = {
    "glb-inspect": ("glb", "studio", "glb_inspect", "what a GLB is: meshes, textures, skeleton vs the universal rig, "
                    "hands and fingers, clips and which joints they move, a verdict (humanoid / creature / "
                    "first-person arms / prop / map)", True),
    "glb-views": ("glb", "studio", "glb_views", "front / side / top silhouettes of GLBs into one PNG, and a body's "
                  "widths by height (shoulders, waist, head, arm span) for fitting a rig", True),
    "glb-plan": ("glb", "studio", "glb_plan", "a top-down height-shaded plan picture of a GLB diorama", True),
    "meshopt-decode": ("glb", "engine", "meshopt_decode.py", "decode EXT_meshopt_compression GLBs (MapForge, "
                       "Tripo, gltfpack) to plain GLB", True),
    "undraco": ("glb", "engine", "undraco_glb.py", "rewrite a Draco-compressed GLB as a plain GLB", True),
    "glb-to-fmesh": ("glb", "engine", "glb_to_fmesh.py", "convert a GLB into the engine's .fmesh", True),
    "import-prop": ("glb", "engine", "import_prop_glb.py", "a textured static GLB prop -> engine fmesh + atlas", True),
    "import-library": ("glb", "engine", "import_library.py", "scan a folder of GLBs for duplicates, split merged "
                       "sets into one model each, preview a model", True),
    "render-preview": ("glb", "engine", "render_preview.py", "front / side / 3-4 preview of an fmesh, no GPU", True),
    "preview-fmesh": ("glb", "engine", "preview_fmesh.py", "contact sheet of fmesh models and their clips", True),
    "photo-wrap": ("glb", "engine", "photo_wrap_glb.py", "colour an untextured GLB from a reference picture", True),
    "fbx-reader": ("glb", "engine", "fbx_reader.py", "world-space triangles of a binary FBX", True),
    "mesh-to-capture": ("glb", "engine", "mesh_to_capture.py", "a whole-map mesh (STL / GLB) -> an engine capture",
                        True),
    "glb-to-capture": ("maps", "engine", "glb_to_capture.py", "a static Tripo / Meshy scene GLB -> a map capture",
                       True),
    "gun-sheets": ("gunsmith", "repo_tools", "extract_gun_parts.py", "cut gun sheets (many guns and attachments in "
                   "one mesh) into one part per file", True),
    "gunsmith-gauge": ("gunsmith", "cli", "gunsmith gauge", "measure every part: size, face, pieces, which slot its "
                       "shape fits, welded optics", True),
    "build-glb-gun": ("gunsmith", "engine", "build_glb_gun.py", "a first-person gun from a GLB + colour reference on "
                      "a donor's posed arms", False),
    "build-meshy-guns": ("gunsmith", "engine", "build_meshy_guns.py", "the Meshy gun roster -> first-person guns",
                         False),
    "build-attachments": ("gunsmith", "engine", "build_attachments.py", "the attachment inventory from the packs",
                          False),
    "fit-weapon-socket": ("gunsmith", "engine", "fit_weapon_socket.py", "put each body's weapon socket on its palm",
                          True),
    "preview-viewmodel": ("gunsmith", "engine", "preview_viewmodel.py", "contact sheet of every first-person weapon "
                          "as the engine frames it", False),
    "build-glb-melee": ("gunsmith", "engine", "build_glb_melee.py", "a melee viewmodel from a GLB weapon", False),
    "mapspec": ("maps", "engine", "mapspec.py", "the MapSpec format and its validator", True),
    "build-map": ("maps", "engine", "build_map_from_spec.py", "MapSpec -> engine level", True),
    # delta 205: the resolver the map builder asks which mesh a style's machines are built from. The engine
    # template names none on purpose (a game's machines are that game's art), so it answers "none" and the
    # builder leaves the engine's own defaults in place rather than failing the map.
    "machine-styles": ("maps", "engine", "machine_styles.py",
                       "which mesh a map's perk machines, Pack-a-Punch and box are built from", False),
    "plot-level": ("maps", "engine", "plot_level.py", "top-down debug plot of a built level", True),
    "stage-minimap": ("maps", "engine", "stage_minimap.py", "a level as a top-down SVG minimap", True),
    "check-levels": ("maps", "engine", "check_levels.py", "points buried inside geometry", True),
    "check-reachability": ("maps", "engine", "check_reachability.py", "flood-fill a level the way the player moves",
                           True),
    # delta 203: rewritten as check_openings.py -- it measures a gap against what has to go through it
    # (a biped, a kart, a truck, a crowd, a ball), not against one door width, so it serves every genre.
    "check-openings": ("maps", "engine", "check_openings.py",
                       "every gap admits what must pass it (--agent biped/kart/car/truck/crowd/ball)", True),
    "suggest-cuts": ("maps", "engine", "suggest_cuts.py", "doorway cuts for zones a zombie cannot reach", True),
    "place-barricades": ("maps", "engine", "place_barricades.py", "give a level barricades", True),
    "place-mystery-box": ("maps", "engine", "place_mystery_box.py", "the mystery box's spots", True),
    "place-exfil": ("maps", "engine", "place_exfil.py", "an extraction point", True),
    "prop-colliders": ("maps", "engine", "prop_colliders.py", "axis-aligned collider boxes per prop", True),
    "split-mapforge": ("mapmaker", "repo_tools", "split_mapforge.py", "take MapForge's packs and sky pictures out of "
                       "its page into the studio's folder (the map maker's crash fix)", True),
    "mapforge-models": ("mapmaker", "cli", "models", "your Meshy / Tripo models, compressed into the map maker "
                        "(studio models add / take / list / remove)", True),
    "import-body": ("characters", "engine", "import_body_glb.py", "a textured body GLB (Ortho Shell, Meshy biped) "
                    "-> an engine character", True),
    "rig-from-points": ("characters", "engine", "rig_from_points.py", "skin a body to the universal skeleton from "
                        "placed joint points", True),
    "auto-rig": ("characters", "engine", "auto_rig.py", "place the universal joints on any GLB (its own skeleton, "
                 "else its shape) for import_body_glb.py --rig and the Rig fix-up page", True),
    "add-fingers": ("characters", "engine", "add_fingers.py", "finger joints on universal-rig bodies (mitten / split)",
                    True),
    "universal-rig": ("characters", "engine", "universal_rig.py", "convert characters to the 22-joint universal rig",
                      True),
    "check-rigs": ("characters", "engine", "check_rigs.py", "audit rigged characters for skinning defects", False),
    "fix-limb-islands": ("characters", "engine", "fix_limb_islands.py", "rejoin a limb segment to its parent", True),
    "palette-swap": ("characters", "engine", "palette_swap.py", "recolour skins, the skins library", True),
    "project-sheet": ("characters", "engine", "project_sheet.py", "texture an untextured body from a turnaround "
                      "sheet", True),
    "preview-pose": ("characters", "engine", "preview_pose.py", "universal-rig models in clip poses", True),
    "anim-eval": ("characters", "engine", "anim_eval.py", "evaluate the universal rig's clips (the engine's "
                  "animation in Python)", True),
    "build-clipsets": ("characters", "engine", "build_clipsets.py", "every animation the universal rig plays",
                       False),
    "pov-rig-arms": ("hands", "engine", "pov_rig_arms.py", "first-person arms from a rigged arms GLB, posed onto "
                     "every gun", False),
    "pov-gestures": ("hands", "engine", "build_pov_gestures.py", "first-person gestures (the emote wheel) on the "
                     "open-hand rig", False),
    "pov-gesture-poses": ("hands", "engine", "pov_gesture_poses.py", "the pose solver for the gesture rig", True),
    "preview-pov-gestures": ("hands", "engine", "preview_pov_gestures.py", "eye-view contact sheet of a skinned "
                             "first-person rig", True),
    "traversal-hands": ("hands", "engine", "build_traversal_hands.py", "the universal traversal hands", False),
    "mw2-viewmodels": ("hands", "engine", "build_mw2_viewmodels.py", "skinned first-person arms from clips", False),
    "melee-rig-arms": ("hands", "engine", "build_melee_rig_arms.py", "the melee rack on the rigged POV arms", False),
    "operator-anims": ("hands", "engine", "prepare_operator_anims.py", "an operator hands animation pack -> "
                       "viewmodel frames", True),
    # delta 203: `user-creatures` and `zombie-variants` are gone, and on purpose. The first rebuilt four named
    # creatures of the old game from its own source_art/; the second baked that game's zombie, elite and boss
    # variants out of React-Three-Fiber scenes -- the box-built bodies studio/game/models/model_policy.py exists
    # to stop the studio ever choosing. What both were reaching for is a cast from one body, which is
    # genre-neutral: zombie tiers, a bestiary, a racing team in its colours, a sports squad, a crowd.
    "build-variants": ("creatures", "engine", "build_variants.py",
                       "a family of characters from one pool body: tiers, sizes and colours, deterministic",
                       True),
    "r3f-character": ("creatures", "engine", "r3f_character.py", "a primitive-built R3F character -> engine", True),
    "enemy-sprites": ("creatures", "engine", "prepare_enemy_sprites.py", "a turnaround sheet -> billboard frames",
                      True),
    "fingering-agent": ("audio", "cli", "idioms", "how each instrument is played (range, chords a hand or string "
                        "reaches, agility per note value at a tempo, breath, ornaments); --check a produced song for "
                        "unplayable parts", True),
    "piano-piece": ("audio", "cli", "piano", "a solo piano piece for two hands: sonata, fugue (real or tonal "
                    "answer), serial or atonal; quartal / bitonal harmony; dynamics, articulation, pedalling, "
                    "rubato, tempo terms, a stretch-tuned piano", True),
    "sfx": ("audio", "cli", "sfx", "game sounds synthesised (guns by class, suppressed or not; explosions, "
            "footsteps by surface, impacts, reloads, UI, pickups, creatures, ambiences), matched to a recording, "
            "or a game's whole kit", True),
    "render-qa": ("audio", "studio", "qa", "a finished render listened to: the voice on its notes (YIN), sung notes "
                  "clashing with the band (chroma), the balance against your reference songs, drum timing", True),
    "gun-range": ("weapons", "cli", "gunsmith range", "the guns the shooting range can fire, as the engine plays "
                  "them; `gunsmith tune` writes a range tuning back, checked against the engine's bounds", True),
    "drum-engine": ("audio", "studio", "drum_engine", "programmed drums for trap, modern trap, drill, phonk and the "
                    "R&B eras: rolls (1/32, 1/16T, 1/32T), ghosts, fills, stops, by complexity", True),
    "voice-from-song": ("audio", "studio", "voice_from_song", "measure a sung a-cappella track's voices (pitch "
                        "range, vibrato, breath, brightness) into the vocal synth's voice file", True),
    "check-audio": ("audio", "engine", "check_audio.py", "audio.json against what is on disk", False),
    "check-cue-coverage": ("audio", "engine", "check_cue_coverage.py", "every cue the code plays exists", False),
    "decal-forge": ("generators", "cli", "decal", "87 decal types (signs, graffiti, blood, damage, grime, markings, "
                    "emblems, HUD) as SVG / PNG / PBR maps, themed packs, and decal models placed in the map maker", True),
    "image-forge": ("generators", "cli", "image", "pictures from words, offline: realistic characters (depth / normal / "
                    "mask passes), four-view turnarounds for the character maker, 8-direction sprite sheets, "
                    "landscapes, tileable PBR materials", True),
    "fx-lab": ("generators", "cli", "fx", "38 effects (fire, smoke, explosions, muzzle flashes, tracers, lightning, "
               "beams, auras, blood) or one from words; baked into seamless flipbooks and saved into a game", True),
    "fx-place": ("generators", "cli", "fx place", "put a saved effect on a map: a looping torch or steam vent, or a "
                 "one-shot spark shower every few seconds, at a spot in a level", True),
    "fx-gun": ("gunsmith", "cli", "fx gun", "a gun's own muzzle flash, impact and explosion effects from the game's "
               "saved effects", True),
    "gun-armory": ("gunsmith", "cli", "gunsmith armory-build", "a whole weapon from the socket armory with attachments "
                   "on its sockets (muzzle, top_rail, underbarrel, mag_well, stock), seeded, by theme; "
                   "`gunsmith armory-install` installs the gun_armory zip, `gunsmith armory-list` lists it", True),
    "gun-forge": ("gunsmith", "cli", "gunsmith forge-import", "the Gun forge page's exports (GLB + recipe) from the "
                  "studio inbox filed as gunsmith guns: library tag gun, on the shooting range", True),
    "own-models": ("gunsmith", "cli", "gunsmith own", "the game's guns rebuilt from the socket armory and drawn "
                   "from their own view models in the studio's arms, its enemies in bodies of its own (--project)",
                   True),
    "armory-watertight": ("gunsmith", "cli", "gunsmith armory-check", "every GLB of the installed armory checked "
                          "watertight (closed, consistently wound, facing out); --fix closes the open ones", True),
    "budget": ("engine", "cli", "budget", "what a game cost to make: model tokens in / out, model and run seconds and "
               "the files each department made, the project total (an equivalent price with --price-in/--price-out) "
               "and what still needs refining", True),
    "fps-map": ("maps", "cli", "fps-map", "a mil-sim map from fpskit (killhouse, duel, cqb, warehouse, arena, town: "
                "team spawns, objectives, doors) or a campaign level (campkit: rooms, colour-key doors, an exit), "
                "with the match rules it plays (tdm, domination, koth, conquest, duel, elimination, campaign)", True),
    "horror-map": ("maps", "cli", "horror-map", "a survival-horror map: dark rooms, a torch, few bullets, herbs, "
                   "notes, save points, locked doors and keys, creatures that wake to sight or noise", True),
    "world-map": ("maps", "cli", "world-map", "an open world: a town (or a map of the game) whose townsfolk live "
                  "their day (needs, schedules, reactions) while gangs and police fight; wanted stars on a crime",
                  True),
    "stage": ("maps", "cli", "stage", "a stage from a picture (img2world): an isometric diorama / city-block picture "
              "in the studio inbox made a map of the game -- img2world's buildings, walls and props as models over "
              "hidden collision -- played as a match (tdm, domination, koth, conquest, elimination, duel) or zombies",
              True),
    "map-elites": ("maps", "cli", "map-elites", "an arena generated by MAP-Elites (an archive of layouts evolved for "
                   "sightlines, cover and height tiers), the best of a style the engine can walk saved as a map of "
                   "the game and as a map-maker project", True),
    "gun-skins": ("gunsmith", "cli", "gunsmith skin", "a camo pattern or any decal as a gunsmith gun's skin (parts "
                  "without UVs get them)", True),
    "model-import": ("glb", "cli", "models import", "a Meshy / Tripo / Sketchfab GLB into a game: one baked texture, cut "
                     "to a triangle budget, scaled to a real height, with far copies (LODs) for the render budget", True),
    "model-lods": ("glb", "cli", "models lods", "far copies (LODs, ~35% and ~12% of the triangles, one shared texture) for "
                   "every model of a game, listed in data/lods.json for the engine's render budget", True),
    "gametok-train": ("generators", "cli", "vision train", "train the sprite / voxel tokenizer and its generator on the "
                      "game's assets once; `vision finetune` later teaches it what the app made since", False),
    "forge-gen": ("generators", "cli", "forge-gen", "original stand-in assets made on the phone when the pool has none: "
                  "surfaces, decals, skies, buildings, props, vehicles and rigged characters; `need` looks in the pool "
                  "first; `fill` gives a game's missing art stand-ins", True),
    "advise": ("engine", "cli", "advise", "the studio advisor (delta 122): quick multiple-choice decisions for game "
               "building (a Forge job's verdict and which step to redo, where a missing asset should come from, which "
               "genre template fits an idea) from the Jev decision model when it has learnt them, from rules until "
               "then; every decision logged, confirmations become Jev's training corpus", True),
    "forge-pipe": ("generators", "cli", "forge-pipe", "the Forge pipelines (delta 120): Character Forge (procedural, "
                   "the blank bodies with skin layers and your clothing, a GLB, GameTok voxels) and World & Stage Forge "
                   "(props, buildings, vehicles, STRATA 2D stages) as cached, resumable jobs; genre art for every "
                   "genre; publish keeps versions", True),
    "gametok3d": ("generators", "cli", "vision train3d", "GameTok 3D on your licensed GLBs: voxels, point clouds and six "
                  "views (vision represent), the vision model's categories (vision label), then a phone-safe stop / "
                  "resume fine-tune of the 3D prior (and the tokenizer when it is worth it) into a new version", False),
    "vision-check": ("generators", "cli", "vision", "a picture / voxel dataset checked before a vision model learns "
                     "from it (broken, blank, near-duplicate, unbalanced); characters against the base model; the "
                     "gametok tokenizer", True),
    "sd-make": ("generators", "cli", "sd make", "Stable Diffusion 1.5 pictures from words on the phone (or queued for "
                "Colab): backgrounds, loading screens, skies, top-down map pictures, tileable surfaces, portraits", True),
    "sd-edit": ("characters", "cli", "sd edit", "a character view redrawn from what was drawn on it: touch-up, repaint "
                "a masked part, lines steering a new picture (ControlNet lineart), or a new look in the same outline "
                "(ControlNet canny)", True),
    "sd-use": ("generators", "cli", "sd use", "a Stable Diffusion picture into a game: a map's loading screen, the sky "
               "behind a map, a surface material, an operator's portrait, artwork", True),
}
MAX_ARGS = 64
TIMEOUT_S = 1800


class ToolboxError(RuntimeError):
    pass


def _here() -> pathlib.Path:
    """The studio's own folder (SD_STUDIO_DIR/studio, sdtools/studio_link.py): its modules sit in folders below it."""
    from sdtools import studio_link
    return studio_link.studio_dir()


def _studio_module(name: str) -> pathlib.Path:
    """A studio module by its file name, wherever its folder keeps it; a module still at the top resolves too."""
    root = _here()
    found = sorted(p for p in root.rglob(f"{name}.py") if p.parent != root and "__pycache__" not in p.parts)
    return found[0] if found else root / f"{name}.py"


def _studio_module_name(p: pathlib.Path) -> str | None:
    """The dotted name ('studio.music.compose.composer') of a studio module's file, or None for any other tool."""
    try:
        rel = pathlib.Path(p).resolve().relative_to(_here())
    except (ValueError, OSError):
        return None
    return ".".join(("studio",) + rel.with_suffix("").parts) if rel.suffix == ".py" else None


def repo_dir(cfg: dict | None = None) -> pathlib.Path | None:
    for c in ((cfg or {}).get("repo"), os.environ.get("SD_REPO"),
              str(pathlib.Path.home() / "AeMaker" / "ShatteredDreams-engine_project"), str(_here().parent)):
        if c and (pathlib.Path(c) / "native" / "sd_engine" / "tools").is_dir():
            return pathlib.Path(c)
    return None


def engine_tools(cfg: dict | None = None, need_repo: bool = False) -> pathlib.Path | None:
    r = repo_dir(cfg)
    if r is not None:
        return r / "native" / "sd_engine" / "tools"
    if need_repo:
        return None
    for d in ((cfg or {}).get("engine_dir"), str(_here().parent / "engine")):
        if d and (pathlib.Path(d) / "tools").is_dir():
            return pathlib.Path(d) / "tools"
    return None


def repo_tools(cfg: dict | None = None) -> pathlib.Path | None:
    for d in ([repo_dir(cfg) / "tools"] if repo_dir(cfg) else []) + [_here().parent / "toolbox"]:
        if d.is_dir():
            return d
    return None


def _doc(path: pathlib.Path) -> str:
    try:
        return ast.get_docstring(ast.parse(path.read_text(encoding="utf-8"))) or ""
    except (OSError, SyntaxError, ValueError):
        return ""


# ----------------------------------------------------------------------------------------------- your own tools
def user_dir(cfg: dict | None = None) -> pathlib.Path:
    """<home>/toolbox/user: the Python tools you added (studio toolbox add FILE.py)."""
    home = (cfg or {}).get("home") or os.environ.get("SD_STUDIO_HOME") or str(pathlib.Path.home() / "ShatteredDreamsStudio")
    return pathlib.Path(home) / "toolbox" / "user"


def user_tools(cfg: dict | None = None) -> dict:
    try:
        return json.loads((user_dir(cfg) / "tools.json").read_text()).get("tools") or {}
    except (OSError, ValueError):
        return {}


def add_tool(src, area: str = "", what: str = "", name: str = "", cfg: dict | None = None) -> dict:
    """Add a Python file to the pool: copied into <home>/toolbox/user/, listed with its area and what it is for (its
    docstring's first line when not given), runnable like the others. It must parse as Python; it is run, like every
    tool, as `python3 -E -s FILE ARGS` in its own run folder -- add only files you trust."""
    src = pathlib.Path(src)
    if src.suffix != ".py" or not src.is_file() or src.stat().st_size > 2 << 20:
        raise ToolboxError(f"{src.name}: a .py file under 2 MB")
    text = src.read_text(encoding="utf-8", errors="replace")
    try:
        doc = ast.get_docstring(ast.parse(text)) or ""
    except SyntaxError as e:
        raise ToolboxError(f"{src.name}: not valid Python ({e.msg}, line {e.lineno})") from None
    tid = re.sub(r"[^a-z0-9]+", "-", (name or src.stem).lower()).strip("-")[:40]
    if not tid or tid in CURATED:
        raise ToolboxError(f"{tid or src.stem}: pick another name (--name)")
    area = area if area in AREAS else "engine"
    d = user_dir(cfg)
    d.mkdir(parents=True, exist_ok=True)
    (d / f"{tid.replace('-', '_')}.py").write_text(text, encoding="utf-8")
    reg = user_tools(cfg)
    reg[tid] = {"area": area, "what": (what or (doc.strip().splitlines() or [""])[0])[:200] or src.stem,
                "file": f"{tid.replace('-', '_')}.py"}
    (d / "tools.json").write_text(json.dumps({"tools": reg}, indent=1))
    return {"ok": True, "id": tid, **reg[tid]}


def remove_tool(tid: str, cfg: dict | None = None) -> dict:
    reg = user_tools(cfg)
    if tid not in reg:
        raise ToolboxError(f"{tid} is not one of your tools")
    f = user_dir(cfg) / reg.pop(tid)["file"]
    if f.is_file():
        f.unlink()
    (user_dir(cfg) / "tools.json").write_text(json.dumps({"tools": reg}, indent=1))
    return {"ok": True, "removed": tid}


def path_of(tid: str, cfg: dict | None = None) -> pathlib.Path | None:
    mine = user_tools(cfg).get(tid)
    if mine:
        return user_dir(cfg) / mine["file"]
    area, where, f, _what, files = CURATED.get(tid, (None, None, None, None, True)) if tid in CURATED else \
        ("engine", "engine", tid.replace("-", "_") + ".py", "", False)
    if where == "studio":
        return _studio_module(f)
    if where == "engine":
        d = engine_tools(cfg, need_repo=not files)
        return d / f if d else None
    if where == "repo_tools":
        d = repo_tools(cfg)
        return d / f if d else None
    return None


def catalog(cfg: dict | None = None, area: str = "") -> list:
    """Every tool: the curated ones with their areas, then the rest of the engine's tools ("engine")."""
    rows = []
    for tid, (ar, where, f, what, files) in CURATED.items():
        if area and ar != area:
            continue
        p = path_of(tid, cfg) if where != "cli" else None
        rows.append({"id": tid, "area": ar, "what": what, "takes": "files" if files else "the repository",
                     "how": f"studio {f}" if where == "cli" else f"studio toolbox run {tid}",
                     "here": where == "cli" or bool(p and p.is_file())})
    for tid, t in user_tools(cfg).items():
        if not area or t["area"] == area:
            rows.append({"id": tid, "area": t["area"], "what": t["what"], "takes": "files", "mine": True,
                         "how": f"studio toolbox run {tid}", "here": (user_dir(cfg) / t["file"]).is_file()})
    for doc in _bundles(cfg):                    # your bundles (sdtools/registry/bundles.py)
        for t in doc["tools"]:
            if t.get("duplicate_of") or t.get("legacy") or (area and t["area"] != area):
                continue
            takes = ", ".join(("--" if not q["positional"] else "") + q["name"] for q in t["params"][:8]) or "nothing"
            rows.append({"id": t["id"], "area": t["area"], "what": t["what"], "takes": takes, "bundle": doc["bundle"],
                         "runtime": t["runtime"], "params": t["params"], "how": f"studio toolbox run {t['id']}",
                         "here": (pathlib.Path(doc["root"]) / t["file"]).is_file()})
    if area in ("", "engine"):
        d = engine_tools(cfg)
        known = {c[2] for c in CURATED.values() if c[1] == "engine"}
        for p in sorted(d.glob("*.py")) if d else []:
            if p.name in known or p.name.startswith("_"):
                continue
            first = (_doc(p).strip().splitlines() or [""])[0][:160]
            rows.append({"id": p.stem.replace("_", "-"), "area": "engine", "what": first,
                         "takes": "the repository" if p.name.startswith(("build_", "check_", "soak_")) else "files",
                         "how": f"studio toolbox run {p.stem.replace('_', '-')}", "here": True})
    return rows


def _bundles(cfg: dict | None) -> list:
    from sdtools.registry import bundles as BUNDLES
    home = (cfg or {}).get("_home") or os.environ.get("SD_STUDIO_HOME")
    return BUNDLES.installed(home) if home else []


def _bundle_tool(tid: str, cfg: dict | None):
    for doc in _bundles(cfg):
        for t in doc["tools"]:
            if t["id"] == tid and not t.get("duplicate_of"):
                return doc, t
    return None, None


def find(words: str, cfg: dict | None = None, k: int = 8) -> list:
    q = set(re.findall(r"[a-z]{3,}", words.lower()))
    q |= {w[:-1] for w in q if w.endswith("s")}
    scored = []
    for r in catalog(cfg):
        t = set(re.findall(r"[a-z]{3,}", (r["id"] + " " + r["what"] + " " + r["area"] + " " +
                                          AREAS.get(r["area"], "")).lower()))
        t |= {w[:-1] for w in t if w.endswith("s")}
        s = len(q & t)
        if s:
            scored.append((s, r))
    return [r for _s, r in sorted(scored, key=lambda x: -x[0])[:k]]


def help_of(tid: str, cfg: dict | None = None) -> dict:
    if tid in CURATED and CURATED[tid][1] == "cli":
        return {"id": tid, "doc": f"A studio command: studio {CURATED[tid][2]} --help", "usage": ""}
    p = path_of(tid, cfg)
    if not p or not p.is_file():
        raise ToolboxError(f"no tool {tid!r} here" + ("" if tid in CURATED or p else
                                                      " (studio toolbox list shows them)"))
    usage = ""
    try:
        r = _launch(p, ["--help"], cwd=p.parent, timeout_s=60)
        usage = (r.stdout or r.stderr)[-4000:]
    except (OSError, subprocess.SubprocessError):
        pass
    return {"id": tid, "path": str(p), "doc": _doc(p)[:6000], "usage": usage}


def _launch(p: pathlib.Path, args: list, cwd: pathlib.Path, timeout_s: int):
    mod = _studio_module_name(p)
    if mod:                                   # a studio module: run as one (relative imports)
        boot = (f"import sys,runpy; sys.path.insert(0, {str(_here().parent)!r}); "
                f"runpy.run_module({mod!r}, run_name='__main__')")
        cmd = [sys.executable, "-E", "-s", "-c", boot] + args
        env = dict(os.environ)
    else:
        cmd = [sys.executable, "-E", "-s", str(p)] + args
        env = dict(os.environ, SD_ENGINE_TOOLS=str(p.parent))
    return subprocess.run(cmd, cwd=str(cwd), capture_output=True, text=True, timeout=timeout_s,
                          stdin=subprocess.DEVNULL, env=env)


def run(home, tid: str, args=(), cfg: dict | None = None, timeout_s: int = TIMEOUT_S) -> dict:
    args = [str(a) for a in args]
    if len(args) > MAX_ARGS or any("\0" in a or len(a) > 2000 for a in args):
        raise ToolboxError("too many or too long arguments")
    if tid in CURATED and CURATED[tid][1] == "cli":
        raise ToolboxError(f"{tid} is a studio command: studio {CURATED[tid][2]} ...")
    doc, bt = _bundle_tool(tid, cfg)
    if bt is not None:                            # a script from one of your bundles, by its runtime
        return _run_bundle(home, doc, bt, args, timeout_s)
    p = path_of(tid, cfg)
    if not p or not p.is_file():
        need = tid in CURATED and not CURATED[tid][4]
        raise ToolboxError(f"no tool {tid!r} here" + (": it builds from the repository's source art -- put the "
                                                      "repository on the phone (config \"repo\" or SD_REPO)"
                                                      if need else ""))
    run_dir = pathlib.Path(home) / "toolbox" / "runs" / f"{tid}-{time.strftime('%Y%m%d-%H%M%S')}"
    run_dir.mkdir(parents=True, exist_ok=True)
    # a tool reading its repository-relative data (ROOT = its parent's parent) runs from the repository instead
    cwd = run_dir if CURATED.get(tid, (0, 0, 0, 0, True))[4] or tid in user_tools(cfg) else (_here().parent if _studio_module_name(p) else p.parent.parent)
    t0 = time.time()
    try:
        r = _launch(p, args, cwd=cwd, timeout_s=timeout_s)
        code, out, err = r.returncode, r.stdout, r.stderr
    except subprocess.TimeoutExpired as e:
        code, out, err = -9, (e.stdout or b"").decode("utf-8", "replace") if isinstance(e.stdout, bytes) else \
            (e.stdout or ""), f"stopped after {timeout_s} s"
    (run_dir / "out.txt").write_text(out or "", encoding="utf-8")
    (run_dir / "err.txt").write_text(err or "", encoding="utf-8")
    made = sorted(str(x.relative_to(run_dir)) for x in run_dir.rglob("*") if x.is_file()
                  and x.name not in ("out.txt", "err.txt"))
    json_out = None
    try:
        json_out = json.loads(out) if out and out.lstrip()[:1] in "{[" else None
    except ValueError:
        pass
    return {"ok": code == 0, "id": tid, "exit": code, "seconds": round(time.time() - t0, 1), "dir": str(run_dir),
            "made": made[:200], "out": (out or "")[-6000:], "err": (err or "")[-3000:],
            **({"json": json_out} if json_out is not None else {})}


def _run_bundle(home, doc: dict, t: dict, args: list, timeout_s: int) -> dict:
    root = pathlib.Path(doc["root"]).resolve()
    script = (root / t["file"]).resolve()
    if root not in script.parents or not script.is_file():
        raise ToolboxError(f"{t['id']}: the script is not in its bundle any more")
    exe = {"python": [sys.executable, "-E", "-s"], "node": [shutil.which("node") or "node"],
           "bash": [shutil.which("bash") or "bash"]}[t["runtime"]]
    run_dir = pathlib.Path(home) / "toolbox" / "runs" / f"{t['id'][:60]}-{time.strftime('%Y%m%d-%H%M%S')}"
    run_dir.mkdir(parents=True, exist_ok=True)
    env = {k: v for k, v in os.environ.items() if not re.search(r"TOKEN|SECRET|KEY|PASS|GH_|GITHUB", k, re.I)}
    env["SD_BUNDLE_ROOT"] = str(root)
    t0 = time.time()
    try:
        r = subprocess.run(exe + [str(script)] + args, cwd=str(run_dir), capture_output=True, text=True,
                           timeout=timeout_s, stdin=subprocess.DEVNULL, env=env)
        code, out, err = r.returncode, r.stdout, r.stderr
    except subprocess.TimeoutExpired:
        code, out, err = -9, "", f"stopped after {timeout_s} s"
    except FileNotFoundError as e:
        raise ToolboxError(f"{t['runtime']} is not installed (pkg install {'nodejs' if t['runtime'] == 'node' else t['runtime']}): {e}") from None
    made = sorted(str(x.relative_to(run_dir)) for x in run_dir.rglob("*") if x.is_file())
    return {"ok": code == 0, "id": t["id"], "exit": code, "seconds": round(time.time() - t0, 1), "dir": str(run_dir),
            "made": made[:200], "out": (out or "")[-6000:], "err": (err or "")[-3000:]}


def documents(cfg: dict | None = None) -> list:
    """(text, source) for Studio.rag: the toolbox's catalogue by area, so every department knows the tools."""
    rows = catalog(cfg)
    out = []
    for area, what in AREAS.items():
        sel = [r for r in rows if r["area"] == area]
        if sel:
            out.append((f"# Toolbox: {what}\n" + "\n".join(
                f"- {r['id']}: {r['what']} ({r['how']}; takes {r['takes']})" for r in sel), f"toolbox/{area}"))
    return out
