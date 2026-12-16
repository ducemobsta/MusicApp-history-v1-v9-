# armature_gen - automatic Mixamo-compatible armature + skin weights (numpy only)

Takes a **bare humanoid mesh** (.glb, upright, T-pose or A-pose, any units, facing +Z or -Z) and produces a
**rigged GLB**: 65-bone Mixamo skeleton (fingers included), skin weights, and the 14 bundled Mixamo
animations (Walking, Running, Attack, Dead, dances ...), retargeted so they play correctly on *your* proportions.
Then your `rig2sprites` turns it into 2D sprite sheets. Needs only numpy (Pillow for the sprite step).
Typical run: ~5 s for an 84k-vertex character.

    python -m armature_gen rig  hero.glb -o hero_rigged.glb
    python -m armature_gen make hero.glb -o out/hero_rigged.glb -- --clip Walking,Attack --view iso --size 128 --sockets --parts
    python -m armature_gen sprites hero_rigged.glb --clip all --view side --size 128     # any rig2sprites options
    python -m armature_gen equip   hero_rigged.glb vest.glb helmet.glb -o hero_equipped.glb   # clothing / armor
    python -m armature_gen video   --scene examples/scene_example.json --out shot.mp4        # sprites -> movie shot
    python -m armature_gen selftest reference_mixamo_character.glb
    python -m armature_gen geartest bare_mesh.glb              # cut test gear from a mesh, equip it, measure slip
    python -m armature_gen library  other_mixamo_pack.glb      # replace the bundled animation library

Python: `from armature_gen.rig import rig_character; rig_character("hero.glb", "hero_rigged.glb", clips=["Walking"])`
returns a report dict (warnings, timings, clip list).  Options: `fingers=False`, `sigma=0.02` (joint softness),
`overrides={"LeftHand": [x,y,z]}` to pin any joint if the auto-fit is off.

## Gear (modular clothing / armor / hair)  - `gear.py`
`equip(body, [gear...], out)` appends gear meshes to a rigged GLB and skins each gear vertex with the weights of the
body surface right under it (nearest-surface transfer, normal-aware so a sleeve does not borrow torso weights, then
smoothed). The body, skeleton and animations are not touched; gear nodes are named `gear:<name>`. Body triangles under
the gear are hidden (`--keep-body` to keep them). Gear can be plain GLBs with their own materials/textures; rig2sprites
renders per-primitive textures / base colours. Options: `--scale`, `--offset x,y,z` for gear authored in other units/origin.
- Gear must be modelled around the *same body in the same pose* (T/A-pose, same scale/orientation). A warning is printed
  if most of a piece is >8 % of body height away from the body surface.
- Measured on synthetic gear cut from the test body (vest, helmet, bracers, boots at 1.2 cm offset, plus a sleeve tube
  around the upper arm): gear-vs-body slip mean 0.02-0.14 cm over animated frames, max 4.6 cm at the worst vest vertex
  (p95 0.35 cm); the sleeve is driven only by shoulder/arm/forearm bones. Real artist-made gear has not been tested.
- Loose cloth (capes, skirts) just follows the nearest body part - no physics.

## Toon look (cel shading + pop palette)  - `vendor/rig2sprites.py`, all opt-in (no flag = pixel-identical output)
    python -m armature_gen sprites hero_rigged.glb --clip Walking --cel                     # one flag: 3 bands + rim + spec + ink + outline + 'pop' palette
    python -m armature_gen make hero.glb -o out/hero_rigged.glb -- --clip all --cel --palette candy --toon 4 --toon-soft 0.3
- Shading: `--toon N` (2-5 light bands), `--toon-soft`, `--toon-bias`, `--shade-tint #hex` (hue-shifted shadow colour), `--rim`, `--spec`,
  `--ink px` (inner contour lines), `--outline px`, `--outline-color`, `--light x,y,z`.
- Colour: `--palette pop|candy|pastel|retro`, or `--sat --contrast --val --lift --hue --gamma`; `--auto-level V` brightens dark
  textures first (the presets do this - a black/navy camo character does not "pop" from a saturation boost alone);
  `--quantize N` (k-means) or `--quantize-colors pop|candy|"#hex #hex ..."` snaps to a fixed game-wide palette.
- Works on gear too (per-primitive textures are graded individually, so gear colours stay distinct).

## Memory, size and quality  (renderer options + `pack`)
Renderer (`sprites` / `make`), all opt-in except `--bleed`:
- `--bleed N` (default 2): edge colours are extended N px into the transparent area, so filtering / compression leaves no dark
  halo. Visible pixels are unchanged (verified bit-identical), only the RGB under alpha=0 differs.
