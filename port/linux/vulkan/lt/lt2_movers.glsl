// LT2_MOVERS.GLSL
//
// lt2, lane G's interface (xgpu_vulkan_lt2.h, docs/lt2.md): the probe grid of the still light, for a point off the
// structure (an object's, the reflections' hits on objects). Lane G owns it; the others include it read-only.

#ifndef LT2_MOVERS_GLSL
#define LT2_MOVERS_GLSL

// the still light at the point p for a receiver of normal n, E / pi, from the probe grid into e; false where the grid
// has none there (not made yet, or outside it). A stub until the lane writes it
bool lt2_probe_at(vec3 p, vec3 n, out vec3 e)
{
    e = vec3(0.0);
    return false;
}

#endif
