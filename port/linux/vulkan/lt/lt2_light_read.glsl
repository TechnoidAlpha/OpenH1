// LT2_LIGHT_READ.GLSL
//
// lt2's light as the output's pixels read it, with no light image at the output's resolution (docs/lt2.md, "option
// B"): every reader of lt2's light (the compose, lt/compose.frag; Halo's own draws that read display.rt_bounce's
// binding: forward glass and water, the models' reflections) reads the light at the lighting's resolution through
// lt2_light_at, which does at one output pixel what lt/lt2_scale_up.comp did for the whole window:
//   - a joint upsample on the pixel's own surface: the 4 lighting texels of the bilinear tent about it, each kept only
//     where it is of the pixel's owner, its point on the pixel's plane (within 3 tolerances: 1% of the distance) and its
//     normal alike (0.9), weighed by the tent, its plane (exp(-plane^2)) and its shaded normal (cs^16); where the tent
//     keeps none, the 4 x 4 about it by a Gaussian under the same tests; where those keep none (a surface seen nearly
//     edge-on, a thin one: few lighting texels of its own), the 8 x 8 about it under looser tests of the same surface
//     (its owner, its plane within 6 tolerances, its normal within 0.7, its point near the pixel's: within 10% of the
//     distance), by distance, plane, normal and nearness; where those keep none, the most alike texel of its owner
//     that is near the pixel's point or not behind it (the light past a silhouette is never taken); none: no light,
//     a pixel the C's follow-up at the output's resolution would have to light (docs/lt2-findings.md). Tested
//     cheapest first (owner, plane, normal), and a flat interior (all 4 of
//     the pixel's surface, within a quarter of a tolerance of its plane, normals and shaded normals alike within
//     0.995, each half's and the highlight's luminance alike within 3%, not a mirror's pixel) takes the plain
//     bilinear blend, the weights it skips between 0.87 and 1 over light that agrees: the same to 0.2%;
//   - the lights' highlight (the left half's alpha, lt/lt2_highlight.glsl) unpacked, weighed as the light, packed
//     again;
//   - lane H's mirrors at the output's resolution: at a mirror's pixel the lighting's reflection (the reflect image's,
//     under the same weights) is taken out of the right half and the mirror's put in;
//   - lane F's suns at the output's resolution (HALO_LT2_SUNS_FULL) added to the left half;
//   - lane V's sun in the fog (lt/lt2_volume_sun.comp, at the lighting's resolution: the difference the compose adds
//     to the grid's fog, and the distance it runs to) under the same weights as the light, each also by how near its
//     distance is to the pixel's (exp(-(dd / 5% of d)^2)): the difference is the fog's light from the eye to that
//     distance, so a texel of the same owner and plane far behind the pixel (past a silhouette) holds the light of a
//     long reach of air the pixel's ray stops short of; where none is near, the nearest's; its own out.
// At lighting scale 1 the light is the output's: the texel at the pixel, read as it is.
// The upsample's count of pixels with none of their surface near (lt2_scale_up's frame buffer word) is not kept: a
// reader is a draw's fragment, with no buffer to count into.
//
// What it returns is what the old light image (LT2_IMAGE_FINAL at the output's resolution) held at the pixel: the left
// half (reflection_half false) the diffuse light, E / pi, and the highlight packed in its alpha; the right half the
// reflections' radiance and 1. lt2_light_both gives both at once (one walk of the taps).
//
// ---------- the bindings (the occlusion set, XGPU_VULKAN_SET_OCCLUSION; xgpu_vulkan.h's XGPU_VULKAN_BINDING_LT2_*)
// The includer that declares them itself defines LT2_LIGHT_READ_DECLARED first; else they are declared here, in set
// LT2_LIGHT_READ_SET (3 where not defined):
//   RT_BOUNCE (10)  lt2_read_light      sampler2D   the light at the lighting's resolution (lt2_final's): 2 W x (H + 1)
//                                                   RGBA32F; texel (x, y) the left half, (x + W, y) the right; its row H
//                                                   the reader's parameters (below)
//   16              lt2_read_inputs     usampler2D  the pre-pass's inputs at the lighting's resolution
//   17              lt2_read_guides     usampler2D  ... its guides
//   18              lt2_read_full_inputs usampler2D the pre-pass's inputs at the output's resolution
//   19              lt2_read_full_guides usampler2D ... its guides
//   20              lt2_read_reflect    sampler2D   lane H's reflect image (the lighting's)
//   21              lt2_read_mirrors    sampler2D   lane H's mirrors at the output's resolution (a > 0 a mirror's pixel)
//   22              lt2_read_suns       sampler2D   lane F's suns at the output's resolution
//   23              lt2_read_air        sampler2D   lane V's sun in the fog at the lighting's resolution (rgb: what
//                                                   the compose adds to the grid's fog, a the distance it runs to:
//                                                   lt/lt2_volume_sun.comp)
// Where a binding has nothing (no mirrors, no output-resolution suns), the parameters' flags say so and it is not
// read. The host binds them all (xgpu_vulkan_lt2.h's xgpu_vulkan_lt2_light_read, xgpu_vulkan.c's occlusion set).
//
// ---------- the parameters (the light image's row H, texels 0 to 8, each four floats, written by lt/lt2_final.comp)
//   0  the lighting's window corners (the uniforms' corners at the lighting's resolution)
//   1  the lighting's rectangle (the texels lit)
//   2  x W (the lighting's width: the right half's offset), y the scale, z flags (LT2_READ_MIRRORS, LT2_READ_SUNS,
//      LT2_READ_AIR), w 8
//      (LT2_VIEW_UPSAMPLE) where each pixel is tinted by how its light was found (LT2_READ_CLASS_*), else 0: the tent's
//      as it is (red where it is black), the 4 x 4's yellow, the 8 x 8's cyan, the most alike texel's blue, none
//      magenta
//   3  the output's window corners (the pixels a reader's gl_FragCoord counts)
//   4 to 7  the camera (xgpu_world_ao_pass's camera[0..3]: lt/camera.glsl's, camera[2].w the first-person weapon's
//           tangents)
//   8  x the reflections' preview (HALO_LT2_REFLECT_PREVIEW, 1 none): the factor lane H's reflections are taken at here,
//      the lighting's (the reflect image's, out of the right half) and the mirror's alike; lt2_final has scaled the
//      right half's own by it already

