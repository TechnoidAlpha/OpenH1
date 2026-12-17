// LT2_FOG_SIM.GLSL
//
// SOTA Path-Traced Interactive Volumetric Floor Fog shared helpers:
// - 128 x 128 x 16 world-locked 3D fluid/density field packed in a 4 x 4 slice atlas
//   (512 x 513 RGBA16F: y in [0, 512) holds 16 slices of 128x128 (vel.xyz, rho);
//   row y = 512 holds self-describing world-space metadata so every reader needs only
//   one image binding and zero changes to lt2_common.glsl).
// - Works in both LT2 compute shaders (LT2_COMMON_GLSL: texture2D + lt2_linear)
//   and fragment shaders (compose_pt.frag: sampler2D).
#ifndef LT2_FOG_SIM_GLSL
#define LT2_FOG_SIM_GLSL

#define FOG_SIM_NX 128
#define FOG_SIM_NY 128
#define FOG_SIM_NZ 16
#define FOG_SIM_TILES_X 4
#define FOG_SIM_TILES_Y 4
#define FOG_SIM_ATLAS_W 512
#define FOG_SIM_ATLAS_H 512
#define FOG_SIM_META_Y 512
#define FOG_SIM_TEX_H 513

#ifdef LT2_COMMON_GLSL
#define LT2_IMAGE_FOG_SIM (LT2_IMAGE_OWN_VOLUME + 7)
#define LT2_IMAGE_FOG_SIM_PREV LT2_IMAGE_VOLUME
#endif

struct FogSimMeta
{
    vec3 origin;
    float active_strength;
    float z_above;
    float inv_extent_xy;
    float inv_extent_z;
    vec4 plane;
    float fog_depth;
    vec2 cell_size;
    float sim_time;
    float density_scale;
};

float fog_sim_phase(vec3 view_dir, vec3 e0, vec3 e1)
{
    float lum = dot(max(e0, vec3(0.0)), vec3(0.2126, 0.7152, 0.0722));
    float e1_len = length(e1);
    if (!(lum > 1.0e-5) || !(e1_len > 1.0e-5))
        return 1.0;
    float dir_w = clamp(e1_len / (2.0 * lum), 0.0, 1.0);
    float cos_t = clamp(dot(view_dir, e1 / e1_len), -1.0, 1.0);
    const float g = 0.62;
    float denom = max(1.0 + g * g - 2.0 * g * cos_t, 0.04);
    float hg = (1.0 - g * g) / (denom * sqrt(denom));
    return mix(1.0, 0.55 * hg + 0.45, dir_w);
}

bool fog_sim_intersect_box(vec3 ro, vec3 rd, vec3 bmin, vec3 bmax, float t_max, out float t0, out float t1)
{
    vec3 inv_d = 1.0 / mix(rd, vec3(1.0e-8), lessThan(abs(rd), vec3(1.0e-8)));
    vec3 ta = (bmin - ro) * inv_d;
    vec3 tb = (bmax - ro) * inv_d;
    vec3 tlo = min(ta, tb);
    vec3 thi = max(ta, tb);
    t0 = max(max(tlo.x, max(tlo.y, tlo.z)), 0.0);
    t1 = min(min(thi.x, min(thi.y, thi.z)), t_max);
    return t1 > t0 + 1.0e-4;
}

float fog_sim_border_weight(vec3 uvw)
{
    vec2 d = min(uvw.xy, vec2(1.0) - uvw.xy);
    return smoothstep(0.0, 0.12, min(d.x, d.y));
}

