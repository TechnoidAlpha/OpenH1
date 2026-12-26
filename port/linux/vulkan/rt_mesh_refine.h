/*
RT_MESH_REFINE.H

64-bit C11 host procedural mesh refinement library for Vulkan RT skinned meshes.
Operates in IEEE-754 double precision for geometry fitting, selective edge
subdivision, and N-pose Jacobian area checks, emitting full FP32 positions,
unit normals, orthonormal tangents/binormals, unscaled FP32 UVs, and 32-bit
triangle indices (no 32K/65535 cap, no Xbox 11-11-10 or int16 round-trip).

Designed as shared infrastructure for all Astra procedural character & vehicle
upgrades via a data-driven recipe registry keyed by model/shader tag path:
- Master Chief R15 ("characters/cyborg/cyborg", campaign maps only)
- Armored Marine   ("characters/marine_armored/marine_armored")
- Field Marine     ("characters/marine/marine")
- Crewman          ("characters/crewman/crewman")
- Pilot + R4 Visor ("characters/pilot/pilot", curved smoked visor + seal)
- Covenant Jackal  ("characters/jackal/jackal", R4 head/eyes/arms + shield)
- M12 Warthog R8   ("vehicles/warthog/warthog", PN + R8 step relief + wheel)
- D77-TC Pelican   ("vehicles/pelican/pelican", R6 hull/bay/seats, rigid)
- FP Viewmodels    (Sniper Rifle, Plasma Rifle, Plasma Pistol, Needler,
                    Assault Rifle, Pistol + R5 crown/arch, Shotgun + R5 profile,
                    Rocket Launcher + R5 body/tubes, Cyborg Hands hybrid)

Runtime switches:
- HALO_HOST_MESH_REFINE    (default ON;  "0" disables host refinement)
- HALO_ACTOR_CHIEF_GEO     (default ON;  "0" disables Chief R15 geometry)
- HALO_ACTOR_CHIEF_FAR_LOD (default OFF; "1" enables Tier 3 Far on geo[3])
- HALO_MODEL_TESSELLATION  (default ON;  "0" disables PN/general smoothing)
- HALO_MODEL_ATTACHMENTS   (default ON;  "0" disables Pilot visor attachment)
- HALO_ACTOR_JACKAL_R4     (default ON;  "0" disables Jackal R4 geometry)
- HALO_WARTHOG_R8_GEO      (default ON;  "0" disables Warthog R8 hull relief)
- HALO_VEHICLE_PELICAN     (default ON;  "0" disables Pelican R6 geometry)
- HALO_FP_BEVEL            (default ON;  "0" disables FP hard-surface beveling)
- HALO_FP_NORMAL_PROFILES  (default ON;  "0" disables Shotgun/Pistol FP profiles)
- HALO_FP_LAUNCHER_R5      (default ON;  "0" disables Rocket Launcher R5 profile)
*/

#ifndef __HALO_VULKAN_RT_MESH_REFINE_H
#define __HALO_VULKAN_RT_MESH_REFINE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------- winding modes ---------- */

enum
{
	RT_REFINE_WINDING_KEEP = 0,
	RT_REFINE_WINDING_CW   = 1, /* Halo outward CW:  dot(cross(e1, e2), n_avg) <= 0 */
	RT_REFINE_WINDING_CCW  = 2  /* Vulkan RT outward CCW: dot(cross(e1, e2), n_avg) >= 0 */
};

/* ---------- full FP32 host mesh container (32-bit indices, unlimited tris) ---------- */

