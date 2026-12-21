// The engine's one material evaluation (~/dev/rt2-material-pass.md): what the original passes combine at a surface,
// computed once from its shader tag's evaluation record (xgpu_stream.h's struct xgpu_world_rt_material_eval, in the
// hit table at HIT_EVALS + material * 32; its animated values, struct xgpu_world_rt_material_frame, at the frame's
// copy pass.material.x + material * 8), not from the passes. Environment shaders (the structure) so far, the
// design's section 1.1, each combiner's arithmetic and clamp as rasterizer_xbox_environment.c sets it:
// - the diffuse texture pass (_diffuse_texture_draw): T, the texture result the framebuffer's DESTCOLOR blend
//   multiplies the light by, and M, the specular mask it writes into the framebuffer's alpha;
// - the lightmap pass (_lightmap_draw), its light-independent parts: the material colour, which multiplies the light
//   (its final combiner's constant), and S, the self-illumination its combiners 0-5 add after the light, which the
//   texture pass then multiplies by T;
// - the reflection pass (_reflection_draw): its strength at the view, the tint (1 - f) parallel + f perpendicular,
//   f = dot(N, -the view's axis)^2, by its brightness and M (linear in the reflected light: the design's R2).
// The light-dependent parts (the lightmap, its incident direction's bump shading, the specular lightmap's highlight,
// the reflection mask's lightmap darkening) are the light transport's, not here. Everything in Halo's gamma, as the
// combiners compute it; the outputs linear (each product's ^2.2: the gamma framebuffer's products are the linear
// light's products), what the denoisers' guides hold (xgpu_vulkan_lt.h).
//
// The includer defines HIT_TEXTURES, table (the hit table's words) and hit_textures, as the old light pass does.

#ifndef HIT_MATERIALS
#define HIT_MATERIALS (4096u * 4u)
#endif
#define HIT_EVALS (4096u * 4u + 4096u * 16u)
#ifndef MATERIAL_PT
#define MATERIAL_PT false
#endif
#ifdef MATERIAL_SECONDARY_FAST
// Set true by secondary bounce shaders on diffuse paths (!specular_path) to skip
// neutral-mean detail maps and micro-bump fetches while preserving blended terrain
// (type != 0), pure-multiply details, and emissives.
bool material_secondary_diffuse = false;
#endif
// (xgpu_stream.h's XGPU_WORLD_RT_EVAL_*)
#define EVAL_CLASS_ENVIRONMENT 1u
#define EVAL_ALPHA_TESTED (1u << 10)
#define EVAL_BUMP_IS_SPECULAR_MASK (1u << 11)
#define EVAL_SELF_ILLUMINATION (1u << 12)
#define EVAL_SELF_ILLUMINATION_UNFILTERED (1u << 13)
#define EVAL_SPECULAR_EXTRA_SHINY (1u << 17)
#define EVAL_REFLECTION (1u << 19)
#define EVAL_ANIMATED (1u << 20)
// (R3: the shader's reflection a dynamic mirror (its reflection flags' dynamic mirror bit, with a brightness): a
// perfect specular surface, roughness 0, its reflection the traced one in the place of classic's second view, its
// strength the reflection pass's as for any reflection (the mirror pass's mirror_color from the same constants, by the
// same mask). The game's record sets it (world_rt_game.c, xgpu_stream.h's XGPU_WORLD_RT_EVAL_BIT_DYNAMIC_MIRROR), and
// the game then draws no mirror's view (render.c))
#define EVAL_DYNAMIC_MIRROR (1u << 21)
#define EVAL_SELF_ILLUMINATION_ANIMATED (1u << 22)

struct Material
{
    bool known;
    // (linear) the diffuse albedo, the specular albedo at the view (Halo's reflection strength, its Fresnel in), the
    // light the surface gives of itself
    vec3 diffuse;
    vec3 specular;
    vec3 grazing; // PT reflectance at grazing angles (F90)
    vec3 environment_mask; // Linear reflection coverage before the tag tint and brightness; negative on models.
    vec3 emission;
    // (gamma, as the combiners have them: the checks' and views') T, M, S
    vec3 texture_result;
    float mask;
    vec3 illumination;
    // the shaded normal (the bump map's), world space
    vec3 normal;
    // the linear roughness of its specular lobe (GGX alpha = roughness^2), its bump map's spread within the footprint
    // in (material_roughness): the one value the guides carry (Ray Reconstruction's, our denoiser's) and the
    // reflections' lobe takes (the old light pass)
    float roughness;
    bool authored_roughness;
};

// Apply authored PBR ORM map channels (R=AO, G=Roughness, B=Metallic, A=Emissive) in PT mode.
void material_pt_apply_orm(vec4 orm, inout Material m)
{
    vec3 base_diffuse = max(m.diffuse, vec3(0.0));
    float ao = mix(1.0, clamp(orm.r, 0.0, 1.0), 0.65);
    float spec_ao = mix(1.0, clamp(orm.r, 0.0, 1.0), 0.50);
    float metal = clamp(orm.b * 2.0, 0.0, 1.0);
    if (orm.a > 0.0)
        m.emission += base_diffuse * (orm.a * 1.5);
    if (metal > 0.0)
    {
        vec3 cond_f0 = clamp(max(base_diffuse, vec3(0.04)), vec3(0.04), vec3(0.95));
        m.specular = mix(m.specular, max(m.specular, cond_f0), metal);
        m.grazing = mix(m.grazing, vec3(1.0), metal);
        m.diffuse *= (1.0 - metal * 0.85);
    }
    m.diffuse *= ao;
    m.specular *= spec_ao;
    m.grazing *= spec_ao;
}

// The cache records an area emitter's linear radiance in the same units the light sampler uses.
// Where no emitted radiance was authored, retain the shader's animated self-illumination.
vec3 material_pt_emission(uint at, vec3 self_illumination)
{
    vec3 radiance = uintBitsToFloat(uvec3(table.words[at + 28u], table.words[at + 29u], table.words[at + 30u]));
    return any(greaterThan(radiance, vec3(0.0))) ? max(radiance, vec3(0.0)) : max(self_illumination, vec3(0.0));
}

// ---------- roughness, from each shader's own data (no tuned numbers)
//
// Halo has no roughness field, but its shaders say how wide their specular lobe is in three ways:
// - an environment shader's highlight: the specular light and specular lightmap passes (rasterizer_xbox_environment.c's
//   _specular_light_draw, _specular_lightmap_draw: drawn where specular.brightness > 0) raise R.V (combiners 1-2: the
//   light's direction reflected about the bump normal, dotted with the other vector) by squaring it in combiners 3-5,
//   and 6-7 with "extra shiny": a Phong lobe (R.V)^n, n = 8 or 32. Phong's n is Blinn-Phong's 4n about the peak (the
//   angle between R and V is twice that between N and H: Fisher and Woo, "R.E versus N.H Specular Highlights",
//   Graphics Gems IV, 1994), and Blinn-Phong's m is Beckmann's alpha = sqrt(2 / (m + 2)) (Walter et al., "Microfacet
//   Models for Refraction through Rough Surfaces", EGSR 2007, section 5.2), which GGX shares about the peak;
// - a reflection with no highlight (an environment's cube map with specular.brightness 0, a model's): the reflection
//   pass fetches the cube map along the mirror direction at the footprint's level of a box-filtered mip chain, with
//   no prefiltering by a lobe (unlike a GGX-prefiltered environment map, Karis, "Real Shading in Unreal Engine 4",
//   2013): a mirror (alpha 0) of whatever the cube holds; its blur is the picture's, not the surface's;
// - a dynamic mirror: a perfect mirror (R3), 0 exactly, as classic's second view of the scene.
// A shader with neither a reflection nor a highlight has no specular lobe: 1. An MCC/mod .orm.png's roughness (the
// model draw's) is authored and wins over all of these.
// Within a pixel the bump map's normals spread: the filtered mean's length L at the footprint's level gives the
// normals' variance per axis (1 - L) / L (Toksvig, "Mipmapping Normal Maps", journal of graphics tools 10(3), 2005),
// and a Beckmann lobe's slope variance per axis is alpha^2 / 2, so alpha^2 grows by 2 (1 - L) / L (as in Kaplanyan et
// al., "Filtering Distributions of Normals for Shading Antialiasing", HPG 2016).

