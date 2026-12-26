/*
SCENERY_GHOST.C

Strict C89 (gnu89) runtime map-load geometry refinement for the Type-32 RAV
Covenant Ghost (faithful port of Astra's Ghost R7 study: ghost/make.py,
r3/shape.py, r6/seat.py, r7/metal.py):
- Base barycentric subdivision (div=3 on LOD4, div=2 on LOD3) with continuous
  curved-edge cubic Hermite smoothing (clamp 0.042, scale 0.8) and hard-edge
  normal beveling (width 0.0023, blend 0.96) plus area-preserving pullback.
- R3 folded-contour chamfering (clamp 0.00193, scale 0.87) and analytic hull
  seam/collar/cheek relief displacement (scale 0.00165) with area backoff.
- R6 cockpit saddle (UV chart 297, 16 stock tris): conformal 3x3 sub-refinement
  with zero T-junctions on the hull boundary, exact 9 traced cubic Bezier seam
  paths, sculpted spine/pan/wing/rail bolsters, 96-step orientation-preserving
  area backoff, and 2-pass smoothed molded normals.
- R7 machined circular side cover hub (UV chart 978, 22 stock tris): conformal
  3x3 sub-refinement with zero T-junctions on the skirt boundary, exact raised
  dome, collar shoulders, 3 retaining clamps with recessed sockets and center
  studs, diagonal divide/slots/cuts, directional lift along 0.19*N + 0.81*+Y,
  96-step area backoff, and skirt-blended molded normals.

Uses vendored musl math (halo_math.h) exclusively for transcendentals; zero
system <math.h> include. Preserves Halo CE front-face winding, raw unscaled
UVs, top-2 bone skinning weights, and 16-bit index limits.
*/

#ifndef SCENERY_GHOST_STANDALONE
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
#ifndef SCENERY_GHOST_HOST_MATH
#include "halo_math.h"
extern double sqrt(double x);
#endif
#endif

#include "scenery_ghost.h"

#include <float.h>
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* ---------- constants */

#define GHOST_MAX_VERTS 60000L
#define GHOST_DEGEN_AREA_EPS 1.0e-12
#define GHOST_WELD_QUANT 100000.0
#define GHOST_SUB_REGION_NONE 0
#define GHOST_SUB_REGION_SEAT 1
#define GHOST_SUB_REGION_HUB  2

struct ghost_sv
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

struct ghost_tri
{
	struct ghost_sv v[3];
	unsigned char region;
};

struct ghost_edge_rec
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

struct ghost_weld_table
{
	long *buckets;
	long bucket_mask;
	long *next;
	long *qx;
	long *qy;
	long *qz;
	long count;
	long cap;
};

struct ghost_pt2
{
	double x;
	double y;
};

/* ---------- pure IEEE math helpers (no system <math.h>) */

static void ghost_safe_free(void *ptr)
{
	if (ptr)
		free(ptr);
}

static int ghost_is_finite(double v)
{
	return (v == v && v >= -DBL_MAX && v <= DBL_MAX);
}

static double ghost_fabs(double x)
{
	return (x < 0.0) ? -x : x;
}

static double ghost_floor(double x)
{
	long i = (long)x;

	if ((double)i > x)
		i--;
	return (double)i;
}

static double ghost_fract(double x)
{
	return x - ghost_floor(x);
}

static double ghost_clamp(double x, double lo, double hi)
{
	if (x < lo)
		return lo;
	if (x > hi)
		return hi;
	return x;
}

static double ghost_min(double a, double b)
{
	return (a < b) ? a : b;
}

static double ghost_max(double a, double b)
{
	return (a > b) ? a : b;
}

static double ghost_sq(double x)
{
	return x * x;
}

static double ghost_step(double a, double b, double x)
{
	double t = ghost_clamp((x - a) / (b - a), 0.0, 1.0);

	return t * t * (3.0 - 2.0 * t);
}

static double ghost_hypot(double a, double b)
{
	return sqrt(a * a + b * b);
}

static void ghost_normalize3(double *x, double *y, double *z)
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

static void ghost_cross3(
	double ax, double ay, double az,
	double bx, double by, double bz,
	double *cx, double *cy, double *cz)
{
	*cx = ay * bz - az * by;
	*cy = az * bx - ax * bz;
	*cz = ax * by - ay * bx;
}

static double ghost_dot3(
	double ax, double ay, double az,
	double bx, double by, double bz)
{
	return ax * bx + ay * by + az * bz;
}

static void ghost_fold_path(char const *src, char *dst, size_t dst_size)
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

/* ---------- 2D distance helpers (exact R6 seat + R7 hub + R3 hull paths) */

static double ghost_seg_dist(double x, double y, double ax, double ay, double bx, double by)
{
	double ux = bx - ax;
	double uy = by - ay;
	double d2 = ux * ux + uy * uy;
	double w = 0.0;
	double dx, dy;

	if (d2 > 1.0e-18)
		w = ghost_clamp(((x - ax) * ux + (y - ay) * uy) / d2, 0.0, 1.0);
	dx = x - ax - w * ux;
	dy = y - ay - w * uy;
	return sqrt(dx * dx + dy * dy);
}

static double ghost_polyline_dist(double x, double y, struct ghost_pt2 const *pts, int count)
{
	double best = 1.0e9;
	int i;

	for (i = 0; i + 1 < count; i++)
	{
		double d = ghost_seg_dist(x, y, pts[i].x, pts[i].y, pts[i + 1].x, pts[i + 1].y);

		if (d < best)
			best = d;
	}
	return best;
}

static double ghost_cubic_dist(
	double x, double y,
	double x0, double y0, double x1, double y1,
	double x2, double y2, double x3, double y3,
	int steps)
{
	double best = 1.0e9;
	double px = x0, py = y0;
	int s;

	for (s = 1; s <= steps; s++)
	{
		double t = (double)s / (double)steps;
		double q = 1.0 - t;
		double b0 = q * q * q;
		double b1 = 3.0 * q * q * t;
		double b2 = 3.0 * q * t * t;
		double b3 = t * t * t;
		double nx = b0 * x0 + b1 * x1 + b2 * x2 + b3 * x3;
		double ny = b0 * y0 + b1 * y1 + b2 * y2 + b3 * y3;
		double d = ghost_seg_dist(x, y, px, py, nx, ny);

		if (d < best)
			best = d;
		px = nx;
		py = ny;
	}
	return best;
}

static double ghost_cubic_chain_dist(double x, double y, struct ghost_pt2 const *ctrl, int num_pts, int steps)
{
	double best = 1.0e9;
	int i;

	for (i = 0; i + 3 < num_pts; i += 3)
	{
		double d = ghost_cubic_dist(
			x, y,
			ctrl[i + 0].x, ctrl[i + 0].y,
			ctrl[i + 1].x, ctrl[i + 1].y,
			ctrl[i + 2].x, ctrl[i + 2].y,
			ctrl[i + 3].x, ctrl[i + 3].y,
			steps);

		if (d < best)
			best = d;
	}
	return best;
}

/* Exact R6 seat.py::paths(x, y) — all 9 traced cubic Bezier saddle seam paths. */
static double ghost_seat_paths(double x, double y)
{
	static const struct ghost_pt2 p_spine[7] = {
		{ 511.0, 375.2 }, { 499.0, 372.0 }, { 494.8, 360.0 }, { 495.6, 350.0 },
		{ 495.6, 350.0 }, { 495.6, 332.0 }, { 495.9, 325.5 }
	};
	static const struct ghost_pt2 p_shoulder[4] = {
		{ 484.4, 355.8 }, { 487.0, 355.8 }, { 493.3, 353.8 }, { 495.6, 352.0 }
	};
	static const struct ghost_pt2 p_ribs[13] = {
		{ 489.7, 354.0 }, { 490.0, 350.0 }, { 490.7, 348.0 }, { 486.2, 345.4 },
		{ 490.0, 345.0 }, { 489.0, 339.0 }, { 489.4, 326.7 },
		{ 485.8, 326.7 }, { 486.9, 323.8 }, { 489.4, 324.0 },
		{ 490.0, 319.0 }, { 489.0, 316.0 }, { 493.0, 313.5 }
	};
	static const struct ghost_pt2 p_lumbar[4] = {
		{ 511.0, 329.3 }, { 505.0, 329.2 }, { 500.0, 326.0 }, { 495.9, 325.5 }
	};
	static const struct ghost_pt2 p_fork[4] = {
		{ 495.9, 325.5 }, { 494.6, 314.6 }, { 488.5, 306.2 }, { 480.1, 298.35 }
	};
	static const struct ghost_pt2 p_pan[4] = {
		{ 487.6, 306.8 }, { 494.0, 296.4 }, { 502.0, 289.3 }, { 511.0, 289.5 }
	};
	static const struct ghost_pt2 p_wing[10] = {
		{ 484.4, 355.8 }, { 476.0, 344.7 }, { 467.0, 329.5 }, { 463.5, 321.8 },
		{ 460.5, 315.0 }, { 458.9, 303.0 }, { 458.9, 298.6 },
		{ 461.0, 298.1 }, { 476.0, 298.5 }, { 480.1, 298.35 }
	};
	static const struct ghost_pt2 p_frame[7] = {
		{ 511.0, 384.2 }, { 506.0, 383.6 }, { 491.0, 381.4 }, { 486.1, 380.5 },
		{ 483.5, 380.0 }, { 484.4, 374.6 }, { 484.4, 355.8 }
	};
	static const struct ghost_pt2 p_front[4] = {
		{ 480.1, 298.35 }, { 485.0, 294.5 }, { 504.6, 277.9 }, { 511.0, 272.1 }
	};
	double d = ghost_cubic_chain_dist(x, y, p_spine, 7, 16);

	d = ghost_min(d, ghost_cubic_chain_dist(x, y, p_shoulder, 4, 12));
	d = ghost_min(d, ghost_cubic_chain_dist(x, y, p_ribs, 13, 14));
	d = ghost_min(d, ghost_cubic_chain_dist(x, y, p_lumbar, 4, 12));
	d = ghost_min(d, ghost_cubic_chain_dist(x, y, p_fork, 4, 14));
	d = ghost_min(d, ghost_cubic_chain_dist(x, y, p_pan, 4, 14));
	d = ghost_min(d, ghost_cubic_chain_dist(x, y, p_wing, 10, 14));
	d = ghost_min(d, ghost_cubic_chain_dist(x, y, p_frame, 7, 14));
	d = ghost_min(d, ghost_cubic_chain_dist(x, y, p_front, 4, 14));
	return d;
}

