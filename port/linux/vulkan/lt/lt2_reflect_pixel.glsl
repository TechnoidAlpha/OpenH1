// LT2_REFLECT_PIXEL.GLSL
//
// lt2, lane H: one pixel's reflection, the trace's (lt2_reflect_trace.comp, at the lighting's resolution) and the
// mirrors' (lt2_reflect_mirror_trace.comp, at the output's): its lobe (the surface's own roughness, widened by how much
// the shaded normal turns to the next pixels), its one ray along the mirror direction, the lobe in the cone and a
// miss's sky, the material's reflection scale, and the narrow suns' shine. Included after lt2_reflect.glsl.

#ifndef LT2_REFLECT_PIXEL_GLSL
#define LT2_REFLECT_PIXEL_GLSL

#include "lt2_weather_surface.glsl"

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
    // (its own pixel, in the specular albedo's image at its resolution: the lighting's, or the output's where full)
    ivec2 pixel;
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
#define LT2_REFLECT_SCALE_ANCHORED 5u
uint lt2_reflect_scale_kind = 0u;
// (the debug views': the anchor's classic term and content ratio at the pixel, lt2_reflect_anchored)
vec3 lt2_reflect_anchor_classic = vec3(0.0);
float lt2_reflect_anchor_content = 0.0;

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
// camera's motion (the pistol dark while still, bright while moving). Its reflection's material, scale and
// roughness are its draw's, from the guides (lt2_reflect_material), the same every frame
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

// ---------- the anchor: each pixel's reflection as strong and as tinted as classic's there
//
// The traced reflection shows the real surroundings; Halo's art says how much of them each surface sends back, and in
// what colour: classic's reflection pass is the cube map's texel along the pixel's reflected direction through the
// material's own combiners (lt2_reflect_scale.glsl's lt2_scale_classic_at, per unit of the compose's specular albedo).
// A per-level scale (the materials' scales, below) keeps the level's mean and loses each surface's: a50's Covenant metal
// sent back 4.6 times its still light, b30's shut door panel shone 2 to 3 stops over classic, and the Covenant crates,
// whose purple is their cube map's, reflected the brown hall.
// So where the pixel's material has a cube map, its reflection is classic's term there times what the trace sees that
// the cube does not:
//     reflection = classic(d) x traced(d) / mean of traced over the surface about the pixel
// the mean over the pixels of the same material within LT2_ANCHOR_REACH lighting pixels (lt2_reflect_anchor.comp,
// after the trace), so that over each surface, a door, a crate's face, a stretch of floor, the reflection is as bright
// and as tinted as classic's, and within it the traced content, a window's sky, a lamp, a wall's edge, a shadow, is the
// variation about classic's. The ratio in luminance (at most LT2_ANCHOR_CONTENT_MOST either way) and in colour (each
// channel's share against the mean's, at most LT2_ANCHOR_HUE_MOST either way, its luminance kept): a red lamp seen in
// a grey hall stays red. (The light the surface itself receives (its still light), or the probes' light along d, as
// the measure of what its reflections see on average, were tried first: both are another quantity than the traced
// reflection, and a50's far door, whose lightmap is dark and which reflects the lit antechamber, came out 3 stops over
// classic at the ratio's most.) Not anchored: a material with no cube map (a dynamic mirror: its traced reflection is
// classic's own second view), one whose material is not known (no vis, no draw's: lt2_reflect_material), one the
// material table gives a scale (the maintainer's, as it is). A model's material is its draw's, the first-person
// weapon's too.
// The trace writes classic's term to the reflect image and the traced radiance, its ray and lobe and the material to
// the lane's traced image (LT2_REFLECT_TRACED); the anchor kernel takes the mean there and the lobe's estimate (below,
// the content's confidence), multiplies the reflect image by their ratio, and keeps the mean (LT2_REFLECT_AROUND),
// which the mirrors at the output's resolution take their ratio against.
#define LT2_ANCHOR_CONTENT_MOST 4.0
#define LT2_ANCHOR_HUE_MOST 2.0

