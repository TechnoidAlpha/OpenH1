/*
SCENERY_FRAG.C

Exact double-precision C89 port of Frag Grenade R2 geometry reconstruction:
- Part 0: Analytical curved cast-iron sphere + recessed equatorial lathe seam
  (shape.py::sphere) mapped back into live Halo model space with CW outward
  triangle winding and exact Halo UVs.
- Part 1: Crease-preserving modified Loop subdivision (upper.py::sculpt) with
  regularized circular collar rim, 7-ring collar skirt, angle-weighted smooth
  outward normals, and rigid object-space (side, h) UVs in [0, 1] for pixel-
  exact brushed forged steel & rounded side-inset shading at any rotation.
*/

#ifndef SCENERY_FRAG_STANDALONE
#include "cseries.h"
#endif

#include "scenery_frag.h"

#include <float.h>
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* ---------- constants */

#define FRAG_PI 3.14159265358979323846
#define FRAG_MAX_VERTS 60000L

/* Exact rigid similarity transform verified against bloodgulch.map geom 0
 * and study12/fragbase.tri (max residual 2.98e-8 studio units, R = I_3). */
static const double g_frag_halo_center[3] = { -0.00735, 0.0091, -0.00395 };
static const double g_frag_halo_scale = 13.639423275816;
static const double g_frag_inv_scale = 0.07331688296272765;

/* Orthonormal canonical basis (columns X, Y, Z_axis) in Halo/studio space. */
static const double g_frag_basis_x[3] = {  0.965784472, -0.001021261, -0.259343999 };
static const double g_frag_basis_y[3] = {  0.000000000,  0.999992247, -0.003937819 };
static const double g_frag_basis_z[3] = {  0.259346010,  0.003803084,  0.965776984 };

/* Side inset axis in studio/Halo space (surface.glsl:53). */
static const double g_frag_side_axis[3] = { -0.4829, -0.8665, 0.1331 };

/* 7-ring lower collar skirt profile (radius, height) in studio units. */
static const double g_frag_skirt[7][2] =
{
	{ 0.2385, 0.306 },
	{ 0.2387, 0.304 },
	{ 0.2381, 0.302 },
	{ 0.2360, 0.300 },
	{ 0.2310, 0.298 },
	{ 0.2300, 0.291 },
	{ 0.2250, 0.288 }
};

/* ---------- structures */

struct frag_edge_entry
{
	long lo;
	long hi;
	long edge_idx;
};

struct frag_rim_angle
{
	long vert;
	double angle;
};

/* ---------- small helpers */

static void frag_safe_free(void *ptr)
{
	if (ptr)
		free(ptr);
}

static int frag_is_finite(double v)
{
	return (v == v && v >= -DBL_MAX && v <= DBL_MAX);
}

static double frag_clamp(double x, double lo, double hi)
{
	if (x < lo)
		return lo;
	if (x > hi)
		return hi;
	return x;
}

static double frag_ease(double a, double b, double d)
{
	double x = frag_clamp((d - a) / (b - a), 0.0, 1.0);

	return x * x * (3.0 - 2.0 * x);
}

static void frag_cross(
	double ax, double ay, double az,
	double bx, double by, double bz,
	double *ox, double *oy, double *oz)
{
	*ox = ay * bz - az * by;
	*oy = az * bx - ax * bz;
	*oz = ax * by - ay * bx;
}

static double frag_unit3(double v[3])
{
	double len = sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);

	if (len > 1e-12)
	{
		double inv = 1.0 / len;

		v[0] *= inv;
		v[1] *= inv;
		v[2] *= inv;
	}
	return len;
}

static double frag_unit2(double *x, double *y)
{
	double len = sqrt((*x) * (*x) + (*y) * (*y));

	if (len > 1e-12)
	{
		double inv = 1.0 / len;

		*x *= inv;
		*y *= inv;
	}
	return len;
}

static void frag_halo_to_canonical(const double h[3], double out[3])
{
	double dx = (h[0] - g_frag_halo_center[0]) * g_frag_halo_scale;
	double dy = (h[1] - g_frag_halo_center[1]) * g_frag_halo_scale;
	double dz = (h[2] - g_frag_halo_center[2]) * g_frag_halo_scale;

	out[0] = dx * g_frag_basis_x[0] + dy * g_frag_basis_x[1] + dz * g_frag_basis_x[2];
	out[1] = dx * g_frag_basis_y[0] + dy * g_frag_basis_y[1] + dz * g_frag_basis_y[2];
	out[2] = dx * g_frag_basis_z[0] + dy * g_frag_basis_z[1] + dz * g_frag_basis_z[2];
}

static void frag_canonical_dir_to_halo(const double c[3], double out[3])
{
	out[0] = c[0] * g_frag_basis_x[0] + c[1] * g_frag_basis_y[0] + c[2] * g_frag_basis_z[0];
	out[1] = c[0] * g_frag_basis_x[1] + c[1] * g_frag_basis_y[1] + c[2] * g_frag_basis_z[1];
	out[2] = c[0] * g_frag_basis_x[2] + c[1] * g_frag_basis_y[2] + c[2] * g_frag_basis_z[2];
}

static void frag_canonical_pos_to_halo(const double c[3], double out[3])
{
	double local[3];

	frag_canonical_dir_to_halo(c, local);
	out[0] = g_frag_halo_center[0] + local[0] * g_frag_inv_scale;
	out[1] = g_frag_halo_center[1] + local[1] * g_frag_inv_scale;
	out[2] = g_frag_halo_center[2] + local[2] * g_frag_inv_scale;
}