static double ghost_interp4(double y,
	double y0, double y1, double y2, double y3,
	double v0, double v1, double v2, double v3)
{
	if (y <= y0)
		return v0;
	if (y <= y1)
		return v0 + (v1 - v0) * ((y - y0) / (y1 - y0));
	if (y <= y2)
		return v1 + (v2 - v1) * ((y - y1) / (y2 - y1));
	if (y <= y3)
		return v2 + (v3 - v2) * ((y - y2) / (y3 - y2));
	return v3;
}

/* Exact R6 seat.py::height(x, y) in world units. */
static double ghost_seat_height(double x, double y)
{
	double d = 510.0 - x;
	double ridges = ghost_seat_paths(x, y);
	double back = ghost_step(-1.8, 0.8, 1.0 - ghost_sq((y - 348.0) / 23.0) - ghost_sq(d / 14.5))
		* ghost_step(322.0, 333.0, y);
	double pan = ghost_step(-0.2, 1.0, 1.0 - ghost_sq((y - 308.0) / 18.0) - ghost_sq(d / 25.0));
	double wing = halo_exp(-ghost_sq((d - 36.0) / 10.0) - ghost_sq((y - 324.0) / 18.0));
	double rail = halo_exp(-ghost_sq((d - 18.3) / 3.6))
		* ghost_step(313.0, 320.0, y) * ghost_step(355.0, 350.0, y);
	double x_bound = ghost_interp4(y, 292.0, 323.0, 353.4, 382.0, 451.55, 458.5, 479.3, 479.75);
	double y_floor = (x < 479.8) ? (291.85 + 0.032 * (x - 451.5)) : (264.43 + 0.92 * d);
	double edge = ghost_min(388.4 - y - 0.208 * d, x - x_bound);

	edge = ghost_min(edge, y - y_floor);
	return ghost_step(0.0, 5.0, edge)
		* (0.0035 + 0.014 * back + 0.014 * pan + 0.011 * wing + 0.010 * rail)
		* (0.44 + 0.56 * ghost_step(0.0, 3.4, ridges));
}

/* Exact R7 metal.py::hub(x, y) relief in world units. */
static double ghost_hub_relief(double x, double y, double *out_radius)
{
	static const double clamp_angles[3] = { -2.19, -0.13, 1.99 };
	static const struct ghost_pt2 cut0[3] = { { 37.0, 389.0 }, { 48.8, 404.2 }, { 51.9, 417.3 } };
	static const struct ghost_pt2 cut1[2] = { { 38.4, 398.2 }, { 48.8, 404.2 } };
	static const struct ghost_pt2 cut2[3] = { { 22.0, 427.0 }, { 32.0, 420.0 }, { 45.0, 414.3 } };
	static const struct ghost_pt2 cut3[2] = { { 76.0, 409.0 }, { 85.0, 407.0 } };
	double u = x - 55.6;
	double v = y - 418.9;
	double r = ghost_hypot(u, v);
	double seam = ghost_fabs(v - 0.443 * u) * 0.915;
	double p = 0.914 * u + 0.405 * v;
	double q = 0.914 * v - 0.405 * u;
	double slot = ghost_hypot(ghost_max(0.0, ghost_fabs(p) - 2.95), ghost_fabs(q) - 11.13);
	double cut;
	double tab = 100.0;
	double center = 100.0;
	double inset = 100.0;
	double face, channel, shoulders, clamp_v, socket_v, stud_v, dome, relief;
	int k;

	if (out_radius)
		*out_radius = r;
	cut = ghost_polyline_dist(x, y, cut0, 3);
	cut = ghost_min(cut, ghost_polyline_dist(x, y, cut1, 2));
	cut = ghost_min(cut, ghost_polyline_dist(x, y, cut2, 3));
	cut = ghost_min(cut, ghost_polyline_dist(x, y, cut3, 2));

	for (k = 0; k < 3; k++)
	{
		double ca = halo_cos(clamp_angles[k]);
		double sa = halo_sin(clamp_angles[k]);
		double ci = u * ca + v * sa;
		double cj = v * ca - u * sa;
		double t_d = ghost_max(ghost_fabs(ci - 33.8) - 7.9, ghost_fabs(cj) - 4.3 - 0.19 * (ci - 33.8));
		double c_d = ghost_hypot(ci - 36.0, cj);
		double i_d = ghost_max(ghost_fabs(ci - 33.0) - 4.7, ghost_fabs(cj) - 1.83 - 0.17 * (ci - 33.0));

		if (t_d < tab)
			tab = t_d;
		if (c_d < center)
			center = c_d;
		if (i_d < inset)
			inset = i_d;
	}

	face = ghost_step(27.8, 26.8, r);
	channel = halo_exp(-ghost_sq((r - 28.6) / 1.43));
	channel = ghost_max(channel, halo_exp(-ghost_sq((r - 43.7) / 0.68)));
	channel = ghost_max(channel, face * ghost_step(0.98, 0.34, seam));
	channel = ghost_max(channel, face * ghost_step(1.35, 0.75, slot));
	channel = ghost_max(channel, ghost_step(0.57, 0.15, cut));
	shoulders = ghost_step(29.0, 31.5, r) * ghost_step(44.0, 39.0, r);
	clamp_v = ghost_step(0.7, -0.4, tab);
	socket_v = ghost_step(0.4, -0.39, inset);
	stud_v = ghost_step(1.9, 1.05, center);
	dome = ghost_max(0.0, 1.0 - ghost_sq(r / 28.2));
	relief = 0.016 * dome + 0.008 * shoulders + 0.0065 * clamp_v - 0.002 * socket_v + 0.002 * stud_v;
	relief += 0.0023 * face * (1.0 - channel);
	return relief;
}

/* Analytic R3 hull groove / titanium cheek / display-slot relief height (pre-scale 0.00165). */
static double ghost_hull_r3_height(double x, double y)
{
	static const double straight_seams[5][4] = {
		{ 214.0, 171.0, 219.0, 321.0 },
		{ 280.0,   0.0, 280.0, 105.0 },
		{  21.0, 129.0, 214.0,  98.0 },
		{ 127.0, 297.0, 180.0, 296.0 },
		{ 192.0, 278.0, 217.0, 278.0 }
	};
	static const struct ghost_pt2 bolts[8] = {
		{ 209.0, 223.5 }, { 221.0, 254.0 }, { 285.0, 51.0 }, { 285.0, 16.0 },
		{ 199.0,  96.0 }, { 125.0, 110.0 }, { 412.0, 128.0 }, { 326.0, 80.0 }
	};
	double d_seam = 1.0e9;
	double d_bolt = 1.0e9;
	double slot, lens, groove, bolt_m, glow_m, h;
	int i;

	for (i = 0; i < 5; i++)
	{
		double d = ghost_seg_dist(x, y,
			straight_seams[i][0], straight_seams[i][1],
			straight_seams[i][2], straight_seams[i][3]);

		if (d < d_seam)
			d_seam = d;
	}
	d_seam = ghost_min(d_seam, ghost_cubic_dist(x, y, 191.0, 278.0, 190.0, 248.0, 200.0, 239.0, 219.0, 242.0, 10));
	d_seam = ghost_min(d_seam, ghost_cubic_dist(x, y, 219.0, 242.0, 271.0, 252.0, 284.0, 226.0, 296.5, 174.0, 10));
	d_seam = ghost_min(d_seam, ghost_cubic_dist(x, y, 39.0, 128.0, 15.0, 161.0, 40.0, 205.0, 49.0, 247.0, 10));
	d_seam = ghost_min(d_seam, ghost_cubic_dist(x, y, 258.0, 362.0, 264.0, 394.0, 197.0, 402.0, 215.0, 480.0, 10));

	for (i = 0; i < 8; i++)
	{
		double db = ghost_hypot(x - bolts[i].x, y - bolts[i].y) - 1.98;

		if (db < d_bolt)
			d_bolt = db;
	}

	slot = ghost_hypot(ghost_max(ghost_fabs(x - 275.0) - 42.0, 0.0), y - 125.0);
	lens = ghost_min(
		ghost_hypot(ghost_max(ghost_fabs(x - 244.0) - 2.5, 0.0), y - 124.55),
		ghost_hypot(ghost_max(ghost_fabs(x - 310.6) - 2.5, 0.0), y - 124.55));

	groove = ghost_step(1.35, 0.35, d_seam);
	groove = ghost_max(groove, ghost_step(5.0, 5.5, slot) * ghost_step(6.26, 5.76, slot));
	groove = ghost_max(groove, halo_exp(-ghost_sq((d_bolt - 0.63) / 0.49)));
	bolt_m = ghost_step(0.65, -0.15, d_bolt);
	glow_m = ghost_step(2.15, 1.35, lens);

	h = -1.84 * groove - 0.61 * bolt_m + 0.35 * glow_m;
	return h;
}

/* ---------- skinning & barycentric interpolation */

