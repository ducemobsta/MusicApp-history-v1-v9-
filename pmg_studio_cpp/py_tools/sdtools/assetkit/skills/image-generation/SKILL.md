---
name: image-generation
description: >
  How to use the generate_image / generate_video tools well: which route to use, when to build a
  visual with code instead, prompt craft, verification loop, reference-first handling of real
  people, factual grounding, asset consistency, failure handling. Load whenever generating or
  editing an image or video is on the table.
---

# Image & video generation

Generation goes through your configured backend. Call `capabilities` once to see what it supports; a
missing capability returns `unsupported_capability` (say so - do not fake it).

| Tool | Route | Needs backend capability |
|---|---|---|
| `generate_image` (no `image`/`images`) | new image from text | `text_to_image` |
| `generate_image` with `image` | edit / restyle / keep identity of **one** source | `image_to_image` |
| `generate_image` with `images` (2+) | compose from several references | `reference_to_image` |
| `generate_video` | animate **one** still | `image_to_video` |
| `inspect_image` | facts + a preview PNG to look at | - |

Rule of thumb: **no refs → text; one ref → image; 2+ refs → references.** Every output is a workspace
file; its prompt is saved next to it as `<name>.prompt.txt`. Use only paths the tools returned; never
invent a path. To *look* at a result, call `inspect_image` and attach its `preview` to your vision input.
A reference handoff is a **file path in the `image`/`images` argument** - a filename mentioned in the
prompt text, or an image that is merely visible in the conversation, is not a visual input.

## Build accurate visuals with code, not the image model

Image models are unreliable at exact text, numbers and structure: they garble words, invent numbers,
draw chart bars that match no data, point arrows nowhere. When a result must have specific text, data or
structure right (charts, labelled diagrams, tables, screens with real copy, wordmarks), construct it with
code (HTML/CSS render, SVG, a plotting library) where you control the content. Use the image model when
only the look matters (illustrations, characters, scenes, textures, decorative art). *Exception for games:*
sprites, maps and tiles are generated art - see `generate2dsprite`, `generate2dmap`, `game-asset-core`.

## Verify discrete accuracy (loop)

1. Produce the result. 2. Inspect the actual output and confirm every word, number, label and structural
detail, and that nothing overlaps, clips or runs off-canvas. 3. If wrong: garbled text / broken layout from
a model → rebuild in code rather than re-prompting; code layout overlaps → re-lay-out with auto layout;
otherwise one targeted `generate_image(image=…)` edit. 4. Finish only when the discrete content is right,
or tell the user it could not be made accurate.

## Core principles

1. **You own the prompt.** If the user supplied a detailed prompt, use it verbatim. Otherwise front-load the subject; give mood, composition, lighting, style as strong high-level direction; write natural prose, not keyword tags; describe positively rather than with negative prompts; for edits describe only what changes. Aim for 2-5 sentences, in the order subject → action/pose → setting → style → composition → lighting/mood → key details.
2. **Reference-first for real people.** Never use text-only generation for a named real person or group (including face swaps, posters, cartoons, editorial depictions). Obtain a real reference image on disk (best: a user upload) and edit from it; never produce non-consensual, sexualized or minor-involving likenesses. No suitable reference → ask the user for one.
3. **Ground facts first.** If any part depends on a real-world fact, brand/product, place, event or "latest/top" result, look it up with a web search tool *if you have one* before generating and put the verified details into the prompt. Don't write vague placeholders like "the current president". No search tool → say what you could not verify.
4. **Reuse a base for consistency.** For a recurring character/object/setting, generate one base, keep its path, and pass it as `image` for every variation. Don't regenerate a recurring subject from scratch (see `game-character-consistency`).
5. **Handle failures gracefully.** On a safety/moderation block, stop: do not retry or paraphrase to evade the filter; tell the user and offer a different direction. For other `backend_error`s retry once, then report. If a reference is weak or a result off-target, say so and ask for an upload or redirect rather than silently iterating.
6. **Plan multi-step work.** Sequence the steps; parallelise only generations belonging to the same step.
7. **Review at the end.** Confirm the intended generations ran and match the ask.
8. **Don't assume tool behaviour.** Don't invent parameters, return values or capabilities.

## Prompt hints

- Match `aspect_ratio` to use: `1:1` avatar/icon/tile, `9:16` phone/story, `16:9` banner/video frame/stage canvas, `3:4`/`4:3` portraits/cards. Supported values depend on the backend.
- Video: prefer short shots; one clear subject and one simple motion; for a complex source keep the subject fixed and move only the camera; present-tense 1-2 sentences; don't loop the same clip unless asked.
- Game assets have their own pipelines (`generate2dsprite`, `video2dsprite`, `generate2dmap`) with magenta-background rules - follow those instead of generic hints.

## Failure modes to avoid

- Passing a list as `image` (use `images`, 2+ entries) or `images` with one entry (use `image`).
- Inventing a filesystem path the tool never returned.
- Running chroma/ffmpeg steps on a path that was never generated.
- Re-prompting a text-garbling model instead of building the text in code.
