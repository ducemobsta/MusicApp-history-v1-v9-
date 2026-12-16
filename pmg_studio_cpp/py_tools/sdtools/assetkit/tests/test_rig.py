import json
import os
import struct
from pathlib import Path

import pytest
from PIL import Image, ImageDraw

from sdtools.assetkit import Toolbox, rigtools


def _glb(path: Path, j: dict) -> Path:
    body = json.dumps(j).encode()
    body += b" " * (-len(body) % 4)
    path.write_bytes(b"glTF" + struct.pack("<II", 2, 12 + 8 + len(body)) + struct.pack("<II", len(body), 0x4E4F534A) + body)
    return path


def test_list_rig_clips_synthetic(tmp_path):
    _glb(tmp_path / "bare.glb", {"asset": {"version": "2.0"}, "meshes": [{}], "nodes": [{"name": "m"}]})
    _glb(tmp_path / "rigged.glb", {"asset": {"version": "2.0"}, "meshes": [{}], "skins": [{"joints": [0, 1]}],
                                   "nodes": [{"name": "mixamorig:Hips"}, {"name": "mixamorig:Spine"}],
                                   "animations": [{"name": "Walking", "channels": [1, 2]}, {"channels": []}]})
    tb = Toolbox(tmp_path)
    bare = tb.call("list_rig_clips", {"glb": "bare.glb"})["result"]
    assert bare["needs_rigging"] and bare["next"] == "rig_character"
    r = tb.call("list_rig_clips", {"glb": "rigged.glb"})["result"]
    assert r["has_skin"] and r["mixamo_names"] and r["clip_names"] == ["Walking", "anim_1"] and r["next"] == "render_rig_sprites"
    assert tb.call("list_rig_clips", {"glb": "../x.glb"})["error"]["type"] == "forbidden_path"


def test_plan_rig_render():
    p = rigtools.plan_rig_render("RPG top-down", actions=["idle", "walk", "attack"], available_clips=["Walking", "Idle"])
    assert p["render_options"]["dirs"] == 8 and p["render_options"]["mirror"]
    assert p["clips"] == ["Idle", "Walking"] and p["missing_actions"] == ["attack"]
    assert all(isinstance(v, (str, int, float, bool)) for v in p["render_options"].values())
    with pytest.raises(ValueError):
        rigtools.plan_rig_render("racing")


def _synthetic_clip(d: Path, *, trimmed=False, flip=False):
    """Hand-built rig2sprites clip JSON (format 2): 3 frames, one direction (+ optional mirrored direction)."""
    W = H = 32
    sheet = Image.new("RGBA", (W * 3, H), (0, 0, 0, 0))
    for i in range(3):
        dr = ImageDraw.Draw(sheet)
        dr.rectangle((i * W + 8, 6, i * W + 12 + i * 3, 29), fill=(200, 50 + i * 40, 50, 255))   # asymmetric -> flip is detectable
    sheet.save(d / "c.png")
    cells = [[0, i * W, 0] for i in range(3)]
    dirs = [{"name": "E", "yaw": 90.0, "cells": cells}]
    if flip:
        dirs.append({"name": "W", "yaw": 270.0, "cells": cells, "flip_x": True})
    meta = {"clip": "Walk", "fps": 10.0, "loop": True, "frames": 3, "frame_size": [W, H], "format": 2, "image_format": "rgba8",
            "trimmed": trimmed, "files": {"all": ["c.png"]}, "page_sizes": {"all": [[W * 3, H]]}, "dirs": dirs,
            "ground_pivot": [16.0, 29], "camera": {"view": "side"}}
    (d / "Walk.json").write_text(json.dumps(meta))


def test_import_rig_clip_bridges_to_qc_and_atlas(tmp_path):
    _synthetic_clip(tmp_path, flip=True)
    tb = Toolbox(tmp_path)
    r = tb.call("import_rig_clip", {"clip_json": "Walk.json", "output_dir": "sheets/e", "direction": "E"})
    assert r["ok"], r
    assert r["result"]["frames"] == 3 and r["result"]["fps"] == 10.0 and r["result"]["pivot_norm"] == [0.5, 29 / 32]
    meta = json.loads((tmp_path / "sheets/e/pipeline-meta.json").read_text())
    assert meta["frame_labels"] == ["walk-e-1", "walk-e-2", "walk-e-3"] and meta["rig_clip"]
    assert (tmp_path / "sheets/e/animation.gif").exists()
    # mirrored direction really is mirrored
    tb.call("import_rig_clip", {"clip_json": "Walk.json", "output_dir": "sheets/w", "direction": "W"})
    a = Image.open(tmp_path / "sheets/e/walk-e-1.png"); b = Image.open(tmp_path / "sheets/w/walk-w-1.png")
    assert b.transpose(Image.Transpose.FLIP_LEFT_RIGHT).tobytes() == a.tobytes()
    assert tb.call("import_rig_clip", {"clip_json": "Walk.json", "output_dir": "z", "direction": "N"})["error"]["type"] == "invalid_input"
    # downstream gamekit tools accept the dir untouched
    q = tb.call("qc_sprite_sheet", {"sheet_dir": "sheets/e", "cyclic": False})
    assert q["ok"], q
    assert tb.call("make_contact_sheet", {"sheet_dir": "sheets/e", "output": "c.png"})["ok"]
    at = tb.call("assemble_atlas", {"actions": [{"name": "walk", "sheet_dir": "sheets/e", "fps": 10}], "output_dir": "atlas", "name": "hero"})
    assert at["ok"], at
    doc = json.loads((tmp_path / "atlas/hero.json").read_text())
    assert abs(doc["frames"]["walk-1"]["pivot"]["y"] - 29 / 32) < 1e-3          # rig ground pivot survives packing
    assert doc["animations"]["walk"]["fps"] == 10


