// LT2_REFLECT_WF_COMMON.GLSL
//
// Shared compact packing, indirect dispatch, and lightweight trace/composite helpers
// for Wave 17 Wavefront Glass & Water reflections. Reuses the idle PT wavefront scratch
// buffers (WF_BUF_COUNTS/RAYS/HITS bound at LT2_BUFFER_OWN_DIRECT + 0..2).
#ifndef LT2_REFLECT_WF_COMMON_GLSL
#define LT2_REFLECT_WF_COMMON_GLSL

#define RWF_BUF_COUNTS (LT2_BUFFER_OWN_DIRECT + 0)
#define RWF_BUF_RAYS   (LT2_BUFFER_OWN_DIRECT + 1)
#define RWF_BUF_HITS   (LT2_BUFFER_OWN_DIRECT + 2)

// Words 276..283 (bytes 1104..1135) of PT's wf_counts (PT_WF_COUNT_BYTES = 1152 B = 288 words):
// strictly clear of words 0..15 (PT headers & sky/sun flags), 16..271 (ray-sort), 272..275
// (cross-frame persistent prev_vis/curr_vis sky/sun latch!), and 288+ (probe).
#define RWF_HDR_BSP    276u
#define RWF_HDR_MODEL  280u
#define RWF_HDR_WATER  276u

#ifndef LT2_BAKE_HEADER
#define LT2_BAKE_HEADER 0u
#endif

#ifndef LT2_REFLECT_GLASS_LAYER
#define LT2_REFLECT_GLASS_LAYER (LT2_IMAGE_OWN_REFLECT + 1)
#define LT2_REFLECT_GLASS_LIGHT (LT2_IMAGE_OWN_REFLECT + 2)
#define LT2_REFLECT_GLASS_RATIO (LT2_IMAGE_OWN_REFLECT + 6)
#endif
#ifndef LT2_REFLECT_GLASS_CURR
#define LT2_REFLECT_GLASS_CURR      (LT2_IMAGE_OWN_REFLECT + 2)
#define LT2_REFLECT_GLASS_HIST_PREV (LT2_IMAGE_OWN_REFLECT + 4)
#define LT2_REFLECT_GLASS_HIST_CURR (LT2_IMAGE_OWN_REFLECT + 5)
#endif

#ifndef LT2_MASK_REFLECTIONS
#define LT2_MASK_REFLECTIONS 0x1Bu
#endif
#ifndef LT2_PATH_MASK_PLAYER
#define LT2_PATH_MASK_PLAYER 0x08u
#endif
#ifndef LT2_MASK_REFLECTIONS_GLASS
#define LT2_MASK_REFLECTIONS_GLASS (LT2_MASK_REFLECTIONS & ~LT2_PATH_MASK_PLAYER)
#endif
#ifndef LT2_REFLECT_REACH
#define LT2_REFLECT_REACH 4096.0
#endif
#ifndef LT2_REFLECT_SUN_AT_HIT
#define LT2_REFLECT_SUN_AT_HIT 1u
#endif

float rwf_luminance(vec3 c)
{
    return dot(c, vec3(0.2126, 0.7152, 0.0722));
}

vec2 rwf_fold(vec3 n)
{
    vec2 p = n.xy / max(abs(n.x) + abs(n.y) + abs(n.z), 1.0e-8);
    if (n.z < 0.0)
        p = (1.0 - abs(p.yx)) * vec2(p.x >= 0.0 ? 1.0 : -1.0, p.y >= 0.0 ? 1.0 : -1.0);
    return clamp(p, vec2(-1.0), vec2(1.0));
}

uint rwf_pack_rgb9e5(vec3 rgb)
{
    vec3 c = clamp(rgb, vec3(0.0), vec3(65408.0));
    float max_c = max(c.r, max(c.g, c.b));
    if (!(max_c > 0.0))
        return 0u;
    int exp_shared = max(-15, int(floor(log2(max_c))) + 1);
    float denom = exp2(float(exp_shared - 9));
    uvec3 m = uvec3(round(c / denom));
    if (max(m.r, max(m.g, m.b)) == 512u)
    {
        exp_shared++;
        denom *= 2.0;
        m = uvec3(round(c / denom));
    }
    m = min(m, uvec3(511u));
    uint exp_biased = uint(clamp(exp_shared + 15, 0, 31));
    return m.r | (m.g << 9u) | (m.b << 18u) | (exp_biased << 27u);
}

vec3 rwf_unpack_rgb9e5(uint p)
{
    if (p == 0u)
        return vec3(0.0);
    int exp_shared = int(p >> 27u) - 15 - 9;
    float scale = exp2(float(exp_shared));
    return vec3(float(p & 511u), float((p >> 9u) & 511u), float((p >> 18u) & 511u)) * scale;
}

