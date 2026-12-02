// LT E1/E2 and W2 (docs: ~/dev/rt2-realtime-design.md, sections 1.2 and 7): the direct light of every dynamic light
// (the C4 light list's, xgpu_vulkan_lt.c's light table) as area emitters: the flashlight as E1 had it (a physical
// spot with a disk emitter); the 2 strongest other lights of the pixel's cell (the dynamic lights' clusters' grid) one
// stratified shadow ray each (the hero lights); the rest by ReSTIR DI (8 RIS candidates, temporal reuse keyed by the
// light, M at most 20, one spatial pass of 4 neighbours, one visibility ray; RESERVOIR draws the reservoirs, the
// main draw reuses them spatially); accumulated by count (1/n) where the reprojected history is the same surface.
// The suns (W2): on the structure, the light is less the suns' direct share where a dynamic object blocks the sun and
// the structure does not (never more: the lightmap holds the sun). As the light's history and the denoiser keep a
// light of 0 or more, the light carries the suns' whole direct share less that (cmax - share, 0 or more) and FINAL,
// after them, takes the whole share off (cmax, found exactly: no rays), so one temporal stage averages the shadow. Linear light (irradiance, the enhanced lights' units),
// which the surfaces add after the game's own lights (xgpu_spirv.c's lt_e1_add). Compiled offline by
// tools/vulkan_lt_shaders.py into xgpu_vulkan_lt_shaders.inc; drawn by xgpu_vulkan_lt.c as the light-shadow passes
// are (one triangle over the window, the backend's sets as the surfaces have them).
#version 460
#extension GL_EXT_ray_query : require
// (the radiance cache's update where the device adds floats atomically: lt/indirect_cache.glsl's cache_add)
#ifdef CACHE_FLOAT_ATOMICS
#extension GL_EXT_shader_atomic_float : require
#endif
#extension GL_EXT_nonuniform_qualifier : require
#extension GL_GOOGLE_include_directive : require
// (the indirect parts' raygen kernels: lt/indirect.glsl's LT_RAYGEN; LT_REORDER, the ones that reorder their threads)
#ifdef LT_RAYGEN
#extension GL_EXT_ray_tracing : require
// (the grid's work list kernels: lt/indirect.glsl's LT_GRID_MARK appends a subgroup's cells at once)
#ifdef LT_GRID_MARK
#extension GL_KHR_shader_subgroup_basic : require
#extension GL_KHR_shader_subgroup_ballot : require
#endif
#ifdef LT_REORDER
#extension GL_NV_shader_invocation_reorder : require
#endif
#endif
// (the unified direct light's main draw as two raygen kernels, its shading and its rays: lt/di.glsl's LT_DI_SHADE and
// LT_DI_TRACE; its reservoirs' draws launched as raygen kernels: LT_DI_LAUNCH)
#if defined(LT_DI_SHADE) || defined(LT_DI_TRACE) || defined(LT_DI_LAUNCH)
#define LT_DI_WAVE
#extension GL_EXT_ray_tracing : require
#endif

