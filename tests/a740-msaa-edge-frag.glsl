#version 310 es
/* Flat white, no blending and no inputs: every sample a fragment covers gets
 * exactly 255, so a pixel's resolved value is coverage divided by four and
 * nothing else can explain an intermediate byte.
 */
precision highp float;

layout(location = 0) out vec4 outColor;

void main()
{
   outColor = vec4(1.0, 1.0, 1.0, 1.0);
}