void rwf_indirect_update(uint hdr, uint new_n)
{
    uint new_groups = (new_n + 63u) >> 6u;
    if (new_groups > 0u)
    {
        uint gx = min(new_groups, 65535u);
        uint gy = (new_groups + 65534u) / 65535u;
        atomicMax(lt2_buffers[RWF_BUF_COUNTS].words[hdr + 0u], gx);
        atomicMax(lt2_buffers[RWF_BUF_COUNTS].words[hdr + 1u], gy);
        atomicMax(lt2_buffers[RWF_BUF_COUNTS].words[hdr + 2u], 1u);
    }
}

#if !defined(RWF_TRACE_ONLY) && !defined(RWF_RESOLVE_ONLY)
mat4x3 rwf_instance_to_world(uint instance)
{
    uint at = pass.scene_at.x + SCENE_INSTANCE_OFFSET + pass.scene_at.y * SCENE_INSTANCE_COPY +
        min(instance, SCENE_INSTANCES_MOST - 1u) * SCENE_INSTANCE_WORDS + SCENE_INSTANCE_TRANSFORM;
    vec4 r0 = uintBitsToFloat(uvec4(table.words[at + 0u], table.words[at + 1u], table.words[at + 2u], table.words[at + 3u]));
    vec4 r1 = uintBitsToFloat(uvec4(table.words[at + 4u], table.words[at + 5u], table.words[at + 6u], table.words[at + 7u]));
    vec4 r2 = uintBitsToFloat(uvec4(table.words[at + 8u], table.words[at + 9u], table.words[at + 10u], table.words[at + 11u]));
    return mat4x3(vec3(r0.x, r1.x, r2.x), vec3(r0.y, r1.y, r2.y), vec3(r0.z, r1.z, r2.z), vec3(r0.w, r1.w, r2.w));
}
#endif

#ifdef RWF_TRACE_ONLY

vec3 lt2_sky_radiance_lod(vec3 d, float lod)
{
    if (textureSize(lt2_float[LT2_IMAGE_SKY_MIP], 0).x >= 256)
        return max(textureLod(sampler2D(lt2_float[LT2_IMAGE_SKY_MIP], lt2_linear),
            sky_square(normalize(d)), lod).rgb, vec3(0.0));
    if (textureSize(lt2_float[LT2_IMAGE_SKY], 0).x != 2 * SKY_SIZE)
        return vec3(0.0);
    vec2 q = sky_square(normalize(d)) * float(SKY_SIZE) - 0.5;
    ivec2 i = ivec2(floor(q));
    vec2 f = q - vec2(i);
    ivec2 top = ivec2(SKY_SIZE - 1);
    vec3 a = texelFetch(lt2_float[LT2_IMAGE_SKY], clamp(i, ivec2(0), top), 0).rgb;
    vec3 b = texelFetch(lt2_float[LT2_IMAGE_SKY], clamp(i + ivec2(1, 0), ivec2(0), top), 0).rgb;
    vec3 c = texelFetch(lt2_float[LT2_IMAGE_SKY], clamp(i + ivec2(0, 1), ivec2(0), top), 0).rgb;
    vec3 e = texelFetch(lt2_float[LT2_IMAGE_SKY], clamp(i + ivec2(1, 1), ivec2(0), top), 0).rgb;
    return max(mix(mix(a, b, f.x), mix(c, e, f.x), f.y), vec3(0.0));
}

vec3 lt2_sky_lobe(vec3 d, float alpha)
{
    float mip_size = float(textureSize(lt2_float[LT2_IMAGE_SKY_MIP], 0).x);
    if (mip_size >= 256.0)
    {
        float lod = clamp(log2(max(alpha * (mip_size / 1.77245385), 1.0)), 0.0, 8.0);
        vec3 filtered = lt2_sky_radiance_lod(d, lod);
        float sh_w = smoothstep(0.45, 0.90, alpha);
        if (sh_w <= 0.0 || textureSize(lt2_float[LT2_IMAGE_SKY], 0).x != 2 * SKY_SIZE)
            return filtered;
        float a2 = alpha * alpha;
        vec3 smooth_sky = vec3(0.0);
        vec3 u = normalize(d);
        for (int i = 0; i < 9; i++)
        {
            float band = i == 0 ? 0.0 : i < 4 ? 2.0 : 6.0;
            smooth_sky += exp(-band * a2) * texelFetch(lt2_float[LT2_IMAGE_SKY], ivec2(SKY_SIZE + i, SKY_SH_ROW), 0).rgb *
                sky_sh_basis(i, u);
        }
        return max(mix(filtered, max(smooth_sky, vec3(0.0)), sh_w), vec3(0.0));
    }
    vec3 sharp = lt2_sky_radiance_lod(d, 0.0);
    if (alpha <= 1.0e-2 || textureSize(lt2_float[LT2_IMAGE_SKY], 0).x != 2 * SKY_SIZE)
        return sharp;
    float a2 = alpha * alpha;
    vec3 smooth_sky = vec3(0.0);
    vec3 u = normalize(d);
    for (int i = 0; i < 9; i++)
    {
        float band = i == 0 ? 0.0 : i < 4 ? 2.0 : 6.0;
        smooth_sky += exp(-band * a2) * texelFetch(lt2_float[LT2_IMAGE_SKY], ivec2(SKY_SIZE + i, SKY_SH_ROW), 0).rgb *
            sky_sh_basis(i, u);
    }
    return max(mix(max(smooth_sky, vec3(0.0)), sharp, exp(-12.0 * a2)), vec3(0.0));
}

