#version 450
/* Same as a740-rp-vert.glsl except that it also writes four varyings.  No
 * fragment stage of this workload reads any of them: the depth-only passes have
 * no fragment shader at all and the colour passes use a740-rp-gbuf-frag /
 * a740-rp-light-frag, which only need gl_FragCoord.
 */
layout(push_constant) uniform PC
{
   float z;
   vec4 color;
} pc;

layout(location = 0) out vec4 v0;
layout(location = 1) out vec4 v1;
layout(location = 2) out vec4 v2;
layout(location = 3) out vec4 v3;

void main()
{
   vec2 corners[3] = vec2[3](vec2(-1.0, -1.0), vec2(3.0, -1.0), vec2(-1.0, 3.0));
   gl_Position = vec4(corners[gl_VertexIndex], pc.z, 1.0);

   /* Kept live by their own arithmetic so a naive DCE cannot fold the stores
    * before the cross-stage pass has had its say: the value depends on the push
    * constant, which the compiler cannot prove to be a constant.
    */
   v0 = pc.color;
   v1 = pc.color * 0.5f + vec4(gl_Position.xyxy);
   v2 = pc.color.brra;
   v3 = vec4(dot(pc.color, vec4(0.25f)));
}