static int frag_double_cmp(const void *pa, const void *pb)
{
	double a = *(const double *)pa;
	double b = *(const double *)pb;

	if (a < b)
		return -1;
	if (a > b)
		return 1;
	return 0;
}

static int frag_rim_angle_cmp(const void *pa, const void *pb)
{
	const struct frag_rim_angle *a = (const struct frag_rim_angle *)pa;
	const struct frag_rim_angle *b = (const struct frag_rim_angle *)pb;

	if (a->angle < b->angle)
		return -1;
	if (a->angle > b->angle)
		return 1;
	return (a->vert < b->vert) ? -1 : ((a->vert > b->vert) ? 1 : 0);
}

static unsigned long frag_hash_edge(long lo, long hi)
{
	unsigned long h = ((unsigned long)lo * 73856093UL) ^ ((unsigned long)hi * 19349663UL);

	h ^= h >> 16;
	h *= 2246822519UL;
	h ^= h >> 13;
	return h;
}

/* ---------- Part 0: Analytical sphere + recessed equatorial lathe seam */

static double frag_sphere_radius(double d)
{
	double t0 = d / 0.010;
	double t1 = (fabs(d) - 0.021) / 0.010;

	return 0.378 - 0.0033 * exp(-(t0 * t0)) + 0.0014 * exp(-(t1 * t1));
}

static double frag_sphere_lat_to_v(double lat)
{
	static const double lk[7] = { -1.5707963267948966, -1.24, -0.59, -0.11, 0.095, 0.61, 0.967 };
	static const double vk[7] = { 123.0, 122.0, 95.0, 67.0, 53.0, 16.3, 4.5 };
	int i;

	if (lat <= lk[0])
		return vk[0] / 256.0;
	if (lat >= lk[6])
		return vk[6] / 256.0;
	for (i = 0; i < 6; i++)
	{
		if (lat <= lk[i + 1])
		{
			double t = (lat - lk[i]) / (lk[i + 1] - lk[i]);

			return (vk[i] + t * (vk[i + 1] - vk[i])) / 256.0;
		}
	}
	return vk[6] / 256.0;
}

int scenery_frag_check_body_bounds(const float *in_pos, long in_vcount)
{
	double max_r = 0.0;
	double min_r = 1e9;
	long i;

	if (!in_pos || in_vcount < 4)
		return 0;

	for (i = 0; i < in_vcount; i++)
	{
		double dx = (double)in_pos[i * 3 + 0] - g_frag_halo_center[0];
		double dy = (double)in_pos[i * 3 + 1] - g_frag_halo_center[1];
		double dz = (double)in_pos[i * 3 + 2] - g_frag_halo_center[2];
		double r;

		if (!frag_is_finite(dx) || !frag_is_finite(dy) || !frag_is_finite(dz))
			return 0;
		r = sqrt(dx * dx + dy * dy + dz * dz);
		if (r > max_r)
			max_r = r;
		if (r < min_r)
			min_r = r;
	}

	/* Stock frag body radius is ~0.0277 wu (range ~0.023..0.032 wu). */
	if (min_r < 0.015 || max_r > 0.042 || max_r < 0.022)
		return 0;
	return 1;
}

