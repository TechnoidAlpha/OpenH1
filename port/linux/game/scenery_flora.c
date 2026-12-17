/*
SCENERY_FLORA.C

Runtime map-load geometry refinement for Halo CE flora (trees, pines, stumps,
fallen trunks, ferns, snow bushes, broadleaf and swamp plants, volcanic plants).

Strict C89 (gnu89) port of Astra's tools/scenery/{tree_form.py,shrub_form.py,pine.py}
using vendored musl double-precision math (<math.h> -> halo_math.h), preserving
Halo CE CW outward triangle winding, exact UV atlas mapping, and multi-bone
vertex skinning provenance within real-time per-part triangle budgets.
*/

#ifndef SCENERY_FLORA_STANDALONE
#include "cseries.h"
#endif

#include "scenery_flora.h"

#include <float.h>
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* ---------- constants */

#define FLORA_PI 3.14159265358979323846
#define FLORA_WELD_EPS 1e-6
#define FLORA_WELD_CELL 2.5e-6
#define FLORA_DEGEN_AREA_EPS 1e-13
#define FLORA_MAX_VERTS 60000L
#define FLORA_DEFAULT_MAX_TRIS 6000L

static const char *const g_flora_species_names[12] =
{
	"leafy_tree",
	"pine",
	"snow_pine",
	"desert_tree",
	"stump",
	"wall_tree",
	"fern",
	"snow_bush",
	"swamp_plant",
	"yellow_plant",
	"broadleaf",
	"fallen_trunk"
};

/* ---------- structures */

struct flora_mesh
{
	double *pos;          /* vcount * 3 */
	double *uv;           /* vcount * 2 (scaled UV space) */
	double *nrm;          /* vcount * 3 */
	double *orig_pos;     /* vcount * 3 (pre-displacement reference) */
	long *src_vert;       /* vcount (parent/nearest input vertex index) */
	unsigned short *tris; /* tcount * 3 (CW outward) */
	long vcount;
	long vcap;
	long tcount;
	long tcap;
};

struct flora_edge_pair
{
	unsigned short lo;
	unsigned short hi;
};

struct flora_vert_edge_entry
{
	unsigned short u_lo;
	unsigned short u_hi;
	long mid_vert;
};

struct flora_weld_edge_entry
{
	long w_lo;
	long w_hi;
	long count;
};

struct flora_geometry
{
	double *points;        /* wcount * 3 */
	long wcount;
	long *chart;           /* vcount */
	long *triangles;       /* tcount * 3 */
	long *edges;           /* ecount * 2 */
	long ecount;
	unsigned char *locked; /* wcount */
};

/* ---------- small helpers */

static void flora_safe_free(void *ptr)
{
	if (ptr)
		free(ptr);
}

static int flora_is_finite(double v)
{
	return (v == v && v >= -DBL_MAX && v <= DBL_MAX);
}

static double flora_min(double a, double b)
{
	return (a < b) ? a : b;
}

static double flora_max(double a, double b)
{
	return (a > b) ? a : b;
}

static double flora_clamp(double x, double lo, double hi)
{
	if (x < lo)
		return lo;
	if (x > hi)
		return hi;
	return x;
}

static double flora_sign(double x)
{
	if (x > 0.0)
		return 1.0;
	if (x < 0.0)
		return -1.0;
	return 0.0;
}

static void flora_cross(
	double ax, double ay, double az,
	double bx, double by, double bz,
	double *ox, double *oy, double *oz)
{
	*ox = ay * bz - az * by;
	*oy = az * bx - ax * bz;
	*oz = ax * by - ay * bx;
}

static double flora_dot3(const double a[3], const double b[3])
{
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static double flora_unit3(double v[3])
{
	double len = sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);

	if (len > 1e-12)
	{
		double inv = 1.0 / len;

		v[0] *= inv;
		v[1] *= inv;
		v[2] *= inv;
		return len;
	}
	v[0] = 0.0;
	v[1] = 0.0;
	v[2] = 1.0;
	return 0.0;
}

/* CW outward area vector: cross(c - a, b - a) */
static void flora_tri_area(
	const double *pts,
	long i0, long i1, long i2,
	double *ax, double *ay, double *az)
{
	double ca_x = pts[i2 * 3 + 0] - pts[i0 * 3 + 0];
	double ca_y = pts[i2 * 3 + 1] - pts[i0 * 3 + 1];
	double ca_z = pts[i2 * 3 + 2] - pts[i0 * 3 + 2];
	double ba_x = pts[i1 * 3 + 0] - pts[i0 * 3 + 0];
	double ba_y = pts[i1 * 3 + 1] - pts[i0 * 3 + 1];
	double ba_z = pts[i1 * 3 + 2] - pts[i0 * 3 + 2];

	flora_cross(ca_x, ca_y, ca_z, ba_x, ba_y, ba_z, ax, ay, az);
}

/* Deterministic 32-bit PRNG (xorshift32) for procedural splinters/sprays */
static unsigned long flora_rng_next(unsigned long *state)
{
	unsigned long x = (*state & 0xFFFFFFFFUL);

	if (x == 0UL)
		x = 2463534242UL;
	x ^= (x << 13) & 0xFFFFFFFFUL;
	x ^= (x >> 17);
	x ^= (x << 5) & 0xFFFFFFFFUL;
	*state = x;
	return x;
}

static double flora_rng_uniform(unsigned long *state, double lo, double hi)
{
	unsigned long r = flora_rng_next(state);
	double u = (double)(r & 0x00FFFFFFUL) * (1.0 / 16777216.0);

	return lo + (hi - lo) * u;
}

static unsigned long flora_hash_u16_pair(unsigned short lo, unsigned short hi)
{
	unsigned long h = ((unsigned long)lo * 73856093UL) ^ ((unsigned long)hi * 19349663UL);

	h ^= h >> 16;
	h *= 2246822519UL;
	h ^= h >> 13;
	return h;
}

static unsigned long flora_hash_long_pair(long lo, long hi)
{
	unsigned long h = ((unsigned long)lo * 73856093UL) ^ ((unsigned long)hi * 19349663UL);

	h ^= h >> 16;
	h *= 2246822519UL;
	h ^= h >> 13;
	return h;
}

static unsigned long flora_hash_cell(long ix, long iy, long iz)
{
	unsigned long h = 2166136261UL;

	h = (h ^ (unsigned long)ix) * 16777619UL;
	h = (h ^ (unsigned long)iy) * 16777619UL;
	h = (h ^ (unsigned long)iz) * 16777619UL;
	return h;
}

static int flora_edge_pair_cmp(const void *pa, const void *pb)
{
	const struct flora_edge_pair *a = (const struct flora_edge_pair *)pa;
	const struct flora_edge_pair *b = (const struct flora_edge_pair *)pb;

	if (a->lo != b->lo)
		return (a->lo < b->lo) ? -1 : 1;
	if (a->hi != b->hi)
		return (a->hi < b->hi) ? -1 : 1;
	return 0;
}

static void flora_fold_path(const char *src, char *dst, size_t dst_size)
{
	size_t i = 0;

	if (!dst || !dst_size)
		return;
	if (src)
	{
		for (; src[i] && i + 1 < dst_size; i++)
		{
			char c = src[i];

			if (c == '\\')
				c = '/';
			else if (c >= 'A' && c <= 'Z')
				c = (char)(c - 'A' + 'a');
			dst[i] = c;
		}
	}
	dst[i] = '\0';
}

static int flora_ends_with(const char *str, const char *suffix)
{
	size_t slen = strlen(str);
	size_t suflen = strlen(suffix);

	if (suflen > slen)
		return 0;
	return strcmp(str + slen - suflen, suffix) == 0;
}

static int flora_starts_with(const char *str, const char *prefix)
{
	size_t plen = strlen(prefix);

	return strncmp(str, prefix, plen) == 0;
}

/* ---------- public classification & env gate */

int scenery_flora_enabled(void)
{
	const char *env = getenv("HALO_SCENERY_FLORA");

	if (env && strcmp(env, "0") == 0)
		return 0;
	return 1;
}

const char *scenery_flora_species_name(int species)
{
	if (species >= 0 && species < 12)
		return g_flora_species_names[species];
	return "unknown";
}

int scenery_flora_classify_model(const char *model_name)
{
	char folded[256];
	const char *slash;
	const char *leaf;

	if (!model_name || !model_name[0])
		return SCENERY_FLORA_SPECIES_NONE;

	flora_fold_path(model_name, folded, sizeof(folded));
	slash = strrchr(folded, '/');
	leaf = slash ? (slash + 1) : folded;

	if (flora_starts_with(folded, "scenery/trees/"))
	{
		if (flora_starts_with(leaf, "tree_pine_snow"))
			return SCENERY_FLORA_SPECIES_SNOW_PINE;
		if (flora_starts_with(leaf, "tree_pine"))
			return SCENERY_FLORA_SPECIES_PINE;
		if (flora_starts_with(leaf, "tree_desert"))
			return SCENERY_FLORA_SPECIES_DESERT_TREE;
		if (flora_starts_with(leaf, "tree_leafy_stump"))
			return SCENERY_FLORA_SPECIES_STUMP;
		if (flora_starts_with(leaf, "tree_wall"))
			return SCENERY_FLORA_SPECIES_WALL_TREE;
		if (flora_starts_with(leaf, "tree_leafy_fallentrunk"))
			return SCENERY_FLORA_SPECIES_FALLEN_TRUNK;
		if (flora_starts_with(leaf, "tree_leafy"))
			return SCENERY_FLORA_SPECIES_LEAFY_TREE;
		/* Custom Edition fallback for trees under scenery/trees/ */
		return SCENERY_FLORA_SPECIES_LEAFY_TREE;
	}

	if (flora_starts_with(folded, "scenery/plants/"))
	{
		if (flora_starts_with(leaf, "plant fern") || strstr(leaf, "fern") != NULL)
			return SCENERY_FLORA_SPECIES_FERN;
		if (flora_starts_with(leaf, "plant_yellow"))
			return SCENERY_FLORA_SPECIES_YELLOW_PLANT;
		if (flora_starts_with(leaf, "plant_broadleaf"))
			return SCENERY_FLORA_SPECIES_BROADLEAF;
		return SCENERY_FLORA_SPECIES_BROADLEAF;
	}

	if (strstr(folded, "/scenery/") != NULL)
	{
		if (flora_starts_with(leaf, "b40_snowbush") || flora_starts_with(leaf, "c40_snowbush"))
			return SCENERY_FLORA_SPECIES_SNOW_BUSH;
		if (strcmp(leaf, "c10_bigplant") == 0 ||
			strcmp(leaf, "c10_smallplant") == 0 ||
			strcmp(leaf, "c10_plantclump") == 0)
		{
			return SCENERY_FLORA_SPECIES_SWAMP_PLANT;
		}
	}

	return SCENERY_FLORA_SPECIES_NONE;
}

int scenery_flora_classify_part(int species, const char *shader_name)
{
	char folded[256];
	const char *slash;
	const char *leaf;

	if (species < 0 || species > 11 || !shader_name || !shader_name[0])
		return SCENERY_FLORA_PART_NONE;

	flora_fold_path(shader_name, folded, sizeof(folded));
	slash = strrchr(folded, '/');
	leaf = slash ? (slash + 1) : folded;

	if (species == SCENERY_FLORA_SPECIES_STUMP)
	{
		if (strstr(leaf, "edges") != NULL)
			return SCENERY_FLORA_PART_STUMP_RIM;
		return SCENERY_FLORA_PART_STUMP_BODY;
	}

	if (species == SCENERY_FLORA_SPECIES_FALLEN_TRUNK)
		return SCENERY_FLORA_PART_BARK;

	if (species == SCENERY_FLORA_SPECIES_BROADLEAF ||
		species == SCENERY_FLORA_SPECIES_SWAMP_PLANT)
	{
		if (flora_ends_with(folded, "broadleaf top"))
			return SCENERY_FLORA_PART_BROADLEAF_TOP;
		if (flora_ends_with(folded, "broadleaf bottom"))
			return SCENERY_FLORA_PART_BROADLEAF_BOTTOM;
		if (flora_ends_with(folded, "broadleaf stem"))
			return SCENERY_FLORA_PART_BROADLEAF_STEM;
		if (strstr(leaf, "trunk") != NULL || strstr(leaf, "bark") != NULL)
			return SCENERY_FLORA_PART_BARK;
		return SCENERY_FLORA_PART_LEAF;
	}

	if (strstr(leaf, "trunk") != NULL || strstr(leaf, "stump") != NULL || flora_ends_with(leaf, "bark"))
		return SCENERY_FLORA_PART_BARK;

	return SCENERY_FLORA_PART_LEAF;
}

/* ---------- dynamic mesh container */

static void flora_mesh_init(struct flora_mesh *m)
{
	memset(m, 0, sizeof(*m));
}

static void flora_mesh_free(struct flora_mesh *m)
{
	if (!m)
		return;
	flora_safe_free(m->pos);
	flora_safe_free(m->uv);
	flora_safe_free(m->nrm);
	flora_safe_free(m->orig_pos);
	flora_safe_free(m->src_vert);
	flora_safe_free(m->tris);
	memset(m, 0, sizeof(*m));
}

static int flora_mesh_reserve_verts(struct flora_mesh *m, long need)
{
	long cap;
	double *np, *nu, *nn, *no;
	long *ns;

	if (need > FLORA_MAX_VERTS)
		return 0;
	if (need <= m->vcap)
		return 1;
	cap = m->vcap > 0 ? m->vcap : 64L;
	while (cap < need)
		cap *= 2L;
	if (cap > FLORA_MAX_VERTS)
		cap = FLORA_MAX_VERTS;

	np = (double *)realloc(m->pos, (size_t)cap * 3UL * sizeof(double));
	if (!np) return 0;
	m->pos = np;

	nu = (double *)realloc(m->uv, (size_t)cap * 2UL * sizeof(double));
	if (!nu) return 0;
	m->uv = nu;

	nn = (double *)realloc(m->nrm, (size_t)cap * 3UL * sizeof(double));
	if (!nn) return 0;
	m->nrm = nn;

	no = (double *)realloc(m->orig_pos, (size_t)cap * 3UL * sizeof(double));
	if (!no) return 0;
	m->orig_pos = no;

	ns = (long *)realloc(m->src_vert, (size_t)cap * sizeof(long));
	if (!ns) return 0;
	m->src_vert = ns;

	m->vcap = cap;
	return 1;
}

static int flora_mesh_reserve_tris(struct flora_mesh *m, long need)
{
	long cap;
	unsigned short *nt;

	if (need <= m->tcap)
		return 1;
	cap = m->tcap > 0 ? m->tcap : 64L;
	while (cap < need)
		cap *= 2L;

	nt = (unsigned short *)realloc(m->tris, (size_t)cap * 3UL * sizeof(unsigned short));
	if (!nt)
		return 0;
	m->tris = nt;
	m->tcap = cap;
	return 1;
}

static long flora_mesh_add_vert(
	struct flora_mesh *m,
	double px, double py, double pz,
	double u, double v,
	double nx, double ny, double nz,
	long src_vert)
{
	long idx;

	if (!flora_mesh_reserve_verts(m, m->vcount + 1L))
		return -1L;
	idx = m->vcount++;
	m->pos[idx * 3 + 0] = px;
	m->pos[idx * 3 + 1] = py;
	m->pos[idx * 3 + 2] = pz;
	m->orig_pos[idx * 3 + 0] = px;
	m->orig_pos[idx * 3 + 1] = py;
	m->orig_pos[idx * 3 + 2] = pz;
	m->uv[idx * 2 + 0] = u;
	m->uv[idx * 2 + 1] = v;
	m->nrm[idx * 3 + 0] = nx;
	m->nrm[idx * 3 + 1] = ny;
	m->nrm[idx * 3 + 2] = nz;
	m->src_vert[idx] = src_vert;
	return idx;
}

