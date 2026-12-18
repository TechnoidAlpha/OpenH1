/*
ACTOR_CHIEF_GEO.H

Master Chief R15 multi-tier procedural geometry & bone attachments
("characters/cyborg/cyborg", campaign/singleplayer only):
- Tier 0 Near  (geo[0]): 30,804 shell + 416 visor + 7,012 attachments = 38,232 tris
- Tier 1 Mid   (geo[1]): 13,940 shell + 416 visor + 3,810 attachments = 18,166 tris
- Tier 2 Crowd (geo[2]):  6,162 shell + 104 visor + 1,544 attachments =  7,810 tris
- Tier 3 Far   (geo[3]): optional (HALO_ACTOR_CHIEF_FAR_LOD=1 -> 1,632 + 32 = 1,664 tris;
  default OFF holds Tier 2 Crowd across geo[3])

Pure deterministic C89 (gnu89), halo_math.h transcendentals only, zero FMA.
Controlled by HALO_ACTOR_CHIEF_GEO (default ON; "0" disables) and
HALO_ACTOR_CHIEF_FAR_LOD (default OFF; "1" enables Tier 3 Far on geo[3]).
*/

#ifndef __ACTOR_CHIEF_GEO_H
#define __ACTOR_CHIEF_GEO_H

struct model_vertex_uncompressed;

enum
{
	ACTOR_CHIEF_TIER_NEAR  = 0,
	ACTOR_CHIEF_TIER_MID   = 1,
	ACTOR_CHIEF_TIER_CROWD = 2,
	ACTOR_CHIEF_TIER_FAR   = 3,
	ACTOR_CHIEF_TIER_COUNT = 4,

	ACTOR_CHIEF_NODE_COUNT = 19,

	ACTOR_CHIEF_ATTACH_SEAL     = 0,
	ACTOR_CHIEF_ATTACH_FACE     = 1,
	ACTOR_CHIEF_ATTACH_TREAD    = 2,
	ACTOR_CHIEF_ATTACH_FITTINGS = 3,
	ACTOR_CHIEF_ATTACH_DIGITS   = 4,
	ACTOR_CHIEF_ATTACH_MAX      = 5
};

/* Snapshot of a retail model geometry part unpacked in Halo bind space (WU). */
struct actor_chief_part_snapshot
{
	struct model_vertex_uncompressed const *verts;
	long vcount;
	unsigned short const *tris; /* Halo CW outward triangles (3 * tcount) */
	long tcount;
	/* Optional 32-byte SHA-256 computed over unflipped retail strip UV triangles
	 * in part_geometry order. If has_uv_sha256 == 0, computed directly over tris. */
	unsigned char uv_sha256[32];
	int has_uv_sha256;
};

/* Input snapshot for Master Chief R15 multi-tier procedural build. */
struct actor_chief_input
{
	char const *node_names[ACTOR_CHIEF_NODE_COUNT];
	float node_pivots[ACTOR_CHIEF_NODE_COUNT][3];
	long node_count;
	float uv_scale_u;
	float uv_scale_v;
	struct actor_chief_part_snapshot geo0_armor;
	struct actor_chief_part_snapshot geo0_visor;
	struct actor_chief_part_snapshot geo2_armor;
	struct actor_chief_part_snapshot geo2_visor;
};

/* One generated attachment part in Halo bind space (WU, Halo CW outward winding). */
struct actor_chief_attach_mesh
{
	char const *label;
	float *pos;           /* 3 * vcount (Halo WU) */
	float *nrm;           /* 3 * vcount (unit normals) */
	float *uv;            /* 2 * vcount (exact gutter cell-center UVs in [0, 1]) */
	unsigned short *tris; /* 3 * tcount (Halo CW outward winding) */
	short *nodes2;        /* 2 * vcount (bone indices 0..18) */
	float *weights2;      /* 2 * vcount (w0, w1 with w0 + w1 = 1) */
	long vcount;
	long tcount;
	short default_node;
};

/* Complete built output for one LOD tier. */
struct actor_chief_tier_result
{
	int tier;
	int valid;
	/* Replacement armor shell (shader_index = 2, Halo WU, CW outward winding) */
	struct model_vertex_uncompressed *shell_verts;
	long shell_vcount;
	unsigned short *shell_tris;
	long shell_tcount;
	/* Replacement visor (shader_index = 3, Halo WU, CW outward winding) */
	struct model_vertex_uncompressed *visor_verts;
	long visor_vcount;
	unsigned short *visor_tris;
	long visor_tcount;
	/* Separate attachment parts (shader_index = 2, Halo WU, CW outward winding) */
	struct actor_chief_attach_mesh attachments[ACTOR_CHIEF_ATTACH_MAX];
	long attachment_count;
	/* Build diagnostics */
	double min_area_ratio;
	long displaced_positions;
	long total_verts;
	long total_tris;
};

/* Returns 1 if HALO_ACTOR_CHIEF_GEO is enabled (default ON unless set to "0"). */
int actor_chief_geo_enabled(void);

/* Returns 1 if HALO_ACTOR_CHIEF_FAR_LOD is enabled (default OFF unless set to "1"). */
int actor_chief_far_lod_enabled(void);

/* Returns 1 if folded_name is "characters/cyborg/cyborg". */
int actor_chief_is_model(char const *folded_name);

/* Map a study material ID to its Frozen Cross-Track Contract 512x512 gutter UV
 * cell center (u_px/512, v_px/512). Returns 1 if known, 0 otherwise. */
int actor_chief_material_uv(int material_id, float *out_u, float *out_v);

/* Build all requested tiers (0=Near, 1=Mid, 2=Crowd, and optionally 3=Far when
 * build_far_tier != 0; otherwise out_tiers[3].valid remains 0).
 * Validates the 19-node bip01 skeleton and geo[0] retail UV SHA-256 first.
 * Returns 1 on success (caller must free each valid tier with actor_chief_tier_free),
 * or 0 on validation/allocation failure (leaves all out_tiers clean). */
int actor_chief_build_all(
	struct actor_chief_input const *input,
	int build_far_tier,
	struct actor_chief_tier_result out_tiers[ACTOR_CHIEF_TIER_COUNT]);

/* Build a single tier (0..3). Returns 1 on success, 0 on failure. */
int actor_chief_build_tier(
	struct actor_chief_input const *input,
	int tier,
	struct actor_chief_tier_result *out);

/* Free all heap allocations inside a built tier result. */
void actor_chief_tier_free(struct actor_chief_tier_result *res);

#endif
