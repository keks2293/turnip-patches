#version 310 es
/* Compute for the CPU-side record-cost bench: writes one word so nothing is optimised
 * away, and takes a storage buffer so the compute pipeline layout has a descriptor set
 * to bind.
 */
layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0) buffer Out {
   uint data[];
} out_buf;

void main()
{
   out_buf.data[0] = gl_GlobalInvocationID.x;
}