// the content ratio of a traced reflection against the mean of its surface's (above): luminance and colour
vec3 lt2_reflect_content(vec3 traced, vec3 mean, out float content)
{
    float seen = lt2_luminance(traced), around = lt2_luminance(mean);
    content = 1.0;
    if (!(around > 1.0e-7))
        return vec3(1.0);
    content = clamp(seen / around, 1.0 / LT2_ANCHOR_CONTENT_MOST, LT2_ANCHOR_CONTENT_MOST);
    vec3 hue = vec3(1.0);
    if (seen > 1.0e-7)
    {
        hue = clamp((traced / seen) / max(mean / around, vec3(1.0e-3)), vec3(1.0 / LT2_ANCHOR_HUE_MOST),
            vec3(LT2_ANCHOR_HUE_MOST));
        hue /= max(lt2_luminance(hue), 1.0e-3);
    }
    vec3 ratio = content * hue;
    return any(isnan(ratio)) || any(isinf(ratio)) ? vec3(1.0) : ratio;
}

// (the trace's: the anchored pixel's traced radiance, ray direction and material, for the lane's traced image; the
// mirrors' at the output's resolution set lt2_reflect_full, and take their ratio against the surface's mean at once)
vec3 lt2_reflect_anchor_traced = vec3(0.0), lt2_reflect_anchor_direction = vec3(0.0, 0.0, 1.0);
uint lt2_reflect_anchor_material = LT2_SCALE_NONE;
bool lt2_reflect_full = false;

// The content's confidence. The trace casts one ray a pixel, along the mirror direction, at every roughness: the ray
// stands for the pixel's whole lobe. Where the lobe is a mirror's, the ray is what the pixel reflects; where it is
// wide, the ray is one sample of it, and its departure from the lobe's mean is the sample's, not content the surface
// shows. Taken as the content, it drew d40's rough bumped engine-room floor (a dark room, a few lit things above it)
// as hard contour lines: each bump's slope turned its one ray from a lit ceiling to a dark pipe, and the ratio swung
// over its whole range from pixel to pixel, brighter and bluer on the whole than classic's smooth sheen. So the
// anchor kernel (lt2_reflect_anchor.comp) takes the content as the lobe's own estimate: the rays of its window (the
// surface's about the pixel) each weighed by the pixel's lobe at its direction, the GGX distribution at the half
// angle between that ray's direction and the pixel's own, over its peak. A mirror's lobe weighs no ray but its own
// (its content as traced: a lamp's sharp image); a wide one averages the rays it covers, and the more of the window's
// rays fall within it, the nearer its content is to the surface's mean, its ratio to 1: classic's term, the lobe's
// own in classic.
// The lane's traced image (LT2_REFLECT_TRACED, RGBA32 uint): x the traced radiance's r and g (halves), y its b and the
// lobe's alpha, z the ray's direction (octahedral), w the material plus 1 (0 not anchored)
uvec4 lt2_reflect_traced_pack(vec3 traced, float alpha, vec3 d, uint material)
{
    return uvec4(packHalf2x16(traced.rg), packHalf2x16(vec2(traced.b, alpha)), packSnorm2x16(lt2_scale_fold(d)),
        material + 1u);
}

// a traced image's texel: false where it is not anchored (or its radiance is not finite)
bool lt2_reflect_traced_unpack(uvec4 words, out vec3 traced, out float alpha, out vec3 d, out uint material)
{
    vec2 rg = unpackHalf2x16(words.x), ba = unpackHalf2x16(words.y);
    traced = vec3(rg, ba.x);
    alpha = ba.y;
    d = lt2_unfold(unpackSnorm2x16(words.z));
    material = words.w - 1u;
    return words.w != 0u && !any(isnan(traced)) && !any(isinf(traced));
}

// the pixel's lobe (GGX alpha) at a ray of direction d, the pixel's own ray own, over its peak: the GGX distribution at
// the half angle between them (its cosine squared (1 + d.own) / 2), alpha^4 / (cos^2 (alpha^2 - 1) + 1)^2
float lt2_reflect_lobe_weight(float alpha, vec3 own, vec3 d)
{
    float a2 = alpha * alpha, c2 = clamp(0.5 * (1.0 + dot(own, d)), 0.0, 1.0);
    float denominator = c2 * (a2 - 1.0) + 1.0;
    return a2 * a2 / max(denominator * denominator, 1.0e-12);
}

// A model's reflection in classic (rasterizer_xbox_models.c, its v1) is scaled by the object's reflection tint
// (object_lights.c's build_distant_lights: the ground's diffuse texel and the lightmap's under the object, averaged
// over its samples and eased) and its distance fade (reflection_fraction). Both are in the draw's own v1, which the
// material pass takes as the specular albedo (material_draw.frag), as classic's combiners take it: the anchored term
// here is the cube's texel alone, as classic's stage 4 has it.

