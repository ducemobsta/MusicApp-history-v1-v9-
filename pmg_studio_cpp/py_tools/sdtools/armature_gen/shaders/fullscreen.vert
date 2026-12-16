#version 300 es
// Full-screen triangle, no vertex buffer needed: glDrawArrays(GL_TRIANGLES, 0, 3) with any (empty) VAO bound.
// vUV = (0,0) bottom-left .. (1,1) top-right of the screen.
out vec2 vUV;
out vec4 vColor;
void main() {
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    vUV = p;
    vColor = vec4(1.0);
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
