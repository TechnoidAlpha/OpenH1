/*
SCENERY_PICKUPS.C

Strict C89 (gnu89) double-precision runtime port of Astra's Pickups Study
(health-study/stage.py, molded/power.py, emissive/shell.py):
1. Health Pack R3 (powerups\healthpack\healthpack):
   - Watertight, zero-T-junction sculpted octagonal case built in millimeter
     model space and scaled back to Halo map units (/ 1000.0):
     * Top lid: beveled octagon shoulders, rounded corners, perimeter lip roll,
       twin finger relief cups with thumb notches, recessed trough + raised
       resin medical cross, front/rear lid pressings, flush latch channel.
     * Side wall: S-curved lid/tray rubber gasket seam, triple horizontal
       end-face grip ribs (shifted +2.1 mm on -X end), top/bottom flare.
     * Bottom tray: watertight octagonal frustum closing the base cleanly.
   - Real-time LOD budgets: ~15k tris (LOD 4) / ~6.7k tris (LOD <= 3), strict
     uint16 vertex safety.
2. Active Camouflage (Blue Pyramid; retail mode: powerups\over shield\over shield)
   & Overshield (Red/Coral Cube; retail mode: powerups\active camoflage\active camoflage):
   - Core (sotr): UV-seam-preserving 1-to-4 midpoint subdivision (3 passes at
     LOD 4 -> 11,520 tris; 2 passes at LOD <= 3 -> 2,880 tris) reprojected
     onto the exact original core sphere.
   - Glass (sgla): runtime convex support-plane extraction (5 planes for Camo
     pyramid, 6 planes for Overshield cube) producing a closed double-walled
     beveled glass case (outer inset 0 mm / bevel 3.35 mm, inner inset 2.72 mm
     / bevel 0.89 mm; 172 tris Camo, 216 tris Overshield) with stock-projected
     raw UVs.
   - Corner frame (soso, powerup edge): position-welded normal easing
     (0.69 * authored + 0.31 * welded) across UV-split hard corners with
     Gram-Schmidt TBN re-orthogonalization.

Uses zero transcendental library calls (only IEEE sqrt/fabs) for bit-exact
cross-platform determinism across x86_64, arm64, Windows, Android, macOS, iOS.
Preserves Halo CE CW outward front-face winding, raw unscaled UVs, bone
weights, and uint16 index limits.
*/

#ifndef SCENERY_PICKUPS_STANDALONE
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

#include "scenery_pickups.h"

#include <float.h>
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* ---------- constants */

enum
{
	PK_MAX_VERTS = 60000,
	PK_MAX_PLANES = 64,
	PK_MAX_POLY_VERTS = 512,
	PK_MAX_FACE_VERTS = 64
};

/* ---------- math & utility helpers */

static void pk_safe_free(void *ptr)
{
	if (ptr)
		free(ptr);
}

static double pk_min(double a, double b)
{
	return (a < b) ? a : b;
}

static double pk_max(double a, double b)
{
	return (a > b) ? a : b;
}

static double pk_clamp(double x, double lo, double hi)
{
	if (x < lo) return lo;
	if (x > hi) return hi;
	return x;
}

static double pk_sign(double x)
{
	if (x > 0.0) return 1.0;
	if (x < 0.0) return -1.0;
	return 0.0;
}

static double pk_hypot2(double a, double b)
{
	return sqrt(a * a + b * b);
}

static double pk_ramp(double a, double b, double d)
{
	double x;
	if (fabs(b - a) < 1.0e-15)
		return (d >= b) ? 1.0 : 0.0;
	x = pk_clamp((d - a) / (b - a), 0.0, 1.0);
	return x * x * (3.0 - 2.0 * x);
}

static double pk_smoothmax(double a, double b, double d)
{
	double m = pk_max(a, b);
	double t = pk_max(0.0, d - fabs(a - b));
	return m + (t * t) * 0.25 / d;
}

static double pk_rect_sdf(double x, double y, double w, double h, double r)
{
	double a = fabs(x) - w + r;
	double b = fabs(y) - h + r;
	double ca = pk_max(a, 0.0);
	double cb = pk_max(b, 0.0);
	return pk_min(0.0, pk_max(a, b)) + pk_hypot2(ca, cb) - r;
}

static void pk_vec3_normalize(double *x, double *y, double *z, double fx, double fy, double fz)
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
		*x = fx;
		*y = fy;
		*z = fz;
	}
}

static void pk_vec3_cross(
	double ax, double ay, double az,
	double bx, double by, double bz,
	double *ox, double *oy, double *oz)
{
	*ox = ay * bz - az * by;
	*oy = az * bx - ax * bz;
	*oz = ax * by - ay * bx;
}

static double pk_vec3_dot(double ax, double ay, double az, double bx, double by, double bz)
{
	return ax * bx + ay * by + az * bz;
}

/* Orient triangle (i0, i1, i2) to Halo CE CW front-face winding relative to
 * expected outward/front normal (nx, ny, nz):
 *   dot(cross(p1 - p0, p2 - p0), n) < 0. */
static void pk_orient_tri_cw(
	unsigned short *tri,
	struct model_vertex_uncompressed const *verts,
	double nx, double ny, double nz)
{
	double e1x, e1y, e1z, e2x, e2y, e2z, cx, cy, cz, d;
	struct model_vertex_uncompressed const *v0 = &verts[tri[0]];
	struct model_vertex_uncompressed const *v1 = &verts[tri[1]];
	struct model_vertex_uncompressed const *v2 = &verts[tri[2]];

	e1x = (double)v1->position.x - (double)v0->position.x;
	e1y = (double)v1->position.y - (double)v0->position.y;
	e1z = (double)v1->position.z - (double)v0->position.z;
	e2x = (double)v2->position.x - (double)v0->position.x;
	e2y = (double)v2->position.y - (double)v0->position.y;
	e2z = (double)v2->position.z - (double)v0->position.z;
	pk_vec3_cross(e1x, e1y, e1z, e2x, e2y, e2z, &cx, &cy, &cz);
	d = pk_vec3_dot(cx, cy, cz, nx, ny, nz);
	if (d > 0.0)
	{
		unsigned short tmp = tri[1];
		tri[1] = tri[2];
		tri[2] = tmp;
	}
}

/* Recompute per-vertex orthogonalized tangent & binormal from triangle UV
 * gradients, preserving handedness and guaranteeing valid unit TBN frames. */
static void pk_recompute_tbn(
	struct model_vertex_uncompressed *verts,
	long vcount,
	unsigned short const *tris,
	long tcount)
{
	double *tan_acc;
	double *bin_acc;
	long i;

	tan_acc = (double *)calloc((size_t)vcount * 3u, sizeof(double));
	bin_acc = (double *)calloc((size_t)vcount * 3u, sizeof(double));
	if (!tan_acc || !bin_acc)
	{
		/* Fallback orthogonal frame per vertex */
		for (i = 0; i < vcount; i++)
		{
			double nx = (double)verts[i].normal.i;
			double ny = (double)verts[i].normal.j;
			double nz = (double)verts[i].normal.k;
			double rx, ry, rz, tx, ty, tz, bx, by, bz;

			pk_vec3_normalize(&nx, &ny, &nz, 0.0, 0.0, 1.0);
			if (fabs(nz) < 0.9)
			{
				rx = 0.0; ry = 0.0; rz = 1.0;
			}
			else
			{
				rx = 1.0; ry = 0.0; rz = 0.0;
			}
			pk_vec3_cross(rx, ry, rz, nx, ny, nz, &tx, &ty, &tz);
			pk_vec3_normalize(&tx, &ty, &tz, 1.0, 0.0, 0.0);
			pk_vec3_cross(nx, ny, nz, tx, ty, tz, &bx, &by, &bz);
			pk_vec3_normalize(&bx, &by, &bz, 0.0, 1.0, 0.0);
			verts[i].normal.i = (real)nx;
			verts[i].normal.j = (real)ny;
			verts[i].normal.k = (real)nz;
			verts[i].tangent.i = (real)tx;
			verts[i].tangent.j = (real)ty;
			verts[i].tangent.k = (real)tz;
			verts[i].binormal.i = (real)bx;
			verts[i].binormal.j = (real)by;
			verts[i].binormal.k = (real)bz;
		}
		pk_safe_free(tan_acc);
		pk_safe_free(bin_acc);
		return;
	}

	for (i = 0; i < tcount; i++)
	{
		long i0 = (long)tris[i * 3 + 0];
		long i1 = (long)tris[i * 3 + 1];
		long i2 = (long)tris[i * 3 + 2];
		double e1x, e1y, e1z, e2x, e2y, e2z;
		double du1, dv1, du2, dv2, det;
		double tx, ty, tz, bx, by, bz;

		if (i0 < 0 || i0 >= vcount || i1 < 0 || i1 >= vcount || i2 < 0 || i2 >= vcount)
			continue;
		e1x = (double)verts[i1].position.x - (double)verts[i0].position.x;
		e1y = (double)verts[i1].position.y - (double)verts[i0].position.y;
		e1z = (double)verts[i1].position.z - (double)verts[i0].position.z;
		e2x = (double)verts[i2].position.x - (double)verts[i0].position.x;
		e2y = (double)verts[i2].position.y - (double)verts[i0].position.y;
		e2z = (double)verts[i2].position.z - (double)verts[i0].position.z;
		du1 = (double)verts[i1].texcoord.x - (double)verts[i0].texcoord.x;
		dv1 = (double)verts[i1].texcoord.y - (double)verts[i0].texcoord.y;
		du2 = (double)verts[i2].texcoord.x - (double)verts[i0].texcoord.x;
		dv2 = (double)verts[i2].texcoord.y - (double)verts[i0].texcoord.y;
		det = du1 * dv2 - du2 * dv1;
		if (fabs(det) < 1.0e-14)
			continue;
		{
			double inv = 1.0 / det;
			tx = (e1x * dv2 - e2x * dv1) * inv;
			ty = (e1y * dv2 - e2y * dv1) * inv;
			tz = (e1z * dv2 - e2z * dv1) * inv;
			bx = (e2x * du1 - e1x * du2) * inv;
			by = (e2y * du1 - e1y * du2) * inv;
			bz = (e2z * du1 - e1z * du2) * inv;
		}
		tan_acc[i0 * 3 + 0] += tx; tan_acc[i0 * 3 + 1] += ty; tan_acc[i0 * 3 + 2] += tz;
		tan_acc[i1 * 3 + 0] += tx; tan_acc[i1 * 3 + 1] += ty; tan_acc[i1 * 3 + 2] += tz;
		tan_acc[i2 * 3 + 0] += tx; tan_acc[i2 * 3 + 1] += ty; tan_acc[i2 * 3 + 2] += tz;
		bin_acc[i0 * 3 + 0] += bx; bin_acc[i0 * 3 + 1] += by; bin_acc[i0 * 3 + 2] += bz;
		bin_acc[i1 * 3 + 0] += bx; bin_acc[i1 * 3 + 1] += by; bin_acc[i1 * 3 + 2] += bz;
		bin_acc[i2 * 3 + 0] += bx; bin_acc[i2 * 3 + 1] += by; bin_acc[i2 * 3 + 2] += bz;
	}

	for (i = 0; i < vcount; i++)
	{
		double nx = (double)verts[i].normal.i;
		double ny = (double)verts[i].normal.j;
		double nz = (double)verts[i].normal.k;
		double tx = tan_acc[i * 3 + 0];
		double ty = tan_acc[i * 3 + 1];
		double tz = tan_acc[i * 3 + 2];
		double bx = bin_acc[i * 3 + 0];
		double by = bin_acc[i * 3 + 1];
		double bz = bin_acc[i * 3 + 2];
		double d, tlen2, cx, cy, cz, sgn;

		pk_vec3_normalize(&nx, &ny, &nz, 0.0, 0.0, 1.0);
		d = pk_vec3_dot(tx, ty, tz, nx, ny, nz);
		tx -= nx * d;
		ty -= ny * d;
		tz -= nz * d;
		tlen2 = tx * tx + ty * ty + tz * tz;
		if (tlen2 > 1.0e-16)
		{
			double inv = 1.0 / sqrt(tlen2);
			tx *= inv;
			ty *= inv;
			tz *= inv;
		}
		else
		{
			double rx = (fabs(nz) < 0.9) ? 0.0 : 1.0;
			double ry = 0.0;
			double rz = (fabs(nz) < 0.9) ? 1.0 : 0.0;
			pk_vec3_cross(rx, ry, rz, nx, ny, nz, &tx, &ty, &tz);
			pk_vec3_normalize(&tx, &ty, &tz, 1.0, 0.0, 0.0);
		}
		pk_vec3_cross(nx, ny, nz, tx, ty, tz, &cx, &cy, &cz);
		pk_vec3_normalize(&cx, &cy, &cz, 0.0, 1.0, 0.0);
		sgn = (pk_vec3_dot(cx, cy, cz, bx, by, bz) < 0.0) ? -1.0 : 1.0;
		verts[i].normal.i = (real)nx;
		verts[i].normal.j = (real)ny;
		verts[i].normal.k = (real)nz;
		verts[i].tangent.i = (real)tx;
		verts[i].tangent.j = (real)ty;
		verts[i].tangent.k = (real)tz;
		verts[i].binormal.i = (real)(cx * sgn);
		verts[i].binormal.j = (real)(cy * sgn);
		verts[i].binormal.k = (real)(cz * sgn);
	}

	pk_safe_free(tan_acc);
	pk_safe_free(bin_acc);
}

