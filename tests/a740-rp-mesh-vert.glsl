#version 450
/* Vertex-heavy, raster-light vertex stage: a740-rp-bench shape 4.

 * The other shapes place full-screen quads, so their vertex stage runs three
 * times per draw and any vertex-stage cost is invisible by construction. This one
 * derives a ~2 pixel triangle per group of three vertices from gl_VertexIndex, over a
 * fixed 512x512 cell grid, so vertexCount is the workload and the fragment work
 * stays a rounding error. It is the instrument for anything that prices per-vertex
 * work: audit IR-2 (dead outputs in a pipeline with no consumer) and, later, any
 * claim about vertex-stage ALU or precision.

 * Used in a pipeline created with no fragment stage, which is IR-2's case B, and
 * in its control a740-rp-mesh-vert-vary.glsl, which additionally writes four
 * outputs nothing reads. Compare the two compiled VERT programs with
 * scripts/ir2-vs-cost.py.
 */
layout(push_constant) uniform PC
{
   float z;
   vec4 color;
} pc;

void main()
{
   uint tri = gl_VertexIndex / 3u;
   uint corner = gl_VertexIndex - (tri * 3u);

   /* 512 columns, rows above them: a row-major walk so consecutive triangles are
    * neighbours, which is what real shadow geometry looks like. */
   uint cx = tri & 511u;
   uint cy = (tri >> 9) & 511u;

   const vec2 cell = vec2(2.0 / 512.0);
   vec2 origin = vec2(-1.0 + float(cx) * cell.x, -1.0 + float(cy) * cell.y);
   vec2 corners[3] = vec2[3](vec2(0.0), vec2(0.9, 0.0), vec2(0.0, 0.9));

   gl_Position = vec4(origin + corners[corner] * cell, pc.z, 1.0);
}