def test_import_all_directions(tmp_path):
    _synthetic_clip(tmp_path, flip=True)
    tb = Toolbox(tmp_path)
    r = tb.call("import_rig_clip", {"render_dir": ".", "output_dir": "all"})["result"]
    assert {(i["clip"], i["direction"]) for i in r["imported"]} == {("Walk", "E"), ("Walk", "W")}
    assert (tmp_path / "all/walk/W/pipeline-meta.json").exists()


def test_render_rejects_unknown_option(tmp_path):
    _glb(tmp_path / "a.glb", {"asset": {"version": "2.0"}})
    tb = Toolbox(tmp_path)
    assert tb.call("render_rig_sprites", {"glb": "a.glb", "output_dir": "o", "bogus": 1})["error"]["type"] == "invalid_input"


def test_scene_video_confines_referenced_files(tmp_path):
    _synthetic_clip(tmp_path)
    tb = Toolbox(tmp_path)
    scene = {"bg": "/etc/hostname", "actors": [{"json": "Walk.json", "dir": "E", "scale": 1, "start": [0.5, 0.8]}]}
    assert tb.call("make_scene_video", {"scene": scene, "output": "s.mp4"})["error"]["type"] == "forbidden_path"
    scene = {"actors": [{"json": "../Walk.json", "dir": "E", "scale": 1, "start": [0.5, 0.8]}]}
    assert tb.call("make_scene_video", {"scene": scene, "output": "s.mp4"})["error"]["type"] == "forbidden_path"


# ---- real-model tests: set GAMEKIT_TEST_GLBS to a folder holding rigged Mixamo .glb files (skipped otherwise)
GLBS = sorted(Path(os.environ.get("GAMEKIT_TEST_GLBS", "/nonexistent")).glob("*.glb"))


@pytest.mark.skipif(not GLBS, reason="set GAMEKIT_TEST_GLBS to a folder with rigged .glb files")
@pytest.mark.parametrize("glb", GLBS[:2], ids=lambda p: p.stem[:20])
def test_real_model_render_import_qc_atlas(tmp_path, glb):
    (tmp_path / "m.glb").write_bytes(glb.read_bytes())
    tb = Toolbox(tmp_path)
    info = tb.call("list_rig_clips", {"glb": "m.glb"})["result"]
    assert info["has_skin"]
    plan = tb.call("plan_rig_render", {"game_type": "platformer", "actions": ["walk", "run"], "available_clips": info["clip_names"]})["result"]
    r = tb.call("render_rig_sprites", {"glb": "m.glb", "output_dir": "r", "clips": plan["clips"], **plan["render_options"]})
    assert r["ok"], r
    assert tb.call("import_rig_clip", {"render_dir": "r", "output_dir": "s"})["ok"]
    acts = []
    for c in plan["clips"]:
        sd = f"s/{c.lower()}/E"
        q = tb.call("qc_sprite_sheet", {"sheet_dir": sd})["result"]
        assert q["passed"], q
        acts.append({"name": c.lower(), "sheet_dir": sd, "fps": 12})
    assert tb.call("assemble_atlas", {"actions": acts, "output_dir": "a", "name": "hero"})["ok"]


@pytest.mark.skipif(not GLBS, reason="set GAMEKIT_TEST_GLBS to a folder with rigged .glb files")
def test_real_model_rerig_iso_trim_mirror_and_video(tmp_path):
    (tmp_path / "m.glb").write_bytes(GLBS[0].read_bytes())
    tb = Toolbox(tmp_path)
    assert tb.call("rig_character", {"src": "m.glb", "dst": "rr.glb", "clips": ["Walking"]})["ok"]
    r = tb.call("render_rig_sprites", {"glb": "rr.glb", "output_dir": "iso", "clips": ["Walking"], "view": "iso", "dirs": 8, "mirror": True,
                                       "trim": True, "size": "64"})
    assert r["ok"], r
    assert len(r["result"]["clips"][0]["directions"]) == 8
    assert tb.call("import_rig_clip", {"clip_json": "iso/Walking.json", "output_dir": "se", "direction": "SE"})["ok"]
    assert tb.call("qc_sprite_sheet", {"sheet_dir": "se"})["result"]["passed"]
    import shutil
    if shutil.which("ffmpeg"):
        v = tb.call("make_scene_video", {"scene": {"size": "256x192", "fps": 8, "duration": 1, "actors": [
            {"json": "iso/Walking.json", "dir": "SE", "scale": 1.0, "start": [0.3, 0.8], "end": [0.7, 0.8]}]}, "output": "v.mp4"})
        assert v["ok"] and (tmp_path / "v.mp4").stat().st_size > 1000
