// LT2_GLOW_POINTS.GLSL
//
// lt2: where a self-lit triangle's drawn light is measured (lt/lt2_glow_measure.comp, lt/lt2_bake_glow_draw.comp,
// lt/lt2_bake_object_glow.comp, lt/lt2_lights_glow.comp). A glow's light is the mean of what its pixels draw, each
// pixel its maps' texels run through its combiners and taken to linear light. Those steps are not linear (the
// plasma's band about the map's alpha, the self-illumination by the base map, the 2.2 power), so the mean of the
// drawn pixels is not what a blurred map draws: a circuit's thin lit traces, read at a mip as wide as a quarter of
// the triangle, average to a dim grey that the power then crushes (Chillout's circuits measured 0.002 where they
// draw near white along their traces). So the points read the maps at their own texels (a footprint of none: the
// finest mip, as a pixel near the panel draws it), and there are enough of them, spread evenly (the R2 sequence:
// no grid to beat against a tiled map's), for their mean to be the drawn mean.
#ifndef LT2_GLOW_POINTS_GLSL
#define LT2_GLOW_POINTS_GLSL

#ifndef GLOW_SAMPLES
#define GLOW_SAMPLES 1024u
#endif
#define GLOW_FOOTPRINT vec2(0.0)

// the s'th point on a triangle, as barycentric (q.x, q.y): the unit square's R2 point folded onto its lower half
vec2 glow_point(uint s)
{
    vec2 q = fract(vec2(0.5) + float(s + 1u) * vec2(0.7548776662466927, 0.5698402909980532));
    return q.x + q.y > 1.0 ? 1.0 - q : q;
}

#endif
