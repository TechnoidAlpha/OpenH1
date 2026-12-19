#version 460

// LT2_CLUTTER_DRAW.VERT
//
// Wave 3D: D3D8-free Mode 2 (HALO_PT_VISBUF=1) GPU-indirect vertex shader for 3D terrain micro-clutter.
// Driven by a single vkCmdDrawIndirect(..., 12, 16) call after lt2_clutter_cull.comp compaction.
// Pulls surviving instance index from VisibleIndices[gl_InstanceIndex], resolves prototype metadata
// from proto_meta[proto_id] (zero gl_DrawID/shaderDrawParameters dependency!), applies identical
// radial grow, persistent world-space physics trails, biome wind sway, and 4 dynamic bend spheres,
// and projects directly via Vulkan clip-space world_to_clip rows (zero D3D8 UBOs!).

layout(set = 0, binding = 0, std140) uniform ClutterMode2UBO
{
    vec4 world_to_clip[4];       // Vulkan clip-space projection rows (Y-down, TAA jitter, reversed-Z)
    vec4 prev_world_to_clip[4];  // previous frame world->clip rows
    vec4 frustum[6];             // 6 inward-pointing normalized frustum planes
    vec4 cam_eye_time;           // xyz = live camera eye (world), w = monotonic wind time (seconds)
    vec4 bend_spheres[4];        // xyz = world center (boots/vehicles/hover jets), w = radius (0 = off)
    vec4 fade_params;            // x = biome wind amplitude, y = prev wind time (s), zw = TAA jitter (off_x, off_y)
    uvec4 trail_meta;            // x = trail base word, y = prev_valid, z = floatBitsToUint(r_outer_zero), w = floatBitsToUint(r_mid_zero)
    uvec4 proto_meta[12];        // {corners_word, positions_word, attributes_word, materials_word}
    uvec4 proto_extra[12];       // {tri_count, proto_first, proto_count, floatBitsToUint(local_radius)}
    uvec4 global_meta;           // {inst_base_word, total_insts, biome, pt_flags}
} cc;

layout(set = 0, binding = 2, std430) readonly buffer VisibleIndices
{
    uint indices[];
} visible_buf;

layout(set = 1, binding = 0, std430) readonly buffer HitTable
{
    uint words[];
} table;

invariant gl_Position;

layout(location = 0) out vec3 v_world_pos;
layout(location = 1) out vec3 v_world_normal;
layout(location = 2) out vec4 v_color_kind;
layout(location = 3) out vec2 v_uv;
layout(location = 4) flat out uint v_mat_id;
layout(location = 5) flat out uint v_pt_flags;
layout(location = 6) out vec3 v_motion_curr;
layout(location = 7) out vec3 v_motion_prev;
layout(location = 8) flat out uvec2 v_ground_meta;

uint clutter_hash_u32(uint x)
{
    x ^= x >> 16u;
    x *= 0x7feb352du;
    x ^= x >> 15u;
    x *= 0x846ca68bu;
    x ^= x >> 16u;
    return x;
}

// Exact world-locked stochastic per-clump dropout radius (bit-identical with lt2_clutter_scatter.comp & lt2_clutter_cull.comp)
float clutter_grass_r_zero(uint tier, uint lod_q, float r_outer_zero, float r_mid_zero)
{
    float u = (float(lod_q) + 0.5) * (1.0 / 64.0);
    if (tier == 0u)
    {
        float p = (r_outer_zero > 34.0) ? 2.35 : 2.00;
        return mix(r_mid_zero, r_outer_zero, pow(u, p));
    }
    float r1_lo = (r_outer_zero > 34.0) ? 8.00 : 7.50;
    float r1_hi = (r_outer_zero > 34.0) ? 15.20 : 15.00;
    return mix(r1_lo, r1_hi, pow(u, 1.15));
}

vec3 unfold_oct16(uint pk)
{
    vec2 e = unpackSnorm2x16(pk);
    vec2 a = abs(e);
    float z = 1.0 - a.x - a.y;
    float t = max(-z, 0.0);
    vec2 f = e + vec2(e.x >= 0.0 ? -t : t, e.y >= 0.0 ? -t : t);
    return normalize(vec3(f, z));
}

