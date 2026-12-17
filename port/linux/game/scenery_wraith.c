/*
SCENERY_WRAITH.C

Strict C89 (gnu89) double-precision runtime map-load geometry refinement for
the Type-25 Assault Gun Carriage Covenant Wraith (faithful port of Astra's
Wraith R4 study: wraith/make.py, r4/shape.py, r4/relief.py, r4/inlays.py,
r4/casting.py):
1. Base barycentric subdivision (div=3 on LOD4, div=2 on LOD3) with per-bone
   continuous curved-edge cubic Hermite smoothing (clamp 0.088, scale 0.8) and
   hard-edge normal beveling (width 0.0047, blend 0.96) plus 15-iteration
   area-preserving pullback. Preserves all 8 animated Wraith bones cleanly
   (frame hull, gun top, hatch, left/right back wings, left/right retros,
   gun bottom) with zero cross-bone welding.
2. Exact R4 broad welded relief displacement (scale 0.012, 25-step area-
   preserving backoff) porting all 17 engraved seams/quadratic arcs, 3 major
   recessed wells, 8 flank vent slots, 20 circular fasteners/buttons, and
   inlays.py broad height contributions while locking open part/bone boundary
   vertices so Part 0 ("wraith shiny") and Part 1 ("wraith diffuse") stay 100%
   watertight.
3. Conformal 3x3 sub-refinement (zero T-junctions) + sculpted 3D castings with
   3-pass neighborhood smoothing (0.43/0.57), locked borders, 100-step dual
   area-preserving backoff (0.40/0.12, factor 0.75), and molded normal re-tilt
   (0.91) on:
   - Chart 99 arch interior (rolled edge, inner rib, 5 recessed openings,
     cast rolls and shadow return; scale 0.73).
   - Chart 110 aft pivot brushed alloy collar, dark recessed socket, and aft
     mounting plate pockets with proud fastener pins (scale 0.49).
   - Chart 99 paired hexagonal jade/emerald inset wells, rolled bezels, and 6
     milled light-point collars.
4. Gram-Schmidt TBN re-orthogonalization preserving original handedness, raw
   unscaled UVs, top-2 bone weights, strict uint16 vertex cap, and NaN/Inf
   validation.

Uses vendored musl math (via cseries.h / halo_exp) exclusively for
transcendentals.
*/

#ifndef SCENERY_WRAITH_STANDALONE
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
#endif

#include "scenery_wraith.h"

#include <float.h>
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* ---------- constants */

enum
{
	WRAITH_MAX_VERTS = 56000,
	WRAITH_SUB_NONE = 0,
	WRAITH_SUB_ARCH = 1,
	WRAITH_SUB_COLLAR = 2,
	WRAITH_SUB_JADE = 3,
	WRAITH_HERMITE_ITERS = 15,
	WRAITH_RELIEF_ITERS = 25,
	WRAITH_CASTING_ITERS = 100
};

#define WRAITH_DEGEN_AREA_EPS 1.0e-12
#define WRAITH_WELD_QUANT 100000.0
#define WRAITH_MAX_SHIFT_GUARD 0.041

/* ---------- internal structures */

struct wraith_sv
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

struct wraith_tri
{
	struct wraith_sv v[3];
	unsigned char region;
};

struct wraith_pt2
{
	double x;
	double y;
};

struct wraith_weld_table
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

struct wraith_edge_rec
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

struct wraith_edge_map
{
	long *buckets;
	long bucket_mask;
	long *next;
	struct wraith_edge_rec *recs;
	long count;
	long cap;
};

struct wraith_vdedup
{
	long *buckets;
	long bucket_mask;
	long *next;
	struct model_vertex_uncompressed *verts;
	long count;
	long cap;
};

/* ---------- small math & string helpers */

static void wr_safe_free(void *ptr)
{
	if (ptr)
		free(ptr);
}

static int wr_is_finite(double v)
{
	return (v == v && v >= -DBL_MAX && v <= DBL_MAX);
}

static double wr_fabs(double x)
{
	return (x < 0.0) ? -x : x;
}

static double wr_floor(double x)
{
	long i = (long)x;

	if ((double)i > x)
		i--;
	return (double)i;
}

static double wr_fract(double x)
{
	return x - wr_floor(x);
}

static double wr_clamp(double x, double lo, double hi)
{
	if (x < lo)
		return lo;
	if (x > hi)
		return hi;
	return x;
}

static double wr_min(double a, double b)
{
	return (a < b) ? a : b;
}

static double wr_max(double a, double b)
{
	return (a > b) ? a : b;
}

static double wr_smooth(double a, double b, double x)
{
	double t = wr_clamp((x - a) / (b - a), 0.0, 1.0);

	return t * t * (3.0 - 2.0 * t);
}

static double wr_hypot(double a, double b)
{
	return sqrt(a * a + b * b);
}

static double wr_dot3(double ax, double ay, double az, double bx, double by, double bz)
{
	return ax * bx + ay * by + az * bz;
}

static void wr_cross3(
	double ax, double ay, double az,
	double bx, double by, double bz,
	double *ox, double *oy, double *oz)
{
	*ox = ay * bz - az * by;
	*oy = az * bx - ax * bz;
	*oz = ax * by - ay * bx;
}

static void wr_normalize3(double *x, double *y, double *z)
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

static void wr_fold_path(char const *src, char *dst, size_t dst_size)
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
				c = (char)(c - 'A' + 'a');
			else if (c == '\\')
				c = '/';
			dst[i] = c;
		}
	}
	dst[i] = '\0';
}

/* ---------- public classification & toggle API */

int scenery_wraith_r4_enabled(void)
{
	char const *env = getenv("HALO_VEHICLE_WRAITH_R4");

	if (env && env[0] == '0' && env[1] == '\0')
		return 0;
	return 1;
}

int scenery_wraith_is_model(char const *model_name)
{
	char folded[256];

	if (!model_name || !model_name[0])
		return 0;
	wr_fold_path(model_name, folded, sizeof(folded));
	return (strcmp(folded, "vehicles/wraith/wraith") == 0) ? 1 : 0;
}

int scenery_wraith_classify_shader(char const *shader_name)
{
	char folded[256];

	if (!shader_name || !shader_name[0])
		return SCENERY_WRAITH_PART_NONE;
	wr_fold_path(shader_name, folded, sizeof(folded));
	if (!strstr(folded, "wraith"))
		return SCENERY_WRAITH_PART_NONE;
	if (strstr(folded, "burned") || strstr(folded, "destroyed") || strstr(folded, "damage"))
		return SCENERY_WRAITH_PART_NONE;
	if (strcmp(folded, "vehicles/wraith/shaders/wraith shiny") == 0)
		return SCENERY_WRAITH_PART_SHINY;
	if (strcmp(folded, "vehicles/wraith/shaders/wraith diffuse") == 0)
		return SCENERY_WRAITH_PART_DIFFUSE;
	return SCENERY_WRAITH_PART_NONE;
}

/* ---------- 2D analytic distance primitives (512-unit UV space) */

static double wr_seg_dist(double x, double y, double x0, double y0, double x1, double y1)
{
	double vx = x1 - x0;
	double vy = y1 - y0;
	double d2 = vx * vx + vy * vy;
	double t = (d2 > 1.0e-12) ? wr_clamp(((x - x0) * vx + (y - y0) * vy) / d2, 0.0, 1.0) : 0.0;

	return wr_hypot(x - (x0 + t * vx), y - (y0 + t * vy));
}

static double wr_polyline_dist(double x, double y, struct wraith_pt2 const *pts, int count)
{
	double d = 1.0e9;
	int i;

	for (i = 0; i + 1 < count; i++)
	{
		double s = wr_seg_dist(x, y, pts[i].x, pts[i].y, pts[i + 1].x, pts[i + 1].y);

		if (s < d)
			d = s;
	}
	return d;
}

/* Distance to quadratic Bezier (a, b, c) sampled across 12 segments (matches relief.py::arc). */
static double wr_quad_dist(
	double x, double y,
	double ax, double ay,
	double bx, double by,
	double cx, double cy)
{
	double d = 1.0e9;
	double px = ax;
	double py = ay;
	int i;

	for (i = 1; i <= 12; i++)
	{
		double t = (double)i / 12.0;
		double u = 1.0 - t;
		double nx = u * u * ax + 2.0 * u * t * bx + t * t * cx;
		double ny = u * u * ay + 2.0 * u * t * by + t * t * cy;
		double s = wr_seg_dist(x, y, px, py, nx, ny);

		if (s < d)
			d = s;
		px = nx;
		py = ny;
	}
	return d;
}

/* Signed distance to closed polygon: POSITIVE inside, NEGATIVE outside
 * (matching inlays.py::Region.poly convention: dist * where(inside, +1, -1)). */
static double wr_poly_sdf_in(double x, double y, struct wraith_pt2 const *pts, int count)
{
	double d = 1.0e9;
	int inside = 0;
	int i;

	for (i = 0; i < count; i++)
	{
		int j = (i + 1) % count;
		double xi = pts[i].x;
		double yi = pts[i].y;
		double xj = pts[j].x;
		double yj = pts[j].y;
		double s = wr_seg_dist(x, y, xi, yi, xj, yj);

		if (s < d)
			d = s;
		if (((yi > y) != (yj > y)) &&
			(x < (xj - xi) * (y - yi) / (yj - yi) + xi))
		{
			inside = !inside;
		}
	}
	return inside ? d : -d;
}

/* ---------- exact R4 shape.py + relief.py broad relief field */

static void wr_add_button_broad(
	double x, double y, double bx, double by, double r,
	double *io_seam, double *io_rim)
{
	double d = wr_hypot(x - bx, y - by);
	/* Smooth approximation of relief.py::button + GaussianBlur(3.3 / 4 = 0.825, 1.9 / 4 = 0.475) */
	double outer = wr_smooth(r + 1.15, r - 0.55, d);
	double inner_cut = wr_smooth(r * 0.63 - 0.55, r * 0.63 + 0.75, d);
	double s = outer * (0.09 + 0.91 * inner_cut);
	double rm = wr_smooth(r * 0.71 + 0.65, r * 0.71 - 0.45, d);

	if (s > *io_seam)
		*io_seam = s;
	if (rm > *io_rim)
		*io_rim = rm;
}

