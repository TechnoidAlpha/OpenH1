/*
SCENERY_LAUNCHER.C

Exact double-precision C89 (gnu89) port of SPNKr Rocket Launcher R5 geometry
refinement (contour.py):
- Body part (SCENERY_LAUNCHER_PART_BODY, 1008 stock triangles):
  * Smooth 18-gon outer cylindrical shell arc lift + normal guide blending
  * Turned lip contours along both boundaries of the dark central band
  * Shallow rounded display inset aligned with the TEST LCD UV window
- Tubes part (SCENERY_LAUNCHER_PART_TUBES, 824 stock triangles):
  * Twin low-polygon barrel arcs (stock triangles [336..359] and [360..383])
    reprojected onto exact circular cylinders with radial normals
  * Rounded smooth normals on the narrow raised rotary drum rib lands
  * Softened bevel offset + azimuthal normal roll along rib-to-recess edges
- 7-step orientation-preserving triangle area backoff guaranteeing zero
  inverted or degenerate triangles, followed by Gram-Schmidt tangent/binormal
  re-orthogonalization preserving original handedness.
- Uses vendored musl math (halo_math.h) exclusively for transcendentals.
*/

#ifndef SCENERY_LAUNCHER_STANDALONE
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
#define halo_atan2(y, x) atan2(y, x)
#define halo_exp(x) exp(x)
#endif

#include "scenery_launcher.h"

#include <float.h>
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* ---------- constants */

#define LAUNCHER_PI 3.14159265358979323846
#define LAUNCHER_STOCK_BODY_TRIS 1008L
#define LAUNCHER_STOCK_TUBES_TRIS 824L

struct launcher_tri_range
{
	long lo;
	long hi;
};

/* Stock body base-triangle ranges for the visible cylindrical outer shell
 * and turned lips (matching contour.py::visible). */
static const struct launcher_tri_range g_body_visible_ranges[9] =
{
	{ 304L, 320L },
	{ 589L, 605L },
	{ 789L, 897L },
	{ 455L, 471L },
	{ 717L, 789L },
	{ 897L, 951L },
	{ 320L, 336L },
	{ 645L, 717L },
	{ 951L, 1005L }
};

/* 7-step orientation-preserving area backoff multipliers (contour.py:111). */
static const double g_backoff_muls[7] =
{
	1.0, 0.92, 0.82, 0.65, 0.5, 0.35, 0.2
};

/* ---------- small helpers */

static void launcher_safe_free(void *ptr)
{
	if (ptr)
		free(ptr);
}

static int launcher_is_finite(double v)
{
	return (v == v && v >= -DBL_MAX && v <= DBL_MAX);
}

static void launcher_fold_path(char const *src, char *dst, size_t dst_size)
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

/* Smooth Hermite ramp matching contour.py::ramp(a, b, x), supporting both
 * ascending (a < b) and descending (a > b) edges. */
static double launcher_ramp(double a, double b, double x)
{
	double t = (x - a) / (b - a);

	if (t <= 0.0)
		return 0.0;
	if (t >= 1.0)
		return 1.0;
	return t * t * (3.0 - 2.0 * t);
}

/* Python-compatible non-negative modulo in [0, m) for m > 0. */
static double launcher_pos_mod(double x, double m)
{
	double r = x - floor(x / m) * m;

	if (r < 0.0)
		r += m;
	else if (r >= m)
		r -= m;
	return r;
}

static double launcher_sign(double x)
{
	if (x > 0.0)
		return 1.0;
	if (x < 0.0)
		return -1.0;
	return 0.0;
}

static double launcher_unit3(double *vx, double *vy, double *vz)
{
	double len = sqrt((*vx) * (*vx) + (*vy) * (*vy) + (*vz) * (*vz));
	double denom = (len > 1.0e-10) ? len : 1.0e-10;
	double inv = 1.0 / denom;

	*vx *= inv;
	*vy *= inv;
	*vz *= inv;
	return len;
}

static void launcher_cross3(
	double ax, double ay, double az,
	double bx, double by, double bz,
	double *ox, double *oy, double *oz)
{
	*ox = ay * bz - az * by;
	*oy = az * bx - ax * bz;
	*oz = ax * by - ay * bx;
}

