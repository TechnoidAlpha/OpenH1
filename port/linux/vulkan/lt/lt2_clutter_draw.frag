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
layout(location = 8) flat in uvec2 v_ground_meta;

const uint BIOME_BEACH    = 0u;
const uint BIOME_DESERT   = 1u;
const uint BIOME_FOREST   = 2u;
const uint BIOME_SNOW     = 3u;
const uint BIOME_VOLCANIC = 4u;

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

    uint biome = cc.global_meta.z;
    uint proto_id = v_ground_meta.y;
    bool has_soil = (v_ground_meta.x != 0u);
    vec4 soil_pk = has_soil ? unpackUnorm4x8(v_ground_meta.x) : vec4(0.0);
    vec3 soil_lin = soil_pk.rgb * soil_pk.rgb;
    float ctx_w = soil_pk.a;
    float h = clamp(v_uv.x, 0.0, 1.0);

    if (is_grass)
    {
        // Curved grass blades, coastal dune grass, desert sagebrush scrub & woodland ferns:
        //   v_uv.x          = root-to-tip height t [0..1]
        //   v_uv.y          = per-blade dry straw weight [0..1]
        //   v_color_kind.a  = per-instance border / moisture / boulder-collar dryness [0..1]
        float blade_dry = clamp(v_uv.y, 0.0, 1.0);
        float inst_dry = clamp(v_color_kind.a, 0.0, 1.0);
        float dist_agg = smoothstep(6.0, 24.0, depth);
        bool is_desert_scrub = (biome == BIOME_DESERT && proto_id == 2u);
        bool is_forest_fern  = (biome == BIOME_FOREST && (proto_id == 2u || proto_id == 4u));

        // Smoothly cure remaining green blades inside dry borders / boulder collars toward
        // Bungie-faithful sun-warmed golden canyon straw without double-tinting cured scrub or forest ferns.
        float extra_dry = (is_forest_fern || is_desert_scrub) ? 0.0 :
            (max(0.0, inst_dry - blade_dry) * smoothstep(0.06, 0.85, inst_dry));
        float cure_w = clamp(extra_dry * mix(0.54, 1.0, h), 0.0, 0.88);
        if (cure_w > 0.001)
        {
            float st_var = clutter_noise3(v_world_pos * 18.0);
            float st_hue = clutter_noise3(v_world_pos * 42.0 + vec3(7.3, -4.1, 2.9));
            float st_val = 0.84 + 0.22 * (0.5 + 0.5 * st_var);
            vec3 straw_col = (vec3(0.36, 0.235, 0.058) + st_hue * vec3(0.032, 0.034, 0.020)) * st_val;
            straw_col *= mix(0.46, 1.06, h);
            albedo = mix(albedo, straw_col, cure_w);
        }

        // Wave 53.5B: Bungie Halo CE wild-meadow palette anchoring & seamless turf value lock.
        // Ground roots deeply into dark recessed thatch (soil_lin * 0.64), and harmonize mid/far
        // proto 3 meadow mats tightly to underlying soil_lin luminance & earthy olive warmth so
        // 15-40m hillsides read as one continuous undulating meadow instead of pale polka-dot stars!
        bool is_macro_tuft = (proto_id == 3u);
        float dist_far = smoothstep(10.0, 36.0, depth);
        float dry_total = clamp(max(blade_dry, inst_dry * 0.92), 0.0, 1.0);
        float tip_curve = smoothstep(0.14, 0.95, h);

        if (has_soil)
        {
            float root_ground = 1.0 - smoothstep(0.0, 0.42, h);
            float base_blend = is_macro_tuft ? 0.88 : ((biome == BIOME_DESERT) ? 0.84 : 0.74);
            albedo = mix(albedo, soil_lin * 0.68, root_ground * base_blend);

            vec3 turf_target = (biome == BIOME_DESERT)
                ? (soil_lin * mix(vec3(0.80, 0.88, 0.64), vec3(0.98, 1.01, 0.72), tip_curve))
                : (soil_lin * mix(vec3(0.78, 0.86, 0.68), vec3(1.00, 1.04, 0.78), tip_curve));
            if (is_macro_tuft)
            {
                float macro_soil_w = (biome == BIOME_DESERT)
                    ? mix(0.74, 0.90, dist_far)
                    : mix(0.64, 0.86, dist_far);
                albedo = mix(albedo, turf_target, macro_soil_w);
            }
            else if (!is_desert_scrub && !is_forest_fern)
            {
                float near_soil_w = ((biome == BIOME_DESERT)
                    ? mix(0.56, 0.84, dist_far)
                    : mix(0.26, 0.62, dist_far)) * (1.0 - 0.30 * dry_total);
                albedo = mix(albedo, turf_target, near_soil_w);
            }
        }

        // Shadowed thatch root AO rising smoothly to sun-warmed tips (restrained tip lift avoids
        // double-brightening prototype vertex lum_prof and eliminates pale sage tip blowout!)
        float root_ao_near = mix(0.50, 1.0, smoothstep(0.0, 0.42, h));
        float root_ao_far  = mix(0.58, 1.0, smoothstep(0.0, 0.40, h));
        float root_ao = mix(root_ao_near, root_ao_far, dist_far);

        float tip_lift_near = is_forest_fern
            ? mix(0.88, 1.06, tip_curve)
            : mix(
                mix(0.88, 1.02, tip_curve),
                mix(0.86, 0.98, tip_curve),
                dry_total);
        float tip_lift_far = mix(0.84, 0.98, tip_curve);
        float tip_lift = mix(tip_lift_near, tip_lift_far, is_macro_tuft ? mix(0.55, 1.0, dist_far) : (0.50 * dist_far)) * root_ao;

        // Earthy Halo CE olive-chlorophyll base -> warm sun-kissed olive-gold tips (low blue prevents chalky glare)
        vec3 live_tint = is_forest_fern
            ? mix(vec3(0.84, 0.96, 0.80), vec3(1.02, 1.08, 0.76), tip_curve)
            : ((biome == BIOME_DESERT)
                ? mix(vec3(0.86, 0.94, 0.68), vec3(1.00, 1.00, 0.68), tip_curve)
                : mix(vec3(0.84, 0.92, 0.76), vec3(1.04, 1.02, 0.74), tip_curve));
        vec3 dry_tint = mix(vec3(0.92, 0.82, 0.64), vec3(1.02, 0.88, 0.64), tip_curve);
        vec3 sun_tint = mix(mix(live_tint, dry_tint, dry_total), vec3(0.96, 0.98, 0.86), 0.28 * dist_far);
        albedo = albedo * tip_lift * sun_tint;

        // Tight value-lock to Bungie's underlying turf luminance so mid/far proto 3 mats and sunlit
        // Blood Gulch / coastal blades melt invisibly into the hill beneath them.
        if (has_soil && !is_desert_scrub)
        {
            float soil_luma = max(dot(soil_lin, vec3(0.2126, 0.7152, 0.0722)), 0.015);
            float alb_luma = dot(albedo, vec3(0.2126, 0.7152, 0.0722));
            float max_luma = is_macro_tuft
                ? (soil_luma * mix(0.66, 1.04, tip_curve))
                : ((biome == BIOME_DESERT)
                    ? (soil_luma * mix(0.74, 1.18, tip_curve))
                    : (soil_luma * mix(0.78, 1.34, tip_curve)));
            if (alb_luma > max_luma && alb_luma > 1.0e-5)
                albedo *= mix(1.0, max_luma / alb_luma, is_macro_tuft ? 0.88 : ((biome == BIOME_DESERT) ? 0.82 : 0.62));
        }
        albedo = clamp(albedo, vec3(0.012), vec3(0.76));

        // Physical waxy-matte ribbed cuticle BRDF (Wave 53.5B):
        //   - Realistic cuticle roughness (~0.62..0.88 near, 0.74..0.92 on proto 3 / far) eliminates
        //     blinding chalk-white GGX mirror glints on sunlit hills!
        //   - Modest chlorophyll-warmed f0 (<= 0.025) & olive-gold f90 (never neutral-white mirror sheets!)
        //   - Height-modulated backlit chlorophyll translucency for warm sunlit Halo meadow glow.
        float tip_trans = smoothstep(0.18, 0.92, h);
        float rib_micro = clutter_noise3(v_world_pos * 28.0) * (1.0 - smoothstep(4.0, 16.0, depth));
        if (is_desert_scrub)
        {
            // Woody-stemmed dry canyon sagebrush / arid scrub: matte fibrous cuticle
            roughness = clamp(mix(0.88, 0.74, h) + 0.03 * rib_micro + 0.08 * dist_agg, 0.72, 0.94);
            f0 = vec3(0.017, 0.016, 0.012) * mix(1.0, 0.65, dist_agg);
            f90 = mix(vec3(0.14, 0.13, 0.08), vec3(0.08, 0.08, 0.05), dist_agg);
            foliage_trans = mix(0.05, 0.14, tip_trans) * mix(1.0, 0.50, dist_far);
        }
        else if (is_forest_fern)
        {
            // Broad woodland fern / sedge rosettes: waxy-matte cuticle + emerald backlit translucency
            roughness = clamp(mix(0.76, 0.62, h) + 0.03 * rib_micro + 0.14 * dist_agg, 0.60, 0.90);
            f0 = vec3(0.022, 0.025, 0.017) * mix(1.0, 0.62, dist_agg);
            f90 = mix(vec3(0.20, 0.26, 0.11), vec3(0.12, 0.15, 0.07), dist_agg);
            foliage_trans = mix(0.12, 0.34, tip_trans) * mix(1.0, 0.60, dist_far);
        }
        else
        {
            float green_r = mix(0.84, 0.66, h) + 0.04 * rib_micro;
            float straw_r = mix(0.90, 0.76, h) + 0.03 * rib_micro;
            float macro_r_bias = is_macro_tuft ? 0.08 : 0.0;
            roughness = clamp(mix(green_r, straw_r, dry_total) + macro_r_bias + 0.14 * dist_far, 0.62, 0.92);

            float far_spec_t = max(dist_far, is_macro_tuft ? 0.58 : 0.0);
            float f0_s = mix(mix(0.022, 0.015, dry_total), 0.013, far_spec_t);
            f0 = vec3(f0_s * 0.96, f0_s * 1.02, f0_s * 0.78);

            vec3 f90_live  = vec3(0.18, 0.22, 0.09);
            vec3 f90_straw = vec3(0.18, 0.14, 0.06);
            vec3 f90_far   = vec3(0.11, 0.13, 0.06);
            f90 = mix(mix(f90_live, f90_straw, dry_total), f90_far, far_spec_t);

            float live_tr = mix(0.08, 0.30, tip_trans);
            float dry_tr  = mix(0.05, 0.16, tip_trans);
            foliage_trans = mix(live_tr, dry_tr, dry_total) * mix(1.0, 0.52, dist_far) *
                (is_macro_tuft ? 0.76 : 1.0);
        }
    }
    else if (biome == BIOME_SNOW)
    {
        float dist_aa = 1.0 - smoothstep(4.5, 13.0, depth);
        float micro = clutter_noise3(v_world_pos * 180.0) * dist_aa;
        float sparkle = smoothstep(0.52, 0.92, clutter_noise3(v_world_pos * 420.0 + vec3(5.1, -3.7, 2.3))) * dist_aa;
        float root_ground = 1.0 - smoothstep(0.0, 0.26, h);

        if (is_shell)
        {
            // Sharp crystalline faceted blue-white glacial ice shards (mat 4081)
            float fresnel = pow(clamp(1.0 - max(dot(n, V), 0.0), 0.0, 1.0), 2.5);
            vec3 ice_rim = vec3(0.68, 0.88, 0.98);
            vec3 ice_col = albedo * (0.94 + 0.10 * micro) + vec3(0.05, 0.09, 0.12) * sparkle;
            ice_col = mix(ice_col, ice_rim, 0.32 * fresnel);
            if (has_soil)
                ice_col = mix(ice_col, mix(soil_lin, vec3(0.62, 0.76, 0.88), 0.35), root_ground * 0.48);
            float root_ao = mix(0.78, 1.0, smoothstep(0.0, 0.28, h));
            albedo = clamp(ice_col * root_ao, vec3(0.18, 0.28, 0.38), vec3(0.95));
            roughness = clamp(mix(0.30, 0.14, smoothstep(0.12, 0.88, h)) - 0.04 * sparkle, 0.12, 0.36);
            f0 = vec3(0.038, 0.046, 0.056);
            f90 = vec3(0.76, 0.88, 0.96);
        }
        else if (is_scree)
        {
            // Frost-rimed dark alpine slate talus scree (mat 4083, rock/slope margins only)
            float up_frost = smoothstep(0.42, 0.88, raw_face.z) * clamp(0.45 + 0.55 * ctx_w + 0.28 * micro, 0.0, 1.0);
            vec3 slate_col = albedo * (0.96 + 0.14 * micro);
            vec3 frost_col = vec3(0.64, 0.74, 0.86) + vec3(0.08) * sparkle;
            vec3 col = mix(slate_col, frost_col, up_frost * 0.68);
            if (has_soil)
                col = mix(col, soil_lin * 0.88, root_ground * 0.50);
            float root_ao = mix(0.68, 1.0, smoothstep(0.0, 0.30, h));
            albedo = clamp(col * root_ao, vec3(0.04), vec3(0.88));
            roughness = clamp(mix(0.84, 0.46, up_frost * 0.75) - 0.05 * sparkle, 0.40, 0.88);
            f0 = vec3(mix(0.032, 0.044, up_frost));
            f90 = vec3(mix(0.32, 0.54, up_frost));
        }
        else
        {
            // Wind-sculpted sastrugi snow/ice crust ridges (mat 4080): melt cleanly at base,
            // crisp sunlit icy windward crest & cool shadow crease so ridges read from 1..35m
            vec3 snow_base = has_soil ? mix(albedo, soil_lin * 0.98, 0.48) : albedo;
            vec3 crest_col = albedo * vec3(1.02, 1.05, 1.08) + vec3(0.05, 0.07, 0.10) * sparkle;
            vec3 col = mix(snow_base, crest_col, smoothstep(0.16, 0.82, h));
            if (has_soil)
                col = mix(col, soil_lin, root_ground * 0.66);
            float root_ao = mix(0.78, 1.0, smoothstep(0.0, 0.30, h));
            albedo = clamp(col * root_ao, vec3(0.28, 0.36, 0.46), vec3(0.96));
            float glaze = smoothstep(0.38, 0.92, h);
            roughness = clamp(mix(0.72, 0.30, glaze) - 0.06 * sparkle, 0.26, 0.78);
            f0 = vec3(mix(0.028, 0.046, glaze));
            f90 = vec3(mix(0.36, 0.58, glaze));
        }
    }
    else if (biome == BIOME_VOLCANIC)
    {
        float dist_aa = 1.0 - smoothstep(4.5, 13.0, depth);
        float micro = clutter_noise3(v_world_pos * 190.0) * dist_aa;
        float root_ground = 1.0 - smoothstep(0.0, 0.25, h);
        float root_ao = mix(0.64, 1.0, smoothstep(0.0, 0.28, h));

        if (is_shell)
        {
            // Glassy fractured obsidian splinter (mat 4081)
            vec3 obs_col = albedo * (0.94 + 0.14 * micro);
            if (has_soil)
                obs_col = mix(obs_col, soil_lin * 0.90, root_ground * 0.42);
            albedo = clamp(obs_col * root_ao, vec3(0.022), vec3(0.24));
            roughness = clamp(mix(0.32, 0.16, smoothstep(0.18, 0.88, h)), 0.15, 0.36);
            f0 = vec3(0.052, 0.050, 0.058);
            f90 = vec3(0.68);
        }
        else
        {
            // Sharp angular pitted dark basalt shard & charred volcanic talus (mat 4080/4083)
            float up_ash = smoothstep(0.55, 0.94, raw_face.z) * (0.18 + 0.22 * (1.0 - ctx_w));
            vec3 ash_col = has_soil ? (soil_lin * 1.06) : vec3(0.11, 0.105, 0.11);
            vec3 col = albedo * (0.96 + 0.16 * micro);
            col = mix(col, ash_col, up_ash);
            if (has_soil)
                col = mix(col, soil_lin * 0.92, root_ground * 0.52);
            albedo = clamp(col * root_ao, vec3(0.024), vec3(0.36));
            roughness = clamp(mix(0.88, 0.76 + 0.08 * micro, smoothstep(0.12, 0.55, h)), 0.70, 0.92);
            f0 = vec3(0.036);
            f90 = vec3(0.34);
        }
    }
    else if (biome == BIOME_BEACH && is_shell)
    {
        // Sun-bleached scalloped coastal shell chip with pearlescent sheen + sand-rooted collar
        float sheen = 0.90 + 0.16 * h;
        vec3 col = albedo * sheen;
        float root_ground = 1.0 - smoothstep(0.0, 0.24, h);
        if (has_soil)
            col = mix(col, soil_lin * 0.96, root_ground * 0.45);
        float root_ao = mix(0.74, 1.0, smoothstep(0.0, 0.26, h));
        albedo = clamp(col * root_ao, vec3(0.04), vec3(0.94));
        roughness = mix(0.54, 0.40, h);
        f0 = vec3(0.048);
        f90 = vec3(0.72);
    }
    else if ((biome == BIOME_BEACH || biome == BIOME_FOREST) && is_scree)
    {
        // Weathered coastal driftwood (BEACH) or damp woodland bark/root chip (FOREST)
        float dist_aa = 1.0 - smoothstep(4.0, 12.0, depth);
        float grain = clutter_noise3(v_world_pos * vec3(120.0, 120.0, 320.0)) * dist_aa;
        float root_ground = 1.0 - smoothstep(0.0, 0.26, h);
        float root_ao = mix(0.66, 1.0, smoothstep(0.0, 0.28, h));
        vec3 col = albedo * (0.96 + 0.14 * grain);
        if (has_soil)
            col = mix(col, soil_lin * 0.92, root_ground * 0.52);
        albedo = clamp(col * root_ao, vec3(0.028), vec3(0.78));
        roughness = clamp(0.86 + 0.05 * grain - 0.16 * (biome == BIOME_BEACH ? ctx_w : 0.0), 0.62, 0.94);
        f0 = vec3(0.024);
        f90 = vec3(0.24);
    }
    else if (biome == BIOME_FOREST)
    {
        // Moss-capped woodland river stone (mat 4080): velvety upward-face emerald moss + damp flanks
        float dist_aa = 1.0 - smoothstep(4.0, 12.0, depth);
        float broad = clutter_noise3(v_world_pos * 135.0) * dist_aa;
        float root_ground = 1.0 - smoothstep(0.0, 0.26, h);
        float root_ao = mix(0.62, 1.0, smoothstep(0.0, 0.30, h));
        float up_moss = smoothstep(0.42, 0.88, raw_face.z) * clamp(0.42 + 0.58 * ctx_w + 0.28 * broad, 0.0, 1.0);
        vec3 rock_col = albedo * (0.94 + 0.14 * broad);
        vec3 moss_col = vec3(0.072, 0.148, 0.040) * (0.90 + 0.24 * broad);
        vec3 col = mix(rock_col, moss_col, up_moss * 0.78);
        if (has_soil)
            col = mix(col, soil_lin * 0.88, root_ground * 0.54);
        albedo = clamp(col * root_ao, vec3(0.022), vec3(0.64));
        roughness = clamp(mix(0.60 + 0.08 * broad, 0.91, up_moss), 0.50, 0.95);
        f0 = vec3(mix(0.036, 0.022, up_moss));
        f90 = vec3(mix(0.38, 0.22, up_moss));
    }
    else if (biome == BIOME_BEACH)
    {
        // Tide-worn coastal cobbles (mat 4080): physical shoreline wet-vs-dry roughness contrast
        float dist_aa = 1.0 - smoothstep(4.0, 12.0, depth);
        float grain = clutter_noise3(v_world_pos * 170.0) * dist_aa;
        float wet = clamp(ctx_w, 0.0, 1.0);
        float root_ground = 1.0 - smoothstep(0.0, 0.26, h);
        float root_ao = mix(0.72, 1.0, smoothstep(0.0, 0.28, h));
        vec3 col = albedo * (0.96 + 0.10 * grain) * mix(1.0, 0.68, wet);
        if (has_soil)
            col = mix(col, soil_lin * mix(0.98, 0.74, wet), root_ground * 0.52);
        albedo = clamp(col * root_ao, vec3(0.035), vec3(0.88));
        roughness = clamp(mix(0.76 + 0.06 * grain, 0.26 + 0.06 * grain, wet), 0.20, 0.86);
        f0 = vec3(mix(0.032, 0.048, wet));
        f90 = vec3(mix(0.36, 0.64, wet));
    }
    else
    {
        // Desert stratified angular canyon sandstone talus & gravel (mat 4080 / 4083):
        // Warm sunlit sandstone/limestone bedding, quartz micro-flecks & soil-rooted base collar.
        const mat3 STONE_ROT = mat3(0.36, 0.48, -0.80, -0.80, 0.60, 0.0, 0.48, 0.64, 0.60);
        vec3 sp = STONE_ROT * v_world_pos;
        float dist_aa = 1.0 - smoothstep(4.0, 12.0, depth);
        float broad = clutter_noise3(sp * 145.0) * dist_aa;
        float fleck = clutter_noise3(sp * 420.0 + vec3(11.7, -5.3, 8.1)) * dist_aa;
        float exposed = smoothstep(0.04, 0.30, h + 0.05 * broad);
        float up_dust = smoothstep(0.35, 0.92, raw_face.z);
        float quartz = smoothstep(0.38, 0.86, fleck + 0.35 * broad) * dist_aa;
        float bedding = dot(v_world_pos, vec3(75.0, -178.0, 645.0)) + 0.72 * broad;
        float vein = pow(max(cos(bedding), 0.0), 8.0) * (1.0 - smoothstep(1.4, 5.0, depth));

        float dust_w = clamp(v_color_kind.a, 0.0, 0.65);
        vec3 rock_col = albedo * (1.00 + 0.09 * broad + 0.10 * fleck + 0.10 * vein + 0.18 * quartz);
        vec3 dusty_col = albedo * vec3(1.12, 1.08, 1.03) + vec3(0.032, 0.024, 0.015);
        vec3 col = mix(dusty_col, rock_col, exposed);
        col = mix(col, dusty_col, up_dust * (is_scree ? 0.18 : clamp(0.22 + 0.28 * dust_w, 0.22, 0.44)));
        float root_ground = 1.0 - smoothstep(0.0, 0.22, h);
        if (has_soil)
            col = mix(col, soil_lin * 0.94, root_ground * 0.46);
        float root_ao = mix(0.58, 1.0, smoothstep(0.0, 0.28, h));
        albedo = clamp(col * root_ao, vec3(0.024), is_scree ? vec3(0.78) : vec3(0.92));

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