// RAY_WALK(q, initialize) body: initialize (rayQueryInitializeEXT on q), then body for each candidate while
// rayQueryProceedEXT(q). On RADV (LT_RQ_PROCEED_FIRST: the kernels' RADV set, xgpu_vulkan_lt.c's
// xgpu_vulkan_lt_kernel) it is written with the proceed ahead of the initialize in the shader's order: RADV (Mesa
// 26.3.1, still so in its main) reads a query's initialize after it has lowered and freed it, when it lowers the
// query's next proceed (src/amd/vulkan/nir/radv_nir_lower_ray_queries.c, lower_rq_proceed's vars->initialize), which
// crashed the pipeline compilers where that memory was reused; a proceed met ahead of every initialize of its query
// has none to read. Every other driver keeps the plain walk: NVIDIA's faults (Xid 13) on the reordered one
#ifdef LT_RQ_PROCEED_FIRST
#define RAY_WALK(q, initialize) for (bool q##_begun = false; ; q##_begun = true) \
    if (q##_begun && !rayQueryProceedEXT(q)) break; else if (!q##_begun) { initialize; } else
#else
#define RAY_WALK(q, initialize) initialize; while (rayQueryProceedEXT(q))
#endif

#include "camera.glsl"
#include "gradient_pixel.glsl"
#include "hash.glsl"

// (xgpu.h, xgpu_spirv.h)
#define INPUT_PRESENT 0x400u
#define HIT_MESHES 4096u
#define HIT_MATERIALS (4096u * 4u)
#define HIT_TEXTURES 512u
#define HIT_LEVEL 1.0
#define MASK_AO 0x13u
// (direct light's shadow rays: MASK_AO plus the viewer's own body, XGPU_WORLD_AO_INSTANCE_PLAYER, as RT_MASK_SUN)
#define MASK_SHADOW 0x1Bu
// (the first-person weapon and hands, XGPU_WORLD_AO_INSTANCE_FIRST_PERSON: what the weapon's pixels' own rays meet)
#define MASK_FIRST_PERSON 0x04u
#define COOKIE_SIZE 80
#define GRID_Z 16
#define FALLOFF 32

// control.w's flags
#define VISIBILITY 1
#define RESET 2
#define COPY 4
// (with COPY: the pass's inputs written in place of the mean, for checking: the geometric normal, the shaded one (the
// guides'), whether the pre-pass drew the pixel)
#define COPY_GEOMETRIC 8
#define COPY_SHADED 16
#define COPY_PRESENT 32
// the denoiser's re-shade (xgpu_vulkan_lt_reshade: the previous frame's uniforms, inputs and guides, this frame's
// light): drawn a texel a 3x3 stratum, each its stratum's gradient pixel shaded
#define GRADIENT 128
// W2: the suns' share subtracted from history_image's light (the draw after the denoiser); the reservoirs drawn (RIS
// and the temporal reuse) in place of the light; COPY with the reach (d / range) of the light table's row
// lights.w, for the calibration's band
#define RESERVOIR 512
#define COPY_REACH 1024
// the light the surfaces read: history_image's light less the suns' whole direct share (cmax): less than 0 where a
// dynamic object shadows the sun
#define FINAL 2048
// the level's light sources: a texel a cell's 4 groups (the row the cell, x its groups 4x to 4x + 3), each the share of
// EMITTER_VISIBILITY_RAYS rays from points of the cell to points of the group that the structure lets through
// (xgpu_vulkan_lt.c's lt_emitter_visibility, once a set)
#define EMITTER_VISIBILITY 4096
#define EMITTER_VISIBILITY_RAYS 16
// the denoisers' guides (xgpu_vulkan_lt.h's struct xgpu_vulkan_lt_guides: what each is, its format and conventions),
// the extra outputs of the main draws (this kernel's and lt/di.glsl's: the direct diffuse light; lt/indirect.glsl's:
// the bounce's, the reflections'), written only with this flag; GUIDE_VIEW (with FINAL): the light the surfaces read
// is the guide bound at history_image instead, shown (control.z how)
#define GUIDES 268435456
#define GUIDE_VIEW 536870912
// (pass.di.x's, with GUIDES: the materials' guides are the material pass's (xgpu_vulkan_lt.c's lt_raster_materials),
// so the main draw's primary rays do not evaluate them: guides_write)
#define DI_MATERIALS_DRAWN 64
// (a guide's "nothing there" distance: a miss's hit distance; the largest half float, as DLSS RR asks for the sky's)
#define GUIDE_FAR 65504.0
// the suns' rays a sun where the pixel has no history (a reset, a cut, a disocclusion), so that the first frame's
// shadow is as good as the later ones' average
#define SUN_FIRST 12
// (a pixel's suns and visible sky take one ray each a frame past SUN_FIRST: Ray Reconstruction's input is one
// independent sample a pixel, which it averages over the pixel's history and neighbours itself; 2 a narrow sun, 8 a
// wide fill and 8 the sky were 18 rays a pixel, a third of the direct light's time)
// how far the suns' rays go (world units): past any BSP (a Halo BSP is well under 1 km across), so a dynamic object
// at any height between a surface and the sun shadows it (a Pelican high overhead)
#define SUN_REACH 4096.0
// lights.z's
#define LIGHTS_FLASHLIGHT 1
#define LIGHTS_HEROES 2
#define LIGHTS_RESTIR 4
#define LIGHTS_REUSE 8
// (the level's light sources' reservoirs drawn this frame: the reservoirs' right half)
#define LIGHTS_EMITTER_REUSE 32
// a level lit live (lt_lights.c's lt_lights_real_sky, ~/dev/rt2-realtime-design.md section 9): the suns' rows are the
// sky's whole light, not the lightmap's share; a row of angular diameter past a half turn is the sky's dome (the
// bounce's: a ray that leaves the scene returns it, lt/indirect.glsl)
#define LIGHTS_REAL 16
#define DOME_DIAMETER 3.2
#define RT_MASK_SUN 0x0Bu
// the light table (xgpu_vulkan_lt.c's lt_table): a row a light, TABLE_TEXELS texels; the block's lights' rows
// first (by their index in the block), the suns' from SUN_ROW
#define SUN_ROW 128
#define POINT 0
#define SPOT 1
#define PANEL 2
#define DIRECTIONAL 3
#define RT_MASK_STRUCTURE 0x01u
// (the sun's dynamic objects: the objects and the player's body, not one that casts no shadow, XGPU_WORLD_AO_INSTANCE_SHADOWLESS
// (b30's ring overhead), whose shadow neither the game nor the lightmap has)
#define RT_MASK_DYNAMIC 0x0Au
#define M_CAP 20.0
// the level's light sources' texels in the table, from its row EMITTER_ROW (xgpu_vulkan_lt.c's LT_EMITTER_ROW, past
// the suns' rows); a cell's groups; the share of the samples drawn by the level's power (the rest by the cell's)
#define EMITTER_ROW 136
// the objects' own lamps this frame (xgpu_vulkan_lt.c's LT_OBJECT_LAMP_ROW, 4 texels each), pass.emitter_bases.w of them
#define OBJECT_LAMP_ROW 16128
// (RIS's candidates: the lamps are drawn by their importance to the view, not to the receiver, so most candidates
// near a shield are lamps far from it; 16 rather than 4 cut the a50 shield base's frame-to-frame noise by a third)
#define OBJECT_LAMP_CANDIDATES 16
#define EMITTER_CELL_GROUPS 32
#define EMITTER_LEVEL_SHARE 0.1
// RIS's candidates: the direct light's, a bounce hit's
#define EMITTER_CANDIDATES 12
#define EMITTER_PICKS 2
// ReSTIR's count cap (frames of history); its spatial neighbours
#define EMITTER_M_CAP 20.0
#define EMITTER_NEIGHBOURS 3
#define EMITTER_BOUNCE_CANDIDATES 3

// the draw set's uniforms: struct xgpu_world_ao_pass, then (at 1024) xgpu_vulkan_lt.c's struct lt_params
layout(set = 0, binding = 1, std140) uniform Pass
{
    vec4 camera[4];
    ivec4 corners;
    vec4 cascades[4];
    vec4 previous[4];
    ivec4 previous_corners;
    vec4 history;
    // the gel's origin (the game's light, where its gel pass projects from) and 1 / radius
    layout(offset = 1024) vec4 light;
    // the light's colour (as the game adds it, gamma) and the gel's half width (tan)
    vec4 color;
    // the beam (the gel frame's forward) and the disk's radius; up and left (the gel's rows and columns)
    vec4 forward;
    vec4 up;
    vec4 left;
    // the disk's middle (the lamp on the weapon in hand); w its power over its colour taken to linear (its list record's, lt_lights_build.c)
    vec4 lamp;
    // x the count's cap (1: none kept), y a light this frame, z the cookie's first texel, w the flags
    ivec4 control;
    // x the light's owner (its wearer: the rays leave it out); y where this frame's materials' animated values start in
    // the hit table (lt/material.glsl's frame_at)
    uvec4 owners;
    // the falloff (the game's distance attenuation, gamma, 0 to the radius)
    vec4 falloff[FALLOFF / 4];
    // W2: the dynamic lights' grid (the block's grid[0], [1]: its middle, each axis's cells a doubling, 1 / cell)
    vec4 grid[2];
    // x the block's lights in the table, y the suns, z LIGHTS_*, w COPY_REACH's row
    ivec4 lights;
    // the level's light sources (xgpu_vulkan_lt.c's lt_emitter_tables): their cells' grid (its low corner, 1 / its
    // cell's size); its cells along each axis and w the groups (0 none); the triangles' and the cells' first texels,
    // z the triangles
    vec4 emitter_grid;
    ivec4 emitter_counts;
    ivec4 emitter_bases;
#if defined(LT_DI) || defined(LT_INDIRECT)
    // the unified direct light (the default; HALO_LT_DI=old off, lt/di.glsl; LT_INDIRECT: its lights at the hits,
    // di_hit_light): x its DI_* flags, y the frame's dynamic lights' first
    // row, z its dynamic groups' first row, w its grid's first row; x the suns, y the dynamic lights, z the level's
    // groups, w the dynamic groups; the grid's low corner and 1 / its cell's size; the classes' power
    // (the level's, the frame's), the share of candidates drawn by it
    ivec4 di;
    ivec4 di_counts;
    vec4 di_grid;
    vec4 di_power;
    // (x, y, z the grid's cells along each axis, w all of them; and the frame before's grid's first row)
    ivec4 di_dims;
    int di_before_grid;
#endif
#ifdef LT_INDIRECT
    // (the indirect light's and reflections' kernel, lt/indirect.glsl: xgpu_vulkan_lt_indirect.c's struct
    // lt_indirect_params)
    layout(offset = 1536) vec4 indirect[4];
    // the fog colour's reference light (xgpu_vulkan_lt.c's lt_fog_sky: the open-air e0 of the sky's own lights; rgb,
    // 0 where the level is not lit live), lt/fog.glsl's fog_step_scatter; w 1 where the fog's atmosphere is dominant
    // (xgpu_vulkan_lt_indirect.c's fog_dominant, lt/fog.glsl's fog_eye_share)
    layout(offset = 1600) vec4 fog_sky;
    // the fog screen's depth ramp (xgpu_vulkan_lt_indirect.c's fog_screen, lt/fog.glsl's fog_screen_ramp): its near
    // and far view distances, its near density over its far, its colour (8-bit r, g, b packed); all 0 none
    layout(offset = 1616) vec4 fog_screen;
#endif
} pass;

// the angle a pixel spans at the view's middle: the primary rays' cone (lt/material.glsl's ray cones)
float pixel_angle()
{
    return 2.0 * length(pass.camera[2].xyz) /
        (length(camera_axis(pass.camera[1].xyz, pass.camera[2].xyz, pass.camera[3].xyz)) *
        max(float(pass.corners.z - pass.corners.x), 1.0));
}

#ifdef LT_PART_STORE
// (the light store's samples, lt/store.glsl: their rays' lift where it is set (>= 0), no pixel under them; the mask
// their shadow rays are kept to (the still world's), and the sequence's index stratified takes in the frame's place)
float store_lift = -1.0, strata_frame = -1.0;
uint one_mask_keep = 0xFFFFFFFFu;
#endif

// a pixel's footprint at its surface p (the cone's width where a ray from the pixel's surface leaves it)
float pixel_wide(vec3 p)
{
#ifdef LT_PART_STORE
    // (a light store's sample is a point: its texel's footprint is its places' own spread over the hat's support
    // (lt/store_bake.glsl), so its lights are taken at the point, not again over a footprint about it (a footprint
    // on top of the spread filtered twice: a lamp's near light over a narrow sill spread onto the plane past its
    // edges, a10 cryo's sill lit low))
    if (store_lift >= 0.0)
        return 0.0;
#endif
    return pixel_angle() * length(p - pass.camera[0].xyz);
}

// how far a ray starts off a traced hit's point (the bounce's and the cache's paths' vertices): 1.5 pixels' width at
// its distance, over a floor (a fixed fraction of the distance fell short on b30's beach, whole triangles shadowed by
// themselves). A pixel's own receiver needs none: ray_origin
float ray_lift(vec3 p)
{
#ifdef LT_PART_STORE
    if (store_lift >= 0.0)
        return store_lift;
#endif
    return 0.004 + 1.5 * pixel_wide(p);
}

// ---------- the first-person weapon's pixels (world_rt.h's WORLD_RT_OWNER_FIRST_PERSON, their inputs' owner word)
//
// The weapon and hands are lit by the pass as any model: their twin writes the inputs and guides. Three things set
// their pixels apart, each from how the game draws them:
// - their projection is their own (display.viewmodel_fov, the stock angle): the same eye, axis and crop, the screen
//   tangents scaled by pass.camera[2].w (the frame before's by pass.previous[2].w; 0 the view's own), so a pixel's
//   point is found along its own ray (pixel_ray);
// - they are drawn over the world from the viewer's place, so the world shadows them only where it shadows the eye:
//   their rays start at the eye (ray_origin; a wall the gun clips into does not darken it, as in the original);
// - they move with the camera: their history is found where they were in the view the frame before, not in the
//   world (carried).
#define RECEIVER_FIRST_PERSON 65535u

bool first_person(uint owner)
{
    return (owner & 0xFFFFu) == RECEIVER_FIRST_PERSON;
}

// a projection's screen tangents over the view's: the weapon's own (given, camera[2].w), else 1
float tangents(uint owner, float given)
{
    return first_person(owner) && given > 0.0 ? given : 1.0;
}

// the ray through a pixel's middle (this frame's camera and corners), the owner's projection
vec3 pixel_ray(ivec2 pixel, uint owner)
{
    vec2 low = vec2(pass.corners.xy), size = vec2(pass.corners.zw) - low;
    vec2 screen = (vec2(pixel) + 0.5 - low) * 2.0 / size - 1.0;
    return normalize(camera_ray(pass.camera[1].xyz, pass.camera[2].xyz, pass.camera[3].xyz, screen,
        tangents(owner, pass.camera[2].w)));
}

// a pixel's point from its inputs' words (this frame's)
vec3 pixel_point(ivec2 pixel, uvec4 words)
{
    return pass.camera[0].xyz + pixel_ray(pixel, words.w) * uintBitsToFloat(words.z);
}

// a pixel's point the frame before (its inputs' words then), by the previous camera, corners and projection
vec3 previous_pixel_point(ivec2 q, uvec4 before)
{
    vec2 plow = vec2(pass.previous_corners.xy), phigh = vec2(pass.previous_corners.zw);
    vec2 screen = (vec2(q) + 0.5 - plow) * 2.0 / (phigh - plow) - 1.0;
    vec3 d = normalize(camera_ray(pass.previous[1].xyz, pass.previous[2].xyz, pass.previous[3].xyz, screen,
        tangents(before.w, pass.previous[2].w)));
    return pass.previous[0].xyz + d * uintBitsToFloat(before.z);
}

// a point of the weapon the frame before carried into this frame's world: where it is now if it kept its place in
// the view (the previous camera's frame to this one's)
vec3 carried(vec3 was)
{
    vec3 w = was - pass.previous[0].xyz;
    vec3 f = camera_axis(pass.previous[1].xyz, pass.previous[2].xyz, pass.previous[3].xyz);
    vec3 r = pass.previous[2].xyz, u = pass.previous[3].xyz;
    return pass.camera[0].xyz + camera_axis(pass.camera[1].xyz, pass.camera[2].xyz, pass.camera[3].xyz) *
        (dot(w, f) / dot(f, f)) + pass.camera[2].xyz * (dot(w, r) / dot(r, r)) +
        pass.camera[3].xyz * (dot(w, u) / dot(u, u));
}

// the pixel being shaded is the weapon's (the direct light's mains set it at the pixel; never at a bounce's or a
// reflection's hit, whose kernel does not set it): its rays from the eye
bool from_eye = false;
// (from_eye) the weapon's pixel's own point and geometric normal (weapon_here), where its own rays toward a light
// start: the weapon shadows itself (visible_from)
vec3 weapon_point = vec3(0.0), weapon_normal = vec3(0.0, 0.0, 1.0);

void weapon_here(vec3 p, vec3 n)
{
    weapon_point = p;
    weapon_normal = n;
}

// a point of a surface moved off it along its geometric normal n by the floating-point error of its position, so a
// ray ending (or starting) there does not meet the surface itself (Waechter and Binder, "A Fast and Robust Method
// for Avoiding Self-Intersection", Ray Tracing Gems, 2019, chapter 6: the offset in units in the last place of each
// coordinate, a fixed one near the origin, where ulps vanish; the paper's constants)
vec3 offset_ray(vec3 p, vec3 n)
{
    const float origin = 1.0 / 32.0, float_scale = 1.0 / 65536.0, int_scale = 256.0;
    ivec3 of_i = ivec3(int_scale * n);
    vec3 p_i = intBitsToFloat(floatBitsToInt(p) + ivec3(mix(vec3(of_i), vec3(-of_i), lessThan(p, vec3(0.0)))));
    return vec3(abs(p.x) < origin ? p.x + float_scale * n.x : p_i.x, abs(p.y) < origin ? p.y + float_scale * n.y : p_i.y,
        abs(p.z) < origin ? p.z + float_scale * n.z : p_i.z);
}

// the pixel's own receiver point (receiver_here): found along the pixel's own ray, the raster's (camera.glsl), at its
// drawn sample's distance, so it lies on its surface
bool receiver_set = false;
vec3 receiver_point = vec3(0.0);

void receiver_here(vec3 p)
{
    receiver_set = true;
    receiver_point = p;
}

// where a ray toward a light starts from p (normal n: the geometric one): the eye (from_eye); off the pixel's own
// receiver point by its position's floating-point error alone (offset_ray, on the side the eye sees); off a traced
// hit's point by ray_lift
vec3 ray_origin(vec3 p, vec3 n)
{
    if (from_eye)
        return pass.camera[0].xyz;
    if (receiver_set && all(equal(p, receiver_point)))
        return offset_ray(p, dot(n, pass.camera[0].xyz - p) < 0.0 ? -n : n);
    return p + n * ray_lift(p);
}

layout(set = 0, binding = 3) uniform usampler3D cells;
layout(set = 1, binding = 0) uniform usampler2D inputs;
layout(set = 1, binding = 1) uniform sampler2D history_image;
layout(set = 1, binding = 2) uniform usampler2D previous_inputs;
// (the pre-pass's twins' guides: xgpu_spirv.h's C1, x the shaded normal)
layout(set = 1, binding = 3) uniform usampler2D guides;
// (W2: the light table; the reservoirs: RESERVOIR's previous frame's, the main draw's this frame's)
layout(set = 1, binding = 4) uniform sampler2D light_table;
layout(set = 1, binding = 5) uniform sampler2D reservoirs;
layout(set = 3, binding = 8) uniform accelerationStructureEXT scene;
// (its twin, every object triangle a candidate: walked again where a hit was an object left out; xgpu_vulkan_rt.c's
// rt.candidates)
layout(set = 3, binding = 15) uniform accelerationStructureEXT scene_candidates;
layout(set = 4, binding = 0, std430) readonly buffer HitTable
{
    uint words[];
} table;
layout(set = 4, binding = 1) uniform sampler2D hit_textures[HIT_TEXTURES];
// (the lights' gels: each a gel's cube map, as the game's gel pass projects it (xgpu_vulkan.h's XGPU_VULKAN_RT_GELS,
// a light table row's texel 6's z its entry plus 1); a white cube where none)
#define GELS 8
layout(set = 4, binding = 4) uniform samplerCube gels[GELS];
// (the sky map: the sky the game draws, the scene's sky light, what a ray that leaves the scene sees: lt/sky.glsl)
#define SKY_MAP
#include "sky.glsl"

#ifdef LT_RAYGEN
// (the raygen kernel's outputs: lt/indirect.glsl's main stores them into its targets, set 5's storage images (written
// without a format: each the target's own), its launch's origin in their pixels pushed)
vec4 result, bounce_history, guide_2;
layout(set = 5, binding = 0) uniform writeonly image2D raygen_out[3];
#if defined(LT_GRID_MARK) || defined(LT_GRID_LIST)
// (a launch over a work list (xgpu_vulkan.c's xgpu_vulkan_trace, XGPU_VULKAN_TRACE_*): list 0 the launch's rectangle,
// 1 the mark that writes the lists (LT_GRID_MARK), 2 the front list's items, 3 the back list's (LT_GRID_LIST); room
// the items' room, the rectangle's texels. The lists in set 5's binding 2: words 0-2 the front list's launch
// (VkTraceRaysIndirectCommandKHR: its count, 1, 1), 4-6 the back list's, from 8 the items (a texel's x | y << 16),
// the front list's from the first up, the back list's from the last down: a texel is in one list at most, so the
// two never meet)
layout(push_constant) uniform RaygenOrigin
{
    ivec2 origin;
    uint list, room;
} raygen_origin;
layout(set = 5, binding = 2, std430) buffer WorkList
{
    uint words[];
} work_list;
#define WORK_LIST_ITEMS 8u
#else
layout(push_constant) uniform RaygenOrigin
{
    ivec2 origin;
} raygen_origin;
#endif
#elif defined(LT_DI_WAVE)
// (the unified direct light's two kernels' outputs, lt/di.glsl's di_wave_*: set 5's storage images, written without a
// format (each the target's own), as the bounce's raygen kernel's above; binding 1 the shading's records (RGBA32_UINT),
// which the rays' kernel reads as its texture 6; the launch's origin in the targets' pixels pushed)
vec4 result, guide_direct, guide_diffuse_albedo, guide_specular_albedo, guide_emission;
layout(set = 5, binding = 0) uniform writeonly image2D wave_out[3];
layout(set = 5, binding = 1) uniform writeonly uimage2D wave_records_out;
layout(set = 1, binding = 6) uniform usampler2D wave_records;
layout(push_constant) uniform WaveOrigin
{
    ivec2 origin;
} wave_origin;
#else
layout(location = 0) out vec4 result;
#ifdef LT_INDIRECT
// (BOUNCE with BOUNCE_HISTORY: the bounce's half-resolution history, its second output; lt/indirect.glsl. With
// GUIDES: SPECULAR_RAY's direct specular, BOUNCE's guide where it has no history)
layout(location = 1) out vec4 bounce_history;
// (GUIDES: BOUNCE's guide after its history; SPECULAR_RAY's indirect specular)
layout(location = 2) out vec4 guide_2;
#else
// (GUIDES, the main draw's: the direct diffuse light this frame; the surface's material at the pixel, lt/material.glsl's:
// its diffuse albedo, its specular albedo at the view, its emission, each linear, a 1 where the pixel has one)
layout(location = 1) out vec4 guide_direct;
layout(location = 2) out vec4 guide_diffuse_albedo;
layout(location = 3) out vec4 guide_specular_albedo;
layout(location = 4) out vec4 guide_emission;
#endif
#endif

vec3 unfold(vec2 e)
{
    vec2 a = abs(e);
    float z = 1.0 - a.x - a.y;
    float t = max(-z, 0.0);
    vec2 f = e + vec2(e.x >= 0.0 ? -t : t, e.y >= 0.0 ? -t : t);
    return normalize(vec3(f, z));
}

uvec4 cell(int index)
{
    return texelFetch(cells, ivec3(index & 31, index >> 5, GRID_Z), 0);
}

float cookie_byte(int x, int y)
{
    int k = y * COOKIE_SIZE + x;
    uint word = cell(pass.control.z + (k >> 4))[(k >> 2) & 3];
    return float((word >> uint((k & 3) * 8)) & 255u) / 255.0;
}

// the gel's cookie, bilinear, at a, b in -1 to 1 (each axis warped: u = sign(a) sqrt(|a|), xgpu.h)
float cookie(float a, float b)
{
    vec2 xy = (vec2(sign(a) * sqrt(abs(a)), sign(b) * sqrt(abs(b))) * 0.5 + 0.5) * float(COOKIE_SIZE) - 0.5;
    vec2 f = floor(xy), t = xy - f;
    ivec2 i0 = clamp(ivec2(f), ivec2(0), ivec2(COOKIE_SIZE - 1)), i1 = clamp(ivec2(f) + 1, ivec2(0),
        ivec2(COOKIE_SIZE - 1));
    return mix(mix(cookie_byte(i0.x, i0.y), cookie_byte(i1.x, i0.y), t.x),
        mix(cookie_byte(i0.x, i1.y), cookie_byte(i1.x, i1.y), t.x), t.y);
}

float falloff_at(float x)
{
    float t = clamp(x, 0.0, 1.0) * float(FALLOFF - 1), f = floor(t);
    int low = clamp(int(f), 0, FALLOFF - 1), high = min(low + 1, FALLOFF - 1);
    return mix(pass.falloff[low >> 2][low & 3], pass.falloff[high >> 2][high & 3], t - f);
}

// a ray cone's footprint on a triangle (lt/material.glsl's ray cones): the disk wide across the unit ray d, laid along
// d onto the triangle's plane (edges e1 = p1 - p0, e2 = p2 - p0), its two diameters' changes of the coordinates
// (corners' uv), the texture derivatives; 0 where the triangle has no area or d runs within its plane
void cone_footprint(vec3 d, float wide, vec3 e1, vec3 e2, vec2 uv[3], out vec2 dx, out vec2 dy)
{
    dx = dy = vec2(0.0);
    vec3 plane = cross(e1, e2);
    float area = dot(plane, plane), facing = dot(d, plane);
    if (area < 1.0e-24 || abs(facing) < 1.0e-20)
        return;
    // (two diameters across the ray, Duff et al.'s frame about d)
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

// a transparent material's record flag and its transmission (xgpu_stream.h's XGPU_WORLD_RT_MATERIAL_TRANSPARENT,
// XGPU_WORLD_RT_TRANSMISSION_*: its modes, the shift of its mode, its colour bytes' unit)
#define MATERIAL_TRANSPARENT 4u
#define TRANSMISSION_COLOUR 1u
#define TRANSMISSION_ALPHA 2u
#define TRANSMISSION_MODE_SHIFT 24
#define TRANSMISSION_SCALE 127.0

// a geometry-1 candidate's material: its record's place in the hit table
uint candidate_material(rayQueryEXT q)
{
    uint mesh = uint(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(q, false)) & (HIT_MESHES - 1u);
    uint record = mesh << 2;
    uint primitive = uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, false)) + table.words[record + 3u];
    uint material_word = table.words[table.words[record + 2u] + (primitive >> 1)];
    return HIT_MATERIALS + (((material_word >> ((primitive & 1u) << 4)) & 0xFFFFu) << 4);
}

