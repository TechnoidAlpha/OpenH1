/*
SCENERY_SCORPION.C

Exact double-precision C89 (gnu89) port of Astra's M808B Scorpion R4 geometry
upgrades (pads.py + r4/panel.py):
- Front outer fender side strips (14 stock triangles on hull_reflective):
  * Uniform d x d barycentric subdivision + T-junction-free adaptive edge
    splitting near the 3 upper bores, 6 side sockets, and rounded end clasp
  * Exact R4 height displacement along axis = (0, sign(y)*0.924, 0.383)
  * Orientation-preserving triangle area verification with automatic backoff
- 42 sculpted 3D mounted spare track pads (pads.py):
  * 24 pads on the upper front glacis rack (16 stock triangles)
  * 18 pads on the rear hull side racks (4 stock triangles)
  * Exact superellipse cross-sections projected onto parent triangles in 512x512
    atlas texel space, preserving raw Halo UVs, skinning weights, and outward
    Halo front-face winding.
- Uses vendored musl math (halo_math.h) exclusively for transcendentals.
*/

#ifndef SCENERY_SCORPION_STANDALONE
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
#define halo_pow(x, y) pow(x, y)
#endif

#include "scenery_scorpion.h"

#include <float.h>
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* ---------- constants */

#define SCORPION_PI 3.14159265358979323846
#define SCORPION_MAX_VERTS 60000L
#define SCORPION_MAX_STRIP_TRIS 24000L

struct scorp_pad_spec
{
	double x0;
	double y0;
	double w;
	double h;
	double shear;
};

struct scorp_ring_spec
{
	double scale;
	double height;
};

static const struct scorp_ring_spec g_pad_rings[5] =
{
	{ 1.16, -0.0030 },
	{ 1.11,  0.0050 },
	{ 0.97,  0.0120 },
	{ 0.84,  0.0135 },
	{ 0.42,  0.0140 }
};

/* Intermediate double-precision vertex used during side-strip adaptive refinement. */
struct scorp_sv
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

struct scorp_stri
{
	struct scorp_sv v[3];
};

/* ---------- small helpers */

static void scorp_safe_free(void *ptr)
{
	if (ptr)
		free(ptr);
}

static int scorp_is_finite(double v)
{
	return (v == v && v >= -DBL_MAX && v <= DBL_MAX);
}

static void scorp_fold_path(char const *src, char *dst, size_t dst_size)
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

static double scorp_fract(double x)
{
	double r = x - floor(x);

	if (r < 0.0)
		r += 1.0;
	else if (r >= 1.0)
		r -= 1.0;
	return r;
}

static double scorp_ramp(double a, double b, double x)
{
	double t = (x - a) / (b - a);

	if (t <= 0.0)
		return 0.0;
	if (t >= 1.0)
		return 1.0;
	return t * t * (3.0 - 2.0 * t);
}

static double scorp_sign(double x)
{
	if (x > 0.0)
		return 1.0;
	if (x < 0.0)
		return -1.0;
	return 0.0;
}

static double scorp_unit3(double *vx, double *vy, double *vz)
{
	double len = sqrt((*vx) * (*vx) + (*vy) * (*vy) + (*vz) * (*vz));
	double denom = (len > 1.0e-10) ? len : 1.0e-10;
	double inv = 1.0 / denom;

	*vx *= inv;
	*vy *= inv;
	*vz *= inv;
	return len;
}

static void scorp_cross3(
	double ax, double ay, double az,
	double bx, double by, double bz,
	double *ox, double *oy, double *oz)
{
	*ox = ay * bz - az * by;
	*oy = az * bx - ax * bz;
	*oz = ax * by - ay * bx;
}

static void scorp_reortho_tbn(struct model_vertex_uncompressed *v)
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
	double cx, cy, cz, hand, dot_nt, tlen;

	if (scorp_unit3(&nx, &ny, &nz) < 1.0e-8)
	{
		nx = 0.0;
		ny = 0.0;
		nz = 1.0;
	}
	scorp_cross3(nx, ny, nz, tx, ty, tz, &cx, &cy, &cz);
	hand = (cx * bx + cy * by + cz * bz) < 0.0 ? -1.0 : 1.0;

	dot_nt = nx * tx + ny * ty + nz * tz;
	tx -= nx * dot_nt;
	ty -= ny * dot_nt;
	tz -= nz * dot_nt;
	tlen = scorp_unit3(&tx, &ty, &tz);
	if (tlen < 1.0e-6)
	{
		double rx = (fabs(nz) < 0.9) ? 0.0 : 1.0;
		double ry = (fabs(nz) < 0.9) ? 0.0 : 0.0;
		double rz = (fabs(nz) < 0.9) ? 1.0 : 0.0;

		scorp_cross3(ny * rz - nz * ry, nz * rx - nx * rz, nx * ry - ny * rx,
			0.0, 0.0, 0.0, &cx, &cy, &cz);
		scorp_cross3(rx, ry, rz, nx, ny, nz, &tx, &ty, &tz);
		scorp_unit3(&tx, &ty, &tz);
	}
	scorp_cross3(nx, ny, nz, tx, ty, tz, &bx, &by, &bz);
	bx *= hand;
	by *= hand;
	bz *= hand;
	scorp_unit3(&bx, &by, &bz);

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

/* ---------- R4 side-strip height profile (exact port of r4/panel.py) */

static double scorp_row_dist(double x, double y, double cx, double const *cy, int count)
{
	double best = DBL_MAX;
	int i;

	for (i = 0; i < count; i++)
	{
		double dy = fabs(y - cy[i]);

		if (dy < best)
			best = dy;
	}
	return sqrt((x - cx) * (x - cx) + best * best);
}

