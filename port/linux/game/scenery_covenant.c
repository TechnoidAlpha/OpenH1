/*
SCENERY_COVENANT.C

Strict C89 (gnu89) runtime map-load geometry refinement for Halo CE Covenant
scenery props (faithful port of Astra's covenant-props geometry pipelines):
- c_storage (storage/make.py, storage/relief.py, storage/bridge.py)
- c_storage_large (large/make.py, large/cast_large.py, storage/bridge.py)
- c_uplink (uplink/base.py, uplink/casing.py, uplink/uplink.py, uplink/shape.py)
- c_field_generator (field/build.py)

Uses vendored musl math (halo_math.h via cseries.h), preserves Halo CE CW
outward triangle winding and watertight UV seams via coincident-vertex welding,
guarantees zero folded or degenerate triangles via iterative orientation-
preserving area backoff, and stays strictly within real-time 16-bit index &
BLAS triangle budgets.
*/

#ifndef SCENERY_COVENANT_STANDALONE
#include "cseries.h"
#else
#define halo_sin(x) sin(x)
#define halo_cos(x) cos(x)
#define halo_exp(x) exp(x)
#endif

#include "scenery_covenant.h"

#include <float.h>
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* ---------- constants */

#define COV_PI 3.14159265358979323846
#define COV_WELD_EPS 1.0e-5
#define COV_DEGEN_AREA_EPS 1.0e-12
#define COV_MAX_VERTS 60000L
#define COV_DEFAULT_MAX_TRIS 6000L

static const char *const g_cov_prop_names[4] =
{
	"c_storage",
	"c_storage_large",
	"c_uplink",
	"c_field_generator"
};

/* ---------- small helpers */

static void cov_safe_free(void *ptr)
{
	if (ptr)
		free(ptr);
}

static int cov_is_finite(double v)
{
	return (v == v && v >= -DBL_MAX && v <= DBL_MAX);
}

static double cov_clamp(double x, double lo, double hi)
{
	if (x < lo)
		return lo;
	if (x > hi)
		return hi;
	return x;
}

static double cov_sat(double x)
{
	return cov_clamp(x, 0.0, 1.0);
}

static double cov_rstep(double a, double b, double x)
{
	double t = (x - a) / (b - a);

	if (t <= 0.0)
		return 0.0;
	if (t >= 1.0)
		return 1.0;
	return t * t * (3.0 - 2.0 * t);
}

static double cov_ring(double d, double s)
{
	double r = d / ((s > 1.0e-6) ? s : 1.0e-6);

	return halo_exp(-(r * r));
}

static double cov_fract(double x)
{
	double r = x - floor(x);

	if (r < 0.0)
		r += 1.0;
	if (r >= 1.0)
		r -= 1.0;
	return r;
}

static double cov_pos_mod(double x, double m)
{
	double r = x - floor(x / m) * m;

	if (r < 0.0)
		r += m;
	else if (r >= m)
		r -= m;
	return r;
}

static void cov_fold_path(const char *src, char *dst, size_t dst_size)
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

static double cov_unit3(double *vx, double *vy, double *vz)
{
	double len = sqrt((*vx) * (*vx) + (*vy) * (*vy) + (*vz) * (*vz));
	double inv;

	if (len <= 1.0e-12 || !cov_is_finite(len))
		return 0.0;
	inv = 1.0 / len;
	*vx *= inv;
	*vy *= inv;
	*vz *= inv;
	return len;
}

static void cov_cross3(
	double ax, double ay, double az,
	double bx, double by, double bz,
	double *ox, double *oy, double *oz)
{
	*ox = ay * bz - az * by;
	*oy = az * bx - ax * bz;
	*oz = ax * by - ay * bx;
}

/* ---------- 2D analytic distance helpers matching bake.py / uplink.py / build.py */

static double cov_seg_dist(double px, double py, double ax, double ay, double bx, double by)
{
	double pax = px - ax;
	double pay = py - ay;
	double bax = bx - ax;
	double bay = by - ay;
	double den = bax * bax + bay * bay;
	double h = (den > 1.0e-12) ? cov_sat((pax * bax + pay * bay) / den) : 0.0;
	double dx = pax - bax * h;
	double dy = pay - bay * h;

	return sqrt(dx * dx + dy * dy);
}

static double cov_rect_sdf(double px, double py, double hx, double hy, double r)
{
	double qx = fabs(px) - hx + r;
	double qy = fabs(py) - hy + r;
	double ox = (qx > 0.0) ? qx : 0.0;
	double oy = (qy > 0.0) ? qy : 0.0;
	double m = (qx > qy) ? qx : qy;

	return sqrt(ox * ox + oy * oy) + ((m < 0.0) ? m : 0.0) - r;
}

/* Signed distance to polygon (> 0 inside, < 0 outside), optionally excluding
 * one internal symmetry edge index from the outer distance check. */
static double cov_poly_sdf(double px, double py, const double (*pts)[2], int count, int skip_edge)
{
	double d_min = 1.0e9;
	double sgn = -1.0;
	int i;

	for (i = 0; i < count; i++)
	{
		int j = (i + 1) % count;
		double ax = pts[i][0];
		double ay = pts[i][1];
		double bx = pts[j][0];
		double by = pts[j][1];
		double ex = bx - ax;
		double ey = by - ay;
		double wx = px - ax;
		double wy = py - ay;
		int c1 = (py >= ay);
		int c2 = (py < by);
		int c3 = (ex * wy > ey * wx);

		if (i != skip_edge)
		{
			double d = cov_seg_dist(px, py, ax, ay, bx, by);

			if (d < d_min)
				d_min = d;
		}
		if ((c1 && c2 && c3) || (!c1 && !c2 && !c3))
			sgn = -sgn;
	}
	return sgn * d_min;
}

/* ---------- Analytical UV height fields (matching bake.py / casing.py / uplink.py / build.py) */

static double cov_storage_height_at(double sx, double sy, int is_uplink_casing)
{
	static const double side_pod[12][2] = {
		{ 0.0, 56.0 }, { 16.0, 57.0 }, { 31.0, 62.0 }, { 43.0, 76.0 },
		{ 49.0, 96.0 }, { 48.0, 117.0 }, { 39.0, 140.0 }, { 33.0, 157.0 },
		{ 31.0, 176.0 }, { 25.0, 189.0 }, { 17.0, 197.0 }, { 0.0, 199.0 }
	};
	static const double front_pod[13][2] = {
		{ 0.0, 47.0 }, { 25.0, 51.0 }, { 32.0, 61.0 }, { 36.0, 88.0 },
		{ 44.0, 119.0 }, { 52.0, 144.0 }, { 55.0, 161.0 }, { 54.0, 183.0 },
		{ 49.0, 198.0 }, { 42.0, 210.0 }, { 33.0, 218.0 }, { 21.0, 224.0 },
		{ 0.0, 227.0 }
	};
	static const double plate_main[9][2] = {
		{ 26.0, 62.0 }, { 58.0, 80.0 }, { 83.0, 99.0 }, { 94.0, 138.0 },
		{ 94.0, 228.0 }, { 58.0, 254.0 }, { 24.0, 249.0 }, { 0.0, 231.0 },
		{ 0.0, 68.0 }
	};
	static const double plate_top[10][2] = {
		{ 4.0, 45.0 }, { 6.0, 34.0 }, { 15.0, 26.0 }, { 25.0, 24.0 },
		{ 37.0, 24.0 }, { 49.0, 30.0 }, { 66.0, 46.0 }, { 54.0, 53.0 },
		{ 36.0, 63.0 }, { 17.0, 55.0 }
	};
	double cx = (sx < 282.0) ? 152.0 : 412.0;
	double dx = fabs(sx - cx);
	double red_sdf;
	double sd1, sd2, plate_sdf;
	double seam_d = 1.0e5;
	double cut_d;
	double z;

	if (sx > 217.0 && sx < 344.0)
		red_sdf = cov_poly_sdf(fabs(sx - 281.0), sy, side_pod, 12, 11);
	else
		red_sdf = cov_poly_sdf(dx, sy, front_pod, 13, 12);

	sd1 = cov_poly_sdf(dx, sy, plate_main, 9, 7);
	sd2 = cov_poly_sdf(dx, sy, plate_top, 10, -1);
	plate_sdf = (sd1 > sd2) ? sd1 : sd2;
	if (-red_sdf < plate_sdf)
		plate_sdf = -red_sdf;

	/* Key panel join seams */
	{
		double d;

		d = cov_seg_dist(dx, sy, 58.0, 80.0, 58.0, 254.0);
		if (d < seam_d) seam_d = d;
		d = cov_seg_dist(dx, sy, 96.0, 138.0, 54.0, 169.0);
		if (d < seam_d) seam_d = d;
		if (sx < 217.0 && sy > 152.0 && sy < 208.0)
		{
			double ax = sx - 152.0;
			double ay = sy - 204.0;

			if (ay <= 3.0)
			{
				d = fabs(sqrt(ax * ax + ay * ay) - 44.0);
				if (d < seam_d) seam_d = d;
			}
		}
		if (sx > 360.0)
		{
			double ax = sx - 412.0;
			double ay = sy - 157.0;

			if (ay >= 0.0)
			{
				d = fabs(sqrt(ax * ax + ay * ay) - 22.0);
				if (d < seam_d) seam_d = d;
			}
			d = cov_seg_dist(fabs(sx - 412.0), sy, 22.0, 57.0, 22.0, 157.0);
			if (d < seam_d) seam_d = d;
		}
		if (sx > 225.0 && sx < 337.0 && sy >= 72.0)
		{
			double ax = sx - 281.0;
			double ay = sy - 62.0;

			d = fabs(sqrt(ax * ax + ay * ay) - 40.0);
			if (d < seam_d) seam_d = d;
		}
	}

	cut_d = fabs(plate_sdf);
	if (fabs(red_sdf) < cut_d) cut_d = fabs(red_sdf);
	if (seam_d < cut_d) cut_d = seam_d;

	z = 0.37 * cov_rstep(0.1, 3.0, plate_sdf)
	  + 0.68 * cov_rstep(-1.0, 5.0, red_sdf)
	  + (is_uplink_casing ? 0.0 : 0.47 * cov_rstep(0.0, 26.0, red_sdf))
	  - 0.55 * cov_ring(cut_d, 0.63);

	/* Lower front/rear vent recess */
	{
		double qv = cov_rect_sdf(sx - cx, sy - 237.5, 22.0, 3.1, 2.0);

		if (qv < 2.0)
			z += -0.68 * cov_rstep(0.69, -0.64, qv) - 0.185 * cov_ring(qv - 0.23, 0.39);
	}
	/* Upper twin latch clasps */
	{
		double ptx = fabs(sx - cx) - 17.0;

		if (fabs(ptx) < 16.0 && sy > 28.0 && sy < 64.0)
		{
			double q0 = cov_rect_sdf(ptx, sy - 43.0, 8.6, 9.0, 4.8);
			double q1 = cov_rect_sdf(ptx, sy - 46.0, 5.0, 11.3, 2.0);
			double q2 = cov_rect_sdf(ptx - 8.6, sy - 41.5, 3.1, 4.2, 1.4);

			z += -0.36 * cov_rstep(0.69, -0.64, q0)
			   + 0.60 * cov_rstep(0.69, -0.64, q1)
			   + 0.25 * cov_rstep(0.69, -0.64, q2);
		}
	}
	/* Side central catch */
	if (fabs(sx - 281.0) < 16.0 && sy > 180.0 && sy < 218.0)
	{
		double psx = sx - 281.0;
		double q0 = cov_rect_sdf(psx, sy - 201.0, 9.4, 11.2, 4.0);
		double q1 = cov_rect_sdf(psx, sy - 196.0, 4.6, 12.0, 3.3);
		double q2 = cov_rect_sdf(fabs(psx) - 8.2, sy - 200.0, 2.0, 8.0, 1.4);

		z += -0.32 * cov_rstep(0.69, -0.64, q0)
		   + 0.81 * cov_rstep(0.69, -0.64, q1)
		   + 0.38 * cov_rstep(0.69, -0.64, q2);
	}
	/* Side lower vents */
	if (sy > 228.0 && sx > 215.0 && sx < 348.0)
	{
		if (is_uplink_casing)
		{
			double nv = fabs(fabs(sx - 281.0) - 44.5);
			double ve = (1.0 - cov_rstep(0.0, 1.1, nv - 1.02 * (sy - 229.0)))
			          * (1.0 - cov_rstep(247.5, 248.7, sy)) * cov_rstep(229.0, 231.0, sy);
			double rl = 1.0 - cov_rstep(0.22, 0.60, fabs(cov_pos_mod(sy - 232.25 + 1.075, 2.15) - 1.075));

			z += ve * (-0.58 + 0.85 * rl);
		}
		else
		{
			double row = cov_clamp(floor((sy - 233.0) / 2.14 + 0.5), 0.0, 5.0);
			double qv = cov_rect_sdf(sx - 281.0, sy - (233.0 + 2.14 * row), 11.0 + 2.6 * row, 0.7, 0.45);

			z += -0.27 * cov_rstep(0.69, -0.64, qv);
		}
	}

	/* Match storage/bake.py: layer z encoded as 0.5 + z * 0.21, then relief.py subtracts 0.5 */
	return cov_clamp(z * 0.21, -0.5, 0.5);
}