float fog_sim_planar_cov_only(vec4 plane, float depth, vec2 planar_xy, vec3 eye, vec3 p, float z)
{
    float d = max(depth, 1.0e-6);
    float e = clamp((plane.w - dot(plane.xyz, eye)) / d, 0.0, 1.0);
    float h = (plane.w - dot(plane.xyz, p)) / d;
    float x0 = clamp(z / max(planar_xy.x, 1.0e-6) * 16.0 - 0.5, 0.0, 15.0);
    int i0 = int(floor(x0)), j0 = min(i0 + 1, 15);
    uint w0 = i0 < 8 ? (i0 < 4 ? 0x180b0300u : 0x7258402au) : (i0 < 12 ? 0xd5bfa78du : 0xfffcf4e7u);
    uint w1 = j0 < 8 ? (j0 < 4 ? 0x180b0300u : 0x7258402au) : (j0 < 12 ? 0xd5bfa78du : 0xfffcf4e7u);
    float r_z = mix(float((w0 >> ((i0 & 3) * 8)) & 255u),
        float((w1 >> ((j0 & 3) * 8)) & 255u), x0 - float(i0)) * (1.0 / 255.0);
    float x1 = clamp(h * 16.0 - 0.5, 0.0, 15.0);
    int i1 = int(floor(x1)), j1 = min(i1 + 1, 15);
    uint u0 = i1 < 8 ? (i1 < 4 ? 0x180b0300u : 0x7258402au) : (i1 < 12 ? 0xd5bfa78du : 0xfffcf4e7u);
    uint u1 = j1 < 8 ? (j1 < 4 ? 0x180b0300u : 0x7258402au) : (j1 < 12 ? 0xd5bfa78du : 0xfffcf4e7u);
    float r_h = mix(float((u0 >> ((i1 & 3) * 8)) & 255u),
        float((u1 >> ((j1 & 3) * 8)) & 255u), x1 - float(i1)) * (1.0 / 255.0);
    return clamp(planar_xy.y * r_z * (e + (1.0 - e) * r_h), 0.0, 1.0);
}

#ifdef LT2_COMMON_GLSL

bool lt2_fog_sim_active()
{
    return textureSize(lt2_float[LT2_IMAGE_FOG_SIM], 0).y == FOG_SIM_TEX_H;
}

FogSimMeta lt2_fog_sim_load_meta(int slot)
{
    FogSimMeta m;
    vec4 m0 = texelFetch(lt2_float[slot], ivec2(0, FOG_SIM_META_Y), 0);
    vec4 m1 = texelFetch(lt2_float[slot], ivec2(1, FOG_SIM_META_Y), 0);
    vec4 m2 = texelFetch(lt2_float[slot], ivec2(2, FOG_SIM_META_Y), 0);
    vec4 m3 = texelFetch(lt2_float[slot], ivec2(3, FOG_SIM_META_Y), 0);
    vec4 m4 = texelFetch(lt2_float[slot], ivec2(4, FOG_SIM_META_Y), 0);
    m.origin = m0.xyz + m1.xyz;
    m.active_strength = m0.w;
    m.z_above = m1.w;
    m.inv_extent_xy = m2.x;
    m.inv_extent_z = m2.y;
    m.plane = vec4(m3.xyz, m2.z + m2.w);
    m.fog_depth = m3.w;
    m.cell_size = m4.xy;
    m.sim_time = m4.z;
    m.density_scale = m4.w;
    return m;
}

vec4 lt2_fog_sim_sample_slot_uvw(int slot, vec3 uvw)
{
    vec2 loc = clamp(uvw.xy, vec2(0.5 / float(FOG_SIM_NX)), vec2(1.0 - 0.5 / float(FOG_SIM_NX)));
    float zf = clamp(uvw.z * float(FOG_SIM_NZ) - 0.5, 0.0, float(FOG_SIM_NZ - 1));
    int s0 = int(floor(zf));
    int s1 = min(s0 + 1, FOG_SIM_NZ - 1);
    float fz = zf - float(s0);
    vec2 uv0 = vec2((float(s0 & 3) + loc.x) * 0.25,
        (float(s0 >> 2) * float(FOG_SIM_NY) + loc.y * float(FOG_SIM_NY)) * (1.0 / float(FOG_SIM_TEX_H)));
    vec4 c0 = textureLod(sampler2D(lt2_float[slot], lt2_linear), uv0, 0.0);
    if (s1 == s0)
        return c0;
    vec2 uv1 = vec2((float(s1 & 3) + loc.x) * 0.25,
        (float(s1 >> 2) * float(FOG_SIM_NY) + loc.y * float(FOG_SIM_NY)) * (1.0 / float(FOG_SIM_TEX_H)));
    vec4 c1 = textureLod(sampler2D(lt2_float[slot], lt2_linear), uv1, 0.0);
    return mix(c0, c1, fz);
}

