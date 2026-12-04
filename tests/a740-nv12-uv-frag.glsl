#version 310 es
/* NV12 chroma-plane fetch: one texelFetch per pixel of the half-resolution
 * plane 1, so a pass reads the whole chroma plane exactly once.  turnip maps
 * NV12 plane 1 to PIPE_FORMAT_R8G8_UNORM (tu_image.cc:61), so the matching
 * sample view is R8G8_UNORM: .r is the U byte and .g is the V byte of each
 * 16-bit sample, so the check compares both bytes of every sample. */
precision highp float;
precision highp int;

layout(binding = 0) uniform mediump sampler2D uUV;

layout(location = 0) out vec4 outColor;

void main()
{
   ivec2 p = ivec2(gl_FragCoord.xy);
   vec2 uv = texelFetch(uUV, p, 0).rg;
   outColor = vec4(uv, 0.0, 1.0);
}