#ifndef LT2_LIGHT_READ_GLSL
#define LT2_LIGHT_READ_GLSL

// (camera.glsl has no guard of its own: an includer that has it already defines LT2_LIGHT_READ_HAS_CAMERA)
#ifndef LT2_LIGHT_READ_HAS_CAMERA
#include "camera.glsl"
#endif
#include "lt2_highlight.glsl"

#define LT2_READ_MIRRORS 1u
#define LT2_READ_SUNS 2u
#define LT2_READ_AIR 4u
#define LT2_READ_PT_RR 16u // Keep the PT display transfer invertible until Ray Reconstruction.
#define LT2_READ_PT 8u  // Left RGB is E/pi, right RGB is reflected radiance including the surface BRDF.
#define LT2_READ_PT_DEFAULT_LIGHT 32u // No BSP lattice (e.g. ui.map skybox): apply model_still_light() fallback.
#define LT2_READ_PT_INTERLEAVED 64u   // Diffuse at (2*x, y) and specular at (2*x+1, y) in 2*W x H light image.
#define LT2_READ_PARAMETERS 8
// (xgpu.h's XGPU_WORLD_AO_INPUT_PRESENT; world_rt.h's WORLD_RT_OWNER_FIRST_PERSON)
#define LT2_READ_PRESENT 0x400u
#define LT2_READ_FIRST_PERSON 65535u
// Sentinel threshold separating sky texels (+/-32768.0) from surface distances (<= 16000.0) in lt2_read_air.
#define LT2_READ_SKY_ALPHA 24000.0
// (lt2_common.glsl's LT2_VIEW_UPSAMPLE: the parameters' texel 2's w, the pixels tinted by their class)
#define LT2_READ_VIEW_UPSAMPLE 8
// how a pixel's light was found (lt2_read_class, the view's tint)
#define LT2_READ_CLASS_TENT 0
#define LT2_READ_CLASS_GAUSSIAN 1
#define LT2_READ_CLASS_WIDE 2
#define LT2_READ_CLASS_BEST 3
#define LT2_READ_CLASS_NONE 4

#ifndef LT2_LIGHT_READ_DECLARED
#ifndef LT2_LIGHT_READ_SET
#define LT2_LIGHT_READ_SET 3
#endif
layout(set = LT2_LIGHT_READ_SET, binding = 10) uniform sampler2D lt2_read_light;
layout(set = LT2_LIGHT_READ_SET, binding = 16) uniform usampler2D lt2_read_inputs;
layout(set = LT2_LIGHT_READ_SET, binding = 17) uniform usampler2D lt2_read_guides;
layout(set = LT2_LIGHT_READ_SET, binding = 18) uniform usampler2D lt2_read_full_inputs;
layout(set = LT2_LIGHT_READ_SET, binding = 19) uniform usampler2D lt2_read_full_guides;
layout(set = LT2_LIGHT_READ_SET, binding = 20) uniform sampler2D lt2_read_reflect;
layout(set = LT2_LIGHT_READ_SET, binding = 21) uniform sampler2D lt2_read_mirrors;
layout(set = LT2_LIGHT_READ_SET, binding = 22) uniform sampler2D lt2_read_suns;
layout(set = LT2_LIGHT_READ_SET, binding = 23) uniform sampler2D lt2_read_air;
layout(set = LT2_LIGHT_READ_SET, binding = 24) uniform sampler2D lt2_read_meta;
#endif

// ---------- the parameters, read once a pixel
struct Lt2Read
{
    ivec4 corners, rectangle, full_corners;
    int width, scale, view;
    uint flags;
    float preview;
    // the eye's exposure (lt/lt2_final.comp's): 1 none, less where a hot spot stopped the view down
    float exposure;
    vec4 camera[4];
};

