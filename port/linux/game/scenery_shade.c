/*
SCENERY_SHADE.C

Strict C89 (gnu89) double-precision runtime map-load geometry refinement for
the Type-26 ASG Covenant Shade Turret (faithful port of Astra's Shade Turret R5
study: shade-study/make.py, r3/shape.py, r4/r5/shape.py):
1. Base barycentric subdivision (div=4 on LOD4, div=3 on LOD3) on Part 0
   (gun turret base) and Part 1 (gun turret weapon). Part 2 (beam tendril) is
   left untouched.
2. Continuous curved-edge cubic Hermite hull smoothing (clamp 0.009, scale
   0.56) and hard-edge normal beveling (width 0.0028, blend 0.86) across UV
   islands with 15-step area-preserving pullback, strictly keyed by rigid bone
   assignment so turret yaw/pitch/recoil and leg animation stay 100% intact.
3. R3 analytic engraved panel groove & recessed button relief displacement
   (scale 0.0045) for Part 0 (6 quadratic arcs, 6 polylines, 7 buttons) and
   Part 1 (6 quadratic arcs, 4 polylines, 4 buttons) with 25-step area-preserving
   backoff.
4. R5 conformal KxK sub-refinement (K=5 on LOD4, K=3 on LOD3, zero T-junctions)
   and welded 3D sculpted seat backrest padding relief on Part 1 (3 stitched
   arcs, upper contour, spokes, center split, directional lift along
   (0.859, 0.0, 0.512), pinned boundary edges, 40-step area-preserving backoff,
   and area-weighted normal-delta transfer).
5. Gram-Schmidt tangent/binormal re-orthogonalization preserving handedness,
   raw unscaled UVs, top-2 bone skinning weights, and uint16 vertex limits.

Uses vendored musl math via cseries.h + <math.h> (never direct halo_math.h).
*/

#ifndef SCENERY_SHADE_STANDALONE
#include "cseries.h"
#include "rasterizer/rasterizer_model_types.h"
#else
typedef float real;
typedef struct { real x, y; } real_point2d;
typedef struct { real x, y, z; } real_point3d;
typedef struct { real i, j, k; } real_vector3d;
struct model_vertex_uncompressed
{
	real_point3d position;
	real_vector3d normal;
	real_vector3d binormal;
	real_vector3d tangent;
	real_point2d texcoord;
	short nodes[2];
	real node_weights[2];
};
#endif

#include "scenery_shade.h"

#include <float.h>
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* ---------- constants */

#define SHADE_MAX_VERTS      56000L
#define SHADE_DEGEN_AREA_EPS 1.0e-12
#define SHADE_WELD_QUANT     100000.0
#define SHADE_SEAT_MAX_K     5
#define SHADE_BASE_MAX_DIV   4
#define SHADE_BASE_MAX_GRID  15  /* (4+1)*(4+2)/2 */
#define SHADE_BASE_MAX_TRIS  16  /* 4*4 */

struct shade_sv
{
	double px, py, pz;
	double nx, ny, nz;
	double tx, ty, tz;
	double bx, by, bz;
	double u, v;
	double tex_x, tex_y;
	short nodes[2];
	real node_weights[2];
};

struct shade_tri
{
	struct shade_sv v[3];
	unsigned char is_seat;
};

struct shade_weld_table
{
	long *buckets;
	long bucket_mask;
	long *next;
	long *qx;
	long *qy;
	long *qz;
	short *bone;
	long count;
	long cap;
};

struct shade_edge_rec
{
	long k0;
	long k1;
	long tri_a;
	int edge_a;
	int dir_a;
	long tri_b;
	int edge_b;
	int dir_b;
	int count;
};

struct shade_edge_map
{
	long *buckets;
	long bucket_mask;
	long *next;
	struct shade_edge_rec *recs;
	long count;
	long cap;
};

struct shade_vdedup
{
	long *buckets;
	long bucket_mask;
	long *next;
	struct model_vertex_uncompressed *verts;
	long count;
	long cap;
};

struct shade_arc2
{
	double ax, ay;
	double bx, by;
	double cx, cy;
};

struct shade_seg2
{
	double ax, ay;
	double bx, by;
};

struct shade_btn2
{
	double x, y;
	double r;
};

/* ---------- R3 authored analytic panel relief primitives (r3/shape.py) */

static const struct shade_arc2 g_shade_base_arcs[6] =
{
	{  18.0, 81.0,  21.0, 42.0,  41.0, 42.0 },
	{  41.0, 42.0,  64.0, 42.0,  63.0, 81.0 },
	{ 174.0, 94.0, 176.0, 77.0, 195.0, 69.0 },
	{ 195.0, 69.0, 212.0, 53.0, 218.0, 36.0 },
	{ 218.0, 36.0, 230.0, 13.0, 245.0,  9.0 },
	{ 205.0, 56.0, 186.0, 63.0, 171.0, 66.0 }
};

static const struct shade_seg2 g_shade_base_segs[13] =
{
	/* [(27,47),(33,30),(33,25),(20,18)] */
	{  27.0, 47.0,  33.0, 30.0 },
	{  33.0, 30.0,  33.0, 25.0 },
	{  33.0, 25.0,  20.0, 18.0 },
	/* [(53,46),(48,29),(53,21),(64,22)] */
	{  53.0, 46.0,  48.0, 29.0 },
	{  48.0, 29.0,  53.0, 21.0 },
	{  53.0, 21.0,  64.0, 22.0 },
	/* [(30,22),(48,3)] */
	{  30.0, 22.0,  48.0,  3.0 },
	/* [(33,26),(44,17),(49,17),(60,8)] */
	{  33.0, 26.0,  44.0, 17.0 },
	{  44.0, 17.0,  49.0, 17.0 },
	{  49.0, 17.0,  60.0,  8.0 },
	/* [(207,53),(195,53),(179,53)] */
	{ 207.0, 53.0, 195.0, 53.0 },
	{ 195.0, 53.0, 179.0, 53.0 },
	/* [(186,44),(216,35)] */
	{ 186.0, 44.0, 216.0, 35.0 }
};

static const struct shade_btn2 g_shade_base_btns[7] =
{
	{  31.0, 13.0, 1.23 },
	{  31.0, 51.0, 1.23 },
	{  56.0, 58.0, 1.23 },
	{  21.0, 65.0, 1.23 },
	{ 221.0, 29.0, 1.23 },
	{ 196.0, 51.0, 1.23 },
	{ 171.0, 73.0, 1.23 }
};

static const struct shade_arc2 g_shade_weapon_arcs[6] =
{
	{ 135.0,  22.0, 136.0,  35.0, 118.0,  39.0 },
	{  92.0, 189.0, 101.0, 179.0,  89.0, 163.0 },
	{ 222.0, 130.0, 193.0, 147.0, 223.0, 190.0 },
	{ 223.0, 190.0, 240.0, 203.0, 255.0, 203.0 },
	{ 167.0,   5.0, 188.0,  13.0, 197.0,   3.0 },
	{ 169.0,   7.0, 171.0,  36.0, 197.0,  18.0 }
};

static const struct shade_seg2 g_shade_weapon_segs[8] =
{
	/* [(94,44),(129,39),(137,39)] */
	{  94.0,  44.0, 129.0,  39.0 },
	{ 129.0,  39.0, 137.0,  39.0 },
	/* [(129,171),(140,193),(113,203)] */
	{ 129.0, 171.0, 140.0, 193.0 },
	{ 140.0, 193.0, 113.0, 203.0 },
	/* [(100,209),(160,208)] */
	{ 100.0, 209.0, 160.0, 208.0 },
	/* [(218,105),(224,131),(241,146),(255,146)] */
	{ 218.0, 105.0, 224.0, 131.0 },
	{ 224.0, 131.0, 241.0, 146.0 },
	{ 241.0, 146.0, 255.0, 146.0 }
};

static const struct shade_btn2 g_shade_weapon_btns[4] =
{
	{  96.0, 196.0, 1.52 },
	{ 117.0, 183.0, 1.52 },
	{ 226.0, 109.0, 1.52 },
	{ 251.0, 192.0, 1.52 }
};

/* ---------- small math & string helpers */

static void shade_safe_free(void *ptr)
{
	if (ptr)
		free(ptr);
}

static int shade_is_finite(double v)
{
	return (v == v && v >= -DBL_MAX && v <= DBL_MAX);
}

static double shade_fabs(double x)
{
	return (x < 0.0) ? -x : x;
}

static double shade_floor(double x)
{
	long i = (long)x;

	if ((double)i > x)
		i--;
	return (double)i;
}

static double shade_fract(double x)
{
	return x - shade_floor(x);
}

static double shade_clamp(double x, double lo, double hi)
{
	if (x < lo)
		return lo;
	if (x > hi)
		return hi;
	return x;
}

static double shade_min(double a, double b)
{
	return (a < b) ? a : b;
}

static double shade_max(double a, double b)
{
	return (a > b) ? a : b;
}

static double shade_sat_smooth(double d)
{
	double t = shade_clamp(d, 0.0, 1.0);

	return t * t * (3.0 - 2.0 * t);
}

static double shade_smoothstep(double a, double b, double x)
{
	double t = shade_clamp((x - a) / (b - a), 0.0, 1.0);

	return t * t * (3.0 - 2.0 * t);
}

static void shade_normalize3(double *x, double *y, double *z, double fx, double fy, double fz)
{
	double l2 = (*x) * (*x) + (*y) * (*y) + (*z) * (*z);

	if (l2 > 1.0e-24 && shade_is_finite(l2))
	{
		double inv = 1.0 / sqrt(l2);

		*x *= inv;
		*y *= inv;
		*z *= inv;
	}
	else
	{
		*x = fx;
		*y = fy;
		*z = fz;
	}
}

static void shade_cross3(
	double ax, double ay, double az,
	double bx, double by, double bz,
	double *ox, double *oy, double *oz)
{
	*ox = ay * bz - az * by;
	*oy = az * bx - ax * bz;
	*oz = ax * by - ay * bx;
}

static double shade_dot3(
	double ax, double ay, double az,
	double bx, double by, double bz)
{
	return ax * bx + ay * by + az * bz;
}

static void shade_fold_path(char const *src, char *dst, size_t dst_size)
{
	size_t i = 0;

	if (!dst || !dst_size)
		return;
	if (src)
	{
		for (; src[i] && i + 1 < dst_size; i++)
		{
			char c = src[i];

			if (c >= 'A' && c <= 'Z')
				c = (char)(c + ('a' - 'A'));
			else if (c == '\\')
				c = '/';
			dst[i] = c;
		}
	}
	dst[i] = '\0';
}

