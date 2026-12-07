// LT2_REFLECT.GLSL
//
// lt2, lane H (xgpu_vulkan_lt2.h, docs/lt2.md): the reflections' shared parts. Included after lt2_common.glsl by the
// lane's kernels (lt2_reflect_select.comp, lt2_reflect_trace.comp, lt2_reflect_glass.comp); no other lane reads it.
//
// The lane's row of the uniforms (pass.lane[LT2_LANE_REFLECT], xgpu_vulkan_lt2_reflect.c's):
//   x  the selection's threshold: the least luminance of the specular albedo traced (float bits)
//   y  the list's capacity (entries)
//   z  LT2_REFLECT_* flags
//   w  HALO_LT2_REFLECT_DEBUG's view (checking; 0 none): LT2_REFLECT_DEBUG_*, each colour over the pixel's specular
//      albedo's luminance, so that the compose's product with it shows the colour itself
// The lane's buffer (LT2_BUFFER_OWN_REFLECT): words 0 to 2 the trace's indirect dispatch (x the groups, y and z 1),
// word 3 the list's count; words 4 to 7 the same of the mirrors' list (LT2_REFLECT_MIRROR_HEADER: the pixels at the
// output's resolution whose lobe is narrower than the lighting's pixel, xgpu_vulkan_lt2_reflect.c's mirrors); words 8
// to 15 the mirrors' two tile lists' (LT2_REFLECT_TILE_HEADERS); from word LT2_REFLECT_LIST the list (its capacity the
// lane row's y), then the mirrors' list (a pixel a word, x | y << 16), the two tile lists (a tile a word) and the
// tiles' stamps.
// Its own image slots: LT2_REFLECT_GLASS_LAYER (forward glass's layer, xgpu_spirv.c's glass layer words) and
// LT2_REFLECT_GLASS_LIGHT (the glass's reflection, RGBA16F: rgb the radiance, a the share that met the scene or sky; an
// anchored glass's (own.block.z): a 0.5 plus half that share, 0 no glass) and LT2_REFLECT_GLASS_RATIO (an anchored
// glass's reflection, RGBA16F: rgb its ratio to classic's cube texel, a 2; 0 no glass: lt2_reflect_glass_anchor.comp).
// The reflect image (LT2_IMAGE_REFLECT): rgb the reflected radiance, a 0 not traced, else 1 plus the narrow suns'
// highlight at the pixel per unit of the specular pass's albedo, its luminance (lt2_final takes it times the suns' hue,
// lt2_reflect_sun_hue, to the light's left half's alpha: lt/lt2_highlight.glsl).
//
// A reflection's ray and the light its hit sends back, with no history, cache or second bounce:
// - its hit's material: lt/material.glsl's evaluation (an environment or a model shader, at the ray cone's
//   footprint), else the hit table's approximate reading (lt/indirect.glsl's hit_material_approximate, copied);
// - its light: the still light on the structure (the BSP's lightmap there times its incident shading, as lane C's
//   anchored still light: every still light, the suns' direct with it; the bake's where it has none, with no ray),
//   the probes' on an object (lt2_probe_at; the structure's too where the bake holds none of it) with the suns'
//   direct light by one shadow ray each, its emission and glow, and the changing lights lane D
//   lists there (at most 6, a shadow ray each: lt2_changing_at);
// - a ray that meets nothing: the sky map's radiance along it (lt/sky.glsl's, read from LT2_IMAGE_SKY).
// The transparent surfaces the ray passes tint what it brings back (lt/e1.frag's candidate_through), and the frame's
// effects in front of it (lane I's lt2_effects_along) are composed over it.

#ifndef LT2_REFLECT_GLSL
#define LT2_REFLECT_GLSL

