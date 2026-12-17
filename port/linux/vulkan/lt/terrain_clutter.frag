#version 460

// Layer 3: Mode 0 4-MRT PT-native G-buffer fragment shader for 3D opaque micro-clutter
// (pebbles, shells, scree, and tapered curved grass tufts).
// Emits exact channel-aligned DI_SURF + PT_MAT outputs matching lt/material_draw.frag (PT_NATIVE).

layout(early_fragment_tests) in;

layout(set = 3, binding = 2, std140) uniform WorldBlock
{
    layout(offset = 3136) vec4 grid0;
} world_block;

layout(location = 0) in vec3 v_world_pos;
layout(location = 1) in vec3 v_world_normal;
layout(location = 2) in vec4 v_color_kind;
layout(location = 3) in vec2 v_uv;
layout(location = 4) flat in uint v_mat_id;
layout(location = 5) flat in uint v_pt_flags;

layout(location = 0) out vec4 diffuse_albedo;
layout(location = 1) out vec4 emission;
layout(location = 2) out uvec4 inputs;
layout(location = 3) out uvec4 guides;

#define PT_SURF_FLAG_HAS_MAT 0x20u
#define GUIDES_MATERIAL_MARK 0x8000u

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

void main()
{
    bool is_grass = (v_mat_id == 4082u);
    bool is_shell = (v_mat_id == 4081u);
    bool is_scree = (v_mat_id == 4083u);

    vec3 n_in = normalize(v_world_normal);
    vec3 to_cam = world_block.grid0.xyz - v_world_pos;
    float depth = length(to_cam);
    vec3 V = to_cam / max(depth, 1.0e-6);

    vec3 raw_face = n_in;
    if (is_grass && !gl_FrontFacing)
        raw_face = -raw_face;

    vec3 face = raw_face;
    float fv = dot(face, V);
    if (fv < 0.0)
        face = is_grass ? -face : normalize(face + V * (0.02 - fv));

    vec3 n = face;
    float nv = dot(n, V);
    if (nv < 0.04)
        n = normalize(n + V * (0.04 - nv));
    if (dot(n, face) <= 0.0)
        n = face;

    // Physical per-primitive albedo & microfacet response
    vec3 albedo = v_color_kind.rgb;
    float roughness;
    vec3 f0;
    vec3 f90;
    bool two_sided = is_grass;
    bool foliage = is_grass;

    if (is_grass)
    {
        // Root-to-tip self-occlusion & fresh sunlit blade tip tint
        float h = clamp(v_uv.x, 0.0, 1.0);
        float root_ao = mix(0.48, 1.12, smoothstep(0.0, 0.85, h));
        vec3 tip_warm = mix(vec3(0.92, 0.96, 0.88), vec3(1.10, 1.06, 0.86), h);
        albedo = clamp(albedo * root_ao * tip_warm, vec3(0.01), vec3(0.85));
        roughness = mix(0.70, 0.56, h);
        f0 = vec3(0.028);
        f90 = vec3(0.28);
    }
    else if (is_shell)
    {
        // Sun-bleached scalloped shell chip with subtle pearlescent sheen
        float sheen = 0.88 + 0.16 * clamp(v_uv.x, 0.0, 1.0);
        albedo = clamp(albedo * sheen, vec3(0.02), vec3(0.92));
        roughness = 0.46;
        f0 = vec3(0.045);
        f90 = vec3(0.72);
    }
    else if (is_scree)
    {
        float shade = 0.82 + 0.24 * clamp(v_uv.x, 0.0, 1.0);
        albedo = clamp(albedo * shade, vec3(0.02), vec3(0.55));
        roughness = 0.85;
        f0 = vec3(0.030);
        f90 = vec3(0.24);
    }
    else
    {
        // Pebble / gravel
        float shade = 0.84 + 0.22 * clamp(v_uv.x, 0.0, 1.0);
        albedo = clamp(albedo * shade, vec3(0.02), vec3(0.82));
        roughness = 0.78;
        f0 = vec3(0.032);
        f90 = vec3(0.32);
    }

    bool playable = (v_pt_flags & 1u) != 0u;
    bool rough_spec_fold_on = (v_pt_flags & 2u) != 0u;
    bool glossy_s = any(greaterThan(max(f0, f90), vec3(0.0)));
    float f0_peak = max(f0.r, max(f0.g, f0.b));
    bool rough_fold = glossy_s && rough_spec_fold_on && playable && roughness >= 0.65 && f0_peak < 0.25;
    bool spec_el = glossy_s && !rough_fold && roughness >= 0.045;
    bool has_mat = glossy_s || foliage;

    uint gz_key = GUIDES_MATERIAL_MARK | ((v_mat_id + 1u) & 0x3FFFu);
    uint mat_tag = ((gz_key ^ (gz_key >> 7u)) & 0x1Fu) |
        (has_mat ? PT_SURF_FLAG_HAS_MAT : 0u) | (spec_el ? 0x40u : 0u);
    uint rough8 = uint(clamp(round(roughness * 255.0), 0.0, 255.0));
    uint ts_bit = two_sided ? 0x8000u : 0u;
    uint b16 = packSnorm4x8(vec4(octahedral_vec2(n), 0.0, 0.0)) & 0xFFFFu;

    diffuse_albedo = vec4(albedo, 0.75);
    emission = vec4(0.0, 0.0, 0.0, 1.0);
    inputs = uvec4(octahedral(raw_face), mat_tag | (rough8 << 7u) | ts_bit | (b16 << 16u),
        floatBitsToUint(depth), 0u);
    if (has_mat)
    {
        uint nx = octahedral(n);
        uint f0_w = pt_pack_u10_rgb(f0) | (foliage ? (1u << 30u) : 0u) | (1u << 31u);
        uint f90_w = pt_pack_u10_rgb(f90) | (two_sided ? (1u << 30u) : 0u);
        guides = uvec4(nx, f0_w, f90_w, 0u);
    }
    else
    {
        guides = uvec4(0u);
    }
}