Lt2Read lt2_read_parameters()
{
    Lt2Read r;
    bool from_meta = textureSize(lt2_read_meta, 0).x >= 9;
    int row = from_meta ? 0 : (textureSize(lt2_read_light, 0).y - 1);
    vec4 sizes = from_meta ? texelFetch(lt2_read_meta, ivec2(2, 0), 0) :
        texelFetch(lt2_read_light, ivec2(2, row), 0);
    r.width = int(sizes.x);
    r.scale = int(sizes.y);
    r.flags = uint(sizes.z);
    r.view = int(sizes.w);
    r.corners = ivec4(from_meta ? texelFetch(lt2_read_meta, ivec2(0, 0), 0) :
        texelFetch(lt2_read_light, ivec2(0, row), 0));
    r.full_corners = ivec4(from_meta ? texelFetch(lt2_read_meta, ivec2(3, 0), 0) :
        texelFetch(lt2_read_light, ivec2(3, row), 0));
    vec4 preview = from_meta ? texelFetch(lt2_read_meta, ivec2(8, 0), 0) :
        texelFetch(lt2_read_light, ivec2(8, row), 0);
    r.preview = preview.x;
    r.exposure = preview.y > 0.0 ? min(preview.y, 1.0) : 1.0;
    // At lighting scale 1 (pure PT), lt2_light_both reads the pixel directly and never needs
    // r.rectangle or r.camera[0..3]: skip 5 redundant texelFetches per output pixel.
    if (r.scale <= 1)
    {
        r.rectangle = r.corners;
        for (int k = 0; k < 4; k++)
            r.camera[k] = vec4(0.0);
        return r;
    }
    r.rectangle = ivec4(from_meta ? texelFetch(lt2_read_meta, ivec2(1, 0), 0) :
        texelFetch(lt2_read_light, ivec2(1, row), 0));
    for (int k = 0; k < 4; k++)
        r.camera[k] = from_meta ? texelFetch(lt2_read_meta, ivec2(4 + k, 0), 0) :
            texelFetch(lt2_read_light, ivec2(4 + k, row), 0);
    return r;
}

// ---------- the geometry

vec3 lt2_read_unfold(vec2 e)
{
    vec2 a = abs(e);
    float z = 1.0 - a.x - a.y;
    float t = max(-z, 0.0);
    vec2 f = e + vec2(e.x >= 0.0 ? -t : t, e.y >= 0.0 ? -t : t);
    return normalize(vec3(f, z));
}

vec2 lt2_read_to_screen(vec2 at, ivec4 c)
{
    return (at - vec2(c.xy)) * 2.0 / vec2(c.zw - c.xy) - 1.0;
}

vec2 lt2_read_from_screen(vec2 screen, ivec4 c)
{
    return vec2(c.xy) + (screen + 1.0) * 0.5 * vec2(c.zw - c.xy);
}

// the unit ray through a screen point (-1 to 1 over corners), its owner's projection (the weapon's tangents its own)
vec3 lt2_read_ray(Lt2Read r, vec2 screen, uint owner)
{
    float t = (owner & 0xFFFFu) == LT2_READ_FIRST_PERSON && r.camera[2].w > 0.0 ? r.camera[2].w : 1.0;
    return normalize(camera_ray(r.camera[1].xyz, r.camera[2].xyz, r.camera[3].xyz, screen, t));
}

// the shaded normal from a guide's word, the geometric n where it has none or one turned away (as lt2_surface)
vec3 lt2_read_shaded(uint word, vec3 n)
{
    vec3 s = lt2_read_unfold(unpackSnorm2x16(word));
    return dot(s, s) < 0.5 || dot(s, n) < 0.0 ? n : s;
}

float lt2_read_pow16(float x)
{
    x *= x;
    x *= x;
    x *= x;
    return x * x;
}

float lt2_read_luminance(vec3 c)
{
    return dot(c, vec3(0.2126, 0.7152, 0.0722));
}

// ---------- the walk

// the pixel's surface
struct Lt2ReadPixel
{
    uint owner, material;
    vec3 n, s, p;
    float tolerance, distance;
    bool mirror;
};

// the light gathered: each half, the highlight, the mirror's lighting reflection; their weight; and lane V's sun in
// the fog, by its own weight (the light's by view distance), the nearest texel's in view distance beside it
struct Lt2ReadSum
{
    vec3 left, right, highlight, reflection, air, air_nearest;
    float weight, specular_weight, air_weight, air_apart;
};

Lt2ReadSum lt2_read_none()
{
    Lt2ReadSum a;
    a.left = a.right = a.highlight = a.reflection = a.air = a.air_nearest = vec3(0.0);
    a.weight = a.specular_weight = a.air_weight = 0.0;
    a.air_apart = 1.0e30;
    return a;
}