static double scorp_strip_height(double x, double y)
{
	static const double bore_y[3] = { 353.0, 366.4, 380.0 };
	static const double inset_y[6] = { 330.0, 350.0, 365.5, 380.0, 400.0, 435.0 };
	double bore = scorp_row_dist(x, y, 425.0, bore_y, 3);
	double inset = scorp_row_dist(x, y, 414.5, inset_y, 6);
	double a = fabs(x - 415.3) - 2.03;
	double b = fabs(y - 447.0) - 4.97;
	double max_a = (a > 0.0) ? a : 0.0;
	double max_b = (b > 0.0) ? b : 0.0;
	double max_ab = (a > b) ? a : b;
	double latch = sqrt(max_a * max_a + max_b * max_b) + ((max_ab < 0.0) ? max_ab : 0.0) - 0.82;
	double seam = fabs(x - 414.5);
	double channel = scorp_ramp(281.0, 288.0, y) * scorp_ramp(464.0, 458.0, y);
	double h = (-0.0036 * (1.0 - scorp_ramp(0.31, 1.14, seam))
		+ 0.00092 * (1.0 - scorp_ramp(0.15, 0.64, fabs(seam - 1.52)))) * channel;
	double cap = 0.0062 * (1.0 - scorp_ramp(-0.56, 0.22, latch))
		- 0.0016 * (1.0 - scorp_ramp(0.22, 0.61, fabs(y - 447.0)))
		* (1.0 - scorp_ramp(2.34, 2.86, fabs(x - 415.3)));
	double outer_b, outer_i;

	h = h * scorp_ramp(-0.7, 0.22, latch) + cap;

	outer_b = 1.0 - scorp_ramp(1.41, 2.03, bore);
	h = h * (1.0 - outer_b) + outer_b * (0.0021 - 0.0079 * (1.0 - scorp_ramp(0.74, 1.19, bore)));

	outer_i = 1.0 - scorp_ramp(1.41, 2.03, inset);
	h = h * (1.0 - outer_i) + outer_i * (0.0021 - 0.0079 * (1.0 - scorp_ramp(0.74, 1.19, inset)));

	return h * scorp_ramp(409.0, 411.0, x) * scorp_ramp(430.0, 428.0, x);
}

static struct scorp_sv scorp_sv_bary(
	struct scorp_sv const *a,
	struct scorp_sv const *b,
	struct scorp_sv const *c,
	double wa, double wb, double wc)
{
	struct scorp_sv out;
	struct scorp_sv const *dom = a;

	out.px = wa * a->px + wb * b->px + wc * c->px;
	out.py = wa * a->py + wb * b->py + wc * c->py;
	out.pz = wa * a->pz + wb * b->pz + wc * c->pz;
	out.nx = wa * a->nx + wb * b->nx + wc * c->nx;
	out.ny = wa * a->ny + wb * b->ny + wc * c->ny;
	out.nz = wa * a->nz + wb * b->nz + wc * c->nz;
	scorp_unit3(&out.nx, &out.ny, &out.nz);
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

	if (wb > wa && wb >= wc)
		dom = b;
	else if (wc > wa && wc > wb)
		dom = c;
	out.nodes[0] = dom->nodes[0];
	out.nodes[1] = dom->nodes[1];
	out.node_weights[0] = dom->node_weights[0];
	out.node_weights[1] = dom->node_weights[1];
	return out;
}

static struct scorp_sv scorp_sv_mid(struct scorp_sv const *a, struct scorp_sv const *b)
{
	return scorp_sv_bary(a, b, a, 0.5, 0.5, 0.0);
}

static int scorp_edge_needs_split(struct scorp_sv const *a, struct scorp_sv const *b, double min_len)
{
	static const double bore_y[3] = { 353.0, 366.4, 380.0 };
	static const double inset_y[6] = { 330.0, 350.0, 365.5, 380.0, 400.0, 435.0 };
	double dx = b->tex_x - a->tex_x;
	double dy = b->tex_y - a->tex_y;
	double len = sqrt(dx * dx + dy * dy);
	double mx, my, d0, d1, dmin;

	if (len <= min_len)
		return 0;
	mx = 0.5 * (a->tex_x + b->tex_x);
	my = 0.5 * (a->tex_y + b->tex_y);
	d0 = scorp_row_dist(mx, my, 425.0, bore_y, 3);
	d1 = scorp_row_dist(mx, my, 414.5, inset_y, 6);
	dmin = (d0 < d1) ? d0 : d1;
	if (dmin < 2.15 + 0.55 * len)
		return 1;
	if (fabs(mx - 415.3) < 3.45 + 0.55 * len && fabs(my - 447.0) < 6.31 + 0.55 * len)
		return 1;
	return 0;
}

static void scorp_sv_to_model_vert(struct scorp_sv const *sv, struct model_vertex_uncompressed *dst)
{
	dst->position.x = (real)sv->px;
	dst->position.y = (real)sv->py;
	dst->position.z = (real)sv->pz;
	dst->normal.i = (real)sv->nx;
	dst->normal.j = (real)sv->ny;
	dst->normal.k = (real)sv->nz;
	dst->tangent.i = (real)sv->tx;
	dst->tangent.j = (real)sv->ty;
	dst->tangent.k = (real)sv->tz;
	dst->binormal.i = (real)sv->bx;
	dst->binormal.j = (real)sv->by;
	dst->binormal.k = (real)sv->bz;
	dst->texcoord.x = (real)sv->u;
	dst->texcoord.y = (real)sv->v;
	dst->nodes[0] = sv->nodes[0];
	dst->nodes[1] = sv->nodes[1];
	dst->node_weights[0] = sv->node_weights[0];
	dst->node_weights[1] = sv->node_weights[1];
	scorp_reortho_tbn(dst);
}

/* Spatial + UV hash table for welding subdivided strip vertices without cracks. */
#define SCORP_HASH_BUCKETS 16384L

struct scorp_weld_table
{
	long *heads;
	long *next;
	long cap;
};

static unsigned long scorp_quant_hash(double px, double py, double pz, double u, double v)
{
	long qx = (long)floor(px * 10000.0 + 0.5);
	long qy = (long)floor(py * 10000.0 + 0.5);
	long qz = (long)floor(pz * 10000.0 + 0.5);
	long qu = (long)floor(u * 20000.0 + 0.5);
	long qv = (long)floor(v * 20000.0 + 0.5);
	unsigned long h = (unsigned long)qx * 73856093UL
		^ (unsigned long)qy * 19349663UL
		^ (unsigned long)qz * 83492791UL
		^ (unsigned long)qu * 2654435761UL
		^ (unsigned long)qv * 2246822519UL;

	return h & (unsigned long)(SCORP_HASH_BUCKETS - 1L);
}

static long scorp_weld_find_or_add(
	struct scorp_weld_table *wt,
	struct model_vertex_uncompressed *verts,
	long *vcount,
	long vmax,
	struct model_vertex_uncompressed const *cand)
{
	unsigned long b = scorp_quant_hash(
		(double)cand->position.x, (double)cand->position.y, (double)cand->position.z,
		(double)cand->texcoord.x, (double)cand->texcoord.y);
	long cur;

