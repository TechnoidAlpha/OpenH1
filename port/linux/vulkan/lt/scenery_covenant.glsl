// SCENERY_COVENANT.GLSL
//
// Physically pure procedural PBR material finishes for Halo CE Covenant scenery
// props (faithful port of Astra's covenant-props studies: storage R3, large R3,
// uplink, and field generator R2).
//
// 100% compute-safe AND fragment-safe: ZERO dFdx/dFdy/fwidth or texture() calls.
// Shared identically between lt/material_draw.frag (Mode 0 raster),
// lt/pt_eval_surface.glsl (Mode 1/2 RT primary), and
// lt/lt2_pt_wf_shade_model.comp (Mode 1/2 RT secondary bounce).
//
// Assigned family ID: PT_MAT_SCENERY_FAMILY_COV_SCENERY = 15u
// Profiles (sc_prof, 0..15):
//   0 (COV_SCENERY_STORAGE)       : scenery/c_storage/shaders/c_storage
//                                   (shared by c_storage, c_storage_large, c_uplink casing)
//   1 (COV_SCENERY_STORAGE_LARGE) : optional explicit override for c_storage_large
//   2 (COV_SCENERY_UPLINK_CASING) : optional explicit override for c_uplink part 0 casing
//   3 (COV_SCENERY_UPLINK_MAST)   : scenery/c_uplink/shaders/c_uplink
//   4 (COV_SCENERY_FIELD_ENGINE)  : scenery/c_field_generator/shaders/generator engine
//   5 (COV_SCENERY_FIELD_SHELL)   : scenery/c_field_generator/shaders/generator shell
//   6 (COV_SCENERY_FIELD_SHIELD)  : scenery/c_field_generator/shaders/generator shield
//   7 (COV_SCENERY_METAL)         : scenery/c_metalwide/shaders/c_metal

#ifndef SCENERY_COVENANT_GLSL
#define SCENERY_COVENANT_GLSL

#ifndef PT_MAT_SCENERY_FAMILY_COV_SCENERY
#define PT_MAT_SCENERY_FAMILY_COV_SCENERY 15u
#endif

#ifndef PT_DONT_UNROLL
#define PT_DONT_UNROLL
#endif

#define COV_SCENERY_STORAGE       0
#define COV_SCENERY_STORAGE_LARGE 1
#define COV_SCENERY_UPLINK_CASING 2
#define COV_SCENERY_UPLINK_MAST   3
#define COV_SCENERY_FIELD_ENGINE  4
#define COV_SCENERY_FIELD_SHELL   5
#define COV_SCENERY_FIELD_SHIELD  6
#define COV_SCENERY_METAL         7

// ---------- Math, Hashing & Nyquist-Filtered Noise Primitives ----------

float cov_sat(float x)
{
    return clamp(x, 0.0, 1.0);
}

vec3 cov_sat3(vec3 x)
{
    return clamp(x, vec3(0.0), vec3(1.0));
}

float cov_strip(float d, float w, float aa)
{
    return 1.0 - smoothstep(w, w + max(aa, 1.0e-5), abs(d));
}

float cov_ring(float d, float s)
{
    float x = d / max(s, 1.0e-5);
    return exp(-(x * x));
}

