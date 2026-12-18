/*
RT_MESH_REFINE.C

64-bit C11 host procedural mesh refinement library and Master Chief R15
multi-tier procedural geometry pipeline for the Vulkan RT host.

Architecture:
  Part 1: Generic 64-bit C11 primitives (SHA-256, UV fingerprinting, double-
          precision KD-tree, position welding, 5-pass selective edge refinement,
          N-pose Jacobian signed-area guard, Gram-Schmidt TBN, winding, part
          appender).
  Part 2: Master Chief R15 procedural geometry (plates.json analytic SDF,
          10-pose rig, shell refinement & displacement, baked fold normals,
          20-term optical visor, seal, face, tread, fittings, spline digits).
  Part 3: Host skinned-mesh ingestion & order-independent multi-LOD cache
          (handles both geo[0..3] and reverse geo[4,3,2,1,0] upload orders,
          campaign-only gating, and deferred material-name flush).
*/

#include "rt_mesh_refine.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define RT_REFINE_PI 3.14159265358979323846

/* ============================================================================
 * PART 1: GENERIC 64-BIT C11 MESH REFINEMENT PRIMITIVES
 * ============================================================================ */

/* ---------- small math helpers ---------- */

static inline double rtm_min(double a, double b) { return a < b ? a : b; }
static inline double rtm_max(double a, double b) { return a > b ? a : b; }
static inline double rtm_clamp(double x, double lo, double hi) { return x < lo ? lo : (x > hi ? hi : x); }
static inline double rtm_smooth(double x) { double q = rtm_clamp(x, 0.0, 1.0); return q * q * (3.0 - 2.0 * q); }
static inline double rtm_window(double s, double a, double b, double f) { return rtm_smooth((s - a) / f) * rtm_smooth((b - s) / f); }
static inline double rtm_hypot(double x, double y) { return sqrt(x * x + y * y); }
static inline double rtm_sign(double x) { return x > 0.0 ? 1.0 : (x < 0.0 ? -1.0 : 0.0); }
static inline double rtm_pow_pos(double base, double exp_v) { return base <= 0.0 ? 0.0 : pow(base, exp_v); }

static inline void v3_sub(const double a[3], const double b[3], double out[3])
{
	out[0] = a[0] - b[0];
	out[1] = a[1] - b[1];
	out[2] = a[2] - b[2];
}

static inline void v3_cross(const double a[3], const double b[3], double out[3])
{
	double x = a[1] * b[2] - a[2] * b[1];
	double y = a[2] * b[0] - a[0] * b[2];
	double z = a[0] * b[1] - a[1] * b[0];
	out[0] = x;
	out[1] = y;
	out[2] = z;
}