// a lighting texel's light (its point's ray not read: the caller's tests have) into a, weighed w
void lt2_read_add(Lt2Read r, Lt2ReadPixel g, ivec2 texel, float w, inout Lt2ReadSum a)
{
    vec4 left = texelFetch(lt2_read_light, texel, 0);
    a.left += w * left.rgb;
    a.highlight += w * lt2_highlight_unpack(left.a);
    float ws = w;
    if ((r.flags & LT2_READ_PT) != 0u)
    {
        uint other = texelFetch(lt2_read_guides, texel, 0).z;
        uint mask = g.material >> 24, other_mask = other >> 24;
        if (((g.material ^ other) & 0x3fffu) != 0u || (mask == 0u) != (other_mask == 0u))
            ws = 0.0;
        else
        {
            vec2 apart = vec2(int(mask) - int(other_mask), int((g.material >> 16) & 255u) - int((other >> 16) & 255u));
            ws *= exp(-dot(apart, apart) / (32.0 * 32.0));
        }
    }
    a.right += ws * texelFetch(lt2_read_light, texel + ivec2(r.width, 0), 0).rgb;
    a.specular_weight += ws;
    if (g.mirror)
    {
        vec4 reflected = texelFetch(lt2_read_reflect, texel, 0);
        a.reflection += w * (reflected.a > 0.0 ? reflected.rgb : vec3(0.0));
    }
    if ((r.flags & LT2_READ_AIR) != 0u && w > 0.0)
    {
        vec4 air = texelFetch(lt2_read_air, texel, 0);
        float tap_dist = abs(air.a) > LT2_READ_SKY_ALPHA ? 1.0e6 : air.a;
        float apart = abs(tap_dist - g.distance) / (0.05 * g.distance + 1.0e-4);
        float wa = w * exp(-apart * apart);
        a.air += wa * air.rgb;
        a.air_weight += wa;
        if (apart < a.air_apart)
        {
            a.air_apart = apart;
            float ratio = tap_dist / max(g.distance, 1.0e-4);
            float keep = (air.a == 0.0 || abs(air.a) > LT2_READ_SKY_ALPHA) ? 0.0 :
                (ratio > 1.0 ? (1.0 - smoothstep(1.15, 1.8, ratio)) : smoothstep(0.35, 0.90, ratio));
            a.air_nearest = air.rgb * keep;
        }
    }
    a.weight += w;
}

// a lighting texel's tests for the pixel, cheapest first: false where it is not of the pixel's owner, else its plane
// distance (in tolerances), its normal and that normal's cosine with the pixel's
bool lt2_read_test(Lt2Read r, Lt2ReadPixel g, ivec2 texel, out float plane, out float cn, out vec3 n)
{
    plane = 1.0e9;
    cn = -1.0;
    n = vec3(0.0, 0.0, 1.0);
    if (any(lessThan(texel, r.rectangle.xy)) || any(greaterThanEqual(texel, r.rectangle.zw)))
        return false;
    uvec4 w = texelFetch(lt2_read_inputs, texel, 0);
    if ((w.y & LT2_READ_PRESENT) == 0u || w.w != g.owner)
        return false;
    vec3 p = lt2_read_ray(r, lt2_read_to_screen(vec2(texel) + 0.5, r.corners), w.w) * uintBitsToFloat(w.z);
    plane = abs(dot(p - g.p, g.n)) / g.tolerance;
    n = lt2_read_unfold(unpackSnorm2x16(w.x));
    cn = dot(g.n, n);
    return true;
}

// ... and its shaded normal's cosine with the pixel's (read only where the cheaper tests leave it wanted)
float lt2_read_cs(Lt2ReadPixel g, ivec2 texel, vec3 n)
{
    return dot(g.s, lt2_read_shaded(texelFetch(lt2_read_guides, texel, 0).x, n));
}

// the tent's 4 taps about at (base its floor, f the pixel's place in it); its weight 0 where none is kept
Lt2ReadSum lt2_read_tent(Lt2Read r, Lt2ReadPixel g, ivec2 base, vec2 f)
{
    float plane[4], cs[4];
    uint kept = 0u;
    bool even = !g.mirror;
    vec3 low = vec3(1.0e30), high = vec3(-1.0e30);
    for (int k = 0; k < 4; k++)
    {
        ivec2 texel = base + ivec2(k & 1, k >> 1);
        float cn;
        vec3 n;
        plane[k] = 0.0;
        cs[k] = 0.0;
        if (!lt2_read_test(r, g, texel, plane[k], cn, n) || plane[k] > 3.0 || cn < 0.9)
        {
            even = false;
            continue;
        }
        cs[k] = lt2_read_cs(g, texel, n);
        kept |= 1u << k;
        even = even && plane[k] < 0.25 && cn > 0.995 && cs[k] > 0.995;
        if (even)
        {
            vec4 left = texelFetch(lt2_read_light, texel, 0);
            vec3 lum = vec3(lt2_read_luminance(left.rgb),
                lt2_read_luminance(texelFetch(lt2_read_light, texel + ivec2(r.width, 0), 0).rgb),
                lt2_read_luminance(lt2_highlight_unpack(left.a)));
            low = min(low, lum);
            high = max(high, lum);
        }
    }
    // (a flat interior: its 4 texels' light alike within 3%, each half's and the highlight's)
    even = even && all(lessThanEqual(high - low, 0.03 * low + 1.0e-4));
    Lt2ReadSum a = lt2_read_none();
    for (int k = 0; k < 4; k++)
    {
        if ((kept & (1u << k)) == 0u)
            continue;
        ivec2 o = ivec2(k & 1, k >> 1);
        vec2 d = vec2(o) - f;
        float w = max(0.0, 1.0 - abs(d.x)) * max(0.0, 1.0 - abs(d.y));
        if (!even)
            w *= exp(-plane[k] * plane[k]) * lt2_read_pow16(max(cs[k], 0.0));
        lt2_read_add(r, g, base + o, w, a);
    }
    return a;
}

