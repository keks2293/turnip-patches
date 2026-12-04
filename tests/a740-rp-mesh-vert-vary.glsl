#version 450
/* Shape 4's case B arm: byte-for-byte a740-rp-mesh-vert.glsl plus four outputs
 * that no stage reads. The mesh pass is created without a fragment stage, so
 * nir_opt_varyings_bulk has no consumer to remove them for
 * (nir_opt_varyings.c:6252) and they stay in the hardware program.
 *
 * The arithmetic mirrors a740-rp-vert-vary.glsl: every value depends on the push
 * constant, so no earlier pass can fold the stores away and what is left in the
 * program is the cross-stage removal's business, not constant folding's.
 */
layout(push_constant) uniform PC
{
   float z;
   vec4 color;
} pc;

layout(location = 0) out vec4 v0;
layout(location = 1) out vec4 v1;
layout(location = 2) out vec4 v2;
layout(location = 3) out vec4 v3;

void main()
{
   uint tri = gl_VertexIndex / 3u;
   uint corner = gl_VertexIndex - (tri * 3u);

   uint cx = tri & 511u;
   uint cy = (tri >> 9) & 511u;

   const vec2 cell = vec2(2.0 / 512.0);
   vec2 origin = vec2(-1.0 + float(cx) * cell.x, -1.0 + float(cy) * cell.y);
   vec2 corners[3] = vec2[3](vec2(0.0), vec2(0.9, 0.0), vec2(0.0, 0.9));

   gl_Position = vec4(origin + corners[corner] * cell, pc.z, 1.0);

   v0 = pc.color;
   v1 = pc.color * 0.5f + vec4(gl_Position.xyxy);
   v2 = pc.color.brra;
   v3 = vec4(dot(pc.color, vec4(0.25f)));
}