/* ---------- string folding & tag classification */

static void pk_fold_path(char const *src, char *dst, size_t dst_cap)
{
	size_t i = 0;
	if (!dst || dst_cap == 0)
		return;
	if (!src)
	{
		dst[0] = '\0';
		return;
	}
	while (src[i] && i + 1 < dst_cap)
	{
		char c = src[i];
		if (c >= 'A' && c <= 'Z')
			c = (char)(c - 'A' + 'a');
		else if (c == '\\')
			c = '/';
		dst[i] = c;
		i++;
	}
	dst[i] = '\0';
}

static int pk_starts_with(char const *s, char const *prefix)
{
	size_t n = strlen(prefix);
	return strncmp(s, prefix, n) == 0;
}

int scenery_pickups_enabled(void)
{
	char const *env = getenv("HALO_SCENERY_PICKUPS");
	if (env && env[0] == '0' && env[1] == '\0')
		return 0;
	return 1;
}

int scenery_pickups_is_model(char const *model_name)
{
	char folded[256];

	if (!model_name || !model_name[0])
		return 0;
	pk_fold_path(model_name, folded, sizeof(folded));
	if (!pk_starts_with(folded, "powerups/"))
		return 0;
	if (strstr(folded, "powerups/healthpack/") ||
		strstr(folded, "powerups/health pack"))
	{
		return 1;
	}
	if (strstr(folded, "powerups/over shield/") ||
		strcmp(folded, "powerups/over shield") == 0)
	{
		return 1;
	}
	if (strstr(folded, "powerups/active camoflage/") ||
		strstr(folded, "powerups/active camouflage/") ||
		strcmp(folded, "powerups/active camoflage") == 0 ||
		strcmp(folded, "powerups/active camouflage") == 0)
	{
		return 1;
	}
	return 0;
}

int scenery_pickups_part_kind(char const *model_name, char const *shader_name)
{
	char sh[256];
	char md[256];
	int is_over_shield_shader;
	int is_active_camo_shader;

	if (!shader_name || !shader_name[0])
		return SCENERY_PICKUP_PART_NONE;
	pk_fold_path(shader_name, sh, sizeof(sh));
	if (!strstr(sh, "powerups/"))
		return SCENERY_PICKUP_PART_NONE;

	pk_fold_path(model_name ? model_name : "", md, sizeof(md));

	/* Health Pack R3 */
	if (strstr(sh, "healthpack") || strstr(sh, "health pack"))
		return SCENERY_PICKUP_PART_HEALTH_PACK;

	/* Shared corner frame shader: powerups/active camoflage/shaders/powerup edge */
	if (strstr(sh, "powerup edge"))
	{
		if (md[0] && strstr(md, "over shield"))
			return SCENERY_PICKUP_PART_CAMO_EDGE;
		return SCENERY_PICKUP_PART_SHIELD_EDGE;
	}

	is_over_shield_shader = (strstr(sh, "over shield") != NULL);
	is_active_camo_shader = (strstr(sh, "active camoflage") != NULL ||
		strstr(sh, "active camouflage") != NULL);

	/* Retail swap:
	 *   "powerups/over shield/shaders/..." -> Active Camouflage (blue pyramid)
	 *   "powerups/active camoflage/shaders/..." -> Overshield (red/coral cube) */
	if (is_over_shield_shader)
	{
		if (strstr(sh, "powerup glass"))
			return SCENERY_PICKUP_PART_CAMO_GLASS;
		if (strstr(sh, "shaders/over shield"))
			return SCENERY_PICKUP_PART_CAMO_CORE;
	}
	if (is_active_camo_shader)
	{
		if (strstr(sh, "powerup glass"))
			return SCENERY_PICKUP_PART_SHIELD_GLASS;
		if (strstr(sh, "shaders/active camoflage") ||
			strstr(sh, "shaders/active camouflage"))
		{
			return SCENERY_PICKUP_PART_SHIELD_CORE;
		}
	}
	return SCENERY_PICKUP_PART_NONE;
}

char const *scenery_pickups_part_name(int part_kind)
{
	switch (part_kind)
	{
	case SCENERY_PICKUP_PART_HEALTH_PACK:  return "health_pack_r3";
	case SCENERY_PICKUP_PART_CAMO_CORE:    return "active_camo_core";
	case SCENERY_PICKUP_PART_CAMO_GLASS:   return "active_camo_glass";
	case SCENERY_PICKUP_PART_CAMO_EDGE:    return "active_camo_edge";
	case SCENERY_PICKUP_PART_SHIELD_CORE:  return "overshield_core";
	case SCENERY_PICKUP_PART_SHIELD_GLASS: return "overshield_glass";
	case SCENERY_PICKUP_PART_SHIELD_EDGE:  return "overshield_edge";
	default:                               return "none";
	}
}

/* ---------- 1. Health Pack R3 (stage.py exact port) */

static void pk_health_surface(double x, double y, double *out_z, double *out_u, double *out_v)
{
	double z, u, v, a, b, d, pocket, stripe;

	z = 80.0
		- 0.5 * pk_smoothmax(fabs(x) - 40.0, 0.0, 6.0)
		- 0.319 * pk_smoothmax(fabs(y) - 37.31, 0.0, 7.0);
	u = y * 1.0537 + 106.61;
	v = x * 1.0537 + 127.32;
	a = u - 106.28;
	b = v - 127.5;

	/* Finger relief cups on either side of the cross, with thumb notch. */
	d = pk_rect_sdf(fabs(a) - 73.5, b, 29.0, 38.0, 6.0);
	d = pk_smoothmax(d, 20.7 - pk_hypot2(fabs(a) - 32.0, b), 1.5);
	pocket = pk_ramp(0.7, -2.0, d);
	z -= pk_ramp(1.4, -0.6, d) * 1.45 + pocket * 6.2 * pk_ramp(93.0, 40.0, fabs(a));
	z += 0.52 * pk_ramp(1.3, 0.0, fabs(d - 1.2));

	/* Recessed channel and raised resin medical cross. */
	d = pk_min(pk_rect_sdf(a, b, 32.6, 9.36, 0.45),
		pk_rect_sdf(a, b, 9.36, 32.6, 0.45));
	z -= 1.23 * pk_ramp(1.75, 0.18, d);
	z += 1.63 * pk_ramp(0.08, -1.1, d);

	/* Front and rear lid pressings + raised lip. */
	d = pk_rect_sdf(a, fabs(b) - 73.0, 34.2, 28.0, 5.0);
	z -= 1.20 * pk_ramp(1.2, -0.1, d) + 2.63 * pk_ramp(-0.35, -3.0, d);
	z += 0.32 * pk_ramp(0.88, 0.0, fabs(d - 1.3));

	/* Flush elastomer latch indentation. */
	stripe = pk_ramp(14.3, 13.4, fabs(a)) * pk_ramp(70.8, 72.0, b);
	z -= stripe * 0.47;

	*out_z = z;
	if (out_u) *out_u = u;
	if (out_v) *out_v = v;
}

static void pk_health_top_point(
	double a, double b,
	double *ox, double *oy, double *oz,
	double *ou, double *ov)
{
	double x, y, z, u, v, corner, lip;

	x = a * (80.0 - 0.6381 * pk_smoothmax(fabs(b) * 100.0 - 37.31, 0.0, 6.0));
	y = b * 100.0;
	corner = pk_ramp(34.0, 40.0, fabs(x)) * pk_ramp(94.0, 100.0, fabs(y));
	x -= pk_sign(x) * 0.75 * corner;
	y -= pk_sign(y) * 0.50 * corner;
	pk_health_surface(x, y, &z, &u, &v);
	lip = (1.0 - pk_max(fabs(a), fabs(b))) * 84.0;
	z -= 0.64 * pk_ramp(1.85, 0.0, lip);

	*ox = x;
	*oy = y;
	*oz = z;
	if (ou) *ou = u;
	if (ov) *ov = v;
}