static double cov_uplink_mast_height_at(double ax, double ay)
{
	static const double disp_poly[11][2] = {
		{ 3.0, 53.0 }, { 8.0, 29.0 }, { 29.0, 10.0 }, { 64.0, 3.0 },
		{ 98.0, 10.0 }, { 120.0, 29.0 }, { 125.0, 53.0 }, { 112.0, 72.0 },
		{ 102.0, 53.0 }, { 26.0, 53.0 }, { 16.0, 72.0 }
	};
	double disp_sdf = -20.0;
	double glass, rim, u, slot, cut, drum, shaft, edge, mast_r, groove, polish, rib;
	double diamond, jewel, h;

	if (ax < 130.0 && ay < 146.0)
	{
		double py = (ay > 72.0) ? (144.0 - ay) : ay;

		disp_sdf = cov_poly_sdf(ax, py, disp_poly, 11, -1);
	}
	glass = (disp_sdf > 0.0) ? 1.0 : 0.0;
	rim = cov_ring(disp_sdf - 2.3, 0.62);
	u = fabs(ax - 207.6);
	{
		double su = (u - 8.1 > 0.0) ? (u - 8.1) : 0.0;
		double sy = cov_pos_mod(ay - 81.8 + 2.06, 4.12) - 2.06;

		slot = sqrt(su * su + sy * sy);
	}
	cut = cov_rstep(1.14, 0.28, slot) * ((ay > 79.0 && ay < 149.0) ? 1.0 : 0.0);
	drum = sqrt(u * u + (ay - 155.0) * (ay - 155.0)) - 43.4;
	shaft = u - (25.8 + 0.0032 * (ay - 85.0) * (ay - 85.0));
	edge = (ay < 122.0) ? shaft : drum;
	mast_r = (ay > 78.0 && ax > 160.0) ? 1.0 : 0.0;
	groove = cov_ring(edge + 0.27, 0.58) * mast_r;
	polish = cov_ring(edge - 1.0, 0.8) * mast_r;
	rib = cov_ring(u - 15.0, 0.61) * ((ay > 80.0 && ay < 163.0) ? 1.0 : 0.0);
	diamond = fabs(ax - 112.0) / 5.4 + fabs(ay - 146.7) / 11.2;
	jewel = cov_rstep(1.0, 0.84, diamond);

	h = 0.053 * rim - 0.05 * glass - 0.155 * cut - 0.139 * groove - 0.07 * rib
	  + 0.086 * polish + 0.175 * jewel;
	if (edge < 0.0 && mast_r > 0.5)
		h += 0.15;
	h += 0.071 * cov_ring(disp_sdf - 1.3, 0.92);
	if (ax > 36.0 && ax < 70.0)
		h += 0.13 * cov_ring(ay - 71.5, 1.1);
	if (ay > 67.0 && ay < 197.0)
		h += 0.06 * cov_ring(fabs(ax - 140.0) - 5.4, 0.58);
	{
		double dx = ax - 110.0;
		double dy = ay - 175.0;

		h -= 0.092 * cov_ring(sqrt(dx * dx + dy * dy) - 7.0, 0.6);
	}
	return cov_clamp(h, -0.5, 0.5);
}

static double cov_field_height_at(double qx, double qy)
{
	static const double rings[5][3] = {
		{ 157.0, 78.0, 7.6 }, { 165.0, 103.0, 5.8 }, { 120.0, 104.0, 5.0 },
		{ 100.0, 65.0, 7.2 }, { 184.0, 65.0, 6.2 }
	};
	double h = 0.0;
	int i;

	if (qx < 74.0 && qy < 95.0)
	{
		double a1 = fabs(sqrt((qx + 9.0) * (qx + 9.0) + (qy - 90.0) * (qy - 90.0)) - 38.0);
		double a2 = fabs(sqrt((qx - 91.0) * (qx - 91.0) + (qy - 74.0) * (qy - 74.0)) - 47.0);
		double su = cov_rstep(35.0, 37.0, qx);
		double arc = a2 * su + 100.0 * (1.0 - su);
		double center = cov_seg_dist(qx, qy, 31.7, 3.0, 31.7, 96.0);
		double slots = cov_seg_dist(qx, qy, 31.7, 31.0, 31.7, 44.0);
		double d;

		if (a1 < arc) arc = a1;
		d = cov_seg_dist(qx, qy, 16.3, 30.7, 20.8, 33.0); if (d < slots) slots = d;
		d = cov_seg_dist(qx, qy, 21.0, 22.0, 24.3, 27.0); if (d < slots) slots = d;
		d = cov_seg_dist(qx, qy, 44.0, 31.7, 48.8, 27.8); if (d < slots) slots = d;
		d = cov_seg_dist(qx, qy, 40.0, 26.4, 43.8, 21.7); if (d < slots) slots = d;
		h += -0.90 * cov_ring(slots, 0.94) - 0.48 * cov_ring(arc, 0.54)
		   - 0.35 * cov_ring(center - 2.3, 0.39) + 0.35 * cov_rstep(3.0, 1.9, center);
	}
	if (qx > 74.0 && qx < 130.0 && qy < 75.0)
	{
		double nozzle = cov_seg_dist(qx, qy, 101.7, 16.0, 101.7, 60.0);
		double j = cov_seg_dist(qx, qy, 78.0, 62.0, 85.0, 47.0);
		double d;

		d = cov_seg_dist(qx, qy, 85.0, 47.0, 87.0, 35.0); if (d < j) j = d;
		d = cov_seg_dist(qx, qy, 87.0, 35.0, 96.0, 42.0); if (d < j) j = d;
		d = cov_seg_dist(qx, qy, 96.0, 42.0, 96.0, 69.0); if (d < j) j = d;
		d = cov_seg_dist(qx, qy, 124.0, 62.0, 119.0, 47.0); if (d < j) j = d;
		d = cov_seg_dist(qx, qy, 119.0, 47.0, 117.0, 35.0); if (d < j) j = d;
		d = cov_seg_dist(qx, qy, 117.0, 35.0, 108.0, 42.0); if (d < j) j = d;
		d = cov_seg_dist(qx, qy, 108.0, 42.0, 108.0, 69.0); if (d < j) j = d;
		h += 0.46 * cov_ring(fabs(nozzle - 6.0), 0.78)
		   - 0.38 * cov_ring(j, 0.66) - 0.45 * cov_ring(nozzle, 1.62);
	}
	if (qx > 184.0 && qx < 224.0 && qy > 1.0 && qy < 24.0)
		h += 0.32 * halo_cos((qx - 192.0) * 2.0 * COV_PI / 2.85);
	if (qx > 176.0 && qx < 204.0 && qy > 98.0 && qy < 120.0)
	{
		double lx = (qx - 190.0) * 0.67;
		double ly = qy - 109.7;
		double lens = sqrt(lx * lx + ly * ly);

		h += 0.38 * cov_ring(lens - 6.3, 0.5) - 0.28 * cov_ring(lens - 7.3, 0.43);
	}
	if (qx > 55.0 && qx < 109.0 && qy > 96.0 && qy < 122.0)
		h += 0.18 * cov_ring(qx - 83.0, 0.9) - 0.22 * cov_ring(fabs(qx - 83.0) - 1.8, 0.4);
	if (qx > 142.0 && qx < 170.0 && qy > 22.0 && qy < 73.0)
	{
		double cl = cov_seg_dist(qx, qy, 156.0, 36.0, 156.0, 59.0);

		h += 0.36 * cov_ring(cl - 9.0, 0.8) - 0.25 * cov_ring(cl - 10.5, 0.54);
	}
	for (i = 0; i < 5; i++)
	{
		double dx = qx - rings[i][0];
		double dy = qy - rings[i][1];
		double rr = sqrt(dx * dx + dy * dy);

		if (fabs(rr - rings[i][2]) < 3.5)
		{
			h += 0.39 * cov_ring(rr - rings[i][2], 0.63)
			   - 0.33 * cov_ring(rr - 0.82 * rings[i][2], 0.47);
		}
	}
	return h;
}

/* Sample smoothed analytical height for a part role at UV (u, v). */
static double cov_sample_part_height(int part_role, double u, double v)
{
	double fu = cov_fract(u);
	double fv = cov_fract(v);

	if (part_role == SCENERY_COVENANT_PART_STORAGE ||
		part_role == SCENERY_COVENANT_PART_STORAGE_LARGE ||
		part_role == SCENERY_COVENANT_PART_UPLINK_CASING)
	{
		int is_uc = (part_role == SCENERY_COVENANT_PART_UPLINK_CASING);
		double sx = fu * 512.0;
		double sy = fv * 256.0;
		/* 5-tap cross filter matching gaussian_filter(h, ~1.7-2.3) in relief.py/cast_large.py */
		double h0 = cov_storage_height_at(sx, sy, is_uc);
		double h1 = cov_storage_height_at(sx + 0.65, sy, is_uc);
		double h2 = cov_storage_height_at(sx - 0.65, sy, is_uc);
		double h3 = cov_storage_height_at(sx, sy + 0.65, is_uc);
		double h4 = cov_storage_height_at(sx, sy - 0.65, is_uc);

		return 0.40 * h0 + 0.15 * (h1 + h2 + h3 + h4);
	}
	if (part_role == SCENERY_COVENANT_PART_UPLINK_MAST)
	{
		double ax = fu * 256.0;
		double ay = fv * 256.0;
		double h0 = cov_uplink_mast_height_at(ax, ay);
		double h1 = cov_uplink_mast_height_at(ax + 0.55, ay);
		double h2 = cov_uplink_mast_height_at(ax - 0.55, ay);
		double h3 = cov_uplink_mast_height_at(ax, ay + 0.55);
		double h4 = cov_uplink_mast_height_at(ax, ay - 0.55);

		return 0.40 * h0 + 0.15 * (h1 + h2 + h3 + h4);
	}
	if (part_role == SCENERY_COVENANT_PART_FIELD_ENGINE ||
		part_role == SCENERY_COVENANT_PART_FIELD_SHELL)
	{
		double qx = fu * 256.0;
		double qy = fv * 128.0;
		double h0 = cov_field_height_at(qx, qy);
		double h1 = cov_field_height_at(qx + 0.35, qy);
		double h2 = cov_field_height_at(qx - 0.35, qy);
		double h3 = cov_field_height_at(qx, qy + 0.35);
		double h4 = cov_field_height_at(qx, qy - 0.35);

		return 0.40 * h0 + 0.15 * (h1 + h2 + h3 + h4);
	}
	return 0.0;
}

