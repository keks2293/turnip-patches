#version 310 es
/* Solid colour from a push constant, one byte per component, so each pass writes a
 * value the readback can tell from every other pass.
 *
 * GLSL ES gives fragment shaders no default float precision, so it is declared here;
 * without it glslang stops at the first float.
 */
precision highp float;

layout(location = 0) out vec4 out_color;

layout(push_constant) uniform Push {
   uvec4 color;
} pc;

void main()
{
   out_color = vec4(pc.color) / 255.0;
}
