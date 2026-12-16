# Shaders

All GLSL here compiles and runs in OpenGL ES 3.2 (Mesa llvmpipe) via `python -m armature_gen shadertest <atlas.json>`
(palette shaders vs a numpy reference, plus a GL-vs-CPU comparison for the cartoon pass). **Not yet run on a phone GPU** -
see "Precision" below for the one thing that differed from what I expected.

| file | what |
|---|---|
| `fullscreen.vert` | full-screen triangle from `gl_VertexID`, no buffers (`glDrawArrays(GL_TRIANGLES,0,3)` with an empty VAO) |
| `sprite.vert` | quad with `aPos`, `aUV` (atlas UVs), `aColor` tint, `uMVP` |
| `palette_lookup.frag` | ES 3.0 / WebGL2 palette lookup for indexed atlases - options below |
| `palette_lookup_es100.frag/.vert` | ES 2.0 / WebGL1 version (nearest only: `PALETTE_BLEND`, `HIT_FLASH`, `PREMULT_OUT`) |
| `cartoon_post.frag` | full-screen cartoon pass: ink edges, cel bands, saturation, optional palette snap, halftone shadows, paper grain |
| `gl_check.py`, `selftest_palette.py` | headless GLES harness used for the tests (needs libEGL + libGLESv2; developer tool) |

## Palette lookup
Produce the data with `python -m armature_gen pack sprites/ -o atlas/ --name hero --palette-colors pop --variants "red=0,blue=200"`:

* `hero_atlas_0_index.png` - 8-bit grey PNG, pixel value = palette index (0 = transparent). **Use this one for the GPU**: loaders such as
  stb_image expand a paletted PNG (`hero_atlas_0.png`) to RGBA and lose the indices. Load with 1 component -> `GL_R8`.
* `hero_palettes.png` - 256 x rows RGBA, row 0 = base palette, then one row per `--variants` name (order in `hero_atlas.json -> indexed.palette_sheet.rows`).

```cpp
glPixelStorei(GL_UNPACK_ALIGNMENT, 1);                         // R8 rows are not 4-byte aligned
glBindTexture(GL_TEXTURE_2D, idxTex);
glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, w, h, 0, GL_RED, GL_UNSIGNED_BYTE, indexPixels);
glBindTexture(GL_TEXTURE_2D, palTex);
glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 256, rows, 0, GL_RGBA, GL_UNSIGNED_BYTE, palPixels);
// both textures: GL_NEAREST min+mag, GL_CLAMP_TO_EDGE, NO mipmaps
glUniform1i(uIndexTex, 0);  glUniform1i(uPalette, 1);  glUniform1f(uPaletteRow, 2.0f);   // 2 = third palette = a recolour
```
Options (put `#define NAME` at the top of the shader, or add it to your loader's define list):

| define | extra uniforms | effect |
|---|---|---|
| `PALETTE_BLEND` | `uPaletteRowB`, `uBlend` | fade between two palettes (team colour change, damage tint) |
| `COLOR_CYCLE` | `uCycleLo`, `uCycleHi`, `uCycleShift` | rotate a range of palette entries over time (water, neon, glow) |
| `HIT_FLASH` | `uFlash` (rgb + amount) | flash towards a colour |
| `BILINEAR` | - | smooth scaling/rotation: 4 palette lookups blended as premultiplied colours (no index blending, no halos) |
| `PREMULT_OUT` | - | premultiplied output (`glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA)`) |
| `NO_DISCARD` | - | keep fully transparent pixels |

Sprite placement: for frame `{tile, ox, oy}` of a clip, the tile rectangle `tiles[tile] = {page,x,y,w,h}` is drawn at
`cell_origin + (ox, oy)`; UVs are `x/pageW ...`. Directions with `flip: true` use the stored direction's tile with U reversed.

## Cartoon post pass
Render the scene to a texture, then draw `fullscreen.vert` + `cartoon_post.frag`. Defaults (match `vendor/cartoon_post.py`):

| uniform | default | |
|---|---|---|
| `uLevels` / `uBandSoft` / `uBandFloor` | 4 / 0.06 / 0.35 | cel bands, band edge softness, darkest band (keeps shadows coloured) |
| `uSat` | 1.25 | saturation ("pop" = 1.6) |
| `uInk`, `uEdgeLo`, `uEdgeHi`, `uInkColor` | 1 px, 0.45, 0.90, (0.05,0.04,0.08) | outline thickness / Sobel thresholds / colour |
| `uHalfPeriod`, `uHalfAngle`, `uHalfStart`, `uHalfAmt`, `uHalfTint` | 6 px, 45, 0.5, 0.55, (0.25,0.2,0.45) | halftone dots in shadows |
| `PAPER` + `uPaper` | 0.05 | grain; `PAL_SNAP` + `uPal[32]`, `uPalCount` | snap to a fixed palette |

Looks: edit the uniforms, or use the offline presets (`comic`, `cel`, `noir`, `pop`, `ink` in `vendor/cartoon_post.py`) as starting values.
Edges come from the picture's luminance, so detailed textures also get lines; if you have a depth/ID buffer, ink from that instead.

## Precision
Declare `precision highp float` in the palette shader: with `mediump` (fp16 on many phones, and on Mesa here) the maths `uv * atlasSize`
only resolves about 1/8 texel on a 400+ px atlas and lookups land on the wrong texels. The tests caught this; the files already use highp.