/* Evaluates the R4 broad base height from shape.py + relief.py (returns [-1.2, +0.3]). */
static double wr_shape_broad_height(double x, double y)
{
	static const struct wraith_pt2 line_top[2] = { { 114.0, 23.0 }, { 225.0, 23.0 } };
	static const struct wraith_pt2 line_v0[2] = { { 193.0, 22.0 }, { 192.0, 92.0 } };
	static const struct wraith_pt2 line_mid[3] = { { 225.0, 259.0 }, { 309.0, 259.0 }, { 309.0, 238.0 } };
	static const struct wraith_pt2 line_v1[2] = { { 325.0, 237.0 }, { 325.0, 257.0 } };
	static const struct wraith_pt2 line_belt[2] = { { 168.0, 318.0 }, { 265.0, 320.0 } };
	static const struct wraith_pt2 line_flk0[5] = {
		{ 66.0, 430.0 }, { 290.0, 442.0 }, { 310.0, 452.0 }, { 312.0, 467.0 }, { 260.0, 467.0 }
	};
	static const struct wraith_pt2 line_flk1[3] = { { 67.0, 450.0 }, { 101.0, 490.0 }, { 305.0, 496.0 } };
	static const struct wraith_pt2 line_anc0[2] = { { 100.0, 449.0 }, { 145.0, 449.0 } };
	static const struct wraith_pt2 line_anc1[2] = { { 101.0, 449.0 }, { 126.0, 471.0 } };
	static const struct wraith_pt2 line_fin[2] = { { 310.0, 112.0 }, { 372.0, 112.0 } };

	static const struct wraith_pt2 well_jade0[6] = {
		{ 149.0, 166.0 }, { 186.0, 130.0 }, { 205.0, 133.0 },
		{ 201.0, 164.0 }, { 185.0, 178.0 }, { 149.0, 171.0 }
	};
	static const struct wraith_pt2 well_jade1[6] = {
		{ 211.0, 136.0 }, { 226.0, 139.0 }, { 251.0, 174.0 },
		{ 247.0, 194.0 }, { 211.0, 187.0 }, { 204.0, 164.0 }
	};
	static const struct wraith_pt2 well_fin[5] = {
		{ 340.0, 97.0 }, { 370.0, 97.0 }, { 369.0, 127.0 },
		{ 358.0, 135.0 }, { 346.0, 133.0 }
	};

	static const double btns_jade[5][2] = {
		{ 175.0, 157.0 }, { 191.0, 159.0 }, { 219.0, 150.0 },
		{ 238.0, 168.0 }, { 229.0, 176.0 }
	};
	static const double btns_small[8][2] = {
		{ 189.0, 73.0 }, { 198.0, 70.0 }, { 165.0, 127.0 }, { 175.0, 135.0 },
		{ 209.0, 252.0 }, { 257.0, 253.0 }, { 330.0, 450.0 }, { 354.0, 114.0 }
	};
	static const double btns_fin[2][2] = { { 313.0, 112.0 }, { 382.0, 112.0 } };
	static const double btns_large[3][2] = { { 101.0, 449.0 }, { 145.0, 449.0 }, { 125.0, 470.0 } };

	double seam = 0.0;
	double recess = 0.0;
	double rim = 0.0;
	double d;
	double d_std = 1.0e9;
	int i;

	/* Standard width (0.86) lines and quadratic arcs (shape.py lines 4-13, 17-19) */
	d_std = wr_min(d_std, wr_polyline_dist(x, y, line_v0, 2));
	d_std = wr_min(d_std, wr_quad_dist(x, y, 192.0, 92.0, 192.0, 140.0, 116.0, 153.0));
	d_std = wr_min(d_std, wr_quad_dist(x, y, 190.0, 283.0, 190.0, 259.0, 225.0, 259.0));
	d_std = wr_min(d_std, wr_polyline_dist(x, y, line_mid, 3));
	d_std = wr_min(d_std, wr_quad_dist(x, y, 309.0, 238.0, 316.0, 225.0, 325.0, 237.0));
	d_std = wr_min(d_std, wr_polyline_dist(x, y, line_v1, 2));
	d_std = wr_min(d_std, wr_quad_dist(x, y, 78.0, 365.0, 99.0, 318.0, 168.0, 318.0));
	d_std = wr_min(d_std, wr_polyline_dist(x, y, line_belt, 2));
	d_std = wr_min(d_std, wr_quad_dist(x, y, 265.0, 320.0, 328.0, 320.0, 387.0, 405.0));
	d_std = wr_min(d_std, wr_polyline_dist(x, y, line_flk0, 5));
	d_std = wr_min(d_std, wr_polyline_dist(x, y, line_fin, 2));
	d_std = wr_min(d_std, wr_quad_dist(x, y, 310.0, 112.0, 311.0, 150.0, 350.0, 143.0));
	d_std = wr_min(d_std, wr_quad_dist(x, y, 350.0, 143.0, 382.0, 138.0, 380.0, 181.0));
	seam = wr_max(seam, wr_smooth(1.55, 0.25, d_std));

	/* Wider lines (width 1.3, 1.36, 1.84) */
	d = wr_polyline_dist(x, y, line_top, 2);
	seam = wr_max(seam, wr_smooth(1.90, 0.45, d));
	d = wr_polyline_dist(x, y, line_flk1, 3);
	seam = wr_max(seam, wr_smooth(1.95, 0.48, d));
	d = wr_min(wr_polyline_dist(x, y, line_anc0, 2), wr_polyline_dist(x, y, line_anc1, 2));
	seam = wr_max(seam, wr_smooth(2.25, 0.65, d));

	/* Three major wells (shape.py lines 20-22) */
	d = wr_poly_sdf_in(x, y, well_jade0, 6);
	recess = wr_max(recess, wr_smooth(-1.1, 1.1, d));
	seam = wr_max(seam, wr_smooth(1.65, 0.30, wr_fabs(d)));

	d = wr_poly_sdf_in(x, y, well_jade1, 6);
	recess = wr_max(recess, wr_smooth(-1.1, 1.1, d));
	seam = wr_max(seam, wr_smooth(1.65, 0.30, wr_fabs(d)));

	d = wr_poly_sdf_in(x, y, well_fin, 5);
	recess = wr_max(recess, wr_smooth(-1.1, 1.1, d));
	seam = wr_max(seam, wr_smooth(1.65, 0.30, wr_fabs(d)));

	/* 8 flank vent wells (shape.py lines 31-32: range(55, 240, 24)) */
	if (x >= 50.0 && x <= 245.0 && y >= 372.0 && y <= 392.0)
	{
		for (i = 55; i < 240; i += 24)
		{
			struct wraith_pt2 vw[4];
			double fx = (double)i;

			vw[0].x = fx;        vw[0].y = 378.0;
			vw[1].x = fx + 13.0; vw[1].y = 378.0;
			vw[2].x = fx + 11.0; vw[2].y = 386.0;
			vw[3].x = fx + 2.0;  vw[3].y = 386.0;
			d = wr_poly_sdf_in(x, y, vw, 4);
			recess = wr_max(recess, wr_smooth(-1.0, 1.0, d));
			seam = wr_max(seam, wr_smooth(1.55, 0.25, wr_fabs(d)));
		}
	}

	/* Buttons & fasteners (shape.py lines 23-30) */
	for (i = 0; i < 5; i++)
		wr_add_button_broad(x, y, btns_jade[i][0], btns_jade[i][1], 2.09, &seam, &rim);
	for (i = 0; i < 8; i++)
		wr_add_button_broad(x, y, btns_small[i][0], btns_small[i][1], 1.08, &seam, &rim);
	for (i = 0; i < 2; i++)
		wr_add_button_broad(x, y, btns_fin[i][0], btns_fin[i][1], 3.15, &seam, &rim);
	for (i = 0; i < 3; i++)
		wr_add_button_broad(x, y, btns_large[i][0], btns_large[i][1], 7.04, &seam, &rim);
	wr_add_button_broad(x, y, 172.0, 460.0, 2.08, &seam, &rim);
	wr_add_button_broad(x, y, 172.0, 474.0, 2.08, &seam, &rim);
	wr_add_button_broad(x, y, 250.0, 460.0, 2.08, &seam, &rim);
	wr_add_button_broad(x, y, 250.0, 474.0, 2.08, &seam, &rim);

	return -0.38 * seam - 0.73 * recess + 0.11 * rim;
}

/* ---------- exact R4 inlays.py 3D profiles (arch, flank/collar, jade) */

/* Exact inlays.py::arch() 3D profile (scaled by casting.py 0.73 for chart 99). */
static double wr_arch_profile3d(double x, double y, double *out_mask)
{
	static const struct wraith_pt2 poly_d[10] = {
		{ 0.0, 148.0 }, { 23.0, 105.0 }, { 33.0, 100.0 }, { 46.0, 100.0 },
		{ 61.0, 83.0 }, { 63.0, 68.0 }, { 105.0, 33.0 }, { 118.0, 32.0 },
		{ 118.0, 182.0 }, { 0.0, 188.0 }
	};
	static const struct wraith_pt2 poly_lip[8] = {
		{ 8.0, 177.0 }, { 30.0, 142.0 }, { 45.0, 117.0 }, { 67.0, 96.0 },
		{ 110.0, 57.0 }, { 112.0, 145.0 }, { 83.0, 180.0 }, { 20.0, 190.0 }
	};
	static const struct wraith_pt2 line_rib[5] = {
		{ 27.0, 167.0 }, { 47.0, 141.0 }, { 67.0, 118.0 }, { 91.0, 99.0 }, { 109.0, 88.0 }
	};
	static const double openings[5][2] = {
		{ 34.0, 148.0 }, { 46.6, 128.0 }, { 61.6, 107.0 }, { 80.8, 89.0 }, { 97.5, 74.0 }
	};
	static const struct wraith_pt2 poly_roll[9] = {
		{ 20.0, 186.0 }, { 42.0, 163.0 }, { 58.0, 154.0 }, { 68.0, 149.0 },
		{ 79.0, 141.0 }, { 87.0, 133.0 }, { 95.0, 127.0 }, { 106.0, 120.0 },
		{ 107.0, 176.0 }
	};
	double d, m, lip, rib, roll, prof;
	double t1, t2;
	int i;

	if (x < 0.0 || x > 120.0 || y < 32.0 || y > 192.0)
	{
		if (out_mask)
			*out_mask = 0.0;
		return 0.0;
	}
	d = wr_poly_sdf_in(x, y, poly_d, 10);
	m = wr_smooth(-0.5, 0.14, d) * wr_smooth(112.0, 109.0, x) * wr_smooth(177.0, 170.0, y);
	if (out_mask)
		*out_mask = m;
	if (m <= 1.0e-5)
		return 0.0;

	lip = wr_poly_sdf_in(x, y, poly_lip, 8);
	rib = wr_polyline_dist(x, y, line_rib, 5);
	roll = wr_poly_sdf_in(x, y, poly_roll, 9);

	t1 = rib / 2.6;
	t2 = (roll + 2.7) / 2.4;
	prof = 0.011 * halo_exp(-(t1 * t1)) - 0.009 * wr_smooth(-2.0, 3.0, lip)
		 + 0.013 * halo_exp(-(t2 * t2)) - 0.019 * wr_smooth(-2.0, 2.6, roll);

	for (i = 0; i < 5; i++)
	{
		struct wraith_pt2 op[5];
		double ox = openings[i][0];
		double oy = openings[i][1];
		double sd;

		op[0].x = ox - 6.0; op[0].y = oy + 3.0;
		op[1].x = ox - 3.0; op[1].y = oy + 6.0;
		op[2].x = ox + 4.0; op[2].y = oy + 2.0;
		op[3].x = ox + 6.0; op[3].y = oy - 6.0;
		op[4].x = ox + 3.0; op[4].y = oy - 7.0;
		sd = wr_poly_sdf_in(x, y, op, 5);
		prof -= 0.018 * wr_smooth(-1.4, 1.25, sd);
	}

	prof *= wr_smooth(175.0, 166.0, y) * wr_smooth(109.0, 101.0, x) * wr_smooth(0.0, 6.0, d);
	return m * prof * 0.73;
}

/* Exact inlays.py::flank() 3D profile (scaled by casting.py 0.49 for chart 110). */
static double wr_collar_profile3d(double x, double y, double *out_mask)
{
	static const struct wraith_pt2 poly_d[6] = {
		{ 55.0, 377.0 }, { 241.0, 377.0 }, { 312.0, 405.0 },
		{ 384.0, 406.0 }, { 384.0, 506.0 }, { 56.0, 506.0 }
	};
	static const struct wraith_pt2 poly_cuff[8] = {
		{ 271.0, 465.0 }, { 265.0, 448.0 }, { 243.0, 442.0 }, { 220.0, 446.0 },
		{ 208.0, 454.0 }, { 209.0, 482.0 }, { 236.0, 492.0 }, { 265.0, 485.0 }
	};
	static const struct wraith_pt2 poly_core[7] = {
		{ 232.0, 467.0 }, { 228.0, 452.0 }, { 214.0, 445.0 }, { 200.0, 443.0 },
		{ 198.0, 489.0 }, { 222.0, 486.0 }, { 229.0, 481.0 }
	};
	double d, m, cuff, core, prof, t1, t2;
	int k;

	if (x < 186.0 || x > 292.0 || y < 420.0 || y > 509.0)
	{
		if (out_mask)
			*out_mask = 0.0;
		return 0.0;
	}
	d = wr_poly_sdf_in(x, y, poly_d, 6);
	m = wr_smooth(-0.8, 0.28, d) * wr_smooth(360.0, 338.0, x);
	if (out_mask)
		*out_mask = m;
	if (m <= 1.0e-5)
		return 0.0;

	cuff = wr_poly_sdf_in(x, y, poly_cuff, 8);
	core = wr_poly_sdf_in(x, y, poly_core, 7);
	t1 = (cuff - 1.65) / 1.98;
	t2 = (core + 1.65) / 1.67;

	prof = 0.014 * wr_smooth(-1.8, 2.7, cuff) + 0.010 * halo_exp(-(t1 * t1))
		 + 0.011 * halo_exp(-(t2 * t2)) - 0.023 * wr_smooth(-1.0, 1.85, core);
	prof *= wr_smooth(203.0, 210.0, x) * wr_smooth(497.0, 484.0, y);

	/* Two aft mounting plate recessed pockets & 4 proud pins (i=257, s=-1, j=459,474) */
	for (k = 0; k < 2; k++)
	{
		double j = (k == 0) ? 459.0 : 474.0;
		double ci = 257.0;
		struct wraith_pt2 gp[5];
		double gd;
		double u0 = ci + 5.0;
		double u1 = ci - 2.0;
		double dx0 = x - u0;
		double dx1 = x - u1;
		double dy = y - j;

		gp[0].x = ci + 9.0; gp[0].y = j - 5.0;
		gp[1].x = ci - 6.0; gp[1].y = j - 3.0;
		gp[2].x = ci - 8.0; gp[2].y = j;
		gp[3].x = ci - 5.0; gp[3].y = j + 3.0;
		gp[4].x = ci + 9.0; gp[4].y = j + 5.0;
		gd = wr_poly_sdf_in(x, y, gp, 5);
		prof -= 0.013 * wr_smooth(-1.0, 1.2, gd);
		prof += 0.011 * halo_exp(-(dx0 * dx0 + dy * dy) / 2.38);
		prof += 0.011 * halo_exp(-(dx1 * dx1 + dy * dy) / 2.38);
	}

	return m * prof * 0.49;
}