/* ---------- Coincident-vertex spatial welding */

struct cov_weld_node
{
	long vert_idx;
	long next;
};

static long cov_build_weld_groups(
	const double *pos, long vcount,
	long **out_v_to_w, long *out_wcount)
{
	long table_size = 1;
	long *buckets = NULL;
	long *next_w = NULL;
	long *w_rep = NULL;
	long *v_to_w = NULL;
	long wcount = 0;
	long i;
	double inv_cell = 1.0 / (COV_WELD_EPS * 2.5);

	while (table_size < vcount * 2L && table_size < 131072L)
		table_size <<= 1;

	buckets = (long *)malloc((size_t)table_size * sizeof(long));
	next_w = (long *)malloc((size_t)vcount * sizeof(long));
	w_rep = (long *)malloc((size_t)vcount * sizeof(long));
	v_to_w = (long *)malloc((size_t)vcount * sizeof(long));
	if (!buckets || !next_w || !w_rep || !v_to_w)
	{
		cov_safe_free(buckets);
		cov_safe_free(next_w);
		cov_safe_free(w_rep);
		cov_safe_free(v_to_w);
		return 0;
	}
	for (i = 0; i < table_size; i++)
		buckets[i] = -1L;

	for (i = 0; i < vcount; i++)
	{
		double px = pos[i * 3 + 0];
		double py = pos[i * 3 + 1];
		double pz = pos[i * 3 + 2];
		long gx = (long)floor(px * inv_cell);
		long gy = (long)floor(py * inv_cell);
		long gz = (long)floor(pz * inv_cell);
		long found = -1L;
		int dx, dy, dz;

		for (dx = -1; dx <= 1 && found < 0; dx++)
		{
			for (dy = -1; dy <= 1 && found < 0; dy++)
			{
				for (dz = -1; dz <= 1 && found < 0; dz++)
				{
					unsigned long h = ((unsigned long)(gx + dx) * 73856093UL)
					                ^ ((unsigned long)(gy + dy) * 19349663UL)
					                ^ ((unsigned long)(gz + dz) * 83492791UL);
					long w = buckets[h & (unsigned long)(table_size - 1L)];

					while (w >= 0)
					{
						long r = w_rep[w];
						double ex = pos[r * 3 + 0] - px;
						double ey = pos[r * 3 + 1] - py;
						double ez = pos[r * 3 + 2] - pz;

						if (fabs(ex) <= COV_WELD_EPS &&
							fabs(ey) <= COV_WELD_EPS &&
							fabs(ez) <= COV_WELD_EPS)
						{
							found = w;
							break;
						}
						w = next_w[w];
					}
				}
			}
		}

		if (found >= 0)
		{
			v_to_w[i] = found;
		}
		else
		{
			unsigned long h = ((unsigned long)gx * 73856093UL)
			                ^ ((unsigned long)gy * 19349663UL)
			                ^ ((unsigned long)gz * 83492791UL);
			long b = (long)(h & (unsigned long)(table_size - 1L));

			w_rep[wcount] = i;
			next_w[wcount] = buckets[b];
			buckets[b] = wcount;
			v_to_w[i] = wcount;
			wcount++;
		}
	}

	cov_safe_free(buckets);
	cov_safe_free(next_w);
	cov_safe_free(w_rep);
	*out_v_to_w = v_to_w;
	*out_wcount = wcount;
	return 1;
}

/* ---------- Uniform K-way triangle subdivision (exact Halo winding preserved) */

struct cov_mesh_buf
{
	double *pos;
	double *nrm;
	double *uv;
	long *src_vert;
	unsigned short *tris;
	long vcount;
	long vcap;
	long tcount;
	long tcap;
};

static int cov_mesh_reserve(struct cov_mesh_buf *m, long need_v, long need_t)
{
	if (need_v > m->vcap)
	{
		long ncap = m->vcap ? m->vcap * 2L : 1024L;
		double *np, *nn, *nu;
		long *ns;

		while (ncap < need_v)
			ncap *= 2L;
		if (ncap > COV_MAX_VERTS)
			ncap = COV_MAX_VERTS;
		if (need_v > ncap)
			return 0;
		np = (double *)realloc(m->pos, (size_t)ncap * 3UL * sizeof(double));
		nn = (double *)realloc(m->nrm, (size_t)ncap * 3UL * sizeof(double));
		nu = (double *)realloc(m->uv, (size_t)ncap * 2UL * sizeof(double));
		ns = (long *)realloc(m->src_vert, (size_t)ncap * sizeof(long));
		if (!np || !nn || !nu || !ns)
		{
			if (np) m->pos = np;
			if (nn) m->nrm = nn;
			if (nu) m->uv = nu;
			if (ns) m->src_vert = ns;
			return 0;
		}
		m->pos = np;
		m->nrm = nn;
		m->uv = nu;
		m->src_vert = ns;
		m->vcap = ncap;
	}
	if (need_t > m->tcap)
	{
		long ncap = m->tcap ? m->tcap * 2L : 2048L;
		unsigned short *nt;

		while (ncap < need_t)
			ncap *= 2L;
		nt = (unsigned short *)realloc(m->tris, (size_t)ncap * 3UL * sizeof(unsigned short));
		if (!nt)
			return 0;
		m->tris = nt;
		m->tcap = ncap;
	}
	return 1;
}

static void cov_mesh_free(struct cov_mesh_buf *m)
{
	cov_safe_free(m->pos);
	cov_safe_free(m->nrm);
	cov_safe_free(m->uv);
	cov_safe_free(m->src_vert);
	cov_safe_free(m->tris);
	memset(m, 0, sizeof(*m));
}

/* Edge midpoint table for K-way subdivision without creating duplicate edge vertices
 * on shared triangle edges (exact per-vertex-index edge sharing). */
struct cov_edge_entry
{
	unsigned short a;
	unsigned short b;
	long first_v; /* K-1 interior vertices stored in ascending a->b order */
	long next;
};

static int cov_subdivide_uniform(
	const float *in_pos, const float *in_uv, const float *in_nrm, long in_vcount,
	const unsigned short *in_tris, long in_tcount,
	float uv_scale_u, float uv_scale_v,
	int K,
	struct cov_mesh_buf *out)
{
	long e_buckets = 1;
	long *buckets = NULL;
	struct cov_edge_entry *entries = NULL;
	long e_count = 0;
	long e_cap = in_tcount * 3L + 16L;
	long *grid = NULL;
	long i, t;
	double inv_k = 1.0 / (double)K;

	memset(out, 0, sizeof(*out));
	if (K < 1)
		K = 1;

	if (!cov_mesh_reserve(out, in_vcount, in_tcount * (long)K * (long)K))
		return 0;

	/* Copy original vertices 0..in_vcount-1 */
	for (i = 0; i < in_vcount; i++)
	{
		double nx = (double)in_nrm[i * 3 + 0];
		double ny = (double)in_nrm[i * 3 + 1];
		double nz = (double)in_nrm[i * 3 + 2];

		out->pos[i * 3 + 0] = (double)in_pos[i * 3 + 0];
		out->pos[i * 3 + 1] = (double)in_pos[i * 3 + 1];
		out->pos[i * 3 + 2] = (double)in_pos[i * 3 + 2];
		if (cov_unit3(&nx, &ny, &nz) <= 0.0)
		{
			nx = 0.0; ny = 0.0; nz = 1.0;
		}
		out->nrm[i * 3 + 0] = nx;
		out->nrm[i * 3 + 1] = ny;
		out->nrm[i * 3 + 2] = nz;
		out->uv[i * 2 + 0] = (double)in_uv[i * 2 + 0] * (double)uv_scale_u;
		out->uv[i * 2 + 1] = (double)in_uv[i * 2 + 1] * (double)uv_scale_v;
		out->src_vert[i] = i;
	}
	out->vcount = in_vcount;

	if (K == 1)
	{
		for (t = 0; t < in_tcount; t++)
		{
			out->tris[t * 3 + 0] = in_tris[t * 3 + 0];
			out->tris[t * 3 + 1] = in_tris[t * 3 + 1];
			out->tris[t * 3 + 2] = in_tris[t * 3 + 2];
		}
		out->tcount = in_tcount;
		return 1;
	}

	while (e_buckets < in_tcount * 2L && e_buckets < 65536L)
		e_buckets <<= 1;
	buckets = (long *)malloc((size_t)e_buckets * sizeof(long));
	entries = (struct cov_edge_entry *)malloc((size_t)e_cap * sizeof(*entries));
	grid = (long *)malloc((size_t)((K + 1) * (K + 1)) * sizeof(long));
	if (!buckets || !entries || !grid)
	{
		cov_safe_free(buckets);
		cov_safe_free(entries);
		cov_safe_free(grid);
		cov_mesh_free(out);
		return 0;
	}
	for (i = 0; i < e_buckets; i++)
		buckets[i] = -1L;

