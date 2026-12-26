/*
RT_RECIPE_PISTOL_R42.H

Native versioned C11 recipe provider for first-person M6D Pistol R42
(weapons/pistol/fp/fp, recipe_version = 42).

Matches Astra's build/handoff/pistol-r42 specification:
- Explicit fixed quality tiers: Near (61,484 tris / 39,427 verts) and
  Compact (45,432 tris / 31,048 verts); never overloads Mid LOD.
- 9 rigid batches across 6 retail nodes (frame gun, frame magazine,
  frame slide, frame slide_release, frame trigger, frame chamber_button);
  frame bullet (node 5) remains retail.
- Preserves the moving slide's 1.15x runtime bone transform exactly once
  (bind-space geometry is never double-scaled).
- Verifies retail part 0 (silver) & part 1 (black) canonical UV SHA-256
  digests and topology before replacing; returns 0 cleanly on mismatch so
  the caller falls back to retail with zero generic beveling.
- Preserves all 1,444 protected cover faces (chart 54, x < 16.5 mm) verified
  against the exact canonical R42 face-set digest, plus two-interface optics
  metadata (charts 30 & 31) and exact 2048^2 8-texel-gutter atlas UVs.
*/

#ifndef __HALO_VULKAN_RT_RECIPE_PISTOL_R42_H
#define __HALO_VULKAN_RT_RECIPE_PISTOL_R42_H

#include "rt_mesh_refine.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------- Shared canonical provider metadata (H1HM v2 / Astra 4 refinements) ---------- */

#ifndef RT_RECIPE_SURFACE_META_DEFINED
#define RT_RECIPE_SURFACE_META_DEFINED

enum rt_recipe_quality
{
	RT_RECIPE_QUALITY_NEAR    = 0,
	RT_RECIPE_QUALITY_COMPACT = 1
};

enum rt_recipe_optic_kind
{
	RT_RECIPE_OPTIC_NONE                 = 0,
	RT_RECIPE_OPTIC_TWO_INTERFACE_REFLEX = 1, /* Pistol R42: charts 30 (amber) & 31 (front red) */
	RT_RECIPE_OPTIC_ANALYTICAL_WINDOW    = 2, /* Sniper R9: sealed side statusWindow (zone 8) */
	RT_RECIPE_OPTIC_LIVE_WAVEFORM_MOUNT  = 3  /* Sniper R9: separately drawn live rear waveform */
};

/* Per-part retail mesh input used for SHA-256 + topology fingerprinting
 * and pure-retail native procedural synthesis. */
struct rt_recipe_retail_part
{
	const float    *pos;       /* 3 * vcount (bind-space WU, FP32) */
	const float    *nrm;       /* 3 * vcount (unit normals, FP32; optional) */
	const float    *tan;       /* 3 * vcount (optional) */
	const float    *bin;       /* 3 * vcount (optional) */
	const float    *uv;        /* 2 * vcount (retail UVs in [0,1] or tc/32767) */
	const uint16_t *nodes2;    /* 2 * vcount (primary/secondary bone indices) */
	const float    *weights2;  /* 2 * vcount (optional; rigid defaults to 1, 0) */
	const uint32_t *tris;      /* 3 * tcount (non-degenerate triangle indices) */
	uint32_t        vcount;
	uint32_t        tcount;
	uint16_t        material_id;
	int             recover_xbox_snorm16; /* 1 if uv[] came from tc/32767 */
	uint8_t         canonical_uv_sha256[32];
	int             has_canonical_uv_sha256;
};