static long shade_quant(double x, double scale)
{
	double v = x * scale;

	return (v >= 0.0) ? (long)(v + 0.5) : (long)(v - 0.5);
}

static unsigned long shade_hash4(long a, long b, long c, long d)
{
	unsigned long h = (unsigned long)a * 73856093UL;

	h ^= (unsigned long)b * 19349663UL;
	h ^= (unsigned long)c * 83492791UL;
	h ^= (unsigned long)d * 2654435761UL;
	h ^= (h >> 16);
	return h;
}

static unsigned long shade_hash2(long a, long b)
{
	unsigned long h = (unsigned long)a * 73856093UL ^ (unsigned long)b * 19349663UL;

	h ^= (h >> 16);
	return h;
}

/* ---------- spatial vertex weld table (keyed by quantized pos + primary bone) */

static int shade_weld_init(struct shade_weld_table *wt, long cap)
{
	long nb = 1024L;
	long i;

	memset(wt, 0, sizeof(*wt));
	while (nb < cap * 2L && nb < 131072L)
		nb <<= 1;
	wt->buckets = (long *)malloc((size_t)nb * sizeof(long));
	wt->next = (long *)malloc((size_t)cap * sizeof(long));
	wt->qx = (long *)malloc((size_t)cap * sizeof(long));
	wt->qy = (long *)malloc((size_t)cap * sizeof(long));
	wt->qz = (long *)malloc((size_t)cap * sizeof(long));
	wt->bone = (short *)malloc((size_t)cap * sizeof(short));
	if (!wt->buckets || !wt->next || !wt->qx || !wt->qy || !wt->qz || !wt->bone)
		return 0;
	for (i = 0; i < nb; i++)
		wt->buckets[i] = -1L;
	wt->bucket_mask = nb - 1L;
	wt->cap = cap;
	wt->count = 0;
	return 1;
}

static void shade_weld_free(struct shade_weld_table *wt)
{
	shade_safe_free(wt->bone);
	shade_safe_free(wt->qz);
	shade_safe_free(wt->qy);
	shade_safe_free(wt->qx);
	shade_safe_free(wt->next);
	shade_safe_free(wt->buckets);
	memset(wt, 0, sizeof(*wt));
}

static long shade_weld_insert(struct shade_weld_table *wt, double px, double py, double pz, short bone)
{
	long qx = shade_quant(px, SHADE_WELD_QUANT);
	long qy = shade_quant(py, SHADE_WELD_QUANT);
	long qz = shade_quant(pz, SHADE_WELD_QUANT);
	long b = (long)(shade_hash4(qx, qy, qz, (long)bone) & (unsigned long)wt->bucket_mask);
	long cur = wt->buckets[b];

	while (cur >= 0)
	{
		if (wt->qx[cur] == qx && wt->qy[cur] == qy && wt->qz[cur] == qz && wt->bone[cur] == bone)
			return cur;
		cur = wt->next[cur];
	}
	if (wt->count >= wt->cap)
		return -1L;
	cur = wt->count++;
	wt->qx[cur] = qx;
	wt->qy[cur] = qy;
	wt->qz[cur] = qz;
	wt->bone[cur] = bone;
	wt->next[cur] = wt->buckets[b];
	wt->buckets[b] = cur;
	return cur;
}

/* ---------- undirected spatial edge adjacency map */

static int shade_emap_init(struct shade_edge_map *em, long cap)
{
	long nb = 1024L;
	long i;

	memset(em, 0, sizeof(*em));
	while (nb < cap * 2L && nb < 262144L)
		nb <<= 1;
	em->buckets = (long *)malloc((size_t)nb * sizeof(long));
	em->next = (long *)malloc((size_t)cap * sizeof(long));
	em->recs = (struct shade_edge_rec *)malloc((size_t)cap * sizeof(struct shade_edge_rec));
	if (!em->buckets || !em->next || !em->recs)
		return 0;
	for (i = 0; i < nb; i++)
		em->buckets[i] = -1L;
	em->bucket_mask = nb - 1L;
	em->cap = cap;
	em->count = 0;
	return 1;
}

static void shade_emap_free(struct shade_edge_map *em)
{
	shade_safe_free(em->recs);
	shade_safe_free(em->next);
	shade_safe_free(em->buckets);
	memset(em, 0, sizeof(*em));
}

static long shade_emap_add(struct shade_edge_map *em, long u, long v, long tri_idx, int edge_idx)
{
	long k0 = (u < v) ? u : v;
	long k1 = (u < v) ? v : u;
	int dir = (u < v) ? 1 : 0;
	long b = (long)(shade_hash2(k0, k1) & (unsigned long)em->bucket_mask);
	long cur = em->buckets[b];

	while (cur >= 0)
	{
		if (em->recs[cur].k0 == k0 && em->recs[cur].k1 == k1)
		{
			if (em->recs[cur].count == 1)
			{
				em->recs[cur].tri_b = tri_idx;
				em->recs[cur].edge_b = edge_idx;
				em->recs[cur].dir_b = dir;
			}
			em->recs[cur].count++;
			return cur;
		}
		cur = em->next[cur];
	}
	if (em->count >= em->cap)
		return -1L;
	cur = em->count++;
	em->recs[cur].k0 = k0;
	em->recs[cur].k1 = k1;
	em->recs[cur].tri_a = tri_idx;
	em->recs[cur].edge_a = edge_idx;
	em->recs[cur].dir_a = dir;
	em->recs[cur].tri_b = -1L;
	em->recs[cur].edge_b = 0;
	em->recs[cur].dir_b = 0;
	em->recs[cur].count = 1;
	em->next[cur] = em->buckets[b];
	em->buckets[b] = cur;
	return cur;
}

static long shade_emap_find(struct shade_edge_map const *em, long u, long v)
{
	long k0 = (u < v) ? u : v;
	long k1 = (u < v) ? v : u;
	long b = (long)(shade_hash2(k0, k1) & (unsigned long)em->bucket_mask);
	long cur = em->buckets[b];

	while (cur >= 0)
	{
		if (em->recs[cur].k0 == k0 && em->recs[cur].k1 == k1)
			return cur;
		cur = em->next[cur];
	}
	return -1L;
}

/* ---------- vertex interpolation & bone weight preservation */

static void shade_blend_bones(
	struct shade_sv const *a, double wa,
	struct shade_sv const *b, double wb,
	struct shade_sv const *c, double wc,
	short out_nodes[2],
	real out_weights[2])
{
	short ids[6];
	double ws[6];
	int n = 0;
	struct shade_sv const *src[3];
	double sw[3];
	int i, j, k;
	int best0 = -1, best1 = -1;

	/* Fast path: identical rigid single-bone triangle (100% of stock Shade tris). */
	if (a->nodes[0] == b->nodes[0] && a->nodes[0] == c->nodes[0] &&
		a->nodes[1] < 0 && b->nodes[1] < 0 && c->nodes[1] < 0)
	{
		out_nodes[0] = a->nodes[0];
		out_nodes[1] = -1;
		out_weights[0] = 1.0f;
		out_weights[1] = 0.0f;
		return;
	}

	src[0] = a; src[1] = b; src[2] = c;
	sw[0] = wa; sw[1] = wb; sw[2] = wc;
	for (i = 0; i < 3; i++)
	{
		for (j = 0; j < 2; j++)
		{
			short nid = src[i]->nodes[j];
			double nw = sw[i] * (double)src[i]->node_weights[j];

			if (nid < 0 || nw <= 1.0e-7)
				continue;
			for (k = 0; k < n; k++)
			{
				if (ids[k] == nid)
				{
					ws[k] += nw;
					break;
				}
			}
			if (k == n && n < 6)
			{
				ids[n] = nid;
				ws[n] = nw;
				n++;
			}
		}
	}

	for (i = 0; i < n; i++)
	{
		if (best0 < 0 || ws[i] > ws[best0])
		{
			best1 = best0;
			best0 = i;
		}
		else if (best1 < 0 || ws[i] > ws[best1])
		{
			best1 = i;
		}
	}

	if (best0 < 0)
	{
		out_nodes[0] = a->nodes[0];
		out_nodes[1] = -1;
		out_weights[0] = 1.0f;
		out_weights[1] = 0.0f;
	}
	else if (best1 < 0 || ws[best1] <= 1.0e-5)
	{
		out_nodes[0] = ids[best0];
		out_nodes[1] = -1;
		out_weights[0] = 1.0f;
		out_weights[1] = 0.0f;
	}
	else
	{
		double sum = ws[best0] + ws[best1];
		double w0 = (sum > 1.0e-12) ? (ws[best0] / sum) : 1.0;

		out_nodes[0] = ids[best0];
		out_nodes[1] = ids[best1];
		out_weights[0] = (real)w0;
		out_weights[1] = (real)(1.0 - w0);
	}
}

static void shade_interp_sv(
	struct shade_sv const *a, double wa,
	struct shade_sv const *b, double wb,
	struct shade_sv const *c, double wc,
	struct shade_sv *out)
{
	out->px = wa * a->px + wb * b->px + wc * c->px;
	out->py = wa * a->py + wb * b->py + wc * c->py;
	out->pz = wa * a->pz + wb * b->pz + wc * c->pz;
	out->nx = wa * a->nx + wb * b->nx + wc * c->nx;
	out->ny = wa * a->ny + wb * b->ny + wc * c->ny;
	out->nz = wa * a->nz + wb * b->nz + wc * c->nz;
	out->tx = wa * a->tx + wb * b->tx + wc * c->tx;
	out->ty = wa * a->ty + wb * b->ty + wc * c->ty;
	out->tz = wa * a->tz + wb * b->tz + wc * c->tz;
	out->bx = wa * a->bx + wb * b->bx + wc * c->bx;
	out->by = wa * a->by + wb * b->by + wc * c->by;
	out->bz = wa * a->bz + wb * b->bz + wc * c->bz;
	out->u  = wa * a->u  + wb * b->u  + wc * c->u;
	out->v  = wa * a->v  + wb * b->v  + wc * c->v;
	out->tex_x = wa * a->tex_x + wb * b->tex_x + wc * c->tex_x;
	out->tex_y = wa * a->tex_y + wb * b->tex_y + wc * c->tex_y;
	shade_blend_bones(a, wa, b, wb, c, wc, out->nodes, out->node_weights);
}