// Sample live 3D fluid fog density multiplier rho(p) at world position p.
// Smoothly blends back to resting density (1 below plane, 0 above) near the outer XY border.
float lt2_fog_sim_density(FogSimMeta m, vec3 p)
{
    vec3 uvw = vec3((p.xy - m.origin.xy) * m.inv_extent_xy, (p.z - m.origin.z) * m.inv_extent_z);
    float h = m.plane.w - dot(m.plane.xyz, p);
    float rest = smoothstep(-0.08 * max(m.fog_depth, 0.25), 0.14 * max(m.fog_depth, 0.25), h);
    if (uvw.z < 0.0)
        return rest;
    if (uvw.z > 1.0)
        return 0.0;
    if (any(lessThan(uvw.xy, vec2(0.0))) || any(greaterThan(uvw.xy, vec2(1.0))))
        return rest;
    float bw = fog_sim_border_weight(uvw);
    float rho = max(lt2_fog_sim_sample_slot_uvw(LT2_IMAGE_FOG_SIM, uvw).w, 0.0);
    return mix(rest, rho, bw);
}

// Sample shadowed PT air froxels (e0, e1, lamps) from LT2_VOLUME_GRID quarters 0 & 1 at (uv_xy, z).
void lt2_fog_sim_sample_air_grid(int vol_grid_slot, vec2 uv_xy, float z, float near, float far,
    out vec4 out_a, out vec4 out_b)
{
    const float W = 160.0;
    const float H = 90.0;
    const float D = 64.0;
    float slice = clamp(log2(max(z, near) / near) / log2(far / near) * D - 0.5, 0.0, D - 1.0);
    int z0 = int(floor(slice));
    int z1 = min(z0 + 1, 63);
    float fz = slice - float(z0);
    vec2 inv_sz = 1.0 / vec2(textureSize(lt2_float[vol_grid_slot], 0));
    float cx = clamp(uv_xy.x * W, 0.5, W - 0.5);
    float cy = clamp(uv_xy.y * H, 0.5, H - 0.5);
    float u0 = cx * inv_sz.x;
    float u1 = (W + cx) * inv_sz.x;
    float v0 = (float(z0) * H + cy) * inv_sz.y;
    float v1 = (float(z1) * H + cy) * inv_sz.y;
    vec4 a0 = textureLod(sampler2D(lt2_float[vol_grid_slot], lt2_linear), vec2(u0, v0), 0.0);
    vec4 b0 = textureLod(sampler2D(lt2_float[vol_grid_slot], lt2_linear), vec2(u1, v0), 0.0);
    if (z1 != z0)
    {
        vec4 a1 = textureLod(sampler2D(lt2_float[vol_grid_slot], lt2_linear), vec2(u0, v1), 0.0);
        vec4 b1 = textureLod(sampler2D(lt2_float[vol_grid_slot], lt2_linear), vec2(u1, v1), 0.0);
        out_a = mix(a0, a1, fz);
        out_b = mix(b0, b1, fz);
    }
    else
    {
        out_a = a0;
        out_b = b0;
    }
}