// a Phong exponent's GGX alpha (above)
float phong_alpha(float n)
{
    return sqrt(2.0 / (4.0 * n + 2.0));
}

// alpha and the bump's per-axis variance as a linear roughness
float roughness_of(float alpha, float variance)
{
    return clamp(sqrt(sqrt(alpha * alpha + 2.0 * max(variance, 0.0))), 0.0, 1.0);
}

// Toksvig's per-axis variance of a bump texel (unsigned, as sampled: its filtered mean at the footprint's level)
float bump_variance(vec4 bump)
{
    float spread = min(length(2.0 * bump.rgb - 1.0), 1.0);
    return spread > 0.0 ? (1.0 - spread) / spread : 1.0e6;
}

// an environment material's roughness (its record at the hit table's word at, its class bits) with its bump texel
float environment_roughness(uint at, uint bits, vec4 bump)
{
    if ((bits & EVAL_DYNAMIC_MIRROR) != 0u)
        return 0.0;
    // (its bump map, unless the bump map is its specular mask, which bends no normal)
    float variance = (bits & EVAL_BUMP_IS_SPECULAR_MASK) != 0u ? 0.0 : bump_variance(bump);
    if (uintBitsToFloat(table.words[at + 24u]) > 0.0)
        return roughness_of(phong_alpha((bits & EVAL_SPECULAR_EXTRA_SHINY) != 0u ? 32.0 : 8.0), variance);
    if ((bits & EVAL_REFLECTION) != 0u)
        return roughness_of(0.0, variance);
    return 1.0;
}

// a model material's (shader_model, or an environment shader on a model: no bump map, no highlight): a mirror where
// it reflects (its reflection's perpendicular or parallel brightness, words 24 and 25), else none
float model_roughness(uint at)
{
    return max(uintBitsToFloat(table.words[at + 24u]), uintBitsToFloat(table.words[at + 25u])) > 0.0 ? 0.0 : 1.0;
}

// a D3DCOLOR word's colour (A R G B from the top) as the combiners read it
vec4 eval_color(uint word)
{
    return unpackUnorm4x8(word).zyxw;
}

// a combiner register's range
vec3 reg(vec3 x)
{
    return clamp(x, -1.0, 1.0);
}

float reg(float x)
{
    return clamp(x, -1.0, 1.0);
}

vec4 reg(vec4 x)
{
    return clamp(x, -1.0, 1.0);
}

// a map's texel at st with the footprint's derivatives (the raster's: textureGrad); a point-sampled map's
// (D3DTEXF_POINT for magnification, minification and mipmaps) its nearest texel of the nearest level
vec4 eval_texel(uint slot, vec2 st, vec2 dx, vec2 dy, bool point)
{
    slot = min(slot, HIT_TEXTURES - 1u);
    if (!point)
        return textureGrad(hit_textures[nonuniformEXT(slot)], st, dx, dy);
    vec2 size = vec2(textureSize(hit_textures[nonuniformEXT(slot)], 0));
    float rho = max(length(dx * size), length(dy * size));
    int levels = textureQueryLevels(hit_textures[nonuniformEXT(slot)]);
    int level = clamp(int(floor(log2(max(rho, 1.0e-8)) + 0.5)), 0, levels - 1);
    ivec2 at = ivec2(floor(fract(st) * vec2(textureSize(hit_textures[nonuniformEXT(slot)], level))));
    return texelFetch(hit_textures[nonuniformEXT(slot)], at, level);
}

// Semantic texture samplers: slot 0 is the unset sentinel (never fetch the 1x1 white stand-in
// for mask/emission, normal/bump, or ORM channels — return the exact semantic neutral with zero TMU cost).
vec4 eval_texel_mask(uint slot, vec2 st, vec2 dx, vec2 dy, bool point)
{
    if (slot == 0u)
        return vec4(0.0);
    return eval_texel(slot, st, dx, dy, point);
}

vec4 eval_texel_normal(uint slot, vec2 st, vec2 dx, vec2 dy, bool point)
{
    if (slot == 0u)
        return vec4(128.0 / 255.0, 128.0 / 255.0, 1.0, 1.0);
    return eval_texel(slot, st, dx, dy, point);
}

vec4 eval_texel_orm(uint slot, vec2 st, vec2 dx, vec2 dy, bool point)
{
    if (slot == 0u)
        return vec4(1.0, 1.0, 0.0, 0.0);
    return eval_texel(slot, st, dx, dy, point);
}

// the detail functions (shader_environment's: double-biased multiply, multiply, double-biased add), one combiner
vec3 detail_function(uint function, vec3 x, vec3 detail)
{
    if (function == 0u)
        return reg(2.0 * x * detail);
    if (function == 1u)
        return reg(x * detail);
    return reg(x + 2.0 * detail - 1.0);
}

// a surface's coordinates for each of an environment material's maps, and their derivatives across the pixel:
// COORD_BASE, the detail maps', the bump map's, the self-illumination map's
#define COORD_BASE 0
#define COORD_PRIMARY 1
#define COORD_SECONDARY 2
#define COORD_MICRO 3
#define COORD_BUMP 4
#define COORD_ILLUMINATION 5
struct Coords
{
    vec2 st[6];
    vec2 dx[6];
    vec2 dy[6];
};

// the coordinates of each map from the base map's (the vertex's, unscaled) and their derivatives, as the passes'
// vertex programs make them: the base offset by the texture animation (c-84's [1].w and [2].w), the others the
// base's times their scales (an assumption the vertex programs' microcode does not let us read: checked by the
// raster draw, whose coordinates are the programs' own: material_draw.frag)
Coords environment_coords(uint material, vec2 uv, vec2 dx, vec2 dy, uint frame_at)
{
    Coords c;
    uint at = HIT_EVALS + material * 32u, frame = frame_at + material * 8u;
    vec2 base = uv + vec2(uintBitsToFloat(table.words[frame + 1u]), uintBitsToFloat(table.words[frame + 2u]));
#ifdef MATERIAL_STILL_FRAME
    // (still: no texture animation's offset, where the frame gives its still values)
    if ((table.words[frame + 6u] >> 24) == 0xFFu)
        base = uv;
#endif
    vec2 scales[6] = vec2[6](vec2(1.0),
        vec2(uintBitsToFloat(table.words[at + 10u]), uintBitsToFloat(table.words[at + 11u])),
        vec2(uintBitsToFloat(table.words[at + 12u]), uintBitsToFloat(table.words[at + 13u])),
        vec2(uintBitsToFloat(table.words[at + 14u]), uintBitsToFloat(table.words[at + 15u])),
        vec2(uintBitsToFloat(table.words[at + 16u]), uintBitsToFloat(table.words[at + 17u])),
        vec2(uintBitsToFloat(table.words[at + 18u])));
    for (int k = 0; k < 6; k++)
    {
        c.st[k] = base * scales[k];
        c.dx[k] = dx * scales[k];
        c.dy[k] = dy * scales[k];
    }
    return c;
}

