// MATERIAL_RELIEF.GLSL
//
// Shared bindless relief mapping and close-range BSP micro-rock detail helpers for
// compute primary-surface evaluation (lt/pt_eval_surface.glsl). Ported directly from
// lt/material_draw.frag using explicit world-position and UV ray differentials
// (zero dFdx/dFdy) and bindless hit_textures[nonuniformEXT(...)].
//
// Included after material.glsl (which provides HIT_TEXTURES, HIT_MATERIALS, HIT_EVALS,
// EVAL_*, table, hit_textures, eval_texel, eval_texel_mask, eval_texel_normal,
// eval_texel_orm, model_roughness, material_pt_apply_orm).

#ifndef MATERIAL_RELIEF_GLSL
#define MATERIAL_RELIEF_GLSL

// Precision-safe integer 3D hash for world-space micro-detail (no sin() drift at large canyon coordinates).
float env_rock_hash(ivec3 c)
{
    uvec3 q = uvec3(c) * uvec3(1597334677u, 3812015801u, 2798796415u);
    uint h = (q.x ^ q.y ^ q.z) * 1597334677u;
    h ^= h >> 16u;
    return float(h & 0x00FFFFFFu) * (1.0 / 16777216.0);
}

// Smooth 3D value noise with analytical spatial gradient: returns vec4(val in [-1, 1], dval/dp).
vec4 env_rock_noise3(vec3 p)
{
    vec3 pi = floor(p);
    ivec3 i = ivec3(pi);
    vec3 f = p - pi;
    vec3 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    vec3 du = 30.0 * f * f * (f * (f - 2.0) + 1.0);
    float n000 = env_rock_hash(i + ivec3(0, 0, 0));
    float n100 = env_rock_hash(i + ivec3(1, 0, 0));
    float n010 = env_rock_hash(i + ivec3(0, 1, 0));
    float n110 = env_rock_hash(i + ivec3(1, 1, 0));
    float n001 = env_rock_hash(i + ivec3(0, 0, 1));
    float n101 = env_rock_hash(i + ivec3(1, 0, 1));
    float n011 = env_rock_hash(i + ivec3(0, 1, 1));
    float n111 = env_rock_hash(i + ivec3(1, 1, 1));
    float k0 = n000;
    float k1 = n100 - n000;
    float k2 = n010 - n000;
    float k3 = n001 - n000;
    float k4 = n000 - n100 - n010 + n110;
    float k5 = n000 - n010 - n001 + n011;
    float k6 = n000 - n100 - n001 + n101;
    float k7 = -n000 + n100 + n010 - n110 + n001 - n101 - n011 + n111;
    float val = k0 + k1 * u.x + k2 * u.y + k3 * u.z +
        k4 * u.x * u.y + k5 * u.y * u.z + k6 * u.z * u.x + k7 * u.x * u.y * u.z;
    vec3 grad = du * vec3(
        k1 + k4 * u.y + k6 * u.z + k7 * u.y * u.z,
        k2 + k5 * u.z + k4 * u.x + k7 * u.z * u.x,
        k3 + k6 * u.x + k5 * u.y + k7 * u.x * u.y);
    return vec4(val * 2.0 - 1.0, grad * 2.0);
}