// Raymarched path-traced interactive planar floor fog integration (compute path).
// Replaces flat analytic planar fog inside the 3D fluid volume with spatially-varying
// transmittance and Henyey-Greenstein scattered shadowed air light.
void lt2_fog_sim_integrate(int vol_grid_slot, ivec2 pixel, vec3 eye, vec3 p, float z,
    vec4 plane, vec4 atmospheric, vec2 planar_xy, vec3 pln_col, vec3 open_light,
    vec3 tail_fog_ratio, out float out_T, out vec3 out_S)
{
    out_T = 1.0;
    out_S = vec3(0.0);
    FogSimMeta m = lt2_fog_sim_load_meta(LT2_IMAGE_FOG_SIM);
    if (!(m.active_strength > 0.5) || !(planar_xy.y > 1.0e-5))
    {
        float fp = fog_sim_planar_cov_only(plane, atmospheric.w, planar_xy, eye, p, z);
        out_T = 1.0 - fp;
        out_S = pln_col * fp * tail_fog_ratio;
        return;
    }
    vec3 ray_vec = p - eye;
    float dist = length(ray_vec);
    if (!(dist > 1.0e-4))
        return;
    vec3 v = ray_vec / dist;
    float z_per_t = z / dist;
    vec3 extent = vec3(1.0 / max(m.inv_extent_xy, 1.0e-5),
        1.0 / max(m.inv_extent_xy, 1.0e-5),
        1.0 / max(m.inv_extent_z, 1.0e-5));
    float t_enter, t_exit;
    if (!fog_sim_intersect_box(eye, v, m.origin, m.origin + extent, dist, t_enter, t_exit))
    {
        float fp = fog_sim_planar_cov_only(plane, atmospheric.w, planar_xy, eye, p, z);
        out_T = 1.0 - fp;
        out_S = pln_col * fp * tail_fog_ratio;
        return;
    }

    int last = 90 * 64;
    vec4 view = texelFetch(lt2_float[vol_grid_slot], ivec2(0, last), 0);
    vec4 clip = texelFetch(lt2_float[vol_grid_slot], ivec2(1, last), 0);
    float near = max(clip.x, 1.0e-4), far = max(clip.y, 2.0 * near);
    vec2 uv_xy = clamp((vec2(pixel) + 0.5 - view.xy) / max(view.zw - view.xy, vec2(1.0)), vec2(0.0), vec2(1.0));

    float open_lum = dot(max(open_light, vec3(0.0)), vec3(0.2126, 0.7152, 0.0722));
    bool indoor_only = open_lum < 1.0e-4;
    vec3 planar_albedo = indoor_only ? (pln_col / 0.22)
        : (pln_col / max(open_lum, max(pln_col.r, max(pln_col.g, pln_col.b))));

    float T = 1.0;
    vec3 S = vec3(0.0);
    float tau_prev = 0.0;
    if (t_enter > 1.0e-3)
    {
        vec3 p_ent = eye + v * t_enter;
        float z_ent = t_enter * z_per_t;
        float f_ent = fog_sim_planar_cov_only(plane, atmospheric.w, planar_xy, eye, p_ent, z_ent);
        tau_prev = -log(max(1.0 - f_ent, 1.0e-4));
        if (f_ent > 1.0e-4)
        {
            S += pln_col * f_ent * tail_fog_ratio;
            T *= (1.0 - f_ent);
        }
    }

    const int STEPS = 12;
    float ds = (t_exit - t_enter) / float(STEPS);
    float ign = fract(52.9829189 * fract(dot(vec2(pixel) + 0.5, vec2(0.06711056, 0.00583715))) +
        fract(m.sim_time * 0.61803399)) - 0.5;
    float sigma_plume_base = planar_xy.y / max(min(planar_xy.x * 0.40, 5.0), 0.9);
    vec3 carried_e0 = indoor_only ? vec3(0.08) : max(open_light * 0.35, vec3(0.02));
    vec3 carried_e1 = vec3(0.0);
    float carried_lamps = indoor_only ? 0.08 : 0.0;

    for (int i = 0; i < STEPS; ++i)
    {
        float t1 = t_enter + (float(i) + 1.0) * ds;
        float t_mid = clamp(t_enter + (float(i) + 0.5 + 0.85 * ign) * ds, t_enter, t_exit);
        vec3 p_end = eye + v * t1;
        float z_end = t1 * z_per_t;
        vec3 p_mid = eye + v * t_mid;
        float z_mid = t_mid * z_per_t;

        float f_end = fog_sim_planar_cov_only(plane, atmospheric.w, planar_xy, eye, p_end, z_end);
        float tau_end = -log(max(1.0 - f_end, 1.0e-4));
        float dtau_base = max(tau_end - tau_prev, 0.0);
        tau_prev = tau_end;

        float rho = lt2_fog_sim_density(m, p_mid);
        float h_mid = m.plane.w - dot(m.plane.xyz, p_mid);
        float dtau = dtau_base * rho;
        if (h_mid < 0.0 && rho > 0.02)
        {
            float up_taper = clamp(1.0 + h_mid / max(m.z_above, 0.25), 0.0, 1.0);
            dtau += sigma_plume_base * rho * up_taper * ds;
        }
        if (dtau > 1.0e-5)
        {
            vec4 air_a, air_b;
            lt2_fog_sim_sample_air_grid(vol_grid_slot, uv_xy, z_mid, near, far, air_a, air_b);
            if (air_a.a > 0.4)
            {
                carried_e0 = max(air_a.rgb, vec3(0.0));
                carried_e1 = air_b.rgb;
                float l = dot(carried_e0, vec3(0.2126, 0.7152, 0.0722));
                carried_lamps = clamp(air_b.a, 0.0, l);
            }
            float phase = fog_sim_phase(v, carried_e0, carried_e1);
            float e0_lum = dot(carried_e0, vec3(0.2126, 0.7152, 0.0722));
            vec3 L_in;
            if (indoor_only)
            {
                float base_l = max(carried_lamps, 0.075);
                if (base_l > 0.35)
                    base_l = 0.35 + 0.55 * (base_l - 0.35) / (base_l - 0.35 + 0.55);
                vec3 hue = e0_lum > 1.0e-4 ?
                    mix(vec3(1.0), clamp(carried_e0 / e0_lum, vec3(0.30), vec3(2.4)), 0.50) : vec3(1.0);
                L_in = planar_albedo * base_l * hue * phase;
            }
            else
            {
                float lamps = clamp(carried_lamps, 0.0, e0_lum);
                vec3 sky_e0 = e0_lum > 1.0e-5 ? carried_e0 * (1.0 - lamps / e0_lum) : vec3(0.0);
                vec3 lamp_hue = e0_lum > 1.0e-4 ?
                    mix(vec3(1.0), clamp(carried_e0 / e0_lum, vec3(0.35), vec3(2.2)), 0.38) : vec3(1.0);
                L_in = (pln_col * (sky_e0 / max(open_light, vec3(1.0e-6))) +
                    planar_albedo * lamps * lamp_hue) * phase;
            }
            L_in *= 1.0 + 0.16 * clamp(rho - 1.0, 0.0, 1.4);
            float step_T = exp(-dtau);
            S += T * max(L_in, vec3(0.0)) * (1.0 - step_T);
            T *= step_T;
            if (T < 0.005)
                break;
        }
    }

    if (t_exit < dist - 1.0e-3 && T > 0.005)
    {
        float f_final = fog_sim_planar_cov_only(plane, atmospheric.w, planar_xy, eye, p, z);
        float tau_final = -log(max(1.0 - f_final, 1.0e-4));
        float dtau_tail = max(tau_final - tau_prev, 0.0);
        if (dtau_tail > 1.0e-5)
        {
            float tail_T = exp(-dtau_tail);
            S += T * pln_col * tail_fog_ratio * (1.0 - tail_T);
            T *= tail_T;
        }
    }
    out_T = clamp(T, 0.0, 1.0);
    out_S = max(S, vec3(0.0));
}

