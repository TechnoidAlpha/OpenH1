// LT2_REFLECT_PIXEL.GLSL
//
// lt2, lane H: one pixel's reflection, the trace's (lt2_reflect_trace.comp, at the lighting's resolution) and the
// mirrors' (lt2_reflect_mirror_trace.comp, at the output's): its lobe (the surface's own roughness, widened by how much
// the shaded normal turns to the next pixels), its one ray along the mirror direction, the lobe in the cone and a
// miss's sky, the material's reflection scale, and the narrow suns' shine. Included after lt2_reflect.glsl.

#ifndef LT2_REFLECT_PIXEL_GLSL
#define LT2_REFLECT_PIXEL_GLSL

// a pixel as the reflection sees it: its point, geometric normal (toward the eye) and shaded normal, owner, guides'
// words, its next pixels' shaded normals (x, y; 0 none), its vis, its view's width in pixels, and the lighting's pixel
// it is at (the direct image's: its suns' visibility)
struct Lt2ReflectPixel
{
    vec3 p, n, shaded;
    uint owner;
    uvec4 guide;
    vec3 nx, ny;
    Lt2Vis seen;
    float width;
    ivec2 light_pixel;
};

// ---------- an object's reflection scale against its own surroundings
//
// A structure material's scale is measured on its own triangles (lt2_reflect_measure.comp: classic's term over the
// light it traces there). An object's is not: an object moves, and a model material's measured scale was its cube
// map's mean over the level's mean traced light, about 27 on b30, whose interiors pull that mean down, so a Warthog or
// a weapon in the sunlit outdoors reflected some 10 times classic (the maintainer's preview 0.1 over it). Here an
// object's reflection is lifted by its cube map's mean (classic's typical reflection, per unit of the albedo) over the
// mean light about the reflecting point (the probes' first harmonic there: the radiance's mean over the sphere, what a
// mirror at the point would see on average): classic's typical brightness against the light that surrounds it. Its
// material: the vis's hit's model material; on a miss (the vis misses a moving object, and is not taken for the
// first-person weapon at all), the level's typical model cube map's mean (the mean of the cube maps' means, the
// scale buffer's), the same every frame. The ceiling (lt2_reflect_scale_ceiling) as before.

// the level's typical cube map's mean, worked out by each group at its start (lt2_reflect_typical_begin, every thread
// before any returns): the mean of the cube maps' sphere means the scale buffer holds (LT2_SCALE_CUBE_MEANS, by slot)
shared float lt2_reflect_typical_sums[64], lt2_reflect_typical_counts[64];
float lt2_reflect_cube_typical = 0.0;
// (the debug views': how the pixel's scale was found, LT2_REFLECT_SCALE_*)
#define LT2_REFLECT_SCALE_STRUCTURE 0u
#define LT2_REFLECT_SCALE_MODEL 1u
#define LT2_REFLECT_SCALE_OBJECT_UNKNOWN 2u
#define LT2_REFLECT_SCALE_STRUCTURE_UNKNOWN 3u
#define LT2_REFLECT_SCALE_TABLE 4u
uint lt2_reflect_scale_kind = 0u;

void lt2_reflect_typical_begin()
{
    uint thread = gl_LocalInvocationIndex;
    float sum = 0.0, count = 0.0;
    for (uint slot = thread; slot < LT2_SCALE_RECORDS - LT2_SCALE_CUBE_MEANS; slot += 64u)
    {
        float mean = uintBitsToFloat(lt2_buffers[LT2_SCALE_BUFFER].words[LT2_SCALE_CUBE_MEANS + slot]);
        if (mean > 0.0 && !isinf(mean) && !isnan(mean))
        {
            sum += mean;
            count += 1.0;
        }
    }
    lt2_reflect_typical_sums[thread] = sum;
    lt2_reflect_typical_counts[thread] = count;
    barrier();
    float all_sum = 0.0, all_count = 0.0;
    for (uint k = 0u; k < 64u; k++)
    {
        all_sum += lt2_reflect_typical_sums[k];
        all_count += lt2_reflect_typical_counts[k];
    }
    lt2_reflect_cube_typical = all_count > 0.0 ? all_sum / all_count : 0.0;
}

