# gamekit - game-asset skills + tools (Grok skills converted, plus the armature_gen rig route)

Your `new_skills_from_grok.zip` contained 17 skills written for Grok Build's sandbox (its `imagine_*` tools,
`read_file`/`render_file`, `.grok/skills/...` script paths, a TanStack/grok.me app template). This package turns the
**game-asset** skills into backend-agnostic skills plus a tested **Python tool layer** your tool-calling model can use.

```
gamekit/      python package: imaging, sprites, planner, qc, props, maps, tiles, video, backends, jobs, rigtools, tools (registry), cli
              third_party/armature_gen  (your rig/render/video tool, bundled unchanged)
skills/       converted SKILL.md skills (+ references)           - load into your model's skill/system-prompt mechanism
schemas/      tool schemas, generated: OpenAI / Anthropic / generic JSON
examples/     example_backend.py (wire your generator), agent_loop.py (tool loop)
tests/        57 tests (pytest; 3 more exercise real GLBs when GAMEKIT_TEST_GLBS is set)
```

## Install & smoke test

```bash
pip install .            # numpy + Pillow; `pip install .[fast]` adds scipy (optional, faster labelling)
pytest                   # needs ffmpeg on PATH for the video tests
gamekit tools            # list the 31 tools
gamekit -w ./myproject call plan_asset -a '{"asset_type":"player","actions":["idle","run","attack"]}'
```

## Using it from your pipeline

```python
from gamekit import Toolbox
tb = Toolbox("path/to/project", backend=my_backend)   # backend optional; deterministic tools work without one
tools = tb.schemas("openai")                          # or "anthropic" / "generic"  (also in schemas/*.json)
result = tb.call(name, arguments)                     # never raises -> {"ok": True, "result": ...} | {"ok": False, "error": {type, message, hint}}
```

* **Sandboxed:** every path argument must resolve inside the workspace; anything else returns `forbidden_path`.
* **Self-correcting errors:** structured `error.type` + `hint` so the model can fix its call.
* **Backend:** gamekit never calls a generation service. Give it an object with `text_to_image`, `image_to_image`,
  `reference_to_image`, `image_to_video` (any subset) - see `examples/example_backend.py` - or set
  `GAMEKIT_BACKEND=module:factory`. Without one, `generate_*` tools return `unsupported_capability`.
* **"Looking" at images:** the originals say `read_file` on a PNG. Here `inspect_image` returns facts and a `preview` path;
  attach that file to your model's vision input in your harness (see the note in `examples/agent_loop.py`).

## Skills

| Skill | From | Notes |
|---|---|---|
| `game-asset-pipeline` | **new** | router: request → skill → ordered tool calls |
| `image-generation` | `imagine-grok-build` | generic generate_image/generate_video routing + doctrine (code-vs-generate, verify loop, real-people rule) |
| `generate2dsprite` | same | tool-call workflow; `plan_asset`, `qc_sprite_sheet`, `assemble_atlas` added |
| `video2dsprite` | same | capability gate (`image_to_video` + ffmpeg) instead of "Grok only"; `cycle: auto` |
| `generate2dmap` | same | + `references/bundle-manifest.md` and `validate_map_bundle` |
| `rig-to-sprites` | **new** | GLB → auto-rig → render → import → QC → atlas; rig-route vs generate-route decision table |
| `game-asset-core`, `game-animation-frames`, `game-tilesets`, `game-character-consistency`, `game-ui-icons` | same | doctrine; execution lines now name gamekit tools |
| `web-runtime/building-games`, `controls`, `threejs`, `design-ui` | same | light port: platform plumbing removed; still written for browser/React/Tailwind - drop the folder if your engine isn't web |

**Dropped on purpose** (platform plumbing for Grok's hosted app builder, not game-making): `auth` (Better Auth + grok.me
broker), `neon` (Neon/PGLite template), `og` (grok.me share cards/PWA), `multiplayer-p2p` (depends on the template's `@/lib/multiplayer`
kit and `/api/rtc` relay). Tell me if you want any of them re-targeted at your stack.

## Tools (31)