#else

// Fragment-shader path (compose_pt.frag): uses combined sampler2D directly.
FogSimMeta fog_sim_load_meta_s2d(sampler2D fog_tex)
{
    FogSimMeta m;
    vec4 m0 = texelFetch(fog_tex, ivec2(0, FOG_SIM_META_Y), 0);
    vec4 m1 = texelFetch(fog_tex, ivec2(1, FOG_SIM_META_Y), 0);
    vec4 m2 = texelFetch(fog_tex, ivec2(2, FOG_SIM_META_Y), 0);
    vec4 m3 = texelFetch(fog_tex, ivec2(3, FOG_SIM_META_Y), 0);
    vec4 m4 = texelFetch(fog_tex, ivec2(4, FOG_SIM_META_Y), 0);
    m.origin = m0.xyz + m1.xyz;
    m.active_strength = m0.w;
    m.z_above = m1.w;
    m.inv_extent_xy = m2.x;
    m.inv_extent_z = m2.y;
    m.plane = vec4(m3.xyz, m2.z + m2.w);
    m.fog_depth = m3.w;
    m.cell_size = m4.xy;
    m.sim_time = m4.z;
    m.density_scale = m4.w;
    return m;
}

float fog_sim_density_s2d(sampler2D fog_tex, FogSimMeta m, vec3 p)
{
    vec3 uvw = vec3((p.xy - m.origin.xy) * m.inv_extent_xy, (p.z - m.origin.z) * m.inv_extent_z);
    float h = m.plane.w - dot(m.plane.xyz, p);
    float rest = smoothstep(-0.08 * max(m.fog_depth, 0.25), 0.14 * max(m.fog_depth, 0.25), h);
    if (uvw.z < 0.0)
        return rest;
    if (uvw.z > 1.0)
        return 0.0;
    if (any(lessThan(uvw.xy, vec2(0.0))) || any(greaterThan(uvw.xy, vec2(1.0))))
        return rest;
    float bw = fog_sim_border_weight(uvw);
    vec2 loc = clamp(uvw.xy, vec2(0.5 / float(FOG_SIM_NX)), vec2(1.0 - 0.5 / float(FOG_SIM_NX)));
    float zf = clamp(uvw.z * float(FOG_SIM_NZ) - 0.5, 0.0, float(FOG_SIM_NZ - 1));
    int s0 = int(floor(zf));
    int s1 = min(s0 + 1, FOG_SIM_NZ - 1);
    float fz = zf - float(s0);
    vec2 uv0 = vec2((float(s0 & 3) + loc.x) * 0.25,
        (float(s0 >> 2) * float(FOG_SIM_NY) + loc.y * float(FOG_SIM_NY)) * (1.0 / float(FOG_SIM_TEX_H)));
    float r0 = textureLod(fog_tex, uv0, 0.0).w;
    float rho = r0;
    if (s1 != s0)
    {
        vec2 uv1 = vec2((float(s1 & 3) + loc.x) * 0.25,
            (float(s1 >> 2) * float(FOG_SIM_NY) + loc.y * float(FOG_SIM_NY)) * (1.0 / float(FOG_SIM_TEX_H)));
        rho = mix(r0, textureLod(fog_tex, uv1, 0.0).w, fz);
    }
    return mix(rest, max(rho, 0.0), bw);
}

