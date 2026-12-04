#version 310 es
/* NV12 luma-plane fetch: one texelFetch per pixel, so a pass reads plane 0 of
 * the image exactly once.  Written into a color attachment so the result cannot
 * be optimised away.  R8_UNORM is the canonical sample view for the NV12 luma
 * plane. */
precision highp float;
precision highp int;

layout(binding = 0) uniform mediump sampler2D uY;

layout(location = 0) out vec4 outColor;

void main()
{
   ivec2 p = ivec2(gl_FragCoord.xy);
   outColor = vec4(texelFetch(uY, p, 0).r, 0.0, 0.0, 1.0);
}