	for (cur = wt->heads[b]; cur >= 0; cur = wt->next[cur])
	{
		struct model_vertex_uncompressed const *e = &verts[cur];

		if (fabs((double)e->position.x - (double)cand->position.x) < 1.0e-5 &&
			fabs((double)e->position.y - (double)cand->position.y) < 1.0e-5 &&
			fabs((double)e->position.z - (double)cand->position.z) < 1.0e-5 &&
			fabs((double)e->texcoord.x - (double)cand->texcoord.x) < 1.0e-5 &&
			fabs((double)e->texcoord.y - (double)cand->texcoord.y) < 1.0e-5 &&
			e->nodes[0] == cand->nodes[0] && e->nodes[1] == cand->nodes[1])
		{
			return cur;
		}
	}

	if (*vcount >= vmax || *vcount >= wt->cap)
		return -1L;

	cur = *vcount;
	verts[cur] = *cand;
	wt->next[cur] = wt->heads[b];
	wt->heads[b] = cur;
	(*vcount)++;
	return cur;
}

/* ---------- mounted spare track pad builder (exact port of pads.py) */

static int scorp_project_onto_tris(
	struct model_vertex_uncompressed const *in_verts,
	unsigned short const *in_tris,
	long const *tri_list,
	long tri_count,
	double const *vert_tex,
	double tx, double ty,
	double *out_px, double *out_py, double *out_pz,
	double *out_u, double *out_v,
	short out_nodes[2],
	real out_weights[2])
{
	double best_min_w = -1.0e30;
	long best_t = -1L;
	double best_w0 = 1.0, best_w1 = 0.0, best_w2 = 0.0;
	long k;

	for (k = 0; k < tri_count; k++)
	{
		long t = tri_list[k];
		unsigned short i0 = in_tris[t * 3 + 0];
		unsigned short i1 = in_tris[t * 3 + 1];
		unsigned short i2 = in_tris[t * 3 + 2];
		double u0 = vert_tex[i0 * 2 + 0], v0 = vert_tex[i0 * 2 + 1];
		double u1 = vert_tex[i1 * 2 + 0], v1 = vert_tex[i1 * 2 + 1];
		double u2 = vert_tex[i2 * 2 + 0], v2 = vert_tex[i2 * 2 + 1];
		double qx = u1 - u0, qy = v1 - v0;
		double rx = u2 - u0, ry = v2 - v0;
		double d = qx * ry - qy * rx;
		double dx, dy, a, b, w0, min_w;

		if (fabs(d) < 1.0e-10)
			continue;
		dx = tx - u0;
		dy = ty - v0;
		a = (dx * ry - dy * rx) / d;
		b = (qx * dy - qy * dx) / d;
		w0 = 1.0 - a - b;
		min_w = w0;
		if (a < min_w) min_w = a;
		if (b < min_w) min_w = b;
		if (min_w > best_min_w)
		{
			best_min_w = min_w;
			best_t = t;
			best_w0 = w0;
			best_w1 = a;
			best_w2 = b;
		}
	}

	if (best_t < 0 || best_min_w < -0.35)
		return 0;

	{
		unsigned short i0 = in_tris[best_t * 3 + 0];
		unsigned short i1 = in_tris[best_t * 3 + 1];
		unsigned short i2 = in_tris[best_t * 3 + 2];
		struct model_vertex_uncompressed const *v0 = &in_verts[i0];
		struct model_vertex_uncompressed const *v1 = &in_verts[i1];
		struct model_vertex_uncompressed const *v2 = &in_verts[i2];
		struct model_vertex_uncompressed const *dom = v0;

		*out_px = best_w0 * (double)v0->position.x + best_w1 * (double)v1->position.x + best_w2 * (double)v2->position.x;
		*out_py = best_w0 * (double)v0->position.y + best_w1 * (double)v1->position.y + best_w2 * (double)v2->position.y;
		*out_pz = best_w0 * (double)v0->position.z + best_w1 * (double)v1->position.z + best_w2 * (double)v2->position.z;
		*out_u = best_w0 * (double)v0->texcoord.x + best_w1 * (double)v1->texcoord.x + best_w2 * (double)v2->texcoord.x;
		*out_v = best_w0 * (double)v0->texcoord.y + best_w1 * (double)v1->texcoord.y + best_w2 * (double)v2->texcoord.y;

		if (best_w1 > best_w0 && best_w1 >= best_w2)
			dom = v1;
		else if (best_w2 > best_w0 && best_w2 > best_w1)
			dom = v2;
		out_nodes[0] = dom->nodes[0];
		out_nodes[1] = dom->nodes[1];
		out_weights[0] = dom->node_weights[0];
		out_weights[1] = dom->node_weights[1];
	}
	return 1;
}

