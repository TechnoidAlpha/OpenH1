/*
SCENERY_WARTHOG.C

Strict C89 (gnu89) double-precision port of Astra's Warthog R8 geometry study
(study08/r8/shape.py + study08/cabin.py):
1. Conforming feature-adaptive Red-Green edge-bisection tessellation of the
   Warthog hull's two door-step / side-molding charts (real-time LOD budget:
   <= 16,000 tris for LOD 4, <= 8,500 tris for LOD 3; zero T-junctions across
   step/non-step boundaries; strict uint16 vertex cap).
2. Exact R8 signed relief displacement (warthog_step_relief):
   - Side molding top lip & raised bead
   - Recessed angled inlay panel, double seams, and vertical end splits
   - Rounded step tread pocket with individual anti-slip ribs
   - Six narrow vertical drain depressions
   - Nine recessed circular fastener sockets with raised rims
   - Side panel stamps (large plate + paired recessed squares)
   - Spatial position welding (1e-5 quantization matching shape.py round(5)),
     chart-boundary conflict rejection (> 0.00004), 32-step area-preserving
     backoff (dot(a,b) < 0.35*dot(a,a) -> * 0.52), and area-weighted
     normal-delta smoothing.
3. Steering wheel circular torus reprojection (study08/cabin.py), turning the
   faceted 12-gon wheel grip into a smooth circular torus while keeping all
   node-6 steering animation weights and UVs intact.
4. Gram-Schmidt tangent/binormal re-orthogonalization preserving handedness.

Uses vendored musl math (halo_math.h) exclusively for transcendentals.
*/

#ifndef SCENERY_WARTHOG_STANDALONE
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

#include "scenery_warthog.h"

#include <float.h>
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* ---------- constants */

enum
{
	WH_LOD4_MAX_TRIS = 16000,
	WH_LOD3_MAX_TRIS = 8500,
	WH_MAX_VERTS = 44000,
	WH_LOD4_MAX_PASSES = 6,
	WH_LOD3_MAX_PASSES = 4,
	WH_BACKOFF_ITERS = 32
};

/* 9 circular fastener sockets (shape.py line 25) */
static const double g_wh_sockets[9][2] =
{
	{ 319.6, 413.0 },
	{ 328.0, 413.0 },
	{ 266.0, 426.5 },
	{ 305.5, 426.5 },
	{ 346.5, 426.5 },
	{ 208.5, 409.5 },
	{ 226.5, 409.5 },
	{ 382.0, 407.5 },
	{ 403.0, 407.5 }
};

/* 3 panel stamps + 6 vertical drain depressions (shape.py line 29) */
static const double g_wh_rects[9][5] =
{
	{ 207.00, 394.5, 10.0, 5.70, 1.70 },
	{ 261.70, 416.6,  3.0, 2.47, 0.68 },
	{ 271.60, 416.6,  3.0, 2.47, 0.68 },
	{ 248.46, 445.7, 1.38, 2.80, 0.80 },
	{ 253.38, 445.7, 1.38, 2.80, 0.80 },
	{ 258.30, 445.7, 1.38, 2.80, 0.80 },
	{ 263.22, 445.7, 1.38, 2.80, 0.80 },
	{ 268.14, 445.7, 1.38, 2.80, 0.80 },
	{ 273.06, 445.7, 1.38, 2.80, 0.80 }
};

/* ---------- small math & string helpers */

static void wh_safe_free(void *ptr)
{
	if (ptr)
		free(ptr);
}

static int wh_is_finite(double v)
{
	return (v == v && v >= -DBL_MAX && v <= DBL_MAX);
}

static void wh_fold_path(char const *src, char *dst, size_t dst_size)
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

static double wh_smooth(double a, double b, double x)
{
	double t = (x - a) / (b - a);

	if (t <= 0.0)
		return 0.0;
	if (t >= 1.0)
		return 1.0;
	return t * t * (3.0 - 2.0 * t);
}

static double wh_pos_mod(double x, double m)
{
	double r = x - floor(x / m) * m;

	if (r < 0.0)
		r += m;
	else if (r >= m)
		r -= m;
	return r;
}

static double wh_hypot2(double a, double b)
{
	return sqrt(a * a + b * b);
}

static double wh_unit3(double *vx, double *vy, double *vz)
{
	double len = sqrt((*vx) * (*vx) + (*vy) * (*vy) + (*vz) * (*vz));
	double denom = (len > 1.0e-14) ? len : 1.0e-14;
	double inv = 1.0 / denom;

	*vx *= inv;
	*vy *= inv;
	*vz *= inv;
	return len;
}

static void wh_cross3(
	double ax, double ay, double az,
	double bx, double by, double bz,
	double *ox, double *oy, double *oz)
{
	*ox = ay * bz - az * by;
	*oy = az * bx - ax * bz;
	*oz = ax * by - ay * bx;
}

static double wh_tri_area(
	struct model_vertex_uncompressed const *verts,
	unsigned short i0, unsigned short i1, unsigned short i2,
	double *ax, double *ay, double *az)
{
	double e1x = (double)verts[i1].position.x - (double)verts[i0].position.x;
	double e1y = (double)verts[i1].position.y - (double)verts[i0].position.y;
	double e1z = (double)verts[i1].position.z - (double)verts[i0].position.z;
	double e2x = (double)verts[i2].position.x - (double)verts[i0].position.x;
	double e2y = (double)verts[i2].position.y - (double)verts[i0].position.y;
	double e2z = (double)verts[i2].position.z - (double)verts[i0].position.z;

	wh_cross3(e1x, e1y, e1z, e2x, e2y, e2z, ax, ay, az);
	return (*ax) * (*ax) + (*ay) * (*ay) + (*az) * (*az);
}

static double wh_atlas_coord(double uv_val)
{
	return wh_pos_mod(uv_val, 1.0) * 512.0;
}

/* ---------- public classification & env gate */

int scenery_warthog_r8_geo_enabled(void)
{
	char const *env = getenv("HALO_WARTHOG_R8_GEO");

	return !(env && strcmp(env, "0") == 0);
}

int scenery_warthog_is_model(char const *model_name)
{
	char folded[256];

	if (!model_name || !model_name[0])
		return 0;
	wh_fold_path(model_name, folded, sizeof(folded));
	return (strncmp(folded, "vehicles/warthog/", 17) == 0 ||
		strncmp(folded, "vehicles/rwarthog/", 18) == 0);
}

int scenery_warthog_is_hull_shader(char const *shader_name)
{
	char folded[256];

	if (!shader_name || !shader_name[0])
		return 0;
	wh_fold_path(shader_name, folded, sizeof(folded));
	return (strcmp(folded, "vehicles/warthog/shaders/warthog hull") == 0 ||
		strcmp(folded, "vehicles/rwarthog/shaders/warthog hull") == 0 ||
		(strstr(folded, "warthog") != NULL && strstr(folded, "hull") != NULL));
}

/* ---------- R8 door-step relief function (exact port of shape.py::relief) */