void fog_sim_sample_air_s2d(sampler2D grid_tex, vec2 uv_xy, float z, float near, float far,
    out vec4 out_a, out vec4 out_b)
{
    const float W = 160.0;
    const float H = 90.0;
    const float D = 64.0;
    float slice = clamp(log2(max(z, near) / near) / log2(far / near) * D - 0.5, 0.0, D - 1.0);
    int z0 = int(floor(slice));
    int z1 = min(z0 + 1, 63);
    float fz = slice - float(z0);
    vec2 inv_sz = 1.0 / vec2(textureSize(grid_tex, 0));
    float cx = clamp(uv_xy.x * W, 0.5, W - 0.5);
    float cy = clamp(uv_xy.y * H, 0.5, H - 0.5);
    float u0 = cx * inv_sz.x;
    float u1 = (W + cx) * inv_sz.x;
    float v0 = (float(z0) * H + cy) * inv_sz.y;
    float v1 = (float(z1) * H + cy) * inv_sz.y;
    vec4 a0 = textureLod(grid_tex, vec2(u0, v0), 0.0);
    vec4 b0 = textureLod(grid_tex, vec2(u1, v0), 0.0);
    if (z1 != z0)
    {
        vec4 a1 = textureLod(grid_tex, vec2(u0, v1), 0.0);
        vec4 b1 = textureLod(grid_tex, vec2(u1, v1), 0.0);
        out_a = mix(a0, a1, fz);
        out_b = mix(b0, b1, fz);
    }
    else
    {
        out_a = a0;
        out_b = b0;
    }
}

