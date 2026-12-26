// PT_EVAL_SURFACE.GLSL
//
// Shared bindless primary surface evaluator used by BOTH #6 Primary-Ray PT and #4 GPU-Driven
// VisBuf (included by lt/lt2_pt_primary_shade_{fast,terrain,vehicles_unsc,vehicles_cov,actors}.comp).
//
// Given (pixel, built_instance_id, prim_id), recovers the triangle's posed vertices, analytical
// ray-triangle hit + Igehy/Schied ray differentials, delegates all material evaluation to the
// single canonical GPU PBR evaluator (lt/pt_eval_pbr.glsl), computes exact previous-frame motion
// vectors, and writes all 5 G-buffer targets matching lt/material_draw.frag bit-for-bit.

#ifndef PT_EVAL_SURFACE_GLSL
#define PT_EVAL_SURFACE_GLSL

#include "scene_records.glsl"
#include "pt_eval_pbr.glsl"
#include "pt_glint.glsl"

#ifndef SCENE_MESH_TRI_COUNT
#define SCENE_MESH_TRI_COUNT 1u
#define SCENE_MESH_BOUNDS_XY 2u
#define SCENE_MESH_BOUNDS_ZR 3u
#endif
#ifndef SCENE_INSTANCE_PREV_MESH_KIND
#define SCENE_INSTANCE_PREV_MESH_KIND 14u
#define SCENE_INSTANCE_PREV_OWNER 15u
#endif
#ifndef SCENE_INSTANCE_ROCK_BIT
#define SCENE_INSTANCE_ROCK_BIT (1u << 22)
#endif

#define PRIMARY_HIT_MESHES 4096u
#define PRIMARY_SKINNED_WORDS 6u

// Exact PT-native G-buffer constants
#define PRIMARY_GUIDES_MATERIAL_MARK 0x8000u
#define PRIMARY_GUIDES_MATERIAL_AUTHORED 0x4000u
#define PRIMARY_GUIDES_MOTION_FLIP 0x80008000u
#define PRIMARY_PT_SURF_FLAG_HAS_MAT 0x20u
#define PRIMARY_PT_SURF_FLAG_SPEC 0x40u

// Wave 60A/75C: Direct canonical guide & motion outputs written in-register during Mode 2 VisBuf shade:
//   - binding 5  (out_reblur_guide): 8 B/px RG32_UINT ReBLUR geometric guide (AMD / ReBLUR path)
//   - bindings 15..18 (out_rr_*):    20 B/px DLSS-RR guides (NVIDIA RTX 4090 DLSS-RR path)
//   - binding 19 (out_motion):       4 B/px RG16F final motion vectors (eliminates XGPU_MOTION_RESOLVE)
#define PRIMARY_FLAG_WRITE_REBLUR_GUIDE 32u
#define PRIMARY_FLAG_WRITE_RR_GUIDES    64u
#define PRIMARY_FLAG_RR_CLEAN_GUIDES    128u
#define PRIMARY_FLAG_RR_RESTIR_SPEC     256u
#define PRIMARY_FLAG_WRITE_MOTION       512u
#define PRIMARY_FLAG_EM_PRECLEARED      1024u
#define PRIMARY_FLAG_RR_ALIAS_DIFFUSE   2048u
#define PRIMARY_FLAG_RR_SPEC_PRECLEARED 4096u

layout(set = 0, binding = 5, rg32ui) uniform writeonly uimage2D out_reblur_guide;
layout(set = 0, binding = 15) uniform writeonly image2D out_rr_normal;
layout(set = 0, binding = 16) uniform writeonly image2D out_rr_diffuse;
layout(set = 0, binding = 17) uniform writeonly image2D out_rr_specular;
layout(set = 0, binding = 18) uniform writeonly image2D out_rr_depth;
layout(set = 0, binding = 19, rg16f) uniform writeonly image2D out_motion;

vec3 primary_unfold(vec2 e)
{
    vec2 a = abs(e);
    float z = 1.0 - a.x - a.y;
    float t = max(-z, 0.0);
    vec2 f = e + vec2(e.x >= 0.0 ? -t : t, e.y >= 0.0 ? -t : t);
    return normalize(vec3(f, z));
}

vec2 primary_octahedral_vec2(vec3 n)
{
    vec3 a = abs(n);
    vec2 folded = n.xy / max(a.x + a.y + a.z, 1.0e-24);
    vec2 flipped = (vec2(1.0) - abs(folded.yx)) * mix(vec2(-1.0), vec2(1.0), greaterThanEqual(folded, vec2(0.0)));
    return n.z < 0.0 ? flipped : folded;
}

uint primary_octahedral(vec3 n)
{
    return packSnorm2x16(primary_octahedral_vec2(n));
}

uint primary_pt_pack_u10_rgb(vec3 c)
{
    uvec3 q = uvec3(clamp(round(sqrt(clamp(c, 0.0, 1.0)) * 1023.0), 0.0, 1023.0));
    return q.r | (q.g << 10u) | (q.b << 20u);
}

