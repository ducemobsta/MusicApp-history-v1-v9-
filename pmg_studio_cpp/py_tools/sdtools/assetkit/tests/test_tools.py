import json

import pytest
from PIL import Image

from sdtools.assetkit import CallableBackend, Toolbox, planner
from sdtools.assetkit.backends import NotSupported, load_backend
from sdtools.assetkit.testing import MockBackend, synth_sheet


def test_schemas_wellformed():
    tb = Toolbox("/tmp/gk_ws_schema")
    for fmt in ("openai", "anthropic", "generic"):
        sch = tb.schemas(fmt)
        assert len(sch) == len(tb.names)
        json.dumps(sch)
    for s in tb.schemas("generic"):
        p = s["parameters"]
        assert p["type"] == "object" and set(p["required"]) <= set(p["properties"]), s["name"]
        assert s["description"]
    assert "generate_image" not in [s["name"] for s in tb.schemas("generic", include_backend_tools=False)]


def test_unknown_tool_bad_args_and_paths(tmp_path):
    tb = Toolbox(tmp_path)
    assert tb.call("nope")["error"]["type"] == "unknown_tool"
    assert tb.call("plan_asset", {})["error"]["type"] == "invalid_input"
    assert tb.call("plan_asset", {"asset_type": "player", "bogus": 1})["error"]["type"] == "invalid_input"
    assert tb.call("inspect_image", {"path": "/etc/passwd"})["error"]["type"] == "forbidden_path"
    assert tb.call("inspect_image", {"path": "missing.png"})["error"]["type"] == "not_found"
    assert tb.call("plan_asset", '{"asset_type":"npc","action":"idle"}')["ok"]
    assert tb.call("inspect_image", {"path": "x.png", "preview_max": True})["error"]["type"] == "invalid_input"


def test_generation_without_backend(tmp_path):
    r = Toolbox(tmp_path).call("generate_image", {"prompt": "x", "output": "a.png"})
    assert r["error"]["type"] == "unsupported_capability"


def test_generate_routes_and_prompt_sidecar(tmp_path):
    mb = MockBackend()
    tb = Toolbox(tmp_path, backend=mb)
    assert tb.call("generate_image", {"prompt": "a 2x2 sheet", "output": "raw/a.png"})["result"]["route"] == "text_to_image"
    assert (tmp_path / "raw/a.prompt.txt").read_text() == "a 2x2 sheet"
    assert tb.call("generate_image", {"prompt": "edit", "output": "b.png", "image": "raw/a.png"})["result"]["route"] == "image_to_image"
    assert tb.call("generate_image", {"prompt": "mix", "output": "c.png", "images": ["raw/a.png", "b.png"]})["result"]["route"] == "reference_to_image"
    bad = tb.call("generate_image", {"prompt": "x", "output": "d.png", "images": ["b.png"]})
    assert bad["error"]["type"] == "invalid_input"
    assert tb.call("capabilities")["result"]["capabilities"] == sorted(["text_to_image", "image_to_image", "reference_to_image", "image_to_video"])


def test_callable_backend_and_missing_capability(tmp_path):
    import io
    def t2i(prompt, *, aspect_ratio=None):
        b = io.BytesIO(); Image.new("RGB", (8, 8), (1, 2, 3)).save(b, "PNG"); return b.getvalue()
    tb = Toolbox(tmp_path, backend=CallableBackend("mine", text_to_image=t2i))
    assert tb.call("generate_image", {"prompt": "x", "output": "a.png"})["ok"]
    r = tb.call("generate_image", {"prompt": "x", "output": "b.png", "image": "a.png"})
    assert r["error"]["type"] == "unsupported_capability" and "mine" in r["error"]["message"]
    assert tb.call("capabilities")["result"]["capabilities"] == ["text_to_image"]
    with pytest.raises(ValueError):
        CallableBackend(bogus=lambda: 1)


def test_backend_garbage_output(tmp_path):
    tb = Toolbox(tmp_path, backend=CallableBackend(text_to_image=lambda p, aspect_ratio=None: b"not an image"))
    assert tb.call("generate_image", {"prompt": "x", "output": "a.png"})["error"]["type"] == "backend_error"