static double pk_health_side_inset(double ex, double ey, double top_z, double h)
{
	double seam, inset, pad, shift, r0, r1, r2, rib, margin;

	seam = 36.75 + 11.0 * pk_ramp(-38.0, 38.0, ex);
	inset = 0.55 * pk_ramp(1.55, 0.38, fabs(h - seam))
		+ 1.22 * pk_ramp(0.83, 0.26, fabs(h - seam));

	pad = pk_ramp(33.0, 31.0, fabs(ey)) * pk_ramp(79.0, 80.0, fabs(ex));
	shift = (ex > 0.0) ? 0.0 : 2.1;
	r0 = fabs(h - 25.50 - shift);
	r1 = fabs(h - 30.25 - shift);
	r2 = fabs(h - 35.00 - shift);
	rib = pk_min(r0, pk_min(r1, r2));
	inset -= 1.16 * pad * pk_ramp(2.0, 0.36, rib);

	margin = pk_min(h - 20.0, top_z - h);
	inset -= 0.86 * pk_ramp(0.0, 2.0, margin);
	return inset;
}

static int pk_refine_health_pack(
	struct model_vertex_uncompressed const *in_verts,
	long in_vcount,
	float uv_scale_u,
	float uv_scale_v,
	int lod_slot,
	struct model_vertex_uncompressed **out_verts,
	long *out_vcount,
	unsigned short **out_tris,
	long *out_tcount)
{
	double minx = DBL_MAX, maxx = -DBL_MAX;
	double miny = DBL_MAX, maxy = -DBL_MAX;
	double minz = DBL_MAX, maxz = -DBL_MAX;
	double inv_su, inv_sv;
	long nx, ny, nz, perim, i, ix, iy, iz, ip;
	long top_vcount, side_vcount, bot_vcount, total_vcount;
	long top_tcount, side_tcount, bot_tcount, total_tcount;
	long side_base, bot_outer_base, bot_inner_base, bot_center_idx;
	long tcur = 0;
	short node0, node1;
	real w0, w1;
	double *up_xyz = NULL;
	double *edge_xyz = NULL;
	double *side_xyz = NULL;
	struct model_vertex_uncompressed *verts = NULL;
	unsigned short *tris = NULL;

	/* Bounds safety check: retail Health Pack is [-0.08,0.08] x [-0.10,0.10] x [0,0.08] */
	for (i = 0; i < in_vcount; i++)
	{
		double px = (double)in_verts[i].position.x;
		double py = (double)in_verts[i].position.y;
		double pz = (double)in_verts[i].position.z;
		if (px < minx) minx = px;
		if (px > maxx) maxx = px;
		if (py < miny) miny = py;
		if (py > maxy) maxy = py;
		if (pz < minz) minz = pz;
		if (pz > maxz) maxz = pz;
	}
	if (minx < -0.10 || minx > -0.06 || maxx < 0.06 || maxx > 0.10 ||
		miny < -0.12 || miny > -0.08 || maxy < 0.08 || maxy > 0.12 ||
		minz < -0.02 || minz > 0.02 || maxz < 0.06 || maxz > 0.10)
	{
		return 0;
	}

	inv_su = (fabs((double)uv_scale_u) > 1.0e-5) ? (1.0 / (double)uv_scale_u) : 1.0;
	inv_sv = (fabs((double)uv_scale_v) > 1.0e-5) ? (1.0 / (double)uv_scale_v) : 1.0;

	node0 = in_verts[0].nodes[0];
	node1 = in_verts[0].nodes[1];
	w0 = in_verts[0].node_weights[0];
	w1 = in_verts[0].node_weights[1];

	/* Real-time LOD-scaled resolution (strict uint16 & BLAS budget). */
	if (lod_slot >= 4)
	{
		nx = 50;
		ny = 58;
		nz = 22;
	}
	else if (lod_slot == 3)
	{
		nx = 36;
		ny = 42;
		nz = 14;
	}
	else
	{
		nx = 26;
		ny = 30;
		nz = 10;
	}

	perim = 2 * (nx - 1) + 2 * (ny - 1);
	top_vcount = nx * ny;
	side_vcount = nz * (perim + 1);
	bot_vcount = perim * 2 + 1;
	total_vcount = top_vcount + side_vcount + bot_vcount;

	top_tcount = 2 * (nx - 1) * (ny - 1);
	side_tcount = 2 * (nz - 1) * perim;
	bot_tcount = 3 * perim;
	total_tcount = top_tcount + side_tcount + bot_tcount;

	if (total_vcount >= PK_MAX_VERTS || total_vcount >= 65535)
		return 0;

	up_xyz = (double *)malloc((size_t)top_vcount * 3u * sizeof(double));
	edge_xyz = (double *)malloc((size_t)(perim + 1) * 3u * sizeof(double));
	side_xyz = (double *)malloc((size_t)side_vcount * 3u * sizeof(double));
	verts = (struct model_vertex_uncompressed *)calloc((size_t)total_vcount, sizeof(*verts));
	tris = (unsigned short *)malloc((size_t)total_tcount * 3u * sizeof(unsigned short));
	if (!up_xyz || !edge_xyz || !side_xyz || !verts || !tris)
	{
		pk_safe_free(up_xyz);
		pk_safe_free(edge_xyz);
		pk_safe_free(side_xyz);
		pk_safe_free(verts);
		pk_safe_free(tris);
		return 0;
	}

	/* --- Part A: Top sculpted lid grid (nx x ny) --- */
	for (iy = 0; iy < ny; iy++)
	{
		double b = -1.0 + 2.0 * (double)iy / (double)(ny - 1);
		for (ix = 0; ix < nx; ix++)
		{
			double a = -1.0 + 2.0 * (double)ix / (double)(nx - 1);
			double x, y, z, u, v;
			long idx = iy * nx + ix;

			pk_health_top_point(a, b, &x, &y, &z, &u, &v);
			up_xyz[idx * 3 + 0] = x;
			up_xyz[idx * 3 + 1] = y;
			up_xyz[idx * 3 + 2] = z;

			verts[idx].position.x = (real)(x * 0.001);
			verts[idx].position.y = (real)(y * 0.001);
			verts[idx].position.z = (real)(z * 0.001);
			verts[idx].texcoord.x = (real)((u / 256.0) * inv_su);
			verts[idx].texcoord.y = (real)((v / 256.0) * inv_sv);
			verts[idx].nodes[0] = node0;
			verts[idx].nodes[1] = node1;
			verts[idx].node_weights[0] = w0;
			verts[idx].node_weights[1] = w1;
		}
	}

	/* Exact fine central-difference normals for top lid (captures sub-mm cross/cup bevels). */
	for (iy = 0; iy < ny; iy++)
	{
		double b = -1.0 + 2.0 * (double)iy / (double)(ny - 1);
		double db = 0.004;
		double bm = pk_max(-1.0, b - db);
		double bp = pk_min(1.0, b + db);
		for (ix = 0; ix < nx; ix++)
		{
			double a = -1.0 + 2.0 * (double)ix / (double)(nx - 1);
			double da = 0.004;
			double am = pk_max(-1.0, a - da);
			double ap = pk_min(1.0, a + da);
			double xm, ym, zm, xp, yp, zp;
			double dax, day, daz, dbx, dby, dbz, gnx, gny, gnz;
			long idx = iy * nx + ix;

			pk_health_top_point(am, b, &xm, &ym, &zm, NULL, NULL);
			pk_health_top_point(ap, b, &xp, &yp, &zp, NULL, NULL);
			dax = xp - xm; day = yp - ym; daz = zp - zm;

			pk_health_top_point(a, bm, &xm, &ym, &zm, NULL, NULL);
			pk_health_top_point(a, bp, &xp, &yp, &zp, NULL, NULL);
			dbx = xp - xm; dby = yp - ym; dbz = zp - zm;

			pk_vec3_cross(dax, day, daz, dbx, dby, dbz, &gnx, &gny, &gnz);
			pk_vec3_normalize(&gnx, &gny, &gnz, 0.0, 0.0, 1.0);
			verts[idx].normal.i = (real)gnx;
			verts[idx].normal.j = (real)gny;
			verts[idx].normal.k = (real)gnz;
		}
	}

	/* Top lid triangles (Halo CW outward). */
	for (iy = 0; iy < ny - 1; iy++)
	{
		for (ix = 0; ix < nx - 1; ix++)
		{
			unsigned short v00 = (unsigned short)(iy * nx + ix);
			unsigned short v10 = (unsigned short)(iy * nx + ix + 1);
			unsigned short v01 = (unsigned short)((iy + 1) * nx + ix);
			unsigned short v11 = (unsigned short)((iy + 1) * nx + ix + 1);
			unsigned short *t0 = &tris[tcur * 3];
			unsigned short *t1;
			double nx_avg = (double)verts[v00].normal.i + (double)verts[v10].normal.i + (double)verts[v11].normal.i;
			double ny_avg = (double)verts[v00].normal.j + (double)verts[v10].normal.j + (double)verts[v11].normal.j;
			double nz_avg = (double)verts[v00].normal.k + (double)verts[v10].normal.k + (double)verts[v11].normal.k;

			t0[0] = v00; t0[1] = v11; t0[2] = v10;
			pk_orient_tri_cw(t0, verts, nx_avg, ny_avg, nz_avg);
			tcur++;

			t1 = &tris[tcur * 3];
			nx_avg = (double)verts[v00].normal.i + (double)verts[v01].normal.i + (double)verts[v11].normal.i;
			ny_avg = (double)verts[v00].normal.j + (double)verts[v01].normal.j + (double)verts[v11].normal.j;
			nz_avg = (double)verts[v00].normal.k + (double)verts[v01].normal.k + (double)verts[v11].normal.k;
			t1[0] = v00; t1[1] = v01; t1[2] = v11;
			pk_orient_tri_cw(t1, verts, nx_avg, ny_avg, nz_avg);
			tcur++;
		}
	}

	/* --- Extract CCW perimeter contour of top lid --- */
	ip = 0;
	for (ix = 0; ix < nx - 1; ix++, ip++)
	{
		long idx = 0 * nx + ix;
		edge_xyz[ip * 3 + 0] = up_xyz[idx * 3 + 0];
		edge_xyz[ip * 3 + 1] = up_xyz[idx * 3 + 1];
		edge_xyz[ip * 3 + 2] = up_xyz[idx * 3 + 2];
	}
	for (iy = 0; iy < ny - 1; iy++, ip++)
	{
		long idx = iy * nx + (nx - 1);
		edge_xyz[ip * 3 + 0] = up_xyz[idx * 3 + 0];
		edge_xyz[ip * 3 + 1] = up_xyz[idx * 3 + 1];
		edge_xyz[ip * 3 + 2] = up_xyz[idx * 3 + 2];
	}
	for (ix = nx - 1; ix > 0; ix--, ip++)
	{
		long idx = (ny - 1) * nx + ix;
		edge_xyz[ip * 3 + 0] = up_xyz[idx * 3 + 0];
		edge_xyz[ip * 3 + 1] = up_xyz[idx * 3 + 1];
		edge_xyz[ip * 3 + 2] = up_xyz[idx * 3 + 2];
	}
	for (iy = ny - 1; iy > 0; iy--, ip++)
	{
		long idx = iy * nx + 0;
		edge_xyz[ip * 3 + 0] = up_xyz[idx * 3 + 0];
		edge_xyz[ip * 3 + 1] = up_xyz[idx * 3 + 1];
		edge_xyz[ip * 3 + 2] = up_xyz[idx * 3 + 2];
	}
	edge_xyz[perim * 3 + 0] = edge_xyz[0];
	edge_xyz[perim * 3 + 1] = edge_xyz[1];
	edge_xyz[perim * 3 + 2] = edge_xyz[2];

	/* --- Part B: Sculpted octagonal side wall (nz x (perim + 1)) --- */
	side_base = top_vcount;
	for (iz = 0; iz < nz; iz++)
	{
		double level = (double)iz / (double)(nz - 1);
		for (ip = 0; ip <= perim; ip++)
		{
			double ex = edge_xyz[ip * 3 + 0];
			double ey = edge_xyz[ip * 3 + 1];
			double top_z = edge_xyz[ip * 3 + 2];
			double h = top_z * level + 20.0 * (1.0 - level);
			double inset = pk_health_side_inset(ex, ey, top_z, h);
			double rlen = pk_max(pk_hypot2(ex, ey), 1.0e-9);
			double dx = ex / rlen;
			double dy = ey / rlen;
			double sx = ex - dx * inset;
			double sy = ey - dy * inset;
			double su = 106.6 + sy * 1.0537;
			double sv = 211.6 + (60.0 - h) * 1.054;
			long sidx = iz * (perim + 1) + ip;
			long vidx = side_base + sidx;

			side_xyz[sidx * 3 + 0] = sx;
			side_xyz[sidx * 3 + 1] = sy;
			side_xyz[sidx * 3 + 2] = h;

			verts[vidx].position.x = (real)(sx * 0.001);
			verts[vidx].position.y = (real)(sy * 0.001);
			verts[vidx].position.z = (real)(h * 0.001);
			verts[vidx].texcoord.x = (real)((su / 256.0) * inv_su);
			verts[vidx].texcoord.y = (real)((sv / 256.0) * inv_sv);
			verts[vidx].nodes[0] = node0;
			verts[vidx].nodes[1] = node1;
			verts[vidx].node_weights[0] = w0;
			verts[vidx].node_weights[1] = w1;
		}
	}

	/* Side wall smooth normals (fine vertical finite difference for crisp rib/gasket lighting). */
	for (iz = 0; iz < nz; iz++)
	{
		double level = (double)iz / (double)(nz - 1);
		for (ip = 0; ip <= perim; ip++)
		{
			long ip_prev = (ip == 0) ? (perim - 1) : (ip - 1);
			long ip_next = (ip == perim) ? 1 : (ip + 1);
			long s_prev = iz * (perim + 1) + ip_prev;
			long s_next = iz * (perim + 1) + ip_next;
			double ex = edge_xyz[ip * 3 + 0];
			double ey = edge_xyz[ip * 3 + 1];
			double top_z = edge_xyz[ip * 3 + 2];
			double h = top_z * level + 20.0 * (1.0 - level);
			double rlen = pk_max(pk_hypot2(ex, ey), 1.0e-9);
			double dx = ex / rlen;
			double dy = ey / rlen;
			double dh = 0.20;
			double hm = pk_max(20.0, h - dh);
			double hp = pk_min(top_z, h + dh);
			double ins_m = pk_health_side_inset(ex, ey, top_z, hm);
			double ins_p = pk_health_side_inset(ex, ey, top_z, hp);
			double tpx = side_xyz[s_next * 3 + 0] - side_xyz[s_prev * 3 + 0];
			double tpy = side_xyz[s_next * 3 + 1] - side_xyz[s_prev * 3 + 1];
			double tpz = side_xyz[s_next * 3 + 2] - side_xyz[s_prev * 3 + 2];
			double tzx = -dx * (ins_p - ins_m);
			double tzy = -dy * (ins_p - ins_m);
			double tzz = hp - hm;
			double gnx, gny, gnz;
			long vidx = side_base + iz * (perim + 1) + ip;

			pk_vec3_cross(tpx, tpy, tpz, tzx, tzy, tzz, &gnx, &gny, &gnz);
			pk_vec3_normalize(&gnx, &gny, &gnz, dx, dy, 0.0);
			verts[vidx].normal.i = (real)gnx;
			verts[vidx].normal.j = (real)gny;
			verts[vidx].normal.k = (real)gnz;
		}
	}

	/* Side wall triangles (Halo CW outward). */
	for (iz = 0; iz < nz - 1; iz++)
	{
		for (ip = 0; ip < perim; ip++)
		{
			unsigned short v00 = (unsigned short)(side_base + iz * (perim + 1) + ip);
			unsigned short v10 = (unsigned short)(side_base + iz * (perim + 1) + ip + 1);
			unsigned short v01 = (unsigned short)(side_base + (iz + 1) * (perim + 1) + ip);
			unsigned short v11 = (unsigned short)(side_base + (iz + 1) * (perim + 1) + ip + 1);
			unsigned short *t0 = &tris[tcur * 3];
			unsigned short *t1;
			double nx_avg = (double)verts[v00].normal.i + (double)verts[v10].normal.i + (double)verts[v11].normal.i;
			double ny_avg = (double)verts[v00].normal.j + (double)verts[v10].normal.j + (double)verts[v11].normal.j;
			double nz_avg = (double)verts[v00].normal.k + (double)verts[v10].normal.k + (double)verts[v11].normal.k;

			t0[0] = v00; t0[1] = v11; t0[2] = v10;
			pk_orient_tri_cw(t0, verts, nx_avg, ny_avg, nz_avg);
			tcur++;

			t1 = &tris[tcur * 3];
			nx_avg = (double)verts[v00].normal.i + (double)verts[v01].normal.i + (double)verts[v11].normal.i;
			ny_avg = (double)verts[v00].normal.j + (double)verts[v01].normal.j + (double)verts[v11].normal.j;
			nz_avg = (double)verts[v00].normal.k + (double)verts[v01].normal.k + (double)verts[v11].normal.k;
			t1[0] = v00; t1[1] = v01; t1[2] = v11;
			pk_orient_tri_cw(t1, verts, nx_avg, ny_avg, nz_avg);
			tcur++;
		}
	}

	/* --- Part C: Watertight octagonal bottom tray (outer rim z=20 -> inner z=0 -> center) --- */
	bot_outer_base = side_base + side_vcount;
	bot_inner_base = bot_outer_base + perim;
	bot_center_idx = bot_inner_base + perim;

	for (ip = 0; ip < perim; ip++)
	{
		double ex = edge_xyz[ip * 3 + 0];
		double ey = edge_xyz[ip * 3 + 1];
		double sx_lim = (fabs(ex) > 1.0e-6) ? (40.0 / fabs(ex)) : 1.0;
		double sy_lim = (fabs(ey) > 1.0e-6) ? (37.31 / fabs(ey)) : 1.0;
		double sc = pk_min(1.0, pk_min(sx_lim, sy_lim));
		double ix_mm = ex * sc;
		double iy_mm = ey * sc;
		double rdx = ex - ix_mm;
		double rdy = ey - iy_mm;
		double rdz = 20.0;
		double rlen = pk_max(pk_hypot2(rdx, rdy), 1.0e-6);
		double slope_nx = (rdx / rlen) * (rdz / pk_hypot2(rlen, rdz));
		double slope_ny = (rdy / rlen) * (rdz / pk_hypot2(rlen, rdz));
		double slope_nz = -(rlen / pk_hypot2(rlen, rdz));
		double bu_out = 230.0 + 17.0 * pk_clamp(ey / 100.0, -1.0, 1.0);
		double bv_out = 190.0 + 13.0 * pk_clamp(ex / 80.0, -1.0, 1.0);
		double bu_in = 230.0 + 17.0 * pk_clamp(iy_mm / 100.0, -1.0, 1.0);
		double bv_in = 190.0 + 13.0 * pk_clamp(ix_mm / 80.0, -1.0, 1.0);
		long vo = bot_outer_base + ip;
		long vi = bot_inner_base + ip;

		pk_vec3_normalize(&slope_nx, &slope_ny, &slope_nz, 0.0, 0.0, -1.0);

		verts[vo].position.x = (real)(ex * 0.001);
		verts[vo].position.y = (real)(ey * 0.001);
		verts[vo].position.z = (real)(20.0 * 0.001);
		verts[vo].normal.i = (real)slope_nx;
		verts[vo].normal.j = (real)slope_ny;
		verts[vo].normal.k = (real)slope_nz;
		verts[vo].texcoord.x = (real)((bu_out / 256.0) * inv_su);
		verts[vo].texcoord.y = (real)((bv_out / 256.0) * inv_sv);
		verts[vo].nodes[0] = node0;
		verts[vo].nodes[1] = node1;
		verts[vo].node_weights[0] = w0;
		verts[vo].node_weights[1] = w1;

		verts[vi].position.x = (real)(ix_mm * 0.001);
		verts[vi].position.y = (real)(iy_mm * 0.001);
		verts[vi].position.z = 0.0f;
		verts[vi].normal.i = 0.0f;
		verts[vi].normal.j = 0.0f;
		verts[vi].normal.k = -1.0f;
		verts[vi].texcoord.x = (real)((bu_in / 256.0) * inv_su);
		verts[vi].texcoord.y = (real)((bv_in / 256.0) * inv_sv);
		verts[vi].nodes[0] = node0;
		verts[vi].nodes[1] = node1;
		verts[vi].node_weights[0] = w0;
		verts[vi].node_weights[1] = w1;
	}

	verts[bot_center_idx].position.x = 0.0f;
	verts[bot_center_idx].position.y = 0.0f;
	verts[bot_center_idx].position.z = 0.0f;
	verts[bot_center_idx].normal.i = 0.0f;
	verts[bot_center_idx].normal.j = 0.0f;
	verts[bot_center_idx].normal.k = -1.0f;
	verts[bot_center_idx].texcoord.x = (real)((230.0 / 256.0) * inv_su);
	verts[bot_center_idx].texcoord.y = (real)((190.0 / 256.0) * inv_sv);
	verts[bot_center_idx].nodes[0] = node0;
	verts[bot_center_idx].nodes[1] = node1;
	verts[bot_center_idx].node_weights[0] = w0;
	verts[bot_center_idx].node_weights[1] = w1;

	for (ip = 0; ip < perim; ip++)
	{
		long ip_next = (ip + 1 == perim) ? 0 : (ip + 1);
		unsigned short o0 = (unsigned short)(bot_outer_base + ip);
		unsigned short o1 = (unsigned short)(bot_outer_base + ip_next);
		unsigned short i0 = (unsigned short)(bot_inner_base + ip);
		unsigned short i1 = (unsigned short)(bot_inner_base + ip_next);
		unsigned short vc = (unsigned short)bot_center_idx;
		unsigned short *t0 = &tris[tcur * 3];
		unsigned short *t1;
		unsigned short *t2;

		t0[0] = o0; t0[1] = o1; t0[2] = i1;
		pk_orient_tri_cw(t0, verts,
			(double)verts[o0].normal.i + (double)verts[o1].normal.i,
			(double)verts[o0].normal.j + (double)verts[o1].normal.j,
			(double)verts[o0].normal.k + (double)verts[o1].normal.k - 1.0);
		tcur++;

		t1 = &tris[tcur * 3];
		t1[0] = o0; t1[1] = i1; t1[2] = i0;
		pk_orient_tri_cw(t1, verts,
			(double)verts[o0].normal.i,
			(double)verts[o0].normal.j,
			(double)verts[o0].normal.k - 2.0);
		tcur++;

		t2 = &tris[tcur * 3];
		t2[0] = i0; t2[1] = i1; t2[2] = vc;
		pk_orient_tri_cw(t2, verts, 0.0, 0.0, -1.0);
		tcur++;
	}

	pk_recompute_tbn(verts, total_vcount, tris, tcur);

	pk_safe_free(up_xyz);
	pk_safe_free(edge_xyz);
	pk_safe_free(side_xyz);

	*out_verts = verts;
	*out_vcount = total_vcount;
	*out_tris = tris;
	*out_tcount = tcur;
	return 1;
}