#define LT2_REFLECT_LIST 16u
#define LT2_REFLECT_MIRROR_HEADER 4u
// (the mirrors' tiles, 8 x 8 output pixels each, where the lighting's selection found a shining texel within one
// texel: two lists in turn, this frame's and the last's (its tiles' mirrors cleared before this frame's are chosen),
// their headers at words 8 and 12 as the others'; their places and the tiles' stamps given by the kernels' own)
#define LT2_REFLECT_TILE_HEADERS 8u
#define LT2_REFLECT_TILE 8
// (the mirrors' reflection at the output's resolution, RGBA16F: rgb as the reflect image's, a 1 where traced)
#define LT2_REFLECT_FULL_MIRRORS (LT2_IMAGE_OWN_REFLECT + 3)
// (the upsample's reads of the reflections, lt2_reflect_mirror_at and lt2_reflect_low: lt2_reflect_mirror.glsl)
#include "lt2_reflect_mirror.glsl"
// (the anchor's, at the lighting's resolution, lt2_reflect_pixel.glsl: the traced image, RGBA32F, rgb an anchored
// pixel's traced radiance, a its material plus 1 (0 not anchored: the selection clears it); the surface's mean,
// RGBA16F, rgb the mean traced radiance of its material's pixels about it, a 1 where known)
#define LT2_REFLECT_TRACED (LT2_IMAGE_OWN_REFLECT + 4)
#define LT2_REFLECT_AROUND (LT2_IMAGE_OWN_REFLECT + 5)
#define LT2_REFLECT_GLASS_LAYER (LT2_IMAGE_OWN_REFLECT + 1)
#define LT2_REFLECT_GLASS_LIGHT (LT2_IMAGE_OWN_REFLECT + 2)
#define LT2_REFLECT_GLASS_RATIO (LT2_IMAGE_OWN_REFLECT + 6)
// the lane row's flags: the suns' direct light at a hit (one shadow ray a sun), the suns' shine at the pixel
#define LT2_REFLECT_SUN_AT_HIT 1u
#define LT2_REFLECT_SHINE 2u
// the changing lights at a hit (lane D's list there, the first LT2_REFLECT_LIGHTS_MOST that light it), and a shadow
// ray for the first LT2_REFLECT_LIGHTS_SHADOWED of them (the strongest: lane D's list is strongest first), the rest
// unshadowed (a shadow ray each measured 0.15 ms more at b30's 1814 p50, past the lane's budget)
#define LT2_REFLECT_LIGHTS 4u
#define LT2_REFLECT_LIGHT_SHADOWS 8u
#define LT2_REFLECT_LIGHTS_MOST 6
#define LT2_REFLECT_LIGHTS_SHADOWED 1
// each pixel's reflection anchored to classic's cube term there (lt2_reflect_pixel.glsl; HALO_LT2_REFLECT_ANCHOR=0 off)
#define LT2_REFLECT_ANCHOR 16u
// the debug views: the selection (green chosen; red a specular lobe below the threshold; blue a specular albedo but no
// lobe in the guides), the reflection as traced before the compose's product, the hits' kinds (green the structure lit
// by the bake, red the structure not, cyan an object lit by the probes, magenta an object not, blue the sky, yellow a
// miss with a black sky, white a hit with no attributes)
#define LT2_REFLECT_DEBUG_SELECT 1u
#define LT2_REFLECT_DEBUG_RAW 2u
#define LT2_REFLECT_DEBUG_HITS 3u
// (and the hit's distance, a grey of t / 32 (red past 32 units); its light E / pi; its albedo)
#define LT2_REFLECT_DEBUG_DISTANCE 4u
#define LT2_REFLECT_DEBUG_LIGHT 5u
#define LT2_REFLECT_DEBUG_ALBEDO 6u
// (the specular albedo's luminance times 10, grey, at every pixel)
#define LT2_REFLECT_DEBUG_SPECULAR 7u
// (the material's reflection scale, a heat map: lt2_reflect_scale.glsl; dark blue below 1, blue 1, then green, yellow,
// red at 64 and past it)
#define LT2_REFLECT_DEBUG_SCALE 8u
// (lt2_shine_albedo_ratio's luminance at every pixel, the same heat map; magenta where the material has a specular
// pass but no reflection, LT2_SHINE_NO_REFLECTION)
#define LT2_REFLECT_DEBUG_SHINE 9u
// (how the reflection's scale was found: green an object's model material found by the vis (its cube map's mean
// over the light about it), red an object the vis missed or the first-person weapon (the level's typical cube map's),
// grey the structure's measured scale, yellow a structure pixel the vis missed (the level's), blue the material
// table's; the effective lift is view 8's)
#define LT2_REFLECT_DEBUG_SCALE_KIND 10u
// (the reflection as everywhere (the reflect image's rgb, which lt2_final takes), but before its material's reflection
// scale: the traced radiance, lt2's estimate of a physical mirror's, for tools/lt2_reference.py's comparison against
// the reference's mirror ray, which has no scale)
#define LT2_REFLECT_DEBUG_UNSCALED 11u
// (the anchor's terms: classic's cube term at the pixel, per unit of the albedo (what classic showed there); and the
// traced reflection's ratio to the light the surface receives (the content the anchor keeps), grey 1 at 0.5, a heat
// map's colours past it: lt2_reflect_pixel.glsl)
#define LT2_REFLECT_DEBUG_CLASSIC 12u
#define LT2_REFLECT_DEBUG_CONTENT 13u
// (the debug views': the kind lt2_reflect_ray met, its distance, light and albedo)
vec3 lt2_reflect_kind = vec3(0.0), lt2_reflect_seen[3] = vec3[3](vec3(0.0), vec3(0.0), vec3(0.0));

// a scale as a heat colour (LT2_REFLECT_DEBUG_SCALE)
vec3 lt2_reflect_heat(float s)
{
    if (s < 1.0)
        return vec3(0.0, 0.0, 0.25 + 0.5 * clamp(s, 0.0, 1.0));
    float t = clamp(log2(s) / 6.0, 0.0, 1.0);
    return t < 0.5 ? mix(vec3(0.0, 0.0, 1.0), vec3(0.0, 1.0, 0.0), t * 2.0) :
        mix(vec3(1.0, 1.0, 0.0), vec3(1.0, 0.0, 0.0), t * 2.0 - 1.0);
}

// a debug colour as the compose shows it through the specular albedo
vec4 lt2_reflect_debug(vec3 colour, vec3 specular)
{
    return vec4(colour / max(dot(specular, vec3(0.2126, 0.7152, 0.0722)), 1.0e-3), 1.0);
}

// (lt/e1.frag's and lt/indirect.glsl's instance masks: xgpu_stream.h's XGPU_WORLD_AO_INSTANCE_* as the instances'
// masks) a reflection's rays from the world's pixels meet everything but the first-person weapon (the viewer's own
// body too: a mirror shows the player); from the weapon's pixels, which start inside that body, not the body
#define LT2_MASK_REFLECTIONS 0x1Bu
#define LT2_MASK_AO 0x13u
// (the suns' shadow rays: the structure, the objects, the viewer's body; not a shadowless object: RT_MASK_SUN)
#define LT2_MASK_SUN 0x0Bu
// how far a reflection's ray and a sun's shadow ray go (world units): past any BSP, so one ray decides a hit or the
// sky (lt/e1.frag's SUN_REACH)
#define LT2_REFLECT_REACH 4096.0
// the suns whose shine the pixel takes: narrower than this (radians, the disk's angular diameter: lt/indirect.glsl's
// SUN_SPEC_WIDEST), and the suns a hit takes along their axis alone: no wider than a half turn (lt/e1.frag's
// DOME_DIAMETER, the sky's dome, which the bake's bounce and the sky map hold)
#define LT2_SUN_SHINE_WIDEST LT2_SUN_SHINE_NARROWEST_SPLIT
#define LT2_SUN_WIDEST 3.2
#define LT2_SUNS_MOST LT2_SUN_SHINE_SUNS

#include "lt2_still.glsl"
#include "lt2_movers.glsl"
#include "lt2_lights.glsl"
// (the sky map's layout and its octahedral square; its texels read here from the slot, not its own binding)
#include "sky.glsl"
#include "lt2_effects.glsl"

float lt2_luminance(vec3 c)
{
    return dot(c, vec3(0.2126, 0.7152, 0.0722));
}

// ---------- what lt/material.glsl asks its includer for (lt/e1.frag's, copied)

vec3 unfold(vec2 e)
{
    return lt2_unfold(e);
}

