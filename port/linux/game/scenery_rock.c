/*
SCENERY_ROCK.C

Exact double-precision C89 port of tools/rock_study/mesh.py::refine() for
runtime map-load boulder subdivision and geological relief, plus scenario
biome detection for stock and Custom Edition maps.
*/

#ifndef SCENERY_ROCK_STANDALONE
#include "cseries.h"
#include "cache/cache_files.h"
#include "scenario/scenario_definitions.h"
#include "tag_files/tag_groups.h"
#endif

#include "scenery_rock.h"

#include <float.h>
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* ---------- constants */

/* Corner relaxation, bedding, joint depth and chipping, respectively. */
static const double g_rock_shapes[5][4] =
{
	{ 1.00, 1.00, 1.00, 1.00 }, /* beach */
	{ 0.76, 1.65, 1.10, 0.86 }, /* desert */
	{ 1.18, 0.75, 0.84, 0.78 }, /* forest */
	{ 0.95, 0.82, 1.18, 0.68 }, /* snow */
	{ 0.52, 0.66, 1.54, 1.65 }  /* volcanic */
};

static const char *const g_rock_profile_names[5] =
{
	"beach",
	"desert",
	"forest",
	"snow",
	"volcanic"
};

#define ROCK_WELD_EPS 1e-6
#define ROCK_WELD_CELL 2.5e-6
#define ROCK_DEGEN_AREA_EPS 1e-13
#define ROCK_MAX_VERTS 60000L

/* ---------- structures */

struct rock_vert_edge_entry
{
	unsigned short u_lo;
	unsigned short u_hi;
	long mid_vert;
};

struct rock_edge_pair
{
	unsigned short lo;
	unsigned short hi;
};

struct rock_weld_edge_entry
{
	long w_lo;
	long w_hi;
	long count;
};

struct rock_geometry
{
	double *points;       /* wcount * 3 */
	long wcount;
	long *chart;          /* vcount */
	long *triangles;      /* tcount * 3 */
	long *edges;          /* ecount * 2 */
	long ecount;
	unsigned char *locked; /* wcount */
};

/* ---------- small helpers */

static void rock_safe_free(void *ptr)
{
	if (ptr)
		free(ptr);
}

static int rock_is_finite(double v)
{
	return (v == v && v >= -DBL_MAX && v <= DBL_MAX);
}

/* Overflow-safe hyperbolic tangent using musl-deterministic exp(). */
static double rock_tanh(double x)
{
	double e;

	if (x > 20.0)
		return 1.0;
	if (x < -20.0)
		return -1.0;
	if (x >= 0.0)
	{
		e = exp(-2.0 * x);
		return (1.0 - e) / (1.0 + e);
	}
	e = exp(2.0 * x);
	return (e - 1.0) / (e + 1.0);
}

static void rock_cross(
	double ax, double ay, double az,
	double bx, double by, double bz,
	double *ox, double *oy, double *oz)
{
	*ox = ay * bz - az * by;
	*oy = az * bx - ax * bz;
	*oz = ax * by - ay * bx;
}

static void rock_tri_area(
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

	rock_cross(ca_x, ca_y, ca_z, ba_x, ba_y, ba_z, ax, ay, az);
}

static unsigned long rock_hash_u16_pair(unsigned short lo, unsigned short hi)
{
	unsigned long h = ((unsigned long)lo * 73856093UL) ^ ((unsigned long)hi * 19349663UL);

	h ^= h >> 16;
	h *= 2246822519UL;
	h ^= h >> 13;
	return h;
}

static unsigned long rock_hash_long_pair(long lo, long hi)
{
	unsigned long h = ((unsigned long)lo * 73856093UL) ^ ((unsigned long)hi * 19349663UL);

	h ^= h >> 16;
	h *= 2246822519UL;
	h ^= h >> 13;
	return h;
}

static unsigned long rock_hash_cell(long ix, long iy, long iz)
{
	unsigned long h = 2166136261UL;

	h = (h ^ (unsigned long)ix) * 16777619UL;
	h = (h ^ (unsigned long)iy) * 16777619UL;
	h = (h ^ (unsigned long)iz) * 16777619UL;
	return h;
}

static int rock_edge_pair_cmp(const void *pa, const void *pb)
{
	const struct rock_edge_pair *a = (const struct rock_edge_pair *)pa;
	const struct rock_edge_pair *b = (const struct rock_edge_pair *)pb;

	if (a->lo != b->lo)
		return (a->lo < b->lo) ? -1 : 1;
	if (a->hi != b->hi)
		return (a->hi < b->hi) ? -1 : 1;
	return 0;
}