static int scorp_emit_mounted_pad(
	struct model_vertex_uncompressed const *in_verts,
	unsigned short const *in_tris,
	long const *tri_list,
	long tri_count,
	double const *vert_tex,
	double ax, double ay, double az,
	double winding_sign,
	struct scorp_pad_spec const *spec,
	int n_steps,
	struct model_vertex_uncompressed *out_verts,
	long *out_vcount,
	long max_verts,
	unsigned short *out_tris,
	long *out_tcount,
	long max_tris)
{
	int const n_rings = 5;
	int const pad_vcount = n_rings * n_steps + 1;
	int const pad_tcount = n_steps * ((n_rings - 1) * 2 + 1);
	double px[128], py[128], pz[128];
	double snx[128], sny[128], snz[128];
	double pu[128], pv[128];
	short pnodes[128][2];
	real pweights[128][2];
	int tri_idx[256][3];
	int r, s, v, ti = 0;
	long base_v;

	if (pad_vcount > 128 || pad_tcount > 256)
		return 0;
	if (*out_vcount + pad_vcount > max_verts || *out_tcount + pad_tcount > max_tris)
		return 0;

	/* Project 5 concentric superellipse rings + center apex onto parent triangles. */
	for (r = 0; r < n_rings; r++)
	{
		double k = g_pad_rings[r].scale;
		double h = g_pad_rings[r].height;

		for (s = 0; s < n_steps; s++)
		{
			double angle = (double)s * (2.0 * SCORPION_PI / (double)n_steps);
			double ca = halo_cos(angle);
			double sa = halo_sin(angle);
			double a = scorp_sign(ca) * halo_pow(fabs(ca), 0.53);
			double b = scorp_sign(sa) * halo_pow(fabs(sa), 0.53);
			double cx = spec->x0 + (spec->w * a + spec->shear * spec->h * b) * k;
			double cy = spec->y0 + (spec->h * b) * k;
			int idx = r * n_steps + s;
			double ox, oy, oz, ou, ov;

			if (!scorp_project_onto_tris(in_verts, in_tris, tri_list, tri_count, vert_tex,
				cx, cy, &ox, &oy, &oz, &ou, &ov, pnodes[idx], pweights[idx]))
			{
				return 0;
			}
			px[idx] = ox + ax * h;
			py[idx] = oy + ay * h;
			pz[idx] = oz + az * h;
			pu[idx] = ou;
			pv[idx] = ov;
			snx[idx] = 0.0;
			sny[idx] = 0.0;
			snz[idx] = 0.0;
		}
	}

	/* Center apex vertex */
	{
		int apex = n_rings * n_steps;
		double ox, oy, oz, ou, ov;

		if (!scorp_project_onto_tris(in_verts, in_tris, tri_list, tri_count, vert_tex,
			spec->x0, spec->y0, &ox, &oy, &oz, &ou, &ov, pnodes[apex], pweights[apex]))
		{
			return 0;
		}
		px[apex] = ox + ax * 0.014;
		py[apex] = oy + ay * 0.014;
		pz[apex] = oz + az * 0.014;
		pu[apex] = ou;
		pv[apex] = ov;
		snx[apex] = 0.0;
		sny[apex] = 0.0;
		snz[apex] = 0.0;
	}

	/* Build ring quads + center fan triangles, enforcing Halo outward winding. */
	for (r = 0; r < n_rings - 1; r++)
	{
		for (s = 0; s < n_steps; s++)
		{
			int s_prev = (s + n_steps - 1) % n_steps;
			int i00 = r * n_steps + s;
			int i01 = r * n_steps + s_prev;
			int i10 = (r + 1) * n_steps + s;
			int i11 = (r + 1) * n_steps + s_prev;

			tri_idx[ti][0] = i00; tri_idx[ti][1] = i01; tri_idx[ti][2] = i10; ti++;
			tri_idx[ti][0] = i10; tri_idx[ti][1] = i01; tri_idx[ti][2] = i11; ti++;
		}
	}
	for (s = 0; s < n_steps; s++)
	{
		int s_prev = (s + n_steps - 1) % n_steps;
		int i0 = (n_rings - 1) * n_steps + s;
		int i1 = (n_rings - 1) * n_steps + s_prev;
		int apex = n_rings * n_steps;

		tri_idx[ti][0] = i0; tri_idx[ti][1] = i1; tri_idx[ti][2] = apex; ti++;
	}

	/* Accumulate outward-oriented unit face normals & orient each triangle to Halo winding. */
	for (s = 0; s < ti; s++)
	{
		int a0 = tri_idx[s][0];
		int a1 = tri_idx[s][1];
		int a2 = tri_idx[s][2];
		double e1x = px[a1] - px[a0], e1y = py[a1] - py[a0], e1z = pz[a1] - pz[a0];
		double e2x = px[a2] - px[a0], e2y = py[a2] - py[a0], e2z = pz[a2] - pz[a0];
		double fnx, fny, fnz, flen, dot_ax;

		scorp_cross3(e1x, e1y, e1z, e2x, e2y, e2z, &fnx, &fny, &fnz);
		flen = scorp_unit3(&fnx, &fny, &fnz);
		if (flen < 1.0e-11)
		{
			tri_idx[s][0] = -1;
			continue;
		}
		dot_ax = fnx * ax + fny * ay + fnz * az;
		/* Outward normal points along +axis; Halo winding matches winding_sign. */
		if (dot_ax * winding_sign < 0.0)
		{
			int tmp = tri_idx[s][1];

			tri_idx[s][1] = tri_idx[s][2];
			tri_idx[s][2] = tmp;
		}
		if (dot_ax < 0.0)
		{
			fnx = -fnx;
			fny = -fny;
			fnz = -fnz;
		}
		snx[a0] += fnx; sny[a0] += fny; snz[a0] += fnz;
		snx[a1] += fnx; sny[a1] += fny; snz[a1] += fnz;
		snx[a2] += fnx; sny[a2] += fny; snz[a2] += fnz;
	}

	base_v = *out_vcount;
	for (v = 0; v < pad_vcount; v++)
	{
		struct model_vertex_uncompressed *dst = &out_verts[base_v + v];

		if (scorp_unit3(&snx[v], &sny[v], &snz[v]) < 1.0e-8)
		{
			snx[v] = ax;
			sny[v] = ay;
			snz[v] = az;
		}
		dst->position.x = (real)px[v];
		dst->position.y = (real)py[v];
		dst->position.z = (real)pz[v];
		dst->normal.i = (real)snx[v];
		dst->normal.j = (real)sny[v];
		dst->normal.k = (real)snz[v];
		dst->tangent.i = 1.0f;
		dst->tangent.j = 0.0f;
		dst->tangent.k = 0.0f;
		dst->binormal.i = 0.0f;
		dst->binormal.j = 1.0f;
		dst->binormal.k = 0.0f;
		dst->texcoord.x = (real)pu[v];
		dst->texcoord.y = (real)pv[v];
		dst->nodes[0] = pnodes[v][0];
		dst->nodes[1] = pnodes[v][1];
		dst->node_weights[0] = pweights[v][0];
		dst->node_weights[1] = pweights[v][1];
		scorp_reortho_tbn(dst);
	}
	*out_vcount += pad_vcount;

	for (s = 0; s < ti; s++)
	{
		if (tri_idx[s][0] < 0)
			continue;
		out_tris[(*out_tcount) * 3 + 0] = (unsigned short)(base_v + tri_idx[s][0]);
		out_tris[(*out_tcount) * 3 + 1] = (unsigned short)(base_v + tri_idx[s][1]);
		out_tris[(*out_tcount) * 3 + 2] = (unsigned short)(base_v + tri_idx[s][2]);
		(*out_tcount)++;
	}
	return 1;
}

/* ---------- public API */

int scenery_scorpion_r4_enabled(void)
{
	char const *env = getenv("HALO_VEHICLE_SCORPION_R4");

	if (env && strcmp(env, "0") == 0)
		return 0;
	return 1;
}

int scenery_scorpion_is_model(char const *model_name)
{
	char folded[256];

	if (!model_name || !model_name[0])
		return 0;
	scorp_fold_path(model_name, folded, sizeof(folded));
	return (strcmp(folded, "vehicles/scorpion/scorpion") == 0 ||
		strcmp(folded, "vehicles/scorpion/scorpion_mp/scorpion_mp") == 0);
}

