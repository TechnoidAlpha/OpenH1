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

// Wave 60A/75C: Optional direct canonical guide & motion writes (storage images bound when fragmentStoresAndAtomics is active).
// Controlled by bits 2..6 of v_pt_flags (cc.global_meta.w):
//   bit 2 (4u)  = WRITE_REBLUR_GUIDE (8 B/px RG32_UINT canonical ReBLUR guide)
//   bit 3 (8u)  = WRITE_RR_GUIDES    (20 B/px DLSS-RR guides)
//   bit 4 (16u) = RR_CLEAN_GUIDES
//   bit 5 (32u) = RR_RESTIR_SPEC
//   bit 6 (64u) = WRITE_MOTION       (4 B/px RG16F final motion vectors)
layout(set = 0, binding = 6, rg32ui) uniform writeonly uimage2D out_reblur_guide;
layout(set = 0, binding = 7) uniform writeonly image2D out_rr_normal;
layout(set = 0, binding = 8) uniform writeonly image2D out_rr_diffuse;
layout(set = 0, binding = 9) uniform writeonly image2D out_rr_specular;
layout(set = 0, binding = 10) uniform writeonly image2D out_rr_depth;
layout(set = 0, binding = 11, rg16f) uniform writeonly image2D out_motion;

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
        // Wave 56B: Physical Halo 1 Chlorophyll Blade BRDF + Deep Root-to-Tip AO + Backlit SSS.
        //   v_uv.x          = root-to-tip height tip_t [0..1]
        //   v_uv.y          = per-blade dry straw weight [0..1]
        //   v_color_kind.a  = per-instance border / moisture / boulder-collar dryness [0..1]
        float blade_dry = clamp(v_uv.y, 0.0, 1.0);
        float inst_dry = clamp(v_color_kind.a, 0.0, 1.0);
        float dist_far = smoothstep(14.0, 40.0, depth);
        bool is_mid_carpet  = (proto_id == 2u);
        bool is_macro_tuft  = (proto_id == 3u);
        float tip_curve = smoothstep(0.10, 0.96, h);
        float dry_total = clamp(max(blade_dry * 0.75, inst_dry * 0.85), 0.0, 0.78);

        // Classic Halo 1 chlorophyll gradient modulated cleanly by Bungie's underlying BSP terrain soil_lin.
        // Wave 63C: On BIOME_DESERT (Blood Gulch), the blades of the bands where Bungie's ground texture
        // blends grass into dirt are yellow-olive; the scatter finds those bands at patch scale and
        // sends them as the instance's dryness (lt2_clutter_scatter.comp's bg_yellow). A lawn's
        // interior (inst_dry under 0.18) keeps its emerald. BIOME_FOREST & BIOME_BEACH stay untouched!
        float desert_yellow = 0.0;
        vec3 bio_body;
        vec3 bio_tip;
        if (biome == BIOME_FOREST)
        {
            bio_body = vec3(0.048, 0.188, 0.030);
            bio_tip  = vec3(0.118, 0.305, 0.046);
        }
        else if (biome == BIOME_BEACH)
        {
            bio_body = vec3(0.062, 0.195, 0.034);
            bio_tip  = vec3(0.145, 0.310, 0.050);
        }
        else /* BIOME_DESERT (Blood Gulch warm yellow-olive & muted canyon olive-green turf) */
        {
            desert_yellow = smoothstep(0.18, 0.46, inst_dry);
            vec3 bg_green_body = vec3(0.068, 0.182, 0.030);
            vec3 bg_green_tip  = vec3(0.155, 0.290, 0.044);
            vec3 bg_yel_body   = vec3(0.148, 0.142, 0.036);
            vec3 bg_yel_tip    = vec3(0.245, 0.220, 0.056);
            bio_body = mix(bg_green_body, bg_yel_body, desert_yellow);
            bio_tip  = mix(bg_green_tip,  bg_yel_tip,  desert_yellow);
        }

        // Preserve vertex chlorophyll variation while lifting desaturated vertices into biome-faithful turf
        float v_luma = max(dot(albedo, vec3(0.2126, 0.7152, 0.0722)), 0.015);
        float var_mul = clamp(v_luma / 0.135, 0.68, 1.32);
        vec3 emerald_grad = mix(bio_body, bio_tip, tip_curve) * var_mul;
        albedo = mix(albedo, emerald_grad, 0.62);

        if (has_soil)
        {
            // Modulate biome turf by Bungie's painted BSP terrain luminance & hue
            vec3 soil_chroma;
            vec3 turf_target;
            if (biome == BIOME_DESERT)
            {
                soil_chroma = vec3(
                    soil_lin.r * mix(0.72, 1.16, desert_yellow),
                    max(soil_lin.g * mix(1.18, 1.08, desert_yellow), soil_lin.r * mix(0.95, 0.88, desert_yellow)),
                    soil_lin.b * mix(0.65, 0.72, desert_yellow));
                turf_target = soil_chroma * mix(
                    mix(vec3(0.70, 0.98, 0.60), vec3(0.92, 0.90, 0.56), desert_yellow),
                    mix(vec3(1.16, 1.32, 0.68), vec3(1.30, 1.20, 0.62), desert_yellow),
                    tip_curve);
            }
            else
            {
                soil_chroma = vec3(
                    soil_lin.r * 0.72,
                    max(soil_lin.g * 1.18, soil_lin.r * 0.95),
                    soil_lin.b * 0.65);
                turf_target = soil_chroma * mix(vec3(0.70, 0.98, 0.60), vec3(1.16, 1.32, 0.68), tip_curve);
            }

            float soil_w = is_macro_tuft
                ? mix(0.46, 0.64, dist_far)
                : (is_mid_carpet
                    ? mix(0.36, 0.54, dist_far)
                    : mix(0.30, 0.48, dist_far));
            albedo = mix(albedo, turf_target, soil_w * (1.0 - 0.30 * dry_total));

            // Ground blade roots into deep shadowed humus matching terrain_pbr.glsl's turf bed
            float root_ground = 1.0 - smoothstep(0.0, 0.36, h);
            vec3 humus_scale = (biome == BIOME_DESERT)
                ? mix(vec3(0.30, 0.44, 0.22), vec3(0.44, 0.40, 0.20), desert_yellow)
                : vec3(0.30, 0.44, 0.22);
            vec3 dark_humus = mix(soil_lin * humus_scale, bio_body * 0.38, 0.55);
            albedo = mix(albedo, dark_humus, root_ground * (is_macro_tuft ? 0.62 : 0.50));
        }

        // Softly cure border / rock-collar blades toward warm sun-cured meadow straw (never chalk-tan)
        float extra_dry = max(0.0, inst_dry - blade_dry * 0.5) * smoothstep(0.08, 0.78, inst_dry);
        float cure_w = clamp(extra_dry * mix(0.42, 0.85, h), 0.0, 0.68);
        if (cure_w > 0.001)
        {
            float st_var = clutter_noise3(v_world_pos * 18.0);
            float st_val = 0.86 + 0.20 * (0.5 + 0.5 * st_var);
            vec3 straw_col = vec3(0.30, 0.22, 0.055) * st_val * mix(0.42, 1.12, h);
            albedo = mix(albedo, straw_col, cure_w);
        }

        // Deep physical root-to-tip canopy AO (0.18 at dark soil roots -> 1.00 at sunlit tips):
        // guarantees blades rise organically OUT of the darker shadowed turf bed (zero "stickers"!).
        float root_ao_near = mix(0.18, 1.00, smoothstep(0.0, 0.52, h));
        float root_ao_far  = mix(0.30, 1.00, smoothstep(0.0, 0.44, h));
        float root_ao = mix(root_ao_near, root_ao_far, dist_far);

        float tip_lift = mix(0.92, 1.24, tip_curve * tip_curve) * root_ao;
        float warm_tint_w = (biome == BIOME_DESERT)
            ? max(dry_total * 0.75, desert_yellow * 0.65)
            : (dry_total * 0.75);
        vec3 sun_tint = mix(
            mix(vec3(0.86, 1.04, 0.78), vec3(1.08, 1.16, 0.72), tip_curve),
            mix(vec3(0.96, 0.88, 0.64), vec3(1.06, 0.94, 0.64), tip_curve),
            warm_tint_w);
        albedo = albedo * tip_lift * sun_tint;

        // Generous ceiling anchored to soil_luma so sunlit tips stay genuinely brighter than the
        // darkened humus bed below while preventing neon over-exposure on bright maps.
        if (has_soil)
        {
            float soil_luma = max(dot(soil_lin, vec3(0.2126, 0.7152, 0.0722)), 0.020);
            float alb_luma = dot(albedo, vec3(0.2126, 0.7152, 0.0722));
            float max_luma = is_macro_tuft
                ? (soil_luma * mix(0.68, 1.28, tip_curve))
                : (soil_luma * mix(0.76, 1.62, tip_curve));
            if (alb_luma > max_luma && alb_luma > 1.0e-5)
                albedo *= mix(1.0, max_luma / alb_luma, is_macro_tuft ? 0.72 : 0.52);
        }
        albedo = clamp(albedo, vec3(0.008), vec3(0.68));

        // Living waxy-chlorophyll cuticle BRDF (Wave 56B):
        //   - Healthy living blade roughness (~0.48..0.74 near, 0.62..0.82 far) replaces dusty matte
        //     cardboard with crisp organic luster while restrained chlorophyll f0/f90 prevents white glare!
        //   - Rich tip-weighted chlorophyll translucency (foliage_trans in [0.14..0.44]) feeds pt_di_core.glsl's
        //     RT-shadow-gated backlit subsurface scattering!
        float tip_trans = smoothstep(0.12, 0.88, h);
        float rib_micro = clutter_noise3(v_world_pos * 28.0) * (1.0 - smoothstep(4.0, 16.0, depth));
        float green_r = mix(0.74, 0.48, h) + 0.04 * rib_micro;
        float straw_r = mix(0.84, 0.66, h) + 0.03 * rib_micro;
        float macro_r_bias = is_macro_tuft ? 0.12 : (is_mid_carpet ? 0.06 : 0.0);
        roughness = clamp(mix(green_r, straw_r, dry_total) + macro_r_bias + 0.14 * dist_far, 0.46, 0.86);

        float far_spec_t = max(dist_far, is_macro_tuft ? 0.55 : (is_mid_carpet ? 0.25 : 0.0));
        float f0_s = mix(mix(0.025, 0.017, dry_total), 0.015, far_spec_t);
        vec3 f0_hue = (biome == BIOME_DESERT)
            ? mix(vec3(0.90, 1.08, 0.72), vec3(1.06, 0.98, 0.68), desert_yellow)
            : vec3(0.90, 1.08, 0.72);
        f0 = f0_s * f0_hue;

        vec3 f90_live  = (biome == BIOME_DESERT)
            ? mix(vec3(0.19, 0.27, 0.10), vec3(0.22, 0.19, 0.08), desert_yellow)
            : vec3(0.19, 0.27, 0.10);
        vec3 f90_straw = vec3(0.20, 0.16, 0.07);
        vec3 f90_far   = (biome == BIOME_DESERT)
            ? mix(vec3(0.12, 0.16, 0.06), vec3(0.15, 0.13, 0.05), desert_yellow)
            : vec3(0.12, 0.16, 0.06);
        f90 = mix(mix(f90_live, f90_straw, dry_total), f90_far, far_spec_t);

        float live_tr = mix(0.14, 0.44, tip_trans);
        float dry_tr  = mix(0.08, 0.24, tip_trans);
        foliage_trans = mix(live_tr, dry_tr, dry_total) * mix(1.0, 0.60, dist_far) *
            (is_macro_tuft ? 0.78 : 1.0);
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
    else if (biome == BIOME_BEACH)
    {
        // Wave 63D: Astra dry-vs-wet waterline nacre shells & dark coastal mineral pebbles (zero extra taps!)
        const mat2 BEACH_SPIN = mat2(0.8, 0.6, -0.6, 0.8);
        float dist_aa = 1.0 - smoothstep(3.5, 11.5, depth);
        // Reconstruct live height above beach waterline from ctx_w (0..0.45 wu) or v_world_pos.z fallback
        float dz = has_soil ? ((1.0 - clamp(ctx_w, 0.0, 1.0)) * 0.45) : max(v_world_pos.z, 0.0);
        float wet = 0.0;
        float film = 0.0;
        if (dz < 0.32)
        {
            vec2 tp = v_world_pos.xy;
            float eddy = clutter_noise3(vec3((BEACH_SPIN * tp) * vec2(9.1, 3.8), 1.73));
            float tide = dz
                + 0.013 * clutter_noise3(vec3(tp * 1.37, 0.437))
                + 0.004 * clutter_noise3(vec3((BEACH_SPIN * tp) * 5.7, 1.13))
                + 0.004 * eddy;
            wet  = 1.0 - smoothstep(0.055, 0.215, tide);
            film = 1.0 - smoothstep(0.032, 0.118, tide + 0.004 * clutter_noise3(vec3(tp * 3.8, 2.71)) + 0.002 * eddy);
        }

        if (is_shell)
        {
            // Broken ribbed scalloped shell: warm coral-tan rib valleys, bleached-ivory crests,
            // subtle pearlescent nacre Fresnel sheen (dry) -> glossy thin-film wet surf reflection (wet).
            float rib_crest = clamp(v_uv.y, 0.0, 1.0);
            float stria = clutter_noise3(v_world_pos * 240.0) * dist_aa;
            float nv_s = clamp(dot(n, V), 0.0, 1.0);
            float nacre_fres = pow(1.0 - nv_s, 3.0);

            vec3 valley_tint = vec3(0.85, 0.77, 0.69);
            vec3 crest_tint  = vec3(1.06, 1.04, 1.00);
            vec3 col = albedo * mix(valley_tint, crest_tint, rib_crest) * (0.96 + 0.07 * stria);
            col *= mix(vec3(1.0), vec3(0.76, 0.78, 0.80), wet * 0.78);

            float root_ground = 1.0 - smoothstep(0.0, 0.18, h);
            if (has_soil)
                col = mix(col, soil_lin * mix(0.92, 0.46, wet), root_ground * 0.42);
            float root_ao = mix(0.74, 1.0, smoothstep(0.0, 0.22, h));
            albedo = clamp(col * root_ao, vec3(0.04), vec3(0.95));

            float dry_r = clamp(mix(0.46, 0.34, rib_crest * 0.65 + h * 0.35) + 0.03 * stria, 0.32, 0.50);
            float wet_r = mix(0.16, 0.085, film) + 0.015 * stria;
            roughness = clamp(mix(dry_r, wet_r, max(wet * 0.85, film)), 0.08, 0.52);

            vec3 dry_f0 = vec3(0.056, 0.054, 0.052) + vec3(0.008, 0.004, 0.010) * nacre_fres;
            f0 = mix(dry_f0, vec3(0.046, 0.048, 0.052), film);
            f90 = mix(vec3(0.78, 0.76, 0.74), vec3(0.95, 0.96, 0.98), max(wet * 0.65, film));
        }
        else
        {
            // Weathered dark coastal basalt / iron-stone / granite pebbles & gravel:
            // rock micro-grain normal perturbation, capillary wet darkening, glossy wet surf film.
            float grain = clutter_noise3(v_world_pos * 195.0) * dist_aa;
            float fleck = clutter_noise3(v_world_pos * 460.0 + vec3(7.3, -4.1, 2.9)) * dist_aa;
            if (dist_aa > 0.01)
            {
                vec3 gp = v_world_pos * 195.0;
                const float ge = 0.18;
                vec3 g = vec3(
                    clutter_noise3(gp + vec3(ge, 0.0, 0.0)) - grain,
                    clutter_noise3(gp + vec3(0.0, ge, 0.0)) - grain,
                    clutter_noise3(gp + vec3(0.0, 0.0, ge)) - grain);
                g -= n * dot(g, n);
                float bump_amp = mix(0.26, 0.08, max(wet, film)) * dist_aa;
                n = normalize(n - g * bump_amp);
                if (dot(n, face) < 0.15)
                    n = normalize(mix(face, n, 0.5));
            }

            float root_ground = 1.0 - smoothstep(0.0, 0.24, h);
            float root_ao = mix(0.68, 1.0, smoothstep(0.0, 0.28, h));
            vec3 col = albedo * (0.93 + 0.14 * grain + 0.08 * fleck);
            col *= mix(vec3(1.0), vec3(0.45, 0.49, 0.54), wet);
            col *= mix(vec3(1.0), vec3(0.84, 0.87, 0.90), film * 0.45);
            if (has_soil)
                col = mix(col, soil_lin * mix(0.88, 0.44, wet), root_ground * 0.44);
            albedo = clamp(col * root_ao, vec3(0.022), vec3(0.66));

            // A scanned stone (xgpu_vulkan_terrain.c's clutter_emit_scan_stone) carries its scan's
            // roughness as -uv.y, and its albedo pattern in the vertex colour
            float dry_r = (v_uv.y < 0.0)
                ? clamp(-v_uv.y + 0.04 * grain, 0.30, 0.97)
                : clamp(0.70 + 0.09 * grain + 0.04 * fleck - 0.08 * h, 0.58, 0.82);
            float wet_r = mix(0.20, 0.085, film) + 0.025 * grain;
            roughness = clamp(mix(dry_r, wet_r, max(wet * 0.88, film)), 0.08, 0.97);
            f0 = vec3(mix(0.034, mix(0.044, 0.052, film), max(wet, film)));
            f90 = vec3(mix(0.42, mix(0.84, 0.96, film), max(wet, film)));
        }
    }
    else if (biome == BIOME_FOREST && is_scree)
    {
        // Damp woodland bark/root chip (FOREST)
        float dist_aa = 1.0 - smoothstep(4.0, 12.0, depth);
        float grain = clutter_noise3(v_world_pos * vec3(120.0, 120.0, 320.0)) * dist_aa;
        float root_ground = 1.0 - smoothstep(0.0, 0.26, h);
        float root_ao = mix(0.66, 1.0, smoothstep(0.0, 0.28, h));
        vec3 col = albedo * (0.96 + 0.14 * grain);
        if (has_soil)
            col = mix(col, soil_lin * 0.92, root_ground * 0.52);
        albedo = clamp(col * root_ao, vec3(0.028), vec3(0.78));
        roughness = clamp(0.86 + 0.05 * grain, 0.62, 0.94);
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
    uint face_oct16 = octahedral(raw_face);
    diffuse_albedo = vec4(albedo, diffuse_a);
    emission = vec4(0.0, 0.0, 0.0, 1.0);
    inputs = uvec4(face_oct16, mat_tag | (rough8 << 7u) | ts_bit | (b16 << 16u),
        floatBitsToUint(depth), out_owner);
    uint f0_w = 0u;
    uint f90_w = 0u;
    if (has_mat)
    {
        uint nx = octahedral(n);
        f0_w = pt_pack_u10_rgb(f0) | (foliage ? (1u << 30u) : 0u) | (1u << 31u);
        f90_w = pt_pack_u10_rgb(f90) | (two_sided ? (1u << 30u) : 0u);
        guides = uvec4(nx, f0_w, f90_w, motion_w);
    }
    else
    {
        guides = uvec4(0u);
    }

    // Wave 60A: Keep canonical ReBLUR guide & DLSS-RR guides bit-exact across 3D terrain clutter pixels.
    if ((v_pt_flags & 4u) != 0u)
    {
        ivec2 pixel = ivec2(gl_FragCoord.xy);
        uint owner_tag5 = 0u;
        if (out_owner != 0u)
        {
            uint h_own = (out_owner ^ (out_owner >> 7u) ^ (out_owner >> 14u)) * 2654435761u;
            uint m_own = h_own >> 27u;
            owner_tag5 = 1u + (m_own >= 30u ? (m_own - 30u) : m_own);
        }
        uint rough4 = min((rough8 + 8u) >> 4u, 15u);
        bool px_has_spec = (out_owner == 0u)
            ? ((mat_tag & 0x60u) != 0u)
            : (((f0_w & 0x3FFFFFFFu) != 0u) || ((f90_w & 0x3FFFFFFFu) != 0u));
        uint guide_key = (packSnorm4x8(vec4(unpackSnorm2x16(face_oct16), 0.0, 0.0)) & 0xFFFFu) |
            ((mat_tag & 0x3Fu) << 16u) |
            (owner_tag5 << 22u) |
            (rough4 << 27u) |
            (px_has_spec ? 0x80000000u : 0u);
        imageStore(out_reblur_guide, pixel, uvec4(floatBitsToUint(depth), guide_key, 0u, 0u));
    }
    if ((v_pt_flags & 8u) != 0u)
    {
        ivec2 pixel = ivec2(gl_FragCoord.xy);
        bool restir_spec_on = (v_pt_flags & 32u) != 0u;
        float q_rough = float(rough8) * (1.0 / 255.0);
        bool spec_r_floor = restir_spec_on && glossy_s && q_rough >= 0.045;
        float eff_r = spec_r_floor ? max(q_rough, 0.10) : q_rough;
        float nr_w = clamp(playable ? eff_r : 1.0, 0.0, 1.0);
        vec3 rr_diff = clamp(albedo, 0.0, 1.0);
        vec3 gs = vec3(0.0);
        if (glossy_s)
        {
            float nv_rr = max(dot(n, V), 0.0);
            vec4 kr = nr_w * vec4(-1.0, -0.0275, -0.572, 0.022) + vec4(1.0, 0.0425, 1.04, -0.04);
            float ka = min(kr.x * kr.x, exp2(-9.28 * nv_rr)) * kr.x + kr.y;
            vec2 kab = vec2(-1.04, 1.04) * ka + kr.zw;
            gs = clamp(f0 * kab.x + f90 * kab.y, 0.0, 1.0);
        }
        // world_to_clip[3].xyz is Halo's positive-W perspective forward axis.
        vec3 cam_fwd = normalize(cc.world_to_clip[3].xyz);
        float z_view = max(dot((-V) * depth, cam_fwd), 1.0e-4);
        imageStore(out_rr_normal, pixel, vec4(n, nr_w));
        if ((v_pt_flags & 128u) == 0u)
            imageStore(out_rr_diffuse, pixel, vec4(rr_diff, 1.0));
        imageStore(out_rr_specular, pixel, vec4(gs, 1.0));
        imageStore(out_rr_depth, pixel, vec4(z_view, 0.0, 0.0, 0.0));
    }
    // Wave 75C: Direct RG16F motion vectors matching lt2_motion_resolve.frag bit-for-bit
    // for both wind-animated 3D grass blades and static micro-clutter (pebbles, shells, scree).
    if ((v_pt_flags & 64u) != 0u)
    {
        ivec2 pixel = ivec2(gl_FragCoord.xy);
        vec2 mv = vec2(0.0);
        if (cc.trail_meta.y != 0u)
        {
            vec3 mc, mp;
            if (is_grass)
            {
                mc = v_motion_curr;
                mp = v_motion_prev;
            }
            else
            {
                vec4 p4 = vec4(v_world_pos, 1.0);
                vec3 cv = vec3(
                    dot(cc.world_to_clip[0], p4),
                    dot(cc.world_to_clip[1], p4),
                    dot(cc.world_to_clip[3], p4));
                mc = vec3(
                    cv.x + cc.fade_params.z * cv.z,
                    -(cv.y + cc.fade_params.w * cv.z),
                    cv.z);
                mp = vec3(
                    dot(cc.prev_world_to_clip[0], p4),
                    dot(cc.prev_world_to_clip[1], p4),
                    dot(cc.prev_world_to_clip[3], p4));
            }
            if (mc.z > 0.0 && mp.z > 0.0)
            {
                vec2 now = mc.xy / mc.z;
                vec2 before = mp.xy / mp.z;
                vec2 d = (before - now) * vec2(0.5, -0.5);
                if (!any(isnan(d)) && !any(isinf(d)))
                    mv = d;
            }
        }
        imageStore(out_motion, pixel, vec4(mv, 0.0, 0.0));
    }
}