/* Exact inlays.py::jade() sculpted bezel + recessed glass well + 6 milled light collars. */
static double wr_jade_profile3d(double x, double y, double *out_mask)
{
	static const struct wraith_pt2 poly0[6] = {
		{ 149.0, 165.0 }, { 186.0, 129.5 }, { 205.7, 133.3 },
		{ 200.0, 166.0 }, { 185.0, 179.0 }, { 148.8, 171.8 }
	};
	static const struct wraith_pt2 poly1[6] = {
		{ 210.5, 135.6 }, { 225.6, 138.0 }, { 251.4, 173.2 },
		{ 247.4, 194.5 }, { 210.6, 187.4 }, { 203.6, 164.6 }
	};
	static const double lights[6][2] = {
		{ 174.7, 156.9 }, { 190.8, 158.7 }, { 193.3, 141.8 },
		{ 219.8, 150.0 }, { 238.4, 167.6 }, { 228.5, 176.8 }
	};
	double d, m, core, shadow, h, t0;
	int i;

	if (x < 141.0 || x > 258.0 || y < 123.0 || y > 202.0)
	{
		if (out_mask)
			*out_mask = 0.0;
		return 0.0;
	}
	d = wr_max(wr_poly_sdf_in(x, y, poly0, 6), wr_poly_sdf_in(x, y, poly1, 6));
	m = wr_smooth(-1.2, -0.52, d);
	if (out_mask)
		*out_mask = m;
	if (m <= 1.0e-5)
		return 0.0;

	t0 = (d + 0.10) / 0.48;
	core = wr_smooth(0.86, 1.24, d);
	shadow = 1.0 - wr_smooth(1.0, 10.0, d);
	h = 0.23 * halo_exp(-(t0 * t0)) - 0.87 * wr_smooth(0.06, 1.49, d)
	  + 0.22 * core - 0.40 * shadow * core;

	for (i = 0; i < 6; i++)
	{
		double r = wr_hypot(x - lights[i][0], y - lights[i][1]) / 1.96;
		double tc = r / 0.36;

		h += -0.54 * (1.0 - wr_smooth(0.88, 1.10, r))
		   +  0.85 * (1.0 - wr_smooth(0.55, 0.82, r))
		   +  0.23 * halo_exp(-(tc * tc));
	}

	return m * h * 0.0075;
}

/* ---------- hash tables: per-bone position weld, undirected edges, vertex dedup */

static unsigned long wr_hash_mix(unsigned long h)
{
	h ^= h >> 16;
	h *= 0x7feb352dUL;
	h ^= h >> 15;
	h *= 0x846ca68bUL;
	h ^= h >> 16;
	return h;
}

static int wr_weld_init(struct wraith_weld_table *wt, long cap)
{
	long nb = 64;
	long i;

	memset(wt, 0, sizeof(*wt));
	if (cap < 64)
		cap = 64;
	while (nb < cap * 2)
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

static void wr_weld_free(struct wraith_weld_table *wt)
{
	wr_safe_free(wt->buckets);
	wr_safe_free(wt->next);
	wr_safe_free(wt->qx);
	wr_safe_free(wt->qy);
	wr_safe_free(wt->qz);
	wr_safe_free(wt->bone);
	memset(wt, 0, sizeof(*wt));
}

static long wr_quant(double v)
{
	double s = v * WRAITH_WELD_QUANT;

	return (s >= 0.0) ? (long)(s + 0.5) : (long)(s - 0.5);
}

static long wr_weld_pos_bone(struct wraith_weld_table *wt, double x, double y, double z, short bone)
{
	long qx = wr_quant(x);
	long qy = wr_quant(y);
	long qz = wr_quant(z);
	unsigned long h = wr_hash_mix(
		(unsigned long)qx * 73856093UL ^
		(unsigned long)qy * 19349663UL ^
		(unsigned long)qz * 83492791UL ^
		(unsigned long)(unsigned short)bone * 2654435761UL);
	long slot = (long)(h & (unsigned long)wt->bucket_mask);
	long cur;

	for (cur = wt->buckets[slot]; cur >= 0; cur = wt->next[cur])
	{
		if (wt->qx[cur] == qx && wt->qy[cur] == qy && wt->qz[cur] == qz && wt->bone[cur] == bone)
			return cur;
	}
	if (wt->count >= wt->cap)
		return -1L;
	cur = wt->count++;
	wt->qx[cur] = qx;
	wt->qy[cur] = qy;
	wt->qz[cur] = qz;
	wt->bone[cur] = bone;
	wt->next[cur] = wt->buckets[slot];
	wt->buckets[slot] = cur;
	return cur;
}

static int wr_emap_init(struct wraith_edge_map *em, long cap)
{
	long nb = 64;
	long i;

	memset(em, 0, sizeof(*em));
	if (cap < 64)
		cap = 64;
	while (nb < cap * 2)
		nb <<= 1;
	em->buckets = (long *)malloc((size_t)nb * sizeof(long));
	em->next = (long *)malloc((size_t)cap * sizeof(long));
	em->recs = (struct wraith_edge_rec *)malloc((size_t)cap * sizeof(struct wraith_edge_rec));
	if (!em->buckets || !em->next || !em->recs)
		return 0;
	for (i = 0; i < nb; i++)
		em->buckets[i] = -1L;
	em->bucket_mask = nb - 1L;
	em->cap = cap;
	em->count = 0;
	return 1;
}

static void wr_emap_free(struct wraith_edge_map *em)
{
	wr_safe_free(em->buckets);
	wr_safe_free(em->next);
	wr_safe_free(em->recs);
	memset(em, 0, sizeof(*em));
}

static void wr_emap_add(struct wraith_edge_map *em, long u, long v, long tri_idx, int edge_idx)
{
	long k0 = (u < v) ? u : v;
	long k1 = (u < v) ? v : u;
	int dir = (u < v) ? 1 : 0;
	unsigned long h = wr_hash_mix((unsigned long)k0 * 73856093UL ^ (unsigned long)k1 * 19349663UL);
	long slot = (long)(h & (unsigned long)em->bucket_mask);
	long cur;

	for (cur = em->buckets[slot]; cur >= 0; cur = em->next[cur])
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
			return;
		}
	}
	if (em->count >= em->cap)
		return;
	cur = em->count++;
	em->recs[cur].k0 = k0;
	em->recs[cur].k1 = k1;
	em->recs[cur].tri_a = tri_idx;
	em->recs[cur].edge_a = edge_idx;
	em->recs[cur].dir_a = dir;
	em->recs[cur].tri_b = -1L;
	em->recs[cur].edge_b = -1;
	em->recs[cur].dir_b = 0;
	em->recs[cur].count = 1;
	em->next[cur] = em->buckets[slot];
	em->buckets[slot] = cur;
}

static long wr_emap_find(struct wraith_edge_map const *em, long u, long v)
{
	long k0 = (u < v) ? u : v;
	long k1 = (u < v) ? v : u;
	unsigned long h = wr_hash_mix((unsigned long)k0 * 73856093UL ^ (unsigned long)k1 * 19349663UL);
	long slot = (long)(h & (unsigned long)em->bucket_mask);
	long cur;

	for (cur = em->buckets[slot]; cur >= 0; cur = em->next[cur])
	{
		if (em->recs[cur].k0 == k0 && em->recs[cur].k1 == k1)
			return cur;
	}
	return -1L;
}

static long wr_vdedup_insert(struct wraith_vdedup *vd, struct model_vertex_uncompressed const *v)
{
	long px = wr_quant((double)v->position.x);
	long py = wr_quant((double)v->position.y);
	long pz = wr_quant((double)v->position.z);
	long nx = (long)(v->normal.i * 10000.0f);
	long ny = (long)(v->normal.j * 10000.0f);
	long nz = (long)(v->normal.k * 10000.0f);
	long tu = (long)(v->texcoord.x * 65536.0f);
	long tv = (long)(v->texcoord.y * 65536.0f);
	unsigned long h = wr_hash_mix(
		(unsigned long)px * 73856093UL ^
		(unsigned long)py * 19349663UL ^
		(unsigned long)pz * 83492791UL ^
		(unsigned long)nx * 2971215073UL ^
		(unsigned long)ny * 480636123UL ^
		(unsigned long)nz * 1000003UL ^
		(unsigned long)tu * 334214467UL ^
		(unsigned long)tv * 1610612741UL ^
		(unsigned long)(unsigned short)v->nodes[0] * 1315423911UL);
	long slot = (long)(h & (unsigned long)vd->bucket_mask);
	long cur;

	for (cur = vd->buckets[slot]; cur >= 0; cur = vd->next[cur])
	{
		struct model_vertex_uncompressed const *e = &vd->verts[cur];

		if (wr_fabs((double)(e->position.x - v->position.x)) <= 1.0e-6 &&
			wr_fabs((double)(e->position.y - v->position.y)) <= 1.0e-6 &&
			wr_fabs((double)(e->position.z - v->position.z)) <= 1.0e-6 &&
			wr_fabs((double)(e->normal.i - v->normal.i)) <= 1.0e-4 &&
			wr_fabs((double)(e->normal.j - v->normal.j)) <= 1.0e-4 &&
			wr_fabs((double)(e->normal.k - v->normal.k)) <= 1.0e-4 &&
			wr_fabs((double)(e->texcoord.x - v->texcoord.x)) <= 1.0e-5 &&
			wr_fabs((double)(e->texcoord.y - v->texcoord.y)) <= 1.0e-5 &&
			e->nodes[0] == v->nodes[0] &&
			e->nodes[1] == v->nodes[1] &&
			wr_fabs((double)(e->node_weights[0] - v->node_weights[0])) <= 1.0e-4)
		{
			return cur;
		}
	}
	if (vd->count >= vd->cap)
		return -1L;
	cur = vd->count++;
	vd->verts[cur] = *v;
	vd->next[cur] = vd->buckets[slot];
	vd->buckets[slot] = cur;
	return cur;
}

/* ---------- vertex interpolation, bone blending & TBN orthogonalization */

