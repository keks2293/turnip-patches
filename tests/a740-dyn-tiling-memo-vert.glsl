#version 310 es
/* One triangle that covers the whole framebuffer, from gl_VertexIndex: no vertex
 * attributes and no vertex buffer, so a pass with it is only ever about coverage.
 */
void main()
{
   vec2 p = vec2(-1.0, -1.0);
   if (gl_VertexIndex == 1)
      p.x = 3.0;
   else if (gl_VertexIndex == 2)
      p.y = 3.0;
   gl_Position = vec4(p, 0.0, 1.0);
}
