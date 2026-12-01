// The radiance cache (v2; ~/dev/rt2-unified-design.md section 2B, plan step 4; xgpu_vulkan_lt_indirect.c): the one
// source of the indirect light (the light from everything but the lights themselves) at every traced hit: the
// bounce's hits, the reflections' hits, the first-person weapon's (its bounce), the light grid's (the transparents).
//
// Storage: a hash table of entries in a storage buffer (set 4, binding 2: xgpu_vulkan_rt.c's
// xgpu_vulkan_rt_radiance_cache), CACHE_BUCKETS buckets of CACHE_BUCKET entries. An entry is a cell of the world and a
// face: the cell a cube of side 2^level (world units) at its place, the face the axis its surfaces' geometric normal
// leans toward most, with its sign (so the two sides of a wall never share an entry: no light through it). Its level
// follows its distance from the eye (cache_level): CACHE_PATHS update paths a frame cover the whole sphere about the
// eye (the cells behind it too), so a cell subtends 4 pi / CACHE_PATHS steradians, never finer than the rays' own lift
// off a surface (ray_lift: below it two points are one). A cell's side then never depends on the screen's resolution.
//
// What an entry holds: the radiance arriving at its surfaces from the scene, as its first moments over the sphere of
// directions (SH L1: m0 = integral of L, m1 = integral of L w), per colour channel, in two layers: the static (the
// level's own light: the suns, the sky's dome, the level's light sources) and the dynamic (the dynamic lights, the
// flashlight, the objects' lamps). A surface of normal n there has the irradiance (over pi, the pass's units)
// E(n) / pi = m0 / (4 pi) + m1 . n / (2 pi) (the clamped cosine's SH L1 projection, Ramamoorthi and Hanrahan 2001), never
// less than 0 (light is never negative): evaluated with each hit's own normal, so a floor and a wall in one cell, or a
// bump's tilt, each see their own light.
//
// The lit layers: the direct irradiance over pi its surfaces receive from the lights themselves, every source but
// the narrow suns (indirect.glsl's SUNS_NARROW: their sharp shadows are each reader's own ray), static (the level's
// light sources, the wide suns and fills) and dynamic (the dynamic lights, the flashlight, the objects' lamps) apart
// as the indirect's. Kept per face as a mean (no direction: the hit's direct sample sums several lights), from the
// next-event samples the update already takes at each path's first hit (v1). So with the hit's own albedo and
// emission an entry gives a point's whole outgoing light, emission + albedo x (narrow suns + lit + indirect), as
// SHaRC's and Lumen's surface caches do, the texture's detail left to the reader's own material. The lit layers and
// the indirect ones never hold the same light: the indirect samples are what a ray meets (a surface's reflected
// light, the dome), never a light's own emission or a sun's disk.
//
// Updates (UPDATE, xgpu_vulkan_lt.c's frame, one draw of CACHE_PATHS texels): a path from a pixel of a stratum of
// the view; at each of its vertices one ray (uniform over the vertex's hemisphere: each sample's moments are 2 pi L
// and 2 pi L w, unbiased) and, at the hit, its direct light (next-event estimation, the unified light's) and the cache
// there (one lookup): one trace and one lookup a bounce, so the cache converges to the light of every bounce, a bounce
// a frame. Each vertex on the structure adds its sample into its entries (its level and the next: the lookups blend
// the two) with atomics.
//
// Resolve (RESOLVE, a texel a bucket): each entry's samples this frame merged into its means, counted:
// - static layer: an exact mean up to STATIC_COUNT samples (the level's light does not change), but where the entry's
//   samples met a movable object (an object instance: a door, a vehicle, a biped) within the dynamic layer's
//   history, its history is the dynamic layer's: what moves updates as fast as the dynamic light does;
// - dynamic layer: DYNAMIC_FRAMES frames' worth of samples (a moving light's bounce trails its direct light by no more
//   than the direct light's own history), started again where the dynamic lights about the entry change (a light
//   came or went: its light-id hash), and let go of where no sample came for as long (its light is of the past);
// - an entry is let go of only where its bucket overflowed this frame (no room for a new cell): the one longest unwritten.
//
// The lit layers are merged as the indirect ones, by the same rules (STATIC_COUNT, DYNAMIC_FRAMES, the same keys
// and the movable objects' mark), with their own sample counts (only v1 carries a direct sample).
//
// Lookups (cache_query): the 8 cells about the point at its level and at the next (blended by the level's fraction),
// trilinear over the cells' middles, each face by the share of the normal along its axis (n_a^2: they sum to 1), each
// entry weighted by how near its samples' centroid is to the point's plane (a tent of the cell's side: a table top
// and the floor below it are not mixed), entries with no samples left out and the weights normalized over the rest;
// coverage the share known (the cell holding the point has samples, by the levels' weights). Where a path ends (the
// update's last vertex) the estimate is taken whole: an entry not yet known is unknown, not dark.
//
// No warm-up passes: the cache converges over frames, one update and one resolve a frame each, sized like a normal
// frame (no single submission carries unbounded work).