static double wh_top_interp(double u)
{
	if (u <= 231.0)
		return 406.0;
	if (u < 258.0)
		return 406.0 + (423.0 - 406.0) * ((u - 231.0) / (258.0 - 231.0));
	if (u <= 354.0)
		return 423.0;
	if (u < 378.0)
		return 423.0 + (403.0 - 423.0) * ((u - 354.0) / (378.0 - 354.0));
	return 403.0;
}

static double wh_step_relief(double u, double y)
{
	double top, rim, d, q, r, well, t;
	double max_u_hi, max_u_lo, e1, e2, e3, e4, e5, rib_phase;
	double fade;
	int i;

	top = wh_top_interp(u);
	rim = y - top;
	max_u_hi = (u > 372.0) ? (u - 372.0) : 0.0;
	max_u_lo = (244.0 > u) ? (244.0 - u) : 0.0;
	d = y - 437.7 + 0.718 * max_u_hi + 0.619 * max_u_lo;

	q = fabs(u - 307.7) - 57.58;
	if (q < 0.0)
		q = 0.0;
	r = fabs(y - 460.1) - 1.50;
	if (r < 0.0)
		r = 0.0;
	well = wh_hypot2(q, r) - 2.42;

	e1 = (rim - 1.4) / 0.68;
	e2 = d / 0.61;
	e3 = (d - 14.65) / 0.56;
	e4 = (fabs(u - 307.65) - 64.0) / 0.59;
	e5 = (well - 0.18) / 0.71;

	t = 0.0028 * wh_smooth(-0.45, 1.0, rim) + 0.0015 * halo_exp(-(e1 * e1));
	t -= 0.0026 * wh_smooth(-0.6, 0.6, d) * wh_smooth(15.2, 14.0, d);
	t -= 0.0018 * halo_exp(-(e2 * e2)) + 0.0015 * halo_exp(-(e3 * e3));
	t -= 0.0013 * halo_exp(-(e4 * e4)) * wh_smooth(0.1, 1.0, d);
	t += 0.00165 * halo_exp(-(e5 * e5));
	t -= 0.0057 * wh_smooth(0.18, -1.07, well);
	rib_phase = fabs(wh_pos_mod(u * 0.362, 1.0) - 0.5);
	t += 0.00265 * wh_smooth(-0.5, -1.5, well) * wh_smooth(0.26, 0.06, rib_phase);

	for (i = 0; i < 9; i++)
	{
		double rr = wh_hypot2(u - g_wh_sockets[i][0], y - g_wh_sockets[i][1]);
		double er = (rr - 1.34) / 0.35;

		t += 0.00072 * halo_exp(-(er * er)) - 0.00215 * wh_smooth(1.29, 0.59, rr);
	}

	fade = wh_smooth(203.0, 218.0, u) * wh_smooth(410.0, 395.0, u)
		* wh_smooth(401.0, 406.0, y) * wh_smooth(470.0, 465.5, y);
	t *= fade;

	for (i = 0; i < 9; i++)
	{
		double cx = g_wh_rects[i][0];
		double cy = g_wh_rects[i][1];
		double hw = g_wh_rects[i][2];
		double hh = g_wh_rects[i][3];
		double rad = g_wh_rects[i][4];
		double x0 = fabs(u - cx) - hw + rad;
		double y0 = fabs(y - cy) - hh + rad;
		double cx0 = (x0 > 0.0) ? x0 : 0.0;
		double cy0 = (y0 > 0.0) ? y0 : 0.0;
		double max_xy = (x0 > y0) ? x0 : y0;
		double min_neg = (max_xy < 0.0) ? max_xy : 0.0;
		double dist = wh_hypot2(cx0, cy0) + min_neg - rad;
		double depth = (cy > 440.0) ? 0.0029 : 0.00118;
		double ed = (dist + 0.12) / 0.38;

		t -= wh_smooth(0.48, -0.55, dist) * depth + 0.00073 * halo_exp(-(ed * ed));
	}

	return t;
}

/* ---------- Spatial position welding (1e-5 quantization matching shape.py round(5)) */

struct wh_pos_key
{
	long qx;
	long qy;
	long qz;
};

struct wh_weld_slot
{
	struct wh_pos_key key;
	long weld_id;
};

static unsigned long wh_hash_pos(struct wh_pos_key k)
{
	unsigned long h = (unsigned long)k.qx * 73856093UL
		^ (unsigned long)k.qy * 19349663UL
		^ (unsigned long)k.qz * 83492791UL;

	h ^= h >> 16;
	h *= 0x85ebca6bUL;
	h ^= h >> 13;
	return h;
}

static long wh_build_welds(
	struct model_vertex_uncompressed const *verts,
	long vcount,
	long *out_vert_weld)
{
	unsigned long table_size = 64;
	unsigned long mask;
	struct wh_weld_slot *table;
	long weld_count = 0;
	long i;

	while (table_size < (unsigned long)vcount * 4UL)
		table_size <<= 1;
	mask = table_size - 1UL;
	table = (struct wh_weld_slot *)malloc((size_t)table_size * sizeof(*table));
	if (!table)
		return -1;

	for (i = 0; i < (long)table_size; i++)
		table[i].weld_id = -1;

	for (i = 0; i < vcount; i++)
	{
		struct wh_pos_key key;
		unsigned long slot;

		key.qx = (long)floor((double)verts[i].position.x * 100000.0 + 0.5);
		key.qy = (long)floor((double)verts[i].position.y * 100000.0 + 0.5);
		key.qz = (long)floor((double)verts[i].position.z * 100000.0 + 0.5);
		slot = wh_hash_pos(key) & mask;

		for (;;)
		{
			if (table[slot].weld_id < 0)
			{
				table[slot].key = key;
				table[slot].weld_id = weld_count;
				out_vert_weld[i] = weld_count;
				weld_count++;
				break;
			}
			if (table[slot].key.qx == key.qx &&
				table[slot].key.qy == key.qy &&
				table[slot].key.qz == key.qz)
			{
				out_vert_weld[i] = table[slot].weld_id;
				break;
			}
			slot = (slot + 1UL) & mask;
		}
	}

	wh_safe_free(table);
	return weld_count;
}

/* ---------- Vertex interpolation (preserving 2-bone skinning weights) */

static void wh_lerp_vertex(
	struct model_vertex_uncompressed const *a,
	struct model_vertex_uncompressed const *b,
	struct model_vertex_uncompressed *out)
{
	double nx, ny, nz, tx, ty, tz, bx, by, bz;
	short nodes[4];
	real weights[4];
	int n_unique = 0;
	int i, j;

	out->position.x = 0.5f * (a->position.x + b->position.x);
	out->position.y = 0.5f * (a->position.y + b->position.y);
	out->position.z = 0.5f * (a->position.z + b->position.z);

	nx = 0.5 * ((double)a->normal.i + (double)b->normal.i);
	ny = 0.5 * ((double)a->normal.j + (double)b->normal.j);
	nz = 0.5 * ((double)a->normal.k + (double)b->normal.k);
	if (wh_unit3(&nx, &ny, &nz) < 1.0e-8)
	{
		nx = (double)a->normal.i;
		ny = (double)a->normal.j;
		nz = (double)a->normal.k;
	}
	out->normal.i = (real)nx;
	out->normal.j = (real)ny;
	out->normal.k = (real)nz;

