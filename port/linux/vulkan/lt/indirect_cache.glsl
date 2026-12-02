// The radiance cache (v2; ~/dev/rt2-unified-design.md section 2B, plan step 4; xgpu_vulkan_lt_indirect.c): the one
// source of the indirect light (the light from everything but the lights themselves) at every traced hit: the
// bounce's hits, the reflections' hits, the first-person weapon's (its bounce), the light grid's (the transparents).
//
// Storage: a hash table of entries in a storage buffer (set 4, binding 2: xgpu_vulkan_rt.c's
// xgpu_vulkan_rt_radiance_cache), CACHE_BUCKETS buckets of CACHE_BUCKET entries, a cell's every face's entries at a
// level in its one bucket (cache_bucket_hash: a lookup's up to three faces of a cell are one bucket read). An entry is
// a cell of the world and a face: the cell a cube of side 2^level (world units) at its place, the face the axis its
// surfaces' geometric normal leans toward most, with its sign (so the two sides of a wall never share an entry: no
// light through it). Its level follows its distance from the eye (cache_level): CACHE_PATHS update paths a frame
// cover the whole sphere about the eye (the cells behind it too), so a cell subtends 4 pi / CACHE_PATHS steradians,
// never finer than the rays' own lift off a surface (ray_lift: below it two points are one). A cell's side then never
// depends on the screen's resolution.
//
// What an entry holds: the radiance arriving at its surfaces from the scene, as its first moments over the sphere of
// directions (SH L1: m0 = integral of L, m1 = integral of L w), per colour channel, in two layers: the static (the
// level's own light: the suns, the sky's dome, the level's light sources) and the dynamic (the dynamic lights, the
// flashlight, the objects' lamps). A surface of normal n there has the irradiance (over pi, the pass's units)
// E(n) / pi = m0 / (4 pi) + m1 . n / (2 pi) (the clamped cosine's SH L1 projection, Ramamoorthi and Hanrahan 2001), never
// less than 0 (light is never negative): evaluated with each hit's own normal, so a floor and a wall in one cell, or a
// bump's tilt, each see their own light.
//
// The lit layers: the direct irradiance over pi its surfaces receive from the lights themselves, every source,
// static (the level's light sources, the suns and fills, the narrow suns among them) and dynamic (the dynamic lights,
// the flashlight, the objects' lamps) apart as the indirect's. Kept per face as a mean (no direction: the hit's direct
// sample sums several lights), from the next-event samples the update already takes at each path's first hit (v1:
// indirect.glsl's cache_vertex). So with the hit's own albedo and emission an entry gives a point's whole outgoing
// light, emission + albedo x (lit + indirect), and a bounce's or a reflection's hit samples no light and traces no
// shadow ray itself where the cache holds it (indirect.glsl's hit_cached), as SHaRC's and Lumen's surface caches do, the texture's detail left to the reader's own material. The lit layers and
// the indirect ones never hold the same light: the indirect samples are what a ray meets (a surface's reflected
// light, the dome), never a light's own emission or a sun's disk.
//
// Updates (UPDATE, xgpu_vulkan_lt.c's frame, one draw of CACHE_PATHS texels): a path from a pixel of a stratum of
// the view; at each of its vertices one ray (uniform over the vertex's hemisphere: each sample's moments are 2 pi L
// and 2 pi L w, unbiased) and, at the hit, its direct light (next-event estimation, the unified light's) and the cache
// there (one lookup): one trace and one lookup a bounce, so the cache converges to the light of every bounce, a bounce
// a frame. Each vertex on the structure adds its sample into its entries (its level and the next: the lookups blend
// the two) with atomics.
// A path whose first entry is settled (known, no dynamic light in its reach, no movable object met:
// lt/indirect.glsl's cache_entry_settled) is drawn in its turn only, once in DYNAMIC_FRAMES frames (lt/indirect.glsl's
// rotation); every other path every frame.
//
// Resolve (RESOLVE, a texel a bucket): each entry's samples this frame merged into its means, counted:
// - static layer: an exact mean up to STATIC_COUNT samples (the level's light does not change), but where the entry's
//   samples met a movable object (an object instance: a door, a vehicle, a biped) within the dynamic layer's
//   history, its history is the dynamic layer's: what moves updates as fast as the dynamic light does;
// - dynamic layer: DYNAMIC_FRAMES frames' worth of samples (a moving light's bounce trails its direct light by no more
//   than the direct light's own history; a frame's worth the samples over the entry's age, the frames since its last),
//   started again where the dynamic lights about the entry change (a light came or went: its light-id hash), and let
//   go of where no sample came for as long after the rotation's turn it was owed (its light is of the past);
// - an entry is let go of only where its bucket overflowed this frame (no room for a new cell): one for each key that
//   found no room (a cell's faces share a bucket, where each face had its own: each new face waits a frame for its
//   room, as it did), the longest unwritten first.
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
// Open-air entries (CACHE_VOLUME, the face no surface has: the light grid's cells, the fog's and the transparents'
// light, read with no ray of their own, as SHaRC's volume does): a cell of the air in view. What a point in the air
// receives is the radiance arriving from every direction, the whole sphere (no surface hides half of it), so the
// entry holds the same moments as a face's, m0 = integral of L and m1 = integral of L w, over the sphere: each
// update sample uniform over it, of weight 4 pi. Its e0 (the mean over every normal of E / pi, the grid's quantity,
// the fluence over 4 pi) is m0 / (4 pi), and its e1 (3 x the mean of lum(E / pi) n) is lum(m1) / (2 pi): exact, no
// face sampled. Its static layer holds with it the point's own static direct light (the level's light sources, the wide
// suns and fills: the light grid reads it, where it samples only the dynamic lights and the narrow suns itself,
// lt/indirect.glsl's grid_main), one sample a write of the grid's own estimator (cache_write_cells' extra). Its lit
// layers hold, in its place (no surface: no direct irradiance of its own), the dome's share of e0, the sky's light its
// samples met unblocked, and that static direct light's (the fog's reference light's parts, lt/fog.glsl's
// fog_cell_light): the same words, the same merges. The samples come from the update's paths: each path one point on
// its pixel's eye ray in front of what the pixel shows (the air the grid reads), at a view distance uniform in its log
// from the near clip, one ray from it ending at its hit's light as a surface's samples do (the hit's direct light and
// the cache there), the dome where it leaves. The cells' side: one sample a cell a frame, as the faces' (above). The
// CACHE_PATHS points a frame fill the view's solid angle Omega times the log of its depth range ln(far / near); a
// cell of side a d at distance d takes a^2 of the one and a of the other, so a^3 = Omega ln(far / near) /
// CACHE_PATHS (cache_volume_level). Coverage as a face's: the cell holding the point has samples.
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
#define CACHE_ENTRY_WORDS 72u
// (the cache's words; the buffer is twice that: the second half the workbench's checkpoint's copy)
#define CACHE_WORDS (CACHE_DATA + CACHE_ENTRIES * CACHE_ENTRY_WORDS)
// an entry's words, laid out for the lookups' reads. An entry is 72 words (9 sectors of 32 bytes, the memory's
// smallest transfer; CACHE_DATA a whole number of sectors in), so each entry starts a sector and what a lookup reads
// of it (cache_query_all, cache_volume) is its first three sectors alone: the counts and the centroid (sector 0, all
// a rejected entry costs), the resolved layers (each channel's m0, m1 as 4 halves in 2 words) and the lit layers
// (each channel's mean as halves: r g, b). At 65 words an entry began anywhere in a sector and those reads were two
// runs, words 0-15 and 52-56, about 4.4 sectors an entry on average. Then the resolve's own words (the counts it
// alone reads, the frame it was last written (+1), the light-id hashes (static low 16, dynamic high 16), the frame
// its samples last met a movable object (+1), the cell's middle) in sector 3, and this frame's sums (floats, added
// by compare-and-swap) after them; then the entry's level and face (E_PLACE: the open-air clipmap's writer finds
// its cell by it, cache_air_write); the last 6 words unused. Every word holds what it held: no format changed
#define E_STATIC_COUNT 0u
#define E_LIT_STATIC_COUNT 1u
#define E_CENTROID 2u
#define E_STATIC 5u
#define E_DYNAMIC 11u
#define E_LIT_STATIC 17u
#define E_LIT_DYNAMIC 19u
#define E_DYNAMIC_COUNT 21u
#define E_LIT_DYNAMIC_COUNT 22u
#define E_STAMP 23u
#define E_HASHES 24u
#define E_MOVED 25u
#define E_MIDDLE 26u
#define E_SUM_COUNT 29u
#define E_SUM_MOVED 30u
#define E_SUM_LIT_COUNT 31u
#define E_SUM_STATIC 32u
#define E_SUM_DYNAMIC 44u
#define E_SUM_OFFSET 56u
#define E_SUM_LIT_STATIC 59u
#define E_SUM_LIT_DYNAMIC 62u
// (its level and face, (level + 512) << 3 | face, as the key's hash takes them (cache_bucket_hash); 0 none yet)
#define E_PLACE 65u
// the static layer's count: the resolved half's significand (11 bits) tells no more samples apart
#define STATIC_COUNT 2048.0

