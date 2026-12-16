// SCENERY_ROCK.GLSL
//
// Procedural world-space rock PBR (ported from tools/rock_study/rock.glsl and
// tools/scenery/surface.glsl) with quality tiers for primary G-buffer and
// secondary wavefront/SER path-traced hits.

#ifndef SCENERY_ROCK_GLSL
#define SCENERY_ROCK_GLSL

// Stationary stone in Xbox world units. All stages can use the same sample
// given the pixel footprint (or ray cone diameter) at the surface.
uint stoneHash(ivec3 cell)
{
    uvec3 v = uvec3(cell) * uvec3(0x9e3779b1u, 0x85ebca77u, 0xc2b2ae3du);
    uint h = (v.x ^ v.y ^ v.z) + 0x6a09e667u;
    h = (h ^ (h >> 16)) * 0x7feb352du;
    h = (h ^ (h >> 15)) * 0x846ca68bu;
    return h ^ (h >> 16);
}

float stoneValue(ivec3 cell)
{
    return float(stoneHash(cell) >> 8) * (2.0 / 16777216.0) - 1.0;
}

// Value and analytical gradient in lattice units. Each octave disappears
// when its cells are smaller than the footprint.
vec4 stoneBand(vec3 p, float rate, float px)
{
    float weight = 1.0 - smoothstep(0.27, 0.92, px * rate);
    if (weight <= 0.0)
        return vec4(0.0);
    vec3 q = p * rate;
    ivec3 i = ivec3(floor(q));
    vec3 f = fract(q);
    vec3 u = f * f * (3.0 - 2.0 * f);
    vec3 du = 6.0 * f * (1.0 - f);
    vec4 a = vec4(stoneValue(i), stoneValue(i + ivec3(0, 1, 0)),
                  stoneValue(i + ivec3(0, 0, 1)), stoneValue(i + ivec3(0, 1, 1)));
    vec4 b = vec4(stoneValue(i + ivec3(1, 0, 0)), stoneValue(i + ivec3(1, 1, 0)),
                  stoneValue(i + ivec3(1, 0, 1)), stoneValue(i + ivec3(1, 1, 1)));
    vec4 x = mix(a, b, u.x);
    vec2 y = mix(x.xz, x.yw, u.y);
    vec4 dx = b - a;
    vec3 gradient = vec3(mix(mix(dx.x, dx.y, u.y), mix(dx.z, dx.w, u.y), u.z),
                         mix(x.y - x.x, x.w - x.z, u.z), y.y - y.x);
    return weight * vec4(mix(y.x, y.y, u.z), du * gradient);
}

// Distance to the bisector of the nearest two grains and its inward normal.
// One hash places each grain. Lower-frequency warping breaks up the cuts.
float stoneJoint(vec3 q, out vec3 axis, out float tint)
{
    ivec3 cell = ivec3(floor(q));
    vec3 f = fract(q);
    vec3 a = vec3(0.0), b = a;
    float nearest = 100.0, nextDist = 100.0;
    tint = 0.0;
    for (int z = -1; z <= 1; ++z)
        for (int y = -1; y <= 1; ++y)
            for (int x = -1; x <= 1; ++x)
            {
                ivec3 offset = ivec3(x, y, z);
                uint h = stoneHash(cell + offset);
                vec3 jitter = vec3(uvec3(h, h >> 10, h >> 20) & 1023u) / 1023.0;
                vec3 d = vec3(offset) + 0.14 + 0.72 * jitter - f;
                float l = dot(d, d);
                if (l < nearest)
                {
                    b = a;
                    nextDist = nearest;
                    a = d;
                    nearest = l;
                    tint = jitter.y - 0.5;
                }
                else if (l < nextDist)
                {
                    b = d;
                    nextDist = l;
                }
            }
    float inv = 1.0 / max(length(a - b), 0.001);
    axis = (a - b) * inv;
    return 0.5 * (nextDist - nearest) * inv;
}

vec3 sceneryRockTilt(vec3 n, vec3 slope, vec3 v)
{
    vec3 t = normalize(n - (slope - n * dot(n, slope)));
    return normalize(t + max(0.0, min(0.1, dot(n, v)) - dot(t, v)) * v);
}

