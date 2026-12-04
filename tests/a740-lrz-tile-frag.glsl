#version 450
/* Solid colour from the same push constant block as the vertex stage. */
layout(push_constant) uniform PC
{
   float z;
   vec4 color;
} pc;

layout(location = 0) out vec4 out_color;

void main()
{
   out_color = pc.color;
}