// a ray cone's footprint on a triangle (lt/e1.frag's cone_footprint)
void cone_footprint(vec3 d, float wide, vec3 e1, vec3 e2, vec2 uv[3], out vec2 dx, out vec2 dy)
{
    dx = dy = vec2(0.0);
    vec3 plane = cross(e1, e2);
    float area = dot(plane, plane), facing = dot(d, plane);
    if (area < 1.0e-24 || abs(facing) < 1.0e-20)
        return;
    float s = d.z >= 0.0 ? 1.0 : -1.0, a = -1.0 / (s + d.z), c = d.x * d.y * a;
    vec3 across[2] = vec3[2](vec3(1.0 + s * d.x * d.x * a, s * c, -s * d.x), vec3(c, s + d.y * d.y * a, -d.y));
    vec2 duv[2];
    for (int k = 0; k < 2; k++)
    {
        vec3 v = across[k] * wide;
        v -= d * (dot(v, plane) / facing);
        float wy = dot(cross(v, e2), plane) / area, wz = dot(cross(e1, v), plane) / area;
        duv[k] = wy * (uv[1] - uv[0]) + wz * (uv[2] - uv[0]);
    }
    dx = duv[0];
    dy = duv[1];
}

#include "material.glsl"
#include "lt2_reflect_scale.glsl"
// (lane I's material table: a shader's curated roughness and reflection scale over the derived ones)
#include "lt2_material.glsl"

// ---------- the changing lights' highlight's albedo (the frame lane's: lt2_final.comp, LT2_IMAGE_SHINE)
//
// Classic's dynamic-light specular pass (rasterizer_xbox_environment.c's _rasterizer_environment_specular_light_draw:
// drawn for an environment shader whose specular brightness is above 0, blended by the framebuffer's alpha, the mask
// M) weighs a light's highlight by its constants: stage 2's alpha the light's brightness (the global
// specular_light_brightness, set per light at _rasterizer_environment_specular_light_begin to
// real_rgb_color_brightness(&light->color): the light's own, not the level's, so it belongs with the light's light,
// lane F's, and is no term here) times the shader's specular brightness B_spec (eval word 24); stage 3's rgb the
// specular colours, perpendicular c0 and parallel c1 (words 26 and 27), lerped by the view as the reflection's tint;
// combiner 4's output doubled where the shader's specular is "overbright" (XGPU_WORLD_RT_EVAL_BIT_SPECULAR_OVERBRIGHT);
// the bump map's colour where it is the specular mask, as the reflection's. So its albedo, as the compose's is the
// reflection pass's (T_refl B_refl M)^2.2 (lt/material.glsl), is (S_spec B_spec o M)^2.2, and the ratio the right half
// takes the highlight by is ((S_spec B_spec o) / (T_refl B_refl))^2.2, the mask and the bump's colour cancelling.
// shader_model has no dynamic-light specular pass (rasterizer_xbox_models.c: the lights are its vertex light, the cube
// its reflection; an environment shader drawn on a model, its reflection's constants alone): 0.
#define LT2_EVAL_SPECULAR_OVERBRIGHT (1u << 16)
#define LT2_EVAL_DYNAMIC_MIRROR (1u << 21)
// (lt2_shine_albedo_ratio's flag: a specular pass and no reflection, the compose's albedo 0 there)
#define LT2_SHINE_NO_REFLECTION vec3(-1.0)

// the ratio at a pixel of the vis v (the eye's surface), n its shaded normal (unit), view the camera's forward axis
// (unit: the material pass's view_axis; the specular pass's f = dot(n, -view)^4, the reflection's squared as
// lt/material.glsl takes it): per channel
// ((S_spec B_spec o) / (T_refl B_refl))^2.2; 0 where the material has no specular pass (or none is known: no surface,
// not evaluated, a model); LT2_SHINE_NO_REFLECTION (every channel -1) where it has one but no reflection to scale
vec3 lt2_shine_albedo_ratio(Lt2Vis v, vec3 n, vec3 view)
{
    if (v.kind == LT2_VIS_KIND_NONE)
        return vec3(0.0);
    uint material = lt2_scale_material(v.mesh, v.triangle);
    if (material >= LT2_SCALE_MATERIALS)
        return vec3(0.0);
    uint at = LT2_EVAL_WORDS(material), bits = table.words[at + 1u];
    float brightness = uintBitsToFloat(table.words[at + 24u]);
    if ((bits & 15u) != LT2_EVAL_CLASS_ENVIRONMENT || !(brightness > 0.0))
        return vec3(0.0);
    // (the view's lerp, the combiners' registers clamped: lt/material.glsl's)
    float f = clamp(dot(n, -view), 0.0, 1.0);
    f = f * f;
    f = f * f;
    vec3 s = clamp(mix(lt2_scale_color(table.words[at + 27u]), lt2_scale_color(table.words[at + 26u]), f), 0.0, 1.0);
    vec3 specular = clamp(s * clamp(brightness, 0.0, 1.0), 0.0, 1.0) *
        ((bits & LT2_EVAL_SPECULAR_OVERBRIGHT) != 0u ? 2.0 : 1.0);
    if ((bits & (LT2_EVAL_REFLECTION | LT2_EVAL_DYNAMIC_MIRROR)) == 0u)
        return LT2_SHINE_NO_REFLECTION;
    uint perpendicular = table.words[at + 22u], parallel = table.words[at + 23u];
    float f_reflection = clamp(dot(n, -view), 0.0, 1.0);
    f_reflection *= f_reflection;
    vec4 tint = clamp(mix(vec4(lt2_scale_color(parallel), float(parallel >> 24) / 255.0),
        vec4(lt2_scale_color(perpendicular), float(perpendicular >> 24) / 255.0), f_reflection), 0.0, 1.0);
    vec3 reflection = clamp(tint.rgb * tint.a, 0.0, 1.0);
    if (max(reflection.r, max(reflection.g, reflection.b)) < 1.0 / 255.0)
        return LT2_SHINE_NO_REFLECTION;
    // (a channel the reflection's albedo leaves at 0 cannot carry the highlight: 0 there)
    return mix(vec3(0.0), pow(specular / max(reflection, vec3(1.0 / 255.0)), vec3(2.2)),
        greaterThanEqual(reflection, vec3(1.0 / 255.0)));
}

// ---------- the pixel's cone and the rays' start (lt/e1.frag's pixel_angle, pixel_wide, ray_lift)

// the angle a pixel spans at the view's middle, the view's width in pixels given
float lt2_pixel_angle(float width)
{
    return 2.0 * length(pass.camera[2].xyz) /
        (length(camera_axis(pass.camera[1].xyz, pass.camera[2].xyz, pass.camera[3].xyz)) * max(width, 1.0));
}