// a sum's light divided by its weight
Lt2ReadSum lt2_read_normalized(Lt2ReadSum a)
{
    float k = 1.0 / a.weight;
    a.left *= k;
    a.right *= 1.0 / max(a.specular_weight, 0.01 * a.weight);
    a.highlight *= k;
    a.reflection *= k;
    return a;
}

// where the tent kept none: the 4 x 4 about it by a Gaussian under the same tests (cls GAUSSIAN); where those keep
// none, the 8 x 8 about it under the looser tests of the same surface (WIDE: a surface seen nearly edge-on, or a thin
// one, has few lighting texels of its own, and their normals and planes, rebuilt at the lighting's pixels, differ
// more); else the most alike texel of the owner near the pixel's point or not behind it (BEST); else none (NONE).
// (The tent's own sum over the 4 x 4 is the same 4 taps', none, and is not formed)
Lt2ReadSum lt2_read_fallback(Lt2Read r, Lt2ReadPixel g, ivec2 base, vec2 f, float distance, out int cls)
{
    Lt2ReadSum wide = lt2_read_none();
    for (int k = 0; k < 16; k++)
    {
        ivec2 o = ivec2(k % 4 - 1, k / 4 - 1);
        float plane, cn;
        vec3 n;
        if (!lt2_read_test(r, g, base + o, plane, cn, n) || cn < 0.9 || plane > 3.0)
            continue;
        float cs = lt2_read_cs(g, base + o, n);
        vec2 d = vec2(o) - f;
        lt2_read_add(r, g, base + o, exp(-dot(d, d) * 0.5) * exp(-plane * plane) * lt2_read_pow16(max(cs, 0.0)), wide);
    }
    if (wide.weight > 1.0e-4)
    {
        cls = LT2_READ_CLASS_GAUSSIAN;
        return lt2_read_normalized(wide);
    }
#ifdef LT2_READ_OLD_FALLBACK
    // (checking: the fallback before the 8 x 8, the most alike texel of the 4 x 4's of the owner, however far off)
    {
        float most = -1.0e9;
        int most_k = -1;
        for (int k = 0; k < 16; k++)
        {
            ivec2 o = ivec2(k % 4 - 1, k / 4 - 1);
            float plane, cn;
            vec3 n;
            if (!lt2_read_test(r, g, base + o, plane, cn, n))
                continue;
            float alike = cn + lt2_read_cs(g, base + o, n) - 0.1 * min(plane, 10.0);
            if (alike > most)
            {
                most = alike;
                most_k = k;
            }
        }
        Lt2ReadSum old = lt2_read_none();
        cls = LT2_READ_CLASS_NONE;
        if (most_k >= 0)
        {
            lt2_read_add(r, g, base + ivec2(most_k % 4 - 1, most_k / 4 - 1), 1.0, old);
            cls = LT2_READ_CLASS_BEST;
        }
        return old;
    }
#endif
    // (the 8 x 8: the surface's own texels a little further, each its owner's, on the pixel's plane within 6
    // tolerances, its normal within 0.7 and its point within 10% of the distance of the pixel's (so neither a surface
    // past the silhouette, on the plane's extension far behind, nor one across a crease is taken), weighed by its
    // distance in texels, its plane, its normal and its nearness; the most alike texel kept meanwhile)
    float near = 0.1 * distance + 1.0e-3;
    float best = -1.0e9;
    ivec2 best_texel = ivec2(0);
    bool found = false;
    for (int k = 0; k < 64; k++)
    {
        ivec2 o = ivec2(k % 8 - 3, k / 8 - 3);
        ivec2 texel = base + o;
        if (any(lessThan(texel, r.rectangle.xy)) || any(greaterThanEqual(texel, r.rectangle.zw)))
            continue;
        uvec4 w = texelFetch(lt2_read_inputs, texel, 0);
        if ((w.y & LT2_READ_PRESENT) == 0u || w.w != g.owner)
            continue;
        float depth = uintBitsToFloat(w.z);
        vec3 p = lt2_read_ray(r, lt2_read_to_screen(vec2(texel) + 0.5, r.corners), w.w) * depth;
        vec3 n = lt2_read_unfold(unpackSnorm2x16(w.x));
        float cn = dot(g.n, n);
        float apart = length(p - g.p);
        float plane = abs(dot(p - g.p, g.n)) / g.tolerance;
        // (the most alike: near the pixel's point, or not behind it, the light past a silhouette never taken)
        if (apart < 2.5 * near || depth <= distance * 1.02)
        {
            float alike = cn - apart / near - 0.05 * min(plane, 20.0);
            if (alike > best)
            {
                best = alike;
                best_texel = texel;
                found = true;
            }
        }
        if (cn < 0.7 || plane > 6.0 || apart > near)
            continue;
        vec2 d = vec2(o) - f;
        float a = apart / near;
        float cn2 = cn * cn;
        lt2_read_add(r, g, texel, exp(-dot(d, d) * 0.125) * exp(-plane * plane * 0.25) * cn2 * cn2 * exp(-4.0 * a * a),
            wide);
    }
    if (wide.weight > 1.0e-6)
    {
        cls = LT2_READ_CLASS_WIDE;
        return lt2_read_normalized(wide);
    }
    Lt2ReadSum one = lt2_read_none();
    cls = LT2_READ_CLASS_NONE;
    if (found)
    {
        lt2_read_add(r, g, best_texel, 1.0, one);
        cls = LT2_READ_CLASS_BEST;
    }
    return one;
}

