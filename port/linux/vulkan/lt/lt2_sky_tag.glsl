// LT2_SKY_TAG.GLSL
//
// lt2: the sky's light as the lightmap tool lit the level, the sky tag's dome (its outdoor ambient) and its wide fills
// in the tool's units (port/linux/game/lt_lights_build.c's lt_suns), not the sky map of the sky as drawn
// (lt/sky.glsl), which the tool never saw. Its lights are in the bake's lamps' buffer (xgpu_vulkan_lt2_bake.c's
// lt2_bake_list_suns), bound for every lt2 kernel once the bake has a lattice. The radiance a ray that leaves the
// scene brings back to the still world's light: the bake's gather (lt/lt2_bake.comp), lane G's probes
// (lt/lt2_probes_fill.comp) and lt2's reference (lt/lt2_reference.comp), one rule for the still surfaces and the
// objects among them; and the air's (lane D's air past the probes and lane V's reference, by its mean over the sphere:
// xgpu_vulkan_lt2_sky_tag_mean), so that the air the probes light and the air past them have one sky. What a ray
// shows as the sky (the reflections) stays the drawn sky's.
// After lt2_common.glsl.

#ifndef LT2_SKY_TAG_GLSL
#define LT2_SKY_TAG_GLSL

// the lamps' buffer (lt/lt2_bake.glsl's LT2_BAKE_LAMPS_BUFFER): its header (w the sky's lights' count), the suns, then
// the sky's lights
#define LT2_SKY_TAG_BUFFER (LT2_BUFFER_OWN_STILL + 1)
#define LT2_BAKE_SUNS 8u
#define LT2_BAKE_SKY_AT (4u + LT2_BAKE_SUNS * 16u)
#define LT2_BAKE_SKY_MOST 8u
#define LT2_SKY_TAG_PI 3.14159265358979323846

uint lt2_sky_tag_word(uint at)
{
    return lt2_buffers[LT2_SKY_TAG_BUFFER].words[at];
}

float lt2_sky_tag_float(uint at)
{
    return uintBitsToFloat(lt2_sky_tag_word(at));
}

vec4 lt2_sky_tag_vec4(uint at)
{
    return vec4(lt2_sky_tag_float(at), lt2_sky_tag_float(at + 1u), lt2_sky_tag_float(at + 2u),
        lt2_sky_tag_float(at + 3u));
}

// the sky's lights (after the suns, 8 words each: the unit axis toward it and the cosine of its half angle, the dome's
// -2, the whole sphere; its radiance, E / pi's unit, and the chance the fills' draw takes it), their count in the
// header's w
uint lt2_sky_tag_count()
{
    return min(lt2_sky_tag_word(3u), LT2_BAKE_SKY_MOST);
}

// the sky's radiance along d (unit) where a ray leaves the scene: the dome's everywhere (the tool's uniform sky), each
// fill's within its disk
vec3 lt2_sky_tag(vec3 d)
{
    vec3 l = vec3(0.0);
    uint count = lt2_sky_tag_count();
    for (uint k = 0u; k < count; k++)
    {
        uint at = LT2_BAKE_SKY_AT + k * 8u;
        vec4 axis = lt2_sky_tag_vec4(at);
        if (dot(d, axis.xyz) >= axis.w)
            l += lt2_sky_tag_vec4(at + 4u).rgb;
    }
    return l;
}

// the density over the sphere at d (unit) of the fills' draw (lt2_sky_tag_sample): each fill's chance over its disk's
// solid angle where d is in it; 0 where no fill is (the dome's chance is 0: the cosine ray samples it as well as any)
float lt2_sky_tag_pdf(vec3 d)
{
    float pdf = 0.0;
    uint count = lt2_sky_tag_count();
    for (uint k = 0u; k < count; k++)
    {
        uint at = LT2_BAKE_SKY_AT + k * 8u;
        vec4 axis = lt2_sky_tag_vec4(at);
        float chance = lt2_sky_tag_float(at + 7u);
        if (chance > 0.0 && axis.w > -1.0 && dot(d, axis.xyz) >= axis.w)
            pdf += chance / (2.0 * LT2_SKY_TAG_PI * (1.0 - axis.w));
    }
    return pdf;
}

// a direction drawn from the sky's fills: one by its chance (u.x), then uniformly over its disk; its density
// (lt2_sky_tag_pdf: every fill's disk it is in), 0 where there is no fill
vec3 lt2_sky_tag_sample(vec2 u, out float pdf)
{
    pdf = 0.0;
    uint count = lt2_sky_tag_count(), chosen = LT2_BAKE_SKY_MOST, last = LT2_BAKE_SKY_MOST;
    float sum = 0.0, from = 0.0, chosen_chance = 0.0;
    for (uint k = 0u; k < count; k++)
    {
        float chance = lt2_sky_tag_float(LT2_BAKE_SKY_AT + k * 8u + 7u);
        if (!(chance > 0.0) || !(lt2_sky_tag_float(LT2_BAKE_SKY_AT + k * 8u + 3u) > -1.0))
            continue;
        last = k;
        if (chosen == LT2_BAKE_SKY_MOST && u.x < sum + chance)
        {
            chosen = k;
            from = sum;
            chosen_chance = chance;
        }
        sum += chance;
    }
    // (the chances' sum a float's hair under 1: the last fill's)
    if (chosen == LT2_BAKE_SKY_MOST)
    {
        if (last == LT2_BAKE_SKY_MOST)
            return vec3(0.0, 0.0, 1.0);
        chosen = last;
        chosen_chance = lt2_sky_tag_float(LT2_BAKE_SKY_AT + last * 8u + 7u);
        from = sum - chosen_chance;
    }
    vec4 axis = lt2_sky_tag_vec4(LT2_BAKE_SKY_AT + chosen * 8u);
    float x = clamp((u.x - from) / chosen_chance, 0.0, 0.99999994);
    float sign = axis.z >= 0.0 ? 1.0 : -1.0, a = -1.0 / (sign + axis.z), m = axis.x * axis.y * a;
    vec3 t = vec3(1.0 + sign * axis.x * axis.x * a, sign * m, -sign * axis.x);
    vec3 b = vec3(m, sign + axis.y * axis.y * a, -axis.y);
    float c = 1.0 - x * (1.0 - axis.w), s = sqrt(max(1.0 - c * c, 0.0)), phi = 2.0 * LT2_SKY_TAG_PI * u.y;
    vec3 d = normalize(t * (s * cos(phi)) + b * (s * sin(phi)) + axis.xyz * c);
    pdf = lt2_sky_tag_pdf(d);
    return d;
}

#endif
