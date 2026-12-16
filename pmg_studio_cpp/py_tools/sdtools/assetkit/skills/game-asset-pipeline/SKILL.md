---
name: game-asset-pipeline
description: >
  Router for the 2D game-asset toolkit: which skill and which gamekit tools to use, in what order,
  for sprites, animations, maps, tiles, props, UI and icons. Load first for any request to make game
  art, then follow the skill it names.
---

# Game asset pipeline (router)

You have two kinds of capability:

- **Generation** (`generate_image`, `generate_video`) - creative, goes through the configured backend. You write the prompts.
- **Deterministic tools** (everything else) - planning, keying, splitting, QC, atlases, validation. They never invent art.

Start with `capabilities` (backend features, ffmpeg) and keep the **QC rule**: numeric QC supports, never replaces, looking at the result.

## Which skill?

| Request | Load | Core tools, in order |
|---|---|---|
| Any generated game art | `game-asset-core` (always) + `image-generation` | - |
| Character / creature / NPC / FX sprite or sheet | `generate2dsprite` | `plan_asset` → `build_constraints` → `generate_image` → `process_sprite_sheet` → `qc_sprite_sheet` + `make_contact_sheet` → `assemble_atlas` (or one-shot `run_sprite_sheet_job`) |
| Character from a 3D model (GLB), many directions/animations, exact consistency, gear swaps, cutscene video | `rig-to-sprites` | `list_rig_clips` → (`rig_character`) → `plan_rig_render` → `render_rig_sprites` → `import_rig_clip` → `qc_sprite_sheet` + `make_contact_sheet` → `assemble_atlas` |
| Walk/run/idle that must feel smooth | `video2dsprite` (needs `image_to_video` + ffmpeg) | `generate_image` → `generate_video` → `video_to_sprite` (`cycle: auto`) |
| Anything that moves | + `game-animation-frames` | flip test, loop closure |
| Same character again / variants / turnarounds | + `game-character-consistency` | `generate_image(image=base)` edit chain |
| Map, level, stage, room, overworld | `generate2dmap` | `suggest_map_mode` → base art → `plan_map_props` → props → `compose_layered_preview` → `validate_map_bundle` |
| Tileable ground / transitions | `game-tilesets` | `generate_image` → `tile_seam_check` → `slice_tileset` / `rotation_variants` |
| Buttons, panels, HUD, icon sets, logos | `game-ui-icons` | `generate_image` edit chains |
| Browser game code (loop, input, 3D, UI) | `web-runtime/*` (`building-games`, `controls`, `threejs`, `design-ui`) | - |

## Standing rules

1. **Real art, not placeholders.** Requested game art comes from `generate_image`; never draw sprites with PIL/Canvas/SVG unless the user explicitly asks for placeholders.
2. **Magenta rule.** Generated sprites, props and video bases are on solid `#FF00FF`; the chroma key depends on it. (Rig-route output is already transparent: never key it.)
3. **Plan before generating.** `plan_asset` / `plan_map_props` decide sheet shapes and packing; heed their warnings.
4. **Never loosen QC to pass.** On edge-touch, shrunk body, residue or loop pop: regenerate (technical fix hints are fine) or reclassify; do not raise thresholds.
5. **Prompts are saved.** `generate_image` writes `<output>.prompt.txt`; keep it, maps are validated on it.
6. **Report honestly.** List every unfixed defect and every default you deviated from, with file paths.
7. **Stay in the workspace.** Tools reject paths outside it.

## Minimal hero example

```text
plan_asset {asset_type:"player", actions:["idle","run","attack"], view:"side"}   # → 3 body sheets + slash/hit FX sheets, atlas needed
for each sheet: build_constraints → generate_image → process_sprite_sheet(process_args) → qc_sprite_sheet(reference_dir=<idle dir>)
look at make_contact_sheet + animation.gif for every sheet
assemble_atlas {actions:[{name:"idle",sheet_dir:…,fps:6},{name:"run",…,fps:12},{name:"attack",…,loop:false}], output_dir:"assets/sprites/hero", name:"hero"}
```