static void ghost_blend_skinning(
	struct ghost_sv const *va,
	struct ghost_sv const *vb,
	struct ghost_sv const *vc,
	double wa, double wb, double wc,
	short out_nodes[2],
	real out_weights[2])
{
	short cand_n[6];
	double cand_w[6];
	short uniq_n[6];
	double uniq_w[6];
	int uniq_count = 0;
	int i, j;
	int best0 = -1, best1 = -1;

	cand_n[0] = va->nodes[0]; cand_w[0] = wa * (double)va->node_weights[0];
	cand_n[1] = va->nodes[1]; cand_w[1] = wa * (double)va->node_weights[1];
	cand_n[2] = vb->nodes[0]; cand_w[2] = wb * (double)vb->node_weights[0];
	cand_n[3] = vb->nodes[1]; cand_w[3] = wb * (double)vb->node_weights[1];
	cand_n[4] = vc->nodes[0]; cand_w[4] = wc * (double)vc->node_weights[0];
	cand_n[5] = vc->nodes[1]; cand_w[5] = wc * (double)vc->node_weights[1];

	for (i = 0; i < 6; i++)
	{
		int merged = 0;

		if (cand_w[i] <= 1.0e-7)
			continue;
		for (j = 0; j < uniq_count; j++)
		{
			if (uniq_n[j] == cand_n[i])
			{
				uniq_w[j] += cand_w[i];
				merged = 1;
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
		out_nodes[0] = va->nodes[0];
		out_nodes[1] = va->nodes[0];
		out_weights[0] = 1.0f;
		out_weights[1] = 0.0f;
		return;
	}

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

	if (best1 < 0 || uniq_w[best1] <= 1.0e-6)
	{
		out_nodes[0] = uniq_n[best0];
		out_nodes[1] = uniq_n[best0];
		out_weights[0] = 1.0f;
		out_weights[1] = 0.0f;
	}
	else
	{
		double sum = uniq_w[best0] + uniq_w[best1];
		double w0 = (sum > 1.0e-9) ? (uniq_w[best0] / sum) : 1.0;

		out_nodes[0] = uniq_n[best0];
		out_nodes[1] = uniq_n[best1];
		out_weights[0] = (real)w0;
		out_weights[1] = (real)(1.0 - w0);
	}
}

static struct ghost_sv ghost_sv_from_model(
	struct model_vertex_uncompressed const *v,
	double su, double sv)
{
	struct ghost_sv out;

	out.px = (double)v->position.x;
	out.py = (double)v->position.y;
	out.pz = (double)v->position.z;
	out.nx = (double)v->normal.i;
	out.ny = (double)v->normal.j;
	out.nz = (double)v->normal.k;
	ghost_normalize3(&out.nx, &out.ny, &out.nz);
	out.tx = (double)v->tangent.i;
	out.ty = (double)v->tangent.j;
	out.tz = (double)v->tangent.k;
	out.bx = (double)v->binormal.i;
	out.by = (double)v->binormal.j;
	out.bz = (double)v->binormal.k;
	out.u = (double)v->texcoord.x;
	out.v = (double)v->texcoord.y;
	out.tex_x = ghost_fract(out.u * su) * 512.0;
	out.tex_y = ghost_fract(out.v * sv) * 512.0;
	out.nodes[0] = v->nodes[0];
	out.nodes[1] = v->nodes[1];
	out.node_weights[0] = v->node_weights[0];
	out.node_weights[1] = v->node_weights[1];
	return out;
}

static struct ghost_sv ghost_sv_bary(
	struct ghost_sv const *a,
	struct ghost_sv const *b,
	struct ghost_sv const *c,
	double wa, double wb, double wc)
{
	struct ghost_sv out;

	out.px = wa * a->px + wb * b->px + wc * c->px;
	out.py = wa * a->py + wb * b->py + wc * c->py;
	out.pz = wa * a->pz + wb * b->pz + wc * c->pz;
	out.nx = wa * a->nx + wb * b->nx + wc * c->nx;
	out.ny = wa * a->ny + wb * b->ny + wc * c->ny;
	out.nz = wa * a->nz + wb * b->nz + wc * c->nz;
	ghost_normalize3(&out.nx, &out.ny, &out.nz);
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
	ghost_blend_skinning(a, b, c, wa, wb, wc, out.nodes, out.node_weights);
	return out;
}

static void ghost_sv_to_model(struct ghost_sv const *sv, struct model_vertex_uncompressed *dst)
{
	double nx = sv->nx, ny = sv->ny, nz = sv->nz;
	double tx = sv->tx, ty = sv->ty, tz = sv->tz;
	double bx = sv->bx, by = sv->by, bz = sv->bz;
	double d;

	ghost_normalize3(&nx, &ny, &nz);
	d = ghost_dot3(tx, ty, tz, nx, ny, nz);
	tx -= d * nx;
	ty -= d * ny;
	tz -= d * nz;
	if (tx * tx + ty * ty + tz * tz < 1.0e-12)
	{
		if (ghost_fabs(nz) < 0.9)
			ghost_cross3(0.0, 0.0, 1.0, nx, ny, nz, &tx, &ty, &tz);
		else
			ghost_cross3(0.0, 1.0, 0.0, nx, ny, nz, &tx, &ty, &tz);
	}
	ghost_normalize3(&tx, &ty, &tz);
	d = ghost_dot3(bx, by, bz, nx, ny, nz);
	bx -= d * nx;
	by -= d * ny;
	bz -= d * nz;
	if (bx * bx + by * by + bz * bz < 1.0e-12)
		ghost_cross3(nx, ny, nz, tx, ty, tz, &bx, &by, &bz);
	ghost_normalize3(&bx, &by, &bz);

	dst->position.x = (real)sv->px;
	dst->position.y = (real)sv->py;
	dst->position.z = (real)sv->pz;
	dst->normal.i = (real)nx;
	dst->normal.j = (real)ny;
	dst->normal.k = (real)nz;
	dst->tangent.i = (real)tx;
	dst->tangent.j = (real)ty;
	dst->tangent.k = (real)tz;
	dst->binormal.i = (real)bx;
	dst->binormal.j = (real)by;
	dst->binormal.k = (real)bz;
	dst->texcoord.x = (real)sv->u;
	dst->texcoord.y = (real)sv->v;
	dst->nodes[0] = sv->nodes[0];
	dst->nodes[1] = sv->nodes[1];
	dst->node_weights[0] = sv->node_weights[0];
	dst->node_weights[1] = sv->node_weights[1];
}

/* ---------- spatial position welding hash table */

static unsigned long ghost_hash3l(long x, long y, long z)
{
	unsigned long h = (unsigned long)x * 73856093UL;

	h ^= (unsigned long)y * 19349663UL;
	h ^= (unsigned long)z * 83492791UL;
	h ^= (h >> 16);
	return h;
}

static int ghost_weld_init(struct ghost_weld_table *wt, long cap)
{
	long nb = 1024;
	long i;

	memset(wt, 0, sizeof(*wt));
	while (nb < cap * 2 && nb < (1L << 20))
		nb <<= 1;
	wt->buckets = (long *)malloc((size_t)nb * sizeof(long));
	wt->next = (long *)malloc((size_t)cap * sizeof(long));
	wt->qx = (long *)malloc((size_t)cap * sizeof(long));
	wt->qy = (long *)malloc((size_t)cap * sizeof(long));
	wt->qz = (long *)malloc((size_t)cap * sizeof(long));
	if (!wt->buckets || !wt->next || !wt->qx || !wt->qy || !wt->qz)
		return 0;
	for (i = 0; i < nb; i++)
		wt->buckets[i] = -1L;
	wt->bucket_mask = nb - 1L;
	wt->cap = cap;
	wt->count = 0;
	return 1;
}

static void ghost_weld_free(struct ghost_weld_table *wt)
{
	ghost_safe_free(wt->buckets);
	ghost_safe_free(wt->next);
	ghost_safe_free(wt->qx);
	ghost_safe_free(wt->qy);
	ghost_safe_free(wt->qz);
	memset(wt, 0, sizeof(*wt));
}

static long ghost_weld_pos(struct ghost_weld_table *wt, double px, double py, double pz)
{
	long qx = (long)ghost_floor(px * GHOST_WELD_QUANT + 0.5);
	long qy = (long)ghost_floor(py * GHOST_WELD_QUANT + 0.5);
	long qz = (long)ghost_floor(pz * GHOST_WELD_QUANT + 0.5);
	long b = (long)(ghost_hash3l(qx, qy, qz) & (unsigned long)wt->bucket_mask);
	long cur = wt->buckets[b];

	while (cur >= 0)
	{
		if (wt->qx[cur] == qx && wt->qy[cur] == qy && wt->qz[cur] == qz)
			return cur;
		cur = wt->next[cur];
	}
	if (wt->count >= wt->cap)
		return -1L;
	cur = wt->count++;
	wt->qx[cur] = qx;
	wt->qy[cur] = qy;
	wt->qz[cur] = qz;
	wt->next[cur] = wt->buckets[b];
	wt->buckets[b] = cur;
	return cur;
}

/* ---------- undirected edge map (for manifold adjacency & boundary detection) */

struct ghost_edge_map
{
	long *buckets;
	long bucket_mask;
	long *next;
	struct ghost_edge_rec *recs;
	long count;
	long cap;
};

static unsigned long ghost_hash2l(long a, long b)
{
	unsigned long h = (unsigned long)a * 2654435761UL ^ ((unsigned long)b * 40503UL);

	h ^= (h >> 16);
	return h;
}

static int ghost_emap_init(struct ghost_edge_map *em, long cap)
{
	long nb = 1024;
	long i;

	memset(em, 0, sizeof(*em));
	while (nb < cap * 2 && nb < (1L << 20))
		nb <<= 1;
	em->buckets = (long *)malloc((size_t)nb * sizeof(long));
	em->next = (long *)malloc((size_t)cap * sizeof(long));
	em->recs = (struct ghost_edge_rec *)malloc((size_t)cap * sizeof(struct ghost_edge_rec));
	if (!em->buckets || !em->next || !em->recs)
		return 0;
	for (i = 0; i < nb; i++)
		em->buckets[i] = -1L;
	em->bucket_mask = nb - 1L;
	em->cap = cap;
	em->count = 0;
	return 1;
}

static void ghost_emap_free(struct ghost_edge_map *em)
{
	ghost_safe_free(em->buckets);
	ghost_safe_free(em->next);
	ghost_safe_free(em->recs);
	memset(em, 0, sizeof(*em));
}

static long ghost_emap_add(struct ghost_edge_map *em, long u, long v, long tri_idx, int edge_idx)
{
	long k0 = (u < v) ? u : v;
	long k1 = (u < v) ? v : u;
	int dir = (u < v) ? 0 : 1;
	long b = (long)(ghost_hash2l(k0, k1) & (unsigned long)em->bucket_mask);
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

static long ghost_emap_find(struct ghost_edge_map const *em, long u, long v)
{
	long k0 = (u < v) ? u : v;
	long k1 = (u < v) ? v : u;
	long b = (long)(ghost_hash2l(k0, k1) & (unsigned long)em->bucket_mask);
	long cur = em->buckets[b];

	while (cur >= 0)
	{
		if (em->recs[cur].k0 == k0 && em->recs[cur].k1 == k1)
			return cur;
		cur = em->next[cur];
	}
	return -1L;
}

/* ---------- conformal 3x3 refinement (zero T-junctions across boundary edges) */

static long ghost_emit_conformal_3x3(
	struct ghost_tri const *src,
	int split_mask,
	struct ghost_tri *dst)
{
	/* split_mask bits: bit 0 = edge (0->1), bit 1 = edge (1->2), bit 2 = edge (2->0).
	 * All 3 edges interior (mask == 7): standard 9-triangle 3x3 barycentric grid.
	 * Otherwise: center-point fan connecting M = (v0+v1+v2)/3 to the exact perimeter
	 * ring (3 segments on interior edges, 1 unsplit segment on boundary edges). */
	if (split_mask == 7)
	{
		struct ghost_sv g[10];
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

				g[gi++] = ghost_sv_bary(&src->v[0], &src->v[1], &src->v[2], wa, wb, wc);
			}
		}
		for (fi = 0; fi < 9; fi++)
		{
			dst[fi].v[0] = g[faces[fi][0]];
			dst[fi].v[1] = g[faces[fi][1]];
			dst[fi].v[2] = g[faces[fi][2]];
			dst[fi].region = src->region;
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
		struct ghost_sv ring[9];
		struct ghost_sv mid = ghost_sv_bary(
			&src->v[0], &src->v[1], &src->v[2],
			1.0 / 3.0, 1.0 / 3.0, 1.0 / 3.0);
		int rn = 0, i;

		ring[rn++] = src->v[0];
		if (split_mask & 1)
		{
			ring[rn++] = ghost_sv_bary(&src->v[0], &src->v[1], &src->v[2], 2.0 / 3.0, 1.0 / 3.0, 0.0);
			ring[rn++] = ghost_sv_bary(&src->v[0], &src->v[1], &src->v[2], 1.0 / 3.0, 2.0 / 3.0, 0.0);
		}
		ring[rn++] = src->v[1];
		if (split_mask & 2)
		{
			ring[rn++] = ghost_sv_bary(&src->v[0], &src->v[1], &src->v[2], 0.0, 2.0 / 3.0, 1.0 / 3.0);
			ring[rn++] = ghost_sv_bary(&src->v[0], &src->v[1], &src->v[2], 0.0, 1.0 / 3.0, 2.0 / 3.0);
		}
		ring[rn++] = src->v[2];
		if (split_mask & 4)
		{
			ring[rn++] = ghost_sv_bary(&src->v[0], &src->v[1], &src->v[2], 1.0 / 3.0, 0.0, 2.0 / 3.0);
			ring[rn++] = ghost_sv_bary(&src->v[0], &src->v[1], &src->v[2], 2.0 / 3.0, 0.0, 1.0 / 3.0);
		}
		for (i = 0; i < rn; i++)
		{
			dst[i].v[0] = mid;
			dst[i].v[1] = ring[i];
			dst[i].v[2] = ring[(i + 1) % rn];
			dst[i].region = src->region;
		}
		return (long)rn;
	}
}

/* ---------- sculpted relief pass for R6 Saddle (region==1) or R7 Side Cover Hub (region==2) */

static int ghost_sculpt_region(
	struct ghost_tri *tris,
	long tri_count,
	unsigned char target_region,
	double winding_sign)
{
	struct ghost_weld_table wt;
	struct ghost_edge_map em;
	long *tri_idx = NULL;
	long *v_ix = NULL;
	double *w_nx = NULL, *w_ny = NULL, *w_nz = NULL;
	double *w_h = NULL, *w_rad = NULL, *w_cnt = NULL;
	unsigned char *w_fixed = NULL;
	double *orig_ax = NULL, *orig_ay = NULL, *orig_az = NULL;
	double *orig_px = NULL, *orig_py = NULL, *orig_pz = NULL;
	double *n_ax = NULL, *n_ay = NULL, *n_az = NULL;
	double *n_bx = NULL, *n_by = NULL, *n_bz = NULL;
	long reg_count = 0;
	long i, k, iter, pass;
	int ok = 0;

	memset(&wt, 0, sizeof(wt));
	memset(&em, 0, sizeof(em));

	for (i = 0; i < tri_count; i++)
	{
		if (tris[i].region == target_region)
			reg_count++;
	}
	if (reg_count <= 0)
		return 1;

	tri_idx = (long *)malloc((size_t)reg_count * sizeof(long));
	v_ix = (long *)malloc((size_t)(reg_count * 3) * sizeof(long));
	orig_ax = (double *)malloc((size_t)reg_count * sizeof(double));
	orig_ay = (double *)malloc((size_t)reg_count * sizeof(double));
	orig_az = (double *)malloc((size_t)reg_count * sizeof(double));
	orig_px = (double *)malloc((size_t)(reg_count * 3) * sizeof(double));
	orig_py = (double *)malloc((size_t)(reg_count * 3) * sizeof(double));
	orig_pz = (double *)malloc((size_t)(reg_count * 3) * sizeof(double));
	if (!tri_idx || !v_ix || !orig_ax || !orig_ay || !orig_az || !orig_px || !orig_py || !orig_pz)
		goto cleanup;
	if (!ghost_weld_init(&wt, reg_count * 3 + 16))
		goto cleanup;
	if (!ghost_emap_init(&em, reg_count * 3 + 16))
		goto cleanup;

	k = 0;
	for (i = 0; i < tri_count; i++)
	{
		if (tris[i].region == target_region)
		{
			int c;

			tri_idx[k] = i;
			for (c = 0; c < 3; c++)
			{
				long wid = ghost_weld_pos(&wt, tris[i].v[c].px, tris[i].v[c].py, tris[i].v[c].pz);

				if (wid < 0)
					goto cleanup;
				v_ix[k * 3 + c] = wid;
				orig_px[k * 3 + c] = tris[i].v[c].px;
				orig_py[k * 3 + c] = tris[i].v[c].py;
				orig_pz[k * 3 + c] = tris[i].v[c].pz;
			}
			for (c = 0; c < 3; c++)
				ghost_emap_add(&em, v_ix[k * 3 + c], v_ix[k * 3 + (c + 1) % 3], k, c);
			ghost_cross3(
				orig_px[k * 3 + 1] - orig_px[k * 3 + 0],
				orig_py[k * 3 + 1] - orig_py[k * 3 + 0],
				orig_pz[k * 3 + 1] - orig_pz[k * 3 + 0],
				orig_px[k * 3 + 2] - orig_px[k * 3 + 0],
				orig_py[k * 3 + 2] - orig_py[k * 3 + 0],
				orig_pz[k * 3 + 2] - orig_pz[k * 3 + 0],
				&orig_ax[k], &orig_ay[k], &orig_az[k]);
			k++;
		}
	}

	w_nx = (double *)calloc((size_t)wt.count, sizeof(double));
	w_ny = (double *)calloc((size_t)wt.count, sizeof(double));
	w_nz = (double *)calloc((size_t)wt.count, sizeof(double));
	w_h = (double *)calloc((size_t)wt.count, sizeof(double));
	w_rad = (double *)calloc((size_t)wt.count, sizeof(double));
	w_cnt = (double *)calloc((size_t)wt.count, sizeof(double));
	w_fixed = (unsigned char *)calloc((size_t)wt.count, sizeof(unsigned char));
	n_ax = (double *)calloc((size_t)wt.count, sizeof(double));
	n_ay = (double *)calloc((size_t)wt.count, sizeof(double));
	n_az = (double *)calloc((size_t)wt.count, sizeof(double));
	n_bx = (double *)calloc((size_t)wt.count, sizeof(double));
	n_by = (double *)calloc((size_t)wt.count, sizeof(double));
	n_bz = (double *)calloc((size_t)wt.count, sizeof(double));
	if (!w_nx || !w_ny || !w_nz || !w_h || !w_rad || !w_cnt || !w_fixed ||
		!n_ax || !n_ay || !n_az || !n_bx || !n_by || !n_bz)
		goto cleanup;

	/* Boundary vertices of the island remain locked to zero lift. */
	for (i = 0; i < em.count; i++)
	{
		if (em.recs[i].count == 1)
		{
			w_fixed[em.recs[i].k0] = 1;
			w_fixed[em.recs[i].k1] = 1;
		}
	}

	/* Accumulate welded vertex normals, target lift height, and hub radius. */
	for (k = 0; k < reg_count; k++)
	{
		struct ghost_tri *t = &tris[tri_idx[k]];
		int c;

		for (c = 0; c < 3; c++)
		{
			long wid = v_ix[k * 3 + c];
			double hv, rv = 0.0;

			if (target_region == GHOST_SUB_REGION_SEAT)
				hv = ghost_seat_height(t->v[c].tex_x, t->v[c].tex_y);
			else
				hv = ghost_hub_relief(t->v[c].tex_x, t->v[c].tex_y, &rv);
			w_nx[wid] += t->v[c].nx;
			w_ny[wid] += t->v[c].ny;
			w_nz[wid] += t->v[c].nz;
			w_h[wid] += hv;
			w_rad[wid] += rv;
			w_cnt[wid] += 1.0;
		}
	}

	for (i = 0; i < wt.count; i++)
	{
		double inv = (w_cnt[i] > 0.0) ? (1.0 / w_cnt[i]) : 1.0;

		w_nx[i] *= inv;
		w_ny[i] *= inv;
		w_nz[i] *= inv;
		ghost_normalize3(&w_nx[i], &w_ny[i], &w_nz[i]);
		w_h[i] *= inv;
		w_rad[i] *= inv;
		if (target_region == GHOST_SUB_REGION_HUB)
		{
			/* Exact R7 metal.py: dome lifts along 0.19*N + 0.81*+Y, feathered to skirt. */
			w_nx[i] = 0.19 * w_nx[i];
			w_ny[i] = 0.19 * w_ny[i] + 0.81;
			w_nz[i] = 0.19 * w_nz[i];
			ghost_normalize3(&w_nx[i], &w_ny[i], &w_nz[i]);
			w_h[i] *= ghost_step(48.0, 39.0, w_rad[i]);
		}
		if (w_fixed[i])
			w_h[i] = 0.0;
	}

	/* Exact 96-step orientation-preserving area backoff (threshold 0.37, factor 0.75). */
	for (iter = 0; iter < 96; iter++)
	{
		int any_bad = 0;

		for (k = 0; k < reg_count; k++)
		{
			long i0 = v_ix[k * 3 + 0];
			long i1 = v_ix[k * 3 + 1];
			long i2 = v_ix[k * 3 + 2];
			double p0x = orig_px[k * 3 + 0] + w_nx[i0] * w_h[i0];
			double p0y = orig_py[k * 3 + 0] + w_ny[i0] * w_h[i0];
			double p0z = orig_pz[k * 3 + 0] + w_nz[i0] * w_h[i0];
			double p1x = orig_px[k * 3 + 1] + w_nx[i1] * w_h[i1];
			double p1y = orig_py[k * 3 + 1] + w_ny[i1] * w_h[i1];
			double p1z = orig_pz[k * 3 + 1] + w_nz[i1] * w_h[i1];
			double p2x = orig_px[k * 3 + 2] + w_nx[i2] * w_h[i2];
			double p2y = orig_py[k * 3 + 2] + w_ny[i2] * w_h[i2];
			double p2z = orig_pz[k * 3 + 2] + w_nz[i2] * w_h[i2];
			double fx, fy, fz, a0_sq, adot;

			ghost_cross3(p1x - p0x, p1y - p0y, p1z - p0z,
				p2x - p0x, p2y - p0y, p2z - p0z, &fx, &fy, &fz);
			a0_sq = ghost_dot3(orig_ax[k], orig_ay[k], orig_az[k],
				orig_ax[k], orig_ay[k], orig_az[k]);
			adot = ghost_dot3(fx, fy, fz, orig_ax[k], orig_ay[k], orig_az[k]);
			if (a0_sq > 1.0e-18 && adot < 0.37 * a0_sq)
			{
				w_h[i0] *= 0.75;
				w_h[i1] *= 0.75;
				w_h[i2] *= 0.75;
				any_bad = 1;
			}
		}
		if (!any_bad)
			break;
	}

	/* Commit displaced positions and accumulate oriented face normals per welded vertex. */
	for (k = 0; k < reg_count; k++)
	{
		struct ghost_tri *t = &tris[tri_idx[k]];
		double fx, fy, fz;
		int c;

		for (c = 0; c < 3; c++)
		{
			long wid = v_ix[k * 3 + c];

			t->v[c].px = orig_px[k * 3 + c] + w_nx[wid] * w_h[wid];
			t->v[c].py = orig_py[k * 3 + c] + w_ny[wid] * w_h[wid];
			t->v[c].pz = orig_pz[k * 3 + c] + w_nz[wid] * w_h[wid];
		}
		ghost_cross3(
			t->v[1].px - t->v[0].px, t->v[1].py - t->v[0].py, t->v[1].pz - t->v[0].pz,
			t->v[2].px - t->v[0].px, t->v[2].py - t->v[0].py, t->v[2].pz - t->v[0].pz,
			&fx, &fy, &fz);
		if (ghost_dot3(fx, fy, fz, t->v[0].nx, t->v[0].ny, t->v[0].nz) * winding_sign < 0.0)
		{
			fx = -fx;
			fy = -fy;
			fz = -fz;
		}
		else if (winding_sign < 0.0)
		{
			fx = -fx;
			fy = -fy;
			fz = -fz;
		}
		if (ghost_dot3(fx, fy, fz, t->v[0].nx, t->v[0].ny, t->v[0].nz) < 0.0)
		{
			fx = -fx;
			fy = -fy;
			fz = -fz;
		}
		ghost_normalize3(&fx, &fy, &fz);
		for (c = 0; c < 3; c++)
		{
			long wid = v_ix[k * 3 + c];

			n_ax[wid] += fx;
			n_ay[wid] += fy;
			n_az[wid] += fz;
		}
	}
	for (i = 0; i < wt.count; i++)
		ghost_normalize3(&n_ax[i], &n_ay[i], &n_az[i]);

	/* 2 passes of neighbor normal smoothing (0.4*normal + 0.6*neighbor_avg). */
	for (pass = 0; pass < 2; pass++)
	{
		memset(n_bx, 0, (size_t)wt.count * sizeof(double));
		memset(n_by, 0, (size_t)wt.count * sizeof(double));
		memset(n_bz, 0, (size_t)wt.count * sizeof(double));
		for (k = 0; k < reg_count; k++)
		{
			long i0 = v_ix[k * 3 + 0];
			long i1 = v_ix[k * 3 + 1];
			long i2 = v_ix[k * 3 + 2];
			double mx = (n_ax[i0] + n_ax[i1] + n_ax[i2]) / 3.0;
			double my = (n_ay[i0] + n_ay[i1] + n_ay[i2]) / 3.0;
			double mz = (n_az[i0] + n_az[i1] + n_az[i2]) / 3.0;

			n_bx[i0] += mx; n_by[i0] += my; n_bz[i0] += mz;
			n_bx[i1] += mx; n_by[i1] += my; n_bz[i1] += mz;
			n_bx[i2] += mx; n_by[i2] += my; n_bz[i2] += mz;
		}
		for (i = 0; i < wt.count; i++)
		{
			double inv = (w_cnt[i] > 0.0) ? (1.0 / w_cnt[i]) : 1.0;

			n_ax[i] = 0.4 * n_ax[i] + 0.6 * (n_bx[i] * inv);
			n_ay[i] = 0.4 * n_ay[i] + 0.6 * (n_by[i] * inv);
			n_az[i] = 0.4 * n_az[i] + 0.6 * (n_bz[i] * inv);
			ghost_normalize3(&n_ax[i], &n_ay[i], &n_az[i]);
		}
	}

	/* Blend molded normals back onto triangle vertices (matching R6 seat & R7 hub). */
	for (k = 0; k < reg_count; k++)
	{
		struct ghost_tri *t = &tris[tri_idx[k]];
		int c;

		for (c = 0; c < 3; c++)
		{
			long wid = v_ix[k * 3 + c];

			if (target_region == GHOST_SUB_REGION_SEAT)
			{
				double mx = 0.74 * n_ax[wid] + 0.26 * w_nx[wid];
				double my = 0.74 * n_ay[wid] + 0.26 * w_ny[wid];
				double mz = 0.74 * n_az[wid] + 0.26 * w_nz[wid];

				ghost_normalize3(&mx, &my, &mz);
				t->v[c].nx = mx;
				t->v[c].ny = my;
				t->v[c].nz = mz;
			}
			else
			{
				double blend = ghost_step(45.0, 36.0, w_rad[wid]);
				double mx = 0.86 * n_ax[wid] + 0.14 * w_nx[wid];
				double my = 0.86 * n_ay[wid] + 0.14 * w_ny[wid];
				double mz = 0.86 * n_az[wid] + 0.14 * w_nz[wid];

				ghost_normalize3(&mx, &my, &mz);
				t->v[c].nx = mx * blend + t->v[c].nx * (1.0 - blend);
				t->v[c].ny = my * blend + t->v[c].ny * (1.0 - blend);
				t->v[c].nz = mz * blend + t->v[c].nz * (1.0 - blend);
				ghost_normalize3(&t->v[c].nx, &t->v[c].ny, &t->v[c].nz);
			}
		}
	}
	ok = 1;

cleanup:
	ghost_safe_free(n_bz);
	ghost_safe_free(n_by);
	ghost_safe_free(n_bx);
	ghost_safe_free(n_az);
	ghost_safe_free(n_ay);
	ghost_safe_free(n_ax);
	ghost_safe_free(w_fixed);
	ghost_safe_free(w_cnt);
	ghost_safe_free(w_rad);
	ghost_safe_free(w_h);
	ghost_safe_free(w_nz);
	ghost_safe_free(w_ny);
	ghost_safe_free(w_nx);
	ghost_safe_free(orig_pz);
	ghost_safe_free(orig_py);
	ghost_safe_free(orig_px);
	ghost_safe_free(orig_az);
	ghost_safe_free(orig_ay);
	ghost_safe_free(orig_ax);
	ghost_safe_free(v_ix);
	ghost_safe_free(tri_idx);
	ghost_emap_free(&em);
	ghost_weld_free(&wt);
	return ok;
}

/* ---------- vertex deduplication for final Halo index buffer */

struct ghost_vdedup
{
	long *buckets;
	long bucket_mask;
	long *next;
	struct model_vertex_uncompressed *verts;
	long count;
	long cap;
};

static unsigned long ghost_hash_vert(struct model_vertex_uncompressed const *v)
{
	long px = (long)ghost_floor((double)v->position.x * 100000.0 + 0.5);
	long py = (long)ghost_floor((double)v->position.y * 100000.0 + 0.5);
	long pz = (long)ghost_floor((double)v->position.z * 100000.0 + 0.5);
	long nx = (long)ghost_floor((double)v->normal.i * 1000.0 + 0.5);
	long ny = (long)ghost_floor((double)v->normal.j * 1000.0 + 0.5);
	long nz = (long)ghost_floor((double)v->normal.k * 1000.0 + 0.5);
	long tu = (long)ghost_floor((double)v->texcoord.x * 10000.0 + 0.5);
	long tv = (long)ghost_floor((double)v->texcoord.y * 10000.0 + 0.5);
	unsigned long h = ghost_hash3l(px, py, pz);

	h ^= ghost_hash3l(nx, ny, nz) * 31UL;
	h ^= ghost_hash2l(tu, tv) * 131UL;
	return h;
}

static int ghost_vdedup_same(
	struct model_vertex_uncompressed const *a,
	struct model_vertex_uncompressed const *b)
{
	if (ghost_fabs((double)a->position.x - (double)b->position.x) > 1.0e-5 ||
		ghost_fabs((double)a->position.y - (double)b->position.y) > 1.0e-5 ||
		ghost_fabs((double)a->position.z - (double)b->position.z) > 1.0e-5)
		return 0;
	if (ghost_fabs((double)a->normal.i - (double)b->normal.i) > 2.0e-3 ||
		ghost_fabs((double)a->normal.j - (double)b->normal.j) > 2.0e-3 ||
		ghost_fabs((double)a->normal.k - (double)b->normal.k) > 2.0e-3)
		return 0;
	if (ghost_fabs((double)a->texcoord.x - (double)b->texcoord.x) > 1.0e-4 ||
		ghost_fabs((double)a->texcoord.y - (double)b->texcoord.y) > 1.0e-4)
		return 0;
	if (a->nodes[0] != b->nodes[0] || a->nodes[1] != b->nodes[1])
		return 0;
	if (ghost_fabs((double)a->node_weights[0] - (double)b->node_weights[0]) > 5.0e-3)
		return 0;
	return 1;
}

static long ghost_vdedup_insert(struct ghost_vdedup *vd, struct model_vertex_uncompressed const *v)
{
	long b = (long)(ghost_hash_vert(v) & (unsigned long)vd->bucket_mask);
	long cur = vd->buckets[b];

	while (cur >= 0)
	{
		if (ghost_vdedup_same(&vd->verts[cur], v))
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

int scenery_ghost_r7_enabled(void)
{
	char const *env = getenv("HALO_VEHICLE_GHOST_R7");

	if (env && strcmp(env, "0") == 0)
		return 0;
	return 1;
}

int scenery_ghost_is_model(char const *model_name)
{
	char folded[256];

	if (!model_name || !model_name[0])
		return 0;
	ghost_fold_path(model_name, folded, sizeof(folded));
	return (strcmp(folded, "vehicles/ghost/ghost") == 0);
}

int scenery_ghost_classify_shader(char const *shader_name)
{
	char folded[256];

	if (!shader_name || !shader_name[0])
		return SCENERY_GHOST_PART_NONE;
	ghost_fold_path(shader_name, folded, sizeof(folded));
	if (strcmp(folded, "vehicles/ghost/shaders/ghost hull metal") == 0)
		return SCENERY_GHOST_PART_HULL_METAL;
	if (strcmp(folded, "vehicles/ghost/shaders/ghost self illuminated") == 0)
		return SCENERY_GHOST_PART_SELF_ILLUM;
	if (strcmp(folded, "vehicles/ghost/shaders/ghost hull diffuse shine") == 0)
		return SCENERY_GHOST_PART_DIFFUSE_SHINE;
	return SCENERY_GHOST_PART_NONE;
}

int scenery_ghost_refine_part(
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
	struct ghost_sv *src_sv = NULL;
	unsigned char *src_region = NULL;
	double *src_fnx = NULL, *src_fny = NULL, *src_fnz = NULL;
	struct ghost_weld_table wt_src;
	struct ghost_edge_map em_src;
	struct ghost_sv *grid_verts = NULL;
	struct ghost_sv *grid_orig = NULL;
	long total_base_tris;
	struct ghost_tri *base_tris = NULL;
	struct ghost_tri *final_tris = NULL;
	long final_tcount = 0;
	long final_cap = 0;
	struct ghost_weld_table wt_base;
	struct ghost_edge_map em_base;
	long *base_vix = NULL;
	double *w_qx = NULL, *w_qy = NULL, *w_qz = NULL;
	double *w_nx = NULL, *w_ny = NULL, *w_nz = NULL;
	double *w_ox = NULL, *w_oy = NULL, *w_oz = NULL;
	double *w_dx = NULL, *w_dy = NULL, *w_dz = NULL;
	double *w_h3 = NULL, *w_cnt = NULL, *w_ncnt = NULL;
	unsigned char *w_bdy = NULL, *w_lock = NULL;
	double *b_ax = NULL, *b_ay = NULL, *b_az = NULL;
	struct ghost_vdedup vd;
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

	if (!scenery_ghost_r7_enabled())
		return 0;
	if (part_role == SCENERY_GHOST_PART_NONE)
		return 0;
	if (!in_verts || !in_tris || in_vcount < 3 || in_tcount < 1 || in_vcount >= GHOST_MAX_VERTS)
		return 0;

	su = (ghost_fabs((double)uv_scale_u) > 1.0e-5) ? (double)uv_scale_u : 1.0;
	sv = (ghost_fabs((double)uv_scale_v) > 1.0e-5) ? (double)uv_scale_v : 1.0;

	/* Verify stock Ghost AABB so modded vehicles are left untouched. */
	for (i = 0; i < in_vcount; i++)
	{
		double x = (double)in_verts[i].position.x;
		double y = (double)in_verts[i].position.y;
		double z = (double)in_verts[i].position.z;

		if (!ghost_is_finite(x) || !ghost_is_finite(y) || !ghost_is_finite(z))
			return 0;
		if (x < min_x) min_x = x;
		if (x > max_x) max_x = x;
		if (y < min_y) min_y = y;
		if (y > max_y) max_y = y;
		if (z < min_z) min_z = z;
		if (z > max_z) max_z = z;
	}
	if (min_x < -0.80 || max_x > 1.25 || min_y < -0.85 || max_y > 0.85 ||
		min_z < -0.35 || max_z > 0.70)
	{
		return 0;
	}

	/* Base subdivision: div=3 (9x) for LOD4 superhigh, div=2 (4x) for LOD3 high. */
	div_base = (lod_slot >= 4) ? 3 : 2;
	grid_n = (div_base + 1) * (div_base + 2) / 2;
	grid_tris = div_base * div_base;
	{
		int gi = 0, fi = 0;

		for (j = 0; j <= div_base; j++)
		{
			for (k = 0; k <= div_base - j; k++)
			{
				int h_idx = gi + div_base - (int)j + 1;

				gw[gi][0] = 1.0 - (double)(j + k) / (double)div_base;
				gw[gi][1] = (double)j / (double)div_base;
				gw[gi][2] = (double)k / (double)div_base;
				if (j + k < div_base)
				{
					gface[fi][0] = gi;
					gface[fi][1] = h_idx;
					gface[fi][2] = gi + 1;
					fi++;
				}
				if (j + k < div_base - 1)
				{
					gface[fi][0] = gi + 1;
					gface[fi][1] = h_idx;
					gface[fi][2] = h_idx + 1;
					fi++;
				}
				gi++;
			}
		}
	}

	/* Unpack source vertices, measure input winding, classify seat (297) and hub (978) tris. */
	src_sv = (struct ghost_sv *)malloc((size_t)in_vcount * sizeof(struct ghost_sv));
	src_region = (unsigned char *)calloc((size_t)in_tcount, sizeof(unsigned char));
	src_fnx = (double *)malloc((size_t)in_tcount * sizeof(double));
	src_fny = (double *)malloc((size_t)in_tcount * sizeof(double));
	src_fnz = (double *)malloc((size_t)in_tcount * sizeof(double));
	if (!src_sv || !src_region || !src_fnx || !src_fny || !src_fnz)
		goto cleanup;
	if (!ghost_weld_init(&wt_src, in_vcount + 16))
		goto cleanup;
	if (!ghost_emap_init(&em_src, in_tcount * 3 + 16))
		goto cleanup;

	for (i = 0; i < in_vcount; i++)
		src_sv[i] = ghost_sv_from_model(&in_verts[i], su, sv);

	for (t = 0; t < in_tcount; t++)
	{
		unsigned short ia = in_tris[t * 3 + 0];
		unsigned short ib = in_tris[t * 3 + 1];
		unsigned short ic = in_tris[t * 3 + 2];
		struct ghost_sv const *va;
		struct ghost_sv const *vb;
		struct ghost_sv const *vc;
		double fnx, fny, fnz, anx, any, anz, dot_n;
		double umin, umax, vmin, vmax, cy;
		long w0, w1, w2;

		if (ia >= in_vcount || ib >= in_vcount || ic >= in_vcount)
			goto cleanup;
		va = &src_sv[ia];
		vb = &src_sv[ib];
		vc = &src_sv[ic];

		ghost_cross3(vb->px - va->px, vb->py - va->py, vb->pz - va->pz,
			vc->px - va->px, vc->py - va->py, vc->pz - va->pz,
			&fnx, &fny, &fnz);
		anx = (va->nx + vb->nx + vc->nx) / 3.0;
		any = (va->ny + vb->ny + vc->ny) / 3.0;
		anz = (va->nz + vb->nz + vc->nz) / 3.0;
		dot_n = ghost_dot3(fnx, fny, fnz, anx, any, anz);
		winding_accum += dot_n;
		if (dot_n < 0.0)
		{
			fnx = -fnx;
			fny = -fny;
			fnz = -fnz;
		}
		ghost_normalize3(&fnx, &fny, &fnz);
		src_fnx[t] = fnx;
		src_fny[t] = fny;
		src_fnz[t] = fnz;

		w0 = ghost_weld_pos(&wt_src, va->px, va->py, va->pz);
		w1 = ghost_weld_pos(&wt_src, vb->px, vb->py, vb->pz);
		w2 = ghost_weld_pos(&wt_src, vc->px, vc->py, vc->pz);
		if (w0 < 0 || w1 < 0 || w2 < 0)
			goto cleanup;
		ghost_emap_add(&em_src, w0, w1, t, 0);
		ghost_emap_add(&em_src, w1, w2, t, 1);
		ghost_emap_add(&em_src, w2, w0, t, 2);

		/* Classify R6 Saddle (island 297) and R7 Side Cover Hub (island 978). */
		umin = ghost_min(va->tex_x, ghost_min(vb->tex_x, vc->tex_x));
		umax = ghost_max(va->tex_x, ghost_max(vb->tex_x, vc->tex_x));
		vmin = ghost_min(va->tex_y, ghost_min(vb->tex_y, vc->tex_y));
		vmax = ghost_max(va->tex_y, ghost_max(vb->tex_y, vc->tex_y));
		cy = (va->py + vb->py + vc->py) / 3.0;

		if (umin >= 448.0 && umax <= 513.0 && vmin >= 260.0 && vmax <= 393.0)
			src_region[t] = GHOST_SUB_REGION_SEAT;
		else if (umin >= 0.0 && umax <= 115.0 && vmin >= 362.0 && vmax <= 475.0 && cy > 0.18)
			src_region[t] = GHOST_SUB_REGION_HUB;
	}
	winding_sign = (winding_accum < 0.0) ? -1.0 : 1.0;

	/* Stage 1: Build div_base barycentric grids for all stock triangles. */
	grid_verts = (struct ghost_sv *)malloc((size_t)(in_tcount * grid_n) * sizeof(struct ghost_sv));
	grid_orig = (struct ghost_sv *)malloc((size_t)(in_tcount * grid_n) * sizeof(struct ghost_sv));
	if (!grid_verts || !grid_orig)
		goto cleanup;

	for (t = 0; t < in_tcount; t++)
	{
		struct ghost_sv const *va = &src_sv[in_tris[t * 3 + 0]];
		struct ghost_sv const *vb = &src_sv[in_tris[t * 3 + 1]];
		struct ghost_sv const *vc = &src_sv[in_tris[t * 3 + 2]];

		for (i = 0; i < grid_n; i++)
		{
			struct ghost_sv sv_i = ghost_sv_bary(va, vb, vc, gw[i][0], gw[i][1], gw[i][2]);

			grid_verts[t * grid_n + i] = sv_i;
			grid_orig[t * grid_n + i] = sv_i;
		}
	}

	/* Exact ghost/make.py curved-edge cubic Hermite smoothing & hard-edge normal bevel. */
	for (i = 0; i < em_src.count; i++)
	{
		struct ghost_edge_rec const *er = &em_src.recs[i];
		long ta, tb;
		int ea, eb, a, b, c, d;
		struct ghost_sv const *p_ia, *p_ib, *p_oc, *p_od;
		double dot_f, ex, ey, ez, elen;

		if (er->count != 2 || er->tri_b < 0)
			continue;
		ta = er->tri_a;
		tb = er->tri_b;
		ea = er->edge_a;
		eb = er->edge_b;
		dot_f = ghost_dot3(src_fnx[ta], src_fny[ta], src_fnz[ta],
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

		if (ghost_min(
				ghost_dot3(p_ia->nx, p_ia->ny, p_ia->nz, p_oc->nx, p_oc->ny, p_oc->nz),
				ghost_dot3(p_ib->nx, p_ib->ny, p_ib->nz, p_od->nx, p_od->ny, p_od->nz)) > 0.985 &&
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

			ghost_normalize3(&xx, &xy, &xz);
			ghost_normalize3(&yx, &yy, &yz);
			sa = -ghost_clamp(ghost_dot3(ex, ey, ez, xx, xy, xz), -0.042, 0.042) * 0.8;
			sb =  ghost_clamp(ghost_dot3(ex, ey, ez, yx, yy, yz), -0.042, 0.042) * 0.8;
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

			ghost_normalize3(&avx, &avy, &avz);
			side_t[0] = ta; side_l[0] = a; side_h[0] = b;
			side_t[1] = tb; side_l[1] = c; side_h[1] = d;
			for (s = 0; s < 2; s++)
			{
				long st = side_t[s];
				int sl = side_l[s], sh = side_h[s], sopp = 3 - sl - sh, gi;
				struct ghost_sv const *p_l = &src_sv[in_tris[st * 3 + sl]];
				struct ghost_sv const *p_opp = &src_sv[in_tris[st * 3 + sopp]];
				double cx, cy, cz, alt;

				ghost_cross3(p_opp->px - p_l->px, p_opp->py - p_l->py, p_opp->pz - p_l->pz,
					ex, ey, ez, &cx, &cy, &cz);
				alt = sqrt(cx * cx + cy * cy + cz * cz) / elen;
				for (gi = 0; gi < grid_n; gi++)
				{
					double w_opp = gw[gi][sopp];
					double w_edge = ghost_min(gw[gi][sl], gw[gi][sh]);
					double blend = halo_exp(-w_opp * alt / 0.0023) * ghost_min(1.0, 5.0 * w_edge);

					grid_verts[st * grid_n + gi].nx += blend * (avx - src_fnx[st]) * 0.96;
					grid_verts[st * grid_n + gi].ny += blend * (avy - src_fny[st]) * 0.96;
					grid_verts[st * grid_n + gi].nz += blend * (avz - src_fnz[st]) * 0.96;
				}
			}
		}
	}

	/* Normalize grid normals & verify zero flipped sub-triangles via area-preserving pullback. */
	for (i = 0; i < in_tcount * grid_n; i++)
		ghost_normalize3(&grid_verts[i].nx, &grid_verts[i].ny, &grid_verts[i].nz);

	for (iter = 0; iter < 15; iter++)
	{
		int any_bad = 0;

		for (t = 0; t < in_tcount; t++)
		{
			int fi, bad_t = 0;

			for (fi = 0; fi < grid_tris; fi++)
			{
				struct ghost_sv const *o0 = &grid_orig[t * grid_n + gface[fi][0]];
				struct ghost_sv const *o1 = &grid_orig[t * grid_n + gface[fi][1]];
				struct ghost_sv const *o2 = &grid_orig[t * grid_n + gface[fi][2]];
				struct ghost_sv const *p0 = &grid_verts[t * grid_n + gface[fi][0]];
				struct ghost_sv const *p1 = &grid_verts[t * grid_n + gface[fi][1]];
				struct ghost_sv const *p2 = &grid_verts[t * grid_n + gface[fi][2]];
				double a0x, a0y, a0z, a1x, a1y, a1z, a0sq;

				ghost_cross3(o1->px - o0->px, o1->py - o0->py, o1->pz - o0->pz,
					o2->px - o0->px, o2->py - o0->py, o2->pz - o0->pz,
					&a0x, &a0y, &a0z);
				a0sq = ghost_dot3(a0x, a0y, a0z, a0x, a0y, a0z);
				if (a0sq <= 1.0e-18)
					continue;
				ghost_cross3(p1->px - p0->px, p1->py - p0->py, p1->pz - p0->pz,
					p2->px - p0->px, p2->py - p0->py, p2->pz - p0->pz,
					&a1x, &a1y, &a1z);
				if (ghost_dot3(a1x, a1y, a1z, a0x, a0y, a0z) <= 0.0)
				{
					bad_t = 1;
					break;
				}
			}
			if (bad_t)
			{
				int gi;

				any_bad = 1;
				for (gi = 0; gi < grid_n; gi++)
				{
					struct ghost_sv *gv = &grid_verts[t * grid_n + gi];
					struct ghost_sv const *go = &grid_orig[t * grid_n + gi];

					gv->px = 0.5 * (go->px + gv->px);
					gv->py = 0.5 * (go->py + gv->py);
					gv->pz = 0.5 * (go->pz + gv->pz);
				}
			}
		}
		if (!any_bad)
			break;
	}

	/* Emit Stage-1 triangles (filtering degenerate sub-triangles). */
	total_base_tris = in_tcount * (long)grid_tris;
	base_tris = (struct ghost_tri *)malloc((size_t)total_base_tris * sizeof(struct ghost_tri));
	if (!base_tris)
		goto cleanup;
	{
		long bt = 0;

		for (t = 0; t < in_tcount; t++)
		{
			int fi;

			for (fi = 0; fi < grid_tris; fi++)
			{
				struct ghost_sv const *v0 = &grid_verts[t * grid_n + gface[fi][0]];
				struct ghost_sv const *v1 = &grid_verts[t * grid_n + gface[fi][1]];
				struct ghost_sv const *v2 = &grid_verts[t * grid_n + gface[fi][2]];
				double ax, ay, az;

				ghost_cross3(v1->px - v0->px, v1->py - v0->py, v1->pz - v0->pz,
					v2->px - v0->px, v2->py - v0->py, v2->pz - v0->pz,
					&ax, &ay, &az);
				if (ax * ax + ay * ay + az * az <= GHOST_DEGEN_AREA_EPS * GHOST_DEGEN_AREA_EPS)
					continue;
				base_tris[bt].v[0] = *v0;
				base_tris[bt].v[1] = *v1;
				base_tris[bt].v[2] = *v2;
				base_tris[bt].region = src_region[t];
				bt++;
			}
		}
		total_base_tris = bt;
	}
	if (total_base_tris <= 0)
		goto cleanup;

	/* Stage 2: R3 folded-contour chamfer + analytic hull groove relief (hull only). */
	if (!ghost_weld_init(&wt_base, total_base_tris * 3 + 16))
		goto cleanup;
	if (!ghost_emap_init(&em_base, total_base_tris * 3 + 16))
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
			long wid = ghost_weld_pos(&wt_base,
				base_tris[t].v[c].px, base_tris[t].v[c].py, base_tris[t].v[c].pz);

			if (wid < 0)
				goto cleanup;
			base_vix[t * 3 + c] = wid;
		}
		for (c = 0; c < 3; c++)
			ghost_emap_add(&em_base, base_vix[t * 3 + c], base_vix[t * 3 + (c + 1) % 3], t, c);
		ghost_cross3(
			base_tris[t].v[1].px - base_tris[t].v[0].px,
			base_tris[t].v[1].py - base_tris[t].v[0].py,
			base_tris[t].v[1].pz - base_tris[t].v[0].pz,
			base_tris[t].v[2].px - base_tris[t].v[0].px,
			base_tris[t].v[2].py - base_tris[t].v[0].py,
			base_tris[t].v[2].pz - base_tris[t].v[0].pz,
			&b_ax[t], &b_ay[t], &b_az[t]);
	}

	w_qx = (double *)calloc((size_t)wt_base.count, sizeof(double));
	w_qy = (double *)calloc((size_t)wt_base.count, sizeof(double));
	w_qz = (double *)calloc((size_t)wt_base.count, sizeof(double));
	w_nx = (double *)calloc((size_t)wt_base.count, sizeof(double));
	w_ny = (double *)calloc((size_t)wt_base.count, sizeof(double));
	w_nz = (double *)calloc((size_t)wt_base.count, sizeof(double));
	w_ox = (double *)calloc((size_t)wt_base.count, sizeof(double));
	w_oy = (double *)calloc((size_t)wt_base.count, sizeof(double));
	w_oz = (double *)calloc((size_t)wt_base.count, sizeof(double));
	w_dx = (double *)calloc((size_t)wt_base.count, sizeof(double));
	w_dy = (double *)calloc((size_t)wt_base.count, sizeof(double));
	w_dz = (double *)calloc((size_t)wt_base.count, sizeof(double));
	w_h3 = (double *)calloc((size_t)wt_base.count, sizeof(double));
	w_cnt = (double *)calloc((size_t)wt_base.count, sizeof(double));
	w_ncnt = (double *)calloc((size_t)wt_base.count, sizeof(double));
	w_bdy = (unsigned char *)calloc((size_t)wt_base.count, sizeof(unsigned char));
	w_lock = (unsigned char *)calloc((size_t)wt_base.count, sizeof(unsigned char));
	if (!w_qx || !w_qy || !w_qz || !w_nx || !w_ny || !w_nz ||
		!w_ox || !w_oy || !w_oz || !w_dx || !w_dy || !w_dz ||
		!w_h3 || !w_cnt || !w_ncnt || !w_bdy || !w_lock)
		goto cleanup;

	for (t = 0; t < total_base_tris; t++)
	{
		int c;

		for (c = 0; c < 3; c++)
		{
			long wid = base_vix[t * 3 + c];

			w_qx[wid] += base_tris[t].v[c].px;
			w_qy[wid] += base_tris[t].v[c].py;
			w_qz[wid] += base_tris[t].v[c].pz;
			w_nx[wid] += base_tris[t].v[c].nx;
			w_ny[wid] += base_tris[t].v[c].ny;
			w_nz[wid] += base_tris[t].v[c].nz;
			if (base_tris[t].region == GHOST_SUB_REGION_NONE)
				w_h3[wid] += ghost_hull_r3_height(base_tris[t].v[c].tex_x, base_tris[t].v[c].tex_y);
			else
				w_lock[wid] = 1;
			w_cnt[wid] += 1.0;
		}
	}
	for (i = 0; i < wt_base.count; i++)
	{
		double inv = (w_cnt[i] > 0.0) ? (1.0 / w_cnt[i]) : 1.0;

		w_qx[i] *= inv;
		w_qy[i] *= inv;
		w_qz[i] *= inv;
		w_nx[i] *= inv;
		w_ny[i] *= inv;
		w_nz[i] *= inv;
		ghost_normalize3(&w_nx[i], &w_ny[i], &w_nz[i]);
		w_h3[i] *= inv;
	}
	for (i = 0; i < em_base.count; i++)
	{
		long a = em_base.recs[i].k0;
		long b = em_base.recs[i].k1;

		if (em_base.recs[i].count != 2)
		{
			w_bdy[a] = 1;
			w_bdy[b] = 1;
		}
		w_ox[a] += w_qx[b]; w_oy[a] += w_qy[b]; w_oz[a] += w_qz[b]; w_ncnt[a] += 1.0;
		w_ox[b] += w_qx[a]; w_oy[b] += w_qy[a]; w_oz[b] += w_qz[a]; w_ncnt[b] += 1.0;
	}
	for (i = 0; i < wt_base.count; i++)
	{
		if (w_bdy[i] || w_lock[i])
		{
			w_dx[i] = 0.0;
			w_dy[i] = 0.0;
			w_dz[i] = 0.0;
			continue;
		}
		/* Exact R3 shape.py folded-contour chamfer + 0.00165 groove relief. */
		w_dx[i] = w_h3[i] * w_nx[i] * 0.00165;
		w_dy[i] = w_h3[i] * w_ny[i] * 0.00165;
		w_dz[i] = w_h3[i] * w_nz[i] * 0.00165;
		if (w_ncnt[i] > 0.0)
		{
			double ox = (w_ox[i] / w_ncnt[i]) - w_qx[i];
			double oy = (w_oy[i] / w_ncnt[i]) - w_qy[i];
			double oz = (w_oz[i] / w_ncnt[i]) - w_qz[i];
			double olen = sqrt(ox * ox + oy * oy + oz * oz);
			double soft = ghost_min(1.0, 0.00193 / ghost_max(1.0e-10, olen)) * 0.87;

			w_dx[i] += ox * soft;
			w_dy[i] += oy * soft;
			w_dz[i] += oz * soft;
		}
	}

	/* 18-iteration R3 orientation-preserving backoff (threshold 0.32, factor 0.45). */
	for (iter = 0; iter < 18; iter++)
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

			ghost_cross3(p1x - p0x, p1y - p0y, p1z - p0z,
				p2x - p0x, p2y - p0y, p2z - p0z, &fx, &fy, &fz);
			a0_sq = ghost_dot3(b_ax[t], b_ay[t], b_az[t], b_ax[t], b_ay[t], b_az[t]);
			adot = ghost_dot3(fx, fy, fz, b_ax[t], b_ay[t], b_az[t]);
			if (a0_sq > 1.0e-18 && adot < 0.32 * a0_sq)
			{
				w_dx[i0] *= 0.45; w_dy[i0] *= 0.45; w_dz[i0] *= 0.45;
				w_dx[i1] *= 0.45; w_dy[i1] *= 0.45; w_dz[i1] *= 0.45;
				w_dx[i2] *= 0.45; w_dy[i2] *= 0.45; w_dz[i2] *= 0.45;
				any_bad = 1;
			}
		}
		if (!any_bad)
			break;
	}

	for (t = 0; t < total_base_tris; t++)
	{
		int c;

		for (c = 0; c < 3; c++)
		{
			long wid = base_vix[t * 3 + c];

			base_tris[t].v[c].px += w_dx[wid];
			base_tris[t].v[c].py += w_dy[wid];
			base_tris[t].v[c].pz += w_dz[wid];
		}
	}

	/* Stage 3 & 4: Conformal 3x3 sub-refinement on R6 Saddle (297) and R7 Hub (978). */
	final_cap = 0;
	for (t = 0; t < total_base_tris; t++)
		final_cap += (base_tris[t].region != GHOST_SUB_REGION_NONE) ? 9L : 1L;
	final_tris = (struct ghost_tri *)malloc((size_t)final_cap * sizeof(struct ghost_tri));
	if (!final_tris)
		goto cleanup;

	for (t = 0; t < total_base_tris; t++)
	{
		if (base_tris[t].region == GHOST_SUB_REGION_NONE)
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
				long ei = ghost_emap_find(&em_base, u, v);
				int interior = 1;

				if (ei >= 0 && em_base.recs[ei].count == 2)
				{
					long other = (em_base.recs[ei].tri_a == t)
						? em_base.recs[ei].tri_b : em_base.recs[ei].tri_a;

					if (other >= 0 && base_tris[other].region != base_tris[t].region)
						interior = 0;
				}
				if (interior)
					split_mask |= (1 << c);
			}
			final_tcount += ghost_emit_conformal_3x3(&base_tris[t], split_mask, &final_tris[final_tcount]);
		}
	}

	/* Sculpt R6 Saddle and R7 Side Cover Hub in place with area-preserving backoff. */
	if (!ghost_sculpt_region(final_tris, final_tcount, GHOST_SUB_REGION_SEAT, winding_sign))
		goto cleanup;
	if (!ghost_sculpt_region(final_tris, final_tcount, GHOST_SUB_REGION_HUB, winding_sign))
		goto cleanup;

	/* Pack deduplicated vertices & 16-bit triangle indices with strict NaN/bounds validation. */
	{
		long vcap = GHOST_MAX_VERTS;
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
				if (!ghost_is_finite(final_tris[t].v[c].px) ||
					!ghost_is_finite(final_tris[t].v[c].py) ||
					!ghost_is_finite(final_tris[t].v[c].pz) ||
					!ghost_is_finite(final_tris[t].v[c].nx) ||
					!ghost_is_finite(final_tris[t].v[c].ny) ||
					!ghost_is_finite(final_tris[t].v[c].nz))
					goto cleanup;
				ghost_sv_to_model(&final_tris[t].v[c], &mv[c]);
				idx3[c] = ghost_vdedup_insert(&vd, &mv[c]);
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
	ghost_safe_free(vd.next);
	ghost_safe_free(vd.buckets);
	ghost_safe_free(tris);
	ghost_safe_free(verts);
	ghost_safe_free(final_tris);
	ghost_safe_free(w_lock);
	ghost_safe_free(w_bdy);
	ghost_safe_free(w_ncnt);
	ghost_safe_free(w_cnt);
	ghost_safe_free(w_h3);
	ghost_safe_free(w_dz);
	ghost_safe_free(w_dy);
	ghost_safe_free(w_dx);
	ghost_safe_free(w_oz);
	ghost_safe_free(w_oy);
	ghost_safe_free(w_ox);
	ghost_safe_free(w_nz);
	ghost_safe_free(w_ny);
	ghost_safe_free(w_nx);
	ghost_safe_free(w_qz);
	ghost_safe_free(w_qy);
	ghost_safe_free(w_qx);
	ghost_safe_free(b_az);
	ghost_safe_free(b_ay);
	ghost_safe_free(b_ax);
	ghost_safe_free(base_vix);
	ghost_emap_free(&em_base);
	ghost_weld_free(&wt_base);
	ghost_safe_free(base_tris);
	ghost_safe_free(grid_orig);
	ghost_safe_free(grid_verts);
	ghost_emap_free(&em_src);
	ghost_weld_free(&wt_src);
	ghost_safe_free(src_fnz);
	ghost_safe_free(src_fny);
	ghost_safe_free(src_fnx);
	ghost_safe_free(src_region);
	ghost_safe_free(src_sv);
	return ok;
}
