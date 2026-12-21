// LT2_PT_SHARC.GLSL
//
// Secondary-Hit World-Space Spatial Hash Radiance Cache (SHaRC) for the wavefront Vulkan path tracer.
// Included after lt2_common.glsl by wavefront shading kernels (lt2_pt_wf_shade_bsp.comp,
// lt2_pt_wf_shade_model.comp) and the per-frame resolve/evict pass (lt2_pt_sharc_resolve.comp).
//
// Storage layout in lt2_buffers[SHARC_BUF] (LT2_BUFFER_OWN_STILL + 0 = slot 3, unused during PT):
//   262,144 buckets split SoA across two contiguous 4.0 MiB halves = 8,388,608 bytes (8.0 MiB):
//
//   Half 0 [0 .. 4 MiB) — Read-Hot Cache Table (SHARC_READ_WORDS = 4u, 16 B/bucket, 8 buckets/128B line):
//     r_at = SHARC_READ_AT(bucket) = bucket * 4u
//     Word [r_at + 0u] key_lo      : non-zero packed spatial key low (0u = empty bucket)
//     Word [r_at + 1u] key_hi      : non-zero packed spatial key high (exact cell coords + normal bin + LOD)
//     Word [r_at + 2u] resolved_rg : packHalf2x16(vec2(rad.r, rad.g)), sign bits hold the refresh state
//     Word [r_at + 3u] resolved_bn : (packHalf2x16(vec2(rad.b, 0.0)) & 0xFFFFu)
//                                    | ((frame_age & 0xFFu) << 16u)
//                                    | ((history_n & 0xFFu) << 24u)
//
//   Half 1 [4 MiB .. 8 MiB) — Write-Hot Atomic Accumulator Table (SHARC_ACCUM_WORDS = 4u, 16 B/bucket):
//     a_at = SHARC_ACCUM_AT(bucket) = SHARC_ACCUM_BASE + bucket * 4u
//     Word [a_at + 0u] accum_r     : atomic fixed-point accumulated linear R (scale = SHARC_SCALE)
//     Word [a_at + 1u] accum_g     : atomic fixed-point accumulated linear G
//     Word [a_at + 2u] accum_b     : atomic fixed-point accumulated linear B
//     Word [a_at + 3u] accum_n     : atomic sample count added this frame (capped at SHARC_MAX_ACCUM_SAMPLES)

#ifndef LT2_PT_SHARC_GLSL
#define LT2_PT_SHARC_GLSL

// Wave 22C: Light-change & variance-aware fast-reacting SHaRC (default ON = 1).
#ifndef HALO_PT_SHARC_FAST_REACT
#define HALO_PT_SHARC_FAST_REACT 1
#endif

#define SHARC_BUF                 (LT2_BUFFER_OWN_STILL + 0)
#define SHARC_BUCKETS             262144u
#define SHARC_BUCKET_MASK         (SHARC_BUCKETS - 1u)
#define SHARC_READ_WORDS          4u
#define SHARC_ACCUM_WORDS         4u
#define SHARC_ACCUM_BASE          (SHARC_BUCKETS * SHARC_READ_WORDS)
#define SHARC_BUFFER_BYTES        (SHARC_BUCKETS * (SHARC_READ_WORDS + SHARC_ACCUM_WORDS) * 4u)
#define SHARC_READ_AT(bucket)     ((bucket) * SHARC_READ_WORDS)
#define SHARC_ACCUM_AT(bucket)    (SHARC_ACCUM_BASE + (bucket) * SHARC_ACCUM_WORDS)

#define SHARC_W_KEY_LO            0u
#define SHARC_W_KEY_HI            1u
#define SHARC_W_RESOLVED_RG       2u
#define SHARC_W_RESOLVED_BN       3u

#define SHARC_W_ACCUM_R           0u
#define SHARC_W_ACCUM_G           1u
#define SHARC_W_ACCUM_B           2u
#define SHARC_W_ACCUM_N           3u

#define SHARC_SCALE               1024.0
#define SHARC_MIN_SAMPLES         4u
#define SHARC_PROBE_LIMIT         8u
#define SHARC_MAX_RADIANCE        16.0
#define SHARC_MAX_ACCUM_SAMPLES   4096u