// an environment material at its maps' coordinates c (environment_coords', or a raster draw's own); tbn the
// surface's frame (tangent, binormal, normal: world space), view_axis the view's axis (the camera's forward: the
// reflection pass's mirror_color; a ray's direction at a hit)
Material material_environment_at(uint material, Coords c, mat3 tbn, vec3 view_axis, uint frame_at)
{
    Material m;
    m.known = false;
    m.authored_roughness = false;
    uint at = HIT_EVALS + material * 32u;
    uint bits = table.words[at + 1u];
    if ((bits & 15u) != EVAL_CLASS_ENVIRONMENT)
        return m;
    m.known = true;
    uint frame = frame_at + material * 8u;

    // the diffuse texture pass (t0 base, t1 primary detail, t2 secondary detail, t3 micro detail)
#ifdef MATERIAL_DRAW_STAGES
    // (the raster draw's: the texture pass's own four textures as it binds them, their samplers' filtering,
    // anisotropy and LOD bias the draw's own: material_draw.frag's draw_stage_texel)
    vec4 t0 = draw_stage_texel(0, c.st[COORD_BASE]);
    vec4 t1 = draw_stage_texel(1, c.st[COORD_PRIMARY]);
    vec4 t2 = draw_stage_texel(2, c.st[COORD_SECONDARY]);
    vec4 t3 = draw_stage_texel(3, c.st[COORD_MICRO]);
#else
    uint type = (bits >> 4) & 3u;
    uint detail_fn = (bits >> 6) & 3u;
    vec4 t0 = eval_texel(table.words[at + 2u], c.st[COORD_BASE], c.dx[COORD_BASE], c.dy[COORD_BASE], false);
#ifdef MATERIAL_SECONDARY_FAST
    bool skip_detail = material_secondary_diffuse && type == 0u && detail_fn != 1u;
    vec4 t1 = skip_detail ? vec4(0.5) :
        eval_texel(table.words[at + 3u], c.st[COORD_PRIMARY], c.dx[COORD_PRIMARY], c.dy[COORD_PRIMARY], false);
    vec4 t2 = skip_detail ? vec4(0.5) :
        eval_texel(table.words[at + 4u], c.st[COORD_SECONDARY], c.dx[COORD_SECONDARY], c.dy[COORD_SECONDARY], false);
#else
    vec4 t1 = eval_texel(table.words[at + 3u], c.st[COORD_PRIMARY], c.dx[COORD_PRIMARY], c.dy[COORD_PRIMARY], false);
    vec4 t2 = eval_texel(table.words[at + 4u], c.st[COORD_SECONDARY], c.dx[COORD_SECONDARY], c.dy[COORD_SECONDARY],
        false);
    vec4 t3 = eval_texel(table.words[at + 5u], c.st[COORD_MICRO], c.dx[COORD_MICRO], c.dy[COORD_MICRO], false);
#endif
#endif
#ifdef MATERIAL_DRAW_STAGES
    uint type = (bits >> 4) & 3u;
    uint detail_fn = (bits >> 6) & 3u;
#endif
    vec3 r0;
    float r0a;
    // (combiner 0: the detail maps blended, by the secondary's alpha (normal) or the base's (the blended types))
    if (type == 0u)
    {
#ifdef MATERIAL_SECONDARY_FAST
        if (skip_detail)
        {
            r0 = t0.rgb;
            r0a = reg(t0.a * 0.5);
        }
        else
#endif
        {
            r0 = reg((1.0 - t2.a) * t2.rgb + t2.a * t1.rgb);
            r0a = reg((1.0 - t2.a) * t2.a + t2.a * t1.a);
            // (combiner 1's alpha: by the base's)
            r0a = reg(t0.a * r0a);
            r0 = detail_function(detail_fn, t0.rgb, r0);
        }
    }
    else
    {
        r0 = reg((1.0 - t0.a) * t2.rgb + t0.a * t1.rgb);
        r0a = type == 1u ? reg((1.0 - t0.a) * t2.a + t0.a * t1.a) : reg(t0.a);
        // (combiner 1: the detail function with the base; combiner 2: the micro detail's)
        r0 = detail_function(detail_fn, t0.rgb, r0);
    }
#if defined(MATERIAL_DRAW_STAGES) || !defined(MATERIAL_SECONDARY_FAST)
    r0 = detail_function((bits >> 8) & 3u, r0, t3.rgb);
    r0a = reg(r0a * t3.a);
#endif
    m.texture_result = clamp(r0, 0.0, 1.0);
    m.mask = clamp(r0a, 0.0, 1.0);

    // the lightmap pass's own parts: t0 the bump map (at the runtime bump scale), t1 the self-illumination map
#ifdef MATERIAL_DRAW_STAGES
    // (the raster draw's: the bump map as the lightmap pass's stage 0 samples it, material_draw.frag's stage 4)
    vec4 bump = draw_stage_texel(4, c.st[COORD_BUMP]);
    vec3 n = 2.0 * bump.rgb - 1.0;
    vec3 bumped = tbn * n;
    m.normal = MATERIAL_PT && ((bits & EVAL_BUMP_IS_SPECULAR_MASK) != 0u || dot(bumped, bumped) < 1.0e-8) ?
        normalize(tbn[2]) : normalize(bumped);
    m.roughness = environment_roughness(at, bits, bump);
#elif defined(MATERIAL_SECONDARY_FAST)
    vec4 bump = vec4(0.5, 0.5, 1.0, 1.0);
    if (material_secondary_diffuse && (bits & EVAL_BUMP_IS_SPECULAR_MASK) == 0u)
    {
        m.normal = normalize(tbn[2]);
        m.roughness = environment_roughness(at, bits, bump);
    }
    else
    {
        bump = eval_texel_normal(table.words[at + 6u], c.st[COORD_BUMP], c.dx[COORD_BUMP], c.dy[COORD_BUMP], false);
        vec3 n = 2.0 * bump.rgb - 1.0;
        vec3 bumped = tbn * n;
        m.normal = MATERIAL_PT && ((bits & EVAL_BUMP_IS_SPECULAR_MASK) != 0u || dot(bumped, bumped) < 1.0e-8) ?
            normalize(tbn[2]) : normalize(bumped);
        m.roughness = environment_roughness(at, bits, bump);
    }
#else
    vec4 bump = eval_texel_normal(table.words[at + 6u], c.st[COORD_BUMP], c.dx[COORD_BUMP], c.dy[COORD_BUMP], false);
    vec3 n = 2.0 * bump.rgb - 1.0;
    vec3 bumped = tbn * n;
    m.normal = MATERIAL_PT && ((bits & EVAL_BUMP_IS_SPECULAR_MASK) != 0u || dot(bumped, bumped) < 1.0e-8) ?
        normalize(tbn[2]) : normalize(bumped);
    m.roughness = environment_roughness(at, bits, bump);
#endif
    vec3 s = vec3(0.0);
    if ((bits & EVAL_SELF_ILLUMINATION) != 0u)
    {
#ifdef MATERIAL_DRAW_STAGES
        // (the raster draw's: the map as the lightmap pass's stage 1 samples it, its sampler's filtering, anisotropy
        // and LOD bias the pass's own: material_draw.frag's stage 5)
        vec4 i1 = draw_stage_texel(5, c.st[COORD_ILLUMINATION]);
#else
        vec4 i1 = eval_texel_mask(table.words[at + 7u], c.st[COORD_ILLUMINATION], c.dx[COORD_ILLUMINATION],
            c.dy[COORD_ILLUMINATION], (bits & EVAL_SELF_ILLUMINATION_UNFILTERED) != 0u);
#endif
        vec3 primary = eval_color(table.words[frame + 3u]).rgb;
        vec3 secondary = eval_color(table.words[frame + 4u]).rgb;
        float plasma = eval_color(table.words[frame + 5u]).a;
#ifdef MATERIAL_STILL_FRAME
        // (still: each animation at its mean over its period, where the frame gives them (xgpu_stream.h's
        // xgpu_world_rt_material_frame): the same at every moment)
        if ((table.words[frame + 6u] >> 24) == 0xFFu)
        {
            primary = eval_color(table.words[frame + 6u]).rgb;
            secondary = eval_color(table.words[frame + 7u]).rgb;
            plasma = eval_color(table.words[frame + 7u]).a;
        }
#endif
        vec3 plasma_on = eval_color(table.words[at + 20u]).rgb, plasma_off = eval_color(table.words[at + 21u]).rgb;
        // (combiner 0: the plasma's band about the map's alpha, both ways)
        float a0 = reg(plasma + 0.5 - i1.a), b0 = reg(i1.a + 0.5 - plasma);
        // (combiner 1: squared, the side by the mux (spare0's alpha at least a half), times 4)
        float a1 = reg(4.0 * (a0 >= 0.5 ? b0 * b0 : a0 * a0));
        // (combiner 2: squared again; t1's alpha its blue; the map's red and green apart)
        float a2 = reg(a1 * a1);
        float blue = i1.b;
        // (combiner 3: the band, past a half, (2x - 1)^2; the primary and secondary colours by red and green)
        float band = a2 >= 0.5 ? reg((2.0 * a2 - 1.0) * (2.0 * a2 - 1.0)) : 0.0;
        vec3 r1 = reg(i1.r * primary + i1.g * secondary);
        // (combiner 4: the plasma's colour; combiner 5: by the map's blue, plus the colours)
        vec3 plasma_color = reg(plasma_on * band + plasma_off);
        s = reg(plasma_color * blue + r1);
    }
    m.illumination = clamp(s, 0.0, 1.0);

    // the reflection pass's strength at the view (its stage 3), by the mask (and the bump map's colour where the
    // bump map is the specular mask: its final combiner's F). The reflection pass blends by the framebuffer's alpha
    // (D3DBLEND_DESTALPHA), which is the bump map's alpha (the lightmap pass's final combiner's G, its write of every
    // channel) times M (the texture pass's DESTCOLOR blend multiplies the alpha too): so by bump.a as well. (m.mask
    // stays M alone, the texture pass's own output, which HALO_LT_MATERIAL_CHECK compares)
    m.specular = vec3(0.0);
    m.grazing = vec3(0.0);
    if (MATERIAL_PT)
    {
        // Normal-incidence reflectance (F0). The path integrator applies Fresnel at the actual scattering angle.
        // Some materials author a highlight without a reflection map. Both use the same microfacet lobe in PT.
        vec3 strength = vec3(0.0);
        if ((bits & (EVAL_REFLECTION | EVAL_DYNAMIC_MIRROR)) != 0u)
        {
            vec4 tint = eval_color(table.words[at + 22u]);
            strength = tint.rgb * tint.a;
        }
        else
            strength = eval_color(table.words[at + 26u]).rgb * max(uintBitsToFloat(table.words[at + 24u]), 0.0);
        if ((bits & EVAL_BUMP_IS_SPECULAR_MASK) != 0u)
            strength *= bump.rgb;
        m.specular = pow(clamp(strength * (m.mask * bump.a), 0.0, 1.0), vec3(2.2));
        vec3 mask = vec3(m.mask * bump.a);
        if ((bits & EVAL_BUMP_IS_SPECULAR_MASK) != 0u)
            mask *= bump.rgb;
        m.environment_mask = pow(clamp(mask, 0.0, 1.0), vec3(2.2));
        m.grazing = any(greaterThan(m.specular, vec3(0.0))) ? m.environment_mask : vec3(0.0);
    }
    else if ((bits & (EVAL_REFLECTION | EVAL_DYNAMIC_MIRROR)) != 0u)
    {
        vec4 perpendicular = eval_color(table.words[at + 22u]), parallel = eval_color(table.words[at + 23u]);
        // (f the cosine squared once: combiner 0 the dot product into r0, combiner 1 r0 r0 into r0; combiner 2 squares
        // only the cube's term (r1, C^4 to C^8) and discards its r0, so combiner 3's lerp reads (N.V)^2,
        // rasterizer_xbox_environment.c's _reflection_draw)
        float f = reg(dot(m.normal, -view_axis));
        f = reg(f * f);
        vec4 tint = reg((1.0 - f) * parallel + f * perpendicular);
        vec3 strength = clamp(tint.rgb * tint.a, 0.0, 1.0);
        if ((bits & EVAL_BUMP_IS_SPECULAR_MASK) != 0u)
            strength *= bump.rgb;
        m.specular = pow(clamp(strength * (m.mask * bump.a), 0.0, 1.0), vec3(2.2));
    }
    vec3 material_color = eval_color(table.words[at + 19u]).rgb;
    m.diffuse = pow(clamp(material_color * m.texture_result, 0.0, 1.0), vec3(2.2));
    m.emission = pow(m.illumination * m.texture_result, vec3(2.2));
    if (MATERIAL_PT)
    {
        vec3 rad = uintBitsToFloat(uvec3(table.words[at + 28u], table.words[at + 29u], table.words[at + 30u]));
#ifndef MATERIAL_STILL_FRAME
        if (any(greaterThan(rad, vec3(0.0))) && (bits & EVAL_SELF_ILLUMINATION) != 0u)
        {
            float tex_g = clamp(dot(m.texture_result, vec3(0.2126, 0.7152, 0.0722)), 0.0, 1.0);
            float si_peak = max(m.illumination.r, max(m.illumination.g, m.illumination.b));
            bool has_si = any(greaterThan(
                eval_color(table.words[frame + 3u]).rgb +
                eval_color(table.words[frame + 4u]).rgb +
                eval_color(table.words[at + 20u]).rgb +
                eval_color(table.words[at + 21u]).rgb, vec3(1.0e-3)));
            if (has_si)
            {
                float pat = pow(clamp(si_peak * mix(0.25, 1.18, tex_g), 0.0, 1.25), 1.45);
                vec3 tex_tint = tex_g > 1.0e-3
                    ? mix(vec3(1.0), clamp(m.texture_result / tex_g, 0.55, 1.35), 0.35)
                    : vec3(1.0);
                m.emission = max(rad, vec3(0.0)) * pat * tex_tint;
            }
            else
                m.emission = max(rad, vec3(0.0));
        }
        else
#endif
            m.emission = material_pt_emission(at, m.emission);
    }
    return m;
}