// how far a ray starts off a surface's point p (its pixel's footprint there wide): 1.5 footprints over a floor
float lt2_ray_lift(float wide)
{
    return 0.004 + 1.5 * wide;
}

// ---------- the walk's candidates (lt/e1.frag's candidate_material, candidate_texel, candidate_taken, copied)

#define LT2_MATERIAL_TRANSPARENT 4u
#define LT2_TRANSMISSION_ALPHA 2u
// (a shape's: a breakable pane's flying shard, Halo's sprite of it its map: clear where its alpha is at most the
// cutoff, else the colour alone; world_rt.h's WORLD_RT_TRANSMISSION_SHAPE)
#define LT2_TRANSMISSION_SHAPE 3u
#define LT2_TRANSMISSION_MODE_SHIFT 24
#define LT2_TRANSMISSION_SCALE 127.0

uint lt2_candidate_material(rayQueryEXT q)
{
    uint mesh = uint(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(q, false)) & (HIT_MESHES - 1u);
    uint record = mesh << 2;
    uint primitive = uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, false)) + table.words[record + 3u];
    uint material_word = table.words[table.words[record + 2u] + (primitive >> 1)];
    return HIT_MATERIALS + (((material_word >> ((primitive & 1u) << 4)) & 0xFFFFu) << 4);
}

vec4 lt2_candidate_texel(rayQueryEXT q, vec3 d, vec2 cone, uint at)
{
    uint mesh = uint(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(q, false)) & (HIT_MESHES - 1u);
    uint record = mesh << 2;
    uint primitive = uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, false)) + table.words[record + 3u];
    uint corners = table.words[record] + primitive * 3u, attributes = table.words[record + 1u];
    uint positions = table.words[record + 2u] + ((attributes - table.words[record]) / 3u + 1u) / 2u;
    mat4x3 to_world = rayQueryGetIntersectionObjectToWorldEXT(q, false);
    vec2 uv[3];
    vec3 position[3];
    for (int corner = 0; corner < 3; corner++)
    {
        uint index = table.words[corners + uint(corner)], first = attributes + index * 6u, where = positions + index * 3u;
        uv[corner] = vec2(uintBitsToFloat(table.words[first]), uintBitsToFloat(table.words[first + 1u]));
        position[corner] = to_world * vec4(uintBitsToFloat(table.words[where]), uintBitsToFloat(table.words[where + 1u]),
            uintBitsToFloat(table.words[where + 2u]), 1.0);
    }
    vec2 scale = vec2(uintBitsToFloat(table.words[at + 5u]), uintBitsToFloat(table.words[at + 6u]));
    vec2 b = rayQueryGetIntersectionBarycentricsEXT(q, false);
    vec2 st = (uv[0] + (uv[1] - uv[0]) * b.x + (uv[2] - uv[0]) * b.y) * scale;
    vec2 dx, dy;
    cone_footprint(d, cone.x + cone.y * rayQueryGetIntersectionTEXT(q, false), position[1] - position[0],
        position[2] - position[0], uv, dx, dy);
    uint slot = min(table.words[at + 4u], HIT_TEXTURES - 1u);
    return textureGrad(hit_textures[nonuniformEXT(slot)], st, dx * scale, dy * scale);
}

// whether a candidate is taken (an opaque one, an alpha-tested one its alpha map passes; never a transparent one),
// and where not, the light it lets through (tint false: not read). The reflection's own ray (tint) is a picture: an
// alpha-tested map read at its cone's footprint, as the raster draws it at that size. The walks without tint are a
// light's visibility (lt2_clear, lt2_clear_skipping): read at the map's finest level where the ray meets it, as
// lt/lt2_bake.glsl's lt2_bake_candidate says why
// (cut: a shape's candidate (LT2_TRANSMISSION_SHAPE) its map clear there, so no surface at all: lt2_glass.comp's)
bool lt2_candidate_taken(rayQueryEXT q, vec3 d, vec2 cone, bool tint, out vec3 through, out bool cut)
{
    through = vec3(1.0);
    cut = false;
    if (rayQueryGetIntersectionGeometryIndexEXT(q, false) != 1)
        return true;
    uint at = lt2_candidate_material(q);
    bool transparent = (table.words[at + 2u] & LT2_MATERIAL_TRANSPARENT) != 0u;
    if (transparent && !tint)
        return false;
    vec4 texel = !transparent || table.words[at + 4u] != 0u ? lt2_candidate_texel(q, d, tint ? cone : vec2(0.0), at) :
        vec4(1.0);
    if (!transparent)
        return texel.a > uintBitsToFloat(table.words[at + 3u]);
    uint word = table.words[at + 15u], mode = word >> LT2_TRANSMISSION_MODE_SHIFT;
    if (mode == LT2_TRANSMISSION_SHAPE && !(texel.a > uintBitsToFloat(table.words[at + 3u])))
    {
        cut = true;
        return false;
    }
    vec3 let_through = mode == LT2_TRANSMISSION_ALPHA ? vec3(1.0 - texel.a) :
        unpackUnorm4x8(word).rgb * (255.0 / LT2_TRANSMISSION_SCALE) * (mode == LT2_TRANSMISSION_SHAPE ? vec3(1.0) :
        texel.rgb);
    through = pow(max(let_through, vec3(0.0)), vec3(2.2));
    return false;
}

bool lt2_candidate_taken(rayQueryEXT q, vec3 d, vec2 cone, bool tint, out vec3 through)
{
    bool cut;
    return lt2_candidate_taken(q, d, cone, tint, through, cut);
}

// whether the segment from origin along d (unit) for t_max is clear of what mask takes (the suns' shadow rays: the
// first surface taken ends it; the transparent ones block nothing)
bool lt2_clear(vec3 origin, vec3 d, float t_max, uint mask, vec2 cone)
{
    rayQueryEXT q;
    vec3 through;
    LT2_RAY_WALK(q, rayQueryInitializeEXT(q, scene, gl_RayFlagsTerminateOnFirstHitEXT, mask, origin, 0.0, d, t_max))
    {
        if (lt2_candidate_taken(q, d, cone, false, through))
            rayQueryConfirmIntersectionEXT(q);
    }
    return rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT;
}

