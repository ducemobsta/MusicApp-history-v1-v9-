# Map bundle manifest (`map-bundle.json`)

gamekit's machine-checkable contract for the map doctrine. Write it as you produce assets; run
`validate_map_bundle` before saying a map is done. **Errors block "done"**; warnings are judgement calls.
All paths are workspace-relative (or relative to the manifest).

```json
{
  "name": "shrine",
  "map_mode": "scene_mode",
  "base": "assets/map/shrine-base.png",
  "references": { "dressed_reference": "assets/map/shrine-dressed-reference.png" },
  "reference_objects": ["lantern", "gate", "rock", "sign"],
  "preview": "assets/map/shrine-layered-preview.png",
  "placements": "data/shrine-props.json",
  "prop_pack_manifests": ["assets/props/shrine-prop-pack.json"],
  "collision": "data/shrine-collision.json",
  "zones": "data/shrine-zones.json",
  "existing_assets": [],
  "prompts": {},
  "check_points": [
    { "name": "player spawn", "x": 200, "y": 420, "expect": "free" },
    { "name": "gate wall",    "x": 610, "y": 300, "expect": "solid" },
    { "name": "grass",        "x": 90,  "y": 500, "expect": "zone:encounter-grass" }
  ]
}
```

## Fields

| Field | Used by | Notes |
|---|---|---|
| `map_mode` | all | `tile_mode` `scene_mode` `side_scroll_mode` `grid_mode` `room_chunk_mode` `baked_scene_mode` |
| `base` / `background` / `tileset` | images | foundation-only art. `background` must never equal a reference or preview |
| `references` | images | e.g. `dressed_reference`, `stage_reference`. Same size as base/stage_canvas |
| `reference_objects` | budget | distinct object candidates in the reference mockup; **max 9** |
| `preview` | QA | flattened QA artifact only; required except `baked_scene_mode` |
| `placements` | props | list or `{props, foreground, objects}`; each entry `{id, image, x, y, w?, h?, anchor?, sortY?, layer?, opacity?}`. Prop images must have real transparency |
| `prop_pack_manifests` | props | `extract_prop_pack` manifests; any `edge_touch_props` is an error |
| `collision` | gameplay | `{ "rects":[{id,x,y,w,h,kind}], "polygons":[{id,points:[[x,y],…],kind}] }`, `kind` = `solid` (default) / `hazard` / `oneway`. Never derive from pixels |
| `zones` | gameplay | `{ "zones":[{id,type,rect:[x,y,w,h] \| points:[[x,y],…]}] }` |
| `objects` | gameplay | platforms, hazards, pickups, doors, checkpoints, gates, exits, occluders (side-scroll: required) |
| `scene_hooks` | gameplay | `player_spawn`, `camera_bounds`, actor spawn markers, triggers, exit links (side-scroll: required) |
| `prompts` / `existing_assets` | provenance | every generated visible asset needs `<asset>.prompt.txt` beside it (written automatically by `generate_image`), a `prompts` entry, or be listed in `existing_assets` |
| `check_points` | behaviour | `expect`: `free` (not in a solid), `solid`, `hazard`, `zone:<id>` |

## Mode-specific requirements

- **scene_mode** - `base`, `placements`, preview; collision or zones recommended; references same size as base.
- **tile_mode** - `tileset`, `tile_layers`; references same size as base when present.
- **side_scroll_mode** - `stage_canvas: [w,h]`; `parallax_layers: [{id, image, order, scroll_factor, repeat?, display_size?}]` (sky, far_bg, mid_bg, near_bg, optional foreground_overlay), every primary layer exactly `stage_canvas` (repeatable strips must declare `display_size`); `references.stage_reference`; `objects`; `collision`; `scene_hooks` (with `player_spawn`, `camera_bounds`); preview and references sized to `stage_canvas`. A single flat background is allowed only with `"flat_background_requested": true`.
- **grid_mode** - `grid: {cols, rows, cell_size}` and `cells` (walkable/buildable/cost metadata).
- **room_chunk_mode** - `chunks`: each `{chunk_id, size, sockets, …}`.
- **baked_scene_mode** - `base` only; never the runtime map of anything playable.

Run `normalize_image` to bring a plate to the exact canvas *only* as normalisation of generated art, not to invent missing art.