/* Per-triangle / per-vertex canonical surface metadata emitted beside rt_refine_mesh. */
struct rt_recipe_surface_meta
{
	uint16_t *part_id;          /* tcount: logical part index (0=silver/metal, 1=black/grip) */
	uint16_t *batch_id;         /* tcount: logical rigid batch index */
	uint16_t *chart_id;         /* tcount: atlas chart/zone ID matching geometry/atlas.json */
	int16_t  *rigid_node;       /* tcount: exact single-bone node index (>=0), or -1 */
	uint32_t *feature_id;       /* tcount: stable procedural feature ID */
	float    *bake_uv;          /* 2 * vcount: dedicated 2048^2 atlas bake UV in (0, 1) */
	int8_t   *tan_sign;         /* vcount: explicit +1 / -1 bitangent handedness */
	/* Optional per-corner correspondence (Astra refinement #1):
	 * source_tri[t] holds the retail source face index when triangle t lies within
	 * a single source face (with source_corner_uv[6*t..6*t+5] = 3x(u,v)),
	 * or UINT32_MAX if generated / spanning multiple source faces. */
	uint32_t *source_tri;       /* tcount (optional; NULL if omitted) */
	float    *source_corner_uv; /* 6 * tcount (optional; NULL if omitted) */
	uint32_t  vcount;
	uint32_t  tcount;
};

/* Rigid batch layout record (ordered identically to geometry/{near,compact}-batches.json). */
struct rt_recipe_batch_desc
{
	uint16_t    part_id;
	uint16_t    material_id;
	int16_t     rigid_node;
	uint16_t    reserved;
	const char *bone_name;
	uint32_t    first_vert;
	uint32_t    vcount;
	uint32_t    first_tri;
	uint32_t    tcount;
	float       node_scale_hint; /* 1.15f for Pistol R42 slide (applied once by pose), 1.0f else */
};

/* Declarative optical / live-display descriptor emitted by the provider. */
struct rt_recipe_optic_desc
{
	const char *name;
	uint32_t    kind;            /* enum rt_recipe_optic_kind */
	uint16_t    part_id;
	uint16_t    chart_id;
	int16_t     rigid_node;
	uint16_t    interfaces;
	float       ior;
	float       f0;
	float       roughness;
	float       layer_depth_wu;
	float       absorption_rgb[3];
	float       emission_rgb[3];
	int         separate_draw_preserved;
};

static inline void rt_recipe_surface_meta_init(struct rt_recipe_surface_meta *meta)
{
	if (meta != NULL)
		memset(meta, 0, sizeof(*meta));
}

static inline void rt_recipe_surface_meta_free(struct rt_recipe_surface_meta *meta)
{
	if (meta == NULL)
		return;
	free(meta->part_id);
	free(meta->batch_id);
	free(meta->chart_id);
	free(meta->rigid_node);
	free(meta->feature_id);
	free(meta->bake_uv);
	free(meta->tan_sign);
	free(meta->source_tri);
	free(meta->source_corner_uv);
	memset(meta, 0, sizeof(*meta));
}

#endif /* RT_RECIPE_SURFACE_META_DEFINED */

/* ---------- Pistol R42 constants & feature IDs ---------- */

#define RT_RECIPE_PISTOL_R42_VERSION               42u
#define RT_RECIPE_PISTOL_R42_MODEL_TAG             "weapons/pistol/fp/fp"
#define RT_RECIPE_PISTOL_R42_SHADER_SILVER         "weapons/pistol/fp/shaders/silver"
#define RT_RECIPE_PISTOL_R42_SHADER_BLACK          "weapons/pistol/fp/shaders/black"
#define RT_RECIPE_PISTOL_R42_ATLAS_SIZE            2048u
#define RT_RECIPE_PISTOL_R42_ATLAS_GUTTER          8u
#define RT_RECIPE_PISTOL_R42_BATCH_COUNT           9u
#define RT_RECIPE_PISTOL_R42_RIGID_NODE_COUNT      6u
#define RT_RECIPE_PISTOL_R42_RETAIL_PART0_VERTS    1283u
#define RT_RECIPE_PISTOL_R42_RETAIL_PART0_TRIS     1156u
#define RT_RECIPE_PISTOL_R42_RETAIL_PART1_VERTS    317u
#define RT_RECIPE_PISTOL_R42_RETAIL_PART1_TRIS     276u
#define RT_RECIPE_PISTOL_R42_NEAR_VERTS            39427u
#define RT_RECIPE_PISTOL_R42_NEAR_TRIS             61484u
#define RT_RECIPE_PISTOL_R42_COMPACT_VERTS         31048u
#define RT_RECIPE_PISTOL_R42_COMPACT_TRIS          45432u
#define RT_RECIPE_PISTOL_R42_PROTECTED_COVER_FACES 1444u
#define RT_RECIPE_PISTOL_R42_SLIDE_NODE            2
#define RT_RECIPE_PISTOL_R42_BULLET_NODE           5
#define RT_RECIPE_PISTOL_R42_SLIDE_SCALE           1.15f

