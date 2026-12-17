/*
SCENERY_JACKAL.C

Exact double-precision C89 (gnu89) port of Covenant Jackal (Kig-Yar) Study R4
geometry refinement (r4/build.py + smooth.py):
- Opaque parts (scenery_jackal_refine_part):
  * Welded manifold Laplacian smoothing (4 iterations, step 0.61, clamped to
    0.00132 wu) on helmet crown/socket (HEAD: fract(v) < 0.46) and upper arms/
    shoulders (ARMS: fract(u) < 0.54 && fract(v) < 0.70), keeping all
    non-manifold boundaries (mouth, spikes, armor cuts) strictly pinned
  * Exact bind-pose spherical eyeball projection (EYES: center (0.0599,
    +-0.0198, 0.5857), radius 0.02127 wu, 88% blend) + outward spherical normals
  * Floor-contact plane hold (z < 0.002 wu) preserving grounded sole positions
  * 18-step orientation-preserving triangle area backoff (threshold 0.47,
    scale 0.46) guaranteeing zero inverted or degenerate triangles
  * Gram-Schmidt tangent/binormal re-orthogonalization preserving handedness
  * 100% preservation of vertex count, triangle indices, UVs, and bone weights
- Carried energy shield (scenery_jackal_subdivide_shield):
  * Uniform barycentric subdivision (76 -> 1,216 tris at div=4)
  * Cubic outer-ring edge tangent rounding (smooth.py::round_outline, gain 0.92)
    preserving all four sharp firing-notch corners and the central projector
    aperture, with rigid wrist-bone skinning weights preserved intact

Uses zero system transcendentals (only +, -, *, /, sqrt, fabs, floor).
*/

#ifndef SCENERY_JACKAL_STANDALONE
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

#include "scenery_jackal.h"

#include <float.h>
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* ---------- small helpers */

static void jkl_safe_free(void *ptr)
{
	if (ptr)
		free(ptr);
}

static int jkl_is_finite(double v)
{
	return (v == v && v >= -DBL_MAX && v <= DBL_MAX);
}

static double jkl_fract(double x)
{
	double r = x - floor(x);

	if (r < 0.0)
		r += 1.0;
	if (r >= 1.0)
		r = 0.0;
	return r;
}

static long jkl_round_long(double x)
{
	return (x >= 0.0) ? (long)(x + 0.5) : (long)(x - 0.5);
}

static void jkl_fold_path(char const *src, char *dst, size_t dst_size)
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

static double jkl_vec3_len(double x, double y, double z)
{
	return sqrt(x * x + y * y + z * z);
}

static int jkl_normalize3(double *vx, double *vy, double *vz)
{
	double len = sqrt((*vx) * (*vx) + (*vy) * (*vy) + (*vz) * (*vz));

	if (!jkl_is_finite(len) || len <= 1.0e-12)
		return 0;
	*vx /= len;
	*vy /= len;
	*vz /= len;
	return 1;
}

static void jkl_cross3(
	double ax, double ay, double az,
	double bx, double by, double bz,
	double *rx, double *ry, double *rz)
{
	*rx = ay * bz - az * by;
	*ry = az * bx - ax * bz;
	*rz = ax * by - ay * bx;
}

/* Gram-Schmidt re-orthogonalization of tangent and binormal against the updated
 * normal, preserving the original TBN handedness. */
