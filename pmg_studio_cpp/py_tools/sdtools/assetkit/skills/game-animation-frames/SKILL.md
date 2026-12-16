---
name: game-animation-frames
description: >
  Motion laws, loop rules and the flip test for game animation assets (walk/run cycles, attacks,
  idles, FX, sheets). Doctrine only: execute through generate2dsprite or video2dsprite. Load for
  anything that moves.
---

# Animation Frames — video-first

The image generator draws poses; the VIDEO generator understands motion —
leg alternation, arc continuity, cloth and fire dynamics come free because
video must animate them. So don't ask the image model to imagine
mid-motion poses: animate the base and harvest real frames.

## Execution (read first)

This skill is **doctrine** (motion laws, loop QC, when to use video). Execute through the pipeline skills,
not a freeform ffmpeg harvest or an invented keyable `#hex` background.

| Step | Do this |
| --- | --- |
| Production sprites / fixed grids | `generate2dsprite` - solid **`#FF00FF`** sheets, `process_sprite_sheet`, `qc_sprite_sheet` |
| Denser locomotion from video | `video2dsprite` - magenta base still → `generate_video` → `video_to_sprite` (`cycle: auto` finds one seamless loop) |
| Keyable background | Always **`#FF00FF`** (required by the chroma key) |
| Numeric loop check | `qc_sprite_sheet` reports `loop_closure_ratio` (last→first jump ÷ typical step) and frozen frames; still do the visual flip test with `make_contact_sheet` |

## Default pipeline (intent)

1. **Base frame.** Subject in neutral/starting pose, full style words, side /
   game-appropriate view, **solid `#FF00FF` background** (chroma key). game-asset-core defaults apply.
2. **Animate.** `generate_video` from the base: one clear motion, in place,
   static camera ("the knight walks in place, side view, camera locked",
   6s). Keep the shot simple — one subject, one motion. Prefer running this
   through **`video2dsprite`** so harvest + chroma are consistent.
3. **Harvest + clean.** Use **`video2dsprite`** scripts (not ad-hoc
   `ffmpeg -i … fps=12` alone). Magenta flood-fill / despill lives there;
   do not re-key with a different flat `#hex` unless you leave the magenta
   pipeline entirely.
4. **Select.** Pick frames that (a) capture the motion's distinct phases and
   (b) LOOP — the sequence's end must flow back into its start. Don't force
   a count: if the motion reads best with 8, 10, or 12 frames, deliver that
   many (more frames = smoother in-engine). For a cycle, select one full
   period using motion landmarks (foot contacts, wing extremes, flame peaks).
5. **Package.** Deliver frames in play order (zero-padded names) and/or a
   sheet per game-asset-core rules (uniform cells, no dividers) — or the
   transparent strips/grids emitted by **`video2dsprite`** /
   **`generate2dsprite`**. State the intended fps.

Fall back to keyframe-by-keyframe `generate_image` (still on `#FF00FF` when
postprocessing with the sprite scripts) only when video fails the motion
(rare: very stylized poses, single dramatic keyframes) — and then plan
phases yourself and obey the laws below. Prefer **`generate2dsprite`** for
crisp production multi-frame grids.

## Motion laws (verify against these, whatever the pipeline)

- Cycles loop; alternating gaits spend half the period mirrored.
- Continuity: limbs, props, anatomy, effects move on continuous paths —
  nothing teleports, vanishes, or duplicates between adjacent frames.
- Physics reads in stills: airborne shows air, anticipation compresses,
  follow-through overshoots; effects stay anchored to their origin unless
  the request moves them.
- Energy matches the ask: idle/subtle means barely-different frames.

## Verify — the flip test

View the final frames strictly in order and narrate the motion; check
loop closure explicitly (last→first). A hedge in your narration is a
failed frame. The video pipeline usually passes this on the first try —
that's why it's the default.