// a geometry-1 candidate's alpha map's texel (its material's at), read at the footprint of the ray's cone there (d
// the ray's unit direction, cone its width where it left and its apex angle: lt/material.glsl's ray cones), as its
// material is (material_hit_cone)
vec4 candidate_texel(rayQueryEXT q, vec3 d, vec2 cone, uint at)
{
    uint mesh = uint(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(q, false)) & (HIT_MESHES - 1u);
    uint record = mesh << 2;
    uint primitive = uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, false)) + table.words[record + 3u];
    uint corners = table.words[record] + primitive * 3u, attributes = table.words[record + 1u];
    // (its positions after its triangles' materials: xgpu_vulkan_rt.c's mesh data, lt/material.glsl's hit_surface)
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

// a candidate taken: an opaque one; an alpha-tested one where its alpha map passes (xgpu_spirv.c's
// rt_candidate_commits), so a grate or a leaf cuts out as the raster's alpha test at the same footprint; never a
// transparent one (the structure's glass and water: its light is tinted, candidate_through)
bool alpha_passes(rayQueryEXT q, vec3 d, vec2 cone)
{
    if (rayQueryGetIntersectionGeometryIndexEXT(q, false) != 1)
        return true;
    uint at = candidate_material(q);
    if ((table.words[at + 2u] & MATERIAL_TRANSPARENT) != 0u)
        return false;
    return candidate_texel(q, d, cone, at).a > uintBitsToFloat(table.words[at + 3u]);
}

// the light a candidate lets through (1 but a transparent one's): its transmission (xgpu_stream.h's
// XGPU_WORLD_RT_TRANSMISSION_*), the factor the game's framebuffer blend puts on what is behind it, of its map's
// texel at the cone's footprint (slot 0, none: white): its colour times the texel's colour, or 1 less the texel's
// alpha. The blend multiplies the frame as drawn, gamma: in the pass's linear light that factor to the power 2.2, as
// a hit's albedo is (hit_material_approximate)
vec3 candidate_through(rayQueryEXT q, vec3 d, vec2 cone)
{
    if (rayQueryGetIntersectionGeometryIndexEXT(q, false) != 1)
        return vec3(1.0);
    uint at = candidate_material(q);
    if ((table.words[at + 2u] & MATERIAL_TRANSPARENT) == 0u)
        return vec3(1.0);
    vec4 texel = table.words[at + 4u] != 0u ? candidate_texel(q, d, cone, at) : vec4(1.0);
    uint word = table.words[at + 15u];
    vec3 through = (word >> TRANSMISSION_MODE_SHIFT) == TRANSMISSION_ALPHA ? vec3(1.0 - texel.a) :
        unpackUnorm4x8(word).rgb * (255.0 / TRANSMISSION_SCALE) * texel.rgb;
    return pow(max(through, vec3(0.0)), vec3(2.2));
}

// alpha_passes and candidate_through at once, for a walk that asks both of a candidate: whether it is taken (true:
// alpha_passes's), and where it is not, through the light it lets through (candidate_through's; 1 where tint is
// false, or the candidate is transparent and lies past t_past, its map then not read). test false: an alpha-tested
// candidate's map is not read either (only the light through matters: the walk takes no candidate). Its material
// read once and its map once, so that one walk inlines one texel read, not one for each question (the driver's
// registers: a kernel's most is its whole code's)
bool candidate_taken(rayQueryEXT q, vec3 d, vec2 cone, bool test, bool tint, float t_past, out vec3 through)
{
    through = vec3(1.0);
    if (rayQueryGetIntersectionGeometryIndexEXT(q, false) != 1)
        return true;
    uint at = candidate_material(q);
    bool transparent = (table.words[at + 2u] & MATERIAL_TRANSPARENT) != 0u;
    if (transparent ? !tint || rayQueryGetIntersectionTEXT(q, false) > t_past : !test)
        return false;
    vec4 texel = !transparent || table.words[at + 4u] != 0u ? candidate_texel(q, d, cone, at) : vec4(1.0);
    if (!transparent)
        return texel.a > uintBitsToFloat(table.words[at + 3u]);
    uint word = table.words[at + 15u];
    vec3 let_through = (word >> TRANSMISSION_MODE_SHIFT) == TRANSMISSION_ALPHA ? vec3(1.0 - texel.a) :
        unpackUnorm4x8(word).rgb * (255.0 / TRANSMISSION_SCALE) * texel.rgb;
    through = pow(max(let_through, vec3(0.0)), vec3(2.2));
    return false;
}

// whether the segment from origin along d for t_max is clear (the light's wearer, the object it is on and the
// receiver's own object left out; the structure never), and through the light the transparent surfaces it passes let
// through (each one's candidate_through: a candidate is reported once, its geometry's no-duplicate flag, and every
// one short of t_max is, so their product is the segment's; 0 where it is blocked). Its alpha tests at the cone of the
// receiver's footprint carried toward the light, the pixel's width at its origin (a beam: a point light's rays from a
// pixel's footprint converge on it no faster than the footprint is wide)
// The first surface it is blocked by ends the walk (gl_RayFlagsTerminateOnFirstHitEXT: any one blocks it, which is
// nearest does not matter, and the transparent ones met before it are 0 all the same). tint false: whether it is
// clear alone (visible_from's), the transparent surfaces' light not read
// The objects' opaque geometry stops a ray in the hardware, as the structure's does (xgpu_vulkan_rt.c's
// rt_instance_of), so the objects left out are left out after the walk: where the hit it ends on is one of theirs,
// the walk is made again in the scene's twin, whose object triangles are every one a candidate (scene_candidates), each
// left out or taken as it comes, which is what the walk was before. The first walk is exact where it ends on nothing (it met no opaque
// surface, so no candidate was skipped but those left out) or on a surface taken (any blocks it).
float visible_through(vec3 origin, vec3 d, float t_max, int receiver, uint owner, uint carrier, uint mask,
    bool tint, out vec3 through)
{
    vec3 unit = normalize(d);
    vec2 cone = vec2(pixel_wide(origin), 0.0);
    rayQueryEXT q;
    for (uint walk = 0u; walk < 2u; walk++)
    {
        through = vec3(1.0);
        RAY_WALK(q, if (walk == 0u)
            rayQueryInitializeEXT(q, scene, gl_RayFlagsTerminateOnFirstHitEXT, mask, origin, 0.0, d, t_max);
        else
            rayQueryInitializeEXT(q, scene_candidates, gl_RayFlagsTerminateOnFirstHitEXT, mask, origin, 0.0, d, t_max))
        {
            int candidate = rayQueryGetIntersectionInstanceCustomIndexEXT(q, false);
            bool taken = candidate == 0 ||
                (uint(candidate) != owner && uint(candidate) != carrier && candidate != receiver);
            if (!taken)
                continue;
            vec3 let_through;
            if (candidate_taken(q, unit, cone, true, tint, uintBitsToFloat(0x7f800000u), let_through))
                rayQueryConfirmIntersectionEXT(q);
            else
                through *= let_through;
        }
        if (rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT)
            break;
        int hit = rayQueryGetIntersectionInstanceCustomIndexEXT(q, true);
        if (walk == 1u || hit == 0 || (uint(hit) != owner && uint(hit) != carrier && hit != receiver))
        {
            through = vec3(0.0);
            return 0.0;
        }
    }
    // (the weapon's pixel, its ray from the eye: the world shadows it where it shadows the eye, and the weapon and
    // hands shadow it where they stand between its own point and where the ray ends (the light's point, or along the
    // sun's direction): their own instances alone, as placed in the world where they are drawn (world_rt.c). Its
    // point lifted off its surface as a traced hit's is (ray_lift), on the side the eye sees)
    if (from_eye && all(equal(origin, pass.camera[0].xyz)))
    {
        vec3 n = dot(weapon_normal, pass.camera[0].xyz - weapon_point) < 0.0 ? -weapon_normal : weapon_normal;
        vec3 start = weapon_point + n * ray_lift(weapon_point), to = origin + unit * t_max - start;
        float length_to = length(to);
        if (!(length_to > 0.0))
            return 1.0;
        vec3 along = to / length_to;
        rayQueryEXT own;
        RAY_WALK(own, rayQueryInitializeEXT(own, scene, gl_RayFlagsTerminateOnFirstHitEXT, MASK_FIRST_PERSON, start,
            0.0, along, length_to))
        {
            if (alpha_passes(own, along, cone))
                rayQueryConfirmIntersectionEXT(own);
        }
        if (rayQueryGetIntersectionTypeEXT(own, true) != gl_RayQueryCommittedIntersectionNoneEXT)
        {
            through = vec3(0.0);
            return 0.0;
        }
    }
    return 1.0;
}

// ... whether it is clear alone (1 or 0: the transparent surfaces block nothing), for a choice or a test; and the
// light it lets through (visible_through's through), for the light itself
float visible_from(vec3 origin, vec3 d, float t_max, int receiver, uint owner, uint carrier, uint mask)
{
    vec3 through;
    return visible_through(origin, d, t_max, receiver, owner, carrier, mask, false, through);
}

vec3 through_from(vec3 origin, vec3 d, float t_max, int receiver, uint owner, uint carrier, uint mask)
{
    vec3 through;
    visible_through(origin, d, t_max, receiver, owner, carrier, mask, true, through);
    return through;
}

float visible_by(vec3 origin, vec3 d, float t_max, int receiver, uint owner, uint mask)
{
    return visible_from(origin, d, t_max, receiver, owner, owner, mask);
}

vec3 through_by(vec3 origin, vec3 d, float t_max, int receiver, uint owner, uint mask)
{
    return through_from(origin, d, t_max, receiver, owner, owner, mask);
}

vec3 through_visible(vec3 origin, vec3 d, float t_max, int receiver)
{
    return through_by(origin, d, t_max, receiver, pass.owners.x, MASK_SHADOW);
}

