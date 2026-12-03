// LT indirect and reflections (~/dev/rt2-realtime-design.md sections 1.3 and 1.4): lt/e1.frag built again with
// LT_INDIRECT (tools/vulkan_lt_shaders.py's lt_indirect_spirv), its lights' functions shared, its direct light's main
// left out; drawn by xgpu_vulkan_lt_indirect.c. Every mode is a triangle over its target; control.w says which:
//
// BOUNCE (half resolution, a texel a 2x2 block): one cosine ray (the guides' bump-mapped normal) from the block's
//   pixel of this frame's phase (another of the block where that one has no surface); at its hit, its material's
//   albedo (linear: the material table's, lt/material.glsl, at the ray cone's footprint) times the hit's direct
//   light (hit_direct: every kind of light, one sample each, at its bump-mapped normal) plus its indirect light
//   (hit_path: the radiance cache's there, by its coverage, else the path's next bounce). Out: rgb the
//   irradiance's sample (a cosine sample's estimator: albedo x the hit's irradiance), a 1 + the block's light-id hash (block_hash: its four
//   pixels' lights, whichever it traced) + 1024 x the block's pixel.
// BOUNCE | RESTIR and COMBINE | RESTIR (the raw mode's, DLSS Ray Reconstruction's): ReSTIR GI at every pixel in place
//   of the blocks and their upsampling (its section below).
// SPECULAR_RAY (full resolution, the guides' specular mask's pixels): one GGX ray (Heitz's visible normals; the
//   guides' roughness, else its shader's data's at the hit; SAMPLED, the raw mode's (DLSS Ray Reconstruction's):
//   at every roughness, weighed G2 / G1); its hit lit live, as the primary view lights a pixel
//   (reflection_radiance: its material's emission plus its albedo times its direct light and the cache's), faded
//   to nothing at the reach. Out: rgb the radiance (linear), a the hit's distance (0 a miss, -1 no specular).
// COMBINE: the bounce's blocks about each pixel on its surface, weighted (the half resolution's upsampling), added
//   to the direct light's 1-spp sample (the denoiser's input: one diffuse signal) or, ACCUMULATE, counted in their
//   own history (E2, accumulate). SUM: the direct mean and the indirect's.
// SPEC_HISTORY: the specular's count-based history (the hits' share, COVERAGE, or the radiance), reprojected.
// The radiance cache (lt/indirect_cache.glsl, its design there): CACHE_UPDATE (a texel a path, CACHE_PATHS of them:
//   one pixel of a stratum of the view, a path of two vertices, each sample added into its entries); CACHE_RESOLVE
//   (a texel a bucket: the frame's samples merged into the entries' layers, room made where a bucket overflowed);
//   CACHE_CLEAR (a texel a bucket: everything let go of, the cache started again).
// SPEC_FINAL: the light the surfaces read's right half (xgpu_spirv.c's lt_reflection_texel): the specular
//   radiance and the hits' share.
// GRID (over the light grid's cells: xgpu.h's XGPU_LT_GRID_*, a texel a cell, the slices one above the other): the
//   light at a point of the cell (jittered in it each frame) as the irradiance E(n) of one face of a plane there, n
//   spread evenly over the sphere frame by frame: its direct light (hit_direct: the unified list, the suns, sampled
//   once) and the indirect light on n's face or -n's (in turn, frame by frame): the radiance cache's at the point
//   where the cache holds the point's cell, else one cosine ray ending at its hit's light from the cache (hit_path;
//   the dome where it leaves the scene; never the lightmap). Where the cache holds the cell, its open-air entries
//   hold the static lights' direct light too, and the cell samples only the dynamic lights and the narrow suns
//   (grid_main). E's moments over n are what the cell keeps: e0 = mean E
//   (a particle's light, a medium's in-scattering), e1 = 3 mean(lum(E) n) (E(n) ~ e0 + e1 . n, its first-order fit),
//   one sample of each a frame (a cell whose light cannot change and whose history is full: in its turn only, once in
//   the history's frames, its history kept as it is between: the rotation, grid_main). Counted like the bounce's
//   history (1/n up to indirect[3].w frames) where the cell's point was in the grid the frame before (the previous
//   camera's cell). A point behind the surface the pre-pass drew at its pixel is moved onto it (in front, by the
//   ray's lift): what is drawn there lies on that surface or before it, never inside the wall. A cell wholly behind
//   the farthest surface the pre-pass drew over its part of the window and its neighbours' (a pixel at each of the
//   3x3 cells' middles: the cells a seen point's trilinear read can take), past the slice that holds it, is never lit: nothing drawn there is seen (the depth test hides it), and fog's in-scattering ends at
//   the surface; it holds no light and no count. Every level with the pass on, the whole view (its slices from the
//   near clip to the far one). Out: rgb e0 and a the luminance of its share from the lights and the dome alone (no bounce:
//   the fog's, grid_fog; 0 where not lit); the second output e1 and the count.
// GRID_COPY: the grid the surfaces and the next frame read (an RGBA32F image four times the cells' width): the first
//   quarter GRID's first output's e0 and a 1 (a grid's cell: the stand-in's 0), the second its second (reservoirs),
//   the third the fog's in-scattered light to each cell's middle (grid_fog, lt/fog.glsl), the fourth the first
//   output's a (the lights' and dome's share, the next frame's history of it) and in its g, b, a the fog screen's
//   in-scattered light to the cell's middle by its noise (grid_fog_screen), and a last row of the view: texels 2-4 the fog's (pass.indirect
//   [0..2]), texel 5 its colour's reference light (pass.fog_sky, lt/fog.glsl's fog_step_scatter), texel 6 the fog
//   screen's depth ramp (pass.fog_screen, lt/fog.glsl's fog_screen_ramp), texel 0 the
//   output's window corners (indirect[3]: its pixels, which the surfaces' gl_FragCoord counts, where the pass lights
//   at a reduced resolution too), texel 1 its near and far clip.
// TREE: the light tree's build and refit (lt/light_tree.glsl), a texel an item.

// (the kernels whose hits the light store lights: lt/store.glsl, trace's tag; the bounce's, the reflections' and the
// grid's only as their STORE_READ kernels, drawn where the store is on, so with it off they are as before it)
#if defined(STORE_READ) || defined(LT_PART_STORE) || defined(STORE_PATHS)
#define STORE_TAG
#endif
// (the bounce reading the light store (STORE_READ's): the structure's pixels' bounce from its gather layer,
// store_bounce; the combine that reads what it writes, STORE_COMBINE's kernel)
#if defined(STORE_READ) && defined(LT_PART_BOUNCE)
#define STORE_BOUNCE
#endif

#include "indirect_cache.glsl"

#define BOUNCE 4096
#define SPECULAR_RAY 8192
#define COMBINE 16384
#define SUM 32768
#define SPEC_HISTORY 65536
#define CACHE_RESOLVE 131072
#define SPEC_FINAL 262144
#define ACCUMULATE 524288
#define INDIRECT_ONLY 1048576
#define COVERAGE 2097152
#define CACHE_ON 4194304
// (with SPECULAR_RAY, checking: the lights' shine alone, no ray (HALO_LT_SHINE_VIEW=1))
#define SHINE_ONLY 16777216
// (with SPECULAR_RAY: the glass layer's mirror rays in place of the guides' lobes: specular_main's GLASS)
#define GLASS 256
// (with SPECULAR_RAY: every lobe sampled, one ray a pixel, at every roughness (the raw mode's, DLSS Ray
// Reconstruction's: no history of ours); without it our denoiser's shortcuts, MIRROR_ROUGHNESS and ROUGH_TRACED)
#define SAMPLED 1024
// (with BOUNCE: its history too, the second output)
#define BOUNCE_HISTORY 8388608
// (with SPECULAR_RAY or CACHE_UPDATE: the material pass's diffuse and specular albedos at the lighting's pixels bound
// at history_image and reservoirs (xgpu_vulkan_lt_indirect.c's INDIRECT_MATERIALS): drawn_material)
#define MATERIALS 2048
// the radiance cache's update paths and its clearing (lt/indirect_cache.glsl)
#define CACHE_UPDATE 33554432
#define CACHE_CLEAR 536870912
// (the workbench's checkpoint: the cache copied into the buffer's kept half; with RESET, back from it)
#define CACHE_KEEP 1073741824
#define GRID 67108864
#define GRID_COPY 134217728
// the light tree's draws (lt/light_tree.glsl: indirect[3].x says which). Bit 6, free in control.w beside lt/e1.frag's
// flags (its GUIDES, bit 28, a bounce's and a reflection's draws carry: TREE was bit 28 too, and those draws ran
// tree_main; tools/test_rt2_cache_layout.py checks the kernel's flags apart)
#define TREE 64
// (xgpu.h's XGPU_LT_GRID_*)
#define GRID_WIDTH 160
#define GRID_HEIGHT 90
// (xgpu_vulkan_lt_indirect.c's grid layout: the fog's three texels in the view row)
#define GRID_FOG_TEXEL 2
#define GRID_DEPTH 64

#include "fog.glsl"

// the shader types (shaders.c's; xgpu_spirv.c's RT_REFLECTION_KIND_*)
#define KIND_ENVIRONMENT 3u
#define KIND_MODEL 4u
#define MASK_REFLECTIONS 0x1Bu
// the rays' reach (world units), the reflections' fade from 80% of it (display.rt_reflections')
#define BOUNCE_REACH 32.0
#define SPECULAR_REACH 25.0
#define SPECULAR_FADE 0.8
// the approximate hit reading's texture level (hit_material_approximate's, reflection_strength's for a model: the M2
// handoff's)
#define ALBEDO_LEVEL 2.0
// the record's flags (xgpu_stream.h's XGPU_WORLD_RT_MATERIAL_MASK_*)
#define MASK_BUMP 0x100u
#define MASK_MULTIPURPOSE 0x200u
// the bounce's rays where its history starts again
#define BOUNCE_FIRST 4
// lit live (real_sky): the bounce's rays a frame, and where its history starts again
#define BOUNCE_LIVE 4
#define BOUNCE_LIVE_FIRST 32
// our denoiser's sampler shortcuts (not SAMPLED's: Ray Reconstruction takes every lobe as sampled): the roughness up
// to which a reflection is its mirror ray alone
#define MIRROR_ROUGHNESS 0.1
// ... and past which no ray is traced: the cube map (Halo's own soft environment) stands for the scene's
// reflection, the lights' shine on top (direct_specular)
#define ROUGH_TRACED 0.5
// the suns whose shine a reflection takes (narrower than this, radians: b30's 0.2 degree sun, not its 50 degree fill,
// whose light the rays' misses already show as the sky)
#define SUN_SPEC_WIDEST 0.2


// a ray's hit (trace): where, its geometric normal n and its material's shaded (bump-mapped) normal, both toward the
// ray; its albedo (linear), the light its material gives of itself (emission: the structure's, lt/material.glsl) and
// a model's self-illumination (glow, the M2 handoff's); wide its ray cone's width there (world units, across the
// ray: the next ray's cone starts at it); through the light the transparent surfaces between the ray's origin and the
// hit (or, none hit, the ray's end) let through (trace: what the hit, or the sky, sends back along the ray is tinted
// so); stored the hit's triangle of the light store's structure (lt/store.glsl) where it met its front, -2 its back, -1
// none of it, bary its barycentrics there
struct Hit
{
    bool hit, attributes;
    float t, wide;
    vec3 p, n, shaded, albedo, emission, glow, through;
    int owner;
#ifdef STORE_TAG
    int stored;
    vec2 bary;
#endif
};

// a point in the air as a hit (the light grid's cell's point, the cache's open-air point): a plane there facing n, a
// footprint of side wide, nothing of its own (albedo 1: its direct light as it is), no instance
Hit air_hit(vec3 p, vec3 n, float wide)
{
    Hit here;
    here.hit = true;
    here.attributes = true;
    here.t = 0.0;
    here.p = p;
    here.wide = wide;
    here.albedo = vec3(1.0);
    here.emission = here.glow = vec3(0.0);
    here.through = vec3(1.0);
    here.owner = -1;
#ifdef STORE_TAG
    here.stored = -1;
    here.bary = vec2(0.0);
#endif
    here.n = here.shaded = n;
    return here;
}

#include "store.glsl"

void frame_about(vec3 n, out vec3 t, out vec3 b)
{
    float s = n.z >= 0.0 ? 1.0 : -1.0, a = -1.0 / (s + n.z), c = n.x * n.y * a;
    t = vec3(1.0 + s * n.x * n.x * a, s * c, -s * n.x);
    b = vec3(c, s + n.y * n.y * a, -n.y);
}

vec3 cosine_direction(vec3 n, vec2 xi)
{
    vec2 d = concentric(xi);
    vec3 t, b;
    frame_about(n, t, b);
    return normalize(t * d.x + b * d.y + n * sqrt(max(1.0 - dot(d, d), 0.0)));
}

// a GGX normal of the visible ones from v (Heitz 2018), alpha = roughness^2
vec3 ggx_visible_normal(vec3 v, vec3 n, float alpha, vec2 u)
{
    vec3 t, b;
    frame_about(n, t, b);
    vec3 ve = vec3(dot(v, t), dot(v, b), dot(v, n));
    vec3 vh = normalize(vec3(alpha * ve.x, alpha * ve.y, ve.z));
    float lensq = vh.x * vh.x + vh.y * vh.y;
    vec3 t1 = lensq > 0.0 ? vec3(-vh.y, vh.x, 0.0) * inversesqrt(lensq) : vec3(1.0, 0.0, 0.0);
    vec3 t2 = cross(vh, t1);
    float r = sqrt(u.x), phi = 6.2831853 * u.y, a = r * cos(phi), c = r * sin(phi), s = 0.5 * (1.0 + vh.z);
    c = (1.0 - s) * sqrt(max(1.0 - a * a, 0.0)) + s * c;
    vec3 nh = a * t1 + c * t2 + sqrt(max(1.0 - a * a - c * c, 0.0)) * vh;
    vec3 ne = normalize(vec3(alpha * nh.x, alpha * nh.y, max(nh.z, 0.0)));
    return normalize(t * ne.x + b * ne.y + n * ne.z);
}

vec3 hit_texel(uint slot, vec2 st, float level)
{
    return textureLod(hit_textures[nonuniformEXT(min(slot, HIT_TEXTURES - 1u))], st, level).rgb;
}

// the hit table's approximate material at a hit whose shader has no evaluation in the material table yet: today's
// reading, the base map at a fixed level (the detail map's biased multiply for an environment shader), a model's
// self-illumination by its multipurpose map. THE M2 HANDOFF (~/dev/rt2-material-pass.md section 5): the models'
// hits (shader_model) go to material_hit_cone when M2 puts their evaluation in the table, and this goes with them;
// until then it is their one path (and a structure shader of a class not yet evaluated: M6's transparents)
void hit_material_approximate(inout Hit hit, uint at, vec2 st, bool reflection)
{
    uint kind = table.words[at + 1u];
    vec2 scale = kind == KIND_MODEL ? vec2(uintBitsToFloat(table.words[at + 5u]), uintBitsToFloat(table.words[at + 6u])) :
        vec2(1.0);
    float level = reflection ? HIT_LEVEL : ALBEDO_LEVEL;
    vec3 base = hit_texel(table.words[at + 7u], st * scale, level);
    uint detail = table.words[at + 8u];
    if (detail != 0u && kind == KIND_ENVIRONMENT)
        base *= 2.0 * hit_texel(detail, st * uintBitsToFloat(table.words[at + 9u]), level);
    base = clamp(base, 0.0, 1.0);
    hit.albedo = pow(base, vec3(2.2));
    // (a model's self-illumination, lit live: an object's own lamps, the light it gives what it meets; as the model
    // pass draws it, the colour masked by the multipurpose map's green added to the light before the albedo
    // multiplies, so its radiance is albedo x (mask x colour)^2.2 (tools/rt_truth's HaloSelfIllum), by 1: it emits
    // what it shows, the same radiance its lamps give (world_rt.c, lt_light_colour.h's colour as drawn))
    uint glow = table.words[at + 15u];
    if (kind == KIND_MODEL && glow != 0u && (pass.lights.z & LIGHTS_REAL) != 0)
    {
        float mask = hit_texel(table.words[at + 10u], st * scale, level).g;
        hit.glow = hit.albedo * pow(clamp(unpackUnorm4x8(glow).rgb * mask, 0.0, 1.0), vec3(2.2));
    }
}

// the instances a pixel's rays meet (owner its owner word): the world's pixels every one but the first-person
// weapon's, the viewer's own body too (MASK_SHADOW, the direct light's); the weapon's pixels, whose rays start at the
// eye inside that body, not the body (MASK_AO)
uint pixel_mask(uint owner)
{
    return first_person(owner) ? MASK_AO : MASK_SHADOW;
}

// the order a ray-tracing pipeline's threads are put in after their rays' hits (LT_REORDER: the bounce's raygen kernel,
// xgpu_vulkan.c's xgpu_vulkan_trace; VK_NV_ray_tracing_invocation_reorder), before what a hit costs is run: its
// material's evaluation and the cache's lookup there. A ray of a pixel's bounce meets any
// surface of the scene, so the 32 threads of a fragment shader's warp met as many materials and ran each one's code
// in turn; reordered, the threads whose hits share a material run it together. The key: 0 a miss (the sky), 1 a hit
// with no attributes (the approximate reading), else 2 + the hit's material (its triangle's, as hit_surface finds
// it), in TRACE_ORDER_BITS bits. Only the threads' order follows it, never a result: each thread keeps its own values
#define TRACE_ORDER_BITS 16u
uint trace_order(Committed c)
{
    uint record = (c.sbt & (HIT_MESHES - 1u)) << 2;
    if (table.words[record + 1u] == 0u)
        return 1u;
    uint primitive = c.primitive + (c.geometry == 1 ? table.words[record + 3u] : 0u);
    uint material = (table.words[table.words[record + 2u] + (primitive >> 1)] >> ((primitive & 1u) << 4)) & 0xFFFFu;
    return (2u + material) & ((1u << TRACE_ORDER_BITS) - 1u);
}

// the first surface along d (unit) of the instances mask takes (alpha-tested; skip's object left out, -1 none, the
// structure never), its ray cone cone (x its width at origin, y its apex angle: lt/material.glsl's ray cones): where,
// its normals (toward the ray), and its material: the material table's evaluation (lt/material.glsl's
// material_hit_cone: the shader's every map at the cone's footprint, its detail functions, micro detail, material
// colour, animation and bump map; albedo, emission and the bump-mapped normal), else hit_material_approximate (the M2
// handoff). reflection: a reflection's ray (only the approximate reading's level differs). The lightmap is no part of
// a hit: its light is the pass's, at the hit.
// The transparent surfaces the ray passes (the structure's glass and water, never its hit: alpha_passes) tint it:
// through, the product of the light each one short of the hit lets through (lt/e1.frag's candidate_through). A
// candidate is reported once and every one short of the final hit is (the committed hit only nears), so the product
// of those met is exact where none of them lay past that hit; else the ray is traced again to the hit, the opaque
// geometry culled, for those short of it alone.
// The viewer's own body (the third-person model a local player sees from in first person, the instances'
// XGPU_WORLD_AO_INSTANCE_PLAYER, its held weapon with it), by ~/dev/rt2-realtime-design.md section 10's rule: the eye
// never sees it (it sees the first-person weapon and hands, drawn where the body is not), yet it is in the world, so a
// ray from the world's pixels meets it as any object (pixel_mask: its shadow in the bounce and the sky's light, as in
// the direct light's; it shows in a reflection, as a mirror shows the player), and only the weapon's pixels' rays,
// which start at the eye inside it, leave it out (MASK_AO)
Hit trace(vec3 origin, vec3 d, float t_max, int skip, bool reflection, uint mask, vec2 cone)
{
    Hit hit;
    hit.hit = hit.attributes = false;
    hit.t = hit.wide = 0.0;
    hit.p = hit.n = hit.shaded = hit.albedo = hit.emission = hit.glow = vec3(0.0);
    hit.through = vec3(1.0);
    hit.owner = 0;
#ifdef STORE_TAG
    hit.stored = -1;
    hit.bary = vec2(0.0);
#endif
    // (the tinting candidates taken, the first two of them each its distance and light kept: where one lies past the
    // hit found in the end, the product again of those short of it from these, without a second walk; only where more
    // than two were taken is the ray traced again)
    float farthest, t0, t1;
    vec3 through0, through1;
    int taken;
    bool missed = false;
    rayQueryEXT q;
    // (an object's opaque geometry stops the ray in the hardware, as the structure's does: where the nearest hit is
    // the skipped object's, the walk is made again with every triangle a candidate (gl_RayFlagsNoOpaqueEXT: the one
    // scene, no twin of it), the skipped one's passed over as they come (lt/e1.frag's visible_through); a nearest hit
    // not the skipped object's is the walk's with them all candidates, as none of the skipped one's is nearer)
    for (uint walk = 0u; walk < 2u; walk++)
    {
        hit.through = vec3(1.0);
        farthest = -1.0;
        t0 = t1 = 0.0;
        through0 = through1 = vec3(1.0);
        taken = 0;
        // (RAY_WALK: lt/e1.frag's, RADV's own shape on RADV)
        RAY_WALK(q, if (walk == 0u)
            rayQueryInitializeEXT(q, scene, 0u, mask, origin, 0.0, d, t_max);
        else
            rayQueryInitializeEXT(q, scene, gl_RayFlagsNoOpaqueEXT, mask, origin, 0.0, d, t_max))
        {
            int candidate = rayQueryGetIntersectionInstanceCustomIndexEXT(q, false);
            if (skip >= 0 && candidate != 0 && candidate == skip)
                continue;
            // (a candidate past the nearest hit committed so far lies past the hit found in the end, which is no
            // farther: it tints nothing, and its map is not read)
            float past = rayQueryGetIntersectionTypeEXT(q, true) != gl_RayQueryCommittedIntersectionNoneEXT ?
                rayQueryGetIntersectionTEXT(q, true) : uintBitsToFloat(0x7f800000u);
            vec3 through;
            if (candidate_taken(q, d, cone, true, true, past, through))
                rayQueryConfirmIntersectionEXT(q);
            else
            {
                float t = rayQueryGetIntersectionTEXT(q, false);
                if (any(lessThan(through, vec3(1.0))) || any(greaterThan(through, vec3(1.0))))
                {
                    hit.through *= through;
                    farthest = max(farthest, t);
                    if (taken == 0)
                    {
                        t0 = t;
                        through0 = through;
                    }
                    else if (taken == 1)
                    {
                        t1 = t;
                        through1 = through;
                    }
                    taken++;
                }
            }
        }
        if (rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT)
        {
            missed = true;
            break;
        }
        int nearest = rayQueryGetIntersectionInstanceCustomIndexEXT(q, true);
        if (skip < 0 || nearest == 0 || nearest != skip)
            break;
    }
    Committed c;
    uint order = 0u;
    if (!missed)
    {
        hit.hit = true;
        hit.t = rayQueryGetIntersectionTEXT(q, true);
        // (a transparent surface met past the hit, before the hit was found: the product again, of those short of
        // it) (as the walk again to the hit would: those at most as far as it)
        if (farthest > hit.t && taken <= 2)
            hit.through = (t0 <= hit.t ? through0 : vec3(1.0)) * (taken > 1 && t1 <= hit.t ? through1 : vec3(1.0));
        else if (farthest > hit.t)
        {
            hit.through = vec3(1.0);
            rayQueryEXT again;
            RAY_WALK(again, rayQueryInitializeEXT(again, scene, gl_RayFlagsCullOpaqueEXT, mask, origin, 0.0, d, hit.t))
            {
                int candidate = rayQueryGetIntersectionInstanceCustomIndexEXT(again, false);
                vec3 through;
                if (skip < 0 || candidate == 0 || candidate != skip)
                {
                    candidate_taken(again, d, cone, false, true, uintBitsToFloat(0x7f800000u), through);
                    hit.through *= through;
                }
            }
        }
        // (the hit read out of the query: what follows reads it alone, so the queries end here)
        c = hit_committed(q);
        order = trace_order(c);
    }
#ifdef LT_REORDER
    // (the threads put in their hits' order, the misses' too: trace_order)
    reorderThreadNV(order, TRACE_ORDER_BITS);
#endif
    if (missed)
        return hit;
    hit.p = origin + d * hit.t;
    hit.wide = cone.x + cone.y * hit.t;
    hit.owner = c.custom;
    uint mesh = c.sbt & (HIT_MESHES - 1u);
    uint record = mesh << 2, attributes = table.words[record + 1u];
    if (attributes == 0u)
        return hit;
    hit.attributes = true;
    uint primitive = c.primitive + (c.geometry == 1 ? table.words[record + 3u] : 0u);
    uint corners = table.words[record] + primitive * 3u;
    uint material_word = table.words[table.words[record + 2u] + (primitive >> 1)];
    uint at = HIT_MATERIALS + (((material_word >> ((primitive & 1u) << 4)) & 0xFFFFu) << 4);
    vec2 b = c.barycentrics;
    vec3 w = vec3(1.0 - b.x - b.y, b.x, b.y);
    vec2 st = vec2(0.0);
    vec3 normal = vec3(0.0);
    for (int corner = 0; corner < 3; corner++)
    {
        uint first = attributes + table.words[corners + uint(corner)] * 6u;
        st += w[corner] * vec2(uintBitsToFloat(table.words[first]), uintBitsToFloat(table.words[first + 1u]));
        normal += w[corner] * unfold(unpackSnorm2x16(table.words[first + 2u]));
    }
    hit.n = normalize(mat3(c.to_world) * normal);
    float side = dot(hit.n, d) > 0.0 ? -1.0 : 1.0;
    hit.n *= side;
    hit.shaded = hit.n;
    // (the view's axis at the hit, for the reflection strength's Fresnel: the ray's direction)
    Material m = material_hit_cone(c, d, hit.wide, d, pass.owners.y);
    // (the light store's structure: its triangle where the ray met its front, the side its texels are of; in the kernels
    // that read the store alone (STORE_TAG): the cache's update kernel sits at the edge of its register tier, 168,
    // and these few words more put it at 255, 1.4 to 1.75 ms on b30 (~/dev/rt2-nsight-findings.md, the compiler cliff))
#ifdef STORE_TAG
    if (mesh == table.words[STORE_HEADER + 1u] && table.words[STORE_HEADER] != 0u)
    {
        hit.stored = side > 0.0 ? int(primitive) : -2;
        hit.bary = b;
    }
#endif
    if (!m.known)
    {
        hit_material_approximate(hit, at, st, reflection);
        return hit;
    }
    hit.albedo = m.diffuse;
    hit.emission = m.emission;
    // (the bump-mapped normal on the ray's side, as the vertex normal is turned; one that dips below the triangle's
    // plane the plane's, as lt/e1.frag takes a pixel's)
    vec3 shaded = m.normal * side;
    if (dot(shaded, hit.n) > 0.0)
        hit.shaded = shaded;
    return hit;
}