// Exact bit-for-bit match to material_draw.frag's pt_native_pack_outputs + diffuse/emission stores,
// extended with zero-VRAM aux_weight packing in out_diffuse.a (foliage_trans for foliage; skin_sss for Wave 12B).
void primary_pt_native_store(ivec2 pixel, vec3 raw_face, vec3 raw_n, float roughness, vec3 f0, vec3 f90,
    vec3 diffuse, vec3 emission, uint owner, uint gz_key, bool two_sided, bool foliage,
    float toksvig_a2, float aux_weight, uint sss_profile, uint motion_w, vec3 p_curr, vec3 eye, bool playable,
    bool rough_spec_fold_on, bool is_fp_hit, bool glint)
{
    bool is_fp = is_fp_hit || ((owner & 0xFFFFu) == 65535u);
    uint store_owner = (is_fp && (owner & 0xFFFFu) != 65535u) ? ((owner & 0xFFFF0000u) | 65535u) : owner;
    vec3 to_cam = eye - p_curr;
    float depth = length(to_cam);
    vec3 V = to_cam / max(depth, 1.0e-6);

    vec3 face = raw_face;
    float fv = dot(face, V);
    if (fv < 0.0)
        face = two_sided ? -face : normalize(face + V * (0.02 - fv));
    vec3 n = raw_n;
    if (dot(n, n) < 0.5 || dot(n, face) < 0.0)
        n = face;
    float nv = dot(n, V);
    if (nv < 0.04)
        n = normalize(n + V * (0.04 - nv));
    if (dot(n, face) <= 0.0)
        n = face;

    bool glossy_s = any(greaterThan(max(f0, f90), vec3(0.0)));
    bool mirror_s = glossy_s && all(equal(min(f0, f90), vec3(1.0)));
    if (playable && !mirror_s && roughness >= 0.015 && roughness < 0.72 && toksvig_a2 > 1.0e-6)
    {
        float r2 = roughness * roughness;
        float cap = is_fp ? 0.04 : 0.24;
        roughness = sqrt(sqrt(clamp(r2 * r2 + min(toksvig_a2, cap), 0.0, 1.0)));
    }
    float f0_peak = max(f0.r, max(f0.g, f0.b));
    bool rough_fold = glossy_s && !mirror_s && !is_fp && rough_spec_fold_on &&
        ((roughness >= 0.55 && f0_peak <= 0.15) || roughness >= 0.72);
    bool spec_el = glossy_s && !mirror_s && !rough_fold && roughness >= 0.045;
    bool has_mat = (store_owner != 0u) || glossy_s || foliage || (motion_w != 0u);

    uint mat_tag = ((gz_key ^ (gz_key >> 7u)) & 0x1Fu) |
        (has_mat ? PRIMARY_PT_SURF_FLAG_HAS_MAT : 0u) |
        (spec_el ? PRIMARY_PT_SURF_FLAG_SPEC : 0u);
    uint rough8 = uint(clamp(round(roughness * 255.0), 0.0, 255.0));
    uint ts_bit = two_sided ? 0x8000u : 0u;
    uint b16 = packSnorm4x8(vec4(primary_octahedral_vec2(n), 0.0, 0.0)) & 0xFFFFu;

    // Channel-aligned DI_SURF: (face_oct16, meta|bump8, depth, owner)
    uint face_oct16 = primary_octahedral(raw_face);
    imageStore(out_inputs, pixel, uvec4(
        face_oct16,
        mat_tag | (rough8 << 7u) | ts_bit | (b16 << 16u),
        floatBitsToUint(depth),
        store_owner));
    uint f0_w = 0u;
    uint f90_w = 0u;
    if (has_mat)
    {
        uint nx = primary_octahedral(n);
        f0_w = primary_pt_pack_u10_rgb(f0) | (foliage ? (1u << 30u) : 0u) | (1u << 31u);
        f90_w = primary_pt_pack_u10_rgb(f90) | (two_sided ? (1u << 30u) : 0u) | (glint ? (1u << 31u) : 0u);
        imageStore(out_guides, pixel, uvec4(nx, f0_w, f90_w, motion_w));
    }

    // Zero-VRAM RGBA8 UNORM alpha contract (4 B/px; requires >= 8-bit alpha, never RGB10A2):
    //   0.0 (byte 0)           : sky / empty (< 0.5)
    //   foliage == true        : foliage_trans in [0.0..0.50] -> [130..191]/255 (0.75 - 0.48 * t)
    //   SSS (aux > 0.001)      : 4 profiles (0=human,1=hunter,2=flood,3=covenant) x 14 steps -> [133..188]/255
    //                            byte = 188 - 14 * id - (k - 1); bytes 130..132 reserved
    //   ordinary (!em, !SSS)   : 0.75 (byte 191 = 0.74902, 2-LSB guard band above SSS)
    //   emissive (has_em)      : 1.0 (byte 255, > 0.875 / >= 0.9)
    bool has_em = any(greaterThan(emission, vec3(0.0)));
    float diffuse_a;
    if (has_em)
    {
        diffuse_a = 1.0;
    }
    else if (foliage)
    {
        diffuse_a = clamp(0.75 - 0.48 * clamp(aux_weight, 0.0, 0.50), 0.51, 0.75);
    }
    else
    {
        if (aux_weight > 0.001)
        {
            uint sss_id = min(sss_profile, 3u);
            uint sss_k = clamp(uint(round(14.0 * clamp(aux_weight, 0.0, 1.0))), 1u, 14u);
            uint sss_byte = 188u - 14u * sss_id - (sss_k - 1u);
            diffuse_a = float(sss_byte) * (1.0 / 255.0);
        }
        else
        {
            diffuse_a = 0.75;
        }
    }
    imageStore(out_diffuse, pixel, vec4(diffuse, diffuse_a));
    if (has_em || (primary_u.counts.z & PRIMARY_FLAG_EM_PRECLEARED) == 0u)
        imageStore(out_emission, pixel, has_em ? vec4(emission, 1.0) : vec4(0.0));

    // Wave 60A: Direct 8 B/px canonical ReBLUR geometric guide (bit-exact with lt2_pt_reblur_temporal.comp).
    if ((primary_u.counts.z & PRIMARY_FLAG_WRITE_REBLUR_GUIDE) != 0u)
    {
        uint owner_tag5 = 0u;
        if (store_owner != 0u)
        {
            if (is_fp)
                owner_tag5 = 31u;
            else
            {
                uint h = (store_owner ^ (store_owner >> 7u) ^ (store_owner >> 14u)) * 2654435761u;
                uint m = h >> 27u;
                owner_tag5 = 1u + (m >= 30u ? (m - 30u) : m);
            }
        }
        uint rough4 = min((rough8 + 8u) >> 4u, 15u);
        bool px_has_spec = (store_owner == 0u)
            ? ((mat_tag & 0x60u) != 0u)
            : (((f0_w & 0x3FFFFFFFu) != 0u) || ((f90_w & 0x3FFFFFFFu) != 0u));
        uint guide_key = (packSnorm4x8(vec4(unpackSnorm2x16(face_oct16), 0.0, 0.0)) & 0xFFFFu) |
            ((mat_tag & 0x3Fu) << 16u) |
            (owner_tag5 << 22u) |
            (rough4 << 27u) |
            (px_has_spec ? 0x80000000u : 0u);
        imageStore(out_reblur_guide, pixel, uvec4(floatBitsToUint(depth), guide_key, 0u, 0u));
    }

    // Wave 60A: Direct DLSS-RR guide write (bit-exact with pt_di_stage1a.glsl di_write_rr_guides_*).
    if ((primary_u.counts.z & PRIMARY_FLAG_WRITE_RR_GUIDES) != 0u)
    {
        bool clean_g = (primary_u.counts.z & PRIMARY_FLAG_RR_CLEAN_GUIDES) != 0u;
        bool restir_spec_on = (primary_u.counts.z & PRIMARY_FLAG_RR_RESTIR_SPEC) != 0u;
        vec3 em_rr = (!clean_g && has_em) ? max(emission, vec3(0.0)) : vec3(0.0);
        float em_l = max(em_rr.r, max(em_rr.g, em_rr.b));
        float q_rough = float(rough8) * (1.0 / 255.0);
        bool spec_r_floor = restir_spec_on && glossy_s && !mirror_s && q_rough >= 0.045;
        float eff_r = spec_r_floor ? max(q_rough, 0.10) : q_rough;
        float base_r = clamp(playable ? eff_r : 1.0, 0.0, 1.0);
        float nr_w = clean_g ? base_r : mix(base_r, 1.0, smoothstep(0.25, 1.5, em_l));
        vec3 alb_c = clamp(diffuse, 0.0, 1.0);
        vec3 rr_diff = clamp(clean_g ? alb_c : max(alb_c, em_rr / (1.0 + em_rr)), 0.0, 1.0);
        vec3 gs = vec3(0.0);
        if (glossy_s)
        {
            float nv_rr = max(dot(n, V), 0.0);
            vec4 kr = nr_w * vec4(-1.0, -0.0275, -0.572, 0.022) + vec4(1.0, 0.0425, 1.04, -0.04);
            float ka = min(kr.x * kr.x, exp2(-9.28 * nv_rr)) * kr.x + kr.y;
            vec2 kab = vec2(-1.04, 1.04) * ka + kr.zw;
            gs = clamp(f0 * kab.x + f90 * kab.y, 0.0, 1.0);
        }
        vec3 cam_axis = camera_axis(primary_u.camera[1].xyz, primary_u.camera[2].xyz, primary_u.camera[3].xyz);
        float z_view = max(dot((-V) * depth, normalize(cam_axis)), 1.0e-4);
        imageStore(out_rr_normal, pixel, vec4(n, nr_w));
        if ((primary_u.counts.z & PRIMARY_FLAG_RR_ALIAS_DIFFUSE) == 0u)
            imageStore(out_rr_diffuse, pixel, vec4(rr_diff, 1.0));
        if (glossy_s || (primary_u.counts.z & PRIMARY_FLAG_RR_SPEC_PRECLEARED) == 0u)
            imageStore(out_rr_specular, pixel, vec4(gs, 1.0));
        imageStore(out_rr_depth, pixel, vec4(z_view, 0.0, 0.0, 0.0));
    }
}

