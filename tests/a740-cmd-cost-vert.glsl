#version 310 es
/* Pass-through vertex for the CPU-side record-cost bench: no inputs, no varyings,
 * so the pipeline the bench records against costs the driver what a draw costs with
 * nothing to set up around it.
 */
void main()
{
   gl_Position = vec4(0.0, 0.0, 0.0, 1.0);
}