// the flashlight's light at p from its lamp's middle, unshadowed (luminance: the choice's weight), its cos / d^2
// over the receiver's footprint wide (area_geometry: no floor)
float flashlight_estimate(vec3 p, vec3 n, float wide)
{
    vec3 f = pass.forward.xyz, v = p - pass.light.xyz;
    float z = dot(v, f), width = max(pass.color.w, 1.0e-4);
    if (z <= 1.0e-4)
        return 0.0;
    float a = dot(v, pass.left.xyz) / (z * width), b = dot(v, pass.up.xyz) / (z * width);
    if (abs(a) >= 1.0 || abs(b) >= 1.0)
        return 0.0;
    float gel = cookie(a, b);
    vec3 to = pass.lamp.xyz - p;
    float d = length(to);
    if (!(d > 0.0))
        return 0.0;
    vec3 l = to / d;
    float facing = dot(n, l), emitting = dot(normalize(f), -l), window = range_window(d, abs(pass.light.w));
    if (gel <= 0.0 || facing <= 0.0 || emitting <= 0.0 || window <= 0.0)
        return 0.0;
    return luminance_of(pow(max(pass.color.rgb * gel, vec3(0.0)), vec3(2.2))) *
        pass.lamp.w * emitting * window * area_geometry(p, n, pass.lamp.xyz, l, d * d, wide);
}

// the dynamic direct light at a hit: one of its cell's lights (and the flashlight) chosen by its unshadowed light,
// one shadow ray to it, over its chance. A light whose emitter the ray has met is left out: the hit within its
// emitter's body (lt/e1.frag's emitter_body: the reach its shadow rays stop short of, a needle stuck in a rock's
// glow), or on the instance it leaves unlit (the light table's texel 5.w: a projectile's light's projectile, the
// plasma bolt that is the glow, bigger than the radius the tags give no size for; the owner of one whose tag says
// "don't light own object", as lt/e1.frag's light_sample has it). The direct light's
// next-event sample already counts that light at the ray's origin, so lighting the emitter's own surface again here
// is the light counted twice, at the emitter's whole exitance (hundreds of times the scene's light, met by one ray
// in thousands: the held frames' fireflies). Every other light lights the hit, a carrier's model too: an Elite's
// weapon glow its arm, a vehicle's lamp its body, a needle the ground and whoever it is stuck in.
vec3 direct_one(vec3 p, vec3 n, int owner, float wide, ivec2 pixel, float salt, inout uint h)
{
    float total = 0.0, chosen_weight = 0.0;
    int chosen = -2;
    if (pass.control.y != 0 && (pass.lights.z & LIGHTS_FLASHLIGHT) != 0 &&
        distance(p, pass.lamp.xyz) >= pass.forward.w)
    {
        float e = flashlight_estimate(p, n, wide);
        if (e > 0.0)
        {
            total = e;
            chosen = -1;
            chosen_weight = e;
        }
    }
    if (pass.lights.x > 0)
    {
        uvec4 mask = cell_lights(p + n * 0.02);
        for (int word = 0; word < 4; word++)
        {
            uint bits = mask[word];
            while (bits != 0u)
            {
                int row = word * 32 + findLSB(bits);
                bits &= bits - 1u;
                if (row >= pass.lights.x)
                    break;
                vec4 emitter = row_texel(row, 0);
                if (distance(p, emitter.xyz) < emitter_body(emitter.w) || (owner != 0 && int(row_texel(row, 5).w) == owner))
                    continue;
                float e = light_estimate(row, p, n);
                if (e <= 0.0)
                    continue;
                total += e;
                if (random(h) * total < e)
                {
                    chosen = row;
                    chosen_weight = e;
                }
            }
        }
    }
    if (chosen == -2 || chosen_weight <= 0.0)
        return vec3(0.0);
    vec3 lit = chosen == -1 ? flashlight(p, n, n, pixel, owner) :
        light_sample(chosen, p, n, n, stratified(pixel, salt), owner, true);
    return lit * (total / chosen_weight);
}

// the light-id hash of a set of the light grid's cells' lights (their rows' union, by their stable ids: the light
// table's texel 7; the flashlight's being on; the level's light sources' groups), 10 bits
// the level's light sources' part of it (their set's groups, so the cache starts again when they come): the radiance
// cache's static layer's key (its dynamic layer's the whole hash)
uint static_lights_hash()
{
    return uint(pass.emitter_counts.w) * 0x9e37u;
}

uint lights_hash(uvec4 mask)
{
    uint h = pass.control.y != 0 && (pass.lights.z & LIGHTS_FLASHLIGHT) != 0 ? 0x2545u : 0u;
    h += static_lights_hash();
    if (pass.lights.x > 0)
        for (int word = 0; word < 4; word++)
        {
            uint bits = mask[word];
            while (bits != 0u)
            {
                int row = word * 32 + findLSB(bits);
                bits &= bits - 1u;
                if (row >= pass.lights.x)
                    break;
                if (row_texel(row, 4).w >= 0.0)
                    h += cache_hash(floatBitsToUint(row_texel(row, 7).x) + 1u);
            }
        }
    return h & 1023u;
}

// the dynamic layer's history (frames): the direct light's own (lt/di.glsl's DI_M_CAP), so a moving light's bounce
// trails its direct light by no more than the direct light trails itself
#define DYNAMIC_FRAMES DI_M_CAP

// ---------- the static work spread over frames (the cache's update paths, the light grid's cells)
//
// Work whose light comes from nothing near that can change (an entry or a cell out of every dynamic light's reach and
// the flashlight's, no movable object met, its history already holding enough samples) is done for a rotating share of
// its texels a frame: one period's frames take every texel once. Everything a dynamic light or the flashlight reaches,
// or that met a movable object within the dynamic layer's history, or that is not known yet (a new entry or cell: map
// load, a cut, the view moving on) is done every frame, as before. The rotated work's static light is a mean of a
// light that does not change (the cache's static layer an exact mean, the grid's cell a count-capped mean): no age
// owed. Its dynamic part (the bounce of a dynamic light out of its reach) is refreshed in its turn: the cache keeps
// DYNAMIC_FRAMES frames' worth of it by the entry's own age (cache_resolve_main), so it trails by at most one period.
// A texel's turn goes by its 8x8 tile of the draw (a warp's texels: a warp whose texels all wait their turn exits as
// one), tile t in the frames f with t = f mod period.

// the rotation's frame (xgpu_vulkan_lt_indirect.c's indirect_parameters: the frame's number from 1)
uint rotation_frame()
{
    return floatBitsToUint(pass.indirect[2].x);
}

// texel's turn this frame in a draw width texels wide, over period frames
bool rotation_turn(ivec2 texel, int width, uint period)
{
    uint tiles = uint(width + 7) / 8u, tile = uint(texel.x / 8) + uint(texel.y / 8) * tiles;
    return period <= 1u || tile % period == rotation_frame() % period;
}

// a dynamic light reaches p: p within the range of a row of the light table (one of the light grid's cell's about p,
// its mask; a row of no range (1 / range 0) or a directional one everywhere), or the flashlight on and p within its
// radius of its lamp: the range window ((1 - (d / r)^4)^2, range_window) is 0 beyond, so its light ends there (the
// bounce off what it lights near the edge, out of reach, is the rotation's: refreshed in its turn)
bool dynamic_lights_reach(vec3 p)
{
    if (pass.control.y != 0 && (pass.lights.z & LIGHTS_FLASHLIGHT) != 0 &&
        distance(p, pass.lamp.xyz) * abs(pass.light.w) < 1.0)
        return true;
    if (pass.lights.x <= 0)
        return false;
    uvec4 mask = cell_lights(p);
    for (int word = 0; word < 4; word++)
    {
        uint bits = mask[word];
        while (bits != 0u)
        {
            int row = word * 32 + findLSB(bits);
            bits &= bits - 1u;
            if (row >= pass.lights.x)
                return false;
            vec4 t4 = row_texel(row, 4);
            if (t4.w < 0.0)
                continue;
            float inverse_range = row_texel(row, 1).w;
            if (int(t4.w) == DIRECTIONAL || inverse_range <= 0.0 ||
                distance(p, row_texel(row, 0).xyz) * inverse_range < 1.0)
                return true;
        }
    }
    return false;
}

// a cache entry whose light is known and changes only with what it is not near: it exists, its static layer holds at
// least needed samples, and no movable object met within window frames of frame (its E_MOVED rule). (Its dynamic
// layers may hold the bounce of a dynamic light out of its reach, which the rotation refreshes in its turn: the
// resolve keeps DYNAMIC_FRAMES frames' worth of it by the entry's own age, cache_resolve_main)
bool cache_entry_settled(int entry, float needed, uint frame, uint window)
{
    if (entry < 0 || uintBitsToFloat(rcache.words[cache_word(entry, E_STATIC_COUNT)]) < needed)
        return false;
    uint moved = rcache.words[cache_word(entry, E_MOVED)];
    return moved == 0u || frame - moved >= window;
}

// the cache's indirect light at a hit (THE lookup: every consumer's, lt/indirect_cache.glsl's cache_query): its
// entries' irradiance over pi at p for the normal n, interpolated; found false where it holds nothing there. An
// object's surface reads the world's entries about it (its own samples are never written: it moves), where their
// samples lie on its plane
vec3 cache_find(vec3 p, vec3 n, out bool found)
{
    found = false;
    if ((pass.control.w & CACHE_ON) == 0)
        return vec3(0.0);
    float coverage;
    return cache_query(p, n, coverage, found);
}

// ... with the share of it known (0 to 1: 1 where the cell holding p has samples)
vec3 cache_covered(vec3 p, vec3 n, out float coverage)
{
    coverage = 0.0;
    if ((pass.control.w & CACHE_ON) == 0)
        return vec3(0.0);
    bool held;
    return cache_query(p, n, coverage, held);
}

// ... its layers apart: the static returned, the dynamic in dynamic
vec3 cache_covered_layers(vec3 p, vec3 n, out float coverage, out vec3 dynamic)
{
    coverage = 0.0;
    dynamic = vec3(0.0);
    if ((pass.control.w & CACHE_ON) == 0)
        return vec3(0.0);
    bool held;
    return cache_query_layers(p, n, coverage, dynamic, held);
}

vec3 cache_at(Hit hit)
{
    bool found;
    return cache_find(hit.p, hit.n, found);
}

// ---------- a level lit live (lt/e1.frag's LIGHTS_REAL; ~/dev/rt2-realtime-design.md section 9): every level with the
// pass on, the lightmap dropped, a level with no sky lights too (its bounce the level's own lights', its misses dark)

bool real_sky()
{
    return (pass.lights.z & LIGHTS_REAL) != 0;
}

// the sky's dome: the radiance of a ray that leaves the scene where the sky tag's dome is a light (its rows' power,
// the light a white surface facing the whole unblocked dome shows). Its row is no light where the drawn sky is
// (xgpu_vulkan_lt.c's lt_sky_stand_in: its power 0), so this is none then; HALO_LT_SKY_LIGHT=0 (comparing) keeps it
vec3 dome_radiance()
{
    vec3 dome = vec3(0.0);
    for (int s = 0; s < pass.lights.y; s++)
    {
        vec4 t4 = row_texel(SUN_ROW + s, 4), t5 = row_texel(SUN_ROW + s, 5);
        if (t4.w >= 0.0 && t5.w > DOME_DIAMETER)
            dome += t4.rgb;
    }
    return dome;
}

// the sky's light along a ray that leaves the scene: the drawn sky's (lt/sky.glsl's sky_light: the sky map's
// radiance, the scene's sky light) and the dome's where it is the light instead
vec3 sky_light_along(vec3 d)
{
    return sky_light(d) + dome_radiance();
}

// the sky's light a white surface facing n shows under the whole sky unblocked (a hit the cache has nothing for):
// the drawn sky's harmonics and the dome's
vec3 sky_light_facing(vec3 n)
{
    return sky_irradiance(n) + dome_radiance() * (0.5 + 0.5 * n.z);
}

// the sky's light arriving at a hit that the cache has nothing for: one cosine ray from it to the sky (its later
// bounces left out)
vec3 dome_at(vec3 p, vec3 n, ivec2 pixel, float salt)
{
    vec3 d = cosine_direction(n, stratified(pixel, salt));
    vec3 origin = p + n * ray_lift(p);
    return sky_light_along(d) * through_by(origin, d, SUN_REACH, -1, 0xffffffffu, MASK_SHADOW);
}

// the suns' direct light at a bounce's or a reflection's hit: ONE ray a sun, the narrow sun and the wide fill alike,
// its direction in the sun's disk drawn by the ray's own salt. The same estimator as sun_real's (the unblocked
// irradiance at the axis by the seen share of the cone), so the same expectation, with one sample of the share in
// place of the 2 + 8 rays sun_real once took (it takes one a sun now too). Those were for what the eye sees directly,
// whose one sample is a pixel's; a hit's light is averaged after it (the bounce's several rays a block, its history
// and the cache; a reflection's by the denoiser's specular history), so a 2 + 8 ray estimate of each hit's share
// (about 40% of the pass's rays, ~/dev/rt2-unified-design.md section 1; 1.3 ms of a30's reflections on the iGPU)
// bought noise the averaging already removes. The dome's light is not here: it is the cache's (sky_at). n the hit's
// geometric normal (its ray's lift, the side a sun's ray leaves from), shaded its material's (the cosine). rows: which
// suns (SUNS_ALL; SUNS_NARROW those narrower than SUN_SPEC_WIDEST, the shine's, which the light grid's cells sample
// themselves (their sharp shafts in the fog); SUNS_WIDE the rest, the wide suns and fills, which the radiance cache's
// open-air entries hold; a surface's lit layers hold both, cache_vertex)
#define SUNS_ALL 0
#define SUNS_NARROW 1
#define SUNS_WIDE 2

bool sun_rows(int rows, float diameter)
{
    return rows == SUNS_ALL || (rows == SUNS_NARROW) == (diameter < SUN_SPEC_WIDEST);
}

vec3 suns_rows(vec3 p, vec3 n, vec3 shaded, ivec2 pixel, float salt, int rows)
{
    vec3 light = vec3(0.0);
    vec3 origin = p + n * ray_lift(p);
    for (int s = 0; s < pass.lights.y; s++)
    {
        int row = SUN_ROW + s;
        vec4 t1 = row_texel(row, 1), t4 = row_texel(row, 4), t5 = row_texel(row, 5);
        if (t4.w < 0.0 || t5.w > DOME_DIAMETER || !sun_rows(rows, t5.w))
            continue;
        vec3 f = t1.xyz, up = row_texel(row, 2).xyz, left = row_texel(row, 3).xyz;
        float half_cos = cos(0.5 * t5.w), axis = max(dot(shaded, f), 0.0);
        if (axis <= 0.0)
            continue;
        vec2 disk = concentric(stratified(pixel, salt + 0.5 + 0.37 * float(s)));
        float r2 = dot(disk, disk), c = 1.0 - r2 * (1.0 - half_cos), sine = sqrt(max(1.0 - c * c, 0.0));
        vec2 around = r2 > 0.0 ? disk * inversesqrt(r2) : vec2(0.0);
        vec3 d = normalize(f * c + (left * around.x + up * around.y) * sine);
        if (dot(n, d) > 0.0)
            light += t4.rgb * axis * through_by(origin, d, SUN_REACH, -1, 0xffffffffu, RT_MASK_SUN);
    }
    return light;
}

// suns_rows' suns as terms of the hit's one shadow ray (lt/e1.frag's one_add, into layer)
void suns_rows_one(vec3 p, vec3 n, vec3 shaded, ivec2 pixel, float salt, int rows, int layer, inout uint h)
{
    vec3 origin = p + n * ray_lift(p);
    for (int s = 0; s < pass.lights.y; s++)
    {
        int row = SUN_ROW + s;
        vec4 t1 = row_texel(row, 1), t4 = row_texel(row, 4), t5 = row_texel(row, 5);
        if (t4.w < 0.0 || t5.w > DOME_DIAMETER || !sun_rows(rows, t5.w))
            continue;
        vec3 f = t1.xyz, up = row_texel(row, 2).xyz, left = row_texel(row, 3).xyz;
        float half_cos = cos(0.5 * t5.w), axis = max(dot(shaded, f), 0.0);
        if (axis <= 0.0)
            continue;
        vec2 disk = concentric(stratified(pixel, salt + 0.5 + 0.37 * float(s)));
        float r2 = dot(disk, disk), c = 1.0 - r2 * (1.0 - half_cos), sine = sqrt(max(1.0 - c * c, 0.0));
        vec2 around = r2 > 0.0 ? disk * inversesqrt(r2) : vec2(0.0);
        vec3 d = normalize(f * c + (left * around.x + up * around.y) * sine);
        if (dot(n, d) > 0.0)
            one_add(t4.rgb * axis, origin, d, SUN_REACH, -1, 0xffffffffu, 0xffffffffu, RT_MASK_SUN, layer, random(h));
    }
}

vec3 suns_at(vec3 p, vec3 n, vec3 shaded, ivec2 pixel, float salt)
{
    return suns_rows(p, n, shaded, pixel, salt, SUNS_ALL);
}

// a hit's light lit live: the suns' direct (one ray a sun, suns_at) and the sky's dome and bounce (the cache's,
// else: ray true (a bounce's hit) one ray to the dome; ray false (a reflection's hit, whose single sample a pixel
// shows, so a dome ray's hit-or-miss would flicker) the dome's unblocked light by the share of the sky the normal
// faces, (1 + n.z) / 2, no ray)
vec3 sky_at(Hit hit, ivec2 pixel, float salt, bool ray)
{
    bool found;
    vec3 cached = cache_find(hit.p, hit.n, found);
    return suns_at(hit.p, hit.n, hit.shaded, pixel, salt) + (found ? vec3(0.0) : ray ? dome_at(hit.p, hit.n, pixel,
        salt) : sky_light_facing(hit.shaded));
}