float cov_rstep(float a, float b, float x)
{
    float t = clamp((x - a) / (b - a), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

// Nyquist attenuation for frequency `freq` under footprint `foot`.
float cov_nyquist(float freq, float foot)
{
    return 1.0 - smoothstep(0.32, 0.92, freq * foot);
}

// Exact match to Astra's portrait.comp hash3 / noise (centered in [-0.5, +0.5]).
vec3 cov_hash3(vec3 p)
{
    p = fract(p * vec3(0.1031, 0.11369, 0.13787));
    p += dot(p, p.yxz + 19.19);
    return fract((p.xxy + p.yxx) * p.zyx);
}

float cov_noise_raw(vec3 p)
{
    vec3 i = floor(p);
    vec3 t = fract(p);
    t = t * t * (3.0 - 2.0 * t);
    vec3 u = vec3(1.0, 0.0, 0.0);
    vec3 v = u.yxz;
    vec3 w = u.yzx;
    return mix(
        mix(mix(cov_hash3(i).x, cov_hash3(i + u).x, t.x),
            mix(cov_hash3(i + v).x, cov_hash3(i + u + v).x, t.x), t.y),
        mix(mix(cov_hash3(i + w).x, cov_hash3(i + w + u).x, t.x),
            mix(cov_hash3(i + w + v).x, cov_hash3(i + w + u + v).x, t.x), t.y),
        t.z) - 0.5;
}

float cov_noise(vec3 p, float freq, float px)
{
    float att = cov_nyquist(freq, px);
    if (att <= 0.001)
        return 0.0;
    return cov_noise_raw(p * freq) * att;
}

float cov_noise_aniso(vec3 p, vec3 freq, float px)
{
    float fmax = max(freq.x, max(freq.y, freq.z));
    float att = cov_nyquist(fmax, px);
    if (att <= 0.001)
        return 0.0;
    return cov_noise_raw(p * freq) * att;
}

// 2-octave band-limited procedural grain: remains crisp at gameplay distances (1-4 m)
// where single-frequency ultra-fine noise (>1000 WU^-1) would Nyquist-clip to zero.
float cov_fbm2(vec3 p, float f0, float f1, float px, out float out_att)
{
    float a0 = cov_nyquist(f0, px);
    float a1 = cov_nyquist(f1, px);
    out_att = clamp(0.60 * a0 + 0.40 * a1, 0.0, 1.0);
    float s = 0.0;
    if (a0 > 0.001)
        s += 0.60 * cov_noise_raw(p * f0) * a0;
    if (a1 > 0.001)
        s += 0.40 * cov_noise_raw(p * f1) * a1;
    return s;
}

// 2-octave directional brushed-alloy streak noise filtered by effective isotropic/aniso footprint.
float cov_brush2(vec3 p, vec3 f_hi, float px, out float out_att)
{
    vec3 f_mid = f_hi * 0.44;
    float e_mid = sqrt(dot(f_mid, f_mid) * 0.45);
    float e_hi  = sqrt(dot(f_hi, f_hi) * 0.45);
    float a0 = cov_nyquist(e_mid, px);
    float a1 = cov_nyquist(e_hi, px);
    out_att = clamp(0.58 * a0 + 0.42 * a1, 0.0, 1.0);
    float s = 0.0;
    if (a0 > 0.001)
        s += 0.58 * cov_noise_raw(p * f_mid) * a0;
    if (a1 > 0.001)
        s += 0.42 * cov_noise_raw(p * f_hi) * a1;
    return s;
}

// Geometric edge curvature / bevel proxy from smooth-vs-flat normal & screen-space normal differentials
// (matching vehicle_banshee.glsl / vehicle_shade.glsl so edges & panel bevels stay active in PT).
float cov_edge_bevel(vec3 dpx, vec3 dpy, vec3 dnx, vec3 dny, vec3 geo_n, vec3 flat_n)
{
    float roll = smoothstep(0.04, 0.34, length(geo_n - flat_n));
    float dx2 = dot(dpx, dpx);
    float dy2 = dot(dpy, dpy);
    float k = 0.0;
    if (dx2 > 1.0e-10 && dot(dnx, dnx) < 0.75)
        k = max(k, sqrt(dot(dnx, dnx) / dx2));
    if (dy2 > 1.0e-10 && dot(dny, dny) < 0.75)
        k = max(k, sqrt(dot(dny, dny) / dy2));
    float curv_bevel = smoothstep(3.5, 26.0, k);
    return clamp(max(roll, curv_bevel * 0.88), 0.0, 1.0);
}

// Toksvig-safe roughness broadening: converts filtered sub-pixel micro-relief normal variance
// into isotropic GGX roughness so surfaces stay crisp close up and sparkle-free at distance.
float cov_toksvig_rough(float rough, float micro_slope_rms, float resolved_att)
{
    float subpixel_var = (1.0 - cov_sat(resolved_att)) * micro_slope_rms * micro_slope_rms;
    return sqrt(clamp(rough * rough + subpixel_var, 0.008, 0.9025));
}

// Exact match to Astra's integer-hashed cloud3 (value in [-1,1] + analytical gradient).
float cov_ihash(ivec3 cell)
{
    uvec3 c = uvec3(cell) * uvec3(0x9e3779b1u, 0x85ebca77u, 0xc2b2ae3du);
    uint h = c.x ^ c.y ^ c.z;
    h = (h ^ (h >> 16u)) * 0x7feb352du;
    h = (h ^ (h >> 15u)) * 0x846ca68bu;
    return float((h ^ (h >> 16u)) >> 8u) * (2.0 / 16777216.0) - 1.0;
}

vec4 cov_cloud3(vec3 p, vec3 freq, float px)
{
    float fmax = max(freq.x, max(freq.y, freq.z));
    float att = cov_nyquist(fmax, px);
    if (att <= 0.001)
        return vec4(0.0);
    vec3 q = p * freq;
    ivec3 i = ivec3(floor(q));
    vec3 f = fract(q);
    vec3 u = f * f * (3.0 - 2.0 * f);
    vec4 a = vec4(cov_ihash(i), cov_ihash(i + ivec3(0, 1, 0)),
                  cov_ihash(i + ivec3(0, 0, 1)), cov_ihash(i + ivec3(0, 1, 1)));
    vec4 b = vec4(cov_ihash(i + ivec3(1, 0, 0)), cov_ihash(i + ivec3(1, 1, 0)),
                  cov_ihash(i + ivec3(1, 0, 1)), cov_ihash(i + ivec3(1, 1, 1)));
    vec4 c = mix(a, b, u.x);
    vec4 d = b - a;
    vec2 e = mix(c.xz, c.yw, u.y);
    return vec4(mix(e.x, e.y, u.z),
                6.0 * f * (1.0 - f) * vec3(
                    mix(mix(d.x, d.y, u.y), mix(d.z, d.w, u.y), u.z),
                    mix(c.y - c.x, c.w - c.z, u.z),
                    e.y - e.x)) * att;
}

// Compute-safe tangent-plane UV gradients (exact Jacobian for analytical relief bump).
void cov_tangent_grads(vec3 face_n, vec3 dpx, vec3 dpy, vec2 dux, vec2 duy,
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

// Invert rigid/scaled 4x3 instance transform to recover Halo model-space coordinates.
vec3 cov_world_to_local(mat4x3 to_world, vec3 wp)
{
    vec3 c0 = to_world[0];
    vec3 c1 = to_world[1];
    vec3 c2 = to_world[2];
    vec3 d = wp - to_world[3];
    return vec3(
        dot(d, c0) / max(dot(c0, c0), 1.0e-12),
        dot(d, c1) / max(dot(c1, c1), 1.0e-12),
        dot(d, c2) / max(dot(c2, c2), 1.0e-12));
}

// Safe orthonormal tangent frame from geo_n + (grad_u, grad_v).
void cov_orthonormal_tb(vec3 n, vec3 grad_u, vec3 grad_v, out vec3 T, out vec3 B)
{
    vec3 t = grad_u - n * dot(grad_u, n);
    float tl = dot(t, t);
    if (tl > 1.0e-10)
    {
        T = t * inversesqrt(tl);
    }
    else
    {
        vec3 ref = abs(n.z) < 0.9 ? vec3(0.0, 0.0, 1.0) : vec3(0.0, 1.0, 0.0);
        T = normalize(cross(n, ref));
    }
    vec3 b = grad_v - n * dot(grad_v, n);
    float bl = dot(b, b);
    if (bl > 1.0e-10)
    {
        b = b * inversesqrt(bl);
        float sgn = dot(cross(n, T), b) < 0.0 ? -1.0 : 1.0;
        B = normalize(cross(n, T)) * sgn;
    }
    else
    {
        B = cross(n, T);
    }
}

// Energy-conserving thin clearcoat fold into unified single-lobe GGX G-buffer.
void cov_fold_coat(float coat, inout vec3 albedo, inout vec3 F0, inout float rough, out vec3 F90)
{
    float c = cov_sat(coat);
    float fmax = max(F0.r, max(F0.g, F0.b));
    vec3 base_f90 = mix(vec3(0.55, 0.58, 0.62), vec3(0.88, 0.90, 0.92), smoothstep(0.05, 0.25, fmax));
    if (c > 0.001)
    {
        float coat_a = clamp(0.049 + 0.12 * (rough - 0.32), 0.024, 0.093);
        float coat_r = sqrt(coat_a);
        albedo *= mix(1.0, 0.91, c);
        F0 = mix(F0, F0 * 0.92 + vec3(0.04), c);
        rough = mix(rough, min(rough, coat_r + 0.055), c * 0.62);
        F90 = mix(base_f90, vec3(0.92, 0.94, 0.96), c);
    }
    else
    {
        F90 = base_f90;
    }
}

// ---------- 2D Analytic Distance Helpers ----------

float cov_seg_dist(vec2 p, vec2 a, vec2 b)
{
    vec2 pa = p - a;
    vec2 ba = b - a;
    float h = clamp(dot(pa, ba) / max(dot(ba, ba), 1.0e-12), 0.0, 1.0);
    return length(pa - ba * h);
}

float cov_rect_sdf(vec2 p, vec2 half_sz, float r)
{
    vec2 q = abs(p) - half_sz + vec2(r);
    return length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - r;
}

float cov_rot_rect_sdf(vec2 p, vec2 c, vec2 half_sz, float r, float angle)
{
    vec2 u = p - c;
    float ca = cos(angle);
    float sa = sin(angle);
    vec2 q = vec2(u.x * ca + u.y * sa, u.y * ca - u.x * sa);
    return cov_rect_sdf(q, half_sz, r);
}

// Signed distance to a closed CCW/CW polygon (positive inside, negative outside)
// matching Astra's signed(a) = (edt(a) - edt(~a)) * 0.25 convention.
#define COV_POLY_EDGE(p, a, b, d2, sgn) \
    { \
        vec2 _e = (b) - (a); \
        vec2 _w = (p) - (a); \
        vec2 _q = _w - _e * clamp(dot(_w, _e) / max(dot(_e, _e), 1.0e-12), 0.0, 1.0); \
        d2 = min(d2, dot(_q, _q)); \
        bvec3 _cond = bvec3((p).y >= (a).y, (p).y < (b).y, _e.x * _w.y > _e.y * _w.x); \
        if (all(_cond) || all(not(_cond))) sgn = -sgn; \
    }

// ---------- Prop 1 & 2: Covenant Storage Crate / Large Crate / Uplink Casing ----------
// Exact procedural contours from storage/bake.py & uplink/casing.py (512 x 256 chart).

// Signed distance (> 0 inside) for the curved red enamel pods (bake.py lines 30-35).
float cov_storage_red_sdf(vec2 st)
{
    // Front/rear pods centered at x=152 and x=412; side pod centered at x=281.
    bool is_side = (st.x > 217.0 && st.x < 344.0);
    if (is_side)
    {
        vec2 p = vec2(abs(st.x - 281.0), st.y);
        float d2 = 1.0e9;
        float sgn = -1.0;
        const vec2 pts[12] = vec2[12](
            vec2(0.0, 56.0), vec2(16.0, 57.0), vec2(31.0, 62.0), vec2(43.0, 76.0),
            vec2(49.0, 96.0), vec2(48.0, 117.0), vec2(39.0, 140.0), vec2(33.0, 157.0),
            vec2(31.0, 176.0), vec2(25.0, 189.0), vec2(17.0, 197.0), vec2(0.0, 199.0));
        for (int i = 0; i < 11; i++)
            COV_POLY_EDGE(p, pts[i], pts[i + 1], d2, sgn);
        // Close symmetry axis x=0 from bottom to top
        COV_POLY_EDGE(p, pts[11], pts[0], d2, sgn);
        // Symmetry edge is interior, not an outer boundary
        float d_outer = 1.0e9;
        for (int i = 0; i < 11; i++)
            d_outer = min(d_outer, cov_seg_dist(p, pts[i], pts[i + 1]));
        return sgn * d_outer;
    }
    else
    {
        float cx = (st.x < 282.0) ? 152.0 : 412.0;
        vec2 p = vec2(abs(st.x - cx), st.y);
        float d2 = 1.0e9;
        float sgn = -1.0;
        const vec2 pts[13] = vec2[13](
            vec2(0.0, 47.0), vec2(25.0, 51.0), vec2(32.0, 61.0), vec2(36.0, 88.0),
            vec2(44.0, 119.0), vec2(52.0, 144.0), vec2(55.0, 161.0), vec2(54.0, 183.0),
            vec2(49.0, 198.0), vec2(42.0, 210.0), vec2(33.0, 218.0), vec2(21.0, 224.0),
            vec2(0.0, 227.0));
        for (int i = 0; i < 12; i++)
            COV_POLY_EDGE(p, pts[i], pts[i + 1], d2, sgn);
        COV_POLY_EDGE(p, pts[12], pts[0], d2, sgn);
        float d_outer = 1.0e9;
        for (int i = 0; i < 12; i++)
            d_outer = min(d_outer, cov_seg_dist(p, pts[i], pts[i + 1]));
        return sgn * d_outer;
    }
}

// Signed distance (> 0 inside) for protective alloy cheek plates (bake.py lines 21-28).
float cov_storage_plate_sdf(vec2 st, float red_sdf)
{
    float cx = (st.x < 282.0) ? 152.0 : 412.0;
    vec2 p = vec2(abs(st.x - cx), st.y);

    // Lower cheek plate
    float d2a = 1.0e9;
    float sgna = -1.0;
    const vec2 p1[9] = vec2[9](
        vec2(26.0, 62.0), vec2(58.0, 80.0), vec2(83.0, 99.0), vec2(94.0, 138.0),
        vec2(94.0, 228.0), vec2(58.0, 254.0), vec2(24.0, 249.0), vec2(0.0, 231.0),
        vec2(0.0, 68.0));
    for (int i = 0; i < 9; i++)
        COV_POLY_EDGE(p, p1[i], p1[(i + 1) % 9], d2a, sgna);
    // Exclude symmetry axis edge 7: (0,231)->(0,68) from outer boundary distance
    float d_outer_a = 1.0e9;
    for (int i = 0; i < 9; i++)
    {
        if (i != 7)
            d_outer_a = min(d_outer_a, cov_seg_dist(p, p1[i], p1[(i + 1) % 9]));
    }
    float sd1 = sgna * d_outer_a;

    // Upper shoulder return tab
    float d2b = 1.0e9;
    float sgnb = -1.0;
    const vec2 p2[10] = vec2[10](
        vec2(4.0, 45.0), vec2(6.0, 34.0), vec2(15.0, 26.0), vec2(25.0, 24.0),
        vec2(37.0, 24.0), vec2(49.0, 30.0), vec2(66.0, 46.0), vec2(54.0, 53.0),
        vec2(36.0, 63.0), vec2(17.0, 55.0));
    for (int i = 0; i < 10; i++)
        COV_POLY_EDGE(p, p2[i], p2[(i + 1) % 10], d2b, sgnb);
    float sd2 = sgnb * sqrt(d2b);

    return min(max(sd1, sd2), -red_sdf);
}

// Unsigned distance to engraved panel seam paths (bake.py lines 54-69).
// Clipped strictly to each physical panel (red_sdf / outer cheek triangles) so accent arcs
// never bleed across vertical panel seams into the curved front carapace or side pod.
float cov_storage_seam_dist(vec2 st, float red_sdf)
{
    float d = 1.0e5;
    float cx = (st.x < 282.0) ? 152.0 : 412.0;
    float dx = abs(st.x - cx);
    vec2 ps = vec2(dx, st.y);

    // Vertical panel boundaries x = cx +/- 58 (94, 210, 354, 470)
    d = min(d, cov_seg_dist(ps, vec2(58.0, 80.0), vec2(58.0, 254.0)));
    // Diagonal cheek slashes
    d = min(d, cov_seg_dist(ps, vec2(96.0, 138.0), vec2(54.0, 169.0)));
    // Upper stepped housing groove
    d = min(d, cov_seg_dist(ps, vec2(13.0, 13.0), vec2(9.0, 20.0)));
    d = min(d, cov_seg_dist(ps, vec2(9.0, 20.0), vec2(14.0, 26.0)));
    d = min(d, cov_seg_dist(ps, vec2(14.0, 26.0), vec2(28.0, 26.0)));
    d = min(d, cov_seg_dist(ps, vec2(28.0, 26.0), vec2(34.0, 21.0)));
    d = min(d, cov_seg_dist(ps, vec2(34.0, 21.0), vec2(41.0, 26.0)));
    d = min(d, cov_seg_dist(ps, vec2(41.0, 26.0), vec2(59.0, 26.0)));
    d = min(d, cov_seg_dist(ps, vec2(33.0, 14.0), vec2(28.0, 26.0)));

    // Front etched arc (152, 204) r=44, upper semicircle clipped to front carapace
    if (st.x < 217.0 && st.y > 152.0 && st.y < 208.0 && red_sdf > -1.0)
    {
        vec2 a = st - vec2(152.0, 204.0);
        if (a.y <= 3.0)
            d = min(d, abs(length(a) - 44.0));
    }
    // Rear U-slot (412, 157) r=22 + vertical legs
    if (st.x > 360.0)
    {
        vec2 a = st - vec2(412.0, 157.0);
        if (a.y >= 0.0)
            d = min(d, abs(length(a) - 22.0));
        d = min(d, cov_seg_dist(vec2(abs(st.x - 412.0), st.y), vec2(22.0, 57.0), vec2(22.0, 157.0)));
    }
    // Side crown arc (281, 62) r=40, y > 72, clipped cleanly to side pod
    if (st.x > 225.0 && st.x < 337.0)
    {
        vec2 a = st - vec2(281.0, 62.0);
        if (st.y >= 72.0 && red_sdf > -1.0)
            d = min(d, abs(length(a) - 40.0));
        d = min(d, abs(length(st - vec2(281.0, 32.0)) - 12.0));
        vec2 p281 = vec2(abs(st.x - 281.0), st.y);
        d = min(d, cov_seg_dist(p281, vec2(18.0, 13.0), vec2(14.0, 29.0)));
        d = min(d, cov_seg_dist(p281, vec2(14.0, 29.0), vec2(18.0, 53.0)));
        d = min(d, cov_seg_dist(p281, vec2(24.0, 191.0), vec2(16.0, 207.0)));
        d = min(d, cov_seg_dist(p281, vec2(16.0, 207.0), vec2(15.0, 246.0)));
    }
    // Cheek accent arcs: strictly clipped to lower outer cheek triangles below diagonal slash
    if (st.x > 210.0 && st.x < 246.0 && st.y > 145.0 && st.y < 188.0)
    {
        float y_diag_r = 138.0 + (248.0 - st.x) * (31.0 / 42.0);
        if (st.y > y_diag_r + 0.5)
            d = min(d, abs(length(st - vec2(247.0, 155.0)) - 24.0));
    }
    if (st.x > 58.0 && st.x < 94.0 && st.y > 150.0 && st.y < 200.0)
    {
        float y_diag_l = 138.0 + (st.x - 56.0) * (31.0 / 42.0);
        if (st.y > y_diag_l + 0.5)
        {
            d = min(d, abs(length(st - vec2(106.0, 163.0)) - 32.0));
            d = min(d, abs(length(st - vec2(105.0, 168.0)) - 21.0));
        }
    }
    return d;
}

// Analytical hardware & relief height field for storage crate / uplink casing.
// Also outputs hardware mask & slot mask so shading matches bake.py + regions.glsl.
float cov_storage_height(vec2 st, float red_sdf, float plate_sdf, float cut_d,
                         bool is_uplink_casing, out float out_fittings, out float out_hw_metal)
{
    float z = 0.37 * smoothstep(0.1, 3.0, plate_sdf)
            + 0.68 * smoothstep(-1.0, 5.0, red_sdf)
            + 0.47 * smoothstep(0.0, 26.0, red_sdf)
            - 0.55 * cov_ring(cut_d, 0.63);
    float fit = 0.0;
    float hw_m = 0.0;

    // Lower front/rear recessed vent slots at (152, 237.5) & (412, 237.5)
    float cx = (st.x < 282.0) ? 152.0 : 412.0;
    float q_vent = cov_rect_sdf(st - vec2(cx, 237.5), vec2(22.0, 3.1), 2.0);
    if (q_vent < 2.0)
    {
        float a = cov_rstep(0.74, 0.2, q_vent);
        fit = max(fit, a);
        z += -0.68 * cov_rstep(0.69, -0.64, q_vent) - 0.185 * cov_ring(q_vent - 0.23, 0.39);
    }

    // Top twin latch clasps at (cx +/- 17, 43..46)
    vec2 pt = vec2(abs(st.x - cx) - 17.0, st.y);
    if (abs(pt.x) < 16.0 && pt.y > 28.0 && pt.y < 64.0)
    {
        float q0 = cov_rect_sdf(pt - vec2(0.0, 43.0), vec2(8.6, 9.0), 4.8);
        float q1 = cov_rect_sdf(pt - vec2(0.0, 46.0), vec2(5.0, 11.3), 2.0);
        float q2 = cov_rect_sdf(pt - vec2(8.6, 41.5), vec2(3.1, 4.2), 1.4);
        float a0 = cov_rstep(0.74, 0.2, q0);
        float a1 = cov_rstep(0.74, 0.2, q1);
        float a2 = cov_rstep(0.74, 0.2, q2);
        fit = max(fit, max(a0, max(a1, a2)));
        hw_m = max(hw_m, max(a1, a2));
        z += -0.36 * cov_rstep(0.69, -0.64, q0) + 0.60 * cov_rstep(0.69, -0.64, q1)
           + 0.25 * cov_rstep(0.69, -0.64, q2);
        // Horizontal grip ribs
        float q_rib = cov_rect_sdf(vec2(pt.x, abs(abs(pt.y - 46.5) - 3.25) - 3.25), vec2(5.7, 1.0), 0.7);
        z += 0.20 * cov_rstep(0.69, -0.64, q_rib) * a1;
    }

    // Side central catch at (281, 196..201)
    if (abs(st.x - 281.0) < 16.0 && st.y > 180.0 && st.y < 218.0)
    {
        vec2 ps = st - vec2(281.0, 0.0);
        float q0 = cov_rect_sdf(ps - vec2(0.0, 201.0), vec2(9.4, 11.2), 4.0);
        float q1 = cov_rect_sdf(ps - vec2(0.0, 196.0), vec2(4.6, 12.0), 3.3);
        float q2 = cov_rect_sdf(vec2(abs(ps.x) - 8.2, ps.y - 200.0), vec2(2.0, 8.0), 1.4);
        float a = max(cov_rstep(0.74, 0.2, q0), max(cov_rstep(0.74, 0.2, q1), cov_rstep(0.74, 0.2, q2)));
        fit = max(fit, a);
        hw_m = max(hw_m, max(cov_rstep(0.74, 0.2, q1), cov_rstep(0.74, 0.2, q2)));
        z += -0.32 * cov_rstep(0.69, -0.64, q0) + 0.81 * cov_rstep(0.69, -0.64, q1)
           + 0.38 * cov_rstep(0.69, -0.64, q2);
    }

    // Side lower louvers (st.x near 281, st.y > 228)
    if (st.y > 228.0 && st.x > 215.0 && st.x < 348.0)
    {
        if (is_uplink_casing)
        {
            float near_v = abs(abs(st.x - 281.0) - 44.5);
            float vent_env = (1.0 - smoothstep(0.0, 1.1, near_v - 1.02 * (st.y - 229.0)))
                           * (1.0 - smoothstep(247.5, 248.7, st.y)) * smoothstep(229.0, 231.0, st.y);
            float rail = cov_strip(mod(st.y - 232.25 + 1.075, 2.15) - 1.075, 0.22, 0.38);
            fit = max(fit, vent_env);
            z += vent_env * (-0.58 + 0.85 * rail);
        }
        else
        {
            float row = clamp(round((st.y - 233.0) / 2.14), 0.0, 5.0);
            float qv = cov_rect_sdf(st - vec2(281.0, 233.0 + 2.14 * row), vec2(11.0 + 2.6 * row, 0.7), 0.45);
            float a = cov_rstep(0.74, 0.2, qv);
            fit = max(fit, a);
            z += -0.27 * cov_rstep(0.69, -0.64, qv);
        }
    }

    // Left-edge 8 vertical cooling slots at (34 + i*2.5, 82)
    if (st.x > 30.0 && st.x < 56.0 && st.y > 76.0 && st.y < 88.0)
    {
        float col = clamp(round((st.x - 34.0) / 2.5), 0.0, 7.0);
        float qs = cov_rect_sdf(st - vec2(34.0 + col * 2.5, 82.0), vec2(0.76, 3.55), 0.5);
        float a = cov_rstep(0.74, 0.2, qs);
        fit = max(fit, a);
        z += -0.26 * cov_rstep(0.69, -0.64, qs);
    }

    // Rear side catch at (484, 166)
    if (st.x > 475.0 && st.x < 493.0 && st.y > 152.0 && st.y < 180.0)
    {
        float q0 = cov_rect_sdf(st - vec2(484.0, 166.0), vec2(3.4, 9.0), 0.5);
        float q1 = cov_rect_sdf(st - vec2(484.0, 166.0), vec2(2.0, 5.0), 0.6);
        fit = max(fit, cov_rstep(0.74, 0.2, q0));
        hw_m = max(hw_m, cov_rstep(0.74, 0.2, q1));
        z += -0.37 * cov_rstep(0.69, -0.64, q0) + 0.38 * cov_rstep(0.69, -0.64, q1);
    }

    out_fittings = fit;
    out_hw_metal = hw_m;
    return z;
}

// Detect R3 bridge inserts along front arc (storage/bridge.py + storage/bridge.glsl).
// Returns: x = socket coverage, y = bright bowed center tongue, z = muted end caps, w = relief height.
vec4 cov_storage_bridge_eval(vec2 st, float fw_st)
{
    if (st.x < 100.0 || st.x > 204.0 || st.y < 148.0 || st.y > 205.0)
        return vec4(0.0);
    const float angles[3] = float[3](-0.78, 0.0, 0.78);
    float aa = max(0.28, 0.65 * fw_st);
    vec4 best = vec4(0.0);
    for (int i = 0; i < 3; i++)
    {
        float a = angles[i];
        vec2 along = vec2(sin(a), -cos(a));
        vec2 across = vec2(-along.y, along.x);
        vec2 c = vec2(152.0, 204.0) + 44.0 * along;
        vec2 rel = st - c;
        float lx = dot(rel, across);
        float ly = dot(rel, along);
        if (abs(lx) > 3.2 || abs(ly) > 8.0)
            continue;
        // Blackened saddle socket (bridge.py lines 61-63)
        float d_sock = cov_rect_sdf(vec2(lx, ly), vec2(2.05, 6.85), 0.95);
        float sock = 1.0 - smoothstep(-aa, aa, d_sock);
        // Bowed metallic center tongue (bridge.py lines 64-65)
        float d_bright = cov_rect_sdf(vec2(lx, ly), vec2(1.06, 3.15), 0.48);
        float bright = 1.0 - smoothstep(-aa, aa, d_bright);
        // Two short recessed end caps at y = +/- 5.0 (bridge.py lines 66-68)
        float d_end = cov_rect_sdf(vec2(lx, abs(ly) - 5.0), vec2(0.92, 0.96), 0.42);
        float ends = 1.0 - smoothstep(-aa, aa, d_end);
        float h = 0.40 * sock + 0.80 * bright * (1.0 - 0.35 * (lx * lx / 1.2)) + 0.32 * ends;
        if (sock > best.x)
            best = vec4(sock, bright, ends, h);
    }
    return best;
}

float cov_storage_total_height(vec2 uv, bool is_uplink_casing, float fw_st)
{
    vec2 st = fract(uv) * vec2(512.0, 256.0);
    float red_sdf = cov_storage_red_sdf(st);
    float plate_sdf = cov_storage_plate_sdf(st, red_sdf);
    float cut_d = min(cov_storage_seam_dist(st, red_sdf), min(abs(plate_sdf), abs(red_sdf)));
    float fit, hw_m;
    float h = cov_storage_height(st, red_sdf, plate_sdf, cut_d, is_uplink_casing, fit, hw_m);
    if (!is_uplink_casing)
    {
        vec4 br = cov_storage_bridge_eval(st, fw_st);
        h += br.w;
    }
    return h;
}

void cov_eval_storage(
    int quality, int profile,
    vec3 world_pos, vec3 local_pos, bool has_local,
    vec2 uv, vec2 duv_dx, vec2 duv_dy,
    vec3 base_diffuse, vec3 in_emission,
    vec3 geo_n, vec3 shaded_n, vec3 eye, vec3 T, vec3 B, vec3 grad_u, vec3 grad_v,
    float px, float geo_bevel,
    out vec3 out_diffuse, out vec3 out_emission, out vec3 out_normal,
    out float out_roughness, out vec3 out_f0, out vec3 out_f90)
{
    vec2 st = fract(uv) * vec2(512.0, 256.0);
    vec2 fw_uv = abs(duv_dx) + abs(duv_dy);
    float fw_st = length(fw_uv * vec2(512.0, 256.0));
    vec3 v = normalize(eye - world_pos);

    // Auto-detect c_storage_large vs c_uplink casing when sharing profile 0.
    bool is_large = (profile == COV_SCENERY_STORAGE_LARGE)
        || (profile == COV_SCENERY_STORAGE && has_local && (abs(local_pos.y) > 0.435 || abs(local_pos.x) > 0.255));
    bool is_uplink = (profile == COV_SCENERY_UPLINK_CASING)
        || (profile == COV_SCENERY_STORAGE && has_local && abs(local_pos.x) > 0.315 && abs(local_pos.y) <= 0.435);

    // Use world_pos for 3D patina/wear so every crate & triple-crate housing has unique weathering!
    vec3 p3 = world_pos;
    // Height above prop floor: exact local_pos.z in RT, monotonic UV fallback in Mode 0 raster.
    float pz = has_local ? local_pos.z : clamp((246.0 - st.y) / 246.0 * 0.84, 0.0, 0.84);

    float red_sdf = cov_storage_red_sdf(st);
    float plate_sdf = cov_storage_plate_sdf(st, red_sdf);
    float seam_d = cov_storage_seam_dist(st, red_sdf);
    float cut_d = min(seam_d, min(abs(plate_sdf), abs(red_sdf)));

    float fittings, hw_metal;
    float h0 = cov_storage_height(st, red_sdf, plate_sdf, cut_d, is_uplink, fittings, hw_metal);

    float groove = cov_rstep(0.81, 0.12, cut_d);
    float r_mask = smoothstep(-1.0, 0.6, red_sdf);
    float p_mask = smoothstep(-1.0, 0.7, plate_sdf);
    float enamel = r_mask * (1.0 - groove) * (1.0 - fittings);
    float alloy = p_mask * (1.0 - r_mask) * (1.0 - groove) * (1.0 - fittings);

    // Band-limited multi-octave procedural micro-detail (stays crisp at 0.3-4 m gameplay range,
    // rolls off cleanly without aliasing, and converts filtered variance into Toksvig roughness).
    float grain_att, brush_att, flake_att;
    float grain = cov_fbm2(p3, 340.0, 960.0, px, grain_att);
    float cloud = cov_noise(p3, 42.0, px);
    float patches = cov_noise(p3, 155.0, px);
    float tooth = cov_noise(p3, 210.0, px);
    float tint = cov_noise(p3, 24.0, px) + 0.45 * cov_noise(p3, 64.0, px);
    float metal_flake = cov_fbm2(p3, 310.0, 740.0, px, flake_att);
    float swirl = cov_noise_aniso(p3, vec3(92.0, 118.0, 64.0), px) + 0.48 * cov_noise(p3, 260.0, px);
    // Balanced subtle oxidation haze (replaces coarse low-freq vertical streaks that looked like low-res DXT)
    float haze = 0.50 * cov_noise_aniso(p3, vec3(138.0, 138.0, 74.0), px) + 0.50 * cov_noise(p3, 290.0, px);
    float brush = cov_brush2(p3, vec3(680.0, 560.0, 48.0), px, brush_att);
    vec4 grit_mid = cov_cloud3(p3, vec3(310.0), px);
    vec4 grit_hi  = cov_cloud3(p3, vec3(760.0), px);
    vec4 grit = grit_mid * 0.62 + grit_hi * 0.38;
    float grit_att = clamp(0.62 * cov_nyquist(310.0, px) + 0.38 * cov_nyquist(760.0, px), 0.0, 1.0);

    // True geometric edge curvature / bevel from flat_n + normal differentials + machined seam lips.
    float bevel = cov_sat(max(geo_bevel, 0.52 * cov_ring(cut_d - 1.25, 0.65)));

    // Base substrate -> iridescent Covenant violet-purple alloy cheeks -> deep plum-aubergine carapace pods
    // (calibrated to Classic Halo CE c_storage / c_uplink palette with physical PBR energy conservation).
    float lum = 1.0 + 0.08 * cloud + 0.07 * patches + 0.06 * grain;
    vec3 pigment = vec3(0.165, 0.105, 0.215) * lum;
    float spec_r = 0.048;
    float rough = 0.54 + 0.040 * patches;
    float coat = 0.03;

    pigment = mix(pigment, vec3(0.275, 0.078, 0.375) * (1.0 + 0.04 * cloud + 0.04 * brush + 0.05 * grain), p_mask);
    spec_r = mix(spec_r, 0.065, p_mask);
    rough = mix(rough, 0.395 + 0.038 * grain + 0.02 * cloud, p_mask);
    coat = mix(coat, 0.04, p_mask);

    float pat_b = 0.42 * cloud + 0.34 * tint + 0.24 * patches + 0.16 * grain;
    pigment = mix(pigment, vec3(0.195, 0.052, 0.168) * (1.0 + 0.24 * pat_b + 0.038 * grain), r_mask);
    spec_r = mix(spec_r, 0.028, r_mask);
    rough = mix(rough, 0.465 + 0.045 * patches, r_mask);
    coat = mix(coat, 0.15 + 0.05 * cloud, r_mask);

    // Panel join grooves & stamped hardware fittings
    pigment = mix(pigment, vec3(0.042, 0.026, 0.058) * lum, groove);
    spec_r = mix(spec_r, 0.016, groove);
    rough = mix(rough, 0.73, groove);
    coat *= (1.0 - groove);

    if (fittings > 0.001)
    {
        vec3 hw_col = mix(vec3(0.065, 0.046, 0.082), vec3(0.285, 0.245, 0.315), hw_metal) * (0.98 + 0.10 * grain);
        pigment = mix(pigment, hw_col, fittings);
        spec_r = mix(spec_r, mix(0.022, 0.125, hw_metal), fittings);
        rough = mix(rough, mix(0.67, 0.335, hw_metal), fittings);
        coat *= (1.0 - fittings);
    }

    // Surface compression (uses analytical region masks directly so violet alloy & plum enamel stay cleanly separated)
    float paint_m = enamel;
    float luma = dot(pigment, vec3(0.34, 0.51, 0.15));
    vec3 substrate = vec3(0.135, 0.088, 0.175) * (1.0 + 0.24 * (luma - 0.14) + 0.068 * tooth + 0.048 * grain);
    float wall = alloy;
    vec3 alloy_s = vec3(0.265, 0.072, 0.365) * (1.0 + 0.65 * (luma - 0.19) + 0.072 * tooth);
    vec3 oxide_s = vec3(0.172, 0.044, 0.150) * (1.0 + 1.35 * (pigment.r - 0.195) + 0.064 * tooth + 0.09 * patches);
    vec3 base_p = mix(mix(substrate, alloy_s, wall), oxide_s, paint_m);
    float recess = 1.0 - smoothstep(0.035, 0.105, max(pigment.r, pigment.b));
    float key_metal = smoothstep(0.082, 0.113, spec_r);
    float det_p = clamp(recess + 0.79 * key_metal * (1.0 - smoothstep(0.115, 0.124, spec_r)), 0.0, 1.0);
    pigment = mix(base_p, pigment * 0.80, det_p);
    spec_r *= 0.74;
    coat *= 0.62;

    vec3 albedo = pow(max(pigment, vec3(0.0)), vec3(2.2)) * (1.0 + 0.15 * grain + 0.08 * patches);
    vec3 F = vec3(spec_r) * vec3(1.06, 0.72, 1.24) * (1.0 + 0.16 * cloud + 0.11 * grain);
    rough = rough + 0.052 * grain + 0.042 * patches;

    float scar = smoothstep(0.38, 0.64, patches + 0.34 * grain + 0.38 * bevel);
    float wear0 = scar * bevel;
    albedo = mix(albedo, vec3(0.092, 0.062, 0.125), wear0 * 0.45);
    F = mix(F, vec3(0.225, 0.145, 0.285), wear0 * 0.75);
    rough = mix(rough, 0.325, wear0);

    // Front etched arc & crown patina gradient (plum-aubergine carapace finish)
    float pigment_mask = r_mask * (1.0 - fittings);
    vec2 arc = st - vec2(152.0, 204.0);
    float d_arc = length(arc) - 44.0;
    float catches = 1.0 - smoothstep(2.85, 3.87, min(abs(arc.x), abs(abs(arc.x) * 0.711 + arc.y * 0.703)));
    float outer = (1.0 - smoothstep(43.0, 45.0, abs(arc.x))) * (1.0 - smoothstep(194.0, 200.0, st.y));
    float arc_mask = (1.0 - smoothstep(1.74, 2.87, abs(d_arc))) * (1.0 - catches) * outer * step(154.0, st.y);
    if (arc_mask > 0.001)
    {
        float gloss_line = exp(-pow((d_arc + 0.996) / 0.356, 2.0));
        float cut_a = 1.0 - smoothstep(0.13, 0.81, abs(d_arc));
        vec3 patina = vec3(0.0155, 0.0030, 0.0145) * (1.0 + 0.26 * tint + 0.20 * patches + 0.16 * metal_flake);
        patina *= 1.0 - 0.82 * cut_a + 0.18 * gloss_line;
        albedo = mix(albedo, patina, arc_mask);
        F = mix(F, vec3(0.020, 0.010, 0.024) + vec3(0.007, 0.004, 0.009) * gloss_line - vec3(0.013, 0.007, 0.015) * cut_a, arc_mask);
        rough = mix(rough, 0.545 - 0.029 * gloss_line + 0.19 * cut_a, arc_mask);
        coat = mix(coat, 0.066 * (1.0 - cut_a), arc_mask);
        pigment_mask = mix(pigment_mask, 1.0, arc_mask);
    }

    bool side = (st.x > 217.0 && st.x < 344.0);
    vec2 center = vec2(side ? 281.0 : (st.x < 217.0 ? 152.0 : 412.0), side ? 113.0 : 142.0);
    vec2 q_c = (st - center) / vec2(43.0, side ? 67.0 : 75.0);
    float crown = exp(-dot(q_c, q_c) * 1.88);
    float cap = 1.0 - smoothstep(39.0, 48.0, length(arc));
    float crown_rim = length(st - vec2(281.0, 62.0)) - 40.0;
    float join = step(73.0, st.y) * (1.0 - smoothstep(1.03, 2.3, abs(crown_rim)));
    if (join > 0.001)
    {
        float inner = 1.0 - smoothstep(0.12, 0.73, abs(crown_rim));
        albedo = mix(albedo, vec3(0.014, 0.0030, 0.013) * (1.0 - 0.78 * inner + 0.15 * metal_flake), join);
        F = mix(F, vec3(0.018, 0.009, 0.022) * (1.0 - 0.55 * inner), join);
        rough = mix(rough, 0.57 + 0.098 * inner, join);
        pigment_mask = max(pigment_mask, join);
    }

    float temper = smoothstep(-0.32, 0.36, tint);
    float ox = clamp(0.24 + 1.02 * crown + 0.12 * temper - 0.065 * cap, 0.12, 1.42);
    albedo *= mix(vec3(1.0), vec3(1.18, 0.78, 1.14) * ox, pigment_mask);
    albedo += vec3(0.0036, 0.0005, 0.0032) * (pigment_mask * pow(max(0.0, 0.35 + 0.85 * temper), 2.0) * (crown + 0.55 * float(side)));
    F *= 1.0 - pigment_mask * (0.52 - 0.36 * crown);
    rough += pigment_mask * (0.062 - 0.135 * crown);
    coat *= 1.0 - pigment_mask * (0.68 - 0.58 * crown);

    // Subtle tonal shading on upright plated lips (preserves violet saturation)
    float plated = (1.0 - pigment_mask) * (1.0 - catches * arc_mask);
    float upright = 1.0 - smoothstep(0.14, 0.72, abs(shaded_n.z));
    float lip = smoothstep(0.078, 0.241, pz) * upright * plated;
    albedo *= mix(vec3(1.0), vec3(0.82, 0.76, 0.88), lip);
    F *= 1.0 - 0.22 * lip;

    // Large crate position-dependent housing variation (large/casting.glsl)
    if (is_large)
    {
        vec4 med = cov_cloud3(p3, vec3(110.0, 126.0, 47.0), px);
        vec4 dots = cov_cloud3(p3, vec3(488.0), px);
        float rubbed = cov_noise_aniso(p3, vec3(22.0, 38.0, 629.0), px);
        float lpat = med.x * 0.45 + cov_noise(p3, 17.0, px) * 0.63 + patches * 0.24 + dots.x * 0.17;
        float ledge = clamp(bevel * 1.35 + 0.87 * (1.0 - smoothstep(0.02, 0.105, pz)), 0.0, 1.0);
        float lbrush = cov_noise_aniso(p3, vec3(794.0, 491.0, 21.0), px);
        float lpolish = smoothstep(0.20, 0.48, rubbed + lpat * 0.38 + grain * 0.39) * ledge;
        vec3 mottled = albedo * vec3(1.02, 0.94, 1.04) * (1.0 + 0.22 * lpat + 0.11 * dots.x);
        albedo = mix(albedo, mottled, enamel);
        albedo *= 1.0 + alloy * (0.105 * lbrush + 0.105 * lpat);
        albedo = mix(albedo, vec3(0.088, 0.048, 0.132), lpolish * 0.55);
        F = mix(F, F * vec3(1.06, 0.92, 1.12), alloy);
        F = mix(F, vec3(0.225, 0.145, 0.285), lpolish * 0.70);
        rough = rough + 0.055 * lpat + 0.042 * alloy * lbrush - 0.125 * lpolish;
        coat = clamp(coat + 0.032 * enamel, 0.0, 1.0) * (1.0 - lpolish);
        float top_d = smoothstep(0.73, 0.815, pz);
        F *= 1.0 - 0.22 * top_d;
        albedo *= 1.0 - 0.24 * top_d;
        rough += 0.035 * top_d;
    }

    // Material regions refinement (crisp Covenant iridescent violet-purple alloy & deep plum carapace)
    float edge_f = pow(1.0 - cov_sat(dot(shaded_n, v)), 3.0);
    float burnish = smoothstep(0.18, 0.52, 0.52 * swirl + 0.58 * grain + 0.48 * bevel);
    float edge_c = smoothstep(0.20, 0.62, bevel + 0.20 * swirl + 0.16 * grain);
    float coat_e = enamel * (1.0 - 0.81 * edge_c) * (0.65 + 0.35 * crown);
    albedo *= 1.0 + enamel * (0.09 * haze + 0.08 * swirl + 0.10 * metal_flake);
    // Deep plum / aubergine-violet Covenant carapace F0 + restrained clearcoat
    vec3 carapace_f0 = mix(vec3(0.048, 0.016, 0.064), vec3(0.105, 0.030, 0.132), crown * 0.45 + edge_f * 0.55);
    carapace_f0 *= (1.0 + 0.14 * metal_flake + 0.06 * grit.x);
    rough = mix(rough, 0.355 + 0.042 * swirl + 0.035 * metal_flake + 0.075 * edge_c, coat_e);
    F = mix(F, carapace_f0, coat_e);
    coat = mix(coat, 0.28 + 0.06 * crown + 0.04 * metal_flake, coat_e);

    // Rich iridescent Covenant violet-purple anodized metallic cheek plates
    float clean = smoothstep(-0.36, 0.34, 0.38 * haze + 0.58 * brush + 0.30 * patches);
    float scoured = smoothstep(0.24, 0.56, 0.64 * grain + 0.32 * patches + 0.40 * bevel + 0.18 * (1.0 - pz));
    float shoe = 1.0 - smoothstep(0.044, 0.275, pz);
    float buff = cov_sat(0.26 + 0.34 * clean + 0.40 * scoured + 0.08 * shoe);
    vec3 metal = mix(vec3(0.048, 0.009, 0.098), vec3(0.118, 0.022, 0.215), buff);
    metal *= 1.0 + 0.22 * brush + 0.14 * swirl + 0.18 * grit.x;
    albedo = mix(albedo, metal, alloy * 0.80);
    vec3 alloy_f0 = mix(vec3(0.125, 0.026, 0.205), vec3(0.320, 0.068, 0.455), buff);
    alloy_f0 = mix(alloy_f0, vec3(0.240, 0.075, 0.520), edge_f * 0.30);
    F = mix(F, alloy_f0, alloy);
    rough = mix(rough, 0.42 - 0.16 * buff + 0.055 * brush + 0.035 * grit.x, alloy);
    coat *= 1.0 - alloy;

    // Dark anodized charcoal-violet top housing, ears & corner guards
    float graphite = (1.0 - max(max(alloy, enamel), max(fittings, groove)));
    float pits = smoothstep(0.18, 0.46, grit.x + 0.36 * grain + 0.28 * patches);
    albedo = mix(albedo, vec3(0.020, 0.010, 0.034) * (1.0 + 0.22 * swirl + 0.30 * grain - 0.28 * pits), graphite);
    F = mix(F, vec3(0.065, 0.038, 0.092) + burnish * vec3(0.065, 0.042, 0.095), graphite);
    rough = mix(rough, 0.49 - 0.18 * burnish + 0.055 * grain + 0.035 * grit.x, graphite);

    float guard = max(graphite, alloy);
    float upper = smoothstep(0.39, 0.71, pz);
    float oxidized = (graphite + 0.30 * alloy) * cov_sat(0.16 + 0.30 * upper - 0.10 * haze);
    albedo *= 1.0 - oxidized * 0.36;
    F *= 1.0 - oxidized * 0.28;
    float abrasion = smoothstep(0.46, 0.72, 0.24 * patches + 0.38 * grain + 0.28 * grit.x
                                          + 0.12 * swirl + 0.16 * shoe + 0.56 * bevel);
    float exposed = guard * abrasion;
    albedo = mix(albedo, vec3(0.085, 0.058, 0.118), exposed * 0.58);
    F = mix(F, vec3(0.245, 0.175, 0.315), exposed * 0.78);
    rough = mix(rough, 0.31, exposed);

    // Lower vent slot recesses
    float slot = fittings * step(225.0, st.y);
    if (is_uplink && slot > 0.001)
    {
        float rail = cov_strip(mod(st.y - 232.25 + 1.075, 2.15) - 1.075, 0.22, 0.38);
        albedo = mix(albedo, vec3(0.001) + rail * vec3(0.024, 0.018, 0.032) * (1.0 + 0.25 * grain), slot);
        F = mix(F, vec3(0.009) + rail * vec3(0.105, 0.085, 0.128), slot);
        rough = mix(rough, 0.68 - 0.27 * rail, slot);
    }
    else if (slot > 0.001)
    {
        albedo = mix(albedo, vec3(0.0038, 0.0032, 0.0062), slot);
        F = mix(F, vec3(0.012, 0.010, 0.016), slot);
        rough = mix(rough, 0.79, slot);
    }

    // R3 Bridge inserts across the front arc (storage/bridge.glsl)
    vec4 br = is_uplink ? vec4(0.0) : cov_storage_bridge_eval(st, fw_st);
    if (br.x > 0.001)
    {
        float edge_wear = smoothstep(0.16, 0.52, patches + 0.48 * grain + 0.24 * cloud);
        float satin_att;
        float satin = cov_brush2(p3, vec3(70.0, 960.0, 140.0), px, satin_att);
        float ins = cov_sat(br.y + 0.30 * br.z);
        vec3 br_alb = mix(vec3(0.003, 0.002, 0.005), vec3(0.048, 0.036, 0.058), ins) * (1.0 + 0.24 * patches + 0.24 * grain);
        vec3 br_f0 = mix(vec3(0.022, 0.016, 0.028), vec3(0.320, 0.255, 0.345), ins) * (0.85 + 0.26 * edge_wear + 0.12 * satin);
        float br_r = 0.54 - 0.26 * br.y - 0.14 * br.z + 0.055 * patches + 0.045 * satin - 0.07 * edge_wear;
        albedo = mix(albedo, br_alb, br.x);
        F = mix(F, br_f0, br.x);
        rough = mix(rough, br_r, br.x);
        coat *= (1.0 - br.x);
    }

    // Normal perturbation: tight-step UV analytical relief gradient + band-limited brushed micro-grit
    vec3 n = shaded_n;
    float micro_slope_rms = 0.045 * enamel + 0.095 * alloy + 0.085 * graphite;
    float micro_att = mix(grit_att, 0.5 * (grit_att + brush_att), alloy);
    if (quality >= 2)
    {
        if (dot(grad_u, grad_u) > 1.0e-12 && dot(grad_v, grad_v) > 1.0e-12)
        {
            vec2 eps = clamp(0.28 * fw_uv, vec2(1.0 / 4096.0), vec2(1.0 / 512.0));
            vec2 fuv = fract(uv);
            float sx = (fuv.x > 1.0 - eps.x) ? -eps.x : eps.x;
            float sy = (fuv.y > 1.0 - eps.y) ? -eps.y : eps.y;
            float h_tot = h0 + br.w;
            float hu = h_tot, hv = h_tot;
            PT_DONT_UNROLL
            for (int fd_k = 0; fd_k < 2; ++fd_k)
            {
                vec2 q_uv = uv + ((fd_k == 0) ? vec2(sx, 0.0) : vec2(0.0, sy));
                float h_s = cov_storage_total_height(q_uv, is_uplink, fw_st);
                if (fd_k == 0) hu = h_s;
                else hv = h_s;
            }
            float dh_du = (hu - h_tot) / sx;
            float dh_dv = (hv - h_tot) / sy;
            // Scale atlas-unit height derivative into crisp physical machined relief
            vec3 slope = (grad_u * dh_du + grad_v * dh_dv) * 0.0022;
            float slen = length(slope);
            if (slen > 1.0e-6)
                n = normalize(n - slope * min(1.0, 0.50 / slen));
        }
        vec3 micro_b = grit.yzw * (0.028 * enamel + 0.072 * graphite + 0.056 * alloy)
                     + T * (0.075 * brush * alloy)
                     + B * (0.022 * metal_flake * enamel);
        micro_b -= n * dot(n, micro_b);
        n = normalize(n + micro_b);
        if (dot(n, geo_n) < 0.15)
            n = normalize(mix(geo_n, n, 0.5));
    }

    rough = cov_toksvig_rough(clamp(rough, 0.14, 0.94), micro_slope_rms, micro_att);
    vec3 f90;
    cov_fold_coat(coat, albedo, F, rough, f90);
    // Keep anodized Covenant violet alloy grazing specular richly violet instead of chrome-white
    f90 = mix(f90, vec3(0.84, 0.68, 0.96), alloy * 0.72);

    out_diffuse = max(albedo, vec3(0.0));
    out_emission = max(in_emission, vec3(0.0));
    out_normal = normalize(n);
    out_roughness = clamp(rough, 0.11, 0.95);
    out_f0 = cov_sat3(F);
    out_f90 = cov_sat3(f90);
}

// ---------- Prop 3: Covenant Uplink Mast, Displays & Prismatic Tips ----------
// Exact procedural contours from uplink/uplink.py + surface.glsl + optics.glsl (256 x 256 chart).

// Signed distance (> 0 inside) to upper or lower curved display glass carrier (uplink.py lines 68-71).
float cov_uplink_display_sdf(vec2 a)
{
    if (a.x > 130.0 || a.y > 146.0)
        return -20.0;
    // Mirror lower display (y > 72) onto upper display space y -> 144 - y
    vec2 p = vec2(a.x, a.y > 72.0 ? (144.0 - a.y) : a.y);
    const vec2 pts[11] = vec2[11](
        vec2(3.0, 53.0), vec2(8.0, 29.0), vec2(29.0, 10.0), vec2(64.0, 3.0),
        vec2(98.0, 10.0), vec2(120.0, 29.0), vec2(125.0, 53.0), vec2(112.0, 72.0),
        vec2(102.0, 53.0), vec2(26.0, 53.0), vec2(16.0, 72.0));
    float d2 = 1.0e9;
    float sgn = -1.0;
    for (int i = 0; i < 11; i++)
        COV_POLY_EDGE(p, pts[i], pts[(i + 1) % 11], d2, sgn);
    return sgn * sqrt(d2);
}

// Procedural luminous Covenant display glyphs (faithful port of uplink/uplink.py::glyphs()).
vec3 cov_uplink_glyph_color(vec2 a, float fw_a)
{
    const vec3 cy  = vec3(0.251, 0.820, 1.000);
    const vec3 mag = vec3(0.863, 0.294, 0.969);
    const vec3 lav = vec3(0.686, 0.616, 1.000);
    const vec3 blu = vec3(0.329, 0.522, 1.000);
    const vec3 red = vec3(0.910, 0.098, 0.278);
    float aa = max(0.35, 0.65 * fw_a);
    vec3 col = vec3(0.0);

    if (a.y > 82.0 && a.y < 140.0 && a.x > 6.0 && a.x < 122.0)
    {
        // Lower symmetrical display: mirror around x = 63.35
        vec2 p = vec2(63.35 - abs(a.x - 63.35), a.y);
        // Three nested tilted ovals (magenta, lavender, cyan)
        for (int j = 0; j < 3; j++)
        {
            float cx = 33.7 + float(j) * 9.28;
            float cy0 = 108.2 - float(j) * 1.27;
            float tilt = -1.65 + 1.51 * float(j);
            vec2 q = p - vec2(cx, cy0);
            vec2 e = vec2(q.x / 6.4, (q.y - tilt * (q.x / 6.4)) / 3.3);
            float d = abs(length(e) - 1.0) * 4.4;
            float m = 1.0 - smoothstep(0.55, 0.55 + aa, d);
            float halo = exp(-d * d * 0.14) * 0.35;
            vec3 c = (j == 0) ? mag : ((j == 1) ? lav : cy);
            col = max(col, c * (m + halo));
        }
        // Small outer magenta loop at (18.1, 106.1)
        {
            vec2 q = (p - vec2(18.1, 106.1)) / vec2(2.85, 2.54);
            float d = abs(length(q) - 1.0) * 2.7;
            col = max(col, mag * (1.0 - smoothstep(0.5, 0.5 + aa, d) + 0.3 * exp(-d * d * 0.2)));
        }
        // Key symmetrical strokes & circuit arcs
        float d_mag = min(cov_seg_dist(p, vec2(14.0, 90.0), vec2(26.0, 102.0)),
                      min(cov_seg_dist(p, vec2(26.0, 102.0), vec2(33.0, 114.0)),
                      min(cov_seg_dist(p, vec2(13.0, 117.0), vec2(28.0, 119.0)),
                      min(cov_seg_dist(p, vec2(28.0, 119.0), vec2(36.0, 123.0)),
                          cov_seg_dist(p, vec2(32.0, 114.0), vec2(49.0, 127.0))))));
        float d_cy  = min(cov_seg_dist(p, vec2(63.35, 109.0), vec2(53.0, 96.0)),
                      min(cov_seg_dist(p, vec2(40.0, 113.0), vec2(52.0, 112.0)),
                      min(cov_seg_dist(p, vec2(47.0, 122.0), vec2(56.0, 117.0)),
                          cov_seg_dist(p, vec2(56.0, 117.0), vec2(61.0, 122.0)))));
        float d_lav = min(cov_seg_dist(p, vec2(27.0, 96.0), vec2(31.0, 100.0)),
                      min(cov_seg_dist(p, vec2(43.0, 115.0), vec2(41.0, 124.0)),
                          cov_seg_dist(p, vec2(53.0, 133.0), vec2(63.35, 113.0))));
        col = max(col, mag * (1.0 - smoothstep(0.52, 0.52 + aa, d_mag) + 0.28 * exp(-d_mag * d_mag * 0.16)));
        col = max(col, cy  * (1.0 - smoothstep(0.55, 0.55 + aa, d_cy)  + 0.30 * exp(-d_cy  * d_cy  * 0.16)));
        col = max(col, lav * (1.0 - smoothstep(0.52, 0.52 + aa, d_lav) + 0.26 * exp(-d_lav * d_lav * 0.16)));
    }
    else if (a.y > 6.0 && a.y < 52.0 && a.x > 6.0 && a.x < 122.0)
    {
        // Upper asymmetrical dial: hatched radar grid (left), central runes, side loops
        for (int i = 0; i < 4; i++)
        {
            float fi = float(i);
            float d1 = cov_seg_dist(a, vec2(28.0 + fi * 5.3, 27.0 - fi * 4.5), vec2(39.0 + fi * 4.8, 36.0 - fi * 3.0));
            float d2 = cov_seg_dist(a, vec2(32.0 + fi * 4.7, 32.0 + fi * 1.2), vec2(40.0 + fi * 4.9, 20.0 - fi * 2.75));
            vec3 c1 = (i < 2) ? blu : ((i == 2) ? mag : red);
            vec3 c2 = (i == 0) ? blu : ((i == 1) ? cy : ((i == 2) ? mag : red));
            col = max(col, c1 * (1.0 - smoothstep(0.45, 0.45 + aa, d1) + 0.25 * exp(-d1 * d1 * 0.18)));
            col = max(col, c2 * (1.0 - smoothstep(0.42, 0.42 + aa, d2) + 0.25 * exp(-d2 * d2 * 0.18)));
        }
        // Red & cyan central arcs
        float dr = min(cov_seg_dist(a, vec2(53.0, 13.0), vec2(55.0, 29.0)),
                       cov_seg_dist(a, vec2(55.0, 29.0), vec2(46.0, 36.0)));
        float dc = min(cov_seg_dist(a, vec2(28.0, 27.0), vec2(46.0, 36.0)),
                   min(cov_seg_dist(a, vec2(64.0, 31.0), vec2(74.0, 14.0)),
                   min(cov_seg_dist(a, vec2(57.0, 42.0), vec2(69.0, 31.0)),
                       cov_seg_dist(a, vec2(90.0, 22.0), vec2(94.0, 35.0)))));
        float db = min(cov_seg_dist(a, vec2(84.0, 17.0), vec2(81.0, 24.0)),
                       cov_seg_dist(a, vec2(81.0, 24.0), vec2(83.0, 40.0)));
        col = max(col, red * (1.0 - smoothstep(0.55, 0.55 + aa, dr) + 0.30 * exp(-dr * dr * 0.15)));
        col = max(col, cy  * (1.0 - smoothstep(0.58, 0.58 + aa, dc) + 0.30 * exp(-dc * dc * 0.15)));
        col = max(col, blu * (1.0 - smoothstep(0.55, 0.55 + aa, db) + 0.28 * exp(-db * db * 0.15)));
        // Flanking symmetrical cyan/magenta ovals & lavender brackets
        vec2 pm = vec2(abs(a.x - 63.0), a.y);
        vec2 q0 = (pm - vec2(44.0, 34.0)) / vec2(2.84, 3.6);
        vec2 q1 = (pm - vec2(45.1, 42.0)) / vec2(2.84, 3.6);
        float do0 = abs(length(q0) - 1.0) * 3.1;
        float do1 = abs(length(q1) - 1.0) * 3.1;
        col = max(col, cy  * (1.0 - smoothstep(0.5, 0.5 + aa, do0) + 0.28 * exp(-do0 * do0 * 0.18)));
        col = max(col, mag * (1.0 - smoothstep(0.5, 0.5 + aa, do1) + 0.28 * exp(-do1 * do1 * 0.18)));
        float dl = min(cov_seg_dist(pm, vec2(49.0, 46.0), vec2(42.0, 43.0)),
                       length(pm - vec2(52.0, 46.0)) - 0.75);
        col = max(col, lav * (1.0 - smoothstep(0.48, 0.48 + aa, dl) + 0.25 * exp(-dl * dl * 0.2)));
    }
    return cov_sat3(col);
}

// Analytical relief height for c_uplink part 1 (uplink/uplink.py lines 75-109).
float cov_uplink_mast_height(vec2 a, float disp_sdf)
{
    float glass = step(0.0, disp_sdf);
    float rim = cov_ring(disp_sdf - 2.3, 0.62);
    float u = abs(a.x - 207.6);
    float slot = length(vec2(max(0.0, u - 8.1), mod(a.y - 81.8 + 2.06, 4.12) - 2.06));
    float cut = cov_rstep(1.14, 0.28, slot) * step(79.0, a.y) * step(a.y, 149.0);
    float drum = length(vec2(u, a.y - 155.0)) - 43.4;
    float shaft = u - (25.8 + 0.0032 * (a.y - 85.0) * (a.y - 85.0));
    float edge = (a.y < 122.0) ? shaft : drum;
    float mast_r = step(78.0, a.y) * step(160.0, a.x);
    float groove = cov_ring(edge + 0.27, 0.58) * mast_r;
    float polish = cov_ring(edge - 1.0, 0.8) * mast_r;
    float rib = cov_ring(u - 15.0, 0.61) * step(80.0, a.y) * step(a.y, 163.0);
    float diamond = abs(a.x - 112.0) / 5.4 + abs(a.y - 146.7) / 11.2;
    float jewel = cov_rstep(1.0, 0.84, diamond);

    float h = 0.053 * rim - 0.05 * glass - 0.155 * cut - 0.139 * groove - 0.07 * rib
            + 0.086 * polish + 0.175 * jewel;
    h += 0.15 * step(edge, 0.0) * mast_r;
    h += 0.071 * cov_ring(disp_sdf - 1.3, 0.92);
    h += 0.13 * cov_ring(a.y - 71.5, 1.1) * step(36.0, a.x) * step(a.x, 70.0);
    h += 0.06 * cov_ring(abs(a.x - 140.0) - 5.4, 0.58) * step(67.0, a.y) * step(a.y, 197.0);
    h -= 0.092 * cov_ring(length(a - vec2(110.0, 175.0)) - 7.0, 0.6);
    return h;
}

void cov_eval_uplink_mast(
    int quality,
    vec3 world_pos, vec3 local_pos, bool has_local,
    vec2 uv, vec2 duv_dx, vec2 duv_dy,
    vec3 base_diffuse, vec3 in_emission,
    vec3 geo_n, vec3 shaded_n, vec3 eye,
    vec3 T, vec3 B, vec3 grad_u, vec3 grad_v,
    float px, float geo_bevel,
    out vec3 out_diffuse, out vec3 out_emission, out vec3 out_normal,
    out float out_roughness, out vec3 out_f0, out vec3 out_f90)
{
    vec2 a = fract(uv) * 256.0;
    vec2 fw_uv = abs(duv_dx) + abs(duv_dy);
    float fw_a = length(fw_uv * 256.0);
    vec3 v = normalize(eye - world_pos);
    vec3 p3 = world_pos;

    float grain_att, tex_att;
    float grain = cov_fbm2(p3, 340.0, 960.0, px, grain_att);
    float cloud = cov_noise(p3, 42.0, px);
    float patches = cov_noise(p3, 155.0, px);
    float tex_noise = cov_fbm2(p3, 520.0, 1380.0, px, tex_att);
    vec4 mast_grit = cov_cloud3(p3, vec3(340.0), px) * 0.65 + cov_cloud3(p3, vec3(820.0), px) * 0.35;
    float mast_grit_att = clamp(0.65 * cov_nyquist(340.0, px) + 0.35 * cov_nyquist(820.0, px), 0.0, 1.0);
    float bevel = cov_sat(geo_bevel);

    float disp_sdf = cov_uplink_display_sdf(a);
    float glass_m = smoothstep(-0.4, 0.4, disp_sdf);

    // Base mast metal (uplink/uplink.py lines 94-103 + surface.glsl lines 5-46)
    float u_m = abs(a.x - 207.6);
    float slot = length(vec2(max(0.0, u_m - 8.1), mod(a.y - 81.8 + 2.06, 4.12) - 2.06));
    float cut_m = cov_rstep(1.14, 0.28, slot) * step(79.0, a.y) * step(a.y, 149.0);
    float drum = length(vec2(u_m, a.y - 155.0)) - 43.4;
    float shaft = u_m - (25.8 + 0.0032 * (a.y - 85.0) * (a.y - 85.0));
    float edge_m = (a.y < 122.0) ? shaft : drum;
    float mast_r = step(78.0, a.y) * step(160.0, a.x);
    float groove_m = cov_ring(edge_m + 0.27, 0.58) * mast_r;
    float polish_m = cov_ring(edge_m - 1.0, 0.8) * mast_r;
    float rib_m = cov_ring(u_m - 15.0, 0.61) * step(80.0, a.y) * step(a.y, 163.0);

    bool is_bronze = ((a.x > 123.0 && a.x < 159.0) || (a.x > 159.0 && a.y > 60.0)) && (disp_sdf <= 0.0);
    vec3 paint = is_bronze ? vec3(0.088, 0.056, 0.118) : vec3(0.072, 0.054, 0.106);
    paint *= 1.0 + 0.053 * cloud + 0.059 * patches + 0.076 * grain - 0.76 * cut_m - 0.83 * groove_m - 0.57 * rib_m + 0.28 * polish_m;
    float edge_wear = smoothstep(0.24, 0.72, patches * 0.52 + cloud * 0.33 + grain * 0.42) * cov_sat(polish_m + 0.44 * rib_m);
    paint += edge_wear * vec3(0.068, 0.046, 0.092);

    vec3 albedo = pow(max(paint, vec3(0.0)), vec3(2.2)) * (1.0 + 0.086 * tex_noise + 0.087 * patches + 0.052 * cloud);
    vec3 F = vec3(0.048, 0.032, 0.068) + (0.036 * polish_m + 0.068 * edge_wear + (is_bronze ? 0.0 : 0.012)) * vec3(0.88, 0.70, 1.06);
    float rough = 0.435 + 0.12 * cut_m + 0.22 * groove_m + 0.054 * grain + 0.035 * patches - 0.09 * edge_wear;
    float coat = 0.065;
    vec3 emission = vec3(0.0);
    vec3 n = shaded_n;

    // Conduit indicator light bars along the spine (uplink.py line 86)
    float lights = 0.0;
    if (a.x > 36.0 && a.x < 76.0 && a.y > 144.0 && a.y < 200.0)
    {
        const vec3 bars[10] = vec3[10](
            vec3(55.0, 149.0, 2.0), vec3(45.0, 154.0, 3.0), vec3(60.0, 162.0, 7.0),
            vec3(58.0, 175.0, 3.0), vec3(69.0, 169.0, 1.0), vec3(43.0, 182.0, 2.0),
            vec3(67.0, 188.0, 2.0), vec3(56.0, 186.0, 3.0), vec3(48.0, 196.0, 1.0),
            vec3(67.0, 155.0, 1.0));
        for (int i = 0; i < 10; i++)
        {
            float d_bar = length(vec2(max(0.0, abs(a.x - bars[i].x) - bars[i].z), a.y - bars[i].y));
            lights = max(lights, cov_rstep(1.08, 0.32, d_bar));
        }
    }
    // Prismatic jewel diamond (uplink.py line 88)
    float diamond = abs(a.x - 112.0) / 5.4 + abs(a.y - 146.7) / 11.2;
    float jewel = cov_rstep(1.0, 0.84, diamond);
    vec3 conduit_em = lights * vec3(0.44, 0.14, 1.0)
                    + jewel * (diamond < 0.58 ? vec3(0.12, 0.55, 1.0) : vec3(0.53, 0.015, 0.76));
    emission = conduit_em * (0.14 + 0.92 * conduit_em);

    // Region classification: exact local_pos.z in RT; clean UV/color fallback in Mode 0 raster.
    bool is_tip = has_local ? (local_pos.z > 1.318)
        : (jewel > 0.1 || (a.x > 120.0 && a.x < 145.0 && a.y > 56.0 && a.y < 78.0 && base_diffuse.b > base_diffuse.g * 1.35));
    bool is_display_zone = (!is_tip) && (!has_local || local_pos.z < 0.805)
        && (a.x < 126.0 && a.y < 142.0 && (a.y < 53.1 || a.y > 90.6 || a.x < 25.0 || a.x > 102.0))
        && (disp_sdf > -1.5);
    bool is_upper_mast = (!is_tip) && (has_local ? (local_pos.z > 0.82) : (a.x > 159.0 && a.y > 60.0));
    bool is_hinge = (!is_tip && !is_display_zone && !is_upper_mast)
        && (a.x > 25.0 && a.x < 88.0 && a.y > 53.0 && a.y < 90.0);

    // Brushed dark gunmetal-violet alloy wear & central armored spine
    if (!is_display_zone && !is_tip)
    {
        float brush_u = cov_noise_raw(vec3(a.x * 4.17, a.y * 0.077, 1.8)) * cov_nyquist(4.17, fw_a);
        float mark = smoothstep(0.46, 0.86, 0.62 * grain + 0.44 * tex_noise + patches + 0.68 * bevel + 0.25 * brush_u);
        albedo = mix(albedo * (1.0 + 0.14 * brush_u), vec3(0.032, 0.022, 0.046), mark * 0.52);
        F += mark * vec3(0.038, 0.026, 0.054);
        rough -= 0.082 * mark;

        if (a.x > 124.0 && a.x < 151.0 && a.y > 54.0 && a.y < 202.0)
        {
            float seam = cov_strip(abs(a.x - 140.1) - 5.4, 0.17, max(0.28, 0.5 * fw_a));
            float strip_core = cov_strip(a.x - 140.1, 4.4, max(0.7, 0.5 * fw_a));
            float collared = cov_strip(a.y - 186.0, 6.0, 1.0);
            float rings = cov_strip(mod(a.y, 4.71) - 2.355, 0.52, max(0.37, 0.5 * fw_a)) * collared;
            float rubbed = smoothstep(0.18, 0.68, grain * 0.54 + patches + 0.38 * brush_u + 0.45 * bevel);
            albedo = mix(vec3(0.005, 0.003, 0.009), vec3(0.012, 0.006, 0.020), strip_core) * (1.0 + 0.21 * patches + 0.24 * brush_u);
            albedo += vec3(0.026, 0.014, 0.034) * rubbed * (0.35 + 0.65 * strip_core);
            F = mix(vec3(0.028, 0.020, 0.038), vec3(0.058, 0.038, 0.078), strip_core) * (0.81 + 0.19 * brush_u);
            rough = 0.497 - 0.16 * rubbed + 0.037 * grain;
            albedo *= 1.0 - 0.74 * seam;
            n = normalize(n + T * (0.18 * seam * sign(a.x - 140.1)));
            F += vec3(0.088, 0.068, 0.108) * rings;
            albedo += vec3(0.012, 0.009, 0.016) * rings;
        }
    }

    // Optical & specialized regions (uplink/optics.glsl)
    if (is_display_zone)
    {
        float margin = clamp(disp_sdf, 0.0, 10.0);
        float rolled = cov_strip(margin - 1.26, 0.46, max(0.56, 0.5 * fw_a));
        float seal = cov_strip(margin - 2.6, 0.38, max(0.41, 0.5 * fw_a));
        float lens = smoothstep(2.8, 3.8, margin);
        float ndv = cov_sat(dot(n, v));
        float kr = pow(1.0 - ndv, 5.0);

        // Refracted subsurface phosphor parallax (IOR = 1.49)
        vec3 ray = refract(-v, n, 1.0 / 1.49);
        vec2 beneath = uv + 0.00143 * vec2(dot(T, ray), dot(B, ray)) / max(0.25, -dot(n, ray));
        vec2 b_a = fract(beneath) * 256.0;
        vec3 glyph = cov_uplink_glyph_color(b_a, fw_a);
        // Sub-pixel phosphor lattice (Nyquist-filtered)
        vec2 sub = abs(fract(beneath * 876.0) - 0.5);
        float lat_att = cov_nyquist(876.0, length(fw_uv));
        float lattice = 1.0 - 0.21 * smoothstep(0.275, 0.485, max(sub.x, sub.y)) * lat_att;

        emission = (0.157 + 0.875 * glyph) * glyph * lattice * (1.0 - 0.36 * kr) * lens;
        // Blend any authored glow underneath if brighter
        emission = max(emission, max(in_emission, vec3(0.0)) * 0.55 * lens);

        albedo = mix(vec3(0.012, 0.009, 0.017) + vec3(0.045, 0.032, 0.026) * rolled,
                     vec3(0.002, 0.002, 0.009), lens) * (1.0 - 0.74 * seal);
        F = vec3(0.025 + 0.066 * rolled - 0.018 * seal) * (1.0 - lens * 0.77);
        rough = mix(0.50 - 0.113 * rolled + 0.16 * seal, 0.22, lens);
        coat = 0.14 * lens;
    }
    else if (is_tip)
    {
        // Prismatic violet crystal tip with luminous cyan core (optics.glsl lines 24-30)
        float ndv = cov_sat(dot(n, v));
        float c_fres = pow(1.0 - ndv, 3.0);
        float core_w = has_local ? smoothstep(1.335, 1.375, local_pos.z) : cov_sat(jewel);
        vec3 prism = mix(vec3(0.53, 0.04, 0.78), vec3(0.18, 0.62, 1.0), core_w * 0.75);
        albedo = mix(vec3(0.017, 0.003, 0.022), vec3(0.037, 0.015, 0.090), c_fres);
        emission = prism * (0.17 + 0.85 * prism) * vec3(0.75, 0.78, 1.5) + vec3(0.024, 0.006, 0.065) * c_fres;
        coat = 0.67;
        rough = 0.241;
        F = vec3(0.042, 0.024, 0.086);
    }
    else if (is_upper_mast)
    {
        // Cast three-way collar tapering into dark anodized gunmetal-violet antenna blades
        float taper = has_local ? smoothstep(0.817, 0.936, local_pos.z) : 0.65;
        vec3 metal = vec3(0.014, 0.009, 0.022) * (1.0 + 0.24 * patches + 0.14 * grain);
        float rub = smoothstep(0.38, 0.72, patches + 0.26 * grain + 0.24 * bevel);
        albedo = mix(metal, albedo * 0.55, taper);
        F = mix(vec3(0.055, 0.036, 0.078), F * 0.62, taper);
        rough = mix(0.42 + 0.072 * grain, 0.49 - 0.11 * rub, taper);
        coat = 0.04;
    }
    else if (is_hinge)
    {
        // Armored hinged display support (dark gunmetal-violet)
        float bands = cov_strip(abs(a.y - 72.0) - 9.0, 0.89, max(0.55, 0.5 * fw_a));
        float fastener = cov_strip(length(vec2(abs(a.x - 52.0) - 9.0, a.y - 70.0)) - 2.0, 0.32, max(0.58, 0.5 * fw_a));
        float grip = cov_strip(abs(a.x - 52.0) - 13.0, 0.35, max(0.65, 0.5 * fw_a));
        float cut_h = max(grip, fastener);
        float rub = cov_noise_raw(vec3(a.x * 0.13, a.y * 3.92, 0.12)) * cov_nyquist(3.92, fw_a);
        albedo = (vec3(0.020, 0.014, 0.030) + vec3(0.055, 0.040, 0.072) * bands) * (1.0 + 0.26 * rub) * (1.0 - 0.95 * cut_h);
        F = (vec3(0.058, 0.042, 0.078) + vec3(0.024, 0.018, 0.030) * rub + vec3(0.072, 0.055, 0.090) * bands) * (1.0 - 0.88 * cut_h);
        rough = 0.44 - 0.17 * bands + 0.22 * cut_h;
        coat = 0.0;
        n = normalize(n + T * (0.22 * grip * sign(a.x - 52.0)));
    }

    // Analytical height-gradient bump for mast/bezel/slots + band-limited brushed micro-grain
    if (quality >= 2 && !is_tip)
    {
        if (dot(grad_u, grad_u) > 1.0e-12 && dot(grad_v, grad_v) > 1.0e-12)
        {
            vec2 eps = clamp(0.28 * fw_uv, vec2(1.0 / 4096.0), vec2(1.0 / 512.0));
            vec2 fuv = fract(uv);
            float sx = (fuv.x > 1.0 - eps.x) ? -eps.x : eps.x;
            float sy = (fuv.y > 1.0 - eps.y) ? -eps.y : eps.y;
            float h0 = cov_uplink_mast_height(a, disp_sdf);
            float hu = h0, hv = h0;
            PT_DONT_UNROLL
            for (int fd_k = 0; fd_k < 2; ++fd_k)
            {
                vec2 qa = fract(uv + ((fd_k == 0) ? vec2(sx, 0.0) : vec2(0.0, sy))) * 256.0;
                float h_s = cov_uplink_mast_height(qa, cov_uplink_display_sdf(qa));
                if (fd_k == 0) hu = h_s;
                else hv = h_s;
            }
            vec3 slope = (grad_u * ((hu - h0) / sx) + grad_v * ((hv - h0) / sy)) * 0.0020;
            float slen = length(slope);
            if (slen > 1.0e-6)
                n = normalize(n - slope * min(1.0, 0.45 / slen));
        }
        if (!is_display_zone)
        {
            vec3 mb = mast_grit.yzw * 0.042;
            mb -= n * dot(n, mb);
            n = normalize(n + mb);
        }
        if (dot(n, geo_n) < 0.15)
            n = normalize(mix(geo_n, n, 0.5));
    }

    float mast_micro_rms = (is_display_zone || is_tip) ? 0.0 : 0.065;
    rough = cov_toksvig_rough(clamp(rough, 0.115, 0.94), mast_micro_rms, mast_grit_att);
    vec3 f90;
    cov_fold_coat(coat, albedo, F, rough, f90);

    out_diffuse = max(albedo, vec3(0.0));
    out_emission = max(emission, vec3(0.0));
    out_normal = normalize(n);
    out_roughness = clamp(rough, 0.09, 0.95);
    out_f0 = cov_sat3(F);
    out_f90 = cov_sat3(f90);
}

// ---------- Prop 4: Covenant Field Generator (Engine, Shell & Energy Shield) ----------
// Exact analytical relief height field from field/build.py lines 29-56 (256 x 128 chart).

float cov_field_height(vec2 q, out float out_cut, out float out_burnish)
{
    float h = 0.0;

    // Indigo twin end caps: lower trim arc, centerline ridge & four diagonal slots (q.x < 74, q.y < 95)
    if (q.x < 76.0 && q.y < 96.0)
    {
        float arc1 = abs(length(q - vec2(-9.0, 90.0)) - 38.0);
        float arc2 = abs(length(q - vec2(91.0, 74.0)) - 47.0);
        float s_u = smoothstep(35.0, 37.0, q.x);
        float arc = min(arc1, arc2 * s_u + 100.0 * (1.0 - s_u));
        float center = cov_seg_dist(q, vec2(31.7, 3.0), vec2(31.7, 96.0));
        float slots = cov_seg_dist(q, vec2(31.7, 31.0), vec2(31.7, 44.0));
        slots = min(slots, cov_seg_dist(q, vec2(16.3, 30.7), vec2(20.8, 33.0)));
        slots = min(slots, cov_seg_dist(q, vec2(21.0, 22.0), vec2(24.3, 27.0)));
        slots = min(slots, cov_seg_dist(q, vec2(44.0, 31.7), vec2(48.8, 27.8)));
        slots = min(slots, cov_seg_dist(q, vec2(40.0, 26.4), vec2(43.8, 21.7)));
        float cap = step(q.x, 74.0) * step(q.y, 95.0);
        h += cap * (-0.90 * cov_ring(slots, 0.94) - 0.48 * cov_ring(arc, 0.54)
                    - 0.35 * cov_ring(center - 2.3, 0.39) + 0.35 * cov_rstep(3.0, 1.9, center));
    }

    // Crown & rails around long top emitter strip (q.x in [74, 130], q.y < 75)
    if (q.x > 74.0 && q.x < 130.0 && q.y < 75.0)
    {
        float nozzle = cov_seg_dist(q, vec2(101.7, 16.0), vec2(101.7, 60.0));
        float ring_n = abs(nozzle - 6.0);
        float j1 = min(cov_seg_dist(q, vec2(78.0, 62.0), vec2(85.0, 47.0)),
                   min(cov_seg_dist(q, vec2(85.0, 47.0), vec2(87.0, 35.0)),
                   min(cov_seg_dist(q, vec2(87.0, 35.0), vec2(96.0, 42.0)),
                       cov_seg_dist(q, vec2(96.0, 42.0), vec2(96.0, 69.0)))));
        float j2 = min(cov_seg_dist(q, vec2(124.0, 62.0), vec2(119.0, 47.0)),
                   min(cov_seg_dist(q, vec2(119.0, 47.0), vec2(117.0, 35.0)),
                   min(cov_seg_dist(q, vec2(117.0, 35.0), vec2(108.0, 42.0)),
                       cov_seg_dist(q, vec2(108.0, 42.0), vec2(108.0, 69.0)))));
        float joint = min(j1, j2);
        h += 0.46 * cov_ring(ring_n, 0.78) - 0.38 * cov_ring(joint, 0.66) - 0.45 * cov_ring(nozzle, 1.62);
    }

    // Sinusoidal hose bellows (q.x in (184, 224), q.y in (1, 24))
    if (q.x > 184.0 && q.x < 224.0 && q.y > 1.0 && q.y < 24.0)
        h += 0.32 * cos((q.x - 192.0) * 6.2831853 / 2.85);

    // Porthole lens collar (190, 109.7)
    if (q.x > 176.0 && q.x < 204.0 && q.y > 98.0 && q.y < 120.0)
    {
        float lens = length((q - vec2(190.0, 109.7)) * vec2(0.67, 1.0));
        h += 0.38 * cov_ring(lens - 6.3, 0.5) - 0.28 * cov_ring(lens - 7.3, 0.43);
    }

    // Front violet dome centerline ridge & grooves
    if (q.x > 55.0 && q.x < 109.0 && q.y > 96.0 && q.y < 122.0)
        h += 0.18 * cov_ring(q.x - 83.0, 0.9) - 0.22 * cov_ring(abs(q.x - 83.0) - 1.8, 0.4);

    // Engine centerline boss (156, 36..59)
    if (q.x > 142.0 && q.x < 170.0 && q.y > 22.0 && q.y < 73.0)
    {
        float cl = cov_seg_dist(q, vec2(156.0, 36.0), vec2(156.0, 59.0));
        h += 0.36 * cov_ring(cl - 9.0, 0.8) - 0.25 * cov_ring(cl - 10.5, 0.54);
    }

    // Five concentric machined fastener rings (build.py line 53)
    const vec3 rings[5] = vec3[5](
        vec3(157.0, 78.0, 7.6), vec3(165.0, 103.0, 5.8), vec3(120.0, 104.0, 5.0),
        vec3(100.0, 65.0, 7.2), vec3(184.0, 65.0, 6.2));
    for (int i = 0; i < 5; i++)
    {
        float rr = length(q - rings[i].xy);
        if (abs(rr - rings[i].z) < 3.5)
            h += 0.39 * cov_ring(rr - rings[i].z, 0.63) - 0.33 * cov_ring(rr - 0.82 * rings[i].z, 0.47);
    }

    out_cut = cov_sat(-h * 1.65);
    out_burnish = cov_sat(0.5 + 0.48 * h);
    return h;
}

void cov_eval_field_generator(
    int quality, bool is_shell,
    vec3 world_pos, vec3 local_pos, bool has_local,
    vec2 uv, vec2 duv_dx, vec2 duv_dy,
    vec3 geo_n, vec3 shaded_n, vec3 eye,
    vec3 grad_u, vec3 grad_v,
    float px, float geo_bevel,
    out vec3 out_diffuse, out vec3 out_emission, out vec3 out_normal,
    out float out_roughness, out vec3 out_f0, out vec3 out_f90)
{
    vec2 q = fract(uv) * vec2(256.0, 128.0);
    vec2 fw_uv = abs(duv_dx) + abs(duv_dy);
    float fw_q = length(fw_uv * vec2(256.0, 128.0));
    vec3 v = normalize(eye - world_pos);
    vec3 p3 = world_pos;

    float seam_cut, det_a;
    float h0 = cov_field_height(q, seam_cut, det_a);

    float fleck_att, grain_att;
    float fleck = cov_fbm2(p3, 360.0, 1020.0, px, fleck_att);
    float patina = cov_noise(p3, 56.0, px) + 0.49 * cov_noise(p3, 165.0, px);
    float rub = cov_noise(p3, 340.0, px) + 0.29 * patina + 0.34 * fleck;
    float bevel = cov_sat(geo_bevel);
    float wear = smoothstep(0.54, 0.88, bevel * 0.72 + 0.58 * rub + 0.41 * fleck);

    bool dome = (!is_shell) && (q.x >= 54.0 && q.x < 109.0 && q.y >= 94.0);
    bool hose = (!is_shell) && (q.x > 183.0 && q.x < 225.0 && q.y < 27.0);
    if (dome)
        wear *= 0.39;
    float paint = (is_shell || dome) ? 1.0 : 0.0;

    float grain = cov_brush2(p3, vec3(160.0, 760.0, 920.0), px, grain_att);
    vec4 fg_grit = cov_cloud3(p3, vec3(320.0), px) * 0.62 + cov_cloud3(p3, vec3(780.0), px) * 0.38;
    float fg_grit_att = clamp(0.62 * cov_nyquist(320.0, px) + 0.38 * cov_nyquist(780.0, px), 0.0, 1.0);
    float inset = smoothstep(0.18, 0.36, seam_cut);
    float burnish = smoothstep(0.54, 0.70, det_a);
    float pores = 0.15 * patina + 0.12 * fleck + 0.13 * rub + 0.08 * grain;

    // Default cooler Covenant engine alloy (field/material.glsl lines 30-33)
    vec3 albedo = vec3(0.048, 0.055, 0.068) * (1.0 + pores) * (1.0 - 0.8 * inset);
    vec3 F = vec3(0.160, 0.178, 0.205) * (0.81 + 0.74 * burnish - 0.68 * inset);
    float rough = 0.47 + 0.064 * grain + 0.093 * rub + 0.17 * inset - 0.115 * burnish;
    float coat = 0.0;
    vec3 emission = vec3(0.0);
    vec3 n = shaded_n;

    // Graphite collars & bronze ferrules (field/material.glsl lines 34-41)
    if (!is_shell && q.x > 137.0 && q.x < 172.0 && (q.x < 158.0 || length(q - vec2(165.0, 103.0)) < 6.6) && q.y > 90.0)
    {
        float cap = step(158.0, q.x);
        float band = cov_strip(q.x - 155.0, 1.4, max(0.48, 0.5 * fw_q));
        albedo = mix(vec3(0.026, 0.024, 0.025), vec3(0.118, 0.063, 0.036), cap) * (1.0 + pores - 0.69 * inset);
        F = mix(vec3(0.215, 0.172, 0.130), vec3(0.282, 0.218, 0.150), cap) * (1.0 - 0.67 * inset);
        F += vec3(0.15) * band;
        rough = 0.39 + 0.11 * grain + 0.08 * rub - 0.08 * band + 0.15 * inset;
    }

    // Front recessed dark seal & faint blue slit (field/material.glsl lines 42-48)
    if (!is_shell && has_local && abs(local_pos.x - 0.003) < 0.018 && local_pos.y < -0.05 && local_pos.z > 0.05)
    {
        float seal = 1.0 - smoothstep(0.0097, 0.0105, length(vec2(local_pos.x - 0.003, max(0.0, local_pos.z - 0.062))));
        albedo = mix(albedo, vec3(0.002, 0.002, 0.008), seal);
        F = mix(F, vec3(0.036), seal);
        rough += 0.13 * seal;
        emission += vec3(0.009, 0.027, 0.18) * cov_strip(local_pos.z - 0.062, 0.0004, max(0.0011, px)) * seal;
    }

    // Grooved flexible hose bellows with brushed steel end clamp bands (lines 49-56)
    if (hose)
    {
        float clamp_band = max(step(215.0, q.x), step(q.x, 191.0));
        float bel_att = cov_nyquist(1.0 / 2.85, fw_q);
        float crest = 0.5 + 0.5 * cos((q.x - 192.0) * 6.2831853 / 2.85) * bel_att;
        albedo = mix(vec3(0.006, 0.005, 0.009), vec3(0.043, 0.032, 0.039), crest) * (1.0 + pores);
        F = mix(vec3(0.028), vec3(0.118, 0.097, 0.088), crest);
        F = mix(F, vec3(0.245, 0.266, 0.320), clamp_band);
        rough = 0.68 - 0.21 * crest + 0.084 * rub - 0.14 * clamp_band;
    }

    // Top emitter nozzle & glowing electric-cyan LED bar (lines 57-62)
    if (!is_shell && q.x > 76.0 && q.x < 128.0 && q.y < 90.0)
    {
        float led = 1.0 - smoothstep(1.0, 2.3, length(vec2(q.x - 101.7, max(abs(q.y - 38.0) - 22.0, 0.0))));
        emission = vec3(0.085, 0.56, 2.64) * led;
        F = vec3(0.270, 0.249, 0.295) * (0.89 + 0.36 * burnish - 0.81 * inset);
        rough = 0.36 + 0.11 * rub + 0.19 * inset;
    }

    // Iridescent indigo-violet coated shell & front dome (lines 63-77)
    if (paint > 0.001)
    {
        float edge_f = pow(1.0 - cov_sat(dot(n, v)), 2.0);
        float stripe = is_shell ? smoothstep(30.0, 34.0, q.x) : smoothstep(-0.51, 0.56, patina);
        vec3 indigo = dome
            ? mix(vec3(0.032, 0.031, 0.123), vec3(0.052, 0.017, 0.067), stripe)
            : mix(vec3(0.012, 0.031, 0.199), vec3(0.041, 0.019, 0.122), stripe);
        indigo *= 0.91 + 0.18 * patina + 0.19 * fleck + 0.12 * rub;
        float pearl = smoothstep(0.24, 0.56, rub + fleck * 0.37);
        indigo += vec3(0.008, 0.018, 0.117) * pearl;
        float shade = smoothstep(0.26, 0.54, det_a);
        albedo = mix(albedo, indigo * (0.17 + 0.83 * shade), paint);
        F = mix(F, mix(vec3(0.046, 0.062, 0.105), vec3(0.133, 0.041, 0.127), stripe * 0.49 + edge_f * 0.32)
                   * (0.31 + 0.76 * shade), paint);
        coat = paint * (dome ? 0.29 : 0.51) * shade;
        F += vec3(0.068, 0.072, 0.100) * burnish;
        rough = mix(rough, (dome ? 0.424 : 0.349) + 0.036 * patina + 0.053 * fleck + 0.21 * (1.0 - shade), paint);
    }

    // Brushed tubular rails with inset dark collars & machined grooves (lines 78-92)
    if (!is_shell && !hose && has_local)
    {
        float ax = abs(local_pos.x - 0.003);
        if (ax > 0.089 && ax < 0.228 && local_pos.z < 0.065)
        {
            float brush_r = cov_noise_aniso(p3, vec3(24.0, 2530.0, 2510.0), px);
            float collar = cov_strip(ax - 0.157, 0.008, max(0.0005, px));
            float groove_r = min(abs(abs(ax - 0.157) - 0.0073), abs(ax - 0.211));
            float groove_m = cov_strip(groove_r, 0.00036, max(0.00058, px));
            float scuff = smoothstep(0.07, 0.43, rub + 0.37 * fleck);
            float machined = cov_strip(abs(ax - 0.157) - 0.006, 0.00045, max(0.00054, px));
            albedo = mix(vec3(0.083, 0.089, 0.105), vec3(0.020, 0.021, 0.029), collar)
                   * (1.0 + 0.30 * brush_r + 0.28 * patina + 0.18 * fleck);
            albedo *= 1.0 - 0.69 * groove_m;
            F = mix(vec3(0.249, 0.251, 0.267), vec3(0.067), collar) + vec3(0.17) * machined;
            rough = 0.41 + 0.09 * brush_r + 0.15 * collar - 0.074 * scuff;
            coat = 0.0;
        }
    }

    // Central porthole emitter lens & machined seal ring (lines 94-103)
    if (!is_shell && q.x > 180.0 && q.x < 202.0 && q.y > 101.0 && q.y < 116.0)
    {
        float lens = length((q - vec2(190.0, 109.7)) * vec2(0.67, 1.0));
        float emitter = 1.0 - smoothstep(5.0, 6.0, lens);
        emission = vec3(0.056, 0.172, 1.34) * emitter
                 + vec3(0.37, 1.08, 2.60) * cov_strip(q.y - 109.7, 0.42, max(1.01, 0.5 * fw_q)) * emitter;
        float seal_l = cov_strip(lens - 6.3, 0.43, max(0.53, 0.5 * fw_q));
        F = mix(vec3(0.037), vec3(0.310, 0.341, 0.440), seal_l);
        albedo = vec3(0.003, 0.004, 0.034) * (1.0 + pores);
        rough = 0.202 + 0.14 * seal_l;
        coat = 0.78;
    }

    // Edge bare-alloy wear (lines 104-106)
    albedo = mix(albedo, vec3(0.100, 0.096, 0.113), wear);
    F = mix(F, vec3(0.230, 0.220, 0.240), wear);
    coat *= 1.0 - wear;

    // Analytical relief bump normal from cov_field_height + band-limited alloy micro-relief
    if (quality >= 2)
    {
        if (dot(grad_u, grad_u) > 1.0e-12 && dot(grad_v, grad_v) > 1.0e-12)
        {
            vec2 eps = clamp(0.28 * fw_uv, vec2(1.0 / 4096.0), vec2(1.0 / 512.0));
            vec2 fuv = fract(uv);
            float sx = (fuv.x > 1.0 - eps.x) ? -eps.x : eps.x;
            float sy = (fuv.y > 1.0 - eps.y) ? -eps.y : eps.y;
            float hu = h0, hv = h0;
            PT_DONT_UNROLL
            for (int fd_k = 0; fd_k < 2; ++fd_k)
            {
                float dc_s, da_s;
                vec2 q_uv = fract(uv + ((fd_k == 0) ? vec2(sx, 0.0) : vec2(0.0, sy))) * vec2(256.0, 128.0);
                float h_s = cov_field_height(q_uv, dc_s, da_s);
                if (fd_k == 0) hu = h_s;
                else hv = h_s;
            }
            vec3 slope = (grad_u * ((hu - h0) / sx) + grad_v * ((hv - h0) / sy)) * 0.0024;
            float slen = length(slope);
            if (slen > 1.0e-6)
                n = normalize(n - slope * min(1.0, 0.48 / slen));
        }
        vec3 fg_mb = fg_grit.yzw * mix(0.048, 0.022, paint);
        fg_mb -= n * dot(n, fg_mb);
        n = normalize(n + fg_mb);
        if (dot(n, geo_n) < 0.15)
            n = normalize(mix(geo_n, n, 0.5));
    }

    float fg_rms = mix(0.075, 0.038, paint);
    rough = cov_toksvig_rough(clamp(rough, 0.115, 0.94), fg_rms, fg_grit_att);
    vec3 f90;
    cov_fold_coat(coat, albedo, F, rough, f90);

    out_diffuse = max(albedo, vec3(0.0));
    out_emission = max(emission, vec3(0.0));
    out_normal = normalize(n);
    out_roughness = clamp(rough, 0.09, 0.95);
    out_f0 = cov_sat3(F);
    out_f90 = cov_sat3(f90);
}

// Standalone translucent energy shield evaluator (exact port of field/field.glsl).
// Returns vec4(emissive_rgb, transmittance). Pass phase_sec = 0.0 for static studio phase.
vec4 cov_field_shield_eval(vec2 uv, float facing, float phase_sec)
{
    vec2 point = fract(uv) - vec2(0.5);
    float r = length(point);
    float k = atan(point.y, point.x);
    float rim = 0.443 - 0.009 * sin(k) + 0.004 * sin(3.0 * k) - 0.007 * cos(4.0 * k)
              - 0.021 * smoothstep(0.69, 0.95, -sin(k));
    float d = rim - r;
    float coverage = smoothstep(-0.0017, 0.0017, d);
    float off = 0.5 + cov_noise_raw(vec3(uv * 5.7, 4.1 + phase_sec * 0.35));
    float cloud = 0.5 + cov_noise_raw(vec3(uv * 13.4 + vec2(off), 0.89 - phase_sec * 0.25));
    float drift = cov_noise_raw(vec3(uv * 47.0, cloud + phase_sec * 0.18));
    float wave = cov_noise_raw(vec3(uv * 138.0, off));
    float comb = 0.5 + 0.5 * sin(151.0 * k + 3.0 * cloud + 5.0 * drift);
    float surge = smoothstep(0.42, 0.85, off) * (0.5 + 0.5 * sin(107.0 * r + 9.0 * off + 3.0 * cloud));
    float edge = exp(-abs(d) * 48.0) * (0.59 + 0.19 * comb + 0.39 * drift)
               + 0.38 * cov_strip(d - 0.0031, 0.0006, 0.0019);
    float bias = pow(1.0 - abs(clamp(facing, -1.0, 1.0)), 3.0);
    float glow = 0.052 + 0.14 * cloud + 0.135 * off + 0.048 * surge + 0.035 * wave + 0.093 * bias + 0.043 * drift;
    vec3 light = mix(vec3(0.018, 0.18, 0.66), vec3(0.047, 0.76, 1.23), 0.65 * off + 0.35 * cloud) * glow;
    light += vec3(0.226, 1.06, 1.92) * edge;
    float transmittance = mix(1.0, clamp(0.89 - 0.32 * edge - 0.087 * off - 0.105 * cloud - 0.09 * bias, 0.27, 0.93), coverage);
    return vec4(light * coverage, transmittance);
}

// ---------- Bonus Prop: Covenant Metal Barricade / Debris Plates & Field Torch ----------
// Covers scenery/c_metalwide/shaders/c_metal, levels/b40/scenery/b40_metal_wide/shaders/b40_metaldamaged,
// and levels/b40/scenery/b40_ctorch/shaders/ctorch.

void cov_eval_metal_plate(
    int quality,
    vec3 world_pos, vec3 geo_n, vec3 shaded_n, vec3 eye, vec3 base_diffuse, vec3 in_emission,
    vec3 T, vec3 B, float px, float geo_bevel,
    out vec3 out_diffuse, out vec3 out_emission, out vec3 out_normal,
    out float out_roughness, out vec3 out_f0, out vec3 out_f90)
{
    vec3 p3 = world_pos;
    vec3 v = normalize(eye - world_pos);
    float grain_att, brush_att;
    float grain = cov_fbm2(p3, 320.0, 920.0, px, grain_att);
    float patches = cov_noise(p3, 125.0, px);
    float brush = cov_brush2(p3, vec3(620.0, 480.0, 36.0), px, brush_att);
    vec4 grit_mid = cov_cloud3(p3, vec3(280.0), px);
    vec4 grit_hi  = cov_cloud3(p3, vec3(720.0), px);
    vec4 grit = grit_mid * 0.62 + grit_hi * 0.38;
    float grit_att = clamp(0.62 * cov_nyquist(280.0, px) + 0.38 * cov_nyquist(720.0, px), 0.0, 1.0);

    float bevel = cov_sat(geo_bevel);
    float edge_f = pow(1.0 - cov_sat(dot(shaded_n, v)), 3.0);
    float wear = smoothstep(0.28, 0.66, bevel * 0.78 + patches * 0.42 + grain * 0.48);

    // Preserve authored base chroma (cool slate-titanium for barricades, violet-indigo sheen for ctorch)
    // while replacing stretched low-res bitmap blotches with crisp multi-octave Covenant alloy grain.
    vec3 bd = max(base_diffuse, vec3(0.0));
    float luma = dot(bd, vec3(0.2126, 0.7152, 0.0722));
    vec3 chroma = (luma > 0.005) ? clamp(bd / luma, vec3(0.55), vec3(1.55)) : vec3(0.92, 0.94, 1.12);
    vec3 cool_alloy = mix(vec3(0.020, 0.022, 0.034), vec3(0.064, 0.068, 0.090), cov_sat(luma * 2.1))
                    * mix(vec3(1.0), chroma, 0.42);
    cool_alloy *= 1.0 + 0.24 * brush + 0.16 * patches + 0.22 * grit.x + 0.14 * grain;
    vec3 albedo = mix(cool_alloy, vec3(0.148, 0.140, 0.156), wear * 0.68);
    vec3 base_f0 = mix(vec3(0.108, 0.118, 0.152), vec3(0.165, 0.132, 0.215), edge_f * 0.45);
    vec3 F = mix(base_f0, vec3(0.295, 0.288, 0.308), wear);
    float rough = clamp(0.45 - 0.15 * wear + 0.065 * brush + 0.05 * patches + 0.04 * grit.x, 0.16, 0.88);
    vec3 n = shaded_n;
    if (quality >= 2)
    {
        vec3 bump = grit.yzw * 0.048 + T * (0.062 * brush) + B * (0.018 * grain);
        bump -= n * dot(n, bump);
        n = normalize(n + bump);
        if (dot(n, geo_n) < 0.15)
            n = normalize(mix(geo_n, n, 0.5));
    }
    rough = cov_toksvig_rough(rough, 0.085, 0.5 * (grit_att + brush_att));
    vec3 f90;
    cov_fold_coat(0.16 * (1.0 - wear), albedo, F, rough, f90);

    out_diffuse = max(albedo, vec3(0.0));
    out_emission = max(in_emission, vec3(0.0));
    out_normal = normalize(n);
    out_roughness = clamp(rough, 0.11, 0.94);
    out_f0 = cov_sat3(F);
    out_f90 = cov_sat3(f90);
}

// ---------- Unified Entry Point (Raster + RT Primary + RT Secondary) ----------
//
// Inputs:
//   quality     : 2 = primary / near specular (full relief bump + micro-grain),
//                 1 = secondary bounce (fast regional albedo/roughness/F0/emission),
//                 0 = passthrough
//   profile     : COV_SCENERY_* (0..7)
//   world_pos   : world-space hit position
//   local_pos   : Halo model-space hit position (pass world_pos if unavailable)
//   has_local   : true in RT (pt_eval_surface / lt2_pt_wf_shade_model), false in Mode 0 frag
//   uv          : base-map UV coordinates (st * base_scale)
//   duv_dx,dy   : screen/cone UV differentials (dFdx/dFdy in frag, ray/cone diffs in compute)
//   base_diffuse: linear RGB base albedo (m.diffuse / raw_model_diffuse)
//   in_emission : linear RGB authored model emission (m.emission)
//   geo_n       : unit geometric face normal (oriented toward eye)
//   shaded_n    : unit smooth/interpolated shading normal (oriented toward eye)
//   eye         : camera or ray origin in world space
//   grad_u,v    : world-space UV tangent gradients (cov_tangent_grads or tbn[0], tbn[1])
//   px          : world-space pixel or ray-cone footprint
//   geo_bevel   : geometric edge bevel / curvature proxy [0..1] from cov_edge_bevel()
//
// Outputs:
//   out_diffuse, out_emission, out_normal, out_roughness, out_f0, out_f90
void cov_scenery_pbr_eval_ex(
    int quality, int profile,
    vec3 world_pos, vec3 local_pos, bool has_local,
    vec2 uv, vec2 duv_dx, vec2 duv_dy,
    vec3 base_diffuse, vec3 in_emission,
    vec3 geo_n, vec3 shaded_n, vec3 eye,
    vec3 grad_u, vec3 grad_v, float px, float geo_bevel,
    out vec3 out_diffuse, out vec3 out_emission, out vec3 out_normal,
    out float out_roughness, out vec3 out_f0, out vec3 out_f90)
{
    px = max(px, 1.0e-5);
    vec3 fn = dot(geo_n, geo_n) > 1.0e-8 ? normalize(geo_n) : vec3(0.0, 0.0, 1.0);
    vec3 sn = dot(shaded_n, shaded_n) > 1.0e-8 ? normalize(shaded_n) : fn;
    if (dot(sn, fn) < 0.0)
        sn = fn;

    if (quality <= 0)
    {
        out_diffuse = max(base_diffuse, vec3(0.0));
        out_emission = max(in_emission, vec3(0.0));
        out_normal = sn;
        out_roughness = 0.45;
        out_f0 = vec3(0.04);
        out_f90 = vec3(0.65);
        return;
    }

    vec3 T, B;
    cov_orthonormal_tb(sn, grad_u, grad_v, T, B);

    if (profile == COV_SCENERY_STORAGE ||
        profile == COV_SCENERY_STORAGE_LARGE ||
        profile == COV_SCENERY_UPLINK_CASING)
    {
        cov_eval_storage(quality, profile, world_pos, local_pos, has_local,
            uv, duv_dx, duv_dy, base_diffuse, in_emission,
            fn, sn, eye, T, B, grad_u, grad_v, px, geo_bevel,
            out_diffuse, out_emission, out_normal, out_roughness, out_f0, out_f90);
    }
    else if (profile == COV_SCENERY_UPLINK_MAST)
    {
        cov_eval_uplink_mast(quality, world_pos, local_pos, has_local,
            uv, duv_dx, duv_dy, base_diffuse, in_emission,
            fn, sn, eye, T, B, grad_u, grad_v, px, geo_bevel,
            out_diffuse, out_emission, out_normal, out_roughness, out_f0, out_f90);
    }
    else if (profile == COV_SCENERY_FIELD_ENGINE || profile == COV_SCENERY_FIELD_SHELL)
    {
        cov_eval_field_generator(quality, profile == COV_SCENERY_FIELD_SHELL,
            world_pos, local_pos, has_local,
            uv, duv_dx, duv_dy, fn, sn, eye, grad_u, grad_v, px, geo_bevel,
            out_diffuse, out_emission, out_normal, out_roughness, out_f0, out_f90);
    }
    else if (profile == COV_SCENERY_FIELD_SHIELD)
    {
        vec3 v = normalize(eye - world_pos);
        vec4 sf = cov_field_shield_eval(uv, dot(v, sn), 0.0);
        out_diffuse = vec3(0.005, 0.035, 0.065);
        out_emission = sf.rgb;
        out_normal = sn;
        out_roughness = 0.14;
        out_f0 = vec3(0.04, 0.08, 0.12);
        out_f90 = vec3(0.85, 0.95, 1.0);
    }
    else
    {
        cov_eval_metal_plate(quality, world_pos, fn, sn, eye, base_diffuse, in_emission, T, B, px, geo_bevel,
            out_diffuse, out_emission, out_normal, out_roughness, out_f0, out_f90);
    }
}

void cov_scenery_pbr_eval(
    int quality, int profile,
    vec3 world_pos, vec3 local_pos, bool has_local,
    vec2 uv, vec2 duv_dx, vec2 duv_dy,
    vec3 base_diffuse, vec3 in_emission,
    vec3 geo_n, vec3 shaded_n, vec3 eye,
    vec3 grad_u, vec3 grad_v, float px,
    out vec3 out_diffuse, out vec3 out_emission, out vec3 out_normal,
    out float out_roughness, out vec3 out_f0, out vec3 out_f90)
{
    float fallback_bevel = cov_sat(length(shaded_n - geo_n) * 3.5);
    cov_scenery_pbr_eval_ex(quality, profile, world_pos, local_pos, has_local,
        uv, duv_dx, duv_dy, base_diffuse, in_emission,
        geo_n, shaded_n, eye, grad_u, grad_v, px, fallback_bevel,
        out_diffuse, out_emission, out_normal, out_roughness, out_f0, out_f90);
}

#endif // SCENERY_COVENANT_GLSL
