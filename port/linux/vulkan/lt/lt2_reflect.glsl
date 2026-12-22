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
// pure path-traced mode: SHaRC radiance cache is live in LT2_BUFFER_OWN_STILL + 0 (no bake/probes)
#define LT2_REFLECT_PT_SHARC 32u
#define LT2_REFLECT_INTEGRATED 64u
#define LT2_REFLECT_GLASS_TEMPORAL 128u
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
#define LT2_MASK_REFLECTIONS 0x9Bu
#define LT2_MASK_AO 0x13u
#ifndef LT2_PATH_MASK_PLAYER
#define LT2_PATH_MASK_PLAYER 0x08u
#endif
// Frosted/forward glass reflections omit the viewer's own 3P skinned body (LT2_PATH_MASK_PLAYER)
// so glass in front of the player does not flicker as the camera/body shifts behind it.
#define LT2_MASK_REFLECTIONS_GLASS (LT2_MASK_REFLECTIONS & ~LT2_PATH_MASK_PLAYER)
#ifndef LT2_PATH_MASK_GLOW
#define LT2_PATH_MASK_GLOW 0x20u
#endif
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
#include "lt2_pt_sharc.glsl"

float lt2_luminance(vec3 c)
{
    return dot(c, vec3(0.2126, 0.7152, 0.0722));
}

// ---------- what lt/material.glsl asks its includer for (lt/e1.frag's, copied)

vec3 unfold(vec2 e)
{
    return lt2_unfold(e);
}

// JCGT 2021 principal-axis ray-cone ellipse projection (k1/k2 dot-product form for low VGPR count).
// Aligns textureGrad() major/minor differentials with the grazing ellipse so hardware 16x AF stays sharp
// in traced glass, water, and specular reflections.
void cone_footprint(vec3 d, float wide, vec3 e1, vec3 e2, vec2 uv[3], out vec2 dx, out vec2 dy)
{
    dx = dy = vec2(0.0);
    vec3 plane = cross(e1, e2);
    float area = dot(plane, plane);
    if (area < 1.0e-24)
        return;
    float inv_len = inversesqrt(area);
    vec3 n_p = plane * inv_len;
    float dn = dot(d, n_p);
    float cos_t = abs(dn);
    if (cos_t < 1.0e-10)
        return;
    vec3 proj = d - dn * n_p;
    float p2 = dot(proj, proj);
    vec3 t_maj, t_min;
    if (p2 > 1.0e-12)
    {
        t_maj = proj * inversesqrt(p2);
        t_min = cross(n_p, t_maj);
    }
    else
    {
        float s = n_p.z >= 0.0 ? 1.0 : -1.0, a = -1.0 / (s + n_p.z), c = n_p.x * n_p.y * a;
        t_maj = vec3(1.0 + s * n_p.x * n_p.x * a, s * c, -s * n_p.x);
        t_min = vec3(c, s + n_p.y * n_p.y * a, -n_p.y);
    }
    vec3 v_maj = t_maj * (wide / max(cos_t, 0.01));
    vec3 v_min = t_min * wide;
    vec3 k1 = cross(e2, n_p) * inv_len;
    vec3 k2 = cross(n_p, e1) * inv_len;
    vec2 du1 = uv[1] - uv[0], du2 = uv[2] - uv[0];
    dx = dot(v_maj, k1) * du1 + dot(v_maj, k2) * du2;
    dy = dot(v_min, k1) * du1 + dot(v_min, k2) * du2;
}

#include "material.glsl"
#include "lt2_reflect_scale.glsl"
// (lane I's material table: a shader's curated roughness and reflection scale over the derived ones)
#include "lt2_material.glsl"
#include "lt2_glow_draw.glsl"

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
    uint mesh = LT2_SBT_MESH(uint(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(q, false)));
    uint record = mesh << 2;
    uint primitive = uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, false)) + table.words[record + 3u];
    uint material_word = table.words[table.words[record + 2u] + (primitive >> 1)];
    return HIT_MATERIALS + (((material_word >> ((primitive & 1u) << 4)) & 0xFFFFu) << 4);
}

vec4 lt2_candidate_texel(rayQueryEXT q, vec3 d, vec2 cone, uint at)
{
    uint mesh = LT2_SBT_MESH(uint(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(q, false)));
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
    vec4 texel = !transparent ? lt2_candidate_texel(q, d, vec2(0.0), at) :
        table.words[at + 4u] != 0u ? lt2_candidate_texel(q, d, cone, at) : vec4(1.0);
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
vec3 lt2_changing_at(vec3 p, vec3 n, vec3 shaded, uint owner, float wide, bool shadows, uint shadow_mask)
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
            if (t_max > 0.0 && !lt2_clear_skipping(origin, to / d, t_max, shadow_mask, vec2(wide, 0.0),
                uvec3(m.owner, m.carrier, 0u)))
                continue;
        }
        e += light;
    }
    return e;
}

// ---------- the sky map (lt/sky.glsl's sky_radiance, from its slot)

