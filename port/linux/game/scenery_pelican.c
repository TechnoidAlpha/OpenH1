/*
SCENERY_PELICAN.C

Strict C89 (gnu89) double-precision runtime port of Astra's Pelican R6 geometry
refinement (pelican-study/r6/form.py + build.py):
- Conforming welded-edge subdivision across shared UV/normal seams (watertight,
  zero T-junctions, strict 16-bit vertex & real-time triangle budget caps)
- Bench seat 3D piped cushion volume extrusion with compressed sitting centers,
  perimeter gathers, 4-pass Laplacian offset smoothing (frame pinned), 48-step
  orientation-preserving area backoff, and smooth geometric normal delta transfer
- Hull wing leading-edge guard & folded-skin analytical relief + welded
  hard-edge arc rounding (canopy aperture, bone seams, and decal zones pinned)
- Troop-bay rib gentle welded hard-edge rounding
- Gram-Schmidt tangent/binormal re-orthogonalization preserving handedness
- Uses vendored musl math (halo_math.h) exclusively for transcendentals.
*/

#ifndef SCENERY_PELICAN_STANDALONE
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
#define halo_sin(x) sin(x)
#define halo_cos(x) cos(x)
#define halo_exp(x) exp(x)
#endif

#include "scenery_pelican.h"

#include <float.h>
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* ---------- constants */

#define PELICAN_MAX_VERTS          56000L
#define PELICAN_DEFAULT_HULL_TRIS  18000L
#define PELICAN_DEFAULT_SEAT_TRIS  6000L
#define PELICAN_DEFAULT_BAY_TRIS   6000L
#define PELICAN_WELD_QUANT         100000.0
#define PELICAN_AREA_EPS           1e-18

/* ---------- small C89 helpers */

static void pelican_safe_free(void *ptr)
{
	if (ptr)
		free(ptr);
}

static double pelican_clamp(double x, double lo, double hi)
{
	if (x < lo)
		return lo;
	if (x > hi)
		return hi;
	return x;
}

static double pelican_smooth(double x)
{
	double t = pelican_clamp(x, 0.0, 1.0);
	return t * t * (3.0 - 2.0 * t);
}

static double pelican_sign(double x)
{
	if (x > 0.0)
		return 1.0;
	if (x < 0.0)
		return -1.0;
	return 0.0;
}

static double pelican_frac(double x)
{
	return x - floor(x);
}

static int pelican_is_finite(double v)
{
	return (v == v && v >= -DBL_MAX && v <= DBL_MAX);
}

static void pelican_normalize3(double *vx, double *vy, double *vz)
{
	double len = sqrt((*vx) * (*vx) + (*vy) * (*vy) + (*vz) * (*vz));
	if (len > 1e-12 && pelican_is_finite(len))
	{
		*vx /= len;
		*vy /= len;
		*vz /= len;
	}
}

static void pelican_fold_path(char const *src, char *dst, size_t dst_size)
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

static short pelican_dominant_bone(struct model_vertex_uncompressed const *v)
{
	if (v->node_weights[1] > v->node_weights[0])
		return v->nodes[1];
	return v->nodes[0];
}

/* Re-orthogonalize tangent and binormal against updated normal preserving handedness. */
static void pelican_reorthogonalize_tb(struct model_vertex_uncompressed *v)
{
	double nx = (double)v->normal.i;
	double ny = (double)v->normal.j;
	double nz = (double)v->normal.k;
	double tx = (double)v->tangent.i;
	double ty = (double)v->tangent.j;
	double tz = (double)v->tangent.k;
	double bx = (double)v->binormal.i;
	double by = (double)v->binormal.j;
	double bz = (double)v->binormal.k;
	double n_len, cx, cy, cz, hand, dt, ot_x, ot_y, ot_z, ot_len;
	double ob_x, ob_y, ob_z, ob_len;

	n_len = sqrt(nx * nx + ny * ny + nz * nz);
	if (n_len <= 1e-12 || !pelican_is_finite(n_len))
		return;
	nx /= n_len;
	ny /= n_len;
	nz /= n_len;

	cx = ny * tz - nz * ty;
	cy = nz * tx - nx * tz;
	cz = nx * ty - ny * tx;
	hand = (cx * bx + cy * by + cz * bz < 0.0) ? -1.0 : 1.0;

	dt = tx * nx + ty * ny + tz * nz;
	ot_x = tx - nx * dt;
	ot_y = ty - ny * dt;
	ot_z = tz - nz * dt;
	ot_len = sqrt(ot_x * ot_x + ot_y * ot_y + ot_z * ot_z);
	if (ot_len <= 1e-10)
	{
		double rx = (fabs(nx) < 0.9) ? 1.0 : 0.0;
		double ry = (fabs(nx) < 0.9) ? 0.0 : 1.0;
		double rz = 0.0;
		ot_x = ny * rz - nz * ry;
		ot_y = nz * rx - nx * rz;
		ot_z = nx * ry - ny * rx;
		ot_len = sqrt(ot_x * ot_x + ot_y * ot_y + ot_z * ot_z);
	}
	if (ot_len > 1e-12)
	{
		ot_x /= ot_len;
		ot_y /= ot_len;
		ot_z /= ot_len;
	}
	else
	{
		ot_x = 1.0;
		ot_y = 0.0;
		ot_z = 0.0;
	}

	ob_x = (ny * ot_z - nz * ot_y) * hand;
	ob_y = (nz * ot_x - nx * ot_z) * hand;
	ob_z = (nx * ot_y - ny * ot_x) * hand;
	ob_len = sqrt(ob_x * ob_x + ob_y * ob_y + ob_z * ob_z);
	if (ob_len > 1e-12)
	{
		ob_x /= ob_len;
		ob_y /= ob_len;
		ob_z /= ob_len;
	}

	v->normal.i = (real)nx;
	v->normal.j = (real)ny;
	v->normal.k = (real)nz;
	v->tangent.i = (real)ot_x;
	v->tangent.j = (real)ot_y;
	v->tangent.k = (real)ot_z;
	v->binormal.i = (real)ob_x;
	v->binormal.j = (real)ob_y;
	v->binormal.k = (real)ob_z;
}

/* ---------- 2D atlas distance helpers (512x512 UV space) */

static double pelican_seg_dist(double px, double py, double ax, double ay, double bx, double by)
{
	double bax = bx - ax;
	double bay = by - ay;
	double pax = px - ax;
	double pay = py - ay;
	double d2 = bax * bax + bay * bay;
	double h = (d2 > 1e-12) ? pelican_clamp((pax * bax + pay * bay) / d2, 0.0, 1.0) : 0.0;
	double dx = pax - bax * h;
	double dy = pay - bay * h;
	return sqrt(dx * dx + dy * dy);
}

static double pelican_rbox_dist(double px, double py, double cx, double cy, double hx, double hy, double r)
{
	double qx = fabs(px - cx) - hx + r;
	double qy = fabs(py - cy) - hy + r;
	double mx = (qx > 0.0) ? qx : 0.0;
	double my = (qy > 0.0) ? qy : 0.0;
	double qmax = (qx > qy) ? qx : qy;
	return sqrt(mx * mx + my * my) + ((qmax < 0.0) ? qmax : 0.0) - r;
}

/* Returns 1 if hull UV (x, y) in 512x512 lies in a protected zone (canopy aperture or legacy decals). */
static int pelican_hull_is_pinned_uv(double x, double y)
{
	/* Canopy glass UV aperture: x > 418, y < 168 */
	if (x > 418.0 && y < 168.0)
		return 1;
	/* Legacy MARINES / E419 decal overlay flank zone: u in [0.44..0.62], v in [0.42..0.62] */
	if (x > 224.0 && x < 318.0 && y > 214.0 && y < 318.0)
		return 1;
	return 0;
}

static double pelican_uv_atlas(double coord)
{
	if (coord >= -0.01 && coord <= 1.01)
		return pelican_clamp(coord, 0.0, 1.0) * 512.0;
	return pelican_frac(coord) * 512.0;
}

/* Distance in 512x512 UV pixels from (x, y) to nearest hull sculpted relief feature
 * (wing leading guard, wing panel fold, dorsal service recess, inspection cover, flank cuts). */