// ---------- shader_model (M2): rasterizer_xbox_models.c's set_environment_shader_pixel_shader, its 8 combiners
//
// t0 the base map, t1 the detail map, t2 the multipurpose map (red the reflection's mask, green the
// self-illumination's, blue the change colour's), the cube map's texel (t3 before its stage); v0 the vertex's light
// (the model lighting) with the fog's share in its alpha, v1 the reflection's tint and strength (the vertex
// program's, by N.V); si the self-illumination's colour (c0 of stage 1), cc the change colour (c0 of stage 2); the
// fog's constants (stage 5's c0 and c1, the final combiner's c0). The light enters at v0 (stage 1 adds the
// self-illumination to it, stage 4 tints it); the cube's texel is the reflection's light. So, as the structure's:
// diffuse albedo D(t0) lerp(1, cc, b), emission D(t0) clamp(g si) lerp(1, cc, b), the reflection's strength v1 r
// v1.a (the detail after the reflection: D over the sum, its biased add a signed emission). classic: the pass's own
// output from the same terms with the draw's v0 and cube (the check against the game's own pixel shader).

#define EVAL_CLASS_MODEL 2u
#define EVAL_DETAIL_AFTER_REFLECTION (1u << 12)
#define EVAL_TRUE_ATMOSPHERIC_FOG (1u << 13)
// (an environment shader drawn on a model, xgpu_stream.h's XGPU_WORLD_RT_EVAL_BIT_ENVIRONMENT_ON_MODEL: its stage 0
// rgb r1 = t0.a t1.a, the reflection's mask the base and detail maps' alphas; its cutout t2.a, the bump map's)
#define EVAL_ENVIRONMENT_ON_MODEL (1u << 14)

