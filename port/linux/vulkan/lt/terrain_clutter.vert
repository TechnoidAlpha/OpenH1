#version 460

// Layer 3: Mode 0 hardware instanced raster vertex shader for TLAS-instanced 3D opaque micro-clutter
// prototypes (lush meadow grass carpet, tall seed-head tufts, weathered desert scree/gravel, coastal shells).
// Pulls prototype vertices + per-instance rigid (s * R) transform & packed_tint directly from HitTable
// (set 4, binding 0) so rasterized primary geometry matches RT acceleration structures bit-for-bit.

layout(set = 0, binding = 0, std140) uniform ClutterConstants
{
    vec4 proj[4];           // current world->clip projection
    vec4 prev_proj[4];      // previous frame world->clip projection
    vec4 sc_scale;          // screen conversion scale
    vec4 sc_offset;         // screen conversion offset
    uvec4 chunk_meta;       // x = corners_word, y = positions_word, z = attributes_word, w = materials_word
    uvec4 extra;            // x = pt_flags, y = biome, z = tri_count, w = inst_base_word
    vec4 cam_eye_time;      // xyz = live camera eye (world), w = monotonic elapsed time (seconds)
    vec4 bend_spheres[4];   // xyz = world center (ground-truth wheels/feet/hover jets), w = radius (0 = off)
    vec4 fade_params;       // x = biome wind amplitude, yzw = reserved
    vec4 surface_sim_meta;  // xy = clipmap origin_xy (wu), z = inv_extent (1/40), w = mode/active (1.0 = grass)
} cc;

layout(set = 0, binding = 1, std140) uniform Draw
{
    layout(offset = 0) vec4 viewport_scale;
    layout(offset = 16) vec4 viewport_offset;
    layout(offset = 36) float screen_offset;
    layout(offset = 1156) float depth_bias;
} draw;

layout(set = 4, binding = 0, std430) readonly buffer HitTable
{
    uint words[];
} table;

// Persistent GPU Surface Interaction Clipmap (512x513 RGBA16F; rows 0..511 = data, row 512 = metadata).
// Bound in hit set (set 4, binding 5) with a 1x1 black dummy fallback whenever inactive.
layout(set = 4, binding = 5) uniform sampler2D surface_sim;

invariant gl_Position;

layout(location = 0) out vec3 v_world_pos;
layout(location = 1) out vec3 v_world_normal;
layout(location = 2) out vec4 v_color_kind;
layout(location = 3) out vec2 v_uv;
layout(location = 4) flat out uint v_mat_id;
layout(location = 5) flat out uint v_pt_flags;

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

vec3 safe_vscale(vec3 s)
{
    return vec3(
        s.x != 0.0 ? s.x : 1.0,
        s.y != 0.0 ? s.y : 1.0,
        s.z != 0.0 ? s.z : 1.0);
}