// a point of the unit disk for xi in [0, 1)^2 (Shirley and Chiu's concentric map: strata stay strata)
vec2 concentric(vec2 xi)
{
    vec2 o = xi * 2.0 - 1.0;
    if (o.x == 0.0 && o.y == 0.0)
        return vec2(0.0);
    float r, theta;
    if (abs(o.x) > abs(o.y))
    {
        r = o.x;
        theta = 0.78539816 * (o.y / o.x);
    }
    else
    {
        r = o.y;
        theta = 1.57079633 - 0.78539816 * (o.x / o.y);
    }
    return r * vec2(cos(theta), sin(theta));
}

// the flashlight's irradiance at p (normal n: the geometric one; shaded: the guides' bump-mapped one): the gel and falloff as the game's decoding has them (gamma, so
// raised to 2.2 here), the cosine at the receiver and one shadow ray to a point of the disk, stratified over the
// frames by the R2 sequence from a per-pixel start
vec2 stratified(ivec2 pixel, float salt);
vec3 flashlight(vec3 p, vec3 n, vec3 shaded, ivec2 pixel, int receiver)
{
    vec3 f = pass.forward.xyz, u = pass.up.xyz, s = pass.left.xyz;
    vec3 v = p - pass.light.xyz;
    float z = dot(v, f), width = max(pass.color.w, 1.0e-4);
    if (z <= 1.0e-4)
        return vec3(0.0);
    float a = dot(v, s) / (z * width), b = dot(v, u) / (z * width);
    if (abs(a) >= 1.0 || abs(b) >= 1.0)
        return vec3(0.0);
    float gel = cookie(a, b);
    if (gel <= 0.0)
        return vec3(0.0);
    // (the disk's point for this pixel and frame)
    vec2 xi = stratified(pixel, 0.0);
    vec2 disk = concentric(xi) * pass.forward.w;
    vec3 emitter = pass.lamp.xyz + normalize(s) * disk.x + normalize(u) * disk.y;
    vec3 to = emitter - p;
    float d = length(to);
    vec3 l = to / max(d, 1.0e-6);
    float facing = dot(n, l), emitting = dot(normalize(f), -l);
    // (the range window: (1 - (d / r)^4)^2, smooth, 0 only at the tag's radius)
    float x = d * abs(pass.light.w), window = clamp(1.0 - x * x * x * x, 0.0, 1.0);
    window *= window;
    if (facing <= 0.0 || emitting <= 0.0 || window <= 0.0)
        return vec3(0.0);
    vec3 seen = vec3(1.0);
    if ((pass.control.w & VISIBILITY) != 0)
    {
        // (off the surface by a little more far away, where the distance's float has less room)
        vec3 origin = ray_origin(p, n);
        seen = through_visible(origin, normalize(emitter - origin), max(length(emitter - origin) - 0.01, 0.0),
            receiver);
    }
    // (a disk emitter's irradiance: its intensity (the gel's angular profile, linear, by the power's scale) by
    // the cosines at the receiver and the emitter over the distance squared, in the range window)
    // (the receiver's cosine by its shaded, bump-mapped normal, the guides'; the geometric one decides which side is
    // lit and where the shadow rays start)
    return pow(max(pass.color.rgb * gel, vec3(0.0)), vec3(2.2)) * seen *
        (pass.lamp.w * max(dot(shaded, l), 0.0) * emitting * window /
        max(d * d, max(pass.forward.w * pass.forward.w, 1.0e-8)));
}

// ---------- W2: every light

// the light table's texel of a row: 0 the emitter's middle and radius, 1 forward and 1 / range (0 none), 2 up and
// the cone's inner cosine, 3 left and its outer one (-1 none), 4 the linear power and the kind (less than 0: not this
// pass's), 5 the owner, the gel's slot (-1 none), its half width, a sun's angular diameter (another light's: the instance it leaves unlit, 0 none: its owner where its tag says "don't light own object" or it is a projectile's, xgpu_vulkan_lt.c), 6 x the row this light
// had the frame before (-1 none) and y the row now of the light that had this row the frame before (-1 none)
vec4 row_texel(int row, int texel)
{
    return texelFetch(light_table, ivec2(texel, row), 0);
}

float luminance_of(vec3 c)
{
    return dot(c, vec3(0.2126, 0.7152, 0.0722));
}

// a hash's floats in [0, 1) (PCG's)
uint hash_next(inout uint h)
{
    h = h * 747796405u + 2891336453u;
    uint w = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
    return (w >> 22u) ^ w;
}

float random(inout uint h)
{
    return float(hash_next(h) >> 8) * (1.0 / 16777216.0);
}

// the pixel's point and frame's R2 point, shifted by salt (each light its own strata): over the frames each pixel
// walks the R2 sequence from a start of its own, its start the hash of the pixel (white noise across the screen: no
// screen-space dither or pattern shared between pixels, which Ray Reconstruction would read as signal)
vec2 stratified(ivec2 pixel, float salt)
{
    const vec2 r2 = vec2(0.75487766624669276, 0.56984029099805327);
    vec2 start = vec2(pcg4d(uvec4(uvec2(pixel), 0x52325354u, 0u)).xy >> 8) * (1.0 / 16777216.0);
#ifdef LT_PART_STORE
    float frame = strata_frame >= 0.0 ? strata_frame : pass.history.y;
    return fract(start + (frame + salt * 7.0) * r2 + vec2(0.3819660113 * salt, 0.6180339887 * salt));
#else
    return fract(start + (pass.history.y + salt * 7.0) * r2 + vec2(0.3819660113 * salt, 0.6180339887 * salt));
#endif
}

// ---------- one shadow ray a shading point (a secondary hit's: lt/indirect.glsl's hit_layers; ~/dev/rt2-speed-architecture.md)
// A point's direct light is a sum of estimates, each an unshadowed light e_k (its sample's f W, a sun's unblocked
// irradiance, ...) times the visibility V_k of its own ray. One of them is chosen, with chance P_k = lum(e_k) / sum
// lum(e_j) (one-sample MIS over the sum's terms, Veach 1997: any chance that is not 0 where the term is not), its ray
// traced, and the estimate is e_k V_k / P_k: unbiased for the whole sum (its expectation sum_k P_k e_k V_k / P_k),
// whatever the chances, as no chance depends on a visibility. Where every term is seen, its luminance is exact
// (lum(e_k) / P_k = sum lum(e_j)): only the terms' colours and their shadows are left as noise. A term with no ray
// (t 0: a light touching the receiver) is added as it is. A layer (0, 1, 2) keeps the radiance cache's static,
// dynamic and narrow suns' light apart: the chosen term's light goes to its own layer.
vec3 one_known[3];
vec3 one_e;
float one_total, one_w;
vec3 one_origin, one_d;
float one_t;
int one_receiver, one_layer;
uint one_owner, one_carrier, one_mask;
#ifdef LT_PART_STORE
// (the light store's samples, lt/store_bake.glsl: the level's light sources' terms (one_tag 1 while lt/di.glsl's kind 0
// adds its own) apart too: their light in one_level and its direction, each term's luminance times its unit direction,
// in one_level_d; the store's direct layer)
int one_tag = 0, one_tag_chosen = 0;
vec3 one_level = vec3(0.0), one_level_d = vec3(0.0);
#endif

void one_begin()
{
    one_known[0] = one_known[1] = one_known[2] = one_e = vec3(0.0);
    one_total = one_w = 0.0;
    one_layer = -1;
#ifdef LT_PART_STORE
    one_tag_chosen = 0;
    one_level = one_level_d = vec3(0.0);
#endif
}

void one_add(vec3 e, vec3 origin, vec3 d, float t, int receiver, uint owner, uint carrier, uint mask, int layer,
    float u)
{
    if (!(dot(e, e) > 0.0) || any(isinf(e)) || any(isnan(e)))
        return;
    if (!(t > 0.0))
    {
        one_known[layer] += e;
#ifdef LT_PART_STORE
        if (one_tag == 1)
        {
            one_level += e;
            one_level_d += luminance_of(e) * d;
        }
#endif
        return;
    }
    float w = luminance_of(e);
    if (!(w > 0.0))
        return;
    one_total += w;
    if (u * one_total < w)
    {
        one_e = e;
        one_w = w;
        one_origin = origin;
        one_d = d;
        one_t = t;
        one_receiver = receiver;
        one_owner = owner;
        one_carrier = carrier;
        one_mask = mask;
        one_layer = layer;
#ifdef LT_PART_STORE
        one_tag_chosen = one_tag;
#endif
    }
}

// the chosen term's light (its ray traced), into its layer; the known terms with it
void one_end(out vec3 layer0, out vec3 layer1, out vec3 layer2)
{
    layer0 = one_known[0];
    layer1 = one_known[1];
    layer2 = one_known[2];
    if (one_layer < 0 || !(one_w > 0.0))
        return;
#ifdef LT_PART_STORE
    vec3 seen = through_from(one_origin, one_d, one_t, one_receiver, one_owner, one_carrier, one_mask & one_mask_keep);
#else
    vec3 seen = through_from(one_origin, one_d, one_t, one_receiver, one_owner, one_carrier, one_mask);
#endif
    vec3 e = one_e * (one_total / one_w) * seen;
#ifdef LT_PART_STORE
    if (one_tag_chosen == 1)
    {
        one_level += e;
        one_level_d += luminance_of(e) * one_d;
    }
#endif
    if (one_layer == 0)
        layer0 += e;
    else if (one_layer == 1)
        layer1 += e;
    else
        layer2 += e;
}

// the cell's lights (the grid's mask about p: xgpu.h's dynamic lights' cells; the shadow rays stand in for the
// clusters' walk)
uvec4 cell_lights(vec3 p)
{
    vec3 offset = p - pass.grid[0].xyz;
    vec3 c = sign(offset) * log2(1.0 + abs(offset) * pass.grid[1].w) * pass.grid[1].xyz + vec3(16.0, 16.0, 8.0);
    ivec3 i = clamp(ivec3(floor(c)), ivec3(0), ivec3(31, 31, GRID_Z - 1));
    return texelFetch(cells, i, 0);
}

// the range window (1 - (d / r)^4)^2
float range_window(float d, float inverse_range)
{
    float x = d * inverse_range, w = clamp(1.0 - x * x * x * x, 0.0, 1.0);
    return w * w;
}

// a cone's ramp at the emitter's cosine e (inner, outer: -1 none)
float cone_ramp(float e, float inner, float outer)
{
    if (outer <= -1.0)
        return 1.0;
    if (inner <= outer)
        return e > outer ? 1.0 : 0.0;
    return clamp((e - outer) / (inner - outer), 0.0, 1.0);
}

// a row's gel toward p (t6: its texel 6, z its entry plus 1 among the gels; v = p less the light's place; f, left, up
// its gel frame, texels 1 to 3): the gel's colour, linear (the game's gel pass multiplies the light's colour by it, in
// gamma), the cube map looked up by v in that frame, forward, left and up its x, y and z, as the pass's program does
vec3 gel_cube(vec4 t6, vec3 v, vec3 f, vec3 left, vec3 up)
{
    // (none where texel 6 holds a gel's origin instead, w 1: the view's flashlight's row, its cookie's)
    if (t6.w > 0.5 || t6.z < 0.5)
        return vec3(1.0);
    vec3 c = textureLod(gels[nonuniformEXT(int(t6.z) - 1)], vec3(dot(v, f), dot(v, left), dot(v, up)), 0.0).rgb;
    return pow(max(c, vec3(0.0)), vec3(2.2));
}

// a row's light at p, unshadowed, from its emitter's middle (the RIS's target and the heroes' ranking): luminance
float light_estimate(int row, vec3 p, vec3 shaded)
{
    vec4 t0 = row_texel(row, 0), t1 = row_texel(row, 1), t4 = row_texel(row, 4);
    int kind = int(t4.w);
    if (t4.w < 0.0 || kind == DIRECTIONAL)
        return 0.0;
    vec3 to = t0.xyz - p;
    float d2 = max(dot(to, to), 1.0e-8), d = sqrt(d2);
    vec3 l = to / d;
    float facing = max(dot(shaded, l), 0.0), window = range_window(d, t1.w);
    if (facing <= 0.0 || window <= 0.0)
        return 0.0;
    float r2 = t0.w * t0.w, e = dot(t1.xyz, -l), profile;
    if (kind == SPOT)
    {
        vec4 t2 = row_texel(row, 2), t3 = row_texel(row, 3);
        profile = e > 0.0 ? cone_ramp(e, t2.w, t3.w) * e / max(d2, r2) : 0.0;
    }
    else if (kind == PANEL)
        profile = e > 0.0 ? e * r2 / (r2 + d2) : 0.0;
    else
        profile = 1.0 / max(d2, r2);
    vec4 t6 = row_texel(row, 6);
    if (t6.w < 0.5 && t6.z > 0.5 && profile > 0.0)
        return luminance_of(t4.rgb * gel_cube(t6, p - t0.xyz, t1.xyz, row_texel(row, 3).xyz, row_texel(row, 2).xyz)) *
            profile * facing * window;
    return luminance_of(t4.rgb) * profile * facing * window;
}

// how far about a light's middle its emitter's body reaches (its own glow, a bolt's body, the weapon it is on): the
// shadow rays end short of it, and a bounce ray that meets a surface within it has met the light itself
// (lt/indirect.glsl's direct_one)
float emitter_body(float radius)
{
    return radius;
}