#define SHARC_BASE_CELL           0.30
#define SHARC_DIST_SCALE          0.040
#define SHARC_MAX_LOD             7

#define SHARC_DEFAULT_MAX_HISTORY 64u
#define SHARC_DEFAULT_MAX_AGE     180u

// Quantize geometric face normal into 6 axis-aligned directions (0..5: +X, -X, +Y, -Y, +Z, -Z)
// so opposing walls and orthogonal floor/wall corners never share a cache cell.
uint sharc_normal_bin(vec3 face)
{
    vec3 a = abs(face);
    if (a.x >= a.y && a.x >= a.z)
        return face.x >= 0.0 ? 0u : 1u;
    if (a.y >= a.z)
        return face.y >= 0.0 ? 2u : 3u;
    return face.z >= 0.0 ? 4u : 5u;
}

// On sloped outdoor geometry (dunes, cliffs, boulders, foliage) whose face normal sits within
// ~12 degrees of a 45-degree boundary between two cube-face normal bins, return the secondary
// bin so neighboring displaced triangles in the same voxel do not split across bin seams.
// Axis-aligned indoor walls and floors have second_axis << primary_axis and return false.
bool sharc_alt_normal_bin(vec3 face, out uint alt_bin)
{
    vec3 a = abs(face);
    if (a.x >= a.y && a.x >= a.z)
    {
        if (a.y >= a.z)
        {
            alt_bin = face.y >= 0.0 ? 2u : 3u;
            return a.y >= 0.65 * a.x;
        }
        alt_bin = face.z >= 0.0 ? 4u : 5u;
        return a.z >= 0.65 * a.x;
    }
    if (a.y >= a.z)
    {
        if (a.x >= a.z)
        {
            alt_bin = face.x >= 0.0 ? 0u : 1u;
            return a.x >= 0.65 * a.y;
        }
        alt_bin = face.z >= 0.0 ? 4u : 5u;
        return a.z >= 0.65 * a.y;
    }
    if (a.x >= a.y)
    {
        alt_bin = face.x >= 0.0 ? 0u : 1u;
        return a.x >= 0.65 * a.z;
    }
    alt_bin = face.y >= 0.0 ? 2u : 3u;
    return a.y >= 0.65 * a.z;
}

// Scale SHaRC effective distance by vertical FOV (1.0 across all standard unscoped FOVs
// >= 70 deg H-FOV at 16:9 where tan(fov_y/2) >= 0.38; shrinks down to 0.25 under 4x-10x
// sniper scope zoom) so zoomed distant terrain/foliage gets appropriately finer voxels
// instead of collapsing the entire zoomed viewport into a few giant 2.4-4.8 wu buckets.
float sharc_fov_scale()
{
    float axis_len = max(length(camera_axis(pass.camera[1].xyz, pass.camera[2].xyz, pass.camera[3].xyz)), 1.0e-4);
    float tan_y = length(pass.camera[3].xyz) / axis_len;
    return clamp(tan_y * (1.0 / 0.38), 0.25, 1.0);
}

