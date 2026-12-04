#version 450
layout(location = 0) in vec2 pos;
layout(location = 0) out vec2 out_pos;

void main()
{
   out_pos = pos;
   gl_Position = vec4(pos, 0.0, 1.0);
}