enum rt_pistol_r42_feature_id
{
	RT_PISTOL_R42_FEAT_RETAIL_REFINED   = 0x42000000u,
	RT_PISTOL_R42_FEAT_COVER_ROLLED     = 0x42000054u, /* part 0 chart 54 outer cover */
	RT_PISTOL_R42_FEAT_COVER_PROTECTED  = 0x42001444u, /* part 0 chart 54, min_x < 16.5 mm */
	RT_PISTOL_R42_FEAT_SPLIT_HOUSING    = 0x42000055u, /* part 0 charts 55, 56 */
	RT_PISTOL_R42_FEAT_OPTIC_HOUSING    = 0x42000052u, /* part 0 chart 52 */
	RT_PISTOL_R42_FEAT_SLIDE_SHOULDER   = 0x42000006u, /* part 0 charts 6, 7 */
	RT_PISTOL_R42_FEAT_MAGAZINE_CHANNEL = 0x42000016u, /* part 0 charts 16, 17 */
	RT_PISTOL_R42_FEAT_CONTROL_RIBS     = 0x42000062u, /* part 0 chart 62 */
	RT_PISTOL_R42_FEAT_GRIP_STIPPLE     = 0x42010025u, /* part 1 chart 25 */
	RT_PISTOL_R42_FEAT_MAG_EXTENSION    = 0x42010026u, /* part 1 chart 26 */
	RT_PISTOL_R42_FEAT_UPPER_GRIP       = 0x42010028u, /* part 1 chart 28 */
	RT_PISTOL_R42_FEAT_OPTIC_AMBER_HELD = 0x42010030u, /* part 1 chart 30: twin amber two-interface */
	RT_PISTOL_R42_FEAT_OPTIC_FRONT_RED  = 0x42010031u, /* part 1 chart 31: front red two-interface */
	RT_PISTOL_R42_FEAT_OPTIC_SEAT       = 0x42010033u  /* part 1 charts 33, 35 */
};

struct rt_pistol_r42_atlas_chart
{
	uint16_t part_id;
	uint16_t chart_id;
	uint16_t xywh[4];
	double   min_p[2];
	double   max_p[2];
	uint8_t  bone_mask; /* bitmask of rigid node indices (0..6) */
};

struct rt_pistol_r42_input
{
	struct rt_recipe_retail_part parts[2]; /* 0 = silver, 1 = black */
	const char *const *node_names;         /* optional; if non-NULL, checked against 6 active rigid nodes */
	uint32_t           node_count;
	/* Optional path to compiled R42 study tier folder containing 0.mesh and 1.mesh
	 * (e.g. build/ar-study/v2/pistol-r25/opt42/near or .../compact). When NULL,
	 * runs the native C11 retail-buffer procedural fallback directly from parts[0..1]. */
	const char        *study_tier_dir;
	int                winding_mode;        /* RT_REFINE_WINDING_CCW (default) or CW */
	int                emit_correspondence; /* 1 to emit source_tri + source_corner_uv */
};