#define CACHE_BUCKET 8u
#define CACHE_BUCKETS 32768u
#define CACHE_ENTRIES (CACHE_BUCKETS * CACHE_BUCKET)
// (the update paths a frame: CACHE_PATH_SIDE^2, the update's draw)
#define CACHE_PATH_SIDE 256
#define CACHE_PATHS (CACHE_PATH_SIDE * CACHE_PATH_SIDE)
// the buffer's words: the buckets' overflow marks, the entries' keys, then the entries
#define CACHE_KEYS CACHE_BUCKETS
#define CACHE_DATA (CACHE_KEYS + CACHE_ENTRIES)
#define CACHE_ENTRY_WORDS 65u
// (the cache's words; the buffer is twice that: the second half the workbench's checkpoint's copy)
#define CACHE_WORDS (CACHE_DATA + CACHE_ENTRIES * CACHE_ENTRY_WORDS)
// an entry's words: the resolved layers (each channel's m0, m1 as 4 halves in 2 words), the centroid, the counts,
// the frame it was last written (+1), the light-id hashes (static low 16, dynamic high 16), the frame its samples last
// met a movable object (+1); this frame's sums (floats, added by compare-and-swap) and the cell's middle
#define E_STATIC 0u
#define E_DYNAMIC 6u
#define E_CENTROID 12u
#define E_STATIC_COUNT 15u
#define E_DYNAMIC_COUNT 16u
#define E_STAMP 17u
#define E_HASHES 18u
#define E_MOVED 19u
#define E_SUM_STATIC 20u
#define E_SUM_DYNAMIC 32u
#define E_SUM_OFFSET 44u
#define E_MIDDLE 47u
#define E_SUM_COUNT 50u
#define E_SUM_MOVED 51u
// the lit layers: each channel's mean as halves (r g, b), counts, this frame's sums (floats) and samples
#define E_LIT_STATIC 52u
#define E_LIT_DYNAMIC 54u
#define E_LIT_STATIC_COUNT 56u
#define E_LIT_DYNAMIC_COUNT 57u
#define E_SUM_LIT_STATIC 58u
#define E_SUM_LIT_DYNAMIC 61u
#define E_SUM_LIT_COUNT 64u
// the static layer's count: the resolved half's significand (11 bits) tells no more samples apart
#define STATIC_COUNT 2048.0

// The kernels that only read the cache (the grid's, the bounce's, the reflections': lt/indirect.glsl's parts but the
// cache's own) bind it readonly, not coherent: the update and the resolve that write it are other draws, whose writes
// the barriers between the draws make visible, so the readers' loads may go through the caches (coherent bypasses
// them: every lookup's eight bucket keys and its entries read from L2). Only the kernels that write it (the update,
// whose paths read entries other paths are adding to, and e1_indirect.frag's resolve, clear and copy) keep it coherent
#if defined(LT_PART_GRID) || defined(LT_PART_BOUNCE) || defined(LT_PART_SPECULAR)
#define CACHE_READ_ONLY
layout(set = 4, binding = 2, std430) restrict readonly buffer RadianceCache
#else
layout(set = 4, binding = 2, std430) coherent buffer RadianceCache
#endif
{
    uint words[];
} rcache;

