#version 450

/* The rm/nir-offset-wrap gate: 64 stores at element indices 2^29+1024+k.
 * uvec2[] has stride 8, so index * stride passes 2^32 at k = -1024 and the
 * byte offset the store must land at is (index * 8) mod 2^32 = 8192 + 8k.
 * Without the 32-bit wrap kept on the shifted term, offset_shift lowers the
 * address to the unwrapped 2^32-class offset, robust buffer access drops the
 * store, and the buffer stays zero. */

layout(local_size_x = 64) in;

layout(set = 0, binding = 0) buffer Data {
   uvec2 elems[];
} data;

void main() {
   uint k = gl_GlobalInvocationID.x;
   if (k >= 64u)
      return;
   data.elems[0x20000400u + k] = uvec2(0x00001000u + k, 0x0b160000u + k);
}
