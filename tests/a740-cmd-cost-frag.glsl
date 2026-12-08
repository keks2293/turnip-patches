#version 310 es
/* Constant-colour fragment for the CPU-side record-cost bench.  It reads a push
 * constant and a uniform buffer so the pipeline layout has both a push-constant range
 * and a descriptor set, which is what the record-cost kinds need to bind.
 *
 * GLSL ES gives fragment shaders no default float precision, so it is declared here;
 * without it glslang stops at the first float.
 */
precision highp float;

layout(location = 0) out vec4 out_color;

layout(push_constant) uniform Push {
   uint seed;
} pc;

layout(set = 0, binding = 0) uniform Ubo {
   uint value;
} ubo;

void main()
{
   out_color = vec4(float(pc.seed + ubo.value) / 255.0, 0.0, 0.0, 1.0);
}
