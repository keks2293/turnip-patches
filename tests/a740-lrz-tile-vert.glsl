#version 450
/* Fullscreen triangle, depth taken from a push constant so one pipeline can
 * write any depth.  The vertex index picks the corners; no vertex buffer.
 */
layout(push_constant) uniform PC
{
   float z;
   vec4 color;
} pc;

void main()
{
   vec2 corners[3] = vec2[3](vec2(-1.0, -1.0), vec2(3.0, -1.0), vec2(-1.0, 3.0));
   gl_Position = vec4(corners[gl_VertexIndex], pc.z, 1.0);
}
