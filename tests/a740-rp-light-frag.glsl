#version 450
/* Lighting pass fragment stage: reads the G-buffer through a sampler2D array,
 * plus a uniform buffer bound with a *dynamic* offset.
 *
 * The dynamic offset is the point - it puts every bind of this pipeline through
 * the dynamic-descriptor block of tu_bind_descriptor_sets(), which is audit
 * item PS-5 (layout offsets re-summed per bind, copied size a per-command-
 * buffer high-water mark).
 *
 * Sampling rather than input attachments because dynamic rendering has no input
 * attachments: VkPipelineRenderingCreateInfo (vulkan_core.h, header 341) has
 * only color/depth/stencil format arrays, no pInputAttachmentFormats.
 *
 * tex[]: 0..3 the G-buffer, 4 the lighting result (read by
 * a740-rp-tonemap-frag, not here).
 */
layout(push_constant) uniform PC
{
   float z;
   vec4 color;
} pc;

layout(set = 0, binding = 0) uniform sampler2D tex[5];

layout(set = 0, binding = 1, std140) uniform Params
{
   vec4 light_dir;
   vec4 light_color;
} params;

layout(location = 0) out vec4 out_color;

void main()
{
   ivec2 p = ivec2(gl_FragCoord.xy);
   vec4 n = texelFetch(tex[0], p, 0);
   vec4 a = texelFetch(tex[1], p, 0);
   vec4 d = texelFetch(tex[2], p, 0);
   float m = texelFetch(tex[3], p, 0).r;

   float ndl = max(dot(normalize(n.xyz * 2.0f - 1.0f), params.light_dir.xyz),
                   0.0f);
   out_color = vec4(a.rgb * params.light_color.rgb * (ndl + m) + d.rgb * 0.1f,
                    1.0f);
}