vec3 primary_pixel_ray(vec2 px, bool use_fp_cam)
{
    vec2 low = vec2(primary_u.corners.xy);
    vec2 sz = max(vec2(primary_u.corners.zw) - low, vec2(1.0));
    vec2 screen = (px - low) * 2.0 / sz - 1.0;
    if (use_fp_cam)
        return normalize(camera_ray(primary_u.fp_camera[1].xyz, primary_u.fp_camera[2].xyz, primary_u.fp_camera[3].xyz, screen, 1.0));
    return normalize(camera_ray(primary_u.camera[1].xyz, primary_u.camera[2].xyz, primary_u.camera[3].xyz, screen, 1.0));
}

mat4x3 primary_load_xform(uint word_at)
{
    vec4 r0 = uintBitsToFloat(uvec4(table.words[word_at + 0u], table.words[word_at + 1u],
        table.words[word_at + 2u], table.words[word_at + 3u]));
    vec4 r1 = uintBitsToFloat(uvec4(table.words[word_at + 4u], table.words[word_at + 5u],
        table.words[word_at + 6u], table.words[word_at + 7u]));
    vec4 r2 = uintBitsToFloat(uvec4(table.words[word_at + 8u], table.words[word_at + 9u],
        table.words[word_at + 10u], table.words[word_at + 11u]));
    return mat4x3(vec3(r0.x, r1.x, r2.x), vec3(r0.y, r1.y, r2.y), vec3(r0.z, r1.z, r2.z), vec3(r0.w, r1.w, r2.w));
}

