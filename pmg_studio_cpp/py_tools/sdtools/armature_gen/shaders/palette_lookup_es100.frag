// OpenGL ES 2.0 / WebGL1 version of palette_lookup.frag (no #version line, no texelFetch).
// Needs: index texture as GL_LUMINANCE (or GL_ALPHA) 8-bit, palette texture RGBA8 256 x rows, both GL_NEAREST + CLAMP_TO_EDGE.
// Options: PALETTE_BLEND, HIT_FLASH, PREMULT_OUT (same meaning as the ES 3.0 file).  No BILINEAR / COLOR_CYCLE (needs integer ops).
#ifdef GL_FRAGMENT_PRECISION_HIGH
precision highp float;      // the index -> texel-centre maths below is not safe in mediump on some mobile GPUs
#else
precision mediump float;
#endif
varying vec2 vUV;
varying vec4 vColor;
uniform sampler2D uIndexTex;
uniform sampler2D uPalette;
uniform float uPaletteRow;
uniform float uPaletteRows;        // number of rows in the palette texture
#ifdef PALETTE_BLEND
uniform float uPaletteRowB;
uniform float uBlend;
#endif
#ifdef HIT_FLASH
uniform vec4 uFlash;
#endif

vec4 lookup(float idx, float row) {
    return texture2D(uPalette, vec2((idx + 0.5) / 256.0, (row + 0.5) / uPaletteRows));
}

void main() {
    float idx = floor(texture2D(uIndexTex, vUV).r * 255.0 + 0.5);
    vec4 c = lookup(idx, uPaletteRow);
#ifdef PALETTE_BLEND
    c = mix(c, lookup(idx, uPaletteRowB), uBlend);
#endif
#ifdef HIT_FLASH
    c.rgb = mix(c.rgb, uFlash.rgb, uFlash.a);
#endif
    c *= vColor;
    if (c.a < 0.004) discard;
#ifdef PREMULT_OUT
    c.rgb *= c.a;
#endif
    gl_FragColor = c;
}
