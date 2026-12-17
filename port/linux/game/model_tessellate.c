/*
MODEL_TESSELLATE.C

Crease-Preserving PN-Triangle / Phong Load-Time Tessellation for Iconic
1P Weapons & Vehicles.

When a map's tags load (after warthog_tires_3d_tags_loaded so Warthog 3D
tires and Scorpion 3D track cleats are preserved untouched):
- Filters to curated organic/curved Covenant 1P weapons and curved vehicles
  (LOD slots 4 and 3), skipping angular hard-surface UNSC weapons,
  flat/transparent/decal/HUD/tire/tread shaders and stripped parts.
- Unpacks compressed (32B, bypassing Bungie's /255 node_weight bug) and
  uncompressed (68B) model vertex buffers safely.
- Welds coincident positions (eps = 1e-4) per dominant bone and compatible
  authored normal (< 25 degrees) so UV seams remain 100% watertight while
  separately articulated sub-parts and Bungie's hard-edge splits never weld
  together.
- Detects >= 25-degree creases, boundary/non-manifold edges, and bone-set
  boundaries on undirected welded edges. Pure-flat parts are skipped cleanly.
- Subdivides adaptively (K=3 for <= 650 tris, K=2 for <= 4000 tris, stepping
  down to stay strictly under 32k tris and 48k verts / 16-bit index limit)
  using damped cubic Bezier PN-triangles (Vlachos) evaluated canonically on
  welded edges for bit-identical UV seam positions (0 cracks).
- Interpolates rigged 2-bone skinning weights across up to 6 corner influences
  (merging duplicates, keeping top 2, renormalizing w0 + w1 = 1) for both
  global and local node parts.
- Recomputes crease-aware (< 25-degree) area-weighted smooth normals and
  Gram-Schmidt re-orthogonalized TBN frames preserving original handedness.
- Backs up original buffers (up to 512 parts) and restores/frees cleanly on
  map unload. Controlled by HALO_MODEL_TESSELLATION (default ON unless "0").
*/

/* ---------- headers */

#include "cseries.h"
#include "cseries/cseries_windows.h"
#include "errors.h"
#include "cache/cache_files.h"
#include "math/real_math.h"
#include "models/model_definitions.h"
#include "rasterizer/rasterizer.h"
#include "rasterizer/rasterizer_geometry.h"
#include "rasterizer/rasterizer_model_types.h"
#include "shaders/shader_definitions.h"
#include "shaders/shaders.h"
#include "tag_files/tag_groups.h"
#include "model_tessellate.h"
#include "scenery_rock.h"
#include "scenery_frag.h"
#include "scenery_flora.h"
#include "scenery_launcher.h"
#include "scenery_warthog.h"
#include "scenery_pelican.h"
#include "scenery_scorpion.h"
#include "scenery_jackal.h"
#include "scenery_covenant.h"
#include "scenery_ghost.h"
#include "scenery_pickups.h"
#include "scenery_banshee.h"
#include "scenery_wraith.h"
#include "scenery_shade.h"

#include <float.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xtl.h>

/* ---------- external declarations */

extern D3DDevice *global_d3d_device;

boolean tag_index_is_group(long tag_index, long group_tag);
char *tag_get_name(long tag_index);
void platform_log(char const *format, ...);
void d3d8_geometry_named(const void *base, unsigned long size, const char *name);
void d3d8_geometry_unnamed(const void *base);
int warthog_tires_3d_part_modified(void const *part);
void *cache_files_tag_instances(long *count);
void cache_files_set_tag_instances(void *instances, long count);

/* ---------- constants */

enum
{
	_mtess_part_stripped_bit = 0,
	_mtess_frag_role_none = 0,
	_mtess_frag_role_body = 1,
	_mtess_frag_role_upper = 2,
	_mtess_frag_role_decal = 3,
	_mtess_normal_profile_none = 0,
	_mtess_normal_profile_shotgun_fp = 1,
	_mtess_normal_profile_pistol_fp = 2,
	_mtess_normal_profile_launcher_body = 3,
	_mtess_normal_profile_launcher_tubes = 4,
	MTESS_FPHS_ORGANIC_BIT = 0x100,
	MTESS_VEH_ROLE_NONE = 0,
	MTESS_VEH_ROLE_WARTHOG_HULL = 1,
	MTESS_VEH_ROLE_SCORPION_HULL_REFLECTIVE = 2,
	MTESS_MAX_BACKUPS = 4096,
	MTESS_K3_MAX_TRIS = 650,
	MTESS_MAX_ORIG_TRIS = 4000,
	MTESS_MAX_SUBDIV_TRIS = 32000,
	MTESS_MAX_SUBDIV_VERTS = 48000,
	MTESS_ROCK_MAX_LEVELS = 3,
	MTESS_ROCK_MAX_TRIS = 18000,
};

#define MTESS_PI 3.14159265358979323846

/* cos(25 degrees) */
#define MTESS_CREASE_COS 0.90630779f
/* Spatial weld tolerance (Halo world units) and grid cell size (> 2 * eps) */
#define MTESS_WELD_EPS 1e-4f
#define MTESS_WELD_CELL 2.5e-4f
/* PN-triangle edge damping toward linear (prevents thin bevel bulging) */
#define MTESS_PN_EDGE_DAMP 0.55f
/* Damped Vlachos center elevation factor */
#define MTESS_PN_CENTER_FACTOR 0.25f

/* ---------- structures */

/* This build's model geometry, part and shader reference (matching models.c
and warthog_tires_3d.c). */
struct mtess_model_geometry
{
	byte reserved[0x24];
	struct tag_block parts;
};

struct mtess_model_geometry_part
{
	unsigned long flags;
	short shader_index;
	char previous_part_index;
	char next_part_index;
	short centroid_primary_node_index;
	short centroid_secondary_node_index;
	real centroid_primary_node_weight;
	real centroid_secondary_node_weight;
	real_point3d centroid;
	struct tag_block uncompressed_vertices;
	struct tag_block compressed_vertices;
	struct tag_block triangles;
	struct triangle_buffer triangle_buffer;
	struct vertex_buffer vertex_buffer;
};

struct mtess_model_shader_reference
{
	struct tag_reference shader;
	short permutation_index;
	word pad;
	long unused[3];
};

typedef char mtess_verify_geometry_size[sizeof(struct mtess_model_geometry) == 0x30 ? 1 : -1];
typedef char mtess_verify_part_size[sizeof(struct mtess_model_geometry_part) == 0x68 ? 1 : -1];
typedef char mtess_verify_shader_ref_size[sizeof(struct mtess_model_shader_reference) == 0x20 ? 1 : -1];

struct mtess_backup
{
	struct mtess_model_geometry_part *part;
	struct vertex_buffer orig_vertex_buffer;
	struct triangle_buffer orig_triangle_buffer;
	void *vb_mem;
	boolean vb_contiguous;
	void *ib_mem;
	boolean ib_contiguous;
};

struct mtess_tri_bones
{
	short nodes[3];
};

struct mtess_weld_edge
{
	long w_lo;
	long w_hi;
	long adj_count;
	long tri0;
	long tri1;
	boolean is_crease;
	real_point3d b_lo;
	real_point3d b_hi;
};

struct mtess_vert_edge
{
	unsigned short u_lo;
	unsigned short u_hi;
	long first_vert;
};

/* ---------- table-driven study registry */

struct mtess_global_stats
{
	long smoothed_parts;
	long beveled_parts;
	long total_beveled_edges;
	long smoothed_models;
	long total_old_tris;
	long total_new_tris;
	long scorpion_parts;
	long scorpion_old_tris;
	long scorpion_new_tris;
	long shotgun_profile_verts;
	long pistol_profile_verts;
	long launcher_profile_verts;
};

struct mtess_study_stats
{
	long parts;
	long models;
	long old_tris;
	long new_tris;
	int last_variant;
};

struct mtess_model_ctx
{
	char const *raw_name;
	char folded_name[256];
	struct model const *model;
	struct mtess_global_stats *global;
	int model_variant;
	float uv_su;
	float uv_sv;
	int shader_role[MAXIMUM_SHADERS_PER_MODEL];
	boolean shader_skip[MAXIMUM_SHADERS_PER_MODEL];
	boolean model_touched;
	boolean model_had_smoothed;
	float *frag_lod0_upper_pos;
	unsigned short *frag_lod0_upper_tris;
	long frag_lod0_upper_vcount;
	long frag_lod0_upper_tcount;
};

enum
{
	MTESS_STUDY_FLAG_ALLOW_TRANSPARENT = (1u << 0),
	MTESS_STUDY_FLAG_ALLOW_DECAL       = (1u << 1),
	MTESS_STUDY_FLAG_SKIP_BY_NAME      = (1u << 2),
	MTESS_STUDY_FLAG_HIGHEST_LOD_ONLY  = (1u << 3),
	MTESS_STUDY_FLAG_CUSTOM_LOG        = (1u << 4),
};

typedef int (*mtess_enabled_fn)(void);
typedef boolean (*mtess_match_model_fn)(char const *raw_name, char const *folded_name, int *out_variant);
typedef int (*mtess_classify_shader_fn)(
	struct mtess_model_ctx const *ctx,
	char const *shader_name,
	boolean is_transparent,
	boolean is_decal,
	boolean *out_skip);
typedef boolean (*mtess_refine_part_fn)(
	struct mtess_model_ctx *ctx,
	struct mtess_model_geometry_part *part,
	int shader_role,
	long lod_slot,
	struct mtess_study_stats *stats);

struct mtess_study_desc
{
	char const *name;
	char const *log_label;
	char const *prefix;
	int min_lod;
	int max_lod;
	unsigned int flags;
	mtess_enabled_fn is_enabled;
	mtess_match_model_fn match_model;
	mtess_classify_shader_fn classify_shader;
	mtess_refine_part_fn refine_part;
};

static int scenery_rocks_enabled(void);
static int frag_grenade_r2_enabled(void);
static boolean mtess_match_fp_weapon(char const *raw_name, char const *folded_name, int *out_variant);
static boolean mtess_match_fp_hard_surface(char const *raw_name, char const *folded_name, int *out_variant);
static boolean mtess_match_scenery_rock(char const *raw_name, char const *folded_name, int *out_variant);
static boolean mtess_match_scenery_flora(char const *raw_name, char const *folded_name, int *out_variant);
static boolean mtess_match_scenery_covenant(char const *raw_name, char const *folded_name, int *out_variant);
static boolean mtess_match_pelican(char const *raw_name, char const *folded_name, int *out_variant);
static boolean mtess_match_jackal(char const *raw_name, char const *folded_name, int *out_variant);
static boolean mtess_match_ghost(char const *raw_name, char const *folded_name, int *out_variant);
static boolean mtess_match_pickups(char const *raw_name, char const *folded_name, int *out_variant);
static boolean mtess_match_banshee(char const *raw_name, char const *folded_name, int *out_variant);
static boolean mtess_match_wraith(char const *raw_name, char const *folded_name, int *out_variant);
static boolean mtess_match_shade(char const *raw_name, char const *folded_name, int *out_variant);
static boolean mtess_match_frag_grenade(char const *raw_name, char const *folded_name, int *out_variant);
static boolean mtess_match_vehicle(char const *raw_name, char const *folded_name, int *out_variant);
static int mtess_shader_fp_hard_surface(struct mtess_model_ctx const *ctx, char const *shader_name, boolean is_transparent, boolean is_decal, boolean *out_skip);
static int mtess_shader_scenery_flora(struct mtess_model_ctx const *ctx, char const *shader_name, boolean is_transparent, boolean is_decal, boolean *out_skip);
static int mtess_shader_scenery_covenant(struct mtess_model_ctx const *ctx, char const *shader_name, boolean is_transparent, boolean is_decal, boolean *out_skip);
static int mtess_shader_pelican(struct mtess_model_ctx const *ctx, char const *shader_name, boolean is_transparent, boolean is_decal, boolean *out_skip);
static int mtess_shader_jackal(struct mtess_model_ctx const *ctx, char const *shader_name, boolean is_transparent, boolean is_decal, boolean *out_skip);
static int mtess_shader_ghost(struct mtess_model_ctx const *ctx, char const *shader_name, boolean is_transparent, boolean is_decal, boolean *out_skip);
static int mtess_shader_pickups(struct mtess_model_ctx const *ctx, char const *shader_name, boolean is_transparent, boolean is_decal, boolean *out_skip);
static int mtess_shader_banshee(struct mtess_model_ctx const *ctx, char const *shader_name, boolean is_transparent, boolean is_decal, boolean *out_skip);
static int mtess_shader_wraith(struct mtess_model_ctx const *ctx, char const *shader_name, boolean is_transparent, boolean is_decal, boolean *out_skip);
static int mtess_shader_shade(struct mtess_model_ctx const *ctx, char const *shader_name, boolean is_transparent, boolean is_decal, boolean *out_skip);
static int mtess_shader_frag_grenade(struct mtess_model_ctx const *ctx, char const *shader_name, boolean is_transparent, boolean is_decal, boolean *out_skip);
static int mtess_shader_vehicle(struct mtess_model_ctx const *ctx, char const *shader_name, boolean is_transparent, boolean is_decal, boolean *out_skip);
static boolean mtess_refine_pn_part(struct mtess_model_ctx *ctx, struct mtess_model_geometry_part *part, int shader_role, long lod_slot, struct mtess_study_stats *stats);
static boolean mtess_refine_fp_hard_surface(struct mtess_model_ctx *ctx, struct mtess_model_geometry_part *part, int shader_role, long lod_slot, struct mtess_study_stats *stats);
static boolean mtess_refine_scenery_rock(struct mtess_model_ctx *ctx, struct mtess_model_geometry_part *part, int shader_role, long lod_slot, struct mtess_study_stats *stats);
static boolean mtess_refine_scenery_flora(struct mtess_model_ctx *ctx, struct mtess_model_geometry_part *part, int shader_role, long lod_slot, struct mtess_study_stats *stats);
static boolean mtess_refine_scenery_covenant(struct mtess_model_ctx *ctx, struct mtess_model_geometry_part *part, int shader_role, long lod_slot, struct mtess_study_stats *stats);
static boolean mtess_refine_pelican(struct mtess_model_ctx *ctx, struct mtess_model_geometry_part *part, int shader_role, long lod_slot, struct mtess_study_stats *stats);
static boolean mtess_refine_jackal(struct mtess_model_ctx *ctx, struct mtess_model_geometry_part *part, int shader_role, long lod_slot, struct mtess_study_stats *stats);
static boolean mtess_refine_ghost(struct mtess_model_ctx *ctx, struct mtess_model_geometry_part *part, int shader_role, long lod_slot, struct mtess_study_stats *stats);
static boolean mtess_refine_pickups(struct mtess_model_ctx *ctx, struct mtess_model_geometry_part *part, int shader_role, long lod_slot, struct mtess_study_stats *stats);
static boolean mtess_refine_banshee(struct mtess_model_ctx *ctx, struct mtess_model_geometry_part *part, int shader_role, long lod_slot, struct mtess_study_stats *stats);
static boolean mtess_refine_wraith(struct mtess_model_ctx *ctx, struct mtess_model_geometry_part *part, int shader_role, long lod_slot, struct mtess_study_stats *stats);
static boolean mtess_refine_shade(struct mtess_model_ctx *ctx, struct mtess_model_geometry_part *part, int shader_role, long lod_slot, struct mtess_study_stats *stats);
static boolean mtess_refine_frag_grenade(struct mtess_model_ctx *ctx, struct mtess_model_geometry_part *part, int shader_role, long lod_slot, struct mtess_study_stats *stats);
static boolean mtess_refine_vehicle(struct mtess_model_ctx *ctx, struct mtess_model_geometry_part *part, int shader_role, long lod_slot, struct mtess_study_stats *stats);

/* Ordered study table: specific vehicle/prop studies precede the generic vehicle fallback.
Adding a new Astra geometry study is a single row here + its 3-line callbacks below. */
static struct mtess_study_desc const g_mtess_studies[] =
{
	{ "fp_weapon", NULL, "weapons/", 3, 4,
	  MTESS_STUDY_FLAG_SKIP_BY_NAME | MTESS_STUDY_FLAG_CUSTOM_LOG,
	  NULL, mtess_match_fp_weapon, NULL, mtess_refine_pn_part },
	{ "fp_hard_surface", NULL, NULL, 3, 4,
	  MTESS_STUDY_FLAG_SKIP_BY_NAME | MTESS_STUDY_FLAG_CUSTOM_LOG,
	  NULL, mtess_match_fp_hard_surface, mtess_shader_fp_hard_surface, mtess_refine_fp_hard_surface },
	{ "scenery_rock", "boulder", NULL, 0, 4,
	  MTESS_STUDY_FLAG_HIGHEST_LOD_ONLY | MTESS_STUDY_FLAG_CUSTOM_LOG,
	  scenery_rocks_enabled, mtess_match_scenery_rock, NULL, mtess_refine_scenery_rock },
	{ "scenery_flora", "flora", NULL, 0, 4,
	  MTESS_STUDY_FLAG_ALLOW_TRANSPARENT | MTESS_STUDY_FLAG_HIGHEST_LOD_ONLY | MTESS_STUDY_FLAG_CUSTOM_LOG,
	  scenery_flora_enabled, mtess_match_scenery_flora, mtess_shader_scenery_flora, mtess_refine_scenery_flora },
	{ "scenery_covenant", "Covenant scenery R3", NULL, 0, 4,
	  MTESS_STUDY_FLAG_HIGHEST_LOD_ONLY,
	  scenery_covenant_enabled, mtess_match_scenery_covenant, mtess_shader_scenery_covenant, mtess_refine_scenery_covenant },
	{ "scenery_pelican", "Pelican R6", NULL, 3, 4,
	  MTESS_STUDY_FLAG_HIGHEST_LOD_ONLY,
	  scenery_pelican_enabled, mtess_match_pelican, mtess_shader_pelican, mtess_refine_pelican },
	{ "scenery_jackal", "Jackal R4", "characters/jackal/", 4, 4,
	  MTESS_STUDY_FLAG_ALLOW_TRANSPARENT | MTESS_STUDY_FLAG_ALLOW_DECAL | MTESS_STUDY_FLAG_HIGHEST_LOD_ONLY,
	  scenery_jackal_r4_enabled, mtess_match_jackal, mtess_shader_jackal, mtess_refine_jackal },
	{ "scenery_ghost", "Ghost R7", "vehicles/ghost/", 3, 4,
	  0u,
	  scenery_ghost_r7_enabled, mtess_match_ghost, mtess_shader_ghost, mtess_refine_ghost },
	{ "scenery_pickups", "pickups R3", "powerups/", 3, 4,
	  MTESS_STUDY_FLAG_ALLOW_TRANSPARENT,
	  scenery_pickups_enabled, mtess_match_pickups, mtess_shader_pickups, mtess_refine_pickups },
	{ "scenery_banshee", "Banshee R3", "vehicles/banshee/", 3, 4,
	  0u,
	  scenery_banshee_r3_enabled, mtess_match_banshee, mtess_shader_banshee, mtess_refine_banshee },
	{ "scenery_wraith", "Wraith R4", "vehicles/wraith/", 3, 4,
	  0u,
	  scenery_wraith_r4_enabled, mtess_match_wraith, mtess_shader_wraith, mtess_refine_wraith },
	{ "scenery_shade", "Shade Turret R5", NULL, 3, 4,
	  0u,
	  scenery_shade_r5_enabled, mtess_match_shade, mtess_shader_shade, mtess_refine_shade },
	{ "scenery_frag", "frag grenade R2", "weapons/frag grenade/", 3, 4,
	  MTESS_STUDY_FLAG_ALLOW_TRANSPARENT | MTESS_STUDY_FLAG_ALLOW_DECAL | MTESS_STUDY_FLAG_CUSTOM_LOG,
	  frag_grenade_r2_enabled, mtess_match_frag_grenade, mtess_shader_frag_grenade, mtess_refine_frag_grenade },
	{ "vehicle", NULL, "vehicles/", 3, 4,
	  MTESS_STUDY_FLAG_SKIP_BY_NAME | MTESS_STUDY_FLAG_CUSTOM_LOG,
	  NULL, mtess_match_vehicle, mtess_shader_vehicle, mtess_refine_vehicle },
};

#define MTESS_STUDY_COUNT (sizeof(g_mtess_studies) / sizeof(g_mtess_studies[0]))

/* ---------- globals */

static struct mtess_backup g_backups[MTESS_MAX_BACKUPS];
static long g_backup_count = 0;

/* ---------- small helpers */

static void safe_free(void *ptr)
{
	if (ptr)
		free(ptr);
}

static void *geometry_mem_alloc(unsigned long size, boolean *contiguous)
{
	void *mem;

	mem = XPhysicalAlloc(size, (unsigned long)-1, 0, PAGE_READWRITE);
	*contiguous = (mem != NULL);
	if (!mem)
		mem = system_malloc((long)size);
	return mem;
}

static void geometry_mem_free(void *mem, boolean contiguous)
{
	if (!mem)
		return;
	if (contiguous)
		XPhysicalFree(mem);
	else
		system_free(mem);
}

static boolean is_finite_real(real v)
{
	return (v >= -FLT_MAX && v <= FLT_MAX);
}

static real clamp01(real x)
{
	if (x < 0.0f)
		return 0.0f;
	if (x > 1.0f)
		return 1.0f;
	return x;
}

static real vec3_dot(real_vector3d const *a, real_vector3d const *b)
{
	return a->i * b->i + a->j * b->j + a->k * b->k;
}

static void vec3_cross(real_vector3d const *a, real_vector3d const *b, real_vector3d *out)
{
	real i, j, k;

	i = a->j * b->k - a->k * b->j;
	j = a->k * b->i - a->i * b->k;
	k = a->i * b->j - a->j * b->i;
	out->i = i;
	out->j = j;
	out->k = k;
}

static real vec3_normalize(real_vector3d *v)
{
	real len2, len, inv;

	if (!is_finite_real(v->i) || !is_finite_real(v->j) || !is_finite_real(v->k))
	{
		v->i = 0.0f;
		v->j = 0.0f;
		v->k = 1.0f;
		return 0.0f;
	}
	len2 = v->i * v->i + v->j * v->j + v->k * v->k;
	if (len2 <= 1e-12f)
		return 0.0f;
	len = (real)sqrt((double)len2);
	inv = 1.0f / len;
	v->i = PIN(v->i * inv, -1.0f, 1.0f);
	v->j = PIN(v->j * inv, -1.0f, 1.0f);
	v->k = PIN(v->k * inv, -1.0f, 1.0f);
	return len;
}

static void vec3_ensure_unit(real_vector3d *v, real fi, real fj, real fk)
{
	if (vec3_normalize(v) <= 1e-6f)
	{
		v->i = fi;
		v->j = fj;
		v->k = fk;
	}
}

/* Fold a tag path to lowercase with forward slashes */
static void fold_tag_name(char const *src, char *dst, size_t dst_size)
{
	size_t i;

	if (!src || !dst_size)
	{
		if (dst_size)
			dst[0] = '\0';
		return;
	}
	for (i = 0; src[i] && i + 1 < dst_size; i++)
	{
		char c = src[i];

		if (c == '\\')
			c = '/';
		else if (c >= 'A' && c <= 'Z')
			c = (char)(c - 'A' + 'a');
		dst[i] = c;
	}
	dst[i] = '\0';
}

static boolean model_tessellation_enabled(void)
{
	char const *env = getenv("HALO_MODEL_TESSELLATION");

	if (env && strcmp(env, "0") == 0)
		return FALSE;
	return TRUE;
}

static boolean fp_bevel_enabled(void)
{
	char const *env = getenv("HALO_FP_BEVEL");

	if (env && strcmp(env, "0") == 0)
		return FALSE;
	return TRUE;
}

static boolean fp_normal_profiles_enabled(void)
{
	char const *env = getenv("HALO_FP_NORMAL_PROFILES");

	if (env && strcmp(env, "0") == 0)
		return FALSE;
	return TRUE;
}

static int scenery_rocks_enabled(void)
{
	char const *env = getenv("HALO_SCENERY_ROCKS");

	if (env && strcmp(env, "0") == 0)
		return 0;
	return 1;
}

static int frag_grenade_r2_enabled(void)
{
	char const *env = getenv("HALO_FRAG_GRENADE_R2");

	if (env && strcmp(env, "0") == 0)
		return 0;
	return 1;
}

static boolean mtess_match_fp_weapon(char const *raw_name, char const *folded_name, int *out_variant)
{
	static char const *const fp_weapons[] =
	{
		"weapons/plasma rifle/fp/fp",
		"weapons/plasma pistol/fp/fp",
		"weapons/needler/fp/fp",
	};
	size_t i;

	(void)raw_name;
	(void)out_variant;
	for (i = 0; i < sizeof(fp_weapons) / sizeof(fp_weapons[0]); i++)
	{
		if (strcmp(folded_name, fp_weapons[i]) == 0)
			return TRUE;
	}
	return FALSE;
}

static boolean mtess_match_fp_hard_surface(char const *raw_name, char const *folded_name, int *out_variant)
{
	static char const *const fp_hard_surface[] =
	{
		"weapons/assault rifle/fp/fp",
		"weapons/pistol/fp/fp",
		"weapons/shotgun/fp/fp",
		"weapons/sniper rifle/fp/fp",
		"weapons/rocket launcher/fp/fp",
		"characters/cyborg/fp/fp",
	};
	size_t i;

	(void)raw_name;
	(void)out_variant;
	if (fp_bevel_enabled())
	{
		for (i = 0; i < sizeof(fp_hard_surface) / sizeof(fp_hard_surface[0]); i++)
		{
			if (strcmp(folded_name, fp_hard_surface[i]) == 0)
				return TRUE;
		}
	}
	else if (fp_normal_profiles_enabled() || scenery_launcher_r5_enabled())
	{
		if (fp_normal_profiles_enabled() &&
			(strcmp(folded_name, "weapons/shotgun/fp/fp") == 0 ||
			 strcmp(folded_name, "weapons/pistol/fp/fp") == 0))
		{
			return TRUE;
		}
		if (scenery_launcher_r5_enabled() && scenery_launcher_is_fp_model(folded_name))
			return TRUE;
	}
	return FALSE;
}

static boolean mtess_match_scenery_rock(char const *raw_name, char const *folded_name, int *out_variant)
{
	if (strncmp(folded_name, "scenery/rocks/", 14) == 0 ||
		strstr(folded_name, "/scenery/rocks/") != NULL)
	{
		if (out_variant)
			*out_variant = scenery_rock_detect_profile(raw_name);
		return TRUE;
	}
	return FALSE;
}

static boolean mtess_match_scenery_flora(char const *raw_name, char const *folded_name, int *out_variant)
{
	int species = scenery_flora_classify_model(raw_name);

	(void)folded_name;
	if (species >= 0)
	{
		if (out_variant)
			*out_variant = species;
		return TRUE;
	}
	return FALSE;
}

static boolean mtess_match_scenery_covenant(char const *raw_name, char const *folded_name, int *out_variant)
{
	int prop = scenery_covenant_classify_model(raw_name);

	(void)folded_name;
	if (prop >= 0)
	{
		if (out_variant)
			*out_variant = prop;
		return TRUE;
	}
	return FALSE;
}

static boolean mtess_match_pelican(char const *raw_name, char const *folded_name, int *out_variant)
{
	(void)raw_name;
	(void)out_variant;
	return scenery_pelican_is_model(folded_name) ? TRUE : FALSE;
}

static boolean mtess_match_jackal(char const *raw_name, char const *folded_name, int *out_variant)
{
	(void)raw_name;
	(void)out_variant;
	return scenery_jackal_is_model(folded_name) ? TRUE : FALSE;
}

static boolean mtess_match_ghost(char const *raw_name, char const *folded_name, int *out_variant)
{
	(void)raw_name;
	(void)out_variant;
	return scenery_ghost_is_model(folded_name) ? TRUE : FALSE;
}

static boolean mtess_match_pickups(char const *raw_name, char const *folded_name, int *out_variant)
{
	(void)raw_name;
	(void)out_variant;
	return scenery_pickups_is_model(folded_name) ? TRUE : FALSE;
}

static boolean mtess_match_banshee(char const *raw_name, char const *folded_name, int *out_variant)
{
	(void)raw_name;
	(void)out_variant;
	return scenery_banshee_is_model(folded_name) ? TRUE : FALSE;
}

static boolean mtess_match_wraith(char const *raw_name, char const *folded_name, int *out_variant)
{
	(void)raw_name;
	(void)out_variant;
	return scenery_wraith_is_model(folded_name) ? TRUE : FALSE;
}

static boolean mtess_match_shade(char const *raw_name, char const *folded_name, int *out_variant)
{
	(void)raw_name;
	(void)out_variant;
	return scenery_shade_is_model(folded_name) ? TRUE : FALSE;
}

static boolean mtess_match_frag_grenade(char const *raw_name, char const *folded_name, int *out_variant)
{
	(void)raw_name;
	(void)out_variant;
	return (strcmp(folded_name, "weapons/frag grenade/frag grenade") == 0 ||
		strcmp(folded_name, "weapons/frag grenade/fp/fp") == 0) ? TRUE : FALSE;
}

static boolean mtess_match_vehicle(char const *raw_name, char const *folded_name, int *out_variant)
{
	static char const *const vehicle_prefixes[] =
	{
		"vehicles/ghost/",
		"vehicles/banshee/",
		"vehicles/wraith/",
		"vehicles/c_dropship/",
		"vehicles/pelican/",
		"vehicles/warthog/",
		"vehicles/rwarthog/",
		"vehicles/scorpion/",
	};
	boolean matched = FALSE;
	size_t i;

	if (strstr(folded_name, "/effects/") != NULL || strstr(folded_name, "/projectiles/") != NULL)
		return FALSE;
	for (i = 0; i < sizeof(vehicle_prefixes) / sizeof(vehicle_prefixes[0]); i++)
	{
		size_t plen = strlen(vehicle_prefixes[i]);

		if (strncmp(folded_name, vehicle_prefixes[i], plen) == 0)
		{
			matched = TRUE;
			break;
		}
	}
	if (!matched && strncmp(folded_name, "vehicles/", 9) == 0 && strstr(folded_name, "rwarthog") != NULL)
		matched = TRUE;
	if (!matched)
		return FALSE;
	if (out_variant)
	{
		int flags = 0;

		if (scenery_warthog_r8_geo_enabled() && scenery_warthog_is_model(raw_name))
			flags |= 1;
		if (scenery_scorpion_r4_enabled() && scenery_scorpion_is_model(raw_name))
			flags |= 2;
		*out_variant = flags;
	}
	return TRUE;
}

static int mtess_shader_fp_hard_surface(
	struct mtess_model_ctx const *ctx,
	char const *shader_name,
	boolean is_transparent,
	boolean is_decal,
	boolean *out_skip)
{
	char folded_s[256];
	int role = _mtess_normal_profile_none;

	(void)is_transparent;
	(void)is_decal;
	(void)out_skip;
	if (!shader_name)
		return role;
	fold_tag_name(shader_name, folded_s, sizeof(folded_s));
	if (strstr(folded_s, "rubber") != NULL)
		role |= MTESS_FPHS_ORGANIC_BIT;
	if (fp_normal_profiles_enabled())
	{
		if (strcmp(ctx->folded_name, "weapons/shotgun/fp/fp") == 0 &&
			strstr(folded_s, "shotgun gun") != NULL)
		{
			role = (role & MTESS_FPHS_ORGANIC_BIT) | _mtess_normal_profile_shotgun_fp;
		}
		else if (strcmp(ctx->folded_name, "weapons/pistol/fp/fp") == 0 &&
			(strstr(folded_s, "silver") != NULL || strstr(folded_s, "black") != NULL))
		{
			role = (role & MTESS_FPHS_ORGANIC_BIT) | _mtess_normal_profile_pistol_fp;
		}
	}
	if (scenery_launcher_r5_enabled() && scenery_launcher_is_fp_model(ctx->folded_name))
	{
		int lpart = scenery_launcher_classify_shader(shader_name);

		if (lpart == SCENERY_LAUNCHER_PART_BODY)
			role = (role & MTESS_FPHS_ORGANIC_BIT) | _mtess_normal_profile_launcher_body;
		else if (lpart == SCENERY_LAUNCHER_PART_TUBES)
			role = (role & MTESS_FPHS_ORGANIC_BIT) | _mtess_normal_profile_launcher_tubes;
	}
	return role;
}

static int mtess_shader_scenery_flora(
	struct mtess_model_ctx const *ctx,
	char const *shader_name,
	boolean is_transparent,
	boolean is_decal,
	boolean *out_skip)
{
	int role = scenery_flora_classify_part(ctx->model_variant, shader_name);

	(void)is_transparent;
	(void)is_decal;
	if (role == SCENERY_FLORA_PART_NONE)
		*out_skip = TRUE;
	return role;
}

static int mtess_shader_scenery_covenant(
	struct mtess_model_ctx const *ctx,
	char const *shader_name,
	boolean is_transparent,
	boolean is_decal,
	boolean *out_skip)
{
	int role = scenery_covenant_classify_part(ctx->model_variant, shader_name);

	(void)is_transparent;
	(void)is_decal;
	if (role == SCENERY_COVENANT_PART_NONE)
		*out_skip = TRUE;
	return role;
}

static int mtess_shader_pelican(
	struct mtess_model_ctx const *ctx,
	char const *shader_name,
	boolean is_transparent,
	boolean is_decal,
	boolean *out_skip)
{
	int prole = scenery_pelican_classify_shader(shader_name);

	(void)ctx;
	(void)is_transparent;
	(void)is_decal;
	if (prole != SCENERY_PELICAN_PART_HULL &&
		prole != SCENERY_PELICAN_PART_BAY &&
		prole != SCENERY_PELICAN_PART_BAY_SEAT_NET)
	{
		*out_skip = TRUE;
	}
	return prole;
}

static int mtess_shader_jackal(
	struct mtess_model_ctx const *ctx,
	char const *shader_name,
	boolean is_transparent,
	boolean is_decal,
	boolean *out_skip)
{
	int jrole = scenery_jackal_classify_shader(shader_name);

	(void)ctx;
	if ((is_transparent || is_decal) && jrole != SCENERY_JACKAL_PART_SHIELD)
		*out_skip = TRUE;
	if (jrole != SCENERY_JACKAL_PART_HEAD &&
		jrole != SCENERY_JACKAL_PART_EYES &&
		jrole != SCENERY_JACKAL_PART_ARMS &&
		jrole != SCENERY_JACKAL_PART_SHIELD)
	{
		*out_skip = TRUE;
	}
	return jrole;
}

static int mtess_shader_ghost(
	struct mtess_model_ctx const *ctx,
	char const *shader_name,
	boolean is_transparent,
	boolean is_decal,
	boolean *out_skip)
{
	int grole = scenery_ghost_classify_shader(shader_name);

	(void)ctx;
	(void)is_transparent;
	(void)is_decal;
	if (grole == SCENERY_GHOST_PART_NONE)
		*out_skip = TRUE;
	return grole;
}

static int mtess_shader_pickups(
	struct mtess_model_ctx const *ctx,
	char const *shader_name,
	boolean is_transparent,
	boolean is_decal,
	boolean *out_skip)
{
	int prole = scenery_pickups_part_kind(ctx->folded_name, shader_name);

	(void)is_transparent;
	(void)is_decal;
	if (prole == SCENERY_PICKUP_PART_NONE)
		*out_skip = TRUE;
	return prole;
}

static int mtess_shader_banshee(
	struct mtess_model_ctx const *ctx,
	char const *shader_name,
	boolean is_transparent,
	boolean is_decal,
	boolean *out_skip)
{
	int brole = scenery_banshee_classify_shader(shader_name);

	(void)ctx;
	(void)is_transparent;
	(void)is_decal;
	if (brole == SCENERY_BANSHEE_PART_NONE)
		*out_skip = TRUE;
	return brole;
}

static int mtess_shader_wraith(
	struct mtess_model_ctx const *ctx,
	char const *shader_name,
	boolean is_transparent,
	boolean is_decal,
	boolean *out_skip)
{
	int wrole = scenery_wraith_classify_shader(shader_name);

	(void)ctx;
	(void)is_transparent;
	(void)is_decal;
	if (wrole == SCENERY_WRAITH_PART_NONE)
		*out_skip = TRUE;
	return wrole;
}

static int mtess_shader_shade(
	struct mtess_model_ctx const *ctx,
	char const *shader_name,
	boolean is_transparent,
	boolean is_decal,
	boolean *out_skip)
{
	int srole = scenery_shade_classify_shader(shader_name);

	(void)ctx;
	(void)is_transparent;
	(void)is_decal;
	if (srole == SCENERY_SHADE_PART_NONE || srole == SCENERY_SHADE_PART_BEAM)
		*out_skip = TRUE;
	return srole;
}

static int mtess_shader_frag_grenade(
	struct mtess_model_ctx const *ctx,
	char const *shader_name,
	boolean is_transparent,
	boolean is_decal,
	boolean *out_skip)
{
	char folded_s[256];

	(void)ctx;
	(void)is_transparent;
	(void)is_decal;
	fold_tag_name(shader_name, folded_s, sizeof(folded_s));
	if (strcmp(folded_s, "weapons/frag grenade/shaders/frag metal") == 0)
		return _mtess_frag_role_body;
	if (strcmp(folded_s, "weapons/frag grenade/shaders/frag plastic") == 0)
		return _mtess_frag_role_upper;
	if (strcmp(folded_s, "weapons/frag grenade/shaders/frag decal") == 0)
		return _mtess_frag_role_decal;
	*out_skip = TRUE;
	return _mtess_frag_role_none;
}

static int mtess_shader_vehicle(
	struct mtess_model_ctx const *ctx,
	char const *shader_name,
	boolean is_transparent,
	boolean is_decal,
	boolean *out_skip)
{
	(void)is_transparent;
	(void)is_decal;
	(void)out_skip;
	if (!shader_name)
		return MTESS_VEH_ROLE_NONE;
	if ((ctx->model_variant & 2) &&
		scenery_scorpion_classify_shader(shader_name) == SCENERY_SCORPION_PART_HULL_REFLECTIVE)
	{
		return MTESS_VEH_ROLE_SCORPION_HULL_REFLECTIVE;
	}
	if ((ctx->model_variant & 1) && scenery_warthog_is_hull_shader(shader_name))
		return MTESS_VEH_ROLE_WARTHOG_HULL;
	return MTESS_VEH_ROLE_NONE;
}

static boolean shader_name_should_skip(char const *name)
{
	static char const *const skip_words[] =
	{
		"decal",
		"glass",
		"window",
		"windshield",
		"glow",
		"light",
		"lens",
		"flare",
		"screen",
		"display",
		"counter",
		"numbers",
		"reticle",
		"meter",
		"tread",
		"tire",
		"wheel",
	};
	char folded[256];
	size_t i;

	if (!name || !name[0])
		return FALSE;

	fold_tag_name(name, folded, sizeof(folded));
	for (i = 0; i < sizeof(skip_words) / sizeof(skip_words[0]); i++)
	{
		if (strstr(folded, skip_words[i]) != NULL)
			return TRUE;
	}
	return FALSE;
}

static boolean part_already_backed_up(struct mtess_model_geometry_part const *part)
{
	long i;

	for (i = 0; i < g_backup_count; i++)
	{
		if (g_backups[i].part == part)
			return TRUE;
	}
	return FALSE;
}

/* ---------- Dominant bone & 6-influence rigged skinning interpolation */

static short vertex_dominant_node(struct model_vertex_uncompressed const *v)
{
	if (v->node_weights[1] > v->node_weights[0] + 1e-5f)
		return v->nodes[1];
	if (v->node_weights[0] > v->node_weights[1] + 1e-5f)
		return v->nodes[0];
	return (v->nodes[0] <= v->nodes[1]) ? v->nodes[0] : v->nodes[1];
}

static void blend_skinning_weights(
	struct model_vertex_uncompressed const *va,
	struct model_vertex_uncompressed const *vb,
	struct model_vertex_uncompressed const *vc,
	real u,
	real v,
	real w,
	short out_nodes[2],
	real out_weights[2])
{
	short cand_n[6];
	real cand_w[6];
	short uniq_n[6];
	real uniq_w[6];
	int uniq_count = 0;
	int i, j;
	int best0 = -1, best1 = -1;

	cand_n[0] = va->nodes[0]; cand_w[0] = u * va->node_weights[0];
	cand_n[1] = va->nodes[1]; cand_w[1] = u * va->node_weights[1];
	cand_n[2] = vb->nodes[0]; cand_w[2] = v * vb->node_weights[0];
	cand_n[3] = vb->nodes[1]; cand_w[3] = v * vb->node_weights[1];
	cand_n[4] = vc->nodes[0]; cand_w[4] = w * vc->node_weights[0];
	cand_n[5] = vc->nodes[1]; cand_w[5] = w * vc->node_weights[1];

	for (i = 0; i < 6; i++)
	{
		boolean merged = FALSE;

		if (cand_w[i] <= 1e-7f)
			continue;
		for (j = 0; j < uniq_count; j++)
		{
			if (uniq_n[j] == cand_n[i])
			{
				uniq_w[j] += cand_w[i];
				merged = TRUE;
				break;
			}
		}
		if (!merged)
		{
			uniq_n[uniq_count] = cand_n[i];
			uniq_w[uniq_count] = cand_w[i];
			uniq_count++;
		}
	}

	if (uniq_count <= 0)
	{
		short fallback = vertex_dominant_node(va);

		out_nodes[0] = fallback;
		out_nodes[1] = fallback;
		out_weights[0] = 1.0f;
		out_weights[1] = 0.0f;
		return;
	}

	/* Pick top 2 bones with deterministic tie-breaking by node index */
	for (i = 0; i < uniq_count; i++)
	{
		if (best0 < 0 || uniq_w[i] > uniq_w[best0] ||
			(uniq_w[i] == uniq_w[best0] && uniq_n[i] < uniq_n[best0]))
		{
			best1 = best0;
			best0 = i;
		}
		else if (best1 < 0 || uniq_w[i] > uniq_w[best1] ||
			(uniq_w[i] == uniq_w[best1] && uniq_n[i] < uniq_n[best1]))
		{
			best1 = i;
		}
	}

	if (best1 < 0 || uniq_w[best1] <= 1e-6f)
	{
		out_nodes[0] = uniq_n[best0];
		out_nodes[1] = uniq_n[best0];
		out_weights[0] = 1.0f;
		out_weights[1] = 0.0f;
	}
	else
	{
		real sum = uniq_w[best0] + uniq_w[best1];

		out_nodes[0] = uniq_n[best0];
		out_nodes[1] = uniq_n[best1];
		out_weights[0] = clamp01(uniq_w[best0] / sum);
		out_weights[1] = 1.0f - out_weights[0];
	}
}

static void interpolate_vertex_attributes(
	struct model_vertex_uncompressed const *va,
	struct model_vertex_uncompressed const *vb,
	struct model_vertex_uncompressed const *vc,
	real u,
	real v,
	real w,
	real_point3d const *position,
	struct model_vertex_uncompressed *out)
{
	out->position = *position;

	out->normal.i = va->normal.i * u + vb->normal.i * v + vc->normal.i * w;
	out->normal.j = va->normal.j * u + vb->normal.j * v + vc->normal.j * w;
	out->normal.k = va->normal.k * u + vb->normal.k * v + vc->normal.k * w;
	vec3_ensure_unit(&out->normal, va->normal.i, va->normal.j, va->normal.k);

	out->binormal.i = va->binormal.i * u + vb->binormal.i * v + vc->binormal.i * w;
	out->binormal.j = va->binormal.j * u + vb->binormal.j * v + vc->binormal.j * w;
	out->binormal.k = va->binormal.k * u + vb->binormal.k * v + vc->binormal.k * w;
	vec3_ensure_unit(&out->binormal, va->binormal.i, va->binormal.j, va->binormal.k);

	out->tangent.i = va->tangent.i * u + vb->tangent.i * v + vc->tangent.i * w;
	out->tangent.j = va->tangent.j * u + vb->tangent.j * v + vc->tangent.j * w;
	out->tangent.k = va->tangent.k * u + vb->tangent.k * v + vc->tangent.k * w;
	vec3_ensure_unit(&out->tangent, va->tangent.i, va->tangent.j, va->tangent.k);

	out->texcoord.x = va->texcoord.x * u + vb->texcoord.x * v + vc->texcoord.x * w;
	out->texcoord.y = va->texcoord.y * u + vb->texcoord.y * v + vc->texcoord.y * w;

	blend_skinning_weights(va, vb, vc, u, v, w, out->nodes, out->node_weights);
}

/* ---------- Spatial position welding (per dominant bone) */

static unsigned long weld_cell_hash(long ix, long iy, long iz, short node0)
{
	unsigned long h = 2166136261UL;

	h = (h ^ (unsigned long)ix) * 16777619UL;
	h = (h ^ (unsigned long)iy) * 16777619UL;
	h = (h ^ (unsigned long)iz) * 16777619UL;
	h = (h ^ (unsigned long)(unsigned short)node0) * 16777619UL;
	return h;
}

static long build_position_welds(
	struct model_vertex_uncompressed const *verts,
	long vcount,
	real eps,
	real cell_size,
	long *vert_weld,
	real_point3d *weld_pos,
	short *weld_node)
{
	unsigned long hash_size = 64;
	unsigned long mask;
	long *head = NULL;
	long *next = NULL;
	real_vector3d *weld_nrm = NULL;
	long weld_count = 0;
	real inv_cell = 1.0f / cell_size;
	real tol2 = eps * eps;
	long v;

	while (hash_size < (unsigned long)vcount * 2UL)
		hash_size <<= 1;
	mask = hash_size - 1;

	head = (long *)malloc(hash_size * sizeof(long));
	next = (long *)malloc((size_t)vcount * sizeof(long));
	weld_nrm = (real_vector3d *)malloc((size_t)vcount * sizeof(*weld_nrm));
	if (!head || !next || !weld_nrm)
	{
		safe_free(head);
		safe_free(next);
		safe_free(weld_nrm);
		for (v = 0; v < vcount; v++)
		{
			vert_weld[v] = v;
			weld_pos[v] = verts[v].position;
			weld_node[v] = vertex_dominant_node(&verts[v]);
		}
		return vcount;
	}

	for (v = 0; v < (long)hash_size; v++)
		head[v] = NONE;

	for (v = 0; v < vcount; v++)
	{
		real_point3d p = verts[v].position;
		real_vector3d n = verts[v].normal;
		short dom_node = vertex_dominant_node(&verts[v]);
		long ix = (long)floor((double)(p.x * inv_cell));
		long iy = (long)floor((double)(p.y * inv_cell));
		long iz = (long)floor((double)(p.z * inv_cell));
		long found = NONE;
		int dx, dy, dz;

		for (dx = -1; dx <= 1 && found == NONE; dx++)
		{
			for (dy = -1; dy <= 1 && found == NONE; dy++)
			{
				for (dz = -1; dz <= 1 && found == NONE; dz++)
				{
					unsigned long slot = weld_cell_hash(ix + dx, iy + dy, iz + dz, dom_node) & mask;
					long w = head[slot];

					while (w != NONE)
					{
						/* Respect Bungie's hard-edge normal splits: only weld coincident
						vertices whose authored normals agree within the 25-degree crease limit. */
						if (weld_node[w] == dom_node &&
							vec3_dot(&n, &weld_nrm[w]) >= MTESS_CREASE_COS)
						{
							real ex = p.x - weld_pos[w].x;
							real ey = p.y - weld_pos[w].y;
							real ez = p.z - weld_pos[w].z;

							if (ex * ex + ey * ey + ez * ez <= tol2)
							{
								found = w;
								break;
							}
						}
						w = next[w];
					}
				}
			}
		}

		if (found != NONE)
		{
			vert_weld[v] = found;
		}
		else
		{
			unsigned long slot = weld_cell_hash(ix, iy, iz, dom_node) & mask;
			long w = weld_count++;

			weld_pos[w] = p;
			weld_node[w] = dom_node;
			weld_nrm[w] = n;
			next[w] = head[slot];
			head[slot] = w;
			vert_weld[v] = w;
		}
	}

	safe_free(head);
	safe_free(next);
	safe_free(weld_nrm);
	return weld_count;
}

/* Spatial weld strictly by (position, dominant_bone) ignoring normal & UV splits,
so hard-surface faces meeting at sharp 30..120 deg creases share undirected edges. */
static long build_position_bone_welds(
	struct model_vertex_uncompressed const *verts,
	long vcount,
	real eps,
	real cell_size,
	long *vert_weld,
	real_point3d *weld_pos,
	short *weld_node)
{
	unsigned long hash_size = 64;
	unsigned long mask;
	long *head = NULL;
	long *next = NULL;
	long weld_count = 0;
	real inv_cell = 1.0f / cell_size;
	real tol2 = eps * eps;
	long v;

	while (hash_size < (unsigned long)vcount * 2UL)
		hash_size <<= 1;
	mask = hash_size - 1;

	head = (long *)malloc(hash_size * sizeof(long));
	next = (long *)malloc((size_t)vcount * sizeof(long));
	if (!head || !next)
	{
		safe_free(head);
		safe_free(next);
		for (v = 0; v < vcount; v++)
		{
			vert_weld[v] = v;
			weld_pos[v] = verts[v].position;
			weld_node[v] = vertex_dominant_node(&verts[v]);
		}
		return vcount;
	}

	for (v = 0; v < (long)hash_size; v++)
		head[v] = NONE;

	for (v = 0; v < vcount; v++)
	{
		real_point3d p = verts[v].position;
		short dom_node = vertex_dominant_node(&verts[v]);
		long ix = (long)floor((double)(p.x * inv_cell));
		long iy = (long)floor((double)(p.y * inv_cell));
		long iz = (long)floor((double)(p.z * inv_cell));
		long found = NONE;
		int dx, dy, dz;

		for (dx = -1; dx <= 1 && found == NONE; dx++)
		{
			for (dy = -1; dy <= 1 && found == NONE; dy++)
			{
				for (dz = -1; dz <= 1 && found == NONE; dz++)
				{
					unsigned long slot = weld_cell_hash(ix + dx, iy + dy, iz + dz, dom_node) & mask;
					long w = head[slot];

					while (w != NONE)
					{
						if (weld_node[w] == dom_node)
						{
							real ex = p.x - weld_pos[w].x;
							real ey = p.y - weld_pos[w].y;
							real ez = p.z - weld_pos[w].z;

							if (ex * ex + ey * ey + ez * ez <= tol2)
							{
								found = w;
								break;
							}
						}
						w = next[w];
					}
				}
			}
		}

		if (found != NONE)
		{
			vert_weld[v] = found;
		}
		else
		{
			unsigned long slot = weld_cell_hash(ix, iy, iz, dom_node) & mask;
			long w = weld_count++;

			weld_pos[w] = p;
			weld_node[w] = dom_node;
			next[w] = head[slot];
			head[slot] = w;
			vert_weld[v] = w;
		}
	}

	safe_free(head);
	safe_free(next);
	return weld_count;
}

/* ---------- Canonical triangle dominant bone set & welded edge hash table */

static void compute_tri_bone_set(short n0, short n1, short n2, struct mtess_tri_bones *out)
{
	short tmp;

	if (n0 > n1) { tmp = n0; n0 = n1; n1 = tmp; }
	if (n1 > n2) { tmp = n1; n1 = n2; n2 = tmp; }
	if (n0 > n1) { tmp = n0; n0 = n1; n1 = tmp; }

	out->nodes[0] = n0;
	out->nodes[1] = -1;
	out->nodes[2] = -1;
	if (n1 != n0)
	{
		out->nodes[1] = n1;
		if (n2 != n1)
			out->nodes[2] = n2;
	}
	else if (n2 != n0)
	{
		out->nodes[1] = n2;
	}
}

static boolean tri_bone_sets_differ(struct mtess_tri_bones const *a, struct mtess_tri_bones const *b)
{
	return (a->nodes[0] != b->nodes[0] ||
		a->nodes[1] != b->nodes[1] ||
		a->nodes[2] != b->nodes[2]);
}

static unsigned long weld_edge_hash(long w_lo, long w_hi)
{
	return ((unsigned long)w_lo * 73856093UL) ^ ((unsigned long)w_hi * 19349663UL);
}

static void weld_edge_add_tri(
	struct mtess_weld_edge *table,
	unsigned long mask,
	long wa,
	long wb,
	long tri_index)
{
	long lo, hi;
	unsigned long slot;

	if (wa == wb)
		return;
	lo = (wa < wb) ? wa : wb;
	hi = (wa < wb) ? wb : wa;
	slot = weld_edge_hash(lo, hi) & mask;

	for (;;)
	{
		if (table[slot].adj_count == 0)
		{
			table[slot].w_lo = lo;
			table[slot].w_hi = hi;
			table[slot].adj_count = 1;
			table[slot].tri0 = tri_index;
			table[slot].tri1 = NONE;
			table[slot].is_crease = TRUE;
			return;
		}
		if (table[slot].w_lo == lo && table[slot].w_hi == hi)
		{
			if (table[slot].adj_count == 1)
				table[slot].tri1 = tri_index;
			table[slot].adj_count++;
			return;
		}
		slot = (slot + 1) & mask;
	}
}

static struct mtess_weld_edge const *weld_edge_find(
	struct mtess_weld_edge const *table,
	unsigned long mask,
	long wa,
	long wb)
{
	long lo, hi;
	unsigned long slot;

	if (wa == wb)
		return NULL;
	lo = (wa < wb) ? wa : wb;
	hi = (wa < wb) ? wb : wa;
	slot = weld_edge_hash(lo, hi) & mask;

	for (;;)
	{
		if (table[slot].adj_count == 0)
			return NULL;
		if (table[slot].w_lo == lo && table[slot].w_hi == hi)
			return &table[slot];
		slot = (slot + 1) & mask;
	}
}

/* Compute smooth-fan normal at welded vertex w relative to smooth edge reference normal */
static boolean compute_smooth_fan_normal(
	long w,
	long tri0,
	long tri1,
	real_vector3d const *n_ref,
	long const *weld_tri_off,
	long const *weld_tri_idx,
	real_vector3d const *face_area_n,
	real_vector3d const *face_unit_n,
	real_vector3d *out_n)
{
	real_vector3d acc;
	long start = weld_tri_off[w];
	long end = weld_tri_off[w + 1];
	long k;

	acc.i = 0.0f;
	acc.j = 0.0f;
	acc.k = 0.0f;

	for (k = start; k < end; k++)
	{
		long ti = weld_tri_idx[k];

		if (ti == tri0 || ti == tri1 ||
			vec3_dot(&face_unit_n[ti], n_ref) >= MTESS_CREASE_COS)
		{
			acc.i += face_area_n[ti].i;
			acc.j += face_area_n[ti].j;
			acc.k += face_area_n[ti].k;
		}
	}

	if (vec3_normalize(&acc) <= 1e-6f)
	{
		*out_n = *n_ref;
		return (vec3_normalize(out_n) > 1e-6f);
	}
	*out_n = acc;
	return TRUE;
}

/* Evaluate cubic Bezier edge in canonical (w_lo -> w_hi) direction at s / step_k */
static void eval_cubic_edge_canonical(
	real_point3d const *p_lo,
	real_point3d const *b_lo,
	real_point3d const *b_hi,
	real_point3d const *p_hi,
	long s_canon,
	long step_k,
	real_point3d *out)
{
	real t = (real)s_canon / (real)step_k;
	real a = 1.0f - t;
	real a2 = a * a;
	real t2 = t * t;
	real c0 = a2 * a;
	real c1 = 3.0f * a2 * t;
	real c2 = 3.0f * a * t2;
	real c3 = t2 * t;

	out->x = c0 * p_lo->x + c1 * b_lo->x + c2 * b_hi->x + c3 * p_hi->x;
	out->y = c0 * p_lo->y + c1 * b_lo->y + c2 * b_hi->y + c3 * p_hi->y;
	out->z = c0 * p_lo->z + c1 * b_lo->z + c2 * b_hi->z + c3 * p_hi->z;
}

/* ---------- Watertight Crease-Preserving PN-Triangle Subdivision */

static long vert_edge_get_or_create(
	struct mtess_vert_edge *table,
	unsigned long table_mask,
	unsigned short u,
	unsigned short v,
	long step_k,
	long const *orig_vert_weld,
	real_point3d const *orig_weld_pos,
	struct mtess_weld_edge const *weld_edges,
	unsigned long weld_edge_mask,
	struct model_vertex_uncompressed *verts,
	long *vcount,
	long vcap)
{
	unsigned short lo = (u < v) ? u : v;
	unsigned short hi = (u < v) ? v : u;
	unsigned long hash = ((unsigned long)lo * 73856093UL) ^ ((unsigned long)hi * 19349663UL);
	unsigned long slot = hash & table_mask;
	long w_a, w_b, s, first;
	struct mtess_weld_edge const *we;

	for (;;)
	{
		if (table[slot].first_vert == NONE)
			break;
		if (table[slot].u_lo == lo && table[slot].u_hi == hi)
			return table[slot].first_vert;
		slot = (slot + 1) & table_mask;
	}

	if (*vcount + (step_k - 1) > vcap)
		return NONE;

	w_a = orig_vert_weld[lo];
	w_b = orig_vert_weld[hi];
	we = weld_edge_find(weld_edges, weld_edge_mask, w_a, w_b);

	first = *vcount;
	for (s = 1; s < step_k; s++)
	{
		real t = (real)s / (real)step_k;
		real w_lo_wt = 1.0f - t;
		real w_hi_wt = t;
		real_point3d pos;

		if (w_a == w_b)
		{
			pos = orig_weld_pos[w_a];
		}
		else if (we)
		{
			/* Evaluate strictly in canonical (w_lo -> w_hi) order so UV-seam
			duplicates produce bit-identical positions (0 cracks). */
			long s_canon = (w_a < w_b) ? s : (step_k - s);

			eval_cubic_edge_canonical(
				&orig_weld_pos[we->w_lo],
				&we->b_lo,
				&we->b_hi,
				&orig_weld_pos[we->w_hi],
				s_canon,
				step_k,
				&pos);
		}
		else
		{
			pos.x = orig_weld_pos[w_a].x * w_lo_wt + orig_weld_pos[w_b].x * w_hi_wt;
			pos.y = orig_weld_pos[w_a].y * w_lo_wt + orig_weld_pos[w_b].y * w_hi_wt;
			pos.z = orig_weld_pos[w_a].z * w_lo_wt + orig_weld_pos[w_b].z * w_hi_wt;
		}

		interpolate_vertex_attributes(
			&verts[lo], &verts[hi], &verts[lo],
			w_lo_wt, w_hi_wt, 0.0f,
			&pos,
			&verts[*vcount]);
		(*vcount)++;
	}

	table[slot].u_lo = lo;
	table[slot].u_hi = hi;
	table[slot].first_vert = first;
	return first;
}

static void fetch_tri_edge_ctrl(
	long wa,
	long wb,
	real_point3d const *weld_pos,
	struct mtess_weld_edge const *weld_edges,
	unsigned long weld_edge_mask,
	real_point3d *b_a_to_b,
	real_point3d *b_b_to_a,
	boolean *is_crease)
{
	struct mtess_weld_edge const *we = weld_edge_find(weld_edges, weld_edge_mask, wa, wb);

	if (we)
	{
		if (wa < wb)
		{
			*b_a_to_b = we->b_lo;
			*b_b_to_a = we->b_hi;
		}
		else
		{
			*b_a_to_b = we->b_hi;
			*b_b_to_a = we->b_lo;
		}
		*is_crease = we->is_crease;
	}
	else
	{
		real_point3d pa = weld_pos[wa];
		real_point3d pb = weld_pos[wb];

		b_a_to_b->x = (2.0f * pa.x + pb.x) * (1.0f / 3.0f);
		b_a_to_b->y = (2.0f * pa.y + pb.y) * (1.0f / 3.0f);
		b_a_to_b->z = (2.0f * pa.z + pb.z) * (1.0f / 3.0f);
		b_b_to_a->x = (pa.x + 2.0f * pb.x) * (1.0f / 3.0f);
		b_b_to_a->y = (pa.y + 2.0f * pb.y) * (1.0f / 3.0f);
		b_b_to_a->z = (pa.z + 2.0f * pb.z) * (1.0f / 3.0f);
		*is_crease = TRUE;
	}
}

static boolean subdivide_pn_mesh(
	struct model_vertex_uncompressed const *in_verts,
	long in_vcount,
	unsigned short const *in_tris,
	long in_tcount,
	long step_k,
	long const *orig_vert_weld,
	real_point3d const *orig_weld_pos,
	struct mtess_weld_edge const *weld_edges,
	unsigned long weld_edge_mask,
	struct model_vertex_uncompressed **out_verts,
	long *out_vcount,
	unsigned short **out_tris,
	long *out_tcount)
{
	unsigned long table_size = 64;
	struct mtess_vert_edge *edge_table = NULL;
	struct model_vertex_uncompressed *verts = NULL;
	unsigned short *tris = NULL;
	long vcap, tcap, vcount, tcount;
	long t, i, j;

	vcap = in_vcount + in_tcount * (3 * (step_k - 1) + ((step_k - 1) * (step_k - 2)) / 2) + 16;
	if (vcap > MTESS_MAX_SUBDIV_VERTS)
		vcap = MTESS_MAX_SUBDIV_VERTS;
	tcap = in_tcount * step_k * step_k;
	if (tcap <= 0 || tcap > MTESS_MAX_SUBDIV_TRIS)
		return FALSE;

	while (table_size < (unsigned long)in_tcount * 8UL)
		table_size <<= 1;

	edge_table = (struct mtess_vert_edge *)malloc(table_size * sizeof(*edge_table));
	verts = (struct model_vertex_uncompressed *)malloc((size_t)vcap * sizeof(*verts));
	tris = (unsigned short *)malloc((size_t)(tcap * 3) * sizeof(unsigned short));
	if (!edge_table || !verts || !tris)
	{
		safe_free(edge_table);
		safe_free(verts);
		safe_free(tris);
		return FALSE;
	}

	for (i = 0; i < (long)table_size; i++)
		edge_table[i].first_vert = NONE;

	/* Copy original vertices and snap corners to canonical welded positions */
	memcpy(verts, in_verts, (size_t)in_vcount * sizeof(*verts));
	for (i = 0; i < in_vcount; i++)
		verts[i].position = orig_weld_pos[orig_vert_weld[i]];

	vcount = in_vcount;
	tcount = 0;

	for (t = 0; t < in_tcount; t++)
	{
		unsigned short va = in_tris[t * 3 + 0];
		unsigned short vb = in_tris[t * 3 + 1];
		unsigned short vc = in_tris[t * 3 + 2];
		long wa = orig_vert_weld[va];
		long wb = orig_vert_weld[vb];
		long wc = orig_vert_weld[vc];
		long e_ab, e_bc, e_ca;
		long grid[4][4];
		real_point3d b300, b030, b003;
		real_point3d b210, b120, b021, b012, b102, b201, b111;
		boolean c_ab, c_bc, c_ca;

		e_ab = vert_edge_get_or_create(edge_table, table_size - 1, va, vb, step_k,
			orig_vert_weld, orig_weld_pos, weld_edges, weld_edge_mask, verts, &vcount, vcap);
		e_bc = vert_edge_get_or_create(edge_table, table_size - 1, vb, vc, step_k,
			orig_vert_weld, orig_weld_pos, weld_edges, weld_edge_mask, verts, &vcount, vcap);
		e_ca = vert_edge_get_or_create(edge_table, table_size - 1, vc, va, step_k,
			orig_vert_weld, orig_weld_pos, weld_edges, weld_edge_mask, verts, &vcount, vcap);
		if (e_ab == NONE || e_bc == NONE || e_ca == NONE)
		{
			safe_free(edge_table);
			safe_free(verts);
			safe_free(tris);
			return FALSE;
		}

		/* Prepare cubic Bezier triangle control points when interior vertices exist (K >= 3) */
		b300 = orig_weld_pos[wa];
		b030 = orig_weld_pos[wb];
		b003 = orig_weld_pos[wc];
		if (step_k >= 3)
		{
			real_point3d v_avg, e_avg;

			fetch_tri_edge_ctrl(wa, wb, orig_weld_pos, weld_edges, weld_edge_mask, &b210, &b120, &c_ab);
			fetch_tri_edge_ctrl(wb, wc, orig_weld_pos, weld_edges, weld_edge_mask, &b021, &b012, &c_bc);
			fetch_tri_edge_ctrl(wc, wa, orig_weld_pos, weld_edges, weld_edge_mask, &b102, &b201, &c_ca);

			v_avg.x = (b300.x + b030.x + b003.x) * (1.0f / 3.0f);
			v_avg.y = (b300.y + b030.y + b003.y) * (1.0f / 3.0f);
			v_avg.z = (b300.z + b030.z + b003.z) * (1.0f / 3.0f);

			if (c_ab && c_bc && c_ca)
			{
				b111 = v_avg;
			}
			else
			{
				e_avg.x = (b210.x + b120.x + b021.x + b012.x + b102.x + b201.x) * (1.0f / 6.0f);
				e_avg.y = (b210.y + b120.y + b021.y + b012.y + b102.y + b201.y) * (1.0f / 6.0f);
				e_avg.z = (b210.z + b120.z + b021.z + b012.z + b102.z + b201.z) * (1.0f / 6.0f);

				b111.x = e_avg.x + (e_avg.x - v_avg.x) * MTESS_PN_CENTER_FACTOR;
				b111.y = e_avg.y + (e_avg.y - v_avg.y) * MTESS_PN_CENTER_FACTOR;
				b111.z = e_avg.z + (e_avg.z - v_avg.z) * MTESS_PN_CENTER_FACTOR;
			}
		}

		/* Populate barycentric grid[i][j] for 0 <= i, 0 <= j, i + j <= step_k */
		for (i = 0; i <= step_k; i++)
		{
			for (j = 0; j <= step_k - i; j++)
			{
				long k = step_k - i - j;

				if (i == 0 && j == 0)
					grid[i][j] = (long)va;
				else if (i == step_k && j == 0)
					grid[i][j] = (long)vb;
				else if (i == 0 && j == step_k)
					grid[i][j] = (long)vc;
				else if (j == 0)
					grid[i][j] = (va < vb) ? (e_ab + (i - 1)) : (e_ab + (step_k - 1 - i));
				else if (k == 0)
					grid[i][j] = (vb < vc) ? (e_bc + (j - 1)) : (e_bc + (step_k - 1 - j));
				else if (i == 0)
					grid[i][j] = (vc < va) ? (e_ca + (k - 1)) : (e_ca + (step_k - 1 - k));
				else
				{
					real u, v_b, w_b;
					real u2, v2, w2, u3, v3, w3;
					real_point3d pos;

					if (vcount >= vcap)
					{
						safe_free(edge_table);
						safe_free(verts);
						safe_free(tris);
						return FALSE;
					}
					u = (real)k / (real)step_k;
					v_b = (real)i / (real)step_k;
					w_b = (real)j / (real)step_k;
					u2 = u * u;
					v2 = v_b * v_b;
					w2 = w_b * w_b;
					u3 = u2 * u;
					v3 = v2 * v_b;
					w3 = w2 * w_b;

					pos.x = u3 * b300.x + v3 * b030.x + w3 * b003.x
						+ 3.0f * u2 * v_b * b210.x + 3.0f * u * v2 * b120.x
						+ 3.0f * v2 * w_b * b021.x + 3.0f * v_b * w2 * b012.x
						+ 3.0f * w2 * u * b102.x + 3.0f * w_b * u2 * b201.x
						+ 6.0f * u * v_b * w_b * b111.x;
					pos.y = u3 * b300.y + v3 * b030.y + w3 * b003.y
						+ 3.0f * u2 * v_b * b210.y + 3.0f * u * v2 * b120.y
						+ 3.0f * v2 * w_b * b021.y + 3.0f * v_b * w2 * b012.y
						+ 3.0f * w2 * u * b102.y + 3.0f * w_b * u2 * b201.y
						+ 6.0f * u * v_b * w_b * b111.y;
					pos.z = u3 * b300.z + v3 * b030.z + w3 * b003.z
						+ 3.0f * u2 * v_b * b210.z + 3.0f * u * v2 * b120.z
						+ 3.0f * v2 * w_b * b021.z + 3.0f * v_b * w2 * b012.z
						+ 3.0f * w2 * u * b102.z + 3.0f * w_b * u2 * b201.z
						+ 6.0f * u * v_b * w_b * b111.z;

					interpolate_vertex_attributes(
						&verts[va], &verts[vb], &verts[vc],
						u, v_b, w_b,
						&pos,
						&verts[vcount]);
					grid[i][j] = vcount++;
				}
			}
		}

		/* Emit K*K sub-triangles with exact original winding */
		for (i = 0; i < step_k; i++)
		{
			for (j = 0; j < step_k - i; j++)
			{
				tris[tcount * 3 + 0] = (unsigned short)grid[i][j];
				tris[tcount * 3 + 1] = (unsigned short)grid[i + 1][j];
				tris[tcount * 3 + 2] = (unsigned short)grid[i][j + 1];
				tcount++;
				if (i + j + 1 < step_k)
				{
					tris[tcount * 3 + 0] = (unsigned short)grid[i + 1][j];
					tris[tcount * 3 + 1] = (unsigned short)grid[i + 1][j + 1];
					tris[tcount * 3 + 2] = (unsigned short)grid[i][j + 1];
					tcount++;
				}
			}
		}
	}

	safe_free(edge_table);
	*out_verts = verts;
	*out_vcount = vcount;
	*out_tris = tris;
	*out_tcount = tcount;
	return TRUE;
}

/* ---------- Crease-Aware Normal (25-deg) & Gram-Schmidt TBN Recomputation */

static void recompute_normals_and_tangents(
	struct model_vertex_uncompressed *verts,
	long vcount,
	unsigned short const *tris,
	long tcount,
	long const *vert_weld,
	long weld_count,
	real winding_sign)
{
	real_vector3d *face_area_n = NULL;
	real_vector3d *face_unit_n = NULL;
	long *vert_tri_off = NULL;
	long *vert_tri_idx = NULL;
	long *weld_tri_off = NULL;
	long *weld_tri_idx = NULL;
	long *cursor = NULL;
	long t, v, w, k;

	face_area_n = (real_vector3d *)malloc((size_t)tcount * sizeof(*face_area_n));
	face_unit_n = (real_vector3d *)malloc((size_t)tcount * sizeof(*face_unit_n));
	vert_tri_off = (long *)malloc((size_t)(vcount + 1) * sizeof(long));
	vert_tri_idx = (long *)malloc((size_t)(tcount * 3) * sizeof(long));
	weld_tri_off = (long *)malloc((size_t)(weld_count + 1) * sizeof(long));
	weld_tri_idx = (long *)malloc((size_t)(tcount * 3) * sizeof(long));
	cursor = (long *)malloc((size_t)(MAX(vcount, weld_count)) * sizeof(long));
	if (!face_area_n || !face_unit_n || !vert_tri_off || !vert_tri_idx ||
		!weld_tri_off || !weld_tri_idx || !cursor)
	{
		safe_free(face_area_n);
		safe_free(face_unit_n);
		safe_free(vert_tri_off);
		safe_free(vert_tri_idx);
		safe_free(weld_tri_off);
		safe_free(weld_tri_idx);
		safe_free(cursor);
		return;
	}

	memset(vert_tri_off, 0, (size_t)(vcount + 1) * sizeof(long));
	memset(weld_tri_off, 0, (size_t)(weld_count + 1) * sizeof(long));

	for (t = 0; t < tcount; t++)
	{
		unsigned short ia = tris[t * 3 + 0];
		unsigned short ib = tris[t * 3 + 1];
		unsigned short ic = tris[t * 3 + 2];
		real_vector3d e1, e2, fn, un;

		e1.i = verts[ib].position.x - verts[ia].position.x;
		e1.j = verts[ib].position.y - verts[ia].position.y;
		e1.k = verts[ib].position.z - verts[ia].position.z;
		e2.i = verts[ic].position.x - verts[ia].position.x;
		e2.j = verts[ic].position.y - verts[ia].position.y;
		e2.k = verts[ic].position.z - verts[ia].position.z;
		vec3_cross(&e1, &e2, &fn);
		fn.i *= winding_sign;
		fn.j *= winding_sign;
		fn.k *= winding_sign;
		face_area_n[t] = fn;

		un = fn;
		if (vec3_normalize(&un) <= 1e-8f)
		{
			un.i = 0.0f;
			un.j = 0.0f;
			un.k = 0.0f;
		}
		face_unit_n[t] = un;

		vert_tri_off[ia + 1]++;
		vert_tri_off[ib + 1]++;
		vert_tri_off[ic + 1]++;
		weld_tri_off[vert_weld[ia] + 1]++;
		weld_tri_off[vert_weld[ib] + 1]++;
		weld_tri_off[vert_weld[ic] + 1]++;
	}

	for (v = 0; v < vcount; v++)
		vert_tri_off[v + 1] += vert_tri_off[v];
	for (w = 0; w < weld_count; w++)
		weld_tri_off[w + 1] += weld_tri_off[w];

	memcpy(cursor, vert_tri_off, (size_t)vcount * sizeof(long));
	for (t = 0; t < tcount; t++)
	{
		unsigned short ia = tris[t * 3 + 0];
		unsigned short ib = tris[t * 3 + 1];
		unsigned short ic = tris[t * 3 + 2];

		vert_tri_idx[cursor[ia]++] = t;
		vert_tri_idx[cursor[ib]++] = t;
		vert_tri_idx[cursor[ic]++] = t;
	}

	memcpy(cursor, weld_tri_off, (size_t)weld_count * sizeof(long));
	for (t = 0; t < tcount; t++)
	{
		long wa = vert_weld[tris[t * 3 + 0]];
		long wb = vert_weld[tris[t * 3 + 1]];
		long wc = vert_weld[tris[t * 3 + 2]];

		weld_tri_idx[cursor[wa]++] = t;
		weld_tri_idx[cursor[wb]++] = t;
		weld_tri_idx[cursor[wc]++] = t;
	}

	for (v = 0; v < vcount; v++)
	{
		real_vector3d old_n = verts[v].normal;
		real_vector3d old_t = verts[v].tangent;
		real_vector3d old_b = verts[v].binormal;
		real_vector3d ref_n, acc, new_n, new_t, new_b, cross_nt;
		real hand, dt;
		long start, end;

		ref_n.i = 0.0f;
		ref_n.j = 0.0f;
		ref_n.k = 0.0f;
		start = vert_tri_off[v];
		end = vert_tri_off[v + 1];
		for (k = start; k < end; k++)
		{
			long ti = vert_tri_idx[k];

			ref_n.i += face_area_n[ti].i;
			ref_n.j += face_area_n[ti].j;
			ref_n.k += face_area_n[ti].k;
		}
		if (vec3_normalize(&ref_n) <= 1e-6f)
		{
			ref_n = old_n;
			vec3_ensure_unit(&ref_n, 0.0f, 0.0f, 1.0f);
		}

		acc.i = 0.0f;
		acc.j = 0.0f;
		acc.k = 0.0f;
		w = vert_weld[v];
		start = weld_tri_off[w];
		end = weld_tri_off[w + 1];
		for (k = start; k < end; k++)
		{
			long ti = weld_tri_idx[k];

			if (vec3_dot(&face_unit_n[ti], &ref_n) >= MTESS_CREASE_COS)
			{
				acc.i += face_area_n[ti].i;
				acc.j += face_area_n[ti].j;
				acc.k += face_area_n[ti].k;
			}
		}

		new_n = acc;
		if (vec3_normalize(&new_n) <= 1e-6f)
			new_n = ref_n;

		/* Preserve original tangent-space handedness */
		vec3_cross(&old_n, &old_t, &cross_nt);
		hand = (vec3_dot(&cross_nt, &old_b) < 0.0f) ? -1.0f : 1.0f;

		/* Gram-Schmidt orthogonalize tangent against new_n */
		dt = vec3_dot(&old_t, &new_n);
		new_t.i = old_t.i - new_n.i * dt;
		new_t.j = old_t.j - new_n.j * dt;
		new_t.k = old_t.k - new_n.k * dt;
		if (vec3_normalize(&new_t) <= 1e-5f)
		{
			real_vector3d basis;

			if ((real)fabs((double)new_n.k) < 0.9f)
			{
				basis.i = 0.0f;
				basis.j = 0.0f;
				basis.k = 1.0f;
			}
			else
			{
				basis.i = 1.0f;
				basis.j = 0.0f;
				basis.k = 0.0f;
			}
			vec3_cross(&basis, &new_n, &new_t);
			vec3_ensure_unit(&new_t, 1.0f, 0.0f, 0.0f);
		}

		vec3_cross(&new_n, &new_t, &new_b);
		new_b.i *= hand;
		new_b.j *= hand;
		new_b.k *= hand;
		vec3_ensure_unit(&new_b, 0.0f, 1.0f, 0.0f);

		verts[v].normal = new_n;
		verts[v].tangent = new_t;
		verts[v].binormal = new_b;
	}

	safe_free(face_area_n);
	safe_free(face_unit_n);
	safe_free(vert_tri_off);
	safe_free(vert_tri_idx);
	safe_free(weld_tri_off);
	safe_free(weld_tri_idx);
	safe_free(cursor);
}

/* ---------- Per-part PN-triangle tessellation */

static boolean process_model_part(
	struct mtess_model_geometry_part *part,
	boolean warthog_r8_hull,
	long lod_slot,
	long *out_old_tris,
	long *out_new_tris)
{
	struct model_vertex_uncompressed *orig_verts = NULL;
	unsigned short *orig_tris = NULL;
	long *orig_vert_weld = NULL;
	real_point3d *orig_weld_pos = NULL;
	short *orig_weld_node = NULL;
	real_vector3d *face_area_n = NULL;
	real_vector3d *face_unit_n = NULL;
	struct mtess_tri_bones *tri_bones = NULL;
	long *weld_tri_off = NULL;
	long *weld_tri_idx = NULL;
	long *cursor = NULL;
	struct mtess_weld_edge *weld_edges = NULL;
	struct model_vertex_uncompressed *sub_verts = NULL;
	unsigned short *sub_tris = NULL;
	long *sub_vert_weld = NULL;
	real_point3d *sub_weld_pos = NULL;
	short *sub_weld_node = NULL;
	short orig_vtype;
	long orig_vcount, orig_tcount = 0, index_count;
	long orig_weld_count = 0;
	long sub_vcount = 0, sub_tcount = 0, sub_weld_count = 0;
	long step_k, i, t, w;
	unsigned long edge_table_size = 64, edge_table_mask, slot;
	long smooth_edge_count = 0, curved_edge_count = 0;
	byte *locked_vb = NULL;
	byte *locked_ib = NULL;
	real winding_accum = 0.0f;
	real winding_sign = 1.0f;
	void *vb_mem = NULL;
	void *ib_mem = NULL;
	boolean vb_contiguous = FALSE;
	boolean ib_contiguous = FALSE;
	unsigned long vb_bytes = 0, ib_bytes = 0;
	struct vertex_buffer new_vb;
	struct triangle_buffer new_ib;
	char geo_name[64];
	boolean ok = FALSE;

	memset(&new_vb, 0, sizeof(new_vb));
	memset(&new_ib, 0, sizeof(new_ib));

	if (g_backup_count >= MTESS_MAX_BACKUPS)
		return FALSE;

	orig_vtype = part->vertex_buffer.type;
	if (orig_vtype != _rasterizer_vertex_type_model_compressed &&
		orig_vtype != _rasterizer_vertex_type_model_uncompressed)
	{
		return FALSE;
	}

	orig_vcount = part->vertex_buffer.count;
	if (orig_vcount < 3 || orig_vcount >= UNSIGNED_SHORT_MAX)
		return FALSE;

	if (part->triangle_buffer.type == _triangle_buffer_type_precompiled_strip)
		index_count = part->triangle_buffer.count + 2;
	else if (part->triangle_buffer.type == _triangle_buffer_type_triangles)
		index_count = part->triangle_buffer.count * 3;
	else
		return FALSE;

	if (index_count < 3 || index_count > 262144)
		return FALSE;

	/* 1. Lock original buffers, unpack vertices (compressed or uncompressed) & decode triangles */
	IDirect3DVertexBuffer8_Lock((IDirect3DVertexBuffer8 *)part->vertex_buffer.hardware_format,
		0, 0, &locked_vb, D3DLOCK_READONLY);
	IDirect3DIndexBuffer8_Lock((IDirect3DIndexBuffer8 *)part->triangle_buffer.hardware_format,
		0, 0, &locked_ib, D3DLOCK_READONLY);
	if (!locked_vb || !locked_ib)
	{
		if (locked_vb)
			IDirect3DVertexBuffer8_Unlock((IDirect3DVertexBuffer8 *)part->vertex_buffer.hardware_format);
		if (locked_ib)
			IDirect3DIndexBuffer8_Unlock((IDirect3DIndexBuffer8 *)part->triangle_buffer.hardware_format);
		return FALSE;
	}

	orig_verts = (struct model_vertex_uncompressed *)malloc((size_t)orig_vcount * sizeof(*orig_verts));
	orig_tris = (unsigned short *)malloc((size_t)index_count * 3 * sizeof(unsigned short));
	if (!orig_verts || !orig_tris)
	{
		IDirect3DVertexBuffer8_Unlock((IDirect3DVertexBuffer8 *)part->vertex_buffer.hardware_format);
		IDirect3DIndexBuffer8_Unlock((IDirect3DIndexBuffer8 *)part->triangle_buffer.hardware_format);
		goto cleanup;
	}

	if (orig_vtype == _rasterizer_vertex_type_model_compressed)
	{
		struct model_vertex_compressed const *src = (struct model_vertex_compressed const *)locked_vb;

		for (i = 0; i < orig_vcount; i++)
		{
			struct model_vertex_uncompressed *dst = &orig_verts[i];

			dst->position = src[i].position;
			if (!is_finite_real(dst->position.x) || !is_finite_real(dst->position.y) || !is_finite_real(dst->position.z))
			{
				dst->position.x = 0.0f;
				dst->position.y = 0.0f;
				dst->position.z = 0.0f;
			}
			dst->normal = uncompress_int32_to_real_vector3d(src[i].normal);
			dst->binormal = uncompress_int32_to_real_vector3d(src[i].binormal);
			dst->tangent = uncompress_int32_to_real_vector3d(src[i].tangent);
			vec3_ensure_unit(&dst->normal, 0.0f, 0.0f, 1.0f);
			vec3_ensure_unit(&dst->tangent, 1.0f, 0.0f, 0.0f);
			vec3_ensure_unit(&dst->binormal, 0.0f, 1.0f, 0.0f);

			dst->texcoord.x = ((real)src[i].texcoord.x * 2.0f + 1.0f) * (1.0f / 65535.0f);
			dst->texcoord.y = ((real)src[i].texcoord.y * 2.0f + 1.0f) * (1.0f / 65535.0f);
			dst->nodes[0] = (short)(src[i].nodes[0] / 3);
			dst->nodes[1] = (short)(src[i].nodes[1] / 3);
			dst->node_weights[0] = clamp01((real)src[i].node_weight * (1.0f / 32767.0f));
			dst->node_weights[1] = 1.0f - dst->node_weights[0];
		}
	}
	else
	{
		struct model_vertex_uncompressed const *src = (struct model_vertex_uncompressed const *)locked_vb;

		for (i = 0; i < orig_vcount; i++)
		{
			struct model_vertex_uncompressed *dst = &orig_verts[i];
			real w0, w1, wsum;

			*dst = src[i];
			if (!is_finite_real(dst->position.x) || !is_finite_real(dst->position.y) || !is_finite_real(dst->position.z))
			{
				dst->position.x = 0.0f;
				dst->position.y = 0.0f;
				dst->position.z = 0.0f;
			}
			vec3_ensure_unit(&dst->normal, 0.0f, 0.0f, 1.0f);
			vec3_ensure_unit(&dst->tangent, 1.0f, 0.0f, 0.0f);
			vec3_ensure_unit(&dst->binormal, 0.0f, 1.0f, 0.0f);
			if (!is_finite_real(dst->texcoord.x))
				dst->texcoord.x = 0.0f;
			if (!is_finite_real(dst->texcoord.y))
				dst->texcoord.y = 0.0f;
			w0 = is_finite_real(dst->node_weights[0]) ? clamp01(dst->node_weights[0]) : 1.0f;
			w1 = is_finite_real(dst->node_weights[1]) ? clamp01(dst->node_weights[1]) : (1.0f - w0);
			wsum = w0 + w1;
			if (wsum > 1e-6f)
			{
				dst->node_weights[0] = w0 / wsum;
				dst->node_weights[1] = w1 / wsum;
			}
			else
			{
				dst->node_weights[0] = 1.0f;
				dst->node_weights[1] = 0.0f;
			}
		}
	}

	{
		unsigned short const *indices = (unsigned short const *)locked_ib;
		long step = (part->triangle_buffer.type == _triangle_buffer_type_precompiled_strip) ? 1 : 3;

		for (i = 0; i + 2 < index_count; i += step)
		{
			unsigned short a = indices[i];
			unsigned short b = indices[i + 1];
			unsigned short c = indices[i + 2];

			if (a == b || b == c || a == c ||
				a >= (unsigned short)orig_vcount ||
				b >= (unsigned short)orig_vcount ||
				c >= (unsigned short)orig_vcount)
			{
				continue;
			}
			if (part->triangle_buffer.type == _triangle_buffer_type_precompiled_strip && (i & 1))
			{
				unsigned short swap = b;

				b = c;
				c = swap;
			}
			orig_tris[orig_tcount * 3 + 0] = a;
			orig_tris[orig_tcount * 3 + 1] = b;
			orig_tris[orig_tcount * 3 + 2] = c;
			orig_tcount++;
		}
	}

	IDirect3DVertexBuffer8_Unlock((IDirect3DVertexBuffer8 *)part->vertex_buffer.hardware_format);
	IDirect3DIndexBuffer8_Unlock((IDirect3DIndexBuffer8 *)part->triangle_buffer.hardware_format);

	if (orig_tcount <= 0 || orig_tcount > MTESS_MAX_ORIG_TRIS)
		goto cleanup;

	/* 2. Choose adaptive K (3 for <= 650 tris, 2 for <= 4000 tris), enforcing budgets */
	step_k = (orig_tcount <= MTESS_K3_MAX_TRIS) ? 3 : 2;
	while (step_k >= 2)
	{
		long est_tris = orig_tcount * step_k * step_k;
		long est_verts = orig_vcount + orig_tcount * (3 * (step_k - 1) + ((step_k - 1) * (step_k - 2)) / 2);

		if (est_tris <= MTESS_MAX_SUBDIV_TRIS && est_verts <= MTESS_MAX_SUBDIV_VERTS)
			break;
		step_k--;
	}
	if (step_k < 2)
		goto cleanup;

	/* 3. Self-calibrate triangle winding sign against original vertex normals */
	for (t = 0; t < orig_tcount; t++)
	{
		unsigned short ia = orig_tris[t * 3 + 0];
		unsigned short ib = orig_tris[t * 3 + 1];
		unsigned short ic = orig_tris[t * 3 + 2];
		real_vector3d e1, e2, fn, avg_n;

		e1.i = orig_verts[ib].position.x - orig_verts[ia].position.x;
		e1.j = orig_verts[ib].position.y - orig_verts[ia].position.y;
		e1.k = orig_verts[ib].position.z - orig_verts[ia].position.z;
		e2.i = orig_verts[ic].position.x - orig_verts[ia].position.x;
		e2.j = orig_verts[ic].position.y - orig_verts[ia].position.y;
		e2.k = orig_verts[ic].position.z - orig_verts[ia].position.z;
		vec3_cross(&e1, &e2, &fn);
		avg_n.i = orig_verts[ia].normal.i + orig_verts[ib].normal.i + orig_verts[ic].normal.i;
		avg_n.j = orig_verts[ia].normal.j + orig_verts[ib].normal.j + orig_verts[ic].normal.j;
		avg_n.k = orig_verts[ia].normal.k + orig_verts[ib].normal.k + orig_verts[ic].normal.k;
		winding_accum += vec3_dot(&fn, &avg_n);
	}
	winding_sign = (winding_accum < 0.0f) ? -1.0f : 1.0f;

	/* 4. Spatial position welding (eps = 1e-4) per dominant bone */
	orig_vert_weld = (long *)malloc((size_t)orig_vcount * sizeof(long));
	orig_weld_pos = (real_point3d *)malloc((size_t)orig_vcount * sizeof(*orig_weld_pos));
	orig_weld_node = (short *)malloc((size_t)orig_vcount * sizeof(short));
	if (!orig_vert_weld || !orig_weld_pos || !orig_weld_node)
		goto cleanup;

	orig_weld_count = build_position_welds(orig_verts, orig_vcount,
		MTESS_WELD_EPS, MTESS_WELD_CELL,
		orig_vert_weld, orig_weld_pos, orig_weld_node);
	if (orig_weld_count <= 0)
		goto cleanup;

	/* 5. Compute calibrated face normals, welded CSR adjacency, and undirected welded edges */
	while (edge_table_size < (unsigned long)orig_tcount * 8UL)
		edge_table_size <<= 1;
	edge_table_mask = edge_table_size - 1;

	face_area_n = (real_vector3d *)malloc((size_t)orig_tcount * sizeof(*face_area_n));
	face_unit_n = (real_vector3d *)malloc((size_t)orig_tcount * sizeof(*face_unit_n));
	tri_bones = (struct mtess_tri_bones *)malloc((size_t)orig_tcount * sizeof(*tri_bones));
	weld_tri_off = (long *)malloc((size_t)(orig_weld_count + 1) * sizeof(long));
	weld_tri_idx = (long *)malloc((size_t)(orig_tcount * 3) * sizeof(long));
	cursor = (long *)malloc((size_t)orig_weld_count * sizeof(long));
	weld_edges = (struct mtess_weld_edge *)malloc(edge_table_size * sizeof(*weld_edges));
	if (!face_area_n || !face_unit_n || !tri_bones || !weld_tri_off ||
		!weld_tri_idx || !cursor || !weld_edges)
	{
		goto cleanup;
	}

	memset(weld_tri_off, 0, (size_t)(orig_weld_count + 1) * sizeof(long));
	memset(weld_edges, 0, edge_table_size * sizeof(*weld_edges));

	for (t = 0; t < orig_tcount; t++)
	{
		long wa = orig_vert_weld[orig_tris[t * 3 + 0]];
		long wb = orig_vert_weld[orig_tris[t * 3 + 1]];
		long wc = orig_vert_weld[orig_tris[t * 3 + 2]];
		real_vector3d e1, e2, fn, un;

		compute_tri_bone_set(orig_weld_node[wa], orig_weld_node[wb], orig_weld_node[wc], &tri_bones[t]);

		if (wa == wb || wb == wc || wa == wc)
		{
			face_area_n[t].i = 0.0f; face_area_n[t].j = 0.0f; face_area_n[t].k = 0.0f;
			face_unit_n[t].i = 0.0f; face_unit_n[t].j = 0.0f; face_unit_n[t].k = 0.0f;
			continue;
		}

		e1.i = orig_weld_pos[wb].x - orig_weld_pos[wa].x;
		e1.j = orig_weld_pos[wb].y - orig_weld_pos[wa].y;
		e1.k = orig_weld_pos[wb].z - orig_weld_pos[wa].z;
		e2.i = orig_weld_pos[wc].x - orig_weld_pos[wa].x;
		e2.j = orig_weld_pos[wc].y - orig_weld_pos[wa].y;
		e2.k = orig_weld_pos[wc].z - orig_weld_pos[wa].z;
		vec3_cross(&e1, &e2, &fn);
		fn.i *= winding_sign;
		fn.j *= winding_sign;
		fn.k *= winding_sign;
		face_area_n[t] = fn;

		un = fn;
		if (vec3_normalize(&un) <= 1e-8f)
		{
			un.i = 0.0f; un.j = 0.0f; un.k = 0.0f;
		}
		face_unit_n[t] = un;

		weld_tri_off[wa + 1]++;
		weld_tri_off[wb + 1]++;
		weld_tri_off[wc + 1]++;

		weld_edge_add_tri(weld_edges, edge_table_mask, wa, wb, t);
		weld_edge_add_tri(weld_edges, edge_table_mask, wb, wc, t);
		weld_edge_add_tri(weld_edges, edge_table_mask, wc, wa, t);
	}

	for (w = 0; w < orig_weld_count; w++)
		weld_tri_off[w + 1] += weld_tri_off[w];

	memcpy(cursor, weld_tri_off, (size_t)orig_weld_count * sizeof(long));
	for (t = 0; t < orig_tcount; t++)
	{
		long wa = orig_vert_weld[orig_tris[t * 3 + 0]];
		long wb = orig_vert_weld[orig_tris[t * 3 + 1]];
		long wc = orig_vert_weld[orig_tris[t * 3 + 2]];

		if (wa == wb || wb == wc || wa == wc)
			continue;
		weld_tri_idx[cursor[wa]++] = t;
		weld_tri_idx[cursor[wb]++] = t;
		weld_tri_idx[cursor[wc]++] = t;
	}

	/* 6. Classify every welded edge (25-deg crease / boundary / bone boundary)
	and precompute canonical cubic Bezier control points (b_lo, b_hi) */
	for (slot = 0; slot < edge_table_size; slot++)
	{
		struct mtess_weld_edge *e = &weld_edges[slot];
		real_point3d p0, p1;
		real_vector3d d, n_ref, n_lo, n_hi;
		real dot_fn, edge_len, proj_lo, proj_hi, max_proj;

		if (e->adj_count == 0)
			continue;

		p0 = orig_weld_pos[e->w_lo];
		p1 = orig_weld_pos[e->w_hi];

		/* Default linear control points */
		e->b_lo.x = (2.0f * p0.x + p1.x) * (1.0f / 3.0f);
		e->b_lo.y = (2.0f * p0.y + p1.y) * (1.0f / 3.0f);
		e->b_lo.z = (2.0f * p0.z + p1.z) * (1.0f / 3.0f);
		e->b_hi.x = (p0.x + 2.0f * p1.x) * (1.0f / 3.0f);
		e->b_hi.y = (p0.y + 2.0f * p1.y) * (1.0f / 3.0f);
		e->b_hi.z = (p0.z + 2.0f * p1.z) * (1.0f / 3.0f);
		e->is_crease = TRUE;

		if (e->adj_count != 2 || e->tri0 == NONE || e->tri1 == NONE)
			continue;

		dot_fn = vec3_dot(&face_unit_n[e->tri0], &face_unit_n[e->tri1]);
		if (dot_fn < MTESS_CREASE_COS)
			continue;

		if (tri_bone_sets_differ(&tri_bones[e->tri0], &tri_bones[e->tri1]))
			continue;

		e->is_crease = FALSE;
		smooth_edge_count++;

		/* Symmetric smooth-sheet reference normal for this edge */
		n_ref.i = face_area_n[e->tri0].i + face_area_n[e->tri1].i;
		n_ref.j = face_area_n[e->tri0].j + face_area_n[e->tri1].j;
		n_ref.k = face_area_n[e->tri0].k + face_area_n[e->tri1].k;
		if (vec3_normalize(&n_ref) <= 1e-6f)
			continue;

		if (!compute_smooth_fan_normal(e->w_lo, e->tri0, e->tri1, &n_ref,
				weld_tri_off, weld_tri_idx, face_area_n, face_unit_n, &n_lo) ||
			!compute_smooth_fan_normal(e->w_hi, e->tri0, e->tri1, &n_ref,
				weld_tri_off, weld_tri_idx, face_area_n, face_unit_n, &n_hi))
		{
			continue;
		}

		d.i = p1.x - p0.x;
		d.j = p1.y - p0.y;
		d.k = p1.z - p0.z;
		edge_len = (real)sqrt((double)(d.i * d.i + d.j * d.j + d.k * d.k));
		if (edge_len <= 1e-6f)
			continue;

		/* Damped Vlachos PN-triangle control points with safety clamp */
		proj_lo = vec3_dot(&d, &n_lo);
		proj_hi = -(d.i * n_hi.i + d.j * n_hi.j + d.k * n_hi.k);
		max_proj = 0.5f * edge_len;
		proj_lo = PIN(proj_lo, -max_proj, max_proj) * MTESS_PN_EDGE_DAMP;
		proj_hi = PIN(proj_hi, -max_proj, max_proj) * MTESS_PN_EDGE_DAMP;

		e->b_lo.x = (2.0f * p0.x + p1.x - proj_lo * n_lo.i) * (1.0f / 3.0f);
		e->b_lo.y = (2.0f * p0.y + p1.y - proj_lo * n_lo.j) * (1.0f / 3.0f);
		e->b_lo.z = (2.0f * p0.z + p1.z - proj_lo * n_lo.k) * (1.0f / 3.0f);
		e->b_hi.x = (2.0f * p1.x + p0.x - proj_hi * n_hi.i) * (1.0f / 3.0f);
		e->b_hi.y = (2.0f * p1.y + p0.y - proj_hi * n_hi.j) * (1.0f / 3.0f);
		e->b_hi.z = (2.0f * p1.z + p0.z - proj_hi * n_hi.k) * (1.0f / 3.0f);

		if (dot_fn < 0.9995f ||
			(real)fabs((double)proj_lo) > 1e-4f * edge_len ||
			(real)fabs((double)proj_hi) > 1e-4f * edge_len)
		{
			curved_edge_count++;
		}
	}

	/* Skip pure-flat / pure hard-edged parts (zero wasted triangles) */
	if (smooth_edge_count <= 0 || curved_edge_count <= 0)
		goto cleanup;

	/* 7. Watertight PN-triangle subdivision */
	if (!subdivide_pn_mesh(orig_verts, orig_vcount, orig_tris, orig_tcount, step_k,
		orig_vert_weld, orig_weld_pos, weld_edges, edge_table_mask,
		&sub_verts, &sub_vcount, &sub_tris, &sub_tcount))
	{
		goto cleanup;
	}
	if (sub_vcount <= 0 || sub_vcount >= UNSIGNED_SHORT_MAX || sub_tcount <= 0)
		goto cleanup;

	/* 8. Weld subdivided mesh positions & recompute crease-aware (25-deg) normals + TBN */
	sub_vert_weld = (long *)malloc((size_t)sub_vcount * sizeof(long));
	sub_weld_pos = (real_point3d *)malloc((size_t)sub_vcount * sizeof(*sub_weld_pos));
	sub_weld_node = (short *)malloc((size_t)sub_vcount * sizeof(short));
	if (!sub_vert_weld || !sub_weld_pos || !sub_weld_node)
		goto cleanup;

	sub_weld_count = build_position_welds(sub_verts, sub_vcount,
		MTESS_WELD_EPS, MTESS_WELD_CELL,
		sub_vert_weld, sub_weld_pos, sub_weld_node);
	if (sub_weld_count <= 0)
		goto cleanup;

	recompute_normals_and_tangents(sub_verts, sub_vcount, sub_tris, sub_tcount,
		sub_vert_weld, sub_weld_count, winding_sign);

	if (warthog_r8_hull)
		(void)scenery_warthog_refine_hull(&sub_verts, &sub_vcount, &sub_tris, &sub_tcount, lod_slot);

	/* 9. Repack vertices in original format & allocate persistent geometry buffers */
	if (orig_vtype == _rasterizer_vertex_type_model_compressed)
		vb_bytes = (unsigned long)sub_vcount * (unsigned long)sizeof(struct model_vertex_compressed);
	else
		vb_bytes = (unsigned long)sub_vcount * (unsigned long)sizeof(struct model_vertex_uncompressed);
	ib_bytes = (unsigned long)sub_tcount * 3UL * (unsigned long)sizeof(unsigned short);

	vb_mem = geometry_mem_alloc(vb_bytes, &vb_contiguous);
	ib_mem = geometry_mem_alloc(ib_bytes, &ib_contiguous);
	if (!vb_mem || !ib_mem)
		goto cleanup;

	if (orig_vtype == _rasterizer_vertex_type_model_compressed)
	{
		rasterizer_geometry_compress_vertices(
			_rasterizer_vertex_type_model_uncompressed,
			sub_vcount,
			vb_mem,
			(long)vb_bytes,
			sub_verts,
			sub_vcount * (long)sizeof(struct model_vertex_uncompressed));
	}
	else
	{
		memcpy(vb_mem, sub_verts, (size_t)vb_bytes);
	}
	memcpy(ib_mem, sub_tris, (size_t)ib_bytes);

	snprintf(geo_name, sizeof(geo_name), "model_tessellate vb %ld", g_backup_count);
	d3d8_geometry_named(vb_mem, vb_bytes, geo_name);
	snprintf(geo_name, sizeof(geo_name), "model_tessellate ib %ld", g_backup_count);
	d3d8_geometry_named(ib_mem, ib_bytes, geo_name);

	if (!rasterizer_vertex_buffer_new(&new_vb, orig_vtype, sub_vcount, vb_mem, (long)vb_bytes) ||
		!rasterizer_triangle_buffer_new(&new_ib, _triangle_buffer_type_triangles, sub_tcount, ib_mem))
	{
		if (new_ib.hardware_format)
			rasterizer_triangle_buffer_delete(&new_ib);
		if (new_vb.hardware_format)
			rasterizer_vertex_buffer_delete(&new_vb);
		goto cleanup;
	}

	/* Record backup and swap part buffers */
	{
		struct mtess_backup *b = &g_backups[g_backup_count++];

		b->part = part;
		b->orig_vertex_buffer = part->vertex_buffer;
		b->orig_triangle_buffer = part->triangle_buffer;
		b->vb_mem = vb_mem;
		b->vb_contiguous = vb_contiguous;
		b->ib_mem = ib_mem;
		b->ib_contiguous = ib_contiguous;

		part->vertex_buffer = new_vb;
		part->triangle_buffer = new_ib;
	}

	/* Ownership transferred to g_backups */
	vb_mem = NULL;
	ib_mem = NULL;
	*out_old_tris = orig_tcount;
	*out_new_tris = sub_tcount;
	ok = TRUE;

cleanup:
	if (vb_mem)
	{
		d3d8_geometry_unnamed(vb_mem);
		geometry_mem_free(vb_mem, vb_contiguous);
	}
	if (ib_mem)
	{
		d3d8_geometry_unnamed(ib_mem);
		geometry_mem_free(ib_mem, ib_contiguous);
	}
	safe_free(sub_vert_weld);
	safe_free(sub_weld_pos);
	safe_free(sub_weld_node);
	safe_free(sub_verts);
	safe_free(sub_tris);
	safe_free(weld_edges);
	safe_free(cursor);
	safe_free(weld_tri_idx);
	safe_free(weld_tri_off);
	safe_free(tri_bones);
	safe_free(face_unit_n);
	safe_free(face_area_n);
	safe_free(orig_vert_weld);
	safe_free(orig_weld_pos);
	safe_free(orig_weld_node);
	safe_free(orig_verts);
	safe_free(orig_tris);
	return ok;
}

/* ---------- Track 4 Phase 3: Unified Selective Silhouette Beveling ---------- */

struct mtess_bevel_edge
{
	long w_lo;
	long w_hi;
	long adj_count;
	long tri[2];
	long opp_weld[2];
	boolean is_beveled;
	real_vector3d shift;
	real_vector3d middle;
	real band;
};

static unsigned long bevel_edge_hash(long a, long b)
{
	unsigned long h = (unsigned long)a * 2654435761UL ^ (unsigned long)b * 2246822519UL;

	h ^= h >> 16;
	h *= 2246822519UL;
	h ^= h >> 13;
	return h;
}

static void bevel_edge_insert(
	struct mtess_bevel_edge *table,
	unsigned long mask,
	long wa,
	long wb,
	long w_opp,
	long tri_idx)
{
	long lo = (wa < wb) ? wa : wb;
	long hi = (wa < wb) ? wb : wa;
	unsigned long slot = bevel_edge_hash(lo, hi) & mask;

	for (;;)
	{
		struct mtess_bevel_edge *e = &table[slot];

		if (e->adj_count == 0)
		{
			e->w_lo = lo;
			e->w_hi = hi;
			e->adj_count = 1;
			e->tri[0] = tri_idx;
			e->opp_weld[0] = w_opp;
			e->tri[1] = NONE;
			e->opp_weld[1] = NONE;
			return;
		}
		if (e->w_lo == lo && e->w_hi == hi)
		{
			if (e->adj_count == 1)
			{
				e->tri[1] = tri_idx;
				e->opp_weld[1] = w_opp;
			}
			e->adj_count++;
			return;
		}
		slot = (slot + 1UL) & mask;
	}
}

static struct mtess_bevel_edge const *bevel_edge_find(
	struct mtess_bevel_edge const *table,
	unsigned long mask,
	long wa,
	long wb)
{
	long lo = (wa < wb) ? wa : wb;
	long hi = (wa < wb) ? wb : wa;
	unsigned long slot = bevel_edge_hash(lo, hi) & mask;

	for (;;)
	{
		struct mtess_bevel_edge const *e = &table[slot];

		if (e->adj_count == 0)
			return NULL;
		if (e->w_lo == lo && e->w_hi == hi)
			return e;
		slot = (slot + 1UL) & mask;
	}
}

static real point_to_line_altitude(
	real_point3d const *p_opp,
	real_point3d const *p_a,
	real_point3d const *p_b)
{
	real_vector3d ab, ap, cr;
	real ab_len;

	ab.i = p_b->x - p_a->x;
	ab.j = p_b->y - p_a->y;
	ab.k = p_b->z - p_a->z;
	ab_len = vec3_normalize(&ab);
	if (ab_len <= 1e-8f)
		return 0.0f;
	ap.i = p_opp->x - p_a->x;
	ap.j = p_opp->y - p_a->y;
	ap.k = p_opp->z - p_a->z;
	vec3_cross(&ab, &ap, &cr);
	return (real)sqrt((double)(cr.i * cr.i + cr.j * cr.j + cr.k * cr.k));
}

/* Canonical 1D edge parameter in [0, 1] from endpoint a to endpoint b.
Symmetric when both endpoints are beveled; clustered near whichever endpoint is beveled. */
static real bevel_edge_param(long k, long step_k, boolean bev_a, boolean bev_b)
{
	real t;

	if (k <= 0)
		return 0.0f;
	if (k >= step_k)
		return 1.0f;
	t = (real)k / (real)step_k;
	if (bev_a && bev_b)
	{
		if (t <= 0.5f)
			return 0.5f * (real)pow((double)(2.0f * t), 2.1);
		return 1.0f - 0.5f * (real)pow((double)(2.0f * (1.0f - t)), 2.1);
	}
	if (bev_a)
		return (real)pow((double)t, 2.2);
	if (bev_b)
		return 1.0f - (real)pow((double)(1.0f - t), 2.2);
	return t;
}

static void reorthogonalize_tbn(struct model_vertex_uncompressed *v)
{
	real_vector3d n = v->normal;
	real_vector3d t = v->tangent;
	real_vector3d b = v->binormal;
	real_vector3d cross_nt, ortho_t, ortho_b;
	real dot_nt, hand;

	vec3_ensure_unit(&n, 0.0f, 0.0f, 1.0f);
	vec3_cross(&n, &t, &cross_nt);
	hand = (vec3_dot(&cross_nt, &b) < 0.0f) ? -1.0f : 1.0f;

	dot_nt = vec3_dot(&n, &t);
	ortho_t.i = t.i - n.i * dot_nt;
	ortho_t.j = t.j - n.j * dot_nt;
	ortho_t.k = t.k - n.k * dot_nt;
	if (vec3_normalize(&ortho_t) <= 1e-6f)
	{
		real_vector3d ref;

		ref.i = (fabs((double)n.i) < 0.9) ? 1.0f : 0.0f;
		ref.j = (fabs((double)n.i) < 0.9) ? 0.0f : 1.0f;
		ref.k = 0.0f;
		vec3_cross(&n, &ref, &ortho_t);
		vec3_ensure_unit(&ortho_t, 1.0f, 0.0f, 0.0f);
	}

	vec3_cross(&n, &ortho_t, &ortho_b);
	ortho_b.i *= hand;
	ortho_b.j *= hand;
	ortho_b.k *= hand;
	vec3_ensure_unit(&ortho_b, 0.0f, 1.0f, 0.0f);

	v->normal = n;
	v->tangent = ortho_t;
	v->binormal = ortho_b;
}

/* Evaluate one watertight beveled sub-vertex on original triangle (va, vb, vc) at
barycentric weights (w0, w1, w2). Stores un-displaced base_pos into *out_base_pos. */
static void eval_bevel_subvertex(
	struct model_vertex_uncompressed const *va,
	struct model_vertex_uncompressed const *vb,
	struct model_vertex_uncompressed const *vc,
	long const tri_w[3],
	struct mtess_bevel_edge const *const tri_edges[3],
	real const tri_alts[3],
	long const *v_bev_count,
	real_vector3d const *v_corner_shift,
	real_vector3d const *v_corner_mid,
	real const *v_band_min,
	real w0,
	real w1,
	real w2,
	struct model_vertex_uncompressed *out_v,
	real_point3d *out_base_pos)
{
	real weights[3];
	struct model_vertex_uncompressed const *corners[3];
	real_point3d base_p;
	real_vector3d disp, nrm, tan_v, bin_v;
	int corner_idx = -1;
	int zero_idx = -1;
	int zero_count = 0;
	int k;

	weights[0] = w0;
	weights[1] = w1;
	weights[2] = w2;
	corners[0] = va;
	corners[1] = vb;
	corners[2] = vc;

	base_p.x = w0 * va->position.x + w1 * vb->position.x + w2 * vc->position.x;
	base_p.y = w0 * va->position.y + w1 * vb->position.y + w2 * vc->position.y;
	base_p.z = w0 * va->position.z + w1 * vb->position.z + w2 * vc->position.z;
	*out_base_pos = base_p;

	nrm.i = w0 * va->normal.i + w1 * vb->normal.i + w2 * vc->normal.i;
	nrm.j = w0 * va->normal.j + w1 * vb->normal.j + w2 * vc->normal.j;
	nrm.k = w0 * va->normal.k + w1 * vb->normal.k + w2 * vc->normal.k;
	vec3_ensure_unit(&nrm, 0.0f, 0.0f, 1.0f);

	tan_v.i = w0 * va->tangent.i + w1 * vb->tangent.i + w2 * vc->tangent.i;
	tan_v.j = w0 * va->tangent.j + w1 * vb->tangent.j + w2 * vc->tangent.j;
	tan_v.k = w0 * va->tangent.k + w1 * vb->tangent.k + w2 * vc->tangent.k;
	bin_v.i = w0 * va->binormal.i + w1 * vb->binormal.i + w2 * vc->binormal.i;
	bin_v.j = w0 * va->binormal.j + w1 * vb->binormal.j + w2 * vc->binormal.j;
	bin_v.k = w0 * va->binormal.k + w1 * vb->binormal.k + w2 * vc->binormal.k;

	disp.i = 0.0f;
	disp.j = 0.0f;
	disp.k = 0.0f;

	for (k = 0; k < 3; k++)
	{
		if (weights[k] >= 1.0f - 1e-6f)
			corner_idx = k;
		if (weights[k] <= 1e-6f)
		{
			zero_idx = k;
			zero_count++;
		}
	}

	if (corner_idx >= 0)
	{
		/* Case A: Triangle corner (bit-identical across all incident faces) */
		long wc = tri_w[corner_idx];

		if (v_bev_count[wc] > 0)
		{
			disp = v_corner_shift[wc];
			nrm = v_corner_mid[wc];
			vec3_ensure_unit(&nrm, 0.0f, 0.0f, 1.0f);
		}
	}
	else if (zero_count == 1)
	{
		/* Case B: Boundary edge interior opposite zero_idx (strictly symmetric in endpoints) */
		int i0 = (zero_idx + 1) % 3;
		int i1 = (zero_idx + 2) % 3;
		long wa = tri_w[i0];
		long wb = tri_w[i1];
		real t = clamp01(weights[i1]);
		struct mtess_bevel_edge const *e = tri_edges[i0];

		if (e && e->is_beveled)
		{
			real ea = (real)pow((double)(1.0f - t), 3.0);
			real eb = (real)pow((double)t, 3.0);
			real em = 1.0f - ea - eb;

			if (em < 0.0f)
				em = 0.0f;
			disp.i = ea * v_corner_shift[wa].i + eb * v_corner_shift[wb].i + em * e->shift.i;
			disp.j = ea * v_corner_shift[wa].j + eb * v_corner_shift[wb].j + em * e->shift.j;
			disp.k = ea * v_corner_shift[wa].k + eb * v_corner_shift[wb].k + em * e->shift.k;

			nrm.i = ea * v_corner_mid[wa].i + eb * v_corner_mid[wb].i + em * e->middle.i;
			nrm.j = ea * v_corner_mid[wa].j + eb * v_corner_mid[wb].j + em * e->middle.j;
			nrm.k = ea * v_corner_mid[wa].k + eb * v_corner_mid[wb].k + em * e->middle.k;
			vec3_ensure_unit(&nrm, 0.0f, 0.0f, 1.0f);
		}
		else
		{
			/* Un-beveled edge touching 1 or 2 beveled corners: falloff uses ONLY edge_len */
			real dx = corners[i1]->position.x - corners[i0]->position.x;
			real dy = corners[i1]->position.y - corners[i0]->position.y;
			real dz = corners[i1]->position.z - corners[i0]->position.z;
			real elen = (real)sqrt((double)(dx * dx + dy * dy + dz * dz));

			if (v_bev_count[wa] > 0 && v_band_min[wa] > 1e-7f)
			{
				real u = clamp01(1.0f - (t * elen) / v_band_min[wa]);
				real fa = (real)pow((double)u, 1.6);
				real fa2 = fa * fa;

				disp.i += v_corner_shift[wa].i * fa2;
				disp.j += v_corner_shift[wa].j * fa2;
				disp.k += v_corner_shift[wa].k * fa2;
				nrm.i += (v_corner_mid[wa].i - nrm.i) * fa;
				nrm.j += (v_corner_mid[wa].j - nrm.j) * fa;
				nrm.k += (v_corner_mid[wa].k - nrm.k) * fa;
				vec3_ensure_unit(&nrm, 0.0f, 0.0f, 1.0f);
			}
			if (v_bev_count[wb] > 0 && v_band_min[wb] > 1e-7f)
			{
				real u = clamp01(1.0f - ((1.0f - t) * elen) / v_band_min[wb]);
				real fb = (real)pow((double)u, 1.6);
				real fb2 = fb * fb;

				disp.i += v_corner_shift[wb].i * fb2;
				disp.j += v_corner_shift[wb].j * fb2;
				disp.k += v_corner_shift[wb].k * fb2;
				nrm.i += (v_corner_mid[wb].i - nrm.i) * fb;
				nrm.j += (v_corner_mid[wb].j - nrm.j) * fb;
				nrm.k += (v_corner_mid[wb].k - nrm.k) * fb;
				vec3_ensure_unit(&nrm, 0.0f, 0.0f, 1.0f);
			}
		}
	}
	else
	{
		/* Case C: Strictly interior sub-vertex */
		for (k = 0; k < 3; k++)
		{
			struct mtess_bevel_edge const *e = tri_edges[k];
			int opp = (k + 2) % 3;

			if (e && e->is_beveled && e->band > 1e-7f)
			{
				real dist = weights[opp] * tri_alts[k];
				real u = clamp01(1.0f - dist / e->band);
				real fade = (real)pow((double)u, 1.6);
				real fade2 = fade * fade;

				disp.i += e->shift.i * fade2;
				disp.j += e->shift.j * fade2;
				disp.k += e->shift.k * fade2;
				nrm.i += (e->middle.i - nrm.i) * fade;
				nrm.j += (e->middle.j - nrm.j) * fade;
				nrm.k += (e->middle.k - nrm.k) * fade;
				vec3_ensure_unit(&nrm, 0.0f, 0.0f, 1.0f);
			}
		}
	}

	out_v->position.x = base_p.x + disp.i;
	out_v->position.y = base_p.y + disp.j;
	out_v->position.z = base_p.z + disp.k;
	out_v->normal = nrm;
	out_v->tangent = tan_v;
	out_v->binormal = bin_v;
	out_v->texcoord.x = w0 * va->texcoord.x + w1 * vb->texcoord.x + w2 * vc->texcoord.x;
	out_v->texcoord.y = w0 * va->texcoord.y + w1 * vb->texcoord.y + w2 * vc->texcoord.y;
	blend_skinning_weights(va, vb, vc, w0, w1, w2, out_v->nodes, out_v->node_weights);
	reorthogonalize_tbn(out_v);
}

/* ---------- Rest-Space Smooth Normal Profiles (Shotgun FP & Pistol FP) ---------- */

static void reorthogonalize_tbn_with_old_normal(
	struct model_vertex_uncompressed *v,
	real_vector3d const *old_n)
{
	real_vector3d n = v->normal;
	real_vector3d old_t = v->tangent;
	real_vector3d old_b = v->binormal;
	real_vector3d cross_nt, ortho_t, ortho_b;
	real dot_nt, hand;

	vec3_ensure_unit(&n, 0.0f, 0.0f, 1.0f);
	vec3_cross(old_n, &old_t, &cross_nt);
	hand = (vec3_dot(&cross_nt, &old_b) < 0.0f) ? -1.0f : 1.0f;

	dot_nt = vec3_dot(&n, &old_t);
	ortho_t.i = old_t.i - n.i * dot_nt;
	ortho_t.j = old_t.j - n.j * dot_nt;
	ortho_t.k = old_t.k - n.k * dot_nt;
	if (vec3_normalize(&ortho_t) <= 1e-6f)
	{
		real_vector3d ref;

		ref.i = (fabs((double)n.i) < 0.9) ? 1.0f : 0.0f;
		ref.j = (fabs((double)n.i) < 0.9) ? 0.0f : 1.0f;
		ref.k = 0.0f;
		vec3_cross(&n, &ref, &ortho_t);
		vec3_ensure_unit(&ortho_t, 1.0f, 0.0f, 0.0f);
	}

	vec3_cross(&n, &ortho_t, &ortho_b);
	ortho_b.i *= hand;
	ortho_b.j *= hand;
	ortho_b.k *= hand;
	vec3_ensure_unit(&ortho_b, 0.0f, 1.0f, 0.0f);

	v->normal = n;
	v->tangent = ortho_t;
	v->binormal = ortho_b;
}

static double mtess_smooth_ramp(double lo, double hi, double val)
{
	double a = (val - lo) / (hi - lo);

	if (a < 0.0)
		a = 0.0;
	else if (a > 1.0)
		a = 1.0;
	return a * a * (3.0 - 2.0 * a);
}

static double mtess_dsgn(double v)
{
	if (v > 0.0)
		return 1.0;
	if (v < 0.0)
		return -1.0;
	return 0.0;
}

static double mtess_wrap01(double val)
{
	double r = fmod(val, 1.0);

	if (r < 0.0)
		r += 1.0;
	return r;
}

static double pistol_arch_distance(double y, double z)
{
	double ay = fabs(y) / 5.07;
	double az = (z - 23.47) / 4.82;
	double py, pz;

	if (az < 0.0)
		az = 0.0;
	py = (ay > 0.0) ? pow(ay, 2.13) : 0.0;
	pz = (az > 0.0) ? pow(az, 2.13) : 0.0;
	if (py + pz <= 0.0)
		return -5.07;
	return 5.07 * (pow(py + pz, 1.0 / 2.13) - 1.0);
}

static double pistol_arch_shape(double y, double z, double span)
{
	double tilt = z - 26.33;
	double slope = 0.5 * (tilt + sqrt(tilt * tilt + 0.38 * 0.38));

	return -37.23 + 0.296 * slope
		+ 0.127 * (1.0 - mtess_smooth_ramp(-span, span, pistol_arch_distance(y, z)));
}

static long apply_fp_normal_profile(
	struct model_vertex_uncompressed *verts,
	long vcount,
	int normal_profile)
{
	long i;
	long smoothed = 0;

	if (!verts || vcount <= 0 || normal_profile == _mtess_normal_profile_none)
		return 0;

	if (normal_profile == _mtess_normal_profile_shotgun_fp)
	{
		for (i = 0; i < vcount; i++)
		{
			struct model_vertex_uncompressed *v = &verts[i];
			double x = (double)v->position.x * 1000.0;
			double y = (double)v->position.y * 1000.0;
			double z = (double)v->position.z * 1000.0;
			double ramp;
			double h, tilt, angle, ca, sa;
			double gx, gy, gz, glen;
			double nx, ny, nz, weight;
			double bx, by, bz, blen;

			ramp = mtess_smooth_ramp(-92.0, -95.5, x)
				* mtess_smooth_ramp(-193.0, -148.0, x)
				* mtess_smooth_ramp(8.5, 13.5, z);
			if (ramp <= 0.0)
				continue;

			h = mtess_smooth_ramp(-94.5, -99.7, x);
			tilt = 0.34 * sin(h * MTESS_PI) - 0.038 * h;
			angle = (0.092 + 0.035 * h) * y
				+ 0.73 * mtess_dsgn(y) * mtess_smooth_ramp(2.1, 6.5, fabs(y));
			ca = cos(angle);
			sa = sin(angle);
			gx = tilt * ca;
			gy = sa;
			gz = ca;
			glen = sqrt(gx * gx + gy * gy + gz * gz);
			if (glen < 1e-8)
				glen = 1e-8;
			gx /= glen;
			gy /= glen;
			gz /= glen;

			nx = (double)v->normal.i;
			ny = (double)v->normal.j;
			nz = (double)v->normal.k;
			weight = ramp * mtess_smooth_ramp(0.05, 0.46, gx * nx + gy * ny + gz * nz);
			if (weight <= 0.0)
				continue;

			bx = nx + weight * (gx - nx);
			by = ny + weight * (gy - ny);
			bz = nz + weight * (gz - nz);
			blen = sqrt(bx * bx + by * by + bz * bz);
			if (blen <= 1e-8)
				continue;
			bx /= blen;
			by /= blen;
			bz /= blen;

			if (nx * bx + ny * by + nz * bz > 0.35)
			{
				real_vector3d old_n = v->normal;

				v->normal.i = (real)bx;
				v->normal.j = (real)by;
				v->normal.k = (real)bz;
				reorthogonalize_tbn_with_old_normal(v, &old_n);
				smoothed++;
			}
		}
	}
	else if (normal_profile == _mtess_normal_profile_pistol_fp)
	{
		for (i = 0; i < vcount; i++)
		{
			struct model_vertex_uncompressed *v = &verts[i];
			double x = (double)v->position.x * 1000.0;
			double y = (double)v->position.y * 1000.0;
			double z = (double)v->position.z * 1000.0;
			double u = mtess_wrap01((double)v->texcoord.x) * 512.0;
			double tv = mtess_wrap01((double)v->texcoord.y) * 512.0;
			double nx = (double)v->normal.i;
			double ny = (double)v->normal.j;
			double nz = (double)v->normal.k;

			if (u > 427.0 && tv > 322.0 && tv < 482.0 && z > 25.1 && x > 14.0)
			{
				/* Front slide rest-space smooth crown normal (study23/normals.py) */
				double w = fabs(y);
				double bend = (0.105 * w
					+ 0.636 * mtess_smooth_ramp(1.54, 4.29, w)
					+ 0.315 * mtess_smooth_ramp(4.35, 6.9, w)) * mtess_dsgn(y);
				double tilt = -0.49
					+ 0.5 * mtess_smooth_ramp(17.0, 33.0, x)
					+ 0.26 * mtess_smooth_ramp(37.0, 44.0, x);
				double cb = cos(bend);
				double gx = sin(tilt) * cb;
				double gy = sin(bend);
				double gz = cos(tilt) * cb;
				double glen = sqrt(gx * gx + gy * gy + gz * gz);

				if (glen > 1e-8)
				{
					gx /= glen;
					gy /= glen;
					gz /= glen;
					if (gx * nx + gy * ny + gz * nz > 0.5)
					{
						real_vector3d old_n = v->normal;

						v->normal.i = (real)gx;
						v->normal.j = (real)gy;
						v->normal.k = (real)gz;
						reorthogonalize_tbn_with_old_normal(v, &old_n);
						smoothed++;
					}
				}
			}
			else if (u > 315.5 && u < 427.0 && tv > 404.0 && x < -34.0)
			{
				/* Rear graphite arch continuous shading normal (study24/edge/arch.py) */
				double d = pistol_arch_distance(y, z);
				double shade = (1.0 - mtess_smooth_ramp(0.54, 1.43, d))
					* (1.0 - mtess_smooth_ramp(28.5, 29.72, z));

				if (shade > 0.0)
				{
					double eps = 0.003;
					double sy = (pistol_arch_shape(y + eps, z, 0.21) - pistol_arch_shape(y - eps, z, 0.21)) / (2.0 * eps);
					double sz = (pistol_arch_shape(y, z + eps, 0.21) - pistol_arch_shape(y, z - eps, 0.21)) / (2.0 * eps);
					double gx = -1.0;
					double gy = sy;
					double gz = sz;
					double glen = sqrt(gx * gx + gy * gy + gz * gz);
					double bx, by, bz, blen;

					if (glen > 1e-12)
					{
						gx /= glen;
						gy /= glen;
						gz /= glen;
						bx = nx + shade * (gx - nx);
						by = ny + shade * (gy - ny);
						bz = nz + shade * (gz - nz);
						blen = sqrt(bx * bx + by * by + bz * bz);
						if (blen > 1e-8)
						{
							bx /= blen;
							by /= blen;
							bz /= blen;
							if (bx * nx + by * ny + bz * nz > 0.5)
							{
								real_vector3d old_n = v->normal;

								v->normal.i = (real)bx;
								v->normal.j = (real)by;
								v->normal.k = (real)bz;
								reorthogonalize_tbn_with_old_normal(v, &old_n);
								smoothed++;
							}
						}
					}
				}
			}
		}
	}

	return smoothed;
}

static boolean process_hard_surface_bevel_part(
	struct mtess_model_geometry_part *part,
	int normal_profile,
	long *out_old_tris,
	long *out_new_tris,
	long *out_beveled_edges,
	long *out_profile_verts)
{
	short orig_vtype = part->vertex_buffer.type;
	long orig_vcount = part->vertex_buffer.count;
	long index_count;
	byte *locked_vb = NULL;
	byte *locked_ib = NULL;
	struct model_vertex_uncompressed *orig_verts = NULL;
	unsigned short *orig_tris = NULL;
	long orig_tcount = 0;
	long *orig_vert_weld = NULL;
	real_point3d *orig_weld_pos = NULL;
	short *orig_weld_node = NULL;
	long orig_weld_count = 0;
	real_vector3d *face_unit_n = NULL;
	struct mtess_tri_bones *tri_bones = NULL;
	struct mtess_bevel_edge *bevel_edges = NULL;
	unsigned long edge_table_size = 64;
	unsigned long edge_table_mask;
	long *v_bev_count = NULL;
	real_vector3d *v_corner_shift = NULL;
	real_vector3d *v_corner_mid = NULL;
	real *v_band_min = NULL;
	long beveled_edge_count = 0;
	long profile_verts = 0;
	long step_k = 4;
	long sub_vcount = 0, sub_tcount = 0;
	struct model_vertex_uncompressed *sub_verts = NULL;
	real_point3d *sub_base_pos = NULL;
	real_vector3d *sub_delta = NULL;
	unsigned short *sub_tris = NULL;
	long *sub_tri_orig = NULL;
	long *sub_vert_group = NULL;
	real_point3d *sub_group_pos = NULL;
	short *sub_group_node = NULL;
	real *group_scale = NULL;
	long sub_group_count = 0;
	struct model_vertex_uncompressed *pack_verts = NULL;
	unsigned short *pack_tris = NULL;
	long pack_vcount = 0, pack_tcount = 0;
	real winding_accum = 0.0f;
	real winding_sign = 1.0f;
	unsigned long vb_bytes = 0, ib_bytes = 0;
	void *vb_mem = NULL;
	void *ib_mem = NULL;
	boolean vb_contiguous = FALSE;
	boolean ib_contiguous = FALSE;
	struct vertex_buffer new_vb;
	struct triangle_buffer new_ib;
	char geo_name[64];
	long i, t, w, v_cur, t_cur, step;
	unsigned long slot;
	boolean ok = FALSE;

	memset(&new_vb, 0, sizeof(new_vb));
	memset(&new_ib, 0, sizeof(new_ib));

	if (part->triangle_buffer.type == _triangle_buffer_type_triangles)
		index_count = part->triangle_buffer.count * 3;
	else if (part->triangle_buffer.type == _triangle_buffer_type_precompiled_strip)
		index_count = part->triangle_buffer.count + 2;
	else
		return FALSE;

	if (orig_vcount < 3 || orig_vcount >= UNSIGNED_SHORT_MAX || index_count < 3)
		return FALSE;

	IDirect3DVertexBuffer8_Lock((IDirect3DVertexBuffer8 *)part->vertex_buffer.hardware_format,
		0, 0, &locked_vb, D3DLOCK_READONLY);
	IDirect3DIndexBuffer8_Lock((IDirect3DIndexBuffer8 *)part->triangle_buffer.hardware_format,
		0, 0, &locked_ib, D3DLOCK_READONLY);
	if (!locked_vb || !locked_ib)
	{
		if (locked_vb)
			IDirect3DVertexBuffer8_Unlock((IDirect3DVertexBuffer8 *)part->vertex_buffer.hardware_format);
		if (locked_ib)
			IDirect3DIndexBuffer8_Unlock((IDirect3DIndexBuffer8 *)part->triangle_buffer.hardware_format);
		return FALSE;
	}

	orig_verts = (struct model_vertex_uncompressed *)malloc((size_t)orig_vcount * sizeof(*orig_verts));
	orig_tris = (unsigned short *)malloc((size_t)part->triangle_buffer.count * 3UL * sizeof(unsigned short));
	if (!orig_verts || !orig_tris)
	{
		IDirect3DVertexBuffer8_Unlock((IDirect3DVertexBuffer8 *)part->vertex_buffer.hardware_format);
		IDirect3DIndexBuffer8_Unlock((IDirect3DIndexBuffer8 *)part->triangle_buffer.hardware_format);
		goto cleanup;
	}

	if (orig_vtype == _rasterizer_vertex_type_model_compressed)
	{
		struct model_vertex_compressed const *src = (struct model_vertex_compressed const *)locked_vb;

		for (i = 0; i < orig_vcount; i++)
		{
			struct model_vertex_uncompressed *dst = &orig_verts[i];

			dst->position = src[i].position;
			if (!is_finite_real(dst->position.x) || !is_finite_real(dst->position.y) || !is_finite_real(dst->position.z))
			{
				dst->position.x = 0.0f;
				dst->position.y = 0.0f;
				dst->position.z = 0.0f;
			}
			dst->normal = uncompress_int32_to_real_vector3d(src[i].normal);
			dst->binormal = uncompress_int32_to_real_vector3d(src[i].binormal);
			dst->tangent = uncompress_int32_to_real_vector3d(src[i].tangent);
			vec3_ensure_unit(&dst->normal, 0.0f, 0.0f, 1.0f);
			vec3_ensure_unit(&dst->tangent, 1.0f, 0.0f, 0.0f);
			vec3_ensure_unit(&dst->binormal, 0.0f, 1.0f, 0.0f);
			dst->texcoord.x = ((real)src[i].texcoord.x * 2.0f + 1.0f) * (1.0f / 65535.0f);
			dst->texcoord.y = ((real)src[i].texcoord.y * 2.0f + 1.0f) * (1.0f / 65535.0f);
			dst->nodes[0] = (short)(src[i].nodes[0] / 3);
			dst->nodes[1] = (short)(src[i].nodes[1] / 3);
			dst->node_weights[0] = clamp01((real)src[i].node_weight * (1.0f / 32767.0f));
			dst->node_weights[1] = 1.0f - dst->node_weights[0];
		}
	}
	else
	{
		struct model_vertex_uncompressed const *src = (struct model_vertex_uncompressed const *)locked_vb;

		for (i = 0; i < orig_vcount; i++)
		{
			struct model_vertex_uncompressed *dst = &orig_verts[i];
			real w0, w1, wsum;

			*dst = src[i];
			if (!is_finite_real(dst->position.x) || !is_finite_real(dst->position.y) || !is_finite_real(dst->position.z))
			{
				dst->position.x = 0.0f;
				dst->position.y = 0.0f;
				dst->position.z = 0.0f;
			}
			vec3_ensure_unit(&dst->normal, 0.0f, 0.0f, 1.0f);
			vec3_ensure_unit(&dst->tangent, 1.0f, 0.0f, 0.0f);
			vec3_ensure_unit(&dst->binormal, 0.0f, 1.0f, 0.0f);
			if (!is_finite_real(dst->texcoord.x)) dst->texcoord.x = 0.0f;
			if (!is_finite_real(dst->texcoord.y)) dst->texcoord.y = 0.0f;
			w0 = is_finite_real(dst->node_weights[0]) ? clamp01(dst->node_weights[0]) : 1.0f;
			w1 = is_finite_real(dst->node_weights[1]) ? clamp01(dst->node_weights[1]) : (1.0f - w0);
			wsum = w0 + w1;
			if (wsum > 1e-6f)
			{
				dst->node_weights[0] = w0 / wsum;
				dst->node_weights[1] = w1 / wsum;
			}
			else
			{
				dst->node_weights[0] = 1.0f;
				dst->node_weights[1] = 0.0f;
			}
		}
	}

	{
		unsigned short const *indices = (unsigned short const *)locked_ib;
		long step_i = (part->triangle_buffer.type == _triangle_buffer_type_precompiled_strip) ? 1 : 3;

		for (i = 0; i + 2 < index_count; i += step_i)
		{
			unsigned short a = indices[i];
			unsigned short b = indices[i + 1];
			unsigned short c = indices[i + 2];

			if (a == b || b == c || a == c ||
				a >= (unsigned short)orig_vcount ||
				b >= (unsigned short)orig_vcount ||
				c >= (unsigned short)orig_vcount)
			{
				continue;
			}
			if (part->triangle_buffer.type == _triangle_buffer_type_precompiled_strip && (i & 1))
			{
				unsigned short swap = b;

				b = c;
				c = swap;
			}
			orig_tris[orig_tcount * 3 + 0] = a;
			orig_tris[orig_tcount * 3 + 1] = b;
			orig_tris[orig_tcount * 3 + 2] = c;
			orig_tcount++;
		}
	}

	IDirect3DVertexBuffer8_Unlock((IDirect3DVertexBuffer8 *)part->vertex_buffer.hardware_format);
	IDirect3DIndexBuffer8_Unlock((IDirect3DIndexBuffer8 *)part->triangle_buffer.hardware_format);

	if (orig_tcount <= 0 || orig_tcount > MTESS_MAX_ORIG_TRIS)
		goto cleanup;

	if (!fp_bevel_enabled())
	{
		if (normal_profile == _mtess_normal_profile_none)
			goto cleanup;
		if (normal_profile == _mtess_normal_profile_launcher_body ||
			normal_profile == _mtess_normal_profile_launcher_tubes)
		{
			int lpart = (normal_profile == _mtess_normal_profile_launcher_body)
				? SCENERY_LAUNCHER_PART_BODY : SCENERY_LAUNCHER_PART_TUBES;
			profile_verts = scenery_launcher_refine_part(
				orig_verts, orig_vcount, orig_tris, orig_tcount, NULL, orig_tcount, lpart);
		}
		else
		{
			profile_verts = apply_fp_normal_profile(orig_verts, orig_vcount, normal_profile);
		}
		if (profile_verts <= 0)
			goto cleanup;
		pack_verts = orig_verts;
		pack_vcount = orig_vcount;
		pack_tris = orig_tris;
		pack_tcount = orig_tcount;
		goto repack_buffers;
	}

	/* Self-calibrate winding sign against authored vertex normals */
	for (t = 0; t < orig_tcount; t++)
	{
		unsigned short ia = orig_tris[t * 3 + 0];
		unsigned short ib = orig_tris[t * 3 + 1];
		unsigned short ic = orig_tris[t * 3 + 2];
		real_vector3d e1, e2, fn, avg_n;

		e1.i = orig_verts[ib].position.x - orig_verts[ia].position.x;
		e1.j = orig_verts[ib].position.y - orig_verts[ia].position.y;
		e1.k = orig_verts[ib].position.z - orig_verts[ia].position.z;
		e2.i = orig_verts[ic].position.x - orig_verts[ia].position.x;
		e2.j = orig_verts[ic].position.y - orig_verts[ia].position.y;
		e2.k = orig_verts[ic].position.z - orig_verts[ia].position.z;
		vec3_cross(&e1, &e2, &fn);
		avg_n.i = orig_verts[ia].normal.i + orig_verts[ib].normal.i + orig_verts[ic].normal.i;
		avg_n.j = orig_verts[ia].normal.j + orig_verts[ib].normal.j + orig_verts[ic].normal.j;
		avg_n.k = orig_verts[ia].normal.k + orig_verts[ib].normal.k + orig_verts[ic].normal.k;
		winding_accum += vec3_dot(&fn, &avg_n);
	}
	winding_sign = (winding_accum < 0.0f) ? -1.0f : 1.0f;

	/* Weld strictly by (position, dominant_bone) across sharp normal & UV splits */
	orig_vert_weld = (long *)malloc((size_t)orig_vcount * sizeof(long));
	orig_weld_pos = (real_point3d *)malloc((size_t)orig_vcount * sizeof(*orig_weld_pos));
	orig_weld_node = (short *)malloc((size_t)orig_vcount * sizeof(short));
	if (!orig_vert_weld || !orig_weld_pos || !orig_weld_node)
		goto cleanup;

	orig_weld_count = build_position_bone_welds(orig_verts, orig_vcount,
		MTESS_WELD_EPS, MTESS_WELD_CELL, orig_vert_weld, orig_weld_pos, orig_weld_node);
	if (orig_weld_count <= 0)
		goto cleanup;

	while (edge_table_size < (unsigned long)orig_tcount * 8UL)
		edge_table_size <<= 1;
	edge_table_mask = edge_table_size - 1;

	face_unit_n = (real_vector3d *)malloc((size_t)orig_tcount * sizeof(*face_unit_n));
	tri_bones = (struct mtess_tri_bones *)malloc((size_t)orig_tcount * sizeof(*tri_bones));
	bevel_edges = (struct mtess_bevel_edge *)calloc(edge_table_size, sizeof(*bevel_edges));
	v_bev_count = (long *)calloc((size_t)orig_weld_count, sizeof(long));
	v_corner_shift = (real_vector3d *)calloc((size_t)orig_weld_count, sizeof(*v_corner_shift));
	v_corner_mid = (real_vector3d *)calloc((size_t)orig_weld_count, sizeof(*v_corner_mid));
	v_band_min = (real *)malloc((size_t)orig_weld_count * sizeof(real));
	if (!face_unit_n || !tri_bones || !bevel_edges || !v_bev_count ||
		!v_corner_shift || !v_corner_mid || !v_band_min)
	{
		goto cleanup;
	}
	for (w = 0; w < orig_weld_count; w++)
		v_band_min[w] = 1.0f;

	for (t = 0; t < orig_tcount; t++)
	{
		long wa = orig_vert_weld[orig_tris[t * 3 + 0]];
		long wb = orig_vert_weld[orig_tris[t * 3 + 1]];
		long wc = orig_vert_weld[orig_tris[t * 3 + 2]];
		real_vector3d e1, e2, fn;

		compute_tri_bone_set(orig_weld_node[wa], orig_weld_node[wb], orig_weld_node[wc], &tri_bones[t]);
		if (wa == wb || wb == wc || wa == wc)
		{
			face_unit_n[t].i = 0.0f;
			face_unit_n[t].j = 0.0f;
			face_unit_n[t].k = 0.0f;
			continue;
		}
		e1.i = orig_weld_pos[wb].x - orig_weld_pos[wa].x;
		e1.j = orig_weld_pos[wb].y - orig_weld_pos[wa].y;
		e1.k = orig_weld_pos[wb].z - orig_weld_pos[wa].z;
		e2.i = orig_weld_pos[wc].x - orig_weld_pos[wa].x;
		e2.j = orig_weld_pos[wc].y - orig_weld_pos[wa].y;
		e2.k = orig_weld_pos[wc].z - orig_weld_pos[wa].z;
		vec3_cross(&e1, &e2, &fn);
		fn.i *= winding_sign;
		fn.j *= winding_sign;
		fn.k *= winding_sign;
		if (vec3_normalize(&fn) <= 1e-8f)
		{
			fn.i = 0.0f;
			fn.j = 0.0f;
			fn.k = 0.0f;
		}
		face_unit_n[t] = fn;

		bevel_edge_insert(bevel_edges, edge_table_mask, wa, wb, wc, t);
		bevel_edge_insert(bevel_edges, edge_table_mask, wb, wc, wa, t);
		bevel_edge_insert(bevel_edges, edge_table_mask, wc, wa, wb, t);
	}

	/* Detect sharp convex silhouette edges and compute circular-arc fillet parameters */
	for (slot = 0; slot < edge_table_size; slot++)
	{
		struct mtess_bevel_edge *e = &bevel_edges[slot];
		real_vector3d const *fn0;
		real_vector3d const *fn1;
		real_point3d const *pa;
		real_point3d const *pb;
		real_point3d const *pc0;
		real_point3d const *pc1;
		real_vector3d dc0, dc1, middle;
		real dot_fn, alt0, alt1, alt, elen, rad, half_cos, sagitta, shift_mag, band;

		if (e->adj_count != 2 || e->tri[0] == NONE || e->tri[1] == NONE)
			continue;
		if (tri_bone_sets_differ(&tri_bones[e->tri[0]], &tri_bones[e->tri[1]]))
			continue;

		fn0 = &face_unit_n[e->tri[0]];
		fn1 = &face_unit_n[e->tri[1]];
		if (vec3_dot(fn0, fn0) < 0.5f || vec3_dot(fn1, fn1) < 0.5f)
			continue;

		dot_fn = vec3_dot(fn0, fn1);
		if (dot_fn < -0.49f || dot_fn > 0.974f)
			continue;

		pa = &orig_weld_pos[e->w_lo];
		pb = &orig_weld_pos[e->w_hi];
		pc0 = &orig_weld_pos[e->opp_weld[0]];
		pc1 = &orig_weld_pos[e->opp_weld[1]];

		/* Strict convexity test on both adjacent faces (never bevel concave inner creases) */
		dc0.i = pc0->x - pa->x; dc0.j = pc0->y - pa->y; dc0.k = pc0->z - pa->z;
		dc1.i = pc1->x - pa->x; dc1.j = pc1->y - pa->y; dc1.k = pc1->z - pa->z;
		if (vec3_dot(fn1, &dc0) >= -1e-6f || vec3_dot(fn0, &dc1) >= -1e-6f)
			continue;

		alt0 = point_to_line_altitude(pc0, pa, pb);
		alt1 = point_to_line_altitude(pc1, pa, pb);
		alt = (alt0 < alt1) ? alt0 : alt1;
		if (alt < 0.00018f)
			continue;

		elen = (real)sqrt((double)((pb->x - pa->x) * (pb->x - pa->x) +
			(pb->y - pa->y) * (pb->y - pa->y) + (pb->z - pa->z) * (pb->z - pa->z)));
		if (elen < 1e-6f)
			continue;

		middle.i = fn0->i + fn1->i;
		middle.j = fn0->j + fn1->j;
		middle.k = fn0->k + fn1->k;
		if (vec3_normalize(&middle) <= 1e-6f)
			continue;

		rad = 0.00135f;
		if (0.18f * alt < rad) rad = 0.18f * alt;
		if (0.11f * elen < rad) rad = 0.11f * elen;

		half_cos = (real)sqrt((double)(0.5f * (1.0f + dot_fn)));
		if (half_cos < 0.15f)
			half_cos = 0.15f;
		sagitta = rad * (1.0f / half_cos - 1.0f);
		shift_mag = (sagitta < 0.00072f) ? sagitta : 0.00072f;

		band = 0.00175f;
		if (0.36f * alt < band)
			band = 0.36f * alt;
		if (band < 0.00014f)
			band = 0.00014f;

		e->is_beveled = TRUE;
		e->middle = middle;
		e->shift.i = -middle.i * shift_mag;
		e->shift.j = -middle.j * shift_mag;
		e->shift.k = -middle.k * shift_mag;
		e->band = band;
		beveled_edge_count++;

		v_bev_count[e->w_lo]++;
		v_corner_shift[e->w_lo].i += e->shift.i;
		v_corner_shift[e->w_lo].j += e->shift.j;
		v_corner_shift[e->w_lo].k += e->shift.k;
		v_corner_mid[e->w_lo].i += middle.i;
		v_corner_mid[e->w_lo].j += middle.j;
		v_corner_mid[e->w_lo].k += middle.k;
		if (band < v_band_min[e->w_lo])
			v_band_min[e->w_lo] = band;

		v_bev_count[e->w_hi]++;
		v_corner_shift[e->w_hi].i += e->shift.i;
		v_corner_shift[e->w_hi].j += e->shift.j;
		v_corner_shift[e->w_hi].k += e->shift.k;
		v_corner_mid[e->w_hi].i += middle.i;
		v_corner_mid[e->w_hi].j += middle.j;
		v_corner_mid[e->w_hi].k += middle.k;
		if (band < v_band_min[e->w_hi])
			v_band_min[e->w_hi] = band;
	}

	if (beveled_edge_count == 0)
	{
		if (normal_profile == _mtess_normal_profile_none)
			goto cleanup;
		if (normal_profile == _mtess_normal_profile_launcher_body ||
			normal_profile == _mtess_normal_profile_launcher_tubes)
		{
			int lpart = (normal_profile == _mtess_normal_profile_launcher_body)
				? SCENERY_LAUNCHER_PART_BODY : SCENERY_LAUNCHER_PART_TUBES;
			profile_verts = scenery_launcher_refine_part(
				orig_verts, orig_vcount, orig_tris, orig_tcount, NULL, orig_tcount, lpart);
		}
		else
		{
			profile_verts = apply_fp_normal_profile(orig_verts, orig_vcount, normal_profile);
		}
		if (profile_verts <= 0)
			goto cleanup;
		pack_verts = orig_verts;
		pack_vcount = orig_vcount;
		pack_tris = orig_tris;
		pack_tcount = orig_tcount;
		goto repack_buffers;
	}

	for (w = 0; w < orig_weld_count; w++)
	{
		if (v_bev_count[w] > 0)
		{
			real inv_c = 1.0f / (real)v_bev_count[w];

			v_corner_shift[w].i *= inv_c;
			v_corner_shift[w].j *= inv_c;
			v_corner_shift[w].k *= inv_c;
			vec3_ensure_unit(&v_corner_mid[w], 0.0f, 0.0f, 1.0f);
		}
	}

	/* Choose adaptive selective K respecting strict vertex/triangle budgets */
	step_k = (orig_tcount <= 1300) ? 4 : ((orig_tcount <= 2500) ? 3 : 2);
	while (step_k >= 2)
	{
		long est_v = 0, est_t = 0;

		for (t = 0; t < orig_tcount; t++)
		{
			int bc = (v_bev_count[orig_vert_weld[orig_tris[t * 3 + 0]]] > 0 ? 1 : 0) +
				(v_bev_count[orig_vert_weld[orig_tris[t * 3 + 1]]] > 0 ? 1 : 0) +
				(v_bev_count[orig_vert_weld[orig_tris[t * 3 + 2]]] > 0 ? 1 : 0);

			if (bc == 0)
			{
				est_v += 3;
				est_t += 1;
			}
			else if (bc == 1)
			{
				est_v += 2 * step_k + 1;
				est_t += 2 * step_k - 1;
			}
			else
			{
				est_v += ((step_k + 1) * (step_k + 2)) / 2;
				est_t += step_k * step_k;
			}
		}
		if (est_v <= MTESS_MAX_SUBDIV_VERTS && est_t <= MTESS_MAX_SUBDIV_TRIS)
		{
			sub_vcount = est_v;
			sub_tcount = est_t;
			break;
		}
		step_k--;
	}
	if (step_k < 2 || sub_vcount <= 0 || sub_tcount <= 0)
	{
		if (normal_profile == _mtess_normal_profile_none)
			goto cleanup;
		if (normal_profile == _mtess_normal_profile_launcher_body ||
			normal_profile == _mtess_normal_profile_launcher_tubes)
		{
			int lpart = (normal_profile == _mtess_normal_profile_launcher_body)
				? SCENERY_LAUNCHER_PART_BODY : SCENERY_LAUNCHER_PART_TUBES;
			profile_verts = scenery_launcher_refine_part(
				orig_verts, orig_vcount, orig_tris, orig_tcount, NULL, orig_tcount, lpart);
		}
		else
		{
			profile_verts = apply_fp_normal_profile(orig_verts, orig_vcount, normal_profile);
		}
		if (profile_verts <= 0)
			goto cleanup;
		pack_verts = orig_verts;
		pack_vcount = orig_vcount;
		pack_tris = orig_tris;
		pack_tcount = orig_tcount;
		goto repack_buffers;
	}

	sub_verts = (struct model_vertex_uncompressed *)malloc((size_t)sub_vcount * sizeof(*sub_verts));
	sub_base_pos = (real_point3d *)malloc((size_t)sub_vcount * sizeof(*sub_base_pos));
	sub_delta = (real_vector3d *)malloc((size_t)sub_vcount * sizeof(*sub_delta));
	sub_tris = (unsigned short *)malloc((size_t)sub_tcount * 3UL * sizeof(unsigned short));
	sub_tri_orig = (long *)malloc((size_t)sub_tcount * sizeof(long));
	if (!sub_verts || !sub_base_pos || !sub_delta || !sub_tris || !sub_tri_orig)
		goto cleanup;

	/* Selective watertight triangulation & fillet evaluation */
	v_cur = 0;
	t_cur = 0;
	for (t = 0; t < orig_tcount; t++)
	{
		unsigned short raw_idx[3];
		int bc, rot = 0, k;
		unsigned short ia, ib, ic;
		long tri_w[3];
		boolean bev[3];
		struct mtess_bevel_edge const *tri_edges[3];
		real tri_alts[3];
		struct model_vertex_uncompressed const *va;
		struct model_vertex_uncompressed const *vb;
		struct model_vertex_uncompressed const *vc;

		raw_idx[0] = orig_tris[t * 3 + 0];
		raw_idx[1] = orig_tris[t * 3 + 1];
		raw_idx[2] = orig_tris[t * 3 + 2];
		bc = (v_bev_count[orig_vert_weld[raw_idx[0]]] > 0 ? 1 : 0) +
			(v_bev_count[orig_vert_weld[raw_idx[1]]] > 0 ? 1 : 0) +
			(v_bev_count[orig_vert_weld[raw_idx[2]]] > 0 ? 1 : 0);

		/* For Case 1, rotate so the single beveled vertex sits at local slot 0 (preserving winding) */
		if (bc == 1)
		{
			if (v_bev_count[orig_vert_weld[raw_idx[1]]] > 0)
				rot = 1;
			else if (v_bev_count[orig_vert_weld[raw_idx[2]]] > 0)
				rot = 2;
		}
		ia = raw_idx[rot];
		ib = raw_idx[(rot + 1) % 3];
		ic = raw_idx[(rot + 2) % 3];
		va = &orig_verts[ia];
		vb = &orig_verts[ib];
		vc = &orig_verts[ic];
		tri_w[0] = orig_vert_weld[ia];
		tri_w[1] = orig_vert_weld[ib];
		tri_w[2] = orig_vert_weld[ic];
		bev[0] = (v_bev_count[tri_w[0]] > 0);
		bev[1] = (v_bev_count[tri_w[1]] > 0);
		bev[2] = (v_bev_count[tri_w[2]] > 0);

		if (bc == 0)
		{
			/* Case 0: Un-beveled interior/flat triangle -> kept as 1 untouched triangle */
			unsigned short base_v = (unsigned short)v_cur;

			sub_verts[v_cur] = *va;
			sub_base_pos[v_cur] = va->position;
			v_cur++;
			sub_verts[v_cur] = *vb;
			sub_base_pos[v_cur] = vb->position;
			v_cur++;
			sub_verts[v_cur] = *vc;
			sub_base_pos[v_cur] = vc->position;
			v_cur++;

			sub_tris[t_cur * 3 + 0] = base_v;
			sub_tris[t_cur * 3 + 1] = (unsigned short)(base_v + 1);
			sub_tris[t_cur * 3 + 2] = (unsigned short)(base_v + 2);
			sub_tri_orig[t_cur++] = t;
			continue;
		}

		tri_edges[0] = bevel_edge_find(bevel_edges, edge_table_mask, tri_w[0], tri_w[1]);
		tri_edges[1] = bevel_edge_find(bevel_edges, edge_table_mask, tri_w[1], tri_w[2]);
		tri_edges[2] = bevel_edge_find(bevel_edges, edge_table_mask, tri_w[2], tri_w[0]);
		tri_alts[0] = point_to_line_altitude(&vc->position, &va->position, &vb->position);
		tri_alts[1] = point_to_line_altitude(&va->position, &vb->position, &vc->position);
		tri_alts[2] = point_to_line_altitude(&vb->position, &vc->position, &va->position);

		if (bc == 1)
		{
			/* Case 1: Only vertex A (slot 0) is beveled; edge BC stays unsplit (0 T-junctions) */
			unsigned short v_apex = (unsigned short)v_cur;
			unsigned short ab_v[8], ac_v[8];

			eval_bevel_subvertex(va, vb, vc, tri_w, tri_edges, tri_alts,
				v_bev_count, v_corner_shift, v_corner_mid, v_band_min,
				1.0f, 0.0f, 0.0f, &sub_verts[v_cur], &sub_base_pos[v_cur]);
			v_cur++;

			for (k = 1; k <= step_k; k++)
			{
				real s = bevel_edge_param(k, step_k, TRUE, FALSE);

				ab_v[k] = (unsigned short)v_cur;
				eval_bevel_subvertex(va, vb, vc, tri_w, tri_edges, tri_alts,
					v_bev_count, v_corner_shift, v_corner_mid, v_band_min,
					1.0f - s, s, 0.0f, &sub_verts[v_cur], &sub_base_pos[v_cur]);
				v_cur++;

				ac_v[k] = (unsigned short)v_cur;
				eval_bevel_subvertex(va, vb, vc, tri_w, tri_edges, tri_alts,
					v_bev_count, v_corner_shift, v_corner_mid, v_band_min,
					1.0f - s, 0.0f, s, &sub_verts[v_cur], &sub_base_pos[v_cur]);
				v_cur++;
			}

			sub_tris[t_cur * 3 + 0] = v_apex;
			sub_tris[t_cur * 3 + 1] = ab_v[1];
			sub_tris[t_cur * 3 + 2] = ac_v[1];
			sub_tri_orig[t_cur++] = t;

			for (k = 1; k < step_k; k++)
			{
				sub_tris[t_cur * 3 + 0] = ab_v[k];
				sub_tris[t_cur * 3 + 1] = ab_v[k + 1];
				sub_tris[t_cur * 3 + 2] = ac_v[k + 1];
				sub_tri_orig[t_cur++] = t;

				sub_tris[t_cur * 3 + 0] = ab_v[k];
				sub_tris[t_cur * 3 + 1] = ac_v[k + 1];
				sub_tris[t_cur * 3 + 2] = ac_v[k];
				sub_tri_orig[t_cur++] = t;
			}
		}
		else
		{
			/* Case 2 & Case 3: K x K grid with exact boundary-matched edge_param spacing */
			unsigned short grid[6][6];
			long iy, ix;

			for (iy = 0; iy <= step_k; iy++)
			{
				for (ix = 0; ix <= step_k - iy; ix++)
				{
					long iz = step_k - ix - iy;
					real w0, w1, w2;

					if (iz == 0)
					{
						/* Edge AB: ix goes step_k..0, iy goes 0..step_k */
						real s = bevel_edge_param(iy, step_k, bev[0], bev[1]);

						w0 = 1.0f - s;
						w1 = s;
						w2 = 0.0f;
					}
					else if (iy == 0)
					{
						/* Edge AC: ix goes step_k..0, iz goes 0..step_k */
						real s = bevel_edge_param(iz, step_k, bev[0], bev[2]);

						w0 = 1.0f - s;
						w1 = 0.0f;
						w2 = s;
					}
					else if (ix == 0)
					{
						/* Edge BC: iy goes step_k..0, iz goes 0..step_k */
						real s = bevel_edge_param(iz, step_k, bev[1], bev[2]);

						w0 = 0.0f;
						w1 = 1.0f - s;
						w2 = s;
					}
					else
					{
						/* Strictly interior grid point: smooth bevel-biased barycentrics */
						real q0 = (real)pow((double)((real)ix / (real)step_k), 1.6);
						real q1 = (real)pow((double)((real)iy / (real)step_k), 1.6);
						real q2 = (real)pow((double)((real)iz / (real)step_k), 1.6);
						real qs = q0 + q1 + q2;

						w0 = q0 / qs;
						w1 = q1 / qs;
						w2 = q2 / qs;
					}

					grid[iy][ix] = (unsigned short)v_cur;
					eval_bevel_subvertex(va, vb, vc, tri_w, tri_edges, tri_alts,
						v_bev_count, v_corner_shift, v_corner_mid, v_band_min,
						w0, w1, w2, &sub_verts[v_cur], &sub_base_pos[v_cur]);
					v_cur++;
				}
			}

			for (iy = 0; iy < step_k; iy++)
			{
				for (ix = 0; ix < step_k - iy; ix++)
				{
					/* Preserve original CCW/CW orientation: (ix,iy) -> (ix-1,iy+1) along AB, (ix,iy) -> (ix-1,iy) along AC */
					/* Note: vertex A=(step_k,0), B=(0,step_k), C=(0,0) -> (ix+1,iy), (ix,iy+1), (ix,iy) matches (A,B,C)! */
					sub_tris[t_cur * 3 + 0] = grid[iy][ix + 1];
					sub_tris[t_cur * 3 + 1] = grid[iy + 1][ix];
					sub_tris[t_cur * 3 + 2] = grid[iy][ix];
					sub_tri_orig[t_cur++] = t;

					if (ix + iy + 1 < step_k)
					{
						sub_tris[t_cur * 3 + 0] = grid[iy][ix + 1];
						sub_tris[t_cur * 3 + 1] = grid[iy + 1][ix + 1];
						sub_tris[t_cur * 3 + 2] = grid[iy + 1][ix];
						sub_tri_orig[t_cur++] = t;
					}
				}
			}
		}
	}

	sub_vcount = v_cur;
	sub_tcount = t_cur;

	/* Group sub-vertices by (base_pos, dominant_bone) for watertight anti-fold back-off */
	for (i = 0; i < sub_vcount; i++)
	{
		sub_delta[i].i = sub_verts[i].position.x - sub_base_pos[i].x;
		sub_delta[i].j = sub_verts[i].position.y - sub_base_pos[i].y;
		sub_delta[i].k = sub_verts[i].position.z - sub_base_pos[i].z;
		/* Temporarily restore base_pos so build_position_bone_welds groups coincident seam verts */
		sub_verts[i].position = sub_base_pos[i];
	}

	sub_vert_group = (long *)malloc((size_t)sub_vcount * sizeof(long));
	sub_group_pos = (real_point3d *)malloc((size_t)sub_vcount * sizeof(*sub_group_pos));
	sub_group_node = (short *)malloc((size_t)sub_vcount * sizeof(short));
	if (!sub_vert_group || !sub_group_pos || !sub_group_node)
		goto cleanup;

	sub_group_count = build_position_bone_welds(sub_verts, sub_vcount,
		MTESS_WELD_EPS, MTESS_WELD_CELL, sub_vert_group, sub_group_pos, sub_group_node);
	if (sub_group_count <= 0)
		goto cleanup;

	group_scale = (real *)malloc((size_t)sub_group_count * sizeof(real));
	if (!group_scale)
		goto cleanup;
	for (i = 0; i < sub_group_count; i++)
		group_scale[i] = 1.0f;

	for (i = 0; i < sub_vcount; i++)
	{
		sub_verts[i].position.x = sub_base_pos[i].x + sub_delta[i].i;
		sub_verts[i].position.y = sub_base_pos[i].y + sub_delta[i].j;
		sub_verts[i].position.z = sub_base_pos[i].z + sub_delta[i].k;
	}

	/* Watertight group back-off guaranteeing ZERO inverted or folded triangles */
	for (step = 0; step < 16; step++)
	{
		boolean any_bad = FALSE;

		for (t = 0; t < sub_tcount; t++)
		{
			unsigned short i0 = sub_tris[t * 3 + 0];
			unsigned short i1 = sub_tris[t * 3 + 1];
			unsigned short i2 = sub_tris[t * 3 + 2];
			real_vector3d const *fn = &face_unit_n[sub_tri_orig[t]];
			real_vector3d be1, be2, bcr, e1, e2, cr;
			real base_area, cur_area;

			be1.i = sub_base_pos[i1].x - sub_base_pos[i0].x;
			be1.j = sub_base_pos[i1].y - sub_base_pos[i0].y;
			be1.k = sub_base_pos[i1].z - sub_base_pos[i0].z;
			be2.i = sub_base_pos[i2].x - sub_base_pos[i0].x;
			be2.j = sub_base_pos[i2].y - sub_base_pos[i0].y;
			be2.k = sub_base_pos[i2].z - sub_base_pos[i0].z;
			vec3_cross(&be1, &be2, &bcr);
			base_area = vec3_dot(&bcr, fn) * winding_sign;

			e1.i = sub_verts[i1].position.x - sub_verts[i0].position.x;
			e1.j = sub_verts[i1].position.y - sub_verts[i0].position.y;
			e1.k = sub_verts[i1].position.z - sub_verts[i0].position.z;
			e2.i = sub_verts[i2].position.x - sub_verts[i0].position.x;
			e2.j = sub_verts[i2].position.y - sub_verts[i0].position.y;
			e2.k = sub_verts[i2].position.z - sub_verts[i0].position.z;
			vec3_cross(&e1, &e2, &cr);
			cur_area = vec3_dot(&cr, fn) * winding_sign;

			if (base_area > 1e-12f && cur_area < base_area * 0.24f)
			{
				group_scale[sub_vert_group[i0]] *= 0.45f;
				group_scale[sub_vert_group[i1]] *= 0.45f;
				group_scale[sub_vert_group[i2]] *= 0.45f;
				any_bad = TRUE;
			}
		}

		if (!any_bad)
			break;

		for (i = 0; i < sub_vcount; i++)
		{
			real sc = group_scale[sub_vert_group[i]];

			sub_verts[i].position.x = sub_base_pos[i].x + sub_delta[i].i * sc;
			sub_verts[i].position.y = sub_base_pos[i].y + sub_delta[i].j * sc;
			sub_verts[i].position.z = sub_base_pos[i].z + sub_delta[i].k * sc;
		}
	}

	if (normal_profile == _mtess_normal_profile_launcher_body ||
		normal_profile == _mtess_normal_profile_launcher_tubes)
	{
		int lpart = (normal_profile == _mtess_normal_profile_launcher_body)
			? SCENERY_LAUNCHER_PART_BODY : SCENERY_LAUNCHER_PART_TUBES;
		profile_verts = scenery_launcher_refine_part(
			sub_verts, sub_vcount, sub_tris, sub_tcount, sub_tri_orig, orig_tcount, lpart);
	}
	else if (normal_profile != _mtess_normal_profile_none)
	{
		profile_verts = apply_fp_normal_profile(sub_verts, sub_vcount, normal_profile);
	}

	pack_verts = sub_verts;
	pack_vcount = sub_vcount;
	pack_tris = sub_tris;
	pack_tcount = sub_tcount;

repack_buffers:
	/* Repack in original vertex format and swap buffers (shared by primary raster & RT BLAS!) */
	if (orig_vtype == _rasterizer_vertex_type_model_compressed)
		vb_bytes = (unsigned long)pack_vcount * (unsigned long)sizeof(struct model_vertex_compressed);
	else
		vb_bytes = (unsigned long)pack_vcount * (unsigned long)sizeof(struct model_vertex_uncompressed);
	ib_bytes = (unsigned long)pack_tcount * 3UL * (unsigned long)sizeof(unsigned short);

	vb_mem = geometry_mem_alloc(vb_bytes, &vb_contiguous);
	ib_mem = geometry_mem_alloc(ib_bytes, &ib_contiguous);
	if (!vb_mem || !ib_mem)
		goto cleanup;

	if (orig_vtype == _rasterizer_vertex_type_model_compressed)
	{
		rasterizer_geometry_compress_vertices(
			_rasterizer_vertex_type_model_uncompressed,
			pack_vcount,
			vb_mem,
			(long)vb_bytes,
			pack_verts,
			pack_vcount * (long)sizeof(struct model_vertex_uncompressed));
	}
	else
	{
		memcpy(vb_mem, pack_verts, (size_t)vb_bytes);
	}
	memcpy(ib_mem, pack_tris, (size_t)ib_bytes);

	snprintf(geo_name, sizeof(geo_name), "fp_bevel vb %ld", g_backup_count);
	d3d8_geometry_named(vb_mem, vb_bytes, geo_name);
	snprintf(geo_name, sizeof(geo_name), "fp_bevel ib %ld", g_backup_count);
	d3d8_geometry_named(ib_mem, ib_bytes, geo_name);

	if (!rasterizer_vertex_buffer_new(&new_vb, orig_vtype, pack_vcount, vb_mem, (long)vb_bytes) ||
		!rasterizer_triangle_buffer_new(&new_ib, _triangle_buffer_type_triangles, pack_tcount, ib_mem))
	{
		if (new_ib.hardware_format)
			rasterizer_triangle_buffer_delete(&new_ib);
		if (new_vb.hardware_format)
			rasterizer_vertex_buffer_delete(&new_vb);
		goto cleanup;
	}

	{
		struct mtess_backup *b = &g_backups[g_backup_count++];

		b->part = part;
		b->orig_vertex_buffer = part->vertex_buffer;
		b->orig_triangle_buffer = part->triangle_buffer;
		b->vb_mem = vb_mem;
		b->vb_contiguous = vb_contiguous;
		b->ib_mem = ib_mem;
		b->ib_contiguous = ib_contiguous;

		part->vertex_buffer = new_vb;
		part->triangle_buffer = new_ib;
	}

	vb_mem = NULL;
	ib_mem = NULL;
	*out_old_tris = orig_tcount;
	*out_new_tris = pack_tcount;
	*out_beveled_edges = beveled_edge_count;
	if (out_profile_verts)
		*out_profile_verts = profile_verts;
	ok = TRUE;

cleanup:
	if (vb_mem)
	{
		d3d8_geometry_unnamed(vb_mem);
		geometry_mem_free(vb_mem, vb_contiguous);
	}
	if (ib_mem)
	{
		d3d8_geometry_unnamed(ib_mem);
		geometry_mem_free(ib_mem, ib_contiguous);
	}
	safe_free(group_scale);
	safe_free(sub_group_node);
	safe_free(sub_group_pos);
	safe_free(sub_vert_group);
	safe_free(sub_tri_orig);
	safe_free(sub_tris);
	safe_free(sub_delta);
	safe_free(sub_base_pos);
	safe_free(sub_verts);
	safe_free(v_band_min);
	safe_free(v_corner_mid);
	safe_free(v_corner_shift);
	safe_free(v_bev_count);
	safe_free(bevel_edges);
	safe_free(tri_bones);
	safe_free(face_unit_n);
	safe_free(orig_weld_node);
	safe_free(orig_weld_pos);
	safe_free(orig_vert_weld);
	safe_free(orig_tris);
	safe_free(orig_verts);
	return ok;
}

/* ---------- Scenery Rock Boulder Subdivision & Procedural Relief ---------- */

static boolean process_scenery_rock_part(
	struct mtess_model_geometry_part *part,
	int profile,
	long *out_old_tris,
	long *out_new_tris)
{
	short orig_vtype = part->vertex_buffer.type;
	long orig_vcount = part->vertex_buffer.count;
	long index_count;
	byte *locked_vb = NULL;
	byte *locked_ib = NULL;
	struct model_vertex_uncompressed *orig_verts = NULL;
	unsigned short *orig_tris = NULL;
	long orig_tcount = 0;
	float *in_pos = NULL;
	float *in_uv = NULL;
	float *in_nrm = NULL;
	float *ref_pos = NULL;
	float *ref_nrm = NULL;
	float *ref_uv = NULL;
	unsigned short *ref_tris = NULL;
	long ref_vcount = 0, ref_tcount = 0;
	struct model_vertex_uncompressed *sub_verts = NULL;
	real_vector3d *acc_t = NULL;
	real_vector3d *acc_b = NULL;
	unsigned long vb_bytes = 0, ib_bytes = 0;
	void *vb_mem = NULL;
	void *ib_mem = NULL;
	boolean vb_contiguous = FALSE;
	boolean ib_contiguous = FALSE;
	struct vertex_buffer new_vb;
	struct triangle_buffer new_ib;
	char geo_name[64];
	long i, t;
	boolean ok = FALSE;

	memset(&new_vb, 0, sizeof(new_vb));
	memset(&new_ib, 0, sizeof(new_ib));

	if (g_backup_count >= MTESS_MAX_BACKUPS)
		return FALSE;

	if (orig_vtype != _rasterizer_vertex_type_model_compressed &&
		orig_vtype != _rasterizer_vertex_type_model_uncompressed)
	{
		return FALSE;
	}

	if (orig_vcount < 3 || orig_vcount >= UNSIGNED_SHORT_MAX)
		return FALSE;

	if (part->triangle_buffer.type == _triangle_buffer_type_precompiled_strip)
		index_count = part->triangle_buffer.count + 2;
	else if (part->triangle_buffer.type == _triangle_buffer_type_triangles)
		index_count = part->triangle_buffer.count * 3;
	else
		return FALSE;

	if (index_count < 3 || index_count > 262144)
		return FALSE;

	IDirect3DVertexBuffer8_Lock((IDirect3DVertexBuffer8 *)part->vertex_buffer.hardware_format,
		0, 0, &locked_vb, D3DLOCK_READONLY);
	IDirect3DIndexBuffer8_Lock((IDirect3DIndexBuffer8 *)part->triangle_buffer.hardware_format,
		0, 0, &locked_ib, D3DLOCK_READONLY);
	if (!locked_vb || !locked_ib)
	{
		if (locked_vb)
			IDirect3DVertexBuffer8_Unlock((IDirect3DVertexBuffer8 *)part->vertex_buffer.hardware_format);
		if (locked_ib)
			IDirect3DIndexBuffer8_Unlock((IDirect3DIndexBuffer8 *)part->triangle_buffer.hardware_format);
		return FALSE;
	}

	orig_verts = (struct model_vertex_uncompressed *)malloc((size_t)orig_vcount * sizeof(*orig_verts));
	orig_tris = (unsigned short *)malloc((size_t)part->triangle_buffer.count * 3UL * sizeof(unsigned short));
	if (!orig_verts || !orig_tris)
	{
		IDirect3DVertexBuffer8_Unlock((IDirect3DVertexBuffer8 *)part->vertex_buffer.hardware_format);
		IDirect3DIndexBuffer8_Unlock((IDirect3DIndexBuffer8 *)part->triangle_buffer.hardware_format);
		goto cleanup;
	}

	if (orig_vtype == _rasterizer_vertex_type_model_compressed)
	{
		struct model_vertex_compressed const *src = (struct model_vertex_compressed const *)locked_vb;

		for (i = 0; i < orig_vcount; i++)
		{
			struct model_vertex_uncompressed *dst = &orig_verts[i];

			dst->position = src[i].position;
			if (!is_finite_real(dst->position.x) || !is_finite_real(dst->position.y) || !is_finite_real(dst->position.z))
			{
				dst->position.x = 0.0f;
				dst->position.y = 0.0f;
				dst->position.z = 0.0f;
			}
			dst->normal = uncompress_int32_to_real_vector3d(src[i].normal);
			dst->binormal = uncompress_int32_to_real_vector3d(src[i].binormal);
			dst->tangent = uncompress_int32_to_real_vector3d(src[i].tangent);
			vec3_ensure_unit(&dst->normal, 0.0f, 0.0f, 1.0f);
			vec3_ensure_unit(&dst->tangent, 1.0f, 0.0f, 0.0f);
			vec3_ensure_unit(&dst->binormal, 0.0f, 1.0f, 0.0f);
			dst->texcoord.x = ((real)src[i].texcoord.x * 2.0f + 1.0f) * (1.0f / 65535.0f);
			dst->texcoord.y = ((real)src[i].texcoord.y * 2.0f + 1.0f) * (1.0f / 65535.0f);
			dst->nodes[0] = (short)(src[i].nodes[0] / 3);
			dst->nodes[1] = (short)(src[i].nodes[1] / 3);
			dst->node_weights[0] = clamp01((real)src[i].node_weight * (1.0f / 32767.0f));
			dst->node_weights[1] = 1.0f - dst->node_weights[0];
		}
	}
	else
	{
		struct model_vertex_uncompressed const *src = (struct model_vertex_uncompressed const *)locked_vb;

		for (i = 0; i < orig_vcount; i++)
		{
			struct model_vertex_uncompressed *dst = &orig_verts[i];

			*dst = src[i];
			if (!is_finite_real(dst->position.x) || !is_finite_real(dst->position.y) || !is_finite_real(dst->position.z))
			{
				dst->position.x = 0.0f;
				dst->position.y = 0.0f;
				dst->position.z = 0.0f;
			}
			vec3_ensure_unit(&dst->normal, 0.0f, 0.0f, 1.0f);
			vec3_ensure_unit(&dst->tangent, 1.0f, 0.0f, 0.0f);
			vec3_ensure_unit(&dst->binormal, 0.0f, 1.0f, 0.0f);
			if (!is_finite_real(dst->texcoord.x)) dst->texcoord.x = 0.0f;
			if (!is_finite_real(dst->texcoord.y)) dst->texcoord.y = 0.0f;
		}
	}

	{
		unsigned short const *indices = (unsigned short const *)locked_ib;
		long step_i = (part->triangle_buffer.type == _triangle_buffer_type_precompiled_strip) ? 1 : 3;

		for (i = 0; i + 2 < index_count; i += step_i)
		{
			unsigned short a = indices[i];
			unsigned short b = indices[i + 1];
			unsigned short c = indices[i + 2];

			if (a == b || b == c || a == c ||
				a >= (unsigned short)orig_vcount ||
				b >= (unsigned short)orig_vcount ||
				c >= (unsigned short)orig_vcount)
			{
				continue;
			}
			if (part->triangle_buffer.type == _triangle_buffer_type_precompiled_strip && (i & 1))
			{
				unsigned short swap = b;

				b = c;
				c = swap;
			}
			orig_tris[orig_tcount * 3 + 0] = a;
			orig_tris[orig_tcount * 3 + 1] = b;
			orig_tris[orig_tcount * 3 + 2] = c;
			orig_tcount++;
		}
	}

	IDirect3DVertexBuffer8_Unlock((IDirect3DVertexBuffer8 *)part->vertex_buffer.hardware_format);
	IDirect3DIndexBuffer8_Unlock((IDirect3DIndexBuffer8 *)part->triangle_buffer.hardware_format);

	if (orig_tcount <= 0 || orig_tcount * 4L > MTESS_ROCK_MAX_TRIS)
		goto cleanup;

	in_pos = (float *)malloc((size_t)orig_vcount * 3UL * sizeof(float));
	in_uv = (float *)malloc((size_t)orig_vcount * 2UL * sizeof(float));
	in_nrm = (float *)malloc((size_t)orig_vcount * 3UL * sizeof(float));
	if (!in_pos || !in_uv || !in_nrm)
		goto cleanup;

	for (i = 0; i < orig_vcount; i++)
	{
		in_pos[i * 3 + 0] = (float)orig_verts[i].position.x;
		in_pos[i * 3 + 1] = (float)orig_verts[i].position.y;
		in_pos[i * 3 + 2] = (float)orig_verts[i].position.z;
		in_uv[i * 2 + 0] = (float)orig_verts[i].texcoord.x;
		in_uv[i * 2 + 1] = (float)orig_verts[i].texcoord.y;
		in_nrm[i * 3 + 0] = (float)orig_verts[i].normal.i;
		in_nrm[i * 3 + 1] = (float)orig_verts[i].normal.j;
		in_nrm[i * 3 + 2] = (float)orig_verts[i].normal.k;
	}

	if (!scenery_rock_refine_mesh(
			in_pos, in_uv, in_nrm, orig_vcount,
			orig_tris, orig_tcount,
			profile, MTESS_ROCK_MAX_LEVELS, MTESS_ROCK_MAX_TRIS,
			&ref_pos, &ref_nrm, &ref_uv, &ref_vcount,
			&ref_tris, &ref_tcount))
	{
		goto cleanup;
	}

	if (ref_vcount < 3 || ref_vcount >= UNSIGNED_SHORT_MAX || ref_tcount <= orig_tcount)
		goto cleanup;

	sub_verts = (struct model_vertex_uncompressed *)malloc((size_t)ref_vcount * sizeof(*sub_verts));
	acc_t = (real_vector3d *)calloc((size_t)ref_vcount, sizeof(*acc_t));
	acc_b = (real_vector3d *)calloc((size_t)ref_vcount, sizeof(*acc_b));
	if (!sub_verts || !acc_t || !acc_b)
		goto cleanup;

	/* Accumulate UV-aligned tangent & binormal directions across refined triangles */
	for (t = 0; t < ref_tcount; t++)
	{
		unsigned short i0 = ref_tris[t * 3 + 0];
		unsigned short i1 = ref_tris[t * 3 + 1];
		unsigned short i2 = ref_tris[t * 3 + 2];
		real e1x = ref_pos[i1 * 3 + 0] - ref_pos[i0 * 3 + 0];
		real e1y = ref_pos[i1 * 3 + 1] - ref_pos[i0 * 3 + 1];
		real e1z = ref_pos[i1 * 3 + 2] - ref_pos[i0 * 3 + 2];
		real e2x = ref_pos[i2 * 3 + 0] - ref_pos[i0 * 3 + 0];
		real e2y = ref_pos[i2 * 3 + 1] - ref_pos[i0 * 3 + 1];
		real e2z = ref_pos[i2 * 3 + 2] - ref_pos[i0 * 3 + 2];
		real du1 = ref_uv[i1 * 2 + 0] - ref_uv[i0 * 2 + 0];
		real dv1 = ref_uv[i1 * 2 + 1] - ref_uv[i0 * 2 + 1];
		real du2 = ref_uv[i2 * 2 + 0] - ref_uv[i0 * 2 + 0];
		real dv2 = ref_uv[i2 * 2 + 1] - ref_uv[i0 * 2 + 1];
		real det = du1 * dv2 - du2 * dv1;

		if (fabs((double)det) > 1e-12)
		{
			real s = (det >= 0.0f) ? 1.0f : -1.0f;
			real tx = (dv2 * e1x - dv1 * e2x) * s;
			real ty = (dv2 * e1y - dv1 * e2y) * s;
			real tz = (dv2 * e1z - dv1 * e2z) * s;
			real bx = (-du2 * e1x + du1 * e2x) * s;
			real by = (-du2 * e1y + du1 * e2y) * s;
			real bz = (-du2 * e1z + du1 * e2z) * s;

			acc_t[i0].i += tx; acc_t[i0].j += ty; acc_t[i0].k += tz;
			acc_t[i1].i += tx; acc_t[i1].j += ty; acc_t[i1].k += tz;
			acc_t[i2].i += tx; acc_t[i2].j += ty; acc_t[i2].k += tz;

			acc_b[i0].i += bx; acc_b[i0].j += by; acc_b[i0].k += bz;
			acc_b[i1].i += bx; acc_b[i1].j += by; acc_b[i1].k += bz;
			acc_b[i2].i += bx; acc_b[i2].j += by; acc_b[i2].k += bz;
		}
	}

	/* Assemble vertices with Gram-Schmidt orthonormal TBN & original node skinning */
	for (i = 0; i < ref_vcount; i++)
	{
		struct model_vertex_uncompressed *dst = &sub_verts[i];
		real_vector3d n, tv, bv, cross_nt;
		real dot_nt, hand;

		dst->position.x = ref_pos[i * 3 + 0];
		dst->position.y = ref_pos[i * 3 + 1];
		dst->position.z = ref_pos[i * 3 + 2];

		n.i = ref_nrm[i * 3 + 0];
		n.j = ref_nrm[i * 3 + 1];
		n.k = ref_nrm[i * 3 + 2];
		vec3_ensure_unit(&n, 0.0f, 0.0f, 1.0f);

		tv = acc_t[i];
		dot_nt = vec3_dot(&n, &tv);
		tv.i -= n.i * dot_nt;
		tv.j -= n.j * dot_nt;
		tv.k -= n.k * dot_nt;
		if (vec3_normalize(&tv) <= 1e-6f)
		{
			real_vector3d ref;

			ref.i = (fabs((double)n.i) < 0.9) ? 1.0f : 0.0f;
			ref.j = (fabs((double)n.i) < 0.9) ? 0.0f : 1.0f;
			ref.k = 0.0f;
			vec3_cross(&n, &ref, &tv);
			vec3_ensure_unit(&tv, 1.0f, 0.0f, 0.0f);
		}

		vec3_cross(&n, &tv, &cross_nt);
		hand = (vec3_dot(&cross_nt, &acc_b[i]) < 0.0f) ? -1.0f : 1.0f;
		bv.i = cross_nt.i * hand;
		bv.j = cross_nt.j * hand;
		bv.k = cross_nt.k * hand;
		vec3_ensure_unit(&bv, 0.0f, 1.0f, 0.0f);

		dst->normal = n;
		dst->tangent = tv;
		dst->binormal = bv;
		dst->texcoord.x = ref_uv[i * 2 + 0];
		dst->texcoord.y = ref_uv[i * 2 + 1];
		dst->nodes[0] = orig_verts[0].nodes[0];
		dst->nodes[1] = orig_verts[0].nodes[0];
		dst->node_weights[0] = 1.0f;
		dst->node_weights[1] = 0.0f;
	}

	if (orig_vtype == _rasterizer_vertex_type_model_compressed)
		vb_bytes = (unsigned long)ref_vcount * (unsigned long)sizeof(struct model_vertex_compressed);
	else
		vb_bytes = (unsigned long)ref_vcount * (unsigned long)sizeof(struct model_vertex_uncompressed);
	ib_bytes = (unsigned long)ref_tcount * 3UL * (unsigned long)sizeof(unsigned short);

	vb_mem = geometry_mem_alloc(vb_bytes, &vb_contiguous);
	ib_mem = geometry_mem_alloc(ib_bytes, &ib_contiguous);
	if (!vb_mem || !ib_mem)
		goto cleanup;

	if (orig_vtype == _rasterizer_vertex_type_model_compressed)
	{
		rasterizer_geometry_compress_vertices(
			_rasterizer_vertex_type_model_uncompressed,
			ref_vcount,
			vb_mem,
			(long)vb_bytes,
			sub_verts,
			ref_vcount * (long)sizeof(struct model_vertex_uncompressed));
	}
	else
	{
		memcpy(vb_mem, sub_verts, (size_t)vb_bytes);
	}
	memcpy(ib_mem, ref_tris, (size_t)ib_bytes);

	snprintf(geo_name, sizeof(geo_name), "scenery_rock vb %ld", g_backup_count);
	d3d8_geometry_named(vb_mem, vb_bytes, geo_name);
	snprintf(geo_name, sizeof(geo_name), "scenery_rock ib %ld", g_backup_count);
	d3d8_geometry_named(ib_mem, ib_bytes, geo_name);

	if (!rasterizer_vertex_buffer_new(&new_vb, orig_vtype, ref_vcount, vb_mem, (long)vb_bytes) ||
		!rasterizer_triangle_buffer_new(&new_ib, _triangle_buffer_type_triangles, ref_tcount, ib_mem))
	{
		if (new_ib.hardware_format)
			rasterizer_triangle_buffer_delete(&new_ib);
		if (new_vb.hardware_format)
			rasterizer_vertex_buffer_delete(&new_vb);
		goto cleanup;
	}

	{
		struct mtess_backup *b = &g_backups[g_backup_count++];

		b->part = part;
		b->orig_vertex_buffer = part->vertex_buffer;
		b->orig_triangle_buffer = part->triangle_buffer;
		b->vb_mem = vb_mem;
		b->vb_contiguous = vb_contiguous;
		b->ib_mem = ib_mem;
		b->ib_contiguous = ib_contiguous;

		part->vertex_buffer = new_vb;
		part->triangle_buffer = new_ib;
	}

	vb_mem = NULL;
	ib_mem = NULL;
	*out_old_tris = orig_tcount;
	*out_new_tris = ref_tcount;
	ok = TRUE;

cleanup:
	if (vb_mem)
	{
		d3d8_geometry_unnamed(vb_mem);
		geometry_mem_free(vb_mem, vb_contiguous);
	}
	if (ib_mem)
	{
		d3d8_geometry_unnamed(ib_mem);
		geometry_mem_free(ib_mem, ib_contiguous);
	}
	safe_free(acc_b);
	safe_free(acc_t);
	safe_free(sub_verts);
	safe_free(ref_tris);
	safe_free(ref_uv);
	safe_free(ref_nrm);
	safe_free(ref_pos);
	safe_free(in_nrm);
	safe_free(in_uv);
	safe_free(in_pos);
	safe_free(orig_tris);
	safe_free(orig_verts);
	return ok;
}

/* ---------- Frag Grenade R2 Map-Load Geometry Reconstruction ---------- */

static boolean frag_unpack_part_geometry(
	struct mtess_model_geometry_part *part,
	float **out_pos,
	long *out_vcount,
	unsigned short **out_tris,
	long *out_tcount,
	short out_nodes[2],
	real out_weights[2])
{
	short orig_vtype = part->vertex_buffer.type;
	long orig_vcount = part->vertex_buffer.count;
	long index_count;
	byte *locked_vb = NULL;
	byte *locked_ib = NULL;
	float *pos = NULL;
	unsigned short *tris = NULL;
	long tcount = 0;
	long i;

	if (orig_vtype != _rasterizer_vertex_type_model_compressed &&
		orig_vtype != _rasterizer_vertex_type_model_uncompressed)
	{
		return FALSE;
	}
	if (orig_vcount < 3 || orig_vcount >= UNSIGNED_SHORT_MAX)
		return FALSE;
	if (part->triangle_buffer.type == _triangle_buffer_type_precompiled_strip)
		index_count = part->triangle_buffer.count + 2;
	else if (part->triangle_buffer.type == _triangle_buffer_type_triangles)
		index_count = part->triangle_buffer.count * 3;
	else
		return FALSE;
	if (index_count < 3 || index_count > 65536)
		return FALSE;

	IDirect3DVertexBuffer8_Lock((IDirect3DVertexBuffer8 *)part->vertex_buffer.hardware_format,
		0, 0, &locked_vb, D3DLOCK_READONLY);
	IDirect3DIndexBuffer8_Lock((IDirect3DIndexBuffer8 *)part->triangle_buffer.hardware_format,
		0, 0, &locked_ib, D3DLOCK_READONLY);
	if (!locked_vb || !locked_ib)
	{
		if (locked_vb)
			IDirect3DVertexBuffer8_Unlock((IDirect3DVertexBuffer8 *)part->vertex_buffer.hardware_format);
		if (locked_ib)
			IDirect3DIndexBuffer8_Unlock((IDirect3DIndexBuffer8 *)part->triangle_buffer.hardware_format);
		return FALSE;
	}

	pos = (float *)malloc((size_t)orig_vcount * 3UL * sizeof(float));
	tris = (unsigned short *)malloc((size_t)part->triangle_buffer.count * 3UL * sizeof(unsigned short));
	if (!pos || !tris)
	{
		IDirect3DVertexBuffer8_Unlock((IDirect3DVertexBuffer8 *)part->vertex_buffer.hardware_format);
		IDirect3DIndexBuffer8_Unlock((IDirect3DIndexBuffer8 *)part->triangle_buffer.hardware_format);
		safe_free(pos);
		safe_free(tris);
		return FALSE;
	}

	if (orig_vtype == _rasterizer_vertex_type_model_compressed)
	{
		struct model_vertex_compressed const *src = (struct model_vertex_compressed const *)locked_vb;

		for (i = 0; i < orig_vcount; i++)
		{
			pos[i * 3 + 0] = (float)src[i].position.x;
			pos[i * 3 + 1] = (float)src[i].position.y;
			pos[i * 3 + 2] = (float)src[i].position.z;
		}
		out_nodes[0] = (short)(src[0].nodes[0] / 3);
		out_nodes[1] = out_nodes[0];
		out_weights[0] = 1.0f;
		out_weights[1] = 0.0f;
	}
	else
	{
		struct model_vertex_uncompressed const *src = (struct model_vertex_uncompressed const *)locked_vb;

		for (i = 0; i < orig_vcount; i++)
		{
			pos[i * 3 + 0] = (float)src[i].position.x;
			pos[i * 3 + 1] = (float)src[i].position.y;
			pos[i * 3 + 2] = (float)src[i].position.z;
		}
		out_nodes[0] = src[0].nodes[0];
		out_nodes[1] = out_nodes[0];
		out_weights[0] = 1.0f;
		out_weights[1] = 0.0f;
	}

	{
		unsigned short const *indices = (unsigned short const *)locked_ib;
		long step_i = (part->triangle_buffer.type == _triangle_buffer_type_precompiled_strip) ? 1 : 3;

		for (i = 0; i + 2 < index_count; i += step_i)
		{
			unsigned short a = indices[i];
			unsigned short b = indices[i + 1];
			unsigned short c = indices[i + 2];

			if (a == b || b == c || a == c ||
				a >= (unsigned short)orig_vcount ||
				b >= (unsigned short)orig_vcount ||
				c >= (unsigned short)orig_vcount)
			{
				continue;
			}
			if (part->triangle_buffer.type == _triangle_buffer_type_precompiled_strip && (i & 1))
			{
				unsigned short swap = b;

				b = c;
				c = swap;
			}
			tris[tcount * 3 + 0] = a;
			tris[tcount * 3 + 1] = b;
			tris[tcount * 3 + 2] = c;
			tcount++;
		}
	}

	IDirect3DVertexBuffer8_Unlock((IDirect3DVertexBuffer8 *)part->vertex_buffer.hardware_format);
	IDirect3DIndexBuffer8_Unlock((IDirect3DIndexBuffer8 *)part->triangle_buffer.hardware_format);

	if (tcount <= 0)
	{
		safe_free(pos);
		safe_free(tris);
		return FALSE;
	}

	*out_pos = pos;
	*out_vcount = orig_vcount;
	*out_tris = tris;
	*out_tcount = tcount;
	return TRUE;
}

static boolean frag_upload_part_mesh(
	struct mtess_model_geometry_part *part,
	const float *ref_pos,
	const float *ref_nrm,
	const float *ref_uv,
	long ref_vcount,
	const unsigned short *ref_tris,
	long ref_tcount,
	short const nodes[2],
	real const weights[2],
	char const *tag_label)
{
	short orig_vtype = part->vertex_buffer.type;
	struct model_vertex_uncompressed *sub_verts = NULL;
	real_vector3d *acc_t = NULL;
	real_vector3d *acc_b = NULL;
	unsigned long vb_bytes = 0, ib_bytes = 0;
	void *vb_mem = NULL;
	void *ib_mem = NULL;
	boolean vb_contiguous = FALSE;
	boolean ib_contiguous = FALSE;
	struct vertex_buffer new_vb;
	struct triangle_buffer new_ib;
	char geo_name[64];
	long i, t;
	boolean ok = FALSE;

	memset(&new_vb, 0, sizeof(new_vb));
	memset(&new_ib, 0, sizeof(new_ib));

	if (g_backup_count >= MTESS_MAX_BACKUPS || ref_vcount < 3 || ref_vcount >= UNSIGNED_SHORT_MAX || ref_tcount < 1)
		return FALSE;

	sub_verts = (struct model_vertex_uncompressed *)malloc((size_t)ref_vcount * sizeof(*sub_verts));
	acc_t = (real_vector3d *)calloc((size_t)ref_vcount, sizeof(*acc_t));
	acc_b = (real_vector3d *)calloc((size_t)ref_vcount, sizeof(*acc_b));
	if (!sub_verts || !acc_t || !acc_b)
		goto cleanup;

	/* Accumulate UV-aligned tangent & binormal directions across triangles */
	for (t = 0; t < ref_tcount; t++)
	{
		unsigned short i0 = ref_tris[t * 3 + 0];
		unsigned short i1 = ref_tris[t * 3 + 1];
		unsigned short i2 = ref_tris[t * 3 + 2];
		real e1x = ref_pos[i1 * 3 + 0] - ref_pos[i0 * 3 + 0];
		real e1y = ref_pos[i1 * 3 + 1] - ref_pos[i0 * 3 + 1];
		real e1z = ref_pos[i1 * 3 + 2] - ref_pos[i0 * 3 + 2];
		real e2x = ref_pos[i2 * 3 + 0] - ref_pos[i0 * 3 + 0];
		real e2y = ref_pos[i2 * 3 + 1] - ref_pos[i0 * 3 + 1];
		real e2z = ref_pos[i2 * 3 + 2] - ref_pos[i0 * 3 + 2];
		real du1 = ref_uv[i1 * 2 + 0] - ref_uv[i0 * 2 + 0];
		real dv1 = ref_uv[i1 * 2 + 1] - ref_uv[i0 * 2 + 1];
		real du2 = ref_uv[i2 * 2 + 0] - ref_uv[i0 * 2 + 0];
		real dv2 = ref_uv[i2 * 2 + 1] - ref_uv[i0 * 2 + 1];
		real det = du1 * dv2 - du2 * dv1;

		if (fabs((double)det) > 1e-12)
		{
			real s = (det >= 0.0f) ? 1.0f : -1.0f;
			real tx = (dv2 * e1x - dv1 * e2x) * s;
			real ty = (dv2 * e1y - dv1 * e2y) * s;
			real tz = (dv2 * e1z - dv1 * e2z) * s;
			real bx = (-du2 * e1x + du1 * e2x) * s;
			real by = (-du2 * e1y + du1 * e2y) * s;
			real bz = (-du2 * e1z + du1 * e2z) * s;

			acc_t[i0].i += tx; acc_t[i0].j += ty; acc_t[i0].k += tz;
			acc_t[i1].i += tx; acc_t[i1].j += ty; acc_t[i1].k += tz;
			acc_t[i2].i += tx; acc_t[i2].j += ty; acc_t[i2].k += tz;

			acc_b[i0].i += bx; acc_b[i0].j += by; acc_b[i0].k += bz;
			acc_b[i1].i += bx; acc_b[i1].j += by; acc_b[i1].k += bz;
			acc_b[i2].i += bx; acc_b[i2].j += by; acc_b[i2].k += bz;
		}
	}

	for (i = 0; i < ref_vcount; i++)
	{
		struct model_vertex_uncompressed *dst = &sub_verts[i];
		real_vector3d n, tv, bv, cross_nt;
		real dot_nt, hand;

		dst->position.x = ref_pos[i * 3 + 0];
		dst->position.y = ref_pos[i * 3 + 1];
		dst->position.z = ref_pos[i * 3 + 2];

		n.i = ref_nrm[i * 3 + 0];
		n.j = ref_nrm[i * 3 + 1];
		n.k = ref_nrm[i * 3 + 2];
		vec3_ensure_unit(&n, 0.0f, 0.0f, 1.0f);

		tv = acc_t[i];
		dot_nt = vec3_dot(&n, &tv);
		tv.i -= n.i * dot_nt;
		tv.j -= n.j * dot_nt;
		tv.k -= n.k * dot_nt;
		if (vec3_normalize(&tv) <= 1e-6f)
		{
			real_vector3d ref;

			ref.i = (fabs((double)n.i) < 0.9) ? 1.0f : 0.0f;
			ref.j = (fabs((double)n.i) < 0.9) ? 0.0f : 1.0f;
			ref.k = 0.0f;
			vec3_cross(&n, &ref, &tv);
			vec3_ensure_unit(&tv, 1.0f, 0.0f, 0.0f);
		}

		vec3_cross(&n, &tv, &cross_nt);
		hand = (vec3_dot(&cross_nt, &acc_b[i]) < 0.0f) ? -1.0f : 1.0f;
		bv.i = cross_nt.i * hand;
		bv.j = cross_nt.j * hand;
		bv.k = cross_nt.k * hand;
		vec3_ensure_unit(&bv, 0.0f, 1.0f, 0.0f);

		dst->normal = n;
		dst->tangent = tv;
		dst->binormal = bv;
		dst->texcoord.x = ref_uv[i * 2 + 0];
		dst->texcoord.y = ref_uv[i * 2 + 1];
		dst->nodes[0] = nodes[0];
		dst->nodes[1] = nodes[1];
		dst->node_weights[0] = weights[0];
		dst->node_weights[1] = weights[1];
	}

	if (orig_vtype == _rasterizer_vertex_type_model_compressed)
		vb_bytes = (unsigned long)ref_vcount * (unsigned long)sizeof(struct model_vertex_compressed);
	else
		vb_bytes = (unsigned long)ref_vcount * (unsigned long)sizeof(struct model_vertex_uncompressed);
	ib_bytes = (unsigned long)ref_tcount * 3UL * (unsigned long)sizeof(unsigned short);

	vb_mem = geometry_mem_alloc(vb_bytes, &vb_contiguous);
	ib_mem = geometry_mem_alloc(ib_bytes, &ib_contiguous);
	if (!vb_mem || !ib_mem)
		goto cleanup;

	if (orig_vtype == _rasterizer_vertex_type_model_compressed)
	{
		rasterizer_geometry_compress_vertices(
			_rasterizer_vertex_type_model_uncompressed,
			ref_vcount,
			vb_mem,
			(long)vb_bytes,
			sub_verts,
			ref_vcount * (long)sizeof(struct model_vertex_uncompressed));
	}
	else
	{
		memcpy(vb_mem, sub_verts, (size_t)vb_bytes);
	}
	memcpy(ib_mem, ref_tris, (size_t)ib_bytes);

	snprintf(geo_name, sizeof(geo_name), "%s vb %ld", tag_label, g_backup_count);
	d3d8_geometry_named(vb_mem, vb_bytes, geo_name);
	snprintf(geo_name, sizeof(geo_name), "%s ib %ld", tag_label, g_backup_count);
	d3d8_geometry_named(ib_mem, ib_bytes, geo_name);

	if (!rasterizer_vertex_buffer_new(&new_vb, orig_vtype, ref_vcount, vb_mem, (long)vb_bytes) ||
		!rasterizer_triangle_buffer_new(&new_ib, _triangle_buffer_type_triangles, ref_tcount, ib_mem))
	{
		if (new_ib.hardware_format)
			rasterizer_triangle_buffer_delete(&new_ib);
		if (new_vb.hardware_format)
			rasterizer_vertex_buffer_delete(&new_vb);
		goto cleanup;
	}

	{
		struct mtess_backup *b = &g_backups[g_backup_count++];

		b->part = part;
		b->orig_vertex_buffer = part->vertex_buffer;
		b->orig_triangle_buffer = part->triangle_buffer;
		b->vb_mem = vb_mem;
		b->vb_contiguous = vb_contiguous;
		b->ib_mem = ib_mem;
		b->ib_contiguous = ib_contiguous;

		part->vertex_buffer = new_vb;
		part->triangle_buffer = new_ib;
	}

	vb_mem = NULL;
	ib_mem = NULL;
	ok = TRUE;

cleanup:
	if (vb_mem)
	{
		d3d8_geometry_unnamed(vb_mem);
		geometry_mem_free(vb_mem, vb_contiguous);
	}
	if (ib_mem)
	{
		d3d8_geometry_unnamed(ib_mem);
		geometry_mem_free(ib_mem, ib_contiguous);
	}
	safe_free(acc_b);
	safe_free(acc_t);
	safe_free(sub_verts);
	return ok;
}

static boolean process_frag_grenade_part(
	struct mtess_model_geometry_part *part,
	int frag_role,
	long lod_slot,
	const float *lod0_upper_pos,
	long lod0_upper_vcount,
	const unsigned short *lod0_upper_tris,
	long lod0_upper_tcount,
	long *out_old_tris,
	long *out_new_tris)
{
	float *in_pos = NULL;
	unsigned short *in_tris = NULL;
	long in_vcount = 0, in_tcount = 0;
	short nodes[2];
	real weights[2];
	float *ref_pos = NULL;
	float *ref_nrm = NULL;
	float *ref_uv = NULL;
	unsigned short *ref_tris = NULL;
	long ref_vcount = 0, ref_tcount = 0;
	boolean ok = FALSE;

	if (!frag_unpack_part_geometry(part, &in_pos, &in_vcount, &in_tris, &in_tcount, nodes, weights))
		return FALSE;

	if (frag_role == _mtess_frag_role_body)
	{
		int n_lon = (lod_slot >= 4) ? 60 : 32;
		int n_lat_main = (lod_slot >= 4) ? 30 : 16;
		int n_lat_seam = (lod_slot >= 4) ? 10 : 6;

		if (!scenery_frag_check_body_bounds(in_pos, in_vcount))
			goto cleanup;
		if (!scenery_frag_build_sphere(n_lon, n_lat_main, n_lat_seam,
				&ref_pos, &ref_nrm, &ref_uv, &ref_vcount, &ref_tris, &ref_tcount))
		{
			goto cleanup;
		}
		ok = frag_upload_part_mesh(part, ref_pos, ref_nrm, ref_uv, ref_vcount,
			ref_tris, ref_tcount, nodes, weights, "scenery_frag body");
	}
	else if (frag_role == _mtess_frag_role_upper)
	{
		int levels = (lod_slot >= 4) ? 3 : 2;
		const float *src_pos = (lod_slot < 4 && lod0_upper_pos && lod0_upper_vcount > 0) ? lod0_upper_pos : in_pos;
		long src_vcount = (lod_slot < 4 && lod0_upper_pos && lod0_upper_vcount > 0) ? lod0_upper_vcount : in_vcount;
		const unsigned short *src_tris = (lod_slot < 4 && lod0_upper_tris && lod0_upper_tcount > 0) ? lod0_upper_tris : in_tris;
		long src_tcount = (lod_slot < 4 && lod0_upper_tris && lod0_upper_tcount > 0) ? lod0_upper_tcount : in_tcount;

		if (!scenery_frag_build_upper(src_pos, src_vcount, src_tris, src_tcount, levels,
				&ref_pos, &ref_nrm, &ref_uv, &ref_vcount, &ref_tris, &ref_tcount))
		{
			goto cleanup;
		}
		ok = frag_upload_part_mesh(part, ref_pos, ref_nrm, ref_uv, ref_vcount,
			ref_tris, ref_tcount, nodes, weights, "scenery_frag upper");
	}
	else if (frag_role == _mtess_frag_role_decal)
	{
		/* Suppress the redundant 8-tri floating decal quad by collapsing it to
		 * a single zero-area degenerate triangle at the grenade center so BOTH
		 * raster Mode 0 and RT BLAS / Mode 1-2 skip it with zero z-fighting. */
		static const float deg_pos[9] =
		{
			-0.00735f, 0.0091f, -0.00395f,
			-0.00735f, 0.0091f, -0.00395f,
			-0.00735f, 0.0091f, -0.00395f
		};
		static const float deg_nrm[9] =
		{
			0.0f, 0.0f, 1.0f,
			0.0f, 0.0f, 1.0f,
			0.0f, 0.0f, 1.0f
		};
		static const float deg_uv[6] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
		static const unsigned short deg_tris[3] = { 0, 0, 0 };

		ref_vcount = 3;
		ref_tcount = 1;
		if (!scenery_frag_check_body_bounds(in_pos, in_vcount))
			goto cleanup;
		ok = frag_upload_part_mesh(part, deg_pos, deg_nrm, deg_uv, ref_vcount,
			deg_tris, ref_tcount, nodes, weights, "scenery_frag decal");
	}

	if (ok)
	{
		*out_old_tris = in_tcount;
		*out_new_tris = (frag_role == _mtess_frag_role_decal) ? 0 : ref_tcount;
	}

cleanup:
	safe_free(ref_tris);
	safe_free(ref_uv);
	safe_free(ref_nrm);
	safe_free(ref_pos);
	safe_free(in_tris);
	safe_free(in_pos);
	return ok;
}

/* ---------- Scenery Flora (Fern/Tree/Shrub/Stump) Runtime Refinement ---------- */

static boolean process_scenery_flora_part(
	struct mtess_model_geometry_part *part,
	int species,
	int part_role,
	float uv_scale_u,
	float uv_scale_v,
	long *out_old_tris,
	long *out_new_tris)
{
	short orig_vtype = part->vertex_buffer.type;
	long orig_vcount = part->vertex_buffer.count;
	long index_count;
	byte *locked_vb = NULL;
	byte *locked_ib = NULL;
	struct model_vertex_uncompressed *orig_verts = NULL;
	unsigned short *orig_tris = NULL;
	long orig_tcount = 0;
	float *in_pos = NULL;
	float *in_uv = NULL;
	float *in_nrm = NULL;
	float *ref_pos = NULL;
	float *ref_nrm = NULL;
	float *ref_uv = NULL;
	unsigned short *ref_tris = NULL;
	long *ref_src_vert = NULL;
	long ref_vcount = 0, ref_tcount = 0;
	struct model_vertex_uncompressed *sub_verts = NULL;
	real_vector3d *acc_t = NULL;
	real_vector3d *acc_b = NULL;
	unsigned long vb_bytes = 0, ib_bytes = 0;
	void *vb_mem = NULL;
	void *ib_mem = NULL;
	boolean vb_contiguous = FALSE;
	boolean ib_contiguous = FALSE;
	struct vertex_buffer new_vb;
	struct triangle_buffer new_ib;
	char geo_name[64];
	long i, t;
	boolean ok = FALSE;

	memset(&new_vb, 0, sizeof(new_vb));
	memset(&new_ib, 0, sizeof(new_ib));

	if (g_backup_count >= MTESS_MAX_BACKUPS)
		return FALSE;

	if (orig_vtype != _rasterizer_vertex_type_model_compressed &&
		orig_vtype != _rasterizer_vertex_type_model_uncompressed)
	{
		return FALSE;
	}

	if (orig_vcount < 3 || orig_vcount >= UNSIGNED_SHORT_MAX)
		return FALSE;

	if (part->triangle_buffer.type == _triangle_buffer_type_precompiled_strip)
		index_count = part->triangle_buffer.count + 2;
	else if (part->triangle_buffer.type == _triangle_buffer_type_triangles)
		index_count = part->triangle_buffer.count * 3;
	else
		return FALSE;

	if (index_count < 3 || index_count > 262144)
		return FALSE;

	IDirect3DVertexBuffer8_Lock((IDirect3DVertexBuffer8 *)part->vertex_buffer.hardware_format,
		0, 0, &locked_vb, D3DLOCK_READONLY);
	IDirect3DIndexBuffer8_Lock((IDirect3DIndexBuffer8 *)part->triangle_buffer.hardware_format,
		0, 0, &locked_ib, D3DLOCK_READONLY);
	if (!locked_vb || !locked_ib)
	{
		if (locked_vb)
			IDirect3DVertexBuffer8_Unlock((IDirect3DVertexBuffer8 *)part->vertex_buffer.hardware_format);
		if (locked_ib)
			IDirect3DIndexBuffer8_Unlock((IDirect3DIndexBuffer8 *)part->triangle_buffer.hardware_format);
		return FALSE;
	}

	orig_verts = (struct model_vertex_uncompressed *)malloc((size_t)orig_vcount * sizeof(*orig_verts));
	orig_tris = (unsigned short *)malloc((size_t)part->triangle_buffer.count * 3UL * sizeof(unsigned short));
	if (!orig_verts || !orig_tris)
	{
		IDirect3DVertexBuffer8_Unlock((IDirect3DVertexBuffer8 *)part->vertex_buffer.hardware_format);
		IDirect3DIndexBuffer8_Unlock((IDirect3DIndexBuffer8 *)part->triangle_buffer.hardware_format);
		goto cleanup;
	}

	if (orig_vtype == _rasterizer_vertex_type_model_compressed)
	{
		struct model_vertex_compressed const *src = (struct model_vertex_compressed const *)locked_vb;

		for (i = 0; i < orig_vcount; i++)
		{
			struct model_vertex_uncompressed *dst = &orig_verts[i];

			dst->position = src[i].position;
			if (!is_finite_real(dst->position.x) || !is_finite_real(dst->position.y) || !is_finite_real(dst->position.z))
			{
				dst->position.x = 0.0f;
				dst->position.y = 0.0f;
				dst->position.z = 0.0f;
			}
			dst->normal = uncompress_int32_to_real_vector3d(src[i].normal);
			dst->binormal = uncompress_int32_to_real_vector3d(src[i].binormal);
			dst->tangent = uncompress_int32_to_real_vector3d(src[i].tangent);
			vec3_ensure_unit(&dst->normal, 0.0f, 0.0f, 1.0f);
			vec3_ensure_unit(&dst->tangent, 1.0f, 0.0f, 0.0f);
			vec3_ensure_unit(&dst->binormal, 0.0f, 1.0f, 0.0f);
			dst->texcoord.x = ((real)src[i].texcoord.x * 2.0f + 1.0f) * (1.0f / 65535.0f);
			dst->texcoord.y = ((real)src[i].texcoord.y * 2.0f + 1.0f) * (1.0f / 65535.0f);
			dst->nodes[0] = (short)(src[i].nodes[0] / 3);
			dst->nodes[1] = (short)(src[i].nodes[1] / 3);
			dst->node_weights[0] = clamp01((real)src[i].node_weight * (1.0f / 32767.0f));
			dst->node_weights[1] = 1.0f - dst->node_weights[0];
		}
	}
	else
	{
		struct model_vertex_uncompressed const *src = (struct model_vertex_uncompressed const *)locked_vb;

		for (i = 0; i < orig_vcount; i++)
		{
			struct model_vertex_uncompressed *dst = &orig_verts[i];

			*dst = src[i];
			if (!is_finite_real(dst->position.x) || !is_finite_real(dst->position.y) || !is_finite_real(dst->position.z))
			{
				dst->position.x = 0.0f;
				dst->position.y = 0.0f;
				dst->position.z = 0.0f;
			}
			vec3_ensure_unit(&dst->normal, 0.0f, 0.0f, 1.0f);
			vec3_ensure_unit(&dst->tangent, 1.0f, 0.0f, 0.0f);
			vec3_ensure_unit(&dst->binormal, 0.0f, 1.0f, 0.0f);
			if (!is_finite_real(dst->texcoord.x)) dst->texcoord.x = 0.0f;
			if (!is_finite_real(dst->texcoord.y)) dst->texcoord.y = 0.0f;
		}
	}

	{
		unsigned short const *indices = (unsigned short const *)locked_ib;
		long step_i = (part->triangle_buffer.type == _triangle_buffer_type_precompiled_strip) ? 1 : 3;

		for (i = 0; i + 2 < index_count; i += step_i)
		{
			unsigned short a = indices[i];
			unsigned short b = indices[i + 1];
			unsigned short c = indices[i + 2];

			if (a == b || b == c || a == c ||
				a >= (unsigned short)orig_vcount ||
				b >= (unsigned short)orig_vcount ||
				c >= (unsigned short)orig_vcount)
			{
				continue;
			}
			if (part->triangle_buffer.type == _triangle_buffer_type_precompiled_strip && (i & 1))
			{
				unsigned short swap = b;

				b = c;
				c = swap;
			}
			orig_tris[orig_tcount * 3 + 0] = a;
			orig_tris[orig_tcount * 3 + 1] = b;
			orig_tris[orig_tcount * 3 + 2] = c;
			orig_tcount++;
		}
	}

	IDirect3DVertexBuffer8_Unlock((IDirect3DVertexBuffer8 *)part->vertex_buffer.hardware_format);
	IDirect3DIndexBuffer8_Unlock((IDirect3DIndexBuffer8 *)part->triangle_buffer.hardware_format);

	if (orig_tcount <= 0)
		goto cleanup;

	in_pos = (float *)malloc((size_t)orig_vcount * 3UL * sizeof(float));
	in_uv = (float *)malloc((size_t)orig_vcount * 2UL * sizeof(float));
	in_nrm = (float *)malloc((size_t)orig_vcount * 3UL * sizeof(float));
	if (!in_pos || !in_uv || !in_nrm)
		goto cleanup;

	for (i = 0; i < orig_vcount; i++)
	{
		in_pos[i * 3 + 0] = (float)orig_verts[i].position.x;
		in_pos[i * 3 + 1] = (float)orig_verts[i].position.y;
		in_pos[i * 3 + 2] = (float)orig_verts[i].position.z;
		in_uv[i * 2 + 0] = (float)orig_verts[i].texcoord.x;
		in_uv[i * 2 + 1] = (float)orig_verts[i].texcoord.y;
		in_nrm[i * 3 + 0] = (float)orig_verts[i].normal.i;
		in_nrm[i * 3 + 1] = (float)orig_verts[i].normal.j;
		in_nrm[i * 3 + 2] = (float)orig_verts[i].normal.k;
	}

	if (!scenery_flora_refine_part(
			in_pos, in_uv, in_nrm, orig_vcount,
			orig_tris, orig_tcount,
			species, part_role,
			uv_scale_u, uv_scale_v,
			6000L,
			&ref_pos, &ref_nrm, &ref_uv, &ref_vcount,
			&ref_tris, &ref_tcount, &ref_src_vert))
	{
		goto cleanup;
	}

	if (ref_vcount < 3 || ref_vcount >= UNSIGNED_SHORT_MAX || ref_tcount <= 0)
		goto cleanup;

	sub_verts = (struct model_vertex_uncompressed *)malloc((size_t)ref_vcount * sizeof(*sub_verts));
	acc_t = (real_vector3d *)calloc((size_t)ref_vcount, sizeof(*acc_t));
	acc_b = (real_vector3d *)calloc((size_t)ref_vcount, sizeof(*acc_b));
	if (!sub_verts || !acc_t || !acc_b)
		goto cleanup;

	for (t = 0; t < ref_tcount; t++)
	{
		unsigned short i0 = ref_tris[t * 3 + 0];
		unsigned short i1 = ref_tris[t * 3 + 1];
		unsigned short i2 = ref_tris[t * 3 + 2];
		real e1x = ref_pos[i1 * 3 + 0] - ref_pos[i0 * 3 + 0];
		real e1y = ref_pos[i1 * 3 + 1] - ref_pos[i0 * 3 + 1];
		real e1z = ref_pos[i1 * 3 + 2] - ref_pos[i0 * 3 + 2];
		real e2x = ref_pos[i2 * 3 + 0] - ref_pos[i0 * 3 + 0];
		real e2y = ref_pos[i2 * 3 + 1] - ref_pos[i0 * 3 + 1];
		real e2z = ref_pos[i2 * 3 + 2] - ref_pos[i0 * 3 + 2];
		real du1 = ref_uv[i1 * 2 + 0] - ref_uv[i0 * 2 + 0];
		real dv1 = ref_uv[i1 * 2 + 1] - ref_uv[i0 * 2 + 1];
		real du2 = ref_uv[i2 * 2 + 0] - ref_uv[i0 * 2 + 0];
		real dv2 = ref_uv[i2 * 2 + 1] - ref_uv[i0 * 2 + 1];
		real det = du1 * dv2 - du2 * dv1;

		if (fabs((double)det) > 1e-12)
		{
			real s = (det >= 0.0f) ? 1.0f : -1.0f;
			real tx = (dv2 * e1x - dv1 * e2x) * s;
			real ty = (dv2 * e1y - dv1 * e2y) * s;
			real tz = (dv2 * e1z - dv1 * e2z) * s;
			real bx = (-du2 * e1x + du1 * e2x) * s;
			real by = (-du2 * e1y + du1 * e2y) * s;
			real bz = (-du2 * e1z + du1 * e2z) * s;

			acc_t[i0].i += tx; acc_t[i0].j += ty; acc_t[i0].k += tz;
			acc_t[i1].i += tx; acc_t[i1].j += ty; acc_t[i1].k += tz;
			acc_t[i2].i += tx; acc_t[i2].j += ty; acc_t[i2].k += tz;

			acc_b[i0].i += bx; acc_b[i0].j += by; acc_b[i0].k += bz;
			acc_b[i1].i += bx; acc_b[i1].j += by; acc_b[i1].k += bz;
			acc_b[i2].i += bx; acc_b[i2].j += by; acc_b[i2].k += bz;
		}
	}

	for (i = 0; i < ref_vcount; i++)
	{
		struct model_vertex_uncompressed *dst = &sub_verts[i];
		real_vector3d n, tv, bv, cross_nt;
		real dot_nt, hand;
		long sv = (ref_src_vert && ref_src_vert[i] >= 0 && ref_src_vert[i] < orig_vcount)
			? ref_src_vert[i] : 0;

		dst->position.x = ref_pos[i * 3 + 0];
		dst->position.y = ref_pos[i * 3 + 1];
		dst->position.z = ref_pos[i * 3 + 2];

		n.i = ref_nrm[i * 3 + 0];
		n.j = ref_nrm[i * 3 + 1];
		n.k = ref_nrm[i * 3 + 2];
		vec3_ensure_unit(&n, 0.0f, 0.0f, 1.0f);

		tv = acc_t[i];
		dot_nt = vec3_dot(&n, &tv);
		tv.i -= n.i * dot_nt;
		tv.j -= n.j * dot_nt;
		tv.k -= n.k * dot_nt;
		if (vec3_normalize(&tv) <= 1e-6f)
		{
			real_vector3d ref;

			ref.i = (fabs((double)n.i) < 0.9) ? 1.0f : 0.0f;
			ref.j = (fabs((double)n.i) < 0.9) ? 0.0f : 1.0f;
			ref.k = 0.0f;
			vec3_cross(&n, &ref, &tv);
			vec3_ensure_unit(&tv, 1.0f, 0.0f, 0.0f);
		}

		vec3_cross(&n, &tv, &cross_nt);
		hand = (vec3_dot(&cross_nt, &acc_b[i]) < 0.0f) ? -1.0f : 1.0f;
		bv.i = cross_nt.i * hand;
		bv.j = cross_nt.j * hand;
		bv.k = cross_nt.k * hand;
		vec3_ensure_unit(&bv, 0.0f, 1.0f, 0.0f);

		dst->normal = n;
		dst->tangent = tv;
		dst->binormal = bv;
		dst->texcoord.x = ref_uv[i * 2 + 0];
		dst->texcoord.y = ref_uv[i * 2 + 1];
		dst->nodes[0] = orig_verts[sv].nodes[0];
		dst->nodes[1] = orig_verts[sv].nodes[1];
		dst->node_weights[0] = orig_verts[sv].node_weights[0];
		dst->node_weights[1] = orig_verts[sv].node_weights[1];
	}

	if (orig_vtype == _rasterizer_vertex_type_model_compressed)
		vb_bytes = (unsigned long)ref_vcount * (unsigned long)sizeof(struct model_vertex_compressed);
	else
		vb_bytes = (unsigned long)ref_vcount * (unsigned long)sizeof(struct model_vertex_uncompressed);
	ib_bytes = (unsigned long)ref_tcount * 3UL * (unsigned long)sizeof(unsigned short);

	vb_mem = geometry_mem_alloc(vb_bytes, &vb_contiguous);
	ib_mem = geometry_mem_alloc(ib_bytes, &ib_contiguous);
	if (!vb_mem || !ib_mem)
		goto cleanup;

	if (orig_vtype == _rasterizer_vertex_type_model_compressed)
	{
		rasterizer_geometry_compress_vertices(
			_rasterizer_vertex_type_model_uncompressed,
			ref_vcount,
			vb_mem,
			(long)vb_bytes,
			sub_verts,
			ref_vcount * (long)sizeof(struct model_vertex_uncompressed));
	}
	else
	{
		memcpy(vb_mem, sub_verts, (size_t)vb_bytes);
	}
	memcpy(ib_mem, ref_tris, (size_t)ib_bytes);

	snprintf(geo_name, sizeof(geo_name), "scenery_flora vb %ld", g_backup_count);
	d3d8_geometry_named(vb_mem, vb_bytes, geo_name);
	snprintf(geo_name, sizeof(geo_name), "scenery_flora ib %ld", g_backup_count);
	d3d8_geometry_named(ib_mem, ib_bytes, geo_name);

	if (!rasterizer_vertex_buffer_new(&new_vb, orig_vtype, ref_vcount, vb_mem, (long)vb_bytes) ||
		!rasterizer_triangle_buffer_new(&new_ib, _triangle_buffer_type_triangles, ref_tcount, ib_mem))
	{
		if (new_ib.hardware_format)
			rasterizer_triangle_buffer_delete(&new_ib);
		if (new_vb.hardware_format)
			rasterizer_vertex_buffer_delete(&new_vb);
		goto cleanup;
	}

	{
		struct mtess_backup *b = &g_backups[g_backup_count++];

		b->part = part;
		b->orig_vertex_buffer = part->vertex_buffer;
		b->orig_triangle_buffer = part->triangle_buffer;
		b->vb_mem = vb_mem;
		b->vb_contiguous = vb_contiguous;
		b->ib_mem = ib_mem;
		b->ib_contiguous = ib_contiguous;

		part->vertex_buffer = new_vb;
		part->triangle_buffer = new_ib;
	}

	vb_mem = NULL;
	ib_mem = NULL;
	if (out_old_tris)
		*out_old_tris = orig_tcount;
	if (out_new_tris)
		*out_new_tris = ref_tcount;
	ok = TRUE;

cleanup:
	if (vb_mem)
	{
		d3d8_geometry_unnamed(vb_mem);
		geometry_mem_free(vb_mem, vb_contiguous);
	}
	if (ib_mem)
	{
		d3d8_geometry_unnamed(ib_mem);
		geometry_mem_free(ib_mem, ib_contiguous);
	}
	safe_free(acc_b);
	safe_free(acc_t);
	safe_free(sub_verts);
	safe_free(ref_src_vert);
	safe_free(ref_tris);
	safe_free(ref_uv);
	safe_free(ref_nrm);
	safe_free(ref_pos);
	safe_free(in_nrm);
	safe_free(in_uv);
	safe_free(in_pos);
	safe_free(orig_tris);
	safe_free(orig_verts);
	return ok;
}

static boolean mtess_unpack_part_uncompressed(
	struct mtess_model_geometry_part const *part,
	struct model_vertex_uncompressed **out_verts,
	long *out_vcount,
	unsigned short **out_tris,
	long *out_tcount,
	short *out_vtype)
{
	short orig_vtype;
	long orig_vcount, orig_tcount = 0, index_count, i;
	byte *locked_vb = NULL, *locked_ib = NULL;
	struct model_vertex_uncompressed *orig_verts = NULL;
	unsigned short *orig_tris = NULL;

	if (!part || !out_verts || !out_vcount || !out_tris || !out_tcount || !out_vtype)
		return FALSE;
	orig_vtype = part->vertex_buffer.type;
	orig_vcount = part->vertex_buffer.count;
	if ((orig_vtype != _rasterizer_vertex_type_model_compressed &&
		 orig_vtype != _rasterizer_vertex_type_model_uncompressed) ||
		orig_vcount < 3 || orig_vcount >= UNSIGNED_SHORT_MAX)
	{
		return FALSE;
	}
	if (part->triangle_buffer.type == _triangle_buffer_type_precompiled_strip)
		index_count = part->triangle_buffer.count + 2;
	else if (part->triangle_buffer.type == _triangle_buffer_type_triangles)
		index_count = part->triangle_buffer.count * 3;
	else
		return FALSE;
	if (index_count < 3 || index_count > 262144)
		return FALSE;

	IDirect3DVertexBuffer8_Lock((IDirect3DVertexBuffer8 *)part->vertex_buffer.hardware_format,
		0, 0, &locked_vb, D3DLOCK_READONLY);
	IDirect3DIndexBuffer8_Lock((IDirect3DIndexBuffer8 *)part->triangle_buffer.hardware_format,
		0, 0, &locked_ib, D3DLOCK_READONLY);
	if (!locked_vb || !locked_ib)
	{
		if (locked_vb)
			IDirect3DVertexBuffer8_Unlock((IDirect3DVertexBuffer8 *)part->vertex_buffer.hardware_format);
		if (locked_ib)
			IDirect3DIndexBuffer8_Unlock((IDirect3DIndexBuffer8 *)part->triangle_buffer.hardware_format);
		return FALSE;
	}

	orig_verts = (struct model_vertex_uncompressed *)malloc((size_t)orig_vcount * sizeof(*orig_verts));
	orig_tris = (unsigned short *)malloc((size_t)part->triangle_buffer.count * 3UL * sizeof(unsigned short));
	if (!orig_verts || !orig_tris)
	{
		IDirect3DVertexBuffer8_Unlock((IDirect3DVertexBuffer8 *)part->vertex_buffer.hardware_format);
		IDirect3DIndexBuffer8_Unlock((IDirect3DIndexBuffer8 *)part->triangle_buffer.hardware_format);
		safe_free(orig_tris);
		safe_free(orig_verts);
		return FALSE;
	}

	if (orig_vtype == _rasterizer_vertex_type_model_compressed)
	{
		struct model_vertex_compressed const *src = (struct model_vertex_compressed const *)locked_vb;

		for (i = 0; i < orig_vcount; i++)
		{
			struct model_vertex_uncompressed *dst = &orig_verts[i];

			dst->position = src[i].position;
			if (!is_finite_real(dst->position.x) || !is_finite_real(dst->position.y) || !is_finite_real(dst->position.z))
			{
				dst->position.x = 0.0f;
				dst->position.y = 0.0f;
				dst->position.z = 0.0f;
			}
			dst->normal = uncompress_int32_to_real_vector3d(src[i].normal);
			dst->binormal = uncompress_int32_to_real_vector3d(src[i].binormal);
			dst->tangent = uncompress_int32_to_real_vector3d(src[i].tangent);
			vec3_ensure_unit(&dst->normal, 0.0f, 0.0f, 1.0f);
			vec3_ensure_unit(&dst->tangent, 1.0f, 0.0f, 0.0f);
			vec3_ensure_unit(&dst->binormal, 0.0f, 1.0f, 0.0f);
			dst->texcoord.x = ((real)src[i].texcoord.x * 2.0f + 1.0f) * (1.0f / 65535.0f);
			dst->texcoord.y = ((real)src[i].texcoord.y * 2.0f + 1.0f) * (1.0f / 65535.0f);
			dst->nodes[0] = (short)(src[i].nodes[0] / 3);
			dst->nodes[1] = (short)(src[i].nodes[1] / 3);
			dst->node_weights[0] = clamp01((real)src[i].node_weight * (1.0f / 32767.0f));
			dst->node_weights[1] = 1.0f - dst->node_weights[0];
		}
	}
	else
	{
		struct model_vertex_uncompressed const *src = (struct model_vertex_uncompressed const *)locked_vb;

		for (i = 0; i < orig_vcount; i++)
		{
			struct model_vertex_uncompressed *dst = &orig_verts[i];
			real w0, w1, wsum;

			*dst = src[i];
			if (!is_finite_real(dst->position.x) || !is_finite_real(dst->position.y) || !is_finite_real(dst->position.z))
			{
				dst->position.x = 0.0f;
				dst->position.y = 0.0f;
				dst->position.z = 0.0f;
			}
			vec3_ensure_unit(&dst->normal, 0.0f, 0.0f, 1.0f);
			vec3_ensure_unit(&dst->tangent, 1.0f, 0.0f, 0.0f);
			vec3_ensure_unit(&dst->binormal, 0.0f, 1.0f, 0.0f);
			if (!is_finite_real(dst->texcoord.x)) dst->texcoord.x = 0.0f;
			if (!is_finite_real(dst->texcoord.y)) dst->texcoord.y = 0.0f;
			w0 = is_finite_real(dst->node_weights[0]) ? clamp01(dst->node_weights[0]) : 1.0f;
			w1 = is_finite_real(dst->node_weights[1]) ? clamp01(dst->node_weights[1]) : (1.0f - w0);
			wsum = w0 + w1;
			if (wsum > 1e-6f)
			{
				dst->node_weights[0] = w0 / wsum;
				dst->node_weights[1] = w1 / wsum;
			}
			else
			{
				dst->node_weights[0] = 1.0f;
				dst->node_weights[1] = 0.0f;
			}
		}
	}

	{
		unsigned short const *indices = (unsigned short const *)locked_ib;
		long step_i = (part->triangle_buffer.type == _triangle_buffer_type_precompiled_strip) ? 1 : 3;

		for (i = 0; i + 2 < index_count; i += step_i)
		{
			unsigned short a = indices[i];
			unsigned short b = indices[i + 1];
			unsigned short c = indices[i + 2];

			if (a == b || b == c || a == c ||
				a >= (unsigned short)orig_vcount ||
				b >= (unsigned short)orig_vcount ||
				c >= (unsigned short)orig_vcount)
			{
				continue;
			}
			if (part->triangle_buffer.type == _triangle_buffer_type_precompiled_strip && (i & 1))
			{
				unsigned short swap = b;
				b = c;
				c = swap;
			}
			orig_tris[orig_tcount * 3 + 0] = a;
			orig_tris[orig_tcount * 3 + 1] = b;
			orig_tris[orig_tcount * 3 + 2] = c;
			orig_tcount++;
		}
	}

	IDirect3DVertexBuffer8_Unlock((IDirect3DVertexBuffer8 *)part->vertex_buffer.hardware_format);
	IDirect3DIndexBuffer8_Unlock((IDirect3DIndexBuffer8 *)part->triangle_buffer.hardware_format);
	if (orig_tcount <= 0)
	{
		safe_free(orig_tris);
		safe_free(orig_verts);
		return FALSE;
	}
	*out_verts = orig_verts;
	*out_vcount = orig_vcount;
	*out_tris = orig_tris;
	*out_tcount = orig_tcount;
	*out_vtype = orig_vtype;
	return TRUE;
}

static boolean mtess_replace_part_buffers(
	struct mtess_model_geometry_part *part,
	short orig_vtype,
	struct model_vertex_uncompressed *verts,
	long vcount,
	unsigned short const *tris,
	long tcount,
	char const *tag_prefix)
{
	void *vb_mem = NULL, *ib_mem = NULL;
	boolean vb_contiguous = FALSE, ib_contiguous = FALSE;
	unsigned long vb_bytes, ib_bytes;
	struct vertex_buffer new_vb;
	struct triangle_buffer new_ib;
	char geo_name[64];

	if (!part || !verts || !tris || vcount < 3 || vcount >= UNSIGNED_SHORT_MAX || tcount <= 0 ||
		g_backup_count >= MTESS_MAX_BACKUPS)
	{
		return FALSE;
	}
	memset(&new_vb, 0, sizeof(new_vb));
	memset(&new_ib, 0, sizeof(new_ib));

	if (orig_vtype == _rasterizer_vertex_type_model_compressed)
		vb_bytes = (unsigned long)vcount * (unsigned long)sizeof(struct model_vertex_compressed);
	else
		vb_bytes = (unsigned long)vcount * (unsigned long)sizeof(struct model_vertex_uncompressed);
	ib_bytes = (unsigned long)tcount * 3UL * (unsigned long)sizeof(unsigned short);

	vb_mem = geometry_mem_alloc(vb_bytes, &vb_contiguous);
	ib_mem = geometry_mem_alloc(ib_bytes, &ib_contiguous);
	if (!vb_mem || !ib_mem)
	{
		if (vb_mem) geometry_mem_free(vb_mem, vb_contiguous);
		if (ib_mem) geometry_mem_free(ib_mem, ib_contiguous);
		return FALSE;
	}

	if (orig_vtype == _rasterizer_vertex_type_model_compressed)
	{
		rasterizer_geometry_compress_vertices(
			_rasterizer_vertex_type_model_uncompressed,
			vcount,
			vb_mem,
			(long)vb_bytes,
			verts,
			vcount * (long)sizeof(struct model_vertex_uncompressed));
	}
	else
	{
		memcpy(vb_mem, verts, (size_t)vb_bytes);
	}
	memcpy(ib_mem, tris, (size_t)ib_bytes);

	snprintf(geo_name, sizeof(geo_name), "%s vb %ld", tag_prefix, g_backup_count);
	d3d8_geometry_named(vb_mem, vb_bytes, geo_name);
	snprintf(geo_name, sizeof(geo_name), "%s ib %ld", tag_prefix, g_backup_count);
	d3d8_geometry_named(ib_mem, ib_bytes, geo_name);

	if (!rasterizer_vertex_buffer_new(&new_vb, orig_vtype, vcount, vb_mem, (long)vb_bytes) ||
		!rasterizer_triangle_buffer_new(&new_ib, _triangle_buffer_type_triangles, tcount, ib_mem))
	{
		if (new_ib.hardware_format)
			rasterizer_triangle_buffer_delete(&new_ib);
		if (new_vb.hardware_format)
			rasterizer_vertex_buffer_delete(&new_vb);
		d3d8_geometry_unnamed(vb_mem);
		geometry_mem_free(vb_mem, vb_contiguous);
		d3d8_geometry_unnamed(ib_mem);
		geometry_mem_free(ib_mem, ib_contiguous);
		return FALSE;
	}

	{
		struct mtess_backup *b = &g_backups[g_backup_count++];

		b->part = part;
		b->orig_vertex_buffer = part->vertex_buffer;
		b->orig_triangle_buffer = part->triangle_buffer;
		b->vb_mem = vb_mem;
		b->vb_contiguous = vb_contiguous;
		b->ib_mem = ib_mem;
		b->ib_contiguous = ib_contiguous;
		part->vertex_buffer = new_vb;
		part->triangle_buffer = new_ib;
	}
	return TRUE;
}

static boolean process_scenery_pelican_part(
	struct mtess_model_geometry_part *part,
	int part_role,
	long *out_old_tris,
	long *out_new_tris)
{
	struct model_vertex_uncompressed *orig_verts = NULL, *ref_verts = NULL;
	unsigned short *orig_tris = NULL, *ref_tris = NULL;
	long orig_vcount = 0, orig_tcount = 0, ref_vcount = 0, ref_tcount = 0;
	short orig_vtype = 0;
	boolean ok = FALSE;

	if (!mtess_unpack_part_uncompressed(part, &orig_verts, &orig_vcount, &orig_tris, &orig_tcount, &orig_vtype))
		return FALSE;
	if (scenery_pelican_refine_part(orig_verts, orig_vcount, orig_tris, orig_tcount,
			part_role, 0L, &ref_verts, &ref_vcount, &ref_tris, &ref_tcount))
	{
		if (mtess_replace_part_buffers(part, orig_vtype, ref_verts, ref_vcount, ref_tris, ref_tcount, "scenery_pelican"))
		{
			if (out_old_tris) *out_old_tris = orig_tcount;
			if (out_new_tris) *out_new_tris = ref_tcount;
			ok = TRUE;
		}
	}
	safe_free(ref_tris);
	safe_free(ref_verts);
	safe_free(orig_tris);
	safe_free(orig_verts);
	return ok;
}

static boolean process_scenery_scorpion_part(
	struct mtess_model_geometry_part *part,
	int part_role,
	int lod_slot,
	float uv_su,
	float uv_sv,
	long *out_old_tris,
	long *out_new_tris)
{
	struct model_vertex_uncompressed *orig_verts = NULL, *ref_verts = NULL;
	unsigned short *orig_tris = NULL, *ref_tris = NULL;
	long orig_vcount = 0, orig_tcount = 0, ref_vcount = 0, ref_tcount = 0;
	short orig_vtype = 0;
	boolean ok = FALSE;

	if (!mtess_unpack_part_uncompressed(part, &orig_verts, &orig_vcount, &orig_tris, &orig_tcount, &orig_vtype))
		return FALSE;
	if (scenery_scorpion_build_hull_part(orig_verts, orig_vcount, orig_tris, orig_tcount,
			uv_su, uv_sv, part_role, lod_slot, &ref_verts, &ref_vcount, &ref_tris, &ref_tcount))
	{
		if (mtess_replace_part_buffers(part, orig_vtype, ref_verts, ref_vcount, ref_tris, ref_tcount, "scenery_scorpion"))
		{
			if (out_old_tris) *out_old_tris = orig_tcount;
			if (out_new_tris) *out_new_tris = ref_tcount;
			ok = TRUE;
		}
	}
	safe_free(ref_tris);
	safe_free(ref_verts);
	safe_free(orig_tris);
	safe_free(orig_verts);
	return ok;
}

typedef int (*mtess_part_refine_cb)(
	struct model_vertex_uncompressed const *in_verts, long in_vcount,
	unsigned short const *in_tris, long in_tcount,
	float uv_scale_u, float uv_scale_v,
	int part_role, int lod_slot,
	struct model_vertex_uncompressed **out_verts, long *out_vcount,
	unsigned short **out_tris, long *out_tcount);

static boolean process_scenery_standard_part(
	struct mtess_model_geometry_part *part,
	int part_role,
	int lod_slot,
	float uv_su,
	float uv_sv,
	char const *label,
	mtess_part_refine_cb cb,
	long *out_old_tris,
	long *out_new_tris)
{
	struct model_vertex_uncompressed *orig_verts = NULL, *ref_verts = NULL;
	unsigned short *orig_tris = NULL, *ref_tris = NULL;
	long orig_vcount = 0, orig_tcount = 0, ref_vcount = 0, ref_tcount = 0;
	short orig_vtype = 0;
	boolean ok = FALSE;

	if (!mtess_unpack_part_uncompressed(part, &orig_verts, &orig_vcount, &orig_tris, &orig_tcount, &orig_vtype))
		return FALSE;
	if (cb(orig_verts, orig_vcount, orig_tris, orig_tcount,
			uv_su, uv_sv, part_role, lod_slot, &ref_verts, &ref_vcount, &ref_tris, &ref_tcount))
	{
		if (mtess_replace_part_buffers(part, orig_vtype, ref_verts, ref_vcount, ref_tris, ref_tcount, label))
		{
			if (out_old_tris) *out_old_tris = orig_tcount;
			if (out_new_tris) *out_new_tris = ref_tcount;
			ok = TRUE;
		}
	}
	safe_free(ref_tris);
	safe_free(ref_verts);
	safe_free(orig_tris);
	safe_free(orig_verts);
	return ok;
}

static boolean process_scenery_ghost_part(
	struct mtess_model_geometry_part *part,
	int part_role,
	int lod_slot,
	float uv_su,
	float uv_sv,
	long *out_old_tris,
	long *out_new_tris)
{
	return process_scenery_standard_part(part, part_role, lod_slot, uv_su, uv_sv,
		"scenery_ghost", scenery_ghost_refine_part, out_old_tris, out_new_tris);
}

static boolean process_scenery_jackal_part(
	struct mtess_model_geometry_part *part,
	int part_role,
	float uv_su,
	float uv_sv,
	long *out_old_tris,
	long *out_new_tris)
{
	struct model_vertex_uncompressed *orig_verts = NULL, *ref_verts = NULL;
	unsigned short *orig_tris = NULL, *ref_tris = NULL;
	long orig_vcount = 0, orig_tcount = 0, ref_vcount = 0, ref_tcount = 0;
	short orig_vtype = 0;
	boolean ok = FALSE;

	if (!mtess_unpack_part_uncompressed(part, &orig_verts, &orig_vcount, &orig_tris, &orig_tcount, &orig_vtype))
		return FALSE;
	if (part_role == SCENERY_JACKAL_PART_SHIELD)
	{
		if (scenery_jackal_subdivide_shield(orig_verts, orig_vcount, orig_tris, orig_tcount,
				uv_su, uv_sv, 4, &ref_verts, &ref_vcount, &ref_tris, &ref_tcount))
		{
			if (mtess_replace_part_buffers(part, orig_vtype, ref_verts, ref_vcount, ref_tris, ref_tcount, "jackal_shield"))
			{
				if (out_old_tris) *out_old_tris = orig_tcount;
				if (out_new_tris) *out_new_tris = ref_tcount;
				ok = TRUE;
			}
		}
	}
	else if (part_role == SCENERY_JACKAL_PART_HEAD ||
		part_role == SCENERY_JACKAL_PART_EYES ||
		part_role == SCENERY_JACKAL_PART_ARMS)
	{
		if (scenery_jackal_refine_part(orig_verts, orig_vcount, orig_tris, orig_tcount,
				uv_su, uv_sv, part_role) > 0)
		{
			if (mtess_replace_part_buffers(part, orig_vtype, orig_verts, orig_vcount, orig_tris, orig_tcount, "actor_jackal"))
			{
				if (out_old_tris) *out_old_tris = orig_tcount;
				if (out_new_tris) *out_new_tris = orig_tcount;
				ok = TRUE;
			}
		}
	}
	safe_free(ref_tris);
	safe_free(ref_verts);
	safe_free(orig_tris);
	safe_free(orig_verts);
	return ok;
}

static boolean process_scenery_covenant_part(
	struct mtess_model_geometry_part *part,
	int cov_prop,
	int part_role,
	float uv_scale_u,
	float uv_scale_v,
	long *out_old_tris,
	long *out_new_tris)
{
	struct model_vertex_uncompressed *orig_verts = NULL, *sub_verts = NULL;
	unsigned short *orig_tris = NULL, *ref_tris = NULL;
	float *in_pos = NULL, *in_uv = NULL, *in_nrm = NULL;
	float *ref_pos = NULL, *ref_nrm = NULL, *ref_uv = NULL;
	long *ref_src_vert = NULL;
	real_vector3d *acc_t = NULL, *acc_b = NULL;
	long orig_vcount = 0, orig_tcount = 0, ref_vcount = 0, ref_tcount = 0, i, t;
	long cov_budget = (part_role == SCENERY_COVENANT_PART_STORAGE_LARGE) ? 8500L : 6000L;
	short orig_vtype = 0;
	boolean ok = FALSE;

	if (!mtess_unpack_part_uncompressed(part, &orig_verts, &orig_vcount, &orig_tris, &orig_tcount, &orig_vtype))
		return FALSE;

	in_pos = (float *)malloc((size_t)orig_vcount * 3UL * sizeof(float));
	in_uv = (float *)malloc((size_t)orig_vcount * 2UL * sizeof(float));
	in_nrm = (float *)malloc((size_t)orig_vcount * 3UL * sizeof(float));
	if (!in_pos || !in_uv || !in_nrm)
		goto cleanup;
	for (i = 0; i < orig_vcount; i++)
	{
		in_pos[i * 3 + 0] = (float)orig_verts[i].position.x;
		in_pos[i * 3 + 1] = (float)orig_verts[i].position.y;
		in_pos[i * 3 + 2] = (float)orig_verts[i].position.z;
		in_uv[i * 2 + 0] = (float)orig_verts[i].texcoord.x;
		in_uv[i * 2 + 1] = (float)orig_verts[i].texcoord.y;
		in_nrm[i * 3 + 0] = (float)orig_verts[i].normal.i;
		in_nrm[i * 3 + 1] = (float)orig_verts[i].normal.j;
		in_nrm[i * 3 + 2] = (float)orig_verts[i].normal.k;
	}

	if (!scenery_covenant_refine_part(in_pos, in_uv, in_nrm, orig_vcount,
			orig_tris, orig_tcount, cov_prop, part_role, uv_scale_u, uv_scale_v, cov_budget,
			&ref_pos, &ref_nrm, &ref_uv, &ref_vcount, &ref_tris, &ref_tcount, &ref_src_vert))
	{
		goto cleanup;
	}
	if (ref_vcount < 3 || ref_vcount >= UNSIGNED_SHORT_MAX || ref_tcount <= 0)
		goto cleanup;

	sub_verts = (struct model_vertex_uncompressed *)malloc((size_t)ref_vcount * sizeof(*sub_verts));
	acc_t = (real_vector3d *)calloc((size_t)ref_vcount, sizeof(*acc_t));
	acc_b = (real_vector3d *)calloc((size_t)ref_vcount, sizeof(*acc_b));
	if (!sub_verts || !acc_t || !acc_b)
		goto cleanup;

	for (t = 0; t < ref_tcount; t++)
	{
		unsigned short i0 = ref_tris[t * 3 + 0];
		unsigned short i1 = ref_tris[t * 3 + 1];
		unsigned short i2 = ref_tris[t * 3 + 2];
		real e1x = ref_pos[i1 * 3 + 0] - ref_pos[i0 * 3 + 0];
		real e1y = ref_pos[i1 * 3 + 1] - ref_pos[i0 * 3 + 1];
		real e1z = ref_pos[i1 * 3 + 2] - ref_pos[i0 * 3 + 2];
		real e2x = ref_pos[i2 * 3 + 0] - ref_pos[i0 * 3 + 0];
		real e2y = ref_pos[i2 * 3 + 1] - ref_pos[i0 * 3 + 1];
		real e2z = ref_pos[i2 * 3 + 2] - ref_pos[i0 * 3 + 2];
		real du1 = ref_uv[i1 * 2 + 0] - ref_uv[i0 * 2 + 0];
		real dv1 = ref_uv[i1 * 2 + 1] - ref_uv[i0 * 2 + 1];
		real du2 = ref_uv[i2 * 2 + 0] - ref_uv[i0 * 2 + 0];
		real dv2 = ref_uv[i2 * 2 + 1] - ref_uv[i0 * 2 + 1];
		real det = du1 * dv2 - du2 * dv1;

		if (fabs((double)det) > 1e-12)
		{
			real inv_d = 1.0f / det;
			real tx = (e1x * dv2 - e2x * dv1) * inv_d;
			real ty = (e1y * dv2 - e2y * dv1) * inv_d;
			real tz = (e1z * dv2 - e2z * dv1) * inv_d;
			real bx = (e2x * du1 - e1x * du2) * inv_d;
			real by = (e2y * du1 - e1y * du2) * inv_d;
			real bz = (e2z * du1 - e1z * du2) * inv_d;
			unsigned short idx[3];
			int k;

			idx[0] = i0; idx[1] = i1; idx[2] = i2;
			for (k = 0; k < 3; k++)
			{
				acc_t[idx[k]].i += tx; acc_t[idx[k]].j += ty; acc_t[idx[k]].k += tz;
				acc_b[idx[k]].i += bx; acc_b[idx[k]].j += by; acc_b[idx[k]].k += bz;
			}
		}
	}

	for (i = 0; i < ref_vcount; i++)
	{
		struct model_vertex_uncompressed *dst = &sub_verts[i];
		long sv = (ref_src_vert && ref_src_vert[i] >= 0 && ref_src_vert[i] < orig_vcount) ? ref_src_vert[i] : 0;
		real_vector3d n, tv, bv, cross_nt;
		real dot_nt, hand;

		dst->position.x = ref_pos[i * 3 + 0];
		dst->position.y = ref_pos[i * 3 + 1];
		dst->position.z = ref_pos[i * 3 + 2];
		n.i = ref_nrm[i * 3 + 0]; n.j = ref_nrm[i * 3 + 1]; n.k = ref_nrm[i * 3 + 2];
		vec3_ensure_unit(&n, 0.0f, 0.0f, 1.0f);
		tv = acc_t[i];
		dot_nt = vec3_dot(&n, &tv);
		tv.i -= n.i * dot_nt; tv.j -= n.j * dot_nt; tv.k -= n.k * dot_nt;
		if (vec3_normalize(&tv) <= 1e-6f)
		{
			real_vector3d ref;
			ref.i = (fabs((double)n.i) < 0.9) ? 1.0f : 0.0f;
			ref.j = (fabs((double)n.i) < 0.9) ? 0.0f : 1.0f;
			ref.k = 0.0f;
			vec3_cross(&n, &ref, &tv);
			vec3_ensure_unit(&tv, 1.0f, 0.0f, 0.0f);
		}
		vec3_cross(&n, &tv, &cross_nt);
		hand = (vec3_dot(&cross_nt, &acc_b[i]) < 0.0f) ? -1.0f : 1.0f;
		bv.i = cross_nt.i * hand; bv.j = cross_nt.j * hand; bv.k = cross_nt.k * hand;
		vec3_ensure_unit(&bv, 0.0f, 1.0f, 0.0f);

		dst->normal = n;
		dst->tangent = tv;
		dst->binormal = bv;
		dst->texcoord.x = ref_uv[i * 2 + 0];
		dst->texcoord.y = ref_uv[i * 2 + 1];
		dst->nodes[0] = orig_verts[sv].nodes[0];
		dst->nodes[1] = orig_verts[sv].nodes[1];
		dst->node_weights[0] = orig_verts[sv].node_weights[0];
		dst->node_weights[1] = orig_verts[sv].node_weights[1];
	}

	if (mtess_replace_part_buffers(part, orig_vtype, sub_verts, ref_vcount, ref_tris, ref_tcount, "scenery_cov"))
	{
		if (out_old_tris) *out_old_tris = orig_tcount;
		if (out_new_tris) *out_new_tris = ref_tcount;
		ok = TRUE;
	}

cleanup:
	safe_free(acc_b);
	safe_free(acc_t);
	safe_free(sub_verts);
	safe_free(ref_src_vert);
	safe_free(ref_tris);
	safe_free(ref_uv);
	safe_free(ref_nrm);
	safe_free(ref_pos);
	safe_free(in_nrm);
	safe_free(in_uv);
	safe_free(in_pos);
	safe_free(orig_tris);
	safe_free(orig_verts);
	return ok;
}

/* ---------- registry refinement callbacks */

static boolean mtess_refine_pn_part(
	struct mtess_model_ctx *ctx,
	struct mtess_model_geometry_part *part,
	int shader_role,
	long lod_slot,
	struct mtess_study_stats *stats)
{
	long old_tris = 0, new_tris = 0;

	(void)shader_role;
	(void)stats;
	if (!process_model_part(part, FALSE, lod_slot, &old_tris, &new_tris))
		return FALSE;
	ctx->global->smoothed_parts++;
	ctx->global->total_old_tris += old_tris;
	ctx->global->total_new_tris += new_tris;
	ctx->model_had_smoothed = TRUE;
	return TRUE;
}

static boolean mtess_refine_fp_hard_surface(
	struct mtess_model_ctx *ctx,
	struct mtess_model_geometry_part *part,
	int shader_role,
	long lod_slot,
	struct mtess_study_stats *stats)
{
	long old_tris = 0, new_tris = 0;

	(void)stats;
	if ((shader_role & MTESS_FPHS_ORGANIC_BIT) != 0)
	{
		if (!process_model_part(part, FALSE, lod_slot, &old_tris, &new_tris))
			return FALSE;
		ctx->global->smoothed_parts++;
		ctx->global->total_old_tris += old_tris;
		ctx->global->total_new_tris += new_tris;
		ctx->model_had_smoothed = TRUE;
		return TRUE;
	}
	else
	{
		long part_bevel_edges = 0;
		long part_profile_verts = 0;
		int nprof = shader_role & 0xFF;

		if (!process_hard_surface_bevel_part(part, nprof,
				&old_tris, &new_tris, &part_bevel_edges, &part_profile_verts))
		{
			return FALSE;
		}
		ctx->global->beveled_parts++;
		ctx->global->total_beveled_edges += part_bevel_edges;
		ctx->global->total_old_tris += old_tris;
		ctx->global->total_new_tris += new_tris;
		if (nprof == _mtess_normal_profile_shotgun_fp)
			ctx->global->shotgun_profile_verts += part_profile_verts;
		else if (nprof == _mtess_normal_profile_pistol_fp)
			ctx->global->pistol_profile_verts += part_profile_verts;
		else if (nprof == _mtess_normal_profile_launcher_body ||
			nprof == _mtess_normal_profile_launcher_tubes)
		{
			ctx->global->launcher_profile_verts += part_profile_verts;
		}
		ctx->model_had_smoothed = TRUE;
		return TRUE;
	}
}

static boolean mtess_refine_scenery_rock(
	struct mtess_model_ctx *ctx,
	struct mtess_model_geometry_part *part,
	int shader_role,
	long lod_slot,
	struct mtess_study_stats *stats)
{
	long old_tris = 0, new_tris = 0;

	(void)shader_role;
	(void)lod_slot;
	if (!process_scenery_rock_part(part, ctx->model_variant, &old_tris, &new_tris))
		return FALSE;
	stats->parts++;
	stats->old_tris += old_tris;
	stats->new_tris += new_tris;
	stats->last_variant = ctx->model_variant;
	ctx->model_touched = TRUE;
	return TRUE;
}

static boolean mtess_refine_scenery_flora(
	struct mtess_model_ctx *ctx,
	struct mtess_model_geometry_part *part,
	int shader_role,
	long lod_slot,
	struct mtess_study_stats *stats)
{
	long old_tris = 0, new_tris = 0;

	(void)lod_slot;
	if (!process_scenery_flora_part(part, ctx->model_variant, shader_role,
			ctx->uv_su, ctx->uv_sv, &old_tris, &new_tris))
	{
		return FALSE;
	}
	stats->parts++;
	stats->old_tris += old_tris;
	stats->new_tris += new_tris;
	ctx->model_touched = TRUE;
	return TRUE;
}

static boolean mtess_refine_scenery_covenant(
	struct mtess_model_ctx *ctx,
	struct mtess_model_geometry_part *part,
	int shader_role,
	long lod_slot,
	struct mtess_study_stats *stats)
{
	long old_tris = 0, new_tris = 0;

	(void)lod_slot;
	if (shader_role == SCENERY_COVENANT_PART_NONE)
		return FALSE;
	if (!process_scenery_covenant_part(part, ctx->model_variant, shader_role,
			ctx->uv_su, ctx->uv_sv, &old_tris, &new_tris))
	{
		return FALSE;
	}
	stats->parts++;
	stats->old_tris += old_tris;
	stats->new_tris += new_tris;
	ctx->model_touched = TRUE;
	return TRUE;
}

static boolean mtess_refine_pelican(
	struct mtess_model_ctx *ctx,
	struct mtess_model_geometry_part *part,
	int shader_role,
	long lod_slot,
	struct mtess_study_stats *stats)
{
	long old_tris = 0, new_tris = 0;

	(void)lod_slot;
	if (!process_scenery_pelican_part(part, shader_role, &old_tris, &new_tris))
		return FALSE;
	stats->parts++;
	stats->old_tris += old_tris;
	stats->new_tris += new_tris;
	ctx->model_touched = TRUE;
	return TRUE;
}

static boolean mtess_refine_jackal(
	struct mtess_model_ctx *ctx,
	struct mtess_model_geometry_part *part,
	int shader_role,
	long lod_slot,
	struct mtess_study_stats *stats)
{
	long old_tris = 0, new_tris = 0;

	(void)lod_slot;
	if (!process_scenery_jackal_part(part, shader_role, ctx->uv_su, ctx->uv_sv, &old_tris, &new_tris))
		return FALSE;
	stats->parts++;
	stats->old_tris += old_tris;
	stats->new_tris += new_tris;
	ctx->model_touched = TRUE;
	return TRUE;
}

static boolean mtess_refine_ghost(
	struct mtess_model_ctx *ctx,
	struct mtess_model_geometry_part *part,
	int shader_role,
	long lod_slot,
	struct mtess_study_stats *stats)
{
	long old_tris = 0, new_tris = 0;

	if (!process_scenery_ghost_part(part, shader_role, (int)lod_slot,
			ctx->uv_su, ctx->uv_sv, &old_tris, &new_tris))
	{
		return FALSE;
	}
	stats->parts++;
	stats->old_tris += old_tris;
	stats->new_tris += new_tris;
	ctx->model_touched = TRUE;
	return TRUE;
}

static boolean mtess_refine_pickups(
	struct mtess_model_ctx *ctx,
	struct mtess_model_geometry_part *part,
	int shader_role,
	long lod_slot,
	struct mtess_study_stats *stats)
{
	long old_tris = 0, new_tris = 0;

	if (!process_scenery_standard_part(part, shader_role, (int)lod_slot,
			ctx->uv_su, ctx->uv_sv, "scenery_pickups", scenery_pickups_refine_mesh,
			&old_tris, &new_tris))
	{
		return FALSE;
	}
	stats->parts++;
	stats->old_tris += old_tris;
	stats->new_tris += new_tris;
	ctx->model_touched = TRUE;
	return TRUE;
}

static boolean mtess_refine_banshee(
	struct mtess_model_ctx *ctx,
	struct mtess_model_geometry_part *part,
	int shader_role,
	long lod_slot,
	struct mtess_study_stats *stats)
{
	long old_tris = 0, new_tris = 0;

	if (!process_scenery_standard_part(part, shader_role, (int)lod_slot,
			ctx->uv_su, ctx->uv_sv, "scenery_banshee", scenery_banshee_refine_part,
			&old_tris, &new_tris))
	{
		return FALSE;
	}
	stats->parts++;
	stats->old_tris += old_tris;
	stats->new_tris += new_tris;
	ctx->model_touched = TRUE;
	return TRUE;
}

static boolean mtess_refine_wraith(
	struct mtess_model_ctx *ctx,
	struct mtess_model_geometry_part *part,
	int shader_role,
	long lod_slot,
	struct mtess_study_stats *stats)
{
	long old_tris = 0, new_tris = 0;

	if (!process_scenery_standard_part(part, shader_role, (int)lod_slot,
			ctx->uv_su, ctx->uv_sv, "scenery_wraith", scenery_wraith_refine_part,
			&old_tris, &new_tris))
	{
		return FALSE;
	}
	stats->parts++;
	stats->old_tris += old_tris;
	stats->new_tris += new_tris;
	ctx->model_touched = TRUE;
	return TRUE;
}

static boolean mtess_refine_shade(
	struct mtess_model_ctx *ctx,
	struct mtess_model_geometry_part *part,
	int shader_role,
	long lod_slot,
	struct mtess_study_stats *stats)
{
	long old_tris = 0, new_tris = 0;

	if (!process_scenery_standard_part(part, shader_role, (int)lod_slot,
			ctx->uv_su, ctx->uv_sv, "scenery_shade", scenery_shade_refine_part,
			&old_tris, &new_tris))
	{
		return FALSE;
	}
	stats->parts++;
	stats->old_tris += old_tris;
	stats->new_tris += new_tris;
	ctx->model_touched = TRUE;
	return TRUE;
}

static boolean mtess_refine_frag_grenade(
	struct mtess_model_ctx *ctx,
	struct mtess_model_geometry_part *part,
	int shader_role,
	long lod_slot,
	struct mtess_study_stats *stats)
{
	long old_tris = 0, new_tris = 0;

	if (shader_role == _mtess_frag_role_upper && lod_slot == 4 && !ctx->frag_lod0_upper_pos)
	{
		short tmp_nodes[2];
		real tmp_weights[2];

		frag_unpack_part_geometry(part,
			&ctx->frag_lod0_upper_pos, &ctx->frag_lod0_upper_vcount,
			&ctx->frag_lod0_upper_tris, &ctx->frag_lod0_upper_tcount,
			tmp_nodes, tmp_weights);
	}
	if (shader_role == _mtess_frag_role_none)
		return FALSE;
	if (!process_frag_grenade_part(part, shader_role, lod_slot,
			ctx->frag_lod0_upper_pos, ctx->frag_lod0_upper_vcount,
			ctx->frag_lod0_upper_tris, ctx->frag_lod0_upper_tcount,
			&old_tris, &new_tris))
	{
		return FALSE;
	}
	stats->parts++;
	stats->old_tris += old_tris;
	stats->new_tris += new_tris;
	ctx->model_touched = TRUE;
	return TRUE;
}

static boolean mtess_refine_vehicle(
	struct mtess_model_ctx *ctx,
	struct mtess_model_geometry_part *part,
	int shader_role,
	long lod_slot,
	struct mtess_study_stats *stats)
{
	long old_tris = 0, new_tris = 0;

	(void)stats;
	if (shader_role == MTESS_VEH_ROLE_SCORPION_HULL_REFLECTIVE)
	{
		if (!process_scenery_scorpion_part(part, SCENERY_SCORPION_PART_HULL_REFLECTIVE,
				(int)lod_slot, ctx->uv_su, ctx->uv_sv, &old_tris, &new_tris))
		{
			return FALSE;
		}
		ctx->global->scorpion_parts++;
		ctx->global->scorpion_old_tris += old_tris;
		ctx->global->scorpion_new_tris += new_tris;
		return TRUE;
	}
	if (!process_model_part(part, shader_role == MTESS_VEH_ROLE_WARTHOG_HULL, lod_slot, &old_tris, &new_tris))
		return FALSE;
	ctx->global->smoothed_parts++;
	ctx->global->total_old_tris += old_tris;
	ctx->global->total_new_tris += new_tris;
	ctx->model_had_smoothed = TRUE;
	return TRUE;
}

/* ============================================================================
 * Unified Data-Driven Bone Attachment System (Pillar #4)
 *
 * Appends procedurally generated hero attachments (rigidly skinned to a named
 * skeleton node in bind-pose model space) as real geometry parts + optional
 * synthetic shader_transparent_glass ('sgla') tags, visible to BOTH Halo's
 * raster/VisBuf + lt2_reflect_glass path and world_rt BLASes.
 *
 * All allocated tag tables, model->shaders blocks, geometry->parts blocks,
 * synthetic shader definitions, and D3D8 vertex/index buffers are backed up
 * and cleanly restored in strict LIFO order on model_tessellate_tags_unloaded().
 * Controlled by HALO_MODEL_ATTACHMENTS (default ON = 1, "0" disables).
 * ============================================================================ */

enum
{
	MTESS_ATTACH_MAX_PARTS = 128,
	MTESS_ATTACH_MAX_GEOMS = 64,
	MTESS_ATTACH_MAX_MODELS = 64,
	MTESS_ATTACH_MAX_SYNTH_SHADERS = 32,
	MTESS_ATTACH_SHADER_EXISTING_SUBSTR = 0,
	MTESS_ATTACH_SHADER_SYNTHETIC_GLASS = 1,
	MTESS_SHADER_TYPE_TRANSPARENT_GLASS = 8,
	MTESS_ATTACH_GLASS_REFLECTION_FLAT_CUBE = 1,
	MTESS_ATTACH_GLASS_REFLECTION_DYNAMIC_MIRROR = 2
};

/* Exact binary layout of shader_transparent_glass_definition (0x1E0 bytes,
matching rasterizer_xbox_transparent_geometry.c and tag_schema_render.c). */
struct mtess_shader_transparent_glass_def
{
	struct shader shader;
	word flags;
	short pad2A;
	byte reserved_before_tint_color[40];
	real_rgb_color tint_color;
	real tint_map_scale;
	struct tag_reference tint_map;
	byte reserved_before_reflection_flags[20];
	word reflection_flags;
	short reflection_type;
	real_argb_color reflection_view_perpendicular_color;
	real_argb_color reflection_view_parallel_color;
	struct tag_reference reflection_map;
	real reflection_bump_map_scale;
	struct tag_reference reflection_bump_map;
	byte reserved_before_diffuse_flags[128];
	word diffuse_flags;
	word pad152;
	real diffuse_map_scale;
	struct tag_reference diffuse_map;
	real diffuse_detail_map_scale;
	struct tag_reference diffuse_detail_map;
	byte reserved_after_diffuse_detail_map[100];
};

typedef char mtess_verify_sgla_tint_map[
	offsetof(struct mtess_shader_transparent_glass_def, tint_map) == 0x64 ? 1 : -1];
typedef char mtess_verify_sgla_refl_type[
	offsetof(struct mtess_shader_transparent_glass_def, reflection_type) == 0x8A ? 1 : -1];
typedef char mtess_verify_sgla_refl_map[
	offsetof(struct mtess_shader_transparent_glass_def, reflection_map) == 0xAC ? 1 : -1];
typedef char mtess_verify_sgla_diff_detail[
	offsetof(struct mtess_shader_transparent_glass_def, diffuse_detail_map) == 0x16C ? 1 : -1];
typedef char mtess_verify_sgla_size[
	sizeof(struct mtess_shader_transparent_glass_def) == 0x1E0 ? 1 : -1];

struct mtess_attach_glass_spec
{
	char const *tag_name;
	real tint_rgb[3];
	real perp_argb[4];
	real par_argb[4];
	word flags;
};

struct mtess_attach_mesh_out
{
	float *pos;           /* 3 * vcount (bind-pose model space, Halo wu) */
	float *nrm;           /* 3 * vcount (unit analytic normals) */
	float *uv;            /* 2 * vcount (final chart UVs before base_map_scale) */
	unsigned short *tris; /* 3 * tcount (Halo CW outward winding) */
	long vcount;
	long tcount;
};

typedef boolean (*mtess_attach_build_fn)(
	struct model const *model,
	short node_index,
	struct mtess_attach_mesh_out *out);

struct mtess_bone_attachment_part_desc
{
	char const *label;
	int shader_mode;
	char const *shader_match;
	struct mtess_attach_glass_spec const *glass_spec;
	mtess_attach_build_fn build_mesh;
};

struct mtess_bone_attachment_desc
{
	char const *name;
	char const *model_match;
	char const *bone_name;
	long min_lod;
	long max_lod;
	struct mtess_bone_attachment_part_desc const *parts;
	long part_count;
};

struct mtess_attach_part_backup
{
	struct vertex_buffer vertex_buffer;
	struct triangle_buffer triangle_buffer;
	void *vb_mem;
	boolean vb_contiguous;
	void *ib_mem;
	boolean ib_contiguous;
};

struct mtess_attach_geom_backup
{
	struct mtess_model_geometry *geom;
	void *orig_address;
	long orig_count;
	void *new_mem;
};

struct mtess_attach_shader_backup
{
	struct model *model;
	void *orig_address;
	long orig_count;
	void *new_mem;
};

static struct mtess_attach_part_backup g_attach_part_backups[MTESS_ATTACH_MAX_PARTS];
static long g_attach_part_backup_count = 0;

static struct mtess_attach_geom_backup g_attach_geom_backups[MTESS_ATTACH_MAX_GEOMS];
static long g_attach_geom_backup_count = 0;

static struct mtess_attach_shader_backup g_attach_shader_backups[MTESS_ATTACH_MAX_MODELS];
static long g_attach_shader_backup_count = 0;

static struct cache_file_tag_instance *g_attach_orig_tag_instances = NULL;
static long g_attach_orig_tag_count = 0;
static struct cache_file_tag_instance *g_attach_grown_tag_instances = NULL;
static void *g_attach_synth_defs[MTESS_ATTACH_MAX_SYNTH_SHADERS];
static char *g_attach_synth_names[MTESS_ATTACH_MAX_SYNTH_SHADERS];
static long g_attach_synth_count = 0;

static boolean model_attachments_enabled(void)
{
	char const *env = getenv("HALO_MODEL_ATTACHMENTS");

	if (env && strcmp(env, "0") == 0)
		return FALSE;
	return TRUE;
}

static boolean mtess_stricmp_ascii(char const *a, char const *b)
{
	if (!a || !b)
		return FALSE;
	while (*a && *b)
	{
		char ca = *a;
		char cb = *b;

		if (ca >= 'A' && ca <= 'Z')
			ca = (char)(ca - 'A' + 'a');
		if (cb >= 'A' && cb <= 'Z')
			cb = (char)(cb - 'A' + 'a');
		if (ca != cb)
			return FALSE;
		a++;
		b++;
	}
	return (*a == '\0' && *b == '\0') ? TRUE : FALSE;
}

static short mtess_find_model_node(struct model const *model, char const *bone_name)
{
	long i;

	if (!model || !bone_name || !model->nodes.address || model->nodes.count <= 0)
		return NONE;
	for (i = 0; i < model->nodes.count && i < MAXIMUM_NODES_PER_MODEL; i++)
	{
		struct model_node const *node = TAG_BLOCK_GET_ELEMENT(&model->nodes, i, struct model_node);

		if (node && mtess_stricmp_ascii(node->name, bone_name))
			return (short)i;
	}
	return NONE;
}

static short mtess_find_model_shader_substr(struct model const *model, char const *substr)
{
	long i;
	short fallback = NONE;

	if (!model || !model->shaders.address || model->shaders.count <= 0)
		return NONE;
	for (i = 0; i < model->shaders.count && i < MAXIMUM_SHADERS_PER_MODEL; i++)
	{
		struct mtess_model_shader_reference const *sref =
			TAG_BLOCK_GET_ELEMENT(&model->shaders, i, struct mtess_model_shader_reference);
		char const *sname = NULL;
		char folded[256];

		if (!sref)
			continue;
		if (sref->shader.index != NONE && tag_index_is_group(sref->shader.index, SHADER_DEFINITION_TAG))
		{
			struct shader const *shader = shader_definition_get(sref->shader.index);

			sname = tag_get_name(sref->shader.index);
			if (shader && !shader_type_is_transparent(shader->base.type))
				fallback = (short)i;
		}
		else if (sref->shader.name)
		{
			sname = sref->shader.name;
		}
		if (sname && substr)
		{
			fold_tag_name(sname, folded, sizeof(folded));
			if (strstr(folded, substr) != NULL)
				return (short)i;
		}
	}
	return fallback;
}

/* Locate an existing cubemap bitmap tag referenced by a loaded 'sgla' shader
(preferring pelican_glass's clean neutral cubemap) so both classic rasterizer
and Vulkan PT lt2_reflect_glass execute the Fresnel reflection pass cleanly. */
static long mtess_find_glass_cubemap_tag(void)
{
	long i;
	long fallback = NONE;

	if (!global_tag_instances || global_tag_count <= 0)
		return NONE;
	for (i = 0; i < global_tag_count; i++)
	{
		struct cache_file_tag_instance const *inst = &global_tag_instances[i];
		struct mtess_shader_transparent_glass_def const *g;

		if (inst->group_tag != 'sgla' || !inst->base_address)
			continue;
		g = (struct mtess_shader_transparent_glass_def const *)inst->base_address;
		if (g->reflection_map.index == NONE || !tag_index_is_group(g->reflection_map.index, 'bitm'))
			continue;
		if (inst->name)
		{
			char folded[256];

			fold_tag_name(inst->name, folded, sizeof(folded));
			if (strstr(folded, "pelican_glass") != NULL)
				return g->reflection_map.index;
		}
		if (fallback == NONE)
			fallback = g->reflection_map.index;
	}
	return fallback;
}

/* Synthesize and register a real shader_transparent_glass ('sgla') tag in
global_tag_instances, returning its tag_index (NONE on failure). */
static long mtess_register_synthetic_glass_shader(struct mtess_attach_glass_spec const *spec)
{
	long existing = 0;
	struct cache_file_tag_instance *cur;
	struct cache_file_tag_instance *grown;
	struct mtess_shader_transparent_glass_def *def;
	char *name_copy;
	long i, max_salt = 0, new_index, cubemap_tag;
	struct cache_file_tag_instance *slot;

	if (!spec || !spec->tag_name || g_attach_synth_count >= MTESS_ATTACH_MAX_SYNTH_SHADERS)
		return NONE;
	cur = (struct cache_file_tag_instance *)cache_files_tag_instances(&existing);
	if (!cur || existing <= 0 || existing >= 32766)
		return NONE;

	/* Reuse if already registered during this map load. */
	for (i = 0; i < existing; i++)
	{
		if (cur[i].group_tag == 'sgla' && cur[i].name && mtess_stricmp_ascii(cur[i].name, spec->tag_name))
			return cur[i].tag_index;
	}

	def = (struct mtess_shader_transparent_glass_def *)calloc(1, sizeof(*def));
	name_copy = (char *)malloc(strlen(spec->tag_name) + 1);
	grown = (struct cache_file_tag_instance *)malloc((size_t)(existing + 1) * sizeof(*grown));
	if (!def || !name_copy || !grown)
	{
		safe_free(def);
		safe_free(name_copy);
		safe_free(grown);
		return NONE;
	}

	strcpy(name_copy, spec->tag_name);
	cubemap_tag = mtess_find_glass_cubemap_tag();

	def->shader.base.type = (short)MTESS_SHADER_TYPE_TRANSPARENT_GLASS;
	def->flags = spec->flags;
	def->tint_color.red = spec->tint_rgb[0];
	def->tint_color.green = spec->tint_rgb[1];
	def->tint_color.blue = spec->tint_rgb[2];
	def->tint_map_scale = 1.0f;
	def->tint_map.group_tag = 'bitm';
	def->tint_map.index = NONE;

	def->reflection_flags = 0;
	def->reflection_type = (cubemap_tag != NONE)
		? (short)MTESS_ATTACH_GLASS_REFLECTION_FLAT_CUBE
		: (short)MTESS_ATTACH_GLASS_REFLECTION_DYNAMIC_MIRROR;
	def->reflection_view_perpendicular_color.alpha = spec->perp_argb[0];
	def->reflection_view_perpendicular_color.red = spec->perp_argb[1];
	def->reflection_view_perpendicular_color.green = spec->perp_argb[2];
	def->reflection_view_perpendicular_color.blue = spec->perp_argb[3];
	def->reflection_view_parallel_color.alpha = spec->par_argb[0];
	def->reflection_view_parallel_color.red = spec->par_argb[1];
	def->reflection_view_parallel_color.green = spec->par_argb[2];
	def->reflection_view_parallel_color.blue = spec->par_argb[3];
	def->reflection_map.group_tag = 'bitm';
	def->reflection_map.index = cubemap_tag;
	def->reflection_bump_map_scale = 1.0f;
	def->reflection_bump_map.group_tag = 'bitm';
	def->reflection_bump_map.index = NONE;

	def->diffuse_map_scale = 1.0f;
	def->diffuse_map.group_tag = 'bitm';
	def->diffuse_map.index = NONE;
	def->diffuse_detail_map_scale = 1.0f;
	def->diffuse_detail_map.group_tag = 'bitm';
	def->diffuse_detail_map.index = NONE;

	memcpy(grown, cur, (size_t)existing * sizeof(*grown));
	for (i = 0; i < existing; i++)
	{
		long salt = (long)(((unsigned long)cur[i].tag_index >> 16) & 0xFFFFUL);

		if (salt > max_salt)
			max_salt = salt;
	}
	if (max_salt <= 0)
		max_salt = 0xE174;
	new_index = (((max_salt + 1) & 0x7FFF) << 16) | (existing & 0xFFFF);

	slot = &grown[existing];
	memset(slot, 0, sizeof(*slot));
	slot->group_tag = 'sgla';
	slot->parent_group_tags[0] = SHADER_DEFINITION_TAG;
	slot->parent_group_tags[1] = NONE;
	slot->tag_index = new_index;
	slot->name = name_copy;
	slot->base_address = def;

	if (!g_attach_orig_tag_instances)
	{
		g_attach_orig_tag_instances = cur;
		g_attach_orig_tag_count = existing;
	}
	else if (g_attach_grown_tag_instances && g_attach_grown_tag_instances == cur)
	{
		free(g_attach_grown_tag_instances);
	}
	g_attach_grown_tag_instances = grown;
	g_attach_synth_defs[g_attach_synth_count] = def;
	g_attach_synth_names[g_attach_synth_count] = name_copy;
	g_attach_synth_count++;

	cache_files_set_tag_instances(grown, existing + 1);
	return new_index;
}

/* Append a shader reference to model->shaders (backing up original block once). */
static short mtess_append_model_shader(struct model *model, long shader_tag_index, char const *shader_name)
{
	long old_count = model->shaders.count;
	long new_count = old_count + 1;
	struct mtess_model_shader_reference *arr;
	struct mtess_model_shader_reference *dst;
	long bi, found_backup = -1;

	if (old_count < 0 || new_count > MAXIMUM_SHADERS_PER_MODEL)
		return NONE;
	for (bi = 0; bi < g_attach_shader_backup_count; bi++)
	{
		if (g_attach_shader_backups[bi].model == model)
		{
			found_backup = bi;
			break;
		}
	}
	if (found_backup < 0 && g_attach_shader_backup_count >= MTESS_ATTACH_MAX_MODELS)
		return NONE;

	arr = (struct mtess_model_shader_reference *)calloc((size_t)new_count, sizeof(*arr));
	if (!arr)
		return NONE;
	if (old_count > 0 && model->shaders.address)
		memcpy(arr, model->shaders.address, (size_t)old_count * sizeof(*arr));

	dst = &arr[old_count];
	dst->shader.group_tag = SHADER_DEFINITION_TAG;
	dst->shader.name = (char *)shader_name;
	dst->shader.name_length = shader_name ? (long)strlen(shader_name) : 0;
	dst->shader.index = shader_tag_index;
	dst->permutation_index = 0;

	if (found_backup < 0)
	{
		struct mtess_attach_shader_backup *b = &g_attach_shader_backups[g_attach_shader_backup_count++];

		b->model = model;
		b->orig_address = model->shaders.address;
		b->orig_count = old_count;
		b->new_mem = arr;
	}
	else
	{
		free(g_attach_shader_backups[found_backup].new_mem);
		g_attach_shader_backups[found_backup].new_mem = arr;
	}

	model->shaders.address = arr;
	model->shaders.count = new_count;
	return (short)old_count;
}

/* ---------- Pilot R4 Curved Smoked Visor Pane & Rolled Elastomer Rim/Seal
Exact geometry & analytic normal profile from Astra's approved Pilot-R4 study
(optical.py:76-106 + lens.glsl):
  optical(y, z) = 58.40 - 0.0105*y^2 - 0.00000385*y^4 - 0.018*z^2 - 0.000063*z^4 (mm)
  normal(y, z)  = unit(1, 0.021*y + 0.0000154*y^3, 0.036*z + 0.000252*z^3)
  bound(a)      = (cos a, sin a) / (cos^6 a + sin^6 a)^(1/6)
  pos_wu        = (optical(y, z) - drop, y, z + 584.5) * 0.001 (bind-pose model space)
Real-time hero budget: 32 angular x (4+2) pane rings = 352 tris + 5 rolled rim
rings = 320 tris => 672 tris total, +2.52 mm guaranteed clearance over retail
Pilot face/instruments. */

enum
{
	MTESS_PILOT_VISOR_N_ANG = 32,
	MTESS_PILOT_VISOR_PANE_RINGS = 6,
	MTESS_PILOT_VISOR_RIM_RINGS = 6
};

struct mtess_pilot_ring_spec
{
	double w;
	double h;
	double drop;
	double slope;
};

static void mtess_pilot_eval_ring_vertex(
	double bx,
	double by,
	double w,
	double h,
	double drop,
	double slope,
	float out_pos[3],
	float out_nrm[3])
{
	double y = bx * w;
	double z = by * h;
	double y2 = y * y;
	double z2 = z * z;
	double x = 58.40 - 0.0105 * y2 - 0.00000385 * y2 * y2 - 0.018 * z2 - 0.000063 * z2 * z2 - drop;
	double nx = 1.0;
	double ny = 0.021 * y + 0.0000154 * y2 * y;
	double nz = 0.036 * z + 0.000252 * z2 * z;
	double nlen = sqrt(nx * nx + ny * ny + nz * nz);

	if (nlen > 1e-12)
	{
		nx /= nlen;
		ny /= nlen;
		nz /= nlen;
	}
	if (slope > 0.0 && w > 1e-6 && h > 1e-6)
	{
		double bx2 = bx * bx;
		double by2 = by * by;
		double ey = (bx2 * bx2 * bx) / w;
		double ez = (by2 * by2 * by) / h;
		double elen = sqrt(ey * ey + ez * ez);

		if (elen > 1e-12)
		{
			ey /= elen;
			ez /= elen;
			ny += slope * ey;
			nz += slope * ez;
			nlen = sqrt(nx * nx + ny * ny + nz * nz);
			if (nlen > 1e-12)
			{
				nx /= nlen;
				ny /= nlen;
				nz /= nlen;
			}
		}
	}

	out_pos[0] = (float)(x * 0.001);
	out_pos[1] = (float)(y * 0.001);
	out_pos[2] = (float)((z + 584.5) * 0.001);
	out_nrm[0] = (float)nx;
	out_nrm[1] = (float)ny;
	out_nrm[2] = (float)nz;
}

static void mtess_pilot_superellipse(int j, int n_ang, double *out_bx, double *out_by)
{
	double angle = (double)(j % n_ang) * (2.0 * MTESS_PI / (double)n_ang);
	double ca = cos(angle);
	double sa = sin(angle);
	double c2 = ca * ca;
	double s2 = sa * sa;
	double r6 = pow(c2 * c2 * c2 + s2 * s2 * s2, 1.0 / 6.0);

	if (r6 < 1e-12)
		r6 = 1.0;
	*out_bx = ca / r6;
	*out_by = sa / r6;
}

static boolean mtess_build_pilot_r4_visor_pane(
	struct model const *model,
	short node_index,
	struct mtess_attach_mesh_out *out)
{
	static struct mtess_pilot_ring_spec const pane_rings[MTESS_PILOT_VISOR_PANE_RINGS] =
	{
		{ 34.1 * 0.28, 12.37 * 0.28, 0.0,   0.0  },
		{ 34.1 * 0.56, 12.37 * 0.56, 0.0,   0.0  },
		{ 34.1 * 0.80, 12.37 * 0.80, 0.0,   0.0  },
		{ 34.1 * 1.00, 12.37 * 1.00, 0.0,   0.0  },
		{ 34.36,       12.56,        0.075, 0.46 },
		{ 34.51,       12.74,        0.37,  1.25 }
	};
	long n_ang = MTESS_PILOT_VISOR_N_ANG;
	long vcount = 1L + (long)MTESS_PILOT_VISOR_PANE_RINGS * n_ang;
	long tcount = n_ang + (long)(MTESS_PILOT_VISOR_PANE_RINGS - 1) * n_ang * 2L;
	float *pos = NULL;
	float *nrm = NULL;
	float *uv = NULL;
	unsigned short *tris = NULL;
	long r, j, ti = 0;

	(void)model;
	(void)node_index;

	pos = (float *)malloc((size_t)vcount * 3UL * sizeof(float));
	nrm = (float *)malloc((size_t)vcount * 3UL * sizeof(float));
	uv = (float *)malloc((size_t)vcount * 2UL * sizeof(float));
	tris = (unsigned short *)malloc((size_t)tcount * 3UL * sizeof(unsigned short));
	if (!pos || !nrm || !uv || !tris)
	{
		safe_free(pos);
		safe_free(nrm);
		safe_free(uv);
		safe_free(tris);
		return FALSE;
	}

	/* Vertex 0: center apex of optical visor surface */
	pos[0] = 0.0584f;
	pos[1] = 0.0f;
	pos[2] = 0.5845f;
	nrm[0] = 1.0f;
	nrm[1] = 0.0f;
	nrm[2] = 0.0f;
	uv[0] = 0.5f;
	uv[1] = 0.5f;

	for (r = 0; r < MTESS_PILOT_VISOR_PANE_RINGS; r++)
	{
		double w = pane_rings[r].w;
		double h = pane_rings[r].h;
		double drop = pane_rings[r].drop;
		double slope = pane_rings[r].slope;

		for (j = 0; j < n_ang; j++)
		{
			double bx, by;
			long vi = 1L + r * n_ang + j;

			mtess_pilot_superellipse((int)j, (int)n_ang, &bx, &by);
			mtess_pilot_eval_ring_vertex(bx, by, w, h, drop, slope, &pos[vi * 3], &nrm[vi * 3]);
			uv[vi * 2 + 0] = (float)(0.5 + 0.45 * (bx * w / 35.0));
			uv[vi * 2 + 1] = (float)(0.5 + 0.45 * (by * h / 13.0));
		}
	}

	/* Center fan with Halo CW outward winding: (center, ring0_k, ring0_i) */
	for (j = 0; j < n_ang; j++)
	{
		long k = (j + 1L) % n_ang;

		tris[ti * 3 + 0] = 0;
		tris[ti * 3 + 1] = (unsigned short)(1L + k);
		tris[ti * 3 + 2] = (unsigned short)(1L + j);
		ti++;
	}

	/* Concentric quad strips with Halo CW outward winding: (a_j, a_k, b_j), (a_k, b_k, b_j) */
	for (r = 0; r < MTESS_PILOT_VISOR_PANE_RINGS - 1; r++)
	{
		long base_a = 1L + r * n_ang;
		long base_b = 1L + (r + 1L) * n_ang;

		for (j = 0; j < n_ang; j++)
		{
			long k = (j + 1L) % n_ang;

			tris[ti * 3 + 0] = (unsigned short)(base_a + j);
			tris[ti * 3 + 1] = (unsigned short)(base_a + k);
			tris[ti * 3 + 2] = (unsigned short)(base_b + j);
			ti++;

			tris[ti * 3 + 0] = (unsigned short)(base_a + k);
			tris[ti * 3 + 1] = (unsigned short)(base_b + k);
			tris[ti * 3 + 2] = (unsigned short)(base_b + j);
			ti++;
		}
	}

	out->pos = pos;
	out->nrm = nrm;
	out->uv = uv;
	out->tris = tris;
	out->vcount = vcount;
	out->tcount = ti;
	return TRUE;
}

static boolean mtess_build_pilot_r4_visor_rim(
	struct model const *model,
	short node_index,
	struct mtess_attach_mesh_out *out)
{
	/* Starts seamlessly on the outer glass ring (34.51, 12.74, 0.37, 1.25) and
	sweeps all 5 elastomer gasket/return rings from optical.py:102-103. */
	static struct mtess_pilot_ring_spec const rim_rings[MTESS_PILOT_VISOR_RIM_RINGS] =
	{
		{ 34.51, 12.74, 0.37, 1.25 },
		{ 34.63, 12.84, 0.66, 1.80 },
		{ 34.87, 13.10, 0.67, 1.00 },
		{ 35.10, 13.35, 0.79, 1.50 },
		{ 35.25, 13.48, 1.03, 2.60 },
		{ 35.25, 13.48, 8.00, 11.0 }
	};
	long n_ang = MTESS_PILOT_VISOR_N_ANG;
	long cols = n_ang + 1L; /* duplicate seam column for continuous UVs */
	long vcount = (long)MTESS_PILOT_VISOR_RIM_RINGS * cols;
	long tcount = (long)(MTESS_PILOT_VISOR_RIM_RINGS - 1) * n_ang * 2L;
	float *pos = NULL;
	float *nrm = NULL;
	float *uv = NULL;
	unsigned short *tris = NULL;
	long r, j, ti = 0;

	(void)model;
	(void)node_index;

	pos = (float *)malloc((size_t)vcount * 3UL * sizeof(float));
	nrm = (float *)malloc((size_t)vcount * 3UL * sizeof(float));
	uv = (float *)malloc((size_t)vcount * 2UL * sizeof(float));
	tris = (unsigned short *)malloc((size_t)tcount * 3UL * sizeof(unsigned short));
	if (!pos || !nrm || !uv || !tris)
	{
		safe_free(pos);
		safe_free(nrm);
		safe_free(uv);
		safe_free(tris);
		return FALSE;
	}

	/* Map UVs squarely inside actor_human.glsl HUMAN_PROF_PILOT_BODY is_gasket:
	q.x in [438..455), q.y in [390..445) on 512x512 atlas -> satin blue-black elastomer. */
	for (r = 0; r < MTESS_PILOT_VISOR_RIM_RINGS; r++)
	{
		double w = rim_rings[r].w;
		double h = rim_rings[r].h;
		double drop = rim_rings[r].drop;
		double slope = rim_rings[r].slope;
		double u_gasket = (440.0 + 12.0 * ((double)r / (double)(MTESS_PILOT_VISOR_RIM_RINGS - 1))) / 512.0;

		for (j = 0; j < cols; j++)
		{
			double bx, by;
			double v_gasket = (394.0 + 46.0 * ((double)j / (double)n_ang)) / 512.0;
			long vi = r * cols + j;

			mtess_pilot_superellipse((int)j, (int)n_ang, &bx, &by);
			mtess_pilot_eval_ring_vertex(bx, by, w, h, drop, slope, &pos[vi * 3], &nrm[vi * 3]);
			uv[vi * 2 + 0] = (float)u_gasket;
			uv[vi * 2 + 1] = (float)v_gasket;
		}
	}

	for (r = 0; r < MTESS_PILOT_VISOR_RIM_RINGS - 1; r++)
	{
		long base_a = r * cols;
		long base_b = (r + 1L) * cols;

		for (j = 0; j < n_ang; j++)
		{
			tris[ti * 3 + 0] = (unsigned short)(base_a + j);
			tris[ti * 3 + 1] = (unsigned short)(base_a + j + 1L);
			tris[ti * 3 + 2] = (unsigned short)(base_b + j);
			ti++;

			tris[ti * 3 + 0] = (unsigned short)(base_a + j + 1L);
			tris[ti * 3 + 1] = (unsigned short)(base_b + j + 1L);
			tris[ti * 3 + 2] = (unsigned short)(base_b + j);
			ti++;
		}
	}

	out->pos = pos;
	out->nrm = nrm;
	out->uv = uv;
	out->tris = tris;
	out->vcount = vcount;
	out->tcount = ti;
	return TRUE;
}

/* Pilot R4 smoked optical lens spec (matches pilot-r4/lens.glsl: tint=(0.48,0.625,0.74),
perpendicular F0=(0.047,0.068,0.097), parallel F90=(1,1,1)). */
static struct mtess_attach_glass_spec const g_pilot_r4_visor_glass_spec =
{
	"characters\\pilot\\shaders\\pilot_visor_r4_glass",
	{ 0.48f, 0.625f, 0.74f },
	{ 1.0f, 0.047f, 0.068f, 0.097f },
	{ 1.0f, 1.0f, 1.0f, 1.0f },
	0
};

static struct mtess_bone_attachment_part_desc const g_pilot_r4_visor_parts[] =
{
	{
		"pilot_r4_visor_rim",
		MTESS_ATTACH_SHADER_EXISTING_SUBSTR,
		"pilot_body",
		NULL,
		mtess_build_pilot_r4_visor_rim
	},
	{
		"pilot_r4_visor_pane",
		MTESS_ATTACH_SHADER_SYNTHETIC_GLASS,
		NULL,
		&g_pilot_r4_visor_glass_spec,
		mtess_build_pilot_r4_visor_pane
	}
};

static struct mtess_bone_attachment_desc const g_mtess_bone_attachments[] =
{
	{
		"pilot_r4_visor",
		"characters/pilot/pilot",
		"bip01 head",
		4, 4,
		g_pilot_r4_visor_parts,
		(long)(sizeof(g_pilot_r4_visor_parts) / sizeof(g_pilot_r4_visor_parts[0]))
	}
};

#define MTESS_BONE_ATTACHMENT_COUNT (sizeof(g_mtess_bone_attachments) / sizeof(g_mtess_bone_attachments[0]))

/* Build D3D8 compressed vertex & triangle buffers for a single rigidly-skinned
bone attachment part and populate *out_part. */
static boolean mtess_build_attachment_part(
	struct model const *model,
	short head_node,
	short shader_index,
	struct mtess_attach_mesh_out const *mesh,
	char const *label,
	struct mtess_model_geometry_part *out_part)
{
	struct model_vertex_uncompressed *verts = NULL;
	real_vector3d *acc_t = NULL;
	real_vector3d *acc_b = NULL;
	void *vb_mem = NULL;
	void *ib_mem = NULL;
	boolean vb_contiguous = FALSE;
	boolean ib_contiguous = FALSE;
	unsigned long vb_bytes, ib_bytes;
	struct vertex_buffer new_vb;
	struct triangle_buffer new_ib;
	char geo_name[64];
	real uv_su, uv_sv;
	double cx = 0.0, cy = 0.0, cz = 0.0;
	long i, t;
	boolean ok = FALSE;

	if (!model || !mesh || !out_part || mesh->vcount < 3 || mesh->vcount >= UNSIGNED_SHORT_MAX ||
		mesh->tcount <= 0 || g_attach_part_backup_count >= MTESS_ATTACH_MAX_PARTS)
	{
		return FALSE;
	}

	memset(&new_vb, 0, sizeof(new_vb));
	memset(&new_ib, 0, sizeof(new_ib));

	uv_su = (model->base_map_scale.i > 1e-6f || model->base_map_scale.i < -1e-6f)
		? model->base_map_scale.i : 1.0f;
	uv_sv = (model->base_map_scale.j > 1e-6f || model->base_map_scale.j < -1e-6f)
		? model->base_map_scale.j : 1.0f;

	verts = (struct model_vertex_uncompressed *)malloc((size_t)mesh->vcount * sizeof(*verts));
	acc_t = (real_vector3d *)calloc((size_t)mesh->vcount, sizeof(*acc_t));
	acc_b = (real_vector3d *)calloc((size_t)mesh->vcount, sizeof(*acc_b));
	if (!verts || !acc_t || !acc_b)
		goto cleanup;

	for (t = 0; t < mesh->tcount; t++)
	{
		unsigned short i0 = mesh->tris[t * 3 + 0];
		unsigned short i1 = mesh->tris[t * 3 + 1];
		unsigned short i2 = mesh->tris[t * 3 + 2];
		real e1x = mesh->pos[i1 * 3 + 0] - mesh->pos[i0 * 3 + 0];
		real e1y = mesh->pos[i1 * 3 + 1] - mesh->pos[i0 * 3 + 1];
		real e1z = mesh->pos[i1 * 3 + 2] - mesh->pos[i0 * 3 + 2];
		real e2x = mesh->pos[i2 * 3 + 0] - mesh->pos[i0 * 3 + 0];
		real e2y = mesh->pos[i2 * 3 + 1] - mesh->pos[i0 * 3 + 1];
		real e2z = mesh->pos[i2 * 3 + 2] - mesh->pos[i0 * 3 + 2];
		real du1 = mesh->uv[i1 * 2 + 0] - mesh->uv[i0 * 2 + 0];
		real dv1 = mesh->uv[i1 * 2 + 1] - mesh->uv[i0 * 2 + 1];
		real du2 = mesh->uv[i2 * 2 + 0] - mesh->uv[i0 * 2 + 0];
		real dv2 = mesh->uv[i2 * 2 + 1] - mesh->uv[i0 * 2 + 1];
		real det = du1 * dv2 - du2 * dv1;

		if (fabs((double)det) > 1e-12)
		{
			real s = (det >= 0.0f) ? 1.0f : -1.0f;
			real tx = (dv2 * e1x - dv1 * e2x) * s;
			real ty = (dv2 * e1y - dv1 * e2y) * s;
			real tz = (dv2 * e1z - dv1 * e2z) * s;
			real bx = (-du2 * e1x + du1 * e2x) * s;
			real by = (-du2 * e1y + du1 * e2y) * s;
			real bz = (-du2 * e1z + du1 * e2z) * s;

			acc_t[i0].i += tx; acc_t[i0].j += ty; acc_t[i0].k += tz;
			acc_t[i1].i += tx; acc_t[i1].j += ty; acc_t[i1].k += tz;
			acc_t[i2].i += tx; acc_t[i2].j += ty; acc_t[i2].k += tz;

			acc_b[i0].i += bx; acc_b[i0].j += by; acc_b[i0].k += bz;
			acc_b[i1].i += bx; acc_b[i1].j += by; acc_b[i1].k += bz;
			acc_b[i2].i += bx; acc_b[i2].j += by; acc_b[i2].k += bz;
		}
	}

	for (i = 0; i < mesh->vcount; i++)
	{
		struct model_vertex_uncompressed *dst = &verts[i];
		real_vector3d n, tv, bv, cross_nt;
		real dot_nt, hand;

		dst->position.x = mesh->pos[i * 3 + 0];
		dst->position.y = mesh->pos[i * 3 + 1];
		dst->position.z = mesh->pos[i * 3 + 2];
		cx += (double)dst->position.x;
		cy += (double)dst->position.y;
		cz += (double)dst->position.z;

		n.i = mesh->nrm[i * 3 + 0];
		n.j = mesh->nrm[i * 3 + 1];
		n.k = mesh->nrm[i * 3 + 2];
		vec3_ensure_unit(&n, 1.0f, 0.0f, 0.0f);

		tv = acc_t[i];
		dot_nt = vec3_dot(&n, &tv);
		tv.i -= n.i * dot_nt;
		tv.j -= n.j * dot_nt;
		tv.k -= n.k * dot_nt;
		if (vec3_normalize(&tv) <= 1e-6f)
		{
			real_vector3d ref;

			ref.i = (fabs((double)n.i) < 0.9) ? 1.0f : 0.0f;
			ref.j = (fabs((double)n.i) < 0.9) ? 0.0f : 1.0f;
			ref.k = 0.0f;
			vec3_cross(&n, &ref, &tv);
			vec3_ensure_unit(&tv, 0.0f, 1.0f, 0.0f);
		}
		vec3_cross(&n, &tv, &cross_nt);
		hand = (vec3_dot(&cross_nt, &acc_b[i]) < 0.0f) ? -1.0f : 1.0f;
		bv.i = cross_nt.i * hand;
		bv.j = cross_nt.j * hand;
		bv.k = cross_nt.k * hand;
		vec3_ensure_unit(&bv, 0.0f, 0.0f, 1.0f);

		dst->normal = n;
		dst->tangent = tv;
		dst->binormal = bv;
		/* Pre-divide by model->base_map_scale so both the Xbox vertex shader and
		world_rt_game.c reconstruct the exact target UV from compressed int16s. */
		dst->texcoord.x = mesh->uv[i * 2 + 0] / uv_su;
		dst->texcoord.y = mesh->uv[i * 2 + 1] / uv_sv;
		dst->nodes[0] = head_node;
		dst->nodes[1] = head_node;
		dst->node_weights[0] = 1.0f;
		dst->node_weights[1] = 0.0f;
	}

	vb_bytes = (unsigned long)mesh->vcount * (unsigned long)sizeof(struct model_vertex_compressed);
	ib_bytes = (unsigned long)mesh->tcount * 3UL * (unsigned long)sizeof(unsigned short);
	vb_mem = geometry_mem_alloc(vb_bytes, &vb_contiguous);
	ib_mem = geometry_mem_alloc(ib_bytes, &ib_contiguous);
	if (!vb_mem || !ib_mem)
		goto cleanup;

	rasterizer_geometry_compress_vertices(
		_rasterizer_vertex_type_model_uncompressed,
		mesh->vcount,
		vb_mem,
		(long)vb_bytes,
		verts,
		mesh->vcount * (long)sizeof(struct model_vertex_uncompressed));
	memcpy(ib_mem, mesh->tris, (size_t)ib_bytes);

	snprintf(geo_name, sizeof(geo_name), "%s vb %ld", label, g_attach_part_backup_count);
	d3d8_geometry_named(vb_mem, vb_bytes, geo_name);
	snprintf(geo_name, sizeof(geo_name), "%s ib %ld", label, g_attach_part_backup_count);
	d3d8_geometry_named(ib_mem, ib_bytes, geo_name);

	if (!rasterizer_vertex_buffer_new(&new_vb, _rasterizer_vertex_type_model_compressed,
			mesh->vcount, vb_mem, (long)vb_bytes) ||
		!rasterizer_triangle_buffer_new(&new_ib, _triangle_buffer_type_triangles,
			mesh->tcount, ib_mem))
	{
		if (new_ib.hardware_format)
			rasterizer_triangle_buffer_delete(&new_ib);
		if (new_vb.hardware_format)
			rasterizer_vertex_buffer_delete(&new_vb);
		goto cleanup;
	}

	{
		struct mtess_attach_part_backup *pb = &g_attach_part_backups[g_attach_part_backup_count++];

		pb->vertex_buffer = new_vb;
		pb->triangle_buffer = new_ib;
		pb->vb_mem = vb_mem;
		pb->vb_contiguous = vb_contiguous;
		pb->ib_mem = ib_mem;
		pb->ib_contiguous = ib_contiguous;
	}

	memset(out_part, 0, sizeof(*out_part));
	out_part->flags = 0;
	out_part->shader_index = shader_index;
	out_part->previous_part_index = -1;
	out_part->next_part_index = -1;
	out_part->centroid_primary_node_index = head_node;
	out_part->centroid_secondary_node_index = head_node;
	out_part->centroid_primary_node_weight = 1.0f;
	out_part->centroid_secondary_node_weight = 0.0f;
	out_part->centroid.x = (real)(cx / (double)mesh->vcount);
	out_part->centroid.y = (real)(cy / (double)mesh->vcount);
	out_part->centroid.z = (real)(cz / (double)mesh->vcount);
	out_part->vertex_buffer = new_vb;
	out_part->triangle_buffer = new_ib;

	vb_mem = NULL;
	ib_mem = NULL;
	ok = TRUE;

cleanup:
	if (vb_mem)
	{
		d3d8_geometry_unnamed(vb_mem);
		geometry_mem_free(vb_mem, vb_contiguous);
	}
	if (ib_mem)
	{
		d3d8_geometry_unnamed(ib_mem);
		geometry_mem_free(ib_mem, ib_contiguous);
	}
	safe_free(acc_b);
	safe_free(acc_t);
	safe_free(verts);
	return ok;
}

static void mtess_append_bone_attachments(struct model *model, char const *model_name)
{
	char folded[256];
	size_t di;

	if (!model || !model_name || !model->nodes.address || model->nodes.count <= 0 ||
		!model->geometries.address || model->geometries.count <= 0 ||
		!model->regions.address || model->regions.count <= 0 ||
		!model->shaders.address || model->shaders.count <= 0)
	{
		return;
	}

	fold_tag_name(model_name, folded, sizeof(folded));

	for (di = 0; di < MTESS_BONE_ATTACHMENT_COUNT; di++)
	{
		struct mtess_bone_attachment_desc const *desc = &g_mtess_bone_attachments[di];
		short head_node;
		short geom_ids[MAXIMUM_REGIONS_PER_MODEL * 5];
		long geom_id_count = 0;
		long r_idx, g_i, p_i;
		short resolved_shaders[16];
		long total_tris = 0, total_verts = 0;
		long added_geoms = 0;

		if (strcmp(folded, desc->model_match) != 0)
			continue;
		if (desc->part_count <= 0 || desc->part_count > 16)
			continue;

		head_node = mtess_find_model_node(model, desc->bone_name);
		if (head_node == NONE)
		{
			platform_log("model_attach: %s skipped (%s: node '%s' not found)",
				desc->name, model_name, desc->bone_name);
			continue;
		}

		/* Collect unique geometry indices referenced in [min_lod .. max_lod]. */
		for (r_idx = 0; r_idx < model->regions.count; r_idx++)
		{
			struct model_region const *region = TAG_BLOCK_GET_ELEMENT(&model->regions, r_idx, struct model_region);
			long perm_idx;

			if (!region || !region->permutations.address || region->permutations.count <= 0)
				continue;
			for (perm_idx = 0; perm_idx < region->permutations.count; perm_idx++)
			{
				struct model_region_permutation const *perm =
					TAG_BLOCK_GET_ELEMENT(&region->permutations, perm_idx, struct model_region_permutation);
				long lod;

				if (!perm)
					continue;
				for (lod = desc->max_lod; lod >= desc->min_lod; lod--)
				{
					short gidx;
					long k;
					boolean dup = FALSE;

					if (lod < 0 || lod >= 5)
						continue;
					gidx = perm->geometry_indices[lod];
					if (!VALID_INDEX(gidx, model->geometries.count))
						continue;
					for (k = 0; k < geom_id_count; k++)
					{
						if (geom_ids[k] == gidx)
						{
							dup = TRUE;
							break;
						}
					}
					if (!dup && geom_id_count < (long)(sizeof(geom_ids) / sizeof(geom_ids[0])))
						geom_ids[geom_id_count++] = gidx;
				}
			}
		}
		if (geom_id_count <= 0)
			continue;

		/* Resolve or synthesize shaders for every attachment part. */
		for (p_i = 0; p_i < desc->part_count; p_i++)
		{
			struct mtess_bone_attachment_part_desc const *pdesc = &desc->parts[p_i];

			resolved_shaders[p_i] = NONE;
			if (pdesc->shader_mode == MTESS_ATTACH_SHADER_EXISTING_SUBSTR)
			{
				resolved_shaders[p_i] = mtess_find_model_shader_substr(model, pdesc->shader_match);
			}
			else if (pdesc->shader_mode == MTESS_ATTACH_SHADER_SYNTHETIC_GLASS && pdesc->glass_spec)
			{
				long tag_index = mtess_register_synthetic_glass_shader(pdesc->glass_spec);

				if (tag_index != NONE)
					resolved_shaders[p_i] = mtess_append_model_shader(model, tag_index, pdesc->glass_spec->tag_name);
			}
		}

		/* Append attachment parts to each unique hero geometry. */
		for (g_i = 0; g_i < geom_id_count; g_i++)
		{
			struct mtess_model_geometry *geom =
				TAG_BLOCK_GET_ELEMENT(&model->geometries, geom_ids[g_i], struct mtess_model_geometry);
			long old_parts, new_part_slots = 0, added_here = 0;
			struct mtess_model_geometry_part *new_arr;
			long bi, found_backup = -1;

			if (!geom || !geom->parts.address || geom->parts.count < 0)
				continue;
			old_parts = geom->parts.count;
			for (p_i = 0; p_i < desc->part_count; p_i++)
			{
				if (resolved_shaders[p_i] != NONE && desc->parts[p_i].build_mesh)
					new_part_slots++;
			}
			if (new_part_slots <= 0 || old_parts + new_part_slots > MAXIMUM_PARTS_PER_MODEL_GEOMETRY)
				continue;

			for (bi = 0; bi < g_attach_geom_backup_count; bi++)
			{
				if (g_attach_geom_backups[bi].geom == geom)
				{
					found_backup = bi;
					break;
				}
			}
			if (found_backup < 0 && g_attach_geom_backup_count >= MTESS_ATTACH_MAX_GEOMS)
				continue;

			new_arr = (struct mtess_model_geometry_part *)calloc((size_t)(old_parts + new_part_slots), sizeof(*new_arr));
			if (!new_arr)
				continue;
			if (old_parts > 0)
				memcpy(new_arr, geom->parts.address, (size_t)old_parts * sizeof(*new_arr));

			for (p_i = 0; p_i < desc->part_count; p_i++)
			{
				struct mtess_bone_attachment_part_desc const *pdesc = &desc->parts[p_i];
				struct mtess_attach_mesh_out mesh_out;

				if (resolved_shaders[p_i] == NONE || !pdesc->build_mesh)
					continue;
				memset(&mesh_out, 0, sizeof(mesh_out));
				if (!pdesc->build_mesh(model, head_node, &mesh_out))
					continue;
				if (mtess_build_attachment_part(model, head_node, resolved_shaders[p_i],
						&mesh_out, pdesc->label, &new_arr[old_parts + added_here]))
				{
					added_here++;
					total_tris += mesh_out.tcount;
					total_verts += mesh_out.vcount;
				}
				safe_free(mesh_out.pos);
				safe_free(mesh_out.nrm);
				safe_free(mesh_out.uv);
				safe_free(mesh_out.tris);
			}

			if (added_here <= 0)
			{
				free(new_arr);
				continue;
			}

			if (found_backup < 0)
			{
				struct mtess_attach_geom_backup *gb = &g_attach_geom_backups[g_attach_geom_backup_count++];

				gb->geom = geom;
				gb->orig_address = geom->parts.address;
				gb->orig_count = old_parts;
				gb->new_mem = new_arr;
			}
			else
			{
				free(g_attach_geom_backups[found_backup].new_mem);
				g_attach_geom_backups[found_backup].new_mem = new_arr;
			}
			geom->parts.address = new_arr;
			geom->parts.count = old_parts + added_here;
			added_geoms++;
		}

		if (added_geoms > 0)
		{
			platform_log("model_attach: %s attached to %s node '%s' (%d) across %ld geom(s) (%ld verts, %ld tris)",
				desc->name, model_name, desc->bone_name, (int)head_node, added_geoms, total_verts, total_tris);
		}
	}
}

static void mtess_unload_bone_attachments(void)
{
	long i;

	/* 1. Delete D3D8 buffers and free geometry memory of appended parts. */
	for (i = g_attach_part_backup_count - 1; i >= 0; i--)
	{
		struct mtess_attach_part_backup *pb = &g_attach_part_backups[i];

		rasterizer_triangle_buffer_delete(&pb->triangle_buffer);
		rasterizer_vertex_buffer_delete(&pb->vertex_buffer);
		if (pb->vb_mem)
		{
			d3d8_geometry_unnamed(pb->vb_mem);
			geometry_mem_free(pb->vb_mem, pb->vb_contiguous);
		}
		if (pb->ib_mem)
		{
			d3d8_geometry_unnamed(pb->ib_mem);
			geometry_mem_free(pb->ib_mem, pb->ib_contiguous);
		}
	}
	g_attach_part_backup_count = 0;

	/* 2. Restore original geometry->parts blocks before g_backups unwinds. */
	for (i = g_attach_geom_backup_count - 1; i >= 0; i--)
	{
		struct mtess_attach_geom_backup *gb = &g_attach_geom_backups[i];

		if (gb->geom)
		{
			gb->geom->parts.address = gb->orig_address;
			gb->geom->parts.count = gb->orig_count;
		}
		safe_free(gb->new_mem);
	}
	g_attach_geom_backup_count = 0;

	/* 3. Restore original model->shaders blocks. */
	for (i = g_attach_shader_backup_count - 1; i >= 0; i--)
	{
		struct mtess_attach_shader_backup *sb = &g_attach_shader_backups[i];

		if (sb->model)
		{
			sb->model->shaders.address = sb->orig_address;
			sb->model->shaders.count = sb->orig_count;
		}
		safe_free(sb->new_mem);
	}
	g_attach_shader_backup_count = 0;

	/* 4. Restore original tag table and free synthetic shader definitions. */
	if (g_attach_orig_tag_instances)
	{
		cache_files_set_tag_instances(g_attach_orig_tag_instances, g_attach_orig_tag_count);
		g_attach_orig_tag_instances = NULL;
		g_attach_orig_tag_count = 0;
	}
	safe_free(g_attach_grown_tag_instances);
	for (i = g_attach_synth_count - 1; i >= 0; i--)
	{
		safe_free(g_attach_synth_defs[i]);
		safe_free(g_attach_synth_names[i]);
	}
	g_attach_synth_count = 0;
}

/* ---------- public code */

void model_tessellate_tags_loaded(void)
{
	struct mtess_global_stats global_stats;
	struct mtess_study_stats study_stats[MTESS_STUDY_COUNT];
	boolean tess_on = model_tessellation_enabled();
	boolean attach_on = model_attachments_enabled();
	long tag_idx;
	size_t si;

	if (!tess_on && !attach_on)
		return;
	if (!global_d3d_device || !global_tag_instances || global_tag_count <= 0)
		return;

	memset(&global_stats, 0, sizeof(global_stats));
	memset(study_stats, 0, sizeof(study_stats));
	for (si = 0; si < MTESS_STUDY_COUNT; si++)
	{
		if (strcmp(g_mtess_studies[si].name, "scenery_rock") == 0)
			study_stats[si].last_variant = SCENERY_ROCK_PROFILE_FOREST;
	}

	if (tess_on)
	for (tag_idx = 0; tag_idx < global_tag_count; tag_idx++)
	{
		struct cache_file_tag_instance const *inst = &global_tag_instances[tag_idx];
		struct mtess_study_desc const *study = NULL;
		struct mtess_model_ctx ctx;
		struct model *model;
		size_t study_idx = MTESS_STUDY_COUNT;
		long s_idx, r_idx;

		if (g_backup_count >= MTESS_MAX_BACKUPS)
			break;
		if (inst->group_tag != MODELS_GROUP_TAG || !inst->base_address || !inst->name || !inst->name[0])
			continue;

		memset(&ctx, 0, sizeof(ctx));
		ctx.raw_name = inst->name;
		ctx.global = &global_stats;
		fold_tag_name(inst->name, ctx.folded_name, sizeof(ctx.folded_name));

		for (si = 0; si < MTESS_STUDY_COUNT; si++)
		{
			struct mtess_study_desc const *cand = &g_mtess_studies[si];

			if (cand->is_enabled && !cand->is_enabled())
				continue;
			if (cand->prefix && strncmp(ctx.folded_name, cand->prefix, strlen(cand->prefix)) != 0)
				continue;
			if (cand->match_model && !cand->match_model(ctx.raw_name, ctx.folded_name, &ctx.model_variant))
				continue;
			study = cand;
			study_idx = si;
			break;
		}
		if (!study)
			continue;

		model = (struct model *)inst->base_address;
		if (model->shaders.count <= 0 || model->shaders.count > MAXIMUM_SHADERS_PER_MODEL || !model->shaders.address ||
			model->geometries.count <= 0 || model->geometries.count > MAXIMUM_GEOMETRIES_PER_MODEL || !model->geometries.address ||
			model->regions.count <= 0 || model->regions.count > MAXIMUM_REGIONS_PER_MODEL || !model->regions.address)
		{
			continue;
		}
		ctx.model = model;
		ctx.uv_su = (model->base_map_scale.i > 1e-6f || model->base_map_scale.i < -1e-6f)
			? (float)model->base_map_scale.i : 1.0f;
		ctx.uv_sv = (model->base_map_scale.j > 1e-6f || model->base_map_scale.j < -1e-6f)
			? (float)model->base_map_scale.j : 1.0f;

		for (s_idx = 0; s_idx < model->shaders.count; s_idx++)
		{
			struct mtess_model_shader_reference const *sref =
				TAG_BLOCK_GET_ELEMENT(&model->shaders, s_idx, struct mtess_model_shader_reference);
			char const *sname = NULL;
			boolean is_transparent = FALSE;
			boolean is_decal = FALSE;

			ctx.shader_skip[s_idx] = FALSE;
			ctx.shader_role[s_idx] = 0;
			if (!sref)
			{
				ctx.shader_skip[s_idx] = TRUE;
				continue;
			}
			if (sref->shader.index != NONE && tag_index_is_group(sref->shader.index, SHADER_DEFINITION_TAG))
			{
				struct shader *shader = shader_definition_get(sref->shader.index);

				sname = tag_get_name(sref->shader.index);
				if (shader)
				{
					is_transparent = shader_type_is_transparent(shader->base.type);
					is_decal = shader_is_decal(shader);
					if ((is_transparent && !(study->flags & MTESS_STUDY_FLAG_ALLOW_TRANSPARENT)) ||
						(is_decal && !(study->flags & MTESS_STUDY_FLAG_ALLOW_DECAL)))
					{
						ctx.shader_skip[s_idx] = TRUE;
					}
				}
			}
			else if (sref->shader.name)
			{
				sname = sref->shader.name;
			}

			if (!ctx.shader_skip[s_idx] && sname &&
				(study->flags & MTESS_STUDY_FLAG_SKIP_BY_NAME) &&
				shader_name_should_skip(sname))
			{
				ctx.shader_skip[s_idx] = TRUE;
			}

			if (!ctx.shader_skip[s_idx] && study->classify_shader)
			{
				ctx.shader_role[s_idx] = study->classify_shader(
					&ctx, sname, is_transparent, is_decal, &ctx.shader_skip[s_idx]);
			}
		}

		for (r_idx = 0; r_idx < model->regions.count; r_idx++)
		{
			struct model_region const *region = TAG_BLOCK_GET_ELEMENT(&model->regions, r_idx, struct model_region);
			long perm_idx;

			if (!region || region->permutations.count <= 0 || !region->permutations.address)
				continue;
			for (perm_idx = 0; perm_idx < region->permutations.count; perm_idx++)
			{
				struct model_region_permutation const *perm =
					TAG_BLOCK_GET_ELEMENT(&region->permutations, perm_idx, struct model_region_permutation);
				long lod_slot;

				if (!perm)
					continue;
				for (lod_slot = (long)study->max_lod; lod_slot >= (long)study->min_lod; lod_slot--)
				{
					short geom_idx = perm->geometry_indices[lod_slot];
					struct mtess_model_geometry *geom;
					long part_idx;

					if (!VALID_INDEX(geom_idx, model->geometries.count))
						continue;
					geom = TAG_BLOCK_GET_ELEMENT(&model->geometries, geom_idx, struct mtess_model_geometry);
					if (!geom || geom->parts.count <= 0 || geom->parts.count > MAXIMUM_PARTS_PER_MODEL_GEOMETRY ||
						!geom->parts.address)
					{
						continue;
					}
					for (part_idx = 0; part_idx < geom->parts.count; part_idx++)
					{
						struct mtess_model_geometry_part *part =
							TAG_BLOCK_GET_ELEMENT(&geom->parts, part_idx, struct mtess_model_geometry_part);

						if (g_backup_count >= MTESS_MAX_BACKUPS)
							break;
						if (!part || !VALID_INDEX(part->shader_index, model->shaders.count))
							continue;
						if (ctx.shader_skip[part->shader_index])
							continue;
						if (part_already_backed_up(part))
							continue;
						if (warthog_tires_3d_part_modified(part))
							continue;
						if (TEST_FLAG(part->flags, _mtess_part_stripped_bit))
							continue;
						if ((part->vertex_buffer.type != _rasterizer_vertex_type_model_compressed &&
							 part->vertex_buffer.type != _rasterizer_vertex_type_model_uncompressed) ||
							!part->vertex_buffer.hardware_format ||
							part->vertex_buffer.count < 3 ||
							part->vertex_buffer.count >= UNSIGNED_SHORT_MAX)
						{
							continue;
						}
						if (!part->triangle_buffer.hardware_format ||
							part->triangle_buffer.count <= 0 ||
							(part->triangle_buffer.type != _triangle_buffer_type_triangles &&
							 part->triangle_buffer.type != _triangle_buffer_type_precompiled_strip))
						{
							continue;
						}

						study->refine_part(&ctx, part, ctx.shader_role[part->shader_index],
							lod_slot, &study_stats[study_idx]);
					}

					if (study->flags & MTESS_STUDY_FLAG_HIGHEST_LOD_ONLY)
						break;
				}
			}
		}

		safe_free(ctx.frag_lod0_upper_tris);
		safe_free(ctx.frag_lod0_upper_pos);

		if (ctx.model_had_smoothed)
			global_stats.smoothed_models++;
		if (ctx.model_touched)
			study_stats[study_idx].models++;
	}

	if (global_stats.smoothed_parts > 0 || global_stats.beveled_parts > 0)
	{
		platform_log("model_tessellate: smoothed %ld parts, beveled %ld FP hard-surface parts (%ld convex edges) across %ld models (%ld -> %ld tris)",
			global_stats.smoothed_parts, global_stats.beveled_parts, global_stats.total_beveled_edges,
			global_stats.smoothed_models, global_stats.total_old_tris, global_stats.total_new_tris);
	}
	if (global_stats.shotgun_profile_verts > 0 || global_stats.pistol_profile_verts > 0 || global_stats.launcher_profile_verts > 0)
	{
		platform_log("model_tessellate: FP rest-space profiles refined %ld shotgun, %ld pistol, %ld launcher R5 verts",
			global_stats.shotgun_profile_verts, global_stats.pistol_profile_verts, global_stats.launcher_profile_verts);
	}
	for (si = 0; si < MTESS_STUDY_COUNT; si++)
	{
		struct mtess_study_desc const *study = &g_mtess_studies[si];
		struct mtess_study_stats const *st = &study_stats[si];

		if (st->parts <= 0)
			continue;
		if (strcmp(study->name, "scenery_rock") == 0)
		{
			platform_log("scenery_rock: refined %ld boulder parts across %ld models [%s] (%ld -> %ld tris)",
				st->parts, st->models, scenery_rock_profile_name(st->last_variant), st->old_tris, st->new_tris);
		}
		else if (strcmp(study->name, "scenery_flora") == 0)
		{
			platform_log("scenery_flora: refined %ld flora parts across %ld models (%ld -> %ld tris)",
				st->parts, st->models, st->old_tris, st->new_tris);
		}
		else if (strcmp(study->name, "scenery_frag") == 0)
		{
			platform_log("scenery_frag: rebuilt %ld frag grenade R2 parts (%ld -> %ld tris)",
				st->parts, st->old_tris, st->new_tris);
		}
		else if (!(study->flags & MTESS_STUDY_FLAG_CUSTOM_LOG))
		{
			platform_log("%s: refined %ld %s parts (%ld -> %ld tris)",
				study->name, st->parts, study->log_label ? study->log_label : study->name,
				st->old_tris, st->new_tris);
		}
	}
	if (global_stats.scorpion_parts > 0)
	{
		platform_log("scenery_scorpion: refined %ld Scorpion R4 hull parts (%ld -> %ld tris)",
			global_stats.scorpion_parts, global_stats.scorpion_old_tris, global_stats.scorpion_new_tris);
	}

	/* Run unified data-driven bone attachments after tessellation so any
	reallocated geom->parts blocks copy already-refined parts cleanly and
	unwind in strict LIFO order before g_backups on map unload. */
	if (attach_on)
	{
		long initial_tag_count = global_tag_count;

		for (tag_idx = 0; tag_idx < initial_tag_count; tag_idx++)
		{
			struct cache_file_tag_instance const *inst = &global_tag_instances[tag_idx];

			if (inst->group_tag != MODELS_GROUP_TAG || !inst->base_address || !inst->name || !inst->name[0])
				continue;
			mtess_append_bone_attachments((struct model *)inst->base_address, inst->name);
		}
	}
}

void model_tessellate_tags_unloaded(void)
{
	long i;

	mtess_unload_bone_attachments();

	for (i = g_backup_count - 1; i >= 0; i--)
	{
		struct mtess_backup *b = &g_backups[i];

		if (b->part)
		{
			rasterizer_triangle_buffer_delete(&b->part->triangle_buffer);
			rasterizer_vertex_buffer_delete(&b->part->vertex_buffer);
			b->part->vertex_buffer = b->orig_vertex_buffer;
			b->part->triangle_buffer = b->orig_triangle_buffer;
		}
		if (b->vb_mem)
		{
			d3d8_geometry_unnamed(b->vb_mem);
			geometry_mem_free(b->vb_mem, b->vb_contiguous);
		}
		if (b->ib_mem)
		{
			d3d8_geometry_unnamed(b->ib_mem);
			geometry_mem_free(b->ib_mem, b->ib_contiguous);
		}
	}
	g_backup_count = 0;
}