uint primary_motion_eval(vec3 p_curr, vec3 p_prev, bool use_fp_cam, bool prev_inst_valid, out vec2 out_mv)
{
    out_mv = vec2(0.0);
    if (primary_u.counts.y == 0u)
        return use_fp_cam ? PRIMARY_GUIDES_MOTION_FLIP : 0u;
    if (use_fp_cam && (primary_u.fp_depth_range.w < 0.5 || !prev_inst_valid))
        return PRIMARY_GUIDES_MOTION_FLIP;
    vec4 p4_c = vec4(p_curr, 1.0);
    vec4 p4_p = vec4(p_prev, 1.0);
    vec3 clip_c = use_fp_cam
        ? vec3(
            dot(primary_u.fp_world_to_clip[0], p4_c),
            dot(primary_u.fp_world_to_clip[1], p4_c),
            dot(primary_u.fp_world_to_clip[3], p4_c))
        : vec3(
            dot(primary_u.world_to_clip[0], p4_c),
            dot(primary_u.world_to_clip[1], p4_c),
            dot(primary_u.world_to_clip[3], p4_c));
    vec3 clip_p = use_fp_cam
        ? vec3(
            dot(primary_u.fp_prev_world_to_clip[0], p4_p),
            dot(primary_u.fp_prev_world_to_clip[1], p4_p),
            dot(primary_u.fp_prev_world_to_clip[3], p4_p))
        : vec3(
            dot(primary_u.prev_world_to_clip[0], p4_p),
            dot(primary_u.prev_world_to_clip[1], p4_p),
            dot(primary_u.prev_world_to_clip[3], p4_p));
    if (!(clip_c.z > 0.0 && clip_p.z > 0.0))
        return use_fp_cam ? PRIMARY_GUIDES_MOTION_FLIP : 0u;
    vec2 now = clip_c.xy / clip_c.z;
    vec2 before = clip_p.xy / clip_p.z;
    // Direct RG16F motion vector: prev_uv - curr_uv = (before - now) * vec2(0.5, -0.5),
    // matching lt2_motion_resolve.frag bit-for-bit without ±0.25 snorm16 quantization.
    out_mv = (before - now) * vec2(0.5, -0.5);
    vec2 moved = (now - before) * primary_u.depth_motion.zw;
    vec2 sz = abs(moved);
    if (use_fp_cam)
        return packSnorm2x16(clamp(moved, -1.0, 1.0)) ^ PRIMARY_GUIDES_MOTION_FLIP;
    return max(sz.x, sz.y) <= 1.0 ? (packSnorm2x16(moved) ^ PRIMARY_GUIDES_MOTION_FLIP) : 0u;
}

