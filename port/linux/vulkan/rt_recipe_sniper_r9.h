/*
RT_RECIPE_SNIPER_R9.H

Native versioned C11 recipe provider for first-person Sniper Rifle R9
(weapons/sniper rifle/fp/fp, recipe_version = 9).

Matches Astra's build/handoff/sniper-r9 specification:
- Explicit fixed quality tiers: Near (49,897 tris / 31,812 verts) and
  Compact (36,279 tris / 23,750 verts); never overloads Mid LOD.
- 6 rigid batches across 4 retail nodes (frame gun, frame magazine,
  frame ophandle, frame bullet); decals, pickup/3P model, hands, and
  the separately drawn live rear waveform display remain preserved.
- Validates retail part 0 (metal: 1,965 tris) and part 2 (grip: 249 tris)
  canonical UV SHA-256 digests and node names before replacing; returns 0
  cleanly on mismatch so the caller falls back to retail with zero generic
  beveling.
- Preserves scope silhouette, sealed analytical side window (statusWindow,
  zone 8, IOR 1.49, depth 0.00043 WU), live gauge, and separate rear waveform
  mount metadata (zone 33 faceplate).
- Exact 36-zone 2048^2 8-texel-gutter atlas mapping with signed
  min_uv512/max_uv512 and zone-specific coordinate decoding matching
  geometry/atlas.json and opt/common.py.
*/

#ifndef __HALO_VULKAN_RT_RECIPE_SNIPER_R9_H
#define __HALO_VULKAN_RT_RECIPE_SNIPER_R9_H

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

/* ---------- Sniper R9 constants & feature IDs ---------- */

#define RT_RECIPE_SNIPER_R9_VERSION             9u
#define RT_RECIPE_SNIPER_R9_MODEL_TAG           "weapons/sniper rifle/fp/fp"
#define RT_RECIPE_SNIPER_R9_SHADER_METAL        "weapons/sniper rifle/shaders/sniper rifle metal"
#define RT_RECIPE_SNIPER_R9_SHADER_GRIP         "weapons/sniper rifle/shaders/sniper rifle grip"
#define RT_RECIPE_SNIPER_R9_ATLAS_SIZE          2048u
#define RT_RECIPE_SNIPER_R9_ATLAS_GUTTER        8u
#define RT_RECIPE_SNIPER_R9_ZONE_COUNT          36u
#define RT_RECIPE_SNIPER_R9_BATCH_COUNT         6u
#define RT_RECIPE_SNIPER_R9_RIGID_NODE_COUNT    4u
#define RT_RECIPE_SNIPER_R9_RETAIL_PART0_TRIS   1965u
#define RT_RECIPE_SNIPER_R9_RETAIL_PART2_TRIS   249u
#define RT_RECIPE_SNIPER_R9_NEAR_VERTS          31812u
#define RT_RECIPE_SNIPER_R9_NEAR_TRIS           49897u
#define RT_RECIPE_SNIPER_R9_COMPACT_VERTS       23750u
#define RT_RECIPE_SNIPER_R9_COMPACT_TRIS        36279u

enum rt_sniper_r9_feature_id
{
	RT_SNIPER_R9_FEAT_RETAIL_REFINED    = 0x09000000u,
	RT_SNIPER_R9_FEAT_SOCKETS_RECESSED  = 0x09000003u, /* zone 3: 14 hex sockets */
	RT_SNIPER_R9_FEAT_SIDE_WINDOW       = 0x09000008u, /* zone 8: sealed analytical statusWindow */
	RT_SNIPER_R9_FEAT_FOREGRIP_PAD      = 0x09000030u, /* zone 30: forward elastomer grip */
	RT_SNIPER_R9_FEAT_PISTOL_GRIP_PAD   = 0x09000031u, /* zone 31: rear pistol grip */
	RT_SNIPER_R9_FEAT_SCOPE_SHELL       = 0x09000032u, /* zone 32: rounded optical housing & barrel */
	RT_SNIPER_R9_FEAT_REAR_FACEPLATE    = 0x09000033u, /* zone 33: recessed rear faceplate behind live waveform */
	RT_SNIPER_R9_FEAT_MACHINED_WHEEL    = 0x09000034u, /* zone 34: 16-flute machined wheel (frame ophandle) */
	RT_SNIPER_R9_FEAT_JOINT_SEAL        = 0x09000035u  /* zone 35: receiver-to-stock rolled seal (right half of zone 8) */
};

struct rt_sniper_r9_atlas_zone
{
	uint16_t    zone_id;
	uint16_t    part_id;      /* 0 = metal (recipe 10), 1 = grip (recipe 11) */
	uint16_t    recipe_token; /* 10 or 11 */
	const char *name;
	uint16_t    xywh[4];
	double      min_uv512[2];
	double      max_uv512[2];
};

