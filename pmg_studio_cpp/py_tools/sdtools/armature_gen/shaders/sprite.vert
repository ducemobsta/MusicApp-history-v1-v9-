#version 300 es
// Sprite / atlas-tile quad.  aUV are texture coordinates INTO THE ATLAS PAGE (tile x,y,w,h from <name>_atlas.json divided
// by the page size).  uMVP maps your sprite quad (cell origin + tile offset, in your world/pixel units) to clip space.
// aColor = per-sprite tint (white = none); it is multiplied in by the fragment shaders.
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aUV;
layout(location = 2) in vec4 aColor;
uniform mat4 uMVP;
out vec2 vUV;
out vec4 vColor;
void main() {
    vUV = aUV;
    vColor = aColor;
    gl_Position = uMVP * vec4(aPos, 0.0, 1.0);
}