// a secondary hit's direct light (the pass's units: the irradiance its albedo reflects; the radiance cache's update
// paths' and the light grid's hits: a bounce's or a reflection's reads the cache, hit_cached): every kind of light at
// the hit. With the unified light (the default): the one list's terms, each kind's RIS pick and the hit's two heroes
// (lt/di.glsl's di_hit_layers: the level's light sources, the dynamic lights, the flashlight, the objects' lamps), as
// the pixels draw them, and lit live the suns (one point a sun: they are not in the list), ONE shadow ray for all of
// them (lt/e1.frag's one_*: one term chosen by its unshadowed light, unbiased for the sum;
// ~/dev/rt2-speed-architecture.md); HALO_LT_DI=old: the old samplers (an object's lamps, the dynamic lights and the
// flashlight by direct_one, the level's light sources), a ray each, and the suns' rays. The one place a hit's lights
// are sampled (~/dev/rt2-unified-design.md section 2A). Split by the radiance cache's layers
// (lt/indirect_cache.glsl): the level's own light (its light sources, the wide suns) returned, the dynamic lights'
// (the dynamic lights, the flashlight, the objects' lamps) in dynamic, the narrow suns' (SUNS_NARROW: the light
// grid's own, not the open-air entries') in narrow. Only the kinds hit_kinds asks for (lt/di.glsl: each kind its own
// terms, the rest 0)
vec3 hit_layers(Hit hit, ivec2 pixel, float salt, inout uint h, out vec3 dynamic, out vec3 narrow)
{
    vec3 lit = vec3(0.0);
    dynamic = narrow = vec3(0.0);
    if (di_hit_on())
    {
        one_begin();
        di_hit_layers(hit.p, hit.n, hit.shaded, hit.owner, hit.wide, h);
        if ((hit_kinds & HIT_STATIC) != 0)
            suns_rows_one(hit.p, hit.n, hit.shaded, pixel, salt + 1.0, SUNS_WIDE, 0, h);
        if ((hit_kinds & HIT_NARROW) != 0)
            suns_rows_one(hit.p, hit.n, hit.shaded, pixel, salt + 1.0, SUNS_NARROW, 2, h);
        one_end(lit, dynamic, narrow);
        return lit;
    }
    // (HALO_LT_DI=old: the parts' LT_HIT_OLD kernels, where di_hit_on() is known false when they are built, as it is
    // known true in the others, so neither has the other's code: lt/di.glsl's di_hit_on. Master kept a dead second
    // di_hit_layers call here only so that NVIDIA's compiler would not version the parts on the uniform it read:
    // ~/dev/rt2-nsight-findings.md, "the compiler cliff")
    if ((hit_kinds & HIT_DYNAMIC) != 0)
        dynamic = object_lamp_sample(hit.p, hit.n, hit.shaded, 1, h, true) + direct_one(hit.p, hit.n, hit.owner,
            hit.wide, pixel, salt, h);
    if ((hit_kinds & HIT_STATIC) != 0)
        lit = emitter_sample(hit.p, hit.n, hit.shaded, EMITTER_BOUNCE_CANDIDATES, h, hit.owner, true);
    if ((hit_kinds & HIT_STATIC) != 0)
        lit += suns_rows(hit.p, hit.n, hit.shaded, pixel, salt + 1.0, SUNS_WIDE);
    if ((hit_kinds & HIT_NARROW) != 0)
        narrow = suns_rows(hit.p, hit.n, hit.shaded, pixel, salt + 1.0, SUNS_NARROW);
    return lit;
}

vec3 hit_direct(Hit hit, ivec2 pixel, float salt, inout uint h)
{
    vec3 dynamic, narrow;
    vec3 lit = hit_layers(hit, pixel, salt, h, dynamic, narrow);
    return lit + dynamic + narrow;
}

// the cache's light at a traced hit, all of it (lt/indirect_cache.glsl's cache_query_all): its indirect irradiance
// over pi returned (coverage its share known, held any found), its direct irradiance over pi from every light in lit
// (lit_coverage its share known, lit_held any found). The one place a traced hit reads the store of the scene's light
// (hit_cached, glass_hit_radiance): which store that is, is this function's alone
vec3 cache_whole(Hit hit, out float coverage, out bool held, out vec3 lit, out float lit_coverage, out bool lit_held)
{
    coverage = lit_coverage = 0.0;
    lit = vec3(0.0);
    held = lit_held = false;
    // (the light store's, where it holds the hit (lt/store.glsl): the static light, every bounce of it, whole; the
    // cache's dynamic layers with it, the lights that move or change)
#ifdef STORE_TAG
    if (!hit.hit || !hit.attributes)
        return vec3(0.0);
    vec3 stored;
    if (store_read(hit, stored))
    {
        bool dynamic_held;
        vec3 dynamic = vec3(0.0), dynamic_lit = vec3(0.0);
        held = lit_held = true;
        coverage = lit_coverage = 1.0;
        if ((pass.control.w & CACHE_ON) != 0)
            cache_query_parts(hit.p, hit.n, dynamic, dynamic_lit, dynamic_held);
        return stored + dynamic + dynamic_lit;
    }
    if ((pass.control.w & CACHE_ON) == 0)
        return vec3(0.0);
#else
    if ((pass.control.w & CACHE_ON) == 0 || !hit.hit || !hit.attributes)
        return vec3(0.0);
#endif
    vec3 dynamic;
    vec3 e = cache_query_all(hit.p, hit.n, coverage, dynamic, held, lit, lit_coverage, lit_held);
    return e + dynamic;
}

#ifdef STORE_TAG
// the still world's light a hit of a ray through it alone sends back (the light store's gather, lt/store_bake.glsl,
// and the store's pixels' bounce, store_bounce, alike): its albedo times the static light there, the store's where it
// holds the hit, else the cache's static layers (the scenery that never moves, a triangle not yet sampled), else none
vec3 store_still_light(Hit hit)
{
    vec3 e, dynamic, dynamic_lit;
    bool held = store_read(hit, e);
    if (!held && (pass.control.w & CACHE_ON) != 0)
        e = cache_query_parts(hit.p, hit.n, dynamic, dynamic_lit, held);
    return held ? hit.through * hit.albedo * e : vec3(0.0);
}
#endif

// a traced hit's whole light from the radiance cache (the pass's units: the irradiance over pi its albedo reflects),
// no light sampled there and no shadow ray (~/dev/rt2-speed-architecture.md: a secondary hit never samples the
// lights; the cache's own update does, once a cell, lt/indirect_cache.glsl): its lit layers (every light, the narrow
// suns too: cache_vertex) and its indirect layers, interpolated about the hit (cache_whole: structure and objects
// alike, the update writes both). The path ends at the cache as SHaRC's do. Where the cache holds no lit samples about
// the hit yet (a cell no update path has met: it fills as the update meets it), no lit layer but the narrow suns'
// (one ray a sun, suns_rows, as before the lit layers held them); where it holds no indirect, the sky's dome
// unblocked by the share of it the normal faces where the level is lit live (sky_light_facing, no ray). The hit's own
// emission is not here (a bounce's receiver samples the emitters itself; a reflection adds it, reflection_radiance).
// Each light once: the lit layers are v1's direct sample (cache_vertex's lit_static, lit_dynamic), the indirect ones
// v2's light arriving at v1 (cache_update_main's vertex 2), never a light's own emission (lt/indirect_cache.glsl)
vec3 hit_cached(Hit hit, ivec2 pixel, float salt)
{
    float coverage, lit_coverage;
    vec3 lit;
    bool held, lit_held;
    vec3 indirect = cache_whole(hit, coverage, held, lit, lit_coverage, lit_held);
#ifdef LT_REFERENCE_BOUNCE
    // (LT_REFERENCE_BOUNCE, a reference's own kernels (a kernel folder compiled with it, HALO_LT_SHADER_DIR): with
    // the cache off (HALO_LT_INDIRECT=nocache: the workbench's reference, tools/rt2_bench.py's REFERENCE_ENV), the
    // hit's own lights sampled, every kind, one shadow ray (hit_direct), and the dome unblocked by the share the normal
    // faces: one bounce of every light, a lower bound of the bounce. Since the hits read the cache alone (#1686), a
    // hit with it off has no lamp's light, so the reference of a level with no sky is its direct light alone. A
    // compile-time mode: behind the uniform flag the bounce kernel was versioned, 264 KB to 1.04 MB)
    if ((pass.control.w & CACHE_ON) == 0 && hit.hit && hit.attributes)
    {
        uint h = pcg4d(uvec4(uvec2(pixel), floatBitsToUint(salt) ^ uint(pass.history.y), 0x52454655u)).x;
        return hit_direct(hit, pixel, salt + 2.0, h) + (real_sky() ? sky_light_facing(hit.shaded) : vec3(0.0));
    }
#endif
    if (!held && real_sky())
        indirect = sky_light_facing(hit.shaded);
    if (lit_held)
        return lit + indirect;
    return indirect + suns_rows(hit.p, hit.n, hit.shaded, pixel, salt + 1.0, SUNS_NARROW);
}

// hit_path: a path's light from its first vertex: the hit the ray from origin along d meets (first; skip, t_max, mask
// and cone the trace's), its albedo x its light from the cache (hit_cached); a ray that leaves a level lit live the
// dome's (the sky's light along it), one that meets no surface's attributes 0. given: the vertex is given (first, the
// light grid's point in the air, which no cache cell holds), its direct light alone, sampled (hit_direct)
vec3 hit_path(vec3 origin, vec3 d, float t_max, int skip, uint mask, vec2 cone, bool given, ivec2 pixel, float salt,
    inout uint h, inout Hit first)
{
    if (given)
        return first.attributes ? hit_direct(first, pixel, salt, h) : vec3(0.0);
    Hit hit = trace(origin, d, t_max, skip, false, mask, cone);
    first = hit;
    if (!hit.attributes)
        return !hit.hit && real_sky() ? hit.through * sky_light_along(d) : vec3(0.0);
    return hit.through * hit.albedo * hit_cached(hit, pixel, salt);
}

// where p is in this frame's pixels (continuous); false off its view
bool project_now(vec3 p, out vec2 at, out float along)
{
    vec2 screen = camera_screen(pass.camera[1].xyz, pass.camera[2].xyz, pass.camera[3].xyz, p - pass.camera[0].xyz,
        1.0, along);
    at = vec2(0.0);
    if (along <= 0.0)
        return false;
    at = vec2(pass.corners.xy) + (screen + 1.0) * 0.5 * vec2(pass.corners.zw - pass.corners.xy);
    return all(greaterThanEqual(at, vec2(pass.corners.xy))) && all(lessThan(at, vec2(pass.corners.zw)));
}

// a pixel's surface: present, its point, geometric and shaded normals, owner
bool surface_at(ivec2 pixel, out vec3 p, out vec3 n, out vec3 shaded, out uint owner)
{
    uvec4 words = texelFetch(inputs, pixel, 0);
    n = unfold(unpackSnorm2x16(words.x));
    shaded = unfold(unpackSnorm2x16(texelFetch(guides, pixel, 0).x));
    if (dot(shaded, shaded) < 0.5 || dot(shaded, n) < 0.0)
        shaded = n;
    p = pixel_point(pixel, words);
    owner = words.w;
    // (the pixel's own receiver point, its rays started off it by ray_origin)
    receiver_here(p);
    return (words.y & INPUT_PRESENT) != 0u && all(greaterThanEqual(pixel, pass.corners.xy)) &&
        all(lessThan(pixel, pass.corners.zw));
}

// a pixel's surface from its inputs alone (surface_at's, no shaded normal): present, its point, geometric normal
bool point_at(ivec2 pixel, out vec3 p, out vec3 n)
{
    uvec4 words = texelFetch(inputs, pixel, 0);
    n = unfold(unpackSnorm2x16(words.x));
    p = pixel_point(pixel, words);
    return (words.y & INPUT_PRESENT) != 0u && all(greaterThanEqual(pixel, pass.corners.xy)) &&
        all(lessThan(pixel, pass.corners.zw));
}

uint block_hash(ivec2 block)
{
    uvec4 mask = uvec4(0u);
    for (int k = 0; k < 4; k++)
    {
        vec3 p, n;
        if (point_at(block * 2 + block_pixel(block, k), p, n))
            mask |= cell_lights(p + n * 0.02);
    }
    return lights_hash(mask);
}

// (GUIDES: the bounce's mean hit distance over its rays that met the scene, GUIDE_FAR where none did, 0 no surface;
// bounce_main's)
float bounce_hit_distance = 0.0;

#ifdef STORE_BOUNCE
bool store_bounce(ivec2 pixel, vec3 p, vec3 n, vec3 shaded, uint owner, out vec3 e);
#endif

vec4 bounce_main(ivec2 block, out vec3 p, out vec3 n, out uint owner, out bool found)
{
    int phase = int(pass.indirect[1].y);
    vec3 shaded;
    int which = 0;
    ivec2 pixel = ivec2(0);
    found = false;
    for (; which < 4 && !found; which++)
    {
        pixel = block * 2 + block_pixel(block, phase + which);
        found = surface_at(pixel, p, n, shaded, owner);
    }
    if (!found)
        return vec4(0.0);
    which--;
#ifdef STORE_BOUNCE
    // (the light store's pixels: their bounce its gather layer's and what can change, store_bounce; the block's)
    {
        vec3 stored;
        if (store_bounce(pixel, p, n, shaded, owner, stored))
        {
            bounce_hit_distance = GUIDE_FAR;
            return vec4(stored, 1.0 + float(block_hash(block)) + 1024.0 * float(which));
        }
    }
#endif
    // (BOUNCE_FIRST rays where the history starts again, so its first frame is as good as a few: the suns' share's
    // rule, lt/e1.frag)
    // (lit live: the sky's bounce the most of the light in shade, BOUNCE_LIVE rays a frame, BOUNCE_LIVE_FIRST where
    // the history starts again, so its first frame is near its converged one)
    bool live = real_sky();
    int rays = (pass.control.w & RESET) != 0 ? (live ? BOUNCE_LIVE_FIRST : BOUNCE_FIRST) : (live ? BOUNCE_LIVE : 1);
    // (the weapon's bounce from the eye: lt/e1.frag's ray_origin)
    vec3 e = vec3(0.0), origin = first_person(owner) ? pass.camera[0].xyz : ray_origin(p, n);
    uint h = seed(pixel, 11u);
    float hit_sum = 0.0, hit_count = 0.0;
    for (int k = 0; k < rays; k++)
    {
        vec3 d = cosine_direction(shaded, stratified(pixel, 5.0 + 17.0 * float(k)));
        if (dot(d, n) <= 0.0)
            continue;
        // (lit live: as far as the sky, a ray that leaves the scene the dome's)
        bool real = real_sky();
        // (its cone: the block's footprint (2 x 2 pixels), one of the frame's rays' share of the cosine lobe)
        // (the hit lit by the level's light sources too, one point and ray: their light bounces, and the cache, which
        // gathers these samples, carries it on to the next bounce: a room lit only through its doors by the next
        // rooms' lamps, a10's cryo deck)
        // (an object's lamp the ray meets is not added: its light is the hit's direct light, object_lamp_sample's; nor
        // the structure's emission: the level's emitters are the origin's direct light (the unified list's), until
        // M5 makes them the materials' emission, ~/dev/rt2-material-pass.md section 5)
        // (a miss: the dome's where the level is lit live (real), hit_path's)
        Hit hit;
        vec3 got = hit_path(origin, d, real ? SUN_REACH : BOUNCE_REACH, int(owner), pixel_mask(owner),
            vec2(2.0 * pixel_wide(p), lobe_spread(dot(d, shaded) / 3.14159265, float(rays))), false, pixel,
            6.0 + 17.0 * float(k), h, hit);
        // (a ray that left the scene: its share of the sky's direct light, the rest the pixel's sky sample's,
        // lt/sky.glsl's sky_cosine_share)
        e += hit.hit ? got : got * sky_cosine_share(n, d);
        if (hit.hit)
        {
            hit_sum += hit.t;
            hit_count += 1.0;
        }
    }
    e /= float(rays);
    if (any(isnan(e)) || any(isinf(e)))
        e = vec3(0.0);
    bounce_hit_distance = hit_count > 0.0 ? hit_sum / hit_count : GUIDE_FAR;
    return vec4(e, 1.0 + float(block_hash(block)) + 1024.0 * float(which));
}

// MATERIALS: the pixel's own surface's diffuse and specular albedos as the material pass drew them (lt/material_draw.frag;
// at a reduced lighting resolution their point copies at its pixels); false where it drew none there (its diffuse's
// alpha 0: no material, or a shader with no evaluation yet) or none is bound
bool drawn_material(ivec2 pixel, out vec3 diffuse, out vec3 specular)
{
    diffuse = vec3(0.0);
    specular = vec3(0.0);
    if ((pass.control.w & MATERIALS) == 0)
        return false;
    vec4 d = texelFetch(history_image, pixel, 0);
    if (d.a == 0.0)
        return false;
    diffuse = d.rgb;
    specular = texelFetch(reservoirs, pixel, 0).rgb;
    return true;
}

// the strength of a pixel's specular lobe (its own surface's: the eye's ray to its point), the luminance of the share
// of the reflected light it shows: the material's specular albedo at this view (lt/material.glsl: the reflection pass's
// tint head-on to grazing, its brightness, the specular mask; linear), evaluated at the pixel's own footprint (its
// neighbours' rays). A model (no evaluation in the table yet: the M2 handoff) its record's strength at Schlick's
// fresnel for this view's cosine c, by its specular mask (the base, bump or multipurpose map's alpha). Only light
// decides what a reflection shows, never a guess of it: a lobe of any strength is traced (the ray budget is the
// sampler's); 0 none, or where the eye's ray finds no surface at the pixel's point. derived the roughness its
// shader's data gives at the hit (lt/material.glsl's environment_roughness, model_roughness: -1 none). (Only the
// segment of the eye's ray about the point is traced, within the tolerance either side: the pixel's own surface is
// what is looked for, and the pre-pass already found it nearest; a whole ray from the eye cost as much as the
// reflections' own rays.)
float reflection_strength(ivec2 pixel, uint owner, vec3 p, float c, bool roughness_wanted, out float derived)
{
    derived = -1.0;
    // (where the material pass drew the pixel's surface, its specular albedo there: the same evaluation
    // (lt/material.glsl) at the raster's footprint, the one the guides and the compose show. The eye's ray is traced
    // only where it did not, or for a roughness the guides lack (roughness_wanted))
    vec3 drawn_diffuse, drawn_specular;
    if (!roughness_wanted && drawn_material(pixel, drawn_diffuse, drawn_specular))
        return luminance_of(drawn_specular);
    vec3 eye = pass.camera[0].xyz, d = p - eye;
    float distance = length(d), tolerance = 0.02 * distance + 0.02;
    d /= max(distance, 1.0e-6);
    rayQueryEXT q;
    // (from the segment's start, not from the eye with a least distance: RADV's traversal does not cull by it)
    float start = max(distance - tolerance, 0.0);
    RAY_WALK(q, rayQueryInitializeEXT(q, scene, 0u, MASK_REFLECTIONS, eye + d * start, 0.0, d,
        distance + tolerance - start))
        if (alpha_passes(q, d, vec2(pixel_angle() * start, pixel_angle())))
            rayQueryConfirmIntersectionEXT(q);
    if (rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT)
        return 0.0;
    uint mesh = uint(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(q, true)) & (HIT_MESHES - 1u);
    uint record = mesh << 2, attributes = table.words[record + 1u];
    if (attributes == 0u)
        return 0.0;
    uint primitive = uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, true)) +
        (rayQueryGetIntersectionGeometryIndexEXT(q, true) == 1 ? table.words[record + 3u] : 0u);
    uint corners = table.words[record] + primitive * 3u;
    uint material_word = table.words[table.words[record + 2u] + (primitive >> 1)];
    uint material = (material_word >> ((primitive & 1u) << 4)) & 0xFFFFu;
    uint at = HIT_MATERIALS + (material << 4);
    uint flags = table.words[at + 2u];
    Material m = material_hit(q, eye, d, pixel_ray(pixel + ivec2(1, 0), owner), pixel_ray(pixel + ivec2(0, 1), owner),
        normalize(camera_axis(pass.camera[1].xyz, pass.camera[2].xyz, pass.camera[3].xyz)), pass.owners.y);
    if (m.known)
    {
        derived = m.roughness;
        return luminance_of(m.specular);
    }
    if ((table.words[HIT_EVALS + material * 32u + 1u] & 15u) == EVAL_CLASS_MODEL)
        derived = model_roughness(HIT_EVALS + material * 32u);
    float perpendicular = float((flags >> 16) & 255u) / 128.0, parallel = float(flags >> 24) / 128.0;
    if (max(perpendicular, parallel) <= 0.0)
        return 0.0;
    vec2 b = rayQueryGetIntersectionBarycentricsEXT(q, true);
    vec3 w = vec3(1.0 - b.x - b.y, b.x, b.y);
    vec2 st = vec2(0.0);
    for (int corner = 0; corner < 3; corner++)
    {
        uint first = attributes + table.words[corners + uint(corner)] * 6u;
        st += w[corner] * vec2(uintBitsToFloat(table.words[first]), uintBitsToFloat(table.words[first + 1u]));
    }
    uint kind = table.words[at + 1u];
    vec2 scale = kind == KIND_MODEL ? vec2(uintBitsToFloat(table.words[at + 5u]), uintBitsToFloat(table.words[at + 6u])) :
        vec2(1.0);
    uint mask_map = (flags & MASK_BUMP) != 0u ? table.words[at + 11u] : (flags & MASK_MULTIPURPOSE) != 0u ?
        table.words[at + 10u] : table.words[at + 7u];
    float mask = mask_map != 0u ?
        textureLod(hit_textures[nonuniformEXT(min(mask_map, HIT_TEXTURES - 1u))], st * scale, ALBEDO_LEVEL).a : 1.0;
    float f = pow(clamp(1.0 - c, 0.0, 1.0), 5.0);
    return mix(perpendicular, parallel, f) * mask;
}

// a GGX lobe's sample's weight (Heitz 2018, "Sampling the GGX Distribution of Visible Normals", JCGT 7(4), section 3):
// a direction l drawn by ggx_visible_normal has pdf D_v(h) / (4 v.h) = G1(v) D(h) / (4 n.v), so the estimator of
// the lobe ggx_lobe weighs (D Vis n.l over that pdf, Vis Smith's height-correlated G2 / (4 n.l n.v)) is
// G2(v, l) / G1(v); 0 where l is under the shaded normal
float ggx_sample_weight(vec3 n, vec3 v, vec3 l, float alpha)
{
    float nl = dot(n, l), nv = max(dot(n, v), 1.0e-4), a2 = alpha * alpha;
    if (nl <= 0.0)
        return 0.0;
    float lv = sqrt(nv * nv * (1.0 - a2) + a2), ll = sqrt(nl * nl * (1.0 - a2) + a2);
    return nl * (nv + lv) / (nv * ll + nl * lv);
}