// Nyquist-filtered close-range world-space micro-rock detail strictly on matte, non-reflective,
// low-texel-density environment surfaces (material_draw.frag:860-898), using explicit (dpx, dpy,
// dux_base, duy_base) from analytical ray differentials.
void env_apply_micro_rock(uint bits, uint at, uint base_slot, vec3 world_pos, vec3 eye,
    vec3 env_surface, vec3 dpx, vec3 dpy, vec2 dux_base, vec2 duy_base, float roughness,
    inout vec3 env_shaded, inout vec3 diffuse)
{
    if ((bits & (EVAL_REFLECTION | EVAL_DYNAMIC_MIRROR | EVAL_SELF_ILLUMINATION | EVAL_ALPHA_TESTED)) != 0u ||
        (uintBitsToFloat(table.words[at + 24u]) > 0.0) || roughness < 0.85)
        return;

    vec3 to_cam = eye - world_pos;
    float cam_dist = length(to_cam);
    float dist_fade = 1.0 - smoothstep(14.0, 42.0, cam_dist);
    if (dist_fade <= 0.001)
        return;

    uint slot = min(base_slot, HIT_TEXTURES - 1u);
    vec2 base_sz = vec2(textureSize(hit_textures[nonuniformEXT(slot)], 0));
    vec2 dtx = dux_base * base_sz;
    vec2 dty = duy_base * base_sz;
    float wp_px = sqrt(max(0.5 * (dot(dpx, dpx) + dot(dpy, dpy)), 1.0e-12));
    float tx_px = sqrt(max(0.5 * (dot(dtx, dtx) + dot(dty, dty)), 1.0e-12));
    float texel_wu = wp_px / tx_px;
    float stretch_w = smoothstep(0.018, 0.055, texel_wu);
    float diff_lum = dot(max(diffuse, vec3(0.0)), vec3(0.2126, 0.7152, 0.0722));
    float snow_damp = 1.0 - 0.75 * smoothstep(0.65, 0.90, env_surface.z) * smoothstep(0.35, 0.65, diff_lum);
    float rock_w = dist_fade * stretch_w * snow_damp;
    if (rock_w <= 0.001)
        return;

    float aa1 = 1.0 - smoothstep(0.10, 0.28, wp_px * 3.0);
    float aa2 = 1.0 - smoothstep(0.10, 0.28, wp_px * 7.5);
    vec4 n1 = aa1 > 0.001 ? env_rock_noise3(world_pos * vec3(2.2, 2.2, 3.6)) : vec4(0.0);
    vec4 n2 = aa2 > 0.001 ? env_rock_noise3(world_pos * 7.5) : vec4(0.0);
    vec3 g_world = n1.yzw * (0.18 * aa1) + n2.yzw * (0.12 * aa2);
    vec3 g_tan = g_world - env_shaded * dot(g_world, env_shaded);
    vec3 shaded_rock = normalize(env_shaded - g_tan * rock_w);
    vec3 V = to_cam / max(cam_dist, 1.0e-6);
    if (dot(shaded_rock, env_surface) < 0.35)
        shaded_rock = normalize(mix(env_surface, shaded_rock, 0.5));
    float sdv = dot(shaded_rock, V);
    if (sdv < 0.08 && dot(env_surface, V) > 0.0)
        shaded_rock = normalize(shaded_rock + V * (0.08 - sdv) + env_surface * 0.05);
    env_shaded = shaded_rock;
    float grain = n1.x * (0.095 * aa1) + n2.x * (0.065 * aa2);
    diffuse = clamp(diffuse * (1.0 + grain * rock_w), vec3(0.0), vec3(1.0));
}

// ---------- model relief mapping (Steep POM + Sobel normals + cavity AO + tire-split + PT roughness)

// Explicit-derivative bindless normal map evaluation (material_draw.frag:340-348), with
// fallback to vertex TBN when ray differentials are degenerate at grazing silhouettes.
vec3 model_mapped_normal_bindless(uint normal_slot, vec3 n, vec2 uv_s, vec3 dp1, vec3 dp2,
    vec2 duv1, vec2 duv2, mat3 tbn)
{
    vec3 t = (eval_texel_normal(normal_slot, uv_s, duv1, duv2, false).rgb * 255.0 - vec3(128.0)) / vec3(127.0);
    vec3 dp2perp = cross(dp2, n), dp1perp = cross(n, dp1);
    vec3 tangent = dp2perp * duv1.x + dp1perp * duv2.x;
    vec3 binormal = dp2perp * duv1.y + dp1perp * duv2.y;
    float max2 = max(dot(tangent, tangent), dot(binormal, binormal));
    if (max2 > 1.0e-24)
    {
        float scale = inversesqrt(max2);
        return normalize(tangent * (scale * t.x) - binormal * (scale * t.y) + n * max(t.z, 0.001));
    }
    vec3 perturbed = tbn[0] * t.x - tbn[1] * t.y + tbn[2] * max(t.z, 0.001);
    return dot(perturbed, perturbed) > 1.0e-8 ? normalize(perturbed) : n;
}

