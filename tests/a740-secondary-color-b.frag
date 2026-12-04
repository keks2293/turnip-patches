#version 450
layout(push_constant) uniform Color {
   vec4 color;
};
layout(location = 0) out vec4 out_color;

void main()
{
   /* Same push-constant block, different shader: color.g/color.r swap. */
   out_color = vec4(color.g, color.r, color.b, color.a);
}
