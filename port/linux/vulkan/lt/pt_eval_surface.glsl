// PT_EVAL_SURFACE.GLSL
//
// Shared bindless primary surface evaluator used by BOTH #6 Primary-Ray PT and #4 GPU-Driven
// VisBuf (included by lt/lt2_pt_primary_shade.comp).
//
// Given (pixel, built_instance_id, prim_id), recovers the triangle's posed vertices, analytical
// ray-triangle hit + Igehy/Schied ray differentials, evaluates environment or model materials
// (including radiosity lamp texture modulation, BSP micro-rock detail, model Steep POM/Sobel/
// cavity AO/ORM), computes exact previous-frame motion vectors, and writes all 5 G-buffer targets
// matching lt/material_draw.frag bit-for-bit.

#ifndef PT_EVAL_SURFACE_GLSL
#define PT_EVAL_SURFACE_GLSL

#include "scene_records.glsl"
#include "scenery_rock.glsl"
#include "scenery_flora.glsl"
#include "terrain_pbr.glsl"
#define FPW_COMPUTE_SAFE
#include "fp_weapon_finish.glsl"
#include "fp_launcher_finish.glsl"
#include "vehicle_warthog.glsl"
#include "vehicle_pelican.glsl"
#include "vehicle_scorpion.glsl"
#include "actor_jackal.glsl"
#include "scenery_covenant.glsl"
#include "vehicle_ghost.glsl"

#ifndef SCENE_MESH_TRI_COUNT
#define SCENE_MESH_TRI_COUNT 1u
#define SCENE_MESH_BOUNDS_XY 2u
#define SCENE_MESH_BOUNDS_ZR 3u
#endif
#ifndef SCENE_INSTANCE_PREV_MESH_KIND
#define SCENE_INSTANCE_PREV_MESH_KIND 14u
#define SCENE_INSTANCE_PREV_OWNER 15u
#endif

#define PRIMARY_HIT_MESHES 4096u
#define PRIMARY_SKINNED_WORDS 6u

// Exact bit constants from lt/material_draw.frag
#define PRIMARY_INPUT_LIGHTMAP 0x100u
#define PRIMARY_INPUT_ALL_SHAPES 0x200u
#define PRIMARY_INPUT_PRESENT 0x400u
#define PRIMARY_INPUT_CARDS 0x800u
#define PRIMARY_GUIDES_ROUGHNESS_NONE 255u
#define PRIMARY_GUIDES_MATERIAL_MARK 0x8000u
#define PRIMARY_GUIDES_MATERIAL_AUTHORED 0x4000u
#define PRIMARY_GUIDES_MOTION_FLIP 0x80008000u

// Shared 64-byte (16 uint32) PtMaterial table contract (set 0 binding 13, 4096 entries)
#define PT_MAT_STRIDE 16u
#define PT_MAT_WORD_FLAGS 8u
#define PT_MAT_WORD_CUBE_R 9u
#define PT_MAT_WORD_CUBE_TINT 10u
#define PT_MAT_WORD_ENV_BASE_A2_Q 11u
#define PT_MAT_WORD_CURATED_ROUGH 12u
#define PT_MAT_WORD_CURATED_REFL 13u
#define PT_MAT_WORD_EMISSION_SCALE 14u
#define PT_MAT_WORD_SPEC_TINT 15u

#define PT_MAT_FLAG_VALID (1u << 0u)
#define PT_MAT_FLAG_IS_MODEL (1u << 1u)
#define PT_MAT_FLAG_IS_ENV (1u << 2u)
#define PT_MAT_FLAG_HAS_REFL (1u << 3u)
#define PT_MAT_FLAG_ENV_TOKSVIG (1u << 4u)
#define PT_MAT_FLAG_HAS_CURATED_ROUGH (1u << 5u)
#define PT_MAT_FLAG_HAS_CURATED_REFL (1u << 6u)
#define PT_MAT_FLAG_HAS_CUBE_TINT (1u << 7u)
#define PT_MAT_FLAG_HAS_SPEC_TINT (1u << 8u)
#define PT_MAT_FLAG_IS_CONDUCTOR (1u << 9u)
#define PT_MAT_SCENERY_FAMILY_SHIFT 10u
#define PT_MAT_SCENERY_FAMILY_MASK 15u
#define PT_MAT_SCENERY_PROFILE_SHIFT 14u
#define PT_MAT_SCENERY_PROFILE_MASK 15u
#define PT_MAT_SCENERY_FAMILY_ROCK 1u
#define PT_MAT_SCENERY_FAMILY_FRAG_GRENADE 6u
#define PT_MAT_SCENERY_FAMILY_FP_LAUNCHER 10u
#define PT_MAT_SCENERY_FAMILY_WARTHOG 11u
#define PT_MAT_SCENERY_FAMILY_PELICAN 12u
#define PT_MAT_SCENERY_FAMILY_SCORPION 13u
#define PT_MAT_SCENERY_FAMILY_JACKAL 14u
#define PT_MAT_SCENERY_FAMILY_COV_SCENERY 15u
#define PT_MAT_SCENERY_FAMILY_GHOST 15u

// Exact PT-native G-buffer constants from lt/material_draw.frag (#ifdef PT_NATIVE)
#define PRIMARY_PT_MAT_REFLECT_CONDUCTOR 0.2
#define PRIMARY_PT_MAT_SPECULAR_TINT_BIT (1u << 9u)
#define PRIMARY_PT_SURF_FLAG_HAS_MAT 0x20u
#define PRIMARY_PT_SURF_FLAG_SPEC 0x40u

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

uint primary_share_byte(float x)
{
    return uint(int(floor(clamp(x, 0.0, 1.0) * 255.0 + 0.5)));
}

// Packs Kaplanyan-Hill screen-space normal variance add_a2 (clamped to [0, 0.24], wire range [0, 0.36])
// into inputs.y[16..23] with bit 31 marker, matching lt/material_draw.frag's pt_toksvig_pack.
uint primary_toksvig_word(float add_a2)
{
    float clamped = (!isnan(add_a2) && !isinf(add_a2)) ? clamp(add_a2, 0.0, 0.24) : 0.0;
    return 0x80000000u | (primary_share_byte(clamped * (1.0 / 0.36)) << 16u);
}

uint primary_pt_pack_u10_rgb(vec3 c)
{
    uvec3 q = uvec3(clamp(round(sqrt(clamp(c, 0.0, 1.0)) * 1023.0), 0.0, 1023.0));
    return q.r | (q.g << 10u) | (q.b << 20u);
}

vec3 primary_pt_default_grazing(vec3 f0)
{
    return any(greaterThan(f0, vec3(0.0))) ? vec3(1.0) : vec3(0.0);
}

void primary_pt_apply_reflectance(float reflectance, vec3 specular, vec3 grazing, vec3 env_mask,
    float model_mask, out vec3 f0, out vec3 f90)
{
    f0 = clamp(specular, 0.0, 1.0);
    f90 = grazing;
    if (reflectance >= 0.0)
    {
        f0 = vec3(clamp(reflectance, 0.0, 1.0));
        f90 = primary_pt_default_grazing(f0);
        if (reflectance >= PRIMARY_PT_MAT_REFLECT_CONDUCTOR && env_mask.r >= 0.0)
        {
            f0 *= env_mask;
            f90 = env_mask;
        }
        else if (reflectance >= PRIMARY_PT_MAT_REFLECT_CONDUCTOR && model_mask >= 0.0)
        {
            float m = clamp(model_mask, 0.0, 1.0);
            vec3 authored = clamp(specular, 0.0, 1.0);
            vec3 authored_g = clamp(grazing, 0.0, 1.0);
            vec3 hue_src = max(authored, authored_g);
            float hue_mx = max(hue_src.r, max(hue_src.g, hue_src.b));
            vec3 tint = hue_mx > 1.0e-4 ? (hue_src / hue_mx) : vec3(1.0);
            vec3 metal_f0 = max(vec3(clamp(reflectance, 0.0, 1.0)) * tint, authored);
            f0 = mix(vec3(0.04), metal_f0, m);
            f90 = max(primary_pt_default_grazing(f0), authored_g);
        }
    }
}

struct PrimaryPtMat
{
    uint mat_set;
    uint flags;
    bool valid;
    float cube_r;
    vec4 cube_tint;
    float curated_r;
    float curated_refl;
    bool has_spec_tint;
    vec3 spec_tint;
};

