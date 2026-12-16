import json

import pytest
from PIL import Image

from sdtools.assetkit import qc, sprites
from sdtools.assetkit.testing import synth_sheet


def _proc(tmp_path, name, sheet, **kw):
    src = tmp_path / f"{name}.png"
    sheet.save(src)
    return sprites.process_sheet(src, tmp_path / name, **kw), tmp_path / name


def test_process_sheet_outputs_and_uniform_cells(tmp_path):
    meta, d = _proc(tmp_path, "idle", synth_sheet(2, 2), mode="idle", align="feet", component_mode="largest")
    for f in ("raw-sheet.png", "raw-sheet-clean.png", "sheet-transparent.png", "animation.gif", "pipeline-meta.json",
              "idle-1.png", "idle-4.png"):
        assert (d / f).exists(), f
    assert Image.open(d / "idle-1.png").size == (128, 128)
    assert Image.open(d / "sheet-transparent.png").size == (256, 256)
    assert meta["edge_touch_frames"] == [] and meta["empty_frames"] == []
    g = Image.open(d / "animation.gif")
    assert g.n_frames == 4 and g.info.get("loop") == 0
    # feet aligned: every frame's bbox bottom is identical
    bottoms = {Image.open(d / f"idle-{i}.png").getbbox()[3] for i in range(1, 5)}
    assert len(bottoms) == 1


def test_gif_has_transparency(tmp_path):
    _, d = _proc(tmp_path, "w", synth_sheet(2, 2), mode="walk")
    g = Image.open(d / "animation.gif")
    assert "transparency" in g.info


def test_edge_touch_detected_and_rejectable(tmp_path):
    sheet = synth_sheet(2, 2, touch_cells=(1,))
    meta, _ = _proc(tmp_path, "t", sheet, mode="idle")
    assert [0, 1] in meta["edge_touch_frames"]
    with pytest.raises(ValueError, match="touch a cell edge"):
        _proc(tmp_path, "t2", sheet, mode="idle", reject_edge_touch=True)
    assert (tmp_path / "t2" / "pipeline-meta.json").exists()  # evidence still written


def test_player_sheet_directions(tmp_path):
    _, d = _proc(tmp_path, "p", synth_sheet(4, 4, 192), mode="player_sheet", align="feet")
    for dirn in ("down", "left", "right", "up"):
        assert (d / f"{dirn}.gif").exists() and (d / f"{dirn}-strip.png").exists()
    assert Image.open(d / "down-1.png").size == (96, 96)


def test_custom_grid_and_labels(tmp_path):
    meta, d = _proc(tmp_path, "c", synth_sheet(2, 3), mode="sheet", rows=2, cols=3, label_prefix="orb")
    assert meta["frame_labels"] == [f"orb-{i}" for i in range(1, 7)]
    meta2, _ = _proc(tmp_path, "c2", synth_sheet(1, 2), mode="x", rows=1, cols=2, labels=["Left Cap", "Right Cap"])
    assert meta2["frame_labels"] == ["left-cap", "right-cap"]


def test_unknown_mode_needs_grid(tmp_path):
    with pytest.raises(ValueError, match="rows and cols"):
        _proc(tmp_path, "u", synth_sheet(2, 2), mode="dance")
    with pytest.raises(ValueError, match="both rows and cols"):
        _proc(tmp_path, "u2", synth_sheet(2, 2), mode="sheet", rows=2)


def test_single_mode_legacy(tmp_path):
    meta, d = _proc(tmp_path, "s", synth_sheet(1, 1), mode="single")
    assert (d / "clean.png").exists() and Image.open(d / "clean.png").size == (256, 256)


def test_align_preserve_stays_in_cell(tmp_path):
    _, d = _proc(tmp_path, "j", synth_sheet(2, 2), mode="jump", align="preserve")
    for i in range(1, 5):
        im = Image.open(d / f"jump-{i}.png")
        assert im.getbbox() is not None