static void shade_sv_to_model(struct shade_sv const *sv, struct model_vertex_uncompressed *mv)
{
	double nx = sv->nx, ny = sv->ny, nz = sv->nz;
	double tx = sv->tx, ty = sv->ty, tz = sv->tz;
	double bx = sv->bx, by = sv->by, bz = sv->bz;
	double cx, cy, cz, ndot;

	shade_normalize3(&nx, &ny, &nz, 0.0, 0.0, 1.0);

	/* Gram-Schmidt orthogonalize tangent & binormal preserving handedness. */
	ndot = shade_dot3(tx, ty, tz, nx, ny, nz);
	tx -= nx * ndot;
	ty -= ny * ndot;
	tz -= nz * ndot;
	if (tx * tx + ty * ty + tz * tz < 1.0e-12)
	{
		if (shade_fabs(nz) < 0.9)
			shade_cross3(0.0, 0.0, 1.0, nx, ny, nz, &tx, &ty, &tz);
		else
			shade_cross3(1.0, 0.0, 0.0, nx, ny, nz, &tx, &ty, &tz);
	}
	shade_normalize3(&tx, &ty, &tz, 1.0, 0.0, 0.0);

	shade_cross3(nx, ny, nz, tx, ty, tz, &cx, &cy, &cz);
	if (shade_dot3(cx, cy, cz, bx, by, bz) < 0.0)
	{
		bx = -cx;
		by = -cy;
		bz = -cz;
	}
	else
	{
		bx = cx;
		by = cy;
		bz = cz;
	}
	shade_normalize3(&bx, &by, &bz, 0.0, 1.0, 0.0);

	mv->position.x = (real)sv->px;
	mv->position.y = (real)sv->py;
	mv->position.z = (real)sv->pz;
	mv->normal.i = (real)nx;
	mv->normal.j = (real)ny;
	mv->normal.k = (real)nz;
	mv->tangent.i = (real)tx;
	mv->tangent.j = (real)ty;
	mv->tangent.k = (real)tz;
	mv->binormal.i = (real)bx;
	mv->binormal.j = (real)by;
	mv->binormal.k = (real)bz;
	mv->texcoord.x = (real)sv->u;
	mv->texcoord.y = (real)sv->v;
	mv->nodes[0] = sv->nodes[0];
	mv->nodes[1] = sv->nodes[1];
	mv->node_weights[0] = sv->node_weights[0];
	mv->node_weights[1] = sv->node_weights[1];
}

/* ---------- R3 analytic panel groove & button height field (r3/shape.py + relief.py) */

static double shade_seg_dist2(double px, double py, double ax, double ay, double bx, double by)
{
	double vx = bx - ax;
	double vy = by - ay;
	double d2 = vx * vx + vy * vy;
	double t = (d2 > 1.0e-12) ? shade_clamp(((px - ax) * vx + (py - ay) * vy) / d2, 0.0, 1.0) : 0.0;
	double dx = px - (ax + t * vx);
	double dy = py - (ay + t * vy);

	return dx * dx + dy * dy;
}

static double shade_quad_arc_dist2(double px, double py, struct shade_arc2 const *arc)
{
	/* 8-segment piecewise approximation of quadratic Bezier (sub-0.05 texel accuracy). */
	double best = 1.0e18;
	double lx = arc->ax;
	double ly = arc->ay;
	int s;

	for (s = 1; s <= 8; s++)
	{
		double t = (double)s * 0.125;
		double it = 1.0 - t;
		double nx = it * it * arc->ax + 2.0 * it * t * arc->bx + t * t * arc->cx;
		double ny = it * it * arc->ay + 2.0 * it * t * arc->by + t * t * arc->cy;
		double d2 = shade_seg_dist2(px, py, lx, ly, nx, ny);

		if (d2 < best)
			best = d2;
		lx = nx;
		ly = ny;
	}
	return best;
}

static double shade_r3_relief_height(int part_role, double qx, double qy)
{
	/* Matches relief.py::bake return value:
	 *   -0.38 * blur(lines, 3.3 px @ 1024) + 0.11 * blur(rim, 1.9 px @ 1024)
	 * scaled by 0.0045 in r3/shape.py.
	 * In 256-space: sigma_line = 3.3 / 4 = 0.825, sigma_rim = 1.9 / 4 = 0.475. */
	double d2_line = 1.0e18;
	double line_val = 0.0;
	double rim_val = 0.0;
	int i;

	if (part_role == SCENERY_SHADE_PART_BASE)
	{
		if (qx < 72.0 && qy < 88.0)
		{
			for (i = 0; i < 2; i++)
			{
				double d2 = shade_quad_arc_dist2(qx, qy, &g_shade_base_arcs[i]);

				if (d2 < d2_line) d2_line = d2;
			}
			for (i = 0; i < 10; i++)
			{
				double d2 = shade_seg_dist2(qx, qy,
					g_shade_base_segs[i].ax, g_shade_base_segs[i].ay,
					g_shade_base_segs[i].bx, g_shade_base_segs[i].by);

				if (d2 < d2_line) d2_line = d2;
			}
		}
		else if (qx > 164.0 && qy < 102.0)
		{
			for (i = 2; i < 6; i++)
			{
				double d2 = shade_quad_arc_dist2(qx, qy, &g_shade_base_arcs[i]);

				if (d2 < d2_line) d2_line = d2;
			}
			for (i = 10; i < 13; i++)
			{
				double d2 = shade_seg_dist2(qx, qy,
					g_shade_base_segs[i].ax, g_shade_base_segs[i].ay,
					g_shade_base_segs[i].bx, g_shade_base_segs[i].by);

				if (d2 < d2_line) d2_line = d2;
			}
		}
		for (i = 0; i < 7; i++)
		{
			double dx = qx - g_shade_base_btns[i].x;
			double dy = qy - g_shade_base_btns[i].y;
			double r = g_shade_base_btns[i].r;

			if (shade_fabs(dx) < 5.0 && shade_fabs(dy) < 5.0)
			{
				double d = sqrt(dx * dx + dy * dy);
				double ring_d = d - 0.85 * r;
				double b_line = 0.44 * exp(-(ring_d * ring_d) / (2.0 * 0.825 * 0.825));
				double b_rim = 0.82 * (1.0 - shade_smoothstep(0.71 * r - 0.70, 0.71 * r + 0.70, d));

				if (b_line > line_val) line_val = b_line;
				if (b_rim > rim_val) rim_val = b_rim;
			}
		}
	}
	else if (part_role == SCENERY_SHADE_PART_WEAPON)
	{
		if (qx > 84.0 && qx < 256.0)
		{
			if (qy < 52.0)
			{
				double d2 = shade_quad_arc_dist2(qx, qy, &g_shade_weapon_arcs[0]);

				if (d2 < d2_line) d2_line = d2;
				d2 = shade_quad_arc_dist2(qx, qy, &g_shade_weapon_arcs[4]);
				if (d2 < d2_line) d2_line = d2;
				d2 = shade_quad_arc_dist2(qx, qy, &g_shade_weapon_arcs[5]);
				if (d2 < d2_line) d2_line = d2;
				for (i = 0; i < 2; i++)
				{
					d2 = shade_seg_dist2(qx, qy,
						g_shade_weapon_segs[i].ax, g_shade_weapon_segs[i].ay,
						g_shade_weapon_segs[i].bx, g_shade_weapon_segs[i].by);
					if (d2 < d2_line) d2_line = d2;
				}
			}
			else if (qy > 96.0 && qy < 218.0)
			{
				for (i = 1; i <= 3; i++)
				{
					double d2 = shade_quad_arc_dist2(qx, qy, &g_shade_weapon_arcs[i]);

					if (d2 < d2_line) d2_line = d2;
				}
				for (i = 2; i < 8; i++)
				{
					double d2 = shade_seg_dist2(qx, qy,
						g_shade_weapon_segs[i].ax, g_shade_weapon_segs[i].ay,
						g_shade_weapon_segs[i].bx, g_shade_weapon_segs[i].by);

					if (d2 < d2_line) d2_line = d2;
				}
			}
		}
		for (i = 0; i < 4; i++)
		{
			double dx = qx - g_shade_weapon_btns[i].x;
			double dy = qy - g_shade_weapon_btns[i].y;
			double r = g_shade_weapon_btns[i].r;

			if (shade_fabs(dx) < 5.5 && shade_fabs(dy) < 5.5)
			{
				double d = sqrt(dx * dx + dy * dy);
				double ring_d = d - 0.85 * r;
				double b_line = 0.44 * exp(-(ring_d * ring_d) / (2.0 * 0.825 * 0.825));
				double b_rim = 0.82 * (1.0 - shade_smoothstep(0.71 * r - 0.70, 0.71 * r + 0.70, d));

				if (b_line > line_val) line_val = b_line;
				if (b_rim > rim_val) rim_val = b_rim;
			}
		}
	}

	if (d2_line < 16.0)
	{
		/* 1D Gaussian blur (sigma = 0.825) of a 0.86-wide stroke in 256-space. */
		double l_blur = 0.42 * exp(-d2_line / (2.0 * 0.90 * 0.90));

		if (l_blur > line_val)
			line_val = l_blur;
	}

	return (-0.38 * line_val + 0.11 * rim_val) * 0.0045;
}

/* ---------- R5 seat backrest sculpted relief (r5/shape.py::calc) */

static double shade_seat_calc_height(double py, double pz)
{
	double x = shade_fabs(py) * 208.8;
	double y = (0.659 - pz) * 237.0 + 2.36;
	double arc1 = y - (13.0 - 0.041 * x * x);
	double arc2 = y - (24.0 - 0.037 * x * x);
	double arc3 = y - (36.0 - 0.047 * x * x);
	double dx11 = x - 11.0;
	double upper = y - 4.55 - 0.87 * (1.0 - exp(-(dx11 * dx11) / 17.0)) + 0.78 * cos(x * 0.35);
	double sp0 = shade_fabs(x - (4.5 + 0.43 * (y - 12.0))) + 1.3 * shade_max(0.0, 12.0 - y);
	double sp1 = shade_fabs(x - (4.5 - 0.55 * (y - 12.0))) + 1.3 * shade_max(0.0, y - 12.0);
	double spokes = shade_max(shade_min(sp0, sp1), shade_max(y - 23.0, 5.0 - y));
	double split = shade_fabs(x - 10.3 + 0.13 * (y - 26.0))
		+ 0.85 * shade_max(0.0, 21.0 - y)
		+ shade_max(0.0, y - 37.0);
	double dist = shade_min(shade_fabs(arc1), shade_fabs(arc2));
	double shape;
	double dn;

	dist = shade_min(dist, shade_fabs(arc3));
	dist = shade_min(dist, shade_fabs(upper));
	dist = shade_min(dist, spokes);
	dist = shade_min(dist, split);

	shape = shade_sat_smooth((y - 4.0) / 5.0)
		* shade_sat_smooth((54.0 - y) / 18.0)
		* shade_sat_smooth((21.0 - x) / 7.0);
	dn = dist / 0.66;
	return shape * (0.0032 + 0.0032 * shade_sat_smooth((dist - 0.08) / 3.0) - 0.0014 * exp(-(dn * dn)));
}