// the instance of the object a row's light is on (texel 7's w; 0 none): its own body does not shadow it, as its top
// parent's (texel 5's x) does not. A light on a part of a vehicle (a burning wreck's flames on their own attached
// object) sits inside that part's hull, so every ray from it would start blocked. Engines leave a light's owner out
// of its shadow rays for the same reason
uint light_carrier(int row)
{
    return uint(row_texel(row, 7).w);
}

// a row's light at p with one point of its emitter (xi) and, with shadow, one ray to it: point a sphere (its disk
// facing p), spot a disk facing forward in its cone (its gel the angular profile), panel a one-sided Lambertian disk
vec3 light_sample(int row, vec3 p, vec3 n, vec3 shaded, vec2 xi, int receiver, bool shadow)
{
    vec4 t0 = row_texel(row, 0), t1 = row_texel(row, 1), t4 = row_texel(row, 4), t5 = row_texel(row, 5);
    int kind = int(t4.w);
    if (t4.w < 0.0 || kind == DIRECTIONAL)
        return vec3(0.0);
    // (the instance it leaves unlit: its tag's "don't light own object", a projectile's own body)
    if (receiver != 0 && int(t5.w) == receiver)
        return vec3(0.0);
    vec3 centre = t0.xyz, f = t1.xyz;
    float radius = t0.w;
    vec2 disk = concentric(xi) * radius;
    vec3 emitter;
    vec4 t2 = row_texel(row, 2), t3 = row_texel(row, 3);
    if (kind == POINT)
    {
        vec3 w = normalize(p - centre);
        vec3 a = normalize(abs(w.z) < 0.9 ? cross(w, vec3(0.0, 0.0, 1.0)) : cross(w, vec3(1.0, 0.0, 0.0)));
        emitter = centre + a * disk.x + cross(w, a) * disk.y;
    }
    else
        emitter = centre + t3.xyz * disk.x + t2.xyz * disk.y;
    vec3 to = emitter - p;
    float d2 = max(dot(to, to), 1.0e-8), d = sqrt(d2);
    vec3 l = to / d;
    float facing = dot(n, l), window = range_window(d, t1.w);
    if (facing <= 0.0 || window <= 0.0)
        return vec3(0.0);
    float r2 = radius * radius, e = dot(f, -l);
    vec3 power = t4.rgb;
    float profile;
    if (kind == SPOT)
    {
        if (e <= 0.0)
            return vec3(0.0);
        profile = cone_ramp(e, t2.w, t3.w) * e / max(d2, r2);
        // (a gel: the cells' cookie, linear, in the light's frame at its half width)
        if (t5.y >= 0.0 && t5.z > 0.0)
        {
            vec3 v = p - centre;
            float z = dot(v, f);
            if (z <= 1.0e-4)
                return vec3(0.0);
            float ga = dot(v, t3.xyz) / (z * t5.z), gb = dot(v, t2.xyz) / (z * t5.z);
            if (abs(ga) >= 1.0 || abs(gb) >= 1.0)
                return vec3(0.0);
            profile *= pow(max(cookie(ga, gb), 0.0), 2.2);
        }
    }
    else if (kind == PANEL)
    {
        if (e <= 0.0)
            return vec3(0.0);
        profile = e * r2 / (r2 + d2);
    }
    else
        profile = 1.0 / max(d2, r2);
    float lit = profile * max(dot(shaded, l), 0.0) * window;
    if (lit <= 0.0)
        return vec3(0.0);
    // (a gel's cube map: gel_cube)
    power *= gel_cube(row_texel(row, 6), p - centre, f, t3.xyz, t2.xyz);
    if (all(lessThanEqual(power, vec3(0.0))))
        return vec3(0.0);
    if (shadow)
    {
        vec3 origin = ray_origin(p, n);
        vec3 ray = emitter - origin;
        float length_to = length(ray);
        // (ending short of the emitter: its own glow, a bolt's body, the weapon it is on: emitter_body's reach)
        float t_max = length_to - emitter_body(radius);
        if (t_max > 0.0)
            power *= through_from(origin, ray / length_to, t_max, receiver, uint(t5.x), light_carrier(row),
                MASK_SHADOW);
    }
    return power * lit;
}

// ---------- the level's light sources (~/dev/rt2-realtime-design.md section 11): each a group of triangles of one
// radiance (Lambertian, one-sided, toward the triangle's winding), sampled as area lights: a group drawn by its
// light about p (its cell's, the grid's: power over the distance squared at the cell, the cell's strongest) mixed
// with its share of the level's power (EMITTER_LEVEL_SHARE: no group is never drawn), a triangle of it by its area
// and a point of that uniformly, one shadow ray. The pass's irradiance is the true one over pi: L cos cos' A / d^2 / pi

vec4 emitter_texel(int k)
{
    return texelFetch(light_table, ivec2(k & 7, EMITTER_ROW + (k >> 3)), 0);
}

// p's cell's first texel (-1 off the grid)
int emitter_cell(vec3 p)
{
    ivec3 c = ivec3(floor((p - pass.emitter_grid.xyz) * pass.emitter_grid.w));
    if (any(lessThan(c, ivec3(0))) || any(greaterThanEqual(c, pass.emitter_counts.xyz)))
        return -1;
    return pass.emitter_bases.y + (EMITTER_CELL_GROUPS / 2) * (c.x + pass.emitter_counts.x * (c.y + pass.emitter_counts.y * c.z));
}

// a group by the level's power (its cumulative share, texel 0's w): a binary search
int emitter_level_pick(float u)
{
    int low = 0, high = pass.emitter_counts.w - 1;
    while (low < high)
    {
        int middle = (low + high) >> 1;
        if (emitter_texel(2 * middle).w > u)
            high = middle;
        else
            low = middle + 1;
    }
    return low;
}

// the cell's entries (EMITTER_CELL_GROUPS groups, each with its chance up to and with it), read once a receiver
vec4 emitter_cell_texels[EMITTER_CELL_GROUPS / 2];

void emitter_cell_read(int cell)
{
    for (int k = 0; k < EMITTER_CELL_GROUPS / 2; k++)
        emitter_cell_texels[k] = cell >= 0 ? emitter_texel(cell + k) : vec4(-1.0, 2.0, -1.0, 2.0);
}

// the cell's chance of a group (its entries'), and with u its pick (-1 none)
float emitter_cell_chance(int group, float u, out int picked)
{
    float before = 0.0, chance = 0.0;
    picked = -1;
    for (int k = 0; k < EMITTER_CELL_GROUPS / 2; k++)
    {
        vec4 t = emitter_cell_texels[k];
        for (int half_ = 0; half_ < 2; half_++)
        {
            float g = half_ == 0 ? t.x : t.z, up_to = half_ == 0 ? t.y : t.w;
            if (g < 0.0)
                return chance;
            if (int(g) == group)
                chance = up_to - before;
            if (picked < 0 && u < up_to)
                picked = int(g);
            before = up_to;
        }
    }
    return chance;
}

// a point of a light source's triangle (tri, its edges' coordinates ab) and its light at p unshadowed in area measure
// (radiance x cos x cos' / d^2 / pi, the pass's units): 0 where it faces away or is behind p
vec3 emitter_light(vec3 p, vec3 n, vec3 shaded, int tri, vec2 ab, out vec3 q)
{
    vec4 t0 = emitter_texel(pass.emitter_bases.x + 3 * tri), t1 = emitter_texel(pass.emitter_bases.x + 3 * tri + 1),
        t2 = emitter_texel(pass.emitter_bases.x + 3 * tri + 2);
    q = t0.xyz + t1.xyz * ab.x + t2.xyz * ab.y;
    vec3 to = q - p;
    float d2 = max(dot(to, to), 1.0e-6);
    vec3 l = to * inversesqrt(d2);
    float emitting = dot(normalize(cross(t1.xyz, t2.xyz)), -l), lit = max(dot(shaded, l), 0.0);
    if (emitting <= 0.0 || dot(n, l) <= 0.0 || lit <= 0.0)
        return vec3(0.0);
    // (the distance squared no less than a hundredth of a world unit's: a receiver touching a lamp)
    return emitter_texel(2 * int(t1.w) + 1).rgb * (lit * emitting / (max(d2, 0.01) * 3.14159265));
}

// the light of q (an object lamp's point) that reaches p (normal n): whether it is seen, the lamp's own object (owner)
// left out, and through what (through_by)
vec3 emitter_visible_by(vec3 p, vec3 n, vec3 q, uint owner)
{
    vec3 origin = ray_origin(p, n);
    vec3 ray = q - origin;
    float length_to = length(ray);
    float t_max = length_to - 0.02;
    return t_max > 0.0 ?
        through_by(origin, ray / length_to, t_max, -1, owner == 0u ? 0xffffffffu : owner, MASK_SHADOW) : vec3(0.0);
}

// the light of q (a light source's point) that reaches p (normal n), the receiver's own object left out: whether it
// is seen, and through what (through_by)
vec3 emitter_visible(vec3 p, vec3 n, vec3 q, int receiver)
{
    vec3 origin = ray_origin(p, n);
    vec3 ray = q - origin;
    float length_to = length(ray);
    // (ending short of the lamp's own surface, 0.01 under the light)
    float t_max = length_to - 0.02;
    return t_max > 0.0 ? through_by(origin, ray / length_to, t_max, receiver, 0xffffffffu, MASK_SHADOW) : vec3(0.0);
}

// ---------- the objects' own lamps (xgpu_vulkan_lt.c's lt_object_lamp_rows): a model's self-illuminated triangles where
// they glow, placed with the object this frame (a Pelican's bay strips), Lambertian and one-sided toward the winding
// (both sides: an additive part drawn from both, a Covenant shield's shell):
// RIS over candidates drawn by power and area, one shadow ray, every instance counted (its own object's other surfaces
// shadow a lamp too). The pass's units, as emitter_light's

// (the re-shade's (GRADIENT) the frame before's lamps, as that frame's sample drew them: xgpu_vulkan_lt.c's
// LT_OBJECT_LAMP_BEFORE_ROW)
vec4 lamp_texel(int k)
{
    int first = (pass.control.w & GRADIENT) != 0 ? OBJECT_LAMP_ROW - 256 : OBJECT_LAMP_ROW;
    return texelFetch(light_table, ivec2(k & 7, first + (k >> 3)), 0);
}

int lamp_pick(float u)
{
    int low = 0, high = pass.emitter_bases.w - 1;
    while (low < high)
    {
        int middle = (low + high) >> 1;
        if (lamp_texel(4 * middle).w > u)
            high = middle;
        else
            low = middle + 1;
    }
    return low;
}

vec3 lamp_light(vec3 p, vec3 n, vec3 shaded, int lamp, vec2 ab, out vec3 q)
{
    vec4 t0 = lamp_texel(4 * lamp), t1 = lamp_texel(4 * lamp + 1), t2 = lamp_texel(4 * lamp + 2);
    q = t0.xyz + t1.xyz * ab.x + t2.xyz * ab.y;
    vec3 to = q - p;
    float d2 = max(dot(to, to), 1.0e-6);
    vec3 l = to * inversesqrt(d2);
    float emitting = dot(normalize(cross(t1.xyz, t2.xyz)), -l), lit = max(dot(shaded, l), 0.0);
    // (an additive part drawn from both sides glows toward both: t2.w odd; t2.w is owner x 4 + additive x 2 + that)
    if (mod(t2.w, 2.0) > 0.5)
        emitting = abs(emitting);
    if (emitting <= 0.0 || dot(n, l) <= 0.0 || lit <= 0.0)
        return vec3(0.0);
    return lamp_texel(4 * lamp + 3).rgb * (lit * emitting / (max(d2, 0.01) * 3.14159265));
}

vec3 object_lamp_sample(vec3 p, vec3 n, vec3 shaded, int candidates, inout uint h, bool shadow)
{
    if (pass.emitter_bases.w <= 0)
        return vec3(0.0);
    float w_sum = 0.0, chosen_target = 0.0;
    vec3 chosen_f = vec3(0.0), chosen_q = vec3(0.0);
    int chosen = 0;
    for (int k = 0; k < candidates; k++)
    {
        int lamp = lamp_pick(random(h));
        float x = random(h), y = random(h), s = sqrt(x);
        vec3 q;
        vec3 f = lamp_light(p, n, shaded, lamp, vec2(s * (1.0 - y), s * y), q);
        float density = lamp_texel(4 * lamp + 3).w / max(lamp_texel(4 * lamp + 1).w, 1.0e-8);
        float target = luminance_of(f);
        if (target <= 0.0 || density <= 0.0)
            continue;
        float w = target / density;
        w_sum += w;
        if (random(h) * w_sum < w)
        {
            chosen_f = f;
            chosen_q = q;
            chosen_target = target;
            chosen = lamp;
        }
    }
    if (chosen_target <= 0.0)
        return vec3(0.0);
    vec3 e = chosen_f * (w_sum / (float(candidates) * chosen_target));
    // (an additive part's glow is drawn over its object, a shell about its body (a Covenant turret's energy about
    // its column, a shield's about its frame): its own object's surfaces do not shadow it, as the original draws
    // it over them; a self-illuminated triangle's (a Pelican's bay strips) do. Its owner in the table's t2.w / 4)
    if (!shadow)
        return e;
    float w2 = lamp_texel(4 * chosen + 2).w;
    if (mod(w2, 4.0) >= 2.0)
        return e * emitter_visible_by(p, n, chosen_q, uint(floor(w2 * 0.25)));
    return e * emitter_visible(p, n, chosen_q, -1);
}