static int flora_mesh_add_tri(struct flora_mesh *m, long a, long b, long c)
{
	long idx;

	if (a < 0 || b < 0 || c < 0 || a >= m->vcount || b >= m->vcount || c >= m->vcount)
		return 0;
	if (!flora_mesh_reserve_tris(m, m->tcount + 1L))
		return 0;
	idx = m->tcount++;
	m->tris[idx * 3 + 0] = (unsigned short)a;
	m->tris[idx * 3 + 1] = (unsigned short)b;
	m->tris[idx * 3 + 2] = (unsigned short)c;
	return 1;
}

/* ---------- 1 -> 4 midpoint subdivision in vertex-index space */

static int flora_subdivide(
	struct flora_mesh *m,
	struct flora_edge_pair **out_edges,
	long *out_ecount)
{
	unsigned long table_size = 64UL;
	unsigned long mask;
	struct flora_vert_edge_entry *table = NULL;
	struct flora_edge_pair *edges = NULL;
	unsigned short *new_f = NULL;
	long in_vcount = m->vcount;
	long in_tcount = m->tcount;
	long edge_cap = in_tcount * 3L;
	long ecount = 0;
	long new_vcount, new_tcount;
	long i, t;

	if (out_edges)
		*out_edges = NULL;
	if (out_ecount)
		*out_ecount = 0;
	if (in_tcount <= 0 || in_vcount < 3)
		return 0;

	while (table_size < (unsigned long)in_tcount * 8UL)
		table_size <<= 1;
	mask = table_size - 1UL;

	table = (struct flora_vert_edge_entry *)malloc((size_t)table_size * sizeof(*table));
	edges = (struct flora_edge_pair *)malloc((size_t)edge_cap * sizeof(*edges));
	if (!table || !edges)
	{
		flora_safe_free(table);
		flora_safe_free(edges);
		return 0;
	}

	for (i = 0; i < (long)table_size; i++)
		table[i].mid_vert = -1L;

	for (t = 0; t < in_tcount; t++)
	{
		unsigned short tri[3];
		int k;

		tri[0] = m->tris[t * 3 + 0];
		tri[1] = m->tris[t * 3 + 1];
		tri[2] = m->tris[t * 3 + 2];

		for (k = 0; k < 3; k++)
		{
			unsigned short u = tri[k];
			unsigned short v = tri[(k + 1) % 3];
			unsigned short lo = (u < v) ? u : v;
			unsigned short hi = (u < v) ? v : u;
			unsigned long slot = flora_hash_u16_pair(lo, hi) & mask;

			for (;;)
			{
				if (table[slot].mid_vert == -1L)
				{
					table[slot].u_lo = lo;
					table[slot].u_hi = hi;
					table[slot].mid_vert = ecount;
					edges[ecount].lo = lo;
					edges[ecount].hi = hi;
					ecount++;
					break;
				}
				if (table[slot].u_lo == lo && table[slot].u_hi == hi)
					break;
				slot = (slot + 1UL) & mask;
			}
		}
	}

	new_vcount = in_vcount + ecount;
	new_tcount = in_tcount * 4L;
	if (new_vcount > FLORA_MAX_VERTS)
	{
		flora_safe_free(table);
		flora_safe_free(edges);
		return 0;
	}

	if (ecount > 1)
		qsort(edges, (size_t)ecount, sizeof(*edges), flora_edge_pair_cmp);

	for (i = 0; i < ecount; i++)
	{
		unsigned short lo = edges[i].lo;
		unsigned short hi = edges[i].hi;
		unsigned long slot = flora_hash_u16_pair(lo, hi) & mask;

		for (;;)
		{
			if (table[slot].u_lo == lo && table[slot].u_hi == hi)
			{
				table[slot].mid_vert = in_vcount + i;
				break;
			}
			slot = (slot + 1UL) & mask;
		}
	}

	if (!flora_mesh_reserve_verts(m, new_vcount))
	{
		flora_safe_free(table);
		flora_safe_free(edges);
		return 0;
	}

	new_f = (unsigned short *)malloc((size_t)new_tcount * 3UL * sizeof(unsigned short));
	if (!new_f)
	{
		flora_safe_free(table);
		flora_safe_free(edges);
		return 0;
	}

	for (i = 0; i < ecount; i++)
	{
		long lo = (long)edges[i].lo;
		long hi = (long)edges[i].hi;
		long mv = in_vcount + i;
		double n[3];

		m->pos[mv * 3 + 0] = 0.5 * (m->pos[lo * 3 + 0] + m->pos[hi * 3 + 0]);
		m->pos[mv * 3 + 1] = 0.5 * (m->pos[lo * 3 + 1] + m->pos[hi * 3 + 1]);
		m->pos[mv * 3 + 2] = 0.5 * (m->pos[lo * 3 + 2] + m->pos[hi * 3 + 2]);

		m->orig_pos[mv * 3 + 0] = 0.5 * (m->orig_pos[lo * 3 + 0] + m->orig_pos[hi * 3 + 0]);
		m->orig_pos[mv * 3 + 1] = 0.5 * (m->orig_pos[lo * 3 + 1] + m->orig_pos[hi * 3 + 1]);
		m->orig_pos[mv * 3 + 2] = 0.5 * (m->orig_pos[lo * 3 + 2] + m->orig_pos[hi * 3 + 2]);

		m->uv[mv * 2 + 0] = 0.5 * (m->uv[lo * 2 + 0] + m->uv[hi * 2 + 0]);
		m->uv[mv * 2 + 1] = 0.5 * (m->uv[lo * 2 + 1] + m->uv[hi * 2 + 1]);

		n[0] = 0.5 * (m->nrm[lo * 3 + 0] + m->nrm[hi * 3 + 0]);
		n[1] = 0.5 * (m->nrm[lo * 3 + 1] + m->nrm[hi * 3 + 1]);
		n[2] = 0.5 * (m->nrm[lo * 3 + 2] + m->nrm[hi * 3 + 2]);
		flora_unit3(n);
		m->nrm[mv * 3 + 0] = n[0];
		m->nrm[mv * 3 + 1] = n[1];
		m->nrm[mv * 3 + 2] = n[2];

		m->src_vert[mv] = m->src_vert[lo];
	}

	for (t = 0; t < in_tcount; t++)
	{
		unsigned short a = m->tris[t * 3 + 0];
		unsigned short b = m->tris[t * 3 + 1];
		unsigned short c = m->tris[t * 3 + 2];
		unsigned short mids[3];
		unsigned short pairs[3][2];
		int k;

		pairs[0][0] = a; pairs[0][1] = b;
		pairs[1][0] = b; pairs[1][1] = c;
		pairs[2][0] = c; pairs[2][1] = a;

		for (k = 0; k < 3; k++)
		{
			unsigned short u = pairs[k][0];
			unsigned short v = pairs[k][1];
			unsigned short lo = (u < v) ? u : v;
			unsigned short hi = (u < v) ? v : u;
			unsigned long slot = flora_hash_u16_pair(lo, hi) & mask;

			for (;;)
			{
				if (table[slot].u_lo == lo && table[slot].u_hi == hi)
				{
					mids[k] = (unsigned short)table[slot].mid_vert;
					break;
				}
				slot = (slot + 1UL) & mask;
			}
		}

		new_f[(t * 4L + 0L) * 3L + 0] = a;
		new_f[(t * 4L + 0L) * 3L + 1] = mids[0];
		new_f[(t * 4L + 0L) * 3L + 2] = mids[2];

		new_f[(t * 4L + 1L) * 3L + 0] = mids[0];
		new_f[(t * 4L + 1L) * 3L + 1] = b;
		new_f[(t * 4L + 1L) * 3L + 2] = mids[1];

		new_f[(t * 4L + 2L) * 3L + 0] = mids[1];
		new_f[(t * 4L + 2L) * 3L + 1] = c;
		new_f[(t * 4L + 2L) * 3L + 2] = mids[2];

		new_f[(t * 4L + 3L) * 3L + 0] = mids[0];
		new_f[(t * 4L + 3L) * 3L + 1] = mids[1];
		new_f[(t * 4L + 3L) * 3L + 2] = mids[2];
	}

	flora_safe_free(table);
	flora_safe_free(m->tris);
	m->tris = new_f;
	m->vcount = new_vcount;
	m->tcount = new_tcount;
	m->tcap = new_tcount;

	if (out_edges && out_ecount)
	{
		*out_edges = edges;
		*out_ecount = ecount;
	}
	else
	{
		flora_safe_free(edges);
	}
	return 1;
}

/* ---------- spatial weld & manifold topology (_geometry) */

static void flora_free_geometry(struct flora_geometry *g)
{
	if (!g)
		return;
	flora_safe_free(g->points);
	flora_safe_free(g->chart);
	flora_safe_free(g->triangles);
	flora_safe_free(g->edges);
	flora_safe_free(g->locked);
	memset(g, 0, sizeof(*g));
}

static int flora_build_geometry(
	const double *p, long vcount,
	const unsigned short *f, long tcount,
	struct flora_geometry *g)
{
	unsigned long grid_size = 64UL;
	unsigned long grid_mask;
	long *head = NULL;
	long *next = NULL;
	double *points = NULL;
	long *chart = NULL;
	long *triangles = NULL;
	unsigned long edge_table_size = 64UL;
	unsigned long edge_mask;
	struct flora_weld_edge_entry *edge_table = NULL;
	long *edges = NULL;
	unsigned char *locked = NULL;
	double inv_cell = 1.0 / FLORA_WELD_CELL;
	double tol2 = FLORA_WELD_EPS * FLORA_WELD_EPS;
	long wcount = 0;
	long ecount = 0;
	long i, v, t;
	unsigned long slot;

	memset(g, 0, sizeof(*g));
	if (vcount <= 0 || tcount <= 0)
		return 0;

	while (grid_size < (unsigned long)vcount * 2UL)
		grid_size <<= 1;
	grid_mask = grid_size - 1UL;

	while (edge_table_size < (unsigned long)tcount * 8UL)
		edge_table_size <<= 1;
	edge_mask = edge_table_size - 1UL;

	head = (long *)malloc((size_t)grid_size * sizeof(long));
	next = (long *)malloc((size_t)vcount * sizeof(long));
	points = (double *)malloc((size_t)vcount * 3UL * sizeof(double));
	chart = (long *)malloc((size_t)vcount * sizeof(long));
	triangles = (long *)malloc((size_t)tcount * 3UL * sizeof(long));
	edge_table = (struct flora_weld_edge_entry *)calloc((size_t)edge_table_size, sizeof(*edge_table));
	if (!head || !next || !points || !chart || !triangles || !edge_table)
		goto fail;

	for (i = 0; i < (long)grid_size; i++)
		head[i] = -1L;

	for (v = 0; v < vcount; v++)
	{
		double px = p[v * 3 + 0];
		double py = p[v * 3 + 1];
		double pz = p[v * 3 + 2];
		long ix = (long)floor(px * inv_cell);
		long iy = (long)floor(py * inv_cell);
		long iz = (long)floor(pz * inv_cell);
		long found = -1L;
		int dx, dy, dz;

		for (dx = -1; dx <= 1 && found == -1L; dx++)
		{
			for (dy = -1; dy <= 1 && found == -1L; dy++)
			{
				for (dz = -1; dz <= 1 && found == -1L; dz++)
				{
					unsigned long cslot = flora_hash_cell(ix + dx, iy + dy, iz + dz) & grid_mask;
					long w = head[cslot];

					while (w != -1L)
					{
						double ex = px - points[w * 3 + 0];
						double ey = py - points[w * 3 + 1];
						double ez = pz - points[w * 3 + 2];

						if (ex * ex + ey * ey + ez * ez <= tol2)
						{
							found = w;
							break;
						}
						w = next[w];
					}
				}
			}
		}

		if (found != -1L)
		{
			chart[v] = found;
		}
		else
		{
			unsigned long cslot = flora_hash_cell(ix, iy, iz) & grid_mask;
			long w = wcount++;

			points[w * 3 + 0] = px;
			points[w * 3 + 1] = py;
			points[w * 3 + 2] = pz;
			next[w] = head[cslot];
			head[cslot] = w;
			chart[v] = w;
		}
	}

	flora_safe_free(head);
	flora_safe_free(next);
	head = NULL;
	next = NULL;

	locked = (unsigned char *)calloc((size_t)wcount, sizeof(unsigned char));
	if (!locked)
		goto fail;

	for (t = 0; t < tcount; t++)
	{
		long tri[3];
		int k;

		tri[0] = chart[f[t * 3 + 0]];
		tri[1] = chart[f[t * 3 + 1]];
		tri[2] = chart[f[t * 3 + 2]];
		triangles[t * 3 + 0] = tri[0];
		triangles[t * 3 + 1] = tri[1];
		triangles[t * 3 + 2] = tri[2];

		for (k = 0; k < 3; k++)
		{
			long wa = tri[k];
			long wb = tri[(k + 1) % 3];
			long lo = (wa < wb) ? wa : wb;
			long hi = (wa < wb) ? wb : wa;
			unsigned long eslot = flora_hash_long_pair(lo, hi) & edge_mask;

			for (;;)
			{
				if (edge_table[eslot].count == 0)
				{
					edge_table[eslot].w_lo = lo;
					edge_table[eslot].w_hi = hi;
					edge_table[eslot].count = 1;
					ecount++;
					break;
				}
				if (edge_table[eslot].w_lo == lo && edge_table[eslot].w_hi == hi)
				{
					edge_table[eslot].count++;
					break;
				}
				eslot = (eslot + 1UL) & edge_mask;
			}
		}
	}

	edges = (long *)malloc((size_t)(ecount > 0 ? ecount : 1L) * 2UL * sizeof(long));
	if (!edges)
		goto fail;

	ecount = 0;
	for (slot = 0; slot < edge_table_size; slot++)
	{
		if (edge_table[slot].count == 0)
			continue;
		edges[ecount * 2 + 0] = edge_table[slot].w_lo;
		edges[ecount * 2 + 1] = edge_table[slot].w_hi;
		if (edge_table[slot].count != 2)
		{
			locked[edge_table[slot].w_lo] = 1;
			locked[edge_table[slot].w_hi] = 1;
		}
		ecount++;
	}

	flora_safe_free(edge_table);

	g->points = points;
	g->wcount = wcount;
	g->chart = chart;
	g->triangles = triangles;
	g->edges = edges;
	g->ecount = ecount;
	g->locked = locked;
	return 1;

fail:
	flora_safe_free(head);
	flora_safe_free(next);
	flora_safe_free(points);
	flora_safe_free(chart);
	flora_safe_free(triangles);
	flora_safe_free(edge_table);
	flora_safe_free(edges);
	flora_safe_free(locked);
	return 0;
}

/* ---------- signed-area-preserving displacement (_move) */