// The structure's reflection in classic is darkened in its lightmap's shade, which the material pass's albedo does not
// hold either (the light's, not the material's: lt/material.glsl): before the reflection pass, which blends by the
// framebuffer's alpha (D3DBLEND_DESTALPHA, D3DBLEND_ONE), rasterizer_xbox_environment.c's
// _reflection_lightmap_mask_draw multiplies that alpha (its write the alpha alone, D3DBLEND_DESTALPHA, D3DBLEND_ZERO)
// by its combiners' lerp(s, 1, L): L the lightmap's texel as the pass samples it (bilinear, Halo's gamma) dotted
// with c0 (0x80, 0xB0, 0x50) / 255, clamped, and s the shader's lightmap brightness scale (the evaluation record's
// word 25, uploaded as real_alpha_to_pixel32's 8 bits), where s is under 1 and the lightmap is there. The factor,
// linear: lerp(s, 1, L)^2.2; 1 where there is no mask
#define LT2_EVAL_LIGHTMAP_BRIGHTNESS_SCALE 25u

float lt2_reflect_lightmap_mask(uint at, Lt2Vis seen)
{
    float s = uintBitsToFloat(table.words[at + LT2_EVAL_LIGHTMAP_BRIGHTNESS_SCALE]);
    vec3 e;
    if (!(s < 1.0) || seen.kind != LT2_VIS_KIND_STRUCTURE || seen.mesh != pass.lane[LT2_LANE_STILL].z ||
        !lt2_still_lightmap_at(seen.mesh, seen.triangle, seen.bary, e))
        return 1.0;
    s = round(clamp(s, 0.0, 1.0) * 255.0) / 255.0;
    vec3 texel = pow(e, vec3(1.0 / 2.2));
    float l = clamp(dot(texel, vec3(128.0, 176.0, 80.0) / 255.0), 0.0, 1.0);
    return pow(clamp(mix(s, 1.0, l), 0.0, 1.0), 2.2);
}

// the anchored reflection along l (normal the shaded normal) of a material, traced the traced radiance per unit of the
// albedo, its vis seen, its point p: classic's term (the trace's, its ratio the anchor kernel's), or at the output's
// resolution classic's term by the ratio against the surface's mean at the lighting's pixel light_pixel (classic's
// alone where none is known); false where the material has no cube map in the atlas
bool lt2_reflect_anchored(uint material, Lt2Vis seen, ivec2 light_pixel, vec3 p, vec3 normal, vec3 l, vec3 traced,
    out vec3 radiance)
{
    radiance = traced;
    vec3 view = normalize(camera_axis(pass.camera[1].xyz, pass.camera[2].xyz, pass.camera[3].xyz));
    vec3 classic;
    if (!lt2_scale_classic_at(material, l, normal, view, classic))
        return false;
    // (the structure's: the reflection lightmap mask, classic's darkening of it in the lightmap's shade; a model's
    // tint and fade are its albedo's, above)
    uint at = LT2_EVAL_WORDS(material), bits = table.words[at + 1u];
    if ((bits & 15u) == LT2_EVAL_CLASS_ENVIRONMENT)
        classic *= lt2_reflect_lightmap_mask(at, seen);
    lt2_reflect_anchor_classic = classic;
    lt2_reflect_anchor_traced = max(traced, vec3(0.0));
    lt2_reflect_anchor_direction = l;
    lt2_reflect_anchor_material = material;
    radiance = classic;
    if (lt2_reflect_full)
    {
        vec4 mean = lt2_fetch(LT2_REFLECT_AROUND, light_pixel);
        if (mean.a > 0.0)
            radiance = classic * lt2_reflect_content(traced, mean.rgb, lt2_reflect_anchor_content);
    }
    return true;
}

// the narrow suns' shine at the pixel, per unit of the specular pass's albedo (below)
float lt2_reflect_shine(Lt2ReflectPixel r, vec3 normal, vec3 n, vec3 v, float alpha, uint flags)
{
    float shine = 0.0;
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
    return shine;
}