// The kernels that only read the cache (the grid's, the bounce's, the reflections': lt/indirect.glsl's parts but the
// cache's own) bind it readonly, not coherent: the update and the resolve that write it are other draws, whose writes
// the barriers between the draws make visible, so the readers' loads may go through the caches (coherent bypasses
// them: every lookup's eight bucket keys and its entries read from L2). Only the kernels that write it (the update,
// whose paths read entries other paths are adding to, and e1_indirect.frag's resolve, clear and copy) keep it coherent
#if defined(LT_PART_GRID) || defined(LT_PART_BOUNCE) || defined(LT_PART_SPECULAR) || defined(LT_PART_STORE)
#define CACHE_READ_ONLY
layout(set = 4, binding = 2, std430) restrict readonly buffer RadianceCache
#else
layout(set = 4, binding = 2, std430) coherent buffer RadianceCache
#endif
{
    uint words[];
} rcache;
// (the same buffer as 16-byte quads, for the keys' wide reads: cache_match. A bucket's CACHE_BUCKET keys are 8 words
// at CACHE_KEYS + 8 bucket, 32 bytes from a 32-byte boundary (the buffer bound at offset 0, CACHE_KEYS a multiple of
// 8 words: tools/test_rt2_cache_layout.py), so the two quads of a bucket are one sector)
#if defined(LT_PART_GRID) || defined(LT_PART_BOUNCE) || defined(LT_PART_SPECULAR) || defined(LT_PART_STORE)
layout(set = 4, binding = 2, std430) readonly buffer RadianceCacheKeys
#else
layout(set = 4, binding = 2, std430) coherent buffer RadianceCacheKeys
#endif
{
    uvec4 quads[];
} rcache_keys;
#ifdef CACHE_FLOAT_ATOMICS
// (the same buffer as floats, for the hardware's atomic add: cache_add)
layout(set = 4, binding = 2, std430) coherent buffer RadianceCacheFloats
{
    float words[];
} rcache_floats;
#endif