static int flora_move(
	double *points, long wcount,
	double *delta,
	const long *triangles, long tcount,
	const unsigned char *locked)
{
	double *areas = NULL;
	double *minimum = NULL;
	double *moved = NULL;
	unsigned char *bad_vert = NULL;
	long w, t;
	int iter;

	if (wcount <= 0 || tcount <= 0)
		return 0;

	areas = (double *)malloc((size_t)tcount * 3UL * sizeof(double));
	minimum = (double *)malloc((size_t)tcount * sizeof(double));
	moved = (double *)malloc((size_t)wcount * 3UL * sizeof(double));
	bad_vert = (unsigned char *)malloc((size_t)wcount * sizeof(unsigned char));
	if (!areas || !minimum || !moved || !bad_vert)
	{
		flora_safe_free(areas);
		flora_safe_free(minimum);
		flora_safe_free(moved);
		flora_safe_free(bad_vert);
		return 0;
	}

	if (locked)
	{
		for (w = 0; w < wcount; w++)
		{
			if (locked[w])
			{
				delta[w * 3 + 0] = 0.0;
				delta[w * 3 + 1] = 0.0;
				delta[w * 3 + 2] = 0.0;
			}
		}
	}

	for (t = 0; t < tcount; t++)
	{
		double ax, ay, az;

		flora_tri_area(points,
			triangles[t * 3 + 0], triangles[t * 3 + 1], triangles[t * 3 + 2],
			&ax, &ay, &az);
		areas[t * 3 + 0] = ax;
		areas[t * 3 + 1] = ay;
		areas[t * 3 + 2] = az;
		minimum[t] = 0.15 * (ax * ax + ay * ay + az * az);
	}

	for (iter = 0; iter < 8; iter++)
	{
		int any_bad = 0;

		for (w = 0; w < wcount * 3L; w++)
			moved[w] = points[w] + delta[w];

		memset(bad_vert, 0, (size_t)wcount);
		for (t = 0; t < tcount; t++)
		{
			long i0 = triangles[t * 3 + 0];
			long i1 = triangles[t * 3 + 1];
			long i2 = triangles[t * 3 + 2];
			double nx, ny, nz, dot_a;

			flora_tri_area(moved, i0, i1, i2, &nx, &ny, &nz);
			dot_a = nx * areas[t * 3 + 0] + ny * areas[t * 3 + 1] + nz * areas[t * 3 + 2];
			if (dot_a < minimum[t])
			{
				bad_vert[i0] = 1;
				bad_vert[i1] = 1;
				bad_vert[i2] = 1;
				any_bad = 1;
			}
		}

		if (!any_bad)
		{
			memcpy(points, moved, (size_t)wcount * 3UL * sizeof(double));
			break;
		}

		for (w = 0; w < wcount; w++)
		{
			if (bad_vert[w])
			{
				delta[w * 3 + 0] *= 0.5;
				delta[w * 3 + 1] *= 0.5;
				delta[w * 3 + 2] *= 0.5;
			}
		}
	}

	flora_safe_free(areas);
	flora_safe_free(minimum);
	flora_safe_free(moved);
	flora_safe_free(bad_vert);
	return 1;
}

static int flora_move_u16(
	double *points, long vcount,
	double *delta,
	const unsigned short *tris, long tcount)
{
	long *ltri;
	long i;
	int ok;

	ltri = (long *)malloc((size_t)tcount * 3UL * sizeof(long));
	if (!ltri)
		return 0;
	for (i = 0; i < tcount * 3L; i++)
		ltri[i] = (long)tris[i];
	ok = flora_move(points, vcount, delta, ltri, tcount, NULL);
	flora_safe_free(ltri);
	return ok;
}

/* ---------- smooth normals, averaged chart normals, corner splitting */

static void flora_compute_normals_long(
	const double *pts, long pcount,
	const long *tris, long tcount,
	double *out_nrm)
{
	long i, t;

	memset(out_nrm, 0, (size_t)pcount * 3UL * sizeof(double));
	for (t = 0; t < tcount; t++)
	{
		long i0 = tris[t * 3 + 0];
		long i1 = tris[t * 3 + 1];
		long i2 = tris[t * 3 + 2];
		double ax, ay, az;

		flora_tri_area(pts, i0, i1, i2, &ax, &ay, &az);
		out_nrm[i0 * 3 + 0] += ax; out_nrm[i0 * 3 + 1] += ay; out_nrm[i0 * 3 + 2] += az;
		out_nrm[i1 * 3 + 0] += ax; out_nrm[i1 * 3 + 1] += ay; out_nrm[i1 * 3 + 2] += az;
		out_nrm[i2 * 3 + 0] += ax; out_nrm[i2 * 3 + 1] += ay; out_nrm[i2 * 3 + 2] += az;
	}
	for (i = 0; i < pcount; i++)
		flora_unit3(&out_nrm[i * 3]);
}

static void flora_compute_normals_u16(
	const double *pts, long pcount,
	const unsigned short *tris, long tcount,
	double *out_nrm)
{
	long i, t;

	memset(out_nrm, 0, (size_t)pcount * 3UL * sizeof(double));
	for (t = 0; t < tcount; t++)
	{
		long i0 = (long)tris[t * 3 + 0];
		long i1 = (long)tris[t * 3 + 1];
		long i2 = (long)tris[t * 3 + 2];
		double ax, ay, az;

		flora_tri_area(pts, i0, i1, i2, &ax, &ay, &az);
		out_nrm[i0 * 3 + 0] += ax; out_nrm[i0 * 3 + 1] += ay; out_nrm[i0 * 3 + 2] += az;
		out_nrm[i1 * 3 + 0] += ax; out_nrm[i1 * 3 + 1] += ay; out_nrm[i1 * 3 + 2] += az;
		out_nrm[i2 * 3 + 0] += ax; out_nrm[i2 * 3 + 1] += ay; out_nrm[i2 * 3 + 2] += az;
	}
	for (i = 0; i < pcount; i++)
		flora_unit3(&out_nrm[i * 3]);
}

static void flora_average_chart_normals(
	const double *nrm, const long *chart, long vcount,
	double *out_wnrm, long wcount)
{
	long i;

	memset(out_wnrm, 0, (size_t)wcount * 3UL * sizeof(double));
	for (i = 0; i < vcount; i++)
	{
		long w = chart[i];

		out_wnrm[w * 3 + 0] += nrm[i * 3 + 0];
		out_wnrm[w * 3 + 1] += nrm[i * 3 + 1];
		out_wnrm[w * 3 + 2] += nrm[i * 3 + 2];
	}
	for (i = 0; i < wcount; i++)
		flora_unit3(&out_wnrm[i * 3]);
}

/* Split only corners where interpolated vertex normal points opposite face normal */
static void flora_split_flipped_corners(struct flora_mesh *m)
{
	long t;
	long orig_tcount = m->tcount;

	for (t = 0; t < orig_tcount; t++)
	{
		long i0 = (long)m->tris[t * 3 + 0];
		long i1 = (long)m->tris[t * 3 + 1];
		long i2 = (long)m->tris[t * 3 + 2];
		double fn[3];
		double sdot;

		flora_tri_area(m->pos, i0, i1, i2, &fn[0], &fn[1], &fn[2]);
		if (flora_unit3(fn) <= 1e-12)
			continue;

		sdot = fn[0] * (m->nrm[i0 * 3 + 0] + m->nrm[i1 * 3 + 0] + m->nrm[i2 * 3 + 0])
		     + fn[1] * (m->nrm[i0 * 3 + 1] + m->nrm[i1 * 3 + 1] + m->nrm[i2 * 3 + 1])
		     + fn[2] * (m->nrm[i0 * 3 + 2] + m->nrm[i1 * 3 + 2] + m->nrm[i2 * 3 + 2]);
		if (sdot < 0.0 && m->vcount + 3L <= FLORA_MAX_VERTS)
		{
			long c0 = flora_mesh_add_vert(m,
				m->pos[i0 * 3 + 0], m->pos[i0 * 3 + 1], m->pos[i0 * 3 + 2],
				m->uv[i0 * 2 + 0], m->uv[i0 * 2 + 1],
				fn[0], fn[1], fn[2], m->src_vert[i0]);
			long c1 = flora_mesh_add_vert(m,
				m->pos[i1 * 3 + 0], m->pos[i1 * 3 + 1], m->pos[i1 * 3 + 2],
				m->uv[i1 * 2 + 0], m->uv[i1 * 2 + 1],
				fn[0], fn[1], fn[2], m->src_vert[i1]);
			long c2 = flora_mesh_add_vert(m,
				m->pos[i2 * 3 + 0], m->pos[i2 * 3 + 1], m->pos[i2 * 3 + 2],
				m->uv[i2 * 2 + 0], m->uv[i2 * 2 + 1],
				fn[0], fn[1], fn[2], m->src_vert[i2]);

			if (c0 >= 0 && c1 >= 0 && c2 >= 0)
			{
				m->tris[t * 3 + 0] = (unsigned short)c0;
				m->tris[t * 3 + 1] = (unsigned short)c1;
				m->tris[t * 3 + 2] = (unsigned short)c2;
			}
		}
	}
}

/* ---------- connected component card discovery (Union-Find) */

static long flora_uf_find(long *parent, long x)
{
	while (parent[x] != x)
	{
		parent[x] = parent[parent[x]];
		x = parent[x];
	}
	return x;
}

static void flora_uf_union(long *parent, long a, long b)
{
	long ra = flora_uf_find(parent, a);
	long rb = flora_uf_find(parent, b);

	if (ra == rb)
		return;
	if (ra < rb)
		parent[rb] = ra;
	else
		parent[ra] = rb;
}

static long *flora_find_cards(long vcount, const unsigned short *tris, long tcount)
{
	long *parent;
	long i, t;

	parent = (long *)malloc((size_t)vcount * sizeof(long));
	if (!parent)
		return NULL;
	for (i = 0; i < vcount; i++)
		parent[i] = i;
	for (t = 0; t < tcount; t++)
	{
		long a = (long)tris[t * 3 + 0];
		long b = (long)tris[t * 3 + 1];
		long c = (long)tris[t * 3 + 2];

		flora_uf_union(parent, a, b);
		flora_uf_union(parent, b, c);
	}
	for (i = 0; i < vcount; i++)
		parent[i] = flora_uf_find(parent, i);
	return parent;
}

static long flora_nearest_input_vert(
	const float *in_pos, long in_vcount,
	double px, double py, double pz)
{
	long best = 0;
	double best_d2 = DBL_MAX;
	long i;

	for (i = 0; i < in_vcount; i++)
	{
		double dx = (double)in_pos[i * 3 + 0] - px;
		double dy = (double)in_pos[i * 3 + 1] - py;
		double dz = (double)in_pos[i * 3 + 2] - pz;
		double d2 = dx * dx + dy * dy + dz * dz;

		if (d2 < best_d2)
		{
			best_d2 = d2;
			best = i;
		}
	}
	return best;
}

/* ---------- procedural 3D twigs, splinters, and tapered tubes (CW outward) */

/* Exact port of tree_form.py::_twig (5-sided collar + joint + tip + base cap = 12v, 20t) */
static int flora_append_twig(
	struct flora_mesh *m,
	const double root[3],
	const double joint[3],
	const double tip[3],
	double radius,
	double uv_u, double uv_v,
	long src_vert,
	long max_tris)
{
	double axis[3], seed[3], side[3], ortho[3];
	double radial[5][3];
	long base_v;
	int i;

	if (m->tcount + 20L > max_tris || m->vcount + 12L > FLORA_MAX_VERTS)
		return 0;

	axis[0] = tip[0] - root[0];
	axis[1] = tip[1] - root[1];
	axis[2] = tip[2] - root[2];
	if (flora_unit3(axis) <= 1e-8)
		return 0;

	seed[0] = 0.0; seed[1] = 0.0; seed[2] = 0.0;
	if (fabs(axis[0]) <= fabs(axis[1]) && fabs(axis[0]) <= fabs(axis[2]))
		seed[0] = 1.0;
	else if (fabs(axis[1]) <= fabs(axis[2]))
		seed[1] = 1.0;
	else
		seed[2] = 1.0;

	flora_cross(axis[0], axis[1], axis[2], seed[0], seed[1], seed[2], &side[0], &side[1], &side[2]);
	if (flora_unit3(side) <= 1e-8)
		return 0;
	flora_cross(axis[0], axis[1], axis[2], side[0], side[1], side[2], &ortho[0], &ortho[1], &ortho[2]);

	base_v = m->vcount;
	for (i = 0; i < 5; i++)
	{
		double theta = (double)i * (2.0 * FLORA_PI / 5.0);
		double ct = cos(theta);
		double st = sin(theta);

		radial[i][0] = ct * side[0] + st * ortho[0];
		radial[i][1] = ct * side[1] + st * ortho[1];
		radial[i][2] = ct * side[2] + st * ortho[2];

		if (flora_mesh_add_vert(m,
				root[0] + radius * radial[i][0],
				root[1] + radius * radial[i][1],
				root[2] + radius * radial[i][2],
				uv_u + 0.022 * ct, uv_v,
				radial[i][0], radial[i][1], radial[i][2], src_vert) < 0)
			return 0;
	}
	for (i = 0; i < 5; i++)
	{
		double theta = (double)i * (2.0 * FLORA_PI / 5.0);
		double ct = cos(theta);

		if (flora_mesh_add_vert(m,
				joint[0] + 0.47 * radius * radial[i][0],
				joint[1] + 0.47 * radius * radial[i][1],
				joint[2] + 0.47 * radius * radial[i][2],
				uv_u + 0.022 * ct, uv_v + 0.064,
				radial[i][0], radial[i][1], radial[i][2], src_vert) < 0)
			return 0;
	}
	/* vertex 10: tip */
	if (flora_mesh_add_vert(m, tip[0], tip[1], tip[2],
			uv_u, uv_v + 0.144, axis[0], axis[1], axis[2], src_vert) < 0)
		return 0;
	/* vertex 11: base cap */
	if (flora_mesh_add_vert(m,
			root[0] - axis[0] * radius,
			root[1] - axis[1] * radius,
			root[2] - axis[2] * radius,
			uv_u, uv_v, -axis[0], -axis[1], -axis[2], src_vert) < 0)
		return 0;

	for (i = 0; i < 5; i++)
	{
		int j = (i + 1) % 5;

		flora_mesh_add_tri(m, base_v + i, base_v + i + 5, base_v + j);
		flora_mesh_add_tri(m, base_v + j, base_v + i + 5, base_v + j + 5);
		flora_mesh_add_tri(m, base_v + i + 5, base_v + 10, base_v + j + 5);
		flora_mesh_add_tri(m, base_v + i, base_v + j, base_v + 11);
	}
	return 1;
}