	for (t = 0; t < in_tcount; t++)
	{
		unsigned short v0 = in_tris[t * 3 + 0];
		unsigned short v1 = in_tris[t * 3 + 1];
		unsigned short v2 = in_tris[t * 3 + 2];
		unsigned short corners[3];
		long edge_first[3];
		int edge_flip[3];
		int e, r, c;

		corners[0] = v0;
		corners[1] = v1;
		corners[2] = v2;

		/* Look up or allocate K-1 interior vertices on each of the 3 edges:
		 * e=0: (v0, v1), e=1: (v1, v2), e=2: (v2, v0) */
		for (e = 0; e < 3; e++)
		{
			unsigned short ua = corners[e];
			unsigned short ub = corners[(e + 1) % 3];
			unsigned short lo = (ua < ub) ? ua : ub;
			unsigned short hi = (ua < ub) ? ub : ua;
			unsigned long h = ((unsigned long)lo * 2654435761UL) ^ ((unsigned long)hi * 2246822519UL);
			long b = (long)(h & (unsigned long)(e_buckets - 1L));
			long cur = buckets[b];
			long found = -1L;

			while (cur >= 0)
			{
				if (entries[cur].a == lo && entries[cur].b == hi)
				{
					found = cur;
					break;
				}
				cur = entries[cur].next;
			}
			if (found >= 0)
			{
				edge_first[e] = entries[found].first_v;
			}
			else
			{
				long first_v = out->vcount;
				int step;

				if (!cov_mesh_reserve(out, out->vcount + (K - 1), out->tcount))
				{
					cov_safe_free(buckets);
					cov_safe_free(entries);
					cov_safe_free(grid);
					cov_mesh_free(out);
					return 0;
				}
				for (step = 1; step < K; step++)
				{
					double frac = (double)step * inv_k;
					double om = 1.0 - frac;
					long vi = out->vcount++;
					double nx = om * out->nrm[lo * 3 + 0] + frac * out->nrm[hi * 3 + 0];
					double ny = om * out->nrm[lo * 3 + 1] + frac * out->nrm[hi * 3 + 1];
					double nz = om * out->nrm[lo * 3 + 2] + frac * out->nrm[hi * 3 + 2];

					out->pos[vi * 3 + 0] = om * out->pos[lo * 3 + 0] + frac * out->pos[hi * 3 + 0];
					out->pos[vi * 3 + 1] = om * out->pos[lo * 3 + 1] + frac * out->pos[hi * 3 + 1];
					out->pos[vi * 3 + 2] = om * out->pos[lo * 3 + 2] + frac * out->pos[hi * 3 + 2];
					if (cov_unit3(&nx, &ny, &nz) <= 0.0)
					{
						nx = out->nrm[lo * 3 + 0];
						ny = out->nrm[lo * 3 + 1];
						nz = out->nrm[lo * 3 + 2];
					}
					out->nrm[vi * 3 + 0] = nx;
					out->nrm[vi * 3 + 1] = ny;
					out->nrm[vi * 3 + 2] = nz;
					out->uv[vi * 2 + 0] = om * out->uv[lo * 2 + 0] + frac * out->uv[hi * 2 + 0];
					out->uv[vi * 2 + 1] = om * out->uv[lo * 2 + 1] + frac * out->uv[hi * 2 + 1];
					out->src_vert[vi] = (frac <= 0.5) ? (long)lo : (long)hi;
				}
				entries[e_count].a = lo;
				entries[e_count].b = hi;
				entries[e_count].first_v = first_v;
				entries[e_count].next = buckets[b];
				buckets[b] = e_count;
				edge_first[e] = first_v;
				e_count++;
			}
			edge_flip[e] = (ua > ub);
		}

		/* Fill barycentric lattice grid[r*(K+1) + c] for r=0..K, c=0..K-r:
		 * w1 = c/K (v1), w2 = r/K (v2), w0 = 1 - w1 - w2 (v0) */
		for (r = 0; r <= K; r++)
		{
			for (c = 0; c <= K - r; c++)
			{
				long idx;

				if (r == 0 && c == 0)
					idx = (long)v0;
				else if (r == 0 && c == K)
					idx = (long)v1;
				else if (r == K && c == 0)
					idx = (long)v2;
				else if (r == 0)
				{
					/* Edge 0: v0 -> v1 at step c */
					int pos_i = edge_flip[0] ? (K - 1 - c) : (c - 1);
					idx = edge_first[0] + (long)pos_i;
				}
				else if (c + r == K)
				{
					/* Edge 1: v1 -> v2 at step r */
					int pos_i = edge_flip[1] ? (K - 1 - r) : (r - 1);
					idx = edge_first[1] + (long)pos_i;
				}
				else if (c == 0)
				{
					/* Edge 2: v2 -> v0 at step K - r */
					int step = K - r;
					int pos_i = edge_flip[2] ? (K - 1 - step) : (step - 1);
					idx = edge_first[2] + (long)pos_i;
				}
				else
				{
					/* Strictly interior vertex */
					double w1 = (double)c * inv_k;
					double w2 = (double)r * inv_k;
					double w0 = 1.0 - w1 - w2;
					double nx, ny, nz;

					if (!cov_mesh_reserve(out, out->vcount + 1L, out->tcount))
					{
						cov_safe_free(buckets);
						cov_safe_free(entries);
						cov_safe_free(grid);
						cov_mesh_free(out);
						return 0;
					}
					idx = out->vcount++;
					out->pos[idx * 3 + 0] = w0 * out->pos[v0 * 3 + 0] + w1 * out->pos[v1 * 3 + 0] + w2 * out->pos[v2 * 3 + 0];
					out->pos[idx * 3 + 1] = w0 * out->pos[v0 * 3 + 1] + w1 * out->pos[v1 * 3 + 1] + w2 * out->pos[v2 * 3 + 1];
					out->pos[idx * 3 + 2] = w0 * out->pos[v0 * 3 + 2] + w1 * out->pos[v1 * 3 + 2] + w2 * out->pos[v2 * 3 + 2];
					nx = w0 * out->nrm[v0 * 3 + 0] + w1 * out->nrm[v1 * 3 + 0] + w2 * out->nrm[v2 * 3 + 0];
					ny = w0 * out->nrm[v0 * 3 + 1] + w1 * out->nrm[v1 * 3 + 1] + w2 * out->nrm[v2 * 3 + 1];
					nz = w0 * out->nrm[v0 * 3 + 2] + w1 * out->nrm[v1 * 3 + 2] + w2 * out->nrm[v2 * 3 + 2];
					if (cov_unit3(&nx, &ny, &nz) <= 0.0)
					{
						nx = out->nrm[v0 * 3 + 0];
						ny = out->nrm[v0 * 3 + 1];
						nz = out->nrm[v0 * 3 + 2];
					}
					out->nrm[idx * 3 + 0] = nx;
					out->nrm[idx * 3 + 1] = ny;
					out->nrm[idx * 3 + 2] = nz;
					out->uv[idx * 2 + 0] = w0 * out->uv[v0 * 2 + 0] + w1 * out->uv[v1 * 2 + 0] + w2 * out->uv[v2 * 2 + 0];
					out->uv[idx * 2 + 1] = w0 * out->uv[v0 * 2 + 1] + w1 * out->uv[v1 * 2 + 1] + w2 * out->uv[v2 * 2 + 1];
					out->src_vert[idx] = (w0 >= w1 && w0 >= w2) ? (long)v0 : ((w1 >= w2) ? (long)v1 : (long)v2);
				}
				grid[r * (K + 1) + c] = idx;
			}
		}

		/* Emit K*K sub-triangles with exact input winding */
		for (r = 0; r < K; r++)
		{
			for (c = 0; c < K - r; c++)
			{
				long g00 = grid[r * (K + 1) + c];
				long g10 = grid[r * (K + 1) + (c + 1)];
				long g01 = grid[(r + 1) * (K + 1) + c];

				out->tris[out->tcount * 3 + 0] = (unsigned short)g00;
				out->tris[out->tcount * 3 + 1] = (unsigned short)g10;
				out->tris[out->tcount * 3 + 2] = (unsigned short)g01;
				out->tcount++;

				if (c + 1 < K - r)
				{
					long g11 = grid[(r + 1) * (K + 1) + (c + 1)];

					out->tris[out->tcount * 3 + 0] = (unsigned short)g10;
					out->tris[out->tcount * 3 + 1] = (unsigned short)g11;
					out->tris[out->tcount * 3 + 2] = (unsigned short)g01;
					out->tcount++;
				}
			}
		}
	}

	cov_safe_free(buckets);
	cov_safe_free(entries);
	cov_safe_free(grid);
	return 1;
}

/* ---------- R3 Lofted 3D Bridge Inserts (exact port of storage/bridge.py) */

static int cov_solve_3x3(double M[3][3], double rhs[3], double out[3])
{
	double a[3][4];
	int i, j, k;

	for (i = 0; i < 3; i++)
	{
		for (j = 0; j < 3; j++)
			a[i][j] = M[i][j];
		a[i][3] = rhs[i];
	}
	for (i = 0; i < 3; i++)
	{
		int piv = i;
		double best = fabs(a[i][i]);

		for (k = i + 1; k < 3; k++)
		{
			if (fabs(a[k][i]) > best)
			{
				best = fabs(a[k][i]);
				piv = k;
			}
		}
		if (best < 1.0e-12)
			return 0;
		if (piv != i)
		{
			for (j = i; j < 4; j++)
			{
				double tmp = a[i][j];
				a[i][j] = a[piv][j];
				a[piv][j] = tmp;
			}
		}
		for (k = i + 1; k < 3; k++)
		{
			double f = a[k][i] / a[i][i];

			for (j = i; j < 4; j++)
				a[k][j] -= f * a[i][j];
		}
	}
	for (i = 2; i >= 0; i--)
	{
		double sum = a[i][3];

		for (j = i + 1; j < 3; j++)
			sum -= a[i][j] * out[j];
		out[i] = sum / a[i][i];
	}
	return 1;
}