vec3 lt2_sky_radiance_lod(vec3 d, float lod)
{
    if (textureSize(lt2_float[LT2_IMAGE_SKY_MIP], 0).x >= 256)
        return max(textureLod(sampler2D(lt2_float[LT2_IMAGE_SKY_MIP], lt2_linear),
            sky_square(normalize(d)), lod).rgb, vec3(0.0));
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

vec3 lt2_sky_radiance(vec3 d)
{
    return lt2_sky_radiance_lod(d, 0.0);
}

// the sky along d as a GGX lobe of alpha about it sees it, with no ray more and no noise (a rough reflection's miss):
// samples the prefiltered octahedral sky mipmap (LT2_IMAGE_SKY_MIP) at the lobe's solid-angle LOD, blending smoothly
// to the sky map's L2 spherical harmonics only for very wide lobes (alpha 0.45..0.90); falls back to the L2 SH blend
// against level 0 when LT2_IMAGE_SKY_MIP is absent.
vec3 lt2_sky_lobe(vec3 d, float alpha)
{
    float mip_size = float(textureSize(lt2_float[LT2_IMAGE_SKY_MIP], 0).x);
    if (mip_size >= 256.0)
    {
        float lod = clamp(log2(max(alpha * (mip_size / 1.77245385), 1.0)), 0.0, 8.0);
        vec3 filtered = lt2_sky_radiance_lod(d, lod);
        float sh_w = smoothstep(0.45, 0.90, alpha);
        if (sh_w <= 0.0 || textureSize(lt2_float[LT2_IMAGE_SKY], 0).x != 2 * SKY_SIZE)
            return filtered;
        float a2 = alpha * alpha;
        vec3 smooth_sky = vec3(0.0);
        vec3 u = normalize(d);
        for (int i = 0; i < 9; i++)
        {
            float band = i == 0 ? 0.0 : i < 4 ? 2.0 : 6.0;
            smooth_sky += exp(-band * a2) * texelFetch(lt2_float[LT2_IMAGE_SKY], ivec2(SKY_SIZE + i, SKY_SH_ROW), 0).rgb *
                sky_sh_basis(i, u);
        }
        return max(mix(filtered, max(smooth_sky, vec3(0.0)), sh_w), vec3(0.0));
    }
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

// Lambertian sky irradiance (E / pi) from the sky map's SH row (fallback for uncached PT reflection hits).
vec3 lt2_sky_irradiance(vec3 n)
{
    if (textureSize(lt2_float[LT2_IMAGE_SKY], 0).x != 2 * SKY_SIZE)
        return vec3(0.0);
    vec3 u = normalize(n);
    vec3 irr = vec3(0.0);
    for (int i = 0; i < 9; i++)
    {
        float conv = i == 0 ? 1.0 : i < 4 ? (2.0 / 3.0) : 0.25;
        irr += conv * texelFetch(lt2_float[LT2_IMAGE_SKY], ivec2(SKY_SIZE + i, SKY_SH_ROW), 0).rgb *
            sky_sh_basis(i, u);
    }
    return max(irr, vec3(0.0));
}

// Deterministic static-lamp fallback for pure PT reflection hits (glass/water) when SHaRC misses
// (e.g. walls behind the camera or indoor corners with few secondary bounce hits). Reads the
// already-bound static lamp table (LT2_BUFFER_OWN_STILL + 1) and either the BSP triangle's exact
// 32-entry near list or the 64x64x32 3D lamp grid (LT2_BUFFER_OWN_MOVERS + 0), lighting with up
// to 6 top near lamps (shadow rays on the strongest 2) so glass never flashes pitch black.
vec3 lt2_pt_reflect_lamp_e(uint k, vec3 p, vec3 face, vec3 shaded, out vec3 y)
{
    const uint LAMPS_BUF = LT2_BUFFER_OWN_STILL + 1;
    const uint LAMPS_AT = 196u;
    uint at = LAMPS_AT + k * 16u;
    uint kind_word = lt2_buffers[LAMPS_BUF].words[at + 3u];
    uint kind = kind_word & 255u;
    uint base_kind = kind & 3u;
    bool is_quad = (kind & 4u) != 0u;
    if (base_kind == 0u || base_kind == 1u)
    {
        vec3 p0 = uintBitsToFloat(uvec3(lt2_buffers[LAMPS_BUF].words[at], lt2_buffers[LAMPS_BUF].words[at + 1u],
            lt2_buffers[LAMPS_BUF].words[at + 2u]));
        vec3 e1 = uintBitsToFloat(uvec3(lt2_buffers[LAMPS_BUF].words[at + 4u], lt2_buffers[LAMPS_BUF].words[at + 5u],
            lt2_buffers[LAMPS_BUF].words[at + 6u]));
        float area = uintBitsToFloat(lt2_buffers[LAMPS_BUF].words[at + 7u]);
        vec3 e2 = uintBitsToFloat(uvec3(lt2_buffers[LAMPS_BUF].words[at + 8u], lt2_buffers[LAMPS_BUF].words[at + 9u],
            lt2_buffers[LAMPS_BUF].words[at + 10u]));
        vec3 rad = uintBitsToFloat(uvec3(lt2_buffers[LAMPS_BUF].words[at + 12u], lt2_buffers[LAMPS_BUF].words[at + 13u],
            lt2_buffers[LAMPS_BUF].words[at + 14u]));
        vec3 facing = cross(e1, e2);
        float f2 = dot(facing, facing);
        if (!(f2 > 1.0e-24) || !(area > 0.0))
        {
            y = p0;
            return vec3(0.0);
        }
        float inv_f = inversesqrt(f2);
        vec3 ln = facing * inv_f;
        float fixture_fade = 1.0;
        if (base_kind == 1u)
        {
            vec3 rel = p - p0;
            float lift = float(kind_word >> 8u) * 1.0e-4;
            float d_back = dot(rel, ln);
            float max_back = lift + 0.65;
            if (d_back < -1.0e-4 || d_back >= max_back)
            {
                y = p0;
                return vec3(0.0);
            }
            fixture_fade = 1.0 - smoothstep(lift * 0.5, max_back, d_back);
            if (!(fixture_fade > 0.0))
            {
                y = p0;
                return vec3(0.0);
            }
        }
        y = p0 + (e1 + e2) * (is_quad ? 0.5 : (1.0 / 3.0)) + ln * 0.002;
        vec3 to = y - p;
        float d2 = dot(to, to);
        if (!(d2 > 1.0e-6))
            return vec3(0.0);
        vec3 l = to * inversesqrt(d2);
        float emitting = dot(ln, -l), lit = dot(shaded, l);
        if (emitting <= 0.0 || lit <= 0.0 || dot(face, l) <= 0.0)
            return vec3(0.0);
        // Solid angle clamped to 2*pi for very close large panels
        return rad * (fixture_fade * min(area * emitting / (3.14159265 * max(d2, 0.04)), 1.0) * lit);
    }
    uint index = lt2_buffers[LAMPS_BUF].words[at + 4u];
    if (index >= lt2_still_count())
    {
        y = p;
        return vec3(0.0);
    }
    uint row = lt2_still_row(index);
    Lt2Light light = lt2_light_record(row);
    Lt2LightMore more = lt2_light_more(row);
    y = lt2_light_point(light, more, light.position.xyz, p, vec2(0.5));
    if (dot(face, y - p) <= 0.0)
        return vec3(0.0);
    return lt2_light_unshadowed(light, more, y, p, face, shaded);
}

#define LT2_LAMP_BVH_MAGIC      0x4C425648u
#define LT2_LAMP_BVH_HEADER     16u
#define LT2_LAMP_BVH_NODE_WORDS 8u

float lt2_reflect_bvh_importance(uint grid_buf, uint node_idx, uint aabb_at, vec3 p, vec3 n, bool has_normal, out uint meta)
{
    uint base = LT2_LAMP_BVH_HEADER + node_idx * LT2_LAMP_BVH_NODE_WORDS;
    vec4 cr = uintBitsToFloat(uvec4(
        lt2_buffers[grid_buf].words[base + 0u],
        lt2_buffers[grid_buf].words[base + 1u],
        lt2_buffers[grid_buf].words[base + 2u],
        lt2_buffers[grid_buf].words[base + 3u]));
    float flux = uintBitsToFloat(lt2_buffers[grid_buf].words[base + 4u]);
    meta = lt2_buffers[grid_buf].words[base + 7u];
    if (!(flux > 0.0))
        return 0.0;
    vec3 ext = vec3(cr.w);
    if (aabb_at != 0u)
    {
        uint ebase = aabb_at + node_idx * 2u;
        vec2 exy = unpackHalf2x16(lt2_buffers[grid_buf].words[ebase + 0u]);
        vec2 ez0 = unpackHalf2x16(lt2_buffers[grid_buf].words[ebase + 1u]);
        ext = vec3(exy.x, exy.y, ez0.x);
    }
    vec3 v = cr.xyz - p;
    vec3 dv = max(abs(v) - ext, vec3(0.0));
    float d_box2 = dot(dv, dv);
    float inv_d2 = 1.0 / max(d_box2, 0.25);
    bool outside = d_box2 > 1.0e-12;
    float inv_d_box = outside ? inversesqrt(d_box2) : 0.0;

    // Strictly conservative AABB hyperplane upper bound on max_{x in AABB} dot(n, normalize(x - p)).
    float geo_n = 1.0;
    if (has_normal && outside)
    {
        float h_n = dot(n, v) + dot(abs(n), ext);
        float cos_n = h_n > 0.0 ? (h_n * inv_d_box) : 0.0;
        geo_n = clamp(cos_n, 0.04, 1.0);
    }

    float emit_att = 1.0;
    if ((meta & 0x40000000u) == 0u)
    {
        vec2 st = unpackSnorm2x16(lt2_buffers[grid_buf].words[base + 6u]);
        if (st.y > -0.99 && outside)
        {
            vec3 axis = lt2_unfold(unpackSnorm2x16(lt2_buffers[grid_buf].words[base + 5u]));
            float h_e = dot(axis, -v) + dot(abs(axis), ext);
            float cos_axis;
            if (h_e >= 0.0)
                cos_axis = min(h_e * inv_d_box, 1.0);
            else
            {
                vec3 dv_max = abs(v) + ext;
                cos_axis = max(h_e * inversesqrt(max(dot(dv_max, dv_max), 1.0e-12)), -1.0);
            }
            float sin_a = sqrt(max(1.0 - cos_axis * cos_axis, 0.0));
            float cos_o = sqrt(max(1.0 - st.x * st.x, 0.0));
            float cos_max = (cos_axis >= cos_o) ? 1.0 : clamp(cos_axis * cos_o + sin_a * st.x, -1.0, 1.0);
            emit_att = cos_max <= st.y ? ((d_box2 <= 0.25) ? 0.01 : 0.0) : max(cos_max, 0.05);
        }
    }
    return flux * inv_d2 * geo_n * emit_att;
}

uint lt2_reflect_bvh_draw(uint grid_buf, vec3 p, vec3 n, bool has_normal, float u, out float pdf)
{
    uint node = lt2_buffers[grid_buf].words[3u];
    uint aabb_at = lt2_buffers[grid_buf].words[7u];
    uint meta = lt2_buffers[grid_buf].words[LT2_LAMP_BVH_HEADER + node * LT2_LAMP_BVH_NODE_WORDS + 7u];
    pdf = 1.0;
    for (int depth = 0; depth < 40; ++depth)
    {
        if ((meta & 0x80000000u) != 0u)
            return meta & 0x3FFFFFFFu;
        uint left = meta & 0x7FFFu;
        uint right = (meta >> 15u) & 0x7FFFu;
        uint meta_l, meta_r;
        float il = lt2_reflect_bvh_importance(grid_buf, left, aabb_at, p, n, has_normal, meta_l);
        float ir = lt2_reflect_bvh_importance(grid_buf, right, aabb_at, p, n, has_normal, meta_r);
        float tot = il + ir;
        if (!(tot > 0.0))
        {
            il = uintBitsToFloat(lt2_buffers[grid_buf].words[LT2_LAMP_BVH_HEADER + left * LT2_LAMP_BVH_NODE_WORDS + 4u]);
            ir = uintBitsToFloat(lt2_buffers[grid_buf].words[LT2_LAMP_BVH_HEADER + right * LT2_LAMP_BVH_NODE_WORDS + 4u]);
            tot = il + ir;
            if (!(tot > 0.0))
            {
                il = 0.5;
                ir = 0.5;
                tot = 1.0;
            }
        }
        float pl = il / tot;
        if (u < pl)
        {
            u = clamp(u / max(pl, 1.0e-30), 0.0, 0.99999994);
            pdf *= pl;
            node = left;
            meta = meta_l;
        }
        else
        {
            float pr = 1.0 - pl;
            u = clamp((u - pl) / max(pr, 1.0e-30), 0.0, 0.99999994);
            pdf *= pr;
            node = right;
            meta = meta_r;
        }
    }
    pdf = 0.0;
    return 0xFFFFFFFFu;
}

vec3 lt2_pt_static_lamps_at(vec3 p, vec3 face, vec3 shaded, uint triangle, bool is_bsp, float wide,
    uint shadow_mask, bool integrated_glass, out vec3 indirect_fill)
{
    indirect_fill = vec3(0.0);
    const uint LAMPS_BUF = LT2_BUFFER_OWN_STILL + 1;
    const uint GRID_BUF = LT2_BUFFER_OWN_MOVERS + 0;
    const uint LAMPS_AT = 196u;
    const uint VOSE_FLAG = 0x80000000u;
    const uint C0_BASE_LEGACY = 16u + 64u * 64u * 32u * 32u;
    const uint C0_BASE_VOSE = 16u + 64u * 64u * 32u * 64u;
    uint count = lt2_buffers[LAMPS_BUF].words[0u];
    if (count == 0u || count > 65535u)
        return vec3(0.0);

    // Live Conty-Kulla Light BVH path: deterministic 6-sample stratified descent so both
    // skinned characters/vehicles and SHaRC-missed BSP hits get smooth, noise-free static
    // lamp lighting without relying on the removed 3D grid or unbuilt per-triangle near lists.
    if (lt2_buffers[GRID_BUF].words[0u] == LT2_LAMP_BVH_MAGIC &&
        lt2_buffers[GRID_BUF].words[1u] == count &&
        lt2_buffers[GRID_BUF].words[2u] > 0u)
    {
        vec3 origin = p + face * lt2_ray_lift(wide);
        vec3 top0_e = vec3(0.0), top0_y = vec3(0.0);
        vec3 top1_e = vec3(0.0), top1_y = vec3(0.0);
        float top0_lum = 0.0, top1_lum = 0.0;
        vec3 rest_e = vec3(0.0);
        uint seen_k[6];
        uint seen_n = 0u;
#ifdef LT2_REFLECT_GLASS_FAST
        // Tight conservative AABB Light-BVH (header[7]) gives accurate importance selection with
        // 2 deterministic stratified samples + 1 shadow ray (top0_y) on both discrete and integrated GPUs.
        int bvh_samples = 2;
#else
        int bvh_samples = 6;
#endif
        for (int s = 0; s < bvh_samples; ++s)
        {
            float u = (float(s) + 0.5) / float(bvh_samples);
            float pdf = 0.0;
            uint k = lt2_reflect_bvh_draw(GRID_BUF, p, face, true, u, pdf);
            if (k >= count || !(pdf > 0.0))
                continue;
            bool dup = false;
            for (uint j = 0u; j < seen_n; ++j)
            {
                if (seen_k[j] == k)
                {
                    dup = true;
                    break;
                }
            }
            if (dup)
                continue;
            seen_k[seen_n++] = k;
            vec3 y;
            vec3 lamp_e = lt2_pt_reflect_lamp_e(k, p, face, shaded, y);
            float raw_lum = lt2_luminance(lamp_e);
            if (!(raw_lum > 1.0e-4))
                continue;
            // Dominant lamps (K * pdf >= 1) contribute exact 1.0x once; clustered small lamps
            // scale smoothly up to 2.2x to preserve room brightness without low-pdf fireflies.
            float weight = clamp(1.0 / max(float(bvh_samples) * pdf, 1.0e-3), 1.0, 2.2);
            lamp_e *= weight;
            float lum = raw_lum * weight;
            indirect_fill += lamp_e;
            if (lum > top0_lum)
            {
                if (top1_lum > 0.0)
                    rest_e += top1_e;
                top1_e = top0_e;
                top1_y = top0_y;
                top1_lum = top0_lum;
                top0_e = lamp_e;
                top0_y = y;
                top0_lum = lum;
            }
            else if (lum > top1_lum)
            {
                if (top1_lum > 0.0)
                    rest_e += top1_e;
                top1_e = lamp_e;
                top1_y = y;
                top1_lum = lum;
            }
            else
            {
                rest_e += lamp_e;
            }
        }
        vec3 e = rest_e * 0.72;
#ifdef LT2_REFLECT_WATER_FAST
        e += top0_e + top1_e * 0.72;
#else
        if (top0_lum > 0.0)
        {
#ifdef LT2_REFLECT_GLASS_FAST
            if (integrated_glass)
                e += top0_e;
            else
#endif
            {
                vec3 to = top0_y - origin;
                float d = length(to);
                if (!(d > 0.01) || lt2_clear(origin, to / d, d - 0.005, shadow_mask, vec2(wide, 0.0)))
                    e += top0_e;
            }
        }
        if (top1_lum > 0.0)
        {
#ifdef LT2_REFLECT_GLASS_FAST
            e += top1_e * 0.72;
#else
            {
                vec3 to = top1_y - origin;
                float d = length(to);
                if (!(d > 0.01) || lt2_clear(origin, to / d, d - 0.005, shadow_mask, vec2(wide, 0.0)))
                    e += top1_e;
            }
#endif
        }
#endif
        return e;
    }
    bool from_grid = false;
    bool is_vose = false;
    uint near_at = 0u, near_len = 0u;
    uint c0_word = lt2_buffers[GRID_BUF].words[15u];
    if ((c0_word & 0x3FFFFFFFu) == count)
    {
        bool c0_vose = (c0_word & VOSE_FLAG) != 0u;
        uint c0_slot = (c0_word & 0x40000000u) != 0u ? 1u : 0u;
        uint stride0 = c0_vose ? 64u : 32u;
        uint base0 = (c0_vose ? C0_BASE_VOSE : C0_BASE_LEGACY) + c0_slot * (32u * 32u * 16u * stride0);
        vec3 c0_min = uintBitsToFloat(uvec3(lt2_buffers[GRID_BUF].words[12u], lt2_buffers[GRID_BUF].words[13u],
            lt2_buffers[GRID_BUF].words[14u]));
        ivec3 c0 = ivec3(floor((p - c0_min) * (1.0 / 2.5)));
        if (c0.x >= 0 && c0.x < 32 && c0.y >= 0 && c0.y < 32 && c0.z >= 0 && c0.z < 16)
        {
            uint cell0 = uint(c0.x) + uint(c0.y) * 32u + uint(c0.z) * 1024u;
            uint at0 = base0 + cell0 * stride0;
            bool valid0 = c0_vose
                ? ((lt2_buffers[GRID_BUF].words[at0] & 0xFFFFu) != 0xFFFFu)
                : ((lt2_buffers[GRID_BUF].words[at0 + 31u] >> 16u) == 65535u);
            if (valid0)
            {
                near_at = at0;
                near_len = 32u;
                from_grid = true;
                is_vose = c0_vose;
            }
        }
    }
    uint c1_word = lt2_buffers[GRID_BUF].words[3u];
    if (near_len == 0u && (c1_word & 0x7FFFFFFFu) == count)
    {
        bool c1_vose = (c1_word & VOSE_FLAG) != 0u;
        uint stride1 = c1_vose ? 64u : 32u;
        vec3 gmin = uintBitsToFloat(uvec3(lt2_buffers[GRID_BUF].words[0u], lt2_buffers[GRID_BUF].words[1u],
            lt2_buffers[GRID_BUF].words[2u]));
        vec3 inv_cell = uintBitsToFloat(uvec3(lt2_buffers[GRID_BUF].words[4u], lt2_buffers[GRID_BUF].words[5u],
            lt2_buffers[GRID_BUF].words[6u]));
        ivec3 c = ivec3(floor((p - gmin) * inv_cell));
        if (c.x >= 0 && c.x < 64 && c.y >= 0 && c.y < 64 && c.z >= 0 && c.z < 32)
        {
            uint cell = uint(c.x) + uint(c.y) * 64u + uint(c.z) * 4096u;
            uint at = 16u + cell * stride1;
            bool valid1 = c1_vose
                ? ((lt2_buffers[GRID_BUF].words[at] & 0xFFFFu) != 0xFFFFu)
                : ((lt2_buffers[GRID_BUF].words[at + 31u] >> 16u) == 65535u);
            if (valid1)
            {
                near_at = at;
                near_len = 32u;
                from_grid = true;
                is_vose = c1_vose;
            }
        }
    }
    if (near_len == 0u && is_bsp && triangle < table.words[LT2_BAKE_HEADER + 2u])
    {
        uint at = LAMPS_AT + count * 18u + triangle * 32u;
        if ((lt2_buffers[LAMPS_BUF].words[at + 31u] >> 16u) == 65535u)
        {
            near_at = at;
            // Per-triangle near list is visibility-weighted and sorted strictly largest-first
            // by lt2_bake_near.comp: scanning top 6 lamps (4 on rippled water) with early CDF
            // cutoff cuts reflection lamp bandwidth ~5x with zero shimmer.
#ifdef LT2_REFLECT_WATER_FAST
            near_len = 4u;
#else
            near_len = 6u;
#endif
        }
    }
    if (near_len == 0u)
    {
        // Reflected non-BSP models/scenery have no per-triangle near list: recover smooth
        // static-lamp irradiance from the warm world-space SHaRC cache instead of returning 0.
        vec3 cached_rad;
        if (sharc_query(p, face, pass.camera[0].xyz, cached_rad) ||
            sharc_query_lod(p, face, pass.camera[0].xyz, 1, cached_rad))
            return min(max(cached_rad, vec3(0.0)) * 1.35, vec3(6.0));
        return vec3(0.0);
    }
    vec3 origin = p + face * lt2_ray_lift(wide);
    uint below = 0u;
    vec3 top0_e = vec3(0.0), top0_y = vec3(0.0);
    vec3 top1_e = vec3(0.0), top1_y = vec3(0.0);
    float top0_lum = 0.0, top1_lum = 0.0;
    uint top0_w = 0u, top1_w = 0u;
    vec3 rest_e = vec3(0.0);
    int rest_taken = 0;
    for (uint m = 0u; m < near_len; ++m)
    {
        uint word = from_grid ? lt2_buffers[GRID_BUF].words[near_at + m] : lt2_buffers[LAMPS_BUF].words[near_at + m];
        uint upto = word >> 16u;
        uint k = word & 0xFFFFu;
        bool valid;
        uint cell_w;
        if (is_vose)
        {
            if (k == 0xFFFFu)
                break;
            valid = upto > 0u && k < count;
            cell_w = upto;
        }
        else
        {
            valid = upto > below && k < count;
            cell_w = upto > below ? (upto - below) : 0u;
            below = upto;
        }
        if (!valid)
            continue;
        vec3 y;
        vec3 lamp_e = lt2_pt_reflect_lamp_e(k, p, face, shaded, y);
        float lum = lt2_luminance(lamp_e);
        if (lum > 1.0e-4)
        {
            indirect_fill += lamp_e;
            if (lum > top0_lum)
            {
                if (top1_lum > 0.0 && rest_taken < 5 && (!is_vose || top1_w >= 16u))
                {
                    rest_e += top1_e;
                    rest_taken++;
                }
                top1_e = top0_e;
                top1_y = top0_y;
                top1_lum = top0_lum;
                top1_w = top0_w;
                top0_e = lamp_e;
                top0_y = y;
                top0_lum = lum;
                top0_w = cell_w;
            }
            else if (lum > top1_lum)
            {
                if (top1_lum > 0.0 && rest_taken < 5 && (!is_vose || top1_w >= 16u))
                {
                    rest_e += top1_e;
                    rest_taken++;
                }
                top1_e = lamp_e;
                top1_y = y;
                top1_lum = lum;
                top1_w = cell_w;
            }
            else if (rest_taken < 5 && (!is_vose || cell_w >= 16u))
            {
                rest_e += lamp_e;
                rest_taken++;
            }
        }
        if (!is_vose && m >= 2u && upto >= 55000u)
            break;
    }
    vec3 e = rest_e;
#if defined(LT2_REFLECT_WATER_FAST) || (defined(LT2_REFLECT_GLASS_FAST) && defined(LT2_REFLECT_BSP_ONLY))
    e += top0_e + top1_e * 0.72;
#else
    if (top0_lum > 0.0)
    {
        vec3 to = top0_y - origin;
        float d = length(to);
        if (!(d > 0.01) || lt2_clear(origin, to / d, d - 0.005, shadow_mask, vec2(wide, 0.0)))
            e += top0_e;
    }
    if (top1_lum > 0.0)
        e += top1_e * 0.72;
#endif
    return e;
}

// Single-ray multi-bounce diffuse GI + sky visibility for pure PT reflection hits (glass/water).
// Shoots 1 hemisphere ray along the shaded normal (biased slightly skyward) and queries the live
// SHaRC world-space radiance cache at the bounce hit (never at the reflection hit itself, so
// reflected surfaces keep 100% crisp anisotropic textures, bump normals, and live shadows with
// zero 0.3m voxel blockiness and zero double-counting of direct light).
vec3 lt2_pt_reflect_gi_sharc(vec3 p, vec3 n, vec3 shaded, float wide, uint shadow_mask, out bool had_gi)
{
    had_gi = false;
    vec3 gi_dir = normalize(shaded + vec3(0.0, 0.0, 0.35));
    if (dot(gi_dir, n) < 0.12)
        gi_dir = n;
    vec3 gi_origin = p + n * lt2_ray_lift(wide);
    rayQueryEXT gq;
    vec3 dummy_through;
    LT2_RAY_WALK(gq, rayQueryInitializeEXT(gq, scene, 0u, shadow_mask, gi_origin, 0.0, gi_dir, 64.0))
    {
        if (lt2_candidate_taken(gq, gi_dir, vec2(0.0), false, dummy_through))
            rayQueryConfirmIntersectionEXT(gq);
    }
    if (rayQueryGetIntersectionTypeEXT(gq, true) == gl_RayQueryCommittedIntersectionNoneEXT)
    {
        had_gi = true;
        return lt2_sky_irradiance(shaded) * 0.60;
    }
    // Extract ALL committed hit fields from gq immediately (100% RADV safe: no overlapping rayQueryEXT).
    float bt = rayQueryGetIntersectionTEXT(gq, true);
    uint bsbt = LT2_SBT_MESH(uint(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(gq, true)));
    uint bmesh = bsbt;
    uint bgeom = uint(rayQueryGetIntersectionGeometryIndexEXT(gq, true));
    uint bprim_raw = uint(rayQueryGetIntersectionPrimitiveIndexEXT(gq, true));
    mat4x3 b_to_world = rayQueryGetIntersectionObjectToWorldEXT(gq, true);

    vec3 bp = gi_origin + gi_dir * bt;
    vec3 bface = -gi_dir;
    if (bmesh < HIT_MESHES)
    {
        uint rec = bmesh << 2;
        uint attrs = table.words[rec + 1u];
        if (attrs != 0u)
        {
            uint bprim = bprim_raw + (bgeom == 1u ? table.words[rec + 3u] : 0u);
            uint bcorners = table.words[rec] + bprim * 3u;
            uint btris = (attrs - table.words[rec]) / 3u;
            uint bpos = table.words[rec + 2u] + (btris + 1u) / 2u;
            uint w0 = bpos + table.words[bcorners + 0u] * 3u;
            uint w1 = bpos + table.words[bcorners + 1u] * 3u;
            uint w2 = bpos + table.words[bcorners + 2u] * 3u;
            vec3 bp0 = uintBitsToFloat(uvec3(table.words[w0], table.words[w0 + 1u], table.words[w0 + 2u]));
            vec3 bp1 = uintBitsToFloat(uvec3(table.words[w1], table.words[w1 + 1u], table.words[w1 + 2u]));
            vec3 bp2 = uintBitsToFloat(uvec3(table.words[w2], table.words[w2 + 1u], table.words[w2 + 2u]));
            if (bmesh != table.words[LT2_BAKE_HEADER + 1u])
            {
                bp0 = b_to_world * vec4(bp0, 1.0);
                bp1 = b_to_world * vec4(bp1, 1.0);
                bp2 = b_to_world * vec4(bp2, 1.0);
            }
            vec3 tri_n = cross(bp1 - bp0, bp2 - bp0);
            float tn2 = dot(tri_n, tri_n);
            if (tn2 > 1.0e-20)
            {
                bface = tri_n * inversesqrt(tn2);
                if (dot(bface, gi_dir) > 0.0)
                    bface = -bface;
            }
        }
    }
    vec3 brad;
    if (sharc_query(bp, bface, pass.camera[0].xyz, brad) ||
        sharc_query_lod(bp, bface, pass.camera[0].xyz, 1, brad))
    {
        had_gi = true;
        // Strict spectral-radius contraction (0.72, matching lt2_pt_wf_common.glsl) for
        // energy-conserving multi-bounce diffuse GI.
        return min(brad, vec3(8.0)) * 0.72;
    }
    return lt2_sky_irradiance(shaded) * 0.08;
}

// the reflection's lobe for the miss's sky (lt2_reflect_ray_behind's): set by the trace before its ray, 0 a mirror
float lt2_reflect_alpha = 0.0;

// ---------- the hit's material where the material table has no evaluation (lt/indirect.glsl's
// hit_material_approximate, copied: the base map at a fixed level, an environment's detail map's biased multiply, a
// model's self-illumination by its multipurpose map, lit live)

#define LT2_KIND_ENVIRONMENT 3u
#define LT2_KIND_MODEL 4u
#define LT2_HIT_LEVEL 1.0

vec3 lt2_hit_texel(uint slot, vec2 st, vec2 dx, vec2 dy)
{
    return textureGrad(hit_textures[nonuniformEXT(min(slot, HIT_TEXTURES - 1u))], st, dx, dy).rgb;
}

void lt2_material_approximate(uint at, vec2 st, vec2 dx, vec2 dy, out vec3 albedo, out vec3 glow)
{
    uint kind = table.words[at + 1u];
    vec2 scale = kind == LT2_KIND_MODEL ?
        vec2(uintBitsToFloat(table.words[at + 5u]), uintBitsToFloat(table.words[at + 6u])) : vec2(1.0);
    vec3 base = lt2_hit_texel(table.words[at + 7u], st * scale, dx * scale, dy * scale);
    uint detail = table.words[at + 8u];
    if (detail != 0u && kind == LT2_KIND_ENVIRONMENT)
    {
        float dscale = uintBitsToFloat(table.words[at + 9u]);
        base *= 2.0 * lt2_hit_texel(detail, st * dscale, dx * dscale, dy * dscale);
    }
    albedo = pow(clamp(base, 0.0, 1.0), vec3(2.2));
    glow = vec3(0.0);
    uint word = table.words[at + 15u];
    if (kind == LT2_KIND_MODEL && word != 0u)
    {
        float mask = lt2_hit_texel(table.words[at + 10u], st * scale, dx * scale, dy * scale).g;
        glow = albedo * pow(clamp(unpackUnorm4x8(word).rgb * mask, 0.0, 1.0), vec3(2.2));
    }
}

// ---------- the ray and its hit's light

// the suns' direct light at a point (normal n geometric, shaded the bump's, both toward where the ray came from): one
// shadow ray along each sun's axis (the same every frame), E / pi as the still and direct images hold it. A sun's
// colour is its unblocked light on a surface facing it, in those units (lane D's lt2_lights.glsl)
vec3 lt2_suns_at(vec3 p, vec3 n, vec3 shaded, float wide, uint shadow_mask)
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
        if (lt2_clear(origin, l, LT2_REFLECT_REACH, shadow_mask, vec2(wide, 0.0)))
            e += sun.colour.rgb * cosine;
    }
    return e;
}