// The open-air clipmap (set 4, binding 6: xgpu_vulkan_rt.c's xgpu_vulkan_rt_cache_air; its shape this frame
// xgpu_vulkan_lt_indirect.c's indirect_air): the open-air entries the resolve holds (cache_volume's) laid out again
// each frame as dense cubes about the eye, one a level (a cascade), so the light grid's lookup reads each of its 8
// cells a level at its place, every read independent of the others, where the hash's was a bucket read, then its
// entry's, eight times (~/dev/rt2-round3-plan.md lever 3). A cascade's side is the reach of a level's lookups: a
// point reads level L where its continuous level s is in [L - 1, L + 1), so its distance d < 2^(L + 1) / a (a the
// open-air cells' angle, cache_volume_angle: d a <= 2^s), 2 / a cells of side 2^L from the eye; with the trilinear's
// corner, a cube of 2 ceil(2 / a + 1.5) + 1 cells a side about the eye's cell holds every cell a lookup reads at L.
// The cascades from ray_lift's least level (no cell is finer) to the far clip's (its corner ray's) plus one, the
// lowest let go of where the buffer has no room for them all. A level whose cells are not all in its cascade is read
// from the hash, as before (cache_volume).
// A cell's words: its entry's m0 (static + dynamic, each channel's sum of the two halves, as floats), its m1 summed
// by luminance (lum(m1), as floats), and its lit static layer's two words as the entry holds them (0 where it has no
// lit samples): 8 words, one sector; and its stamp (the frame's clipmap number, never one used before; 0 none) in a
// word apart, the stamps first. Only an entry whose static count is > 0 is written, so a cell whose stamp is not this
// frame's has no entry known (no cell outside its cube is written: none takes another's place). So the lookup sums
// the very terms cache_volume sums, in its order: the same answer (up to the floats' rounding where the compiler
// fuses m1's multiply-adds differently in the two kernels)
#ifdef CACHE_READ_ONLY
layout(set = 4, binding = 6, std430) readonly buffer CacheAir
#else
layout(set = 4, binding = 6, std430) coherent buffer CacheAir
#endif
{
    uint words[];
} cache_air;
#ifdef CACHE_READ_ONLY
// (the same buffer as 16-byte quads: a cell's 8 words two reads)
layout(set = 4, binding = 6, std430) readonly buffer CacheAirQuads
{
    uvec4 quads[];
} cache_air_quads;
#endif

// the clipmap's cells (its buffer's words: a stamp and 8 words a cell)
uint cache_air_cells()
{
    return uint(cache_air.words.length()) / 9u;
}

// this frame's clipmap stamp (pass.indirect[2].y: indirect_air's)
uint cache_air_stamp()
{
    return floatBitsToUint(pass.indirect[2].y);
}

// a cell's index in the clipmap at its level (side its cascades' side), -1 outside it (or no clipmap this frame:
// pass.indirect[2].z 0). pass.indirect[2].z the side | the cascades << 16, .w the lowest cascade's level
int cache_air_cell(ivec3 c, int level, out int side)
{
    uint shape = floatBitsToUint(pass.indirect[2].z);
    side = int(shape & 0xFFFFu);
    int cascade = level - floatBitsToInt(pass.indirect[2].w);
    if (side == 0 || cascade < 0 || cascade >= int(shape >> 16))
        return -1;
    ivec3 d = c - ivec3(floor(pass.camera[0].xyz / exp2(float(level)))) + (side - 1) / 2;
    if (any(lessThan(d, ivec3(0))) || any(greaterThanEqual(d, ivec3(side))))
        return -1;
    return ((cascade * side + d.z) * side + d.y) * side + d.x;
}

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

// the open-air entries' face (the key's three bits: the six faces 0 to 5, this the seventh)
#define CACHE_VOLUME 6u

// a triangle's solid angle seen from the origin, its corners' unit directions (Van Oosterom and Strackee 1983)
float triangle_solid_angle(vec3 a, vec3 b, vec3 c)
{
    float numerator = abs(dot(a, cross(b, c))), denominator = 1.0 + dot(a, b) + dot(a, c) + dot(b, c);
    return 2.0 * atan(numerator, denominator);
}