static void wr_blend_bones(
	struct wraith_sv const *a, double wa,
	struct wraith_sv const *b, double wb,
	struct wraith_sv const *c, double wc,
	short out_nodes[2], real out_weights[2])
{
	short ids[6];
	double wts[6];
	int n = 0;
	struct wraith_sv const *src[3];
	double bw[3];
	int i, j;

	src[0] = a; bw[0] = wa;
	src[1] = b; bw[1] = wb;
	src[2] = c; bw[2] = wc;

	for (i = 0; i < 3; i++)
	{
		if (bw[i] <= 0.0)
			continue;
		for (j = 0; j < 2; j++)
		{
			short nid = src[i]->nodes[j];
			double w = (double)src[i]->node_weights[j] * bw[i];
			int k, found = 0;

			if (w <= 1.0e-7)
				continue;
			for (k = 0; k < n; k++)
			{
				if (ids[k] == nid)
				{
					wts[k] += w;
					found = 1;
					break;
				}
			}
			if (!found && n < 6)
			{
				ids[n] = nid;
				wts[n] = w;
				n++;
			}
		}
	}

	if (n == 0)
	{
		out_nodes[0] = a->nodes[0];
		out_nodes[1] = a->nodes[1];
		out_weights[0] = 1.0f;
		out_weights[1] = 0.0f;
		return;
	}

	/* Sort top 2 weights descending */
	for (i = 0; i < n - 1; i++)
	{
		for (j = i + 1; j < n; j++)
		{
			if (wts[j] > wts[i])
			{
				short ti = ids[i];
				double tw = wts[i];

				ids[i] = ids[j]; wts[i] = wts[j];
				ids[j] = ti;     wts[j] = tw;
			}
		}
	}

	if (n == 1 || wts[1] <= 1.0e-6)
	{
		out_nodes[0] = ids[0];
		out_nodes[1] = ids[0];
		out_weights[0] = 1.0f;
		out_weights[1] = 0.0f;
	}
	else
	{
		double sum = wts[0] + wts[1];
		double w0 = (sum > 1.0e-12) ? (wts[0] / sum) : 1.0;

		out_nodes[0] = ids[0];
		out_nodes[1] = ids[1];
		out_weights[0] = (real)w0;
		out_weights[1] = (real)(1.0 - w0);
	}
}

static void wr_interp_sv(
	struct wraith_sv const *v0, double w0,
	struct wraith_sv const *v1, double w1,
	struct wraith_sv const *v2, double w2,
	struct wraith_sv *out)
{
	out->px = w0 * v0->px + w1 * v1->px + w2 * v2->px;
	out->py = w0 * v0->py + w1 * v1->py + w2 * v2->py;
	out->pz = w0 * v0->pz + w1 * v1->pz + w2 * v2->pz;
	out->nx = w0 * v0->nx + w1 * v1->nx + w2 * v2->nx;
	out->ny = w0 * v0->ny + w1 * v1->ny + w2 * v2->ny;
	out->nz = w0 * v0->nz + w1 * v1->nz + w2 * v2->nz;
	wr_normalize3(&out->nx, &out->ny, &out->nz);
	out->tx = w0 * v0->tx + w1 * v1->tx + w2 * v2->tx;
	out->ty = w0 * v0->ty + w1 * v1->ty + w2 * v2->ty;
	out->tz = w0 * v0->tz + w1 * v1->tz + w2 * v2->tz;
	out->bx = w0 * v0->bx + w1 * v1->bx + w2 * v2->bx;
	out->by = w0 * v0->by + w1 * v1->by + w2 * v2->by;
	out->bz = w0 * v0->bz + w1 * v1->bz + w2 * v2->bz;
	out->u = w0 * v0->u + w1 * v1->u + w2 * v2->u;
	out->v = w0 * v0->v + w1 * v1->v + w2 * v2->v;
	out->tex_x = w0 * v0->tex_x + w1 * v1->tex_x + w2 * v2->tex_x;
	out->tex_y = w0 * v0->tex_y + w1 * v1->tex_y + w2 * v2->tex_y;
	wr_blend_bones(v0, w0, v1, w1, v2, w2, out->nodes, out->node_weights);
}

static void wr_sv_to_model(struct wraith_sv const *sv, struct model_vertex_uncompressed *out)
{
	double nx = sv->nx, ny = sv->ny, nz = sv->nz;
	double tx = sv->tx, ty = sv->ty, tz = sv->tz;
	double bx = sv->bx, by = sv->by, bz = sv->bz;
	double cx, cy, cz, handed, nt, tlen2;

	wr_normalize3(&nx, &ny, &nz);
	wr_cross3(nx, ny, nz, tx, ty, tz, &cx, &cy, &cz);
	handed = (wr_dot3(cx, cy, cz, bx, by, bz) < 0.0) ? -1.0 : 1.0;

	/* Gram-Schmidt orthogonalize T against N */
	nt = wr_dot3(nx, ny, nz, tx, ty, tz);
	tx -= nx * nt;
	ty -= ny * nt;
	tz -= nz * nt;
	tlen2 = tx * tx + ty * ty + tz * tz;
	if (tlen2 > 1.0e-12)
	{
		wr_normalize3(&tx, &ty, &tz);
	}
	else
	{
		double rx = (wr_fabs(nz) < 0.9) ? 0.0 : 0.0;
		double ry = (wr_fabs(nz) < 0.9) ? 0.0 : 1.0;
		double rz = (wr_fabs(nz) < 0.9) ? 1.0 : 0.0;

		wr_cross3(nx, ny, nz, rx, ry, rz, &tx, &ty, &tz);
		wr_normalize3(&tx, &ty, &tz);
	}
	wr_cross3(nx, ny, nz, tx, ty, tz, &bx, &by, &bz);
	bx *= handed;
	by *= handed;
	bz *= handed;
	wr_normalize3(&bx, &by, &bz);

	out->position.x = (real)sv->px;
	out->position.y = (real)sv->py;
	out->position.z = (real)sv->pz;
	out->normal.i = (real)nx;
	out->normal.j = (real)ny;
	out->normal.k = (real)nz;
	out->tangent.i = (real)tx;
	out->tangent.j = (real)ty;
	out->tangent.k = (real)tz;
	out->binormal.i = (real)bx;
	out->binormal.j = (real)by;
	out->binormal.k = (real)bz;
	out->texcoord.x = (real)sv->u;
	out->texcoord.y = (real)sv->v;
	out->nodes[0] = sv->nodes[0];
	out->nodes[1] = sv->nodes[1];
	out->node_weights[0] = sv->node_weights[0];
	out->node_weights[1] = sv->node_weights[1];
}

/* ---------- conformal 3x3 sub-refinement (zero T-junctions) */

static long wr_emit_conformal_3x3(
	struct wraith_tri const *tri,
	int split_mask,
	struct wraith_tri *out)
{
	struct wraith_sv const *v0 = &tri->v[0];
	struct wraith_sv const *v1 = &tri->v[1];
	struct wraith_sv const *v2 = &tri->v[2];
	unsigned char reg = tri->region;
	long emitted = 0;

	if (split_mask == 0)
	{
		out[0] = *tri;
		return 1;
	}
	if (split_mask == 7)
	{
		/* Full 3x3 barycentric subdivision (9 triangles) */
		struct wraith_sv g[4][4];
		int j, k;

		for (j = 0; j <= 3; j++)
		{
			for (k = 0; k <= 3 - j; k++)
			{
				double w1 = (double)j / 3.0;
				double w2 = (double)k / 3.0;
				double w0 = 1.0 - w1 - w2;

				wr_interp_sv(v0, w0, v1, w1, v2, w2, &g[j][k]);
			}
		}
		for (j = 0; j < 3; j++)
		{
			for (k = 0; k < 3 - j; k++)
			{
				out[emitted].v[0] = g[j][k];
				out[emitted].v[1] = g[j + 1][k];
				out[emitted].v[2] = g[j][k + 1];
				out[emitted].region = reg;
				emitted++;
				if (j + k < 2)
				{
					out[emitted].v[0] = g[j][k + 1];
					out[emitted].v[1] = g[j + 1][k];
					out[emitted].v[2] = g[j + 1][k + 1];
					out[emitted].region = reg;
					emitted++;
				}
			}
		}
		return emitted;
	}

	/* 1-edge split (3 triangles) */
	if (split_mask == 1 || split_mask == 2 || split_mask == 4)
	{
		int e = (split_mask == 1) ? 0 : ((split_mask == 2) ? 1 : 2);
		struct wraith_sv const *va = &tri->v[e];
		struct wraith_sv const *vb = &tri->v[(e + 1) % 3];
		struct wraith_sv const *vc = &tri->v[(e + 2) % 3];
		struct wraith_sv pa, pb;

		wr_interp_sv(va, 2.0 / 3.0, vb, 1.0 / 3.0, vc, 0.0, &pa);
		wr_interp_sv(va, 1.0 / 3.0, vb, 2.0 / 3.0, vc, 0.0, &pb);

		out[0].v[0] = *va; out[0].v[1] = pa;  out[0].v[2] = *vc; out[0].region = reg;
		out[1].v[0] = pa;  out[1].v[1] = pb;  out[1].v[2] = *vc; out[1].region = reg;
		out[2].v[0] = pb;  out[2].v[1] = *vb; out[2].v[2] = *vc; out[2].region = reg;
		return 3;
	}

	/* 2-edge split (7 triangles; unsplit edge is (va, vb), opposite vertex vc) */
	{
		int unsplit = (split_mask == 6) ? 0 : ((split_mask == 5) ? 1 : 2);
		struct wraith_sv const *va = &tri->v[unsplit];
		struct wraith_sv const *vb = &tri->v[(unsplit + 1) % 3];
		struct wraith_sv const *vc = &tri->v[(unsplit + 2) % 3];
		struct wraith_sv u1, u2, w1, w2, m;

		wr_interp_sv(vc, 2.0 / 3.0, va, 1.0 / 3.0, vb, 0.0, &u1);
		wr_interp_sv(vc, 1.0 / 3.0, va, 2.0 / 3.0, vb, 0.0, &u2);
		wr_interp_sv(vc, 2.0 / 3.0, vb, 1.0 / 3.0, va, 0.0, &w1);
		wr_interp_sv(vc, 1.0 / 3.0, vb, 2.0 / 3.0, va, 0.0, &w2);
		wr_interp_sv(va, 1.0 / 3.0, vb, 1.0 / 3.0, vc, 1.0 / 3.0, &m);

		out[0].v[0] = *vc; out[0].v[1] = u1;  out[0].v[2] = w1;  out[0].region = reg;
		out[1].v[0] = u1;  out[1].v[1] = u2;  out[1].v[2] = m;   out[1].region = reg;
		out[2].v[0] = u1;  out[2].v[1] = m;   out[2].v[2] = w1;  out[2].region = reg;
		out[3].v[0] = m;   out[3].v[1] = w2;  out[3].v[2] = w1;  out[3].region = reg;
		out[4].v[0] = u2;  out[4].v[1] = *va; out[4].v[2] = m;   out[4].region = reg;
		out[5].v[0] = m;   out[5].v[1] = *va; out[5].v[2] = *vb; out[5].region = reg;
		out[6].v[0] = m;   out[6].v[1] = *vb; out[6].v[2] = w2;  out[6].region = reg;
		return 7;
	}
}

/* ---------- Stage 3: R4 casting.py 3D sculpt on a hero region */