Planning: `list_options` `capabilities` `plan_asset` `plan_map_props` `suggest_map_mode` `build_constraints` `make_layout_guide`
Generation (need backend): `generate_image` `generate_video` `run_sprite_sheet_job`
Sprites: `process_sprite_sheet` `qc_sprite_sheet` `make_contact_sheet` `assemble_atlas` `video_to_sprite`
Maps/tiles: `extract_prop_pack` `compose_layered_preview` `validate_map_bundle` `normalize_image` `tile_seam_check` `slice_tileset` `rotation_variants`
Misc: `inspect_image` `composite_on_magenta`
Rig route: `list_rig_clips` `rig_character` `equip_gear` `plan_rig_render` `render_rig_sprites` `import_rig_clip` `make_scene_video`

## Rig route (armature_gen)

```text
bare humanoid .glb --rig_character--> rigged .glb --render_rig_sprites--> <clip>.json + sheets
   --import_rig_clip--> gamekit sheet dir --qc_sprite_sheet / make_contact_sheet / assemble_atlas--> engine atlas
rigged .glb + gear .glb --equip_gear--> equipped .glb        sheets --make_scene_video--> .mp4 (ffmpeg)
```

* Needs no image backend. `import_rig_clip` unpacks plain, trimmed, mirrored and palette-indexed clips (via the tool's own `ClipAtlas`)
  and keeps the clip's ground pivot, which `assemble_atlas` then writes per frame.
* Render options are an allow-list (`render_rig_sprites` schema), not free CLI flags; every file a scene references is path-confined.
* Tested on your two GLBs (side view walk/run, 8-way iso with mirror+trim, indexed+trim, re-rig of a rigged mesh, scene MP4).
  Not tested: `equip_gear` (no gear mesh available), `rig_character` on a truly unrigged mesh (I re-rigged your rigged meshes), TTS/BGM in `make_scene_video`,
  `compress` (ASTC/BC7) output, the `parts` layers.
* `armature_gen` is vendored under `gamekit/third_party/armature_gen` exactly as you sent it; update it by replacing that folder.

## What changed vs. the Grok originals (behaviour you should know about)

* **Ported scripts were rewritten as a library.** Chroma key, components and cleanup are vectorised (a 1536² sheet keys in ~0.1 s; the
  originals loop per pixel in Python). Key semantics are preserved (hard `threshold`, border-connected `edge_threshold`).
* `process_sprite_sheet`: `shared_scale` defaults **on** (the skill said to use it; the CLI default was off); `--target` removed (it only
  affected validation); `component_mode=largest` now also **masks out** other blobs inside the chosen bbox; new `align: preserve` for jumps;
  optional `despill`; empty-frame detection; per-frame `body_height`.
* **Legacy random prompt builder not ported** (the skills already forbade using it). `build_constraints` appends only invariant technical clauses to a prompt the model wrote.
* **New, not in the originals:** `plan_asset`/`plan_map_props`/`suggest_map_mode` (the skills' decision rules as code), `qc_sprite_sheet`
  (edge contact, magenta residue, scale drift, body-vs-reference <85 %, frozen frames, loop closure), `assemble_atlas` (the skills say
  "assemble after QC" but shipped no script), `tile_seam_check`, `validate_map_bundle` (the deliverables checklist made executable; the
  manifest schema is *my* design), `detect_cycle`, sandboxed dispatcher, schemas.
* Doctrine text is unchanged except tool names/paths and the sections noted above. MIT attribution for the three vendored skills
  (agent-sprite-forge) is kept in each `LICENSE`/`SOURCE.md`.

## Honest limits

* Tested with synthetic fixtures (`gamekit/testing.py`, clearly placeholder) and a mock backend: the generate-route tests cover the processing, QC, planner, validator,
  dispatcher and a full plan→generate→process→QC→atlas loop. **Not tested against a real image/video model** - I don't know your provider.
  Real sheets will be noisier (soft edges, off-grid subjects), so tune `threshold`/`edge_threshold`/`trim_border` on a first real sheet.
* QC numbers are heuristics; the skills still require visually reviewing the contact sheet/GIF.
* `validate_map_bundle` checks structure, sizes, alpha, prompts, metadata and critical points - not whether the art looks right.
* The skills' rule "never draw sprite art with code" is the original authors' policy; relax it in `generate2dsprite`/`game-asset-pipeline` if you want procedural placeholders.