int scenery_scorpion_classify_shader(char const *shader_name)
{
	char folded[256];

	if (!shader_name || !shader_name[0])
		return SCENERY_SCORPION_PART_NONE;
	scorp_fold_path(shader_name, folded, sizeof(folded));
	if (strcmp(folded, "vehicles/scorpion/shaders/hull_reflective") == 0)
		return SCENERY_SCORPION_PART_HULL_REFLECTIVE;
	if (strcmp(folded, "vehicles/scorpion/shaders/hull_non_reflective") == 0 ||
		strcmp(folded, "vehicles/scorpion/shaders/hull_darkened") == 0 ||
		strcmp(folded, "vehicles/scorpion/shaders/hull_double%") == 0 ||
		strcmp(folded, "vehicles/scorpion/shaders/headlight") == 0)
	{
		return SCENERY_SCORPION_PART_HULL_OTHER;
	}
	return SCENERY_SCORPION_PART_NONE;
}

int scenery_scorpion_build_hull_part(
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
	static const double g_deck_xs[6] = { 89.5, 103.5, 117.0, 134.9, 148.5, 162.5 };
	static const double g_side_ys[3] = { 17.95, 30.62, 43.56 };
	static const double g_backoff[6] = { 1.0, 0.85, 0.65, 0.45, 0.25, 0.0 };
	double su, sv;
	double min_x = DBL_MAX, max_x = -DBL_MAX;
	double min_y = DBL_MAX, max_y = -DBL_MAX;
	double min_z = DBL_MAX, max_z = -DBL_MAX;
	double winding_accum = 0.0, winding_sign = 1.0;
	double *vert_tex = NULL;
	unsigned char *is_strip = NULL;
	long deck_neg[32], deck_pos[32], side_neg[16], side_pos[16];
	long n_deck_neg = 0, n_deck_pos = 0, n_side_neg = 0, n_side_pos = 0;
	long strip_count = 0;
	struct scorp_stri *sbuf_a = NULL;
	struct scorp_stri *sbuf_b = NULL;
	long sbuf_cap = SCORPION_MAX_STRIP_TRIS;
	long stri_count = 0;
	struct model_vertex_uncompressed *verts = NULL;
	unsigned short *tris = NULL;
	struct scorp_weld_table wt;
	long vcount = 0, tcount = 0;
	long max_verts = SCORPION_MAX_VERTS;
	long max_tris = 48000L;
	int grid_d, refine_passes, pad_steps;
	double split_thresh;
	long i, t, pass;
	int ok = 0;

	memset(&wt, 0, sizeof(wt));
	if (!out_verts || !out_vcount || !out_tris || !out_tcount)
		return 0;
	*out_verts = NULL;
	*out_vcount = 0;
	*out_tris = NULL;
	*out_tcount = 0;

	if (!scenery_scorpion_r4_enabled())
		return 0;
	if (part_role != SCENERY_SCORPION_PART_HULL_REFLECTIVE)
		return 0;
	if (!in_verts || !in_tris || in_vcount < 3 || in_tcount < 1 || in_vcount >= SCORPION_MAX_VERTS)
		return 0;

	su = (fabs((double)uv_scale_u) > 1.0e-5) ? (double)uv_scale_u : 1.0;
	sv = (fabs((double)uv_scale_v) > 1.0e-5) ? (double)uv_scale_v : 1.0;

	/* Verify stock Scorpion hull AABB so custom modded tanks are never distorted. */
	for (i = 0; i < in_vcount; i++)
	{
		double x = (double)in_verts[i].position.x;
		double y = (double)in_verts[i].position.y;
		double z = (double)in_verts[i].position.z;

		if (!scorp_is_finite(x) || !scorp_is_finite(y) || !scorp_is_finite(z))
			return 0;
		if (x < min_x) min_x = x;
		if (x > max_x) max_x = x;
		if (y < min_y) min_y = y;
		if (y > max_y) max_y = y;
		if (z < min_z) min_z = z;
		if (z > max_z) max_z = z;
	}
	if (min_x < -2.2 || max_x > 2.2 || min_y < -1.6 || max_y > 1.6 ||
		min_z < -0.2 || max_z > 1.8 || (max_x - min_x) < 2.2 || (max_y - min_y) < 1.8)
	{
		return 0;
	}

	vert_tex = (double *)malloc((size_t)in_vcount * 2UL * sizeof(double));
	is_strip = (unsigned char *)calloc((size_t)in_tcount, sizeof(unsigned char));
	if (!vert_tex || !is_strip)
		goto cleanup;

	for (i = 0; i < in_vcount; i++)
	{
		vert_tex[i * 2 + 0] = scorp_fract((double)in_verts[i].texcoord.x * su) * 512.0;
		vert_tex[i * 2 + 1] = scorp_fract((double)in_verts[i].texcoord.y * sv) * 512.0;
	}

	/* Classify stock triangles into side strip, upper deck pad rack, and side pad rack,
	 * while measuring the exact front-face winding sign of the unpacked input mesh. */
	for (t = 0; t < in_tcount; t++)
	{
		unsigned short ia = in_tris[t * 3 + 0];
		unsigned short ib = in_tris[t * 3 + 1];
		unsigned short ic = in_tris[t * 3 + 2];
		double cx, cy, cz;
		double lo_x, hi_x, lo_y, hi_y;
		double e1x, e1y, e1z, e2x, e2y, e2z, fnx, fny, fnz, nmx, nmy, nmz, dot_w;

		if (ia >= (unsigned short)in_vcount || ib >= (unsigned short)in_vcount || ic >= (unsigned short)in_vcount)
			goto cleanup;

		cx = ((double)in_verts[ia].position.x + (double)in_verts[ib].position.x + (double)in_verts[ic].position.x) * (1.0 / 3.0);
		cy = ((double)in_verts[ia].position.y + (double)in_verts[ib].position.y + (double)in_verts[ic].position.y) * (1.0 / 3.0);
		cz = ((double)in_verts[ia].position.z + (double)in_verts[ib].position.z + (double)in_verts[ic].position.z) * (1.0 / 3.0);

		e1x = (double)in_verts[ib].position.x - (double)in_verts[ia].position.x;
		e1y = (double)in_verts[ib].position.y - (double)in_verts[ia].position.y;
		e1z = (double)in_verts[ib].position.z - (double)in_verts[ia].position.z;
		e2x = (double)in_verts[ic].position.x - (double)in_verts[ia].position.x;
		e2y = (double)in_verts[ic].position.y - (double)in_verts[ia].position.y;
		e2z = (double)in_verts[ic].position.z - (double)in_verts[ia].position.z;
		scorp_cross3(e1x, e1y, e1z, e2x, e2y, e2z, &fnx, &fny, &fnz);

		nmx = (double)in_verts[ia].normal.i + (double)in_verts[ib].normal.i + (double)in_verts[ic].normal.i;
		nmy = (double)in_verts[ia].normal.j + (double)in_verts[ib].normal.j + (double)in_verts[ic].normal.j;
		nmz = (double)in_verts[ia].normal.k + (double)in_verts[ib].normal.k + (double)in_verts[ic].normal.k;
		dot_w = fnx * nmx + fny * nmy + fnz * nmz;
		winding_accum += dot_w;

		if (scorp_unit3(&fnx, &fny, &fnz) > 1.0e-10 && dot_w < 0.0)
		{
			fnx = -fnx;
			fny = -fny;
			fnz = -fnz;
		}

		lo_x = vert_tex[ia * 2 + 0];
		hi_x = lo_x;
		if (vert_tex[ib * 2 + 0] < lo_x) lo_x = vert_tex[ib * 2 + 0];
		if (vert_tex[ib * 2 + 0] > hi_x) hi_x = vert_tex[ib * 2 + 0];
		if (vert_tex[ic * 2 + 0] < lo_x) lo_x = vert_tex[ic * 2 + 0];
		if (vert_tex[ic * 2 + 0] > hi_x) hi_x = vert_tex[ic * 2 + 0];

		lo_y = vert_tex[ia * 2 + 1];
		hi_y = lo_y;
		if (vert_tex[ib * 2 + 1] < lo_y) lo_y = vert_tex[ib * 2 + 1];
		if (vert_tex[ib * 2 + 1] > hi_y) hi_y = vert_tex[ib * 2 + 1];
		if (vert_tex[ic * 2 + 1] < lo_y) lo_y = vert_tex[ic * 2 + 1];
		if (vert_tex[ic * 2 + 1] > hi_y) hi_y = vert_tex[ic * 2 + 1];

		/* 1. Front outer fender side strips (r4/panel.py: 14 stock tris) */
		if (cx > 0.001 && fabs(cy) > 0.95 && lo_x < 430.0 && hi_x > 409.0 && lo_y < 467.0 && hi_y > 279.0)
		{
			is_strip[t] = 1;
			strip_count++;
		}
		/* 2. Upper front glacis spare pad rack (pads.py: 16 stock tris) */
		if (cx > 0.35 && cz > 0.54 && fnz > 0.50 &&
			lo_x >= 80.0 && hi_x <= 173.0 && lo_y >= 139.0 && hi_y <= 178.0)
		{
			if (cy < 0.0 && n_deck_neg < 32)
				deck_neg[n_deck_neg++] = t;
			else if (cy >= 0.0 && n_deck_pos < 32)
				deck_pos[n_deck_pos++] = t;
		}
		/* 3. Rear hull side spare pad racks (pads.py: 4 stock tris) */
		if (cx < -0.20 && lo_x >= 110.0 && hi_x <= 180.0 && lo_y >= 12.0 && hi_y <= 48.0)
		{
			if (cy < 0.0 && n_side_neg < 16)
				side_neg[n_side_neg++] = t;
			else if (cy >= 0.0 && n_side_pos < 16)
				side_pos[n_side_pos++] = t;
		}
	}

	if (strip_count == 0 && n_deck_neg == 0 && n_deck_pos == 0 && n_side_neg == 0 && n_side_pos == 0)
		goto cleanup;

	winding_sign = (winding_accum < 0.0) ? -1.0 : 1.0;

	/* LOD-scaled density presets: full R4 crispness on LOD4, lightweight on LOD3. */
	if (lod_slot >= 4)
	{
		grid_d = 8;
		refine_passes = 3;
		split_thresh = 0.65;
		pad_steps = 20;
	}
	else
	{
		grid_d = 5;
		refine_passes = 1;
		split_thresh = 1.25;
		pad_steps = 12;
	}

	verts = (struct model_vertex_uncompressed *)malloc((size_t)max_verts * sizeof(*verts));
	tris = (unsigned short *)malloc((size_t)max_tris * 3UL * sizeof(unsigned short));
	sbuf_a = (struct scorp_stri *)malloc((size_t)sbuf_cap * sizeof(*sbuf_a));
	sbuf_b = (struct scorp_stri *)malloc((size_t)sbuf_cap * sizeof(*sbuf_b));
	wt.heads = (long *)malloc((size_t)SCORP_HASH_BUCKETS * sizeof(long));
	wt.next = (long *)malloc((size_t)max_verts * sizeof(long));
	wt.cap = max_verts;
	if (!verts || !tris || !sbuf_a || !sbuf_b || !wt.heads || !wt.next)
		goto cleanup;

	for (i = 0; i < SCORP_HASH_BUCKETS; i++)
		wt.heads[i] = -1L;

	/* Copy all original vertices and all non-strip triangles intact. */
	memcpy(verts, in_verts, (size_t)in_vcount * sizeof(*verts));
	vcount = in_vcount;
	for (t = 0; t < in_tcount; t++)
	{
		if (is_strip[t])
			continue;
		if (tcount >= max_tris)
			goto cleanup;
		tris[tcount * 3 + 0] = in_tris[t * 3 + 0];
		tris[tcount * 3 + 1] = in_tris[t * 3 + 1];
		tris[tcount * 3 + 2] = in_tris[t * 3 + 2];
		tcount++;
	}

	/* ---------- Stage 1: Side-strip uniform grid + adaptive edge refinement (r4/panel.py) */
	for (t = 0; t < in_tcount; t++)
	{
		struct scorp_sv c0, c1, c2;
		int j, k;

		if (!is_strip[t])
			continue;
		{
			unsigned short idx3[3];
			struct scorp_sv *dst3[3];
			int c;

			idx3[0] = in_tris[t * 3 + 0];
			idx3[1] = in_tris[t * 3 + 1];
			idx3[2] = in_tris[t * 3 + 2];
			dst3[0] = &c0;
			dst3[1] = &c1;
			dst3[2] = &c2;
			for (c = 0; c < 3; c++)
			{
				struct model_vertex_uncompressed const *sv = &in_verts[idx3[c]];

				dst3[c]->px = (double)sv->position.x;
				dst3[c]->py = (double)sv->position.y;
				dst3[c]->pz = (double)sv->position.z;
				dst3[c]->nx = (double)sv->normal.i;
				dst3[c]->ny = (double)sv->normal.j;
				dst3[c]->nz = (double)sv->normal.k;
				dst3[c]->tx = (double)sv->tangent.i;
				dst3[c]->ty = (double)sv->tangent.j;
				dst3[c]->tz = (double)sv->tangent.k;
				dst3[c]->bx = (double)sv->binormal.i;
				dst3[c]->by = (double)sv->binormal.j;
				dst3[c]->bz = (double)sv->binormal.k;
				dst3[c]->u = (double)sv->texcoord.x;
				dst3[c]->v = (double)sv->texcoord.y;
				dst3[c]->tex_x = vert_tex[idx3[c] * 2 + 0];
				dst3[c]->tex_y = vert_tex[idx3[c] * 2 + 1];
				dst3[c]->nodes[0] = sv->nodes[0];
				dst3[c]->nodes[1] = sv->nodes[1];
				dst3[c]->node_weights[0] = sv->node_weights[0];
				dst3[c]->node_weights[1] = sv->node_weights[1];
			}
		}

		for (j = 0; j < grid_d; j++)
		{
			for (k = 0; k < grid_d - j; k++)
			{
				double inv_d = 1.0 / (double)grid_d;
				struct scorp_sv p00 = scorp_sv_bary(&c0, &c1, &c2,
					1.0 - (double)(j + k) * inv_d, (double)j * inv_d, (double)k * inv_d);
				struct scorp_sv p10 = scorp_sv_bary(&c0, &c1, &c2,
					1.0 - (double)(j + 1 + k) * inv_d, (double)(j + 1) * inv_d, (double)k * inv_d);
				struct scorp_sv p01 = scorp_sv_bary(&c0, &c1, &c2,
					1.0 - (double)(j + k + 1) * inv_d, (double)j * inv_d, (double)(k + 1) * inv_d);

				if (stri_count >= sbuf_cap)
					goto cleanup;
				sbuf_a[stri_count].v[0] = p00;
				sbuf_a[stri_count].v[1] = p10;
				sbuf_a[stri_count].v[2] = p01;
				stri_count++;

				if (j + k < grid_d - 1)
				{
					struct scorp_sv p11 = scorp_sv_bary(&c0, &c1, &c2,
						1.0 - (double)(j + 1 + k + 1) * inv_d, (double)(j + 1) * inv_d, (double)(k + 1) * inv_d);

					if (stri_count >= sbuf_cap)
						goto cleanup;
					sbuf_a[stri_count].v[0] = p01;
					sbuf_a[stri_count].v[1] = p10;
					sbuf_a[stri_count].v[2] = p11;
					stri_count++;
				}
			}
		}
	}

	/* Adaptive T-junction-free edge midpoint refinement near bores, sockets, and latch. */
	for (pass = 0; pass < refine_passes; pass++)
	{
		long next_count = 0;
		struct scorp_stri *tmp_ptr;

		for (t = 0; t < stri_count; t++)
		{
			struct scorp_sv const *q = sbuf_a[t].v;
			int e0 = scorp_edge_needs_split(&q[0], &q[1], split_thresh);
			int e1 = scorp_edge_needs_split(&q[1], &q[2], split_thresh);
			int e2 = scorp_edge_needs_split(&q[2], &q[0], split_thresh);
			int bits = e0 | (e1 << 1) | (e2 << 2);

			if (bits == 0)
			{
				if (next_count >= sbuf_cap)
					goto cleanup;
				sbuf_b[next_count++] = sbuf_a[t];
			}
			else if (bits == 7)
			{
				struct scorp_sv m01 = scorp_sv_mid(&q[0], &q[1]);
				struct scorp_sv m12 = scorp_sv_mid(&q[1], &q[2]);
				struct scorp_sv m20 = scorp_sv_mid(&q[2], &q[0]);

				if (next_count + 4 > sbuf_cap)
					goto cleanup;
				sbuf_b[next_count].v[0] = q[0]; sbuf_b[next_count].v[1] = m01; sbuf_b[next_count].v[2] = m20; next_count++;
				sbuf_b[next_count].v[0] = m01;  sbuf_b[next_count].v[1] = q[1]; sbuf_b[next_count].v[2] = m12; next_count++;
				sbuf_b[next_count].v[0] = m20;  sbuf_b[next_count].v[1] = m12; sbuf_b[next_count].v[2] = q[2]; next_count++;
				sbuf_b[next_count].v[0] = m01;  sbuf_b[next_count].v[1] = m12; sbuf_b[next_count].v[2] = m20; next_count++;
			}
			else
			{
				/* Rotate triangle so active bits are either 1 (edge 01) or 3 (edges 01 & 12). */
				int rot = 0;
				struct scorp_sv r0, r1, r2, m01, m12;

				if (bits == 2) rot = 1;
				else if (bits == 4) rot = 2;
				else if (bits == 6) rot = 1;
				else if (bits == 5) rot = 2;

				r0 = q[(0 + rot) % 3];
				r1 = q[(1 + rot) % 3];
				r2 = q[(2 + rot) % 3];
				m01 = scorp_sv_mid(&r0, &r1);

				if (bits == 1 || bits == 2 || bits == 4)
				{
					if (next_count + 2 > sbuf_cap)
						goto cleanup;
					sbuf_b[next_count].v[0] = r0;  sbuf_b[next_count].v[1] = m01; sbuf_b[next_count].v[2] = r2; next_count++;
					sbuf_b[next_count].v[0] = m01; sbuf_b[next_count].v[1] = r1;  sbuf_b[next_count].v[2] = r2; next_count++;
				}
				else
				{
					m12 = scorp_sv_mid(&r1, &r2);
					if (next_count + 3 > sbuf_cap)
						goto cleanup;
					sbuf_b[next_count].v[0] = m01; sbuf_b[next_count].v[1] = r1;  sbuf_b[next_count].v[2] = m12; next_count++;
					sbuf_b[next_count].v[0] = r0;  sbuf_b[next_count].v[1] = m01; sbuf_b[next_count].v[2] = m12; next_count++;
					sbuf_b[next_count].v[0] = r0;  sbuf_b[next_count].v[1] = m12; sbuf_b[next_count].v[2] = r2;  next_count++;
				}
			}
		}

		tmp_ptr = sbuf_a;
		sbuf_a = sbuf_b;
		sbuf_b = tmp_ptr;
		stri_count = next_count;
	}

	/* Displace side-strip vertices along R4 profile axis with orientation-preserving backoff,
	 * weld shared vertices, and append to output mesh. */
	for (t = 0; t < stri_count; t++)
	{
		struct scorp_sv orig3[3];
		struct scorp_sv disp3[3];
		double h3[3];
		double ox, oy, oz;
		int c, b;
		long idx3[3];

		for (c = 0; c < 3; c++)
		{
			orig3[c] = sbuf_a[t].v[c];
			h3[c] = scorp_strip_height(orig3[c].tex_x, orig3[c].tex_y);
		}
		scorp_cross3(
			orig3[1].px - orig3[0].px, orig3[1].py - orig3[0].py, orig3[1].pz - orig3[0].pz,
			orig3[2].px - orig3[0].px, orig3[2].py - orig3[0].py, orig3[2].pz - orig3[0].pz,
			&ox, &oy, &oz);

		for (b = 0; b < 6; b++)
		{
			double mul = g_backoff[b];
			double nx, ny, nz;

			for (c = 0; c < 3; c++)
			{
				double d = h3[c] * mul;

				disp3[c] = orig3[c];
				disp3[c].py += d * scorp_sign(orig3[c].py) * 0.924;
				disp3[c].pz += d * 0.383;
			}
			scorp_cross3(
				disp3[1].px - disp3[0].px, disp3[1].py - disp3[0].py, disp3[1].pz - disp3[0].pz,
				disp3[2].px - disp3[0].px, disp3[2].py - disp3[0].py, disp3[2].pz - disp3[0].pz,
				&nx, &ny, &nz);
			if ((ox * nx + oy * ny + oz * nz) > 0.0)
				break;
		}

		for (c = 0; c < 3; c++)
		{
			struct model_vertex_uncompressed mv;

			scorp_sv_to_model_vert(&disp3[c], &mv);
			idx3[c] = scorp_weld_find_or_add(&wt, verts, &vcount, max_verts, &mv);
			if (idx3[c] < 0)
				goto cleanup;
		}
		if (tcount >= max_tris)
			goto cleanup;
		tris[tcount * 3 + 0] = (unsigned short)idx3[0];
		tris[tcount * 3 + 1] = (unsigned short)idx3[1];
		tris[tcount * 3 + 2] = (unsigned short)idx3[2];
		tcount++;
	}

	/* ---------- Stage 2: 42 sculpted 3D mounted spare track pads (pads.py) */
	/* Upper front glacis rack: 2 sides x 6 rows x 2 pads = 24 pads */
	{
		double ax = 0.06, ay = 0.0, az = 1.0;
		int side_i, row_i;

		scorp_unit3(&ax, &ay, &az);
		for (side_i = 0; side_i < 2; side_i++)
		{
			long const *tlist = (side_i == 0) ? deck_neg : deck_pos;
			long tcnt = (side_i == 0) ? n_deck_neg : n_deck_pos;

			if (tcnt <= 0)
				continue;
			for (row_i = 0; row_i < 6; row_i++)
			{
				struct scorp_pad_spec p0, p1;

				p0.x0 = g_deck_xs[row_i];
				p0.y0 = 169.88;
				p0.w = 3.71;
				p0.h = 5.90;
				p0.shear = 0.0;

				p1.x0 = g_deck_xs[row_i] + 1.1;
				p1.y0 = 150.0;
				p1.w = 3.77;
				p1.h = 4.92;
				p1.shear = -0.53;

				scorp_emit_mounted_pad(in_verts, in_tris, tlist, tcnt, vert_tex,
					ax, ay, az, winding_sign, &p0, pad_steps,
					verts, &vcount, max_verts, tris, &tcount, max_tris);
				scorp_emit_mounted_pad(in_verts, in_tris, tlist, tcnt, vert_tex,
					ax, ay, az, winding_sign, &p1, pad_steps,
					verts, &vcount, max_verts, tris, &tcount, max_tris);
			}
		}
	}

	/* Rear hull side racks: 2 sides x 3 rows x 3 pads = 18 pads */
	{
		int side_i, row_i;

		for (side_i = 0; side_i < 2; side_i++)
		{
			double sgn = (side_i == 0) ? -1.0 : 1.0;
			double ax = 0.0, ay = sgn * 0.85, az = 0.53;
			long const *tlist = (side_i == 0) ? side_neg : side_pos;
			long tcnt = (side_i == 0) ? n_side_neg : n_side_pos;

			if (tcnt <= 0)
				continue;
			scorp_unit3(&ax, &ay, &az);
			for (row_i = 0; row_i < 3; row_i++)
			{
				struct scorp_pad_spec pc, pl, pr;

				pc.x0 = 146.4; pc.y0 = g_side_ys[row_i]; pc.w = 12.62; pc.h = 2.88; pc.shear =  0.00;
				pl.x0 = 119.2; pl.y0 = g_side_ys[row_i]; pl.w =  5.34; pl.h = 3.81; pl.shear =  0.77;
				pr.x0 = 173.0; pr.y0 = g_side_ys[row_i]; pr.w =  5.34; pr.h = 3.81; pr.shear = -0.77;

				scorp_emit_mounted_pad(in_verts, in_tris, tlist, tcnt, vert_tex,
					ax, ay, az, winding_sign, &pc, pad_steps,
					verts, &vcount, max_verts, tris, &tcount, max_tris);
				scorp_emit_mounted_pad(in_verts, in_tris, tlist, tcnt, vert_tex,
					ax, ay, az, winding_sign, &pl, pad_steps,
					verts, &vcount, max_verts, tris, &tcount, max_tris);
				scorp_emit_mounted_pad(in_verts, in_tris, tlist, tcnt, vert_tex,
					ax, ay, az, winding_sign, &pr, pad_steps,
					verts, &vcount, max_verts, tris, &tcount, max_tris);
			}
		}
	}

	/* Shrink output arrays to exact final counts. */
	{
		struct model_vertex_uncompressed *final_v =
			(struct model_vertex_uncompressed *)malloc((size_t)vcount * sizeof(*final_v));
		unsigned short *final_t =
			(unsigned short *)malloc((size_t)tcount * 3UL * sizeof(unsigned short));

		if (!final_v || !final_t)
		{
			scorp_safe_free(final_v);
			scorp_safe_free(final_t);
			goto cleanup;
		}
		memcpy(final_v, verts, (size_t)vcount * sizeof(*final_v));
		memcpy(final_t, tris, (size_t)tcount * 3UL * sizeof(unsigned short));
		*out_verts = final_v;
		*out_vcount = vcount;
		*out_tris = final_t;
		*out_tcount = tcount;
		ok = 1;
	}

cleanup:
	scorp_safe_free(wt.next);
	scorp_safe_free(wt.heads);
	scorp_safe_free(sbuf_b);
	scorp_safe_free(sbuf_a);
	scorp_safe_free(tris);
	scorp_safe_free(verts);
	scorp_safe_free(is_strip);
	scorp_safe_free(vert_tex);
	return ok;
}