// the density (per steradian) of a direction l drawn by ggx_visible_normal from v and reflected: D_v(h) / (4 v.h) =
// G1(v) D(h) / (4 n.v) (Heitz 2018, section 3), Smith's G1 for GGX; 0 under n
float ggx_visible_density(vec3 n, vec3 v, vec3 l, float alpha)
{
    if (dot(n, l) <= 0.0)
        return 0.0;
    vec3 hv = normalize(l + v);
    float nv = max(dot(n, v), 1.0e-4), nh = max(dot(n, hv), 0.0), a2 = alpha * alpha, q = nh * nh * (a2 - 1.0) + 1.0;
    float d = a2 / max(3.14159265 * q * q, 1.0e-12), g1 = 2.0 * nv / (nv + sqrt(a2 + (1.0 - a2) * nv * nv));
    return g1 * d / (4.0 * nv);
}

// GGX's lobe (~/dev/rt2-realtime-design.md section 10) toward l, pi D Vis (Smith's height-correlated visibility): the
// radiance a light of irradiance E (the pass's units, the true one over pi) reflects is E x this, before the Fresnel
// term, which Halo's combiners supply after (the shader's reflection strength, tint and mask)
float ggx_lobe(vec3 n, vec3 v, vec3 l, float alpha)
{
    vec3 h = normalize(l + v);
    float nl = max(dot(n, l), 0.0), nv = max(dot(n, v), 1.0e-4), nh = max(dot(n, h), 0.0);
    float a2 = alpha * alpha, q = nh * nh * (a2 - 1.0) + 1.0;
    float vis = 0.5 / (nl * sqrt(nv * nv * (1.0 - a2) + a2) + nv * sqrt(nl * nl * (1.0 - a2) + a2) + 1.0e-7);
    return a2 / max(q * q, 1.0e-12) * vis;
}

// alpha widened by an emitter of radius r at distance d (Karis's sphere-light normalization): a small light on a smooth
// surface is a highlight of the light's size, not a speck that aliases
float ggx_widened(float alpha, float r, float d)
{
    return min(alpha + 0.5 * r / max(d, 1.0e-3), 1.0);
}

// the lights' shine at a pixel (its point p, geometric normal n, shaded normal, to-eye v, alpha): the view's flashlight
// and the suns each with their shadow ray; one of the cell's other lights chosen by its unshadowed shine (its light by
// the lobe toward its middle), one shadow ray to it, over its chance
vec3 direct_specular(vec3 p, vec3 n, vec3 normal, vec3 v, float alpha, int receiver, ivec2 pixel, inout uint h)
{
    vec3 spec = vec3(0.0);
    if (pass.control.y != 0 && (pass.lights.z & LIGHTS_FLASHLIGHT) != 0)
    {
        vec3 to = pass.lamp.xyz - p;
        float d = length(to);
        vec3 l = to / max(d, 1.0e-6);
        vec3 e = flashlight(p, n, normal, pixel, receiver);
        if (dot(e, e) > 0.0)
            spec += e * ggx_lobe(normal, v, l, ggx_widened(alpha, pass.forward.w, d));
    }
    if (pass.lights.x > 0)
    {
        uvec4 mask = cell_lights(p + n * 0.02);
        float total = 0.0, chosen_weight = 0.0;
        int chosen = -1;
        for (int word = 0; word < 4; word++)
        {
            uint bits = mask[word];
            while (bits != 0u)
            {
                int row = word * 32 + findLSB(bits);
                bits &= bits - 1u;
                if (row >= pass.lights.x)
                    break;
                float e = light_estimate(row, p, normal);
                if (e <= 0.0)
                    continue;
                vec4 t0 = row_texel(row, 0);
                vec3 to = t0.xyz - p;
                float d = length(to);
                e *= ggx_lobe(normal, v, to / max(d, 1.0e-6), ggx_widened(alpha, t0.w, d));
                if (e <= 0.0)
                    continue;
                total += e;
                if (random(h) * total < e)
                {
                    chosen = row;
                    chosen_weight = e;
                }
            }
        }
        if (chosen >= 0 && chosen_weight > 0.0)
        {
            vec4 t0 = row_texel(chosen, 0);
            vec3 to = t0.xyz - p;
            float d = length(to);
            vec3 e = light_sample(chosen, p, n, normal, stratified(pixel, 21.0), receiver, true);
            spec += e * ggx_lobe(normal, v, to / max(d, 1.0e-6), ggx_widened(alpha, t0.w, d)) * (total / chosen_weight);
        }
    }
    vec3 origin = ray_origin(p, n);
    for (int s = 0; s < pass.lights.y; s++)
    {
        int row = SUN_ROW + s;
        vec4 t1 = row_texel(row, 1), t4 = row_texel(row, 4), t5 = row_texel(row, 5);
        float cosine = max(dot(normal, t1.xyz), 0.0);
        if (t4.w < 0.0 || t5.w >= SUN_SPEC_WIDEST || cosine <= 0.0 || dot(n, t1.xyz) <= 0.0)
            continue;
        float lobe = ggx_lobe(normal, v, t1.xyz, min(alpha + 0.5 * t5.w, 1.0));
        if (lobe * luminance_of(t4.rgb) * cosine <= 1.0e-4)
            continue;
        // (the sun's blockers: not an object that casts no shadow, e1.frag's RT_MASK_DYNAMIC)
        spec += t4.rgb * cosine * lobe * through_by(origin, t1.xyz, SUN_REACH, -1, 0xffffffffu,
            RT_MASK_STRUCTURE | RT_MASK_DYNAMIC);
    }
    if (any(isnan(spec)) || any(isinf(spec)))
        spec = vec3(0.0);
    return spec;
}

// the light a reflection's hit sends back along its ray (linear): its material's emission (the structure's: a lamp's
// panel seen in a mirror is the panel as the eye sees it), a model's glow (its self-illumination, the M2 handoff's),
// and its albedo times its light from the radiance cache (hit_cached: the cache's lit and indirect layers, no light
// sampled at the hit, as a bounce's hit and the glass's mirror hit take theirs). The
// lightmap is never the hit's light. The cube map is no light here: it is what a ray that leaves the scene shows (the
// compose's miss, xgpu_spirv.c's lt_reflection_texel)
vec3 reflection_radiance(Hit hit, ivec2 pixel, float salt, inout uint h)
{
    vec3 radiance = hit.emission + hit.glow + hit.albedo * hit_cached(hit, pixel, salt);
    return any(isnan(radiance)) || any(isinf(radiance)) ? vec3(0.0) : radiance;
}

// the sky a reflection's ray sees where it leaves the scene (linear radiance along -l): the sky the game draws, the
// sky map's radiance along l (lt/sky.glsl's sky_radiance: the sky model's draws captured about the camera,
// xgpu_vulkan_lt_sky.c), as a mirror shows it: its clouds, the ring, the moon; the scene's sky light too (sky_light),
// and what the eye sees along the ray whether or not it is (HALO_LT_SKY_LIGHT=0 keeps it here). Weighed by multiple importance sampling against the reflection
// estimator's own light sampling (the balance heuristic, Veach 1997: the lobe's ray, BSDF sampling, and the lights'
// shine, direct_specular): the shine samples only the sun rows narrower than SUN_SPEC_WIDEST, never the map, so the
// ray's weight on the map is p_b / (p_b + 0) = 1 at every roughness, a mirror's too, and SAMPLED's GGX ray's
// (the map's light is sampled only by the diffuse estimators, sky_direct, never the specular's). (The sun the sky draws is a
// disk of at most 1, not the sun's light, which is the shine's.) Open: the ray from origin along l meets nothing to
// SUN_REACH (the sky is past any BSP)
vec3 sky_escaped(vec3 origin, vec3 l, uint mask)
{
    vec3 sky = sky_radiance(l);
    if (dot(sky, sky) <= 0.0)
        return vec3(0.0);
    return sky * through_by(origin, l, SUN_REACH, -1, 0xffffffffu, mask);
}

// the light a glass's mirror ray's hit sends back, from the noise-free terms alone: the glass is drawn after the
// denoiser, in the window's forward pass, so its one ray a pixel reaches the screen as it is; a mirror's hit is
// lit as a surface cache lights it (UE5 Lumen's reflections on translucency, its surface cache): the hit's own
// emission and glow (exact) and its albedo times the radiance cache's whole light there (its lit layers: the lamps,
// the dynamic lights, the level's light sources, the suns and fills; its indirect; both interpolated and temporally
// accumulated). Where the cache holds no direct light about the hit yet, the suns along their axes (one ray each, the
// same every frame: no noise; the lamps then left out: a sampled one would show raw); where it holds no indirect,
// the dome's unblocked light by the share of the sky the normal faces, as reflection_radiance
vec3 glass_hit_radiance(Hit hit)
{
    float coverage, lit_coverage;
    vec3 lit;
    bool lit_held, found;
    vec3 indirect = cache_whole(hit, coverage, found, lit, lit_coverage, lit_held), direct = lit;
    vec3 origin = hit.p + hit.n * ray_lift(hit.p);
    for (int s = 0; s < pass.lights.y; s++)
    {
        int row = SUN_ROW + s;
        vec4 t1 = row_texel(row, 1), t4 = row_texel(row, 4), t5 = row_texel(row, 5);
        float axis = max(dot(hit.shaded, t1.xyz), 0.0);
        if (lit_held || t4.w < 0.0 || t5.w > DOME_DIAMETER || axis <= 0.0 || dot(hit.n, t1.xyz) <= 0.0)
            continue;
        direct += t4.rgb * axis * through_by(origin, t1.xyz, SUN_REACH, -1, 0xffffffffu, RT_MASK_SUN);
    }
    if (!found && real_sky())
        indirect = sky_light_facing(hit.shaded);
    vec3 radiance = hit.emission + hit.glow + hit.albedo * (direct + indirect);
    return any(isnan(radiance)) || any(isinf(radiance)) ? vec3(0.0) : radiance;
}

// (GUIDES: specular_main's direct specular (rgb, a 1 where the pixel has a specular lobe), indirect specular (rgb, a
// its hit distance: GUIDE_FAR where the reflection is the environment's, a miss or a lobe too rough to trace; 0 no
// lobe))
vec4 guide_specular_direct = vec4(0.0), guide_specular_indirect = vec4(0.0);

// GLASS (at a forward glass draw, xgpu_vulkan_lt_indirect_glass): the reflection of the glass drawn at the pixel,
// from its own surface. The glass's layer (bound at guides: xgpu_spirv.c's glass_layer_words) holds its world point
// (xyz, float bits; all 0 no glass) and the very vector Halo looks its reflection's cube map up by (w, octahedral: its
// bump map's ripples in it), so the ray is the one the glass reflects along, a mirror's (roughness 0:
// shader_transparent_glass has no highlight, ~/dev/rt2-material-pass.md's rule): one ray, the same each frame, its
// hit lit as the opaque reflections' are (the loop below, one call site), faded at the reach as theirs. Out: rgb the
// radiance (linear), a the hit's share (the opaque reflections' coverage: 1 a hit, to 0 at the reach, 0 a miss),
// whose radiance the glass's reflection stage takes in its cube map's texel's place (xgpu_spirv.c's
// lt_reflection_texel), a miss's what the opaque reflections' misses give (nothing reflected: the loop's), never the
// cube map; Halo's mask, tint and Fresnel (the tag's perpendicular and parallel colours) after it, as classic
vec4 specular_main(ivec2 pixel)
{
    vec3 p, n, shaded;
    uint owner;
    bool glass = (pass.control.w & GLASS) != 0;
    vec3 glass_ray = vec3(0.0);
    if (glass)
    {
        uvec4 words = texelFetch(guides, pixel, 0);
        if (words.x == 0u && words.y == 0u && words.z == 0u)
            return vec4(0.0);
        p = uintBitsToFloat(words.xyz);
        glass_ray = unfold(unpackSnorm2x16(words.w));
        // (the ray off the glass along itself: the glass is not in the scene, what is behind it is)
        n = glass_ray;
        owner = 0u;
    }
    else if (!surface_at(pixel, p, n, shaded, owner))
        return vec4(0.0, 0.0, 0.0, -1.0);
    vec3 v = normalize(pass.camera[0].xyz - p), normal = n, shine = vec3(0.0);
    float roughness = 0.0, alpha = 1.0e-3;
    // (SAMPLED: the lobe sampled at every roughness, one ray, the hit lit as every other's; the lights' shine
    // (direct_specular: the flashlight, the dynamic lights, the narrow suns) and the rays' (emitters, lit surfaces,
    // the sky map) sample disjoint lights, so each estimator's MIS weight is 1 on its own (the balance heuristic,
    // the other's pdf 0), the same lobe (alpha) in both)
    bool sampled = !glass && (pass.control.w & SAMPLED) != 0;
    if (!glass)
    {
        uint material = texelFetch(guides, pixel, 0).z;
        // (the structure's and the pre-pass's models' alike: each reads the pass's reflection at its own pixel, as it
        // reads its diffuse light there, xgpu_spirv.c's lt_reflection_traced, the first-person weapon among them; a
        // model the pre-pass did not draw (a forward receiver: a blended pass) traces its own mirror ray)
        if (((material >> 24) & 255u) == 0u)
            return vec4(0.0, 0.0, 0.0, -1.0);
        uint byte = (material >> 16) & 255u;
        normal = dot(shaded, v) > 0.0 ? shaded : n;
        // (only where the surface has a specular lobe. The first-person weapon is not in the scene, so the eye's ray
        // finds the world behind it, not the weapon: its lobe is its guides' (the cube flag above), its strength the
        // material pass's specular albedo, which the compose applies, M3)
        float derived = -1.0;
        if (!first_person(owner) &&
            !(reflection_strength(pixel, owner, p, max(dot(normal, v), 0.0), byte == 255u, derived) > 0.0))
            return vec4(0.0, 0.0, 0.0, -1.0);
        // (the roughness: the guides' (the material pass's: its .orm.png's, else its shader's data's, the bump's spread
        // in), else its shader's data's at the hit (the same functions), else none known: no lobe, 1)
        roughness = byte != 255u ? float(byte) / 255.0 : derived >= 0.0 ? derived : 1.0;
        uint hs = seed(pixel, 17u);
        // (the lobe widened by how much the shaded normal turns within the pixel (its neighbours' in the guides): a
        // bump map finer than a far pixel, grazing sand, gave a sun's highlight pixel by pixel that crawled as the eye
        // moved, a hatch; the normal's variance there added to alpha^2, Kaplanyan et al.'s specular antialiasing, at
        // most 0.18)
        float alpha2 = roughness * roughness * roughness * roughness;
        {
            vec3 nx = unfold(unpackSnorm2x16(texelFetch(guides, min(pixel + ivec2(1, 0), pass.corners.zw - 1), 0).x));
            vec3 ny = unfold(unpackSnorm2x16(texelFetch(guides, min(pixel + ivec2(0, 1), pass.corners.zw - 1), 0).x));
            vec3 dx = dot(nx, nx) > 0.5 ? nx - normal : vec3(0.0), dy = dot(ny, ny) > 0.5 ? ny - normal : vec3(0.0);
            // (the bump map's own spread within the pixel, Toksvig's, is in the roughness already: lt/material.glsl's
            // environment_roughness; no more than 0.5)
            alpha2 += min(0.5 * (dot(dx, dx) + dot(dy, dy)), 0.5);
        }
        alpha = max(sqrt(alpha2), 1.0e-3);
        shine = direct_specular(p, n, normal, v, alpha, int(owner), pixel, hs);
        guide_specular_direct = vec4(shine, 1.0);
        guide_specular_indirect = vec4(0.0, 0.0, 0.0, GUIDE_FAR);
        // (our denoiser's rough lobe: no ray, the cube map for the scene (a miss) and the lights' shine)
        if ((roughness > ROUGH_TRACED && !sampled) || (pass.control.w & SHINE_ONLY) != 0)
            return vec4(shine, 0.0);
    }
    // (a surface this smooth, Halo's own without a roughness map among them: its mirror ray, the same each frame,
    // no noise; its texture's level prefilters the hit)
    // (BOUNCE_FIRST rays where the history starts again, the bounce's rule: a sampled lobe's first frame as good as
    // a few)
    // (lit live: every reflection its mirror ray, its texture's level prefiltering the hit, as Halo's own cube maps
    // are a mirror lookup of a prefiltered map: a lobe sampled a ray a frame over the live sun's and sky's hits, light
    // against shade, flickered past the denoiser (Blood Gulch's metal walls: 2.4% temporal against 0.7% mirrored))
    // (SAMPLED: none of these shortcuts; its one ray a pixel each frame, Ray Reconstruction's input as its guide asks)
    bool mirror = glass || (!sampled && (roughness <= MIRROR_ROUGHNESS || real_sky()));
    int rays = !mirror && !sampled && (pass.control.w & RESET) != 0 ? BOUNCE_FIRST : 1, hits = 0, escaped = 0,
        empty = 0;
    vec3 origin = ray_origin(p, n), sum = vec3(0.0);
    float distance = 0.0, share = 0.0;
    uint h = seed(pixel, 13u);
    // (the rays' cone: the pixel's footprint, widening as the pixel's own cone (a flat mirror's reflection of it) and
    // by the lobe each ray stands for: GGX's reflected directions spread about 2 alpha either side of the mirror's
    // (its half-vectors' tangent alpha, doubled by the reflection), a cone of pi (2 alpha)^2 steradians, each of the
    // rays a share; a mirror ray the whole lobe, prefiltered by its texture's level)
    vec2 cone = vec2(pixel_wide(p), pixel_angle() + cone_spread(3.14159265 * 4.0 * alpha * alpha / float(rays)));
    for (int k = 0; k < rays; k++)
    {
        // (a sampled lobe's ray: the shine's lobe, alpha, its weight G2 / G1; one under the shaded normal or into the
        // surface weighs 0, a sample of the lobe all the same)
        vec3 l = glass ? glass_ray : mirror ? reflect(-v, normal) : reflect(-v, ggx_visible_normal(v, normal, alpha,
            stratified(pixel, 9.0 + 17.0 * float(k))));
        float weight = mirror ? 1.0 : ggx_sample_weight(normal, v, l, alpha);
        if (!mirror && (weight <= 0.0 || dot(l, n) <= 0.0))
        {
            empty++;
            continue;
        }
        if (dot(l, n) <= 0.0)
            l = reflect(-v, normal);
        if (dot(l, n) <= 0.0)
            l = reflect(-v, n);
        // (every owner's: a surface sees itself, the player too; but not from the first-person weapon, which stands
        // in for the player's own third-person body and held weapon, drawn where they are: MASK_AO)
        uint mask = first_person(owner) ? MASK_AO : MASK_REFLECTIONS;
        Hit hit = trace(origin, l, SPECULAR_REACH, -1, true, mask, cone);
        // (a ray that meets nothing within the reach: the sky where it leaves the scene, sky_escaped)
        if (!hit.hit)
        {
            vec3 sky = sky_escaped(origin, l, mask) * hit.through;
            if (dot(sky, sky) > 0.0 && !(any(isnan(sky)) || any(isinf(sky))))
            {
                sum += sky * weight;
                share += 1.0;
                escaped++;
            }
            continue;
        }
        if (!hit.attributes)
            continue;
        // (the glass's: its noise-free terms, glass_hit_radiance; the opaque reflections', denoised after)
        vec3 radiance = (glass ? glass_hit_radiance(hit) : reflection_radiance(hit, pixel, 10.0 + 17.0 * float(k), h)) *
            hit.through;
        if (any(isnan(radiance)) || any(isinf(radiance)))
            radiance = vec3(0.0);
        float fade = 1.0 - smoothstep(SPECULAR_REACH * SPECULAR_FADE, SPECULAR_REACH, hit.t);
        sum += radiance * (fade * weight);
        share += fade;
        distance += hit.t;
        hits++;
    }
    if (glass)
        return vec4(sum, share);
    // (the radiance the mean of the rays that met the scene or the sky, a sampled lobe's weighing 0 among them; the
    // distance the scene's hits' mean, GUIDE_FAR where only the sky (or a weight of 0) was met (DLSS RR's sky): the
    // coverage's count, SPEC_HISTORY, keeps the share of the rays that met neither (a ray that met nothing within the
    // reach, the sky closed past it); a 0 where none met either)
    int met = hits + escaped + empty;
    float far = hits > 0 ? max(distance / float(hits), 1.0e-3) : GUIDE_FAR;
    if (met > 0)
        guide_specular_indirect = vec4(sum / float(met), far);
    return met > 0 ? vec4(sum / float(met) + shine, far) : vec4(shine, 0.0);
}

// ---------- the radiance cache's modes (lt/indirect_cache.glsl)
//
// (writers all: none in a kernel that only reads the cache, CACHE_READ_ONLY)
#ifndef CACHE_READ_ONLY

// the frame's number (xgpu_vulkan_lt_indirect.c's, from 1)
uint cache_frame()
{
    return floatBitsToUint(pass.indirect[2].x);
}

// a direction uniform over n's hemisphere
vec3 hemisphere_direction(vec3 n, vec2 xi)
{
    float z = xi.x, r = sqrt(max(1.0 - z * z, 0.0)), phi = 6.2831853 * xi.y;
    vec3 t, b;
    frame_about(n, t, b);
    return normalize(t * (r * cos(phi)) + b * (r * sin(phi)) + n * z);
}

// a direction uniform over the sphere
vec3 sphere_direction(vec2 xi)
{
    float z = 1.0 - 2.0 * xi.x, r = sqrt(max(1.0 - z * z, 0.0)), phi = 6.2831853 * xi.y;
    return vec3(r * cos(phi), r * sin(phi), z);
}

// a path's vertex: what a ray from origin along w meets (hit), and what it sends back along the ray, its layers:
// its albedo times its direct light (static, dynamic), or the dome where the ray leaves the scene; and the hit's
// direct irradiance itself, its lit layers' sample (every light: lit_static, lit_dynamic). The
// ray's cone starts wide (the footprint it leaves from), one uniform sample's share of the hemisphere
// (lt/material.glsl), density its direction's (per steradian: 1 / (2 pi) uniform over a hemisphere, 1 / (4 pi) over
// the sphere). given: no ray, the vertex is origin itself, a point in the air (air_hit: a plane facing w, a footprint
// of side wide), its direct light of the kinds hit_kinds asks for in direct and lit_static (cache_update_main's
// open-air point's own sample)
void cache_vertex(vec3 origin, vec3 w, float wide, float density, bool given, ivec2 pixel, float salt, inout uint h,
    out Hit hit, out vec3 direct, out vec3 direct_dynamic, out vec3 lit_static, out vec3 lit_dynamic)
{
    direct = direct_dynamic = lit_static = lit_dynamic = vec3(0.0);
    if (given)
        hit = air_hit(origin, w, wide);
    else
        hit = trace(origin, w, SUN_REACH, -1, false, MASK_SHADOW, vec2(wide, lobe_spread(density, 1.0)));
    if (!hit.hit)
    {
        direct = sky_light_along(w);
        return;
    }
    if (!hit.attributes)
        return;
    vec3 narrow;
    vec3 lit = hit_layers(hit, pixel, salt, h, direct_dynamic, narrow);
    // (the narrow suns in the lit layers too, so that no bounce or reflection hit traces them: hit_cached. A given
    // vertex (the open-air point) samples none (hit_kinds HIT_STATIC): the light grid's cells sample their own)
    lit_static = lit + narrow;
    lit_dynamic = direct_dynamic;
    direct = hit.albedo * (lit + narrow);
    direct_dynamic *= hit.albedo;
}

