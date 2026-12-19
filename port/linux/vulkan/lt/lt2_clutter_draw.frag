#version 460

// LT2_CLUTTER_DRAW.FRAG
//
// Wave 3D: D3D8-free Mode 2 (HALO_PT_VISBUF=1) 4-MRT PT-native G-buffer fragment shader for
// 3D opaque micro-clutter (pebbles, shells, scree, and tapered curved grass tufts).
// Reads cam_eye directly from ClutterMode2UBO (zero WorldBlock/D3D8 UBOs) and emits exact
// channel-aligned DI_SURF + PT_MAT outputs matching lt/terrain_clutter.frag & lt/pt_eval_surface.glsl.

layout(early_fragment_tests) in;

layout(set = 0, binding = 0, std140) uniform ClutterMode2UBO
{
    vec4 world_to_clip[4];
    vec4 prev_world_to_clip[4];
    vec4 frustum[6];
    vec4 cam_eye_time;           // xyz = live camera eye (world), w = monotonic wind time (seconds)
    vec4 bend_spheres[4];
    vec4 fade_params;            // x = biome wind amplitude, y = prev wind time (s), zw = TAA jitter (off_x, off_y)
    uvec4 trail_meta;            // x = trail base word, y = prev_valid (1 = motion valid)
    uvec4 proto_meta[12];
    uvec4 proto_extra[12];
    uvec4 global_meta;
} cc;

layout(location = 0) in vec3 v_world_pos;
layout(location = 1) in vec3 v_world_normal;
layout(location = 2) in vec4 v_color_kind;
layout(location = 3) in vec2 v_uv;
layout(location = 4) flat in uint v_mat_id;
layout(location = 5) flat in uint v_pt_flags;
layout(location = 6) in vec3 v_motion_curr;
layout(location = 7) in vec3 v_motion_prev;

layout(location = 0) out vec4 diffuse_albedo;
layout(location = 1) out vec4 emission;
layout(location = 2) out uvec4 inputs;
layout(location = 3) out uvec4 guides;

#define PT_SURF_FLAG_HAS_MAT 0x20u
#define GUIDES_MATERIAL_MARK 0x8000u
#define GUIDES_MOTION_FLIP   0x80008000u
#define GUIDES_MOTION_RANGE  0.25
// Dedicated non-zero 16-bit owner sentinel for wind-animated 3D grass blades (distinct from 0u static BSP,
// Halo object indices 1..2048, and 65535u first-person) so lt2_motion_resolve.frag & PT temporal reprojection
// consume exact per-blade wind motion vectors in guides.w while static clutter (rocks/shells/scree) stays 0u.
#define CLUTTER_GRASS_OWNER  0xFFFEu

vec2 octahedral_vec2(vec3 n)
{
    vec3 a = abs(n);
    vec2 folded = n.xy / max(a.x + a.y + a.z, 1.0e-24);
    vec2 flipped = (vec2(1.0) - abs(folded.yx)) * mix(vec2(-1.0), vec2(1.0), greaterThanEqual(folded, vec2(0.0)));
    return n.z < 0.0 ? flipped : folded;
}

uint octahedral(vec3 n)
{
    return packSnorm2x16(octahedral_vec2(n));
}

uint pt_pack_u10_rgb(vec3 c)
{
    uvec3 q = uvec3(clamp(round(sqrt(clamp(c, 0.0, 1.0)) * 1023.0), 0.0, 1023.0));
    return q.r | (q.g << 10u) | (q.b << 20u);
}

// Fast integer 3D hash returning [-1, 1] for stone mineral micro-grain (earth.comp h.id == 1u).
float clutter_hash3(ivec3 c)
{
    uvec3 r = uvec3(c) * uvec3(1597334677u, 3812015801u, 2798796415u);
    uint n = (r.x ^ r.y ^ r.z) * 2246822519u;
    n ^= n >> 15u;
    n *= 3266489917u;
    n ^= n >> 16u;
    return float(n) * 4.65661287e-10 - 1.0;
}

float clutter_noise3(vec3 p)
{
    ivec3 i = ivec3(floor(p));
    vec3 f = fract(p);
    vec3 u = f * f * (3.0 - 2.0 * f);
    float n000 = clutter_hash3(i);
    float n100 = clutter_hash3(i + ivec3(1, 0, 0));
    float n010 = clutter_hash3(i + ivec3(0, 1, 0));
    float n110 = clutter_hash3(i + ivec3(1, 1, 0));
    float n001 = clutter_hash3(i + ivec3(0, 0, 1));
    float n101 = clutter_hash3(i + ivec3(1, 0, 1));
    float n011 = clutter_hash3(i + ivec3(0, 1, 1));
    float n111 = clutter_hash3(i + ivec3(1, 1, 1));
    float nx00 = mix(n000, n100, u.x);
    float nx10 = mix(n010, n110, u.x);
    float nx01 = mix(n001, n101, u.x);
    float nx11 = mix(n011, n111, u.x);
    return mix(mix(nx00, nx10, u.y), mix(nx01, nx11, u.y), u.z);
}