static double pelican_hull_feature_dist(double x, double y)
{
	double best = 1000.0;
	double d;

	if (x < 148.0 && y > 350.0 && y < 482.0)
	{
		d = pelican_seg_dist(x, y, 22.0, 396.0, 25.0, 412.0);
		if (d < best) best = d;
		d = pelican_seg_dist(x, y, 25.0, 412.0, 50.0, 445.0);
		if (d < best) best = d;
		d = pelican_seg_dist(x, y, 50.0, 445.0, 74.0, 475.5);
		if (d < best) best = d;
		d = pelican_seg_dist(x, y, 29.0, 411.0, 53.0, 443.0);
		if (d < best) best = d;
		d = pelican_seg_dist(x, y, 53.0, 443.0, 77.0, 474.0);
		if (d < best) best = d;
		d = pelican_seg_dist(x, y, 24.0, 366.0, 99.0, 399.0);
		if (d < best) best = d;
		d = pelican_seg_dist(x, y, 99.0, 399.0, 104.0, 413.0);
		if (d < best) best = d;
		d = pelican_seg_dist(x, y, 104.0, 413.0, 97.0, 464.0);
		if (d < best) best = d;
		d = pelican_seg_dist(x, y, 97.0, 464.0, 72.0, 476.0);
		if (d < best) best = d;
		d = fabs(pelican_rbox_dist(x, y, 43.0, 359.4, 5.5, 3.8, 0.8));
		if (d < best) best = d;
	}
	else if (x < 241.0 && y <= 62.0)
	{
		d = fabs(pelican_rbox_dist(x, y, 116.85, 5.15, 29.45, 5.05, 1.0));
		if (d < best) best = d;
		d = fabs(y - 24.0);
		if (d < best) best = d;
		d = fabs(x - 97.0);
		if (d < best) best = d;
		d = fabs(x - 172.5);
		if (d < best) best = d;
		d = fabs(sqrt((x - 122.6) * (x - 122.6) + (y - 34.5) * (y - 34.5)) - 3.28);
		if (d < best) best = d;
	}
	else if (y > 184.0 && y < 336.0 && x < 390.0 && !pelican_hull_is_pinned_uv(x, y))
	{
		d = pelican_seg_dist(x, y, 24.0, 310.0, 239.0, 310.0);
		if (d < best) best = d;
		d = pelican_seg_dist(x, y, 118.0, 239.0, 246.0, 207.0);
		if (d < best) best = d;
		d = pelican_seg_dist(x, y, 136.0, 263.0, 252.0, 229.0);
		if (d < best) best = d;
		d = fabs(pelican_rbox_dist(x, y, 117.0, 283.0, 14.0, 18.0, 2.0));
		if (d < best) best = d;
		d = fabs(pelican_rbox_dist(x, y, 251.4, 253.0, 10.1, 3.8, 2.9));
		if (d < best) best = d;
	}
	return best;
}

/* Analytical skin height field matching r6/build.py + form.py:80-88 (in normalized units ~[-1.36, 0.72]). */
static double pelican_hull_relief_height(double x, double y)
{
	double h = 0.0;

	if (pelican_hull_is_pinned_uv(x, y))
		return 0.0;

	if (x < 148.0 && y > 350.0 && y < 482.0)
	{
		double d_guard, d_inner, d_cut, d_vent, g_lip, g_groove, g_cut;

		/* Tapered fold in leading guard with inner return groove (build.py:206-212) */
		d_guard = pelican_seg_dist(x, y, 28.0, 412.0, 52.0, 444.0);
		{
			double d2 = pelican_seg_dist(x, y, 52.0, 444.0, 75.0, 471.0);
			if (d2 < d_guard) d_guard = d2;
		}
		d_inner = pelican_seg_dist(x, y, 26.0, 396.0, 29.0, 411.0);
		{
			double d2 = pelican_seg_dist(x, y, 29.0, 411.0, 53.0, 443.0);
			double d3 = pelican_seg_dist(x, y, 53.0, 443.0, 76.0, 473.0);
			if (d2 < d_inner) d_inner = d2;
			if (d3 < d_inner) d_inner = d3;
		}
		g_lip = halo_exp(-((d_guard / 1.9) * (d_guard / 1.9)));
		g_groove = halo_exp(-((d_inner / 0.85) * (d_inner / 0.85)));
		h += 0.54 * g_lip - 0.68 * g_groove;

		/* Wing upper panel perimeter cut (build.py:204-205) */
		d_cut = pelican_seg_dist(x, y, 38.0, 389.0, 99.0, 399.0);
		{
			double d2 = pelican_seg_dist(x, y, 99.0, 399.0, 104.0, 412.0);
			double d3 = pelican_seg_dist(x, y, 104.0, 412.0, 97.0, 464.0);
			double d4 = pelican_seg_dist(x, y, 97.0, 464.0, 76.0, 477.0);
			if (d2 < d_cut) d_cut = d2;
			if (d3 < d_cut) d_cut = d3;
			if (d4 < d_cut) d_cut = d4;
		}
		g_cut = halo_exp(-((d_cut / 0.90) * (d_cut / 0.90)));
		h -= 0.92 * g_cut;

		/* Wing-root 3 intake vent slots (build.py:189-193) */
		if (x > 34.0 && x < 52.0 && y > 352.0 && y < 367.0)
		{
			double vx = 39.0 + pelican_clamp(floor((x - 39.0) * 0.25 + 0.5), 0.0, 2.0) * 4.0;
			d_vent = pelican_rbox_dist(x, y, vx, 359.4, 1.25, 3.6, 0.7);
			if (d_vent < 0.8)
				h -= 0.95 * pelican_smooth((0.8 - d_vent) / 1.4);
		}
	}
	else if (x < 241.0 && y <= 62.0)
	{
		double d_spine = pelican_rbox_dist(x, y, 116.85, 5.15, 29.45, 5.05, 1.0);
		double d_cap = pelican_rbox_dist(x, y, 100.65, 3.45, 6.05, 3.35, 0.52);
		double d_latch = sqrt((x - 122.6) * (x - 122.6) + (y - 34.5) * (y - 34.5));
		double d_join = fabs(y - 24.0);
		double d_c1 = (y > 23.0 && y < 60.0) ? fabs(x - 97.0) : 100.0;
		double d_c2 = (y > 23.0 && y < 60.0) ? fabs(x - 172.5) : 100.0;
		if (d_c1 < d_join) d_join = d_c1;
		if (d_c2 < d_join) d_join = d_c2;

		if (d_spine < 2.5)
		{
			double inside_s = pelican_smooth((-d_spine) / 1.2);
			double lip_s = halo_exp(-((d_spine - 1.08) / 0.55) * ((d_spine - 1.08) / 0.55));
			h += -0.43 * inside_s + 0.32 * lip_s;
		}
		if (d_cap < 1.5)
			h += 0.38 * pelican_smooth((-d_cap + 0.5) / 1.0);
		if (d_latch < 4.5)
		{
			h -= 0.51 * pelican_smooth((3.28 - d_latch) / 1.0);
			h += 0.35 * pelican_smooth((1.44 - d_latch) / 0.7);
		}
		if (d_join < 2.2)
			h -= 0.65 * halo_exp(-((d_join / 0.75) * (d_join / 0.75)));
	}
	else if (y > 184.0 && y < 336.0 && x < 390.0)
	{
		double d_seam = pelican_seg_dist(x, y, 24.0, 310.0, 239.0, 310.0);
		double d2 = pelican_seg_dist(x, y, 118.0, 239.0, 246.0, 207.0);
		double d3 = pelican_seg_dist(x, y, 136.0, 263.0, 252.0, 229.0);
		double d_cov = pelican_rbox_dist(x, y, 251.4, 253.0, 10.1, 3.8, 2.9);
		if (d2 < d_seam) d_seam = d2;
		if (d3 < d_seam) d_seam = d3;
		if (d_seam < 2.0)
			h -= 0.68 * halo_exp(-((d_seam / 0.80) * (d_seam / 0.80)));
		if (d_cov < 2.0)
		{
			double cov_in = pelican_smooth((-d_cov) / 1.0);
			double cov_lip = halo_exp(-((d_cov - 0.72) / 0.45) * ((d_cov - 0.72) / 0.45));
			h += -0.37 * cov_in + 0.28 * cov_lip;
		}
	}

	return h;
}

/* ---------- O(N) weld builder keyed by (quantized position, dominant bone) */

struct pelican_weld_entry
{
	long qx, qy, qz;
	short bone;
	long weld_id;
};

static unsigned long pelican_hash_weld(long qx, long qy, long qz, short bone)
{
	unsigned long h = (unsigned long)qx * 2654435761UL;
	h ^= (unsigned long)qy * 2246822519UL;
	h ^= (unsigned long)qz * 3266489917UL;
	h ^= (unsigned long)(unsigned short)bone * 668265263UL;
	h ^= (h >> 16);
	h *= 2246822519UL;
	h ^= (h >> 13);
	return h;
}