def test_load_backend_env(monkeypatch):
    assert load_backend(None) is None
    # Shattered Dreams: the environment never picks a module to import; only the caller's explicit spec does
    monkeypatch.setenv("GAMEKIT_BACKEND", "sdtools.assetkit.testing:MockBackend")
    assert load_backend() is None
    assert load_backend("sdtools.assetkit.testing:MockBackend").name == "mock"
    with pytest.raises(ValueError):
        load_backend("nomodule")


def test_end_to_end_hero_pipeline(tmp_path):
    """plan -> constraints -> generate+process+qc job -> atlas, all through the dispatcher."""
    tb = Toolbox(tmp_path, backend=MockBackend())
    plan = tb.call("plan_asset", {"asset_type": "player", "actions": ["idle", "run"], "view": "side"})["result"]
    assert plan["bundle"] == "hero_action_bundle" and plan["assemble_atlas"]
    dirs = {}
    for sh in plan["sheets"]:
        c = tb.call("build_constraints", {"creative_prompt": "a red knight", "rows": sh["rows"], "cols": sh["cols"], "body_only": sh["body_only"]})["result"]
        args = {k: v for k, v in sh["process_args"].items()}
        ref = dirs.get(sh["reference_for_qc"]) if sh["reference_for_qc"] else None
        job = tb.call("run_sprite_sheet_job", {"prompt": c["prompt"], "output_dir": f"sprites/{sh['name']}", "process_args": args,
                                              "attempts": 2, **({"reference_dir": ref} if ref else {})})
        assert job["ok"], job
        assert job["result"]["passed"] and job["result"]["needs_visual_review"]
        dirs[sh["name"]] = f"sprites/{sh['name']}"
    at = tb.call("assemble_atlas", {"actions": [{"name": "idle", "sheet_dir": dirs["player-idle"]}, {"name": "run", "sheet_dir": dirs["player-run"], "fps": 10}],
                                    "output_dir": "atlas", "name": "hero"})
    assert at["ok"] and (tmp_path / "atlas/hero.json").exists()
    assert all(not str(v).startswith("/") for v in [at["result"]["image"], at["result"]["json"]])   # relative paths out


def test_job_regenerates_after_edge_touch(tmp_path):
    tb = Toolbox(tmp_path, backend=MockBackend(bad_first=1))
    r = tb.call("run_sprite_sheet_job", {"prompt": "x in a 2x2 grid", "output_dir": "o", "attempts": 3,
                                         "process_args": {"mode": "idle", "component_mode": "largest", "align": "feet"}})["result"]
    assert r["chosen_attempt"] == 2 and r["passed"] and len(r["attempts"]) == 2
    assert not r["attempts"][0]["passed"]
    assert (tmp_path / "o/sheet-transparent.png").exists() and (tmp_path / "o/raw-generated.png").exists()


def test_job_gives_up_and_reports(tmp_path):
    tb = Toolbox(tmp_path, backend=MockBackend(bad_first=9))
    r = tb.call("run_sprite_sheet_job", {"prompt": "x in a 2x2 grid", "output_dir": "o", "attempts": 2,
                                         "process_args": {"mode": "idle"}})["result"]
    assert not r["passed"] and any(i["code"] == "edge_touch" for i in r["issues"])


def test_video_tools_via_backend(tmp_path):
    tb = Toolbox(tmp_path, backend=MockBackend())
    Image.new("RGB", (64, 64), (255, 0, 255)).save(tmp_path / "base.png")
    assert tb.call("generate_video", {"prompt": "runs in place", "image": "base.png", "output": "v/run.mp4"})["ok"]
    r = tb.call("video_to_sprite", {"video": "v/run.mp4", "output_dir": "v/out", "frame_counts": "6", "cell_size": 64, "body_height": 50, "foot_y": 58})
    assert r["ok"], r