#define RWF_MATERIAL_TRANSPARENT 4u
#define RWF_TRANSMISSION_ALPHA 2u
#define RWF_TRANSMISSION_SHAPE 3u
#define RWF_TRANSMISSION_MODE_SHIFT 24
#define RWF_TRANSMISSION_SCALE 127.0

float rwf_pixel_angle(float width)
{
    return 2.0 * length(pass.camera[2].xyz) /
        (length(camera_axis(pass.camera[1].xyz, pass.camera[2].xyz, pass.camera[3].xyz)) * max(width, 1.0));
}

float rwf_ray_lift(float wide)
{
    return 0.004 + 1.5 * wide;
}

void rwf_cone_footprint(vec3 d, float wide, vec3 e1, vec3 e2, vec2 uv[3], out vec2 dx, out vec2 dy)
{
    dx = dy = vec2(0.0);
    vec3 plane = cross(e1, e2);
    float area = dot(plane, plane);
    if (area < 1.0e-24)
        return;
    float inv_len = inversesqrt(area);
    vec3 n_p = plane * inv_len;
    float dn = dot(d, n_p);
    float cos_t = abs(dn);
    if (cos_t < 1.0e-10)
        return;
    vec3 proj = d - dn * n_p;
    float p2 = dot(proj, proj);
    vec3 t_maj, t_min;
    if (p2 > 1.0e-12)
    {
        t_maj = proj * inversesqrt(p2);
        t_min = cross(n_p, t_maj);
    }
    else
    {
        float s = n_p.z >= 0.0 ? 1.0 : -1.0, a = -1.0 / (s + n_p.z), c = n_p.x * n_p.y * a;
        t_maj = vec3(1.0 + s * n_p.x * n_p.x * a, s * c, -s * n_p.x);
        t_min = vec3(c, s + n_p.y * n_p.y * a, -n_p.y);
    }
    vec3 v_maj = t_maj * (wide / max(cos_t, 0.01));
    vec3 v_min = t_min * wide;
    vec3 k1 = cross(e2, n_p) * inv_len;
    vec3 k2 = cross(n_p, e1) * inv_len;
    vec2 du1 = uv[1] - uv[0], du2 = uv[2] - uv[0];
    dx = dot(v_maj, k1) * du1 + dot(v_maj, k2) * du2;
    dy = dot(v_min, k1) * du1 + dot(v_min, k2) * du2;
}

uint rwf_candidate_material(rayQueryEXT q)
{
    uint mesh = uint(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(q, false)) & (HIT_MESHES - 1u);
    uint record = mesh << 2;
    uint primitive = uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, false)) + table.words[record + 3u];
    uint material_word = table.words[table.words[record + 2u] + (primitive >> 1)];
    return HIT_MATERIALS + (((material_word >> ((primitive & 1u) << 4)) & 0xFFFFu) << 4);
}

vec4 rwf_candidate_texel(rayQueryEXT q, vec3 d, vec2 cone, uint at)
{
    uint mesh = uint(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(q, false)) & (HIT_MESHES - 1u);
    uint record = mesh << 2;
    uint primitive = uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, false)) + table.words[record + 3u];
    uint corners = table.words[record] + primitive * 3u, attributes = table.words[record + 1u];
    uint positions = table.words[record + 2u] + ((attributes - table.words[record]) / 3u + 1u) / 2u;
    mat4x3 to_world = rayQueryGetIntersectionObjectToWorldEXT(q, false);
    vec2 uv[3];
    vec3 position[3];
    for (int corner = 0; corner < 3; corner++)
    {
        uint index = table.words[corners + uint(corner)], first = attributes + index * 6u, where = positions + index * 3u;
        uv[corner] = vec2(uintBitsToFloat(table.words[first]), uintBitsToFloat(table.words[first + 1u]));
        position[corner] = to_world * vec4(uintBitsToFloat(table.words[where]), uintBitsToFloat(table.words[where + 1u]),
            uintBitsToFloat(table.words[where + 2u]), 1.0);
    }
    vec2 scale = vec2(uintBitsToFloat(table.words[at + 5u]), uintBitsToFloat(table.words[at + 6u]));
    vec2 b = rayQueryGetIntersectionBarycentricsEXT(q, false);
    vec2 st = (uv[0] + (uv[1] - uv[0]) * b.x + (uv[2] - uv[0]) * b.y) * scale;
    vec2 dx, dy;
    rwf_cone_footprint(d, cone.x + cone.y * rayQueryGetIntersectionTEXT(q, false), position[1] - position[0],
        position[2] - position[0], uv, dx, dy);
    uint slot = min(table.words[at + 4u], HIT_TEXTURES - 1u);
    return textureGrad(hit_textures[nonuniformEXT(slot)], st, dx * scale, dy * scale);
}

