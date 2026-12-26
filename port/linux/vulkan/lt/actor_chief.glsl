// ACTOR_CHIEF.GLSL
//
// Master Chief R15 campaign physically pure procedural PBR finish — real-time port of
// Astra's R15 study (build/ar-study/v2/chief-study/r15/{new,wear,suit,waist,thigh,fiber,rear,composite}.glsl)
// paired with Track 4 load-time 2048x2048 surface bake (lt2_surface_bake_chief.comp + 12 Toksvig mips).
//
// 100% compute-safe AND fragment-safe: ZERO dFdx/dFdy/fwidth or texture() calls.
// All 3D noise, wear, abrasion, scratches, collar, waist, joint laminate, and rear hardware
// zones are evaluated in true bind-pose space (`pos = bind_pos * 1000.0`, mm units, 100% pose-invariant)
// so animated, crouching, aiming, and ragdolled Chief never swims or aliases.
//
// Assigned family ID: PT_MAT_SCENERY_FAMILY_CHIEF = 24u (XGPU_SCENERY_FAMILY_CHIEF, campaign-only)
// Profiles (sc_prof):
//   0 (CHIEF_PROF_ARMOR) : characters/cyborg/shaders/armor (shell + 20 attachment gutter sub-materials)
//   1 (CHIEF_PROF_VISOR) : characters/cyborg/shaders/visor (opaque reflective gold; zero emission)
//
// Frozen cross-track attachment UV gutter contract (512x512 top-left V-down, U in [400..496], V in [8..72],
// 6x4 grid of 16x16-px cells):
//   Row 0 (V 8..24)  : 80 visor_lip, 81 visor_gasket, 56 tread, 69 digits, 60 dark seat/frame, 66 indicator blue
//   Row 1 (V 24..40) : 67 bellows/cuff, 70 optic rim, 71 optic recess, 72 optic lens/emit, 73 frame metal, 74 latch slide
//   Row 2 (V 40..56) : 76 olive pelvic plate, 77 rubber trim, 78 rubber pad, 2 lamp outer, 6 vent olive, 7 vent dark
//   Row 3 (V 56..72) : 17 lamp/vent inner, 19 lamp bezel olive

#ifndef ACTOR_CHIEF_GLSL
#define ACTOR_CHIEF_GLSL

#ifndef PT_MAT_SCENERY_FAMILY_CHIEF
#define PT_MAT_SCENERY_FAMILY_CHIEF 24u
#endif

#define CHIEF_PROF_ARMOR 0
#define CHIEF_PROF_VISOR 1

#include "chief_r152.glsl"

const float CHIEF_PI = 3.14159265;

// ---------- Compute-safe tangent frame helpers

void chief_tangent_grads(vec3 face_n, vec3 dpx, vec3 dpy, vec2 dux, vec2 duy,
                         out vec3 grad_u, out vec3 grad_v)
{
    float area = dot(cross(dpx, dpy), face_n);
    if (abs(area) > 1.0e-12)
    {
        vec3 e1 = cross(dpy, face_n);
        vec3 e2 = cross(face_n, dpx);
        float inv_area = 1.0 / area;
        grad_u = (e1 * dux.x + e2 * duy.x) * inv_area;
        grad_v = (e1 * dux.y + e2 * duy.y) * inv_area;
    }
    else
    {
        grad_u = vec3(0.0);
        grad_v = vec3(0.0);
    }
}

void chief_ortho_tb(vec3 n, vec3 grad_u, vec3 grad_v, out vec3 T, out vec3 B)
{
    vec3 tu = grad_u - n * dot(grad_u, n);
    float lu = dot(tu, tu);
    if (lu > 1.0e-10)
    {
        T = tu * inversesqrt(lu);
    }
    else
    {
        vec3 up = (abs(n.z) < 0.95) ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0);
        T = normalize(cross(up, n));
    }
    vec3 tv = grad_v - n * dot(grad_v, n);
    tv -= T * dot(tv, T);
    float lv = dot(tv, tv);
    if (lv > 1.0e-10)
        B = tv * inversesqrt(lv);
    else
        B = normalize(cross(n, T));
}

// ---------- Exact R15 deterministic 3D noise & geometry primitives (r15/new.comp & r15/thigh.glsl)

float chief_sat(float x)
{
    return clamp(x, 0.0, 1.0);
}

float chief_lobe(float x, float w)
{
    float t = x / max(w, 1.0e-4);
    return exp(-(t * t));
}

float chief_hash(ivec3 cell)
{
    uvec3 c = uvec3(cell) * uvec3(0x9e3779b1u, 0x85ebca77u, 0xc2b2ae3du);
    uint h = c.x ^ c.y ^ c.z;
    h = (h ^ (h >> 16u)) * 0x7feb352du;
    h = (h ^ (h >> 15u)) * 0x846ca68bu;
    return float((h ^ (h >> 16u)) >> 8u) * (2.0 / 16777216.0) - 1.0;
}

vec4 chief_cloud3(vec3 p)
{
    ivec3 i = ivec3(floor(p));
    vec3 f = fract(p);
    vec3 u = f * f * (3.0 - 2.0 * f);
    vec4 a = vec4(chief_hash(i), chief_hash(i + ivec3(0, 1, 0)),
                  chief_hash(i + ivec3(0, 0, 1)), chief_hash(i + ivec3(0, 1, 1)));
    vec4 b = vec4(chief_hash(i + ivec3(1, 0, 0)), chief_hash(i + ivec3(1, 1, 0)),
                  chief_hash(i + ivec3(1, 0, 1)), chief_hash(i + ivec3(1, 1, 1)));
    vec4 c = mix(a, b, u.x);
    vec4 d = b - a;
    vec2 e = mix(c.xz, c.yw, u.y);
    return vec4(
        mix(e.x, e.y, u.z),
        6.0 * f * (1.0 - f) * vec3(
            mix(mix(d.x, d.y, u.y), mix(d.z, d.w, u.y), u.z),
            mix(c.y - c.x, c.w - c.z, u.z),
            e.y - e.x));
}

float chief_rail_dist(vec2 p, vec2 a, vec2 b)
{
    vec2 e = b - a;
    return length(p - a - e * clamp(dot(p - a, e) / max(dot(e, e), 1.0e-8), 0.0, 1.0));
}

// Exact r15/thigh.glsl (zero Y-junction)
vec2 chief_rail_offset(vec2 q, float radius)
{
    vec2 radial = max(q, vec2(0.0));
    if (max(q.x, q.y) <= 0.0)
        return q.x > q.y ? vec2(q.x - radius, 0.0) : vec2(0.0, q.y - radius);
    return radial - radius * normalize(radial);
}

vec2 chief_thigh_offset(vec2 st)
{
    vec2 outer;
    if (st.y > 308.0)
        outer = chief_rail_offset(st - vec2(137.5, 322.5), 2.0);
    else if (st.x >= 147.5)
        outer = chief_rail_offset(st - vec2(147.5, 282.5), 4.0);
    else
        outer = -chief_rail_offset(vec2(147.5, 294.5) - st, 8.0);
    vec2 inner = -chief_rail_offset(vec2(172.5, 310.5) - st, 16.0);
    return dot(outer, outer) < dot(inner, inner) ? outer : inner;
}

// ---------- Frozen cross-track attachment UV gutter decoder (6x4 grid of 16x16-px cells)

int chief_decode_gutter_id(vec2 st)
{
    if (st.x < 400.0 || st.x >= 496.0 || st.y < 8.0 || st.y >= 72.0)
        return -1;
    int col = clamp(int((st.x - 400.0) * (1.0 / 16.0)), 0, 5);
    int row = clamp(int((st.y - 8.0) * (1.0 / 16.0)), 0, 3);
    if (row == 0)
    {
        if (col == 0) return 80; // visor_lip
        if (col == 1) return 81; // visor_gasket
        if (col == 2) return 56; // tread
        if (col == 3) return 69; // digits
        if (col == 4) return 60; // dark seat/frame
        return 66;               // indicator blue
    }
    if (row == 1)
    {
        if (col == 0) return 67; // bellows/cuff
        if (col == 1) return 70; // optic rim
        if (col == 2) return 71; // optic recess
        if (col == 3) return 72; // optic lens/emit
        if (col == 4) return 73; // frame metal
        return 74;               // latch slide
    }
    if (row == 2)
    {
        if (col == 0) return 76; // olive pelvic plate
        if (col == 1) return 77; // rubber trim
        if (col == 2) return 78; // rubber pad
        if (col == 3) return 2;  // lamp outer
        if (col == 4) return 6;  // vent olive
        return 7;                // vent dark
    }
    if (col == 0) return 17;     // lamp/vent inner
    if (col == 1) return 19;     // lamp bezel olive
    return -1;
}

