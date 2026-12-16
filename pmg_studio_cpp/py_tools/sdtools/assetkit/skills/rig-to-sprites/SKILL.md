---
name: rig-to-sprites
description: >
  Make consistent character sprites from a 3D humanoid GLB instead of generating art: auto-rig a bare mesh
  (or use an already-rigged Mixamo GLB), render any animation from any direction, import it into the normal
  QC/atlas pipeline, equip modular gear, and cut 2.5D scene videos. Use when the user supplies a GLB / rigged
  model, needs many directions or many animations of ONE character, or needs perfect cross-frame consistency.
---

# Rig route: GLB -> sprites (no image generator needed)

Deterministic and offline: numpy + Pillow only, ~1 s per clip, ~5 s to rig a mesh. The character looks identical in every frame and direction because it is rendered, not drawn.

## Rig route or generate route?

| Situation | Use |
|---|---|
| User has a GLB (rigged or bare humanoid), or a 3D character pipeline | **Rig route (this skill)** |
| Needs 8-way iso/top-down movement, many animations, equipment swaps, crowds, exact turnarounds | **Rig route** |
| Needs perfect frame-to-frame identity and loop closure | **Rig route** |
| Only a text/image concept exists; stylised hand-drawn pixel art; non-humanoid creatures; FX, props, UI, maps, tiles | **Generate route** (`generate2dsprite`, `game-tilesets`, `generate2dmap`) |
| Concept art -> 3D model | Outside this toolkit: get a GLB first, then come back here |

The routes combine: rig route for the characters, generate route for FX, props, tiles and maps.

## Workflow

1. `list_rig_clips {glb}`: is it skinned? which clips? If `needs_rigging` -> step 2, else step 3.
2. `rig_character {src, dst}` (bare humanoid in T/A-pose, single mesh, roughly upright, hands apart from the body). Read `warnings`. If a hand/foot joint is wrong, retry with `overrides` (input coordinates) or a different `sigma`. Then render one test pose and **look at it** before going on.
3. `plan_rig_render {game_type, style, actions, available_clips}` -> render options + the real clip names. Missing actions are reported; do not invent clip names.
4. `render_rig_sprites {glb, output_dir, clips, ...render_options}`. Common choices:
   - Platformer / beat-em-up: `view:"side"`, `dirs:1` (faces right; flip in-engine).
   - RPG / iso: `view:"iso"`, `dirs:8`, `mirror:true` (renders 5, flips 3).
   - Memory-tight: `trim:true`, `format:"indexed"`, `low_end:true`. Smooth 3D look: `style:"smooth"`; 2D look: `cel` / `toon-pop`; pixel look: `style:"pixel"`, `pixel:3`, `hard_alpha:true`.
   - Several characters in one scene: pass `character_height_m` so scale is shared (world-scale mode).
   - Weapons/props: `sockets:true` writes per-frame hand/head/feet positions.
5. `import_rig_clip {render_dir, output_dir}` (all clips x directions, or one `clip_json` + `direction`). This writes ordinary gamekit sheet dirs, so everything below works unchanged.
6. QC: `qc_sprite_sheet` on each dir, `make_contact_sheet` and look at it. Rig frames share one camera and scale, so scale-drift and edge-touch problems mean a render setting (cell `size` too small, `pad` too low), not a regeneration. Fix the setting and re-render.
7. `assemble_atlas {actions:[{name, sheet_dir, fps, loop}], ...}`. Each clip's true ground pivot is carried into the atlas JSON automatically.
8. Optional: `equip_gear {body, gear[], output}` then re-render; `make_scene_video {scene, output}` for a cinematic/cutscene shot (needs ffmpeg; all referenced files must be in the workspace).

## Rules

- Never hand-draw or generate sprites when a GLB route is available and the user wants consistency; do not mix rig frames with AI-generated frames inside one animation.
- Cell size: pick it from the largest pose (attacks/jumps), not the idle. Bigger `ssaa` (3-4) gives cleaner edges at no runtime cost.
- Dark textures stay dark: if a character reads as a silhouette, that is the model's texture. Lift it with `style:"cel"` or `toon-pop`, `rim`, `ao` or `pop`, or ask for a retexture; do not recolour in post.
- `import_rig_clip` does not renormalise. Do not run `process_sprite_sheet` on rig output (it expects magenta sources).
- Clips that move the root (`root_motion:true`) will slide inside the cell; default (in-place) is right for game sprites.
- Report: clips and directions delivered, cell size, fps, pivot, any QC issue left, and which GLB each came from.