static int wr_sculpt_region(
	struct wraith_tri *tris,
	long tcount,
	unsigned char target_region,
	double winding_sign)
{
	struct wraith_weld_table wt;
	struct wraith_edge_map em;
	long *reg_tris = NULL;
	long *vix = NULL;
	double *old_px = NULL, *old_py = NULL, *old_pz = NULL;
	double *base_ax = NULL, *base_ay = NULL, *base_az = NULL;
	double *step_x = NULL, *step_y = NULL, *step_z = NULL;
	double *acc_x = NULL, *acc_y = NULL, *acc_z = NULL;
	double *w_cnt = NULL;
	unsigned char *fixed = NULL;
	unsigned char *bad_v = NULL;
	unsigned char *ring_v = NULL;
	long rcount = 0;
	long i, t;
	int iter, pass;
	int ok = 0;

	memset(&wt, 0, sizeof(wt));
	memset(&em, 0, sizeof(em));

	for (t = 0; t < tcount; t++)
	{
		if (tris[t].region == target_region)
			rcount++;
	}
	if (rcount <= 0)
		return 1;

	reg_tris = (long *)malloc((size_t)rcount * sizeof(long));
	vix = (long *)malloc((size_t)(rcount * 3) * sizeof(long));
	old_px = (double *)malloc((size_t)(rcount * 3) * sizeof(double));
	old_py = (double *)malloc((size_t)(rcount * 3) * sizeof(double));
	old_pz = (double *)malloc((size_t)(rcount * 3) * sizeof(double));
	base_ax = (double *)malloc((size_t)rcount * sizeof(double));
	base_ay = (double *)malloc((size_t)rcount * sizeof(double));
	base_az = (double *)malloc((size_t)rcount * sizeof(double));
	if (!reg_tris || !vix || !old_px || !old_py || !old_pz ||
		!base_ax || !base_ay || !base_az)
		goto cleanup;
	if (!wr_weld_init(&wt, rcount * 3 + 16))
		goto cleanup;
	if (!wr_emap_init(&em, rcount * 3 + 16))
		goto cleanup;

	i = 0;
	for (t = 0; t < tcount; t++)
	{
		if (tris[t].region == target_region)
			reg_tris[i++] = t;
	}

	for (i = 0; i < rcount; i++)
	{
		struct wraith_tri const *tr = &tris[reg_tris[i]];
		int c;

		for (c = 0; c < 3; c++)
		{
			long wid = wr_weld_pos_bone(&wt, tr->v[c].px, tr->v[c].py, tr->v[c].pz, tr->v[c].nodes[0]);

			if (wid < 0)
				goto cleanup;
			vix[i * 3 + c] = wid;
			old_px[i * 3 + c] = tr->v[c].px;
			old_py[i * 3 + c] = tr->v[c].py;
			old_pz[i * 3 + c] = tr->v[c].pz;
		}
		for (c = 0; c < 3; c++)
			wr_emap_add(&em, vix[i * 3 + c], vix[i * 3 + (c + 1) % 3], i, c);
		wr_cross3(
			tr->v[1].px - tr->v[0].px, tr->v[1].py - tr->v[0].py, tr->v[1].pz - tr->v[0].pz,
			tr->v[2].px - tr->v[0].px, tr->v[2].py - tr->v[0].py, tr->v[2].pz - tr->v[0].pz,
			&base_ax[i], &base_ay[i], &base_az[i]);
	}

	step_x = (double *)calloc((size_t)wt.count, sizeof(double));
	step_y = (double *)calloc((size_t)wt.count, sizeof(double));
	step_z = (double *)calloc((size_t)wt.count, sizeof(double));
	acc_x = (double *)calloc((size_t)wt.count, sizeof(double));
	acc_y = (double *)calloc((size_t)wt.count, sizeof(double));
	acc_z = (double *)calloc((size_t)wt.count, sizeof(double));
	w_cnt = (double *)calloc((size_t)wt.count, sizeof(double));
	fixed = (unsigned char *)calloc((size_t)wt.count, sizeof(unsigned char));
	bad_v = (unsigned char *)calloc((size_t)wt.count, sizeof(unsigned char));
	ring_v = (unsigned char *)calloc((size_t)wt.count, sizeof(unsigned char));
	if (!step_x || !step_y || !step_z || !acc_x || !acc_y || !acc_z ||
		!w_cnt || !fixed || !bad_v || !ring_v)
		goto cleanup;

	/* Lock every open boundary edge of the refined patch (casting.py line 42) */
	for (i = 0; i < em.count; i++)
	{
		if (em.recs[i].count != 2)
		{
			fixed[em.recs[i].k0] = 1;
			fixed[em.recs[i].k1] = 1;
		}
	}

	/* Evaluate per-corner 3D casting profile and average onto welded vertices (casting.py line 49) */
	for (i = 0; i < rcount; i++)
	{
		struct wraith_tri const *tr = &tris[reg_tris[i]];
		int c;

		for (c = 0; c < 3; c++)
		{
			long wid = vix[i * 3 + c];
			double tx = tr->v[c].tex_x;
			double ty = tr->v[c].tex_y;
			double delta = 0.0;

			if (target_region == WRAITH_SUB_ARCH)
				delta = wr_arch_profile3d(tx, ty, NULL);
			else if (target_region == WRAITH_SUB_COLLAR)
				delta = wr_collar_profile3d(tx, ty, NULL);
			else if (target_region == WRAITH_SUB_JADE)
				delta = wr_jade_profile3d(tx, ty, NULL);

			step_x[wid] += tr->v[c].nx * delta;
			step_y[wid] += tr->v[c].ny * delta;
			step_z[wid] += tr->v[c].nz * delta;
			w_cnt[wid] += 1.0;
		}
	}
	for (i = 0; i < wt.count; i++)
	{
		if (w_cnt[i] > 0.0)
		{
			double inv = 1.0 / w_cnt[i];

			step_x[i] *= inv;
			step_y[i] *= inv;
			step_z[i] *= inv;
		}
	}

	/* 3-pass neighborhood smoothing (casting.py lines 50-51: 0.43 * step + 0.57 * avg) */
	for (pass = 0; pass < 3; pass++)
	{
		memset(acc_x, 0, (size_t)wt.count * sizeof(double));
		memset(acc_y, 0, (size_t)wt.count * sizeof(double));
		memset(acc_z, 0, (size_t)wt.count * sizeof(double));
		for (i = 0; i < rcount; i++)
		{
			long i0 = vix[i * 3 + 0];
			long i1 = vix[i * 3 + 1];
			long i2 = vix[i * 3 + 2];
			double mx = (step_x[i0] + step_x[i1] + step_x[i2]) / 3.0;
			double my = (step_y[i0] + step_y[i1] + step_y[i2]) / 3.0;
			double mz = (step_z[i0] + step_z[i1] + step_z[i2]) / 3.0;

			acc_x[i0] += mx; acc_y[i0] += my; acc_z[i0] += mz;
			acc_x[i1] += mx; acc_y[i1] += my; acc_z[i1] += mz;
			acc_x[i2] += mx; acc_y[i2] += my; acc_z[i2] += mz;
		}
		for (i = 0; i < wt.count; i++)
		{
			if (w_cnt[i] > 0.0)
			{
				double inv = 1.0 / w_cnt[i];

				step_x[i] = 0.43 * step_x[i] + 0.57 * (acc_x[i] * inv);
				step_y[i] = 0.43 * step_y[i] + 0.57 * (acc_y[i] * inv);
				step_z[i] = 0.43 * step_z[i] + 0.57 * (acc_z[i] * inv);
			}
		}
	}

	/* Keep patch border fixed and clamp max shift for collision clearance */
	for (i = 0; i < wt.count; i++)
	{
		if (fixed[i])
		{
			step_x[i] = 0.0;
			step_y[i] = 0.0;
			step_z[i] = 0.0;
		}
		else
		{
			double len = sqrt(step_x[i] * step_x[i] + step_y[i] * step_y[i] + step_z[i] * step_z[i]);

			if (len > WRAITH_MAX_SHIFT_GUARD)
			{
				double sc = WRAITH_MAX_SHIFT_GUARD / len;

				step_x[i] *= sc;
				step_y[i] *= sc;
				step_z[i] *= sc;
			}
		}
	}

	/* 100-iteration ring-propagated area-preserving backoff (casting.py lines 58-64) */
	for (iter = 0; iter < WRAITH_CASTING_ITERS; iter++)
	{
		int any_bad = 0;

		memset(bad_v, 0, (size_t)wt.count);
		for (i = 0; i < rcount; i++)
		{
			long i0 = vix[i * 3 + 0];
			long i1 = vix[i * 3 + 1];
			long i2 = vix[i * 3 + 2];
			double p0x = old_px[i * 3 + 0] + step_x[i0];
			double p0y = old_py[i * 3 + 0] + step_y[i0];
			double p0z = old_pz[i * 3 + 0] + step_z[i0];
			double p1x = old_px[i * 3 + 1] + step_x[i1];
			double p1y = old_py[i * 3 + 1] + step_y[i1];
			double p1z = old_pz[i * 3 + 1] + step_z[i1];
			double p2x = old_px[i * 3 + 2] + step_x[i2];
			double p2y = old_py[i * 3 + 2] + step_y[i2];
			double p2z = old_pz[i * 3 + 2] + step_z[i2];
			double fx, fy, fz, a0_sq, adot;

			wr_cross3(p1x - p0x, p1y - p0y, p1z - p0z,
				p2x - p0x, p2y - p0y, p2z - p0z, &fx, &fy, &fz);
			a0_sq = wr_dot3(base_ax[i], base_ay[i], base_az[i], base_ax[i], base_ay[i], base_az[i]);
			adot = wr_dot3(fx, fy, fz, base_ax[i], base_ay[i], base_az[i]);
			if (a0_sq > 1.0e-18 && adot < 0.40 * a0_sq)
			{
				bad_v[i0] = 1;
				bad_v[i1] = 1;
				bad_v[i2] = 1;
				any_bad = 1;
			}
		}
		if (!any_bad)
			break;

		/* Expand 1-ring around bad vertices (casting.py line 63) */
		memset(ring_v, 0, (size_t)wt.count);
		for (i = 0; i < rcount; i++)
		{
			long i0 = vix[i * 3 + 0];
			long i1 = vix[i * 3 + 1];
			long i2 = vix[i * 3 + 2];

			if (bad_v[i0] || bad_v[i1] || bad_v[i2])
			{
				ring_v[i0] = 1;
				ring_v[i1] = 1;
				ring_v[i2] = 1;
			}
		}
		for (i = 0; i < wt.count; i++)
		{
			if (ring_v[i])
			{
				step_x[i] *= 0.75;
				step_y[i] *= 0.75;
				step_z[i] *= 0.75;
			}
		}
	}

	/* Apply displaced positions */
	for (i = 0; i < rcount; i++)
	{
		struct wraith_tri *tr = &tris[reg_tris[i]];
		int c;

		for (c = 0; c < 3; c++)
		{
			long wid = vix[i * 3 + c];

			tr->v[c].px = old_px[i * 3 + c] + step_x[wid];
			tr->v[c].py = old_py[i * 3 + c] + step_y[wid];
			tr->v[c].pz = old_pz[i * 3 + c] + step_z[wid];
		}
	}

	/* Molded normal tilt (casting.py lines 67-68: n = unit(n + 0.91 * avg(tilt))) */
	memset(acc_x, 0, (size_t)wt.count * sizeof(double));
	memset(acc_y, 0, (size_t)wt.count * sizeof(double));
	memset(acc_z, 0, (size_t)wt.count * sizeof(double));
	for (i = 0; i < rcount; i++)
	{
		struct wraith_tri const *tr = &tris[reg_tris[i]];
		double fx, fy, fz, bx, by, bz;
		double tx, ty, tz;
		double sgn;
		int c;

		wr_cross3(
			tr->v[1].px - tr->v[0].px, tr->v[1].py - tr->v[0].py, tr->v[1].pz - tr->v[0].pz,
			tr->v[2].px - tr->v[0].px, tr->v[2].py - tr->v[0].py, tr->v[2].pz - tr->v[0].pz,
			&fx, &fy, &fz);
		bx = base_ax[i]; by = base_ay[i]; bz = base_az[i];
		wr_normalize3(&fx, &fy, &fz);
		wr_normalize3(&bx, &by, &bz);
		sgn = (wr_dot3(base_ax[i], base_ay[i], base_az[i],
			tr->v[0].nx, tr->v[0].ny, tr->v[0].nz) < 0.0) ? -1.0 : 1.0;
		if (winding_sign < 0.0 && wr_dot3(base_ax[i], base_ay[i], base_az[i],
			tr->v[0].nx, tr->v[0].ny, tr->v[0].nz) == 0.0)
			sgn = -1.0;
		tx = (fx - bx) * sgn;
		ty = (fy - by) * sgn;
		tz = (fz - bz) * sgn;
		for (c = 0; c < 3; c++)
		{
			long wid = vix[i * 3 + c];

			acc_x[wid] += tx;
			acc_y[wid] += ty;
			acc_z[wid] += tz;
		}
	}
	for (i = 0; i < rcount; i++)
	{
		struct wraith_tri *tr = &tris[reg_tris[i]];
		int c;

		for (c = 0; c < 3; c++)
		{
			long wid = vix[i * 3 + c];

			if (!fixed[wid] && w_cnt[wid] > 0.0)
			{
				double inv = 0.91 / w_cnt[wid];

				tr->v[c].nx += acc_x[wid] * inv;
				tr->v[c].ny += acc_y[wid] * inv;
				tr->v[c].nz += acc_z[wid] * inv;
				wr_normalize3(&tr->v[c].nx, &tr->v[c].ny, &tr->v[c].nz);
			}
		}
	}

	ok = 1;

cleanup:
	wr_safe_free(ring_v);
	wr_safe_free(bad_v);
	wr_safe_free(fixed);
	wr_safe_free(w_cnt);
	wr_safe_free(acc_z);
	wr_safe_free(acc_y);
	wr_safe_free(acc_x);
	wr_safe_free(step_z);
	wr_safe_free(step_y);
	wr_safe_free(step_x);
	wr_emap_free(&em);
	wr_weld_free(&wt);
	wr_safe_free(base_az);
	wr_safe_free(base_ay);
	wr_safe_free(base_ax);
	wr_safe_free(old_pz);
	wr_safe_free(old_py);
	wr_safe_free(old_px);
	wr_safe_free(vix);
	wr_safe_free(reg_tris);
	return ok;
}

