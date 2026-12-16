#version 300 es
// Palette lookup for indexed sprite atlases made with `armature_gen pack --indexed N` (OpenGL ES 3.0 / WebGL2 / GL 3.3 core
// with the #version line changed).  The atlas stores palette INDICES (R8 texture, <name>_atlas_N_index.png); the colour comes
// from a 256-wide palette texture with one row per palette (<name>_palettes.png), so one sheet serves every recolour.
//
// Textures (both: GL_NEAREST, GL_CLAMP_TO_EDGE, NO mipmaps, glPixelStorei(GL_UNPACK_ALIGNMENT, 1) for the R8 upload):
//   uIndexTex  R8      atlas page, value = palette index, 0 = transparent
//   uPalette   RGBA8   256 x rows
// Options - enable with #define at the top (or glsl defines in your shader loader):
//   PALETTE_BLEND   mix row uPaletteRow with row uPaletteRowB by uBlend  (fade between team colours / damage tint)
//   COLOR_CYCLE     rotate indices uCycleLo..uCycleHi by uCycleShift     (classic palette animation: water, glow, neon)
//   HIT_FLASH       mix the colour towards uFlash.rgb by uFlash.a        (damage flash, selection highlight)
//   BILINEAR        smooth scaling / rotation: look up the 4 nearest texels and blend the COLOURS (not the indices)
//   PREMULT_OUT     output premultiplied alpha (use glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA))
//   NO_DISCARD      do not discard fully transparent pixels (needed if you read alpha for something else)
// highp is mandatory in ES 3.0 fragment shaders and needed: with mediump (fp16 on many phones) the texel-coordinate maths
// (uv * atlas size) has only ~1/8 texel precision on a 400+ px atlas and the lookups land on the wrong texels.
precision highp float;
precision highp int;
in vec2 vUV;
in vec4 vColor;
out vec4 outColor;

uniform highp sampler2D uIndexTex;
uniform highp sampler2D uPalette;
uniform float uPaletteRow;         // 0 = base palette, 1.. = variants (order of --variants)
#ifdef PALETTE_BLEND
uniform float uPaletteRowB;
uniform float uBlend;              // 0 = row A, 1 = row B
#endif
#ifdef COLOR_CYCLE
uniform int uCycleLo;              // first / last palette index of the cycled range (inclusive)
uniform int uCycleHi;
uniform int uCycleShift;           // advance by this many entries (use floor(time * speed))
#endif
#ifdef HIT_FLASH
uniform vec4 uFlash;               // rgb = flash colour, a = amount 0..1
#endif

int indexAt(ivec2 t) {
    ivec2 sz = textureSize(uIndexTex, 0);
    t = clamp(t, ivec2(0), sz - 1);
    int i = int(texelFetch(uIndexTex, t, 0).r * 255.0 + 0.5);
#ifdef COLOR_CYCLE
    if (i >= uCycleLo && i <= uCycleHi) {
        int n = uCycleHi - uCycleLo + 1;
        i = uCycleLo + ((i - uCycleLo + uCycleShift) % n + n) % n;
    }
#endif
    return i;
}

vec4 paletteColor(int idx) {
    vec4 a = texelFetch(uPalette, ivec2(idx, int(uPaletteRow + 0.5)), 0);
#ifdef PALETTE_BLEND
    vec4 b = texelFetch(uPalette, ivec2(idx, int(uPaletteRowB + 0.5)), 0);
    a = mix(a, b, uBlend);
#endif
    return a;
}

void main() {
    vec2 size = vec2(textureSize(uIndexTex, 0));
    vec4 c;
#ifdef BILINEAR
    vec2 p = vUV * size - 0.5;
    ivec2 t0 = ivec2(floor(p));
    vec2 f = p - vec2(t0);
    vec4 c00 = paletteColor(indexAt(t0));
    vec4 c10 = paletteColor(indexAt(t0 + ivec2(1, 0)));
    vec4 c01 = paletteColor(indexAt(t0 + ivec2(0, 1)));
    vec4 c11 = paletteColor(indexAt(t0 + ivec2(1, 1)));
    c00.rgb *= c00.a; c10.rgb *= c10.a; c01.rgb *= c01.a; c11.rgb *= c11.a;      // blend premultiplied: no halos
    c = mix(mix(c00, c10, f.x), mix(c01, c11, f.x), f.y);
    c.rgb = c.a > 0.0 ? c.rgb / c.a : vec3(0.0);
#else
    c = paletteColor(indexAt(ivec2(floor(vUV * size))));
#endif
#ifdef HIT_FLASH
    c.rgb = mix(c.rgb, uFlash.rgb, uFlash.a);
#endif
    c *= vColor;
#ifndef NO_DISCARD
    if (c.a < 0.004) discard;
#endif
#ifdef PREMULT_OUT
    c.rgb *= c.a;
#endif
    outColor = c;
}