// a hit's indirect light, its layers, from the cache: its interpolated estimate (0 where it holds nothing about the
// hit) and the share of it known (coverage: the hit's own cell's)
vec3 cache_layers_at(Hit hit, out float coverage, out vec3 dynamic)
{
    dynamic = vec3(0.0);
    coverage = 0.0;
    if (!hit.hit || !hit.attributes)
        return vec3(0.0);
    return cache_covered_layers(hit.p, hit.n, coverage, dynamic);
}

// CACHE_UPDATE's texel: one path's part (two texels a path, each its own thread: below CACHE_PATH_SIDE rows the
// open-air vertex, above them the surface path; each its own random sequence. As one thread's they were one after
// the other, the open-air vertex's hit lit before the surface path began: 65,536 threads at 255 registers, 9% of the
// 4090's warps busy). One path. Its first vertex v0 a pixel of its stratum of the view (the strata CACHE_PATH_SIDE
// on a side, a pixel of each at random each frame), the structure's or an object's (the cache holds both: every
// secondary hit reads it, hit_cached); one ray from it (drawn by its reflectance, below) to v1; from v1 one more
// (uniform over its hemisphere) to v2. An object's samples are marked moved. v1's sample, what v2 sends back (its direct light and the cache's
// light there), into v1's entries; v0's, what v1 sends back (its direct light and its indirect: the cache's where it
// holds it, by chance the rest v1's own traced sample from v2), into v0's; v1's direct irradiance (its next-event
// samples, already taken for v0's sample) into v1's lit layers with its own. A sample is marked moved where its path
// met an object (it may move). Before them the open-air vertex (lt/indirect_cache.glsl's open-air entries): a point
// on the pixel's eye ray in front of what it shows (the sky: as far as the far clip), one ray uniform over its sphere
// ending at its hit's light as v1's sample does (the hit's direct light and the cache there), the dome where it
// leaves, and with it the point's own static direct light (one plane facing a uniform normal, the light grid's own
// estimator: a given vertex, hit_kinds HIT_STATIC), into its open-air entries. The vertices are one loop's, one
// cache_vertex call (its hit's direct light the pass's heaviest code: one copy of it for the shader compiler,
// ~/dev/rt2-compile-fix.md)
void cache_update_main(ivec2 texel)
{
    // (its role: the draw's rows CACHE_PATH_SIDE to twice it the surface paths, below them the open-air vertices, a
    // stratum's two at the same pixel)
    bool air_role = texel.y < CACHE_PATH_SIDE;
    // (its turn among the rotated paths: the draw's 8x8 tiles over DYNAMIC_FRAMES frames, so a stratum's path whose
    // first entry is settled is drawn at least once within the dynamic layer's history, the window the cache already
    // keeps an entry's changing light in)
    bool turn = rotation_turn(texel, CACHE_PATH_SIDE, uint(DYNAMIC_FRAMES));
    if (!air_role)
        texel.y -= CACHE_PATH_SIDE;
    uint h = seed(texel, 29u);
    vec2 low = vec2(pass.corners.xy), size = vec2(pass.corners.zw) - low;
    vec2 at = low + (vec2(texel) + vec2(random(h), random(h))) * size / float(CACHE_PATH_SIDE);
    ivec2 pixel = ivec2(at);
    vec3 p0 = vec3(0.0), n0 = vec3(0.0, 0.0, 1.0), shaded = n0;
    uint owner = 0u;
    bool surface = !air_role && surface_at(pixel, p0, n0, shaded, owner) && !first_person(owner);
    // (the paths split between two kernels where the light store is shown (its header names its mesh): the surface
    // paths from the still world's pixels (owner 0: the structure and the scenery that never moves) this one's with
    // STORE_PATHS, whose hits' static light is the store's; the open-air ones and the objects' the other's, as before.
    // Two draws, each its own kernel (~/dev/rt2-nsight-findings.md's compiler cliff, rule 1): no mode switch inside
    // either)
    // (and the unified light the pass's: that kernel has no other, lt/di.glsl's di_hit_on)
#if defined(STORE_PATHS) || defined(STORE_SPLIT)
    bool stored_paths = table.words[STORE_HEADER] != 0u && table.words[STORE_HEADER + 1u] != 0u &&
        (pass.di.x & DI_ON) != 0;
#endif
#ifdef STORE_PATHS
    if (air_role || !surface || owner != 0u || !stored_paths)
        return;
#elif defined(STORE_SPLIT)
    // (STORE_SPLIT: the others' kernel where the store is on; off, the kernel is as before it)
    if (surface && owner == 0u && stored_paths)
        surface = false;
#endif
    // (the open-air point: at a view distance z uniform in log z from the near clip to what the pixel shows, less the
    // rays' lift off it (the light grid's own cut, grid_main): the open-air cells' side grows as z, so each cell along
    // the ray takes an equal share, as the grid's slices do)
    vec3 air = vec3(0.0);
    bool open = false;
    if (air_role)
    {
        uvec4 words = texelFetch(inputs, pixel, 0);
        float near = max(pass.camera[0].w, 1.0e-4), far = max(pass.camera[1].w, 2.0 * near);
        vec2 screen = (at - low) / size * 2.0 - 1.0;
        vec3 ray = pass.camera[1].xyz + pass.camera[2].xyz * screen.x + pass.camera[3].xyz * screen.y;
        float end = far;
        if ((words.y & INPUT_PRESENT) != 0u)
        {
            float drawn = uintBitsToFloat(words.z);
            end = max(drawn - ray_lift(pass.camera[0].xyz + ray / length(ray) * drawn), 0.0) / length(ray);
        }
        float u = random(h);
        if (end > near)
        {
            open = true;
            air = pass.camera[0].xyz + ray * (near * pow(end / near, u));
        }
    }
    if (!surface && !open)
        return;
    // (out of its turn, the path is drawn only where the entry its first vertex writes may change or is not known yet
    // (the rotation above): an object's (it may move), a dynamic light in reach, the entry not settled. Settled: as
    // many static samples as the dynamic layer's whole history holds (DYNAMIC_FRAMES), the count the cache already
    // takes as an entry's estimate of a light)
    if (!turn)
    {
        vec3 first = surface ? p0 : air;
        int level = int(floor(surface ? cache_level(first) : cache_volume_level(first)));
        int entry = cache_entry(ivec3(floor(first / exp2(float(level)))), level,
            surface ? cache_face_of(n0) : CACHE_VOLUME);
        if (!(surface && owner != 0u) && !dynamic_lights_reach(first) &&
            cache_entry_settled(entry, DYNAMIC_FRAMES, cache_frame(), uint(DYNAMIC_FRAMES)))
            return;
    }
    // (the surface path's draws its own sequence's, apart from the open-air vertex's: the two are independent)
    if (!air_role)
        h = seed(texel, 31u);
    vec3 w0 = vec3(0.0);
    float density0 = 1.0;
    bool under = false;
    if (surface)
    {
        // (v0's direction drawn from its surface's own reflectance, one-sample MIS over two techniques (Veach 1997's
        // balance heuristic: the sample over the mixture's density): uniform over the hemisphere (the irradiance's
        // estimator) and, where the pixel has a specular lobe, its GGX lobe's visible normals (Heitz 2018, as the
        // reflections draw theirs), each chosen by its share of the light the pixel reflects (the specular albedo against
        // the diffuse, at this view). Unbiased for any shares; these put the update's paths where the pixel's own rays go,
        // so the cells its reflection meets are cells the update meets)
        vec3 v = normalize(pass.camera[0].xyz - p0), normal = dot(shaded, v) > 0.0 ? shaded : n0;
        float specular_share = 0.0, alpha = 1.0;
        uint material = texelFetch(guides, pixel, 0).z;
        if (((material >> 24) & 255u) != 0u)
        {
            float derived = -1.0;
            uint byte = (material >> 16) & 255u;
            float specular = reflection_strength(pixel, owner, p0, max(dot(normal, v), 0.0), byte == 255u, derived);
            // (the diffuse albedo there: the pixel's own surface, the material pass's where it drew it, else the eye's
            // ray's segment about p0)
            vec3 drawn_diffuse, drawn_specular;
            float diffuse;
            if (drawn_material(pixel, drawn_diffuse, drawn_specular))
                diffuse = luminance_of(drawn_diffuse);
            else
            {
                Hit seen = trace(p0 + v * 2.0 * ray_lift(p0), -v, 4.0 * ray_lift(p0), -1, false, MASK_REFLECTIONS,
                    vec2(pixel_wide(p0), pixel_angle()));
                diffuse = seen.hit && seen.attributes ? luminance_of(seen.albedo) : 0.0;
            }
            float roughness = byte != 255u ? float(byte) / 255.0 : derived >= 0.0 ? derived : 1.0;
            alpha = max(roughness * roughness, 1.0e-3);
            specular_share = specular + diffuse > 0.0 ? specular / (specular + diffuse) : 0.0;
        }
        w0 = random(h) < specular_share ? reflect(-v, ggx_visible_normal(v, normal, alpha, vec2(random(h),
            random(h)))) : hemisphere_direction(n0, vec2(random(h), random(h)));
        // (the mixture's density at w0, per steradian; v0's sample is 1 / it: 2 pi where uniform alone)
        density0 = (1.0 - specular_share) / 6.2831853 + specular_share * ggx_visible_density(normal, v, w0, alpha);
        // (a lobe's direction under the surface: a sample of nothing, counted: the loop's first write, vertex -1)
        under = dot(w0, n0) <= 0.0;
        if (under)
            surface = false;
    }
    // (what the path carries from one step to the next is live across the next step's trace and its hit's lights,
    // the kernel's heaviest code: the fewer values, the fewer registers (~/dev/rt2-nsight-findings.md, "the compiler
    // cliff"). A thread is the open-air vertex's or the surface path's, never both (air_role: open only for the one,
    // surface only for the other), so their values share these. p0 the path's first point (the surface's, or the
    // open-air point), face0 its face; v1's point p1 and its face face1, its albedo1 and through1, its lit layers
    // lit1_static and lit1_dynamic (the light it sends back of itself is albedo1 times them: cache_vertex's direct,
    // the same product), k1 its cosine toward v2's ray (2 cos: one uniform direction's irradiance over pi). The
    // open-air thread's given step's light (its point's static direct irradiance over pi) in lit1_static and its
    // plane's normal in p1, for its ray's step)
    if (air_role)
        p0 = air;
    uint face0 = cache_face_of(n0), face1 = 0u;
    vec3 p1 = vec3(0.0), albedo1 = vec3(0.0), through1 = vec3(1.0), lit1_static = vec3(0.0), lit1_dynamic = vec3(0.0);
    float k1 = 0.0;
    // (an object's samples are marked moved: its entries' history the dynamic layer's, as it may move)
    bool moved = owner != 0u, moved1 = false;
    float coverage = 0.0;
    vec3 indirect = vec3(0.0), indirect_dynamic = vec3(0.0);
    vec3 origin = surface ? ray_origin(p0, n0) : p0, w = w0;
    float wide = surface ? pixel_wide(p0) : 0.0, salt = 41.0, density = 1.0 / 6.2831853;
    // (each step one vertex's ray, its hit's light and the cache's there, then at most one sample written, in the
    // order the path makes them: vertex -1 v0's sample of nothing (under), 0 the open-air one's (two steps: first its
    // point's own static direct light, given, then its ray), 1 v0's where v1 is no surface, 2 v1's, 3 (no ray) v0's.
    // One call of each (cache_vertex, cache_layers_at, cache_write_cells) for the shader compiler: each was inlined
    // where it was called, and the registers a kernel takes are its whole code's most)
    bool air_lit = open, given = false;
    for (int vertex = under ? -1 : open ? 0 : 1; vertex <= 3; vertex += given ? 0 : 1)
    {
        given = vertex == 0 && air_lit;
        if (given)
            air_lit = false;
        if (vertex == 0)
        {
            // (the open-air vertex's ray: from a point, no width where it leaves; its given step's plane: facing a
            // normal uniform over the sphere (as the grid's own sample, grid_main), its footprint the open-air cell's
            // side at the point's level (what an entry's sample stands for: lt/di.glsl's di_footprint), the static
            // lights alone (hit_kinds: the dynamic lights and the narrow suns stay each grid cell's own))
            origin = p0;
            w = sphere_direction(vec2(random(h), random(h)));
            wide = given ? exp2(floor(cache_volume_level(p0))) : 0.0;
            density = 1.0 / (4.0 * 3.14159265);
            salt = given ? 53.0 : 47.0;
        }
        Hit hit;
        hit.hit = hit.attributes = false;
        vec3 s = vec3(0.0), d = vec3(0.0), ls = vec3(0.0), ld = vec3(0.0), cs = vec3(0.0), cd = vec3(0.0);
        float c = 0.0;
        if (vertex >= 0 && vertex <= 2)
        {
            HIT_KINDS_SET(given ? HIT_STATIC : HIT_ALL);
            cache_vertex(origin, w, wide, density, given, pixel, salt, h, hit, s, d, ls, ld);
            HIT_KINDS_SET(HIT_ALL);
#ifdef STORE_PATHS
            // (the light store's paths: the hit's static light whole, the store's where it holds the hit, else the
            // cache's static layers there (its lit and its indirect: the light that kernel's paths sample); its
            // dynamic lights sampled (cache_vertex, hit_kinds HIT_DYNAMIC), the cache's dynamic indirect with them)
            if (hit.hit && hit.attributes)
            {
                vec3 kept, dynamic_lit;
                bool held;
                vec3 cached = cache_query_parts(hit.p, hit.n, cd, dynamic_lit, held);
                if (!store_read(hit, kept))
                    kept = cached;
                s = hit.albedo * kept;
                cs = vec3(0.0);
                c = 1.0;
            }
#else
            // (the cache's light at the hit: none where it is no surface, or no ray)
            if (!given)
                cs = cache_layers_at(hit, c, cd);
#endif
        }
        // (the sample this step writes: at wp, its face's (wface) entries or the open-air ones (volume))
        bool write = false, volume = false, done = false, wmoved = false, wlit = false;
        vec3 wp = p0, ww = w0, wl = vec3(0.0), wd = vec3(0.0), wls = vec3(0.0), wld = vec3(0.0);
        vec3 wx = vec3(0.0), wxn = vec3(0.0);
        uint wface = face0;
        float weight = 1.0 / density0;
        if (given)
        {
            // (the open-air point's static direct irradiance over pi on its plane, written with its ray's sample)
            lit1_static = s;
            p1 = w;
        }
        else if (vertex == -1)
        {
            // (v0 has no ray to trace on: the surface path ends here)
            write = done = true;
            wmoved = owner != 0u;
            weight = 1.0;
        }
        else if (vertex == 0)
        {
            // (the path ends at the hit, as v2's: its direct light and the cache's light there, whole)
            vec3 l = (s + hit.albedo * cs) * hit.through, l_dynamic = (d + hit.albedo * cd) * hit.through;
            write = volume = wlit = done = true;
            ww = w;
            wl = l;
            wd = l_dynamic;
            wmoved = hit.hit && hit.owner > 0;
            // (the lit layer: the dome's share and the point's static direct light, the fog's reference light's
            // parts the cache holds (grid_main's sky); the moments: with the ray's, the direct light's own
            // (cache_write_cells' extra, by the same weight))
            wls = (hit.hit ? vec3(0.0) : l) + lit1_static;
            wx = lit1_static;
            wxn = p1;
            weight = 4.0 * 3.14159265;
        }
        else if (vertex == 1)
        {
            moved1 = hit.hit && hit.owner > 0;
            moved = moved || moved1;
            if (!hit.hit || !hit.attributes)
            {
                write = done = true;
                wl = s * hit.through;
                wd = d * hit.through;
                wmoved = moved;
            }
            else
            {
                p1 = hit.p;
                face1 = cache_face_of(hit.n);
                albedo1 = hit.albedo;
                through1 = hit.through;
                lit1_static = ls;
                lit1_dynamic = ld;
                // (v1's indirect irradiance over pi: the cache's where it holds it)
                coverage = c;
                indirect = cs;
                indirect_dynamic = cd;
                // (v2: from v1, on the structure or an object)
                w = hemisphere_direction(hit.n, vec2(random(h), random(h)));
                k1 = 2.0 * max(dot(w, hit.n), 0.0);
                origin = hit.p + hit.n * ray_lift(hit.p);
                wide = hit.wide;
                salt = 43.0;
#ifdef STORE_PATHS
                // (the store's paths end at v1: its static light whole in the store, its dynamic indirect the cache's
                // there, which reads itself, as v2's does; v0's sample next, no v2: b30 1814 the store's paths 0.86
                // to 0.42 ms)
                vertex = 2;
#endif
            }
        }
        else if (vertex == 2)
        {
            // (the path ends at v2: the cache's estimate there, whatever share of it is known: an entry not yet known
            // is unknown, not dark; scaled by that share, each bounce lost it again and the cache held one bounce)
            vec3 l2 = (s + hit.albedo * cs) * hit.through, l2_dynamic = (d + hit.albedo * cd) * hit.through;
            bool moved2 = (hit.hit && hit.owner > 0) || moved1;
#ifdef STORE_PATHS
            // (the lit layers' sample: none from the store's paths, which sample the dynamic lights alone; the
            // other kernel's paths feed them)
            write = true;
#else
            write = wlit = true;
#endif
            wp = p1;
            wface = face1;
            ww = w;
            wl = l2;
            wd = l2_dynamic;
            wmoved = moved2;
            wls = lit1_static;
            wld = lit1_dynamic;
            weight = 6.2831853;
            // (the rest of the cache's share: v1's traced sample, the irradiance over pi of one uniform direction
            // 2 cos L)
            if (coverage < 1.0 && random(h) >= coverage)
            {
                indirect = l2 * k1;
                indirect_dynamic = l2_dynamic * k1;
                moved = moved || moved2;
            }
        }
        else
        {
            // (v0's: what v1 sends back, its own light and its indirect by its albedo, through)
            write = true;
            wl = (albedo1 * lit1_static + albedo1 * indirect) * through1;
            wd = (albedo1 * lit1_dynamic + albedo1 * indirect_dynamic) * through1;
            wmoved = moved;
        }
        if (write)
            cache_write_cells(wp, int(floor(volume ? cache_volume_level(wp) : cache_level(wp))),
                volume ? CACHE_VOLUME : wface, ww, wl, wd, wx, wxn, wmoved, wlit, wls, wld, weight);
        if (done)
            return;
    }
}

vec3 cache_vec3(int entry, uint word)
{
    return vec3(uintBitsToFloat(rcache.words[cache_word(entry, word)]),
        uintBitsToFloat(rcache.words[cache_word(entry, word + 1u)]),
        uintBitsToFloat(rcache.words[cache_word(entry, word + 2u)]));
}

// one layer's merge: its moments (halves) and count, this frame's sums of n samples, at most cap samples kept; the
// share of the merge the old mean kept
float cache_merge(int entry, uint layer, uint count_word, uint sums, float n, float cap)
{
    uint count_at = cache_word(entry, count_word);
    float count = uintBitsToFloat(rcache.words[count_at]);
    float total = max(min(count + n, cap), n), kept = total - n;
    for (int c = 0; c < 3; c++)
    {
        uint at = cache_word(entry, layer + 2u * uint(c)), s = cache_word(entry, sums + 4u * uint(c));
        vec2 a = unpackHalf2x16(rcache.words[at]), b = unpackHalf2x16(rcache.words[at + 1u]);
        vec4 m = vec4(a, b), sum = vec4(uintBitsToFloat(rcache.words[s]), uintBitsToFloat(rcache.words[s + 1u]),
            uintBitsToFloat(rcache.words[s + 2u]), uintBitsToFloat(rcache.words[s + 3u]));
        m = (m * kept + sum) / total;
        rcache.words[at] = packHalf2x16(m.xy);
        rcache.words[at + 1u] = packHalf2x16(m.zw);
        for (uint k = 0u; k < 4u; k++)
            rcache.words[s + k] = 0u;
    }
    rcache.words[count_at] = floatBitsToUint(total);
    return kept / total;
}

// one lit layer's merge (lt/indirect_cache.glsl's lit layers: a mean a channel), as cache_merge's
void cache_merge_lit(int entry, uint layer, uint count_word, uint sums, float n, float cap)
{
    uint count_at = cache_word(entry, count_word), at = cache_word(entry, layer);
    float count = uintBitsToFloat(rcache.words[count_at]);
    float total = max(min(count + n, cap), n), kept = total - n;
    vec3 m = vec3(unpackHalf2x16(rcache.words[at]), unpackHalf2x16(rcache.words[at + 1u]).x);
    vec3 sum = cache_vec3(entry, sums);
    m = (m * kept + sum) / total;
    rcache.words[at] = packHalf2x16(m.xy);
    rcache.words[at + 1u] = packHalf2x16(vec2(m.z, 0.0));
    for (uint k = 0u; k < 3u; k++)
        rcache.words[cache_word(entry, sums + k)] = 0u;
    rcache.words[count_at] = floatBitsToUint(total);
}

// a layer let go of (its moments and count)
void cache_layer_clear(int entry, uint layer, uint count_word, uint words)
{
    for (uint k = 0u; k < words; k++)
        rcache.words[cache_word(entry, layer + k)] = 0u;
    rcache.words[cache_word(entry, count_word)] = 0u;
}

