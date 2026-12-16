import json

import numpy as np
import pytest
from PIL import Image, ImageDraw

from sdtools.assetkit import maps, tiles, video
from sdtools.assetkit.props import extract_prop_pack
from sdtools.assetkit.testing import synth_sheet, synth_video, MAG


def _pack(tmp_path, wide_cell=None):
    img = Image.new("RGB", (3 * 200, 3 * 200), MAG)
    d = ImageDraw.Draw(img)
    for i in range(9):
        r, c = divmod(i, 3)
        x0, y0 = c * 200 + 60, r * 200 + 60
        d.rectangle((x0, y0, x0 + 80, y0 + 80), fill=(100 + i * 10, 80, 40))
    if wide_cell is not None:
        r, c = divmod(wide_cell, 3)
        d.rectangle((c * 200, r * 200 + 80, c * 200 + 199, r * 200 + 120), fill=(90, 90, 90))
    p = tmp_path / "pack.png"
    img.save(p)
    return p


def test_prop_pack_extract(tmp_path):
    res = extract_prop_pack(_pack(tmp_path), 3, 3, tmp_path / "props", labels=["a", "b", "empty"], min_component_area=50)
    assert len(res["accepted"]) == 8 and any(r["status"] == "skipped-label" for r in res["rejected"])
    im = Image.open(tmp_path / "props" / "a" / "prop.png")
    assert im.getchannel("A").getextrema()[0] == 0


def test_prop_pack_rejects_edge_touch(tmp_path):
    with pytest.raises(ValueError, match="touch a cell edge"):
        extract_prop_pack(_pack(tmp_path, wide_cell=4), 3, 3, tmp_path / "p2", reject_edge_touch=True, min_component_area=50,
                          trim_border=0)
    man = json.loads((tmp_path / "p2" / "prop-pack.json").read_text())
    assert man["edge_touch_props"]


def _scene(tmp_path):
    (tmp_path / "assets").mkdir()
    Image.new("RGB", (400, 300), (60, 120, 60)).save(tmp_path / "assets/base.png")
    Image.new("RGB", (400, 300), (70, 130, 70)).save(tmp_path / "assets/ref.png")
    Image.new("RGB", (400, 300), (70, 130, 70)).save(tmp_path / "assets/preview.png")
    prop = Image.new("RGBA", (40, 60), (0, 0, 0, 0))
    ImageDraw.Draw(prop).rectangle((5, 5, 35, 55), fill=(200, 50, 50, 255))
    prop.save(tmp_path / "assets/crate.png")
    for n in ("base", "ref", "crate"):
        (tmp_path / f"assets/{n}.prompt.txt").write_text("p")
    (tmp_path / "plc.json").write_text(json.dumps({"props": [{"id": "crate1", "image": "assets/crate.png", "x": 100, "y": 150}],
                                                   "foreground": [{"id": "fg", "image": "assets/crate.png", "x": 390, "y": 290}]}))
    (tmp_path / "col.json").write_text(json.dumps({"rects": [{"id": "wall", "x": 80, "y": 90, "w": 40, "h": 60}]}))
    (tmp_path / "zones.json").write_text(json.dumps({"zones": [{"id": "grass", "type": "encounter", "rect": [0, 200, 400, 100]}]}))


def _bundle(**over):
    b = {"name": "t", "map_mode": "scene_mode", "base": "assets/base.png", "references": {"dressed_reference": "assets/ref.png"},
         "preview": "assets/preview.png", "placements": "plc.json", "collision": "col.json", "zones": "zones.json",
         "check_points": [{"name": "spawn", "x": 10, "y": 10, "expect": "free"}, {"name": "wall", "x": 90, "y": 100, "expect": "solid"},
                          {"name": "g", "x": 5, "y": 250, "expect": "zone:grass"}]}
    b.update(over)
    return b


def test_compose_preview_and_offmap(tmp_path):
    _scene(tmp_path)
    res = maps.compose_layered_preview(tmp_path / "assets/base.png", tmp_path / "plc.json", tmp_path / "out.png", project_root=tmp_path)
    assert res["count"] == 2 and res["partly_off_map"] == ["fg"]
    assert Image.open(tmp_path / "out.png").size == (400, 300)
    px = Image.open(tmp_path / "out.png").convert("RGB").getpixel((100, 120))
    assert px == (200, 50, 50)


