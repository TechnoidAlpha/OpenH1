// Shared with surface_bake.frag. Refresh via reuse.py.
float hash21(ivec2 c)
{
    uvec2 q = uvec2(c) * uvec2(1597334677u, 3812015801u);
    uint h = (q.x ^ q.y) * 1597334677u;
    h ^= h >> 16u;
    return float(h & 0x00FFFFFFu) * (1.0 / 16777216.0);
}

// Smooth 2D value noise with analytical spatial gradient: returns vec3(val in [-0.5, 0.5], dval/dx, dval/dy)
vec3 value_noise_grad(vec2 p)
{
    vec2 pi = floor(p);
    ivec2 i = ivec2(pi);
    vec2 f = p - pi;
    vec2 u = f * f * (3.0 - 2.0 * f);
    vec2 du = 6.0 * f * (1.0 - f);
    float a = hash21(i + ivec2(0, 0));
    float b = hash21(i + ivec2(1, 0));
    float c = hash21(i + ivec2(0, 1));
    float d = hash21(i + ivec2(1, 1));
    float val = mix(mix(a, b, u.x), mix(c, d, u.x), u.y) - 0.5;
    float gx = du.x * mix(b - a, d - c, u.y);
    float gy = du.y * mix(c - a, d - b, u.x);
    return vec3(val, gx, gy);
}

// 2-octave Nyquist-safe isotropic micro-grain: returns vec3(val in [-0.5, 0.5], gradient in cell units)
vec3 micro_grain_grad(vec2 uv, float freq)
{
    vec3 g1 = value_noise_grad(uv * freq);
    vec3 g2 = value_noise_grad(uv * (freq * 2.0) + vec2(37.1, 19.7));
    return vec3(0.68 * g1.x + 0.32 * g2.x, 0.68 * g1.yz + 0.32 * g2.yz);
}

// Anisotropic brushed-steel grain (stretched horizontally along X, sharp across Y)
vec3 brushed_metal_grad(vec2 uv)
{
    vec3 g1 = value_noise_grad(vec2(uv.x * 46.0, uv.y * 460.0));
    vec3 g2 = value_noise_grad(vec2(uv.x * 110.0 + 13.7, uv.y * 740.0 + 5.3));
    float val = 0.65 * g1.x + 0.35 * g2.x;
    vec2 gr = vec2(0.08 * g1.y + 0.05 * g2.y, 0.65 * g1.z + 0.35 * g2.z);
    return vec3(val, gr);
}

// Fine military powder-coat / bead-blasted alloy orange-peel micro-texture
vec3 powder_coat_grad(vec2 uv)
{
    vec3 g1 = value_noise_grad(uv * 280.0);
    vec3 g2 = value_noise_grad(uv * 540.0 + vec2(17.3, 41.9));
    return vec3(0.62 * g1.x + 0.38 * g2.x, 0.62 * g1.yz + 0.38 * g2.yz);
}

// Fine iridescent pearlescent metallic micro-flake for Covenant weapon carapaces
vec3 metallic_flake_grad(vec2 uv)
{
    vec3 f1 = value_noise_grad(uv * 520.0 + vec2(7.1, 29.3));
    vec3 flow = value_noise_grad(vec2(uv.x * 96.0, uv.y * 240.0));
    float val = 0.70 * f1.x + 0.30 * flow.x;
    vec2 gr = 0.70 * f1.yz + vec2(0.12 * flow.y, 0.30 * flow.z);
    return vec3(val, gr);
}

// Rotated 45-degree ballistic nylon / tactical rubber twill weave with exact analytical gradient.
vec3 diagonal_weave_grad(vec2 uv, vec2 freq)
{
    const float k = 0.70710678;
    vec2 r = vec2(uv.x + uv.y, uv.x - uv.y) * k;
    vec2 phase = 6.2831853 * r * freq;
    vec2 s = sin(phase);
    vec2 c = cos(phase);
    float val = 0.5 * (s.x + s.y) + 0.14 * (s.x * s.y);
    float drx = 0.5 * c.x + 0.14 * c.x * s.y;
    float dry = 0.5 * c.y + 0.14 * s.x * c.y;
    return vec3(val, (drx + dry) * k, (drx - dry) * k);
}