bool rwf_candidate_taken_cut(rayQueryEXT q, vec3 d, vec2 cone, out vec3 through, out bool cut)
{
    through = vec3(1.0);
    cut = false;
    if (rayQueryGetIntersectionGeometryIndexEXT(q, false) != 1)
        return true;
    uint at = rwf_candidate_material(q);
    bool transparent = (table.words[at + 2u] & RWF_MATERIAL_TRANSPARENT) != 0u;
    vec4 texel = !transparent ? rwf_candidate_texel(q, d, vec2(0.0), at) :
        table.words[at + 4u] != 0u ? rwf_candidate_texel(q, d, cone, at) : vec4(1.0);
    if (!transparent)
        return texel.a > uintBitsToFloat(table.words[at + 3u]);
    uint word = table.words[at + 15u], mode = word >> RWF_TRANSMISSION_MODE_SHIFT;
    if (mode == RWF_TRANSMISSION_SHAPE && !(texel.a > uintBitsToFloat(table.words[at + 3u])))
    {
        cut = true;
        return false;
    }
    vec3 let_through = mode == RWF_TRANSMISSION_ALPHA ? vec3(1.0 - texel.a) :
        unpackUnorm4x8(word).rgb * (255.0 / RWF_TRANSMISSION_SCALE) * (mode == RWF_TRANSMISSION_SHAPE ? vec3(1.0) :
        texel.rgb);
    through = pow(max(let_through, vec3(0.0)), vec3(2.2));
    return false;
}

bool rwf_candidate_taken(rayQueryEXT q, vec3 d, vec2 cone, out vec3 through)
{
    bool cut;
    return rwf_candidate_taken_cut(q, d, cone, through, cut);
}

vec3 rwf_committed_normal(rayQueryEXT q, vec3 d)
{
    uint mesh = uint(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(q, true)) & (HIT_MESHES - 1u);
    uint record = mesh << 2;
    uint primitive = uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, true)) + table.words[record + 3u];
    uint corners = table.words[record] + primitive * 3u, attributes = table.words[record + 1u];
    uint positions = table.words[record + 2u] + ((attributes - table.words[record]) / 3u + 1u) / 2u;
    mat4x3 to_world = rayQueryGetIntersectionObjectToWorldEXT(q, true);
    vec3 p[3];
    for (int corner = 0; corner < 3; corner++)
    {
        uint index = table.words[corners + uint(corner)], where = positions + index * 3u;
        p[corner] = to_world * vec4(uintBitsToFloat(table.words[where]), uintBitsToFloat(table.words[where + 1u]),
            uintBitsToFloat(table.words[where + 2u]), 1.0);
    }
    vec3 n = cross(p[1] - p[0], p[2] - p[0]);
    float n2 = dot(n, n);
    n = n2 > 1.0e-12 ? (n * inversesqrt(n2)) : -d;
    if (dot(n, d) > 0.0)
        n = -n;
    return n;
}

bool rwf_trace_primary(vec3 origin, vec3 d, uint mask, vec2 cone,
    out float t_hit, out uint primitive, out uint instance, out uint sbt, out uint custom, out uint geom,
    out vec2 bary, out vec3 through)
{
    t_hit = LT2_REFLECT_REACH;
    through = vec3(1.0);
    vec3 through0 = vec3(1.0), through1 = vec3(1.0);
    float t0 = 0.0, t1 = 0.0;
    int taken = 0;
    rayQueryEXT q;
    LT2_RAY_WALK(q, rayQueryInitializeEXT(q, scene, 0u, mask, origin, 0.0, d, LT2_REFLECT_REACH))
    {
        vec3 let_through;
        if (rwf_candidate_taken(q, d, cone, let_through))
            rayQueryConfirmIntersectionEXT(q);
        else if (any(notEqual(let_through, vec3(1.0))))
        {
            float t = rayQueryGetIntersectionTEXT(q, false);
            through *= let_through;
            if (taken == 0)
            {
                t0 = t;
                through0 = let_through;
            }
            else if (taken == 1)
            {
                t1 = t;
                through1 = let_through;
            }
            taken++;
        }
    }
    if (rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT)
        return false;
    t_hit = rayQueryGetIntersectionTEXT(q, true);
    primitive = uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, true));
    instance = uint(rayQueryGetIntersectionInstanceIdEXT(q, true));
    sbt = uint(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(q, true));
    custom = uint(rayQueryGetIntersectionInstanceCustomIndexEXT(q, true));
    geom = uint(rayQueryGetIntersectionGeometryIndexEXT(q, true));
    bary = rayQueryGetIntersectionBarycentricsEXT(q, true);
    if (taken > 0 && taken <= 2)
        through = (t0 <= t_hit ? through0 : vec3(1.0)) * (taken > 1 && t1 <= t_hit ? through1 : vec3(1.0));
    return true;
}

#endif // RWF_TRACE_ONLY

#ifdef RWF_GLASS

#define LT2_GLASS_F0 0.04
#define LT2_GLASS_OWN_SCREEN LT2_REFLECT_GLASS_RATIO

