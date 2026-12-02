// The unified direct light (the pass's own with ray-traced lighting on; HALO_LT_DI=old the old samplers, comparing;
// ~/dev/rt2-unified-design.md section 2A, plan step 5): ONE light list, ONE light grid, ONE ReSTIR DI, in place of
// the flashlight's own path, the hero lights, the punctual RIS/ReSTIR, the level's light sources' RIS/ReSTIR and their
// once-a-set visibility pre-pass, the objects' lamps' RIS and the dynamic lights' clusters as a sampling grid.
// lt/e1.frag compiled with LT_DI (e1_di.frag); its helpers (visibility, cones, the gel, reprojection, the suns'
// lightmap share) are lt/e1.frag's.
//
// The list (xgpu_vulkan_lt.c's lt_di_*): the light table's columns DI_COLUMN on, a row a record of 8 texels in the
// table's own row layout (light_sample's: 0 middle and radius, 1 forward and 1 / range, 2 up and inner cosine, 3
// left and outer cosine, 4 power and the kind, 5 owner, gel slot, gel width, unlit instance or a sun's angular
// diameter, 6 the gel's origin (w 1: the flashlight's)), and for a triangle (DI_KIND_TRIANGLE): 0 its first corner,
// 1 its first edge and area, 2 its second edge and owner x 4 + additive x 2 + two-sided (-1 a world emitter), 3 its
// radiance and its share of its group up to and with it, 4 x its own share, w the kind. Texel 7: x the row this
// light has the next frame (-1 none: the frame before's rows, written by the next frame), y its row the frame before
// (-1 none).
//   rows 0 to 8191        the level's light sources' triangles (once a set);
//   rows 8192 + 1024 p    the frame's dynamic lights (p the frame's parity): the dynamic lights' rows, the flashlight, the objects' lamps' triangles;
//   rows 10240 + 1536 p   the frame's groups (pass.di_counts.w): the level's light sources' groups first (their ids
//                         the same every frame, pass.di_counts.z of them), then each dynamic light alone and each
//                         object's lamps together.
// A group's record: 0 its first light's row, its lights, its intensity (L A / pi for a triangle's: the light about it
// I / d^2), its global share up to and with it; 1 its box's low corner and 1 where it is flat (one-sided toward
// texel 3's axis); 2 the box's high corner and 1 / its range (0 none); 3 its axis and w its own global share. The
// global shares are the groups' importance to the view (I over the distance squared from the eye to the box, no
// nearer than its size: the old object lamps' sampler's distribution).
//
// The grid (DI_GRID: drawn by the GPU every frame, columns GRID_COLUMN on, rows 8192 p): cells fixed in the world
// (over the level's light sources; without them about the camera, seldom moving), a cell a row of 8 texels, each 2
// of its 16 groups (group, weight; -1 none): texel t the 2 groups of id = t mod 8 that light the cell most
// (intensity over the distance squared from the cell's box, none past a range or behind a flat group), by the share
// of rays from the cell that reach them (2 a frame, averaged over the frames for the level's groups: the old pre-pass's
// visibility, kept current). A candidate's group is drawn from the cell's weights with chance 1 - DI_GLOBAL (the
// host's LT_DI_GLOBAL), else by the global shares: its density the mixture's, exact, so RIS is unbiased whatever the
// grid holds; a light of the group by its share; a point of it (a triangle's by area, a disk's by the concentric
// map, a sun's over its cone).
//
// Reservoirs (DI_RESERVOIR: the reservoirs' left half): x the sample's light row x 32 + its count M, y z its point's
// two numbers (xi), w its weight W. RIS over DI_CANDIDATES mixture candidates (GRIS's constant weights); the pick's
// visibility traced (an unseen pick weighs 0: visibility reuse); merged with the frame before's at the same surface (the count capped before the merge, M <= DI_M_CAP). A
// light is found the next frame by its row's texel 7 (its stable id's row now): where it has none (it left the list,
// or its id is new) the history is dropped, never merged as a light gone dark, so that a light entering or leaving
// the candidate set is never read as light changing. The targets are unshadowed (the light at the pixel by its
// bump-mapped normal): the main draw reuses the reservoir and 3 neighbours' on a like surface and traces the one
// shadow ray of the final sample where it is a neighbour's (di_spatial). One reservoir a kind of light (the
// reservoirs' left half: the level's light sources; the right: the dynamic lights), each its own sample. Rays a
// pixel: 4 to 6 (each kind's pick, its history's validation, a neighbour's pick's shadow ray). The suns are not in
// the list: one known, dominant light each, they keep their own estimator (sun_real, every sun at every pixel).
// The merges' MIS is the balance heuristic over the techniques merged, by their counts M (Bitterli et al. 2020's
// unbiased weights; the spatial merge's generalized over the pixel and its neighbours): the history's targets on
// the frame before's surface by the frame before's record of the light (texel 7's y), a neighbour's on its own
// surface. Unbiased but for visibility reuse (a pick unseen where it was drawn weighs 0 where it is merged: the
// light it would bring through a gap there is left out until the pixel's own RIS finds it).
//
// The denoiser's gradient pixels (lt_gradient_pixel) show their own reservoir's sample (no spatial reuse), and its
// re-shade (GRADIENT; xgpu_vulkan_lt.c's lt_di_reshade gives it the frame before's list parity and grid, and DI_KEPT
// the frame before's reservoirs) shades that very sample again, its visibility traced now: the same sample on both
// sides of the gradient; only what the scene hides changes it. (RIS alone there, as before, showed one pixel in 9 a
// fresh 8-candidate sample each frame, far noisier than the reused ones about it: on a held frame the denoiser's
// mean kept moving by it, the light never still.)

#define DI_COLUMN 8
#define GRID_COLUMN 16
#define DI_DYNAMIC_ROW 8192
#define DI_KIND_TRIANGLE 4
#define DI_KIND_ENV 5
#define DI_CELLS 8192
#define DI_CELL_TEXELS 8
// (a cell's texels for the level's light sources' groups; the rest, 2, the dynamic lights')
#define DI_STATIC_TEXELS 6
// (the level's: 2 groups a texel; the dynamic lights' list: 4 group ids a texel)
#define DI_SLOTS (2 * DI_STATIC_TEXELS)
#define DI_DYNAMIC_SLOTS (4 * (DI_CELL_TEXELS - DI_STATIC_TEXELS))
#define DI_CANDIDATES 8
#define DI_M_CAP 20.0
#define DI_NEIGHBOURS 3
// pass.di.x's
#define DI_ON 1
#define DI_EMITTERS 2
#define DI_REUSE 4
// (the grid begun again: a new level set, new bounds, no frame before)
#define DI_GRID_FRESH 16
// (the re-shade: the frame before's reservoirs bound, its gradient pixels' samples shaded again)
#define DI_KEPT 32
// control.w's: the grid drawn
#define DI_GRID 8192

// the hit's footprint (world units across: its ray cone's width there, Hit.wide; 0 a point: a pixel's, pixel_wide),
// for the lights at a hit (di_hit_layers sets it): di_footprint's punctual lights, the area lights' area_geometry
float di_hit_wide = 0.0;

// which of a hit's lights its direct light samples (lt/indirect.glsl's hit_layers, di_hit_layers: the radiance cache's
// layers): HIT_STATIC the level's own (its light sources, the list's kind 0, and the wide suns and fills), HIT_DYNAMIC
// the dynamic lights, the flashlight and the objects' lamps (kind 1 and the heroes), HIT_NARROW the narrow suns. Each
// kind is its own estimator (its own RIS or rows, its own samples), so leaving one out leaves the others' estimates
// as they were: what is sampled is exactly the sum of the kinds asked for. HIT_ALL every caller's but two: the light
// grid where the cache's open-air entries hold its point's static direct light (grid_main: dynamic and narrow), and
// the cache's open-air point's own sample of that light (cache_update_main: static)
#define HIT_STATIC 1
#define HIT_DYNAMIC 2
#define HIT_NARROW 4
#define HIT_ALL 7
#ifdef STORE_PATHS
// (the radiance cache's update for the light store's paths, lt/indirect.glsl's STORE_PATHS: the dynamic lights alone at
// every hit, fixed, so the static lights' sampling is no part of that kernel)
const int hit_kinds = HIT_DYNAMIC;
#define HIT_KINDS_SET(kinds)
#else
int hit_kinds = HIT_ALL;
#define HIT_KINDS_SET(kinds) hit_kinds = (kinds)
#endif

// the light tree (the level's emissive surfaces by their materials' emission: its sampling, tree_pick and tree_light)
#include "light_tree.glsl"

#ifdef STORE_DIRECT
// STORE_DIRECT (HALO_LT_STORE=1: the kernels e1_di_store.frag, e1_di_shade_store.rgen, e1_di_reservoir_level_store.*):
// at the structure's pixels the level's light sources' light is the light store's direct layer (lt/store.glsl's
// store_direct), not their reservoirs'. The level reservoirs' draw finds the pixel's triangle of the store and its
// barycentrics with one short ray along the eye's ray about the pixel's own distance (di_store_pixel) and writes that
// light into the pixel's level reservoir marked (x DI_STORE_MARK, yzw the light, W-weighted as a pick's is: no ray
// left to trace); the main draw adds it as it is, no spatial reuse; a neighbour's or the frame before's marked
// reservoir is no sample and no count to a merge (di_read). Where the store holds none of the pixel (an object, the
// scenery, a triangle not yet sampled) the reservoirs as before. The pre-pass gives no triangle of the BSP: Halo draws
// the structure from each frame's list of visible surfaces in a dynamic index buffer (structure_render.c's
// structure_render_build_dynamic_triangles), so gl_PrimitiveID indexes that list; hence the ray
#include "store.glsl"
#define DI_STORE_MARK -1024.0
#endif

// (the grid: pass.di_grid's low corner and 1 / its cell's size, pass.di_dims its cells along each axis)
vec4 di_texel(int row, int t)
{
    return texelFetch(light_table, ivec2(DI_COLUMN + t, row), 0);
}

int di_group_row(int group)
{
    return pass.di.z + group;
}

// ---------- a light's sample

// (the first-person weapon's pixels, lt/e1.frag's from_eye: how far from the eye its view model reaches at most,
// d3d8_device.c's MODEL_BOUNDS_FIRST_PERSON_REACH)
#define FIRST_PERSON_REACH 1.5

// whether a light at q within the weapon's reach of the eye is its holder's own, not the weapon's: the view model
// stands in for the holder's third-person body and held weapon, so their lights (an ammo counter's glow, a held
// plasma rifle's lamps) are not where it is drawn; the lights the game placed on the view model itself (a dynamic
// light's record's texel 7 z, xgpu_vulkan_lt.c's lt_di_frame) light it. Only the frame's dynamic records (the
// dynamic lights, the objects' lamps): the level's own light sources are no one's. The view's own flashlight is the
// viewer's, not the holder's (di_centre; di_light leaves it out of this)
bool di_holders(int row, vec3 q)
{
    return from_eye && di_dynamic_row(row) && length(q - pass.camera[0].xyz) < FIRST_PERSON_REACH &&
        (di_texel(row, 4).w == float(DI_KIND_TRIANGLE) || di_texel(row, 7).z < 0.5);
}

// a point, spot or panel's middle (texel 0's): at the weapon's pixel, the view's flashlight (a spot whose gel's
// origin is texel 6, w 1) is the game's own light there, behind the eye on the view's axis
// (first_person_weapon_center_flashlight), which the original's model lighting lights the view model by; the lamp
// on the barrel stands in for it in the world only so that the world's shadows fall beside what casts them, and the
// weapon is behind it (its shadow ray: di_light)
bool di_viewers_flashlight(int row, int kind)
{
    return from_eye && kind == SPOT && di_texel(row, 6).w > 0.5;
}

vec3 di_centre(int row, vec4 t0, int kind)
{
    return di_viewers_flashlight(row, kind) ? di_texel(row, 6).xyz : t0.xyz;
}

// the shadow ray of the last di_light: where it goes, how far, whose instances it leaves out
vec3 di_ray_origin, di_ray_d;
float di_ray_t;
int di_ray_receiver;
uint di_ray_owner, di_ray_carrier, di_ray_mask;

// a row's light at p (n the geometric normal, shaded the bump-mapped one) for its point xi in [0, 1)^2, unshadowed:
// its estimate where the point has density 1 over xi (a triangle's area-measure light by its area; a disk's light
// from that point). The shadow ray
// in di_ray_*; 0 where it lights nothing here
// (di_light's last lit point of its emitter and its cos / d^2 there: di_footprint's)
float di_light_geometry = 0.0;
vec3 di_light_point = vec3(0.0);