uint cache_hash(uint x)
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}


// a point's level, continuous (the log2 of its cell's side)
float cache_level(vec3 p)
{
    float angle = sqrt(4.0 * 3.14159265 / float(CACHE_PATHS));
    return log2(max(distance(p, pass.camera[0].xyz) * angle, ray_lift(p)));
}

// a normal's face along axis a (0 to 2): 2a, +1 where it points down that axis
uint cache_face(vec3 n, int a)
{
    return uint(2 * a) + (n[a] < 0.0 ? 1u : 0u);
}

// a normal's dominant face
uint cache_face_of(vec3 n)
{
    vec3 m = abs(n);
    return cache_face(n, m.x >= m.y && m.x >= m.z ? 0 : m.y >= m.z ? 1 : 2);
}

// an entry's key (never 0) and bucket
uint cache_key(ivec3 c, int level, uint face, out uint bucket)
{
    uint h = cache_hash(uint(c.x) + 0x9e3779b9u);
    h = cache_hash(h ^ uint(c.y));
    h = cache_hash(h ^ uint(c.z));
    h = cache_hash(h ^ ((uint(level + 512) << 3) | face));
    bucket = h & (CACHE_BUCKETS - 1u);
    uint check = cache_hash(h ^ 0x68e31da4u);
    return check == 0u ? 1u : check;
}

// an entry's index (-1 none)
int cache_entry(ivec3 c, int level, uint face)
{
    uint bucket, key = cache_key(c, level, face, bucket);
    for (uint i = 0u; i < CACHE_BUCKET; i++)
        if (rcache.words[CACHE_KEYS + bucket * CACHE_BUCKET + i] == key)
            return int(bucket * CACHE_BUCKET + i);
    return -1;
}

uint cache_word(int entry, uint word)
{
    return CACHE_DATA + uint(entry) * CACHE_ENTRY_WORDS + word;
}

// a layer's irradiance over pi at normal n (the moments' SH L1 evaluation)
vec3 cache_layer(int entry, uint layer, vec3 n)
{
    vec3 e;
    for (int c = 0; c < 3; c++)
    {
        uint at = cache_word(entry, layer + 2u * uint(c));
        vec2 a = unpackHalf2x16(rcache.words[at]), b = unpackHalf2x16(rcache.words[at + 1u]);
        e[c] = a.x / (4.0 * 3.14159265) + dot(vec3(a.y, b.x, b.y), n) / (2.0 * 3.14159265);
    }
    return max(e, vec3(0.0));
}

// a lit layer's irradiance over pi (its mean)
vec3 cache_lit_layer(int entry, uint layer)
{
    uint at = cache_word(entry, layer);
    return max(vec3(unpackHalf2x16(rcache.words[at]), unpackHalf2x16(rcache.words[at + 1u]).x), vec3(0.0));
}