// the detail function (models.c's detail_function_rgb_inputs) of x by the masked detail d
vec3 model_detail(uint function, vec3 x, vec3 d)
{
    if (function == 0u)
        return reg(x * d + x * d);
    if (function == 1u)
        return reg(x * d);
    return reg(x * 1.0 + (2.0 * d - 1.0) * 1.0);
}

// fog: the final combiner's fog as an affine map of the pass's colour r0 in Halo's gamma, r0' = (1 - fog.a) r0 +
// fog.rgb (the compose's for the lit colour: lt/compose.frag), the light-free fog terms in it as the combiners have
// them, their inputs unsigned; none (0) where there is none
Material material_model_at(uint at, uint bits, vec4 t0, vec4 t1, vec4 t2, vec4 cube, vec4 v0, vec4 v1, vec3 si, vec3 cc,
    vec3 fog_error, vec3 fog_atmospheric, vec4 fog_color, vec4 fog_register, out vec4 classic, out vec4 fog)
{
    Material m;
    m.known = true;
    uint function = (bits >> 6) & 3u, mask_kind = (bits >> 8) & 15u;
    // (stage 0: r0 the multipurpose map's green, r1 its red, by dot products with the constants; r0.a its blue)
    vec3 r0 = vec3(t2.g), r1 = vec3((bits & EVAL_ENVIRONMENT_ON_MODEL) != 0u ? t0.a * t1.a : t2.r);
    float r0a = t2.b;
    // (stage 1: t1.a its blue; v0 the light plus the green's self-illumination)
    float t1a = r0a;
    vec3 lit = reg(v0.rgb + r0 * si);
    vec3 glow = reg(r0 * si);
    // (stage 2: r0.a its green, r1.a its red by v1.a; r0 lerp(1, cc, blue))
    if (MATERIAL_PT)
        v1 = vec4(eval_color(table.words[at + 22u]).rgb, max(uintBitsToFloat(table.words[at + 24u]), 0.0));
    float r1a = reg(r1.b * v1.a);
    vec3 tint = reg((1.0 - r0a) * vec3(1.0) + r0a * cc);
    r0a = t2.g;
    // (stage 3: the detail masked toward its function's neutral: half, one, half)
    float mask = mask_kind == 0u ? 1.0 : mask_kind == 1u ? 1.0 - t2.r : mask_kind == 2u ? t2.r :
        mask_kind == 3u ? 1.0 - r0a : mask_kind == 4u ? r0a : mask_kind == 5u ? 1.0 - t1a : mask_kind == 6u ? t1a :
        mask_kind == 7u ? 1.0 - t2.a : t2.a;
    float neutral = function == 1u ? 1.0 : 0.5;
    vec3 detail = reg((1.0 - mask) * vec3(neutral) + mask * t1.rgb);
    // (stage 4: the cube's texel by v1; the light by the tint)
    vec3 reflected = reg(cube.rgb * v1.rgb);
    lit = reg(lit * tint);
    glow = reg(glow * tint);
    // (stage 5: the fog's correction, r1)
    vec3 fog_r1 = reg(fog_atmospheric * 1.0 + v0.a * -fog_error);
    // (stages 6 and 7: the detail, before the light and reflection or after)
    vec3 sum;
    vec3 base = t0.rgb, factor = vec3(1.0), offset = vec3(0.0);
    if ((bits & EVAL_DETAIL_AFTER_REFLECTION) == 0u)
    {
        base = model_detail(function, t0.rgb, detail);
        sum = reg(base * lit + reflected * r1a);
    }
    else
    {
        sum = model_detail(function, reg(t0.rgb * lit + reflected * r1a), detail);
        if (function == 0u)
            factor = 2.0 * detail;
        else if (function == 1u)
            factor = detail;
        else
            offset = 2.0 * detail - 1.0;
    }
    // (the final combiner, its inputs unsigned (clamped to [0, 1]), alpha the base's: with true atmospheric fog
    // the fog register's, lerp(r0, fog, fog.a); else the planar fog, v0.a its share,
    // E r0 by F c0.a, and r1 the correction added)
    vec3 r0_final = clamp(sum, 0.0, 1.0);
    if ((bits & EVAL_TRUE_ATMOSPHERIC_FOG) != 0u)
    {
        classic = vec4(clamp((1.0 - fog_register.a) * r0_final + fog_register.a * fog_register.rgb, 0.0, 1.0),
            t0.a);
        fog = vec4(fog_register.a * fog_register.rgb, fog_register.a);
    }
    else
    {
        classic = vec4(clamp((1.0 - v0.a) * clamp(r0_final * clamp(fog_color.a, 0.0, 1.0), 0.0, 1.0) +
            v0.a * clamp(fog_color.rgb, 0.0, 1.0) + clamp(fog_r1, 0.0, 1.0), 0.0, 1.0), t0.a);
        // ((1 - v0.a) F.a r0 + v0.a F.rgb + r1: r0's factor (1 - v0.a) F.a, the rest added)
        fog = vec4(v0.a * clamp(fog_color.rgb, 0.0, 1.0) + clamp(fog_r1, 0.0, 1.0),
            1.0 - (1.0 - v0.a) * clamp(fog_color.a, 0.0, 1.0));
    }
    // (the light-free terms, linear: each a product of the gamma framebuffer's)
    vec3 albedo = clamp(base * tint * factor, 0.0, 1.0);
    vec3 emission_gamma = base * glow * factor + offset;
    if (MATERIAL_PT)
    {
        // Biased-add detail changes the texture. A panel with its lamp off cannot emit that detail.
        albedo = clamp(base * tint * factor + offset, 0.0, 1.0);
        emission_gamma = base * glow * factor;
    }
    m.diffuse = pow(albedo, vec3(2.2));
    m.emission = sign(emission_gamma) * pow(abs(emission_gamma), vec3(2.2));
    if (MATERIAL_PT)
    {
        // Active self-illuminated model apertures (door locks, holopanels, indicators) use a
        // bright grey base map only to carry the self-illumination tint; attenuate diffuse
        // bounce on the lit aperture and lift 8-bit SDR LEDs under HDR PT exposure.
        float glow_cov = clamp(max(glow.r, max(glow.g, glow.b)), 0.0, 1.0);
        m.diffuse *= (1.0 - glow_cov * 0.90);
        m.emission = material_pt_emission(at, m.emission * 2.2);
    }
    if (MATERIAL_PT)
    {
        // Linearize shader_model reflection intensity at gamma 2.2 while applying a gentler
        // chroma power so subtle slate-blue tag tints (e.g. cyborg gloves) don't turn electric
        // violet outdoors while keeping Covenant hulls and gold visors rich.
        vec3 s_tint = clamp(v1.rgb, 0.0, 1.0);
        float s_mx = max(s_tint.r, max(s_tint.g, s_tint.b));
        vec3 s_lin = s_mx > 1.0e-4 ? pow(s_mx, 2.2) * pow(s_tint / s_mx, vec3(1.35)) : vec3(0.0);
        m.specular = clamp(s_lin * pow(max(vec3(r1a) * factor, vec3(0.0)), vec3(2.2)), 0.0, 1.0);
    }
    else
        m.specular = pow(clamp(v1.rgb * r1a * factor, 0.0, 1.0), vec3(2.2));
    m.grazing = vec3(0.0);
    m.environment_mask = vec3(-1.0);
    if (MATERIAL_PT)
    {
        // Both endpoints of a shader_model's reflection use the same multipurpose mask and detail.
        vec3 parallel = clamp(eval_color(table.words[at + 23u]).rgb, 0.0, 1.0);
        float strength = max(uintBitsToFloat(table.words[at + 25u]), 0.0);
        float g_mx = max(parallel.r, max(parallel.g, parallel.b));
        vec3 g_lin = g_mx > 1.0e-4 ? pow(g_mx, 2.2) * pow(parallel / g_mx, vec3(1.35)) : vec3(0.0);
        m.grazing = clamp(g_lin * pow(max(vec3(reg(r1.b * strength)) * factor, vec3(0.0)), vec3(2.2)), 0.0, 1.0);
    }
    m.texture_result = albedo;
    m.mask = r1.b;
    m.illumination = glow;
    m.normal = vec3(0.0);
    // (the caller's: model_roughness, by its record)
    m.roughness = 1.0;
    m.authored_roughness = false;
    return m;
}