// whether the segment from origin along d (unit) for t_max is clear, leaving out up to three instances (their custom
// indices; 0 none: the structure is never left out): the light's owner and carrier, the hit's own object. As lane
// F's lt2_through: the hardware's opaque path first, walked again with every triangle a candidate
// (gl_RayFlagsNoOpaqueEXT) only where it ended on a left-out instance's opaque triangle
bool lt2_clear_skipping(vec3 origin, vec3 d, float t_max, uint mask, vec2 cone, uvec3 skip)
{
    bool skipping = any(notEqual(skip, uvec3(0u)));
    rayQueryEXT q;
    vec3 through;
    for (uint walk = 0u; walk < 2u; walk++)
    {
        LT2_RAY_WALK(q, rayQueryInitializeEXT(q, scene, gl_RayFlagsTerminateOnFirstHitEXT |
            (walk == 1u ? gl_RayFlagsNoOpaqueEXT : 0u), mask, origin, 0.0, d, t_max))
        {
            uint candidate = uint(rayQueryGetIntersectionInstanceCustomIndexEXT(q, false));
            if (candidate != 0u && (candidate == skip.x || candidate == skip.y || candidate == skip.z))
                continue;
            if (lt2_candidate_taken(q, d, cone, false, through))
                rayQueryConfirmIntersectionEXT(q);
        }
        if (rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT)
            return true;
        uint hit = uint(rayQueryGetIntersectionInstanceCustomIndexEXT(q, true));
        if (walk == 1u || !skipping || hit == 0u || (hit != skip.x && hit != skip.y && hit != skip.z))
            return false;
    }
    return false;
}

// the changing lights' light at a hit (point p, geometric normal n and shaded normal toward the ray's origin, its
// instance owner: the scene's custom index, 0 the structure), E / pi: the lights lane D lists at p (strongest first),
// the first LT2_REFLECT_LIGHTS_MOST that light it (as lane F's cap), each unshadowed (lt2_light_unshadowed, its gel
// in) at its emitter's middle, and where shadows is set, the first LT2_REFLECT_LIGHTS_SHADOWED a shadow ray to it (its
// owner and carrier left out; the hit's own object shadows it, as lane F's); a light's unlit instance gets none of it
vec3 lt2_changing_at(vec3 p, vec3 n, vec3 shaded, uint owner, float wide, bool shadows)
{
    vec3 e = vec3(0.0);
    uvec2 range = lt2_lights_at(p);
    int taken = 0;
    vec3 origin = p + n * lt2_ray_lift(wide);
    for (uint i = range.x; i < range.x + range.y && taken < LT2_REFLECT_LIGHTS_MOST; i++)
    {
        uint row = lt2_light_row(i);
        Lt2Light l = lt2_light_record(row);
        Lt2LightMore m = lt2_light_more(row);
        if (int(l.axis.w + 0.5) == LT2_LIGHT_SUN || (m.unlit != 0u && m.unlit == owner))
            continue;
        vec3 q = lt2_light_point(l, m, lt2_light_centre(l, m, false), p, vec2(0.5));
        vec3 light = lt2_light_unshadowed(l, m, q, p, n, shaded);
        if (!(lt2_luminance(light) > 0.0))
            continue;
        taken++;
        if (shadows && taken <= LT2_REFLECT_LIGHTS_SHADOWED)
        {
            vec3 to = q - origin;
            float d = length(to), t_max = d - max(l.extent.x, 0.0);
            if (t_max > 0.0 && !lt2_clear_skipping(origin, to / d, t_max, LT2_MASK_SUN, vec2(wide, 0.0),
                uvec3(m.owner, m.carrier, 0u)))
                continue;
        }
        e += light;
    }
    return e;
}

// ---------- the sky map (lt/sky.glsl's sky_radiance, from its slot)

vec3 lt2_sky_radiance(vec3 d)
{
    if (textureSize(lt2_float[LT2_IMAGE_SKY], 0).x != 2 * SKY_SIZE)
        return vec3(0.0);
    vec2 q = sky_square(normalize(d)) * float(SKY_SIZE) - 0.5;
    ivec2 i = ivec2(floor(q));
    vec2 f = q - vec2(i);
    ivec2 top = ivec2(SKY_SIZE - 1);
    vec3 a = texelFetch(lt2_float[LT2_IMAGE_SKY], clamp(i, ivec2(0), top), 0).rgb;
    vec3 b = texelFetch(lt2_float[LT2_IMAGE_SKY], clamp(i + ivec2(1, 0), ivec2(0), top), 0).rgb;
    vec3 c = texelFetch(lt2_float[LT2_IMAGE_SKY], clamp(i + ivec2(0, 1), ivec2(0), top), 0).rgb;
    vec3 e = texelFetch(lt2_float[LT2_IMAGE_SKY], clamp(i + ivec2(1, 1), ivec2(0), top), 0).rgb;
    return max(mix(mix(a, b, f.x), mix(c, e, f.x), f.y), vec3(0.0));
}

// the sky along d as a GGX lobe of alpha about it sees it, with no ray more and no noise (a rough reflection's miss):
// the lobe's reflected directions as a von Mises-Fisher lobe (GGX's normals about alpha^2 / 2 a slope's variance,
// their reflection twice as wide: sharpness kappa = 1 / (2 alpha^2)), whose band l attenuates the sky's harmonics by
// exp(-l (l + 1) / (2 kappa)) (the sky map's second-order harmonics of its radiance: lt/sky.glsl's sky_irradiance
// reads the same, convolved with the cosine instead); what is past the second order, the sky's sharp detail, kept by
// the third band's attenuation, exp(-12 alpha^2): a mirror's sky is the map's own, a wide lobe's its harmonics'
vec3 lt2_sky_lobe(vec3 d, float alpha)
{
    vec3 sharp = lt2_sky_radiance(d);
    if (alpha <= 1.0e-2 || textureSize(lt2_float[LT2_IMAGE_SKY], 0).x != 2 * SKY_SIZE)
        return sharp;
    float a2 = alpha * alpha;
    vec3 smooth_sky = vec3(0.0);
    vec3 u = normalize(d);
    for (int i = 0; i < 9; i++)
    {
        float band = i == 0 ? 0.0 : i < 4 ? 2.0 : 6.0;
        smooth_sky += exp(-band * a2) * texelFetch(lt2_float[LT2_IMAGE_SKY], ivec2(SKY_SIZE + i, SKY_SH_ROW), 0).rgb *
            sky_sh_basis(i, u);
    }
    float kept = exp(-12.0 * a2);
    return max(mix(max(smooth_sky, vec3(0.0)), sharp, kept), vec3(0.0));
}