	tx = 0.5 * ((double)a->tangent.i + (double)b->tangent.i);
	ty = 0.5 * ((double)a->tangent.j + (double)b->tangent.j);
	tz = 0.5 * ((double)a->tangent.k + (double)b->tangent.k);
	if (wh_unit3(&tx, &ty, &tz) < 1.0e-8)
	{
		tx = (double)a->tangent.i;
		ty = (double)a->tangent.j;
		tz = (double)a->tangent.k;
	}
	out->tangent.i = (real)tx;
	out->tangent.j = (real)ty;
	out->tangent.k = (real)tz;

	bx = 0.5 * ((double)a->binormal.i + (double)b->binormal.i);
	by = 0.5 * ((double)a->binormal.j + (double)b->binormal.j);
	bz = 0.5 * ((double)a->binormal.k + (double)b->binormal.k);
	if (wh_unit3(&bx, &by, &bz) < 1.0e-8)
	{
		bx = (double)a->binormal.i;
		by = (double)a->binormal.j;
		bz = (double)a->binormal.k;
	}
	out->binormal.i = (real)bx;
	out->binormal.j = (real)by;
	out->binormal.k = (real)bz;

	out->texcoord.x = 0.5f * (a->texcoord.x + b->texcoord.x);
	out->texcoord.y = 0.5f * (a->texcoord.y + b->texcoord.y);

	/* Merge up to 4 bone influences, keep top 2, renormalize to sum = 1 */
	{
		short raw_n[4];
		real raw_w[4];

		raw_n[0] = a->nodes[0];
		raw_w[0] = 0.5f * a->node_weights[0];
		raw_n[1] = a->nodes[1];
		raw_w[1] = 0.5f * a->node_weights[1];
		raw_n[2] = b->nodes[0];
		raw_w[2] = 0.5f * b->node_weights[0];
		raw_n[3] = b->nodes[1];
		raw_w[3] = 0.5f * b->node_weights[1];

		for (i = 0; i < 4; i++)
		{
			if (raw_w[i] <= 1.0e-6f)
				continue;
			for (j = 0; j < n_unique; j++)
			{
				if (nodes[j] == raw_n[i])
				{
					weights[j] += raw_w[i];
					break;
				}
			}
			if (j == n_unique && n_unique < 4)
			{
				nodes[n_unique] = raw_n[i];
				weights[n_unique] = raw_w[i];
				n_unique++;
			}
		}
	}

	if (n_unique <= 0)
	{
		out->nodes[0] = a->nodes[0];
		out->nodes[1] = a->nodes[1];
		out->node_weights[0] = 1.0f;
		out->node_weights[1] = 0.0f;
	}
	else if (n_unique == 1)
	{
		out->nodes[0] = nodes[0];
		out->nodes[1] = nodes[0];
		out->node_weights[0] = 1.0f;
		out->node_weights[1] = 0.0f;
	}
	else
	{
		int b0 = 0, b1 = 1;
		real wsum;

		if (weights[1] > weights[0])
		{
			b0 = 1;
			b1 = 0;
		}
		for (i = 2; i < n_unique; i++)
		{
			if (weights[i] > weights[b0])
			{
				b1 = b0;
				b0 = i;
			}
			else if (weights[i] > weights[b1])
			{
				b1 = i;
			}
		}
		wsum = weights[b0] + weights[b1];
		out->nodes[0] = nodes[b0];
		out->nodes[1] = nodes[b1];
		if (wsum > 1.0e-6f)
		{
			out->node_weights[0] = weights[b0] / wsum;
			out->node_weights[1] = weights[b1] / wsum;
		}
		else
		{
			out->node_weights[0] = 1.0f;
			out->node_weights[1] = 0.0f;
		}
	}
}

/* ---------- Feature-adaptive edge target spacing in 512-texel atlas units */

static int wh_is_step_triangle(
	struct model_vertex_uncompressed const *verts,
	unsigned short i0, unsigned short i1, unsigned short i2,
	double out_u[3], double out_v[3])
{
	double y_mean;
	double u_min, u_max, v_min, v_max;
	double det;

	y_mean = ((double)verts[i0].position.y + (double)verts[i1].position.y + (double)verts[i2].position.y) * (1.0 / 3.0);
	if (fabs(y_mean) <= 0.31)
		return 0;

	out_u[0] = wh_atlas_coord((double)verts[i0].texcoord.x);
	out_u[1] = wh_atlas_coord((double)verts[i1].texcoord.x);
	out_u[2] = wh_atlas_coord((double)verts[i2].texcoord.x);
	out_v[0] = wh_atlas_coord((double)verts[i0].texcoord.y);
	out_v[1] = wh_atlas_coord((double)verts[i1].texcoord.y);
	out_v[2] = wh_atlas_coord((double)verts[i2].texcoord.y);

	u_min = out_u[0];
	u_max = out_u[0];
	v_min = out_v[0];
	v_max = out_v[0];
	if (out_u[1] < u_min) u_min = out_u[1];
	if (out_u[2] < u_min) u_min = out_u[2];
	if (out_u[1] > u_max) u_max = out_u[1];
	if (out_u[2] > u_max) u_max = out_u[2];
	if (out_v[1] < v_min) v_min = out_v[1];
	if (out_v[2] < v_min) v_min = out_v[2];
	if (out_v[1] > v_max) v_max = out_v[1];
	if (out_v[2] > v_max) v_max = out_v[2];

	if (u_max <= 193.0 || u_min >= 412.0 || v_max <= 384.0 || v_min >= 472.0)
		return 0;
	/* Reject wrap-around UV triangles */
	if ((u_max - u_min) > 190.0 || (v_max - v_min) > 140.0)
		return 0;

	det = (out_u[1] - out_u[0]) * (out_v[2] - out_v[0]) - (out_u[2] - out_u[0]) * (out_v[1] - out_v[0]);
	if (fabs(det) < 1.0e-4)
		return 0;

	return 1;
}

/* Desired edge spacing (in 512-texel atlas units) for an edge in the door-step
 * zone: dense around ribbed tread pocket, 6 drains, 9 sockets, and stamps;
 * moderate along molding seams; coarse on flat panels. */