// ---------- a model material away from its draw (a ray's hit, a light tree's leaf): the eval record's own maps
// (slots 0-2: base, detail, multipurpose, or an environment shader on a model's bump map), its scales and its
// reflection's constants (xgpu_stream.h's model class), the object's colours the hit table's instance colours
// (instance_colours). Its light-dependent inputs are the light transport's: v0 (the model lighting) none, the cube's
// texel none (the reflected light is traced), the fog none (not the material's). v1, the reflection's tint and
// strength, as the model's vertex program makes it from the same constants: lerp(parallel, perpendicular, f), f the
// view's cosine itself (the model programs 9, 10 and 17, rasterizer_xbox_vertex_shaders_data.inc, program 9's
// instructions 37 to 44: r3 the eye's direction normalized, r4 = dp3(r3, the normal), oD1 = r4 c[-81] + c[-80], c[-81]
// perpendicular less parallel, c[-80] parallel (rasterizer_xbox_models.c), the colour output clamped; no power, where
// the environment's reflection pass squares it); the
// camera-distance fade of the cube (reflection_falloff/cutoff) is a level of detail of the
// cube's, not the material's, and is left out.

// (the hit table's instance colours, xgpu_vulkan_rt.c's RT_HIT_INSTANCES: at instances_at (the current
// scene's copy, xgpu_vulkan_rt_instances_at), by the built instance's id its entries' first and count, then from
// HIT_INSTANCE_ENTRIES the entries (material, self-illumination colour, change colour); widened to 8192 to match
// SCENE_INSTANCES_MOST)
#define HIT_INSTANCE_MAX 8192u
#define HIT_INSTANCE_ENTRIES (2u * HIT_INSTANCE_MAX)

// the self-illumination and change colours an instance's object's draw of the material takes now (D3DCOLOR's rgb,
// as the combiners read them); false where it has none (si 0, cc white: an object with no such shader, or none given)
bool instance_colours(uint instances_at, uint instance, uint material, out vec3 si, out vec3 cc)
{
    si = vec3(0.0);
    cc = vec3(1.0);
    if (instances_at == 0u || instance >= HIT_INSTANCE_MAX)
        return false;
    uint first = table.words[instances_at + 2u * instance], count = table.words[instances_at + 2u * instance + 1u];
    for (uint k = 0u; k < count; k++)
    {
        uint entry = instances_at + HIT_INSTANCE_ENTRIES + 3u * (first + k);
        if (table.words[entry] == material)
        {
            si = eval_color(table.words[entry + 1u]).rgb;
            cc = eval_color(table.words[entry + 2u]).rgb;
            return true;
        }
    }
    return false;
}

// Marker stored in HIT_EVAL_FRAMES word 5 (plasma) for EVAL_CLASS_MODEL when words 3-4 hold (cos, sin) float bits
// of shader_model.texture_animation rotation (world_rt_game.c's world_rt_source_material_frame).
#define EVAL_MODEL_UV_ROT_MAGIC 0x4D555631u

// Applies per-frame animated UV transform from HIT_EVAL_FRAMES to base UV (and rotates derivatives when rotated)
// for both EVAL_CLASS_ENVIRONMENT (scroll) and EVAL_CLASS_MODEL (scroll + 2D rotation around r_center).
vec2 eval_uv_frame(uint material, vec2 st, inout vec2 dx, inout vec2 dy, uint frame_at)
{
    if (frame_at == 0u)
        return st;
    uint bits = table.words[HIT_EVALS + material * 32u + 1u];
    if ((bits & EVAL_ANIMATED) == 0u)
        return st;
    uint frame = frame_at + material * 8u;
#ifdef MATERIAL_STILL_FRAME
    if ((table.words[frame + 6u] >> 24) == 0xFFu)
        return st;
#endif
    vec2 off = vec2(uintBitsToFloat(table.words[frame + 1u]), uintBitsToFloat(table.words[frame + 2u]));
    if ((bits & 15u) == EVAL_CLASS_MODEL && table.words[frame + 5u] == EVAL_MODEL_UV_ROT_MAGIC)
    {
        float c = uintBitsToFloat(table.words[frame + 3u]);
        float s = uintBitsToFloat(table.words[frame + 4u]);
        dx = vec2(c * dx.x - s * dx.y, s * dx.x + c * dx.y);
        dy = vec2(c * dy.x - s * dy.y, s * dy.x + c * dy.y);
        return vec2(c * st.x - s * st.y, s * st.x + c * st.y) + off;
    }
    return st + off;
}