static long pelican_build_welds(
	struct model_vertex_uncompressed const *verts,
	long vcount,
	long *vert_weld)
{
	unsigned long cap = 16;
	unsigned long mask;
	struct pelican_weld_entry *table;
	long i, weld_count = 0;

	while (cap < (unsigned long)vcount * 3UL)
		cap <<= 1;
	mask = cap - 1UL;
	table = (struct pelican_weld_entry *)malloc((size_t)cap * sizeof(*table));
	if (!table)
		return -1;
	for (i = 0; i < (long)cap; i++)
		table[i].weld_id = -1;

	for (i = 0; i < vcount; i++)
	{
		long qx = (long)floor((double)verts[i].position.x * PELICAN_WELD_QUANT + 0.5);
		long qy = (long)floor((double)verts[i].position.y * PELICAN_WELD_QUANT + 0.5);
		long qz = (long)floor((double)verts[i].position.z * PELICAN_WELD_QUANT + 0.5);
		short bone = pelican_dominant_bone(&verts[i]);
		unsigned long slot = pelican_hash_weld(qx, qy, qz, bone) & mask;

		for (;;)
		{
			if (table[slot].weld_id < 0)
			{
				table[slot].qx = qx;
				table[slot].qy = qy;
				table[slot].qz = qz;
				table[slot].bone = bone;
				table[slot].weld_id = weld_count;
				vert_weld[i] = weld_count++;
				break;
			}
			if (table[slot].qx == qx && table[slot].qy == qy &&
				table[slot].qz == qz && table[slot].bone == bone)
			{
				vert_weld[i] = table[slot].weld_id;
				break;
			}
			slot = (slot + 1UL) & mask;
		}
	}

	free(table);
	return weld_count;
}

/* ---------- O(E) undirected edge hash set / map */

struct pelican_edge_entry
{
	long a;
	long b;
	long val;
};

static unsigned long pelican_hash_edge(long a, long b)
{
	unsigned long h = (unsigned long)a * 2654435761UL ^ ((unsigned long)b * 2246822519UL);
	h ^= (h >> 16);
	h *= 3266489917UL;
	h ^= (h >> 15);
	return h;
}

static long pelican_edge_lookup(struct pelican_edge_entry const *tab, unsigned long mask, long a, long b)
{
	long lo = (a < b) ? a : b;
	long hi = (a < b) ? b : a;
	unsigned long slot = pelican_hash_edge(lo, hi) & mask;

	for (;;)
	{
		if (tab[slot].a < 0)
			return -1;
		if (tab[slot].a == lo && tab[slot].b == hi)
			return tab[slot].val;
		slot = (slot + 1UL) & mask;
	}
}

static long pelican_edge_insert_or_inc(struct pelican_edge_entry *tab, unsigned long mask, long a, long b, long init_val, int inc_mode)
{
	long lo = (a < b) ? a : b;
	long hi = (a < b) ? b : a;
	unsigned long slot = pelican_hash_edge(lo, hi) & mask;

	for (;;)
	{
		if (tab[slot].a < 0)
		{
			tab[slot].a = lo;
			tab[slot].b = hi;
			tab[slot].val = init_val;
			return init_val;
		}
		if (tab[slot].a == lo && tab[slot].b == hi)
		{
			if (inc_mode)
				tab[slot].val++;
			return tab[slot].val;
		}
		slot = (slot + 1UL) & mask;
	}
}

/* ---------- Midpoint vertex interpolation preserving skinning */

static void pelican_interp_vert(
	struct model_vertex_uncompressed const *va,
	struct model_vertex_uncompressed const *vb,
	struct model_vertex_uncompressed *out)
{
	double nx, ny, nz;

	out->position.x = (real)(0.5 * ((double)va->position.x + (double)vb->position.x));
	out->position.y = (real)(0.5 * ((double)va->position.y + (double)vb->position.y));
	out->position.z = (real)(0.5 * ((double)va->position.z + (double)vb->position.z));

	nx = 0.5 * ((double)va->normal.i + (double)vb->normal.i);
	ny = 0.5 * ((double)va->normal.j + (double)vb->normal.j);
	nz = 0.5 * ((double)va->normal.k + (double)vb->normal.k);
	pelican_normalize3(&nx, &ny, &nz);
	out->normal.i = (real)nx;
	out->normal.j = (real)ny;
	out->normal.k = (real)nz;

	out->tangent.i = (real)(0.5 * ((double)va->tangent.i + (double)vb->tangent.i));
	out->tangent.j = (real)(0.5 * ((double)va->tangent.j + (double)vb->tangent.j));
	out->tangent.k = (real)(0.5 * ((double)va->tangent.k + (double)vb->tangent.k));
	out->binormal.i = (real)(0.5 * ((double)va->binormal.i + (double)vb->binormal.i));
	out->binormal.j = (real)(0.5 * ((double)va->binormal.j + (double)vb->binormal.j));
	out->binormal.k = (real)(0.5 * ((double)va->binormal.k + (double)vb->binormal.k));

	out->texcoord.x = (real)(0.5 * ((double)va->texcoord.x + (double)vb->texcoord.x));
	out->texcoord.y = (real)(0.5 * ((double)va->texcoord.y + (double)vb->texcoord.y));

	if (va->nodes[0] == vb->nodes[0] && va->nodes[1] == vb->nodes[1])
	{
		out->nodes[0] = va->nodes[0];
		out->nodes[1] = va->nodes[1];
		out->node_weights[0] = (real)(0.5 * ((double)va->node_weights[0] + (double)vb->node_weights[0]));
		out->node_weights[1] = (real)(0.5 * ((double)va->node_weights[1] + (double)vb->node_weights[1]));
	}
	else if (va->nodes[0] == vb->nodes[1] && va->nodes[1] == vb->nodes[0])
	{
		out->nodes[0] = va->nodes[0];
		out->nodes[1] = va->nodes[1];
		out->node_weights[0] = (real)(0.5 * ((double)va->node_weights[0] + (double)vb->node_weights[1]));
		out->node_weights[1] = (real)(0.5 * ((double)va->node_weights[1] + (double)vb->node_weights[0]));
	}
	else
	{
		/* Keep dominant bone intact on bone-boundary edges */
		out->nodes[0] = va->nodes[0];
		out->nodes[1] = va->nodes[1];
		out->node_weights[0] = va->node_weights[0];
		out->node_weights[1] = va->node_weights[1];
	}
	pelican_reorthogonalize_tb(out);
}

/* ---------- Conforming welded-edge subdivision pass (r6/form.py::subdivide) */