vec4 project_point(vec4 m[4], vec3 p)
{
    return vec4(
        dot(m[0].xyz, p) + m[0].w,
        dot(m[1].xyz, p) + m[1].w,
        dot(m[2].xyz, p) + m[2].w,
        dot(m[3].xyz, p) + m[3].w);
}

vec3 apply_grass_wind(vec3 base_pos, vec2 inst_xy, float h, float flex, float grow, float wind_amp, float t)
{
    if (!(wind_amp > 0.001 && flex > 1.0e-5))
        return base_pos;
    vec2 wind_dir = vec2(0.82, -0.57);
    vec2 wind_perp = vec2(0.57, 0.82);
    float gust_phase = dot(base_pos.xy, wind_dir) * 0.42 - t * 2.15;
    float gust = 0.55 + 0.45 * sin(gust_phase + 0.70 * sin(dot(base_pos.xy, wind_perp) * 0.28 - t * 0.85));
    float flutter = sin(t * 3.40 + dot(inst_xy, vec2(2.7, 1.9)) + dot(base_pos.xy, vec2(5.1, -3.7)));
    float sway_len = (0.011 * gust + 0.0045 * flutter) * flex * grow * wind_amp;
    float cross_len = 0.0032 * cos(t * 2.60 + dot(base_pos.xy, vec2(3.3, 4.1))) * flex * grow * wind_amp;
    vec3 out_pos = base_pos;
    out_pos.xy += wind_dir * sway_len + wind_perp * cross_len;
    // Arc-length preservation: tips dip slightly as they lean so blades never stretch
    out_pos.z -= 0.28 * abs(sway_len) * h;
    return out_pos;
}

void emit_clipped()
{
    gl_Position = vec4(0.0, 0.0, 0.0, -1.0);
    v_world_pos = vec3(0.0);
    v_world_normal = vec3(0.0, 0.0, 1.0);
    v_color_kind = vec4(0.0);
    v_uv = vec2(0.0);
    v_mat_id = 4082u;
    v_pt_flags = cc.global_meta.w;
    v_motion_curr = vec3(0.0);
    v_motion_prev = vec3(0.0);
    v_ground_meta = uvec2(0u);
}