// CACHE_RESOLVE's texel: a bucket's entries, each its frame's samples merged into its layers (lt/indirect_cache.glsl's
// rules); room made where the bucket overflowed: for each key that found none (its bit in the bucket's word:
// cache_claim), the entry longest unwritten (none written this frame) let go of, the first such slot on a tie. (A
// cell's faces share its bucket (cache_bucket_hash); each face had its own, where an overflow freed one slot for the
// one key that found none. One slot a key keeps that: each new face gets its room the next frame, as before. With
// one key it is the entry let go of before. Two keys' bits meet one time in 32: one slot the fewer, the second key's
// room a frame later)
void cache_resolve_main(ivec2 texel)
{
    uint bucket = uint(texel.x) + uint(texel.y) * uint(CACHE_PATH_SIDE);
    if (bucket >= CACHE_BUCKETS)
        return;
    uint frame = cache_frame(), overflow = rcache.words[bucket];
    rcache.words[bucket] = 0u;
    // (the unwritten entries' slots (bits) and ages)
    uint unwritten = 0u, ages[CACHE_BUCKET];
    for (uint i = 0u; i < CACHE_BUCKET; i++)
    {
        ages[i] = 0u;
        int entry = int(bucket * CACHE_BUCKET + i);
        if (rcache.words[CACHE_KEYS + uint(entry)] == 0u)
            continue;
        float n = uintBitsToFloat(rcache.words[cache_word(entry, E_SUM_COUNT)]);
        uint stamp = rcache.words[cache_word(entry, E_STAMP)];
        vec3 middle = cache_vec3(entry, E_MIDDLE), middle_of_samples = cache_vec3(entry, E_CENTROID);
        bool held = uintBitsToFloat(rcache.words[cache_word(entry, E_STATIC_COUNT)]) > 0.0;
        // (the keys: the level's light sources' for the static layer; the lights about the entry for the dynamic, at
        // its samples' centroid (its middle before it has one): a function of the entry, not of this frame's samples)
        uint hashes = rcache.words[cache_word(entry, E_HASHES)];
        uint static_key = (static_lights_hash() & 0xFFFFu) | 1u;
        uint dynamic_key = (lights_hash(cell_lights(held ? middle_of_samples : middle)) & 0xFFFFu) | 1u;
        if ((hashes & 0xFFFFu) != static_key)
        {
            cache_layer_clear(entry, E_STATIC, E_STATIC_COUNT, 6u);
            cache_layer_clear(entry, E_LIT_STATIC, E_LIT_STATIC_COUNT, 2u);
        }
        // (the dynamic layer let go of where its lights changed, or no sample came for as long as its history after the
        // rotation's turn it was owed (cache_update_main: once in DYNAMIC_FRAMES frames): its light is of the past)
        if ((hashes >> 16) != dynamic_key || (n <= 0.0 && frame - stamp > 2u * uint(DYNAMIC_FRAMES)))
        {
            cache_layer_clear(entry, E_DYNAMIC, E_DYNAMIC_COUNT, 6u);
            cache_layer_clear(entry, E_LIT_DYNAMIC, E_LIT_DYNAMIC_COUNT, 2u);
        }
        rcache.words[cache_word(entry, E_HASHES)] = static_key | (dynamic_key << 16);
        ages[i] = frame - stamp;
        if (n <= 0.0)
        {
            unwritten |= 1u << i;
            continue;
        }
        // (a sample met a movable object: the static layer's history the dynamic's while that lasts, so a door that
        // opens or a vehicle that drives off is let through as fast as a dynamic light's change)
        if (rcache.words[cache_word(entry, E_SUM_MOVED)] != 0u)
            rcache.words[cache_word(entry, E_MOVED)] = frame;
        rcache.words[cache_word(entry, E_SUM_MOVED)] = 0u;
        uint moved = rcache.words[cache_word(entry, E_MOVED)];
        bool movable = moved != 0u && frame - moved < uint(DYNAMIC_FRAMES);
        vec3 offset = cache_vec3(entry, E_SUM_OFFSET);
        // (DYNAMIC_FRAMES frames' worth of samples: this frame's n came over the frames since the entry's last
        // samples (its age: 1 where written every frame, the rotation's period where only in its turn), so a frame's
        // worth is n / age. Where the age passes the history, the new samples alone are kept)
        float worth = DYNAMIC_FRAMES / float(max(frame - stamp, 1u));
        float keep = cache_merge(entry, E_STATIC, E_STATIC_COUNT, E_SUM_STATIC, n,
            movable ? worth * n : STATIC_COUNT);
        cache_merge(entry, E_DYNAMIC, E_DYNAMIC_COUNT, E_SUM_DYNAMIC, n, worth * n);
        // (the lit layers: their own samples, the same caps by their count)
        float lit_n = uintBitsToFloat(rcache.words[cache_word(entry, E_SUM_LIT_COUNT)]);
        if (lit_n > 0.0)
        {
            cache_merge_lit(entry, E_LIT_STATIC, E_LIT_STATIC_COUNT, E_SUM_LIT_STATIC, lit_n,
                movable ? worth * lit_n : STATIC_COUNT);
            cache_merge_lit(entry, E_LIT_DYNAMIC, E_LIT_DYNAMIC_COUNT, E_SUM_LIT_DYNAMIC, lit_n, worth * lit_n);
        }
        rcache.words[cache_word(entry, E_SUM_LIT_COUNT)] = 0u;
        // (the centroid by the static layer's counts: where its samples were)
        vec3 fresh = middle + offset / n;
        middle_of_samples = held ? mix(fresh, middle_of_samples, keep) : fresh;
        for (uint k = 0u; k < 3u; k++)
        {
            rcache.words[cache_word(entry, E_CENTROID + k)] = floatBitsToUint(middle_of_samples[k]);
            rcache.words[cache_word(entry, E_SUM_OFFSET + k)] = 0u;
        }
        rcache.words[cache_word(entry, E_SUM_COUNT)] = 0u;
        rcache.words[cache_word(entry, E_STAMP)] = frame;
    }
    for (int room = bitCount(overflow); room > 0 && unwritten != 0u; room--)
    {
        int oldest = -1;
        uint oldest_age = 0u;
        for (uint i = 0u; i < CACHE_BUCKET; i++)
            if ((unwritten & (1u << i)) != 0u && (oldest < 0 || ages[i] > oldest_age))
            {
                oldest = int(i);
                oldest_age = ages[i];
            }
        unwritten &= ~(1u << uint(oldest));
        int entry = int(bucket * CACHE_BUCKET) + oldest;
        for (uint k = 0u; k < CACHE_ENTRY_WORDS; k++)
            rcache.words[cache_word(entry, k)] = 0u;
        rcache.words[CACHE_KEYS + uint(entry)] = 0u;
    }
    // (the bucket's open-air entries as the lookups now read them, into the clipmap: cache_air_write)
    for (uint i = 0u; i < CACHE_BUCKET; i++)
    {
        int entry = int(bucket * CACHE_BUCKET + i);
        if (rcache.words[CACHE_KEYS + uint(entry)] != 0u)
            cache_air_write(entry);
    }
}

// CACHE_KEEP's texel: a bucket copied into the buffer's kept half, or (with RESET) back from it (the workbench's
// checkpoint, xgpu_vulkan_lt.c's: the cache is the pass's frame-to-frame state too)
void cache_copy_main(ivec2 texel, bool keep)
{
    uint bucket = uint(texel.x) + uint(texel.y) * uint(CACHE_PATH_SIDE);
    if (bucket >= CACHE_BUCKETS)
        return;
    uint from = keep ? 0u : CACHE_WORDS, to = keep ? CACHE_WORDS : 0u;
    rcache.words[to + bucket] = rcache.words[from + bucket];
    for (uint i = 0u; i < CACHE_BUCKET; i++)
    {
        uint entry = bucket * CACHE_BUCKET + i, first = CACHE_DATA + entry * CACHE_ENTRY_WORDS;
        rcache.words[to + CACHE_KEYS + entry] = rcache.words[from + CACHE_KEYS + entry];
        for (uint k = 0u; k < CACHE_ENTRY_WORDS; k++)
            rcache.words[to + first + k] = rcache.words[from + first + k];
    }
}

// CACHE_CLEAR's texel: a bucket let go of (the cache started again: a new level, a cut, a replay from its start)
void cache_clear_main(ivec2 texel)
{
    uint bucket = uint(texel.x) + uint(texel.y) * uint(CACHE_PATH_SIDE);
    if (bucket >= CACHE_BUCKETS)
        return;
    rcache.words[bucket] = 0u;
    for (uint i = 0u; i < CACHE_BUCKET; i++)
    {
        int entry = int(bucket * CACHE_BUCKET + i);
        rcache.words[CACHE_KEYS + uint(entry)] = 0u;
        for (uint k = 0u; k < CACHE_ENTRY_WORDS; k++)
            rcache.words[cache_word(entry, k)] = 0u;
    }
    cache_air_clear(bucket);
}
#endif

// the bounce's samples about pixel on its surface (the 5x5 blocks about its own, Gaussian, 3 pixels; each block's traced pixel within a
// few pixels, the same owner, its normal within 25 degrees and its point on this pixel's plane)
vec3 upsampled(ivec2 pixel, vec3 p, vec3 n, uint owner)
{
    ivec2 size = ivec2(pass.indirect[0].xy), middle = pixel / 2;
    int phase = int(pass.indirect[1].y);
    float distance = length(p - pass.camera[0].xyz), weights = 0.0;
    vec3 sum = vec3(0.0);
    for (int k = 0; k < 25; k++)
    {
        ivec2 block = middle + ivec2(k % 5 - 2, k / 5 - 2);
        if (any(lessThan(block, ivec2(0))) || any(greaterThanEqual(block, size)))
            continue;
        vec4 s = texelFetch(reservoirs, block, 0);
        if (s.a < 0.5)
            continue;
        int which = int(floor((s.a - 1.0) / 1024.0));
        ivec2 at = block * 2 + block_pixel(block, phase + which);
        // (its inputs alone: the guides' shaded normal is not tested)
        uvec4 words = texelFetch(inputs, at, 0);
        if ((words.y & INPUT_PRESENT) == 0u || words.w != owner || dot(unfold(unpackSnorm2x16(words.x)), n) < 0.906)
            continue;
        vec3 q = pixel_point(at, words);
        if (abs(dot(q - p, n)) > 0.02 * distance)
            continue;
        vec2 off = vec2(at - pixel);
        float w = exp(-dot(off, off) * (1.0 / 18.0));
        sum += w * s.rgb;
        weights += w;
    }
    return weights > 0.0 ? sum / weights : vec3(0.0);
}

// ---------- ReSTIR GI (RESTIR: the bounce for DLSS Ray Reconstruction, at every pixel)
//
// Ouyang et al. 2021, "ReSTIR GI", and NVIDIA's RTXDI GI. A pixel's reservoir holds one bounce sample: the point x
// a cosine ray from the pixel's surface met (its geometric normal toward the ray, its outgoing radiance L: hit_path's
// whole path, which ends in the radiance cache's full radiance), or, lit live, a direction that left the scene (the
// dome's L). Its unbiased contribution weight W, its confidence M, the light-id hash of its receiver.
//
// The integrand (the pass's units, irradiance over pi) at a receiver p (geometric normal n, shaded normal s) is
// f(x) = L max(s.w, 0) [n.w > 0] cos_x / (pi d^2) in AREA measure on the sample points (w toward x, d its distance,
// cos_x its normal's cosine toward p; a direction's: cos_x / d^2 = 1, solid angle). Reusing a sample at another
// receiver keeps its point (the reconnection shift), the identity in area measure: the shift's Jacobian (Ouyang's
// eq. 11, cos ratio x distance^2 ratio) is in the targets themselves. The target is p^(x) = lum(L) max(n.w, 0)
// cos_x / (pi d^2) V(p, x): the geometric normal's cosine, so the samples a receiver can make (cosine rays about n)
// and its target's support are the same set, and a target can be evaluated at a receiver of another pixel or frame
// from its inputs alone; the bump map's cosine is in f.
//
// The bounce pass (BOUNCE | RESTIR, the whole window): the pixel's new sample (RIS over the candidates master's
// reset rule gives a pixel: BOUNCE_LIVE_FIRST / 4 and BOUNCE_FIRST / 4 where the history starts again, else 1;
// each candidate's weight lum(L) / candidates, its target over its density), then the temporal reuse: the reservoir
// the frame before kept where this surface was (lt/e1.frag's reproject, permuted as the direct light's is:
// permuted_before), its confidence at most M_CAP less the new one's, merged by pairwise MIS. Out: the reservoir
// (result and the second output); the temporal one is the next frame's history, the spatial reuse never is.
// The spatial pass (COMBINE | RESTIR): the pixel's reservoir and DI_NEIGHBOURS neighbours' within DI_REACH pixels
// on a like surface (the unified direct light's rule), merged by pairwise MIS; f W added to the direct light's sample.
//
// Pairwise MIS (Bitterli 2022, with confidence weights): the canonical reservoir c (the pixel's own) against each
// other reservoir i (k of them) as a pair, c's confidence split among the pairs (M_c / k), the pairs weighted by
// lambda_i = (M_i + M_c / k) / (M_c + sum M_j). For i's sample, m_i = lambda_i M_i p^_i / (M_i p^_i + M_c / k p^_c),
// for c's, m_c = sum_i lambda_i (M_c / k) p^_c / (M_i p^_i + M_c / k p^_c): they sum to 1 at every sample. A
// reservoir's own sample is seen from its own receiver (it was traced from there, or chosen with its visibility), so
// p^ there takes no ray. Visibility, one ray a pixel a pass at most (~/dev/rt2-speed-architecture.md's ray budget):
// - c's sample at the other receiver (in m_c) is taken as seen there, as it is from c's: the other receiver is this
//   surface's point the frame before (temporal) or a point of the same plane a few pixels off (spatial), whose view
//   of a point c's ray met differs only past an occluder's edge between them. No ray.
// - another's sample at c (the stream's weight and m_i's): temporal, one ray before the merge (a history the
//   receiver no longer sees, a mover come between, is never drawn, so the kept reservoir's own sample stays seen
//   from its receiver); spatial, the targets unshadowed and ONE ray for the merge's pick (when it is not c's own),
//   its estimate f W with that visibility in f. An unseen sample's p^_c there is 0 and so is f: drawing it with the
//   unshadowed target only spends the pick, it adds no bias (Bitterli 2022's visibility in the integrand, not the
//   target). A history whose receiver's light-id hash differs (a light came or went: master's bounce-history rule, the
// receiver's, never the sample's) is not taken. The weapon's pixels (their rays from the eye) take their own sample
// alone, in solid angle.

#define RESTIR 32
#define RESTIR_PI 3.14159265

struct GiReservoir
{
    vec3 x, normal, light;
    float w, m;
    bool sky;
    uint hash;
};

// an octahedral unit vector's coordinates (unfold's inverse)
vec2 gi_fold(vec3 v)
{
    v /= abs(v.x) + abs(v.y) + abs(v.z);
    vec2 e = v.xy;
    if (v.z < 0.0)
        e = (1.0 - abs(v.yx)) * vec2(v.x >= 0.0 ? 1.0 : -1.0, v.y >= 0.0 ? 1.0 : -1.0);
    return e;
}

// two halves in one float's bits: high a finite half in [1, 2^15) (so the float is finite and normal: its exponent
// bits are high's), low any half's bits
float gi_pack(float high, float low)
{
    return uintBitsToFloat(packHalf2x16(vec2(low, high)));
}

vec2 gi_unpack(float f)
{
    return unpackHalf2x16(floatBitsToUint(f)).yx;
}

// its two texels: a (x, W) and b (the normal's octahedral coordinates + 2 with L's r and g, M + 1 with L's b, the
// receiver's hash + 1024 for a direction)
vec4 gi_write_a(GiReservoir r)
{
    return vec4(r.x, r.w);
}

vec4 gi_write_b(GiReservoir r)
{
    vec2 o = r.sky ? vec2(0.0) : gi_fold(r.normal);
    return vec4(gi_pack(o.x + 2.0, r.light.r), gi_pack(o.y + 2.0, r.light.g), gi_pack(r.m + 1.0, r.light.b),
        float(r.hash) + (r.sky ? 1024.0 : 0.0));
}

GiReservoir gi_read(vec4 a, vec4 b)
{
    GiReservoir r;
    vec2 u = gi_unpack(b.x), v = gi_unpack(b.y), m = gi_unpack(b.z);
    r.x = a.xyz;
    r.w = a.w;
    r.light = vec3(u.y, v.y, m.y);
    r.m = m.x - 1.0;
    r.sky = b.w >= 1024.0;
    r.hash = uint(b.w) & 1023u;
    r.normal = r.sky ? vec3(0.0) : unfold(vec2(u.x, v.x) - 2.0);
    if (!(r.m > 0.0) || any(isnan(r.light)) || isnan(r.w))
    {
        r.m = 0.0;
        r.w = 0.0;
    }
    return r;
}

GiReservoir gi_none(uint hash)
{
    return GiReservoir(vec3(0.0), vec3(0.0, 0.0, 1.0), vec3(0.0), 0.0, 0.0, false, hash);
}

// the sample seen from p: its direction w, distance d, and the area measure's factor cos_x / d^2 (1 for a
// direction); false where its surface faces away from p
bool gi_geometry(GiReservoir r, vec3 p, out vec3 w, out float d, out float g)
{
    if (r.sky)
    {
        w = r.x;
        d = GUIDE_FAR;
        g = 1.0;
        return true;
    }
    vec3 v = r.x - p;
    float d2 = dot(v, v);
    d = sqrt(d2);
    w = v / max(d, 1.0e-20);
    float c = -dot(r.normal, w);
    g = c > 0.0 && d2 > 0.0 ? c / d2 : 0.0;
    return g > 0.0;
}

// a direction's share at a receiver of geometric normal n: the sky's light along it is the cosine rays' share of it
// (lt/sky.glsl's sky_cosine_share, the balance heuristic against the pixel's sky sample, lt/e1.frag's sky_direct),
// part of the integrand at that receiver; a point's 1
float gi_share(GiReservoir r, vec3 n)
{
    return r.sky ? sky_cosine_share(n, r.x) : 1.0;
}

// the target at a receiver (p, geometric normal n), unshadowed
float gi_target(GiReservoir r, vec3 p, vec3 n)
{
    vec3 w;
    float d, g;
    if (!gi_geometry(r, p, w, d, g))
        return 0.0;
    return luminance_of(r.light) * max(dot(n, w), 0.0) * g * gi_share(r, n) * (1.0 / RESTIR_PI);
}

// whether the sample is seen from the receiver (p, n, its owner's instance left out): a ray to a point lifted off
// its surface toward p, or along a direction out of the scene (SUN_REACH, as the bounce's rays that find the dome)
float gi_visible(GiReservoir r, vec3 p, vec3 n, uint owner)
{
    vec3 origin = ray_origin(p, n);
    if (r.sky)
        return visible_from(origin, r.x, SUN_REACH, int(owner), owner, owner, pixel_mask(owner));
    vec3 end = r.x + r.normal * ray_lift(r.x), v = end - origin;
    float t = length(v);
    return t > 0.0 ? visible_from(origin, v / t, t, int(owner), owner, owner, pixel_mask(owner)) : 0.0;
}

// the target with its visibility (the ray only where the rest is not 0)
float gi_target_seen(GiReservoir r, vec3 p, vec3 n, uint owner)
{
    float t = gi_target(r, p, n);
    return t > 0.0 ? t * gi_visible(r, p, n, owner) : 0.0;
}

// pairwise MIS's streaming state: the reservoir being drawn, its weights' sum, its pick's target at the canonical
// receiver, the canonical sample's weight's sum (m_c), the confidences
struct GiMerge
{
    GiReservoir pick;
    float w_sum, pick_target, m_c, m_total, m_share;
    // (the pick seen from the canonical receiver: its own, or another's whose ray was traced)
    bool pick_seen;
};

void gi_stream(inout GiMerge s, GiReservoir r, float w, float target, bool seen, inout uint h)
{
    if (!(w > 0.0))
        return;
    s.w_sum += w;
    if (random(h) * s.w_sum < w)
    {
        s.pick = r;
        s.pick_target = target;
        s.pick_seen = seen;
    }
}

// one pair: the canonical reservoir c (its receiver p, n, owner; its own target c_own) against r_i at its receiver
// (pi, ni); traced: r_i's sample's visibility from p traced here (temporal), else left to the pick's ray (spatial)
void gi_pair(inout GiMerge s, GiReservoir c, float c_own, vec3 p, vec3 n, uint owner, GiReservoir r_i, vec3 pi,
    vec3 ni, bool traced, inout uint h)
{
    float lambda = (r_i.m + s.m_share) / s.m_total;
    if (c_own > 0.0)
    {
        float there = gi_target(c, pi, ni), whole = r_i.m * there + s.m_share * c_own;
        s.m_c += whole > 0.0 ? lambda * s.m_share * c_own / whole : 0.0;
    }
    if (!(r_i.w > 0.0))
        return;
    float own = gi_target(r_i, pi, ni), here = traced ? gi_target_seen(r_i, p, n, owner) : gi_target(r_i, p, n);
    float whole = r_i.m * own + s.m_share * here;
    float m_i = whole > 0.0 ? lambda * r_i.m * own / whole : 0.0;
    gi_stream(s, r_i, m_i * here * r_i.w, here, traced, h);
}

// the merge's reservoir: the canonical sample streamed last (its share m_c, all of it where no pair was taken)
GiReservoir gi_merged(inout GiMerge s, GiReservoir c, float c_own, int pairs, inout uint h)
{
    gi_stream(s, c, (pairs > 0 ? s.m_c : 1.0) * c_own * c.w, c_own, true, h);
    GiReservoir r = s.pick;
    r.m = s.m_total;
    r.w = s.pick_target > 0.0 ? s.w_sum / s.pick_target : 0.0;
    r.hash = c.hash;
    return r;
}

GiMerge gi_merge_begin(GiReservoir c, float others, int pairs)
{
    GiMerge s;
    s.pick = gi_none(c.hash);
    s.pick.m = 0.0;
    s.w_sum = s.pick_target = s.m_c = 0.0;
    s.pick_seen = true;
    s.m_total = c.m + others;
    s.m_share = pairs > 0 ? c.m / float(pairs) : c.m;
    return s;
}

// f W at a receiver (p, n, shaded s): the reservoir's estimate of its irradiance over pi
vec3 gi_estimate(GiReservoir r, vec3 p, vec3 n, vec3 shaded, out float distance)
{
    vec3 w;
    float g;
    distance = 0.0;
    if (!(r.w > 0.0) || !gi_geometry(r, p, w, distance, g) || dot(n, w) <= 0.0)
        return vec3(0.0);
    vec3 e = r.light * (max(dot(shaded, w), 0.0) * g * gi_share(r, n) * (1.0 / RESTIR_PI) * r.w);
    return any(isnan(e)) || any(isinf(e)) ? vec3(0.0) : e;
}

// the receiver's light-id hash (block_hash's, a pixel's)
uint gi_hash(vec3 p, vec3 n)
{
    return lights_hash(cell_lights(p + n * 0.02));
}

#if defined(STORE_BOUNCE) || defined(STORE_COMBINE)
// the reservoir's a of a pixel the light store's gather layer lights (store_bounce): rgb its bounce, w this mark; its
// b 0, so a merge's gi_read takes it as no sample and no count (M 0)
#define GI_STORE_MARK -1024.0
#endif