vec3 di_light(int row, vec3 p, vec3 n, vec3 shaded, vec2 xi, int receiver)
{
    // (a leaf of the light tree: a triangle of a world emitter, its material's emission)
    if (row >= DI_TREE_ROW)
    {
        di_ray_receiver = receiver;
        di_ray_owner = 0xffffffffu;
        di_ray_carrier = 0xffffffffu;
        di_ray_mask = MASK_SHADOW;
        return tree_light(uint(row - DI_TREE_ROW), p, n, shaded, xi, di_ray_origin, di_ray_d, di_ray_t);
    }
    vec4 t4 = di_texel(row, 4);
    int kind = int(t4.w);
    di_ray_t = 0.0;
    di_ray_origin = ray_origin(p, n);
    di_ray_receiver = receiver;
    di_ray_owner = 0xffffffffu;
    di_ray_carrier = 0xffffffffu;
    di_ray_mask = MASK_SHADOW;
    if (t4.w < 0.0 || kind == DI_KIND_ENV)
        return vec3(0.0);
    if (kind == DI_KIND_TRIANGLE)
    {
        vec4 t0 = di_texel(row, 0), t1 = di_texel(row, 1), t2 = di_texel(row, 2);
        float s = sqrt(xi.x);
        vec3 q = t0.xyz + t1.xyz * (s * (1.0 - xi.y)) + t2.xyz * (s * xi.y);
        vec3 to = q - p;
        float d2 = dot(to, to);
        if (!(d2 > 0.0))
            return vec3(0.0);
        vec3 l = to * inversesqrt(d2);
        float emitting = dot(normalize(cross(t1.xyz, t2.xyz)), -l), lit = max(dot(shaded, l), 0.0);
        bool world = t2.w < 0.0;
        if (!world && mod(t2.w, 2.0) > 0.5)
            emitting = abs(emitting);
        if (emitting <= 0.0 || dot(n, l) <= 0.0 || lit <= 0.0 || di_holders(row, q))
            return vec3(0.0);
        vec3 ray = q - di_ray_origin;
        float length_to = length(ray);
        // (ending short of the lamp's own surface: emitter_visible's)
        di_ray_t = length_to - 0.02;
        di_ray_d = ray / max(length_to, 1.0e-6);
        // (a world emitter: the receiver's own object left out; an object's additive glow: its own object's surfaces
        // do not shadow it; an object's self-illuminated lamp: every instance does, as object_lamp_sample has it)
        if (!world)
        {
            di_ray_receiver = -1;
            if (mod(t2.w, 4.0) >= 2.0)
                di_ray_owner = di_ray_carrier = uint(floor(t2.w * 0.25));
        }
        // (the receiver's cosine and 1 / d^2 over its footprint, a hit's or the pixel's, the bump's shading by its
        // cosine's share: bounded near the emitter, no floor)
        float wide = di_hit_wide > 0.0 ? di_hit_wide : pixel_wide(p);
        return di_texel(row, 3).rgb * (emitting * t1.w * area_geometry(p, n, q, l, d2, wide) * lit / dot(n, l) /
            3.14159265);
    }
    // (a point, a spot, a panel: light_sample's, from the record's row, its gel's origin texel 6's where it has one)
    vec4 t0 = di_texel(row, 0), t1 = di_texel(row, 1), t5 = di_texel(row, 5);
    if (receiver != 0 && int(t5.w) == receiver)
        return vec3(0.0);
    vec3 centre = di_centre(row, t0, kind), f = t1.xyz;
    float radius = t0.w;
    if (!di_viewers_flashlight(row, kind) && di_holders(row, centre))
        return vec3(0.0);
    vec2 disk = concentric(xi) * radius;
    vec4 t2 = di_texel(row, 2), t3 = di_texel(row, 3);
    vec3 emitter;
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
    float window = range_window(d, t1.w);
    if (dot(n, l) <= 0.0 || window <= 0.0)
        return vec3(0.0);
    float r2 = radius * radius, e = dot(f, -l), profile;
    if (kind == SPOT)
    {
        if (e <= 0.0)
            return vec3(0.0);
        profile = cone_ramp(e, t2.w, t3.w) * e / max(d2, r2);
        if (t5.y >= 0.0 && t5.z > 0.0)
        {
            vec4 t6 = di_texel(row, 6);
            vec3 v = p - (t6.w > 0.5 ? t6.xyz : centre);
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
    // (a gel's cube map, from the light's place: lt/e1.frag's gel_cube)
    vec3 power = t4.rgb * gel_cube(di_texel(row, 6), p - t0.xyz, f, t3.xyz, t2.xyz);
    if (all(lessThanEqual(power, vec3(0.0))))
        return vec3(0.0);
    // (the point of the emitter it lit p from and its cos / d^2 there, max(d^2, r^2) as profile has it: di_footprint)
    di_light_point = emitter;
    di_light_geometry = max(dot(shaded, l), 0.0) / max(d2, r2);
    vec3 ray = emitter - di_ray_origin;
    float length_to = length(ray);
    di_ray_t = length_to - emitter_body(radius);
    // (the view's flashlight at the weapon's pixel (di_centre): its source is at the viewer's eye, where the weapon's
    // rays start, so nothing of the world is between them; a ray back from the eye meets only the viewer's own body)
    if (di_viewers_flashlight(row, kind))
        di_ray_t = 0.0;
    di_ray_d = ray / max(length_to, 1.0e-6);
    // (its top parent's instance and the one it is on: light_carrier's)
    di_ray_owner = uint(t5.x);
    di_ray_carrier = uint(di_texel(row, 7).w);
    return power * lit;
}

// the last di_light's ray: 1 seen (or no ray: a light touching the receiver), 0 blocked; and the light it lets
// through (lt/e1.frag's through_from: tinted by the transparent surfaces it passes), for the light itself
float di_seen()
{
    if (di_ray_t <= 0.0)
        return 1.0;
    return visible_from(di_ray_origin, di_ray_d, di_ray_t, di_ray_receiver, di_ray_owner, di_ray_carrier, di_ray_mask);
}

vec3 di_through()
{
    if (di_ray_t <= 0.0)
        return vec3(1.0);
    return through_from(di_ray_origin, di_ray_d, di_ray_t, di_ray_receiver, di_ray_owner, di_ray_carrier, di_ray_mask);
}

// ---------- the main draw as two kernels (LT_DI_SHADE, then LT_DI_TRACE: xgpu_vulkan_lt.c's lt_di_wave, where the
// device runs raygen kernels; ~/dev/rt2-3x-plan.md lever 6)
// The main draw's whole light transport in one kernel held the spatial reuse's targets, the light choice and the ray
// walks at once: the register file full, a warp slot in 5 holding work, its rays' latency unhidden. Split, the same
// light: the shading kernel (main below, LT_DI_SHADE) does all but the shadow rays of its picks, and writes each pick
// that wants one as a record (its unshadowed light and its ray); the rays' kernel (LT_DI_TRACE, di_wave_trace) walks
// the records' rays and the suns' and the sky's (sun_real, sky_direct: their rays from the pixel alone), and keeps the
// count's mean (di_finish) as the one kernel did. Every term is the one kernel's: f x through with f and the ray
// di_light's, only summed in another order (the picks without a ray first, then the records in the order they were
// drawn), so the light is the same to float rounding. The ray: its origin ray_origin(p, n) at the pixel (every di_light's
// and tree_light's, found again from the same inputs), its direction and length kept as their product (d t: d and t
// again as v / |v| and |v|, to rounding).
// Records (an RGBA32_UINT image 3 windows wide and 3 high: a pixel's texel j at its pixel + (j mod 3, j / 3) x the
// window's size): texel 0 the picks' light without a ray (rgb, float bits) and the records' count (w); each record k
// two texels, 1 + 2k: d t (xyz) and its carrier (w's low 24 bits; bit 24 the receiver left out: -1, else the
// pixel's), 2 + 2k: its light (xyz) and its owner (w's low 24 bits). An instance's custom index is 24 bits
// (VkAccelerationStructureInstanceKHR's instanceCustomIndex): an owner or carrier past it (none, 0xffffffff) is
// kept as 0xffffff, which no instance has (an object's owner is its datum index plus one, world_rt.c), so either
// matches no candidate, as before. At most DI_WAVE_RECORDS a pixel: the main draw's shadow rays (each kind's spatial
// pick (di_spatial), the dynamic lights' two heroes (di_heroes_light)); the re-shade (DI_KEPT) is the one kernel's
#define DI_WAVE_RECORDS 4
#define DI_WAVE_NONE 0xffffffu
#define DI_WAVE_RECEIVER_NONE 0x1000000u
#if defined(LT_DI_SHADE) || defined(LT_DI_TRACE)
ivec2 di_wave_at(ivec2 pixel, int j)
{
    return pixel + ivec2(j % 3, j / 3) * textureSize(inputs, 0);
}
#endif

#ifdef LT_DI_SHADE
// (the shading kernel's pixel and its records so far)
ivec2 di_wave_pixel;
int di_wave_count = 0;

// f x di_through(), deferred: where the last di_light has a ray, f and the ray kept as a record for the rays' kernel
// (0 here: its light is the rays' kernel's); else f (di_through's 1). An f of 0 keeps none: its light is 0 whatever
// the ray finds
vec3 di_wave_defer(vec3 f)
{
    if (di_ray_t <= 0.0)
        return f;
    if (all(equal(f, vec3(0.0))) || di_wave_count >= DI_WAVE_RECORDS)
        return vec3(0.0);
    uint receiver = di_ray_receiver < 0 ? DI_WAVE_RECEIVER_NONE : 0u;
    imageStore(wave_records_out, di_wave_at(di_wave_pixel, 1 + 2 * di_wave_count),
        uvec4(floatBitsToUint(di_ray_d * di_ray_t), min(di_ray_carrier, DI_WAVE_NONE) | receiver));
    imageStore(wave_records_out, di_wave_at(di_wave_pixel, 2 + 2 * di_wave_count),
        uvec4(floatBitsToUint(f), min(di_ray_owner, DI_WAVE_NONE)));
    di_wave_count++;
    return vec3(0.0);
}
#endif

// ---------- the grid

// p's cell (-1 off the grid)
int di_cell(vec3 p)
{
    ivec3 c = ivec3(floor((p - pass.di_grid.xyz) * pass.di_grid.w));
    if (any(lessThan(c, ivec3(0))) || any(greaterThanEqual(c, pass.di_dims.xyz)))
        return -1;
    return c.x + pass.di_dims.x * (c.y + pass.di_dims.y * c.z);
}

// a group's weight in a cell's box (low, high)
float di_group_weight(int group, vec3 low, vec3 high)
{
    int grow = di_group_row(group);
    vec4 g0 = di_texel(grow, 0), g1 = di_texel(grow, 1), g2 = di_texel(grow, 2);
    if (g0.z <= 0.0)
        return 0.0;
    vec3 gap = max(max(g1.xyz - high, low - g2.xyz), vec3(0.0));
    float d2 = dot(gap, gap);
    vec3 half_extent = 0.5 * (high - low), middle = 0.5 * (high + low);
    if (g2.w > 0.0 && sqrt(d2) * g2.w >= 1.0)
        return 0.0;
    if (g1.w > 0.5)
    {
        vec3 axis = di_texel(grow, 3).xyz, centre = 0.5 * (g1.xyz + g2.xyz);
        if (dot(middle - centre, axis) + dot(abs(axis), half_extent) < -0.05)
            return 0.0;
    }
    return g0.z / max(d2, max(dot(half_extent, half_extent), 0.01));
}

// the share of DI_GRID_RAYS rays from points of a cell's box to points of a group's lights that the structure lets
// through, no less than DI_GRID_FLOOR (a light behind a wall is seldom drawn for the room it does not light, never
// never: the mixture's density stays exact), as the old pass's once-a-set visibility pre-pass, here every frame
int di_light_pick(int group, float u, out float share);
#define DI_GRID_RAYS 2
#define DI_GRID_FLOOR 0.02
#define DI_GRID_BLEND 0.125
float di_group_seen(int group, vec3 low, vec3 high, inout uint h)
{
    vec4 g0 = di_texel(di_group_row(group), 0);
    float seen = 0.0;
    for (int k = 0; k < DI_GRID_RAYS; k++)
    {
        vec3 a = low + vec3(random(h), random(h), random(h)) * (high - low);
        float share;
        int row = di_light_pick(group, random(h), share);
        vec4 t0 = di_texel(row, 0), t4 = di_texel(row, 4);
        vec3 b = t0.xyz;
        if (int(t4.w) == DI_KIND_TRIANGLE)
        {
            vec4 t1 = di_texel(row, 1), t2 = di_texel(row, 2);
            float s = sqrt(random(h)), v = random(h);
            b += t1.xyz * (s * (1.0 - v)) + t2.xyz * (s * v);
        }
        vec3 d = b - a;
        float length_to = length(d);
        seen += length_to <= 0.05 ? 1.0 :
            visible_by(a, d / length_to, length_to - 0.02, -1, 0xffffffffu, RT_MASK_STRUCTURE);
    }
    return max(seen / float(DI_GRID_RAYS), DI_GRID_FLOOR);
}

// the dynamic lights' groups that are not the block's lights (each object's lamps, the flashlight): the first group
// after the block's (whose groups are the block's rows in order, pass.di_power.w of them: the game's own grid lists
// those, di_dynamic_read)
int di_others_first()
{
    return pass.di_counts.z + int(pass.di_power.w);
}

// a cell's list of those (its texel part: 4 of DI_DYNAMIC_SLOTS group ids, -1 none): the groups that light the cell's
// box most (di_group_weight; no seen share: a dynamic group's id is the frame's, and its occlusion is the pick's
// own ray's)
vec4 di_grid_dynamic(int part, vec3 low, vec3 high)
{
    int ids[DI_DYNAMIC_SLOTS];
    float ws[DI_DYNAMIC_SLOTS];
    for (int k = 0; k < DI_DYNAMIC_SLOTS; k++)
    {
        ids[k] = -1;
        ws[k] = 0.0;
    }
    for (int group = di_others_first(); group < pass.di_counts.w; group++)
    {
        float w = di_group_weight(group, low, high);
        if (!(w > ws[DI_DYNAMIC_SLOTS - 1]))
            continue;
        int at = DI_DYNAMIC_SLOTS - 1;
        while (at > 0 && ws[at - 1] < w)
        {
            ws[at] = ws[at - 1];
            ids[at] = ids[at - 1];
            at--;
        }
        ws[at] = w;
        ids[at] = group;
    }
    return vec4(float(ids[4 * part]), float(ids[4 * part + 1]), float(ids[4 * part + 2]), float(ids[4 * part + 3]));
}

// DI_GRID's texel (x from GRID_COLUMN, y the cell from the parity's first row): the 2 strongest of its groups, each
// by the share of it the cell sees
vec4 di_grid_texel(ivec2 at)
{
    int t = at.x - GRID_COLUMN, cell = at.y - pass.di.w;
    if (cell >= pass.di_dims.w)
        return vec4(-1.0, 0.0, -1.0, 0.0);
    ivec3 c = ivec3(cell % pass.di_dims.x, (cell / pass.di_dims.x) % pass.di_dims.y,
        cell / (pass.di_dims.x * pass.di_dims.y));
    float size = 1.0 / pass.di_grid.w;
    vec3 low = pass.di_grid.xyz + vec3(c) * size, high = low + size;
    vec4 best = vec4(-1.0, 0.0, -1.0, 0.0);
    // (texels 0 to DI_STATIC_TEXELS - 1 the level's light sources' groups, 2 a texel; the rest the cell's list of the
    // dynamic lights' groups the game's grid does not hold, di_grid_dynamic's)
    if (t >= DI_STATIC_TEXELS)
        return di_grid_dynamic(t - DI_STATIC_TEXELS, low, high);
    for (int group = t; group < pass.di_counts.z; group += DI_STATIC_TEXELS)
    {
        float w = di_group_weight(group, low, high);
        if (w > best.y)
        {
            best.zw = best.xy;
            best.xy = vec2(float(group), w);
        }
        else if (w > best.w)
            best.zw = vec2(float(group), w);
    }
    uint h = pcg4d(uvec4(uint(cell), uint(t), uint(pass.history.y), 0x2545u)).x;
    // (each group's seen share averaged over the frames where the frame before's texel had it: the grid's cells
    // fixed in the world, the weights steady from frame to frame; begun again where the grid is new)
    vec4 before = (pass.di.x & DI_GRID_FRESH) != 0 ? vec4(-1.0, 0.0, -1.0, 0.0) :
        texelFetch(light_table, ivec2(at.x, pass.di_before_grid + cell), 0);
    for (int k = 0; k < 2; k++)
    {
        float group = k == 0 ? best.x : best.z, w = k == 0 ? best.y : best.w;
        if (group < 0.0 || w <= 0.0)
            continue;
        float seen = di_group_seen(int(group), low, high, h), kept = -1.0;
        if (before.x == group && before.y > 0.0)
            kept = before.y;
        else if (before.z == group && before.w > 0.0)
            kept = before.w;
        // (the weight before is the same group's unseen weight by its seen share: the share back from it where the
        // group's light is unchanged, the static's)
        if (kept > 0.0)
            seen = mix(clamp(kept / w, DI_GRID_FLOOR, 1.0), seen, DI_GRID_BLEND);
        if (k == 0)
            best.y = w * seen;
        else
            best.w = w * seen;
    }
    return best;
}

// the pixel's cell's groups and weights (the level's light sources'): its row in the light table (-1 none) and their
// sum, the slots themselves read from the table where they are walked (di_cell_slots: two a texel), not kept (kept,
// DI_SLOTS groups and weights live across the RIS were the kernels' registers and local memory)
int di_cell_row;
float di_cell_total;
#ifdef LT_DI_RESERVOIR
// (the reservoirs' kernel keeps the cell's texels: its RIS walks the slots once a candidate, DI_CANDIDATES times a
// kind, and reading them again each walk cost more than keeping them (its pass 6.2 -> 7.4-8.8 ms on the 4090); the
// kernels that walk them once or twice read them where they walk)
vec4 di_cell_texels[DI_STATIC_TEXELS];
#endif

// texel t's two slots of the pixel's cell: their groups and weights (0 an empty slot's)
void di_cell_slots(int t, out ivec2 g, out vec2 w)
{
#ifdef LT_DI_RESERVOIR
    vec4 e = di_cell_texels[t];
#else
    vec4 e = texelFetch(light_table, ivec2(GRID_COLUMN + t, di_cell_row), 0);
#endif
    g = ivec2(int(e.x), int(e.z));
    w = vec2(e.x >= 0.0 ? e.y : 0.0, e.z >= 0.0 ? e.w : 0.0);
}

void di_cell_read(vec3 p)
{
    int cell = di_cell(p);
    di_cell_total = 0.0;
    di_cell_row = cell < 0 ? -1 : pass.di.w + cell;
    if (cell < 0)
        return;
    for (int t = 0; t < DI_STATIC_TEXELS; t++)
    {
#ifdef LT_DI_RESERVOIR
        di_cell_texels[t] = texelFetch(light_table, ivec2(GRID_COLUMN + t, di_cell_row), 0);
#endif
        ivec2 g;
        vec2 w;
        di_cell_slots(t, g, w);
        di_cell_total += w.x + w.y;
    }
}

// a group of kind k (0 the level's light sources, 1 the dynamic lights) by the kind's importance to the view (its
// global shares) for v in [0, 1): from the kind's alias table (xgpu_vulkan_lt.c's lt_di_alias, made with the shares:
// group j's texel 4, x its threshold, y its alias, of the kind's groups), so a draw is one group's read, not a search
// of the shares' sums (each step's read waiting on the one before), and each group is drawn with its share (texel
// 3's w, the chance the callers give it) exactly: v's bucket j = floor(v count), uniform over the groups, its
// fraction kept below the threshold or else the alias
int di_global_pick(float v, int k)
{
    int first = k == 0 ? 0 : pass.di_counts.z, count = k == 0 ? pass.di_counts.z : pass.di_counts.w - pass.di_counts.z;
    if (count <= 1)
        return first;
    float x = v * float(count);
    int j = min(int(x), count - 1);
    vec4 t = di_texel(di_group_row(first + j), 4);
    return first + (x - float(j) < t.x ? j : int(t.y));
}

// a level's group's density of being drawn by its candidates: the mixture of the level's importance to the view
// (DI_GLOBAL of it) and the pixel's cell's weights
float di_group_chance(int group)
{
    float global_share = di_cell_total > 0.0 ? pass.di_power.z : 1.0;
    float chance = global_share * di_texel(di_group_row(group), 3).w;
    if (di_cell_total > 0.0)
    {
        float w = 0.0;
        for (int t = 0; t < DI_STATIC_TEXELS; t++)
        {
            ivec2 g;
            vec2 slot_w;
            di_cell_slots(t, g, slot_w);
            w += g.x == group ? slot_w.x : 0.0;
            w += g.y == group ? slot_w.y : 0.0;
        }
        chance += (1.0 - global_share) * w / di_cell_total;
    }
    return chance;
}

// one candidate level group (-1 none) for u in [0, 1)
int di_group_pick(float u)
{
    float global_share = di_cell_total > 0.0 ? pass.di_power.z : 1.0;
    if (pass.di_counts.z <= 0 || pass.di_power.x <= 0.0)
        return -1;
    if (u < global_share)
        return di_global_pick(u / global_share, 0);
    float v = (u - global_share) / (1.0 - global_share) * di_cell_total, up_to = 0.0;
    int last = -1;
    for (int slot = 0; slot < DI_SLOTS; slot++)
    {
        ivec2 g;
        vec2 w;
        di_cell_slots(slot / 2, g, w);
        float slot_w = (slot & 1) == 0 ? w.x : w.y;
        up_to += slot_w;
        if (slot_w > 0.0)
        {
            last = (slot & 1) == 0 ? g.x : g.y;
            if (v < up_to)
                return last;
        }
    }
    return last;
}

// a group's light (its row) for u, and its share of the group: from the group's alias table (xgpu_vulkan_lt.c's
// lt_di_alias, made with the shares: a group of more than one light is of triangles, row j's texel 4 y its threshold
// and z its alias, of the group's rows), each light drawn with its share (texel 4's x) exactly, as di_global_pick
int di_light_pick(int group, float u, out float share)
{
    vec4 g0 = di_texel(di_group_row(group), 0);
    int first = int(g0.x), count = int(g0.y);
    share = 1.0;
    if (count <= 1)
        return first;
    float x = u * float(count);
    int j = min(int(x), count - 1);
    vec4 t = di_texel(first + j, 4);
    if (x - float(j) < t.y)
    {
        share = t.x;
        return first + j;
    }
    int row = first + int(t.z);
    share = di_texel(row, 4).x;
    return row;
}

// ---------- the reservoirs

struct DiReservoir
{
    int row;
    vec2 xi;
    float m, w;
};

// (a reservoir without a sample keeps its count: x -1 - M. Its candidates found no light here, but they are
// candidates all the same, and the merges' MIS weighs each technique by its count whatever it drew: a count that
// fell to 0 whenever a pixel's RIS came up empty (at the reach of a lamp's range, beside its shadow, where few of
// its candidates light the pixel) gave the merges' other samples the weight that pixel's candidates should have
// had, so lamp-lit ground was lit brighter where it was reused (a Jackal's shield glow 44% over the reference),
// and brighter than the denoiser's gradient pixels, which show their own reservoir: a new 1 pixel in 9 each frame,
// the sparkle about a shield's light on a still world)
DiReservoir di_read(vec4 t)
{
#ifdef STORE_DIRECT
    // (the light store's light at a structure pixel: no sample, no count, di_store_pixel)
    if (t.x <= DI_STORE_MARK)
        return DiReservoir(-1, vec2(0.0), 0.0, 0.0);
#endif
    if (t.x < 0.0)
        return DiReservoir(-1, vec2(0.0), max(-1.0 - t.x, 0.0), 0.0);
    int packed = int(t.x + 0.5);
    return DiReservoir(packed >> 5, t.yz, float(packed & 31), max(t.w, 0.0));
}

vec4 di_write(DiReservoir r)
{
    return r.row >= 0 ? vec4(float(r.row * 32 + int(r.m)), r.xi, max(r.w, 0.0)) : vec4(-1.0 - r.m, 0.0, 0.0, 0.0);
}

// xi for a point of the unit disk (concentric's inverse)
vec2 di_concentric_inverse(vec2 d)
{
    float rho = length(d);
    vec2 o;
    if (rho <= 0.0)
        o = vec2(0.0);
    else if (abs(d.x) > abs(d.y))
    {
        o.x = sign(d.x) * rho;
        o.y = o.x * atan(d.y / d.x) * 1.27323954;
    }
    else
    {
        o.y = sign(d.y) * rho;
        o.x = o.y * atan(d.x / d.y) * 1.27323954;
    }
    return clamp(o * 0.5 + 0.5, vec2(0.0), vec2(0.99999994));
}

// a spot's or a panel's candidate point for p drawn by the solid angle its disk's sphere fills seen from p (a direction
// uniform in that cone, onto the disk's plane; none where it passes beside the disk): xi, given as two numbers in
// [0, 1), made the point's own (the same xi di_light reads: the disk by the concentric map), and its density over
// xi returned (0: no point; 1: drawn by area, xi as given, where p is within the sphere). A spot's or a panel's light
// from a point of its disk falls as 1 / d^2, and drawn by area a point beside a receiver right by the disk (a spot
// held at a Jackal's feet, the ground under it) has a candidate weight many times the others' and is drawn rarely: a
// grain of white specks in its light however the light is chosen. By solid angle each candidate's estimate is the
// light's intensity by its profile and the cone's solid angle: bounded however near (di_triangle_draw's, for disks)
float di_disk_draw(int row, vec3 p, inout vec2 xi)
{
    vec4 t0 = di_texel(row, 0), t1 = di_texel(row, 1), t2 = di_texel(row, 2), t3 = di_texel(row, 3);
    vec3 centre = di_centre(row, t0, int(di_texel(row, 4).w)), f = t1.xyz;
    float radius = t0.w;
    vec3 to = centre - p;
    float dc2 = dot(to, to), r2 = radius * radius;
    if (!(radius > 0.0) || dc2 <= r2 * 1.0001)
        return 1.0;
    float dc = sqrt(dc2);
    vec3 w = to / dc;
    // (the cone: cos of its half angle, its solid angle)
    float cos_max = sqrt(max(1.0 - r2 / dc2, 0.0)), omega = 6.2831853 * (1.0 - cos_max);
    if (!(omega > 0.0))
        return 1.0;
    float cos_t = 1.0 - xi.x * (1.0 - cos_max), sin_t = sqrt(max(1.0 - cos_t * cos_t, 0.0));
    float phi = 6.2831853 * xi.y;
    vec3 a = normalize(abs(w.z) < 0.9 ? cross(w, vec3(0.0, 0.0, 1.0)) : cross(w, vec3(1.0, 0.0, 0.0)));
    vec3 d = w * cos_t + (a * cos(phi) + cross(w, a) * sin(phi)) * sin_t;
    // (onto the disk's plane: through its middle, its normal forward)
    float along = dot(d, f);
    if (abs(along) < 1.0e-8)
        return 0.0;
    float hit = dot(to, f) / along;
    if (!(hit > 0.0))
        return 0.0;
    vec3 q = p + d * hit - centre;
    vec2 local = vec2(dot(q, t3.xyz), dot(q, t2.xyz)) / radius;
    if (dot(local, local) >= 1.0)
        return 0.0;
    xi = di_concentric_inverse(local);
    // (the density over xi: 1 / omega over directions as one over the disk's area (|cos| at the disk / d^2), by its
    // area, the concentric map's Jacobian: the disk's area over xi's unit square)
    return abs(along) * 3.14159265 * r2 / (omega * hit * hit);
}

// a light table triangle's candidate point for p by its solid angle (lt/light_tree.glsl's triangle_draw, its row's
// corner, edges and area): xi made the point's own, its density over xi returned
float di_triangle_draw(int row, vec3 p, inout vec2 xi)
{
    vec4 t0 = di_texel(row, 0), t1 = di_texel(row, 1), t2 = di_texel(row, 2);
    return triangle_draw(t0.xyz, t1.xyz, t2.xyz, t1.w, p, xi);
}

// one candidate of a group drawn with density chance (the group's; v picks its light, xi its point, drawn by the
// light's own density): its row, chance by the light's share and the point's density; -1 none (chance 0). di_ris
// weighs it into its RIS of count candidates (GRIS's constant weights)
int di_candidate_draw(int group, inout float chance, float v, inout vec2 xi, vec3 p)
{
    float share;
    int row = di_light_pick(group, v, share);
    chance *= share;
    int light_kind = int(di_texel(row, 4).w);
    if (light_kind == DI_KIND_TRIANGLE)
        chance *= di_triangle_draw(row, p, xi);
    else if (light_kind == SPOT || light_kind == PANEL)
        chance *= di_disk_draw(row, p, xi);
    return chance <= 0.0 ? -1 : row;
}

// ---------- the dynamic lights' candidates
//
// Drawn by their light at the pixel itself, over every dynamic light that can reach it: the block's lights in the
// game's own grid's cell about the pixel (cell_lights: each light whose sphere meets the cell, as the old samplers
// enumerated them), each weighed by its unshadowed light at the pixel's point (light_estimate, from its middle), and
// the other dynamic groups (each object's lamps, the flashlight: no range) the unified grid lists for the cell
// (di_grid_dynamic), each by its bound at the point (di_group_weight). The pixel's own weights, not the cell's: a
// cell is metres across, and among the dozens of lights a firefight brings into one (a50's play-test: 117 dynamic
// groups, cells 7.5 world units), the cell's ranking (intensity over the distance to the cell's box) kept 4 groups
// that were not the ones lighting the ground there: a Jackal's shield light at its feet came only from the view's
// share, a candidate in some frames with a large weight, which the reuse held: the flicker about the shields
// (#1433); a lamp right by the ground, the specks (#1406).
//
// The candidates: DI_DYNAMIC_GLOBAL by the view's importance (the global shares: every dynamic light that lights
// anything can be drawn), the rest by the pixel's weights, stratified over them; each candidate's density the
// mixture of the two by their counts (the balance heuristic's: Veach's multi-sample model, unbiased for any counts).
// Where none of the pixel's lights reach it: all by the view's.
#define DI_DYNAMIC_GLOBAL 1

// the pixel's lights: their groups and weights (the first DI_LOCAL found: the block's lights in the cell's mask
// order, then the list's; any past them can be drawn by the view's share alone, the mixture's density exact all the
// same), the others' sum (the heroes left out) and its heroes
#define DI_LOCAL 16
int di_local_g[DI_LOCAL];
float di_local_w[DI_LOCAL];
int di_local_count;
float di_dynamic_total;
// the pixel's heroes (di_dynamic_read's: its 2 strongest dynamic groups, -1 none)
ivec2 di_heroes;

// a light of the pixel's, its weight w: kept, and ranked among the heroes
void di_local_add(int group, float w, inout vec2 best)
{
    if (!(w > 0.0))
        return;
    if (di_local_count < DI_LOCAL)
    {
        di_local_g[di_local_count] = group;
        di_local_w[di_local_count] = w;
        di_local_count++;
    }
    if (w > best.x)
    {
        best.y = best.x;
        di_heroes.y = di_heroes.x;
        best.x = w;
        di_heroes.x = group;
    }
    else if (w > best.y)
    {
        best.y = w;
        di_heroes.y = group;
    }
}

// the pixel's lights (the block's in the game's grid's cell, the unified grid's list): read, its heroes found (the
// 2 strongest), and the others' weights' sum (the reservoir's candidates are the others)
void di_dynamic_read(vec3 p, vec3 n, vec3 shaded)
{
    vec3 at = p + n * 0.02;
    int rows = int(pass.di_power.w);
    uvec4 mask = rows > 0 ? cell_lights(at) : uvec4(0u);
    int cell = di_cell(at);
    di_local_count = 0;
    di_heroes = ivec2(-1);
    vec2 best = vec2(0.0);
    for (int word = 0; word < 4; word++)
    {
        uint bits = mask[word];
        while (bits != 0u)
        {
            int bit = findLSB(bits);
            bits &= bits - 1u;
            int row = 32 * word + bit;
            if (row < rows)
                di_local_add(pass.di_counts.z + row, light_estimate(row, p, shaded), best);
        }
    }
    for (int t = 0; cell >= 0 && t < DI_DYNAMIC_SLOTS / 4; t++)
    {
        vec4 e = texelFetch(light_table, ivec2(GRID_COLUMN + DI_STATIC_TEXELS + t, pass.di.w + cell), 0);
        for (int j = 0; j < 4; j++)
            if (e[j] >= 0.0)
                di_local_add(int(e[j]), di_group_weight(int(e[j]), at, at), best);
    }
    di_dynamic_total = 0.0;
    for (int k = 0; k < di_local_count; k++)
        if (di_local_g[k] != di_heroes.x && di_local_g[k] != di_heroes.y)
            di_dynamic_total += di_local_w[k];
}

// a dynamic group's weight at the pixel (0: not one of the pixel's kept lights, or a hero)
float di_dynamic_weight(int group)
{
    if (group == di_heroes.x || group == di_heroes.y)
        return 0.0;
    for (int k = 0; k < di_local_count; k++)
        if (di_local_g[k] == group)
            return di_local_w[k];
    return 0.0;
}

// (di_ris's candidates' techniques: the light tree's leaves, a group's light (the rule's groups, the dynamic lights'))
#define DI_FROM_TREE 0
#define DI_FROM_GROUP 1

// RIS over the mixture's candidates at p: its sample, W, M = 1; target its unshadowed luminance. kind 0 the level's
// light sources, 1 the dynamic lights.
// Every candidate of either kind is drawn in turn by its own technique, then weighed by its light here through the
// one di_light below: the light (with the light tree's material evaluation within it) is the RIS's heavy part, and
// one call of it in one loop is one copy of it for the shader compiler (as each candidate's own call was one copy
// each: eight of di_light, ~/dev/rt2-compile-fix.md). The candidates, their numbers and their order are the ones
// each technique's own loop drew
DiReservoir di_ris(vec3 p, vec3 n, vec3 shaded, int receiver, int kind, inout uint h, out float target)
{
    DiReservoir r = DiReservoir(-1, vec2(0.0), 1.0, 0.0);
    float w_sum = 0.0;
    target = 0.0;
    float count = float(DI_CANDIDATES);
    // the level's light sources: (each kind of light its own candidates, a technique of its own: the level's light
    // sources and the dynamic lights (lamps, punctual lights, the flashlight) never crowd each other out, as their own
    // samplers did not)
    // (the light tree's leaves take a share of the candidates, the rule's groups the rest: each candidate's chance
    // its own technique's by its share of the count, the two drawing apart lights)
    // (no cosine-ray candidate beside the tree's: a cosine ray a pixel to the first emitter it met, unbounded, was
    // the reservoirs' costliest ray (~1.5 ms of b30 1814's ~35.5 at 1080p on a 4090) and moved neither the mean nor
    // the noise under Ray Reconstruction (b30 1814, a10 cryo, a50's light cards); the tree's own technique draws
    // every leaf the ray could meet)
    int from_tree = 0;
    float groups_share = 0.0;
    // the dynamic lights: DI_DYNAMIC_GLOBAL candidates by the view's importance, the rest the pixel's own (stratified
    // over its lights' weights: one walk of them, candidate j at (j + u) / local_count of their sum; the last light
    // takes what the sum's rounding leaves)
    int global_count = 0, local_count = 0, last = -1, at = -1;
    float global_share = 0.0, local_share = 0.0, step = 0.0, next = 0.0, up_to = 0.0, at_chance = 0.0;
    int slots;
    if (kind == 1)
    {
        if (pass.di_power.y <= 0.0 || pass.di_counts.w <= pass.di_counts.z)
            return r;
        di_dynamic_read(p, n, shaded);
        global_count = di_dynamic_total > 0.0 ? DI_DYNAMIC_GLOBAL : DI_CANDIDATES;
        global_share = float(global_count) / count;
        local_share = 1.0 - global_share;
        local_count = DI_CANDIDATES - global_count;
        slots = DI_CANDIDATES;
    }
    else
    {
        from_tree = tree_candidates(DI_CANDIDATES, pass.di_power.x);
        groups_share = float(DI_CANDIDATES - from_tree) / count;
        slots = DI_CANDIDATES;
    }
    for (int c = 0; c < slots; c++)
    {
        // (the candidate: its technique, its light's row, its point xi; a group's light drawn from group with
        // chance by v)
        int from = DI_FROM_GROUP, row = -1, group = -1;
        vec2 xi;
        float chance = 0.0, v = 0.0;
        if (kind == 0 && c < from_tree)
        {
            // (the alias table's draw takes a whole 32-bit number: its bucket and its comparison, tree_pick)
            int leaf = tree_pick(hash_next(h), chance);
            xi = vec2(random(h), random(h));
            if (leaf < 0)
                continue;
            // (its point by the solid angle its triangle fills: the leaf's chance by the point's density)
            chance *= tree_leaf_draw(uint(leaf), p, xi) * float(from_tree) / count;
            if (!(chance > 0.0))
                continue;
            from = DI_FROM_TREE;
            row = DI_TREE_ROW + leaf;
        }
        else if (kind == 0)
        {
            if (!(pass.di_power.x > 0.0))
                continue;
            if (c == from_tree)
                di_cell_read(p + n * 0.02);
            float u = random(h);
            v = random(h);
            xi = vec2(random(h), random(h));
            group = di_group_pick(u);
            if (group < 0)
                continue;
            chance = di_group_chance(group) * groups_share;
        }
        else if (c < global_count)
        {
            float u = random(h);
            v = random(h);
            xi = vec2(random(h), random(h));
            group = di_global_pick(u, 1);
            // (a hero's light is the heroes' estimate's: its target here 0)
            if (group == di_heroes.x || group == di_heroes.y)
                continue;
            chance = global_share * di_texel(di_group_row(group), 3).w;
            if (local_share > 0.0)
                chance += local_share * di_dynamic_weight(group) / di_dynamic_total;
        }
        else
        {
            if (c == global_count)
            {
                step = di_dynamic_total / float(local_count);
                next = random(h) * step;
                for (int k = 0; k < di_local_count; k++)
                    if (di_local_g[k] != di_heroes.x && di_local_g[k] != di_heroes.y)
                        last = k;
            }
            // (on to the light the candidate's place in the walk falls in, the heroes passed over)
            while (at < 0 || !(next < up_to || at == last))
            {
                at++;
                int g = di_local_g[at];
                if (g == di_heroes.x || g == di_heroes.y)
                    continue;
                float w = di_local_w[at];
                up_to += w;
                at_chance = global_share * di_texel(di_group_row(g), 3).w + local_share * w / di_dynamic_total;
            }
            group = di_local_g[at];
            chance = at_chance;
            v = random(h);
            xi = vec2(random(h), random(h));
            next += step;
        }
        if (from == DI_FROM_GROUP)
        {
            row = di_candidate_draw(group, chance, v, xi, p);
            if (row < 0)
                continue;
        }
        // (the candidate's light here: the one call)
        float t = luminance_of(di_light(row, p, n, shaded, xi, receiver));
        float w;
        if (from == DI_FROM_GROUP)
        {
            if (t <= 0.0)
                continue;
            w = t / (count * chance);
        }
        else
            w = t > 0.0 ? t / (count * chance) : 0.0;
        w_sum += w;
        if ((from == DI_FROM_GROUP || w > 0.0) && random(h) * w_sum < w)
        {
            r.row = row;
            r.xi = xi;
            target = t;
        }
    }
    r.w = target > 0.0 ? w_sum / target : 0.0;
    if (target <= 0.0)
        r.row = -1;
    return r;
}

// a sample's target (its unshadowed light's luminance) at a point, by a row (-1: none, 0)
float di_target(int row, vec2 xi, vec3 p, vec3 n, vec3 shaded, int receiver)
{
    return row >= 0 ? luminance_of(di_light(row, p, n, shaded, xi, receiver)) : 0.0;
}

// a domain's heroes as their rows (first, count; first -1 none): rows of that domain's frame
ivec4 di_hero_rows(ivec2 heroes)
{
    ivec4 rows = ivec4(-1, 0, -1, 0);
    for (int k = 0; k < 2; k++)
        if (heroes[k] >= 0)
        {
            vec4 g0 = di_texel(di_group_row(heroes[k]), 0);
            rows[2 * k] = int(g0.x);
            rows[2 * k + 1] = int(g0.y);
        }
    return rows;
}

// whether a row is one of a domain's heroes'
bool di_hero_row(int row, ivec4 heroes)
{
    return (row >= heroes.x && row < heroes.x + heroes.y) || (row >= heroes.z && row < heroes.z + heroes.w);
}

// the dynamic lights' reservoir's target at a domain: the light less the domain's heroes' (the heroes' estimate's)
float di_target_of(int row, vec2 xi, vec3 p, vec3 n, vec3 shaded, int receiver, ivec4 heroes)
{
    return row >= 0 && !di_hero_row(row, heroes) ? di_target(row, xi, p, n, shaded, receiver) : 0.0;
}

// the heroes kept at a pixel (the reservoirs' third part, xgpu_vulkan_lt.c's: kind 2), of the image's frame
ivec4 di_heroes_at(ivec2 at)
{
    return ivec4(texelFetch(reservoirs, at + ivec2(2 * textureSize(inputs, 0).x, 0), 0));
}

// a light of a range of rows (a group's) for u, and its share of them (di_light_pick's)
int di_light_pick_rows(int first, int count, float u, out float share)
{
    share = 1.0;
    if (count <= 1)
        return first;
    int low = 0, high = count - 1;
    while (low < high)
    {
        int middle = (low + high) >> 1;
        if (di_texel(first + middle, 3).w > u)
            high = middle;
        else
            low = middle + 1;
    }
    share = di_texel(first + low, 4).x;
    return first + low;
}

// the heroes' estimate at the pixel: each hero group one point (its light by its share, a point of it as the
// reservoirs draw one), at the frame's stratified numbers (R2 by the frame: a hero lit by the same points in the
// re-shade as in the main draw), with its shadow ray
// whether p is within a punctual light's body (lt/e1.frag's emitter_body: the reach its shadow rays stop short of),
// where its shadow ray is none and its light would be counted on its own emitter at its whole exitance: a hit there
// is the emitter itself (a needle stuck in a rock's glow, a plasma bolt), whose light the ray's origin's own direct
// light already counts (lt/indirect.glsl's direct_one leaves it out the same way). A triangle's never: its light is
// 0 on its own plane
bool di_within_body(int row, vec3 p)
{
    if (row < 0 || row >= DI_TREE_ROW || int(di_texel(row, 4).w) == DI_KIND_TRIANGLE)
        return false;
    vec4 t0 = di_texel(row, 0);
    return distance(p, t0.xyz) < emitter_body(t0.w);
}


// a punctual light's (a point's, a spot's) light at a hit as the hit's footprint receives it, over its light at the
// one point (di_light's last: lit from its emitter's point di_light_point, cos / d^2 there di_light_geometry). What
// a ray's hit stands for is its footprint, not a point (the cache's cells, the ray cone's filtering: path-space
// filtering, Keller et al. 2016), and a point light near a surface lights a point of it by I cos / d^2 without bound
// (one point's sample of a surface's light, of unbounded variance: a cache cell lit as though the whole of it were
// that point). Its light over the footprint S (a square of side wide in the plane of n about p) is exact: the mean of
// cos / d^2 over S is the solid angle S subtends at the emitter's point over S's area, Omega_S / |S|
// (dOmega = cos dA / d^2), Omega_S by Van Oosterom and Strackee (1983) on S's two triangles. So the light at the hit
// is di_light's times Omega_S / (|S| di_light_geometry): the same far off (Omega_S -> |S| cos / d^2), bounded near
// (Omega_S <= 2 pi), never floored; the bump's tilt within the footprint not counted (below its size). 1 with no
// footprint, no light from di_light, or another kind (a light tree leaf's row, past the table's: a triangle, its kind
// never read from the table, which has no row there)
float di_footprint(int row, vec3 p, vec3 n, float wide)
{
    int kind = row >= DI_TREE_ROW ? DI_KIND_TRIANGLE : int(di_texel(row, 4).w);
    if (!(wide > 0.0) || (kind != POINT && kind != SPOT) || !(di_light_geometry > 0.0) ||
        !(dot(n, di_light_point - p) > 0.0))
        return 1.0;
    // (Omega_S / |S|: lt/light_tree.glsl's footprint_geometry)
    return footprint_geometry(p, n, di_light_point, wide) / di_light_geometry;
}

// one hero group's light (its rows first to first + count; first -1 none): one light of it by its share at u, one
// point of that light at xi as the reservoirs draw one, over their density, with its shadow ray where seen; at a hit
// (body: di_hit_layers'), 0 where p is within the light's body (di_within_body).
// Drawn (di_hero_draw: the light's row, -1 none, xi moved to its point, its density) apart from its light there (one
// di_light, the caller's), then shaded (di_hero_shade): a caller that weighs other lights too takes all of them
// through its one di_light (di_hit_layers)
int di_hero_draw(int first, int count, inout vec2 xi, float u, vec3 p, bool body, out float density)
{
    density = 0.0;
    if (first < 0 || count <= 0)
        return -1;
    float share;
    int row = di_light_pick_rows(first, count, u, share);
    if (body && di_within_body(row, p))
        return -1;
    density = share;
    int light_kind = int(di_texel(row, 4).w);
    if (light_kind == DI_KIND_TRIANGLE)
        density *= di_triangle_draw(row, p, xi);
    else if (light_kind == SPOT || light_kind == PANEL)
        density *= di_disk_draw(row, p, xi);
    return density > 0.0 ? row : -1;
}

// (f the drawn light's di_light, its last)
vec3 di_hero_shade(vec3 f, int row, float density, vec3 p, vec3 n, bool seen, bool body)
{
    if (dot(f, f) <= 0.0)
        return vec3(0.0);
    // (at a hit, a punctual light over the hit's footprint: di_footprint)
    if (body)
        f *= di_footprint(row, p, n, di_hit_wide);
#ifdef LT_DI_SHADE
    return seen ? di_wave_defer(f / density) : f / density;
#else
    return f * (seen ? di_through() : vec3(1.0)) / density;
#endif
}

vec3 di_hero_light(int first, int count, vec2 xi, float u, vec3 p, vec3 n, vec3 shaded, int receiver, bool seen,
    bool body)
{
    float density;
    int row = di_hero_draw(first, count, xi, u, p, body, density);
    if (row < 0)
        return vec3(0.0);
    return di_hero_shade(di_light(row, p, n, shaded, xi, receiver), row, density, p, n, seen, body);
}

vec3 di_heroes_light(ivec2 pixel, vec3 p, vec3 n, vec3 shaded, int receiver, ivec4 heroes)
{
    vec3 lit = vec3(0.0);
    for (int k = 0; k < 2; k++)
        lit += di_hero_light(heroes[2 * k], heroes[2 * k + 1], stratified(pixel, 5.0 + float(k)),
            stratified(pixel, 7.0 + float(k)).x, p, n, shaded, receiver, (pass.control.w & VISIBILITY) != 0,
            false);
    return lit;
}

// a row's row the frame before (the level's: the same; a dynamic light's by its stable id, texel 7's y; -1 none)
int di_row_before(int row)
{
    return !di_dynamic_row(row) ? row : int(di_texel(row, 7).y);
}

// the balance heuristic's share of a technique with count m and target t against another's (m_other, t_other)
float di_balance(float m, float t, float m_other, float t_other)
{
    float all = m * t + m_other * t_other;
    return all > 0.0 ? m * t / all : 0.0;
}

// a candidate into the reservoir being built (w its GRIS weight: MIS share x target here x W)
void di_take(inout DiReservoir r, inout float w_sum, inout float target, int row, vec2 xi, float t, float w, float u)
{
    if (w <= 0.0)
        return;
    w_sum += w;
    if (u * w_sum < w)
    {
        r.row = row;
        r.xi = xi;
        target = t;
    }
}

// where pixel q was the frame before (the previous camera, its inputs' distance) and its geometric normal
vec3 di_previous_point(ivec2 q, out vec3 normal)
{
    uvec4 before = texelFetch(previous_inputs, q, 0);
    normal = unfold(unpackSnorm2x16(before.x));
    // (the frame before's world, whose lights the history's targets are taken with: the weapon's own projection then)
    return previous_pixel_point(q, before);
}

// this frame's point at a pixel (its inputs' words)
vec3 di_point(ivec2 pixel, uvec4 words)
{
    return pixel_point(pixel, words);
}

// ---------- the kernel

// the pixel's reservoir (DI_RESERVOIR): RIS, its pick's visibility traced (an unseen pick keeps its count and weighs 0:
// visibility reuse, so that an occluded light, a lamp behind the wall, never wins the merges after it), merged with
// the frame before's reservoir at the same surface (at every pixel but in the denoiser's re-shade; reuse false: RIS
// alone, what the re-shade and the main draw at the gradient pixels draw, the same on both sides)
DiReservoir di_sample(ivec2 pixel, vec3 p, vec3 n, vec3 shaded, int receiver, uint owner_word, bool reuse, int kind)
{
    uint h = seed(pixel, 11u + uint(kind));
    float target;
    di_heroes = ivec2(-1);
    DiReservoir r = di_ris(p, n, shaded, receiver, kind, h, target);
    // (the dynamic lights' heroes: this pixel's, found by its RIS; the frame before's pixel's, kept)
    ivec4 heroes_now = kind == 1 ? di_hero_rows(di_heroes) : ivec4(-1, 0, -1, 0), heroes_before = ivec4(-1, 0, -1, 0);
    // (the history: the frame before's reservoir where the surface was)
    ivec2 q;
    bool history = reuse && (pass.control.w & RESET) == 0 && reproject(p, n, owner_word, q);
    // (its history from a pixel about where it was, permuted each frame: the temporal reuse randomized)
    if (history)
        q = permuted_before(q, p, n, owner_word, 31u + uint(kind));
    DiReservoir before = DiReservoir(-1, vec2(0.0), 0.0, 0.0);
    int row_now = -1;
    float m_before = 0.0;
    if (history)
    {
        before = di_read(texelFetch(reservoirs, q + ivec2(kind * textureSize(inputs, 0).x, 0), 0));
        // (the light's row now, by its stable id: none, the history dropped, not merged as dark)
        row_now = di_dynamic_row(before.row) ? int(di_texel(before.row, 7).x) : before.row;
        m_before = min(before.m, max(DI_M_CAP - r.m, 0.0));
    }
    // (merge: the history's sample merged with this frame's; counted: a history without a sample, its count merged)
    bool merge = history && row_now >= 0 && m_before > 0.0;
    bool counted = history && !merge && before.row < 0 && m_before > 0.0;
    vec3 was_n = vec3(0.0), was_p = vec3(0.0);
    if (merge || counted)
    {
        was_p = di_previous_point(q, was_n);
        if (kind == 1)
            heroes_before = di_heroes_at(q);
    }
    // (the lights the reservoir weighs, in turn, through one di_light (its one copy for the shader compiler,
    // ~/dev/rt2-compile-fix.md): e 0 this frame's pick, its shadow ray (an unseen pick keeps its count and weighs 0);
    // the merge's targets (the balance heuristic's, below): e 1 the history's sample here now, its ray the validation
    // ray, e 2 the history's on the frame before's surface by the frame before's record of its light, e 3 this
    // frame's there (a history without a sample: e 3 alone). A target is the light less the domain's heroes')
    float t_now_before = 0.0, seen_before = 1.0, t_was_before = 0.0, t_was_now = 0.0;
    for (int e = 0; e < 4; e++)
    {
        bool fresh = r.row >= 0 && r.w > 0.0;
        if (e == 0 ? !(fresh && (pass.control.w & VISIBILITY) != 0) : e < 3 ? !merge : !(merge || (counted && fresh)))
            continue;
        int row = e == 0 ? r.row : e == 1 ? row_now : e == 2 ? before.row : r.row >= 0 ? di_row_before(r.row) : -1;
        vec2 xi = e == 0 || e == 3 ? r.xi : before.xi;
        vec3 at = e < 2 ? p : was_p, at_n = e < 2 ? n : was_n;
        float t = row >= 0 && (e == 0 || !di_hero_row(row, e == 1 ? heroes_now : heroes_before)) ?
            luminance_of(di_light(row, at, at_n, shaded, xi, receiver)) : 0.0;
        if (e == 0)
        {
            if (di_seen() <= 0.0)
                r.w = 0.0;
        }
        else if (e == 1)
        {
            // (the history's sample seen from here now: the validation ray, the ray of the di_light just taken.
            // Both samples' targets here then carry this frame's visibility, the fresh pick's (traced above) and the
            // history's: a history kept from when its light was seen, never tested again, outweighed the fresh picks
            // that a wall hides (they weigh 0) and brightened the room by a fifth)
            t_now_before = t;
            if (t_now_before > 0.0 && (pass.control.w & VISIBILITY) != 0)
                seen_before = di_seen();
        }
        else if (e == 2)
            t_was_before = t;
        else
            t_was_now = t;
    }
    if (merge)
    {
        // (the merge's MIS, the balance heuristic over the two techniques, this frame's RIS (count r.m) and the
        // history (m_before): each sample's target at both, the history's on the frame before's surface by the
        // frame before's record of its light; unbiased where the light moved (a lamp come nearer is not
        // over-weighted, as the M-weighted merge did))
        float seen_now = r.w > 0.0 ? 1.0 : 0.0;
        t_now_before *= seen_before;
        target *= seen_now;
        // (the frame before's targets with the visibility found here: the light seen then as now)
        t_was_before = t_was_before * seen_before;
        t_was_now = r.row >= 0 ? t_was_now * seen_now : 0.0;
        float w_now = r.row >= 0 ? di_balance(r.m, target, m_before, t_was_now) * target * r.w : 0.0;
        float w_before = di_balance(m_before, t_was_before, r.m, t_now_before) * t_now_before * before.w;
        DiReservoir merged = DiReservoir(-1, vec2(0.0), r.m + m_before, 0.0);
        float w_sum = 0.0, chosen = 0.0;
        di_take(merged, w_sum, chosen, r.row, r.xi, target, w_now, random(h));
        di_take(merged, w_sum, chosen, row_now, before.xi, t_now_before, w_before, random(h));
        merged.w = merged.row >= 0 && chosen > 0.0 ? w_sum / chosen : 0.0;
        // (neither seen: a sample of weight 0 kept with the count, never the count dropped. A count that falls
        // back to 1 whenever both samples are hidden depends on the visibility the weights depend on, and the
        // M-weighted merge is unbiased only for counts that do not: a hidden sun's picks, frequent indoors, made
        // a30's lamp-lit room 18% too bright)
        if (merged.row < 0)
        {
            merged.row = r.row >= 0 ? r.row : row_now;
            merged.xi = r.row >= 0 ? r.xi : before.xi;
        }
        r = merged;
    }
    // (a history without a sample: its count merged all the same, this frame's sample weighed against it by
    // the balance heuristic, as above with the history's weight 0)
    else if (counted)
    {
        if (r.row >= 0 && r.w > 0.0)
            r.w *= di_balance(r.m, target, m_before, t_was_now);
        r.m += m_before;
    }
    return r;
}

// ---------- the spatial reuse

// the main draw's light of kind k at the pixel: its reservoir merged with DI_NEIGHBOURS neighbours' within
// DI_REACH pixels on a like surface (the old samplers' spatial pass, which the punctual lights' and the level's light
// sources' reservoirs had: a pick drawn with a small chance at one pixel, a large weight, is shared by its
// neighbours at their own MIS weights instead of standing alone for the frames its history keeps it). The MIS is
// pairwise (below), by the reservoirs' counts M and their targets (unshadowed); the merged pick shaded with one shadow ray where it is a neighbour's (the pixel's own
// was traced or validated this frame, W 0 where unseen). A neighbour's pick unseen where it was drawn weighs 0 here
// (visibility reuse, as in the temporal merge)
#define DI_REACH 12.0
// (the merge's domains: the pixel's own (j 0) and its neighbours taken, each kept as its pixel alone (x + 65536 y,
// one word of a uvec4: DI_NEIGHBOURS + 1 at most 4) and read again where it is weighed (di_domain), not kept whole:
// the domains' points, normals, receivers, heroes and reservoirs as arrays indexed at run time were the kernel's
// local memory and its most registers; the same texels give the same values)
#if DI_NEIGHBOURS + 1 > 4
#error "di_spatial keeps its domains' pixels in a uvec4"
#endif

// a neighbour's domain at its pixel at (di_spatial's j > 0): its point, normals (the shaded one the geometric where the
// guides hold none or it faces away), receiver, heroes (kind 1's) and reservoir of kind k
void di_domain(ivec2 at, int k, int half_width, out vec3 p, out vec3 n, out vec3 shaded, out int receiver,
    out ivec4 heroes, out DiReservoir r)
{
    uvec4 there = texelFetch(inputs, at, 0);
    n = unfold(unpackSnorm2x16(there.x));
    shaded = unfold(unpackSnorm2x16(texelFetch(guides, at, 0).x));
    if (dot(shaded, shaded) < 0.5 || dot(shaded, n) < 0.0)
        shaded = n;
    p = di_point(at, there);
    receiver = int(there.w);
    heroes = k == 1 ? di_heroes_at(at) : ivec4(-1, 0, -1, 0);
    r = di_read(texelFetch(reservoirs, at + ivec2(k * half_width, 0), 0));
}

vec3 di_spatial(ivec2 pixel, vec3 p, vec3 n, vec3 shaded, int receiver, float distance, int k, int half_width)
{
    uint h = seed(pixel, 21u + uint(k));
    // (each domain's heroes, the dynamic lights': a target there is the light less its heroes')
    ivec4 own_heroes = k == 1 ? di_heroes_at(pixel) : ivec4(-1, 0, -1, 0);
    DiReservoir own_r = di_read(texelFetch(reservoirs, pixel + ivec2(k * half_width, 0), 0));
    uvec4 domains = uvec4(0u);
    int count = 1;
    for (int j = 0; j < DI_NEIGHBOURS; j++)
    {
        float angle = random(h) * 6.2831853, reach = 2.0 + random(h) * (DI_REACH - 2.0);
        ivec2 at = pixel + ivec2(round(vec2(cos(angle), sin(angle)) * reach));
        if (any(lessThan(at, pass.corners.xy)) || any(greaterThanEqual(at, pass.corners.zw)))
            continue;
        uvec4 there = texelFetch(inputs, at, 0);
        vec3 there_n = unfold(unpackSnorm2x16(there.x));
        if ((there.y & INPUT_PRESENT) == 0u || abs(uintBitsToFloat(there.z) - distance) > 0.1 * distance ||
            dot(there_n, n) < 0.9)
            continue;
        domains[count] = uint(at.x) + 65536u * uint(at.y);
        count++;
    }
    // (pairwise MIS, Bitterli 2022 with confidence weights, as ReSTIR GI's spatial merge (lt/indirect.glsl's gi_pair):
    // the pixel's own reservoir c against each neighbour i as a pair, c's count split among the pairs (M_c / k), the
    // pairs weighted lambda_i = (M_i + M_c / k) / (M_c + sum M_j); the same unshadowed targets as before, each pair's
    // weights summing to 1 at every sample. Its targets O(k) (c's sample here; at each neighbour's surface c's sample,
    // and the neighbour's own sample there and here), each neighbour's domain read once, all through one
    // di_target_of (its one copy for the shader compiler, ~/dev/rt2-compile-fix.md); the generalized balance
    // heuristic took every sample's target at every domain, (k + 1) squared, each domain read again for each)
    int pairs = count - 1;
    float m_total = own_r.m;
    for (int i = 1; i < count; i++)
        m_total += di_read(texelFetch(reservoirs, ivec2(domains[i] & 65535u, domains[i] >> 16) +
            ivec2(k * half_width, 0), 0)).m;
    float m_share = pairs > 0 ? own_r.m / float(pairs) : own_r.m;
    float c_own = 0.0, m_c = 0.0, w_sum = 0.0, chosen_target = 0.0;
    int chosen = -1;
    DiReservoir chosen_r = own_r;
    vec3 pi = p, ni = n, si = shaded;
    int ri = receiver;
    ivec4 hi = own_heroes;
    DiReservoir r = own_r;
    float there = 0.0, own = 0.0;
    // (the evaluations in turn, s = 3 i + e: s 0 c's sample here; then each neighbour i's e 0 c's sample at its
    // surface, e 1 its own sample there, e 2 its own sample here)
    for (int s = 0; s < 3 * count - 2; s++)
    {
        int i = s == 0 ? 0 : (s - 1) / 3 + 1, e = s == 0 ? 2 : (s - 1) % 3;
        if (s > 0 && e == 0)
            di_domain(ivec2(domains[i] & 65535u, domains[i] >> 16), k, half_width, pi, ni, si, ri, hi, r);
        bool from_c = s == 0 || e == 0;
        if (from_c ? !(own_r.row >= 0 && own_r.w > 0.0) || (s > 0 && !(c_own > 0.0)) :
            r.row < 0 || r.w <= 0.0 || (e == 2 && !(own > 0.0)))
        {
            if (s > 0 && e == 0)
                there = 0.0;
            if (e == 1)
                own = 0.0;
            if (s == 0 || e != 2)
                continue;
        }
        else
        {
            bool at_i = s > 0 && e < 2;
            float target = di_target_of(from_c ? own_r.row : r.row, from_c ? own_r.xi : r.xi, at_i ? pi : p,
                at_i ? ni : n, at_i ? si : shaded, at_i ? ri : receiver, at_i ? hi : own_heroes);
            if (s == 0)
            {
                c_own = target;
                continue;
            }
            if (e == 0)
                there = target;
            else if (e == 1)
                own = target;
            else
            {
                // (the pair done: c's share of it, and its neighbour's sample streamed)
                float here = target;
                float lambda = m_total > 0.0 ? (r.m + m_share) / m_total : 0.0;
                float whole = r.m * own + m_share * here;
                float w = (whole > 0.0 && here > 0.0 ? lambda * r.m * own / whole : 0.0) * here * r.w;
                if (w > 0.0)
                {
                    w_sum += w;
                    if (random(h) * w_sum < w)
                    {
                        chosen = i;
                        chosen_target = here;
                        chosen_r = r;
                    }
                }
            }
        }
        if (e == 2 && c_own > 0.0)
        {
            float lambda = m_total > 0.0 ? (r.m + m_share) / m_total : 0.0;
            float whole = r.m * there + m_share * c_own;
            m_c += whole > 0.0 ? lambda * m_share * c_own / whole : 0.0;
        }
    }
    {
        float w = (pairs > 0 ? m_c : 1.0) * c_own * own_r.w;
        if (w > 0.0)
        {
            w_sum += w;
            if (random(h) * w_sum < w)
            {
                chosen = 0;
                chosen_target = c_own;
                chosen_r = own_r;
            }
        }
    }
    if (chosen < 0)
        return vec3(0.0);
    vec3 f = di_light(chosen_r.row, p, n, shaded, chosen_r.xi, receiver);
#ifdef LT_DI_SHADE
    return chosen > 0 && (pass.control.w & VISIBILITY) != 0 ? di_wave_defer(f * (w_sum / chosen_target)) :
        f * (w_sum / chosen_target);
#else
    vec3 seen = chosen > 0 && (pass.control.w & VISIBILITY) != 0 ? di_through() : vec3(1.0);
    return f * seen * (w_sum / chosen_target);
#endif
}

// ---------- the lights at a hit (lt/indirect.glsl's: a bounce's or a reflection's; ~/dev/rt2-unified-design.md
// section 2A, "hit points use the same sampler with RIS only")

// whether the unified light is the pass's (HALO_LT_DI=old: not, the old samplers at the hits as at the pixels). The
// indirect light's parts (lt/indirect.glsl's LT_PART_*) know it when they are built: theirs is the unified light,
// their LT_HIT_OLD kernels the old samplers' (xgpu_vulkan_lt_indirect.c's indirect_kernel draws those with
// HALO_LT_DI=old). A uniform read here made NVIDIA's compiler version the parts on it, a whole copy of their body
// for each value (~/dev/rt2-nsight-findings.md, "the compiler cliff")
#if defined(LT_INDIRECT) && (defined(LT_PART_GRID) || defined(LT_PART_BOUNCE) || defined(LT_PART_SPECULAR) || \
    defined(LT_PART_CACHE))
#ifdef LT_HIT_OLD
#define DI_HIT_KNOWN false
#else
#define DI_HIT_KNOWN true
#endif
#endif
bool di_hit_on()
{
#ifdef DI_HIT_KNOWN
    return DI_HIT_KNOWN;
#else
    return (pass.di.x & DI_ON) != 0;
#endif
}

// the unified list's light at a hit p (n its geometric normal, toward the ray; shaded its material's bump-mapped
// one), receiver the hit's instance (0 the structure): the same list, grid and candidates a pixel there would draw, each kind of light its
// own RIS of DI_CANDIDATES (no reuse: a hit is no pixel, it has no history or neighbours), its pick's one shadow ray;
// and the hit's 2 strongest dynamic lights (its heroes, which the dynamic lights' RIS leaves out) a point each, with
// its ray; none from a light whose body holds the hit (di_within_body). A punctual light's over the hit's footprint
// (wide, Hit.wide: di_footprint), its RIS's target as a pixel's (any target leaves the estimate unbiased for the light
// it weighs). Otherwise unbiased: its expectation the light a pixel at p gets from the list, over the footprint. The suns are not in the list (the
// pixels' sun_real; a hit's, lt/indirect.glsl's suns_at). 0 where the unified light is off (di_hit_on).
// Each pick a term of the hit's one shadow ray (lt/e1.frag's one_add, between the caller's one_begin and one_end:
// lt/indirect.glsl's hit_layers), in the radiance cache's layers (lt/indirect_cache.glsl): the level's light sources
// (the list's kind 0) the static light's, layer 0; the dynamic lights, the flashlight and the objects' lamps (kind 1
// and the heroes) the dynamic's, layer 1
void di_hit_layers(vec3 p, vec3 n, vec3 shaded, int receiver, float wide, inout uint h)
{
    di_hit_wide = wide;
    if (!di_hit_on())
        return;
    // (di_ris's dynamic kind finds the hit's heroes, di_dynamic_read; none where it has no dynamic light to read)
    di_heroes = ivec2(-1);
    // (each kind's RIS pick (k 0, 1), then the 2 heroes' points (k 2, 3), in that order: each one's light at the hit
    // through the one di_light here, as di_ris's candidates through its one)
    ivec4 heroes = ivec4(-1, 0, -1, 0);
    for (int k = 0; k < 4; k++)
    {
        // (the kinds the caller asks for, hit_kinds: the static RIS k 0; the dynamic RIS and its heroes k 1-3)
        if ((hit_kinds & (k == 0 ? HIT_STATIC : HIT_DYNAMIC)) == 0)
            continue;
        int row;
        vec2 xi;
        float w = 0.0, density = 0.0;
        if (k < 2)
        {
            float target;
            DiReservoir r = di_ris(p, n, shaded, receiver, k, h, target);
            // (a pick whose body holds the hit: the emitter itself, di_within_body)
            if (r.row < 0 || !(r.w > 0.0) || di_within_body(r.row, p))
                continue;
            row = r.row;
            xi = r.xi;
            w = r.w;
        }
        else
        {
            if (k == 2)
                heroes = di_hero_rows(di_heroes);
            int first = heroes[2 * (k - 2)], count = heroes[2 * (k - 2) + 1];
            xi = vec2(random(h), random(h));
            row = di_hero_draw(first, count, xi, random(h), p, true, density);
            if (row < 0)
                continue;
        }
        // (a punctual light over the hit's footprint, di_footprint; a hero's as di_hero_shade has it)
        vec3 f = di_light(row, p, n, shaded, xi, receiver);
        if (k >= 2 && dot(f, f) <= 0.0)
            continue;
        f *= di_footprint(row, p, n, wide);
        if (k < 2 && !(dot(f, f) > 0.0))
            continue;
        // (a term of the hit's one shadow ray)
#ifdef LT_PART_STORE
        // (the light store's samples: the level's light sources' term marked, its direct layer's, lt/e1.frag's one_tag)
        one_tag = k == 0 ? 1 : 0;
#endif
        one_add(k >= 2 ? f / density : f * w, di_ray_origin, di_ray_d, di_ray_t, di_ray_receiver, di_ray_owner,
            di_ray_carrier, di_ray_mask, k == 0 ? 0 : 1, random(h));
#ifdef LT_PART_STORE
        one_tag = 0;
#endif
    }
}

#ifdef STORE_DIRECT
// the light store's direct layer at a structure pixel (words.w 0: the pre-pass's receiver of the structure), its
// shaded normal shaded, into e; false where the store holds none of it. Its triangle and barycentrics from one ray
// along the eye's ray over the segment about the pixel's distance (lt/indirect.glsl's reflection_strength's segment,
// its tolerance either side), the structure alone (RT_MASK_STRUCTURE), its front (the side the store's texels are of:
// the interpolated normal toward the eye, as lt/indirect.glsl's trace has it); the normal the layer's facing is taken
// at the triangle's interpolated normal there, the one its texels were lit for
bool di_store_pixel(ivec2 pixel, uvec4 words, vec3 shaded, out vec3 e)
{
    e = vec3(0.0);
    uint store_mesh = table.words[STORE_HEADER + 1u];
    if (words.w != 0u || table.words[STORE_HEADER] == 0u || store_mesh == 0u)
        return false;
    vec3 eye = pass.camera[0].xyz, d = pixel_ray(pixel, words.w);
    float distance = uintBitsToFloat(words.z), tolerance = 0.02 * distance + 0.02;
    float start = max(distance - tolerance, 0.0);
    rayQueryEXT q;
    RAY_WALK(q, rayQueryInitializeEXT(q, scene, 0u, RT_MASK_STRUCTURE, eye + d * start, 0.0, d,
        distance + tolerance - start))
        if (alpha_passes(q, d, vec2(pixel_angle() * start, pixel_angle())))
            rayQueryConfirmIntersectionEXT(q);
    if (rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT)
        return false;
    uint mesh = uint(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(q, true)) & (HIT_MESHES - 1u);
    if (mesh != store_mesh)
        return false;
    uint record = mesh << 2, attributes = table.words[record + 1u];
    uint primitive = uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, true)) +
        (rayQueryGetIntersectionGeometryIndexEXT(q, true) == 1 ? table.words[record + 3u] : 0u);
    vec2 b = rayQueryGetIntersectionBarycentricsEXT(q, true);
    vec3 w = vec3(1.0 - b.x - b.y, b.x, b.y), normal = vec3(0.0);
    for (int corner = 0; corner < 3; corner++)
        normal += w[corner] * unfold(unpackSnorm2x16(table.words[attributes +
            table.words[table.words[record] + primitive * 3u + uint(corner)] * 6u + 2u]));
    // (the structure's instance is at the world's own place, xgpu_vulkan_rt.c's rt_store_structure: its normals the
    // world's)
    if (!(dot(normal, d) < 0.0))
        return false;
    return store_direct(primitive, b, normalize(normal), shaded, e);
}