// the mean light about the point p (the probes' first harmonic's luminance, Y0 l0: the radiance's mean over the
// sphere); 0 where the probes have none there
float lt2_reflect_surroundings(vec3 p, vec3 n)
{
    Lt2Harmonics h;
    if (!lt2_probe_harmonics(p, n, h))
        return 0.0;
    return max(lt2_luminance(LT2_PROBES_Y0 * h.l0), 0.0);
}

// the pixel's vis as the reflection takes it: the first-person weapon's not (as none found): its vis is found
// against the weapon's instances as last drawn, which a weapon that sways or bobs (the player moving) misses and one
// held still finds, so its material, and with it its reflection's scale and roughness, came and went with the
// camera's motion (the pistol dark while still, bright while moving). The weapon's reflection takes the level's scale
// and a mirror's roughness (an ORM map's from the guides as ever), the same every frame
Lt2Vis lt2_reflect_vis(Lt2ReflectPixel r)
{
    Lt2Vis v = r.seen;
    if (lt2_first_person(r.owner))
        v.kind = LT2_VIS_KIND_NONE;
    return v;
}

// the normal the reflection is about (the shaded one where the eye sees it, else the geometric one) and the eye's
// direction
vec3 lt2_reflect_normal(Lt2ReflectPixel r, out vec3 v)
{
    v = normalize(pass.camera[0].xyz - r.p);
    return dot(r.shaded, v) > 0.0 ? r.shaded : r.n;
}

// the lobe's alpha^2: the surface's own roughness (lt2_reflect_roughness), widened by the shaded normal's turn to
// the next pixels (specular antialiasing, Kaplanyan et al.), that at most 0.5
float lt2_reflect_alpha2(Lt2ReflectPixel r, vec3 normal)
{
    float roughness = lt2_reflect_roughness(r.guide, lt2_reflect_vis(r));
    float alpha2 = roughness * roughness * roughness * roughness;
    vec3 dx = dot(r.nx, r.nx) > 0.5 ? r.nx - normal : vec3(0.0), dy = dot(r.ny, r.ny) > 0.5 ? r.ny - normal : vec3(0.0);
    return alpha2 + min(0.5 * (dot(dx, dx) + dot(dy, dy)), 0.5);
}