// the pixel's reflected radiance (what the compose multiplies by the specular albedo); scale its material's
// reflection scale (lt2_reflect_scale.glsl); shine the narrow suns' highlight, per unit of the specular pass's albedo
vec3 lt2_reflect_pixel(Lt2ReflectPixel r, out float scale, out float shine)
{
    vec3 v;
    vec3 normal = lt2_reflect_normal(r, v), n = r.n;
    float alpha = max(sqrt(lt2_reflect_alpha2(r, normal)), 1.0e-3);
    Lt2Vis seen = lt2_reflect_vis(r);
    uint material = lt2_reflect_material(r.guide, seen);
    // (a material the table gives a bump scale (water: ripple maps drawn for a cube map's lookup, whose every facet
    // turned the traced ray to another patch of sky, a sea read as gravel): its shaded normal's turn from the
    // geometric one by that share, for the reflection alone)
    float bump = material < LT2_SCALE_MATERIALS ? lt2_material_bump_scale(material) : 1.0;
    if (bump < 1.0)
        normal = normalize(mix(n, normal, bump));
    if (pass.weather_params.x > 0.5 && pass.weather_params.x < 1.5 && !lt2_first_person(r.owner))
    {
        float rough = sqrt(clamp(alpha, 1.0e-4, 1.0));
        vec3 w_f0 = vec3(0.0);
        vec3 w_f90 = vec3(1.0);
        lt2_weather_apply_surface(r.p, n, r.owner, normal, rough, w_f0, w_f90);
        if (dot(normal, v) <= 0.0)
            normal = n;
        alpha = max(rough * rough, 1.0e-3);
    }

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
    // (a model's material its draw's, the first-person weapon's too: lt2_reflect_material)
    uint bits = material < LT2_SCALE_MATERIALS ? table.words[LT2_EVAL_WORDS(material) + 1u] : 0u;
    bool object = r.owner != 0u;
    vec3 traced = lt2_reflect_ray(r.p + n * lt2_ray_lift(wide), l, mask, cone, flags, met);
    float derived;
    if (object && (material >= LT2_SCALE_MATERIALS || (bits & 15u) == LT2_EVAL_CLASS_MODEL))
    {
        // (an object's: none, the traced light as it is. Its specular albedo is classic's reflectance exactly (the
        // multipurpose map's red by lerp(parallel, perpendicular, N.V)'s tint and brightness: material_draw.frag),
        // and the traced radiance the light that truly reaches it. Classic's cube was the stand-in for that light, a
        // generic map no level's light: a scale toward its brightness lifted the traced light 8.8 times on a50 at
        // night, the sniper rifle a mirror of the lit rock, where classic's cube shows a dark ground)
        lt2_reflect_scale_kind = LT2_REFLECT_SCALE_MODEL;
        derived = 1.0;
    }
    else
    {
        lt2_reflect_scale_kind = seen.kind == LT2_VIS_KIND_NONE ? LT2_REFLECT_SCALE_STRUCTURE_UNKNOWN :
            LT2_REFLECT_SCALE_STRUCTURE;
        derived = seen.kind == LT2_VIS_KIND_NONE ? lt2_reflect_scale_default() : lt2_reflect_scale(material);
    }
    // (a material the table gives a reflectance (F0: ice, water, glass, polished stone): the traced light as it is, by
    // Schlick's Fresnel at the view, in the place of classic's albedo, which the compose multiplies by and so is
    // divided out here, and of the anchor. Classic's view term was the art's (ice's head-on
    // brighter than its grazing), the anchor the cube map's brightness: neither the material's. Physical: a clear
    // surface faint head-on and strong at grazing angles)
    float reflectance = material < LT2_SCALE_MATERIALS ? lt2_material_reflectance(material) : -1.0;
    if (reflectance >= 0.0)
    {
        vec3 albedo = lt2_fetch(lt2_reflect_full ? LT2_IMAGE_FULL_SPECULAR_ALBEDO : LT2_IMAGE_SPECULAR_ALBEDO,
            r.pixel).rgb;
        float c = 1.0 - clamp(dot(normal, v), 0.0, 1.0), c2 = c * c, edge = c2 * c2 * c;
        float fresnel = reflectance + (1.0 - reflectance) * edge;
        // (a dielectric's (F0 under LT2_REFLECT_CONDUCTOR: no clear material reflects more head-on), each channel's:
        // its reflection is the light's own colour over the whole surface, classic's albedo divided out whole)
        vec3 divided = fresnel / max(albedo, vec3(1.0e-4));
        // (a conductor's (polished metal): F0 tinted by the shader's own reflection tint (its specular colours,
        // perpendicular and parallel, lerped by the view's cosine squared as classic's reflection pass does, words 22
        // and 23: Covenant metal's purple, the Forerunner's cool grey), Schlick's per channel toward white at grazing,
        // and only classic's view term (that tint by its brightness) divided out, so that the art's specular mask
        // (where the metal is bare and where it is worn, painted or grated) stays)
        if (reflectance >= LT2_REFLECT_CONDUCTOR && material < LT2_SCALE_MATERIALS)
        {
            uint at = LT2_EVAL_WORDS(material);
            vec3 axis = normalize(camera_axis(pass.camera[1].xyz, pass.camera[2].xyz, pass.camera[3].xyz));
            float f = clamp(dot(normal, -axis), -1.0, 1.0);
            f = clamp(f * f, 0.0, 1.0);
            vec4 tint = clamp((1.0 - f) * eval_color(table.words[at + 23u]) + f * eval_color(table.words[at + 22u]),
                -1.0, 1.0);
            vec3 colour = pow(clamp(tint.rgb, 0.0, 1.0), vec3(2.2));
            vec3 f0 = lt2_luminance(colour) > 1.0e-4 ? clamp(reflectance * colour / lt2_luminance(colour), 0.0, 1.0) :
                vec3(reflectance);
            vec3 tinted = f0 + (1.0 - f0) * edge;
            vec3 view_term = pow(clamp(tint.rgb * tint.a, 0.0, 1.0), vec3(2.2));
            fresnel = lt2_luminance(tinted);
            divided = tinted / max(view_term, vec3(1.0e-3));
        }
        lt2_reflect_scale_kind = LT2_REFLECT_SCALE_TABLE;
        scale = lt2_luminance(divided);
        vec3 radiance = traced * divided;
        // (a material the table gives a body (water): what shows under the surface's reflection, the (1 - F) share,
        // is classic's own look there, its cube map's picture through its combiners, which is how Halo's art gave its
        // water its colour; the traced reflection the F share)
        float body = lt2_material_body(material);
        vec3 classic;
        if (body > 0.0 && lt2_scale_classic_at(material, l, normal,
            normalize(camera_axis(pass.camera[1].xyz, pass.camera[2].xyz, pass.camera[3].xyz)), classic))
        {
            if ((bits & 15u) == LT2_EVAL_CLASS_ENVIRONMENT)
                classic *= lt2_reflect_lightmap_mask(LT2_EVAL_WORDS(material), seen);
            radiance += body * (1.0 - fresnel) * classic;
        }
        shine = lt2_reflect_shine(r, normal, n, v, alpha, flags);
        return any(isnan(radiance)) || any(isinf(radiance)) ? vec3(0.0) : max(radiance, vec3(0.0));
    }
    scale = material < LT2_SCALE_MATERIALS ? lt2_material_reflection_scale(material, derived) : derived;
    if (scale != derived)
        lt2_reflect_scale_kind = LT2_REFLECT_SCALE_TABLE;
    // (the derived scale lifts no higher than classic's brightest (lt2_reflect_scale_ceiling); the material table's,
    // where it sets one, is the maintainer's and taken as it is. scale out: the lift taken, for the views)
    vec3 radiance;
    if (scale == derived && (flags & LT2_REFLECT_ANCHOR) != 0u && material < LT2_SCALE_MATERIALS &&
        lt2_reflect_anchored(material, seen, r.light_pixel, r.p, normal, l, traced, radiance))
        lt2_reflect_scale_kind = LT2_REFLECT_SCALE_ANCHORED;
    else
        radiance = scale == derived ? lt2_reflect_scaled(traced, scale, lt2_reflect_scale_ceiling(material)) :
            traced * scale;
    if (lt2_luminance(traced) > 0.0)
        scale = lt2_luminance(radiance) / lt2_luminance(traced);

    // (the narrow suns' shine at the pixel, by their visibility here (the direct image's a), at the lobe above: classic's
    // sun highlight is its specular lightmap pass's, by the specular colours and brightness, not the reflection's: so
    // apart from the reflected light, as radiance per unit of the specular pass's albedo, its luminance here (the
    // reflect image's alpha past 1) and the suns' hue put back by lt2_final (lt2_reflect_sun_hue), which the compose
    // multiplies by that albedo (lt/compose.frag). None where the compose finds no specular pass)
    shine = lt2_reflect_shine(r, normal, n, v, alpha, flags);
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
    r.pixel = pixel;
    r.seen = lt2_vis_read(r.light_pixel);
    return (words.y & LT2_INPUT_PRESENT) != 0u && all(greaterThanEqual(pixel, corners.xy)) &&
        all(lessThan(pixel, corners.zw));
}

#endif