- `--max-sheet 2048` caps sheet size; `--ssaa 3|4` = cleaner edges for free (render time only).
- `--fps-map "Idle*=8,Walk*=12,Attack*=15"` per-clip frame rate (fnmatch, first match wins), `--fps` is the default.
- `--lod hero|npc|crowd`: presets for ppm / fps / ssaa / max-sheet / mirror (hero 128 ppm; npc 64, mirror; crowd 40, 6 fps, mirror).
  Any explicit flag wins. `--ppm 64` alone also works when a height is set (`hero.glb:1.8` or `--height`).
- `--mirror`: renders 5 of the 8 iso directions and the rest are the same cells flipped (`flip: true`, `mirror_of` in the JSON;
  sprite2video and `pack` honour it; the PNG sheets are 37 % smaller and render 37 % faster). Catches: the light is forced to the front
  (x = 0) so flipped sprites are lit consistently; left/right-handed poses swap sides (sockets swap Left/Right and mirror x and aim for you);
  not combinable with `--parts`; if your own engine ignores `flip` those directions will face the wrong way.
- Every clip JSON also has `impostor: {quad_units, floor_pivot_frac}` + `camera.elev` + per-direction `yaw`: the size of the billboard quad
  in model units and where the feet sit on it - enough to use the 8/16-direction sheets as distant-character impostors in a 3D scene
  (`--dirs 16` for smoother turning).

`python -m armature_gen pack sprites/ -o atlas/ --name hero [--max-sheet 2048] [--pot] [--indexed 32 | --palette-colors pop] [--variants "red=0,blue=200"]`
- Trims every frame to its opaque pixels (+ 2 px margin for the bleed) and stores `ox, oy`; drops duplicate frames and mirrored directions;
  packs all clips into shared pages (shelf packer, best page width searched, power-of-two on request). Lossless: the round trip
  reproduces every visible pixel of every frame exactly (tested on 784 frames).
- `<name>_atlas.json`: pages, `tiles` (x,y,w,h per page), per-clip directions with per-frame `{tile, ox, oy}`. Draw a tile at `cell_origin + (ox, oy)`;
  pivots (`floor_pivot`) and sockets stay in cell pixels, so nothing else changes.
- `--indexed N` / `--palette-colors`: one-byte-per-pixel PNG (index 0 transparent, hard alpha) + `<name>_palette.png` (N+1 x 1 strip for a
  shader lookup) and `--variants name=hue[:sat[:val]]` palette strips: one sheet, many enemy recolours. Use a fixed `--palette-colors pop|candy`
  to share one palette across all characters.
- `--format rgba4444` also writes raw little-endian 16-bit pages (`--dither` for ordered dither). `--compress astc` runs `astcenc` (6x6, medium)
  if installed, otherwise prints the command - NOT tested here (no encoder available); BC7 needs your own tool (e.g. compressonator / texconv).