/* Tapered polygonal tube along a 3D polyline with CW outward winding */
static int flora_append_tube(
	struct flora_mesh *m,
	const double *line, int n_pts,
	int sides,
	const double *radii,
	const double side_hint[3],
	double uv_u_center, double uv_u_amp,
	double uv_v_start, double uv_v_end,
	int cap_ends,
	long src_vert,
	long max_tris)
{
	long need_tris = (long)(n_pts - 1) * (long)sides * 2L + (cap_ends ? (long)sides * 2L : 0L);
	long need_verts = (long)n_pts * (long)sides + (cap_ends ? 2L : 0L);
	long base_v;
	int r, s;
	double prev_side[3];
	int have_prev = 0;

	if (n_pts < 2 || sides < 3)
		return 0;
	if (m->tcount + need_tris > max_tris || m->vcount + need_verts > FLORA_MAX_VERTS)
		return 0;

	base_v = m->vcount;
	for (r = 0; r < n_pts; r++)
	{
		double tang[3], side[3], ortho[3];
		double t_frac = (double)r / (double)(n_pts - 1);
		double v_coord = uv_v_start + (uv_v_end - uv_v_start) * t_frac;

		if (r == 0)
		{
			tang[0] = line[3] - line[0];
			tang[1] = line[4] - line[1];
			tang[2] = line[5] - line[2];
		}
		else if (r == n_pts - 1)
		{
			tang[0] = line[r * 3 + 0] - line[(r - 1) * 3 + 0];
			tang[1] = line[r * 3 + 1] - line[(r - 1) * 3 + 1];
			tang[2] = line[r * 3 + 2] - line[(r - 1) * 3 + 2];
		}
		else
		{
			tang[0] = line[(r + 1) * 3 + 0] - line[(r - 1) * 3 + 0];
			tang[1] = line[(r + 1) * 3 + 1] - line[(r - 1) * 3 + 1];
			tang[2] = line[(r + 1) * 3 + 2] - line[(r - 1) * 3 + 2];
		}
		if (flora_unit3(tang) <= 1e-8)
		{
			tang[0] = 0.0; tang[1] = 0.0; tang[2] = 1.0;
		}

		if (have_prev)
		{
			double d = flora_dot3(prev_side, tang);

			side[0] = prev_side[0] - d * tang[0];
			side[1] = prev_side[1] - d * tang[1];
			side[2] = prev_side[2] - d * tang[2];
		}
		else if (side_hint)
		{
			flora_cross(tang[0], tang[1], tang[2],
				side_hint[0], side_hint[1], side_hint[2],
				&side[0], &side[1], &side[2]);
		}
		else
		{
			side[0] = 0.0; side[1] = 0.0; side[2] = 0.0;
		}

		if (flora_unit3(side) <= 1e-6)
		{
			double seed[3];

			seed[0] = 0.0; seed[1] = 0.0; seed[2] = 0.0;
			if (fabs(tang[0]) <= fabs(tang[1]) && fabs(tang[0]) <= fabs(tang[2]))
				seed[0] = 1.0;
			else if (fabs(tang[1]) <= fabs(tang[2]))
				seed[1] = 1.0;
			else
				seed[2] = 1.0;
			flora_cross(tang[0], tang[1], tang[2], seed[0], seed[1], seed[2], &side[0], &side[1], &side[2]);
			flora_unit3(side);
		}
		prev_side[0] = side[0];
		prev_side[1] = side[1];
		prev_side[2] = side[2];
		have_prev = 1;

		/* (tang, side, ortho) is right-handed -> CW outward ring winding */
		flora_cross(tang[0], tang[1], tang[2], side[0], side[1], side[2], &ortho[0], &ortho[1], &ortho[2]);

		for (s = 0; s < sides; s++)
		{
			double theta = (double)s * (2.0 * FLORA_PI / (double)sides);
			double ct = cos(theta);
			double st = sin(theta);
			double nx = ct * side[0] + st * ortho[0];
			double ny = ct * side[1] + st * ortho[1];
			double nz = ct * side[2] + st * ortho[2];
			double rad = radii[r];

			if (flora_mesh_add_vert(m,
					line[r * 3 + 0] + rad * nx,
					line[r * 3 + 1] + rad * ny,
					line[r * 3 + 2] + rad * nz,
					uv_u_center + uv_u_amp * ct, v_coord,
					nx, ny, nz, src_vert) < 0)
				return 0;
		}
	}

	for (r = 0; r < n_pts - 1; r++)
	{
		for (s = 0; s < sides; s++)
		{
			int sn = (s + 1) % sides;
			long a = base_v + (long)r * (long)sides + (long)s;
			long b = base_v + (long)r * (long)sides + (long)sn;
			long c = a + (long)sides;
			long d = b + (long)sides;

			flora_mesh_add_tri(m, a, c, b);
			flora_mesh_add_tri(m, b, c, d);
		}
	}

	if (cap_ends)
	{
		double t0[3], t1[3];
		long v_bot, v_top;
		long last_ring = base_v + (long)(n_pts - 1) * (long)sides;

		t0[0] = line[0] - line[3];
		t0[1] = line[1] - line[4];
		t0[2] = line[2] - line[5];
		flora_unit3(t0);
		t1[0] = line[(n_pts - 1) * 3 + 0] - line[(n_pts - 2) * 3 + 0];
		t1[1] = line[(n_pts - 1) * 3 + 1] - line[(n_pts - 2) * 3 + 1];
		t1[2] = line[(n_pts - 1) * 3 + 2] - line[(n_pts - 2) * 3 + 2];
		flora_unit3(t1);

		v_bot = flora_mesh_add_vert(m, line[0], line[1], line[2],
			uv_u_center, uv_v_start, t0[0], t0[1], t0[2], src_vert);
		v_top = flora_mesh_add_vert(m,
			line[(n_pts - 1) * 3 + 0], line[(n_pts - 1) * 3 + 1], line[(n_pts - 1) * 3 + 2],
			uv_u_center, uv_v_end, t1[0], t1[1], t1[2], src_vert);
		if (v_bot >= 0 && v_top >= 0)
		{
			for (s = 0; s < sides; s++)
			{
				int sn = (s + 1) % sides;

				flora_mesh_add_tri(m, base_v + s, base_v + sn, v_bot);
				flora_mesh_add_tri(m, last_ring + sn, last_ring + s, v_top);
			}
		}
	}
	return 1;
}

/* ---------- UV barycentric projection (_trace in shrub_form.py) */

static int flora_trace_uv_subset(
	const double *pos, const double *uv,
	const unsigned short *tris, const long *tri_list, long tri_count,
	const double *samples_uv, int n_samples,
	int clamp_bary,
	double *out_xyz)
{
	int s;

	for (s = 0; s < n_samples; s++)
	{
		double su = samples_uv[s * 2 + 0];
		double sv = samples_uv[s * 2 + 1];
		double best_margin = -1e30;
		double best_w0 = 0.0, best_w1 = 0.0, best_w2 = 0.0;
		long best_t = -1L;
		long ti;

		for (ti = 0; ti < tri_count; ti++)
		{
			long t = tri_list[ti];
			long ia = (long)tris[t * 3 + 0];
			long ib = (long)tris[t * 3 + 1];
			long ic = (long)tris[t * 3 + 2];
			double au = uv[ia * 2 + 0], av = uv[ia * 2 + 1];
			double e1u = uv[ib * 2 + 0] - au, e1v = uv[ib * 2 + 1] - av;
			double e2u = uv[ic * 2 + 0] - au, e2v = uv[ic * 2 + 1] - av;
			double det = e1u * e2v - e1v * e2u;
			double ru, rv, w1, w2, w0, margin;

			if (fabs(det) <= 1e-12)
				continue;
			ru = su - au;
			rv = sv - av;
			w1 = (ru * e2v - rv * e2u) / det;
			w2 = (e1u * rv - e1v * ru) / det;
			w0 = 1.0 - w1 - w2;
			margin = flora_min(w0, flora_min(w1, w2));
			if (margin > best_margin)
			{
				best_margin = margin;
				best_w0 = w0;
				best_w1 = w1;
				best_w2 = w2;
				best_t = t;
			}
		}

		if (best_t < 0 || (!clamp_bary && best_margin < -1e-4))
			return 0;

		if (clamp_bary)
		{
			double sum;

			if (best_w0 < 0.0) best_w0 = 0.0;
			if (best_w1 < 0.0) best_w1 = 0.0;
			if (best_w2 < 0.0) best_w2 = 0.0;
			sum = best_w0 + best_w1 + best_w2;
			if (sum > 1e-12)
			{
				best_w0 /= sum;
				best_w1 /= sum;
				best_w2 /= sum;
			}
			else
			{
				best_w0 = 1.0; best_w1 = 0.0; best_w2 = 0.0;
			}
		}

		{
			long ia = (long)tris[best_t * 3 + 0];
			long ib = (long)tris[best_t * 3 + 1];
			long ic = (long)tris[best_t * 3 + 2];

			out_xyz[s * 3 + 0] = best_w0 * pos[ia * 3 + 0] + best_w1 * pos[ib * 3 + 0] + best_w2 * pos[ic * 3 + 0];
			out_xyz[s * 3 + 1] = best_w0 * pos[ia * 3 + 1] + best_w1 * pos[ib * 3 + 1] + best_w2 * pos[ic * 3 + 1];
			out_xyz[s * 3 + 2] = best_w0 * pos[ia * 3 + 2] + best_w1 * pos[ib * 3 + 2] + best_w2 * pos[ic * 3 + 2];
		}
	}
	return 1;
}

/* ---------- 1. TREE TRUNKS, STUMPS, FALLEN LOGS (tree_form.py::_stem) */

static void flora_stump_relief(const double p[3], int low, double out_d[3])
{
	double x = p[0] + (low ? 0.051 : 0.084);
	double y = p[1] - (low ? 0.017 : 0.052);
	double z = p[2];
	double r = sqrt(x * x + y * y);
	double a = atan2(y, x);
	double height = low ? 0.42 : 1.455;
	double radius = low ? 0.45 : 0.54;
	double edge = flora_clamp((r / radius - 0.6) * 3.3, 0.0, 1.0);
	double lip = flora_clamp((z - height + 0.14) / 0.14, 0.0, 1.0);
	double turn = 25.0 * a + 2.5 * z + sin(8.0 * a + z * 4.5);
	double flute = sin(turn) + 0.51 * sin(43.0 * a - z * 4.6);
	double bark = edge * (0.007 * flute + 0.007 * sin(11.0 * a + 1.6 * z));
	double torn = sin(39.0 * a) + 0.68 * sin(16.0 * a + 2.0) + 0.51 * sin(72.0 * a);
	double cap = sin(44.0 * x - 11.0 * y) * cos(13.0 * y) + 0.55 * sin(54.0 * y);
	double lift = lip * (edge * (low ? 0.009 : 0.014) * torn + 0.004 * cap);

	out_d[0] = bark * cos(a);
	out_d[1] = bark * sin(a);
	out_d[2] = lift;
}