/* ---------- 1 -> 4 triangle subdivision in vertex-index space */

static int rock_subdivide(
	const double *in_p, const double *in_uv, long in_vcount,
	const unsigned short *in_f, long in_tcount,
	double **out_p, double **out_uv, long *out_vcount,
	unsigned short **out_f, long *out_tcount)
{
	unsigned long table_size = 64;
	unsigned long mask;
	struct rock_vert_edge_entry *table = NULL;
	struct rock_edge_pair *edges = NULL;
	double *new_p = NULL;
	double *new_uv = NULL;
	unsigned short *new_f = NULL;
	long edge_cap = in_tcount * 3L;
	long ecount = 0;
	long new_vcount, new_tcount;
	long i, t;

	while (table_size < (unsigned long)in_tcount * 8UL)
		table_size <<= 1;
	mask = table_size - 1UL;

	table = (struct rock_vert_edge_entry *)malloc((size_t)table_size * sizeof(*table));
	edges = (struct rock_edge_pair *)malloc((size_t)edge_cap * sizeof(*edges));
	if (!table || !edges)
	{
		rock_safe_free(table);
		rock_safe_free(edges);
		return 0;
	}

	for (i = 0; i < (long)table_size; i++)
		table[i].mid_vert = -1L;

	/* Discover all unique undirected edges */
	for (t = 0; t < in_tcount; t++)
	{
		unsigned short tri[3];
		int k;

		tri[0] = in_f[t * 3 + 0];
		tri[1] = in_f[t * 3 + 1];
		tri[2] = in_f[t * 3 + 2];

		for (k = 0; k < 3; k++)
		{
			unsigned short u = tri[k];
			unsigned short v = tri[(k + 1) % 3];
			unsigned short lo = (u < v) ? u : v;
			unsigned short hi = (u < v) ? v : u;
			unsigned long slot = rock_hash_u16_pair(lo, hi) & mask;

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
	if (new_vcount > 65534L)
	{
		rock_safe_free(table);
		rock_safe_free(edges);
		return 0;
	}

	/* Sort unique edges lexicographically so midpoint indices match np.unique() order */
	if (ecount > 1)
		qsort(edges, (size_t)ecount, sizeof(*edges), rock_edge_pair_cmp);

	for (i = 0; i < ecount; i++)
	{
		unsigned short lo = edges[i].lo;
		unsigned short hi = edges[i].hi;
		unsigned long slot = rock_hash_u16_pair(lo, hi) & mask;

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

	new_p = (double *)malloc((size_t)new_vcount * 3UL * sizeof(double));
	new_uv = (double *)malloc((size_t)new_vcount * 2UL * sizeof(double));
	new_f = (unsigned short *)malloc((size_t)new_tcount * 3UL * sizeof(unsigned short));
	if (!new_p || !new_uv || !new_f)
	{
		rock_safe_free(table);
		rock_safe_free(edges);
		rock_safe_free(new_p);
		rock_safe_free(new_uv);
		rock_safe_free(new_f);
		return 0;
	}

	memcpy(new_p, in_p, (size_t)in_vcount * 3UL * sizeof(double));
	memcpy(new_uv, in_uv, (size_t)in_vcount * 2UL * sizeof(double));

	for (i = 0; i < ecount; i++)
	{
		long lo = (long)edges[i].lo;
		long hi = (long)edges[i].hi;
		long mv = in_vcount + i;

		new_p[mv * 3 + 0] = 0.5 * (in_p[lo * 3 + 0] + in_p[hi * 3 + 0]);
		new_p[mv * 3 + 1] = 0.5 * (in_p[lo * 3 + 1] + in_p[hi * 3 + 1]);
		new_p[mv * 3 + 2] = 0.5 * (in_p[lo * 3 + 2] + in_p[hi * 3 + 2]);
		new_uv[mv * 2 + 0] = 0.5 * (in_uv[lo * 2 + 0] + in_uv[hi * 2 + 0]);
		new_uv[mv * 2 + 1] = 0.5 * (in_uv[lo * 2 + 1] + in_uv[hi * 2 + 1]);
	}

	for (t = 0; t < in_tcount; t++)
	{
		unsigned short a = in_f[t * 3 + 0];
		unsigned short b = in_f[t * 3 + 1];
		unsigned short c = in_f[t * 3 + 2];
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
			unsigned long slot = rock_hash_u16_pair(lo, hi) & mask;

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

		/* (a, d, f), (d, b, e), (e, c, f), (d, e, f) */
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

	rock_safe_free(table);
	rock_safe_free(edges);

	*out_p = new_p;
	*out_uv = new_uv;
	*out_vcount = new_vcount;
	*out_f = new_f;
	*out_tcount = new_tcount;
	return 1;
}

/* ---------- Spatial weld & welded manifold topology (_geometry) */

static void rock_free_geometry(struct rock_geometry *g)
{
	if (!g)
		return;
	rock_safe_free(g->points);
	rock_safe_free(g->chart);
	rock_safe_free(g->triangles);
	rock_safe_free(g->edges);
	rock_safe_free(g->locked);
	memset(g, 0, sizeof(*g));
}

static int rock_build_geometry(
	const double *p, long vcount,
	const unsigned short *f, long tcount,
	struct rock_geometry *g)
{
	unsigned long grid_size = 64;
	unsigned long grid_mask;
	long *head = NULL;
	long *next = NULL;
	double *points = NULL;
	long *chart = NULL;
	long *triangles = NULL;
	unsigned long edge_table_size = 64;
	unsigned long edge_mask;
	struct rock_weld_edge_entry *edge_table = NULL;
	long *edges = NULL;
	unsigned char *locked = NULL;
	double inv_cell = 1.0 / ROCK_WELD_CELL;
	double tol2 = ROCK_WELD_EPS * ROCK_WELD_EPS;
	long wcount = 0;
	long ecount = 0;
	long i, v, t;
	unsigned long slot;

	memset(g, 0, sizeof(*g));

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
	edge_table = (struct rock_weld_edge_entry *)calloc((size_t)edge_table_size, sizeof(*edge_table));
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
					unsigned long cslot = rock_hash_cell(ix + dx, iy + dy, iz + dz) & grid_mask;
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
			unsigned long cslot = rock_hash_cell(ix, iy, iz) & grid_mask;
			long w = wcount++;

			points[w * 3 + 0] = px;
			points[w * 3 + 1] = py;
			points[w * 3 + 2] = pz;
			next[w] = head[cslot];
			head[cslot] = w;
			chart[v] = w;
		}
	}

	rock_safe_free(head);
	rock_safe_free(next);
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
			unsigned long eslot = rock_hash_long_pair(lo, hi) & edge_mask;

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

	rock_safe_free(edge_table);

	g->points = points;
	g->wcount = wcount;
	g->chart = chart;
	g->triangles = triangles;
	g->edges = edges;
	g->ecount = ecount;
	g->locked = locked;
	return 1;

fail:
	rock_safe_free(head);
	rock_safe_free(next);
	rock_safe_free(points);
	rock_safe_free(chart);
	rock_safe_free(triangles);
	rock_safe_free(edge_table);
	rock_safe_free(edges);
	rock_safe_free(locked);
	return 0;
}

/* ---------- Signed-area-preserving displacement (_move) */

static int rock_move(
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

	areas = (double *)malloc((size_t)tcount * 3UL * sizeof(double));
	minimum = (double *)malloc((size_t)tcount * sizeof(double));
	moved = (double *)malloc((size_t)wcount * 3UL * sizeof(double));
	bad_vert = (unsigned char *)malloc((size_t)wcount * sizeof(unsigned char));
	if (!areas || !minimum || !moved || !bad_vert)
	{
		rock_safe_free(areas);
		rock_safe_free(minimum);
		rock_safe_free(moved);
		rock_safe_free(bad_vert);
		return 0;
	}

	for (w = 0; w < wcount; w++)
	{
		if (locked[w])
		{
			delta[w * 3 + 0] = 0.0;
			delta[w * 3 + 1] = 0.0;
			delta[w * 3 + 2] = 0.0;
		}
	}

	for (t = 0; t < tcount; t++)
	{
		double ax, ay, az;

		rock_tri_area(points,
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

		if (wcount > 0)
			memset(bad_vert, 0, (size_t)wcount);
		for (t = 0; t < tcount; t++)
		{
			long i0 = triangles[t * 3 + 0];
			long i1 = triangles[t * 3 + 1];
			long i2 = triangles[t * 3 + 2];
			double nx, ny, nz, dot_a;

			rock_tri_area(moved, i0, i1, i2, &nx, &ny, &nz);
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

	rock_safe_free(areas);
	rock_safe_free(minimum);
	rock_safe_free(moved);
	rock_safe_free(bad_vert);
	return 1;
}

/* ---------- Area-weighted smooth vertex normals (_normals) */

static void rock_normals(
	const double *points, long wcount,
	const long *triangles, long tcount,
	double winding_sign,
	double *out_nrm)
{
	long t, w;

	memset(out_nrm, 0, (size_t)wcount * 3UL * sizeof(double));

	for (t = 0; t < tcount; t++)
	{
		long i0 = triangles[t * 3 + 0];
		long i1 = triangles[t * 3 + 1];
		long i2 = triangles[t * 3 + 2];
		double ax, ay, az;

		rock_tri_area(points, i0, i1, i2, &ax, &ay, &az);
		ax *= winding_sign;
		ay *= winding_sign;
		az *= winding_sign;

		out_nrm[i0 * 3 + 0] += ax;
		out_nrm[i0 * 3 + 1] += ay;
		out_nrm[i0 * 3 + 2] += az;
		out_nrm[i1 * 3 + 0] += ax;
		out_nrm[i1 * 3 + 1] += ay;
		out_nrm[i1 * 3 + 2] += az;
		out_nrm[i2 * 3 + 0] += ax;
		out_nrm[i2 * 3 + 1] += ay;
		out_nrm[i2 * 3 + 2] += az;
	}

	for (w = 0; w < wcount; w++)
	{
		double nx = out_nrm[w * 3 + 0];
		double ny = out_nrm[w * 3 + 1];
		double nz = out_nrm[w * 3 + 2];
		double len = sqrt(nx * nx + ny * ny + nz * nz);

		if (len == 0.0)
		{
			out_nrm[w * 3 + 0] = 0.0;
			out_nrm[w * 3 + 1] = 0.0;
			out_nrm[w * 3 + 2] = 1.0;
		}
		else
		{
			out_nrm[w * 3 + 0] = nx / len;
			out_nrm[w * 3 + 1] = ny / len;
			out_nrm[w * 3 + 2] = nz / len;
		}
	}
}

/* ---------- Procedural geological relief (_relief) */

static double rock_relief_eval(double px, double py, double pz, int profile)
{
	double bedding = g_rock_shapes[profile][1];
	double depth = g_rock_shapes[profile][2];
	double chipping = g_rock_shapes[profile][3];
	/* p @ [[0.81, -0.33, 0.42], [0.50, 0.84, -0.29], [-0.18, 0.44, 0.87]] */
	double a =  0.81 * px + 0.50 * py - 0.18 * pz;
	double b = -0.33 * px + 0.84 * py + 0.44 * pz;
	double c =  0.42 * px - 0.29 * py + 0.87 * pz;
	double warp = sin(6.0 * a + 1.8 * b) + sin(4.7 * b - 3.1 * c) + sin(7.1 * c + 2.8 * a);
	double ridge = fabs(sin(9.0 * a + 5.0 * b + 1.8 * c + 0.27 * warp));
	double seam = fabs(sin(3.8 * a - 4.0 * c + 1.3 * b + 0.27 * warp + 0.24 * sin(16.0 * b)));
	double fault = 2.9 * a + 1.13 * b - 3.6 * c + 0.13 * warp + 0.14 * sin(10.0 * b - 2.0 * c);
	double bed = 4.27 * c + 0.96 * a + 0.39 * b + 0.09 * warp;
	double chip = sin(17.0 * b + 6.0 * a - 13.0 * c) * cos(12.0 * c - 7.0 * b);
	double cut1 = 1.0 - seam / 0.22;
	double cut2 = 1.0 - fabs(cos(fault)) / 0.19;
	double cuts;
	double ridge_clamped = (ridge < 0.57) ? ridge : 0.57;

	if (chip < 0.0)
		chip = 0.0;
	if (cut1 < 0.0)
		cut1 = 0.0;
	if (cut2 < 0.0)
		cut2 = 0.0;
	cuts = 0.018 * cut1 + 0.012 * cut2;

	return 0.009 * warp
		+ 0.011 * ridge_clamped
		- depth * cuts
		+ 0.006 * bedding * rock_tanh(6.0 * sin(bed * 4.6))
		- 0.009 * chipping * chip;
}

/* ---------- Public pure-math mesh refiner */

int scenery_rock_refine_mesh(
	const float *in_pos, const float *in_uv, const float *in_nrm, long in_vcount,
	const unsigned short *in_tris, long in_tcount,
	int profile, int max_levels, long max_tris,
	float **out_pos, float **out_nrm, float **out_uv, long *out_vcount,
	unsigned short **out_tris, long *out_tcount)
{
	double *p = NULL;
	double *uv = NULL;
	unsigned short *f = NULL;
	double *normals = NULL;
	double *delta = NULL;
	float *res_pos = NULL;
	float *res_nrm = NULL;
	float *res_uv = NULL;
	unsigned short *res_tris = NULL;
	struct rock_geometry geom;
	double min_b[3], max_b[3], ext[3], origin[3];
	double max_ext, scale;
	double winding_accum = 0.0;
	double winding_sign = 1.0;
	long vcount = in_vcount;
	long tcount = 0;
	int levels, level;
	long i, t, v, w;

	memset(&geom, 0, sizeof(geom));

	if (out_pos) *out_pos = NULL;
	if (out_nrm) *out_nrm = NULL;
	if (out_uv) *out_uv = NULL;
	if (out_vcount) *out_vcount = 0;
	if (out_tris) *out_tris = NULL;
	if (out_tcount) *out_tcount = 0;

	if (!in_pos || !in_uv || !in_tris || !out_pos || !out_nrm || !out_uv ||
		!out_vcount || !out_tris || !out_tcount)
	{
		return 0;
	}
	if (in_vcount < 3 || in_vcount > 65534L || in_tcount <= 0)
		return 0;
	if (profile < 0 || profile > 4 || max_levels < 0 || max_levels > 5 || max_tris <= 0)
		return 0;

	p = (double *)malloc((size_t)in_vcount * 3UL * sizeof(double));
	uv = (double *)malloc((size_t)in_vcount * 2UL * sizeof(double));
	f = (unsigned short *)malloc((size_t)in_tcount * 3UL * sizeof(unsigned short));
	if (!p || !uv || !f)
		goto fail;

	for (i = 0; i < in_vcount; i++)
	{
		double px = (double)in_pos[i * 3 + 0];
		double py = (double)in_pos[i * 3 + 1];
		double pz = (double)in_pos[i * 3 + 2];
		double u0 = (double)in_uv[i * 2 + 0];
		double u1 = (double)in_uv[i * 2 + 1];

		if (!rock_is_finite(px) || !rock_is_finite(py) || !rock_is_finite(pz) ||
			!rock_is_finite(u0) || !rock_is_finite(u1))
		{
			goto fail;
		}

		p[i * 3 + 0] = px;
		p[i * 3 + 1] = py;
		p[i * 3 + 2] = pz;
		uv[i * 2 + 0] = u0;
		uv[i * 2 + 1] = u1;

		if (i == 0)
		{
			min_b[0] = max_b[0] = px;
			min_b[1] = max_b[1] = py;
			min_b[2] = max_b[2] = pz;
		}
		else
		{
			if (px < min_b[0]) min_b[0] = px;
			if (px > max_b[0]) max_b[0] = px;
			if (py < min_b[1]) min_b[1] = py;
			if (py > max_b[1]) max_b[1] = py;
			if (pz < min_b[2]) min_b[2] = pz;
			if (pz > max_b[2]) max_b[2] = pz;
		}
	}

	ext[0] = max_b[0] - min_b[0];
	ext[1] = max_b[1] - min_b[1];
	ext[2] = max_b[2] - min_b[2];
	origin[0] = min_b[0] + 0.5 * ext[0];
	origin[1] = min_b[1] + 0.5 * ext[1];
	origin[2] = min_b[2] + 0.5 * ext[2];
	max_ext = ext[0];
	if (ext[1] > max_ext) max_ext = ext[1];
	if (ext[2] > max_ext) max_ext = ext[2];
	scale = max_ext / 1.5;
	if (!rock_is_finite(scale) || scale <= 0.0)
		goto fail;

	for (i = 0; i < in_vcount; i++)
	{
		p[i * 3 + 0] = (p[i * 3 + 0] - origin[0]) / scale;
		p[i * 3 + 1] = (p[i * 3 + 1] - origin[1]) / scale;
		p[i * 3 + 2] = (p[i * 3 + 2] - origin[2]) / scale;
	}

	/* Drop degenerate triangles and verify outward winding against in_nrm */
	for (t = 0; t < in_tcount; t++)
	{
		unsigned short ia = in_tris[t * 3 + 0];
		unsigned short ib = in_tris[t * 3 + 1];
		unsigned short ic = in_tris[t * 3 + 2];
		double ax, ay, az, area_len;

		if ((long)ia >= in_vcount || (long)ib >= in_vcount || (long)ic >= in_vcount)
			goto fail;

		rock_tri_area(p, (long)ia, (long)ib, (long)ic, &ax, &ay, &az);
		area_len = sqrt(ax * ax + ay * ay + az * az);
		if (area_len <= ROCK_DEGEN_AREA_EPS)
			continue;

		if (in_nrm)
		{
			double snx = (double)in_nrm[ia * 3 + 0] + (double)in_nrm[ib * 3 + 0] + (double)in_nrm[ic * 3 + 0];
			double sny = (double)in_nrm[ia * 3 + 1] + (double)in_nrm[ib * 3 + 1] + (double)in_nrm[ic * 3 + 1];
			double snz = (double)in_nrm[ia * 3 + 2] + (double)in_nrm[ib * 3 + 2] + (double)in_nrm[ic * 3 + 2];

			winding_accum += ax * snx + ay * sny + az * snz;
		}

		f[tcount * 3 + 0] = ia;
		f[tcount * 3 + 1] = ib;
		f[tcount * 3 + 2] = ic;
		tcount++;
	}

	if (tcount <= 0)
		goto fail;
	if (in_nrm && winding_accum < 0.0)
		winding_sign = -1.0;

	/* Adaptive subdivision level enforcing triangle and 16-bit vertex budgets */
	levels = max_levels;
	while (levels > 0)
	{
		long mult = 1L << (2 * levels);
		long edge_mult = (1L << levels) - 1L;

		if (tcount <= max_tris / mult)
		{
			long est_tris = tcount * mult;
			long est_verts = vcount + (tcount * (mult - 1L)) / 2L + (tcount * 3L * edge_mult) / 2L;

			if (est_tris <= max_tris && est_verts < ROCK_MAX_VERTS)
				break;
		}
		levels--;
	}

	/* Per-level 1->4 split + manifold-boundary-locked neighbor relaxation */
	for (level = 0; level < levels; level++)
	{
		double *next_p = NULL;
		double *next_uv = NULL;
		unsigned short *next_f = NULL;
		long next_vcount = 0, next_tcount = 0;
		double *neighbors = NULL;
		long *degree = NULL;
		double weight;
		long e;

		if (!rock_subdivide(p, uv, vcount, f, tcount,
				&next_p, &next_uv, &next_vcount, &next_f, &next_tcount))
		{
			goto fail;
		}
		rock_safe_free(p);
		rock_safe_free(uv);
		rock_safe_free(f);
		p = next_p;
		uv = next_uv;
		f = next_f;
		vcount = next_vcount;
		tcount = next_tcount;

		rock_free_geometry(&geom);
		if (!rock_build_geometry(p, vcount, f, tcount, &geom))
			goto fail;

		neighbors = (double *)calloc((size_t)geom.wcount * 3UL, sizeof(double));
		degree = (long *)calloc((size_t)geom.wcount, sizeof(long));
		delta = (double *)malloc((size_t)geom.wcount * 3UL * sizeof(double));
		if (!neighbors || !degree || !delta)
		{
			rock_safe_free(neighbors);
			rock_safe_free(degree);
			rock_safe_free(delta);
			delta = NULL;
			goto fail;
		}

		for (e = 0; e < geom.ecount; e++)
		{
			long wa = geom.edges[e * 2 + 0];
			long wb = geom.edges[e * 2 + 1];

			neighbors[wa * 3 + 0] += geom.points[wb * 3 + 0];
			neighbors[wa * 3 + 1] += geom.points[wb * 3 + 1];
			neighbors[wa * 3 + 2] += geom.points[wb * 3 + 2];
			degree[wa]++;

			neighbors[wb * 3 + 0] += geom.points[wa * 3 + 0];
			neighbors[wb * 3 + 1] += geom.points[wa * 3 + 1];
			neighbors[wb * 3 + 2] += geom.points[wa * 3 + 2];
			degree[wb]++;
		}

		weight = g_rock_shapes[profile][0] * 0.275 * pow(0.86, (double)level);
		for (w = 0; w < geom.wcount; w++)
		{
			if (degree[w] == 0)
			{
				geom.locked[w] = 1;
				delta[w * 3 + 0] = 0.0;
				delta[w * 3 + 1] = 0.0;
				delta[w * 3 + 2] = 0.0;
			}
			else
			{
				double inv_d = 1.0 / (double)degree[w];

				delta[w * 3 + 0] = weight * (neighbors[w * 3 + 0] * inv_d - geom.points[w * 3 + 0]);
				delta[w * 3 + 1] = weight * (neighbors[w * 3 + 1] * inv_d - geom.points[w * 3 + 1]);
				delta[w * 3 + 2] = weight * (neighbors[w * 3 + 2] * inv_d - geom.points[w * 3 + 2]);
			}
		}

		rock_safe_free(neighbors);
		rock_safe_free(degree);

		if (!rock_move(geom.points, geom.wcount, delta, geom.triangles, tcount, geom.locked))
		{
			rock_safe_free(delta);
			delta = NULL;
			goto fail;
		}
		rock_safe_free(delta);
		delta = NULL;

		for (v = 0; v < vcount; v++)
		{
			w = geom.chart[v];
			p[v * 3 + 0] = geom.points[w * 3 + 0];
			p[v * 3 + 1] = geom.points[w * 3 + 1];
			p[v * 3 + 2] = geom.points[w * 3 + 2];
		}
	}

	/* Rebuild final welded geometry for relief and final normals */
	rock_free_geometry(&geom);
	if (!rock_build_geometry(p, vcount, f, tcount, &geom))
		goto fail;

	normals = (double *)malloc((size_t)geom.wcount * 3UL * sizeof(double));
	if (!normals)
		goto fail;

	if (levels > 0)
	{
		rock_normals(geom.points, geom.wcount, geom.triangles, tcount, winding_sign, normals);

		delta = (double *)malloc((size_t)geom.wcount * 3UL * sizeof(double));
		if (!delta)
			goto fail;

		for (w = 0; w < geom.wcount; w++)
		{
			double z_w = (normals[w * 3 + 2] + 1.0) * 1.5;
			double height;

			if (z_w < 0.0)
				z_w = 0.0;
			else if (z_w > 1.0)
				z_w = 1.0;

			height = rock_relief_eval(
				geom.points[w * 3 + 0],
				geom.points[w * 3 + 1],
				geom.points[w * 3 + 2],
				profile) * z_w;

			delta[w * 3 + 0] = normals[w * 3 + 0] * height;
			delta[w * 3 + 1] = normals[w * 3 + 1] * height;
			delta[w * 3 + 2] = normals[w * 3 + 2] * height;
		}

		if (!rock_move(geom.points, geom.wcount, delta, geom.triangles, tcount, geom.locked))
		{
			rock_safe_free(delta);
			delta = NULL;
			goto fail;
		}
		rock_safe_free(delta);
		delta = NULL;
	}

	/* Final smooth normals on displaced welded geometry */
	rock_normals(geom.points, geom.wcount, geom.triangles, tcount, winding_sign, normals);

	res_pos = (float *)malloc((size_t)vcount * 3UL * sizeof(float));
	res_nrm = (float *)malloc((size_t)vcount * 3UL * sizeof(float));
	res_uv = (float *)malloc((size_t)vcount * 2UL * sizeof(float));
	res_tris = (unsigned short *)malloc((size_t)tcount * 3UL * sizeof(unsigned short));
	if (!res_pos || !res_nrm || !res_uv || !res_tris)
		goto fail;

	for (v = 0; v < vcount; v++)
	{
		w = geom.chart[v];
		res_pos[v * 3 + 0] = (float)(geom.points[w * 3 + 0] * scale + origin[0]);
		res_pos[v * 3 + 1] = (float)(geom.points[w * 3 + 1] * scale + origin[1]);
		res_pos[v * 3 + 2] = (float)(geom.points[w * 3 + 2] * scale + origin[2]);

		res_nrm[v * 3 + 0] = (float)normals[w * 3 + 0];
		res_nrm[v * 3 + 1] = (float)normals[w * 3 + 1];
		res_nrm[v * 3 + 2] = (float)normals[w * 3 + 2];

		res_uv[v * 2 + 0] = (float)uv[v * 2 + 0];
		res_uv[v * 2 + 1] = (float)uv[v * 2 + 1];
	}

	memcpy(res_tris, f, (size_t)tcount * 3UL * sizeof(unsigned short));

	rock_safe_free(normals);
	rock_free_geometry(&geom);
	rock_safe_free(p);
	rock_safe_free(uv);
	rock_safe_free(f);

	*out_pos = res_pos;
	*out_nrm = res_nrm;
	*out_uv = res_uv;
	*out_vcount = vcount;
	*out_tris = res_tris;
	*out_tcount = tcount;
	return 1;

fail:
	rock_safe_free(res_pos);
	rock_safe_free(res_nrm);
	rock_safe_free(res_uv);
	rock_safe_free(res_tris);
	rock_safe_free(delta);
	rock_safe_free(normals);
	rock_free_geometry(&geom);
	rock_safe_free(p);
	rock_safe_free(uv);
	rock_safe_free(f);
	return 0;
}

const char *scenery_rock_profile_name(int profile)
{
	if (profile < 0 || profile > 4)
		return "unknown";
	return g_rock_profile_names[profile];
}

/* ---------- Scenario biome detection (game-side) */

#ifndef SCENERY_ROCK_STANDALONE

static void rock_fold_path(const char *src, char *dst, size_t dst_size)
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

static int rock_match_stock_map_name(const char *leaf)
{
	if (!leaf || !leaf[0])
		return -1;
	if (strcmp(leaf, "b30") == 0)
		return SCENERY_ROCK_PROFILE_BEACH;
	if (strcmp(leaf, "a50") == 0 ||
		strcmp(leaf, "bloodgulch") == 0 ||
		strcmp(leaf, "ratrace") == 0)
	{
		return SCENERY_ROCK_PROFILE_DESERT;
	}
	if (strcmp(leaf, "a30") == 0 ||
		strcmp(leaf, "c10") == 0 ||
		strcmp(leaf, "beavercreek") == 0)
	{
		return SCENERY_ROCK_PROFILE_FOREST;
	}
	if (strcmp(leaf, "b40") == 0 ||
		strcmp(leaf, "c40") == 0 ||
		strcmp(leaf, "sidewinder") == 0)
	{
		return SCENERY_ROCK_PROFILE_SNOW;
	}
	if (strcmp(leaf, "d20") == 0)
		return SCENERY_ROCK_PROFILE_VOLCANIC;
	return -1;
}

int scenery_rock_detect_profile(const char *model_name)
{
	long i;
	char folded[256];

	/* 1. Scan loaded tag instances for the scenario tag ('scnr') */
	if (global_tag_instances && global_tag_count > 0)
	{
		for (i = 0; i < global_tag_count; i++)
		{
			const struct cache_file_tag_instance *inst = &global_tag_instances[i];

			if (inst->group_tag == SCENARIO_TAG && inst->name && inst->name[0])
			{
				const char *slash;
				const char *leaf;
				int match;

				rock_fold_path(inst->name, folded, sizeof(folded));
				slash = strrchr(folded, '/');
				leaf = slash ? (slash + 1) : folded;
				match = rock_match_stock_map_name(leaf);
				if (match >= 0)
					return match;
				break;
			}
		}
	}

	/* 2. Fallback to model_name keywords for Custom Edition / unmapped scenarios */
	if (model_name && model_name[0])
	{
		rock_fold_path(model_name, folded, sizeof(folded));
		if (strstr(folded, "snow") != NULL ||
			strstr(folded, "ice") != NULL ||
			strstr(folded, "glacier") != NULL ||
			strstr(folded, "frost") != NULL ||
			strstr(folded, "winter") != NULL ||
			strstr(folded, "b40") != NULL ||
			strstr(folded, "c40") != NULL)
		{
			return SCENERY_ROCK_PROFILE_SNOW;
		}
		if (strstr(folded, "beach") != NULL ||
			strstr(folded, "island") != NULL ||
			strstr(folded, "coast") != NULL ||
			strstr(folded, "sand") != NULL ||
			strstr(folded, "b30") != NULL)
		{
			return SCENERY_ROCK_PROFILE_BEACH;
		}
		if (strstr(folded, "desert") != NULL ||
			strstr(folded, "canyon") != NULL ||
			strstr(folded, "gulch") != NULL ||
			strstr(folded, "mesa") != NULL ||
			strstr(folded, "a50") != NULL)
		{
			return SCENERY_ROCK_PROFILE_DESERT;
		}
		if (strstr(folded, "volcan") != NULL ||
			strstr(folded, "lava") != NULL ||
			strstr(folded, "magma") != NULL ||
			strstr(folded, "basalt") != NULL ||
			strstr(folded, "d20") != NULL)
		{
			return SCENERY_ROCK_PROFILE_VOLCANIC;
		}
	}

	return SCENERY_ROCK_PROFILE_FOREST;
}

#endif /* SCENERY_ROCK_STANDALONE */