static inline double v3_dot(const double a[3], const double b[3])
{
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static inline double v3_len(const double a[3])
{
	return sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
}

static inline double v3_unit(double v[3])
{
	double len = v3_len(v);
	double denom = len > 1e-14 ? len : 1e-14;
	v[0] /= denom;
	v[1] /= denom;
	v[2] /= denom;
	return len;
}

static inline void v3_tri_area(const double p0[3], const double p1[3], const double p2[3], double out[3])
{
	double e1[3], e2[3];
	v3_sub(p1, p0, e1);
	v3_sub(p2, p0, e2);
	v3_cross(e1, e2, out);
}

/* ---------- FIPS 180-4 C11 SHA-256 ---------- */

static const uint32_t g_sha256_k[64] =
{
	0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
	0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
	0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
	0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
	0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
	0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
	0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
	0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
	0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
	0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
	0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
	0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
	0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
	0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
	0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
	0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

static inline uint32_t sha_rotr(uint32_t x, uint32_t n) { return (x >> n) | (x << (32u - n)); }

static void rt_sha256_transform(struct rt_sha256_ctx *ctx, const uint8_t block[64])
{
	uint32_t w[64];
	uint32_t a, b, c, d, e, f, g, h;
	int i;

	for (i = 0; i < 16; i++)
	{
		w[i] = ((uint32_t)block[i * 4 + 0] << 24) |
		       ((uint32_t)block[i * 4 + 1] << 16) |
		       ((uint32_t)block[i * 4 + 2] << 8)  |
		       ((uint32_t)block[i * 4 + 3]);
	}
	for (i = 16; i < 64; i++)
	{
		uint32_t s0 = sha_rotr(w[i - 15], 7u) ^ sha_rotr(w[i - 15], 18u) ^ (w[i - 15] >> 3);
		uint32_t s1 = sha_rotr(w[i - 2], 17u) ^ sha_rotr(w[i - 2], 19u) ^ (w[i - 2] >> 10);
		w[i] = w[i - 16] + s0 + w[i - 7] + s1;
	}

	a = ctx->state[0]; b = ctx->state[1]; c = ctx->state[2]; d = ctx->state[3];
	e = ctx->state[4]; f = ctx->state[5]; g = ctx->state[6]; h = ctx->state[7];

	for (i = 0; i < 64; i++)
	{
		uint32_t S1 = sha_rotr(e, 6u) ^ sha_rotr(e, 11u) ^ sha_rotr(e, 25u);
		uint32_t ch = (e & f) ^ ((~e) & g);
		uint32_t temp1 = h + S1 + ch + g_sha256_k[i] + w[i];
		uint32_t S0 = sha_rotr(a, 2u) ^ sha_rotr(a, 13u) ^ sha_rotr(a, 22u);
		uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
		uint32_t temp2 = S0 + maj;

		h = g; g = f; f = e; e = d + temp1;
		d = c; c = b; b = a; a = temp1 + temp2;
	}

	ctx->state[0] += a; ctx->state[1] += b; ctx->state[2] += c; ctx->state[3] += d;
	ctx->state[4] += e; ctx->state[5] += f; ctx->state[6] += g; ctx->state[7] += h;
}

void rt_sha256_init(struct rt_sha256_ctx *ctx)
{
	ctx->state[0] = 0x6a09e667u;
	ctx->state[1] = 0xbb67ae85u;
	ctx->state[2] = 0x3c6ef372u;
	ctx->state[3] = 0xa54ff53au;
	ctx->state[4] = 0x510e527fu;
	ctx->state[5] = 0x9b05688cu;
	ctx->state[6] = 0x1f83d9abu;
	ctx->state[7] = 0x5be0cd19u;
	ctx->bitlen = 0;
	ctx->buflen = 0;
}

void rt_sha256_update(struct rt_sha256_ctx *ctx, const void *data, size_t len)
{
	const uint8_t *p = (const uint8_t *)data;
	while (len > 0)
	{
		size_t take = 64u - ctx->buflen;
		if (take > len)
			take = len;
		memcpy(ctx->buf + ctx->buflen, p, take);
		ctx->buflen += take;
		ctx->bitlen += (uint64_t)take * 8u;
		p += take;
		len -= take;
		if (ctx->buflen == 64u)
		{
			rt_sha256_transform(ctx, ctx->buf);
			ctx->buflen = 0;
		}
	}
}

void rt_sha256_final(struct rt_sha256_ctx *ctx, uint8_t out_digest[32])
{
	uint64_t total_bits = ctx->bitlen;
	int i;

	ctx->buf[ctx->buflen++] = 0x80u;
	if (ctx->buflen > 56u)
	{
		memset(ctx->buf + ctx->buflen, 0, 64u - ctx->buflen);
		rt_sha256_transform(ctx, ctx->buf);
		ctx->buflen = 0;
	}
	memset(ctx->buf + ctx->buflen, 0, 56u - ctx->buflen);
	for (i = 0; i < 8; i++)
		ctx->buf[56 + i] = (uint8_t)(total_bits >> (56 - i * 8));
	rt_sha256_transform(ctx, ctx->buf);

	for (i = 0; i < 8; i++)
	{
		out_digest[i * 4 + 0] = (uint8_t)(ctx->state[i] >> 24);
		out_digest[i * 4 + 1] = (uint8_t)(ctx->state[i] >> 16);
		out_digest[i * 4 + 2] = (uint8_t)(ctx->state[i] >> 8);
		out_digest[i * 4 + 3] = (uint8_t)(ctx->state[i]);
	}
}

void rt_mesh_uv_sha256(
	const float *uv,
	uint32_t vcount,
	const uint32_t *tris,
	uint32_t tcount,
	float scale_u,
	float scale_v,
	float uv_px_scale,
	uint8_t out_digest[32])
{
	struct rt_sha256_ctx sha;
	uint32_t fi;

	rt_sha256_init(&sha);
	for (fi = 0; fi < tcount; fi++)
	{
		float uv6[6];
		for (int c = 0; c < 3; c++)
		{
			uint32_t vi = tris[fi * 3u + (uint32_t)c];
			if (vi < vcount)
			{
				uv6[c * 2 + 0] = uv[vi * 2u + 0u] * scale_u * uv_px_scale;
				uv6[c * 2 + 1] = uv[vi * 2u + 1u] * scale_v * uv_px_scale;
			}
			else
			{
				uv6[c * 2 + 0] = 0.0f;
				uv6[c * 2 + 1] = 0.0f;
			}
		}
		rt_sha256_update(&sha, uv6, sizeof(uv6));
	}
	rt_sha256_final(&sha, out_digest);
}

static inline float rtm_recover_xbox_snorm16_uv(float u)
{
	long q = lrintf(u * 32767.0f);
	if (q < -32768L) q = -32768L;
	if (q > 32767L) q = 32767L;
	return ((float)(int16_t)q * 2.0f + 1.0f) / 65535.0f;
}

void rt_mesh_uv_sha256_canonical(
	const float *uv,
	uint32_t vcount,
	const uint32_t *tris,
	uint32_t tcount,
	float uv_px_scale,
	int recover_xbox_snorm16,
	uint8_t out_digest[32])
{
	struct rt_sha256_ctx sha;
	uint32_t fi;

	rt_sha256_init(&sha);
	for (fi = 0; fi < tcount; fi++)
	{
		float uv6[6];
		for (int c = 0; c < 3; c++)
		{
			uint32_t vi = tris[fi * 3u + (uint32_t)c];
			float uu = (vi < vcount) ? uv[vi * 2u + 0u] : 0.0f;
			float vv = (vi < vcount) ? uv[vi * 2u + 1u] : 0.0f;
			if (recover_xbox_snorm16)
			{
				uu = rtm_recover_xbox_snorm16_uv(uu);
				vv = rtm_recover_xbox_snorm16_uv(vv);
			}
			uv6[c * 2 + 0] = uu * uv_px_scale;
			uv6[c * 2 + 1] = vv * uv_px_scale;
		}
		if (uv6[4] < uv6[2] || (uv6[4] == uv6[2] && uv6[5] < uv6[3]))
		{
			float tu = uv6[2], tv = uv6[3];
			uv6[2] = uv6[4]; uv6[3] = uv6[5];
			uv6[4] = tu;     uv6[5] = tv;
		}
		rt_sha256_update(&sha, uv6, sizeof(uv6));
	}
	rt_sha256_final(&sha, out_digest);
}

/* ---------- rt_refine_mesh lifecycle ---------- */

void rt_refine_mesh_init(struct rt_refine_mesh *mesh)
{
	if (mesh)
		memset(mesh, 0, sizeof(*mesh));
}

void rt_refine_mesh_free(struct rt_refine_mesh *mesh)
{
	if (!mesh)
		return;
	free(mesh->pos);
	free(mesh->nrm);
	free(mesh->tan);
	free(mesh->bin);
	free(mesh->uv);
	free(mesh->nodes2);
	free(mesh->weights2);
	free(mesh->tris);
	free(mesh->mats);
	memset(mesh, 0, sizeof(*mesh));
}

int rt_refine_mesh_reserve(struct rt_refine_mesh *mesh, uint32_t vcap, uint32_t tcap)
{
	if (!mesh)
		return 0;
	if (vcap > mesh->vcap)
	{
		uint32_t cap = mesh->vcap ? mesh->vcap : 256u;
		while (cap < vcap)
		{
			if (cap > (UINT32_MAX >> 1)) { cap = vcap; break; }
			cap <<= 1;
		}
		float    *np = (float *)realloc(mesh->pos, (size_t)cap * 3u * sizeof(float));
		float    *nn = (float *)realloc(mesh->nrm, (size_t)cap * 3u * sizeof(float));
		float    *nt = (float *)realloc(mesh->tan, (size_t)cap * 3u * sizeof(float));
		float    *nb = (float *)realloc(mesh->bin, (size_t)cap * 3u * sizeof(float));
		float    *nu = (float *)realloc(mesh->uv,  (size_t)cap * 2u * sizeof(float));
		uint16_t *n2 = (uint16_t *)realloc(mesh->nodes2, (size_t)cap * 2u * sizeof(uint16_t));
		float    *nw = (float *)realloc(mesh->weights2, (size_t)cap * 2u * sizeof(float));
		if (np) mesh->pos = np;
		if (nn) mesh->nrm = nn;
		if (nt) mesh->tan = nt;
		if (nb) mesh->bin = nb;
		if (nu) mesh->uv  = nu;
		if (n2) mesh->nodes2 = n2;
		if (nw) mesh->weights2 = nw;
		if (!np || !nn || !nt || !nb || !nu || !n2 || !nw)
			return 0;
		mesh->vcap = cap;
	}
	if (tcap > mesh->tcap)
	{
		uint32_t cap = mesh->tcap ? mesh->tcap : 256u;
		while (cap < tcap)
		{
			if (cap > (UINT32_MAX >> 1)) { cap = tcap; break; }
			cap <<= 1;
		}
		uint32_t *nf = (uint32_t *)realloc(mesh->tris, (size_t)cap * 3u * sizeof(uint32_t));
		uint16_t *nm = (uint16_t *)realloc(mesh->mats, (size_t)cap * sizeof(uint16_t));
		if (nf) mesh->tris = nf;
		if (nm) mesh->mats = nm;
		if (!nf || !nm)
			return 0;
		mesh->tcap = cap;
	}
	return 1;
}

/* ---------- canonical 2-bone skinning helpers ---------- */

static void rtm_skin_canonicalize(int16_t n0, double w0, int16_t n1, double w1,
	int16_t *out_n0, double *out_w0, int16_t *out_n1, double *out_w1)
{
	if (w0 < 0.0) w0 = 0.0;
	if (w1 < 0.0) w1 = 0.0;
	if (n0 == n1)
	{
		w0 += w1;
		w1 = 0.0;
		n1 = -1;
	}
	if (w0 <= 1e-12 && w1 <= 1e-12)
	{
		*out_n0 = (n0 >= 0) ? n0 : 0;
		*out_w0 = 1.0;
		*out_n1 = -1;
		*out_w1 = 0.0;
		return;
	}
	if (w0 <= 1e-12)
	{
		*out_n0 = (n1 >= 0) ? n1 : 0;
		*out_w0 = 1.0;
		*out_n1 = -1;
		*out_w1 = 0.0;
		return;
	}
	if (w1 <= 1e-12 || n1 < 0)
	{
		*out_n0 = n0;
		*out_w0 = 1.0;
		*out_n1 = -1;
		*out_w1 = 0.0;
		return;
	}
	double sum = w0 + w1;
	w0 /= sum;
	w1 /= sum;
	if (n0 > n1)
	{
		int16_t tn = n0; double tw = w0;
		n0 = n1; w0 = w1;
		n1 = tn; w1 = tw;
	}
	*out_n0 = n0;
	*out_w0 = w0;
	*out_n1 = n1;
	*out_w1 = w1;
}

static inline double rtm_vert_bone_weight(const struct rt_refine_vert_d *v, int16_t bone)
{
	double w = 0.0;
	if (v->n0 == bone) w += v->w0;
	if (v->n1 == bone) w += v->w1;
	return w;
}

static inline int rtm_skin_equal(const struct rt_refine_vert_d *a, const struct rt_refine_vert_d *b)
{
	return (a->n0 == b->n0 && a->n1 == b->n1 &&
	        fabs(a->w0 - b->w0) <= 1e-9 && fabs(a->w1 - b->w1) <= 1e-9);
}

static int rtm_skin_midpoint(const struct rt_refine_vert_d *a, const struct rt_refine_vert_d *b,
	int16_t *out_n0, double *out_w0, int16_t *out_n1, double *out_w1)
{
	int16_t bones[4];
	double weights[4];
	int count = 0;
	int16_t src_n[4] = { a->n0, a->n1, b->n0, b->n1 };
	double  src_w[4] = { 0.5 * a->w0, 0.5 * a->w1, 0.5 * b->w0, 0.5 * b->w1 };

	for (int i = 0; i < 4; i++)
	{
		int found = 0;
		if (src_n[i] < 0 || src_w[i] <= 1e-12)
			continue;
		for (int j = 0; j < count; j++)
		{
			if (bones[j] == src_n[i])
			{
				weights[j] += src_w[i];
				found = 1;
				break;
			}
		}
		if (!found)
		{
			bones[count] = src_n[i];
			weights[count] = src_w[i];
			count++;
		}
	}
	if (count == 1)
		rtm_skin_canonicalize(bones[0], weights[0], -1, 0.0, out_n0, out_w0, out_n1, out_w1);
	else if (count == 2)
		rtm_skin_canonicalize(bones[0], weights[0], bones[1], weights[1], out_n0, out_w0, out_n1, out_w1);
	return count;
}

static void rtm_skin_bary_top2(
	const struct rt_refine_vert_d *v0,
	const struct rt_refine_vert_d *v1,
	const struct rt_refine_vert_d *v2,
	double b0, double b1, double b2,
	int max_nodes,
	int16_t *out_n0, double *out_w0, int16_t *out_n1, double *out_w1)
{
	double dense[64];
	int nlim = (max_nodes > 0 && max_nodes <= 64) ? max_nodes : 64;
	int best0 = -1, best1 = -1;

	memset(dense, 0, (size_t)nlim * sizeof(double));
	if (b0 > 0.0)
	{
		if (v0->n0 >= 0 && v0->n0 < nlim) dense[v0->n0] += b0 * v0->w0;
		if (v0->n1 >= 0 && v0->n1 < nlim) dense[v0->n1] += b0 * v0->w1;
	}
	if (b1 > 0.0)
	{
		if (v1->n0 >= 0 && v1->n0 < nlim) dense[v1->n0] += b1 * v1->w0;
		if (v1->n1 >= 0 && v1->n1 < nlim) dense[v1->n1] += b1 * v1->w1;
	}
	if (b2 > 0.0)
	{
		if (v2->n0 >= 0 && v2->n0 < nlim) dense[v2->n0] += b2 * v2->w0;
		if (v2->n1 >= 0 && v2->n1 < nlim) dense[v2->n1] += b2 * v2->w1;
	}
	for (int i = 0; i < nlim; i++)
	{
		if (dense[i] <= 1e-12)
			continue;
		if (best0 < 0 || dense[i] > dense[best0])
		{
			best1 = best0;
			best0 = i;
		}
		else if (best1 < 0 || dense[i] > dense[best1])
		{
			best1 = i;
		}
	}
	if (best0 < 0)
		rtm_skin_canonicalize(v0->n0, 1.0, -1, 0.0, out_n0, out_w0, out_n1, out_w1);
	else if (best1 < 0)
		rtm_skin_canonicalize((int16_t)best0, 1.0, -1, 0.0, out_n0, out_w0, out_n1, out_w1);
	else
		rtm_skin_canonicalize((int16_t)best0, dense[best0], (int16_t)best1, dense[best1],
			out_n0, out_w0, out_n1, out_w1);
}

/* ---------- generic K-D tree (3D / 5D) ---------- */

struct rtm_kdtree
{
	int dim;
	int64_t count;
	const double *pts;
	int64_t *order;
	int *split_axis;
	double *split_val;
	int64_t *left_child;
	int64_t *right_child;
	int64_t *start_idx;
	int64_t *end_idx;
	int64_t node_count;
	int64_t node_cap;
};

static void rtm_kdtree_free(struct rtm_kdtree *kd)
{
	if (!kd)
		return;
	free(kd->order);
	free(kd->split_axis);
	free(kd->split_val);
	free(kd->left_child);
	free(kd->right_child);
	free(kd->start_idx);
	free(kd->end_idx);
	memset(kd, 0, sizeof(*kd));
}

static int64_t rtm_kd_partition(struct rtm_kdtree *kd, int64_t lo, int64_t hi, int axis, double pivot)
{
	int64_t i = lo, j = hi - 1;
	int dim = kd->dim;

	while (i <= j)
	{
		while (i <= j && kd->pts[kd->order[i] * dim + axis] < pivot) i++;
		while (i <= j && kd->pts[kd->order[j] * dim + axis] >= pivot) j--;
		if (i < j)
		{
			int64_t tmp = kd->order[i];
			kd->order[i] = kd->order[j];
			kd->order[j] = tmp;
			i++; j--;
		}
	}
	return i;
}

static int64_t rtm_kd_build_rec(struct rtm_kdtree *kd, int64_t lo, int64_t hi)
{
	int64_t nid = kd->node_count++;
	int64_t n = hi - lo;
	int dim = kd->dim;
	int best_axis = 0;
	double best_span = -1.0;
	double best_mid = 0.0;

	kd->start_idx[nid] = lo;
	kd->end_idx[nid] = hi;
	kd->left_child[nid] = -1;
	kd->right_child[nid] = -1;
	kd->split_axis[nid] = -1;
	kd->split_val[nid] = 0.0;

	if (n <= 16)
		return nid;

	for (int d = 0; d < dim; d++)
	{
		double mn = kd->pts[kd->order[lo] * dim + d];
		double mx = mn;
		for (int64_t i = lo + 1; i < hi; i++)
		{
			double v = kd->pts[kd->order[i] * dim + d];
			if (v < mn) mn = v;
			if (v > mx) mx = v;
		}
		if (mx - mn > best_span)
		{
			best_span = mx - mn;
			best_axis = d;
			best_mid = 0.5 * (mn + mx);
		}
	}
	if (best_span <= 1e-12)
		return nid;

	int64_t mid = rtm_kd_partition(kd, lo, hi, best_axis, best_mid);
	if (mid <= lo || mid >= hi)
		return nid;

	kd->split_axis[nid] = best_axis;
	kd->split_val[nid] = best_mid;
	kd->left_child[nid] = rtm_kd_build_rec(kd, lo, mid);
	kd->right_child[nid] = rtm_kd_build_rec(kd, mid, hi);
	return nid;
}

static int rtm_kdtree_build(struct rtm_kdtree *kd, const double *pts, int64_t count, int dim)
{
	memset(kd, 0, sizeof(*kd));
	if (!pts || count <= 0 || dim <= 0)
		return 0;
	kd->dim = dim;
	kd->count = count;
	kd->pts = pts;
	kd->node_cap = count * 2 + 4;
	kd->order = (int64_t *)malloc((size_t)count * sizeof(int64_t));
	kd->split_axis = (int *)malloc((size_t)kd->node_cap * sizeof(int));
	kd->split_val = (double *)malloc((size_t)kd->node_cap * sizeof(double));
	kd->left_child = (int64_t *)malloc((size_t)kd->node_cap * sizeof(int64_t));
	kd->right_child = (int64_t *)malloc((size_t)kd->node_cap * sizeof(int64_t));
	kd->start_idx = (int64_t *)malloc((size_t)kd->node_cap * sizeof(int64_t));
	kd->end_idx = (int64_t *)malloc((size_t)kd->node_cap * sizeof(int64_t));
	if (!kd->order || !kd->split_axis || !kd->split_val ||
		!kd->left_child || !kd->right_child || !kd->start_idx || !kd->end_idx)
	{
		rtm_kdtree_free(kd);
		return 0;
	}
	for (int64_t i = 0; i < count; i++)
		kd->order[i] = i;
	rtm_kd_build_rec(kd, 0, count);
	return 1;
}

struct rtm_knn_state
{
	const double *query;
	int k;
	int found;
	int64_t *ids;
	double *d2s;
	double worst_d2;
};

static void rtm_knn_insert(struct rtm_knn_state *st, int64_t id, double d2)
{
	int pos;
	if (st->found < st->k)
		pos = st->found++;
	else if (d2 < st->d2s[st->k - 1])
		pos = st->k - 1;
	else
		return;
	while (pos > 0 && d2 < st->d2s[pos - 1])
	{
		st->d2s[pos] = st->d2s[pos - 1];
		st->ids[pos] = st->ids[pos - 1];
		pos--;
	}
	st->d2s[pos] = d2;
	st->ids[pos] = id;
	if (st->found == st->k)
		st->worst_d2 = st->d2s[st->k - 1];
}

static void rtm_kd_knn_rec(const struct rtm_kdtree *kd, int64_t nid, struct rtm_knn_state *st)
{
	int axis = kd->split_axis[nid];
	int dim = kd->dim;

	if (axis < 0)
	{
		for (int64_t i = kd->start_idx[nid]; i < kd->end_idx[nid]; i++)
		{
			int64_t idx = kd->order[i];
			const double *p = &kd->pts[idx * dim];
			double d2 = 0.0;
			for (int d = 0; d < dim; d++)
			{
				double diff = st->query[d] - p[d];
				d2 += diff * diff;
			}
			if (st->found < st->k || d2 < st->worst_d2)
				rtm_knn_insert(st, idx, d2);
		}
		return;
	}
	double diff = st->query[axis] - kd->split_val[nid];
	int64_t first  = (diff < 0.0) ? kd->left_child[nid] : kd->right_child[nid];
	int64_t second = (diff < 0.0) ? kd->right_child[nid] : kd->left_child[nid];
	if (first >= 0)
		rtm_kd_knn_rec(kd, first, st);
	if (second >= 0 && (st->found < st->k || diff * diff < st->worst_d2))
		rtm_kd_knn_rec(kd, second, st);
}

static int rtm_kdtree_knn(const struct rtm_kdtree *kd, const double *query, int k, int64_t *out_ids, double *out_d2)
{
	struct rtm_knn_state st;
	st.query = query;
	st.k = (k > (int)kd->count) ? (int)kd->count : k;
	st.found = 0;
	st.ids = out_ids;
	st.d2s = out_d2;
	st.worst_d2 = DBL_MAX;
	if (st.k <= 0 || kd->node_count <= 0)
		return 0;
	rtm_kd_knn_rec(kd, 0, &st);
	return st.found;
}

/* ---------- position welding & edge hash ---------- */

static inline uint64_t rtm_hash_pos_key(int64_t kx, int64_t ky, int64_t kz)
{
	uint64_t h = 14695981039346656037ULL;
	h = (h ^ (uint64_t)kx) * 1099511628211ULL;
	h = (h ^ (uint64_t)ky) * 1099511628211ULL;
	h = (h ^ (uint64_t)kz) * 1099511628211ULL;
	return h;
}

static inline int64_t rtm_quant_pos(double x) { return (int64_t)floor(x * 1e5 + 0.5); }

static int64_t rtm_weld_positions(
	const struct rt_refine_vert_d *verts,
	uint32_t vcount,
	uint32_t *out_ix,
	double *out_pos /* 3 * vcount capacity */)
{
	uint64_t hcap = 64u;
	while (hcap < (uint64_t)vcount * 2u)
		hcap <<= 1;
	uint64_t mask = hcap - 1u;
	int64_t *head = (int64_t *)malloc((size_t)hcap * sizeof(int64_t));
	int64_t *next = (int64_t *)malloc((size_t)vcount * sizeof(int64_t));
	if (!head || !next)
	{
		free(head);
		free(next);
		return -1;
	}
	for (uint64_t i = 0; i < hcap; i++)
		head[i] = -1;

	int64_t npos = 0;
	for (uint32_t i = 0; i < vcount; i++)
	{
		double px = verts[i].p[0], py = verts[i].p[1], pz = verts[i].p[2];
		int64_t kx = rtm_quant_pos(px), ky = rtm_quant_pos(py), kz = rtm_quant_pos(pz);
		int64_t found = -1;

		for (int dx = -1; dx <= 1 && found < 0; dx++)
		{
			for (int dy = -1; dy <= 1 && found < 0; dy++)
			{
				for (int dz = -1; dz <= 1 && found < 0; dz++)
				{
					uint64_t slot = rtm_hash_pos_key(kx + dx, ky + dy, kz + dz) & mask;
					int64_t cur = head[slot];
					while (cur >= 0)
					{
						if (fabs(out_pos[cur * 3 + 0] - px) <= 1e-6 &&
							fabs(out_pos[cur * 3 + 1] - py) <= 1e-6 &&
							fabs(out_pos[cur * 3 + 2] - pz) <= 1e-6)
						{
							found = cur;
							break;
						}
						cur = next[cur];
					}
				}
			}
		}
		if (found >= 0)
		{
			out_ix[i] = (uint32_t)found;
		}
		else
		{
			uint64_t slot = rtm_hash_pos_key(kx, ky, kz) & mask;
			out_pos[npos * 3 + 0] = px;
			out_pos[npos * 3 + 1] = py;
			out_pos[npos * 3 + 2] = pz;
			out_ix[i] = (uint32_t)npos;
			next[npos] = head[slot];
			head[slot] = npos;
			npos++;
		}
	}

	free(head);
	free(next);
	return npos;
}

struct rtm_edge_slot
{
	uint32_t lo;
	uint32_t hi;
	uint32_t count;
	uint32_t votes;
	int64_t  he0;
	int64_t  he1;
	uint32_t mid_vert;
};

static inline uint64_t rtm_edge_hash(uint32_t lo, uint32_t hi)
{
	return ((uint64_t)lo * 73856093ULL) ^ ((uint64_t)hi * 19349663ULL);
}

static uint64_t rtm_edge_find_or_insert(
	struct rtm_edge_slot *table,
	uint64_t mask,
	uint32_t a,
	uint32_t b,
	int *out_is_new)
{
	uint32_t lo = (a < b) ? a : b;
	uint32_t hi = (a < b) ? b : a;
	uint64_t slot = rtm_edge_hash(lo, hi) & mask;

	for (;;)
	{
		if (table[slot].count == 0u)
		{
			table[slot].lo = lo;
			table[slot].hi = hi;
			table[slot].count = 0u;
			table[slot].votes = 0u;
			table[slot].he0 = -1;
			table[slot].he1 = -1;
			table[slot].mid_vert = UINT32_MAX;
			if (out_is_new) *out_is_new = 1;
			return slot;
		}
		if (table[slot].lo == lo && table[slot].hi == hi)
		{
			if (out_is_new) *out_is_new = 0;
			return slot;
		}
		slot = (slot + 1u) & mask;
	}
}

/* ---------- generic 5-pass selective edge refinement ---------- */

int rt_mesh_selective_refine(
	const struct rt_refine_vert_d *in_verts,
	uint32_t in_vcount,
	const uint32_t *in_faces,
	uint32_t in_tcount,
	int max_passes,
	uint32_t max_verts,
	uint32_t max_tris,
	rt_refine_edge_pred_fn pred,
	void *pred_user,
	struct rt_refine_vert_d **out_verts,
	uint32_t *out_vcount,
	uint32_t **out_faces,
	uint32_t *out_tcount,
	uint32_t **out_source_faces)
{
	if (!in_verts || !in_faces || !in_vcount || !in_tcount || !pred)
		return 0;

	uint32_t vcount = in_vcount;
	uint32_t tcount = in_tcount;
	struct rt_refine_vert_d *verts = (struct rt_refine_vert_d *)malloc((size_t)vcount * sizeof(*verts));
	uint32_t *faces = (uint32_t *)malloc((size_t)tcount * 3u * sizeof(uint32_t));
	uint32_t *sources = (uint32_t *)malloc((size_t)tcount * sizeof(uint32_t));
	if (!verts || !faces || !sources)
	{
		free(verts); free(faces); free(sources);
		return 0;
	}
	memcpy(verts, in_verts, (size_t)vcount * sizeof(*verts));
	memcpy(faces, in_faces, (size_t)tcount * 3u * sizeof(uint32_t));
	for (uint32_t i = 0; i < tcount; i++)
		sources[i] = i;

	for (int step = 0; step < max_passes; step++)
	{
		uint64_t geo_cap = 64u;
		while (geo_cap < (uint64_t)tcount * 6u)
			geo_cap <<= 1;
		uint64_t geo_mask = geo_cap - 1u;

		uint32_t *weld_ix = (uint32_t *)malloc((size_t)vcount * sizeof(uint32_t));
		double   *weld_pos = (double *)malloc((size_t)vcount * 3u * sizeof(double));
		uint8_t  *split = (uint8_t *)calloc((size_t)tcount * 3u, 1u);
		uint64_t *he_geo_slot = (uint64_t *)malloc((size_t)tcount * 3u * sizeof(uint64_t));
		struct rtm_edge_slot *geo_tbl = (struct rtm_edge_slot *)calloc((size_t)geo_cap, sizeof(*geo_tbl));

		if (!weld_ix || !weld_pos || !split || !he_geo_slot || !geo_tbl ||
			rtm_weld_positions(verts, vcount, weld_ix, weld_pos) < 0)
		{
			free(weld_ix); free(weld_pos); free(split); free(he_geo_slot); free(geo_tbl);
			free(verts); free(faces); free(sources);
			return 0;
		}

		for (uint32_t fi = 0; fi < tcount; fi++)
		{
			for (uint32_t e = 0; e < 3u; e++)
			{
				uint32_t va = faces[fi * 3u + e];
				uint32_t vb = faces[fi * 3u + ((e + 1u) % 3u)];
				uint32_t wa = weld_ix[va];
				uint32_t wb = weld_ix[vb];
				int64_t  he = (int64_t)fi * 3 + (int64_t)e;
				uint64_t slot = rtm_edge_find_or_insert(geo_tbl, geo_mask, wa, wb, NULL);
				int16_t mn0, mn1;
				double  mw0, mw1;
				int sel = 0;

				if (rtm_skin_midpoint(&verts[va], &verts[vb], &mn0, &mw0, &mn1, &mw1) <= 2)
					sel = pred(&verts[va], &verts[vb], pred_user) ? 1 : 0;

				he_geo_slot[he] = slot;
				if (geo_tbl[slot].count == 0u)
					geo_tbl[slot].he0 = he;
				else if (geo_tbl[slot].count == 1u)
					geo_tbl[slot].he1 = he;
				geo_tbl[slot].count++;
				geo_tbl[slot].votes += (uint32_t)sel;
			}
		}

		uint32_t split_count = 0u;
		for (uint32_t fi = 0; fi < tcount; fi++)
		{
			for (uint32_t e = 0; e < 3u; e++)
			{
				int64_t he = (int64_t)fi * 3 + (int64_t)e;
				const struct rtm_edge_slot *es = &geo_tbl[he_geo_slot[he]];
				if (es->count == 2u && es->votes == 2u)
				{
					int64_t h0 = es->he0, h1 = es->he1;
					uint32_t f0 = (uint32_t)(h0 / 3), e0 = (uint32_t)(h0 % 3);
					uint32_t f1 = (uint32_t)(h1 / 3), e1 = (uint32_t)(h1 % 3);
					uint32_t a0 = faces[f0 * 3u + e0], b0 = faces[f0 * 3u + ((e0 + 1u) % 3u)];
					uint32_t a1 = faces[f1 * 3u + e1], b1 = faces[f1 * 3u + ((e1 + 1u) % 3u)];

					if (weld_ix[a0] > weld_ix[b0]) { uint32_t t = a0; a0 = b0; b0 = t; }
					if (weld_ix[a1] > weld_ix[b1]) { uint32_t t = a1; a1 = b1; b1 = t; }
					if (rtm_skin_equal(&verts[a0], &verts[a1]) && rtm_skin_equal(&verts[b0], &verts[b1]))
					{
						split[he] = 1u;
						split_count++;
					}
				}
			}
		}

		if (split_count == 0u)
		{
			free(weld_ix); free(weld_pos); free(split); free(he_geo_slot); free(geo_tbl);
			break;
		}

		uint64_t vert_cap = 64u;
		while (vert_cap < (uint64_t)split_count * 4u)
			vert_cap <<= 1;
		uint64_t vert_mask = vert_cap - 1u;
		struct rtm_edge_slot *vert_tbl = (struct rtm_edge_slot *)calloc((size_t)vert_cap, sizeof(*vert_tbl));
		uint32_t *mid_idx = (uint32_t *)malloc((size_t)tcount * 3u * sizeof(uint32_t));
		if (!vert_tbl || !mid_idx)
		{
			free(vert_tbl); free(mid_idx);
			free(weld_ix); free(weld_pos); free(split); free(he_geo_slot); free(geo_tbl);
			free(verts); free(faces); free(sources);
			return 0;
		}

		uint32_t new_verts = 0u;
		for (uint32_t fi = 0; fi < tcount; fi++)
		{
			for (uint32_t e = 0; e < 3u; e++)
			{
				size_t he = (size_t)fi * 3u + (size_t)e;
				mid_idx[he] = UINT32_MAX;
				if (!split[he])
					continue;
				uint32_t va = faces[fi * 3u + e];
				uint32_t vb = faces[fi * 3u + ((e + 1u) % 3u)];
				int is_new = 0;
				uint64_t slot = rtm_edge_find_or_insert(vert_tbl, vert_mask, va, vb, &is_new);
				if (is_new)
				{
					vert_tbl[slot].count = 1u;
					vert_tbl[slot].mid_vert = vcount + new_verts;
					new_verts++;
				}
				mid_idx[he] = vert_tbl[slot].mid_vert;
			}
		}

		uint32_t new_tcount = tcount + split_count;
		if ((max_verts > 0u && vcount + new_verts > max_verts) ||
			(max_tris > 0u && new_tcount > max_tris))
		{
			free(vert_tbl); free(mid_idx);
			free(weld_ix); free(weld_pos); free(split); free(he_geo_slot); free(geo_tbl);
			break;
		}

		struct rt_refine_vert_d *next_verts = (struct rt_refine_vert_d *)malloc((size_t)(vcount + new_verts) * sizeof(*next_verts));
		uint32_t *next_faces = (uint32_t *)malloc((size_t)new_tcount * 3u * sizeof(uint32_t));
		uint32_t *next_sources = (uint32_t *)malloc((size_t)new_tcount * sizeof(uint32_t));
		if (!next_verts || !next_faces || !next_sources)
		{
			free(next_verts); free(next_faces); free(next_sources);
			free(vert_tbl); free(mid_idx);
			free(weld_ix); free(weld_pos); free(split); free(he_geo_slot); free(geo_tbl);
			free(verts); free(faces); free(sources);
			return 0;
		}
		memcpy(next_verts, verts, (size_t)vcount * sizeof(*next_verts));

		for (uint64_t i = 0; i < vert_cap; i++)
		{
			if (vert_tbl[i].count > 0u)
			{
				const struct rt_refine_vert_d *va = &verts[vert_tbl[i].lo];
				const struct rt_refine_vert_d *vb = &verts[vert_tbl[i].hi];
				struct rt_refine_vert_d *dst = &next_verts[vert_tbl[i].mid_vert];
				for (int k = 0; k < 3; k++)
				{
					dst->p[k] = 0.5 * (va->p[k] + vb->p[k]);
					dst->n[k] = 0.5 * (va->n[k] + vb->n[k]);
					dst->t[k] = 0.5 * (va->t[k] + vb->t[k]);
					dst->b[k] = 0.5 * (va->b[k] + vb->b[k]);
				}
				dst->uv[0] = 0.5 * (va->uv[0] + vb->uv[0]);
				dst->uv[1] = 0.5 * (va->uv[1] + vb->uv[1]);
				rtm_skin_midpoint(va, vb, &dst->n0, &dst->w0, &dst->n1, &dst->w1);
			}
		}

		uint32_t out_fi = 0u;
		for (uint32_t fi = 0; fi < tcount; fi++)
		{
			int s0 = (int)split[fi * 3u + 0u];
			int s1 = (int)split[fi * 3u + 1u];
			int s2 = (int)split[fi * 3u + 2u];
			int deg = s0 + s1 + s2;
			uint32_t src = sources[fi];

			if (deg == 0)
			{
				next_faces[out_fi * 3u + 0u] = faces[fi * 3u + 0u];
				next_faces[out_fi * 3u + 1u] = faces[fi * 3u + 1u];
				next_faces[out_fi * 3u + 2u] = faces[fi * 3u + 2u];
				next_sources[out_fi++] = src;
			}
			else
			{
				uint32_t start = 0u;
				if (deg == 1) start = s0 ? 0u : (s1 ? 1u : 2u);
				else if (deg == 2) start = (!s0) ? 0u : ((!s1) ? 1u : 2u);

				uint32_t a  = faces[fi * 3u + start];
				uint32_t b  = faces[fi * 3u + ((start + 1u) % 3u)];
				uint32_t c  = faces[fi * 3u + ((start + 2u) % 3u)];
				uint32_t ab = mid_idx[fi * 3u + start];
				uint32_t bc = mid_idx[fi * 3u + ((start + 1u) % 3u)];
				uint32_t ca = mid_idx[fi * 3u + ((start + 2u) % 3u)];

				if (deg == 1)
				{
					next_faces[out_fi * 3u + 0u] = a;  next_faces[out_fi * 3u + 1u] = ab; next_faces[out_fi * 3u + 2u] = c;  next_sources[out_fi++] = src;
					next_faces[out_fi * 3u + 0u] = ab; next_faces[out_fi * 3u + 1u] = b;  next_faces[out_fi * 3u + 2u] = c;  next_sources[out_fi++] = src;
				}
				else if (deg == 2)
				{
					next_faces[out_fi * 3u + 0u] = a;  next_faces[out_fi * 3u + 1u] = b;  next_faces[out_fi * 3u + 2u] = bc; next_sources[out_fi++] = src;
					next_faces[out_fi * 3u + 0u] = a;  next_faces[out_fi * 3u + 1u] = bc; next_faces[out_fi * 3u + 2u] = ca; next_sources[out_fi++] = src;
					next_faces[out_fi * 3u + 0u] = ca; next_faces[out_fi * 3u + 1u] = bc; next_faces[out_fi * 3u + 2u] = c;  next_sources[out_fi++] = src;
				}
				else
				{
					next_faces[out_fi * 3u + 0u] = a;  next_faces[out_fi * 3u + 1u] = ab; next_faces[out_fi * 3u + 2u] = ca; next_sources[out_fi++] = src;
					next_faces[out_fi * 3u + 0u] = b;  next_faces[out_fi * 3u + 1u] = bc; next_faces[out_fi * 3u + 2u] = ab; next_sources[out_fi++] = src;
					next_faces[out_fi * 3u + 0u] = c;  next_faces[out_fi * 3u + 1u] = ca; next_faces[out_fi * 3u + 2u] = bc; next_sources[out_fi++] = src;
					next_faces[out_fi * 3u + 0u] = ab; next_faces[out_fi * 3u + 1u] = bc; next_faces[out_fi * 3u + 2u] = ca; next_sources[out_fi++] = src;
				}
			}
		}

		free(vert_tbl); free(mid_idx);
		free(weld_ix); free(weld_pos); free(split); free(he_geo_slot); free(geo_tbl);
		free(verts); free(faces); free(sources);

		verts = next_verts;
		faces = next_faces;
		sources = next_sources;
		vcount += new_verts;
		tcount = out_fi;
	}

	for (uint32_t i = 0; i < vcount; i++)
	{
		v3_unit(verts[i].n);
		v3_unit(verts[i].t);
		v3_unit(verts[i].b);
	}

	*out_verts = verts;
	*out_vcount = vcount;
	*out_faces = faces;
	*out_tcount = tcount;
	if (out_source_faces)
		*out_source_faces = sources;
	else
		free(sources);
	return 1;
}

/* ---------- generic N-pose Jacobian signed-area guard ---------- */

static void rtm_pose_point_scaled(
	const double p[3],
	int16_t n0, double w0, int16_t n1, double w1,
	const double (*pose_mats)[4][4],
	double pos_scale,
	double out[3])
{
	if (n1 < 0 || w1 <= 1e-12)
	{
		for (int r = 0; r < 3; r++)
		{
			out[r] = pose_mats[n0][r][0] * p[0]
			       + pose_mats[n0][r][1] * p[1]
			       + pose_mats[n0][r][2] * p[2]
			       + pose_mats[n0][r][3] * pos_scale;
		}
		return;
	}
	double m[3][4];
	for (int r = 0; r < 3; r++)
		for (int c = 0; c < 4; c++)
			m[r][c] = w0 * pose_mats[n0][r][c] + w1 * pose_mats[n1][r][c];
	for (int r = 0; r < 3; r++)
		out[r] = m[r][0] * p[0] + m[r][1] * p[1] + m[r][2] * p[2] + m[r][3] * pos_scale;
}

int rt_mesh_pose_guard(
	const struct rt_refine_vert_d *verts,
	uint32_t vcount,
	const uint32_t *faces,
	uint32_t tcount,
	const uint32_t *weld_ix,
	const uint32_t *weld_faces,
	const double *base_pos,
	uint32_t npos,
	const uint8_t *fixed,
	double *delta,
	const double (*poses)[4][4],
	int num_poses,
	int node_count,
	double pos_scale,
	double min_ratio_target,
	int max_iters,
	double d2_cutoff,
	double sigma,
	double damp_strength,
	double *out_min_ratio)
{
	double min_ratio = 1.0;
	uint32_t *active_faces = (uint32_t *)malloc((size_t)tcount * sizeof(uint32_t));
	uint32_t active_count = 0u;

	if (!active_faces)
		return 0;
	for (uint32_t fi = 0; fi < tcount; fi++)
	{
		int moved = 0;
		for (int c = 0; c < 3; c++)
		{
			uint32_t pi = weld_faces[fi * 3u + (uint32_t)c];
			if (delta[pi * 3u + 0u] != 0.0 || delta[pi * 3u + 1u] != 0.0 || delta[pi * 3u + 2u] != 0.0)
			{
				moved = 1;
				break;
			}
		}
		if (moved)
			active_faces[active_count++] = fi;
	}

	if (active_count == 0u || num_poses <= 0)
	{
		free(active_faces);
		if (out_min_ratio) *out_min_ratio = 1.0;
		return 1;
	}

	int64_t  *vert_remap   = (int64_t *)malloc((size_t)vcount * sizeof(int64_t));
	uint32_t *used_verts   = (uint32_t *)malloc((size_t)vcount * sizeof(uint32_t));
	uint32_t *af_idx       = (uint32_t *)malloc((size_t)active_count * 3u * sizeof(uint32_t));
	double   *orig_areas   = (double *)malloc((size_t)num_poses * (size_t)active_count * 3u * sizeof(double));
	double   *orig_norms   = (double *)malloc((size_t)num_poses * (size_t)active_count * sizeof(double));
	double   *posed_tmp    = (double *)malloc((size_t)vcount * 3u * sizeof(double));
	uint8_t  *bad_pos_mark = (uint8_t *)malloc((size_t)npos);
	double   *bad_pts      = (double *)malloc((size_t)npos * 3u * sizeof(double));
	if (!vert_remap || !used_verts || !af_idx || !orig_areas || !orig_norms ||
		!posed_tmp || !bad_pos_mark || !bad_pts)
	{
		free(vert_remap); free(used_verts); free(af_idx);
		free(orig_areas); free(orig_norms); free(posed_tmp);
		free(bad_pos_mark); free(bad_pts); free(active_faces);
		return 0;
	}

	for (uint32_t i = 0; i < vcount; i++)
		vert_remap[i] = -1;
	uint32_t used_count = 0u;
	for (uint32_t i = 0; i < active_count; i++)
	{
		uint32_t f = active_faces[i];
		for (int c = 0; c < 3; c++)
		{
			uint32_t vi = faces[f * 3u + (uint32_t)c];
			if (vert_remap[vi] < 0)
			{
				vert_remap[vi] = (int64_t)used_count;
				used_verts[used_count++] = vi;
			}
			af_idx[i * 3u + (uint32_t)c] = (uint32_t)vert_remap[vi];
		}
	}

	for (int p = 0; p < num_poses; p++)
	{
		const double (*pm)[4][4] = poses + (size_t)p * (size_t)node_count;
		for (uint32_t i = 0; i < used_count; i++)
		{
			const struct rt_refine_vert_d *vc = &verts[used_verts[i]];
			rtm_pose_point_scaled(vc->p, vc->n0, vc->w0, vc->n1, vc->w1, pm, pos_scale, &posed_tmp[i * 3u]);
		}
		for (uint32_t i = 0; i < active_count; i++)
		{
			double a[3];
			size_t base = (size_t)p * (size_t)active_count + (size_t)i;
			v3_tri_area(&posed_tmp[af_idx[i * 3u + 0u] * 3u],
			            &posed_tmp[af_idx[i * 3u + 1u] * 3u],
			            &posed_tmp[af_idx[i * 3u + 2u] * 3u], a);
			orig_areas[base * 3u + 0u] = a[0];
			orig_areas[base * 3u + 1u] = a[1];
			orig_areas[base * 3u + 2u] = a[2];
			orig_norms[base] = v3_dot(a, a);
		}
	}

	double inv_2sigma2 = 0.5 / (sigma * sigma);
	for (int it = 0; it < max_iters; it++)
	{
		int64_t bad_pt_count = 0;
		double iter_min_ratio = 1e9;
		memset(bad_pos_mark, 0, (size_t)npos);

		for (int p = 0; p < num_poses; p++)
		{
			const double (*pm)[4][4] = poses + (size_t)p * (size_t)node_count;
			for (uint32_t i = 0; i < used_count; i++)
			{
				uint32_t vi = used_verts[i];
				uint32_t pi = weld_ix[vi];
				const struct rt_refine_vert_d *vc = &verts[vi];
				double cp[3] = {
					vc->p[0] + delta[pi * 3u + 0u],
					vc->p[1] + delta[pi * 3u + 1u],
					vc->p[2] + delta[pi * 3u + 2u]
				};
				rtm_pose_point_scaled(cp, vc->n0, vc->w0, vc->n1, vc->w1, pm, pos_scale, &posed_tmp[i * 3u]);
			}
			for (uint32_t i = 0; i < active_count; i++)
			{
				size_t base = (size_t)p * (size_t)active_count + (size_t)i;
				double nrm = orig_norms[base];
				if (nrm <= 1e-18)
					continue;
				double a[3];
				v3_tri_area(&posed_tmp[af_idx[i * 3u + 0u] * 3u],
				            &posed_tmp[af_idx[i * 3u + 1u] * 3u],
				            &posed_tmp[af_idx[i * 3u + 2u] * 3u], a);
				double ratio = v3_dot(a, &orig_areas[base * 3u]) / nrm;
				if (ratio < iter_min_ratio)
					iter_min_ratio = ratio;
				if (ratio < min_ratio_target)
				{
					uint32_t f = active_faces[i];
					bad_pos_mark[weld_faces[f * 3u + 0u]] = 1u;
					bad_pos_mark[weld_faces[f * 3u + 1u]] = 1u;
					bad_pos_mark[weld_faces[f * 3u + 2u]] = 1u;
				}
			}
		}

		min_ratio = iter_min_ratio;
		for (uint32_t i = 0; i < npos; i++)
		{
			if (bad_pos_mark[i])
			{
				bad_pts[bad_pt_count * 3 + 0] = base_pos[i * 3u + 0u];
				bad_pts[bad_pt_count * 3 + 1] = base_pos[i * 3u + 1u];
				bad_pts[bad_pt_count * 3 + 2] = base_pos[i * 3u + 2u];
				bad_pt_count++;
			}
		}
		if (bad_pt_count == 0)
			break;

		struct rtm_kdtree bad_kd;
		if (!rtm_kdtree_build(&bad_kd, bad_pts, bad_pt_count, 3))
		{
			free(vert_remap); free(used_verts); free(af_idx);
			free(orig_areas); free(orig_norms); free(posed_tmp);
			free(bad_pos_mark); free(bad_pts); free(active_faces);
			return 0;
		}
		for (uint32_t i = 0; i < npos; i++)
		{
			if (fixed && fixed[i])
				continue;
			if (delta[i * 3u + 0u] == 0.0 && delta[i * 3u + 1u] == 0.0 && delta[i * 3u + 2u] == 0.0)
				continue;
			int64_t nid = 0;
			double d2 = 0.0;
			rtm_kdtree_knn(&bad_kd, &base_pos[i * 3u], 1, &nid, &d2);
			if (d2 < d2_cutoff)
			{
				double damp = 1.0 - damp_strength * exp(-d2 * inv_2sigma2);
				delta[i * 3u + 0u] *= damp;
				delta[i * 3u + 1u] *= damp;
				delta[i * 3u + 2u] *= damp;
			}
		}
		rtm_kdtree_free(&bad_kd);
	}

	free(vert_remap); free(used_verts); free(af_idx);
	free(orig_areas); free(orig_norms); free(posed_tmp);
	free(bad_pos_mark); free(bad_pts); free(active_faces);
	if (out_min_ratio)
		*out_min_ratio = min_ratio;
	return 1;
}

/* ---------- Gram-Schmidt TBN & winding ---------- */

static void rt_mesh_rebuild_tbn_range(struct rt_refine_mesh *mesh, const float *orig_nrm, uint32_t v0, uint32_t v1)
{
	if (!mesh || !mesh->nrm || !mesh->tan || !mesh->bin || v1 <= v0 || v1 > mesh->vcount)
		return;
	for (uint32_t i = v0; i < v1; i++)
	{
		double n[3] = { mesh->nrm[i * 3u + 0u], mesh->nrm[i * 3u + 1u], mesh->nrm[i * 3u + 2u] };
		double t[3] = { mesh->tan[i * 3u + 0u], mesh->tan[i * 3u + 1u], mesh->tan[i * 3u + 2u] };
		double b[3] = { mesh->bin[i * 3u + 0u], mesh->bin[i * 3u + 1u], mesh->bin[i * 3u + 2u] };
		double on[3];
		if (orig_nrm)
		{
			on[0] = orig_nrm[i * 3u + 0u];
			on[1] = orig_nrm[i * 3u + 1u];
			on[2] = orig_nrm[i * 3u + 2u];
		}
		else
		{
			on[0] = n[0]; on[1] = n[1]; on[2] = n[2];
		}
		v3_unit(n);
		double cross_orig[3], cross_new[3], tv[3], bv[3];
		v3_cross(on, t, cross_orig);
		double hand = (v3_dot(cross_orig, b) < 0.0) ? -1.0 : 1.0;

		double dot_nt = v3_dot(n, t);
		tv[0] = t[0] - n[0] * dot_nt;
		tv[1] = t[1] - n[1] * dot_nt;
		tv[2] = t[2] - n[2] * dot_nt;
		if (v3_len(tv) <= 1e-6)
		{
			double ref[3] = { (fabs(n[0]) < 0.9) ? 1.0 : 0.0, (fabs(n[0]) < 0.9) ? 0.0 : 1.0, 0.0 };
			v3_cross(n, ref, tv);
		}
		v3_unit(tv);
		v3_cross(n, tv, cross_new);
		bv[0] = cross_new[0] * hand;
		bv[1] = cross_new[1] * hand;
		bv[2] = cross_new[2] * hand;
		v3_unit(bv);

		mesh->nrm[i * 3u + 0u] = (float)n[0];
		mesh->nrm[i * 3u + 1u] = (float)n[1];
		mesh->nrm[i * 3u + 2u] = (float)n[2];
		mesh->tan[i * 3u + 0u] = (float)tv[0];
		mesh->tan[i * 3u + 1u] = (float)tv[1];
		mesh->tan[i * 3u + 2u] = (float)tv[2];
		mesh->bin[i * 3u + 0u] = (float)bv[0];
		mesh->bin[i * 3u + 1u] = (float)bv[1];
		mesh->bin[i * 3u + 2u] = (float)bv[2];
	}
}

void rt_mesh_rebuild_tbn(struct rt_refine_mesh *mesh, const float *orig_nrm)
{
	if (mesh)
		rt_mesh_rebuild_tbn_range(mesh, orig_nrm, 0u, mesh->vcount);
}

void rt_mesh_compute_tbn_range(
	struct rt_refine_mesh *mesh,
	uint32_t v0,
	uint32_t v1,
	uint32_t t0,
	uint32_t t1)
{
	if (!mesh || v1 <= v0 || v1 > mesh->vcount || t1 > mesh->tcount)
		return;
	uint32_t nv = v1 - v0;
	double *acc_t = (double *)calloc((size_t)nv * 3u, sizeof(double));
	double *acc_b = (double *)calloc((size_t)nv * 3u, sizeof(double));
	if (!acc_t || !acc_b)
	{
		free(acc_t); free(acc_b);
		return;
	}
	for (uint32_t t = t0; t < t1; t++)
	{
		uint32_t i0 = mesh->tris[t * 3u + 0u];
		uint32_t i1 = mesh->tris[t * 3u + 1u];
		uint32_t i2 = mesh->tris[t * 3u + 2u];
		if (i0 < v0 || i0 >= v1 || i1 < v0 || i1 >= v1 || i2 < v0 || i2 >= v1)
			continue;
		double e1x = (double)mesh->pos[i1 * 3u + 0u] - (double)mesh->pos[i0 * 3u + 0u];
		double e1y = (double)mesh->pos[i1 * 3u + 1u] - (double)mesh->pos[i0 * 3u + 1u];
		double e1z = (double)mesh->pos[i1 * 3u + 2u] - (double)mesh->pos[i0 * 3u + 2u];
		double e2x = (double)mesh->pos[i2 * 3u + 0u] - (double)mesh->pos[i0 * 3u + 0u];
		double e2y = (double)mesh->pos[i2 * 3u + 1u] - (double)mesh->pos[i0 * 3u + 1u];
		double e2z = (double)mesh->pos[i2 * 3u + 2u] - (double)mesh->pos[i0 * 3u + 2u];
		double du1 = (double)mesh->uv[i1 * 2u + 0u] - (double)mesh->uv[i0 * 2u + 0u];
		double dv1 = (double)mesh->uv[i1 * 2u + 1u] - (double)mesh->uv[i0 * 2u + 1u];
		double du2 = (double)mesh->uv[i2 * 2u + 0u] - (double)mesh->uv[i0 * 2u + 0u];
		double dv2 = (double)mesh->uv[i2 * 2u + 1u] - (double)mesh->uv[i0 * 2u + 1u];
		double det = du1 * dv2 - du2 * dv1;
		if (fabs(det) > 1e-12)
		{
			double s = (det >= 0.0) ? 1.0 : -1.0;
			double tx = (dv2 * e1x - dv1 * e2x) * s;
			double ty = (dv2 * e1y - dv1 * e2y) * s;
			double tz = (dv2 * e1z - dv1 * e2z) * s;
			double bx = (-du2 * e1x + du1 * e2x) * s;
			double by = (-du2 * e1y + du1 * e2y) * s;
			double bz = (-du2 * e1z + du1 * e2z) * s;
			uint32_t l0 = i0 - v0, l1 = i1 - v0, l2 = i2 - v0;
			acc_t[l0 * 3u + 0u] += tx; acc_t[l0 * 3u + 1u] += ty; acc_t[l0 * 3u + 2u] += tz;
			acc_t[l1 * 3u + 0u] += tx; acc_t[l1 * 3u + 1u] += ty; acc_t[l1 * 3u + 2u] += tz;
			acc_t[l2 * 3u + 0u] += tx; acc_t[l2 * 3u + 1u] += ty; acc_t[l2 * 3u + 2u] += tz;
			acc_b[l0 * 3u + 0u] += bx; acc_b[l0 * 3u + 1u] += by; acc_b[l0 * 3u + 2u] += bz;
			acc_b[l1 * 3u + 0u] += bx; acc_b[l1 * 3u + 1u] += by; acc_b[l1 * 3u + 2u] += bz;
			acc_b[l2 * 3u + 0u] += bx; acc_b[l2 * 3u + 1u] += by; acc_b[l2 * 3u + 2u] += bz;
		}
	}
	for (uint32_t li = 0; li < nv; li++)
	{
		uint32_t vi = v0 + li;
		double n[3] = { mesh->nrm[vi * 3u + 0u], mesh->nrm[vi * 3u + 1u], mesh->nrm[vi * 3u + 2u] };
		double tv[3] = { acc_t[li * 3u + 0u], acc_t[li * 3u + 1u], acc_t[li * 3u + 2u] };
		double cnt[3], bv[3];

		v3_unit(n);
		double dot_nt = v3_dot(n, tv);
		tv[0] -= n[0] * dot_nt; tv[1] -= n[1] * dot_nt; tv[2] -= n[2] * dot_nt;
		if (v3_len(tv) <= 1e-6)
		{
			double ref[3] = { (fabs(n[0]) < 0.9) ? 1.0 : 0.0, (fabs(n[0]) < 0.9) ? 0.0 : 1.0, 0.0 };
			v3_cross(n, ref, tv);
		}
		v3_unit(tv);
		v3_cross(n, tv, cnt);
		double hand = (v3_dot(cnt, &acc_b[li * 3u]) < 0.0) ? -1.0 : 1.0;
		bv[0] = cnt[0] * hand; bv[1] = cnt[1] * hand; bv[2] = cnt[2] * hand;
		v3_unit(bv);

		mesh->nrm[vi * 3u + 0u] = (float)n[0];
		mesh->nrm[vi * 3u + 1u] = (float)n[1];
		mesh->nrm[vi * 3u + 2u] = (float)n[2];
		mesh->tan[vi * 3u + 0u] = (float)tv[0];
		mesh->tan[vi * 3u + 1u] = (float)tv[1];
		mesh->tan[vi * 3u + 2u] = (float)tv[2];
		mesh->bin[vi * 3u + 0u] = (float)bv[0];
		mesh->bin[vi * 3u + 1u] = (float)bv[1];
		mesh->bin[vi * 3u + 2u] = (float)bv[2];
	}
	free(acc_t);
	free(acc_b);
}

void rt_mesh_set_winding(struct rt_refine_mesh *mesh, int winding_mode)
{
	if (!mesh || (winding_mode != RT_REFINE_WINDING_CW && winding_mode != RT_REFINE_WINDING_CCW))
		return;
	for (uint32_t t = 0; t < mesh->tcount; t++)
	{
		uint32_t i0 = mesh->tris[t * 3u + 0u];
		uint32_t i1 = mesh->tris[t * 3u + 1u];
		uint32_t i2 = mesh->tris[t * 3u + 2u];
		double p0[3] = { mesh->pos[i0 * 3u + 0u], mesh->pos[i0 * 3u + 1u], mesh->pos[i0 * 3u + 2u] };
		double p1[3] = { mesh->pos[i1 * 3u + 0u], mesh->pos[i1 * 3u + 1u], mesh->pos[i1 * 3u + 2u] };
		double p2[3] = { mesh->pos[i2 * 3u + 0u], mesh->pos[i2 * 3u + 1u], mesh->pos[i2 * 3u + 2u] };
		double g[3];
		double navg[3] = {
			(double)mesh->nrm[i0 * 3u + 0u] + (double)mesh->nrm[i1 * 3u + 0u] + (double)mesh->nrm[i2 * 3u + 0u],
			(double)mesh->nrm[i0 * 3u + 1u] + (double)mesh->nrm[i1 * 3u + 1u] + (double)mesh->nrm[i2 * 3u + 1u],
			(double)mesh->nrm[i0 * 3u + 2u] + (double)mesh->nrm[i1 * 3u + 2u] + (double)mesh->nrm[i2 * 3u + 2u]
		};
		v3_tri_area(p0, p1, p2, g);
		double d = v3_dot(g, navg);
		if ((winding_mode == RT_REFINE_WINDING_CW && d > 0.0) ||
			(winding_mode == RT_REFINE_WINDING_CCW && d < 0.0))
		{
			mesh->tris[t * 3u + 1u] = i2;
			mesh->tris[t * 3u + 2u] = i1;
		}
	}
}

/* ---------- generic bind-space attachment appender ---------- */

int rt_mesh_append_part(struct rt_refine_mesh *dst, const struct rt_refine_part_desc *part)
{
	if (!dst || !part || !part->pos || !part->nrm || !part->uv || !part->tris || !part->vcount || !part->tcount)
		return 0;

	uint32_t vbase = dst->vcount;
	uint32_t tbase = dst->tcount;
	if (!rt_refine_mesh_reserve(dst, vbase + part->vcount, tbase + part->tcount))
		return 0;

	for (uint32_t i = 0; i < part->vcount; i++)
	{
		uint32_t vi = vbase + i;
		double n[3] = { part->nrm[i * 3u + 0u], part->nrm[i * 3u + 1u], part->nrm[i * 3u + 2u] };
		v3_unit(n);

		dst->pos[vi * 3u + 0u] = part->pos[i * 3u + 0u];
		dst->pos[vi * 3u + 1u] = part->pos[i * 3u + 1u];
		dst->pos[vi * 3u + 2u] = part->pos[i * 3u + 2u];
		dst->nrm[vi * 3u + 0u] = (float)n[0];
		dst->nrm[vi * 3u + 1u] = (float)n[1];
		dst->nrm[vi * 3u + 2u] = (float)n[2];
		dst->uv[vi * 2u + 0u]  = part->uv[i * 2u + 0u];
		dst->uv[vi * 2u + 1u]  = part->uv[i * 2u + 1u];

		if (part->tan && part->bin)
		{
			dst->tan[vi * 3u + 0u] = part->tan[i * 3u + 0u];
			dst->tan[vi * 3u + 1u] = part->tan[i * 3u + 1u];
			dst->tan[vi * 3u + 2u] = part->tan[i * 3u + 2u];
			dst->bin[vi * 3u + 0u] = part->bin[i * 3u + 0u];
			dst->bin[vi * 3u + 1u] = part->bin[i * 3u + 1u];
			dst->bin[vi * 3u + 2u] = part->bin[i * 3u + 2u];
		}
		else
		{
			dst->tan[vi * 3u + 0u] = 0.0f; dst->tan[vi * 3u + 1u] = 0.0f; dst->tan[vi * 3u + 2u] = 0.0f;
			dst->bin[vi * 3u + 0u] = 0.0f; dst->bin[vi * 3u + 1u] = 0.0f; dst->bin[vi * 3u + 2u] = 0.0f;
		}

		if (part->nodes2 && part->weights2)
		{
			dst->nodes2[vi * 2u + 0u]   = part->nodes2[i * 2u + 0u];
			dst->nodes2[vi * 2u + 1u]   = part->nodes2[i * 2u + 1u];
			dst->weights2[vi * 2u + 0u] = part->weights2[i * 2u + 0u];
			dst->weights2[vi * 2u + 1u] = part->weights2[i * 2u + 1u];
		}
		else
		{
			dst->nodes2[vi * 2u + 0u]   = part->rigid_node;
			dst->nodes2[vi * 2u + 1u]   = part->rigid_node;
			dst->weights2[vi * 2u + 0u] = 1.0f;
			dst->weights2[vi * 2u + 1u] = 0.0f;
		}
	}

	for (uint32_t t = 0; t < part->tcount; t++)
	{
		uint32_t i0 = vbase + part->tris[t * 3u + 0u];
		uint32_t i1 = vbase + part->tris[t * 3u + 1u];
		uint32_t i2 = vbase + part->tris[t * 3u + 2u];
		if (part->winding_mode == RT_REFINE_WINDING_CW || part->winding_mode == RT_REFINE_WINDING_CCW)
		{
			double p0[3] = { dst->pos[i0 * 3u + 0u], dst->pos[i0 * 3u + 1u], dst->pos[i0 * 3u + 2u] };
			double p1[3] = { dst->pos[i1 * 3u + 0u], dst->pos[i1 * 3u + 1u], dst->pos[i1 * 3u + 2u] };
			double p2[3] = { dst->pos[i2 * 3u + 0u], dst->pos[i2 * 3u + 1u], dst->pos[i2 * 3u + 2u] };
			double g[3];
			double navg[3] = {
				(double)dst->nrm[i0 * 3u + 0u] + (double)dst->nrm[i1 * 3u + 0u] + (double)dst->nrm[i2 * 3u + 0u],
				(double)dst->nrm[i0 * 3u + 1u] + (double)dst->nrm[i1 * 3u + 1u] + (double)dst->nrm[i2 * 3u + 1u],
				(double)dst->nrm[i0 * 3u + 2u] + (double)dst->nrm[i1 * 3u + 2u] + (double)dst->nrm[i2 * 3u + 2u]
			};
			v3_tri_area(p0, p1, p2, g);
			double d = v3_dot(g, navg);
			if ((part->winding_mode == RT_REFINE_WINDING_CW && d > 0.0) ||
				(part->winding_mode == RT_REFINE_WINDING_CCW && d < 0.0))
			{
				uint32_t tmp = i1;
				i1 = i2;
				i2 = tmp;
			}
		}
		uint32_t ti = tbase + t;
		dst->tris[ti * 3u + 0u] = i0;
		dst->tris[ti * 3u + 1u] = i1;
		dst->tris[ti * 3u + 2u] = i2;
		dst->mats[ti] = part->material_id;
	}

	dst->vcount = vbase + part->vcount;
	dst->tcount = tbase + part->tcount;

	if (!part->tan || !part->bin)
		rt_mesh_compute_tbn_range(dst, vbase, dst->vcount, tbase, dst->tcount);
	else
		rt_mesh_rebuild_tbn_range(dst, NULL, vbase, dst->vcount);

	return 1;
}

/* ============================================================================
 * PART 2: MASTER CHIEF R15 PROCEDURAL GEOMETRY (FULL 64-BIT / FP32 HOST)
 * ============================================================================ */

#define CHIEF_NUM_CHARTS  26
#define CHIEF_NUM_POSES   10
#define CHIEF_VISOR_TERMS 20
#define CHIEF_PLATE_COUNT 17

/* Expected SHA-256 of retail geo[0] armor raw strip UV triangles (Astra retail.json):
 * 04712754b268b540fe1928ae8c2e9154e5f857c2c68b1e7831960e5578571eaa */
static const uint8_t g_chief_expected_sha256_raw[32] =
{
	0x04u, 0x71u, 0x27u, 0x54u, 0xB2u, 0x68u, 0xB5u, 0x40u,
	0xFEu, 0x19u, 0x28u, 0xAEu, 0x8Cu, 0x2Eu, 0x91u, 0x54u,
	0xE5u, 0xF8u, 0x57u, 0xC2u, 0xC6u, 0x8Bu, 0x1Eu, 0x78u,
	0x31u, 0x96u, 0x0Eu, 0x55u, 0x78u, 0x57u, 0x1Eu, 0xAAu
};

/* Winding-invariant canonical SHA-256 of retail geo[0] armor UV triangles
 * (identical for raw Xbox strip AND world_rt_face_out uploads across all 10 campaign maps):
 * 6d52e23446f1f66bc7d26e7e36a8ff27b424f8f5a4c81750a444bb5ceaaa8838 */
static const uint8_t g_chief_expected_sha256_canon[32] =
{
	0x6Du, 0x52u, 0xE2u, 0x34u, 0x46u, 0xF1u, 0xF6u, 0x6Bu,
	0xC7u, 0xD2u, 0x6Eu, 0x7Eu, 0x36u, 0xA8u, 0xFFu, 0x27u,
	0xB4u, 0x24u, 0xF8u, 0xF5u, 0xA4u, 0xC8u, 0x17u, 0x50u,
	0xA4u, 0x44u, 0xBBu, 0x5Cu, 0xEAu, 0xAAu, 0x88u, 0x38u
};

/* Exact retail Master Chief 19-node bip01 bind-space pivots (WU) */
static const float g_chief_expected_pivots[RT_CHIEF_NODE_COUNT][3] =
{
	{ -0.008210f,  0.000000f,  0.394385f }, /* 0  bip01 pelvis */
	{ -0.008210f,  0.042186f,  0.394385f }, /* 1  bip01 l thigh */
	{ -0.008210f, -0.042187f,  0.394385f }, /* 2  bip01 r thigh */
	{ -0.008269f,  0.000000f,  0.431751f }, /* 3  bip01 spine */
	{ -0.013984f,  0.053125f,  0.222704f }, /* 4  bip01 l calf */
	{ -0.013421f, -0.052305f,  0.222636f }, /* 5  bip01 r calf */
	{ -0.008278f,  0.000000f,  0.505751f }, /* 6  bip01 spine1 */
	{ -0.008210f,  0.059803f,  0.569244f }, /* 7  bip01 l clavicle */
	{ -0.039018f,  0.062994f,  0.068778f }, /* 8  bip01 l foot */
	{ -0.008224f,  0.000000f,  0.591878f }, /* 9  bip01 neck */
	{ -0.008210f, -0.059803f,  0.569244f }, /* 10 bip01 r clavicle */
	{ -0.039115f, -0.061430f,  0.068773f }, /* 11 bip01 r foot */
	{ -0.007176f,  0.000000f,  0.609093f }, /* 12 bip01 head */
	{ -0.008210f,  0.090229f,  0.569244f }, /* 13 bip01 l upperarm */
	{ -0.008210f, -0.090228f,  0.569244f }, /* 14 bip01 r upperarm */
	{ -0.007272f,  0.111376f,  0.462729f }, /* 15 bip01 l forearm */
	{ -0.007271f, -0.111376f,  0.462730f }, /* 16 bip01 r forearm */
	{  0.009459f,  0.133155f,  0.352294f }, /* 17 bip01 l hand */
	{  0.009459f, -0.133155f,  0.352294f }  /* 18 bip01 r hand */
};

/* retail.json armor_face_ranges (174 contiguous runs, sum = 1880 faces): {count, chart} */
static const uint8_t g_chief_armor_rle[174][2] =
{
	{ 2,23}, { 5, 5}, { 4,15}, { 3,23}, { 3, 5}, { 3, 4}, { 2, 5}, {10, 0},
	{10, 4}, { 3, 6}, { 3, 3}, {10, 5}, { 6, 0}, { 3, 6}, { 4, 0}, { 3, 3},
	{ 6, 6}, { 2,15}, { 3,14}, { 6,15}, { 3,14}, { 4,15}, { 4,11}, { 2, 7},
	{ 7,11}, { 4,10}, { 4,11}, { 2, 7}, { 2,11}, {17, 1}, { 4,10}, {57, 1},
	{51,15}, {10, 1}, {10,15}, {10, 3}, {10, 0}, { 4, 3}, {15,15}, {10, 0},
	{13,15}, { 9, 5}, {17,11}, { 4, 3}, { 3,11}, { 7, 1}, { 7,15}, {10, 5},
	{ 9,23}, { 9,12}, { 9, 5}, { 7, 1}, {17, 5}, { 6, 9}, { 6,15}, {16, 9},
	{26,11}, { 5, 6}, { 5,12}, {12,15}, {13, 1}, { 5, 6}, { 5,12}, {12,15},
	{14, 1}, {19, 0}, {37, 1}, {28,11}, {20,15}, {10, 4}, {13,23}, {21,11},
	{19, 2}, { 8,11}, {19, 2}, { 8,11}, { 8,23}, {16,15}, { 4, 4}, { 7, 5},
	{14, 2}, { 7, 4}, {11,16}, {11,11}, {15, 5}, {33, 4}, {15, 5}, {11,16},
	{41, 1}, {19,11}, {41, 1}, {43,15}, { 6, 1}, {21,15}, {18, 1}, {16,15},
	{ 9, 6}, {31, 1}, {43,15}, { 2, 1}, { 9, 6}, {10,13}, {28, 1}, { 8,11},
	{ 2, 1}, { 8,11}, { 6, 1}, {16,23}, {16, 0}, {11,24}, {11,25}, { 7,15},
	{10,13}, {23,15}, {16, 2}, {38,13}, {32, 4}, {16, 2}, {10,11}, {35,13},
	{15,15}, {23, 4}, { 8,11}, { 5, 4}, {12, 1}, {32,20}, {10, 1}, {28,11},
	{12, 1}, { 7,13}, {15, 4}, {18,15}, {20, 1}, { 4,13}, {10, 3}, { 9,12},
	{ 2,14}, { 2, 0}, { 1, 6}, { 2, 0}, { 1, 6}, { 1,22}, { 1,12}, { 6,15},
	{ 1,22}, {14,12}, { 8,23}, { 1,22}, { 1,12}, { 6,15}, { 1,22}, {14,12},
	{ 8,23}, { 1, 8}, { 1,11}, { 1,21}, { 1,17}, { 3,19}, { 1, 8}, { 1,11},
	{ 4, 1}, { 4,18}, { 5, 1}, { 1,18}, { 2, 1}, { 2,15}, { 4, 1}, { 4,18},
	{ 4, 1}, {11, 0}, { 4, 1}, { 1,18}, { 2, 1}, { 2,15}
};

/* plates.json (17 polygons, 422 vertices in 512px UV space) */
static const int16_t g_chief_plate_offsets[CHIEF_PLATE_COUNT + 1] =
{
	0, 27, 40, 86, 104, 150, 164, 195, 220, 315, 325, 343, 357, 365, 370, 381, 407, 422
};

static const int16_t g_chief_plate_verts[422][2] =
{
	{ 50,  2}, { 74,  3}, { 87, 20}, { 99, 21}, {100, 24}, {103, 24}, {132, 46}, {133, 50},
	{138, 55}, {139, 65}, {138, 77}, {133, 82}, {132,107}, {127,115}, {106,115}, {103,113},
	{101,116}, { 77,121}, { 46,121}, { 21,109}, { 18,104}, { 18, 99}, {  0, 97}, {  0, 47},
	{ 13, 32}, { 20, 28}, { 46,  3}, {202, 15}, {233, 20}, {284, 20}, {284, 25}, {254, 25},
	{223, 37}, {199, 36}, {173, 28}, {171, 50}, {152, 52}, {146, 50}, {142, 29}, {142, 16},
	{184, 48}, {204, 48}, {220, 56}, {220, 82}, {218, 90}, {224, 91}, {233, 91}, {260, 76},
	{233, 74}, {234, 49}, {347, 48}, {348, 76}, {345, 83}, {365, 82}, {369, 85}, {369, 95},
	{318, 96}, {304,104}, {297,105}, {300,109}, {297,123}, {303,127}, {315,129}, {319,134},
	{320,140}, {342,150}, {367,150}, {368,159}, {362,179}, {345,180}, {327,178}, {282,162},
	{277,151}, {277,138}, {281,127}, {283,108}, {271,108}, {267,112}, {263,122}, {251,116},
	{211,116}, {208, 94}, {193, 97}, {185, 92}, {170, 76}, {170, 71}, {482, 89}, {508,104},
	{508,113}, {503,142}, {474,170}, {475,229}, {415,229}, {415,169}, {387,139}, {385,104},
	{407, 90}, {411, 90}, {422,108}, {438,114}, {453,114}, {462,112}, {468,108}, {473,109},
	{168,138}, {174,139}, {182,146}, {184,152}, {184,171}, {189,172}, {178,209}, {155,209},
	{152,207}, {152,204}, {145,204}, {143,202}, {143,188}, {146,177}, {156,161}, {165,154},
	{150,157}, {131,175}, {120,174}, {119,166}, {105,166}, {102,174}, { 93,174}, { 84,164},
	{ 74,157}, { 67,154}, { 58,154}, { 67,160}, { 74,168}, { 80,183}, { 82,202}, { 73,204},
	{ 70,209}, { 30,208}, { 28,205}, { 21,173}, { 32,172}, { 33,165}, { 31,156}, { 32,153},
	{ 35,152}, { 36,145}, { 41,140}, { 72,140}, {101,151}, {131,151}, {305,234}, {319,235},
	{332,245}, {332,256}, {326,269}, {322,270}, {318,263}, {312,261}, {307,262}, {302,270},
	{298,270}, {295,267}, {291,258}, {290,246}, { 13,243}, { 21,244}, { 31,251}, { 73,251},
	{ 78,246}, { 85,243}, {152,243}, {197,249}, {232,249}, {234,251}, {234,258}, {229,292},
	{229,330}, {235,358}, {210,359}, {207,357}, {213,327}, {213,289}, {211,274}, {208,270},
	{182,258}, {173,256}, { 95,252}, { 76,269}, { 70,290}, { 63,302}, { 39,302}, { 32,290},
	{ 28,271}, { 10,252}, { 10,245}, {136,268}, {167,268}, {179,278}, {181,313}, {189,322},
	{197,323}, {197,355}, {187,359}, {187,367}, {191,372}, {202,372}, {202,378}, {165,378},
	{146,387}, {129,387}, {129,381}, {140,373}, {140,356}, {132,345}, {129,344}, {125,335},
	{128,325}, {125,318}, {125,276}, {128,269}, {401,275}, {406,276}, {406,323}, {399,330},
	{398,354}, {354,355}, {346,349}, {341,349}, {319,350}, {314,354}, {306,355}, {300,363},
	{303,374}, {288,397}, {294,427}, {300,427}, {305,431}, {315,434}, {327,456}, {380,458},
	{387,447}, {389,430}, {399,422}, {399,403}, {395,398}, {387,394}, {381,373}, {380,365},
	{384,361}, {403,362}, {405,372}, {426,389}, {429,404}, {440,406}, {450,406}, {452,404},
	{455,389}, {476,371}, {477,362}, {497,361}, {501,365}, {501,369}, {494,393}, {492,396},
	{482,401}, {482,421}, {483,424}, {492,431}, {494,448}, {496,452}, {501,455}, {502,460},
	{498,461}, {494,457}, {475,432}, {456,425}, {425,425}, {410,430}, {401,436}, {400,440},
	{395,444}, {387,457}, {381,462}, {329,463}, {285,450}, {274,409}, {274,385}, {291,366},
	{280,356}, {274,366}, {260,360}, {251,360}, {245,365}, {222,415}, {230,478}, {233,480},
	{260,479}, {267,496}, {265,512}, {261,512}, {230,494}, {216,477}, {212,408}, {243,342},
	{248,340}, {285,338}, {283,346}, {284,351}, {297,334}, {298,330}, {303,328}, {316,328},
	{379,351}, {379,288}, {381,285}, {476,275}, {480,275}, {498,284}, {501,288}, {501,352},
	{497,355}, {484,355}, {482,352}, {482,330}, {476,326}, {109,279}, {112,279}, {115,283},
	{115,331}, {103,344}, {101,360}, { 94,362}, { 65,362}, { 56,357}, { 32,357}, { 30,354},
	{ 30,325}, { 36,322}, { 54,323}, { 65,308}, { 68,308}, { 75,302}, { 91,294}, {302,295},
	{318,295}, {332,313}, {339,313}, {340,316}, {330,321}, {305,321}, {299,329}, {268,337},
	{270,330}, {277,324}, {281,317}, {283,317}, {299,296}, {  1,372}, { 22,374}, { 35,382},
	{ 42,383}, { 44,387}, { 35,388}, { 16,378}, {  2,378}, {  0,391}, {  9,398}, {  8,412},
	{  2,416}, {  0,416}, {175,393}, {194,393}, {200,396}, {199,420}, {195,428}, {171,429},
	{168,426}, {167,413}, {163,410}, {163,399}, {165,396}, { 30,426}, { 45,426}, { 64,438},
	{109,437}, {130,427}, {146,427}, {169,433}, {199,433}, {200,442}, {196,482}, {193,484},
	{178,484}, {174,482}, {158,462}, {155,465}, {152,464}, {150,453}, {141,445}, { 26,445},
	{ 21,452}, { 21,464}, { 15,462}, { 13,466}, { 10,467}, {  0,438}, {  7,432}, {444,437},
	{457,438}, {472,451}, {471,466}, {452,464}, {448,451}, {434,451}, {431,453}, {431,460},
	{427,464}, {410,466}, {410,451}, {419,444}, {420,441}, {427,438}
};

struct chief_tier_config
{
	double waist;
	double collar;
	double joint;
	double crown;
	double intakes;
};

static const struct chief_tier_config g_chief_tier_configs[RT_CHIEF_TIER_COUNT] =
{
	{  5.0,  5.0,  8.0, 3.8,  5.0 }, /* Tier 0: Near */
	{  8.0,  8.0, 12.0, 7.0, 10.0 }, /* Tier 1: Mid */
	{ 13.0, 13.0, 19.0, 0.0,  0.0 }, /* Tier 2: Crowd */
	{ 16.0, 18.0,  0.0, 0.0,  0.0 }  /* Tier 3: Far */
};

/* ---------- public runtime switches & Frozen Cross-Track UV gutter ---------- */

int rt_mesh_refine_enabled(void)
{
	const char *env = getenv("HALO_HOST_MESH_REFINE");
	return (env && strcmp(env, "0") == 0) ? 0 : 1;
}

int rt_mesh_refine_chief_enabled(void)
{
	const char *env = getenv("HALO_ACTOR_CHIEF_GEO");
	return (env && strcmp(env, "0") == 0) ? 0 : 1;
}

int rt_mesh_refine_chief_far_lod_enabled(void)
{
	const char *env = getenv("HALO_ACTOR_CHIEF_FAR_LOD");
	return (env && strcmp(env, "1") == 0) ? 1 : 0;
}

int rt_chief_material_uv(int material_id, float *out_u, float *out_v)
{
	float u_px = 0.0f, v_px = 0.0f;
	switch (material_id)
	{
	/* Row 0 (V = 16) */
	case 80: u_px = 408.0f; v_px = 16.0f; break;
	case 81: u_px = 424.0f; v_px = 16.0f; break;
	case 56: u_px = 440.0f; v_px = 16.0f; break;
	case 69: u_px = 456.0f; v_px = 16.0f; break;
	case 60: u_px = 472.0f; v_px = 16.0f; break;
	case 66: u_px = 488.0f; v_px = 16.0f; break;
	/* Row 1 (V = 32) */
	case 67: u_px = 408.0f; v_px = 32.0f; break;
	case 70: u_px = 424.0f; v_px = 32.0f; break;
	case 71: u_px = 440.0f; v_px = 32.0f; break;
	case 72: u_px = 456.0f; v_px = 32.0f; break;
	case 73: u_px = 472.0f; v_px = 32.0f; break;
	case 74: u_px = 488.0f; v_px = 32.0f; break;
	/* Row 2 (V = 48) */
	case 76: u_px = 408.0f; v_px = 48.0f; break;
	case 77: u_px = 424.0f; v_px = 48.0f; break;
	case 78: u_px = 440.0f; v_px = 48.0f; break;
	case  2: u_px = 456.0f; v_px = 48.0f; break;
	case  6: u_px = 472.0f; v_px = 48.0f; break;
	case  7: u_px = 488.0f; v_px = 48.0f; break;
	/* Row 3 (V = 64) */
	case 17: u_px = 408.0f; v_px = 64.0f; break;
	case 19: u_px = 424.0f; v_px = 64.0f; break;
	default:
		return 0;
	}
	if (out_u) *out_u = u_px / 512.0f;
	if (out_v) *out_v = v_px / 512.0f;
	return 1;
}

/* ---------- 10-pose rig for Chief ---------- */

typedef double chief_mat4[4][4];

static void mat4_eye(chief_mat4 m)
{
	for (int r = 0; r < 4; r++)
		for (int c = 0; c < 4; c++)
			m[r][c] = (r == c) ? 1.0 : 0.0;
}

static void mat4_mul(const chief_mat4 a, const chief_mat4 b, chief_mat4 out)
{
	chief_mat4 tmp;
	for (int r = 0; r < 4; r++)
		for (int c = 0; c < 4; c++)
		{
			double s = 0.0;
			for (int k = 0; k < 4; k++)
				s += a[r][k] * b[k][c];
			tmp[r][c] = s;
		}
	memcpy(out, tmp, sizeof(tmp));
}

static void mat3_euler_xyz(double rx_deg, double ry_deg, double rz_deg, double r[3][3])
{
	double rx = rx_deg * (RT_REFINE_PI / 180.0);
	double ry = ry_deg * (RT_REFINE_PI / 180.0);
	double rz = rz_deg * (RT_REFINE_PI / 180.0);
	double cx = cos(rx), sx = sin(rx);
	double cy = cos(ry), sy = sin(ry);
	double cz = cos(rz), sz = sin(rz);

	r[0][0] = cz * cy;
	r[0][1] = cz * sy * sx - sz * cx;
	r[0][2] = cz * sy * cx + sz * sx;
	r[1][0] = sz * cy;
	r[1][1] = sz * sy * sx + cz * cx;
	r[1][2] = sz * sy * cx - cz * sx;
	r[2][0] = -sy;
	r[2][1] = cy * sx;
	r[2][2] = cy * cx;
}

static void mat4_about_pivot(const double r[3][3], const double p[3], chief_mat4 out)
{
	mat4_eye(out);
	for (int i = 0; i < 3; i++)
	{
		double rp = r[i][0] * p[0] + r[i][1] * p[1] + r[i][2] * p[2];
		for (int j = 0; j < 3; j++)
			out[i][j] = r[i][j];
		out[i][3] = p[i] - rp;
	}
}

static void chief_apply_synthetic_step(
	chief_mat4 pose_mats[RT_CHIEF_NODE_COUNT],
	const double pivots[RT_CHIEF_NODE_COUNT][3],
	int pivot_node,
	const int *group,
	int group_count,
	double rx, double ry, double rz)
{
	double rot[3][3];
	chief_mat4 q;
	mat3_euler_xyz(rx, ry, rz, rot);
	mat4_about_pivot(rot, pivots[pivot_node], q);
	for (int i = 0; i < group_count; i++)
		mat4_mul(q, pose_mats[group[i]], pose_mats[group[i]]);
}

static void chief_build_fit_skin_pose(chief_mat4 skin[RT_CHIEF_NODE_COUNT])
{
	for (int b = 0; b < RT_CHIEF_NODE_COUNT; b++)
		mat4_eye(skin[b]);
	for (int si = 0; si < 2; si++)
	{
		double sign = (si == 0) ? 1.0 : -1.0;
		int leg = (si == 0) ? 1 : 2;
		int calf = leg + 3;
		int foot = (si == 0) ? 8 : 11;
		int arm = (si == 0) ? 13 : 14;
		double r[3][3], rc[3][3], rf[3][3], r_calf_t[3][3], r_comb[3][3];
		double p[3];
		chief_mat4 q;

		mat3_euler_xyz(4.7 * sign, -4.2 * sign, 0.0, r);
		p[0] = -0.007; p[1] = 0.042 * sign; p[2] = 0.39;
		mat4_about_pivot(r, p, skin[leg]);

		mat3_euler_xyz(0.0, 2.4, 0.0, rc);
		p[0] = 0.0; p[1] = sign * 0.055; p[2] = 0.219;
		mat4_about_pivot(rc, p, q);
		mat4_mul(skin[leg], q, skin[calf]);

		for (int i = 0; i < 3; i++)
			for (int j = 0; j < 3; j++)
				r_calf_t[i][j] = skin[calf][j][i];
		mat3_euler_xyz(0.0, 0.0, sign * 9.0, rf);
		for (int i = 0; i < 3; i++)
			for (int j = 0; j < 3; j++)
			{
				double s = 0.0;
				for (int k = 0; k < 3; k++)
					s += r_calf_t[i][k] * rf[k][j];
				r_comb[i][j] = s;
			}
		p[0] = -0.022; p[1] = sign * 0.061; p[2] = 0.064;
		mat4_about_pivot(r_comb, p, q);
		mat4_mul(skin[calf], q, skin[foot]);
		skin[foot][2][3] = 0.0;

		mat3_euler_xyz(sign * 4.0, 6.0 - 5.0 * sign, 1.0, r);
		p[0] = -0.012; p[1] = 0.105 * sign; p[2] = 0.566;
		mat4_about_pivot(r, p, skin[arm]);

		mat3_euler_xyz(0.0, -11.0 + 4.0 * sign, 0.0, rc);
		p[0] = -0.016; p[1] = 0.129 * sign; p[2] = 0.45;
		mat4_about_pivot(rc, p, q);
		mat4_mul(skin[arm], q, skin[arm + 2]);
		memcpy(skin[arm + 4], skin[arm + 2], sizeof(chief_mat4));
	}
	mat4_eye(skin[12]);
}

static void chief_build_10_poses(
	const double pivots[RT_CHIEF_NODE_COUNT][3],
	chief_mat4 poses[CHIEF_NUM_POSES][RT_CHIEF_NODE_COUNT])
{
	static const int g_head[1]  = { 12 };
	static const int g_spine[9] = { 3, 6, 12, 13, 14, 15, 16, 17, 18 };
	static const int g_larm[3]  = { 13, 15, 17 };
	static const int g_lfore[2] = { 15, 17 };
	static const int g_rfore[2] = { 16, 18 };
	static const int g_lleg[3]  = { 1, 4, 8 };
	static const int g_rleg[3]  = { 2, 5, 11 };
	static const int g_lcalf[2] = { 4, 8 };
	static const int g_rcalf[2] = { 5, 11 };

	for (int p = 0; p < CHIEF_NUM_POSES; p++)
		for (int b = 0; b < RT_CHIEF_NODE_COUNT; b++)
			mat4_eye(poses[p][b]);

	int p = 1;
	for (int si = 0; si < 2; si++)
	{
		double side = (si == 0) ? -1.0 : 1.0;
		chief_apply_synthetic_step(poses[p], pivots, 12, g_head, 1, 0.0, 18.0 * side, 40.0 * side);
		p++;
		chief_apply_synthetic_step(poses[p], pivots, 3, g_spine, 9, 0.0, 15.0, 25.0 * side);
		p++;
		chief_apply_synthetic_step(poses[p], pivots, 13, g_larm, 3, 0.0, -30.0, side * 15.0);
		chief_apply_synthetic_step(poses[p], pivots, 15, g_lfore, 2, 0.0, -48.0, 0.0);
		chief_apply_synthetic_step(poses[p], pivots, 16, g_rfore, 2, 0.0, -55.0, 0.0);
		p++;
		chief_apply_synthetic_step(poses[p], pivots, 1, g_lleg, 3, 0.0, side * 36.0, 0.0);
		chief_apply_synthetic_step(poses[p], pivots, 2, g_rleg, 3, 0.0, -side * 36.0, 0.0);
		chief_apply_synthetic_step(poses[p], pivots, 4, g_lcalf, 2, 0.0, 48.0, 0.0);
		chief_apply_synthetic_step(poses[p], pivots, 5, g_rcalf, 2, 0.0, 48.0, 0.0);
		p++;
	}
	chief_build_fit_skin_pose(poses[9]);
}

/* ---------- plates.json analytic SDF ---------- */

struct chief_plate_loop
{
	double *xy;
	int32_t count;
	double min_x, min_y, max_x, max_y;
};

struct chief_plates_sdf
{
	struct chief_plate_loop loops[CHIEF_PLATE_COUNT];
	int initialized;
};

static void chief_plates_free(struct chief_plates_sdf *sdf)
{
	if (!sdf)
		return;
	for (int i = 0; i < CHIEF_PLATE_COUNT; i++)
	{
		free(sdf->loops[i].xy);
		sdf->loops[i].xy = NULL;
		sdf->loops[i].count = 0;
	}
	sdf->initialized = 0;
}

static int chief_plates_init(struct chief_plates_sdf *sdf)
{
	memset(sdf, 0, sizeof(*sdf));
	for (int pi = 0; pi < CHIEF_PLATE_COUNT; pi++)
	{
		int32_t start = g_chief_plate_offsets[pi];
		int32_t n = g_chief_plate_offsets[pi + 1] - start;
		int32_t out_n = n * 8;
		double *xy = (double *)malloc((size_t)out_n * 2u * sizeof(double));
		if (!xy)
		{
			chief_plates_free(sdf);
			return 0;
		}
		double min_x = 1e9, min_y = 1e9, max_x = -1e9, max_y = -1e9;
		int32_t wi = 0;
		for (int32_t i = 0; i < n; i++)
		{
			int32_t ia = start + ((i + n - 1) % n);
			int32_t ib = start + i;
			int32_t ic = start + ((i + 1) % n);
			double bx = (double)g_chief_plate_verts[ib][0];
			double by = (double)g_chief_plate_verts[ib][1];
			double dax = (double)g_chief_plate_verts[ia][0] - bx;
			double day = (double)g_chief_plate_verts[ia][1] - by;
			double dcx = (double)g_chief_plate_verts[ic][0] - bx;
			double dcy = (double)g_chief_plate_verts[ic][1] - by;
			double la = rtm_hypot(dax, day);
			double lc = rtm_hypot(dcx, dcy);
			double sa = (la > 1e-9) ? rtm_min(0.37, 2.8 / la) : 0.0;
			double sc = (lc > 1e-9) ? rtm_min(0.37, 2.8 / lc) : 0.0;
			double cax = dax * sa, cay = day * sa;
			double ccx = dcx * sc, ccy = dcy * sc;
			for (int ti = 0; ti < 8; ti++)
			{
				double t = (double)ti / 7.0;
				double om = 1.0 - t;
				double px = bx + om * om * cax + t * t * ccx;
				double py = by + om * om * cay + t * t * ccy;
				xy[wi * 2 + 0] = px;
				xy[wi * 2 + 1] = py;
				if (px < min_x) min_x = px;
				if (py < min_y) min_y = py;
				if (px > max_x) max_x = px;
				if (py > max_y) max_y = py;
				wi++;
			}
		}
		sdf->loops[pi].xy = xy;
		sdf->loops[pi].count = out_n;
		sdf->loops[pi].min_x = min_x;
		sdf->loops[pi].min_y = min_y;
		sdf->loops[pi].max_x = max_x;
		sdf->loops[pi].max_y = max_y;
	}
	sdf->initialized = 1;
	return 1;
}

static double chief_clearance(const struct chief_plates_sdf *sdf, double u_norm, double v_norm)
{
	double u = rtm_clamp(u_norm * 512.0, 0.0, 512.0);
	double v = rtm_clamp(v_norm * 512.0, 0.0, 512.0);
	int inside_any = 0;
	double min_d2 = 1e18;

	for (int pi = 0; pi < CHIEF_PLATE_COUNT; pi++)
	{
		const struct chief_plate_loop *lp = &sdf->loops[pi];
		double dx_box = 0.0, dy_box = 0.0;
		if (u < lp->min_x) dx_box = lp->min_x - u;
		else if (u > lp->max_x) dx_box = u - lp->max_x;
		if (v < lp->min_y) dy_box = lp->min_y - v;
		else if (v > lp->max_y) dy_box = v - lp->max_y;
		if ((dx_box > 0.0 || dy_box > 0.0) && (dx_box * dx_box + dy_box * dy_box >= min_d2))
			continue;

		int inside = 0;
		int32_t n = lp->count;
		const double *xy = lp->xy;
		for (int32_t i = 0; i < n; i++)
		{
			int32_t j = (i + 1 < n) ? (i + 1) : 0;
			double x0 = xy[i * 2 + 0], y0 = xy[i * 2 + 1];
			double x1 = xy[j * 2 + 0], y1 = xy[j * 2 + 1];
			if (dx_box == 0.0 && dy_box == 0.0)
			{
				if (((y0 > v) != (y1 > v)) && (u < (x1 - x0) * (v - y0) / (y1 - y0) + x0))
					inside = !inside;
			}
			int on_border = ((x0 <= 0.01 && x1 <= 0.01) || (x0 >= 511.99 && x1 >= 511.99) ||
			                 (y0 <= 0.01 && y1 <= 0.01) || (y0 >= 511.99 && y1 >= 511.99));
			if (!on_border)
			{
				double ex = x1 - x0, ey = y1 - y0;
				double wx = u - x0, wy = v - y0;
				double ee = ex * ex + ey * ey;
				double t = (ee > 1e-20) ? rtm_clamp((wx * ex + wy * ey) / ee, 0.0, 1.0) : 0.0;
				double rx = wx - ex * t, ry = wy - ey * t;
				double d2 = rx * rx + ry * ry;
				if (d2 < min_d2)
					min_d2 = d2;
			}
		}
		if (inside)
			inside_any = 1;
	}
	double dist = sqrt(min_d2);
	double sd = inside_any ? -dist : dist;
	return rtm_clamp(sd, -12.7, 12.8);
}

/* ---------- analytic deformation formulas ---------- */

static double chief_join_smooth(double a, double b, double r)
{
	double m = rtm_min(a, b);
	double h = rtm_max(r - fabs(a - b), 0.0);
	return m - (h * h) / (4.0 * r);
}

static double chief_crown_margin(double x, double y)
{
	double ay = fabs(y);
	double d0 = (x + 8.2 + 0.39 * (ay - 18.1)) / rtm_hypot(1.0, 0.39);
	double d1 = chief_join_smooth(d0, ay - 17.7, 3.4);
	double d2 = chief_join_smooth(d1, (ay - 17.7 - 0.39 * (x - 7.0)) / rtm_hypot(1.0, 0.39), 2.25);
	return chief_join_smooth(d2, (ay - 19.6 - 1.07 * (x - 12.0)) / rtm_hypot(1.0, 1.07), 2.9);
}

static double chief_crown_drop(double x, double y, double z)
{
	double d = chief_crown_margin(x, y);
	double mouth = rtm_smooth((32.2 + 0.068 * x - fabs(y)) / 5.3) * rtm_smooth((z - 687.0) / 7.0);
	double bump_t = (d + 0.65) / 1.14;
	return mouth * (2.36 * rtm_smooth((d + 0.55) / 3.65) - 0.22 * exp(-(bump_t * bump_t)));
}

static double chief_waist_roll(double d, double w)
{
	double v = d / w;
	return rtm_pow_pos(1.0 - v * v, 1.51) * (1.0 + 0.18 * v);
}

static void chief_waist_displace(const double p[3], double out[3])
{
	double x = p[0], y = p[1], z = p[2];
	double r = rtm_max(1.0, rtm_hypot(x, y));
	double c = x / r, sy = y / r, side = sy * sy;
	double flank = rtm_smooth((0.86 - c) / 0.84);
	double h = z - 453.3;
	double lobes = 2.51 * chief_waist_roll(h + 10.9, 6.93)
	             + 2.77 * chief_waist_roll(h, 7.16)
	             + 2.2  * chief_waist_roll(h - 10.9, 7.88);
	double lower = 422.0 + 16.2 * side;
	double upper = 476.8 - 3.0 * side;
	double gate = rtm_smooth((x + 16.0) / 30.0)
	            * rtm_smooth((z - lower) / 8.3)
	            * rtm_smooth((upper - z) / 12.5);
	double target = 51.6 + 0.052 * (z - 451.0) + 0.52 * side + 6.0 * side * side;
	double scale = gate * (target - r + lobes * (1.0 - 0.30 * flank));
	out[0] = (x / r) * scale;
	out[1] = (y / r) * scale;
	out[2] = 0.0;
}

static double chief_rim_lobe(double s) { return rtm_pow_pos(1.0 - s * s, 1.36) * (1.0 + 0.21 * s); }

static double chief_collar_lip(double s, double center, double w)
{
	double d = (s - center) / w;
	return rtm_pow_pos(1.0 - d * d, 1.36) * (1.0 + 0.27 * d);
}

static double chief_collar_ridges(double s)
{
	return 2.83 * chief_collar_lip(s, 11.0, 8.0)
	     + 3.62 * chief_collar_lip(s, -4.9, 8.95)
	     + 3.9  * chief_collar_lip(s, -22.4, 10.2);
}

static void chief_joint_form(int tag_plus_30, double x, double y, double z, double *out_h, double *out_mask)
{
	double a = fabs(y);
	if (tag_plus_30 == 31)
	{
		double da = a - 124.0;
		double elbow = z - 457.0 - 0.19 * da - 0.055 * x - 0.003 * da * da;
		double wrist = z - 362.0 - 0.16 * (a - 144.0) - 0.08 * x;
		double e = 2.32 * chief_rim_lobe((elbow + 11.5) / 6.6)
		         + 2.9  * chief_rim_lobe(elbow / 6.7)
		         + 2.25 * chief_rim_lobe((elbow - 11.6) / 7.1);
		double w = 1.32 * chief_rim_lobe((wrist + 4.1) / 5.1)
		         + 1.71 * chief_rim_lobe((wrist - 4.2) / 4.9);
		*out_h = e + w;
		*out_mask = rtm_max(rtm_window(z, 427.0, 486.0, 10.0), rtm_window(z, 348.0, 381.0, 7.0));
	}
	else if (tag_plus_30 == 34)
	{
		double da = a - 37.0;
		double s = z - 385.0 - 0.79 * da + 0.004 * da * da + 0.04 * x;
		*out_h = 2.28 * chief_rim_lobe((s + 6.8) / 7.9) + 2.64 * chief_rim_lobe((s - 6.8) / 8.0);
		*out_mask = rtm_window(a, 10.0, 77.0, 12.0) * rtm_window(z, 348.0, 431.0, 12.0);
	}
	else if (tag_plus_30 == 45)
	{
		double dz = z - 542.0;
		double s = a - 72.0 - 0.0029 * dz * dz + 0.082 * x;
		*out_h = 1.9 * chief_rim_lobe((s + 4.5) / 5.5) + 2.15 * chief_rim_lobe((s - 5.3) / 6.0);
		*out_mask = rtm_window(a, 54.0, 96.0, 10.0) * rtm_window(z, 491.0, 598.0, 21.0);
	}
	else if (tag_plus_30 == 33)
	{
		double da = a - 68.0;
		double s = z - 224.0 + 0.21 * x - 0.0031 * da * da;
		*out_h = 2.45 * chief_rim_lobe((s + 14.0) / 8.0)
		       + 3.05 * chief_rim_lobe(s / 8.2)
		       + 2.54 * chief_rim_lobe((s - 14.0) / 8.5);
		*out_mask = rtm_window(z, 193.0, 258.0, 11.0);
	}
	else if (tag_plus_30 == 30)
	{
		double da = a - 87.0;
		double s = z - 79.0 + 0.11 * x - 0.0029 * da * da;
		*out_h = 2.1 * chief_rim_lobe((s + 6.7) / 8.0) + 2.53 * chief_rim_lobe((s - 6.6) / 7.6);
		*out_mask = rtm_window(z, 57.0, 105.0, 10.0);
	}
	else
	{
		*out_h = 0.0;
		*out_mask = 0.0;
	}
}

/* ---------- Chief edge-selection predicate for rt_mesh_selective_refine ---------- */

struct chief_edge_pred_ctx
{
	const struct chief_tier_config *cfg;
	const struct chief_plates_sdf  *plates;
};

static int chief_select_edge_cb(
	const struct rt_refine_vert_d *va,
	const struct rt_refine_vert_d *vb,
	void *user)
{
	const struct chief_edge_pred_ctx *ec = (const struct chief_edge_pred_ctx *)user;
	const struct chief_tier_config *cfg = ec->cfg;
	double mx = 0.5 * (va->p[0] + vb->p[0]);
	double my = 0.5 * (va->p[1] + vb->p[1]);
	double mz = 0.5 * (va->p[2] + vb->p[2]);
	double mu = 0.5 * (va->uv[0] + vb->uv[0]);
	double mv = 0.5 * (va->uv[1] + vb->uv[1]);
	double u512 = mu * 512.0;
	double v512 = mv * 512.0;
	double dx = vb->p[0] - va->p[0];
	double dy = vb->p[1] - va->p[1];
	double dz = vb->p[2] - va->p[2];
	double span = sqrt(dx * dx + dy * dy + dz * dz);
	double ay = fabs(my);

	if (cfg->waist > 0.0 && span > cfg->waist)
	{
		if (mx > -18.0 && mz > 420.0 && mz < 481.0 && ay < 74.0 && v512 > 455.0)
			return 1;
	}
	if (cfg->collar > 0.0 && span > cfg->collar)
	{
		if (mx > 1.0 && mx < 68.0 && ay < 50.0 && mz > 539.0 && mz < 610.0)
		{
			double w_s1_hd = 0.5 * (rtm_vert_bone_weight(va, 6) + rtm_vert_bone_weight(vb, 6)
			                      + rtm_vert_bone_weight(va, 12) + rtm_vert_bone_weight(vb, 12));
			if (w_s1_hd > 0.99999)
				return 1;
		}
	}
	if (cfg->crown > 0.0 && span > cfg->crown)
	{
		if (mz > 685.0 && ay < 36.0 && mx > -18.0 && mx < 34.0)
		{
			if (fabs(chief_crown_margin(mx, my)) < 0.51 * span + 3.0)
				return 1;
		}
	}
	if (cfg->intakes > 0.0 && span > cfg->intakes)
	{
		if (mx < -65.0 && v512 > 115.0 && v512 < 148.0 && u512 > 385.0 && u512 < 464.0 && mz > 517.0)
			return 1;
	}
	if (cfg->joint > 0.0)
	{
		int flex = ((mz > 346.0 && mz < 486.0 && ay > 94.0) ||
		            (mz > 351.0 && mz < 429.0 && ay < 78.0) ||
		            (mz > 489.0 && mz < 596.0 && ay > 54.0) ||
		            (mz > 192.0 && mz < 258.0) ||
		            (mz > 57.0 && mz < 105.0));
		if (flex)
		{
			int elbow = (mz > 417.0 && mz < 492.0 && ay > 94.0);
			double thresh = elbow ? (cfg->joint * 0.55) : cfg->joint;
			if (span > thresh && chief_clearance(ec->plates, mu, mv) > -1.3)
				return 1;
		}
	}
	return 0;
}

static void chief_compute_geom_normals(
	const double *pos,
	const uint32_t *ix,
	uint32_t vcount,
	const uint32_t *faces,
	uint32_t tcount,
	const struct rt_refine_vert_d *ref_verts,
	double *out_nrm)
{
	memset(out_nrm, 0, (size_t)vcount * 3u * sizeof(double));
	for (uint32_t fi = 0; fi < tcount; fi++)
	{
		uint32_t i0 = faces[fi * 3u + 0u];
		uint32_t i1 = faces[fi * 3u + 1u];
		uint32_t i2 = faces[fi * 3u + 2u];
		double g[3], ravg[3];
		v3_tri_area(&pos[ix[i0] * 3u], &pos[ix[i1] * 3u], &pos[ix[i2] * 3u], g);
		for (int k = 0; k < 3; k++)
			ravg[k] = (ref_verts[i0].n[k] + ref_verts[i1].n[k] + ref_verts[i2].n[k]) / 3.0;
		double s = rtm_sign(v3_dot(g, ravg));
		for (int k = 0; k < 3; k++)
		{
			double gk = g[k] * s;
			out_nrm[i0 * 3u + (uint32_t)k] += gk;
			out_nrm[i1 * 3u + (uint32_t)k] += gk;
			out_nrm[i2 * 3u + (uint32_t)k] += gk;
		}
	}
	for (uint32_t i = 0; i < vcount; i++)
		v3_unit(&out_nrm[i * 3u]);
}

static void chief_mark_uniform_chart(
	const uint8_t *tags,
	const uint32_t *ff,
	uint32_t tcount,
	uint32_t npos,
	uint8_t chart_tag,
	uint8_t *out_sel)
{
	memset(out_sel, 0, (size_t)npos);
	for (uint32_t fi = 0; fi < tcount; fi++)
	{
		if (tags[fi] == chart_tag)
		{
			out_sel[ff[fi * 3u + 0u]] = 1u;
			out_sel[ff[fi * 3u + 1u]] = 1u;
			out_sel[ff[fi * 3u + 2u]] = 1u;
		}
	}
	for (uint32_t fi = 0; fi < tcount; fi++)
	{
		if (tags[fi] != chart_tag)
		{
			out_sel[ff[fi * 3u + 0u]] = 0u;
			out_sel[ff[fi * 3u + 1u]] = 0u;
			out_sel[ff[fi * 3u + 2u]] = 0u;
		}
	}
}

/* ---------- Chief shared build context ---------- */

struct chief_shell_d
{
	struct rt_refine_vert_d *verts;
	uint32_t  vcount;
	uint32_t *faces;
	uint32_t *source_faces;
	uint8_t  *tags;
	uint8_t  *ids;
	uint32_t  tcount;
	double    min_area_ratio;
	uint32_t  displaced_positions;
};

static void chief_shell_d_free(struct chief_shell_d *m)
{
	if (!m) return;
	free(m->verts);
	free(m->faces);
	free(m->source_faces);
	free(m->tags);
	free(m->ids);
	memset(m, 0, sizeof(*m));
}

struct chief_build_ctx
{
	struct chief_plates_sdf plates;
	chief_mat4 poses[CHIEF_NUM_POSES][RT_CHIEF_NODE_COUNT];
	double visor_coeff[CHIEF_VISOR_TERMS];
	struct rt_refine_vert_d *g0_armor_verts;
	uint32_t  g0_armor_vcount;
	uint32_t *g0_armor_faces;
	uint32_t  g0_armor_tcount;
	uint8_t  *g0_armor_tags;
	double   *g0_kd5_pts;
	uint8_t  *g0_kd5_tags;
	struct rtm_kdtree g0_kd5;
	double head_unique_pts[124][3];
	int head_unique_valid;
	int initialized;
};

static void chief_ctx_free(struct chief_build_ctx *ctx)
{
	if (!ctx) return;
	chief_plates_free(&ctx->plates);
	rtm_kdtree_free(&ctx->g0_kd5);
	free(ctx->g0_kd5_pts);
	free(ctx->g0_kd5_tags);
	free(ctx->g0_armor_verts);
	free(ctx->g0_armor_faces);
	free(ctx->g0_armor_tags);
	memset(ctx, 0, sizeof(*ctx));
}

static int chief_unpack_part_d(
	const struct rt_chief_part_fp32 *part,
	float uv_su,
	float uv_sv,
	struct rt_refine_vert_d **out_verts,
	uint32_t **out_faces)
{
	if (!part || !part->pos || !part->nrm || !part->uv || !part->tris ||
		!part->nodes2 || !part->weights2 || part->vcount < 3u || !part->tcount)
		return 0;

	struct rt_refine_vert_d *verts = (struct rt_refine_vert_d *)malloc((size_t)part->vcount * sizeof(*verts));
	uint32_t *faces = (uint32_t *)malloc((size_t)part->tcount * 3u * sizeof(uint32_t));
	if (!verts || !faces)
	{
		free(verts); free(faces);
		return 0;
	}
	for (uint32_t i = 0; i < part->vcount; i++)
	{
		struct rt_refine_vert_d *dst = &verts[i];
		dst->p[0] = (double)part->pos[i * 3u + 0u] * 1000.0;
		dst->p[1] = (double)part->pos[i * 3u + 1u] * 1000.0;
		dst->p[2] = (double)part->pos[i * 3u + 2u] * 1000.0;
		dst->uv[0] = (double)part->uv[i * 2u + 0u] * (double)uv_su;
		dst->uv[1] = (double)part->uv[i * 2u + 1u] * (double)uv_sv;
		dst->n[0] = (double)part->nrm[i * 3u + 0u];
		dst->n[1] = (double)part->nrm[i * 3u + 1u];
		dst->n[2] = (double)part->nrm[i * 3u + 2u];
		v3_unit(dst->n);
		if (part->tan)
		{
			dst->t[0] = (double)part->tan[i * 3u + 0u];
			dst->t[1] = (double)part->tan[i * 3u + 1u];
			dst->t[2] = (double)part->tan[i * 3u + 2u];
			v3_unit(dst->t);
		}
		else
		{
			double ref[3] = { (fabs(dst->n[0]) < 0.9) ? 1.0 : 0.0, (fabs(dst->n[0]) < 0.9) ? 0.0 : 1.0, 0.0 };
			v3_cross(dst->n, ref, dst->t);
			v3_unit(dst->t);
		}
		if (part->bin)
		{
			dst->b[0] = (double)part->bin[i * 3u + 0u];
			dst->b[1] = (double)part->bin[i * 3u + 1u];
			dst->b[2] = (double)part->bin[i * 3u + 2u];
			v3_unit(dst->b);
		}
		else
		{
			v3_cross(dst->n, dst->t, dst->b);
			v3_unit(dst->b);
		}
		rtm_skin_canonicalize((int16_t)part->nodes2[i * 2u + 0u], (double)part->weights2[i * 2u + 0u],
			(int16_t)part->nodes2[i * 2u + 1u], (double)part->weights2[i * 2u + 1u],
			&dst->n0, &dst->w0, &dst->n1, &dst->w1);
	}
	memcpy(faces, part->tris, (size_t)part->tcount * 3u * sizeof(uint32_t));
	*out_verts = verts;
	*out_faces = faces;
	return 1;
}

static void chief_visor_terms(double t, double z, double out[CHIEF_VISOR_TERMS])
{
	for (int i = 0; i < 5; i++)
	{
		double ci = cos((double)i * t);
		double zp = 1.0;
		for (int j = 0; j < 4; j++)
		{
			out[i * 4 + j] = ci * zp;
			zp *= z;
		}
	}
}

static void chief_visor_skin(const double coeff[CHIEF_VISOR_TERMS], double t, double z, double out[3])
{
	double basis[CHIEF_VISOR_TERMS];
	double rho = 0.0;
	chief_visor_terms(t, z, basis);
	for (int k = 0; k < CHIEF_VISOR_TERMS; k++)
		rho += basis[k] * coeff[k];
	out[0] = rho * cos(t);
	out[1] = rho * sin(t);
	out[2] = 654.0 + 20.0 * z;
}

static int chief_solve_linear_20(double a[CHIEF_VISOR_TERMS][CHIEF_VISOR_TERMS],
	double b[CHIEF_VISOR_TERMS], double x[CHIEF_VISOR_TERMS])
{
	for (int i = 0; i < CHIEF_VISOR_TERMS; i++)
	{
		double best = fabs(a[i][i]);
		int piv = i;
		for (int j = i + 1; j < CHIEF_VISOR_TERMS; j++)
		{
			double v = fabs(a[j][i]);
			if (v > best) { best = v; piv = j; }
		}
		if (best < 1e-18)
			return 0;
		if (piv != i)
		{
			for (int k = i; k < CHIEF_VISOR_TERMS; k++)
			{
				double tmp = a[i][k]; a[i][k] = a[piv][k]; a[piv][k] = tmp;
			}
			double tmp = b[i]; b[i] = b[piv]; b[piv] = tmp;
		}
		for (int j = i + 1; j < CHIEF_VISOR_TERMS; j++)
		{
			double f = a[j][i] / a[i][i];
			for (int k = i; k < CHIEF_VISOR_TERMS; k++)
				a[j][k] -= f * a[i][k];
			b[j] -= f * b[i];
		}
	}
	for (int i = CHIEF_VISOR_TERMS - 1; i >= 0; i--)
	{
		double s = b[i];
		for (int k = i + 1; k < CHIEF_VISOR_TERMS; k++)
			s -= a[i][k] * x[k];
		x[i] = s / a[i][i];
	}
	return 1;
}

static int chief_fit_visor_poly(const struct rt_chief_part_fp32 *visor, double out_coeff[CHIEF_VISOR_TERMS])
{
	if (!visor || !visor->pos || !visor->tris || !visor->tcount || visor->vcount < CHIEF_VISOR_TERMS)
		return 0;
	uint8_t *used = (uint8_t *)calloc((size_t)visor->vcount, 1u);
	if (!used) return 0;
	uint32_t used_cnt = 0u;
	for (uint32_t i = 0; i < visor->tcount * 3u; i++)
	{
		uint32_t vi = visor->tris[i];
		if (vi < visor->vcount && !used[vi]) { used[vi] = 1u; used_cnt++; }
	}
	if (used_cnt < CHIEF_VISOR_TERMS) { free(used); return 0; }
	double ata[CHIEF_VISOR_TERMS][CHIEF_VISOR_TERMS];
	double atb[CHIEF_VISOR_TERMS];
	memset(ata, 0, sizeof(ata));
	memset(atb, 0, sizeof(atb));
	for (uint32_t vi = 0; vi < visor->vcount; vi++)
	{
		if (!used[vi]) continue;
		double x = (double)visor->pos[vi * 3u + 0u] * 1000.0;
		double y = (double)visor->pos[vi * 3u + 1u] * 1000.0;
		double z = ((double)visor->pos[vi * 3u + 2u] * 1000.0 - 654.0) / 20.0;
		double t = atan2(y, x);
		double rho = rtm_hypot(x, y);
		double row[CHIEF_VISOR_TERMS];
		chief_visor_terms(t, z, row);
		for (int r = 0; r < CHIEF_VISOR_TERMS; r++)
		{
			atb[r] += row[r] * rho;
			for (int c = 0; c < CHIEF_VISOR_TERMS; c++)
				ata[r][c] += row[r] * row[c];
		}
	}
	free(used);
	return chief_solve_linear_20(ata, atb, out_coeff);
}

static int chief_cmp_vec3_lex(const void *pa, const void *pb)
{
	const double *a = (const double *)pa;
	const double *b = (const double *)pb;
	for (int k = 0; k < 3; k++)
	{
		if (a[k] < b[k]) return -1;
		if (a[k] > b[k]) return 1;
	}
	return 0;
}

static int chief_extract_head_unique_pts(struct chief_build_ctx *ctx)
{
	uint8_t *used = (uint8_t *)calloc((size_t)ctx->g0_armor_vcount, 1u);
	double *tmp = (double *)malloc((size_t)ctx->g0_armor_vcount * 3u * sizeof(double));
	if (!used || !tmp) { free(used); free(tmp); return 0; }
	for (uint32_t i = 0; i < ctx->g0_armor_tcount * 3u; i++)
	{
		uint32_t vi = ctx->g0_armor_faces[i];
		if (vi < ctx->g0_armor_vcount) used[vi] = 1u;
	}
	uint32_t cnt = 0u, uniq = 0u;
	for (uint32_t i = 0; i < ctx->g0_armor_vcount; i++)
	{
		if (used[i] && rtm_vert_bone_weight(&ctx->g0_armor_verts[i], 12) > 0.99)
		{
			tmp[cnt * 3u + 0u] = ctx->g0_armor_verts[i].p[0];
			tmp[cnt * 3u + 1u] = ctx->g0_armor_verts[i].p[1];
			tmp[cnt * 3u + 2u] = ctx->g0_armor_verts[i].p[2];
			cnt++;
		}
	}
	free(used);
	qsort(tmp, (size_t)cnt, 3u * sizeof(double), chief_cmp_vec3_lex);
	for (uint32_t i = 0; i < cnt; i++)
	{
		if (uniq == 0u ||
			fabs(tmp[i * 3u + 0u] - tmp[(i - 1u) * 3u + 0u]) > 1e-6 ||
			fabs(tmp[i * 3u + 1u] - tmp[(i - 1u) * 3u + 1u]) > 1e-6 ||
			fabs(tmp[i * 3u + 2u] - tmp[(i - 1u) * 3u + 2u]) > 1e-6)
		{
			if (uniq < 124u)
			{
				ctx->head_unique_pts[uniq][0] = tmp[i * 3u + 0u];
				ctx->head_unique_pts[uniq][1] = tmp[i * 3u + 1u];
				ctx->head_unique_pts[uniq][2] = tmp[i * 3u + 2u];
			}
			uniq++;
		}
	}
	free(tmp);
	ctx->head_unique_valid = (uniq == 124u) ? 1 : 0;
	return ctx->head_unique_valid;
}

static int chief_verify_pivots(const float pivots[RT_CHIEF_NODE_COUNT][3])
{
	for (int i = 0; i < RT_CHIEF_NODE_COUNT; i++)
	{
		for (int c = 0; c < 3; c++)
		{
			if (fabsf(pivots[i][c] - g_chief_expected_pivots[i][c]) > 0.002f)
				return 0;
		}
	}
	return 1;
}

static int chief_ctx_init(struct chief_build_ctx *ctx, const struct rt_chief_source *src)
{
	memset(ctx, 0, sizeof(*ctx));
	if (!src || src->node_count != RT_CHIEF_NODE_COUNT)
		return 0;
	if (!chief_verify_pivots(src->node_pivots))
		return 0;
	if (src->geo0_armor.tcount != 1880u)
		return 0;

	/* Verify retail geo[0] armor SHA-256 fingerprint (raw Astra OR canonical) */
	uint8_t digest[32];
	if (src->geo0_armor.has_uv_sha256)
	{
		memcpy(digest, src->geo0_armor.uv_sha256, 32u);
		if (src->geo0_armor.is_canonical_sha)
		{
			if (memcmp(digest, g_chief_expected_sha256_canon, 32u) != 0)
				return 0;
		}
		else
		{
			if (memcmp(digest, g_chief_expected_sha256_raw, 32u) != 0)
				return 0;
		}
	}
	else
	{
		rt_mesh_uv_sha256(src->geo0_armor.uv, src->geo0_armor.vcount,
			src->geo0_armor.tris, src->geo0_armor.tcount,
			src->uv_scale_u, src->uv_scale_v, 512.0f, digest);
		if (memcmp(digest, g_chief_expected_sha256_raw, 32u) != 0)
		{
			rt_mesh_uv_sha256_canonical(src->geo0_armor.uv, src->geo0_armor.vcount,
				src->geo0_armor.tris, src->geo0_armor.tcount, 512.0f, 0, digest);
			if (memcmp(digest, g_chief_expected_sha256_canon, 32u) != 0)
			{
				rt_mesh_uv_sha256_canonical(src->geo0_armor.uv, src->geo0_armor.vcount,
					src->geo0_armor.tris, src->geo0_armor.tcount, 512.0f, 1, digest);
				if (memcmp(digest, g_chief_expected_sha256_canon, 32u) != 0)
					return 0;
			}
		}
	}

	double pivots[RT_CHIEF_NODE_COUNT][3];
	for (int i = 0; i < RT_CHIEF_NODE_COUNT; i++)
	{
		pivots[i][0] = (double)src->node_pivots[i][0];
		pivots[i][1] = (double)src->node_pivots[i][1];
		pivots[i][2] = (double)src->node_pivots[i][2];
	}
	if (!chief_plates_init(&ctx->plates))
		return 0;
	chief_build_10_poses(pivots, ctx->poses);
	if (!chief_fit_visor_poly(&src->geo0_visor, ctx->visor_coeff))
	{
		chief_ctx_free(ctx);
		return 0;
	}
	if (!chief_unpack_part_d(&src->geo0_armor, src->uv_scale_u, src->uv_scale_v,
			&ctx->g0_armor_verts, &ctx->g0_armor_faces))
	{
		chief_ctx_free(ctx);
		return 0;
	}
	ctx->g0_armor_vcount = src->geo0_armor.vcount;
	ctx->g0_armor_tcount = src->geo0_armor.tcount;

	ctx->g0_armor_tags = (uint8_t *)malloc((size_t)ctx->g0_armor_tcount);
	if (!ctx->g0_armor_tags)
	{
		chief_ctx_free(ctx);
		return 0;
	}
	uint32_t rle_pos = 0u;
	for (size_t i = 0; i < sizeof(g_chief_armor_rle) / sizeof(g_chief_armor_rle[0]); i++)
	{
		uint32_t cnt = g_chief_armor_rle[i][0];
		uint8_t  ch  = g_chief_armor_rle[i][1];
		for (uint32_t k = 0; k < cnt && rle_pos < ctx->g0_armor_tcount; k++)
			ctx->g0_armor_tags[rle_pos++] = ch;
	}
	if (rle_pos != ctx->g0_armor_tcount || !chief_extract_head_unique_pts(ctx))
	{
		chief_ctx_free(ctx);
		return 0;
	}

	/* 5D KD-tree (u*512, v*512, x*0.34, y*0.34, z*0.34) for geo[2] chart transfer */
	int64_t n5 = (int64_t)ctx->g0_armor_tcount * 7;
	ctx->g0_kd5_pts = (double *)malloc((size_t)n5 * 5u * sizeof(double));
	ctx->g0_kd5_tags = (uint8_t *)malloc((size_t)n5);
	if (!ctx->g0_kd5_pts || !ctx->g0_kd5_tags)
	{
		chief_ctx_free(ctx);
		return 0;
	}
	for (uint32_t fi = 0; fi < ctx->g0_armor_tcount; fi++)
	{
		double tri5[3][5];
		uint8_t ch = ctx->g0_armor_tags[fi];
		for (int c = 0; c < 3; c++)
		{
			const struct rt_refine_vert_d *vc = &ctx->g0_armor_verts[ctx->g0_armor_faces[fi * 3u + (uint32_t)c]];
			tri5[c][0] = vc->uv[0] * 512.0;
			tri5[c][1] = vc->uv[1] * 512.0;
			tri5[c][2] = vc->p[0] * 0.34;
			tri5[c][3] = vc->p[1] * 0.34;
			tri5[c][4] = vc->p[2] * 0.34;
		}
		for (int c = 0; c < 3; c++)
		{
			int64_t idx = (int64_t)fi * 7 + c;
			for (int d = 0; d < 5; d++) ctx->g0_kd5_pts[idx * 5 + d] = tri5[c][d];
			ctx->g0_kd5_tags[idx] = ch;
		}
		{
			int64_t idx = (int64_t)fi * 7 + 3;
			for (int d = 0; d < 5; d++)
				ctx->g0_kd5_pts[idx * 5 + d] = (tri5[0][d] + tri5[1][d] + tri5[2][d]) / 3.0;
			ctx->g0_kd5_tags[idx] = ch;
		}
		for (int c = 0; c < 3; c++)
		{
			int64_t idx = (int64_t)fi * 7 + 4 + c;
			int cn = (c + 1) % 3;
			for (int d = 0; d < 5; d++)
				ctx->g0_kd5_pts[idx * 5 + d] = 0.5 * (tri5[c][d] + tri5[cn][d]);
			ctx->g0_kd5_tags[idx] = ch;
		}
	}
	if (!rtm_kdtree_build(&ctx->g0_kd5, ctx->g0_kd5_pts, n5, 5))
	{
		chief_ctx_free(ctx);
		return 0;
	}
	ctx->initialized = 1;
	return 1;
}

static int chief_transfer_charts_5d(
	const struct chief_build_ctx *ctx,
	const struct rt_refine_vert_d *verts,
	const uint32_t *faces,
	uint32_t tcount,
	uint8_t **out_tags)
{
	uint8_t *tags = (uint8_t *)malloc((size_t)tcount);
	if (!tags) return 0;
	for (uint32_t fi = 0; fi < tcount; fi++)
	{
		double pts[4][5];
		double votes[CHIEF_NUM_CHARTS];
		memset(votes, 0, sizeof(votes));
		for (int c = 0; c < 3; c++)
		{
			const struct rt_refine_vert_d *vc = &verts[faces[fi * 3u + (uint32_t)c]];
			pts[c][0] = vc->uv[0] * 512.0;
			pts[c][1] = vc->uv[1] * 512.0;
			pts[c][2] = vc->p[0] * 0.34;
			pts[c][3] = vc->p[1] * 0.34;
			pts[c][4] = vc->p[2] * 0.34;
		}
		for (int d = 0; d < 5; d++)
			pts[3][d] = (pts[0][d] + pts[1][d] + pts[2][d]) / 3.0;
		for (int c = 0; c < 4; c++)
		{
			int64_t ids[4];
			double d2s[4];
			int got = rtm_kdtree_knn(&ctx->g0_kd5, pts[c], 4, ids, d2s);
			double mul = (c == 3) ? 1.5 : 1.0;
			for (int j = 0; j < got; j++)
				votes[ctx->g0_kd5_tags[ids[j]]] += mul / (0.5 + sqrt(d2s[j]));
		}
		int best_ch = 0;
		double best_v = -1.0;
		for (int c = 0; c < CHIEF_NUM_CHARTS; c++)
		{
			if (votes[c] > best_v) { best_v = votes[c]; best_ch = c; }
		}
		tags[fi] = (uint8_t)best_ch;
	}
	*out_tags = tags;
	return 1;
}

/* ---------- build shell for one tier (using generic rt_mesh_selective_refine & rt_mesh_pose_guard) ---------- */

static int chief_build_shell(
	const struct chief_build_ctx *ctx,
	const struct rt_chief_source *src,
	int tier,
	struct chief_shell_d *out)
{
	const struct chief_tier_config *cfg = &g_chief_tier_configs[tier];
	struct rt_refine_vert_d *src_verts = NULL;
	uint32_t *src_faces = NULL;
	uint8_t  *src_tags = NULL;
	int own_src = 0;
	uint32_t src_vcount = 0u, src_tcount = 0u;

	struct rt_refine_vert_d *verts = NULL;
	uint32_t *faces = NULL, *source_faces = NULL;
	uint8_t  *tags = NULL, *ids = NULL;
	uint32_t  vcount = 0u, tcount = 0u;

	uint32_t *ix = NULL, *ff = NULL;
	double   *pos = NULL, *dst = NULL, *delta = NULL;
	uint8_t  *fixed = NULL, *waist_sel = NULL, *sel_buf = NULL;
	double   *skin_dist = NULL, *posed_pos = NULL, *orig_vn = NULL, *n0 = NULL, *n1 = NULL;
	double    min_ratio = 1.0;
	uint32_t  displaced_positions = 0u;
	int       ok = 0;

	memset(out, 0, sizeof(*out));
	if (tier <= 2)
	{
		src_verts  = ctx->g0_armor_verts;
		src_vcount = ctx->g0_armor_vcount;
		src_faces  = ctx->g0_armor_faces;
		src_tcount = ctx->g0_armor_tcount;
		src_tags   = ctx->g0_armor_tags;
		own_src = 0;
	}
	else
	{
		if (!chief_unpack_part_d(&src->geo2_armor, src->uv_scale_u, src->uv_scale_v, &src_verts, &src_faces))
			return 0;
		src_vcount = src->geo2_armor.vcount;
		src_tcount = src->geo2_armor.tcount;
		if (!chief_transfer_charts_5d(ctx, src_verts, src_faces, src_tcount, &src_tags))
		{
			free(src_verts); free(src_faces);
			return 0;
		}
		own_src = 1;
	}

	struct chief_edge_pred_ctx pred_ctx = { cfg, &ctx->plates };
	/* Unlimited budget (0, 0) -- 64-bit host has zero 32K/65535 cap! */
	if (!rt_mesh_selective_refine(src_verts, src_vcount, src_faces, src_tcount,
			5, 0u, 0u, chief_select_edge_cb, &pred_ctx,
			&verts, &vcount, &faces, &tcount, &source_faces))
	{
		goto cleanup;
	}

	tags = (uint8_t *)malloc((size_t)tcount);
	ids  = (uint8_t *)malloc((size_t)tcount);
	ix   = (uint32_t *)malloc((size_t)vcount * sizeof(uint32_t));
	pos  = (double *)malloc((size_t)vcount * 3u * sizeof(double));
	ff   = (uint32_t *)malloc((size_t)tcount * 3u * sizeof(uint32_t));
	if (!tags || !ids || !ix || !pos || !ff)
		goto cleanup;

	for (uint32_t fi = 0; fi < tcount; fi++)
		tags[fi] = src_tags[source_faces[fi]];

	int64_t npos64 = rtm_weld_positions(verts, vcount, ix, pos);
	if (npos64 <= 0)
		goto cleanup;
	uint32_t npos = (uint32_t)npos64;
	for (uint32_t fi = 0; fi < tcount * 3u; fi++)
		ff[fi] = ix[faces[fi]];

	dst       = (double *)malloc((size_t)npos * 3u * sizeof(double));
	delta     = (double *)malloc((size_t)npos * 3u * sizeof(double));
	fixed     = (uint8_t *)calloc((size_t)npos, 1u);
	skin_dist = (double *)malloc((size_t)npos * sizeof(double));
	waist_sel = (uint8_t *)calloc((size_t)npos, 1u);
	sel_buf   = (uint8_t *)calloc((size_t)npos, 1u);
	posed_pos = (double *)calloc((size_t)npos * 3u, sizeof(double));
	orig_vn   = (double *)malloc((size_t)vcount * 3u * sizeof(double));
	n0        = (double *)malloc((size_t)vcount * 3u * sizeof(double));
	n1        = (double *)malloc((size_t)vcount * 3u * sizeof(double));
	if (!dst || !delta || !fixed || !skin_dist || !waist_sel || !sel_buf ||
		!posed_pos || !orig_vn || !n0 || !n1)
		goto cleanup;

	memcpy(dst, pos, (size_t)npos * 3u * sizeof(double));

	/* Pin open/non-manifold boundaries */
	{
		uint64_t ecap = 64u;
		while (ecap < (uint64_t)tcount * 6u) ecap <<= 1;
		uint64_t emask = ecap - 1u;
		struct rtm_edge_slot *etbl = (struct rtm_edge_slot *)calloc((size_t)ecap, sizeof(*etbl));
		if (!etbl) goto cleanup;
		for (uint32_t fi = 0; fi < tcount; fi++)
		{
			for (uint32_t e = 0; e < 3u; e++)
			{
				uint32_t wa = ff[fi * 3u + e];
				uint32_t wb = ff[fi * 3u + ((e + 1u) % 3u)];
				uint64_t slot = rtm_edge_find_or_insert(etbl, emask, wa, wb, NULL);
				etbl[slot].count++;
			}
		}
		for (uint64_t i = 0; i < ecap; i++)
		{
			if (etbl[i].count > 0u && etbl[i].count != 2u)
			{
				fixed[etbl[i].lo] = 1u;
				fixed[etbl[i].hi] = 1u;
			}
		}
		free(etbl);
	}

	/* Pin welded vertices whose duplicates have mismatched bone weights */
	{
		int64_t *first_v = (int64_t *)malloc((size_t)npos * sizeof(int64_t));
		if (!first_v) goto cleanup;
		for (uint32_t i = 0; i < npos; i++) first_v[i] = -1;
		for (uint32_t i = 0; i < vcount; i++)
		{
			uint32_t pi = ix[i];
			if (first_v[pi] < 0) first_v[pi] = (int64_t)i;
			else if (!rtm_skin_equal(&verts[first_v[pi]], &verts[i])) fixed[pi] = 1u;
		}
		free(first_v);
	}

	/* Minimum plate clearance across all UV duplicates at each welded position */
	for (uint32_t i = 0; i < npos; i++) skin_dist[i] = 20.0;
	for (uint32_t i = 0; i < vcount; i++)
	{
		double c = chief_clearance(&ctx->plates, verts[i].uv[0], verts[i].uv[1]);
		if (c < skin_dist[ix[i]]) skin_dist[ix[i]] = c;
	}

	/* 1. Waist displacement */
	if (cfg->waist > 0.0)
	{
		chief_mark_uniform_chart(tags, ff, tcount, npos, 15u, waist_sel);
		for (uint32_t i = 0; i < vcount; i++)
			if (verts[i].uv[1] * 512.0 <= 464.0)
				waist_sel[ix[i]] = 0u;
		for (uint32_t i = 0; i < npos; i++)
		{
			if (!waist_sel[i]) continue;
			double d[3];
			double x = pos[i * 3u + 0u], y = pos[i * 3u + 1u], z = pos[i * 3u + 2u];
			chief_waist_displace(&pos[i * 3u], d);
			dst[i * 3u + 0u] += d[0];
			dst[i * 3u + 1u] += d[1];
			dst[i * 3u + 2u] += d[2];
			if (x < -4.0 && fabs(y) > 34.6)
			{
				double ay = fabs(y);
				double h = z - 459.0 - 0.12 * (ay - 43.0) + 0.055 * (x + 55.0);
				double amp = 2.01 * chief_rim_lobe((h + 10.0) / 6.5)
				           + 2.54 * chief_rim_lobe(h / 6.1)
				           + 2.05 * chief_rim_lobe((h - 10.1) / 6.5);
				double gate = rtm_smooth((-4.0 - x) / 32.0)
				            * rtm_window(z, 443.0, 478.0, 6.0)
				            * rtm_smooth((ay - 34.6) / 7.0);
				double r = rtm_max(1e-14, rtm_hypot(x, y));
				dst[i * 3u + 0u] += (x / r) * (amp * gate);
				dst[i * 3u + 1u] += (y / r) * (amp * gate);
			}
		}
	}

	/* 2. Collar displacement */
	if (cfg->collar > 0.0)
	{
		double *h_col = (double *)calloc((size_t)npos, sizeof(double));
		if (!h_col) goto cleanup;
		for (uint32_t i = 0; i < npos; i++)
		{
			double x = pos[i * 3u + 0u], y = pos[i * 3u + 1u], z = pos[i * 3u + 2u];
			double c_at = skin_dist[i];
			double s = 0.71 * (z - 578.0 - x + 30.0) - 0.016 * y * y;
			double h = chief_collar_ridges(s);
			double seat = 0.707 * (z + x - 608.0) + 0.007 * y * y;
			h += rtm_smooth((s + 27.0) / 11.0) * rtm_smooth((20.0 - s) / 10.0) * (5.25 - seat);
			double mask = rtm_smooth((x - 3.0) / 11.0)
			            * rtm_smooth((42.0 - fabs(y)) / 21.0)
			            * rtm_smooth((z - 542.0) / 9.0)
			            * rtm_smooth((605.0 - z) / 8.0);
			double g_t = (c_at - 1.51) / 0.69;
			h_col[i] = (h * rtm_smooth((c_at - 0.95) / 5.9) + 0.55 * exp(-(g_t * g_t))) * mask;
		}
		for (uint32_t i = 0; i < vcount; i++)
			if (rtm_vert_bone_weight(&verts[i], 6) + rtm_vert_bone_weight(&verts[i], 12) < 0.99999)
				h_col[ix[i]] = 0.0;
		for (uint32_t i = 0; i < npos; i++)
		{
			dst[i * 3u + 0u] += h_col[i] * 0.707;
			dst[i * 3u + 2u] += h_col[i] * 0.707;
		}
		free(h_col);
	}

	/* 3. Helmet crown die-edge groove */
	if (cfg->crown > 0.0)
	{
		for (uint32_t i = 0; i < npos; i++)
			dst[i * 3u + 2u] -= chief_crown_drop(pos[i * 3u + 0u], pos[i * 3u + 1u], pos[i * 3u + 2u]);
	}

	/* 4. Undersuit joint folds in relaxed fit pose */
	if (cfg->joint > 0.0)
	{
		static const uint8_t joint_charts[5] = { 0, 1, 3, 4, 15 };
		double *front = (double *)calloc((size_t)npos * 3u, sizeof(double));
		if (!front) goto cleanup;
		for (uint32_t i = 0; i < vcount; i++)
		{
			uint32_t pi = ix[i];
			front[pi * 3u + 0u] += verts[i].n[0];
			front[pi * 3u + 1u] += verts[i].n[1];
			front[pi * 3u + 2u] += verts[i].n[2];
			rtm_pose_point_scaled(verts[i].p, verts[i].n0, verts[i].w0, verts[i].n1, verts[i].w1,
				ctx->poses[9], 1000.0, &posed_pos[pi * 3u]);
		}
		for (uint32_t i = 0; i < npos; i++)
			v3_unit(&front[i * 3u]);
		for (int ci = 0; ci < 5; ci++)
		{
			uint8_t k = joint_charts[ci];
			chief_mark_uniform_chart(tags, ff, tcount, npos, k, sel_buf);
			for (uint32_t i = 0; i < npos; i++)
			{
				if (!sel_buf[i]) continue;
				double h = 0.0, mask = 0.0;
				chief_joint_form((int)k + 30, posed_pos[i * 3u + 0u], posed_pos[i * 3u + 1u], posed_pos[i * 3u + 2u], &h, &mask);
				double amp = h * mask * rtm_smooth((skin_dist[i] - 0.65) / 4.2);
				dst[i * 3u + 0u] += front[i * 3u + 0u] * amp;
				dst[i * 3u + 1u] += front[i * 3u + 1u] * amp;
				dst[i * 3u + 2u] += front[i * 3u + 2u] * amp;
			}
		}
		free(front);
	}

	/* 5. Back intakes */
	if (cfg->intakes > 0.0)
	{
		static const double intake_boxes[3][4] =
		{
			{ 398.2, 129.8,  5.4, 6.1 },
			{ 411.0, 128.5,  5.4, 6.1 },
			{ 440.0, 132.0, 16.0, 3.8 }
		};
		double *sink = (double *)calloc((size_t)npos, sizeof(double));
		if (!sink) goto cleanup;
		for (uint32_t i = 0; i < vcount; i++)
		{
			double u512 = verts[i].uv[0] * 512.0;
			double v512 = verts[i].uv[1] * 512.0;
			double vent = 0.0;
			for (int bi = 0; bi < 3; bi++)
			{
				double q = rtm_max(fabs(u512 - intake_boxes[bi][0]) / intake_boxes[bi][2],
				                   fabs(v512 - intake_boxes[bi][1]) / intake_boxes[bi][3]);
				double val = rtm_smooth((1.0 - q) / 0.55) * 2.5;
				if (val > vent) vent = val;
			}
			if (vent > sink[ix[i]]) sink[ix[i]] = vent;
		}
		chief_mark_uniform_chart(tags, ff, tcount, npos, 23u, sel_buf);
		for (uint32_t i = 0; i < npos; i++)
			if (sel_buf[i])
				dst[i * 3u + 0u] += sink[i];
		free(sink);
	}

	/* 6. Forearm/hand mitten shrink (Tiers 0, 1, 2) */
	if (tier <= 2)
	{
		chief_mark_uniform_chart(tags, ff, tcount, npos, 13u, sel_buf);
		for (uint32_t i = 0; i < npos; i++)
		{
			if (!sel_buf[i]) continue;
			double sh = rtm_clamp((313.0 - pos[i * 3u + 2u]) / 18.0, 0.0, 1.0);
			if (sh > 0.0)
			{
				dst[i * 3u + 0u] += sh * 0.12 * (17.0 - pos[i * 3u + 0u]);
				dst[i * 3u + 1u] += sh * 0.12 * (rtm_sign(pos[i * 3u + 1u]) * 122.0 - pos[i * 3u + 1u]);
				dst[i * 3u + 2u] += sh * 5.5;
			}
		}
	}

	for (uint32_t i = 0; i < npos; i++)
	{
		if (fixed[i])
		{
			delta[i * 3u + 0u] = 0.0;
			delta[i * 3u + 1u] = 0.0;
			delta[i * 3u + 2u] = 0.0;
		}
		else
		{
			delta[i * 3u + 0u] = dst[i * 3u + 0u] - pos[i * 3u + 0u];
			delta[i * 3u + 1u] = dst[i * 3u + 1u] - pos[i * 3u + 1u];
			delta[i * 3u + 2u] = dst[i * 3u + 2u] - pos[i * 3u + 2u];
		}
	}

	/* 7. Generic 10-Pose Jacobian Signed-Area Guard */
	if (!rt_mesh_pose_guard(verts, vcount, faces, tcount, ix, ff, pos, npos, fixed, delta,
			&ctx->poses[0][0], CHIEF_NUM_POSES, RT_CHIEF_NODE_COUNT,
			1000.0, 0.12, 48, 400.0, 3.0, 0.28, &min_ratio))
	{
		goto cleanup;
	}

	for (uint32_t i = 0; i < npos; i++)
	{
		dst[i * 3u + 0u] = pos[i * 3u + 0u] + delta[i * 3u + 0u];
		dst[i * 3u + 1u] = pos[i * 3u + 1u] + delta[i * 3u + 1u];
		dst[i * 3u + 2u] = pos[i * 3u + 2u] + delta[i * 3u + 2u];
		if (delta[i * 3u + 0u] != 0.0 || delta[i * 3u + 1u] != 0.0 || delta[i * 3u + 2u] != 0.0)
			displaced_positions++;
	}

	/* 8. Shading normals + baked waist/joint/collar fold normals */
	for (uint32_t i = 0; i < vcount; i++)
	{
		orig_vn[i * 3u + 0u] = verts[i].n[0];
		orig_vn[i * 3u + 1u] = verts[i].n[1];
		orig_vn[i * 3u + 2u] = verts[i].n[2];
	}
	chief_compute_geom_normals(pos, ix, vcount, faces, tcount, verts, n0);
	chief_compute_geom_normals(dst, ix, vcount, faces, tcount, verts, n1);
	for (uint32_t i = 0; i < vcount; i++)
	{
		verts[i].n[0] += n1[i * 3u + 0u] - n0[i * 3u + 0u];
		verts[i].n[1] += n1[i * 3u + 1u] - n0[i * 3u + 1u];
		verts[i].n[2] += n1[i * 3u + 2u] - n0[i * 3u + 2u];
		v3_unit(verts[i].n);
	}

	if (cfg->waist > 0.0)
	{
		for (uint32_t i = 0; i < vcount; i++)
		{
			uint32_t pi = ix[i];
			if (!waist_sel[pi]) continue;
			const double *p = &pos[pi * 3u];
			double xx = p[0], yy = p[1], zz = p[2];
			double rad = rtm_max(1e-12, rtm_hypot(xx, yy));
			double tx = -yy / rad, ty = xx / rad;
			double qp[3], qm[3], sp[3], sm[3], dp[3], dm[3], up[3], td[3], ideal[3];

			qp[0] = xx; qp[1] = yy; qp[2] = zz + 1.8;
			qm[0] = xx; qm[1] = yy; qm[2] = zz - 1.8;
			sp[0] = qp[0] * (53.0 / rad); sp[1] = qp[1] * (53.0 / rad); sp[2] = qp[2];
			sm[0] = qm[0] * (53.0 / rad); sm[1] = qm[1] * (53.0 / rad); sm[2] = qm[2];
			chief_waist_displace(sp, dp);
			chief_waist_displace(sm, dm);
			for (int k = 0; k < 3; k++) up[k] = (sp[k] + dp[k]) - (sm[k] + dm[k]);

			qp[0] = xx + tx * 1.8; qp[1] = yy + ty * 1.8; qp[2] = zz;
			qm[0] = xx - tx * 1.8; qm[1] = yy - ty * 1.8; qm[2] = zz;
			double rp = rtm_max(1e-12, rtm_hypot(qp[0], qp[1]));
			double rm = rtm_max(1e-12, rtm_hypot(qm[0], qm[1]));
			sp[0] = qp[0] * (53.0 / rp); sp[1] = qp[1] * (53.0 / rp); sp[2] = qp[2];
			sm[0] = qm[0] * (53.0 / rm); sm[1] = qm[1] * (53.0 / rm); sm[2] = qm[2];
			chief_waist_displace(sp, dp);
			chief_waist_displace(sm, dm);
			for (int k = 0; k < 3; k++) td[k] = (sp[k] + dp[k]) - (sm[k] + dm[k]);

			v3_cross(td, up, ideal);
			v3_unit(ideal);
			double mix = rtm_smooth((xx + 4.0) / 23.0)
			           * rtm_smooth((zz - 427.0 - 11.0 * (yy / rad) * (yy / rad)) / 7.0)
			           * rtm_smooth((476.0 - zz) / 8.0);
			for (int k = 0; k < 3; k++)
				verts[i].n[k] = verts[i].n[k] * (1.0 - mix) + ideal[k] * mix;
			v3_unit(verts[i].n);
		}
	}

	if (cfg->joint > 0.0)
	{
		static const uint8_t joint_charts[5] = { 0, 1, 3, 4, 15 };
		for (int ci = 0; ci < 5; ci++)
		{
			uint8_t k = joint_charts[ci];
			int tag30 = (int)k + 30;
			chief_mark_uniform_chart(tags, ff, tcount, npos, k, sel_buf);
			for (uint32_t i = 0; i < vcount; i++)
			{
				uint32_t pi = ix[i];
				if (!sel_buf[pi]) continue;
				const double *p = &posed_pos[pi * 3u];
				double grad_p[3], grad_b[3], ideal[3], rot[3][3];
				for (int ax = 0; ax < 3; ax++)
				{
					double qp[3] = { p[0], p[1], p[2] };
					double qm[3] = { p[0], p[1], p[2] };
					double hp = 0.0, mp = 0.0, hm = 0.0, mm = 0.0;
					qp[ax] += 1.8; qm[ax] -= 1.8;
					chief_joint_form(tag30, qp[0], qp[1], qp[2], &hp, &mp);
					chief_joint_form(tag30, qm[0], qm[1], qm[2], &hm, &mm);
					grad_p[ax] = (hp * mp - hm * mm) / 3.6;
				}
				for (int r = 0; r < 3; r++)
					for (int c = 0; c < 3; c++)
					{
						double rv = verts[i].w0 * ctx->poses[9][verts[i].n0][r][c];
						if (verts[i].n1 >= 0) rv += verts[i].w1 * ctx->poses[9][verts[i].n1][r][c];
						rot[r][c] = rv;
					}
				for (int c = 0; c < 3; c++)
					grad_b[c] = rot[0][c] * grad_p[0] + rot[1][c] * grad_p[1] + rot[2][c] * grad_p[2];
				double dot_rg = v3_dot(&orig_vn[i * 3u], grad_b);
				for (int c = 0; c < 3; c++)
				{
					grad_b[c] -= orig_vn[i * 3u + (uint32_t)c] * dot_rg;
					ideal[c] = orig_vn[i * 3u + (uint32_t)c] - grad_b[c];
				}
				v3_unit(ideal);
				double h0 = 0.0, m0 = 0.0;
				chief_joint_form(tag30, p[0], p[1], p[2], &h0, &m0);
				double mask = m0 * rtm_smooth((skin_dist[pi] - 0.6) / 3.8);
				if (k == 15u) mask *= rtm_smooth((fabs(p[1]) - 48.0) / 10.0);
				for (int c = 0; c < 3; c++)
					verts[i].n[c] = verts[i].n[c] * (1.0 - mask) + ideal[c] * mask;
				v3_unit(verts[i].n);
			}
		}
	}

	if (cfg->collar > 0.0)
	{
		chief_mark_uniform_chart(tags, ff, tcount, npos, 15u, sel_buf);
		for (uint32_t i = 0; i < vcount; i++)
		{
			uint32_t pi = ix[i];
			if (!sel_buf[pi]) continue;
			double xx = pos[pi * 3u + 0u], yy = pos[pi * 3u + 1u], zz = pos[pi * 3u + 2u];
			double s = 0.71 * (zz - 578.0 - xx + 30.0) - 0.016 * yy * yy;
			double dh = (chief_collar_ridges(s + 1.8) - chief_collar_ridges(s - 1.8)) / 3.6;
			double ideal[3] = { 0.707 + 0.71 * dh, 0.014 * yy + 0.032 * yy * dh, 0.707 - 0.71 * dh };
			v3_unit(ideal);
			double mask = rtm_window(xx, 3.0, 68.0, 11.0)
			            * rtm_window(zz, 542.0, 605.0, 9.0)
			            * rtm_smooth((42.0 - fabs(yy)) / 21.0)
			            * rtm_smooth((skin_dist[pi] - 0.95) / 5.9)
			            * rtm_window(s, -33.0, 23.0, 8.0);
			for (int c = 0; c < 3; c++)
				verts[i].n[c] = verts[i].n[c] * (1.0 - mask) + ideal[c] * mask;
			v3_unit(verts[i].n);
		}
	}

	/* Write displaced positions back & Gram-Schmidt re-orthogonalize TBN */
	for (uint32_t i = 0; i < vcount; i++)
	{
		uint32_t pi = ix[i];
		double cross_orig[3], cross_new[3], tv[3], bv[3];
		verts[i].p[0] = dst[pi * 3u + 0u];
		verts[i].p[1] = dst[pi * 3u + 1u];
		verts[i].p[2] = dst[pi * 3u + 2u];

		v3_cross(&orig_vn[i * 3u], verts[i].t, cross_orig);
		double orig_hand = (v3_dot(cross_orig, verts[i].b) < 0.0) ? -1.0 : 1.0;
		double dot_nt = v3_dot(verts[i].n, verts[i].t);
		tv[0] = verts[i].t[0] - verts[i].n[0] * dot_nt;
		tv[1] = verts[i].t[1] - verts[i].n[1] * dot_nt;
		tv[2] = verts[i].t[2] - verts[i].n[2] * dot_nt;
		if (v3_len(tv) <= 1e-6)
		{
			double ref[3] = { (fabs(verts[i].n[0]) < 0.9) ? 1.0 : 0.0, (fabs(verts[i].n[0]) < 0.9) ? 0.0 : 1.0, 0.0 };
			v3_cross(verts[i].n, ref, tv);
		}
		v3_unit(tv);
		v3_cross(verts[i].n, tv, cross_new);
		bv[0] = cross_new[0] * orig_hand;
		bv[1] = cross_new[1] * orig_hand;
		bv[2] = cross_new[2] * orig_hand;
		v3_unit(bv);
		verts[i].t[0] = tv[0]; verts[i].t[1] = tv[1]; verts[i].t[2] = tv[2];
		verts[i].b[0] = bv[0]; verts[i].b[1] = bv[1]; verts[i].b[2] = bv[2];
	}

	/* Compute study face IDs (tags + 30; helmet head faces above z=601 -> 0) */
	for (uint32_t fi = 0; fi < tcount; fi++)
	{
		uint32_t i0 = faces[fi * 3u + 0u];
		uint32_t i1 = faces[fi * 3u + 1u];
		uint32_t i2 = faces[fi * 3u + 2u];
		double zavg = (verts[i0].p[2] + verts[i1].p[2] + verts[i2].p[2]) / 3.0;
		ids[fi] = (uint8_t)(tags[fi] + 30u);
		if (rtm_vert_bone_weight(&verts[i0], 12) > 0.9999 &&
			rtm_vert_bone_weight(&verts[i1], 12) > 0.9999 &&
			rtm_vert_bone_weight(&verts[i2], 12) > 0.9999 &&
			zavg > 601.0)
		{
			ids[fi] = 0u;
		}
	}

	out->verts = verts;
	out->vcount = vcount;
	out->faces = faces;
	out->source_faces = source_faces;
	out->tags = tags;
	out->ids = ids;
	out->tcount = tcount;
	out->min_area_ratio = min_ratio;
	out->displaced_positions = displaced_positions;

	verts = NULL; faces = NULL; source_faces = NULL; tags = NULL; ids = NULL;
	ok = 1;

cleanup:
	free(n1); free(n0); free(orig_vn); free(posed_pos);
	free(sel_buf); free(waist_sel); free(skin_dist); free(fixed);
	free(delta); free(dst); free(ff); free(pos); free(ix);
	free(ids); free(tags); free(source_faces); free(faces); free(verts);
	if (own_src) { free(src_tags); free(src_faces); free(src_verts); }
	return ok;
}

/* ---------- dynamic FP32 attachment accumulator (32-bit indices, zero 65535 cap) ---------- */

struct chief_ab
{
	float    *pos;
	float    *nrm;
	float    *uv;
	uint16_t *nodes2;
	float    *weights2;
	uint32_t *tris;
	uint32_t  vcount, vcap;
	uint32_t  tcount, tcap;
	int       failed;
};

static void chief_ab_free(struct chief_ab *ab)
{
	if (!ab) return;
	free(ab->pos);
	free(ab->nrm);
	free(ab->uv);
	free(ab->nodes2);
	free(ab->weights2);
	free(ab->tris);
	memset(ab, 0, sizeof(*ab));
}

static int chief_ab_reserve_v(struct chief_ab *ab, uint32_t add)
{
	if (ab->failed) return 0;
	uint32_t need = ab->vcount + add;
	if (need <= ab->vcap) return 1;
	uint32_t cap = ab->vcap ? ab->vcap : 256u;
	while (cap < need) cap <<= 1;
	float    *np = (float *)realloc(ab->pos, (size_t)cap * 3u * sizeof(float));
	float    *nn = (float *)realloc(ab->nrm, (size_t)cap * 3u * sizeof(float));
	float    *nu = (float *)realloc(ab->uv,  (size_t)cap * 2u * sizeof(float));
	uint16_t *n2 = (uint16_t *)realloc(ab->nodes2, (size_t)cap * 2u * sizeof(uint16_t));
	float    *nw = (float *)realloc(ab->weights2, (size_t)cap * 2u * sizeof(float));
	if (np) ab->pos = np;
	if (nn) ab->nrm = nn;
	if (nu) ab->uv = nu;
	if (n2) ab->nodes2 = n2;
	if (nw) ab->weights2 = nw;
	if (!np || !nn || !nu || !n2 || !nw) { ab->failed = 1; return 0; }
	ab->vcap = cap;
	return 1;
}

static int chief_ab_reserve_t(struct chief_ab *ab, uint32_t add)
{
	if (ab->failed) return 0;
	uint32_t need = ab->tcount + add;
	if (need <= ab->tcap) return 1;
	uint32_t cap = ab->tcap ? ab->tcap : 256u;
	while (cap < need) cap <<= 1;
	uint32_t *nt = (uint32_t *)realloc(ab->tris, (size_t)cap * 3u * sizeof(uint32_t));
	if (!nt) { ab->failed = 1; return 0; }
	ab->tris = nt;
	ab->tcap = cap;
	return 1;
}

static uint32_t chief_ab_add_vert(
	struct chief_ab *ab,
	const double p_mm[3],
	const double n_in[3],
	int material_id,
	int16_t n0, double w0, int16_t n1, double w1)
{
	if (!chief_ab_reserve_v(ab, 1u))
		return UINT32_MAX;
	double n[3] = { n_in[0], n_in[1], n_in[2] };
	v3_unit(n);
	float u = 0.0f, v = 0.0f;
	rt_chief_material_uv(material_id, &u, &v);
	uint32_t vi = ab->vcount++;
	ab->pos[vi * 3u + 0u] = (float)(p_mm[0] * 0.001);
	ab->pos[vi * 3u + 1u] = (float)(p_mm[1] * 0.001);
	ab->pos[vi * 3u + 2u] = (float)(p_mm[2] * 0.001);
	ab->nrm[vi * 3u + 0u] = (float)n[0];
	ab->nrm[vi * 3u + 1u] = (float)n[1];
	ab->nrm[vi * 3u + 2u] = (float)n[2];
	ab->uv[vi * 2u + 0u] = u;
	ab->uv[vi * 2u + 1u] = v;
	ab->nodes2[vi * 2u + 0u] = (uint16_t)n0;
	ab->nodes2[vi * 2u + 1u] = (uint16_t)((n1 >= 0) ? n1 : n0);
	ab->weights2[vi * 2u + 0u] = (float)w0;
	ab->weights2[vi * 2u + 1u] = (n1 >= 0) ? (float)w1 : 0.0f;
	return vi;
}

static void chief_ab_add_tri(struct chief_ab *ab, uint32_t i0, uint32_t i1, uint32_t i2)
{
	if (ab->failed || i0 == UINT32_MAX || i1 == UINT32_MAX || i2 == UINT32_MAX)
		return;
	if (!chief_ab_reserve_t(ab, 1u))
		return;
	uint32_t ti = ab->tcount++;
	ab->tris[ti * 3u + 0u] = i0;
	ab->tris[ti * 3u + 1u] = i1;
	ab->tris[ti * 3u + 2u] = i2;
}

static int chief_ab_append_to(struct chief_ab *ab, struct rt_refine_mesh *dst, uint16_t mat_id, uint32_t *out_tris)
{
	if (ab->failed || ab->vcount < 3u || !ab->tcount)
	{
		chief_ab_free(ab);
		return 0;
	}
	struct rt_refine_part_desc pd;
	memset(&pd, 0, sizeof(pd));
	pd.pos = ab->pos;
	pd.nrm = ab->nrm;
	pd.uv  = ab->uv;
	pd.nodes2 = ab->nodes2;
	pd.weights2 = ab->weights2;
	pd.tris = ab->tris;
	pd.vcount = ab->vcount;
	pd.tcount = ab->tcount;
	pd.material_id = mat_id;
	pd.winding_mode = RT_REFINE_WINDING_CW;
	int ok = rt_mesh_append_part(dst, &pd);
	if (ok && out_tris)
		*out_tris = ab->tcount;
	chief_ab_free(ab);
	return ok;
}

/* ---------- 1. Visor optical subdivision (parts.py) ---------- */

static int chief_append_visor(
	const struct chief_build_ctx *ctx,
	const struct rt_chief_source *src,
	int tier,
	uint16_t visor_mat,
	struct rt_refine_mesh *dst,
	uint32_t *out_tris,
	uint32_t *out_verts)
{
	const struct rt_chief_part_fp32 *snap = (tier == RT_CHIEF_TIER_FAR) ? &src->geo2_visor : &src->geo0_visor;
	if (!snap || !snap->pos || !snap->nrm || !snap->uv || !snap->tris || snap->vcount < 3u || !snap->tcount)
		return 0;

	/* Tiers 2 & 3 keep retail visor directly with canonical skinning & Halo CW outward winding */
	if (tier >= 2)
	{
		uint16_t *n2 = (uint16_t *)malloc((size_t)snap->vcount * 2u * sizeof(uint16_t));
		float    *w2 = (float *)malloc((size_t)snap->vcount * 2u * sizeof(float));
		if (!n2 || !w2) { free(n2); free(w2); return 0; }
		for (uint32_t i = 0; i < snap->vcount; i++)
		{
			int16_t cn0, cn1;
			double cw0, cw1;
			rtm_skin_canonicalize((int16_t)snap->nodes2[i * 2u + 0u], (double)snap->weights2[i * 2u + 0u],
				(int16_t)snap->nodes2[i * 2u + 1u], (double)snap->weights2[i * 2u + 1u],
				&cn0, &cw0, &cn1, &cw1);
			n2[i * 2u + 0u] = (uint16_t)cn0;
			n2[i * 2u + 1u] = (uint16_t)((cn1 >= 0) ? cn1 : cn0);
			w2[i * 2u + 0u] = (float)cw0;
			w2[i * 2u + 1u] = (cn1 >= 0) ? (float)cw1 : 0.0f;
		}
		struct rt_refine_part_desc pd;
		memset(&pd, 0, sizeof(pd));
		pd.pos = snap->pos;
		pd.nrm = snap->nrm;
		pd.tan = snap->tan;
		pd.bin = snap->bin;
		pd.uv  = snap->uv;
		pd.nodes2 = n2;
		pd.weights2 = w2;
		pd.tris = snap->tris;
		pd.vcount = snap->vcount;
		pd.tcount = snap->tcount;
		pd.material_id = visor_mat;
		pd.winding_mode = RT_REFINE_WINDING_CW;
		int ok = rt_mesh_append_part(dst, &pd);
		free(n2); free(w2);
		if (ok)
		{
			if (out_tris)  *out_tris  = snap->tcount;
			if (out_verts) *out_verts = snap->vcount;
		}
		return ok;
	}

	/* Tiers 0 & 1: 1x uniform subdivision in optical (t, z) coordinates */
	uint64_t ecap = 64u;
	while (ecap < (uint64_t)snap->tcount * 6u) ecap <<= 1;
	uint64_t emask = ecap - 1u;
	struct rtm_edge_slot *etbl = (struct rtm_edge_slot *)calloc((size_t)ecap, sizeof(*etbl));
	uint32_t *edge_mid = (uint32_t *)malloc((size_t)snap->tcount * 3u * sizeof(uint32_t));
	if (!etbl || !edge_mid) { free(etbl); free(edge_mid); return 0; }

	uint32_t n_new = 0u;
	for (uint32_t fi = 0; fi < snap->tcount; fi++)
	{
		for (uint32_t e = 0; e < 3u; e++)
		{
			uint32_t a = snap->tris[fi * 3u + e];
			uint32_t b = snap->tris[fi * 3u + ((e + 1u) % 3u)];
			int is_new = 0;
			uint64_t slot = rtm_edge_find_or_insert(etbl, emask, a, b, &is_new);
			if (is_new)
			{
				etbl[slot].count = 1u;
				etbl[slot].mid_vert = snap->vcount + n_new;
				n_new++;
			}
			edge_mid[fi * 3u + e] = etbl[slot].mid_vert;
		}
	}

	uint32_t vcount = snap->vcount + n_new;
	uint32_t tcount = snap->tcount * 4u;
	double   *tz   = (double *)malloc((size_t)vcount * 2u * sizeof(double));
	double   *uvd  = (double *)malloc((size_t)vcount * 2u * sizeof(double));
	float    *pos  = (float *)malloc((size_t)vcount * 3u * sizeof(float));
	float    *nrm  = (float *)malloc((size_t)vcount * 3u * sizeof(float));
	float    *uvf  = (float *)malloc((size_t)vcount * 2u * sizeof(float));
	uint16_t *n2   = (uint16_t *)malloc((size_t)vcount * 2u * sizeof(uint16_t));
	float    *w2   = (float *)malloc((size_t)vcount * 2u * sizeof(float));
	uint32_t *tris = (uint32_t *)malloc((size_t)tcount * 3u * sizeof(uint32_t));
	if (!tz || !uvd || !pos || !nrm || !uvf || !n2 || !w2 || !tris)
	{
		free(tz); free(uvd); free(pos); free(nrm); free(uvf); free(n2); free(w2); free(tris);
		free(etbl); free(edge_mid);
		return 0;
	}

	for (uint32_t i = 0; i < snap->vcount; i++)
	{
		double x = (double)snap->pos[i * 3u + 0u] * 1000.0;
		double y = (double)snap->pos[i * 3u + 1u] * 1000.0;
		double z = (double)snap->pos[i * 3u + 2u] * 1000.0;
		tz[i * 2u + 0u] = atan2(y, x);
		tz[i * 2u + 1u] = (z - 654.0) / 20.0;
		uvd[i * 2u + 0u] = (double)snap->uv[i * 2u + 0u];
		uvd[i * 2u + 1u] = (double)snap->uv[i * 2u + 1u];
		int16_t cn0, cn1; double cw0, cw1;
		rtm_skin_canonicalize((int16_t)snap->nodes2[i * 2u + 0u], (double)snap->weights2[i * 2u + 0u],
			(int16_t)snap->nodes2[i * 2u + 1u], (double)snap->weights2[i * 2u + 1u],
			&cn0, &cw0, &cn1, &cw1);
		n2[i * 2u + 0u] = (uint16_t)cn0;
		n2[i * 2u + 1u] = (uint16_t)((cn1 >= 0) ? cn1 : cn0);
		w2[i * 2u + 0u] = (float)cw0;
		w2[i * 2u + 1u] = (cn1 >= 0) ? (float)cw1 : 0.0f;
	}
	for (uint64_t i = 0; i < ecap; i++)
	{
		if (etbl[i].count > 0u)
		{
			uint32_t a = etbl[i].lo, b = etbl[i].hi, mv = etbl[i].mid_vert;
			tz[mv * 2u + 0u]  = 0.5 * (tz[a * 2u + 0u] + tz[b * 2u + 0u]);
			tz[mv * 2u + 1u]  = 0.5 * (tz[a * 2u + 1u] + tz[b * 2u + 1u]);
			uvd[mv * 2u + 0u] = 0.5 * (uvd[a * 2u + 0u] + uvd[b * 2u + 0u]);
			uvd[mv * 2u + 1u] = 0.5 * (uvd[a * 2u + 1u] + uvd[b * 2u + 1u]);
			n2[mv * 2u + 0u] = 12u; n2[mv * 2u + 1u] = 12u;
			w2[mv * 2u + 0u] = 1.0f; w2[mv * 2u + 1u] = 0.0f;
		}
	}
	for (uint32_t i = 0; i < vcount; i++)
	{
		double t = tz[i * 2u + 0u], z = tz[i * 2u + 1u];
		double p[3], pt_p[3], pt_m[3], pz_p[3], pz_m[3], dt[3], dz[3], n[3];
		chief_visor_skin(ctx->visor_coeff, t, z, p);
		chief_visor_skin(ctx->visor_coeff, t + 1e-4, z, pt_p);
		chief_visor_skin(ctx->visor_coeff, t - 1e-4, z, pt_m);
		chief_visor_skin(ctx->visor_coeff, t, z + 1e-4, pz_p);
		chief_visor_skin(ctx->visor_coeff, t, z - 1e-4, pz_m);
		v3_sub(pt_p, pt_m, dt);
		v3_sub(pz_p, pz_m, dz);
		v3_cross(dt, dz, n);
		v3_unit(n);
		pos[i * 3u + 0u] = (float)(p[0] * 0.001);
		pos[i * 3u + 1u] = (float)(p[1] * 0.001);
		pos[i * 3u + 2u] = (float)(p[2] * 0.001);
		nrm[i * 3u + 0u] = (float)n[0];
		nrm[i * 3u + 1u] = (float)n[1];
		nrm[i * 3u + 2u] = (float)n[2];
		uvf[i * 2u + 0u] = (float)uvd[i * 2u + 0u];
		uvf[i * 2u + 1u] = (float)uvd[i * 2u + 1u];
	}
	for (uint32_t fi = 0; fi < snap->tcount; fi++)
	{
		uint32_t a  = snap->tris[fi * 3u + 0u];
		uint32_t b  = snap->tris[fi * 3u + 1u];
		uint32_t c  = snap->tris[fi * 3u + 2u];
		uint32_t ab = edge_mid[fi * 3u + 0u];
		uint32_t bc = edge_mid[fi * 3u + 1u];
		uint32_t ca = edge_mid[fi * 3u + 2u];
		uint32_t base = fi * 4u;
		tris[(base + 0u) * 3u + 0u] = a;  tris[(base + 0u) * 3u + 1u] = ab; tris[(base + 0u) * 3u + 2u] = ca;
		tris[(base + 1u) * 3u + 0u] = ab; tris[(base + 1u) * 3u + 1u] = b;  tris[(base + 1u) * 3u + 2u] = bc;
		tris[(base + 2u) * 3u + 0u] = ca; tris[(base + 2u) * 3u + 1u] = bc; tris[(base + 2u) * 3u + 2u] = c;
		tris[(base + 3u) * 3u + 0u] = ab; tris[(base + 3u) * 3u + 1u] = bc; tris[(base + 3u) * 3u + 2u] = ca;
	}

	struct rt_refine_part_desc pd;
	memset(&pd, 0, sizeof(pd));
	pd.pos = pos; pd.nrm = nrm; pd.uv = uvf;
	pd.nodes2 = n2; pd.weights2 = w2;
	pd.tris = tris; pd.vcount = vcount; pd.tcount = tcount;
	pd.material_id = visor_mat;
	pd.winding_mode = RT_REFINE_WINDING_CW;
	int ok = rt_mesh_append_part(dst, &pd);

	free(tz); free(uvd); free(pos); free(nrm); free(uvf); free(n2); free(w2); free(tris);
	free(etbl); free(edge_mid);
	if (ok)
	{
		if (out_tris)  *out_tris  = tcount;
		if (out_verts) *out_verts = vcount;
	}
	return ok;
}

/* ---------- 2. Visor surround seal() ---------- */

static double chief_pchip_eval(const double *xk, const double *yk, int n, double x)
{
	double h[16], delta[16], d[16];
	for (int i = 0; i < n - 1; i++)
	{
		h[i] = xk[i + 1] - xk[i];
		delta[i] = (yk[i + 1] - yk[i]) / h[i];
	}
	for (int i = 1; i < n - 1; i++)
	{
		if (delta[i - 1] * delta[i] <= 0.0) d[i] = 0.0;
		else
		{
			double w1 = 2.0 * h[i] + h[i - 1];
			double w2 = h[i] + 2.0 * h[i - 1];
			d[i] = (w1 + w2) / (w1 / delta[i - 1] + w2 / delta[i]);
		}
	}
	{
		double d0 = ((2.0 * h[0] + h[1]) * delta[0] - h[0] * delta[1]) / (h[0] + h[1]);
		if (rtm_sign(d0) != rtm_sign(delta[0])) d0 = 0.0;
		else if (rtm_sign(delta[0]) != rtm_sign(delta[1]) && fabs(d0) > fabs(3.0 * delta[0])) d0 = 3.0 * delta[0];
		d[0] = d0;
	}
	{
		int m = n - 1;
		double dm = ((2.0 * h[m - 1] + h[m - 2]) * delta[m - 1] - h[m - 1] * delta[m - 2]) / (h[m - 1] + h[m - 2]);
		if (rtm_sign(dm) != rtm_sign(delta[m - 1])) dm = 0.0;
		else if (rtm_sign(delta[m - 1]) != rtm_sign(delta[m - 2]) && fabs(dm) > fabs(3.0 * delta[m - 1])) dm = 3.0 * delta[m - 1];
		d[m] = dm;
	}
	int seg = 0;
	for (int i = 0; i < n - 2; i++)
		if (x >= xk[i + 1]) seg = i + 1;
	double t = (x - xk[seg]) / h[seg];
	double t2 = t * t, t3 = t2 * t;
	return (2.0 * t3 - 3.0 * t2 + 1.0) * yk[seg]
	     + (t3 - 2.0 * t2 + t) * h[seg] * d[seg]
	     + (-2.0 * t3 + 3.0 * t2) * yk[seg + 1]
	     + (t3 - t2) * h[seg] * d[seg + 1];
}

static void chief_dp_split_rings(const double rings[12][801][3], int i, int j, double tol, uint8_t keep[801])
{
	double best_err = 0.0;
	int best_k = i;
	double inv_span = 1.0 / (double)(j - i);
	for (int k = i; k <= j; k++)
	{
		double a = (double)(k - i) * inv_span;
		double max_r_err = 0.0;
		for (int r = 0; r < 12; r++)
		{
			double lx = (1.0 - a) * rings[r][i][0] + a * rings[r][j][0] - rings[r][k][0];
			double ly = (1.0 - a) * rings[r][i][1] + a * rings[r][j][1] - rings[r][k][1];
			double lz = (1.0 - a) * rings[r][i][2] + a * rings[r][j][2] - rings[r][k][2];
			double err = sqrt(lx * lx + ly * ly + lz * lz);
			if (err > max_r_err) max_r_err = err;
		}
		if (max_r_err > best_err) { best_err = max_r_err; best_k = k; }
	}
	if (best_err > tol && best_k > i && best_k < j)
	{
		keep[best_k] = 1u;
		chief_dp_split_rings(rings, i, best_k, tol, keep);
		chief_dp_split_rings(rings, best_k, j, tol, keep);
	}
}

static int chief_append_seal(
	const struct chief_build_ctx *ctx,
	const struct chief_shell_d *body,
	int tier,
	uint16_t armor_mat,
	struct rt_refine_mesh *dst,
	uint32_t *out_tris)
{
	static const double seed_x[11] = { 0.0, 0.24, 0.48, 0.72, 0.88, 0.94, 0.98, 1.2, 1.33, 1.44, 1.5 };
	static const double seed_y[11] = { 635.2, 635.3, 637.0, 640.6, 644.1, 649.3, 653.4, 655.2, 654.0, 654.7, 656.7 };
	static const double temple_pts[5][2] = {
		{ 1.524 * 44.0, 657.7 }, { 1.540 * 44.0, 659.5 }, { 1.537 * 44.0, 661.9 },
		{ 1.505 * 44.0, 666.2 }, { 1.460 * 44.0, 672.8 }
	};
	static const double section[12][2] = {
		{ -0.51, -0.44 }, { -0.16, 0.46 }, { -0.035, 0.64 }, { 0.09, 0.71 },
		{  0.22,  0.63 }, {  0.29, 0.45 }, {  0.32, 0.23 }, { 0.39, 0.22 },
		{  0.49,  0.30 }, {  0.62, 0.27 }, {  0.73, 0.16 }, { 0.81, -0.32 }
	};
	static const int rows_t0[8] = { 0, 1, 3, 5, 6, 8, 10, 11 };
	static const int rows_t1[7] = { 0, 1, 3, 5, 6, 10, 11 };

	int64_t shell_count = 0;
	for (uint32_t fi = 0; fi < body->tcount; fi++)
		if (body->ids[fi] == 0u) shell_count++;
	if (shell_count <= 0) return 0;

	double *shell_tris = (double *)malloc((size_t)shell_count * 9u * sizeof(double));
	double *shell_centers = (double *)malloc((size_t)shell_count * 3u * sizeof(double));
	double (*rings)[801][3] = (double (*)[801][3])malloc(12u * 801u * 3u * sizeof(double));
	struct rtm_kdtree kd;
	struct chief_ab ab;
	memset(&kd, 0, sizeof(kd));
	memset(&ab, 0, sizeof(ab));
	int ok = 0;

	if (!shell_tris || !shell_centers || !rings) goto cleanup;

	{
		int64_t si = 0;
		for (uint32_t fi = 0; fi < body->tcount; fi++)
		{
			if (body->ids[fi] != 0u) continue;
			const double *p0 = body->verts[body->faces[fi * 3u + 0u]].p;
			const double *p1 = body->verts[body->faces[fi * 3u + 1u]].p;
			const double *p2 = body->verts[body->faces[fi * 3u + 2u]].p;
			for (int k = 0; k < 3; k++)
			{
				shell_tris[si * 9 + 0 + k] = p0[k];
				shell_tris[si * 9 + 3 + k] = p1[k];
				shell_tris[si * 9 + 6 + k] = p2[k];
				shell_centers[si * 3 + k] = (p0[k] + p1[k] + p2[k]) / 3.0;
			}
			si++;
		}
	}
	if (!rtm_kdtree_build(&kd, shell_centers, shell_count, 3)) goto cleanup;

	double arc[613][2], arc_u[613], raw_curve[801][2], curve[801][2], tangent[801][2], width[801], temple[801];
	for (int i = 0; i < 302; i++)
	{
		double ang = (double)i * 0.005;
		double seed = chief_pchip_eval(seed_x, seed_y, 11, ang);
		double lo = seed - 1.6, hi = seed + 1.6;
		double ray_a[3] = { cos(ang), sin(ang), 0.0 };
		for (int it = 0; it < 10; it++)
		{
			double mid = 0.5 * (lo + hi);
			double o[3];
			int64_t sel[128]; double d2s[128];
			chief_visor_skin(ctx->visor_coeff, ang, (mid - 654.0) / 20.0, o);
			int got = rtm_kdtree_knn(&kd, o, 128, sel, d2s);
			double max_dz = -10.0;
			for (int si = 0; si < got; si++)
			{
				const double *tri = &shell_tris[sel[si] * 9];
				double e[3], f[3], ef[3], t_v[3], fa[3], ae[3];
				v3_sub(&tri[3], &tri[0], e);
				v3_sub(&tri[6], &tri[0], f);
				v3_cross(e, f, ef);
				double det = v3_dot(ef, ray_a);
				v3_sub(o, &tri[0], t_v);
				v3_cross(f, ray_a, fa);
				v3_cross(ray_a, e, ae);
				double dx = v3_dot(t_v, fa) / (det + 1e-20);
				double dy = v3_dot(t_v, ae) / (det + 1e-20);
				double dz = -v3_dot(t_v, ef) / (det + 1e-20);
				if (dx >= -1e-4 && dy >= -1e-4 && dx + dy <= 1.00001 && fabs(dz) < 11.0 && dz > max_dz)
					max_dz = dz;
			}
			if (max_dz > 0.0) lo = mid; else hi = mid;
		}
		arc[306 + i][0] = ang * 44.0;
		arc[306 + i][1] = 0.5 * (lo + hi);
	}
	for (int i = 0; i < 5; i++) { arc[608 + i][0] = temple_pts[i][0]; arc[608 + i][1] = temple_pts[i][1]; }
	for (int i = 0; i < 306; i++) { arc[i][0] = -arc[612 - i][0]; arc[i][1] = arc[612 - i][1]; }

	arc_u[0] = 0.0;
	for (int i = 1; i < 613; i++)
		arc_u[i] = arc_u[i - 1] + rtm_hypot(arc[i][0] - arc[i - 1][0], arc[i][1] - arc[i - 1][1]);
	{
		double u_max = arc_u[612];
		int seg = 0;
		for (int i = 0; i < 801; i++)
		{
			double s = u_max * ((double)i / 800.0);
			while (seg < 611 && arc_u[seg + 1] < s) seg++;
			double t = (arc_u[seg + 1] > arc_u[seg]) ? (s - arc_u[seg]) / (arc_u[seg + 1] - arc_u[seg]) : 0.0;
			raw_curve[i][0] = arc[seg][0] + t * (arc[seg + 1][0] - arc[seg][0]);
			raw_curve[i][1] = arc[seg][1] + t * (arc[seg + 1][1] - arc[seg][1]);
		}
	}
	{
		double kern[19], ksum = 0.0;
		for (int r = -9; r <= 9; r++) { kern[r + 9] = exp(-0.5 * ((double)r / 2.35) * ((double)r / 2.35)); ksum += kern[r + 9]; }
		for (int r = 0; r < 19; r++) kern[r] /= ksum;
		for (int i = 0; i < 801; i++)
		{
			double sx = 0.0, sy = 0.0;
			for (int r = -9; r <= 9; r++)
			{
				int idx = i + r;
				if (idx < 0) idx = 0;
				if (idx > 800) idx = 800;
				sx += kern[r + 9] * raw_curve[idx][0];
				sy += kern[r + 9] * raw_curve[idx][1];
			}
			curve[i][0] = sx; curve[i][1] = sy;
		}
	}
	{
		double ds = arc_u[612] / 800.0;
		for (int i = 0; i < 801; i++)
		{
			double gx = (i == 0) ? (curve[1][0] - curve[0][0]) : (i == 800 ? (curve[800][0] - curve[799][0]) : 0.5 * (curve[i + 1][0] - curve[i - 1][0]));
			double gy = (i == 0) ? (curve[1][1] - curve[0][1]) : (i == 800 ? (curve[800][1] - curve[799][1]) : 0.5 * (curve[i + 1][1] - curve[i - 1][1]));
			double gl = rtm_max(1e-14, rtm_hypot(gx, gy));
			tangent[i][0] = gx / gl; tangent[i][1] = gy / gl;
			temple[i] = rtm_smooth((curve[i][1] - 654.9) / 7.0);
		}
		for (int i = 0; i < 801; i++)
		{
			double tx = (i == 0) ? (tangent[1][0] - tangent[0][0]) : (i == 800 ? (tangent[800][0] - tangent[799][0]) : 0.5 * (tangent[i + 1][0] - tangent[i - 1][0]));
			double ty = (i == 0) ? (tangent[1][1] - tangent[0][1]) : (i == 800 ? (tangent[800][1] - tangent[799][1]) : 0.5 * (tangent[i + 1][1] - tangent[i - 1][1]));
			double turn = rtm_hypot(tx, ty) / ds;
			width[i] = rtm_min(1.0, 0.76 / rtm_max(turn, 1e-6)) * (1.0 - 0.44 * temple[i]);
		}
		for (int j = 0; j < 12; j++)
		{
			double w_s = section[j][0], h_s = section[j][1];
			for (int i = 0; i < 801; i++)
			{
				double tt = (curve[i][0] - tangent[i][1] * w_s * width[i]) / 44.0;
				double zz = ((curve[i][1] + tangent[i][0] * w_s * width[i]) - 654.0) / 20.0;
				double pt_p[3], pt_m[3], pz_p[3], pz_m[3], dt[3], dz[3], n[3], p[3];
				double h_eff = h_s * (1.0 - 0.33 * temple[i]);
				chief_visor_skin(ctx->visor_coeff, tt + 1e-3, zz, pt_p);
				chief_visor_skin(ctx->visor_coeff, tt - 1e-3, zz, pt_m);
				chief_visor_skin(ctx->visor_coeff, tt, zz + 1e-3, pz_p);
				chief_visor_skin(ctx->visor_coeff, tt, zz - 1e-3, pz_m);
				v3_sub(pt_p, pt_m, dt); v3_sub(pz_p, pz_m, dz);
				v3_cross(dt, dz, n); v3_unit(n);
				chief_visor_skin(ctx->visor_coeff, tt, zz, p);
				rings[j][i][0] = p[0] + n[0] * h_eff;
				rings[j][i][1] = p[1] + n[1] * h_eff;
				rings[j][i][2] = p[2] + n[2] * h_eff;
			}
		}
	}

	uint8_t keep[801];
	int ix[801], nix = 0;
	const int *rows = (tier == 0) ? rows_t0 : rows_t1;
	int nrows = (tier == 0) ? 8 : 7;
	double tol = (tier == 0) ? 0.12 : 0.26;

	memset(keep, 0, sizeof(keep));
	keep[0] = 1u; keep[400] = 1u; keep[800] = 1u;
	chief_dp_split_rings((const double (*)[801][3])rings, 0, 400, tol, keep);
	chief_dp_split_rings((const double (*)[801][3])rings, 400, 800, tol, keep);
	for (int i = 0; i < 801; i++)
		if (keep[i]) ix[nix++] = i;

	{
		static const int bands[2][3] = { { 0, 5, 80 }, { 5, 11, 81 } };
		for (int bi = 0; bi < 2; bi++)
		{
			int first = bands[bi][0], end = bands[bi][1], mat_id = bands[bi][2];
			int nr = end - first + 1;
			double (*band_n)[801][3] = (double (*)[801][3])malloc((size_t)nr * 801u * 3u * sizeof(double));
			if (!band_n) goto cleanup;
			for (int r = 0; r < nr; r++)
			{
				for (int c = 0; c < 801; c++)
				{
					double g1[3], g0[3], n[3];
					int cm = c > 0 ? c - 1 : 0, cp = c < 800 ? c + 1 : 800;
					double sc1 = (c == 0 || c == 800) ? 1.0 : 0.5;
					int rm = r > 0 ? r - 1 : 0, rp = r < nr - 1 ? r + 1 : nr - 1;
					double sc0 = (r == 0 || r == nr - 1) ? 1.0 : 0.5;
					for (int k = 0; k < 3; k++)
					{
						g1[k] = (rings[first + r][cp][k] - rings[first + r][cm][k]) * sc1;
						g0[k] = (rings[first + rp][c][k] - rings[first + rm][c][k]) * sc0;
					}
					v3_cross(g1, g0, n); v3_unit(n);
					band_n[r][c][0] = n[0]; band_n[r][c][1] = n[1]; band_n[r][c][2] = n[2];
				}
			}
			double sign_flip = (band_n[0][400][0] < 0.0) ? -1.0 : 1.0;
			int keys[8], nkeys = 0;
			for (int r = 0; r < nrows; r++)
				if (rows[r] >= first && rows[r] <= end) keys[nkeys++] = rows[r];

			uint32_t base_v = ab.vcount;
			for (int r = 0; r < nkeys; r++)
			{
				int rk = keys[r];
				for (int c = 0; c < nix; c++)
				{
					int ic = ix[c];
					double n[3] = {
						band_n[rk - first][ic][0] * sign_flip,
						band_n[rk - first][ic][1] * sign_flip,
						band_n[rk - first][ic][2] * sign_flip
					};
					chief_ab_add_vert(&ab, rings[rk][ic], n, mat_id, 12, 1.0, -1, 0.0);
				}
			}
			for (int r = 0; r < nkeys - 1; r++)
			{
				for (int c = 0; c < nix - 1; c++)
				{
					uint32_t a0 = base_v + (uint32_t)(r * nix + c);
					uint32_t b0 = a0 + 1u;
					uint32_t a1 = a0 + (uint32_t)nix;
					uint32_t b1 = b0 + (uint32_t)nix;
					chief_ab_add_tri(&ab, a0, b0, a1);
					chief_ab_add_tri(&ab, a1, b0, b1);
				}
			}
			free(band_n);
		}
	}
	{
		static const int ends[2][2] = { { 0, 1 }, { 800, 799 } };
		for (int ei = 0; ei < 2; ei++)
		{
			int e_idx = ends[ei][0], adj_idx = ends[ei][1];
			uint32_t base_v = ab.vcount;
			for (int r = 0; r < nrows; r++)
			{
				double n[3];
				v3_sub(rings[rows[r]][e_idx], rings[rows[r]][adj_idx], n);
				v3_unit(n);
				chief_ab_add_vert(&ab, rings[rows[r]][e_idx], n, 81, 12, 1.0, -1, 0.0);
			}
			for (int r = 1; r < nrows - 1; r++)
				chief_ab_add_tri(&ab, base_v, base_v + (uint32_t)r, base_v + (uint32_t)r + 1u);
		}
	}

	ok = chief_ab_append_to(&ab, dst, armor_mat, out_tris);

cleanup:
	rtm_kdtree_free(&kd);
	free(rings);
	free(shell_centers);
	free(shell_tris);
	if (!ok) chief_ab_free(&ab);
	return ok;
}

/* ---------- 3. Helmet face() lamps & chin vents ---------- */

static int chief_append_face(
	const struct chief_build_ctx *ctx,
	int tier,
	uint16_t armor_mat,
	struct rt_refine_mesh *dst,
	uint32_t *out_tris)
{
	static const double lamp_prof[4][2] = { { 3.45, -0.56 }, { 3.36, 0.34 }, { 2.64, 0.43 }, { 2.42, 0.13 } };
	static const int lamp_band_mat[3] = { 2, 19, 17 };
	static const double lamp_h[2] = { 0.276, 0.748 };
	static const double vent_u[8] = { -1.0, -0.8, 0.8, 1.0, 1.0, 0.8, -0.8, -1.0 };
	static const double vent_v[8] = { -0.5, -1.0, -1.0, -0.5, 0.5, 1.0, 1.0, 0.5 };
	static const double vent_prof[4][3] = { { 9.1, 2.63, -1.2 }, { 9.0, 2.63, 0.76 }, { 7.1, 1.5, 1.05 }, { 6.6, 1.26, 0.23 } };
	static const double vent_ys[3] = { -5.25, 0.0, 5.25 };
	static const int vent_band_mat[3] = { 6, 6, 17 };

	if (!ctx->head_unique_valid) return 0;
	struct chief_ab ab;
	memset(&ab, 0, sizeof(ab));

	for (int si = 0; si < 2; si++)
	{
		double side = (si == 0) ? -1.0 : 1.0;
		const double *a = ctx->head_unique_pts[51], *b = ctx->head_unique_pts[53];
		const double *c = ctx->head_unique_pts[55], *d = ctx->head_unique_pts[57];
		double ba[3], da[3], z[3], x[3], y[3], rad[10][3];
		int k_seg = (tier == 0) ? 10 : 6;

		v3_sub(b, a, ba); v3_sub(d, a, da);
		v3_cross(ba, da, z); v3_unit(z);
		if (z[0] < 0.0) { z[0] = -z[0]; z[1] = -z[1]; z[2] = -z[2]; }
		x[0] = ba[0]; x[1] = ba[1]; x[2] = ba[2]; v3_unit(x);
		v3_cross(z, x, y); v3_unit(y);

		for (int j = 0; j < k_seg; j++)
		{
			double ang = (double)j * (2.0 * RT_REFINE_PI / (double)k_seg);
			double ca = cos(ang), sa = sin(ang);
			for (int di = 0; di < 3; di++) rad[j][di] = ca * x[di] + sa * y[di];
		}

		for (int hi = 0; hi < 2; hi++)
		{
			double h = lamp_h[hi], q[3], ring_p[4][10][3], ring_n[4][10][3];
			for (int di = 0; di < 3; di++)
				q[di] = (a[di] * (1.0 - h) + d[di] * h) * 0.477 + (b[di] * (1.0 - h) + c[di] * h) * 0.523;
			for (int r = 0; r < 4; r++)
			{
				for (int j = 0; j < k_seg; j++)
				{
					double nr[3];
					for (int di = 0; di < 3; di++)
						ring_p[r][j][di] = (q[di] + rad[j][di] * lamp_prof[r][0] + z[di] * lamp_prof[r][1]) * ((di == 1) ? side : 1.0);
					if (r == 0) { nr[0] = rad[j][0]; nr[1] = rad[j][1]; nr[2] = rad[j][2]; }
					else if (r == 1) { nr[0] = rad[j][0] + z[0]; nr[1] = rad[j][1] + z[1]; nr[2] = rad[j][2] + z[2]; v3_unit(nr); }
					else if (r == 2) { nr[0] = z[0] - rad[j][0]; nr[1] = z[1] - rad[j][1]; nr[2] = z[2] - rad[j][2]; v3_unit(nr); }
					else { nr[0] = z[0]; nr[1] = z[1]; nr[2] = z[2]; }
					ring_n[r][j][0] = nr[0]; ring_n[r][j][1] = nr[1] * side; ring_n[r][j][2] = nr[2];
				}
			}
			for (int r = 0; r < 3; r++)
			{
				int mat = lamp_band_mat[r];
				uint32_t b0 = ab.vcount;
				for (int j = 0; j < k_seg; j++) chief_ab_add_vert(&ab, ring_p[r][j], ring_n[r][j], mat, 12, 1.0, -1, 0.0);
				uint32_t b1 = ab.vcount;
				for (int j = 0; j < k_seg; j++) chief_ab_add_vert(&ab, ring_p[r + 1][j], ring_n[r + 1][j], mat, 12, 1.0, -1, 0.0);
				for (int j = 0; j < k_seg; j++)
				{
					uint32_t jn = (uint32_t)((j + 1) % k_seg);
					chief_ab_add_tri(&ab, b0 + (uint32_t)j, b0 + jn, b1 + (uint32_t)j);
					chief_ab_add_tri(&ab, b1 + (uint32_t)j, b0 + jn, b1 + jn);
				}
			}
			uint32_t bc = ab.vcount;
			for (int j = 0; j < k_seg; j++) chief_ab_add_vert(&ab, ring_p[3][j], ring_n[3][j], 17, 12, 1.0, -1, 0.0);
			for (int j = 1; j < k_seg - 1; j++) chief_ab_add_tri(&ab, bc, bc + (uint32_t)j, bc + (uint32_t)j + 1u);
		}

		{
			const double *A = ctx->head_unique_pts[91], *B = ctx->head_unique_pts[110];
			const double *C = ctx->head_unique_pts[104], *D = ctx->head_unique_pts[83];
			double X[3], Y[3], Z[3], DA[3], center[3], z_flip[3];
			v3_sub(B, A, X); v3_unit(X);
			v3_sub(D, A, DA);
			v3_cross(X, DA, Z); v3_unit(Z);
			if (Z[0] < 0.0) { Z[0] = -Z[0]; Z[1] = -Z[1]; Z[2] = -Z[2]; }
			v3_cross(Z, X, Y); v3_unit(Y);
			if (Y[2] > 0.0) { Y[0] = -Y[0]; Y[1] = -Y[1]; Y[2] = -Y[2]; }
			for (int di = 0; di < 3; di++) center[di] = 0.25 * (A[di] + B[di] + C[di] + D[di]);
			z_flip[0] = Z[0]; z_flip[1] = Z[1] * side; z_flip[2] = Z[2];

			for (int vi = 0; vi < 3; vi++)
			{
				double vy = vent_ys[vi], q[4][8][3];
				for (int r = 0; r < 4; r++)
				{
					double w = vent_prof[r][0], h = vent_prof[r][1], t = vent_prof[r][2];
					for (int j = 0; j < 8; j++)
					{
						double uu = vent_u[j] * w, vv = vent_v[j] * h + vy;
						double cx = uu * (1.0 - 0.006 * vv) - 0.31 * vv;
						for (int di = 0; di < 3; di++)
							q[r][j][di] = (center[di] + cx * X[di] + vv * Y[di] + t * Z[di]) * ((di == 1) ? side : 1.0);
					}
				}
				for (int r = 0; r < 3; r++)
				{
					int mat = vent_band_mat[r];
					uint32_t b0 = ab.vcount;
					for (int j = 0; j < 8; j++) chief_ab_add_vert(&ab, q[r][j], z_flip, mat, 12, 1.0, -1, 0.0);
					uint32_t b1 = ab.vcount;
					for (int j = 0; j < 8; j++) chief_ab_add_vert(&ab, q[r + 1][j], z_flip, mat, 12, 1.0, -1, 0.0);
					for (int j = 0; j < 8; j++)
					{
						uint32_t jn = (uint32_t)((j + 1) % 8);
						chief_ab_add_tri(&ab, b0 + (uint32_t)j, b0 + jn, b1 + (uint32_t)j);
						chief_ab_add_tri(&ab, b1 + (uint32_t)j, b0 + jn, b1 + jn);
					}
				}
				uint32_t bc = ab.vcount;
				for (int j = 0; j < 8; j++) chief_ab_add_vert(&ab, q[3][j], z_flip, 7, 12, 1.0, -1, 0.0);
				for (int j = 1; j < 7; j++) chief_ab_add_tri(&ab, bc, bc + (uint32_t)j, bc + (uint32_t)j + 1u);
			}
		}
	}
	return chief_ab_append_to(&ab, dst, armor_mat, out_tris);
}

/* ---------- 4. Boot sole tread() ---------- */

static void chief_emit_lug(struct chief_ab *ab, double side, int16_t node,
	double x, double y, double l, double w, double depth)
{
	static const double corners[4][2] = { { -0.5, -0.5 }, { 0.5, -0.5 }, { 0.5, 0.5 }, { -0.5, 0.5 } };
	static const double cap_n[3] = { 0.07, 0.0, -1.0 };
	double shrinks[3] = { 1.0, 1.0, 0.84 };
	double ds[3] = { 2.1, -0.62 * depth, -depth };
	double q[3][4][3], n[3][4][3];

	for (int r = 0; r < 3; r++)
	{
		double mean[3] = { 0.0, 0.0, 0.0 };
		for (int j = 0; j < 4; j++)
		{
			double qx = corners[j][0] * l * shrinks[r] + x;
			double qy = corners[j][1] * w * shrinks[r] + y;
			q[r][j][0] = qx;
			q[r][j][1] = side * (62.0 + qy);
			q[r][j][2] = ds[r] + 0.067 * rtm_max(qx - 7.0, 0.0);
			mean[0] += q[r][j][0]; mean[1] += q[r][j][1]; mean[2] += q[r][j][2];
		}
		mean[0] *= 0.25; mean[1] *= 0.25; mean[2] *= 0.25;
		for (int j = 0; j < 4; j++)
		{
			v3_sub(q[r][j], mean, n[r][j]);
			v3_unit(n[r][j]);
			if (r == 2) { n[r][j][2] = -2.0; v3_unit(n[r][j]); }
		}
	}
	uint32_t base_v = ab->vcount;
	for (int r = 0; r < 3; r++)
		for (int j = 0; j < 4; j++)
			chief_ab_add_vert(ab, q[r][j], n[r][j], 56, node, 1.0, -1, 0.0);
	for (int r = 0; r < 2; r++)
		for (int j = 0; j < 4; j++)
		{
			uint32_t jn = (uint32_t)((j + 1) % 4);
			uint32_t a0 = base_v + (uint32_t)(r * 4 + j);
			uint32_t b0 = base_v + (uint32_t)(r * 4) + jn;
			chief_ab_add_tri(ab, a0, b0, a0 + 4u);
			chief_ab_add_tri(ab, a0 + 4u, b0, b0 + 4u);
		}
	base_v = ab->vcount;
	for (int j = 0; j < 4; j++) chief_ab_add_vert(ab, q[2][j], cap_n, 56, node, 1.0, -1, 0.0);
	chief_ab_add_tri(ab, base_v, base_v + 1u, base_v + 2u);
	chief_ab_add_tri(ab, base_v, base_v + 2u, base_v + 3u);
}

static int chief_append_tread(int tier, uint16_t armor_mat, struct rt_refine_mesh *dst, uint32_t *out_tris)
{
	static const double center_lugs[5][3] = {
		{ -55.0, 14.0, 23.0 }, { -38.5, 14.0, 26.0 }, { 15.0, 12.0, 27.0 },
		{  30.5, 14.0, 27.0 }, {  47.0, 14.0, 23.0 }
	};
	static const double perim_lugs[8][2] = {
		{ -60.0, 16.0 }, { -47.0, 20.0 }, { -33.0, 22.0 }, { 13.0, 22.0 },
		{  26.0, 21.0 }, {  39.0, 19.0 }, {  52.0, 16.0 }, { 61.0, 12.0 }
	};
	struct chief_ab ab;
	memset(&ab, 0, sizeof(ab));
	for (int si = 0; si < 2; si++)
	{
		double side = (si == 0) ? 1.0 : -1.0;
		int16_t node = (si == 0) ? 8 : 11;
		for (int i = 0; i < 5; i++)
			chief_emit_lug(&ab, side, node, center_lugs[i][0], 0.0, center_lugs[i][1], center_lugs[i][2], 2.0);
		if (tier == 0)
		{
			for (int i = 0; i < 8; i++)
			{
				chief_emit_lug(&ab, side, node, perim_lugs[i][0],  perim_lugs[i][1], 8.0, 7.0, 3.0);
				chief_emit_lug(&ab, side, node, perim_lugs[i][0], -perim_lugs[i][1], 8.0, 7.0, 3.0);
			}
			chief_emit_lug(&ab, side, node, -65.0, 0.0, 7.0, 12.0, 3.0);
			chief_emit_lug(&ab, side, node,  63.0, 0.0, 7.0, 12.0, 3.0);
		}
	}
	return chief_ab_append_to(&ab, dst, armor_mat, out_tris);
}

/* ---------- 5. Spline fingers() ---------- */

static void chief_natural_cubic_spline(const double *u, const double *y, int n,
	const double *ts, int nt, double *out)
{
	double h[8], a[8], b[8], c[8], rhs[8], m[8];
	for (int i = 0; i < n - 1; i++) h[i] = u[i + 1] - u[i];
	m[0] = 0.0; m[n - 1] = 0.0;
	if (n > 2)
	{
		int k = n - 2;
		for (int i = 0; i < k; i++)
		{
			a[i] = h[i]; b[i] = 2.0 * (h[i] + h[i + 1]); c[i] = h[i + 1];
			rhs[i] = 6.0 * ((y[i + 2] - y[i + 1]) / h[i + 1] - (y[i + 1] - y[i]) / h[i]);
		}
		for (int i = 1; i < k; i++)
		{
			double f = a[i] / b[i - 1];
			b[i] -= f * c[i - 1];
			rhs[i] -= f * rhs[i - 1];
		}
		m[n - 2] = rhs[k - 1] / b[k - 1];
		for (int i = k - 2; i >= 0; i--)
			m[i + 1] = (rhs[i] - c[i] * m[i + 2]) / b[i];
	}
	for (int j = 0; j < nt; j++)
	{
		double t = ts[j];
		int seg = 0;
		for (int i = 0; i < n - 2; i++) if (t >= u[i + 1]) seg = i + 1;
		double hi = h[seg], dx = t - u[seg];
		double A_c = y[seg];
		double B_c = (y[seg + 1] - y[seg]) / hi - hi * (2.0 * m[seg] + m[seg + 1]) / 6.0;
		double C_c = 0.5 * m[seg];
		double D_c = (m[seg + 1] - m[seg]) / (6.0 * hi);
		out[j] = A_c + dx * (B_c + dx * (C_c + dx * D_c));
	}
}

static void chief_emit_finger(struct chief_ab *ab, const double path[][3], int path_n,
	double r, int16_t node, double side, int tier)
{
	int k_seg = (tier == 0) ? 8 : 5;
	int n_samp = (tier == 0) ? 9 : 6;
	int n_rings = n_samp + 1;
	double u[8], ts[10], coord[8], c[10][3], tang[10][3], width[10];

	u[0] = 0.0;
	for (int i = 1; i < path_n; i++)
	{
		double dx = path[i][0] - path[i - 1][0], dy = path[i][1] - path[i - 1][1], dz = path[i][2] - path[i - 1][2];
		u[i] = u[i - 1] + sqrt(dx * dx + dy * dy + dz * dz);
	}
	for (int i = 0; i < n_samp; i++)
		ts[i] = u[path_n - 1] * ((double)i / (double)(n_samp - 1));
	for (int d = 0; d < 3; d++)
	{
		double out_c[10];
		for (int i = 0; i < path_n; i++) coord[i] = path[i][d];
		chief_natural_cubic_spline(u, coord, path_n, ts, n_samp, out_c);
		for (int i = 0; i < n_samp; i++) c[i][d] = out_c[i];
	}
	for (int i = 0; i < n_samp; i++)
	{
		int im = i > 0 ? i - 1 : 0, ip = i < n_samp - 1 ? i + 1 : n_samp - 1;
		double sc = (i == 0 || i == n_samp - 1) ? 1.0 : 0.5;
		for (int d = 0; d < 3; d++) tang[i][d] = (c[ip][d] - c[im][d]) * sc;
		v3_unit(tang[i]);
	}
	for (int d = 0; d < 3; d++)
	{
		c[n_samp][d] = c[n_samp - 1][d] + r * 0.75 * tang[n_samp - 1][d];
		tang[n_samp][d] = tang[n_samp - 1][d];
	}
	for (int i = 0; i < n_rings; i++) width[i] = 1.0;
	width[n_rings - 1] = 0.66;
	width[n_rings / 2] = 0.91;

	uint32_t base_v = ab->vcount;
	for (int i = 0; i < n_rings; i++)
	{
		double ref_x[3] = { 1.0, 0.0, 0.0 }, B[3], A[3];
		v3_cross(tang[i], ref_x, B); v3_unit(B);
		v3_cross(B, tang[i], A); v3_unit(A);
		for (int j = 0; j < k_seg; j++)
		{
			double ang = (double)j * (2.0 * RT_REFINE_PI / (double)k_seg);
			double ca = cos(ang), sa = sin(ang);
			double nm[3], q[3];
			for (int d = 0; d < 3; d++) { nm[d] = A[d] * ca + B[d] * sa; q[d] = c[i][d] + nm[d] * r * width[i]; }
			if (i == n_rings - 1) { for (int d = 0; d < 3; d++) nm[d] += 1.3 * tang[i][d]; v3_unit(nm); }
			q[1] *= side; nm[1] *= side;
			chief_ab_add_vert(ab, q, nm, 69, node, 1.0, -1, 0.0);
		}
	}
	for (int i = 0; i < n_rings - 1; i++)
		for (int j = 0; j < k_seg; j++)
		{
			uint32_t jn = (uint32_t)((j + 1) % k_seg);
			uint32_t a0 = base_v + (uint32_t)(i * k_seg + j);
			uint32_t b0 = base_v + (uint32_t)(i * k_seg) + jn;
			chief_ab_add_tri(ab, a0, b0, a0 + (uint32_t)k_seg);
			chief_ab_add_tri(ab, a0 + (uint32_t)k_seg, b0, b0 + (uint32_t)k_seg);
		}
	uint32_t tip_base = base_v + (uint32_t)((n_rings - 1) * k_seg);
	for (int j = 1; j < k_seg - 1; j++)
		chief_ab_add_tri(ab, tip_base, tip_base + (uint32_t)j, tip_base + (uint32_t)j + 1u);
}

static int chief_append_digits(int tier, uint16_t armor_mat, struct rt_refine_mesh *dst, uint32_t *out_tris)
{
	static const double finger_xs[4] = { 0.3, 11.75, 23.5, 35.25 };
	static const double thumb_path[5][3] = {
		{ 31.0, 125.0, 329.0 }, { 35.0, 119.0, 326.0 }, { 36.4, 112.0, 323.8 },
		{ 35.0, 106.0, 321.0 }, { 31.0, 102.0, 316.0 }
	};
	struct chief_ab ab;
	memset(&ab, 0, sizeof(ab));
	for (int si = 0; si < 2; si++)
	{
		double side = (si == 0) ? 1.0 : -1.0;
		int16_t node = (si == 0) ? 17 : 18;
		for (int fi = 0; fi < 4; fi++)
		{
			double x = finger_xs[fi], z = 296.7 - (double)fi * 0.88;
			double path[7][3] = {
				{ x,        132.0, 318.0 },
				{ x,        135.0, 310.0 },
				{ x,        133.5, z + 6.0 },
				{ x,        128.0, z + 0.25 },
				{ x + 0.44, 119.0, z - 3.6 },
				{ x + 0.9,  112.0, z - 4.1 },
				{ x + 1.28, 107.7, z - 1.54 }
			};
			chief_emit_finger(&ab, path, 7, 5.88, node, side, tier);
		}
		chief_emit_finger(&ab, thumb_path, 5, 6.2, node, side, tier);
	}
	return chief_ab_append_to(&ab, dst, armor_mat, out_tris);
}

/* ---------- 6. Barycentric UV-projected fittings panels() ---------- */

struct chief_prof_step { double scale; double height; int mat; };

struct chief_panel_proj
{
	const struct chief_shell_d *body;
	uint32_t *choices;
	double   *inv;
	uint32_t  count;
};

static void chief_proj_free(struct chief_panel_proj *pr)
{
	if (!pr) return;
	free(pr->choices);
	free(pr->inv);
	memset(pr, 0, sizeof(*pr));
}

static int chief_proj_init(struct chief_panel_proj *pr, const struct chief_shell_d *body, int tag, int side)
{
	memset(pr, 0, sizeof(*pr));
	pr->body = body;
	pr->choices = (uint32_t *)malloc((size_t)body->tcount * sizeof(uint32_t));
	pr->inv = (double *)malloc((size_t)body->tcount * 9u * sizeof(double));
	if (!pr->choices || !pr->inv) { chief_proj_free(pr); return 0; }

	uint32_t cnt = 0u;
	for (uint32_t fi = 0; fi < body->tcount; fi++)
	{
		if ((int)body->ids[fi] != tag) continue;
		uint32_t i0 = body->faces[fi * 3u + 0u];
		uint32_t i1 = body->faces[fi * 3u + 1u];
		uint32_t i2 = body->faces[fi * 3u + 2u];
		if (side != 0)
		{
			double yavg = (body->verts[i0].p[1] + body->verts[i1].p[1] + body->verts[i2].p[1]) / 3.0;
			if (yavg * (double)side <= 0.0) continue;
		}
		double u0, v0, u1, v1, u2, v2;
		if (tag == 34)
		{
			double xmin = rtm_min(body->verts[i0].p[0], rtm_min(body->verts[i1].p[0], body->verts[i2].p[0]));
			if (xmin <= 34.0) continue;
			u0 = body->verts[i0].p[1]; v0 = -body->verts[i0].p[2];
			u1 = body->verts[i1].p[1]; v1 = -body->verts[i1].p[2];
			u2 = body->verts[i2].p[1]; v2 = -body->verts[i2].p[2];
		}
		else
		{
			u0 = body->verts[i0].uv[0] * 512.0; v0 = body->verts[i0].uv[1] * 512.0;
			u1 = body->verts[i1].uv[0] * 512.0; v1 = body->verts[i1].uv[1] * 512.0;
			u2 = body->verts[i2].uv[0] * 512.0; v2 = body->verts[i2].uv[1] * 512.0;
		}
		double det = u0 * (v1 - v2) - v0 * (u1 - u2) + (u1 * v2 - v1 * u2);
		if (fabs(det) <= 1e-7) continue;
		double *im = &pr->inv[(size_t)cnt * 9u];
		im[0] = (v1 - v2) / det;           im[1] = (v2 - v0) / det;           im[2] = (v0 - v1) / det;
		im[3] = (u2 - u1) / det;           im[4] = (u0 - u2) / det;           im[5] = (u1 - u0) / det;
		im[6] = (u1 * v2 - u2 * v1) / det; im[7] = (u2 * v0 - u0 * v2) / det; im[8] = (u0 * v1 - u1 * v0) / det;
		pr->choices[cnt++] = fi;
	}
	pr->count = cnt;
	return cnt > 0u ? 1 : 0;
}

static int chief_proj_sample(const struct chief_panel_proj *pr, double px, double py, double height,
	double out_xyz[3], double out_nrm[3], int16_t *out_n0, double *out_w0, int16_t *out_n1, double *out_w1)
{
	int64_t best_i = -1;
	double best_min_b = -1e18, best_b0 = 0.0, best_b1 = 0.0, best_b2 = 0.0;
	for (uint32_t i = 0; i < pr->count; i++)
	{
		const double *im = &pr->inv[(size_t)i * 9u];
		double b0 = px * im[0] + py * im[3] + im[6];
		double b1 = px * im[1] + py * im[4] + im[7];
		double b2 = px * im[2] + py * im[5] + im[8];
		double mb = rtm_min(b0, rtm_min(b1, b2));
		if (mb > best_min_b) { best_min_b = mb; best_i = (int64_t)i; best_b0 = b0; best_b1 = b1; best_b2 = b2; }
	}
	if (best_i < 0 || best_min_b < -0.48) return 0;
	uint32_t fi = pr->choices[best_i];
	const struct rt_refine_vert_d *v0 = &pr->body->verts[pr->body->faces[fi * 3u + 0u]];
	const struct rt_refine_vert_d *v1 = &pr->body->verts[pr->body->faces[fi * 3u + 1u]];
	const struct rt_refine_vert_d *v2 = &pr->body->verts[pr->body->faces[fi * 3u + 2u]];
	for (int k = 0; k < 3; k++) out_nrm[k] = best_b0 * v0->n[k] + best_b1 * v1->n[k] + best_b2 * v2->n[k];
	v3_unit(out_nrm);
	for (int k = 0; k < 3; k++) out_xyz[k] = best_b0 * v0->p[k] + best_b1 * v1->p[k] + best_b2 * v2->p[k] + out_nrm[k] * height;
	if (out_n0)
	{
		rtm_skin_bary_top2(v0, v1, v2, rtm_max(best_b0, 0.0), rtm_max(best_b1, 0.0), rtm_max(best_b2, 0.0),
			RT_CHIEF_NODE_COUNT, out_n0, out_w0, out_n1, out_w1);
	}
	return 1;
}

static int chief_emit_panel_poly(struct chief_ab *ab, const struct chief_panel_proj *pr, int tier,
	const double corners[][2], int n_corners, const struct chief_prof_step *raw_prof, int raw_nprof)
{
	double poly[32][2];
	int k = n_corners;
	struct chief_prof_step prof[8];
	int nprof = raw_nprof;
	double cx = 0.0, cy = 0.0, min_x = 1e9, max_x = -1e9, min_y = 1e9, max_y = -1e9;
	double ring_xyz[4][32][3], ring_nrm[4][32][3], center_xyz[3], center_nrm[3];
	int16_t anchor_n0 = 0, anchor_n1 = -1;
	double anchor_w0 = 1.0, anchor_w1 = 0.0;

	for (int i = 0; i < n_corners; i++)
	{
		double x = corners[i][0], y = corners[i][1];
		cx += x; cy += y;
		if (x < min_x) min_x = x;
		if (x > max_x) max_x = x;
		if (y < min_y) min_y = y;
		if (y > max_y) max_y = y;
		poly[i][0] = x; poly[i][1] = y;
	}
	cx /= (double)n_corners; cy /= (double)n_corners;

	if (tier == 0 && rtm_max(max_x - min_x, max_y - min_y) > 8.0)
	{
		double bev[32][2];
		for (int i = 0; i < n_corners; i++)
		{
			int prev = (i + n_corners - 1) % n_corners, next = (i + 1) % n_corners;
			bev[i * 2 + 0][0] = poly[i][0] + 0.13 * (poly[prev][0] - poly[i][0]);
			bev[i * 2 + 0][1] = poly[i][1] + 0.13 * (poly[prev][1] - poly[i][1]);
			bev[i * 2 + 1][0] = poly[i][0] + 0.13 * (poly[next][0] - poly[i][0]);
			bev[i * 2 + 1][1] = poly[i][1] + 0.13 * (poly[next][1] - poly[i][1]);
		}
		k = n_corners * 2;
		memcpy(poly, bev, (size_t)k * 2u * sizeof(double));
	}

	if (raw_nprof > 3)
	{
		int wp = 0;
		prof[wp++] = raw_prof[0];
		if (tier == 0 || raw_nprof > 4) prof[wp++] = raw_prof[raw_nprof / 2];
		prof[wp++] = raw_prof[raw_nprof - 1];
		nprof = wp;
	}
	else
	{
		for (int i = 0; i < raw_nprof; i++) prof[i] = raw_prof[i];
		nprof = raw_nprof;
	}

	if (!chief_proj_sample(pr, cx, cy, prof[nprof - 1].height,
			center_xyz, center_nrm, &anchor_n0, &anchor_w0, &anchor_n1, &anchor_w1))
		return 0;

	if (tier == 2)
	{
		int cap_mat = prof[nprof - 1].mat;
		double sc = prof[nprof - 1].scale, ht = prof[nprof - 1].height;
		for (int i = 0; i < k; i++)
		{
			double px = cx + sc * (poly[i][0] - cx), py = cy + sc * (poly[i][1] - cy);
			if (!chief_proj_sample(pr, px, py, ht, ring_xyz[0][i], ring_nrm[0][i], NULL, NULL, NULL, NULL))
				return 0;
		}
		uint32_t base_v = ab->vcount;
		for (int i = 0; i < k; i++)
			chief_ab_add_vert(ab, ring_xyz[0][i], ring_nrm[0][i], cap_mat, anchor_n0, anchor_w0, anchor_n1, anchor_w1);
		uint32_t center_v = chief_ab_add_vert(ab, center_xyz, center_nrm, cap_mat, anchor_n0, anchor_w0, anchor_n1, anchor_w1);
		for (int i = 0; i < k; i++)
			chief_ab_add_tri(ab, base_v + (uint32_t)i, base_v + (uint32_t)((i + 1) % k), center_v);
		return 1;
	}

	for (int r = 0; r < nprof; r++)
	{
		double sc = prof[r].scale, ht = prof[r].height;
		for (int i = 0; i < k; i++)
		{
			double px = cx + sc * (poly[i][0] - cx), py = cy + sc * (poly[i][1] - cy);
			if (!chief_proj_sample(pr, px, py, ht, ring_xyz[r][i], ring_nrm[r][i], NULL, NULL, NULL, NULL))
				return 0;
		}
	}
	{
		double mean[3] = { 0.0, 0.0, 0.0 };
		for (int i = 0; i < k; i++) { mean[0] += ring_xyz[0][i][0]; mean[1] += ring_xyz[0][i][1]; mean[2] += ring_xyz[0][i][2]; }
		mean[0] /= (double)k; mean[1] /= (double)k; mean[2] /= (double)k;
		for (int i = 0; i < k; i++)
		{
			double flank[3];
			v3_sub(ring_xyz[0][i], mean, flank); v3_unit(flank);
			ring_nrm[0][i][0] = ring_nrm[0][i][0] * 0.27 + flank[0];
			ring_nrm[0][i][1] = ring_nrm[0][i][1] * 0.27 + flank[1];
			ring_nrm[0][i][2] = ring_nrm[0][i][2] * 0.27 + flank[2];
			v3_unit(ring_nrm[0][i]);
		}
	}

	uint32_t top_ring_base = UINT32_MAX;
	for (int r = 0; r < nprof - 1; r++)
	{
		int mat = prof[r + 1].mat;
		uint32_t b0;
		if (r > 0 && prof[r].mat == mat && top_ring_base != UINT32_MAX)
			b0 = top_ring_base;
		else
		{
			b0 = ab->vcount;
			for (int i = 0; i < k; i++)
				chief_ab_add_vert(ab, ring_xyz[r][i], ring_nrm[r][i], mat, anchor_n0, anchor_w0, anchor_n1, anchor_w1);
		}
		uint32_t b1 = ab->vcount;
		for (int i = 0; i < k; i++)
			chief_ab_add_vert(ab, ring_xyz[r + 1][i], ring_nrm[r + 1][i], mat, anchor_n0, anchor_w0, anchor_n1, anchor_w1);
		for (int i = 0; i < k; i++)
		{
			uint32_t jn = (uint32_t)((i + 1) % k);
			chief_ab_add_tri(ab, b0 + (uint32_t)i, b0 + jn, b1 + (uint32_t)i);
			chief_ab_add_tri(ab, b1 + (uint32_t)i, b0 + jn, b1 + jn);
		}
		top_ring_base = b1;
	}
	uint32_t center_v = chief_ab_add_vert(ab, center_xyz, center_nrm, prof[nprof - 1].mat,
		anchor_n0, anchor_w0, anchor_n1, anchor_w1);
	for (int i = 0; i < k; i++)
		chief_ab_add_tri(ab, top_ring_base + (uint32_t)i, top_ring_base + (uint32_t)((i + 1) % k), center_v);
	return 1;
}

static int chief_emit_panel_box(struct chief_ab *ab, const struct chief_panel_proj *pr, int tier,
	double x, double y, double w, double h, const struct chief_prof_step *prof, int nprof)
{
	double box[4][2] = {
		{ x - 0.5 * w, y - 0.5 * h },
		{ x + 0.5 * w, y - 0.5 * h },
		{ x + 0.5 * w, y + 0.5 * h },
		{ x - 0.5 * w, y + 0.5 * h }
	};
	return chief_emit_panel_poly(ab, pr, tier, box, 4, prof, nprof);
}

static int chief_append_fittings(const struct chief_shell_d *body, int tier,
	uint16_t armor_mat, struct rt_refine_mesh *dst, uint32_t *out_tris)
{
	static const struct chief_prof_step p_bezel[7] = {
		{ 1.03, -0.64, 70 }, { 1.03, 0.08, 70 }, { 0.96, 0.84, 70 }, { 0.90, 1.02, 70 },
		{ 0.86,  0.87, 71 }, { 0.80, 0.19, 71 }, { 0.75, 0.19, 71 }
	};
	static const struct chief_prof_step p_glint[5] = {
		{ 1.24, 0.15, 71 }, { 1.17, 0.42, 71 }, { 0.99, 0.54, 72 }, { 0.79, 0.66, 72 }, { 0.54, 0.72, 72 }
	};
	static const struct chief_prof_step p_frame[6] = {
		{ 1.0, -0.42, 60 }, { 0.99, 0.4, 60 }, { 0.94, 1.1, 73 },
		{ 0.87, 1.45, 73 }, { 0.78, 0.6, 74 }, { 0.71, 0.6, 74 }
	};
	static const struct chief_prof_step p_latch[4] = {
		{ 1.0, 0.32, 60 }, { 0.97, 1.52, 60 }, { 0.87, 2.09, 74 }, { 0.79, 2.24, 74 }
	};
	static const struct chief_prof_step p_lknob[2] = { { 1.0, 2.04, 60 }, { 0.90, 2.48, 60 } };
	static const struct chief_prof_step p_sigcov[3] = { { 1.0, -0.56, 70 }, { 0.96, 0.41, 70 }, { 0.85, 0.47, 73 } };
	static const struct chief_prof_step p_sigbar[3] = { { 1.0, 0.13, 73 }, { 0.97, 0.61, 72 }, { 0.83, 0.84, 72 } };
	static const struct chief_prof_step p_pbar[3]   = { { 1.0, -0.5, 60 }, { 0.94, 0.48, 73 }, { 0.81, 0.55, 74 } };
	static const struct chief_prof_step p_rail_out[3] = { { 1.0, -0.45, 60 }, { 0.99, 0.44, 60 }, { 0.86, 0.87, 74 } };
	static const struct chief_prof_step p_rail_in[3]  = { { 1.0, 0.63, 60 }, { 0.91, 1.14, 73 }, { 0.77, 1.34, 72 } };
	static const struct chief_prof_step p_ret[3]      = { { 1.0, -0.41, 60 }, { 0.94, 0.67, 73 }, { 0.67, 1.0, 72 } };
	static const struct chief_prof_step p_rubber[4]   = { { 1.0, -0.8, 77 }, { 1.0, 0.28, 77 }, { 0.94, 1.28, 78 }, { 0.79, 1.62, 78 } };
	static const struct chief_prof_step p_pelvis[5]   = {
		{ 1.0, -1.06, 77 }, { 1.0, 0.11, 77 }, { 0.975, 0.27, 77 }, { 0.94, 1.04, 76 }, { 0.82, 1.47, 76 }
	};
	static const struct chief_prof_step p_cuff_side[4] = { { 1.0, -1.1, 60 }, { 1.0, 0.07, 60 }, { 0.95, 0.34, 67 }, { 0.84, 0.67, 67 } };
	static const struct chief_prof_step p_cuff_mid[4]  = { { 1.0, -0.8, 60 }, { 1.0, 0.18, 60 }, { 0.91, 0.72, 67 }, { 0.73, 1.28, 67 } };
	static const struct chief_prof_step p_ind[3]       = { { 1.0, -0.5, 60 }, { 1.0, 0.35, 60 }, { 0.79, 0.71, 66 } };
	static const struct chief_prof_step p_rib1[3]      = { { 1.0, -0.6, 60 }, { 0.98, 0.31, 60 }, { 0.83, 0.97, 67 } };
	static const struct chief_prof_step p_rib2[3]      = { { 1.0, -0.65, 60 }, { 0.98, 0.26, 60 }, { 0.83, 1.06, 67 } };

	struct chief_ab ab;
	struct chief_panel_proj pr;
	memset(&ab, 0, sizeof(ab));
	memset(&pr, 0, sizeof(pr));

	/* 1. Shoulder optics */
	for (int si = 0; si < 2; si++)
	{
		static const double opt1[5][2] = { { 478.9, 293.2 }, { 491.5, 298.2 }, { 491.4, 300.8 }, { 486.2, 306.9 }, { 479.0, 307.2 } };
		static const double opt2[5][2] = { { 488.4, 308.2 }, { 493.2, 303.8 }, { 497.3, 303.8 }, { 497.1, 313.2 }, { 488.5, 313.3 } };
		static const double glints[6][4] = {
			{ 482.3, 297.6, 2.3, 1.4 }, { 486.7, 299.9, 1.7, 2.3 }, { 483.7, 303.1, 2.1, 1.2 },
			{ 482.2, 301.4, 1.1, 2.6 }, { 494.2, 306.5, 1.7, 1.1 }, { 491.7, 310.5, 1.4, 1.2 }
		};
		int side = (si == 0) ? 1 : -1;
		if (!chief_proj_init(&pr, body, 45, side)) goto fail;
		if (!chief_emit_panel_poly(&ab, &pr, tier, opt1, 5, p_bezel, 7)) goto fail;
		if (!chief_emit_panel_poly(&ab, &pr, tier, opt2, 5, p_bezel, 7)) goto fail;
		for (int i = 0; i < 6; i++)
			if (!chief_emit_panel_box(&ab, &pr, tier, glints[i][0], glints[i][1], glints[i][2], glints[i][3], p_glint, 5))
				goto fail;
		chief_proj_free(&pr);
	}

	/* 2. Rear latch, pack signals & bars */
	{
		static const double hourglass[12][2] = {
			{ 415.8, 240.0 }, { 465.2, 240.0 }, { 465.2, 244.0 }, { 461.0, 248.0 },
			{ 461.0, 256.0 }, { 465.0, 260.0 }, { 465.0, 264.0 }, { 416.0, 264.0 },
			{ 416.0, 260.0 }, { 420.0, 256.0 }, { 420.0, 248.0 }, { 416.0, 244.0 }
		};
		if (!chief_proj_init(&pr, body, 53, 0)) goto fail;
		if (!chief_emit_panel_poly(&ab, &pr, tier, hourglass, 12, p_frame, 6)) goto fail;
		if (!chief_emit_panel_box(&ab, &pr, tier, 440.4, 252.0, 22.0, 20.6, p_latch, 4)) goto fail;
		if (!chief_emit_panel_box(&ab, &pr, tier, 434.5, 246.8,  3.0, 1.45, p_lknob, 2)) goto fail;
		if (!chief_emit_panel_box(&ab, &pr, tier, 434.5, 249.4,  3.0, 1.45, p_lknob, 2)) goto fail;
		if (!chief_emit_panel_box(&ab, &pr, tier, 462.2, 200.2, 10.3, 9.4,  p_sigcov, 3)) goto fail;
		if (!chief_emit_panel_box(&ab, &pr, tier, 462.2, 198.2,  8.2, 2.9,  p_sigbar, 3)) goto fail;
		if (!chief_emit_panel_box(&ab, &pr, tier, 462.2, 202.3,  8.2, 2.9,  p_sigbar, 3)) goto fail;
		if (!chief_emit_panel_box(&ab, &pr, tier, 429.0, 213.5, 20.0, 3.1,  p_pbar, 3)) goto fail;
		if (!chief_emit_panel_box(&ab, &pr, tier, 452.0, 213.5, 20.0, 3.1,  p_pbar, 3)) goto fail;
		chief_proj_free(&pr);
	}

	/* 3. Paired stepped side rails & returns */
	for (int si = 0; si < 2; si++)
	{
		static const double rails[7][2] = { { 260, 368 }, { 252, 382 }, { 244, 398 }, { 241, 426 }, { 242, 444 }, { 243, 460 }, { 245, 471 } };
		static const double rets[8][2]  = { { 251, 368 }, { 246, 381 }, { 237, 394 }, { 230, 407 }, { 228, 426 }, { 230, 442 }, { 232, 459 }, { 235, 468 } };
		int side = (si == 0) ? 1 : -1;
		if (!chief_proj_init(&pr, body, 42, side)) goto fail;
		for (int i = 0; i < 7; i++)
		{
			if (!chief_emit_panel_box(&ab, &pr, tier, rails[i][0], rails[i][1], 8.0, 8.0, p_rail_out, 3)) goto fail;
			if (!chief_emit_panel_box(&ab, &pr, tier, rails[i][0], rails[i][1], 5.4, 2.85, p_rail_in, 3)) goto fail;
		}
		for (int i = 0; i < 8; i++)
			if (!chief_emit_panel_box(&ab, &pr, tier, rets[i][0], rets[i][1], 4.25, 4.15, p_ret, 3)) goto fail;
		chief_proj_free(&pr);
	}

	/* 4. Belt rubber pads */
	{
		static const double belt_c[6][2] = {
			{ 429.5, 465.0 }, { 429.5, 454.0 }, { 432.0, 451.0 },
			{ 449.0, 451.0 }, { 451.5, 454.0 }, { 451.5, 465.0 }
		};
		static const double belt_s[4][2] = { { 32.7, 454.0 }, { 43.8, 463.0 }, { 44.1, 468.0 }, { 32.7, 466.0 } };
		if (!chief_proj_init(&pr, body, 45, 0)) goto fail;
		if (!chief_emit_panel_poly(&ab, &pr, tier, belt_c, 6, p_rubber, 4)) goto fail;
		for (int si = 0; si < 2; si++)
		{
			double s = (si == 0) ? -1.0 : 1.0;
			double pts[4][2];
			for (int i = 0; i < 4; i++) { pts[i][0] = 440.5 + s * belt_s[i][0]; pts[i][1] = belt_s[i][1]; }
			if (!chief_emit_panel_poly(&ab, &pr, tier, pts, 4, p_rubber, 4)) goto fail;
		}
		chief_proj_free(&pr);
	}

	/* 5. Olive pelvic plate */
	{
		static const double pelv[8][2] = {
			{ -16, -411 }, { -13, -419 }, { 13, -419 }, { 16, -411 },
			{  11, -363 }, {   9, -361 }, { -9, -361 }, { -11, -363 }
		};
		if (!chief_proj_init(&pr, body, 34, 0)) goto fail;
		if (!chief_emit_panel_poly(&ab, &pr, tier, pelv, 8, p_pelvis, 5)) goto fail;
		chief_proj_free(&pr);
	}

	/* 6. Forearm cuffs */
	for (int si = 0; si < 2; si++)
	{
		static const double cuff_line[10][2] = {
			{ 55, 152.9 }, { 66, 154 }, { 78, 159 }, { 93, 174 }, { 102, 174 },
			{ 102, 205 }, { 86, 205 }, { 83, 203 }, { 81, 181 }, { 72, 164 }
		};
		static const double cuff_mid[4][2] = { { 105, 166 }, { 119, 166 }, { 119, 204 }, { 106, 204 } };
		int side = (si == 0) ? -1 : 1;
		if (!chief_proj_init(&pr, body, 31, side)) goto fail;
		for (int mi = 0; mi < 2; mi++)
		{
			double mirror = (mi == 0) ? -1.0 : 1.0;
			double pts[10][2];
			for (int i = 0; i < 10; i++) { pts[i][0] = 112.0 + mirror * (cuff_line[i][0] - 112.0); pts[i][1] = cuff_line[i][1]; }
			if (!chief_emit_panel_poly(&ab, &pr, tier, pts, 10, p_cuff_side, 4)) goto fail;
		}
		if (!chief_emit_panel_poly(&ab, &pr, tier, cuff_mid, 4, p_cuff_mid, 4)) goto fail;
		chief_proj_free(&pr);
	}

	/* 7. Indicators & chest/side bellows pads */
	for (int si = 0; si < 2; si++)
	{
		int side = (si == 0) ? -1 : 1;
		if (!chief_proj_init(&pr, body, 31, side)) goto fail;
		if (!chief_emit_panel_box(&ab, &pr, tier, 62.2, 51.95, 10.0, 3.5, p_ind, 3)) goto fail;
		if (!chief_emit_panel_box(&ab, &pr, tier, 62.2, 59.10, 10.0, 3.5, p_ind, 3)) goto fail;
		chief_proj_free(&pr);

		if (!chief_proj_init(&pr, body, 32, side)) goto fail;
		if (!chief_emit_panel_box(&ab, &pr, tier, 177.0, 363.20, 10.0, 3.5, p_ind, 3)) goto fail;
		if (!chief_emit_panel_box(&ab, &pr, tier, 177.0, 367.55, 10.0, 3.5, p_ind, 3)) goto fail;
		chief_proj_free(&pr);

		if (!chief_proj_init(&pr, body, 45, side)) goto fail;
		if (!chief_emit_panel_box(&ab, &pr, tier, 492.0, 406.0,  8.4,  8.35, p_rib1, 3)) goto fail;
		if (!chief_emit_panel_box(&ab, &pr, tier, 492.0, 416.0,  8.4,  8.35, p_rib1, 3)) goto fail;
		if (!chief_emit_panel_box(&ab, &pr, tier, 302.0, 402.0, 13.4, 10.8,  p_rib2, 3)) goto fail;
		if (!chief_emit_panel_box(&ab, &pr, tier, 302.0, 414.0, 13.4, 10.8,  p_rib2, 3)) goto fail;
		if (!chief_emit_panel_box(&ab, &pr, tier, 302.0, 426.0, 13.4, 10.8,  p_rib2, 3)) goto fail;
		chief_proj_free(&pr);
	}

	return chief_ab_append_to(&ab, dst, armor_mat, out_tris);

fail:
	chief_proj_free(&pr);
	chief_ab_free(&ab);
	return 0;
}

/* ---------- assemble one complete Chief R15 tier into full-FP32 rt_refine_mesh ---------- */

static int chief_build_tier_with_ctx(
	const struct chief_build_ctx *ctx,
	const struct rt_chief_source *src,
	int tier,
	uint16_t armor_mat,
	uint16_t visor_mat,
	struct rt_refine_mesh *out_mesh,
	struct rt_chief_tier_stats *out_stats)
{
	struct chief_shell_d body;
	struct rt_chief_tier_stats st;
	memset(&body, 0, sizeof(body));
	memset(&st, 0, sizeof(st));
	rt_refine_mesh_init(out_mesh);

	if (!ctx || !ctx->initialized || tier < 0 || tier >= RT_CHIEF_TIER_COUNT)
		return 0;
	if (!chief_build_shell(ctx, src, tier, &body))
		return 0;

	/* Append shell in full FP32 (keeping Halo CW outward winding) */
	float inv_su = (src->uv_scale_u > 1e-6f || src->uv_scale_u < -1e-6f) ? (1.0f / src->uv_scale_u) : 1.0f;
	float inv_sv = (src->uv_scale_v > 1e-6f || src->uv_scale_v < -1e-6f) ? (1.0f / src->uv_scale_v) : 1.0f;
	if (!rt_refine_mesh_reserve(out_mesh, body.vcount + 6000u, body.tcount + 8000u))
	{
		chief_shell_d_free(&body);
		rt_refine_mesh_free(out_mesh);
		return 0;
	}
	for (uint32_t i = 0; i < body.vcount; i++)
	{
		const struct rt_refine_vert_d *sv = &body.verts[i];
		out_mesh->pos[i * 3u + 0u] = (float)(sv->p[0] * 0.001);
		out_mesh->pos[i * 3u + 1u] = (float)(sv->p[1] * 0.001);
		out_mesh->pos[i * 3u + 2u] = (float)(sv->p[2] * 0.001);
		out_mesh->nrm[i * 3u + 0u] = (float)sv->n[0];
		out_mesh->nrm[i * 3u + 1u] = (float)sv->n[1];
		out_mesh->nrm[i * 3u + 2u] = (float)sv->n[2];
		out_mesh->tan[i * 3u + 0u] = (float)sv->t[0];
		out_mesh->tan[i * 3u + 1u] = (float)sv->t[1];
		out_mesh->tan[i * 3u + 2u] = (float)sv->t[2];
		out_mesh->bin[i * 3u + 0u] = (float)sv->b[0];
		out_mesh->bin[i * 3u + 1u] = (float)sv->b[1];
		out_mesh->bin[i * 3u + 2u] = (float)sv->b[2];
		out_mesh->uv[i * 2u + 0u]  = (float)(sv->uv[0] * (double)inv_su);
		out_mesh->uv[i * 2u + 1u]  = (float)(sv->uv[1] * (double)inv_sv);
		out_mesh->nodes2[i * 2u + 0u]   = (uint16_t)sv->n0;
		out_mesh->nodes2[i * 2u + 1u]   = (uint16_t)((sv->n1 >= 0) ? sv->n1 : sv->n0);
		out_mesh->weights2[i * 2u + 0u] = (float)sv->w0;
		out_mesh->weights2[i * 2u + 1u] = (sv->n1 >= 0) ? (float)sv->w1 : 0.0f;
	}
	memcpy(out_mesh->tris, body.faces, (size_t)body.tcount * 3u * sizeof(uint32_t));
	for (uint32_t t = 0; t < body.tcount; t++)
		out_mesh->mats[t] = armor_mat;
	out_mesh->vcount = body.vcount;
	out_mesh->tcount = body.tcount;

	st.shell_tris = body.tcount;
	st.shell_verts = body.vcount;
	st.min_area_ratio = body.min_area_ratio;
	st.displaced_positions = body.displaced_positions;

	/* Append visor */
	if (!chief_append_visor(ctx, src, tier, visor_mat, out_mesh, &st.visor_tris, &st.visor_verts))
		goto fail;

	/* Append tier attachments */
	if (tier < 2)
	{
		if (!chief_append_seal(ctx, &body, tier, armor_mat, out_mesh, &st.seal_tris)) goto fail;
		if (!chief_append_face(ctx, tier, armor_mat, out_mesh, &st.face_tris)) goto fail;
		if (!chief_append_tread(tier, armor_mat, out_mesh, &st.tread_tris)) goto fail;
		if (!chief_append_fittings(&body, tier, armor_mat, out_mesh, &st.fittings_tris)) goto fail;
		if (!chief_append_digits(tier, armor_mat, out_mesh, &st.digits_tris)) goto fail;
	}
	else if (tier == 2)
	{
		if (!chief_append_digits(tier, armor_mat, out_mesh, &st.digits_tris)) goto fail;
		if (!chief_append_fittings(&body, tier, armor_mat, out_mesh, &st.fittings_tris)) goto fail;
		if (!chief_append_face(ctx, tier, armor_mat, out_mesh, &st.face_tris)) goto fail;
	}

	st.total_tris  = out_mesh->tcount;
	st.total_verts = out_mesh->vcount;
	if (out_stats)
		*out_stats = st;
	chief_shell_d_free(&body);
	return 1;

fail:
	chief_shell_d_free(&body);
	rt_refine_mesh_free(out_mesh);
	return 0;
}

int rt_chief_build_tier_mesh(
	const struct rt_chief_source *src,
	int tier,
	uint16_t armor_mat,
	uint16_t visor_mat,
	struct rt_refine_mesh *out_mesh,
	struct rt_chief_tier_stats *out_stats)
{
	struct chief_build_ctx ctx;
	if (!chief_ctx_init(&ctx, src))
		return 0;
	int ok = chief_build_tier_with_ctx(&ctx, src, tier, armor_mat, visor_mat, out_mesh, out_stats);
	chief_ctx_free(&ctx);
	return ok;
}

/* ============================================================================
 * PART 3: VULKAN HOST SKINNED-MESH INGESTION & ORDER-INDEPENDENT MULTI-LOD CACHE
 * ============================================================================ */

struct rtm_packed_rt_vertex
{
	float    uv[2];
	uint32_t normal;
	uint32_t tangent;
	uint32_t lightmap_uv;
	uint32_t flags;
};

_Static_assert(sizeof(struct rtm_packed_rt_vertex) == 24u, "rtm_packed_rt_vertex matches struct xgpu_world_rt_vertex");

static void rtm_unfold_oct16(uint32_t packed, float out[3])
{
	float e[2];
	for (int k = 0; k < 2; k++)
	{
		int16_t val = (int16_t)(packed >> (16 * k));
		e[k] = (float)val / 32767.0f;
		if (e[k] < -1.0f) e[k] = -1.0f;
		if (e[k] >  1.0f) e[k] =  1.0f;
	}
	float z = 1.0f - fabsf(e[0]) - fabsf(e[1]);
	float t = (z < 0.0f) ? -z : 0.0f;
	out[0] = e[0] + (e[0] >= 0.0f ? -t : t);
	out[1] = e[1] + (e[1] >= 0.0f ? -t : t);
	out[2] = z;
	float len = sqrtf(out[0] * out[0] + out[1] * out[1] + out[2] * out[2]);
	if (len > 0.0f)
	{
		out[0] /= len; out[1] /= len; out[2] /= len;
	}
	else
	{
		out[0] = 0.0f; out[1] = 0.0f; out[2] = 1.0f;
	}
}

static int rtm_str_contains_ci(const char *hay, const char *needle)
{
	if (!hay || !needle || !needle[0]) return 0;
	size_t nlen = strlen(needle);
	for (const char *p = hay; *p; p++)
	{
		size_t i = 0;
		while (i < nlen && p[i])
		{
			char a = p[i], b = needle[i];
			if (a == '\\') a = '/';
			if (b == '\\') b = '/';
			if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
			if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
			if (a != b) break;
			i++;
		}
		if (i == nlen) return 1;
	}
	return 0;
}

static void rtm_extract_pivots_from_inverses(const float *inverses, uint32_t node_count, float out_pivots[][3])
{
	for (uint32_t n = 0; n < node_count; n++)
	{
		const float *m = inverses + n * 12u;
		double tx = (double)m[3], ty = (double)m[7], tz = (double)m[11];
		/* inv is [R | t]; pivot satisfies R * pivot + t = 0 -> pivot = -R^T * t */
		out_pivots[n][0] = (float)(-(m[0] * tx + m[4] * ty + m[8]  * tz));
		out_pivots[n][1] = (float)(-(m[1] * tx + m[5] * ty + m[9]  * tz));
		out_pivots[n][2] = (float)(-(m[2] * tx + m[6] * ty + m[10] * tz));
	}
}

struct chief_owned_part
{
	float    *pos;
	float    *nrm;
	float    *tan;
	float    *bin;
	float    *uv;
	uint16_t *nodes2;
	float    *weights2;
	uint32_t *tris;
	uint32_t  vcount;
	uint32_t  tcount;
	uint8_t   canon_sha[32];
};

static void chief_owned_part_free(struct chief_owned_part *p)
{
	if (!p) return;
	free(p->pos); free(p->nrm); free(p->tan); free(p->bin);
	free(p->uv); free(p->nodes2); free(p->weights2); free(p->tris);
	memset(p, 0, sizeof(*p));
}

static struct rt_chief_part_fp32 chief_owned_part_view(const struct chief_owned_part *p, int with_sha)
{
	struct rt_chief_part_fp32 v;
	memset(&v, 0, sizeof(v));
	v.pos = p->pos; v.nrm = p->nrm; v.tan = p->tan; v.bin = p->bin;
	v.uv  = p->uv;  v.nodes2 = p->nodes2; v.weights2 = p->weights2;
	v.tris = p->tris; v.vcount = p->vcount; v.tcount = p->tcount;
	if (with_sha)
	{
		memcpy(v.uv_sha256, p->canon_sha, 32u);
		v.has_uv_sha256 = 1;
		v.is_canonical_sha = 1;
	}
	return v;
}

static int chief_extract_subpart(
	const struct rt_refine_skinned_input *in,
	uint16_t target_mat,
	struct chief_owned_part *out)
{
	memset(out, 0, sizeof(*out));
	uint32_t tcnt = 0u;
	for (uint32_t t = 0; t < in->triangle_count; t++)
		if (in->tri_materials[t] == target_mat) tcnt++;
	if (!tcnt) return 0;

	int64_t *vremap = (int64_t *)malloc((size_t)in->vertex_count * sizeof(int64_t));
	uint32_t *vlist = (uint32_t *)malloc((size_t)in->vertex_count * sizeof(uint32_t));
	uint32_t *tris  = (uint32_t *)malloc((size_t)tcnt * 3u * sizeof(uint32_t));
	if (!vremap || !vlist || !tris) { free(vremap); free(vlist); free(tris); return 0; }

	for (uint32_t i = 0; i < in->vertex_count; i++) vremap[i] = -1;
	uint32_t vcnt = 0u, wt = 0u;
	for (uint32_t t = 0; t < in->triangle_count; t++)
	{
		if (in->tri_materials[t] != target_mat) continue;
		for (uint32_t c = 0; c < 3u; c++)
		{
			uint32_t vi = in->indices[t * 3u + c];
			if (vi >= in->vertex_count) { free(vremap); free(vlist); free(tris); return 0; }
			if (vremap[vi] < 0)
			{
				vremap[vi] = (int64_t)vcnt;
				vlist[vcnt++] = vi;
			}
			tris[wt * 3u + c] = (uint32_t)vremap[vi];
		}
		wt++;
	}

	out->pos      = (float *)malloc((size_t)vcnt * 3u * sizeof(float));
	out->nrm      = (float *)malloc((size_t)vcnt * 3u * sizeof(float));
	out->tan      = (float *)malloc((size_t)vcnt * 3u * sizeof(float));
	out->bin      = (float *)malloc((size_t)vcnt * 3u * sizeof(float));
	out->uv       = (float *)malloc((size_t)vcnt * 2u * sizeof(float));
	out->nodes2   = (uint16_t *)malloc((size_t)vcnt * 2u * sizeof(uint16_t));
	out->weights2 = (float *)malloc((size_t)vcnt * 2u * sizeof(float));
	out->tris     = tris;
	out->vcount   = vcnt;
	out->tcount   = tcnt;
	if (!out->pos || !out->nrm || !out->tan || !out->bin || !out->uv || !out->nodes2 || !out->weights2)
	{
		free(vremap); free(vlist);
		chief_owned_part_free(out);
		return 0;
	}

	const struct rtm_packed_rt_vertex *rt_attr = (const struct rtm_packed_rt_vertex *)in->rt_attributes;
	for (uint32_t li = 0; li < vcnt; li++)
	{
		uint32_t vi = vlist[li];
		out->pos[li * 3u + 0u] = in->positions[vi * 3u + 0u];
		out->pos[li * 3u + 1u] = in->positions[vi * 3u + 1u];
		out->pos[li * 3u + 2u] = in->positions[vi * 3u + 2u];

		if (rt_attr)
		{
			float n[3], t[3], b[3];
			out->uv[li * 2u + 0u] = rt_attr[vi].uv[0];
			out->uv[li * 2u + 1u] = rt_attr[vi].uv[1];
			rtm_unfold_oct16(rt_attr[vi].normal, n);
			rtm_unfold_oct16(rt_attr[vi].tangent, t);
			float sign = (rt_attr[vi].flags & 1u) ? -1.0f : 1.0f;
			b[0] = (n[1] * t[2] - n[2] * t[1]) * sign;
			b[1] = (n[2] * t[0] - n[0] * t[2]) * sign;
			b[2] = (n[0] * t[1] - n[1] * t[0]) * sign;
			float bl = sqrtf(b[0] * b[0] + b[1] * b[1] + b[2] * b[2]);
			if (bl > 1e-6f) { b[0] /= bl; b[1] /= bl; b[2] /= bl; }
			memcpy(&out->nrm[li * 3u], n, 12u);
			memcpy(&out->tan[li * 3u], t, 12u);
			memcpy(&out->bin[li * 3u], b, 12u);
		}
		else
		{
			out->uv[li * 2u + 0u] = in->uv[vi * 2u + 0u];
			out->uv[li * 2u + 1u] = in->uv[vi * 2u + 1u];
			memcpy(&out->nrm[li * 3u], &in->nrm[vi * 3u], 12u);
			if (in->tan) memcpy(&out->tan[li * 3u], &in->tan[vi * 3u], 12u);
			else { out->tan[li * 3u] = 1.0f; out->tan[li * 3u + 1u] = 0.0f; out->tan[li * 3u + 2u] = 0.0f; }
			if (in->bin) memcpy(&out->bin[li * 3u], &in->bin[vi * 3u], 12u);
			else { out->bin[li * 3u] = 0.0f; out->bin[li * 3u + 1u] = 1.0f; out->bin[li * 3u + 2u] = 0.0f; }
		}

		uint32_t nw = in->skin_words[vi * 2u + 0u];
		float w0 = 1.0f;
		memcpy(&w0, &in->skin_words[vi * 2u + 1u], 4u);
		if (w0 < 0.0f) w0 = 0.0f;
		if (w0 > 1.0f) w0 = 1.0f;
		uint16_t n0 = (uint16_t)(nw & 0xFFu);
		uint16_t n1 = (uint16_t)((nw >> 8) & 0xFFu);
		out->nodes2[li * 2u + 0u]   = n0;
		out->nodes2[li * 2u + 1u]   = n1;
		out->weights2[li * 2u + 0u] = w0;
		out->weights2[li * 2u + 1u] = 1.0f - w0;
	}

	/* Compute winding-invariant canonical UV SHA-256 recovering exact Xbox snorm16 UVs */
	rt_mesh_uv_sha256_canonical(out->uv, out->vcount, out->tris, out->tcount, 512.0f, 1, out->canon_sha);

	/* Normalize extracted triangles to Halo CW outward winding for Chief R15 builder */
	for (uint32_t t = 0; t < out->tcount; t++)
	{
		uint32_t i0 = out->tris[t * 3u + 0u];
		uint32_t i1 = out->tris[t * 3u + 1u];
		uint32_t i2 = out->tris[t * 3u + 2u];
		double p0[3] = { out->pos[i0 * 3u + 0u], out->pos[i0 * 3u + 1u], out->pos[i0 * 3u + 2u] };
		double p1[3] = { out->pos[i1 * 3u + 0u], out->pos[i1 * 3u + 1u], out->pos[i1 * 3u + 2u] };
		double p2[3] = { out->pos[i2 * 3u + 0u], out->pos[i2 * 3u + 1u], out->pos[i2 * 3u + 2u] };
		double g[3];
		double navg[3] = {
			(double)out->nrm[i0 * 3u + 0u] + (double)out->nrm[i1 * 3u + 0u] + (double)out->nrm[i2 * 3u + 0u],
			(double)out->nrm[i0 * 3u + 1u] + (double)out->nrm[i1 * 3u + 1u] + (double)out->nrm[i2 * 3u + 1u],
			(double)out->nrm[i0 * 3u + 2u] + (double)out->nrm[i1 * 3u + 2u] + (double)out->nrm[i2 * 3u + 2u]
		};
		v3_tri_area(p0, p1, p2, g);
		if (v3_dot(g, navg) > 0.0)
		{
			out->tris[t * 3u + 1u] = i2;
			out->tris[t * 3u + 2u] = i1;
		}
	}

	free(vremap);
	free(vlist);
	return 1;
}

/* ---------- per-map Chief R15 multi-LOD host cache ---------- */

struct chief_lod_slot
{
	int      seen;
	int      upgraded;
	uint32_t mesh_id;
	uint16_t armor_mat;
	uint16_t visor_mat;
	uint32_t old_tris;
	float    inverses[RT_CHIEF_NODE_COUNT * 12];
};

static struct
{
	int                    has_geo0;
	int                    has_geo2;
	int                    ctx_ready;
	int                    rejected_non_campaign;
	float                  node_pivots[RT_CHIEF_NODE_COUNT][3];
	struct chief_owned_part g0_armor;
	struct chief_owned_part g0_visor;
	struct chief_owned_part g2_armor;
	struct chief_owned_part g2_visor;
	struct chief_build_ctx  ctx;
	struct chief_lod_slot   slots[4];
} g_chief_cache;

void rt_refine_upgrade_free(struct rt_refine_upgrade *u)
{
	if (!u) return;
	rt_refine_mesh_free(&u->mesh);
	memset(u, 0, sizeof(*u));
}

void rt_mesh_refine_reset(void)
{
	chief_owned_part_free(&g_chief_cache.g0_armor);
	chief_owned_part_free(&g_chief_cache.g0_visor);
	chief_owned_part_free(&g_chief_cache.g2_armor);
	chief_owned_part_free(&g_chief_cache.g2_visor);
	chief_ctx_free(&g_chief_cache.ctx);
	memset(&g_chief_cache, 0, sizeof(g_chief_cache));
}

static int chief_check_material_names(
	uint16_t armor_mat,
	uint16_t visor_mat,
	rt_refine_material_name_fn name_fn,
	void *name_user)
{
	if (!name_fn) return 1;
	const char *aname = name_fn((uint32_t)armor_mat, name_user);
	const char *vname = name_fn((uint32_t)visor_mat, name_user);
	/* If material names have already flushed, verify they are cyborg armor & visor */
	if (aname && aname[0])
	{
		if (!rtm_str_contains_ci(aname, "cyborg") || !rtm_str_contains_ci(aname, "armor"))
			return 0;
	}
	if (vname && vname[0])
	{
		if (!rtm_str_contains_ci(vname, "cyborg") || !rtm_str_contains_ci(vname, "visor"))
			return 0;
	}
	return 1;
}

static int chief_can_build_lod(int lod, int far_lod_on)
{
	if (!g_chief_cache.ctx_ready)
		return 0;
	if (lod == 3 && far_lod_on && !g_chief_cache.has_geo2)
		return 0;
	return 1;
}

static int chief_build_upgrade_for_lod(int lod, int far_lod_on, struct rt_refine_upgrade *out)
{
	const struct chief_lod_slot *sl = &g_chief_cache.slots[lod];
	int target_tier = (lod == 3) ? (far_lod_on ? RT_CHIEF_TIER_FAR : RT_CHIEF_TIER_CROWD) : lod;

	struct rt_chief_source src;
	memset(&src, 0, sizeof(src));
	src.node_count = RT_CHIEF_NODE_COUNT;
	src.uv_scale_u = 1.0f;
	src.uv_scale_v = 1.0f;
	memcpy(src.node_pivots, g_chief_cache.node_pivots, sizeof(src.node_pivots));
	src.geo0_armor = chief_owned_part_view(&g_chief_cache.g0_armor, 1);
	src.geo0_visor = chief_owned_part_view(&g_chief_cache.g0_visor, 0);
	if (g_chief_cache.has_geo2)
	{
		src.geo2_armor = chief_owned_part_view(&g_chief_cache.g2_armor, 0);
		src.geo2_visor = chief_owned_part_view(&g_chief_cache.g2_visor, 0);
	}

	memset(out, 0, sizeof(*out));
	struct rt_chief_tier_stats stats;
	if (!chief_build_tier_with_ctx(&g_chief_cache.ctx, &src, target_tier,
			sl->armor_mat, sl->visor_mat, &out->mesh, &stats))
	{
		return 0;
	}
	/* Vulkan RT expects outward CCW winding (matching world_rt_face_out) */
	rt_mesh_set_winding(&out->mesh, RT_REFINE_WINDING_CCW);

	out->mesh_id = sl->mesh_id;
	out->lod = lod;
	out->old_tris = sl->old_tris;
	out->new_tris = out->mesh.tcount;
	out->min_area_ratio = stats.min_area_ratio;
	out->node_count = RT_CHIEF_NODE_COUNT;
	memcpy(out->inverses, sl->inverses, sizeof(sl->inverses));
	return 1;
}

static int chief_classify_lod(
	const struct rt_refine_skinned_input *in,
	int *out_lod,
	uint16_t *out_armor_mat,
	uint16_t *out_visor_mat)
{
	/* Collect distinct material IDs and their triangle counts */
	uint16_t mats[4];
	uint32_t cnts[4];
	int nmat = 0;
	for (uint32_t t = 0; t < in->triangle_count; t++)
	{
		uint16_t m = in->tri_materials[t];
		int found = -1;
		for (int k = 0; k < nmat; k++)
			if (mats[k] == m) { found = k; break; }
		if (found >= 0)
			cnts[found]++;
		else
		{
			if (nmat >= 4) return 0;
			mats[nmat] = m;
			cnts[nmat] = 1u;
			nmat++;
		}
	}
	if (nmat != 2)
		return 0;
	/* Larger count = armor, smaller count = visor */
	int ai = (cnts[0] >= cnts[1]) ? 0 : 1;
	int vi = 1 - ai;
	uint32_t at = cnts[ai], vt = cnts[vi];
	int lod = -1;
	if (at == 1880u && vt == 104u)      lod = 0;
	else if (at == 1522u && vt == 40u)  lod = 1;
	else if (at == 1064u && vt == 32u)  lod = 2;
	else if (at == 604u  && vt == 8u)   lod = 3;
	else return 0;

	if (!chief_check_material_names(mats[ai], mats[vi], in->material_name_fn, in->material_name_user))
		return 0;

	*out_lod = lod;
	*out_armor_mat = mats[ai];
	*out_visor_mat = mats[vi];
	return 1;
}

int rt_mesh_refine_try_skinned(
	const struct rt_refine_skinned_input *in,
	struct rt_refine_upgrade *out_current,
	int *out_has_current,
	struct rt_refine_upgrade out_retro[RT_CHIEF_MAX_RETRO],
	int *out_retro_count)
{
	if (out_has_current) *out_has_current = 0;
	if (out_retro_count) *out_retro_count = 0;

	if (!in || !out_current || !out_has_current || !out_retro || !out_retro_count)
		return 0;
	if (!rt_mesh_refine_enabled() || !rt_mesh_refine_chief_enabled())
		return 0;
	if (g_chief_cache.rejected_non_campaign)
		return 0;
	if (in->is_campaign_map == 0)
	{
		g_chief_cache.rejected_non_campaign = 1;
		return 0;
	}
	if (in->node_count != RT_CHIEF_NODE_COUNT || !in->inverses || !in->positions ||
		!in->indices || !in->tri_materials || !in->skin_words)
		return 0;

	/* Fast geometric check: 19 bip01 pivots must match Master Chief within 2 mm */
	float pivots[RT_CHIEF_NODE_COUNT][3];
	rtm_extract_pivots_from_inverses(in->inverses, RT_CHIEF_NODE_COUNT, pivots);
	if (!chief_verify_pivots(pivots))
		return 0;

	int lod = -1;
	uint16_t armor_mat = 0u, visor_mat = 0u;
	if (!chief_classify_lod(in, &lod, &armor_mat, &visor_mat))
		return 0;

	/* Record this LOD slot */
	struct chief_lod_slot *sl = &g_chief_cache.slots[lod];
	sl->seen = 1;
	sl->upgraded = 0;
	sl->mesh_id = in->mesh_id;
	sl->armor_mat = armor_mat;
	sl->visor_mat = visor_mat;
	sl->old_tris = in->triangle_count;
	memcpy(sl->inverses, in->inverses, sizeof(sl->inverses));

	/* Cache geo[0] (and initialize Chief build context after cryptographic UV SHA-256 check) */
	if (lod == 0 && !g_chief_cache.has_geo0)
	{
		struct chief_owned_part g0a, g0v;
		if (!chief_extract_subpart(in, armor_mat, &g0a))
			return 0;
		if (memcmp(g0a.canon_sha, g_chief_expected_sha256_canon, 32u) != 0)
		{
			/* Modded/custom Chief geometry: gracefully keep stock! */
			chief_owned_part_free(&g0a);
			sl->seen = 0;
			return 0;
		}
		if (!chief_extract_subpart(in, visor_mat, &g0v))
		{
			chief_owned_part_free(&g0a);
			sl->seen = 0;
			return 0;
		}
		memcpy(g_chief_cache.node_pivots, pivots, sizeof(pivots));
		g_chief_cache.g0_armor = g0a;
		g_chief_cache.g0_visor = g0v;
		g_chief_cache.has_geo0 = 1;

		struct rt_chief_source src;
		memset(&src, 0, sizeof(src));
		src.node_count = RT_CHIEF_NODE_COUNT;
		src.uv_scale_u = 1.0f;
		src.uv_scale_v = 1.0f;
		memcpy(src.node_pivots, g_chief_cache.node_pivots, sizeof(src.node_pivots));
		src.geo0_armor = chief_owned_part_view(&g_chief_cache.g0_armor, 1);
		src.geo0_visor = chief_owned_part_view(&g_chief_cache.g0_visor, 0);
		if (chief_ctx_init(&g_chief_cache.ctx, &src))
			g_chief_cache.ctx_ready = 1;
	}
	else if (lod == 2 && !g_chief_cache.has_geo2)
	{
		struct chief_owned_part g2a, g2v;
		if (chief_extract_subpart(in, armor_mat, &g2a) && chief_extract_subpart(in, visor_mat, &g2v))
		{
			g_chief_cache.g2_armor = g2a;
			g_chief_cache.g2_visor = g2v;
			g_chief_cache.has_geo2 = 1;
		}
		else
		{
			chief_owned_part_free(&g2a);
			chief_owned_part_free(&g2v);
		}
	}

	/* If campaign map status isn't flushed yet (-1), defer until rt_mesh_refine_flush_pending() */
	if (in->is_campaign_map != 1 || !g_chief_cache.ctx_ready)
		return 0;

	int far_lod_on = rt_mesh_refine_chief_far_lod_enabled();
	int any = 0;

	/* Upgrade current LOD if ready */
	if (chief_can_build_lod(lod, far_lod_on))
	{
		if (chief_build_upgrade_for_lod(lod, far_lod_on, out_current))
		{
			sl->upgraded = 1;
			*out_has_current = 1;
			any = 1;
		}
	}

	/* Retroactively upgrade any earlier-uploaded Chief LODs (e.g. geo[3], geo[2], geo[1]
	 * uploaded before geo[0] in world_rt_preload's reverse LOD loop!) */
	int rcnt = 0;
	for (int k = 0; k < 4 && rcnt < RT_CHIEF_MAX_RETRO; k++)
	{
		if (k == lod) continue;
		if (g_chief_cache.slots[k].seen && !g_chief_cache.slots[k].upgraded &&
			chief_can_build_lod(k, far_lod_on))
		{
			if (chief_build_upgrade_for_lod(k, far_lod_on, &out_retro[rcnt]))
			{
				g_chief_cache.slots[k].upgraded = 1;
				rcnt++;
				any = 1;
			}
		}
	}
	*out_retro_count = rcnt;
	return any;
}

int rt_mesh_refine_has_pending(void)
{
	if (g_chief_cache.rejected_non_campaign || !g_chief_cache.ctx_ready)
		return 0;
	for (int k = 0; k < 4; k++)
		if (g_chief_cache.slots[k].seen && !g_chief_cache.slots[k].upgraded)
			return 1;
	return 0;
}

int rt_mesh_refine_flush_pending(
	int is_campaign_map,
	rt_refine_material_name_fn material_name_fn,
	void *material_name_user,
	struct rt_refine_upgrade out_upgrades[RT_CHIEF_MAX_RETRO],
	int *out_count)
{
	if (out_count) *out_count = 0;
	if (!out_upgrades || !out_count || !rt_mesh_refine_has_pending())
		return 0;
	if (is_campaign_map == 0)
	{
		g_chief_cache.rejected_non_campaign = 1;
		for (int k = 0; k < 4; k++)
			g_chief_cache.slots[k].seen = 0;
		return 0;
	}
	if (is_campaign_map != 1)
		return 0;

	int far_lod_on = rt_mesh_refine_chief_far_lod_enabled();
	int cnt = 0;
	for (int k = 0; k < 4 && cnt < RT_CHIEF_MAX_RETRO; k++)
	{
		struct chief_lod_slot *sl = &g_chief_cache.slots[k];
		if (!sl->seen || sl->upgraded || !chief_can_build_lod(k, far_lod_on))
			continue;
		if (!chief_check_material_names(sl->armor_mat, sl->visor_mat, material_name_fn, material_name_user))
		{
			sl->seen = 0;
			continue;
		}
		if (chief_build_upgrade_for_lod(k, far_lod_on, &out_upgrades[cnt]))
		{
			sl->upgraded = 1;
			cnt++;
		}
	}
	*out_count = cnt;
	return cnt > 0 ? 1 : 0;
}