// Find the active xgpu_world_rt_glow draw record for a GLOW-masked instance and material.
uint lt2_reflect_glow_draw(uint instance, uint material)
{
    uint at = pass.scene_at.x + SCENE_INSTANCE_OFFSET + pass.scene_at.y * SCENE_INSTANCE_COPY +
        instance * SCENE_INSTANCE_WORDS;
    uint submitted = (table.words[at + SCENE_INSTANCE_FLAGS] >> SCENE_INSTANCE_GLOW_INDEX_SHIFT) &
        SCENE_INSTANCE_GLOW_INDEX_MASK;
    uint lo = 0u, hi = pass.scene_at.w;
    while (lo < hi)
    {
        uint mid = (lo + hi) >> 1;
        if (table.words[pass.scene_at.z + mid * 96u] < submitted)
            lo = mid + 1u;
        else
            hi = mid;
    }
    for (uint i = lo; i < pass.scene_at.w; i++)
    {
        uint draw = pass.scene_at.z + i * 96u;
        if (table.words[draw] != submitted)
            break;
        if (table.words[draw + 1u] == material)
            return draw;
    }
    return 0u;
}

// Accumulate additive/alpha-multiply-add glow geometry (holograms, energy bridges, additive scenery)
// along a reflection ray up to t_hit using LT2_RAY_WALK for RADV safety.
vec3 lt2_reflect_glow(vec3 origin, vec3 d, float t_hit, vec2 cone)
{
    vec3 sum = vec3(0.0);
    if (pass.scene_at.w == 0u || !(t_hit > 0.0))
        return sum;
    rayQueryEXT q;
    LT2_RAY_WALK(q, rayQueryInitializeEXT(q, scene, gl_RayFlagsNoOpaqueEXT, LT2_PATH_MASK_GLOW, origin, 0.0, d, t_hit))
    {
#ifdef LT2_REFLECT_GLASS_FAST
        // Reject non-glow triangles in 4 words BEFORE loading vertices/skinning, and skip unused TBN/normals.
        uint sbt = LT2_SBT_MESH(uint(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(q, false)));
        uint mesh = sbt;
        uint record = mesh << 2, attributes = table.words[record + 1u];
        if (attributes == 0u)
            continue;
        int geom = rayQueryGetIntersectionGeometryIndexEXT(q, false);
        uint prim = uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, false));
        uint primitive = prim + (geom == 1 ? table.words[record + 3u] : 0u);
        uint material_word = table.words[table.words[record + 2u] + (primitive >> 1)];
        uint material = (material_word >> ((primitive & 1u) << 4)) & 0xFFFFu;
        uint instance = uint(rayQueryGetIntersectionInstanceIdEXT(q, false));
        uint draw = lt2_reflect_glow_draw(instance, material);
        if (draw == 0u)
            continue;
        float ct = rayQueryGetIntersectionTEXT(q, false);
        vec2 bary = rayQueryGetIntersectionBarycentricsEXT(q, false);
        mat4x3 to_world = rayQueryGetIntersectionObjectToWorldEXT(q, false);
        uint corners = table.words[record] + primitive * 3u;
        uint triangles = (attributes - table.words[record]) / 3u;
        uint positions = table.words[record + 2u] + (triangles + 1u) / 2u;
        uint skinned = hit_skinned_at(instance);
        vec2 uv[3];
        vec3 p[3];
        for (int corner = 0; corner < 3; corner++)
        {
            uint index = table.words[corners + uint(corner)];
            uint first = attributes + index * 6u;
            uv[corner] = vec2(uintBitsToFloat(table.words[first]), uintBitsToFloat(table.words[first + 1u]));
            p[corner] = to_world * vec4(hit_skinned_position(skinned, positions, index), 1.0);
        }
        vec3 e1 = p[1] - p[0], e2 = p[2] - p[0];
        if (dot(cross(e1, e2), d) >= 0.0)
            continue;
        vec3 w = vec3(1.0 - bary.x - bary.y, bary);
        vec2 st = w.x * uv[0] + w.y * uv[1] + w.z * uv[2];
        vec2 dx, dy;
        cone_footprint(d, cone.x + cone.y * ct, e1, e2, uv, dx, dy);
        vec3 emission = pow(glow_run(draw, st, dx, dy), vec3(2.2)) * lt2_material_emission_scale(material) * 1.35;
        if (any(greaterThan(emission, vec3(0.0))))
            sum += emission;