static double wh_edge_target_uv(double u0, double v0, double u1, double v1, long lod_slot)
{
	double um = 0.5 * (u0 + u1);
	double vm = 0.5 * (v0 + v1);
	double len = wh_hypot2(u1 - u0, v1 - v0);
	double pad = 0.5 * len + 4.0;
	double lod_scale = (lod_slot >= 4) ? 1.0 : 1.75;
	double target = 11.0 * lod_scale;
	double top, d;
	int i;

	/* Rounded ribbed step tread pocket */
	if (um >= 242.0 - pad && um <= 374.0 + pad && vm >= 453.0 - pad && vm <= 468.0 + pad)
	{
		double t_pocket = 1.65 * lod_scale;

		if (t_pocket < target)
			target = t_pocket;
	}

	/* Six narrow vertical drain depressions */
	if (um >= 244.0 - pad && um <= 278.0 + pad && vm >= 440.0 - pad && vm <= 452.0 + pad)
	{
		double t_drain = 1.65 * lod_scale;

		if (t_drain < target)
			target = t_drain;
	}

	/* 9 circular fastener sockets */
	for (i = 0; i < 9; i++)
	{
		if (fabs(um - g_wh_sockets[i][0]) <= 3.0 + pad && fabs(vm - g_wh_sockets[i][1]) <= 3.0 + pad)
		{
			double t_sock = 2.0 * lod_scale;

			if (t_sock < target)
				target = t_sock;
			break;
		}
	}

	/* 3 side panel stamps */
	for (i = 0; i < 3; i++)
	{
		if (fabs(um - g_wh_rects[i][0]) <= g_wh_rects[i][2] + pad &&
			fabs(vm - g_wh_rects[i][1]) <= g_wh_rects[i][3] + pad)
		{
			double t_stamp = 2.4 * lod_scale;

			if (t_stamp < target)
				target = t_stamp;
			break;
		}
	}

	/* Upper side molding rim and angled inlay double seams */
	top = wh_top_interp(um);
	d = vm - 437.7 + 0.718 * ((um > 372.0) ? (um - 372.0) : 0.0) + 0.619 * ((244.0 > um) ? (244.0 - um) : 0.0);
	if (fabs(vm - top) <= 3.5 + pad || fabs(d) <= 3.0 + pad || fabs(d - 14.65) <= 3.0 + pad)
	{
		double t_seam = 3.2 * lod_scale;

		if (t_seam < target)
			target = t_seam;
	}

	return target;
}

/* ---------- Conforming Red-Green edge-split hash table */

struct wh_split_edge
{
	long w_lo;
	long w_hi;
	unsigned short v_lo;
	unsigned short v_hi;
	long mid_vert;
	int marked;
};

static unsigned long wh_hash_pair(long a, long b)
{
	unsigned long h = (unsigned long)a * 2654435761UL ^ (unsigned long)b * 40503UL;

	h ^= h >> 16;
	h *= 0x45d9f3bUL;
	h ^= h >> 16;
	return h;
}

/* Hash by spatial weld pair so boundary edges across UV seams stay 100% conforming;
 * vertex midpoint creation hashes by exact (v_lo, v_hi) so each UV island gets
 * its own clean interpolated texcoord at the shared spatial midpoint! */
struct wh_weld_mark
{
	long w_lo;
	long w_hi;
	int marked;
};

struct wh_vmid_entry
{
	unsigned short v_lo;
	unsigned short v_hi;
	long mid_vert;
};

static int wh_mark_weld_edge(
	struct wh_weld_mark *wtable,
	unsigned long wmask,
	long wa, long wb)
{
	long lo = (wa < wb) ? wa : wb;
	long hi = (wa < wb) ? wb : wa;
	unsigned long slot = wh_hash_pair(lo, hi) & wmask;

	for (;;)
	{
		if (wtable[slot].w_lo < 0)
		{
			wtable[slot].w_lo = lo;
			wtable[slot].w_hi = hi;
			wtable[slot].marked = 1;
			return 1;
		}
		if (wtable[slot].w_lo == lo && wtable[slot].w_hi == hi)
		{
			if (!wtable[slot].marked)
			{
				wtable[slot].marked = 1;
				return 1;
			}
			return 0;
		}
		slot = (slot + 1UL) & wmask;
	}
}

static int wh_query_weld_edge(
	struct wh_weld_mark const *wtable,
	unsigned long wmask,
	long wa, long wb)
{
	long lo = (wa < wb) ? wa : wb;
	long hi = (wa < wb) ? wb : wa;
	unsigned long slot = wh_hash_pair(lo, hi) & wmask;

	for (;;)
	{
		if (wtable[slot].w_lo < 0)
			return 0;
		if (wtable[slot].w_lo == lo && wtable[slot].w_hi == hi)
			return wtable[slot].marked;
		slot = (slot + 1UL) & wmask;
	}
}

static long wh_get_or_create_mid(
	struct wh_vmid_entry *mtable,
	unsigned long mmask,
	unsigned short va, unsigned short vb,
	struct model_vertex_uncompressed **io_verts,
	long *io_vcount,
	long *io_vcap)
{
	unsigned short lo = (va < vb) ? va : vb;
	unsigned short hi = (va < vb) ? vb : va;
	unsigned long slot = wh_hash_pair((long)lo, (long)hi) & mmask;

	for (;;)
	{
		if (mtable[slot].mid_vert < 0)
		{
			long mid;

			if (*io_vcount >= WH_MAX_VERTS)
				return -1;
			if (*io_vcount >= *io_vcap)
			{
				long new_cap = (*io_vcap) * 2;
				struct model_vertex_uncompressed *grown;

				if (new_cap > WH_MAX_VERTS)
					new_cap = WH_MAX_VERTS;
				grown = (struct model_vertex_uncompressed *)realloc(
					*io_verts, (size_t)new_cap * sizeof(*grown));
				if (!grown)
					return -1;
				*io_verts = grown;
				*io_vcap = new_cap;
			}
			mid = *io_vcount;
			wh_lerp_vertex(&(*io_verts)[lo], &(*io_verts)[hi], &(*io_verts)[mid]);
			(*io_vcount)++;
			mtable[slot].v_lo = lo;
			mtable[slot].v_hi = hi;
			mtable[slot].mid_vert = mid;
			return mid;
		}
		if (mtable[slot].v_lo == lo && mtable[slot].v_hi == hi)
			return mtable[slot].mid_vert;
		slot = (slot + 1UL) & mmask;
	}
}