// Read signed sky sun-in-fog correction + volumetric spotlight beams for undrawn fog-clear pixels
// (abs(s.a) > LT2_READ_SKY_ALPHA identifies sky texels; signed rgb preserves exact froxel cancellation).
vec3 lt2_read_sky_air(Lt2Read r, ivec2 pixel)
{
    if ((r.flags & LT2_READ_AIR) == 0u)
        return vec3(0.0);
    ivec2 air_size = textureSize(lt2_read_air, 0);
    if (r.scale <= 1 && air_size.x >= r.width)
    {
        vec4 s = texelFetch(lt2_read_air, pixel, 0);
        return abs(s.a) > LT2_READ_SKY_ALPHA ? s.rgb : vec3(0.0);
    }
    vec2 screen = lt2_read_to_screen(vec2(pixel) + 0.5, r.full_corners);
    int vs = max(1, (r.width + air_size.x - 1) / air_size.x);
    ivec4 air_corners = r.scale <= 1 ? ivec4(r.corners.xy / vs, (r.corners.zw + vs - 1) / vs) : r.corners;
    vec2 at = lt2_read_from_screen(screen, air_corners) - 0.5;
    ivec2 base = ivec2(floor(at));
    vec2 f = clamp(at - vec2(base), vec2(0.0), vec2(1.0));
    vec3 air_sum = vec3(0.0);
    float w_sum = 0.0;
    for (int k = 0; k < 4; ++k)
    {
        ivec2 o = ivec2(k & 1, k >> 1);
        ivec2 tc = clamp(base + o, air_corners.xy, air_corners.zw - 1);
        vec4 s = texelFetch(lt2_read_air, tc, 0);
        if (abs(s.a) > LT2_READ_SKY_ALPHA)
        {
            vec2 d = vec2(o) - f;
            float wb = max(0.0, 1.0 - abs(d.x)) * max(0.0, 1.0 - abs(d.y));
            air_sum += wb * s.rgb;
            w_sum += wb;
        }
    }
    if (w_sum > 1.0e-5)
        return air_sum / w_sum;
    // 3x3 fallback for sky pixels straddling a sharp foreground cliff edge (never copy foreground taps).
    ivec2 center = clamp(ivec2(floor(at + 0.5)), air_corners.xy, air_corners.zw - 1);
    for (int dy = -1; dy <= 1; ++dy)
    {
        for (int dx = -1; dx <= 1; ++dx)
        {
            ivec2 tc = clamp(center + ivec2(dx, dy), air_corners.xy, air_corners.zw - 1);
            vec4 s = texelFetch(lt2_read_air, tc, 0);
            if (abs(s.a) > LT2_READ_SKY_ALPHA)
            {
                vec2 d = vec2(tc) - at;
                float wt = exp(-dot(d, d) * 0.5);
                air_sum += wt * s.rgb;
                w_sum += wt;
            }
        }
    }
    return w_sum > 1.0e-5 ? air_sum / w_sum : vec3(0.0);
}

// Read PURE positive volumetric spotlight beams over drawn skybox pixels (s.a > LT2_READ_SKY_ALPHA);
// skips negative-alpha sky-sun-only texels and all surface texels (<= 16000.0) so drawn skyboxes
// never receive sun_diff halos.
vec3 lt2_read_sky_beams(Lt2Read r, ivec2 pixel)
{
    if ((r.flags & LT2_READ_AIR) == 0u)
        return vec3(0.0);
    ivec2 air_size = textureSize(lt2_read_air, 0);
    if (r.scale <= 1 && air_size.x >= r.width)
    {
        vec4 s = texelFetch(lt2_read_air, pixel, 0);
        return s.a > LT2_READ_SKY_ALPHA ? max(s.rgb, vec3(0.0)) : vec3(0.0);
    }
    vec2 screen = lt2_read_to_screen(vec2(pixel) + 0.5, r.full_corners);
    int vs = max(1, (r.width + air_size.x - 1) / air_size.x);
    ivec4 air_corners = r.scale <= 1 ? ivec4(r.corners.xy / vs, (r.corners.zw + vs - 1) / vs) : r.corners;
    vec2 at = lt2_read_from_screen(screen, air_corners) - 0.5;
    ivec2 base = ivec2(floor(at));
    vec2 f = clamp(at - vec2(base), vec2(0.0), vec2(1.0));
    vec3 air_sum = vec3(0.0);
    float w_sum = 0.0;
    for (int k = 0; k < 4; ++k)
    {
        ivec2 o = ivec2(k & 1, k >> 1);
        ivec2 tc = clamp(base + o, air_corners.xy, air_corners.zw - 1);
        vec4 s = texelFetch(lt2_read_air, tc, 0);
        if (abs(s.a) > LT2_READ_SKY_ALPHA)
        {
            vec2 d = vec2(o) - f;
            float wb = max(0.0, 1.0 - abs(d.x)) * max(0.0, 1.0 - abs(d.y));
            if (s.a > LT2_READ_SKY_ALPHA)
                air_sum += wb * max(s.rgb, vec3(0.0));
            w_sum += wb;
        }
    }
    return w_sum > 1.0e-5 ? air_sum / w_sum : vec3(0.0);
}