/* ---------- 2. Active Camouflage & Overshield Core (power.py spherical refinement) */

struct pk_edge_entry
{
	unsigned int key_a;
	unsigned int key_b;
	long mid_idx;
};

static unsigned int pk_hash_edge(unsigned int a, unsigned int b)
{
	unsigned int h = a * 73856093u ^ b * 19349663u;
	h ^= (h >> 16);
	h *= 0x7feb352du;
	h ^= (h >> 15);
	return h;
}

static long pk_edge_get_or_insert(
	struct pk_edge_entry *table,
	size_t mask,
	unsigned short a,
	unsigned short b,
	struct model_vertex_uncompressed *verts,
	long *io_vcount,
	long max_verts,
	double cx, double cy, double cz,
	double radius)
{
	unsigned int ka = (a < b) ? (unsigned int)a : (unsigned int)b;
	unsigned int kb = (a < b) ? (unsigned int)b : (unsigned int)a;
	size_t slot = (size_t)pk_hash_edge(ka, kb) & mask;
	size_t step;

	for (step = 0; step <= mask; step++)
	{
		struct pk_edge_entry *e = &table[slot];
		if (e->mid_idx < 0)
		{
			long idx;
			double mx, my, mz, nx, ny, nz;
			struct model_vertex_uncompressed *dst;
			struct model_vertex_uncompressed const *va = &verts[a];
			struct model_vertex_uncompressed const *vb = &verts[b];

			if (*io_vcount >= max_verts)
				return -1;
			idx = (*io_vcount)++;
			dst = &verts[idx];
			mx = 0.5 * ((double)va->position.x + (double)vb->position.x);
			my = 0.5 * ((double)va->position.y + (double)vb->position.y);
			mz = 0.5 * ((double)va->position.z + (double)vb->position.z);
			nx = mx - cx;
			ny = my - cy;
			nz = mz - cz;
			pk_vec3_normalize(&nx, &ny, &nz, 0.0, 0.0, 1.0);
			dst->position.x = (real)(cx + nx * radius);
			dst->position.y = (real)(cy + ny * radius);
			dst->position.z = (real)(cz + nz * radius);
			dst->normal.i = (real)nx;
			dst->normal.j = (real)ny;
			dst->normal.k = (real)nz;
			dst->tangent = va->tangent;
			dst->binormal = va->binormal;
			dst->texcoord.x = (real)(0.5 * ((double)va->texcoord.x + (double)vb->texcoord.x));
			dst->texcoord.y = (real)(0.5 * ((double)va->texcoord.y + (double)vb->texcoord.y));
			dst->nodes[0] = va->nodes[0];
			dst->nodes[1] = va->nodes[1];
			dst->node_weights[0] = va->node_weights[0];
			dst->node_weights[1] = va->node_weights[1];

			e->key_a = ka;
			e->key_b = kb;
			e->mid_idx = idx;
			return idx;
		}
		if (e->key_a == ka && e->key_b == kb)
			return e->mid_idx;
		slot = (slot + 1u) & mask;
	}
	return -1;
}

