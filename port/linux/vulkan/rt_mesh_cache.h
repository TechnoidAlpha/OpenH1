/*
RT_MESH_CACHE.H

Standalone deterministic CPU geometry cache for 64-bit host Vulkan RT mesh
refinement (Part 3 Proposal C).

Design invariants:
- Pure C11, zero external dependencies, zero Vulkan header dependency.
- Portable canonical keys: derived solely from stable model/region/permutation/
  rigid-node/source-LOD identity, source attribute/topology/material/transform/
  relief fingerprints, shape seed, parameter digest, recipe/generator/simplifier
  revisions & settings, optional geometry-affecting material profile, schema
  version, and output tier. Explicitly excludes transient renderer mesh IDs,
  world placement, camera, live pose, filesystem paths, and GPU identity.
- Material-only shading edits leave geometry keys unchanged when
  geometry_depends_on_material_profile == 0.
- Parent/child key derivation: key a common high-detail parent once without
  output tier (rt_mesh_cache_key_parent), then derive child keys from
  (parent_key, tier, reduction_settings) via rt_mesh_cache_key_child.
- Atomic disk persistence under the engine cache root
  ($XDG_CACHE_HOME/openh1/rt_mesh_cache or $HOME/.cache/openh1/rt_mesh_cache,
  or caller-provided override) with strict validation on load (magic, schema,
  exact byte length, CRC32 + SHA-256 checksums, finite attributes, in-range
  indices, non-zero counts) and safe fallback on corruption or unwritable dirs.
- Thread-safe in-memory resident deduplication and single-flight request
  coalescing (rt_mesh_cache_get_or_build).
*/

#ifndef __HALO_VULKAN_RT_MESH_CACHE_H
#define __HALO_VULKAN_RT_MESH_CACHE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum
{
	RT_MESH_CACHE_SCHEMA_VERSION = 1u,
	RT_MESH_CACHE_TIER_PARENT    = -1,

	RT_MESH_CACHE_MAX_VERTS      = 4194304u,
	RT_MESH_CACHE_MAX_TRIS       = 8388608u,

	RT_MESH_CACHE_FLAG_SKINNED     = 1u << 0,
	RT_MESH_CACHE_FLAG_HAS_MATS    = 1u << 1,
	RT_MESH_CACHE_FLAG_WINDING_CCW = 1u << 2
};

enum rt_mesh_cache_status
{
	RT_MESH_CACHE_MISS             = 0,
	RT_MESH_CACHE_MEM_HIT          = 1,
	RT_MESH_CACHE_DISK_HIT         = 2,
	RT_MESH_CACHE_STORED           = 3,
	RT_MESH_CACHE_CORRUPT_FALLBACK = 4,
	RT_MESH_CACHE_UNWRITABLE       = 5,
	RT_MESH_CACHE_INVALID          = 6
};

const char *rt_mesh_cache_status_name(enum rt_mesh_cache_status status);

/* ---------- canonical source fingerprinting ---------- */

struct rt_mesh_cache_source_desc
{
	uint32_t        vcount;
	uint32_t        tcount;
	const float    *pos;      /* 3 * vcount (required) */
	const float    *nrm;      /* 3 * vcount (required) */
	const float    *tan;      /* 3 * vcount (optional) */
	const float    *bin;      /* 3 * vcount (optional) */
	const float    *uv;       /* 2 * vcount (optional) */
	const uint16_t *nodes2;   /* 2 * vcount (optional, skinned) */
	const float    *weights2; /* 2 * vcount (optional, skinned) */
	const uint32_t *tris;     /* 3 * tcount (required) */
	const uint16_t *mats;     /* tcount (optional per-triangle material IDs) */

	/* Optional rigid bind-to-node transform when output depends on it.
	 * has_node_from_bind == 0 is distinct from an explicit identity matrix. */
	int             has_node_from_bind;
	float           node_from_bind[12]; /* row-major FP32 3x4 */

	/* Optional fingerprint of sampled relief / height / mask data consumed. */
	int             has_relief_digest;
	uint8_t         relief_digest[32];
};

/* Compute SHA-256 over an arbitrary byte buffer (e.g. sampled relief data or
 * canonical parameter block). */
void rt_mesh_cache_hash_bytes(const void *data, size_t len, uint8_t out_digest[32]);

/* Hash actual source attributes consumed, topology, material assignments,
 * optional node_from_bind transform, and optional relief digest.
 * Canonicalizes -0.0f to +0.0f. Returns 1 on success, 0 on invalid/non-finite input. */
int rt_mesh_cache_hash_source(
	const struct rt_mesh_cache_source_desc *src,
	uint8_t out_digest[32]);

/* ---------- canonical cache key & parent/child derivation ---------- */