static int pelican_subdivide_pass(
	struct model_vertex_uncompressed **p_verts,
	long *p_vcount,
	unsigned short **p_tris,
	long *p_tcount,
	int part_role,
	long max_tris)
{
	struct model_vertex_uncompressed *verts = *p_verts;
	unsigned short *tris = *p_tris;
	long vcount = *p_vcount;
	long tcount = *p_tcount;
	long *vert_weld = NULL;
	struct pelican_edge_entry *split_set = NULL;
	struct pelican_edge_entry *mid_map = NULL;
	unsigned char *tri_mask = NULL;
	struct model_vertex_uncompressed *new_verts = NULL;
	unsigned short *new_tris = NULL;
	unsigned long set_cap = 16, set_mask, mid_cap = 16, mid_mask;
	long weld_count, t, i, est_tris = 0, est_new_edges = 0;
	long out_vcount, out_tcount;
	int changed = 0;

	vert_weld = (long *)malloc((size_t)vcount * sizeof(long));
	tri_mask = (unsigned char *)malloc((size_t)tcount * sizeof(unsigned char));
	if (!vert_weld || !tri_mask)
		goto cleanup;

	weld_count = pelican_build_welds(verts, vcount, vert_weld);
	if (weld_count <= 0)
		goto cleanup;

	while (set_cap < (unsigned long)tcount * 6UL)
		set_cap <<= 1;
	set_mask = set_cap - 1UL;
	split_set = (struct pelican_edge_entry *)malloc((size_t)set_cap * sizeof(*split_set));
	if (!split_set)
		goto cleanup;
	for (i = 0; i < (long)set_cap; i++)
		split_set[i].a = -1;

	/* Step 1: mark welded edges that meet the part's subdivision criteria */
	for (t = 0; t < tcount; t++)
	{
		unsigned short idx[3];
		int e;

		idx[0] = tris[t * 3 + 0];
		idx[1] = tris[t * 3 + 1];
		idx[2] = tris[t * 3 + 2];

		for (e = 0; e < 3; e++)
		{
			unsigned short ia = idx[e];
			unsigned short ib = idx[(e + 1) % 3];
			double ua = pelican_uv_atlas((double)verts[ia].texcoord.x);
			double va = pelican_uv_atlas((double)verts[ia].texcoord.y);
			double ub = pelican_uv_atlas((double)verts[ib].texcoord.x);
			double vb = pelican_uv_atlas((double)verts[ib].texcoord.y);
			double mx = 0.5 * (ua + ub);
			double my = 0.5 * (va + vb);
			double du = ub - ua;
			double dv = vb - va;
			double size = sqrt(du * du + dv * dv);
			int want = 0;

			if (part_role == SCENERY_PELICAN_PART_BAY_SEAT_NET)
			{
				if (mx > 16.0 && mx < 94.0 && my > 141.0 && my < 245.0 && size > 4.2)
					want = 1;
			}
			else if (part_role == SCENERY_PELICAN_PART_HULL)
			{
				if (!pelican_hull_is_pinned_uv(mx, my))
				{
					int wing = (mx < 148.0 && my > 350.0 && my < 482.0);
					int deck = (mx < 241.0 && my <= 62.0);
					int side = (my > 184.0 && my < 336.0 && mx < 390.0);
					if (wing || deck || side)
					{
						double limit = wing ? 2.4 : (deck ? 3.2 : 4.8);
						if (size > limit)
						{
							double fdist = pelican_hull_feature_dist(mx, my);
							if (fdist < 0.65 * size + 1.2)
								want = 1;
						}
					}
				}
			}

			if (want)
			{
				pelican_edge_insert_or_inc(split_set, set_mask, vert_weld[ia], vert_weld[ib], 1L, 0);
				changed = 1;
			}
		}
	}

	if (!changed)
		goto cleanup;

	/* Step 2: compute conforming split pattern per triangle and check budgets */
	for (t = 0; t < tcount; t++)
	{
		unsigned short i0 = tris[t * 3 + 0];
		unsigned short i1 = tris[t * 3 + 1];
		unsigned short i2 = tris[t * 3 + 2];
		unsigned char m = 0;
		int cnt = 0;

		if (pelican_edge_lookup(split_set, set_mask, vert_weld[i0], vert_weld[i1]) >= 0) { m |= 1; cnt++; }
		if (pelican_edge_lookup(split_set, set_mask, vert_weld[i1], vert_weld[i2]) >= 0) { m |= 2; cnt++; }
		if (pelican_edge_lookup(split_set, set_mask, vert_weld[i2], vert_weld[i0]) >= 0) { m |= 4; cnt++; }
		tri_mask[t] = m;
		est_tris += (cnt == 0) ? 1L : ((cnt == 1) ? 2L : ((cnt == 2) ? 3L : 4L));
		est_new_edges += cnt;
	}

	if (est_tris <= tcount || est_tris > max_tris || vcount + est_new_edges >= PELICAN_MAX_VERTS)
	{
		changed = 0;
		goto cleanup;
	}

	while (mid_cap < (unsigned long)(est_new_edges * 3L + 32L))
		mid_cap <<= 1;
	mid_mask = mid_cap - 1UL;
	mid_map = (struct pelican_edge_entry *)malloc((size_t)mid_cap * sizeof(*mid_map));
	new_verts = (struct model_vertex_uncompressed *)malloc((size_t)(vcount + est_new_edges + 16L) * sizeof(*new_verts));
	new_tris = (unsigned short *)malloc((size_t)(est_tris * 3L) * sizeof(unsigned short));
	if (!mid_map || !new_verts || !new_tris)
	{
		changed = 0;
		goto cleanup;
	}
	for (i = 0; i < (long)mid_cap; i++)
		mid_map[i].a = -1;

	memcpy(new_verts, verts, (size_t)vcount * sizeof(*verts));
	out_vcount = vcount;
	out_tcount = 0;

	/* Step 3: emit conforming child triangles matching r6/form.py patterns */
	for (t = 0; t < tcount; t++)
	{
		unsigned short c[6];
		unsigned char m = tri_mask[t];

		c[0] = tris[t * 3 + 0];
		c[1] = tris[t * 3 + 1];
		c[2] = tris[t * 3 + 2];
		c[3] = 0;
		c[4] = 0;
		c[5] = 0;

		if (m == 0)
		{
			new_tris[out_tcount * 3 + 0] = c[0];
			new_tris[out_tcount * 3 + 1] = c[1];
			new_tris[out_tcount * 3 + 2] = c[2];
			out_tcount++;
			continue;
		}

		{
			int e;
			for (e = 0; e < 3; e++)
			{
				if (m & (1 << e))
				{
					unsigned short va = c[e];
					unsigned short vb = c[(e + 1) % 3];
					long mid = pelican_edge_lookup(mid_map, mid_mask, (long)va, (long)vb);
					if (mid < 0)
					{
						mid = out_vcount++;
						pelican_interp_vert(&verts[va], &verts[vb], &new_verts[mid]);
						pelican_edge_insert_or_inc(mid_map, mid_mask, (long)va, (long)vb, mid, 0);
					}
					c[3 + e] = (unsigned short)mid;
				}
			}
		}

		/* Watertight split patterns preserving original winding (form.py:52-54) */
		if (m == 1)
		{
			new_tris[out_tcount * 3 + 0] = c[0]; new_tris[out_tcount * 3 + 1] = c[3]; new_tris[out_tcount * 3 + 2] = c[2]; out_tcount++;
			new_tris[out_tcount * 3 + 0] = c[3]; new_tris[out_tcount * 3 + 1] = c[1]; new_tris[out_tcount * 3 + 2] = c[2]; out_tcount++;
		}
		else if (m == 2)
		{
			new_tris[out_tcount * 3 + 0] = c[1]; new_tris[out_tcount * 3 + 1] = c[4]; new_tris[out_tcount * 3 + 2] = c[0]; out_tcount++;
			new_tris[out_tcount * 3 + 0] = c[4]; new_tris[out_tcount * 3 + 1] = c[2]; new_tris[out_tcount * 3 + 2] = c[0]; out_tcount++;
		}
		else if (m == 4)
		{
			new_tris[out_tcount * 3 + 0] = c[2]; new_tris[out_tcount * 3 + 1] = c[5]; new_tris[out_tcount * 3 + 2] = c[1]; out_tcount++;
			new_tris[out_tcount * 3 + 0] = c[5]; new_tris[out_tcount * 3 + 1] = c[0]; new_tris[out_tcount * 3 + 2] = c[1]; out_tcount++;
		}
		else if (m == 3)
		{
			new_tris[out_tcount * 3 + 0] = c[3]; new_tris[out_tcount * 3 + 1] = c[1]; new_tris[out_tcount * 3 + 2] = c[4]; out_tcount++;
			new_tris[out_tcount * 3 + 0] = c[0]; new_tris[out_tcount * 3 + 1] = c[3]; new_tris[out_tcount * 3 + 2] = c[4]; out_tcount++;
			new_tris[out_tcount * 3 + 0] = c[0]; new_tris[out_tcount * 3 + 1] = c[4]; new_tris[out_tcount * 3 + 2] = c[2]; out_tcount++;
		}
		else if (m == 6)
		{
			new_tris[out_tcount * 3 + 0] = c[4]; new_tris[out_tcount * 3 + 1] = c[2]; new_tris[out_tcount * 3 + 2] = c[5]; out_tcount++;
			new_tris[out_tcount * 3 + 0] = c[1]; new_tris[out_tcount * 3 + 1] = c[4]; new_tris[out_tcount * 3 + 2] = c[5]; out_tcount++;
			new_tris[out_tcount * 3 + 0] = c[1]; new_tris[out_tcount * 3 + 1] = c[5]; new_tris[out_tcount * 3 + 2] = c[0]; out_tcount++;
		}
		else if (m == 5)
		{
			new_tris[out_tcount * 3 + 0] = c[5]; new_tris[out_tcount * 3 + 1] = c[0]; new_tris[out_tcount * 3 + 2] = c[3]; out_tcount++;
			new_tris[out_tcount * 3 + 0] = c[2]; new_tris[out_tcount * 3 + 1] = c[5]; new_tris[out_tcount * 3 + 2] = c[3]; out_tcount++;
			new_tris[out_tcount * 3 + 0] = c[2]; new_tris[out_tcount * 3 + 1] = c[3]; new_tris[out_tcount * 3 + 2] = c[1]; out_tcount++;
		}
		else /* m == 7 */
		{
			new_tris[out_tcount * 3 + 0] = c[0]; new_tris[out_tcount * 3 + 1] = c[3]; new_tris[out_tcount * 3 + 2] = c[5]; out_tcount++;
			new_tris[out_tcount * 3 + 0] = c[3]; new_tris[out_tcount * 3 + 1] = c[1]; new_tris[out_tcount * 3 + 2] = c[4]; out_tcount++;
			new_tris[out_tcount * 3 + 0] = c[5]; new_tris[out_tcount * 3 + 1] = c[4]; new_tris[out_tcount * 3 + 2] = c[2]; out_tcount++;
			new_tris[out_tcount * 3 + 0] = c[3]; new_tris[out_tcount * 3 + 1] = c[4]; new_tris[out_tcount * 3 + 2] = c[5]; out_tcount++;
		}
	}

	free(verts);
	free(tris);
	*p_verts = new_verts;
	*p_vcount = out_vcount;
	*p_tris = new_tris;
	*p_tcount = out_tcount;
	new_verts = NULL;
	new_tris = NULL;

cleanup:
	pelican_safe_free(vert_weld);
	pelican_safe_free(split_set);
	pelican_safe_free(mid_map);
	pelican_safe_free(tri_mask);
	pelican_safe_free(new_verts);
	pelican_safe_free(new_tris);
	return changed;
}