// THE lookup (every consumer's: a bounce's hit, a reflection's, the light grid's): the indirect irradiance over pi
// at p for normal n, interpolated over the entries about p: the static layer returned, the dynamic in dynamic;
// coverage the share of it that is known: the levels' weights whose cell holding p itself (its dominant face) has
// samples. (Not the share of the interpolation's weight found: a corner cell in the air beside a surface holds no
// entry because no surface is in it, which is no unknown light; counted as missing, a flat floor read about half
// known)
//
// lit: the lit layers' (static + dynamic), interpolated alike over the entries that hold them; lit_coverage their
// share known (the cell holding p has lit samples), lit_held any found
vec3 cache_query_all(vec3 p, vec3 n, out float coverage, out vec3 dynamic, out bool held, out vec3 lit,
    out float lit_coverage, out bool lit_held)
{
    coverage = lit_coverage = 0.0;
    held = lit_held = false;
    dynamic = lit = vec3(0.0);
    vec3 sum_lit = vec3(0.0);
    float lit_weights = 0.0;
    float s = cache_level(p), whole = floor(s), f = s - whole;
    vec3 sum = vec3(0.0), sum_dynamic = vec3(0.0);
    float weights = 0.0;
    for (int l = 0; l < 2; l++)
    {
        float wl = l == 0 ? 1.0 - f : f;
        if (wl <= 0.0)
            continue;
        int level = int(whole) + l;
        float size = exp2(float(level));
        vec3 q = p / size - 0.5, base = floor(q), t = q - base;
        {
            int own = cache_entry(ivec3(floor(p / size)), level, cache_face_of(n));
            if (own >= 0 && uintBitsToFloat(rcache.words[cache_word(own, E_STATIC_COUNT)]) > 0.0)
                coverage += wl;
            if (own >= 0 && uintBitsToFloat(rcache.words[cache_word(own, E_LIT_STATIC_COUNT)]) > 0.0)
                lit_coverage += wl;
        }
        for (int corner = 0; corner < 8; corner++)
        {
            ivec3 o = ivec3(corner & 1, (corner >> 1) & 1, corner >> 2);
            vec3 tri = mix(1.0 - t, t, vec3(o));
            float wc = wl * tri.x * tri.y * tri.z;
            if (wc <= 0.0)
                continue;
            ivec3 c = ivec3(base) + o;
            for (int a = 0; a < 3; a++)
            {
                float wa = n[a] * n[a];
                if (wa <= 0.0)
                    continue;
                float w = wc * wa;
                int entry = cache_entry(c, level, cache_face(n, a));
                if (entry < 0 || uintBitsToFloat(rcache.words[cache_word(entry, E_STATIC_COUNT)]) <= 0.0)
                    continue;
                vec3 middle_of_samples = vec3(uintBitsToFloat(rcache.words[cache_word(entry, E_CENTROID)]),
                    uintBitsToFloat(rcache.words[cache_word(entry, E_CENTROID + 1u)]),
                    uintBitsToFloat(rcache.words[cache_word(entry, E_CENTROID + 2u)]));
                // (its samples on p's plane: a tent of the cell's side, the trilinear weights' own reach)
                w *= max(1.0 - abs(dot(middle_of_samples - p, n)) / size, 0.0);
                if (w <= 0.0)
                    continue;
                sum += w * cache_layer(entry, E_STATIC, n);
                sum_dynamic += w * cache_layer(entry, E_DYNAMIC, n);
                weights += w;
                if (uintBitsToFloat(rcache.words[cache_word(entry, E_LIT_STATIC_COUNT)]) > 0.0)
                {
                    sum_lit += w * (cache_lit_layer(entry, E_LIT_STATIC) + cache_lit_layer(entry, E_LIT_DYNAMIC));
                    lit_weights += w;
                }
            }
        }
    }
    if (lit_weights > 0.0)
    {
        lit_held = true;
        lit = sum_lit / lit_weights;
    }
    else
        lit_coverage = 0.0;
    if (weights <= 0.0)
    {
        coverage = 0.0;
        return vec3(0.0);
    }
    held = true;
    dynamic = sum_dynamic / weights;
    return sum / weights;
}

vec3 cache_query_layers(vec3 p, vec3 n, out float coverage, out vec3 dynamic, out bool held)
{
    vec3 lit;
    float lit_coverage;
    bool lit_held;
    return cache_query_all(p, n, coverage, dynamic, held, lit, lit_coverage, lit_held);
}

vec3 cache_query(vec3 p, vec3 n, out float coverage, out bool held)
{
    vec3 dynamic;
    vec3 e = cache_query_layers(p, n, coverage, dynamic, held);
    return e + dynamic;
}

#ifndef CACHE_READ_ONLY
// ---------- the update's writes

