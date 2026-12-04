#version 450
layout(triangles, equal_spacing, ccw) in;
layout(location = 0) in vec2 in_pos[];
layout(location = 0) out vec2 out_pos;

void main()
{
   out_pos = gl_TessCoord.x * in_pos[0] + gl_TessCoord.y * in_pos[1] +
             gl_TessCoord.z * in_pos[2];
   gl_Position = vec4(out_pos, 0.0, 1.0);
}