static int wh_subdivide_pass(
	struct model_vertex_uncompressed **io_verts,
	long *io_vcount,
	long *io_vcap,
	unsigned short **io_tris,
	long *io_tcount,
	long lod_slot,
	long max_tris)
{
	struct model_vertex_uncompressed *verts = *io_verts;
	unsigned short *tris = *io_tris;
	long vcount = *io_vcount;
	long tcount = *io_tcount;
	long *vert_weld = NULL;
	struct wh_weld_mark *wtable = NULL;
	struct wh_vmid_entry *mtable = NULL;
	unsigned short *new_tris = NULL;
	unsigned long wsize = 64, wmask, msize = 64, mmask;
	long marked_edges = 0;
	long out_tcount = 0, out_tcap;
	long t, i;
	int ok = 0;

	if (tcount >= max_tris || vcount >= WH_MAX_VERTS - 128)
		return 0;

	vert_weld = (long *)malloc((size_t)vcount * sizeof(*vert_weld));
	if (!vert_weld)
		goto cleanup;
	if (wh_build_welds(verts, vcount, vert_weld) < 0)
		goto cleanup;

	while (wsize < (unsigned long)tcount * 8UL)
		wsize <<= 1;
	wmask = wsize - 1UL;
	wtable = (struct wh_weld_mark *)malloc((size_t)wsize * sizeof(*wtable));
	if (!wtable)
		goto cleanup;
	for (i = 0; i < (long)wsize; i++)
	{
		wtable[i].w_lo = -1;
		wtable[i].w_hi = -1;
		wtable[i].marked = 0;
	}

	/* Mark step-zone edges that exceed their local feature target UV length */
	for (t = 0; t < tcount; t++)
	{
		unsigned short idx[3];
		double u[3], v[3];
		int e;

		idx[0] = tris[t * 3 + 0];
		idx[1] = tris[t * 3 + 1];
		idx[2] = tris[t * 3 + 2];
		if (!wh_is_step_triangle(verts, idx[0], idx[1], idx[2], u, v))
			continue;

		for (e = 0; e < 3; e++)
		{
			int a = e;
			int b = (e + 1) % 3;
			double elen = wh_hypot2(u[b] - u[a], v[b] - v[a]);
			double target = wh_edge_target_uv(u[a], v[a], u[b], v[b], lod_slot);

			if (elen > target && vert_weld[idx[a]] != vert_weld[idx[b]])
			{
				if (wh_mark_weld_edge(wtable, wmask, vert_weld[idx[a]], vert_weld[idx[b]]))
				{
					marked_edges++;
					if (tcount + marked_edges * 2 >= max_tris)
						break;
				}
			}
		}
		if (tcount + marked_edges * 2 >= max_tris)
			break;
	}

	if (marked_edges <= 0)
		goto cleanup;

	while (msize < (unsigned long)(marked_edges * 8 + 64))
		msize <<= 1;
	mmask = msize - 1UL;
	mtable = (struct wh_vmid_entry *)malloc((size_t)msize * sizeof(*mtable));
	if (!mtable)
		goto cleanup;
	for (i = 0; i < (long)msize; i++)
	{
		mtable[i].v_lo = 0;
		mtable[i].v_hi = 0;
		mtable[i].mid_vert = -1;
	}

	out_tcap = tcount + marked_edges * 3 + 64;
	if (out_tcap > max_tris + 1024)
		out_tcap = max_tris + 1024;
	new_tris = (unsigned short *)malloc((size_t)out_tcap * 3 * sizeof(unsigned short));
	if (!new_tris)
		goto cleanup;

	/* Emit conforming 1->1, 1->2, 1->3, or 1->4 splits across ALL triangles */
	for (t = 0; t < tcount; t++)
	{
		unsigned short v0 = tris[t * 3 + 0];
		unsigned short v1 = tris[t * 3 + 1];
		unsigned short v2 = tris[t * 3 + 2];
		int m01 = wh_query_weld_edge(wtable, wmask, vert_weld[v0], vert_weld[v1]);
		int m12 = wh_query_weld_edge(wtable, wmask, vert_weld[v1], vert_weld[v2]);
		int m20 = wh_query_weld_edge(wtable, wmask, vert_weld[v2], vert_weld[v0]);
		int mc = m01 + m12 + m20;

		if (out_tcount + 4 > out_tcap)
		{
			long grown_cap = out_tcap * 2;
			unsigned short *grown = (unsigned short *)realloc(
				new_tris, (size_t)grown_cap * 3 * sizeof(unsigned short));

			if (!grown)
				goto cleanup;
			new_tris = grown;
			out_tcap = grown_cap;
		}

		if (mc == 0)
		{
			new_tris[out_tcount * 3 + 0] = v0;
			new_tris[out_tcount * 3 + 1] = v1;
			new_tris[out_tcount * 3 + 2] = v2;
			out_tcount++;
		}
		else if (mc == 1)
		{
			unsigned short a, b, c;
			long mid;

			if (m01) { a = v0; b = v1; c = v2; }
			else if (m12) { a = v1; b = v2; c = v0; }
			else { a = v2; b = v0; c = v1; }

			mid = wh_get_or_create_mid(mtable, mmask, a, b, io_verts, io_vcount, io_vcap);
			if (mid < 0)
				goto cleanup;
			new_tris[out_tcount * 3 + 0] = a;
			new_tris[out_tcount * 3 + 1] = (unsigned short)mid;
			new_tris[out_tcount * 3 + 2] = c;
			out_tcount++;
			new_tris[out_tcount * 3 + 0] = (unsigned short)mid;
			new_tris[out_tcount * 3 + 1] = b;
			new_tris[out_tcount * 3 + 2] = c;
			out_tcount++;
		}
		else if (mc == 2)
		{
			/* Rotate so the UNMARKED edge is (b, c), marked edges are (a, b) and (c, a) */
			unsigned short a, b, c;
			long mab, mca;
			double d1, d2;
			struct model_vertex_uncompressed const *cur_v;

			if (!m12) { a = v0; b = v1; c = v2; }
			else if (!m20) { a = v1; b = v2; c = v0; }
			else { a = v2; b = v0; c = v1; }

			mab = wh_get_or_create_mid(mtable, mmask, a, b, io_verts, io_vcount, io_vcap);
			mca = wh_get_or_create_mid(mtable, mmask, c, a, io_verts, io_vcount, io_vcap);
			if (mab < 0 || mca < 0)
				goto cleanup;

			cur_v = *io_verts;
			/* Corner triangle (a, mab, mca) + split quad (mab, b, c, mca) along shorter diagonal */
			new_tris[out_tcount * 3 + 0] = a;
			new_tris[out_tcount * 3 + 1] = (unsigned short)mab;
			new_tris[out_tcount * 3 + 2] = (unsigned short)mca;
			out_tcount++;

			d1 = ((double)cur_v[mab].position.x - (double)cur_v[c].position.x) *
			     ((double)cur_v[mab].position.x - (double)cur_v[c].position.x) +
			     ((double)cur_v[mab].position.y - (double)cur_v[c].position.y) *
			     ((double)cur_v[mab].position.y - (double)cur_v[c].position.y) +
			     ((double)cur_v[mab].position.z - (double)cur_v[c].position.z) *
			     ((double)cur_v[mab].position.z - (double)cur_v[c].position.z);
			d2 = ((double)cur_v[b].position.x - (double)cur_v[mca].position.x) *
			     ((double)cur_v[b].position.x - (double)cur_v[mca].position.x) +
			     ((double)cur_v[b].position.y - (double)cur_v[mca].position.y) *
			     ((double)cur_v[b].position.y - (double)cur_v[mca].position.y) +
			     ((double)cur_v[b].position.z - (double)cur_v[mca].position.z) *
			     ((double)cur_v[b].position.z - (double)cur_v[mca].position.z);

			if (d1 <= d2)
			{
				new_tris[out_tcount * 3 + 0] = (unsigned short)mab;
				new_tris[out_tcount * 3 + 1] = b;
				new_tris[out_tcount * 3 + 2] = c;
				out_tcount++;
				new_tris[out_tcount * 3 + 0] = (unsigned short)mab;
				new_tris[out_tcount * 3 + 1] = c;
				new_tris[out_tcount * 3 + 2] = (unsigned short)mca;
				out_tcount++;
			}
			else
			{
				new_tris[out_tcount * 3 + 0] = (unsigned short)mab;
				new_tris[out_tcount * 3 + 1] = b;
				new_tris[out_tcount * 3 + 2] = (unsigned short)mca;
				out_tcount++;
				new_tris[out_tcount * 3 + 0] = b;
				new_tris[out_tcount * 3 + 1] = c;
				new_tris[out_tcount * 3 + 2] = (unsigned short)mca;
				out_tcount++;
			}
		}
		else
		{
			long m0 = wh_get_or_create_mid(mtable, mmask, v0, v1, io_verts, io_vcount, io_vcap);
			long m1 = wh_get_or_create_mid(mtable, mmask, v1, v2, io_verts, io_vcount, io_vcap);
			long m2 = wh_get_or_create_mid(mtable, mmask, v2, v0, io_verts, io_vcount, io_vcap);

			if (m0 < 0 || m1 < 0 || m2 < 0)
				goto cleanup;
			new_tris[out_tcount * 3 + 0] = v0;
			new_tris[out_tcount * 3 + 1] = (unsigned short)m0;
			new_tris[out_tcount * 3 + 2] = (unsigned short)m2;
			out_tcount++;
			new_tris[out_tcount * 3 + 0] = (unsigned short)m0;
			new_tris[out_tcount * 3 + 1] = v1;
			new_tris[out_tcount * 3 + 2] = (unsigned short)m1;
			out_tcount++;
			new_tris[out_tcount * 3 + 0] = (unsigned short)m2;
			new_tris[out_tcount * 3 + 1] = (unsigned short)m1;
			new_tris[out_tcount * 3 + 2] = v2;
			out_tcount++;
			new_tris[out_tcount * 3 + 0] = (unsigned short)m0;
			new_tris[out_tcount * 3 + 1] = (unsigned short)m1;
			new_tris[out_tcount * 3 + 2] = (unsigned short)m2;
			out_tcount++;
		}
	}

	wh_safe_free(*io_tris);
	*io_tris = new_tris;
	*io_tcount = out_tcount;
	new_tris = NULL;
	ok = 1;

cleanup:
	wh_safe_free(new_tris);
	wh_safe_free(mtable);
	wh_safe_free(wtable);
	wh_safe_free(vert_weld);
	return ok;
}