struct rt_mesh_cache_reduction_desc
{
	uint32_t simplifier_rev;
	uint32_t target_tris;
	float    target_error;
	uint32_t flags;
	int      has_extra_digest;
	uint8_t  extra_digest[32];
};

struct rt_mesh_cache_key_desc
{
	/* Stable model, region, permutation, rigid node, and source LOD identity. */
	const char *model_tag;
	const char *region_name;
	const char *permutation_name;
	int32_t     permutation_index;
	int32_t     rigid_node_index; /* -1 for whole-model / skinned */
	int32_t     source_lod;

	/* Source geometry fingerprint (from rt_mesh_cache_hash_source) & optional relief. */
	uint8_t     source_digest[32];
	int         has_source_digest;
	uint8_t     relief_digest[32];
	int         has_relief_digest;

	/* Recipe / generator identity, seed, and canonical parameters. */
	uint32_t    recipe_id;
	const char *recipe_name;
	uint32_t    recipe_rev;
	uint32_t    generator_rev;
	uint32_t    generator_settings_hash;
	uint8_t     generator_settings_digest[32];
	int         has_generator_settings_digest;
	uint64_t    shape_seed;
	uint8_t     param_digest[32];
	int         has_param_digest;

	/* Material profile: folded ONLY when geometry_depends_on_material_profile != 0
	 * so material-only shading edits leave geometry reusable. */
	uint32_t    material_profile_id;
	const char *material_profile_name;
	int         geometry_depends_on_material_profile;

	/* Mesh format / schema version (0 -> RT_MESH_CACHE_SCHEMA_VERSION). */
	uint32_t    mesh_format_version;

	/* Child tier and reduction settings (ignored by rt_mesh_cache_key_parent,
	 * folded by rt_mesh_cache_key_compute). */
	int32_t     tier;
	struct rt_mesh_cache_reduction_desc reduction;
};

struct rt_mesh_cache_key
{
	uint8_t  digest[32];
	uint32_t schema_version;
	int32_t  tier;
	uint32_t is_parent;
};

/* Compute a parent key for a common high-detail geometry without output tier
 * or child reduction settings. */
void rt_mesh_cache_key_parent(
	const struct rt_mesh_cache_key_desc *desc,
	struct rt_mesh_cache_key *out_parent);

/* Derive a tier-specific child key from a parent key, tier, and optional
 * reduction/simplifier settings. */
void rt_mesh_cache_key_child(
	const struct rt_mesh_cache_key *parent_key,
	int32_t tier,
	const struct rt_mesh_cache_reduction_desc *reduction,
	struct rt_mesh_cache_key *out_child);

/* Compute a direct tier key (equivalent to key_parent + key_child). */
void rt_mesh_cache_key_compute(
	const struct rt_mesh_cache_key_desc *desc,
	struct rt_mesh_cache_key *out_key);

int  rt_mesh_cache_key_equal(
	const struct rt_mesh_cache_key *a,
	const struct rt_mesh_cache_key *b);

void rt_mesh_cache_key_hex(
	const struct rt_mesh_cache_key *key,
	char out_hex[65]);

/* ---------- validated CPU mesh payload ---------- */

struct rt_mesh_cache_payload
{
	uint32_t  vcount;
	uint32_t  tcount;
	uint32_t  opaque_count;
	uint32_t  source_tcount;
	uint32_t  flags;
	uint32_t  recipe_id;
	uint32_t  recipe_rev;
	int32_t   tier;
	double    min_area_ratio;

	float    *pos;      /* 3 * vcount (FP32) */
	float    *nrm;      /* 3 * vcount (FP32) */
	float    *tan;      /* 3 * vcount (FP32) */
	float    *bin;      /* 3 * vcount (FP32) */
	float    *uv;       /* 2 * vcount (FP32) */
	uint16_t *nodes2;   /* 2 * vcount (present iff RT_MESH_CACHE_FLAG_SKINNED) */
	float    *weights2; /* 2 * vcount (present iff RT_MESH_CACHE_FLAG_SKINNED) */
	uint32_t *tris;     /* 3 * tcount (32-bit triangle indices) */
	uint16_t *mats;     /* tcount     (present iff RT_MESH_CACHE_FLAG_HAS_MATS) */
};

void     rt_mesh_cache_payload_init(struct rt_mesh_cache_payload *p);
void     rt_mesh_cache_payload_free(struct rt_mesh_cache_payload *p);
int      rt_mesh_cache_payload_alloc(struct rt_mesh_cache_payload *p,
	uint32_t vcount, uint32_t tcount, uint32_t flags);
int      rt_mesh_cache_payload_copy(struct rt_mesh_cache_payload *dst,
	const struct rt_mesh_cache_payload *src);
uint64_t rt_mesh_cache_payload_bytes(const struct rt_mesh_cache_payload *p);