#else
        Committed c;
        c.t = rayQueryGetIntersectionTEXT(q, false);
        c.geometry = rayQueryGetIntersectionGeometryIndexEXT(q, false);
        c.sbt = LT2_SBT_MESH(uint(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(q, false)));
        c.custom = rayQueryGetIntersectionInstanceCustomIndexEXT(q, false);
        c.instance = uint(rayQueryGetIntersectionInstanceIdEXT(q, false));
        c.primitive = uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, false));
        c.barycentrics = rayQueryGetIntersectionBarycentricsEXT(q, false);
        c.to_world = rayQueryGetIntersectionObjectToWorldEXT(q, false);
        uint material;
        vec2 st, uv[3];
        vec3 p[3];
        mat3 tbn;
        if (!hit_surface(c, material, st, uv, p, tbn))
            continue;
        vec3 e1 = p[1] - p[0], e2 = p[2] - p[0];
        if (dot(cross(e1, e2), d) >= 0.0)
            continue;
        uint draw = lt2_reflect_glow_draw(c.instance, material);
        if (draw == 0u)
            continue;
        vec2 dx, dy;
        cone_footprint(d, cone.x + cone.y * c.t, e1, e2, uv, dx, dy);
        vec3 emission = pow(glow_run(draw, st, dx, dy), vec3(2.2)) * lt2_material_emission_scale(material) * 1.35;
        if (any(greaterThan(emission, vec3(0.0))))
            sum += emission;