// Compute adaptive distance-based 64-bit collision-free spatial key and initial bucket index
// for an explicit quantized normal bin and LOD bias.
// Returns uvec3(key_lo, key_hi, base_idx):
//   .x = key_lo (always non-zero; 0u denotes an empty bucket)
//   .y = key_hi (always non-zero; exact cell coordinates + normal bin + LOD)
//   .z = base_idx in [0, SHARC_BUCKETS - 1]
uvec3 sharc_hash_key_bin(vec3 p, uint norm_bin, vec3 cam_pos, int lod_bias)
{
    float dist = length(p - cam_pos) * sharc_fov_scale();
    float target_cell = max(SHARC_BASE_CELL, dist * SHARC_DIST_SCALE);
    int lod = clamp(int(floor(log2(target_cell / SHARC_BASE_CELL))) + lod_bias, 0, SHARC_MAX_LOD);
    float cell = SHARC_BASE_CELL * exp2(float(lod));

    ivec3 grid = clamp(ivec3(floor(p / cell)), ivec3(-131072), ivec3(131071));
    uint ulod = uint(lod) & 0x7u;

    uint ux = uint(grid.x) & 0x3FFFFu;
    uint uy = uint(grid.y) & 0x3FFFFu;
    uint uz = uint(grid.z) & 0x3FFFFu;

    // Exact 62-bit bijective packing of (grid.xyz in [-131072, 131071], norm_bin in 0..5, lod in 0..7).
    // Bit 0 is forced to 1u in both words so neither key_lo nor key_hi can ever be 0u.
    uint key_lo = 1u | (norm_bin << 1u) | (ulod << 4u) | (ux << 7u) | ((uy & 0x7Fu) << 25u);
    uint key_hi = 1u | ((uy >> 7u) << 1u) | (uz << 12u);

    uint base_idx = pcg4d(uvec4(key_lo, key_hi, 0x53484152u, 0x43414348u)).x & SHARC_BUCKET_MASK;
    return uvec3(key_lo, key_hi, base_idx);
}

uvec3 sharc_hash_key_lod(vec3 p, vec3 face, vec3 cam_pos, int lod_bias)
{
    return sharc_hash_key_bin(p, sharc_normal_bin(face), cam_pos, lod_bias);
}

// Exact bijective inverse of sharc_hash_key_lod: decode world-space voxel center and cell size
// directly from (key_lo, key_hi) with zero extra VRAM.
vec3 sharc_decode_cell_center(uint key_lo, uint key_hi, out float cell_size)
{
    uint ulod = (key_lo >> 4u) & 0x7u;
    cell_size = SHARC_BASE_CELL * exp2(float(ulod));
    uint ux = (key_lo >> 7u) & 0x3FFFFu;
    uint uy = ((key_lo >> 25u) & 0x7Fu) | (((key_hi >> 1u) & 0x7FFu) << 7u);
    uint uz = (key_hi >> 12u) & 0x3FFFFu;
    int gx = int(ux << 14u) >> 14;
    int gy = int(uy << 14u) >> 14;
    int gz = int(uz << 14u) >> 14;
    return (vec3(float(gx), float(gy), float(gz)) + 0.5) * cell_size;
}

float sharc_cell_size(vec3 p, vec3 cam_pos)
{
    float dist = length(p - cam_pos) * sharc_fov_scale();
    float target_cell = max(SHARC_BASE_CELL, dist * SHARC_DIST_SCALE);
    int lod = clamp(int(floor(log2(target_cell / SHARC_BASE_CELL))), 0, SHARC_MAX_LOD);
    return SHARC_BASE_CELL * exp2(float(lod));
}

// Stochastic tangent-plane jitter within +-0.22 cell to soften axis-aligned voxel grid
// boundaries without leaking bright adjacent-room light through angled panel seams.
vec3 sharc_jitter_pos(vec3 p, vec3 face, vec3 cam_pos, vec2 xi)
{
    float cell = sharc_cell_size(p, cam_pos);
    vec3 up = abs(face.z) < 0.99 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0);
    vec3 t = normalize(cross(up, face));
    vec3 b = cross(face, t);
    vec2 off = clamp(xi - 0.5, vec2(-0.5), vec2(0.5)) * (0.44 * cell);
    return p + t * off.x + b * off.y;
}

uvec3 sharc_hash_key(vec3 p, vec3 face, vec3 cam_pos)
{
    return sharc_hash_key_lod(p, face, cam_pos, 0);
}

// Radiance is nonnegative. Keep two bits of temporal evidence in the sign
// bits of R and G, and a 1-bit dynamic-light-zone flag in the unused sign bit of B
// (bit 15 of resolved_bn), leaving all three half magnitudes and age/count intact.
#define SHARC_UNCERTAIN    0u
#define SHARC_MATCH        1u
#define SHARC_STABLE       2u
#define SHARC_CHANGED      3u
#define SHARC_FLAG_DYNAMIC 0x8000u

uint sharc_state(uint rg)
{
    return ((rg >> 15u) & 1u) | ((rg >> 30u) & 2u);
}