static int launcher_is_body_visible_tri(long orig_tri)
{
	size_t i;

	for (i = 0; i < sizeof(g_body_visible_ranges) / sizeof(g_body_visible_ranges[0]); i++)
	{
		if (orig_tri >= g_body_visible_ranges[i].lo && orig_tri < g_body_visible_ranges[i].hi)
			return 1;
	}
	return 0;
}

/* Verify input vertex bounds match stock weapons\rocket launcher\fp\fp
 * (in millimetres: body x in [-282.1, 35.3], tubes x in [-256.1, 164.0]). */
static int launcher_check_stock_bounds(
	struct model_vertex_uncompressed const *verts,
	long vcount,
	int part_role)
{
	double min_x = DBL_MAX, max_x = -DBL_MAX;
	double min_y = DBL_MAX, max_y = -DBL_MAX;
	double min_z = DBL_MAX, max_z = -DBL_MAX;
	long i;

	if (!verts || vcount < 3)
		return 0;

	for (i = 0; i < vcount; i++)
	{
		double x = (double)verts[i].position.x * 1000.0;
		double y = (double)verts[i].position.y * 1000.0;
		double z = (double)verts[i].position.z * 1000.0;

		if (!launcher_is_finite(x) || !launcher_is_finite(y) || !launcher_is_finite(z))
			return 0;
		if (x < min_x) min_x = x;
		if (x > max_x) max_x = x;
		if (y < min_y) min_y = y;
		if (y > max_y) max_y = y;
		if (z < min_z) min_z = z;
		if (z > max_z) max_z = z;
	}

	if (part_role == SCENERY_LAUNCHER_PART_BODY)
	{
		if (min_x < -310.0 || min_x > -250.0 || max_x < 10.0 || max_x > 65.0)
			return 0;
		if (min_y < -60.0 || max_y > 60.0 || min_z < 5.0 || max_z > 130.0)
			return 0;
		return 1;
	}
	if (part_role == SCENERY_LAUNCHER_PART_TUBES)
	{
		if (min_x < -285.0 || min_x > -225.0 || max_x < 135.0 || max_x > 195.0)
			return 0;
		if (min_y < -50.0 || max_y > 50.0 || min_z < 5.0 || max_z > 130.0)
			return 0;
		return 1;
	}
	return 0;
}

/* Gram-Schmidt re-orthogonalize tangent and binormal against the updated
 * normal, preserving the original TBN frame handedness. */