def test_misc_tools(tmp_path):
    tb = Toolbox(tmp_path)
    synth_sheet(1, 1).save(tmp_path / "s.png")
    r = tb.call("inspect_image", {"path": "s.png", "preview": "pv.png"})["result"]
    assert r["magenta_background_likely"] and (tmp_path / "pv.png").exists()
    assert tb.call("normalize_image", {"input": "s.png", "output": "n.png", "width": 100, "height": 50, "fit": "cover"})["ok"]
    assert Image.open(tmp_path / "n.png").size == (100, 50)
    assert tb.call("composite_on_magenta", {"input": "n.png", "output": "m.png", "margin": 4})["ok"]
    assert tb.call("make_layout_guide", {"rows": 2, "cols": 3, "output": "g.png", "cell_width": 100, "cell_height": 100,
                                         "safe_margin_x": 10, "safe_margin_y": 10})["ok"]
    assert Image.open(tmp_path / "g.png").size == (300, 200)
    assert not tb.call("make_layout_guide", {"rows": 1, "cols": 1, "output": "g.png", "cell_width": 50, "cell_height": 50})["ok"]  # margins 52 > cell


# ------------------------------------------------------------------ planner
def test_planner_rules():
    p = planner.plan_asset("player", "attack", is_hero=True)
    names = [s["name"] for s in p["sheets"]]
    assert p["sheets"][0]["body_only"] and any("slash" in n for n in names) and any("hit" in n for n in names)
    assert planner.plan_asset("creature", "idle", size="large")["sheets"][0]["rows"] == 3
    w = planner.plan_asset("player", "walk", view="topdown")["sheets"][0]
    assert (w["rows"], w["cols"], w["mode"]) == (4, 4, "player_sheet")
    assert all(s["rows"] > 1 for s in planner.plan_asset("npc", "idle", frames=4)["sheets"])
    p5 = planner.plan_asset("creature", "idle", frames=5)
    assert p5["warnings"] and p5["sheets"][0]["frames"] == 6
    with pytest.raises(ValueError):
        planner.plan_asset("creature", "idle", frames=40)
    assert planner.plan_asset("player", "jump")["sheets"][0]["process_args"]["align"] == "preserve"
    assert planner.plan_asset("projectile", "projectile")["sheets"][0]["process_args"]["component_mode"] == "all"


def test_constraints_content():
    c = planner.build_constraints("A knight idle.", rows=3, cols=3, body_only=True, has_reference=True, guide_attached=True, art_style="clean_hd")
    t = c["prompt"]
    assert t.startswith("A knight idle.") and "#FF00FF" in t and "EXACTLY 9" in t and "3x3 grid" in t
    assert "Do not make pixel art" in t and "reference" in t and "layout guide" in t and "Body only" in t
    assert "magenta" not in planner.build_constraints("a field", kind="base_map")["prompt"].lower()


def test_map_props_grouping():
    props = [{"id": f"rock{i}", "kind": "rock"} for i in range(11)] + [{"id": "plat", "kind": "platform"}, {"id": "gate", "kind": "gate"}]
    r = planner.plan_map_props(props)
    assert [p["strategy"] for p in r["packs"]] == ["prop_pack_3x3", "prop_pack_2x2"]
    assert {i["id"] for i in r["individual"]} == {"plat", "gate"}
    assert planner.classify_map_prop("lamp", aspect=2.5)["strategy"] == "custom_wide_pack"
    assert planner.suggest_map_mode("a title screen")["map_mode"] == "baked_scene_mode"
    assert planner.suggest_map_mode("")["confidence"] == "low"


def test_cli(tmp_path, capsys):
    from sdtools.assetkit.cli import main
    assert main(["-w", str(tmp_path), "call", "suggest_map_mode", "-a", '{"description":"tower defense"}']) == 0
    assert json.loads(capsys.readouterr().out)["result"]["map_mode"] == "scene_mode"
    assert main(["-w", str(tmp_path), "call", "plan_asset", "-a", "{}"]) == 1
    capsys.readouterr()
    assert main(["-w", str(tmp_path), "schema", "-f", "openai", "--no-backend-tools"]) == 0
    assert json.loads(capsys.readouterr().out)[0]["type"] == "function"