struct rt_refine_mesh
{
	float    *pos;      /* 3 * vcount (bind-space WU, FP32) */
	float    *nrm;      /* 3 * vcount (unit normals, FP32) */
	float    *tan;      /* 3 * vcount (unit tangents, FP32) */
	float    *bin;      /* 3 * vcount (unit binormals, FP32) */
	float    *uv;       /* 2 * vcount (unscaled [0, 1] UVs, FP32) */
	uint16_t *nodes2;   /* 2 * vcount (bone indices) */
	float    *weights2; /* 2 * vcount (w0, w1 with w0 + w1 = 1) */
	float    *ao;       /* vcount (optional baked vertex AO in [0, 1], -1 for non-trellis subparts, NULL if absent) */
	uint32_t *tris;     /* 3 * tcount (32-bit triangle indices) */
	uint16_t *mats;     /* tcount (per-triangle material ID) */
	uint32_t  vcount;
	uint8_t   has_ao;   /* 1 if ao[] is populated, 2 if OSNM uv2 packed */
	char      osnm_path[256]; /* optional per-rock <slug>_osnm.timg */
	uint32_t  tcount;
	uint32_t  vcap;
	uint32_t  tcap;
};

void rt_refine_mesh_init(struct rt_refine_mesh *mesh);
void rt_refine_mesh_free(struct rt_refine_mesh *mesh);
int  rt_refine_mesh_reserve(struct rt_refine_mesh *mesh, uint32_t vcap, uint32_t tcap);

/* ---------- internal double-precision working vertex (generic primitives) ---------- */

struct rt_refine_vert_d
{
	double   p[3];  /* working coordinates (e.g. mm = WU * 1000) */
	double   uv[2]; /* scaled [0, 1] UV */
	double   n[3];  /* unit normal */
	double   t[3];  /* unit tangent */
	double   b[3];  /* unit binormal */
	int16_t  n0;    /* primary bone index */
	int16_t  n1;    /* secondary bone index (-1 if rigid single-bone) */
	double   w0;
	double   w1;
	double   ao;    /* optional baked vertex AO in [0, 1] */
};

/* ---------- generic C11 SHA-256 & retail UV fingerprinting ---------- */

struct rt_sha256_ctx
{
	uint32_t state[8];
	uint64_t bitlen;
	uint8_t  buf[64];
	size_t   buflen;
};

void rt_sha256_init(struct rt_sha256_ctx *ctx);
void rt_sha256_update(struct rt_sha256_ctx *ctx, const void *data, size_t len);
void rt_sha256_final(struct rt_sha256_ctx *ctx, uint8_t out_digest[32]);

/* Compute exact Astra retail.json UV SHA-256 over unpacked UVs in triangle order:
 * feeds (uv[vi].u * scale_u * uv_px_scale, uv[vi].v * scale_v * uv_px_scale) as
 * little-endian IEEE FP32 pairs for each corner of each triangle. */
void rt_mesh_uv_sha256(
	const float *uv,
	uint32_t vcount,
	const uint32_t *tris,
	uint32_t tcount,
	float scale_u,
	float scale_v,
	float uv_px_scale,
	uint8_t out_digest[32]);

/* Compute winding-invariant canonical UV SHA-256 (sorts triangle corners 1 and 2
 * lexicographically by (u, v)). When recover_xbox_snorm16 != 0, reconstructs exact
 * Xbox snorm16 UVs ((rint(u * 32767) * 2 + 1) / 65535) from world_rt's tc/32767
 * floats so raw Xbox retail strips and world_rt_face_out uploads yield the exact
 * same 256-bit digest. */
void rt_mesh_uv_sha256_canonical(
	const float *uv,
	uint32_t vcount,
	const uint32_t *tris,
	uint32_t tcount,
	float uv_px_scale,
	int recover_xbox_snorm16,
	uint8_t out_digest[32]);

/* ---------- generic 5-pass selective edge refinement ---------- */

typedef int (*rt_refine_edge_pred_fn)(
	const struct rt_refine_vert_d *va,
	const struct rt_refine_vert_d *vb,
	void *user);

/* Refine a mesh over up to max_passes passes (e.g. 5), splitting welded interior
 * edges where both adjacent faces agree on edge selection, seam bone weights match,
 * and midpoint bone influence count stays <= 2.
 * max_verts == 0 or max_tris == 0 means unlimited (full 32-bit indexing). */
