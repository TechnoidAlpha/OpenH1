/*
SCENERY_BANSHEE.C

Strict C89 (gnu89) runtime map-load geometry refinement for the Type-26 GSA
Covenant Banshee (faithful port of Astra's Banshee R3 study:
covenant-air/make.py, r2/make.py, r2/etch.py, banshee/r3/form.py,
banshee/r3/contour.py):
1. Base barycentric subdivision (div=3 on LOD4, div=2 on LOD3) with continuous
   curved-edge cubic Hermite hull smoothing (clamp 0.047, scale 0.93) and
   hard-edge normal beveling (width 0.006, blend 0.96) plus watertight
   area-preserving pullback.
2. Conformal 3x3 sub-refinement (zero T-junctions) on R3 sculpted relief zones
   (wing pivot barrel/flange, corrugated forward canopy sill, recessed service
   studs, and double-sided stern fins).
3. R2 analytic etched cut-line relief across all 18 traced panel seam curves in
   512-texel atlas space (scale 0.00172), with shared-position welding,
   chart-boundary conflict rejection (> 0.00015), and 21-step orientation-
   preserving area backoff (0.56 / 0.52).
4. R3 sculpted relief (wing pivot flange/bore/ridge, corrugated forward canopy
   sill ribs, two recessed service studs) combined with Catmull-Rom stern fin
   silhouette rounding on both rudders, 40-step orientation-preserving area
   backoff (0.45 / 0.55), and displacement-delta normal updates.
5. Preserves Halo CE front-face winding, raw unscaled UVs, orthogonalized TBN
   with handedness, all 4 animated skeleton bone nodes and top-2 weights, and
   strict uint16 vertex index limits.
*/

#ifndef SCENERY_BANSHEE_STANDALONE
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
#define halo_exp(x) exp(x)
#define halo_cos(x) cos(x)
#endif

#include "scenery_banshee.h"

#include <float.h>
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* ---------- constants & internal structs */

#define BANSHEE_MAX_VERTS 60000L
#define BANSHEE_DEGEN_AREA_EPS 1.0e-12
#define BANSHEE_WELD_QUANT 1000000.0
#define BANSHEE_FIN_SAMPLES_PER_SEG 32
#define BANSHEE_FIN_TOTAL_SAMPLES (10 * BANSHEE_FIN_SAMPLES_PER_SEG + 1)

struct banshee_sv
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

struct banshee_tri
{
	struct banshee_sv v[3];
	unsigned char refine;
};

struct banshee_pt2
{
	double x;
	double y;
};

struct banshee_weld_table
{
	long *buckets;
	long bucket_mask;
	long *next;
	long *qx;
	long *qy;
	long *qz;
	short *qnode;
	long count;
	long cap;
};

struct banshee_edge_rec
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

struct banshee_edge_map
{
	long *buckets;
	long bucket_mask;
	long *next;
	struct banshee_edge_rec *recs;
	long count;
	long cap;
};

struct banshee_vdedup
{
	long *buckets;
	long bucket_mask;
	long *next;
	struct model_vertex_uncompressed *verts;
	long count;
	long cap;
};

/* ---------- small math & string helpers */

static void banshee_safe_free(void *ptr)
{
	if (ptr)
		free(ptr);
}

static int banshee_is_finite(double v)
{
	return (v == v && v >= -DBL_MAX && v <= DBL_MAX);
}

static double banshee_fabs(double x)
{
	return (x < 0.0) ? -x : x;
}

static double banshee_floor(double x)
{
	long i = (long)x;

	if ((double)i > x)
		i--;
	return (double)i;
}

static double banshee_fract(double x)
{
	return x - banshee_floor(x);
}

static double banshee_clamp(double x, double lo, double hi)
{
	if (x < lo)
		return lo;
	if (x > hi)
		return hi;
	return x;
}

static double banshee_min(double a, double b)
{
	return (a < b) ? a : b;
}

static double banshee_max(double a, double b)
{
	return (a > b) ? a : b;
}

/* Matches NumPy smooth(a, b, d) from banshee/r3/form.py (handles both a < b and a > b). */
static double banshee_smooth(double a, double b, double d)
{
	double denom = b - a;
	double t;

	if (banshee_fabs(denom) < 1.0e-12)
		return (d >= b) ? 1.0 : 0.0;
	t = banshee_clamp((d - a) / denom, 0.0, 1.0);
	return t * t * (3.0 - 2.0 * t);
}

static double banshee_hypot(double a, double b)
{
	return sqrt(a * a + b * b);
}

static void banshee_normalize3(double *x, double *y, double *z)
{
	double len2 = (*x) * (*x) + (*y) * (*y) + (*z) * (*z);

	if (len2 > 1.0e-24)
	{
		double inv = 1.0 / sqrt(len2);

		*x *= inv;
		*y *= inv;
		*z *= inv;
	}
	else
	{
		*x = 0.0;
		*y = 0.0;
		*z = 1.0;
	}
}

static void banshee_cross3(
	double ax, double ay, double az,
	double bx, double by, double bz,
	double *cx, double *cy, double *cz)
{
	*cx = ay * bz - az * by;
	*cy = az * bx - ax * bz;
	*cz = ax * by - ay * bx;
}

static double banshee_dot3(
	double ax, double ay, double az,
	double bx, double by, double bz)
{
	return ax * bx + ay * by + az * bz;
}

static void banshee_fold_path(char const *src, char *dst, size_t dst_size)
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

/* ---------- 2D distance helpers (exact covenant-air/r2/etch.py curves) */

static double banshee_seg_dist2(double x, double y, double ax, double ay, double bx, double by)
{
	double ux = bx - ax;
	double uy = by - ay;
	double d2 = ux * ux + uy * uy;
	double w = 0.0;
	double dx, dy;

	if (d2 > 1.0e-14)
		w = banshee_clamp(((x - ax) * ux + (y - ay) * uy) / d2, 0.0, 1.0);
	dx = x - ax - w * ux;
	dy = y - ay - w * uy;
	return dx * dx + dy * dy;
}

static void banshee_polyline_min_dist2(
	double x, double y,
	struct banshee_pt2 const *pts, int count,
	double *best_d2)
{
	int i;

	for (i = 0; i + 1 < count; i++)
	{
		double d2 = banshee_seg_dist2(x, y, pts[i].x, pts[i].y, pts[i + 1].x, pts[i + 1].y);

		if (d2 < *best_d2)
			*best_d2 = d2;
	}
}

/* Exact Catmull-Rom 8-step subdivision matching etch.py::dense(knots). */
static void banshee_catmull_min_dist2(
	double x, double y,
	struct banshee_pt2 const *knots, int n,
	double *best_d2)
{
	int seg;

	for (seg = 0; seg + 1 < n; seg++)
	{
		struct banshee_pt2 a = knots[(seg > 0) ? (seg - 1) : 0];
		struct banshee_pt2 b = knots[seg];
		struct banshee_pt2 c = knots[seg + 1];
		struct banshee_pt2 d = knots[(seg + 2 < n) ? (seg + 2) : (n - 1)];
		double px = b.x;
		double py = b.y;
		int step;

		for (step = 1; step <= 8; step++)
		{
			double t = (double)step * 0.125;
			double t2 = t * t;
			double t3 = t2 * t;
			double nx = b.x + 0.5 * ((c.x - a.x) * t
				+ (2.0 * a.x - 5.0 * b.x + 4.0 * c.x - d.x) * t2
				+ (3.0 * (b.x - c.x) - a.x + d.x) * t3);
			double ny = b.y + 0.5 * ((c.y - a.y) * t
				+ (2.0 * a.y - 5.0 * b.y + 4.0 * c.y - d.y) * t2
				+ (3.0 * (b.y - c.y) - a.y + d.y) * t3);
			double d2 = banshee_seg_dist2(x, y, px, py, nx, ny);

			if (d2 < *best_d2)
				*best_d2 = d2;
			px = nx;
			py = ny;
		}
	}
}

/* Exact Banshee cut-line SDF in 512-texel atlas space (clamped to [0, 6]),
 * ported verbatim from covenant-air/r2/etch.py lines 45-75. */