// a model material at base map coordinates st (the mesh's, as the draw's vertex program takes them) with their
// derivatives across the footprint; tbn the surface's frame; view_axis the view's (a ray's direction); si, cc the
// object's colours (instance_colours); frame_at the animated frame table word (0 for static). Unknown where the
// material is not a model's
Material material_model(uint material, vec2 st, vec2 dx, vec2 dy, mat3 tbn, vec3 view_axis, vec3 si, vec3 cc,
    uint frame_at)
{
    Material m;
    m.known = false;
    m.authored_roughness = false;
    uint at = HIT_EVALS + material * 32u;
    uint bits = table.words[at + 1u];
    if ((bits & 15u) != EVAL_CLASS_MODEL)
        return m;
    vec2 base_scale = vec2(uintBitsToFloat(table.words[at + 10u]), uintBitsToFloat(table.words[at + 11u]));
    vec2 detail_scale = vec2(uintBitsToFloat(table.words[at + 12u]), uintBitsToFloat(table.words[at + 13u]));
    vec2 base_st = st * base_scale, base_dx = dx * base_scale, base_dy = dy * base_scale;
    vec2 det_st = st * detail_scale, det_dx = dx * detail_scale, det_dy = dy * detail_scale;
    if (frame_at != 0u && (bits & EVAL_ANIMATED) != 0u)
    {
        base_st = eval_uv_frame(material, base_st, base_dx, base_dy, frame_at);
        det_st = base_st * detail_scale;
        det_dx = base_dx * detail_scale;
        det_dy = base_dy * detail_scale;
    }
    vec4 t0 = eval_texel(table.words[at + 2u], base_st, base_dx, base_dy, false);
#ifdef MATERIAL_SECONDARY_FAST
    bool skip_model_detail = material_secondary_diffuse &&
        (bits & EVAL_ENVIRONMENT_ON_MODEL) == 0u && ((bits >> 6) & 3u) != 1u;
    vec4 t1 = skip_model_detail ? vec4(0.5) :
        eval_texel(table.words[at + 3u], det_st, det_dx, det_dy, false);
#else
    vec4 t1 = eval_texel(table.words[at + 3u], det_st, det_dx, det_dy, false);
#endif
    vec4 t2 = eval_texel_mask(table.words[at + 4u], base_st, base_dx, base_dy, false);
    float f = reg(dot(normalize(tbn[2]), -view_axis));
    vec4 perpendicular = vec4(eval_color(table.words[at + 22u]).rgb, uintBitsToFloat(table.words[at + 24u]));
    vec4 parallel = vec4(eval_color(table.words[at + 23u]).rgb, uintBitsToFloat(table.words[at + 25u]));
    vec4 v1 = clamp(mix(parallel, perpendicular, f), 0.0, 1.0);
    vec4 classic, fog;
    m = material_model_at(at, bits, t0, t1, t2, vec4(0.0), vec4(0.0), v1, si, cc, vec3(0.0), vec3(0.0), vec4(0.0, 0.0,
        0.0, 1.0), vec4(0.0), classic, fog);
    m.normal = normalize(tbn[2]);
    m.roughness = model_roughness(at);
    uint normal_slot = table.words[HIT_MATERIALS + (material << 4) + 12u];
    uint orm_slot = table.words[HIT_MATERIALS + (material << 4) + 13u];
#ifdef MATERIAL_SECONDARY_FAST
    if (!material_secondary_diffuse && normal_slot != 0u)
#else
    if (normal_slot != 0u)
#endif
    {
        vec3 rgb = eval_texel_normal(normal_slot, base_st, base_dx, base_dy, false).rgb;
        vec3 t = (rgb * 255.0 - 128.0) / 127.0;
        vec3 perturbed = tbn[0] * t.x - tbn[1] * t.y + tbn[2] * max(t.z, 0.001);
        if (dot(perturbed, perturbed) > 1.0e-8)
            m.normal = normalize(perturbed);
    }
    if (orm_slot != 0u)
    {
        vec4 orm_tex = eval_texel_orm(orm_slot, base_st, base_dx, base_dy, false);
        m.roughness = orm_tex.g;
        m.authored_roughness = true;
        if (MATERIAL_PT)
            material_pt_apply_orm(orm_tex, m);
    }
    return m;
}

Material material_model(uint material, vec2 st, vec2 dx, vec2 dy, mat3 tbn, vec3 view_axis, vec3 si, vec3 cc)
{
    return material_model(material, st, dx, dy, tbn, view_axis, si, cc, 0u);
}

// ... at base map coordinates uv (the vertex's, unscaled) and their derivatives (environment_coords)
Material material_environment(uint material, vec2 uv, vec2 dx, vec2 dy, mat3 tbn, vec3 view_axis, uint frame_at)
{
    return material_environment_at(material, environment_coords(material, uv, dx, dy, frame_at), tbn, view_axis,
        frame_at);
}

// A scanned clutter stone's linear albedo at a hit, from its corners' colour words (words 4 and 5:
// red and green, blue; xgpu_vulkan_terrain.c's clutter_emit_scan_stone) and the hit's weights
vec3 hit_vertex_albedo(uint attributes, uint i0, uint i1, uint i2, vec3 w)
{
    uint a0 = attributes + i0 * 6u, a1 = attributes + i1 * 6u, a2 = attributes + i2 * 6u;
    vec3 c0 = vec3(unpackUnorm2x16(table.words[a0 + 4u]), unpackUnorm2x16(table.words[a0 + 5u]).x);
    vec3 c1 = vec3(unpackUnorm2x16(table.words[a1 + 4u]), unpackUnorm2x16(table.words[a1 + 5u]).x);
    vec3 c2 = vec3(unpackUnorm2x16(table.words[a2 + 4u]), unpackUnorm2x16(table.words[a2 + 5u]).x);
    return w.x * c0 + w.y * c1 + w.z * c2;
}

#ifndef MATERIAL_NO_HITS
#include "hit_skinned.glsl"

// a ray query's committed hit, read out of it (hit_committed): what its triangle's surface is found from. Plain values,
// so that a hit can be carried where the query cannot (the old light pass's trace: past the reorder of a ray-tracing
// pipeline's threads, which carries a thread's values, not its ray queries). Its instance: the built one's id in the
// frame's scene copy, whose record names a skinned object's posed vertices (lt/hit_skinned.glsl;
// HIT_INSTANCE_UNKNOWN: its mesh's own)
struct Committed
{
    float t;
    int custom, geometry;
    uint sbt, primitive, instance;
    vec2 barycentrics;
    mat4x3 to_world;
};

#ifndef LT2_SBT_MESH
#define LT2_SBT_STRIDE_SHIFT 2u
#define LT2_SBT_MESH(sbt) (((sbt) >> LT2_SBT_STRIDE_SHIFT) & (HIT_MESHES - 1u))
#endif

Committed hit_committed(rayQueryEXT q)
{
    Committed c;
    c.t = rayQueryGetIntersectionTEXT(q, true);
    c.custom = rayQueryGetIntersectionInstanceCustomIndexEXT(q, true);
    c.geometry = rayQueryGetIntersectionGeometryIndexEXT(q, true);
    c.sbt = LT2_SBT_MESH(uint(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(q, true)));
    c.primitive = uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, true));
    c.instance = uint(rayQueryGetIntersectionInstanceIdEXT(q, true));
    c.barycentrics = rayQueryGetIntersectionBarycentricsEXT(q, true);
    c.to_world = rayQueryGetIntersectionObjectToWorldEXT(q, true);
    return c;
}

// a committed hit's triangle: its material, base coordinates st and its corners' (uv), its corners' world positions,
// its frame (tangent, binormal, normal: world space, the vertices' interpolated), a skinned object's as posed (its
// instance's record's: lt/hit_skinned.glsl). False where its mesh has no attributes
bool hit_surface_ex(Committed c, bool need_tangent, out uint material, out vec2 st, out vec2 uv[3], out vec3 position[3], out mat3 tbn)
{
    material = 0u;
    st = vec2(0.0);
    tbn = mat3(1.0);
    uint mesh = c.sbt & (HIT_MESHES - 1u);
    uint record = mesh << 2, attributes = table.words[record + 1u];
    if (attributes == 0u)
        return false;
    uint primitive = c.primitive + (c.geometry == 1 ? table.words[record + 3u] : 0u);
    uint corners = table.words[record] + primitive * 3u;
    uint material_word = table.words[table.words[record + 2u] + (primitive >> 1)];
    material = (material_word >> ((primitive & 1u) << 4)) & 0xFFFFu;
    mat4x3 to_world = c.to_world;
    vec3 normal[3], tangent[3];
    float flip = 1.0;
    // (its positions after its triangles' materials: xgpu_vulkan_rt.c's mesh data; its triangles' count from its
    // corners' and attributes' words. A skinned object's positions, normals and tangents its posed ones)
    uint triangles = (attributes - table.words[record]) / 3u;
    uint positions = table.words[record + 2u] + (triangles + 1u) / 2u;
    uint skinned = hit_skinned_at(c.instance);
    for (int corner = 0; corner < 3; corner++)
    {
        uint index = table.words[corners + uint(corner)];
        uint first = attributes + index * 6u;
        uv[corner] = vec2(uintBitsToFloat(table.words[first]), uintBitsToFloat(table.words[first + 1u]));
        if (need_tangent)
        {
            hit_skinned_axes(skinned, attributes, index, normal[corner], tangent[corner]);
            if ((table.words[first + 5u] & 1u) != 0u)
                flip = -1.0;
        }
        else
            normal[corner] = hit_skinned_normal(skinned, attributes, index);
        position[corner] = to_world * vec4(hit_skinned_position(skinned, positions, index), 1.0);
    }
    vec2 b = c.barycentrics;
    vec3 w = vec3(1.0 - b.x - b.y, b.x, b.y);
    st = w.x * uv[0] + w.y * uv[1] + w.z * uv[2];
    mat3 normal_to_world = mat3(to_world);
    vec3 nn = normalize(normal_to_world * (w.x * normal[0] + w.y * normal[1] + w.z * normal[2]));
    if (need_tangent)
    {
        vec3 tt = normal_to_world * (w.x * tangent[0] + w.y * tangent[1] + w.z * tangent[2]);
        tt = normalize(tt - nn * dot(nn, tt));
        // (the binormal: the normal's cross the tangent, its sign the vertex's: xgpu_stream.h's
        // XGPU_WORLD_RT_VERTEX_BITANGENT_NEGATIVE)
        tbn = mat3(tt, cross(nn, tt) * flip, nn);
    }
    else
        tbn = mat3(vec3(1.0, 0.0, 0.0), vec3(0.0, 1.0, 0.0), nn);
    return true;
}