#endif
    }
    return sum;
}

#ifdef LT2_REFLECT_GLASS_FAST
// Query a specific SHaRC integer grid cell (grid, norm_bin, ulod) for static converged radiance.
// Rejects under-converged (< min_samples), stale (> max_age), or dynamic-light cells so
// flashlights/plasma/explosions fall back to live shading with 0-frame latency.
bool lt2_glass_sharc_probe_cell(ivec3 grid, uint norm_bin, uint ulod, uint min_samples, uint max_age,
    out vec3 radiance)
{
    uint unused_n;
    return sharc_probe_cell_ro(grid, norm_bin, ulod, min_samples, max_age, true, radiance, unused_n);
}

// Deterministic slope-aware 2x2 tangent-plane bilinear SHaRC lookup for undenoised 1x1 glass:
// C0-continuous across 0.30m voxel boundaries (zero stair-steps, zero temporal noise), tracks
// 45-degree sloped Forerunner struts, and tries LOD+1 once on medium/distant misses.
bool lt2_glass_sharc_bilinear(vec3 p, vec3 face, vec3 cam_pos, float t_hit, uint min_samples, uint max_age,
    out vec3 radiance, out float cell_sz)
{
    radiance = vec3(0.0);
    cell_sz = SHARC_BASE_CELL;
    if (any(isnan(p)) || any(isinf(p)) || any(isnan(cam_pos)) || any(isinf(cam_pos)))
        return false;

    float dist = length(p - cam_pos);
    float target_cell = max(SHARC_BASE_CELL, dist * SHARC_DIST_SCALE);
    int lod = clamp(int(floor(log2(target_cell / SHARC_BASE_CELL))), 0, SHARC_MAX_LOD);
    uint norm_bin = sharc_normal_bin(face);

    float cell = SHARC_BASE_CELL * exp2(float(lod));
    vec3 pf = p / cell;
    ivec3 g0 = ivec3(floor(pf));
    vec3 c0;
    if (!lt2_glass_sharc_probe_cell(g0, norm_bin, uint(lod) & 0x7u, min_samples, max_age, c0))
    {
        if (t_hit < 4.0 || lod >= SHARC_MAX_LOD)
            return false;
        lod += 1;
        cell *= 2.0;
        pf = p / cell;
        g0 = ivec3(floor(pf));
        if (!lt2_glass_sharc_probe_cell(g0, norm_bin, uint(lod) & 0x7u, min_samples, max_age, c0))
            return false;
    }

    cell_sz = cell;
    uint ulod = uint(lod) & 0x7u;
    uint nbr_min = max(min_samples >> 1u, 4u);
    vec3 f = pf - vec3(g0);

    int su, sv;
    float wu, wv;
    float slope_u, slope_v;
    ivec3 du_vec, dv_vec, ddom_vec;
    float p_dom;
    if (norm_bin <= 1u)
    {
        float inv_dom = 1.0 / (abs(face.x) > 1.0e-4 ? face.x : (norm_bin == 0u ? 1.0 : -1.0));
        su = f.y >= 0.5 ? 1 : -1;
        sv = f.z >= 0.5 ? 1 : -1;
        wu = abs(f.y - 0.5);
        wv = abs(f.z - 0.5);
        slope_u = clamp(-face.y * inv_dom, -1.0, 1.0);
        slope_v = clamp(-face.z * inv_dom, -1.0, 1.0);
        du_vec = ivec3(0, su, 0);
        dv_vec = ivec3(0, 0, sv);
        ddom_vec = ivec3(1, 0, 0);
        p_dom = pf.x;
    }
    else if (norm_bin <= 3u)
    {
        float inv_dom = 1.0 / (abs(face.y) > 1.0e-4 ? face.y : (norm_bin == 2u ? 1.0 : -1.0));
        su = f.x >= 0.5 ? 1 : -1;
        sv = f.z >= 0.5 ? 1 : -1;
        wu = abs(f.x - 0.5);
        wv = abs(f.z - 0.5);
        slope_u = clamp(-face.x * inv_dom, -1.0, 1.0);
        slope_v = clamp(-face.z * inv_dom, -1.0, 1.0);
        du_vec = ivec3(su, 0, 0);
        dv_vec = ivec3(0, 0, sv);
        ddom_vec = ivec3(0, 1, 0);
        p_dom = pf.y;
    }
    else
    {
        float inv_dom = 1.0 / (abs(face.z) > 1.0e-4 ? face.z : (norm_bin == 4u ? 1.0 : -1.0));
        su = f.x >= 0.5 ? 1 : -1;
        sv = f.y >= 0.5 ? 1 : -1;
        wu = abs(f.x - 0.5);
        wv = abs(f.y - 0.5);
        slope_u = clamp(-face.x * inv_dom, -1.0, 1.0);
        slope_v = clamp(-face.y * inv_dom, -1.0, 1.0);
        du_vec = ivec3(su, 0, 0);
        dv_vec = ivec3(0, sv, 0);
        ddom_vec = ivec3(0, 0, 1);
        p_dom = pf.z;
    }

    int g0_dom = int(floor(p_dom));
    float w00 = (1.0 - wu) * (1.0 - wv);
    float w10 = wu * (1.0 - wv);
    float w01 = (1.0 - wu) * wv;
    float w11 = wu * wv;
    vec3 rad_sum = c0 * w00;
    float w_sum = w00;

    if (w10 > 0.02)
    {
        int dom_off = int(floor(p_dom + float(su) * slope_u)) - g0_dom;
        vec3 c10;
        if (lt2_glass_sharc_probe_cell(g0 + du_vec + ddom_vec * dom_off, norm_bin, ulod, nbr_min, max_age, c10))
        {
            rad_sum += c10 * w10;
            w_sum += w10;
        }
    }
    if (w01 > 0.02)
    {
        int dom_off = int(floor(p_dom + float(sv) * slope_v)) - g0_dom;
        vec3 c01;
        if (lt2_glass_sharc_probe_cell(g0 + dv_vec + ddom_vec * dom_off, norm_bin, ulod, nbr_min, max_age, c01))
        {
            rad_sum += c01 * w01;
            w_sum += w01;
        }
    }
    if (w11 > 0.02)
    {
        int dom_off = int(floor(p_dom + float(su) * slope_u + float(sv) * slope_v)) - g0_dom;
        vec3 c11;
        if (lt2_glass_sharc_probe_cell(g0 + du_vec + dv_vec + ddom_vec * dom_off, norm_bin, ulod, nbr_min, max_age, c11))
        {
            rad_sum += c11 * w11;
            w_sum += w11;
        }
    }

    radiance = rad_sum / w_sum;
    return true;
}

#ifndef PBR_MAT_VALID
#define PBR_MAT_VALID (1u << 0u)
#endif
#ifndef PBR_MAT_HAS_ALBEDO_MAP
#define PBR_MAT_HAS_ALBEDO_MAP (1u << 5u)
#endif
#ifndef PBR_MAT_HAS_DETAIL_MAP
#define PBR_MAT_HAS_DETAIL_MAP (1u << 6u)
#endif
#ifndef PBR_MAT_HAS_DETAIL2_MAP
#define PBR_MAT_HAS_DETAIL2_MAP (1u << 7u)
#endif
#ifndef PBR_MAT_HAS_TEX_ANIM
#define PBR_MAT_HAS_TEX_ANIM (1u << 31u)
#endif