int scenery_frag_build_sphere(
	int n_lon, int n_lat_main, int n_lat_seam,
	float **out_pos, float **out_nrm, float **out_uv, long *out_vcount,
	unsigned short **out_tris, long *out_tcount)
{
	double *raw_lats = NULL;
	double *lats = NULL;
	double *angles = NULL;
	float *pos = NULL;
	float *nrm = NULL;
	float *uv = NULL;
	unsigned short *tris = NULL;
	long raw_n = 0;
	long n_lat = 0;
	long m = (long)n_lon + 1L;
	long vcount, max_tris, tcount = 0;
	long i, j;

	if (!out_pos || !out_nrm || !out_uv || !out_vcount || !out_tris || !out_tcount)
		return 0;
	if (n_lon < 8 || n_lat_main < 4 || n_lat_seam < 2)
		return 0;

	raw_n = (long)n_lat_main + (long)n_lat_seam;
	raw_lats = (double *)malloc((size_t)raw_n * sizeof(double));
	lats = (double *)malloc((size_t)raw_n * sizeof(double));
	angles = (double *)malloc((size_t)m * sizeof(double));
	if (!raw_lats || !lats || !angles)
		goto fail;

	for (i = 0; i < n_lat_main; i++)
	{
		double t = (double)i / (double)(n_lat_main - 1);

		raw_lats[i] = -0.5 * FRAG_PI + t * (0.967 - (-0.5 * FRAG_PI));
	}
	for (i = 0; i < n_lat_seam; i++)
	{
		double t = (double)i / (double)(n_lat_seam - 1);

		raw_lats[n_lat_main + i] = 0.05 + t * (0.14 - 0.05);
	}
	qsort(raw_lats, (size_t)raw_n, sizeof(double), frag_double_cmp);

	for (i = 0; i < raw_n; i++)
	{
		if (n_lat == 0 || fabs(raw_lats[i] - lats[n_lat - 1]) > 1e-6)
			lats[n_lat++] = raw_lats[i];
	}

	for (j = 0; j < m; j++)
	{
		double t = (double)j / (double)n_lon;

		angles[j] = -2.1 + t * (2.0 * FRAG_PI);
	}

	vcount = n_lat * m;
	max_tris = (n_lat - 1L) * (long)n_lon * 2L;
	if (vcount < 3 || vcount >= FRAG_MAX_VERTS || max_tris <= 0)
		goto fail;

	pos = (float *)malloc((size_t)vcount * 3UL * sizeof(float));
	nrm = (float *)malloc((size_t)vcount * 3UL * sizeof(float));
	uv = (float *)malloc((size_t)vcount * 2UL * sizeof(float));
	tris = (unsigned short *)malloc((size_t)max_tris * 3UL * sizeof(unsigned short));
	if (!pos || !nrm || !uv || !tris)
		goto fail;

	for (i = 0; i < n_lat; i++)
	{
		double lat = lats[i];
		double cl = cos(lat);
		double sl = sin(lat);
		double d = lat - 0.095;
		double rv = frag_sphere_radius(d);
		double dr_dl = (frag_sphere_radius(d + 0.0001) - frag_sphere_radius(d - 0.0001)) / (0.0002 * rv);
		double v_coord = frag_sphere_lat_to_v(lat);

		for (j = 0; j < m; j++)
		{
			double a = angles[j];
			double ca = cos(a);
			double sa = sin(a);
			double radial[3], tangent[3], p_can[3], n_can[3], p_h[3], n_h[3];
			long idx = i * m + j;

			radial[0] = ca * cl;
			radial[1] = sa * cl;
			radial[2] = sl;

			tangent[0] = -ca * sl;
			tangent[1] = -sa * sl;
			tangent[2] = cl;

			p_can[0] = radial[0] * rv;
			p_can[1] = radial[1] * rv;
			p_can[2] = radial[2] * rv;

			n_can[0] = radial[0] - tangent[0] * dr_dl;
			n_can[1] = radial[1] - tangent[1] * dr_dl;
			n_can[2] = radial[2] - tangent[2] * dr_dl;
			frag_unit3(n_can);

			frag_canonical_pos_to_halo(p_can, p_h);
			frag_canonical_dir_to_halo(n_can, n_h);
			frag_unit3(n_h);

			pos[idx * 3 + 0] = (float)p_h[0];
			pos[idx * 3 + 1] = (float)p_h[1];
			pos[idx * 3 + 2] = (float)p_h[2];

			nrm[idx * 3 + 0] = (float)n_h[0];
			nrm[idx * 3 + 1] = (float)n_h[1];
			nrm[idx * 3 + 2] = (float)n_h[2];

			uv[idx * 2 + 0] = (float)((a + 2.1) / (2.0 * FRAG_PI));
			uv[idx * 2 + 1] = (float)v_coord;
		}
	}

	/* Emit triangles with Halo CW outward winding: (i0, i0+m, i0+1) and
	 * (i0+m, i0+m+1, i0+1), filtering degenerate south-pole triangles. */
	for (i = 0; i < n_lat - 1L; i++)
	{
		for (j = 0; j < (long)n_lon; j++)
		{
			long v00 = i * m + j;
			long v01 = v00 + 1L;
			long v10 = v00 + m;
			long v11 = v10 + 1L;
			long cand[2][3];
			int k;

			cand[0][0] = v00; cand[0][1] = v10; cand[0][2] = v01;
			cand[1][0] = v10; cand[1][1] = v11; cand[1][2] = v01;

			for (k = 0; k < 2; k++)
			{
				long a0 = cand[k][0];
				long a1 = cand[k][1];
				long a2 = cand[k][2];
				double e1x = (double)pos[a1 * 3 + 0] - (double)pos[a0 * 3 + 0];
				double e1y = (double)pos[a1 * 3 + 1] - (double)pos[a0 * 3 + 1];
				double e1z = (double)pos[a1 * 3 + 2] - (double)pos[a0 * 3 + 2];
				double e2x = (double)pos[a2 * 3 + 0] - (double)pos[a0 * 3 + 0];
				double e2y = (double)pos[a2 * 3 + 1] - (double)pos[a0 * 3 + 1];
				double e2z = (double)pos[a2 * 3 + 2] - (double)pos[a0 * 3 + 2];
				double cx, cy, cz, area2;

				frag_cross(e2x, e2y, e2z, e1x, e1y, e1z, &cx, &cy, &cz);
				area2 = cx * cx + cy * cy + cz * cz;
				if (area2 > 1e-20)
				{
					tris[tcount * 3 + 0] = (unsigned short)a0;
					tris[tcount * 3 + 1] = (unsigned short)a1;
					tris[tcount * 3 + 2] = (unsigned short)a2;
					tcount++;
				}
			}
		}
	}

	if (tcount <= 0)
		goto fail;

	frag_safe_free(angles);
	frag_safe_free(lats);
	frag_safe_free(raw_lats);

	*out_pos = pos;
	*out_nrm = nrm;
	*out_uv = uv;
	*out_vcount = vcount;
	*out_tris = tris;
	*out_tcount = tcount;
	return 1;

fail:
	frag_safe_free(tris);
	frag_safe_free(uv);
	frag_safe_free(nrm);
	frag_safe_free(pos);
	frag_safe_free(angles);
	frag_safe_free(lats);
	frag_safe_free(raw_lats);
	return 0;
}

/* ---------- Part 1: Crease-preserving modified Loop subdivision (upper.py) */