// (the same, of a committed hit)
vec3 hit_vertex_albedo(Committed c)
{
    uint mesh = c.sbt & (HIT_MESHES - 1u);
    uint record = mesh << 2, attributes = table.words[record + 1u];
    uint primitive = c.primitive + (c.geometry == 1 ? table.words[record + 3u] : 0u);
    uint corners = table.words[record] + primitive * 3u;
    vec2 b = c.barycentrics;
    return hit_vertex_albedo(attributes, table.words[corners], table.words[corners + 1u], table.words[corners + 2u],
        vec3(1.0 - b.x - b.y, b.x, b.y));
}

bool hit_surface(Committed c, out uint material, out vec2 st, out vec2 uv[3], out vec3 position[3], out mat3 tbn)
{
    return hit_surface_ex(c, true, material, st, uv, position, tbn);
}

// (the same, of q after its proceed loop)
bool hit_surface(rayQueryEXT q, out uint material, out vec2 st, out vec2 uv[3], out vec3 position[3], out mat3 tbn)
{
    return hit_surface(hit_committed(q), material, st, uv, position, tbn);
}

// the material a ray's committed hit meets (q after its proceed loop), its texture footprint from the pixel's
// neighbouring rays (origin, their directions dx_dir, dy_dir: the raster's derivatives, exactly, on the hit's plane);
// view_axis as material_environment's. Unknown where the hit has no attributes or its shader no evaluation yet.
Material material_hit(rayQueryEXT q, vec3 origin, vec3 d, vec3 dx_dir, vec3 dy_dir, vec3 view_axis, uint frame_at)
{
    Material m;
    m.known = false;
    m.authored_roughness = false;
    uint material;
    vec2 st, uv[3];
    vec3 position[3];
    mat3 tbn;
    if (!hit_surface(q, material, st, uv, position, tbn))
        return m;
    // (the neighbouring rays on the triangle's plane: their barycentrics, so their coordinates)
    vec3 e1 = position[1] - position[0], e2 = position[2] - position[0];
    vec3 plane = cross(e1, e2);
    float area = dot(plane, plane);
    vec2 duv[2] = vec2[2](vec2(0.0), vec2(0.0));
    vec3 dirs[2] = vec3[2](dx_dir, dy_dir);
    for (int k = 0; k < 2; k++)
    {
        float facing = dot(dirs[k], plane);
        if (abs(facing) < 1.0e-12 || area < 1.0e-24)
            continue;
        vec3 at_plane = origin + dirs[k] * (dot(position[0] - origin, plane) / facing) - position[0];
        float wy = dot(cross(at_plane, e2), plane) / area, wz = dot(cross(e1, at_plane), plane) / area;
        duv[k] = (1.0 - wy - wz) * uv[0] + wy * uv[1] + wz * uv[2] - st;
    }
    return material_environment(material, st, duv[0], duv[1], tbn, view_axis, frame_at);
}

// ---------- the secondary rays' hits (the old light pass's trace: the bounce, reflections, radiance cache, light grid)
//
// Their footprint is their ray cone's (Akenine-Moller et al., "Texture Level of Detail Strategies for Real-Time Ray
// Tracing", 2019, and "Improved Shader and Texture Level of Detail Using Ray Cones", 2021): the cone's width at the
// hit (its width where it left plus its apex angle times the distance), a disk across the ray laid along the ray onto
// the triangle's plane (so a grazing hit's footprint stretches, as the raster's does), its two diameters the texture
// derivatives: the raster's analogue. A ray's apex angle is the solid angle its sample stands for: one of n drawn with
// density pdf (per steradian) stands for 1 / (n pdf) steradians (lobe_spread); a mirror ray that stands for a whole
// lobe (the reflections lit live: the texture's level prefilters the hit) takes the lobe's (cone_spread)

// the apex angle of a cone of solid angle omega (steradians; a narrow cone's, pi (angle / 2)^2)
float cone_spread(float omega)
{
    return 2.0 * sqrt(max(omega, 0.0) / 3.14159265);
}

// a sampled ray's apex angle: one of n drawn with density pdf
float lobe_spread(float pdf, float n)
{
    return cone_spread(1.0 / max(n * pdf, 1.0e-6));
}

// the material at a committed hit along d (unit), its ray cone wide across the ray there (world units); view_axis as
// material_environment's. Unknown as material_hit's
Material material_hit_cone(Committed c, vec3 d, float wide, vec3 view_axis, uint frame_at)
{
    Material m;
    m.known = false;
    m.authored_roughness = false;
    uint material;
    vec2 st, uv[3];
    vec3 position[3];
    mat3 tbn;
    if (!hit_surface(c, material, st, uv, position, tbn))
        return m;
    // (the old light pass's cone_footprint, as its alpha test reads the same hit)
    vec2 dx, dy;
    cone_footprint(d, wide, position[1] - position[0], position[2] - position[0], uv, dx, dy);
    return material_environment(material, st, dx, dy, tbn, view_axis, frame_at);
}

// ... any class: the structure's (material_environment) or a model's (material_model, with its instance's object's
// colours from the hit table's instance colours at instances_at); M4's hit shading
Material material_hit_cone_any(rayQueryEXT q, vec3 d, float wide, vec3 view_axis, uint frame_at, uint instances_at)
{
    Material m;
    m.known = false;
    m.authored_roughness = false;
    uint material;
    vec2 st, uv[3];
    vec3 position[3];
    mat3 tbn;
    if (!hit_surface(q, material, st, uv, position, tbn))
        return m;
    vec2 dx, dy;
    cone_footprint(d, wide, position[1] - position[0], position[2] - position[0], uv, dx, dy);
    if ((table.words[HIT_EVALS + material * 32u + 1u] & 15u) == EVAL_CLASS_MODEL)
    {
        vec3 si, cc;
        instance_colours(instances_at, uint(rayQueryGetIntersectionInstanceIdEXT(q, true)), material, si, cc);
        return material_model(material, st, dx, dy, tbn, d, si, cc, frame_at);
    }
    return material_environment(material, st, dx, dy, tbn, view_axis, frame_at);
}
#endif