int rt_mesh_selective_refine(
	const struct rt_refine_vert_d *in_verts,
	uint32_t in_vcount,
	const uint32_t *in_faces,
	uint32_t in_tcount,
	int max_passes,
	uint32_t max_verts,
	uint32_t max_tris,
	rt_refine_edge_pred_fn pred,
	void *pred_user,
	struct rt_refine_vert_d **out_verts,
	uint32_t *out_vcount,
	uint32_t **out_faces,
	uint32_t *out_tcount,
	uint32_t **out_source_faces);

/* ---------- generic N-pose Jacobian signed-area guard ---------- */

/* Iteratively damps welded displacements delta[3*npos] with a 3D KD-tree Gaussian
 * kernel around triangles whose posed signed-area ratio falls below min_ratio_target
 * across num_poses skinning poses (poses[p * node_count + b], 4x4 row-major doubles,
 * translation in WU while verts/pos/delta are in pos_scale units, e.g. 1000.0 for mm).
 * Returns 1 on success and writes achieved minimum ratio to *out_min_ratio. */
int rt_mesh_pose_guard(
	const struct rt_refine_vert_d *verts,
	uint32_t vcount,
	const uint32_t *faces,
	uint32_t tcount,
	const uint32_t *weld_ix,
	const uint32_t *weld_faces,
	const double *base_pos,
	uint32_t npos,
	const uint8_t *fixed,
	double *delta,
	const double (*poses)[4][4], /* num_poses * node_count matrices */
	int num_poses,
	int node_count,
	double pos_scale,
	double min_ratio_target,
	int max_iters,
	double d2_cutoff,
	double sigma,
	double damp_strength,
	double *out_min_ratio);

/* ---------- Gram-Schmidt TBN re-orthogonalization & UV-based TBN ---------- */

/* Re-orthogonalize tangent & binormal against mesh->nrm while preserving each
 * vertex's original handedness (if orig_nrm != NULL, uses cross(orig_nrm, tan) . bin,
 * else cross(nrm, tan) . bin). Works in full FP32. */
void rt_mesh_rebuild_tbn(struct rt_refine_mesh *mesh, const float *orig_nrm);

/* Compute area-weighted UV-aligned tangent & binormal for vertex range [v0, v1)
 * using triangle range [t0, t1), then Gram-Schmidt orthogonalize against nrm. */
void rt_mesh_compute_tbn_range(
	struct rt_refine_mesh *mesh,
	uint32_t v0,
	uint32_t v1,
	uint32_t t0,
	uint32_t t1);

/* Enforce outward winding (RT_REFINE_WINDING_CW or RT_REFINE_WINDING_CCW) on
 * all triangles of mesh using vertex normals. */
void rt_mesh_set_winding(struct rt_refine_mesh *mesh, int winding_mode);

/* ---------- generic bind-space attachment part appender ---------- */

struct rt_refine_part_desc
{
	const float    *pos;      /* 3 * vcount (WU, FP32) */
	const float    *nrm;      /* 3 * vcount (unit normals, FP32) */
	const float    *tan;      /* optional: 3 * vcount (if NULL, synthesized from UV/normal) */
	const float    *bin;      /* optional: 3 * vcount */
	const float    *uv;       /* 2 * vcount (FP32) */
	const uint16_t *nodes2;   /* optional: 2 * vcount (if NULL, rigid to rigid_node) */
	const float    *weights2; /* optional: 2 * vcount */
	const uint32_t *tris;     /* 3 * tcount (32-bit local indices) */
	uint32_t        vcount;
	uint32_t        tcount;
	uint16_t        material_id;
	uint16_t        rigid_node;
	int             winding_mode; /* RT_REFINE_WINDING_KEEP / CW / CCW */
};

/* Append a rigid or multi-bone part in bind space onto dst with 32-bit indices,
 * outward winding verification, and valid orthonormal FP32 TBN. */