// one candidate point of the level's light sources for p: u the group's choice, xi the point's. Out: its triangle
// and coordinates, its light at p unshadowed (emitter_light) and the chance density of drawing it (per world unit
// squared); false none
bool emitter_candidate(vec3 p, vec3 n, vec3 shaded, int cell, float u, vec2 xi, out int tri, out vec2 ab, out vec3 f,
    out float density)
{
    int group, picked;
    tri = -1;
    ab = vec2(0.0);
    f = vec3(0.0);
    density = 0.0;
    float level_share = cell >= 0 ? EMITTER_LEVEL_SHARE : 1.0;
    if (u < level_share)
        group = emitter_level_pick(u / level_share);
    else
    {
        emitter_cell_chance(-1, (u - level_share) / (1.0 - level_share), picked);
        group = picked;
    }
    if (group < 0)
        return false;
    vec4 g0 = emitter_texel(2 * group), g1 = emitter_texel(2 * group + 1);
    float chance = level_share * g1.w;
    if (cell >= 0)
        chance += (1.0 - level_share) * emitter_cell_chance(group, 2.0, picked);
    if (chance <= 0.0 || g0.z <= 0.0)
        return false;
    // (a triangle by its area: the group's areas up to and with each, a binary search)
    float a = xi.x * g0.z;
    int low = int(g0.x), high = int(g0.x) + int(g0.y) - 1;
    while (low < high)
    {
        int middle = (low + high) >> 1;
        if (emitter_texel(pass.emitter_bases.x + 3 * middle).w > a)
            high = middle;
        else
            low = middle + 1;
    }
    float before = low > int(g0.x) ? emitter_texel(pass.emitter_bases.x + 3 * (low - 1)).w : 0.0;
    float top = emitter_texel(pass.emitter_bases.x + 3 * low).w;
    float x = clamp((a - before) / max(top - before, 1.0e-12), 0.0, 1.0), s = sqrt(x);
    tri = low;
    ab = vec2(s * (1.0 - xi.y), s * xi.y);
    vec3 q;
    f = emitter_light(p, n, shaded, tri, ab, q);
    density = chance / g0.z;
    return true;
}

// RIS over candidates of the level's light sources at p (each drawn by its group's light about p and its area,
// weighted by its own unshadowed light there): the one chosen (tri -1 none), its light, and its weight W (the sum of
// the weights over the candidates and its target)
struct EmitterPick
{
    int tri;
    vec2 ab;
    vec3 f;
    float w;
};

EmitterPick emitter_ris(vec3 p, vec3 n, vec3 shaded, int candidates, inout uint h)
{
    EmitterPick pick = EmitterPick(-1, vec2(0.0), vec3(0.0), 0.0);
    if (pass.emitter_counts.w <= 0)
        return pick;
    int cell = emitter_cell(p + n * 0.02);
    // (a cell no group lights: the level's power alone)
    if (cell >= 0 && emitter_texel(cell).x < 0.0)
        cell = -1;
    emitter_cell_read(cell);
    float w_sum = 0.0, chosen_target = 0.0;
    for (int k = 0; k < candidates; k++)
    {
        int tri;
        vec2 ab;
        vec3 f;
        float density;
        float u = random(h);
        vec2 xi = vec2(random(h), random(h));
        if (!emitter_candidate(p, n, shaded, cell, u, xi, tri, ab, f, density) || density <= 0.0)
            continue;
        float target = luminance_of(f);
        if (target <= 0.0)
            continue;
        float w = target / density;
        w_sum += w;
        if (random(h) * w_sum < w)
        {
            pick.tri = tri;
            pick.ab = ab;
            pick.f = f;
            chosen_target = target;
        }
    }
    pick.w = chosen_target > 0.0 ? w_sum / (float(candidates) * chosen_target) : 0.0;
    return pick;
}

// the level's light sources' light at p: RIS, one shadow ray to the one chosen
vec3 emitter_sample(vec3 p, vec3 n, vec3 shaded, int candidates, inout uint h, int receiver, bool shadow)
{
    EmitterPick pick = emitter_ris(p, n, shaded, candidates, h);
    if (pick.tri < 0 || pick.w <= 0.0)
        return vec3(0.0);
    vec3 q;
    emitter_light(p, n, shaded, pick.tri, pick.ab, q);
    return pick.f * pick.w * (shadow ? emitter_visible(p, n, q, receiver) : vec3(1.0));
}

// ---------- ReSTIR over the level's light sources (~/dev/rt2-realtime-design.md section 11): a pixel's reservoir in
// the reservoirs' right half (from x = the window's width): x its triangle x 64 + its count M (-1 none), y and z the
// point's edge coordinates, w its weight W. RESERVOIR's right half draws this frame's: RIS's pick, its visibility
// traced (an unseen pick keeps its count, its weight 0), merged with the frame before's at the same surface (its count
// capped before the merge so that the sum is at most EMITTER_M_CAP; its sample's light and visibility at p found
// again: the validation); the main draw reuses it spatially and traces the one chosen. The targets: the light at p
// with its visibility (the temporal draw's), unshadowed (the spatial merge's, each neighbour's sample seen from
// there; the final ray decides)
struct EmitterReservoir
{
    int tri;
    vec2 ab;
    float m, w;
};

EmitterReservoir emitter_reservoir_read(vec4 t)
{
    if (t.x < 0.0)
        return EmitterReservoir(-1, vec2(0.0), 0.0, 0.0);
    int packed = int(t.x + 0.5);
    return EmitterReservoir(packed >> 6, t.yz, float(packed & 63), max(t.w, 0.0));
}

vec4 emitter_reservoir_write(EmitterReservoir r)
{
    return r.tri >= 0 ? vec4(float(r.tri * 64 + int(r.m)), r.ab, r.w) : vec4(-1.0, 0.0, 0.0, 0.0);
}

// merged into r (w_sum its running sum, target its sample's): another reservoir's sample by its target at p
void emitter_reservoir_merge(inout EmitterReservoir r, inout float w_sum, inout float target, EmitterReservoir other,
    float other_target, float u)
{
    float w = other_target * other.w * other.m;
    r.m += other.m;
    if (other.tri < 0 || w <= 0.0)
        return;
    w_sum += w;
    if (u * w_sum < w)
    {
        r.tri = other.tri;
        r.ab = other.ab;
        target = other_target;
    }
}

// a reservoir: its light's row (-1 none), the sum of the weights, its count, the chosen one's target
struct Reservoir
{
    int row;
    float w_sum, m, target;
};

bool reservoir_update(inout Reservoir r, int row, float w, float target, float u)
{
    r.w_sum += w;
    if (w > 0.0 && u * r.w_sum < w)
    {
        r.row = row;
        r.target = target;
        return true;
    }
    return false;
}

// the chosen one's weight (W: 1 / its pdf, as RIS has it)
float reservoir_weight(Reservoir r)
{
    return r.row >= 0 && r.target > 0.0 && r.m > 0.0 ? r.w_sum / (r.m * r.target) : 0.0;
}

// the pixel's heroes: the two strongest of its cell's lights (by light_estimate), and how many others there are
void heroes(vec3 p, vec3 shaded, uvec4 mask, out int h0, out int h1, out int others)
{
    float best0 = 0.0, best1 = 0.0;
    int count = 0;
    h0 = -1;
    h1 = -1;
    for (int word = 0; word < 4; word++)
    {
        uint bits = mask[word];
        while (bits != 0u)
        {
            int row = word * 32 + findLSB(bits);
            bits &= bits - 1u;
            if (row >= pass.lights.x)
                break;
            float s = light_estimate(row, p, shaded);
            if (s <= 0.0)
                continue;
            count++;
            if (s > best0)
            {
                best1 = best0;
                h1 = h0;
                best0 = s;
                h0 = row;
            }
            else if (s > best1)
            {
                best1 = s;
                h1 = row;
            }
        }
    }
    others = count - (h0 >= 0 ? 1 : 0) - (h1 >= 0 ? 1 : 0);
    if ((pass.lights.z & LIGHTS_HEROES) == 0)
    {
        others = count;
        h0 = h1 = -1;
    }
}

// the k-th of the cell's lights that is lit there and no hero (-1 none)
int other_light(vec3 p, vec3 shaded, uvec4 mask, int h0, int h1, int k)
{
    for (int word = 0; word < 4; word++)
    {
        uint bits = mask[word];
        while (bits != 0u)
        {
            int row = word * 32 + findLSB(bits);
            bits &= bits - 1u;
            if (row >= pass.lights.x)
                return -1;
            if (row == h0 || row == h1 || light_estimate(row, p, shaded) <= 0.0)
                continue;
            if (k-- == 0)
                return row;
        }
    }
    return -1;
}

// RIS over the non-hero lights: 8 candidates drawn evenly from them (all of them where there are no more than 8)
Reservoir ris(vec3 p, vec3 shaded, uvec4 mask, int h0, int h1, int others, inout uint h)
{
    Reservoir r = Reservoir(-1, 0.0, 0.0, 0.0);
    if (others <= 0)
        return r;
    int candidates = min(others, 8);
    for (int k = 0; k < candidates; k++)
    {
        int index = others <= 8 ? k : min(int(random(h) * float(others)), others - 1);
        int row = other_light(p, shaded, mask, h0, h1, index);
        if (row < 0)
            continue;
        float target = light_estimate(row, p, shaded);
        // (each candidate's source pdf 1 / others: its weight target x others; W = w_sum / (M target))
        reservoir_update(r, row, target * float(others), target, random(h));
    }
    r.m = float(candidates);
    return r;
}

// the reservoir's light at p from a neighbour's (or the last frame's) reservoir, its count at most most: merged into r.
// The count is capped here, before its weight joins the sum, never after: W = w_sum / (M target) holds only when M is
// the count the sum was built with (a cap after the merge left W too large by the count it cut, frame after frame:
// a held light grew without end)
void reservoir_merge(inout Reservoir r, vec4 other, int row, vec3 p, vec3 shaded, int h0, int h1, float most,
    inout uint h)
{
    float m = min(other.z, most);
    if (row < 0 || row >= pass.lights.x || row == h0 || row == h1 || m <= 0.0)
        return;
    float target = light_estimate(row, p, shaded);
    reservoir_update(r, row, target * other.y * m, target, random(h));
    r.m += m;
}

// the suns' whole direct share at p (cmax: sun_power_scale x power x cos, the lightmap's, by the geometric normal as
// the lightmap has no bump), and the part of it a dynamic object blocks where the structure does not (the
// lightmap's own shadows already dark): rays a sun toward points of its disk, as far as the sun (SUN_REACH)
vec3 sun_cmax(vec3 n)
{
    vec3 cmax = vec3(0.0);
    // (lit live: no lightmap, no share of it to take off)
    if ((pass.lights.z & LIGHTS_REAL) != 0)
        return cmax;
    for (int s = 0; s < pass.lights.y; s++)
    {
        vec4 t1 = row_texel(SUN_ROW + s, 1), t4 = row_texel(SUN_ROW + s, 4);
        if (t4.w >= 0.0)
            cmax += t4.rgb * max(dot(n, t1.xyz), 0.0);
    }
    return cmax;
}

// each sun's blocked share: a sun is a disk of light of its angular diameter (a 0.2 degree sun, or b30's 50 degree
// sky light, a wide fill), sampled evenly over its solid angle (a stratified point of the unit disk taken to the
// cone: cos = 1 - r^2 (1 - cos(half))), each ray's light its own cosine at the receiver, so a wide light is partly
// blocked by an object that covers part of it; the share no more than the sun's cmax (its whole share). The mean of
// cos over the cone is cos(axis) (1 + cos(half)) / 2, which the estimate divides out (its exact irradiance:
// power x cos(axis) for a cone above the horizon)
vec3 sun_share(vec3 p, vec3 n, ivec2 pixel, int rays)
{
    vec3 share = vec3(0.0);
    vec3 origin = ray_origin(p, n);
    for (int s = 0; s < pass.lights.y; s++)
    {
        int row = SUN_ROW + s;
        vec4 t1 = row_texel(row, 1), t4 = row_texel(row, 4), t5 = row_texel(row, 5);
        vec3 f = t1.xyz, up = row_texel(row, 2).xyz, left = row_texel(row, 3).xyz;
        float cosine = dot(n, f);
        if (cosine <= 0.0 || t4.w < 0.0)
            continue;
        float half_cos = cos(0.5 * t5.w), blocked = 0.0;
        for (int k = 0; k < rays; k++)
        {
            vec2 disk = concentric(stratified(pixel, 17.0 + float(s) * 16.0 + float(k)));
            float r2 = dot(disk, disk), c = 1.0 - r2 * (1.0 - half_cos), sine = sqrt(max(1.0 - c * c, 0.0));
            vec2 around = r2 > 0.0 ? disk * inversesqrt(r2) : vec2(0.0);
            vec3 d = normalize(f * c + (left * around.x + up * around.y) * sine);
            float lit = dot(n, d);
            if (lit > 0.0 && visible_by(origin, d, SUN_REACH, -1, 0xffffffffu, RT_MASK_DYNAMIC) < 1.0 &&
                visible_by(origin, d, SUN_REACH, -1, 0xffffffffu, RT_MASK_STRUCTURE) > 0.0)
                blocked += lit;
        }
        share += t4.rgb * min(blocked / (float(rays) * 0.5 * (1.0 + half_cos)), cosine);
    }
    return share;
}