/* ---------- R8 signed displacement, area-backoff, normal delta & steering wheel */

static void wh_reorthogonalize_tbn(struct model_vertex_uncompressed *v)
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
	double cx, cy, cz, dot_nt, hand;

	if (wh_unit3(&nx, &ny, &nz) < 1.0e-8)
		return;

	wh_cross3(nx, ny, nz, tx, ty, tz, &cx, &cy, &cz);
	hand = (cx * bx + cy * by + cz * bz) < 0.0 ? -1.0 : 1.0;

	dot_nt = nx * tx + ny * ty + nz * tz;
	tx -= nx * dot_nt;
	ty -= ny * dot_nt;
	tz -= nz * dot_nt;
	if (wh_unit3(&tx, &ty, &tz) < 1.0e-8)
	{
		if (fabs(nz) < 0.9)
			wh_cross3(0.0, 0.0, 1.0, nx, ny, nz, &tx, &ty, &tz);
		else
			wh_cross3(0.0, 1.0, 0.0, nx, ny, nz, &tx, &ty, &tz);
		wh_unit3(&tx, &ty, &tz);
	}
	wh_cross3(nx, ny, nz, tx, ty, tz, &bx, &by, &bz);
	bx *= hand;
	by *= hand;
	bz *= hand;
	wh_unit3(&bx, &by, &bz);

	v->normal.i = (real)nx;
	v->normal.j = (real)ny;
	v->normal.k = (real)nz;
	v->tangent.i = (real)tx;
	v->tangent.j = (real)ty;
	v->tangent.k = (real)tz;
	v->binormal.i = (real)bx;
	v->binormal.j = (real)by;
	v->binormal.k = (real)bz;
}