static int pk_refine_core(
	struct model_vertex_uncompressed const *in_verts,
	long in_vcount,
	unsigned short const *in_tris,
	long in_tcount,
	int lod_slot,
	struct model_vertex_uncompressed **out_verts,
	long *out_vcount,
	unsigned short **out_tris,
	long *out_tcount)
{
	double minx = DBL_MAX, maxx = -DBL_MAX;
	double miny = DBL_MAX, maxy = -DBL_MAX;
	double minz = DBL_MAX, maxz = -DBL_MAX;
	double cx, cy, cz, r_sum = 0.0, radius;
	long i, pass, passes;
	long cur_vcount, cur_tcount;
	struct model_vertex_uncompressed *cur_verts = NULL;
	unsigned short *cur_tris = NULL;

	if (in_tcount < 20 || in_vcount < 12)
		return 0;

	for (i = 0; i < in_vcount; i++)
	{
		double px = (double)in_verts[i].position.x;
		double py = (double)in_verts[i].position.y;
		double pz = (double)in_verts[i].position.z;
		if (px < minx) minx = px;
		if (px > maxx) maxx = px;
		if (py < miny) miny = py;
		if (py > maxy) maxy = py;
		if (pz < minz) minz = pz;
		if (pz > maxz) maxz = pz;
	}
	cx = 0.5 * (minx + maxx);
	cy = 0.5 * (miny + maxy);
	cz = 0.5 * (minz + maxz);
	for (i = 0; i < in_vcount; i++)
	{
		double dx = (double)in_verts[i].position.x - cx;
		double dy = (double)in_verts[i].position.y - cy;
		double dz = (double)in_verts[i].position.z - cz;
		r_sum += sqrt(dx * dx + dy * dy + dz * dz);
	}
	radius = r_sum / (double)in_vcount;
	if (radius < 0.03 || radius > 0.16)
		return 0;

	/* 1 pass (180 -> 720 tris) gives a smooth <1cm-edge sphere for a 7cm core
	 * while keeping transparent glowing BLAS/light-tree triangle count 16x leaner
	 * than 3-pass (11,520 tris/core, which cost +8ms GPU on maps with Camo+Overshield). */
	passes = 1;
	while (passes > 1 && (in_tcount << (2 * passes)) > 16000)
		passes--;

	cur_vcount = in_vcount;
	cur_tcount = in_tcount;
	cur_verts = (struct model_vertex_uncompressed *)malloc((size_t)cur_vcount * sizeof(*cur_verts));
	cur_tris = (unsigned short *)malloc((size_t)cur_tcount * 3u * sizeof(unsigned short));
	if (!cur_verts || !cur_tris)
	{
		pk_safe_free(cur_verts);
		pk_safe_free(cur_tris);
		return 0;
	}
	memcpy(cur_verts, in_verts, (size_t)cur_vcount * sizeof(*cur_verts));
	memcpy(cur_tris, in_tris, (size_t)cur_tcount * 3u * sizeof(unsigned short));

	/* Project base vertices onto exact sphere (matching power.py). */
	for (i = 0; i < cur_vcount; i++)
	{
		double nx = (double)cur_verts[i].position.x - cx;
		double ny = (double)cur_verts[i].position.y - cy;
		double nz = (double)cur_verts[i].position.z - cz;
		pk_vec3_normalize(&nx, &ny, &nz, 0.0, 0.0, 1.0);
		cur_verts[i].position.x = (real)(cx + nx * radius);
		cur_verts[i].position.y = (real)(cy + ny * radius);
		cur_verts[i].position.z = (real)(cz + nz * radius);
		cur_verts[i].normal.i = (real)nx;
		cur_verts[i].normal.j = (real)ny;
		cur_verts[i].normal.k = (real)nz;
	}

	for (pass = 0; pass < passes; pass++)
	{
		long next_tcount = cur_tcount * 4;
		long max_v = cur_vcount + cur_tcount * 3;
		size_t hcap = 16u;
		struct pk_edge_entry *htable = NULL;
		struct model_vertex_uncompressed *next_verts = NULL;
		unsigned short *next_tris = NULL;
		long nv = cur_vcount;
		long t;

		if (max_v > PK_MAX_VERTS)
			max_v = PK_MAX_VERTS;
		while (hcap < (size_t)cur_tcount * 6u)
			hcap <<= 1u;

		htable = (struct pk_edge_entry *)malloc(hcap * sizeof(*htable));
		next_verts = (struct model_vertex_uncompressed *)malloc((size_t)max_v * sizeof(*next_verts));
		next_tris = (unsigned short *)malloc((size_t)next_tcount * 3u * sizeof(unsigned short));
		if (!htable || !next_verts || !next_tris)
		{
			pk_safe_free(htable);
			pk_safe_free(next_verts);
			pk_safe_free(next_tris);
			pk_safe_free(cur_verts);
			pk_safe_free(cur_tris);
			return 0;
		}
		for (i = 0; i < (long)hcap; i++)
		{
			htable[i].key_a = 0u;
			htable[i].key_b = 0u;
			htable[i].mid_idx = -1;
		}
		memcpy(next_verts, cur_verts, (size_t)cur_vcount * sizeof(*next_verts));

		for (t = 0; t < cur_tcount; t++)
		{
			unsigned short a = cur_tris[t * 3 + 0];
			unsigned short b = cur_tris[t * 3 + 1];
			unsigned short c = cur_tris[t * 3 + 2];
			long ab = pk_edge_get_or_insert(htable, hcap - 1u, a, b, next_verts, &nv, max_v, cx, cy, cz, radius);
			long bc = pk_edge_get_or_insert(htable, hcap - 1u, b, c, next_verts, &nv, max_v, cx, cy, cz, radius);
			long ca = pk_edge_get_or_insert(htable, hcap - 1u, c, a, next_verts, &nv, max_v, cx, cy, cz, radius);
			unsigned short *dst = &next_tris[t * 12];

			if (ab < 0 || bc < 0 || ca < 0)
			{
				pk_safe_free(htable);
				pk_safe_free(next_verts);
				pk_safe_free(next_tris);
				pk_safe_free(cur_verts);
				pk_safe_free(cur_tris);
				return 0;
			}
			dst[0] = a;                  dst[1] = (unsigned short)ab; dst[2] = (unsigned short)ca;
			dst[3] = (unsigned short)ab; dst[4] = b;                  dst[5] = (unsigned short)bc;
			dst[6] = (unsigned short)ca; dst[7] = (unsigned short)bc; dst[8] = c;
			dst[9] = (unsigned short)ab; dst[10] = (unsigned short)bc; dst[11] = (unsigned short)ca;
		}

		pk_safe_free(htable);
		pk_safe_free(cur_verts);
		pk_safe_free(cur_tris);
		cur_verts = next_verts;
		cur_tris = next_tris;
		cur_vcount = nv;
		cur_tcount = next_tcount;
	}

	pk_recompute_tbn(cur_verts, cur_vcount, cur_tris, cur_tcount);

	*out_verts = cur_verts;
	*out_vcount = cur_vcount;
	*out_tris = cur_tris;
	*out_tcount = cur_tcount;
	return 1;
}