// Profiles 0 beach, 1 desert, 2 forest, 3 snow, 4 volcanic.
// base is linear RGB. groundHeight is signed distance above the local
// ground along world Z. Pass a large positive value for an unplaced sample.
void rockSurface(vec3 p, vec3 surface, vec3 eye, vec3 base, float px, float groundHeight,
                 int profile, out vec3 diffuse, out vec3 shaded, out float roughness,
                 out vec3 f0, out vec3 f90)
{
    px = max(0.00001, px);
    vec3 n = dot(surface, surface) > 1.0e-8 ? normalize(surface) : vec3(0.0, 0.0, 1.0);
    vec3 v = (eye - p) / max(length(eye - p), 0.00001);
    vec4 mass = stoneBand(p, 4.3, px);
    vec4 plate = stoneBand(p, 15.0, px);
    vec4 chip = stoneBand(p, 53.0, px);
    vec4 flake = stoneBand(p, 174.0, px);
    vec4 grit = stoneBand(p, 487.0, px);
    vec4 fine = stoneBand(p, 982.0, px);
    float bend = dot(vec4(mass.x, plate.x, chip.x, flake.x), vec4(0.14, 0.064, 0.028, 0.012));
    float grain = 0.148 * flake.x + 0.20 * grit.x + 0.23 * fine.x;
    vec3 slope = 0.10 * mass.yzw + 0.12 * plate.yzw + 0.136 * chip.yzw
               + 0.143 * flake.yzw + 0.15 * grit.yzw + 0.16 * fine.yzw;

    float cut = 0.0, bevel = 0.0, tint = 0.0;
    float visible = 1.0 - smoothstep(0.014, 0.058, px);
    if (visible > 0.0)
    {
        vec3 axis;
        vec3 scale = vec3(3.5, 4.2, 5.5);
        if (profile == 1) scale = vec3(2.6, 3.2, 7.3);
        if (profile == 2) scale = vec3(2.9, 2.6, 3.9);
        if (profile == 3) scale = vec3(3.3, 2.5, 3.1);
        if (profile == 4) scale = vec3(5.4, 5.2, 2.7);
        float edge = stoneJoint(p * scale + bend * vec3(1.0, -0.6, 1.3), axis, tint);
        float broken = visible * smoothstep(-0.43, 0.36, mass.x + 0.7 * chip.x + 0.29 * flake.x);
        if (profile == 3 || profile == 2)
            broken *= 0.7;
        float width = 0.02 + 3.5 * px;
        cut = broken * (1.0 - smoothstep(0.002, width, edge)) * (0.02 / width);
        bevel = broken * (1.0 - smoothstep(0.005, 0.094, edge));
        slope += normalize(axis * scale) * (0.61 * bevel + 0.52 * cut);
    }

    // Mineral staining follows local fractures.
    float vein = plate.x + 0.27 * chip.x + 0.084 * flake.x;
    float iron = smoothstep(0.11, 0.66, vein) * smoothstep(-0.2, 0.58, mass.x);
    float silica = (1.0 - smoothstep(0.018, 0.135, abs(vein)))
                 * smoothstep(0.13, 0.74, mass.x + 0.42 * flake.x) * (1.0 - smoothstep(0.003, 0.017, px));
    float mica = smoothstep(0.29, 0.75, flake.x + 0.42 * grit.x);
    slope += 0.067 * silica * plate.yzw;
    float cavity = 0.54 * cut + 0.21 * bevel;
    vec3 color = base * clamp(1.02 + 0.29 * visible * tint + 0.12 * mass.x + 0.16 * plate.x
                              + 0.19 * chip.x + grain, 0.42, 1.85);
    color *= 1.0 - iron * vec3(0.115, 0.244, 0.325);
    color = mix(color, vec3(0.44, 0.38, 0.306), 0.30 * silica + 0.19 * mica);
    color *= 1.0 - cavity;

    // Dust settles on exposed ledges, water collects near the footprint.
    float z = groundHeight + 0.024 * mass.x + 0.014 * plate.x + 0.006 * chip.x + 0.002 * flake.x;
    float foot = 1.0 - smoothstep(0.008, 0.059, z);
    float close = 1.0 - smoothstep(0.025, 0.145, z);
    float ledge = smoothstep(0.44, 0.94, n.z) * smoothstep(-0.4, 0.5, mass.x) * (1.0 - cavity);
    float wet = 0.0;
    float cover = 0.0;
    vec3 coat = vec3(0.0);
    if (profile == 0)
    {
        wet = close;
        cover = max(0.17 * ledge, 0.83 * foot * smoothstep(-0.66, 0.4, 0.54 + flake.x + grain + 0.35 * n.z));
        coat = vec3(0.32, 0.251, 0.18);
    }
    else if (profile == 1)
    {
        cover = 0.32 * ledge + 0.39 * foot + 0.16 * cavity;
        coat = vec3(0.34, 0.206, 0.114);
        color *= 1.0 - iron * vec3(0.02, 0.09, 0.14);
    }
    else if (profile == 2)
    {
        wet = min(1.0, 0.81 * close + 0.39 * cavity);
        float moss = smoothstep(-0.06, 0.49, plate.x + 0.38 * chip.x + 0.27 * flake.x);
        cover = moss * (0.52 * close + 0.38 * ledge + 0.23 * cavity);
        coat = vec3(0.078, 0.11, 0.037);
    }
    else if (profile == 3)
    {
        float drift = smoothstep(0.54, 0.87, n.z + 0.125 * mass.x + 0.056 * chip.x);
        cover = max(0.84 * drift, 0.67 * foot);
        wet = 0.27 * close;
        coat = vec3(0.72, 0.78, 0.84);
    }
    else if (profile == 4)
    {
        float pits = smoothstep(0.36, 0.75, -chip.x - 0.64 * flake.x);
        color *= 1.0 - 0.38 * pits;
        slope += 0.13 * pits * chip.yzw;
        cover = 0.24 * ledge + 0.37 * foot;
        coat = vec3(0.088, 0.08, 0.075);
    }
    cover = clamp(cover, 0.0, 1.0);
    color *= mix(vec3(1.0), vec3(0.52, 0.57, 0.61), wet);
    diffuse = clamp(mix(color, coat * (0.98 + 0.64 * grain), cover), 0.0, 1.0);
    roughness = clamp(0.77 - 0.24 * mica - 0.09 * silica + 0.15 * cavity + 0.06 * flake.x
                      - 0.33 * wet + 0.19 * cover, 0.24, 0.96);
    f0 = vec3(0.033 + 0.026 * mica + 0.014 * wet - 0.009 * cover);
    f90 = vec3(0.64 + 0.27 * wet);

    slope -= n * dot(n, slope);
    shaded = normalize(n - slope * min(0.91, 1.1 / max(length(slope), 0.0001)) * (1.0 - 0.62 * cover));
    // Preserve the visible hemisphere on grazing silhouettes.
    shaded = normalize(shaded + max(0.0, min(0.13, dot(n, v)) - dot(shaded, v)) * v);
}