void lt2_light_both(Lt2Read r, ivec2 pixel, out vec4 left, out vec4 right, out vec3 air)
{
    left = vec4(0.0, 0.0, 0.0, lt2_highlight_pack(vec3(0.0)));
    right = vec4(0.0, 0.0, 0.0, 1.0);
    air = vec3(0.0);
    if (any(lessThan(pixel, r.full_corners.xy)) || any(greaterThanEqual(pixel, r.full_corners.zw)))
        return;
    // (scale 1: the light is the output's, the texel at the pixel)
    if (r.scale <= 1)
    {
        if ((r.flags & LT2_READ_PT_INTERLEAVED) != 0u)
        {
            left = texelFetch(lt2_read_light, ivec2(pixel.x << 1, pixel.y), 0);
            right = texelFetch(lt2_read_light, ivec2((pixel.x << 1) | 1, pixel.y), 0);
        }
        else
        {
            left = texelFetch(lt2_read_light, pixel, 0);
            right = (textureSize(lt2_read_light, 0).x >= 2 * r.width) ?
                texelFetch(lt2_read_light, pixel + ivec2(r.width, 0), 0) : vec4(0.0);
        }
        if ((r.flags & LT2_READ_AIR) != 0u)
        {
            ivec2 air_size = textureSize(lt2_read_air, 0);
            if (air_size.x < r.width)
            {
                uvec4 w = texelFetch(lt2_read_full_inputs, pixel, 0);
                if ((w.y & LT2_READ_PRESENT) != 0u && (w.w & 0xFFFFu) != LT2_READ_FIRST_PERSON)
                {
                    float dist = uintBitsToFloat(w.z);
                    vec2 screen = lt2_read_to_screen(vec2(pixel) + 0.5, r.full_corners);
                    int vs = max(1, (r.width + air_size.x - 1) / air_size.x);
                    ivec4 air_corners = ivec4(r.corners.xy / vs, (r.corners.zw + vs - 1) / vs);
                    vec2 at = lt2_read_from_screen(screen, air_corners) - 0.5;
                    ivec2 base = ivec2(floor(at));
                    vec2 f = clamp(at - vec2(base), vec2(0.0), vec2(1.0));
                    vec3 air_sum = vec3(0.0);
                    float w_sum = 0.0;
                    for (int k = 0; k < 4; ++k)
                    {
                        ivec2 o = ivec2(k & 1, k >> 1);
                        ivec2 tc = clamp(base + o, air_corners.xy, air_corners.zw - 1);
                        vec4 sample_air = texelFetch(lt2_read_air, tc, 0);
                        if (sample_air.a == 0.0 || abs(sample_air.a) > LT2_READ_SKY_ALPHA)
                            continue;
                        float tap_dist = sample_air.a;
                        float apart = abs(tap_dist - dist) / (0.05 * dist + 1.0e-4);
                        vec2 d = vec2(o) - f;
                        float wb = max(0.0, 1.0 - abs(d.x)) * max(0.0, 1.0 - abs(d.y)) * exp(-apart * apart);
                        air_sum += wb * sample_air.rgb;
                        w_sum += wb;
                    }
                    if (w_sum > 1.0e-4)
                    {
                        air = air_sum / w_sum;
                    }
                    else
                    {
                        // Silhouette fallback: search 3x3 half-res neighborhood with depth weighting,
                        // and attenuate smoothly if all taps lie far behind a foreground cliff
                        // (tap_dist > dist * 1.8) instead of leaking bright canyon fog onto dark rock.
                        ivec2 center = clamp(ivec2(floor(at + 0.5)), air_corners.xy, air_corners.zw - 1);
                        vec3 sum3 = vec3(0.0), best3_air = vec3(0.0);
                        float w3 = 0.0, best3_apart = 1.0e30, best3_dist = 1.0e6;
                        for (int dy = -1; dy <= 1; ++dy)
                        {
                            for (int dx = -1; dx <= 1; ++dx)
                            {
                                ivec2 tc = clamp(center + ivec2(dx, dy), air_corners.xy, air_corners.zw - 1);
                                vec4 s = texelFetch(lt2_read_air, tc, 0);
                                if (s.a == 0.0 || abs(s.a) > LT2_READ_SKY_ALPHA)
                                    continue;
                                float td = s.a;
                                float apart = abs(td - dist) / (0.10 * dist + 1.0e-4);
                                vec2 d = vec2(tc) - at;
                                float wt = exp(-dot(d, d) * 0.5) * exp(-apart * apart);
                                sum3 += wt * s.rgb;
                                w3 += wt;
                                if (apart < best3_apart)
                                {
                                    best3_apart = apart;
                                    best3_air = s.rgb;
                                    best3_dist = td;
                                }
                            }
                        }
                        if (w3 > 1.0e-4)
                            air = sum3 / w3;
                        else if (best3_apart < 1.0e20)
                        {
                            float ratio = best3_dist / max(dist, 1.0e-4);
                            float keep = (ratio > 1.0) ? (1.0 - smoothstep(1.15, 1.8, ratio)) :
                                smoothstep(0.35, 0.90, ratio);
                            air = best3_air * keep;
                        }
                    }
                }
            }
            else
            {
                vec4 s = texelFetch(lt2_read_air, pixel, 0);
                air = abs(s.a) > LT2_READ_SKY_ALPHA ? vec3(0.0) : s.rgb;
            }
        }
        return;
    }
    uvec4 words = texelFetch(lt2_read_full_inputs, pixel, 0);
    if ((words.y & LT2_READ_PRESENT) == 0u)
    {
        left = vec4(0.0, 0.0, 0.0, 1.0);
        // (the view "upsample": a pixel the compose draws that the pre-pass did not, orange)
        if (r.view == LT2_READ_VIEW_UPSAMPLE)
            left = vec4(3.0, 1.0, 0.0, lt2_highlight_pack(vec3(0.0)));
        return;
    }
    Lt2ReadPixel g;
    g.owner = words.w;
    vec2 screen = lt2_read_to_screen(vec2(pixel) + 0.5, r.full_corners);
    float distance = uintBitsToFloat(words.z);
    g.tolerance = 0.01 * distance + 1.0e-4;
    g.distance = distance;
    g.n = lt2_read_unfold(unpackSnorm2x16(words.x));
    uvec4 guides = texelFetch(lt2_read_full_guides, pixel, 0);
    g.s = lt2_read_shaded(guides.x, g.n);
    g.material = guides.z;
    g.p = lt2_read_ray(r, screen, g.owner) * distance;
    vec4 mirror = (r.flags & LT2_READ_MIRRORS) != 0u ? texelFetch(lt2_read_mirrors, pixel, 0) : vec4(0.0);
    g.mirror = mirror.a > 0.0;
    vec2 at = lt2_read_from_screen(screen, r.corners) - 0.5;
    ivec2 base = ivec2(floor(at));
    vec2 f = at - vec2(base);
    Lt2ReadSum a = lt2_read_tent(r, g, base, f);
    int cls = LT2_READ_CLASS_TENT;
    if (a.weight > 1.0e-3)
        a = lt2_read_normalized(a);
    else
        a = lt2_read_fallback(r, g, base, f, distance, cls);
    // (a mirror's reflection at the output's resolution in the lighting's place, both at the preview's factor: the
    // right half holds the lighting's reflection times it, lt2_final's)
    if (g.mirror)
        a.right = max(a.right - r.preview * a.reflection, vec3(0.0)) + r.preview * mirror.rgb;
    // (the suns at the output's resolution, where on: their light at this pixel, not upsampled)
    if ((r.flags & LT2_READ_SUNS) != 0u)
        a.left += texelFetch(lt2_read_suns, pixel, 0).rgb;
    left = vec4(a.left, lt2_highlight_pack(max(a.highlight, vec3(0.0))));
    right = vec4(a.right, 1.0);
    air = a.air_weight > 1.0e-6 ? a.air / a.air_weight : a.air_nearest;
    // (the view "upsample": each pixel tinted by how its light was found; the tent's as it is, red where black)
    if (r.view == LT2_READ_VIEW_UPSAMPLE)
    {
        vec3 tint = cls == LT2_READ_CLASS_GAUSSIAN ? vec3(2.0, 2.0, 0.0) : cls == LT2_READ_CLASS_WIDE ?
            vec3(0.0, 2.0, 2.0) : cls == LT2_READ_CLASS_BEST ? vec3(0.0, 0.3, 3.0) : cls == LT2_READ_CLASS_NONE ?
            vec3(3.0, 0.0, 3.0) : lt2_read_luminance(a.left) + lt2_read_luminance(a.right) < 1.0e-4 ?
            vec3(3.0, 0.0, 0.0) : vec3(-1.0);
        if (tint.x >= 0.0)
        {
            left = vec4(tint, lt2_highlight_pack(vec3(0.0)));
            right = vec4(0.0, 0.0, 0.0, 1.0);
        }
    }
}

vec4 lt2_light_at(ivec2 pixel, bool reflection_half)
{
    vec4 left, right;
    vec3 air;
    lt2_light_both(lt2_read_parameters(), pixel, left, right, air);
    return reflection_half ? right : left;
}

#endif
