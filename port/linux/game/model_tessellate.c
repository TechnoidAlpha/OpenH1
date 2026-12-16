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

/* ---------- constants */

enum
{
	_mtess_part_stripped_bit = 0,
	_mtess_target_none = 0,
	_mtess_target_fp_weapon = 1,
	_mtess_target_vehicle = 2,
	MTESS_MAX_BACKUPS = 512,
	MTESS_K3_MAX_TRIS = 650,
	MTESS_MAX_ORIG_TRIS = 4000,
	MTESS_MAX_SUBDIV_TRIS = 32000,
	MTESS_MAX_SUBDIV_VERTS = 48000,
};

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

static int classify_target_model(char const *name)
{
	/* Keep PN-tessellation strictly for smooth organic/curved Covenant 1P
	weapons; hard-surface angular UNSC weapons (assault rifle, pistol, sniper
	rifle, shotgun, rocket launcher — 1P and 3P) keep crisp machined silhouettes. */
	static char const *const fp_weapons[] =
	{
		"weapons/plasma rifle/fp/fp",
		"weapons/plasma pistol/fp/fp",
		"weapons/needler/fp/fp",
	};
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
	char folded[256];
	size_t i;

	if (!name || !name[0])
		return _mtess_target_none;

	fold_tag_name(name, folded, sizeof(folded));

	for (i = 0; i < sizeof(fp_weapons) / sizeof(fp_weapons[0]); i++)
	{
		if (strcmp(folded, fp_weapons[i]) == 0)
			return _mtess_target_fp_weapon;
	}

	if (strstr(folded, "/effects/") != NULL || strstr(folded, "/projectiles/") != NULL)
		return _mtess_target_none;

	for (i = 0; i < sizeof(vehicle_prefixes) / sizeof(vehicle_prefixes[0]); i++)
	{
		size_t plen = strlen(vehicle_prefixes[i]);

		if (strncmp(folded, vehicle_prefixes[i], plen) == 0)
			return _mtess_target_vehicle;
	}

	if (strncmp(folded, "vehicles/", 9) == 0 && strstr(folded, "rwarthog") != NULL)
		return _mtess_target_vehicle;

	return _mtess_target_none;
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

/* ---------- public code */

void model_tessellate_tags_loaded(void)
{
	long tag_idx;
	long smoothed_parts = 0;
	long smoothed_models = 0;
	long total_old_tris = 0;
	long total_new_tris = 0;

	if (!model_tessellation_enabled())
		return;
	if (!global_d3d_device || !global_tag_instances || global_tag_count <= 0)
		return;

	for (tag_idx = 0; tag_idx < global_tag_count; tag_idx++)
	{
		struct cache_file_tag_instance const *inst = &global_tag_instances[tag_idx];
		struct model *model;
		boolean shader_skip[MAXIMUM_SHADERS_PER_MODEL];
		boolean model_had_smoothed = FALSE;
		int target_kind;
		long s_idx, r_idx;

		if (g_backup_count >= MTESS_MAX_BACKUPS)
			break;
		if (inst->group_tag != MODELS_GROUP_TAG || !inst->base_address)
			continue;

		target_kind = classify_target_model(inst->name);
		if (target_kind == _mtess_target_none)
			continue;

		model = (struct model *)inst->base_address;
		if (model->shaders.count <= 0 || model->shaders.count > MAXIMUM_SHADERS_PER_MODEL || !model->shaders.address ||
			model->geometries.count <= 0 || model->geometries.count > MAXIMUM_GEOMETRIES_PER_MODEL || !model->geometries.address ||
			model->regions.count <= 0 || model->regions.count > MAXIMUM_REGIONS_PER_MODEL || !model->regions.address)
		{
			continue;
		}

		for (s_idx = 0; s_idx < model->shaders.count; s_idx++)
		{
			struct mtess_model_shader_reference const *sref =
				TAG_BLOCK_GET_ELEMENT(&model->shaders, s_idx, struct mtess_model_shader_reference);
			char const *sname = NULL;

			shader_skip[s_idx] = FALSE;
			if (!sref)
			{
				shader_skip[s_idx] = TRUE;
				continue;
			}
			if (sref->shader.index != NONE && tag_index_is_group(sref->shader.index, SHADER_DEFINITION_TAG))
			{
				struct shader *shader = shader_definition_get(sref->shader.index);

				sname = tag_get_name(sref->shader.index);
				if (shader && (shader_type_is_transparent(shader->base.type) || shader_is_decal(shader)))
					shader_skip[s_idx] = TRUE;
			}
			else if (sref->shader.name)
			{
				sname = sref->shader.name;
			}

			if (!shader_skip[s_idx] && sname && shader_name_should_skip(sname))
				shader_skip[s_idx] = TRUE;
		}

		/* Inspect high-detail geometries (super-high [4] and high [3]) */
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
				for (lod_slot = 4; lod_slot >= 3; lod_slot--)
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
						long old_tris = 0, new_tris = 0;

						if (g_backup_count >= MTESS_MAX_BACKUPS)
							break;
						if (!part || !VALID_INDEX(part->shader_index, model->shaders.count))
							continue;
						if (shader_skip[part->shader_index])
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

						if (process_model_part(part, &old_tris, &new_tris))
						{
							smoothed_parts++;
							total_old_tris += old_tris;
							total_new_tris += new_tris;
							model_had_smoothed = TRUE;
						}
					}
				}
			}
		}

		if (model_had_smoothed)
			smoothed_models++;
	}

	if (smoothed_parts > 0)
	{
		platform_log("model_tessellate: smoothed %ld parts across %ld models (%ld -> %ld tris)",
			smoothed_parts, smoothed_models, total_old_tris, total_new_tris);
	}
}

void model_tessellate_tags_unloaded(void)
{
	long i;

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
