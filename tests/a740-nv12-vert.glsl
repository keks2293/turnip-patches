#version 310 es
/* Fullscreen triangle: the sampling arm has to read every texel of the NV12
 * plane exactly once, so the geometry is the cheapest thing that covers the
 * render area. */
void main()
{
   vec2 pos = vec2(float((gl_VertexIndex << 1) & 2), float(gl_VertexIndex & 2));
   gl_Position = vec4(pos * 2.0 - 1.0, 0.0, 1.0);
}