vec3 rwf_fast_gamma22(vec3 x)
{
    vec3 c = max(x, vec3(0.0));
    if (any(greaterThan(c, vec3(1.0))))
        return pow(c, vec3(2.2));
    // Pure-VALU degree-5 minimax on [0, 1]: 0 SFU ops, max error 0.000317 (0.08/255), exact 0->0 and 1->1.
    vec3 c2 = c * c;
    vec3 even = -0.62777650 * c2 + 0.58517456;
    vec3 odd = 0.21175447 * c2 + 0.83084750;
    return c2 * (even + c * odd);
}

vec3 rwf_fast_inv_gamma22(vec3 x)
{
    vec3 c = max(x, vec3(0.0));
    if (any(greaterThan(c, vec3(1.0))))
        return pow(c, vec3(1.0 / 2.2));
    // Single-sqrt degree-6 minimax on [0, 1]: 1 SFU op/channel (half of pow), strictly monotonic,
    // max error 0.001218 (0.31/255), exact 0->0 and 1->1.
    vec3 s = sqrt(c);
    vec3 p = -3.03369761 * s + 9.77345848;
    p = p * s - 12.14253807;
    p = p * s + 7.37253475;
    p = p * s - 2.39139104;
    p = p * s + 1.42163348;
    return s * p;
}

vec3 rwf_glass_clamp_rad(vec3 radiance)
{
    if (any(isnan(radiance)) || any(isinf(radiance)))
        return vec3(0.0);
    radiance = max(radiance, vec3(0.0));
    float rad_lum = rwf_luminance(radiance);
    if (rad_lum > 3.0)
        radiance *= 3.0 / rad_lum;
    return radiance;
}

float rwf_glass_border_fade_from_zw(uvec2 cw_zw, float glass_dist, float inv_glass_dist)
{
    if (cw_zw.x == 0u || lt2_first_person(cw_zw.y))
        return 1.0;
    float c_d = uintBitsToFloat(cw_zw.x);
    if (!(c_d > 0.0))
        return 1.0;
    float dz = c_d - glass_dist;
    float gap = dz * inv_glass_dist;
    // Fade only truly coplanar 1px frame seams (dz < 0.004 wu), preserving full optical
    // reflections on close-clearance curved visors (Pilot R4 visor sits +2.52mm = 0.00252 wu
    // ahead of the pilot's face) and cockpit canopies.
    float clear_w = max(smoothstep(0.001, 0.012, gap), smoothstep(0.0005, 0.0045, dz));
    return mix(0.55, 1.0, clear_w);
}

float rwf_glass_border_fade(ivec2 pixel, float glass_dist, ivec4 viewport)
{
    if (!(glass_dist > 0.01) || !all(lessThan(viewport.xy, viewport.zw)))
        return 1.0;
    ivec2 full_sz = textureSize(lt2_uint[LT2_IMAGE_FULL_INPUTS], 0);
    if (full_sz.x <= 1 || full_sz.y <= 1)
        return 1.0;
    vec2 vp_scale = vec2(full_sz) / max(vec2(viewport.zw - viewport.xy), vec2(1.0));
    ivec2 g_px = clamp(ivec2((vec2(pixel) + 0.5 - vec2(viewport.xy)) * vp_scale), ivec2(0), full_sz - 1);
    uvec4 cw = lt2_fetch_uint(LT2_IMAGE_FULL_INPUTS, g_px);
    return rwf_glass_border_fade_from_zw(cw.zw, glass_dist, 1.0 / max(glass_dist, 1.0e-3));
}