// the reflection's lobe for the miss's sky (lt2_reflect_ray_behind's): set by the trace before its ray, 0 a mirror
float lt2_reflect_alpha = 0.0;

// ---------- the hit's material where the material table has no evaluation (lt/indirect.glsl's
// hit_material_approximate, copied: the base map at a fixed level, an environment's detail map's biased multiply, a
// model's self-illumination by its multipurpose map, lit live)

#define LT2_KIND_ENVIRONMENT 3u
#define LT2_KIND_MODEL 4u
#define LT2_HIT_LEVEL 1.0

vec3 lt2_hit_texel(uint slot, vec2 st)
{
    return textureLod(hit_textures[nonuniformEXT(min(slot, HIT_TEXTURES - 1u))], st, LT2_HIT_LEVEL).rgb;
}

void lt2_material_approximate(uint at, vec2 st, out vec3 albedo, out vec3 glow)
{
    uint kind = table.words[at + 1u];
    vec2 scale = kind == LT2_KIND_MODEL ?
        vec2(uintBitsToFloat(table.words[at + 5u]), uintBitsToFloat(table.words[at + 6u])) : vec2(1.0);
    vec3 base = lt2_hit_texel(table.words[at + 7u], st * scale);
    uint detail = table.words[at + 8u];
    if (detail != 0u && kind == LT2_KIND_ENVIRONMENT)
        base *= 2.0 * lt2_hit_texel(detail, st * uintBitsToFloat(table.words[at + 9u]));
    albedo = pow(clamp(base, 0.0, 1.0), vec3(2.2));
    glow = vec3(0.0);
    uint word = table.words[at + 15u];
    if (kind == LT2_KIND_MODEL && word != 0u)
    {
        float mask = lt2_hit_texel(table.words[at + 10u], st * scale).g;
        glow = albedo * pow(clamp(unpackUnorm4x8(word).rgb * mask, 0.0, 1.0), vec3(2.2));
    }
}

// ---------- the ray and its hit's light

// the suns' direct light at a point (normal n geometric, shaded the bump's, both toward where the ray came from): one
// shadow ray along each sun's axis (the same every frame), E / pi as the still and direct images hold it. A sun's
// colour is its unblocked light on a surface facing it, in those units (lane D's lt2_lights.glsl)
vec3 lt2_suns_at(vec3 p, vec3 n, vec3 shaded, float wide)
{
    vec3 e = vec3(0.0);
    vec3 origin = p + n * lt2_ray_lift(wide);
    int suns = min(lt2_sun_count(), LT2_SUNS_MOST);
    for (int k = 0; k < suns; k++)
    {
        Lt2Light sun = lt2_sun(k);
        vec3 l = normalize(sun.position.xyz);
        float cosine = max(dot(shaded, l), 0.0);
        if (cosine <= 0.0 || dot(n, l) <= 0.0 || 2.0 * sun.extent.x > LT2_SUN_WIDEST || lt2_luminance(sun.colour.rgb) <= 0.0)
            continue;
        if (lt2_clear(origin, l, LT2_REFLECT_REACH, LT2_MASK_SUN, vec2(wide, 0.0)))
            e += sun.colour.rgb * cosine;
    }
    return e;
}

// the radiance a ray from origin along d (unit) brings back (linear, the pass's units), mask the instances it meets,
// cone its width at origin (x) and apex angle (y); met: 1 where it met the scene or a sky that is not black, else 0
vec3 lt2_reflect_ray_behind(vec3 origin, vec3 d, uint mask, vec2 cone, uint flags, out float met, out float t_hit);

// ... with the frame's effects along it in front of what it brings back (lane I's lt2_effects_along, to the hit, or
// the reach where it meets nothing)
vec3 lt2_reflect_ray(vec3 origin, vec3 d, uint mask, vec2 cone, uint flags, out float met)
{
    float t_hit;
    vec3 behind = lt2_reflect_ray_behind(origin, d, mask, cone, flags, met, t_hit);
    vec4 effects = lt2_effects_along(origin, d, t_hit);
    vec3 seen = effects.rgb + effects.a * behind;
    if (lt2_luminance(effects.rgb) > 0.0)
        met = 1.0;
    return any(isnan(seen)) || any(isinf(seen)) ? behind : seen;
}