bool sharc_has_dynamic(uint resolved_bn)
{
    return (resolved_bn & SHARC_FLAG_DYNAMIC) != 0u;
}

uint sharc_pack_rg(vec2 rg, uint state)
{
    return (packHalf2x16(max(rg, vec2(0.0))) & 0x7FFF7FFFu) | ((state & 1u) << 15u) | ((state & 2u) << 30u);
}

vec3 sharc_unpack_radiance(uint resolved_rg, uint resolved_bn)
{
    vec2 rg = unpackHalf2x16(resolved_rg & 0x7FFF7FFFu);
    float b = unpackHalf2x16(resolved_bn & 0x7FFFu).x;
    return vec3(rg, b);
}

uint sharc_pack_bn_ex(float b, uint frame_age, uint history_n, bool dyn_flag)
{
    uint b16 = (packHalf2x16(vec2(max(b, 0.0), 0.0)) & 0x7FFFu) | (dyn_flag ? SHARC_FLAG_DYNAMIC : 0u);
    return b16 | ((frame_age & 0xFFu) << 16u) | ((history_n & 0xFFu) << 24u);
}

uint sharc_pack_bn(float b, uint frame_age, uint history_n)
{
    return sharc_pack_bn_ex(b, frame_age, history_n, false);
}

void sharc_add_sample(uint a_at, vec3 rad)
{
    uvec3 q = uvec3(round(rad * SHARC_SCALE));
    uint count = 1u;
#ifdef WF_HAVE_SUBGROUP_SHARC
    // Combine hot voxels while each reduction removes at least four
    // writers. As soon as addresses scatter, let the remaining lanes
    // update their cells concurrently. Bound the loop even on drivers
    // without maximal reconvergence. Round before summing.
    for (uint i = 0u; i < 8u; ++i)
    {
        bool same = a_at == subgroupBroadcastFirst(a_at);
        if (subgroupBallotBitCount(subgroupBallot(same)) < 4u)
            break;
        if (same)
        {
            q = subgroupAdd(q);
            count = subgroupAdd(1u);
            if (!subgroupElect())
                return;
            break;
        }
    }
#endif
    if (atomicOr(lt2_buffers[SHARC_BUF].words[a_at + SHARC_W_ACCUM_N], 0u) >= SHARC_MAX_ACCUM_SAMPLES)
        return;
    if (q.r != 0u)
        atomicAdd(lt2_buffers[SHARC_BUF].words[a_at + SHARC_W_ACCUM_R], q.r);
    if (q.g != 0u)
        atomicAdd(lt2_buffers[SHARC_BUF].words[a_at + SHARC_W_ACCUM_G], q.g);
    if (q.b != 0u)
        atomicAdd(lt2_buffers[SHARC_BUF].words[a_at + SHARC_W_ACCUM_B], q.b);
    atomicAdd(lt2_buffers[SHARC_BUF].words[a_at + SHARC_W_ACCUM_N], count);
}

// Shading overlaps bucket insertion. Only those passes need atomic key
// reads. Resolved radiance and history are immutable until the resolve pass.
uint sharc_load_key(uint word)
{
#ifdef WF_HAVE_SUBGROUP_SHARC
    return atomicOr(lt2_buffers[SHARC_BUF].words[word], 0u);
#else
    return lt2_buffers[SHARC_BUF].words[word];
#endif
}

