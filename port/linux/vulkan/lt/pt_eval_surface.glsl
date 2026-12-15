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

vec3 primary_unfold(vec2 e)
{
    vec2 a = abs(e);
    float z = 1.0 - a.x - a.y;
    float t = max(-z, 0.0);
    vec2 f = e + vec2(e.x >= 0.0 ? -t : t, e.y >= 0.0 ? -t : t);
    return normalize(vec3(f, z));
}

uint primary_octahedral(vec3 n)
{
    vec3 a = abs(n);
    vec2 folded = n.xy / max(a.x + a.y + a.z, 1.0e-24);
    vec2 flipped = (vec2(1.0) - abs(folded.yx)) * mix(vec2(-1.0), vec2(1.0), greaterThanEqual(folded, vec2(0.0)));
    return packSnorm2x16(n.z < 0.0 ? flipped : folded);
}

uint primary_share_byte(float x)
{
    return uint(int(floor(clamp(x, 0.0, 1.0) * 255.0 + 0.5)));
}

// Packs Kaplanyan-Hill screen-space normal variance add_a2 (clamped to [0, 0.18], wire range [0, 0.36])
// into inputs.y[16..23] with bit 31 marker, matching lt/material_draw.frag's pt_toksvig_word.
uint primary_toksvig_word(float add_a2)
{
    float clamped = (!isnan(add_a2) && !isinf(add_a2)) ? clamp(add_a2, 0.0, 0.18) : 0.0;
    return 0x80000000u | (primary_share_byte(clamped * (1.0 / 0.36)) << 16u);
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

    vec3 world_pos[3], prev_world_pos[3];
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
    bool pt_mode = (primary_u.counts.z != 0u);
    uint structure_mesh = primary_u.counts.w;
    bool is_bsp = (structure_mesh != 0u) ? (mesh == structure_mesh) : (kind == 0u && ev_class == EVAL_CLASS_ENVIRONMENT);

    // Build inputs (EXACT match to material_draw.frag:241-254)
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
            imageStore(out_inputs, pixel, inputs);
            imageStore(out_guides, pixel, uvec4(primary_octahedral(geo_n), primary_octahedral(geo_n),
                PRIMARY_GUIDES_ROUGHNESS_NONE << 16u, motion_w));
            imageStore(out_diffuse, pixel, vec4(0.0, 0.0, 0.0, 1.0));
            imageStore(out_specular, pixel, vec4(0.0));
            imageStore(out_emission, pixel, vec4(0.0, 0.0, 0.0, 1.0));
            return;
        }
        vec3 env_shaded = m.normal;
        if (pt_mode)
        {
            // Preserve authored internal lamp texture & self-illumination pattern (material_draw.frag:837-856)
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
            // Nyquist-filtered close-range micro-rock detail on matte stretched BSP surfaces
            env_apply_micro_rock(ev_bits, ev_at, table.words[ev_at + 2u], p_curr, eye, geo_n,
                dpx, dpy, c.dx[COORD_BASE], c.dy[COORD_BASE], m.roughness, env_shaded, m.diffuse);

            // Screen-space normal variance (Kaplanyan-Hill) from geometric curvature + neighbor bump taps,
            // matching lt/material_draw.frag's pt_toksvig_word into inputs.y (bit 31 marker).
            vec3 dnx = dgeo_dx;
            vec3 dny = dgeo_dy;
            float bump_extra_a2 = 0.0;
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
                    if ((ev_bits & EVAL_REFLECTION) == 0u && !(uintBitsToFloat(table.words[ev_at + 24u]) > 0.0))
                    {
                        vec4 bc_t = eval_texel(bump_slot, bst, bdx, bdy, false);
                        bump_extra_a2 = 2.0 * bump_variance(bc_t);
                    }
                }
            }
            float add_a2 = 0.25 * (dot(dnx, dnx) + dot(dny, dny)) + bump_extra_a2;
            inputs.y = input_flags | primary_toksvig_word(add_a2);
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
        imageStore(out_diffuse, pixel, vec4(m.diffuse, 1.0));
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
        if (pt_mode && mr.has_orm)
            material_pt_apply_orm(mr.orm_tex, m);
        float spec_mask = m.mask;
        if (mr.has_relief)
        {
            m.diffuse *= mr.cavity;
            m.specular *= mix(1.0, mr.cavity, 0.65);
            m.grazing *= mix(1.0, mr.cavity, 0.65);
            float d_luma = dot(max(mr.b1.rgb, vec3(0.0)), vec3(0.2126, 0.7152, 0.0722));
            spec_mask *= mix(1.0, mr.cavity, 0.70) * clamp(0.84 + 0.32 * d_luma, 0.72, 1.16);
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
            float add_a2 = 0.25 * (dot(dnx, dnx) + dot(dny, dny));
            inputs.y = input_flags | primary_toksvig_word(add_a2);
        }

        imageStore(out_inputs, pixel, inputs);
        imageStore(out_guides, pixel, guides);
        imageStore(out_diffuse, pixel, vec4(m.diffuse, 1.0));
        imageStore(out_specular, pixel, vec4(m.specular, clamp(spec_mask, 0.0, 1.0)));
        imageStore(out_emission, pixel, vec4(m.emission, 1.0));
        return;
    }

    // Fallback for any untagged/unknown material class
    imageStore(out_inputs, pixel, inputs);
    imageStore(out_guides, pixel, uvec4(primary_octahedral(geo_n), primary_octahedral(geo_n),
        PRIMARY_GUIDES_ROUGHNESS_NONE << 16u, motion_w));
    imageStore(out_diffuse, pixel, vec4(0.0, 0.0, 0.0, 1.0));
    imageStore(out_specular, pixel, vec4(0.0));
    imageStore(out_emission, pixel, vec4(0.0, 0.0, 0.0, 1.0));
}

#endif
