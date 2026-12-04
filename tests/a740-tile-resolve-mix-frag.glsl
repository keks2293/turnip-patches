#version 310 es
/* GLSL ES gives int/uint no default precision in a fragment shader, and this device runs an
 * unqualified one at 16 bits: measured, a 32-bit hash came out with its low half duplicated
 * (want 53847a61, got 7a617a61).  The hash below has to be bit-exact against the CPU, so the
 * precision is written out. */
precision highp int;
/* Later passes of the chain: read the texel the previous pass stored and mix it with the
 * coordinates and the iteration.  Reading the texel the pass is also writing keeps the
 * mapping identity, so the CPU can recompute the whole chain without knowing anything
 * about layouts or tiling.
 *
 * The texture is an integer format and is fetched with texelFetch, so no filtering and no
 * unorm round trip: whatever the previous pass resolved is what this pass sees.
 */
layout(push_constant) uniform Pc {
   uint iter;
   uint pad[3];
} pc;

/* GLSL ES has no default precision for samplers, so it has to be written out. */
layout(binding = 0) uniform highp usampler2D inTex;

layout(location = 0) out uvec4 outColor;

uint
hmix(uint v)
{
   v ^= v >> 16;
   v *= 0x7feb352du;
   v ^= v >> 15;
   v *= 0x846ca68bu;
   v ^= v >> 16;
   return v;
}

void main()
{
   ivec2 p = ivec2(gl_FragCoord.xy);
   uvec4 t = texelFetch(inTex, p, 0);
   uint vin = t.x | (t.y << 8u) | (t.z << 16u) | (t.w << 24u);
   uint v = hmix(vin ^ (pc.iter * 2654435761u) ^ (uint(p.x) * 7u) ^ (uint(p.y) * 13u));
   outColor = uvec4(v & 255u, (v >> 8) & 255u, (v >> 16) & 255u, (v >> 24) & 255u);
}