void cache_add(uint at, float v)
{
    if (v == 0.0)
        return;
    uint old = rcache.words[at];
    for (;;)
    {
        uint was = atomicCompSwap(rcache.words[at], old, floatBitsToUint(uintBitsToFloat(old) + v));
        if (was == old)
            break;
        old = was;
    }
}

// an entry found or made for a cell (-1: its bucket is full, marked for the resolve to make room)
int cache_claim(ivec3 c, int level, uint face)
{
    uint bucket, key = cache_key(c, level, face, bucket), first = CACHE_KEYS + bucket * CACHE_BUCKET;
    for (uint i = 0u; i < CACHE_BUCKET; i++)
        if (rcache.words[first + i] == key)
            return int(bucket * CACHE_BUCKET + i);
    for (uint i = 0u; i < CACHE_BUCKET; i++)
    {
        uint was = atomicCompSwap(rcache.words[first + i], 0u, key);
        if (was == 0u || was == key)
            return int(bucket * CACHE_BUCKET + i);
    }
    atomicOr(rcache.words[bucket], 1u);
    return -1;
}

// one sample of the radiance arriving at p (geometric normal n) from direction w, its static and dynamic parts, by
// weight (1 over w's density: 2 pi where uniform over n's hemisphere); moved: its path met a movable object; lit: with it one sample of p's direct irradiance
// over pi (the lit layers', static and dynamic: lit_static, lit_dynamic). Into p's entries at its level and the next
void cache_write(vec3 p, vec3 n, vec3 w, vec3 static_light, vec3 dynamic_light, bool moved, bool lit, vec3 lit_static,
    vec3 lit_dynamic, float weight)
{
    if (any(isnan(static_light)) || any(isinf(static_light)) || any(isnan(dynamic_light)) || any(isinf(dynamic_light)))
        return;
    lit = lit && !any(isnan(lit_static)) && !any(isinf(lit_static)) && !any(isnan(lit_dynamic)) &&
        !any(isinf(lit_dynamic));
    int whole = int(floor(cache_level(p)));
    uint face = cache_face_of(n);
    for (int l = 0; l < 2; l++)
    {
        int level = whole + l;
        float size = exp2(float(level));
        ivec3 c = ivec3(floor(p / size));
        int entry = cache_claim(c, level, face);
        if (entry < 0)
            continue;
        vec3 middle = (vec3(c) + 0.5) * size;
        for (int k = 0; k < 3; k++)
        {
            // (the same value by every writer: the cell's middle)
            rcache.words[cache_word(entry, E_MIDDLE + uint(k))] = floatBitsToUint(middle[k]);
            cache_add(cache_word(entry, E_SUM_OFFSET + uint(k)), p[k] - middle[k]);
        }
        for (int ch = 0; ch < 3; ch++)
        {
            float ls = weight * static_light[ch], ld = weight * dynamic_light[ch];
            uint s = cache_word(entry, E_SUM_STATIC + 4u * uint(ch)), d = cache_word(entry, E_SUM_DYNAMIC + 4u * uint(ch));
            cache_add(s, ls);
            cache_add(d, ld);
            for (int k = 0; k < 3; k++)
            {
                cache_add(s + 1u + uint(k), ls * w[k]);
                cache_add(d + 1u + uint(k), ld * w[k]);
            }
        }
        cache_add(cache_word(entry, E_SUM_COUNT), 1.0);
        if (lit)
        {
            for (int ch = 0; ch < 3; ch++)
            {
                cache_add(cache_word(entry, E_SUM_LIT_STATIC + uint(ch)), lit_static[ch]);
                cache_add(cache_word(entry, E_SUM_LIT_DYNAMIC + uint(ch)), lit_dynamic[ch]);
            }
            cache_add(cache_word(entry, E_SUM_LIT_COUNT), 1.0);
        }
        if (moved)
            atomicAdd(rcache.words[cache_word(entry, E_SUM_MOVED)], 1u);
    }
}
#endif