/* Validate payload integrity: non-zero counts within bounds, non-NULL required
 * arrays, finite attributes (no NaN/Inf), non-zero normal/tangent/binormal,
 * valid in-range triangle indices (< vcount), and valid skinning weights.
 * Returns 1 if valid, 0 otherwise (writing a short diagnostic to err_buf). */
int rt_mesh_cache_validate_payload(
	const struct rt_mesh_cache_payload *p,
	char *err_buf,
	size_t err_size);

/* ---------- thread-safe cache instance (memory + atomic disk) ---------- */

struct rt_mesh_cache;

struct rt_mesh_cache_stats
{
	uint64_t mem_hits;
	uint64_t disk_hits;
	uint64_t misses;
	uint64_t stores;
	uint64_t corrupt_fallbacks;
	uint64_t unwritable_fallbacks;
	uint64_t dedup_waits;
	uint32_t resident_entries;
	uint64_t resident_bytes;
};

/* Create a cache instance.
 * If cache_root_override != NULL and non-empty, persists under that directory.
 * Otherwise uses $HALO_RT_MESH_CACHE_DIR, $XDG_CACHE_HOME/openh1/rt_mesh_cache,
 * or $HOME/.cache/openh1/rt_mesh_cache (%LOCALAPPDATA%\OpenH1\rt_mesh_cache on Win32). */
struct rt_mesh_cache *rt_mesh_cache_create(const char *cache_root_override);
void rt_mesh_cache_destroy(struct rt_mesh_cache *cache);

/* Returns the resolved disk cache directory (or "" if none available). */
const char *rt_mesh_cache_root(const struct rt_mesh_cache *cache);

/* Resolve the on-disk path for key into out_path. Returns 1 on success, 0 if no root. */
int rt_mesh_cache_entry_path(
	const struct rt_mesh_cache *cache,
	const struct rt_mesh_cache_key *key,
	char *out_path,
	size_t out_size);

/* Drop all in-memory resident entries (leaving disk files intact). */
void rt_mesh_cache_clear_memory(struct rt_mesh_cache *cache);

/* Look up key in memory first, then validate and load from disk.
 * On RT_MESH_CACHE_MEM_HIT or RT_MESH_CACHE_DISK_HIT, *out_payload points to the
 * shared immutable resident payload owned by cache (valid until clear_memory/destroy).
 * On disk corruption/truncation/invalid attributes, returns RT_MESH_CACHE_CORRUPT_FALLBACK
 * with *out_payload = NULL. */
enum rt_mesh_cache_status rt_mesh_cache_lookup(
	struct rt_mesh_cache *cache,
	const struct rt_mesh_cache_key *key,
	const struct rt_mesh_cache_payload **out_payload);

/* Validate payload, store into in-memory dedup table, and atomically write to disk.
 * Returns:
 * - RT_MESH_CACHE_STORED on full memory + disk persistence
 * - RT_MESH_CACHE_UNWRITABLE if memory insert succeeded but disk dir was unwritable
 * - RT_MESH_CACHE_MEM_HIT if an identical key was already resident in memory
 * - RT_MESH_CACHE_INVALID if payload failed validation (nothing stored) */
enum rt_mesh_cache_status rt_mesh_cache_store(
	struct rt_mesh_cache *cache,
	const struct rt_mesh_cache_key *key,
	const struct rt_mesh_cache_payload *payload,
	const struct rt_mesh_cache_payload **out_resident);

/* Callback used by rt_mesh_cache_get_or_build on cache miss.
 * Must populate *out_payload and return 1 on success, or 0 on failure. */
typedef int (*rt_mesh_cache_build_fn)(
	const struct rt_mesh_cache_key *key,
	struct rt_mesh_cache_payload *out_payload,
	void *user);

/* Single-flight coalescing lookup-or-build:
 * - Returns RT_MESH_CACHE_MEM_HIT / RT_MESH_CACHE_DISK_HIT if already cached.
 * - If another thread is concurrently building the same key, waits until that
 *   build completes and shares the exact same resident payload (RT_MESH_CACHE_MEM_HIT).
 * - Otherwise invokes build_fn once, validates, caches in memory + atomically on disk,
 *   and returns RT_MESH_CACHE_STORED (or RT_MESH_CACHE_UNWRITABLE if disk failed). */
enum rt_mesh_cache_status rt_mesh_cache_get_or_build(
	struct rt_mesh_cache *cache,
	const struct rt_mesh_cache_key *key,
	rt_mesh_cache_build_fn build_fn,
	void *user,
	const struct rt_mesh_cache_payload **out_payload);

void rt_mesh_cache_get_stats(
	const struct rt_mesh_cache *cache,
	struct rt_mesh_cache_stats *out);

#ifdef __cplusplus
}
#endif

#endif
