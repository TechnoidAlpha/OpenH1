// LT2_MOVERS.GLSL
//
// lt2, lane G's interface (xgpu_vulkan_lt2.h, docs/lt2.md): the probe grid of the still light, for a point off the
// structure (an object's, the reflections' hits on objects). Lane G owns it; the others include it read-only, after
// lt2_common.glsl. The grid's layout is lt2_probes.glsl's.

#ifndef LT2_MOVERS_GLSL
#define LT2_MOVERS_GLSL

#include "lt2_probes.glsl"

// the still light about the point p for a receiver of normal n as the probes' harmonics (blended), into h; false
// where the grid has none there. The finer cascade where p is well inside it, blended into the coarser over its last
// cells. held: each probe held to the lightmap under it (lt2_probes_cascade_as: an object's own light, lane G's movers);
// else as filled (the air's, the reflections', the effects': light the lightmap's level is not the measure of)
bool lt2_probe_harmonics_as(vec3 p, vec3 n, bool held, out Lt2Harmonics h)
{
    h = Lt2Harmonics(vec3(0.0), vec3(0.0), vec3(0.0), vec3(0.0));
    if (!lt2_probes_live())
        return false;
    Lt2Harmonics fine, coarse;
    float fine_weight, coarse_weight;
    bool has_fine = lt2_probes_cascade_as(0, p, n, held, fine, fine_weight);
    if (has_fine && fine_weight >= 1.0)
    {
        h = fine;
        return true;
    }
    bool has_coarse = lt2_probes_cascade_as(1, p, n, held, coarse, coarse_weight);
    if (has_fine && has_coarse)
        h = lt2_harmonics_mix(coarse, fine, fine_weight);
    else if (has_fine)
        h = fine;
    else if (has_coarse)
        h = coarse;
    return has_fine || has_coarse;
}

bool lt2_probe_harmonics(vec3 p, vec3 n, out Lt2Harmonics h)
{
    return lt2_probe_harmonics_as(p, n, false, h);
}

// the probes' harmonics at p as filled (not held), and the luminance of the lamps' part of their L0 (lt2_probes.glsl's
// lt2_probes_cascade_lamps), the cascades blended as lt2_probe_harmonics_as blends them (the air's light: lane D's
// lt2_lights_air.comp)
bool lt2_probe_harmonics_lamps(vec3 p, vec3 n, out Lt2Harmonics h, out float lamps)
{
    h = Lt2Harmonics(vec3(0.0), vec3(0.0), vec3(0.0), vec3(0.0));
    lamps = 0.0;
    if (!lt2_probes_live())
        return false;
    Lt2Harmonics fine, coarse;
    float fine_weight, coarse_weight, fine_lamps, coarse_lamps;
    bool has_fine = lt2_probes_cascade_lamps(0, p, n, false, fine, fine_weight, fine_lamps);
    if (has_fine && fine_weight >= 1.0)
    {
        h = fine;
        lamps = fine_lamps;
        return true;
    }
    bool has_coarse = lt2_probes_cascade_lamps(1, p, n, false, coarse, coarse_weight, coarse_lamps);
    if (has_fine && has_coarse)
    {
        h = lt2_harmonics_mix(coarse, fine, fine_weight);
        lamps = mix(coarse_lamps, fine_lamps, fine_weight);
    }
    else if (has_fine)
    {
        h = fine;
        lamps = fine_lamps;
    }
    else if (has_coarse)
    {
        h = coarse;
        lamps = coarse_lamps;
    }
    return has_fine || has_coarse;
}

// the still light at the point p for a receiver of normal n, E / pi, from the probe grid into e; false where the grid
// has none there (not made yet, or outside it)
bool lt2_probe_at(vec3 p, vec3 n, out vec3 e)
{
    Lt2Harmonics h;
    bool has = lt2_probe_harmonics(p, n, h);
    e = has ? lt2_harmonics_light(h, n) : vec3(0.0);
    return has;
}

#endif