int rt_mesh_append_part(struct rt_refine_mesh *dst, const struct rt_refine_part_desc *part);

/* ---------- Master Chief R15 standalone API & Vulkan host ingestion ---------- */

enum
{
	RT_CHIEF_TIER_NEAR  = 0,
	RT_CHIEF_TIER_MID   = 1,
	RT_CHIEF_TIER_CROWD = 2,
	RT_CHIEF_TIER_FAR   = 3,
	RT_CHIEF_TIER_COUNT = 4,

	RT_CHIEF_NODE_COUNT = 19,
	RT_CHIEF_MAX_RETRO  = 4
};

/* Map a study material ID to its Frozen Cross-Track 512x512 gutter UV cell center. */
int rt_chief_material_uv(int material_id, float *out_u, float *out_v);

/* Runtime environment switches */
int rt_mesh_refine_enabled(void);
int rt_mesh_refine_chief_enabled(void);
int rt_mesh_refine_chief_far_lod_enabled(void);

/* Standalone Chief R15 input (for unit testing directly against a30.map) */
struct rt_chief_part_fp32
{
	const float    *pos;      /* 3 * vcount (WU) */
	const float    *nrm;      /* 3 * vcount */
	const float    *tan;      /* 3 * vcount */
	const float    *bin;      /* 3 * vcount */
	const float    *uv;       /* 2 * vcount */
	const uint16_t *nodes2;   /* 2 * vcount */
	const float    *weights2; /* 2 * vcount */
	const uint32_t *tris;     /* 3 * tcount */
	uint32_t        vcount;
	uint32_t        tcount;
	uint8_t         uv_sha256[32];
	int             has_uv_sha256;
	int             is_canonical_sha;
};

struct rt_chief_source
{
	float node_pivots[RT_CHIEF_NODE_COUNT][3];
	uint32_t node_count;
	float uv_scale_u;
	float uv_scale_v;
	struct rt_chief_part_fp32 geo0_armor;
	struct rt_chief_part_fp32 geo0_visor;
	struct rt_chief_part_fp32 geo2_armor;
	struct rt_chief_part_fp32 geo2_visor;
};

struct rt_chief_tier_stats
{
	uint32_t shell_tris;
	uint32_t shell_verts;
	uint32_t visor_tris;
	uint32_t visor_verts;
	uint32_t seal_tris;
	uint32_t face_tris;
	uint32_t tread_tris;
	uint32_t fittings_tris;
	uint32_t digits_tris;
	uint32_t total_tris;
	uint32_t total_verts;
	uint32_t displaced_positions;
	double   min_area_ratio;
};

/* Build one Chief R15 tier (0..3) into a unified full-FP32 rt_refine_mesh with
 * Halo CW outward winding (shell + visor + all tier attachments). */
int rt_chief_build_tier_mesh(
	const struct rt_chief_source *src,
	int tier,
	uint16_t armor_mat,
	uint16_t visor_mat,
	struct rt_refine_mesh *out_mesh,
	struct rt_chief_tier_stats *out_stats);

/* ---------- Vulkan RT host mesh ingestion, recipe registry & map-lifetime cache ---------- */

enum
{
	RT_REFINE_TIER_NEAR  = 0,
	RT_REFINE_TIER_MID   = 1,
	RT_REFINE_TIER_CROWD = 2,
	RT_REFINE_TIER_FAR   = 3,