static int frag_extract_edges(
	const long *F, long fcount,
	long **out_e0, long **out_e1, long **out_ecnt, long **out_tri_edge, long *out_ecount)
{
	unsigned long tsize = 64UL;
	unsigned long mask;
	struct frag_edge_entry *table = NULL;
	long *e0 = NULL;
	long *e1 = NULL;
	long *ecnt = NULL;
	long *tri_edge = NULL;
	long cap = fcount * 3L;
	long ecount = 0;
	long t;

	while (tsize < (unsigned long)fcount * 8UL)
		tsize <<= 1;
	mask = tsize - 1UL;

	table = (struct frag_edge_entry *)malloc((size_t)tsize * sizeof(*table));
	e0 = (long *)malloc((size_t)cap * sizeof(long));
	e1 = (long *)malloc((size_t)cap * sizeof(long));
	ecnt = (long *)calloc((size_t)cap, sizeof(long));
	tri_edge = (long *)malloc((size_t)cap * sizeof(long));
	if (!table || !e0 || !e1 || !ecnt || !tri_edge)
	{
		frag_safe_free(table);
		frag_safe_free(e0);
		frag_safe_free(e1);
		frag_safe_free(ecnt);
		frag_safe_free(tri_edge);
		return 0;
	}

	for (t = 0; t < (long)tsize; t++)
		table[t].edge_idx = -1L;

	for (t = 0; t < fcount; t++)
	{
		long v[3];
		int k;

		v[0] = F[t * 3 + 0];
		v[1] = F[t * 3 + 1];
		v[2] = F[t * 3 + 2];

		for (k = 0; k < 3; k++)
		{
			long a = v[k];
			long b = v[(k + 1) % 3];
			long lo = (a < b) ? a : b;
			long hi = (a < b) ? b : a;
			unsigned long slot = frag_hash_edge(lo, hi) & mask;

			for (;;)
			{
				if (table[slot].edge_idx == -1L)
				{
					long idx = ecount++;

					table[slot].lo = lo;
					table[slot].hi = hi;
					table[slot].edge_idx = idx;
					e0[idx] = lo;
					e1[idx] = hi;
					ecnt[idx] = 1L;
					tri_edge[t * 3 + k] = idx;
					break;
				}
				if (table[slot].lo == lo && table[slot].hi == hi)
				{
					long idx = table[slot].edge_idx;

					ecnt[idx]++;
					tri_edge[t * 3 + k] = idx;
					break;
				}
				slot = (slot + 1UL) & mask;
			}
		}
	}

	frag_safe_free(table);
	*out_e0 = e0;
	*out_e1 = e1;
	*out_ecnt = ecnt;
	*out_tri_edge = tri_edge;
	*out_ecount = ecount;
	return 1;
}