// Decode retail shell UV chart -> R15 study ID (0 for helmet, 30..55 for retail charts 0..25).
int chief_decode_shell_id(vec2 st, vec3 pos)
{
    // Chart 16 (46): foot sole
    if (st.x >= 285.0 && st.x <= 385.0 && st.y <= 48.0)
        return 46;
    // Chart 5 (35): boot upper/heel (disambiguated from chart 1 arm by bind Z < 150 mm)
    if (st.x >= 140.0 && st.x <= 286.0 && st.y <= 68.0 && pos.z < 150.0)
        return 35;
    // Chart 11 & helmet sub-charts (0 helmet / 41 nape neck seal)
    if (st.x >= 170.0 && st.x <= 372.0 && st.y >= 46.0 && st.y <= 214.0 && pos.z > 560.0)
    {
        if (pos.z > 601.0 && !(st.x >= 211.0 && st.x <= 283.0 && st.y >= 130.0 && st.y <= 165.0 && pos.z < 668.0))
            return 0;
        return 41;
    }
    // Chart 23 (53): rear backpack / spine (disambiguated from chart 13 forearm by |Y| < 95 mm)
    if (st.x >= 384.0 && st.x <= 476.0 && st.y >= 90.0 && st.y <= 280.0 && abs(pos.y) < 95.0)
        return 53;
    // Chart 13 (43): forearm & hand
    if (st.x >= 252.0 && st.x <= 412.0 && st.y >= 198.0 && st.y <= 278.0)
        return 43;
    // Chart 1 (31): upperarm / elbow / forearm / shoulder
    if (st.x <= 202.0 && st.y <= 236.0)
        return 31;
    // Chart 12 (42): side torso dogleg rail
    if (st.x >= 214.0 && st.x < 276.0 && st.y >= 340.0)
        return 42;
    // Chart 15 (45): torso / chest / waist / shoulders / rear housing
    if (st.x >= 274.0 && st.y >= 272.0)
        return 45;
    // Chart 6 (36): knee cap
    if (st.x >= 162.0 && st.x <= 204.0 && st.y >= 390.0 && st.y <= 432.0 && pos.z >= 170.0 && pos.z <= 280.0)
        return 36;
    // Chart 0 (30): shin / ankle
    if (st.x <= 202.0 && st.y >= 404.0 && pos.z < 185.0)
        return 30;
    // Chart 3 (33): knee joint
    if (st.x <= 165.0 && st.y >= 362.0 && st.y <= 434.0 && pos.z >= 170.0 && pos.z <= 280.0)
        return 33;
    // Chart 2 (32): outer thigh
    if (st.x <= 206.0 && st.y >= 266.0 && st.y <= 390.0 && pos.z < 355.0)
        return 32;
    // Chart 4 (34): hip / upper thigh
    if (st.x <= 236.0 && st.y >= 236.0 && st.y <= 364.0)
        return 34;
    return 45;
}

// Fold R15 clearcoat, grazing fibers (fiber.glsl), and directional GGX stretch (composite.glsl)
// into Halo PT-native single-lobe GGX (diffuse, normal, rough, f0, f90).
void chief_fold_brdf(
    float coat, float fuzz, float stretch, vec3 strand_w, vec3 view_dir,
    inout vec3 albedo, inout vec3 n, inout float rough, inout vec3 f0, inout vec3 f90)
{
    float nv = clamp(dot(n, view_dir), 0.002, 1.0);

    // 1. Directional GGX (composite.glsl): bend effective microfacet normal across fiber direction
    //    and modulate effective roughness according to view alignment with fiber warp/weft.
    if (stretch > 1.005)
    {
        vec3 axis = strand_w - n * dot(strand_w, n);
        float a2 = dot(axis, axis);
        if (a2 > 1.0e-6)
        {
            vec3 warp = axis * inversesqrt(a2);
            vec3 weft = cross(n, warp);
            float v_warp = dot(warp, view_dir);
            float v_weft = dot(weft, view_dir);
            float aniso_k = clamp((stretch - 1.0) * 0.40, 0.0, 0.30);
            vec3 bent = n - weft * (v_weft * aniso_k);
            if (dot(bent, bent) > 1.0e-6)
            {
                bent = normalize(bent);
                if (dot(bent, view_dir) > 0.05)
                    n = bent;
            }
            float w_align = (v_warp * v_warp) / max(v_warp * v_warp + v_weft * v_weft, 1.0e-4);
            float r_scale = mix(1.0 + 0.14 * (stretch - 1.0), 1.0 - 0.12 * (stretch - 1.0), w_align);
            rough = clamp(rough * r_scale, 0.115, 0.96);
        }
    }

    // 2. Grazing fibers (fiber.glsl): Charlie sheen + masked diffuse bed
    float fz = clamp(fuzz, 0.0, 1.0);
    if (fz > 0.001)
    {
        float bed_mod = 0.92 * (0.76 + 0.24 * sqrt(nv));
        albedo *= mix(1.0, bed_mod, fz);
        vec3 fiber_tint = mix(vec3(0.023), albedo, 0.52);
        vec3 fiber_f90 = clamp(fiber_tint * 12.0 + vec3(0.08, 0.09, 0.12), vec3(0.14), vec3(0.58));
        f90 = mix(f90, fiber_f90, fz);
        f0 = mix(f0, f0 * 0.65, fz * 0.5);
        rough = mix(rough, clamp(rough + 0.055, 0.115, 0.96), fz * 0.35);
    }

    // 3. Clear dielectric topcoat (new.comp::coatAlpha)
    float c = clamp(coat, 0.0, 1.0);
    if (c > 0.001)
    {
        float coat_r = sqrt(clamp(0.049 + 0.12 * (rough - 0.32), 0.024, 0.093));
        rough = mix(rough, min(rough, coat_r), c * 0.42);
        f0 = mix(f0, max(f0, vec3(0.044)), c * 0.48);
        f90 = mix(f90, vec3(0.96), c * 0.65);
    }
}

// ---------- Main Master Chief R15 PBR Evaluator