// Height field for model relief mapping (material_draw.frag:353-366) via bindless hit_textures.
float model_relief_height(uint slot0, uint mp_slot, uint orm_slot, bool has_orm,
    vec2 uv0_at, vec2 dux0, vec2 duy0)
{
    vec3 base = eval_texel(slot0, uv0_at, dux0, duy0, false).rgb;
    float luma = clamp(dot(max(base, vec3(0.0)), vec3(0.2126, 0.7152, 0.0722)), 0.0, 1.0);
    if (has_orm)
    {
        float orm_ao = clamp(eval_texel_orm(orm_slot, uv0_at, dux0, duy0, false).r, 0.0, 1.0);
        float luma_p = luma > 1.0e-5 ? pow(luma, 0.65) : 0.0;
        return clamp(0.70 * orm_ao + 0.30 * luma_p, 0.0, 1.0);
    }
    float b2_r = clamp(eval_texel_mask(mp_slot, uv0_at, dux0, duy0, false).r, 0.0, 1.0);
    float luma_p = luma > 1.0e-5 ? pow(luma, 0.55) : 0.0;
    return clamp(luma_p * (1.0 - 0.18 * b2_r), 0.0, 1.0);
}

struct ModelReliefResult
{
    vec4 b0, b1, b2;
    vec4 mp_tex;
    vec4 orm_tex;
    bool has_mp;
    bool has_orm;
    bool has_normal;
    bool has_relief;
    bool authored_roughness;
    float cavity;
    float pom_depth;
    float roughness;
    vec3 shaded;
};