static void cov_append_bridge_loft(
	struct cov_mesh_buf *m,
	const double center[3], const double dx[3], const double dy[3],
	const double N[3], double scale,
	double cx_uv, double cy_uv,
	double across_u, double across_v,
	double along_u, double along_v,
	double inv_u_scale, double inv_v_scale,
	long src_v, double mesh_winding_sign,
	const double (*rows)[4], int nrows)
{
	/* 7-point rounded-arch cross section (compact production equivalent of bridge.py's 9-pt ring) */
	double ring_pts[8][7][3];
	double ring_uv[8][7][2];
	long ring_vi[8][7];
	int r, j;

	if (nrows > 8)
		nrows = 8;

	for (r = 0; r < nrows; r++)
	{
		double y = rows[r][0];
		double width = rows[r][1];
		double bot = rows[r][2];
		double top = rows[r][3];
		double rad = 0.25;
		double prof[7][2];

		if (width * 0.41 < rad) rad = width * 0.41;
		if ((top - bot) * 0.36 < rad) rad = (top - bot) * 0.36;
		if (rad < 0.01) rad = 0.01;

		prof[0][0] = -width;       prof[0][1] = bot;
		prof[1][0] =  width;       prof[1][1] = bot;
		prof[2][0] =  width;       prof[2][1] = top - rad;
		prof[3][0] =  width - rad; prof[3][1] = top;
		prof[4][0] =  0.0;         prof[4][1] = top + 0.055;
		prof[5][0] = -width + rad; prof[5][1] = top;
		prof[6][0] = -width;       prof[6][1] = top - rad;

		for (j = 0; j < 7; j++)
		{
			double qx = prof[j][0];
			double qz = prof[j][1];
			double su = cx_uv + qx * across_u + y * along_u;
			double sv = cy_uv + qx * across_v + y * along_v;

			ring_pts[r][j][0] = center[0] + qx * dx[0] + y * dy[0] + qz * scale * N[0];
			ring_pts[r][j][1] = center[1] + qx * dx[1] + y * dy[1] + qz * scale * N[1];
			ring_pts[r][j][2] = center[2] + qx * dx[2] + y * dy[2] + qz * scale * N[2];
			ring_uv[r][j][0] = (su / 512.0) * inv_u_scale;
			ring_uv[r][j][1] = (sv / 256.0) * inv_v_scale;
		}
	}

	/* Allocate smooth vertices per ring */
	if (!cov_mesh_reserve(m, m->vcount + (long)(nrows * 7 + 2),
		m->tcount + (long)((nrows - 1) * 14 + 14)))
	{
		return;
	}

	for (r = 0; r < nrows; r++)
	{
		for (j = 0; j < 7; j++)
		{
			long vi = m->vcount++;
			double nx = N[0], ny = N[1], nz = N[2];

			/* Outward side/arch normal */
			if (j == 0 || j == 6)
			{
				nx = -dx[0]; ny = -dx[1]; nz = -dx[2];
			}
			else if (j == 1 || j == 2)
			{
				nx = dx[0]; ny = dx[1]; nz = dx[2];
			}
			else if (j == 3)
			{
				nx = 0.45 * dx[0] + 0.89 * N[0];
				ny = 0.45 * dx[1] + 0.89 * N[1];
				nz = 0.45 * dx[2] + 0.89 * N[2];
			}
			else if (j == 5)
			{
				nx = -0.45 * dx[0] + 0.89 * N[0];
				ny = -0.45 * dx[1] + 0.89 * N[1];
				nz = -0.45 * dx[2] + 0.89 * N[2];
			}
			if (cov_unit3(&nx, &ny, &nz) <= 0.0)
			{
				nx = N[0]; ny = N[1]; nz = N[2];
			}
			m->pos[vi * 3 + 0] = ring_pts[r][j][0];
			m->pos[vi * 3 + 1] = ring_pts[r][j][1];
			m->pos[vi * 3 + 2] = ring_pts[r][j][2];
			m->nrm[vi * 3 + 0] = nx;
			m->nrm[vi * 3 + 1] = ny;
			m->nrm[vi * 3 + 2] = nz;
			m->uv[vi * 2 + 0] = ring_uv[r][j][0];
			m->uv[vi * 2 + 1] = ring_uv[r][j][1];
			m->src_vert[vi] = src_v;
			ring_vi[r][j] = vi;
		}
	}

	/* Emit lofted quads oriented to match host mesh winding sign */
	for (r = 0; r < nrows - 1; r++)
	{
		for (j = 0; j < 7; j++)
		{
			int jp = (j + 6) % 7;
			long a = ring_vi[r][jp];
			long b = ring_vi[r][j];
			long c = ring_vi[r + 1][j];
			long d = ring_vi[r + 1][jp];
			double e1x = m->pos[b * 3 + 0] - m->pos[a * 3 + 0];
			double e1y = m->pos[b * 3 + 1] - m->pos[a * 3 + 1];
			double e1z = m->pos[b * 3 + 2] - m->pos[a * 3 + 2];
			double e2x = m->pos[c * 3 + 0] - m->pos[a * 3 + 0];
			double e2y = m->pos[c * 3 + 1] - m->pos[a * 3 + 1];
			double e2z = m->pos[c * 3 + 2] - m->pos[a * 3 + 2];
			double fnx, fny, fnz;
			double an_x = m->nrm[a * 3 + 0] + m->nrm[b * 3 + 0] + m->nrm[c * 3 + 0];
			double an_y = m->nrm[a * 3 + 1] + m->nrm[b * 3 + 1] + m->nrm[c * 3 + 1];
			double an_z = m->nrm[a * 3 + 2] + m->nrm[b * 3 + 2] + m->nrm[c * 3 + 2];
			double dot_n;

			cov_cross3(e1x, e1y, e1z, e2x, e2y, e2z, &fnx, &fny, &fnz);
			dot_n = fnx * an_x + fny * an_y + fnz * an_z;

			if (dot_n * mesh_winding_sign >= 0.0)
			{
				m->tris[m->tcount * 3 + 0] = (unsigned short)a;
				m->tris[m->tcount * 3 + 1] = (unsigned short)b;
				m->tris[m->tcount * 3 + 2] = (unsigned short)c;
				m->tcount++;
				m->tris[m->tcount * 3 + 0] = (unsigned short)c;
				m->tris[m->tcount * 3 + 1] = (unsigned short)d;
				m->tris[m->tcount * 3 + 2] = (unsigned short)a;
				m->tcount++;
			}
			else
			{
				m->tris[m->tcount * 3 + 0] = (unsigned short)a;
				m->tris[m->tcount * 3 + 1] = (unsigned short)c;
				m->tris[m->tcount * 3 + 2] = (unsigned short)b;
				m->tcount++;
				m->tris[m->tcount * 3 + 0] = (unsigned short)c;
				m->tris[m->tcount * 3 + 1] = (unsigned short)a;
				m->tris[m->tcount * 3 + 2] = (unsigned short)d;
				m->tcount++;
			}
		}
	}

	/* End caps */
	{
		int end_r[2];
		int ei;

		end_r[0] = 0;
		end_r[1] = nrows - 1;
		for (ei = 0; ei < 2; ei++)
		{
			int er = end_r[ei];
			double cx = 0.0, cy = 0.0, cz = 0.0;
			double cu = 0.0, cv = 0.0;
			double cap_nx = (ei == 0) ? -dy[0] : dy[0];
			double cap_ny = (ei == 0) ? -dy[1] : dy[1];
			double cap_nz = (ei == 0) ? -dy[2] : dy[2];
			long cvi = m->vcount++;

			for (j = 0; j < 7; j++)
			{
				cx += ring_pts[er][j][0];
				cy += ring_pts[er][j][1];
				cz += ring_pts[er][j][2];
				cu += ring_uv[er][j][0];
				cv += ring_uv[er][j][1];
			}
			if (cov_unit3(&cap_nx, &cap_ny, &cap_nz) <= 0.0)
			{
				cap_nx = N[0]; cap_ny = N[1]; cap_nz = N[2];
			}
			m->pos[cvi * 3 + 0] = cx / 7.0;
			m->pos[cvi * 3 + 1] = cy / 7.0;
			m->pos[cvi * 3 + 2] = cz / 7.0;
			m->nrm[cvi * 3 + 0] = cap_nx;
			m->nrm[cvi * 3 + 1] = cap_ny;
			m->nrm[cvi * 3 + 2] = cap_nz;
			m->uv[cvi * 2 + 0] = cu / 7.0;
			m->uv[cvi * 2 + 1] = cv / 7.0;
			m->src_vert[cvi] = src_v;

			for (j = 0; j < 7; j++)
			{
				int jp = (j + 6) % 7;
				long va = ring_vi[er][jp];
				long vb = ring_vi[er][j];
				double e1x = m->pos[va * 3 + 0] - m->pos[cvi * 3 + 0];
				double e1y = m->pos[va * 3 + 1] - m->pos[cvi * 3 + 1];
				double e1z = m->pos[va * 3 + 2] - m->pos[cvi * 3 + 2];
				double e2x = m->pos[vb * 3 + 0] - m->pos[cvi * 3 + 0];
				double e2y = m->pos[vb * 3 + 1] - m->pos[cvi * 3 + 1];
				double e2z = m->pos[vb * 3 + 2] - m->pos[cvi * 3 + 2];
				double fnx, fny, fnz;

				cov_cross3(e1x, e1y, e1z, e2x, e2y, e2z, &fnx, &fny, &fnz);
				if ((fnx * cap_nx + fny * cap_ny + fnz * cap_nz) * mesh_winding_sign >= 0.0)
				{
					m->tris[m->tcount * 3 + 0] = (unsigned short)cvi;
					m->tris[m->tcount * 3 + 1] = (unsigned short)va;
					m->tris[m->tcount * 3 + 2] = (unsigned short)vb;
				}
				else
				{
					m->tris[m->tcount * 3 + 0] = (unsigned short)cvi;
					m->tris[m->tcount * 3 + 1] = (unsigned short)vb;
					m->tris[m->tcount * 3 + 2] = (unsigned short)va;
				}
				m->tcount++;
			}
		}
	}
}