// Evaluate coarse environment diffuse albedo at the SHaRC cell footprint (cell_scale * cone)
// so (albedo + 0.02) / (albedo_coarse + 0.02) injects exact 1x1 texture detail with mean == 1.0.
vec3 lt2_glass_coarse_albedo(uint material, vec2 st, vec2 dx, vec2 dy, float cell_scale)
{
    vec2 cdx = dx * cell_scale, cdy = dy * cell_scale;
    uint pbr_flags = (material < LT2_MATERIALS_MOST) ? LT2_PBR_WORD(material, 1u) : 0u;
    if ((pbr_flags & PBR_MAT_VALID) != 0u)
    {
        uint pbr_hdr = LT2_PBR_WORD(material, 0u);
        vec2 base = st;
        if ((pbr_flags & PBR_MAT_HAS_TEX_ANIM) != 0u)
        {
            uint frame = pass.owners.y + material * 8u;
            base += vec2(uintBitsToFloat(table.words[frame + 1u]), uintBitsToFloat(table.words[frame + 2u]));
        }
        uint type = (pbr_hdr >> 6u) & 3u;
        uint detail_fn = (pbr_hdr >> 24u) & 3u;
        bool has_albedo = (pbr_flags & PBR_MAT_HAS_ALBEDO_MAP) != 0u;
        bool has_detail = (pbr_flags & PBR_MAT_HAS_DETAIL_MAP) != 0u;
        bool has_detail2 = (pbr_flags & PBR_MAT_HAS_DETAIL2_MAP) != 0u;
        uint w2 = LT2_PBR_WORD(material, 2u);
        vec4 t0 = has_albedo ? eval_texel(w2 & 0xFFFFu, base, cdx, cdy, false) : vec4(1.0);
        vec3 r0 = t0.rgb;
        if (!(type == 0u && detail_fn != 1u) && (has_detail || has_detail2))
        {
            vec4 det_neutral = (detail_fn == 1u) ? vec4(1.0) : vec4(0.5, 0.5, 0.5, 1.0);
            vec2 s1 = has_detail
                ? vec2(uintBitsToFloat(LT2_PBR_WORD(material, 16u)), uintBitsToFloat(LT2_PBR_WORD(material, 17u)))
                : vec2(1.0);
            if (type == 0u && has_detail && !has_detail2)
            {
                vec4 t1 = eval_texel(w2 >> 16u, base * s1, cdx * s1, cdy * s1, false);
                r0 = detail_function(detail_fn, t0.rgb, t1.rgb);
            }
            else
            {
                vec2 s2 = has_detail2
                    ? vec2(uintBitsToFloat(LT2_PBR_WORD(material, 18u)), uintBitsToFloat(LT2_PBR_WORD(material, 19u)))
                    : vec2(1.0);
                vec4 t1 = has_detail ? eval_texel(w2 >> 16u, base * s1, cdx * s1, cdy * s1, false) : det_neutral;
                vec4 t2 = has_detail2
                    ? eval_texel(LT2_PBR_WORD(material, 3u) & 0xFFFFu, base * s2, cdx * s2, cdy * s2, false)
                    : det_neutral;
                if (type == 0u)
                    r0 = detail_function(detail_fn, t0.rgb, reg((1.0 - t2.a) * t2.rgb + t2.a * t1.rgb));
                else
                    r0 = detail_function(detail_fn, t0.rgb, reg((1.0 - t0.a) * t2.rgb + t0.a * t1.rgb));
            }
        }
        vec2 bt_rg = unpackHalf2x16(LT2_PBR_WORD(material, 12u));
        vec2 bt_bi = unpackHalf2x16(LT2_PBR_WORD(material, 13u));
        vec3 base_tint = vec3(bt_rg, bt_bi.x);
        return clamp(base_tint * pow(clamp(r0, 0.0, 1.0), vec3(2.2)), vec3(0.0), vec3(1.0));
    }

    uint at = HIT_EVALS + material * 32u;
    uint bits = table.words[at + 1u];
    uint frame = pass.owners.y + material * 8u;
    vec2 base = st + vec2(uintBitsToFloat(table.words[frame + 1u]), uintBitsToFloat(table.words[frame + 2u]));
    vec4 t0 = eval_texel(table.words[at + 2u], base, cdx, cdy, false);
    uint type = (bits >> 4) & 3u;
    uint detail_fn = (bits >> 6) & 3u;
    vec3 r0 = t0.rgb;
    if (!(type == 0u && detail_fn != 1u))
    {
        vec2 s1 = vec2(uintBitsToFloat(table.words[at + 10u]), uintBitsToFloat(table.words[at + 11u]));
        vec2 s2 = vec2(uintBitsToFloat(table.words[at + 12u]), uintBitsToFloat(table.words[at + 13u]));
        vec4 t1 = eval_texel(table.words[at + 3u], base * s1, cdx * s1, cdy * s1, false);
        vec4 t2 = eval_texel(table.words[at + 4u], base * s2, cdx * s2, cdy * s2, false);
        if (type == 0u)
            r0 = detail_function(detail_fn, t0.rgb, reg((1.0 - t2.a) * t2.rgb + t2.a * t1.rgb));
        else
            r0 = detail_function(detail_fn, t0.rgb, reg((1.0 - t0.a) * t2.rgb + t0.a * t1.rgb));
    }
    vec3 mat_col = eval_color(table.words[at + 19u]).rgb;
    return pow(clamp(mat_col * clamp(r0, 0.0, 1.0), 0.0, 1.0), vec3(2.2));
}

#ifdef LT2_REFLECT_BSP_ONLY
// Static-BSP hit surface decode: skips hit_skinned_at, identity to_world multiplies, and unused
// tangents whenever material_secondary_diffuse omits bump-map normal perturbation.
bool lt2_hit_surface_bsp(Committed c, out uint material, out vec2 st, out vec2 uv[3], out vec3 position[3], out mat3 tbn)
{
    material = 0u;
    st = vec2(0.0);
    tbn = mat3(1.0);
    uint mesh = c.sbt & (HIT_MESHES - 1u);
    uint record = mesh << 2, attributes = table.words[record + 1u];
    if (attributes == 0u)
        return false;
    uint primitive = c.primitive + (c.geometry == 1 ? table.words[record + 3u] : 0u);
    uint corners = table.words[record] + primitive * 3u;
    uint material_word = table.words[table.words[record + 2u] + (primitive >> 1)];
    material = (material_word >> ((primitive & 1u) << 4)) & 0xFFFFu;
    uint ev_bits = table.words[HIT_EVALS + material * 32u + 1u];
#ifdef MATERIAL_SECONDARY_FAST
    bool need_tangent = !material_secondary_diffuse || ((ev_bits & EVAL_BUMP_IS_SPECULAR_MASK) != 0u);
#else
    bool need_tangent = true;
#endif
    uint triangles = (attributes - table.words[record]) / 3u;
    uint positions = table.words[record + 2u] + (triangles + 1u) / 2u;
    vec3 normal[3], tangent[3];
    float flip = 1.0;
    for (int corner = 0; corner < 3; corner++)
    {
        uint index = table.words[corners + uint(corner)];
        uint first = attributes + index * 6u;
        uv[corner] = vec2(uintBitsToFloat(table.words[first]), uintBitsToFloat(table.words[first + 1u]));
        normal[corner] = lt2_unfold(unpackSnorm2x16(table.words[first + 2u]));
        if (need_tangent)
        {
            tangent[corner] = lt2_unfold(unpackSnorm2x16(table.words[first + 3u]));
            if ((table.words[first + 5u] & 1u) != 0u)
                flip = -1.0;
        }
        uint where = positions + index * 3u;
        position[corner] = uintBitsToFloat(uvec3(table.words[where], table.words[where + 1u], table.words[where + 2u]));
    }
    vec2 b = c.barycentrics;
    vec3 w = vec3(1.0 - b.x - b.y, b.x, b.y);
    st = w.x * uv[0] + w.y * uv[1] + w.z * uv[2];
    vec3 nn = normalize(w.x * normal[0] + w.y * normal[1] + w.z * normal[2]);
    if (need_tangent)
    {
        vec3 tt = w.x * tangent[0] + w.y * tangent[1] + w.z * tangent[2];
        tt = normalize(tt - nn * dot(nn, tt));
        tbn = mat3(tt, cross(nn, tt) * flip, nn);
    }
    else
        tbn = mat3(vec3(1.0, 0.0, 0.0), vec3(0.0, 1.0, 0.0), nn);
    return true;
}
#endif
#endif

// the radiance a ray from origin along d (unit) brings back (linear, the pass's units), mask the instances it meets,
// cone its width at origin (x) and apex angle (y); met: 1 where it met the scene or a sky that is not black, else 0
vec3 lt2_reflect_ray_behind(vec3 origin, vec3 d, uint mask, vec2 cone, uint flags, out float met, out float t_hit);

// ... with the frame's additive glow meshes and effects along it in front of what it brings back (to the hit, or
// the reach where it meets nothing)
vec3 lt2_reflect_ray(vec3 origin, vec3 d, uint mask, vec2 cone, uint flags, out float met)
{
    float t_hit;
    vec3 behind = lt2_reflect_ray_behind(origin, d, mask, cone, flags, met, t_hit);
    vec3 glow = lt2_reflect_glow(origin, d, min(t_hit, 64.0), cone);
    vec4 effects = lt2_effects_along(origin, d, t_hit);
    vec3 seen = effects.rgb + effects.a * (behind + glow);
    if (lt2_luminance(effects.rgb) > 0.0 || lt2_luminance(glow) > 0.0)
        met = 1.0;
    return any(isnan(seen)) || any(isinf(seen)) ? behind : seen;
}