static void launcher_reorthogonalize_tbn(
	struct model_vertex_uncompressed *v,
	double old_nx, double old_ny, double old_nz)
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
	double cx, cy, cz;
	double hand, dot_nt, ot_x, ot_y, ot_z, ot_len;
	double ob_x, ob_y, ob_z, ob_len;

	if (launcher_unit3(&nx, &ny, &nz) <= 1.0e-6)
	{
		nx = 0.0;
		ny = 0.0;
		nz = 1.0;
	}

	launcher_cross3(old_nx, old_ny, old_nz, tx, ty, tz, &cx, &cy, &cz);
	hand = (cx * bx + cy * by + cz * bz < 0.0) ? -1.0 : 1.0;

	dot_nt = nx * tx + ny * ty + nz * tz;
	ot_x = tx - nx * dot_nt;
	ot_y = ty - ny * dot_nt;
	ot_z = tz - nz * dot_nt;
	ot_len = sqrt(ot_x * ot_x + ot_y * ot_y + ot_z * ot_z);
	if (ot_len <= 1.0e-6)
	{
		double rx = (fabs(nx) < 0.9) ? 1.0 : 0.0;
		double ry = (fabs(nx) < 0.9) ? 0.0 : 1.0;
		double rz = 0.0;

		launcher_cross3(nx, ny, nz, rx, ry, rz, &ot_x, &ot_y, &ot_z);
		if (launcher_unit3(&ot_x, &ot_y, &ot_z) <= 1.0e-6)
		{
			ot_x = 1.0;
			ot_y = 0.0;
			ot_z = 0.0;
		}
	}
	else
	{
		double inv = 1.0 / ot_len;

		ot_x *= inv;
		ot_y *= inv;
		ot_z *= inv;
	}

	launcher_cross3(nx, ny, nz, ot_x, ot_y, ot_z, &ob_x, &ob_y, &ob_z);
	ob_x *= hand;
	ob_y *= hand;
	ob_z *= hand;
	ob_len = sqrt(ob_x * ob_x + ob_y * ob_y + ob_z * ob_z);
	if (ob_len <= 1.0e-6)
	{
		ob_x = 0.0;
		ob_y = 1.0;
		ob_z = 0.0;
	}
	else
	{
		double inv = 1.0 / ob_len;

		ob_x *= inv;
		ob_y *= inv;
		ob_z *= inv;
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

/* ---------- public code */

int scenery_launcher_r5_enabled(void)
{
	char const *env = getenv("HALO_FP_LAUNCHER_R5");

	if (env && strcmp(env, "0") == 0)
		return 0;
	return 1;
}

int scenery_launcher_is_fp_model(char const *model_name)
{
	char folded[256];

	if (!model_name || !model_name[0])
		return 0;
	launcher_fold_path(model_name, folded, sizeof(folded));
	return (strcmp(folded, "weapons/rocket launcher/fp/fp") == 0) ? 1 : 0;
}

int scenery_launcher_classify_shader(char const *shader_name)
{
	char folded[256];

	if (!shader_name || !shader_name[0])
		return SCENERY_LAUNCHER_PART_NONE;
	launcher_fold_path(shader_name, folded, sizeof(folded));
	if (strcmp(folded, "weapons/rocket launcher/shaders/rocket launcher body") == 0)
		return SCENERY_LAUNCHER_PART_BODY;
	if (strcmp(folded, "weapons/rocket launcher/shaders/rocket launcher tubes") == 0)
		return SCENERY_LAUNCHER_PART_TUBES;
	return SCENERY_LAUNCHER_PART_NONE;
}

long scenery_launcher_refine_part(
	struct model_vertex_uncompressed *verts,
	long vcount,
	unsigned short const *tris,
	long tcount,
	long const *tri_orig,
	long orig_tcount,
	int part_role)
{
	unsigned char *vtag = NULL;
	double *orig_p = NULL;
	double *offset = NULL;
	double *new_n = NULL;
	double *before_area = NULL;
	float *cand_pos = NULL;
	double cos_pi_18;
	double chosen_mul = 0.0;
	long i, t, m;
	long modified = 0;

	if (!scenery_launcher_r5_enabled())
		return 0;
	if (!verts || vcount < 3 || !tris || tcount <= 0)
		return 0;
	if (part_role == SCENERY_LAUNCHER_PART_BODY)
	{
		if (orig_tcount != LAUNCHER_STOCK_BODY_TRIS)
			return 0;
	}
	else if (part_role == SCENERY_LAUNCHER_PART_TUBES)
	{
		if (orig_tcount != LAUNCHER_STOCK_TUBES_TRIS)
			return 0;
	}
	else
	{
		return 0;
	}

	if (!launcher_check_stock_bounds(verts, vcount, part_role))
		return 0;

	vtag = (unsigned char *)calloc((size_t)vcount, sizeof(unsigned char));
	orig_p = (double *)malloc((size_t)vcount * 3UL * sizeof(double));
	offset = (double *)calloc((size_t)vcount * 3UL, sizeof(double));
	new_n = (double *)malloc((size_t)vcount * 3UL * sizeof(double));
	before_area = (double *)malloc((size_t)tcount * 3UL * sizeof(double));
	cand_pos = (float *)malloc((size_t)vcount * 3UL * sizeof(float));
	if (!vtag || !orig_p || !offset || !new_n || !before_area || !cand_pos)
		goto cleanup;

	/* Tag per-vertex membership from original stock triangle indices. */
	for (t = 0; t < tcount; t++)
	{
		unsigned short i0 = tris[t * 3 + 0];
		unsigned short i1 = tris[t * 3 + 1];
		unsigned short i2 = tris[t * 3 + 2];
		long ot = tri_orig ? tri_orig[t] : t;

		if ((long)i0 >= vcount || (long)i1 >= vcount || (long)i2 >= vcount)
			goto cleanup;

		if (part_role == SCENERY_LAUNCHER_PART_BODY)
		{
			if (launcher_is_body_visible_tri(ot))
			{
				vtag[i0] = 1;
				vtag[i1] = 1;
				vtag[i2] = 1;
			}
		}
		else
		{
			if (ot >= 336L && ot < 360L)
			{
				vtag[i0] = 1;
				vtag[i1] = 1;
				vtag[i2] = 1;
			}
			else if (ot >= 360L && ot < 384L)
			{
				vtag[i0] = 2;
				vtag[i1] = 2;
				vtag[i2] = 2;
			}
		}
	}

	cos_pi_18 = halo_cos(LAUNCHER_PI / 18.0);

	/* Compute contour offsets and smooth/rolled normals per vertex (in mm). */
	for (i = 0; i < vcount; i++)
	{
		double x = (double)verts[i].position.x * 1000.0;
		double y = (double)verts[i].position.y * 1000.0;
		double z = (double)verts[i].position.z * 1000.0;
		double nx = (double)verts[i].normal.i;
		double ny = (double)verts[i].normal.j;
		double nz = (double)verts[i].normal.k;
		double ox = 0.0, oy = 0.0, oz = 0.0;
		double nnx, nny, nnz;
		double dz = z - 62.43;
		double r = sqrt(y * y + dz * dz);
		double a = halo_atan2(dz, y);
		double gy = halo_cos(a);
		double gz = halo_sin(a);

		orig_p[i * 3 + 0] = x;
		orig_p[i * 3 + 1] = y;
		orig_p[i * 3 + 2] = z;

		launcher_unit3(&nx, &ny, &nz);
		nnx = nx;
		nny = ny;
		nnz = nz;

		if (part_role == SCENERY_LAUNCHER_PART_BODY)
		{
			double vis = (vtag[i] != 0) ? 1.0 : 0.0;
			double strength, outer, theta, dr, dot_gn, weight;
			double gx, ggy, ggz;
			double dist, direction, support, t_roll, roll;

			/* Continuous over UV/texture boundaries, fading to stock at joins. */
			strength =
				launcher_ramp(26.7, 28.6, r)
				* launcher_ramp(31.0, 29.1, r)
				* launcher_ramp(-41.8, -45.14, x)
				* launcher_ramp(-104.0, -99.0, x);
			strength +=
				launcher_ramp(26.0, 28.5, r)
				* launcher_ramp(30.4, 29.1, r)
				* launcher_ramp(-238.0, -233.0, x)
				* launcher_ramp(-181.0, -187.0, x);
			strength *= vis;

			outer = launcher_ramp(23.5, 27.4, r)
				* launcher_ramp(30.4, 29.1, r)
				* launcher_ramp(9.0, 17.0, fabs(y));
			outer *= (launcher_ramp(-41.8, -45.14, x) + launcher_ramp(-23.1, -20.0, x)) * vis;
			if (outer > strength)
				strength = outer;

			theta = launcher_pos_mod(a + LAUNCHER_PI, LAUNCHER_PI / 9.0) - LAUNCHER_PI / 18.0;
			dr = r * (halo_cos(theta) / cos_pi_18 - 1.0);
			oy += gy * (dr * strength);
			oz += gz * (dr * strength);

			dot_gn = gy * ny + gz * nz;
			weight = launcher_ramp(0.71, 0.95, dot_gn) * strength;
			gx = nx * 0.60;
			ggy = gy;
			ggz = gz;
			launcher_unit3(&gx, &ggy, &ggz);
			nnx = nx + weight * (gx - nx);
			nny = ny + weight * (ggy - ny);
			nnz = nz + weight * (ggz - nz);
			launcher_unit3(&nnx, &nny, &nnz);

			/* Resolve the two turned lips at the boundary of the dark band. */
			dist = (x < -32.0) ? (-45.13 - x) : (x + 19.77);
			direction = (x < -32.0) ? 1.0 : -1.0;
			support = vis * launcher_ramp(25.5, 27.4, r) * launcher_ramp(30.0, 29.0, r);
			support *= launcher_ramp(-3.25, -2.1, dist) * launcher_ramp(1.2, 0.0, dist);
			t_roll = (dist + 1.55) / 1.23;
			roll = halo_exp(-(t_roll * t_roll));
			oy -= gy * (0.31 * support * roll);
			oz -= gz * (0.31 * support * roll);
			nnx += direction * support * 0.38 * (dist + 1.55) * roll;
			launcher_unit3(&nnx, &nny, &nnz);

			/* Shallow, rounded inset following the existing display UV. */
			if (x > -14.6 && x < -7.8 && z > 34.39 && z < 39.35 && y > 25.4)
			{
				double u512 = (double)verts[i].texcoord.x * 512.0;
				double v512 = (double)verts[i].texcoord.y * 512.0;
				double qx = fabs(u512 - 354.5) - 12.0;
				double qy = fabs(v512 - 488.5) - 8.8;
				double qmax = (qx > qy) ? qx : qy;
				double cx = (qx > 0.0) ? qx : 0.0;
				double cy = (qy > 0.0) ? qy : 0.0;
				double d = ((qmax < 0.0) ? qmax : 0.0) + sqrt(cx * cx + cy * cy) - 2.6;

				oy -= 0.083 * launcher_ramp(2.0, -2.0, d);
			}
		}
		else
		{
			double rib, weight, section, phase, bevel, sgn_p;
			double along_y, along_z;

			/* Reproject both low-polygon barrel arcs to circles fit to source. */
			if (vtag[i] == 1 || vtag[i] == 2)
			{
				double cy = (vtag[i] == 1) ? -13.40450 : 13.24836;
				double cz = (vtag[i] == 1) ? 63.61134 : 60.81002;
				double fwd = (x + 256.04583) / 420.0;
				double ax_y = cy + 0.14576 * fwd;
				double ax_z = cz - 0.01505 * fwd;
				double rx = 0.0;
				double ry = y - ax_y;
				double rz = z - ax_z;

				launcher_unit3(&rx, &ry, &rz);
				ox = 0.0;
				oy = ax_y + ry * 13.23377 - y;
				oz = ax_z + rz * 13.23377 - z;
				nnx = rx;
				nny = ry;
				nnz = rz;
			}

			/* Adjacent to the end facets, round the narrow raised lands only. */
			rib = (x < -23.0 && x > -41.85 && r > 28.38 && z < 92.0) ? 1.0 : 0.0;
			weight = rib * launcher_ramp(0.77, 0.94, ny * gy + nz * gz);
			if (weight > 0.0)
			{
				nnx = nnx + weight * (0.0 - nnx) * 0.78;
				nny = nny + weight * (gy - nny) * 0.78;
				nnz = nnz + weight * (gz - nnz) * 0.78;
				launcher_unit3(&nnx, &nny, &nnz);
			}

			/* Soften the razor transition between each land and the recess. */
			section = launcher_ramp(-41.78, -40.4, x) * launcher_ramp(-23.14, -24.55, x);
			section *= launcher_ramp(27.5, 28.55, r) * launcher_ramp(29.1, 28.7, r);
			phase = launcher_pos_mod(a, LAUNCHER_PI / 18.0) - LAUNCHER_PI / 36.0;
			bevel = launcher_ramp(0.016, 0.041, fabs(phase)) * section;
			if (bevel > 0.0)
			{
				oy -= gy * (0.105 * bevel);
				oz -= gz * (0.105 * bevel);
				along_y = -gz;
				along_z = gy;
				sgn_p = launcher_sign(phase);
				nny += 0.23 * sgn_p * bevel * along_y;
				nnz += 0.23 * sgn_p * bevel * along_z;
				launcher_unit3(&nnx, &nny, &nnz);
			}
		}

		offset[i * 3 + 0] = ox;
		offset[i * 3 + 1] = oy;
		offset[i * 3 + 2] = oz;
		new_n[i * 3 + 0] = nnx;
		new_n[i * 3 + 1] = nny;
		new_n[i * 3 + 2] = nnz;
	}

	/* Compute original triangle area vectors before displacement. */
	for (t = 0; t < tcount; t++)
	{
		unsigned short ia = tris[t * 3 + 0];
		unsigned short ib = tris[t * 3 + 1];
		unsigned short ic = tris[t * 3 + 2];
		double e1x = orig_p[ib * 3 + 0] - orig_p[ia * 3 + 0];
		double e1y = orig_p[ib * 3 + 1] - orig_p[ia * 3 + 1];
		double e1z = orig_p[ib * 3 + 2] - orig_p[ia * 3 + 2];
		double e2x = orig_p[ic * 3 + 0] - orig_p[ia * 3 + 0];
		double e2y = orig_p[ic * 3 + 1] - orig_p[ia * 3 + 1];
		double e2z = orig_p[ic * 3 + 2] - orig_p[ia * 3 + 2];

		launcher_cross3(e1x, e1y, e1z, e2x, e2y, e2z,
			&before_area[t * 3 + 0],
			&before_area[t * 3 + 1],
			&before_area[t * 3 + 2]);
	}

	/* Back off displacement scale if any triangle orientation flips or collapses. */
	for (m = 0; m < (long)(sizeof(g_backoff_muls) / sizeof(g_backoff_muls[0])); m++)
	{
		double mul = g_backoff_muls[m];
		int all_ok = 1;

		for (i = 0; i < vcount; i++)
		{
			cand_pos[i * 3 + 0] = (float)((orig_p[i * 3 + 0] + mul * offset[i * 3 + 0]) * 0.001);
			cand_pos[i * 3 + 1] = (float)((orig_p[i * 3 + 1] + mul * offset[i * 3 + 1]) * 0.001);
			cand_pos[i * 3 + 2] = (float)((orig_p[i * 3 + 2] + mul * offset[i * 3 + 2]) * 0.001);
		}

		for (t = 0; t < tcount; t++)
		{
			unsigned short ia = tris[t * 3 + 0];
			unsigned short ib = tris[t * 3 + 1];
			unsigned short ic = tris[t * 3 + 2];
			double ax = (double)cand_pos[ia * 3 + 0] * 1000.0;
			double ay = (double)cand_pos[ia * 3 + 1] * 1000.0;
			double az = (double)cand_pos[ia * 3 + 2] * 1000.0;
			double e1x = (double)cand_pos[ib * 3 + 0] * 1000.0 - ax;
			double e1y = (double)cand_pos[ib * 3 + 1] * 1000.0 - ay;
			double e1z = (double)cand_pos[ib * 3 + 2] * 1000.0 - az;
			double e2x = (double)cand_pos[ic * 3 + 0] * 1000.0 - ax;
			double e2y = (double)cand_pos[ic * 3 + 1] * 1000.0 - ay;
			double e2z = (double)cand_pos[ic * 3 + 2] * 1000.0 - az;
			double cx, cy, cz;
			double bx = before_area[t * 3 + 0];
			double by = before_area[t * 3 + 1];
			double bz = before_area[t * 3 + 2];
			double b2 = bx * bx + by * by + bz * bz;
			double dot_ab;

			launcher_cross3(e1x, e1y, e1z, e2x, e2y, e2z, &cx, &cy, &cz);
			dot_ab = cx * bx + cy * by + cz * bz;
			if (dot_ab < 0.15 * b2)
			{
				all_ok = 0;
				break;
			}
		}

		if (all_ok)
		{
			chosen_mul = mul;
			break;
		}
	}

	/* Commit accepted positions, updated normals, and re-orthogonalized TBN. */
	for (i = 0; i < vcount; i++)
	{
		double old_nx = (double)verts[i].normal.i;
		double old_ny = (double)verts[i].normal.j;
		double old_nz = (double)verts[i].normal.k;
		double nnx = new_n[i * 3 + 0];
		double nny = new_n[i * 3 + 1];
		double nnz = new_n[i * 3 + 2];
		double off2 = offset[i * 3 + 0] * offset[i * 3 + 0]
			+ offset[i * 3 + 1] * offset[i * 3 + 1]
			+ offset[i * 3 + 2] * offset[i * 3 + 2];
		double dn2 = (nnx - old_nx) * (nnx - old_nx)
			+ (nny - old_ny) * (nny - old_ny)
			+ (nnz - old_nz) * (nnz - old_nz);
		int pos_changed = (chosen_mul > 0.0 && off2 > 1.0e-12);
		int nrm_changed = (dn2 > 1.0e-10);

		if (pos_changed)
		{
			verts[i].position.x = (real)cand_pos[i * 3 + 0];
			verts[i].position.y = (real)cand_pos[i * 3 + 1];
			verts[i].position.z = (real)cand_pos[i * 3 + 2];
		}

		if (nrm_changed)
		{
			verts[i].normal.i = (real)nnx;
			verts[i].normal.j = (real)nny;
			verts[i].normal.k = (real)nnz;
			launcher_reorthogonalize_tbn(&verts[i], old_nx, old_ny, old_nz);
		}

		if (pos_changed || nrm_changed)
			modified++;
	}

cleanup:
	launcher_safe_free(cand_pos);
	launcher_safe_free(before_area);
	launcher_safe_free(new_n);
	launcher_safe_free(offset);
	launcher_safe_free(orig_p);
	launcher_safe_free(vtag);
	return modified;
}