/* ---------- Welded displacement + backoff + smooth geometric normal transfer */

static int pelican_apply_displacement_and_normals(
	struct model_vertex_uncompressed *verts,
	long vcount,
	unsigned short const *tris,
	long tcount,
	long const *vert_weld,
	long weld_count,
	double *step_xyz,
	double area_ratio_min,
	double backoff_factor)
{
	double *orig_pos = NULL;
	double *old_area = NULL;
	double *tri_sign = NULL;
	double *old_wn = NULL;
	double *new_wn = NULL;
	unsigned char *bad_weld = NULL;
	long i, t, iter;
	int ok = 0;

	orig_pos = (double *)malloc((size_t)(vcount * 3L) * sizeof(double));
	old_area = (double *)malloc((size_t)(tcount * 3L) * sizeof(double));
	tri_sign = (double *)malloc((size_t)tcount * sizeof(double));
	old_wn = (double *)calloc((size_t)(weld_count * 3L), sizeof(double));
	new_wn = (double *)calloc((size_t)(weld_count * 3L), sizeof(double));
	bad_weld = (unsigned char *)malloc((size_t)weld_count * sizeof(unsigned char));
	if (!orig_pos || !old_area || !tri_sign || !old_wn || !new_wn || !bad_weld)
		goto cleanup;

	for (i = 0; i < vcount; i++)
	{
		orig_pos[i * 3 + 0] = (double)verts[i].position.x;
		orig_pos[i * 3 + 1] = (double)verts[i].position.y;
		orig_pos[i * 3 + 2] = (double)verts[i].position.z;
	}

	for (t = 0; t < tcount; t++)
	{
		unsigned short i0 = tris[t * 3 + 0];
		unsigned short i1 = tris[t * 3 + 1];
		unsigned short i2 = tris[t * 3 + 2];
		double e1x = orig_pos[i1 * 3 + 0] - orig_pos[i0 * 3 + 0];
		double e1y = orig_pos[i1 * 3 + 1] - orig_pos[i0 * 3 + 1];
		double e1z = orig_pos[i1 * 3 + 2] - orig_pos[i0 * 3 + 2];
		double e2x = orig_pos[i2 * 3 + 0] - orig_pos[i0 * 3 + 0];
		double e2y = orig_pos[i2 * 3 + 1] - orig_pos[i0 * 3 + 1];
		double e2z = orig_pos[i2 * 3 + 2] - orig_pos[i0 * 3 + 2];
		double ax = e1y * e2z - e1z * e2y;
		double ay = e1z * e2x - e1x * e2z;
		double az = e1x * e2y - e1y * e2x;
		double anx = (double)verts[i0].normal.i + (double)verts[i1].normal.i + (double)verts[i2].normal.i;
		double any = (double)verts[i0].normal.j + (double)verts[i1].normal.j + (double)verts[i2].normal.j;
		double anz = (double)verts[i0].normal.k + (double)verts[i1].normal.k + (double)verts[i2].normal.k;
		double s = (ax * anx + ay * any + az * anz < 0.0) ? -1.0 : 1.0;

		old_area[t * 3 + 0] = ax;
		old_area[t * 3 + 1] = ay;
		old_area[t * 3 + 2] = az;
		tri_sign[t] = s;

		{
			long w0 = vert_weld[i0], w1 = vert_weld[i1], w2 = vert_weld[i2];
			old_wn[w0 * 3 + 0] += ax * s; old_wn[w0 * 3 + 1] += ay * s; old_wn[w0 * 3 + 2] += az * s;
			old_wn[w1 * 3 + 0] += ax * s; old_wn[w1 * 3 + 1] += ay * s; old_wn[w1 * 3 + 2] += az * s;
			old_wn[w2 * 3 + 0] += ax * s; old_wn[w2 * 3 + 1] += ay * s; old_wn[w2 * 3 + 2] += az * s;
		}
	}

	/* 48-step orientation-preserving triangle area backoff (r6/form.py:126-132) */
	for (iter = 0; iter < 48; iter++)
	{
		int any_bad = 0;
		memset(bad_weld, 0, (size_t)weld_count);

		for (t = 0; t < tcount; t++)
		{
			unsigned short i0 = tris[t * 3 + 0];
			unsigned short i1 = tris[t * 3 + 1];
			unsigned short i2 = tris[t * 3 + 2];
			long w0 = vert_weld[i0], w1 = vert_weld[i1], w2 = vert_weld[i2];
			double p0x = orig_pos[i0 * 3 + 0] + step_xyz[w0 * 3 + 0];
			double p0y = orig_pos[i0 * 3 + 1] + step_xyz[w0 * 3 + 1];
			double p0z = orig_pos[i0 * 3 + 2] + step_xyz[w0 * 3 + 2];
			double p1x = orig_pos[i1 * 3 + 0] + step_xyz[w1 * 3 + 0];
			double p1y = orig_pos[i1 * 3 + 1] + step_xyz[w1 * 3 + 1];
			double p1z = orig_pos[i1 * 3 + 2] + step_xyz[w1 * 3 + 2];
			double p2x = orig_pos[i2 * 3 + 0] + step_xyz[w2 * 3 + 0];
			double p2y = orig_pos[i2 * 3 + 1] + step_xyz[w2 * 3 + 1];
			double p2z = orig_pos[i2 * 3 + 2] + step_xyz[w2 * 3 + 2];
			double e1x = p1x - p0x, e1y = p1y - p0y, e1z = p1z - p0z;
			double e2x = p2x - p0x, e2y = p2y - p0y, e2z = p2z - p0z;
			double nax = e1y * e2z - e1z * e2y;
			double nay = e1z * e2x - e1x * e2z;
			double naz = e1x * e2y - e1y * e2x;
			double oax = old_area[t * 3 + 0];
			double oay = old_area[t * 3 + 1];
			double oaz = old_area[t * 3 + 2];
			double old2 = oax * oax + oay * oay + oaz * oaz;
			double dot_a = oax * nax + oay * nay + oaz * naz;

			if (old2 > PELICAN_AREA_EPS && dot_a < area_ratio_min * old2)
			{
				bad_weld[w0] = 1;
				bad_weld[w1] = 1;
				bad_weld[w2] = 1;
				any_bad = 1;
			}
		}

		if (!any_bad)
			break;

		for (i = 0; i < weld_count; i++)
		{
			if (bad_weld[i])
			{
				step_xyz[i * 3 + 0] *= backoff_factor;
				step_xyz[i * 3 + 1] *= backoff_factor;
				step_xyz[i * 3 + 2] *= backoff_factor;
			}
		}
	}

	/* Commit displaced positions */
	for (i = 0; i < vcount; i++)
	{
		long w = vert_weld[i];
		verts[i].position.x = (real)(orig_pos[i * 3 + 0] + step_xyz[w * 3 + 0]);
		verts[i].position.y = (real)(orig_pos[i * 3 + 1] + step_xyz[w * 3 + 1]);
		verts[i].position.z = (real)(orig_pos[i * 3 + 2] + step_xyz[w * 3 + 2]);
	}

	/* Accumulate post-displacement welded face normals */
	for (t = 0; t < tcount; t++)
	{
		unsigned short i0 = tris[t * 3 + 0];
		unsigned short i1 = tris[t * 3 + 1];
		unsigned short i2 = tris[t * 3 + 2];
		double e1x = (double)verts[i1].position.x - (double)verts[i0].position.x;
		double e1y = (double)verts[i1].position.y - (double)verts[i0].position.y;
		double e1z = (double)verts[i1].position.z - (double)verts[i0].position.z;
		double e2x = (double)verts[i2].position.x - (double)verts[i0].position.x;
		double e2y = (double)verts[i2].position.y - (double)verts[i0].position.y;
		double e2z = (double)verts[i2].position.z - (double)verts[i0].position.z;
		double ax = (e1y * e2z - e1z * e2y) * tri_sign[t];
		double ay = (e1z * e2x - e1x * e2z) * tri_sign[t];
		double az = (e1x * e2y - e1y * e2x) * tri_sign[t];
		long w0 = vert_weld[i0], w1 = vert_weld[i1], w2 = vert_weld[i2];

		new_wn[w0 * 3 + 0] += ax; new_wn[w0 * 3 + 1] += ay; new_wn[w0 * 3 + 2] += az;
		new_wn[w1 * 3 + 0] += ax; new_wn[w1 * 3 + 1] += ay; new_wn[w1 * 3 + 2] += az;
		new_wn[w2 * 3 + 0] += ax; new_wn[w2 * 3 + 1] += ay; new_wn[w2 * 3 + 2] += az;
	}

	for (i = 0; i < weld_count; i++)
	{
		pelican_normalize3(&old_wn[i * 3 + 0], &old_wn[i * 3 + 1], &old_wn[i * 3 + 2]);
		pelican_normalize3(&new_wn[i * 3 + 0], &new_wn[i * 3 + 1], &new_wn[i * 3 + 2]);
	}

	/* Transfer geometric normal delta onto smooth original normals (r6/form.py:138-140) */
	for (i = 0; i < vcount; i++)
	{
		long w = vert_weld[i];
		double sx = new_wn[w * 3 + 0] - old_wn[w * 3 + 0];
		double sy = new_wn[w * 3 + 1] - old_wn[w * 3 + 1];
		double sz = new_wn[w * 3 + 2] - old_wn[w * 3 + 2];
		double slen = sqrt(sx * sx + sy * sy + sz * sz);
		double scale = (slen > 0.86) ? (0.86 / slen) : 1.0;
		double nx = (double)verts[i].normal.i + sx * scale;
		double ny = (double)verts[i].normal.j + sy * scale;
		double nz = (double)verts[i].normal.k + sz * scale;

		pelican_normalize3(&nx, &ny, &nz);
		verts[i].normal.i = (real)nx;
		verts[i].normal.j = (real)ny;
		verts[i].normal.k = (real)nz;
		pelican_reorthogonalize_tb(&verts[i]);
	}

	ok = 1;

cleanup:
	pelican_safe_free(orig_pos);
	pelican_safe_free(old_area);
	pelican_safe_free(tri_sign);
	pelican_safe_free(old_wn);
	pelican_safe_free(new_wn);
	pelican_safe_free(bad_weld);
	return ok;
}