void pt_eval_surface(ivec2 pixel, uint built_id, uint prim_id, bool is_fp)
{
    if (built_id >= SCENE_INSTANCES_MOST)
        return;

    uint scene_inst_base = primary_u.scene_at.x + SCENE_INSTANCE_OFFSET + primary_u.scene_at.y * SCENE_INSTANCE_COPY;
    uint inst_at = scene_inst_base + built_id * SCENE_INSTANCE_WORDS;
    uint prev_at = scene_inst_base + SCENE_INSTANCE_PREV_LOCAL_OFFSET + built_id * SCENE_INSTANCE_PREV_WORDS;

    uint mesh_kind = table.words[prev_at + SCENE_INSTANCE_PREV_MESH_KIND];
    uint mesh = mesh_kind & 0xFFFFu;
    uint kind = mesh_kind >> 16u;
    if (mesh == 0u || mesh >= PRIMARY_HIT_MESHES)
        return;

    uint record = mesh << 2u;
    uint corners_base = table.words[record + 0u];
    uint attributes = table.words[record + 1u];
    uint materials_base = table.words[record + 2u];
    if (corners_base == 0u || attributes == 0u)
        return;

    uint tri_count = (attributes - corners_base) / 3u;
    if (prim_id >= tri_count)
        return;

    uint positions = materials_base + ((tri_count + 1u) >> 1u);
    uint corners = corners_base + prim_id * 3u;
    uint mat_word = table.words[materials_base + (prim_id >> 1u)];
    uint material = (mat_word >> ((prim_id & 1u) << 4u)) & 0xFFFFu;
#ifdef PT_SURFACE_BSP_ONLY
    const bool is_bsp = true;
    const uint skinned = 0u;
#else
    uint pbr_hdr = pbr_mat_header(material);
    uint pbr_domain = (pbr_hdr >> PBR_HDR_DOMAIN_SHIFT) & PBR_HDR_DOMAIN_MASK;
    uint structure_mesh = primary_u.counts.w;
    bool is_bsp = !is_fp && ((structure_mesh != 0u) ? (mesh == structure_mesh)
        : (kind == 0u && pbr_domain == PBR_DOMAIN_SENV));
    uint skinned = table.words[inst_at + SCENE_INSTANCE_SKINNED];
#endif
    mat4x3 to_world = primary_load_xform(inst_at + SCENE_INSTANCE_TRANSFORM);

    // Pass 1 (before ray-triangle intersection): load ONLY vertex indices, UVs, and world positions.
    // Deferring normals/tangents, local/bind positions, and previous-frame transforms until after
    // world_pos[3] and uv[3] die trims ~55 VGPRs from the peak live range (critical for Wave32
    // occupancy and avoiding scratch spills on RDNA3/3.5).
    uvec3 v_idx;
    vec3 world_pos[3];
    vec2 uv[3];

    for (int c = 0; c < 3; c++)
    {
        uint idx = table.words[corners + uint(c)];
        v_idx[c] = idx;
        uint attr_at = attributes + idx * 6u;
        uv[c] = vec2(uintBitsToFloat(table.words[attr_at + 0u]), uintBitsToFloat(table.words[attr_at + 1u]));

        vec3 lpos;
#ifdef PT_SURFACE_BSP_ONLY
        {
            uint p_at = positions + idx * 3u;
            lpos = uintBitsToFloat(uvec3(table.words[p_at + 0u], table.words[p_at + 1u], table.words[p_at + 2u]));
        }
#else
        if (skinned != 0u)
        {
            uint sk = (skinned - 1u) + idx * PRIMARY_SKINNED_WORDS;
            lpos = uintBitsToFloat(uvec3(hit_skinned.words[sk + 0u], hit_skinned.words[sk + 1u], hit_skinned.words[sk + 2u]));
        }
        else
        {
            uint p_at = positions + idx * 3u;
            lpos = uintBitsToFloat(uvec3(table.words[p_at + 0u], table.words[p_at + 1u], table.words[p_at + 2u]));
        }
#endif
        world_pos[c] = to_world * vec4(lpos, 1.0);
    }

    // Exact ray-triangle intersection + analytical Igehy/Schied ray differentials for +X and +Y pixels
#ifdef PT_SURFACE_BSP_ONLY
    const bool use_fp_cam = false;
    vec3 eye = primary_u.camera[0].xyz;
#else
    bool use_fp_cam = is_fp && (((primary_u.counts.z & 16u) != 0u) || (primary_u.fp_depth_range.z > 0.5)) &&
        (dot(primary_u.fp_camera[1].xyz, primary_u.fp_camera[1].xyz) > 1.0e-6);
    vec3 eye = use_fp_cam ? primary_u.fp_camera[0].xyz : primary_u.camera[0].xyz;
#endif
    vec3 ray_dir = primary_pixel_ray(vec2(pixel) + 0.5, use_fp_cam);
    vec3 ray_dx = primary_pixel_ray(vec2(pixel) + vec2(1.5, 0.5), use_fp_cam);
    vec3 ray_dy = primary_pixel_ray(vec2(pixel) + vec2(0.5, 1.5), use_fp_cam);

    vec3 e1 = world_pos[1] - world_pos[0];
    vec3 e2 = world_pos[2] - world_pos[0];
    vec3 plane = cross(e1, e2);
    float area = dot(plane, plane);
    float denom = dot(ray_dir, plane);

    vec3 w = vec3(1.0 / 3.0);
    vec3 p_curr = (world_pos[0] + world_pos[1] + world_pos[2]) * (1.0 / 3.0);
    float hit_t = length(p_curr - eye);
    vec2 st = (uv[0] + uv[1] + uv[2]) * (1.0 / 3.0);
    vec3 dpx = vec3(0.0), dpy = vec3(0.0);
    vec3 dw_dx = vec3(0.0), dw_dy = vec3(0.0);
    vec2 duv_dx = vec2(0.0), duv_dy = vec2(0.0);

    if (abs(denom) > 1.0e-12 && area > 1.0e-24)
    {
        float t_plane = dot(world_pos[0] - eye, plane) / denom;
        vec3 p_hit = eye + ray_dir * max(t_plane, 1.0e-4);
        vec3 rel = p_hit - world_pos[0];
        float b1 = clamp(dot(cross(rel, e2), plane) / area, 0.0, 1.0);
        float b2 = clamp(dot(cross(e1, rel), plane) / area, 0.0, 1.0);
        float bsum = b1 + b2;
        if (bsum > 1.0)
        {
            b1 /= bsum;
            b2 /= bsum;
        }
        w = vec3(1.0 - b1 - b2, b1, b2);
        p_curr = w.x * world_pos[0] + w.y * world_pos[1] + w.z * world_pos[2];
        hit_t = length(p_curr - eye);
        st = w.x * uv[0] + w.y * uv[1] + w.z * uv[2];

        float max_dp = max(hit_t * 0.5, 0.05);
        float max_dp2 = max_dp * max_dp;
        float fx = dot(ray_dx, plane);
        if (abs(fx) > 1.0e-12)
        {
            vec3 px_hit = eye + ray_dx * (dot(world_pos[0] - eye, plane) / fx);
            vec3 rel_x = px_hit - world_pos[0];
            float wy = dot(cross(rel_x, e2), plane) / area;
            float wz = dot(cross(e1, rel_x), plane) / area;
            vec3 wx = vec3(1.0 - wy - wz, wy, wz);
            dpx = px_hit - p_curr;
            dw_dx = wx - w;
            duv_dx = wx.x * uv[0] + wx.y * uv[1] + wx.z * uv[2] - st;
            float dpx2 = dot(dpx, dpx);
            if (dpx2 > max_dp2)
            {
                float s = max_dp * inversesqrt(dpx2);
                dpx *= s;
                dw_dx *= s;
                duv_dx *= s;
            }
        }
        float fy = dot(ray_dy, plane);
        if (abs(fy) > 1.0e-12)
        {
            vec3 py_hit = eye + ray_dy * (dot(world_pos[0] - eye, plane) / fy);
            vec3 rel_y = py_hit - world_pos[0];
            float wy = dot(cross(rel_y, e2), plane) / area;
            float wz = dot(cross(e1, rel_y), plane) / area;
            vec3 wy_b = vec3(1.0 - wy - wz, wy, wz);
            dpy = py_hit - p_curr;
            dw_dy = wy_b - w;
            duv_dy = wy_b.x * uv[0] + wy_b.y * uv[1] + wy_b.z * uv[2] - st;
            float dpy2 = dot(dpy, dpy);
            if (dpy2 > max_dp2)
            {
                float s = max_dp * inversesqrt(dpy2);
                dpy *= s;
                dw_dy *= s;
                duv_dy *= s;
            }
        }
        // Scale UV differentials toward display-pixel footprint on sub-1440p internal targets
        // (FSR / DLSS upscaling) so 2048^2 procedural bakes and albedo/ORM maps do not lose ~1 mip,
        // capped at 0.65 (-0.62 mip bias, matching material_draw.frag's -0.65 anti-shimmer floor).
        vec2 render_sz = max(vec2(primary_u.corners.zw - primary_u.corners.xy), vec2(1.0));
        float eff_h = max(render_sz.x * (9.0 / 16.0), render_sz.y);
        float uv_mip_scale = clamp(eff_h * (1.0 / 1440.0), 0.65, 1.0);
        duv_dx *= uv_mip_scale;
        duv_dy *= uv_mip_scale;
    }

    // Pass 2 (world_pos[3] and uv[3] are now dead): accumulate interpolated surface frame (TBN)
    // and analytical screen-space normal differentials directly from L0-hot attributes without
    // keeping local_n[3] / local_t[3] arrays live in registers.
    vec3 ln_sum = vec3(0.0);
    vec3 ldx_sum = vec3(0.0);
    vec3 ldy_sum = vec3(0.0);
    vec3 lt_sum = vec3(0.0);
    float flip = 1.0;
#ifdef SCENERY_DISPATCH_HAS_TERRAIN
    float v_ao_sum = 0.0;
    bool has_v_ao = false;
    bool has_osnm_uv = false;
    uint osnm_slot = 0u;
    vec2 osnm_uv_sum = vec2(0.0);
    vec2 osnm_dux_sum = vec2(0.0);
    vec2 osnm_duy_sum = vec2(0.0);
#endif
    for (int c = 0; c < 3; c++)
    {
        uint idx = v_idx[c];
        uint attr_at = attributes + idx * 6u;
        if ((table.words[attr_at + 5u] & 1u) != 0u)
            flip = -1.0;
#ifdef SCENERY_DISPATCH_HAS_TERRAIN
        uint w4 = table.words[attr_at + 4u];
        uint w4_hi = w4 >> 16u;
        if ((w4_hi & 0xF000u) == 0xA000u)
        {
            has_v_ao = true;
            v_ao_sum += w[c] * (float(w4 & 0xFFFFu) * (1.0 / 65535.0));
            uint os_id = w4_hi & 0x0FFFu;
            if (os_id != 0u)
            {
                has_osnm_uv = true;
                osnm_slot = os_id;
                vec2 u2 = unpackUnorm2x16(table.words[attr_at + 3u]);
                osnm_uv_sum += w[c] * u2;
                osnm_dux_sum += dw_dx[c] * u2;
                osnm_duy_sum += dw_dy[c] * u2;
            }
        }
        else
        {
            v_ao_sum += w[c];
        }
#endif

        vec3 ln, lt;
#ifdef PT_SURFACE_BSP_ONLY
        ln = primary_unfold(unpackSnorm2x16(table.words[attr_at + 2u]));
        lt = primary_unfold(unpackSnorm2x16(table.words[attr_at + 3u]));
#else
        if (skinned != 0u)
        {
            uint sk = (skinned - 1u) + idx * PRIMARY_SKINNED_WORDS;
            vec2 a = unpackHalf2x16(hit_skinned.words[sk + 3u]);
            vec2 b = unpackHalf2x16(hit_skinned.words[sk + 4u]);
            vec2 d = unpackHalf2x16(hit_skinned.words[sk + 5u]);
            ln = vec3(a, b.x);
            lt = vec3(b.y, d);
        }
        else
        {
            ln = primary_unfold(unpackSnorm2x16(table.words[attr_at + 2u]));
            lt = primary_unfold(unpackSnorm2x16(table.words[attr_at + 3u]));
        }
#endif
        vec3 n_c = dot(ln, ln) > 1.0e-12 ? normalize(ln) : vec3(0.0, 0.0, 1.0);
        ln_sum += w[c] * n_c;
        ldx_sum += dw_dx[c] * n_c;
        ldy_sum += dw_dy[c] * n_c;
        lt_sum += w[c] * lt;
    }

    mat3 normal_to_world = mat3(to_world);
    vec3 raw_n = normal_to_world * ln_sum;
    float raw_n2 = dot(raw_n, raw_n);
    vec3 geo_n;
    vec3 dgeo_dx = vec3(0.0), dgeo_dy = vec3(0.0);
    if (raw_n2 > 1.0e-24)
    {
        float inv_rn = inversesqrt(raw_n2);
        geo_n = raw_n * inv_rn;
        vec3 raw_dx = normal_to_world * ldx_sum;
        vec3 raw_dy = normal_to_world * ldy_sum;
        dgeo_dx = (raw_dx - geo_n * dot(geo_n, raw_dx)) * inv_rn;
        dgeo_dy = (raw_dy - geo_n * dot(geo_n, raw_dy)) * inv_rn;
    }
    else
    {
        geo_n = area > 1.0e-24 ? normalize(plane) : -ray_dir;
    }
    vec3 raw_t = normal_to_world * lt_sum;
    raw_t = raw_t - geo_n * dot(geo_n, raw_t);
    vec3 T;
    if (dot(raw_t, raw_t) > 1.0e-12)
        T = normalize(raw_t);
    else
    {
        float s = geo_n.z >= 0.0 ? 1.0 : -1.0;
        float a = -1.0 / (s + geo_n.z);
        T = normalize(vec3(1.0 + s * geo_n.x * geo_n.x * a, s * geo_n.x * geo_n.y * a, -s * geo_n.x));
    }
    vec3 B = cross(geo_n, T) * flip;
    mat3 tbn = mat3(T, B, geo_n);

    vec3 flat_w = area > 1.0e-24 ? normalize(plane) : geo_n;
    bool flip_flat = dot(flat_w, geo_n) < 0.0;
    if (flip_flat)
        flat_w = -flat_w;

#ifdef SCENERY_DISPATCH_GLSL
    vec3 p_local = vec3(0.0);
    vec3 p_bind = vec3(0.0);
    vec3 lp0, lp1, lp2;
    for (int c = 0; c < 3; c++)
    {
        uint idx = v_idx[c];
        uint p_at = positions + idx * 3u;
        vec3 bp = uintBitsToFloat(uvec3(table.words[p_at + 0u], table.words[p_at + 1u], table.words[p_at + 2u]));
        vec3 lp = bp;
        if (skinned != 0u)
        {
            uint sk = (skinned - 1u) + idx * PRIMARY_SKINNED_WORDS;
            lp = uintBitsToFloat(uvec3(hit_skinned.words[sk + 0u], hit_skinned.words[sk + 1u], hit_skinned.words[sk + 2u]));
        }
        p_local += w[c] * lp;
        p_bind += w[c] * bp;
        if (c == 0) lp0 = lp;
        else if (c == 1) lp1 = lp;
        else lp2 = lp;
    }
    vec3 ng_raw = cross(lp1 - lp0, lp2 - lp0);
    vec3 ng_obj = dot(ng_raw, ng_raw) > 1.0e-18 ? normalize(ng_raw) : vec3(0.0, 0.0, 1.0);
    if (flip_flat)
        ng_obj = -ng_obj;
#endif

    bool pt_playable = (primary_u.counts.z & 4u) != 0u;
    bool pt_rough_spec_fold = (primary_u.counts.z & 8u) != 0u;
#ifdef PT_SURFACE_BSP_ONLY
    const uint out_owner = 0u;
    const bool fp_hit = false;
    const uint motion_w = 0u;
    // Wave 75C: Emit direct RG16F static-BSP motion before pt_eval_canonical_pbr so
    // temporary clip registers die immediately (+0 peak VGPRs in terrain.comp).
    if ((primary_u.counts.z & PRIMARY_FLAG_WRITE_MOTION) != 0u)
    {
        vec2 mv = vec2(0.0);
        if (primary_u.counts.y != 0u)
        {
            vec4 p4 = vec4(p_curr, 1.0);
            vec3 cc_m = vec3(
                dot(primary_u.world_to_clip[0], p4),
                dot(primary_u.world_to_clip[1], p4),
                dot(primary_u.world_to_clip[3], p4));
            vec3 cp_m = vec3(
                dot(primary_u.prev_world_to_clip[0], p4),
                dot(primary_u.prev_world_to_clip[1], p4),
                dot(primary_u.prev_world_to_clip[3], p4));
            if (cc_m.z > 0.0 && cp_m.z > 0.0)
                mv = (cp_m.xy / cp_m.z - cc_m.xy / cc_m.z) * vec2(0.5, -0.5);
        }
        imageStore(out_motion, pixel, vec4(mv, 0.0, 0.0));
    }
#else
    uint out_owner = is_bsp ? 0u : table.words[prev_at + SCENE_INSTANCE_PREV_OWNER];
    bool fp_hit = is_fp || ((out_owner & 0xFFFFu) == 65535u);
    if (fp_hit && (out_owner & 0xFFFFu) != 65535u)
        out_owner = (out_owner & 0xFFFF0000u) | 65535u;

#ifdef SCENERY_DISPATCH_GLSL
    uint prev_flags = table.words[prev_at + SCENE_INSTANCE_PREV_FLAGS];
#else
    uint prev_flags = is_bsp ? 0u : table.words[prev_at + SCENE_INSTANCE_PREV_FLAGS];
#endif
    bool prev_inst_valid = (prev_flags & SCENE_INSTANCE_PREV_VALID_BIT) != 0u;

    // Static BSP has zero object motion: skip prev_to_world SSBO loads (48B) and mat4x3 multiplies.
    // Dynamic models evaluate prev_to_world * vec4(p_prev_local, 1.0) once (w.x+w.y+w.z == 1.0).
    // Wave 75C: Store direct RG16F motion right here before pt_eval_canonical_pbr (+0 peak VGPRs).
    uint motion_w = 0u;
    vec2 direct_mv = vec2(0.0);
    if (!is_bsp)
    {
        if (primary_u.counts.y == 0u)
        {
            motion_w = use_fp_cam ? PRIMARY_GUIDES_MOTION_FLIP : 0u;
        }
        else if (use_fp_cam && (primary_u.fp_depth_range.w < 0.5 || !prev_inst_valid))
        {
            motion_w = PRIMARY_GUIDES_MOTION_FLIP;
        }
        else if (fp_hit && !use_fp_cam)
        {
            // First-person weapon pixel without FP camera: never fall through to world-camera MVs.
            motion_w = 0u;
        }
        else
        {
            uint prev_skinned = table.words[prev_at + SCENE_INSTANCE_PREV_SKINNED];
            vec3 p_prev_local = vec3(0.0);
            if (prev_inst_valid && prev_skinned != 0u)
            {
                for (int c = 0; c < 3; c++)
                {
                    uint psk = (prev_skinned - 1u) + v_idx[c] * PRIMARY_SKINNED_WORDS;
                    vec3 pl = uintBitsToFloat(uvec3(hit_skinned_prev.words[psk + 0u],
                        hit_skinned_prev.words[psk + 1u], hit_skinned_prev.words[psk + 2u]));
                    p_prev_local += w[c] * pl;
                }
            }
            else
            {
#ifdef SCENERY_DISPATCH_GLSL
                p_prev_local = p_local;
#else
                for (int c = 0; c < 3; c++)
                {
                    uint idx = v_idx[c];
                    vec3 pl;
                    if (skinned != 0u)
                    {
                        uint sk = (skinned - 1u) + idx * PRIMARY_SKINNED_WORDS;
                        pl = uintBitsToFloat(uvec3(hit_skinned.words[sk + 0u],
                            hit_skinned.words[sk + 1u], hit_skinned.words[sk + 2u]));
                    }
                    else
                    {
                        uint p_at = positions + idx * 3u;
                        pl = uintBitsToFloat(uvec3(table.words[p_at + 0u],
                            table.words[p_at + 1u], table.words[p_at + 2u]));
                    }
                    p_prev_local += w[c] * pl;
                }
#endif
            }
            mat4x3 prev_to_world = primary_load_xform(prev_at + SCENE_INSTANCE_PREV_TRANSFORM);
            vec3 p_prev = prev_to_world * vec4(p_prev_local, 1.0);
            motion_w = primary_motion_eval(p_curr, p_prev, use_fp_cam, prev_inst_valid, direct_mv);
        }
    }
    else if ((primary_u.counts.z & PRIMARY_FLAG_WRITE_MOTION) != 0u && primary_u.counts.y != 0u)
    {
        vec4 p4 = vec4(p_curr, 1.0);
        vec3 cc_m = vec3(
            dot(primary_u.world_to_clip[0], p4),
            dot(primary_u.world_to_clip[1], p4),
            dot(primary_u.world_to_clip[3], p4));
        vec3 cp_m = vec3(
            dot(primary_u.prev_world_to_clip[0], p4),
            dot(primary_u.prev_world_to_clip[1], p4),
            dot(primary_u.prev_world_to_clip[3], p4));
        if (cc_m.z > 0.0 && cp_m.z > 0.0)
            direct_mv = (cp_m.xy / cp_m.z - cc_m.xy / cc_m.z) * vec2(0.5, -0.5);
    }
    if ((primary_u.counts.z & PRIMARY_FLAG_WRITE_MOTION) != 0u)
        imageStore(out_motion, pixel, vec4(direct_mv, 0.0, 0.0));
#endif // !PT_SURFACE_BSP_ONLY
    uint index = material + 1u;

    vec3 to_eye = eye - p_curr;
    float eye_d2 = dot(to_eye, to_eye);
    vec3 view_dir = eye_d2 > 1.0e-12 ? to_eye * inversesqrt(eye_d2) : -ray_dir;

    PbrEvalContext ctx = pbr_eval_context_init();
    ctx.mat_id = material;
    ctx.is_primary = true;
    ctx.is_fp = fp_hit;
    ctx.has_derivs = true;
    ctx.st = st;
    ctx.dst_dx = duv_dx;
    ctx.dst_dy = duv_dy;
    ctx.world_pos = p_curr;
    ctx.has_local = !is_bsp;
    ctx.to_world = to_world;
#ifdef SCENERY_DISPATCH_GLSL
    ctx.has_local = true;
    ctx.has_local_geo = true;
    ctx.has_bind_pos = true;
    ctx.local_pos = p_local;
    ctx.bind_pos = p_bind;
    ctx.local_geo_n = ng_obj;
#endif
    ctx.geo_n = geo_n;
    ctx.flat_n = flat_w;
    ctx.tbn = tbn;
    ctx.eye = eye;
    ctx.view_dir = view_dir;
    ctx.dpx = dpx;
    ctx.dpy = dpy;
    ctx.dnx = dgeo_dx;
    ctx.dny = dgeo_dy;
    ctx.cone_width = max(length(dpx), length(dpy));
    ctx.frame_at = primary_u.scene_at.z;
#ifdef SCENERY_DISPATCH_HAS_TERRAIN
    ctx.has_vertex_ao = has_v_ao;
    ctx.vertex_ao = has_v_ao ? clamp(v_ao_sum, 0.0, 1.0) : 1.0;
    ctx.has_osnm_uv = has_osnm_uv;
    ctx.osnm_slot = osnm_slot;
    ctx.osnm_uv = osnm_uv_sum;
    ctx.osnm_dux = osnm_dux_sum;
    ctx.osnm_duy = osnm_duy_sum;
#endif
#if !defined(PT_SURFACE_BSP_ONLY) && !defined(PBR_EVAL_NO_CLUTTER)
    if (pbr_domain == PBR_DOMAIN_CLUTTER)
    {
        ctx.instance_tint = table.words[inst_at + SCENE_INSTANCE_CLUSTER];
        if (st.y < 0.0)
            ctx.vertex_albedo = hit_vertex_albedo(attributes, v_idx[0], v_idx[1], v_idx[2], w);
    }
#endif
#ifdef SCENERY_DISPATCH_HAS_TERRAIN
    uint inst_flags = table.words[inst_at + SCENE_INSTANCE_FLAGS];
    if ((inst_flags & SCENE_INSTANCE_ROCK_BIT) != 0u &&
        primary_u.scene_at.x > (10u * 2048u) && primary_u.scene_at.y < 10u)
    {
        uint rock_idx_p1 = prev_flags >> 16u;
        if (rock_idx_p1 != 0u && rock_idx_p1 <= 512u)
        {
            // RT_HIT_ROCK_PLANES precedes RT_HIT_SCENE (scene_at.x) by RT_SCENES (10) * RT_ROCK_PLANE_COPY (512 * 4).
            uint rock_planes_base = primary_u.scene_at.x - (10u - primary_u.scene_at.y) * 2048u;
            uint rp_at = rock_planes_base + (rock_idx_p1 - 1u) * 4u;
            vec4 gplane = uintBitsToFloat(uvec4(
                table.words[rp_at + 0u],
                table.words[rp_at + 1u],
                table.words[rp_at + 2u],
                table.words[rp_at + 3u]));
            if (gplane.w > 0.5)
                ctx.rock_ground_plane = vec4(-gplane.x, -gplane.y, 1.0, -gplane.z);
        }
    }
#endif
#ifndef PT_SURFACE_BSP_ONLY
    if (pbr_domain == PBR_DOMAIN_SOSO || pbr_domain == PBR_DOMAIN_SENV_ON_MODEL)
    {
        vec3 si, cc;
        instance_colours(primary_u.scene_at.w, built_id, material, si, cc);
        ctx.inst_si = si;
        ctx.inst_cc = cc;
    }
#endif

    PbrSurface surf = pt_eval_canonical_pbr(ctx);

    if (!surf.valid)
    {
        primary_pt_native_store(pixel, geo_n, geo_n, 1.0, vec3(0.0), vec3(0.0),
            vec3(0.0), vec3(0.0), out_owner, 0u, false, false, 0.0, 0.0, 0u,
            motion_w, p_curr, eye, pt_playable, pt_rough_spec_fold, fp_hit, false);
        return;
    }
    uint gz_key = (index != 0u && index < PRIMARY_GUIDES_MATERIAL_AUTHORED)
        ? (PRIMARY_GUIDES_MATERIAL_MARK | index | (surf.authored_rough ? PRIMARY_GUIDES_MATERIAL_AUTHORED : 0u))
        : 0u;
    float toksvig = surf.disable_toksvig ? 0.0 : surf.toksvig_a2;
    primary_pt_native_store(pixel, geo_n, surf.normal, surf.roughness, surf.f0, surf.f90,
        surf.diffuse, surf.emission, out_owner, gz_key, surf.two_sided, surf.foliage,
        toksvig, surf.aux_weight, surf.sss_profile, motion_w, p_curr, eye, pt_playable, pt_rough_spec_fold, fp_hit,
        pt_glint_place(p_curr, surf.glint));
}

#endif