static void cov_add_storage_bridge_inserts(
	struct cov_mesh_buf *m,
	double inv_u_scale, double inv_v_scale,
	double mesh_winding_sign)
{
	static const double angles[3] = { -0.78, 0.0, 0.78 };
	/* Compact production profiles faithful to storage/bridge.py lines 61-68 */
	static const double sock_rows[6][4] = {
		{ -6.95, 1.17, -1.8, 0.04 },
		{ -6.40, 1.98, -1.8, 0.32 },
		{ -2.90, 1.82, -1.8, 0.43 },
		{  2.90, 1.82, -1.8, 0.43 },
		{  6.40, 1.98, -1.8, 0.32 },
		{  6.95, 1.17, -1.8, 0.04 }
	};
	static const double tongue_rows[4][4] = {
		{ -3.28, 0.64, 0.31, 0.50 },
		{ -1.70, 1.12, 0.31, 1.23 },
		{  1.70, 1.12, 0.31, 1.23 },
		{  3.28, 0.64, 0.31, 0.50 }
	};
	static const double cap_rows_lo[4][4] = {
		{ -6.04, 0.57, 0.11, 0.39 },
		{ -5.74, 0.97, 0.11, 0.65 },
		{ -4.44, 0.97, 0.11, 0.65 },
		{ -4.04, 0.59, 0.11, 0.39 }
	};
	static const double cap_rows_hi[4][4] = {
		{  3.96, 0.57, 0.11, 0.39 },
		{  4.26, 0.97, 0.11, 0.65 },
		{  5.56, 0.97, 0.11, 0.65 },
		{  5.96, 0.59, 0.11, 0.39 }
	};
	long orig_vcount = m->vcount;
	long orig_tcount = m->tcount;
	int ai;

	for (ai = 0; ai < 3; ai++)
	{
		double ang = angles[ai];
		double along_u = halo_sin(ang);
		double along_v = -halo_cos(ang);
		double across_u = -along_v;
		double across_v = along_u;
		double cu = 152.0 + 44.0 * along_u;
		double cv = 204.0 + 44.0 * along_v;
		double matches[16][3];
		int n_matches = 0;
		long t;

		for (t = 0; t < orig_tcount; t++)
		{
			unsigned short i0 = m->tris[t * 3 + 0];
			unsigned short i1 = m->tris[t * 3 + 1];
			unsigned short i2 = m->tris[t * 3 + 2];
			double u0 = cov_fract(m->uv[i0 * 2 + 0]) * 512.0;
			double v0 = cov_fract(m->uv[i0 * 2 + 1]) * 256.0;
			double u1 = cov_fract(m->uv[i1 * 2 + 0]) * 512.0;
			double v1 = cov_fract(m->uv[i1 * 2 + 1]) * 256.0;
			double u2 = cov_fract(m->uv[i2 * 2 + 0]) * 512.0;
			double v2 = cov_fract(m->uv[i2 * 2 + 1]) * 256.0;
			double umin = u0, umax = u0, vmin = v0, vmax = v0;
			double det, w0, w1, w2;
			double px, py, pz;
			double fnx, fny, fnz;
			double ata[3][3];
			double atb[3][3];
			double dx[3], dy[3], ctr[3], N[3];
			double scale, peak;
			int dup, mi, k, axis;
			long v;

			if (u1 < umin) umin = u1; if (u2 < umin) umin = u2;
			if (u1 > umax) umax = u1; if (u2 > umax) umax = u2;
			if (v1 < vmin) vmin = v1; if (v2 < vmin) vmin = v2;
			if (v1 > vmax) vmax = v1; if (v2 > vmax) vmax = v2;
			if (cu < umin - 1.0e-4 || cu > umax + 1.0e-4 ||
				cv < vmin - 1.0e-4 || cv > vmax + 1.0e-4)
			{
				continue;
			}
			/* Avoid UV wrap triangles */
			if (umax - umin > 128.0 || vmax - vmin > 64.0)
				continue;

			det = (u1 - u0) * (v2 - v0) - (u2 - u0) * (v1 - v0);
			if (fabs(det) < 1.0e-8)
				continue;
			w1 = ((cu - u0) * (v2 - v0) - (u2 - u0) * (cv - v0)) / det;
			w2 = ((u1 - u0) * (cv - v0) - (cu - u0) * (v1 - v0)) / det;
			w0 = 1.0 - w1 - w2;
			if (w0 < -1.0e-4 || w1 < -1.0e-4 || w2 < -1.0e-4)
				continue;

			px = w0 * m->pos[i0 * 3 + 0] + w1 * m->pos[i1 * 3 + 0] + w2 * m->pos[i2 * 3 + 0];
			py = w0 * m->pos[i0 * 3 + 1] + w1 * m->pos[i1 * 3 + 1] + w2 * m->pos[i2 * 3 + 1];
			pz = w0 * m->pos[i0 * 3 + 2] + w1 * m->pos[i1 * 3 + 2] + w2 * m->pos[i2 * 3 + 2];

			dup = 0;
			for (mi = 0; mi < n_matches; mi++)
			{
				double ddx = px - matches[mi][0];
				double ddy = py - matches[mi][1];
				double ddz = pz - matches[mi][2];

				if (ddx * ddx + ddy * ddy + ddz * ddz < 1.0e-4 * 1.0e-4)
				{
					dup = 1;
					break;
				}
			}
			if (dup || n_matches >= 16)
				continue;
			matches[n_matches][0] = px;
			matches[n_matches][1] = py;
			matches[n_matches][2] = pz;
			n_matches++;

			/* Fit local tangent frame (dx, dy, ctr) to nearby vertices via normal equations,
			 * with exact hit-triangle Jacobian fallback so K=2..4 real-time LODs always seat cleanly. */
			memset(ata, 0, sizeof(ata));
			memset(atb, 0, sizeof(atb));
			for (v = 0; v < orig_vcount; v++)
			{
				double vx = m->pos[v * 3 + 0] - px;
				double vy = m->pos[v * 3 + 1] - py;
				double vz = m->pos[v * 3 + 2] - pz;
				double vu, vv, du, dv, a0, a1;

				if (vx * vx + vy * vy + vz * vz >= 0.095 * 0.095)
					continue;
				vu = cov_fract(m->uv[v * 2 + 0]) * 512.0;
				vv = cov_fract(m->uv[v * 2 + 1]) * 256.0;
				du = vu - cu;
				dv = vv - cv;
				if (du * du + dv * dv >= 24.0 * 24.0)
					continue;
				a0 = du * across_u + dv * across_v;
				a1 = du * along_u + dv * along_v;
				ata[0][0] += a0 * a0; ata[0][1] += a0 * a1; ata[0][2] += a0;
				ata[1][1] += a1 * a1; ata[1][2] += a1;
				ata[2][2] += 1.0;
				for (axis = 0; axis < 3; axis++)
				{
					double pv = m->pos[v * 3 + axis];

					atb[axis][0] += a0 * pv;
					atb[axis][1] += a1 * pv;
					atb[axis][2] += pv;
				}
			}
			ata[1][0] = ata[0][1];
			ata[2][0] = ata[0][2];
			ata[2][1] = ata[1][2];

			{
				int solved = 0;

				if (ata[2][2] >= 3.5)
				{
					solved = 1;
					for (axis = 0; axis < 3; axis++)
					{
						double sol[3];

						if (!cov_solve_3x3(ata, atb[axis], sol))
						{
							solved = 0;
							break;
						}
						dx[axis] = sol[0];
						dy[axis] = sol[1];
						ctr[axis] = sol[2];
					}
				}
				if (!solved)
				{
					/* Exact hit-triangle UV-to-3D Jacobian fallback */
					double da0_1 = (u1 - u0) * across_u + (v1 - v0) * across_v;
					double da1_1 = (u1 - u0) * along_u  + (v1 - v0) * along_v;
					double da0_2 = (u2 - u0) * across_u + (v2 - v0) * across_v;
					double da1_2 = (u2 - u0) * along_u  + (v2 - v0) * along_v;
					double jdet = da0_1 * da1_2 - da0_2 * da1_1;

					if (fabs(jdet) < 1.0e-10)
						continue;
					for (axis = 0; axis < 3; axis++)
					{
						double dp1 = m->pos[i1 * 3 + axis] - m->pos[i0 * 3 + axis];
						double dp2 = m->pos[i2 * 3 + axis] - m->pos[i0 * 3 + axis];

						dx[axis] = ( dp1 * da1_2 - dp2 * da1_1) / jdet;
						dy[axis] = (-dp1 * da0_2 + dp2 * da0_1) / jdet;
					}
					ctr[0] = px;
					ctr[1] = py;
					ctr[2] = pz;
				}
			}

			cov_cross3(dx[0], dx[1], dx[2], dy[0], dy[1], dy[2], &N[0], &N[1], &N[2]);
			{
				double clen = cov_unit3(&N[0], &N[1], &N[2]);

				if (clen <= 1.0e-10)
					continue;
				scale = sqrt(clen);
			}

			fnx = w0 * m->nrm[i0 * 3 + 0] + w1 * m->nrm[i1 * 3 + 0] + w2 * m->nrm[i2 * 3 + 0];
			fny = w0 * m->nrm[i0 * 3 + 1] + w1 * m->nrm[i1 * 3 + 1] + w2 * m->nrm[i2 * 3 + 1];
			fnz = w0 * m->nrm[i0 * 3 + 2] + w1 * m->nrm[i1 * 3 + 2] + w2 * m->nrm[i2 * 3 + 2];
			if (N[0] * fnx + N[1] * fny + N[2] * fnz < 0.0)
			{
				N[0] = -N[0]; N[1] = -N[1]; N[2] = -N[2];
			}

			/* Seat saddle cleanly above the curved skin (bridge.py lines 36-39) */
			peak = -1.0e9;
			for (v = 0; v < orig_vcount; v++)
			{
				double vx = m->pos[v * 3 + 0] - px;
				double vy = m->pos[v * 3 + 1] - py;
				double vz = m->pos[v * 3 + 2] - pz;
				double vu, vv, du, dv, a0, a1, h_v;

				if (vx * vx + vy * vy + vz * vz >= 0.046 * 0.046)
					continue;
				vu = cov_fract(m->uv[v * 2 + 0]) * 512.0;
				vv = cov_fract(m->uv[v * 2 + 1]) * 256.0;
				du = vu - cu;
				dv = vv - cv;
				a0 = du * across_u + dv * across_v;
				a1 = du * along_u + dv * along_v;
				if (fabs(a0) >= 3.4 || fabs(a1) >= 7.3)
					continue;
				h_v = ((m->pos[v * 3 + 0] - ctr[0]) * N[0]
				     + (m->pos[v * 3 + 1] - ctr[1]) * N[1]
				     + (m->pos[v * 3 + 2] - ctr[2]) * N[2]) / scale;
				if (h_v > peak)
					peak = h_v;
			}
			if (peak > 0.054)
			{
				double lift = scale * (peak - 0.054);

				for (k = 0; k < 3; k++)
					ctr[k] += N[k] * lift;
			}

			/* Loft socket + bowed center tongue + two recessed end caps */
			cov_append_bridge_loft(m, ctr, dx, dy, N, scale, cu, cv,
				across_u, across_v, along_u, along_v, inv_u_scale, inv_v_scale,
				m->src_vert[i0], mesh_winding_sign, sock_rows, 6);
			cov_append_bridge_loft(m, ctr, dx, dy, N, scale, cu, cv,
				across_u, across_v, along_u, along_v, inv_u_scale, inv_v_scale,
				m->src_vert[i0], mesh_winding_sign, tongue_rows, 4);
			cov_append_bridge_loft(m, ctr, dx, dy, N, scale, cu, cv,
				across_u, across_v, along_u, along_v, inv_u_scale, inv_v_scale,
				m->src_vert[i0], mesh_winding_sign, cap_rows_lo, 4);
			cov_append_bridge_loft(m, ctr, dx, dy, N, scale, cu, cv,
				across_u, across_v, along_u, along_v, inv_u_scale, inv_v_scale,
				m->src_vert[i0], mesh_winding_sign, cap_rows_hi, 4);
		}
	}
}

/* ---------- Public API */

int scenery_covenant_enabled(void)
{
	const char *env = getenv("HALO_SCENERY_COVENANT");

	if (env && strcmp(env, "0") == 0)
		return 0;
	return 1;
}

int scenery_covenant_classify_model(const char *model_name)
{
	char folded[256];

	if (!model_name || !model_name[0])
		return SCENERY_COVENANT_PROP_NONE;
	cov_fold_path(model_name, folded, sizeof(folded));

	if (strcmp(folded, "scenery/c_storage/c_storage") == 0)
		return SCENERY_COVENANT_PROP_STORAGE;
	if (strcmp(folded, "scenery/c_storage_large/c_storage_large") == 0)
		return SCENERY_COVENANT_PROP_STORAGE_LARGE;
	if (strcmp(folded, "scenery/c_uplink/c_uplink") == 0)
		return SCENERY_COVENANT_PROP_UPLINK;
	if (strcmp(folded, "scenery/c_field_generator/c_field_generator") == 0)
		return SCENERY_COVENANT_PROP_FIELD_GEN;
	return SCENERY_COVENANT_PROP_NONE;
}

int scenery_covenant_classify_part(int prop_id, const char *shader_name)
{
	char folded[256];

	if (prop_id < 0 || !shader_name || !shader_name[0])
		return SCENERY_COVENANT_PART_NONE;
	cov_fold_path(shader_name, folded, sizeof(folded));

	if (prop_id == SCENERY_COVENANT_PROP_STORAGE)
	{
		if (strstr(folded, "c_storage") != NULL)
			return SCENERY_COVENANT_PART_STORAGE;
	}
	else if (prop_id == SCENERY_COVENANT_PROP_STORAGE_LARGE)
	{
		if (strstr(folded, "c_storage") != NULL)
			return SCENERY_COVENANT_PART_STORAGE_LARGE;
	}
	else if (prop_id == SCENERY_COVENANT_PROP_UPLINK)
	{
		if (strstr(folded, "c_storage") != NULL)
			return SCENERY_COVENANT_PART_UPLINK_CASING;
		if (strstr(folded, "c_uplink") != NULL)
			return SCENERY_COVENANT_PART_UPLINK_MAST;
	}
	else if (prop_id == SCENERY_COVENANT_PROP_FIELD_GEN)
	{
		if (strstr(folded, "generator engine") != NULL)
			return SCENERY_COVENANT_PART_FIELD_ENGINE;
		if (strstr(folded, "generator shell") != NULL)
			return SCENERY_COVENANT_PART_FIELD_SHELL;
		/* Translucent "generator shield" returns PART_NONE and stays untouched. */
	}
	return SCENERY_COVENANT_PART_NONE;
}

const char *scenery_covenant_prop_name(int prop_id)
{
	if (prop_id >= 0 && prop_id < 4)
		return g_cov_prop_names[prop_id];
	return "unknown";
}