/* ---------- Welded hard-edge arc rounding (r6/build.py:366-391) */

static int pelican_add_edge_rounding(
	struct model_vertex_uncompressed const *verts,
	long vcount,
	unsigned short const *tris,
	long tcount,
	long const *vert_weld,
	long weld_count,
	unsigned char const *pinned_weld,
	double max_bend,
	double strength,
	double *step_xyz)
{
	unsigned long ecap = 16, emask;
	struct pelican_edge_entry *ecounts = NULL;
	double *wpos = NULL;
	long *wcnt = NULL;
	long *wface_cnt = NULL;
	double *wmid = NULL;
	long *wdeg = NULL;
	double *wavg_n = NULL;
	unsigned char *open_weld = NULL;
	long i, t;
	int ok = 0;

	while (ecap < (unsigned long)tcount * 6UL)
		ecap <<= 1;
	emask = ecap - 1UL;
	ecounts = (struct pelican_edge_entry *)malloc((size_t)ecap * sizeof(*ecounts));
	wpos = (double *)calloc((size_t)(weld_count * 3L), sizeof(double));
	wcnt = (long *)calloc((size_t)weld_count, sizeof(long));
	wface_cnt = (long *)calloc((size_t)weld_count, sizeof(long));
	wmid = (double *)calloc((size_t)(weld_count * 3L), sizeof(double));
	wdeg = (long *)calloc((size_t)weld_count, sizeof(long));
	wavg_n = (double *)calloc((size_t)(weld_count * 3L), sizeof(double));
	open_weld = (unsigned char *)calloc((size_t)weld_count, sizeof(unsigned char));
	if (!ecounts || !wpos || !wcnt || !wface_cnt || !wmid || !wdeg || !wavg_n || !open_weld)
		goto cleanup;

	for (i = 0; i < (long)ecap; i++)
		ecounts[i].a = -1;

	for (i = 0; i < vcount; i++)
	{
		long w = vert_weld[i];
		wpos[w * 3 + 0] += (double)verts[i].position.x;
		wpos[w * 3 + 1] += (double)verts[i].position.y;
		wpos[w * 3 + 2] += (double)verts[i].position.z;
		wcnt[w]++;
	}
	for (i = 0; i < weld_count; i++)
	{
		if (wcnt[i] > 0)
		{
			wpos[i * 3 + 0] /= (double)wcnt[i];
			wpos[i * 3 + 1] /= (double)wcnt[i];
			wpos[i * 3 + 2] /= (double)wcnt[i];
		}
	}

	/* Count incident triangles per welded edge and accumulate unit face normals */
	for (t = 0; t < tcount; t++)
	{
		unsigned short i0 = tris[t * 3 + 0];
		unsigned short i1 = tris[t * 3 + 1];
		unsigned short i2 = tris[t * 3 + 2];
		long w0 = vert_weld[i0], w1 = vert_weld[i1], w2 = vert_weld[i2];
		double e1x = (double)verts[i1].position.x - (double)verts[i0].position.x;
		double e1y = (double)verts[i1].position.y - (double)verts[i0].position.y;
		double e1z = (double)verts[i1].position.z - (double)verts[i0].position.z;
		double e2x = (double)verts[i2].position.x - (double)verts[i0].position.x;
		double e2y = (double)verts[i2].position.y - (double)verts[i0].position.y;
		double e2z = (double)verts[i2].position.z - (double)verts[i0].position.z;
		double fx = e1y * e2z - e1z * e2y;
		double fy = e1z * e2x - e1x * e2z;
		double fz = e1x * e2y - e1y * e2x;
		double anx = (double)verts[i0].normal.i + (double)verts[i1].normal.i + (double)verts[i2].normal.i;
		double any = (double)verts[i0].normal.j + (double)verts[i1].normal.j + (double)verts[i2].normal.j;
		double anz = (double)verts[i0].normal.k + (double)verts[i1].normal.k + (double)verts[i2].normal.k;
		double s = (fx * anx + fy * any + fz * anz < 0.0) ? -1.0 : 1.0;

		fx *= s; fy *= s; fz *= s;
		pelican_normalize3(&fx, &fy, &fz);
		wavg_n[w0 * 3 + 0] += fx; wavg_n[w0 * 3 + 1] += fy; wavg_n[w0 * 3 + 2] += fz;
		wavg_n[w1 * 3 + 0] += fx; wavg_n[w1 * 3 + 1] += fy; wavg_n[w1 * 3 + 2] += fz;
		wavg_n[w2 * 3 + 0] += fx; wavg_n[w2 * 3 + 1] += fy; wavg_n[w2 * 3 + 2] += fz;
		wface_cnt[w0]++;
		wface_cnt[w1]++;
		wface_cnt[w2]++;

		if (w0 != w1) pelican_edge_insert_or_inc(ecounts, emask, w0, w1, 1L, 1);
		if (w1 != w2) pelican_edge_insert_or_inc(ecounts, emask, w1, w2, 1L, 1);
		if (w2 != w0) pelican_edge_insert_or_inc(ecounts, emask, w2, w0, 1L, 1);
	}

	/* Build neighbor midpoints from unique edges and pin open/non-manifold boundaries */
	for (i = 0; i < (long)ecap; i++)
	{
		if (ecounts[i].a < 0)
			continue;
		{
			long a = ecounts[i].a;
			long b = ecounts[i].b;
			wmid[a * 3 + 0] += wpos[b * 3 + 0];
			wmid[a * 3 + 1] += wpos[b * 3 + 1];
			wmid[a * 3 + 2] += wpos[b * 3 + 2];
			wdeg[a]++;
			wmid[b * 3 + 0] += wpos[a * 3 + 0];
			wmid[b * 3 + 1] += wpos[a * 3 + 1];
			wmid[b * 3 + 2] += wpos[a * 3 + 2];
			wdeg[b]++;
			if (ecounts[i].val != 2L)
			{
				open_weld[a] = 1;
				open_weld[b] = 1;
			}
		}
	}

	/* Compute uniform edge arc rounding along welded average normal (build.py:384-390) */
	for (i = 0; i < weld_count; i++)
	{
		double ax, ay, az, alen, crease, bx, by, bz, proj;

		if (open_weld[i] || (pinned_weld && pinned_weld[i]) || wdeg[i] <= 0 || wface_cnt[i] <= 0)
			continue;
		ax = wavg_n[i * 3 + 0] / (double)wface_cnt[i];
		ay = wavg_n[i * 3 + 1] / (double)wface_cnt[i];
		az = wavg_n[i * 3 + 2] / (double)wface_cnt[i];
		alen = sqrt(ax * ax + ay * ay + az * az);
		if (alen < 1e-6)
			continue;
		crease = pelican_clamp((0.99 - alen) * 9.0, 0.0, 1.0);
		if (crease <= 1e-5)
			continue;
		ax /= alen; ay /= alen; az /= alen;
		bx = wmid[i * 3 + 0] / (double)wdeg[i] - wpos[i * 3 + 0];
		by = wmid[i * 3 + 1] / (double)wdeg[i] - wpos[i * 3 + 1];
		bz = wmid[i * 3 + 2] / (double)wdeg[i] - wpos[i * 3 + 2];
		proj = pelican_clamp(bx * ax + by * ay + bz * az, -max_bend, max_bend) * crease * strength;
		step_xyz[i * 3 + 0] += ax * proj;
		step_xyz[i * 3 + 1] += ay * proj;
		step_xyz[i * 3 + 2] += az * proj;
	}

	ok = 1;

cleanup:
	pelican_safe_free(ecounts);
	pelican_safe_free(wpos);
	pelican_safe_free(wcnt);
	pelican_safe_free(wface_cnt);
	pelican_safe_free(wmid);
	pelican_safe_free(wdeg);
	pelican_safe_free(wavg_n);
	pelican_safe_free(open_weld);
	return ok;
}