/* ---------- main runtime refinement entrypoint */

int scenery_wraith_refine_part(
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
	int ok = 0;
	int div;
	long i, t;
	long grid_pts, grid_tris;
	double min_x = 1.0e9, min_y = 1.0e9, min_z = 1.0e9;
	double max_x = -1.0e9, max_y = -1.0e9, max_z = -1.0e9;
	double su, sv;
	double winding_accum = 0.0;
	double winding_sign = 1.0;

	struct wraith_sv *src_sv = NULL;
	unsigned char *src_region = NULL;
	double *src_fnx = NULL, *src_fny = NULL, *src_fnz = NULL;
	struct wraith_weld_table wt_src;
	struct wraith_edge_map em_src;

	struct wraith_sv *grid_verts = NULL;
	struct wraith_sv *grid_orig = NULL;
	struct wraith_tri *base_tris = NULL;
	long total_base_tris = 0;

	struct wraith_weld_table wt_base;
	struct wraith_edge_map em_base;
	long *base_vix = NULL;
	double *b_ax = NULL, *b_ay = NULL, *b_az = NULL;
	double *w_nx = NULL, *w_ny = NULL, *w_nz = NULL;
	double *w_dx = NULL, *w_dy = NULL, *w_dz = NULL;
	double *w_h = NULL, *w_cnt = NULL;
	double *w_tx = NULL, *w_ty = NULL, *w_tz = NULL;
	unsigned char *w_bdy = NULL;
	unsigned char *w_lock = NULL;

	struct wraith_tri *final_tris = NULL;
	long final_cap = 0;
	long final_tcount = 0;

	struct model_vertex_uncompressed *verts = NULL;
	unsigned short *tris = NULL;
	struct wraith_vdedup vd;
	long out_tc = 0;
	int iter;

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

	if (!scenery_wraith_r4_enabled())
		return 0;
	if (!in_verts || !in_tris || in_vcount < 3 || in_tcount < 1 || in_tcount > 2000)
		return 0;
	if (part_role != SCENERY_WRAITH_PART_SHINY && part_role != SCENERY_WRAITH_PART_DIFFUSE)
		return 0;
	if (lod_slot != 4 && lod_slot != 3)
		return 0;

	div = (lod_slot == 4) ? 3 : 2;
	su = (wr_fabs((double)uv_scale_u) > 1.0e-5) ? (double)uv_scale_u : 1.0;
	sv = (wr_fabs((double)uv_scale_v) > 1.0e-5) ? (double)uv_scale_v : 1.0;

	/* Validate input bounds against stock Covenant Wraith hull (~[-2.1..1.1] x [-1.6..1.6] x [-0.1..1.3]) */
	for (i = 0; i < in_vcount; i++)
	{
		double px = (double)in_verts[i].position.x;
		double py = (double)in_verts[i].position.y;
		double pz = (double)in_verts[i].position.z;

		if (!wr_is_finite(px) || !wr_is_finite(py) || !wr_is_finite(pz))
			return 0;
		if (px < min_x) min_x = px;
		if (px > max_x) max_x = px;
		if (py < min_y) min_y = py;
		if (py > max_y) max_y = py;
		if (pz < min_z) min_z = pz;
		if (pz > max_z) max_z = pz;
	}
	if (min_x < -2.6 || max_x > 1.6 || min_y < -2.2 || max_y > 2.2 || min_z < -0.5 || max_z > 1.9)
		return 0;
	if ((max_x - min_x) < 1.0 || (max_y - min_y) < 1.0)
		return 0;

	/* Convert input vertices & classify source triangles */
	src_sv = (struct wraith_sv *)malloc((size_t)in_vcount * sizeof(struct wraith_sv));
	src_region = (unsigned char *)calloc((size_t)in_tcount, sizeof(unsigned char));
	src_fnx = (double *)calloc((size_t)in_tcount, sizeof(double));
	src_fny = (double *)calloc((size_t)in_tcount, sizeof(double));
	src_fnz = (double *)calloc((size_t)in_tcount, sizeof(double));
	if (!src_sv || !src_region || !src_fnx || !src_fny || !src_fnz)
		goto cleanup;

	for (i = 0; i < in_vcount; i++)
	{
		src_sv[i].px = (double)in_verts[i].position.x;
		src_sv[i].py = (double)in_verts[i].position.y;
		src_sv[i].pz = (double)in_verts[i].position.z;
		src_sv[i].nx = (double)in_verts[i].normal.i;
		src_sv[i].ny = (double)in_verts[i].normal.j;
		src_sv[i].nz = (double)in_verts[i].normal.k;
		wr_normalize3(&src_sv[i].nx, &src_sv[i].ny, &src_sv[i].nz);
		src_sv[i].tx = (double)in_verts[i].tangent.i;
		src_sv[i].ty = (double)in_verts[i].tangent.j;
		src_sv[i].tz = (double)in_verts[i].tangent.k;
		src_sv[i].bx = (double)in_verts[i].binormal.i;
		src_sv[i].by = (double)in_verts[i].binormal.j;
		src_sv[i].bz = (double)in_verts[i].binormal.k;
		src_sv[i].u = (double)in_verts[i].texcoord.x;
		src_sv[i].v = (double)in_verts[i].texcoord.y;
		src_sv[i].tex_x = wr_fract(src_sv[i].u * su) * 512.0;
		src_sv[i].tex_y = wr_fract(src_sv[i].v * sv) * 512.0;
		src_sv[i].nodes[0] = in_verts[i].nodes[0];
		src_sv[i].nodes[1] = in_verts[i].nodes[1];
		src_sv[i].node_weights[0] = in_verts[i].node_weights[0];
		src_sv[i].node_weights[1] = in_verts[i].node_weights[1];
	}

	if (!wr_weld_init(&wt_src, in_vcount + 16))
		goto cleanup;
	if (!wr_emap_init(&em_src, in_tcount * 3 + 16))
		goto cleanup;

	for (t = 0; t < in_tcount; t++)
	{
		unsigned short i0 = in_tris[t * 3 + 0];
		unsigned short i1 = in_tris[t * 3 + 1];
		unsigned short i2 = in_tris[t * 3 + 2];
		double cx, cy, cz, anx, any, anz, dp;
		double cu, cv;
		short b0;
		long w0, w1, w2;

		if ((long)i0 >= in_vcount || (long)i1 >= in_vcount || (long)i2 >= in_vcount)
			goto cleanup;
		if (i0 == i1 || i1 == i2 || i2 == i0)
			continue;

		wr_cross3(
			src_sv[i1].px - src_sv[i0].px, src_sv[i1].py - src_sv[i0].py, src_sv[i1].pz - src_sv[i0].pz,
			src_sv[i2].px - src_sv[i0].px, src_sv[i2].py - src_sv[i0].py, src_sv[i2].pz - src_sv[i0].pz,
			&cx, &cy, &cz);
		anx = src_sv[i0].nx + src_sv[i1].nx + src_sv[i2].nx;
		any = src_sv[i0].ny + src_sv[i1].ny + src_sv[i2].ny;
		anz = src_sv[i0].nz + src_sv[i1].nz + src_sv[i2].nz;
		dp = wr_dot3(cx, cy, cz, anx, any, anz);
		winding_accum += dp;

		wr_normalize3(&cx, &cy, &cz);
		if (dp < 0.0)
		{
			cx = -cx;
			cy = -cy;
			cz = -cz;
		}
		src_fnx[t] = cx;
		src_fny[t] = cy;
		src_fnz[t] = cz;

		w0 = wr_weld_pos_bone(&wt_src, src_sv[i0].px, src_sv[i0].py, src_sv[i0].pz, src_sv[i0].nodes[0]);
		w1 = wr_weld_pos_bone(&wt_src, src_sv[i1].px, src_sv[i1].py, src_sv[i1].pz, src_sv[i1].nodes[0]);
		w2 = wr_weld_pos_bone(&wt_src, src_sv[i2].px, src_sv[i2].py, src_sv[i2].pz, src_sv[i2].nodes[0]);
		if (w0 < 0 || w1 < 0 || w2 < 0)
			goto cleanup;
		wr_emap_add(&em_src, w0, w1, t, 0);
		wr_emap_add(&em_src, w1, w2, t, 1);
		wr_emap_add(&em_src, w2, w0, t, 2);

		/* Classify hero conformal sub-refinement regions (all strictly on hull bone 0) */
		b0 = src_sv[i0].nodes[0];
		cu = (src_sv[i0].tex_x + src_sv[i1].tex_x + src_sv[i2].tex_x) / 3.0;
		cv = (src_sv[i0].tex_y + src_sv[i1].tex_y + src_sv[i2].tex_y) / 3.0;
		if (b0 == 0 && src_sv[i1].nodes[0] == 0 && src_sv[i2].nodes[0] == 0)
		{
			if (part_role == SCENERY_WRAITH_PART_DIFFUSE && cu < 120.0 && cv > 30.0 && cv < 200.0)
				src_region[t] = WRAITH_SUB_ARCH;
			else if (part_role == SCENERY_WRAITH_PART_DIFFUSE && cu > 186.0 && cu < 288.0 && cv > 423.0)
				src_region[t] = WRAITH_SUB_COLLAR;
			else if (part_role == SCENERY_WRAITH_PART_SHINY && cu > 140.0 && cu < 260.0 && cv > 120.0 && cv < 205.0)
				src_region[t] = WRAITH_SUB_JADE;
		}
	}
	winding_sign = (winding_accum < 0.0) ? -1.0 : 1.0;

	/* Stage 1: Base barycentric grid (div=3 LOD4, div=2 LOD3) + make.py Hermite & bevel */
	grid_pts = (long)((div + 1) * (div + 2) / 2);
	grid_tris = (long)(div * div);
	grid_verts = (struct wraith_sv *)malloc((size_t)(in_tcount * grid_pts) * sizeof(struct wraith_sv));
	grid_orig = (struct wraith_sv *)malloc((size_t)(in_tcount * grid_pts) * sizeof(struct wraith_sv));
	if (!grid_verts || !grid_orig)
		goto cleanup;

	for (t = 0; t < in_tcount; t++)
	{
		unsigned short i0 = in_tris[t * 3 + 0];
		unsigned short i1 = in_tris[t * 3 + 1];
		unsigned short i2 = in_tris[t * 3 + 2];
		long base = t * grid_pts;
		int j, k, idx = 0;

		for (j = 0; j <= div; j++)
		{
			for (k = 0; k <= div - j; k++)
			{
				double w1 = (double)j / (double)div;
				double w2 = (double)k / (double)div;
				double w0 = 1.0 - w1 - w2;

				wr_interp_sv(&src_sv[i0], w0, &src_sv[i1], w1, &src_sv[i2], w2, &grid_verts[base + idx]);
				grid_orig[base + idx] = grid_verts[base + idx];
				idx++;
			}
		}
	}

	/* Apply make.py curved-edge cubic Hermite smoothing (0.088 * 0.8) & hard-edge bevel (0.0047, 0.96) */
	for (i = 0; i < em_src.count; i++)
	{
		struct wraith_edge_rec const *er = &em_src.recs[i];
		long ta, tb;
		int ea, eb, a, b, c, d;
		unsigned short ia, ib, ic, id;
		double fn_dot, na_nc, nb_nd;
		double ex, ey, ez;

		if (er->count != 2 || er->tri_a < 0 || er->tri_b < 0)
			continue;
		ta = er->tri_a;
		tb = er->tri_b;
		ea = er->edge_a;
		eb = er->edge_b;
		fn_dot = wr_dot3(src_fnx[ta], src_fny[ta], src_fnz[ta], src_fnx[tb], src_fny[tb], src_fnz[tb]);
		if (fn_dot < -0.55)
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

		ia = in_tris[ta * 3 + a];
		ib = in_tris[ta * 3 + b];
		ic = in_tris[tb * 3 + c];
		id = in_tris[tb * 3 + d];
		ex = src_sv[ib].px - src_sv[ia].px;
		ey = src_sv[ib].py - src_sv[ia].py;
		ez = src_sv[ib].pz - src_sv[ia].pz;

		na_nc = wr_dot3(src_sv[ia].nx, src_sv[ia].ny, src_sv[ia].nz, src_sv[ic].nx, src_sv[ic].ny, src_sv[ic].nz);
		nb_nd = wr_dot3(src_sv[ib].nx, src_sv[ib].ny, src_sv[ib].nz, src_sv[id].nx, src_sv[id].ny, src_sv[id].nz);

		if (wr_min(na_nc, nb_nd) > 0.985 && fn_dot > 0.68)
		{
			/* Continuous curved-edge cubic Hermite (make.py: clamp 0.088, scale 0.8) */
			double nx = src_sv[ia].nx + src_sv[ic].nx;
			double ny = src_sv[ia].ny + src_sv[ic].ny;
			double nz = src_sv[ia].nz + src_sv[ic].nz;
			double mx = src_sv[ib].nx + src_sv[id].nx;
			double my = src_sv[ib].ny + src_sv[id].ny;
			double mz = src_sv[ib].nz + src_sv[id].nz;
			double s0, s1, dax, day, daz, dbx, dby, dbz;
			int side;

			wr_normalize3(&nx, &ny, &nz);
			wr_normalize3(&mx, &my, &mz);
			s0 = wr_clamp(wr_dot3(ex, ey, ez, nx, ny, nz), -0.088, 0.088) * 0.8;
			s1 = wr_clamp(wr_dot3(ex, ey, ez, mx, my, mz), -0.088, 0.088) * 0.8;
			dax = -nx * s0; day = -ny * s0; daz = -nz * s0;
			dbx =  mx * s1; dby =  my * s1; dbz =  mz * s1;

			for (side = 0; side < 2; side++)
			{
				long tk = (side == 0) ? ta : tb;
				int vl = (side == 0) ? a : c;
				int vh = (side == 0) ? b : d;
				long base = tk * grid_pts;
				int j, k, idx = 0;

				for (j = 0; j <= div; j++)
				{
					for (k = 0; k <= div - j; k++)
					{
						double bw[3];
						double A, B, ab;

						bw[1] = (double)j / (double)div;
						bw[2] = (double)k / (double)div;
						bw[0] = 1.0 - bw[1] - bw[2];
						A = bw[vl];
						B = bw[vh];
						ab = A * B;
						grid_verts[base + idx].px += ab * (A * dax + B * dbx);
						grid_verts[base + idx].py += ab * (A * day + B * dby);
						grid_verts[base + idx].pz += ab * (A * daz + B * dbz);
						idx++;
					}
				}
			}
		}
		else if (fn_dot > -0.15 && fn_dot < 0.92)
		{
			/* Hard-edge normal bevel (make.py: width 0.0047, blend 0.96);
			 * skip razor-thin double-sided fin edges (fn_dot <= -0.15). */
			double avgx = src_fnx[ta] + src_fnx[tb];
			double avgy = src_fny[ta] + src_fny[tb];
			double avgz = src_fnz[ta] + src_fnz[tb];
			double elen = sqrt(ex * ex + ey * ey + ez * ez);
			int side;

			wr_normalize3(&avgx, &avgy, &avgz);
			if (elen < 1.0e-8)
				elen = 1.0e-8;
			for (side = 0; side < 2; side++)
			{
				long tk = (side == 0) ? ta : tb;
				int vl = (side == 0) ? a : c;
				int vh = (side == 0) ? b : d;
				int vo = 3 - vl - vh;
				unsigned short il = in_tris[tk * 3 + vl];
				unsigned short io = in_tris[tk * 3 + vo];
				double ox = src_sv[io].px - src_sv[il].px;
				double oy = src_sv[io].py - src_sv[il].py;
				double oz = src_sv[io].pz - src_sv[il].pz;
				double cx, cy, cz, alt;
				long base = tk * grid_pts;
				int j, k, idx = 0;

				wr_cross3(ox, oy, oz, ex, ey, ez, &cx, &cy, &cz);
				alt = sqrt(cx * cx + cy * cy + cz * cz) / elen;
				for (j = 0; j <= div; j++)
				{
					for (k = 0; k <= div - j; k++)
					{
						double bw[3];
						double blend;

						bw[1] = (double)j / (double)div;
						bw[2] = (double)k / (double)div;
						bw[0] = 1.0 - bw[1] - bw[2];
						blend = halo_exp(-bw[vo] * alt / 0.0047) * wr_min(1.0, 5.0 * wr_min(bw[vl], bw[vh]));
						grid_verts[base + idx].nx += blend * (avgx - src_fnx[tk]) * 0.96;
						grid_verts[base + idx].ny += blend * (avgy - src_fny[tk]) * 0.96;
						grid_verts[base + idx].nz += blend * (avgz - src_fnz[tk]) * 0.96;
						idx++;
					}
				}
			}
		}
	}

	/* 15-iteration Hermite area-preserving pullback (make.py / prepare.py lines 85-90) */
	for (t = 0; t < in_tcount; t++)
	{
		long base = t * grid_pts;

		for (iter = 0; iter < WRAITH_HERMITE_ITERS; iter++)
		{
			int bad = 0;
			int j, k, row_off = 0;

			for (j = 0; j < div; j++)
			{
				int next_row = row_off + (div - j + 1);

				for (k = 0; k < div - j; k++)
				{
					int sub;
					int i0_s, i1_s, i2_s;

					for (sub = 0; sub < 2; sub++)
					{
						double a0x, a0y, a0z, a1x, a1y, a1z, a0sq;

						if (sub == 0)
						{
							i0_s = row_off + k;
							i1_s = next_row + k;
							i2_s = row_off + k + 1;
						}
						else
						{
							if (j + k >= div - 1)
								continue;
							i0_s = row_off + k + 1;
							i1_s = next_row + k;
							i2_s = next_row + k + 1;
						}
						wr_cross3(
							grid_orig[base + i1_s].px - grid_orig[base + i0_s].px,
							grid_orig[base + i1_s].py - grid_orig[base + i0_s].py,
							grid_orig[base + i1_s].pz - grid_orig[base + i0_s].pz,
							grid_orig[base + i2_s].px - grid_orig[base + i0_s].px,
							grid_orig[base + i2_s].py - grid_orig[base + i0_s].py,
							grid_orig[base + i2_s].pz - grid_orig[base + i0_s].pz,
							&a0x, &a0y, &a0z);
						a0sq = wr_dot3(a0x, a0y, a0z, a0x, a0y, a0z);
						if (a0sq <= 1.0e-18)
							continue;
						wr_cross3(
							grid_verts[base + i1_s].px - grid_verts[base + i0_s].px,
							grid_verts[base + i1_s].py - grid_verts[base + i0_s].py,
							grid_verts[base + i1_s].pz - grid_verts[base + i0_s].pz,
							grid_verts[base + i2_s].px - grid_verts[base + i0_s].px,
							grid_verts[base + i2_s].py - grid_verts[base + i0_s].py,
							grid_verts[base + i2_s].pz - grid_verts[base + i0_s].pz,
							&a1x, &a1y, &a1z);
						if (wr_dot3(a1x, a1y, a1z, a0x, a0y, a0z) <= 0.0)
							bad = 1;
					}
				}
				row_off = next_row;
			}
			if (!bad)
				break;
			for (i = 0; i < grid_pts; i++)
			{
				grid_verts[base + i].px = 0.5 * (grid_orig[base + i].px + grid_verts[base + i].px);
				grid_verts[base + i].py = 0.5 * (grid_orig[base + i].py + grid_verts[base + i].py);
				grid_verts[base + i].pz = 0.5 * (grid_orig[base + i].pz + grid_verts[base + i].pz);
			}
		}
		for (i = 0; i < grid_pts; i++)
			wr_normalize3(&grid_verts[base + i].nx, &grid_verts[base + i].ny, &grid_verts[base + i].nz);
	}

	/* Emit base triangles from the subdivided grid */
	base_tris = (struct wraith_tri *)malloc((size_t)(in_tcount * grid_tris) * sizeof(struct wraith_tri));
	if (!base_tris)
		goto cleanup;

	for (t = 0; t < in_tcount; t++)
	{
		unsigned short si0 = in_tris[t * 3 + 0];
		unsigned short si1 = in_tris[t * 3 + 1];
		unsigned short si2 = in_tris[t * 3 + 2];
		long base = t * grid_pts;
		int j, k, row_off = 0;

		if (si0 == si1 || si1 == si2 || si2 == si0)
			continue;
		for (j = 0; j < div; j++)
		{
			int next_row = row_off + (div - j + 1);

			for (k = 0; k < div - j; k++)
			{
				int sub;

				for (sub = 0; sub < 2; sub++)
				{
					struct wraith_sv const *v0;
					struct wraith_sv const *v1;
					struct wraith_sv const *v2;
					double ax, ay, az;

					if (sub == 0)
					{
						v0 = &grid_verts[base + row_off + k];
						v1 = &grid_verts[base + next_row + k];
						v2 = &grid_verts[base + row_off + k + 1];
					}
					else
					{
						if (j + k >= div - 1)
							continue;
						v0 = &grid_verts[base + row_off + k + 1];
						v1 = &grid_verts[base + next_row + k];
						v2 = &grid_verts[base + next_row + k + 1];
					}
					wr_cross3(v1->px - v0->px, v1->py - v0->py, v1->pz - v0->pz,
						v2->px - v0->px, v2->py - v0->py, v2->pz - v0->pz,
						&ax, &ay, &az);
					if (ax * ax + ay * ay + az * az <= WRAITH_DEGEN_AREA_EPS * WRAITH_DEGEN_AREA_EPS)
						continue;
					base_tris[total_base_tris].v[0] = *v0;
					base_tris[total_base_tris].v[1] = *v1;
					base_tris[total_base_tris].v[2] = *v2;
					base_tris[total_base_tris].region = src_region[t];
					total_base_tris++;
				}
			}
			row_off = next_row;
		}
	}
	if (total_base_tris <= 0)
		goto cleanup;

	/* Stage 2: R4 relief.py broad welded displacement (scale 0.012, 25-step backoff) */
	if (!wr_weld_init(&wt_base, total_base_tris * 3 + 16))
		goto cleanup;
	if (!wr_emap_init(&em_base, total_base_tris * 3 + 16))
		goto cleanup;
	base_vix = (long *)malloc((size_t)(total_base_tris * 3) * sizeof(long));
	b_ax = (double *)malloc((size_t)total_base_tris * sizeof(double));
	b_ay = (double *)malloc((size_t)total_base_tris * sizeof(double));
	b_az = (double *)malloc((size_t)total_base_tris * sizeof(double));
	if (!base_vix || !b_ax || !b_ay || !b_az)
		goto cleanup;

	for (t = 0; t < total_base_tris; t++)
	{
		int c;

		for (c = 0; c < 3; c++)
		{
			long wid = wr_weld_pos_bone(&wt_base,
				base_tris[t].v[c].px, base_tris[t].v[c].py, base_tris[t].v[c].pz,
				base_tris[t].v[c].nodes[0]);

			if (wid < 0)
				goto cleanup;
			base_vix[t * 3 + c] = wid;
		}
		for (c = 0; c < 3; c++)
			wr_emap_add(&em_base, base_vix[t * 3 + c], base_vix[t * 3 + (c + 1) % 3], t, c);
		wr_cross3(
			base_tris[t].v[1].px - base_tris[t].v[0].px,
			base_tris[t].v[1].py - base_tris[t].v[0].py,
			base_tris[t].v[1].pz - base_tris[t].v[0].pz,
			base_tris[t].v[2].px - base_tris[t].v[0].px,
			base_tris[t].v[2].py - base_tris[t].v[0].py,
			base_tris[t].v[2].pz - base_tris[t].v[0].pz,
			&b_ax[t], &b_ay[t], &b_az[t]);
	}

	w_nx = (double *)calloc((size_t)wt_base.count, sizeof(double));
	w_ny = (double *)calloc((size_t)wt_base.count, sizeof(double));
	w_nz = (double *)calloc((size_t)wt_base.count, sizeof(double));
	w_dx = (double *)calloc((size_t)wt_base.count, sizeof(double));
	w_dy = (double *)calloc((size_t)wt_base.count, sizeof(double));
	w_dz = (double *)calloc((size_t)wt_base.count, sizeof(double));
	w_h = (double *)calloc((size_t)wt_base.count, sizeof(double));
	w_cnt = (double *)calloc((size_t)wt_base.count, sizeof(double));
	w_tx = (double *)calloc((size_t)wt_base.count, sizeof(double));
	w_ty = (double *)calloc((size_t)wt_base.count, sizeof(double));
	w_tz = (double *)calloc((size_t)wt_base.count, sizeof(double));
	w_bdy = (unsigned char *)calloc((size_t)wt_base.count, sizeof(unsigned char));
	w_lock = (unsigned char *)calloc((size_t)wt_base.count, sizeof(unsigned char));
	if (!w_nx || !w_ny || !w_nz || !w_dx || !w_dy || !w_dz ||
		!w_h || !w_cnt || !w_tx || !w_ty || !w_tz || !w_bdy || !w_lock)
		goto cleanup;

	for (t = 0; t < total_base_tris; t++)
	{
		int c;

		for (c = 0; c < 3; c++)
		{
			long wid = base_vix[t * 3 + c];
			double h = wr_shape_broad_height(base_tris[t].v[c].tex_x, base_tris[t].v[c].tex_y);

			w_nx[wid] += base_tris[t].v[c].nx;
			w_ny[wid] += base_tris[t].v[c].ny;
			w_nz[wid] += base_tris[t].v[c].nz;
			w_h[wid] += h;
			w_cnt[wid] += 1.0;
			if (base_tris[t].region != WRAITH_SUB_NONE)
				w_lock[wid] = 1;
		}
	}
	for (i = 0; i < em_base.count; i++)
	{
		if (em_base.recs[i].count != 2)
		{
			w_bdy[em_base.recs[i].k0] = 1;
			w_bdy[em_base.recs[i].k1] = 1;
		}
	}
	for (i = 0; i < wt_base.count; i++)
	{
		if (w_bdy[i] || w_lock[i] || w_cnt[i] <= 0.0)
		{
			w_dx[i] = 0.0;
			w_dy[i] = 0.0;
			w_dz[i] = 0.0;
			continue;
		}
		{
			double inv = 1.0 / w_cnt[i];
			double nx = w_nx[i] * inv;
			double ny = w_ny[i] * inv;
			double nz = w_nz[i] * inv;
			double delta = (w_h[i] * inv) * 0.012;

			wr_normalize3(&nx, &ny, &nz);
			delta = wr_clamp(delta, -0.020, 0.020);
			w_dx[i] = nx * delta;
			w_dy[i] = ny * delta;
			w_dz[i] = nz * delta;
		}
	}

	/* 25-iteration area-preserving backoff (relief.py lines 58-62: threshold 0.25, factor 0.5) */
	for (iter = 0; iter < WRAITH_RELIEF_ITERS; iter++)
	{
		int any_bad = 0;

		for (t = 0; t < total_base_tris; t++)
		{
			long i0 = base_vix[t * 3 + 0];
			long i1 = base_vix[t * 3 + 1];
			long i2 = base_vix[t * 3 + 2];
			double p0x = base_tris[t].v[0].px + w_dx[i0];
			double p0y = base_tris[t].v[0].py + w_dy[i0];
			double p0z = base_tris[t].v[0].pz + w_dz[i0];
			double p1x = base_tris[t].v[1].px + w_dx[i1];
			double p1y = base_tris[t].v[1].py + w_dy[i1];
			double p1z = base_tris[t].v[1].pz + w_dz[i1];
			double p2x = base_tris[t].v[2].px + w_dx[i2];
			double p2y = base_tris[t].v[2].py + w_dy[i2];
			double p2z = base_tris[t].v[2].pz + w_dz[i2];
			double fx, fy, fz, a0_sq, adot;

			wr_cross3(p1x - p0x, p1y - p0y, p1z - p0z,
				p2x - p0x, p2y - p0y, p2z - p0z, &fx, &fy, &fz);
			a0_sq = wr_dot3(b_ax[t], b_ay[t], b_az[t], b_ax[t], b_ay[t], b_az[t]);
			adot = wr_dot3(fx, fy, fz, b_ax[t], b_ay[t], b_az[t]);
			if (a0_sq > 1.0e-18 && adot < 0.25 * a0_sq)
			{
				w_dx[i0] *= 0.5; w_dy[i0] *= 0.5; w_dz[i0] *= 0.5;
				w_dx[i1] *= 0.5; w_dy[i1] *= 0.5; w_dz[i1] *= 0.5;
				w_dx[i2] *= 0.5; w_dy[i2] *= 0.5; w_dz[i2] *= 0.5;
				any_bad = 1;
			}
		}
		if (!any_bad)
			break;
	}

	/* Apply Stage 2 broad relief and propagate normal delta smoothly */
	for (t = 0; t < total_base_tris; t++)
	{
		double fx, fy, fz, bx, by, bz, sgn, tx, ty, tz;
		int c;

		for (c = 0; c < 3; c++)
		{
			long wid = base_vix[t * 3 + c];

			base_tris[t].v[c].px += w_dx[wid];
			base_tris[t].v[c].py += w_dy[wid];
			base_tris[t].v[c].pz += w_dz[wid];
		}
		wr_cross3(
			base_tris[t].v[1].px - base_tris[t].v[0].px,
			base_tris[t].v[1].py - base_tris[t].v[0].py,
			base_tris[t].v[1].pz - base_tris[t].v[0].pz,
			base_tris[t].v[2].px - base_tris[t].v[0].px,
			base_tris[t].v[2].py - base_tris[t].v[0].py,
			base_tris[t].v[2].pz - base_tris[t].v[0].pz,
			&fx, &fy, &fz);
		bx = b_ax[t]; by = b_ay[t]; bz = b_az[t];
		wr_normalize3(&fx, &fy, &fz);
		wr_normalize3(&bx, &by, &bz);
		sgn = (wr_dot3(b_ax[t], b_ay[t], b_az[t],
			base_tris[t].v[0].nx, base_tris[t].v[0].ny, base_tris[t].v[0].nz) < 0.0) ? -1.0 : 1.0;
		tx = (fx - bx) * sgn;
		ty = (fy - by) * sgn;
		tz = (fz - bz) * sgn;
		for (c = 0; c < 3; c++)
		{
			long wid = base_vix[t * 3 + c];

			w_tx[wid] += tx;
			w_ty[wid] += ty;
			w_tz[wid] += tz;
		}
	}
	for (t = 0; t < total_base_tris; t++)
	{
		int c;

		for (c = 0; c < 3; c++)
		{
			long wid = base_vix[t * 3 + c];

			if (!w_bdy[wid] && !w_lock[wid] && w_cnt[wid] > 0.0)
			{
				double inv = 0.65 / w_cnt[wid];

				base_tris[t].v[c].nx += w_tx[wid] * inv;
				base_tris[t].v[c].ny += w_ty[wid] * inv;
				base_tris[t].v[c].nz += w_tz[wid] * inv;
				wr_normalize3(&base_tris[t].v[c].nx, &base_tris[t].v[c].ny, &base_tris[t].v[c].nz);
			}
		}
	}

	/* Stage 3: Conformal 3x3 sub-refinement on Arch (99), Collar (110), and Jade (99) */
	final_cap = 0;
	for (t = 0; t < total_base_tris; t++)
		final_cap += (base_tris[t].region != WRAITH_SUB_NONE) ? 9L : 1L;
	final_tris = (struct wraith_tri *)malloc((size_t)final_cap * sizeof(struct wraith_tri));
	if (!final_tris)
		goto cleanup;

	for (t = 0; t < total_base_tris; t++)
	{
		if (base_tris[t].region == WRAITH_SUB_NONE)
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
				long ei = wr_emap_find(&em_base, u, v);
				int interior = 0;

				if (ei >= 0 && em_base.recs[ei].count == 2)
				{
					long other = (em_base.recs[ei].tri_a == t)
						? em_base.recs[ei].tri_b : em_base.recs[ei].tri_a;

					if (other >= 0 && base_tris[other].region == base_tris[t].region)
						interior = 1;
				}
				if (interior)
					split_mask |= (1 << c);
			}
			final_tcount += wr_emit_conformal_3x3(&base_tris[t], split_mask, &final_tris[final_tcount]);
		}
	}

	/* Sculpt Arch, Aft Pivot Collar, and Jade Inset Wells in place */
	if (!wr_sculpt_region(final_tris, final_tcount, WRAITH_SUB_ARCH, winding_sign))
		goto cleanup;
	if (!wr_sculpt_region(final_tris, final_tcount, WRAITH_SUB_COLLAR, winding_sign))
		goto cleanup;
	if (!wr_sculpt_region(final_tris, final_tcount, WRAITH_SUB_JADE, winding_sign))
		goto cleanup;

	/* Pack deduplicated vertices & 16-bit triangle indices with strict NaN/bounds check */
	{
		long vcap = WRAITH_MAX_VERTS;
		long nb = 65536L;

		verts = (struct model_vertex_uncompressed *)malloc((size_t)vcap * sizeof(struct model_vertex_uncompressed));
		tris = (unsigned short *)malloc((size_t)(final_tcount * 3) * sizeof(unsigned short));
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
				if (!wr_is_finite(final_tris[t].v[c].px) ||
					!wr_is_finite(final_tris[t].v[c].py) ||
					!wr_is_finite(final_tris[t].v[c].pz) ||
					!wr_is_finite(final_tris[t].v[c].nx) ||
					!wr_is_finite(final_tris[t].v[c].ny) ||
					!wr_is_finite(final_tris[t].v[c].nz) ||
					!wr_is_finite(final_tris[t].v[c].u) ||
					!wr_is_finite(final_tris[t].v[c].v))
					goto cleanup;
				wr_sv_to_model(&final_tris[t].v[c], &mv[c]);
				idx3[c] = wr_vdedup_insert(&vd, &mv[c]);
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
	wr_safe_free(vd.next);
	wr_safe_free(vd.buckets);
	wr_safe_free(tris);
	wr_safe_free(verts);
	wr_safe_free(final_tris);
	wr_safe_free(w_lock);
	wr_safe_free(w_bdy);
	wr_safe_free(w_tz);
	wr_safe_free(w_ty);
	wr_safe_free(w_tx);
	wr_safe_free(w_cnt);
	wr_safe_free(w_h);
	wr_safe_free(w_dz);
	wr_safe_free(w_dy);
	wr_safe_free(w_dx);
	wr_safe_free(w_nz);
	wr_safe_free(w_ny);
	wr_safe_free(w_nx);
	wr_safe_free(b_az);
	wr_safe_free(b_ay);
	wr_safe_free(b_ax);
	wr_safe_free(base_vix);
	wr_emap_free(&em_base);
	wr_weld_free(&wt_base);
	wr_safe_free(base_tris);
	wr_safe_free(grid_orig);
	wr_safe_free(grid_verts);
	wr_emap_free(&em_src);
	wr_weld_free(&wt_src);
	wr_safe_free(src_fnz);
	wr_safe_free(src_fny);
	wr_safe_free(src_fnx);
	wr_safe_free(src_region);
	wr_safe_free(src_sv);
	return ok;
}
