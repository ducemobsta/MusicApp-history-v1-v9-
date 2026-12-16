#version 300 es
// Full-screen "cartoon / comic" post effect for a 3D or 2.5D scene rendered to a texture (OpenGL ES 3.0 / WebGL2).
// Draw it with fullscreen.vert.  Pipeline per pixel:
//   1. ink edges  : Sobel on the scene's luminance, thickness uInk px
//   2. cel bands  : luminance quantised to uLevels steps (soft edge uBandSoft), hue kept
//   3. saturation : uSat (> 1 = "pop")
//   4. palette    : optional snap to a fixed palette (define PAL_SNAP, uPal[], uPalCount)
//   5. halftone   : shadow areas get a rotated dot grid (comic print look) tinted uHalfTint
//   6. paper      : optional film/paper grain (define PAPER)
//   7. ink colour on top of the edges
// Switch stages off with #define NO_EDGE / NO_POSTERIZE / NO_HALFTONE.  Use the same values as the CPU version in
// vendor/cartoon_post.py so a video rendered offline (sprite2video --cartoon) matches the game.
precision highp float;
precision highp int;
in vec2 vUV;
in vec4 vColor;
out vec4 outColor;

uniform sampler2D uScene;      // RGBA8, GL_NEAREST or LINEAR, same size as the screen
uniform float uLevels;         // cel bands (4)
uniform float uBandSoft;       // 0 = hard steps, 0.5 = smooth (0.06)
uniform float uBandFloor;      // darkest band brightness as a fraction of white, so shadows stay colourful not black (0.35)
uniform float uSat;            // saturation multiplier (1.25)
uniform float uInk;            // outline thickness in pixels (1.0)
uniform float uEdgeLo;         // Sobel magnitude where the line starts / is fully dark (0.45 / 0.90; a luminance step D gives 4*D)
uniform float uEdgeHi;
uniform vec3  uInkColor;       // (0.05, 0.04, 0.08)
uniform float uHalfPeriod;     // halftone cell size in pixels (6)
uniform float uHalfAngle;      // degrees (45)
uniform float uHalfStart;      // darkness (0..1) where dots begin (0.5)
uniform float uHalfAmt;        // how strongly the dots darken (0.55)
uniform vec3  uHalfTint;       // colour multiplied into the dots (0.25, 0.20, 0.45)
#ifdef PAPER
uniform float uPaper;          // grain amplitude (0.05)
#endif
#ifdef PAL_SNAP
uniform int  uPalCount;
uniform vec3 uPal[32];
#endif

float lum(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }

float lumAt(ivec2 p, ivec2 sz) {
    return lum(texelFetch(uScene, clamp(p, ivec2(0), sz - 1), 0).rgb);
}

void main() {
    ivec2 sz = textureSize(uScene, 0);
    ivec2 ip = ivec2(gl_FragCoord.xy);
    vec4 src = texelFetch(uScene, ip, 0);
    vec3 c = src.rgb;
    float l = lum(c);

    float edge = 0.0;
#ifndef NO_EDGE
    int k = max(1, int(uInk + 0.5));
    float tl = lumAt(ip + ivec2(-k,  k), sz), t = lumAt(ip + ivec2(0,  k), sz), tr = lumAt(ip + ivec2(k,  k), sz);
    float ml = lumAt(ip + ivec2(-k,  0), sz),                                   mr = lumAt(ip + ivec2(k,  0), sz);
    float bl = lumAt(ip + ivec2(-k, -k), sz), b = lumAt(ip + ivec2(0, -k), sz), br = lumAt(ip + ivec2(k, -k), sz);
    float gx = (tr + 2.0 * mr + br) - (tl + 2.0 * ml + bl);
    float gy = (tl + 2.0 * t + tr) - (bl + 2.0 * b + br);
    edge = smoothstep(uEdgeLo, uEdgeHi, sqrt(gx * gx + gy * gy));
#endif

    float lq = l;
#ifndef NO_POSTERIZE
    float x = l * uLevels;
    lq = (floor(x) + smoothstep(0.5 - uBandSoft, 0.5 + uBandSoft, fract(x))) / uLevels;
    c = clamp(c * ((uBandFloor + (1.0 - uBandFloor) * lq) / max(l, 0.02)), 0.0, 1.0);
#endif

    float g = lum(c);
    c = clamp(mix(vec3(g), c, uSat), 0.0, 1.0);

#ifdef PAL_SNAP
    float best = 1e9;
    vec3 pick = c;
    for (int i = 0; i < 32; i++) {
        if (i >= uPalCount) break;
        vec3 d = c - uPal[i];
        float dd = dot(d, d);
        if (dd < best) { best = dd; pick = uPal[i]; }
    }
    c = pick;
#endif

#ifndef NO_HALFTONE
    float a = radians(uHalfAngle);
    vec2 p = gl_FragCoord.xy;
    vec2 rp = vec2(cos(a) * p.x + sin(a) * p.y, -sin(a) * p.x + cos(a) * p.y) / uHalfPeriod;
    float r = length(fract(rp) - 0.5);
    float hd = clamp(((1.0 - lq) - uHalfStart) / (1.0 - uHalfStart), 0.0, 1.0);
    float radius = 0.7071 * sqrt(hd);
    float aa = 0.5 / uHalfPeriod;
    float dots = (1.0 - smoothstep(radius - aa, radius + aa, r)) * smoothstep(0.0, 0.05, hd);
    c = mix(c, c * uHalfTint, dots * uHalfAmt);
#endif

#ifdef PAPER
    float n = fract(sin(dot(gl_FragCoord.xy, vec2(12.9898, 78.233))) * 43758.5453);
    c *= 1.0 + (n - 0.5) * uPaper;
#endif

    c = mix(c, uInkColor, edge);
    outColor = vec4(clamp(c, 0.0, 1.0), src.a) * vColor;
}