/* ---------- public API */

int scenery_pelican_enabled(void)
{
	char const *env = getenv("HALO_VEHICLE_PELICAN");

	if (env && strcmp(env, "0") == 0)
		return 0;
	return 1;
}

int scenery_pelican_is_model(char const *model_name)
{
	char folded[256];

	if (!model_name || !model_name[0])
		return 0;
	pelican_fold_path(model_name, folded, sizeof(folded));
	if (strcmp(folded, "vehicles/pelican/pelican") == 0)
		return 1;
	if (strcmp(folded, "scenery/vehicles/pelican_crashed/pelican_crashed") == 0)
		return 1;
	return 0;
}

int scenery_pelican_classify_shader(char const *shader_name)
{
	char folded[256];

	if (!shader_name || !shader_name[0])
		return SCENERY_PELICAN_PART_NONE;
	pelican_fold_path(shader_name, folded, sizeof(folded));
	if (strcmp(folded, "vehicles/pelican/shaders/hull") == 0)
		return SCENERY_PELICAN_PART_HULL;
	if (strcmp(folded, "vehicles/pelican/shaders/pelican_bay") == 0)
		return SCENERY_PELICAN_PART_BAY;
	if (strcmp(folded, "vehicles/pelican/shaders/bay_floor") == 0)
		return SCENERY_PELICAN_PART_BAY_FLOOR;
	if (strcmp(folded, "vehicles/pelican/shaders/bay_cargo_net") == 0)
		return SCENERY_PELICAN_PART_BAY_SEAT_NET;
	if (strcmp(folded, "vehicles/pelican/shaders/decals") == 0)
		return SCENERY_PELICAN_PART_DECALS;
	if (strcmp(folded, "vehicles/pelican/shaders/cockpit") == 0)
		return SCENERY_PELICAN_PART_COCKPIT;
	if (strcmp(folded, "vehicles/pelican/shaders/pelican_glass") == 0)
		return SCENERY_PELICAN_PART_GLASS;
	return SCENERY_PELICAN_PART_NONE;
}