// lit live: the suns' whole direct light at p: each one's unblocked irradiance (power x the shaded cosine at its axis)
// by the share of its disk (its angular diameter, sampled as sun_share does) that rays find unblocked through every
// occluder (the structure, the objects, the viewer's own model for its shadow). The dome's row is the bounce's
vec3 sun_real(vec3 p, vec3 n, vec3 shaded, ivec2 pixel, int rays)
{
    vec3 light = vec3(0.0);
    vec3 origin = ray_origin(p, n);
    for (int s = 0; s < pass.lights.y; s++)
    {
        int row = SUN_ROW + s;
        vec4 t1 = row_texel(row, 1), t4 = row_texel(row, 4), t5 = row_texel(row, 5);
        if (t4.w < 0.0 || t5.w > DOME_DIAMETER)
            continue;
        vec3 f = t1.xyz, up = row_texel(row, 2).xyz, left = row_texel(row, 3).xyz;
        float half_cos = cos(0.5 * t5.w);
        vec3 seen = vec3(0.0);
        // (none of the cone above the surface's horizon)
        if (dot(n, f) <= -sqrt(max(1.0 - half_cos * half_cos, 0.0)))
            continue;
        int n_rays = rays;
        for (int k = 0; k < n_rays; k++)
        {
            vec2 disk = concentric(stratified(pixel, 17.0 + float(s) * 16.0 + float(k)));
            float r2 = dot(disk, disk), c = 1.0 - r2 * (1.0 - half_cos), sine = sqrt(max(1.0 - c * c, 0.0));
            vec2 around = r2 > 0.0 ? disk * inversesqrt(r2) : vec2(0.0);
            vec3 d = normalize(f * c + (left * around.x + up * around.y) * sine);
            if (dot(n, d) > 0.0)
                seen += through_by(origin, d, SUN_REACH, -1, 0xffffffffu, RT_MASK_SUN);
        }
        // (the rays find the share of the cone that is seen; the light is its unblocked irradiance (power x the shaded
        // cosine at its axis: exact for a cone above the horizon) by that share. Where nothing blocks it, it has no
        // noise at all, however wide the light: b30's 50 degree fill no longer shimmers on open ground)
        light += t4.rgb * seen * (max(dot(shaded, f), 0.0) / float(n_rays));
    }
    return light;
}

// lit live: the visible sky's direct light at p (the pass's units: the irradiance over pi a white surface shows), the
// sky map's (lt/sky.glsl: the sky the game draws, its radiance along every direction): rays samples drawn by its
// luminance (sky_sample), each with its visibility to SUN_REACH through what the bounce's rays meet (lt/indirect.glsl's
// pixel_mask: the same occluders as the bounce's cosine rays, its other technique), weighed against them by the balance heuristic
// (sky_cosine_share: a bounce ray that leaves the scene takes the rest). f = L V max(shaded.d, 0) / pi where the
// geometric normal faces d. The sun is not in the map's light (the game's sky draws it as a disk of at most 1, no
// more than its glow): the sun's is sun_real's, the tag's
vec3 sky_direct(vec3 p, vec3 n, vec3 shaded, ivec2 pixel, int rays)
{
    vec3 light = vec3(0.0);
    if (!sky_lit())
        return light;
    vec3 origin = ray_origin(p, n);
    for (int k = 0; k < rays; k++)
    {
        float pdf;
        vec3 d = sky_sample(stratified(pixel, 41.0 + float(k)), pdf);
        float facing = dot(n, d), lit = max(dot(shaded, d), 0.0);
        if (!(pdf > 0.0) || facing <= 0.0 || lit <= 0.0)
            continue;
        float cosine = facing / SKY_PI;
        vec3 f = sky_radiance(d) * (lit / SKY_PI);
        light += f / (pdf + cosine) *
            through_by(origin, d, SUN_REACH, -1, 0xffffffffu, from_eye ? MASK_AO : MASK_SHADOW);
    }
    return light / float(rays);
}

// where p (normal n, owner word) was the frame before, on the same surface (the previous frame's guides within 3%
// in distance, 25 degrees in normal, the same owner): its pixel there; else false (a disocclusion)
bool reproject(vec3 p, vec3 n, uint owner, out ivec2 q)
{
    q = ivec2(0);
    if (pass.history.x == 0.0)
        return false;
    // (the weapon's: where it is in this frame's view, its own projection, is where it was in the view the frame
    // before; its distance from the eye then: carried)
    bool weapon = first_person(owner);
    vec3 w = p - (weapon ? pass.camera[0].xyz : pass.previous[0].xyz);
    float along;
    vec2 was = weapon ? camera_screen(pass.camera[1].xyz, pass.camera[2].xyz, pass.camera[3].xyz, w,
        tangents(owner, pass.camera[2].w), along) :
        camera_screen(pass.previous[1].xyz, pass.previous[2].xyz, pass.previous[3].xyz, w, 1.0, along);
    vec2 plow = vec2(pass.previous_corners.xy), phigh = vec2(pass.previous_corners.zw);
    vec2 at = plow + (was + 1.0) * 0.5 * (phigh - plow);
    if (!(along > 0.0 && all(greaterThanEqual(at, plow)) && all(lessThan(at, phigh))))
        return false;
    q = ivec2(floor(at));
    uvec4 before = texelFetch(previous_inputs, q, 0);
    float was_distance = uintBitsToFloat(before.z), now_distance = length(w);
    return (before.y & INPUT_PRESENT) != 0u && abs(was_distance - now_distance) <= 0.03 * now_distance &&
        dot(unfold(unpackSnorm2x16(before.x)), n) >= 0.906 && before.w == owner;
}

// the frame before's pixel q permuted (Wyman and Panteleev's permutation sampling, as RTXDI's temporal resampling
// has it: q + o, its low two bits of x and y flipped, less o; o a 4x4 offset drawn once a frame, the same for every
// pixel, so the map is one-to-one): a pixel's history taken from a pixel near where it was, a different one each
// frame, where that pixel was on the same surface (the owner, the normal within 25 degrees, the distance within
// 3%: reproject's test); else q. DLSS Ray Reconstruction's guide asks for the temporal reuse randomized: each pixel
// reusing its own history alone keeps the same sample in it for many frames, which the denoiser takes for signal
ivec2 permuted_before(ivec2 q, vec3 p, vec3 n, uint owner, uint salt)
{
    if (first_person(owner))
        return q;
    uint r = pcg4d(uvec4(uint(pass.history.y), salt, 0x5045524du, 0u)).x;
    ivec2 o = ivec2(int(r & 3u), int((r >> 2) & 3u));
    ivec2 at = ((q + o) ^ ivec2(3)) - o;
    if (any(lessThan(at, pass.previous_corners.xy)) || any(greaterThanEqual(at, pass.previous_corners.zw)))
        return q;
    uvec4 before = texelFetch(previous_inputs, at, 0);
    float was_distance = uintBitsToFloat(before.z), now_distance = length(p - pass.previous[0].xyz);
    bool same = (before.y & INPUT_PRESENT) != 0u && abs(was_distance - now_distance) <= 0.03 * now_distance &&
        dot(unfold(unpackSnorm2x16(before.x)), n) >= 0.906 && before.w == owner;
    return same ? at : q;
}

uint seed(ivec2 pixel, uint salt)
{
    return pcg4d(uvec4(uvec2(pixel), uint(pass.history.y), salt)).x;
}

// EMITTER_VISIBILITY's texel
vec4 emitter_visibility(ivec2 at)
{
    int cell = at.y, dx = pass.emitter_counts.x, dy = pass.emitter_counts.y;
    vec3 c = vec3(float(cell % dx), float((cell / dx) % dy), float(cell / (dx * dy)));
    float size = 1.0 / pass.emitter_grid.w;
    vec3 low = pass.emitter_grid.xyz + c * size;
    emitter_cell_read(pass.emitter_bases.y + (EMITTER_CELL_GROUPS / 2) * cell);
    uint h = pcg4d(uvec4(uint(cell), uint(at.x), 0u, 0x2545u)).x;
    vec4 shares = vec4(0.0);
    for (int k = 0; k < 4; k++)
    {
        int slot = at.x * 4 + k;
        vec4 t = emitter_cell_texels[slot >> 1];
        int group = int((slot & 1) == 0 ? t.x : t.z);
        if (group < 0)
            continue;
        vec4 g0 = emitter_texel(2 * group);
        float reached = 0.0;
        for (int r = 0; r < EMITTER_VISIBILITY_RAYS; r++)
        {
            vec3 a = low + vec3(random(h), random(h), random(h)) * size;
            // (a point of the group by area)
            float u = random(h) * g0.z;
            int first = int(g0.x), last = int(g0.x) + int(g0.y) - 1;
            while (first < last)
            {
                int middle = (first + last) >> 1;
                if (emitter_texel(pass.emitter_bases.x + 3 * middle).w > u)
                    last = middle;
                else
                    first = middle + 1;
            }
            vec4 t0 = emitter_texel(pass.emitter_bases.x + 3 * first);
            vec4 t1 = emitter_texel(pass.emitter_bases.x + 3 * first + 1), t2 = emitter_texel(pass.emitter_bases.x + 3 * first + 2);
            float s = sqrt(random(h)), v = random(h);
            vec3 b = t0.xyz + t1.xyz * (s * (1.0 - v)) + t2.xyz * (s * v);
            vec3 d = b - a;
            float length_to = length(d);
            if (length_to <= 0.03 || dot(cross(t1.xyz, t2.xyz), d) >= 0.0)
                continue;
            reached += visible_by(a, d / length_to, length_to - 0.02, -1, 0xffffffffu, RT_MASK_STRUCTURE);
        }
        shares[k] = reached / float(EMITTER_VISIBILITY_RAYS);
    }
    return shares;
}

// ---------- the denoisers' guides (GUIDES; xgpu_vulkan_lt.h's struct xgpu_vulkan_lt_guides)

// GUIDE_VIEW: a guide's texel as light the surfaces show (control.z: 0 its light as it is; 1 its alpha's hit
// distance, d / 32 world units grey, a miss's and none black)
vec3 guide_shown(vec4 t, int how)
{
    if (how == 1)
        return vec3(t.a >= GUIDE_FAR || t.a <= 0.0 ? 0.0 : t.a / 32.0);
    return max(t.rgb, vec3(0.0));
}

#ifndef LT_INDIRECT
#include "material.glsl"

// the main draw's guides before its light is known: the light 0 (a pixel with no surface keeps it); the surface's
// material, evaluated once (lt/material.glsl) where the pixel's primary ray meets the structure at the pixel's own
// distance (its inputs'), its footprint the neighbouring pixels' rays'; 0 elsewhere (an object's, the sky's, a
// shader with no evaluation yet). Where the material pass drew the materials (DI_MATERIALS_DRAWN) the guides are its
// targets, not these: no ray (it re-traced the eye's ray at every structure pixel, ~0.85 a pixel, for outputs no
// one read)
void guides_write(ivec2 pixel, uvec4 words, bool present)
{
    if ((pass.control.w & GUIDES) == 0)
        return;
    guide_direct = vec4(0.0);
    guide_diffuse_albedo = vec4(0.0);
    guide_specular_albedo = vec4(0.0);
    guide_emission = vec4(0.0);
    if (!present || words.w != 0u)
        return;
#ifdef LT_DI_SHADE
    // (the main draw's shading kernel: drawn only where the material pass drew the materials, or with no guides
    // (xgpu_vulkan_lt.c's lt_di_wave), so the primary ray and the material's evaluation are not its code)
#else
#ifdef LT_DI
    if ((pass.di.x & DI_MATERIALS_DRAWN) != 0)
        return;
#endif
    vec3 origin = pass.camera[0].xyz, d = pixel_ray(pixel, words.w);
    float distance = uintBitsToFloat(words.z);
    rayQueryEXT q;
    RAY_WALK(q, rayQueryInitializeEXT(q, scene, 0u, 1u, origin, 0.0, d, distance * 1.01 + 0.05))
    {
        if (alpha_passes(q, d, vec2(0.0, pixel_angle())))
            rayQueryConfirmIntersectionEXT(q);
    }
    if (rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT ||
        abs(rayQueryGetIntersectionTEXT(q, true) - distance) > distance * 0.01 + 0.02)
        return;
    Material m = material_hit(q, origin, d, pixel_ray(pixel + ivec2(1, 0), words.w),
        pixel_ray(pixel + ivec2(0, 1), words.w),
        normalize(camera_axis(pass.camera[1].xyz, pass.camera[2].xyz, pass.camera[3].xyz)), pass.owners.y);
    if (!m.known)
        return;
    guide_diffuse_albedo = vec4(m.diffuse, 1.0);
    guide_specular_albedo = vec4(m.specular, m.mask);
    guide_emission = vec4(m.emission, 1.0);
#endif
}
#endif