/* ---------- conformal K x K triangle refinement (zero T-junctions for any K >= 2) */

static long shade_emit_conformal_kxk(
	struct shade_tri const *src,
	int k,
	int split_mask,
	struct shade_tri *out)
{
	int n_split = ((split_mask & 1) ? 1 : 0) + ((split_mask & 2) ? 1 : 0) + ((split_mask & 4) ? 1 : 0);
	long count = 0;
	double inv_k = 1.0 / (double)k;

	if (n_split == 0 || k <= 1)
	{
		out[0] = *src;
		return 1L;
	}

	if (n_split == 3)
	{
		struct shade_sv grid[SHADE_SEAT_MAX_K + 1][SHADE_SEAT_MAX_K + 1];
		int i, j;

		for (i = 0; i <= k; i++)
		{
			for (j = 0; j <= k - i; j++)
			{
				double wa = (double)(k - i - j) * inv_k;
				double wb = (double)i * inv_k;
				double wc = (double)j * inv_k;

				shade_interp_sv(&src->v[0], wa, &src->v[1], wb, &src->v[2], wc, &grid[i][j]);
			}
		}
		for (i = 0; i < k; i++)
		{
			for (j = 0; j < k - i; j++)
			{
				out[count].v[0] = grid[i][j];
				out[count].v[1] = grid[i + 1][j];
				out[count].v[2] = grid[i][j + 1];
				out[count].is_seat = src->is_seat;
				count++;
				if (i + j < k - 1)
				{
					out[count].v[0] = grid[i + 1][j];
					out[count].v[1] = grid[i + 1][j + 1];
					out[count].v[2] = grid[i][j + 1];
					out[count].is_seat = src->is_seat;
					count++;
				}
			}
		}
		return count;
	}

	if (n_split == 1)
	{
		int e = (split_mask & 1) ? 0 : ((split_mask & 2) ? 1 : 2);
		struct shade_sv const *r0 = &src->v[e];
		struct shade_sv const *r1 = &src->v[(e + 1) % 3];
		struct shade_sv const *r2 = &src->v[(e + 2) % 3];
		struct shade_sv edge_pts[SHADE_SEAT_MAX_K + 1];
		int s;

		for (s = 0; s <= k; s++)
		{
			double wb = (double)s * inv_k;
			double wa = 1.0 - wb;

			shade_interp_sv(r0, wa, r1, wb, r2, 0.0, &edge_pts[s]);
		}
		for (s = 0; s < k; s++)
		{
			out[count].v[0] = edge_pts[s];
			out[count].v[1] = edge_pts[s + 1];
			out[count].v[2] = *r2;
			out[count].is_seat = src->is_seat;
			count++;
		}
		return count;
	}

	/* n_split == 2: rotate cyclically so unsplit edge is (r1, r2),
	 * and split edges are (r0, r1) and (r0, r2). */
	{
		int unsplit_edge = ((split_mask & 1) == 0) ? 0 : (((split_mask & 2) == 0) ? 1 : 2);
		int r0_idx = (unsplit_edge + 2) % 3;
		struct shade_sv const *r0 = &src->v[r0_idx];
		struct shade_sv const *r1 = &src->v[(r0_idx + 1) % 3];
		struct shade_sv const *r2 = &src->v[(r0_idx + 2) % 3];
		struct shade_sv grid[SHADE_SEAT_MAX_K + 1][SHADE_SEAT_MAX_K + 1];
		int i, j, m, mid;

		for (i = 0; i <= k; i++)
		{
			for (j = 0; j <= k - i; j++)
			{
				double wa = (double)(k - i - j) * inv_k;
				double wb = (double)i * inv_k;
				double wc = (double)j * inv_k;

				shade_interp_sv(r0, wa, r1, wb, r2, wc, &grid[i][j]);
			}
		}

		/* Interior sub-grid i + j <= k - 1 */
		for (i = 0; i < k - 1; i++)
		{
			for (j = 0; j < k - 1 - i; j++)
			{
				out[count].v[0] = grid[i][j];
				out[count].v[1] = grid[i + 1][j];
				out[count].v[2] = grid[i][j + 1];
				out[count].is_seat = src->is_seat;
				count++;
				if (i + j < k - 2)
				{
					out[count].v[0] = grid[i + 1][j];
					out[count].v[1] = grid[i + 1][j + 1];
					out[count].v[2] = grid[i][j + 1];
					out[count].is_seat = src->is_seat;
					count++;
				}
			}
		}

		/* Diagonal strip between row (i + j == k - 1) and unsplit edge (r1, r2) */
		mid = (k - 1) / 2;
		for (m = 0; m < mid; m++)
		{
			out[count].v[0] = *r1;
			out[count].v[1] = grid[k - 1 - (m + 1)][m + 1];
			out[count].v[2] = grid[k - 1 - m][m];
			out[count].is_seat = src->is_seat;
			count++;
		}
		out[count].v[0] = *r1;
		out[count].v[1] = *r2;
		out[count].v[2] = grid[k - 1 - mid][mid];
		out[count].is_seat = src->is_seat;
		count++;
		for (m = mid; m < k - 1; m++)
		{
			out[count].v[0] = *r2;
			out[count].v[1] = grid[k - 1 - (m + 1)][m + 1];
			out[count].v[2] = grid[k - 1 - m][m];
			out[count].is_seat = src->is_seat;
			count++;
		}
		return count;
	}
}

/* ---------- Stage 4: Sculpt R5 welded seat padding relief (r5/shape.py) */