	RT_RECIPE_NONE               = 0,
	RT_RECIPE_CHIEF_R15          = 1,
	RT_RECIPE_MARINE_ARMORED     = 2,
	RT_RECIPE_MARINE_FIELD       = 3,
	RT_RECIPE_CREWMAN            = 4,
	RT_RECIPE_PILOT              = 5,
	RT_RECIPE_JACKAL             = 6,
	RT_RECIPE_WARTHOG            = 7,
	RT_RECIPE_PELICAN            = 8,
	RT_RECIPE_FP_SNIPER          = 9,
	RT_RECIPE_FP_PLASMA_RIFLE    = 10,
	RT_RECIPE_FP_PLASMA_PISTOL   = 11,
	RT_RECIPE_FP_NEEDLER         = 12,
	RT_RECIPE_FP_ASSAULT_RIFLE   = 13,
	RT_RECIPE_FP_PISTOL          = 14,
	RT_RECIPE_FP_SHOTGUN         = 15,
	RT_RECIPE_FP_ROCKET_LAUNCHER = 16,
	RT_RECIPE_FP_CYBORG_HANDS    = 17,
	RT_RECIPE_GENERIC_PN         = 18, /* Declarative manifest-driven PN subdivision */
	RT_RECIPE_GENERIC_BEVEL      = 19, /* Declarative manifest-driven hard-surface bevel */
	RT_RECIPE_GENERIC_RELIEF     = 20, /* Declarative manifest-driven PN + deterministic relief */
	RT_RECIPE_PISTOL_R42         = 21, /* Authored Pistol R42 handoff provider (mirrors RT_HANDOFF_RECIPE_PISTOL_R42) */
	RT_RECIPE_SNIPER_R9          = 22, /* Authored Sniper R9 handoff provider (mirrors RT_HANDOFF_RECIPE_SNIPER_R9) */
	RT_RECIPE_GHOST_R7           = 23, /* Dedicated Ghost R7 handoff provider (mirrors RT_HANDOFF_RECIPE_GHOST_R7) */
	RT_RECIPE_ELITE              = 24, /* Covenant Elite R1 Near crest/jaw/pauldron refinement */
	RT_RECIPE_GRUNT              = 25, /* Covenant Grunt R1 Near methane tank/respirator refinement */
	RT_RECIPE_COUNT              = 26,

	/* Sentinel material ID emitted for Pilot R4 smoked optical visor glass;
	 * xgpu_vulkan_rt.c resolves this to a host-registered transparent glass slot. */
	RT_REFINE_SYNTH_MAT_PILOT_VISOR_GLASS = 0xFFFEu
};

struct rt_refine_recipe_info
{
	int         id;
	const char *name;
	const char *model_tag;
	const char *shader_prefix;
	const char *shader_prefix_alt;
	const char *env_toggle;
	int         requires_skinned;
	int         campaign_only;
};

struct rt_handoff_asset_record;

int rt_mesh_refine_recipe_count(void);
const struct rt_refine_recipe_info *rt_mesh_refine_recipe_info(int recipe_id);
const struct rt_handoff_asset_record *rt_mesh_refine_handoff_for_recipe(int recipe_id);
int rt_mesh_refine_recipe_enabled(int recipe_id);

typedef const char *(*rt_refine_material_name_fn)(uint32_t mat_id, void *user);
typedef int (*rt_refine_material_flags_fn)(uint32_t mat_id, uint32_t *out_kind, uint32_t *out_flags, void *user);