#ifdef STORE_BOUNCE
// the light store's pixels' bounce (~/dev/rt2-live-bake-design.md section 3, milestone 2's indirect half): at a
// structure pixel the store holds (lt/store.glsl's store_pixel), the bounce is its gather layer's, the still world's
// light by every bounce of it (store_indirect, at the shaded normal), plus only what can change, each its own
// estimator, no ReSTIR GI:
// - the dynamic lights' bounce: the radiance cache's dynamic layer at the pixel (lt/indirect_cache.glsl: its
//   entries there hold the light the update's paths from the view's pixels bring back of the dynamic lights, the
//   flashlight and the objects' lamps, both their own light at the paths' hits and its bounces: the same samples the
//   bounce's hits read there, cache_whole), no ray;
// - the objects' difference: the layer is the light that reaches the pixel through the still world alone,
//   integral of L_s f; the pixel's is through everything, integral of L f, so the bounce is the layer's plus
//   integral of (L - L_s) f, D. One sample of D: one cosine ray about the shaded normal (the layer's own measure; the
//   bounce's rule below the geometric one: none), through the objects alone first. Where it meets none and passes
//   through none, L = L_s: D's sample is 0 for one ray against the objects. Otherwise one more through the still
//   world alone: L_s is what it meets (store_still_light, the bake's own) or the sky by the cosine rays' share
//   (the bake's), L the object's static light (the cache's static layers there, else the sky facing it, hit_cached's
//   rule; its dynamic light is the cache's dynamic layer's above) or, past objects it only passes through, their
//   transmittance times L_s; where the still world is nearer than the object, L = L_s. Exact in expectation for the
//   object's own static light and for the still light it hides, whatever the store's error.
// Light the dynamic lights send off an object stays in the dynamic layer (no double count: D takes the object's static
// layers alone). Out: the bounce; false where the store holds none of the pixel (its ReSTIR GI as before)
bool store_bounce(ivec2 pixel, vec3 p, vec3 n, vec3 shaded, uint owner, out vec3 e)
{
    e = vec3(0.0);
    uint triangle;
    vec2 bary;
    vec3 normal;
    if (!store_pixel(pixel, texelFetch(inputs, pixel, 0), triangle, bary, normal) ||
        !store_indirect(triangle, bary, normal, shaded, e))
        return false;
    if ((pass.control.w & CACHE_ON) != 0)
    {
        vec3 dynamic, dynamic_lit;
        bool held;
        cache_query_parts(p, n, dynamic, dynamic_lit, held);
        e += dynamic;
    }
    vec3 d = cosine_direction(shaded, stratified(pixel, 5.0));
    if (dot(d, n) <= 0.0)
        return true;
    bool live = real_sky();
    vec3 origin = ray_origin(p, n);
    vec2 cone = vec2(pixel_wide(p), lobe_spread(max(dot(d, shaded), 0.0) / RESTIR_PI, 1.0));
    uint mask = pixel_mask(owner);
    // (the two rays through one call: one copy of trace's code for the shader compiler)
    Hit moved, still;
    for (int k = 0; k < 2; k++)
    {
        Hit hit = trace(origin, d, live ? SUN_REACH : BOUNCE_REACH, int(owner), false,
            k == 0 ? mask & ~RT_MASK_STRUCTURE : mask & RT_MASK_STRUCTURE, cone);
        if (k == 0)
        {
            moved = hit;
            if (!hit.hit && all(equal(hit.through, vec3(1.0))))
                return true;
        }
        else
            still = hit;
    }
    if (moved.hit && still.hit && still.t < moved.t)
        return true;
    vec3 l_still = !still.hit ? (live ? still.through * sky_light_along(d) * sky_cosine_share(n, d) : vec3(0.0)) :
        still.attributes && still.stored != -2 ? store_still_light(still) : vec3(0.0);
    vec3 l = moved.through * l_still;
    if (moved.hit)
    {
        l = vec3(0.0);
        if (moved.attributes)
        {
            vec3 dynamic, dynamic_lit;
            bool held;
            vec3 lit = cache_query_parts(moved.p, moved.n, dynamic, dynamic_lit, held);
            if (!held && live)
                lit = sky_light_facing(moved.shaded);
            l = moved.through * moved.albedo * lit;
        }
    }
    vec3 difference = l - l_still;
    if (!any(isnan(difference)) && !any(isinf(difference)))
        e += difference;
    return true;
}
#endif

// BOUNCE | RESTIR: the pixel's new sample, merged with its history. Out: the reservoir's a and b (b in the second
// output); found false where the pixel has no surface
vec4 restir_bounce_main(ivec2 pixel, out vec4 b)
{
    vec3 p, n, shaded;
    uint owner;
    b = vec4(0.0);
    if (!surface_at(pixel, p, n, shaded, owner))
        return vec4(0.0);
#ifdef STORE_BOUNCE
    // (the light store's pixels: their bounce its gather layer's and what can change, marked, store_bounce)
    {
        vec3 stored;
        if (store_bounce(pixel, p, n, shaded, owner, stored))
            return vec4(stored, GI_STORE_MARK);
    }
#endif
    bool live = real_sky(), weapon = first_person(owner);
    int candidates = (pass.control.w & RESET) != 0 ? (live ? BOUNCE_LIVE_FIRST : BOUNCE_FIRST) / 4 : 1;
    vec3 origin = weapon ? pass.camera[0].xyz : ray_origin(p, n);
    uint h = seed(pixel, 11u), hash = gi_hash(p, n);
    GiReservoir c = gi_none(hash);
    c.m = float(candidates);
    float w_sum = 0.0, c_target = 0.0;
    for (int k = 0; k < candidates; k++)
    {
        // (a cosine ray about the geometric normal: the target's own cosine)
        vec3 d = cosine_direction(n, stratified(pixel, 5.0 + 17.0 * float(k)));
        Hit hit;
        vec3 light = hit_path(origin, d, live ? SUN_REACH : BOUNCE_REACH, int(owner), pixel_mask(owner),
            vec2(pixel_wide(p), lobe_spread(max(dot(d, n), 0.0) / RESTIR_PI, float(candidates))), false, pixel,
            6.0 + 17.0 * float(k), h, hit);
        GiReservoir s = gi_none(hash);
        s.light = light;
        if (hit.hit && hit.attributes && !weapon)
        {
            s.x = hit.p;
            s.normal = hit.n;
        }
        else if (!hit.hit || weapon)
        {
            // (a direction: a ray that left the scene, or the weapon's, whose samples are its own alone; the weapon's
            // that left the scene its share of the sky's light here, as gi_share weighs the others' at each receiver)
            s.x = d;
            s.sky = true;
            if (weapon && !hit.hit)
                s.light *= sky_cosine_share(n, d);
        }
        else
            continue;
        // (its weight, its target over its density (cosine about n, in the target's measure): lum(L), a direction
        // that left the scene by its share of the sky's light, gi_share)
        float w = luminance_of(s.light) * (weapon ? 1.0 : gi_share(s, n)) / float(candidates);
        if (!(w > 0.0) || isinf(w))
            continue;
        w_sum += w;
        if (random(h) * w_sum < w)
        {
            c = s;
            c_target = weapon ? luminance_of(s.light) * max(dot(n, d), 0.0) / RESTIR_PI : gi_target(s, p, n);
        }
    }
    c.m = float(candidates);
    c.hash = hash;
    c.w = c_target > 0.0 ? w_sum / c_target : 0.0;
    // (the history: the reservoir the frame before kept where this surface was, the weapon's never)
    ivec2 q;
    if ((pass.control.w & RESET) == 0 && !weapon && reproject(p, n, owner, q))
    {
        q = permuted_before(q, p, n, owner, 12u);
        GiReservoir before = gi_read(texelFetch(history_image, q, 0), texelFetch(reservoirs, q, 0));
        if (before.m > 0.0 && before.hash == hash)
        {
            uvec4 words = texelFetch(previous_inputs, q, 0);
            vec3 pq = previous_pixel_point(q, words), nq = unfold(unpackSnorm2x16(words.x));
            before.m = min(before.m, max(M_CAP - c.m, 0.0));
            if (before.m > 0.0)
            {
                GiMerge s = gi_merge_begin(c, before.m, 1);
                gi_pair(s, c, c_target, p, n, owner, before, pq, nq, true, h);
                c = gi_merged(s, c, c_target, 1, h);
            }
        }
    }
    b = gi_write_b(c);
    return gi_write_a(c);
}

// COMBINE | RESTIR: the pixel's reservoir merged with its neighbours', its estimate (rgb) and its sample's distance
vec4 restir_spatial(ivec2 pixel, vec3 p, vec3 n, vec3 shaded, uint owner)
{
#ifdef STORE_COMBINE
    // (a pixel the light store lights: its bounce as the bounce pass wrote it, store_bounce)
    {
        vec4 a = texelFetch(reservoirs, pixel, 0);
        if (a.w == GI_STORE_MARK)
            return vec4(a.rgb, GUIDE_FAR);
    }
#endif
    GiReservoir c = gi_read(texelFetch(reservoirs, pixel, 0), texelFetch(light_table, pixel, 0));
    float distance;
    if (first_person(owner) || c.m <= 0.0)
    {
        if (first_person(owner) && c.w > 0.0 && dot(n, c.x) > 0.0)
            return vec4(c.light * (max(dot(shaded, c.x), 0.0) / RESTIR_PI * c.w), GUIDE_FAR);
        return vec4(0.0, 0.0, 0.0, GUIDE_FAR);
    }
    uint h = seed(pixel, 13u);
    float c_own = c.w > 0.0 ? gi_target(c, p, n) : 0.0, others = 0.0, depth = length(p - pass.camera[0].xyz);
    GiReservoir rs[DI_NEIGHBOURS];
    vec3 ps[DI_NEIGHBOURS], ns[DI_NEIGHBOURS];
    int pairs = 0;
    for (int j = 0; j < DI_NEIGHBOURS; j++)
    {
        float angle = random(h) * 6.2831853, reach = 2.0 + random(h) * (DI_REACH - 2.0);
        ivec2 at = pixel + ivec2(round(vec2(cos(angle), sin(angle)) * reach));
        if (any(lessThan(at, pass.corners.xy)) || any(greaterThanEqual(at, pass.corners.zw)))
            continue;
        uvec4 there = texelFetch(inputs, at, 0);
        vec3 there_n = unfold(unpackSnorm2x16(there.x));
        if ((there.y & INPUT_PRESENT) == 0u || there.w != owner || dot(there_n, n) < 0.9 ||
            abs(uintBitsToFloat(there.z) - depth) > 0.1 * depth)
            continue;
        GiReservoir r = gi_read(texelFetch(reservoirs, at, 0), texelFetch(light_table, at, 0));
        if (r.m <= 0.0)
            continue;
        rs[pairs] = r;
        ps[pairs] = pixel_point(at, there);
        ns[pairs] = there_n;
        others += r.m;
        pairs++;
    }
    GiMerge s = gi_merge_begin(c, others, pairs);
    for (int j = 0; j < pairs; j++)
        gi_pair(s, c, c_own, p, n, owner, rs[j], ps[j], ns[j], false, h);
    GiReservoir r = gi_merged(s, c, c_own, pairs, h);
    vec3 e = gi_estimate(r, p, n, shaded, distance);
    // (the one ray: a neighbour's pick's visibility from here, in f)
    if (!s.pick_seen && any(greaterThan(e, vec3(0.0))))
        e *= gi_visible(r, p, n, owner);
    return vec4(e, r.w > 0.0 ? distance : GUIDE_FAR);
}

// ---------- the light grid (GRID, GRID_COPY)

// the fog colour's reference light, e0_sky (lt/fog.glsl): the open-air, unshadowed e0 of the sky's own light, the
// suns' rows' (pass.fog_sky: xgpu_vulkan_lt.c's lt_fog_sky, each sun's power / 4) and the visible sky's, the sky map's
// mean radiance over the sphere (lt/sky.glsl's sky_mean: e0 is the mean over every normal of E / pi, which for a
// radiance L(w) is the integral of L over the sphere over 4 pi). A point in the air sees the sky the game draws in
// every direction, as a ray that leaves the scene does (grid_main's)
vec3 fog_reference()
{
    return pass.fog_sky.rgb + sky_mean();
}

// a cell's slice's view distance (along the eye's axis) at s slices from the near clip: near (far / near)^(s / D)
float grid_distance(float s, float near, float far)
{
    return near * pow(far / near, s / float(GRID_DEPTH));
}

// GRID's cell before its light: what grid_cell finds, which grid_light goes on from
struct GridCell
{
    vec3 p, n, side, air_e0, air_e1, air_sky, mean0, mean1;
    float coverage, count, mean_sky;
    bool known;
    uint h;
};

// GRID's cell (its texel) sorted before any light is sampled: GRID_HIDDEN behind every surface near it (its light 0),
// GRID_KEPT its history kept as it is (grid_kept), else its light made (grid_light): GRID_KNOWN where the cache holds
// its point (no ray), GRID_TRACED where it traces its indirect ray. A cell's sort and its light are one function of
// its texel and the frame's inputs, so the grid's work list (LT_GRID_MARK, LT_GRID_LIST) sorts each cell as the
// whole launch does
#define GRID_HIDDEN 0
#define GRID_KEPT 1
#define GRID_KNOWN 2
#define GRID_TRACED 3
int grid_cell(ivec2 texel, out GridCell c)
{
    c.p = c.n = c.side = c.air_e0 = c.air_e1 = c.air_sky = c.mean0 = c.mean1 = vec3(0.0);
    c.coverage = c.count = c.mean_sky = 0.0;
    c.known = false;
    int column = texel.x, slice = texel.y / GRID_HEIGHT, row = texel.y - slice * GRID_HEIGHT;
    uint h = seed(texel, 23u);
    vec3 jitter = vec3(random(h), random(h), random(h));
    float near = max(pass.camera[0].w, 1.0e-4), far = max(pass.camera[1].w, 2.0 * near);
    vec2 screen = (vec2(column, row) + jitter.xy) / vec2(GRID_WIDTH, GRID_HEIGHT) * 2.0 - 1.0;
    // (camera[1] one unit along the eye's axis: the ray's point at view distance z is the eye's plus it by z)
    vec3 ray = pass.camera[1].xyz + pass.camera[2].xyz * screen.x + pass.camera[3].xyz * screen.y;
    // (behind every surface drawn over the cell's part of the window and its neighbours' (the cells a seen point's
    // trilinear read about it can take) by more than its slice: hidden, not lit)
    {
        vec2 low = vec2(pass.corners.xy), size = vec2(pass.corners.zw) - low;
        float farthest = 0.0;
        for (int k = 0; k < 9 && farthest < far; k++)
        {
            vec2 at_screen = (vec2(column, row) + vec2(float(k % 3), float(k / 3)) - 0.5) /
                vec2(GRID_WIDTH, GRID_HEIGHT) * 2.0 - 1.0;
            ivec2 at = clamp(ivec2(low + (at_screen + 1.0) * 0.5 * size), pass.corners.xy, pass.corners.zw - 1);
            uvec4 words = texelFetch(inputs, at, 0);
            vec3 r = pass.camera[1].xyz + pass.camera[2].xyz * at_screen.x + pass.camera[3].xyz * at_screen.y;
            // (no surface: the sky, as far as the far clip; else the surface's view distance)
            farthest = max(farthest, (words.y & INPUT_PRESENT) != 0u ? uintBitsToFloat(words.z) / length(r) : far);
        }
        if (grid_distance(float(slice) - 1.0, near, far) > farthest)
        {
            c.h = h;
            return GRID_HIDDEN;
        }
    }
    float z = grid_distance(float(slice) + jitter.z, near, far);
    vec3 eye = pass.camera[0].xyz, p = eye + ray * z;
    // (behind the surface the pre-pass drew at its pixel: onto it, in front)
    {
        vec2 low = vec2(pass.corners.xy), size = vec2(pass.corners.zw) - low;
        ivec2 at = clamp(ivec2(low + (screen + 1.0) * 0.5 * size), pass.corners.xy, pass.corners.zw - 1);
        uvec4 words = texelFetch(inputs, at, 0);
        float reach = length(ray) * z, drawn = uintBitsToFloat(words.z);
        if ((words.y & INPUT_PRESENT) != 0u && reach > drawn)
            p = eye + ray / length(ray) * max(drawn - ray_lift(eye + ray / length(ray) * drawn), 0.0);
    }
    // (one face of a plane there, n spread evenly over the sphere frame by frame (a Fibonacci sphere's point by the
    // frame, turned by the cell's own offset): E(n) at a uniform n is an unbiased sample of e0 = mean over n of E(n),
    // and 3 lum(E(n)) n one of e1 = 3 mean(lum(E) n); the frames' history averages the faces)
    float index = mod(pass.history.y, 64.0) + 0.5, turn = random(h);
    float cz = 1.0 - 2.0 * fract(index / 64.0 + turn), phi = 2.3999632 * index + 6.2831853 * random(h);
    vec3 n = vec3(sqrt(max(1.0 - cz * cz, 0.0)) * vec2(cos(phi), sin(phi)), cz);
    // (the indirect light, smooth over the sphere, on n's face one frame and -n's the next: its mean over every
    // normal the same)
    vec3 side = (int(pass.history.y) & 1) != 0 ? -n : n;
    // (the face's direct light, its lights sampled once (hit_path's given vertex: hit_direct), then the indirect
    // light: the radiance cache's open-air entries' at the point where the cache holds the point's own cell (its
    // coverage, the cache's own rule: lt/indirect_cache.glsl's cache_volume), their e0, e1 and dome share exact, no
    // ray, and with them the point's static direct light (below); else the side's, one cosine ray from the point (a
    // point's cone: no width where it leaves, one cosine sample's share of the hemisphere), which ends at what it
    // meets: its albedo times its whole light from the cache (hit_path's hit_cached), the dome where it leaves the
    // scene. No path beyond that hit and no light sampled there: the cache holds them
    // (~/dev/rt2-speed-architecture.md). The lightmap is no light here (an offline reference only). The two through
    // hit_path's one call)
    float coverage = 0.0;
    vec3 air_e0 = vec3(0.0), air_e1 = vec3(0.0), air_sky = vec3(0.0);
    bool held = (pass.control.w & CACHE_ON) != 0 && cache_volume(p, air_e0, air_e1, air_sky, coverage);
    bool known = held && (coverage >= 1.0 || random(h) < coverage);
    // (the frame before's cell of this point: the previous camera's)
    vec3 mean0 = vec3(0.0), mean1 = vec3(0.0);
    float count = 0.0, mean_sky = 0.0;
    if ((pass.control.w & RESET) == 0 && pass.history.x != 0.0)
    {
        float along;
        vec2 was = camera_screen(pass.previous[1].xyz, pass.previous[2].xyz, pass.previous[3].xyz,
            p - pass.previous[0].xyz, 1.0, along);
        float pnear = max(pass.previous[0].w, 1.0e-4), pfar = max(pass.previous[1].w, 2.0 * pnear);
        if (along > pnear)
        {
            vec3 cell = vec3((was + 1.0) * 0.5 * vec2(GRID_WIDTH, GRID_HEIGHT),
                log(along / pnear) / log(pfar / pnear) * float(GRID_DEPTH));
            if (all(greaterThanEqual(cell, vec3(0.0))) &&
                all(lessThan(cell, vec3(GRID_WIDTH, GRID_HEIGHT, GRID_DEPTH))))
            {
                ivec2 q = ivec2(int(cell.x), int(cell.z) * GRID_HEIGHT + int(cell.y));
                vec4 a = texelFetch(reservoirs, q, 0), b = texelFetch(reservoirs, q + ivec2(GRID_WIDTH, 0), 0);
                if (a.w > 0.5)
                {
                    mean0 = a.rgb;
                    mean1 = b.rgb;
                    count = b.w;
                    mean_sky = texelFetch(reservoirs, q + ivec2(3 * GRID_WIDTH, 0), 0).x;
                }
            }
        }
    }
    // (out of its turn (the rotation, rotation_turn: the draw's 8x8 tiles over the history's own frames, so every cell is
    // lit again within the window its mean already spans), a cell keeps its history as it is where its light comes
    // from nothing near that can change and is known: its history full (the count at the cap), the cache holding its
    // point whole (its own ray otherwise), no dynamic light in reach and the cache's open-air entry there settled (no
    // movable object met))
    float cap = max(pass.indirect[3].w, 1.0);
    bool kept = false;
    if (!rotation_turn(texel, GRID_WIDTH, uint(cap)) && count >= cap && held && coverage >= 1.0 &&
        !dynamic_lights_reach(p))
    {
        int level = int(floor(cache_volume_level(p)));
        if (cache_entry_settled(cache_entry(ivec3(floor(p / exp2(float(level)))), level, CACHE_VOLUME), 0.0,
            rotation_frame(), uint(DYNAMIC_FRAMES)))
            kept = true;
    }
    c.p = p;
    c.n = n;
    c.side = side;
    c.air_e0 = air_e0;
    c.air_e1 = air_e1;
    c.air_sky = air_sky;
    c.mean0 = mean0;
    c.mean1 = mean1;
    c.coverage = coverage;
    c.count = count;
    c.mean_sky = mean_sky;
    c.known = known;
    c.h = h;
    return kept ? GRID_KEPT : known ? GRID_KNOWN : GRID_TRACED;
}

// a GRID_KEPT cell's history as it is: e0 and live; e1 and the count into moments
vec4 grid_kept(GridCell c, out vec4 moments)
{
    moments = vec4(c.mean1, c.count);
    return vec4(max(c.mean0, vec3(0.0)), max(c.mean_sky, 0.0));
}