struct rt_sniper_r9_input
{
	struct rt_recipe_retail_part retail_part0; /* metal: retail part 0 (1,965 tris) */
	struct rt_recipe_retail_part retail_part2; /* grip:  retail part 2 (249 tris) */
	const char *const *node_names;             /* optional; if non-NULL, checked against 4 retail nodes */
	uint32_t           node_count;
	/* Optional path to compiled R9 study tier folder containing 0.mesh and 1.mesh
	 * (e.g. build/ar-study/v2/sniper-study/opt/near or .../compact). When NULL,
	 * runs the native C11 retail-buffer procedural path directly from retail_part0/2. */
	const char        *study_tier_dir;
	int                winding_mode;           /* RT_REFINE_WINDING_CCW (default) or CW */
	int                emit_correspondence;    /* 1 to emit source_tri + source_corner_uv */
};

struct rt_sniper_r9_result
{
	uint32_t                    recipe_version; /* 9 */
	int                         quality;        /* RT_RECIPE_QUALITY_NEAR / COMPACT */
	int                         used_study_tier;
	int                         retail_fingerprint_ok;
	uint32_t                    batch_count;      /* 6 */
	uint32_t                    rigid_node_count; /* 4 */
	uint32_t                    window_tris;      /* zone 8 */
	uint32_t                    scope_tris;       /* zone 32 */
	uint32_t                    faceplate_tris;   /* zone 33 */
	uint32_t                    wheel_tris;       /* zone 34 */
	uint32_t                    joint_tris;       /* zone 35 */
	uint32_t                    total_verts;
	uint32_t                    total_tris;
	struct rt_recipe_batch_desc batches[RT_RECIPE_SNIPER_R9_BATCH_COUNT];
	uint32_t                    optic_count;      /* 2: analytical side window + separate live rear waveform */
	struct rt_recipe_optic_desc optics[2];
	double                      max_uv_roundtrip_err;
};

/* ---------- Sniper R9 provider API ---------- */

/* Validate retail part 0 (metal) & part 2 (grip) triangle counts, canonical UV
 * SHA-256 digests, and optional node names. Returns 1 on exact match, 0 on mismatch. */
int rt_recipe_sniper_r9_validate_retail(const struct rt_sniper_r9_input *in);

/* Query embedded 36-zone 2048x2048 atlas.json table. */
uint32_t rt_recipe_sniper_r9_atlas_zone_count(void);
const struct rt_sniper_r9_atlas_zone *rt_recipe_sniper_r9_find_zone(uint16_t zone_id);

/* Classify signed uv512 + rigid_node into zone ID 0..35 matching opt/common.py. */
uint16_t rt_recipe_sniper_r9_classify_zone(const double uv512[2], int rigid_node);

/* Encode/decode 2048x2048 atlas bake UV with 8-texel gutters and signed min_uv512/max_uv512. */
int rt_recipe_sniper_r9_encode_uv(
	uint16_t zone_id,
	const double uv512[2],
	float out_bake_uv[2]);

int rt_recipe_sniper_r9_decode_uv(
	uint16_t zone_id,
	const float bake_uv[2],
	double out_uv512[2]);

/* Decode zone-specific local coordinates from signed uv512:
 * - Negative U (zones 0..31, 35): grid = (-U/512, 1+V/512)*4, local = (fract(grid)-0.02)/0.96
 * - Positive U (zones 32..34): direct scope / faceplate / wheel coordinates in 512-texel units. */
int rt_recipe_sniper_r9_decode_zone_local(
	uint16_t zone_id,
	const double uv512[2],
	double out_local[2]);

/* Build the analytical sealed side status window (r9/build.py window(), zone 8)
 * directly in FP32 with unit normals, orthonormal TBN, and 2048^2 bake UVs. */
int rt_recipe_sniper_r9_build_side_window(
	uint16_t metal_material_id,
	int winding_mode,
	struct rt_refine_mesh *out_mesh,
	struct rt_recipe_surface_meta *out_meta);

/* Populate the analytical side window + separate live rear waveform mount descriptors. */
int rt_recipe_sniper_r9_get_optics(
	struct rt_recipe_optic_desc out_optics[2],
	uint32_t *out_count);

/* Build FP Sniper R9 at explicit fixed quality (RT_RECIPE_QUALITY_NEAR or COMPACT).
 * Validates retail fingerprints first; returns 0 cleanly on mismatch with empty outputs. */
int rt_recipe_sniper_r9_build(
	const struct rt_sniper_r9_input *in,
	int quality,
	struct rt_refine_mesh *out_mesh,
	struct rt_recipe_surface_meta *out_meta,
	struct rt_sniper_r9_result *out_result);

#ifdef __cplusplus
}
#endif

#endif /* __HALO_VULKAN_RT_RECIPE_SNIPER_R9_H */