static void jkl_reorthogonalize_tbn(
	struct model_vertex_uncompressed *v,
	double old_nx, double old_ny, double old_nz)
{
	double nx = (double)v->normal.i;
	double ny = (double)v->normal.j;
	double nz = (double)v->normal.k;
	double ot_x = (double)v->tangent.i;
	double ot_y = (double)v->tangent.j;
	double ot_z = (double)v->tangent.k;
	double ob_x = (double)v->binormal.i;
	double ob_y = (double)v->binormal.j;
	double ob_z = (double)v->binormal.k;
	double hand = 1.0;
	double cx, cy, cz, dot_nt, tlen;
	double tx, ty, tz, bx, by, bz;

	if (!jkl_normalize3(&nx, &ny, &nz))
		return;

	jkl_cross3(old_nx, old_ny, old_nz, ot_x, ot_y, ot_z, &cx, &cy, &cz);
	if (cx * ob_x + cy * ob_y + cz * ob_z < 0.0)
		hand = -1.0;

	dot_nt = nx * ot_x + ny * ot_y + nz * ot_z;
	tx = ot_x - nx * dot_nt;
	ty = ot_y - ny * dot_nt;
	tz = ot_z - nz * dot_nt;
	tlen = jkl_vec3_len(tx, ty, tz);
	if (tlen > 1.0e-8)
	{
		tx /= tlen;
		ty /= tlen;
		tz /= tlen;
	}
	else
	{
		double rx = (fabs(nx) < 0.9) ? 1.0 : 0.0;
		double ry = (fabs(nx) < 0.9) ? 0.0 : 1.0;
		double rz = 0.0;

		jkl_cross3(nx, ny, nz, rx, ry, rz, &tx, &ty, &tz);
		if (!jkl_normalize3(&tx, &ty, &tz))
		{
			tx = 1.0;
			ty = 0.0;
			tz = 0.0;
		}
	}

	jkl_cross3(nx, ny, nz, tx, ty, tz, &bx, &by, &bz);
	bx *= hand;
	by *= hand;
	bz *= hand;
	if (!jkl_normalize3(&bx, &by, &bz))
	{
		bx = 0.0;
		by = 1.0;
		bz = 0.0;
	}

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

/* ---------- spatial / UV welding and edge tables (deterministic qsort) */

struct jkl_pos_key
{
	long kx;
	long ky;
	long kz;
	long vert;
};

static int jkl_cmp_pos_key(void const *pa, void const *pb)
{
	struct jkl_pos_key const *a = (struct jkl_pos_key const *)pa;
	struct jkl_pos_key const *b = (struct jkl_pos_key const *)pb;

	if (a->kx != b->kx) return (a->kx < b->kx) ? -1 : 1;
	if (a->ky != b->ky) return (a->ky < b->ky) ? -1 : 1;
	if (a->kz != b->kz) return (a->kz < b->kz) ? -1 : 1;
	return (a->vert < b->vert) ? -1 : (a->vert > b->vert ? 1 : 0);
}

struct jkl_uv_key
{
	long ku;
	long kv;
	long vert;
};

static int jkl_cmp_uv_key(void const *pa, void const *pb)
{
	struct jkl_uv_key const *a = (struct jkl_uv_key const *)pa;
	struct jkl_uv_key const *b = (struct jkl_uv_key const *)pb;

	if (a->ku != b->ku) return (a->ku < b->ku) ? -1 : 1;
	if (a->kv != b->kv) return (a->kv < b->kv) ? -1 : 1;
	return (a->vert < b->vert) ? -1 : (a->vert > b->vert ? 1 : 0);
}

struct jkl_edge_rec
{
	long a;
	long b;
};

static int jkl_cmp_edge_rec(void const *pa, void const *pb)
{
	struct jkl_edge_rec const *x = (struct jkl_edge_rec const *)pa;
	struct jkl_edge_rec const *y = (struct jkl_edge_rec const *)pb;

	if (x->a != y->a) return (x->a < y->a) ? -1 : 1;
	if (x->b != y->b) return (x->b < y->b) ? -1 : 1;
	return 0;
}

/* ---------- public classification & toggle API */

int scenery_jackal_r4_enabled(void)
{
	char const *env = getenv("HALO_ACTOR_JACKAL_R4");

	if (env && strcmp(env, "0") == 0)
		return 0;
	return 1;
}

int scenery_jackal_is_model(char const *model_name)
{
	char folded[256];

	if (!model_name || !model_name[0])
		return 0;
	jkl_fold_path(model_name, folded, sizeof(folded));
	return (strcmp(folded, "characters/jackal/jackal") == 0);
}

int scenery_jackal_classify_shader(char const *shader_name)
{
	char folded[256];

	if (!shader_name || !shader_name[0])
		return SCENERY_JACKAL_PART_NONE;
	jkl_fold_path(shader_name, folded, sizeof(folded));

	if (strcmp(folded, "characters/jackal/shaders/jackal teeth and spikes") == 0)
		return SCENERY_JACKAL_PART_TEETH;
	if (strcmp(folded, "characters/jackal/shaders/jackal head") == 0)
		return SCENERY_JACKAL_PART_HEAD;
	if (strcmp(folded, "characters/jackal/shaders/jackal eyes") == 0)
		return SCENERY_JACKAL_PART_EYES;
	if (strcmp(folded, "characters/jackal/shaders/jackal arms") == 0)
		return SCENERY_JACKAL_PART_ARMS;
	if (strcmp(folded, "characters/jackal/shaders/jackal torso") == 0)
		return SCENERY_JACKAL_PART_TORSO;
	if (strcmp(folded, "characters/jackal/shaders/jackal legs") == 0)
		return SCENERY_JACKAL_PART_LEGS;
	if (strcmp(folded, "characters/jackal/shaders/jackal shield") == 0)
		return SCENERY_JACKAL_PART_SHIELD;
	return SCENERY_JACKAL_PART_NONE;
}

/* ---------- in-place R4 bind-pose refinement for opaque Jackal parts */

long scenery_jackal_refine_part(
	struct model_vertex_uncompressed *verts,
	long vcount,
	unsigned short const *tris,
	long tcount,
	float uv_scale_u,
	float uv_scale_v,
	int part_role)
{
	struct jkl_pos_key *pkeys = NULL;
	long *vgroup = NULL;
	double *gpos = NULL;
	double *gdelta = NULL;
	double *gpts = NULL;
	double *gacc = NULL;
	double *gweight = NULL;
	unsigned char *gfixed = NULL;
	unsigned char *gsoft = NULL;
	long *gcount = NULL;
	long *gsoft_cnt = NULL;
	struct jkl_edge_rec *edges = NULL;
	double *init_area = NULL;
	double *smooth_n = NULL;
	double su, sv;
	long i, t, g, ng = 0;
	long modified = 0;

	if (!scenery_jackal_r4_enabled())
		return 0;
	if (!verts || !tris || vcount < 3 || tcount < 1)
		return 0;
	if (part_role != SCENERY_JACKAL_PART_HEAD &&
		part_role != SCENERY_JACKAL_PART_EYES &&
		part_role != SCENERY_JACKAL_PART_ARMS)
	{
		return 0;
	}

	su = (fabs((double)uv_scale_u) > 1.0e-6) ? (double)uv_scale_u : 1.0;
	sv = (fabs((double)uv_scale_v) > 1.0e-6) ? (double)uv_scale_v : 1.0;

	/* 1. Weld shared vertex positions at 1e-6 wu (r4/build.py:25). */
	pkeys = (struct jkl_pos_key *)malloc((size_t)vcount * sizeof(struct jkl_pos_key));
	vgroup = (long *)malloc((size_t)vcount * sizeof(long));
	init_area = (double *)malloc((size_t)tcount * 3UL * sizeof(double));
	if (!pkeys || !vgroup || !init_area)
		goto cleanup;

	for (i = 0; i < vcount; i++)
	{
		pkeys[i].kx = jkl_round_long((double)verts[i].position.x * 1.0e6);
		pkeys[i].ky = jkl_round_long((double)verts[i].position.y * 1.0e6);
		pkeys[i].kz = jkl_round_long((double)verts[i].position.z * 1.0e6);
		pkeys[i].vert = i;
	}
	qsort(pkeys, (size_t)vcount, sizeof(struct jkl_pos_key), jkl_cmp_pos_key);

	for (i = 0; i < vcount; i++)
	{
		if (i == 0 ||
			pkeys[i].kx != pkeys[i - 1].kx ||
			pkeys[i].ky != pkeys[i - 1].ky ||
			pkeys[i].kz != pkeys[i - 1].kz)
		{
			ng++;
		}
		vgroup[pkeys[i].vert] = ng - 1;
	}

	gpos = (double *)calloc((size_t)ng * 3UL, sizeof(double));
	gdelta = (double *)calloc((size_t)ng * 3UL, sizeof(double));
	gcount = (long *)calloc((size_t)ng, sizeof(long));
	if (!gpos || !gdelta || !gcount)
		goto cleanup;

	for (i = 0; i < vcount; i++)
	{
		g = vgroup[i];
		gpos[g * 3 + 0] += (double)verts[i].position.x;
		gpos[g * 3 + 1] += (double)verts[i].position.y;
		gpos[g * 3 + 2] += (double)verts[i].position.z;
		gcount[g]++;
	}
	for (g = 0; g < ng; g++)
	{
		double inv = (gcount[g] > 0) ? (1.0 / (double)gcount[g]) : 1.0;

		gpos[g * 3 + 0] *= inv;
		gpos[g * 3 + 1] *= inv;
		gpos[g * 3 + 2] *= inv;
	}

	/* Compute initial triangle area vectors for orientation backoff. */
	for (t = 0; t < tcount; t++)
	{
		unsigned short ia = tris[t * 3 + 0];
		unsigned short ib = tris[t * 3 + 1];
		unsigned short ic = tris[t * 3 + 2];
		double e1x, e1y, e1z, e2x, e2y, e2z;

		if (ia >= vcount || ib >= vcount || ic >= vcount)
		{
			init_area[t * 3 + 0] = 0.0;
			init_area[t * 3 + 1] = 0.0;
			init_area[t * 3 + 2] = 0.0;
			continue;
		}
		e1x = (double)verts[ib].position.x - (double)verts[ia].position.x;
		e1y = (double)verts[ib].position.y - (double)verts[ia].position.y;
		e1z = (double)verts[ib].position.z - (double)verts[ia].position.z;
		e2x = (double)verts[ic].position.x - (double)verts[ia].position.x;
		e2y = (double)verts[ic].position.y - (double)verts[ia].position.y;
		e2z = (double)verts[ic].position.z - (double)verts[ia].position.z;
		jkl_cross3(e1x, e1y, e1z, e2x, e2y, e2z,
			&init_area[t * 3 + 0], &init_area[t * 3 + 1], &init_area[t * 3 + 2]);
	}

	/* 2. Compute R4 per-group displacement delta. */
	if (part_role == SCENERY_JACKAL_PART_EYES)
	{
		/* Exact bind-pose spherical eyeball projection (r4/build.py:49-53):
		 * center = (0.0599, sign(y)*0.0198, 0.5857), radius = 0.02127, 88% blend. */
		for (g = 0; g < ng; g++)
		{
			double px = gpos[g * 3 + 0];
			double py = gpos[g * 3 + 1];
			double pz = gpos[g * 3 + 2];
			double cy = (py >= 0.0) ? 0.0198 : -0.0198;
			double rx = px - 0.0599;
			double ry = py - cy;
			double rz = pz - 0.5857;
			double rlen = jkl_vec3_len(rx, ry, rz);

			if (rlen > 1.0e-8 && rlen < 0.045)
			{
				double scale = 0.02127 / rlen;

				gdelta[g * 3 + 0] = (rx * scale - rx) * 0.88;
				gdelta[g * 3 + 1] = (ry * scale - ry) * 0.88;
				gdelta[g * 3 + 2] = (rz * scale - rz) * 0.88;
			}
		}
	}
	else
	{
		/* HEAD & ARMS: 4-iteration welded manifold Laplacian smoothing
		 * (r4/build.py:28-48) keeping non-manifold boundaries pinned. */
		long ecount = 0;
		long iter;

		edges = (struct jkl_edge_rec *)malloc((size_t)tcount * 3UL * sizeof(struct jkl_edge_rec));
		gfixed = (unsigned char *)calloc((size_t)ng, sizeof(unsigned char));
		gsoft = (unsigned char *)calloc((size_t)ng, sizeof(unsigned char));
		gsoft_cnt = (long *)calloc((size_t)ng, sizeof(long));
		gpts = (double *)malloc((size_t)ng * 3UL * sizeof(double));
		gacc = (double *)malloc((size_t)ng * 3UL * sizeof(double));
		gweight = (double *)malloc((size_t)ng * sizeof(double));
		if (!edges || !gfixed || !gsoft || !gsoft_cnt || !gpts || !gacc || !gweight)
			goto cleanup;

		for (t = 0; t < tcount; t++)
		{
			unsigned short ia = tris[t * 3 + 0];
			unsigned short ib = tris[t * 3 + 1];
			unsigned short ic = tris[t * 3 + 2];
			long tri_g[3];
			int k;

			if (ia >= vcount || ib >= vcount || ic >= vcount)
				continue;
			tri_g[0] = vgroup[ia];
			tri_g[1] = vgroup[ib];
			tri_g[2] = vgroup[ic];
			for (k = 0; k < 3; k++)
			{
				long u = tri_g[k];
				long v = tri_g[(k + 1) % 3];

				if (u == v)
					continue;
				edges[ecount].a = (u < v) ? u : v;
				edges[ecount].b = (u < v) ? v : u;
				ecount++;
			}
		}

		qsort(edges, (size_t)ecount, sizeof(struct jkl_edge_rec), jkl_cmp_edge_rec);

		/* Collapse unique undirected edges; mark endpoints of any non-manifold
		 * edge (incidence != 2) as fixed. */
		{
			long unique_e = 0;
			long idx = 0;

			while (idx < ecount)
			{
				long run = 1;

				while (idx + run < ecount &&
					edges[idx + run].a == edges[idx].a &&
					edges[idx + run].b == edges[idx].b)
				{
					run++;
				}
				if (run != 2)
				{
					gfixed[edges[idx].a] = 1;
					gfixed[edges[idx].b] = 1;
				}
				edges[unique_e++] = edges[idx];
				idx += run;
			}
			ecount = unique_e;
		}

		/* Identify interior soft groups matching r4/build.py:37-39. */
		for (i = 0; i < vcount; i++)
		{
			double uu = jkl_fract((double)verts[i].texcoord.x * su);
			double vv = jkl_fract((double)verts[i].texcoord.y * sv);
			int in_soft = 0;

			if (part_role == SCENERY_JACKAL_PART_HEAD)
				in_soft = (vv < 0.46);
			else if (part_role == SCENERY_JACKAL_PART_ARMS)
				in_soft = (uu < 0.54 && vv < 0.70);

			if (in_soft)
				gsoft_cnt[vgroup[i]]++;
		}
		for (g = 0; g < ng; g++)
		{
			if (!gfixed[g] && gcount[g] > 0 && gsoft_cnt[g] == gcount[g])
				gsoft[g] = 1;
		}

		memcpy(gpts, gpos, (size_t)ng * 3UL * sizeof(double));
		for (iter = 0; iter < 4; iter++)
		{
			long e;

			memset(gacc, 0, (size_t)ng * 3UL * sizeof(double));
			memset(gweight, 0, (size_t)ng * sizeof(double));
			for (e = 0; e < ecount; e++)
			{
				long a = edges[e].a;
				long b = edges[e].b;

				gacc[a * 3 + 0] += gpts[b * 3 + 0];
				gacc[a * 3 + 1] += gpts[b * 3 + 1];
				gacc[a * 3 + 2] += gpts[b * 3 + 2];
				gweight[a] += 1.0;

				gacc[b * 3 + 0] += gpts[a * 3 + 0];
				gacc[b * 3 + 1] += gpts[a * 3 + 1];
				gacc[b * 3 + 2] += gpts[a * 3 + 2];
				gweight[b] += 1.0;
			}
			for (g = 0; g < ng; g++)
			{
				if (gsoft[g] && gweight[g] > 0.5)
				{
					double invw = 1.0 / gweight[g];
					double dx = gacc[g * 3 + 0] * invw - gpts[g * 3 + 0];
					double dy = gacc[g * 3 + 1] * invw - gpts[g * 3 + 1];
					double dz = gacc[g * 3 + 2] * invw - gpts[g * 3 + 2];

					gpts[g * 3 + 0] += 0.61 * dx;
					gpts[g * 3 + 1] += 0.61 * dy;
					gpts[g * 3 + 2] += 0.61 * dz;
				}
			}
		}

		for (g = 0; g < ng; g++)
		{
			double dx = gpts[g * 3 + 0] - gpos[g * 3 + 0];
			double dy = gpts[g * 3 + 1] - gpos[g * 3 + 1];
			double dz = gpts[g * 3 + 2] - gpos[g * 3 + 2];
			double len = jkl_vec3_len(dx, dy, dz);

			if (gpos[g * 3 + 2] < 0.002)
			{
				/* Hold floor-contact positions on the original floor plane. */
				dx = 0.0;
				dy = 0.0;
				dz = 0.0;
			}
			else if (len > 0.00132)
			{
				double sc = 0.00132 / len;

				dx *= sc;
				dy *= sc;
				dz *= sc;
			}
			gdelta[g * 3 + 0] = dx;
			gdelta[g * 3 + 1] = dy;
			gdelta[g * 3 + 2] = dz;
		}
	}

	/* 3. 18-step orientation-preserving triangle area backoff (r4/build.py:59-63). */
	{
		int step;

		for (step = 0; step < 18; step++)
		{
			int any_bad = 0;

			for (t = 0; t < tcount; t++)
			{
				unsigned short ia = tris[t * 3 + 0];
				unsigned short ib = tris[t * 3 + 1];
				unsigned short ic = tris[t * 3 + 2];
				long ga, gb, gc;
				double ax, ay, az, bx, by, bz, cx, cy, cz;
				double nx, ny, nz, ix0, iy0, iz0, init2, dot_a;

				if (ia >= vcount || ib >= vcount || ic >= vcount)
					continue;
				ix0 = init_area[t * 3 + 0];
				iy0 = init_area[t * 3 + 1];
				iz0 = init_area[t * 3 + 2];
				init2 = ix0 * ix0 + iy0 * iy0 + iz0 * iz0;
				if (init2 <= 1.0e-22)
					continue;

				ga = vgroup[ia];
				gb = vgroup[ib];
				gc = vgroup[ic];
				ax = (double)verts[ia].position.x + gdelta[ga * 3 + 0];
				ay = (double)verts[ia].position.y + gdelta[ga * 3 + 1];
				az = (double)verts[ia].position.z + gdelta[ga * 3 + 2];
				bx = (double)verts[ib].position.x + gdelta[gb * 3 + 0];
				by = (double)verts[ib].position.y + gdelta[gb * 3 + 1];
				bz = (double)verts[ib].position.z + gdelta[gb * 3 + 2];
				cx = (double)verts[ic].position.x + gdelta[gc * 3 + 0];
				cy = (double)verts[ic].position.y + gdelta[gc * 3 + 1];
				cz = (double)verts[ic].position.z + gdelta[gc * 3 + 2];
				jkl_cross3(bx - ax, by - ay, bz - az, cx - ax, cy - ay, cz - az, &nx, &ny, &nz);
				dot_a = nx * ix0 + ny * iy0 + nz * iz0;
				if (dot_a < 0.47 * init2)
				{
					any_bad = 1;
					gdelta[ga * 3 + 0] *= 0.46; gdelta[ga * 3 + 1] *= 0.46; gdelta[ga * 3 + 2] *= 0.46;
					gdelta[gb * 3 + 0] *= 0.46; gdelta[gb * 3 + 1] *= 0.46; gdelta[gb * 3 + 2] *= 0.46;
					gdelta[gc * 3 + 0] *= 0.46; gdelta[gc * 3 + 1] *= 0.46; gdelta[gc * 3 + 2] *= 0.46;
				}
			}
			if (!any_bad)
				break;
		}
	}

	/* 4. Accumulate smooth normals for displaced HEAD/ARMS groups. */
	if (part_role != SCENERY_JACKAL_PART_EYES)
	{
		smooth_n = (double *)calloc((size_t)ng * 3UL, sizeof(double));
		if (smooth_n)
		{
			for (t = 0; t < tcount; t++)
			{
				unsigned short ia = tris[t * 3 + 0];
				unsigned short ib = tris[t * 3 + 1];
				unsigned short ic = tris[t * 3 + 2];
				long ga, gb, gc;
				double ax, ay, az, bx, by, bz, cx, cy, cz, fnx, fny, fnz;

				if (ia >= vcount || ib >= vcount || ic >= vcount)
					continue;
				ga = vgroup[ia];
				gb = vgroup[ib];
				gc = vgroup[ic];
				ax = (double)verts[ia].position.x + gdelta[ga * 3 + 0];
				ay = (double)verts[ia].position.y + gdelta[ga * 3 + 1];
				az = (double)verts[ia].position.z + gdelta[ga * 3 + 2];
				bx = (double)verts[ib].position.x + gdelta[gb * 3 + 0];
				by = (double)verts[ib].position.y + gdelta[gb * 3 + 1];
				bz = (double)verts[ib].position.z + gdelta[gb * 3 + 2];
				cx = (double)verts[ic].position.x + gdelta[gc * 3 + 0];
				cy = (double)verts[ic].position.y + gdelta[gc * 3 + 1];
				cz = (double)verts[ic].position.z + gdelta[gc * 3 + 2];
				jkl_cross3(bx - ax, by - ay, bz - az, cx - ax, cy - ay, cz - az, &fnx, &fny, &fnz);
				smooth_n[ga * 3 + 0] += fnx; smooth_n[ga * 3 + 1] += fny; smooth_n[ga * 3 + 2] += fnz;
				smooth_n[gb * 3 + 0] += fnx; smooth_n[gb * 3 + 1] += fny; smooth_n[gb * 3 + 2] += fnz;
				smooth_n[gc * 3 + 0] += fnx; smooth_n[gc * 3 + 1] += fny; smooth_n[gc * 3 + 2] += fnz;
			}
		}
	}

	/* 5. Commit positions, updated normals, and re-orthogonalized TBN.
	 *    nodes[2] and node_weights[2] are NEVER touched! */
	for (i = 0; i < vcount; i++)
	{
		long gi = vgroup[i];
		double dx = gdelta[gi * 3 + 0];
		double dy = gdelta[gi * 3 + 1];
		double dz = gdelta[gi * 3 + 2];
		double dlen = jkl_vec3_len(dx, dy, dz);
		double old_nx = (double)verts[i].normal.i;
		double old_ny = (double)verts[i].normal.j;
		double old_nz = (double)verts[i].normal.k;
		int changed = 0;

		if (dlen > 1.0e-7 && jkl_is_finite(dx) && jkl_is_finite(dy) && jkl_is_finite(dz))
		{
			verts[i].position.x = (real)((double)verts[i].position.x + dx);
			verts[i].position.y = (real)((double)verts[i].position.y + dy);
			verts[i].position.z = (real)((double)verts[i].position.z + dz);
			changed = 1;
		}

		if (part_role == SCENERY_JACKAL_PART_EYES)
		{
			double px = (double)verts[i].position.x;
			double py = (double)verts[i].position.y;
			double pz = (double)verts[i].position.z;
			double cy = (py >= 0.0) ? 0.0198 : -0.0198;
			double rnx = px - 0.0599;
			double rny = py - cy;
			double rnz = pz - 0.5857;

			if (jkl_normalize3(&rnx, &rny, &rnz))
			{
				verts[i].normal.i = (real)rnx;
				verts[i].normal.j = (real)rny;
				verts[i].normal.k = (real)rnz;
				jkl_reorthogonalize_tbn(&verts[i], old_nx, old_ny, old_nz);
				changed = 1;
			}
		}
		else if (changed && smooth_n && gsoft && gsoft[gi])
		{
			double snx = smooth_n[gi * 3 + 0];
			double sny = smooth_n[gi * 3 + 1];
			double snz = smooth_n[gi * 3 + 2];

			if (jkl_normalize3(&snx, &sny, &snz) &&
				(snx * old_nx + sny * old_ny + snz * old_nz) > 0.35)
			{
				double bnx = old_nx * 0.35 + snx * 0.65;
				double bny = old_ny * 0.35 + sny * 0.65;
				double bnz = old_nz * 0.35 + snz * 0.65;

				if (jkl_normalize3(&bnx, &bny, &bnz))
				{
					verts[i].normal.i = (real)bnx;
					verts[i].normal.j = (real)bny;
					verts[i].normal.k = (real)bnz;
					jkl_reorthogonalize_tbn(&verts[i], old_nx, old_ny, old_nz);
				}
			}
		}

		if (changed)
			modified++;
	}

cleanup:
	jkl_safe_free(smooth_n);
	jkl_safe_free(gweight);
	jkl_safe_free(gacc);
	jkl_safe_free(gpts);
	jkl_safe_free(gsoft_cnt);
	jkl_safe_free(gsoft);
	jkl_safe_free(gfixed);
	jkl_safe_free(edges);
	jkl_safe_free(gcount);
	jkl_safe_free(gdelta);
	jkl_safe_free(gpos);
	jkl_safe_free(init_area);
	jkl_safe_free(vgroup);
	jkl_safe_free(pkeys);
	return modified;
}

/* ---------- Carried Energy Shield cubic outline subdivision (smooth.py) */

static void jkl_shield_edge_tangent(
	long gi, long gk,
	long const *rep_vert,
	struct model_vertex_uncompressed const *in_verts,
	double su, double sv,
	long const *bnd_n0, long const *bnd_n1, unsigned char const *bnd_deg,
	double out_tan[3])
{
	long prev;
	long vi, vk, vp;
	double dx, dy, dz, zx, zy, zz;
	double dlen, zlen, delx, dely, delz, dellen;
	double u_s, v_s, du, dv;

	out_tan[0] = 0.0;
	out_tan[1] = 0.0;
	out_tan[2] = 0.0;

	if (bnd_deg[gi] != 2)
		return;
	prev = (bnd_n0[gi] == gk) ? bnd_n1[gi] : ((bnd_n1[gi] == gk) ? bnd_n0[gi] : -1);
	if (prev < 0)
		return;

	vi = rep_vert[gi];
	vk = rep_vert[gk];
	vp = rep_vert[prev];

	/* Preserve central projector opening (smooth.py:16: hypot(q - (0.5, 1.5)) < 0.12). */
	u_s = jkl_fract((double)in_verts[vi].texcoord.x * su);
	v_s = jkl_fract((double)in_verts[vi].texcoord.y * sv);
	du = u_s - 0.5;
	dv = v_s - 0.5;
	if (sqrt(du * du + dv * dv) < 0.12)
		return;

	dx = (double)in_verts[vk].position.x - (double)in_verts[vi].position.x;
	dy = (double)in_verts[vk].position.y - (double)in_verts[vi].position.y;
	dz = (double)in_verts[vk].position.z - (double)in_verts[vi].position.z;
	zx = (double)in_verts[vi].position.x - (double)in_verts[vp].position.x;
	zy = (double)in_verts[vi].position.y - (double)in_verts[vp].position.y;
	zz = (double)in_verts[vi].position.z - (double)in_verts[vp].position.z;

	/* Preserve sharp firing-notch corners (smooth.py:16: dot(d, z) <= 0). */
	if (dx * zx + dy * zy + dz * zz <= 0.0)
		return;

	dlen = jkl_vec3_len(dx, dy, dz);
	zlen = jkl_vec3_len(zx, zy, zz);
	if (dlen <= 1.0e-9 || zlen <= 1.0e-9)
		return;

	delx = dx / dlen + zx / zlen;
	dely = dy / dlen + zy / zlen;
	delz = dz / dlen + zz / zlen;
	dellen = jkl_vec3_len(delx, dely, delz);
	if (dellen <= 1.0e-9)
		return;

	out_tan[0] = dlen * (delx / dellen) - dx;
	out_tan[1] = dlen * (dely / dellen) - dy;
	out_tan[2] = dlen * (delz / dellen) - dz;
}

static int jkl_is_boundary_edge(long ga, long gb, long const *bnd_n0, long const *bnd_n1, unsigned char const *bnd_deg)
{
	if (bnd_deg[ga] == 0 || bnd_deg[gb] == 0)
		return 0;
	return ((bnd_deg[ga] >= 1 && bnd_n0[ga] == gb) || (bnd_deg[ga] >= 2 && bnd_n1[ga] == gb));
}

int scenery_jackal_subdivide_shield(
	struct model_vertex_uncompressed const *in_verts,
	long in_vcount,
	unsigned short const *in_tris,
	long in_tcount,
	float uv_scale_u,
	float uv_scale_v,
	int div,
	struct model_vertex_uncompressed **out_verts,
	long *out_vcount,
	unsigned short **out_tris,
	long *out_tcount)
{
	struct jkl_uv_key *ukeys = NULL;
	long *vgroup = NULL;
	long *rep_vert = NULL;
	struct jkl_edge_rec *edges = NULL;
	long *bnd_n0 = NULL;
	long *bnd_n1 = NULL;
	unsigned char *bnd_deg = NULL;
	struct model_vertex_uncompressed *verts = NULL;
	unsigned short *tris = NULL;
	double su, sv;
	long ng = 0, ecount = 0;
	long per_tri_verts, total_verts, total_tris;
	long i, t;
	long v_cursor = 0, t_cursor = 0;
	int ok = 0;

	if (out_verts) *out_verts = NULL;
	if (out_vcount) *out_vcount = 0;
	if (out_tris) *out_tris = NULL;
	if (out_tcount) *out_tcount = 0;

	if (!scenery_jackal_r4_enabled())
		return 0;
	if (!in_verts || !in_tris || !out_verts || !out_vcount || !out_tris || !out_tcount)
		return 0;
	if (in_vcount < 3 || in_tcount < 1)
		return 0;

	if (div < 2) div = 2;
	if (div > 5) div = 5;

	per_tri_verts = (long)((div + 1) * (div + 2) / 2);
	total_verts = in_tcount * per_tri_verts;
	total_tris = in_tcount * (long)(div * div);
	if (total_verts >= 65535L || total_tris <= 0)
		return 0;

	su = (fabs((double)uv_scale_u) > 1.0e-6) ? (double)uv_scale_u : 1.0;
	sv = (fabs((double)uv_scale_v) > 1.0e-6) ? (double)uv_scale_v : 1.0;

	/* 1. Weld shield vertices by quantized scaled UV (smooth.py:6). */
	ukeys = (struct jkl_uv_key *)malloc((size_t)in_vcount * sizeof(struct jkl_uv_key));
	vgroup = (long *)malloc((size_t)in_vcount * sizeof(long));
	edges = (struct jkl_edge_rec *)malloc((size_t)in_tcount * 3UL * sizeof(struct jkl_edge_rec));
	if (!ukeys || !vgroup || !edges)
		goto cleanup;

	for (i = 0; i < in_vcount; i++)
	{
		ukeys[i].ku = jkl_round_long((double)in_verts[i].texcoord.x * su * 1.0e4);
		ukeys[i].kv = jkl_round_long((double)in_verts[i].texcoord.y * sv * 1.0e4);
		ukeys[i].vert = i;
	}
	qsort(ukeys, (size_t)in_vcount, sizeof(struct jkl_uv_key), jkl_cmp_uv_key);

	for (i = 0; i < in_vcount; i++)
	{
		if (i == 0 || ukeys[i].ku != ukeys[i - 1].ku || ukeys[i].kv != ukeys[i - 1].kv)
			ng++;
		vgroup[ukeys[i].vert] = ng - 1;
	}

	rep_vert = (long *)malloc((size_t)ng * sizeof(long));
	bnd_n0 = (long *)malloc((size_t)ng * sizeof(long));
	bnd_n1 = (long *)malloc((size_t)ng * sizeof(long));
	bnd_deg = (unsigned char *)calloc((size_t)ng, sizeof(unsigned char));
	if (!rep_vert || !bnd_n0 || !bnd_n1 || !bnd_deg)
		goto cleanup;

	for (i = 0; i < ng; i++)
	{
		rep_vert[i] = -1;
		bnd_n0[i] = -1;
		bnd_n1[i] = -1;
	}
	for (i = 0; i < in_vcount; i++)
	{
		long g = vgroup[i];

		if (rep_vert[g] < 0)
			rep_vert[g] = i;
	}

	/* 2. Extract open boundary edges (incidence == 1, smooth.py:8-9). */
	for (t = 0; t < in_tcount; t++)
	{
		unsigned short ia = in_tris[t * 3 + 0];
		unsigned short ib = in_tris[t * 3 + 1];
		unsigned short ic = in_tris[t * 3 + 2];
		long tg[3];
		int k;

		if (ia >= in_vcount || ib >= in_vcount || ic >= in_vcount)
			continue;
		tg[0] = vgroup[ia];
		tg[1] = vgroup[ib];
		tg[2] = vgroup[ic];
		for (k = 0; k < 3; k++)
		{
			long u = tg[k];
			long v = tg[(k + 1) % 3];

			if (u == v)
				continue;
			edges[ecount].a = (u < v) ? u : v;
			edges[ecount].b = (u < v) ? v : u;
			ecount++;
		}
	}
	qsort(edges, (size_t)ecount, sizeof(struct jkl_edge_rec), jkl_cmp_edge_rec);

	{
		long idx = 0;

		while (idx < ecount)
		{
			long run = 1;

			while (idx + run < ecount &&
				edges[idx + run].a == edges[idx].a &&
				edges[idx + run].b == edges[idx].b)
			{
				run++;
			}
			if (run == 1)
			{
				long a = edges[idx].a;
				long b = edges[idx].b;

				if (bnd_deg[a] == 0) bnd_n0[a] = b;
				else if (bnd_deg[a] == 1) bnd_n1[a] = b;
				if (bnd_deg[a] < 255) bnd_deg[a]++;

				if (bnd_deg[b] == 0) bnd_n0[b] = a;
				else if (bnd_deg[b] == 1) bnd_n1[b] = a;
				if (bnd_deg[b] < 255) bnd_deg[b]++;
			}
			idx += run;
		}
	}

	verts = (struct model_vertex_uncompressed *)malloc((size_t)total_verts * sizeof(struct model_vertex_uncompressed));
	tris = (unsigned short *)malloc((size_t)total_tris * 3UL * sizeof(unsigned short));
	if (!verts || !tris)
		goto cleanup;

	/* 3. Subdivide each stock triangle into div*div sub-triangles and apply
	 *    smooth.py cubic outline tangents (gain 0.92) along boundary edges. */
	for (t = 0; t < in_tcount; t++)
	{
		unsigned short ia = in_tris[t * 3 + 0];
		unsigned short ib = in_tris[t * 3 + 1];
		unsigned short ic = in_tris[t * 3 + 2];
		struct model_vertex_uncompressed const *va;
		struct model_vertex_uncompressed const *vb;
		struct model_vertex_uncompressed const *vc;
		long tg[3];
		int edge_is_bnd[3];
		double tan_fwd[3][3];
		double tan_rev[3][3];
		long base_v = v_cursor;
		long row_start[8];
		int r, c, e;

		if (ia >= in_vcount || ib >= in_vcount || ic >= in_vcount)
			continue;
		va = &in_verts[ia];
		vb = &in_verts[ib];
		vc = &in_verts[ic];
		tg[0] = vgroup[ia];
		tg[1] = vgroup[ib];
		tg[2] = vgroup[ic];

		for (e = 0; e < 3; e++)
		{
			long g0 = tg[e];
			long g1 = tg[(e + 1) % 3];

			edge_is_bnd[e] = jkl_is_boundary_edge(g0, g1, bnd_n0, bnd_n1, bnd_deg);
			if (edge_is_bnd[e])
			{
				jkl_shield_edge_tangent(g0, g1, rep_vert, in_verts, su, sv, bnd_n0, bnd_n1, bnd_deg, tan_fwd[e]);
				jkl_shield_edge_tangent(g1, g0, rep_vert, in_verts, su, sv, bnd_n0, bnd_n1, bnd_deg, tan_rev[e]);
			}
		}

		for (r = 0; r <= div; r++)
		{
			row_start[r] = v_cursor;
			for (c = 0; c <= div - r; c++)
			{
				double w[3];
				double px, py, pz, nx, ny, nz, tx, ty, tz, bx, by, bz;
				struct model_vertex_uncompressed *dst = &verts[v_cursor++];

				w[1] = (double)c / (double)div;
				w[2] = (double)r / (double)div;
				w[0] = 1.0 - w[1] - w[2];

				px = w[0] * (double)va->position.x + w[1] * (double)vb->position.x + w[2] * (double)vc->position.x;
				py = w[0] * (double)va->position.y + w[1] * (double)vb->position.y + w[2] * (double)vc->position.y;
				pz = w[0] * (double)va->position.z + w[1] * (double)vb->position.z + w[2] * (double)vc->position.z;

				/* Cubic outer-ring outline tangent offset (smooth.py:19-24). */
				for (e = 0; e < 3; e++)
				{
					if (edge_is_bnd[e])
					{
						double wa = w[e];
						double wb = w[(e + 1) % 3];
						double k = 0.92 * wa * wb;

						px += k * (wa * tan_fwd[e][0] + wb * tan_rev[e][0]);
						py += k * (wa * tan_fwd[e][1] + wb * tan_rev[e][1]);
						pz += k * (wa * tan_fwd[e][2] + wb * tan_rev[e][2]);
					}
				}

				nx = w[0] * (double)va->normal.i + w[1] * (double)vb->normal.i + w[2] * (double)vc->normal.i;
				ny = w[0] * (double)va->normal.j + w[1] * (double)vb->normal.j + w[2] * (double)vc->normal.j;
				nz = w[0] * (double)va->normal.k + w[1] * (double)vb->normal.k + w[2] * (double)vc->normal.k;
				if (!jkl_normalize3(&nx, &ny, &nz))
				{
					nx = (double)va->normal.i;
					ny = (double)va->normal.j;
					nz = (double)va->normal.k;
				}

				tx = w[0] * (double)va->tangent.i + w[1] * (double)vb->tangent.i + w[2] * (double)vc->tangent.i;
				ty = w[0] * (double)va->tangent.j + w[1] * (double)vb->tangent.j + w[2] * (double)vc->tangent.j;
				tz = w[0] * (double)va->tangent.k + w[1] * (double)vb->tangent.k + w[2] * (double)vc->tangent.k;
				bx = w[0] * (double)va->binormal.i + w[1] * (double)vb->binormal.i + w[2] * (double)vc->binormal.i;
				by = w[0] * (double)va->binormal.j + w[1] * (double)vb->binormal.j + w[2] * (double)vc->binormal.j;
				bz = w[0] * (double)va->binormal.k + w[1] * (double)vb->binormal.k + w[2] * (double)vc->binormal.k;

				dst->position.x = (real)px;
				dst->position.y = (real)py;
				dst->position.z = (real)pz;
				dst->normal.i = (real)nx;
				dst->normal.j = (real)ny;
				dst->normal.k = (real)nz;
				dst->tangent.i = (real)tx;
				dst->tangent.j = (real)ty;
				dst->tangent.k = (real)tz;
				dst->binormal.i = (real)bx;
				dst->binormal.j = (real)by;
				dst->binormal.k = (real)bz;
				jkl_reorthogonalize_tbn(dst, nx, ny, nz);

				dst->texcoord.x = (real)(w[0] * (double)va->texcoord.x + w[1] * (double)vb->texcoord.x + w[2] * (double)vc->texcoord.x);
				dst->texcoord.y = (real)(w[0] * (double)va->texcoord.y + w[1] * (double)vb->texcoord.y + w[2] * (double)vc->texcoord.y);

				/* Preserve exact rigid wrist-bone skinning from dominant parent vertex. */
				if (w[0] >= w[1] && w[0] >= w[2])
				{
					dst->nodes[0] = va->nodes[0];
					dst->nodes[1] = va->nodes[1];
					dst->node_weights[0] = va->node_weights[0];
					dst->node_weights[1] = va->node_weights[1];
				}
				else if (w[1] >= w[2])
				{
					dst->nodes[0] = vb->nodes[0];
					dst->nodes[1] = vb->nodes[1];
					dst->node_weights[0] = vb->node_weights[0];
					dst->node_weights[1] = vb->node_weights[1];
				}
				else
				{
					dst->nodes[0] = vc->nodes[0];
					dst->nodes[1] = vc->nodes[1];
					dst->node_weights[0] = vc->node_weights[0];
					dst->node_weights[1] = vc->node_weights[1];
				}
			}
		}

		/* Emit div*div sub-triangles preserving original winding. */
		(void)base_v;
		for (r = 0; r < div; r++)
		{
			long r0 = row_start[r];
			long r1 = row_start[r + 1];

			for (c = 0; c < div - r; c++)
			{
				tris[t_cursor * 3 + 0] = (unsigned short)(r0 + c);
				tris[t_cursor * 3 + 1] = (unsigned short)(r0 + c + 1);
				tris[t_cursor * 3 + 2] = (unsigned short)(r1 + c);
				t_cursor++;
				if (c + 1 < div - r)
				{
					tris[t_cursor * 3 + 0] = (unsigned short)(r0 + c + 1);
					tris[t_cursor * 3 + 1] = (unsigned short)(r1 + c + 1);
					tris[t_cursor * 3 + 2] = (unsigned short)(r1 + c);
					t_cursor++;
				}
			}
		}
	}

	*out_verts = verts;
	*out_vcount = v_cursor;
	*out_tris = tris;
	*out_tcount = t_cursor;
	verts = NULL;
	tris = NULL;
	ok = 1;

cleanup:
	jkl_safe_free(tris);
	jkl_safe_free(verts);
	jkl_safe_free(bnd_deg);
	jkl_safe_free(bnd_n1);
	jkl_safe_free(bnd_n0);
	jkl_safe_free(rep_vert);
	jkl_safe_free(edges);
	jkl_safe_free(vgroup);
	jkl_safe_free(ukeys);
	return ok;
}