PrimaryPtMat primary_pt_load_mat(uint material)
{
    PrimaryPtMat pm;
    pm.mat_set = 0u;
    pm.flags = 0u;
    pm.valid = false;
    pm.cube_r = 0.0;
    pm.cube_tint = vec4(0.0);
    pm.curated_r = -1.0;
    pm.curated_refl = -1.0;
    pm.has_spec_tint = false;
    pm.spec_tint = vec3(1.0);
    if (material >= 4096u)
        return pm;

    uint base = material * PT_MAT_STRIDE;
    pm.mat_set = pt_mat_buf.words[base + 0u];
    pm.flags = pt_mat_buf.words[base + PT_MAT_WORD_FLAGS];
    pm.valid = (pm.flags & PT_MAT_FLAG_VALID) != 0u;
    if (pm.valid)
    {
        pm.cube_r = uintBitsToFloat(pt_mat_buf.words[base + PT_MAT_WORD_CUBE_R]);
        if ((pm.flags & PT_MAT_FLAG_HAS_CUBE_TINT) != 0u)
            pm.cube_tint = unpackUnorm4x8(pt_mat_buf.words[base + PT_MAT_WORD_CUBE_TINT]);
        if ((pm.flags & PT_MAT_FLAG_HAS_CURATED_ROUGH) != 0u)
            pm.curated_r = uintBitsToFloat(pt_mat_buf.words[base + PT_MAT_WORD_CURATED_ROUGH]);
        if ((pm.flags & PT_MAT_FLAG_HAS_CURATED_REFL) != 0u)
            pm.curated_refl = uintBitsToFloat(pt_mat_buf.words[base + PT_MAT_WORD_CURATED_REFL]);
        if ((pm.flags & PT_MAT_FLAG_HAS_SPEC_TINT) != 0u)
        {
            vec4 st_p = unpackUnorm4x8(pt_mat_buf.words[base + PT_MAT_WORD_SPEC_TINT]);
            if (st_p.a > 0.0)
            {
                pm.has_spec_tint = true;
                pm.spec_tint = st_p.rgb;
            }
        }
    }
    else if (pm.mat_set != 0u)
    {
        if ((pm.mat_set & (1u << 0u)) != 0u)
            pm.curated_r = uintBitsToFloat(pt_mat_buf.words[base + 1u]);
        if ((pm.mat_set & (1u << 4u)) != 0u)
            pm.curated_refl = uintBitsToFloat(pt_mat_buf.words[base + 5u]);
        if ((pm.mat_set & PRIMARY_PT_MAT_SPECULAR_TINT_BIT) != 0u)
        {
            pm.has_spec_tint = true;
            pm.spec_tint = vec3(float((pm.mat_set >> 10u) & 127u), float((pm.mat_set >> 17u) & 127u),
                float((pm.mat_set >> 24u) & 127u)) * (1.0 / 127.0);
        }
    }
    return pm;
}

// Exact bit-for-bit match to material_draw.frag's pt_native_pack_outputs + diffuse/emission stores.
void primary_pt_native_store(ivec2 pixel, vec3 raw_face, vec3 raw_n, float roughness, vec3 f0, vec3 f90,
    vec3 diffuse, vec3 emission, uint owner, uint gz_key, bool two_sided, bool foliage,
    float toksvig_a2, uint motion_w, vec3 p_curr, vec3 eye, bool playable, bool rough_spec_fold_on)
{
    bool is_fp = (owner & 0xFFFFu) == 65535u;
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
    bool rough_fold = glossy_s && !mirror_s && !is_fp && rough_spec_fold_on && playable &&
        roughness >= 0.65 && f0_peak < 0.25;
    bool spec_el = glossy_s && !mirror_s && !rough_fold && roughness >= 0.045;
    bool has_mat = (owner != 0u) || glossy_s || foliage;

    uint mat_tag = ((gz_key ^ (gz_key >> 7u)) & 0x1Fu) |
        (has_mat ? PRIMARY_PT_SURF_FLAG_HAS_MAT : 0u) |
        (spec_el ? PRIMARY_PT_SURF_FLAG_SPEC : 0u);
    uint rough8 = uint(clamp(round(roughness * 255.0), 0.0, 255.0));
    uint ts_bit = two_sided ? 0x8000u : 0u;
    uint b16 = packSnorm4x8(vec4(primary_octahedral_vec2(n), 0.0, 0.0)) & 0xFFFFu;

    // Channel-aligned DI_SURF: (face_oct16, meta|bump8, depth, owner)
    imageStore(out_inputs, pixel, uvec4(
        primary_octahedral(raw_face),
        mat_tag | (rough8 << 7u) | ts_bit | (b16 << 16u),
        floatBitsToUint(depth),
        owner));
    if (has_mat)
    {
        uint nx = primary_octahedral(n);
        uint f0_w = primary_pt_pack_u10_rgb(f0) | (foliage ? (1u << 30u) : 0u) | (1u << 31u);
        uint f90_w = primary_pt_pack_u10_rgb(f90) | (two_sided ? (1u << 30u) : 0u);
        imageStore(out_guides, pixel, uvec4(nx, f0_w, f90_w, motion_w));
    }

    bool has_em = any(greaterThan(emission, vec3(0.0)));
    imageStore(out_diffuse, pixel, vec4(diffuse, has_em ? 1.0 : 0.75));
    if (has_em)
        imageStore(out_emission, pixel, vec4(emission, 1.0));
}