// Physical thin-shell dielectric optics (optical glass/polycarbonate IOR = 1.52):
//   - Snell's law refracted cosine & oblique path length:
//       cos_t = sqrt(max(0.42, 1.0 - (1.0 - NoV^2) / IOR^2)), path_len = 1.0 / cos_t
//   - Exact unpolarized air-dielectric single-interface Fresnel F1 (softened on frosted
//     etched cuts glass_alpha > 0 so microfacet slope variance never spikes into dots)
//   - Exact dual-interface thin-shell multiple-bounce reflectance:
//       F_thin = F1 + (1 - F1)^2 * F1 * T^2 / (1 - F1^2 * T^2)
//   - Physical Beer-Lambert oblique path-length attenuation on the refracted scene behind
//     (whose normal-incidence tint T_0 was already applied by Halo's sgla Pass 1 tint draw):
//       T_behind = ((1 - F1)^2 / (1 - F1^2 * T^2)) * pow(T_oblique, path_len - 1.0)
//     Straight-through clear/Forerunner glass (path_len == 1.0) stays crystal clear, while
//     curved smoked panes (Pilot R4 visor, Pelican/Banshee canopy) naturally deepen in smoke
//     tint and wrap crisp Fresnel specular around grazing silhouettes.
void rwf_glass_thin_shell_optics(float ndv, float glass_alpha, out vec3 f_thin, out vec3 t_behind)
{
    const float GLASS_IOR = 1.52;
    const float GLASS_INV_IOR2 = 1.0 / (GLASS_IOR * GLASS_IOR);
    const vec3 GLASS_SLAB_TINT = vec3(0.68, 0.78, 0.85);
    const vec3 GLASS_OBLIQUE_TINT = vec3(0.48, 0.625, 0.74);

    float c_i = clamp(ndv, 0.0, 1.0);
    float cos_t = sqrt(max(0.42, 1.0 - (1.0 - c_i * c_i) * GLASS_INV_IOR2));
    float path_len = 1.0 / cos_t;

    float rs = (c_i - GLASS_IOR * cos_t) / max(c_i + GLASS_IOR * cos_t, 1.0e-5);
    float rp = (GLASS_IOR * c_i - cos_t) / max(GLASS_IOR * c_i + cos_t, 1.0e-5);
    float f1_smooth = clamp(0.5 * (rs * rs + rp * rp), 0.0, 1.0);

    float frost_t = smoothstep(0.015, 0.25, glass_alpha);
    float om = 1.0 - c_i;
    float om2 = om * om;
    float f1_frosted = 0.0426 + (0.68 - 0.0426) * (om2 * om2);
    float f1 = mix(f1_smooth, min(f1_smooth, f1_frosted), frost_t * 0.65);

    vec3 T_slab = pow(GLASS_SLAB_TINT, vec3(path_len));
    vec3 T2 = T_slab * T_slab;
    float om_f1 = 1.0 - f1;
    vec3 denom = max(vec3(1.0) - (f1 * f1) * T2, vec3(1.0e-4));

    f_thin = clamp(vec3(f1) + ((om_f1 * om_f1 * f1) * T2) / denom, vec3(0.0), vec3(1.0));
    vec3 extra_atten = pow(GLASS_OBLIQUE_TINT, vec3(max(path_len - 1.0, 0.0) * (1.0 - 0.55 * frost_t)));
    t_behind = clamp(((om_f1 * om_f1) / denom) * extra_atten, vec3(0.0), vec3(1.0));
}

vec3 rwf_glass_direct_lights(vec3 p, vec3 n, vec3 view_dir, float glass_alpha, uvec2 range)
{
    if (range.y == 0u)
        return vec3(0.0);
    float ndv = max(dot(n, view_dir), 1.0e-4);
    // Toksvig quadrature broadening: keep flat glass panes crisp and glossy (0.048),
    // while etched/beveled bump cuts broaden into smoother frosted highlights (up to 0.34).
    float base_alpha = clamp(sqrt(0.048 * 0.048 + glass_alpha * glass_alpha), 0.048, 0.34);
    float dust_albedo = mix(0.020, 0.14, smoothstep(0.02, 0.24, glass_alpha));
    vec3 sum_glint = vec3(0.0);
    vec3 sum_dust = vec3(0.0);
    uint count = min(range.y, 8u);
    for (uint i = 0u; i < count; ++i)
    {
        uint row = lt2_light_row(range.x + i);
        // Reject geometry-traced / non-specular lights in 1 texel fetch (16 B) instead of 8 (128 B).
        uint flags = lt2_light_flags(row);
        if ((flags & (LT2_LIGHT_FLAG_NO_SPECULAR | LT2_LIGHT_FLAG_STILL | LT2_LIGHT_FLAG_LIGHTMAP |
            LT2_LIGHT_FLAG_INSTANCES | 4096u)) != 0u ||
            ((flags & LT2_LIGHT_FLAG_GLOWING) != 0u && (flags & LT2_LIGHT_FLAG_PROJECTILE) == 0u))
            continue;
        Lt2Light lt = lt2_light_record(row);
        int shape = int(lt.axis.w + 0.5);
        if (shape == LT2_LIGHT_SUN)
            continue;
        if (lt.position.w > 0.0)
        {
            vec3 dl = p - lt.position.xyz;
            float max_r = lt.position.w + max(lt.extent.x, 0.0) +
                (shape == LT2_LIGHT_LINE ? max(lt.extent.z, 0.0) : 0.0);
            if (dot(dl, dl) >= max_r * max_r)
                continue;
        }
        Lt2LightMore lm = lt2_light_more(row);
        vec3 q = lt2_light_nearest(lt, p);
        vec3 e = lt2_light_unshadowed(lt, lm, q, p, n, n);
        if (!(rwf_luminance(e) > 1.0e-5))
            continue;
        vec3 to_l = q - p;
        float d2 = dot(to_l, to_l);
        if (!(d2 > 1.0e-8))
            continue;
        float inv_d = inversesqrt(d2);
        vec3 L = to_l * inv_d;
        float ndl = max(dot(n, L), 1.0e-4);
        float d = d2 * inv_d;
        float alpha_eff = clamp(base_alpha + max(lt.extent.x, 0.0) / (2.0 * d + 0.25), 0.048, 0.55);
        vec3 H_sum = view_dir + L;
        float h2 = dot(H_sum, H_sum);
        vec3 H = h2 > 1.0e-12 ? (H_sum * inversesqrt(h2)) : n;
        float ndh = max(dot(n, H), 0.0);
        float vdh = clamp(dot(view_dir, H), 0.0, 1.0);
        float a2 = alpha_eff * alpha_eff;
        float den = (1.0 - ndh * ndh) + ndh * ndh * a2;
        float sv = sqrt(a2 + (1.0 - a2) * ndv * ndv);
        float sl = sqrt(a2 + (1.0 - a2) * ndl * ndl);
        float vis = 0.5 / max(ndl * sv + ndv * sl, 1.0e-6);
        vec3 f_thin_h, t_unused_h;
        rwf_glass_thin_shell_optics(vdh, glass_alpha, f_thin_h, t_unused_h);
        bool is_flashlight = (lm.flags & LT2_LIGHT_FLAG_FLASHLIGHT) != 0u;
        vec3 glint = e * (f_thin_h * (a2 * vis / max(den * den, 1.0e-10)));
        sum_glint += glint * (is_flashlight ? 1.0 : 0.65);
        sum_dust += e * (dust_albedo * (is_flashlight ? 1.0 : 0.45));
    }
    if (any(isnan(sum_glint)) || any(isinf(sum_glint)))
        sum_glint = vec3(0.0);
    if (any(isnan(sum_dust)) || any(isinf(sum_dust)))
        sum_dust = vec3(0.0);
    sum_glint = max(sum_glint, vec3(0.0));
    sum_dust = max(sum_dust, vec3(0.0));
    float glint_lum = rwf_luminance(sum_glint);
    if (glint_lum > 2.0)
        sum_glint *= 2.0 / glint_lum;
    float dust_lum = rwf_luminance(sum_dust);
    if (dust_lum > 0.55)
        sum_dust *= 0.55 / dust_lum;
    vec3 total = sum_glint + sum_dust;
    float total_lum = rwf_luminance(total);
    if (total_lum > 2.2)
        total *= 2.2 / total_lum;
    return total;
}

