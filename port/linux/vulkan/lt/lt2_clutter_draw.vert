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

const float R_LOD1_IN_ZERO   =  5.60;
const float R_LOD1_IN_FULL   =  8.40;
const float R_MACRO_IN_ZERO  = 16.00;
const float R_MACRO_IN_FULL  = 21.50;

// Exact world-locked stochastic per-clump dropout radii (bit-identical with scatter & cull.comp)
float clutter_near_grass_r_zero(uint tier, uint lod_q)
{
    float u = (float(lod_q) + 0.5) * (1.0 / 64.0);
    if (tier == 2u)
        return mix(2.20, 3.00, pow(u, 1.10));
    if (tier == 0u)
        return mix(6.60, 9.20, pow(u, 1.15));
    return mix(5.20, 7.80, pow(u, 1.10));
}

float clutter_mid_grass_r_zero(uint lod_q, float r_mid_zero)
{
    float u = (float(lod_q) + 0.5) * (1.0 / 64.0);
    float r_hi = max(r_mid_zero, 18.00);
    float r_lo = max(r_hi - 6.00, 12.50);
    return mix(r_lo, r_hi, pow(u, 1.20));
}

float clutter_macro_r_zero(uint lod_q, float r_outer_zero)
{
    float u = (float(lod_q) + 0.5) * (1.0 / 64.0);
    float r_lo = (r_outer_zero > 43.0) ? 30.00 : min(26.00, max(19.00, r_outer_zero - 6.00));
    return mix(r_lo, r_outer_zero, pow(u, 1.25));
}