// the pixel's reflected radiance (what the compose multiplies by the specular albedo); scale its material's
// reflection scale (lt2_reflect_scale.glsl); shine the narrow suns' highlight, per unit of the specular pass's albedo
vec3 lt2_reflect_pixel(Lt2ReflectPixel r, out float scale, out float shine)
{
    vec3 v;
    vec3 normal = lt2_reflect_normal(r, v), n = r.n;
    float alpha = max(sqrt(lt2_reflect_alpha2(r, normal)), 1.0e-3);

    // (one ray, the mirror direction about the shaded normal, at every roughness: no sample of the lobe, so nothing
    // that moves from frame to frame nor a fixed pattern of the lobe's strata for DLSS SR to keep. The lobe is in
    // its cone, which opens by it (the hit's textures read at the lobe's footprint, lt/indirect.glsl's mirror ray
    // that stands for a whole lobe), and in a miss's sky (lt2_sky_lobe). What a rough lobe's single ray does not
    // blur is the reflected geometry's edges and its light's changes across the lobe)
    vec3 l = reflect(-v, normal);
    if (dot(l, n) <= 0.0)
        l = reflect(-v, n);
    lt2_reflect_alpha = alpha;

    // (the ray's cone: the pixel's footprint, opening as the pixel's own and by the lobe it stands for)
    float wide = lt2_pixel_angle(r.width) * length(r.p - pass.camera[0].xyz);
    vec2 cone = vec2(wide, lt2_pixel_angle(r.width) + 4.0 * alpha);
    uint mask = lt2_first_person(r.owner) ? LT2_MASK_AO : LT2_MASK_REFLECTIONS;
    uint flags = pass.lane[LT2_LANE_REFLECT].z;
    float met;
    // (the material's reflection scale: classic's cube map's brightness over what the trace sees on this level; the
    // pixel's material from the vis's triangle. Not the suns' shine below: classic's highlight is its specular
    // passes', not the cube map's)
    // (the material table's in its place where it sets one: lane I's lt2_material.glsl)
    Lt2Vis seen = lt2_reflect_vis(r);
    uint material = seen.kind == LT2_VIS_KIND_NONE ? LT2_SCALE_NONE : lt2_scale_material(seen.mesh, seen.triangle);
    uint bits = material < LT2_SCALE_MATERIALS ? table.words[LT2_EVAL_WORDS(material) + 1u] : 0u;
    bool object = r.owner != 0u;
    vec3 traced = lt2_reflect_ray(r.p + n * lt2_ray_lift(wide), l, mask, cone, flags, met);
    float derived;
    if (object && (material >= LT2_SCALE_MATERIALS || (bits & 15u) == LT2_EVAL_CLASS_MODEL))
    {
        // (an object's: its cube map's mean over the mean light about it, above)
        uint slot = material < LT2_SCALE_MATERIALS ? table.words[LT2_EVAL_WORDS(material) + LT2_EVAL_CUBE_SLOT] : 0u;
        float cube = slot != 0u && slot < LT2_SCALE_RECORDS - LT2_SCALE_CUBE_MEANS ?
            uintBitsToFloat(lt2_buffers[LT2_SCALE_BUFFER].words[LT2_SCALE_CUBE_MEANS + slot]) : 0.0;
        lt2_reflect_scale_kind = cube > 0.0 ? LT2_REFLECT_SCALE_MODEL : LT2_REFLECT_SCALE_OBJECT_UNKNOWN;
        if (!(cube > 0.0))
            cube = lt2_reflect_cube_typical;
        // (no probes there: the traced reflection's own luminance, the lift then classic's mean itself)
        float about = lt2_reflect_surroundings(r.p + n * lt2_ray_lift(wide), n);
        if (!(about > 0.0))
            about = lt2_luminance(traced);
        derived = cube > 0.0 && about > 0.0 ? cube / about : 1.0;
    }
    else
    {
        lt2_reflect_scale_kind = seen.kind == LT2_VIS_KIND_NONE ? LT2_REFLECT_SCALE_STRUCTURE_UNKNOWN :
            LT2_REFLECT_SCALE_STRUCTURE;
        derived = seen.kind == LT2_VIS_KIND_NONE ? lt2_reflect_scale_default() : lt2_reflect_scale(material);
    }
    scale = material < LT2_SCALE_MATERIALS ? lt2_material_reflection_scale(material, derived) : derived;
    if (scale != derived)
        lt2_reflect_scale_kind = LT2_REFLECT_SCALE_TABLE;
    // (the derived scale lifts no higher than classic's brightest (lt2_reflect_scale_ceiling); the material table's,
    // where it sets one, is the maintainer's and taken as it is. scale out: the lift taken, for the views)
    vec3 radiance = scale == derived ? lt2_reflect_scaled(traced, scale, lt2_reflect_scale_ceiling(material)) :
        traced * scale;
    if (lt2_luminance(traced) > 0.0)
        scale = lt2_luminance(radiance) / lt2_luminance(traced);

    // (the narrow suns' shine at the pixel, by their visibility here (the direct image's a), at the lobe above: classic's
    // sun highlight is its specular lightmap pass's, by the specular colours and brightness, not the reflection's: so
    // apart from the reflected light, as radiance per unit of the specular pass's albedo, its luminance here (the
    // reflect image's alpha past 1) and the suns' hue put back by lt2_final (lt2_reflect_sun_hue), which the compose
    // multiplies by that albedo (lt/compose.frag). None where the compose finds no specular pass)
    shine = 0.0;
    if ((flags & LT2_REFLECT_SHINE) != 0u)
    {
        float visible = clamp(lt2_fetch(LT2_IMAGE_DIRECT, r.light_pixel).a, 0.0, 1.0);
        int suns = visible > 0.0 ? min(lt2_sun_count(), LT2_SUNS_MOST) : 0;
        for (int k = 0; k < suns; k++)
        {
            Lt2Light sun = lt2_sun(k);
            vec3 s = normalize(sun.position.xyz);
            float cosine = max(dot(normal, s), 0.0), diameter = 2.0 * sun.extent.x;
            if (cosine <= 0.0 || dot(n, s) <= 0.0 || diameter >= LT2_SUN_SHINE_WIDEST)
                continue;
            shine += lt2_luminance(sun.colour.rgb) *
                (cosine * visible * lt2_ggx_lobe(normal, v, s, min(alpha + 0.5 * diameter, 1.0)));
        }
        if (isnan(shine) || isinf(shine))
            shine = 0.0;
    }
    return any(isnan(radiance)) || any(isinf(radiance)) ? vec3(0.0) : max(radiance, vec3(0.0));
}