void main()
{
    // Decode clutter kind cleanly from material id (4080=pebble/stone, 4081=shell, 4082=grass/straw, 4083=scree)
    bool is_grass = (v_mat_id == 4082u);
    bool is_shell = (v_mat_id == 4081u);
    bool is_scree = (v_mat_id == 4083u);

    vec3 n_in = dot(v_world_normal, v_world_normal) > 1.0e-8 ? normalize(v_world_normal) : vec3(0.0, 0.0, 1.0);
    vec3 to_cam = cc.cam_eye_time.xyz - v_world_pos;
    float depth = length(to_cam);
    vec3 V = to_cam / max(depth, 1.0e-6);

    vec3 raw_face = n_in;
    if (is_grass)
    {
        // Grass carries a smoothed upward-hemisphere canopy normal (not a triangle winding normal).
        // Never negate it downward into the soil on !gl_FrontFacing (which inverted n.z < 0 on ~35%
        // of blades and crushed direct sun + sky GI); keep it upward and gently tilt grazing blades
        // into the visible hemisphere toward V.
        float fv_g = dot(raw_face, V);
        if (fv_g < 0.08)
            raw_face = normalize(raw_face + V * (0.08 - fv_g));
    }
    else
    {
        // Closed CCW stones/shells: compute true geometric triangle face normal for shadow-ray origin bias
        // so smooth vertex normals leaning across facet ridges never launch sun shadow rays back into the stone.
        vec3 dpx = dFdx(v_world_pos);
        vec3 dpy = dFdy(v_world_pos);
        vec3 gfn = cross(dpx, dpy);
        float g2 = dot(gfn, gfn);
        if (g2 > 1.0e-18)
        {
            gfn *= inversesqrt(g2);
            if (dot(gfn, n_in) < 0.0)
                gfn = -gfn;
            raw_face = gfn;
        }
    }

    vec3 face = raw_face;
    float fv = dot(face, V);
    if (fv < 0.0)
        face = is_grass ? -face : normalize(face + V * (0.04 - fv));

    vec3 n = is_grass ? face : n_in;
    if (dot(n, face) < 0.0)
        n = face;
    float nv = dot(n, V);
    if (nv < 0.06)
        n = normalize(n + V * (0.06 - nv));
    if (dot(n, face) <= 0.0)
        n = face;

    // Physical per-primitive albedo & microfacet response
    vec3 albedo = v_color_kind.rgb;
    float roughness;
    vec3 f0;
    vec3 f90;
    bool two_sided = is_grass;
    bool foliage = is_grass;
    float foliage_trans = 0.0;

    if (is_grass)
    {
        // Curved grass blades & Astra straw-strawland sun-cured dry straw:
        //   v_uv.x          = root-to-tip height t [0..1]
        //   v_uv.y          = per-blade Astra grass.py dry straw weight [0..1]
        //   v_color_kind.a  = per-instance border / moisture / boulder-collar dryness [0..1]
        float h = clamp(v_uv.x, 0.0, 1.0);
        float blade_dry = clamp(v_uv.y, 0.0, 1.0);
        float inst_dry = clamp(v_color_kind.a, 0.0, 1.0);
        float dist_agg = smoothstep(6.0, 24.0, depth);

        // Smoothly cure remaining green blades inside dry borders / boulder collars toward
        // Astra's sun-bleached golden straw (sRGB [0.885, 0.717, 0.366] -> linear [0.45, 0.288, 0.068])
        // without double-tinting blades already cured in the prototype.
        float extra_dry = max(0.0, inst_dry - blade_dry) * smoothstep(0.06, 0.85, inst_dry);
        float cure_w = clamp(extra_dry * mix(0.54, 1.0, h), 0.0, 0.90);
        if (cure_w > 0.001)
        {
            float st_var = clutter_noise3(v_world_pos * 18.0);
            float st_hue = clutter_noise3(v_world_pos * 42.0 + vec3(7.3, -4.1, 2.9));
            float st_val = 0.86 + 0.24 * (0.5 + 0.5 * st_var);
            vec3 straw_col = (vec3(0.45, 0.288, 0.068) + st_hue * vec3(0.042, 0.046, 0.028)) * st_val;
            straw_col *= mix(0.42, 1.24, h);
            albedo = mix(albedo, straw_col, cure_w);
        }

        float dry_total = clamp(max(blade_dry, inst_dry * 0.92), 0.0, 1.0);
        // Analytical root contact darkening grounds close-up blades into soil, gently relaxing at
        // mid-far distance so thinning blades match the aggregate terrain_pbr.glsl grass carpet.
        float root_ao = mix(mix(0.68, 1.0, smoothstep(0.0, 0.42, h)), 1.0, 0.28 * dist_agg);
        float tip_lift_near = mix(
            mix(0.96, 1.14, smoothstep(0.12, 0.95, h)),
            mix(0.94, 1.08, smoothstep(0.12, 0.95, h)),
            dry_total);
        // Converge mid/far blade luminance smoothly onto the aggregate terrain_pbr.glsl turf carpet
        // so thinning 3D blades never form a brighter foreground ring ahead of the player/Warthog.
        float tip_lift = mix(tip_lift_near, 0.94, 0.48 * dist_agg) * root_ao;
        // Live blades keep vibrant emerald backlit chlorophyll glow; dry straw shifts warmer/ochre so
        // thin-blade backlit sun scattering (pt_di_core.glsl) reads as warm golden amber, never neon green.
        vec3 live_tint = mix(vec3(0.96, 1.00, 0.92), vec3(1.06, 1.04, 0.90), h);
        vec3 dry_tint = mix(vec3(1.03, 0.94, 0.82), vec3(1.10, 0.97, 0.80), h);
        vec3 sun_tint = mix(mix(live_tint, dry_tint, dry_total), vec3(0.98, 1.00, 0.96), 0.35 * dist_agg);
        albedo = clamp(albedo * tip_lift * sun_tint, vec3(0.014), vec3(0.92));

        // Waxy live chlorophyll up close (0.44..0.54) vs fibrous matte sun-cured straw (0.68..0.78),
        // aggregating smoothly with distance (18..73m) toward the matte turf canopy BRDF so distant
        // blades match bare aggregate turf reflectance (r_share 0.76 -> 0.90) with zero bright/dark ring.
        float green_r = mix(0.54, 0.44, h);
        float straw_r = mix(0.78, 0.68, h);
        roughness = clamp(mix(green_r, straw_r, dry_total) + 0.38 * dist_agg, 0.44, 0.92);
        f0 = vec3(mix(mix(0.028, 0.018, dry_total), 0.010, dist_agg));
        f90 = vec3(mix(mix(0.32, 0.22, dry_total), 0.11, dist_agg));
        foliage_trans = mix(0.22, 0.06, dist_agg);
    }
    else if (is_shell)
    {
        // Sun-bleached scalloped shell chip with subtle pearlescent sheen
        float sheen = 0.90 + 0.16 * clamp(v_uv.x, 0.0, 1.0);
        albedo = clamp(albedo * sheen, vec3(0.04), vec3(0.94));
        roughness = 0.46;
        f0 = vec3(0.045);
        f90 = vec3(0.72);
    }
    else
    {
        // Weathered mineral scree stones & pebbles (earth.comp h.id == 1u):
        // Bright warm sunlit sandstone/limestone top faces with dusty collar & quartz micro-flecks.
        const mat3 STONE_ROT = mat3(0.36, 0.48, -0.80, -0.80, 0.60, 0.0, 0.48, 0.64, 0.60);
        vec3 sp = STONE_ROT * v_world_pos;
        float dist_aa = 1.0 - smoothstep(4.0, 12.0, depth);
        float broad = clutter_noise3(sp * 145.0) * dist_aa;
        float fleck = clutter_noise3(sp * 420.0 + vec3(11.7, -5.3, 8.1)) * dist_aa;
        float h = clamp(v_uv.x, 0.0, 1.0);
        float exposed = smoothstep(0.04, 0.30, h + 0.05 * broad);
        float up_dust = smoothstep(0.35, 0.92, raw_face.z);
        float quartz = smoothstep(0.38, 0.86, fleck + 0.35 * broad) * dist_aa;
        float bedding = dot(v_world_pos, vec3(75.0, -178.0, 645.0)) + 0.72 * broad;
        float vein = pow(max(cos(bedding), 0.0), 8.0) * (1.0 - smoothstep(1.4, 5.0, depth));

        // Preserve warm sun-bleached canyon rock brightness (no dark crushing) + pale dusty top film
        float dust_w = clamp(v_color_kind.a, 0.0, 0.65);
        vec3 rock_col = albedo * (1.00 + 0.09 * broad + 0.10 * fleck + 0.10 * vein + 0.18 * quartz);
        vec3 dusty_col = albedo * vec3(1.12, 1.08, 1.03) + vec3(0.032, 0.024, 0.015);
        albedo = mix(dusty_col, rock_col, exposed);
        albedo = mix(albedo, dusty_col, up_dust * (is_scree ? 0.12 : clamp(0.22 + 0.28 * dust_w, 0.22, 0.44)));
        albedo = clamp(albedo, vec3(0.030), is_scree ? vec3(0.68) : vec3(0.92));

        float base_r = is_scree ? 0.84 : 0.82;
        roughness = mix(0.88, clamp(base_r + 0.045 * broad - 0.045 * quartz - 0.030 * vein, 0.78, 0.88), exposed);
        f0 = vec3(mix(0.024, 0.032 + 0.005 * quartz, exposed));
        f90 = vec3(is_scree ? 0.28 : 0.34);
    }

    // Exact per-blade wind + camera screen-space motion vector for swaying 3D grass matching
    // pt_eval_surface.glsl (primary_motion_word) & material_draw.frag bit-for-bit.
    // Static clutter (pebbles, shells, scree) keeps motion_w = 0u and owner = 0u for analytical BSP reprojection.
    uint motion_w = 0u;
    if (is_grass && cc.trail_meta.y != 0u && v_motion_curr.z > 0.0 && v_motion_prev.z > 0.0)
    {
        vec2 now = v_motion_curr.xy / v_motion_curr.z;
        vec2 before = v_motion_prev.xy / v_motion_prev.z;
        vec2 moved = (now - before) * vec2(0.5 / GUIDES_MOTION_RANGE, -0.5 / GUIDES_MOTION_RANGE);
        vec2 sz = abs(moved);
        if (!any(isnan(moved)) && !any(isinf(moved)) && max(sz.x, sz.y) <= 1.0)
            motion_w = packSnorm2x16(moved) ^ GUIDES_MOTION_FLIP;
    }
    uint out_owner = (is_grass && motion_w != 0u) ? CLUTTER_GRASS_OWNER : 0u;

    bool playable = (v_pt_flags & 1u) != 0u;
    bool rough_spec_fold_on = (v_pt_flags & 2u) != 0u;
    bool glossy_s = any(greaterThan(max(f0, f90), vec3(0.0)));
    float f0_peak = max(f0.r, max(f0.g, f0.b));
    bool rough_fold = glossy_s && rough_spec_fold_on && playable && roughness >= 0.65 && f0_peak < 0.25;
    bool spec_el = glossy_s && !rough_fold && roughness >= 0.045;
    bool has_mat = (out_owner != 0u) || glossy_s || foliage || (motion_w != 0u);

    uint gz_key = GUIDES_MATERIAL_MARK | ((v_mat_id + 1u) & 0x3FFFu);
    uint mat_tag = ((gz_key ^ (gz_key >> 7u)) & 0x1Fu) |
        (has_mat ? PT_SURF_FLAG_HAS_MAT : 0u) | (spec_el ? 0x40u : 0u);
    uint rough8 = uint(clamp(round(roughness * 255.0), 0.0, 255.0));
    uint ts_bit = two_sided ? 0x8000u : 0u;
    uint b16 = packSnorm4x8(vec4(octahedral_vec2(n), 0.0, 0.0)) & 0xFFFFu;

    // Shared zero-VRAM G-buffer encoding (coordinated with pt_eval_surface.glsl & lt2_pt_wf_layout.glsl):
    //   foliage (3D grass blades, 0.24 near -> 0.10 far transmitted share): in [0.51..0.75]
    //   opaque clutter (pebbles, shells, scree): 0.75
    float diffuse_a = foliage
        ? clamp(0.75 - 0.48 * clamp(foliage_trans, 0.0, 0.50), 0.51, 0.75)
        : 0.75;
    diffuse_albedo = vec4(albedo, diffuse_a);
    emission = vec4(0.0, 0.0, 0.0, 1.0);
    inputs = uvec4(octahedral(raw_face), mat_tag | (rough8 << 7u) | ts_bit | (b16 << 16u),
        floatBitsToUint(depth), out_owner);
    if (has_mat)
    {
        uint nx = octahedral(n);
        uint f0_w = pt_pack_u10_rgb(f0) | (foliage ? (1u << 30u) : 0u) | (1u << 31u);
        uint f90_w = pt_pack_u10_rgb(f90) | (two_sided ? (1u << 30u) : 0u);
        guides = uvec4(nx, f0_w, f90_w, motion_w);
    }
    else
    {
        guides = uvec4(0u);
    }
}