float clutter_hero_stone_r_zero(uint lod_q, float r_outer_zero)
{
    float u = (float(lod_q) + 0.5) * (1.0 / 64.0);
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

// Coherent hill-scale rolling wind waves + blade flutter (strictly damped to 0 at root h = 0!).
// Evaluates identically for current & previous time so TAA/FSR/ReBLUR motion vectors are bit-exact.
vec3 apply_grass_wind(vec3 base_pos, vec2 inst_xy, float h, float flex, float grow,
    float wind_amp, float t, float cam_d, bool is_macro_tuft, out float out_gust_wave)
{
    out_gust_wave = 0.0;
    if (!(wind_amp > 0.001 && flex > 1.0e-5))
        return base_pos;
    vec2 wind_dir = vec2(0.82, -0.57);
    vec2 wind_perp = vec2(0.57, 0.82);

    // Broad valley-scale sweeping wind-wave gust (~24 wu wavelength) phase-locked in world XY + time
    float swell_phase = dot(inst_xy, wind_dir) * 0.26 - t * 1.65 +
                        0.68 * sin(dot(inst_xy, wind_perp) * 0.16 - t * 0.58);
    float swell = 0.50 + 0.50 * sin(swell_phase);
    float gust_wave = swell * swell; // crisp gust crests separated by calmer troughs

    // Mid-scale gust ripple + high-frequency blade flutter (damped cleanly with distance to avoid FSR shimmer)
    float gust_phase = dot(base_pos.xy, wind_dir) * 0.48 - t * 2.35;
    float gust_mid = 0.55 + 0.45 * sin(gust_phase + 0.65 * sin(dot(base_pos.xy, wind_perp) * 0.28 - t * 0.85));
    float flutter_fade = is_macro_tuft ? 0.20 : (1.0 - 0.68 * smoothstep(10.0, 22.0, cam_d));
    float flutter = sin(t * 3.40 + dot(inst_xy, vec2(2.7, 1.9)) + dot(base_pos.xy, vec2(5.1, -3.7))) * flutter_fade;

    float gust_scale = is_macro_tuft ? 1.45 : 1.00;
    float sway_len = ((0.022 * gust_wave + 0.011 * gust_mid) * gust_scale + 0.0048 * flutter) * flex * grow * wind_amp;
    float cross_len = (0.0042 * cos(swell_phase * 0.7 + 1.1) + 0.0030 * cos(t * 2.60 + dot(base_pos.xy, vec2(3.3, 4.1))) * flutter_fade) *
                      flex * grow * wind_amp;

    vec3 out_pos = base_pos;
    out_pos.xy += wind_dir * sway_len + wind_perp * cross_len;
    // Arc-length preservation: tips dip gracefully as they lean so blades never stretch
    out_pos.z -= 0.30 * abs(sway_len) * h;
    out_gust_wave = gust_wave * wind_amp;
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
    bool is_mid_carpet = (proto_id == 2u);
    bool is_macro_tuft = (proto_id == 3u);
    uint biome = cc.global_meta.z;
    float inst_alpha = is_grass ? 0.0 : blade_rank;

    // World-locked 3-LOD Grass Blade Carpet Continuum (Wave 56B):
    //   - LOD0 Near Fine Carpet (protos 0, 1, 4, 5): 0..9.2 wu (0..28 m), slender 3-segment blades
    //   - LOD1 Mid Seamless Carpet (proto 2): smooth 0->1 emerge 5.6..8.4 wu -> retire 16.5..22.5 wu (17..68.6 m)
    //   - LOD2 Far Macro Turf Mats (proto 3): smooth 0->1 emerge 16.0..21.5 wu -> retire 30.0..48.0 wu (49..146 m)
    vec3 inst_pos = vec3(r0.w, r1.w, r2.w);
    float cam_d = length(inst_pos.xy - cc.cam_eye_time.xy);
    uint lod_q = (proto_flags >> 10u) & 63u;
    float r_outer_zero = (cc.trail_meta.z != 0u) ? uintBitsToFloat(cc.trail_meta.z) : 24.60;
    float r_mid_zero = (cc.trail_meta.w != 0u) ? uintBitsToFloat(cc.trail_meta.w) : 22.50;
    float grow;
    if (is_macro_tuft)
    {
        float grow_in = smoothstep(R_MACRO_IN_ZERO, R_MACRO_IN_FULL, cam_d);
        float r_zero = clutter_macro_r_zero(lod_q, r_outer_zero);
        uint inst_h = clutter_hash_u32(
            floatBitsToUint(inst_pos.x) * 0x9e3779b1u ^
            floatBitsToUint(inst_pos.y) * 0x85ebca77u ^
            0xa54ff53au);
        float blade_u = fract(blade_rank + float(inst_h & 0xFFFFu) * (1.0 / 65536.0));
        float r_blade = mix(max(r_zero - 2.60, R_MACRO_IN_FULL), r_zero, blade_u);
        float fade_w = clamp(0.13 * r_blade, 2.40, 5.20);
        float grow_out = smoothstep(r_blade, r_blade - fade_w, cam_d);
        grow = grow_in * grow_out;
    }
    else if (is_mid_carpet)
    {
        float grow_in = smoothstep(R_LOD1_IN_ZERO, R_LOD1_IN_FULL, cam_d);
        float r_zero = clutter_mid_grass_r_zero(lod_q, r_mid_zero);
        uint inst_h = clutter_hash_u32(
            floatBitsToUint(inst_pos.x) * 0x9e3779b1u ^
            floatBitsToUint(inst_pos.y) * 0x85ebca77u ^
            0x7f4a7c15u);
        float blade_u = fract(blade_rank + float(inst_h & 0xFFFFu) * (1.0 / 65536.0));
        float r_blade = mix(max(r_zero - 2.20, R_LOD1_IN_FULL), r_zero, blade_u);
        float fade_w = clamp(0.16 * r_blade, 2.00, 3.60);
        float grow_out = smoothstep(r_blade, r_blade - fade_w, cam_d);
        grow = grow_in * grow_out;
    }
    else if (is_grass)
    {
        float r_zero = clutter_near_grass_r_zero(tier, lod_q);
        float r_full_blades = (tier == 2u)
            ? max(1.40, r_zero - 0.85)
            : ((tier == 1u)
                ? max(3.60, r_zero - 1.80)
                : max(4.60, r_zero - 2.10));
        uint inst_h = clutter_hash_u32(
            floatBitsToUint(inst_pos.x) * 0x9e3779b1u ^
            floatBitsToUint(inst_pos.y) * 0x85ebca77u ^
            0x517cc1b7u);
        float blade_u = fract(blade_rank + float(inst_h & 0xFFFFu) * (1.0 / 65536.0));
        float r_blade = mix(r_full_blades, r_zero, blade_u);
        float blade_fade_w = (tier == 2u)
            ? clamp(0.28 * r_blade, 0.55, 0.90)
            : clamp(0.24 * r_blade, 1.50, 2.40);
        grow = smoothstep(r_blade, r_blade - blade_fade_w, cam_d);
    }
    else
    {
        float r_zero;
        float r_full;
        if (tier == 1u)
        {
            r_zero = clutter_hero_stone_r_zero(lod_q, r_outer_zero);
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

    // True 0->1 continuous vertical emergence (zero binary pop-in!) + biome-authentic Halo 1 meadow heights
    bool is_forest_fern = (biome == 2u && proto_id == 4u);
    if (is_macro_tuft)
    {
        lpos.z *= grow;
        lpos.xy *= mix(0.64, 1.0, grow);
    }
    else if (is_mid_carpet)
    {
        lpos.z *= grow;
        lpos.xy *= mix(0.68, 1.0, grow);
    }
    else if (is_grass)
    {
        float arch_h = is_forest_fern ? 0.96 : (biome == 2u ? 1.00 : (biome == 1u ? 0.92 : 0.96));
        if (is_forest_fern)
        {
            // Organic per-rosette frond pitch & asymmetry so understory ferns never look like identical flat stars
            uint fh = clutter_hash_u32(
                floatBitsToUint(inst_pos.x) * 0x9e3779b1u ^
                floatBitsToUint(inst_pos.y) * 0x85ebca77u ^ 0x3c6ef372u);
            float f_pitch = 0.84 + 0.34 * (float(fh & 0xFFu) * (1.0 / 255.0));
            float f_tilt_x = (float((fh >> 8u) & 0xFFu) * (1.0 / 255.0) - 0.5) * 0.24;
            float f_tilt_y = (float((fh >> 16u) & 0xFFu) * (1.0 / 255.0) - 0.5) * 0.24;
            lpos.z += (lpos.x * f_tilt_x + lpos.y * f_tilt_y);
            arch_h *= f_pitch;
        }
        lpos.z *= arch_h * grow;
        lpos.xy *= mix(0.72, 1.0, grow);
    }
    else
    {
        lpos.z *= mix(0.22, 1.0, grow);
        lpos.xy *= mix(0.42, 1.0, grow);
    }

    // Restrained distance-compensated lateral blade width floor: keeps near LOD0 blades razor-slender
    // while ensuring LOD1/LOD2 blades survive 0.58x FSR + ReBLUR cleanly out to 48 wu with zero dropout.
    vec3 lside = vec3(1.0, 0.0, 0.0);
    if (is_grass)
    {
        lside = unfold_oct16(table.words[a_at + 3u]);
        float w_comp;
        if (is_macro_tuft)
        {
            float w_mid = smoothstep(16.0, 30.0, cam_d);
            float w_far = smoothstep(26.0, 44.0, cam_d);
            w_comp = (0.0036 * w_mid + 0.0052 * w_far) * grow;
        }
        else if (is_mid_carpet)
        {
            float w_mid = smoothstep(7.0, 18.0, cam_d);
            w_comp = (0.0028 * w_mid) * grow;
        }
        else
        {
            float w_near = smoothstep(4.2, 9.2, cam_d);
            w_comp = (0.0014 * w_near) * grow;
        }
        if (abs(w_comp) > 1.0e-5)
        {
            float edge_w = (1.0 - smoothstep(0.78, 0.99, uv.x)) * (1.0 - 0.28 * clamp(uv.x, 0.0, 1.0));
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

    vec3 wpos_prev = wpos;

    if (is_grass)
    {
        float flex = h * h;

        // Wave 53.5B: Transverse cross-blade cylindrical normal rounding + per-blade pitch/roll
        // micro-scatter + arching tip curvature. Real grass blades are ribbed curved cylinders, not
        // flat planar mirrors — tilting left/right edges outward along wside and varying blade pitch
        // breaks up coherent sunlit specular sheets across hillsides!
        vec3 ws_raw = vec3(dot(r0.xyz, lside), dot(r1.xyz, lside), dot(r2.xyz, lside));
        vec3 wside = dot(ws_raw, ws_raw) > 1.0e-12 ? normalize(ws_raw) : vec3(1.0, 0.0, 0.0);
        float rib_curve = is_macro_tuft ? 0.16 : 0.30;
        float rib_taper = 1.0 - 0.55 * smoothstep(0.58, 1.0, h);

        uint blade_h = clutter_hash_u32(
            floatBitsToUint(inst_pos.x) * 0x9e3779b1u ^
            floatBitsToUint(inst_pos.y) * 0x85ebca77u ^
            uint(round(blade_rank * 65535.0)) * 0x27d4eb2du);
        float b_j0 = float(blade_h & 0xFFu) * (1.0 / 255.0) - 0.5;
        float b_j1 = float((blade_h >> 8u) & 0xFFu) * (1.0 / 255.0) - 0.5;
        vec3 inst_tx_raw = vec3(r0.x, r1.x, r2.x);
        vec3 inst_ty_raw = vec3(r0.y, r1.y, r2.y);
        vec3 inst_tx = dot(inst_tx_raw, inst_tx_raw) > 1.0e-12 ? normalize(inst_tx_raw) : vec3(1.0, 0.0, 0.0);
        vec3 inst_ty = dot(inst_ty_raw, inst_ty_raw) > 1.0e-12 ? normalize(inst_ty_raw) : vec3(0.0, 1.0, 0.0);
        float scatter_k = is_macro_tuft ? 0.12 : 0.24;
        wnorm = normalize(wnorm
            + wside * (rib_curve * rib_taper)
            + (inst_tx * b_j0 + inst_ty * b_j1) * (scatter_k * (0.45 + 0.55 * h))
            + inst_up * (0.14 * h * h));

        // Root-to-ground normal grounding: base of every tuft/scrub/fern aligns smoothly with terrain normal
        float root_n_w = 1.0 - smoothstep(0.0, 0.32, h);
        if (root_n_w > 0.001)
            wnorm = normalize(mix(wnorm, inst_up, 0.68 * root_n_w));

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

        // Per-archetype wind stiffness: woodland ferns sway gracefully, coastal sea-oats &
        // meadow waves ride coherent hill-scale gusts (identical wind_amp -> exact motion vectors).
        float arch_wind = 1.0;
        if (is_forest_fern)
            arch_wind = 0.68;
        else if (biome == 0u && proto_id >= 4u)
            arch_wind = 1.18;

        // Coherent hill-scale wind-wave gusts + blade flutter (strictly rooted at h = 0; damped when flattened).
        vec3 wpos_base = wpos;
        float wind_amp = cc.fade_params.x * arch_wind * (1.0 - 0.82 * sim_flatten);
        float gust_wave_curr = 0.0;
        float gust_wave_prev = 0.0;
        wpos = apply_grass_wind(wpos_base, inst_pos.xy, h, flex, grow, wind_amp,
            cc.cam_eye_time.w, cam_d, is_macro_tuft, gust_wave_curr);
        wpos_prev = (cc.trail_meta.y != 0u)
            ? apply_grass_wind(wpos_base, inst_pos.xy, h, flex, grow, wind_amp,
                cc.fade_params.y, cam_d, is_macro_tuft, gust_wave_prev)
            : wpos;

        // Tilt blade normals subtly with sweeping gust crests so rolling wind waves shimmer across hills!
        if (gust_wave_curr > 0.001 && h > 0.05)
        {
            vec2 wind_dir = vec2(0.82, -0.57);
            wnorm = normalize(wnorm + vec3(wind_dir * (gust_wave_curr * 0.24 * h), 0.0));
        }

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

        // Harmonize mid/far meadow normals smoothly with terrain slope normal so LOD1/LOD2 share
        // coherent sky-bent solar irradiance with the hills without losing blade curvature.
        if (is_macro_tuft)
        {
            float macro_agg = mix(0.46, 0.78, smoothstep(14.0, 38.0, cam_d));
            wnorm = normalize(mix(wnorm, inst_up, macro_agg));
        }
        else if (is_mid_carpet)
        {
            float mid_agg = mix(0.24, 0.56, smoothstep(6.0, 20.0, cam_d));
            wnorm = normalize(mix(wnorm, inst_up, mid_agg));
        }
        else
        {
            float norm_agg = smoothstep(5.0, 10.0, cam_d);
            if (norm_agg > 0.001)
            {
                float agg_k = is_forest_fern ? 0.35 : 0.42;
                wnorm = normalize(mix(wnorm, inst_up, agg_k * norm_agg));
            }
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
