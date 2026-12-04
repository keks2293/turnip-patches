#version 450
/* Vertex stage for the renderpass workload of a740-candidates-bench.

 * One shader for every pass of the workload, with the position driven by the
 * vertex index (no vertex buffer) and the depth taken from a push constant, so a
 * single pipeline can place any number of overlapping quads at any depth. That is
 * the shape the LRZ and binning paths see in a shadow map: same pipeline, many
 * draws, depth coverage over the same pixels.

 * Two variants are compiled on purpose:
 *   a740-rp-vert.glsl      - writes gl_Position only;
 *   a740-rp-vert-vary.glsl - additionally writes four varyings that no fragment
 *                            stage of this workload reads.
 * The pair is the measurement instrument for docs/a740-code-audit-2026-12-01.md
 * section 11 (IR-1/IR-2): with a consumer stage present the unused outputs are
 * removed by nir_opt_varyings_bulk, with a depth-only pass (no fragment shader in
 * the create) they are not, because nir_opt_varyings_bulk's single-shader branch
 * returns without removing anything (nir_opt_varyings.c:6251-6266). Compare the
 * two with IR3_SHADER_DEBUG=disasm,vs: the END source count and the register
 * high-water of the VERT variant differ, the BVERT variant of both must not.
 */
layout(push_constant) uniform PC
{
   float z;
   vec4 color;
} pc;

void main()
{
   vec2 corners[3] = vec2[3](vec2(-1.0, -1.0), vec2(3.0, -1.0), vec2(-1.0, 3.0));
   gl_Position = vec4(corners[gl_VertexIndex], pc.z, 1.0);
}
