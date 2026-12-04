#version 450
/* G-buffer fragment stage: four colour outputs, depth already written by the
 * earlier depth-only pass.  This is the pass whose VkRenderingInfo repeats
 * byte-identically every frame, which is what the PS-1 signature memo in
 * docs/a740-code-audit-2026-12-01.md section 10 has to recognise, and whose
 * blend/rast/ds draw states are rebuilt on every begin (PS-7).
 */
layout(push_constant) uniform PC
{
   float z;
   vec4 color;
} pc;

layout(location = 0) out vec4 g0;
layout(location = 1) out vec4 g1;
layout(location = 2) out vec4 g2;
layout(location = 3) out vec4 g3;

void main()
{
   vec2 uv = gl_FragCoord.xy * (1.0 / 1024.0);
   g0 = pc.color;
   g1 = vec4(uv, 0.0f, 1.0f);
   g2 = vec4(fract(uv.xyx), 1.0f);
   g3 = vec4(0.5f);
}
