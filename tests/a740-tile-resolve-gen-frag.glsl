#version 310 es
/* GLSL ES gives int/uint no default precision in a fragment shader, and this device runs an
 * unqualified one at 16 bits: measured, a 32-bit hash came out with its low half duplicated
 * (want 53847a61, got 7a617a61).  The hash below has to be bit-exact against the CPU, so the
 * precision is written out. */
precision highp int;
/* First pass of the chain: writes a value derived only from (x, y, iteration), so the
 * expected contents of every image in the chain are recomputable on the CPU.  The
 * iteration enters the hash, which is what makes a stale resolve visible: contents left
 * over from a previous iteration cannot happen to be correct.
 */
layout(push_constant) uniform Pc {
   uint iter;
   uint pad[3];
} pc;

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
   uint v = hmix(uint(p.x) * 1973u + uint(p.y) * 9277u + pc.iter * 2654435761u + 1u);
   outColor = uvec4(v & 255u, (v >> 8) & 255u, (v >> 16) & 255u, (v >> 24) & 255u);
}