static double banshee_etch_cut_dist(double x, double y)
{
	static const struct banshee_pt2 k_boundary[19] = {
		{ 9.0, 131.0 }, { 16.0, 112.0 }, { 33.0, 93.0 }, { 55.0, 78.0 },
		{ 83.0, 64.0 }, { 116.0, 58.0 }, { 145.0, 59.0 }, { 173.0, 61.0 },
		{ 218.0, 64.0 }, { 250.0, 65.0 }, { 276.0, 62.0 }, { 313.0, 61.0 },
		{ 334.0, 65.0 }, { 356.0, 59.0 }, { 389.0, 60.0 }, { 441.0, 65.0 },
		{ 458.0, 62.0 }, { 469.0, 52.0 }, { 476.0, 38.0 }
	};
	static const struct banshee_pt2 k_inset_a[13] = {
		{ 43.0, 167.0 }, { 45.0, 130.0 }, { 77.0, 113.0 }, { 104.0, 94.0 },
		{ 129.0, 90.0 }, { 133.0, 94.0 }, { 132.0, 99.0 }, { 144.0, 99.0 },
		{ 145.0, 102.0 }, { 161.0, 99.0 }, { 166.0, 116.0 }, { 103.0, 138.0 },
		{ 43.0, 167.0 }
	};
	static const struct banshee_pt2 k_canopy_rear[6] = {
		{ 222.0, 114.0 }, { 236.0, 103.0 }, { 260.0, 91.0 },
		{ 278.0, 87.0 }, { 304.0, 90.0 }, { 323.0, 96.0 }
	};
	static const struct banshee_pt2 k_sweep[9] = {
		{ 364.0, 114.0 }, { 412.0, 112.0 }, { 448.0, 127.0 }, { 465.0, 149.0 },
		{ 470.0, 170.0 }, { 441.0, 170.0 }, { 427.0, 190.0 }, { 403.0, 232.0 },
		{ 377.0, 277.0 }
	};
	static const struct banshee_pt2 k_fairing_vert[2] = {
		{ 376.0, 134.0 }, { 376.0, 277.0 }
	};
	static const struct banshee_pt2 k_slot_l[4] = {
		{ 217.0, 154.0 }, { 217.0, 206.0 }, { 229.0, 206.0 }, { 229.0, 154.0 }
	};
	static const struct banshee_pt2 k_slot_r[4] = {
		{ 239.0, 154.0 }, { 239.0, 206.0 }, { 251.0, 206.0 }, { 251.0, 154.0 }
	};
	static const struct banshee_pt2 k_side_in_l[14] = {
		{ 71.0, 213.0 }, { 75.0, 198.0 }, { 100.0, 182.0 }, { 124.0, 177.0 },
		{ 161.0, 176.0 }, { 177.0, 177.0 }, { 180.0, 183.0 }, { 172.0, 197.0 },
		{ 152.0, 220.0 }, { 140.0, 229.0 }, { 136.0, 240.0 }, { 120.0, 236.0 },
		{ 74.0, 230.0 }, { 71.0, 213.0 }
	};
	static const struct banshee_pt2 k_side_in_r[8] = {
		{ 250.0, 222.0 }, { 260.0, 208.0 }, { 295.0, 182.0 }, { 315.0, 179.0 },
		{ 366.0, 179.0 }, { 365.0, 193.0 }, { 335.0, 224.0 }, { 250.0, 222.0 }
	};
	static const struct banshee_pt2 k_side_mid[6] = {
		{ 147.0, 156.0 }, { 188.0, 161.0 }, { 207.0, 170.0 },
		{ 244.0, 175.0 }, { 276.0, 173.0 }, { 300.0, 160.0 }
	};
	static const struct banshee_pt2 k_side_step[4] = {
		{ 194.0, 170.0 }, { 195.0, 232.0 }, { 211.0, 232.0 }, { 211.0, 253.0 }
	};
	static const struct banshee_pt2 k_side_low[4] = {
		{ 82.0, 271.0 }, { 108.0, 259.0 }, { 119.0, 257.0 }, { 139.0, 259.0 }
	};
	static const struct banshee_pt2 k_wing_hi[9] = {
		{ 18.0, 329.0 }, { 18.0, 362.0 }, { 38.0, 364.0 }, { 64.0, 365.0 },
		{ 90.0, 364.0 }, { 131.0, 350.0 }, { 165.0, 336.0 }, { 195.0, 327.0 },
		{ 220.0, 324.0 }
	};
	static const struct banshee_pt2 k_wing_lo[8] = {
		{ 10.0, 415.0 }, { 38.0, 410.0 }, { 85.0, 410.0 }, { 118.0, 400.0 },
		{ 155.0, 383.0 }, { 191.0, 363.0 }, { 219.0, 348.0 }, { 249.0, 334.0 }
	};
	static const struct banshee_pt2 k_wing_root[2] = {
		{ 10.0, 326.0 }, { 10.0, 427.0 }
	};
	static const struct banshee_pt2 k_wing_stud[6] = {
		{ 247.0, 318.0 }, { 254.0, 313.0 }, { 262.0, 320.0 },
		{ 256.0, 329.0 }, { 248.0, 327.0 }, { 247.0, 318.0 }
	};
	static const struct banshee_pt2 k_spar_hi[11] = {
		{ 151.0, 432.0 }, { 169.0, 447.0 }, { 189.0, 439.0 }, { 217.0, 441.0 },
		{ 235.0, 439.0 }, { 255.0, 437.0 }, { 284.0, 439.0 }, { 306.0, 449.0 },
		{ 327.0, 449.0 }, { 382.0, 445.0 }, { 407.0, 454.0 }
	};
	static const struct banshee_pt2 k_spar_lo[3] = {
		{ 130.0, 477.0 }, { 159.0, 454.0 }, { 175.0, 447.0 }
	};
	double best_d2 = 36.0;

	/* Band 1: canopy / hood (y <= 176) */
	if (y <= 176.0)
	{
		if (x >= 1.0 && x <= 484.0 && y >= 30.0 && y <= 139.0)
			banshee_catmull_min_dist2(x, y, k_boundary, 19, &best_d2);
		if (x >= 35.0 && x <= 174.0 && y >= 82.0 && y <= 175.0)
			banshee_catmull_min_dist2(x, y, k_inset_a, 13, &best_d2);
		if (x >= 214.0 && x <= 331.0 && y >= 79.0 && y <= 122.0)
			banshee_catmull_min_dist2(x, y, k_canopy_rear, 6, &best_d2);
	}
	/* Band 2: side fairing & aft fins (y in [104, 286]) */
	if (y >= 104.0 && y <= 286.0)
	{
		if (x >= 356.0 && x <= 478.0)
			banshee_catmull_min_dist2(x, y, k_sweep, 9, &best_d2);
		if (x >= 368.0 && x <= 384.0 && y >= 126.0 && y <= 285.0)
			banshee_polyline_min_dist2(x, y, k_fairing_vert, 2, &best_d2);
		if (x >= 209.0 && x <= 237.0 && y >= 146.0 && y <= 214.0)
			banshee_polyline_min_dist2(x, y, k_slot_l, 4, &best_d2);
		if (x >= 231.0 && x <= 259.0 && y >= 146.0 && y <= 214.0)
			banshee_polyline_min_dist2(x, y, k_slot_r, 4, &best_d2);
		if (x >= 63.0 && x <= 188.0 && y >= 168.0 && y <= 248.0)
			banshee_catmull_min_dist2(x, y, k_side_in_l, 14, &best_d2);
		if (x >= 242.0 && x <= 374.0 && y >= 171.0 && y <= 232.0)
			banshee_catmull_min_dist2(x, y, k_side_in_r, 8, &best_d2);
		if (x >= 139.0 && x <= 308.0 && y >= 148.0 && y <= 183.0)
			banshee_catmull_min_dist2(x, y, k_side_mid, 6, &best_d2);
		if (x >= 186.0 && x <= 219.0 && y >= 162.0 && y <= 261.0)
			banshee_polyline_min_dist2(x, y, k_side_step, 4, &best_d2);
		if (x >= 74.0 && x <= 147.0 && y >= 249.0 && y <= 279.0)
			banshee_polyline_min_dist2(x, y, k_side_low, 4, &best_d2);
	}
	/* Band 3: upper wing chart (x <= 272, y >= 305) */
	if (x <= 272.0 && y >= 305.0)
	{
		if (x >= 10.0 && x <= 228.0 && y >= 316.0 && y <= 373.0)
			banshee_catmull_min_dist2(x, y, k_wing_hi, 9, &best_d2);
		if (x >= 2.0 && x <= 257.0 && y >= 326.0 && y <= 423.0)
			banshee_catmull_min_dist2(x, y, k_wing_lo, 8, &best_d2);
		if (x >= 2.0 && x <= 18.0 && y >= 318.0 && y <= 435.0)
			banshee_polyline_min_dist2(x, y, k_wing_root, 2, &best_d2);
		if (x >= 239.0 && x <= 270.0 && y >= 305.0 && y <= 337.0)
			banshee_catmull_min_dist2(x, y, k_wing_stud, 6, &best_d2);
	}
	/* Band 4: rear spar chart (x >= 122, y >= 424) */
	if (x >= 122.0 && y >= 424.0)
	{
		if (x >= 143.0 && x <= 415.0 && y >= 424.0 && y <= 462.0)
			banshee_catmull_min_dist2(x, y, k_spar_hi, 11, &best_d2);
		if (x >= 122.0 && x <= 183.0 && y >= 439.0 && y <= 485.0)
			banshee_polyline_min_dist2(x, y, k_spar_lo, 3, &best_d2);
	}

	return (best_d2 < 36.0) ? sqrt(best_d2) : 6.0;
}

/* Exact Banshee R3 sculpted surface relief height along normal (banshee/r3/form.py). */
static double banshee_r3_form_lift(double x, double y)
{
	double lift = 0.0;

	/* Wing pivot flange, bore recess, collar ridge, and barrel bridge */
	if (x < 42.0 && y > 370.0 && y < 444.0)
	{
		double r = banshee_hypot(x - 8.6, (y - 406.45) * 0.927);
		double flange = banshee_smooth(9.0, 12.0, r) * banshee_smooth(19.0, 16.0, r);
		double r_ring = (r - 20.2) * 0.5;
		double x_bar = (x - 10.0) / 3.2;

		lift += (0.007 * flange
			- 0.006 * banshee_smooth(11.0, 7.0, r)
			+ 0.005 * halo_exp(-(r_ring * r_ring))) * banshee_smooth(7.0, 13.0, x);
		lift += halo_exp(-(x_bar * x_bar))
			* banshee_smooth(23.0, 16.0, banshee_fabs(y - 406.45)) * 0.008;
	}
	/* Corrugated forward canopy sill ribs */
	if (x > 54.0 && x < 158.0 && y > 88.0 && y < 164.0)
	{
		double t = x - 106.0;
		double d = y - 113.1 + 0.31 * t - 0.008 * t * t;

		lift += banshee_smooth(47.0, 38.0, banshee_fabs(t))
			* banshee_smooth(9.0, 6.0, banshee_fabs(d))
			* (0.0036 * halo_cos(0.698 * (t - 0.26 * d)) - 0.0017);
	}
	/* Two sculpted service studs at (253, 323) and (142, 417) */
	if (x > 239.0 && x < 267.0 && y > 309.0 && y < 337.0)
	{
		double r = banshee_hypot(x - 253.0, y - 323.0);
		double e1 = (r - 4.0) / 1.6;
		double e2 = r / 2.6;

		lift += 0.0035 * halo_exp(-(e1 * e1)) - 0.0029 * halo_exp(-(e2 * e2));
	}
	if (x > 128.0 && x < 156.0 && y > 403.0 && y < 431.0)
	{
		double r = banshee_hypot(x - 142.0, y - 417.0);
		double e1 = (r - 4.0) / 1.6;
		double e2 = r / 2.6;

		lift += 0.0035 * halo_exp(-(e1 * e1)) - 0.0029 * halo_exp(-(e2 * e2));
	}
	return lift;
}

/* ---------- vertex & bone helpers */

static void banshee_add_bone_weight(short *ids, double *ws, int *count, short node, double weight)
{
	int i;

	if (node < 0 || weight <= 1.0e-6)
		return;
	for (i = 0; i < *count; i++)
	{
		if (ids[i] == node)
		{
			ws[i] += weight;
			return;
		}
	}
	if (*count < 6)
	{
		ids[*count] = node;
		ws[*count] = weight;
		(*count)++;
	}
}