// Evaluate model textures, Steep POM, Sobel relief normal, cavity AO, tire-split, and PT roughness
// contrast (exact compute equivalent of material_draw.frag:419-672).
ModelReliefResult model_eval_relief(uint material, uint at, uint bits, vec4 relief_params,
    vec2 st, vec2 dst_dx, vec2 dst_dy, vec3 dp1, vec3 dp2, vec3 world_pos, vec3 eye,
    vec3 N, mat3 tbn, bool pt_mode)
{
    ModelReliefResult r;
    r.mp_tex = vec4(0.0);
    r.orm_tex = vec4(1.0, 0.0, 0.0, 0.0);
    r.cavity = 1.0;
    r.authored_roughness = false;

    uint slot0 = table.words[at + 2u];
    uint slot1 = table.words[at + 3u];
    uint slot2 = table.words[at + 4u];
    uint mat_rec = HIT_MATERIALS + (material << 4u);
    uint mp_slot = table.words[mat_rec + 10u];
    uint normal_slot = table.words[mat_rec + 12u];
    uint orm_slot = table.words[mat_rec + 13u];
    r.has_mp = (mp_slot != 0u);
    r.has_normal = (normal_slot != 0u);
    r.has_orm = (orm_slot != 0u);

    float bu = uintBitsToFloat(table.words[at + 10u]);
    float bv = uintBitsToFloat(table.words[at + 11u]);
    float du = uintBitsToFloat(table.words[at + 12u]);
    float dv = uintBitsToFloat(table.words[at + 13u]);
    vec2 base_scale = vec2(bu, bv);
    vec2 detail_scale = vec2(du, dv);
    vec2 uv0 = st * base_scale;
    vec2 uv1 = st * detail_scale;
    vec2 dux0 = dst_dx * base_scale, duy0 = dst_dy * base_scale;
    vec2 dux1 = dst_dx * detail_scale, duy1 = dst_dy * detail_scale;

    bool environment_on_model = (bits & (15u | EVAL_ENVIRONMENT_ON_MODEL)) ==
        (EVAL_CLASS_MODEL | EVAL_ENVIRONMENT_ON_MODEL);
    float pom_depth = relief_params.x;
    float relief_bump = relief_params.y;
    float relief_ao = relief_params.z;
    bool rubber_metal = (floatBitsToUint(relief_params.w) & 1u) != 0u;
    r.pom_depth = pom_depth;
    r.has_relief = (pom_depth > 0.0 || relief_bump > 0.0 || rubber_metal) &&
        !environment_on_model && (bits & 15u) == EVAL_CLASS_MODEL;

    if (!r.has_relief)
    {
        r.b0 = eval_texel(slot0, uv0, dux0, duy0, false);
        r.b1 = eval_texel(slot1, uv1, dux1, duy1, false);
        r.b2 = eval_texel_mask(slot2, uv0, dux0, duy0, false);
        r.mp_tex = (mp_slot == slot2) ? r.b2 : eval_texel_mask(mp_slot, uv0, dux0, duy0, false);
        if (r.has_orm)
            r.orm_tex = eval_texel_orm(orm_slot, uv0, dux0, duy0, false);
        r.shaded = r.has_normal
            ? model_mapped_normal_bindless(normal_slot, N, uv0, dp1, dp2, dux0, duy0, tbn)
            : N;
        r.roughness = r.has_orm ? r.orm_tex.g : model_roughness(at);
        r.authored_roughness = r.has_orm;
        return r;
    }

    vec3 to_cam = eye - world_pos;
    float dist = length(to_cam);
    vec3 V = to_cam / max(dist, 1.0e-6);
    float ndv = dot(N, V);
    float fade = (1.0 - smoothstep(10.0, 18.0, dist)) * smoothstep(0.12, 0.35, ndv);

    // World-space UV Jacobian: grad_u, grad_v in [uv / world_unit] on the tangent plane
    float area = dot(cross(dp1, dp2), N);
    vec3 e1 = cross(dp2, N);
    vec3 e2 = cross(N, dp1);
    float inv_area = abs(area) > 1.0e-12 ? (1.0 / area) : 0.0;
    vec3 grad_u = (e1 * dux0.x + e2 * duy0.x) * inv_area;
    vec3 grad_v = (e1 * dux0.y + e2 * duy0.y) * inv_area;
    float gu2 = dot(grad_u, grad_u), gv2 = dot(grad_v, grad_v);
    bool valid_jacobian = abs(area) > 1.0e-12 && gu2 > 1.0e-12 && gv2 > 1.0e-12;

    vec2 b_scale = vec2(abs(bu) > 1.0e-4 ? bu : 1.0, abs(bv) > 1.0e-4 ? bv : 1.0);
    vec2 d_scale = vec2(abs(du) > 1.0e-4 ? du : 1.0, abs(dv) > 1.0e-4 ? dv : 1.0);
    vec2 detail_ratio = vec2(
        abs(b_scale.x) > 1.0e-4 ? d_scale.x / b_scale.x : 1.0,
        abs(b_scale.y) > 1.0e-4 ? d_scale.y / b_scale.y : 1.0);

    // Clamped POM ray offset (<= 0.05 UV so parallax never bleeds across UV atlas islands)
    vec2 max_duv = vec2(0.0);
    if (pom_depth > 0.0 && fade > 0.001 && valid_jacobian)
    {
        vec3 V_tan = V - N * ndv;
        max_duv = -vec2(dot(V_tan, grad_u), dot(V_tan, grad_v)) * (pom_depth * fade / max(ndv, 0.35));
        float max_len = length(max_duv);
        if (max_len > 0.05)
            max_duv *= 0.05 / max_len;
    }

    // Steep POM (10-14 adaptive steps) + linear secant refinement
    vec2 delta_uv = vec2(0.0);
    float h_hit = model_relief_height(slot0, mp_slot, orm_slot, r.has_orm, uv0, dux0, duy0);
    float pom_len = length(max_duv);
    if (pom_len > 1.0e-5)
    {
        int steps = int(mix(14.0, 10.0, clamp(ndv, 0.0, 1.0)));
        float step_h = 1.0 / float(steps);
        vec2 step_uv = max_duv * step_h;
        float prev_layer = 1.0, cur_layer = 1.0;
        float prev_h = h_hit, cur_h = h_hit;
        vec2 prev_delta = vec2(0.0), cur_delta = vec2(0.0);
        for (int i = 0; i < steps; i++)
        {
            if (cur_h >= cur_layer)
                break;
            prev_layer = cur_layer;
            prev_h = cur_h;
            prev_delta = cur_delta;
            cur_layer -= step_h;
            cur_delta += step_uv;
            cur_h = model_relief_height(slot0, mp_slot, orm_slot, r.has_orm, uv0 + cur_delta, dux0, duy0);
        }
        float after = cur_h - cur_layer;
        float before = prev_layer - prev_h;
        float denom = before + after;
        float weight = denom > 1.0e-5 ? clamp(before / denom, 0.0, 1.0) : 0.0;
        delta_uv = mix(prev_delta, cur_delta, weight);
        h_hit = mix(prev_h, cur_h, weight);
    }

    vec2 uv0_s = uv0 + delta_uv;
    vec2 uv1_s = uv1 + delta_uv * detail_ratio;

    r.b0 = eval_texel(slot0, uv0_s, dux0, duy0, false);
    r.b1 = eval_texel(slot1, uv1_s, dux1, duy1, false);
    r.b2 = eval_texel_mask(slot2, uv0_s, dux0, duy0, false);
    r.mp_tex = (mp_slot == slot2) ? r.b2 : eval_texel_mask(mp_slot, uv0_s, dux0, duy0, false);
    if (r.has_orm)
        r.orm_tex = eval_texel_orm(orm_slot, uv0_s, dux0, duy0, false);

    // Cavity self-shadowing AO + cheap 2-tap sightline horizon occlusion
    if (relief_ao > 0.0 && fade > 0.001)
    {
        float cav_h = smoothstep(0.05, 0.72, h_hit);
        float horizon_occ = 0.0;
        if (pom_len > 1.0e-5)
        {
            vec2 h1_d = delta_uv - max_duv * 0.25;
            vec2 h2_d = delta_uv - max_duv * 0.55;
            float hh1 = model_relief_height(slot0, mp_slot, orm_slot, r.has_orm, uv0 + h1_d, dux0, duy0);
            float hh2 = model_relief_height(slot0, mp_slot, orm_slot, r.has_orm, uv0 + h2_d, dux0, duy0);
            horizon_occ = clamp(max(hh1 - (h_hit + 0.10), hh2 - (h_hit + 0.22)) * 1.2, 0.0, 0.35);
        }
        r.cavity = clamp(mix(1.0 - relief_ao * fade, 1.0, cav_h) * (1.0 - horizon_occ * relief_ao * fade), 0.12, 1.0);
    }

    // Relief normal (MCC normal map at POM UV, else Sobel + detail micro-bump)
    vec3 shaded = N;
    if (r.has_normal)
    {
        shaded = model_mapped_normal_bindless(normal_slot, N, uv0_s, dp1, dp2, dux0, duy0, tbn);
    }
    else if (relief_bump > 0.0 && fade > 0.001 && valid_jacobian)
    {
        uint s0_clamped = min(slot0, HIT_TEXTURES - 1u);
        vec2 st_step = max(1.0 / max(vec2(textureSize(hit_textures[nonuniformEXT(s0_clamped)], 0)), vec2(1.0)),
            0.5 * (abs(dux0) + abs(duy0)));
        float h_tl = model_relief_height(slot0, mp_slot, orm_slot, r.has_orm, uv0_s + vec2(-st_step.x,  st_step.y), dux0, duy0);
        float h_t  = model_relief_height(slot0, mp_slot, orm_slot, r.has_orm, uv0_s + vec2( 0.0,        st_step.y), dux0, duy0);
        float h_tr = model_relief_height(slot0, mp_slot, orm_slot, r.has_orm, uv0_s + vec2( st_step.x,  st_step.y), dux0, duy0);
        float h_l  = model_relief_height(slot0, mp_slot, orm_slot, r.has_orm, uv0_s + vec2(-st_step.x,  0.0      ), dux0, duy0);
        float h_r  = model_relief_height(slot0, mp_slot, orm_slot, r.has_orm, uv0_s + vec2( st_step.x,  0.0      ), dux0, duy0);
        float h_bl = model_relief_height(slot0, mp_slot, orm_slot, r.has_orm, uv0_s + vec2(-st_step.x, -st_step.y), dux0, duy0);
        float h_b  = model_relief_height(slot0, mp_slot, orm_slot, r.has_orm, uv0_s + vec2( 0.0,       -st_step.y), dux0, duy0);
        float h_br = model_relief_height(slot0, mp_slot, orm_slot, r.has_orm, uv0_s + vec2( st_step.x, -st_step.y), dux0, duy0);
        float gx = (h_tr + 2.0 * h_r + h_br) - (h_tl + 2.0 * h_l + h_bl);
        float gy = (h_tl + 2.0 * h_t + h_tr) - (h_bl + 2.0 * h_b + h_br);

        float micro_fade = fade * (1.0 - smoothstep(4.0, 10.0, dist));
        vec2 d1_grad = vec2(0.0);
        if (micro_fade > 0.001)
        {
            uint s1_clamped = min(slot1, HIT_TEXTURES - 1u);
            float d1_c = dot(max(r.b1.rgb, vec3(0.0)), vec3(0.2126, 0.7152, 0.0722));
            vec2 st1 = max(1.0 / max(vec2(textureSize(hit_textures[nonuniformEXT(s1_clamped)], 0)), vec2(1.0)),
                0.5 * (abs(dux1) + abs(duy1)));
            float d1_x = dot(max(eval_texel(slot1, uv1_s + vec2(st1.x, 0.0), dux1, duy1, false).rgb, vec3(0.0)),
                vec3(0.2126, 0.7152, 0.0722)) - d1_c;
            float d1_y = dot(max(eval_texel(slot1, uv1_s + vec2(0.0, st1.y), dux1, duy1, false).rgb, vec3(0.0)),
                vec3(0.2126, 0.7152, 0.0722)) - d1_c;
            d1_grad = vec2(d1_x, d1_y) * (0.35 * micro_fade);
        }

        vec2 slope = (vec2(gx, gy) * 0.375 + d1_grad) * (relief_bump * fade);
        vec3 t = normalize(vec3(-slope.x, -slope.y, 1.0));
        t.z = max(t.z, 0.40);
        t = normalize(t);
        vec3 T_hat = grad_u * inversesqrt(gu2);
        vec3 B_hat = grad_v * inversesqrt(gv2);
        shaded = normalize(T_hat * t.x + B_hat * t.y + N * t.z);
    }

    // Keep shaded normal facing the viewer so Wavefront PT's wf_primary_vertex_ex never snaps back to flat v.face
    float sdv = dot(shaded, V);
    if (sdv < 0.08 && ndv > 0.0)
        shaded = normalize(shaded + V * (0.08 - sdv) + N * 0.05);
    r.shaded = shaded;

    bool tire_split = rubber_metal || pom_depth >= 0.015;
    if (r.has_orm)
    {
        r.roughness = r.orm_tex.g;
        if (tire_split && r.mp_tex.r < 0.25)
            r.roughness = max(r.roughness, pt_mode ? 0.48 : 0.74);
    }
    else if (tire_split)
    {
        float metal_mask = smoothstep(0.18, 0.55, r.mp_tex.r);
        float rubber_r = mix(0.86, 0.76, clamp(h_hit, 0.0, 1.0));
        float metal_r = mix(0.42, 0.28, clamp(h_hit, 0.0, 1.0));
        r.roughness = mix(rubber_r, metal_r, metal_mask);
    }
    else
    {
        float base_mr = model_roughness(at);
        if (pt_mode)
        {
            float d_luma = dot(max(r.b1.rgb, vec3(0.0)), vec3(0.2126, 0.7152, 0.0722));
            float grit = clamp((0.5 - d_luma) * 0.24, -0.08, 0.08);
            if (base_mr < 0.5)
            {
                float metal_m = smoothstep(0.10, 0.85, r.mp_tex.r);
                r.roughness = clamp(mix(0.64, 0.28, metal_m) + (1.0 - r.cavity) * 0.30 + grit, 0.14, 0.88);
            }
            else
            {
                r.roughness = clamp(0.76 + (1.0 - r.cavity) * 0.18 + grit, 0.58, 0.96);
            }
        }
        else
        {
            r.roughness = base_mr;
        }
    }
    r.authored_roughness = r.has_orm || (tire_split && !pt_mode);
    return r;
}

#endif