// ---------- a pixel at the output's resolution (the FULL slots; corners the output's: the mirrors')

// the ray through a pixel's middle at corners, its owner's projection (lt2_common.glsl's lt2_pixel_ray's)
vec3 lt2_reflect_full_ray(ivec2 pixel, uint owner, ivec4 corners)
{
    vec2 low = vec2(corners.xy), size = vec2(corners.zw) - low;
    vec2 screen = (vec2(pixel) + 0.5 - low) * 2.0 / size - 1.0;
    float t = lt2_first_person(owner) && pass.camera[2].w > 0.0 ? pass.camera[2].w : 1.0;
    return normalize(camera_ray(pass.camera[1].xyz, pass.camera[2].xyz, pass.camera[3].xyz, screen, t));
}

// the output pixel's surface (lt2_surface's from the FULL slots), its geometric normal toward the eye; false none
bool lt2_reflect_full_surface(ivec2 pixel, ivec4 corners, ivec2 size, out Lt2ReflectPixel r)
{
    uvec4 words = lt2_fetch_uint(LT2_IMAGE_FULL_INPUTS, pixel);
    r.guide = lt2_fetch_uint(LT2_IMAGE_FULL_GUIDES, pixel);
    r.n = lt2_unfold(unpackSnorm2x16(words.x));
    r.shaded = lt2_unfold(unpackSnorm2x16(r.guide.x));
    if (dot(r.shaded, r.shaded) < 0.5 || dot(r.shaded, r.n) < 0.0)
        r.shaded = r.n;
    r.owner = words.w;
    r.p = pass.camera[0].xyz + lt2_reflect_full_ray(pixel, r.owner, corners) * uintBitsToFloat(words.z);
    if (dot(r.n, pass.camera[0].xyz - r.p) < 0.0)
        r.n = -r.n;
    ivec2 last = min(corners.zw, size) - 1;
    r.nx = lt2_unfold(unpackSnorm2x16(lt2_fetch_uint(LT2_IMAGE_FULL_GUIDES, min(pixel + ivec2(1, 0), last)).x));
    r.ny = lt2_unfold(unpackSnorm2x16(lt2_fetch_uint(LT2_IMAGE_FULL_GUIDES, min(pixel + ivec2(0, 1), last)).x));
    r.width = float(corners.z - corners.x);
    // (the lighting's pixel it is in: its vis and its direct light's suns' visibility)
    vec2 at = (vec2(pixel) + 0.5 - vec2(corners.xy)) / vec2(corners.zw - corners.xy) *
        vec2(pass.corners.zw - pass.corners.xy) + vec2(pass.corners.xy);
    r.light_pixel = clamp(ivec2(floor(at)), pass.rectangle.xy, pass.rectangle.zw - 1);
    r.seen = lt2_vis_read(r.light_pixel);
    return (words.y & LT2_INPUT_PRESENT) != 0u && all(greaterThanEqual(pixel, corners.xy)) &&
        all(lessThan(pixel, corners.zw));
}

#endif