void rwf_glass_composite_quad_alpha(ivec2 base, uint quad_mask, vec3 p, vec3 l, vec3 radiance,
    float glass_alpha, ivec4 viewport, int own_block_w, bool allow_direct_lights)
{
    if (quad_mask == 0u)
        return;
    radiance = rwf_glass_clamp_rad(radiance);

    bool traced_add = own_block_w < 0;
    bool is_pure_linear = ((traced_add ? -own_block_w : own_block_w) - 1) != 0;

    vec3 to_p = p - pass.camera[0].xyz;
    float glass_dist = length(to_p);
    vec3 v = glass_dist > 1.0e-6 ? (to_p / glass_dist) : vec3(0.0, 0.0, -1.0);
    vec3 m = l - v;
    vec3 n = dot(m, m) > 1.0e-8 ? normalize(m) : -v;
    float ndv_abs = abs(dot(n, v));
    float frost_t = smoothstep(0.015, 0.25, glass_alpha);
    vec3 f_thin, t_behind;
    rwf_glass_thin_shell_optics(clamp(-dot(v, n), 0.0, 1.0), glass_alpha, f_thin, t_behind);
    // Smooth curved panes (Pilot visor, Pelican/Banshee canopy: frost_t == 0) preserve grazing
    // thin-shell Fresnel wrap around silhouettes instead of dimming out; etched/bumped grooves
    // (frost_t > 0, e.g. b40_ctrlglass) retain gentle grazing fade to avoid groove-edge dots.
    float edge_smooth = mix(0.86, 1.0, smoothstep(0.003, 0.025, ndv_abs));
    float edge_frosted = smoothstep(0.02, 0.08, ndv_abs);
    float edge_fade = traced_add ? 1.0 : mix(edge_smooth, edge_frosted, frost_t);
    if (!(max(f_thin.r, max(f_thin.g, f_thin.b)) * edge_fade > 0.0) || any(isnan(f_thin)) || any(isinf(f_thin)))
        return;

    // On frosted/etched bevel cuts (cut_alpha > 0), softly compress high-contrast mirror glints
    // so etched patterns read as satin-frosted rather than harsh specular fireflies.
    vec3 rad_eff = frost_t > 0.005
        ? mix(radiance, radiance / (1.0 + 0.18 * rwf_luminance(radiance)), frost_t * 0.65)
        : radiance;

    vec3 direct_light = vec3(0.0);
    if (!traced_add && allow_direct_lights && pass.lane[LT2_LANE_LIGHTS].y != 0u)
    {
        uvec2 light_range = lt2_lights_at(p);
        if (light_range.y != 0u)
            direct_light = rwf_glass_direct_lights(p, n, -v, glass_alpha, light_range);
    }

    ivec2 full_sz = ivec2(0);
    bool has_border_fade = !traced_add && (glass_dist > 0.01) && all(lessThan(viewport.xy, viewport.zw));
    if (has_border_fade)
    {
        full_sz = textureSize(lt2_uint[LT2_IMAGE_FULL_INPUTS], 0);
        has_border_fade = (full_sz.x > 1 && full_sz.y > 1);
    }
    ivec2 full_hi = full_sz - 1;
    vec2 vp_min = vec2(viewport.xy);
    vec2 vp_scale = has_border_fade ? (vec2(full_sz) / max(vec2(viewport.zw - viewport.xy), vec2(1.0))) : vec2(1.0);
    float inv_glass_dist = 1.0 / max(glass_dist, 1.0e-3);

    // Phase 1: Issue all 2x2 screen & depth reads BEFORE any imageStore to eliminate
    // 4x serialized read-after-write aliasing hazards on LT2_GLASS_OWN_SCREEN.
    vec4 scr[4];
    uvec2 cw_zw[4];
    for (uint qi = 0u; qi < 4u; ++qi)
    {
        if (((quad_mask >> qi) & 1u) == 0u)
            continue;
        ivec2 pixel = base + ivec2(int(qi & 1u), int(qi >> 1u));
        scr[qi] = texelFetch(lt2_float[LT2_GLASS_OWN_SCREEN], pixel, 0);
        if (has_border_fade)
        {
            ivec2 g_px = clamp(ivec2((vec2(pixel) + 0.5 - vp_min) * vp_scale), ivec2(0), full_hi);
            cw_zw[qi] = lt2_fetch_uint(LT2_IMAGE_FULL_INPUTS, g_px).zw;
        }
    }

    // Phase 2: Shade and write all active pixels in the 2x2 quad.
    for (uint qi = 0u; qi < 4u; ++qi)
    {
        if (((quad_mask >> qi) & 1u) == 0u)
            continue;
        float fade = traced_add ? 1.0 :
            (edge_fade * (has_border_fade ? rwf_glass_border_fade_from_zw(cw_zw[qi], glass_dist, inv_glass_dist) : 1.0));
        vec3 f_eff = f_thin * fade;
        if (!(max(f_eff.r, max(f_eff.g, f_eff.b)) > 0.0) || any(isnan(f_eff)) || any(isinf(f_eff)))
            continue;
        vec3 refl_rgb = max(rad_eff * f_eff + direct_light * fade, vec3(0.0));
        if (any(isnan(refl_rgb)) || any(isinf(refl_rgb)))
            continue;
        vec3 keep_behind = traced_add ? vec3(1.0) : mix(vec3(1.0), t_behind, fade);
        vec4 screen = scr[qi];
        vec3 scr_rgb = vec3(
            (isnan(screen.r) || isinf(screen.r)) ? 0.0 : max(screen.r, 0.0),
            (isnan(screen.g) || isinf(screen.g)) ? 0.0 : max(screen.g, 0.0),
            (isnan(screen.b) || isinf(screen.b)) ? 0.0 : max(screen.b, 0.0));
        vec3 behind = is_pure_linear ? scr_rgb : rwf_fast_gamma22(scr_rgb);
        if (!traced_add && frost_t > 0.005)
        {
            // Microfacet forward-scatter softens transmission contrast across etched bevel cuts
            // (zero dark-room lift: scales strictly with behind luminance & bounded env scatter).
            float b_lum = rwf_luminance(behind);
            behind = behind * (1.0 - 0.12 * frost_t) +
                vec3(b_lum * (0.08 * frost_t) / (1.0 + 0.5 * b_lum));
            refl_rgb += min(rad_eff, vec3(1.2)) * (0.045 * frost_t * fade);
        }
        vec3 seen = behind * keep_behind + refl_rgb;
        seen = vec3(
            (isnan(seen.r) || isinf(seen.r)) ? 0.0 : clamp(seen.r, 0.0, 512.0),
            (isnan(seen.g) || isinf(seen.g)) ? 0.0 : clamp(seen.g, 0.0, 512.0),
            (isnan(seen.b) || isinf(seen.b)) ? 0.0 : clamp(seen.b, 0.0, 512.0));
        ivec2 pixel = base + ivec2(int(qi & 1u), int(qi >> 1u));
        imageStore(lt2_float_out[LT2_GLASS_OWN_SCREEN], pixel,
            vec4(is_pure_linear ? seen : rwf_fast_inv_gamma22(seen), screen.a));
    }
}

void rwf_glass_composite_quad_ex(ivec2 base, uint quad_mask, vec3 p, vec3 l, vec3 radiance,
    ivec4 viewport, int own_block_w, bool allow_direct_lights)
{
    rwf_glass_composite_quad_alpha(base, quad_mask, p, l, radiance, 0.0, viewport, own_block_w, allow_direct_lights);
}

void rwf_glass_composite_quad(ivec2 base, uint quad_mask, vec3 p, vec3 l, vec3 radiance, ivec4 viewport, int own_block_w)
{
    rwf_glass_composite_quad_alpha(base, quad_mask, p, l, radiance, 0.0, viewport, own_block_w,
        pass.lane[LT2_LANE_LIGHTS].y != 0u);
}

void rwf_glass_composite_own(ivec2 pixel, vec3 p, vec3 l, vec3 radiance, ivec4 viewport, int own_block_w)
{
    rwf_glass_composite_quad(pixel, 1u, p, l, radiance, viewport, own_block_w);
}

#endif // RWF_GLASS

#endif // LT2_REFLECT_WF_COMMON_GLSL