#ifdef LT_DI_LEVEL
// the difference term (~/dev/rt2-live-bake-design.md section 3, milestone 3): the level's light sources' light that the
// objects block at a structure pixel the store lights. The store's direct layer is that light through the still world
// alone (its shadow rays' mask RT_MASK_STRUCTURE, lt/store_bake.glsl), E_s = integral of f T_s; the pixel's is through
// everything, integral of f T_s T_o (T a segment's transmittance: through_from's, the product over the surfaces it
// passes, so the still world's and the objects' multiply), so it is E_s less D = integral of f T_s (1 - T_o). One
// sample of D: a light of the level's drawn as one of di_ris's candidates is (the light tree's leaves by their share
// of the two techniques' power, tree_candidates's, else the cell's groups), f over its chance (unbiased for the
// unshadowed integral, so f T_s (1 - T_o) over it is for D), its ray through the objects alone (di_light's mask less
// the still world's); only where they take light away (T_o < 1, the pixels in an object's shadow) a second through the
// still world alone. Exact in expectation, whatever the store's error. One candidate, not di_ris's RIS: D is 0 but
// where objects block, so the pixels pay one draw and one ray, the RIS's candidates (1.1 ms of b30's frame) none
vec3 di_store_blocked(ivec2 pixel, vec3 p, vec3 n, vec3 shaded, int receiver)
{
    uint h = seed(pixel, 11u);
    float tree = tree_power() / (TREE_PI * TREE_PI), groups = pass.di_power.x;
    float share = tree > 0.0 ? (groups > 0.0 ? tree / (tree + groups) : 1.0) : 0.0;
    float chance;
    int row;
    vec2 xi;
    if (random(h) < share)
    {
        int leaf = tree_pick(hash_next(h), chance);
        xi = vec2(random(h), random(h));
        if (leaf < 0)
            return vec3(0.0);
        chance *= tree_leaf_draw(uint(leaf), p, xi) * share;
        row = DI_TREE_ROW + leaf;
    }
    else
    {
        if (!(groups > 0.0))
            return vec3(0.0);
        di_cell_read(p + n * 0.02);
        float u = random(h), v = random(h);
        xi = vec2(random(h), random(h));
        int group = di_group_pick(u);
        if (group < 0)
            return vec3(0.0);
        chance = di_group_chance(group) * (1.0 - share);
        row = di_candidate_draw(group, chance, v, xi, p);
        if (row < 0)
            return vec3(0.0);
    }
    if (!(chance > 0.0))
        return vec3(0.0);
    vec3 blocked = di_light(row, p, n, shaded, xi, receiver) / chance;
    if (di_ray_t <= 0.0 || all(equal(blocked, vec3(0.0))))
        return vec3(0.0);
    // (the two walks through one call: one copy of its code for the shader compiler)
    for (int k = 0; k < 2; k++)
    {
        vec3 through = through_from(di_ray_origin, di_ray_d, di_ray_t, di_ray_receiver, di_ray_owner, di_ray_carrier,
            di_ray_mask & (k == 0 ? ~RT_MASK_STRUCTURE : RT_MASK_STRUCTURE));
        if (k == 0 && all(equal(through, vec3(1.0))))
            return vec3(0.0);
        blocked *= k == 0 ? 1.0 - through : through;
    }
    return blocked;
}
#endif
#endif