struct rt_refine_skinned_input
{
	uint32_t        mesh_id;
	uint32_t        vertex_count;
	uint32_t        triangle_count;
	uint32_t        opaque_count;
	uint32_t        node_count;
	const float    *positions;     /* 3 * vertex_count (FP32) */
	const uint32_t *indices;       /* 3 * triangle_count */
	const uint16_t *tri_materials; /* triangle_count */
	const uint32_t *skin_words;    /* 2 * vertex_count (NULL if rigid non-skinned) */
	const float    *inverses;      /* 12 * node_count (NULL if rigid non-skinned) */
	/* Either packed 24-byte xgpu_world_rt_vertex array OR explicit FP32 arrays: */
	const void     *rt_attributes;
	const float    *uv;            /* optional if rt_attributes != NULL */
	const float    *nrm;           /* optional if rt_attributes != NULL */
	const float    *tan;           /* optional if rt_attributes != NULL */
	const float    *bin;           /* optional if rt_attributes != NULL */
	rt_refine_material_name_fn material_name_fn;
	void           *material_name_user;
	int             is_campaign_map; /* 1=campaign, 2=multiplayer, 0=UI/other, -1=not yet known */
	rt_refine_material_flags_fn material_flags_fn;
	void           *material_flags_user;
	/* Wave 22A: Exact (model_tag, node_index, lod_tier) metadata from world_rt.c
	 * header->pad[0..3] (magic 0x5732). When has_mesh_meta == 0 (legacy .rt2 or
	 * standalone tests), falls back to shader-prefix & triangle-count heuristics. */
	int             has_mesh_meta;
	int             lod_tier;        /* 0=Near, 1=Mid, 2=Crowd, 3=Far, 4=SuperLow, -1=unknown */
	int             node_index;      /* >= 0 rigid node index, -1 whole-model/skinned */
	uint32_t        whole_model_tris;/* Whole-model triangle count before per-node split */
	uint32_t        model_tag_hash;  /* Folded lowercase '/' FNV-1a 32-bit hash of mode tag */
	uint32_t        whole_node_count;/* Whole-model node count */
	int             is_fp_model;     /* 1 if FP model tag (e.g. weapons/pistol/fp/fp, cyborg/fp/fp) */
	/* Part 3 Proposal A: optional exact retail node_from_bind 3x4 row-major
	 * matrix (translation in indices 3, 7, 11; map world units) forwarded from
	 * world_rt.c inverses[node_index]. Missing data (has_node_from_bind == 0)
	 * is strictly distinct from identity. */
	int             has_node_from_bind;
	float           node_from_bind[12];
	const char     *node_from_bind_invalid_reason;
};

struct rt_refine_upgrade
{
	uint32_t              mesh_id;
	int                   recipe_id;
	const char           *recipe_name;
	const char           *expected_provider;
	const char           *actual_provider;
	const char           *degraded_reason;
	int                   degraded;
	int                   lod;
	int                   node_index;
	int                   skinned;
	int                   needs_pilot_visor_glass_mat;
	int                   fp_bake_uv_active;
	uint16_t              fp_bake_src_mat[2];
	uint16_t              fp_bake_dst_mat[2];
	uint32_t              old_tris;
	uint32_t              new_tris;
	uint32_t              opaque_count;
	double                min_area_ratio;
	uint32_t              node_count;
	float                 inverses[64 * 12];
	char                  refine_log[256];
	struct rt_refine_mesh mesh; /* Full FP32, CCW outward for Vulkan RT */
};

void rt_refine_upgrade_free(struct rt_refine_upgrade *u);

/* Compute folded lowercase '/' FNV-1a 32-bit tag hash (matches world_rt.c). */
uint32_t rt_mesh_refine_tag_hash(const char *tag_path);

/* Validate a finite, invertible rigid 3x4 row-major node_from_bind matrix
 * (bind space -> node-local space, translation in indices 3, 7, 11).
 * Returns 1 if valid, else 0 and writes an explicit reason to *out_reason. */
int rt_mesh_refine_validate_node_from_bind(
	const float node_from_bind[12],
	const char **out_reason);

/* Return 1 if (recipe_kind, recipe_version) has a dedicated native host
 * dispatch in rt_mesh_refine.c (excluding generic PN/bevel/relief), else 0. */
int rt_mesh_refine_has_dedicated_dispatch(
	uint32_t recipe_kind,
	uint32_t recipe_version);

/* Clear all per-map cached retail snapshots and pending LOD slots.
 * Call from xgpu_vulkan_rt.c:rt_meshes_release(). */
void rt_mesh_refine_reset(void);

/* Optional host gate for verified refined FP chart atlases (M6D R42 pair1 & SRS99C R9 pair5).
 * Returns 1 when dedicated synthetic materials out_dst_mat[0..1] are ready, -1 while waiting
 * for load-time bake, or 0 when unavailable/disabled (keep retail mesh + pair0/pair2). */