// the open-air cells' angle (a cell's side over its distance): a^3 = Omega ln(far / near) / CACHE_PATHS, Omega the
// view's solid angle (its window's four corner rays), near and far its clips (the light grid's: pass.camera's w)
float cache_volume_angle()
{
    vec3 c[4];
    for (int k = 0; k < 4; k++)
        c[k] = normalize(pass.camera[1].xyz + pass.camera[2].xyz * ((k & 1) != 0 ? 1.0 : -1.0) +
            pass.camera[3].xyz * ((k & 2) != 0 ? 1.0 : -1.0));
    float omega = triangle_solid_angle(c[0], c[1], c[3]) + triangle_solid_angle(c[0], c[3], c[2]);
    float near = max(pass.camera[0].w, 1.0e-4), far = max(pass.camera[1].w, 2.0 * near);
    return pow(omega * log(far / near) / float(CACHE_PATHS), 1.0 / 3.0);
}

// an open-air point's level, continuous (cache_level's, by the open-air cells' angle)
float cache_volume_level(vec3 p)
{
    return log2(max(distance(p, pass.camera[0].xyz) * cache_volume_angle(), ray_lift(p)));
}

// a normal's face along axis a (0 to 2): 2a, +1 where it points down that axis
uint cache_face(vec3 n, int a)
{
    return uint(2 * a) + (n[a] < 0.0 ? 1u : 0u);
}

// a normal's dominant axis
int cache_axis_of(vec3 n)
{
    vec3 m = abs(n);
    return m.x >= m.y && m.x >= m.z ? 0 : m.y >= m.z ? 1 : 2;
}

// a normal's dominant face
uint cache_face_of(vec3 n)
{
    return cache_face(n, cache_axis_of(n));
}

// a cell's part of its entries' keys (the same for its every level's face: cache_key_of)
uint cache_cell_hash(ivec3 c)
{
    uint h = cache_hash(uint(c.x) + 0x9e3779b9u);
    h = cache_hash(h ^ uint(c.y));
    return cache_hash(h ^ uint(c.z));
}

// a cell's bucket's hash at a level, from its cell's hash (cache_cell_hash): the same for the cell's six faces (one
// bucket read finds a lookup's up to three faces of a cell: cache_cell_entries), the open-air entries' (CACHE_VOLUME,
// read alone: cache_volume) their own. (Each face had its own bucket, so a lookup read up to three buckets a cell. A
// cell's six faces now sit in face 0's old bucket, its open-air entry in its old one)
uint cache_bucket_hash(uint cell, int level, uint face)
{
    return cache_hash(cell ^ ((uint(level + 512) << 3) | (face == CACHE_VOLUME ? CACHE_VOLUME : 0u)));
}

// a face's key (never 0) in its cell's bucket (g: cache_bucket_hash). The cell's faces' keys are told apart for sure:
// g ^ (k + face) is a different word for each face, and cache_hash is a bijection (each of its steps is: a shift-xor,
// a multiply by an odd number), so no two faces of a cell share a key (but where one's hash is 0 and is taken as 1, as
// before, 2^-32); two cells' keys meet as two cells' did, by chance alone (2^-32)
uint cache_key_in(uint g, uint face)
{
    uint check = cache_hash(g ^ (0x68e31da4u + face));
    return check == 0u ? 1u : check;
}

// an entry's key (never 0) and bucket, from its cell's hash (cache_cell_hash)
uint cache_key_of(uint cell, int level, uint face, out uint bucket)
{
    uint g = cache_bucket_hash(cell, level, face);
    bucket = g & (CACHE_BUCKETS - 1u);
    return cache_key_in(g, face);
}

// an entry's key (never 0) and bucket
uint cache_key(ivec3 c, int level, uint face, out uint bucket)
{
    return cache_key_of(cache_cell_hash(c), level, face, bucket);
}

// a bucket's keys (its 8 words, one sector: two 16-byte reads issued together, where a word at a time was eight
// loads each waited on in turn, the frame's hottest line)
void cache_bucket_keys(uint bucket, out uvec4 lo, out uvec4 hi)
{
    uint quad = (CACHE_KEYS + bucket * CACHE_BUCKET) >> 2;
    lo = rcache_keys.quads[quad];
    hi = rcache_keys.quads[quad + 1u];
}

// the entry of key in its bucket, from the bucket's keys (cache_bucket_keys): the first slot holding it, as the
// word-at-a-time search's first match (the lowest set bit of the slots' matches), -1 none
int cache_match(uint bucket, uint key, uvec4 lo, uvec4 hi)
{
    uvec4 one = uvec4(1u), none = uvec4(0u);
    uvec4 bits = mix(none, one << uvec4(0u, 1u, 2u, 3u), equal(lo, uvec4(key))) |
        mix(none, one << uvec4(4u, 5u, 6u, 7u), equal(hi, uvec4(key)));
    uint matches = bits.x | bits.y | bits.z | bits.w;
    return matches == 0u ? -1 : int(bucket * CACHE_BUCKET + uint(findLSB(matches)));
}

// an entry's index (-1 none)
int cache_entry(ivec3 c, int level, uint face)
{
    uint bucket, key = cache_key(c, level, face, bucket);
    uvec4 lo, hi;
    cache_bucket_keys(bucket, lo, hi);
    return cache_match(bucket, key, lo, hi);
}