static int shade_sculpt_seat_region(struct shade_tri *tris, long tcount)
{
	long seat_count = 0;
	long *seat_idx = NULL;
	long *vix = NULL;
	struct shade_weld_table wt;
	struct shade_edge_map em;
	double *height = NULL;
	double *ox = NULL, *oy = NULL, *oz = NULL;
	double *bx = NULL, *by = NULL, *bz = NULL;
	double *bnx = NULL, *bny = NULL, *bnz = NULL;
	double *anx = NULL, *any = NULL, *anz = NULL;
	unsigned char *bad_v = NULL;
	long i, s, iter;
	int ok = 0;

	memset(&wt, 0, sizeof(wt));
	memset(&em, 0, sizeof(em));

	for (i = 0; i < tcount; i++)
	{
		if (tris[i].is_seat)
			seat_count++;
	}
	if (seat_count == 0)
		return 1;

	seat_idx = (long *)malloc((size_t)seat_count * sizeof(long));
	vix = (long *)malloc((size_t)(seat_count * 3L) * sizeof(long));
	if (!seat_idx || !vix)
		goto cleanup;
	if (!shade_weld_init(&wt, seat_count * 3L + 16L))
		goto cleanup;
	if (!shade_emap_init(&em, seat_count * 3L + 16L))
		goto cleanup;

	s = 0;
	for (i = 0; i < tcount; i++)
	{
		int c;

		if (!tris[i].is_seat)
			continue;
		seat_idx[s] = i;
		for (c = 0; c < 3; c++)
		{
			long w = shade_weld_insert(&wt,
				tris[i].v[c].px, tris[i].v[c].py, tris[i].v[c].pz,
				tris[i].v[c].nodes[0]);
			if (w < 0)
				goto cleanup;
			vix[s * 3L + c] = w;
		}
		for (c = 0; c < 3; c++)
		{
			if (shade_emap_add(&em, vix[s * 3L + c], vix[s * 3L + (c + 1) % 3], s, c) < 0)
				goto cleanup;
		}
		s++;
	}

	height = (double *)calloc((size_t)wt.count, sizeof(double));
	ox = (double *)calloc((size_t)wt.count, sizeof(double));
	oy = (double *)calloc((size_t)wt.count, sizeof(double));
	oz = (double *)calloc((size_t)wt.count, sizeof(double));
	bad_v = (unsigned char *)calloc((size_t)wt.count, sizeof(unsigned char));
	bx = (double *)malloc((size_t)seat_count * sizeof(double));
	by = (double *)malloc((size_t)seat_count * sizeof(double));
	bz = (double *)malloc((size_t)seat_count * sizeof(double));
	bnx = (double *)calloc((size_t)wt.count, sizeof(double));
	bny = (double *)calloc((size_t)wt.count, sizeof(double));
	bnz = (double *)calloc((size_t)wt.count, sizeof(double));
	anx = (double *)calloc((size_t)wt.count, sizeof(double));
	any = (double *)calloc((size_t)wt.count, sizeof(double));
	anz = (double *)calloc((size_t)wt.count, sizeof(double));
	if (!height || !ox || !oy || !oz || !bad_v || !bx || !by || !bz ||
		!bnx || !bny || !bnz || !anx || !any || !anz)
		goto cleanup;

	/* Evaluate R5 analytic padding height per welded seat vertex. */
	for (s = 0; s < seat_count; s++)
	{
		struct shade_tri const *tr = &tris[seat_idx[s]];
		int c;

		for (c = 0; c < 3; c++)
		{
			long w = vix[s * 3L + c];

			height[w] = shade_seat_calc_height(tr->v[c].py, tr->v[c].pz);
		}
	}

	/* Pin unsplit perimeter edges (count != 2) so neighboring trim charts stay watertight. */
	for (i = 0; i < em.count; i++)
	{
		if (em.recs[i].count != 2)
		{
			height[em.recs[i].k0] = 0.0;
			height[em.recs[i].k1] = 0.0;
		}
	}

	/* Directional lift along backrest outward normal (0.859, 0.0, 0.512). */
	for (i = 0; i < wt.count; i++)
	{
		ox[i] = height[i] * 0.859;
		oy[i] = 0.0;
		oz[i] = height[i] * 0.512;
	}

	/* Store pre-displacement face cross products. */
	for (s = 0; s < seat_count; s++)
	{
		struct shade_tri const *tr = &tris[seat_idx[s]];

		shade_cross3(
			tr->v[1].px - tr->v[0].px, tr->v[1].py - tr->v[0].py, tr->v[1].pz - tr->v[0].pz,
			tr->v[2].px - tr->v[0].px, tr->v[2].py - tr->v[0].py, tr->v[2].pz - tr->v[0].pz,
			&bx[s], &by[s], &bz[s]);
	}

	/* 40-step orientation-preserving area backoff (r5/shape.py lines 46-52). */
	for (iter = 0; iter < 40; iter++)
	{
		int any_bad = 0;

		memset(bad_v, 0, (size_t)wt.count);
		for (s = 0; s < seat_count; s++)
		{
			struct shade_tri const *tr = &tris[seat_idx[s]];
			long w0 = vix[s * 3L + 0];
			long w1 = vix[s * 3L + 1];
			long w2 = vix[s * 3L + 2];
			double p0x = tr->v[0].px + ox[w0], p0y = tr->v[0].py + oy[w0], p0z = tr->v[0].pz + oz[w0];
			double p1x = tr->v[1].px + ox[w1], p1y = tr->v[1].py + oy[w1], p1z = tr->v[1].pz + oz[w1];
			double p2x = tr->v[2].px + ox[w2], p2y = tr->v[2].py + oy[w2], p2z = tr->v[2].pz + oz[w2];
			double ax, ay, az;
			double b2 = bx[s] * bx[s] + by[s] * by[s] + bz[s] * bz[s];

			shade_cross3(p1x - p0x, p1y - p0y, p1z - p0z,
				p2x - p0x, p2y - p0y, p2z - p0z, &ax, &ay, &az);
			if (shade_dot3(ax, ay, az, bx[s], by[s], bz[s]) < 0.43 * b2)
			{
				bad_v[w0] = 1;
				bad_v[w1] = 1;
				bad_v[w2] = 1;
				any_bad = 1;
			}
		}
		if (!any_bad)
			break;
		for (i = 0; i < wt.count; i++)
		{
			if (bad_v[i])
			{
				ox[i] *= 0.42;
				oy[i] *= 0.42;
				oz[i] *= 0.42;
			}
		}
	}

	/* Apply displacement and accumulate before/after area-weighted face normals. */
	for (s = 0; s < seat_count; s++)
	{
		struct shade_tri *tr = &tris[seat_idx[s]];
		double mnx = (tr->v[0].nx + tr->v[1].nx + tr->v[2].nx) * (1.0 / 3.0);
		double mny = (tr->v[0].ny + tr->v[1].ny + tr->v[2].ny) * (1.0 / 3.0);
		double mnz = (tr->v[0].nz + tr->v[1].nz + tr->v[2].nz) * (1.0 / 3.0);
		double sign = (shade_dot3(bx[s], by[s], bz[s], mnx, mny, mnz) >= 0.0) ? 1.0 : -1.0;
		double ax, ay, az;
		int c;

		for (c = 0; c < 3; c++)
		{
			long w = vix[s * 3L + c];

			tr->v[c].px += ox[w];
			tr->v[c].py += oy[w];
			tr->v[c].pz += oz[w];
		}

		shade_cross3(
			tr->v[1].px - tr->v[0].px, tr->v[1].py - tr->v[0].py, tr->v[1].pz - tr->v[0].pz,
			tr->v[2].px - tr->v[0].px, tr->v[2].py - tr->v[0].py, tr->v[2].pz - tr->v[0].pz,
			&ax, &ay, &az);

		for (c = 0; c < 3; c++)
		{
			long w = vix[s * 3L + c];

			bnx[w] += sign * bx[s];
			bny[w] += sign * by[s];
			bnz[w] += sign * bz[s];
			anx[w] += sign * ax;
			any[w] += sign * ay;
			anz[w] += sign * az;
		}
	}

	for (i = 0; i < wt.count; i++)
	{
		shade_normalize3(&bnx[i], &bny[i], &bnz[i], 0.0, 0.0, 1.0);
		shade_normalize3(&anx[i], &any[i], &anz[i], 0.0, 0.0, 1.0);
	}

	/* Transfer normal delta: n_new = unit(n_old + n_after - n_before). */
	for (s = 0; s < seat_count; s++)
	{
		struct shade_tri *tr = &tris[seat_idx[s]];
		int c;

		for (c = 0; c < 3; c++)
		{
			long w = vix[s * 3L + c];

			tr->v[c].nx += anx[w] - bnx[w];
			tr->v[c].ny += any[w] - bny[w];
			tr->v[c].nz += anz[w] - bnz[w];
			shade_normalize3(&tr->v[c].nx, &tr->v[c].ny, &tr->v[c].nz, 0.0, 0.0, 1.0);
		}
	}

	ok = 1;

cleanup:
	shade_safe_free(anz);
	shade_safe_free(any);
	shade_safe_free(anx);
	shade_safe_free(bnz);
	shade_safe_free(bny);
	shade_safe_free(bnx);
	shade_safe_free(bz);
	shade_safe_free(by);
	shade_safe_free(bx);
	shade_safe_free(bad_v);
	shade_safe_free(oz);
	shade_safe_free(oy);
	shade_safe_free(ox);
	shade_safe_free(height);
	shade_emap_free(&em);
	shade_weld_free(&wt);
	shade_safe_free(vix);
	shade_safe_free(seat_idx);
	return ok;
}

/* ---------- output vertex deduplication */

static unsigned long shade_vdedup_hash(struct model_vertex_uncompressed const *v)
{
	long px = shade_quant((double)v->position.x, 200000.0);
	long py = shade_quant((double)v->position.y, 200000.0);
	long pz = shade_quant((double)v->position.z, 200000.0);
	long ux = shade_quant((double)v->texcoord.x, 65536.0);
	long uy = shade_quant((double)v->texcoord.y, 65536.0);
	long nx = shade_quant((double)v->normal.i, 2048.0);
	long ny = shade_quant((double)v->normal.j, 2048.0);
	long nz = shade_quant((double)v->normal.k, 2048.0);

	return shade_hash4(px ^ ux, py ^ uy, pz ^ nx, ny ^ (nz << 12) ^ (long)v->nodes[0]);
}

static int shade_vdedup_same(
	struct model_vertex_uncompressed const *a,
	struct model_vertex_uncompressed const *b)
{
	if (a->nodes[0] != b->nodes[0] || a->nodes[1] != b->nodes[1])
		return 0;
	if (shade_fabs((double)(a->node_weights[0] - b->node_weights[0])) > 1.0e-4)
		return 0;
	if (shade_fabs((double)(a->position.x - b->position.x)) > 1.0e-6 ||
		shade_fabs((double)(a->position.y - b->position.y)) > 1.0e-6 ||
		shade_fabs((double)(a->position.z - b->position.z)) > 1.0e-6)
		return 0;
	if (shade_fabs((double)(a->texcoord.x - b->texcoord.x)) > 1.0e-5 ||
		shade_fabs((double)(a->texcoord.y - b->texcoord.y)) > 1.0e-5)
		return 0;
	if (shade_dot3((double)a->normal.i, (double)a->normal.j, (double)a->normal.k,
			(double)b->normal.i, (double)b->normal.j, (double)b->normal.k) < 0.9999)
		return 0;
	return 1;
}

static long shade_vdedup_insert(struct shade_vdedup *vd, struct model_vertex_uncompressed const *v)
{
	long b = (long)(shade_vdedup_hash(v) & (unsigned long)vd->bucket_mask);
	long cur = vd->buckets[b];

	while (cur >= 0)
	{
		if (shade_vdedup_same(&vd->verts[cur], v))
			return cur;
		cur = vd->next[cur];
	}
	if (vd->count >= vd->cap)
		return -1L;
	cur = vd->count++;
	vd->verts[cur] = *v;
	vd->next[cur] = vd->buckets[b];
	vd->buckets[b] = cur;
	return cur;
}

/* ---------- public API */

int scenery_shade_r5_enabled(void)
{
	char const *env = getenv("HALO_VEHICLE_SHADE_R5");

	if (env && strcmp(env, "0") == 0)
		return 0;
	return 1;
}

int scenery_shade_is_model(char const *model_name)
{
	char folded[256];

	if (!model_name || !model_name[0])
		return 0;
	shade_fold_path(model_name, folded, sizeof(folded));
	return (strcmp(folded, "vehicles/c gun turret/c gun turret") == 0 ||
		strcmp(folded, "vehicles/c_gun_turret/c_gun_turret") == 0);
}

int scenery_shade_classify_shader(char const *shader_name)
{
	char folded[256];

	if (!shader_name || !shader_name[0])
		return SCENERY_SHADE_PART_NONE;
	shade_fold_path(shader_name, folded, sizeof(folded));
	if (strcmp(folded, "vehicles/c gun turret/shaders/gun turret base") == 0 ||
		strcmp(folded, "vehicles/c_gun_turret/shaders/gun_turret_base") == 0 ||
		strcmp(folded, "vehicles/c_gun_turret/shaders/gun turret base") == 0)
		return SCENERY_SHADE_PART_BASE;
	if (strcmp(folded, "vehicles/c gun turret/shaders/gun turret weapon") == 0 ||
		strcmp(folded, "vehicles/c_gun_turret/shaders/gun_turret_weapon") == 0 ||
		strcmp(folded, "vehicles/c_gun_turret/shaders/gun turret weapon") == 0)
		return SCENERY_SHADE_PART_WEAPON;
	if (strcmp(folded, "vehicles/c gun turret/shaders/beam tendril") == 0 ||
		strcmp(folded, "vehicles/c_gun_turret/shaders/beam_tendril") == 0 ||
		strcmp(folded, "vehicles/c_gun_turret/shaders/beam tendril") == 0)
		return SCENERY_SHADE_PART_BEAM;
	return SCENERY_SHADE_PART_NONE;
}

