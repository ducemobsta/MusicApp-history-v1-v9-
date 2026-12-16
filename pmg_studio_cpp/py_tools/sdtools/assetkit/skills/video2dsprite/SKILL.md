---
name: video2dsprite
description: >
  Turn a 2D character still into dense, smooth animation sprites (8/16/24/48-frame strips, grids,
  GIFs) via image-to-video, magenta chroma key, loop detection and normalisation. Optional
  denser-motion path that needs a backend with image_to_video and ffmpeg; prefer generate2dsprite for
  crisp production sheets.
---

# Video2dsprite

Convert a **base 2D character image** into **dense animation sprites**:

```text
base still → generate_video (in-place motion) → extract frames → chroma key → (detect one loop) → sample/normalise → strip / grid / GIF
```

## Capability gate (check first)

Call `capabilities`. This skill needs **both**:

- backend capability `image_to_video` (for `generate_video`), and
- `ffmpeg: true`.

If either is missing, stop and say so; offer `generate2dsprite` instead. If you already have a video file
(from anywhere), you can skip generation and start at `video_to_sprite`. Never fake motion with code-drawn frames.

| Use `generate2dsprite` when… | Use `video2dsprite` when… |
| --- | --- |
| Crisp pixel sheets, fixed grids, identity-critical heroes | Denser intermediate poses / smoother loops wanted |
| Attack/cast body sheets, prop packs, engine atlases | Experimenting with video-sourced run/walk/idle motion |
| Production default for most game sprites | User explicitly asks for video → frames → sprites |

Video softens pixels, drifts identity and leaves chroma fringes. Always QC; for production heroes prefer
`generate2dsprite` unless the video look is wanted.

## Tool map

| Step | Tool |
| --- | --- |
| Base still (new / from reference) | `generate_image` (+ `image=` to match an existing sprite) |
| Existing transparent sprite → magenta still | `composite_on_magenta` |
| Animate | `generate_video` |
| Extract + key + loop + export | `video_to_sprite` |
| Look at stills/frames/GIFs | `inspect_image`, `make_contact_sheet` |

## Parameters

- `subject`: character description or path to an existing still
- `action`: `run` | `walk` | `idle` | `attack` | custom motion phrase (also the output file prefix)
- `view`: usually `side`; `topdown` is harder - warn and keep the camera locked
- `duration`: `6` (default) or `10`
- `frame_counts`: default `"8,16,24,48"`; `cell_size` 128; `body_height` 100; `foot_y` 118
- `anchor`: `feet` (side locomotion) | `center`
- `cycle`: `auto` to find one seamless loop in a multi-cycle clip and sample only that
- background: solid `#FF00FF` (required for the chroma key)

## Agent rules

1. **Still → video, never text-to-video alone.** Make frame 1 a clean magenta still first, then `generate_video` from that still.
2. **In-place motion.** Treadmill-style run/walk facing a fixed direction; locked camera; no pan, zoom, orbit, background scroll or scene change.
3. **Solid magenta background** on the base and repeated in the video prompt.
4. **No invented art** from PIL/Canvas. Base art comes from `generate_image` or a user/local still; tools only postprocess.
5. **Do not put experimental output into the game** unless the user asks to integrate.
6. **Prefer one locomotion cycle for game use.** Dense sampling of a whole multi-cycle clip is fine for previews; for engine sheets use `cycle: auto` (12-16 frames) after visual QC.
7. Report the paths of video, cleaned frames, strips, grids and preview GIFs.

## Workflow

1. **Plan** - side-view run/walk loop → this skill. Multi-action hero kit → `generate2dsprite` per action. FX / projectiles / prop packs → `generate2dsprite`, not video.
2. **Base still** - full body visible, generous magenta margin, side view for run/walk, feet near the lower third, same art style as the project, no text/UI/second character. Existing sprite: `composite_on_magenta` (or `generate_image(image=…)` to restyle). Save as `<out>/base/<name>-base.png`; the prompt is saved beside it.
3. **Animate** - `generate_video` with the still, `duration` 6, `resolution` 480p unless asked otherwise. Prompt rules: `references/prompt-rules.md`.
4. **Process** - `video_to_sprite` (`video`, `output_dir`, `frame_counts`, `cell_size`, `body_height`, `foot_y`, `cycle`, `action`). Outputs `frames-raw/`, `frames-clean/`, `sprite/x<N>/sprite_01.png…`, `<action>-strip-N.png`, `<action>-grid-N.png`, `<action>-preview-N.gif`, `pipeline-meta.json` (includes the detected cycle: `start`, `end`, `closure_ratio`).
5. **QC** - open the preview GIF/contact sheet:
   - loops without a pop (check `cycle.closure_ratio`, ideally ≲1.5)
   - magenta gone (no pink blocks); fringe acceptable or re-run with a different `dist`
   - feet stay on a stable baseline; identity roughly stable; action stays in place
   - for game use pick one count (often 16 or 24) or the auto-detected single cycle
   If identity drifts or pixels are too soft, fall back to `generate2dsprite` and keep the video set only as motion reference.
6. **Deliver** paths only, unless asked to wire into a game. Do not modify game code unless requested.

Defaults: 6 s, side run in place facing right, export counts 8/16/24/48, cell 128², body ~100, feet y≈118, bg `#FF00FF`.

## Tradeoffs (tell the user once)

**Pros:** denser intermediates often feel smoother than 4-8 discrete generated poses.
**Cons:** softer pixels, identity drift, chroma fringe, a 6 s clip is not one perfect loop (hence `cycle: auto`), heavier assets.
Rule of thumb: 8→16→24 gains smoothness; 48 is usually diminishing returns; raw frames are for sampling, not for runtime.

## Resources

- `references/prompt-rules.md` - base still + video prompts
- `references/pipeline.md` - folder layout, ffmpeg, sampling strategy
- gamekit: `video_to_sprite` (`gamekit.video`)