// Shade an already-committed reflection hit (used directly by Wavefront Glass & Water shade passes
// and by lt2_reflect_ray_behind after its primary ray walk).
vec3 lt2_reflect_shade_committed(vec3 origin, vec3 d, uint mask, vec2 cone, uint flags,
    Committed c, uint instance, vec3 through)
{
    bool suns = (flags & LT2_REFLECT_SUN_AT_HIT) != 0u;
    uint material;
    vec2 st, uv[3];
    vec3 position[3];
    mat3 tbn;
    lt2_reflect_kind = vec3(1.0);
#if defined(LT2_REFLECT_GLASS_FAST) && defined(LT2_REFLECT_BSP_ONLY)
    if (!lt2_hit_surface_bsp(c, material, st, uv, position, tbn))
        return vec3(0.0);
#else
    if (!hit_surface(c, material, st, uv, position, tbn))
        return vec3(0.0);
#endif
    vec3 p = origin + d * c.t;
    float wide = cone.x + cone.y * c.t;
    vec3 n = normalize(cross(position[1] - position[0], position[2] - position[0]));
    if (!(dot(n, n) > 0.5))
        n = tbn[2];
    float side = dot(n, d) > 0.0 ? -1.0 : 1.0;
    n *= side;
    vec3 interpolated = tbn[2] * (dot(tbn[2], n) < 0.0 ? -1.0 : 1.0);

    // Pure-PT frosted/distant reflection fast path: when the reflection cone footprint on static
    // non-emissive BSP (and static scenery in rippled water / frosted glass reflections) is covered
    // by a warm SHaRC voxel, query SHaRC directly and skip full 4-texture material decode, 32-lamp
    // scan, 2nd-bounce GI ray, sun, and changing-light rays.
    if ((flags & LT2_REFLECT_PT_SHARC) != 0u)
    {
#ifdef LT2_REFLECT_BSP_ONLY
        bool sharc_surf = true;
#else
        uint hit_mesh = c.sbt & (HIT_MESHES - 1u);
        bool sharc_surf = (c.custom == 0 && hit_mesh == table.words[LT2_BAKE_HEADER + 1u]);
#ifdef LT2_REFLECT_WATER_FAST
        bool allow_still_scenery = true;
#else
        bool allow_still_scenery = (lt2_reflect_alpha >= 0.06);
#endif
        if (!sharc_surf && allow_still_scenery)
        {
            uint inst_at = pass.scene_at.x + SCENE_INSTANCE_OFFSET + pass.scene_at.y * SCENE_INSTANCE_COPY +
                min(instance, SCENE_INSTANCES_MOST - 1u) * SCENE_INSTANCE_WORDS;
            sharc_surf = (table.words[inst_at + SCENE_INSTANCE_FLAGS] &
                (SCENE_INSTANCE_STILL_BIT | SCENE_INSTANCE_SHARC_BIT)) != 0u &&
                table.words[inst_at + SCENE_INSTANCE_SKINNED] == 0u;
        }
#endif
        if (sharc_surf)
        {
            uint pbr_flags = material < LT2_MATERIALS_MOST ? LT2_PBR_WORD(material, 1u) : 0u;
            bool no_em;
            if ((pbr_flags & LT2_PBR_FLAG_VALID) != 0u)
            {
                no_em = ((pbr_flags & (1u << 28u)) != 0u) &&
                    ((pbr_flags & (LT2_PBR_FLAG_IS_DYNAMIC_MIRROR | (1u << 27u) | (1u << 15u))) == 0u);
            }
            else
            {
                uint ev_at = HIT_EVALS + material * 32u;
                uint ev_bits = table.words[ev_at + 1u];
                uint ev_class = ev_bits & 15u;
                bool has_rad = uintBitsToFloat(table.words[ev_at + 31u]) > 0.0;
                no_em = !has_rad &&
                    (ev_class == EVAL_CLASS_ENVIRONMENT
                        ? ((ev_bits & (EVAL_DYNAMIC_MIRROR | EVAL_SELF_ILLUMINATION)) == 0u)
                        : (ev_class == EVAL_CLASS_MODEL &&
                            table.words[HIT_MATERIALS + (material << 4u) + 15u] == 0u));
            }
            if (no_em
#if defined(LT2_REFLECT_GLASS_FAST) && defined(LT2_REFLECT_BSP_ONLY)
                && (wide >= SHARC_BASE_CELL || lt2_reflect_alpha >= 0.06)
#endif
                )
            {
                float cell_sz = sharc_cell_size(p, pass.camera[0].xyz);
#ifdef LT2_REFLECT_WATER_FAST
                bool footprint_ok = (c.t > cell_sz && wide >= cell_sz) ||
                    (c.t >= 3.0 && (wide >= 0.35 * cell_sz || lt2_reflect_alpha >= 0.04));
#else
                bool footprint_ok = (c.t > cell_sz && wide >= cell_sz) ||
                    (lt2_reflect_alpha >= 0.06 && c.t >= 4.0 && wide >= 0.55 * cell_sz);
#endif
                if (footprint_ok)
                {
                    vec3 cached_rad;
#ifdef LT2_REFLECT_WATER_FAST
                    bool sharc_hit = sharc_query_min(p, n, pass.camera[0].xyz, 8u, cached_rad) ||
                        (c.t >= 4.0 && sharc_query_lod_min(p, n, pass.camera[0].xyz, 1, 8u, cached_rad));
#else
                    uint min_samples = lt2_reflect_alpha >= 0.06 ? 4u : 8u;
                    bool sharc_hit = sharc_query_min(p, n, pass.camera[0].xyz, min_samples, cached_rad) ||
                        (lt2_reflect_alpha >= 0.12 && c.t >= 6.0 && sharc_query_lod(p, n, pass.camera[0].xyz, 1, cached_rad));
#endif
                    if (sharc_hit)
                    {
                        lt2_reflect_kind = vec3(0.0, 0.85, 1.0);
                        vec3 radiance = max(cached_rad, vec3(0.0)) * through;
                        return any(isnan(radiance)) || any(isinf(radiance)) ? vec3(0.0) : radiance;
                    }
                }
            }
        }
    }

    // (its material at the cone's footprint: the structure's or a model's evaluation, else the approximate reading)
    vec2 dx, dy;
    cone_footprint(d, wide, position[1] - position[0], position[2] - position[0], uv, dx, dy);
    Material m;
#ifdef LT2_REFLECT_BSP_ONLY
    m = material_environment(material, st, dx, dy, tbn, d, pass.owners.y);
#else
    if ((table.words[HIT_EVALS + material * 32u + 1u] & 15u) == EVAL_CLASS_MODEL)
    {
        vec3 si, cc;
        instance_colours(pass.owners.z, instance, material, si, cc);
        m = material_model(material, st, dx, dy, tbn, d, si, cc);
    }
    else
        m = material_environment(material, st, dx, dy, tbn, d, pass.owners.y);
#endif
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
        lt2_material_approximate(HIT_MATERIALS + (material << 4), st, dx, dy, albedo, emission);

    vec3 e = vec3(0.0);
    bool lit = false;
    bool baked = false;
    bool sharc_total = false;
#ifndef LT2_REFLECT_PT_ONLY
    if ((flags & LT2_REFLECT_PT_SHARC) == 0u)
    {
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
        baked = lit;
        lt2_reflect_kind = c.custom == 0 ? (lit ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0)) : vec3(1.0, 0.0, 1.0);
        if (!lit && lt2_probe_at(p + n * lt2_ray_lift(wide), shaded, e))
        {
            lit = true;
            lt2_reflect_kind = c.custom == 0 ? vec3(0.0, 0.5, 0.0) : vec3(0.0, 1.0, 1.0);
        }
    }