static int flora_refine_tree_bark(
	struct flora_mesh *m,
	const float *in_pos, long in_vcount,
	int species, int part_role,
	long max_tris)
{
	double bmin[3], bmax[3], extent[3], extent_max;
	int is_log = (species == SCENERY_FLORA_SPECIES_FALLEN_TRUNK);
	int is_stump = (species == SCENERY_FLORA_SPECIES_STUMP);
	int is_wall = (species == SCENERY_FLORA_SPECIES_WALL_TREE);
	int is_stump_rim = (part_role == SCENERY_FLORA_PART_STUMP_RIM);
	int low_stump;
	int levels;
	int level;
	long i, v;
	struct flora_geometry g;
	struct flora_geometry orig_g;
	double *wnrm = NULL;
	double *delta = NULL;
	double *smooth_n = NULL;
	int axis, ax_a, ax_b;
	double axis_min, axis_span, rel_scale;

	bmin[0] = bmin[1] = bmin[2] = DBL_MAX;
	bmax[0] = bmax[1] = bmax[2] = -DBL_MAX;
	for (v = 0; v < m->vcount; v++)
	{
		for (i = 0; i < 3; i++)
		{
			double c = m->pos[v * 3 + i];

			if (c < bmin[i]) bmin[i] = c;
			if (c > bmax[i]) bmax[i] = c;
		}
	}
	extent[0] = bmax[0] - bmin[0];
	extent[1] = bmax[1] - bmin[1];
	extent[2] = bmax[2] - bmin[2];
	extent_max = flora_max(extent[0], flora_max(extent[1], extent[2]));
	if (extent_max <= 1e-6)
		return 0;

	low_stump = (bmax[2] < 0.9);

	/* Choose subdivision levels within real-time triangle budget */
	levels = (m->tcount <= 90) ? 3 : 2;
	if (is_log)
		levels = 2;
	while (levels > 0 && m->tcount * (1L << (2 * levels)) > max_tris)
		levels--;
	if (levels <= 0)
		return 0;

	/* Subdivision with cubic Hermite tangent midpoint lift & fork rounding */
	for (level = 0; level < levels; level++)
	{
		struct flora_edge_pair *edges = NULL;
		long ecount = 0;
		double *edge_lift = NULL;
		long old_vcount = m->vcount;

		if (!flora_build_geometry(m->pos, m->vcount, m->tris, m->tcount, &g))
			return 0;

		wnrm = (double *)malloc((size_t)g.wcount * 3UL * sizeof(double));
		if (!wnrm)
		{
			flora_free_geometry(&g);
			return 0;
		}
		flora_average_chart_normals(m->nrm, g.chart, m->vcount, wnrm, g.wcount);

		if (!flora_subdivide(m, &edges, &ecount))
		{
			flora_safe_free(wnrm);
			flora_free_geometry(&g);
			return 0;
		}

		edge_lift = (double *)malloc((size_t)ecount * 3UL * sizeof(double));
		if (!edge_lift)
		{
			flora_safe_free(edges);
			flora_safe_free(wnrm);
			flora_free_geometry(&g);
			return 0;
		}

		for (i = 0; i < ecount; i++)
		{
			long lo = (long)edges[i].lo;
			long hi = (long)edges[i].hi;
			long wlo = g.chart[lo];
			long whi = g.chart[hi];
			const double *na = &wnrm[wlo * 3];
			const double *nb = &wnrm[whi * 3];
			double ex = m->pos[hi * 3 + 0] - m->pos[lo * 3 + 0];
			double ey = m->pos[hi * 3 + 1] - m->pos[lo * 3 + 1];
			double ez = m->pos[hi * 3 + 2] - m->pos[lo * 3 + 2];
			double elen = sqrt(ex * ex + ey * ey + ez * ez);
			double da = na[0] * ex + na[1] * ey + na[2] * ez;
			double db = nb[0] * ex + nb[1] * ey + nb[2] * ez;
			double dx = (db * nb[0] - da * na[0]) * 0.125;
			double dy = (db * nb[1] - da * na[1]) * 0.125;
			double dz = (db * nb[2] - da * na[2]) * 0.125;
			double dlen = sqrt(dx * dx + dy * dy + dz * dz);
			double limit = flora_min(elen * 0.14, extent_max * 0.0045);

			if (dlen > limit && dlen > 1e-12)
			{
				double sc = limit / dlen;

				dx *= sc;
				dy *= sc;
				dz *= sc;
			}
			edge_lift[i * 3 + 0] = dx;
			edge_lift[i * 3 + 1] = dy;
			edge_lift[i * 3 + 2] = dz;
		}

		flora_safe_free(edges);
		flora_safe_free(wnrm);
		wnrm = NULL;
		flora_free_geometry(&g);

		if (!flora_build_geometry(m->pos, m->vcount, m->tris, m->tcount, &g))
		{
			flora_safe_free(edge_lift);
			return 0;
		}

		delta = (double *)calloc((size_t)g.wcount * 3UL, sizeof(double));
		if (!delta)
		{
			flora_safe_free(edge_lift);
			flora_free_geometry(&g);
			return 0;
		}
		for (i = 0; i < ecount; i++)
		{
			long w = g.chart[old_vcount + i];

			delta[w * 3 + 0] = edge_lift[i * 3 + 0];
			delta[w * 3 + 1] = edge_lift[i * 3 + 1];
			delta[w * 3 + 2] = edge_lift[i * 3 + 2];
		}
		flora_safe_free(edge_lift);

		flora_move(g.points, g.wcount, delta, g.triangles, m->tcount, g.locked);
		flora_safe_free(delta);
		delta = NULL;

		/* Round angular forks along the surface normal only (tree_form.py:70-84) */
		if (level < 2 && !is_log && !is_stump)
		{
			double *normal = (double *)malloc((size_t)g.wcount * 3UL * sizeof(double));
			double *limit = (double *)malloc((size_t)g.wcount * sizeof(double));
			double *total = (double *)calloc((size_t)g.wcount, sizeof(double));
			double *count = (double *)calloc((size_t)g.wcount, sizeof(double));
			double *fdelta = (double *)calloc((size_t)g.wcount * 3UL, sizeof(double));

			if (normal && limit && total && count && fdelta)
			{
				flora_compute_normals_long(g.points, g.wcount, g.triangles, m->tcount, normal);
				for (i = 0; i < g.wcount; i++)
					limit[i] = 0.014;

				for (i = 0; i < g.ecount; i++)
				{
					long wa = g.edges[i * 2 + 0];
					long wb = g.edges[i * 2 + 1];
					double sx = g.points[wb * 3 + 0] - g.points[wa * 3 + 0];
					double sy = g.points[wb * 3 + 1] - g.points[wa * 3 + 1];
					double sz = g.points[wb * 3 + 2] - g.points[wa * 3 + 2];
					double dist = sqrt(sx * sx + sy * sy + sz * sz);
					double inv_d, la, lb, lim;

					if (dist < 1e-7)
						dist = 1e-7;
					inv_d = 1.0 / dist;
					lim = dist * 0.12;
					if (lim < limit[wa]) limit[wa] = lim;
					if (lim < limit[wb]) limit[wb] = lim;

					la = sx * normal[wa * 3 + 0] + sy * normal[wa * 3 + 1] + sz * normal[wa * 3 + 2];
					lb = -(sx * normal[wb * 3 + 0] + sy * normal[wb * 3 + 1] + sz * normal[wb * 3 + 2]);
					total[wa] += la * inv_d;
					count[wa] += inv_d;
					total[wb] += lb * inv_d;
					count[wb] += inv_d;
				}

				for (i = 0; i < g.wcount; i++)
				{
					double mv = (count[i] > 1e-7) ? flora_clamp(0.64 * total[i] / count[i], -limit[i], limit[i]) : 0.0;

					fdelta[i * 3 + 0] = normal[i * 3 + 0] * mv;
					fdelta[i * 3 + 1] = normal[i * 3 + 1] * mv;
					fdelta[i * 3 + 2] = normal[i * 3 + 2] * mv;
				}
				flora_move(g.points, g.wcount, fdelta, g.triangles, m->tcount, g.locked);
			}
			flora_safe_free(normal);
			flora_safe_free(limit);
			flora_safe_free(total);
			flora_safe_free(count);
			flora_safe_free(fdelta);
		}

		for (v = 0; v < m->vcount; v++)
		{
			long w = g.chart[v];

			m->pos[v * 3 + 0] = g.points[w * 3 + 0];
			m->pos[v * 3 + 1] = g.points[w * 3 + 1];
			m->pos[v * 3 + 2] = g.points[w * 3 + 2];
		}
		flora_free_geometry(&g);
	}

	/* Organic flutes, basal root buttress swell & lengthwise bark ridges */
	if (!flora_build_geometry(m->pos, m->vcount, m->tris, m->tcount, &g))
		return 0;

	wnrm = (double *)malloc((size_t)g.wcount * 3UL * sizeof(double));
	delta = (double *)calloc((size_t)g.wcount * 3UL, sizeof(double));
	if (!wnrm || !delta)
	{
		flora_safe_free(wnrm);
		flora_safe_free(delta);
		flora_free_geometry(&g);
		return 0;
	}
	flora_average_chart_normals(m->nrm, g.chart, m->vcount, wnrm, g.wcount);

	axis = is_log ? 0 : 2;
	ax_a = is_log ? 1 : 0;
	ax_b = is_log ? 2 : 1;
	axis_min = DBL_MAX;
	for (i = 0; i < g.wcount; i++)
	{
		if (g.points[i * 3 + axis] < axis_min)
			axis_min = g.points[i * 3 + axis];
	}
	axis_span = flora_max(extent[axis], 1e-6);
	rel_scale = flora_min(0.024, flora_min(extent_max * 0.0038, flora_max(extent[ax_a], extent[ax_b]) * 0.056));

	for (i = 0; i < g.wcount; i++)
	{
		double na = wnrm[i * 3 + ax_a];
		double nb = wnrm[i * 3 + ax_b];
		double nax = wnrm[i * 3 + axis];
		double angle = atan2(nb, na);
		double t = (g.points[i * 3 + axis] - axis_min) / axis_span;
		double wave = 7.0 * angle + 2.0 * t + 0.43 * sin(3.0 * angle - 6.0 * t);
		double groove = 0.68 * sin(wave) + 0.32 * sin(13.0 * angle - 3.0 * t);
		double buttress = 0.0;
		double relief;

		if (!is_log && !is_wall)
		{
			double dt = (t - 0.12) / 0.17;
			double base_b = exp(-(dt * dt));
			double lobe = 0.5 + 0.5 * sin(5.0 * angle + 0.5);

			buttress = 2.9 * base_b * lobe * lobe;
		}
		relief = rel_scale * (1.0 - nax * nax) * (groove * (is_log ? 1.0 : (1.0 - 0.79 * t)) + buttress);
		delta[i * 3 + 0] = wnrm[i * 3 + 0] * relief;
		delta[i * 3 + 1] = wnrm[i * 3 + 1] * relief;
		delta[i * 3 + 2] = wnrm[i * 3 + 2] * relief;
	}

	flora_move(g.points, g.wcount, delta, g.triangles, m->tcount, g.locked);
	flora_safe_free(wnrm);
	flora_safe_free(delta);
	wnrm = NULL;
	delta = NULL;

	/* Test cumulative displacement against the original surface (tree_form.py:111-136) */
	if (!flora_build_geometry(m->orig_pos, m->vcount, m->tris, m->tcount, &orig_g))
	{
		flora_free_geometry(&g);
		return 0;
	}

	delta = (double *)calloc((size_t)orig_g.wcount * 3UL, sizeof(double));
	wnrm = (double *)malloc((size_t)orig_g.wcount * 3UL * sizeof(double));
	if (!delta || !wnrm)
	{
		flora_safe_free(delta);
		flora_safe_free(wnrm);
		flora_free_geometry(&orig_g);
		flora_free_geometry(&g);
		return 0;
	}

	for (v = 0; v < m->vcount; v++)
	{
		long ow = orig_g.chart[v];
		long cw = g.chart[v];

		delta[ow * 3 + 0] = g.points[cw * 3 + 0] - orig_g.points[ow * 3 + 0];
		delta[ow * 3 + 1] = g.points[cw * 3 + 1] - orig_g.points[ow * 3 + 1];
		delta[ow * 3 + 2] = g.points[cw * 3 + 2] - orig_g.points[ow * 3 + 2];
	}
	flora_free_geometry(&g);

	flora_average_chart_normals(m->nrm, orig_g.chart, m->vcount, wnrm, orig_g.wcount);

	if (!is_stump && !is_log)
	{
		double step = flora_min(0.0052, 0.0011 * extent_max);

		for (i = 0; i < orig_g.wcount; i++)
		{
			double x = orig_g.points[i * 3 + 0];
			double y = orig_g.points[i * 3 + 1];
			double z = orig_g.points[i * 3 + 2];
			double bend = sin(6.3 * z + 2.8 * x) + 0.53 * sin(10.6 * y - z);
			double mod = sin(47.0 * x + 13.0 * y + bend) + sin(53.0 * y - 7.0 * x + 0.65 * bend);

			delta[i * 3 + 0] += step * mod * wnrm[i * 3 + 0];
			delta[i * 3 + 1] += step * mod * wnrm[i * 3 + 1];
			delta[i * 3 + 2] += step * mod * wnrm[i * 3 + 2];
		}
	}
	else if (is_stump)
	{
		double height = low_stump ? 0.42 : 1.455;

		for (i = 0; i < orig_g.wcount; i++)
		{
			double srel[3];
			double blend = flora_clamp((height - 0.09 - orig_g.points[i * 3 + 2]) / 0.16, 0.0, 1.0);

			flora_stump_relief(&orig_g.points[i * 3], low_stump, srel);
			delta[i * 3 + 0] = delta[i * 3 + 0] * blend + srel[0];
			delta[i * 3 + 1] = delta[i * 3 + 1] * blend + srel[1];
			delta[i * 3 + 2] = delta[i * 3 + 2] * blend + srel[2];
			if (orig_g.points[i * 3 + 2] >= 0.0)
				orig_g.locked[i] = 0;
		}
	}

	flora_move(orig_g.points, orig_g.wcount, delta, orig_g.triangles, m->tcount, orig_g.locked);
	flora_safe_free(delta);
	flora_safe_free(wnrm);

	smooth_n = (double *)malloc((size_t)orig_g.wcount * 3UL * sizeof(double));
	if (!smooth_n)
	{
		flora_free_geometry(&orig_g);
		return 0;
	}
	flora_compute_normals_long(orig_g.points, orig_g.wcount, orig_g.triangles, m->tcount, smooth_n);

	for (v = 0; v < m->vcount; v++)
	{
		long ow = orig_g.chart[v];
		double nn[3];

		m->pos[v * 3 + 0] = orig_g.points[ow * 3 + 0];
		m->pos[v * 3 + 1] = orig_g.points[ow * 3 + 1];
		m->pos[v * 3 + 2] = orig_g.points[ow * 3 + 2];

		nn[0] = 0.51 * smooth_n[ow * 3 + 0] + 0.49 * m->nrm[v * 3 + 0];
		nn[1] = 0.51 * smooth_n[ow * 3 + 1] + 0.49 * m->nrm[v * 3 + 1];
		nn[2] = 0.51 * smooth_n[ow * 3 + 2] + 0.49 * m->nrm[v * 3 + 2];
		flora_unit3(nn);
		m->nrm[v * 3 + 0] = nn[0];
		m->nrm[v * 3 + 1] = nn[1];
		m->nrm[v * 3 + 2] = nn[2];
	}
	flora_safe_free(smooth_n);
	flora_free_geometry(&orig_g);

	flora_split_flipped_corners(m);

	/* Append tapered 3D wood splinters along the torn rim of stumps (tree_form.py::_splinters) */
	if (is_stump && is_stump_rim && m->tcount + 40L <= max_tris)
	{
		long *roots = (long *)malloc((size_t)m->vcount * sizeof(long));
		long rcount = 0;

		if (roots)
		{
			unsigned long rng = 52UL;
			double cx = low_stump ? -0.051 : -0.084;
			double cy = low_stump ? 0.017 : 0.052;
			long max_shards = (max_tris - m->tcount) / 40L;
			long n_pick, k;

			for (v = 0; v < m->vcount; v++)
			{
				if (m->uv[v * 2 + 1] > 0.06)
					roots[rcount++] = v;
			}
			if (max_shards > 48L)
				max_shards = 48L;
			n_pick = (rcount < max_shards) ? rcount : max_shards;

			/* Deterministic partial Fisher-Yates shuffle */
			for (k = 0; k < n_pick; k++)
			{
				long swap_i = k + (long)(flora_rng_next(&rng) % (unsigned long)(rcount - k));
				long tmp = roots[k];
				long rv;
				double dir[3], side[3], origin[3], h;
				int j;

				roots[k] = roots[swap_i];
				roots[swap_i] = tmp;
				rv = roots[k];

				origin[0] = m->pos[rv * 3 + 0];
				origin[1] = m->pos[rv * 3 + 1];
				origin[2] = m->pos[rv * 3 + 2];
				dir[0] = origin[0] - cx;
				dir[1] = origin[1] - cy;
				dir[2] = 0.0;
				flora_unit3(dir);

				origin[0] -= 0.007 * dir[0];
				origin[1] -= 0.007 * dir[1];
				origin[2] -= 0.012;

				h = flora_rng_uniform(&rng, 0.036, 0.084) * (low_stump ? 0.77 : 1.0);
				side[0] = -dir[1];
				side[1] = dir[0];
				side[2] = 0.0;

				for (j = 0; j < 2; j++)
				{
					double off_s = (double)j * flora_rng_uniform(&rng, 0.003, 0.013);
					double d_rad = flora_rng_uniform(&rng, -0.24, 0.10);
					double d_sid = flora_rng_uniform(&rng, -0.18, 0.18);
					double sc = 1.0 - (double)j * 0.32;
					double a[3], b[3], mid[3];
					double cu = flora_rng_uniform(&rng, 0.15, 0.72);
					double cv = flora_rng_uniform(&rng, 0.12, 0.24);
					long sv = flora_nearest_input_vert(in_pos, in_vcount, origin[0], origin[1], origin[2]);

					a[0] = origin[0] + side[0] * off_s;
					a[1] = origin[1] + side[1] * off_s;
					a[2] = origin[2];

					b[0] = a[0] + h * (d_rad * dir[0] + d_sid * side[0]) * sc;
					b[1] = a[1] + h * (d_rad * dir[1] + d_sid * side[1]) * sc;
					b[2] = a[2] + h * sc;

					mid[0] = 0.5 * (a[0] + b[0]) - 0.023 * h * dir[0];
					mid[1] = 0.5 * (a[1] + b[1]) - 0.023 * h * dir[1];
					mid[2] = 0.5 * (a[2] + b[2]);

					flora_append_twig(m, a, mid, b, 0.067 * h, cu, cv, sv, max_tris);
				}
			}
			flora_safe_free(roots);
		}
	}

	return 1;
}

/* ---------- 2. TREE CANOPIES & SNOW PINE SPRAYS (tree_form.py::_crown + pine.py) */

static void flora_append_pine_spray(
	struct flora_mesh *m,
	const double root[3],
	const double tip[3],
	double width,
	double twist,
	double v_top,
	long src_vert,
	long max_tris)
{
	static const double gx[3] = { -1.0, 0.0, 1.0 };
	static const double gy[3] = { 0.0, 0.49, 1.0 };
	static const int quads[4] = { 0, 1, 3, 4 };
	double axis[3], side[3], sa[3], across[3], up[3];
	double ct, st;
	long base_v;
	int iy, ix, q;

	if (m->tcount + 8L > max_tris || m->vcount + 9L > FLORA_MAX_VERTS)
		return;

	axis[0] = tip[0] - root[0];
	axis[1] = tip[1] - root[1];
	axis[2] = tip[2] - root[2];
	if (flora_unit3(axis) <= 1e-8)
		return;

	/* side = unit(cross(axis, zaxis)) */
	side[0] = axis[1];
	side[1] = -axis[0];
	side[2] = 0.0;
	if (flora_unit3(side) <= 1e-8)
		return;

	flora_cross(side[0], side[1], side[2], axis[0], axis[1], axis[2], &sa[0], &sa[1], &sa[2]);
	ct = cos(twist);
	st = sin(twist);
	across[0] = side[0] * ct + sa[0] * st;
	across[1] = side[1] * ct + sa[1] * st;
	across[2] = side[2] * ct + sa[2] * st;

	flora_cross(across[0], across[1], across[2], axis[0], axis[1], axis[2], &up[0], &up[1], &up[2]);
	if (flora_unit3(up) <= 1e-8)
		return;

	base_v = m->vcount;
	for (iy = 0; iy < 3; iy++)
	{
		for (ix = 0; ix < 3; ix++)
		{
			double x = gx[ix];
			double y = gy[iy];
			double lift = width * (0.46 * (1.0 - x * x) + 0.39 * y * (1.0 - y));
			double px = root[0] + y * (tip[0] - root[0]) + width * x * across[0] + lift * up[0];
			double py = root[1] + y * (tip[1] - root[1]) + width * x * across[1] + lift * up[1];
			double pz = root[2] + y * (tip[2] - root[2]) + width * x * across[2] + lift * up[2];
			double nrm[3];

			nrm[0] = up[0] + 0.66 * x * across[0];
			nrm[1] = up[1] + 0.66 * x * across[1];
			nrm[2] = up[2] + 0.66 * x * across[2] + 0.48;
			flora_unit3(nrm);

			if (flora_mesh_add_vert(m, px, py, pz,
					0.899 + 0.095 * x, v_top - 0.242 * y,
					nrm[0], nrm[1], nrm[2], src_vert) < 0)
				return;
		}
	}

	for (q = 0; q < 4; q++)
	{
		long k = base_v + (long)quads[q];

		flora_mesh_add_tri(m, k, k + 3, k + 1);
		flora_mesh_add_tri(m, k + 1, k + 3, k + 4);
	}
}