static struct banshee_sv banshee_sv_bary(
	struct banshee_sv const *a,
	struct banshee_sv const *b,
	struct banshee_sv const *c,
	double wa, double wb, double wc)
{
	struct banshee_sv out;
	short ids[6];
	double ws[6];
	int count = 0;
	int i, j;

	out.px = wa * a->px + wb * b->px + wc * c->px;
	out.py = wa * a->py + wb * b->py + wc * c->py;
	out.pz = wa * a->pz + wb * b->pz + wc * c->pz;
	out.nx = wa * a->nx + wb * b->nx + wc * c->nx;
	out.ny = wa * a->ny + wb * b->ny + wc * c->ny;
	out.nz = wa * a->nz + wb * b->nz + wc * c->nz;
	banshee_normalize3(&out.nx, &out.ny, &out.nz);
	out.tx = wa * a->tx + wb * b->tx + wc * c->tx;
	out.ty = wa * a->ty + wb * b->ty + wc * c->ty;
	out.tz = wa * a->tz + wb * b->tz + wc * c->tz;
	out.bx = wa * a->bx + wb * b->bx + wc * c->bx;
	out.by = wa * a->by + wb * b->by + wc * c->by;
	out.bz = wa * a->bz + wb * b->bz + wc * c->bz;
	out.u = wa * a->u + wb * b->u + wc * c->u;
	out.v = wa * a->v + wb * b->v + wc * c->v;
	out.tex_x = wa * a->tex_x + wb * b->tex_x + wc * c->tex_x;
	out.tex_y = wa * a->tex_y + wb * b->tex_y + wc * c->tex_y;

	banshee_add_bone_weight(ids, ws, &count, a->nodes[0], wa * (double)a->node_weights[0]);
	banshee_add_bone_weight(ids, ws, &count, a->nodes[1], wa * (double)a->node_weights[1]);
	banshee_add_bone_weight(ids, ws, &count, b->nodes[0], wb * (double)b->node_weights[0]);
	banshee_add_bone_weight(ids, ws, &count, b->nodes[1], wb * (double)b->node_weights[1]);
	banshee_add_bone_weight(ids, ws, &count, c->nodes[0], wc * (double)c->node_weights[0]);
	banshee_add_bone_weight(ids, ws, &count, c->nodes[1], wc * (double)c->node_weights[1]);

	for (i = 0; i < count; i++)
	{
		for (j = i + 1; j < count; j++)
		{
			if (ws[j] > ws[i])
			{
				double tw = ws[i];
				short tn = ids[i];

				ws[i] = ws[j];
				ids[i] = ids[j];
				ws[j] = tw;
				ids[j] = tn;
			}
		}
	}

	if (count == 0)
	{
		out.nodes[0] = a->nodes[0];
		out.nodes[1] = a->nodes[1];
		out.node_weights[0] = a->node_weights[0];
		out.node_weights[1] = a->node_weights[1];
	}
	else if (count == 1 || ws[1] <= 1.0e-5)
	{
		out.nodes[0] = ids[0];
		out.nodes[1] = -1;
		out.node_weights[0] = 1.0f;
		out.node_weights[1] = 0.0f;
	}
	else
	{
		double sum = ws[0] + ws[1];
		double f0 = (sum > 1.0e-9) ? (ws[0] / sum) : 1.0;

		out.nodes[0] = ids[0];
		out.nodes[1] = ids[1];
		out.node_weights[0] = (real)f0;
		out.node_weights[1] = (real)(1.0 - f0);
	}
	return out;
}

static void banshee_sv_to_model(struct banshee_sv const *s, struct model_vertex_uncompressed *d)
{
	double nx = s->nx, ny = s->ny, nz = s->nz;
	double tx = s->tx, ty = s->ty, tz = s->tz;
	double bx = s->bx, by = s->by, bz = s->bz;
	double dot_nt, cx, cy, cz, hand;

	banshee_normalize3(&nx, &ny, &nz);
	dot_nt = banshee_dot3(nx, ny, nz, tx, ty, tz);
	tx -= nx * dot_nt;
	ty -= ny * dot_nt;
	tz -= nz * dot_nt;
	if (tx * tx + ty * ty + tz * tz < 1.0e-12)
	{
		if (banshee_fabs(nz) < 0.9)
			banshee_cross3(nx, ny, nz, 0.0, 0.0, 1.0, &tx, &ty, &tz);
		else
			banshee_cross3(nx, ny, nz, 0.0, 1.0, 0.0, &tx, &ty, &tz);
	}
	banshee_normalize3(&tx, &ty, &tz);
	banshee_cross3(nx, ny, nz, tx, ty, tz, &cx, &cy, &cz);
	hand = (banshee_dot3(cx, cy, cz, bx, by, bz) < 0.0) ? -1.0 : 1.0;
	bx = cx * hand;
	by = cy * hand;
	bz = cz * hand;
	banshee_normalize3(&bx, &by, &bz);

	d->position.x = (real)s->px;
	d->position.y = (real)s->py;
	d->position.z = (real)s->pz;
	d->normal.i = (real)nx;
	d->normal.j = (real)ny;
	d->normal.k = (real)nz;
	d->tangent.i = (real)tx;
	d->tangent.j = (real)ty;
	d->tangent.k = (real)tz;
	d->binormal.i = (real)bx;
	d->binormal.j = (real)by;
	d->binormal.k = (real)bz;
	d->texcoord.x = (real)s->u;
	d->texcoord.y = (real)s->v;
	d->nodes[0] = s->nodes[0];
	d->nodes[1] = s->nodes[1];
	d->node_weights[0] = s->node_weights[0];
	d->node_weights[1] = s->node_weights[1];
}

/* ---------- hash tables: position welding (node-aware), edge adjacency, vertex dedup */

static unsigned long banshee_hash4l(long a, long b, long c, long d)
{
	unsigned long h = (unsigned long)a * 73856093UL
		^ (unsigned long)b * 19349663UL
		^ (unsigned long)c * 83492791UL
		^ (unsigned long)d * 2654435761UL;

	h ^= (h >> 16);
	h *= 0x7feb352dUL;
	h ^= (h >> 15);
	return h;
}

static unsigned long banshee_hash2l(long a, long b)
{
	unsigned long h = (unsigned long)a * 2654435761UL
		^ (unsigned long)b * 2246822519UL;

	h ^= (h >> 16);
	h *= 0x85ebca6bUL;
	h ^= (h >> 13);
	return h;
}

static long banshee_next_pow2(long v)
{
	long p = 16L;

	while (p < v && p < (1L << 22))
		p <<= 1;
	return p;
}

static int banshee_weld_init(struct banshee_weld_table *wt, long cap)
{
	long nb = banshee_next_pow2(cap * 2L);
	long i;

	memset(wt, 0, sizeof(*wt));
	wt->buckets = (long *)malloc((size_t)nb * sizeof(long));
	wt->next = (long *)malloc((size_t)cap * sizeof(long));
	wt->qx = (long *)malloc((size_t)cap * sizeof(long));
	wt->qy = (long *)malloc((size_t)cap * sizeof(long));
	wt->qz = (long *)malloc((size_t)cap * sizeof(long));
	wt->qnode = (short *)malloc((size_t)cap * sizeof(short));
	if (!wt->buckets || !wt->next || !wt->qx || !wt->qy || !wt->qz || !wt->qnode)
	{
		banshee_safe_free(wt->buckets);
		banshee_safe_free(wt->next);
		banshee_safe_free(wt->qx);
		banshee_safe_free(wt->qy);
		banshee_safe_free(wt->qz);
		banshee_safe_free(wt->qnode);
		memset(wt, 0, sizeof(*wt));
		return 0;
	}
	for (i = 0; i < nb; i++)
		wt->buckets[i] = -1L;
	wt->bucket_mask = nb - 1L;
	wt->cap = cap;
	wt->count = 0;
	return 1;
}

static void banshee_weld_free(struct banshee_weld_table *wt)
{
	banshee_safe_free(wt->buckets);
	banshee_safe_free(wt->next);
	banshee_safe_free(wt->qx);
	banshee_safe_free(wt->qy);
	banshee_safe_free(wt->qz);
	banshee_safe_free(wt->qnode);
	memset(wt, 0, sizeof(*wt));
}

static long banshee_weld_pos(
	struct banshee_weld_table *wt,
	double x, double y, double z, short primary_node)
{
	long qx = (long)banshee_floor(x * BANSHEE_WELD_QUANT + 0.5);
	long qy = (long)banshee_floor(y * BANSHEE_WELD_QUANT + 0.5);
	long qz = (long)banshee_floor(z * BANSHEE_WELD_QUANT + 0.5);
	long b = (long)(banshee_hash4l(qx, qy, qz, (long)primary_node) & (unsigned long)wt->bucket_mask);
	long cur = wt->buckets[b];

	while (cur >= 0)
	{
		if (wt->qx[cur] == qx && wt->qy[cur] == qy && wt->qz[cur] == qz &&
			wt->qnode[cur] == primary_node)
			return cur;
		cur = wt->next[cur];
	}
	if (wt->count >= wt->cap)
		return -1L;
	cur = wt->count++;
	wt->qx[cur] = qx;
	wt->qy[cur] = qy;
	wt->qz[cur] = qz;
	wt->qnode[cur] = primary_node;
	wt->next[cur] = wt->buckets[b];
	wt->buckets[b] = cur;
	return cur;
}

static int banshee_emap_init(struct banshee_edge_map *em, long cap)
{
	long nb = banshee_next_pow2(cap * 2L);
	long i;

	memset(em, 0, sizeof(*em));
	em->buckets = (long *)malloc((size_t)nb * sizeof(long));
	em->next = (long *)malloc((size_t)cap * sizeof(long));
	em->recs = (struct banshee_edge_rec *)malloc((size_t)cap * sizeof(struct banshee_edge_rec));
	if (!em->buckets || !em->next || !em->recs)
	{
		banshee_safe_free(em->buckets);
		banshee_safe_free(em->next);
		banshee_safe_free(em->recs);
		memset(em, 0, sizeof(*em));
		return 0;
	}
	for (i = 0; i < nb; i++)
		em->buckets[i] = -1L;
	em->bucket_mask = nb - 1L;
	em->cap = cap;
	em->count = 0;
	return 1;
}

static void banshee_emap_free(struct banshee_edge_map *em)
{
	banshee_safe_free(em->buckets);
	banshee_safe_free(em->next);
	banshee_safe_free(em->recs);
	memset(em, 0, sizeof(*em));
}