void chief_pbr_eval(
    int part_profile, int quality,
    vec2 uv, vec2 duv_dx, vec2 duv_dy,
    vec3 bind_pos, bool has_bind_pos, mat4x3 to_world,
    bool has_synth_pbr, vec4 baked_orm, float baked_norm_a,
    vec3 base_srgb, vec3 mp_mask, vec3 raw_diffuse, vec3 in_emission,
    vec3 face_n, vec3 flat_n, vec3 shaded_n, vec3 view_dir, float px,
    vec3 grad_u, vec3 grad_v,
    out vec3 out_diffuse, out vec3 out_emission, out vec3 out_normal,
    out float out_roughness, out vec3 out_f0, out vec3 out_f90,
    out float out_skin_sss)
{
    // NEVER skin-scatter Master Chief's suit or visor!
    out_skin_sss = 0.0;

    vec3 fn = (dot(face_n, face_n) > 1.0e-8) ? normalize(face_n) : vec3(0.0, 0.0, 1.0);
    vec3 n = (dot(shaded_n, shaded_n) > 1.0e-8) ? normalize(shaded_n) : fn;
    if (dot(n, fn) < 0.0)
        n = fn;

    // =========================================================================
    // PROFILE 1: MASTER CHIEF R15 GOLD VISOR (characters/cyborg/shaders/visor)
    // Opaque reflective gold; rough=0.254, coat=0.074 folded into F0/F90;
    // F0=(0.76, 0.465, 0.062), F90=(0.98, 0.735, 0.306), transmission=0, emission=0.
    // All offline studio reflection panels & fake reflection emission stripped!
    // =========================================================================
    if (part_profile == CHIEF_PROF_VISOR)
    {
        const float coat = 0.074;
        vec3 f0_film = vec3(0.76, 0.465, 0.062);
        vec3 f90_film = vec3(0.98, 0.735, 0.306);
        out_diffuse = vec3(0.19, 0.095, 0.009);
        out_emission = vec3(0.0);
        out_normal = n;
        out_roughness = 0.254;
        out_f0 = clamp(mix(f0_film, vec3(0.04) + 0.9216 * f0_film, coat), vec3(0.0), vec3(1.0));
        out_f90 = clamp(mix(f90_film, vec3(1.0), coat), vec3(0.0), vec3(1.0));
        return;
    }

    // =========================================================================
    // PROFILE 0: MASTER CHIEF R15 ARMOR + SUIT + 20 ATTACHMENT GUTTER IDS
    // =========================================================================
    vec2 st = fract(uv) * 512.0;
    vec3 pos = has_bind_pos ? (bind_pos * 1000.0) : vec3(0.0, 0.0, 450.0);
    vec3 T, B;
    chief_ortho_tb(n, grad_u, grad_v, T, B);

    // Rotation from model/bind space to world space for 3D gradients & fiber strands
    mat3 rot_w = mat3(
        normalize(dot(to_world[0], to_world[0]) > 1.0e-10 ? to_world[0] : vec3(1.0, 0.0, 0.0)),
        normalize(dot(to_world[1], to_world[1]) > 1.0e-10 ? to_world[1] : vec3(0.0, 1.0, 0.0)),
        normalize(dot(to_world[2], to_world[2]) > 1.0e-10 ? to_world[2] : vec3(0.0, 0.0, 1.0)));

    // 1. Attachment gutter decode -> shell chart decode
    int id = chief_decode_gutter_id(st);
    bool chart = (id < 0);
    if (chart)
        id = chief_decode_shell_id(st, pos);

    // Signed plate contour `sd` from Track 4 2048x2048 baked normal.a (1 texture tap!)
    float sd = 10.0;
    if (chart)
    {
        if (has_synth_pbr)
        {
            sd = (baked_norm_a * 2.0 - 1.0) * 16.0;
        }
        else
        {
            // Clean fallback when HALO_SURFACE_BAKE_CHIEF=0
            float g_chroma = base_srgb.g - 0.5 * (base_srgb.r + base_srgb.b);
            sd = (g_chroma > 0.025 || mp_mask.r > 0.42) ? 4.0 : -4.0;
        }
    }

    // Exact new.glsl:22-26 overrides
    if (id == 0 && pos.x > 4.0 && pos.x < 28.0 && abs(pos.y) > 29.0 && pos.z > 647.0 && pos.z < 657.0)
        sd = max(sd, 2.6);
    if (id == 43)
        sd = min(sd, st.y - 241.0 + 0.045 * (st.x - 315.0));

    bool green = chart ? (sd > 0.0) : (id == 76 || id == 6 || id == 10 || id == 14 || id == 19 || id == 65);

    // Pixel footprint in bind-pose mwu (1 wu = 3.048 m => 1 mwu = 3.048 mm)
    // and retail 512-atlas UV texels per pixel from analytical ray differentials.
    float nv_abs = max(0.20, abs(dot(n, view_dir)));
    float foot = clamp(px * 1000.0 / nv_abs, 0.01, 50.0);
    float uv_foot = max(length(duv_dx), length(duv_dy)) * 512.0;
    float fine = 1.0 - smoothstep(0.45, 2.20, foot);
    float resolved = (uv_foot > 1.0e-5)
        ? (1.0 - smoothstep(0.35, 1.35, uv_foot))
        : (1.0 - smoothstep(0.45, 2.00, foot));
    float meso_resolved = (uv_foot > 1.0e-5)
        ? (1.0 - smoothstep(0.75, 2.60, uv_foot))
        : (1.0 - smoothstep(0.90, 3.60, foot));

    // Pose-invariant 3D bind-space procedural fields (new.glsl:27-29)
    vec4 grain = (fine > 0.005) ? (chief_cloud3(pos * 3.12) * fine) : vec4(0.0);
    vec4 dimple = chief_cloud3(pos * 0.81);
    vec4 fleck = chief_cloud3(pos * 0.42);
    vec4 stain = chief_cloud3(pos * 0.105);
    float tone = 0.55 * stain.x + 0.25 * fleck.x + 0.20 * dimple.x;

    vec3 albedo = vec3(0.048);
    vec3 F = vec3(0.032);
    vec3 f90 = vec3(0.92);
    vec3 emission = vec3(0.0);
    float rough = 0.52;
    float coatAmount = 0.0;
    float fuzz = 0.0;
    float stretch = 1.0;
    vec3 strand_b = vec3(0.0, 0.0, 1.0); // in bind space
    vec3 slope_b = vec3(0.0);            // bind-space micro-slope
    vec3 slope_w = vec3(0.0);            // world-space tangent slope

    // =========================================================================
    // Exact R15 material priority order (new.glsl:46-182)
    // =========================================================================
    if (id == 80)
    {
        // Fitted olive visor lip
        albedo = mix(vec3(0.041, 0.063, 0.012), vec3(0.11, 0.139, 0.034),
                     chief_sat(0.49 + 0.41 * stain.x + 0.165 * tone));
        F = vec3(0.043, 0.044, 0.036);
        rough = 0.365 + 0.03 * stain.x + 0.019 * grain.x;
        slope_b = 0.016 * grain.yzw + 0.021 * dimple.yzw;
    }
    else if (id == 81)
    {
        // Visor graphite gasket
        albedo = vec3(0.0090, 0.0096, 0.0110) * (1.0 + 0.12 * tone);
        F = vec3(0.024);
        rough = 0.56 + 0.03 * stain.x;
        slope_b = 0.014 * grain.yzw;
    }
    else if (id == 56 || id == 46 || (id == 35 && !green && pos.z < 28.0))
    {
        // Boot rubber tread & sole
        float rub = smoothstep(-0.42, 0.63, 0.56 * stain.x + 0.36 * fleck.x + 0.18 * dimple.x);
        albedo = vec3(0.014, 0.014, 0.018) * (1.0 + 0.24 * tone + 0.33 * rub);
        F = vec3(0.034);
        rough = 0.60 - 0.114 * rub + 0.05 * dimple.x;
        slope_b = 0.053 * grain.yzw + 0.029 * dimple.yzw;
    }
    else if (id == 77 || id == 78)
    {
        // Rubber trim / elastomer pad
        bool trim = (id == 77);
        albedo = (trim ? vec3(0.0105, 0.0110, 0.0130) : vec3(0.035, 0.027, 0.047)) * (1.0 + 0.38 * tone);
        F = vec3(trim ? 0.028 : 0.057);
        rough = (trim ? 0.64 : 0.43) + 0.036 * stain.x;
        slope_b = 0.018 * grain.yzw + 0.013 * dimple.yzw;
    }
    else if (id == 45 && st.y > 464.0 && pos.z < 479.0)
    {
        // WAIST (exact r15/waist.glsl, chart 15 V > 464, bind Z < 479 mm)
        // Anti-double-relief: geometric folds supply the macro normal; micro-grain/stain only!
        float a = atan(pos.y, pos.x);
        float z = pos.z;
        float upper = smoothstep(453.0, 466.0, z);
        float phase = 15.0 * a + 0.018 * (z - 464.0) + 0.41 * stain.x + 0.15 * fleck.x;
        float fold = 0.5 + 0.5 * cos(phase);
        vec4 drag = chief_cloud3(vec3(1.4 * pos.xy, 0.31 * z));
        float along = chief_cloud3(vec3(0.38 * pos.xy, 0.062 * z)).x;
        float broken = 0.32 * stain.x + 0.19 * fleck.x + 0.21 * along + 0.12 * drag.x;
        float compression = pow(1.0 - fold, 3.0);
        float rub = smoothstep(0.27, 0.81, upper * (0.28 + 0.63 * fold) + broken + 0.09);
        float wear = smoothstep(0.31, 0.73, 0.32 * fold + 0.33 * along + 0.27 * drag.x + 0.19 * dimple.x);
        float w_ao = has_synth_pbr ? clamp(baked_orm.r, 0.72, 1.0) : 0.92;
        vec3 hoop = vec3(-sin(a), cos(a), 0.0);
        strand_b = vec3(0.0, 0.0, 1.0) + 0.19 * hoop;
        stretch = 1.27 + 0.12 * rub;
        albedo = vec3(0.0145, 0.0148, 0.0185) * mix(0.84, 1.08, smoothstep(0.78, 0.99, w_ao))
               * (1.0 + 0.20 * tone + 0.28 * upper - 0.32 * compression + 0.24 * wear);
        F = mix(vec3(0.026, 0.027, 0.034), vec3(0.062, 0.060, 0.072), rub) + vec3(0.012, 0.010, 0.018) * wear;
        rough = 0.50 - 0.17 * rub + 0.038 * stain.x + 0.065 * compression - 0.070 * wear;
        slope_b = 0.016 * grain.yzw + 0.013 * fleck.yzw + 0.011 * dimple.yzw + 0.018 * drag.yzw;

        // Front laminated 3-crest horizontal folds (centers 442.4, 453.3, 464.2 mm)
        float h = z - 453.3;
        float face = smoothstep(-16.0, 14.0, pos.x);
        float crown = max(chief_lobe(h + 10.9, 5.36),
                          max(chief_lobe(h, 5.57), chief_lobe(h - 10.9, 5.38)));
        float gloss = chief_sat(0.12 + 0.66 * crown + 0.11 * stain.x);
        albedo = mix(albedo, vec3(0.0150, 0.0152, 0.0188) * (0.52 + 0.78 * crown + 0.09 * tone), face);
        F = mix(F, vec3(0.034, 0.034, 0.040) * (0.78 + 0.52 * gloss), face);
        rough = mix(rough, 0.52 - 0.23 * gloss + 0.028 * fleck.x, face);
        slope_b = mix(slope_b, 0.010 * grain.yzw + 0.014 * stain.yzw + 0.008 * dimple.yzw, face);
        stretch = mix(stretch, 1.24, face);
        strand_b = mix(strand_b, vec3(0.0, 0.0, 1.0), face);
    }
    else if (id == 70 || id == 71 || id == 72)
    {
        // Shoulder & helmet optics (rim / recess / lens)
        bool rim = (id == 70);
        bool optic = (id == 72);
        albedo = (rim ? vec3(0.057, 0.067, 0.054)
                      : (optic ? vec3(0.057, 0.081, 0.113) : vec3(0.006, 0.008, 0.018))) * (1.0 + 0.24 * tone);
        rough = (rim ? 0.448 : (optic ? 0.22 : 0.315)) + 0.039 * stain.x;
        F = rim ? vec3(0.071, 0.083, 0.075)
                : (optic ? vec3(0.11, 0.136, 0.158) : vec3(0.034, 0.04, 0.062));
        float signal = (pos.z > 612.0) ? 0.87 : (abs(pos.y) < 29.0 ? 7.0 : (8.5 + 4.0 * sin(pos.z * 0.37 + pos.x)));
        if (optic && pos.z < 610.0)
            slope_b = 0.034 * dimple.yzw;
        emission = optic ? (vec3(0.038, 0.065, 0.105) * signal) : vec3(0.0);
        coatAmount = optic ? 0.41 : 0.08;
    }
    else if (id == 73 || id == 74)
    {
        // Frame metal & rear latch slide
        albedo = (id == 73 ? vec3(0.028, 0.035, 0.047) : vec3(0.013, 0.013, 0.016)) * (1.0 + 0.30 * tone);
        F = vec3(id == 73 ? 0.092 : 0.057);
        rough = 0.49 + 0.04 * stain.x;
    }
    else if (green)
    {
        // Satin olive armor paint over muted ochre primer and cold alloy (new.glsl:87-118 + wear.glsl + thigh.glsl)
        float seam = 100.0;
        if (id == 31)
        {
            seam = min(chief_rail_dist(st, vec2(62.0, 54.0), vec2(21.0, 101.0)),
                       chief_rail_dist(st, vec2(62.0, 54.0), vec2(103.0, 108.0)));
            seam = min(seam, chief_rail_dist(st, vec2(21.0, 101.0), vec2(19.0, 57.0)));
            seam = min(seam, chief_rail_dist(st, vec2(104.0, 107.0), vec2(105.0, 61.0)));
        }
        vec2 relief = vec2(0.0);
        if (id == 32 && st.x > 122.0 && st.y > 265.0)
        {
            relief = chief_thigh_offset(st);
            seam = length(relief);
        }
        if (id == 53)
            seam = abs(st.y - 211.0);
        if (id == 35)
            seam = chief_rail_dist(st, vec2(207.0, 18.0), vec2(208.0, 39.0));
        if (id == 31 && st.y > 139.0)
        {
            float sideU = min(st.x, 224.0 - st.x);
            float cut = st.y - 152.4 - 0.0069 * pow(max(sideU - 55.0, 0.0), 2.0);
            seam = min(abs(st.y - 206.0) + 0.55 * max(0.0, abs(st.x - 111.0) - 62.0),
                       abs(cut) + max(0.0, sideU - 81.0));
        }
        if (id == 30)
            seam = chief_rail_dist(st, vec2(28.0, 448.0), vec2(173.0, 448.0));

        float groove = (id == 32) ? chief_lobe(seam, 0.79) : chief_lobe(seam, 0.56);
        float bevel = chief_lobe(seam - 0.96, 0.44);

        // C1-continuous physical plate-edge & seam-bevel wear driver (zero per-triangle flat_n facets!)
        float contact = (id == 0) ? 0.0 : chief_lobe(sd, 0.47);
        float rim = chart ? chief_lobe(sd - 0.79, 1.15) : 0.0;
        float lip = chart ? chief_lobe(sd - 0.52, 0.62) : 0.0;
        float ao_open = has_synth_pbr ? smoothstep(0.48, 0.90, baked_orm.r) : 1.0;
        float exposed = max(max(0.88 * rim, lip), 0.72 * bevel) * ao_open;
        float side = abs(pos.y);
        float high = 0.0;
        if (id == 0)
        {
            high = 0.57 * chief_lobe(pos.z - 675.0, 6.0) * smoothstep(31.0, 49.0, pos.x)
                 + 0.34 * chief_lobe(side - 28.0, 2.7) * smoothstep(686.0, 697.0, pos.z)
                 + 0.56 * chief_lobe(pos.z - 614.0, 8.0) * smoothstep(21.0, 43.0, pos.x);
        }
        if (id == 10 || id == 19 || id == 6)
            exposed = 0.48;
        if (id == 31 || id == 43)
            high = 0.74 * smoothstep(112.0, 149.0, side) + 0.24 * chief_lobe(pos.z - 532.0, 32.0);
        if (id == 45)
            high = 0.65 * smoothstep(48.0, 74.0, pos.x) + 0.45 * smoothstep(575.0, 600.0, pos.z);
        if (id == 53)
            high = 0.86 * smoothstep(71.0, 98.0, -pos.x);
        if (id == 32 || id == 34)
            high = 0.54 * smoothstep(0.0, 37.0, pos.x);
        if (id == 36 || id == 35 || id == 30)
            high = 0.88 * smoothstep(-32.0, 24.0, pos.x) + 0.26;
        high = chief_sat(high);

        vec3 run = normalize(vec3(0.75, 0.33, -0.55) + vec3(0.29 * chief_hash(ivec3(id, 72, 4)), 0.24, 0.0));
        vec3 crossRun = normalize(cross(run, vec3(-0.17, 0.15, 1.0)));
        vec3 third = cross(run, crossRun);
        vec3 brush = vec3(dot(pos, run), dot(pos, crossRun), dot(pos, third));

        float patina = chief_cloud3(pos * vec3(0.039, 0.037, 0.046)).x;
        float patchiness = chief_cloud3(pos * 0.151 + vec3(4.31, 5.72, -2.0)).x;
        vec4 abrasion = chief_cloud3(brush * vec3(0.095, 0.88, 1.25));
        float micro_chip = (resolved > 0.005)
            ? (chief_cloud3(pos * 1.45 + vec3(-2.7, 3.4, 1.9)).x * resolved)
            : 0.0;
        float scallop = 0.34 * fleck.x + 0.30 * dimple.x + 0.24 * micro_chip + 0.22 * grain.x;
        float chips = scallop + 0.14 * patchiness + 0.10 * stain.x;
        float impact = smoothstep(0.42, 0.84, 0.62 * patchiness + 0.32 * fleck.x + 0.22 * patina + 0.16 * stain.x);
        float hot = smoothstep(-0.32, 0.78, 0.65 * patina + 0.35 * stain.x + 0.60 * high);
        float loss = (0.58 + 0.78 * hot) * max(exposed, 0.40 * chief_lobe(sd - 1.25, 2.20) * ao_open)
                   + 0.34 * high * impact + 0.92 * chips + 0.06 * high;

        float scrape = 0.0;
        if (chart)
        {
            float row = floor(brush.z / 5.7);
            float offset = chief_hash(ivec3(int(row), id, 156));
            float w = 0.12 + 0.26 * foot;
            float across = mod(brush.z, 5.7) - 2.85 - 1.88 * offset + 0.045 * dimple.x;
            float span = chief_cloud3(vec3(brush.x * 0.064, brush.y * 0.151, row * 3.7)).x;
            float traces = chief_lobe(across, w)
                         + 0.47 * chief_lobe(across - 0.51, w * 0.67)
                         + 0.28 * chief_lobe(across + 0.76, w);
            scrape = traces * smoothstep(0.33, 0.74, span + 0.16 * fleck.x + 0.13 * grain.x)
                   * (0.24 + 0.76 * high) * 0.235 / w;
        }
        if (id == 45)
        {
            float drag = chief_lobe(chief_rail_dist(st, vec2(409.0, 389.0), vec2(421.0, 402.0)), 0.39);
            drag += chief_lobe(chief_rail_dist(st, vec2(453.0, 405.0), vec2(468.0, 387.0)), 0.24);
            drag += chief_lobe(chief_rail_dist(st, vec2(458.0, 402.0), vec2(469.0, 390.0)), 0.14);
            scrape += drag * (0.82 + 0.43 * chips);
        }

        float rub = smoothstep(0.45, 1.04, loss + 0.26 * abrasion.x + 0.38 * impact);
        float scuff = high * impact * smoothstep(-0.15, 0.72, abrasion.x + 0.32 * fleck.x);
        loss = loss * (1.0 - 0.81 * groove) + 1.48 * scrape + 0.18 * scuff;
        float primer = smoothstep(1.06, 1.22, loss);
        float metal = smoothstep(1.22, 1.40, loss);

        vec3 paint = mix(vec3(0.041, 0.063, 0.012), vec3(0.11, 0.139, 0.034),
                         chief_sat(0.42 + 0.48 * patina + 0.16 * patchiness + 0.26 * tone));
        paint *= 1.0 - 0.62 * groove - 0.41 * contact + 0.04 * bevel - 0.12 * rub;
        paint = mix(paint, vec3(0.158, 0.166, 0.078), chief_sat(0.36 * scuff + 0.22 * scrape + 0.08 * rub));
        albedo = mix(paint, vec3(0.132, 0.113, 0.068), primer);
        albedo = mix(albedo, vec3(0.032, 0.032, 0.029), metal);
        F = mix(vec3(0.052, 0.054, 0.041), vec3(0.38, 0.37, 0.33), metal);
        rough = mix(0.363 + 0.055 * patina + 0.038 * stain.x - 0.108 * rub + 0.12 * groove + 0.13 * scuff + 0.081 * primer,
                    0.332 + 0.082 * dimple.x, metal);
        coatAmount = 0.084 * (1.0 - primer) * (1.0 - 0.68 * scuff);

        // Fine 3D bind-space micro-slope (rolled edge & thigh groove normals already in Track 4 baked normal!)
        slope_b = (0.006 + 0.024 * primer) * grain.yzw + 0.008 * dimple.yzw + 0.012 * fleck.yzw
                + 0.016 * scuff * (crossRun * abrasion.z + third * abrasion.w)
                + 0.071 * primer * (1.0 - metal) * (0.48 * dimple.yzw + 0.31 * fleck.yzw)
                + 0.006 * chief_cloud3(pos * vec3(0.24, 0.13, 1.88)).yzw;

        // Only add analytical thigh groove slope if Track 4 bake is disabled (anti-double-relief!)
        if (!has_synth_pbr && id == 32 && st.x > 122.0 && st.y > 265.0)
            slope_w -= 0.49 * chief_lobe(seam, 1.08) * (T * relief.x + B * relief.y);
    }
    else if (id == 66)
    {
        // Glossy blue status indicator
        albedo = vec3(0.056, 0.098, 0.136);
        F = vec3(0.057);
        rough = 0.246;
        coatAmount = 0.32;
        emission = vec3(0.42, 0.76, 1.16);
    }
    else if (id == 67)
    {
        // Segmented bellows / wrist cuff (violet graphite finish)
        float fold = (pos.z < 351.0) ? sin(pos.z * 3.0) : cos(pos.z * 1.5);
        float polishing = smoothstep(0.4, 0.96, abs(uv.x));
        albedo = vec3(0.013, 0.009, 0.018) * (1.0 + 0.18 * tone + 0.096 * fold);
        F = vec3(0.036, 0.031, 0.043);
        rough = 0.645 + 0.04 * stain.x - 0.044 * polishing - 0.025 * fold;
        fuzz = 0.50;
        slope_b = 0.023 * grain.yzw + 0.049 * fleck.yzw;
        if (pos.z < 435.0 || pos.z > 485.0)
        {
            albedo *= vec3(0.50, 0.66, 0.59);
            rough += 0.11;
            fuzz = 0.72;
        }
    }
    else if (id == 69 || id == 43 || id == 35)
    {
        // Glove fingers / palm grip / boot upper rubber
        float pad = sin(pos.z * 2.4 + 0.43 * pos.x);
        albedo = vec3(0.019, 0.018, 0.023) * (1.0 + 0.25 * tone + 0.074 * pad);
        rough = 0.716 + 0.056 * dimple.x;
        fuzz = 0.61;
        slope_b = 0.077 * grain.yzw + 0.049 * dimple.yzw;
        slope_w = 0.043 * pad * T * fine;
    }
    else if (id == 41 || (id == 0 && pos.x < -28.0 && pos.z < 668.0 && st.y > 112.0 && st.y < 130.0))
    {
        // Neck seal (ID 41 & helmet center wedge ID 0, exact new.glsl:153-174)
        float returnMask = smoothstep(652.0, 657.0, pos.z) * (1.0 - smoothstep(-43.0, -29.0, pos.x));
        vec3 returnN = normalize(rot_w * normalize(vec3(-1.0, pos.y * 0.028, -1.18)));
        if (dot(returnN, fn) > 0.0)
            n = normalize(mix(n, returnN, returnMask));

        vec2 a = abs(st - vec2(250.25, 135.45)) - vec2(19.6, 1.75);
        vec2 b = abs(st - vec2(250.25, 149.35)) - vec2(19.6, 2.05);
        float recess = min(length(max(a, vec2(0.0))) + min(0.0, max(a.x, a.y)),
                           length(max(b, vec2(0.0))) + min(0.0, max(b.x, b.y))) - 3.6;
        float mask = (1.0 - smoothstep(-1.1, 0.24, recess)) * (1.0 - smoothstep(-11.0, 6.0, pos.x));
        float rib = 1.0 - smoothstep(2.0, 4.6, recess);
        float frame = (1.0 - mask) * rib * (1.0 - smoothstep(146.0, 158.0, st.y));
        float piping = chief_lobe(recess - 0.83, 0.82);

        albedo = mix(vec3(0.0080, 0.0085, 0.0108), vec3(0.0052, 0.0054, 0.0068), mask) * (1.0 + 0.12 * tone);
        albedo += vec3(0.0030, 0.0032, 0.0042) * frame;
        F = vec3(0.026, 0.027, 0.032) + frame * vec3(0.016, 0.015, 0.018) - 0.010 * mask;
        albedo += vec3(0.0038, 0.0040, 0.0050) * frame * (1.0 + piping);
        rough = 0.54 + 0.12 * mask - 0.15 * frame + 0.035 * stain.x - 0.065 * piping;
        slope_b = 0.015 * grain.yzw + 0.010 * dimple.yzw;
    }
    else if (id == 2 || id == 7 || id == 17 || id == 60 || id == 42 || id == 0)
    {
        // Dark hardware / vent interior / dogleg channel / helmet underside
        albedo = vec3(0.012, 0.013, 0.016) * (1.0 + 0.14 * tone);
        F = vec3(0.028);
        rough = 0.58 + 0.05 * tone;
        slope_b = 0.04 * grain.yzw;
    }
    else
    {
        // FLEX SUIT CARRIER (two-scale ballistic weave + directional GGX + collar + joint laminate)
        float ay = abs(pos.y);
        float arm = smoothstep(84.0, 103.0, ay);
        float throat = (id == 45) ? (smoothstep(557.0, 579.0, pos.z) * (1.0 - smoothstep(40.0, 57.0, ay))) : 0.0;
        float shoulder = chief_lobe(ay - 73.0, 37.0) * chief_lobe(pos.z - 541.0, 55.0);
        float elbow = arm * chief_lobe(pos.z - 449.0, 24.0);
        float hip = (1.0 - arm) * chief_lobe(pos.z - 393.0, 42.0);
        float knee = chief_lobe(pos.z - 219.0, 27.0);
        float ankle = chief_lobe(pos.z - 90.0, 23.0);
        float joint = max(max(elbow, knee), max(ankle, throat));
        float coverage = chief_sat(1.37 * max(max(joint, hip), shoulder));
        float side = (pos.y >= 0.0) ? 1.0 : -1.0;

        float lift = pos.z + 0.17 * pos.x + 0.12 * ay;
        lift = mix(lift, pos.z + 0.0029 * pos.y * pos.y - 0.06 * pos.x, throat);
        float bend = 0.52 * lift + 0.61 * sin(0.103 * pos.x + 0.067 * ay) + 0.25 * stain.x;
        float compression = joint * (0.5 + 0.5 * cos(0.255 * lift + 0.13 * pos.x));
        float valley = pow(0.5 + 0.5 * cos(bend), 3.0);

        // Two-scale ballistic diamond-cord + micro-braid weave (normals & cavity AO baked in Track 4
        // when has_synth_pbr; analytical band-limited fallback when HALO_SURFACE_BAKE_CHIEF=0)
        const mat2 rot_b = mat2(0.804, 0.595, -0.595, 0.804);
        vec2 m_rot = rot_b * st;
        vec2 mp = m_rot * vec2(0.46, 0.44);
        float c_x = cos(2.0 * CHIEF_PI * mp.x);
        float c_y = cos(2.0 * CHIEF_PI * mp.y);
        float meso_crown = 0.5 * (c_x + c_y);
        float meso_cell = c_x * c_y;
        float weave_h = clamp(0.5 + 0.38 * meso_crown + 0.12 * meso_cell, 0.0, 1.0);

        vec2 braid = m_rot * vec2(1.22, 1.18);
        float pick = cos(CHIEF_PI * braid.x) * cos(CHIEF_PI * braid.y);
        vec2 bundles = sin(2.0 * CHIEF_PI * braid);
        float pack = mix(bundles.y, bundles.x, 0.5 + 0.47 * pick);

        float weave_ao = has_synth_pbr
            ? clamp(baked_orm.r, 0.38, 1.0)
            : mix(0.78, mix(0.56, 1.0, weave_h), meso_resolved);
        float crown_spec = smoothstep(0.54, 0.96, weave_ao);

        vec3 up_b = vec3(0.18, 0.14 * side, 1.0);
        vec3 n_bind = normalize(transpose(rot_w) * n);
        vec3 hoop_b = cross(up_b, n_bind);
        float flank = hip + shoulder;
        strand_b = up_b + 0.22 * hoop_b * side;
        stretch = mix(1.16, 1.54, coverage) - 0.18 * compression;

        // Anti-double-relief: micro-grain/fleck only; do not stack macro fold bumps over joint geometry
        slope_b = 0.020 * grain.yzw + 0.016 * fleck.yzw;
        if (!has_synth_pbr)
        {
            vec2 s_xy = sin(2.0 * CHIEF_PI * mp);
            vec2 g_meso_st = transpose(rot_b) * (0.72 * s_xy + 0.28 * vec2(s_xy.x * c_y, c_x * s_xy.y));
            vec2 g_fine_st = transpose(rot_b) * bundles;
            vec2 g_st = 0.26 * meso_resolved * g_meso_st + 0.14 * resolved * g_fine_st;
            slope_w += T * g_st.x + B * g_st.y;
        }

        float seal = 1.0 - smoothstep(0.51, 1.51, -sd);
        float rub = chief_lobe(sd + 2.45, 1.35) * smoothstep(-0.53, 0.64, 0.70 * stain.x + 0.48 * fleck.x + 0.16 * dimple.x);
        float welt = chief_lobe(sd + 0.97, 0.37);
        float taut = chief_sat(0.81 * coverage + 0.14 * flank - 0.38 * compression + 0.31 * rub);

        // Dark ballistic graphite/black (unmistakably black with clear cord-crown vs valley contrast)
        float crown_lift = mix(0.68, 1.24, crown_spec);
        albedo = vec3(0.0155, 0.0165, 0.0195) * crown_lift
               * (1.0 + 0.14 * tone + 0.14 * resolved * pick - 0.30 * joint * valley + 0.16 * rub);
        F = mix(vec3(0.024, 0.025, 0.030), vec3(0.048, 0.050, 0.058),
                clamp(0.45 * taut + 0.55 * crown_spec, 0.0, 1.0));
        rough = mix(0.58, 0.37, crown_spec) - 0.09 * taut + 0.033 * stain.x
              + 0.07 * joint * valley - 0.06 * rub + 0.025 * resolved * pack;
        fuzz = 0.15 * (1.0 - coverage);
        albedo = mix(albedo, vec3(0.0085, 0.0092, 0.0112) * (0.58 + 0.65 * welt), seal);
        F = mix(F, vec3(0.022, 0.023, 0.028) * (0.75 + 0.45 * welt), seal);
        rough = mix(rough, 0.64 - 0.14 * welt, seal);

        // Throat collar laminated folds (suit.glsl:52-66; geometric folds supply macro normal)
        if (id == 45 && pos.z > 537.0 && pos.x > 0.0)
        {
            float arch = 0.71 * (pos.z - 578.0 - pos.x + 30.0) - 0.016 * pos.y * pos.y;
            float lip = max(chief_lobe(arch - 11.0, 6.2),
                            max(chief_lobe(arch + 4.9, 6.9), chief_lobe(arch + 22.4, 8.0)));
            float pressed = max(chief_lobe(arch - 3.5, 1.5), chief_lobe(arch + 13.3, 1.72));
            float collar = smoothstep(4.0, 15.0, pos.x) * (1.0 - smoothstep(39.0, 51.0, ay)) * smoothstep(538.0, 556.0, pos.z);
            float sealEdge = chief_lobe(sd + 1.47, 0.93);
            float gloss = chief_sat(0.36 + 0.38 * lip + 0.30 * sealEdge - 0.41 * pressed + 0.15 * stain.x);
            albedo = mix(albedo, vec3(0.0150, 0.0152, 0.0185) * mix(0.86, 1.06, crown_spec)
                                 * (0.64 + 0.58 * lip - 0.38 * pressed + 0.09 * tone), collar);
            F = mix(F, vec3(0.034, 0.034, 0.040) * (0.80 + 0.48 * gloss), collar);
            rough = mix(rough, 0.52 - 0.21 * gloss + 0.032 * fleck.x, collar);
            slope_b = mix(slope_b, 0.010 * grain.yzw + 0.012 * stain.yzw + 0.008 * dimple.yzw, collar);
            stretch = mix(stretch, 1.24, collar);
            strand_b = mix(strand_b, vec3(0.8, 0.01 * pos.y, 1.0), collar);
        }

        // Joint compression laminate (suit.glsl:69-111; geometric folds supply macro normal)
        if (id == 30 || id == 31 || id == 33 || id == 34 || id == 45)
        {
            float z = pos.z;
            float x = pos.x;
            float flex = 0.0;
            float crown = 0.0;
            vec3 across = vec3(0.0, 0.0, 1.0);
            if (id == 31)
            {
                float e = z - 457.0 - 0.19 * (ay - 124.0) - 0.055 * x - 0.003 * (ay - 124.0) * (ay - 124.0);
                float w = z - 362.0 - 0.16 * (ay - 144.0) - 0.08 * x;
                flex = max(1.0 - smoothstep(15.0, 23.0, abs(e)), 1.0 - smoothstep(8.0, 14.0, abs(w)));
                crown = max(max(chief_lobe(e + 11.5, 4.55), chief_lobe(e, 4.86)), chief_lobe(e - 11.6, 4.91));
                crown = max(crown, max(chief_lobe(w + 4.1, 3.6), chief_lobe(w - 4.2, 3.48)));
                across = vec3(-0.055, -side * (0.19 + 0.006 * (ay - 124.0)), 1.0);
            }
            else if (id == 34)
            {
                float h = z - 385.0 - 0.79 * (ay - 37.0) + 0.004 * (ay - 37.0) * (ay - 37.0) + 0.04 * x;
                flex = (1.0 - smoothstep(13.0, 23.0, abs(h))) * smoothstep(11.0, 22.0, ay);
                crown = max(chief_lobe(h + 6.8, 5.9), chief_lobe(h - 6.8, 5.9));
                across = vec3(0.04, side * (-0.79 + 0.008 * (ay - 37.0)), 1.0);
            }
            else if (id == 45)
            {
                float a = ay - 72.0 - 0.0029 * (z - 542.0) * (z - 542.0) + 0.082 * x;
                flex = (1.0 - smoothstep(9.0, 16.0, abs(a))) * smoothstep(54.0, 65.0, ay)
                     * smoothstep(491.0, 512.0, z) * (1.0 - smoothstep(577.0, 598.0, z));
                crown = max(chief_lobe(a + 4.5, 3.83), chief_lobe(a - 5.3, 4.19));
                across = vec3(0.082, side, -0.0058 * (z - 542.0));
            }
            else if (id == 33)
            {
                float k = z - 224.0 + 0.21 * x - 0.0031 * (ay - 68.0) * (ay - 68.0);
                flex = 1.0 - smoothstep(21.0, 31.0, abs(k));
                crown = max(max(chief_lobe(k + 14.0, 5.8), chief_lobe(k, 5.88)), chief_lobe(k - 14.0, 6.1));
                across = vec3(0.21, -0.0062 * side * (ay - 68.0), 1.0);
            }
            else
            {
                float a = z - 79.0 + 0.11 * x - 0.0029 * (ay - 87.0) * (ay - 87.0);
                flex = 1.0 - smoothstep(14.0, 22.0, abs(a));
                crown = max(chief_lobe(a + 6.7, 5.83), chief_lobe(a - 6.6, 5.53));
                across = vec3(0.11, -0.0058 * side * (ay - 87.0), 1.0);
            }
            flex *= smoothstep(0.89, 3.8, -sd);
            float gloss = chief_sat(0.12 + 0.66 * crown + 0.11 * stain.x + 0.09 * rub);
            albedo = mix(albedo, vec3(0.0150, 0.0152, 0.0188) * mix(0.86, 1.06, crown_spec)
                                 * (0.52 + 0.76 * crown + 0.09 * tone), flex);
            F = mix(F, vec3(0.034, 0.034, 0.040) * (0.78 + 0.50 * gloss), flex);
            rough = mix(rough, 0.52 - 0.22 * gloss + 0.028 * fleck.x, flex);
            slope_b = mix(slope_b, 0.010 * grain.yzw + 0.014 * stain.yzw + 0.008 * dimple.yzw, flex);
            stretch = mix(stretch, 1.24, flex);
            strand_b = mix(strand_b, across, flex);
            fuzz *= (1.0 - flex);
        }
    }

    // =========================================================================
    // Post-branch overrides (exact new.glsl:183-250 + rear.glsl)
    // =========================================================================

    // Helmet crown dark metal insert (new.glsl:183-187)
    if (id == 0 && st.x > 205.0 && st.x < 282.0 && st.y > 162.0 && st.y < 194.0 && pos.z > 672.0)
    {
        albedo = vec3(0.018, 0.021, 0.023) * (0.94 + 0.31 * tone);
        F = vec3(0.109, 0.117, 0.121);
        rough = 0.434 + 0.08 * stain.x;
    }

    // Side torso dogleg worn silver lip + smoked channel glow (new.glsl:188-200)
    if (id == 42)
    {
        float rail = min(chief_rail_dist(st, vec2(245.0, 359.0), vec2(222.0, 417.0)),
                         chief_rail_dist(st, vec2(222.0, 417.0), vec2(228.0, 474.0)));
        float glint = chief_lobe(rail, 0.94 + 0.27 * stain.x);
        F = mix(F, vec3(0.22, 0.27, 0.28), glint);
        albedo = mix(albedo, vec3(0.086, 0.108, 0.12) * (0.92 + 0.34 * tone), glint);
        rough = mix(rough, 0.381, glint);

        float track = min(chief_rail_dist(st, vec2(253.0, 366.0), vec2(230.0, 417.0)),
                          chief_rail_dist(st, vec2(230.0, 417.0), vec2(235.0, 469.0)));
        emission += vec3(0.009, 0.019, 0.034) * chief_lobe(track, 3.0) * max(0.0, 0.98 + 0.78 * stain.x + 0.54 * fleck.x);
    }

    // Backpack intake throats (new.glsl:201-217)
    if (id == 53)
    {
        vec2 a = (st - vec2(398.2, 129.8)) / vec2(5.4, 6.1);
        vec2 b = (st - vec2(411.0, 128.5)) / vec2(5.4, 6.1);
        vec2 c = (st - vec2(440.0, 132.0)) / vec2(16.0, 3.8);
        vec2 q = (abs(a.x) < abs(b.x)) ? a : b;
        if (st.x > 419.0 && st.x < 461.0)
            q = c;
        float border = max(abs(q.x), abs(q.y));
        float aperture = 1.0 - smoothstep(0.78, 1.03, border);
        float shade = aperture * (1.0 - smoothstep(-0.70, 0.87, q.y));
        albedo = mix(albedo, vec3(0.004, 0.006, 0.003), shade);
        F *= (1.0 - 0.85 * shade);
        rough += 0.17 * shade;
        n = normalize(mix(n, fn, aperture * 0.46));
    }

    // Rear shoulder matte elastomer seat (new.glsl:220-233)
    if (id == 45 && !green)
    {
        float edgeMask = smoothstep(51.0, 64.0, abs(pos.y))
                       * (1.0 - smoothstep(-14.0, -2.0, pos.x))
                       * smoothstep(-64.0, -48.0, pos.x)
                       * smoothstep(578.0, 590.0, pos.z)
                       * (1.0 - smoothstep(612.0, 621.0, pos.z));
        float seal = edgeMask * smoothstep(-15.0, -7.0, sd);
        float channel = chief_lobe(sd + 1.25, 1.05);
        float bead = chief_lobe(sd + 3.61, 1.23);
        albedo = mix(albedo, vec3(0.0105, 0.0110, 0.0138) * (0.90 + 0.16 * tone - 0.50 * channel + 0.24 * bead), seal);
        rough = mix(rough, 0.74 - 0.12 * bead + 0.021 * stain.x, seal);
        F = mix(F, vec3(0.022, 0.023, 0.028) * (0.92 + 0.30 * bead - 0.40 * channel), seal);
        fuzz *= (1.0 - seal);
        stretch = mix(stretch, 1.0, seal);
        slope_b = mix(slope_b, 0.016 * grain.yzw + 0.008 * dimple.yzw, seal);
    }

    // Rear lateral waist roll (new.glsl:234-244)
    if (id == 45 && pos.x < 4.0 && pos.z < 478.0)
    {
        float a = pos.z - 459.0 - 0.12 * (abs(pos.y) - 43.0) + 0.055 * (pos.x + 55.0);
        float ramp = smoothstep(-4.0, 32.0, -pos.x) * smoothstep(443.0, 449.0, pos.z)
                   * (1.0 - smoothstep(472.0, 478.0, pos.z)) * smoothstep(34.6, 41.6, abs(pos.y));
        float roll = max(chief_lobe(a, 4.45), chief_lobe(abs(a) - 10.0, 4.46));
        albedo = mix(albedo, vec3(0.0150, 0.0152, 0.0188) * (0.52 + 0.78 * roll + 0.09 * tone), ramp);
        F = mix(F, vec3(0.034, 0.034, 0.040) * (0.80 + 0.45 * roll), ramp);
        float flank = smoothstep(50.0, 63.0, abs(pos.y));
        rough = mix(rough, 0.50 - 0.19 * roll + 0.028 * fleck.x + 0.12 * flank, ramp);
        F *= (1.0 - 0.25 * flank * ramp);
        slope_b = mix(slope_b, 0.010 * grain.yzw + 0.014 * stain.yzw + 0.008 * dimple.yzw, ramp);
    }

    // Wrist cuff override (new.glsl:245-250)
    if (id == 67 && pos.z > 370.0 && pos.z < 435.0)
    {
        float cuff = smoothstep(387.0, 413.0, pos.z);
        albedo = vec3(0.010, 0.0105, 0.021) * (0.78 + 0.29 * cuff + 0.11 * tone);
        F = vec3(0.032, 0.034, 0.043);
        rough = 0.407 + 0.025 * stain.x;
        fuzz = 0.04;
        slope_b = 0.009 * grain.yzw + 0.012 * fleck.yzw;
    }

    // Rear equipment rail split & crest polish (rear.glsl:2-17)
    if (id == 45 && green && st.x < 318.0 && st.x > 274.0 && st.y > 350.0 && st.y < 458.0)
    {
        float sp = min(min(chief_rail_dist(st, vec2(295.0, 426.0), vec2(295.7, 437.0)),
                           chief_rail_dist(st, vec2(295.7, 437.0), vec2(304.8, 442.8))),
                       min(chief_rail_dist(st, vec2(304.8, 442.8), vec2(305.2, 450.6)),
                           chief_rail_dist(st, vec2(305.2, 450.6), vec2(301.0, 454.8))));
        float cut = chief_lobe(sp, 0.85) * smoothstep(426.0, 431.0, st.y);
        albedo *= (1.0 - 0.78 * cut);
        F *= (1.0 - 0.56 * cut);
        rough += 0.18 * cut;

        float crest = min(chief_rail_dist(st, vec2(278.0, 377.0), vec2(283.0, 417.0)),
                          chief_rail_dist(st, vec2(283.0, 417.0), vec2(286.4, 449.0)));
        float polish = chief_lobe(crest, 1.4 + 0.36 * fleck.x);
        F = mix(F, vec3(0.17, 0.205, 0.20), polish);
        rough = mix(rough, 0.32, polish);
        albedo = mix(albedo, vec3(0.092, 0.126, 0.119), polish);
    }

    // Rear frosted dual signal (rear.glsl:19-26)
    if ((id == 70 || id == 72 || id == 73) && pos.x < -96.0 && pos.y < -12.0 && pos.y > -30.0 && pos.z > 513.0 && pos.z < 527.0)
    {
        float core = 1.0 - smoothstep(3.2, 6.4, abs(pos.y + 21.9));
        float spread = (id == 72) ? (0.77 + 0.23 * core) : ((id == 73) ? 0.55 : 0.19);
        emission = vec3(0.194, 0.325, 0.46) * spread * (0.96 + 0.06 * dimple.x);
        albedo = vec3(0.052, 0.096, 0.14);
        rough = 0.37 + 0.044 * stain.x;
        F = vec3(0.034);
        coatAmount = 0.15;
    }

    // Rear backpack signal glow & lower gasket (rear.glsl:27-41)
    if (id == 53)
    {
        vec2 off = (st - vec2(462.2, 200.2)) / vec2(6.1, 5.3);
        emission += vec3(0.072, 0.137, 0.206) * exp(-0.68 * dot(off, off));
        if (st.y > 210.0)
        {
            float gasket = smoothstep(210.0, 212.0, st.y);
            float roll = chief_lobe(st.y - 235.0, 2.1);
            float seam_g = chief_lobe(st.y - 238.1, 0.93) + chief_lobe(st.y - 230.0, 0.88);
            albedo = mix(albedo, vec3(0.0115, 0.0125, 0.0160) * (1.0 + 0.42 * roll - 0.65 * seam_g + 0.19 * tone), gasket);
            F = mix(F, vec3(0.030, 0.034, 0.042) * (1.0 + 0.55 * roll - 0.75 * seam_g), gasket);
            rough = mix(rough, 0.52 - 0.16 * roll + 0.11 * seam_g, gasket);
            if (!has_synth_pbr)
                slope_w += B * (0.18 * roll * (st.y - 235.0) * gasket);
            coatAmount *= (1.0 - gasket);
        }
    }

    // Lower rear housing & blued rear latch (rear.glsl:42-64)
    if ((id == 73 || id == 74) && pos.x < -89.0 && pos.z > 502.0 && pos.z < 508.0)
    {
        albedo = vec3(0.027, 0.042, 0.057) * (1.0 + 0.36 * tone);
        F = vec3(0.074, 0.107, 0.14);
        rough = 0.41 + 0.07 * stain.x;
    }
    if ((id == 73 || id == 74 || id == 60) && pos.x < -58.0 && pos.z > 448.0 && pos.z < 482.0 && abs(pos.y) < 37.0)
    {
        float rail = chief_lobe(abs(pos.y - 4.8) - 13.3, 0.68);
        float rub = smoothstep(-0.24, 0.64, 0.90 * fleck.x + 0.45 * dimple.x + 0.42 * stain.x);
        if (id == 74)
        {
            albedo = vec3(0.021, 0.019, 0.017) * (1.0 + 0.29 * tone - 0.82 * rail);
            F = vec3(0.049, 0.045, 0.04) * (1.0 + 0.47 * rub - 0.73 * rail);
            rough = 0.53 - 0.15 * rub + 0.12 * rail;
        }
        else if (id == 73)
        {
            albedo = vec3(0.02, 0.026, 0.033) * (1.0 + 0.48 * rub);
            F = vec3(0.064, 0.085, 0.11) * (0.70 + 1.22 * rub);
            rough = 0.49 - 0.17 * rub;
        }
        else
        {
            albedo = vec3(0.002);
            F = vec3(0.012);
            rough = 0.64;
        }
    }

    if (chart && chief_brow(st) && (!has_bind_pos || (pos.x>26. && pos.z>658.)))
    {
        albedo=vec3(.022,.025,.028)*(1.+.08*tone);
        F=vec3(.081,.088,.096);
        f90=vec3(.86); rough=.374+.019*stain.x;
        stretch=1.; fuzz=0.; coatAmount=.13;
        slope_b=.015*grain.yzw;
        slope_w=vec3(0.);
    }
    if (chart && st.x<68. && st.y>=300. && st.y<366.)
    {
        vec4 m=chief_strap(st);
        float w=m.x;
        float steel=clamp(m.w*.77+m.z*.36,0.,1.);
        vec3 strap=mix(vec3(.012,.013,.016),vec3(.037,.042,.049),steel);
        albedo=mix(albedo,strap*(1.-.66*m.y),w);
        F=mix(F,mix(vec3(.03),vec3(.225,.239,.255),steel)*(1.-.73*m.y),w);
        f90=mix(f90,vec3(.77),w);
        rough=mix(rough,.645-.23*m.w-.062*m.z+.014*grain.x,w);
        fuzz*=1.-w; coatAmount*=1.-w;
        slope_b=mix(slope_b,.013*grain.yzw,w);
        slope_w*=1.-w;
        if (!has_synth_pbr && w>0.)
        {
            vec2 g=vec2(chief_strap_height(st-vec2(.25,0))-chief_strap_height(st+vec2(.25,0)),
                        chief_strap_height(st-vec2(0,.25))-chief_strap_height(st+vec2(0,.25)));
            slope_w+=.67*w*(T*g.x+B*g.y);
        }
    }

    // Apply tangent-plane micro-slope (projected cleanly in world space)
    vec3 slope_total = rot_w * slope_b + slope_w;
    slope_total -= n * dot(slope_total, n);
    float sl = length(slope_total);
    if (sl > 0.42)
        slope_total *= 0.42 / sl;
    n = normalize(n + slope_total);
    if (dot(n, fn) < 0.08)
        n = normalize(mix(fn, n, 0.45));

    // Fold directional GGX, grazing fibers, and clearcoat into Halo PT-native single-lobe GGX
    vec3 strand_w = rot_w * strand_b;
    chief_fold_brdf(coatAmount, fuzz, stretch, strand_w, view_dir, albedo, n, rough, F, f90);

    // Distant Toksvig roughness floor from Track 4 mip chain (zero specular shimmer at range,
    // without flattening close-up / portrait satin sheen on waist, joint, and weave crowns).
    if (has_synth_pbr)
    {
        float dist_w = (uv_foot > 1.0e-5)
            ? smoothstep(1.10, 3.20, uv_foot)
            : smoothstep(1.40, 4.50, foot);
        rough = max(rough, baked_orm.g * (0.92 * dist_w));
    }

    out_diffuse = max(albedo, vec3(0.0));
    out_emission = max(emission, vec3(0.0));
    out_normal = n;
    out_roughness = clamp(rough, 0.115, 0.96);
    out_f0 = clamp(F, vec3(0.0), vec3(1.0));
    out_f90 = clamp(f90, vec3(0.0), vec3(1.0));
    out_skin_sss = 0.0;
}

#endif // ACTOR_CHIEF_GLSL