// a cell's entries of the faces along the axes a normal leans toward (each axis a with wa[a] = n[a]^2 > 0, the
// lookup's own test; the others -2, not looked for): the cell's one bucket read (its faces share it:
// cache_bucket_hash), each face's key matched in it. Each entry the one cache_entry finds (the same bucket and key)
void cache_cell_entries(ivec3 c, int level, vec3 n, vec3 wa, out int entries[3])
{
    uint g = cache_bucket_hash(cache_cell_hash(c), level, 0u), bucket = g & (CACHE_BUCKETS - 1u);
    uvec4 lo, hi;
    cache_bucket_keys(bucket, lo, hi);
    for (int a = 0; a < 3; a++)
        entries[a] = wa[a] <= 0.0 ? -2 : cache_match(bucket, cache_key_in(g, cache_face(n, a)), lo, hi);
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
        // (the cell holding p, its dominant face's entry: the corner loop's own probe of that cell and face where it
        // makes one (the cell is a corner of p's 8, the axis one with n_a^2 > 0), else its own probe after it; -2
        // not yet looked for)
        ivec3 own_cell = ivec3(floor(p / size));
        int own_axis = cache_axis_of(n), own = -2;
        vec3 wa3 = n * n;
        for (int corner = 0; corner < 8; corner++)
        {
            ivec3 o = ivec3(corner & 1, (corner >> 1) & 1, corner >> 2);
            vec3 tri = mix(1.0 - t, t, vec3(o));
            float wc = wl * tri.x * tri.y * tri.z;
            if (wc <= 0.0)
                continue;
            ivec3 c = ivec3(base) + o;
            int entries[3];
            cache_cell_entries(c, level, n, wa3, entries);
            if (all(equal(c, own_cell)))
                own = entries[own_axis];
            for (int a = 0; a < 3; a++)
            {
                float wa = wa3[a];
                if (wa <= 0.0)
                    continue;
                float w = wc * wa;
                int entry = entries[a];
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
        if (own == -2)
            own = cache_entry(own_cell, level, cache_face(n, own_axis));
        if (own >= 0 && uintBitsToFloat(rcache.words[cache_word(own, E_STATIC_COUNT)]) > 0.0)
            coverage += wl;
        if (own >= 0 && uintBitsToFloat(rcache.words[cache_word(own, E_LIT_STATIC_COUNT)]) > 0.0)
            lit_coverage += wl;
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

#ifdef STORE_TAG
// the cache's two parts at p for normal n apart, each interpolated as cache_query_all interpolates it (the same
// entries, the same weights): the static one whole (its indirect and its lit layers summed: every static light and its
// bounces) returned, the dynamic one's indirect in dynamic and its lit layer in dynamic_lit; held false where no entry
// about p has samples. The light store's readers' (lt/store.glsl): where the store holds a hit's static light, the
// dynamic part alone is the cache's (lt/indirect.glsl's cache_whole); where it holds none, the static part the cache's
vec3 cache_query_parts(vec3 p, vec3 n, out vec3 dynamic, out vec3 dynamic_lit, out bool held)
{
    vec3 sum = vec3(0.0), sum_dynamic = vec3(0.0), sum_lit = vec3(0.0), sum_dynamic_lit = vec3(0.0);
    float weights = 0.0, lit_weights = 0.0;
    float s = cache_level(p), whole = floor(s), f = s - whole;
    vec3 wa3 = n * n;
    for (int l = 0; l < 2; l++)
    {
        float wl = l == 0 ? 1.0 - f : f;
        if (wl <= 0.0)
            continue;
        int level = int(whole) + l;
        float size = exp2(float(level));
        vec3 q = p / size - 0.5, base = floor(q), t = q - base;
        for (int corner = 0; corner < 8; corner++)
        {
            ivec3 o = ivec3(corner & 1, (corner >> 1) & 1, corner >> 2);
            vec3 tri = mix(1.0 - t, t, vec3(o));
            float wc = wl * tri.x * tri.y * tri.z;
            if (wc <= 0.0)
                continue;
            int entries[3];
            cache_cell_entries(ivec3(base) + o, level, n, wa3, entries);
            for (int a = 0; a < 3; a++)
            {
                int entry = entries[a];
                if (wa3[a] <= 0.0 || entry < 0 || uintBitsToFloat(rcache.words[cache_word(entry, E_STATIC_COUNT)]) <= 0.0)
                    continue;
                vec3 middle_of_samples = vec3(uintBitsToFloat(rcache.words[cache_word(entry, E_CENTROID)]),
                    uintBitsToFloat(rcache.words[cache_word(entry, E_CENTROID + 1u)]),
                    uintBitsToFloat(rcache.words[cache_word(entry, E_CENTROID + 2u)]));
                float w = wc * wa3[a] * max(1.0 - abs(dot(middle_of_samples - p, n)) / size, 0.0);
                if (w <= 0.0)
                    continue;
                sum += w * cache_layer(entry, E_STATIC, n);
                sum_dynamic += w * cache_layer(entry, E_DYNAMIC, n);
                weights += w;
                if (uintBitsToFloat(rcache.words[cache_word(entry, E_LIT_STATIC_COUNT)]) > 0.0)
                {
                    sum_lit += w * cache_lit_layer(entry, E_LIT_STATIC);
                    sum_dynamic_lit += w * cache_lit_layer(entry, E_LIT_DYNAMIC);
                    lit_weights += w;
                }
            }
        }
    }
    held = weights > 0.0;
    dynamic = held ? sum_dynamic / weights : vec3(0.0);
    dynamic_lit = lit_weights > 0.0 ? sum_dynamic_lit / lit_weights : vec3(0.0);
    return (held ? sum / weights : vec3(0.0)) + (lit_weights > 0.0 ? sum_lit / lit_weights : vec3(0.0));
}
#endif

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

// the open-air light at p (the light grid's lookup): the indirect and the static direct light's e0 (the mean over
// every normal of its irradiance over pi: m0 / (4 pi)) and e1 (lum(m1) / (2 pi)), and the dome's and the static
// direct light's share of e0 (sky), interpolated over the open-air entries about p (trilinear, the two levels
// blended) whose samples are known; coverage the share known (the cell holding p has samples, by the levels'
// weights); false where no entry about p holds any
bool cache_volume(vec3 p, out vec3 e0, out vec3 e1, out vec3 sky, out float coverage)
{
    e0 = e1 = sky = vec3(0.0);
    coverage = 0.0;
    float s = cache_volume_level(p), whole = floor(s), f = s - whole, weights = 0.0;
    const vec3 lum = vec3(0.2126, 0.7152, 0.0722);
    for (int l = 0; l < 2; l++)
    {
        float wl = l == 0 ? 1.0 - f : f;
        if (wl <= 0.0)
            continue;
        int level = int(whole) + l;
        float size = exp2(float(level));
        vec3 q = p / size - 0.5, base = floor(q), t = q - base;
        ivec3 own_cell = ivec3(floor(p / size));
#ifdef CACHE_READ_ONLY
        // (the clipmap, where it holds the level's 8 cells (cache_air_cell; the cell holding p one of them: floor(q +
        // 0.5)): the terms the loop below sums, in its order, each cell's stamp and words read at its place)
        int side, first = cache_air_cell(ivec3(base), level, side), last = cache_air_cell(ivec3(base) + 1, level, side);
        ivec3 own_at = own_cell - ivec3(base);
        if (first >= 0 && last >= 0 && all(greaterThanEqual(own_at, ivec3(0))) && all(lessThanEqual(own_at, ivec3(1))))
        {
            uint cells = cache_air_cells(), now = cache_air_stamp();
            for (int corner = 0; corner < 8; corner++)
            {
                ivec3 o = ivec3(corner & 1, (corner >> 1) & 1, corner >> 2);
                vec3 tri = mix(1.0 - t, t, vec3(o));
                float w = wl * tri.x * tri.y * tri.z;
                uint at = uint(first + o.x + side * (o.y + side * o.z));
                if (w <= 0.0 || cache_air.words[at] != now)
                    continue;
                uvec4 lo = cache_air_quads.quads[(cells >> 2u) + 2u * at],
                    hi = cache_air_quads.quads[(cells >> 2u) + 2u * at + 1u];
                vec3 m0 = uintBitsToFloat(lo.xyz), m1 = vec3(uintBitsToFloat(lo.w), uintBitsToFloat(hi.xy));
                e0 += w * m0 / (4.0 * 3.14159265);
                e1 += w * m1 / (2.0 * 3.14159265);
                // (0 where its entry has no lit samples: w x 0 adds nothing, as the hash's skip)
                sky += w * max(vec3(unpackHalf2x16(hi.z), unpackHalf2x16(hi.w).x), vec3(0.0));
                weights += w;
            }
            if (cache_air.words[uint(first + own_at.x + side * (own_at.y + side * own_at.z))] == now)
                coverage += wl;
            continue;
        }
#endif
        // (the cell holding p's entry: the corner loop's probe of it where it makes one, else its own; -2 not yet)
        int own = -2;
        for (int corner = 0; corner < 8; corner++)
        {
            ivec3 o = ivec3(corner & 1, (corner >> 1) & 1, corner >> 2);
            vec3 tri = mix(1.0 - t, t, vec3(o));
            float w = wl * tri.x * tri.y * tri.z;
            if (w <= 0.0)
                continue;
            int entry = cache_entry(ivec3(base) + o, level, CACHE_VOLUME);
            if (all(equal(ivec3(base) + o, own_cell)))
                own = entry;
            if (entry < 0 || uintBitsToFloat(rcache.words[cache_word(entry, E_STATIC_COUNT)]) <= 0.0)
                continue;
            vec3 m0, m1 = vec3(0.0);
            for (int c = 0; c < 3; c++)
            {
                uint at = cache_word(entry, E_STATIC + 2u * uint(c)), dt = cache_word(entry, E_DYNAMIC + 2u * uint(c));
                vec2 a = unpackHalf2x16(rcache.words[at]) + unpackHalf2x16(rcache.words[dt]);
                vec2 b = unpackHalf2x16(rcache.words[at + 1u]) + unpackHalf2x16(rcache.words[dt + 1u]);
                m0[c] = a.x;
                m1 += lum[c] * vec3(a.y, b.x, b.y);
            }
            e0 += w * m0 / (4.0 * 3.14159265);
            e1 += w * m1 / (2.0 * 3.14159265);
            if (uintBitsToFloat(rcache.words[cache_word(entry, E_LIT_STATIC_COUNT)]) > 0.0)
                sky += w * cache_lit_layer(entry, E_LIT_STATIC);
            weights += w;
        }
        if (own == -2)
            own = cache_entry(own_cell, level, CACHE_VOLUME);
        if (own >= 0 && uintBitsToFloat(rcache.words[cache_word(own, E_STATIC_COUNT)]) > 0.0)
            coverage += wl;
    }
    if (weights <= 0.0)
    {
        coverage = 0.0;
        return false;
    }
    e0 = max(e0 / weights, vec3(0.0));
    e1 /= weights;
    sky /= weights;
    return true;
}

#ifndef CACHE_READ_ONLY
// ---------- the update's writes

// v added to the float at word at, atomically: the device's float add where it has one (CACHE_FLOAT_ATOMICS,
// e1_indirect_cache_atomic.frag: one atomic, where the loop below retries each time another path's add came
// between its read and its swap; on b30 the update 4.1 to 3.4 ms), else a compare-and-swap loop. The same adds
// either way, in the order the paths make them (which no frame fixes)
void cache_add(uint at, float v)
{
    if (v == 0.0)
        return;
#ifdef CACHE_FLOAT_ATOMICS
    atomicAdd(rcache_floats.words[at], v);
#else
    uint old = rcache.words[at];
    for (;;)
    {
        uint was = atomicCompSwap(rcache.words[at], old, floatBitsToUint(uintBitsToFloat(old) + v));
        if (was == old)
            break;
        old = was;
    }
#endif
}

// an open-air entry's cell into the clipmap (cache_resolve_main's, after its merges and evictions: the entry as the
// lookups then read it), where it is in the clipmap and has samples: its words as cache_volume sums them, then its
// stamp (the clipmap's note, above cache_hash)
void cache_air_write(int entry)
{
    uint place = rcache.words[cache_word(entry, E_PLACE)];
    if (place == 0u || (place & 7u) != CACHE_VOLUME ||
        uintBitsToFloat(rcache.words[cache_word(entry, E_STATIC_COUNT)]) <= 0.0)
        return;
    int level = int(place >> 3) - 512, side;
    float size = exp2(float(level));
    // (its cell from its middle, (c + 0.5) 2^level: exact)
    vec3 middle = vec3(uintBitsToFloat(rcache.words[cache_word(entry, E_MIDDLE)]),
        uintBitsToFloat(rcache.words[cache_word(entry, E_MIDDLE + 1u)]),
        uintBitsToFloat(rcache.words[cache_word(entry, E_MIDDLE + 2u)]));
    int cell = cache_air_cell(ivec3(floor(middle / size)), level, side);
    if (cell < 0)
        return;
    const vec3 lum = vec3(0.2126, 0.7152, 0.0722);
    vec3 m0, m1 = vec3(0.0);
    for (int c = 0; c < 3; c++)
    {
        uint at = cache_word(entry, E_STATIC + 2u * uint(c)), dt = cache_word(entry, E_DYNAMIC + 2u * uint(c));
        vec2 a = unpackHalf2x16(rcache.words[at]) + unpackHalf2x16(rcache.words[dt]);
        vec2 b = unpackHalf2x16(rcache.words[at + 1u]) + unpackHalf2x16(rcache.words[dt + 1u]);
        m0[c] = a.x;
        m1 += lum[c] * vec3(a.y, b.x, b.y);
    }
    bool lit = uintBitsToFloat(rcache.words[cache_word(entry, E_LIT_STATIC_COUNT)]) > 0.0;
    uint data = cache_air_cells() + 8u * uint(cell);
    for (int k = 0; k < 3; k++)
    {
        cache_air.words[data + uint(k)] = floatBitsToUint(m0[k]);
        cache_air.words[data + 3u + uint(k)] = floatBitsToUint(m1[k]);
    }
    cache_air.words[data + 6u] = lit ? rcache.words[cache_word(entry, E_LIT_STATIC)] : 0u;
    cache_air.words[data + 7u] = lit ? rcache.words[cache_word(entry, E_LIT_STATIC + 1u)] : 0u;
    cache_air.words[uint(cell)] = cache_air_stamp();
}

// the clipmap's stamps let go of (CACHE_CLEAR's, a texel a bucket: every CACHE_BUCKETS-th stamp from the bucket's;
// a new buffer's words are undefined, and the cache cleared starts its clipmap again too). Only where the frame has
// a clipmap buffer (its stamp not 0: indirect_air's; else binding 6 is the hit table's stand-in)
void cache_air_clear(uint bucket)
{
    if (cache_air_stamp() == 0u)
        return;
    for (uint k = bucket; k < cache_air_cells(); k += CACHE_BUCKETS)
        cache_air.words[k] = 0u;
}

// an entry found or made for a cell (-1: its bucket is full, marked for the resolve to make room: the key's bit of the
// bucket's word (its low 5 bits), so the resolve makes room for each key that found none: cache_resolve_main)
int cache_claim(ivec3 c, int level, uint face)
{
    uint bucket, key = cache_key(c, level, face, bucket), first = CACHE_KEYS + bucket * CACHE_BUCKET;
    // (found: the bucket's keys in one read (cache_match), where the claims below are each a word's own atomic. A
    // key another path claims meanwhile is the same race the word-at-a-time reads had: the claims' was == key
    // finds it)
    uvec4 lo, hi;
    cache_bucket_keys(bucket, lo, hi);
    int found = cache_match(bucket, key, lo, hi);
    if (found >= 0)
        return found;
    for (uint i = 0u; i < CACHE_BUCKET; i++)
    {
        uint was = atomicCompSwap(rcache.words[first + i], 0u, key);
        if (was == 0u || was == key)
            return int(bucket * CACHE_BUCKET + i);
    }
    atomicOr(rcache.words[bucket], 1u << (key & 31u));
    return -1;
}

// one sample of the radiance arriving at p from direction w, its static and dynamic parts, by weight (1 over w's
// density: 2 pi where uniform over a face's hemisphere, 4 pi over an open-air point's sphere); moved: its path met a
// movable object; lit: with it one sample of the lit layers' (static and dynamic: lit_static, lit_dynamic). Into the
// face's entries about p at its level (whole) and the next.
// extra (an open-air point's, 0 else): with it, in the static moments, the point's static direct light, one sample
// of it as the light grid's own: E(n), the irradiance over pi of a plane there facing extra_n, n uniform over the
// sphere (cache_update_main's given step). Its moments' unbiased samples, by the same weight 4 pi: for a light whose
// integral of L is Phi from direction u, E(n) = Phi max(n . u, 0) / pi, and over a uniform n the mean of
// max(n . u, 0) is 1 / 4 and of max(n . u, 0) n is u / 6 (the integral of cos^2 over a hemisphere, 2 pi / 3, over
// 4 pi); so 4 pi E(n) has the mean Phi = m0, and 4 pi x 3/2 E(n) n the mean Phi u = m1, per channel. The open-air
// entry's e0 = m0 / (4 pi) and e1 = lum(m1) / (2 pi) then hold the direct light's mean E and 3 lum(E) n, the very
// quantities the grid's own sample estimates (grid_main's front)
void cache_write_cells(vec3 p, int whole, uint face, vec3 w, vec3 static_light, vec3 dynamic_light, vec3 extra,
    vec3 extra_n, bool moved, bool lit, vec3 lit_static, vec3 lit_dynamic, float weight)
{
    if (any(isnan(static_light)) || any(isinf(static_light)) || any(isnan(dynamic_light)) || any(isinf(dynamic_light))
        || any(isnan(extra)) || any(isinf(extra)))
        return;
    lit = lit && !any(isnan(lit_static)) && !any(isinf(lit_static)) && !any(isnan(lit_dynamic)) &&
        !any(isinf(lit_dynamic));
    for (int l = 0; l < 2; l++)
    {
        int level = whole + l;
        float size = exp2(float(level));
        ivec3 c = ivec3(floor(p / size));
        int entry = cache_claim(c, level, face);
        if (entry < 0)
            continue;
        vec3 middle = (vec3(c) + 0.5) * size;
        // (the same value by every writer: its level and face)
        rcache.words[cache_word(entry, E_PLACE)] = (uint(level + 512) << 3) | face;
        for (int k = 0; k < 3; k++)
        {
            // (the same value by every writer: the cell's middle)
            rcache.words[cache_word(entry, E_MIDDLE + uint(k))] = floatBitsToUint(middle[k]);
            cache_add(cache_word(entry, E_SUM_OFFSET + uint(k)), p[k] - middle[k]);
        }
        for (int ch = 0; ch < 3; ch++)
        {
            float ls = weight * static_light[ch], ld = weight * dynamic_light[ch], lx = weight * extra[ch];
            uint s = cache_word(entry, E_SUM_STATIC + 4u * uint(ch)), d = cache_word(entry, E_SUM_DYNAMIC + 4u * uint(ch));
            cache_add(s, ls + lx);
            cache_add(d, ld);
            for (int k = 0; k < 3; k++)
            {
                cache_add(s + 1u + uint(k), ls * w[k] + 1.5 * lx * extra_n[k]);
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

// a surface's sample at p (geometric normal n: its face), its lit layers' p's direct irradiance over pi
void cache_write(vec3 p, vec3 n, vec3 w, vec3 static_light, vec3 dynamic_light, bool moved, bool lit, vec3 lit_static,
    vec3 lit_dynamic, float weight)
{
    cache_write_cells(p, int(floor(cache_level(p))), cache_face_of(n), w, static_light, dynamic_light, vec3(0.0),
        vec3(0.0), moved, lit, lit_static, lit_dynamic, weight);
}

// an open-air point's sample (uniform over the sphere: weight 4 pi), its lit layer's the dome's share (sky: the
// sample's light where its ray left the scene, else 0)
void cache_write_volume(vec3 p, vec3 w, vec3 static_light, vec3 dynamic_light, bool moved, vec3 sky)
{
    cache_write_cells(p, int(floor(cache_volume_level(p))), CACHE_VOLUME, w, static_light, dynamic_light, vec3(0.0),
        vec3(0.0), moved, true, sky, vec3(0.0), 4.0 * 3.14159265);
}
#endif
