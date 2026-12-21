#version 310 es
/* Constant-colour fragment for the MSRTSS record-cost bench: no push constants,
 * no descriptors, so the recorded draw needs no state beyond the pipeline bind.
 * GLSL ES gives fragment shaders no default float precision, so it is declared
 * here; without it glslang stops at the first float.
 */
precision highp float;

layout(location = 0) out vec4 out_color;

void main()
{
   out_color = vec4(1.0, 0.0, 0.0, 1.0);
}