vec3 primary_pixel_ray(vec2 px)
{
    vec2 low = vec2(primary_u.corners.xy);
    vec2 sz = max(vec2(primary_u.corners.zw) - low, vec2(1.0));
    vec2 screen = (px - low) * 2.0 / sz - 1.0;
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

uint primary_motion_word(vec3 p_curr, vec3 p_prev)
{
    if (primary_u.counts.y == 0u)
        return 0u;
    vec4 p4_c = vec4(p_curr, 1.0);
    vec4 p4_p = vec4(p_prev, 1.0);
    vec4 clip_c = vec4(
        dot(primary_u.world_to_clip[0], p4_c),
        dot(primary_u.world_to_clip[1], p4_c),
        dot(primary_u.world_to_clip[2], p4_c),
        dot(primary_u.world_to_clip[3], p4_c));
    vec4 clip_p = vec4(
        dot(primary_u.prev_world_to_clip[0], p4_p),
        dot(primary_u.prev_world_to_clip[1], p4_p),
        dot(primary_u.prev_world_to_clip[2], p4_p),
        dot(primary_u.prev_world_to_clip[3], p4_p));
    if (!(clip_c.w > 0.0 && clip_p.w > 0.0))
        return 0u;
    vec2 now = clip_c.xy / clip_c.w;
    vec2 before = clip_p.xy / clip_p.w;
    vec2 moved = (now - before) * primary_u.depth_motion.zw;
    vec2 sz = abs(moved);
    return max(sz.x, sz.y) <= 1.0 ? (packSnorm2x16(moved) ^ PRIMARY_GUIDES_MOTION_FLIP) : 0u;
}

void pt_eval_surface(ivec2 pixel, uint built_id, uint prim_id)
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

    uint owner = table.words[prev_at + SCENE_INSTANCE_PREV_OWNER];
    uint skinned = table.words[inst_at + SCENE_INSTANCE_SKINNED];
    uint prev_skinned = table.words[prev_at + SCENE_INSTANCE_PREV_SKINNED];
    mat4x3 to_world = primary_load_xform(inst_at + SCENE_INSTANCE_TRANSFORM);
    mat4x3 prev_to_world = primary_load_xform(prev_at + SCENE_INSTANCE_PREV_TRANSFORM);

    vec3 world_pos[3], prev_world_pos[3], local_pos[3];
    vec3 local_n[3], local_t[3];
    vec2 uv[3];
    float flip = 1.0;

    for (int c = 0; c < 3; c++)
    {
        uint idx = table.words[corners + uint(c)];
        uint attr_at = attributes + idx * 6u;
        uv[c] = vec2(uintBitsToFloat(table.words[attr_at + 0u]), uintBitsToFloat(table.words[attr_at + 1u]));
        if ((table.words[attr_at + 5u] & 1u) != 0u)
            flip = -1.0;

        vec3 lpos;
        if (skinned != 0u)
        {
            uint sk = (skinned - 1u) + idx * PRIMARY_SKINNED_WORDS;
            lpos = uintBitsToFloat(uvec3(hit_skinned.words[sk + 0u], hit_skinned.words[sk + 1u], hit_skinned.words[sk + 2u]));
            vec2 a = unpackHalf2x16(hit_skinned.words[sk + 3u]);
            vec2 b = unpackHalf2x16(hit_skinned.words[sk + 4u]);
            vec2 d = unpackHalf2x16(hit_skinned.words[sk + 5u]);
            local_n[c] = vec3(a, b.x);
            local_t[c] = vec3(b.y, d);
        }
        else
        {
            uint p_at = positions + idx * 3u;
            lpos = uintBitsToFloat(uvec3(table.words[p_at + 0u], table.words[p_at + 1u], table.words[p_at + 2u]));
            local_n[c] = primary_unfold(unpackSnorm2x16(table.words[attr_at + 2u]));
            local_t[c] = primary_unfold(unpackSnorm2x16(table.words[attr_at + 3u]));
        }
        local_pos[c] = lpos;
        world_pos[c] = to_world * vec4(lpos, 1.0);

        vec3 prev_lpos = lpos;
        if (prev_skinned != 0u)
        {
            uint psk = (prev_skinned - 1u) + idx * PRIMARY_SKINNED_WORDS;
            prev_lpos = uintBitsToFloat(uvec3(hit_skinned_prev.words[psk + 0u], hit_skinned_prev.words[psk + 1u],
                hit_skinned_prev.words[psk + 2u]));
        }
        prev_world_pos[c] = prev_to_world * vec4(prev_lpos, 1.0);
    }

    // Exact ray-triangle intersection + analytical Igehy/Schied ray differentials for +X and +Y pixels
    vec3 eye = primary_u.camera[0].xyz;
    vec3 ray_dir = primary_pixel_ray(vec2(pixel) + 0.5);
    vec3 ray_dx = primary_pixel_ray(vec2(pixel) + vec2(1.5, 0.5));
    vec3 ray_dy = primary_pixel_ray(vec2(pixel) + vec2(0.5, 1.5));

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
    }

    vec3 p_prev = w.x * prev_world_pos[0] + w.y * prev_world_pos[1] + w.z * prev_world_pos[2];

    // Interpolated surface frame (TBN) in world space + analytical screen-space normal differentials
    mat3 normal_to_world = mat3(to_world);
    vec3 n0 = dot(local_n[0], local_n[0]) > 1.0e-12 ? normalize(local_n[0]) : vec3(0.0, 0.0, 1.0);
    vec3 n1 = dot(local_n[1], local_n[1]) > 1.0e-12 ? normalize(local_n[1]) : vec3(0.0, 0.0, 1.0);
    vec3 n2 = dot(local_n[2], local_n[2]) > 1.0e-12 ? normalize(local_n[2]) : vec3(0.0, 0.0, 1.0);
    vec3 raw_n = normal_to_world * (w.x * n0 + w.y * n1 + w.z * n2);
    float raw_n2 = dot(raw_n, raw_n);
    vec3 geo_n;
    vec3 dgeo_dx = vec3(0.0), dgeo_dy = vec3(0.0);
    if (raw_n2 > 1.0e-24)
    {
        float inv_rn = inversesqrt(raw_n2);
        geo_n = raw_n * inv_rn;
        vec3 raw_dx = normal_to_world * (dw_dx.x * n0 + dw_dx.y * n1 + dw_dx.z * n2);
        vec3 raw_dy = normal_to_world * (dw_dy.x * n0 + dw_dy.y * n1 + dw_dy.z * n2);
        dgeo_dx = (raw_dx - geo_n * dot(geo_n, raw_dx)) * inv_rn;
        dgeo_dy = (raw_dy - geo_n * dot(geo_n, raw_dy)) * inv_rn;
    }
    else
    {
        geo_n = area > 1.0e-24 ? normalize(plane) : -ray_dir;
    }
    vec3 raw_t = normal_to_world * (w.x * local_t[0] + w.y * local_t[1] + w.z * local_t[2]);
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

    uint mat_rec = HIT_MATERIALS + (material << 4u);
    uint mat_flags = table.words[mat_rec + 2u];
    bool two_sided = (mat_flags & 2u) != 0u;

    uint ev_at = HIT_EVALS + material * 32u;
    uint ev_bits = table.words[ev_at + 1u];
    uint ev_class = ev_bits & 15u;
    bool pt_mode = (primary_u.counts.z & 1u) != 0u;
    bool pt_native = (primary_u.counts.z & 2u) != 0u;
    bool pt_playable = (primary_u.counts.z & 4u) != 0u;
    bool pt_rough_spec_fold = (primary_u.counts.z & 8u) != 0u;
    uint structure_mesh = primary_u.counts.w;
    bool is_bsp = (structure_mesh != 0u) ? (mesh == structure_mesh) : (kind == 0u && ev_class == EVAL_CLASS_ENVIRONMENT);

    // Build legacy inputs (EXACT match to material_draw.frag non-PT_NATIVE path)
    uint input_flags = (2u & 0xFFu) | PRIMARY_INPUT_PRESENT;
    if (is_bsp)
        input_flags |= PRIMARY_INPUT_LIGHTMAP | PRIMARY_INPUT_ALL_SHAPES;
    if (two_sided)
        input_flags |= PRIMARY_INPUT_CARDS;
    uint out_owner = is_bsp ? 0u : owner;
    uvec4 inputs = uvec4(
        primary_octahedral(geo_n),
        input_flags | (packHalf2x16(vec2(1.0, 0.0)) << 16u),
        floatBitsToUint(hit_t),
        out_owner);

    uint motion_w = primary_motion_word(p_curr, p_prev);
    uint index = material + 1u;
    vec3 view_axis = normalize(camera_axis(primary_u.camera[1].xyz, primary_u.camera[2].xyz, primary_u.camera[3].xyz));

    if (ev_class == EVAL_CLASS_ENVIRONMENT)
    {
        uint frame_at = primary_u.scene_at.z;
        Coords c = environment_coords(material, st, duv_dx, duv_dy, frame_at);
        Material m = material_environment_at(material, c, tbn, view_axis, frame_at);
        if (!m.known)
        {
            if (pt_native)
            {
                primary_pt_native_store(pixel, geo_n, geo_n, 1.0, vec3(0.0), vec3(0.0),
                    vec3(0.0), vec3(0.0), out_owner, 0u, two_sided, false, 0.0,
                    is_bsp ? 0u : motion_w, p_curr, eye, pt_playable, pt_rough_spec_fold);
            }
            else
            {
                imageStore(out_inputs, pixel, inputs);
                imageStore(out_guides, pixel, uvec4(primary_octahedral(geo_n), primary_octahedral(geo_n),
                    PRIMARY_GUIDES_ROUGHNESS_NONE << 16u, motion_w));
                imageStore(out_diffuse, pixel, vec4(0.0, 0.0, 0.0, 0.75));
                imageStore(out_specular, pixel, vec4(0.0));
                imageStore(out_emission, pixel, vec4(0.0, 0.0, 0.0, 1.0));
            }
            return;
        }
        if (material >= 4080u && material <= 4083u)
        {
            uint packed_tint = table.words[inst_at + SCENE_INSTANCE_CLUSTER];
            if (packed_tint != 0u && packed_tint != 0xFFFFFFFFu)
            {
                vec4 tint = unpackUnorm4x8(packed_tint);
                m.diffuse *= (tint.rgb * 2.0);
            }
        }
        vec3 env_shaded = m.normal;
        float env_toksvig_a2 = 0.0;
        float env_bump_var = 0.0;
        PrimaryPtMat pm;
        bool is_terrain_pbr = false;
        bool is_cliff_pbr = false;
        if (pt_native)
        {
            pm = primary_pt_load_mat(material);
            uint sc_fam = (pm.flags >> PT_MAT_SCENERY_FAMILY_SHIFT) & PT_MAT_SCENERY_FAMILY_MASK;
            is_terrain_pbr = (sc_fam == PT_MAT_SCENERY_FAMILY_TERRAIN) && (geo_n.z > 0.45);
            is_cliff_pbr = (sc_fam == PT_MAT_SCENERY_FAMILY_CLIFF);
        }
        if (pt_mode)
        {
            // Preserve authored internal lamp texture & self-illumination pattern (material_draw.frag:1188-1210)
            vec3 rad = uintBitsToFloat(uvec3(table.words[ev_at + 28u], table.words[ev_at + 29u], table.words[ev_at + 30u]));
            if (any(greaterThan(rad, vec3(0.0))))
            {
                uint frame = frame_at + material * 8u;
                float tex_g = clamp(dot(m.texture_result, vec3(0.2126, 0.7152, 0.0722)), 0.0, 1.0);
                float si_peak = max(m.illumination.r, max(m.illumination.g, m.illumination.b));
                bool has_si = (ev_bits & EVAL_SELF_ILLUMINATION) != 0u &&
                    any(greaterThan(
                        eval_color(table.words[frame + 3u]).rgb +
                        eval_color(table.words[frame + 4u]).rgb +
                        eval_color(table.words[ev_at + 20u]).rgb +
                        eval_color(table.words[ev_at + 21u]).rgb, vec3(1.0e-3)));
                float pat = has_si
                    ? pow(clamp(si_peak * mix(0.25, 1.18, tex_g), 0.0, 1.25), 1.45)
                    : mix(0.10, 1.18, pow(tex_g, 1.35));
                vec3 tex_tint = tex_g > 1.0e-3
                    ? mix(vec3(1.0), clamp(m.texture_result / tex_g, 0.55, 1.35), 0.35)
                    : vec3(1.0);
                m.emission = max(rad, vec3(0.0)) * pat * tex_tint;
            }
            if (!is_terrain_pbr)
            {
                // Nyquist-filtered close-range micro-rock detail on matte stretched BSP surfaces
                env_apply_micro_rock(ev_bits, ev_at, table.words[ev_at + 2u], p_curr, eye, geo_n,
                    dpx, dpy, c.dx[COORD_BASE], c.dy[COORD_BASE], m.roughness, env_shaded, m.diffuse);

                // Screen-space normal variance (Kaplanyan-Hill) from geometric curvature + neighbor bump taps,
                // matching lt/material_draw.frag's pt_toksvig_add_a2 / pt_toksvig_word.
                vec3 dnx = dgeo_dx;
                vec3 dny = dgeo_dy;
                if ((ev_bits & (EVAL_DYNAMIC_MIRROR | EVAL_BUMP_IS_SPECULAR_MASK)) == 0u)
                {
                    uint bump_slot = table.words[ev_at + 6u];
                    vec2 bst = c.st[COORD_BUMP], bdx = c.dx[COORD_BUMP], bdy = c.dy[COORD_BUMP];
                    if (dot(bdx, bdx) + dot(bdy, bdy) > 0.0)
                    {
                        vec4 bx_t = eval_texel(bump_slot, bst + bdx, bdx, bdy, false);
                        vec4 by_t = eval_texel(bump_slot, bst + bdy, bdx, bdy, false);
                        vec3 bx_v = tbn * (2.0 * bx_t.rgb - 1.0);
                        vec3 by_v = tbn * (2.0 * by_t.rgb - 1.0);
                        vec3 nx = dot(bx_v, bx_v) > 1.0e-8 ? normalize(bx_v) : geo_n;
                        vec3 ny = dot(by_v, by_v) > 1.0e-8 ? normalize(by_v) : geo_n;
                        dnx += (nx - m.normal);
                        dny += (ny - m.normal);
                    }
                    bool need_bvar = pt_native
                        ? (pm.curated_r >= 0.0)
                        : ((ev_bits & EVAL_REFLECTION) == 0u && !(uintBitsToFloat(table.words[ev_at + 24u]) > 0.0));
                    if (need_bvar)
                    {
                        vec4 bc_t = eval_texel(bump_slot, bst, bdx, bdy, false);
                        env_bump_var = bump_variance(bc_t);
                    }
                }
                float dx2 = dot(dnx, dnx);
                float dy2 = dot(dny, dny);
                env_toksvig_a2 = (!isnan(dx2) && !isnan(dy2) && !isinf(dx2) && !isinf(dy2))
                    ? clamp(0.25 * (dx2 + dy2), 0.0, 0.24) : 0.0;
                if (!pt_native)
                {
                    float add_a2 = env_toksvig_a2 + 2.0 * env_bump_var;
                    inputs.y = input_flags | primary_toksvig_word(add_a2);
                }
            }
        }

        if (pt_native)
        {
            if (is_terrain_pbr)
            {
                int terr_biome = int((pm.flags >> PT_MAT_SCENERY_PROFILE_SHIFT) & PT_MAT_SCENERY_PROFILE_MASK);
                float px = max(length(dpx), length(dpy));
                vec4 base_s0 = eval_texel(table.words[ev_at + 2u], c.st[COORD_BASE], c.dx[COORD_BASE], c.dy[COORD_BASE], false);
                float blend_a = (ev_bits & 48u) != 0u ? base_s0.a : 1.0;
                vec3 terr_src = max(m.diffuse, vec3(0.0));
                if ((ev_bits & 48u) != 0u)
                    terr_src = mix(terr_src, pow(clamp(base_s0.rgb, 0.0, 1.0), vec3(2.2)), terr_biome == 1 ? 0.78 : 0.45);
                vec3 terr_diff, terr_n, terr_f0, terr_f90;
                float terr_rough;
                terrain_pbr_eval(2, terr_biome, p_curr, geo_n, geo_n, eye,
                    terr_src, blend_a, px,
                    terr_diff, terr_n, terr_rough, terr_f0, terr_f90);
                uint gz_key = (index != 0u && index < PRIMARY_GUIDES_MATERIAL_AUTHORED)
                    ? (PRIMARY_GUIDES_MATERIAL_MARK | index) : 0u;
                primary_pt_native_store(pixel, geo_n, terr_n, terr_rough, terr_f0, terr_f90,
                    terr_diff, m.emission, out_owner, gz_key, two_sided, false, 0.0,
                    is_bsp ? 0u : motion_w, p_curr, eye, pt_playable, pt_rough_spec_fold);
                return;
            }
            if (is_cliff_pbr)
            {
                int cliff_prof = int((pm.flags >> PT_MAT_SCENERY_PROFILE_SHIFT) & PT_MAT_SCENERY_PROFILE_MASK);
                float px = max(length(dpx), length(dpy));
                vec3 cliff_diff, cliff_n, cliff_f0, cliff_f90;
                float cliff_rough;
                cliff_pbr_eval(2, cliff_prof, p_curr, geo_n, env_shaded, eye,
                    max(m.diffuse, vec3(0.0)), px,
                    cliff_diff, cliff_n, cliff_rough, cliff_f0, cliff_f90);
                uint gz_key = (index != 0u && index < PRIMARY_GUIDES_MATERIAL_AUTHORED)
                    ? (PRIMARY_GUIDES_MATERIAL_MARK | index) : 0u;
                primary_pt_native_store(pixel, geo_n, cliff_n, cliff_rough, cliff_f0, cliff_f90,
                    cliff_diff, m.emission, out_owner, gz_key, two_sided, false, 0.0,
                    is_bsp ? 0u : motion_w, p_curr, eye, pt_playable, pt_rough_spec_fold);
                return;
            }
            float pt_env_rough_raw = float(primary_share_byte(m.roughness)) * (1.0 / 255.0);
            vec3 f0 = clamp(m.specular, 0.0, 1.0);
            vec3 env_mask = clamp(m.environment_mask, 0.0, 1.0);
            bool has_f0 = any(greaterThan(f0, vec3(0.0)));
            vec3 f90 = has_f0 ? env_mask : vec3(0.0);
            float final_r = pt_env_rough_raw;
            if (pm.mat_set != 0u || pm.curated_r >= 0.0 || pm.curated_refl >= 0.0 || pm.has_spec_tint)
            {
                primary_pt_apply_reflectance(pm.curated_refl, f0, f90, env_mask, -1.0, f0, f90);
                if (pm.curated_r >= 0.0)
                {
                    float cr = clamp(pm.curated_r, 0.0, 1.0);
                    final_r = roughness_of(cr * cr, env_bump_var);
                }
                else
                {
                    final_r = pt_env_rough_raw;
                }
                if (pm.has_spec_tint)
                {
                    float m_f0 = max(max(f0.r, max(f0.g, f0.b)), max(pm.curated_refl, 0.90));
                    f0 = clamp(pm.spec_tint * m_f0, vec3(0.0), vec3(1.0));
                    f90 = mix(vec3(1.0), pm.spec_tint, 0.30);
                }
            }
            else if (!has_f0)
            {
                f0 = vec3(0.0);
                f90 = vec3(0.0);
            }
            uint gz_key = (index != 0u && index < PRIMARY_GUIDES_MATERIAL_AUTHORED)
                ? (PRIMARY_GUIDES_MATERIAL_MARK | index) : 0u;
            bool is_clutter_foliage = (material == 4082u);
            primary_pt_native_store(pixel, geo_n, normalize(env_shaded), final_r, f0, f90,
                m.diffuse, m.emission, out_owner, gz_key, two_sided, is_clutter_foliage, env_toksvig_a2,
                is_bsp ? 0u : motion_w, p_curr, eye, pt_playable, pt_rough_spec_fold);
            return;
        }

        uint mat_z = primary_share_byte(m.roughness) << 16u;
        uvec4 guides = uvec4(primary_octahedral(normalize(env_shaded)), primary_octahedral(geo_n), mat_z, motion_w);
        if (pt_mode && index != 0u && index < PRIMARY_GUIDES_MATERIAL_AUTHORED)
        {
            uvec3 q = uvec3(round(sqrt(clamp(m.environment_mask, 0.0, 1.0)) * 1023.0));
            guides.y = q.r | (q.g << 10u) | (q.b << 20u) | (1u << 30u);
            if (any(greaterThan(m.specular, vec3(0.0))))
                guides.y |= 1u << 31u;
            float peak = max(m.specular.r, max(m.specular.g, m.specular.b));
            guides.z = (guides.z & 0x00ff4000u) | PRIMARY_GUIDES_MATERIAL_MARK | index |
                (primary_share_byte(sqrt(clamp(peak, 0.0, 1.0))) << 24u);
        }

        imageStore(out_inputs, pixel, inputs);
        imageStore(out_guides, pixel, guides);
        imageStore(out_diffuse, pixel, vec4(m.diffuse, any(greaterThan(m.emission, vec3(0.0))) ? 1.0 : 0.75));
        imageStore(out_specular, pixel, vec4(m.specular, m.mask));
        imageStore(out_emission, pixel, vec4(m.emission, 1.0));
        return;
    }

    if (ev_class == EVAL_CLASS_MODEL)
    {
        vec4 relief_params = (material < 4096u) ? relief_buf.entries[material] : vec4(0.0);
        ModelReliefResult mr = model_eval_relief(material, ev_at, ev_bits, relief_params,
            st, duv_dx, duv_dy, dpx, dpy, p_curr, eye, geo_n, tbn, pt_mode);

        vec3 si, cc;
        instance_colours(primary_u.scene_at.w, built_id, material, si, cc);
        float f_view = reg(dot(geo_n, -ray_dir));
        vec4 perpendicular = vec4(eval_color(table.words[ev_at + 22u]).rgb, uintBitsToFloat(table.words[ev_at + 24u]));
        vec4 parallel = vec4(eval_color(table.words[ev_at + 23u]).rgb, uintBitsToFloat(table.words[ev_at + 25u]));
        vec4 v1 = clamp(mix(parallel, perpendicular, f_view), 0.0, 1.0);

        vec4 classic, fogged;
        Material m = material_model_at(ev_at, ev_bits, mr.b0, mr.b1, mr.b2, vec4(0.0), vec4(0.0), v1, si, cc,
            vec3(0.0), vec3(0.0), vec4(0.0, 0.0, 0.0, 1.0), vec4(0.0), classic, fogged);
        vec3 raw_model_diffuse = m.diffuse;
        if (pt_mode && mr.has_orm)
            material_pt_apply_orm(mr.orm_tex, m);
        float spec_mask = m.mask;
        if (mr.has_relief)
        {
            float mirror_keep = smoothstep(0.84, 0.96, mr.b2.r);
            float cav = mix(mr.cavity, 1.0, mirror_keep);
            m.diffuse *= cav;
            m.specular *= mix(1.0, cav, 0.65);
            m.grazing *= mix(1.0, cav, 0.65);
            float d_luma = dot(max(mr.b1.rgb, vec3(0.0)), vec3(0.2126, 0.7152, 0.0722));
            float detail_mod = mix(clamp(0.84 + 0.32 * d_luma, 0.72, 1.16), 1.0, mirror_keep);
            spec_mask *= mix(1.0, cav, 0.70) * detail_mod;
            if (mr.pom_depth >= 0.015)
            {
                m.specular = max(m.specular, vec3(0.028 * mr.cavity));
                m.grazing = max(m.grazing, vec3(0.35 * mr.cavity));
            }
        }
        if (pt_mode && mr.has_orm)
        {
            spec_mask = clamp(max(spec_mask, clamp(mr.orm_tex.b * 2.0, 0.0, 1.0)) *
                mix(1.0, clamp(mr.orm_tex.r, 0.0, 1.0), 0.50), 0.0, 1.0);
        }

        float model_toksvig_a2 = 0.0;
        if (pt_mode)
        {
            // Screen-space normal variance (Kaplanyan-Hill) from curved model vertex normals + normal map taps.
            vec3 dnx = dgeo_dx;
            vec3 dny = dgeo_dy;
            if (mr.has_normal)
            {
                uint normal_slot = table.words[mat_rec + 12u];
                vec2 base_scale = vec2(uintBitsToFloat(table.words[ev_at + 10u]),
                    uintBitsToFloat(table.words[ev_at + 11u]));
                vec2 uv0 = st * base_scale;
                vec2 dux0 = duv_dx * base_scale, duy0 = duv_dy * base_scale;
                if (dot(dux0, dux0) + dot(duy0, duy0) > 0.0)
                {
                    vec3 nc = (eval_texel(normal_slot, uv0, dux0, duy0, false).rgb * 255.0 - vec3(128.0)) / vec3(127.0);
                    vec3 nx_t = (eval_texel(normal_slot, uv0 + dux0, dux0, duy0, false).rgb * 255.0 - vec3(128.0)) / vec3(127.0);
                    vec3 ny_t = (eval_texel(normal_slot, uv0 + duy0, dux0, duy0, false).rgb * 255.0 - vec3(128.0)) / vec3(127.0);
                    vec3 vc = tbn[0] * nc.x - tbn[1] * nc.y + tbn[2] * max(nc.z, 0.001);
                    vec3 vx = tbn[0] * nx_t.x - tbn[1] * nx_t.y + tbn[2] * max(nx_t.z, 0.001);
                    vec3 vy = tbn[0] * ny_t.x - tbn[1] * ny_t.y + tbn[2] * max(ny_t.z, 0.001);
                    vec3 n_c = dot(vc, vc) > 1.0e-8 ? normalize(vc) : geo_n;
                    vec3 n_x = dot(vx, vx) > 1.0e-8 ? normalize(vx) : geo_n;
                    vec3 n_y = dot(vy, vy) > 1.0e-8 ? normalize(vy) : geo_n;
                    dnx += (n_x - n_c);
                    dny += (n_y - n_c);
                }
            }
            float dx2 = dot(dnx, dnx);
            float dy2 = dot(dny, dny);
            model_toksvig_a2 = (!isnan(dx2) && !isnan(dy2) && !isinf(dx2) && !isinf(dy2))
                ? clamp(0.25 * (dx2 + dy2), 0.0, 0.24) : 0.0;
            if (!pt_native)
                inputs.y = input_flags | primary_toksvig_word(model_toksvig_a2);
        }

        if (pt_native)
        {
            PrimaryPtMat pm = primary_pt_load_mat(material);
            bool pt_mdl_has_key = (index != 0u && index < PRIMARY_GUIDES_MATERIAL_AUTHORED);
            bool pt_mdl_authored = mr.has_orm;
            uint pt_mdl_gz_key = pt_mdl_has_key
                ? (PRIMARY_GUIDES_MATERIAL_MARK | index | (pt_mdl_authored ? PRIMARY_GUIDES_MATERIAL_AUTHORED : 0u))
                : 0u;
            uint sc_fam = (pm.flags >> PT_MAT_SCENERY_FAMILY_SHIFT) & PT_MAT_SCENERY_FAMILY_MASK;
            if (sc_fam == PT_MAT_SCENERY_FAMILY_ROCK)
            {
                int sc_prof = int((pm.flags >> PT_MAT_SCENERY_PROFILE_SHIFT) & PT_MAT_SCENERY_PROFILE_MASK);
                float px = max(length(dpx), length(dpy));
                vec3 rock_diff, rock_n, rock_f0, rock_f90;
                float rock_r;
                scenery_rock_eval(2, p_curr, geo_n, eye, max(m.diffuse, vec3(0.0)), px, 1.0e6, sc_prof,
                    rock_diff, rock_n, rock_r, rock_f0, rock_f90);
                primary_pt_native_store(pixel, geo_n, rock_n, rock_r, rock_f0, rock_f90,
                    rock_diff, m.emission, out_owner, pt_mdl_gz_key, two_sided, false,
                    0.0, motion_w, p_curr, eye, pt_playable, pt_rough_spec_fold);
                return;
            }
            if (sc_fam == PT_MAT_SCENERY_FAMILY_FRAG_GRENADE)
            {
                int sc_prof = int((pm.flags >> PT_MAT_SCENERY_PROFILE_SHIFT) & PT_MAT_SCENERY_PROFILE_MASK);
                float bu = uintBitsToFloat(table.words[ev_at + 10u]);
                float bv = uintBitsToFloat(table.words[ev_at + 11u]);
                vec2 base_scale = vec2(abs(bu) > 1.0e-4 ? bu : 1.0, abs(bv) > 1.0e-4 ? bv : 1.0);
                vec2 uv0 = st * base_scale;
                vec2 dux0 = duv_dx * base_scale;
                vec2 duy0 = duv_dy * base_scale;
                vec3 grad_u, grad_v;
                fpw_frag_tangent_grads(geo_n, dpx, dpy, dux0, duy0, grad_u, grad_v);
                float curv_studio = fpw_frag_curv_studio(dpx, dpy, dgeo_dx, dgeo_dy);
                float fg_wear = mr.has_orm ? mr.orm_tex.b : 0.0;
                vec3 fg_diff, fg_n, fg_f0, fg_f90;
                float fg_r;
                fpw_apply_frag_grenade(sc_prof, uv0, max(raw_model_diffuse, vec3(0.0)), fg_wear,
                    geo_n, grad_u, grad_v, curv_studio,
                    fg_diff, fg_n, fg_r, fg_f0, fg_f90);
                primary_pt_native_store(pixel, geo_n, fg_n, fg_r, fg_f0, fg_f90,
                    fg_diff, m.emission, out_owner, pt_mdl_gz_key, two_sided, false,
                    model_toksvig_a2, motion_w, p_curr, eye, pt_playable, pt_rough_spec_fold);
                return;
            }
            if (sc_fam == PT_MAT_SCENERY_FAMILY_FLORA_BARK)
            {
                int sc_prof = int((pm.flags >> PT_MAT_SCENERY_PROFILE_SHIFT) & PT_MAT_SCENERY_PROFILE_MASK);
                float px = max(length(dpx), length(dpy));
                vec3 fl_diff, fl_n, fl_f0, fl_f90;
                float fl_r;
                flora_bark_eval(2, sc_prof, p_curr, geo_n, geo_n, eye, max(m.diffuse, vec3(0.0)), px,
                    fl_diff, fl_n, fl_r, fl_f0, fl_f90);
                primary_pt_native_store(pixel, geo_n, fl_n, fl_r, fl_f0, fl_f90,
                    fl_diff, m.emission, out_owner, pt_mdl_gz_key, two_sided, false,
                    0.0, motion_w, p_curr, eye, pt_playable, pt_rough_spec_fold);
                return;
            }
            if (sc_fam == PT_MAT_SCENERY_FAMILY_FLORA_LEAF)
            {
                int sc_prof = int((pm.flags >> PT_MAT_SCENERY_PROFILE_SHIFT) & PT_MAT_SCENERY_PROFILE_MASK);
                float px = max(length(dpx), length(dpy));
                vec3 fl_diff, fl_n, fl_f0, fl_f90;
                float fl_r, fl_tr;
                flora_leaf_eval(2, sc_prof, p_curr, geo_n, geo_n, eye, max(m.diffuse, vec3(0.0)), px,
                    fl_diff, fl_n, fl_r, fl_f0, fl_f90, fl_tr);
                primary_pt_native_store(pixel, geo_n, fl_n, fl_r, fl_f0, fl_f90,
                    fl_diff, m.emission, out_owner, pt_mdl_gz_key, two_sided, fl_tr > 0.05,
                    0.0, motion_w, p_curr, eye, pt_playable, pt_rough_spec_fold);
                return;
            }
            if (sc_fam == PT_MAT_SCENERY_FAMILY_FP_LAUNCHER)
            {
                int sc_prof = int((pm.flags >> PT_MAT_SCENERY_PROFILE_SHIFT) & PT_MAT_SCENERY_PROFILE_MASK);
                float bu = uintBitsToFloat(table.words[ev_at + 10u]);
                float bv = uintBitsToFloat(table.words[ev_at + 11u]);
                vec2 base_scale = vec2(abs(bu) > 1.0e-4 ? bu : 1.0, abs(bv) > 1.0e-4 ? bv : 1.0);
                vec2 uv0 = st * base_scale;
                vec2 dux0 = duv_dx * base_scale;
                vec2 duy0 = duv_dy * base_scale;
                vec3 grad_u, grad_v;
                fpl_tangent_grads(geo_n, dpx, dpy, dux0, duy0, grad_u, grad_v);
                float rl_ao = mr.has_orm ? mr.orm_tex.r : 1.0;
                vec3 rl_diff, rl_em, rl_n, rl_f0, rl_f90;
                float rl_r;
                fpl_apply_launcher(sc_prof, uv0, dux0, duy0, mr.b0.rgb, rl_ao, m.emission,
                    geo_n, grad_u, grad_v, 1,
                    rl_diff, rl_em, rl_n, rl_r, rl_f0, rl_f90);
                primary_pt_native_store(pixel, geo_n, rl_n, rl_r, rl_f0, rl_f90,
                    rl_diff, rl_em, out_owner, pt_mdl_gz_key, two_sided, false,
                    model_toksvig_a2, motion_w, p_curr, eye, pt_playable, pt_rough_spec_fold);
                return;
            }
            if (sc_fam == PT_MAT_SCENERY_FAMILY_WARTHOG)
            {
                int sc_prof = int((pm.flags >> PT_MAT_SCENERY_PROFILE_SHIFT) & PT_MAT_SCENERY_PROFILE_MASK);
                float bu = uintBitsToFloat(table.words[ev_at + 10u]);
                float bv = uintBitsToFloat(table.words[ev_at + 11u]);
                vec2 base_scale = vec2(abs(bu) > 1.0e-4 ? bu : 1.0, abs(bv) > 1.0e-4 ? bv : 1.0);
                vec2 uv0 = st * base_scale;
                float px = max(length(dpx), length(dpy));
                vec3 p_local = w.x * local_pos[0] + w.y * local_pos[1] + w.z * local_pos[2];
                vec3 p_bind = p_local + vec3(0.0, 0.0, 0.42);
                vec3 wh_diff, wh_em, wh_n, wh_f0, wh_f90;
                float wh_r;
                warthog_pbr_eval_ex(sc_prof, p_bind, true, normal_to_world, uv0,
                    geo_n, normalize(mr.shaded), tbn[0], tbn[1],
                    max(raw_model_diffuse, vec3(0.0)), float(primary_share_byte(mr.roughness)) * (1.0 / 255.0),
                    m.specular, m.grazing, m.emission, mr.b2.r, mr.b2.b, px,
                    wh_diff, wh_n, wh_r, wh_f0, wh_f90, wh_em);
                primary_pt_native_store(pixel, geo_n, wh_n, wh_r, wh_f0, wh_f90,
                    wh_diff, wh_em, out_owner, pt_mdl_gz_key, two_sided, false,
                    model_toksvig_a2, motion_w, p_curr, eye, pt_playable, pt_rough_spec_fold);
                return;
            }
            if (sc_fam == PT_MAT_SCENERY_FAMILY_PELICAN)
            {
                int sc_prof = int((pm.flags >> PT_MAT_SCENERY_PROFILE_SHIFT) & PT_MAT_SCENERY_PROFILE_MASK);
                float bu = uintBitsToFloat(table.words[ev_at + 10u]);
                float bv = uintBitsToFloat(table.words[ev_at + 11u]);
                vec2 base_scale = vec2(abs(bu) > 1.0e-4 ? bu : 1.0, abs(bv) > 1.0e-4 ? bv : 1.0);
                vec2 uv0 = st * base_scale;
                vec2 fw_uv0 = abs(duv_dx * base_scale) + abs(duv_dy * base_scale);
                mat3 pel_l2w = mat3(to_world);
                mat3 pel_w2l = inverse(pel_l2w);
                vec3 pel_lp = pel_w2l * (p_curr - to_world[3]);
                vec3 pel_ln = normalize(pel_w2l * geo_n);
                float pel_ao = mr.has_orm ? mr.orm_tex.r : 1.0;
                vec3 pel_diff, pel_em, pel_n, pel_f0, pel_f90;
                float pel_r;
                pelican_pbr_eval(sc_prof, true, pel_lp, pel_ln, pel_l2w,
                    geo_n, tbn[0], tbn[1], uv0, fw_uv0,
                    max(length(dpx), length(dpy)), max(raw_model_diffuse, vec3(0.0)),
                    mr.b2.rgb, pel_ao, m.emission, 2,
                    pel_diff, pel_em, pel_n, pel_r, pel_f0, pel_f90);
                primary_pt_native_store(pixel, geo_n, pel_n, pel_r, pel_f0, pel_f90,
                    pel_diff, pel_em, out_owner, pt_mdl_gz_key, two_sided, false,
                    model_toksvig_a2, motion_w, p_curr, eye, pt_playable, pt_rough_spec_fold);
                return;
            }
            if (sc_fam == PT_MAT_SCENERY_FAMILY_SCORPION)
            {
                int sc_prof = int((pm.flags >> PT_MAT_SCENERY_PROFILE_SHIFT) & PT_MAT_SCENERY_PROFILE_MASK);
                float bu = uintBitsToFloat(table.words[ev_at + 10u]);
                float bv = uintBitsToFloat(table.words[ev_at + 11u]);
                vec2 base_scale = vec2(abs(bu) > 1.0e-4 ? bu : 1.0, abs(bv) > 1.0e-4 ? bv : 1.0);
                vec2 uv0 = st * base_scale;
                vec2 dux0 = duv_dx * base_scale;
                vec2 duy0 = duv_dy * base_scale;
                vec3 p_obj = w.x * local_pos[0] + w.y * local_pos[1] + w.z * local_pos[2];
                vec3 ng_raw = cross(local_pos[1] - local_pos[0], local_pos[2] - local_pos[0]);
                vec3 ng_obj = dot(ng_raw, ng_raw) > 1.0e-18 ? normalize(ng_raw) : vec3(0.0, 0.0, 1.0);
                vec3 flat_w = area > 1.0e-24 ? normalize(plane) : geo_n;
                if (dot(flat_w, geo_n) < 0.0) { flat_w = -flat_w; ng_obj = -ng_obj; }
                vec3 sc_T, sc_B;
                scorpion_tangent_basis(geo_n, dpx, dpy, dux0, duy0, sc_T, sc_B);
                float sc_bevel = scorpion_edge_bevel(dpx, dpy, dgeo_dx, dgeo_dy, geo_n, flat_w);
                vec3 sc_diff, sc_em, sc_n, sc_f0, sc_f90;
                float sc_r;
                scorpion_pbr_eval(2, sc_prof, true, p_obj, ng_obj, mat3(to_world),
                    geo_n, sc_T, sc_B, uv0, mr.b0.rgb, mr.b2.rgb, m.emission, sc_bevel,
                    sc_diff, sc_em, sc_n, sc_r, sc_f0, sc_f90);
                primary_pt_native_store(pixel, geo_n, sc_n, sc_r, sc_f0, sc_f90,
                    sc_diff, sc_em, out_owner, pt_mdl_gz_key, two_sided, false,
                    model_toksvig_a2, motion_w, p_curr, eye, pt_playable, pt_rough_spec_fold);
                return;
            }
            if (sc_fam == PT_MAT_SCENERY_FAMILY_JACKAL)
            {
                int sc_prof = int((pm.flags >> PT_MAT_SCENERY_PROFILE_SHIFT) & PT_MAT_SCENERY_PROFILE_MASK);
                float bu = uintBitsToFloat(table.words[ev_at + 10u]);
                float bv = uintBitsToFloat(table.words[ev_at + 11u]);
                vec2 base_scale = vec2(abs(bu) > 1.0e-4 ? bu : 1.0, abs(bv) > 1.0e-4 ? bv : 1.0);
                vec2 uv0 = st * base_scale;
                vec2 dux0 = duv_dx * base_scale;
                vec2 duy0 = duv_dy * base_scale;
                vec3 grad_u, grad_v;
                jackal_tangent_grads(geo_n, dpx, dpy, dux0, duy0, grad_u, grad_v);
                vec3 jk_diff, jk_em, jk_n, jk_f0, jk_f90;
                float jk_r;
                jackal_pbr_eval(sc_prof, 2, uv0, dux0, duy0, mr.b0.rgb, mr.b2.rgb, m.emission,
                    geo_n, normalize(mr.shaded), grad_u, grad_v,
                    jk_diff, jk_em, jk_n, jk_r, jk_f0, jk_f90);
                primary_pt_native_store(pixel, geo_n, jk_n, jk_r, jk_f0, jk_f90,
                    jk_diff, jk_em, out_owner, pt_mdl_gz_key, two_sided, false,
                    model_toksvig_a2, motion_w, p_curr, eye, pt_playable, pt_rough_spec_fold);
                return;
            }
            if (sc_fam == PT_MAT_SCENERY_FAMILY_COV_SCENERY)
            {
                int sc_prof = int((pm.flags >> PT_MAT_SCENERY_PROFILE_SHIFT) & PT_MAT_SCENERY_PROFILE_MASK);
                float bu = uintBitsToFloat(table.words[ev_at + 10u]);
                float bv = uintBitsToFloat(table.words[ev_at + 11u]);
                vec2 base_scale = vec2(abs(bu) > 1.0e-4 ? bu : 1.0, abs(bv) > 1.0e-4 ? bv : 1.0);
                vec2 uv0 = st * base_scale;
                vec2 dux0 = duv_dx * base_scale;
                vec2 duy0 = duv_dy * base_scale;
                if (sc_prof >= GHOST_PROFILE_BASE)
                {
                    vec3 gh_T, gh_B;
                    ghost_tangent_basis(geo_n, dpx, dpy, dux0, duy0, gh_T, gh_B);
                    vec3 gh_V = normalize(eye - p_curr);
                    vec3 gh_diff, gh_em, gh_n, gh_f0, gh_f90;
                    float gh_r;
                    ghost_pbr_eval(2, sc_prof, uv0, dux0, duy0, mr.b0.rgb, mr.b2.rgb, m.emission,
                        geo_n, normalize(mr.shaded), gh_V, gh_T, gh_B,
                        gh_diff, gh_em, gh_n, gh_r, gh_f0, gh_f90);
                    primary_pt_native_store(pixel, geo_n, gh_n, gh_r, gh_f0, gh_f90,
                        gh_diff, gh_em, out_owner, pt_mdl_gz_key, two_sided, false,
                        model_toksvig_a2, motion_w, p_curr, eye, pt_playable, pt_rough_spec_fold);
                    return;
                }
                float px = max(length(dpx), length(dpy));
                vec3 grad_u, grad_v;
                cov_tangent_grads(geo_n, dpx, dpy, dux0, duy0, grad_u, grad_v);
                vec3 obj_p = cov_world_to_local(to_world, p_curr);
                vec3 cov_diff, cov_em, cov_n, cov_f0, cov_f90;
                float cov_r;
                cov_scenery_pbr_eval(2, sc_prof, p_curr, obj_p, true,
                    uv0, dux0, duy0, max(raw_model_diffuse, vec3(0.0)), m.emission,
                    geo_n, geo_n, eye, grad_u, grad_v, px,
                    cov_diff, cov_em, cov_n, cov_r, cov_f0, cov_f90);
                primary_pt_native_store(pixel, geo_n, cov_n, cov_r, cov_f0, cov_f90,
                    cov_diff, cov_em, out_owner, pt_mdl_gz_key, two_sided, false,
                    model_toksvig_a2, motion_w, p_curr, eye, pt_playable, pt_rough_spec_fold);
                return;
            }
            float pt_mdl_rough_raw = float(primary_share_byte(mr.roughness)) * (1.0 / 255.0);

            float smask = clamp(spec_mask, 0.0, 1.0);
            vec3 f0, f90;
            primary_pt_apply_reflectance(pm.curated_refl, m.specular,
                pt_mdl_has_key ? m.grazing : primary_pt_default_grazing(m.specular),
                vec3(-1.0), pt_mdl_has_key ? smask : -1.0, f0, f90);

            float cube_r = pm.cube_r;
            bool has_refl = pm.valid
                ? ((pm.flags & PT_MAT_FLAG_HAS_REFL) != 0u)
                : (max(uintBitsToFloat(table.words[ev_at + 24u]), uintBitsToFloat(table.words[ev_at + 25u])) > 0.0);

            float final_r = pt_mdl_rough_raw;
            if (pt_mdl_authored && pt_mdl_has_key)
            {
                float base_r = cube_r > 0.0 ? clamp(cube_r * 0.50, 0.06, 0.24) : 0.12;
                float r_orm = min(final_r * 2.0, 1.0);
                final_r = clamp(sqrt(base_r * base_r + r_orm * r_orm * 0.55), 0.06, 0.95);
                if (pm.curated_r >= 0.0)
                    final_r = clamp(pm.curated_r + (final_r - 0.42) * 0.45, max(pm.curated_r * 0.72, 0.06), 0.95);
            }
            else if (final_r > 0.002 && final_r < 0.998)
            {
                if (pm.curated_r >= 0.0)
                {
                    if (has_refl)
                    {
                        float delta = final_r - 0.28;
                        float scale = mix(1.0, 0.45, smoothstep(0.45, 0.80, pm.curated_r));
                        float satin_r = clamp(pm.curated_r + delta * scale, max(pm.curated_r * 0.78, 0.08), 0.92);
                        float mirror_w = smoothstep(0.22, 0.10, final_r);
                        final_r = mix(satin_r, clamp(final_r, 0.04, satin_r), mirror_w);
                    }
                    else
                        final_r = clamp(pm.curated_r + (final_r - 0.76), max(pm.curated_r * 0.82, 0.08), 0.96);
                }
            }
            else
            {
                if (final_r == 0.0 && cube_r > 0.0)
                    final_r = cube_r;
                final_r = clamp(pm.curated_r >= 0.0 ? pm.curated_r : final_r, 0.0, 1.0);
            }

            if (pm.cube_tint.a > 0.0)
            {
                vec3 refl = max(f0, f90);
                float r_mx = max(refl.r, max(refl.g, refl.b));
                float r_mn = min(refl.r, min(refl.g, refl.b));
                float existing_sat = r_mx > 1.0e-4 ? (r_mx - r_mn) / r_mx : 0.0;
                float tint_w = pm.cube_tint.a * (1.0 - smoothstep(0.15, 0.45, existing_sat));
                f0 *= mix(vec3(1.0), pm.cube_tint.rgb, tint_w * 0.65);
                f90 *= mix(vec3(1.0), pm.cube_tint.rgb, tint_w * 0.50);
            }

            if (pm.has_spec_tint)
            {
                float m_f0 = max(max(f0.r, max(f0.g, f0.b)), max(pm.curated_refl, 0.90));
                f0 = clamp(pm.spec_tint * m_f0, vec3(0.0), vec3(1.0));
                f90 = mix(vec3(1.0), pm.spec_tint, 0.30);
            }

            if (pt_mdl_has_key && smask > 0.80)
            {
                float f0_mx = max(f0.r, max(f0.g, f0.b));
                float f0_mn = min(f0.r, min(f0.g, f0.b));
                float f0_sat = f0_mx > 1.0e-4 ? (f0_mx - f0_mn) / f0_mx : 0.0;
                if (f0_sat < 0.20)
                {
                    vec3 base_albedo = m.diffuse;
                    float a_mx = max(base_albedo.r, max(base_albedo.g, base_albedo.b));
                    float a_mn = min(base_albedo.r, min(base_albedo.g, base_albedo.b));
                    float a_sat = a_mx > 1.0e-4 ? (a_mx - a_mn) / a_mx : 0.0;
                    if (a_sat > 0.12)
                    {
                        float w_metal = smoothstep(0.80, 0.92, smask) * smoothstep(0.12, 0.35, a_sat) *
                            (1.0 - smoothstep(0.08, 0.20, f0_sat));
                        vec3 hue = base_albedo / a_mx;
                        float f0_mag = max(f0_mx, mix(f0_mx, 0.86, smoothstep(0.14, 0.06, final_r) * w_metal));
                        f0 = mix(f0, hue * f0_mag, w_metal);
                        f90 = mix(f90, mix(vec3(1.0), hue, 0.35), w_metal);
                    }
                }
            }

            bool is_foliage = material < 4096u && table.words[mat_rec + 1u] == 4u && (mat_flags & 3u) == 3u;
            primary_pt_native_store(pixel, geo_n, normalize(mr.shaded), final_r, f0, f90,
                m.diffuse, m.emission, out_owner, pt_mdl_gz_key, two_sided, is_foliage,
                model_toksvig_a2, motion_w, p_curr, eye, pt_playable, pt_rough_spec_fold);
            return;
        }

        bool has_cube = table.words[ev_at + 8u] != 0u;
        uint mat_z = (primary_share_byte(mr.roughness) << 16u) | (has_cube ? (255u << 24u) : 0u);
        if (index != 0u && index < PRIMARY_GUIDES_MATERIAL_AUTHORED)
            mat_z |= PRIMARY_GUIDES_MATERIAL_MARK | index |
                (mr.authored_roughness ? PRIMARY_GUIDES_MATERIAL_AUTHORED : 0u);
        uvec4 guides = uvec4(primary_octahedral(normalize(mr.shaded)), primary_octahedral(geo_n), mat_z, motion_w);
        if (pt_mode && index != 0u && index < PRIMARY_GUIDES_MATERIAL_AUTHORED)
        {
            uvec3 q = uvec3(round(sqrt(clamp(m.grazing, 0.0, 1.0)) * 1023.0));
            guides.y = q.r | (q.g << 10u) | (q.b << 20u);
            float peak = max(m.specular.r, max(m.specular.g, m.specular.b));
            guides.z = (guides.z & 0x00ff4000u) | PRIMARY_GUIDES_MATERIAL_MARK | index |
                (primary_share_byte(sqrt(clamp(peak, 0.0, 1.0))) << 24u);
        }

        imageStore(out_inputs, pixel, inputs);
        imageStore(out_guides, pixel, guides);
        imageStore(out_diffuse, pixel, vec4(m.diffuse, any(greaterThan(m.emission, vec3(0.0))) ? 1.0 : 0.75));
        imageStore(out_specular, pixel, vec4(m.specular, clamp(spec_mask, 0.0, 1.0)));
        imageStore(out_emission, pixel, vec4(m.emission, 1.0));
        return;
    }

    // Fallback for any untagged/unknown material class
    if (pt_native)
    {
        primary_pt_native_store(pixel, geo_n, geo_n, 1.0, vec3(0.0), vec3(0.0),
            vec3(0.0), vec3(0.0), out_owner, 0u, two_sided, false, 0.0,
            is_bsp ? 0u : motion_w, p_curr, eye, pt_playable, pt_rough_spec_fold);
    }
    else
    {
        imageStore(out_inputs, pixel, inputs);
        imageStore(out_guides, pixel, uvec4(primary_octahedral(geo_n), primary_octahedral(geo_n),
            PRIMARY_GUIDES_ROUGHNESS_NONE << 16u, motion_w));
        imageStore(out_diffuse, pixel, vec4(0.0, 0.0, 0.0, 0.75));
        imageStore(out_specular, pixel, vec4(0.0));
        imageStore(out_emission, pixel, vec4(0.0, 0.0, 0.0, 1.0));
    }
}

#endif