/* ---------- 3. Active Camouflage & Overshield Glass (emissive/shell.py port) */

struct pk_plane
{
	double nx, ny, nz;
	double d;
};

struct pk_pt3
{
	double x, y, z;
};

struct pk_face_vert
{
	double x, y, z;
	double u2d, v2d;
};

static int pk_solve_3planes(
	struct pk_plane const *p0,
	struct pk_plane const *p1,
	struct pk_plane const *p2,
	struct pk_pt3 *out)
{
	double c12x, c12y, c12z;
	double c20x, c20y, c20z;
	double c01x, c01y, c01z;
	double det, inv;

	pk_vec3_cross(p1->nx, p1->ny, p1->nz, p2->nx, p2->ny, p2->nz, &c12x, &c12y, &c12z);
	det = pk_vec3_dot(p0->nx, p0->ny, p0->nz, c12x, c12y, c12z);
	if (fabs(det) <= 1.0e-7)
		return 0;
	pk_vec3_cross(p2->nx, p2->ny, p2->nz, p0->nx, p0->ny, p0->nz, &c20x, &c20y, &c20z);
	pk_vec3_cross(p0->nx, p0->ny, p0->nz, p1->nx, p1->ny, p1->nz, &c01x, &c01y, &c01z);
	inv = 1.0 / det;
	out->x = (p0->d * c12x + p1->d * c20x + p2->d * c01x) * inv;
	out->y = (p0->d * c12y + p1->d * c20y + p2->d * c01y) * inv;
	out->z = (p0->d * c12z + p1->d * c20z + p2->d * c01z) * inv;
	return 1;
}

/* Deterministic CCW polygon vertex ordering around plane normal (zero atan2). */
static int pk_cmp_ccw_2d(struct pk_face_vert const *a, struct pk_face_vert const *b)
{
	int ha = (a->v2d < 0.0 || (a->v2d == 0.0 && a->u2d < 0.0)) ? 1 : 0;
	int hb = (b->v2d < 0.0 || (b->v2d == 0.0 && b->u2d < 0.0)) ? 1 : 0;
	double cross;
	if (ha != hb)
		return (ha < hb) ? -1 : 1;
	cross = a->u2d * b->v2d - a->v2d * b->u2d;
	if (cross > 0.0) return -1;
	if (cross < 0.0) return 1;
	return 0;
}

/* Project a 3D model-space point onto the best-aligned stock glass triangle to
 * synthesize clean raw UVs for beveled glass chamfers. */
static void pk_project_stock_uv(
	double px, double py, double pz,
	double nx, double ny, double nz,
	struct model_vertex_uncompressed const *in_verts,
	unsigned short const *in_tris,
	long in_tcount,
	double const *tri_nrm,
	real *out_u,
	real *out_v)
{
	long t, best_t = 0;
	double best_score = -1.0e30;
	struct model_vertex_uncompressed const *v0, *v1, *v2;
	double e0x, e0y, e0z, e1x, e1y, e1z, rpx, rpy, rpz;
	double d00, d01, d11, d20, d21, denom, b1, b2, b0;

	for (t = 0; t < in_tcount; t++)
	{
		double align = pk_vec3_dot(nx, ny, nz,
			tri_nrm[t * 3 + 0], tri_nrm[t * 3 + 1], tri_nrm[t * 3 + 2]);
		unsigned short i0 = in_tris[t * 3 + 0];
		unsigned short i1 = in_tris[t * 3 + 1];
		unsigned short i2 = in_tris[t * 3 + 2];
		double cx = ((double)in_verts[i0].position.x + (double)in_verts[i1].position.x + (double)in_verts[i2].position.x) * (1.0 / 3.0);
		double cy = ((double)in_verts[i0].position.y + (double)in_verts[i1].position.y + (double)in_verts[i2].position.y) * (1.0 / 3.0);
		double cz = ((double)in_verts[i0].position.z + (double)in_verts[i1].position.z + (double)in_verts[i2].position.z) * (1.0 / 3.0);
		double dx = px - cx, dy = py - cy, dz = pz - cz;
		double score = align * 10.0 - sqrt(dx * dx + dy * dy + dz * dz);
		if (score > best_score)
		{
			best_score = score;
			best_t = t;
		}
	}

	v0 = &in_verts[in_tris[best_t * 3 + 0]];
	v1 = &in_verts[in_tris[best_t * 3 + 1]];
	v2 = &in_verts[in_tris[best_t * 3 + 2]];
	e0x = (double)v1->position.x - (double)v0->position.x;
	e0y = (double)v1->position.y - (double)v0->position.y;
	e0z = (double)v1->position.z - (double)v0->position.z;
	e1x = (double)v2->position.x - (double)v0->position.x;
	e1y = (double)v2->position.y - (double)v0->position.y;
	e1z = (double)v2->position.z - (double)v0->position.z;
	rpx = px - (double)v0->position.x;
	rpy = py - (double)v0->position.y;
	rpz = pz - (double)v0->position.z;

	d00 = pk_vec3_dot(e0x, e0y, e0z, e0x, e0y, e0z);
	d01 = pk_vec3_dot(e0x, e0y, e0z, e1x, e1y, e1z);
	d11 = pk_vec3_dot(e1x, e1y, e1z, e1x, e1y, e1z);
	d20 = pk_vec3_dot(rpx, rpy, rpz, e0x, e0y, e0z);
	d21 = pk_vec3_dot(rpx, rpy, rpz, e1x, e1y, e1z);
	denom = d00 * d11 - d01 * d01;
	if (fabs(denom) > 1.0e-14)
	{
		b1 = (d11 * d20 - d01 * d21) / denom;
		b2 = (d00 * d21 - d01 * d20) / denom;
		b1 = pk_clamp(b1, -0.15, 1.15);
		b2 = pk_clamp(b2, -0.15, 1.15);
		b0 = 1.0 - b1 - b2;
		*out_u = (real)(b0 * (double)v0->texcoord.x + b1 * (double)v1->texcoord.x + b2 * (double)v2->texcoord.x);
		*out_v = (real)(b0 * (double)v0->texcoord.y + b1 * (double)v1->texcoord.y + b2 * (double)v2->texcoord.y);
	}
	else
	{
		*out_u = v0->texcoord.x;
		*out_v = v0->texcoord.y;
	}
}