// a GRID_KNOWN or GRID_TRACED cell's light: e0 and live; e1 and the count into moments
vec4 grid_light(ivec2 texel, GridCell c, out vec4 moments)
{
    vec3 p = c.p, n = c.n, side = c.side, air_e0 = c.air_e0, air_e1 = c.air_e1, air_sky = c.air_sky;
    vec3 mean0 = c.mean0, mean1 = c.mean1;
    float count = c.count, mean_sky = c.mean_sky, cap = max(pass.indirect[3].w, 1.0);
    bool known = c.known;
    uint h = c.h;
    Hit here = air_hit(p, n, 0.0);
    vec3 front = vec3(0.0), indirect = vec3(0.0);
    bool escaped = false;
    // (where known, the static lights' direct light (the level's light sources, the wide suns and fills: hit_kinds'
    // HIT_STATIC) is the open-air entries' too: their samples hold it, one plane facing a uniform normal at the
    // update's open-air point, the estimator this cell's own face 0 is, written into the same moments and lit layer
    // (lt/indirect_cache.glsl's cache_write_cells, extra). So the cell samples only the lights the cache can't hold or
    // would trail: the dynamic lights, the flashlight and the objects' lamps (a muzzle flash in the fog as before: the
    // cell's own history alone, no cache history on it), and the narrow suns, one ray each as before (their sharp
    // shafts the cell's own, not an open-air cell's). Where not known (coverage's share by chance, as the indirect's),
    // every light, as before: the two estimators mixed by the same coin, each unbiased for the whole. What the cache's
    // part differs by, as its indirect does: its trilinear blend over the open-air cells (a cell of side ~ the view
    // distance x cache_volume_angle; a punctual light's sample spread over a footprint of that side, lt/di.glsl's
    // di_footprint), and its history (the static layer's mean of up to STATIC_COUNT samples; the dynamic layer's
    // history where its samples met a movable object, which its indirect ray marks but its shadow ray does not: a
    // moving object's shadow of a static light in the air settles at the static layer's pace))
    HIT_KINDS_SET(known ? HIT_DYNAMIC | HIT_NARROW : HIT_ALL);
    for (int face = 0; face < 2; face++)
    {
        if (face == 1 && known)
            break;
        vec3 d = vec3(0.0);
        vec2 cone = vec2(0.0);
        if (face == 1)
        {
            d = cosine_direction(side, vec2(random(h), random(h)));
            cone = vec2(0.0, lobe_spread(max(dot(d, side), 0.0) / 3.14159265, 1.0));
        }
        Hit at = here;
        vec3 got = hit_path(p, d, SUN_REACH, -1, MASK_SHADOW, cone, face == 0, texel, face == 0 ? 31.0 : 33.0, h, at);
        if (face == 0)
            front = got;
        else
        {
            indirect = got;
            escaped = !at.hit;
        }
    }
    HIT_KINDS_SET(HIT_ALL);
    if (any(isnan(front)) || any(isinf(front)))
        front = vec3(0.0);
    if (any(isnan(indirect)) || any(isinf(indirect)))
        indirect = vec3(0.0);
    vec3 e = front + (known ? air_e0 : indirect);
    vec3 e1 = 3.0 * luminance_of(front) * n + (known ? air_e1 : 3.0 * luminance_of(indirect) * side);
    // (the light the fog's colour is relative to, lt/fog.glsl's fog_step_scatter: the same quantity as its reference
    // e0_sky, the lights' own (the direct light: the suns and the fill, each by its visibility here, and the lamps)
    // and the dome's where the indirect ray leaves the scene, never the bounce (the tag's lit colour already holds all
    // that open air receives); its luminance. Where known the cache's lit layer holds the static lights' part with the
    // dome's, front the rest)
    float sky = luminance_of(front + (known ? air_sky : escaped ? indirect : vec3(0.0)));
    count = min(count + 1.0, cap);
    mean0 += (e - mean0) / count;
    mean1 += (e1 - mean1) / count;
    mean_sky += (sky - mean_sky) / count;
    moments = vec4(mean1, count);
    return vec4(max(mean0, vec3(0.0)), max(mean_sky, 0.0));
}

// GRID's cell (its texel): e0 and live; e1 and the count into bounce_history
vec4 grid_main(ivec2 texel, out vec4 moments)
{
    moments = vec4(0.0);
    GridCell c;
    int sort = grid_cell(texel, c);
    if (sort == GRID_HIDDEN)
        return vec4(0.0);
    if (sort == GRID_KEPT)
        return grid_kept(c, moments);
    return grid_light(texel, c, moments);
}

// the fog's in-scattered light from the eye to the middle of a cell (lt/fog.glsl: the medium Halo's fog data
// describes, lit by the cells' light): along the ray through the cell's column and row, a step from one slice's
// middle to the next (the first from the eye), each step's light the mean of the two cells' (fog_cell_light: e0 less
// the bounce) it joins (the first the cell's own) times what the step scatters over its reference light
// (fog_step_scatter: each fog's colour by the change of its share of the coverage, as Halo's fog pass splits it; in
// all the light it takes out of the view, T before - T after: energy kept exactly, whatever the step's length). rgb
// the in-scattered radiance (the pass's units), a the transmittance from the eye to the cell's middle
vec4 grid_fog(int column, int row, int slice)
{
    Fog fog = Fog(pass.indirect[0], pass.indirect[1], pass.indirect[2]);
    if (!fog_present(fog))
        return vec4(0.0, 0.0, 0.0, 1.0);
    float near = max(pass.camera[0].w, 1.0e-4), far = max(pass.camera[1].w, 2.0 * near);
    vec2 screen = (vec2(column, row) + 0.5) / vec2(GRID_WIDTH, GRID_HEIGHT) * 2.0 - 1.0;
    // (one unit along the eye's axis a unit of z: the point at view distance z is the eye's plus it by z)
    vec3 eye = pass.camera[0].xyz, ray = pass.camera[1].xyz + pass.camera[2].xyz * screen.x + pass.camera[3].xyz * screen.y;
    vec3 scattered = vec3(0.0), light_before = vec3(0.0);
    vec2 before = vec2(0.0);
    float transmittance = 1.0, share = fog_eye_share(fog, eye, pass.fog_sky.w);
    // (the colours and the reference light the same every step: read once)
    FogStep colours = fog_step_colours(fog, fog_reference());
    for (int s = 0; s <= slice; s++)
    {
        float z = grid_distance(float(s) + 0.5, near, far);
        vec2 after = fog_coverage(fog, eye, eye + ray * z, z);
        vec4 held = texelFetch(history_image, ivec2(column, s * GRID_HEIGHT + row), 0);
        vec3 light = fog_cell_light(max(held.rgb, vec3(0.0)), held.a);
        vec3 step_light = s == 0 ? light : 0.5 * (light + light_before);
        float t_after = (1.0 - after.x) * (1.0 - after.y);
        scattered += fog_step_scatter_by(colours, before, after, share) * step_light;
        before = after;
        light_before = light;
        transmittance = t_after;
    }
    return vec4(scattered, transmittance);
}

// the fog screen's in-scattered light from the eye to the middle of a cell by its noise (lt/fog.glsl's
// fog_screen_ramp: the compose multiplies it by the pixel's noise N): along the ray as grid_fog, each step's light
// the mean of the two cells' it joins (fog_cell_light) times the screen's colour over its reference light by the
// step's change of the ramp R (the first from the eye, where R is 0: its near share at once)
vec3 grid_fog_screen(int column, int row, int slice)
{
    if (pass.fog_screen.z <= 0.0)
        return vec3(0.0);
    float near = max(pass.camera[0].w, 1.0e-4), far = max(pass.camera[1].w, 2.0 * near);
    vec3 colour = fog_colour(pass.fog_screen.w), reference = fog_reference();
    reference = max(reference.r, max(reference.g, reference.b)) > 0.0 ? max(reference, vec3(1.0e-6)) : vec3(1.0);
    vec3 scattered = vec3(0.0), light_before = vec3(0.0);
    float before = 0.0;
    for (int s = 0; s <= slice; s++)
    {
        float after = fog_screen_ramp(pass.fog_screen, grid_distance(float(s) + 0.5, near, far));
        vec4 held = texelFetch(history_image, ivec2(column, s * GRID_HEIGHT + row), 0);
        vec3 light = fog_cell_light(max(held.rgb, vec3(0.0)), held.a);
        vec3 step_light = s == 0 ? light : 0.5 * (light + light_before);
        scattered += colour / reference * (after - before) * step_light;
        before = after;
        light_before = light;
    }
    return scattered;
}

// GRID_COPY's texel
vec4 grid_copy(ivec2 texel)
{
    if (texel.y >= GRID_HEIGHT * GRID_DEPTH)
        return texel.x == 0 ? pass.indirect[3] : texel.x == 1 ?
            vec4(max(pass.camera[0].w, 1.0e-4), max(pass.camera[1].w, 2.0 * max(pass.camera[0].w, 1.0e-4)), 0.0, 0.0) :
            texel.x >= GRID_FOG_TEXEL && texel.x < GRID_FOG_TEXEL + 3 ? pass.indirect[texel.x - GRID_FOG_TEXEL] :
            texel.x == GRID_FOG_TEXEL + 3 ? vec4(fog_reference(), pass.fog_sky.w) :
            texel.x == GRID_FOG_TEXEL + 4 ? pass.fog_screen :
            vec4(0.0);
    if (texel.x >= 3 * GRID_WIDTH)
    {
        int column = texel.x - 3 * GRID_WIDTH, slice = texel.y / GRID_HEIGHT;
        return vec4(texelFetch(history_image, texel - ivec2(3 * GRID_WIDTH, 0), 0).a,
            grid_fog_screen(column, texel.y - slice * GRID_HEIGHT, slice));
    }
    if (texel.x >= 2 * GRID_WIDTH)
    {
        int column = texel.x - 2 * GRID_WIDTH, slice = texel.y / GRID_HEIGHT;
        return grid_fog(column, texel.y - slice * GRID_HEIGHT, slice);
    }
    return texel.x < GRID_WIDTH ? vec4(texelFetch(history_image, texel, 0).rgb, 1.0) :
        texelFetch(reservoirs, texel - ivec2(GRID_WIDTH, 0), 0);
}

// The kernel's parts: the modes that light hits (GRID, BOUNCE, SPECULAR_RAY, CACHE_UPDATE) a kernel each,
// e1_indirect_<part>.frag (LT_PART_GRID, LT_PART_BOUNCE, LT_PART_SPECULAR, LT_PART_CACHE), the rest e1_indirect.frag
// (tools/vulkan_lt_shaders.py; xgpu_vulkan_lt_indirect.c's indirect_kernel picks a draw's by its flags, in main's
// order). A hit's light (every list's RIS, the light tree, the materials) is the pass's heaviest code: one kernel
// that held every mode was every mode's copy of it at once for the shader compiler, compiled again for each of its
// pipelines (~/dev/rt2-compile-fix.md). A part's kernel is its mode alone; the others' bodies are not in it, nor the
// modes indirect_kernel draws with e1_indirect.frag (GRID_COPY, SPEC_FINAL, SUM, COMBINE, SPEC_HISTORY: a draw with
// one of them never reaches a part's kernel, as indirect_kernel tests them first or the part's flag is not set).
// Their code was each part's all the same for the driver: its registers are the kernel's whole code's most, so
// COMBINE's ReSTIR GI arrays (restir_spatial) put every part in local memory (the bounce 688 bytes a thread, the
// reflections' 720; the driver's pipeline statistics on a 4090)
#if defined(LT_PART_GRID) || defined(LT_PART_BOUNCE) || defined(LT_PART_SPECULAR) || defined(LT_PART_CACHE) || \
    defined(LT_PART_STORE)
#define LT_PART
#endif

#include "store_bake.glsl"

#ifdef LT_RAYGEN
// (the raygen kernel's: its launch's texel, in the target's pixels; its main at the end of this file)
ivec2 raygen_pixel;
void indirect_main()
{
    ivec2 pixel = raygen_pixel;
#else
void main()
{
    ivec2 pixel = ivec2(gl_FragCoord.xy);
#endif
    int flags = pass.control.w;
    result = vec4(0.0);
#ifdef LT_PART_STORE
    // (the light store's kernel: its draws alone, lt/store.glsl)
    store_main(pixel);
    return;
#endif
    if ((flags & TREE) != 0)
    {
#ifndef LT_PART
        tree_main(pixel);
#endif
        result = vec4(0.0);
        return;
    }
    if ((flags & GRID) != 0)
    {
#ifdef LT_PART_GRID
        result = grid_main(pixel, bounce_history);
#endif
        return;
    }
#ifndef LT_PART
    if ((flags & GRID_COPY) != 0)
    {
        result = grid_copy(pixel);
        return;
    }
#endif
    if ((flags & BOUNCE) != 0)
    {
#ifdef LT_PART_BOUNCE
        // (ReSTIR GI's: the pixel's reservoir, its second texel the second output)
        if ((flags & RESTIR) != 0)
        {
            result = restir_bounce_main(pixel, bounce_history);
            return;
        }
        vec3 p, n;
        uint owner;
        bool found;
        result = bounce_main(pixel, p, n, owner, found);
        // (the bounce's history at half resolution, ahead of the denoiser's temporal stage: its block's samples counted
        // (1/n up to indirect[3].x frames) where the block's surface was the frame before (the traced pixel's point
        // reprojected, the previous inputs' surface there: lt/e1.frag's reproject); rgb the mean, a the sample's code
        // (1 + its light-id hash + 1024 x the block's pixel) + 8192 x the count. The denoiser's guide pass upsamples
        // it; the cache keeps reading the samples themselves)
        bounce_history = vec4(0.0);
        if ((flags & BOUNCE_HISTORY) != 0 && found)
        {
            vec3 mean = vec3(0.0);
            float count = 0.0;
            ivec2 q;
            if ((flags & RESET) == 0 && reproject(p, n, owner, q))
            {
                vec4 old = texelFetch(reservoirs, q / 2, 0);
                count = floor(old.a / 8192.0);
                mean = old.rgb;
                // (the lights about the surface changed (one came or went: its light-id hash, the cache's rule):
                // the history starts again, so a light that is gone leaves no bounce behind it)
                float was = old.a - 8192.0 * count - 1.0, now = result.a - 1.0;
                if (count > 0.0 && mod(was, 1024.0) != mod(now, 1024.0))
                {
                    count = 0.0;
                    mean = vec3(0.0);
                }
            }
            count = min(count + 1.0, max(pass.indirect[3].x, 1.0));
            mean += (result.rgb - mean) / count;
            bounce_history = vec4(mean, result.a + 8192.0 * count);
        }
        // (the guide, the indirect diffuse at half resolution: this frame's sample and its hit distance, after the
        // history where the pass has one, else in its place)
        if ((flags & GUIDES) != 0)
        {
            vec4 guide = found ? vec4(result.rgb, bounce_hit_distance) : vec4(0.0);
            if ((flags & BOUNCE_HISTORY) != 0)
                guide_2 = guide;
            else
                bounce_history = guide;
        }
#endif
        return;
    }
    if ((flags & SPECULAR_RAY) != 0)
    {
#ifdef LT_PART_SPECULAR
        result = specular_main(pixel);
        // (the guides: the direct specular, the indirect and its hit distance)
        if ((flags & GUIDES) != 0)
        {
            bounce_history = guide_specular_direct;
            guide_2 = guide_specular_indirect;
        }
#endif
        return;
    }
#ifndef LT_PART
    if ((flags & SPEC_FINAL) != 0)
    {
        ivec2 at = pixel - ivec2(int(pass.indirect[1].x), 0);
        result = vec4(max(texelFetch(history_image, at, 0).rgb, vec3(0.0)),
            clamp(texelFetch(reservoirs, at, 0).r, 0.0, 1.0));
        return;
    }
    if ((flags & SUM) != 0)
    {
        vec4 direct = texelFetch(history_image, pixel, 0);
        result = vec4(((flags & INDIRECT_ONLY) != 0 ? vec3(0.0) : direct.rgb) + texelFetch(reservoirs, pixel, 0).rgb,
            direct.a);
        return;
    }
#endif
    if ((flags & (CACHE_UPDATE | CACHE_RESOLVE | CACHE_CLEAR | CACHE_KEEP)) != 0)
    {
        result = vec4(0.0);
        if ((flags & CACHE_UPDATE) != 0)
        {
#ifdef LT_PART_CACHE
            cache_update_main(pixel);
#endif
        }
        // (e1_indirect.frag's: the cache's part draws its update alone, xgpu_vulkan_lt_indirect.c's indirect_part)
#if !defined(CACHE_READ_ONLY) && !defined(LT_PART_CACHE)
        else if ((flags & CACHE_RESOLVE) != 0)
            cache_resolve_main(pixel);
        else if ((flags & CACHE_CLEAR) != 0)
            cache_clear_main(pixel);
        else
            cache_copy_main(pixel, (flags & RESET) == 0);
#endif
        return;
    }
#ifndef LT_PART
    vec3 p, n, shaded;
    uint owner;
    bool present = surface_at(pixel, p, n, shaded, owner);
    if ((flags & COMBINE) != 0)
    {
        if ((flags & RESTIR) != 0)
        {
            // (ReSTIR GI's spatial reuse: the pixel's own estimate added to the direct light's sample; the guide its
            // estimate and its sample's distance)
            vec4 direct = texelFetch(history_image, pixel, 0);
            vec4 e = present ? restir_spatial(pixel, p, n, shaded, owner) : vec4(0.0);
            result = vec4(((flags & INDIRECT_ONLY) != 0 ? vec3(0.0) : direct.rgb) + e.rgb, direct.a);
            if ((flags & GUIDES) != 0)
                bounce_history = e;
            return;
        }
        if ((flags & ACCUMULATE) == 0)
        {
            vec4 direct = texelFetch(history_image, pixel, 0);
            vec3 e = present ? upsampled(pixel, p, n, owner) : vec3(0.0);
            result = vec4(((flags & INDIRECT_ONLY) != 0 ? vec3(0.0) : direct.rgb) + e, direct.a);
            return;
        }
        result = vec4(0.0);
        if (!present)
            return;
        vec3 e = upsampled(pixel, p, n, owner), mean = vec3(0.0);
        float count = 0.0;
        ivec2 q;
        if (pass.control.x > 1 && (flags & RESET) == 0 && reproject(p, n, owner, q))
        {
            vec4 old = texelFetch(light_table, q, 0);
            mean = old.rgb;
            count = old.a;
        }
        count = min(count + 1.0, float(pass.control.x));
        mean += (e - mean) / count;
        result = vec4(mean, count);
        return;
    }
    if ((flags & SPEC_HISTORY) != 0)
    {
        result = vec4(0.0);
        vec4 s = texelFetch(reservoirs, pixel, 0);
        if (!present || s.a < 0.0)
            return;
        // (the hits' share: a hit's faded by its distance; GUIDE_FAR, a reflection of the sky (or of nothing, a
        // sampled lobe's weight of 0), its radiance whole in s, no cube map under it; 0 the rays met neither)
        vec3 value = (flags & COVERAGE) != 0 ? vec3(s.a >= GUIDE_FAR ? 1.0 : s.a > 0.0 ? 1.0 -
            smoothstep(SPECULAR_REACH * SPECULAR_FADE, SPECULAR_REACH, s.a) : 0.0) : s.rgb;
        vec3 mean = vec3(0.0);
        float count = 0.0;
        ivec2 q;
        if ((flags & RESET) == 0 && reproject(p, n, owner, q))
        {
            vec4 old = texelFetch(history_image, q, 0);
            mean = old.rgb;
            count = old.a;
        }
        count = min(count + 1.0, max(pass.indirect[1].w, 1.0));
        mean += (value - mean) / count;
        result = vec4(mean, count);
        return;
    }
#endif
    result = vec4(0.0);
}

#ifdef LT_RAYGEN
// LT_RAYGEN (with LT_PART_BOUNCE, _GRID, _SPECULAR: tools/vulkan_lt_shaders.py's e1_indirect_<part>.rgen): a part's
// kernel as a ray-tracing pipeline's raygen shader (xgpu_vulkan.c's xgpu_vulkan_trace,
// xgpu_vulkan_lt_indirect.c's indirect_launch), a launch's thread a texel of the fragment kernel's draw: the same
// main, its outputs stored where the draw's targets are (set 5: the target, the second output and the third, as
// xgpu_vulkan_lt_indirect.c's indirect_pipeline has them for the part's flags); the bounce's with trace's reorder
// (LT_REORDER, trace_order), which only a raygen shader has. The same code runs faster launched than drawn on a
// 4090 (~/dev/rt2-nsight-findings.md, "the compiler cliff")
#ifdef LT_GRID_MARK
// LT_GRID_MARK (with LT_PART_GRID: e1_indirect_grid_mark.rgen, xgpu_vulkan_lt_indirect.c's indirect_grid_listed): the
// grid's cells sorted (grid_cell), the hidden and kept ones' texels written here (theirs is no light to make), the
// others put in the work lists, the known ones (no ray) in the front list and the traced ones in the back list, so that
// LT_GRID_LIST lights each list in full waves of like work: GPU-sized launches (vkCmdTraceRaysIndirectKHR) whose counts
// these appends write. A subgroup's items are appended with one atomic: its lowest active thread adds the subgroup's
// count, the others take their places after the base it broadcasts (every thread reaches both appends)
uint work_list_append(bool wanted, uint counter)
{
    uvec4 ballot = subgroupBallot(wanted);
    uint total = subgroupBallotBitCount(ballot), base = 0u;
    if (total > 0u && subgroupElect())
        base = atomicAdd(work_list.words[counter], total);
    base = subgroupBroadcastFirst(base);
    return base + subgroupBallotExclusiveBitCount(ballot);
}

void main()
{
    ivec2 pixel = raygen_origin.origin + ivec2(gl_LaunchIDEXT.xy);
    GridCell c;
    int sort = grid_cell(pixel, c);
    if (sort == GRID_HIDDEN || sort == GRID_KEPT)
    {
        vec4 moments = vec4(0.0);
        vec4 kept = sort == GRID_KEPT ? grid_kept(c, moments) : vec4(0.0);
        imageStore(raygen_out[0], pixel, kept);
        imageStore(raygen_out[1], pixel, moments);
    }
    uint item = uint(pixel.x) | (uint(pixel.y) << 16);
    uint front = work_list_append(sort == GRID_KNOWN, 0u), back = work_list_append(sort == GRID_TRACED, 4u);
    if (sort == GRID_KNOWN && front < raygen_origin.room)
        work_list.words[WORK_LIST_ITEMS + front] = item;
    else if (sort == GRID_TRACED && back < raygen_origin.room)
        work_list.words[WORK_LIST_ITEMS + raygen_origin.room - 1u - back] = item;
}
#else
void main()
{
#ifdef LT_GRID_LIST
    // (LT_GRID_LIST: a thread a work list's item (LT_GRID_MARK's), the front list's (list 2) or the back list's)
    uint at = raygen_origin.list == 2u ? WORK_LIST_ITEMS + gl_LaunchIDEXT.x :
        WORK_LIST_ITEMS + raygen_origin.room - 1u - gl_LaunchIDEXT.x;
    uint item = work_list.words[at];
    raygen_pixel = ivec2(int(item & 0xFFFFu), int(item >> 16));
#else
    raygen_pixel = raygen_origin.origin + ivec2(gl_LaunchIDEXT.xy);
#endif
    result = bounce_history = guide_2 = vec4(0.0);
    indirect_main();
    int flags = pass.control.w;
    imageStore(raygen_out[0], raygen_pixel, result);
    if ((flags & (BOUNCE_HISTORY | RESTIR | GUIDES | GRID)) != 0)
        imageStore(raygen_out[1], raygen_pixel, bounce_history);
    if ((flags & GUIDES) != 0 && (flags & (BOUNCE_HISTORY | SPECULAR_RAY)) != 0)
        imageStore(raygen_out[2], raygen_pixel, guide_2);
}
#endif
#endif