struct rt_pistol_r42_result
{
	uint32_t                    recipe_version; /* 42 */
	int                         quality;        /* RT_RECIPE_QUALITY_NEAR / COMPACT */
	int                         used_study_tier;
	int                         retail_fingerprint_ok;
	int                         protected_cover_set_exact;
	int                         slide_scale_applied_in_geometry; /* always 0: applied once by pose */
	uint32_t                    batch_count;                     /* 9 */
	uint32_t                    rigid_node_count;                /* 6 */
	uint32_t                    protected_cover_faces;           /* 1444 */
	uint32_t                    total_verts;
	uint32_t                    total_tris;
	struct rt_recipe_batch_desc batches[RT_RECIPE_PISTOL_R42_BATCH_COUNT];
	uint32_t                    optic_count;                     /* 2 */
	struct rt_recipe_optic_desc optics[2];
	uint8_t                     protected_cover_sha256[32];
	double                      max_uv_roundtrip_err;
	float                       slide_bind_x_min_wu;
	float                       slide_bind_x_max_wu;
};

/* ---------- Pistol R42 provider API ---------- */

/* Validate retail part 0 (silver) & part 1 (black) counts, canonical UV SHA-256
 * digests, and optional node names. Returns 1 on exact match, 0 on mismatch. */
int rt_recipe_pistol_r42_validate_retail(const struct rt_pistol_r42_input *in);

/* Query embedded 2048x2048 atlas.json chart table (keyed by (part_id, chart_id)). */
uint32_t rt_recipe_pistol_r42_atlas_chart_count(uint16_t part_id);
const struct rt_pistol_r42_atlas_chart *rt_recipe_pistol_r42_find_chart(
	uint16_t part_id,
	uint16_t chart_id);

/* Decode packed study UV (in 512-texel units) to (chart_id, local p[2]) per inspect33.py. */
int rt_recipe_pistol_r42_decode_study_uv(
	const double u512[2],
	uint16_t *out_chart_id,
	double out_p[2]);

/* Encode/decode 2048x2048 atlas bake UV with 8-texel gutters per geometry/atlas.json. */
int rt_recipe_pistol_r42_encode_uv(
	uint16_t part_id,
	uint16_t chart_id,
	const double p[2],
	float out_bake_uv[2]);

int rt_recipe_pistol_r42_decode_uv(
	uint16_t part_id,
	uint16_t chart_id,
	const float bake_uv[2],
	double out_p[2]);

/* Evaluate the exact R42 analytical rolled cover surface (build42.py surface(X,U) + geom(A))
 * in milli-WU (pos_mm) and unit outward normal (out_nrm). */
void rt_recipe_pistol_r42_eval_cover_surface(
	double X,
	double U,
	double out_pos_mm[3],
	double out_nrm[3]);

/* Verify the actual protected cover face set (part 0, chart 54, min_x < 16.5 mm):
 * checks both count == 1444 and canonical sorted FP32 vertex-triplet SHA-256 match
 * against the R42 study source face set. Returns 1 if exact match, 0 otherwise. */
int rt_recipe_pistol_r42_verify_protected_cover_faces(
	const struct rt_refine_mesh *mesh,
	const struct rt_recipe_surface_meta *meta,
	uint32_t *out_count,
	uint8_t out_sha256[32]);

/* Populate the two-interface optical insert descriptors (charts 30 amber & 31 front red). */
int rt_recipe_pistol_r42_get_optics(
	struct rt_recipe_optic_desc out_optics[2],
	uint32_t *out_count);

/* Build FP Pistol R42 at explicit fixed quality (RT_RECIPE_QUALITY_NEAR or COMPACT).
 * Validates retail fingerprints first; returns 0 cleanly on mismatch with empty outputs. */
int rt_recipe_pistol_r42_build(
	const struct rt_pistol_r42_input *in,
	int quality,
	struct rt_refine_mesh *out_mesh,
	struct rt_recipe_surface_meta *out_meta,
	struct rt_pistol_r42_result *out_result);

#ifdef __cplusplus
}
#endif

#endif /* __HALO_VULKAN_RT_RECIPE_PISTOL_R42_H */