static int flora_refine_tree_crown(
	struct flora_mesh *m,
	const float *in_pos, long in_vcount,
	int species,
	long max_tris)
{
	int is_wall = (species == SCENERY_FLORA_SPECIES_WALL_TREE);
	int is_snow_pine = (species == SCENERY_FLORA_SPECIES_SNOW_PINE);
	long orig_vcount = m->vcount;
	long orig_tcount = m->tcount;
	double *orig_pos_copy = NULL;
	double *orig_uv_copy = NULL;
	double *orig_nrm_copy = NULL;
	unsigned short *orig_tris_copy = NULL;
	long *orig_src_copy = NULL;
	struct flora_edge_pair *edges = NULL;
	long ecount = 0;
	double *delta = NULL;
	double *smooth_n = NULL;
	int levels;
	int level;
	long i, v;

	levels = (m->tcount <= 64) ? 2 : 1;
	while (levels > 0 && m->tcount * (1L << (2 * levels)) > max_tris)
		levels--;
	if (levels <= 0)
		return 0;

	/* Save original cards for hinged lateral spray augmentation */
	orig_pos_copy = (double *)malloc((size_t)orig_vcount * 3UL * sizeof(double));
	orig_uv_copy = (double *)malloc((size_t)orig_vcount * 2UL * sizeof(double));
	orig_nrm_copy = (double *)malloc((size_t)orig_vcount * 3UL * sizeof(double));
	orig_tris_copy = (unsigned short *)malloc((size_t)orig_tcount * 3UL * sizeof(unsigned short));
	orig_src_copy = (long *)malloc((size_t)orig_vcount * sizeof(long));
	if (!orig_pos_copy || !orig_uv_copy || !orig_nrm_copy || !orig_tris_copy || !orig_src_copy)
	{
		flora_safe_free(orig_pos_copy);
		flora_safe_free(orig_uv_copy);
		flora_safe_free(orig_nrm_copy);
		flora_safe_free(orig_tris_copy);
		flora_safe_free(orig_src_copy);
		return 0;
	}
	memcpy(orig_pos_copy, m->pos, (size_t)orig_vcount * 3UL * sizeof(double));
	memcpy(orig_uv_copy, m->uv, (size_t)orig_vcount * 2UL * sizeof(double));
	memcpy(orig_nrm_copy, m->nrm, (size_t)orig_vcount * 3UL * sizeof(double));
	memcpy(orig_tris_copy, m->tris, (size_t)orig_tcount * 3UL * sizeof(unsigned short));
	memcpy(orig_src_copy, m->src_vert, (size_t)orig_vcount * sizeof(long));

	/* Cup each sheet along its local normal (tree_form.py:329-338) */
	for (level = 0; level < levels; level++)
	{
		long prev_v = m->vcount;

		if (!flora_subdivide(m, &edges, &ecount))
			break;

		delta = (double *)calloc((size_t)m->vcount * 3UL, sizeof(double));
		if (delta)
		{
			double cup_factor = (level == 0) ? 0.083 : 0.042;

			for (i = 0; i < ecount; i++)
			{
				long lo = (long)edges[i].lo;
				long hi = (long)edges[i].hi;
				long mv = prev_v + i;
				double ex = m->pos[hi * 3 + 0] - m->pos[lo * 3 + 0];
				double ey = m->pos[hi * 3 + 1] - m->pos[lo * 3 + 1];
				double ez = m->pos[hi * 3 + 2] - m->pos[lo * 3 + 2];
				double depth = sqrt(ex * ex + ey * ey + ez * ez) * cup_factor;

				delta[mv * 3 + 0] = m->nrm[mv * 3 + 0] * depth;
				delta[mv * 3 + 1] = m->nrm[mv * 3 + 1] * depth;
				delta[mv * 3 + 2] = m->nrm[mv * 3 + 2] * depth;
			}
			flora_move_u16(m->pos, m->vcount, delta, m->tris, m->tcount);
			flora_safe_free(delta);
		}
		flora_safe_free(edges);
		edges = NULL;
	}

	smooth_n = (double *)malloc((size_t)m->vcount * 3UL * sizeof(double));
	if (smooth_n)
	{
		flora_compute_normals_u16(m->pos, m->vcount, m->tris, m->tcount, smooth_n);
		for (v = 0; v < m->vcount; v++)
		{
			double nn[3];

			nn[0] = 0.53 * m->nrm[v * 3 + 0] + 0.47 * smooth_n[v * 3 + 0];
			nn[1] = 0.53 * m->nrm[v * 3 + 1] + 0.47 * smooth_n[v * 3 + 1];
			nn[2] = 0.53 * m->nrm[v * 3 + 2] + 0.47 * smooth_n[v * 3 + 2];
			flora_unit3(nn);
			m->nrm[v * 3 + 0] = nn[0];
			m->nrm[v * 3 + 1] = nn[1];
			m->nrm[v * 3 + 2] = nn[2];
		}
		flora_safe_free(smooth_n);
	}

	/* Hinged lateral sprays on non-wall canopies for 3D parallax fullness (tree_form.py:367-382) */
	if (!is_wall && m->tcount < max_tris)
	{
		long *cards = flora_find_cards(orig_vcount, orig_tris_copy, orig_tcount);
		long *vremap = (long *)malloc((size_t)orig_vcount * sizeof(long));
		unsigned char *seen_card = (unsigned char *)calloc((size_t)orig_vcount, sizeof(unsigned char));

		if (cards && vremap && seen_card)
		{
			long card_index = 0;
			long root_v;

			for (root_v = 0; root_v < orig_vcount; root_v++)
			{
				long cid = cards[root_v];
				double center[3], start[3], axis[3];
				double best_r2 = DBL_MAX;
				double bmin_c[3], bmax_c[3], span_c;
				double angle, ca, sa, scale_s;
				long cv_count = 0, ct_count = 0, t;

				if (seen_card[cid])
					continue;
				seen_card[cid] = 1;

				/* Leave gaps (skip 1 in 3 cards) */
				if ((card_index % 3L) == 1L)
				{
					card_index++;
					continue;
				}

				center[0] = center[1] = center[2] = 0.0;
				bmin_c[0] = bmin_c[1] = bmin_c[2] = DBL_MAX;
				bmax_c[0] = bmax_c[1] = bmax_c[2] = -DBL_MAX;
				for (v = 0; v < orig_vcount; v++)
				{
					if (cards[v] == cid)
					{
						double px = orig_pos_copy[v * 3 + 0];
						double py = orig_pos_copy[v * 3 + 1];
						double pz = orig_pos_copy[v * 3 + 2];

						center[0] += px; center[1] += py; center[2] += pz;
						if (px < bmin_c[0]) bmin_c[0] = px;
						if (py < bmin_c[1]) bmin_c[1] = py;
						if (pz < bmin_c[2]) bmin_c[2] = pz;
						if (px > bmax_c[0]) bmax_c[0] = px;
						if (py > bmax_c[1]) bmax_c[1] = py;
						if (pz > bmax_c[2]) bmax_c[2] = pz;
						cv_count++;
					}
				}
				if (cv_count < 3)
				{
					card_index++;
					continue;
				}
				for (t = 0; t < orig_tcount; t++)
				{
					if (cards[orig_tris_copy[t * 3 + 0]] == cid)
						ct_count++;
				}
				if (ct_count <= 0 || m->tcount + ct_count > max_tris || m->vcount + cv_count > FLORA_MAX_VERTS)
				{
					card_index++;
					continue;
				}

				span_c = flora_max(bmax_c[0] - bmin_c[0], flora_max(bmax_c[1] - bmin_c[1], bmax_c[2] - bmin_c[2]));
				if (span_c < 1e-6)
				{
					card_index++;
					continue;
				}
				center[0] /= (double)cv_count;
				center[1] /= (double)cv_count;
				center[2] /= (double)cv_count;

				/* Anchor at the card vertex closest to the trunk Z axis */
				start[0] = center[0]; start[1] = center[1]; start[2] = center[2];
				for (v = 0; v < orig_vcount; v++)
				{
					if (cards[v] == cid)
					{
						double px = orig_pos_copy[v * 3 + 0];
						double py = orig_pos_copy[v * 3 + 1];
						double r2 = px * px + py * py;

						if (r2 < best_r2)
						{
							best_r2 = r2;
							start[0] = px;
							start[1] = py;
							start[2] = orig_pos_copy[v * 3 + 2];
						}
					}
				}

				axis[0] = center[0] - start[0];
				axis[1] = center[1] - start[1];
				axis[2] = center[2] - start[2];
				if (flora_unit3(axis) <= 1e-6)
				{
					card_index++;
					continue;
				}

				angle = ((card_index & 1L) ? -1.0 : 1.0) * (0.71 + 0.28 * sin(4.17 * (double)card_index));
				ca = cos(angle);
				sa = sin(angle);
				scale_s = 0.55 + 0.085 * cos(2.47 * (double)card_index);

				for (v = 0; v < orig_vcount; v++)
				{
					if (cards[v] == cid)
					{
						double rx = orig_pos_copy[v * 3 + 0] - start[0];
						double ry = orig_pos_copy[v * 3 + 1] - start[1];
						double rz = orig_pos_copy[v * 3 + 2] - start[2];
						double cx, cy, cz, ad;
						double tx, ty, tz;
						double n0[3], nrot[3], ncx, ncy, ncz, nad;

						flora_cross(axis[0], axis[1], axis[2], rx, ry, rz, &cx, &cy, &cz);
						ad = axis[0] * rx + axis[1] * ry + axis[2] * rz;
						tx = start[0] + scale_s * (ca * rx + sa * cx + (1.0 - ca) * ad * axis[0]);
						ty = start[1] + scale_s * (ca * ry + sa * cy + (1.0 - ca) * ad * axis[1]);
						tz = start[2] + scale_s * (ca * rz + sa * cz + (1.0 - ca) * ad * axis[2]);

						n0[0] = orig_nrm_copy[v * 3 + 0];
						n0[1] = orig_nrm_copy[v * 3 + 1];
						n0[2] = orig_nrm_copy[v * 3 + 2];
						flora_cross(axis[0], axis[1], axis[2], n0[0], n0[1], n0[2], &ncx, &ncy, &ncz);
						nad = axis[0] * n0[0] + axis[1] * n0[1] + axis[2] * n0[2];
						nrot[0] = ca * n0[0] + sa * ncx + (1.0 - ca) * nad * axis[0];
						nrot[1] = ca * n0[1] + sa * ncy + (1.0 - ca) * nad * axis[1];
						nrot[2] = ca * n0[2] + sa * ncz + (1.0 - ca) * nad * axis[2];
						flora_unit3(nrot);

						vremap[v] = flora_mesh_add_vert(m, tx, ty, tz,
							orig_uv_copy[v * 2 + 0], orig_uv_copy[v * 2 + 1],
							nrot[0], nrot[1], nrot[2], orig_src_copy[v]);
					}
				}

				for (t = 0; t < orig_tcount; t++)
				{
					long a = (long)orig_tris_copy[t * 3 + 0];
					long b = (long)orig_tris_copy[t * 3 + 1];
					long c = (long)orig_tris_copy[t * 3 + 2];

					if (cards[a] == cid && vremap[a] >= 0 && vremap[b] >= 0 && vremap[c] >= 0)
						flora_mesh_add_tri(m, vremap[a], vremap[b], vremap[c]);
				}
				card_index++;
			}
		}
		flora_safe_free(cards);
		flora_safe_free(vremap);
		flora_safe_free(seen_card);
	}

	/* Snow pine: add tiered curved snowy bough sprays (pine.py::snow_pine) */
	if (is_snow_pine && orig_tcount >= 300 && m->tcount + 192L <= max_tris)
	{
		double z_low = DBL_MAX, z_high = -DBL_MAX;
		unsigned long rng = 60UL;
		int tier, bough;

		for (v = 0; v < orig_vcount; v++)
		{
			double z = orig_pos_copy[v * 3 + 2];

			if (z < z_low) z_low = z;
			if (z > z_high) z_high = z;
		}
		if (z_high - z_low > 1.5)
		{
			for (tier = 0; tier < 6; tier++)
			{
				double tf = (double)tier / 5.0;
				double h = (z_low + 1.04) + tf * ((z_high - 0.18) - (z_low + 1.04));
				double t = (h - z_low) / (z_high - z_low);
				double root[3];
				double span = 0.22;
				double len;

				root[0] = 0.072 + 0.048 * t;
				root[1] = -0.039 + 0.031 * t;
				root[2] = h;
				for (v = 0; v < orig_vcount; v++)
				{
					if (fabs(orig_pos_copy[v * 3 + 2] - h + 0.32) < 0.45)
					{
						double dx = orig_pos_copy[v * 3 + 0] - root[0];
						double dy = orig_pos_copy[v * 3 + 1] - root[1];
						double r = sqrt(dx * dx + dy * dy);

						if (r > span)
							span = r;
					}
				}
				len = 0.52 * span + 0.40 * (1.37 - t);
				for (bough = 0; bough < 4; bough++)
				{
					double theta = (double)tier * 2.4 + ((double)bough + flora_rng_uniform(&rng, -0.24, 0.24)) * (2.0 * FLORA_PI / 4.0);
					double droop = 0.55 - 0.36 * t + flora_rng_uniform(&rng, -0.17, 0.17);
					double arm_len = len * flora_rng_uniform(&rng, 0.78, 1.16);
					double tip[3];
					double v_top = (flora_rng_next(&rng) & 1UL) ? 0.997 : 0.497;
					long sv;

					tip[0] = root[0] + arm_len * cos(theta);
					tip[1] = root[1] + arm_len * sin(theta);
					tip[2] = root[2] - arm_len * droop;
					sv = flora_nearest_input_vert(in_pos, in_vcount, tip[0], tip[1], tip[2]);
					flora_append_pine_spray(m, root, tip, len * 0.164,
						flora_rng_uniform(&rng, -0.52, 0.52), v_top, sv, max_tris);
				}
			}
		}
	}

	flora_safe_free(orig_pos_copy);
	flora_safe_free(orig_uv_copy);
	flora_safe_free(orig_nrm_copy);
	flora_safe_free(orig_tris_copy);
	flora_safe_free(orig_src_copy);
	return 1;
}

/* ---------- 3. BROADLEAF / SWAMP 3D PETIOLE STALKS (shrub_form.py::_petioles) */