// Unsigned distance to 2D line segment [a, b]
float sd_segment(vec2 p, vec2 a, vec2 b)
{
    vec2 pa = p - a;
    vec2 ba = b - a;
    float h = clamp(dot(pa, ba) / max(dot(ba, ba), 1.0e-8), 0.0, 1.0);
    return length(pa - ba * h);
}

// Signed distance to rounded box [x0,y0]..[x1,y1] with corner radius r
float sd_rbox(vec2 p, float x0, float y0, float x1, float y1, float r)
{
    vec2 center = vec2((x0 + x1) * 0.5, (y0 + y1) * 0.5);
    vec2 half_sz = vec2((x1 - x0) * 0.5 - r, (y1 - y0) * 0.5 - r);
    vec2 q = abs(p - center) - half_sz;
    return length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - r;
}

// Encode signed tangent-space normal into RGBA16F matching material_draw.frag's
// (rgb * 255.0 - 128.0) / 127.0 decoding (16x finer angular precision than RGBA8!).
struct ArAtlasFeat
{
    float height;
    float panel;
    float lip;
    float scuffs;
    float green_dot;
};

void ar_groove(float d, float width, float depth, inout float height, inout float panel, inout float lip)
{
    float profile = 1.0 - smoothstep(width * 0.24, width + 0.22, d);
    height -= depth * profile;
    panel = max(panel, profile);
    lip = max(lip, 1.0 - smoothstep(0.06, 0.55, abs(d - width)));
}

void ar_hairline(vec2 p, vec2 a, vec2 b, float r, float raise_lip,
    inout float height, inout float panel, inout float lip)
{
    float d = sd_segment(p, a, b);
    ar_groove(d, r, r * 0.66, height, panel, lip);
    height += raise_lip * (1.0 - smoothstep(0.0, 0.60, abs(d - r)));
}

float ar_scuff_line(vec2 p, vec2 a, vec2 b, float strength, float w)
{
    vec2 pa = p - a;
    vec2 ba = b - a;
    float t = clamp(dot(pa, ba) / max(dot(ba, ba), 1.0e-6), 0.0, 1.0);
    float span = length(pa - ba * t);
    if (span > w + 0.25)
        return 0.0;
    float taper = pow(clamp(sin(3.14159265 * t), 0.0, 1.0), 0.68);
    return strength * taper * (1.0 - smoothstep(0.0, w + 0.18, span));
}

// Procedural hash-based localized micro-scuffs (replaces 530 random CPU segments in O(1) on GPU)
float ar_micro_scuffs(vec2 p)
{
    // 28x28 cell grid (~18px per cell in 512 atlas); each cell holds one deterministic micro-scratch
    vec2 cell_sz = vec2(18.0);
    vec2 cp = p / cell_sz;
    ivec2 ci = ivec2(floor(cp));
    float best = 0.0;
    for (int oy = -1; oy <= 1; oy++)
    {
        for (int ox = -1; ox <= 1; ox++)
        {
            ivec2 c = ci + ivec2(ox, oy);
            float h0 = hash21(c * 3 + ivec2(11, 29));
            if (h0 < 0.34)
                continue;
            float h1 = hash21(c * 5 + ivec2(71, 13));
            float h2 = hash21(c * 7 + ivec2(19, 83));
            float h3 = hash21(c * 11 + ivec2(43, 59));
            float h4 = hash21(c * 13 + ivec2(97, 37));
            vec2 a = (vec2(c) + vec2(h1, h2)) * cell_sz;
            float len = mix(2.5, 16.0, h3);
            // Bias half of scratches roughly horizontal (handling/holster wear), half varied
            float ang = (h4 < 0.5) ? (h4 * 2.0 - 0.5) * 0.78 : (h4 * 3.14159265);
            vec2 b = a + vec2(cos(ang), sin(ang)) * len;
            float str = mix(0.22, 0.72, fract(h0 * 7.31));
            float w = mix(0.10, 0.24, fract(h3 * 5.17));
            best = max(best, ar_scuff_line(p, a, b, str, w));
        }
    }
    return best;
}