static int frag_loop_subdivide(
	const double *P, long vcount,
	const long *F, long fcount,
	double **out_P, long *out_vcount,
	long **out_F, long *out_fcount)
{
	long *e0 = NULL;
	long *e1 = NULL;
	long *ecnt = NULL;
	long *tri_edge = NULL;
	long ecount = 0;
	double *tot_fn = NULL;
	double *opposed = NULL;
	double *sharp = NULL;
	double *stiff = NULL;
	double *sums = NULL;
	long *val = NULL;
	double *new_P = NULL;
	long *new_F = NULL;
	long new_vcount, new_fcount;
	long t, e, v;

	if (!frag_extract_edges(F, fcount, &e0, &e1, &ecnt, &tri_edge, &ecount))
		return 0;

	/* Verify manifoldness (count.max() == 2) */
	for (e = 0; e < ecount; e++)
	{
		if (ecnt[e] > 2L)
			goto fail;
	}

	new_vcount = vcount + ecount;
	new_fcount = fcount * 4L;
	if (new_vcount >= FRAG_MAX_VERTS)
		goto fail;

	tot_fn = (double *)calloc((size_t)ecount * 3UL, sizeof(double));
	opposed = (double *)calloc((size_t)ecount * 3UL, sizeof(double));
	sharp = (double *)malloc((size_t)ecount * sizeof(double));
	stiff = (double *)calloc((size_t)vcount, sizeof(double));
	sums = (double *)calloc((size_t)vcount * 3UL, sizeof(double));
	val = (long *)calloc((size_t)vcount, sizeof(long));
	new_P = (double *)malloc((size_t)new_vcount * 3UL * sizeof(double));
	new_F = (long *)malloc((size_t)new_fcount * 3UL * sizeof(long));
	if (!tot_fn || !opposed || !sharp || !stiff || !sums || !val || !new_P || !new_F)
		goto fail;

	/* Accumulate unit face normals and opposite vertices per undirected edge */
	for (t = 0; t < fcount; t++)
	{
		long a = F[t * 3 + 0];
		long b = F[t * 3 + 1];
		long c = F[t * 3 + 2];
		double e1x = P[b * 3 + 0] - P[a * 3 + 0];
		double e1y = P[b * 3 + 1] - P[a * 3 + 1];
		double e1z = P[b * 3 + 2] - P[a * 3 + 2];
		double e2x = P[c * 3 + 0] - P[a * 3 + 0];
		double e2y = P[c * 3 + 1] - P[a * 3 + 1];
		double e2z = P[c * 3 + 2] - P[a * 3 + 2];
		double fn[3];
		long opp[3];
		int k;

		frag_cross(e1x, e1y, e1z, e2x, e2y, e2z, &fn[0], &fn[1], &fn[2]);
		frag_unit3(fn);

		opp[0] = c;
		opp[1] = a;
		opp[2] = b;

		for (k = 0; k < 3; k++)
		{
			long ei = tri_edge[t * 3 + k];
			long ov = opp[k];

			tot_fn[ei * 3 + 0] += fn[0];
			tot_fn[ei * 3 + 1] += fn[1];
			tot_fn[ei * 3 + 2] += fn[2];

			opposed[ei * 3 + 0] += P[ov * 3 + 0];
			opposed[ei * 3 + 1] += P[ov * 3 + 1];
			opposed[ei * 3 + 2] += P[ov * 3 + 2];
		}
	}

	/* Compute edge sharpness, edge midpoints, and even-vertex neighbor sums */
	for (e = 0; e < ecount; e++)
	{
		long vi = e0[e];
		long vj = e1[e];
		double mx = 0.5 * (P[vi * 3 + 0] + P[vj * 3 + 0]);
		double my = 0.5 * (P[vi * 3 + 1] + P[vj * 3 + 1]);
		double mz = 0.5 * (P[vi * 3 + 2] + P[vj * 3 + 2]);
		double sh;

		if (ecnt[e] == 1L)
		{
			sh = 1.0;
			new_P[(vcount + e) * 3 + 0] = mx;
			new_P[(vcount + e) * 3 + 1] = my;
			new_P[(vcount + e) * 3 + 2] = mz;
		}
		else
		{
			double tx = tot_fn[e * 3 + 0];
			double ty = tot_fn[e * 3 + 1];
			double tz = tot_fn[e * 3 + 2];
			double dot = 0.5 * (tx * tx + ty * ty + tz * tz) - 1.0;
			double w;

			sh = 1.0 - frag_ease(0.63, 0.937, dot);
			w = 0.125 * (1.0 - sh * 0.953);
			new_P[(vcount + e) * 3 + 0] = mx + (opposed[e * 3 + 0] - 2.0 * mx) * w;
			new_P[(vcount + e) * 3 + 1] = my + (opposed[e * 3 + 1] - 2.0 * my) * w;
			new_P[(vcount + e) * 3 + 2] = mz + (opposed[e * 3 + 2] - 2.0 * mz) * w;
		}

		sharp[e] = sh;
		if (sh > stiff[vi])
			stiff[vi] = sh;
		if (sh > stiff[vj])
			stiff[vj] = sh;

		sums[vi * 3 + 0] += P[vj * 3 + 0];
		sums[vi * 3 + 1] += P[vj * 3 + 1];
		sums[vi * 3 + 2] += P[vj * 3 + 2];
		sums[vj * 3 + 0] += P[vi * 3 + 0];
		sums[vj * 3 + 1] += P[vi * 3 + 1];
		sums[vj * 3 + 2] += P[vi * 3 + 2];
		val[vi]++;
		val[vj]++;
	}

	/* Relax even vertices */
	for (v = 0; v < vcount; v++)
	{
		double inv_v = (val[v] > 0L) ? (1.0 / (double)val[v]) : 1.0;
		double w = 0.375 * (1.0 - 0.929 * stiff[v]);

		new_P[v * 3 + 0] = P[v * 3 + 0] + (sums[v * 3 + 0] * inv_v - P[v * 3 + 0]) * w;
		new_P[v * 3 + 1] = P[v * 3 + 1] + (sums[v * 3 + 1] * inv_v - P[v * 3 + 1]) * w;
		new_P[v * 3 + 2] = P[v * 3 + 2] + (sums[v * 3 + 2] * inv_v - P[v * 3 + 2]) * w;
	}

	/* 1 -> 4 triangle split preserving exact input winding */
	for (t = 0; t < fcount; t++)
	{
		long a = F[t * 3 + 0];
		long b = F[t * 3 + 1];
		long c = F[t * 3 + 2];
		long d = vcount + tri_edge[t * 3 + 0];
		long e_v = vcount + tri_edge[t * 3 + 1];
		long f_v = vcount + tri_edge[t * 3 + 2];
		long base = t * 4L;

		new_F[(base + 0L) * 3 + 0] = a;   new_F[(base + 0L) * 3 + 1] = d;   new_F[(base + 0L) * 3 + 2] = f_v;
		new_F[(base + 1L) * 3 + 0] = d;   new_F[(base + 1L) * 3 + 1] = b;   new_F[(base + 1L) * 3 + 2] = e_v;
		new_F[(base + 2L) * 3 + 0] = e_v; new_F[(base + 2L) * 3 + 1] = c;   new_F[(base + 2L) * 3 + 2] = f_v;
		new_F[(base + 3L) * 3 + 0] = d;   new_F[(base + 3L) * 3 + 1] = e_v; new_F[(base + 3L) * 3 + 2] = f_v;
	}

	frag_safe_free(val);
	frag_safe_free(sums);
	frag_safe_free(stiff);
	frag_safe_free(sharp);
	frag_safe_free(opposed);
	frag_safe_free(tot_fn);
	frag_safe_free(tri_edge);
	frag_safe_free(ecnt);
	frag_safe_free(e1);
	frag_safe_free(e0);

	*out_P = new_P;
	*out_vcount = new_vcount;
	*out_F = new_F;
	*out_fcount = new_fcount;
	return 1;

fail:
	frag_safe_free(new_F);
	frag_safe_free(new_P);
	frag_safe_free(val);
	frag_safe_free(sums);
	frag_safe_free(stiff);
	frag_safe_free(sharp);
	frag_safe_free(opposed);
	frag_safe_free(tot_fn);
	frag_safe_free(tri_edge);
	frag_safe_free(ecnt);
	frag_safe_free(e1);
	frag_safe_free(e0);
	return 0;
}