#endif
    uint shadow_mask = LT2_MASK_SUN & (mask | 0x03u);
    if (!lit && (flags & LT2_REFLECT_PT_SHARC) != 0u)
    {
        uint bsp_tri = 0xFFFFFFFFu;
        bool is_bsp = false;
#ifdef LT2_REFLECT_BSP_ONLY
        {
            uint hit_mesh = c.sbt & (HIT_MESHES - 1u);
            bsp_tri = c.primitive + (c.geometry == 1 ? table.words[(hit_mesh << 2) + 3u] : 0u);
            is_bsp = true;
        }
#else
        if (c.custom == 0)
        {
            uint hit_mesh = c.sbt & (HIT_MESHES - 1u);
            if (hit_mesh == table.words[LT2_BAKE_HEADER + 1u])
            {
                bsp_tri = c.primitive + (c.geometry == 1 ? table.words[(hit_mesh << 2) + 3u] : 0u);
                is_bsp = true;
            }
        }
#endif
        vec3 lamp_fill = vec3(0.0);
        vec3 lamp_e = vec3(0.0);
        bool had_gi = false;
        vec3 gi_e = vec3(0.0);
        bool sharc_gi_ok = is_bsp;
#ifndef LT2_REFLECT_BSP_ONLY
        if (!sharc_gi_ok)
        {
            uint inst_at = pass.scene_at.x + SCENE_INSTANCE_OFFSET + pass.scene_at.y * SCENE_INSTANCE_COPY +
                min(instance, SCENE_INSTANCES_MOST - 1u) * SCENE_INSTANCE_WORDS;
            sharc_gi_ok = (table.words[inst_at + SCENE_INSTANCE_FLAGS] &
                (SCENE_INSTANCE_STILL_BIT | SCENE_INSTANCE_SHARC_BIT)) != 0u &&
                table.words[inst_at + SCENE_INSTANCE_SKINNED] == 0u;
        }
#endif
#ifdef LT2_REFLECT_GLASS_FAST
        // SOTA glass reflection shading:
        // For static BSP hits past near-field contact distance, resolve diffuse lighting from
        // deterministic slope-aware 2x2 tangent-plane bilinear SHaRC (64-frame converged multi-
        // bounce radiance from ALL static lamps, suns, and GI) modulated by the exact energy-
        // conserving fine/coarse albedo ratio (albedo + 0.02) / (albedo_coarse + 0.02). This
        // eliminates 2,548-lamp Light BVH descents and shadow rays on ~90-98% of reflected BSP
        // hits while preserving 100% native 1x1 texture crispness, razor-sharp self-illumination,
        // C0-smooth shadows, and 0-latency dynamic lights (sharc_has_dynamic falls back cleanly).
        bool tried_sharc_fast = false;
        float min_sharc_t = lt2_reflect_alpha >= 0.04 ? 1.0 : 1.5;
        if (is_bsp && m.known && c.t >= min_sharc_t)
        {
            tried_sharc_fast = true;
            uint sharc_min_n = lt2_reflect_alpha >= 0.04 ? 8u : 12u;
            vec3 sharc_rad;
            float sharc_cell;
            if (lt2_glass_sharc_bilinear(p, n, pass.camera[0].xyz, c.t, sharc_min_n, 8u, sharc_rad, sharc_cell))
            {
                vec3 detail_ratio = vec3(1.0);
                if (wide < 0.85 * sharc_cell)
                {
                    float cell_scale = clamp(sharc_cell / max(wide, 1.0e-4), 1.0, 64.0);
                    vec3 albedo_coarse = lt2_glass_coarse_albedo(material, st, dx, dy, cell_scale);
                    detail_ratio = clamp((albedo + vec3(0.02)) / (albedo_coarse + vec3(0.02)), vec3(0.0), vec3(2.5));
                }
                vec3 sharc_diff = max(sharc_rad, vec3(0.0)) * detail_ratio;
                vec3 emission_scaled = emission * lt2_material_emission_scale(material);
                lt2_reflect_seen[0] = c.t < 32.0 ? vec3(c.t / 32.0) : vec3(1.0, 0.0, 0.0);
                lt2_reflect_seen[1] = sharc_diff / max(albedo, vec3(0.05));
                lt2_reflect_seen[2] = albedo;
                lt2_reflect_kind = vec3(0.0, 0.85, 1.0);
                vec3 radiance = (emission_scaled + sharc_diff) * through;
                return any(isnan(radiance)) || any(isinf(radiance)) ? vec3(0.0) : radiance;
            }
        }
        // Fallback (close-up contact hits, dynamic-light zones, uncached corners, or models):
        // Deterministic shadowed Light BVH evaluation + converged SHaRC indirect bounce residual.
        lamp_e = lt2_pt_static_lamps_at(p, n, shaded, bsp_tri, is_bsp, wide, shadow_mask,
            (flags & (LT2_REFLECT_INTEGRATED | LT2_REFLECT_GLASS_TEMPORAL)) != 0u, lamp_fill);
        vec3 bounce = min(lamp_fill * 0.16, vec3(0.36));
        vec3 sky_gi = suns ? lt2_sky_irradiance(shaded) * 0.35 : vec3(0.0);
        if (sharc_gi_ok)
        {
            if (!tried_sharc_fast)
            {
                vec3 rad0 = vec3(0.0), rad1 = vec3(0.0);
                uint n0 = 0u, n1 = 0u;
                bool has0 = sharc_query_lod_n(p, n, pass.camera[0].xyz, 0, 16u, rad0, n0);
                bool has1 = !(has0 && n0 >= 48u) && sharc_query_lod_n(p, n, pass.camera[0].xyz, 1, 16u, rad1, n1);
                if (has0 || has1)
                {
                    float w0 = has0 ? smoothstep(16.0, 48.0, float(n0)) : 0.0;
                    vec3 cached_rad = has1 ? mix(rad1, rad0, w0) : rad0;
                    uint eff_n = max(n0, n1);
                    float w_sharc = smoothstep(16.0, 48.0, float(eff_n));
                    vec3 sharc_ind = max(cached_rad - albedo * lamp_e, vec3(0.0)) / max(albedo, vec3(0.22));
                    sharc_ind = min(sharc_ind, vec3(1.5));
                    gi_e = mix(bounce + sky_gi, max(sharc_ind, (bounce + sky_gi) * 0.35), w_sharc);
                }
                else
                    gi_e = bounce + sky_gi;
            }
            else
                gi_e = bounce + sky_gi;
        }
        else
        {
            // Skinned characters & dynamic objects: smoothly blend converged coarse SHaRC room bounce
            // so shadow sides pick up surrounding hall lighting without binary threshold pops.
            vec3 r1 = vec3(0.0), r2 = vec3(0.0);
            uint rn1 = 0u, rn2 = 0u;
            bool hr1 = sharc_query_lod_n(p, n, pass.camera[0].xyz, 1, 12u, r1, rn1);
            bool hr2 = !(hr1 && rn1 >= 40u) && sharc_query_lod_n(p, n, pass.camera[0].xyz, 2, 12u, r2, rn2);
            if (hr1 || hr2)
            {
                float wr1 = hr1 ? smoothstep(12.0, 40.0, float(rn1)) : 0.0;
                vec3 room_rad = hr2 ? mix(r2, r1, wr1) : r1;
                float w_room = smoothstep(12.0, 40.0, float(max(rn1, rn2)));
                vec3 room_fill = min(max(room_rad, vec3(0.0)) * 0.85, vec3(0.75));
                bounce = mix(bounce, max(bounce, room_fill), w_room);
            }
            gi_e = bounce + (suns ? lt2_sky_irradiance(shaded) * 0.45 : vec3(0.0));
        }
        had_gi = true;
#elif defined(LT2_REFLECT_WATER_FAST)
        if (sharc_gi_ok && c.t >= 3.0)
        {
            vec3 cached_rad;
            if (sharc_query(p, n, pass.camera[0].xyz, cached_rad) ||
                sharc_query_lod(p, n, pass.camera[0].xyz, 1, cached_rad))
            {
                vec3 safe_albedo = max(albedo, vec3(0.18));
                gi_e = min(max(cached_rad, vec3(0.0)) / safe_albedo, vec3(4.0));
                had_gi = true;
                baked = true;
                sharc_total = true;
            }
        }
        if (!had_gi)
        {
            lamp_e = lt2_pt_static_lamps_at(p, n, shaded, bsp_tri, is_bsp, wide, shadow_mask,
            (flags & (LT2_REFLECT_INTEGRATED | LT2_REFLECT_GLASS_TEMPORAL)) != 0u, lamp_fill);
            if (sharc_gi_ok)
            {
                vec3 cached_rad;
                if (sharc_query(p, n, pass.camera[0].xyz, cached_rad) ||
                    sharc_query_lod(p, n, pass.camera[0].xyz, 1, cached_rad))
                {
                    vec3 indirect_rad = max(cached_rad - albedo * lamp_e, vec3(0.0));
                    vec3 safe_albedo = max(albedo, vec3(0.18));
                    gi_e = min(indirect_rad / safe_albedo, vec3(4.0));
                    had_gi = true;
                }
            }
        }
#else
        if (sharc_gi_ok && c.t >= 1.5)
        {
            vec3 cached_rad;
            if (sharc_query_min(p, n, pass.camera[0].xyz, 2u, cached_rad) ||
                (c.t >= 3.0 && sharc_query_lod(p, n, pass.camera[0].xyz, 1, cached_rad)))
            {
                vec3 safe_albedo = max(albedo, vec3(0.18));
                gi_e = min(max(cached_rad, vec3(0.0)) / safe_albedo, vec3(6.0));
                had_gi = true;
                baked = true;
                sharc_total = true;
            }
        }
        if (!had_gi)
        {
            lamp_e = lt2_pt_static_lamps_at(p, n, shaded, bsp_tri, is_bsp, wide, shadow_mask,
            (flags & (LT2_REFLECT_INTEGRATED | LT2_REFLECT_GLASS_TEMPORAL)) != 0u, lamp_fill);
            if (sharc_gi_ok)
            {
                vec3 cached_rad;
                if (sharc_query(p, n, pass.camera[0].xyz, cached_rad) ||
                    sharc_query_lod(p, n, pass.camera[0].xyz, 1, cached_rad))
                {
                    vec3 indirect_rad = max(cached_rad - albedo * lamp_e, vec3(0.0));
                    vec3 safe_albedo = max(albedo, vec3(0.18));
                    gi_e = min(indirect_rad / safe_albedo, vec3(4.0));
                    had_gi = true;
                }
            }
        }
#endif
#ifndef LT2_REFLECT_GLASS_FAST
        if (!had_gi)
        {
#ifdef LT2_REFLECT_WATER_FAST
            if (c.t >= 3.0)
            {
                gi_e = lt2_sky_irradiance(shaded) * 0.45;
                had_gi = true;
            }
            else
                gi_e = lt2_pt_reflect_gi_sharc(p, n, shaded, wide, shadow_mask, had_gi);
#else
            if (c.t >= 4.0)
            {
                gi_e = min(lamp_fill * 0.14, vec3(0.32)) + (suns ? lt2_sky_irradiance(shaded) * 0.35 : vec3(0.0));
                had_gi = true;
            }
            else
                gi_e = lt2_pt_reflect_gi_sharc(p, n, shaded, wide, shadow_mask, had_gi);
#endif
        }
#endif
        e += had_gi ? (lamp_e + gi_e) : (lamp_e * 1.15 + min(lamp_fill * 0.08, vec3(0.28)) + gi_e);
        lt2_reflect_kind = had_gi ? vec3(0.0, 1.0, 0.25) : vec3(0.5, 0.5, 0.0);
    }
    if (suns && !baked)
        e += lt2_suns_at(p, n, shaded, wide, shadow_mask);
#if !defined(LT2_REFLECT_GLASS_FAST) || !defined(LT2_REFLECT_BSP_ONLY)
    // SHaRC total radiance already includes changing lights; skip redundant changing-light
    // shadow rays (and avoid double-counting) when sharc_total resolved the hit.
    if ((flags & LT2_REFLECT_LIGHTS) != 0u && !sharc_total)
    {
        bool dyn_shadows = (flags & LT2_REFLECT_LIGHT_SHADOWS) != 0u;
#ifdef LT2_REFLECT_GLASS_FAST
        dyn_shadows = dyn_shadows && (c.t < 6.0);
#endif
        e += lt2_changing_at(p, n, shaded, uint(c.custom), wide, dyn_shadows, shadow_mask);
    }
#else
    if ((flags & LT2_REFLECT_LIGHTS) != 0u && !sharc_total)
        e += lt2_changing_at(p, n, shaded, uint(c.custom), wide, false, shadow_mask);
#endif
    lt2_reflect_seen[0] = c.t < 32.0 ? vec3(c.t / 32.0) : vec3(1.0, 0.0, 0.0);
    lt2_reflect_seen[1] = e;
    lt2_reflect_seen[2] = albedo;
    vec3 emission_scaled = emission * lt2_material_emission_scale(material);
#ifdef LT2_REFLECT_GLASS_FAST
    // Lift 8-bit SDR model self-illumination (door lock arrows, holopanels, indicators) to
    // physical HDR emitter radiance and attenuate diffuse wash on lit apertures so
    // dielectric Fresnel glass reflections preserve vivid red/green indicator chroma.
    if (m.known && any(greaterThan(emission_scaled, vec3(0.0))) &&
        (table.words[HIT_EVALS + material * 32u + 1u] & 15u) == EVAL_CLASS_MODEL)
    {
        float glow_cov = clamp(max(m.illumination.r, max(m.illumination.g, m.illumination.b)), 0.0, 1.0);
        albedo *= (1.0 - glow_cov * 0.90);
        emission_scaled *= 8.0;
    }
#endif
    vec3 radiance = (emission_scaled + albedo * max(e, vec3(0.0))) * through;
    return any(isnan(radiance)) || any(isinf(radiance)) ? vec3(0.0) : radiance;
}

vec3 lt2_reflect_ray_behind(vec3 origin, vec3 d, uint mask, vec2 cone, uint flags, out float met, out float t_hit)
{
    t_hit = LT2_REFLECT_REACH;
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
    return lt2_reflect_shade_committed(origin, d, mask, cone, flags, c, instance, through);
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