ArAtlasFeat eval_ar_atlas(vec2 uv)
{
    vec2 p = fract(uv) * 512.0;
    ArAtlasFeat f;
    f.height = 0.0;
    f.panel = 0.0;
    f.lip = 0.0;
    f.scuffs = 0.0;
    f.green_dot = 0.0;

    // 5 machined recessed hatches, latches & cooling slots on the Xbox AR atlas
    {
        float d0 = sd_rbox(p, 106.5, 196.3, 164.2, 211.6, 6.7);
        ar_groove(abs(d0), 0.90, 0.53, f.height, f.panel, f.lip);
        f.height -= 0.31 * (1.0 - smoothstep(-0.52, 0.65, d0));
        f.height += (1.0 - smoothstep(-2.0, -0.5, d0)) * cos(6.2831853 * p.x / 3.35) * 0.16;

        float d1 = sd_rbox(p, 435.0, 136.0, 457.0, 166.0, 9.0);
        ar_groove(abs(d1), 0.90, 0.53, f.height, f.panel, f.lip);
        f.height -= 0.31 * (1.0 - smoothstep(-0.52, 0.65, d1));

        float d2 = sd_rbox(p, 46.0, 311.0, 141.0, 329.0, 3.0);
        ar_groove(abs(d2), 0.90, 0.53, f.height, f.panel, f.lip);
        f.height -= 0.31 * (1.0 - smoothstep(-0.52, 0.65, d2));

        float d3 = sd_rbox(p, 190.0, 242.0, 276.0, 247.0, 2.0);
        ar_groove(abs(d3), 0.90, 0.53, f.height, f.panel, f.lip);
        f.height -= 0.31 * (1.0 - smoothstep(-0.52, 0.65, d3));

        float d4 = sd_rbox(p, 300.0, 242.0, 386.0, 247.0, 2.0);
        ar_groove(abs(d4), 0.90, 0.53, f.height, f.panel, f.lip);
        f.height -= 0.31 * (1.0 - smoothstep(-0.52, 0.65, d4));
    }

    // 6 recessed slotted fasteners
    const vec3 screws[6] = vec3[6](
        vec3(278.9, 202.6, 4.05),
        vec3(305.6, 220.2, 3.32),
        vec3(363.1, 220.0, 3.18),
        vec3(409.0, 293.0, 3.40),
        vec3(446.4, 151.5, 5.20),
        vec3(496.0, 126.0, 3.80)
    );
    for (int i = 0; i < 6; i++)
    {
        vec2 sc = screws[i].xy;
        float r = screws[i].z;
        float d = length(p - sc);
        ar_groove(abs(d - r), 0.79, 0.50, f.height, f.panel, f.lip);
        ar_groove(max(abs(p.y - sc.y), abs(p.x - sc.x) - r * 0.63), 0.48, 0.24, f.height, f.panel, f.lip);
        f.height += 0.37 * (1.0 - smoothstep(r - 1.6, r, d));
    }

    // 4 vertical structural casting panel seams
    const vec3 vjoints[4] = vec3[4](
        vec3(210.9, 110.0, 218.0),
        vec3(356.6, 186.0, 224.0),
        vec3(25.4,  253.0, 375.0),
        vec3(455.0, 422.0, 471.0)
    );
    for (int i = 0; i < 4; i++)
    {
        float d = max(abs(p.x - vjoints[i].x), max(vjoints[i].y - p.y, p.y - vjoints[i].z));
        ar_groove(d, 1.16, 0.69, f.height, f.panel, f.lip);
    }

    // 6-segment rolled arch around rear display housing
    ar_hairline(p, vec2(295.2, 139.8), vec2(305.0, 115.0), 0.51, 0.042, f.height, f.panel, f.lip);
    ar_hairline(p, vec2(305.0, 115.0), vec2(351.0, 124.0), 0.51, 0.042, f.height, f.panel, f.lip);
    ar_hairline(p, vec2(351.0, 124.0), vec2(370.0, 139.0), 0.51, 0.042, f.height, f.panel, f.lip);
    ar_hairline(p, vec2(370.0, 139.0), vec2(363.0, 150.0), 0.51, 0.042, f.height, f.panel, f.lip);
    ar_hairline(p, vec2(363.0, 150.0), vec2(313.0, 163.0), 0.51, 0.042, f.height, f.panel, f.lip);
    ar_hairline(p, vec2(313.0, 163.0), vec2(296.0, 151.0), 0.51, 0.042, f.height, f.panel, f.lip);

    // Longitudinal upper-casting seams
    ar_hairline(p, vec2(292.0,   5.4), vec2(503.0,   5.4), 0.57, 0.040, f.height, f.panel, f.lip);
    ar_hairline(p, vec2(292.0,  43.8), vec2(503.0,  43.8), 0.57, 0.040, f.height, f.panel, f.lip);
    ar_hairline(p, vec2(120.0, 208.7), vec2(289.0, 208.7), 0.57, 0.050, f.height, f.panel, f.lip);
    ar_hairline(p, vec2(163.0, 202.9), vec2(188.0, 202.9), 0.36, 0.008, f.height, f.panel, f.lip);
    ar_hairline(p, vec2(189.0, 256.4), vec2(396.0, 256.4), 0.42, 0.040, f.height, f.panel, f.lip);

    // Ribbed hatch ridges inside the oval inset
    float hatch = 1.0 - smoothstep(-0.65, 0.30, sd_rbox(p, 107.3, 197.1, 163.7, 211.4, 6.4));
    f.panel = max(f.panel, hatch * 0.42);
    float teeth = (0.5 + 0.5 * cos((p.x - 131.0) * 1.86)) * hatch * smoothstep(124.0, 130.0, p.x);
    f.height += 0.21 * teeth;
    f.lip = clamp(f.lip + teeth * 0.44, 0.0, 1.0);

    // Iconic green enamel indicator dot & its machined circular surround
    float gdist = length(p - vec2(452.39, 411.5));
    f.green_dot = 1.0 - smoothstep(8.2, 10.35, gdist);
    ar_groove(abs(gdist - 10.55), 0.92, 0.50, f.height, f.panel, f.lip);
    f.height += 0.70 * f.green_dot;

    // 9 authored hero diagonal receiver scrapes + deterministic procedural micro-scuffs
    float sc = 0.0;
    sc = max(sc, ar_scuff_line(p, vec2(299.0,  94.0), vec2(352.0,  72.0), 1.0, 0.23));
    sc = max(sc, ar_scuff_line(p, vec2(316.0,  82.0), vec2(433.0,  64.0), 1.0, 0.23));
    sc = max(sc, ar_scuff_line(p, vec2(405.0,  65.0), vec2(421.0,  78.0), 1.0, 0.23));
    sc = max(sc, ar_scuff_line(p, vec2(129.0,  12.0), vec2(152.0,  24.0), 1.0, 0.23));
    sc = max(sc, ar_scuff_line(p, vec2(127.0, 145.0), vec2(168.0, 178.0), 1.0, 0.23));
    sc = max(sc, ar_scuff_line(p, vec2(152.0, 174.0), vec2(194.0, 168.0), 1.0, 0.23));
    sc = max(sc, ar_scuff_line(p, vec2(198.0, 182.0), vec2(218.0, 163.0), 1.0, 0.23));
    sc = max(sc, ar_scuff_line(p, vec2(318.0, 209.0), vec2(334.0, 207.0), 1.0, 0.23));
    sc = max(sc, ar_scuff_line(p, vec2(404.0,  19.0), vec2(437.0,  16.0), 1.0, 0.23));
    sc = max(sc, ar_micro_scuffs(p));
    f.scuffs = sc;
    f.height -= sc * 0.14;
    return f;
}

// Fast height-only wrapper for central-difference machined bevel gradients at 2048px
float ar_machined_height(vec2 uv)
{
    return eval_ar_atlas(uv).height;
}

// ---------- MA5B Assault Rifle Display Aperture SDF (normalized [0,1] UV space)

float ar_display_edge_sdf(vec2 uv)
{
    vec2 fuv = fract(uv);
    vec2 q = vec2(abs(fuv.x - 0.154), fuv.y);
    return min(
        min(0.974 - q.y, 0.124 - q.x - 0.205 * max(q.y - 0.814, 0.0)),
        min(0.124 - q.x - 0.248 * max(0.814 - q.y, 0.0),
            min(0.086 - q.x - 0.234 * (0.663 - q.y),
                0.05185 - length(vec2(q.x, max(0.537 - q.y, 0.0))) + max(q.y - 0.537, 0.0))));
}