def test_validate_bundle_pass_and_failures(tmp_path):
    _scene(tmp_path)
    ok = maps.validate_map_bundle(_bundle(), project_root=tmp_path)
    assert ok["passed"], ok["issues"]
    (tmp_path / "assets/base.prompt.txt").unlink()
    r = maps.validate_map_bundle(_bundle(), project_root=tmp_path)
    assert any(i["code"] == "missing_prompt" for i in r["issues"])
    (tmp_path / "assets/base.prompt.txt").write_text("p")
    r = maps.validate_map_bundle(_bundle(check_points=[{"x": 90, "y": 100, "expect": "free"}]), project_root=tmp_path)
    assert any(i["code"] == "check_point_failed" for i in r["issues"])
    r = maps.validate_map_bundle(_bundle(reference_objects=list("abcdefghij")), project_root=tmp_path)
    assert any(i["code"] == "too_many_reference_objects" for i in r["issues"])
    Image.new("RGB", (10, 10)).save(tmp_path / "assets/ref.png")
    r = maps.validate_map_bundle(_bundle(), project_root=tmp_path)
    assert any(i["code"] == "size_mismatch" for i in r["issues"])
    assert not maps.validate_map_bundle(_bundle(map_mode="bogus"), project_root=tmp_path)["passed"]


def test_prop_without_alpha_is_error(tmp_path):
    _scene(tmp_path)
    Image.new("RGBA", (40, 60), (200, 50, 50, 255)).save(tmp_path / "assets/crate.png")
    r = maps.validate_map_bundle(_bundle(), project_root=tmp_path)
    assert any(i["code"] == "prop_no_alpha" for i in r["issues"])


def test_side_scroll_rules(tmp_path):
    _scene(tmp_path)
    m = {"name": "s", "map_mode": "side_scroll_mode", "stage_canvas": [400, 300], "preview": "assets/preview.png",
         "references": {"stage_reference": "assets/ref.png"}, "parallax_layers": [
             {"id": "sky", "image": "assets/base.png", "order": 0, "scroll_factor": 0.1},
             {"id": "far", "image": "assets/crate.png", "order": 1}],
         "objects": "plc.json", "collision": "col.json", "scene_hooks": "zones.json"}
    (tmp_path / "assets/base.prompt.txt").write_text("p")
    r = maps.validate_map_bundle(m, project_root=tmp_path)
    codes = {i["code"] for i in r["issues"]}
    assert {"layer_size_mismatch", "layer_missing_scroll_factor", "hooks_missing_player_spawn"} <= codes
    m2 = dict(m, parallax_layers=[], references={})
    codes = {i["code"] for i in maps.validate_map_bundle(m2, project_root=tmp_path)["issues"]}
    assert {"missing_parallax", "missing_stage_reference"} <= codes


# ------------------------------------------------------------------ tiles
def test_tile_seam_check(tmp_path):
    rng = np.random.default_rng(0)
    seamless = rng.integers(90, 130, (64, 64, 3)).astype(np.uint8)
    Image.fromarray(seamless).save(tmp_path / "good.png")
    ramp = np.tile(np.linspace(0, 255, 64)[None, :, None], (64, 1, 3)).astype(np.uint8)
    Image.fromarray(ramp).save(tmp_path / "bad.png")
    good = tiles.tile_seam_check(tmp_path / "good.png", tmp_path / "o1")
    bad = tiles.tile_seam_check(tmp_path / "bad.png", tmp_path / "o2")
    assert good["passed"], good
    assert not bad["passed"] and bad["issues"]
    assert Image.open(good["preview"]).size == (128, 128)


def test_slice_and_rotate(tmp_path):
    Image.new("RGB", (90, 90), (1, 2, 3)).save(tmp_path / "ts.png")
    r = tiles.slice_tileset(tmp_path / "ts.png", 3, 3, tmp_path / "t", labels=list("abcdefghi"))
    assert len(r["tiles"]) == 9 and r["warning"] is None
    rv = tiles.rotation_variants(tmp_path / "t" / "a.png", tmp_path / "rot")
    assert set(rv["files"]) == {"0", "90", "180", "270"}


# ------------------------------------------------------------------ video
def test_video_pipeline_and_cycle(tmp_path):
    v = synth_video(tmp_path / "run.mp4", frames=36, cycle=12)
    meta = video.video_to_sprite(v, tmp_path / "out", frame_counts="8,12", cell_size=96, body_height=76, foot_y=90, cycle="auto", min_cycle_len=6)
    assert meta["raw_frames"] == 36
    assert meta["cycle"]["length"] in (6, 12)
    for n in (8, 12):
        assert (tmp_path / "out/sprite" / f"run-strip-{n}.png").exists()
        assert (tmp_path / "out/sprite" / f"run-preview-{n}.gif").exists()
    s = Image.open(tmp_path / "out/sprite/x8/sprite_01.png")
    assert s.size == (96, 96) and s.getbbox()[3] <= 90 + 1
    assert Image.open(tmp_path / "out/frames-clean/clean_0000.png").getpixel((2, 2))[3] == 0


def test_sample_indices_and_counts():
    assert video.sample_indices(10, 4) == [0, 3, 6, 9]
    assert video.sample_indices(3, 8) == [0, 1, 2]
    with pytest.raises(ValueError):
        video.parse_counts("0,4")