// Canonical read-only cell probe in the read-hot table (for post-resolve reflection/glass passes
// where no concurrent SHaRC insertion runs). When reject_dynamic is true, dynamic-light cells
// return false; otherwise dynamic-light cells clamp max_age to min(max_age_static, 32u).
bool sharc_probe_cell_ro(ivec3 grid, uint norm_bin, uint ulod, uint min_samples,
    uint max_age_static, bool reject_dynamic, out vec3 rad, out uint out_n)
{
    rad = vec3(0.0);
    out_n = 0u;
    ivec3 gc = clamp(grid, ivec3(-131072), ivec3(131071));
    uint ux = uint(gc.x) & 0x3FFFFu;
    uint uy = uint(gc.y) & 0x3FFFFu;
    uint uz = uint(gc.z) & 0x3FFFFu;
    uint key_lo = 1u | (norm_bin << 1u) | (ulod << 4u) | (ux << 7u) | ((uy & 0x7Fu) << 25u);
    uint key_hi = 1u | ((uy >> 7u) << 1u) | (uz << 12u);
    uint base_idx = pcg4d(uvec4(key_lo, key_hi, 0x53484152u, 0x43414348u)).x & SHARC_BUCKET_MASK;
    for (uint probe = 0u; probe < SHARC_PROBE_LIMIT; ++probe)
    {
        uint bucket = (base_idx + probe) & SHARC_BUCKET_MASK;
        uint r_at = SHARC_READ_AT(bucket);
        if (lt2_buffers[SHARC_BUF].words[r_at + SHARC_W_KEY_LO] != key_lo)
            continue;
        if (lt2_buffers[SHARC_BUF].words[r_at + SHARC_W_KEY_HI] != key_hi)
            continue;
        uint resolved_bn = lt2_buffers[SHARC_BUF].words[r_at + SHARC_W_RESOLVED_BN];
        uint history_n = (resolved_bn >> 24u) & 0xFFu;
        uint age = (resolved_bn >> 16u) & 0xFFu;
        bool is_dyn = sharc_has_dynamic(resolved_bn);
        if (reject_dynamic && is_dyn)
            return false;
        uint max_age = is_dyn ? min(max_age_static, 32u) : max_age_static;
        if (history_n < min_samples || age > max_age)
            return false;
        uint resolved_rg = lt2_buffers[SHARC_BUF].words[r_at + SHARC_W_RESOLVED_RG];
        rad = max(sharc_unpack_radiance(resolved_rg, resolved_bn), vec3(0.0));
        out_n = history_n;
        return true;
    }
    return false;
}

// The trace pass also uses the resolve's confidence to schedule live shading.
bool sharc_query_key_n(uvec3 key, uint min_samples, uint max_age, out vec3 radiance, out uint out_n, out bool stable)
{
    radiance = vec3(0.0);
    out_n = 0u;
    stable = false;
    for (uint probe = 0u; probe < SHARC_PROBE_LIMIT; ++probe)
    {
        uint bucket = (key.z + probe) & SHARC_BUCKET_MASK;
        uint r_at = SHARC_READ_AT(bucket);
        if (sharc_load_key(r_at + SHARC_W_KEY_LO) != key.x)
            continue;
        if (sharc_load_key(r_at + SHARC_W_KEY_HI) != key.y)
            continue;
        uint resolved_bn = lt2_buffers[SHARC_BUF].words[r_at + SHARC_W_RESOLVED_BN];
        uint history_n = (resolved_bn >> 24u) & 0xFFu;
        uint age = (resolved_bn >> 16u) & 0xFFu;
        if (history_n < min_samples || age > max_age)
            return false;
        uint resolved_rg = lt2_buffers[SHARC_BUF].words[r_at + SHARC_W_RESOLVED_RG];
        out_n = history_n;
        stable = age <= 1u && history_n >= 24u && sharc_state(resolved_rg) == SHARC_STABLE &&
            !sharc_has_dynamic(resolved_bn);
        radiance = max(sharc_unpack_radiance(resolved_rg, resolved_bn), vec3(0.0));
        return true;
    }
    return false;
}

bool sharc_query_key(uvec3 key, uint min_samples, uint max_age, out vec3 radiance, out bool stable)
{
    uint unused_n;
    return sharc_query_key_n(key, min_samples, max_age, radiance, unused_n, stable);
}

bool sharc_query_lod_n(vec3 p, vec3 face, vec3 cam_pos, int lod_bias, uint min_samples, out vec3 radiance, out uint out_n)
{
    radiance = vec3(0.0);
    out_n = 0u;
    if (any(isnan(p)) || any(isinf(p)) || any(isnan(cam_pos)) || any(isinf(cam_pos)))
        return false;
    bool unused;
    return sharc_query_key_n(sharc_hash_key_lod(p, face, cam_pos, lod_bias), min_samples, 255u, radiance, out_n, unused);
}