// (LT_INDIRECT: lt/indirect.glsl's kernel, which has its own main, takes the list's functions alone)
#ifndef LT_INDIRECT
// the light at the pixel after its reservoirs' picks (lit): the suns', the sky's (their rays the pixel's alone), then
// the count's mean with its history (result) and the guide (this frame's sample). The main draw's tail; the rays'
// kernel's (LT_DI_TRACE), after its records' rays
void di_finish(ivec2 pixel, vec3 p, vec3 n, vec3 shaded, uvec4 words, int receiver, vec3 lit)
{
    ivec2 q;
    // (the suns: their own estimator, not the reservoirs'. A sun is one known light that dominates where it
    // reaches: every pixel takes every sun, its seen share over stratified rays of its cone (sun_real: 2 a frame for
    // a narrow sun, 8 for a wide fill, SUN_FIRST where the pixel has no history), so open ground has no noise at
    // all. As one candidate among the level's light sources' it lit a pixel by one of the sun, the fill or a
    // lamp, through one ray of a 50 degree fill, and the temporal reuse held that ray's direction for up to
    // DI_M_CAP frames: grain on b30's sand, and a pixel come out of a moving shadow kept dark by its unseen history's
    // count until it caught up)
    if (pass.lights.y > 0)
    {
        bool fresh = (pass.control.w & (RESET | GRADIENT)) == RESET || !reproject(p, n, words.w, q);
        if ((pass.lights.z & LIGHTS_REAL) != 0)
            lit += sun_real(p, n, shaded, pixel, fresh ? SUN_FIRST : 1);
        // (a level the lightmap lights: the suns' lightmap share less what a dynamic object blocks)
        else if (receiver == 0)
            lit += sun_cmax(n) - sun_share(p, n, pixel, fresh ? SUN_FIRST : 1);
    }
    // (lit live: the visible sky's direct light, the sky map's, one sample a frame (a ray a sun's, above),
    // SUN_FIRST where the pixel has no history: lt/e1.frag's sky_direct)
    if ((pass.lights.z & LIGHTS_REAL) != 0)
    {
        bool fresh = (pass.control.w & (RESET | GRADIENT)) == RESET || !reproject(p, n, words.w, q);
        lit += sky_direct(p, n, shaded, pixel, fresh ? SUN_FIRST : 1);
    }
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

#ifdef LT_DI_TRACE
// the rays' kernel (lt/e1.frag's LT_DI_WAVE; the shading kernel's records, di_wave_defer): at a pixel with a surface,
// the picks' light without a ray, each record's light through its ray (its origin the one kernel's, ray_origin at the
// pixel; its owner, carrier, receiver and mask di_light's: MASK_SHADOW, every di_light's), then di_finish
void main()
{
    ivec2 pixel = wave_origin.origin + ivec2(gl_LaunchIDEXT.xy);
    uvec4 words = texelFetch(inputs, pixel, 0);
    result = vec4(0.0);
    guide_direct = vec4(0.0);
    if ((words.y & INPUT_PRESENT) != 0u)
    {
        vec3 n = unfold(unpackSnorm2x16(words.x));
        vec3 shaded = unfold(unpackSnorm2x16(texelFetch(guides, pixel, 0).x));
        if (dot(shaded, shaded) < 0.5 || dot(shaded, n) < 0.0)
            shaded = n;
        vec3 p = pixel_point(pixel, words);
        int receiver = int(words.w);
        // (the pixel's as the shading kernel had them: the weapon's from the eye, the receiver's own point)
        from_eye = first_person(words.w);
        weapon_here(p, n);
        receiver_here(p);
        uvec4 head = texelFetch(wave_records, di_wave_at(pixel, 0), 0);
        vec3 lit = uintBitsToFloat(head.xyz), origin = ray_origin(p, n);
        int count = min(int(head.w), DI_WAVE_RECORDS);
        for (int k = 0; k < count; k++)
        {
            uvec4 ray = texelFetch(wave_records, di_wave_at(pixel, 1 + 2 * k), 0);
            uvec4 light = texelFetch(wave_records, di_wave_at(pixel, 2 + 2 * k), 0);
            vec3 v = uintBitsToFloat(ray.xyz);
            float t = length(v);
            lit += uintBitsToFloat(light.xyz) * through_from(origin, v / t, t,
                (ray.w & DI_WAVE_RECEIVER_NONE) != 0u ? -1 : receiver, light.w & DI_WAVE_NONE, ray.w & DI_WAVE_NONE,
                MASK_SHADOW);
        }
        di_finish(pixel, p, n, shaded, words, receiver, lit);
    }
    imageStore(wave_out[0], pixel, result);
    if ((pass.control.w & GUIDES) != 0)
        imageStore(wave_out[1], pixel, guide_direct);
}
#else
#if defined(LT_DI_SHADE) || defined(LT_DI_LAUNCH)
// (the shading kernel's and the launched reservoirs': main below calls it at its launch's pixel)
void di_main(ivec2 pixel)
{
#else
void main()
{
    ivec2 pixel = ivec2(gl_FragCoord.xy);
#endif
    // (the reservoirs' draws (RESERVOIR) a kernel of their own, e1_di_reservoir.frag (LT_DI_RESERVOIR), the level's
    // light sources' (the left part) one more, e1_di_reservoir_level.frag (LT_DI_LEVEL: its kind a constant, so the
    // dynamic lights' arrays and walk are not its registers and local memory: 128 registers and 144 bytes, not 168
    // and 368, on a 4090); the main draw without RIS, e1_di.frag (its RIS, di_sample's, the kernel's most registers:
    // 255, else 168), and with it e1_di_ris.frag (LT_DI_RIS), which xgpu_vulkan_lt.c's lt_pass_draw takes for a main
    // draw with neither this frame's reservoirs (DI_REUSE) nor the re-shade's kept ones (DI_KEPT); the rest
    // e1_di.frag (xgpu_vulkan_lt.c's di_reservoir_pass): reservoir a constant in each, so neither holds the other's
    // code (the driver's registers and local memory are a kernel's whole code's most: the reservoirs' draw took the
    // spatial reuse's and the shading's, ~/dev/rt2-speed-architecture.md)
#ifdef LT_DI_RESERVOIR
    const bool reservoir = true;
#else
    const bool reservoir = false;
#ifndef LT_DI_SHADE
    // (the shading kernel draws the main draw alone, never the grid: its rays not its code)
    if ((pass.control.w & DI_GRID) != 0)
    {
        result = di_grid_texel(pixel);
        return;
    }
#endif
#endif
    if ((pass.control.w & GRADIENT) != 0)
        pixel = lt_gradient_pixel_in(pixel, pass.history.y);
    // (the reservoirs' halves: the left the level's light sources', the right the dynamic lights', at the
    // pixel a window's width to the left)
#ifdef LT_DI_LEVEL
    int half_width = textureSize(inputs, 0).x;
    const int kind = 0;
#else
    int half_width = textureSize(inputs, 0).x, kind = 0;
    if (reservoir && pixel.x >= half_width)
    {
        kind = pixel.x >= 2 * half_width ? 2 : 1;
        pixel.x -= kind * half_width;
    }
#endif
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
    // (the pixel's own receiver point: its rays start off it by its float error alone)
    if (present && (pass.control.w & DI_GRID) == 0)
        receiver_here(p);
    // (the temporal reuse: at every pixel but in the denoiser's re-shade. A gradient pixel's reservoir keeps its
    // history too: the RIS alone that the gradient compares is drawn again by the main draw there, from the same
    // seed. Drawn RIS alone into the reservoir, it restarted the chain of one pixel in 9 each frame (M 1 there, and
    // its neighbours reusing it): a pixel's history about 9 frames, not DI_M_CAP, and one pixel a 3x3 block at
    // 8 candidates each frame, lit or dark: the specks on lamp-lit ground, worse at 4K's half-resolution lighting)
    bool reuse = (pass.control.w & GRADIENT) == 0;
    if (reservoir)
    {
        // (the third part: the pixel's heroes, kept for its neighbours' spatial merge and the next frame's temporal
        // one, each domain's target the light less its own heroes')
        if (kind == 2)
        {
            di_heroes = ivec2(-1);
            if (present && pass.di_power.y > 0.0 && pass.di_counts.w > pass.di_counts.z)
                di_dynamic_read(p, n, shaded);
            result = vec4(di_hero_rows(di_heroes));
            return;
        }
        // (the pixel's reservoir of its kind: di_sample's, in the loop below)
        if (!present)
        {
            result = vec4(-1.0, 0.0, 0.0, 0.0);
            return;
        }
#if defined(STORE_DIRECT) && defined(LT_DI_LEVEL)
        // (the light store's direct layer where it holds the pixel, marked: di_store_pixel)
        vec3 stored;
        if (di_store_pixel(pixel, words, shaded, stored))
        {
            // (less what the objects block of it: di_store_blocked)
            result = vec4(DI_STORE_MARK, stored - di_store_blocked(pixel, p, n, shaded, receiver));
            return;
        }
#endif
    }
    else
    {
        result = vec4(0.0);
        guides_write(pixel, words, present);
        if (!present)
            return;
    }
    vec3 lit = vec3(0.0);
    // (each kind's reservoir drawn this frame, its sample's visibility found there (traced for a fresh pick,
    // validated for the history's: W 0 where unseen), merged with DI_NEIGHBOURS neighbours' on a like surface. At
    // the denoiser's gradient pixels the reservoir's own sample alone, which the re-shade (DI_KEPT) shades again
    // from the frame before's reservoirs with this frame's visibility: the same sample on both sides of the gradient.
    // Without reservoirs (reuse off), RIS alone, the same on both sides too. One sample a kind: a pick of a lamp's
    // colour is never a pick taken from the level's light, kept for frames by the reuse (one sample for both
    // swapped a pixel's colour between them for as long as its history kept it))
    bool reshade = (pass.control.w & GRADIENT) != 0;
    bool reused = (pass.di.x & DI_REUSE) != 0 && !reshade, kept = reshade && (pass.di.x & DI_KEPT) != 0;
    bool spatial = !reservoir && reused && !lt_gradient_pixel(pixel, pass.history.y);
    bool own = !reservoir && (reused || kept);
    // (the reservoirs' draw: its one kind, written; the main draw: both kinds, shaded. Each kind's pick through one
    // di_sample, one di_light and the heroes' one call: one copy each for the shader compiler, ~/dev/rt2-compile-fix.md)
    for (int k = reservoir ? kind : 0; k < (reservoir ? kind + 1 : 2); k++)
    {
        vec3 picked = vec3(0.0);
#ifdef STORE_DIRECT
        // (the light store's light at a structure pixel, its level reservoir marked (di_store_pixel): as it is)
        if (k == 0 && !reservoir && (spatial || own))
        {
            vec4 level = texelFetch(reservoirs, pixel, 0);
            if (level.x <= DI_STORE_MARK)
            {
                lit += level.yzw;
                continue;
            }
        }
#endif
        if (spatial)
            picked = di_spatial(pixel, p, n, shaded, receiver, uintBitsToFloat(words.z), k, half_width);
        else
        {
            // (the pixel's own reservoir where it was drawn already (reuse, or the re-shade's kept one); else RIS
            // alone (and in the reservoirs' draw, the temporal reuse), drawn here)
#if defined(LT_DI_RESERVOIR) || defined(LT_DI_RIS)
            DiReservoir r = own ? di_read(texelFetch(reservoirs, pixel + ivec2(k * half_width, 0), 0)) :
                di_sample(pixel, p, n, shaded, receiver, words.w, reservoir && reuse, k);
#else
            // (own here: a draw that is not is e1_di_ris.frag's)
            DiReservoir r = di_read(texelFetch(reservoirs, pixel + ivec2(k * half_width, 0), 0));
#endif
            if (reservoir)
            {
                result = di_write(r);
                return;
            }
            if (r.row >= 0 && r.w > 0.0)
            {
                vec3 f = di_light(r.row, p, n, shaded, r.xi, receiver);
#ifdef LT_DI_SHADE
                picked = own && kept && (pass.control.w & VISIBILITY) != 0 ? di_wave_defer(f * r.w) : f * r.w;
#else
                picked = own ? f * r.w * (kept && (pass.control.w & VISIBILITY) != 0 ? di_through() : vec3(1.0)) :
                    f * r.w;
#endif
            }
        }
        if (k == 0)
        {
            lit += picked;
            continue;
        }
        // (the dynamic lights' heroes, each its own point and ray every frame: the pixel's kept ones (the frame
        // before's in the re-shade), added before the reservoir's pick; else the ones its RIS just found, after it)
        vec3 heroes = di_heroes_light(pixel, p, n, shaded, receiver, own ? di_heroes_at(pixel) : di_hero_rows(di_heroes));
        if (own)
        {
            lit += heroes;
            lit += picked;
        }
        else
        {
            lit += picked;
            lit += heroes;
        }
    }
#ifdef LT_DI_SHADE
    // (the picks' light without a ray and the records' count: the rays' kernel's)
    imageStore(wave_records_out, di_wave_at(di_wave_pixel, 0), uvec4(floatBitsToUint(lit), uint(di_wave_count)));
#else
    di_finish(pixel, p, n, shaded, words, receiver, lit);
#endif
}
#ifdef LT_DI_SHADE
// the shading kernel (lt/e1.frag's LT_DI_WAVE): main's at its launch's pixel, its records written there
// (di_wave_defer), the material guides' outputs (zeros: guides_write's, its materials the material pass's)
void main()
{
    ivec2 pixel = wave_origin.origin + ivec2(gl_LaunchIDEXT.xy);
    di_wave_pixel = pixel;
    guide_diffuse_albedo = guide_specular_albedo = guide_emission = vec4(0.0);
    di_main(pixel);
    if ((pass.control.w & GUIDES) != 0)
    {
        imageStore(wave_out[0], pixel, guide_diffuse_albedo);
        imageStore(wave_out[1], pixel, guide_specular_albedo);
        imageStore(wave_out[2], pixel, guide_emission);
    }
}
#endif
#ifdef LT_DI_LAUNCH
// LT_DI_LAUNCH (with LT_DI_RESERVOIR: tools/vulkan_lt_shaders.py's e1_di_reservoir*.rgen): the reservoirs' draw as a
// ray-tracing pipeline's raygen kernel (xgpu_vulkan_lt.c's lt_reservoir_draw), a launch's thread a texel of the
// draw's: the same main, its reservoir stored where the draw's target is (set 5's first output). The same code runs
// faster launched than drawn on a 4090 (~/dev/rt2-nsight-findings.md, "the compiler cliff")
void main()
{
    ivec2 pixel = wave_origin.origin + ivec2(gl_LaunchIDEXT.xy);
    result = vec4(0.0);
    di_main(pixel);
    imageStore(wave_out[0], pixel, result);
}
#endif
#endif
#endif