def test_largest_component_drops_specks(tmp_path):
    sheet = synth_sheet(2, 2)
    from PIL import ImageDraw
    ImageDraw.Draw(sheet).rectangle((20, 20, 30, 30), fill=(255, 255, 0))   # detached speck in cell 0
    _, d_all = _proc(tmp_path, "all", sheet, mode="idle", component_mode="all", fit_scale=0.85)
    _, d_lg = _proc(tmp_path, "lg", sheet, mode="idle", component_mode="largest", fit_scale=0.85)
    h_all = Image.open(d_all / "idle-1.png").getbbox()
    h_lg = Image.open(d_lg / "idle-1.png").getbbox()
    assert (h_all[2] - h_all[0]) >= (h_lg[2] - h_lg[0])


def test_atlas_assembly(tmp_path):
    _, a = _proc(tmp_path, "idle", synth_sheet(2, 2), mode="idle", align="feet")
    _, b = _proc(tmp_path, "cast", synth_sheet(2, 3), mode="cast", align="feet")
    res = sprites.assemble_atlas([{"name": "idle", "sheet_dir": a, "fps": 6}, {"name": "cast", "sheet_dir": b, "fps": 10, "loop": False}],
                                 tmp_path / "atlas", name="hero")
    doc = json.loads((tmp_path / "atlas" / "hero.json").read_text())
    assert set(doc["animations"]) == {"idle", "cast"}
    assert len(doc["animations"]["cast"]["frames"]) == 6 and doc["animations"]["cast"]["loop"] is False
    f = doc["frames"]["cast-6"]["frame"]
    img = Image.open(tmp_path / "atlas" / "hero.png")
    assert img.size == (6 * 128, 2 * 128) and f["y"] == 128 and f["x"] == 5 * 128
    assert res["animations"] == {"idle": 4, "cast": 6}


def test_atlas_requires_source(tmp_path):
    with pytest.raises(ValueError):
        sprites.assemble_atlas([{"name": "x"}], tmp_path)


# ------------------------------------------------------------------ QC
def test_qc_passes_clean_sheet(tmp_path):
    _, d = _proc(tmp_path, "ok", synth_sheet(2, 2), mode="walk", align="feet", component_mode="largest")
    r = qc.qc_sprite_sheet(d)
    assert r["passed"], r["issues"]
    assert "loop_closure_ratio" in r["metrics"]


def test_qc_flags_edge_touch(tmp_path):
    _, d = _proc(tmp_path, "bad", synth_sheet(2, 2, touch_cells=(2,)), mode="idle")
    r = qc.qc_sprite_sheet(d)
    assert not r["passed"] and any(i["code"] == "edge_touch" for i in r["issues"])


def test_qc_body_shrunk_vs_reference(tmp_path):
    _, ref = _proc(tmp_path, "idle", synth_sheet(2, 2), mode="idle", align="feet", shared_scale=False, fit_scale=0.85)
    # attack sheet whose body is tiny in every cell and not rescaled up (shared_scale False + small bbox -> fit up!), so
    # force a small body by adding a huge detached FX that dominates the shared scale
    from PIL import ImageDraw
    sheet = synth_sheet(2, 2, fill=0.35)
    d = ImageDraw.Draw(sheet)
    for r in range(2):
        for c in range(2):
            d.rectangle((c * 256 + 4, r * 256 + 120, c * 256 + 251, r * 256 + 126), fill=(255, 220, 0))  # wide slash
    _, atk = _proc(tmp_path, "attack", sheet, mode="attack", align="feet", component_mode="all", shared_scale=True, trim_border=0)
    r = qc.qc_sprite_sheet(atk, reference_dir=ref)
    assert any(i["code"] == "body_shrunk" for i in r["issues"]), r


def test_qc_frozen_frames_warn(tmp_path):
    _, d = _proc(tmp_path, "frozen", synth_sheet(2, 2, same_every_frame=True), mode="idle")
    r = qc.qc_sprite_sheet(d)
    assert any(i["code"] == "frozen_frames" for i in r["issues"])


def test_contact_sheet(tmp_path):
    _, d = _proc(tmp_path, "cs", synth_sheet(2, 2), mode="idle")
    res = sprites.contact_sheet([d / f"idle-{i}.png" for i in range(1, 5)], tmp_path / "cs.png", columns=2)
    assert Image.open(res["output"]).width > 300