- The summary table counts GPU memory per format. Measured on the test character (Walking + Attack, 128 px cells, 8 dirs):
  sheets 38.0 MB -> mirrored sheets 23.1 MB -> atlas 6.0 MB RGBA8 (2 pages, power-of-two) -> 3.0 MB RGBA4444 -> 1.3 MB indexed;
  with `--lod crowd --palette-colors pop` the same two clips are 0.37 MB. (ASTC/BC7 sizes in the table are the format's fixed bit rate, not measured.)
- sprite2video reads atlases (indexed ones too): `--actor hero_atlas.json#Walking:SW:2.0:0.5,0.8`.
Not done: shader code for palette lookup, billboard rendering inside your 3D module, baked AO/ground shadow (lighting baked in is the toon bands, rim
and highlights; sprite2video adds a soft blob shadow).

## Shaders, cartoon mode, comic overlays
- `shaders/` (see `shaders/README_shaders.md`): palette-lookup shaders for indexed atlases (ES 3.0 and ES 2.0; recolour rows, palette blend, colour
  cycling, hit flash, bilinear), and `cartoon_post.frag` (ink edges, cel bands, pop saturation, halftone shadows, optional palette snap / paper grain).
  `pack --indexed/--palette-colors` now also writes `<name>_atlas_N_index.png` (raw indices for `GL_R8`) and `<name>_palettes.png`
  (one row per recolour). Tested by compiling/running them in a headless GLES 3.2 context (`python -m armature_gen shadertest atlas.json`):
  palette output matches a numpy reference exactly (bilinear within 1 level); the GLSL cartoon pass matches the CPU version within 0.1 level on average.
  Not yet run on a phone GPU.
- `python -m armature_gen cartoon in.png -o out.png --look comic|cel|noir|pop|ink` and `sprite2video --cartoon [look]` apply the same pass on the CPU
  (numpy), so offline videos match the in-game shader.
- `python -m armature_gen fx burst --set text=POW! -o pow.svg [--png pow.png] [--anim] [--frames 12 --dir out/]`: vector comic overlays - `burst`
  (impact star with a sound-effect word), `speedlines`, `halftone`, `panel` (frame + caption box), `bubble` (speech/thought), `flash`. Every effect is one
  primitive list drawn two ways (SVG, and Pillow PNG), so both look the same; SVG text uses Impact/Arial Black when the viewer has it, so widths differ slightly.
  `--anim` adds a SMIL pop-in/fade for browsers / Android WebView (only checked for valid SVG here, not in a browser); `--frames` writes PNG+SVG per frame
  for engines without SVG animation.
- sprite2video: `--cartoon [look]`, `--fx 'burst:4.2:0.6:text=POW!;pos=0.5,0.45;size=0.4'` (repeatable), or `"cartoon"` / `"fx":[...]` in the scene JSON.
  Order per frame: stage -> camera/shake -> cartoon pass -> fx overlays -> dialogue (so words stay clean). Test shot: 144 frames at 540x960 render in 7 s here.
- Honest scope: this is a generic comic/cel look. I could not find a description of the exact Beavis and Butt-Head effect in MW3, and the coverage I found
  (cel-shaded "paper-like" maps, comic-panel weapon effects) is vague, so it is not a copy of that effect; no Beavis/Butt-Head art or lettering is included.

## Movie shots  - `vendor/sprite2video.py`
Your sprite2video, rebuilt (see below): Y-sorted multi-actor scenes on a background, walking paths, camera zoom/pan
keyframes (`--cam TIME:ZOOM:FX,FY[:EASE]`), decaying screen shake, box/cinema dialogue overlays, offline TTS (piper or
espeak-ng), SFX, looping BGM that fades out and ducks under dialogue, ffmpeg mux. Scene JSON example: `examples/scene_example.json`.
- The sheets now carry `floor_pivot` (true ground contact). `ground_pivot` is just the bottom of the cell, which sits
  15-20 px below the feet in iso views; sprite2video uses `floor_pivot` when present.
- Camera zoom scales the already-rendered sprites, so heavy zoom looks soft - render sprites larger (`--size 256`) for close-ups.

## How it works
1. **Landmarks** (`fit.py`): voxelises the mesh, finds the neck (narrowest slice), foot/ankle (instep line), knee/hip
   (proportions anchored on detected ankle + head), arm centre line (tracks the limb cross-section out to the fingertip),
   wrist (one hand length back), hand frame -> 5 fingers. Everything is clamped near Mixamo proportions.
2. **Skin weights** (`skin.py`): per-bone *geodesic* distance inside the volume (an arm is never "close" to the torso
   across the armpit gap), soft-min, top-4 influences, mesh smoothing; fingers get a local pass.
3. **Retarget** (`retarget.py`): bone frames are the template's frames swung onto your bone directions, so the clips'
   rotation tracks are copied verbatim and every bone gets the same *world* orientation as the source animation -
   a T-pose character and an A-pose character both animate correctly. Root motion is scaled to your hip height.
4. **Sockets** (`vendor/rig2sprites.py --sockets`): `<clip>_sockets.json` with per-frame pixel position of
   Head/Spine2/Hips/hands/feet + hand aim angle + depth, for attaching weapons/props to sprites.

`vendor/rig2sprites.py` is your file with three marked edits (`# armature_gen`): `main(argv)`, `--sockets`, `write_sockets`.

## Measured quality (selftest, Meshy operator character, vs. its own Mixamo rig & weights, 14 clips)
| variant | joint error (mean) | animated surface vs. reference (mean / p95) |
|---|---|---|
| as modelled (A-pose) | 1.1 cm | 2.2 / 5.1 cm |
| arms raised to T-pose | 1.1 cm | 2.5 / 5.8 cm |
| modelled facing -Z, shifted | 1.1 cm | 2.2 / 5.1 cm |
| units x100 (cm) | 1.1 cm | 2.3 / 5.2 cm |
| non-uniform proportions | 2.1 cm | (n/a) |
(character is 1.70 m tall.) Tested on ONE character plus these variants - treat other body types as untested.

## Assumptions / known limits
- Upright, standing humanoid, arms away from the torso, Y-up (glTF default). Quadrupeds/sitting poses: no.
- Hip height, shoulder width and elbow/knee are proportion-based (baggy gear hides the crotch), so extreme builds can
  be off by several cm - use `overrides`. Hands: fingers are laid out from a template, so mitten hands get approximate fingers.
- Skin weights are LBS with 4 influences; expect usual LBS artefacts at extreme poses. Not compared against any
  weights other than Mixamo's.
- Skeleton is always the Mixamo 65-bone one (names `mixamorig:*`).