// (LT_INDIRECT: the indirect light's and reflections' kernel instead, its own main: lt/indirect.glsl; the unified
// direct light's list, grid and samplers with it, its main left out, for the hits' light: di.glsl's di_hit_light)
#ifdef LT_INDIRECT
#include "material.glsl"
#include "di.glsl"
#include "indirect.glsl"
#elif defined(LT_DI)
// (the default; HALO_LT_DI=old off: the unified direct light's kernel, its own main)
#include "di.glsl"
#else
void main()
{
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    if ((pass.control.w & EMITTER_VISIBILITY) != 0)
    {
        result = emitter_visibility(pixel);
        return;
    }
    if ((pass.control.w & GRADIENT) != 0)
        pixel = lt_gradient_pixel_in(pixel, pass.history.y);
    // (the reservoirs' right half: the level's light sources' at the pixel a window's width to the left)
    int half_width = textureSize(inputs, 0).x;
    bool emitter_half = (pass.control.w & RESERVOIR) != 0 && pixel.x >= half_width;
    if (emitter_half)
        pixel.x -= half_width;
    uvec4 words = texelFetch(inputs, pixel, 0);
    vec3 n = unfold(unpackSnorm2x16(words.x));
    vec3 shaded = unfold(unpackSnorm2x16(texelFetch(guides, pixel, 0).x));
    if (dot(shaded, shaded) < 0.5 || dot(shaded, n) < 0.0)
        shaded = n;
    vec3 p = pixel_point(pixel, words);
    bool present = (words.y & INPUT_PRESENT) != 0u;
    int receiver = int(words.w);
    // (the weapon's pixel: its rays from the eye, ray_origin; its own toward the lights from its point, weapon_here)
    from_eye = present && first_person(words.w);
    weapon_here(p, n);
    if ((pass.control.w & COPY) != 0)
    {
        vec4 mean = texelFetch(history_image, pixel, 0);
        if ((pass.control.w & COPY_REACH) != 0)
        {
            vec4 t0 = row_texel(pass.lights.w, 0), t1 = row_texel(pass.lights.w, 1);
            vec3 to = t0.xyz - p;
            result = present ? vec4(length(to) * t1.w, dot(n, to) > 0.0 ? 1.0 : 0.0, float(receiver), 1.0) :
                vec4(-1.0, 0.0, 0.0, 0.0);
            return;
        }
        result = (pass.control.w & COPY_GEOMETRIC) != 0 ? vec4(present ? n : vec3(0.0), 1.0) :
            (pass.control.w & COPY_SHADED) != 0 ? vec4(present ? shaded : vec3(0.0), 1.0) :
            (pass.control.w & COPY_PRESENT) != 0 ? vec4(present ? 1.0 : 0.0) :
            vec4(mean.rgb - (present && receiver == 0 ? sun_cmax(n) : vec3(0.0)), mean.a);
        return;
    }
    if ((pass.control.w & FINAL) != 0)
    {
        // (GUIDE_VIEW: the guide bound there, the whole light, the lightmap's left out)
        if ((pass.control.w & GUIDE_VIEW) != 0)
        {
            // (control.z's 16: the guide at half resolution, the bounce's; 15 its texel as it is)
            vec4 t = texelFetch(history_image, (pass.control.z & 16) != 0 ? pixel / 2 : pixel, 0);
            int how = pass.control.z & 15;
            // (the material check's: its alpha as grey (32), or its colour with an alpha of 1 (64))
            if ((pass.control.z & 32) != 0)
                t = vec4(t.aaa, 1.0);
            else if ((pass.control.z & 64) != 0)
                t.a = 1.0;
            result = how == 15 ? t : vec4(guide_shown(t, how), 1.0);
            return;
        }
        result = vec4(texelFetch(history_image, pixel, 0).rgb - (present && receiver == 0 ? sun_cmax(n) : vec3(0.0)),
            (pass.lights.z & LIGHTS_REAL) != 0 ? 1.0 : 0.0);
        return;
    }
    // (the reservoirs: RIS over the cell's lights but the heroes, merged with the last frame's at the same point)
    if (emitter_half)
    {
        // (the light sources' reservoir: RIS's pick seen or not, merged with the frame before's, validated)
        result = vec4(-1.0, 0.0, 0.0, 0.0);
        if (!present)
            return;
        uint h = seed(pixel, 5u);
        EmitterPick pick = emitter_ris(p, n, shaded, EMITTER_CANDIDATES, h);
        EmitterReservoir r = EmitterReservoir(pick.tri, pick.ab, 1.0, pick.w);
        float target = 0.0, w_sum = 0.0;
        vec3 q;
        if (r.tri >= 0 && r.w > 0.0)
        {
            target = luminance_of(emitter_light(p, n, shaded, r.tri, r.ab, q) * emitter_visible(p, n, q, receiver));
            w_sum = target * r.w;
        }
        if (target <= 0.0)
            r.tri = -1;
        ivec2 q_pixel;
        if ((pass.control.w & RESET) == 0 && reproject(p, n, words.w, q_pixel))
        {
            EmitterReservoir before = emitter_reservoir_read(texelFetch(reservoirs, q_pixel + ivec2(half_width, 0), 0));
            before.m = min(before.m, max(EMITTER_M_CAP - r.m, 0.0));
            float before_target = 0.0;
            if (before.tri >= 0 && before.m > 0.0 && before.w > 0.0)
                before_target = luminance_of(emitter_light(p, n, shaded, before.tri, before.ab, q) *
                    emitter_visible(p, n, q, receiver));
            emitter_reservoir_merge(r, w_sum, target, before, before_target, random(h));
        }
        r.w = r.tri >= 0 && target > 0.0 && r.m > 0.0 ? w_sum / (r.m * target) : 0.0;
        result = emitter_reservoir_write(r);
        return;
    }
    if ((pass.control.w & RESERVOIR) != 0)
    {
        result = vec4(-1.0, 0.0, 0.0, 0.0);
        if (!present)
            return;
        uvec4 mask = cell_lights(p + n * 0.02);
        int h0, h1, others;
        heroes(p, shaded, mask, h0, h1, others);
        if (others <= 0)
            return;
        uint h = seed(pixel, 1u);
        Reservoir r = ris(p, shaded, mask, h0, h1, others, h);
        ivec2 q;
        if ((pass.control.w & RESET) == 0 && reproject(p, n, words.w, q))
        {
            vec4 before = texelFetch(reservoirs, q, 0);
            int now = before.x >= 0.0 ? int(row_texel(int(before.x), 6).y) : -1;
            // (the history's count at most what leaves this frame's with M_CAP in all)
            reservoir_merge(r, before, now, p, shaded, h0, h1, max(M_CAP - r.m, 0.0), h);
        }
        result = r.row >= 0 ? vec4(float(r.row), reservoir_weight(r), r.m, r.target) : vec4(-1.0, 0.0, 0.0, 0.0);
        return;
    }
    result = vec4(0.0);
    guides_write(pixel, words, present);
    if (!present)
        return;
    vec3 lit = pass.control.y != 0 && (pass.lights.z & LIGHTS_FLASHLIGHT) != 0 ?
        flashlight(p, n, shaded, pixel, receiver) : vec3(0.0);
    if (pass.lights.x > 0)
    {
        bool shadow = (pass.control.w & VISIBILITY) != 0;
        uvec4 mask = cell_lights(p + n * 0.02);
        int h0, h1, others;
        heroes(p, shaded, mask, h0, h1, others);
        if (h0 >= 0)
            lit += light_sample(h0, p, n, shaded, stratified(pixel, 1.0), receiver, shadow);
        if (h1 >= 0)
            lit += light_sample(h1, p, n, shaded, stratified(pixel, 2.0), receiver, shadow);
        if (others > 0 && (pass.lights.z & LIGHTS_RESTIR) != 0)
        {
            uint h = seed(pixel, 2u);
            Reservoir r;
            if ((pass.lights.z & LIGHTS_REUSE) != 0)
            {
                // (the spatial pass: this pixel's reservoir and 4 neighbours' within 16 pixels on a like surface)
                r = Reservoir(-1, 0.0, 0.0, 0.0);
                vec4 own = texelFetch(reservoirs, pixel, 0);
                reservoir_merge(r, own, int(own.x), p, shaded, h0, h1, M_CAP, h);
                float distance = uintBitsToFloat(words.z);
                for (int k = 0; k < 4; k++)
                {
                    float angle = random(h) * 6.2831853, reach = 2.0 + random(h) * 14.0;
                    ivec2 at = pixel + ivec2(round(vec2(cos(angle), sin(angle)) * reach));
                    if (any(lessThan(at, pass.corners.xy)) || any(greaterThanEqual(at, pass.corners.zw)))
                        continue;
                    uvec4 there = texelFetch(inputs, at, 0);
                    if ((there.y & INPUT_PRESENT) == 0u || abs(uintBitsToFloat(there.z) - distance) > 0.1 * distance ||
                        dot(unfold(unpackSnorm2x16(there.x)), n) < 0.9)
                        continue;
                    vec4 other = texelFetch(reservoirs, at, 0);
                    reservoir_merge(r, other, int(other.x), p, shaded, h0, h1, M_CAP, h);
                }
            }
            else
                r = ris(p, shaded, mask, h0, h1, others, h);
            float weight = reservoir_weight(r);
            if (weight > 0.0)
                lit += light_sample(r.row, p, n, shaded, stratified(pixel, 3.0), receiver, shadow) * weight;
        }
    }
    // (the level's light sources: one point of them, one ray)
    if (pass.emitter_counts.w > 0)
    {
        uint h = seed(pixel, 4u);
        bool shadow = (pass.control.w & VISIBILITY) != 0;
        // (the reservoirs, reused spatially, where they were drawn; not at this frame's gradient pixels, which the
        // denoiser's re-shade shades the next frame without them: the same estimator on both sides of its gradient)
        if ((pass.lights.z & LIGHTS_EMITTER_REUSE) != 0 && (pass.control.w & GRADIENT) == 0 &&
            !lt_gradient_pixel(pixel, pass.history.y))
        {
            int half_width_now = textureSize(inputs, 0).x;
            EmitterReservoir r = EmitterReservoir(-1, vec2(0.0), 0.0, 0.0);
            float w_sum = 0.0, target = 0.0, distance = uintBitsToFloat(words.z);
            vec3 q;
            for (int k = 0; k <= EMITTER_NEIGHBOURS; k++)
            {
                ivec2 at = pixel;
                if (k > 0)
                {
                    float angle = random(h) * 6.2831853, reach = 2.0 + random(h) * 10.0;
                    at = pixel + ivec2(round(vec2(cos(angle), sin(angle)) * reach));
                    if (any(lessThan(at, pass.corners.xy)) || any(greaterThanEqual(at, pass.corners.zw)))
                        continue;
                    uvec4 there = texelFetch(inputs, at, 0);
                    if ((there.y & INPUT_PRESENT) == 0u || abs(uintBitsToFloat(there.z) - distance) > 0.1 * distance ||
                        dot(unfold(unpackSnorm2x16(there.x)), n) < 0.9)
                        continue;
                }
                EmitterReservoir other = emitter_reservoir_read(texelFetch(reservoirs, at + ivec2(half_width_now, 0),
                    0));
                float other_target = other.tri >= 0 ?
                    luminance_of(emitter_light(p, n, shaded, other.tri, other.ab, q)) : 0.0;
                emitter_reservoir_merge(r, w_sum, target, other, other_target, random(h));
            }
            if (r.tri >= 0 && target > 0.0 && r.m > 0.0)
            {
                vec3 f = emitter_light(p, n, shaded, r.tri, r.ab, q);
                lit += f * (w_sum / (r.m * target)) * (shadow ? emitter_visible(p, n, q, receiver) : vec3(1.0));
            }
        }
        else
        {
            // (two independent picks, a shadow ray each: most of a level's lamps are behind a wall from most
            // receivers)
            for (int k = 0; k < EMITTER_PICKS; k++)
                lit += emitter_sample(p, n, shaded, EMITTER_CANDIDATES, h, receiver, shadow) *
                    (1.0 / float(EMITTER_PICKS));
        }
    }
    // (the suns on the structure, which the lightmap lights: their whole share less what a dynamic object blocks,
    // FINAL taking the whole off; SUN_FIRST rays where the pixel has no history)
    ivec2 q;
    if ((pass.lights.z & LIGHTS_REAL) != 0 && pass.lights.y > 0)
    {
        // (lit live: every receiver, the suns' whole light)
        bool fresh = (pass.control.w & (RESET | GRADIENT)) == RESET || !reproject(p, n, words.w, q);
        lit += sun_real(p, n, shaded, pixel, fresh ? SUN_FIRST : 1);
    }
    else if (receiver == 0 && pass.lights.y > 0)
    {
        bool fresh = (pass.control.w & (RESET | GRADIENT)) == RESET || !reproject(p, n, words.w, q);
        lit += sun_cmax(n) - sun_share(p, n, pixel, fresh ? SUN_FIRST : 1);
    }
    // (lit live: the visible sky's direct light, sky_direct)
    if ((pass.lights.z & LIGHTS_REAL) != 0)
    {
        bool fresh = (pass.control.w & (RESET | GRADIENT)) == RESET || !reproject(p, n, words.w, q);
        lit += sky_direct(p, n, shaded, pixel, fresh ? SUN_FIRST : 1);
    }
    // (lit live: the objects' own lamps, a Pelican's bay lit by its strips)
    if ((pass.lights.z & LIGHTS_REAL) != 0 && pass.emitter_bases.w > 0)
    {
        uint h = seed(pixel, 9u);
        lit += object_lamp_sample(p, n, shaded, OBJECT_LAMP_CANDIDATES, h, (pass.control.w & VISIBILITY) != 0);
    }
    // (the history at the same point where it is the same surface; else none, a disocclusion)
    vec3 mean = vec3(0.0);
    float count = 0.0;
    if (pass.control.x > 1 && (pass.control.w & RESET) == 0 && reproject(p, n, words.w, q))
    {
        vec4 old = texelFetch(history_image, q, 0);
        mean = old.rgb;
        count = old.a;
    }
    count = min(count + 1.0, float(pass.control.x));
    mean += (lit - mean) / count;
    result = vec4(mean, count);
    // (the guide: this frame's sample, before the count's mean)
    if ((pass.control.w & GUIDES) != 0)
        guide_direct = vec4(lit, 1.0);
}
#endif