typedef int (*rt_fp_refined_atlas_fn)(int is_pistol,
	uint16_t src_mat0, uint16_t src_mat1, uint16_t out_dst_mat[2]);
void rt_mesh_refine_set_fp_refined_atlas_fn(rt_fp_refined_atlas_fn fn);

/* Match an incoming mesh against the recipe registry & declarative handoff manifest.
 * Returns RT_RECIPE_* (or RT_RECIPE_NONE if unmatched or names unavailable). */
int rt_mesh_refine_match_recipe(const struct rt_refine_skinned_input *in);

/* Match an incoming mesh to its declarative rt_handoff_asset_record (if any) and
 * recipe ID. Works for both bespoke recipes and manifest-driven generic ops. */
const struct rt_handoff_asset_record *rt_mesh_refine_match_asset(
	const struct rt_refine_skinned_input *in,
	int *out_recipe_id);

/* Build one explicit recipe at an explicit LOD tier (RT_REFINE_TIER_NEAR/MID/CROWD)
 * into *out (full FP32, CCW outward). Used by both host ingestion and unit tests. */
int rt_mesh_refine_build_recipe(
	int recipe_id,
	int tier,
	const struct rt_refine_skinned_input *in,
	struct rt_refine_upgrade *out);

/* Build one declarative manifest asset (generic PN / Bevel / Relief or bespoke)
 * at an explicit LOD tier into *out (full FP32, CCW outward). */
int rt_mesh_refine_build_asset(
	const struct rt_handoff_asset_record *asset,
	int tier,
	const struct rt_refine_skinned_input *in,
	struct rt_refine_upgrade *out);

/* Inspect a skinned or rigid mesh arriving at xgpu_vulkan_rt_mesh_indexed().
 * - If the current mesh is upgraded immediately, writes *out_current and sets
 *   *out_has_current = 1.
 * - If earlier LODs (e.g. geo[3], geo[2], geo[1] uploaded before geo[0]) are now
 *   ready to be retroactively upgraded, writes them into out_retro[0..*out_retro_count-1].
 * Returns 1 if *out_has_current != 0 or *out_retro_count > 0, else 0. */
int rt_mesh_refine_try_skinned(
	const struct rt_refine_skinned_input *in,
	struct rt_refine_upgrade *out_current,
	int *out_has_current,
	struct rt_refine_upgrade out_retro[RT_CHIEF_MAX_RETRO],
	int *out_retro_count);

/* Fast O(1) check whether any cached meshes are waiting for material names
 * or campaign status to flush. */
int rt_mesh_refine_has_pending(void);

/* Flush up to RT_CHIEF_MAX_RETRO cached meshes that arrived before material names
 * were known. Call repeatedly while rt_mesh_refine_has_pending() is non-zero once
 * material names have arrived (is_campaign_map == 1 or 0).
 * - If is_campaign_map == 0, discards Chief R15 pending slots while still upgrading
 *   non-campaign-only recipes (e.g. Warthog R8 on MP maps).
 * - If is_campaign_map == 1, upgrades both Chief R15 and all matched recipes. */
int rt_mesh_refine_flush_pending(
	int is_campaign_map,
	rt_refine_material_name_fn material_name_fn,
	void *material_name_user,
	struct rt_refine_upgrade out_upgrades[RT_CHIEF_MAX_RETRO],
	int *out_count);

int rt_mesh_refine_flush_pending_ex(
	int is_campaign_map,
	rt_refine_material_name_fn material_name_fn,
	void *material_name_user,
	rt_refine_material_flags_fn material_flags_fn,
	void *material_flags_user,
	struct rt_refine_upgrade out_upgrades[RT_CHIEF_MAX_RETRO],
	int *out_count);

#ifdef __cplusplus
}
#endif

#endif