static int pk_build_beveled_skin(
	struct pk_plane const *base_planes,
	int n_base,
	double inset,
	double radius,
	int reverse,
	struct model_vertex_uncompressed const *in_verts,
	unsigned short const *in_tris,
	long in_tcount,
	double const *tri_nrm,
	struct model_vertex_uncompressed *verts,
	long *io_vcount,
	long max_verts,
	unsigned short *tris,
	long *io_tcount,
	long max_tris)
{
	struct pk_plane planes[PK_MAX_PLANES];
	struct pk_pt3 pts[PK_MAX_POLY_VERTS];
	struct pk_face_vert fverts[PK_MAX_FACE_VERTS];
	int n_planes = 0;
	int n_pts = 0;
	int a, b, c, k, s;
	static const double t_vals[3] = { 0.25, 0.50, 0.75 };
	short node0 = in_verts[0].nodes[0];
	short node1 = in_verts[0].nodes[1];
	real w0 = in_verts[0].node_weights[0];
	real w1 = in_verts[0].node_weights[1];

	/* Base support planes offset inward by inset. */
	for (a = 0; a < n_base; a++)
	{
		if (n_planes >= PK_MAX_PLANES)
			return 0;
		planes[n_planes].nx = base_planes[a].nx;
		planes[n_planes].ny = base_planes[a].ny;
		planes[n_planes].nz = base_planes[a].nz;
		planes[n_planes].d = base_planes[a].d - inset;
		n_planes++;
	}

	/* Add 3 intermediate chamfer tangent planes per intersecting face pair. */
	for (a = 0; a < n_base; a++)
	{
		for (b = a + 1; b < n_base; b++)
		{
			double d_ab = pk_vec3_dot(
				base_planes[a].nx, base_planes[a].ny, base_planes[a].nz,
				base_planes[b].nx, base_planes[b].ny, base_planes[b].nz);
			if (d_ab < -0.5)
				continue;
			for (s = 0; s < 3; s++)
			{
				double t = t_vals[s];
				double hx = base_planes[a].nx * (1.0 - t) + base_planes[b].nx * t;
				double hy = base_planes[a].ny * (1.0 - t) + base_planes[b].ny * t;
				double hz = base_planes[a].nz * (1.0 - t) + base_planes[b].nz * t;
				double len = sqrt(hx * hx + hy * hy + hz * hz);
				double sa = base_planes[a].d - inset;
				double sb = base_planes[b].d - inset;
				if (len < 1.0e-9 || n_planes >= PK_MAX_PLANES)
					continue;
				planes[n_planes].nx = hx / len;
				planes[n_planes].ny = hy / len;
				planes[n_planes].nz = hz / len;
				planes[n_planes].d = ((1.0 - t) * sa + t * sb - radius) / len + radius;
				n_planes++;
			}
		}
	}

	/* Half-space intersection of all plane triplets. */
	for (a = 0; a < n_planes; a++)
	{
		for (b = a + 1; b < n_planes; b++)
		{
			for (c = b + 1; c < n_planes; c++)
			{
				struct pk_pt3 pt;
				int inside = 1;
				int dup = 0;
				if (!pk_solve_3planes(&planes[a], &planes[b], &planes[c], &pt))
					continue;
				for (k = 0; k < n_planes; k++)
				{
					double v = pk_vec3_dot(pt.x, pt.y, pt.z, planes[k].nx, planes[k].ny, planes[k].nz);
					if (v > planes[k].d + 1.0e-5)
					{
						inside = 0;
						break;
					}
				}
				if (!inside)
					continue;
				for (k = 0; k < n_pts; k++)
				{
					double dx = pt.x - pts[k].x;
					double dy = pt.y - pts[k].y;
					double dz = pt.z - pts[k].z;
					if (dx * dx + dy * dy + dz * dz < 1.0e-6)
					{
						dup = 1;
						break;
					}
				}
				if (!dup)
				{
					if (n_pts >= PK_MAX_POLY_VERTS)
						return 0;
					pts[n_pts++] = pt;
				}
			}
		}
	}

	if (n_pts < 4)
		return 0;

	/* Extract and triangulate each face of the convex polyhedron. */
	for (a = 0; a < n_planes; a++)
	{
		struct pk_plane const *pl = &planes[a];
		int nf = 0;
		double fcx = 0.0, fcy = 0.0, fcz = 0.0;
		double ax, ay, az, bx, by, bz;
		double snx, sny, snz;
		long start_v;

		for (k = 0; k < n_pts; k++)
		{
			double dist = fabs(pk_vec3_dot(pts[k].x, pts[k].y, pts[k].z, pl->nx, pl->ny, pl->nz) - pl->d);
			if (dist < 2.0e-4)
			{
				if (nf >= PK_MAX_FACE_VERTS)
					return 0;
				fverts[nf].x = pts[k].x;
				fverts[nf].y = pts[k].y;
				fverts[nf].z = pts[k].z;
				fcx += pts[k].x;
				fcy += pts[k].y;
				fcz += pts[k].z;
				nf++;
			}
		}
		if (nf < 3)
			continue;

		fcx /= (double)nf;
		fcy /= (double)nf;
		fcz /= (double)nf;

		ax = fverts[0].x - fcx;
		ay = fverts[0].y - fcy;
		az = fverts[0].z - fcz;
		pk_vec3_normalize(&ax, &ay, &az, 1.0, 0.0, 0.0);
		pk_vec3_cross(pl->nx, pl->ny, pl->nz, ax, ay, az, &bx, &by, &bz);
		pk_vec3_normalize(&bx, &by, &bz, 0.0, 1.0, 0.0);

		for (k = 0; k < nf; k++)
		{
			double sx = fverts[k].x - fcx;
			double sy = fverts[k].y - fcy;
			double sz = fverts[k].z - fcz;
			fverts[k].u2d = pk_vec3_dot(sx, sy, sz, ax, ay, az);
			fverts[k].v2d = pk_vec3_dot(sx, sy, sz, bx, by, bz);
		}

		/* Insertion sort into deterministic CCW order around pl->n. */
		for (k = 1; k < nf; k++)
		{
			struct pk_face_vert key = fverts[k];
			int j = k - 1;
			while (j >= 0 && pk_cmp_ccw_2d(&key, &fverts[j]) < 0)
			{
				fverts[j + 1] = fverts[j];
				j--;
			}
			fverts[j + 1] = key;
		}

		if (*io_vcount + nf > max_verts || *io_tcount + (nf - 2) > max_tris)
			return 0;

		snx = reverse ? -pl->nx : pl->nx;
		sny = reverse ? -pl->ny : pl->ny;
		snz = reverse ? -pl->nz : pl->nz;
		start_v = *io_vcount;

		for (k = 0; k < nf; k++)
		{
			struct model_vertex_uncompressed *v = &verts[(*io_vcount)++];
			double mx = fverts[k].x * 0.001;
			double my = fverts[k].y * 0.001;
			double mz = fverts[k].z * 0.001;
			v->position.x = (real)mx;
			v->position.y = (real)my;
			v->position.z = (real)mz;
			v->normal.i = (real)snx;
			v->normal.j = (real)sny;
			v->normal.k = (real)snz;
			pk_project_stock_uv(mx, my, mz, pl->nx, pl->ny, pl->nz,
				in_verts, in_tris, in_tcount, tri_nrm,
				&v->texcoord.x, &v->texcoord.y);
			v->nodes[0] = node0;
			v->nodes[1] = node1;
			v->node_weights[0] = w0;
			v->node_weights[1] = w1;
		}

		for (k = 1; k < nf - 1; k++)
		{
			unsigned short *tri = &tris[(*io_tcount) * 3];
			tri[0] = (unsigned short)start_v;
			tri[1] = (unsigned short)(start_v + k);
			tri[2] = (unsigned short)(start_v + k + 1);
			/* Enforce exact Halo CW front-face orientation relative to stored normal
			 * (+n for outer shell, -n for inner cavity). */
			pk_orient_tri_cw(tri, verts, snx, sny, snz);
			(*io_tcount)++;
		}
	}
	return 1;
}

static int pk_refine_glass(
	struct model_vertex_uncompressed const *in_verts,
	long in_vcount,
	unsigned short const *in_tris,
	long in_tcount,
	struct model_vertex_uncompressed **out_verts,
	long *out_vcount,
	unsigned short **out_tris,
	long *out_tcount)
{
	struct pk_plane base_planes[16];
	int n_base = 0;
	double cx = 0.0, cy = 0.0, cz = 0.0;
	double *tri_nrm = NULL;
	struct model_vertex_uncompressed *verts = NULL;
	unsigned short *tris = NULL;
	long i, t;
	long max_v = 2048;
	long max_t = 2048;
	long vcount = 0, tcount = 0;

	if (in_tcount < 4 || in_tcount > 32 || in_vcount < 4)
		return 0;

	for (i = 0; i < in_vcount; i++)
	{
		cx += (double)in_verts[i].position.x * 1000.0;
		cy += (double)in_verts[i].position.y * 1000.0;
		cz += (double)in_verts[i].position.z * 1000.0;
	}
	cx /= (double)in_vcount;
	cy /= (double)in_vcount;
	cz /= (double)in_vcount;

	tri_nrm = (double *)malloc((size_t)in_tcount * 3u * sizeof(double));
	if (!tri_nrm)
		return 0;

	for (t = 0; t < in_tcount; t++)
	{
		struct model_vertex_uncompressed const *v0 = &in_verts[in_tris[t * 3 + 0]];
		struct model_vertex_uncompressed const *v1 = &in_verts[in_tris[t * 3 + 1]];
		struct model_vertex_uncompressed const *v2 = &in_verts[in_tris[t * 3 + 2]];
		double ax = (double)v0->position.x * 1000.0;
		double ay = (double)v0->position.y * 1000.0;
		double az = (double)v0->position.z * 1000.0;
		double e1x = (double)v1->position.x * 1000.0 - ax;
		double e1y = (double)v1->position.y * 1000.0 - ay;
		double e1z = (double)v1->position.z * 1000.0 - az;
		double e2x = (double)v2->position.x * 1000.0 - ax;
		double e2y = (double)v2->position.y * 1000.0 - ay;
		double e2z = (double)v2->position.z * 1000.0 - az;
		double nx, ny, nz;
		int dup = 0;
		int k;

		pk_vec3_cross(e1x, e1y, e1z, e2x, e2y, e2z, &nx, &ny, &nz);
		if (nx * nx + ny * ny + nz * nz < 1.0e-12)
		{
			tri_nrm[t * 3 + 0] = 0.0;
			tri_nrm[t * 3 + 1] = 0.0;
			tri_nrm[t * 3 + 2] = 1.0;
			continue;
		}
		pk_vec3_normalize(&nx, &ny, &nz, 0.0, 0.0, 1.0);
		if (pk_vec3_dot(ax - cx, ay - cy, az - cz, nx, ny, nz) < 0.0)
		{
			nx = -nx; ny = -ny; nz = -nz;
		}
		tri_nrm[t * 3 + 0] = nx;
		tri_nrm[t * 3 + 1] = ny;
		tri_nrm[t * 3 + 2] = nz;

		for (k = 0; k < n_base; k++)
		{
			if (pk_vec3_dot(nx, ny, nz, base_planes[k].nx, base_planes[k].ny, base_planes[k].nz) > 0.9999)
			{
				dup = 1;
				break;
			}
		}
		if (!dup)
		{
			double max_d = -DBL_MAX;
			if (n_base >= 16)
			{
				pk_safe_free(tri_nrm);
				return 0;
			}
			for (i = 0; i < in_vcount; i++)
			{
				double d = pk_vec3_dot(
					(double)in_verts[i].position.x * 1000.0,
					(double)in_verts[i].position.y * 1000.0,
					(double)in_verts[i].position.z * 1000.0,
					nx, ny, nz);
				if (d > max_d) max_d = d;
			}
			base_planes[n_base].nx = nx;
			base_planes[n_base].ny = ny;
			base_planes[n_base].nz = nz;
			base_planes[n_base].d = max_d;
			n_base++;
		}
	}

	/* Guard: Camo pyramid has 5 support planes, Overshield cube has 6. */
	if (n_base != 5 && n_base != 6)
	{
		pk_safe_free(tri_nrm);
		return 0;
	}

	verts = (struct model_vertex_uncompressed *)calloc((size_t)max_v, sizeof(*verts));
	tris = (unsigned short *)malloc((size_t)max_t * 3u * sizeof(unsigned short));
	if (!verts || !tris)
	{
		pk_safe_free(tri_nrm);
		pk_safe_free(verts);
		pk_safe_free(tris);
		return 0;
	}

	/* Outer beveled glass wall (inset 0.0 mm, chamfer radius 3.35 mm, outward). */
	if (!pk_build_beveled_skin(base_planes, n_base, 0.0, 3.35, 0,
			in_verts, in_tris, in_tcount, tri_nrm,
			verts, &vcount, max_v, tris, &tcount, max_t))
	{
		pk_safe_free(tri_nrm);
		pk_safe_free(verts);
		pk_safe_free(tris);
		return 0;
	}

	/* Inner cavity glass wall (inset 2.72 mm, chamfer radius 0.89 mm, inward). */
	if (!pk_build_beveled_skin(base_planes, n_base, 2.72, 0.89, 1,
			in_verts, in_tris, in_tcount, tri_nrm,
			verts, &vcount, max_v, tris, &tcount, max_t))
	{
		pk_safe_free(tri_nrm);
		pk_safe_free(verts);
		pk_safe_free(tris);
		return 0;
	}

	pk_recompute_tbn(verts, vcount, tris, tcount);
	pk_safe_free(tri_nrm);

	*out_verts = verts;
	*out_vcount = vcount;
	*out_tris = tris;
	*out_tcount = tcount;
	return 1;
}

