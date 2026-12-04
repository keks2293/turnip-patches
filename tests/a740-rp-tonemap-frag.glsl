#version 450
/* Tonemap pass: reads the lighting result (tex[4] of the shared sampler2D
 * array) and writes the frame's last attachment. Depth is absent here, which
 * gives the workload one pass whose draw states differ from all the others -
 * relevant to PS-7, where a per-subpass rebuild is only worth memoising if the
 * resulting bytes really do repeat.
 */
layout(push_constant) uniform PC
{
   float z;
   vec4 color;
} pc;

layout(set = 0, binding = 0) uniform sampler2D tex[5];

layout(location = 0) out vec4 out_color;

void main()
{
   ivec2 p = ivec2(gl_FragCoord.xy);
   vec3 c = texelFetch(tex[4], p, 0).rgb;
   out_color = vec4(c / (1.0f + c), 1.0f) + pc.color * 0.0f;
}
