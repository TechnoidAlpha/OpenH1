// LT2_STILL.GLSL
//
// lt2, lane C's interface (xgpu_vulkan_lt2.h, docs/lt2.md): the bake read at a point of the structure, for the
// kernels that light a hit (the reflections', the probes'). Lane C owns it; the others include it read-only.

#ifndef LT2_STILL_GLSL
#define LT2_STILL_GLSL

// the still light at barycentrics bary of the structure's triangle triangle (mesh: the hit's mesh record), for a
// receiver of interpolated normal n and shaded normal s: E / pi into e, as the still image has it; false where the bake
// holds none of it (not yet whole, or not the structure). A stub until the lane writes it
bool lt2_still_at(uint mesh, uint triangle, vec3 bary, vec3 n, vec3 s, out vec3 e)
{
    e = vec3(0.0);
    return false;
}

#endif
