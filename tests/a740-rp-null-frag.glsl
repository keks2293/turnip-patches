#version 450
/* No-op fragment stage.  Used only by the "shadow-nullps" case, where the
 * pipeline is created with this stage on purpose: it is the control for
 * a740-rp-vert-vary.glsl in the depth-only case.  With a consumer present the
 * cross-stage pass runs (two shaders are linked), so the four unused varyings
 * have to disappear from the VERT disassembly; in the true depth-only case
 * (no fragment stage in the create) they do not.
 */
void main()
{
}