void main()
{
    uint inst_base = cc.global_meta.x;
    if (inst_base == 0u)
    {
        emit_clipped();
        return;
    }

    uint orig_inst = visible_buf.indices[uint(gl_InstanceIndex)];
    uint inst_at = inst_base + orig_inst * 16u;
    uint proto_flags = table.words[inst_at + 13u];
    uint proto_id = proto_flags & 0xFFu;
    uint tier = (proto_flags >> 8u) & 3u;
    if (proto_id >= 12u)
    {
        emit_clipped();
        return;
    }

    uvec4 pm = cc.proto_meta[proto_id];
    uint corner_idx = uint(gl_VertexIndex);
    uint prim = corner_idx / 3u;
    uint vidx = table.words[pm.x + corner_idx];
    uint p_at = pm.y + vidx * 3u;
    uint a_at = pm.z + vidx * 6u;

    vec3 lpos = vec3(
        uintBitsToFloat(table.words[p_at + 0u]),
        uintBitsToFloat(table.words[p_at + 1u]),
        uintBitsToFloat(table.words[p_at + 2u]));

    vec2 uv = vec2(
        uintBitsToFloat(table.words[a_at + 0u]),
        uintBitsToFloat(table.words[a_at + 1u]));
    vec3 lnorm = unfold_oct16(table.words[a_at + 2u]);
    vec2 tint_rg = unpackUnorm2x16(table.words[a_at + 4u]);
    vec2 tint_bk = unpackUnorm2x16(table.words[a_at + 5u]);

    vec3 mod_rgb = vec3(tint_rg.x, tint_rg.y, tint_bk.x);
    float blade_rank = tint_bk.y;

    vec4 r0 = uintBitsToFloat(uvec4(
        table.words[inst_at + 0u], table.words[inst_at + 1u],
        table.words[inst_at + 2u], table.words[inst_at + 3u]));
    vec4 r1 = uintBitsToFloat(uvec4(
        table.words[inst_at + 4u], table.words[inst_at + 5u],
        table.words[inst_at + 6u], table.words[inst_at + 7u]));
    vec4 r2 = uintBitsToFloat(uvec4(
        table.words[inst_at + 8u], table.words[inst_at + 9u],
        table.words[inst_at + 10u], table.words[inst_at + 11u]));
    bool is_grass = (proto_id < 6u);
    float inst_alpha = is_grass ? 0.0 : blade_rank;

    // World-locked two-stage stochastic density thinning (per-clump + per-blade) with zero
    // uniform height-growing wave: surviving blades keep 100% natural height and root placement
    // while individual blades enter smoothly across their own personal deterministic dropout
    // distance r_blade (no circular clump sprouting, no lateral root sliding, 0% pop-in!).
    vec3 inst_pos = vec3(r0.w, r1.w, r2.w);
    float cam_d = length(inst_pos.xy - cc.cam_eye_time.xy);
    uint lod_q = (proto_flags >> 10u) & 63u;
    float r_outer_zero = (cc.trail_meta.z != 0u) ? uintBitsToFloat(cc.trail_meta.z) : 21.00;
    float r_mid_zero   = (cc.trail_meta.w != 0u) ? uintBitsToFloat(cc.trail_meta.w) : ((r_outer_zero > 34.0) ? 13.50 : 12.50);
    float grow;
    if (is_grass)
    {
        float r_zero = clutter_grass_r_zero(tier, lod_q, r_outer_zero, r_mid_zero);
        float r_full_blades = (tier == 1u)
            ? min(r_zero - 1.20, max(6.50, r_zero * 0.78))
            : min(r_zero - 1.50, max(10.50, r_zero * 0.80));
        uint inst_h = clutter_hash_u32(
            floatBitsToUint(inst_pos.x) * 0x9e3779b1u ^
            floatBitsToUint(inst_pos.y) * 0x85ebca77u ^
            0x517cc1b7u);
        float blade_u = fract(blade_rank + float(inst_h & 0xFFFFu) * (1.0 / 65536.0));
        float r_blade = mix(r_full_blades, r_zero, blade_u);
        float blade_fade_w = clamp(0.024 * r_blade, 0.35, 0.85);
        grow = smoothstep(r_blade, r_blade - blade_fade_w, cam_d);
    }
    else
    {
        float r_zero;
        float r_full;
        if (tier == 1u)
        {
            r_zero = clutter_grass_r_zero(1u, lod_q, r_outer_zero, r_mid_zero);
            r_full = r_zero * 0.68;
        }
        else if (tier == 3u)
        {
            r_zero = 11.50;
            r_full = 7.80;
        }
        else
        {
            r_zero = 7.60;
            r_full = 5.00;
        }
        grow = smoothstep(r_zero, r_full, cam_d);
    }

    if (grow <= 0.001)
    {
        emit_clipped();
        return;
    }

    // Keep surviving grass blades at full natural height (eliminating the visible "growing up
    // out of the ground" wavefront ahead of a moving Warthog); taper lateral width gracefully
    // into the matched terrain carpet as individual stochastic blades retire across 8..42 wu.
    if (is_grass)
    {
        lpos.z *= mix(0.84, 1.0, grow);
    }
    else
    {
        lpos.z *= mix(0.22, 1.0, grow);
        lpos.xy *= mix(0.42, 1.0, grow);
    }

    // Distance-compensated lateral blade width preservation & stochastic retirement taper (8..128m):
    // Compensates stochastic density thinning for surviving blades while smoothly narrowing
    // retiring blades into sub-pixel hairlines without height squashing.
    if (is_grass)
    {
        float w_near = smoothstep(5.0, 18.0, cam_d);
        float w_far  = smoothstep(14.0, 38.0, cam_d);
        float w_comp = (0.0042 * w_near + 0.0068 * w_far) * grow - 0.0018 * (1.0 - grow);
        if (abs(w_comp) > 1.0e-5)
        {
            vec3 lside = unfold_oct16(table.words[a_at + 3u]);
            float edge_w = (1.0 - smoothstep(0.80, 0.98, uv.x)) * (1.0 - 0.25 * clamp(uv.x, 0.0, 1.0));
            lpos += lside * (w_comp * edge_w);
        }
    }

    // Persistent World-Space Physics Grass Trails (Warthog 4-tire ruts, Ghost hover-jets,
    // Spartan boot paths, grenade blast craters): indexed by orig_inst in HitTable!
    vec2 sim_bend = vec2(0.0);
    float sim_flatten = 0.0;
    float h = clamp(uv.x, 0.0, 1.0);
    float h_w = h * (0.45 + 0.55 * h);
    float grown_lz = lpos.z;
    if (is_grass && cc.trail_meta.x != 0u)
    {
        uint trail_pk = table.words[cc.trail_meta.x + orig_inst];
        if (trail_pk != 0u)
        {
            sim_bend = unpackSnorm4x8(trail_pk).xy;
            sim_flatten = unpackUnorm4x8(trail_pk).z;
            if (sim_flatten > 1.0e-3 && h_w > 1.0e-5)
                lpos.z *= mix(1.0, 0.24, sim_flatten * h_w);
        }
    }

    vec4 lp4 = vec4(lpos, 1.0);
    vec3 wpos = vec3(dot(r0, lp4), dot(r1, lp4), dot(r2, lp4));

    // Rigid uniform-scale rotation preserves normals under mat3(xform) * lnorm followed by normalize
    vec3 wn = vec3(dot(r0.xyz, lnorm), dot(r1.xyz, lnorm), dot(r2.xyz, lnorm));
    vec3 wnorm = dot(wn, wn) > 1.0e-12 ? normalize(wn) : vec3(0.0, 0.0, 1.0);
    vec3 inst_up_raw = vec3(r0.z, r1.z, r2.z);
    vec3 inst_up = (dot(inst_up_raw, inst_up_raw) > 1.0e-12) ? normalize(inst_up_raw) : vec3(0.0, 0.0, 1.0);
    uint biome = cc.global_meta.z;

    vec3 wpos_prev = wpos;

    if (is_grass)
    {
        float flex = h * h;

        // Root-to-ground normal grounding: base of every tuft/scrub/fern aligns smoothly with terrain normal
        float root_n_w = 1.0 - smoothstep(0.0, 0.30, h);
        if (root_n_w > 0.001)
            wnorm = normalize(mix(wnorm, inst_up, 0.65 * root_n_w));

        // Persistent trail arc-length lateral lean along tire/boot/hover wake direction
        if ((sim_flatten > 1.0e-3 || dot(sim_bend, sim_bend) > 1.0e-6) && h_w > 1.0e-5)
        {
            float scale_est = length(r2.xyz);
            float world_h = max(grown_lz, 0.0) * scale_est;
            float z_ratio = mix(1.0, 0.24, sim_flatten * h_w);
            float arc_lat = sqrt(max(1.0 - z_ratio * z_ratio, 0.0)) * world_h;
            float bend_len = length(sim_bend);
            vec2 fallback_dir = vec2(r0.x, r1.x);
            float fb_len = length(fallback_dir);
            vec2 bend_dir = (bend_len > 1.0e-4) ? (sim_bend / bend_len)
                : (fb_len > 1.0e-4 ? (fallback_dir / fb_len) : vec2(1.0, 0.0));
            float lat_disp = max(arc_lat * (0.55 + 0.45 * bend_len), world_h * bend_len * h_w * 0.65);
            wpos.xy += bend_dir * lat_disp;
            wnorm = normalize(wnorm + vec3(bend_dir * (0.55 * max(bend_len, sim_flatten) * h), 0.35 * sim_flatten * h));
        }

        // Per-archetype wind stiffness: woody desert scrub trembles softly, woodland ferns sway gracefully,
        // coastal sea-oats lean into ocean breeze (identical wind_amp for current & prev -> exact motion vectors).
        float arch_wind = 1.0;
        if (biome == 1u && proto_id == 2u)
            arch_wind = 0.38;
        else if (biome == 2u && (proto_id == 2u || proto_id == 4u))
            arch_wind = 0.68;
        else if (biome == 0u && proto_id >= 4u)
            arch_wind = 1.18;

        // Subtle organic travelling breeze + blade flutter (strictly rooted at h = 0; damped when flattened).
        vec3 wpos_base = wpos;
        float wind_amp = cc.fade_params.x * arch_wind * (1.0 - 0.82 * sim_flatten);
        wpos = apply_grass_wind(wpos_base, inst_pos.xy, h, flex, grow, wind_amp, cc.cam_eye_time.w);
        wpos_prev = (cc.trail_meta.y != 0u)
            ? apply_grass_wind(wpos_base, inst_pos.xy, h, flex, grow, wind_amp, cc.fade_params.y)
            : wpos;

        // Live player boots + up to 3 nearest moving vehicles/bipeds grass bending
        vec3 bend_delta = vec3(0.0);
        if (h > 1.0e-4)
        {
            for (int bi = 0; bi < 4; bi++)
            {
                vec4 sph = cc.bend_spheres[bi];
                if (sph.w > 0.001)
                {
                    vec3 d = wpos - sph.xyz;
                    float v_lim = sph.w * 1.45;
                    if (abs(d.z) < v_lim)
                    {
                        float d_xy = length(d.xy);
                        if (d_xy < sph.w)
                        {
                            float push = 1.0 - smoothstep(0.0, sph.w, d_xy);
                            float vfade = 1.0 - smoothstep(sph.w * 0.65, v_lim, abs(d.z));
                            float strength = push * push * vfade * h;
                            vec2 dir = (d_xy > 1.0e-4) ? (d.xy / d_xy) : vec2(1.0, 0.0);
                            float disp = strength * min(sph.w * 0.24, 0.045) * grow;
                            vec3 delta = vec3(dir * disp, -disp * 0.68);
                            wpos += delta;
                            bend_delta += delta;
                            wnorm = normalize(wnorm + vec3(dir * (0.45 * strength), 0.15 * strength));
                        }
                    }
                }
            }
        }
        wpos_prev += bend_delta;

        // Aggregate distant blade normals smoothly toward exact ground surface normal inst_up
        // so thinning 3D blades match the underlying terrain_pbr.glsl grass carpet lighting;
        // preserve crisper 3D bush/frond silhouette shading on desert sagebrush & woodland ferns.
        float norm_agg = smoothstep(6.0, 24.0, cam_d);
        if (norm_agg > 0.001)
        {
            float agg_k = ((biome == 1u && proto_id == 2u) ||
                (biome == 2u && (proto_id == 2u || proto_id == 4u))) ? 0.50 : 0.82;
            wnorm = normalize(mix(wnorm, inst_up, agg_k * norm_agg));
        }
    }
    else
    {
        // Root-to-ground normal grounding for stones, cobbles, ice shards, and snow crust ridges
        float base_n_w = 1.0 - smoothstep(0.0, 0.24, h);
        if (base_n_w > 0.001)
        {
            float blend_k = (biome == 3u && proto_id < 8u) ? 0.72 : 0.42;
            wnorm = normalize(mix(wnorm, inst_up, blend_k * base_n_w));
        }
    }

    uint packed_tint = table.words[inst_at + 12u];
    uint soil_pk = table.words[inst_at + 15u];
    if (packed_tint != 0u && packed_tint != 0xFFFFFFFFu)
    {
        vec4 inst_tint = unpackUnorm4x8(packed_tint);
        mod_rgb *= (inst_tint.rgb * 2.0);
        inst_alpha = inst_tint.a;
    }

    uint mword = table.words[pm.w + (prim >> 1u)];
    uint mat_id = (mword >> ((prim & 1u) << 4u)) & 0xFFFFu;

    vec4 clip = project_point(cc.world_to_clip, wpos);
    if (!(abs(clip.w) > 0.0))
        clip = vec4(0.0, 0.0, 0.0, -1.0);
    gl_Position = clip;

    if (is_grass && cc.trail_meta.y != 0u)
    {
        // Reconstruct unjittered D3D8 clip-space (X right, Y up, W) matching cc.prev_world_to_clip
        // and pt_eval_surface.glsl from Vulkan clip-space (Y down, TAA jitter off_x/off_y in fade_params.zw).
        v_motion_curr = vec3(
            clip.x + cc.fade_params.z * clip.w,
            -(clip.y + cc.fade_params.w * clip.w),
            clip.w);
        vec4 clip_prev = project_point(cc.prev_world_to_clip, wpos_prev);
        v_motion_prev = vec3(clip_prev.x, clip_prev.y, clip_prev.w);
    }
    else
    {
        v_motion_curr = vec3(0.0);
        v_motion_prev = vec3(0.0);
    }

    v_world_pos = wpos;
    v_world_normal = wnorm;
    v_color_kind = vec4(mod_rgb, inst_alpha);
    v_uv = uv;
    v_mat_id = mat_id;
    v_pt_flags = cc.global_meta.w;
    v_ground_meta = uvec2(soil_pk, proto_id);
}