int scenery_pelican_refine_part(
	struct model_vertex_uncompressed const *in_verts,
	long in_vcount,
	unsigned short const *in_tris,
	long in_tcount,
	int part_role,
	long max_tris,
	struct model_vertex_uncompressed **out_verts,
	long *out_vcount,
	unsigned short **out_tris,
	long *out_tcount)
{
	struct model_vertex_uncompressed *verts = NULL;
	unsigned short *tris = NULL;
	long vcount, tcount;
	long *vert_weld = NULL;
	long weld_count = 0;
	double *step_xyz = NULL;
	long *wcnt = NULL;
	unsigned char *pinned = NULL;
	unsigned char *is_pad_weld = NULL;
	long i, t, pass;
	int max_passes = 0;
	int ok = 0;

	if (!out_verts || !out_vcount || !out_tris || !out_tcount)
		return 0;
	*out_verts = NULL;
	*out_vcount = 0;
	*out_tris = NULL;
	*out_tcount = 0;

	if (!scenery_pelican_enabled())
		return 0;
	if (!in_verts || !in_tris || in_vcount < 3 || in_tcount < 1 || in_vcount >= PELICAN_MAX_VERTS)
		return 0;
	if (part_role != SCENERY_PELICAN_PART_HULL &&
		part_role != SCENERY_PELICAN_PART_BAY_SEAT_NET &&
		part_role != SCENERY_PELICAN_PART_BAY)
	{
		return 0;
	}

	if (max_tris <= 0)
	{
		if (part_role == SCENERY_PELICAN_PART_HULL)
			max_tris = PELICAN_DEFAULT_HULL_TRIS;
		else if (part_role == SCENERY_PELICAN_PART_BAY_SEAT_NET)
			max_tris = PELICAN_DEFAULT_SEAT_TRIS;
		else
			max_tris = PELICAN_DEFAULT_BAY_TRIS;
	}

	verts = (struct model_vertex_uncompressed *)malloc((size_t)in_vcount * sizeof(*verts));
	tris = (unsigned short *)malloc((size_t)(in_tcount * 3L) * sizeof(unsigned short));
	if (!verts || !tris)
		goto cleanup;
	memcpy(verts, in_verts, (size_t)in_vcount * sizeof(*verts));
	memcpy(tris, in_tris, (size_t)(in_tcount * 3L) * sizeof(unsigned short));
	vcount = in_vcount;
	tcount = in_tcount;

	/* 1. Conforming welded-edge subdivision */
	if (part_role == SCENERY_PELICAN_PART_BAY_SEAT_NET)
		max_passes = 4;
	else if (part_role == SCENERY_PELICAN_PART_HULL)
		max_passes = 3;
	else
		max_passes = 0;

	for (pass = 0; pass < max_passes; pass++)
	{
		if (!pelican_subdivide_pass(&verts, &vcount, &tris, &tcount, part_role, max_tris))
			break;
	}

	/* 2. Build final weld index */
	vert_weld = (long *)malloc((size_t)vcount * sizeof(long));
	if (!vert_weld)
		goto cleanup;
	weld_count = pelican_build_welds(verts, vcount, vert_weld);
	if (weld_count <= 0)
		goto cleanup;

	step_xyz = (double *)calloc((size_t)(weld_count * 3L), sizeof(double));
	wcnt = (long *)calloc((size_t)weld_count, sizeof(long));
	if (!step_xyz || !wcnt)
		goto cleanup;

	/* 3. Role-specific R6 sculpted displacement */
	if (part_role == SCENERY_PELICAN_PART_BAY_SEAT_NET)
	{
		/* Exact port of r6/form.py:89-121 sculpted 3D piped bench seat cushions */
		double *next_step = NULL;
		long *deg = NULL;

		is_pad_weld = (unsigned char *)calloc((size_t)weld_count, sizeof(unsigned char));
		next_step = (double *)calloc((size_t)(weld_count * 3L), sizeof(double));
		deg = (long *)calloc((size_t)weld_count, sizeof(long));
		if (!is_pad_weld || !next_step || !deg)
		{
			pelican_safe_free(next_step);
			pelican_safe_free(deg);
			goto cleanup;
		}

		for (i = 0; i < vcount; i++)
		{
			double a = pelican_uv_atlas((double)verts[i].texcoord.x);
			double b = pelican_uv_atlas((double)verts[i].texcoord.y);
			long w = vert_weld[i];

			wcnt[w]++;
			if (a > 17.0 && a < 91.0 && b > 145.0 && b < 243.0)
			{
				int back = (b < 191.0);
				double xx = a - 54.0;
				double yy = b - (back ? 169.0 : 216.5);
				double r = back ? 20.0 : 23.5;
				double ex = fabs(xx) - 26.0;
				double ey = fabs(yy) - (r - 7.0);
				double mx = (ex > 0.0) ? ex : 0.0;
				double my = (ey > 0.0) ? ey : 0.0;
				double emax = (ex > ey) ? ex : ey;
				double inside = 7.0 - (sqrt(mx * mx + my * my) + ((emax < 0.0) ? emax : 0.0));
				double lx = xx / 16.0;
				double ly = (yy - 2.0) / 11.0;
				double load = halo_exp(-(lx * lx + ly * ly));
				double phase = (double)verts[i].position.x * 11.3;
				double gathers = halo_sin(0.55 * xx + 0.18 * yy + phase) * halo_sin(0.24 * xx - 0.46 * yy);
				double t1 = (inside - 3.0) / 1.85;
				double t2 = (inside - 5.0) / 1.58;
				double height = (0.023 - 0.008 * load + 0.0020 * gathers * halo_exp(-fabs(inside - 6.0) * 0.17))
				              * pelican_smooth((inside + 1.7) / 12.0);
				height += 0.0021 * halo_exp(-(t1 * t1)) - 0.0014 * halo_exp(-(t2 * t2));

				is_pad_weld[w] = 1;
				if (back)
					step_xyz[w * 3 + 1] += (-pelican_sign((double)verts[i].position.y)) * (height * 0.61);
				else
					step_xyz[w * 3 + 2] += height;
			}
		}

		for (i = 0; i < weld_count; i++)
		{
			if (wcnt[i] > 0)
			{
				step_xyz[i * 3 + 0] /= (double)wcnt[i];
				step_xyz[i * 3 + 1] /= (double)wcnt[i];
				step_xyz[i * 3 + 2] /= (double)wcnt[i];
			}
		}

		/* 4-pass Laplacian smoothing on cushion offset field, keeping frame stationary */
		for (pass = 0; pass < 4; pass++)
		{
			memset(next_step, 0, (size_t)(weld_count * 3L) * sizeof(double));
			memset(deg, 0, (size_t)weld_count * sizeof(long));

			for (t = 0; t < tcount; t++)
			{
				long w0 = vert_weld[tris[t * 3 + 0]];
				long w1 = vert_weld[tris[t * 3 + 1]];
				long w2 = vert_weld[tris[t * 3 + 2]];

				next_step[w0 * 3 + 0] += step_xyz[w1 * 3 + 0];
				next_step[w0 * 3 + 1] += step_xyz[w1 * 3 + 1];
				next_step[w0 * 3 + 2] += step_xyz[w1 * 3 + 2];
				deg[w0]++;

				next_step[w1 * 3 + 0] += step_xyz[w2 * 3 + 0];
				next_step[w1 * 3 + 1] += step_xyz[w2 * 3 + 1];
				next_step[w1 * 3 + 2] += step_xyz[w2 * 3 + 2];
				deg[w1]++;

				next_step[w2 * 3 + 0] += step_xyz[w0 * 3 + 0];
				next_step[w2 * 3 + 1] += step_xyz[w0 * 3 + 1];
				next_step[w2 * 3 + 2] += step_xyz[w0 * 3 + 2];
				deg[w2]++;
			}

			for (i = 0; i < weld_count; i++)
			{
				if (is_pad_weld[i] && deg[i] > 0)
				{
					double inv_d = 1.0 / (double)deg[i];
					step_xyz[i * 3 + 0] = 0.42 * step_xyz[i * 3 + 0] + 0.58 * (next_step[i * 3 + 0] * inv_d);
					step_xyz[i * 3 + 1] = 0.42 * step_xyz[i * 3 + 1] + 0.58 * (next_step[i * 3 + 1] * inv_d);
					step_xyz[i * 3 + 2] = 0.42 * step_xyz[i * 3 + 2] + 0.58 * (next_step[i * 3 + 2] * inv_d);
				}
			}
		}

		pelican_safe_free(next_step);
		pelican_safe_free(deg);

		if (!pelican_apply_displacement_and_normals(verts, vcount, tris, tcount, vert_weld, weld_count, step_xyz, 0.35, 0.36))
			goto cleanup;
	}
	else if (part_role == SCENERY_PELICAN_PART_HULL)
	{
		pinned = (unsigned char *)calloc((size_t)weld_count, sizeof(unsigned char));
		if (!pinned)
			goto cleanup;

		for (i = 0; i < vcount; i++)
		{
			double x = pelican_uv_atlas((double)verts[i].texcoord.x);
			double y = pelican_uv_atlas((double)verts[i].texcoord.y);
			long w = vert_weld[i];

			wcnt[w]++;
			if (pelican_hull_is_pinned_uv(x, y))
			{
				pinned[w] = 1;
				continue;
			}
			{
				double h = pelican_hull_relief_height(x, y);
				if (fabs(h) > 0.058)
				{
					double fold = 0.0061 * pelican_clamp(h, -1.36, 0.72)
					            * pelican_smooth((fabs(h) - 0.058) * 5.0)
					            * ((y > 350.0) ? 1.0 : 0.73);
					step_xyz[w * 3 + 0] += (double)verts[i].normal.i * fold;
					step_xyz[w * 3 + 1] += (double)verts[i].normal.j * fold;
					step_xyz[w * 3 + 2] += (double)verts[i].normal.k * fold;
				}
			}
		}

		for (i = 0; i < weld_count; i++)
		{
			if (pinned[i])
			{
				step_xyz[i * 3 + 0] = 0.0;
				step_xyz[i * 3 + 1] = 0.0;
				step_xyz[i * 3 + 2] = 0.0;
			}
			else if (wcnt[i] > 0)
			{
				step_xyz[i * 3 + 0] /= (double)wcnt[i];
				step_xyz[i * 3 + 1] /= (double)wcnt[i];
				step_xyz[i * 3 + 2] /= (double)wcnt[i];
			}
		}

		if (!pelican_add_edge_rounding(verts, vcount, tris, tcount, vert_weld, weld_count, pinned, 0.018, 0.73, step_xyz))
			goto cleanup;
		if (!pelican_apply_displacement_and_normals(verts, vcount, tris, tcount, vert_weld, weld_count, step_xyz, 0.42, 0.42))
			goto cleanup;
	}
	else if (part_role == SCENERY_PELICAN_PART_BAY)
	{
		/* Keep troop-bay bulkhead, service racks, and door creases razor-crisp
		 * (matching r6/build.py:389 which restricts hard-edge rounding to exterior hull);
		 * only gently bevel non-bulkhead structural cabin ribs. */
		pinned = (unsigned char *)calloc((size_t)weld_count, sizeof(unsigned char));
		if (!pinned)
			goto cleanup;
		for (i = 0; i < vcount; i++)
		{
			double x = pelican_uv_atlas((double)verts[i].texcoord.x);
			double y = pelican_uv_atlas((double)verts[i].texcoord.y);
			if (x > 350.0 || (x > 155.0 && x < 260.0 && y < 70.0) || (x < 115.0 && y > 440.0))
				pinned[vert_weld[i]] = 1;
		}
		if (!pelican_add_edge_rounding(verts, vcount, tris, tcount, vert_weld, weld_count, pinned, 0.004, 0.25, step_xyz))
			goto cleanup;
		if (!pelican_apply_displacement_and_normals(verts, vcount, tris, tcount, vert_weld, weld_count, step_xyz, 0.50, 0.42))
			goto cleanup;
	}

	*out_verts = verts;
	*out_vcount = vcount;
	*out_tris = tris;
	*out_tcount = tcount;
	verts = NULL;
	tris = NULL;
	ok = 1;

cleanup:
	pelican_safe_free(verts);
	pelican_safe_free(tris);
	pelican_safe_free(vert_weld);
	pelican_safe_free(step_xyz);
	pelican_safe_free(wcnt);
	pelican_safe_free(pinned);
	pelican_safe_free(is_pad_weld);
	return ok;
}