void main()
{
    uint corner_idx = uint(gl_VertexIndex);
    uint prim = corner_idx / 3u;
    uint vidx = table.words[cc.chunk_meta.x + corner_idx];
    uint p_at = cc.chunk_meta.y + vidx * 3u;
    uint a_at = cc.chunk_meta.z + vidx * 6u;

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

    // Hardware-instanced rigid transform (s * R, row-major 3x4) & per-instance packed_tint from HitTable
    vec3 wpos = lpos;
    vec3 wnorm = lnorm;
    vec3 mod_rgb = vec3(tint_rg.x, tint_rg.y, tint_bk.x);
    float inst_alpha = tint_bk.y;
    if (cc.extra.w != 0u)
    {
        uint inst_at = cc.extra.w + uint(gl_InstanceIndex) * 16u;
        vec4 r0 = uintBitsToFloat(uvec4(
            table.words[inst_at + 0u], table.words[inst_at + 1u],
            table.words[inst_at + 2u], table.words[inst_at + 3u]));
        vec4 r1 = uintBitsToFloat(uvec4(
            table.words[inst_at + 4u], table.words[inst_at + 5u],
            table.words[inst_at + 6u], table.words[inst_at + 7u]));
        vec4 r2 = uintBitsToFloat(uvec4(
            table.words[inst_at + 8u], table.words[inst_at + 9u],
            table.words[inst_at + 10u], table.words[inst_at + 11u]));
        uint proto_flags = table.words[inst_at + 13u];
        uint proto_id = proto_flags & 0xFFu;
        uint tier = (proto_flags >> 8u) & 3u;
        bool is_grass = (proto_id < 6u);

        // Zero-popping continuous per-frame radial distance height-grow around live camera eye.
        // Uses instance translation (r0.w, r1.w) so every vertex of a patch grows uniformly without tearing.
        // Every tier satisfies R_SCATTER - ANCHOR_HYST (1.60) > R_ZERO -> mathematically 0% pop-in!
        vec3 inst_pos = vec3(r0.w, r1.w, r2.w);
        float cam_d = length(inst_pos.xy - cc.cam_eye_time.xy);
        float grow;
        if (tier == 0u)
            grow = smoothstep(18.00, 12.50, cam_d);      // Tier 0: Coarse persistent grass (54.9m -> 38.1m)
        else if (tier == 1u)
            grow = smoothstep(7.80, 5.00, cam_d);        // Tier 1: Fine infill grass (23.8m -> 15.2m)
        else if (tier == 2u)
            grow = smoothstep(7.60, 5.00, cam_d);        // Tier 2: Fine stones / shells (23.2m -> 15.2m)
        else
            grow = smoothstep(11.50, 7.80, cam_d);       // Tier 3: Coarse scree (35.1m -> 23.8m)

        if (grow <= 0.001)
        {
            gl_Position = vec4(0.0, 0.0, 0.0, -1.0);
            v_world_pos = inst_pos;
            v_world_normal = vec3(0.0, 0.0, 1.0);
            v_color_kind = vec4(0.0);
            v_uv = vec2(0.0);
            v_mat_id = 4082u;
            v_pt_flags = cc.extra.x;
            return;
        }

        // Grow smoothly out of soil before rigid world transform (roots stay anchored at z ~ 0)
        lpos.z *= grow;
        lpos.xy *= mix(is_grass ? 0.45 : 0.35, 1.0, grow);

        // Persistent GPU Grass Trail Clipmap (Warthog tire ruts, Ghost hover wakes, Spartan boot trails,
        // grenade blast craters). Sampled at instance world XY with smooth 0..0.08 border fade and
        // strict v-clamping inside [0.5/513, 511.5/513] so row y=512 metadata is NEVER sampled.
        vec2 sim_bend = vec2(0.0);
        float sim_flatten = 0.0;
        float h = clamp(uv.x, 0.0, 1.0);
        float h_w = h * (0.45 + 0.55 * h);
        float grown_lz = lpos.z;
        if (is_grass && cc.surface_sim_meta.w > 0.5 && cc.surface_sim_meta.w < 1.5 && cc.surface_sim_meta.z > 0.0)
        {
            vec2 sim_uv = (inst_pos.xy - cc.surface_sim_meta.xy) * cc.surface_sim_meta.z;
            if (all(greaterThanEqual(sim_uv, vec2(0.0))) && all(lessThanEqual(sim_uv, vec2(1.0))))
            {
                vec2 bd = min(sim_uv, vec2(1.0) - sim_uv);
                float bt = clamp(min(bd.x, bd.y) * (1.0 / 0.08), 0.0, 1.0);
                float bw = bt * bt * bt * (bt * (bt * 6.0 - 15.0) + 10.0);
                if (bw > 1.0e-4)
                {
                    // C1 Hermite-filtered sample strictly inside data rows [0..511]
                    vec2 tc = clamp(sim_uv * 512.0 - 0.5, vec2(0.0), vec2(511.0));
                    vec2 ti = floor(tc);
                    vec2 tf = tc - ti;
                    vec2 ts = tf * tf * (3.0 - 2.0 * tf);
                    vec2 loc = (ti + ts + 0.5) * (1.0 / 512.0);
                    vec2 tex_uv = vec2(
                        clamp(loc.x, 0.5 / 512.0, 511.5 / 512.0),
                        clamp(loc.y * (512.0 / 513.0), 0.5 / 513.0, 511.5 / 513.0));
                    vec4 sim = textureLod(surface_sim, tex_uv, 0.0);
                    if (!any(isnan(sim)) && !any(isinf(sim)))
                    {
                        sim_flatten = clamp(sim.z * bw, 0.0, 1.0);
                        sim_bend = sim.xy * bw;
                        float blen = length(sim_bend);
                        if (blen > 1.0)
                            sim_bend /= blen;
                    }
                }
            }
            if (sim_flatten > 1.0e-3 && h_w > 1.0e-5)
                lpos.z *= mix(1.0, 0.24, sim_flatten * h_w);
        }

        vec4 lp4 = vec4(lpos, 1.0);
        wpos = vec3(dot(r0, lp4), dot(r1, lp4), dot(r2, lp4));

        // Rigid uniform-scale rotation preserves normals under mat3(xform) * lnorm followed by normalize
        vec3 wn = vec3(dot(r0.xyz, lnorm), dot(r1.xyz, lnorm), dot(r2.xyz, lnorm));
        wnorm = dot(wn, wn) > 1.0e-12 ? normalize(wn) : vec3(0.0, 0.0, 1.0);

        if (is_grass)
        {
            float flex = h * h;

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

            // Subtle organic travelling breeze + blade flutter (strictly rooted at h = 0; damped when flattened)
            float wind_amp = cc.fade_params.x * (1.0 - 0.82 * sim_flatten);
            if (wind_amp > 0.001 && flex > 1.0e-5)
            {
                float t = cc.cam_eye_time.w;
                vec2 wind_dir = vec2(0.82, -0.57);
                vec2 wind_perp = vec2(0.57, 0.82);
                float gust_phase = dot(wpos.xy, wind_dir) * 0.42 - t * 2.15;
                float gust = 0.55 + 0.45 * sin(gust_phase + 0.70 * sin(dot(wpos.xy, wind_perp) * 0.28 - t * 0.85));
                float flutter = sin(t * 3.40 + dot(inst_pos.xy, vec2(2.7, 1.9)) + dot(wpos.xy, vec2(5.1, -3.7)));
                float sway_len = (0.011 * gust + 0.0045 * flutter) * flex * grow * wind_amp;
                float cross_len = 0.0032 * cos(t * 2.60 + dot(wpos.xy, vec2(3.3, 4.1))) * flex * grow * wind_amp;
                wpos.xy += wind_dir * sway_len + wind_perp * cross_len;
                // Arc-length preservation: tips dip slightly as they lean so blades never stretch
                wpos.z -= 0.28 * abs(sway_len) * h;
            }

            // Live player boots + up to 3 nearest moving vehicles/bipeds grass bending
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
                                wpos.xy += dir * disp;
                                wpos.z -= disp * 0.68;
                                wnorm = normalize(wnorm + vec3(dir * (0.45 * strength), 0.15 * strength));
                            }
                        }
                    }
                }
            }
        }

        uint packed_tint = table.words[inst_at + 12u];
        if (packed_tint != 0u && packed_tint != 0xFFFFFFFFu)
        {
            vec4 inst_tint = unpackUnorm4x8(packed_tint);
            mod_rgb *= (inst_tint.rgb * 2.0);
            inst_alpha = inst_tint.a;
        }
    }

    uint mword = table.words[cc.chunk_meta.w + (prim >> 1u)];
    uint mat_id = (mword >> ((prim & 1u) << 4u)) & 0xFFFFu;

    vec4 clip = project_point(cc.proj, wpos);
    vec3 vscale = safe_vscale(draw.viewport_scale.xyz);
    vec2 m_shift = vec2(0.5 + draw.screen_offset, 0.5);

    vec3 pos_xyz = (clip.xyz * cc.sc_scale.xyz +
        ((cc.sc_offset.xyz + vec3(m_shift, 0.0)) - draw.viewport_offset.xyz) * clip.w) / vscale;

    float z_rev = clip.w - pos_xyz.z;
    if (cc.sc_scale.z == vscale.z && cc.sc_offset.z == draw.viewport_offset.z)
    {
        vec4 row = cc.proj[3] - cc.proj[2];
        z_rev = dot(wpos, row.xyz) + row.w;
    }
    z_rev += draw.depth_bias * clip.w;

    vec4 pos = vec4(pos_xyz.xy, z_rev, clip.w);
    if (!(abs(pos.w) > 0.0))
        pos = vec4(0.0, 0.0, 0.0, -1.0);
    pos.y = -pos.y;
    gl_Position = pos;

    v_world_pos = wpos;
    v_world_normal = wnorm;
    v_color_kind = vec4(mod_rgb, inst_alpha);
    v_uv = uv;
    v_mat_id = mat_id;
    v_pt_flags = cc.extra.x;
}