void fog_sim_integrate_s2d(sampler2D fog_tex, sampler2D grid_tex, vec2 frag_xy, vec3 eye, vec3 p, float z,
    vec4 plane, vec4 atmospheric, vec2 planar_xy, vec3 pln_col, vec3 open_light,
    vec3 tail_fog_ratio, out float out_T, out vec3 out_S)
{
    out_T = 1.0;
    out_S = vec3(0.0);
    FogSimMeta m = fog_sim_load_meta_s2d(fog_tex);
    if (!(m.active_strength > 0.5) || !(planar_xy.y > 1.0e-5))
    {
        float fp = fog_sim_planar_cov_only(plane, atmospheric.w, planar_xy, eye, p, z);
        out_T = 1.0 - fp;
        out_S = pln_col * fp * tail_fog_ratio;
        return;
    }
    vec3 ray_vec = p - eye;
    float dist = length(ray_vec);
    if (!(dist > 1.0e-4))
        return;
    vec3 v = ray_vec / dist;
    float z_per_t = z / dist;
    vec3 extent = vec3(1.0 / max(m.inv_extent_xy, 1.0e-5),
        1.0 / max(m.inv_extent_xy, 1.0e-5),
        1.0 / max(m.inv_extent_z, 1.0e-5));
    float t_enter, t_exit;
    if (!fog_sim_intersect_box(eye, v, m.origin, m.origin + extent, dist, t_enter, t_exit))
    {
        float fp = fog_sim_planar_cov_only(plane, atmospheric.w, planar_xy, eye, p, z);
        out_T = 1.0 - fp;
        out_S = pln_col * fp * tail_fog_ratio;
        return;
    }

    int last = 90 * 64;
    vec4 view = texelFetch(grid_tex, ivec2(0, last), 0);
    vec4 clip = texelFetch(grid_tex, ivec2(1, last), 0);
    float near = max(clip.x, 1.0e-4), far = max(clip.y, 2.0 * near);
    vec2 uv_xy = clamp((frag_xy - view.xy) / max(view.zw - view.xy, vec2(1.0)), vec2(0.0), vec2(1.0));

    float open_lum = dot(max(open_light, vec3(0.0)), vec3(0.2126, 0.7152, 0.0722));
    bool indoor_only = open_lum < 1.0e-4;
    vec3 planar_albedo = indoor_only ? (pln_col / 0.22)
        : (pln_col / max(open_lum, max(pln_col.r, max(pln_col.g, pln_col.b))));

    float T = 1.0;
    vec3 S = vec3(0.0);
    float tau_prev = 0.0;
    if (t_enter > 1.0e-3)
    {
        vec3 p_ent = eye + v * t_enter;
        float z_ent = t_enter * z_per_t;
        float f_ent = fog_sim_planar_cov_only(plane, atmospheric.w, planar_xy, eye, p_ent, z_ent);
        tau_prev = -log(max(1.0 - f_ent, 1.0e-4));
        if (f_ent > 1.0e-4)
        {
            S += pln_col * f_ent * tail_fog_ratio;
            T *= (1.0 - f_ent);
        }
    }

    const int STEPS = 12;
    float ds = (t_exit - t_enter) / float(STEPS);
    float ign = fract(52.9829189 * fract(dot(frag_xy, vec2(0.06711056, 0.00583715))) +
        fract(m.sim_time * 0.61803399)) - 0.5;
    float sigma_plume_base = planar_xy.y / max(min(planar_xy.x * 0.40, 5.0), 0.9);
    vec3 carried_e0 = indoor_only ? vec3(0.08) : max(open_light * 0.35, vec3(0.02));
    vec3 carried_e1 = vec3(0.0);
    float carried_lamps = indoor_only ? 0.08 : 0.0;

    for (int i = 0; i < STEPS; ++i)
    {
        float t1 = t_enter + (float(i) + 1.0) * ds;
        float t_mid = clamp(t_enter + (float(i) + 0.5 + 0.85 * ign) * ds, t_enter, t_exit);
        vec3 p_end = eye + v * t1;
        float z_end = t1 * z_per_t;
        vec3 p_mid = eye + v * t_mid;
        float z_mid = t_mid * z_per_t;

        float f_end = fog_sim_planar_cov_only(plane, atmospheric.w, planar_xy, eye, p_end, z_end);
        float tau_end = -log(max(1.0 - f_end, 1.0e-4));
        float dtau_base = max(tau_end - tau_prev, 0.0);
        tau_prev = tau_end;

        float rho = fog_sim_density_s2d(fog_tex, m, p_mid);
        float h_mid = m.plane.w - dot(m.plane.xyz, p_mid);
        float dtau = dtau_base * rho;
        if (h_mid < 0.0 && rho > 0.02)
        {
            float up_taper = clamp(1.0 + h_mid / max(m.z_above, 0.25), 0.0, 1.0);
            dtau += sigma_plume_base * rho * up_taper * ds;
        }
        if (dtau > 1.0e-5)
        {
            vec4 air_a, air_b;
            fog_sim_sample_air_s2d(grid_tex, uv_xy, z_mid, near, far, air_a, air_b);
            if (air_a.a > 0.4)
            {
                carried_e0 = max(air_a.rgb, vec3(0.0));
                carried_e1 = air_b.rgb;
                float l = dot(carried_e0, vec3(0.2126, 0.7152, 0.0722));
                carried_lamps = clamp(air_b.a, 0.0, l);
            }
            float phase = fog_sim_phase(v, carried_e0, carried_e1);
            float e0_lum = dot(carried_e0, vec3(0.2126, 0.7152, 0.0722));
            vec3 L_in;
            if (indoor_only)
            {
                float base_l = max(carried_lamps, 0.075);
                if (base_l > 0.35)
                    base_l = 0.35 + 0.55 * (base_l - 0.35) / (base_l - 0.35 + 0.55);
                vec3 hue = e0_lum > 1.0e-4 ?
                    mix(vec3(1.0), clamp(carried_e0 / e0_lum, vec3(0.30), vec3(2.4)), 0.50) : vec3(1.0);
                L_in = planar_albedo * base_l * hue * phase;
            }
            else
            {
                float lamps = clamp(carried_lamps, 0.0, e0_lum);
                vec3 sky_e0 = e0_lum > 1.0e-5 ? carried_e0 * (1.0 - lamps / e0_lum) : vec3(0.0);
                vec3 lamp_hue = e0_lum > 1.0e-4 ?
                    mix(vec3(1.0), clamp(carried_e0 / e0_lum, vec3(0.35), vec3(2.2)), 0.38) : vec3(1.0);
                L_in = (pln_col * (sky_e0 / max(open_light, vec3(1.0e-6))) +
                    planar_albedo * lamps * lamp_hue) * phase;
            }
            L_in *= 1.0 + 0.16 * clamp(rho - 1.0, 0.0, 1.4);
            float step_T = exp(-dtau);
            S += T * max(L_in, vec3(0.0)) * (1.0 - step_T);
            T *= step_T;
            if (T < 0.005)
                break;
        }
    }

    if (t_exit < dist - 1.0e-3 && T > 0.005)
    {
        float f_final = fog_sim_planar_cov_only(plane, atmospheric.w, planar_xy, eye, p, z);
        float tau_final = -log(max(1.0 - f_final, 1.0e-4));
        float dtau_tail = max(tau_final - tau_prev, 0.0);
        if (dtau_tail > 1.0e-5)
        {
            float tail_T = exp(-dtau_tail);
            S += T * pln_col * tail_fog_ratio * (1.0 - tail_T);
            T *= tail_T;
        }
    }
    out_T = clamp(T, 0.0, 1.0);
    out_S = max(S, vec3(0.0));
}

#endif

#endif