static int wh_apply_step_displacement(
	struct model_vertex_uncompressed *verts,
	long vcount,
	unsigned short const *tris,
	long tcount)
{
	long *vert_weld = NULL;
	unsigned char *vert_in_step = NULL;
	double *orig_pos = NULL;
	double *area_before = NULL;
	double *tri_sign = NULL;
	double *off_sum = NULL;
	double *off_lo = NULL;
	double *off_hi = NULL;
	long *off_cnt = NULL;
	double *accum_a = NULL;
	double *accum_b = NULL;
	long weld_count = 0;
	long i, t, iter;
	int ok = 0;

	vert_weld = (long *)malloc((size_t)vcount * sizeof(*vert_weld));
	vert_in_step = (unsigned char *)calloc((size_t)vcount, sizeof(*vert_in_step));
	orig_pos = (double *)malloc((size_t)vcount * 3 * sizeof(*orig_pos));
	area_before = (double *)malloc((size_t)tcount * 3 * sizeof(*area_before));
	tri_sign = (double *)malloc((size_t)tcount * sizeof(*tri_sign));
	if (!vert_weld || !vert_in_step || !orig_pos || !area_before || !tri_sign)
		goto cleanup;

	weld_count = wh_build_welds(verts, vcount, vert_weld);
	if (weld_count <= 0)
		goto cleanup;

	off_sum = (double *)calloc((size_t)weld_count * 3, sizeof(*off_sum));
	off_lo = (double *)malloc((size_t)weld_count * 3 * sizeof(*off_lo));
	off_hi = (double *)malloc((size_t)weld_count * 3 * sizeof(*off_hi));
	off_cnt = (long *)calloc((size_t)weld_count, sizeof(*off_cnt));
	accum_a = (double *)calloc((size_t)weld_count * 3, sizeof(*accum_a));
	accum_b = (double *)calloc((size_t)weld_count * 3, sizeof(*accum_b));
	if (!off_sum || !off_lo || !off_hi || !off_cnt || !accum_a || !accum_b)
		goto cleanup;

	for (i = 0; i < weld_count * 3; i++)
	{
		off_lo[i] = DBL_MAX;
		off_hi[i] = -DBL_MAX;
	}

	for (i = 0; i < vcount; i++)
	{
		orig_pos[i * 3 + 0] = (double)verts[i].position.x;
		orig_pos[i * 3 + 1] = (double)verts[i].position.y;
		orig_pos[i * 3 + 2] = (double)verts[i].position.z;
	}

	/* Mark vertices belonging to door-step triangles & record pre-displacement face areas */
	for (t = 0; t < tcount; t++)
	{
		unsigned short i0 = tris[t * 3 + 0];
		unsigned short i1 = tris[t * 3 + 1];
		unsigned short i2 = tris[t * 3 + 2];
		double ax, ay, az, mnx, mny, mnz, sgn;
		double u[3], v[3];

		wh_tri_area(verts, i0, i1, i2, &ax, &ay, &az);
		area_before[t * 3 + 0] = ax;
		area_before[t * 3 + 1] = ay;
		area_before[t * 3 + 2] = az;

		mnx = ((double)verts[i0].normal.i + (double)verts[i1].normal.i + (double)verts[i2].normal.i);
		mny = ((double)verts[i0].normal.j + (double)verts[i1].normal.j + (double)verts[i2].normal.j);
		mnz = ((double)verts[i0].normal.k + (double)verts[i1].normal.k + (double)verts[i2].normal.k);
		sgn = (ax * mnx + ay * mny + az * mnz) < 0.0 ? -1.0 : 1.0;
		tri_sign[t] = sgn;

		if (wh_is_step_triangle(verts, i0, i1, i2, u, v))
		{
			vert_in_step[i0] = 1;
			vert_in_step[i1] = 1;
			vert_in_step[i2] = 1;
		}
	}

	/* Evaluate R8 relief per vertex and aggregate across spatial welds */
	for (i = 0; i < vcount; i++)
	{
		long w = vert_weld[i];
		double ox = 0.0, oy = 0.0, oz = 0.0;

		if (vert_in_step[i])
		{
			double u = wh_atlas_coord((double)verts[i].texcoord.x);
			double y = wh_atlas_coord((double)verts[i].texcoord.y);
			double py = orig_pos[i * 3 + 1];
			double sy = (py >= 0.0) ? 1.0 : -1.0;
			double z = wh_smooth(450.0, 454.0, y) * wh_smooth(466.0, 462.0, y);
			double rel = wh_step_relief(u, y);

			ox = 0.0;
			oy = sy * (1.0 - 0.50 * z) * rel;
			oz = 0.866 * z * rel;
		}

		off_sum[w * 3 + 0] += ox;
		off_sum[w * 3 + 1] += oy;
		off_sum[w * 3 + 2] += oz;
		if (ox < off_lo[w * 3 + 0]) off_lo[w * 3 + 0] = ox;
		if (oy < off_lo[w * 3 + 1]) off_lo[w * 3 + 1] = oy;
		if (oz < off_lo[w * 3 + 2]) off_lo[w * 3 + 2] = oz;
		if (ox > off_hi[w * 3 + 0]) off_hi[w * 3 + 0] = ox;
		if (oy > off_hi[w * 3 + 1]) off_hi[w * 3 + 1] = oy;
		if (oz > off_hi[w * 3 + 2]) off_hi[w * 3 + 2] = oz;
		off_cnt[w]++;
	}

	/* Average per weld and hold conflicting chart-boundary offsets (> 0.00004) at 0 */
	for (i = 0; i < weld_count; i++)
	{
		if (off_cnt[i] > 0)
		{
			double dx = off_hi[i * 3 + 0] - off_lo[i * 3 + 0];
			double dy = off_hi[i * 3 + 1] - off_lo[i * 3 + 1];
			double dz = off_hi[i * 3 + 2] - off_lo[i * 3 + 2];
			double dmax = dx;

			if (dy > dmax) dmax = dy;
			if (dz > dmax) dmax = dz;

			if (dmax > 0.00004)
			{
				off_sum[i * 3 + 0] = 0.0;
				off_sum[i * 3 + 1] = 0.0;
				off_sum[i * 3 + 2] = 0.0;
			}
			else
			{
				double inv = 1.0 / (double)off_cnt[i];

				off_sum[i * 3 + 0] *= inv;
				off_sum[i * 3 + 1] *= inv;
				off_sum[i * 3 + 2] *= inv;
			}
		}
	}

	/* 32-step orientation-preserving area backoff (exact match to shape.py lines 77-83) */
	for (iter = 0; iter < WH_BACKOFF_ITERS; iter++)
	{
		int any_bad = 0;

		for (i = 0; i < vcount; i++)
		{
			long w = vert_weld[i];

			verts[i].position.x = (real)(orig_pos[i * 3 + 0] + off_sum[w * 3 + 0]);
			verts[i].position.y = (real)(orig_pos[i * 3 + 1] + off_sum[w * 3 + 1]);
			verts[i].position.z = (real)(orig_pos[i * 3 + 2] + off_sum[w * 3 + 2]);
		}

		for (t = 0; t < tcount; t++)
		{
			unsigned short i0 = tris[t * 3 + 0];
			unsigned short i1 = tris[t * 3 + 1];
			unsigned short i2 = tris[t * 3 + 2];
			double ax = area_before[t * 3 + 0];
			double ay = area_before[t * 3 + 1];
			double az = area_before[t * 3 + 2];
			double aa = ax * ax + ay * ay + az * az;
			double bx, by, bz, ab;

			if (aa <= 1.0e-18)
				continue;
			wh_tri_area(verts, i0, i1, i2, &bx, &by, &bz);
			ab = ax * bx + ay * by + az * bz;
			if (ab < 0.35 * aa)
			{
				long w0 = vert_weld[i0];
				long w1 = vert_weld[i1];
				long w2 = vert_weld[i2];

				any_bad = 1;
				off_sum[w0 * 3 + 0] *= 0.52;
				off_sum[w0 * 3 + 1] *= 0.52;
				off_sum[w0 * 3 + 2] *= 0.52;
				if (w1 != w0)
				{
					off_sum[w1 * 3 + 0] *= 0.52;
					off_sum[w1 * 3 + 1] *= 0.52;
					off_sum[w1 * 3 + 2] *= 0.52;
				}
				if (w2 != w0 && w2 != w1)
				{
					off_sum[w2 * 3 + 0] *= 0.52;
					off_sum[w2 * 3 + 1] *= 0.52;
					off_sum[w2 * 3 + 2] *= 0.52;
				}
			}
		}

		if (!any_bad)
			break;
	}

	/* Apply final backed-off positions */
	for (i = 0; i < vcount; i++)
	{
		long w = vert_weld[i];

		verts[i].position.x = (real)(orig_pos[i * 3 + 0] + off_sum[w * 3 + 0]);
		verts[i].position.y = (real)(orig_pos[i * 3 + 1] + off_sum[w * 3 + 1]);
		verts[i].position.z = (real)(orig_pos[i * 3 + 2] + off_sum[w * 3 + 2]);
	}

	/* Area-weighted normal delta (preserving original authored smoothing outside step) */
	for (t = 0; t < tcount; t++)
	{
		unsigned short idx[3];
		double ax = area_before[t * 3 + 0];
		double ay = area_before[t * 3 + 1];
		double az = area_before[t * 3 + 2];
		double bx, by, bz;
		double sgn = tri_sign[t];
		int c;

		idx[0] = tris[t * 3 + 0];
		idx[1] = tris[t * 3 + 1];
		idx[2] = tris[t * 3 + 2];
		wh_tri_area(verts, idx[0], idx[1], idx[2], &bx, &by, &bz);

		for (c = 0; c < 3; c++)
		{
			long w = vert_weld[idx[c]];

			accum_a[w * 3 + 0] += ax * sgn;
			accum_a[w * 3 + 1] += ay * sgn;
			accum_a[w * 3 + 2] += az * sgn;
			accum_b[w * 3 + 0] += bx * sgn;
			accum_b[w * 3 + 1] += by * sgn;
			accum_b[w * 3 + 2] += bz * sgn;
		}
	}

	for (i = 0; i < weld_count; i++)
	{
		wh_unit3(&accum_a[i * 3 + 0], &accum_a[i * 3 + 1], &accum_a[i * 3 + 2]);
		wh_unit3(&accum_b[i * 3 + 0], &accum_b[i * 3 + 1], &accum_b[i * 3 + 2]);
	}

	for (i = 0; i < vcount; i++)
	{
		long w = vert_weld[i];
		double dx = off_sum[w * 3 + 0];
		double dy = off_sum[w * 3 + 1];
		double dz = off_sum[w * 3 + 2];

		if (vert_in_step[i] || (dx * dx + dy * dy + dz * dz) > 1.0e-12)
		{
			double nx = (double)verts[i].normal.i + accum_b[w * 3 + 0] - accum_a[w * 3 + 0];
			double ny = (double)verts[i].normal.j + accum_b[w * 3 + 1] - accum_a[w * 3 + 1];
			double nz = (double)verts[i].normal.k + accum_b[w * 3 + 2] - accum_a[w * 3 + 2];

			if (wh_unit3(&nx, &ny, &nz) > 1.0e-8 && wh_is_finite(nx) && wh_is_finite(ny) && wh_is_finite(nz))
			{
				verts[i].normal.i = (real)nx;
				verts[i].normal.j = (real)ny;
				verts[i].normal.k = (real)nz;
				wh_reorthogonalize_tbn(&verts[i]);
			}
		}
	}

	ok = 1;

cleanup:
	wh_safe_free(accum_b);
	wh_safe_free(accum_a);
	wh_safe_free(off_cnt);
	wh_safe_free(off_hi);
	wh_safe_free(off_lo);
	wh_safe_free(off_sum);
	wh_safe_free(tri_sign);
	wh_safe_free(area_before);
	wh_safe_free(orig_pos);
	wh_safe_free(vert_in_step);
	wh_safe_free(vert_weld);
	return ok;
}

