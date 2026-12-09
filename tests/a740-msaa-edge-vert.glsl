#version 310 es
/* A rotated triangle, so that its edges cross the pixel grid diagonally.
 *
 * Partially covered pixels are the whole point: on a 4x target they hold one,
 * two or three covered samples out of four, which is what a resolve has to turn
 * into 64, 128 or 192 of 255. A resolve that reads a single sample per pixel
 * instead of averaging them can only produce 0 or 255, and no other probe in
 * this repository can tell the two apart, because a clear writes every sample of
 * a pixel with the same value.
 *
 * Positions are computed from gl_VertexIndex, so the probe needs no vertex
 * buffer and no descriptor set: one draw of three vertices and nothing to bind.
 */
void main()
{
   vec2 tri[3] = vec2[3](vec2(-0.62, -0.58), vec2(0.66, -0.50), vec2(0.04, 0.74));
   float a = radians(27.0);
   mat2 rot = mat2(cos(a), sin(a), -sin(a), cos(a));
   gl_Position = vec4(rot * tri[gl_VertexIndex], 0.0, 1.0);
}