int scenery_covenant_refine_part(
	const float *in_pos, const float *in_uv, const float *in_nrm, long in_vcount,
	const unsigned short *in_tris, long in_tcount,
	int prop_id, int part_role,
	float uv_scale_u, float uv_scale_v,
	long max_tris,
	float **out_pos, float **out_nrm, float **out_uv, long *out_vcount,
	unsigned short **out_tris, long *out_tcount,
	long **out_src_vert)
{
	struct cov_mesh_buf m;
	long *v_to_w = NULL;
	long wcount = 0;
	double *w_shift = NULL;
	double *w_nrm = NULL;
	double *w_pos = NULL;
	long *w_cnt = NULL;
	double *orig_pos = NULL;
	double *orig_area = NULL;
	double *new_area = NULL;
	double *w_orig_n = NULL;
	double *w_new_n = NULL;
	int K = 1;
	long budget, bridge_reserve;
	double disp_scale, floor_z, backoff_min, backoff_shrink, normal_blend;
	int backoff_iters;
	double mesh_winding_sign = 0.0;
	double inv_u_scale, inv_v_scale;
	float *o_pos = NULL, *o_nrm = NULL, *o_uv = NULL;
	unsigned short *o_tris = NULL;
	long *o_src = NULL;
	long i, t, w;
	int iter;

	(void)prop_id;
	if (!in_pos || !in_uv || !in_nrm || !in_tris ||
		in_vcount < 3 || in_tcount <= 0 || part_role == SCENERY_COVENANT_PART_NONE ||
		!out_pos || !out_nrm || !out_uv || !out_vcount || !out_tris || !out_tcount)
	{
		return 0;
	}

	if (!scenery_covenant_enabled())
		return 0;

	if (fabs((double)uv_scale_u) < 1.0e-6) uv_scale_u = 1.0f;
	if (fabs((double)uv_scale_v) < 1.0e-6) uv_scale_v = 1.0f;
	inv_u_scale = 1.0 / (double)uv_scale_u;
	inv_v_scale = 1.0 / (double)uv_scale_v;

	budget = (max_tris > 0) ? max_tris : COV_DEFAULT_MAX_TRIS;
	bridge_reserve = 0;
	if (part_role == SCENERY_COVENANT_PART_STORAGE)
		bridge_reserve = 650L;
	else if (part_role == SCENERY_COVENANT_PART_STORAGE_LARGE)
		bridge_reserve = 2600L;

	/* Pick largest uniform subdivision K within triangle & vertex budget */
	{
		int max_k = (part_role == SCENERY_COVENANT_PART_FIELD_SHELL) ? 5 : 4;
		int k_try;

		for (k_try = max_k; k_try >= 2; k_try--)
		{
			long est_t = in_tcount * (long)k_try * (long)k_try + bridge_reserve;
			long est_v = in_vcount + in_tcount * (long)(k_try * k_try) + bridge_reserve;

			if (est_t <= budget && est_v < COV_MAX_VERTS)
			{
				K = k_try;
				break;
			}
		}
	}

	if (!cov_subdivide_uniform(in_pos, in_uv, in_nrm, in_vcount, in_tris, in_tcount,
		uv_scale_u, uv_scale_v, K, &m))
	{
		return 0;
	}

	/* Measure input mesh winding sign relative to authored normals */
	for (t = 0; t < m.tcount; t++)
	{
		unsigned short i0 = m.tris[t * 3 + 0];
		unsigned short i1 = m.tris[t * 3 + 1];
		unsigned short i2 = m.tris[t * 3 + 2];
		double ax = m.pos[i1 * 3 + 0] - m.pos[i0 * 3 + 0];
		double ay = m.pos[i1 * 3 + 1] - m.pos[i0 * 3 + 1];
		double az = m.pos[i1 * 3 + 2] - m.pos[i0 * 3 + 2];
		double bx = m.pos[i2 * 3 + 0] - m.pos[i0 * 3 + 0];
		double by = m.pos[i2 * 3 + 1] - m.pos[i0 * 3 + 1];
		double bz = m.pos[i2 * 3 + 2] - m.pos[i0 * 3 + 2];
		double cx, cy, cz;
		double nx = m.nrm[i0 * 3 + 0] + m.nrm[i1 * 3 + 0] + m.nrm[i2 * 3 + 0];
		double ny = m.nrm[i0 * 3 + 1] + m.nrm[i1 * 3 + 1] + m.nrm[i2 * 3 + 1];
		double nz = m.nrm[i0 * 3 + 2] + m.nrm[i1 * 3 + 2] + m.nrm[i2 * 3 + 2];

		cov_cross3(ax, ay, az, bx, by, bz, &cx, &cy, &cz);
		mesh_winding_sign += cx * nx + cy * ny + cz * nz;
	}
	mesh_winding_sign = (mesh_winding_sign >= 0.0) ? 1.0 : -1.0;

	/* Weld coincident vertices so UV seams stay 100% watertight */
	if (!cov_build_weld_groups(m.pos, m.vcount, &v_to_w, &wcount))
	{
		cov_mesh_free(&m);
		return 0;
	}

	w_shift = (double *)calloc((size_t)wcount * 3UL, sizeof(double));
	w_nrm = (double *)calloc((size_t)wcount * 3UL, sizeof(double));
	w_pos = (double *)calloc((size_t)wcount * 3UL, sizeof(double));
	w_cnt = (long *)calloc((size_t)wcount, sizeof(long));
	orig_pos = (double *)malloc((size_t)m.vcount * 3UL * sizeof(double));
	orig_area = (double *)malloc((size_t)m.tcount * 3UL * sizeof(double));
	new_area = (double *)malloc((size_t)m.tcount * 3UL * sizeof(double));
	w_orig_n = (double *)calloc((size_t)wcount * 3UL, sizeof(double));
	w_new_n = (double *)calloc((size_t)wcount * 3UL, sizeof(double));
	if (!w_shift || !w_nrm || !w_pos || !w_cnt || !orig_pos ||
		!orig_area || !new_area || !w_orig_n || !w_new_n)
	{
		goto fail;
	}

	memcpy(orig_pos, m.pos, (size_t)m.vcount * 3UL * sizeof(double));

	/* Per-prop displacement parameters matching relief.py / cast_large.py / shape.py / build.py */
	switch (part_role)
	{
	case SCENERY_COVENANT_PART_STORAGE:
		disp_scale = 0.022;
		floor_z = 0.0001;
		backoff_min = 0.31;
		backoff_shrink = 0.56;
		backoff_iters = 40;
		normal_blend = 0.55;
		break;
	case SCENERY_COVENANT_PART_STORAGE_LARGE:
		disp_scale = 0.021;
		floor_z = 0.002;
		backoff_min = 0.48;
		backoff_shrink = 0.50;
		backoff_iters = 32;
		normal_blend = 0.66;
		break;
	case SCENERY_COVENANT_PART_UPLINK_CASING:
		disp_scale = 0.022;
		floor_z = 0.0001;
		backoff_min = 0.25;
		backoff_shrink = 0.50;
		backoff_iters = 25;
		normal_blend = 0.50;
		break;
	case SCENERY_COVENANT_PART_UPLINK_MAST:
		disp_scale = 0.013;
		floor_z = -1.0;
		backoff_min = 0.25;
		backoff_shrink = 0.50;
		backoff_iters = 25;
		normal_blend = 0.50;
		break;
	case SCENERY_COVENANT_PART_FIELD_ENGINE:
	case SCENERY_COVENANT_PART_FIELD_SHELL:
	default:
		disp_scale = 0.00215;
		floor_z = 0.0001;
		backoff_min = 0.39;
		backoff_shrink = 0.48;
		backoff_iters = 40;
		normal_blend = 0.55;
		break;
	}

	/* Accumulate per-weld averaged displacement along smooth normals */
	for (i = 0; i < m.vcount; i++)
	{
		long wg = v_to_w[i];
		double d = cov_sample_part_height(part_role, m.uv[i * 2 + 0], m.uv[i * 2 + 1]) * disp_scale;

		w_shift[wg * 3 + 0] += d * m.nrm[i * 3 + 0];
		w_shift[wg * 3 + 1] += d * m.nrm[i * 3 + 1];
		w_shift[wg * 3 + 2] += d * m.nrm[i * 3 + 2];
		w_nrm[wg * 3 + 0] += m.nrm[i * 3 + 0];
		w_nrm[wg * 3 + 1] += m.nrm[i * 3 + 1];
		w_nrm[wg * 3 + 2] += m.nrm[i * 3 + 2];
		w_pos[wg * 3 + 0] += m.pos[i * 3 + 0];
		w_pos[wg * 3 + 1] += m.pos[i * 3 + 1];
		w_pos[wg * 3 + 2] += m.pos[i * 3 + 2];
		w_cnt[wg]++;
	}
	for (w = 0; w < wcount; w++)
	{
		if (w_cnt[w] > 0)
		{
			double inv_c = 1.0 / (double)w_cnt[w];

			w_shift[w * 3 + 0] *= inv_c;
			w_shift[w * 3 + 1] *= inv_c;
			w_shift[w * 3 + 2] *= inv_c;
			w_pos[w * 3 + 0] *= inv_c;
			w_pos[w * 3 + 1] *= inv_c;
			w_pos[w * 3 + 2] *= inv_c;
			cov_unit3(&w_nrm[w * 3 + 0], &w_nrm[w * 3 + 1], &w_nrm[w * 3 + 2]);
		}
	}

	/* Large crate: inverse-edge-length weighted Laplacian edge-radiusing (cast_large.py lines 24-31) */
	if (part_role == SCENERY_COVENANT_PART_STORAGE_LARGE)
	{
		double *lap_num = (double *)calloc((size_t)wcount * 3UL, sizeof(double));
		double *lap_den = (double *)calloc((size_t)wcount, sizeof(double));

		if (lap_num && lap_den)
		{
			for (t = 0; t < m.tcount; t++)
			{
				long ws[3];
				int e;

				ws[0] = v_to_w[m.tris[t * 3 + 0]];
				ws[1] = v_to_w[m.tris[t * 3 + 1]];
				ws[2] = v_to_w[m.tris[t * 3 + 2]];
				for (e = 0; e < 3; e++)
				{
					long wa = ws[e];
					long wb = ws[(e + 1) % 3];
					double ex, ey, ez, elen, wt;

					if (wa == wb)
						continue;
					ex = w_pos[wb * 3 + 0] - w_pos[wa * 3 + 0];
					ey = w_pos[wb * 3 + 1] - w_pos[wa * 3 + 1];
					ez = w_pos[wb * 3 + 2] - w_pos[wa * 3 + 2];
					elen = sqrt(ex * ex + ey * ey + ez * ez);
					if (elen < 1.0e-5)
						elen = 1.0e-5;
					wt = 1.0 / elen;
					lap_num[wa * 3 + 0] += wt * w_pos[wb * 3 + 0];
					lap_num[wa * 3 + 1] += wt * w_pos[wb * 3 + 1];
					lap_num[wa * 3 + 2] += wt * w_pos[wb * 3 + 2];
					lap_den[wa] += wt;
					lap_num[wb * 3 + 0] += wt * w_pos[wa * 3 + 0];
					lap_num[wb * 3 + 1] += wt * w_pos[wa * 3 + 1];
					lap_num[wb * 3 + 2] += wt * w_pos[wa * 3 + 2];
					lap_den[wb] += wt;
				}
			}
			for (w = 0; w < wcount; w++)
			{
				if (lap_den[w] > 1.0e-9)
				{
					double lx = lap_num[w * 3 + 0] / lap_den[w] - w_pos[w * 3 + 0];
					double ly = lap_num[w * 3 + 1] / lap_den[w] - w_pos[w * 3 + 1];
					double lz = lap_num[w * 3 + 2] / lap_den[w] - w_pos[w * 3 + 2];
					double rad = cov_clamp(
						lx * w_nrm[w * 3 + 0] + ly * w_nrm[w * 3 + 1] + lz * w_nrm[w * 3 + 2],
						-0.0034, 0.0034) * 0.69;

					w_shift[w * 3 + 0] += w_nrm[w * 3 + 0] * rad;
					w_shift[w * 3 + 1] += w_nrm[w * 3 + 1] * rad;
					w_shift[w * 3 + 2] += w_nrm[w * 3 + 2] * rad;
				}
			}
		}
		cov_safe_free(lap_num);
		cov_safe_free(lap_den);
	}

	/* Pin floor contact vertices */
	if (floor_z >= 0.0)
	{
		for (w = 0; w < wcount; w++)
		{
			if (w_pos[w * 3 + 2] < floor_z)
			{
				if (part_role == SCENERY_COVENANT_PART_STORAGE_LARGE)
					w_shift[w * 3 + 2] = 0.0;
				else
				{
					w_shift[w * 3 + 0] = 0.0;
					w_shift[w * 3 + 1] = 0.0;
					w_shift[w * 3 + 2] = 0.0;
				}
			}
		}
	}

	/* Reference pre-displacement triangle area vectors */
	for (t = 0; t < m.tcount; t++)
	{
		unsigned short i0 = m.tris[t * 3 + 0];
		unsigned short i1 = m.tris[t * 3 + 1];
		unsigned short i2 = m.tris[t * 3 + 2];

		cov_cross3(
			orig_pos[i1 * 3 + 0] - orig_pos[i0 * 3 + 0],
			orig_pos[i1 * 3 + 1] - orig_pos[i0 * 3 + 1],
			orig_pos[i1 * 3 + 2] - orig_pos[i0 * 3 + 2],
			orig_pos[i2 * 3 + 0] - orig_pos[i0 * 3 + 0],
			orig_pos[i2 * 3 + 1] - orig_pos[i0 * 3 + 1],
			orig_pos[i2 * 3 + 2] - orig_pos[i0 * 3 + 2],
			&orig_area[t * 3 + 0], &orig_area[t * 3 + 1], &orig_area[t * 3 + 2]);
	}

	/* Iterative orientation-preserving triangle area backoff (zero folds!) */
	for (iter = 0; iter < backoff_iters; iter++)
	{
		int any_bad = 0;

		for (i = 0; i < m.vcount; i++)
		{
			long wg = v_to_w[i];

			m.pos[i * 3 + 0] = orig_pos[i * 3 + 0] + w_shift[wg * 3 + 0];
			m.pos[i * 3 + 1] = orig_pos[i * 3 + 1] + w_shift[wg * 3 + 1];
			m.pos[i * 3 + 2] = orig_pos[i * 3 + 2] + w_shift[wg * 3 + 2];
		}

		for (t = 0; t < m.tcount; t++)
		{
			unsigned short i0 = m.tris[t * 3 + 0];
			unsigned short i1 = m.tris[t * 3 + 1];
			unsigned short i2 = m.tris[t * 3 + 2];
			double oax = orig_area[t * 3 + 0];
			double oay = orig_area[t * 3 + 1];
			double oaz = orig_area[t * 3 + 2];
			double ref2 = oax * oax + oay * oay + oaz * oaz;
			double nax, nay, naz, d;

			cov_cross3(
				m.pos[i1 * 3 + 0] - m.pos[i0 * 3 + 0],
				m.pos[i1 * 3 + 1] - m.pos[i0 * 3 + 1],
				m.pos[i1 * 3 + 2] - m.pos[i0 * 3 + 2],
				m.pos[i2 * 3 + 0] - m.pos[i0 * 3 + 0],
				m.pos[i2 * 3 + 1] - m.pos[i0 * 3 + 1],
				m.pos[i2 * 3 + 2] - m.pos[i0 * 3 + 2],
				&nax, &nay, &naz);
			new_area[t * 3 + 0] = nax;
			new_area[t * 3 + 1] = nay;
			new_area[t * 3 + 2] = naz;
			if (ref2 <= COV_DEGEN_AREA_EPS * COV_DEGEN_AREA_EPS)
				continue;
			d = nax * oax + nay * oay + naz * oaz;
			if (d < backoff_min * ref2)
			{
				long w0 = v_to_w[i0];
				long w1 = v_to_w[i1];
				long w2 = v_to_w[i2];

				w_shift[w0 * 3 + 0] *= backoff_shrink;
				w_shift[w0 * 3 + 1] *= backoff_shrink;
				w_shift[w0 * 3 + 2] *= backoff_shrink;
				w_shift[w1 * 3 + 0] *= backoff_shrink;
				w_shift[w1 * 3 + 1] *= backoff_shrink;
				w_shift[w1 * 3 + 2] *= backoff_shrink;
				w_shift[w2 * 3 + 0] *= backoff_shrink;
				w_shift[w2 * 3 + 1] *= backoff_shrink;
				w_shift[w2 * 3 + 2] *= backoff_shrink;
				any_bad = 1;
			}
		}
		if (!any_bad)
			break;
	}

	/* Final positions + area-weighted smooth normal delta blending (preserves authored creases!) */
	for (i = 0; i < m.vcount; i++)
	{
		long wg = v_to_w[i];

		m.pos[i * 3 + 0] = orig_pos[i * 3 + 0] + w_shift[wg * 3 + 0];
		m.pos[i * 3 + 1] = orig_pos[i * 3 + 1] + w_shift[wg * 3 + 1];
		m.pos[i * 3 + 2] = orig_pos[i * 3 + 2] + w_shift[wg * 3 + 2];
	}
	for (t = 0; t < m.tcount; t++)
	{
		unsigned short i0 = m.tris[t * 3 + 0];
		unsigned short i1 = m.tris[t * 3 + 1];
		unsigned short i2 = m.tris[t * 3 + 2];
		double oax = orig_area[t * 3 + 0];
		double oay = orig_area[t * 3 + 1];
		double oaz = orig_area[t * 3 + 2];
		double nax, nay, naz;
		double an_x = m.nrm[i0 * 3 + 0] + m.nrm[i1 * 3 + 0] + m.nrm[i2 * 3 + 0];
		double an_y = m.nrm[i0 * 3 + 1] + m.nrm[i1 * 3 + 1] + m.nrm[i2 * 3 + 1];
		double an_z = m.nrm[i0 * 3 + 2] + m.nrm[i1 * 3 + 2] + m.nrm[i2 * 3 + 2];
		double sgn = ((oax * an_x + oay * an_y + oaz * an_z) >= 0.0) ? 1.0 : -1.0;
		long ws[3];
		int c;

		cov_cross3(
			m.pos[i1 * 3 + 0] - m.pos[i0 * 3 + 0],
			m.pos[i1 * 3 + 1] - m.pos[i0 * 3 + 1],
			m.pos[i1 * 3 + 2] - m.pos[i0 * 3 + 2],
			m.pos[i2 * 3 + 0] - m.pos[i0 * 3 + 0],
			m.pos[i2 * 3 + 1] - m.pos[i0 * 3 + 1],
			m.pos[i2 * 3 + 2] - m.pos[i0 * 3 + 2],
			&nax, &nay, &naz);

		ws[0] = v_to_w[i0];
		ws[1] = v_to_w[i1];
		ws[2] = v_to_w[i2];
		for (c = 0; c < 3; c++)
		{
			w_orig_n[ws[c] * 3 + 0] += oax * sgn;
			w_orig_n[ws[c] * 3 + 1] += oay * sgn;
			w_orig_n[ws[c] * 3 + 2] += oaz * sgn;
			w_new_n[ws[c] * 3 + 0] += nax * sgn;
			w_new_n[ws[c] * 3 + 1] += nay * sgn;
			w_new_n[ws[c] * 3 + 2] += naz * sgn;
		}
	}
	for (w = 0; w < wcount; w++)
	{
		cov_unit3(&w_orig_n[w * 3 + 0], &w_orig_n[w * 3 + 1], &w_orig_n[w * 3 + 2]);
		cov_unit3(&w_new_n[w * 3 + 0], &w_new_n[w * 3 + 1], &w_new_n[w * 3 + 2]);
	}
	for (i = 0; i < m.vcount; i++)
	{
		long wg = v_to_w[i];
		double nx = m.nrm[i * 3 + 0] + normal_blend * (w_new_n[wg * 3 + 0] - w_orig_n[wg * 3 + 0]);
		double ny = m.nrm[i * 3 + 1] + normal_blend * (w_new_n[wg * 3 + 1] - w_orig_n[wg * 3 + 1]);
		double nz = m.nrm[i * 3 + 2] + normal_blend * (w_new_n[wg * 3 + 2] - w_orig_n[wg * 3 + 2]);

		if (cov_unit3(&nx, &ny, &nz) > 0.0)
		{
			m.nrm[i * 3 + 0] = nx;
			m.nrm[i * 3 + 1] = ny;
			m.nrm[i * 3 + 2] = nz;
		}
	}

	/* R3 3D Lofted Bridge Inserts on storage crate & large storage crate */
	if (part_role == SCENERY_COVENANT_PART_STORAGE ||
		part_role == SCENERY_COVENANT_PART_STORAGE_LARGE)
	{
		cov_add_storage_bridge_inserts(&m, inv_u_scale, inv_v_scale, mesh_winding_sign);
	}

	/* Convert back to float outputs (removing uv_scale so Halo applies base_map scale once) */
	o_pos = (float *)malloc((size_t)m.vcount * 3UL * sizeof(float));
	o_nrm = (float *)malloc((size_t)m.vcount * 3UL * sizeof(float));
	o_uv = (float *)malloc((size_t)m.vcount * 2UL * sizeof(float));
	o_tris = (unsigned short *)malloc((size_t)m.tcount * 3UL * sizeof(unsigned short));
	if (out_src_vert)
		o_src = (long *)malloc((size_t)m.vcount * sizeof(long));
	if (!o_pos || !o_nrm || !o_uv || !o_tris || (out_src_vert && !o_src))
	{
		cov_safe_free(o_pos);
		cov_safe_free(o_nrm);
		cov_safe_free(o_uv);
		cov_safe_free(o_tris);
		cov_safe_free(o_src);
		goto fail;
	}

	for (i = 0; i < m.vcount; i++)
	{
		o_pos[i * 3 + 0] = (float)m.pos[i * 3 + 0];
		o_pos[i * 3 + 1] = (float)m.pos[i * 3 + 1];
		o_pos[i * 3 + 2] = (float)m.pos[i * 3 + 2];
		o_nrm[i * 3 + 0] = (float)m.nrm[i * 3 + 0];
		o_nrm[i * 3 + 1] = (float)m.nrm[i * 3 + 1];
		o_nrm[i * 3 + 2] = (float)m.nrm[i * 3 + 2];
		o_uv[i * 2 + 0] = (float)(m.uv[i * 2 + 0] * inv_u_scale);
		o_uv[i * 2 + 1] = (float)(m.uv[i * 2 + 1] * inv_v_scale);
		if (o_src)
			o_src[i] = m.src_vert[i];
	}
	memcpy(o_tris, m.tris, (size_t)m.tcount * 3UL * sizeof(unsigned short));

	*out_pos = o_pos;
	*out_nrm = o_nrm;
	*out_uv = o_uv;
	*out_vcount = m.vcount;
	*out_tris = o_tris;
	*out_tcount = m.tcount;
	if (out_src_vert)
		*out_src_vert = o_src;

	cov_safe_free(v_to_w);
	cov_safe_free(w_shift);
	cov_safe_free(w_nrm);
	cov_safe_free(w_pos);
	cov_safe_free(w_cnt);
	cov_safe_free(orig_pos);
	cov_safe_free(orig_area);
	cov_safe_free(new_area);
	cov_safe_free(w_orig_n);
	cov_safe_free(w_new_n);
	cov_mesh_free(&m);
	return 1;

fail:
	cov_safe_free(v_to_w);
	cov_safe_free(w_shift);
	cov_safe_free(w_nrm);
	cov_safe_free(w_pos);
	cov_safe_free(w_cnt);
	cov_safe_free(orig_pos);
	cov_safe_free(orig_area);
	cov_safe_free(new_area);
	cov_safe_free(w_orig_n);
	cov_safe_free(w_new_n);
	cov_mesh_free(&m);
	return 0;
}