static int flora_try_broadleaf_petioles(
	struct flora_mesh *m,
	const float *in_pos, long in_vcount,
	long max_tris)
{
	static const double bez_t[9] = { 0.0, 0.14, 0.29, 0.45, 0.62, 0.77, 0.89, 0.96, 1.0 };
	static const double rad_t[9] = { 0.31, 0.28, 0.25, 0.22, 0.19, 0.17, 0.155, 0.115, 0.025 };
	long *middles = NULL;
	long mcount = 0;
	unsigned char *core = NULL;
	unsigned char *in_nb = NULL;
	struct flora_mesh out_m;
	long v, t, k;

	core = (unsigned char *)calloc((size_t)m->vcount, sizeof(unsigned char));
	middles = (long *)malloc((size_t)m->vcount * sizeof(long));
	in_nb = (unsigned char *)calloc((size_t)m->vcount, sizeof(unsigned char));
	if (!core || !middles || !in_nb)
	{
		flora_safe_free(core);
		flora_safe_free(middles);
		flora_safe_free(in_nb);
		return 0;
	}

	for (v = 0; v < m->vcount; v++)
	{
		if (fabs(m->uv[v * 2 + 0] - 0.938) < 0.004)
		{
			core[v] = 1;
			if (fabs(m->uv[v * 2 + 1] - 0.50) < 0.015)
				middles[mcount++] = v;
		}
	}

	if (mcount <= 0)
	{
		flora_safe_free(core);
		flora_safe_free(middles);
		flora_safe_free(in_nb);
		return 0;
	}

	flora_mesh_init(&out_m);

	for (k = 0; k < mcount; k++)
	{
		long mid_v = middles[k];
		long rail[3];
		long edges[2];
		int n_rail = 0, n_edge = 0;
		double p_root[3], p_mid[3], p_top[3], p_ctrl[3];
		double width, la, lb, w, line[9 * 3], radii[9];
		int r;

		memset(in_nb, 0, (size_t)m->vcount);
		for (t = 0; t < m->tcount; t++)
		{
			long a = (long)m->tris[t * 3 + 0];
			long b = (long)m->tris[t * 3 + 1];
			long c = (long)m->tris[t * 3 + 2];

			if (a == mid_v || b == mid_v || c == mid_v)
			{
				in_nb[a] = 1;
				in_nb[b] = 1;
				in_nb[c] = 1;
			}
		}

		for (v = 0; v < m->vcount; v++)
		{
			if (!in_nb[v])
				continue;
			if (core[v])
			{
				if (n_rail < 3)
					rail[n_rail++] = v;
				else
					n_rail = 99;
			}
			else if (fabs(m->uv[v * 2 + 1] - 0.50) < 0.015)
			{
				if (n_edge < 2)
					edges[n_edge++] = v;
				else
					n_edge = 99;
			}
		}

		if (n_rail != 3 || n_edge != 2)
		{
			flora_mesh_free(&out_m);
			flora_safe_free(core);
			flora_safe_free(middles);
			flora_safe_free(in_nb);
			return 0;
		}

		/* Sort rail by descending V (root has V~1, mid has V~0.5, top has V~0) */
		for (r = 0; r < 2; r++)
		{
			int r2;

			for (r2 = r + 1; r2 < 3; r2++)
			{
				if (m->uv[rail[r2] * 2 + 1] > m->uv[rail[r] * 2 + 1])
				{
					long tmp = rail[r];

					rail[r] = rail[r2];
					rail[r2] = tmp;
				}
			}
		}

		for (r = 0; r < 3; r++)
		{
			p_root[r] = m->pos[rail[0] * 3 + r];
			p_mid[r] = m->pos[rail[1] * 3 + r];
			p_top[r] = m->pos[rail[2] * 3 + r];
		}

		{
			double dx = m->pos[edges[0] * 3 + 0] - m->pos[edges[1] * 3 + 0];
			double dy = m->pos[edges[0] * 3 + 1] - m->pos[edges[1] * 3 + 1];
			double dz = m->pos[edges[0] * 3 + 2] - m->pos[edges[1] * 3 + 2];

			width = sqrt(dx * dx + dy * dy + dz * dz);
		}
		la = sqrt(
			(p_mid[0] - p_root[0]) * (p_mid[0] - p_root[0]) +
			(p_mid[1] - p_root[1]) * (p_mid[1] - p_root[1]) +
			(p_mid[2] - p_root[2]) * (p_mid[2] - p_root[2]));
		lb = sqrt(
			(p_top[0] - p_mid[0]) * (p_top[0] - p_mid[0]) +
			(p_top[1] - p_mid[1]) * (p_top[1] - p_mid[1]) +
			(p_top[2] - p_mid[2]) * (p_top[2] - p_mid[2]));
		if (la < 1e-6 || lb < 1e-6 || width < 1e-6)
		{
			flora_mesh_free(&out_m);
			flora_safe_free(core);
			flora_safe_free(middles);
			flora_safe_free(in_nb);
			return 0;
		}

		w = la / (la + lb);
		for (r = 0; r < 3; r++)
		{
			p_ctrl[r] = (p_mid[r] - (1.0 - w) * (1.0 - w) * p_root[r] - w * w * p_top[r]) /
				(2.0 * w * (1.0 - w));
		}

		for (r = 0; r < 9; r++)
		{
			double bt = bez_t[r];
			double omt = 1.0 - bt;

			line[r * 3 + 0] = omt * omt * p_root[0] + 2.0 * bt * omt * p_ctrl[0] + bt * bt * p_top[0];
			line[r * 3 + 1] = omt * omt * p_root[1] + 2.0 * bt * omt * p_ctrl[1] + bt * bt * p_top[1];
			line[r * 3 + 2] = omt * omt * p_root[2] + 2.0 * bt * omt * p_ctrl[2] + bt * bt * p_top[2];
			radii[r] = width * rad_t[r];
		}

		{
			long sv = flora_nearest_input_vert(in_pos, in_vcount, p_mid[0], p_mid[1], p_mid[2]);

			if (!flora_append_tube(&out_m, line, 9, 8, radii, NULL,
					0.93, 0.01, 0.995, 0.005, 1, sv, max_tris))
			{
				flora_mesh_free(&out_m);
				flora_safe_free(core);
				flora_safe_free(middles);
				flora_safe_free(in_nb);
				return 0;
			}
		}
	}

	flora_safe_free(core);
	flora_safe_free(middles);
	flora_safe_free(in_nb);

	if (out_m.tcount <= 0)
	{
		flora_mesh_free(&out_m);
		return 0;
	}

	/* Recompute smooth normals on the new stalks */
	{
		double *sn = (double *)malloc((size_t)out_m.vcount * 3UL * sizeof(double));

		if (sn)
		{
			flora_compute_normals_u16(out_m.pos, out_m.vcount, out_m.tris, out_m.tcount, sn);
			memcpy(out_m.nrm, sn, (size_t)out_m.vcount * 3UL * sizeof(double));
			flora_safe_free(sn);
		}
	}

	flora_mesh_free(m);
	*m = out_m;
	return 1;
}

/* ---------- 4. UNDERSTORY SHRUBS, FERNS, SNOW BUSHES, BROADLEAF, YELLOW PLANTS (shrub_form.py) */

static void flora_shrub_fold_delta(
	int species, int part_role,
	const double p[3], const double uv[2], const double n[3],
	double span, double out_d[3])
{
	double u = uv[0];
	double v = uv[1];
	double lift = 0.0;

	if (species == SCENERY_FLORA_SPECIES_SNOW_BUSH)
	{
		double t = flora_clamp(v - 1.0, 0.0, 1.0);
		int twig = (u > 0.60);
		double x = twig ? ((u - 0.79) * 5.0) : ((u - 0.28) * 3.0);
		double bow = sin(FLORA_PI * t);

		lift = 0.021 * bow * (1.0 - 0.6 * x * x)
		     + 0.014 * x * bow * sin(5.0 * t + p[0] * 6.0 / span)
		     + 0.005 * bow * sin(27.0 * u + 16.0 * v) * sin(18.0 * v - 9.0 * u);
	}
	else if (species == SCENERY_FLORA_SPECIES_FERN)
	{
		double x = (u < 0.62) ? ((u - 0.242) * 3.1) : ((u - 0.778) * 5.2);
		double side = flora_clamp(fabs(x), 0.0, 1.0);
		double side_p = (side > 1e-12) ? pow(side, 1.3) : 0.0;

		lift = sin(FLORA_PI * v) * (
			0.021 * (1.0 - side_p)
			+ 0.012 * side * sin(41.0 * v - 3.0 * side + 0.7 * flora_sign(x)));
	}
	else if (species == SCENERY_FLORA_SPECIES_YELLOW_PLANT)
	{
		double x = 2.0 * (u - 0.5 + 0.17 * (v - 0.5));

		lift = sin(FLORA_PI * v) * (0.012 * exp(-12.0 * x * x) - 0.012 * x * x)
		     + 0.009 * x * sin(v * 8.0 + p[1] * 3.0 / span) * (1.0 - v);
	}
	else if (part_role == SCENERY_FLORA_PART_BROADLEAF_TOP ||
			 part_role == SCENERY_FLORA_PART_BROADLEAF_BOTTOM)
	{
		/* Upper & lower skins share identical Z-only relief so they never intersect */
		double x = (part_role == SCENERY_FLORA_PART_BROADLEAF_TOP)
			? ((v - 0.249) * 4.0)
			: ((0.747 - v) * 4.0);
		double ax = fabs(x);
		double t = u / 0.66;

		lift = sin(FLORA_PI * t) * (
			0.018 * (1.0 - ax)
			+ 0.012 * x * sin(6.0 * t)
			+ 0.004 * ax * sin(27.0 * t - 4.0 * ax));
		out_d[0] = 0.0;
		out_d[1] = 0.0;
		out_d[2] = span * lift;
		return;
	}
	else if (part_role == SCENERY_FLORA_PART_BARK)
	{
		double theta = atan2(p[1], p[0]);

		lift = 0.004 * sin(11.0 * theta + p[2] / span * 2.0) * sin(v * 3.0);
	}
	else
	{
		lift = 0.003 * sin(v * FLORA_PI) * cos(28.0 * (u - 0.937));
	}

	out_d[0] = span * lift * n[0];
	out_d[1] = span * lift * n[1];
	out_d[2] = span * lift * n[2];
}

static void flora_append_shrub_spines(
	struct flora_mesh *m,
	const float *in_pos, long in_vcount,
	int species, double span,
	const long *tri_cards,
	long orig_sub_tcount,
	long max_tris)
{
	static const double sb_right[9][2] = {
		{ 0.809, 1.05 }, { 0.827, 1.10 }, { 0.831, 1.15 },
		{ 0.811, 1.20 }, { 0.798, 1.25 }, { 0.785, 1.30 },
		{ 0.760, 1.35 }, { 0.766, 1.40 }, { 0.764, 1.45 }
	};
	static const double sb_left[7][2] = {
		{ 0.271, 1.95 }, { 0.259, 1.84 }, { 0.230, 1.76 },
		{ 0.227, 1.65 }, { 0.260, 1.55 }, { 0.270, 1.45 },
		{ 0.271, 1.37 }
	};
	long *tri_list = NULL;
	unsigned char *card_done = NULL;
	long t;

	if (!tri_cards || orig_sub_tcount <= 0)
		return;

	tri_list = (long *)malloc((size_t)orig_sub_tcount * sizeof(long));
	card_done = (unsigned char *)calloc((size_t)m->vcount, sizeof(unsigned char));
	if (!tri_list || !card_done)
	{
		flora_safe_free(tri_list);
		flora_safe_free(card_done);
		return;
	}

	for (t = 0; t < orig_sub_tcount; t++)
	{
		long cid = tri_cards[t];
		long tc = 0, t2;
		double avg_n[3];

		if (cid < 0 || cid >= m->vcount || card_done[cid])
			continue;
		card_done[cid] = 1;

		avg_n[0] = avg_n[1] = avg_n[2] = 0.0;
		for (t2 = t; t2 < orig_sub_tcount; t2++)
		{
			if (tri_cards[t2] == cid)
			{
				long ia = (long)m->tris[t2 * 3 + 0];
				long ib = (long)m->tris[t2 * 3 + 1];
				long ic = (long)m->tris[t2 * 3 + 2];

				tri_list[tc++] = t2;
				avg_n[0] += m->nrm[ia * 3 + 0] + m->nrm[ib * 3 + 0] + m->nrm[ic * 3 + 0];
				avg_n[1] += m->nrm[ia * 3 + 1] + m->nrm[ib * 3 + 1] + m->nrm[ic * 3 + 1];
				avg_n[2] += m->nrm[ia * 3 + 2] + m->nrm[ib * 3 + 2] + m->nrm[ic * 3 + 2];
			}
		}
		if (tc <= 0)
			continue;
		flora_unit3(avg_n);

		if (species == SCENERY_FLORA_SPECIES_SNOW_BUSH)
		{
			long f0 = tri_list[0];
			double u_mean = (
				m->uv[(long)m->tris[f0 * 3 + 0] * 2 + 0] +
				m->uv[(long)m->tris[f0 * 3 + 1] * 2 + 0] +
				m->uv[(long)m->tris[f0 * 3 + 2] * 2 + 0]) / 3.0;
			int right = (u_mean > 0.60);
			int n_pts = right ? 9 : 7;
			double samples[9 * 2];
			double line[9 * 3];
			double radii[9];
			double cu = right ? 0.83 : 0.258;
			double cv = right ? 1.136 : 1.81;
			int s;

			for (s = 0; s < n_pts; s++)
			{
				samples[s * 2 + 0] = right ? sb_right[s][0] : sb_left[s][0];
				samples[s * 2 + 1] = right ? sb_right[s][1] : sb_left[s][1];
			}

			if (flora_trace_uv_subset(m->pos, m->uv, m->tris, tri_list, tc,
					samples, n_pts, 0, line))
			{
				double min_seg = DBL_MAX;

				for (s = 0; s < n_pts - 1; s++)
				{
					double dx = line[(s + 1) * 3 + 0] - line[s * 3 + 0];
					double dy = line[(s + 1) * 3 + 1] - line[s * 3 + 1];
					double dz = line[(s + 1) * 3 + 2] - line[s * 3 + 2];
					double d = sqrt(dx * dx + dy * dy + dz * dz);

					if (d < min_seg)
						min_seg = d;
				}
				if (min_seg >= 1e-7)
				{
					long sv = flora_nearest_input_vert(in_pos, in_vcount, line[0], line[1], line[2]);

					for (s = 0; s < n_pts; s++)
					{
						double tf = (double)s / (double)(n_pts - 1);

						radii[s] = (0.005 + (0.0006 - 0.005) * tf) * span;
					}
					flora_append_tube(m, line, n_pts, 5, radii, avg_n,
						cu, 0.0, cv, cv, 0, sv, max_tris);
				}
			}
		}
		else if (species == SCENERY_FLORA_SPECIES_FERN)
		{
			/* Trace curved fern rachis spine and build a 3D tapered stem (shrub_form.py::_frond) */
			double u_min = DBL_MAX, v_min = DBL_MAX, v_max = -DBL_MAX;
			double root_uv[2], tip_uv[2];
			int small;
			double x_axis;
			double samples[17 * 2];
			double line[17 * 3];
			double radii[17];
			int s, pass;

			root_uv[0] = 0.0; root_uv[1] = -DBL_MAX;
			tip_uv[0] = 0.0; tip_uv[1] = DBL_MAX;
			for (t2 = 0; t2 < tc; t2++)
			{
				int c;

				for (c = 0; c < 3; c++)
				{
					long vi = (long)m->tris[tri_list[t2] * 3 + c];
					double vu = m->uv[vi * 2 + 0];
					double vv = m->uv[vi * 2 + 1];

					if (vu < u_min) u_min = vu;
					if (vv < v_min) { v_min = vv; tip_uv[0] = vu; tip_uv[1] = vv; }
					if (vv > v_max) { v_max = vv; root_uv[0] = vu; root_uv[1] = vv; }
				}
			}
			if (v_max - v_min < 0.65)
				continue;
			small = (u_min > 0.6);
			x_axis = small ? 0.781 : 0.243;
			if (fabs(root_uv[0] - x_axis) > 0.05 || fabs(tip_uv[0] - x_axis) > 0.05)
				continue;

			for (s = 0; s < 17; s++)
			{
				double tf = (double)s / 16.0;

				samples[s * 2 + 0] = x_axis;
				samples[s * 2 + 1] = root_uv[1] + (tip_uv[1] - root_uv[1]) * tf;
			}
			samples[0] = root_uv[0]; samples[1] = root_uv[1];
			samples[32] = tip_uv[0]; samples[33] = tip_uv[1];
			for (s = 11; s < 17; s++)
			{
				double tf = (double)(s - 11) / 5.0;

				samples[s * 2 + 0] = x_axis + (tip_uv[0] - x_axis) * tf;
			}

			if (flora_trace_uv_subset(m->pos, m->uv, m->tris, tri_list, tc,
					samples, 17, 1, line))
			{
				double len = 0.0;

				for (pass = 0; pass < 3; pass++)
				{
					double tmp[17 * 3];

					memcpy(tmp, line, sizeof(tmp));
					for (s = 1; s < 16; s++)
					{
						int c;

						for (c = 0; c < 3; c++)
							line[s * 3 + c] = 0.25 * tmp[(s - 1) * 3 + c] + 0.5 * tmp[s * 3 + c] + 0.25 * tmp[(s + 1) * 3 + c];
					}
				}
				/* Tighten crown root at terrain plane (shrub_form.py:110-113) */
				if (line[2] < 0.0 && line[16 * 3 + 2] > 0.0)
				{
					for (s = 0; s < 17; s++)
					{
						double tz = flora_clamp((line[s * 3 + 2] + 0.012) / 0.14, 0.0, 1.0);
						double wt = 0.84 * (1.0 - tz * tz * (3.0 - 2.0 * tz));

						line[s * 3 + 0] += wt * (line[0] - line[s * 3 + 0]);
						line[s * 3 + 1] += wt * (line[1] - line[s * 3 + 1]);
					}
				}
				for (s = 0; s < 16; s++)
				{
					double dx = line[(s + 1) * 3 + 0] - line[s * 3 + 0];
					double dy = line[(s + 1) * 3 + 1] - line[s * 3 + 1];
					double dz = line[(s + 1) * 3 + 2] - line[s * 3 + 2];

					len += sqrt(dx * dx + dy * dy + dz * dz);
				}
				if (len > 1e-6)
				{
					long sv = flora_nearest_input_vert(in_pos, in_vcount, line[0], line[1], line[2]);

					for (s = 0; s < 17; s++)
					{
						double tf = (double)s / 16.0;

						radii[s] = len * (0.0052 + (0.00051 - 0.0052) * tf);
					}
					flora_append_tube(m, line, 17, 5, radii, avg_n,
						x_axis, 0.0, 0.95, 0.95, 0, sv, max_tris);
				}
			}
		}
	}

	flora_safe_free(tri_list);
	flora_safe_free(card_done);
}