int scenery_shade_refine_part(
	struct model_vertex_uncompressed const *in_verts,
	long in_vcount,
	unsigned short const *in_tris,
	long in_tcount,
	float uv_scale_u,
	float uv_scale_v,
	int part_role,
	int lod_slot,
	struct model_vertex_uncompressed **out_verts,
	long *out_vcount,
	unsigned short **out_tris,
	long *out_tcount)
{
	double su, sv;
	int div_base, seat_k;
	int grid_n, grid_tris;
	double gw[SHADE_BASE_MAX_GRID][3];
	int gface[SHADE_BASE_MAX_TRIS][3];
	struct shade_sv *src_sv = NULL;
	double *src_fnx = NULL, *src_fny = NULL, *src_fnz = NULL;
	struct shade_weld_table wt_src;
	struct shade_edge_map em_src;
	struct shade_sv *grid_verts = NULL;
	struct shade_sv *grid_orig = NULL;
	long total_base_tris;
	struct shade_tri *base_tris = NULL;
	struct shade_tri *final_tris = NULL;
	long final_tcount = 0;
	long final_cap = 0;
	struct shade_weld_table wt_base;
	struct shade_edge_map em_base;
	long *base_vix = NULL;
	double *w_ox = NULL, *w_oy = NULL, *w_oz = NULL;
	double *w_cnt = NULL;
	unsigned char *w_bad = NULL;
	double *b_ax = NULL, *b_ay = NULL, *b_az = NULL;
	struct shade_vdedup vd;
	struct model_vertex_uncompressed *verts = NULL;
	unsigned short *tris = NULL;
	long out_tc = 0;
	long i, t, j, k, iter;
	int ok = 0;

	memset(&wt_src, 0, sizeof(wt_src));
	memset(&em_src, 0, sizeof(em_src));
	memset(&wt_base, 0, sizeof(wt_base));
	memset(&em_base, 0, sizeof(em_base));
	memset(&vd, 0, sizeof(vd));

	if (!out_verts || !out_vcount || !out_tris || !out_tcount)
		return 0;
	*out_verts = NULL;
	*out_vcount = 0;
	*out_tris = NULL;
	*out_tcount = 0;

	if (!scenery_shade_r5_enabled())
		return 0;
	if (part_role != SCENERY_SHADE_PART_BASE && part_role != SCENERY_SHADE_PART_WEAPON)
		return 0;
	if (!in_verts || !in_tris || in_vcount < 3 || in_tcount < 1 || in_tcount > 2500L)
		return 0;

	su = (shade_fabs((double)uv_scale_u) > 1.0e-6) ? (double)uv_scale_u : 1.0;
	sv = (shade_fabs((double)uv_scale_v) > 1.0e-6) ? (double)uv_scale_v : 1.0;

	/* LOD4 (super-high): div=4, seat conformal K=5.
	 * LOD3 (high):       div=3, seat conformal K=3. */
	div_base = (lod_slot >= 4) ? 4 : 3;
	seat_k = (lod_slot >= 4) ? 5 : 3;

	/* Build barycentric template grid for div_base. */
	grid_n = 0;
	grid_tris = 0;
	for (j = 0; j <= div_base; j++)
	{
		for (k = 0; k <= div_base - j; k++)
		{
			int idx_g = grid_n;
			int next_row = idx_g + (div_base - (int)j + 1);

			gw[idx_g][0] = 1.0 - (double)(j + k) / (double)div_base;
			gw[idx_g][1] = (double)j / (double)div_base;
			gw[idx_g][2] = (double)k / (double)div_base;
			grid_n++;
			if (j + k < div_base)
			{
				gface[grid_tris][0] = idx_g;
				gface[grid_tris][1] = next_row;
				gface[grid_tris][2] = idx_g + 1;
				grid_tris++;
			}
			if (j + k < div_base - 1)
			{
				gface[grid_tris][0] = idx_g + 1;
				gface[grid_tris][1] = next_row;
				gface[grid_tris][2] = next_row + 1;
				grid_tris++;
			}
		}
	}

	/* Unpack source vertices and verify finite bounds. */
	src_sv = (struct shade_sv *)malloc((size_t)in_vcount * sizeof(struct shade_sv));
	src_fnx = (double *)malloc((size_t)in_tcount * sizeof(double));
	src_fny = (double *)malloc((size_t)in_tcount * sizeof(double));
	src_fnz = (double *)malloc((size_t)in_tcount * sizeof(double));
	if (!src_sv || !src_fnx || !src_fny || !src_fnz)
		goto cleanup;

	for (i = 0; i < in_vcount; i++)
	{
		double px = (double)in_verts[i].position.x;
		double py = (double)in_verts[i].position.y;
		double pz = (double)in_verts[i].position.z;

		if (!shade_is_finite(px) || !shade_is_finite(py) || !shade_is_finite(pz))
			goto cleanup;
		src_sv[i].px = px;
		src_sv[i].py = py;
		src_sv[i].pz = pz;
		src_sv[i].nx = (double)in_verts[i].normal.i;
		src_sv[i].ny = (double)in_verts[i].normal.j;
		src_sv[i].nz = (double)in_verts[i].normal.k;
		shade_normalize3(&src_sv[i].nx, &src_sv[i].ny, &src_sv[i].nz, 0.0, 0.0, 1.0);
		src_sv[i].tx = (double)in_verts[i].tangent.i;
		src_sv[i].ty = (double)in_verts[i].tangent.j;
		src_sv[i].tz = (double)in_verts[i].tangent.k;
		src_sv[i].bx = (double)in_verts[i].binormal.i;
		src_sv[i].by = (double)in_verts[i].binormal.j;
		src_sv[i].bz = (double)in_verts[i].binormal.k;
		src_sv[i].u = (double)in_verts[i].texcoord.x;
		src_sv[i].v = (double)in_verts[i].texcoord.y;
		src_sv[i].tex_x = shade_fract(src_sv[i].u * su) * 256.0;
		src_sv[i].tex_y = shade_fract(src_sv[i].v * sv) * 256.0;
		src_sv[i].nodes[0] = in_verts[i].nodes[0];
		src_sv[i].nodes[1] = in_verts[i].nodes[1];
		src_sv[i].node_weights[0] = in_verts[i].node_weights[0];
		src_sv[i].node_weights[1] = in_verts[i].node_weights[1];
	}

	/* Build spatial weld & edge adjacency on source triangles (keyed by bone). */
	if (!shade_weld_init(&wt_src, in_vcount + 16L))
		goto cleanup;
	if (!shade_emap_init(&em_src, in_tcount * 3L + 16L))
		goto cleanup;

	for (t = 0; t < in_tcount; t++)
	{
		long i0 = (long)in_tris[t * 3L + 0];
		long i1 = (long)in_tris[t * 3L + 1];
		long i2 = (long)in_tris[t * 3L + 2];
		double fnx, fny, fnz, mnx, mny, mnz;
		long k3[3];
		int c;

		if (i0 < 0 || i0 >= in_vcount || i1 < 0 || i1 >= in_vcount || i2 < 0 || i2 >= in_vcount)
			goto cleanup;

		shade_cross3(
			src_sv[i1].px - src_sv[i0].px, src_sv[i1].py - src_sv[i0].py, src_sv[i1].pz - src_sv[i0].pz,
			src_sv[i2].px - src_sv[i0].px, src_sv[i2].py - src_sv[i0].py, src_sv[i2].pz - src_sv[i0].pz,
			&fnx, &fny, &fnz);
		shade_normalize3(&fnx, &fny, &fnz, 0.0, 0.0, 1.0);
		mnx = (src_sv[i0].nx + src_sv[i1].nx + src_sv[i2].nx) * (1.0 / 3.0);
		mny = (src_sv[i0].ny + src_sv[i1].ny + src_sv[i2].ny) * (1.0 / 3.0);
		mnz = (src_sv[i0].nz + src_sv[i1].nz + src_sv[i2].nz) * (1.0 / 3.0);
		if (shade_dot3(fnx, fny, fnz, mnx, mny, mnz) < 0.0)
		{
			fnx = -fnx;
			fny = -fny;
			fnz = -fnz;
		}
		src_fnx[t] = fnx;
		src_fny[t] = fny;
		src_fnz[t] = fnz;

		for (c = 0; c < 3; c++)
		{
			long vi = (long)in_tris[t * 3L + c];

			k3[c] = shade_weld_insert(&wt_src, src_sv[vi].px, src_sv[vi].py, src_sv[vi].pz, src_sv[vi].nodes[0]);
			if (k3[c] < 0)
				goto cleanup;
		}
		for (c = 0; c < 3; c++)
		{
			if (shade_emap_add(&em_src, k3[c], k3[(c + 1) % 3], t, c) < 0)
				goto cleanup;
		}
	}

	/* Stage 1: Base barycentric interpolation on every source triangle. */
	grid_verts = (struct shade_sv *)malloc((size_t)(in_tcount * (long)grid_n) * sizeof(struct shade_sv));
	grid_orig = (struct shade_sv *)malloc((size_t)(in_tcount * (long)grid_n) * sizeof(struct shade_sv));
	if (!grid_verts || !grid_orig)
		goto cleanup;

	for (t = 0; t < in_tcount; t++)
	{
		struct shade_sv const *v0 = &src_sv[in_tris[t * 3L + 0]];
		struct shade_sv const *v1 = &src_sv[in_tris[t * 3L + 1]];
		struct shade_sv const *v2 = &src_sv[in_tris[t * 3L + 2]];
		long base_g = t * (long)grid_n;
		int g;

		for (g = 0; g < grid_n; g++)
		{
			shade_interp_sv(v0, gw[g][0], v1, gw[g][1], v2, gw[g][2], &grid_verts[base_g + g]);
			grid_orig[base_g + g] = grid_verts[base_g + g];
		}
	}

	/* Stage 1b: Continuous curved-edge cubic Hermite smoothing & hard-edge normal beveling
	 * (study08/prepare.py::submesh lines 62-81, used verbatim by shade-study/make.py). */
	for (i = 0; i < em_src.count; i++)
	{
		struct shade_edge_rec const *er = &em_src.recs[i];
		long ti, to;
		int ea, eb, ec, ed;
		double dot_fn;
		struct shade_sv const *pia, *pib, *poc, *pod;
		double ex, ey, ez;

		if (er->count != 2)
			continue;
		ti = er->tri_a;
		to = er->tri_b;
		dot_fn = shade_dot3(src_fnx[ti], src_fny[ti], src_fnz[ti], src_fnx[to], src_fny[to], src_fnz[to]);
		if (dot_fn < -0.55)
			continue;

		ea = er->edge_a;
		eb = (ea + 1) % 3;
		if (er->dir_a == er->dir_b)
		{
			ec = er->edge_b;
			ed = (ec + 1) % 3;
		}
		else
		{
			ec = (er->edge_b + 1) % 3;
			ed = er->edge_b;
		}

		pia = &src_sv[in_tris[ti * 3L + ea]];
		pib = &src_sv[in_tris[ti * 3L + eb]];
		poc = &src_sv[in_tris[to * 3L + ec]];
		pod = &src_sv[in_tris[to * 3L + ed]];
		ex = pib->px - pia->px;
		ey = pib->py - pia->py;
		ez = pib->pz - pia->pz;

		if (shade_min(
				shade_dot3(pia->nx, pia->ny, pia->nz, poc->nx, poc->ny, poc->nz),
				shade_dot3(pib->nx, pib->ny, pib->nz, pod->nx, pod->ny, pod->nz)) > 0.985 &&
			dot_fn > 0.68)
		{
			double xx = pia->nx + poc->nx, xy = pia->ny + poc->ny, xz = pia->nz + poc->nz;
			double yx = pib->nx + pod->nx, yy = pib->ny + pod->ny, yz = pib->nz + pod->nz;
			double dx_s, dy_s;
			double dax, day, daz, dbx, dby, dbz;
			int side;

			shade_normalize3(&xx, &xy, &xz, 0.0, 0.0, 1.0);
			shade_normalize3(&yx, &yy, &yz, 0.0, 0.0, 1.0);
			dx_s = shade_clamp(shade_dot3(ex, ey, ez, xx, xy, xz), -0.009, 0.009) * 0.56;
			dy_s = shade_clamp(shade_dot3(ex, ey, ez, yx, yy, yz), -0.009, 0.009) * 0.56;
			dax = -xx * dx_s; day = -xy * dx_s; daz = -xz * dx_s;
			dbx =  yx * dy_s; dby =  yy * dy_s; dbz =  yz * dy_s;

			for (side = 0; side < 2; side++)
			{
				long tk = (side == 0) ? ti : to;
				int l_c = (side == 0) ? ea : ec;
				int h_c = (side == 0) ? eb : ed;
				long bg = tk * (long)grid_n;
				int g;

				for (g = 0; g < grid_n; g++)
				{
					double wa = gw[g][l_c];
					double wb = gw[g][h_c];
					double wab = wa * wb;

					grid_verts[bg + g].px += wab * (wa * dax + wb * dbx);
					grid_verts[bg + g].py += wab * (wa * day + wb * dby);
					grid_verts[bg + g].pz += wab * (wa * daz + wb * dbz);
				}
			}
		}
		else if (dot_fn < 0.92)
		{
			double avgx = src_fnx[ti] + src_fnx[to];
			double avgy = src_fny[ti] + src_fny[to];
			double avgz = src_fnz[ti] + src_fnz[to];
			double elen = sqrt(ex * ex + ey * ey + ez * ez);
			int side;

			if (elen < 1.0e-8)
				elen = 1.0e-8;
			shade_normalize3(&avgx, &avgy, &avgz, 0.0, 0.0, 1.0);

			for (side = 0; side < 2; side++)
			{
				long tk = (side == 0) ? ti : to;
				int l_c = (side == 0) ? ea : ec;
				int h_c = (side == 0) ? eb : ed;
				int opp = 3 - l_c - h_c;
				struct shade_sv const *pl = &src_sv[in_tris[tk * 3L + l_c]];
				struct shade_sv const *po = &src_sv[in_tris[tk * 3L + opp]];
				double cx, cy, cz, alt;
				long bg = tk * (long)grid_n;
				int g;

				shade_cross3(po->px - pl->px, po->py - pl->py, po->pz - pl->pz,
					ex, ey, ez, &cx, &cy, &cz);
				alt = sqrt(cx * cx + cy * cy + cz * cz) / elen;

				for (g = 0; g < grid_n; g++)
				{
					double blend = exp(-gw[g][opp] * alt / 0.0028)
						* shade_min(1.0, 5.0 * shade_min(gw[g][l_c], gw[g][h_c]));

					grid_verts[bg + g].nx += blend * (avgx - src_fnx[tk]) * 0.86;
					grid_verts[bg + g].ny += blend * (avgy - src_fny[tk]) * 0.86;
					grid_verts[bg + g].nz += blend * (avgz - src_fnz[tk]) * 0.86;
				}
			}
		}
	}

	/* Stage 1c: 15-iteration area-preserving pullback (prepare.py lines 85-90). */
	{
		struct shade_weld_table wt_pull;
		long *g_wix = NULL;
		unsigned char *pull_bad = NULL;
		long total_g = in_tcount * (long)grid_n;

		memset(&wt_pull, 0, sizeof(wt_pull));
		g_wix = (long *)malloc((size_t)total_g * sizeof(long));
		if (!g_wix || !shade_weld_init(&wt_pull, total_g + 16L))
		{
			shade_safe_free(g_wix);
			shade_weld_free(&wt_pull);
			goto cleanup;
		}
		for (i = 0; i < total_g; i++)
		{
			g_wix[i] = shade_weld_insert(&wt_pull,
				grid_orig[i].px, grid_orig[i].py, grid_orig[i].pz, grid_orig[i].nodes[0]);
			if (g_wix[i] < 0)
			{
				shade_safe_free(g_wix);
				shade_weld_free(&wt_pull);
				goto cleanup;
			}
		}
		pull_bad = (unsigned char *)calloc((size_t)wt_pull.count, sizeof(unsigned char));
		if (!pull_bad)
		{
			shade_safe_free(g_wix);
			shade_weld_free(&wt_pull);
			goto cleanup;
		}

		for (iter = 0; iter < 15; iter++)
		{
			int any_bad = 0;

			memset(pull_bad, 0, (size_t)wt_pull.count);
			for (t = 0; t < in_tcount; t++)
			{
				long bg = t * (long)grid_n;
				int f;
				int tri_bad = 0;

				for (f = 0; f < grid_tris; f++)
				{
					struct shade_sv const *o0 = &grid_orig[bg + gface[f][0]];
					struct shade_sv const *o1 = &grid_orig[bg + gface[f][1]];
					struct shade_sv const *o2 = &grid_orig[bg + gface[f][2]];
					struct shade_sv const *p0 = &grid_verts[bg + gface[f][0]];
					struct shade_sv const *p1 = &grid_verts[bg + gface[f][1]];
					struct shade_sv const *p2 = &grid_verts[bg + gface[f][2]];
					double a0x, a0y, a0z, a1x, a1y, a1z, a0_2;

					shade_cross3(o1->px - o0->px, o1->py - o0->py, o1->pz - o0->pz,
						o2->px - o0->px, o2->py - o0->py, o2->pz - o0->pz, &a0x, &a0y, &a0z);
					a0_2 = a0x * a0x + a0y * a0y + a0z * a0z;
					if (a0_2 <= 1.0e-18)
						continue;
					shade_cross3(p1->px - p0->px, p1->py - p0->py, p1->pz - p0->pz,
						p2->px - p0->px, p2->py - p0->py, p2->pz - p0->pz, &a1x, &a1y, &a1z);
					if (shade_dot3(a1x, a1y, a1z, a0x, a0y, a0z) <= 0.0)
					{
						tri_bad = 1;
						break;
					}
				}
				if (tri_bad)
				{
					int g;

					any_bad = 1;
					for (g = 0; g < grid_n; g++)
						pull_bad[g_wix[bg + g]] = 1;
				}
			}
			if (!any_bad)
				break;
			for (i = 0; i < total_g; i++)
			{
				if (pull_bad[g_wix[i]])
				{
					grid_verts[i].px = 0.5 * (grid_orig[i].px + grid_verts[i].px);
					grid_verts[i].py = 0.5 * (grid_orig[i].py + grid_verts[i].py);
					grid_verts[i].pz = 0.5 * (grid_orig[i].pz + grid_verts[i].pz);
				}
			}
		}

		shade_safe_free(pull_bad);
		shade_safe_free(g_wix);
		shade_weld_free(&wt_pull);
	}

	/* Normalize Stage 1 normals and unpack into flat base_tris array. */
	total_base_tris = in_tcount * (long)grid_tris;
	base_tris = (struct shade_tri *)malloc((size_t)total_base_tris * sizeof(struct shade_tri));
	if (!base_tris)
		goto cleanup;

	for (i = 0; i < in_tcount * (long)grid_n; i++)
		shade_normalize3(&grid_verts[i].nx, &grid_verts[i].ny, &grid_verts[i].nz, 0.0, 0.0, 1.0);

	{
		long bt = 0;

		for (t = 0; t < in_tcount; t++)
		{
			long bg = t * (long)grid_n;
			int f;

			for (f = 0; f < grid_tris; f++)
			{
				struct shade_sv const *v0 = &grid_verts[bg + gface[f][0]];
				struct shade_sv const *v1 = &grid_verts[bg + gface[f][1]];
				struct shade_sv const *v2 = &grid_verts[bg + gface[f][2]];
				double ax, ay, az;

				shade_cross3(v1->px - v0->px, v1->py - v0->py, v1->pz - v0->pz,
					v2->px - v0->px, v2->py - v0->py, v2->pz - v0->pz, &ax, &ay, &az);
				if (ax * ax + ay * ay + az * az <= SHADE_DEGEN_AREA_EPS * SHADE_DEGEN_AREA_EPS)
					continue;

				base_tris[bt].v[0] = *v0;
				base_tris[bt].v[1] = *v1;
				base_tris[bt].v[2] = *v2;
				base_tris[bt].is_seat = 0;

				/* Mark R5 seat backrest chart on Part 1 (r5/shape.py line 8). */
				if (part_role == SCENERY_SHADE_PART_WEAPON)
				{
					double mu = (v0->u + v1->u + v2->u) * (1.0 / 3.0);
					double mv = (v0->v + v1->v + v2->v) * (1.0 / 3.0);
					double tx = shade_fract(mu * su) * 256.0;
					double ty = shade_fract(mv * sv) * 256.0;
					double mx = (v0->px + v1->px + v2->px) * (1.0 / 3.0);
					double my = (v0->py + v1->py + v2->py) * (1.0 / 3.0);

					if (tx > 166.0 && tx < 215.0 && ty < 60.0 &&
						mx < -0.087 && shade_fabs(my) < 0.114)
					{
						base_tris[bt].is_seat = 1;
					}
				}
				bt++;
			}
		}
		total_base_tris = bt;
	}

	if (total_base_tris < 1)
		goto cleanup;

	/* Stage 2: R3 welded panel groove & button normal displacement (r3/shape.py + relief.py). */
	base_vix = (long *)malloc((size_t)(total_base_tris * 3L) * sizeof(long));
	if (!base_vix)
		goto cleanup;
	if (!shade_weld_init(&wt_base, total_base_tris * 3L + 16L))
		goto cleanup;
	if (!shade_emap_init(&em_base, total_base_tris * 3L + 16L))
		goto cleanup;

	for (t = 0; t < total_base_tris; t++)
	{
		int c;

		for (c = 0; c < 3; c++)
		{
			long w = shade_weld_insert(&wt_base,
				base_tris[t].v[c].px, base_tris[t].v[c].py, base_tris[t].v[c].pz,
				base_tris[t].v[c].nodes[0]);
			if (w < 0)
				goto cleanup;
			base_vix[t * 3L + c] = w;
		}
		for (c = 0; c < 3; c++)
		{
			if (shade_emap_add(&em_base, base_vix[t * 3L + c], base_vix[t * 3L + (c + 1) % 3], t, c) < 0)
				goto cleanup;
		}
	}

	w_ox = (double *)calloc((size_t)wt_base.count, sizeof(double));
	w_oy = (double *)calloc((size_t)wt_base.count, sizeof(double));
	w_oz = (double *)calloc((size_t)wt_base.count, sizeof(double));
	w_cnt = (double *)calloc((size_t)wt_base.count, sizeof(double));
	w_bad = (unsigned char *)calloc((size_t)wt_base.count, sizeof(unsigned char));
	b_ax = (double *)malloc((size_t)total_base_tris * sizeof(double));
	b_ay = (double *)malloc((size_t)total_base_tris * sizeof(double));
	b_az = (double *)malloc((size_t)total_base_tris * sizeof(double));
	if (!w_ox || !w_oy || !w_oz || !w_cnt || !w_bad || !b_ax || !b_ay || !b_az)
		goto cleanup;

	for (t = 0; t < total_base_tris; t++)
	{
		int c;

		shade_cross3(
			base_tris[t].v[1].px - base_tris[t].v[0].px,
			base_tris[t].v[1].py - base_tris[t].v[0].py,
			base_tris[t].v[1].pz - base_tris[t].v[0].pz,
			base_tris[t].v[2].px - base_tris[t].v[0].px,
			base_tris[t].v[2].py - base_tris[t].v[0].py,
			base_tris[t].v[2].pz - base_tris[t].v[0].pz,
			&b_ax[t], &b_ay[t], &b_az[t]);

		for (c = 0; c < 3; c++)
		{
			long w = base_vix[t * 3L + c];
			double qx = shade_fract(base_tris[t].v[c].u * su) * 256.0;
			double qy = shade_fract(base_tris[t].v[c].v * sv) * 256.0;
			double delta = shade_r3_relief_height(part_role, qx, qy);

			w_ox[w] += delta * base_tris[t].v[c].nx;
			w_oy[w] += delta * base_tris[t].v[c].ny;
			w_oz[w] += delta * base_tris[t].v[c].nz;
			w_cnt[w] += 1.0;
		}
	}

	for (i = 0; i < wt_base.count; i++)
	{
		if (w_cnt[i] > 0.0)
		{
			double inv = 1.0 / w_cnt[i];

			w_ox[i] *= inv;
			w_oy[i] *= inv;
			w_oz[i] *= inv;
		}
	}

	/* 25-step area-preserving backoff (relief.py lines 58-62). */
	for (iter = 0; iter < 25; iter++)
	{
		int any_bad = 0;

		memset(w_bad, 0, (size_t)wt_base.count);
		for (t = 0; t < total_base_tris; t++)
		{
			long w0 = base_vix[t * 3L + 0];
			long w1 = base_vix[t * 3L + 1];
			long w2 = base_vix[t * 3L + 2];
			double p0x = base_tris[t].v[0].px + w_ox[w0];
			double p0y = base_tris[t].v[0].py + w_oy[w0];
			double p0z = base_tris[t].v[0].pz + w_oz[w0];
			double p1x = base_tris[t].v[1].px + w_ox[w1];
			double p1y = base_tris[t].v[1].py + w_oy[w1];
			double p1z = base_tris[t].v[1].pz + w_oz[w1];
			double p2x = base_tris[t].v[2].px + w_ox[w2];
			double p2y = base_tris[t].v[2].py + w_oy[w2];
			double p2z = base_tris[t].v[2].pz + w_oz[w2];
			double ax, ay, az;
			double b2 = b_ax[t] * b_ax[t] + b_ay[t] * b_ay[t] + b_az[t] * b_az[t];

			shade_cross3(p1x - p0x, p1y - p0y, p1z - p0z,
				p2x - p0x, p2y - p0y, p2z - p0z, &ax, &ay, &az);
			if (shade_dot3(ax, ay, az, b_ax[t], b_ay[t], b_az[t]) < 0.25 * b2)
			{
				w_bad[w0] = 1;
				w_bad[w1] = 1;
				w_bad[w2] = 1;
				any_bad = 1;
			}
		}
		if (!any_bad)
			break;
		for (i = 0; i < wt_base.count; i++)
		{
			if (w_bad[i])
			{
				w_ox[i] *= 0.5;
				w_oy[i] *= 0.5;
				w_oz[i] *= 0.5;
			}
		}
	}

	for (t = 0; t < total_base_tris; t++)
	{
		int c;

		for (c = 0; c < 3; c++)
		{
			long w = base_vix[t * 3L + c];

			base_tris[t].v[c].px += w_ox[w];
			base_tris[t].v[c].py += w_oy[w];
			base_tris[t].v[c].pz += w_oz[w];
		}
	}

	/* Stage 3: Conformal KxK sub-refinement on R5 Seat Backrest (Part 1 only, zero T-junctions). */
	final_cap = 0;
	for (t = 0; t < total_base_tris; t++)
		final_cap += base_tris[t].is_seat ? (long)(seat_k * seat_k) : 1L;
	final_tris = (struct shade_tri *)malloc((size_t)final_cap * sizeof(struct shade_tri));
	if (!final_tris)
		goto cleanup;

	for (t = 0; t < total_base_tris; t++)
	{
		if (!base_tris[t].is_seat)
		{
			final_tris[final_tcount++] = base_tris[t];
		}
		else
		{
			int split_mask = 0;
			int c;

			for (c = 0; c < 3; c++)
			{
				long u = base_vix[t * 3L + c];
				long v = base_vix[t * 3L + (c + 1) % 3];
				long ei = shade_emap_find(&em_base, u, v);
				int interior = 1;

				if (ei >= 0 && em_base.recs[ei].count == 2)
				{
					long other = (em_base.recs[ei].tri_a == t)
						? em_base.recs[ei].tri_b : em_base.recs[ei].tri_a;

					if (other >= 0 && !base_tris[other].is_seat)
						interior = 0;
				}
				if (interior)
					split_mask |= (1 << c);
			}
			final_tcount += shade_emit_conformal_kxk(&base_tris[t], seat_k, split_mask, &final_tris[final_tcount]);
		}
	}

	/* Stage 4: Sculpt R5 welded seat backrest padding relief in place. */
	if (part_role == SCENERY_SHADE_PART_WEAPON)
	{
		if (!shade_sculpt_seat_region(final_tris, final_tcount))
			goto cleanup;
	}

	/* Pack deduplicated vertices & uint16 triangle indices with strict NaN/bounds checks. */
	{
		long vcap = SHADE_MAX_VERTS;
		long nb = 65536L;

		verts = (struct model_vertex_uncompressed *)malloc((size_t)vcap * sizeof(struct model_vertex_uncompressed));
		tris = (unsigned short *)malloc((size_t)(final_tcount * 3L) * sizeof(unsigned short));
		vd.buckets = (long *)malloc((size_t)nb * sizeof(long));
		vd.next = (long *)malloc((size_t)vcap * sizeof(long));
		if (!verts || !tris || !vd.buckets || !vd.next)
			goto cleanup;
		for (i = 0; i < nb; i++)
			vd.buckets[i] = -1L;
		vd.bucket_mask = nb - 1L;
		vd.verts = verts;
		vd.cap = vcap;
		vd.count = 0;

		for (t = 0; t < final_tcount; t++)
		{
			struct model_vertex_uncompressed mv[3];
			long idx3[3];
			int c;

			for (c = 0; c < 3; c++)
			{
				if (!shade_is_finite(final_tris[t].v[c].px) ||
					!shade_is_finite(final_tris[t].v[c].py) ||
					!shade_is_finite(final_tris[t].v[c].pz) ||
					!shade_is_finite(final_tris[t].v[c].nx) ||
					!shade_is_finite(final_tris[t].v[c].ny) ||
					!shade_is_finite(final_tris[t].v[c].nz) ||
					!shade_is_finite(final_tris[t].v[c].u) ||
					!shade_is_finite(final_tris[t].v[c].v))
					goto cleanup;
				shade_sv_to_model(&final_tris[t].v[c], &mv[c]);
				idx3[c] = shade_vdedup_insert(&vd, &mv[c]);
				if (idx3[c] < 0 || idx3[c] >= 65535L)
					goto cleanup;
			}
			if (idx3[0] == idx3[1] || idx3[1] == idx3[2] || idx3[2] == idx3[0])
				continue;
			tris[out_tc * 3L + 0] = (unsigned short)idx3[0];
			tris[out_tc * 3L + 1] = (unsigned short)idx3[1];
			tris[out_tc * 3L + 2] = (unsigned short)idx3[2];
			out_tc++;
		}
	}

	if (vd.count < 3 || out_tc < 1)
		goto cleanup;

	*out_verts = verts;
	*out_vcount = vd.count;
	*out_tris = tris;
	*out_tcount = out_tc;
	verts = NULL;
	tris = NULL;
	ok = 1;

cleanup:
	shade_safe_free(vd.next);
	shade_safe_free(vd.buckets);
	shade_safe_free(tris);
	shade_safe_free(verts);
	shade_safe_free(final_tris);
	shade_safe_free(b_az);
	shade_safe_free(b_ay);
	shade_safe_free(b_ax);
	shade_safe_free(w_bad);
	shade_safe_free(w_cnt);
	shade_safe_free(w_oz);
	shade_safe_free(w_oy);
	shade_safe_free(w_ox);
	shade_safe_free(base_vix);
	shade_emap_free(&em_base);
	shade_weld_free(&wt_base);
	shade_safe_free(base_tris);
	shade_safe_free(grid_orig);
	shade_safe_free(grid_verts);
	shade_emap_free(&em_src);
	shade_weld_free(&wt_src);
	shade_safe_free(src_fnz);
	shade_safe_free(src_fny);
	shade_safe_free(src_fnx);
	shade_safe_free(src_sv);
	return ok;
}