vec3 lt2_reflect_ray_behind(vec3 origin, vec3 d, uint mask, vec2 cone, uint flags, out float met, out float t_hit)
{
    t_hit = LT2_REFLECT_REACH;
    bool suns = (flags & LT2_REFLECT_SUN_AT_HIT) != 0u;
    met = 0.0;
    // (the transparent candidates' light, the first two kept with their distances: those past the hit found in the
    // end tint nothing; past two, all of them taken)
    vec3 through = vec3(1.0), through0 = vec3(1.0), through1 = vec3(1.0);
    float t0 = 0.0, t1 = 0.0;
    int taken = 0;
    rayQueryEXT q;
    LT2_RAY_WALK(q, rayQueryInitializeEXT(q, scene, 0u, mask, origin, 0.0, d, LT2_REFLECT_REACH))
    {
        vec3 let_through;
        if (lt2_candidate_taken(q, d, cone, true, let_through))
            rayQueryConfirmIntersectionEXT(q);
        else if (any(notEqual(let_through, vec3(1.0))))
        {
            float t = rayQueryGetIntersectionTEXT(q, false);
            through *= let_through;
            if (taken == 0)
            {
                t0 = t;
                through0 = let_through;
            }
            else if (taken == 1)
            {
                t1 = t;
                through1 = let_through;
            }
            taken++;
        }
    }
    if (rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT)
    {
        vec3 sky = lt2_sky_lobe(d, lt2_reflect_alpha) * through;
        met = lt2_luminance(sky) > 0.0 ? 1.0 : 0.0;
        lt2_reflect_kind = met > 0.0 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 1.0, 0.0);
        return sky;
    }
    met = 1.0;
    Committed c = hit_committed(q);
    t_hit = c.t;
    uint instance = uint(rayQueryGetIntersectionInstanceIdEXT(q, true));
    if (taken > 0 && taken <= 2)
        through = (t0 <= c.t ? through0 : vec3(1.0)) * (taken > 1 && t1 <= c.t ? through1 : vec3(1.0));

    uint material;
    vec2 st, uv[3];
    vec3 position[3];
    mat3 tbn;
    lt2_reflect_kind = vec3(1.0);
    if (!hit_surface(c, material, st, uv, position, tbn))
        return vec3(0.0);
    vec3 p = origin + d * c.t;
    float wide = cone.x + cone.y * c.t;
    vec3 n = normalize(cross(position[1] - position[0], position[2] - position[0]));
    if (!(dot(n, n) > 0.5))
        n = tbn[2];
    float side = dot(n, d) > 0.0 ? -1.0 : 1.0;
    n *= side;
    vec3 interpolated = tbn[2] * (dot(tbn[2], n) < 0.0 ? -1.0 : 1.0);

    // (its material at the cone's footprint: the structure's or a model's evaluation, else the approximate reading)
    vec2 dx, dy;
    cone_footprint(d, wide, position[1] - position[0], position[2] - position[0], uv, dx, dy);
    Material m;
    if ((table.words[HIT_EVALS + material * 32u + 1u] & 15u) == EVAL_CLASS_MODEL)
    {
        vec3 si, cc;
        instance_colours(pass.owners.z, instance, material, si, cc);
        m = material_model(material, st, dx, dy, tbn, d, si, cc);
    }
    else
        m = material_environment(material, st, dx, dy, tbn, d, pass.owners.y);
    vec3 albedo, emission, shaded = interpolated;
    if (m.known)
    {
        albedo = m.diffuse;
        emission = m.emission;
        vec3 bumped = m.normal * side;
        if (dot(bumped, n) > 0.0)
            shaded = bumped;
    }
    else
        lt2_material_approximate(HIT_MATERIALS + (material << 4), st, albedo, emission);

    // (its light: the still light on the structure (the custom index 0): classic's there, the lightmap's times the
    // lightmap pass's incident shading at the hit's bump normal, as the pixels' own anchored still light is (lane C's
    // lt2_still_lightmap_at and lt2_still_incident: the art's light), the bake's where it has no lightmap (and with the
    // anchor off, HALO_LT2_REFLECT_ANCHOR=0, the bake's alone, as before); else, or where neither holds it, the probes)
    vec3 e = vec3(0.0);
    bool lit = false;
    if (c.custom == 0)
    {
        uint mesh = c.sbt & (HIT_MESHES - 1u);
        uint triangle = c.primitive + (c.geometry == 1 ? table.words[(mesh << 2) + 3u] : 0u);
        vec3 at = vec3(1.0 - c.barycentrics.x - c.barycentrics.y, c.barycentrics);
        if ((pass.lane[LT2_LANE_REFLECT].z & LT2_REFLECT_ANCHOR) != 0u && lt2_still_anchor_on() &&
            mesh == pass.lane[LT2_LANE_STILL].z && lt2_still_lightmap_at(mesh, triangle, at, e))
        {
            e *= lt2_still_incident(mesh, triangle, at, shaded);
            lit = true;
        }
        else
            lit = lt2_still_whole_at(mesh, triangle, at, interpolated, shaded, e);
    }
    bool baked = lit;
    lt2_reflect_kind = c.custom == 0 ? (lit ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0)) : vec3(1.0, 0.0, 1.0);
    if (!lit && lt2_probe_at(p + n * lt2_ray_lift(wide), shaded, e))
    {
        lit = true;
        lt2_reflect_kind = c.custom == 0 ? vec3(0.0, 0.5, 0.0) : vec3(0.0, 1.0, 1.0);
    }
    // (the still answer has the suns in it (the lightmap's, or the bake's from its visibilities), with no ray;
    // elsewhere one shadow ray a sun)
    if (suns && !baked)
        e += lt2_suns_at(p, n, shaded, wide);
    // (the changing lights: the muzzle flashes, plasma, explosions, the flashlight)
    if ((flags & LT2_REFLECT_LIGHTS) != 0u)
        e += lt2_changing_at(p, n, shaded, uint(c.custom), wide, (flags & LT2_REFLECT_LIGHT_SHADOWS) != 0u);
    lt2_reflect_seen[0] = c.t < 32.0 ? vec3(c.t / 32.0) : vec3(1.0, 0.0, 0.0);
    lt2_reflect_seen[1] = e;
    lt2_reflect_seen[2] = albedo;
    vec3 radiance = (emission + albedo * max(e, vec3(0.0))) * through;
    return any(isnan(radiance)) || any(isinf(radiance)) ? vec3(0.0) : radiance;
}

// the narrow suns' hue for their highlight (the reflect image's alpha past 1 is their luminance's: lt2_final takes it
// times this): the brightest narrow sun's colour over its luminance; white none
vec3 lt2_reflect_sun_hue()
{
    vec3 hue = vec3(1.0);
    float most = 0.0;
    int suns = min(lt2_sun_count(), LT2_SUNS_MOST);
    for (int k = 0; k < suns; k++)
    {
        Lt2Light sun = lt2_sun(k);
        float luminance = lt2_luminance(sun.colour.rgb);
        if (2.0 * sun.extent.x < LT2_SUN_SHINE_WIDEST && luminance > most)
        {
            most = luminance;
            hue = sun.colour.rgb / luminance;
        }
    }
    return hue;
}

// ---------- a pixel's reflection lobe

// the pixel's reflection roughness (linear; GGX alpha its square; guide the pixel's guides' words), from what the surface is, as lt/material.glsl's
// environment_roughness and model_roughness have it, not from the guides alone: the guides' roughness wins only where
// it is authored (a model's ORM map: lt/material_draw.frag's GUIDES_MATERIAL_AUTHORED). The material draws write the
// shader data's roughness there for every other surface (a reflecting model's 0, an environment's without the cube's
// blur), which is the derivation below short of the cube's blur, so it is not taken where the material is known: a
// drawn model's from its draw (lt2_guide_material), the structure's from the vis's triangle. Its material: an
// environment shader a dynamic mirror 0; with a specular highlight (word 24 above 0)
// classic's Phong exponent (8, 32 extra shiny) as GGX's (phong_alpha), widened by its bump map's variance within the
// pixel (the guides' low byte, Toksvig's; none where the bump map is the specular mask); with a reflection alone, its
// cube map's mirror lookup widened by that variance alone; a model's a mirror where it reflects (model_roughness); a
// surface with neither, 1. (lane F's lt2_shine_alpha takes the same rule for its highlight.) The material table's
// roughness for the material's shader in its place where it sets one (lt2_reflect_roughness, below).
// The reflection's lobe is also no narrower than its cube map's own blur (lt2_reflect_cube_alpha): classic's
// reflection was a mirror lookup into that cube, so the sharpest reflection the art ever showed is the cube's own
// detail; a model's (a mirror before: a gun reflected the ground's texture crisply where classic's soft generic cube
// gave a dull sheen) takes it, and an environment's reflection the wider of it and its own.