// Tiered evaluator:
//   quality >= 2 : full rockSurface()
//   quality == 1 : fast 2-band stoneBand (rates 5.3, 35.0; tools/scenery/surface.glsl:85-89)
//   quality <= 0 : passthrough
void scenery_rock_eval(int quality, vec3 p, vec3 surface, vec3 eye, vec3 base, float px,
                       float groundHeight, int profile, out vec3 diffuse, out vec3 shaded,
                       out float roughness, out vec3 f0, out vec3 f90)
{
    vec3 n = dot(surface, surface) > 1.0e-8 ? normalize(surface) : vec3(0.0, 0.0, 1.0);
    if (quality >= 2)
    {
        rockSurface(p, n, eye, base, px, groundHeight, profile, diffuse, shaded, roughness, f0, f90);
    }
    else if (quality == 1)
    {
        px = max(0.00001, px);
        vec3 v = (eye - p) / max(length(eye - p), 0.00001);
        vec4 cut = stoneBand(p, 5.3, px);
        vec4 grain = stoneBand(p, 35.0, px);
        diffuse = clamp(base * (1.0 + 0.14 * cut.x + 0.11 * grain.x), 0.0, 1.0);
        shaded = sceneryRockTilt(n, 0.108 * cut.yzw + 0.083 * grain.yzw, v);
        roughness = 0.77;
        f0 = vec3(0.035);
        f90 = vec3(0.72);
    }
    else
    {
        diffuse = clamp(base, 0.0, 1.0);
        shaded = n;
        roughness = 0.79;
        f0 = vec3(0.035);
        f90 = vec3(0.72);
    }
}

#endif
