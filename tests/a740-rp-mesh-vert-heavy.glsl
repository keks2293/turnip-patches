#version 450
/* Shape 4's calibration arm: a740-rp-mesh-vert.glsl plus a fixed chain of FMAs.

 * A shape that shows no difference between two vertex stages means nothing until
 * something is known about how much it can see at all. This variant adds a known
 * amount of per-vertex ALU - 256 fmas in four independent chains - so the ratio
 * between this and a740-rp-mesh-vert.glsl turns gpu_ns into instructions: measured
 * delta per 256 instructions per vertex, which is what lets a smaller difference be
 * reported as a bound instead of as a shrug.

 * The chain's result is multiplied by pc.color.w, which the probe sets to 0.0, so
 * the drawn geometry is bit-identical to the base variant's: the extra work changes
 * vertex time and nothing else. The compiler cannot fold that multiplication away,
 * because a push constant is a runtime value; scripts/ir2-vs-cost.py confirms the
 * instructions are really in the program.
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

   uint cx = tri & 511u;
   uint cy = (tri >> 9) & 511u;

   const vec2 cell = vec2(2.0 / 512.0);
   vec2 origin = vec2(-1.0 + float(cx) * cell.x, -1.0 + float(cy) * cell.y);
   vec2 corners[3] = vec2[3](vec2(0.0), vec2(0.9, 0.0), vec2(0.0, 0.9));

   /* Seed from the vertex so the chain cannot be hoisted out of the vertex loop,
    * and step with push-constant values so nothing folds the chain to a constant.
    * Four independent accumulators on purpose: a single chain would be limited by
    * FMA latency rather than by ALU issue, and then the calibration number would
    * describe a shape no real vertex shader has.
    */
   float acc0 = float(tri & 63u);
   float acc1 = float(cx & 31u);
   float acc2 = float(cy & 31u);
   float acc3 = float(corner);
#pragma unroll
   for (int i = 0; i < 64; i++) {
      acc0 = fma(acc0, pc.color.x, pc.color.y);
      acc1 = fma(acc1, pc.color.x, pc.color.y);
      acc2 = fma(acc2, pc.color.x, pc.color.y);
      acc3 = fma(acc3, pc.color.x, pc.color.y);
   }

   gl_Position = vec4(origin + corners[corner] * cell,
                      pc.z + (acc0 + acc1 + acc2 + acc3) * pc.color.w, 1.0);
}