int scenery_frag_build_upper(
	const float *in_pos, long in_vcount,
	const unsigned short *in_tris, long in_tcount,
	int subdiv_levels,
	float **out_pos, float **out_nrm, float **out_uv, long *out_vcount,
	unsigned short **out_tris, long *out_tcount)
{
	double *P = NULL;
	long *F = NULL;
	long *weld_map = NULL;
	long *e0 = NULL;
	long *e1 = NULL;
	long *ecnt = NULL;
	long *tri_edge = NULL;
	unsigned char *is_rim = NULL;
	struct frag_rim_angle *rim_list = NULL;
	long *cur_rim = NULL;
	double *rim_dir = NULL;
	double *N = NULL;
	float *res_pos = NULL;
	float *res_nrm = NULL;
	float *res_uv = NULL;
	unsigned short *res_tris = NULL;
	long vcount = 0, fcount = 0, ecount = 0, rim_count = 0;
	long i, t, lvl, ring, k;

	if (!in_pos || in_vcount < 3 || !in_tris || in_tcount < 4 ||
		!out_pos || !out_nrm || !out_uv || !out_vcount || !out_tris || !out_tcount)
	{
		return 0;
	}
	if (subdiv_levels < 1 || subdiv_levels > 4)
		return 0;

	/* 1. Transform input vertices to canonical studio space and weld coincident vertices */
	P = (double *)malloc((size_t)in_vcount * 3UL * sizeof(double));
	weld_map = (long *)malloc((size_t)in_vcount * sizeof(long));
	F = (long *)malloc((size_t)in_tcount * 3UL * sizeof(long));
	if (!P || !weld_map || !F)
		goto fail;

	for (i = 0; i < in_vcount; i++)
	{
		double h[3], c[3];
		long found = -1L;
		long j;

		h[0] = (double)in_pos[i * 3 + 0];
		h[1] = (double)in_pos[i * 3 + 1];
		h[2] = (double)in_pos[i * 3 + 2];
		if (!frag_is_finite(h[0]) || !frag_is_finite(h[1]) || !frag_is_finite(h[2]))
			goto fail;
		frag_halo_to_canonical(h, c);

		for (j = 0; j < vcount; j++)
		{
			double dx = c[0] - P[j * 3 + 0];
			double dy = c[1] - P[j * 3 + 1];
			double dz = c[2] - P[j * 3 + 2];

			if (dx * dx + dy * dy + dz * dz <= 1e-8)
			{
				found = j;
				break;
			}
		}

		if (found >= 0L)
		{
			weld_map[i] = found;
		}
		else
		{
			P[vcount * 3 + 0] = c[0];
			P[vcount * 3 + 1] = c[1];
			P[vcount * 3 + 2] = c[2];
			weld_map[i] = vcount;
			vcount++;
		}
	}

	for (t = 0; t < in_tcount; t++)
	{
		long a = weld_map[in_tris[t * 3 + 0]];
		long b = weld_map[in_tris[t * 3 + 1]];
		long c = weld_map[in_tris[t * 3 + 2]];

		if (a != b && b != c && a != c)
		{
			F[fcount * 3 + 0] = a;
			F[fcount * 3 + 1] = b;
			F[fcount * 3 + 2] = c;
			fcount++;
		}
	}
	frag_safe_free(weld_map);
	weld_map = NULL;

	if (vcount < 10 || fcount < 10)
		goto fail;

	/* 2. Verify stock open silhouette (10 boundary verts, manifold max_edge_count == 2)
	 *    and regularize the circular collar rim (upper.py:40-46). */
	if (!frag_extract_edges(F, fcount, &e0, &e1, &ecnt, &tri_edge, &ecount))
		goto fail;

	is_rim = (unsigned char *)calloc((size_t)vcount, sizeof(unsigned char));
	if (!is_rim)
		goto fail;

	for (i = 0; i < ecount; i++)
	{
		if (ecnt[i] > 2L)
			goto fail;
		if (ecnt[i] == 1L)
		{
			is_rim[e0[i]] = 1;
			is_rim[e1[i]] = 1;
		}
	}
	for (i = 0; i < vcount; i++)
	{
		if (is_rim[i])
		{
			double rx = P[i * 3 + 0];
			double ry = P[i * 3 + 1];

			frag_unit2(&rx, &ry);
			P[i * 3 + 0] = rx * 0.237;
			P[i * 3 + 1] = ry * 0.237;
			P[i * 3 + 2] = 0.309;
			rim_count++;
		}
	}

	frag_safe_free(is_rim); is_rim = NULL;
	frag_safe_free(tri_edge); tri_edge = NULL;
	frag_safe_free(ecnt); ecnt = NULL;
	frag_safe_free(e1); e1 = NULL;
	frag_safe_free(e0); e0 = NULL;

	if (rim_count != 10L)
		goto fail;

	/* 3. Modified Loop subdivision with crease preservation (upper.py:47) */
	for (lvl = 0; lvl < subdiv_levels; lvl++)
	{
		double *next_P = NULL;
		long *next_F = NULL;
		long next_vcount = 0, next_fcount = 0;

		if (!frag_loop_subdivide(P, vcount, F, fcount, &next_P, &next_vcount, &next_F, &next_fcount))
			goto fail;
		frag_safe_free(P);
		frag_safe_free(F);
		P = next_P;
		F = next_F;
		vcount = next_vcount;
		fcount = next_fcount;
	}

	/* 4. Smooth lower collar taper (upper.py:48-52) */
	for (i = 0; i < vcount; i++)
	{
		double x = P[i * 3 + 0];
		double y = P[i * 3 + 1];
		double z = P[i * 3 + 2];
		double r = sqrt(x * x + y * y);
		double low = frag_ease(0.395, 0.316, z) * frag_ease(0.271, 0.244, r) * frag_ease(0.160, 0.19, r);
		double reference = 0.237 - (z - 0.309) * 0.666;

		if (low > 0.0 && r > 1e-12)
		{
			double shift = (reference - r) * low / r;

			P[i * 3 + 0] += x * shift;
			P[i * 3 + 1] += y * shift;
		}
	}

	/* 5. Extract subdivided open rim, sort CCW by angle, snap to circle,
	 *    and extrude 7-ring collar skirt with Halo CW outward winding. */
	if (!frag_extract_edges(F, fcount, &e0, &e1, &ecnt, &tri_edge, &ecount))
		goto fail;

	is_rim = (unsigned char *)calloc((size_t)vcount, sizeof(unsigned char));
	if (!is_rim)
		goto fail;

	for (i = 0; i < ecount; i++)
	{
		if (ecnt[i] == 1L)
		{
			is_rim[e0[i]] = 1;
			is_rim[e1[i]] = 1;
		}
	}

	rim_count = 0;
	for (i = 0; i < vcount; i++)
	{
		if (is_rim[i])
			rim_count++;
	}
	if (rim_count < 8L)
		goto fail;

	rim_list = (struct frag_rim_angle *)malloc((size_t)rim_count * sizeof(*rim_list));
	cur_rim = (long *)malloc((size_t)rim_count * sizeof(long));
	rim_dir = (double *)malloc((size_t)rim_count * 2UL * sizeof(double));
	if (!rim_list || !cur_rim || !rim_dir)
		goto fail;

	k = 0;
	for (i = 0; i < vcount; i++)
	{
		if (is_rim[i])
		{
			rim_list[k].vert = i;
			rim_list[k].angle = atan2(P[i * 3 + 1], P[i * 3 + 0]);
			k++;
		}
	}
	qsort(rim_list, (size_t)rim_count, sizeof(*rim_list), frag_rim_angle_cmp);

	for (k = 0; k < rim_count; k++)
	{
		long vi = rim_list[k].vert;
		double dx = P[vi * 3 + 0];
		double dy = P[vi * 3 + 1];

		frag_unit2(&dx, &dy);
		rim_dir[k * 2 + 0] = dx;
		rim_dir[k * 2 + 1] = dy;
		P[vi * 3 + 0] = dx * 0.237;
		P[vi * 3 + 1] = dy * 0.237;
		P[vi * 3 + 2] = 0.309;
		cur_rim[k] = vi;
	}

	frag_safe_free(rim_list); rim_list = NULL;
	frag_safe_free(is_rim); is_rim = NULL;
	frag_safe_free(tri_edge); tri_edge = NULL;
	frag_safe_free(ecnt); ecnt = NULL;
	frag_safe_free(e1); e1 = NULL;
	frag_safe_free(e0); e0 = NULL;

	/* Append 7 collar skirt rings */
	{
		long final_vcount = vcount + 7L * rim_count;
		long final_fcount = fcount + 7L * 2L * rim_count;
		double *big_P;
		long *big_F;

		if (final_vcount >= FRAG_MAX_VERTS)
			goto fail;

		big_P = (double *)realloc(P, (size_t)final_vcount * 3UL * sizeof(double));
		if (!big_P)
			goto fail;
		P = big_P;

		big_F = (long *)realloc(F, (size_t)final_fcount * 3UL * sizeof(long));
		if (!big_F)
			goto fail;
		F = big_F;

		for (ring = 0; ring < 7L; ring++)
		{
			double rad = g_frag_skirt[ring][0];
			double hgt = g_frag_skirt[ring][1];
			long row_base = vcount;

			for (k = 0; k < rim_count; k++)
			{
				P[(row_base + k) * 3 + 0] = rim_dir[k * 2 + 0] * rad;
				P[(row_base + k) * 3 + 1] = rim_dir[k * 2 + 1] * rad;
				P[(row_base + k) * 3 + 2] = hgt;
			}
			vcount += rim_count;

			/* Emit skirt quads with Halo CW outward winding:
			 * (rim[k], row[k+1], row[k]) and (rim[k], rim[k+1], row[k+1]) */
			for (k = 0; k < rim_count; k++)
			{
				long kn = (k + 1L) % rim_count;
				long r0 = cur_rim[k];
				long r1 = cur_rim[kn];
				long w0 = row_base + k;
				long w1 = row_base + kn;

				F[fcount * 3 + 0] = r0;
				F[fcount * 3 + 1] = w1;
				F[fcount * 3 + 2] = w0;
				fcount++;

				F[fcount * 3 + 0] = r0;
				F[fcount * 3 + 1] = r1;
				F[fcount * 3 + 2] = w1;
				fcount++;
			}

			for (k = 0; k < rim_count; k++)
				cur_rim[k] = row_base + k;
		}
	}

	frag_safe_free(rim_dir); rim_dir = NULL;
	frag_safe_free(cur_rim); cur_rim = NULL;

	/* 6. Angle-weighted smooth outward vertex normals (CW Halo convention:
	 *    outward face normal is cross(v2 - v0, v1 - v0)). Both the subdivided
	 *    body and the 7-ring collar skirt already share consistent CW outward
	 *    manifold orientation. */
	N = (double *)calloc((size_t)vcount * 3UL, sizeof(double));
	if (!N)
		goto fail;

	for (t = 0; t < fcount; t++)
	{
		long vi[3];
		double fn[3];
		double e1x, e1y, e1z, e2x, e2y, e2z;
		int c_idx;

		vi[0] = F[t * 3 + 0];
		vi[1] = F[t * 3 + 1];
		vi[2] = F[t * 3 + 2];

		e1x = P[vi[1] * 3 + 0] - P[vi[0] * 3 + 0];
		e1y = P[vi[1] * 3 + 1] - P[vi[0] * 3 + 1];
		e1z = P[vi[1] * 3 + 2] - P[vi[0] * 3 + 2];
		e2x = P[vi[2] * 3 + 0] - P[vi[0] * 3 + 0];
		e2y = P[vi[2] * 3 + 1] - P[vi[0] * 3 + 1];
		e2z = P[vi[2] * 3 + 2] - P[vi[0] * 3 + 2];

		frag_cross(e2x, e2y, e2z, e1x, e1y, e1z, &fn[0], &fn[1], &fn[2]);
		if (frag_unit3(fn) <= 1e-12)
			continue;

		for (c_idx = 0; c_idx < 3; c_idx++)
		{
			long v0 = vi[c_idx];
			long v1 = vi[(c_idx + 1) % 3];
			long v2 = vi[(c_idx + 2) % 3];
			double d1[3], d2[3], cos_a, ang;

			d1[0] = P[v1 * 3 + 0] - P[v0 * 3 + 0];
			d1[1] = P[v1 * 3 + 1] - P[v0 * 3 + 1];
			d1[2] = P[v1 * 3 + 2] - P[v0 * 3 + 2];
			d2[0] = P[v2 * 3 + 0] - P[v0 * 3 + 0];
			d2[1] = P[v2 * 3 + 1] - P[v0 * 3 + 1];
			d2[2] = P[v2 * 3 + 2] - P[v0 * 3 + 2];
			frag_unit3(d1);
			frag_unit3(d2);
			cos_a = frag_clamp(d1[0] * d2[0] + d1[1] * d2[1] + d1[2] * d2[2], -1.0, 1.0);
			ang = acos(cos_a);

			N[v0 * 3 + 0] += fn[0] * ang;
			N[v0 * 3 + 1] += fn[1] * ang;
			N[v0 * 3 + 2] += fn[2] * ang;
		}
	}

	/* 7. Pack outputs in Halo model space + rigid object-space (side, h) UVs */
	res_pos = (float *)malloc((size_t)vcount * 3UL * sizeof(float));
	res_nrm = (float *)malloc((size_t)vcount * 3UL * sizeof(float));
	res_uv = (float *)malloc((size_t)vcount * 2UL * sizeof(float));
	res_tris = (unsigned short *)malloc((size_t)fcount * 3UL * sizeof(unsigned short));
	if (!res_pos || !res_nrm || !res_uv || !res_tris)
		goto fail;

	for (i = 0; i < vcount; i++)
	{
		double p_can[3], n_can[3], local_studio[3], p_h[3], n_h[3];
		double side, h_val;

		p_can[0] = P[i * 3 + 0];
		p_can[1] = P[i * 3 + 1];
		p_can[2] = P[i * 3 + 2];

		n_can[0] = N[i * 3 + 0];
		n_can[1] = N[i * 3 + 1];
		n_can[2] = N[i * 3 + 2];
		if (frag_unit3(n_can) <= 1e-9)
		{
			n_can[0] = 0.0;
			n_can[1] = 0.0;
			n_can[2] = 1.0;
		}

		frag_canonical_dir_to_halo(p_can, local_studio);
		p_h[0] = g_frag_halo_center[0] + local_studio[0] * g_frag_inv_scale;
		p_h[1] = g_frag_halo_center[1] + local_studio[1] * g_frag_inv_scale;
		p_h[2] = g_frag_halo_center[2] + local_studio[2] * g_frag_inv_scale;

		frag_canonical_dir_to_halo(n_can, n_h);
		frag_unit3(n_h);

		/* Exact object-space coordinates for fpw_apply_frag_grenade() profile 1:
		 * u = (side + 0.27) / 0.84, v = h / 0.70, strictly in [0, 1]. */
		side = local_studio[0] * g_frag_side_axis[0] +
			local_studio[1] * g_frag_side_axis[1] +
			local_studio[2] * g_frag_side_axis[2];
		h_val = p_can[2];

		res_pos[i * 3 + 0] = (float)p_h[0];
		res_pos[i * 3 + 1] = (float)p_h[1];
		res_pos[i * 3 + 2] = (float)p_h[2];

		res_nrm[i * 3 + 0] = (float)n_h[0];
		res_nrm[i * 3 + 1] = (float)n_h[1];
		res_nrm[i * 3 + 2] = (float)n_h[2];

		res_uv[i * 2 + 0] = (float)frag_clamp((side + 0.27) / 0.84, 0.0, 1.0);
		res_uv[i * 2 + 1] = (float)frag_clamp(h_val / 0.70, 0.0, 1.0);
	}

	for (t = 0; t < fcount; t++)
	{
		res_tris[t * 3 + 0] = (unsigned short)F[t * 3 + 0];
		res_tris[t * 3 + 1] = (unsigned short)F[t * 3 + 1];
		res_tris[t * 3 + 2] = (unsigned short)F[t * 3 + 2];
	}

	frag_safe_free(N);
	frag_safe_free(F);
	frag_safe_free(P);

	*out_pos = res_pos;
	*out_nrm = res_nrm;
	*out_uv = res_uv;
	*out_vcount = vcount;
	*out_tris = res_tris;
	*out_tcount = fcount;
	return 1;

fail:
	frag_safe_free(res_tris);
	frag_safe_free(res_uv);
	frag_safe_free(res_nrm);
	frag_safe_free(res_pos);
	frag_safe_free(N);
	frag_safe_free(rim_dir);
	frag_safe_free(cur_rim);
	frag_safe_free(rim_list);
	frag_safe_free(is_rim);
	frag_safe_free(tri_edge);
	frag_safe_free(ecnt);
	frag_safe_free(e1);
	frag_safe_free(e0);
	frag_safe_free(weld_map);
	frag_safe_free(F);
	frag_safe_free(P);
	return 0;
}