/* ---------- 4. Active Camouflage & Overshield Corner Frame (power.py normal easing) */

struct pk_pos_bucket
{
	long qx, qy, qz;
	double nx, ny, nz;
	int used;
};

static unsigned int pk_hash_qpos(long qx, long qy, long qz)
{
	unsigned int h = ((unsigned int)qx * 73856093u)
		^ ((unsigned int)qy * 19349663u)
		^ ((unsigned int)qz * 83492791u);
	h ^= (h >> 16);
	h *= 0x7feb352du;
	h ^= (h >> 15);
	return h;
}

static long pk_quant_mm2(double pos_model)
{
	/* Match power.py p_mm.round(2): 0.01 mm quantization = 100000x model units. */
	double v = pos_model * 100000.0;
	return (v >= 0.0) ? (long)(v + 0.5) : (long)(v - 0.5);
}

static int pk_refine_edge(
	struct model_vertex_uncompressed const *in_verts,
	long in_vcount,
	unsigned short const *in_tris,
	long in_tcount,
	struct model_vertex_uncompressed **out_verts,
	long *out_vcount,
	unsigned short **out_tris,
	long *out_tcount)
{
	size_t cap = 64u;
	struct pk_pos_bucket *buckets = NULL;
	struct model_vertex_uncompressed *verts = NULL;
	unsigned short *tris = NULL;
	long i;

	while (cap < (size_t)in_vcount * 4u)
		cap <<= 1u;

	buckets = (struct pk_pos_bucket *)calloc(cap, sizeof(*buckets));
	verts = (struct model_vertex_uncompressed *)malloc((size_t)in_vcount * sizeof(*verts));
	tris = (unsigned short *)malloc((size_t)in_tcount * 3u * sizeof(unsigned short));
	if (!buckets || !verts || !tris)
	{
		pk_safe_free(buckets);
		pk_safe_free(verts);
		pk_safe_free(tris);
		return 0;
	}
	memcpy(verts, in_verts, (size_t)in_vcount * sizeof(*verts));
	memcpy(tris, in_tris, (size_t)in_tcount * 3u * sizeof(unsigned short));

	/* Accumulate position-welded normals across UV-split hard corners. */
	for (i = 0; i < in_vcount; i++)
	{
		long qx = pk_quant_mm2((double)verts[i].position.x);
		long qy = pk_quant_mm2((double)verts[i].position.y);
		long qz = pk_quant_mm2((double)verts[i].position.z);
		size_t slot = (size_t)pk_hash_qpos(qx, qy, qz) & (cap - 1u);
		for (;;)
		{
			if (!buckets[slot].used)
			{
				buckets[slot].used = 1;
				buckets[slot].qx = qx;
				buckets[slot].qy = qy;
				buckets[slot].qz = qz;
				buckets[slot].nx = (double)verts[i].normal.i;
				buckets[slot].ny = (double)verts[i].normal.j;
				buckets[slot].nz = (double)verts[i].normal.k;
				break;
			}
			if (buckets[slot].qx == qx && buckets[slot].qy == qy && buckets[slot].qz == qz)
			{
				buckets[slot].nx += (double)verts[i].normal.i;
				buckets[slot].ny += (double)verts[i].normal.j;
				buckets[slot].nz += (double)verts[i].normal.k;
				break;
			}
			slot = (slot + 1u) & (cap - 1u);
		}
	}

	/* Blend each vertex normal: normalize(0.69 * authored + 0.31 * welded)
	 * and Gram-Schmidt re-orthogonalize tangent/binormal preserving handedness. */
	for (i = 0; i < in_vcount; i++)
	{
		long qx = pk_quant_mm2((double)verts[i].position.x);
		long qy = pk_quant_mm2((double)verts[i].position.y);
		long qz = pk_quant_mm2((double)verts[i].position.z);
		size_t slot = (size_t)pk_hash_qpos(qx, qy, qz) & (cap - 1u);
		double an_x = (double)verts[i].normal.i;
		double an_y = (double)verts[i].normal.j;
		double an_z = (double)verts[i].normal.k;
		double wn_x = an_x, wn_y = an_y, wn_z = an_z;
		double sn_x, sn_y, sn_z;
		double tx, ty, tz, bx, by, bz, d, cx, cy, cz, sgn;

		pk_vec3_normalize(&an_x, &an_y, &an_z, 0.0, 0.0, 1.0);
		for (;;)
		{
			if (!buckets[slot].used)
				break;
			if (buckets[slot].qx == qx && buckets[slot].qy == qy && buckets[slot].qz == qz)
			{
				wn_x = buckets[slot].nx;
				wn_y = buckets[slot].ny;
				wn_z = buckets[slot].nz;
				pk_vec3_normalize(&wn_x, &wn_y, &wn_z, an_x, an_y, an_z);
				break;
			}
			slot = (slot + 1u) & (cap - 1u);
		}

		sn_x = an_x * 0.69 + wn_x * 0.31;
		sn_y = an_y * 0.69 + wn_y * 0.31;
		sn_z = an_z * 0.69 + wn_z * 0.31;
		pk_vec3_normalize(&sn_x, &sn_y, &sn_z, an_x, an_y, an_z);

		tx = (double)verts[i].tangent.i;
		ty = (double)verts[i].tangent.j;
		tz = (double)verts[i].tangent.k;
		bx = (double)verts[i].binormal.i;
		by = (double)verts[i].binormal.j;
		bz = (double)verts[i].binormal.k;
		d = pk_vec3_dot(tx, ty, tz, sn_x, sn_y, sn_z);
		tx -= sn_x * d;
		ty -= sn_y * d;
		tz -= sn_z * d;
		if (tx * tx + ty * ty + tz * tz > 1.0e-12)
		{
			pk_vec3_normalize(&tx, &ty, &tz, 1.0, 0.0, 0.0);
		}
		else
		{
			double rx = (fabs(sn_z) < 0.9) ? 0.0 : 1.0;
			double rz = (fabs(sn_z) < 0.9) ? 1.0 : 0.0;
			pk_vec3_cross(rx, 0.0, rz, sn_x, sn_y, sn_z, &tx, &ty, &tz);
			pk_vec3_normalize(&tx, &ty, &tz, 1.0, 0.0, 0.0);
		}
		pk_vec3_cross(sn_x, sn_y, sn_z, tx, ty, tz, &cx, &cy, &cz);
		pk_vec3_normalize(&cx, &cy, &cz, 0.0, 1.0, 0.0);
		sgn = (pk_vec3_dot(cx, cy, cz, bx, by, bz) < 0.0) ? -1.0 : 1.0;

		verts[i].normal.i = (real)sn_x;
		verts[i].normal.j = (real)sn_y;
		verts[i].normal.k = (real)sn_z;
		verts[i].tangent.i = (real)tx;
		verts[i].tangent.j = (real)ty;
		verts[i].tangent.k = (real)tz;
		verts[i].binormal.i = (real)(cx * sgn);
		verts[i].binormal.j = (real)(cy * sgn);
		verts[i].binormal.k = (real)(cz * sgn);
	}

	pk_safe_free(buckets);

	*out_verts = verts;
	*out_vcount = in_vcount;
	*out_tris = tris;
	*out_tcount = in_tcount;
	return 1;
}

/* ---------- public entrypoint */

int scenery_pickups_refine_mesh(
	struct model_vertex_uncompressed const *in_verts,
	long in_vcount,
	unsigned short const *in_tris,
	long in_tcount,
	float uv_scale_u,
	float uv_scale_v,
	int part_kind,
	int lod_slot,
	struct model_vertex_uncompressed **out_verts,
	long *out_vcount,
	unsigned short **out_tris,
	long *out_tcount)
{
	if (!scenery_pickups_enabled())
		return 0;
	if (!in_verts || !in_tris || in_vcount < 3 || in_tcount < 1 || in_vcount >= PK_MAX_VERTS)
		return 0;
	if (!out_verts || !out_vcount || !out_tris || !out_tcount)
		return 0;

	*out_verts = NULL;
	*out_vcount = 0;
	*out_tris = NULL;
	*out_tcount = 0;

	switch (part_kind)
	{
	case SCENERY_PICKUP_PART_HEALTH_PACK:
		return pk_refine_health_pack(in_verts, in_vcount, uv_scale_u, uv_scale_v, lod_slot,
			out_verts, out_vcount, out_tris, out_tcount);

	case SCENERY_PICKUP_PART_CAMO_CORE:
	case SCENERY_PICKUP_PART_SHIELD_CORE:
		return pk_refine_core(in_verts, in_vcount, in_tris, in_tcount, lod_slot,
			out_verts, out_vcount, out_tris, out_tcount);

	case SCENERY_PICKUP_PART_CAMO_GLASS:
	case SCENERY_PICKUP_PART_SHIELD_GLASS:
		return pk_refine_glass(in_verts, in_vcount, in_tris, in_tcount,
			out_verts, out_vcount, out_tris, out_tcount);

	case SCENERY_PICKUP_PART_CAMO_EDGE:
	case SCENERY_PICKUP_PART_SHIELD_EDGE:
		return pk_refine_edge(in_verts, in_vcount, in_tris, in_tcount,
			out_verts, out_vcount, out_tris, out_tcount);

	default:
		return 0;
	}
}
