#version 450
/* Blended fragment stage for RP_SHAPE=3.
 *
 * The point of this stage is what it does NOT do: it samples nothing and reads
 * no push constants, so the fragment cost per pixel is a constant and the only
 * thing that scales with the number of draws is the read-modify-write of the
 * colour attachment.  That is the condition under which the on-chip buffer is
 * supposed to pay for itself: in SYSMEM every blended fragment reads the
 * destination from memory and writes it back, in GMEM the destination lives in
 * tile memory and memory sees one load and one store per tile.
 *
 * alpha is 0.5 on purpose: SRC_ALPHA blending with alpha 1.0 or 0.0 lets the
 * blend unit skip the destination, which would silently turn this shape back
 * into an overwrite.
 */
layout(location = 0) out vec4 outColor;

void main()
{
   outColor = vec4(0.5, 0.4, 0.6, 0.5);
}