bool sharc_query_lod_min(vec3 p, vec3 face, vec3 cam_pos, int lod_bias, uint min_samples, out vec3 radiance)
{
    uint unused_n;
    return sharc_query_lod_n(p, face, cam_pos, lod_bias, min_samples, radiance, unused_n);
}

bool sharc_query_min(vec3 p, vec3 face, vec3 cam_pos, uint min_samples, out vec3 radiance)
{
    return sharc_query_lod_min(p, face, cam_pos, 0, min_samples, radiance);
}

bool sharc_query_lod(vec3 p, vec3 face, vec3 cam_pos, int lod_bias, out vec3 radiance)
{
    return sharc_query_lod_min(p, face, cam_pos, lod_bias, SHARC_MIN_SAMPLES, radiance);
}

bool sharc_query(vec3 p, vec3 face, vec3 cam_pos, out vec3 radiance)
{
    return sharc_query_lod_min(p, face, cam_pos, 0, SHARC_MIN_SAMPLES, radiance);
}

// Lock-free atomic accumulation of a shaded secondary-hit radiance sample into the spatial hash.
// Resolves or claims the bucket in the read-hot table per lane, then combines coherent samples
// in sharc_add_sample into the write-hot accumulator table without serializing distinct voxels.
void sharc_accumulate(vec3 p, vec3 face, vec3 cam_pos, vec3 radiance)
{
    if (any(isnan(radiance)) || any(isinf(radiance)) || any(lessThan(radiance, vec3(0.0))))
        return;
    if (any(isnan(p)) || any(isinf(p)) || any(isnan(cam_pos)) || any(isinf(cam_pos)))
        return;

    vec3 rad = min(radiance, vec3(SHARC_MAX_RADIANCE));
    uvec3 key = sharc_hash_key(p, face, cam_pos);

    // Pass 1: read-only scan of the probe window in the read-hot table so existing entries
    // are always found even if an earlier neighbor slot was evicted.
    uint a_at = 0xFFFFFFFFu;
    uint first_empty = SHARC_PROBE_LIMIT;
    for (uint probe = 0u; probe < SHARC_PROBE_LIMIT; ++probe)
    {
        uint bucket = (key.z + probe) & SHARC_BUCKET_MASK;
        uint r_at = SHARC_READ_AT(bucket);
        uint k0 = atomicOr(lt2_buffers[SHARC_BUF].words[r_at + SHARC_W_KEY_LO], 0u);
        if (k0 == 0u)
        {
            if (first_empty == SHARC_PROBE_LIMIT)
                first_empty = probe;
            continue;
        }
        if (k0 == key.x)
        {
            uint k1 = atomicOr(lt2_buffers[SHARC_BUF].words[r_at + SHARC_W_KEY_HI], 0u);
            if (k1 == key.y)
            {
                a_at = SHARC_ACCUM_AT(bucket);
                break;
            }
            if (k1 == 0u)
                return;
        }
    }

    // Pass 2: claim an empty bucket atomically if no existing entry matched.
    if (a_at == 0xFFFFFFFFu)
    {
        for (uint probe = first_empty; probe < SHARC_PROBE_LIMIT; ++probe)
        {
            uint bucket = (key.z + probe) & SHARC_BUCKET_MASK;
            uint r_at = SHARC_READ_AT(bucket);
            uint prev = atomicCompSwap(lt2_buffers[SHARC_BUF].words[r_at + SHARC_W_KEY_LO], 0u, key.x);
            if (prev == 0u)
            {
                atomicExchange(lt2_buffers[SHARC_BUF].words[r_at + SHARC_W_KEY_HI], key.y);
                a_at = SHARC_ACCUM_AT(bucket);
                break;
            }
            if (prev == key.x)
            {
                uint k1 = atomicOr(lt2_buffers[SHARC_BUF].words[r_at + SHARC_W_KEY_HI], 0u);
                if (k1 == key.y)
                {
                    a_at = SHARC_ACCUM_AT(bucket);
                    break;
                }
                if (k1 == 0u)
                    return;
            }
        }
    }

    if (a_at != 0xFFFFFFFFu)
        sharc_add_sample(a_at, rad);
}

#endif