static long banshee_emap_add(struct banshee_edge_map *em, long u, long v, long tri, int edge)
{
	long k0 = (u < v) ? u : v;
	long k1 = (u < v) ? v : u;
	int dir = (u < v) ? 1 : 0;
	long b = (long)(banshee_hash2l(k0, k1) & (unsigned long)em->bucket_mask);
	long cur = em->buckets[b];

	while (cur >= 0)
	{
		if (em->recs[cur].k0 == k0 && em->recs[cur].k1 == k1)
		{
			if (em->recs[cur].count == 1)
			{
				em->recs[cur].tri_b = tri;
				em->recs[cur].edge_b = edge;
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
	em->recs[cur].tri_a = tri;
	em->recs[cur].edge_a = edge;
	em->recs[cur].dir_a = dir;
	em->recs[cur].tri_b = -1L;
	em->recs[cur].edge_b = 0;
	em->recs[cur].dir_b = 0;
	em->recs[cur].count = 1;
	em->next[cur] = em->buckets[b];
	em->buckets[b] = cur;
	return cur;
}

static long banshee_emap_find(struct banshee_edge_map const *em, long u, long v)
{
	long k0 = (u < v) ? u : v;
	long k1 = (u < v) ? v : u;
	long b = (long)(banshee_hash2l(k0, k1) & (unsigned long)em->bucket_mask);
	long cur = em->buckets[b];

	while (cur >= 0)
	{
		if (em->recs[cur].k0 == k0 && em->recs[cur].k1 == k1)
			return cur;
		cur = em->next[cur];
	}
	return -1L;
}

static long banshee_vdedup_insert(
	struct banshee_vdedup *vd,
	struct model_vertex_uncompressed const *v)
{
	long qpx = (long)banshee_floor((double)v->position.x * 100000.0 + 0.5);
	long qpy = (long)banshee_floor((double)v->position.y * 100000.0 + 0.5);
	long qpz = (long)banshee_floor((double)v->position.z * 100000.0 + 0.5);
	long qnx = (long)banshee_floor((double)v->normal.i * 1000.0 + 0.5);
	long qny = (long)banshee_floor((double)v->normal.j * 1000.0 + 0.5);
	long qnz = (long)banshee_floor((double)v->normal.k * 1000.0 + 0.5);
	long qu = (long)banshee_floor((double)v->texcoord.x * 10000.0 + 0.5);
	long qv = (long)banshee_floor((double)v->texcoord.y * 10000.0 + 0.5);
	unsigned long h = banshee_hash4l(qpx, qpy, qpz, (long)v->nodes[0])
		^ banshee_hash4l(qnx, qny, qnz, qu ^ (qv * 31L));
	long b = (long)(h & (unsigned long)vd->bucket_mask);
	long cur = vd->buckets[b];

	while (cur >= 0)
	{
		struct model_vertex_uncompressed const *e = &vd->verts[cur];

		if (banshee_fabs((double)e->position.x - (double)v->position.x) < 1.0e-6 &&
			banshee_fabs((double)e->position.y - (double)v->position.y) < 1.0e-6 &&
			banshee_fabs((double)e->position.z - (double)v->position.z) < 1.0e-6 &&
			banshee_fabs((double)e->normal.i - (double)v->normal.i) < 1.0e-3 &&
			banshee_fabs((double)e->normal.j - (double)v->normal.j) < 1.0e-3 &&
			banshee_fabs((double)e->normal.k - (double)v->normal.k) < 1.0e-3 &&
			banshee_fabs((double)e->texcoord.x - (double)v->texcoord.x) < 1.0e-5 &&
			banshee_fabs((double)e->texcoord.y - (double)v->texcoord.y) < 1.0e-5 &&
			e->nodes[0] == v->nodes[0] && e->nodes[1] == v->nodes[1] &&
			banshee_fabs((double)e->node_weights[0] - (double)v->node_weights[0]) < 1.0e-3)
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

/* ---------- conformal 3x3 refinement (zero T-junctions across boundaries) */

static int banshee_tri_needs_subrefine(struct banshee_tri const *t)
{
	double min_u = t->v[0].tex_x, max_u = t->v[0].tex_x;
	double min_v = t->v[0].tex_y, max_v = t->v[0].tex_y;
	double min_x = t->v[0].px, max_ay = banshee_fabs(t->v[0].py);
	double min_z = t->v[0].pz;
	int c;

	for (c = 1; c < 3; c++)
	{
		double ay = banshee_fabs(t->v[c].py);

		if (t->v[c].tex_x < min_u) min_u = t->v[c].tex_x;
		if (t->v[c].tex_x > max_u) max_u = t->v[c].tex_x;
		if (t->v[c].tex_y < min_v) min_v = t->v[c].tex_y;
		if (t->v[c].tex_y > max_v) max_v = t->v[c].tex_y;
		if (t->v[c].px < min_x) min_x = t->v[c].px;
		if (ay > max_ay) max_ay = ay;
		if (t->v[c].pz < min_z) min_z = t->v[c].pz;
	}

	/* Double-sided stern fins (contour.py silhouette rounding) */
	if (min_x < -0.60 && min_z < 1.02 && max_ay > 0.19)
		return 1;

	/* Skip UV wrap-around triangles for 2D chart tests */
	if (max_u - min_u > 256.0 || max_v - min_v > 256.0)
		return 0;

	/* Wing pivot collar & flange */
	if (min_u <= 38.0 && max_v >= 374.0 && min_v <= 440.0)
		return 1;
	/* Corrugated forward canopy sill */
	if (max_u >= 44.0 && min_u <= 164.0 && max_v >= 88.0 && min_v <= 162.0)
		return 1;
	/* Two R3 sculpted service studs: (253, 323) and (142, 417) */
	if (max_u >= 240.0 && min_u <= 266.0 && max_v >= 310.0 && min_v <= 336.0)
		return 1;
	if (max_u >= 129.0 && min_u <= 155.0 && max_v >= 404.0 && min_v <= 430.0)
		return 1;

	return 0;
}

static long banshee_emit_conformal_3x3(
	struct banshee_tri const *src,
	int split_mask,
	struct banshee_tri *dst)
{
	if (split_mask == 7)
	{
		struct banshee_sv g[10];
		static const int faces[9][3] = {
			{ 0, 4, 1 }, { 1, 4, 5 }, { 1, 5, 2 }, { 2, 5, 6 }, { 2, 6, 3 },
			{ 4, 7, 5 }, { 5, 7, 8 }, { 5, 8, 6 },
			{ 7, 9, 8 }
		};
		int j, k, gi = 0, fi;

		for (j = 0; j <= 3; j++)
		{
			for (k = 0; k <= 3 - j; k++)
			{
				double wa = (double)(3 - j - k) / 3.0;
				double wb = (double)j / 3.0;
				double wc = (double)k / 3.0;

				g[gi++] = banshee_sv_bary(&src->v[0], &src->v[1], &src->v[2], wa, wb, wc);
			}
		}
		for (fi = 0; fi < 9; fi++)
		{
			dst[fi].v[0] = g[faces[fi][0]];
			dst[fi].v[1] = g[faces[fi][1]];
			dst[fi].v[2] = g[faces[fi][2]];
			dst[fi].refine = src->refine;
		}
		return 9;
	}
	else if (split_mask == 0)
	{
		dst[0] = *src;
		return 1;
	}
	else
	{
		struct banshee_sv ring[9];
		struct banshee_sv mid = banshee_sv_bary(
			&src->v[0], &src->v[1], &src->v[2],
			1.0 / 3.0, 1.0 / 3.0, 1.0 / 3.0);
		int rn = 0, i;

		ring[rn++] = src->v[0];
		if (split_mask & 1)
		{
			ring[rn++] = banshee_sv_bary(&src->v[0], &src->v[1], &src->v[2], 2.0 / 3.0, 1.0 / 3.0, 0.0);
			ring[rn++] = banshee_sv_bary(&src->v[0], &src->v[1], &src->v[2], 1.0 / 3.0, 2.0 / 3.0, 0.0);
		}
		ring[rn++] = src->v[1];
		if (split_mask & 2)
		{
			ring[rn++] = banshee_sv_bary(&src->v[0], &src->v[1], &src->v[2], 0.0, 2.0 / 3.0, 1.0 / 3.0);
			ring[rn++] = banshee_sv_bary(&src->v[0], &src->v[1], &src->v[2], 0.0, 1.0 / 3.0, 2.0 / 3.0);
		}
		ring[rn++] = src->v[2];
		if (split_mask & 4)
		{
			ring[rn++] = banshee_sv_bary(&src->v[0], &src->v[1], &src->v[2], 1.0 / 3.0, 0.0, 2.0 / 3.0);
			ring[rn++] = banshee_sv_bary(&src->v[0], &src->v[1], &src->v[2], 2.0 / 3.0, 0.0, 1.0 / 3.0);
		}
		for (i = 0; i < rn; i++)
		{
			dst[i].v[0] = mid;
			dst[i].v[1] = ring[i];
			dst[i].v[2] = ring[(i + 1) % rn];
			dst[i].refine = src->refine;
		}
		return (long)rn;
	}
}

/* ---------- stern fin Catmull-Rom curve builder (exact banshee/r3/contour.py) */

static int banshee_build_fin_curve(
	struct banshee_sv const *src_sv,
	long in_vcount,
	struct banshee_pt2 *base_pts,
	struct banshee_pt2 *target_pts)
{
	static const struct banshee_pt2 guide[11] = {
		{ -0.728, 0.958 }, { -0.856, 0.960 }, { -0.959, 0.926 },
		{ -1.036, 0.854 }, { -1.066, 0.740 }, { -1.060, 0.634 },
		{ -1.019, 0.545 }, { -0.958, 0.470 }, { -0.874, 0.416 },
		{ -0.789, 0.386 }, { -0.662, 0.386 }
	};
	struct banshee_pt2 knots[11];
	struct banshee_pt2 a[13];
	long cand_count = 0;
	int k, seg, s, out_idx = 0;

	for (k = 0; k < 11; k++)
	{
		double best_d2 = DBL_MAX;
		double bx = guide[k].x;
		double bz = guide[k].y;
		long i;

		for (i = 0; i < in_vcount; i++)
		{
			if (src_sv[i].px < -0.63 && src_sv[i].pz < 1.0 && src_sv[i].py > 0.21)
			{
				double dx = src_sv[i].px - guide[k].x;
				double dz = src_sv[i].pz - guide[k].y;
				double d2 = dx * dx + dz * dz;

				if (k == 0)
					cand_count++;
				if (d2 < best_d2)
				{
					best_d2 = d2;
					bx = src_sv[i].px;
					bz = src_sv[i].pz;
				}
			}
		}
		/* Snap to exact stock fin vertices on LOD4; preserve guide shape on sparser LOD3. */
		if (best_d2 < 0.02 * 0.02)
		{
			knots[k].x = bx;
			knots[k].y = bz;
		}
		else
		{
			knots[k] = guide[k];
		}
	}
	if (cand_count < 4)
		return 0;

	a[0].x = 2.0 * knots[0].x - knots[1].x;
	a[0].y = 2.0 * knots[0].y - knots[1].y;
	for (k = 0; k < 11; k++)
		a[k + 1] = knots[k];
	a[12].x = 2.0 * knots[10].x - knots[9].x;
	a[12].y = 2.0 * knots[10].y - knots[9].y;

	for (seg = 0; seg < 10; seg++)
	{
		struct banshee_pt2 p = a[seg];
		struct banshee_pt2 q = a[seg + 1];
		struct banshee_pt2 r = a[seg + 2];
		struct banshee_pt2 sp = a[seg + 3];
		int limit = (seg == 9) ? BANSHEE_FIN_SAMPLES_PER_SEG : (BANSHEE_FIN_SAMPLES_PER_SEG - 1);

		for (s = 0; s <= limit; s++)
		{
			double t = (double)s / (double)BANSHEE_FIN_SAMPLES_PER_SEG;
			double t2 = t * t;
			double t3 = t2 * t;

			base_pts[out_idx].x = q.x + (r.x - q.x) * t;
			base_pts[out_idx].y = q.y + (r.y - q.y) * t;
			target_pts[out_idx].x = q.x + 0.5 * ((r.x - p.x) * t
				+ (2.0 * p.x - 5.0 * q.x + 4.0 * r.x - sp.x) * t2
				+ (3.0 * (q.x - r.x) - p.x + sp.x) * t3);
			target_pts[out_idx].y = q.y + 0.5 * ((r.y - p.y) * t
				+ (2.0 * p.y - 5.0 * q.y + 4.0 * r.y - sp.y) * t2
				+ (3.0 * (q.y - r.y) - p.y + sp.y) * t3);
			out_idx++;
		}
	}
	return out_idx;
}

/* ---------- shared-position relief pass (R2 cut lines & R3 form + stern fin) */

static int banshee_apply_relief_passes(
	struct banshee_tri *tris,
	long tcount,
	struct banshee_pt2 const *fin_base,
	struct banshee_pt2 const *fin_target,
	int fin_samples,
	double winding_sign)
{
	struct banshee_weld_table wt;
	long *vix = NULL;
	double *orig_ax = NULL, *orig_ay = NULL, *orig_az = NULL;
	double *min_dx = NULL, *min_dy = NULL, *min_dz = NULL;
	double *max_dx = NULL, *max_dy = NULL, *max_dz = NULL;
	double *off_x = NULL, *off_y = NULL, *off_z = NULL;
	double *w_px = NULL, *w_py = NULL, *w_pz = NULL;
	double *pre_nx = NULL, *pre_ny = NULL, *pre_nz = NULL;
	double *post_nx = NULL, *post_ny = NULL, *post_nz = NULL;
	double *moved = NULL;
	long i, t, iter;
	int pass;
	int ok = 0;

	memset(&wt, 0, sizeof(wt));
	if (!banshee_weld_init(&wt, tcount * 3L + 64L))
		goto cleanup;
	vix = (long *)malloc((size_t)(tcount * 3L) * sizeof(long));
	orig_ax = (double *)malloc((size_t)tcount * sizeof(double));
	orig_ay = (double *)malloc((size_t)tcount * sizeof(double));
	orig_az = (double *)malloc((size_t)tcount * sizeof(double));
	if (!vix || !orig_ax || !orig_ay || !orig_az)
		goto cleanup;

	for (t = 0; t < tcount; t++)
	{
		int c;

		for (c = 0; c < 3; c++)
		{
			long wid = banshee_weld_pos(
				&wt,
				tris[t].v[c].px, tris[t].v[c].py, tris[t].v[c].pz,
				tris[t].v[c].nodes[0]);

			if (wid < 0)
				goto cleanup;
			vix[t * 3 + c] = wid;
		}
	}

	min_dx = (double *)malloc((size_t)wt.count * sizeof(double));
	min_dy = (double *)malloc((size_t)wt.count * sizeof(double));
	min_dz = (double *)malloc((size_t)wt.count * sizeof(double));
	max_dx = (double *)malloc((size_t)wt.count * sizeof(double));
	max_dy = (double *)malloc((size_t)wt.count * sizeof(double));
	max_dz = (double *)malloc((size_t)wt.count * sizeof(double));
	off_x = (double *)malloc((size_t)wt.count * sizeof(double));
	off_y = (double *)malloc((size_t)wt.count * sizeof(double));
	off_z = (double *)malloc((size_t)wt.count * sizeof(double));
	w_px = (double *)malloc((size_t)wt.count * sizeof(double));
	w_py = (double *)malloc((size_t)wt.count * sizeof(double));
	w_pz = (double *)malloc((size_t)wt.count * sizeof(double));
	pre_nx = (double *)calloc((size_t)wt.count, sizeof(double));
	pre_ny = (double *)calloc((size_t)wt.count, sizeof(double));
	pre_nz = (double *)calloc((size_t)wt.count, sizeof(double));
	post_nx = (double *)calloc((size_t)wt.count, sizeof(double));
	post_ny = (double *)calloc((size_t)wt.count, sizeof(double));
	post_nz = (double *)calloc((size_t)wt.count, sizeof(double));
	moved = (double *)calloc((size_t)wt.count, sizeof(double));
	if (!min_dx || !min_dy || !min_dz || !max_dx || !max_dy || !max_dz ||
		!off_x || !off_y || !off_z || !w_px || !w_py || !w_pz ||
		!pre_nx || !pre_ny || !pre_nz || !post_nx || !post_ny || !post_nz || !moved)
		goto cleanup;

	/* Record pre-relief area-weighted vertex normals for clean displacement normal deltas. */
	for (t = 0; t < tcount; t++)
	{
		double fx, fy, fz;
		int c;

		banshee_cross3(
			tris[t].v[1].px - tris[t].v[0].px,
			tris[t].v[1].py - tris[t].v[0].py,
			tris[t].v[1].pz - tris[t].v[0].pz,
			tris[t].v[2].px - tris[t].v[0].px,
			tris[t].v[2].py - tris[t].v[0].py,
			tris[t].v[2].pz - tris[t].v[0].pz,
			&fx, &fy, &fz);
		fx *= winding_sign;
		fy *= winding_sign;
		fz *= winding_sign;
		for (c = 0; c < 3; c++)
		{
			long wid = vix[t * 3 + c];

			pre_nx[wid] += fx;
			pre_ny[wid] += fy;
			pre_nz[wid] += fz;
		}
	}
	for (i = 0; i < wt.count; i++)
		banshee_normalize3(&pre_nx[i], &pre_ny[i], &pre_nz[i]);

	/* Pass 0: R2 etched cut-line relief (covenant-air/r2/make.py).
	 * Pass 1: R3 sculpted pivot/sill/stud relief + stern fin silhouette rounding
	 *         (banshee/r3/form.py + contour.py). */
	for (pass = 0; pass < 2; pass++)
	{
		int max_iters = (pass == 0) ? 21 : 40;
		double area_thresh = (pass == 0) ? 0.56 : 0.45;
		double backoff = (pass == 0) ? 0.52 : 0.55;

		for (i = 0; i < wt.count; i++)
		{
			min_dx[i] = DBL_MAX;  min_dy[i] = DBL_MAX;  min_dz[i] = DBL_MAX;
			max_dx[i] = -DBL_MAX; max_dy[i] = -DBL_MAX; max_dz[i] = -DBL_MAX;
			off_x[i] = 0.0; off_y[i] = 0.0; off_z[i] = 0.0;
		}

		for (t = 0; t < tcount; t++)
		{
			int c;

			banshee_cross3(
				tris[t].v[1].px - tris[t].v[0].px,
				tris[t].v[1].py - tris[t].v[0].py,
				tris[t].v[1].pz - tris[t].v[0].pz,
				tris[t].v[2].px - tris[t].v[0].px,
				tris[t].v[2].py - tris[t].v[0].py,
				tris[t].v[2].pz - tris[t].v[0].pz,
				&orig_ax[t], &orig_ay[t], &orig_az[t]);

			for (c = 0; c < 3; c++)
			{
				long wid = vix[t * 3 + c];
				double tx = banshee_fract(tris[t].v[c].tex_x / 512.0) * 512.0;
				double ty = banshee_fract(tris[t].v[c].tex_y / 512.0) * 512.0;
				double lift;
				double dx, dy, dz;

				w_px[wid] = tris[t].v[c].px;
				w_py[wid] = tris[t].v[c].py;
				w_pz[wid] = tris[t].v[c].pz;

				if (pass == 0)
				{
					double d = banshee_etch_cut_dist(tx, ty);
					double e0 = d / 1.15;
					double e1 = (d - 1.86) / 0.82;

					lift = (-0.65 * halo_exp(-(e0 * e0)) + 0.075 * halo_exp(-(e1 * e1))) * 0.00172;
				}
				else
				{
					lift = banshee_r3_form_lift(tx, ty);
				}

				dx = lift * tris[t].v[c].nx;
				dy = lift * tris[t].v[c].ny;
				dz = lift * tris[t].v[c].nz;
				if (dx < min_dx[wid]) min_dx[wid] = dx;
				if (dy < min_dy[wid]) min_dy[wid] = dy;
				if (dz < min_dz[wid]) min_dz[wid] = dz;
				if (dx > max_dx[wid]) max_dx[wid] = dx;
				if (dy > max_dy[wid]) max_dy[wid] = dy;
				if (dz > max_dz[wid]) max_dz[wid] = dz;
			}
		}

		for (i = 0; i < wt.count; i++)
		{
			double span_x = max_dx[i] - min_dx[i];
			double span_y = max_dy[i] - min_dy[i];
			double span_z = max_dz[i] - min_dz[i];
			double max_span = banshee_max(span_x, banshee_max(span_y, span_z));

			if (max_span <= 0.00015 && min_dx[i] <= max_dx[i])
			{
				off_x[i] = 0.5 * (min_dx[i] + max_dx[i]);
				off_y[i] = 0.5 * (min_dy[i] + max_dy[i]);
				off_z[i] = 0.5 * (min_dz[i] + max_dz[i]);
			}

			/* Add stern fin Catmull-Rom silhouette offset in Pass 1 (contour.py). */
			if (pass == 1 && fin_samples > 0 &&
				banshee_fabs(w_py[i]) > 0.20 &&
				w_px[i] < -0.58 && w_pz[i] < 1.03 && w_pz[i] > 0.33)
			{
				double best_d2 = 0.047 * 0.047;
				int best_s = -1;
				int s;

				for (s = 0; s < fin_samples; s++)
				{
					double dx = w_px[i] - fin_base[s].x;
					double dz = w_pz[i] - fin_base[s].y;
					double d2 = dx * dx + dz * dz;

					if (d2 < best_d2)
					{
						best_d2 = d2;
						best_s = s;
					}
				}
				if (best_s >= 0)
				{
					double d = sqrt(best_d2);
					double w = banshee_clamp((0.047 - d) / 0.047, 0.0, 1.0);

					w = w * w * (3.0 - 2.0 * w);
					off_x[i] += (fin_target[best_s].x - fin_base[best_s].x) * w;
					off_z[i] += (fin_target[best_s].y - fin_base[best_s].y) * w;
				}
			}
		}

		/* Orientation-preserving area backoff */
		for (iter = 0; iter < max_iters; iter++)
		{
			int any_bad = 0;

			for (t = 0; t < tcount; t++)
			{
				long i0 = vix[t * 3 + 0];
				long i1 = vix[t * 3 + 1];
				long i2 = vix[t * 3 + 2];
				double p0x = tris[t].v[0].px + off_x[i0];
				double p0y = tris[t].v[0].py + off_y[i0];
				double p0z = tris[t].v[0].pz + off_z[i0];
				double p1x = tris[t].v[1].px + off_x[i1];
				double p1y = tris[t].v[1].py + off_y[i1];
				double p1z = tris[t].v[1].pz + off_z[i1];
				double p2x = tris[t].v[2].px + off_x[i2];
				double p2y = tris[t].v[2].py + off_y[i2];
				double p2z = tris[t].v[2].pz + off_z[i2];
				double fx, fy, fz, a0_sq, adot;

				banshee_cross3(p1x - p0x, p1y - p0y, p1z - p0z,
					p2x - p0x, p2y - p0y, p2z - p0z, &fx, &fy, &fz);
				a0_sq = banshee_dot3(orig_ax[t], orig_ay[t], orig_az[t],
					orig_ax[t], orig_ay[t], orig_az[t]);
				adot = banshee_dot3(fx, fy, fz, orig_ax[t], orig_ay[t], orig_az[t]);
				if (a0_sq > 1.0e-18 && adot < area_thresh * a0_sq)
				{
					off_x[i0] *= backoff; off_y[i0] *= backoff; off_z[i0] *= backoff;
					off_x[i1] *= backoff; off_y[i1] *= backoff; off_z[i1] *= backoff;
					off_x[i2] *= backoff; off_y[i2] *= backoff; off_z[i2] *= backoff;
					any_bad = 1;
				}
			}
			if (!any_bad)
				break;
		}

		for (i = 0; i < wt.count; i++)
		{
			double m = sqrt(off_x[i] * off_x[i] + off_y[i] * off_y[i] + off_z[i] * off_z[i]);

			if (m > moved[i])
				moved[i] = m;
		}

		for (t = 0; t < tcount; t++)
		{
			int c;

			for (c = 0; c < 3; c++)
			{
				long wid = vix[t * 3 + c];

				tris[t].v[c].px += off_x[wid];
				tris[t].v[c].py += off_y[wid];
				tris[t].v[c].pz += off_z[wid];
			}
		}
	}

	/* Compute post-relief area-weighted vertex normals and apply clean delta to moved vertices. */
	for (t = 0; t < tcount; t++)
	{
		double fx, fy, fz;
		int c;

		banshee_cross3(
			tris[t].v[1].px - tris[t].v[0].px,
			tris[t].v[1].py - tris[t].v[0].py,
			tris[t].v[1].pz - tris[t].v[0].pz,
			tris[t].v[2].px - tris[t].v[0].px,
			tris[t].v[2].py - tris[t].v[0].py,
			tris[t].v[2].pz - tris[t].v[0].pz,
			&fx, &fy, &fz);
		fx *= winding_sign;
		fy *= winding_sign;
		fz *= winding_sign;
		for (c = 0; c < 3; c++)
		{
			long wid = vix[t * 3 + c];

			post_nx[wid] += fx;
			post_ny[wid] += fy;
			post_nz[wid] += fz;
		}
	}
	for (i = 0; i < wt.count; i++)
		banshee_normalize3(&post_nx[i], &post_ny[i], &post_nz[i]);

	for (t = 0; t < tcount; t++)
	{
		int c;

		for (c = 0; c < 3; c++)
		{
			long wid = vix[t * 3 + c];

			if (moved[wid] > 1.0e-5)
			{
				double dnx = post_nx[wid] - pre_nx[wid];
				double dny = post_ny[wid] - pre_ny[wid];
				double dnz = post_nz[wid] - pre_nz[wid];
				double blend = banshee_smooth(1.0e-5, 4.0e-4, moved[wid]) * 0.72;

				tris[t].v[c].nx += dnx * blend;
				tris[t].v[c].ny += dny * blend;
				tris[t].v[c].nz += dnz * blend;
				banshee_normalize3(&tris[t].v[c].nx, &tris[t].v[c].ny, &tris[t].v[c].nz);
			}
		}
	}

	ok = 1;

cleanup:
	banshee_safe_free(moved);
	banshee_safe_free(post_nz);
	banshee_safe_free(post_ny);
	banshee_safe_free(post_nx);
	banshee_safe_free(pre_nz);
	banshee_safe_free(pre_ny);
	banshee_safe_free(pre_nx);
	banshee_safe_free(w_pz);
	banshee_safe_free(w_py);
	banshee_safe_free(w_px);
	banshee_safe_free(off_z);
	banshee_safe_free(off_y);
	banshee_safe_free(off_x);
	banshee_safe_free(max_dz);
	banshee_safe_free(max_dy);
	banshee_safe_free(max_dx);
	banshee_safe_free(min_dz);
	banshee_safe_free(min_dy);
	banshee_safe_free(min_dx);
	banshee_safe_free(orig_az);
	banshee_safe_free(orig_ay);
	banshee_safe_free(orig_ax);
	banshee_safe_free(vix);
	banshee_weld_free(&wt);
	return ok;
}

/* ---------- public API */

int scenery_banshee_r3_enabled(void)
{
	char const *env = getenv("HALO_VEHICLE_BANSHEE_R3");

	if (env && strcmp(env, "0") == 0)
		return 0;
	return 1;
}

int scenery_banshee_is_model(char const *model_name)
{
	char folded[256];

	if (!model_name || !model_name[0])
		return 0;
	banshee_fold_path(model_name, folded, sizeof(folded));
	return (strcmp(folded, "vehicles/banshee/banshee") == 0 ||
		strcmp(folded, "vehicles/banshee/banshee_mp") == 0 ||
		strcmp(folded, "vehicles/banshee/banshee_mp/banshee_mp") == 0);
}

int scenery_banshee_classify_shader(char const *shader_name)
{
	char folded[256];

	if (!shader_name || !shader_name[0])
		return SCENERY_BANSHEE_PART_NONE;
	banshee_fold_path(shader_name, folded, sizeof(folded));
	if (strcmp(folded, "vehicles/banshee/shaders/banshee") == 0)
		return SCENERY_BANSHEE_PART_HULL;
	return SCENERY_BANSHEE_PART_NONE;
}

int scenery_banshee_refine_part(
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
	double min_x = DBL_MAX, max_x = -DBL_MAX;
	double min_y = DBL_MAX, max_y = -DBL_MAX;
	double min_z = DBL_MAX, max_z = -DBL_MAX;
	double winding_accum = 0.0, winding_sign = 1.0;
	int div_base;
	int grid_n, grid_tris;
	double gw[16][3];
	int gface[16][3];
	struct banshee_sv *src_sv = NULL;
	double *src_fnx = NULL, *src_fny = NULL, *src_fnz = NULL;
	struct banshee_weld_table wt_src;
	struct banshee_edge_map em_src;
	struct banshee_sv *grid_verts = NULL;
	struct banshee_sv *grid_orig = NULL;
	long total_base_tris = 0;
	struct banshee_tri *base_tris = NULL;
	struct banshee_weld_table wt_base;
	struct banshee_edge_map em_base;
	long *base_vix = NULL;
	struct banshee_tri *final_tris = NULL;
	long final_tcount = 0;
	long final_cap = 0;
	struct banshee_pt2 fin_base[BANSHEE_FIN_TOTAL_SAMPLES];
	struct banshee_pt2 fin_target[BANSHEE_FIN_TOTAL_SAMPLES];
	int fin_samples = 0;
	struct banshee_vdedup vd;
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

	if (!scenery_banshee_r3_enabled())
		return 0;
	if (part_role != SCENERY_BANSHEE_PART_HULL)
		return 0;
	/* Only refine superhigh (LOD 4) and high (LOD 3). */
	if (lod_slot != 4 && lod_slot != 3)
		return 0;
	if (!in_verts || !in_tris || in_vcount < 16 || in_tcount < 16 || in_tcount > 6000)
		return 0;

	su = (banshee_fabs((double)uv_scale_u) > 1.0e-5) ? (double)uv_scale_u : 1.0;
	sv = (banshee_fabs((double)uv_scale_v) > 1.0e-5) ? (double)uv_scale_v : 1.0;

	/* Validate Banshee spatial bounds (retail: x in [-1.07..0.76], y in [-1.12..1.12], z in [0.02..1.56]). */
	for (i = 0; i < in_vcount; i++)
	{
		double px = (double)in_verts[i].position.x;
		double py = (double)in_verts[i].position.y;
		double pz = (double)in_verts[i].position.z;

		if (!banshee_is_finite(px) || !banshee_is_finite(py) || !banshee_is_finite(pz))
			return 0;
		if (px < min_x) min_x = px;
		if (px > max_x) max_x = px;
		if (py < min_y) min_y = py;
		if (py > max_y) max_y = py;
		if (pz < min_z) min_z = pz;
		if (pz > max_z) max_z = pz;
	}
	if ((max_x - min_x) < 1.0 || (max_x - min_x) > 3.5 ||
		(max_y - min_y) < 1.0 || (max_y - min_y) > 3.5 ||
		(max_z - min_z) < 0.8 || (max_z - min_z) > 2.8)
		return 0;

	/* Choose base subdivision factor respecting uint16 vertex ceiling. */
	div_base = (lod_slot == 4) ? 3 : 2;
	if (in_tcount * (long)(div_base * div_base) > 22000L)
		div_base = 2;
	grid_n = ((div_base + 1) * (div_base + 2)) / 2;
	grid_tris = div_base * div_base;

	/* Build barycentric template matching study08/prepare.py::submesh. */
	{
		int gi = 0, fi = 0;

		for (j = 0; j <= div_base; j++)
		{
			for (k = 0; k <= div_base - j; k++)
			{
				int h = gi + div_base - (int)j + 1;

				gw[gi][0] = 1.0 - (double)(j + k) / (double)div_base;
				gw[gi][1] = (double)j / (double)div_base;
				gw[gi][2] = (double)k / (double)div_base;
				if (j + k < div_base)
				{
					gface[fi][0] = gi;
					gface[fi][1] = h;
					gface[fi][2] = gi + 1;
					fi++;
				}
				if (j + k < div_base - 1)
				{
					gface[fi][0] = gi + 1;
					gface[fi][1] = h;
					gface[fi][2] = h + 1;
					fi++;
				}
				gi++;
			}
		}
	}

	src_sv = (struct banshee_sv *)malloc((size_t)in_vcount * sizeof(struct banshee_sv));
	src_fnx = (double *)malloc((size_t)in_tcount * sizeof(double));
	src_fny = (double *)malloc((size_t)in_tcount * sizeof(double));
	src_fnz = (double *)malloc((size_t)in_tcount * sizeof(double));
	if (!src_sv || !src_fnx || !src_fny || !src_fnz)
		goto cleanup;

	for (i = 0; i < in_vcount; i++)
	{
		src_sv[i].px = (double)in_verts[i].position.x;
		src_sv[i].py = (double)in_verts[i].position.y;
		src_sv[i].pz = (double)in_verts[i].position.z;
		src_sv[i].nx = (double)in_verts[i].normal.i;
		src_sv[i].ny = (double)in_verts[i].normal.j;
		src_sv[i].nz = (double)in_verts[i].normal.k;
		banshee_normalize3(&src_sv[i].nx, &src_sv[i].ny, &src_sv[i].nz);
		src_sv[i].tx = (double)in_verts[i].tangent.i;
		src_sv[i].ty = (double)in_verts[i].tangent.j;
		src_sv[i].tz = (double)in_verts[i].tangent.k;
		src_sv[i].bx = (double)in_verts[i].binormal.i;
		src_sv[i].by = (double)in_verts[i].binormal.j;
		src_sv[i].bz = (double)in_verts[i].binormal.k;
		src_sv[i].u = (double)in_verts[i].texcoord.x;
		src_sv[i].v = (double)in_verts[i].texcoord.y;
		src_sv[i].tex_x = banshee_fract((double)in_verts[i].texcoord.x * su) * 512.0;
		src_sv[i].tex_y = banshee_fract((double)in_verts[i].texcoord.y * sv) * 512.0;
		src_sv[i].nodes[0] = in_verts[i].nodes[0];
		src_sv[i].nodes[1] = in_verts[i].nodes[1];
		src_sv[i].node_weights[0] = in_verts[i].node_weights[0];
		src_sv[i].node_weights[1] = in_verts[i].node_weights[1];
	}

	/* Build stern fin silhouette Catmull-Rom curve from stock vertices (contour.py). */
	fin_samples = banshee_build_fin_curve(src_sv, in_vcount, fin_base, fin_target);

	/* Compute source face normals & global winding convention, and build source edge adjacency. */
	if (!banshee_weld_init(&wt_src, in_vcount + 64L))
		goto cleanup;
	if (!banshee_emap_init(&em_src, in_tcount * 3L + 64L))
		goto cleanup;

	for (t = 0; t < in_tcount; t++)
	{
		unsigned short i0 = in_tris[t * 3 + 0];
		unsigned short i1 = in_tris[t * 3 + 1];
		unsigned short i2 = in_tris[t * 3 + 2];
		double fx, fy, fz, mnx, mny, mnz, sdot;
		long w0, w1, w2;

		if (i0 >= (unsigned short)in_vcount || i1 >= (unsigned short)in_vcount || i2 >= (unsigned short)in_vcount)
			goto cleanup;
		banshee_cross3(
			src_sv[i1].px - src_sv[i0].px,
			src_sv[i1].py - src_sv[i0].py,
			src_sv[i1].pz - src_sv[i0].pz,
			src_sv[i2].px - src_sv[i0].px,
			src_sv[i2].py - src_sv[i0].py,
			src_sv[i2].pz - src_sv[i0].pz,
			&fx, &fy, &fz);
		mnx = (src_sv[i0].nx + src_sv[i1].nx + src_sv[i2].nx) / 3.0;
		mny = (src_sv[i0].ny + src_sv[i1].ny + src_sv[i2].ny) / 3.0;
		mnz = (src_sv[i0].nz + src_sv[i1].nz + src_sv[i2].nz) / 3.0;
		sdot = banshee_dot3(fx, fy, fz, mnx, mny, mnz);
		winding_accum += sdot;
		banshee_normalize3(&fx, &fy, &fz);
		if (sdot < 0.0)
		{
			fx = -fx;
			fy = -fy;
			fz = -fz;
		}
		src_fnx[t] = fx;
		src_fny[t] = fy;
		src_fnz[t] = fz;

		w0 = banshee_weld_pos(&wt_src, src_sv[i0].px, src_sv[i0].py, src_sv[i0].pz, src_sv[i0].nodes[0]);
		w1 = banshee_weld_pos(&wt_src, src_sv[i1].px, src_sv[i1].py, src_sv[i1].pz, src_sv[i1].nodes[0]);
		w2 = banshee_weld_pos(&wt_src, src_sv[i2].px, src_sv[i2].py, src_sv[i2].pz, src_sv[i2].nodes[0]);
		if (w0 < 0 || w1 < 0 || w2 < 0)
			goto cleanup;
		banshee_emap_add(&em_src, w0, w1, t, 0);
		banshee_emap_add(&em_src, w1, w2, t, 1);
		banshee_emap_add(&em_src, w2, w0, t, 2);
	}
	winding_sign = (winding_accum < 0.0) ? -1.0 : 1.0;

	/* Stage 1: Base barycentric grid + curved-edge Hermite smoothing + hard-edge normal bevel. */
	grid_verts = (struct banshee_sv *)malloc((size_t)(in_tcount * (long)grid_n) * sizeof(struct banshee_sv));
	grid_orig = (struct banshee_sv *)malloc((size_t)(in_tcount * (long)grid_n) * sizeof(struct banshee_sv));
	if (!grid_verts || !grid_orig)
		goto cleanup;

	for (t = 0; t < in_tcount; t++)
	{
		struct banshee_sv const *va = &src_sv[in_tris[t * 3 + 0]];
		struct banshee_sv const *vb = &src_sv[in_tris[t * 3 + 1]];
		struct banshee_sv const *vc = &src_sv[in_tris[t * 3 + 2]];

		for (i = 0; i < grid_n; i++)
		{
			struct banshee_sv sv_i = banshee_sv_bary(va, vb, vc, gw[i][0], gw[i][1], gw[i][2]);

			grid_verts[t * grid_n + i] = sv_i;
			grid_orig[t * grid_n + i] = sv_i;
		}
	}

	/* Exact covenant-air/r2/make.py Banshee curved-edge Hermite (0.047 * 0.93)
	 * and covenant-air/make.py hard-edge normal bevel (width 0.006, blend 0.96). */
	for (i = 0; i < em_src.count; i++)
	{
		struct banshee_edge_rec const *er = &em_src.recs[i];
		long ta, tb;
		int ea, eb, a, b, c, d;
		struct banshee_sv const *p_ia, *p_ib, *p_oc, *p_od;
		double dot_f, ex, ey, ez, elen;

		if (er->count != 2 || er->tri_b < 0)
			continue;
		ta = er->tri_a;
		tb = er->tri_b;
		ea = er->edge_a;
		eb = er->edge_b;
		dot_f = banshee_dot3(src_fnx[ta], src_fny[ta], src_fnz[ta],
			src_fnx[tb], src_fny[tb], src_fnz[tb]);
		if (dot_f < -0.55)
			continue;
		a = ea;
		b = (ea + 1) % 3;
		if (er->dir_a == er->dir_b)
		{
			c = eb;
			d = (eb + 1) % 3;
		}
		else
		{
			c = (eb + 1) % 3;
			d = eb;
		}
		p_ia = &src_sv[in_tris[ta * 3 + a]];
		p_ib = &src_sv[in_tris[ta * 3 + b]];
		p_oc = &src_sv[in_tris[tb * 3 + c]];
		p_od = &src_sv[in_tris[tb * 3 + d]];
		ex = p_ib->px - p_ia->px;
		ey = p_ib->py - p_ia->py;
		ez = p_ib->pz - p_ia->pz;
		elen = sqrt(ex * ex + ey * ey + ez * ez);

		if (banshee_min(
				banshee_dot3(p_ia->nx, p_ia->ny, p_ia->nz, p_oc->nx, p_oc->ny, p_oc->nz),
				banshee_dot3(p_ib->nx, p_ib->ny, p_ib->nz, p_od->nx, p_od->ny, p_od->nz)) > 0.985 &&
			dot_f > 0.68)
		{
			double xx = p_ia->nx + p_oc->nx;
			double xy = p_ia->ny + p_oc->ny;
			double xz = p_ia->nz + p_oc->nz;
			double yx = p_ib->nx + p_od->nx;
			double yy = p_ib->ny + p_od->ny;
			double yz = p_ib->nz + p_od->nz;
			double sa, sb;
			long side_t[2];
			int side_l[2], side_h[2], s;

			banshee_normalize3(&xx, &xy, &xz);
			banshee_normalize3(&yx, &yy, &yz);
			sa = -banshee_clamp(banshee_dot3(ex, ey, ez, xx, xy, xz), -0.047, 0.047) * 0.93;
			sb =  banshee_clamp(banshee_dot3(ex, ey, ez, yx, yy, yz), -0.047, 0.047) * 0.93;
			side_t[0] = ta; side_l[0] = a; side_h[0] = b;
			side_t[1] = tb; side_l[1] = c; side_h[1] = d;
			for (s = 0; s < 2; s++)
			{
				long st = side_t[s];
				int sl = side_l[s], sh = side_h[s], gi;

				for (gi = 0; gi < grid_n; gi++)
				{
					double wa = gw[gi][sl];
					double wb = gw[gi][sh];
					double wab = wa * wb;

					grid_verts[st * grid_n + gi].px += wab * (wa * (xx * sa) + wb * (yx * sb));
					grid_verts[st * grid_n + gi].py += wab * (wa * (xy * sa) + wb * (yy * sb));
					grid_verts[st * grid_n + gi].pz += wab * (wa * (xz * sa) + wb * (yz * sb));
				}
			}
		}
		else if (dot_f < 0.92 && elen > 1.0e-8)
		{
			double avx = src_fnx[ta] + src_fnx[tb];
			double avy = src_fny[ta] + src_fny[tb];
			double avz = src_fnz[ta] + src_fnz[tb];
			long side_t[2];
			int side_l[2], side_h[2], s;

			banshee_normalize3(&avx, &avy, &avz);
			side_t[0] = ta; side_l[0] = a; side_h[0] = b;
			side_t[1] = tb; side_l[1] = c; side_h[1] = d;
			for (s = 0; s < 2; s++)
			{
				long st = side_t[s];
				int sl = side_l[s], sh = side_h[s], sopp = 3 - sl - sh, gi;
				struct banshee_sv const *p_l = &src_sv[in_tris[st * 3 + sl]];
				struct banshee_sv const *p_opp = &src_sv[in_tris[st * 3 + sopp]];
				double cx, cy, cz, alt;

				banshee_cross3(p_opp->px - p_l->px, p_opp->py - p_l->py, p_opp->pz - p_l->pz,
					ex, ey, ez, &cx, &cy, &cz);
				alt = sqrt(cx * cx + cy * cy + cz * cz) / elen;
				for (gi = 0; gi < grid_n; gi++)
				{
					double w_opp = gw[gi][sopp];
					double w_edge = banshee_min(gw[gi][sl], gw[gi][sh]);
					double blend = halo_exp(-w_opp * alt / 0.006) * banshee_min(1.0, 5.0 * w_edge);

					grid_verts[st * grid_n + gi].nx += blend * (avx - src_fnx[st]) * 0.96;
					grid_verts[st * grid_n + gi].ny += blend * (avy - src_fny[st]) * 0.96;
					grid_verts[st * grid_n + gi].nz += blend * (avz - src_fnz[st]) * 0.96;
				}
			}
		}
	}

	for (i = 0; i < in_tcount * (long)grid_n; i++)
		banshee_normalize3(&grid_verts[i].nx, &grid_verts[i].ny, &grid_verts[i].nz);

	/* Watertight area-preserving pullback (shared across welded original positions). */
	for (iter = 0; iter < 15; iter++)
	{
		int any_bad = 0;
		struct banshee_weld_table wt_bad;

		memset(&wt_bad, 0, sizeof(wt_bad));
		for (t = 0; t < in_tcount; t++)
		{
			int fi, bad_t = 0;

			for (fi = 0; fi < grid_tris; fi++)
			{
				struct banshee_sv const *o0 = &grid_orig[t * grid_n + gface[fi][0]];
				struct banshee_sv const *o1 = &grid_orig[t * grid_n + gface[fi][1]];
				struct banshee_sv const *o2 = &grid_orig[t * grid_n + gface[fi][2]];
				struct banshee_sv const *p0 = &grid_verts[t * grid_n + gface[fi][0]];
				struct banshee_sv const *p1 = &grid_verts[t * grid_n + gface[fi][1]];
				struct banshee_sv const *p2 = &grid_verts[t * grid_n + gface[fi][2]];
				double a0x, a0y, a0z, a1x, a1y, a1z, a0sq;

				banshee_cross3(o1->px - o0->px, o1->py - o0->py, o1->pz - o0->pz,
					o2->px - o0->px, o2->py - o0->py, o2->pz - o0->pz,
					&a0x, &a0y, &a0z);
				a0sq = banshee_dot3(a0x, a0y, a0z, a0x, a0y, a0z);
				if (a0sq <= 1.0e-18)
					continue;
				banshee_cross3(p1->px - p0->px, p1->py - p0->py, p1->pz - p0->pz,
					p2->px - p0->px, p2->py - p0->py, p2->pz - p0->pz,
					&a1x, &a1y, &a1z);
				if (banshee_dot3(a1x, a1y, a1z, a0x, a0y, a0z) <= 0.0)
				{
					bad_t = 1;
					break;
				}
			}
			if (bad_t)
			{
				int gi;

				if (!any_bad)
				{
					if (!banshee_weld_init(&wt_bad, in_tcount * (long)grid_n + 64L))
						goto cleanup;
					any_bad = 1;
				}
				for (gi = 0; gi < grid_n; gi++)
				{
					struct banshee_sv const *go = &grid_orig[t * grid_n + gi];

					banshee_weld_pos(&wt_bad, go->px, go->py, go->pz, go->nodes[0]);
				}
			}
		}
		if (!any_bad)
			break;
		for (i = 0; i < in_tcount * (long)grid_n; i++)
		{
			struct banshee_sv const *go = &grid_orig[i];
			long qx = (long)banshee_floor(go->px * BANSHEE_WELD_QUANT + 0.5);
			long qy = (long)banshee_floor(go->py * BANSHEE_WELD_QUANT + 0.5);
			long qz = (long)banshee_floor(go->pz * BANSHEE_WELD_QUANT + 0.5);
			long b = (long)(banshee_hash4l(qx, qy, qz, (long)go->nodes[0]) & (unsigned long)wt_bad.bucket_mask);
			long cur = wt_bad.buckets[b];

			while (cur >= 0)
			{
				if (wt_bad.qx[cur] == qx && wt_bad.qy[cur] == qy &&
					wt_bad.qz[cur] == qz && wt_bad.qnode[cur] == go->nodes[0])
				{
					grid_verts[i].px = 0.5 * (go->px + grid_verts[i].px);
					grid_verts[i].py = 0.5 * (go->py + grid_verts[i].py);
					grid_verts[i].pz = 0.5 * (go->pz + grid_verts[i].pz);
					break;
				}
				cur = wt_bad.next[cur];
			}
		}
		banshee_weld_free(&wt_bad);
	}

	/* Emit Stage-1 base triangles (filtering degenerate sub-triangles). */
	base_tris = (struct banshee_tri *)malloc((size_t)(in_tcount * (long)grid_tris) * sizeof(struct banshee_tri));
	if (!base_tris)
		goto cleanup;
	for (t = 0; t < in_tcount; t++)
	{
		int fi;

		for (fi = 0; fi < grid_tris; fi++)
		{
			struct banshee_sv const *v0 = &grid_verts[t * grid_n + gface[fi][0]];
			struct banshee_sv const *v1 = &grid_verts[t * grid_n + gface[fi][1]];
			struct banshee_sv const *v2 = &grid_verts[t * grid_n + gface[fi][2]];
			double ax, ay, az;

			banshee_cross3(v1->px - v0->px, v1->py - v0->py, v1->pz - v0->pz,
				v2->px - v0->px, v2->py - v0->py, v2->pz - v0->pz, &ax, &ay, &az);
			if (ax * ax + ay * ay + az * az <= BANSHEE_DEGEN_AREA_EPS * BANSHEE_DEGEN_AREA_EPS)
				continue;
			base_tris[total_base_tris].v[0] = *v0;
			base_tris[total_base_tris].v[1] = *v1;
			base_tris[total_base_tris].v[2] = *v2;
			base_tris[total_base_tris].refine = (unsigned char)banshee_tri_needs_subrefine(&base_tris[total_base_tris]);
			total_base_tris++;
		}
	}
	if (total_base_tris < 1)
		goto cleanup;

	/* Stage 2: Conformal 3x3 sub-refinement on R3 high-detail zones (zero T-junctions). */
	if (!banshee_weld_init(&wt_base, total_base_tris * 3L + 64L))
		goto cleanup;
	if (!banshee_emap_init(&em_base, total_base_tris * 3L + 64L))
		goto cleanup;
	base_vix = (long *)malloc((size_t)(total_base_tris * 3L) * sizeof(long));
	if (!base_vix)
		goto cleanup;

	for (t = 0; t < total_base_tris; t++)
	{
		int c;

		for (c = 0; c < 3; c++)
		{
			long wid = banshee_weld_pos(
				&wt_base,
				base_tris[t].v[c].px, base_tris[t].v[c].py, base_tris[t].v[c].pz,
				base_tris[t].v[c].nodes[0]);

			if (wid < 0)
				goto cleanup;
			base_vix[t * 3 + c] = wid;
		}
		for (c = 0; c < 3; c++)
			banshee_emap_add(&em_base, base_vix[t * 3 + c], base_vix[t * 3 + (c + 1) % 3], t, c);
	}

	final_cap = 0;
	for (t = 0; t < total_base_tris; t++)
		final_cap += base_tris[t].refine ? 9L : 1L;
	/* Guard against unexpected high-poly custom meshes exceeding uint16 vertex ceiling. */
	if (final_cap > 45000L)
	{
		for (t = 0; t < total_base_tris; t++)
			base_tris[t].refine = 0;
		final_cap = total_base_tris;
	}

	final_tris = (struct banshee_tri *)malloc((size_t)final_cap * sizeof(struct banshee_tri));
	if (!final_tris)
		goto cleanup;

	for (t = 0; t < total_base_tris; t++)
	{
		if (!base_tris[t].refine)
		{
			final_tris[final_tcount++] = base_tris[t];
		}
		else
		{
			int split_mask = 0;
			int c;

			for (c = 0; c < 3; c++)
			{
				long u = base_vix[t * 3 + c];
				long v = base_vix[t * 3 + (c + 1) % 3];
				long ei = banshee_emap_find(&em_base, u, v);
				int interior = 1;

				if (ei >= 0 && em_base.recs[ei].count == 2)
				{
					long other = (em_base.recs[ei].tri_a == t)
						? em_base.recs[ei].tri_b : em_base.recs[ei].tri_a;

					if (other >= 0 && !base_tris[other].refine)
						interior = 0;
				}
				if (interior)
					split_mask |= (1 << c);
			}
			final_tcount += banshee_emit_conformal_3x3(&base_tris[t], split_mask, &final_tris[final_tcount]);
		}
	}

	/* Stage 3 & 4: R2 etched cut-line relief + R3 sculpted pivot/sill/studs + stern fin rounding. */
	if (!banshee_apply_relief_passes(final_tris, final_tcount, fin_base, fin_target, fin_samples, winding_sign))
		goto cleanup;

	/* Stage 5: Pack deduplicated vertices & 16-bit triangle indices with strict validation. */
	{
		long vcap = BANSHEE_MAX_VERTS;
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
				if (!banshee_is_finite(final_tris[t].v[c].px) ||
					!banshee_is_finite(final_tris[t].v[c].py) ||
					!banshee_is_finite(final_tris[t].v[c].pz) ||
					!banshee_is_finite(final_tris[t].v[c].nx) ||
					!banshee_is_finite(final_tris[t].v[c].ny) ||
					!banshee_is_finite(final_tris[t].v[c].nz) ||
					!banshee_is_finite(final_tris[t].v[c].u) ||
					!banshee_is_finite(final_tris[t].v[c].v))
					goto cleanup;
				banshee_sv_to_model(&final_tris[t].v[c], &mv[c]);
				idx3[c] = banshee_vdedup_insert(&vd, &mv[c]);
				if (idx3[c] < 0 || idx3[c] >= 65535L)
					goto cleanup;
			}
			if (idx3[0] == idx3[1] || idx3[1] == idx3[2] || idx3[2] == idx3[0])
				continue;
			tris[out_tc * 3 + 0] = (unsigned short)idx3[0];
			tris[out_tc * 3 + 1] = (unsigned short)idx3[1];
			tris[out_tc * 3 + 2] = (unsigned short)idx3[2];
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
	banshee_safe_free(vd.next);
	banshee_safe_free(vd.buckets);
	banshee_safe_free(tris);
	banshee_safe_free(verts);
	banshee_safe_free(final_tris);
	banshee_safe_free(base_vix);
	banshee_emap_free(&em_base);
	banshee_weld_free(&wt_base);
	banshee_safe_free(base_tris);
	banshee_safe_free(grid_orig);
	banshee_safe_free(grid_verts);
	banshee_emap_free(&em_src);
	banshee_weld_free(&wt_src);
	banshee_safe_free(src_fnz);
	banshee_safe_free(src_fny);
	banshee_safe_free(src_fnx);
	banshee_safe_free(src_sv);
	return ok;
}