// a material's cube map's own blur as GGX's alpha (lt2_reflect_cube_mean.comp's measure: its roughness squared); 0
// where it has none or it is not measured yet
float lt2_reflect_cube_alpha(uint at)
{
    uint slot = table.words[at + LT2_EVAL_CUBE_SLOT];
    if (slot == 0u || slot >= LT2_SCALE_CUBE_SLOTS)
        return 0.0;
    float roughness = uintBitsToFloat(lt2_buffers[LT2_SCALE_BUFFER].words[LT2_SCALE_CUBE_BLURS + slot]);
    return roughness > 0.0 && roughness <= 1.0 ? roughness * roughness : 0.0;
}

// a model's draw's material in its guides (lt/material_draw.frag's GUIDES_MATERIAL_*): the material, or LT2_SCALE_NONE
// where the draw wrote none (the structure's, whose low byte is its bump map's variance)
#define LT2_GUIDE_MATERIAL_MARK 0x8000u
#define LT2_GUIDE_MATERIAL_AUTHORED 0x4000u

uint lt2_guide_material(uvec4 guide)
{
    uint index = guide.z & (LT2_GUIDE_MATERIAL_AUTHORED - 1u);
    return (guide.z & LT2_GUIDE_MATERIAL_MARK) != 0u && index != 0u ? index - 1u : LT2_SCALE_NONE;
}

// the pixel's material for its reflection: a model's draw's own (the vis finds a moving object's instance as last
// drawn, and the first-person weapon's not at all), else the vis's triangle's; LT2_SCALE_NONE none known
uint lt2_reflect_material(uvec4 guide, Lt2Vis v)
{
    uint material = lt2_guide_material(guide);
    if (material < LT2_SCALE_MATERIALS)
        return material;
    return v.kind == LT2_VIS_KIND_NONE ? LT2_SCALE_NONE : lt2_scale_material(v.mesh, v.triangle);
}

float lt2_reflect_roughness_derived(uvec4 guide, Lt2Vis v)
{
    uint byte = (guide.z >> 16) & 255u;
    uint material = lt2_reflect_material(guide, v);
    // (authored, or no material to derive it from: the guides' as they are)
    if (byte != 255u && ((guide.z & (LT2_GUIDE_MATERIAL_MARK | LT2_GUIDE_MATERIAL_AUTHORED)) ==
        (LT2_GUIDE_MATERIAL_MARK | LT2_GUIDE_MATERIAL_AUTHORED) || material >= LT2_SCALE_MATERIALS))
        return float(byte) / 255.0;
    if (material >= LT2_SCALE_MATERIALS)
        return 0.0;
    uint at = LT2_EVAL_WORDS(material), bits = table.words[at + 1u];
    if ((bits & 15u) == LT2_EVAL_CLASS_MODEL)
        return model_roughness(at) > 0.0 ? 1.0 : sqrt(lt2_reflect_cube_alpha(at));
    if ((bits & 15u) != LT2_EVAL_CLASS_ENVIRONMENT)
        return 0.0;
    if ((bits & EVAL_DYNAMIC_MIRROR) != 0u)
        return 0.0;
    float variance = (bits & EVAL_BUMP_IS_SPECULAR_MASK) != 0u || (guide.z & LT2_GUIDE_MATERIAL_MARK) != 0u ? 0.0 :
        float(guide.z & 255u) / 255.0;
    float cube = lt2_reflect_cube_alpha(at);
    // (the structure's draw's own, lt/material.glsl's environment_roughness at the output's pixel: the same rule with
    // its bump map's spread there, short of the cube's blur; the wider of the two)
    float drawn = byte != 255u && (guide.z & LT2_GUIDE_MATERIAL_MARK) == 0u ? float(byte) / 255.0 : 0.0;
    if (uintBitsToFloat(table.words[at + 24u]) > 0.0)
        return max(roughness_of(max(phong_alpha((bits & EVAL_SPECULAR_EXTRA_SHINY) != 0u ? 32.0 : 8.0), cube),
            variance), drawn);
    if ((bits & EVAL_REFLECTION) != 0u)
        return max(roughness_of(cube, variance), drawn);
    return 1.0;
}

float lt2_reflect_roughness(uvec4 guide, Lt2Vis v)
{
    float derived = lt2_reflect_roughness_derived(guide, v);
    uint material = lt2_reflect_material(guide, v);
    if (material >= LT2_SCALE_MATERIALS)
        return derived;
    return lt2_material_roughness(material, derived);
}

// ---------- the lobe (lt/indirect.glsl's, copied)

void lt2_frame_about(vec3 n, out vec3 t, out vec3 b)
{
    float s = n.z >= 0.0 ? 1.0 : -1.0, a = -1.0 / (s + n.z), c = n.x * n.y * a;
    t = vec3(1.0 + s * n.x * n.x * a, s * c, -s * n.x);
    b = vec3(c, s + n.y * n.y * a, -n.y);
}

// GGX's lobe toward l, pi D Vis: the radiance a light of E / pi (the pass's units) reflects is that light times this
float lt2_ggx_lobe(vec3 n, vec3 v, vec3 l, float alpha)
{
    vec3 h = normalize(l + v);
    float nl = max(dot(n, l), 0.0), nv = max(dot(n, v), 1.0e-4), nh = max(dot(n, h), 0.0);
    float a2 = alpha * alpha, q = nh * nh * (a2 - 1.0) + 1.0;
    float vis = 0.5 / (nl * sqrt(nv * nv * (1.0 - a2) + a2) + nv * sqrt(nl * nl * (1.0 - a2) + a2) + 1.0e-7);
    return a2 / max(q * q, 1.0e-12) * vis;
}

#endif