/* Smooth circular torus reprojection for the faceted 12-gon steering wheel grip
 * (study08/cabin.py), preserving node-6 steering animation weights and UVs. */
static void wh_round_steering_wheel(
	struct model_vertex_uncompressed *verts,
	long vcount)
{
	double fx = -0.98544, fy = 0.0, fz = 0.170;
	double cx = 0.147, cy = 0.1707, cz = 0.5376;
	double r_major = 0.0584;
	double r_minor = 0.0064;
	long i;

	wh_unit3(&fx, &fy, &fz);

	for (i = 0; i < vcount; i++)
	{
		double rx = (double)verts[i].position.x - cx;
		double ry = (double)verts[i].position.y - cy;
		double rz = (double)verts[i].position.z - cz;
		double axial = rx * fx + ry * fy + rz * fz;
		double px, py, pz, rad, inv_r, dirx, diry, dirz;
		double tnx, tny, tnz, tube_r, blend;

		if (fabs(axial) > 0.015)
			continue;
		px = rx - axial * fx;
		py = ry - axial * fy;
		pz = rz - axial * fz;
		rad = sqrt(px * px + py * py + pz * pz);
		if (rad < 0.051 || rad > 0.068)
			continue;

		inv_r = 1.0 / rad;
		dirx = px * inv_r;
		diry = py * inv_r;
		dirz = pz * inv_r;

		tnx = rx - r_major * dirx;
		tny = ry - r_major * diry;
		tnz = rz - r_major * dirz;
		tube_r = wh_unit3(&tnx, &tny, &tnz);
		if (tube_r < 0.002 || tube_r > 0.012)
			continue;

		/* Smoothly blend onto circular torus (100% on outer rim, tapered near inner hub) */
		blend = wh_smooth(0.051, 0.0545, rad);
		verts[i].position.x = (real)(cx + rx + blend * (r_major * dirx + r_minor * tnx - rx));
		verts[i].position.y = (real)(cy + ry + blend * (r_major * diry + r_minor * tny - ry));
		verts[i].position.z = (real)(cz + rz + blend * (r_major * dirz + r_minor * tnz - rz));

		{
			double nx = (double)verts[i].normal.i * (1.0 - 0.85 * blend) + tnx * (0.85 * blend);
			double ny = (double)verts[i].normal.j * (1.0 - 0.85 * blend) + tny * (0.85 * blend);
			double nz = (double)verts[i].normal.k * (1.0 - 0.85 * blend) + tnz * (0.85 * blend);

			if (wh_unit3(&nx, &ny, &nz) > 1.0e-8)
			{
				verts[i].normal.i = (real)nx;
				verts[i].normal.j = (real)ny;
				verts[i].normal.k = (real)nz;
				wh_reorthogonalize_tbn(&verts[i]);
			}
		}
	}
}

/* ---------- Public entry point */

int scenery_warthog_refine_hull(
	struct model_vertex_uncompressed **io_verts,
	long *io_vcount,
	unsigned short **io_tris,
	long *io_tcount,
	long lod_slot)
{
	struct model_vertex_uncompressed *verts;
	unsigned short *tris;
	long vcount, vcap, tcount;
	long max_tris, max_passes, pass;
	int any_refined = 0;

	if (!scenery_warthog_r8_geo_enabled())
		return 0;
	if (!io_verts || !*io_verts || !io_vcount || !io_tris || !*io_tris || !io_tcount)
		return 0;
	if (*io_vcount < 3 || *io_tcount < 1 || *io_vcount >= WH_MAX_VERTS)
		return 0;

	max_tris = (lod_slot >= 4) ? WH_LOD4_MAX_TRIS : WH_LOD3_MAX_TRIS;
	max_passes = (lod_slot >= 4) ? WH_LOD4_MAX_PASSES : WH_LOD3_MAX_PASSES;

	/* Work on owned copies so callers retain original buffers untouched on OOM */
	vcount = *io_vcount;
	tcount = *io_tcount;
	vcap = vcount * 2;
	if (vcap < 1024)
		vcap = 1024;
	if (vcap > WH_MAX_VERTS)
		vcap = WH_MAX_VERTS;

	verts = (struct model_vertex_uncompressed *)malloc((size_t)vcap * sizeof(*verts));
	tris = (unsigned short *)malloc((size_t)tcount * 3 * sizeof(unsigned short));
	if (!verts || !tris)
	{
		wh_safe_free(verts);
		wh_safe_free(tris);
		return 0;
	}
	memcpy(verts, *io_verts, (size_t)vcount * sizeof(*verts));
	memcpy(tris, *io_tris, (size_t)tcount * 3 * sizeof(unsigned short));

	for (pass = 0; pass < max_passes; pass++)
	{
		if (!wh_subdivide_pass(&verts, &vcount, &vcap, &tris, &tcount, lod_slot, max_tris))
			break;
		any_refined = 1;
	}

	if (!wh_apply_step_displacement(verts, vcount, tris, tcount))
	{
		wh_safe_free(verts);
		wh_safe_free(tris);
		return 0;
	}

	wh_round_steering_wheel(verts, vcount);

	wh_safe_free(*io_verts);
	wh_safe_free(*io_tris);
	*io_verts = verts;
	*io_vcount = vcount;
	*io_tris = tris;
	*io_tcount = tcount;
	(void)any_refined;
	return 1;
}