static int flora_refine_shrub(
	struct flora_mesh *m,
	const float *in_pos, long in_vcount,
	int species, int part_role,
	long max_tris)
{
	double bmin[3], bmax[3], span;
	int wants_spines = (species == SCENERY_FLORA_SPECIES_FERN || species == SCENERY_FLORA_SPECIES_SNOW_BUSH);
	int levels;
	int level;
	long *init_cards = NULL;
	long *tri_cards = NULL;
	long orig_tcount = m->tcount;
	double *delta = NULL;
	double *smooth_n = NULL;
	long i, v, t;

	if (part_role == SCENERY_FLORA_PART_BROADLEAF_STEM)
	{
		if (flora_try_broadleaf_petioles(m, in_pos, in_vcount, max_tris))
			return 1;
	}

	bmin[0] = bmin[1] = bmin[2] = DBL_MAX;
	bmax[0] = bmax[1] = bmax[2] = -DBL_MAX;
	for (v = 0; v < m->vcount; v++)
	{
		for (i = 0; i < 3; i++)
		{
			double c = m->pos[v * 3 + i];

			if (c < bmin[i]) bmin[i] = c;
			if (c > bmax[i]) bmax[i] = c;
		}
	}
	span = flora_max(bmax[0] - bmin[0], flora_max(bmax[1] - bmin[1], bmax[2] - bmin[2]));
	if (span <= 1e-6)
		return 0;

	/* Adaptive subdivision levels within real-time budget */
	if (species == SCENERY_FLORA_SPECIES_FERN)
		levels = 3;
	else if (species == SCENERY_FLORA_SPECIES_SNOW_BUSH)
		levels = (m->tcount <= 70) ? 2 : 1;
	else if ((part_role == SCENERY_FLORA_PART_BROADLEAF_TOP ||
			  part_role == SCENERY_FLORA_PART_BROADLEAF_BOTTOM) && m->tcount <= 100)
		levels = 2;
	else if (part_role == SCENERY_FLORA_PART_BARK)
		levels = 2;
	else
		levels = 1;

	/* Reserve room for 3D fern/snowbush spine tubes */
	{
		long subdiv_cap = wants_spines ? (max_tris - 1400L) : max_tris;

		if (subdiv_cap < m->tcount * 4L)
			subdiv_cap = max_tris;
		while (levels > 0 && m->tcount * (1L << (2 * levels)) > subdiv_cap)
			levels--;
	}
	if (levels <= 0)
		return 0;

	if (wants_spines)
	{
		long mult = 1L << (2 * levels);

		init_cards = flora_find_cards(m->vcount, m->tris, orig_tcount);
		tri_cards = (long *)malloc((size_t)(orig_tcount * mult) * sizeof(long));
		if (init_cards && tri_cards)
		{
			for (t = 0; t < orig_tcount; t++)
			{
				long cid = init_cards[m->tris[t * 3 + 0]];
				long k;

				for (k = 0; k < mult; k++)
					tri_cards[t * mult + k] = cid;
			}
		}
		flora_safe_free(init_cards);
	}

	/* Tangent-plane midpoint smoothing subdivision (shrub_form.py:477-488) */
	for (level = 0; level < levels; level++)
	{
		struct flora_edge_pair *edges = NULL;
		long ecount = 0;
		long old_v = m->vcount;

		if (!flora_subdivide(m, &edges, &ecount))
		{
			flora_safe_free(tri_cards);
			return 0;
		}

		if (part_role != SCENERY_FLORA_PART_BROADLEAF_STEM)
		{
			for (i = 0; i < ecount; i++)
			{
				long lo = (long)edges[i].lo;
				long hi = (long)edges[i].hi;
				long mv = old_v + i;
				double d0x = m->pos[mv * 3 + 0] - m->pos[lo * 3 + 0];
				double d0y = m->pos[mv * 3 + 1] - m->pos[lo * 3 + 1];
				double d0z = m->pos[mv * 3 + 2] - m->pos[lo * 3 + 2];
				double d1x = m->pos[mv * 3 + 0] - m->pos[hi * 3 + 0];
				double d1y = m->pos[mv * 3 + 1] - m->pos[hi * 3 + 1];
				double d1z = m->pos[mv * 3 + 2] - m->pos[hi * 3 + 2];
				double dot0 = d0x * m->nrm[lo * 3 + 0] + d0y * m->nrm[lo * 3 + 1] + d0z * m->nrm[lo * 3 + 2];
				double dot1 = d1x * m->nrm[hi * 3 + 0] + d1y * m->nrm[hi * 3 + 1] + d1z * m->nrm[hi * 3 + 2];
				double cx = -0.5 * (dot0 * m->nrm[lo * 3 + 0] + dot1 * m->nrm[hi * 3 + 0]);
				double cy = -0.5 * (dot0 * m->nrm[lo * 3 + 1] + dot1 * m->nrm[hi * 3 + 1]);
				double cz = -0.5 * (dot0 * m->nrm[lo * 3 + 2] + dot1 * m->nrm[hi * 3 + 2]);

				m->pos[mv * 3 + 0] += 0.56 * cx;
				m->pos[mv * 3 + 1] += 0.56 * cy;
				m->pos[mv * 3 + 2] += 0.56 * cz;
			}
		}
		flora_safe_free(edges);
	}

	/* Apply species-specific arch/ruffle/vein fold displacement */
	delta = (double *)malloc((size_t)m->vcount * 3UL * sizeof(double));
	if (delta)
	{
		for (v = 0; v < m->vcount; v++)
		{
			flora_shrub_fold_delta(species, part_role,
				&m->pos[v * 3], &m->uv[v * 2], &m->nrm[v * 3],
				span, &delta[v * 3]);
		}
		flora_move_u16(m->pos, m->vcount, delta, m->tris, m->tcount);
		flora_safe_free(delta);
	}

	smooth_n = (double *)malloc((size_t)m->vcount * 3UL * sizeof(double));
	if (smooth_n)
	{
		flora_compute_normals_u16(m->pos, m->vcount, m->tris, m->tcount, smooth_n);
		for (v = 0; v < m->vcount; v++)
		{
			double nn[3];

			nn[0] = 0.28 * m->nrm[v * 3 + 0] + 0.72 * smooth_n[v * 3 + 0];
			nn[1] = 0.28 * m->nrm[v * 3 + 1] + 0.72 * smooth_n[v * 3 + 1];
			nn[2] = 0.28 * m->nrm[v * 3 + 2] + 0.72 * smooth_n[v * 3 + 2];
			flora_unit3(nn);
			m->nrm[v * 3 + 0] = nn[0];
			m->nrm[v * 3 + 1] = nn[1];
			m->nrm[v * 3 + 2] = nn[2];
		}
		flora_safe_free(smooth_n);
	}

	flora_split_flipped_corners(m);

	if (wants_spines && tri_cards)
	{
		flora_append_shrub_spines(m, in_pos, in_vcount, species, span,
			tri_cards, m->tcount, max_tris);
	}
	flora_safe_free(tri_cards);
	return 1;
}

/* ---------- public entry point */

int scenery_flora_refine_part(
	const float *in_pos, const float *in_uv, const float *in_nrm, long in_vcount,
	const unsigned short *in_tris, long in_tcount,
	int species, int part_role,
	float uv_scale_u, float uv_scale_v,
	long max_tris,
	float **out_pos, float **out_nrm, float **out_uv, long *out_vcount,
	unsigned short **out_tris, long *out_tcount,
	long **out_src_vert)
{
	struct flora_mesh m;
	double su, sv, inv_su, inv_sv;
	long v, t;
	int is_tree;
	int ok = 0;
	float *res_pos = NULL;
	float *res_nrm = NULL;
	float *res_uv = NULL;
	unsigned short *res_tris = NULL;
	long *res_src = NULL;

	if (!out_pos || !out_nrm || !out_uv || !out_vcount || !out_tris || !out_tcount)
		return 0;
	*out_pos = NULL;
	*out_nrm = NULL;
	*out_uv = NULL;
	*out_vcount = 0;
	*out_tris = NULL;
	*out_tcount = 0;
	if (out_src_vert)
		*out_src_vert = NULL;

	if (!in_pos || !in_uv || !in_nrm || !in_tris || in_vcount < 3 || in_tcount <= 0)
		return 0;
	if (species < 0 || species > 11 || part_role <= SCENERY_FLORA_PART_NONE)
		return 0;

	if (max_tris <= 0)
		max_tris = FLORA_DEFAULT_MAX_TRIS;

	su = (uv_scale_u != 0.0f && flora_is_finite((double)uv_scale_u)) ? (double)uv_scale_u : 1.0;
	sv = (uv_scale_v != 0.0f && flora_is_finite((double)uv_scale_v)) ? (double)uv_scale_v : 1.0;
	inv_su = 1.0 / su;
	inv_sv = 1.0 / sv;

	flora_mesh_init(&m);
	if (!flora_mesh_reserve_verts(&m, in_vcount) || !flora_mesh_reserve_tris(&m, in_tcount))
	{
		flora_mesh_free(&m);
		return 0;
	}

	for (v = 0; v < in_vcount; v++)
	{
		double px = (double)in_pos[v * 3 + 0];
		double py = (double)in_pos[v * 3 + 1];
		double pz = (double)in_pos[v * 3 + 2];
		double u = (double)in_uv[v * 2 + 0] * su;
		double tv = (double)in_uv[v * 2 + 1] * sv;
		double n[3];

		if (!flora_is_finite(px) || !flora_is_finite(py) || !flora_is_finite(pz) ||
			!flora_is_finite(u) || !flora_is_finite(tv))
		{
			flora_mesh_free(&m);
			return 0;
		}
		n[0] = (double)in_nrm[v * 3 + 0];
		n[1] = (double)in_nrm[v * 3 + 1];
		n[2] = (double)in_nrm[v * 3 + 2];
		if (!flora_is_finite(n[0]) || !flora_is_finite(n[1]) || !flora_is_finite(n[2]))
		{
			n[0] = 0.0; n[1] = 0.0; n[2] = 1.0;
		}
		flora_unit3(n);
		flora_mesh_add_vert(&m, px, py, pz, u, tv, n[0], n[1], n[2], v);
	}

	/* Filter degenerate input triangles */
	for (t = 0; t < in_tcount; t++)
	{
		unsigned short a = in_tris[t * 3 + 0];
		unsigned short b = in_tris[t * 3 + 1];
		unsigned short c = in_tris[t * 3 + 2];
		double ax, ay, az;

		if (a == b || b == c || a == c ||
			(long)a >= in_vcount || (long)b >= in_vcount || (long)c >= in_vcount)
		{
			continue;
		}
		flora_tri_area(m.pos, (long)a, (long)b, (long)c, &ax, &ay, &az);
		if (ax * ax + ay * ay + az * az <= FLORA_DEGEN_AREA_EPS * FLORA_DEGEN_AREA_EPS)
			continue;
		flora_mesh_add_tri(&m, (long)a, (long)b, (long)c);
	}

	if (m.tcount <= 0)
	{
		flora_mesh_free(&m);
		return 0;
	}

	is_tree = (species == SCENERY_FLORA_SPECIES_LEAFY_TREE ||
	           species == SCENERY_FLORA_SPECIES_PINE ||
	           species == SCENERY_FLORA_SPECIES_SNOW_PINE ||
	           species == SCENERY_FLORA_SPECIES_DESERT_TREE ||
	           species == SCENERY_FLORA_SPECIES_STUMP ||
	           species == SCENERY_FLORA_SPECIES_WALL_TREE ||
	           species == SCENERY_FLORA_SPECIES_FALLEN_TRUNK);

	if (is_tree)
	{
		if (part_role == SCENERY_FLORA_PART_BARK ||
			part_role == SCENERY_FLORA_PART_STUMP_BODY ||
			part_role == SCENERY_FLORA_PART_STUMP_RIM)
		{
			ok = flora_refine_tree_bark(&m, in_pos, in_vcount, species, part_role, max_tris);
		}
		else if (part_role == SCENERY_FLORA_PART_LEAF)
		{
			ok = flora_refine_tree_crown(&m, in_pos, in_vcount, species, max_tris);
		}
	}
	else
	{
		ok = flora_refine_shrub(&m, in_pos, in_vcount, species, part_role, max_tris);
	}

	if (!ok || m.vcount < 3 || m.vcount >= 65535L || m.tcount <= 0)
	{
		flora_mesh_free(&m);
		return 0;
	}

	res_pos = (float *)malloc((size_t)m.vcount * 3UL * sizeof(float));
	res_nrm = (float *)malloc((size_t)m.vcount * 3UL * sizeof(float));
	res_uv = (float *)malloc((size_t)m.vcount * 2UL * sizeof(float));
	res_tris = (unsigned short *)malloc((size_t)m.tcount * 3UL * sizeof(unsigned short));
	if (out_src_vert)
		res_src = (long *)malloc((size_t)m.vcount * sizeof(long));

	if (!res_pos || !res_nrm || !res_uv || !res_tris || (out_src_vert && !res_src))
	{
		flora_safe_free(res_pos);
		flora_safe_free(res_nrm);
		flora_safe_free(res_uv);
		flora_safe_free(res_tris);
		flora_safe_free(res_src);
		flora_mesh_free(&m);
		return 0;
	}

	for (v = 0; v < m.vcount; v++)
	{
		double n[3];

		res_pos[v * 3 + 0] = (float)m.pos[v * 3 + 0];
		res_pos[v * 3 + 1] = (float)m.pos[v * 3 + 1];
		res_pos[v * 3 + 2] = (float)m.pos[v * 3 + 2];

		n[0] = m.nrm[v * 3 + 0];
		n[1] = m.nrm[v * 3 + 1];
		n[2] = m.nrm[v * 3 + 2];
		flora_unit3(n);
		res_nrm[v * 3 + 0] = (float)n[0];
		res_nrm[v * 3 + 1] = (float)n[1];
		res_nrm[v * 3 + 2] = (float)n[2];

		/* Convert scaled UVs back to raw model vertex UV space */
		res_uv[v * 2 + 0] = (float)(m.uv[v * 2 + 0] * inv_su);
		res_uv[v * 2 + 1] = (float)(m.uv[v * 2 + 1] * inv_sv);

		if (res_src)
			res_src[v] = m.src_vert[v];
	}
	memcpy(res_tris, m.tris, (size_t)m.tcount * 3UL * sizeof(unsigned short));

	*out_pos = res_pos;
	*out_nrm = res_nrm;
	*out_uv = res_uv;
	*out_vcount = m.vcount;
	*out_tris = res_tris;
	*out_tcount = m.tcount;
	if (out_src_vert)
		*out_src_vert = res_src;

	flora_mesh_free(&m);
	return 1;
}
