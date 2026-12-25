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
#include "rt_handoff_manifest.h"
#if defined(HALO_VULKAN) || defined(RT_FP_RECIPES_LINKED)
#include "rt_recipe_pistol_r42.h"
#include "rt_recipe_sniper_r9.h"
#endif

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__linux__)
#include <dlfcn.h>
#include <unistd.h>
#endif

#if !defined(HALO_VULKAN) && !defined(RT_HANDOFF_LINKED)
/* Standalone build (e.g. tools/test_rt_mesh_refine.py compiling rt_mesh_refine.c
 * without rt_handoff_manifest.c): query the compiled built-in table directly. */
#include "rt_handoff_builtin.inc"

static int rtm_ho_eq_ci(const char *a, const char *b)
{
	if (!a || !b) return 0;
	while (*a && *b)
	{
		unsigned char ca = (unsigned char)*a++;
		unsigned char cb = (unsigned char)*b++;
		if (ca == '\\') ca = '/';
		if (cb == '\\') cb = '/';
		if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca - 'A' + 'a');
		if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb - 'A' + 'a');
		if (ca != cb) return 0;
	}
	return *a == '\0' && *b == '\0';
}

static uint32_t rtm_handoff_asset_count(void)
{
	return RT_HANDOFF_BUILTIN_ASSET_COUNT;
}

static const struct rt_handoff_asset_record *rtm_handoff_asset_at(uint32_t index)
{
	if (index >= RT_HANDOFF_BUILTIN_ASSET_COUNT) return NULL;
	return &g_rt_handoff_builtin_assets[index];
}

static const struct rt_handoff_asset_record *rtm_handoff_find_by_tag(const char *tag_path)
{
	for (uint32_t i = 0u; i < RT_HANDOFF_BUILTIN_ASSET_COUNT; i++)
		if (rtm_ho_eq_ci(g_rt_handoff_builtin_assets[i].tag_path, tag_path))
			return &g_rt_handoff_builtin_assets[i];
	return NULL;
}

static const struct rt_handoff_asset_record *rtm_handoff_find_by_tag_variant(
	const char *tag_path,
	uint32_t variant)
{
	const struct rt_handoff_asset_record *any_match = NULL;
	for (uint32_t i = 0u; i < RT_HANDOFF_BUILTIN_ASSET_COUNT; i++)
	{
		const struct rt_handoff_asset_record *a = &g_rt_handoff_builtin_assets[i];
		if (!rtm_ho_eq_ci(a->tag_path, tag_path))
			continue;
		if (a->variant == variant)
			return a;
		if (a->variant == RT_HANDOFF_VARIANT_ANY && !any_match)
			any_match = a;
	}
	return any_match;
}

static const struct rt_handoff_asset_record *rtm_handoff_find_by_recipe(uint32_t recipe_kind)
{
	if (recipe_kind == 0u) return NULL;
	for (uint32_t i = 0u; i < RT_HANDOFF_BUILTIN_ASSET_COUNT; i++)
		if (g_rt_handoff_builtin_assets[i].recipe_kind == recipe_kind)
			return &g_rt_handoff_builtin_assets[i];
	return NULL;
}
#else
static uint32_t rtm_handoff_asset_count(void)
{
	return rt_handoff_asset_count();
}

static const struct rt_handoff_asset_record *rtm_handoff_asset_at(uint32_t index)
{
	return rt_handoff_asset_at(index);
}

static const struct rt_handoff_asset_record *rtm_handoff_find_by_tag(const char *tag_path)
{
	return rt_handoff_find_by_tag(tag_path);
}

static const struct rt_handoff_asset_record *rtm_handoff_find_by_tag_variant(
	const char *tag_path,
	uint32_t variant)
{
	return rt_handoff_find_by_tag_variant(tag_path, variant);
}

static const struct rt_handoff_asset_record *rtm_handoff_find_by_recipe(uint32_t recipe_kind)
{
	return rt_handoff_find_by_recipe(recipe_kind);
}
#endif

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
	free(mesh->ao);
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
		int       need_ao = (mesh->has_ao || mesh->ao) ? 1 : 0;
		float    *na = NULL;
		if (need_ao)
		{
			na = (float *)realloc(mesh->ao, (size_t)cap * sizeof(float));
			if (na) mesh->ao = na;
		}
		if (np) mesh->pos = np;
		if (nn) mesh->nrm = nn;
		if (nt) mesh->tan = nt;
		if (nb) mesh->bin = nb;
		if (nu) mesh->uv  = nu;
		if (n2) mesh->nodes2 = n2;
		if (nw) mesh->weights2 = nw;
		if (!np || !nn || !nt || !nb || !nu || !n2 || !nw || (need_ao && !na))
			return 0;
		mesh->vcap = cap;
	}
	if (mesh->has_ao && !mesh->ao && mesh->vcap > 0u)
	{
		mesh->ao = (float *)malloc((size_t)mesh->vcap * sizeof(float));
		if (!mesh->ao)
			return 0;
		for (uint32_t i = 0u; i < mesh->vcount; i++)
			mesh->ao[i] = -1.0f;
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
	double   *rot_areas    = (double *)malloc((size_t)num_poses * (size_t)active_count * 3u * sizeof(double));
	double   *rot_norms    = (double *)malloc((size_t)num_poses * (size_t)active_count * sizeof(double));
	double   *orig_rot_rat = (double *)malloc((size_t)num_poses * (size_t)active_count * sizeof(double));
	double   *posed_tmp    = (double *)malloc((size_t)vcount * 3u * sizeof(double));
	uint8_t  *bad_pos_mark = (uint8_t *)malloc((size_t)npos);
	double   *bad_pts      = (double *)malloc((size_t)npos * 3u * sizeof(double));
	if (!vert_remap || !used_verts || !af_idx || !orig_areas || !orig_norms ||
		!rot_areas || !rot_norms || !orig_rot_rat ||
		!posed_tmp || !bad_pos_mark || !bad_pts)
	{
		free(vert_remap); free(used_verts); free(af_idx);
		free(orig_areas); free(orig_norms); free(rot_areas); free(rot_norms); free(orig_rot_rat);
		free(posed_tmp); free(bad_pos_mark); free(bad_pts); free(active_faces);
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
			double a[3], a_bind[3], a_rot[3], m[3][3];
			uint32_t f = active_faces[i];
			size_t base = (size_t)p * (size_t)active_count + (size_t)i;
			v3_tri_area(&posed_tmp[af_idx[i * 3u + 0u] * 3u],
			            &posed_tmp[af_idx[i * 3u + 1u] * 3u],
			            &posed_tmp[af_idx[i * 3u + 2u] * 3u], a);
			orig_areas[base * 3u + 0u] = a[0];
			orig_areas[base * 3u + 1u] = a[1];
			orig_areas[base * 3u + 2u] = a[2];
			orig_norms[base] = v3_dot(a, a);

			/* Also compute rotated bind-surface area vector so displacement
			 * cannot introduce a fold relative to the rotated bind orientation. */
			v3_tri_area(verts[faces[f * 3u + 0u]].p,
			            verts[faces[f * 3u + 1u]].p,
			            verts[faces[f * 3u + 2u]].p, a_bind);
			memset(m, 0, sizeof(m));
			for (int c = 0; c < 3; c++)
			{
				const struct rt_refine_vert_d *vc = &verts[faces[f * 3u + (uint32_t)c]];
				double w0 = vc->w0, w1 = vc->w1;
				int n0 = vc->n0, n1 = vc->n1;
				if (n1 < 0 || w1 <= 0.0) { w0 = 1.0; w1 = 0.0; n1 = n0; }
				for (int r = 0; r < 3; r++)
					for (int col = 0; col < 3; col++)
						m[r][col] += (1.0 / 3.0) * (w0 * pm[n0][r][col] + w1 * pm[n1][r][col]);
			}
			for (int r = 0; r < 3; r++)
				a_rot[r] = m[r][0] * a_bind[0] + m[r][1] * a_bind[1] + m[r][2] * a_bind[2];
			rot_areas[base * 3u + 0u] = a_rot[0];
			rot_areas[base * 3u + 1u] = a_rot[1];
			rot_areas[base * 3u + 2u] = a_rot[2];
			rot_norms[base] = v3_dot(a_rot, a_rot);
			orig_rot_rat[base] = (rot_norms[base] > 1e-18) ? (v3_dot(a, a_rot) / rot_norms[base]) : 0.0;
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
				int is_bad = (ratio < min_ratio_target);
				if (rot_norms[base] > 1e-18 && orig_rot_rat[base] > 0.0)
				{
					double rot_ratio = v3_dot(a, &rot_areas[base * 3u]) / rot_norms[base];
					if (rot_ratio <= 0.0 ||
						(orig_rot_rat[base] >= min_ratio_target && rot_ratio < min_ratio_target))
					{
						is_bad = 1;
						if (rot_ratio < iter_min_ratio)
							iter_min_ratio = rot_ratio;
					}
				}
				if (is_bad)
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
			free(orig_areas); free(orig_norms); free(rot_areas); free(rot_norms); free(orig_rot_rat);
			free(posed_tmp); free(bad_pos_mark); free(bad_pts); free(active_faces);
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
	free(orig_areas); free(orig_norms); free(rot_areas); free(rot_norms); free(orig_rot_rat);
	free(posed_tmp); free(bad_pos_mark); free(bad_pts); free(active_faces);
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

/* Orient triangles to target winding_mode (CW or CCW) while preserving
 * topological manifold consistency across every consistently-oriented
 * edge-connected component. Closed manifold components use their exact
 * signed volume (immune to noisy crease vertex normals); open sheets use
 * area-weighted component normal agreement. Never flips individual crease
 * triangles out of sync with their manifold neighbors. */
static void rtm_orient_tris_manifold(
	const float *pos,
	const float *nrm,
	uint32_t vcount,
	uint32_t *tris,
	uint32_t tcount,
	int winding_mode)
{
	if (!pos || !tris || !vcount || !tcount ||
		(winding_mode != RT_REFINE_WINDING_CW && winding_mode != RT_REFINE_WINDING_CCW))
		return;

	/* 1. Weld vertices by 3D position (1e-5 WU = ~0.03 mm) in O(V) */
	uint64_t hcap = 64u;
	while (hcap < (uint64_t)vcount * 2u)
		hcap <<= 1;
	uint64_t hmask = hcap - 1u;
	int64_t  *head    = (int64_t *)malloc((size_t)hcap * sizeof(int64_t));
	int64_t  *next    = (int64_t *)malloc((size_t)vcount * sizeof(int64_t));
	uint32_t *weld_ix = (uint32_t *)malloc((size_t)vcount * sizeof(uint32_t));
	double   *wpos    = (double *)malloc((size_t)vcount * 3u * sizeof(double));

	uint64_t ecap = 64u;
	while (ecap < (uint64_t)tcount * 6u)
		ecap <<= 1;
	uint64_t emask = ecap - 1u;
	struct rtm_edge_slot *etbl = (struct rtm_edge_slot *)calloc((size_t)ecap, sizeof(*etbl));
	uint64_t *he_slot = (uint64_t *)malloc((size_t)tcount * 3u * sizeof(uint64_t));
	uint8_t  *visited = (uint8_t *)calloc((size_t)tcount, 1u);
	uint32_t *queue   = (uint32_t *)malloc((size_t)tcount * sizeof(uint32_t));

	if (!head || !next || !weld_ix || !wpos || !etbl || !he_slot || !visited || !queue)
	{
		free(head); free(next); free(weld_ix); free(wpos);
		free(etbl); free(he_slot); free(visited); free(queue);
		/* OOM fallback: per-triangle normal agreement */
		if (!nrm) return;
		for (uint32_t t = 0; t < tcount; t++)
		{
			uint32_t i0 = tris[t * 3u + 0u], i1 = tris[t * 3u + 1u], i2 = tris[t * 3u + 2u];
			double p0[3] = { pos[i0 * 3u + 0u], pos[i0 * 3u + 1u], pos[i0 * 3u + 2u] };
			double p1[3] = { pos[i1 * 3u + 0u], pos[i1 * 3u + 1u], pos[i1 * 3u + 2u] };
			double p2[3] = { pos[i2 * 3u + 0u], pos[i2 * 3u + 1u], pos[i2 * 3u + 2u] };
			double g[3];
			double navg[3] = {
				(double)nrm[i0 * 3u + 0u] + (double)nrm[i1 * 3u + 0u] + (double)nrm[i2 * 3u + 0u],
				(double)nrm[i0 * 3u + 1u] + (double)nrm[i1 * 3u + 1u] + (double)nrm[i2 * 3u + 1u],
				(double)nrm[i0 * 3u + 2u] + (double)nrm[i1 * 3u + 2u] + (double)nrm[i2 * 3u + 2u]
			};
			v3_tri_area(p0, p1, p2, g);
			double d = v3_dot(g, navg);
			if ((winding_mode == RT_REFINE_WINDING_CW && d > 0.0) ||
				(winding_mode == RT_REFINE_WINDING_CCW && d < 0.0))
			{
				tris[t * 3u + 1u] = i2;
				tris[t * 3u + 2u] = i1;
			}
		}
		return;
	}

	for (uint64_t i = 0; i < hcap; i++)
		head[i] = -1;

	int64_t npos = 0;
	for (uint32_t i = 0; i < vcount; i++)
	{
		double px = (double)pos[i * 3u + 0u];
		double py = (double)pos[i * 3u + 1u];
		double pz = (double)pos[i * 3u + 2u];
		int64_t kx = (int64_t)floor(px * 1e4 + 0.5);
		int64_t ky = (int64_t)floor(py * 1e4 + 0.5);
		int64_t kz = (int64_t)floor(pz * 1e4 + 0.5);
		int64_t found = -1;

		for (int dx = -1; dx <= 1 && found < 0; dx++)
		{
			for (int dy = -1; dy <= 1 && found < 0; dy++)
			{
				for (int dz = -1; dz <= 1 && found < 0; dz++)
				{
					uint64_t slot = rtm_hash_pos_key(kx + dx, ky + dy, kz + dz) & hmask;
					int64_t cur = head[slot];
					while (cur >= 0)
					{
						if (fabs(wpos[cur * 3 + 0] - px) <= 1e-5 &&
							fabs(wpos[cur * 3 + 1] - py) <= 1e-5 &&
							fabs(wpos[cur * 3 + 2] - pz) <= 1e-5)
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
			weld_ix[i] = (uint32_t)found;
		}
		else
		{
			uint64_t slot = rtm_hash_pos_key(kx, ky, kz) & hmask;
			wpos[npos * 3 + 0] = px;
			wpos[npos * 3 + 1] = py;
			wpos[npos * 3 + 2] = pz;
			weld_ix[i] = (uint32_t)npos;
			next[npos] = head[slot];
			head[slot] = npos;
			npos++;
		}
	}

	/* 2. Build welded undirected edge adjacency table */
	for (uint32_t t = 0; t < tcount; t++)
	{
		for (uint32_t e = 0; e < 3u; e++)
		{
			uint32_t va = tris[t * 3u + e];
			uint32_t vb = tris[t * 3u + ((e + 1u) % 3u)];
			uint32_t wa = weld_ix[va];
			uint32_t wb = weld_ix[vb];
			int64_t  he = (int64_t)t * 3 + (int64_t)e;
			if (wa == wb)
			{
				he_slot[he] = UINT64_MAX;
				continue;
			}
			uint64_t slot = rtm_edge_find_or_insert(etbl, emask, wa, wb, NULL);
			he_slot[he] = slot;
			if (etbl[slot].count == 0u)
				etbl[slot].he0 = he;
			else if (etbl[slot].count == 1u)
				etbl[slot].he1 = he;
			etbl[slot].count++;
		}
	}

	/* 3. BFS over consistently-oriented manifold edge-connected components */
	for (uint32_t start = 0; start < tcount; start++)
	{
		if (visited[start])
			continue;
		uint32_t qh = 0u, qt = 0u;
		uint32_t open_or_nm = 0u;
		double vol6 = 0.0;
		double sum_dot = 0.0;

		visited[start] = 1u;
		queue[qt++] = start;

		while (qh < qt)
		{
			uint32_t t = queue[qh++];
			uint32_t i0 = tris[t * 3u + 0u];
			uint32_t i1 = tris[t * 3u + 1u];
			uint32_t i2 = tris[t * 3u + 2u];
			double p0[3] = { pos[i0 * 3u + 0u], pos[i0 * 3u + 1u], pos[i0 * 3u + 2u] };
			double p1[3] = { pos[i1 * 3u + 0u], pos[i1 * 3u + 1u], pos[i1 * 3u + 2u] };
			double p2[3] = { pos[i2 * 3u + 0u], pos[i2 * 3u + 1u], pos[i2 * 3u + 2u] };

			vol6 += p0[0] * (p1[1] * p2[2] - p1[2] * p2[1])
			      + p0[1] * (p1[2] * p2[0] - p1[0] * p2[2])
			      + p0[2] * (p1[0] * p2[1] - p1[1] * p2[0]);
			if (nrm)
			{
				double g[3];
				double navg[3] = {
					(double)nrm[i0 * 3u + 0u] + (double)nrm[i1 * 3u + 0u] + (double)nrm[i2 * 3u + 0u],
					(double)nrm[i0 * 3u + 1u] + (double)nrm[i1 * 3u + 1u] + (double)nrm[i2 * 3u + 1u],
					(double)nrm[i0 * 3u + 2u] + (double)nrm[i1 * 3u + 2u] + (double)nrm[i2 * 3u + 2u]
				};
				v3_tri_area(p0, p1, p2, g);
				sum_dot += v3_dot(g, navg);
			}

			for (uint32_t e = 0; e < 3u; e++)
			{
				uint64_t slot = he_slot[(size_t)t * 3u + e];
				if (slot == UINT64_MAX)
				{
					open_or_nm++;
					continue;
				}
				const struct rtm_edge_slot *es = &etbl[slot];
				if (es->count != 2u || es->he0 < 0 || es->he1 < 0)
				{
					open_or_nm++;
					continue;
				}
				int64_t cur_he = (int64_t)t * 3 + (int64_t)e;
				int64_t nb_he = (es->he0 == cur_he) ? es->he1 : es->he0;
				uint32_t nb = (uint32_t)(nb_he / 3);
				uint32_t nbe = (uint32_t)(nb_he % 3);
				uint32_t wa0 = weld_ix[tris[t * 3u + e]];
				uint32_t wb0 = weld_ix[tris[t * 3u + ((e + 1u) % 3u)]];
				uint32_t wa1 = weld_ix[tris[nb * 3u + nbe]];
				uint32_t wb1 = weld_ix[tris[nb * 3u + ((nbe + 1u) % 3u)]];
				/* Traverse only across consistently-oriented manifold edges */
				if (!(wa0 == wb1 && wb0 == wa1))
				{
					open_or_nm++;
					continue;
				}
				if (!visited[nb])
				{
					visited[nb] = 1u;
					queue[qt++] = nb;
				}
			}
		}

		int is_ccw = (open_or_nm == 0u && fabs(vol6) > 1e-12)
			? (vol6 > 0.0)
			: (sum_dot >= 0.0);
		if ((winding_mode == RT_REFINE_WINDING_CW && is_ccw) ||
			(winding_mode == RT_REFINE_WINDING_CCW && !is_ccw))
		{
			for (uint32_t qi = 0; qi < qt; qi++)
			{
				uint32_t t = queue[qi];
				uint32_t tmp = tris[t * 3u + 1u];
				tris[t * 3u + 1u] = tris[t * 3u + 2u];
				tris[t * 3u + 2u] = tmp;
			}
		}
	}

	free(head); free(next); free(weld_ix); free(wpos);
	free(etbl); free(he_slot); free(visited); free(queue);
}

void rt_mesh_set_winding(struct rt_refine_mesh *mesh, int winding_mode)
{
	if (!mesh || (winding_mode != RT_REFINE_WINDING_CW && winding_mode != RT_REFINE_WINDING_CCW))
		return;
	rtm_orient_tris_manifold(mesh->pos, mesh->nrm, mesh->vcount, mesh->tris, mesh->tcount, winding_mode);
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

static void chief_tier_config_for(int tier, struct chief_tier_config *out)
{
	*out = g_chief_tier_configs[tier];
	if (tier < 0 || tier >= RT_CHIEF_TIER_COUNT)
		return;
	const struct rt_handoff_asset_record *ha = rtm_handoff_find_by_tag("characters/cyborg/cyborg");
	if (ha)
	{
		const struct rt_handoff_lod_tier *lt = &ha->lods[tier];
		if (lt->param_waist > 0.0f || lt->param_collar > 0.0f)
		{
			out->waist   = (double)lt->param_waist;
			out->collar  = (double)lt->param_collar;
			out->joint   = (double)lt->param_joint;
			out->crown   = (double)lt->param_crown;
			out->intakes = (double)lt->param_intakes;
		}
	}
}

int rt_mesh_refine_chief_far_lod_enabled(void)
{
	const char *env = getenv("HALO_ACTOR_CHIEF_FAR_LOD");
	if (env && env[0])
		return strcmp(env, "1") == 0 ? 1 : 0;
	const struct rt_handoff_asset_record *ha = rtm_handoff_find_by_tag("characters/cyborg/cyborg");
	if (ha)
	{
		if ((ha->flags & RT_HANDOFF_ASSET_FAR_ENABLED) != 0u ||
			(ha->lods[RT_CHIEF_TIER_FAR].flags & RT_HANDOFF_LOD_ENABLED) != 0u)
			return 1;
	}
	return 0;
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
	/* Compose child local bend under its parent transform (T_child = T_parent * Q_local)
	 * so parent and child map the shared joint pivot to the exact same 3D world point. */
	for (int i = 0; i < group_count; i++)
		mat4_mul(pose_mats[group[i]], q, pose_mats[group[i]]);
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

#include "chief_knee.inc"

/* Original welded bind coordinates in WU * 1000, before shell displacement.
 * Search a full 0.1 mm ball, including points across quantization boundaries. */
static int chief_knee_key(int tier, const double *p)
{
	const struct chief_knee_delta *data = chief_knees[tier].data;
	const double radius = 0.1 / 3.048;
	const double scale = 10000.0;
	uint32_t lo = 0, hi = chief_knees[tier].count;
	int match = -1;
	if (!(p[0] >= data[0].x / scale - radius && p[0] <= data[hi-1].x / scale + radius))
		return -1;
	while (lo < hi)
	{
		uint32_t mid = lo + (hi - lo) / 2;
		if (data[mid].x / scale < p[0] - radius) lo = mid + 1;
		else hi = mid;
	}
	for (uint32_t k = lo; k < chief_knees[tier].count; ++k)
	{
		double dx = data[k].x / scale - p[0];
		double dy = data[k].y / scale - p[1];
		double dz = data[k].z / scale - p[2];
		if (dx > radius) break;
		if (dx*dx + dy*dy + dz*dz <= radius*radius)
		{
			if (match >= 0) return -2;
			match = (int)k;
		}
	}
	return match;
}

/* Validate all keys and seam copies before committing any weights. */
static int chief_fit_knee(int tier, struct rt_refine_vert_d *verts, uint32_t count,
	const double *pos, const uint32_t *ix, uint32_t npos)
{
	uint32_t hits = 0, copies = 0;
	uint8_t seen[CHIEF_KNEE_MAX_KEYS] = {0};
	if (tier < 0 || tier > 2) return 0;
	const struct chief_knee_delta *data = chief_knees[tier].data;
	int *keys = (int *)malloc((size_t)npos * sizeof(*keys));
	if (!keys) return 0;
	for (uint32_t i = 0; i < npos; ++i)
	{
		int k = chief_knee_key(tier, pos + 3u*i);
		if (k == -2 || (k >= 0 && seen[k])) goto reject;
		keys[i] = k;
		if (k >= 0)
		{
			seen[k] = 1;
			++hits;
		}
	}
	if (hits != chief_knees[tier].count) goto reject;
	for (uint32_t i = 0; i < count; ++i)
	{
		int k = keys[ix[i]];
		if (k < 0) continue;
		int16_t thigh = data[k].thigh;
		double w = rtm_vert_bone_weight(&verts[i], thigh);
		double calf = rtm_vert_bone_weight(&verts[i], thigh + 3);
		/* Endpoints may be rigid. Canonicalization may reverse the pair. */
		if (!(fabs(w + calf - 1.0) <= 1e-7 &&
		      fabs(w * 65535.0 - data[k].initial) <= 2.0)) goto reject;
	}
	for (uint32_t i = 0; i < count; ++i)
	{
		int k = keys[ix[i]];
		if (k < 0) continue;
		++copies;
		struct rt_refine_vert_d *v = &verts[i];
		int16_t thigh = data[k].thigh;
		double w = rtm_vert_bone_weight(v, thigh) + data[k].delta / 65535.0;
		w = w < 0.0 ? 0.0 : (w > 1.0 ? 1.0 : w);
		rtm_skin_canonicalize(thigh, w, thigh + 3, 1.0 - w, &v->n0, &v->w0, &v->n1, &v->w1);
	}
	fprintf(stderr, "rt_refine: chief_r15 tier=%d knee=matched keys=%u copies=%u\n", tier, hits, copies);
	free(keys);
	return 1;
reject:
	free(keys);
	return 0;
}

static int chief_build_shell(
	const struct chief_build_ctx *ctx,
	const struct rt_chief_source *src,
	int tier,
	struct chief_shell_d *out)
{
	struct chief_tier_config cfg_val;
	chief_tier_config_for(tier, &cfg_val);
	const struct chief_tier_config *cfg = &cfg_val;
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

	if (tier < 3 && !chief_fit_knee(tier, verts, vcount, pos, ix, npos))
		fprintf(stderr, "rt_refine: chief_r15 tier=%d knee=unmatched retained_base_weights=1\n", tier);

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
			/* Indicator caps all use one UV. Keep the dark footprint and recess the lens. */
			if (cap_mat == 66) py = cy + 0.43 * (py - cy);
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
			if (prof[nprof - 1].mat == 66 && r > 0)
				py = cy + (r == 1 ? 0.52 : 0.43) * (py - cy);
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
	static const struct chief_prof_step p_ind[3]       = { { 1.0, -0.5, 60 }, { 0.94, 0.55, 60 }, { 0.82, 0.28, 66 } };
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

	/* Normalize extracted triangles to Halo CW outward winding for Chief R15 builder
	 * while preserving manifold orientation consistency across creases. */
	rtm_orient_tris_manifold(out->pos, out->nrm, out->vcount, out->tris, out->tcount, RT_REFINE_WINDING_CW);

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

static void rtm_pending_clear(void);
static void rtm_fp_cache_reset(void);
static int rtm_env_default_on(const char *name);

static int rtm_chief_map_allowed(int map_scope)
{
	if (map_scope == 1)
		return 1;
	if (map_scope == 2)
		return rtm_env_default_on("HALO_ACTOR_CHIEF_MP_R15");
	return 0;
}

void rt_mesh_refine_reset(void)
{
	chief_owned_part_free(&g_chief_cache.g0_armor);
	chief_owned_part_free(&g_chief_cache.g0_visor);
	chief_owned_part_free(&g_chief_cache.g2_armor);
	chief_owned_part_free(&g_chief_cache.g2_visor);
	chief_ctx_free(&g_chief_cache.ctx);
	memset(&g_chief_cache, 0, sizeof(g_chief_cache));
	rtm_fp_cache_reset();
	rtm_pending_clear();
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

static int chief_build_upgrade_for_lod(int lod, int far_lod_on, int map_scope, struct rt_refine_upgrade *out)
{
	const struct chief_lod_slot *sl = &g_chief_cache.slots[lod];
	int target_tier = (lod == 3) ? (far_lod_on ? RT_CHIEF_TIER_FAR : RT_CHIEF_TIER_CROWD) : lod;
	uint32_t variant = (map_scope == 2) ? RT_HANDOFF_VARIANT_MULTIPLAYER : RT_HANDOFF_VARIANT_CAMPAIGN;
	const struct rt_handoff_asset_record *ha = rtm_handoff_find_by_tag_variant("characters/cyborg/cyborg", variant);
	static const char *const k_tier_names[4] = { "near", "mid", "crowd", "far" };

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
	out->recipe_id = RT_RECIPE_CHIEF_R15;
	out->recipe_name = (map_scope == 2) ? "chief_mp_r15" : "chief_r15";
	out->lod = lod;
	out->node_index = -1;
	out->skinned = 1;
	out->needs_pilot_visor_glass_mat = 0;
	out->old_tris = sl->old_tris;
	out->new_tris = out->mesh.tcount;
	out->opaque_count = out->mesh.tcount;
	out->min_area_ratio = stats.min_area_ratio;
	out->node_count = RT_CHIEF_NODE_COUNT;
	memcpy(out->inverses, sl->inverses, sizeof(sl->inverses));
	snprintf(out->refine_log, sizeof(out->refine_log),
		"rt_refine: tag=characters/cyborg/cyborg variant=%s provider=chief_r15 v%u tier=%s source=retail_procedural match=1 batches=2 rigid_tris=0 skinned_tris=%u fallback=none",
		(map_scope == 2) ? "multiplayer" : "campaign",
		ha ? ha->recipe_version : 15u,
		(target_tier >= 0 && target_tier < 4) ? k_tier_names[target_tier] : "near",
		out->mesh.tcount);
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

static int chief_try_skinned(
	const struct rt_refine_skinned_input *in,
	struct rt_refine_upgrade *out_current,
	int *out_has_current,
	struct rt_refine_upgrade out_retro[RT_CHIEF_MAX_RETRO],
	int *out_retro_count,
	int *out_claimed)
{
	*out_claimed = 0;
	if (!rt_mesh_refine_chief_enabled())
		return 0;
	if (in->node_count != RT_CHIEF_NODE_COUNT || !in->inverses || !in->skin_words)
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

	*out_claimed = 1;
	if (g_chief_cache.rejected_non_campaign)
		return 0;
	if (in->is_campaign_map >= 0 && !rtm_chief_map_allowed(in->is_campaign_map))
	{
		g_chief_cache.rejected_non_campaign = 1;
		return 0;
	}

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

	/* If map scope isn't flushed yet (-1), defer until rt_mesh_refine_flush_pending() */
	if (!rtm_chief_map_allowed(in->is_campaign_map) || !g_chief_cache.ctx_ready)
		return 0;

	int far_lod_on = rt_mesh_refine_chief_far_lod_enabled();
	int any = 0;

	/* Upgrade current LOD if ready */
	if (chief_can_build_lod(lod, far_lod_on))
	{
		if (chief_build_upgrade_for_lod(lod, far_lod_on, in->is_campaign_map, out_current))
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
			if (chief_build_upgrade_for_lod(k, far_lod_on, in->is_campaign_map, &out_retro[rcnt]))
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

/* ============================================================================
 * PART 4: DATA-DRIVEN RECIPE REGISTRY, 64-BIT PN/ACTOR/VEHICLE REFINERS &
 *         UNIFIED PRELOAD PENDING CACHE (WAVE 17D)
 * ============================================================================ */

static int rtm_env_default_on(const char *name)
{
	if (!name || !name[0])
		return 1;
	const char *env = getenv(name);
	return !(env && strcmp(env, "0") == 0);
}

static void rtm_fold_path(const char *src, char *dst, size_t dst_size)
{
	size_t i = 0;
	if (!dst || !dst_size)
		return;
	if (src)
	{
		for (; src[i] && i + 1u < dst_size; i++)
		{
			char c = src[i];
			if (c == '\\') c = '/';
			else if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
			dst[i] = c;
		}
	}
	dst[i] = '\0';
}

static int rtm_str_prefix_ci(const char *str, const char *prefix)
{
	if (!str || !prefix || !prefix[0])
		return 0;
	for (size_t i = 0; prefix[i]; i++)
	{
		char a = str[i], b = prefix[i];
		if (!a) return 0;
		if (a == '\\') a = '/';
		if (b == '\\') b = '/';
		if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
		if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
		if (a != b) return 0;
	}
	return 1;
}

static inline double rtm_fract(double x)
{
	double r = x - floor(x);
	if (r < 0.0) r += 1.0;
	if (r >= 1.0) r = 0.0;
	return r;
}

static inline double rtm_pos_mod(double x, double m)
{
	double r = x - floor(x / m) * m;
	if (r < 0.0) r += m;
	else if (r >= m) r -= m;
	return r;
}

static inline double rtm_smooth_range(double a, double b, double x)
{
	double t = (x - a) / (b - a);
	if (t <= 0.0) return 0.0;
	if (t >= 1.0) return 1.0;
	return t * t * (3.0 - 2.0 * t);
}

/* ---------- Double-precision per-material subpart container ---------- */

struct rtm_subpart_d
{
	struct rt_refine_vert_d *verts;
	uint32_t                *tris;
	uint32_t                 vcount;
	uint32_t                 tcount;
	uint32_t                 vcap;
	uint32_t                 tcap;
	uint16_t                 mat_id;
	int                      is_opaque;
	int                      max_nodes;
	uint8_t                  has_ao;
	char                     osnm_path[256];
};

static void rtm_subpart_free(struct rtm_subpart_d *sp)
{
	if (!sp) return;
	free(sp->verts);
	free(sp->tris);
	memset(sp, 0, sizeof(*sp));
}

static int rtm_subpart_reserve(struct rtm_subpart_d *sp, uint32_t vcap, uint32_t tcap)
{
	if (vcap > sp->vcap)
	{
		uint32_t cap = sp->vcap ? sp->vcap : 256u;
		while (cap < vcap)
		{
			if (cap > (UINT32_MAX >> 1)) { cap = vcap; break; }
			cap <<= 1;
		}
		struct rt_refine_vert_d *nv = (struct rt_refine_vert_d *)realloc(sp->verts, (size_t)cap * sizeof(*nv));
		if (!nv) return 0;
		sp->verts = nv;
		sp->vcap = cap;
	}
	if (tcap > sp->tcap)
	{
		uint32_t cap = sp->tcap ? sp->tcap : 256u;
		while (cap < tcap)
		{
			if (cap > (UINT32_MAX >> 1)) { cap = tcap; break; }
			cap <<= 1;
		}
		uint32_t *nt = (uint32_t *)realloc(sp->tris, (size_t)cap * 3u * sizeof(uint32_t));
		if (!nt) return 0;
		sp->tris = nt;
		sp->tcap = cap;
	}
	return 1;
}

static void rtm_vert_reorth_tbn(struct rt_refine_vert_d *v, const double old_n[3])
{
	double n[3] = { v->n[0], v->n[1], v->n[2] };
	double ot[3] = { v->t[0], v->t[1], v->t[2] };
	double ob[3] = { v->b[0], v->b[1], v->b[2] };
	double cn[3], t[3], b[3];

	if (v3_unit(n) <= 1e-12)
	{
		n[0] = 0.0; n[1] = 0.0; n[2] = 1.0;
	}
	v3_cross(old_n ? old_n : n, ot, cn);
	double hand = (v3_dot(cn, ob) < 0.0) ? -1.0 : 1.0;
	double dnt = v3_dot(n, ot);
	t[0] = ot[0] - n[0] * dnt;
	t[1] = ot[1] - n[1] * dnt;
	t[2] = ot[2] - n[2] * dnt;
	if (v3_unit(t) <= 1e-8)
	{
		double ref[3] = { fabs(n[0]) < 0.9 ? 1.0 : 0.0, fabs(n[0]) < 0.9 ? 0.0 : 1.0, 0.0 };
		v3_cross(n, ref, t);
		if (v3_unit(t) <= 1e-8) { t[0] = 1.0; t[1] = 0.0; t[2] = 0.0; }
	}
	v3_cross(n, t, b);
	b[0] *= hand; b[1] *= hand; b[2] *= hand;
	if (v3_unit(b) <= 1e-8) { b[0] = 0.0; b[1] = 1.0; b[2] = 0.0; }
	memcpy(v->n, n, sizeof(n));
	memcpy(v->t, t, sizeof(t));
	memcpy(v->b, b, sizeof(b));
}

static inline int16_t rtm_vert_dom_node(const struct rt_refine_vert_d *v)
{
	if (v->n1 >= 0 && v->w1 > v->w0 + 1e-5)
		return v->n1;
	if (v->n0 >= 0)
		return v->n0;
	return 0;
}

static int rtm_extract_subpart_range(
	const struct rt_refine_skinned_input *in,
	uint32_t tri_begin,
	uint32_t tri_end,
	uint16_t target_mat,
	int is_opaque, int keep_skin_order,
	struct rtm_subpart_d *out)
{
	memset(out, 0, sizeof(*out));
	out->mat_id = target_mat;
	out->is_opaque = is_opaque;
	out->max_nodes = (in->node_count > 0 && in->node_count <= 64u) ? (int)in->node_count : 1;

	uint32_t tcnt = 0u;
	for (uint32_t t = tri_begin; t < tri_end; t++)
		if (in->tri_materials[t] == target_mat) tcnt++;
	if (!tcnt)
		return 0;

	int64_t *vremap = (int64_t *)malloc((size_t)in->vertex_count * sizeof(int64_t));
	uint32_t *vlist = (uint32_t *)malloc((size_t)in->vertex_count * sizeof(uint32_t));
	if (!vremap || !vlist) { free(vremap); free(vlist); return 0; }
	for (uint32_t i = 0; i < in->vertex_count; i++) vremap[i] = -1;

	if (!rtm_subpart_reserve(out, 256u, tcnt))
	{
		free(vremap); free(vlist);
		return 0;
	}

	uint32_t vcnt = 0u, wt = 0u;
	for (uint32_t t = tri_begin; t < tri_end; t++)
	{
		if (in->tri_materials[t] != target_mat) continue;
		for (uint32_t c = 0; c < 3u; c++)
		{
			uint32_t vi = in->indices[t * 3u + c];
			if (vi >= in->vertex_count) { free(vremap); free(vlist); rtm_subpart_free(out); return 0; }
			if (vremap[vi] < 0)
			{
				vremap[vi] = (int64_t)vcnt;
				vlist[vcnt++] = vi;
			}
			out->tris[wt * 3u + c] = (uint32_t)vremap[vi];
		}
		wt++;
	}
	if (!rtm_subpart_reserve(out, vcnt, tcnt))
	{
		free(vremap); free(vlist); rtm_subpart_free(out);
		return 0;
	}
	out->vcount = vcnt;
	out->tcount = tcnt;

	const struct rtm_packed_rt_vertex *rt_attr = (const struct rtm_packed_rt_vertex *)in->rt_attributes;
	int skinned = (in->skin_words != NULL && in->node_count > 0u);
	for (uint32_t li = 0; li < vcnt; li++)
	{
		uint32_t vi = vlist[li];
		struct rt_refine_vert_d *dv = &out->verts[li];
		dv->p[0] = (double)in->positions[vi * 3u + 0u];
		dv->p[1] = (double)in->positions[vi * 3u + 1u];
		dv->p[2] = (double)in->positions[vi * 3u + 2u];
		if (!isfinite(dv->p[0]) || !isfinite(dv->p[1]) || !isfinite(dv->p[2]))
		{
			dv->p[0] = 0.0; dv->p[1] = 0.0; dv->p[2] = 0.0;
		}
		if (rt_attr)
		{
			float nf[3], tf[3];
			dv->uv[0] = (double)rt_attr[vi].uv[0];
			dv->uv[1] = (double)rt_attr[vi].uv[1];
			rtm_unfold_oct16(rt_attr[vi].normal, nf);
			rtm_unfold_oct16(rt_attr[vi].tangent, tf);
			double sign = (rt_attr[vi].flags & 1u) ? -1.0 : 1.0;
			dv->n[0] = nf[0]; dv->n[1] = nf[1]; dv->n[2] = nf[2];
			dv->t[0] = tf[0]; dv->t[1] = tf[1]; dv->t[2] = tf[2];
			v3_cross(dv->n, dv->t, dv->b);
			dv->b[0] *= sign; dv->b[1] *= sign; dv->b[2] *= sign;
		}
		else
		{
			dv->uv[0] = in->uv ? (double)in->uv[vi * 2u + 0u] : 0.0;
			dv->uv[1] = in->uv ? (double)in->uv[vi * 2u + 1u] : 0.0;
			if (in->nrm) { dv->n[0] = in->nrm[vi * 3u + 0u]; dv->n[1] = in->nrm[vi * 3u + 1u]; dv->n[2] = in->nrm[vi * 3u + 2u]; }
			else { dv->n[0] = 0.0; dv->n[1] = 0.0; dv->n[2] = 1.0; }
			if (in->tan) { dv->t[0] = in->tan[vi * 3u + 0u]; dv->t[1] = in->tan[vi * 3u + 1u]; dv->t[2] = in->tan[vi * 3u + 2u]; }
			else { dv->t[0] = 1.0; dv->t[1] = 0.0; dv->t[2] = 0.0; }
			if (in->bin) { dv->b[0] = in->bin[vi * 3u + 0u]; dv->b[1] = in->bin[vi * 3u + 1u]; dv->b[2] = in->bin[vi * 3u + 2u]; }
			else { v3_cross(dv->n, dv->t, dv->b); }
		}
		rtm_vert_reorth_tbn(dv, dv->n);

		if (skinned)
		{
			uint32_t nw = in->skin_words[vi * 2u + 0u];
			float w0 = 1.0f;
			memcpy(&w0, &in->skin_words[vi * 2u + 1u], 4u);
			if (!isfinite(w0)) w0 = 1.0f;
			w0 = (float)rtm_clamp((double)w0, 0.0, 1.0);
			int16_t n0 = (int16_t)(nw & 0xFFu);
			int16_t n1 = (int16_t)((nw >> 8) & 0xFFu);
			if (n0 >= (int16_t)in->node_count) n0 = 0;
			if (n1 >= (int16_t)in->node_count) n1 = n0;
			if (keep_skin_order)
			{
				dv->n0 = n0;
				dv->n1 = n1;
				dv->w0 = w0;
				dv->w1 = 1.0 - w0;
			}
			else
				rtm_skin_canonicalize(n0, (double)w0, n1, 1.0 - (double)w0, &dv->n0, &dv->w0, &dv->n1, &dv->w1);
		}
		else
		{
			dv->n0 = 0; dv->n1 = -1; dv->w0 = 1.0; dv->w1 = 0.0;
		}
	}

	free(vremap);
	free(vlist);
	return 1;
}

static int rtm_append_subpart_to_mesh(struct rt_refine_mesh *dst, const struct rtm_subpart_d *sp, int winding_mode)
{
	if (!dst || !sp || !sp->vcount || !sp->tcount)
		return 1;
	uint32_t vbase = dst->vcount;
	uint32_t tbase = dst->tcount;
	int dst_had_ao = dst->has_ao ? 1 : 0;
	if (sp->has_ao > dst->has_ao)
		dst->has_ao = sp->has_ao;
	if (sp->osnm_path[0] && !dst->osnm_path[0])
		snprintf(dst->osnm_path, sizeof(dst->osnm_path), "%s", sp->osnm_path);
	if (!rt_refine_mesh_reserve(dst, vbase + sp->vcount, tbase + sp->tcount))
		return 0;
	if (dst->has_ao && !dst_had_ao && dst->ao)
	{
		for (uint32_t i = 0u; i < vbase; i++)
			dst->ao[i] = -1.0f;
	}

	for (uint32_t i = 0; i < sp->vcount; i++)
	{
		const struct rt_refine_vert_d *sv = &sp->verts[i];
		uint32_t vi = vbase + i;
		double n[3] = { sv->n[0], sv->n[1], sv->n[2] };
		double t[3] = { sv->t[0], sv->t[1], sv->t[2] };
		double b[3] = { sv->b[0], sv->b[1], sv->b[2] };
		if (v3_unit(n) <= 1e-12) { n[0] = 0.0; n[1] = 0.0; n[2] = 1.0; }
		if (sp->has_ao == 2u)
		{
			/* Preserve raw OSNM UV2 [0,1] untouched (do NOT Gram-Schmidt or normalize). */
			b[0] = 0.0; b[1] = 0.0; b[2] = 1.0;
		}
		else
		{
			double dnt = v3_dot(n, t);
			t[0] -= n[0] * dnt; t[1] -= n[1] * dnt; t[2] -= n[2] * dnt;
			if (v3_unit(t) <= 1e-8)
			{
				double ref[3] = { fabs(n[0]) < 0.9 ? 1.0 : 0.0, fabs(n[0]) < 0.9 ? 0.0 : 1.0, 0.0 };
				v3_cross(n, ref, t);
				v3_unit(t);
			}
			double cn[3];
			v3_cross(n, t, cn);
			double hand = (v3_dot(cn, b) < 0.0) ? -1.0 : 1.0;
			b[0] = cn[0] * hand; b[1] = cn[1] * hand; b[2] = cn[2] * hand;
			v3_unit(b);
		}

		dst->pos[vi * 3u + 0u] = (float)sv->p[0];
		dst->pos[vi * 3u + 1u] = (float)sv->p[1];
		dst->pos[vi * 3u + 2u] = (float)sv->p[2];
		dst->nrm[vi * 3u + 0u] = (float)n[0];
		dst->nrm[vi * 3u + 1u] = (float)n[1];
		dst->nrm[vi * 3u + 2u] = (float)n[2];
		dst->tan[vi * 3u + 0u] = (float)t[0];
		dst->tan[vi * 3u + 1u] = (float)t[1];
		dst->tan[vi * 3u + 2u] = (float)t[2];
		dst->bin[vi * 3u + 0u] = (float)b[0];
		dst->bin[vi * 3u + 1u] = (float)b[1];
		dst->bin[vi * 3u + 2u] = (float)b[2];
		dst->uv[vi * 2u + 0u]  = (float)sv->uv[0];
		dst->uv[vi * 2u + 1u]  = (float)sv->uv[1];

		uint16_t n0 = (sv->n0 >= 0) ? (uint16_t)sv->n0 : 0u;
		uint16_t n1 = (sv->n1 >= 0) ? (uint16_t)sv->n1 : n0;
		float w0 = (float)rtm_clamp(sv->w0, 0.0, 1.0);
		float w1 = 1.0f - w0;
		if (sv->n1 < 0) { w0 = 1.0f; w1 = 0.0f; }
		dst->nodes2[vi * 2u + 0u]   = n0;
		dst->nodes2[vi * 2u + 1u]   = n1;
		dst->weights2[vi * 2u + 0u] = w0;
		dst->weights2[vi * 2u + 1u] = w1;
		if (dst->has_ao && dst->ao)
			dst->ao[vi] = sp->has_ao ? (float)rtm_clamp(sv->ao, 0.0, 1.0) : -1.0f;
	}

	for (uint32_t t = 0; t < sp->tcount; t++)
	{
		uint32_t i0 = vbase + sp->tris[t * 3u + 0u];
		uint32_t i1 = vbase + sp->tris[t * 3u + 1u];
		uint32_t i2 = vbase + sp->tris[t * 3u + 2u];
		if (winding_mode == RT_REFINE_WINDING_CW || winding_mode == RT_REFINE_WINDING_CCW)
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
			if ((winding_mode == RT_REFINE_WINDING_CW && d > 0.0) ||
				(winding_mode == RT_REFINE_WINDING_CCW && d < 0.0))
			{
				uint32_t tmp = i1; i1 = i2; i2 = tmp;
			}
		}
		uint32_t ti = tbase + t;
		dst->tris[ti * 3u + 0u] = i0;
		dst->tris[ti * 3u + 1u] = i1;
		dst->tris[ti * 3u + 2u] = i2;
		dst->mats[ti] = sp->mat_id;
	}
	dst->vcount = vbase + sp->vcount;
	dst->tcount = tbase + sp->tcount;
	return 1;
}

/* ---------- 64-bit Double-Precision Crease-Preserving PN-Triangle Refiner ---------- */

#define RTM_PN_CREASE_COS    0.9063077870366499 /* cos(25 deg) */
#define RTM_PN_WELD_EPS      1.0e-4
#define RTM_PN_EDGE_DAMP     0.55
#define RTM_PN_CENTER_FACTOR 0.25

static inline uint64_t rtm_hash_u64_pair(uint64_t a, uint64_t b)
{
	uint64_t h = (a * 11400714819323198485ULL) ^ (b * 14029467366897019727ULL);
	h ^= h >> 30;
	h *= 0xbf58476d1ce4e5b9ULL;
	h ^= h >> 27;
	return h;
}

/* Position welding keyed by (position, dominant_bone) with tolerance eps */
static int64_t rtm_weld_pos_bone(
	const struct rt_refine_vert_d *verts,
	uint32_t vcount,
	double eps,
	int match_bone,
	uint32_t *out_weld,
	double *out_pos,
	int16_t *out_bone)
{
	double inv_cell = 1.0 / (eps * 2.5);
	uint64_t hcap = 64u;
	while (hcap < (uint64_t)vcount * 2u) hcap <<= 1;
	uint64_t mask = hcap - 1u;
	int64_t *head = (int64_t *)malloc((size_t)hcap * sizeof(int64_t));
	int64_t *next = (int64_t *)malloc((size_t)vcount * sizeof(int64_t));
	if (!head || !next) { free(head); free(next); return -1; }
	for (uint64_t i = 0; i < hcap; i++) head[i] = -1;

	int64_t nw = 0;
	for (uint32_t i = 0; i < vcount; i++)
	{
		double px = verts[i].p[0], py = verts[i].p[1], pz = verts[i].p[2];
		int16_t bone = match_bone ? rtm_vert_dom_node(&verts[i]) : 0;
		int64_t kx = (int64_t)floor(px * inv_cell);
		int64_t ky = (int64_t)floor(py * inv_cell);
		int64_t kz = (int64_t)floor(pz * inv_cell);
		int64_t found = -1;

		for (int dx = -1; dx <= 1 && found < 0; dx++)
		{
			for (int dy = -1; dy <= 1 && found < 0; dy++)
			{
				for (int dz = -1; dz <= 1 && found < 0; dz++)
				{
					uint64_t slot = (rtm_hash_pos_key(kx + dx, ky + dy, kz + dz) ^ ((uint64_t)(uint16_t)bone * 2654435761ULL)) & mask;
					int64_t cur = head[slot];
					while (cur >= 0)
					{
						if ((!match_bone || out_bone[cur] == bone) &&
							fabs(out_pos[cur * 3 + 0] - px) <= eps &&
							fabs(out_pos[cur * 3 + 1] - py) <= eps &&
							fabs(out_pos[cur * 3 + 2] - pz) <= eps)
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
			out_weld[i] = (uint32_t)found;
		}
		else
		{
			uint64_t slot = (rtm_hash_pos_key(kx, ky, kz) ^ ((uint64_t)(uint16_t)bone * 2654435761ULL)) & mask;
			out_pos[nw * 3 + 0] = px;
			out_pos[nw * 3 + 1] = py;
			out_pos[nw * 3 + 2] = pz;
			out_bone[nw] = bone;
			out_weld[i] = (uint32_t)nw;
			next[nw] = head[slot];
			head[slot] = nw;
			nw++;
		}
	}
	free(head);
	free(next);
	return nw;
}

struct rtm_pn_edge
{
	uint32_t w_lo;
	uint32_t w_hi;
	uint32_t adj_count;
	uint32_t tri0;
	uint32_t tri1;
	int      is_crease;
	int      want_mid_split;
	double   b_lo[3];
	double   b_hi[3];
};

static void rtm_pn_edge_add(struct rtm_pn_edge *tab, uint64_t mask, uint32_t wa, uint32_t wb, uint32_t tri)
{
	if (wa == wb) return;
	uint32_t lo = (wa < wb) ? wa : wb;
	uint32_t hi = (wa < wb) ? wb : wa;
	uint64_t slot = rtm_hash_u64_pair(lo, hi) & mask;
	for (;;)
	{
		if (tab[slot].adj_count == 0u)
		{
			tab[slot].w_lo = lo;
			tab[slot].w_hi = hi;
			tab[slot].adj_count = 1u;
			tab[slot].tri0 = tri;
			tab[slot].tri1 = UINT32_MAX;
			return;
		}
		if (tab[slot].w_lo == lo && tab[slot].w_hi == hi)
		{
			if (tab[slot].adj_count == 1u)
				tab[slot].tri1 = tri;
			tab[slot].adj_count++;
			return;
		}
		slot = (slot + 1u) & mask;
	}
}

static const struct rtm_pn_edge *rtm_pn_edge_find(const struct rtm_pn_edge *tab, uint64_t mask, uint32_t wa, uint32_t wb)
{
	if (wa == wb) return NULL;
	uint32_t lo = (wa < wb) ? wa : wb;
	uint32_t hi = (wa < wb) ? wb : wa;
	uint64_t slot = rtm_hash_u64_pair(lo, hi) & mask;
	for (;;)
	{
		if (tab[slot].adj_count == 0u)
			return NULL;
		if (tab[slot].w_lo == lo && tab[slot].w_hi == hi)
			return &tab[slot];
		slot = (slot + 1u) & mask;
	}
}

static void rtm_sort3_i16(int16_t b[3])
{
	if (b[0] > b[1]) { int16_t t = b[0]; b[0] = b[1]; b[1] = t; }
	if (b[1] > b[2]) { int16_t t = b[1]; b[1] = b[2]; b[2] = t; }
	if (b[0] > b[1]) { int16_t t = b[0]; b[0] = b[1]; b[1] = t; }
}

static int rtm_pn_smooth_fan_normal(
	uint32_t weld_id,
	uint32_t seed0,
	uint32_t seed1,
	const double n_ref[3],
	const uint32_t *w_off,
	const uint32_t *w_idx,
	const double *face_area_n,
	const double *face_unit_n,
	double crease_cos,
	double out_n[3])
{
	double acc[3] = { 0.0, 0.0, 0.0 };
	uint32_t begin = w_off[weld_id], end = w_off[weld_id + 1u];
	for (uint32_t i = begin; i < end; i++)
	{
		uint32_t t = w_idx[i];
		const double *un = &face_unit_n[t * 3u];
		if (t == seed0 || t == seed1 || v3_dot(un, n_ref) >= crease_cos)
		{
			acc[0] += face_area_n[t * 3u + 0u];
			acc[1] += face_area_n[t * 3u + 1u];
			acc[2] += face_area_n[t * 3u + 2u];
		}
	}
	if (v3_unit(acc) <= 1e-10)
		return 0;
	memcpy(out_n, acc, sizeof(acc));
	return 1;
}

/* Recompute crease-aware area-weighted smooth FP32 normals & orthonormal TBN */
static int rtm_subpart_recompute_normals_ex(struct rtm_subpart_d *sp, double winding_sign, double crease_cos)
{
	uint32_t vc = sp->vcount, tc = sp->tcount;
	if (vc < 3u || tc < 1u) return 1;

	uint32_t *vw = (uint32_t *)malloc((size_t)vc * sizeof(uint32_t));
	double *wpos = (double *)malloc((size_t)vc * 3u * sizeof(double));
	int16_t *wbone = (int16_t *)malloc((size_t)vc * sizeof(int16_t));
	double *fan = (double *)malloc((size_t)tc * 3u * sizeof(double));
	double *fun = (double *)malloc((size_t)tc * 3u * sizeof(double));
	if (!vw || !wpos || !wbone || !fan || !fun)
	{
		free(vw); free(wpos); free(wbone); free(fan); free(fun);
		return 0;
	}
	int64_t nw = rtm_weld_pos_bone(sp->verts, vc, RTM_PN_WELD_EPS, 1, vw, wpos, wbone);
	if (nw <= 0)
	{
		free(vw); free(wpos); free(wbone); free(fan); free(fun);
		return 0;
	}
	uint32_t *woff = (uint32_t *)calloc((size_t)nw + 1u, sizeof(uint32_t));
	uint32_t *widx = (uint32_t *)malloc((size_t)tc * 3u * sizeof(uint32_t));
	uint32_t *wcur = (uint32_t *)malloc((size_t)nw * sizeof(uint32_t));
	if (!woff || !widx || !wcur)
	{
		free(vw); free(wpos); free(wbone); free(fan); free(fun);
		free(woff); free(widx); free(wcur);
		return 0;
	}
	for (uint32_t t = 0; t < tc; t++)
	{
		uint32_t i0 = sp->tris[t * 3u + 0u];
		uint32_t i1 = sp->tris[t * 3u + 1u];
		uint32_t i2 = sp->tris[t * 3u + 2u];
		double g[3];
		v3_tri_area(sp->verts[i0].p, sp->verts[i1].p, sp->verts[i2].p, g);
		g[0] *= winding_sign; g[1] *= winding_sign; g[2] *= winding_sign;
		fan[t * 3u + 0u] = g[0]; fan[t * 3u + 1u] = g[1]; fan[t * 3u + 2u] = g[2];
		double u[3] = { g[0], g[1], g[2] };
		if (v3_unit(u) <= 1e-12) { u[0] = 0.0; u[1] = 0.0; u[2] = 0.0; }
		fun[t * 3u + 0u] = u[0]; fun[t * 3u + 1u] = u[1]; fun[t * 3u + 2u] = u[2];
		woff[vw[i0] + 1u]++;
		woff[vw[i1] + 1u]++;
		woff[vw[i2] + 1u]++;
	}
	for (int64_t w = 0; w < nw; w++) woff[w + 1] += woff[w];
	memcpy(wcur, woff, (size_t)nw * sizeof(uint32_t));
	for (uint32_t t = 0; t < tc; t++)
	{
		widx[wcur[vw[sp->tris[t * 3u + 0u]]]++] = t;
		widx[wcur[vw[sp->tris[t * 3u + 1u]]]++] = t;
		widx[wcur[vw[sp->tris[t * 3u + 2u]]]++] = t;
	}

	for (uint32_t i = 0; i < vc; i++)
	{
		struct rt_refine_vert_d *v = &sp->verts[i];
		double old_n[3] = { v->n[0], v->n[1], v->n[2] };
		double acc[3] = { 0.0, 0.0, 0.0 };
		uint32_t w = vw[i];
		for (uint32_t k = woff[w]; k < woff[w + 1u]; k++)
		{
			uint32_t t = widx[k];
			const double *un = &fun[t * 3u];
			if (v3_dot(un, old_n) >= crease_cos)
			{
				acc[0] += fan[t * 3u + 0u];
				acc[1] += fan[t * 3u + 1u];
				acc[2] += fan[t * 3u + 2u];
			}
		}
		if (v3_unit(acc) > 1e-10)
		{
			v->n[0] = acc[0]; v->n[1] = acc[1]; v->n[2] = acc[2];
		}
		rtm_vert_reorth_tbn(v, old_n);
	}

	free(vw); free(wpos); free(wbone); free(fan); free(fun);
	free(woff); free(widx); free(wcur);
	return 1;
}

struct rtm_mid_slot
{
	uint32_t v_lo;
	uint32_t v_hi;
	uint32_t first_vert;
};

static uint32_t rtm_mid_lookup_or_insert(
	struct rtm_mid_slot *tab,
	uint64_t mask,
	uint32_t va,
	uint32_t vb,
	uint32_t new_first,
	int *out_inserted)
{
	uint32_t lo = (va < vb) ? va : vb;
	uint32_t hi = (va < vb) ? vb : va;
	uint64_t slot = rtm_hash_u64_pair(lo, hi) & mask;
	for (;;)
	{
		if (tab[slot].first_vert == UINT32_MAX)
		{
			tab[slot].v_lo = lo;
			tab[slot].v_hi = hi;
			tab[slot].first_vert = new_first;
			*out_inserted = 1;
			return new_first;
		}
		if (tab[slot].v_lo == lo && tab[slot].v_hi == hi)
		{
			*out_inserted = 0;
			return tab[slot].first_vert;
		}
		slot = (slot + 1u) & mask;
	}
}

static void rtm_interp_vert_bary(
	const struct rt_refine_vert_d *va,
	const struct rt_refine_vert_d *vb,
	const struct rt_refine_vert_d *vc,
	double u, double v, double w,
	int max_nodes,
	struct rt_refine_vert_d *out)
{
	out->uv[0] = u * va->uv[0] + v * vb->uv[0] + w * vc->uv[0];
	out->uv[1] = u * va->uv[1] + v * vb->uv[1] + w * vc->uv[1];
	for (int d = 0; d < 3; d++)
	{
		out->n[d] = u * va->n[d] + v * vb->n[d] + w * vc->n[d];
		out->t[d] = u * va->t[d] + v * vb->t[d] + w * vc->t[d];
		out->b[d] = u * va->b[d] + v * vb->b[d] + w * vc->b[d];
	}
	if (v3_unit(out->n) <= 1e-12) memcpy(out->n, va->n, sizeof(out->n));
	rtm_vert_reorth_tbn(out, out->n);
	rtm_skin_bary_top2(va, vb, vc, u, v, w, max_nodes, &out->n0, &out->w0, &out->n1, &out->w1);
}

/* mode: 0 = Crowd (1x FP32 polish), 1 = Mid (selective curved PN bisection),
 *       2 = Near (K=2 damped Vlachos PN), 3 = Hero (K=3 damped Vlachos PN)
 * crease_cos <= -1.0 uses default RTM_PN_CREASE_COS (cos 25 deg). */
static int rtm_subpart_pn_refine_ex(struct rtm_subpart_d *sp, int mode, uint32_t max_tris, double crease_cos)
{
	uint32_t vc = sp->vcount, tc = sp->tcount;
	double ccos = (crease_cos > -1.0) ? crease_cos : RTM_PN_CREASE_COS;
	if (vc < 3u || tc < 1u) return 1;

	/* Calibrate winding sign against vertex normals */
	double w_acc = 0.0;
	for (uint32_t t = 0; t < tc; t++)
	{
		uint32_t i0 = sp->tris[t * 3u + 0u], i1 = sp->tris[t * 3u + 1u], i2 = sp->tris[t * 3u + 2u];
		double g[3];
		double na[3] = {
			sp->verts[i0].n[0] + sp->verts[i1].n[0] + sp->verts[i2].n[0],
			sp->verts[i0].n[1] + sp->verts[i1].n[1] + sp->verts[i2].n[1],
			sp->verts[i0].n[2] + sp->verts[i1].n[2] + sp->verts[i2].n[2]
		};
		v3_tri_area(sp->verts[i0].p, sp->verts[i1].p, sp->verts[i2].p, g);
		w_acc += v3_dot(g, na);
	}
	double winding_sign = (w_acc < 0.0) ? -1.0 : 1.0;

	if (mode <= 0)
		return rtm_subpart_recompute_normals_ex(sp, winding_sign, ccos);

	uint32_t *vw = (uint32_t *)malloc((size_t)vc * sizeof(uint32_t));
	double *wpos = (double *)malloc((size_t)vc * 3u * sizeof(double));
	int16_t *wbone = (int16_t *)malloc((size_t)vc * sizeof(int16_t));
	if (!vw || !wpos || !wbone) { free(vw); free(wpos); free(wbone); return 0; }
	int64_t nw = rtm_weld_pos_bone(sp->verts, vc, RTM_PN_WELD_EPS, 1, vw, wpos, wbone);
	if (nw <= 0) { free(vw); free(wpos); free(wbone); return 0; }

	uint64_t ecap = 64u;
	while (ecap < (uint64_t)tc * 8u) ecap <<= 1;
	uint64_t emask = ecap - 1u;

	double *fan = (double *)malloc((size_t)tc * 3u * sizeof(double));
	double *fun = (double *)malloc((size_t)tc * 3u * sizeof(double));
	int16_t (*tbones)[3] = (int16_t (*)[3])malloc((size_t)tc * 3u * sizeof(int16_t));
	uint32_t *woff = (uint32_t *)calloc((size_t)nw + 1u, sizeof(uint32_t));
	uint32_t *widx = (uint32_t *)malloc((size_t)tc * 3u * sizeof(uint32_t));
	uint32_t *wcur = (uint32_t *)malloc((size_t)nw * sizeof(uint32_t));
	struct rtm_pn_edge *edges = (struct rtm_pn_edge *)calloc((size_t)ecap, sizeof(*edges));
	if (!fan || !fun || !tbones || !woff || !widx || !wcur || !edges)
	{
		free(vw); free(wpos); free(wbone); free(fan); free(fun); free(tbones);
		free(woff); free(widx); free(wcur); free(edges);
		return 0;
	}

	for (uint32_t t = 0; t < tc; t++)
	{
		uint32_t wa = vw[sp->tris[t * 3u + 0u]];
		uint32_t wb = vw[sp->tris[t * 3u + 1u]];
		uint32_t wc = vw[sp->tris[t * 3u + 2u]];
		tbones[t][0] = wbone[wa]; tbones[t][1] = wbone[wb]; tbones[t][2] = wbone[wc];
		rtm_sort3_i16(tbones[t]);
		if (wa == wb || wb == wc || wa == wc)
		{
			fan[t * 3u + 0u] = fan[t * 3u + 1u] = fan[t * 3u + 2u] = 0.0;
			fun[t * 3u + 0u] = fun[t * 3u + 1u] = fun[t * 3u + 2u] = 0.0;
			continue;
		}
		double g[3];
		v3_tri_area(&wpos[wa * 3u], &wpos[wb * 3u], &wpos[wc * 3u], g);
		g[0] *= winding_sign; g[1] *= winding_sign; g[2] *= winding_sign;
		fan[t * 3u + 0u] = g[0]; fan[t * 3u + 1u] = g[1]; fan[t * 3u + 2u] = g[2];
		double u[3] = { g[0], g[1], g[2] };
		if (v3_unit(u) <= 1e-12) { u[0] = u[1] = u[2] = 0.0; }
		fun[t * 3u + 0u] = u[0]; fun[t * 3u + 1u] = u[1]; fun[t * 3u + 2u] = u[2];
		woff[wa + 1u]++; woff[wb + 1u]++; woff[wc + 1u]++;
		rtm_pn_edge_add(edges, emask, wa, wb, t);
		rtm_pn_edge_add(edges, emask, wb, wc, t);
		rtm_pn_edge_add(edges, emask, wc, wa, t);
	}
	for (int64_t w = 0; w < nw; w++) woff[w + 1] += woff[w];
	memcpy(wcur, woff, (size_t)nw * sizeof(uint32_t));
	for (uint32_t t = 0; t < tc; t++)
	{
		uint32_t wa = vw[sp->tris[t * 3u + 0u]];
		uint32_t wb = vw[sp->tris[t * 3u + 1u]];
		uint32_t wc = vw[sp->tris[t * 3u + 2u]];
		if (wa == wb || wb == wc || wa == wc) continue;
		widx[wcur[wa]++] = t;
		widx[wcur[wb]++] = t;
		widx[wcur[wc]++] = t;
	}

	uint32_t curved_edges = 0u, mid_split_edges = 0u;
	for (uint64_t s = 0; s < ecap; s++)
	{
		struct rtm_pn_edge *e = &edges[s];
		if (e->adj_count == 0u) continue;
		const double *p0 = &wpos[e->w_lo * 3u];
		const double *p1 = &wpos[e->w_hi * 3u];
		for (int d = 0; d < 3; d++)
		{
			e->b_lo[d] = (2.0 * p0[d] + p1[d]) / 3.0;
			e->b_hi[d] = (p0[d] + 2.0 * p1[d]) / 3.0;
		}
		e->is_crease = 1;
		e->want_mid_split = 0;
		if (e->adj_count != 2u || e->tri0 == UINT32_MAX || e->tri1 == UINT32_MAX)
			continue;
		double dot_fn = v3_dot(&fun[e->tri0 * 3u], &fun[e->tri1 * 3u]);
		if (dot_fn < ccos)
			continue;
		if (tbones[e->tri0][0] != tbones[e->tri1][0] ||
			tbones[e->tri0][1] != tbones[e->tri1][1] ||
			tbones[e->tri0][2] != tbones[e->tri1][2])
			continue;

		e->is_crease = 0;
		double n_ref[3] = {
			fan[e->tri0 * 3u + 0u] + fan[e->tri1 * 3u + 0u],
			fan[e->tri0 * 3u + 1u] + fan[e->tri1 * 3u + 1u],
			fan[e->tri0 * 3u + 2u] + fan[e->tri1 * 3u + 2u]
		};
		if (v3_unit(n_ref) <= 1e-10) continue;
		double n_lo[3], n_hi[3];
		if (!rtm_pn_smooth_fan_normal(e->w_lo, e->tri0, e->tri1, n_ref, woff, widx, fan, fun, ccos, n_lo) ||
			!rtm_pn_smooth_fan_normal(e->w_hi, e->tri0, e->tri1, n_ref, woff, widx, fan, fun, ccos, n_hi))
			continue;

		double dv[3];
		v3_sub(p1, p0, dv);
		double elen = v3_len(dv);
		if (elen <= 1e-7) continue;

		double max_proj = 0.5 * elen;
		double proj_lo = rtm_clamp(v3_dot(dv, n_lo), -max_proj, max_proj) * RTM_PN_EDGE_DAMP;
		double proj_hi = rtm_clamp(-v3_dot(dv, n_hi), -max_proj, max_proj) * RTM_PN_EDGE_DAMP;
		for (int d = 0; d < 3; d++)
		{
			e->b_lo[d] = (2.0 * p0[d] + p1[d] - proj_lo * n_lo[d]) / 3.0;
			e->b_hi[d] = (2.0 * p1[d] + p0[d] - proj_hi * n_hi[d]) / 3.0;
		}
		if (dot_fn < 0.9995 || fabs(proj_lo) > 1e-4 * elen || fabs(proj_hi) > 1e-4 * elen)
			curved_edges++;
		if (dot_fn < 0.996 || fabs(proj_lo) + fabs(proj_hi) > 0.002 * elen)
		{
			e->want_mid_split = 1;
			mid_split_edges++;
		}
	}

	if (curved_edges == 0u || (mode == 1 && mid_split_edges == 0u))
	{
		free(vw); free(wpos); free(wbone); free(fan); free(fun); free(tbones);
		free(woff); free(widx); free(wcur); free(edges);
		return rtm_subpart_recompute_normals_ex(sp, winding_sign, ccos);
	}

	int ok = 1;
	struct rtm_subpart_d dst;
	memset(&dst, 0, sizeof(dst));
	dst.mat_id = sp->mat_id;
	dst.is_opaque = sp->is_opaque;
	dst.max_nodes = sp->max_nodes;

	if (mode == 1)
	{
		/* Mid tier: 1-pass conforming Red-Green curved-edge PN bisection */
		uint64_t mcap = 64u;
		while (mcap < (uint64_t)tc * 6u) mcap <<= 1;
		uint64_t mmask = mcap - 1u;
		struct rtm_mid_slot *mmap = (struct rtm_mid_slot *)malloc((size_t)mcap * sizeof(*mmap));
		if (!mmap || !rtm_subpart_reserve(&dst, vc + tc * 2u, tc * 4u))
		{
			free(mmap); ok = 0; goto pn_done;
		}
		for (uint64_t s = 0; s < mcap; s++) mmap[s].first_vert = UINT32_MAX;
		memcpy(dst.verts, sp->verts, (size_t)vc * sizeof(*dst.verts));
		dst.vcount = vc;

		for (uint32_t t = 0; t < tc; t++)
		{
			uint32_t c[6] = { sp->tris[t * 3u + 0u], sp->tris[t * 3u + 1u], sp->tris[t * 3u + 2u], 0u, 0u, 0u };
			uint32_t wc_arr[3] = { vw[c[0]], vw[c[1]], vw[c[2]] };
			const struct rtm_pn_edge *pe[3];
			unsigned mask_bits = 0u;
			for (int e = 0; e < 3; e++)
			{
				pe[e] = rtm_pn_edge_find(edges, emask, wc_arr[e], wc_arr[(e + 1) % 3]);
				if (pe[e] && pe[e]->want_mid_split)
					mask_bits |= (1u << e);
			}
			if (mask_bits == 0u)
			{
				if (!rtm_subpart_reserve(&dst, dst.vcount, dst.tcount + 1u)) { ok = 0; break; }
				dst.tris[dst.tcount * 3u + 0u] = c[0];
				dst.tris[dst.tcount * 3u + 1u] = c[1];
				dst.tris[dst.tcount * 3u + 2u] = c[2];
				dst.tcount++;
				continue;
			}
			for (int e = 0; e < 3; e++)
			{
				if (!(mask_bits & (1u << e))) continue;
				uint32_t va = c[e], vb = c[(e + 1) % 3];
				int inserted = 0;
				uint32_t mid = rtm_mid_lookup_or_insert(mmap, mmask, va, vb, dst.vcount, &inserted);
				if (inserted)
				{
					if (!rtm_subpart_reserve(&dst, dst.vcount + 1u, dst.tcount + 4u)) { ok = 0; break; }
					struct rt_refine_vert_d mv;
					rtm_interp_vert_bary(&sp->verts[va], &sp->verts[vb], &sp->verts[va], 0.5, 0.5, 0.0, sp->max_nodes, &mv);
					const double *p0 = &wpos[pe[e]->w_lo * 3u];
					const double *p1 = &wpos[pe[e]->w_hi * 3u];
					for (int d = 0; d < 3; d++)
						mv.p[d] = 0.125 * p0[d] + 0.375 * pe[e]->b_lo[d] + 0.375 * pe[e]->b_hi[d] + 0.125 * p1[d];
					dst.verts[dst.vcount++] = mv;
				}
				c[3 + e] = mid;
			}
			if (!ok || !rtm_subpart_reserve(&dst, dst.vcount, dst.tcount + 4u)) { ok = 0; break; }
			if (mask_bits == 1u)
			{
				dst.tris[dst.tcount*3u+0u]=c[0]; dst.tris[dst.tcount*3u+1u]=c[3]; dst.tris[dst.tcount*3u+2u]=c[2]; dst.tcount++;
				dst.tris[dst.tcount*3u+0u]=c[3]; dst.tris[dst.tcount*3u+1u]=c[1]; dst.tris[dst.tcount*3u+2u]=c[2]; dst.tcount++;
			}
			else if (mask_bits == 2u)
			{
				dst.tris[dst.tcount*3u+0u]=c[1]; dst.tris[dst.tcount*3u+1u]=c[4]; dst.tris[dst.tcount*3u+2u]=c[0]; dst.tcount++;
				dst.tris[dst.tcount*3u+0u]=c[4]; dst.tris[dst.tcount*3u+1u]=c[2]; dst.tris[dst.tcount*3u+2u]=c[0]; dst.tcount++;
			}
			else if (mask_bits == 4u)
			{
				dst.tris[dst.tcount*3u+0u]=c[2]; dst.tris[dst.tcount*3u+1u]=c[5]; dst.tris[dst.tcount*3u+2u]=c[1]; dst.tcount++;
				dst.tris[dst.tcount*3u+0u]=c[5]; dst.tris[dst.tcount*3u+1u]=c[0]; dst.tris[dst.tcount*3u+2u]=c[1]; dst.tcount++;
			}
			else if (mask_bits == 3u)
			{
				dst.tris[dst.tcount*3u+0u]=c[3]; dst.tris[dst.tcount*3u+1u]=c[1]; dst.tris[dst.tcount*3u+2u]=c[4]; dst.tcount++;
				dst.tris[dst.tcount*3u+0u]=c[0]; dst.tris[dst.tcount*3u+1u]=c[3]; dst.tris[dst.tcount*3u+2u]=c[4]; dst.tcount++;
				dst.tris[dst.tcount*3u+0u]=c[0]; dst.tris[dst.tcount*3u+1u]=c[4]; dst.tris[dst.tcount*3u+2u]=c[2]; dst.tcount++;
			}
			else if (mask_bits == 6u)
			{
				dst.tris[dst.tcount*3u+0u]=c[4]; dst.tris[dst.tcount*3u+1u]=c[2]; dst.tris[dst.tcount*3u+2u]=c[5]; dst.tcount++;
				dst.tris[dst.tcount*3u+0u]=c[1]; dst.tris[dst.tcount*3u+1u]=c[4]; dst.tris[dst.tcount*3u+2u]=c[5]; dst.tcount++;
				dst.tris[dst.tcount*3u+0u]=c[1]; dst.tris[dst.tcount*3u+1u]=c[5]; dst.tris[dst.tcount*3u+2u]=c[0]; dst.tcount++;
			}
			else if (mask_bits == 5u)
			{
				dst.tris[dst.tcount*3u+0u]=c[5]; dst.tris[dst.tcount*3u+1u]=c[0]; dst.tris[dst.tcount*3u+2u]=c[3]; dst.tcount++;
				dst.tris[dst.tcount*3u+0u]=c[2]; dst.tris[dst.tcount*3u+1u]=c[5]; dst.tris[dst.tcount*3u+2u]=c[3]; dst.tcount++;
				dst.tris[dst.tcount*3u+0u]=c[2]; dst.tris[dst.tcount*3u+1u]=c[3]; dst.tris[dst.tcount*3u+2u]=c[1]; dst.tcount++;
			}
			else
			{
				dst.tris[dst.tcount*3u+0u]=c[0]; dst.tris[dst.tcount*3u+1u]=c[3]; dst.tris[dst.tcount*3u+2u]=c[5]; dst.tcount++;
				dst.tris[dst.tcount*3u+0u]=c[3]; dst.tris[dst.tcount*3u+1u]=c[1]; dst.tris[dst.tcount*3u+2u]=c[4]; dst.tcount++;
				dst.tris[dst.tcount*3u+0u]=c[5]; dst.tris[dst.tcount*3u+1u]=c[4]; dst.tris[dst.tcount*3u+2u]=c[2]; dst.tcount++;
				dst.tris[dst.tcount*3u+0u]=c[3]; dst.tris[dst.tcount*3u+1u]=c[4]; dst.tris[dst.tcount*3u+2u]=c[5]; dst.tcount++;
			}
		}
		free(mmap);
	}
	else
	{
		/* Near/Hero tier: K=2 or K=3 watertight cubic Bezier PN-triangle subdivision */
		int K = (mode >= 3) ? 3 : 2;
		while (K >= 2 && max_tris > 0u && tc * (uint32_t)(K * K) > max_tris)
			K--;
		if (K < 2)
		{
			free(vw); free(wpos); free(wbone); free(fan); free(fun); free(tbones);
			free(woff); free(widx); free(wcur); free(edges);
			return rtm_subpart_recompute_normals_ex(sp, winding_sign, ccos);
		}
		uint32_t out_t = tc * (uint32_t)(K * K);
		uint32_t est_v = vc + tc * (uint32_t)(3 * (K - 1) + ((K - 1) * (K - 2)) / 2);
		uint64_t mcap = 64u;
		while (mcap < (uint64_t)tc * 8u) mcap <<= 1;
		uint64_t mmask = mcap - 1u;
		struct rtm_mid_slot *mmap = (struct rtm_mid_slot *)malloc((size_t)mcap * sizeof(*mmap));
		if (!mmap || !rtm_subpart_reserve(&dst, est_v + 64u, out_t))
		{
			free(mmap); ok = 0; goto pn_done;
		}
		for (uint64_t s = 0; s < mcap; s++) mmap[s].first_vert = UINT32_MAX;
		memcpy(dst.verts, sp->verts, (size_t)vc * sizeof(*dst.verts));
		dst.vcount = vc;

		for (uint32_t t = 0; t < tc; t++)
		{
			uint32_t ia = sp->tris[t * 3u + 0u], ib = sp->tris[t * 3u + 1u], ic = sp->tris[t * 3u + 2u];
			uint32_t wa = vw[ia], wb = vw[ib], wc = vw[ic];
			const double *pa = &wpos[wa * 3u], *pb = &wpos[wb * 3u], *pc = &wpos[wc * 3u];
			double b210[3], b120[3], b021[3], b012[3], b102[3], b201[3], b111[3];
			int all_crease = 1;

			/* Canonical edge control points on welded edges (0 cracks across UV seams) */
			const struct rtm_pn_edge *eab = rtm_pn_edge_find(edges, emask, wa, wb);
			const struct rtm_pn_edge *ebc = rtm_pn_edge_find(edges, emask, wb, wc);
			const struct rtm_pn_edge *eca = rtm_pn_edge_find(edges, emask, wc, wa);

			if (eab)
			{
				if (!eab->is_crease) all_crease = 0;
				if (wa < wb) { memcpy(b210, eab->b_lo, 24u); memcpy(b120, eab->b_hi, 24u); }
				else         { memcpy(b210, eab->b_hi, 24u); memcpy(b120, eab->b_lo, 24u); }
			}
			else for (int d = 0; d < 3; d++) { b210[d] = (2.0*pa[d]+pb[d])/3.0; b120[d] = (pa[d]+2.0*pb[d])/3.0; }

			if (ebc)
			{
				if (!ebc->is_crease) all_crease = 0;
				if (wb < wc) { memcpy(b021, ebc->b_lo, 24u); memcpy(b012, ebc->b_hi, 24u); }
				else         { memcpy(b021, ebc->b_hi, 24u); memcpy(b012, ebc->b_lo, 24u); }
			}
			else for (int d = 0; d < 3; d++) { b021[d] = (2.0*pb[d]+pc[d])/3.0; b012[d] = (pb[d]+2.0*pc[d])/3.0; }

			if (eca)
			{
				if (!eca->is_crease) all_crease = 0;
				if (wc < wa) { memcpy(b102, eca->b_lo, 24u); memcpy(b201, eca->b_hi, 24u); }
				else         { memcpy(b102, eca->b_hi, 24u); memcpy(b201, eca->b_lo, 24u); }
			}
			else for (int d = 0; d < 3; d++) { b102[d] = (2.0*pc[d]+pa[d])/3.0; b201[d] = (pc[d]+2.0*pa[d])/3.0; }

			for (int d = 0; d < 3; d++)
			{
				double vcent = (pa[d] + pb[d] + pc[d]) / 3.0;
				double eavg = (b210[d] + b120[d] + b021[d] + b012[d] + b102[d] + b201[d]) / 6.0;
				b111[d] = all_crease ? vcent : (vcent + (eavg - vcent) * (1.0 + RTM_PN_CENTER_FACTOR));
			}

			/* Build (K+1)x(K+1) grid of vertex indices */
			uint32_t grid[4][4];
			grid[0][0] = ia;
			grid[K][0] = ib;
			grid[0][K] = ic;

			/* Edge subdivisions (shared across triangles sharing exact vertex pair) */
			uint32_t e_va[3] = { ia, ib, ic };
			uint32_t e_vb[3] = { ib, ic, ia };
			const double *ep0[3] = { pa, pb, pc };
			const double *ep1[3] = { pb, pc, pa };
			const double *ec0[3] = { b210, b021, b102 };
			const double *ec1[3] = { b120, b012, b201 };

			for (int e = 0; e < 3; e++)
			{
				int inserted = 0;
				uint32_t base = rtm_mid_lookup_or_insert(mmap, mmask, e_va[e], e_vb[e], dst.vcount, &inserted);
				if (inserted)
				{
					if (!rtm_subpart_reserve(&dst, dst.vcount + (uint32_t)(K - 1), dst.tcount + (uint32_t)(K * K)))
					{
						ok = 0; break;
					}
					int rev = (e_va[e] > e_vb[e]);
					uint32_t v_lo = rev ? e_vb[e] : e_va[e];
					uint32_t v_hi = rev ? e_va[e] : e_vb[e];
					const double *q0 = rev ? ep1[e] : ep0[e];
					const double *q1 = rev ? ep0[e] : ep1[e];
					const double *c0 = rev ? ec1[e] : ec0[e];
					const double *c1 = rev ? ec0[e] : ec1[e];
					for (int s = 1; s < K; s++)
					{
						double f = (double)s / (double)K;
						double g = 1.0 - f;
						struct rt_refine_vert_d mv;
						rtm_interp_vert_bary(&sp->verts[v_lo], &sp->verts[v_hi], &sp->verts[v_lo], g, f, 0.0, sp->max_nodes, &mv);
						for (int d = 0; d < 3; d++)
							mv.p[d] = g*g*g*q0[d] + 3.0*g*g*f*c0[d] + 3.0*g*f*f*c1[d] + f*f*f*q1[d];
						dst.verts[dst.vcount++] = mv;
					}
				}
				int rev = (e_va[e] > e_vb[e]);
				for (int s = 1; s < K; s++)
				{
					uint32_t vi = base + (uint32_t)(rev ? (K - 1 - s) : (s - 1));
					if (e == 0) grid[s][0] = vi;
					else if (e == 1) grid[K - s][s] = vi;
					else grid[0][K - s] = vi;
				}
			}
			if (!ok) break;

			/* Interior vertices (only for K == 3: single center vertex at (1, 1)) */
			if (K == 3)
			{
				if (!rtm_subpart_reserve(&dst, dst.vcount + 1u, dst.tcount + 9u)) { ok = 0; break; }
				struct rt_refine_vert_d cv;
				rtm_interp_vert_bary(&sp->verts[ia], &sp->verts[ib], &sp->verts[ic],
					1.0 / 3.0, 1.0 / 3.0, 1.0 / 3.0, sp->max_nodes, &cv);
				double u = 1.0 / 3.0, v = 1.0 / 3.0, w = 1.0 / 3.0;
				for (int d = 0; d < 3; d++)
				{
					cv.p[d] = u*u*u*pa[d] + v*v*v*pb[d] + w*w*w*pc[d]
						+ 3.0*u*u*v*b210[d] + 3.0*u*v*v*b120[d]
						+ 3.0*v*v*w*b021[d] + 3.0*v*w*w*b012[d]
						+ 3.0*w*w*u*b102[d] + 3.0*w*u*u*b201[d]
						+ 6.0*u*v*w*b111[d];
				}
				grid[1][1] = dst.vcount++;
				dst.verts[grid[1][1]] = cv;
			}

			/* Emit K*K sub-triangles */
			if (!rtm_subpart_reserve(&dst, dst.vcount, dst.tcount + (uint32_t)(K * K))) { ok = 0; break; }
			for (int j = 0; j < K; j++)
			{
				for (int i = 0; i < K - j; i++)
				{
					dst.tris[dst.tcount * 3u + 0u] = grid[i][j];
					dst.tris[dst.tcount * 3u + 1u] = grid[i + 1][j];
					dst.tris[dst.tcount * 3u + 2u] = grid[i][j + 1];
					dst.tcount++;
					if (i + 1 < K - j)
					{
						dst.tris[dst.tcount * 3u + 0u] = grid[i + 1][j];
						dst.tris[dst.tcount * 3u + 1u] = grid[i + 1][j + 1];
						dst.tris[dst.tcount * 3u + 2u] = grid[i][j + 1];
						dst.tcount++;
					}
				}
			}
		}
		free(mmap);
	}

pn_done:
	free(vw); free(wpos); free(wbone); free(fan); free(fun); free(tbones);
	free(woff); free(widx); free(wcur); free(edges);
	if (ok && dst.tcount > 0u)
	{
		rtm_subpart_free(sp);
		*sp = dst;
		return rtm_subpart_recompute_normals_ex(sp, winding_sign, ccos);
	}
	rtm_subpart_free(&dst);
	return ok;
}

static int rtm_subpart_pn_refine(struct rtm_subpart_d *sp, int mode, uint32_t max_tris)
{
	return rtm_subpart_pn_refine_ex(sp, mode, max_tris, -2.0);
}

#include "rt_marine_helmet_r8.inc"
#include "rt_elite_r1.inc"
#include "rt_grunt_r1.inc"

static unsigned rtm_grunt_r1_shader_profile(const char *sname)
{
	char buf[128];
	size_t i = 0u;

	if (!sname || !sname[0])
		return 0u;
	while (sname[i] && i + 1u < sizeof(buf))
	{
		unsigned char c = (unsigned char)sname[i];
		if (c == '\\') c = '/';
		else if (c >= 'A' && c <= 'Z') c = (unsigned char)(c - 'A' + 'a');
		buf[i++] = (char)c;
	}
	buf[i] = '\0';
	if (strcmp(buf, "characters/grunt/shaders/grunt diffuse") == 0)
		return 1u;
	if (strcmp(buf, "characters/grunt/shaders/grunt head and back") == 0)
		return 2u;
	return 0u;
}

static unsigned rtm_elite_r1_shader_profile(const char *sname)
{
	char buf[128];
	size_t i = 0u;

	if (!sname || !sname[0])
		return 0u;
	while (sname[i] && i + 1u < sizeof(buf))
	{
		unsigned char c = (unsigned char)sname[i];
		if (c == '\\') c = '/';
		else if (c >= 'A' && c <= 'Z') c = (unsigned char)(c - 'A' + 'a');
		buf[i++] = (char)c;
	}
	buf[i] = '\0';
	if (strcmp(buf, "characters/elite/shaders/elite arms") == 0)
		return 1u;
	if (strcmp(buf, "characters/elite/shaders/elite head") == 0)
		return 2u;
	if (strcmp(buf, "characters/elite/shaders/elite heada") == 0)
		return 3u;
	return 0u;
}

/* ---------- Pilot R4 Curved Smoked Visor & Elastomer Seal Attachment ---------- */

struct rtm_pilot_ring
{
	double w, h, drop, slope;
};

static void rtm_pilot_superellipse(int j, int n_ang, double *out_bx, double *out_by)
{
	double a = (double)(j % n_ang) * (2.0 * RT_REFINE_PI / (double)n_ang);
	double ca = cos(a), sa = sin(a);
	double c2 = ca * ca, s2 = sa * sa;
	double r6 = pow(c2 * c2 * c2 + s2 * s2 * s2, 1.0 / 6.0);
	if (r6 < 1e-12) r6 = 1.0;
	*out_bx = ca / r6;
	*out_by = sa / r6;
}

static void rtm_pilot_eval_ring(
	double bx, double by,
	double w, double h, double drop, double slope,
	float out_pos[3], float out_nrm[3])
{
	double y = bx * w, z = by * h;
	double y2 = y * y, z2 = z * z;
	double x = 58.40 - 0.0105 * y2 - 0.00000385 * y2 * y2 - 0.018 * z2 - 0.000063 * z2 * z2 - drop;
	double nx = 1.0;
	double ny = 0.021 * y + 0.0000154 * y2 * y;
	double nz = 0.036 * z + 0.000252 * z2 * z;
	double nlen = sqrt(nx * nx + ny * ny + nz * nz);
	if (nlen > 1e-12) { nx /= nlen; ny /= nlen; nz /= nlen; }
	if (slope > 0.0 && w > 1e-6 && h > 1e-6)
	{
		double bx2 = bx * bx, by2 = by * by;
		double ey = (bx2 * bx2 * bx) / w;
		double ez = (by2 * by2 * by) / h;
		double elen = sqrt(ey * ey + ez * ez);
		if (elen > 1e-12)
		{
			ey /= elen; ez /= elen;
			ny += slope * ey; nz += slope * ez;
			nlen = sqrt(nx * nx + ny * ny + nz * nz);
			if (nlen > 1e-12) { nx /= nlen; ny /= nlen; nz /= nlen; }
		}
	}
	out_pos[0] = (float)(x * 0.001);
	out_pos[1] = (float)(y * 0.001);
	out_pos[2] = (float)((z + 584.5) * 0.001);
	out_nrm[0] = (float)nx;
	out_nrm[1] = (float)ny;
	out_nrm[2] = (float)nz;
}

static int rtm_pilot_find_head_node(const struct rt_refine_skinned_input *in)
{
	/* Retail characters/pilot/pilot bip01 head bind-pose pivot (WU): (-0.01099, 0.0, 0.55917) */
	static const double exp_head[3] = { -0.01099, 0.0, 0.55917 };
	if (!in || !in->inverses || in->node_count == 0u || in->node_count > 64u)
		return -1;
	float pivots[64][3];
	rtm_extract_pivots_from_inverses(in->inverses, in->node_count, pivots);
	int best = -1;
	double best_d2 = 0.08 * 0.08;
	for (uint32_t n = 0; n < in->node_count; n++)
	{
		double dx = (double)pivots[n][0] - exp_head[0];
		double dy = (double)pivots[n][1] - exp_head[1];
		double dz = (double)pivots[n][2] - exp_head[2];
		double d2 = dx * dx + dy * dy + dz * dz;
		if (d2 < best_d2)
		{
			best_d2 = d2;
			best = (int)n;
		}
	}
	return best;
}

static int rtm_pilot_append_visor_rim(struct rt_refine_mesh *dst, uint16_t body_mat, uint16_t head_node, int tier)
{
	static const struct rtm_pilot_ring rim_rings[6] = {
		{ 34.51, 12.74, 0.37, 1.25 },
		{ 34.63, 12.84, 0.66, 1.80 },
		{ 34.87, 13.10, 0.67, 1.00 },
		{ 35.10, 13.35, 0.79, 1.50 },
		{ 35.25, 13.48, 1.03, 2.60 },
		{ 35.25, 13.48, 8.00, 11.0 }
	};
	int n_ang = (tier <= 0) ? 32 : ((tier == 1) ? 20 : 12);
	int cols = n_ang + 1;
	uint32_t vc = (uint32_t)(6 * cols);
	uint32_t tc = (uint32_t)(5 * n_ang * 2);
	float *pos = (float *)malloc((size_t)vc * 3u * sizeof(float));
	float *nrm = (float *)malloc((size_t)vc * 3u * sizeof(float));
	float *uv  = (float *)malloc((size_t)vc * 2u * sizeof(float));
	uint32_t *tris = (uint32_t *)malloc((size_t)tc * 3u * sizeof(uint32_t));
	if (!pos || !nrm || !uv || !tris) { free(pos); free(nrm); free(uv); free(tris); return 0; }

	/* Exact actor_human.glsl HUMAN_PROF_PILOT_BODY is_gasket UV island */
	for (int r = 0; r < 6; r++)
	{
		double u_g = (440.0 + 12.0 * ((double)r / 5.0)) / 512.0;
		for (int j = 0; j < cols; j++)
		{
			double bx, by;
			double v_g = (394.0 + 46.0 * ((double)j / (double)n_ang)) / 512.0;
			uint32_t vi = (uint32_t)(r * cols + j);
			rtm_pilot_superellipse(j, n_ang, &bx, &by);
			rtm_pilot_eval_ring(bx, by, rim_rings[r].w, rim_rings[r].h, rim_rings[r].drop, rim_rings[r].slope,
				&pos[vi * 3u], &nrm[vi * 3u]);
			uv[vi * 2u + 0u] = (float)u_g;
			uv[vi * 2u + 1u] = (float)v_g;
		}
	}
	uint32_t ti = 0u;
	for (int r = 0; r < 5; r++)
	{
		uint32_t ba = (uint32_t)(r * cols), bb = (uint32_t)((r + 1) * cols);
		for (int j = 0; j < n_ang; j++)
		{
			tris[ti * 3u + 0u] = ba + (uint32_t)j;
			tris[ti * 3u + 1u] = ba + (uint32_t)j + 1u;
			tris[ti * 3u + 2u] = bb + (uint32_t)j;
			ti++;
			tris[ti * 3u + 0u] = ba + (uint32_t)j + 1u;
			tris[ti * 3u + 1u] = bb + (uint32_t)j + 1u;
			tris[ti * 3u + 2u] = bb + (uint32_t)j;
			ti++;
		}
	}
	struct rt_refine_part_desc pd;
	memset(&pd, 0, sizeof(pd));
	pd.pos = pos; pd.nrm = nrm; pd.uv = uv; pd.tris = tris;
	pd.vcount = vc; pd.tcount = ti;
	pd.material_id = body_mat;
	pd.rigid_node = head_node;
	pd.winding_mode = RT_REFINE_WINDING_CCW;
	int ok = rt_mesh_append_part(dst, &pd);
	free(pos); free(nrm); free(uv); free(tris);
	return ok;
}

static int rtm_pilot_append_visor_pane(struct rt_refine_mesh *dst, uint16_t glass_mat, uint16_t head_node, int tier)
{
	static const struct rtm_pilot_ring pane_rings[6] = {
		{ 34.1 * 0.28, 12.37 * 0.28, 0.0,   0.0  },
		{ 34.1 * 0.56, 12.37 * 0.56, 0.0,   0.0  },
		{ 34.1 * 0.80, 12.37 * 0.80, 0.0,   0.0  },
		{ 34.1 * 1.00, 12.37 * 1.00, 0.0,   0.0  },
		{ 34.36,       12.56,        0.075, 0.46 },
		{ 34.51,       12.74,        0.37,  1.25 }
	};
	int n_ang = (tier <= 0) ? 32 : ((tier == 1) ? 20 : 12);
	uint32_t vc = (uint32_t)(1 + 6 * n_ang);
	uint32_t tc = (uint32_t)(n_ang + 5 * n_ang * 2);
	float *pos = (float *)malloc((size_t)vc * 3u * sizeof(float));
	float *nrm = (float *)malloc((size_t)vc * 3u * sizeof(float));
	float *uv  = (float *)malloc((size_t)vc * 2u * sizeof(float));
	uint32_t *tris = (uint32_t *)malloc((size_t)tc * 3u * sizeof(uint32_t));
	if (!pos || !nrm || !uv || !tris) { free(pos); free(nrm); free(uv); free(tris); return 0; }

	pos[0] = 0.0584f; pos[1] = 0.0f; pos[2] = 0.5845f;
	nrm[0] = 1.0f;    nrm[1] = 0.0f; nrm[2] = 0.0f;
	uv[0]  = 0.5f;    uv[1]  = 0.5f;
	for (int r = 0; r < 6; r++)
	{
		for (int j = 0; j < n_ang; j++)
		{
			double bx, by;
			uint32_t vi = (uint32_t)(1 + r * n_ang + j);
			rtm_pilot_superellipse(j, n_ang, &bx, &by);
			rtm_pilot_eval_ring(bx, by, pane_rings[r].w, pane_rings[r].h, pane_rings[r].drop, pane_rings[r].slope,
				&pos[vi * 3u], &nrm[vi * 3u]);
			uv[vi * 2u + 0u] = (float)(0.5 + 0.45 * (bx * pane_rings[r].w / 35.0));
			uv[vi * 2u + 1u] = (float)(0.5 + 0.45 * (by * pane_rings[r].h / 13.0));
		}
	}
	uint32_t ti = 0u;
	for (int j = 0; j < n_ang; j++)
	{
		int k = (j + 1) % n_ang;
		tris[ti * 3u + 0u] = 0u;
		tris[ti * 3u + 1u] = (uint32_t)(1 + j);
		tris[ti * 3u + 2u] = (uint32_t)(1 + k);
		ti++;
	}
	for (int r = 0; r < 5; r++)
	{
		uint32_t ba = (uint32_t)(1 + r * n_ang), bb = (uint32_t)(1 + (r + 1) * n_ang);
		for (int j = 0; j < n_ang; j++)
		{
			uint32_t k = (uint32_t)((j + 1) % n_ang);
			tris[ti * 3u + 0u] = ba + (uint32_t)j;
			tris[ti * 3u + 1u] = bb + (uint32_t)j;
			tris[ti * 3u + 2u] = ba + k;
			ti++;
			tris[ti * 3u + 0u] = ba + k;
			tris[ti * 3u + 1u] = bb + (uint32_t)j;
			tris[ti * 3u + 2u] = bb + k;
			ti++;
		}
	}
	struct rt_refine_part_desc pd;
	memset(&pd, 0, sizeof(pd));
	pd.pos = pos; pd.nrm = nrm; pd.uv = uv; pd.tris = tris;
	pd.vcount = vc; pd.tcount = ti;
	pd.material_id = glass_mat;
	pd.rigid_node = head_node;
	pd.winding_mode = RT_REFINE_WINDING_CCW;
	int ok = rt_mesh_append_part(dst, &pd);
	free(pos); free(nrm); free(uv); free(tris);
	return ok;
}

/* ---------- Covenant Jackal R4 Refiner (head/eyes/arms + multi-tier shield) ---------- */

enum
{
	RTM_JACKAL_NONE   = 0,
	RTM_JACKAL_HEAD   = 1,
	RTM_JACKAL_EYES   = 2,
	RTM_JACKAL_ARMS   = 3,
	RTM_JACKAL_SHIELD = 4
};

static int rtm_jackal_classify_shader(const char *sname)
{
	if (!sname) return RTM_JACKAL_NONE;
	char folded[256];
	rtm_fold_path(sname, folded, sizeof(folded));
	if (strstr(folded, "jackal shield")) return RTM_JACKAL_SHIELD;
	if (strstr(folded, "jackal head"))   return RTM_JACKAL_HEAD;
	if (strstr(folded, "jackal eyes"))   return RTM_JACKAL_EYES;
	if (strstr(folded, "jackal arms"))   return RTM_JACKAL_ARMS;
	return RTM_JACKAL_NONE;
}

struct rtm_jkl_edge { uint32_t a, b; };

static int rtm_cmp_jkl_edge(const void *pa, const void *pb)
{
	const struct rtm_jkl_edge *a = (const struct rtm_jkl_edge *)pa;
	const struct rtm_jkl_edge *b = (const struct rtm_jkl_edge *)pb;
	if (a->a != b->a) return (a->a < b->a) ? -1 : 1;
	return (a->b < b->b) ? -1 : (a->b > b->b ? 1 : 0);
}

static int rtm_jackal_refine_opaque(struct rtm_subpart_d *sp, int role)
{
	uint32_t vc = sp->vcount, tc = sp->tcount;
	if (vc < 3u || tc < 1u) return 1;

	uint32_t *vg = (uint32_t *)malloc((size_t)vc * sizeof(uint32_t));
	double *gpos = (double *)malloc((size_t)vc * 3u * sizeof(double));
	int16_t *gbone = (int16_t *)malloc((size_t)vc * sizeof(int16_t));
	if (!vg || !gpos || !gbone) { free(vg); free(gpos); free(gbone); return 0; }

	int64_t ng = rtm_weld_pos_bone(sp->verts, vc, 1e-4, 0, vg, gpos, gbone);
	if (ng <= 0) { free(vg); free(gpos); free(gbone); return 0; }

	double *gdelta = (double *)calloc((size_t)ng * 3u, sizeof(double));
	double *init_area = (double *)malloc((size_t)tc * 3u * sizeof(double));
	uint32_t *gcount = (uint32_t *)calloc((size_t)ng, sizeof(uint32_t));
	uint8_t *gsoft = (uint8_t *)calloc((size_t)ng, sizeof(uint8_t));
	if (!gdelta || !init_area || !gcount || !gsoft)
	{
		free(vg); free(gpos); free(gbone); free(gdelta); free(init_area); free(gcount); free(gsoft);
		return 0;
	}
	for (uint32_t i = 0; i < vc; i++) gcount[vg[i]]++;
	for (uint32_t t = 0; t < tc; t++)
	{
		uint32_t i0 = sp->tris[t * 3u + 0u], i1 = sp->tris[t * 3u + 1u], i2 = sp->tris[t * 3u + 2u];
		v3_tri_area(sp->verts[i0].p, sp->verts[i1].p, sp->verts[i2].p, &init_area[t * 3u]);
	}

	if (role == RTM_JACKAL_EYES)
	{
		for (int64_t g = 0; g < ng; g++)
		{
			double px = gpos[g * 3 + 0], py = gpos[g * 3 + 1], pz = gpos[g * 3 + 2];
			double cy = (py >= 0.0) ? 0.0198 : -0.0198;
			double rx = px - 0.0599, ry = py - cy, rz = pz - 0.5857;
			double rlen = sqrt(rx * rx + ry * ry + rz * rz);
			if (rlen > 1e-7 && rlen < 0.05)
			{
				double sc = 0.02127 / rlen;
				gdelta[g * 3 + 0] = 0.88 * (0.0599 + rx * sc - px);
				gdelta[g * 3 + 1] = 0.88 * (cy + ry * sc - py);
				gdelta[g * 3 + 2] = 0.88 * (0.5857 + rz * sc - pz);
			}
		}
	}
	else
	{
		struct rtm_jkl_edge *edges = (struct rtm_jkl_edge *)malloc((size_t)tc * 3u * sizeof(*edges));
		uint8_t *gfixed = (uint8_t *)calloc((size_t)ng, sizeof(uint8_t));
		uint32_t *gsoft_cnt = (uint32_t *)calloc((size_t)ng, sizeof(uint32_t));
		double *gpts = (double *)malloc((size_t)ng * 3u * sizeof(double));
		double *gacc = (double *)malloc((size_t)ng * 3u * sizeof(double));
		double *gw   = (double *)malloc((size_t)ng * sizeof(double));
		if (edges && gfixed && gsoft_cnt && gpts && gacc && gw)
		{
			uint32_t ec = 0u;
			for (uint32_t t = 0; t < tc; t++)
			{
				uint32_t tg[3] = { vg[sp->tris[t * 3u + 0u]], vg[sp->tris[t * 3u + 1u]], vg[sp->tris[t * 3u + 2u]] };
				for (int k = 0; k < 3; k++)
				{
					uint32_t u = tg[k], v = tg[(k + 1) % 3];
					if (u == v) continue;
					edges[ec].a = (u < v) ? u : v;
					edges[ec].b = (u < v) ? v : u;
					ec++;
				}
			}
			qsort(edges, ec, sizeof(*edges), rtm_cmp_jkl_edge);
			uint32_t uec = 0u, idx = 0u;
			while (idx < ec)
			{
				uint32_t run = 1u;
				while (idx + run < ec && edges[idx + run].a == edges[idx].a && edges[idx + run].b == edges[idx].b)
					run++;
				if (run != 2u) { gfixed[edges[idx].a] = 1; gfixed[edges[idx].b] = 1; }
				edges[uec++] = edges[idx];
				idx += run;
			}
			for (uint32_t i = 0; i < vc; i++)
			{
				double uu = rtm_fract(sp->verts[i].uv[0]);
				double vv = rtm_fract(sp->verts[i].uv[1]);
				int in_s = (role == RTM_JACKAL_HEAD) ? (vv < 0.46) : (uu < 0.54 && vv < 0.70);
				if (in_s) gsoft_cnt[vg[i]]++;
			}
			for (int64_t g = 0; g < ng; g++)
				if (!gfixed[g] && gcount[g] > 0u && gsoft_cnt[g] == gcount[g]) gsoft[g] = 1;

			memcpy(gpts, gpos, (size_t)ng * 3u * sizeof(double));
			for (int iter = 0; iter < 4; iter++)
			{
				memset(gacc, 0, (size_t)ng * 3u * sizeof(double));
				memset(gw, 0, (size_t)ng * sizeof(double));
				for (uint32_t e = 0; e < uec; e++)
				{
					uint32_t a = edges[e].a, b = edges[e].b;
					for (int d = 0; d < 3; d++) { gacc[a*3u+d] += gpts[b*3u+d]; gacc[b*3u+d] += gpts[a*3u+d]; }
					gw[a] += 1.0; gw[b] += 1.0;
				}
				for (int64_t g = 0; g < ng; g++)
				{
					if (gsoft[g] && gw[g] > 0.5)
					{
						double invw = 1.0 / gw[g];
						for (int d = 0; d < 3; d++)
							gpts[g*3+d] += 0.61 * (gacc[g*3+d] * invw - gpts[g*3+d]);
					}
				}
			}
			for (int64_t g = 0; g < ng; g++)
			{
				double dx = gpts[g*3+0] - gpos[g*3+0];
				double dy = gpts[g*3+1] - gpos[g*3+1];
				double dz = gpts[g*3+2] - gpos[g*3+2];
				double len = sqrt(dx*dx + dy*dy + dz*dz);
				if (gpos[g*3+2] < 0.002) { dx = dy = dz = 0.0; }
				else if (len > 0.00132) { double sc = 0.00132 / len; dx *= sc; dy *= sc; dz *= sc; }
				gdelta[g*3+0] = dx; gdelta[g*3+1] = dy; gdelta[g*3+2] = dz;
			}
		}
		free(edges); free(gfixed); free(gsoft_cnt); free(gpts); free(gacc); free(gw);
	}

	/* 18-step orientation-preserving area backoff */
	for (int step = 0; step < 18; step++)
	{
		int any_bad = 0;
		for (uint32_t t = 0; t < tc; t++)
		{
			const double *ia0 = &init_area[t * 3u];
			double init2 = v3_dot(ia0, ia0);
			if (init2 <= 1e-22) continue;
			uint32_t i0 = sp->tris[t * 3u + 0u], i1 = sp->tris[t * 3u + 1u], i2 = sp->tris[t * 3u + 2u];
			uint32_t ga = vg[i0], gb = vg[i1], gc = vg[i2];
			double pa[3], pb[3], pc[3], na[3];
			for (int d = 0; d < 3; d++)
			{
				pa[d] = sp->verts[i0].p[d] + gdelta[ga*3u+d];
				pb[d] = sp->verts[i1].p[d] + gdelta[gb*3u+d];
				pc[d] = sp->verts[i2].p[d] + gdelta[gc*3u+d];
			}
			v3_tri_area(pa, pb, pc, na);
			if (v3_dot(na, ia0) < 0.47 * init2)
			{
				any_bad = 1;
				for (int d = 0; d < 3; d++)
				{
					gdelta[ga*3u+d] *= 0.46;
					gdelta[gb*3u+d] *= 0.46;
					gdelta[gc*3u+d] *= 0.46;
				}
			}
		}
		if (!any_bad) break;
	}

	double *smooth_n = (role != RTM_JACKAL_EYES) ? (double *)calloc((size_t)ng * 3u, sizeof(double)) : NULL;
	if (smooth_n)
	{
		for (uint32_t t = 0; t < tc; t++)
		{
			uint32_t i0 = sp->tris[t * 3u + 0u], i1 = sp->tris[t * 3u + 1u], i2 = sp->tris[t * 3u + 2u];
			uint32_t ga = vg[i0], gb = vg[i1], gc = vg[i2];
			double pa[3], pb[3], pc[3], fn[3];
			for (int d = 0; d < 3; d++)
			{
				pa[d] = sp->verts[i0].p[d] + gdelta[ga*3u+d];
				pb[d] = sp->verts[i1].p[d] + gdelta[gb*3u+d];
				pc[d] = sp->verts[i2].p[d] + gdelta[gc*3u+d];
			}
			v3_tri_area(pa, pb, pc, fn);
			for (int d = 0; d < 3; d++)
			{
				smooth_n[ga*3u+d] += fn[d];
				smooth_n[gb*3u+d] += fn[d];
				smooth_n[gc*3u+d] += fn[d];
			}
		}
	}

	for (uint32_t i = 0; i < vc; i++)
	{
		struct rt_refine_vert_d *v = &sp->verts[i];
		uint32_t g = vg[i];
		double old_n[3] = { v->n[0], v->n[1], v->n[2] };
		double dx = gdelta[g*3u+0u], dy = gdelta[g*3u+1u], dz = gdelta[g*3u+2u];
		int changed = 0;
		if (sqrt(dx*dx + dy*dy + dz*dz) > 1e-7)
		{
			v->p[0] += dx; v->p[1] += dy; v->p[2] += dz;
			changed = 1;
		}
		if (role == RTM_JACKAL_EYES)
		{
			double cy = (v->p[1] >= 0.0) ? 0.0198 : -0.0198;
			double rn[3] = { v->p[0] - 0.0599, v->p[1] - cy, v->p[2] - 0.5857 };
			if (v3_unit(rn) > 1e-10)
			{
				memcpy(v->n, rn, sizeof(rn));
				rtm_vert_reorth_tbn(v, old_n);
			}
		}
		else if (changed && smooth_n && gsoft[g])
		{
			double sn[3] = { smooth_n[g*3u+0u], smooth_n[g*3u+1u], smooth_n[g*3u+2u] };
			if (v3_unit(sn) > 1e-10 && v3_dot(sn, old_n) > 0.35)
			{
				double bn[3] = {
					old_n[0] * 0.35 + sn[0] * 0.65,
					old_n[1] * 0.35 + sn[1] * 0.65,
					old_n[2] * 0.35 + sn[2] * 0.65
				};
				if (v3_unit(bn) > 1e-10)
				{
					memcpy(v->n, bn, sizeof(bn));
					rtm_vert_reorth_tbn(v, old_n);
				}
			}
		}
	}

	free(smooth_n); free(vg); free(gpos); free(gbone);
	free(gdelta); free(init_area); free(gcount); free(gsoft);
	return 1;
}

static void rtm_jackal_shield_tan(
	uint32_t gi, uint32_t gk,
	const uint32_t *rep_vert,
	const struct rt_refine_vert_d *in_v,
	const int64_t *bnd_n0, const int64_t *bnd_n1, const uint8_t *bnd_deg,
	double out_tan[3])
{
	out_tan[0] = out_tan[1] = out_tan[2] = 0.0;
	if (bnd_deg[gi] != 2u) return;
	int64_t prev = (bnd_n0[gi] == (int64_t)gk) ? bnd_n1[gi] : ((bnd_n1[gi] == (int64_t)gk) ? bnd_n0[gi] : -1);
	if (prev < 0) return;

	uint32_t vi = rep_vert[gi], vk = rep_vert[gk], vp = rep_vert[prev];
	double du = rtm_fract(in_v[vi].uv[0]) - 0.5;
	double dv = rtm_fract(in_v[vi].uv[1]) - 0.5;
	if (sqrt(du * du + dv * dv) < 0.12) return;

	double d[3], z[3];
	v3_sub(in_v[vk].p, in_v[vi].p, d);
	v3_sub(in_v[vi].p, in_v[vp].p, z);
	if (v3_dot(d, z) <= 0.0) return;
	double dl = v3_len(d), zl = v3_len(z);
	if (dl <= 1e-9 || zl <= 1e-9) return;
	double del[3] = { d[0]/dl + z[0]/zl, d[1]/dl + z[1]/zl, d[2]/dl + z[2]/zl };
	if (v3_unit(del) <= 1e-9) return;
	for (int c = 0; c < 3; c++) out_tan[c] = dl * del[c] - d[c];
}

static int rtm_jackal_refine_shield(struct rtm_subpart_d *sp, int tier)
{
	int div = (tier <= 0) ? 4 : ((tier == 1) ? 2 : 1);
	if (div <= 1 || sp->vcount < 3u || sp->tcount < 1u)
		return 1;

	uint32_t vc = sp->vcount, tc = sp->tcount;
	/* Weld shield vertices by quantized UV (1e4) */
	uint32_t *vg = (uint32_t *)malloc((size_t)vc * sizeof(uint32_t));
	uint32_t *rep = (uint32_t *)malloc((size_t)vc * sizeof(uint32_t));
	int64_t *ku = (int64_t *)malloc((size_t)vc * sizeof(int64_t));
	int64_t *kv = (int64_t *)malloc((size_t)vc * sizeof(int64_t));
	if (!vg || !rep || !ku || !kv) { free(vg); free(rep); free(ku); free(kv); return 0; }

	uint32_t ng = 0u;
	for (uint32_t i = 0; i < vc; i++)
	{
		int64_t uq = (int64_t)llround(sp->verts[i].uv[0] * 1e4);
		int64_t vq = (int64_t)llround(sp->verts[i].uv[1] * 1e4);
		uint32_t found = UINT32_MAX;
		for (uint32_t g = 0; g < ng; g++)
		{
			if (ku[g] == uq && kv[g] == vq) { found = g; break; }
		}
		if (found == UINT32_MAX)
		{
			found = ng++;
			ku[found] = uq; kv[found] = vq; rep[found] = i;
		}
		vg[i] = found;
	}

	struct rtm_jkl_edge *edges = (struct rtm_jkl_edge *)malloc((size_t)tc * 3u * sizeof(*edges));
	int64_t *bnd_n0 = (int64_t *)malloc((size_t)ng * sizeof(int64_t));
	int64_t *bnd_n1 = (int64_t *)malloc((size_t)ng * sizeof(int64_t));
	uint8_t *bnd_deg = (uint8_t *)calloc((size_t)ng, sizeof(uint8_t));
	if (!edges || !bnd_n0 || !bnd_n1 || !bnd_deg)
	{
		free(vg); free(rep); free(ku); free(kv);
		free(edges); free(bnd_n0); free(bnd_n1); free(bnd_deg);
		return 0;
	}
	for (uint32_t g = 0; g < ng; g++) { bnd_n0[g] = -1; bnd_n1[g] = -1; }

	uint32_t ec = 0u;
	for (uint32_t t = 0; t < tc; t++)
	{
		uint32_t tg[3] = { vg[sp->tris[t*3u+0u]], vg[sp->tris[t*3u+1u]], vg[sp->tris[t*3u+2u]] };
		for (int k = 0; k < 3; k++)
		{
			uint32_t a = tg[k], b = tg[(k + 1) % 3];
			if (a == b) continue;
			edges[ec].a = (a < b) ? a : b;
			edges[ec].b = (a < b) ? b : a;
			ec++;
		}
	}
	qsort(edges, ec, sizeof(*edges), rtm_cmp_jkl_edge);
	for (uint32_t idx = 0; idx < ec; )
	{
		uint32_t run = 1u;
		while (idx + run < ec && edges[idx+run].a == edges[idx].a && edges[idx+run].b == edges[idx].b) run++;
		if (run == 1u)
		{
			uint32_t a = edges[idx].a, b = edges[idx].b;
			if (bnd_deg[a] == 0u) bnd_n0[a] = (int64_t)b;
			else if (bnd_deg[a] == 1u) bnd_n1[a] = (int64_t)b;
			if (bnd_deg[a] < 255u) bnd_deg[a]++;
			if (bnd_deg[b] == 0u) bnd_n0[b] = (int64_t)a;
			else if (bnd_deg[b] == 1u) bnd_n1[b] = (int64_t)a;
			if (bnd_deg[b] < 255u) bnd_deg[b]++;
		}
		idx += run;
	}

	uint32_t per_tri_v = (uint32_t)((div + 1) * (div + 2) / 2);
	struct rtm_subpart_d dst;
	memset(&dst, 0, sizeof(dst));
	dst.mat_id = sp->mat_id;
	dst.is_opaque = sp->is_opaque;
	dst.max_nodes = sp->max_nodes;
	if (!rtm_subpart_reserve(&dst, tc * per_tri_v, tc * (uint32_t)(div * div)))
	{
		free(vg); free(rep); free(ku); free(kv);
		free(edges); free(bnd_n0); free(bnd_n1); free(bnd_deg);
		return 0;
	}

	for (uint32_t t = 0; t < tc; t++)
	{
		uint32_t ia = sp->tris[t*3u+0u], ib = sp->tris[t*3u+1u], ic = sp->tris[t*3u+2u];
		const struct rt_refine_vert_d *va = &sp->verts[ia], *vb = &sp->verts[ib], *vc_p = &sp->verts[ic];
		uint32_t tg[3] = { vg[ia], vg[ib], vg[ic] };
		int is_bnd[3];
		double tfwd[3][3], trev[3][3];
		for (int e = 0; e < 3; e++)
		{
			uint32_t g0 = tg[e], g1 = tg[(e + 1) % 3];
			is_bnd[e] = (bnd_deg[g0] > 0u && ((bnd_n0[g0] == (int64_t)g1) || (bnd_deg[g0] >= 2u && bnd_n1[g0] == (int64_t)g1)));
			if (is_bnd[e])
			{
				rtm_jackal_shield_tan(g0, g1, rep, sp->verts, bnd_n0, bnd_n1, bnd_deg, tfwd[e]);
				rtm_jackal_shield_tan(g1, g0, rep, sp->verts, bnd_n0, bnd_n1, bnd_deg, trev[e]);
			}
		}
		uint32_t row_start[8];
		for (int r = 0; r <= div; r++)
		{
			row_start[r] = dst.vcount;
			for (int c = 0; c <= div - r; c++)
			{
				double w[3];
				w[1] = (double)c / (double)div;
				w[2] = (double)r / (double)div;
				w[0] = 1.0 - w[1] - w[2];
				struct rt_refine_vert_d dv_out;
				rtm_interp_vert_bary(va, vb, vc_p, w[0], w[1], w[2], sp->max_nodes, &dv_out);
				for (int d = 0; d < 3; d++)
					dv_out.p[d] = w[0]*va->p[d] + w[1]*vb->p[d] + w[2]*vc_p->p[d];
				for (int e = 0; e < 3; e++)
				{
					if (is_bnd[e])
					{
						double wa = w[e], wb = w[(e + 1) % 3], k = 0.92 * wa * wb;
						for (int d = 0; d < 3; d++)
							dv_out.p[d] += k * (wa * tfwd[e][d] + wb * trev[e][d]);
					}
				}
				/* Rigid wrist-bone preservation */
				const struct rt_refine_vert_d *dom = (w[0] >= w[1] && w[0] >= w[2]) ? va : ((w[1] >= w[2]) ? vb : vc_p);
				dv_out.n0 = dom->n0; dv_out.n1 = dom->n1; dv_out.w0 = dom->w0; dv_out.w1 = dom->w1;
				dst.verts[dst.vcount++] = dv_out;
			}
		}
		for (int r = 0; r < div; r++)
		{
			uint32_t r0 = row_start[r], r1 = row_start[r + 1];
			for (int c = 0; c < div - r; c++)
			{
				dst.tris[dst.tcount*3u+0u] = r0 + (uint32_t)c;
				dst.tris[dst.tcount*3u+1u] = r0 + (uint32_t)c + 1u;
				dst.tris[dst.tcount*3u+2u] = r1 + (uint32_t)c;
				dst.tcount++;
				if (c + 1 < div - r)
				{
					dst.tris[dst.tcount*3u+0u] = r0 + (uint32_t)c + 1u;
					dst.tris[dst.tcount*3u+1u] = r1 + (uint32_t)c + 1u;
					dst.tris[dst.tcount*3u+2u] = r1 + (uint32_t)c;
					dst.tcount++;
				}
			}
		}
	}

	free(vg); free(rep); free(ku); free(kv);
	free(edges); free(bnd_n0); free(bnd_n1); free(bnd_deg);
	rtm_subpart_free(sp);
	*sp = dst;
	return 1;
}

/* ---------- M12 Warthog R8 Hull Refiner (PN + Door-Step Relief + Steering Torus) ---------- */

static const double g_rtm_wh_sockets[9][2] = {
	{ 319.6, 413.0 }, { 328.0, 413.0 }, { 266.0, 426.5 },
	{ 305.5, 426.5 }, { 346.5, 426.5 }, { 208.5, 409.5 },
	{ 226.5, 409.5 }, { 382.0, 407.5 }, { 403.0, 407.5 }
};

static const double g_rtm_wh_rects[9][5] = {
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

static double rtm_wh_top_interp(double u)
{
	if (u <= 231.0) return 406.0;
	if (u < 258.0)  return 406.0 + 17.0 * ((u - 231.0) / 27.0);
	if (u <= 354.0) return 423.0;
	if (u < 378.0)  return 423.0 - 20.0 * ((u - 354.0) / 24.0);
	return 403.0;
}

static double rtm_wh_step_relief(double u, double y)
{
	double top = rtm_wh_top_interp(u);
	double rim = y - top;
	double d = y - 437.7 + 0.718 * (u > 372.0 ? u - 372.0 : 0.0) + 0.619 * (u < 244.0 ? 244.0 - u : 0.0);
	double q = fabs(u - 307.7) - 57.58; if (q < 0.0) q = 0.0;
	double r = fabs(y - 460.1) - 1.50;  if (r < 0.0) r = 0.0;
	double well = rtm_hypot(q, r) - 2.42;
	double e1 = (rim - 1.4) / 0.68, e2 = d / 0.61, e3 = (d - 14.65) / 0.56;
	double e4 = (fabs(u - 307.65) - 64.0) / 0.59, e5 = (well - 0.18) / 0.71;

	double t = 0.0028 * rtm_smooth_range(-0.45, 1.0, rim) + 0.0015 * exp(-(e1 * e1));
	t -= 0.0026 * rtm_smooth_range(-0.6, 0.6, d) * rtm_smooth_range(15.2, 14.0, d);
	t -= 0.0018 * exp(-(e2 * e2)) + 0.0015 * exp(-(e3 * e3));
	t -= 0.0013 * exp(-(e4 * e4)) * rtm_smooth_range(0.1, 1.0, d);
	t += 0.00165 * exp(-(e5 * e5));
	t -= 0.0057 * rtm_smooth_range(0.18, -1.07, well);
	double rib_phase = fabs(rtm_pos_mod(u * 0.362, 1.0) - 0.5);
	t += 0.00265 * rtm_smooth_range(-0.5, -1.5, well) * rtm_smooth_range(0.26, 0.06, rib_phase);
	for (int i = 0; i < 9; i++)
	{
		double rr = rtm_hypot(u - g_rtm_wh_sockets[i][0], y - g_rtm_wh_sockets[i][1]);
		double er = (rr - 1.34) / 0.35;
		t += 0.00072 * exp(-(er * er)) - 0.00215 * rtm_smooth_range(1.29, 0.59, rr);
	}
	t *= rtm_smooth_range(203.0, 218.0, u) * rtm_smooth_range(410.0, 395.0, u)
	   * rtm_smooth_range(401.0, 406.0, y) * rtm_smooth_range(470.0, 465.5, y);
	for (int i = 0; i < 9; i++)
	{
		double cx = g_rtm_wh_rects[i][0], cy = g_rtm_wh_rects[i][1];
		double hw = g_rtm_wh_rects[i][2], hh = g_rtm_wh_rects[i][3], rad = g_rtm_wh_rects[i][4];
		double x0 = fabs(u - cx) - hw + rad, y0 = fabs(y - cy) - hh + rad;
		double cx0 = x0 > 0.0 ? x0 : 0.0, cy0 = y0 > 0.0 ? y0 : 0.0;
		double mxy = x0 > y0 ? x0 : y0;
		double dist = rtm_hypot(cx0, cy0) + (mxy < 0.0 ? mxy : 0.0) - rad;
		double depth = (cy > 440.0) ? 0.0029 : 0.00118;
		double ed = (dist + 0.12) / 0.38;
		t -= rtm_smooth_range(0.48, -0.55, dist) * depth + 0.00073 * exp(-(ed * ed));
	}
	return t;
}

static int rtm_wh_is_step_tri(
	const struct rt_refine_vert_d *v, uint32_t i0, uint32_t i1, uint32_t i2,
	double out_u[3], double out_v[3])
{
	double ym = (v[i0].p[1] + v[i1].p[1] + v[i2].p[1]) / 3.0;
	if (fabs(ym) <= 0.31) return 0;
	uint32_t idx[3] = { i0, i1, i2 };
	double umin = 1e9, umax = -1e9, vmin = 1e9, vmax = -1e9;
	for (int k = 0; k < 3; k++)
	{
		out_u[k] = rtm_pos_mod(v[idx[k]].uv[0], 1.0) * 512.0;
		out_v[k] = rtm_pos_mod(v[idx[k]].uv[1], 1.0) * 512.0;
		if (out_u[k] < umin) umin = out_u[k];
		if (out_u[k] > umax) umax = out_u[k];
		if (out_v[k] < vmin) vmin = out_v[k];
		if (out_v[k] > vmax) vmax = out_v[k];
	}
	if (umax <= 193.0 || umin >= 412.0 || vmax <= 384.0 || vmin >= 472.0) return 0;
	if ((umax - umin) > 190.0 || (vmax - vmin) > 140.0) return 0;
	double det = (out_u[1] - out_u[0]) * (out_v[2] - out_v[0]) - (out_u[2] - out_u[0]) * (out_v[1] - out_v[0]);
	return fabs(det) >= 1e-4;
}

static double rtm_wh_edge_target_uv(double u0, double v0, double u1, double v1, int tier)
{
	double um = 0.5 * (u0 + u1), vm = 0.5 * (v0 + v1);
	double len = rtm_hypot(u1 - u0, v1 - v0);
	double pad = 0.5 * len + 4.0;
	double ls = (tier <= 0) ? 1.0 : 1.75;
	double target = 11.0 * ls;
	if (um >= 242.0 - pad && um <= 374.0 + pad && vm >= 453.0 - pad && vm <= 468.0 + pad)
		target = rtm_min(target, 1.65 * ls);
	if (um >= 244.0 - pad && um <= 278.0 + pad && vm >= 440.0 - pad && vm <= 452.0 + pad)
		target = rtm_min(target, 1.65 * ls);
	for (int i = 0; i < 9; i++)
		if (fabs(um - g_rtm_wh_sockets[i][0]) <= 3.0 + pad && fabs(vm - g_rtm_wh_sockets[i][1]) <= 3.0 + pad)
			{ target = rtm_min(target, 2.0 * ls); break; }
	for (int i = 0; i < 3; i++)
		if (fabs(um - g_rtm_wh_rects[i][0]) <= g_rtm_wh_rects[i][2] + pad &&
			fabs(vm - g_rtm_wh_rects[i][1]) <= g_rtm_wh_rects[i][3] + pad)
			{ target = rtm_min(target, 2.4 * ls); break; }
	double top = rtm_wh_top_interp(um);
	double d = vm - 437.7 + 0.718 * (um > 372.0 ? um - 372.0 : 0.0) + 0.619 * (um < 244.0 ? 244.0 - um : 0.0);
	if (fabs(vm - top) <= 3.5 + pad || fabs(d) <= 3.0 + pad || fabs(d - 14.65) <= 3.0 + pad)
		target = rtm_min(target, 3.2 * ls);
	return target;
}

static void rtm_wh_round_steering_wheel(struct rtm_subpart_d *sp)
{
	double f[3] = { -0.98544, 0.0, 0.170 };
	v3_unit(f);
	const double cx = 0.147, cy = 0.1707, cz = 0.5376, r_major = 0.0584, r_minor = 0.0064;
	for (uint32_t i = 0; i < sp->vcount; i++)
	{
		struct rt_refine_vert_d *v = &sp->verts[i];
		double rx = v->p[0] - cx, ry = v->p[1] - cy, rz = v->p[2] - cz;
		double axial = rx * f[0] + ry * f[1] + rz * f[2];
		if (fabs(axial) > 0.015) continue;
		double px = rx - axial * f[0], py = ry - axial * f[1], pz = rz - axial * f[2];
		double rad = sqrt(px * px + py * py + pz * pz);
		if (rad < 0.051 || rad > 0.068) continue;
		double dirx = px / rad, diry = py / rad, dirz = pz / rad;
		double tn[3] = { rx - r_major * dirx, ry - r_major * diry, rz - r_major * dirz };
		double tube_r = v3_unit(tn);
		if (tube_r < 0.002 || tube_r > 0.012) continue;
		double blend = rtm_smooth_range(0.051, 0.0545, rad);
		double old_n[3] = { v->n[0], v->n[1], v->n[2] };
		v->p[0] = cx + rx + blend * (r_major * dirx + r_minor * tn[0] - rx);
		v->p[1] = cy + ry + blend * (r_major * diry + r_minor * tn[1] - ry);
		v->p[2] = cz + rz + blend * (r_major * dirz + r_minor * tn[2] - rz);
		double nn[3] = {
			old_n[0] * (1.0 - 0.85 * blend) + tn[0] * (0.85 * blend),
			old_n[1] * (1.0 - 0.85 * blend) + tn[1] * (0.85 * blend),
			old_n[2] * (1.0 - 0.85 * blend) + tn[2] * (0.85 * blend)
		};
		if (v3_unit(nn) > 1e-8)
		{
			memcpy(v->n, nn, sizeof(nn));
			rtm_vert_reorth_tbn(v, old_n);
		}
	}
}

/* Generic conforming Red-Green 1->1/2/3/4 edge-bisection pass keyed on welded edges */
struct rtm_rg_edge
{
	uint32_t w_lo, w_hi;
	int      marked;
};

static int rtm_rg_mark_edge(struct rtm_rg_edge *tab, uint64_t mask, uint32_t wa, uint32_t wb)
{
	if (wa == wb) return 0;
	uint32_t lo = (wa < wb) ? wa : wb, hi = (wa < wb) ? wb : wa;
	uint64_t slot = rtm_hash_u64_pair(lo, hi) & mask;
	for (;;)
	{
		if (!tab[slot].marked && tab[slot].w_lo == 0u && tab[slot].w_hi == 0u)
		{
			tab[slot].w_lo = lo; tab[slot].w_hi = hi; tab[slot].marked = 1;
			return 1;
		}
		if (tab[slot].w_lo == lo && tab[slot].w_hi == hi)
		{
			if (!tab[slot].marked) { tab[slot].marked = 1; return 1; }
			return 0;
		}
		slot = (slot + 1u) & mask;
	}
}

static int rtm_rg_query_edge(const struct rtm_rg_edge *tab, uint64_t mask, uint32_t wa, uint32_t wb)
{
	if (wa == wb) return 0;
	uint32_t lo = (wa < wb) ? wa : wb, hi = (wa < wb) ? wb : wa;
	uint64_t slot = rtm_hash_u64_pair(lo, hi) & mask;
	for (;;)
	{
		if (!tab[slot].marked && tab[slot].w_lo == 0u && tab[slot].w_hi == 0u) return 0;
		if (tab[slot].w_lo == lo && tab[slot].w_hi == hi) return tab[slot].marked;
		slot = (slot + 1u) & mask;
	}
}

static int rtm_rg_emit_splits(
	struct rtm_subpart_d *sp,
	const uint32_t *vw,
	const struct rtm_rg_edge *wtab,
	uint64_t wmask)
{
	uint32_t vc = sp->vcount, tc = sp->tcount;
	uint64_t mcap = 64u;
	while (mcap < (uint64_t)tc * 6u) mcap <<= 1;
	uint64_t mmask = mcap - 1u;
	struct rtm_mid_slot *mmap = (struct rtm_mid_slot *)malloc((size_t)mcap * sizeof(*mmap));
	struct rtm_subpart_d dst;
	memset(&dst, 0, sizeof(dst));
	dst.mat_id = sp->mat_id; dst.is_opaque = sp->is_opaque; dst.max_nodes = sp->max_nodes;
	if (!mmap || !rtm_subpart_reserve(&dst, vc + tc, tc * 2u))
	{
		free(mmap); rtm_subpart_free(&dst); return 0;
	}
	for (uint64_t s = 0; s < mcap; s++) mmap[s].first_vert = UINT32_MAX;
	memcpy(dst.verts, sp->verts, (size_t)vc * sizeof(*dst.verts));
	dst.vcount = vc;

	for (uint32_t t = 0; t < tc; t++)
	{
		uint32_t c[6] = { sp->tris[t*3u+0u], sp->tris[t*3u+1u], sp->tris[t*3u+2u], 0u, 0u, 0u };
		unsigned m = 0u;
		if (rtm_rg_query_edge(wtab, wmask, vw[c[0]], vw[c[1]])) m |= 1u;
		if (rtm_rg_query_edge(wtab, wmask, vw[c[1]], vw[c[2]])) m |= 2u;
		if (rtm_rg_query_edge(wtab, wmask, vw[c[2]], vw[c[0]])) m |= 4u;
		if (m == 0u)
		{
			if (!rtm_subpart_reserve(&dst, dst.vcount, dst.tcount + 1u)) { free(mmap); rtm_subpart_free(&dst); return 0; }
			dst.tris[dst.tcount*3u+0u] = c[0]; dst.tris[dst.tcount*3u+1u] = c[1]; dst.tris[dst.tcount*3u+2u] = c[2];
			dst.tcount++;
			continue;
		}
		for (int e = 0; e < 3; e++)
		{
			if (!(m & (1u << e))) continue;
			uint32_t va = c[e], vb = c[(e + 1) % 3];
			int ins = 0;
			uint32_t mid = rtm_mid_lookup_or_insert(mmap, mmask, va, vb, dst.vcount, &ins);
			if (ins)
			{
				if (!rtm_subpart_reserve(&dst, dst.vcount + 1u, dst.tcount + 4u)) { free(mmap); rtm_subpart_free(&dst); return 0; }
				struct rt_refine_vert_d mv;
				rtm_interp_vert_bary(&sp->verts[va], &sp->verts[vb], &sp->verts[va], 0.5, 0.5, 0.0, sp->max_nodes, &mv);
				for (int d = 0; d < 3; d++) mv.p[d] = 0.5 * (sp->verts[va].p[d] + sp->verts[vb].p[d]);
				dst.verts[dst.vcount++] = mv;
			}
			c[3 + e] = mid;
		}
		if (!rtm_subpart_reserve(&dst, dst.vcount, dst.tcount + 4u)) { free(mmap); rtm_subpart_free(&dst); return 0; }
		if (m == 1u)
		{
			dst.tris[dst.tcount*3u+0u]=c[0]; dst.tris[dst.tcount*3u+1u]=c[3]; dst.tris[dst.tcount*3u+2u]=c[2]; dst.tcount++;
			dst.tris[dst.tcount*3u+0u]=c[3]; dst.tris[dst.tcount*3u+1u]=c[1]; dst.tris[dst.tcount*3u+2u]=c[2]; dst.tcount++;
		}
		else if (m == 2u)
		{
			dst.tris[dst.tcount*3u+0u]=c[1]; dst.tris[dst.tcount*3u+1u]=c[4]; dst.tris[dst.tcount*3u+2u]=c[0]; dst.tcount++;
			dst.tris[dst.tcount*3u+0u]=c[4]; dst.tris[dst.tcount*3u+1u]=c[2]; dst.tris[dst.tcount*3u+2u]=c[0]; dst.tcount++;
		}
		else if (m == 4u)
		{
			dst.tris[dst.tcount*3u+0u]=c[2]; dst.tris[dst.tcount*3u+1u]=c[5]; dst.tris[dst.tcount*3u+2u]=c[1]; dst.tcount++;
			dst.tris[dst.tcount*3u+0u]=c[5]; dst.tris[dst.tcount*3u+1u]=c[0]; dst.tris[dst.tcount*3u+2u]=c[1]; dst.tcount++;
		}
		else if (m == 3u)
		{
			dst.tris[dst.tcount*3u+0u]=c[3]; dst.tris[dst.tcount*3u+1u]=c[1]; dst.tris[dst.tcount*3u+2u]=c[4]; dst.tcount++;
			dst.tris[dst.tcount*3u+0u]=c[0]; dst.tris[dst.tcount*3u+1u]=c[3]; dst.tris[dst.tcount*3u+2u]=c[4]; dst.tcount++;
			dst.tris[dst.tcount*3u+0u]=c[0]; dst.tris[dst.tcount*3u+1u]=c[4]; dst.tris[dst.tcount*3u+2u]=c[2]; dst.tcount++;
		}
		else if (m == 6u)
		{
			dst.tris[dst.tcount*3u+0u]=c[4]; dst.tris[dst.tcount*3u+1u]=c[2]; dst.tris[dst.tcount*3u+2u]=c[5]; dst.tcount++;
			dst.tris[dst.tcount*3u+0u]=c[1]; dst.tris[dst.tcount*3u+1u]=c[4]; dst.tris[dst.tcount*3u+2u]=c[5]; dst.tcount++;
			dst.tris[dst.tcount*3u+0u]=c[1]; dst.tris[dst.tcount*3u+1u]=c[5]; dst.tris[dst.tcount*3u+2u]=c[0]; dst.tcount++;
		}
		else if (m == 5u)
		{
			dst.tris[dst.tcount*3u+0u]=c[5]; dst.tris[dst.tcount*3u+1u]=c[0]; dst.tris[dst.tcount*3u+2u]=c[3]; dst.tcount++;
			dst.tris[dst.tcount*3u+0u]=c[2]; dst.tris[dst.tcount*3u+1u]=c[5]; dst.tris[dst.tcount*3u+2u]=c[3]; dst.tcount++;
			dst.tris[dst.tcount*3u+0u]=c[2]; dst.tris[dst.tcount*3u+1u]=c[3]; dst.tris[dst.tcount*3u+2u]=c[1]; dst.tcount++;
		}
		else
		{
			dst.tris[dst.tcount*3u+0u]=c[0]; dst.tris[dst.tcount*3u+1u]=c[3]; dst.tris[dst.tcount*3u+2u]=c[5]; dst.tcount++;
			dst.tris[dst.tcount*3u+0u]=c[3]; dst.tris[dst.tcount*3u+1u]=c[1]; dst.tris[dst.tcount*3u+2u]=c[4]; dst.tcount++;
			dst.tris[dst.tcount*3u+0u]=c[5]; dst.tris[dst.tcount*3u+1u]=c[4]; dst.tris[dst.tcount*3u+2u]=c[2]; dst.tcount++;
			dst.tris[dst.tcount*3u+0u]=c[3]; dst.tris[dst.tcount*3u+1u]=c[4]; dst.tris[dst.tcount*3u+2u]=c[5]; dst.tcount++;
		}
	}
	free(mmap);
	rtm_subpart_free(sp);
	*sp = dst;
	return 1;
}

static int rtm_warthog_refine_hull(struct rtm_subpart_d *sp, int tier)
{
	int pn_mode = (tier <= 0) ? 2 : ((tier == 1) ? 1 : 0);
	uint32_t max_tris = (tier <= 0) ? 16000u : 8500u;
	int max_passes = (tier <= 0) ? 6 : ((tier == 1) ? 4 : 0);

	if (rtm_env_default_on("HALO_MODEL_TESSELLATION"))
		if (!rtm_subpart_pn_refine(sp, pn_mode, max_tris))
			return 0;

	if (!rtm_env_default_on("HALO_WARTHOG_R8_GEO"))
		return 1;

	/* Feature-adaptive door-step Red-Green tessellation */
	for (int pass = 0; pass < max_passes && sp->tcount < max_tris; pass++)
	{
		uint32_t vc = sp->vcount, tc = sp->tcount;
		uint32_t *vw = (uint32_t *)malloc((size_t)vc * sizeof(uint32_t));
		double *wpos = (double *)malloc((size_t)vc * 3u * sizeof(double));
		int16_t *wbone = (int16_t *)malloc((size_t)vc * sizeof(int16_t));
		uint64_t wcap = 64u;
		while (wcap < (uint64_t)tc * 8u) wcap <<= 1;
		uint64_t wmask = wcap - 1u;
		struct rtm_rg_edge *wtab = (struct rtm_rg_edge *)calloc((size_t)wcap, sizeof(*wtab));
		if (!vw || !wpos || !wbone || !wtab)
		{
			free(vw); free(wpos); free(wbone); free(wtab); break;
		}
		rtm_weld_pos_bone(sp->verts, vc, 1e-5, 0, vw, wpos, wbone);
		uint32_t marked = 0u;
		for (uint32_t t = 0; t < tc && tc + marked * 2u < max_tris; t++)
		{
			uint32_t idx[3] = { sp->tris[t*3u+0u], sp->tris[t*3u+1u], sp->tris[t*3u+2u] };
			double u[3], v[3];
			if (!rtm_wh_is_step_tri(sp->verts, idx[0], idx[1], idx[2], u, v)) continue;
			for (int e = 0; e < 3; e++)
			{
				int a = e, b = (e + 1) % 3;
				double elen = rtm_hypot(u[b] - u[a], v[b] - v[a]);
				if (elen > rtm_wh_edge_target_uv(u[a], v[a], u[b], v[b], tier) && vw[idx[a]] != vw[idx[b]])
				{
					if (rtm_rg_mark_edge(wtab, wmask, vw[idx[a]], vw[idx[b]]))
					{
						marked++;
						if (tc + marked * 2u >= max_tris) break;
					}
				}
			}
		}
		if (marked == 0u) { free(vw); free(wpos); free(wbone); free(wtab); break; }
		int ok = rtm_rg_emit_splits(sp, vw, wtab, wmask);
		free(vw); free(wpos); free(wbone); free(wtab);
		if (!ok) break;
	}

	/* Apply R8 signed relief displacement + 32-step area backoff + normal-delta transfer */
	if (tier < 2)
	{
		uint32_t vc = sp->vcount, tc = sp->tcount;
		uint32_t *vw = (uint32_t *)malloc((size_t)vc * sizeof(uint32_t));
		double *wpos = (double *)malloc((size_t)vc * 3u * sizeof(double));
		int16_t *wbone = (int16_t *)malloc((size_t)vc * sizeof(int16_t));
		if (vw && wpos && wbone)
		{
			int64_t nw = rtm_weld_pos_bone(sp->verts, vc, 1e-5, 0, vw, wpos, wbone);
			uint8_t *in_step = (uint8_t *)calloc((size_t)vc, 1u);
			double *orig_p = (double *)malloc((size_t)vc * 3u * sizeof(double));
			double *area_b = (double *)malloc((size_t)tc * 3u * sizeof(double));
			double *tsign  = (double *)malloc((size_t)tc * sizeof(double));
			double *off_s  = (nw > 0) ? (double *)calloc((size_t)nw * 3u, sizeof(double)) : NULL;
			double *off_lo = (nw > 0) ? (double *)malloc((size_t)nw * 3u * sizeof(double)) : NULL;
			double *off_hi = (nw > 0) ? (double *)malloc((size_t)nw * 3u * sizeof(double)) : NULL;
			uint32_t *off_c = (nw > 0) ? (uint32_t *)calloc((size_t)nw, sizeof(uint32_t)) : NULL;
			double *acc_a  = (nw > 0) ? (double *)calloc((size_t)nw * 3u, sizeof(double)) : NULL;
			double *acc_b  = (nw > 0) ? (double *)calloc((size_t)nw * 3u, sizeof(double)) : NULL;
			if (nw > 0 && in_step && orig_p && area_b && tsign && off_s && off_lo && off_hi && off_c && acc_a && acc_b)
			{
				for (int64_t i = 0; i < nw * 3; i++) { off_lo[i] = DBL_MAX; off_hi[i] = -DBL_MAX; }
				for (uint32_t i = 0; i < vc; i++) memcpy(&orig_p[i * 3u], sp->verts[i].p, 24u);
				for (uint32_t t = 0; t < tc; t++)
				{
					uint32_t i0 = sp->tris[t*3u+0u], i1 = sp->tris[t*3u+1u], i2 = sp->tris[t*3u+2u];
					double ax[3], u[3], v[3];
					v3_tri_area(sp->verts[i0].p, sp->verts[i1].p, sp->verts[i2].p, ax);
					memcpy(&area_b[t * 3u], ax, 24u);
					double mn[3] = {
						sp->verts[i0].n[0]+sp->verts[i1].n[0]+sp->verts[i2].n[0],
						sp->verts[i0].n[1]+sp->verts[i1].n[1]+sp->verts[i2].n[1],
						sp->verts[i0].n[2]+sp->verts[i1].n[2]+sp->verts[i2].n[2]
					};
					tsign[t] = (v3_dot(ax, mn) < 0.0) ? -1.0 : 1.0;
					if (rtm_wh_is_step_tri(sp->verts, i0, i1, i2, u, v))
						{ in_step[i0] = 1; in_step[i1] = 1; in_step[i2] = 1; }
				}
				for (uint32_t i = 0; i < vc; i++)
				{
					uint32_t w = vw[i];
					double ox = 0.0, oy = 0.0, oz = 0.0;
					if (in_step[i])
					{
						double u = rtm_pos_mod(sp->verts[i].uv[0], 1.0) * 512.0;
						double y = rtm_pos_mod(sp->verts[i].uv[1], 1.0) * 512.0;
						double sy = (orig_p[i*3u+1u] >= 0.0) ? 1.0 : -1.0;
						double z = rtm_smooth_range(450.0, 454.0, y) * rtm_smooth_range(466.0, 462.0, y);
						double rel = rtm_wh_step_relief(u, y);
						oy = sy * (1.0 - 0.50 * z) * rel;
						oz = 0.866 * z * rel;
					}
					double o[3] = { ox, oy, oz };
					for (int d = 0; d < 3; d++)
					{
						off_s[w*3u+d] += o[d];
						if (o[d] < off_lo[w*3u+d]) off_lo[w*3u+d] = o[d];
						if (o[d] > off_hi[w*3u+d]) off_hi[w*3u+d] = o[d];
					}
					off_c[w]++;
				}
				for (int64_t w = 0; w < nw; w++)
				{
					if (!off_c[w]) continue;
					double dm = rtm_max(off_hi[w*3+0]-off_lo[w*3+0], rtm_max(off_hi[w*3+1]-off_lo[w*3+1], off_hi[w*3+2]-off_lo[w*3+2]));
					if (dm > 0.00004) off_s[w*3+0] = off_s[w*3+1] = off_s[w*3+2] = 0.0;
					else { double inv = 1.0 / (double)off_c[w]; for (int d = 0; d < 3; d++) off_s[w*3+d] *= inv; }
				}
				for (int iter = 0; iter < 32; iter++)
				{
					int bad = 0;
					for (uint32_t i = 0; i < vc; i++)
						for (int d = 0; d < 3; d++) sp->verts[i].p[d] = orig_p[i*3u+d] + off_s[vw[i]*3u+d];
					for (uint32_t t = 0; t < tc; t++)
					{
						const double *a = &area_b[t*3u];
						double aa = v3_dot(a, a);
						if (aa <= 1e-18) continue;
						uint32_t i0 = sp->tris[t*3u+0u], i1 = sp->tris[t*3u+1u], i2 = sp->tris[t*3u+2u];
						double b[3];
						v3_tri_area(sp->verts[i0].p, sp->verts[i1].p, sp->verts[i2].p, b);
						if (v3_dot(a, b) < 0.35 * aa)
						{
							bad = 1;
							uint32_t w0 = vw[i0], w1 = vw[i1], w2 = vw[i2];
							for (int d = 0; d < 3; d++) off_s[w0*3u+d] *= 0.52;
							if (w1 != w0) for (int d = 0; d < 3; d++) off_s[w1*3u+d] *= 0.52;
							if (w2 != w0 && w2 != w1) for (int d = 0; d < 3; d++) off_s[w2*3u+d] *= 0.52;
						}
					}
					if (!bad) break;
				}
				for (uint32_t i = 0; i < vc; i++)
					for (int d = 0; d < 3; d++) sp->verts[i].p[d] = orig_p[i*3u+d] + off_s[vw[i]*3u+d];
				for (uint32_t t = 0; t < tc; t++)
				{
					uint32_t idx[3] = { sp->tris[t*3u+0u], sp->tris[t*3u+1u], sp->tris[t*3u+2u] };
					double b[3];
					v3_tri_area(sp->verts[idx[0]].p, sp->verts[idx[1]].p, sp->verts[idx[2]].p, b);
					for (int c = 0; c < 3; c++)
					{
						uint32_t w = vw[idx[c]];
						for (int d = 0; d < 3; d++)
						{
							acc_a[w*3u+d] += area_b[t*3u+d] * tsign[t];
							acc_b[w*3u+d] += b[d] * tsign[t];
						}
					}
				}
				for (int64_t w = 0; w < nw; w++) { v3_unit(&acc_a[w*3]); v3_unit(&acc_b[w*3]); }
				for (uint32_t i = 0; i < vc; i++)
				{
					uint32_t w = vw[i];
					double d2 = off_s[w*3u+0u]*off_s[w*3u+0u] + off_s[w*3u+1u]*off_s[w*3u+1u] + off_s[w*3u+2u]*off_s[w*3u+2u];
					if (in_step[i] || d2 > 1e-12)
					{
						double old_n[3] = { sp->verts[i].n[0], sp->verts[i].n[1], sp->verts[i].n[2] };
						double nn[3] = {
							old_n[0] + acc_b[w*3u+0u] - acc_a[w*3u+0u],
							old_n[1] + acc_b[w*3u+1u] - acc_a[w*3u+1u],
							old_n[2] + acc_b[w*3u+2u] - acc_a[w*3u+2u]
						};
						if (v3_unit(nn) > 1e-8)
						{
							memcpy(sp->verts[i].n, nn, sizeof(nn));
							rtm_vert_reorth_tbn(&sp->verts[i], old_n);
						}
					}
				}
			}
			free(in_step); free(orig_p); free(area_b); free(tsign);
			free(off_s); free(off_lo); free(off_hi); free(off_c); free(acc_a); free(acc_b);
		}
		free(vw); free(wpos); free(wbone);
	}

	rtm_wh_round_steering_wheel(sp);
	return 1;
}

/* ---------- D77-TC Pelican R6 Refiner (Hull / Bay / Piped Bench Seats) ---------- */

enum
{
	RTM_PEL_NONE     = 0,
	RTM_PEL_HULL     = 1,
	RTM_PEL_BAY      = 2,
	RTM_PEL_SEAT_NET = 3
};

static int rtm_pelican_classify_shader(const char *sname)
{
	if (!sname) return RTM_PEL_NONE;
	char folded[256];
	rtm_fold_path(sname, folded, sizeof(folded));
	if (strcmp(folded, "vehicles/pelican/shaders/hull") == 0)          return RTM_PEL_HULL;
	if (strcmp(folded, "vehicles/pelican/shaders/pelican_bay") == 0)   return RTM_PEL_BAY;
	if (strcmp(folded, "vehicles/pelican/shaders/bay_cargo_net") == 0) return RTM_PEL_SEAT_NET;
	return RTM_PEL_NONE;
}

static double rtm_pel_uv_atlas(double coord)
{
	if (coord >= -0.01 && coord <= 1.01)
		return rtm_clamp(coord, 0.0, 1.0) * 512.0;
	return rtm_fract(coord) * 512.0;
}

static double rtm_pel_seg_dist(double px, double py, double ax, double ay, double bx, double by)
{
	double bax = bx - ax, bay = by - ay, pax = px - ax, pay = py - ay;
	double d2 = bax * bax + bay * bay;
	double h = (d2 > 1e-12) ? rtm_clamp((pax * bax + pay * bay) / d2, 0.0, 1.0) : 0.0;
	return rtm_hypot(pax - bax * h, pay - bay * h);
}

static double rtm_pel_rbox_dist(double px, double py, double cx, double cy, double hx, double hy, double r)
{
	double qx = fabs(px - cx) - hx + r, qy = fabs(py - cy) - hy + r;
	double mx = qx > 0.0 ? qx : 0.0, my = qy > 0.0 ? qy : 0.0;
	double qm = qx > qy ? qx : qy;
	return rtm_hypot(mx, my) + (qm < 0.0 ? qm : 0.0) - r;
}

static int rtm_pel_hull_pinned(double x, double y)
{
	if (x > 418.0 && y < 168.0) return 1;
	if (x > 224.0 && x < 318.0 && y > 214.0 && y < 318.0) return 1;
	return 0;
}

static double rtm_pel_hull_fdist(double x, double y)
{
	double best = 1000.0;
	if (x < 148.0 && y > 350.0 && y < 482.0)
	{
		best = rtm_min(best, rtm_pel_seg_dist(x, y, 22.0, 396.0, 25.0, 412.0));
		best = rtm_min(best, rtm_pel_seg_dist(x, y, 25.0, 412.0, 50.0, 445.0));
		best = rtm_min(best, rtm_pel_seg_dist(x, y, 50.0, 445.0, 74.0, 475.5));
		best = rtm_min(best, rtm_pel_seg_dist(x, y, 29.0, 411.0, 53.0, 443.0));
		best = rtm_min(best, rtm_pel_seg_dist(x, y, 53.0, 443.0, 77.0, 474.0));
		best = rtm_min(best, rtm_pel_seg_dist(x, y, 24.0, 366.0, 99.0, 399.0));
		best = rtm_min(best, rtm_pel_seg_dist(x, y, 99.0, 399.0, 104.0, 413.0));
		best = rtm_min(best, rtm_pel_seg_dist(x, y, 104.0, 413.0, 97.0, 464.0));
		best = rtm_min(best, rtm_pel_seg_dist(x, y, 97.0, 464.0, 72.0, 476.0));
		best = rtm_min(best, fabs(rtm_pel_rbox_dist(x, y, 43.0, 359.4, 5.5, 3.8, 0.8)));
	}
	else if (x < 241.0 && y <= 62.0)
	{
		best = rtm_min(best, fabs(rtm_pel_rbox_dist(x, y, 116.85, 5.15, 29.45, 5.05, 1.0)));
		best = rtm_min(best, fabs(y - 24.0));
		best = rtm_min(best, fabs(x - 97.0));
		best = rtm_min(best, fabs(x - 172.5));
		best = rtm_min(best, fabs(rtm_hypot(x - 122.6, y - 34.5) - 3.28));
	}
	else if (y > 184.0 && y < 336.0 && x < 390.0 && !rtm_pel_hull_pinned(x, y))
	{
		best = rtm_min(best, rtm_pel_seg_dist(x, y, 24.0, 310.0, 239.0, 310.0));
		best = rtm_min(best, rtm_pel_seg_dist(x, y, 118.0, 239.0, 246.0, 207.0));
		best = rtm_min(best, rtm_pel_seg_dist(x, y, 136.0, 263.0, 252.0, 229.0));
		best = rtm_min(best, fabs(rtm_pel_rbox_dist(x, y, 117.0, 283.0, 14.0, 18.0, 2.0)));
		best = rtm_min(best, fabs(rtm_pel_rbox_dist(x, y, 251.4, 253.0, 10.1, 3.8, 2.9)));
	}
	return best;
}

static double rtm_pel_hull_relief(double x, double y)
{
	double h = 0.0;
	if (rtm_pel_hull_pinned(x, y)) return 0.0;
	if (x < 148.0 && y > 350.0 && y < 482.0)
	{
		double dg = rtm_min(rtm_pel_seg_dist(x, y, 28.0, 412.0, 52.0, 444.0),
		                    rtm_pel_seg_dist(x, y, 52.0, 444.0, 75.0, 471.0));
		double di = rtm_min(rtm_pel_seg_dist(x, y, 26.0, 396.0, 29.0, 411.0),
		            rtm_min(rtm_pel_seg_dist(x, y, 29.0, 411.0, 53.0, 443.0),
		                    rtm_pel_seg_dist(x, y, 53.0, 443.0, 76.0, 473.0)));
		h += 0.54 * exp(-((dg / 1.9) * (dg / 1.9))) - 0.68 * exp(-((di / 0.85) * (di / 0.85)));
		double dc = rtm_min(rtm_pel_seg_dist(x, y, 38.0, 389.0, 99.0, 399.0),
		            rtm_min(rtm_pel_seg_dist(x, y, 99.0, 399.0, 104.0, 412.0),
		            rtm_min(rtm_pel_seg_dist(x, y, 104.0, 412.0, 97.0, 464.0),
		                    rtm_pel_seg_dist(x, y, 97.0, 464.0, 76.0, 477.0))));
		h -= 0.92 * exp(-((dc / 0.90) * (dc / 0.90)));
		if (x > 34.0 && x < 52.0 && y > 352.0 && y < 367.0)
		{
			double vx = 39.0 + rtm_clamp(floor((x - 39.0) * 0.25 + 0.5), 0.0, 2.0) * 4.0;
			double dv = rtm_pel_rbox_dist(x, y, vx, 359.4, 1.25, 3.6, 0.7);
			if (dv < 0.8) h -= 0.95 * rtm_smooth((0.8 - dv) / 1.4);
		}
	}
	else if (x < 241.0 && y <= 62.0)
	{
		double ds = rtm_pel_rbox_dist(x, y, 116.85, 5.15, 29.45, 5.05, 1.0);
		double dc = rtm_pel_rbox_dist(x, y, 100.65, 3.45, 6.05, 3.35, 0.52);
		double dl = rtm_hypot(x - 122.6, y - 34.5);
		double dj = fabs(y - 24.0);
		if (y > 23.0 && y < 60.0) dj = rtm_min(dj, rtm_min(fabs(x - 97.0), fabs(x - 172.5)));
		if (ds < 2.5) h += -0.43 * rtm_smooth((-ds) / 1.2) + 0.32 * exp(-(((ds - 1.08) / 0.55) * ((ds - 1.08) / 0.55)));
		if (dc < 1.5) h += 0.38 * rtm_smooth((-dc + 0.5) / 1.0);
		if (dl < 4.5) h += -0.51 * rtm_smooth((3.28 - dl) / 1.0) + 0.35 * rtm_smooth((1.44 - dl) / 0.7);
		if (dj < 2.2) h -= 0.65 * exp(-((dj / 0.75) * (dj / 0.75)));
	}
	else if (y > 184.0 && y < 336.0 && x < 390.0)
	{
		double ds = rtm_min(rtm_pel_seg_dist(x, y, 24.0, 310.0, 239.0, 310.0),
		            rtm_min(rtm_pel_seg_dist(x, y, 118.0, 239.0, 246.0, 207.0),
		                    rtm_pel_seg_dist(x, y, 136.0, 263.0, 252.0, 229.0)));
		double dv = rtm_pel_rbox_dist(x, y, 251.4, 253.0, 10.1, 3.8, 2.9);
		if (ds < 2.0) h -= 0.68 * exp(-((ds / 0.80) * (ds / 0.80)));
		if (dv < 2.0) h += -0.37 * rtm_smooth((-dv) / 1.0) + 0.28 * exp(-(((dv - 0.72) / 0.45) * ((dv - 0.72) / 0.45)));
	}
	return h;
}

static void rtm_pel_apply_disp_and_normals(
	struct rtm_subpart_d *sp,
	const uint32_t *vw,
	int64_t nw,
	double *step_xyz,
	double area_min,
	double backoff)
{
	uint32_t vc = sp->vcount, tc = sp->tcount;
	double *orig_p = (double *)malloc((size_t)vc * 3u * sizeof(double));
	double *old_a  = (double *)malloc((size_t)tc * 3u * sizeof(double));
	double *tsign  = (double *)malloc((size_t)tc * sizeof(double));
	double *old_wn = (double *)calloc((size_t)nw * 3u, sizeof(double));
	double *new_wn = (double *)calloc((size_t)nw * 3u, sizeof(double));
	uint8_t *bad_w = (uint8_t *)malloc((size_t)nw);
	if (!orig_p || !old_a || !tsign || !old_wn || !new_wn || !bad_w)
	{
		free(orig_p); free(old_a); free(tsign); free(old_wn); free(new_wn); free(bad_w);
		return;
	}
	for (uint32_t i = 0; i < vc; i++) memcpy(&orig_p[i * 3u], sp->verts[i].p, 24u);
	for (uint32_t t = 0; t < tc; t++)
	{
		uint32_t i0 = sp->tris[t*3u+0u], i1 = sp->tris[t*3u+1u], i2 = sp->tris[t*3u+2u];
		double ax[3];
		v3_tri_area(&orig_p[i0*3u], &orig_p[i1*3u], &orig_p[i2*3u], ax);
		double mn[3] = {
			sp->verts[i0].n[0]+sp->verts[i1].n[0]+sp->verts[i2].n[0],
			sp->verts[i0].n[1]+sp->verts[i1].n[1]+sp->verts[i2].n[1],
			sp->verts[i0].n[2]+sp->verts[i1].n[2]+sp->verts[i2].n[2]
		};
		double s = (v3_dot(ax, mn) < 0.0) ? -1.0 : 1.0;
		memcpy(&old_a[t*3u], ax, 24u);
		tsign[t] = s;
		uint32_t ws[3] = { vw[i0], vw[i1], vw[i2] };
		for (int c = 0; c < 3; c++)
			for (int d = 0; d < 3; d++) old_wn[ws[c]*3u+d] += ax[d] * s;
	}
	for (int iter = 0; iter < 48; iter++)
	{
		int any = 0;
		memset(bad_w, 0, (size_t)nw);
		for (uint32_t t = 0; t < tc; t++)
		{
			uint32_t i0 = sp->tris[t*3u+0u], i1 = sp->tris[t*3u+1u], i2 = sp->tris[t*3u+2u];
			uint32_t w0 = vw[i0], w1 = vw[i1], w2 = vw[i2];
			double p0[3], p1[3], p2[3], na[3];
			for (int d = 0; d < 3; d++)
			{
				p0[d] = orig_p[i0*3u+d] + step_xyz[w0*3u+d];
				p1[d] = orig_p[i1*3u+d] + step_xyz[w1*3u+d];
				p2[d] = orig_p[i2*3u+d] + step_xyz[w2*3u+d];
			}
			v3_tri_area(p0, p1, p2, na);
			const double *oa = &old_a[t*3u];
			double old2 = v3_dot(oa, oa);
			if (old2 > 1e-18 && v3_dot(oa, na) < area_min * old2)
			{
				bad_w[w0] = bad_w[w1] = bad_w[w2] = 1;
				any = 1;
			}
		}
		if (!any) break;
		for (int64_t w = 0; w < nw; w++)
			if (bad_w[w]) for (int d = 0; d < 3; d++) step_xyz[w*3+d] *= backoff;
	}
	for (uint32_t i = 0; i < vc; i++)
		for (int d = 0; d < 3; d++) sp->verts[i].p[d] = orig_p[i*3u+d] + step_xyz[vw[i]*3u+d];
	for (uint32_t t = 0; t < tc; t++)
	{
		uint32_t i0 = sp->tris[t*3u+0u], i1 = sp->tris[t*3u+1u], i2 = sp->tris[t*3u+2u];
		double ax[3];
		v3_tri_area(sp->verts[i0].p, sp->verts[i1].p, sp->verts[i2].p, ax);
		uint32_t ws[3] = { vw[i0], vw[i1], vw[i2] };
		for (int c = 0; c < 3; c++)
			for (int d = 0; d < 3; d++) new_wn[ws[c]*3u+d] += ax[d] * tsign[t];
	}
	for (int64_t w = 0; w < nw; w++) { v3_unit(&old_wn[w*3]); v3_unit(&new_wn[w*3]); }
	for (uint32_t i = 0; i < vc; i++)
	{
		uint32_t w = vw[i];
		double old_n[3] = { sp->verts[i].n[0], sp->verts[i].n[1], sp->verts[i].n[2] };
		double s[3] = { new_wn[w*3u+0u]-old_wn[w*3u+0u], new_wn[w*3u+1u]-old_wn[w*3u+1u], new_wn[w*3u+2u]-old_wn[w*3u+2u] };
		double sl = v3_len(s);
		double sc = (sl > 0.86) ? (0.86 / sl) : 1.0;
		double nn[3] = { old_n[0] + s[0]*sc, old_n[1] + s[1]*sc, old_n[2] + s[2]*sc };
		if (v3_unit(nn) > 1e-8)
		{
			memcpy(sp->verts[i].n, nn, sizeof(nn));
			rtm_vert_reorth_tbn(&sp->verts[i], old_n);
		}
	}
	free(orig_p); free(old_a); free(tsign); free(old_wn); free(new_wn); free(bad_w);
}

static void rtm_pel_add_edge_rounding(
	const struct rtm_subpart_d *sp,
	const uint32_t *vw,
	int64_t nw,
	const uint8_t *pinned,
	double max_bend,
	double strength,
	double *step_xyz)
{
	uint32_t vc = sp->vcount, tc = sp->tcount;
	double *wpos = (double *)calloc((size_t)nw * 3u, sizeof(double));
	uint32_t *wcnt = (uint32_t *)calloc((size_t)nw, sizeof(uint32_t));
	uint32_t *wfc  = (uint32_t *)calloc((size_t)nw, sizeof(uint32_t));
	double *wmid = (double *)calloc((size_t)nw * 3u, sizeof(double));
	uint32_t *wdeg = (uint32_t *)calloc((size_t)nw, sizeof(uint32_t));
	double *wavg = (double *)calloc((size_t)nw * 3u, sizeof(double));
	uint8_t *open_w = (uint8_t *)calloc((size_t)nw, 1u);
	struct rtm_jkl_edge *edges = (struct rtm_jkl_edge *)malloc((size_t)tc * 3u * sizeof(*edges));
	if (!wpos || !wcnt || !wfc || !wmid || !wdeg || !wavg || !open_w || !edges)
	{
		free(wpos); free(wcnt); free(wfc); free(wmid); free(wdeg); free(wavg); free(open_w); free(edges);
		return;
	}
	for (uint32_t i = 0; i < vc; i++)
	{
		uint32_t w = vw[i];
		for (int d = 0; d < 3; d++) wpos[w*3u+d] += sp->verts[i].p[d];
		wcnt[w]++;
	}
	for (int64_t w = 0; w < nw; w++)
		if (wcnt[w]) for (int d = 0; d < 3; d++) wpos[w*3+d] /= (double)wcnt[w];

	uint32_t ec = 0u;
	for (uint32_t t = 0; t < tc; t++)
	{
		uint32_t i0 = sp->tris[t*3u+0u], i1 = sp->tris[t*3u+1u], i2 = sp->tris[t*3u+2u];
		uint32_t ws[3] = { vw[i0], vw[i1], vw[i2] };
		double fn[3];
		v3_tri_area(sp->verts[i0].p, sp->verts[i1].p, sp->verts[i2].p, fn);
		double mn[3] = {
			sp->verts[i0].n[0]+sp->verts[i1].n[0]+sp->verts[i2].n[0],
			sp->verts[i0].n[1]+sp->verts[i1].n[1]+sp->verts[i2].n[1],
			sp->verts[i0].n[2]+sp->verts[i1].n[2]+sp->verts[i2].n[2]
		};
		double s = (v3_dot(fn, mn) < 0.0) ? -1.0 : 1.0;
		fn[0] *= s; fn[1] *= s; fn[2] *= s;
		if (v3_unit(fn) > 1e-12)
		{
			for (int c = 0; c < 3; c++)
			{
				for (int d = 0; d < 3; d++) wavg[ws[c]*3u+d] += fn[d];
				wfc[ws[c]]++;
			}
		}
		for (int k = 0; k < 3; k++)
		{
			uint32_t a = ws[k], b = ws[(k + 1) % 3];
			if (a == b) continue;
			edges[ec].a = (a < b) ? a : b;
			edges[ec].b = (a < b) ? b : a;
			ec++;
		}
	}
	qsort(edges, ec, sizeof(*edges), rtm_cmp_jkl_edge);
	for (uint32_t idx = 0; idx < ec; )
	{
		uint32_t run = 1u;
		while (idx + run < ec && edges[idx+run].a == edges[idx].a && edges[idx+run].b == edges[idx].b) run++;
		uint32_t a = edges[idx].a, b = edges[idx].b;
		for (int d = 0; d < 3; d++) { wmid[a*3u+d] += wpos[b*3u+d]; wmid[b*3u+d] += wpos[a*3u+d]; }
		wdeg[a]++; wdeg[b]++;
		if (run != 2u) { open_w[a] = 1; open_w[b] = 1; }
		idx += run;
	}
	for (int64_t w = 0; w < nw; w++)
	{
		if (open_w[w] || (pinned && pinned[w]) || !wdeg[w] || !wfc[w]) continue;
		double a[3] = { wavg[w*3+0]/(double)wfc[w], wavg[w*3+1]/(double)wfc[w], wavg[w*3+2]/(double)wfc[w] };
		double al = v3_len(a);
		if (al < 1e-6) continue;
		double crease = rtm_clamp((0.99 - al) * 9.0, 0.0, 1.0);
		if (crease <= 1e-5) continue;
		a[0] /= al; a[1] /= al; a[2] /= al;
		double b[3] = {
			wmid[w*3+0]/(double)wdeg[w] - wpos[w*3+0],
			wmid[w*3+1]/(double)wdeg[w] - wpos[w*3+1],
			wmid[w*3+2]/(double)wdeg[w] - wpos[w*3+2]
		};
		double proj = rtm_clamp(v3_dot(b, a), -max_bend, max_bend) * crease * strength;
		for (int d = 0; d < 3; d++) step_xyz[w*3+d] += a[d] * proj;
	}
	free(wpos); free(wcnt); free(wfc); free(wmid); free(wdeg); free(wavg); free(open_w); free(edges);
}

static int rtm_pelican_refine_subpart(struct rtm_subpart_d *sp, int role, int tier)
{
	if (role == RTM_PEL_NONE || sp->vcount < 3u || sp->tcount < 1u)
		return 1;
	if (tier >= 2)
		return rtm_subpart_pn_refine(sp, 0, 0u);

	uint32_t max_tris = (role == RTM_PEL_HULL) ? ((tier == 0) ? 18000u : 8000u)
		: ((role == RTM_PEL_SEAT_NET) ? ((tier == 0) ? 6000u : 2500u) : 6000u);
	int max_passes = (role == RTM_PEL_SEAT_NET) ? ((tier == 0) ? 4 : 2)
		: ((role == RTM_PEL_HULL) ? ((tier == 0) ? 3 : 2) : 0);

	/* 1. Conforming welded-edge subdivision */
	for (int pass = 0; pass < max_passes && sp->tcount < max_tris; pass++)
	{
		uint32_t vc = sp->vcount, tc = sp->tcount;
		uint32_t *vw = (uint32_t *)malloc((size_t)vc * sizeof(uint32_t));
		double *wpos = (double *)malloc((size_t)vc * 3u * sizeof(double));
		int16_t *wbone = (int16_t *)malloc((size_t)vc * sizeof(int16_t));
		uint64_t wcap = 64u;
		while (wcap < (uint64_t)tc * 8u) wcap <<= 1;
		uint64_t wmask = wcap - 1u;
		struct rtm_rg_edge *wtab = (struct rtm_rg_edge *)calloc((size_t)wcap, sizeof(*wtab));
		if (!vw || !wpos || !wbone || !wtab)
		{
			free(vw); free(wpos); free(wbone); free(wtab); break;
		}
		rtm_weld_pos_bone(sp->verts, vc, 2.5e-4, 1, vw, wpos, wbone);
		uint32_t marked = 0u;
		for (uint32_t t = 0; t < tc; t++)
		{
			uint32_t idx[3] = { sp->tris[t*3u+0u], sp->tris[t*3u+1u], sp->tris[t*3u+2u] };
			for (int e = 0; e < 3; e++)
			{
				uint32_t ia = idx[e], ib = idx[(e + 1) % 3];
				double ua = rtm_pel_uv_atlas(sp->verts[ia].uv[0]), va = rtm_pel_uv_atlas(sp->verts[ia].uv[1]);
				double ub = rtm_pel_uv_atlas(sp->verts[ib].uv[0]), vb = rtm_pel_uv_atlas(sp->verts[ib].uv[1]);
				double mx = 0.5 * (ua + ub), my = 0.5 * (va + vb);
				double sz = rtm_hypot(ub - ua, vb - va);
				int want = 0;
				if (role == RTM_PEL_SEAT_NET)
				{
					if (mx > 16.0 && mx < 94.0 && my > 141.0 && my < 245.0 && sz > 4.2) want = 1;
				}
				else if (role == RTM_PEL_HULL && !rtm_pel_hull_pinned(mx, my))
				{
					int wing = (mx < 148.0 && my > 350.0 && my < 482.0);
					int deck = (mx < 241.0 && my <= 62.0);
					int side = (my > 184.0 && my < 336.0 && mx < 390.0);
					if (wing || deck || side)
					{
						double lim = wing ? 2.4 : (deck ? 3.2 : 4.8);
						if (sz > lim && rtm_pel_hull_fdist(mx, my) < 0.65 * sz + 1.2) want = 1;
					}
				}
				if (want && rtm_rg_mark_edge(wtab, wmask, vw[ia], vw[ib]))
					marked++;
			}
		}
		if (marked == 0u || tc + marked * 2u > max_tris)
		{
			free(vw); free(wpos); free(wbone); free(wtab); break;
		}
		int ok = rtm_rg_emit_splits(sp, vw, wtab, wmask);
		free(vw); free(wpos); free(wbone); free(wtab);
		if (!ok) break;
	}

	/* 2. Role-specific R6 displacement */
	uint32_t vc = sp->vcount, tc = sp->tcount;
	uint32_t *vw = (uint32_t *)malloc((size_t)vc * sizeof(uint32_t));
	double *wpos = (double *)malloc((size_t)vc * 3u * sizeof(double));
	int16_t *wbone = (int16_t *)malloc((size_t)vc * sizeof(int16_t));
	if (!vw || !wpos || !wbone) { free(vw); free(wpos); free(wbone); return 0; }
	int64_t nw = rtm_weld_pos_bone(sp->verts, vc, 2.5e-4, 1, vw, wpos, wbone);
	double *step_xyz = (nw > 0) ? (double *)calloc((size_t)nw * 3u, sizeof(double)) : NULL;
	uint32_t *wcnt = (nw > 0) ? (uint32_t *)calloc((size_t)nw, sizeof(uint32_t)) : NULL;
	if (nw > 0 && step_xyz && wcnt)
	{
		if (role == RTM_PEL_SEAT_NET)
		{
			uint8_t *is_pad = (uint8_t *)calloc((size_t)nw, 1u);
			double *next_s = (double *)calloc((size_t)nw * 3u, sizeof(double));
			uint32_t *deg = (uint32_t *)calloc((size_t)nw, sizeof(uint32_t));
			if (is_pad && next_s && deg)
			{
				for (uint32_t i = 0; i < vc; i++)
				{
					double a = rtm_pel_uv_atlas(sp->verts[i].uv[0]), b = rtm_pel_uv_atlas(sp->verts[i].uv[1]);
					uint32_t w = vw[i];
					wcnt[w]++;
					if (a > 17.0 && a < 91.0 && b > 145.0 && b < 243.0)
					{
						int back = (b < 191.0);
						double xx = a - 54.0, yy = b - (back ? 169.0 : 216.5);
						double r = back ? 20.0 : 23.5;
						double ex = fabs(xx) - 26.0, ey = fabs(yy) - (r - 7.0);
						double mx = ex > 0.0 ? ex : 0.0, my = ey > 0.0 ? ey : 0.0;
						double em = ex > ey ? ex : ey;
						double inside = 7.0 - (rtm_hypot(mx, my) + (em < 0.0 ? em : 0.0));
						double lx = xx / 16.0, ly = (yy - 2.0) / 11.0;
						double load = exp(-(lx*lx + ly*ly));
						double phase = sp->verts[i].p[0] * 11.3;
						double gathers = sin(0.55*xx + 0.18*yy + phase) * sin(0.24*xx - 0.46*yy);
						double t1 = (inside - 3.0) / 1.85, t2 = (inside - 5.0) / 1.58;
						double height = (0.023 - 0.008*load + 0.0020*gathers*exp(-fabs(inside - 6.0)*0.17))
						              * rtm_smooth((inside + 1.7) / 12.0);
						height += 0.0021 * exp(-(t1*t1)) - 0.0014 * exp(-(t2*t2));
						is_pad[w] = 1;
						if (back) step_xyz[w*3u+1u] += (-rtm_sign(sp->verts[i].p[1])) * (height * 0.61);
						else      step_xyz[w*3u+2u] += height;
					}
				}
				for (int64_t w = 0; w < nw; w++)
					if (wcnt[w]) for (int d = 0; d < 3; d++) step_xyz[w*3+d] /= (double)wcnt[w];
				for (int p = 0; p < 4; p++)
				{
					memset(next_s, 0, (size_t)nw * 3u * sizeof(double));
					memset(deg, 0, (size_t)nw * sizeof(uint32_t));
					for (uint32_t t = 0; t < tc; t++)
					{
						uint32_t w0 = vw[sp->tris[t*3u+0u]], w1 = vw[sp->tris[t*3u+1u]], w2 = vw[sp->tris[t*3u+2u]];
						for (int d = 0; d < 3; d++)
						{
							next_s[w0*3u+d] += step_xyz[w1*3u+d];
							next_s[w1*3u+d] += step_xyz[w2*3u+d];
							next_s[w2*3u+d] += step_xyz[w0*3u+d];
						}
						deg[w0]++; deg[w1]++; deg[w2]++;
					}
					for (int64_t w = 0; w < nw; w++)
						if (is_pad[w] && deg[w])
							for (int d = 0; d < 3; d++)
								step_xyz[w*3+d] = 0.42*step_xyz[w*3+d] + 0.58*(next_s[w*3+d]/(double)deg[w]);
				}
				rtm_pel_apply_disp_and_normals(sp, vw, nw, step_xyz, 0.35, 0.36);
			}
			free(is_pad); free(next_s); free(deg);
		}
		else if (role == RTM_PEL_HULL)
		{
			uint8_t *pinned = (uint8_t *)calloc((size_t)nw, 1u);
			if (pinned)
			{
				for (uint32_t i = 0; i < vc; i++)
				{
					double x = rtm_pel_uv_atlas(sp->verts[i].uv[0]), y = rtm_pel_uv_atlas(sp->verts[i].uv[1]);
					uint32_t w = vw[i];
					wcnt[w]++;
					if (rtm_pel_hull_pinned(x, y)) { pinned[w] = 1; continue; }
					double h = rtm_pel_hull_relief(x, y);
					if (fabs(h) > 0.058)
					{
						double fold = 0.0061 * rtm_clamp(h, -1.36, 0.72)
						            * rtm_smooth((fabs(h) - 0.058) * 5.0)
						            * ((y > 350.0) ? 1.0 : 0.73);
						for (int d = 0; d < 3; d++) step_xyz[w*3u+d] += sp->verts[i].n[d] * fold;
					}
				}
				for (int64_t w = 0; w < nw; w++)
				{
					if (pinned[w]) step_xyz[w*3+0] = step_xyz[w*3+1] = step_xyz[w*3+2] = 0.0;
					else if (wcnt[w]) for (int d = 0; d < 3; d++) step_xyz[w*3+d] /= (double)wcnt[w];
				}
				rtm_pel_add_edge_rounding(sp, vw, nw, pinned, (tier == 0) ? 0.018 : 0.012, (tier == 0) ? 0.73 : 0.55, step_xyz);
				rtm_pel_apply_disp_and_normals(sp, vw, nw, step_xyz, 0.42, 0.42);
				free(pinned);
			}
		}
		else if (role == RTM_PEL_BAY)
		{
			uint8_t *pinned = (uint8_t *)calloc((size_t)nw, 1u);
			if (pinned)
			{
				for (uint32_t i = 0; i < vc; i++)
				{
					double x = rtm_pel_uv_atlas(sp->verts[i].uv[0]), y = rtm_pel_uv_atlas(sp->verts[i].uv[1]);
					if (x > 350.0 || (x > 155.0 && x < 260.0 && y < 70.0) || (x < 115.0 && y > 440.0))
						pinned[vw[i]] = 1;
				}
				rtm_pel_add_edge_rounding(sp, vw, nw, pinned, 0.004, 0.25, step_xyz);
				rtm_pel_apply_disp_and_normals(sp, vw, nw, step_xyz, 0.50, 0.42);
				free(pinned);
			}
		}
	}
	free(step_xyz); free(wcnt); free(vw); free(wpos); free(wbone);
	return 1;
}

/* ---------- 64-bit Double-Precision FP Hard-Surface Bevel & Rest-Space Profiles ---------- */

enum
{
	RTM_FP_PROF_NONE           = 0,
	RTM_FP_PROF_SHOTGUN        = 1,
	RTM_FP_PROF_PISTOL         = 2,
	RTM_FP_PROF_LAUNCHER_BODY  = 3,
	RTM_FP_PROF_LAUNCHER_TUBES = 4
};

struct rtm_bev_edge
{
	uint32_t w_lo;
	uint32_t w_hi;
	uint32_t adj_count;
	uint32_t tri[2];
	uint32_t opp_weld[2];
	int      is_beveled;
	double   shift[3];
	double   middle[3];
	double   band;
};

static void rtm_bev_edge_insert(
	struct rtm_bev_edge *tab,
	uint64_t mask,
	uint32_t wa,
	uint32_t wb,
	uint32_t w_opp,
	uint32_t tri_idx)
{
	if (wa == wb) return;
	uint32_t lo = (wa < wb) ? wa : wb;
	uint32_t hi = (wa < wb) ? wb : wa;
	uint64_t slot = rtm_hash_u64_pair(lo, hi) & mask;
	for (;;)
	{
		struct rtm_bev_edge *e = &tab[slot];
		if (e->adj_count == 0u)
		{
			e->w_lo = lo;
			e->w_hi = hi;
			e->adj_count = 1u;
			e->tri[0] = tri_idx;
			e->opp_weld[0] = w_opp;
			e->tri[1] = UINT32_MAX;
			e->opp_weld[1] = UINT32_MAX;
			return;
		}
		if (e->w_lo == lo && e->w_hi == hi)
		{
			if (e->adj_count == 1u)
			{
				e->tri[1] = tri_idx;
				e->opp_weld[1] = w_opp;
			}
			e->adj_count++;
			return;
		}
		slot = (slot + 1u) & mask;
	}
}

static const struct rtm_bev_edge *rtm_bev_edge_find(
	const struct rtm_bev_edge *tab,
	uint64_t mask,
	uint32_t wa,
	uint32_t wb)
{
	if (wa == wb) return NULL;
	uint32_t lo = (wa < wb) ? wa : wb;
	uint32_t hi = (wa < wb) ? wb : wa;
	uint64_t slot = rtm_hash_u64_pair(lo, hi) & mask;
	for (;;)
	{
		const struct rtm_bev_edge *e = &tab[slot];
		if (e->adj_count == 0u) return NULL;
		if (e->w_lo == lo && e->w_hi == hi) return e;
		slot = (slot + 1u) & mask;
	}
}

static double rtm_point_to_line_alt(const double p_opp[3], const double p_a[3], const double p_b[3])
{
	double ab[3], ap[3], cr[3];
	v3_sub(p_b, p_a, ab);
	if (v3_unit(ab) <= 1e-10) return 0.0;
	v3_sub(p_opp, p_a, ap);
	v3_cross(ab, ap, cr);
	return v3_len(cr);
}

static double rtm_bevel_edge_param(int k, int step_k, int bev_a, int bev_b)
{
	if (k <= 0) return 0.0;
	if (k >= step_k) return 1.0;
	double t = (double)k / (double)step_k;
	if (bev_a && bev_b)
	{
		if (t <= 0.5) return 0.5 * pow(2.0 * t, 2.1);
		return 1.0 - 0.5 * pow(2.0 * (1.0 - t), 2.1);
	}
	if (bev_a) return pow(t, 2.2);
	if (bev_b) return 1.0 - pow(1.0 - t, 2.2);
	return t;
}

static void rtm_eval_bevel_subvert(
	const struct rt_refine_vert_d *va,
	const struct rt_refine_vert_d *vb,
	const struct rt_refine_vert_d *vc,
	const uint32_t tri_w[3],
	const struct rtm_bev_edge *const tri_edges[3],
	const double tri_alts[3],
	const uint32_t *v_bev_count,
	const double *v_corner_shift,
	const double *v_corner_mid,
	const double *v_band_min,
	int max_nodes,
	double w0, double w1, double w2,
	struct rt_refine_vert_d *out_v,
	double out_base_p[3])
{
	double weights[3] = { w0, w1, w2 };
	const struct rt_refine_vert_d *corners[3] = { va, vb, vc };
	double base_p[3], disp[3] = { 0.0, 0.0, 0.0 }, nrm[3], tan_v[3], bin_v[3];
	int corner_idx = -1, zero_idx = -1, zero_count = 0;

	for (int d = 0; d < 3; d++)
	{
		base_p[d] = w0 * va->p[d] + w1 * vb->p[d] + w2 * vc->p[d];
		nrm[d]    = w0 * va->n[d] + w1 * vb->n[d] + w2 * vc->n[d];
		tan_v[d]  = w0 * va->t[d] + w1 * vb->t[d] + w2 * vc->t[d];
		bin_v[d]  = w0 * va->b[d] + w1 * vb->b[d] + w2 * vc->b[d];
	}
	memcpy(out_base_p, base_p, sizeof(base_p));
	if (v3_unit(nrm) <= 1e-12) { nrm[0] = 0.0; nrm[1] = 0.0; nrm[2] = 1.0; }

	for (int k = 0; k < 3; k++)
	{
		if (weights[k] >= 1.0 - 1e-9) corner_idx = k;
		if (weights[k] <= 1e-9) { zero_idx = k; zero_count++; }
	}

	if (corner_idx >= 0)
	{
		uint32_t wc = tri_w[corner_idx];
		if (v_bev_count[wc] > 0u)
		{
			memcpy(disp, &v_corner_shift[wc * 3u], sizeof(disp));
			memcpy(nrm,  &v_corner_mid[wc * 3u], sizeof(nrm));
			if (v3_unit(nrm) <= 1e-12) { nrm[0] = 0.0; nrm[1] = 0.0; nrm[2] = 1.0; }
		}
	}
	else if (zero_count == 1)
	{
		int i0 = (zero_idx + 1) % 3;
		int i1 = (zero_idx + 2) % 3;
		uint32_t wa = tri_w[i0], wb = tri_w[i1];
		double t = rtm_clamp(weights[i1], 0.0, 1.0);
		const struct rtm_bev_edge *e = tri_edges[i0];
		if (e && e->is_beveled)
		{
			double ea = pow(1.0 - t, 3.0);
			double eb = pow(t, 3.0);
			double em = 1.0 - ea - eb;
			if (em < 0.0) em = 0.0;
			for (int d = 0; d < 3; d++)
			{
				disp[d] = ea * v_corner_shift[wa * 3u + d] + eb * v_corner_shift[wb * 3u + d] + em * e->shift[d];
				nrm[d]  = ea * v_corner_mid[wa * 3u + d]   + eb * v_corner_mid[wb * 3u + d]   + em * e->middle[d];
			}
			if (v3_unit(nrm) <= 1e-12) { nrm[0] = 0.0; nrm[1] = 0.0; nrm[2] = 1.0; }
		}
		else
		{
			double dv[3];
			v3_sub(corners[i1]->p, corners[i0]->p, dv);
			double elen = v3_len(dv);
			if (v_bev_count[wa] > 0u && v_band_min[wa] > 1e-7)
			{
				double u = rtm_clamp(1.0 - (t * elen) / v_band_min[wa], 0.0, 1.0);
				double fa = pow(u, 1.6);
				double fa2 = fa * fa;
				for (int d = 0; d < 3; d++)
				{
					disp[d] += v_corner_shift[wa * 3u + d] * fa2;
					nrm[d]  += (v_corner_mid[wa * 3u + d] - nrm[d]) * fa;
				}
				if (v3_unit(nrm) <= 1e-12) { nrm[0] = 0.0; nrm[1] = 0.0; nrm[2] = 1.0; }
			}
			if (v_bev_count[wb] > 0u && v_band_min[wb] > 1e-7)
			{
				double u = rtm_clamp(1.0 - ((1.0 - t) * elen) / v_band_min[wb], 0.0, 1.0);
				double fb = pow(u, 1.6);
				double fb2 = fb * fb;
				for (int d = 0; d < 3; d++)
				{
					disp[d] += v_corner_shift[wb * 3u + d] * fb2;
					nrm[d]  += (v_corner_mid[wb * 3u + d] - nrm[d]) * fb;
				}
				if (v3_unit(nrm) <= 1e-12) { nrm[0] = 0.0; nrm[1] = 0.0; nrm[2] = 1.0; }
			}
		}
	}
	else
	{
		for (int k = 0; k < 3; k++)
		{
			const struct rtm_bev_edge *e = tri_edges[k];
			int opp = (k + 2) % 3;
			if (e && e->is_beveled && e->band > 1e-7)
			{
				double dist = weights[opp] * tri_alts[k];
				double u = rtm_clamp(1.0 - dist / e->band, 0.0, 1.0);
				double fade = pow(u, 1.6);
				double fade2 = fade * fade;
				for (int d = 0; d < 3; d++)
				{
					disp[d] += e->shift[d] * fade2;
					nrm[d]  += (e->middle[d] - nrm[d]) * fade;
				}
				if (v3_unit(nrm) <= 1e-12) { nrm[0] = 0.0; nrm[1] = 0.0; nrm[2] = 1.0; }
			}
		}
	}

	for (int d = 0; d < 3; d++)
	{
		out_v->p[d] = base_p[d] + disp[d];
		out_v->n[d] = nrm[d];
		out_v->t[d] = tan_v[d];
		out_v->b[d] = bin_v[d];
	}
	out_v->uv[0] = w0 * va->uv[0] + w1 * vb->uv[0] + w2 * vc->uv[0];
	out_v->uv[1] = w0 * va->uv[1] + w1 * vb->uv[1] + w2 * vc->uv[1];
	rtm_skin_bary_top2(va, vb, vc, w0, w1, w2, max_nodes, &out_v->n0, &out_v->w0, &out_v->n1, &out_v->w1);
	rtm_vert_reorth_tbn(out_v, NULL);
}

/* ---------- FP Rest-Space Smooth Normal Profiles (Shotgun FP & Pistol FP) ---------- */

static double rtm_pistol_arch_dist(double y, double z)
{
	double ay = fabs(y) / 5.07;
	double az = (z - 23.47) / 4.82;
	if (az < 0.0) az = 0.0;
	double py = (ay > 0.0) ? pow(ay, 2.13) : 0.0;
	double pz = (az > 0.0) ? pow(az, 2.13) : 0.0;
	if (py + pz <= 0.0) return -5.07;
	return 5.07 * (pow(py + pz, 1.0 / 2.13) - 1.0);
}

static double rtm_pistol_arch_shape(double y, double z, double span)
{
	double tilt = z - 26.33;
	double slope = 0.5 * (tilt + sqrt(tilt * tilt + 0.38 * 0.38));
	return -37.23 + 0.296 * slope
		+ 0.127 * (1.0 - rtm_smooth_range(-span, span, rtm_pistol_arch_dist(y, z)));
}

static uint32_t rtm_fp_apply_normal_profile(
	struct rt_refine_vert_d *verts,
	uint32_t vcount,
	uint32_t orig_tcount,
	int profile)
{
	uint32_t smoothed = 0u;
	if (!verts || !vcount || profile == RTM_FP_PROF_NONE)
		return 0u;

	if (profile == RTM_FP_PROF_SHOTGUN)
	{
		/* Whole FP shotgun gun (1386 tris) or rigid node[0] (728 tris, identity bind transform) */
		if (orig_tcount != 1386u && orig_tcount != 728u)
			return 0u;
		for (uint32_t i = 0; i < vcount; i++)
		{
			struct rt_refine_vert_d *v = &verts[i];
			double x = v->p[0] * 1000.0;
			double y = v->p[1] * 1000.0;
			double z = v->p[2] * 1000.0;
			double ramp = rtm_smooth_range(-92.0, -95.5, x)
				* rtm_smooth_range(-193.0, -148.0, x)
				* rtm_smooth_range(8.5, 13.5, z);
			if (ramp <= 0.0) continue;

			double h = rtm_smooth_range(-94.5, -99.7, x);
			double tilt = 0.34 * sin(h * RT_REFINE_PI) - 0.038 * h;
			double angle = (0.092 + 0.035 * h) * y
				+ 0.73 * rtm_sign(y) * rtm_smooth_range(2.1, 6.5, fabs(y));
			double ca = cos(angle), sa = sin(angle);
			double g[3] = { tilt * ca, sa, ca };
			if (v3_unit(g) <= 1e-8) continue;

			double old_n[3] = { v->n[0], v->n[1], v->n[2] };
			double weight = ramp * rtm_smooth_range(0.05, 0.46, v3_dot(g, old_n));
			if (weight <= 0.0) continue;

			double b[3] = {
				old_n[0] + weight * (g[0] - old_n[0]),
				old_n[1] + weight * (g[1] - old_n[1]),
				old_n[2] + weight * (g[2] - old_n[2])
			};
			if (v3_unit(b) <= 1e-8) continue;
			if (v3_dot(old_n, b) > 0.35)
			{
				memcpy(v->n, b, sizeof(b));
				rtm_vert_reorth_tbn(v, old_n);
				smoothed++;
			}
		}
	}
	else if (profile == RTM_FP_PROF_PISTOL)
	{
		/* Exact bind-space translation recovery for whole FP pistol (1156/276),
		 * rigid node[0] frame (766 tris, R=I), and rigid node[2] slide (272 tris, R=I). */
		double off_x = 0.0, off_y = 0.0, off_z = 0.0;
		if (orig_tcount == 1156u || orig_tcount == 276u)
		{
			off_x = 0.0; off_y = 0.0; off_z = 0.0;
		}
		else if (orig_tcount == 766u)
		{
			off_x = 0.000726240; off_y = 0.0; off_z = 0.001276220;
		}
		else if (orig_tcount == 272u)
		{
			off_x = 0.014374999; off_y = 0.0; off_z = -0.027312500;
		}
		else
		{
			return 0u;
		}

		for (uint32_t i = 0; i < vcount; i++)
		{
			struct rt_refine_vert_d *v = &verts[i];
			double x = (v->p[0] - off_x) * 1000.0;
			double y = (v->p[1] - off_y) * 1000.0;
			double z = (v->p[2] - off_z) * 1000.0;
			double u = rtm_fract(v->uv[0]) * 512.0;
			double tv = rtm_fract(v->uv[1]) * 512.0;
			double old_n[3] = { v->n[0], v->n[1], v->n[2] };

			if (u > 427.0 && tv > 322.0 && tv < 482.0 && z > 25.1 && x > 14.0)
			{
				double w = fabs(y);
				double bend = (0.105 * w
					+ 0.636 * rtm_smooth_range(1.54, 4.29, w)
					+ 0.315 * rtm_smooth_range(4.35, 6.9, w)) * rtm_sign(y);
				double tilt = -0.49
					+ 0.5 * rtm_smooth_range(17.0, 33.0, x)
					+ 0.26 * rtm_smooth_range(37.0, 44.0, x);
				double cb = cos(bend);
				double g[3] = { sin(tilt) * cb, sin(bend), cos(tilt) * cb };
				if (v3_unit(g) > 1e-8 && v3_dot(g, old_n) > 0.5)
				{
					memcpy(v->n, g, sizeof(g));
					rtm_vert_reorth_tbn(v, old_n);
					smoothed++;
				}
			}
			else if (u > 315.5 && u < 427.0 && tv > 404.0 && x < -34.0)
			{
				double d = rtm_pistol_arch_dist(y, z);
				double shade = (1.0 - rtm_smooth_range(0.54, 1.43, d))
					* (1.0 - rtm_smooth_range(28.5, 29.72, z));
				if (shade > 0.0)
				{
					double eps = 0.003;
					double sy = (rtm_pistol_arch_shape(y + eps, z, 0.21) - rtm_pistol_arch_shape(y - eps, z, 0.21)) / (2.0 * eps);
					double sz = (rtm_pistol_arch_shape(y, z + eps, 0.21) - rtm_pistol_arch_shape(y, z - eps, 0.21)) / (2.0 * eps);
					double g[3] = { -1.0, sy, sz };
					if (v3_unit(g) > 1e-12)
					{
						double b[3] = {
							old_n[0] + shade * (g[0] - old_n[0]),
							old_n[1] + shade * (g[1] - old_n[1]),
							old_n[2] + shade * (g[2] - old_n[2])
						};
						if (v3_unit(b) > 1e-8 && v3_dot(b, old_n) > 0.5)
						{
							memcpy(v->n, b, sizeof(b));
							rtm_vert_reorth_tbn(v, old_n);
							smoothed++;
						}
					}
				}
			}
		}
	}

	return smoothed;
}

/* ---------- 64-bit Double-Precision SPNKr Rocket Launcher R5 Contour & Normal Profile ---------- */

static int rtm_launcher_is_body_vis_tri(uint32_t ot, int is_node3)
{
	if (is_node3)
	{
		return (ot >= 6u && ot < 38u) || (ot >= 52u && ot < 68u) || (ot >= 74u && ot < 450u);
	}
	static const uint32_t ranges[9][2] = {
		{ 304u, 320u }, { 589u, 605u }, { 789u, 897u },
		{ 455u, 471u }, { 717u, 789u }, { 897u, 951u },
		{ 320u, 336u }, { 645u, 717u }, { 951u, 1005u }
	};
	for (size_t i = 0; i < 9u; i++)
		if (ot >= ranges[i][0] && ot < ranges[i][1])
			return 1;
	return 0;
}

static uint32_t rtm_fp_apply_launcher_r5(
	struct rt_refine_vert_d *verts,
	uint32_t vcount,
	const uint32_t *tris,
	uint32_t tcount,
	const uint32_t *tri_orig,
	uint32_t orig_tcount,
	int profile)
{
	if (!verts || vcount < 3u || !tris || tcount == 0u)
		return 0u;
	if (!rtm_env_default_on("HALO_FP_LAUNCHER_R5"))
		return 0u;

	/* Detect delivery space: whole-model bind space (1008 body / 824 tubes) OR
	 * world_rt.c rigid per-node space (node[3]: 450 body / 544 tubes, node[0]: 386 body). */
	int is_body = (profile == RTM_FP_PROF_LAUNCHER_BODY);
	int is_tubes = (profile == RTM_FP_PROF_LAUNCHER_TUBES);
	if (!is_body && !is_tubes)
		return 0u;

	int is_node3 = 0, is_node0 = 0;
	double R[3][3] = {
		{ 1.0, 0.0, 0.0 },
		{ 0.0, 1.0, 0.0 },
		{ 0.0, 0.0, 1.0 }
	};
	double T[3] = { 0.0, 0.0, 0.0 };

	if (is_body)
	{
		if (orig_tcount == 1008u) { /* whole-model bind space */ }
		else if (orig_tcount == 450u)
		{
			is_node3 = 1;
			R[1][1] =  0.642788112; R[1][2] =  0.766044021;
			R[2][1] = -0.766044021; R[2][2] =  0.642788112;
			T[0] = 0.0; T[1] = -0.047831789; T[2] = -0.040135689;
		}
		else if (orig_tcount == 386u)
		{
			is_node0 = 1;
			T[0] = 0.112499997; T[1] = 0.0; T[2] = -0.027500000;
		}
		else
		{
			return 0u;
		}
	}
	else
	{
		if (orig_tcount == 824u) { /* whole-model bind space */ }
		else if (orig_tcount == 544u)
		{
			is_node3 = 1;
			R[1][1] =  0.642788112; R[1][2] =  0.766044021;
			R[2][1] = -0.766044021; R[2][2] =  0.642788112;
			T[0] = 0.0; T[1] = -0.047831789; T[2] = -0.040135689;
		}
		else
		{
			return 0u;
		}
	}

	/* Recover bind-space positions & normals (mm) and verify stock bounds */
	double *orig_p = (double *)malloc((size_t)vcount * 3u * sizeof(double));
	double *orig_n = (double *)malloc((size_t)vcount * 3u * sizeof(double));
	double *offset = (double *)calloc((size_t)vcount * 3u, sizeof(double));
	double *new_n  = (double *)malloc((size_t)vcount * 3u * sizeof(double));
	uint8_t *vtag  = (uint8_t *)calloc((size_t)vcount, 1u);
	double *before_area = (double *)malloc((size_t)tcount * 3u * sizeof(double));
	double *cand_p = (double *)malloc((size_t)vcount * 3u * sizeof(double));
	if (!orig_p || !orig_n || !offset || !new_n || !vtag || !before_area || !cand_p)
	{
		free(orig_p); free(orig_n); free(offset); free(new_n);
		free(vtag); free(before_area); free(cand_p);
		return 0u;
	}

	double min_x = DBL_MAX, max_x = -DBL_MAX, min_y = DBL_MAX, max_y = -DBL_MAX, min_z = DBL_MAX, max_z = -DBL_MAX;
	for (uint32_t i = 0; i < vcount; i++)
	{
		double dx = verts[i].p[0] - T[0];
		double dy = verts[i].p[1] - T[1];
		double dz = verts[i].p[2] - T[2];
		double bx = (R[0][0]*dx + R[1][0]*dy + R[2][0]*dz) * 1000.0;
		double by = (R[0][1]*dx + R[1][1]*dy + R[2][1]*dz) * 1000.0;
		double bz = (R[0][2]*dx + R[1][2]*dy + R[2][2]*dz) * 1000.0;
		double nx = R[0][0]*verts[i].n[0] + R[1][0]*verts[i].n[1] + R[2][0]*verts[i].n[2];
		double ny = R[0][1]*verts[i].n[0] + R[1][1]*verts[i].n[1] + R[2][1]*verts[i].n[2];
		double nz = R[0][2]*verts[i].n[0] + R[1][2]*verts[i].n[1] + R[2][2]*verts[i].n[2];
		double bn[3] = { nx, ny, nz };
		if (v3_unit(bn) <= 1e-10) { bn[0] = 0.0; bn[1] = 0.0; bn[2] = 1.0; }
		orig_p[i*3u+0u] = bx; orig_p[i*3u+1u] = by; orig_p[i*3u+2u] = bz;
		orig_n[i*3u+0u] = bn[0]; orig_n[i*3u+1u] = bn[1]; orig_n[i*3u+2u] = bn[2];
		if (bx < min_x) min_x = bx;
		if (bx > max_x) max_x = bx;
		if (by < min_y) min_y = by;
		if (by > max_y) max_y = by;
		if (bz < min_z) min_z = bz;
		if (bz > max_z) max_z = bz;
	}

	/* Verify recovered bind-space stock bounds (prevents any accidental mismatch) */
	int bounds_ok = 1;
	if (is_body)
	{
		if (min_x < -310.0 || max_x > 65.0 || min_y < -60.0 || max_y > 60.0 || min_z < 5.0 || max_z > 130.0)
			bounds_ok = 0;
	}
	else
	{
		if (min_x < -285.0 || max_x > 195.0 || min_y < -50.0 || max_y > 50.0 || min_z < 5.0 || max_z > 130.0)
			bounds_ok = 0;
	}
	if (!bounds_ok)
	{
		free(orig_p); free(orig_n); free(offset); free(new_n);
		free(vtag); free(before_area); free(cand_p);
		return 0u;
	}

	for (uint32_t t = 0; t < tcount; t++)
	{
		uint32_t i0 = tris[t*3u+0u], i1 = tris[t*3u+1u], i2 = tris[t*3u+2u];
		uint32_t ot = tri_orig ? tri_orig[t] : t;
		if (is_body && !is_node0)
		{
			if (rtm_launcher_is_body_vis_tri(ot, is_node3))
				vtag[i0] = vtag[i1] = vtag[i2] = 1u;
		}
		else if (is_tubes)
		{
			uint32_t b1_lo = is_node3 ? 76u  : 336u;
			uint32_t b1_hi = is_node3 ? 100u : 360u;
			uint32_t b2_lo = is_node3 ? 100u : 360u;
			uint32_t b2_hi = is_node3 ? 124u : 384u;
			if (ot >= b1_lo && ot < b1_hi)      vtag[i0] = vtag[i1] = vtag[i2] = 1u;
			else if (ot >= b2_lo && ot < b2_hi) vtag[i0] = vtag[i1] = vtag[i2] = 2u;
		}
	}

	double cos_pi_18 = cos(RT_REFINE_PI / 18.0);
	for (uint32_t i = 0; i < vcount; i++)
	{
		double x = orig_p[i*3u+0u], y = orig_p[i*3u+1u], z = orig_p[i*3u+2u];
		double nx = orig_n[i*3u+0u], ny = orig_n[i*3u+1u], nz = orig_n[i*3u+2u];
		double ox = 0.0, oy = 0.0, oz = 0.0;
		double nn[3] = { nx, ny, nz };
		double dz = z - 62.43;
		double r = sqrt(y * y + dz * dz);
		double a = atan2(dz, y);
		double gy = cos(a), gz = sin(a);

		if (is_body)
		{
			double vis = (vtag[i] != 0u) ? 1.0 : 0.0;
			if (vis > 0.0)
			{
				double strength =
					rtm_smooth_range(26.7, 28.6, r) * rtm_smooth_range(31.0, 29.1, r)
					* rtm_smooth_range(-41.8, -45.14, x) * rtm_smooth_range(-104.0, -99.0, x);
				strength +=
					rtm_smooth_range(26.0, 28.5, r) * rtm_smooth_range(30.4, 29.1, r)
					* rtm_smooth_range(-238.0, -233.0, x) * rtm_smooth_range(-181.0, -187.0, x);
				double outer = rtm_smooth_range(23.5, 27.4, r) * rtm_smooth_range(30.4, 29.1, r)
					* rtm_smooth_range(9.0, 17.0, fabs(y))
					* (rtm_smooth_range(-41.8, -45.14, x) + rtm_smooth_range(-23.1, -20.0, x));
				if (outer > strength) strength = outer;

				double theta = rtm_pos_mod(a + RT_REFINE_PI, RT_REFINE_PI / 9.0) - RT_REFINE_PI / 18.0;
				double dr = r * (cos(theta) / cos_pi_18 - 1.0);
				oy += gy * (dr * strength);
				oz += gz * (dr * strength);

				double dot_gn = gy * ny + gz * nz;
				double weight = rtm_smooth_range(0.71, 0.95, dot_gn) * strength;
				double gv[3] = { nx * 0.60, gy, gz };
				v3_unit(gv);
				nn[0] = nx + weight * (gv[0] - nx);
				nn[1] = ny + weight * (gv[1] - ny);
				nn[2] = nz + weight * (gv[2] - nz);
				v3_unit(nn);

				double dist = (x < -32.0) ? (-45.13 - x) : (x + 19.77);
				double direction = (x < -32.0) ? 1.0 : -1.0;
				double support = rtm_smooth_range(25.5, 27.4, r) * rtm_smooth_range(30.0, 29.0, r)
					* rtm_smooth_range(-3.25, -2.1, dist) * rtm_smooth_range(1.2, 0.0, dist);
				double t_roll = (dist + 1.55) / 1.23;
				double roll = exp(-(t_roll * t_roll));
				oy -= gy * (0.31 * support * roll);
				oz -= gz * (0.31 * support * roll);
				nn[0] += direction * support * 0.38 * (dist + 1.55) * roll;
				v3_unit(nn);
			}
			if (x > -14.6 && x < -7.8 && z > 34.39 && z < 39.35 && y > 25.4)
			{
				double u512 = verts[i].uv[0] * 512.0;
				double v512 = verts[i].uv[1] * 512.0;
				double qx = fabs(u512 - 354.5) - 12.0;
				double qy = fabs(v512 - 488.5) - 8.8;
				double qmax = (qx > qy) ? qx : qy;
				double cx = (qx > 0.0) ? qx : 0.0;
				double cy = (qy > 0.0) ? qy : 0.0;
				double d = ((qmax < 0.0) ? qmax : 0.0) + sqrt(cx * cx + cy * cy) - 2.6;
				oy -= 0.083 * rtm_smooth_range(2.0, -2.0, d);
			}
		}
		else
		{
			if (vtag[i] == 1u || vtag[i] == 2u)
			{
				double cy = (vtag[i] == 1u) ? -13.40450 : 13.24836;
				double cz = (vtag[i] == 1u) ?  63.61134 : 60.81002;
				double fwd = (x + 256.04583) / 420.0;
				double ax_y = cy + 0.14576 * fwd;
				double ax_z = cz - 0.01505 * fwd;
				double rv[3] = { 0.0, y - ax_y, z - ax_z };
				v3_unit(rv);
				ox = 0.0;
				oy = ax_y + rv[1] * 13.23377 - y;
				oz = ax_z + rv[2] * 13.23377 - z;
				memcpy(nn, rv, sizeof(nn));
			}
			double rib = (x < -23.0 && x > -41.85 && r > 28.38 && z < 92.0) ? 1.0 : 0.0;
			double weight = rib * rtm_smooth_range(0.77, 0.94, ny * gy + nz * gz);
			if (weight > 0.0)
			{
				nn[0] += weight * (0.0 - nn[0]) * 0.78;
				nn[1] += weight * (gy  - nn[1]) * 0.78;
				nn[2] += weight * (gz  - nn[2]) * 0.78;
				v3_unit(nn);
			}
			double section = rtm_smooth_range(-41.78, -40.4, x) * rtm_smooth_range(-23.14, -24.55, x)
				* rtm_smooth_range(27.5, 28.55, r) * rtm_smooth_range(29.1, 28.7, r);
			double phase = rtm_pos_mod(a, RT_REFINE_PI / 18.0) - RT_REFINE_PI / 36.0;
			double bevel = rtm_smooth_range(0.016, 0.041, fabs(phase)) * section;
			if (bevel > 0.0)
			{
				oy -= gy * (0.105 * bevel);
				oz -= gz * (0.105 * bevel);
				double sgn_p = rtm_sign(phase);
				nn[1] += 0.23 * sgn_p * bevel * (-gz);
				nn[2] += 0.23 * sgn_p * bevel * ( gy);
				v3_unit(nn);
			}
		}

		offset[i*3u+0u] = ox; offset[i*3u+1u] = oy; offset[i*3u+2u] = oz;
		new_n[i*3u+0u] = nn[0]; new_n[i*3u+1u] = nn[1]; new_n[i*3u+2u] = nn[2];
	}

	/* 7-step orientation-preserving area backoff in bind space */
	for (uint32_t t = 0; t < tcount; t++)
	{
		uint32_t ia = tris[t*3u+0u], ib = tris[t*3u+1u], ic = tris[t*3u+2u];
		v3_tri_area(&orig_p[ia*3u], &orig_p[ib*3u], &orig_p[ic*3u], &before_area[t*3u]);
	}
	static const double backoff_muls[7] = { 1.0, 0.92, 0.82, 0.65, 0.5, 0.35, 0.2 };
	double chosen_mul = 0.0;
	for (int m = 0; m < 7; m++)
	{
		double mul = backoff_muls[m];
		int all_ok = 1;
		for (uint32_t i = 0; i < vcount; i++)
		{
			cand_p[i*3u+0u] = orig_p[i*3u+0u] + mul * offset[i*3u+0u];
			cand_p[i*3u+1u] = orig_p[i*3u+1u] + mul * offset[i*3u+1u];
			cand_p[i*3u+2u] = orig_p[i*3u+2u] + mul * offset[i*3u+2u];
		}
		for (uint32_t t = 0; t < tcount; t++)
		{
			uint32_t ia = tris[t*3u+0u], ib = tris[t*3u+1u], ic = tris[t*3u+2u];
			double c_area[3];
			v3_tri_area(&cand_p[ia*3u], &cand_p[ib*3u], &cand_p[ic*3u], c_area);
			const double *ba = &before_area[t*3u];
			double b2 = v3_dot(ba, ba);
			if (v3_dot(c_area, ba) < 0.15 * b2)
			{
				all_ok = 0;
				break;
			}
		}
		if (all_ok) { chosen_mul = mul; break; }
	}

	uint32_t modified = 0u;
	for (uint32_t i = 0; i < vcount; i++)
	{
		double off2 = offset[i*3u+0u]*offset[i*3u+0u] + offset[i*3u+1u]*offset[i*3u+1u] + offset[i*3u+2u]*offset[i*3u+2u];
		double dn2 = (new_n[i*3u+0u] - orig_n[i*3u+0u])*(new_n[i*3u+0u] - orig_n[i*3u+0u])
			+ (new_n[i*3u+1u] - orig_n[i*3u+1u])*(new_n[i*3u+1u] - orig_n[i*3u+1u])
			+ (new_n[i*3u+2u] - orig_n[i*3u+2u])*(new_n[i*3u+2u] - orig_n[i*3u+2u]);
		int pos_chg = (chosen_mul > 0.0 && off2 > 1e-12);
		int nrm_chg = (dn2 > 1e-10);
		if (pos_chg)
		{
			double bx = cand_p[i*3u+0u] * 0.001;
			double by = cand_p[i*3u+1u] * 0.001;
			double bz = cand_p[i*3u+2u] * 0.001;
			verts[i].p[0] = R[0][0]*bx + R[0][1]*by + R[0][2]*bz + T[0];
			verts[i].p[1] = R[1][0]*bx + R[1][1]*by + R[1][2]*bz + T[1];
			verts[i].p[2] = R[2][0]*bx + R[2][1]*by + R[2][2]*bz + T[2];
		}
		if (nrm_chg)
		{
			double old_local_n[3] = { verts[i].n[0], verts[i].n[1], verts[i].n[2] };
			double bnx = new_n[i*3u+0u], bny = new_n[i*3u+1u], bnz = new_n[i*3u+2u];
			verts[i].n[0] = R[0][0]*bnx + R[0][1]*bny + R[0][2]*bnz;
			verts[i].n[1] = R[1][0]*bnx + R[1][1]*bny + R[1][2]*bnz;
			verts[i].n[2] = R[2][0]*bnx + R[2][1]*bny + R[2][2]*bnz;
			rtm_vert_reorth_tbn(&verts[i], old_local_n);
		}
		if (pos_chg || nrm_chg) modified++;
	}

	free(orig_p); free(orig_n); free(offset); free(new_n);
	free(vtag); free(before_area); free(cand_p);
	return modified;
}

static void rtm_fp_apply_profile_dispatch(
	struct rt_refine_vert_d *verts,
	uint32_t vcount,
	const uint32_t *tris,
	uint32_t tcount,
	const uint32_t *tri_orig,
	uint32_t orig_tcount,
	int profile)
{
	if (profile == RTM_FP_PROF_LAUNCHER_BODY || profile == RTM_FP_PROF_LAUNCHER_TUBES)
	{
		(void)rtm_fp_apply_launcher_r5(verts, vcount, tris, tcount, tri_orig, orig_tcount, profile);
	}
	else if (profile == RTM_FP_PROF_SHOTGUN || profile == RTM_FP_PROF_PISTOL)
	{
		if (rtm_env_default_on("HALO_FP_NORMAL_PROFILES"))
			(void)rtm_fp_apply_normal_profile(verts, vcount, orig_tcount, profile);
	}
}

/* 64-bit double-precision hard-surface convex-edge beveling + rest-space profile refinement.
 * target_k == 0: 1x geometry + rest-space normal/curvature profile + orthonormal FP32 TBN.
 * target_k >= 2: selective circular-arc convex-edge beveling (K=2..4) with 16-pass watertight
 *                anti-fold group backoff + rest-space profile.
 * bevel_width_wu <= 0 uses FP weapon default (0.00135 wu); crease_cos <= -1 uses default (0.974). */
static int rtm_subpart_hard_surface_bevel_ex(
	struct rtm_subpart_d *sp,
	int target_k,
	uint32_t max_tris,
	int normal_profile,
	double bevel_width_wu,
	double crease_cos,
	int check_fp_env)
{
	uint32_t vc = sp->vcount, tc = sp->tcount;
	double rad_cap = (bevel_width_wu > 1e-6) ? bevel_width_wu : 0.00135;
	double shift_cap = (bevel_width_wu > 1e-6) ? (bevel_width_wu * 0.54) : 0.00072;
	double band_cap = (bevel_width_wu > 1e-6) ? (bevel_width_wu * 1.30) : 0.00175;
	double max_dot_fn = (crease_cos > -1.0) ? crease_cos : 0.974;
	if (vc < 3u || tc < 1u) return 1;

	if (target_k < 2 || (check_fp_env && !rtm_env_default_on("HALO_FP_BEVEL")))
	{
		rtm_fp_apply_profile_dispatch(sp->verts, vc, sp->tris, tc, NULL, tc, normal_profile);
		return 1;
	}

	/* Calibrate outward winding sign against authored vertex normals */
	double w_acc = 0.0;
	for (uint32_t t = 0; t < tc; t++)
	{
		uint32_t i0 = sp->tris[t*3u+0u], i1 = sp->tris[t*3u+1u], i2 = sp->tris[t*3u+2u];
		double g[3];
		double na[3] = {
			sp->verts[i0].n[0] + sp->verts[i1].n[0] + sp->verts[i2].n[0],
			sp->verts[i0].n[1] + sp->verts[i1].n[1] + sp->verts[i2].n[1],
			sp->verts[i0].n[2] + sp->verts[i1].n[2] + sp->verts[i2].n[2]
		};
		v3_tri_area(sp->verts[i0].p, sp->verts[i1].p, sp->verts[i2].p, g);
		w_acc += v3_dot(g, na);
	}
	double winding_sign = (w_acc < 0.0) ? -1.0 : 1.0;

	/* Weld strictly by (position, dominant_bone) across UV & hard-normal seams */
	uint32_t *vw = (uint32_t *)malloc((size_t)vc * sizeof(uint32_t));
	double *wpos = (double *)malloc((size_t)vc * 3u * sizeof(double));
	int16_t *wbone = (int16_t *)malloc((size_t)vc * sizeof(int16_t));
	if (!vw || !wpos || !wbone) { free(vw); free(wpos); free(wbone); return 0; }
	int64_t nw = rtm_weld_pos_bone(sp->verts, vc, 1.0e-4, 1, vw, wpos, wbone);
	if (nw <= 0) { free(vw); free(wpos); free(wbone); return 0; }

	uint64_t ecap = 64u;
	while (ecap < (uint64_t)tc * 8u) ecap <<= 1;
	uint64_t emask = ecap - 1u;

	double *fun = (double *)malloc((size_t)tc * 3u * sizeof(double));
	int16_t (*tbones)[3] = (int16_t (*)[3])malloc((size_t)tc * 3u * sizeof(int16_t));
	struct rtm_bev_edge *edges = (struct rtm_bev_edge *)calloc((size_t)ecap, sizeof(*edges));
	uint32_t *v_bev_count = (uint32_t *)calloc((size_t)nw, sizeof(uint32_t));
	double *v_corner_shift = (double *)calloc((size_t)nw * 3u, sizeof(double));
	double *v_corner_mid = (double *)calloc((size_t)nw * 3u, sizeof(double));
	double *v_band_min = (double *)malloc((size_t)nw * sizeof(double));
	if (!fun || !tbones || !edges || !v_bev_count || !v_corner_shift || !v_corner_mid || !v_band_min)
	{
		free(vw); free(wpos); free(wbone); free(fun); free(tbones); free(edges);
		free(v_bev_count); free(v_corner_shift); free(v_corner_mid); free(v_band_min);
		return 0;
	}
	for (int64_t w = 0; w < nw; w++) v_band_min[w] = 1.0;

	for (uint32_t t = 0; t < tc; t++)
	{
		uint32_t wa = vw[sp->tris[t*3u+0u]];
		uint32_t wb = vw[sp->tris[t*3u+1u]];
		uint32_t wc = vw[sp->tris[t*3u+2u]];
		tbones[t][0] = wbone[wa]; tbones[t][1] = wbone[wb]; tbones[t][2] = wbone[wc];
		rtm_sort3_i16(tbones[t]);
		if (wa == wb || wb == wc || wa == wc)
		{
			fun[t*3u+0u] = fun[t*3u+1u] = fun[t*3u+2u] = 0.0;
			continue;
		}
		double fn[3];
		v3_tri_area(&wpos[wa*3u], &wpos[wb*3u], &wpos[wc*3u], fn);
		fn[0] *= winding_sign; fn[1] *= winding_sign; fn[2] *= winding_sign;
		if (v3_unit(fn) <= 1e-10) { fn[0] = fn[1] = fn[2] = 0.0; }
		fun[t*3u+0u] = fn[0]; fun[t*3u+1u] = fn[1]; fun[t*3u+2u] = fn[2];
		rtm_bev_edge_insert(edges, emask, wa, wb, wc, t);
		rtm_bev_edge_insert(edges, emask, wb, wc, wa, t);
		rtm_bev_edge_insert(edges, emask, wc, wa, wb, t);
	}

	uint32_t beveled_edges = 0u;
	for (uint64_t s = 0; s < ecap; s++)
	{
		struct rtm_bev_edge *e = &edges[s];
		if (e->adj_count != 2u || e->tri[0] == UINT32_MAX || e->tri[1] == UINT32_MAX)
			continue;
		if (tbones[e->tri[0]][0] != tbones[e->tri[1]][0] ||
			tbones[e->tri[0]][1] != tbones[e->tri[1]][1] ||
			tbones[e->tri[0]][2] != tbones[e->tri[1]][2])
			continue;

		const double *fn0 = &fun[e->tri[0] * 3u];
		const double *fn1 = &fun[e->tri[1] * 3u];
		if (v3_dot(fn0, fn0) < 0.5 || v3_dot(fn1, fn1) < 0.5)
			continue;
		double dot_fn = v3_dot(fn0, fn1);
		if (dot_fn < -0.49 || dot_fn > max_dot_fn)
			continue;

		const double *pa = &wpos[e->w_lo * 3u];
		const double *pb = &wpos[e->w_hi * 3u];
		const double *pc0 = &wpos[e->opp_weld[0] * 3u];
		const double *pc1 = &wpos[e->opp_weld[1] * 3u];

		double dc0[3], dc1[3];
		v3_sub(pc0, pa, dc0);
		v3_sub(pc1, pa, dc1);
		if (v3_dot(fn1, dc0) >= -1e-6 || v3_dot(fn0, dc1) >= -1e-6)
			continue;

		double alt0 = rtm_point_to_line_alt(pc0, pa, pb);
		double alt1 = rtm_point_to_line_alt(pc1, pa, pb);
		double alt = (alt0 < alt1) ? alt0 : alt1;
		if (alt < 0.00018)
			continue;

		double dv[3];
		v3_sub(pb, pa, dv);
		double elen = v3_len(dv);
		if (elen < 1e-6)
			continue;

		double middle[3] = { fn0[0] + fn1[0], fn0[1] + fn1[1], fn0[2] + fn1[2] };
		if (v3_unit(middle) <= 1e-8)
			continue;

		double rad = rad_cap;
		if (0.18 * alt < rad) rad = 0.18 * alt;
		if (0.11 * elen < rad) rad = 0.11 * elen;
		double half_cos = sqrt(0.5 * (1.0 + dot_fn));
		if (half_cos < 0.15) half_cos = 0.15;
		double sagitta = rad * (1.0 / half_cos - 1.0);
		double shift_mag = (sagitta < shift_cap) ? sagitta : shift_cap;
		double band = band_cap;
		if (0.36 * alt < band) band = 0.36 * alt;
		if (band < 0.00014) band = 0.00014;

		e->is_beveled = 1;
		memcpy(e->middle, middle, sizeof(middle));
		e->shift[0] = -middle[0] * shift_mag;
		e->shift[1] = -middle[1] * shift_mag;
		e->shift[2] = -middle[2] * shift_mag;
		e->band = band;
		beveled_edges++;

		uint32_t ends[2] = { e->w_lo, e->w_hi };
		for (int ei = 0; ei < 2; ei++)
		{
			uint32_t we = ends[ei];
			v_bev_count[we]++;
			for (int d = 0; d < 3; d++)
			{
				v_corner_shift[we * 3u + d] += e->shift[d];
				v_corner_mid[we * 3u + d]   += middle[d];
			}
			if (band < v_band_min[we]) v_band_min[we] = band;
		}
	}

	if (beveled_edges == 0u)
	{
		free(vw); free(wpos); free(wbone); free(fun); free(tbones); free(edges);
		free(v_bev_count); free(v_corner_shift); free(v_corner_mid); free(v_band_min);
		rtm_fp_apply_profile_dispatch(sp->verts, vc, sp->tris, tc, NULL, tc, normal_profile);
		return 1;
	}

	for (int64_t w = 0; w < nw; w++)
	{
		if (v_bev_count[w] > 0u)
		{
			double inv_c = 1.0 / (double)v_bev_count[w];
			for (int d = 0; d < 3; d++) v_corner_shift[w * 3 + d] *= inv_c;
			if (v3_unit(&v_corner_mid[w * 3]) <= 1e-10)
			{
				v_corner_mid[w * 3 + 0] = 0.0;
				v_corner_mid[w * 3 + 1] = 0.0;
				v_corner_mid[w * 3 + 2] = 1.0;
			}
		}
	}

	/* Choose adaptive selective K within per-part triangle budget */
	int step_k = (tc <= 1300u) ? 4 : ((tc <= 2500u) ? 3 : 2);
	if (target_k < step_k) step_k = target_k;
	uint32_t sub_vcount = 0u, sub_tcount = 0u;
	while (step_k >= 2)
	{
		uint64_t est_v = 0u, est_t = 0u;
		for (uint32_t t = 0; t < tc; t++)
		{
			int bc = (v_bev_count[vw[sp->tris[t*3u+0u]]] > 0u ? 1 : 0)
				+ (v_bev_count[vw[sp->tris[t*3u+1u]]] > 0u ? 1 : 0)
				+ (v_bev_count[vw[sp->tris[t*3u+2u]]] > 0u ? 1 : 0);
			if (bc == 0)      { est_v += 3u; est_t += 1u; }
			else if (bc == 1) { est_v += (uint64_t)(2 * step_k + 1); est_t += (uint64_t)(2 * step_k - 1); }
			else              { est_v += (uint64_t)(((step_k + 1) * (step_k + 2)) / 2); est_t += (uint64_t)(step_k * step_k); }
		}
		if (max_tris == 0u || est_t <= (uint64_t)max_tris)
		{
			sub_vcount = (uint32_t)est_v;
			sub_tcount = (uint32_t)est_t;
			break;
		}
		step_k--;
	}

	if (step_k < 2 || !sub_vcount || !sub_tcount)
	{
		free(vw); free(wpos); free(wbone); free(fun); free(tbones); free(edges);
		free(v_bev_count); free(v_corner_shift); free(v_corner_mid); free(v_band_min);
		rtm_fp_apply_profile_dispatch(sp->verts, vc, sp->tris, tc, NULL, tc, normal_profile);
		return 1;
	}

	struct rtm_subpart_d dst;
	memset(&dst, 0, sizeof(dst));
	dst.mat_id = sp->mat_id;
	dst.is_opaque = sp->is_opaque;
	dst.max_nodes = sp->max_nodes;

	double *sub_base_pos = (double *)malloc((size_t)sub_vcount * 3u * sizeof(double));
	double *sub_delta = (double *)malloc((size_t)sub_vcount * 3u * sizeof(double));
	uint32_t *sub_tri_orig = (uint32_t *)malloc((size_t)sub_tcount * sizeof(uint32_t));
	if (!sub_base_pos || !sub_delta || !sub_tri_orig || !rtm_subpart_reserve(&dst, sub_vcount, sub_tcount))
	{
		rtm_subpart_free(&dst);
		free(sub_base_pos); free(sub_delta); free(sub_tri_orig);
		free(vw); free(wpos); free(wbone); free(fun); free(tbones); free(edges);
		free(v_bev_count); free(v_corner_shift); free(v_corner_mid); free(v_band_min);
		return 0;
	}

	uint32_t v_cur = 0u, t_cur = 0u;
	for (uint32_t t = 0; t < tc; t++)
	{
		uint32_t raw_idx[3] = { sp->tris[t*3u+0u], sp->tris[t*3u+1u], sp->tris[t*3u+2u] };
		int bc = (v_bev_count[vw[raw_idx[0]]] > 0u ? 1 : 0)
			+ (v_bev_count[vw[raw_idx[1]]] > 0u ? 1 : 0)
			+ (v_bev_count[vw[raw_idx[2]]] > 0u ? 1 : 0);
		int rot = 0;
		if (bc == 1)
		{
			if (v_bev_count[vw[raw_idx[1]]] > 0u) rot = 1;
			else if (v_bev_count[vw[raw_idx[2]]] > 0u) rot = 2;
		}
		uint32_t ia = raw_idx[rot];
		uint32_t ib = raw_idx[(rot + 1) % 3];
		uint32_t ic = raw_idx[(rot + 2) % 3];
		const struct rt_refine_vert_d *va = &sp->verts[ia];
		const struct rt_refine_vert_d *vb = &sp->verts[ib];
		const struct rt_refine_vert_d *vc_v = &sp->verts[ic];
		uint32_t tri_w[3] = { vw[ia], vw[ib], vw[ic] };
		int bev[3] = { v_bev_count[tri_w[0]] > 0u, v_bev_count[tri_w[1]] > 0u, v_bev_count[tri_w[2]] > 0u };

		if (bc == 0)
		{
			uint32_t bv = v_cur;
			dst.verts[v_cur] = *va;   memcpy(&sub_base_pos[v_cur * 3u], va->p, 24u);   v_cur++;
			dst.verts[v_cur] = *vb;   memcpy(&sub_base_pos[v_cur * 3u], vb->p, 24u);   v_cur++;
			dst.verts[v_cur] = *vc_v; memcpy(&sub_base_pos[v_cur * 3u], vc_v->p, 24u); v_cur++;
			dst.tris[t_cur*3u+0u] = bv;
			dst.tris[t_cur*3u+1u] = bv + 1u;
			dst.tris[t_cur*3u+2u] = bv + 2u;
			sub_tri_orig[t_cur++] = t;
			continue;
		}

		const struct rtm_bev_edge *tri_edges[3] = {
			rtm_bev_edge_find(edges, emask, tri_w[0], tri_w[1]),
			rtm_bev_edge_find(edges, emask, tri_w[1], tri_w[2]),
			rtm_bev_edge_find(edges, emask, tri_w[2], tri_w[0])
		};
		double tri_alts[3] = {
			rtm_point_to_line_alt(vc_v->p, va->p, vb->p),
			rtm_point_to_line_alt(va->p, vb->p, vc_v->p),
			rtm_point_to_line_alt(vb->p, vc_v->p, va->p)
		};

		if (bc == 1)
		{
			uint32_t v_apex = v_cur;
			uint32_t ab_v[8], ac_v[8];
			rtm_eval_bevel_subvert(va, vb, vc_v, tri_w, tri_edges, tri_alts,
				v_bev_count, v_corner_shift, v_corner_mid, v_band_min, sp->max_nodes,
				1.0, 0.0, 0.0, &dst.verts[v_cur], &sub_base_pos[v_cur * 3u]);
			v_cur++;
			for (int k = 1; k <= step_k; k++)
			{
				double s = rtm_bevel_edge_param(k, step_k, 1, 0);
				ab_v[k] = v_cur;
				rtm_eval_bevel_subvert(va, vb, vc_v, tri_w, tri_edges, tri_alts,
					v_bev_count, v_corner_shift, v_corner_mid, v_band_min, sp->max_nodes,
					1.0 - s, s, 0.0, &dst.verts[v_cur], &sub_base_pos[v_cur * 3u]);
				v_cur++;
				ac_v[k] = v_cur;
				rtm_eval_bevel_subvert(va, vb, vc_v, tri_w, tri_edges, tri_alts,
					v_bev_count, v_corner_shift, v_corner_mid, v_band_min, sp->max_nodes,
					1.0 - s, 0.0, s, &dst.verts[v_cur], &sub_base_pos[v_cur * 3u]);
				v_cur++;
			}
			dst.tris[t_cur*3u+0u] = v_apex; dst.tris[t_cur*3u+1u] = ab_v[1]; dst.tris[t_cur*3u+2u] = ac_v[1];
			sub_tri_orig[t_cur++] = t;
			for (int k = 1; k < step_k; k++)
			{
				dst.tris[t_cur*3u+0u] = ab_v[k]; dst.tris[t_cur*3u+1u] = ab_v[k+1]; dst.tris[t_cur*3u+2u] = ac_v[k+1];
				sub_tri_orig[t_cur++] = t;
				dst.tris[t_cur*3u+0u] = ab_v[k]; dst.tris[t_cur*3u+1u] = ac_v[k+1]; dst.tris[t_cur*3u+2u] = ac_v[k];
				sub_tri_orig[t_cur++] = t;
			}
		}
		else
		{
			uint32_t grid[6][6];
			for (int iy = 0; iy <= step_k; iy++)
			{
				for (int ix = 0; ix <= step_k - iy; ix++)
				{
					int iz = step_k - ix - iy;
					double w0, w1, w2;
					if (iz == 0)
					{
						double s = rtm_bevel_edge_param(iy, step_k, bev[0], bev[1]);
						w0 = 1.0 - s; w1 = s; w2 = 0.0;
					}
					else if (iy == 0)
					{
						double s = rtm_bevel_edge_param(iz, step_k, bev[0], bev[2]);
						w0 = 1.0 - s; w1 = 0.0; w2 = s;
					}
					else if (ix == 0)
					{
						double s = rtm_bevel_edge_param(iz, step_k, bev[1], bev[2]);
						w0 = 0.0; w1 = 1.0 - s; w2 = s;
					}
					else
					{
						double q0 = pow((double)ix / (double)step_k, 1.6);
						double q1 = pow((double)iy / (double)step_k, 1.6);
						double q2 = pow((double)iz / (double)step_k, 1.6);
						double qs = q0 + q1 + q2;
						w0 = q0 / qs; w1 = q1 / qs; w2 = q2 / qs;
					}
					grid[iy][ix] = v_cur;
					rtm_eval_bevel_subvert(va, vb, vc_v, tri_w, tri_edges, tri_alts,
						v_bev_count, v_corner_shift, v_corner_mid, v_band_min, sp->max_nodes,
						w0, w1, w2, &dst.verts[v_cur], &sub_base_pos[v_cur * 3u]);
					v_cur++;
				}
			}
			for (int iy = 0; iy < step_k; iy++)
			{
				for (int ix = 0; ix < step_k - iy; ix++)
				{
					dst.tris[t_cur*3u+0u] = grid[iy][ix + 1];
					dst.tris[t_cur*3u+1u] = grid[iy + 1][ix];
					dst.tris[t_cur*3u+2u] = grid[iy][ix];
					sub_tri_orig[t_cur++] = t;
					if (ix + iy + 1 < step_k)
					{
						dst.tris[t_cur*3u+0u] = grid[iy][ix + 1];
						dst.tris[t_cur*3u+1u] = grid[iy + 1][ix + 1];
						dst.tris[t_cur*3u+2u] = grid[iy + 1][ix];
						sub_tri_orig[t_cur++] = t;
					}
				}
			}
		}
	}
	dst.vcount = v_cur;
	dst.tcount = t_cur;

	/* Watertight group anti-fold backoff (16 passes, zero inverted/folded triangles) */
	for (uint32_t i = 0; i < dst.vcount; i++)
	{
		for (int d = 0; d < 3; d++)
		{
			sub_delta[i*3u+d] = dst.verts[i].p[d] - sub_base_pos[i*3u+d];
			dst.verts[i].p[d] = sub_base_pos[i*3u+d];
		}
	}
	uint32_t *sub_group = (uint32_t *)malloc((size_t)dst.vcount * sizeof(uint32_t));
	double *sub_gpos = (double *)malloc((size_t)dst.vcount * 3u * sizeof(double));
	int16_t *sub_gbone = (int16_t *)malloc((size_t)dst.vcount * sizeof(int16_t));
	if (sub_group && sub_gpos && sub_gbone)
	{
		int64_t ng = rtm_weld_pos_bone(dst.verts, dst.vcount, 1.0e-4, 1, sub_group, sub_gpos, sub_gbone);
		double *gscale = (ng > 0) ? (double *)malloc((size_t)ng * sizeof(double)) : NULL;
		for (uint32_t i = 0; i < dst.vcount; i++)
			for (int d = 0; d < 3; d++)
				dst.verts[i].p[d] = sub_base_pos[i*3u+d] + sub_delta[i*3u+d];
		if (gscale)
		{
			for (int64_t g = 0; g < ng; g++) gscale[g] = 1.0;
			for (int step = 0; step < 16; step++)
			{
				int any_bad = 0;
				for (uint32_t t = 0; t < dst.tcount; t++)
				{
					uint32_t i0 = dst.tris[t*3u+0u], i1 = dst.tris[t*3u+1u], i2 = dst.tris[t*3u+2u];
					const double *fn = &fun[sub_tri_orig[t] * 3u];
					double bcr[3], cr[3];
					v3_tri_area(&sub_base_pos[i0*3u], &sub_base_pos[i1*3u], &sub_base_pos[i2*3u], bcr);
					v3_tri_area(dst.verts[i0].p, dst.verts[i1].p, dst.verts[i2].p, cr);
					double base_area = v3_dot(bcr, fn) * winding_sign;
					double cur_area  = v3_dot(cr, fn) * winding_sign;
					if (base_area > 1e-12 && cur_area < base_area * 0.24)
					{
						gscale[sub_group[i0]] *= 0.45;
						gscale[sub_group[i1]] *= 0.45;
						gscale[sub_group[i2]] *= 0.45;
						any_bad = 1;
					}
				}
				if (!any_bad) break;
				for (uint32_t i = 0; i < dst.vcount; i++)
				{
					double sc = gscale[sub_group[i]];
					for (int d = 0; d < 3; d++)
						dst.verts[i].p[d] = sub_base_pos[i*3u+d] + sub_delta[i*3u+d] * sc;
				}
			}
			free(gscale);
		}
	}
	else
	{
		for (uint32_t i = 0; i < dst.vcount; i++)
			for (int d = 0; d < 3; d++)
				dst.verts[i].p[d] = sub_base_pos[i*3u+d] + sub_delta[i*3u+d];
	}
	free(sub_group); free(sub_gpos); free(sub_gbone);

	/* Apply rest-space smooth normal/curvature profile on the refined FP32 mesh */
	rtm_fp_apply_profile_dispatch(dst.verts, dst.vcount, dst.tris, dst.tcount, sub_tri_orig, tc, normal_profile);

	free(sub_base_pos); free(sub_delta); free(sub_tri_orig);
	free(vw); free(wpos); free(wbone); free(fun); free(tbones); free(edges);
	free(v_bev_count); free(v_corner_shift); free(v_corner_mid); free(v_band_min);

	rtm_subpart_free(sp);
	*sp = dst;
	return 1;
}

static int rtm_subpart_hard_surface_bevel(
	struct rtm_subpart_d *sp,
	int target_k,
	uint32_t max_tris,
	int normal_profile)
{
	return rtm_subpart_hard_surface_bevel_ex(sp, target_k, max_tris, normal_profile, 0.0, -2.0, 1);
}

/* ---------- Dedicated Ghost R7 host adapter (scenery_ghost.c) ---------- */

#define SCENERY_GHOST_STANDALONE
#define SCENERY_GHOST_HOST_MATH
#define halo_exp exp
#define halo_cos cos
#define halo_sin sin
#define scenery_ghost_r7_enabled      rtm_ghost_r7_enabled
#define scenery_ghost_is_model        rtm_ghost_is_model
#define scenery_ghost_classify_shader rtm_ghost_classify_shader
#define scenery_ghost_refine_part     rtm_ghost_refine_part
#include "../game/scenery_ghost.c"
#undef scenery_ghost_refine_part
#undef scenery_ghost_classify_shader
#undef scenery_ghost_is_model
#undef scenery_ghost_r7_enabled
#undef halo_sin
#undef halo_cos
#undef halo_exp
#undef SCENERY_GHOST_HOST_MATH
#undef SCENERY_GHOST_STANDALONE

/* ---------- Proposal A: Validated 3x4 Rigid node_from_bind Inversion & Ghost R7 ---------- */

static int rtm_invert_rigid_3x4(
	const float m[12],
	double out_inv[3][4],
	const char **out_reason)
{
	double a[3][3], t[3];
	double c0[3], c1[3], c2[3];
	double l0, l1, l2, lmin, lmax;
	double u0[3], u1[3], u2[3];
	double d01, d12, d20, det, inv_det;
	double inv_a[3][3], inv_t[3];

	if (out_reason) *out_reason = NULL;
	if (!m)
	{
		if (out_reason) *out_reason = "missing_node_from_bind";
		return 0;
	}
	for (int i = 0; i < 12; i++)
	{
		if (!isfinite(m[i]) || fabsf(m[i]) > 1.0e6f)
		{
			if (out_reason) *out_reason = "node_from_bind_non_finite";
			return 0;
		}
	}
	for (int r = 0; r < 3; r++)
	{
		a[r][0] = (double)m[r * 4 + 0];
		a[r][1] = (double)m[r * 4 + 1];
		a[r][2] = (double)m[r * 4 + 2];
		t[r]    = (double)m[r * 4 + 3];
	}
	det = a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1])
	    - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0])
	    + a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
	if (!isfinite(det) || fabs(det) < 1.0e-6)
	{
		if (out_reason) *out_reason = "node_from_bind_singular";
		return 0;
	}
	for (int r = 0; r < 3; r++)
	{
		c0[r] = a[r][0];
		c1[r] = a[r][1];
		c2[r] = a[r][2];
	}
	l0 = sqrt(c0[0] * c0[0] + c0[1] * c0[1] + c0[2] * c0[2]);
	l1 = sqrt(c1[0] * c1[0] + c1[1] * c1[1] + c1[2] * c1[2]);
	l2 = sqrt(c2[0] * c2[0] + c2[1] * c2[1] + c2[2] * c2[2]);
	if (!isfinite(l0) || !isfinite(l1) || !isfinite(l2) ||
	    l0 < 1.0e-4 || l1 < 1.0e-4 || l2 < 1.0e-4)
	{
		if (out_reason) *out_reason = "node_from_bind_singular";
		return 0;
	}
	lmin = l0 < l1 ? (l0 < l2 ? l0 : l2) : (l1 < l2 ? l1 : l2);
	lmax = l0 > l1 ? (l0 > l2 ? l0 : l2) : (l1 > l2 ? l1 : l2);
	if (lmax / lmin > 1.02)
	{
		if (out_reason) *out_reason = "node_from_bind_non_rigid";
		return 0;
	}
	for (int r = 0; r < 3; r++)
	{
		u0[r] = c0[r] / l0;
		u1[r] = c1[r] / l1;
		u2[r] = c2[r] / l2;
	}
	d01 = fabs(u0[0] * u1[0] + u0[1] * u1[1] + u0[2] * u1[2]);
	d12 = fabs(u1[0] * u2[0] + u1[1] * u2[1] + u1[2] * u2[2]);
	d20 = fabs(u2[0] * u0[0] + u2[1] * u0[1] + u2[2] * u0[2]);
	if (d01 > 1.0e-2 || d12 > 1.0e-2 || d20 > 1.0e-2)
	{
		if (out_reason) *out_reason = "node_from_bind_non_rigid";
		return 0;
	}
	inv_det = 1.0 / det;
	inv_a[0][0] =  (a[1][1] * a[2][2] - a[1][2] * a[2][1]) * inv_det;
	inv_a[0][1] = -(a[0][1] * a[2][2] - a[0][2] * a[2][1]) * inv_det;
	inv_a[0][2] =  (a[0][1] * a[1][2] - a[0][2] * a[1][1]) * inv_det;
	inv_a[1][0] = -(a[1][0] * a[2][2] - a[1][2] * a[2][0]) * inv_det;
	inv_a[1][1] =  (a[0][0] * a[2][2] - a[0][2] * a[2][0]) * inv_det;
	inv_a[1][2] = -(a[0][0] * a[1][2] - a[0][2] * a[1][0]) * inv_det;
	inv_a[2][0] =  (a[1][0] * a[2][1] - a[1][1] * a[2][0]) * inv_det;
	inv_a[2][1] = -(a[0][0] * a[2][1] - a[0][1] * a[2][0]) * inv_det;
	inv_a[2][2] =  (a[0][0] * a[1][1] - a[0][1] * a[1][0]) * inv_det;
	for (int r = 0; r < 3; r++)
	{
		inv_t[r] = -(inv_a[r][0] * t[0] + inv_a[r][1] * t[1] + inv_a[r][2] * t[2]);
		if (!isfinite(inv_a[r][0]) || !isfinite(inv_a[r][1]) || !isfinite(inv_a[r][2]) || !isfinite(inv_t[r]))
		{
			if (out_reason) *out_reason = "node_from_bind_singular";
			return 0;
		}
	}
	if (out_inv)
	{
		for (int r = 0; r < 3; r++)
		{
			out_inv[r][0] = inv_a[r][0];
			out_inv[r][1] = inv_a[r][1];
			out_inv[r][2] = inv_a[r][2];
			out_inv[r][3] = inv_t[r];
		}
	}
	return 1;
}

int rt_mesh_refine_validate_node_from_bind(
	const float node_from_bind[12],
	const char **out_reason)
{
	return rtm_invert_rigid_3x4(node_from_bind, NULL, out_reason);
}

static void rtm_xform_mat3x4_d(const double m[3][4], const double in[3], int is_point, double out[3])
{
	double x = m[0][0] * in[0] + m[0][1] * in[1] + m[0][2] * in[2] + (is_point ? m[0][3] : 0.0);
	double y = m[1][0] * in[0] + m[1][1] * in[1] + m[1][2] * in[2] + (is_point ? m[1][3] : 0.0);
	double z = m[2][0] * in[0] + m[2][1] * in[1] + m[2][2] * in[2] + (is_point ? m[2][3] : 0.0);
	if (!is_point)
	{
		double len = sqrt(x * x + y * y + z * z);
		if (len > 1e-12) { x /= len; y /= len; z /= len; }
	}
	out[0] = x; out[1] = y; out[2] = z;
}

/* Transform a surface normal by the transpose of the inverse linear 3x3:
 * i.e. given inv_m (linear part of the inverse transform), computes unit(inv_m^T * n). */
static void rtm_xform_normal_invT_d(const double inv_m[3][4], const double in[3], double out[3])
{
	double x = inv_m[0][0] * in[0] + inv_m[1][0] * in[1] + inv_m[2][0] * in[2];
	double y = inv_m[0][1] * in[0] + inv_m[1][1] * in[1] + inv_m[2][1] * in[2];
	double z = inv_m[0][2] * in[0] + inv_m[1][2] * in[1] + inv_m[2][2] * in[2];
	double len = sqrt(x * x + y * y + z * z);
	if (len > 1e-12) { x /= len; y /= len; z /= len; }
	out[0] = x; out[1] = y; out[2] = z;
}

/* Dedicated host Ghost R7 refinement routing into scenery_ghost.c (R3 folded-contour
 * hull grooves + R6 sculpted cockpit saddle + R7 machined circular drive hub).
 * Uses forwarded retail node_from_bind[12] (inverted once to recover bind space,
 * then re-applied to return to node-local space with preserved handedness and
 * re-orthogonalized FP32 TBN). Missing or invalid node_from_bind declines cleanly
 * with an explicit reason so the caller retains a usable mesh and reports degraded=1. */
static int rtm_ghost_r7_refine_subpart(
	struct rtm_subpart_d *sp,
	const char *sname,
	const struct rt_refine_skinned_input *in,
	int tier,
	const char **out_fail_reason)
{
	int role;
	int lod_slot;
	double node_from_bind_d[3][4];
	double bind_from_node_d[3][4];
	struct model_vertex_uncompressed *in_v = NULL;
	unsigned short *in_t = NULL;
	struct model_vertex_uncompressed *out_v = NULL;
	unsigned short *out_t = NULL;
	long out_vc = 0, out_tc = 0;
	struct rtm_subpart_d dst = { 0 };
	int ok = 0;

	if (out_fail_reason) *out_fail_reason = NULL;
	if (!sp || !sname || !in || tier < 0 || tier > 1)
		return 0;
	if (!rtm_ghost_r7_enabled())
		return 0;
	role = rtm_ghost_classify_shader(sname);
	if (role == SCENERY_GHOST_PART_NONE)
		return 0;
	if (sp->vcount < 3u || sp->tcount < 1u || (long)sp->vcount >= GHOST_MAX_VERTS)
	{
		if (out_fail_reason) *out_fail_reason = "ghost_subpart_bounds";
		return 0;
	}
	if (!in->has_node_from_bind)
	{
		if (out_fail_reason)
			*out_fail_reason = in->node_from_bind_invalid_reason
				? in->node_from_bind_invalid_reason : "missing_node_from_bind";
		return 0;
	}
	if (!rtm_invert_rigid_3x4(in->node_from_bind, bind_from_node_d, out_fail_reason))
		return 0;
	for (int r = 0; r < 3; r++)
		for (int c = 0; c < 4; c++)
			node_from_bind_d[r][c] = (double)in->node_from_bind[r * 4 + c];

	lod_slot = (tier == 0) ? 4 : 3;

	in_v = (struct model_vertex_uncompressed *)calloc((size_t)sp->vcount, sizeof(*in_v));
	in_t = (unsigned short *)malloc((size_t)sp->tcount * 3u * sizeof(*in_t));
	if (!in_v || !in_t)
	{
		if (out_fail_reason) *out_fail_reason = "ghost_oom";
		goto done;
	}

	for (uint32_t i = 0u; i < sp->vcount; i++)
	{
		const struct rt_refine_vert_d *sv = &sp->verts[i];
		struct rt_refine_vert_d bv = *sv;
		rtm_xform_mat3x4_d(bind_from_node_d, sv->p, 1, bv.p);
		rtm_xform_normal_invT_d(node_from_bind_d, sv->n, bv.n);
		rtm_xform_mat3x4_d(bind_from_node_d, sv->t, 0, bv.t);
		rtm_xform_mat3x4_d(bind_from_node_d, sv->b, 0, bv.b);
		rtm_vert_reorth_tbn(&bv, bv.n);
		in_v[i].position.x = (real)bv.p[0]; in_v[i].position.y = (real)bv.p[1]; in_v[i].position.z = (real)bv.p[2];
		in_v[i].normal.i   = (real)bv.n[0]; in_v[i].normal.j   = (real)bv.n[1]; in_v[i].normal.k   = (real)bv.n[2];
		in_v[i].tangent.i  = (real)bv.t[0]; in_v[i].tangent.j  = (real)bv.t[1]; in_v[i].tangent.k  = (real)bv.t[2];
		in_v[i].binormal.i = (real)bv.b[0]; in_v[i].binormal.j = (real)bv.b[1]; in_v[i].binormal.k = (real)bv.b[2];
		in_v[i].texcoord.x = (real)sv->uv[0];
		in_v[i].texcoord.y = (real)sv->uv[1];
		in_v[i].nodes[0] = sv->n0;
		in_v[i].nodes[1] = (sv->n1 >= 0) ? sv->n1 : sv->n0;
		in_v[i].node_weights[0] = (real)sv->w0;
		in_v[i].node_weights[1] = (sv->n1 >= 0) ? (real)sv->w1 : 0.0f;
	}
	for (uint32_t i = 0u; i < sp->tcount * 3u; i++)
	{
		if (sp->tris[i] >= sp->vcount)
		{
			if (out_fail_reason) *out_fail_reason = "ghost_bad_index";
			goto done;
		}
		in_t[i] = (unsigned short)sp->tris[i];
	}

	if (!rtm_ghost_refine_part(in_v, (long)sp->vcount, in_t, (long)sp->tcount,
	                           1.0f, 1.0f, role, lod_slot,
	                           &out_v, &out_vc, &out_t, &out_tc))
	{
		if (out_fail_reason) *out_fail_reason = "ghost_refine_failed";
		goto done;
	}
	if (out_vc < 3 || out_tc < 1 || !rtm_subpart_reserve(&dst, (uint32_t)out_vc, (uint32_t)out_tc))
	{
		if (out_fail_reason) *out_fail_reason = "ghost_output_oom";
		goto done;
	}

	dst.vcount = (uint32_t)out_vc;
	dst.tcount = (uint32_t)out_tc;
	dst.mat_id = sp->mat_id;
	dst.is_opaque = sp->is_opaque;
	dst.max_nodes = sp->max_nodes;
	memset(dst.verts, 0, (size_t)out_vc * sizeof(*dst.verts));

	for (long i = 0; i < out_vc; i++)
	{
		struct rt_refine_vert_d *dv = &dst.verts[i];
		double bp[3] = { out_v[i].position.x, out_v[i].position.y, out_v[i].position.z };
		double bn[3] = { out_v[i].normal.i,   out_v[i].normal.j,   out_v[i].normal.k };
		double bt[3] = { out_v[i].tangent.i,  out_v[i].tangent.j,  out_v[i].tangent.k };
		double bb[3] = { out_v[i].binormal.i, out_v[i].binormal.j, out_v[i].binormal.k };
		rtm_xform_mat3x4_d(node_from_bind_d, bp, 1, dv->p);
		rtm_xform_normal_invT_d(bind_from_node_d, bn, dv->n);
		rtm_xform_mat3x4_d(node_from_bind_d, bt, 0, dv->t);
		rtm_xform_mat3x4_d(node_from_bind_d, bb, 0, dv->b);
		dv->uv[0] = (double)out_v[i].texcoord.x;
		dv->uv[1] = (double)out_v[i].texcoord.y;
		dv->n0 = out_v[i].nodes[0];
		if (out_v[i].node_weights[1] > 1.0e-6f && out_v[i].nodes[1] != out_v[i].nodes[0])
		{
			dv->n1 = out_v[i].nodes[1];
			dv->w0 = (double)out_v[i].node_weights[0];
			dv->w1 = (double)out_v[i].node_weights[1];
		}
		else
		{
			dv->n1 = -1;
			dv->w0 = 1.0;
			dv->w1 = 0.0;
		}
		rtm_vert_reorth_tbn(dv, dv->n);
	}
	for (long i = 0; i < out_tc * 3; i++)
		dst.tris[i] = (uint32_t)out_t[i];

	rtm_subpart_free(sp);
	*sp = dst;
	ok = 1;

done:
	if (!ok) rtm_subpart_free(&dst);
	free(in_v);
	free(in_t);
	free(out_v);
	free(out_t);
	return ok;
}

/* ---------- B30 sculpted rock study A/B path (HALO_RT_ROCK_STUDY=1, default 0) ---------- */

/* Model-side B30 comparison. Reuse the standalone study implementation.
 * The adapter is limited to these small, rigid, single-material campaign boulders.
 * All published host buffers retain FP32 attributes and uint32 indices. */
#define SCENERY_ROCK_STANDALONE
#define scenery_rock_refine_mesh  rtm_study_rock_refine_mesh
#define scenery_rock_profile_name rtm_study_rock_profile_name
#include "../game/scenery_rock.c"
#undef scenery_rock_profile_name
#undef scenery_rock_refine_mesh
#undef SCENERY_ROCK_STANDALONE

/* ---------- Opt-in/Auto-discovered TRELLIS.2 multi-biome rock sidecar loader ---------- */

static int rtm_trellis_probe_dir(const char *cand)
{
	char mpath[1024];
	FILE *fp;
	if (!cand || !cand[0])
		return 0;
	if (snprintf(mpath, sizeof(mpath), "%s/rocks.manifest", cand) >= (int)sizeof(mpath))
		return 0;
	fp = fopen(mpath, "r");
	if (!fp)
		return 0;
	fclose(fp);
	return 1;
}

static const char *rtm_trellis_rocks_dir(void)
{
	static char resolved[1200];
	static int state = 0; /* 0=uninit, 1=probing, 2=ready */
	const char *env = getenv("HALO_RT_TRELLIS_ROCKS");
	if (env && env[0])
	{
		if (strcmp(env, "0") == 0 || strcmp(env, "off") == 0 || strcmp(env, "false") == 0)
			return NULL;
		if (strcmp(env, "1") != 0 && strcmp(env, "on") != 0 && strcmp(env, "true") != 0)
			return env;
	}
	if (__atomic_load_n(&state, __ATOMIC_ACQUIRE) != 2)
	{
		int expected = 0;
		if (__atomic_compare_exchange_n(&state, &expected, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
		{
			const char *data_root = getenv("HALO_DATA_ROOT");
			resolved[0] = '\0';
			if (data_root && data_root[0])
			{
				char cand[1024];
				if (snprintf(cand, sizeof(cand), "%s/trellis_rocks", data_root) < (int)sizeof(cand) &&
				    rtm_trellis_probe_dir(cand))
					snprintf(resolved, sizeof(resolved), "%s", cand);
			}
			if (!resolved[0] && rtm_trellis_probe_dir("assets/trellis_rocks"))
				snprintf(resolved, sizeof(resolved), "%s", "assets/trellis_rocks");
			if (!resolved[0] && rtm_trellis_probe_dir("share/openh1/trellis_rocks"))
				snprintf(resolved, sizeof(resolved), "%s", "share/openh1/trellis_rocks");
#if defined(__linux__)
			if (!resolved[0])
			{
				char exe[1024];
				ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1u);
				if (n > 0)
				{
					exe[n] = '\0';
					char *slash = strrchr(exe, '/');
					if (slash)
					{
						char cand[1200];
						*slash = '\0';
						if (snprintf(cand, sizeof(cand), "%s/../share/openh1/trellis_rocks", exe) < (int)sizeof(cand) &&
						    rtm_trellis_probe_dir(cand))
							snprintf(resolved, sizeof(resolved), "%s", cand);
						else if (snprintf(cand, sizeof(cand), "%s/assets/trellis_rocks", exe) < (int)sizeof(cand) &&
						         rtm_trellis_probe_dir(cand))
							snprintf(resolved, sizeof(resolved), "%s", cand);
					}
				}
			}
#endif
			__atomic_store_n(&state, 2, __ATOMIC_RELEASE);
		}
		else
		{
			while (__atomic_load_n(&state, __ATOMIC_ACQUIRE) != 2)
			{
			}
		}
	}
	return resolved[0] ? resolved : NULL;
}

static int rtm_zstd_decompress(void *dst, size_t dst_cap, const void *src, size_t src_size)
{
#if defined(__linux__)
	typedef size_t (*zstd_dec_fn)(void *, size_t, const void *, size_t);
	typedef unsigned (*zstd_iserr_fn)(size_t);
	static zstd_dec_fn fn_dec = NULL;
	static zstd_iserr_fn fn_iserr = NULL;
	static int zstate = 0; /* 0=uninit, 1=loading, 2=ready */
	if (__atomic_load_n(&zstate, __ATOMIC_ACQUIRE) != 2)
	{
		int expected = 0;
		if (__atomic_compare_exchange_n(&zstate, &expected, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
		{
			void *lib = dlopen("libzstd.so.1", RTLD_NOW | RTLD_LOCAL);
			if (!lib) lib = dlopen("libzstd.so", RTLD_NOW | RTLD_LOCAL);
			if (lib)
			{
				fn_dec = (zstd_dec_fn)dlsym(lib, "ZSTD_decompress");
				fn_iserr = (zstd_iserr_fn)dlsym(lib, "ZSTD_isError");
			}
			__atomic_store_n(&zstate, 2, __ATOMIC_RELEASE);
		}
		else
		{
			while (__atomic_load_n(&zstate, __ATOMIC_ACQUIRE) != 2)
			{
			}
		}
	}
	if (!fn_dec || !fn_iserr)
		return 0;
	size_t r = fn_dec(dst, dst_cap, src, src_size);
	return (!fn_iserr(r) && r == dst_cap) ? 1 : 0;
#else
	(void)dst; (void)dst_cap; (void)src; (void)src_size;
	return 0;
#endif
}

static int rtm_trellis_log_once(uint64_t key)
{
	static uint64_t seen[128];
	static uint32_t seen_count = 0u;
	for (uint32_t i = 0u; i < seen_count; ++i)
	{
		if (seen[i] == key)
			return 0;
	}
	if (seen_count < 128u)
		seen[seen_count++] = key;
	return 1;
}

struct rtm_rock_manifest_entry
{
	uint32_t tag_hash;
	uint32_t tcount;
	double   ref_size[3];
	double   ref_ctr[3];
	double   slug_size[3];
	double   slug_ctr[3];
	char     model_tag[128];
	char     slug[64];
};

static struct rtm_rock_manifest_entry g_rock_manifest[256];
static uint32_t g_rock_manifest_count = 0u;
static int g_rock_manifest_state = 0; /* 0=unloaded, 1=loading, 2=ready */

static void rtm_ensure_rock_manifest_loaded(const char *dir)
{
	int st = __atomic_load_n(&g_rock_manifest_state, __ATOMIC_ACQUIRE);
	if (st == 2)
		return;
	int expected = 0;
	if (__atomic_compare_exchange_n(&g_rock_manifest_state, &expected, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
	{
		char mpath[1024];
		g_rock_manifest_count = 0u;
		if (dir && snprintf(mpath, sizeof(mpath), "%s/rocks.manifest", dir) < (int)sizeof(mpath))
		{
			FILE *fp = fopen(mpath, "r");
			if (fp)
			{
				char line[512];
				while (fgets(line, sizeof(line), fp) && g_rock_manifest_count < 256u)
				{
					struct rtm_rock_manifest_entry e;
					if (line[0] == '#' || line[0] == '\n' || line[0] == '\r')
						continue;
					memset(&e, 0, sizeof(e));
					if (sscanf(line, "%127s %u %lf %lf %lf %lf %lf %lf %63s %lf %lf %lf %lf %lf %lf",
						e.model_tag, &e.tcount,
						&e.ref_size[0], &e.ref_size[1], &e.ref_size[2],
						&e.ref_ctr[0], &e.ref_ctr[1], &e.ref_ctr[2],
						e.slug,
						&e.slug_size[0], &e.slug_size[1], &e.slug_size[2],
						&e.slug_ctr[0], &e.slug_ctr[1], &e.slug_ctr[2]) == 15)
					{
						e.tag_hash = rt_mesh_refine_tag_hash(e.model_tag);
						g_rock_manifest[g_rock_manifest_count++] = e;
					}
				}
				fclose(fp);
				fprintf(stderr, "[trellis-rock] loaded %u entries from %s\n", g_rock_manifest_count, mpath);
			}
		}
		__atomic_store_n(&g_rock_manifest_state, 2, __ATOMIC_RELEASE);
	}
	else
	{
		while (__atomic_load_n(&g_rock_manifest_state, __ATOMIC_ACQUIRE) != 2)
		{
		}
	}
}

static int rtm_load_trellis_rock(struct rtm_subpart_d *sp, const char *shader, uint32_t tag,
	int campaign, int tier)
{
	const char *dir = rtm_trellis_rocks_dir();
	const struct rtm_rock_manifest_entry *best = NULL;
	double best_d2 = 1e30;
	int perm_idx = 0;
	double sp_min[3], sp_max[3], sp_size[3], sp_ctr[3];
	double fit_scale[3] = { 1.0, 1.0, 1.0 };
	double fit_shift[3] = { 0.0, 0.0, 0.0 };
	int do_fit = 0;
	int use_lod1 = (tier >= 1) ? 1 : 0;
	char fpath[1024];
	FILE *fp = NULL;
	uint32_t hdr[4];
	uint32_t vert_count = 0u, tri_count = 0u;
	float *vdata = NULL;
	uint32_t *idata = NULL;
	struct rtm_subpart_d dst = { 0 };
	int ok = 0;

	(void)campaign;
	(void)shader;
	if (!dir || tier < 0 || tier > 2 || !sp || !sp->is_opaque || sp->vcount == 0u)
		return 0;

	rtm_ensure_rock_manifest_loaded(dir);
	if (g_rock_manifest_count == 0u)
		return 0;

	sp_min[0] = sp_max[0] = sp->verts[0].p[0];
	sp_min[1] = sp_max[1] = sp->verts[0].p[1];
	sp_min[2] = sp_max[2] = sp->verts[0].p[2];
	for (uint32_t i = 1u; i < sp->vcount; ++i)
	{
		for (int d = 0; d < 3; ++d)
		{
			double c = sp->verts[i].p[d];
			if (c < sp_min[d]) sp_min[d] = c;
			if (c > sp_max[d]) sp_max[d] = c;
		}
	}
	for (int d = 0; d < 3; ++d)
	{
		sp_size[d] = sp_max[d] - sp_min[d];
		sp_ctr[d] = 0.5 * (sp_min[d] + sp_max[d]);
	}

	/* Data-driven match: exact (model_tag hash, triangle count), disambiguating multi-perm
	 * models by nearest node-0 AABB size + center. */
	for (uint32_t i = 0u; i < g_rock_manifest_count; ++i)
	{
		const struct rtm_rock_manifest_entry *e = &g_rock_manifest[i];
		if (e->tag_hash != tag || e->tcount != sp->tcount)
			continue;
		double d2 = 0.0;
		for (int d = 0; d < 3; ++d)
		{
			double ds = sp_size[d] - e->ref_size[d];
			double dc = sp_ctr[d] - e->ref_ctr[d];
			d2 += ds * ds + 0.5 * dc * dc;
		}
		if (d2 < best_d2)
		{
			best_d2 = d2;
			best = e;
			perm_idx = (int)(i & 0x7Fu);
		}
	}
	if (!best)
		return 0;

	/* Auto-fit canonical slug mesh if incoming variant is scaled/shifted (e.g. small/gigantic/snowrock). */
	if (sp_size[0] > 1e-4 && sp_size[1] > 1e-4 && sp_size[2] > 1e-4 &&
	    best->slug_size[0] > 1e-4 && best->slug_size[1] > 1e-4 && best->slug_size[2] > 1e-4)
	{
		double sx = sp_size[0] / best->slug_size[0];
		double sy = sp_size[1] / best->slug_size[1];
		double sz = sp_size[2] / best->slug_size[2];
		int scale_diff = (fabs(sx - 1.0) > 0.035 || fabs(sy - 1.0) > 0.035 || fabs(sz - 1.0) > 0.035);
		if (!scale_diff) { sx = 1.0; sy = 1.0; sz = 1.0; }
		double tx = sp_ctr[0] - best->slug_ctr[0] * sx;
		double ty = sp_ctr[1] - best->slug_ctr[1] * sy;
		double tz = sp_ctr[2] - best->slug_ctr[2] * sz;
		int shift_diff = (fabs(tx) > 0.02 || fabs(ty) > 0.02 || fabs(tz) > 0.02);
		if (!shift_diff) { tx = 0.0; ty = 0.0; tz = 0.0; }
		if (scale_diff || shift_diff)
		{
			fit_scale[0] = sx; fit_scale[1] = sy; fit_scale[2] = sz;
			fit_shift[0] = tx; fit_shift[1] = ty; fit_shift[2] = tz;
			do_fit = 1;
		}
	}

	/* Tier-aware LOD selection: tier >= 1 tries <slug>_lod1.trock (~4.5K tris) first. */
	if (use_lod1 && snprintf(fpath, sizeof(fpath), "%s/%s_lod1.trock", dir, best->slug) < (int)sizeof(fpath))
		fp = fopen(fpath, "rb");
	if (!fp)
	{
		use_lod1 = 0;
		if (snprintf(fpath, sizeof(fpath), "%s/%s.trock", dir, best->slug) >= (int)sizeof(fpath))
			return 0;
		fp = fopen(fpath, "rb");
	}
	if (!fp)
	{
		uint64_t mkey = ((uint64_t)tag << 8) | (uint64_t)(perm_idx & 0x7F) | (1ULL << 7);
		if (rtm_trellis_log_once(mkey))
			fprintf(stderr, "[trellis-rock] manifest %s -> %s.trock (missing, fallback)\n", best->model_tag, best->slug);
		return 0;
	}
	if (fread(hdr, sizeof(uint32_t), 4u, fp) != 4u || hdr[0] != 0x54524B31u ||
	    (hdr[1] != 1u && hdr[1] != 2u && hdr[1] != 3u && hdr[1] != 4u))
		goto done;
	uint32_t eff_ver = hdr[1];
	uint32_t vstride = 0u;
	vert_count = hdr[2];
	tri_count = hdr[3];
	if (vert_count == 0u || vert_count > 500000u || tri_count == 0u || tri_count > 500000u)
		goto done;

	if (hdr[1] == 4u)
	{
		/* v4: quantized 16-bit attrs + delta-coded uint16/uint32 tris + 2-byte lane shuffle + zstd:
		 * ext: [orig_ver, raw_bytes, comp_bytes], bbox[6] (min_xyz, max_xyz), uv_bbox[4] (min_uv, max_uv) */
		uint32_t v4ext[3];
		float bbox[10];
		if (fread(v4ext, sizeof(uint32_t), 3u, fp) != 3u ||
		    fread(bbox, sizeof(float), 10u, fp) != 10u)
			goto done;
		eff_ver = v4ext[0];
		uint32_t raw_bytes = v4ext[1];
		uint32_t comp_bytes = v4ext[2];
		if ((eff_ver != 1u && eff_ver != 2u) || comp_bytes == 0u || comp_bytes > 64u * 1024u * 1024u)
			goto done;
		vstride = (eff_ver == 2u) ? 11u : 9u;
		uint32_t idx_u16 = (vert_count <= 65535u) ? 1u : 0u;
		size_t qv_bytes = (size_t)vert_count * vstride * sizeof(uint16_t);
		size_t qi_bytes = (size_t)tri_count * 3u * (idx_u16 ? sizeof(uint16_t) : sizeof(uint32_t));
		if ((size_t)raw_bytes != qv_bytes + qi_bytes)
			goto done;
		unsigned char *comp_buf = (unsigned char *)malloc((size_t)comp_bytes);
		unsigned char *shuf_buf = (unsigned char *)malloc((size_t)raw_bytes);
		unsigned char *raw_buf = (unsigned char *)malloc((size_t)raw_bytes);
		if (!comp_buf || !shuf_buf || !raw_buf ||
		    fread(comp_buf, 1u, (size_t)comp_bytes, fp) != (size_t)comp_bytes ||
		    !rtm_zstd_decompress(shuf_buf, (size_t)raw_bytes, comp_buf, (size_t)comp_bytes))
		{
			free(comp_buf); free(shuf_buf); free(raw_buf);
			goto done;
		}
		free(comp_buf);
		size_t n16 = (size_t)raw_bytes / 2u;
		const unsigned char *lo = shuf_buf;
		const unsigned char *hi = shuf_buf + n16;
		for (size_t wi = 0u; wi < n16; ++wi)
		{
			raw_buf[wi * 2u + 0u] = lo[wi];
			raw_buf[wi * 2u + 1u] = hi[wi];
		}
		free(shuf_buf);
		vdata = (float *)malloc((size_t)vert_count * vstride * sizeof(float));
		idata = (uint32_t *)malloc((size_t)tri_count * 3u * sizeof(uint32_t));
		if (!vdata || !idata)
		{
			free(raw_buf);
			goto done;
		}
		const uint16_t *qv = (const uint16_t *)raw_buf;
		const float inv65535 = 1.0f / 65535.0f;
		const float inv32767 = 1.0f / 32767.0f;
		for (uint32_t i = 0u; i < vert_count; ++i)
		{
			const uint16_t *q = qv + (size_t)i * vstride;
			float *sv = vdata + (size_t)i * vstride;
			sv[0] = bbox[0] + (float)q[0] * inv65535 * (bbox[3] - bbox[0]);
			sv[1] = bbox[1] + (float)q[1] * inv65535 * (bbox[4] - bbox[1]);
			sv[2] = bbox[2] + (float)q[2] * inv65535 * (bbox[5] - bbox[2]);
			sv[3] = (float)(int16_t)q[3] * inv32767;
			sv[4] = (float)(int16_t)q[4] * inv32767;
			sv[5] = (float)(int16_t)q[5] * inv32767;
			sv[6] = bbox[6] + (float)q[6] * inv65535 * (bbox[8] - bbox[6]);
			sv[7] = bbox[7] + (float)q[7] * inv65535 * (bbox[9] - bbox[7]);
			sv[8] = (float)q[8] * inv65535;
			if (eff_ver == 2u)
			{
				sv[9] = (float)q[9] * inv65535;
				sv[10] = (float)q[10] * inv65535;
			}
		}
		if (idx_u16)
		{
			const uint16_t *qi = (const uint16_t *)(raw_buf + qv_bytes);
			uint16_t prev = 0u;
			for (uint32_t i = 0u; i < tri_count * 3u; ++i)
			{
				prev = (uint16_t)(prev + qi[i]);
				idata[i] = (uint32_t)prev;
			}
		}
		else
		{
			const uint32_t *qi = (const uint32_t *)(raw_buf + qv_bytes);
			uint32_t prev = 0u;
			for (uint32_t i = 0u; i < tri_count * 3u; ++i)
			{
				prev += qi[i];
				idata[i] = prev;
			}
		}
		free(raw_buf);
	}
	else if (hdr[1] == 3u)
	{
		/* v3: [orig_ver, raw_bytes, comp_bytes] + zstd(4-byte-lane shuffled payload) */
		uint32_t v3ext[3];
		if (fread(v3ext, sizeof(uint32_t), 3u, fp) != 3u)
			goto done;
		eff_ver = v3ext[0];
		uint32_t raw_bytes = v3ext[1];
		uint32_t comp_bytes = v3ext[2];
		if (eff_ver != 1u && eff_ver != 2u)
			goto done;
		vstride = (eff_ver == 2u) ? 11u : 9u;
		size_t vbytes = (size_t)vert_count * vstride * sizeof(float);
		size_t ibytes = (size_t)tri_count * 3u * sizeof(uint32_t);
		if ((size_t)raw_bytes != vbytes + ibytes || comp_bytes == 0u || comp_bytes > 64u * 1024u * 1024u)
			goto done;
		unsigned char *comp_buf = (unsigned char *)malloc((size_t)comp_bytes);
		unsigned char *shuf_buf = (unsigned char *)malloc((size_t)raw_bytes);
		unsigned char *raw_buf = (unsigned char *)malloc((size_t)raw_bytes);
		if (!comp_buf || !shuf_buf || !raw_buf ||
		    fread(comp_buf, 1u, (size_t)comp_bytes, fp) != (size_t)comp_bytes ||
		    !rtm_zstd_decompress(shuf_buf, (size_t)raw_bytes, comp_buf, (size_t)comp_bytes))
		{
			free(comp_buf); free(shuf_buf); free(raw_buf);
			goto done;
		}
		free(comp_buf);
		size_t nwords = (size_t)raw_bytes / 4u;
		const unsigned char *p0 = shuf_buf;
		const unsigned char *p1 = shuf_buf + nwords;
		const unsigned char *p2 = shuf_buf + nwords * 2u;
		const unsigned char *p3 = shuf_buf + nwords * 3u;
		for (size_t wi = 0u; wi < nwords; ++wi)
		{
			raw_buf[wi * 4u + 0u] = p0[wi];
			raw_buf[wi * 4u + 1u] = p1[wi];
			raw_buf[wi * 4u + 2u] = p2[wi];
			raw_buf[wi * 4u + 3u] = p3[wi];
		}
		free(shuf_buf);
		vdata = (float *)malloc(vbytes);
		idata = (uint32_t *)malloc(ibytes);
		if (!vdata || !idata)
		{
			free(raw_buf);
			goto done;
		}
		memcpy(vdata, raw_buf, vbytes);
		memcpy(idata, raw_buf + vbytes, ibytes);
		free(raw_buf);
	}
	else
	{
		vstride = (eff_ver == 2u) ? 11u : 9u;
		vdata = (float *)malloc((size_t)vert_count * vstride * sizeof(float));
		idata = (uint32_t *)malloc((size_t)tri_count * 3u * sizeof(uint32_t));
		if (!vdata || !idata)
			goto done;
		if (fread(vdata, sizeof(float), (size_t)vert_count * vstride, fp) != (size_t)vert_count * vstride ||
		    fread(idata, sizeof(uint32_t), (size_t)tri_count * 3u, fp) != (size_t)tri_count * 3u)
			goto done;
	}
	for (uint32_t i = 0u; i < tri_count * 3u; ++i)
	{
		if (idata[i] >= vert_count)
			goto done;
	}

	if (!rtm_subpart_reserve(&dst, vert_count, tri_count))
		goto done;
	dst.vcount = vert_count;
	dst.tcount = tri_count;
	dst.mat_id = sp->mat_id;
	dst.is_opaque = sp->is_opaque;
	dst.max_nodes = sp->max_nodes;
	dst.has_ao = (eff_ver == 2u) ? 2u : 1u;
	dst.osnm_path[0] = '\0';
	if (eff_ver == 2u)
		snprintf(dst.osnm_path, sizeof(dst.osnm_path), "%s/%s_osnm.timg", dir, best->slug);
	memset(dst.verts, 0, (size_t)vert_count * sizeof(*dst.verts));
	for (uint32_t i = 0u; i < vert_count; ++i)
	{
		const float *sv = vdata + (size_t)i * vstride;
		struct rt_refine_vert_d *v = dst.verts + i;
		v->w0 = 1.0;
		v->n0 = 0;
		v->n1 = -1;
		if (do_fit)
		{
			v->p[0] = (double)sv[0] * fit_scale[0] + fit_shift[0];
			v->p[1] = (double)sv[1] * fit_scale[1] + fit_shift[1];
			v->p[2] = (double)sv[2] * fit_scale[2] + fit_shift[2];
			v->n[0] = (double)sv[3] / fit_scale[0];
			v->n[1] = (double)sv[4] / fit_scale[1];
			v->n[2] = (double)sv[5] / fit_scale[2];
		}
		else
		{
			v->p[0] = (double)sv[0]; v->p[1] = (double)sv[1]; v->p[2] = (double)sv[2];
			v->n[0] = (double)sv[3]; v->n[1] = (double)sv[4]; v->n[2] = (double)sv[5];
		}
		if (v3_unit(v->n) <= 1e-12) { v->n[0] = 0.0; v->n[1] = 0.0; v->n[2] = 1.0; }
		v->uv[0] = (double)sv[6];
		v->uv[1] = (double)sv[7];
		v->ao = rtm_clamp((double)sv[8], 0.0, 1.0);
		if (eff_ver == 2u)
		{
			v->t[0] = rtm_clamp((double)sv[9], 0.0, 1.0);
			v->t[1] = rtm_clamp((double)sv[10], 0.0, 1.0);
			v->t[2] = 0.0;
		}
	}
	if (eff_ver == 2u)
	{
		for (uint32_t i = 0u; i < tri_count * 3u; ++i)
			dst.tris[i] = idata[i];
	}
	else
	{
		for (uint32_t i = 0u; i < tri_count; ++i)
		{
			struct rt_refine_vert_d *v[3];
			for (int j = 0; j < 3; ++j)
			{
				uint32_t vi = idata[i * 3u + (uint32_t)j];
				dst.tris[i * 3u + (uint32_t)j] = vi;
				v[j] = &dst.verts[vi];
			}
			double a = v[1]->uv[0] - v[0]->uv[0], b = v[1]->uv[1] - v[0]->uv[1];
			double c = v[2]->uv[0] - v[0]->uv[0], d = v[2]->uv[1] - v[0]->uv[1];
			double det = a * d - b * c;
			if (fabs(det) < 1e-16) continue;
			for (int k = 0; k < 3; ++k)
			{
				double x = v[1]->p[k] - v[0]->p[k], y = v[2]->p[k] - v[0]->p[k];
				for (int j = 0; j < 3; ++j)
				{
					v[j]->t[k] += (x * d - y * b) / det;
					v[j]->b[k] += (y * a - x * c) / det;
				}
			}
		}
		for (uint32_t i = 0u; i < vert_count; ++i)
			rtm_vert_reorth_tbn(dst.verts + i, dst.verts[i].n);
	}
	rtm_subpart_free(sp);
	*sp = dst;
	ok = 1;
	{
		uint64_t lkey = ((uint64_t)tag << 8) | (uint64_t)(perm_idx & 0x3F) | ((uint64_t)(use_lod1 & 1) << 6);
		if (rtm_trellis_log_once(lkey))
		{
			fprintf(stderr,
				"[trellis-rock] %s tier=%d -> %s%s.trock (%u verts, %u tris%s)\n",
				best->model_tag, tier, best->slug, use_lod1 ? "_lod1" : "",
				vert_count, tri_count, do_fit ? ", fitted" : "");
		}
	}
done:
	if (!ok) rtm_subpart_free(&dst);
	free(vdata);
	free(idata);
	if (fp) fclose(fp);
	return ok;
}

static int rtm_rock_study_enabled(void)
{
	const char *env = getenv("HALO_RT_ROCK_STUDY");
	return (env && env[0] && strcmp(env, "0") != 0) ? 1 : 0;
}

static int rtm_study_beach(struct rtm_subpart_d *sp, const char *shader, uint32_t tag, int campaign,
	int tier, uint32_t max_tris)
{
	char path[256];
	struct rtm_subpart_d dst = {0};
	float xyz[320 * 3], uv[320 * 2], nrm[320 * 3];
	unsigned short faces[100 * 3], *idx = NULL;
	float *p = NULL, *n = NULL, *u = NULL;
	long nv = 0, nt = 0;
	int ok = 0;
	if (campaign != 1 || tier < 0 || tier > 1 || sp->vcount > 320u ||
	    sp->tcount > 100u || !sp->is_opaque) return 0;
	rtm_fold_path(shader, path, sizeof(path));
	if (!((sp->tcount == 84u && tag == rt_mesh_refine_tag_hash("scenery/rocks/boulder_crouch/boulder_crouch") &&
	        !strcmp(path, "scenery/rocks/boulder_crouch/shaders/boulder_crouch")) ||
	      (sp->tcount == 98u && tag == rt_mesh_refine_tag_hash("scenery/rocks/boulder_doublewide/boulder_doublewide") &&
	        !strcmp(path, "scenery/rocks/boulder_doublewide/shaders/boulder_doublewide")) ||
	      (sp->tcount == 31u && tag == rt_mesh_refine_tag_hash("scenery/rocks/boulder/boulder") &&
	        !strcmp(path, "scenery/rocks/boulder/shaders/boulder")))) return 0;
	int levels = tier == 0 ? 3 : 2;
	if (sp->tcount * (1u << (2 * levels)) > max_tris) return 0;
	for (uint32_t i = 0u; i < sp->vcount; ++i)
	{
		for (int d = 0; d < 3; ++d)
		{
			xyz[i * 3u + d] = (float)sp->verts[i].p[d];
			nrm[i * 3u + d] = (float)sp->verts[i].n[d];
		}
		for (int d = 0; d < 2; ++d) uv[i * 2u + d] = (float)sp->verts[i].uv[d];
	}
	for (uint32_t i = 0u; i < 3u * sp->tcount; ++i)
	{
		if (sp->tris[i] >= sp->vcount) return 0;
		faces[i] = (unsigned short)sp->tris[i];
	}
	if (!rtm_study_rock_refine_mesh(xyz, uv, nrm, (long)sp->vcount, faces, (long)sp->tcount,
	    SCENERY_ROCK_PROFILE_BEACH, levels, (long)max_tris, &p, &n, &u, &nv, &idx, &nt)) return 0;
	if (nt != (long)sp->tcount * (1L << (2 * levels)) ||
	    !rtm_subpart_reserve(&dst, (uint32_t)nv, (uint32_t)nt)) goto done;
	dst.vcount = (uint32_t)nv;
	dst.tcount = (uint32_t)nt;
	dst.mat_id = sp->mat_id;
	dst.is_opaque = sp->is_opaque;
	dst.max_nodes = sp->max_nodes;
	memset(dst.verts, 0, (size_t)nv * sizeof(*dst.verts));
	for (long i = 0; i < nv; ++i)
	{
		struct rt_refine_vert_d *v = dst.verts + i;
		v->w0 = 1.0; v->n1 = -1;
		for (int d = 0; d < 3; ++d) { v->p[d] = p[3 * i + d]; v->n[d] = n[3 * i + d]; }
		v->uv[0] = u[2 * i]; v->uv[1] = u[2 * i + 1];
	}
	/* Accumulate tangents per chart copy, never across mirrored UV cuts. */
	for (long i = 0; i < nt; ++i)
	{
		struct rt_refine_vert_d *v[3];
		for (int j = 0; j < 3; ++j)
		{
			dst.tris[3 * i + j] = idx[3 * i + j];
			v[j] = &dst.verts[idx[3 * i + j]];
		}
		double a = v[1]->uv[0] - v[0]->uv[0], b = v[1]->uv[1] - v[0]->uv[1];
		double c = v[2]->uv[0] - v[0]->uv[0], d = v[2]->uv[1] - v[0]->uv[1];
		double det = a * d - b * c;
		if (fabs(det) < 1e-16) continue;
		for (int k = 0; k < 3; ++k)
		{
			double x = v[1]->p[k] - v[0]->p[k], y = v[2]->p[k] - v[0]->p[k];
			for (int j = 0; j < 3; ++j)
			{
				v[j]->t[k] += (x * d - y * b) / det;
				v[j]->b[k] += (y * a - x * c) / det;
			}
		}
	}
	for (long i = 0; i < nv; ++i) rtm_vert_reorth_tbn(dst.verts + i, dst.verts[i].n);
	rtm_subpart_free(sp);
	*sp = dst;
	ok = 1;
done:
	if (!ok) rtm_subpart_free(&dst);
	free(p); free(n); free(u); free(idx);
	return ok;
}

/* ---------- Dedicated Pickups R3 host adapter (scenery_pickups.c) ---------- */

#define SCENERY_PICKUPS_STANDALONE
#define real                      pk_real
#define real_point2d              pk_real_point2d
#define real_point3d              pk_real_point3d
#define real_vector3d             pk_real_vector3d
#define model_vertex_uncompressed pk_model_vertex_uncompressed
#define scenery_pickups_enabled     rtm_pickups_r3_enabled
#define scenery_pickups_is_model    rtm_pickups_is_model
#define scenery_pickups_part_kind   rtm_pickups_part_kind
#define scenery_pickups_part_name   rtm_pickups_part_name
#define scenery_pickups_refine_mesh rtm_pickups_refine_mesh
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#endif
#include "../game/scenery_pickups.c"
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
#undef scenery_pickups_refine_mesh
#undef scenery_pickups_part_name
#undef scenery_pickups_part_kind
#undef scenery_pickups_is_model
#undef scenery_pickups_enabled
#undef model_vertex_uncompressed
#undef real_vector3d
#undef real_point3d
#undef real_point2d
#undef real
#undef SCENERY_PICKUPS_STANDALONE

/* Dedicated host Pickups R3 refinement routing into scenery_pickups.c:
 * - Health Pack R3 (powerups/healthpack/shaders/healthpack): watertight sculpted
 *   octagonal case (~15.1k tris Near / ~7.3k Mid / ~3.7k Crowd) with beveled lid
 *   shoulders, twin finger relief cups, recessed trough + raised 3D resin medical
 *   cross, elastomer latch channel, S-curved rubber gasket seam, triple end-face
 *   grip ribs, and closed octagonal bottom tray.
 * - Active Camouflage & Overshield: subdivided spherical emissive core, double-walled
 *   beveled glass prism/cube, and eased metallic corner frame. */
static int rtm_pickups_refine_subpart(
	struct rtm_subpart_d *sp,
	const char *sname,
	const struct rt_refine_skinned_input *in,
	int tier,
	int *out_part_kind)
{
	int pkind;
	int lod_slot;
	int use_nfb = 0;
	double node_from_bind_d[3][4];
	double bind_from_node_d[3][4];
	struct pk_model_vertex_uncompressed *in_v = NULL;
	unsigned short *in_t = NULL;
	struct pk_model_vertex_uncompressed *out_v = NULL;
	unsigned short *out_t = NULL;
	long out_vc = 0, out_tc = 0;
	struct rtm_subpart_d dst = { 0 };
	const char *model_hint = "";
	int ok = 0;

	if (out_part_kind) *out_part_kind = SCENERY_PICKUP_PART_NONE;
	if (!sp || !sname || !in || !rtm_pickups_r3_enabled())
		return 0;
	if (sp->vcount < 3u || sp->tcount < 1u || (long)sp->vcount >= PK_MAX_VERTS)
		return 0;

	if (in->has_mesh_meta && in->model_tag_hash != 0u)
	{
		if (in->model_tag_hash == rt_mesh_refine_tag_hash("powerups/over shield/over shield"))
			model_hint = "powerups/over shield/over shield";
		else if (in->model_tag_hash == rt_mesh_refine_tag_hash("powerups/active camoflage/active camoflage"))
			model_hint = "powerups/active camoflage/active camoflage";
		else if (in->model_tag_hash == rt_mesh_refine_tag_hash("powerups/healthpack/healthpack"))
			model_hint = "powerups/healthpack/healthpack";
	}

	pkind = rtm_pickups_part_kind(model_hint, sname);
	if (pkind == SCENERY_PICKUP_PART_NONE)
		return 0;

	if (in->has_node_from_bind)
	{
		const char *inv_reason = NULL;
		if (rtm_invert_rigid_3x4(in->node_from_bind, bind_from_node_d, &inv_reason))
		{
			for (int r = 0; r < 3; r++)
				for (int c = 0; c < 4; c++)
					node_from_bind_d[r][c] = (double)in->node_from_bind[r * 4 + c];
			use_nfb = 1;
		}
	}

	lod_slot = (tier <= 0) ? 4 : ((tier == 1) ? 3 : 2);

	in_v = (struct pk_model_vertex_uncompressed *)calloc((size_t)sp->vcount, sizeof(*in_v));
	in_t = (unsigned short *)malloc((size_t)sp->tcount * 3u * sizeof(*in_t));
	if (!in_v || !in_t)
		goto done;

	for (uint32_t i = 0u; i < sp->vcount; i++)
	{
		const struct rt_refine_vert_d *sv = &sp->verts[i];
		struct rt_refine_vert_d bv = *sv;
		if (use_nfb)
		{
			rtm_xform_mat3x4_d(bind_from_node_d, sv->p, 1, bv.p);
			rtm_xform_normal_invT_d(node_from_bind_d, sv->n, bv.n);
			rtm_xform_mat3x4_d(bind_from_node_d, sv->t, 0, bv.t);
			rtm_xform_mat3x4_d(bind_from_node_d, sv->b, 0, bv.b);
			rtm_vert_reorth_tbn(&bv, bv.n);
		}
		in_v[i].position.x = (pk_real)bv.p[0]; in_v[i].position.y = (pk_real)bv.p[1]; in_v[i].position.z = (pk_real)bv.p[2];
		in_v[i].normal.i   = (pk_real)bv.n[0]; in_v[i].normal.j   = (pk_real)bv.n[1]; in_v[i].normal.k   = (pk_real)bv.n[2];
		in_v[i].tangent.i  = (pk_real)bv.t[0]; in_v[i].tangent.j  = (pk_real)bv.t[1]; in_v[i].tangent.k  = (pk_real)bv.t[2];
		in_v[i].binormal.i = (pk_real)bv.b[0]; in_v[i].binormal.j = (pk_real)bv.b[1]; in_v[i].binormal.k = (pk_real)bv.b[2];
		in_v[i].texcoord.x = (pk_real)sv->uv[0];
		in_v[i].texcoord.y = (pk_real)sv->uv[1];
		in_v[i].nodes[0] = sv->n0;
		in_v[i].nodes[1] = (sv->n1 >= 0) ? sv->n1 : sv->n0;
		in_v[i].node_weights[0] = (pk_real)sv->w0;
		in_v[i].node_weights[1] = (sv->n1 >= 0) ? (pk_real)sv->w1 : 0.0f;
	}
	for (uint32_t i = 0u; i < sp->tcount * 3u; i++)
	{
		if (sp->tris[i] >= sp->vcount)
			goto done;
		in_t[i] = (unsigned short)sp->tris[i];
	}

	/* Host UVs are already scaled (scenery_pickups.glsl expects uv * 256.0). */
	if (!rtm_pickups_refine_mesh(in_v, (long)sp->vcount, in_t, (long)sp->tcount,
	                             1.0f, 1.0f, pkind, lod_slot,
	                             &out_v, &out_vc, &out_t, &out_tc))
		goto done;
	if (out_vc < 3 || out_tc < 1 || !rtm_subpart_reserve(&dst, (uint32_t)out_vc, (uint32_t)out_tc))
		goto done;

	dst.vcount = (uint32_t)out_vc;
	dst.tcount = (uint32_t)out_tc;
	dst.mat_id = sp->mat_id;
	dst.is_opaque = sp->is_opaque;
	dst.max_nodes = sp->max_nodes;
	memset(dst.verts, 0, (size_t)out_vc * sizeof(*dst.verts));

	for (long i = 0; i < out_vc; i++)
	{
		struct rt_refine_vert_d *dv = &dst.verts[i];
		double bp[3] = { out_v[i].position.x, out_v[i].position.y, out_v[i].position.z };
		double bn[3] = { out_v[i].normal.i,   out_v[i].normal.j,   out_v[i].normal.k };
		double bt[3] = { out_v[i].tangent.i,  out_v[i].tangent.j,  out_v[i].tangent.k };
		double bb[3] = { out_v[i].binormal.i, out_v[i].binormal.j, out_v[i].binormal.k };
		if (use_nfb)
		{
			rtm_xform_mat3x4_d(node_from_bind_d, bp, 1, dv->p);
			rtm_xform_normal_invT_d(bind_from_node_d, bn, dv->n);
			rtm_xform_mat3x4_d(node_from_bind_d, bt, 0, dv->t);
			rtm_xform_mat3x4_d(node_from_bind_d, bb, 0, dv->b);
		}
		else
		{
			memcpy(dv->p, bp, sizeof(bp));
			memcpy(dv->n, bn, sizeof(bn));
			memcpy(dv->t, bt, sizeof(bt));
			memcpy(dv->b, bb, sizeof(bb));
		}
		dv->uv[0] = (double)out_v[i].texcoord.x;
		dv->uv[1] = (double)out_v[i].texcoord.y;
		dv->n0 = out_v[i].nodes[0];
		if (out_v[i].node_weights[1] > 1.0e-6f && out_v[i].nodes[1] != out_v[i].nodes[0])
		{
			dv->n1 = out_v[i].nodes[1];
			dv->w0 = (double)out_v[i].node_weights[0];
			dv->w1 = (double)out_v[i].node_weights[1];
		}
		else
		{
			dv->n1 = -1;
			dv->w0 = 1.0;
			dv->w1 = 0.0;
		}
		rtm_vert_reorth_tbn(dv, dv->n);
	}
	for (long i = 0; i < out_tc * 3; i++)
		dst.tris[i] = (uint32_t)out_t[i];

	rtm_subpart_free(sp);
	*sp = dst;
	if (out_part_kind) *out_part_kind = pkind;
	ok = 1;

done:
	if (!ok) rtm_subpart_free(&dst);
	free(in_v);
	free(in_t);
	free(out_v);
	free(out_t);
	return ok;
}

/* ---------- Warthog Tire 3D Tread & Sidewall Host Refinement (Wave 55D) ---------- */

struct rtm_wh_wheel_info
{
	int16_t bone;
	int     valid;
	int     ax_idx;
	int     u_idx;
	int     v_idx;
	double  center[3];
	double  r_outer;
	double  half_w_tread;
	double  half_w_full;
};

static inline double rtm_wh_smoothstep(double e0, double e1, double x)
{
	if (fabs(e1 - e0) < 1e-12) return (x >= e1) ? 1.0 : 0.0;
	return rtm_smooth((x - e0) / (e1 - e0));
}

/* Crisp flat-topped 16-pair off-road chevron + staggered shoulder block lug height in [0, 1].
 * Aligned bit-for-bit in phase with vehicle_warthog.glsl (16 lug pairs, theta_tread = uv.y * PI
 * == -atan2(dz, dx) + PI/2; integer shift +4 drops out of fract). */
static double rtm_wh_tread_lug_height(double theta_tread, double axial_norm)
{
	double abs_a = fabs(axial_norm);
	double stagger = (axial_norm >= 0.0) ? 0.5 : 0.0;
	double base_ang = theta_tread * (16.0 / (2.0 * RT_REFINE_PI));

	/* Inner chevron lug blocks: flat plateau across [0, 0.23], steep 45-deg bevel across [0.23, 0.30] */
	double p_in = base_ang + 0.36 * abs_a + stagger;
	double f_in = p_in - floor(p_in);
	double lug_in = 1.0 - rtm_wh_smoothstep(0.22, 0.30, fabs(f_in - 0.5));
	double inner_band = rtm_wh_smoothstep(0.08, 0.16, abs_a) * (1.0 - rtm_wh_smoothstep(0.50, 0.58, abs_a));

	/* Aggressive staggered outer shoulder blocks */
	double p_sh = base_ang + 0.14 * abs_a + stagger + 0.25;
	double f_sh = p_sh - floor(p_sh);
	double lug_sh = 1.0 - rtm_wh_smoothstep(0.23, 0.31, fabs(f_sh - 0.5));
	double shoulder_band = rtm_wh_smoothstep(0.54, 0.63, abs_a) * (1.0 - rtm_wh_smoothstep(0.92, 1.01, abs_a));

	double h = lug_in * inner_band + lug_sh * shoulder_band;
	return rtm_clamp(h, 0.0, 1.0);
}

static int rtm_wh_detect_wheels(
	const struct rtm_subpart_d *sp,
	struct rtm_wh_wheel_info wheels[16],
	int *out_count)
{
	int nw = 0;
	*out_count = 0;
	if (!sp || sp->vcount < 40u || sp->tcount < 40u)
		return 0;

	/* Collect distinct dominant bones (up to 16) */
	for (uint32_t i = 0u; i < sp->vcount; i++)
	{
		int16_t b = sp->verts[i].n0;
		int found = 0;
		for (int k = 0; k < nw; k++)
			if (wheels[k].bone == b) { found = 1; break; }
		if (!found && nw < 16)
		{
			memset(&wheels[nw], 0, sizeof(wheels[nw]));
			wheels[nw].bone = b;
			nw++;
		}
	}

	int valid_wheels = 0;
	for (int k = 0; k < nw; k++)
	{
		struct rtm_wh_wheel_info *w = &wheels[k];
		double amin[3] = { 1e30, 1e30, 1e30 }, amax[3] = { -1e30, -1e30, -1e30 };
		double tmin[3] = { 1e30, 1e30, 1e30 }, tmax[3] = { -1e30, -1e30, -1e30 };
		uint32_t vcnt = 0u, tcnt = 0u;
		for (uint32_t i = 0u; i < sp->vcount; i++)
		{
			if (sp->verts[i].n0 != w->bone) continue;
			vcnt++;
			double fux = sp->verts[i].uv[0] - floor(sp->verts[i].uv[0]);
			int is_tr = (fux >= 0.72);
			for (int d = 0; d < 3; d++)
			{
				double v = sp->verts[i].p[d];
				if (v < amin[d]) amin[d] = v;
				if (v > amax[d]) amax[d] = v;
				if (is_tr)
				{
					if (v < tmin[d]) tmin[d] = v;
					if (v > tmax[d]) tmax[d] = v;
				}
			}
			if (is_tr) tcnt++;
		}
		if (vcnt < 40u) continue;
		double span[3] = { amax[0] - amin[0], amax[1] - amin[1], amax[2] - amin[2] };
		int ax = 0;
		if (span[1] < span[ax]) ax = 1;
		if (span[2] < span[ax]) ax = 2;
		int u_idx = (ax == 0) ? 1 : 0;
		int v_idx = (ax == 2) ? 1 : 2;
		double su = span[u_idx], sv = span[v_idx], sa = span[ax];
		double smax = (su > sv) ? su : sv;
		double smin = (su < sv) ? su : sv;
		/* Strict cylindrical wheel validation: circular cross-section & realistic tire proportions */
		if (su < 0.20 || su > 0.90 || sv < 0.20 || sv > 0.90 || sa < 0.08 || sa > 0.50)
			continue;
		if (fabs(su - sv) > 0.14 * smax || smin < sa * 1.25)
			continue;

		w->ax_idx = ax;
		w->u_idx = u_idx;
		w->v_idx = v_idx;
		if (tcnt >= 24u)
		{
			/* Bounding-box midpoint of outer tread ring recovers exact rotational axis to <0.5 mm */
			for (int d = 0; d < 3; d++)
				w->center[d] = 0.5 * (tmin[d] + tmax[d]);
			w->half_w_tread = 0.5 * (tmax[ax] - tmin[ax]);
		}
		else
		{
			for (int d = 0; d < 3; d++)
				w->center[d] = 0.5 * (amin[d] + amax[d]);
			w->half_w_tread = 0.40 * sa;
		}
		w->half_w_full = 0.5 * sa;
		if (w->half_w_tread < 0.03) w->half_w_tread = 0.40 * sa;

		/* Compute clean carcass outer radius as mean radius of tread vertices (cancels lug oscillation) */
		double r_sum = 0.0;
		uint32_t r_cnt = 0u;
		for (uint32_t i = 0u; i < sp->vcount; i++)
		{
			if (sp->verts[i].n0 != w->bone) continue;
			double fux = sp->verts[i].uv[0] - floor(sp->verts[i].uv[0]);
			double du = sp->verts[i].p[u_idx] - w->center[u_idx];
			double dv = sp->verts[i].p[v_idx] - w->center[v_idx];
			double r = sqrt(du * du + dv * dv);
			if (tcnt >= 24u ? (fux >= 0.72) : (r > 0.42 * smin))
			{
				r_sum += r;
				r_cnt++;
			}
		}
		w->r_outer = (r_cnt > 0u) ? (r_sum / (double)r_cnt) : (0.5 * smax);
		if (w->r_outer < 0.10 || w->r_outer > 0.45)
			continue;
		w->valid = 1;
		valid_wheels++;
	}

	*out_count = nw;
	return valid_wheels;
}

static inline struct rt_refine_vert_d rtm_wh_lerp_vert(
	const struct rt_refine_vert_d *a,
	const struct rt_refine_vert_d *b)
{
	struct rt_refine_vert_d m;
	memset(&m, 0, sizeof(m));
	for (int d = 0; d < 3; d++)
	{
		m.p[d] = 0.5 * (a->p[d] + b->p[d]);
		m.n[d] = 0.5 * (a->n[d] + b->n[d]);
		m.t[d] = 0.5 * (a->t[d] + b->t[d]);
		m.b[d] = 0.5 * (a->b[d] + b->b[d]);
	}
	m.uv[0] = 0.5 * (a->uv[0] + b->uv[0]);
	m.uv[1] = 0.5 * (a->uv[1] + b->uv[1]);
	m.n0 = a->n0;
	m.n1 = a->n1;
	m.w0 = a->w0;
	m.w1 = a->w1;
	return m;
}

/* Watertight red-green 1-to-4 subdivision on tread/outer-shoulder edges (zero T-junctions).
 * Splits every edge whose both endpoints are flagged in v_flag (or all edges if uniform != 0).
 * Seam-adjacent sidewall triangles with 1 or 2 split edges get exact 1-to-2 / 1-to-3 green splits. */
static int rtm_wh_subdivide_red_green(
	struct rtm_subpart_d *sp,
	const uint8_t *v_flag,
	int uniform)
{
	uint32_t vc = sp->vcount, tc = sp->tcount;
	uint32_t max_new_v = vc + tc * 3u;
	uint32_t max_new_t = tc * 4u;
	struct rtm_subpart_d dst;
	memset(&dst, 0, sizeof(dst));
	dst.mat_id = sp->mat_id;
	dst.is_opaque = sp->is_opaque;
	dst.max_nodes = sp->max_nodes;
	if (!rtm_subpart_reserve(&dst, max_new_v, max_new_t))
		return 0;

	/* Copy existing vertices verbatim so shared indices remain exact */
	memcpy(dst.verts, sp->verts, (size_t)vc * sizeof(*dst.verts));
	dst.vcount = vc;

	/* Hash table mapping ordered (va, vb) vertex-index pairs -> midpoint vertex index.
	 * Keying on raw vertex indices preserves UV seams cleanly while sharing midpoints within charts;
	 * welded displacement afterwards keeps UV seam copies bit-identical in 3D space. */
	uint64_t cap = 64u;
	while (cap < (uint64_t)tc * 8u) cap <<= 1;
	uint64_t mask = cap - 1u;
	uint64_t *keys = (uint64_t *)malloc((size_t)cap * sizeof(uint64_t));
	uint32_t *vals = (uint32_t *)malloc((size_t)cap * sizeof(uint32_t));
	if (!keys || !vals)
	{
		free(keys); free(vals); rtm_subpart_free(&dst);
		return 0;
	}
	memset(keys, 0xFF, (size_t)cap * sizeof(uint64_t));

	for (uint32_t t = 0u; t < tc; t++)
	{
		uint32_t vi[3] = { sp->tris[t * 3u + 0u], sp->tris[t * 3u + 1u], sp->tris[t * 3u + 2u] };
		uint32_t mid[3] = { UINT32_MAX, UINT32_MAX, UINT32_MAX };
		int split_cnt = 0;
		for (int e = 0; e < 3; e++)
		{
			uint32_t a = vi[e], b = vi[(e + 1) % 3];
			int do_split = uniform ? 1 : (v_flag[a] && v_flag[b]);
			if (!do_split) continue;
			uint32_t lo = (a < b) ? a : b;
			uint32_t hi = (a < b) ? b : a;
			uint64_t key = ((uint64_t)lo << 32) | (uint64_t)hi;
			uint64_t h = (key * 0x9E3779B97F4A7C15ull) >> 32;
			uint64_t slot = h & mask;
			while (keys[slot] != UINT64_MAX && keys[slot] != key)
				slot = (slot + 1u) & mask;
			if (keys[slot] == UINT64_MAX)
			{
				uint32_t nv = dst.vcount++;
				dst.verts[nv] = rtm_wh_lerp_vert(&sp->verts[a], &sp->verts[b]);
				keys[slot] = key;
				vals[slot] = nv;
			}
			mid[e] = vals[slot];
			split_cnt++;
		}

		if (split_cnt == 0)
		{
			uint32_t dt = dst.tcount++;
			dst.tris[dt * 3u + 0u] = vi[0];
			dst.tris[dt * 3u + 1u] = vi[1];
			dst.tris[dt * 3u + 2u] = vi[2];
		}
		else if (split_cnt == 3)
		{
			uint32_t m01 = mid[0], m12 = mid[1], m20 = mid[2];
			uint32_t dt = dst.tcount;
			dst.tris[(dt + 0u) * 3u + 0u] = vi[0]; dst.tris[(dt + 0u) * 3u + 1u] = m01;  dst.tris[(dt + 0u) * 3u + 2u] = m20;
			dst.tris[(dt + 1u) * 3u + 0u] = m01;   dst.tris[(dt + 1u) * 3u + 1u] = vi[1]; dst.tris[(dt + 1u) * 3u + 2u] = m12;
			dst.tris[(dt + 2u) * 3u + 0u] = m20;   dst.tris[(dt + 2u) * 3u + 1u] = m12;  dst.tris[(dt + 2u) * 3u + 2u] = vi[2];
			dst.tris[(dt + 3u) * 3u + 0u] = m01;   dst.tris[(dt + 3u) * 3u + 1u] = m12;  dst.tris[(dt + 3u) * 3u + 2u] = m20;
			dst.tcount += 4u;
		}
		else if (split_cnt == 1)
		{
			int se = (mid[0] != UINT32_MAX) ? 0 : ((mid[1] != UINT32_MAX) ? 1 : 2);
			uint32_t va = vi[se], vb = vi[(se + 1) % 3], vc_v = vi[(se + 2) % 3];
			uint32_t m = mid[se];
			uint32_t dt = dst.tcount;
			dst.tris[(dt + 0u) * 3u + 0u] = va; dst.tris[(dt + 0u) * 3u + 1u] = m;  dst.tris[(dt + 0u) * 3u + 2u] = vc_v;
			dst.tris[(dt + 1u) * 3u + 0u] = m;  dst.tris[(dt + 1u) * 3u + 1u] = vb; dst.tris[(dt + 1u) * 3u + 2u] = vc_v;
			dst.tcount += 2u;
		}
		else /* split_cnt == 2 */
		{
			int ue = (mid[0] == UINT32_MAX) ? 0 : ((mid[1] == UINT32_MAX) ? 1 : 2);
			/* Unsplit edge is (vi[ue], vi[(ue+1)%3]); apex opposite it is vi[(ue+2)%3] */
			uint32_t va = vi[ue], vb = vi[(ue + 1) % 3], vc_v = vi[(ue + 2) % 3];
			uint32_t mbc = mid[(ue + 1) % 3];
			uint32_t mca = mid[(ue + 2) % 3];
			uint32_t dt = dst.tcount;
			dst.tris[(dt + 0u) * 3u + 0u] = vc_v; dst.tris[(dt + 0u) * 3u + 1u] = mca; dst.tris[(dt + 0u) * 3u + 2u] = mbc;
			dst.tris[(dt + 1u) * 3u + 0u] = mca;  dst.tris[(dt + 1u) * 3u + 1u] = va;  dst.tris[(dt + 1u) * 3u + 2u] = mbc;
			dst.tris[(dt + 2u) * 3u + 0u] = va;   dst.tris[(dt + 2u) * 3u + 1u] = vb;  dst.tris[(dt + 2u) * 3u + 2u] = mbc;
			dst.tcount += 3u;
		}
	}

	free(keys);
	free(vals);
	rtm_subpart_free(sp);
	*sp = dst;
	return 1;
}

/* Host-side Warthog tire refinement: eliminates Nyquist aliasing (26 lugs on 48x3 grid) and
 * muddy-texture displacement blobs by re-projecting onto an exact circular carcass with
 * watertight red-green 96x6 tread subdivision (Near), crisp flat-topped 16-pair chevron +
 * staggered shoulder lugs aligned with vehicle_warthog.glsl, taut sidewall with 16 aligned
 * shoulder buttresses, and 36-degree crease normals. Non-wheel meshes pass through untouched. */
static int rtm_warthog_refine_tires(struct rtm_subpart_d *sp, int tier)
{
	struct rtm_wh_wheel_info wheels[16];
	int nw = 0;
	if (rtm_wh_detect_wheels(sp, wheels, &nw) <= 0)
		return 1;

	/* 1. Ensure tread resolution is well above Nyquist for 16 lug pairs + center channel (Near) */
	if (tier <= 0)
	{
		if (sp->tcount < 2000u)
		{
			/* Raw stock 632-tri wheels: 2 uniform 1-to-4 passes (632 -> 2528 -> 10112) */
			if (!rtm_wh_subdivide_red_green(sp, NULL, 1) ||
			    !rtm_wh_subdivide_red_green(sp, NULL, 1))
				return 0;
		}
		else if (sp->tcount <= 9000u)
		{
			/* warthog_tires_3d K=3 wheels (5688 tris, 48x3 tread): 1 watertight red-green pass
			 * on the tread & outer shoulder ring -> 96x6 tread grid (exact 6:1 ratio for 16 lugs).
			 * Propagate flags via welded vertex ID so UV seam copies ALWAYS make identical edge-split
			 * decisions (zero T-junctions guaranteed by construction). */
			uint32_t *pre_vw = (uint32_t *)malloc((size_t)sp->vcount * sizeof(uint32_t));
			double *pre_wpos = (double *)malloc((size_t)sp->vcount * 3u * sizeof(double));
			int16_t *pre_wbone = (int16_t *)malloc((size_t)sp->vcount * sizeof(int16_t));
			if (!pre_vw || !pre_wpos || !pre_wbone)
			{
				free(pre_vw); free(pre_wpos); free(pre_wbone);
				return 0;
			}
			int64_t pre_nw = rtm_weld_pos_bone(sp->verts, sp->vcount, 1.0e-4, 1, pre_vw, pre_wpos, pre_wbone);
			uint8_t *w_flag = (pre_nw > 0) ? (uint8_t *)calloc((size_t)pre_nw, 1u) : NULL;
			uint8_t *v_flag = (uint8_t *)calloc((size_t)sp->vcount, 1u);
			if (!w_flag || !v_flag)
			{
				free(pre_vw); free(pre_wpos); free(pre_wbone); free(w_flag); free(v_flag);
				return 0;
			}
			for (uint32_t i = 0u; i < sp->vcount; i++)
			{
				const struct rtm_wh_wheel_info *w = NULL;
				for (int k = 0; k < nw; k++)
					if (wheels[k].bone == sp->verts[i].n0 && wheels[k].valid) { w = &wheels[k]; break; }
				if (!w) continue;
				double fux = sp->verts[i].uv[0] - floor(sp->verts[i].uv[0]);
				double du = sp->verts[i].p[w->u_idx] - w->center[w->u_idx];
				double dv = sp->verts[i].p[w->v_idx] - w->center[w->v_idx];
				double r_norm = sqrt(du * du + dv * dv) / w->r_outer;
				if (fux >= 0.72 || r_norm > 0.84)
					w_flag[pre_vw[i]] = 1u;
			}
			for (uint32_t i = 0u; i < sp->vcount; i++)
				v_flag[i] = w_flag[pre_vw[i]];
			free(pre_vw); free(pre_wpos); free(pre_wbone); free(w_flag);
			int ok_sub = rtm_wh_subdivide_red_green(sp, v_flag, 0);
			free(v_flag);
			if (!ok_sub) return 0;
		}
	}

	/* 2. Weld by (position, bone) so UV seams move bit-identically */
	uint32_t vc = sp->vcount, tc = sp->tcount;
	uint32_t *vw = (uint32_t *)malloc((size_t)vc * sizeof(uint32_t));
	double *wpos = (double *)malloc((size_t)vc * 3u * sizeof(double));
	int16_t *wbone = (int16_t *)malloc((size_t)vc * sizeof(int16_t));
	if (!vw || !wpos || !wbone) { free(vw); free(wpos); free(wbone); return 0; }
	int64_t nweld = rtm_weld_pos_bone(sp->verts, vc, 1.0e-4, 1, vw, wpos, wbone);
	if (nweld <= 0) { free(vw); free(wpos); free(wbone); return 0; }

	/* Determine whether each welded vertex belongs to the tread UV strip */
	uint8_t *w_is_tread = (uint8_t *)calloc((size_t)nweld, 1u);
	if (!w_is_tread) { free(vw); free(wpos); free(wbone); return 0; }
	for (uint32_t i = 0u; i < vc; i++)
	{
		double fux = sp->verts[i].uv[0] - floor(sp->verts[i].uv[0]);
		if (fux >= 0.72)
			w_is_tread[vw[i]] = 1u;
	}

	/* 3. Clean cylindrical re-projection + crisp flat-topped 16-lug chevron tread + taut sidewall */
	for (int64_t wi = 0; wi < nweld; wi++)
	{
		const struct rtm_wh_wheel_info *w = NULL;
		for (int k = 0; k < nw; k++)
			if (wheels[k].bone == wbone[wi] && wheels[k].valid) { w = &wheels[k]; break; }
		if (!w) continue;

		double *p = &wpos[wi * 3];
		double du = p[w->u_idx] - w->center[w->u_idx];
		double dv = p[w->v_idx] - w->center[w->v_idx];
		double da = p[w->ax_idx] - w->center[w->ax_idx];
		double r = sqrt(du * du + dv * dv);
		double r_norm = r / w->r_outer;
		double a_norm_full = rtm_clamp(da / w->half_w_full, -1.0, 1.0);
		double a_norm_tr = rtm_clamp(da / w->half_w_tread, -1.0, 1.0);
		double s_axial = fabs(a_norm_full);
		double sign_a = (da >= 0.0) ? 1.0 : -1.0;

		if (r <= 1e-6) continue;
		double ux = du / r, vx = dv / r;
		/* theta_tread = -atan2(dv, du) + PI/2 aligns 1-to-1 with vehicle_warthog.glsl (uv.y * PI) */
		double theta_tread = -atan2(dv, du) + 0.5 * RT_REFINE_PI;

		double r_final = r;
		double a_final = da;

		/* A. True circular carcass + crisp 16-pair flat-topped chevron & shoulder block lugs */
		if (r_norm > 0.78 || w_is_tread[wi])
		{
			double s_crown = rtm_wh_smoothstep(0.72, 1.0, fabs(a_norm_tr));
			double r_carcass = w->r_outer * (1.0 - 0.042 * s_crown * s_crown);
			double w_round = w_is_tread[wi] ? 1.0 : rtm_wh_smoothstep(0.78, 0.94, r_norm);
			double r_new = r + (r_carcass - r) * w_round;

			double tread_mask = w_is_tread[wi] ? 1.0 : rtm_wh_smoothstep(0.84, 0.94, r_norm);
			double sh_taper = 1.0 - 0.35 * rtm_wh_smoothstep(0.90, 1.02, fabs(a_norm_tr));
			double h_lug = rtm_wh_tread_lug_height(theta_tread, a_norm_tr);
			double dr_lug = (tier <= 1 ? 0.032 : 0.018) * w->r_outer * (h_lug - 0.30) * tread_mask * sh_taper;
			r_final = r_new + dr_lug;
		}

		/* B. Taut pneumatic sidewall + 16 crisp radial shoulder buttresses + rim-protector bead lip
		 *    (C1-continuous fade to 0 at both r_norm=0.56 rim join and r_norm=0.90 tread join). */
		if (!w_is_tread[wi] && r_norm > 0.56 && r_norm < 0.90)
		{
			double side_face = rtm_wh_smoothstep(0.45, 0.75, s_axial);
			double side_env = rtm_wh_smoothstep(0.56, 0.62, r_norm) * (1.0 - rtm_wh_smoothstep(0.84, 0.90, r_norm));
			double t_sw = rtm_clamp((r_norm - 0.56) / (0.90 - 0.56), 0.0, 1.0);
			/* Clean axisymmetric pneumatic sidewall profile (erases 26-buttress aliasing) */
			double sin_sw = sin(RT_REFINE_PI * t_sw);
			double base_a = sign_a * (w->half_w_tread + (w->half_w_full - w->half_w_tread) * sin_sw);
			double bulge = 0.016 * w->half_w_full * sin_sw;
			double b_phase = theta_tread * (16.0 / (2.0 * RT_REFINE_PI)) + ((da >= 0.0) ? 0.5 : 0.0) + 0.25;
			double bf = b_phase - floor(b_phase);
			double b_wave = 1.0 - rtm_wh_smoothstep(0.20, 0.29, fabs(bf - 0.5));
			double b_env = rtm_wh_smoothstep(0.48, 0.74, t_sw) * (1.0 - rtm_wh_smoothstep(0.88, 1.0, t_sw));
			double buttress = 0.022 * w->half_w_full * b_wave * b_env;
			double lip_env = rtm_wh_smoothstep(0.56, 0.60, r_norm) * (1.0 - rtm_wh_smoothstep(0.60, 0.67, r_norm));
			double rim_lip = 0.024 * w->half_w_full * lip_env;
			double target_a = base_a + sign_a * (bulge + buttress + rim_lip);
			a_final = da + (target_a - da) * (side_face * side_env);
		}

		if (r_final < 0.0) r_final = 0.0;
		p[w->u_idx]  = w->center[w->u_idx]  + ux * r_final;
		p[w->v_idx]  = w->center[w->v_idx]  + vx * r_final;
		p[w->ax_idx] = w->center[w->ax_idx] + a_final;
	}

	for (uint32_t i = 0u; i < vc; i++)
		memcpy(sp->verts[i].p, &wpos[vw[i] * 3u], 3u * sizeof(double));

	/* 4. Recompute crisp crease-aware smooth normals (36-deg crease = cos 0.809) & TBN */
	double w_acc = 0.0;
	for (uint32_t t = 0u; t < tc; t++)
	{
		uint32_t i0 = sp->tris[t * 3u + 0u], i1 = sp->tris[t * 3u + 1u], i2 = sp->tris[t * 3u + 2u];
		double g[3];
		double na[3] = {
			sp->verts[i0].n[0] + sp->verts[i1].n[0] + sp->verts[i2].n[0],
			sp->verts[i0].n[1] + sp->verts[i1].n[1] + sp->verts[i2].n[1],
			sp->verts[i0].n[2] + sp->verts[i1].n[2] + sp->verts[i2].n[2]
		};
		v3_tri_area(sp->verts[i0].p, sp->verts[i1].p, sp->verts[i2].p, g);
		w_acc += v3_dot(g, na);
	}
	double wsign = (w_acc < 0.0) ? -1.0 : 1.0;

	double *farea = (double *)malloc((size_t)tc * 3u * sizeof(double));
	double *funit = (double *)malloc((size_t)tc * 3u * sizeof(double));
	uint32_t *v_off = (uint32_t *)calloc((size_t)vc + 1u, sizeof(uint32_t));
	uint32_t *v_tri = (uint32_t *)malloc((size_t)tc * 3u * sizeof(uint32_t));
	uint32_t *w_off = (uint32_t *)calloc((size_t)nweld + 1u, sizeof(uint32_t));
	uint32_t *w_tri = (uint32_t *)malloc((size_t)tc * 3u * sizeof(uint32_t));
	uint32_t *cur   = (uint32_t *)malloc((size_t)(vc > (uint32_t)nweld ? vc : (uint32_t)nweld) * sizeof(uint32_t));
	if (farea && funit && v_off && v_tri && w_off && w_tri && cur)
	{
		for (uint32_t t = 0u; t < tc; t++)
		{
			uint32_t i0 = sp->tris[t * 3u + 0u], i1 = sp->tris[t * 3u + 1u], i2 = sp->tris[t * 3u + 2u];
			double fn[3], un[3];
			v3_tri_area(sp->verts[i0].p, sp->verts[i1].p, sp->verts[i2].p, fn);
			fn[0] *= wsign; fn[1] *= wsign; fn[2] *= wsign;
			memcpy(&farea[t * 3u], fn, sizeof(fn));
			memcpy(un, fn, sizeof(un));
			if (v3_unit(un) <= 1e-10) { un[0] = un[1] = un[2] = 0.0; }
			memcpy(&funit[t * 3u], un, sizeof(un));
			v_off[i0 + 1u]++; v_off[i1 + 1u]++; v_off[i2 + 1u]++;
			w_off[vw[i0] + 1u]++; w_off[vw[i1] + 1u]++; w_off[vw[i2] + 1u]++;
		}
		for (uint32_t i = 0u; i < vc; i++) v_off[i + 1u] += v_off[i];
		for (int64_t wi = 0; wi < nweld; wi++) w_off[wi + 1] += w_off[wi];

		memcpy(cur, v_off, (size_t)vc * sizeof(uint32_t));
		for (uint32_t t = 0u; t < tc; t++)
		{
			v_tri[cur[sp->tris[t * 3u + 0u]]++] = t;
			v_tri[cur[sp->tris[t * 3u + 1u]]++] = t;
			v_tri[cur[sp->tris[t * 3u + 2u]]++] = t;
		}
		memcpy(cur, w_off, (size_t)nweld * sizeof(uint32_t));
		for (uint32_t t = 0u; t < tc; t++)
		{
			w_tri[cur[vw[sp->tris[t * 3u + 0u]]]++] = t;
			w_tri[cur[vw[sp->tris[t * 3u + 1u]]]++] = t;
			w_tri[cur[vw[sp->tris[t * 3u + 2u]]]++] = t;
		}

		/* 36-deg crease on tread lugs (crisp flat crowns & sharp flanks), 48-deg on smooth sidewall/rim */
		for (uint32_t i = 0u; i < vc; i++)
		{
			double ref_n[3] = { 0.0, 0.0, 0.0 };
			for (uint32_t k = v_off[i]; k < v_off[i + 1u]; k++)
			{
				uint32_t ti = v_tri[k];
				ref_n[0] += farea[ti * 3u + 0u];
				ref_n[1] += farea[ti * 3u + 1u];
				ref_n[2] += farea[ti * 3u + 2u];
			}
			if (v3_unit(ref_n) <= 1e-8)
			{
				memcpy(ref_n, sp->verts[i].n, sizeof(ref_n));
				if (v3_unit(ref_n) <= 1e-8) { ref_n[0] = 0.0; ref_n[1] = 0.0; ref_n[2] = 1.0; }
			}
			uint32_t wi = vw[i];
			double crease_cos = w_is_tread[wi] ? 0.809017 : 0.669131; /* cos(36 deg) vs cos(48 deg) */
			double acc[3] = { 0.0, 0.0, 0.0 };
			for (uint32_t k = w_off[wi]; k < w_off[wi + 1u]; k++)
			{
				uint32_t ti = w_tri[k];
				if (v3_dot(&funit[ti * 3u], ref_n) >= crease_cos)
				{
					acc[0] += farea[ti * 3u + 0u];
					acc[1] += farea[ti * 3u + 1u];
					acc[2] += farea[ti * 3u + 2u];
				}
			}
			if (v3_unit(acc) <= 1e-8)
				memcpy(acc, ref_n, sizeof(acc));
			double old_n[3] = { sp->verts[i].n[0], sp->verts[i].n[1], sp->verts[i].n[2] };
			memcpy(sp->verts[i].n, acc, sizeof(acc));
			rtm_vert_reorth_tbn(&sp->verts[i], old_n);
		}
	}

	free(farea); free(funit); free(v_off); free(v_tri); free(w_off); free(w_tri); free(cur);
	free(w_is_tread); free(vw); free(wpos); free(wbone);
	return 1;
}

/* Declarative generic relief operator (RT_RECIPE_GENERIC_RELIEF, e.g. rocks/boulders):
 * 1) Crease-aware FP32 PN subdivision (driven by manifest pn_subdiv_mode/crease_angle_deg/pn_max_tris)
 * 2) Deterministic 3-octave strata/chisel surface relief along welded normals, with open-border
 *    pinning and 48-step orientation-preserving area backoff + smooth TBN re-orthogonalization. */
static int rtm_subpart_generic_relief(
	struct rtm_subpart_d *sp,
	int mode,
	uint32_t max_tris,
	double crease_cos,
	double relief_amp_wu)
{
	if (!rtm_subpart_pn_refine_ex(sp, mode, max_tris, crease_cos))
		return 0;
	if (mode <= 0 || relief_amp_wu <= 1e-6 || sp->vcount < 3u || sp->tcount < 1u)
		return 1;

	uint32_t vc = sp->vcount, tc = sp->tcount;
	uint32_t *vw = (uint32_t *)malloc((size_t)vc * sizeof(uint32_t));
	double *wpos = (double *)malloc((size_t)vc * 3u * sizeof(double));
	int16_t *wbone = (int16_t *)malloc((size_t)vc * sizeof(int16_t));
	if (!vw || !wpos || !wbone) { free(vw); free(wpos); free(wbone); return 1; }
	int64_t nw = rtm_weld_pos_bone(sp->verts, vc, 2.5e-4, 1, vw, wpos, wbone);
	if (nw <= 0) { free(vw); free(wpos); free(wbone); return 1; }

	double *wnrm = (double *)calloc((size_t)nw * 3u, sizeof(double));
	double *wmin_edge = (double *)malloc((size_t)nw * sizeof(double));
	double *step_xyz = (double *)calloc((size_t)nw * 3u, sizeof(double));
	uint8_t *open_w = (uint8_t *)calloc((size_t)nw, 1u);
	struct rtm_jkl_edge *edges = (struct rtm_jkl_edge *)malloc((size_t)tc * 3u * sizeof(*edges));
	if (!wnrm || !wmin_edge || !step_xyz || !open_w || !edges)
	{
		free(vw); free(wpos); free(wbone);
		free(wnrm); free(wmin_edge); free(step_xyz); free(open_w); free(edges);
		return 1;
	}
	for (int64_t w = 0; w < nw; w++) wmin_edge[w] = 1e6;

	for (uint32_t i = 0; i < vc; i++)
	{
		uint32_t w = vw[i];
		for (int d = 0; d < 3; d++) wnrm[w * 3u + d] += sp->verts[i].n[d];
	}
	uint32_t ec = 0u;
	for (uint32_t t = 0; t < tc; t++)
	{
		uint32_t ws[3] = { vw[sp->tris[t * 3u + 0u]], vw[sp->tris[t * 3u + 1u]], vw[sp->tris[t * 3u + 2u]] };
		for (int k = 0; k < 3; k++)
		{
			uint32_t a = ws[k], b = ws[(k + 1) % 3];
			if (a == b) continue;
			double dv[3];
			v3_sub(&wpos[b * 3u], &wpos[a * 3u], dv);
			double el = v3_len(dv);
			if (el > 1e-6)
			{
				if (el < wmin_edge[a]) wmin_edge[a] = el;
				if (el < wmin_edge[b]) wmin_edge[b] = el;
			}
			edges[ec].a = (a < b) ? a : b;
			edges[ec].b = (a < b) ? b : a;
			ec++;
		}
	}
	qsort(edges, ec, sizeof(*edges), rtm_cmp_jkl_edge);
	for (uint32_t idx = 0; idx < ec; )
	{
		uint32_t run = 1u;
		while (idx + run < ec && edges[idx + run].a == edges[idx].a && edges[idx + run].b == edges[idx].b)
			run++;
		if (run != 2u) { open_w[edges[idx].a] = 1u; open_w[edges[idx].b] = 1u; }
		idx += run;
	}

	for (int64_t w = 0; w < nw; w++)
	{
		if (open_w[w]) continue;
		double *n = &wnrm[w * 3];
		if (v3_unit(n) <= 1e-8) continue;
		double x = wpos[w * 3 + 0], y = wpos[w * 3 + 1], z = wpos[w * 3 + 2];
		/* Deterministic multi-octave rock strata + fracture ridges in bind/node WU */
		double strata = sin(z * 11.5 + 0.65 * sin(x * 4.3 + y * 3.7));
		double chisel = cos(x * 7.1 - y * 6.4 + z * 2.9) * sin(y * 8.3 + x * 3.1 - z * 4.1);
		double fine   = sin(x * 19.7 + y * 17.3 - z * 15.1);
		double h = 0.50 * strata + 0.35 * chisel + 0.15 * fine;
		double max_disp = relief_amp_wu;
		if (wmin_edge[w] < 1e5 && 0.28 * wmin_edge[w] < max_disp)
			max_disp = 0.28 * wmin_edge[w];
		double disp = h * max_disp;
		for (int d = 0; d < 3; d++)
			step_xyz[w * 3 + d] = n[d] * disp;
	}
	rtm_pel_apply_disp_and_normals(sp, vw, nw, step_xyz, 0.18, 0.72);
	free(vw); free(wpos); free(wbone);
	free(wnrm); free(wmin_edge); free(step_xyz); free(open_w); free(edges);
	return 1;
}

/* ---------- Data-Driven Recipe Registry & Unified Builder ---------- */

static const struct rt_refine_recipe_info g_rt_refine_recipes[RT_RECIPE_COUNT] =
{
	{ RT_RECIPE_NONE,               "none",               "",                                        "",                                               NULL,                                 NULL,                      0, 0 },
	{ RT_RECIPE_CHIEF_R15,          "chief_r15",          "characters/cyborg/cyborg",                "characters/cyborg/shaders/",                     NULL,                                 "HALO_ACTOR_CHIEF_GEO",    1, 1 },
	{ RT_RECIPE_MARINE_ARMORED,     "marine_armored",     "characters/marine_armored/marine_armored","characters/marine_armored/shaders/",             "characters/marine armored/shaders/", "HALO_MODEL_TESSELLATION", 1, 0 },
	{ RT_RECIPE_MARINE_FIELD,       "marine_field",       "characters/marine/marine",                "characters/marine/shaders/marine_",              NULL,                                 "HALO_MODEL_TESSELLATION", 1, 0 },
	{ RT_RECIPE_CREWMAN,            "crewman",            "characters/crewman/crewman",              "characters/crewman/shaders/",                    NULL,                                 "HALO_MODEL_TESSELLATION", 1, 0 },
	{ RT_RECIPE_PILOT,              "pilot_r4",           "characters/pilot/pilot",                  "characters/pilot/shaders/",                      NULL,                                 "HALO_MODEL_ATTACHMENTS",  1, 0 },
	{ RT_RECIPE_JACKAL,             "jackal_r4",          "characters/jackal/jackal",                "characters/jackal/shaders/",                     NULL,                                 "HALO_ACTOR_JACKAL_R4",    1, 0 },
	{ RT_RECIPE_WARTHOG,            "warthog_r8",         "vehicles/warthog/warthog",                "vehicles/warthog/shaders/",                      "vehicles/rwarthog/shaders/",         "HALO_WARTHOG_R8_GEO",     1, 0 },
	{ RT_RECIPE_PELICAN,            "pelican_r6",         "vehicles/pelican/pelican",                "vehicles/pelican/shaders/",                      NULL,                                 "HALO_VEHICLE_PELICAN",    0, 0 },
	{ RT_RECIPE_FP_SNIPER,          "fp_sniper",          "weapons/sniper rifle/fp/fp",              "weapons/sniper rifle/shaders/",                  NULL,                                 "HALO_FP_BEVEL",           0, 0 },
	{ RT_RECIPE_FP_PLASMA_RIFLE,    "fp_plasma_rifle",    "weapons/plasma rifle/fp/fp",              "weapons/plasma rifle/fp/shaders/",               NULL,                                 "HALO_MODEL_TESSELLATION", 0, 0 },
	{ RT_RECIPE_FP_PLASMA_PISTOL,   "fp_plasma_pistol",   "weapons/plasma pistol/fp/fp",             "weapons/plasma pistol/shaders/pp ",              NULL,                                 "HALO_MODEL_TESSELLATION", 0, 0 },
	{ RT_RECIPE_FP_NEEDLER,         "fp_needler",         "weapons/needler/fp/fp",                   "weapons/needler/shaders/needler ",               NULL,                                 "HALO_MODEL_TESSELLATION", 0, 0 },
	{ RT_RECIPE_FP_ASSAULT_RIFLE,   "fp_assault_rifle",   "weapons/assault rifle/fp/fp",             "weapons/assault rifle/fp/shaders/",              NULL,                                 "HALO_FP_BEVEL",           0, 0 },
	{ RT_RECIPE_FP_PISTOL,          "fp_pistol",          "weapons/pistol/fp/fp",                    "weapons/pistol/fp/shaders/",                     NULL,                                 "HALO_FP_BEVEL",           0, 0 },
	{ RT_RECIPE_FP_SHOTGUN,         "fp_shotgun",         "weapons/shotgun/fp/fp",                   "weapons/shotgun/shaders/shotgun ",               NULL,                                 "HALO_FP_BEVEL",           0, 0 },
	{ RT_RECIPE_FP_ROCKET_LAUNCHER, "fp_rocket_launcher", "weapons/rocket launcher/fp/fp",           "weapons/rocket launcher/shaders/rocket launcher ",NULL,                                "HALO_FP_BEVEL",           0, 0 },
	{ RT_RECIPE_FP_CYBORG_HANDS,    "fp_cyborg_hands",    "characters/cyborg/fp/fp",                 "characters/cyborg/fp/shaders/",                  NULL,                                 "HALO_FP_BEVEL",           1, 0 },
	{ RT_RECIPE_GENERIC_PN,         "generic_pn",         "",                                        "",                                               NULL,                                 "HALO_MODEL_TESSELLATION", 0, 0 },
	{ RT_RECIPE_GENERIC_BEVEL,      "generic_bevel",      "",                                        "",                                               NULL,                                 "HALO_MODEL_TESSELLATION", 0, 0 },
	{ RT_RECIPE_GENERIC_RELIEF,     "generic_relief",     "",                                        "",                                               NULL,                                 "HALO_MODEL_TESSELLATION", 0, 0 },
	{ RT_RECIPE_PISTOL_R42,         "pistol_r42",         "",                                        "",                                               NULL,                                 "HALO_FP_BEVEL",           0, 0 },
	{ RT_RECIPE_SNIPER_R9,          "sniper_r9",          "",                                        "",                                               NULL,                                 "HALO_FP_BEVEL",           0, 0 },
	{ RT_RECIPE_GHOST_R7,           "ghost_r7",           "",                                        "",                                               NULL,                                 "HALO_MODEL_TESSELLATION", 0, 0 },
	{ RT_RECIPE_ELITE,              "elite_r1",           "characters/elite/elite",                  "characters/elite/shaders/",                      NULL,                                 "HALO_ELITE_R1_GEO",       1, 0 },
	{ RT_RECIPE_GRUNT,              "grunt_r1",           "characters/grunt/grunt",                  "characters/grunt/shaders/",                      NULL,                                 "HALO_GRUNT_R1_GEO",       1, 0 }
};

uint32_t rt_mesh_refine_tag_hash(const char *tag_path)
{
	uint32_t h = 2166136261u;
	if (!tag_path || !tag_path[0])
		return 0u;
	while (*tag_path)
	{
		unsigned char c = (unsigned char)*tag_path++;
		if (c == '\\') c = '/';
		else if (c >= 'A' && c <= 'Z') c = (unsigned char)(c - 'A' + 'a');
		h ^= (uint32_t)c;
		h *= 16777619u;
	}
	return h;
}

static int rtm_recipe_is_fp_weapon(int rid)
{
	return (rid >= RT_RECIPE_FP_SNIPER && rid <= RT_RECIPE_FP_ROCKET_LAUNCHER);
}

static int rtm_recipe_is_generic(int rid)
{
	return (rid == RT_RECIPE_GENERIC_PN || rid == RT_RECIPE_GENERIC_BEVEL || rid == RT_RECIPE_GENERIC_RELIEF);
}

static int rtm_recipe_is_manifest_driven(int rid)
{
	return rtm_recipe_is_generic(rid) || rid == (int)RT_HANDOFF_RECIPE_GHOST_R7;
}

int rt_mesh_refine_has_dedicated_dispatch(
	uint32_t recipe_kind,
	uint32_t recipe_version)
{
	switch (recipe_kind)
	{
	case RT_HANDOFF_RECIPE_CHIEF_R15:
		return (recipe_version == 0u || recipe_version == 15u);
	case RT_HANDOFF_RECIPE_MARINE_ARMORED:
	case RT_HANDOFF_RECIPE_MARINE_FIELD:
	case RT_HANDOFF_RECIPE_CREWMAN:
	case RT_HANDOFF_RECIPE_PILOT_R4:
	case RT_HANDOFF_RECIPE_JACKAL_R4:
	case RT_HANDOFF_RECIPE_WARTHOG_R8:
	case RT_HANDOFF_RECIPE_PELICAN_R6:
	case RT_HANDOFF_RECIPE_FP_SNIPER_LEGACY:
	case RT_HANDOFF_RECIPE_FP_PLASMA_RIFLE:
	case RT_HANDOFF_RECIPE_FP_PLASMA_PISTOL:
	case RT_HANDOFF_RECIPE_FP_NEEDLER:
	case RT_HANDOFF_RECIPE_FP_ASSAULT_RIFLE:
	case RT_HANDOFF_RECIPE_FP_PISTOL_LEGACY:
	case RT_HANDOFF_RECIPE_FP_SHOTGUN:
	case RT_HANDOFF_RECIPE_FP_ROCKET_LAUNCHER:
	case RT_HANDOFF_RECIPE_FP_CYBORG_HANDS:
		return 1;
	case RT_HANDOFF_RECIPE_PISTOL_R42:
		return (recipe_version == 42u);
	case RT_HANDOFF_RECIPE_SNIPER_R9:
		return (recipe_version == 9u);
	case RT_HANDOFF_RECIPE_GHOST_R7:
		return (recipe_version == 0u || recipe_version == 7u);
	case RT_HANDOFF_RECIPE_ELITE_R1:
		return (recipe_version == 0u || recipe_version == 1u);
	case RT_HANDOFF_RECIPE_GRUNT_R1:
		return (recipe_version == 0u || recipe_version == 1u);
	default:
		return 0;
	}
}

int rt_mesh_refine_recipe_count(void)
{
	return RT_RECIPE_COUNT - 1;
}

const struct rt_refine_recipe_info *rt_mesh_refine_recipe_info(int recipe_id)
{
	if (recipe_id <= RT_RECIPE_NONE || recipe_id >= RT_RECIPE_COUNT)
		return NULL;
	return &g_rt_refine_recipes[recipe_id];
}

const struct rt_handoff_asset_record *rt_mesh_refine_handoff_for_recipe(int recipe_id)
{
	const struct rt_refine_recipe_info *info = rt_mesh_refine_recipe_info(recipe_id);
	if (!info) return NULL;
	if (info->model_tag && info->model_tag[0])
	{
		const struct rt_handoff_asset_record *ha = NULL;
		if (rtm_recipe_is_fp_weapon(recipe_id))
			ha = rtm_handoff_find_by_tag_variant(info->model_tag, RT_HANDOFF_VARIANT_FIRST_PERSON);
		if (!ha)
			ha = rtm_handoff_find_by_tag(info->model_tag);
		if (ha) return ha;
	}
	if (recipe_id == RT_RECIPE_ELITE)
		return rtm_handoff_find_by_recipe((uint32_t)RT_HANDOFF_RECIPE_ELITE_R1);
	if (recipe_id == RT_RECIPE_GRUNT)
		return rtm_handoff_find_by_recipe((uint32_t)RT_HANDOFF_RECIPE_GRUNT_R1);
	return rtm_handoff_find_by_recipe((uint32_t)recipe_id);
}

static int rtm_asset_is_campaign_only(const struct rt_handoff_asset_record *ha, int recipe_id)
{
	if (ha)
		return (ha->flags & RT_HANDOFF_ASSET_CAMPAIGN_ONLY) != 0u;
	const struct rt_refine_recipe_info *info = rt_mesh_refine_recipe_info(recipe_id);
	return info ? info->campaign_only : 0;
}

int rt_mesh_refine_recipe_enabled(int recipe_id)
{
	const struct rt_refine_recipe_info *info = rt_mesh_refine_recipe_info(recipe_id);
	if (!info) return 0;
	if (!rt_mesh_refine_enabled()) return 0;
	if (recipe_id == RT_RECIPE_WARTHOG)
		return rtm_env_default_on("HALO_WARTHOG_R8_GEO") || rtm_env_default_on("HALO_MODEL_TESSELLATION");
	if (recipe_id == RT_RECIPE_PILOT)
		return rtm_env_default_on("HALO_MODEL_ATTACHMENTS") || rtm_env_default_on("HALO_MODEL_TESSELLATION");
	if (recipe_id == RT_RECIPE_FP_PISTOL || recipe_id == RT_RECIPE_FP_SHOTGUN)
		return rtm_env_default_on("HALO_FP_BEVEL") || rtm_env_default_on("HALO_FP_NORMAL_PROFILES");
	if (recipe_id == RT_RECIPE_FP_ROCKET_LAUNCHER)
		return rtm_env_default_on("HALO_FP_BEVEL") || rtm_env_default_on("HALO_FP_LAUNCHER_R5");
	if (recipe_id == RT_RECIPE_FP_CYBORG_HANDS)
		return rtm_env_default_on("HALO_FP_BEVEL") || rtm_env_default_on("HALO_MODEL_TESSELLATION");
	return rtm_env_default_on(info->env_toggle);
}

static int rtm_asset_enabled(const struct rt_handoff_asset_record *ha, int recipe_id)
{
	if (!rt_mesh_refine_enabled()) return 0;
	if (recipe_id == (int)RT_HANDOFF_RECIPE_GHOST_R7)
		return rtm_ghost_r7_enabled();
	if (rtm_recipe_is_generic(recipe_id) || recipe_id >= RT_RECIPE_COUNT)
	{
		if (ha && ha->env_toggle[0])
			return rtm_env_default_on(ha->env_toggle);
		return rtm_env_default_on("HALO_MODEL_TESSELLATION");
	}
	return rt_mesh_refine_recipe_enabled(recipe_id);
}

static int rtm_shader_skip_generic(const char *sname)
{
	static const char *const skip_words[] = {
		"decal", "glass", "window", "windshield", "glow", "light", "lens", "flare",
		"screen", "display", "counter", "numbers", "reticle", "meter", "tread",
		"tire", "wheel", "eyes", "hud", "teeth", "blur", "belt", "thruster"
	};
	if (!sname || !sname[0]) return 1;
	char folded[256];
	rtm_fold_path(sname, folded, sizeof(folded));
	for (size_t i = 0; i < sizeof(skip_words) / sizeof(skip_words[0]); i++)
		if (strstr(folded, skip_words[i])) return 1;
	return 0;
}

static int rtm_shader_skip_generic_decl(const char *sname)
{
	static const char *const extra_skip[] = {
		"damaged", "burned", "destroyed", "beam", "tractor", "shield"
	};
	if (rtm_shader_skip_generic(sname)) return 1;
	char folded[256];
	rtm_fold_path(sname, folded, sizeof(folded));
	for (size_t i = 0; i < sizeof(extra_skip) / sizeof(extra_skip[0]); i++)
		if (strstr(folded, extra_skip[i])) return 1;
	return 0;
}

/* Empirically verified across all 24 retail Halo CE maps: shaders whose DXT1/3/5
 * base_map actually contains alpha-test cutout blocks (must remain in geometry 1
 * [opaque_count .. tri_count) so RT rays & OMM evaluate alpha-test cleanly). */
static int rtm_shader_needs_alpha_test(const char *sname)
{
	static const char *const cutout_words[] = {
		"teeth", "spikes", "tentacles", "damaged", "marine_helmet", "_hud",
		"jackal head", "jackal eyes", "bay_cargo_net", "bay_floor", "pelican_bay",
		"chain gun", "leaves", "leaf", "bough", "pine tree", "snowpine_leaf",
		"plant ", "plant_yellow", "broadleaf", "fern", "vines", "bush", "lilypad",
		"stump", "ammo", "powerup ", "decal", "c_metal", "rack mount", "halo_closeup",
		"glass", "window", "windshield", "glow", "lights", "frag light", "lens",
		"flare", "screen", "display", "numbers", "compass", "icons", "reticle",
		"meter", "shield", "beam", "thruster", "blur", "belt"
	};
	if (!sname || !sname[0]) return 1;
	char folded[256];
	rtm_fold_path(sname, folded, sizeof(folded));
	for (size_t i = 0; i < sizeof(cutout_words) / sizeof(cutout_words[0]); i++)
		if (strstr(folded, cutout_words[i])) return 1;
	return 0;
}

/* Classify whether a material subpart is truly transparent (sgla/schi/sotr/smet)
 * and whether it belongs in the fast opaque bucket [0 .. out->opaque_count). */
static void rtm_classify_subpart_opacity(
	const struct rt_refine_skinned_input *in,
	uint16_t mat_id,
	const char *sname,
	int orig_opaque,
	int *out_is_transparent,
	int *out_dst_opaque)
{
	if (orig_opaque)
	{
		*out_is_transparent = 0;
		*out_dst_opaque = 1;
		return;
	}
	if (in->material_flags_fn)
	{
		uint32_t kind = 0u, flags = 0u;
		if (in->material_flags_fn((uint32_t)mat_id, &kind, &flags, in->material_flags_user))
		{
			/* XGPU_WORLD_RT_MATERIAL_TRANSPARENT = 4u, TWO_SIDED = 2u, ALPHA_TESTED = 1u;
			 * kind: 3=senv, 4=soso, 5=sotr, 6=schi, 7=swat, 8=sgla, 9=smet */
			if ((flags & 4u) != 0u || kind >= 5u)
			{
				*out_is_transparent = 1;
				*out_dst_opaque = 0;
				return;
			}
			*out_is_transparent = 0;
			if (((flags & 2u) != 0u && (flags & 1u) != 0u) || rtm_shader_needs_alpha_test(sname))
				*out_dst_opaque = 0;
			else
				*out_dst_opaque = 1;
			return;
		}
	}
	/* Standalone callers without material_flags_fn:
	 * - When opaque_count == 0 (real world_rt_game.c soso where not_alpha_tested == 0),
	 *   treat non-transparent soso parts as solid and promote non-cutouts to opaque.
	 * - When opaque_count > 0 (synthetic harnesses that pre-split opaque vs transparent),
	 *   preserve the caller's [opaque_count .. triangle_count) partition untouched. */
	if (in->opaque_count == 0u)
	{
		*out_is_transparent = 0;
		*out_dst_opaque = rtm_shader_needs_alpha_test(sname) ? 0 : 1;
	}
	else
	{
		*out_is_transparent = 1;
		*out_dst_opaque = 0;
	}
}

static uint32_t rtm_collect_distinct_mats(
	const uint16_t *tri_mats,
	uint32_t begin,
	uint32_t end,
	uint16_t out_mats[64])
{
	uint32_t n = 0u;
	for (uint32_t t = begin; t < end; t++)
	{
		uint16_t m = tri_mats[t];
		uint32_t k = 0u;
		for (; k < n; k++)
			if (out_mats[k] == m) break;
		if (k == n && n < 64u)
			out_mats[n++] = m;
	}
	return n;
}

const struct rt_handoff_asset_record *rt_mesh_refine_match_asset(
	const struct rt_refine_skinned_input *in,
	int *out_recipe_id)
{
	if (out_recipe_id) *out_recipe_id = RT_RECIPE_NONE;
	if (!in || !in->tri_materials || !in->triangle_count)
		return NULL;

	int is_skinned = (in->skin_words != NULL && in->node_count > 0u);

	/* 1. Exact model_tag_hash match (Wave 22A world_rt.c header metadata) */
	if (in->has_mesh_meta && in->model_tag_hash != 0u)
	{
		for (int rid = RT_RECIPE_MARINE_ARMORED; rid < RT_RECIPE_COUNT; rid++)
		{
			if (rtm_recipe_is_generic(rid) || rid == RT_RECIPE_PISTOL_R42 ||
				rid == RT_RECIPE_SNIPER_R9 || rid == RT_RECIPE_GHOST_R7) continue;
			const struct rt_refine_recipe_info *info = &g_rt_refine_recipes[rid];
			if (!info->model_tag || !info->model_tag[0]) continue;
			if (rt_mesh_refine_tag_hash(info->model_tag) != in->model_tag_hash)
				continue;
			int is_fp_wep = rtm_recipe_is_fp_weapon(rid);
			if (!is_fp_wep)
			{
				if (info->requires_skinned && !is_skinned) continue;
				if (!info->requires_skinned && is_skinned) continue;
			}
			if (out_recipe_id) *out_recipe_id = rid;
			return rt_mesh_refine_handoff_for_recipe(rid);
		}
		uint32_t acnt = rtm_handoff_asset_count();
		for (uint32_t ai = 0u; ai < acnt; ai++)
		{
			const struct rt_handoff_asset_record *ha = rtm_handoff_asset_at(ai);
			if (!ha || !rtm_recipe_is_manifest_driven((int)ha->recipe_kind)) continue;
			size_t tlen = strlen(ha->tag_path);
			if (tlen == 0u || ha->tag_path[tlen - 1u] == '/') continue;
			if (rt_mesh_refine_tag_hash(ha->tag_path) == in->model_tag_hash)
			{
				if ((ha->flags & RT_HANDOFF_ASSET_REQUIRES_SKINNED) != 0u && !is_skinned)
					continue;
				if (out_recipe_id) *out_recipe_id = (int)ha->recipe_kind;
				return ha;
			}
		}
	}

	if (!in->material_name_fn)
		return NULL;

	/* Collect distinct non-transparent materials across the ENTIRE mesh
	 * (do NOT restrict to [0 .. opaque_count), because Halo soso models have
	 * not_alpha_tested == 0 and arrive with opaque_count == 0!). */
	uint16_t mats[64], solid_mats[64];
	uint32_t nmat = rtm_collect_distinct_mats(in->tri_materials, 0u, in->triangle_count, mats);
	uint32_t nsolid = 0u;
	uint32_t opaque_in = (in->opaque_count <= in->triangle_count) ? in->opaque_count : in->triangle_count;
	for (uint32_t k = 0u; k < nmat; k++)
	{
		uint16_t m = mats[k];
		int orig_op = 0;
		for (uint32_t t = 0u; t < opaque_in; t++)
			if (in->tri_materials[t] == m) { orig_op = 1; break; }
		const char *nm = in->material_name_fn((uint32_t)m, in->material_name_user);
		int is_trans = 0, dst_op = 0;
		rtm_classify_subpart_opacity(in, m, nm, orig_op, &is_trans, &dst_op);
		if (!is_trans && nsolid < 64u)
			solid_mats[nsolid++] = m;
	}

	/* 2. Bespoke recipe shader-prefix match (specific prefixes first!) */
	for (int rid = RT_RECIPE_MARINE_ARMORED; rid < RT_RECIPE_COUNT; rid++)
	{
		if (rtm_recipe_is_generic(rid) || rid == RT_RECIPE_PISTOL_R42 ||
			rid == RT_RECIPE_SNIPER_R9 || rid == RT_RECIPE_GHOST_R7) continue;
		const struct rt_refine_recipe_info *info = &g_rt_refine_recipes[rid];
		int is_fp_wep = rtm_recipe_is_fp_weapon(rid);
		if (is_fp_wep)
		{
			/* When exact metadata is present, never match 3P world weapon pickups as FP */
			if (in->has_mesh_meta && !in->is_fp_model) continue;
			if (nsolid == 0u) continue;
		}
		else
		{
			if (info->requires_skinned && !is_skinned) continue;
			if (!info->requires_skinned && is_skinned) continue;
		}
		const uint16_t *scan_mats = is_fp_wep ? solid_mats : mats;
		uint32_t scan_cnt = is_fp_wep ? nsolid : nmat;
		for (uint32_t k = 0u; k < scan_cnt; k++)
		{
			const char *nm = in->material_name_fn((uint32_t)scan_mats[k], in->material_name_user);
			if (!nm || !nm[0]) continue;
			if (rtm_str_prefix_ci(nm, info->shader_prefix) ||
				(info->shader_prefix_alt && rtm_str_prefix_ci(nm, info->shader_prefix_alt)))
			{
				if (rtm_str_contains_ci(nm, "/effects/") || rtm_str_contains_ci(nm, "/projectiles/"))
					continue;
				if (is_fp_wep)
				{
					/* Exclude 3P low-detail LOD card shaders & pure HUD/display nodes */
					if (rtm_str_contains_ci(nm, " lod") || rtm_str_contains_ci(nm, "_card") ||
						rtm_str_contains_ci(nm, "numbers") || rtm_str_contains_ci(nm, "compass") ||
						rtm_str_contains_ci(nm, "reticle") || rtm_str_contains_ci(nm, "icons"))
						continue;
				}
				if (out_recipe_id) *out_recipe_id = rid;
				return rt_mesh_refine_handoff_for_recipe(rid);
			}
		}
	}

	/* 3. Declarative manifest assets (Ghost R7 dedicated + generic vehicles, rocks, flora, props, pickups, frag) */
	uint32_t acnt = rtm_handoff_asset_count();
	for (uint32_t ai = 0u; ai < acnt; ai++)
	{
		const struct rt_handoff_asset_record *ha = rtm_handoff_asset_at(ai);
		if (!ha || !rtm_recipe_is_manifest_driven((int)ha->recipe_kind)) continue;
		if ((ha->flags & RT_HANDOFF_ASSET_REQUIRES_SKINNED) != 0u && !is_skinned)
			continue;
		/* Topology-sensitive recipes always require the exact model tag. */
		if (rtm_str_prefix_ci(ha->asset_id,"seam-") || rtm_str_prefix_ci(ha->asset_id,"fixture-")) continue;
		if (!ha->shader_prefix[0] && !ha->shader_prefix_alt[0])
			continue;
		for (uint32_t k = 0u; k < nsolid; k++)
		{
			const char *nm = in->material_name_fn((uint32_t)solid_mats[k], in->material_name_user);
			if (!nm || !nm[0]) continue;
			if (rtm_str_contains_ci(nm, "/effects/") || rtm_str_contains_ci(nm, "/projectiles/"))
				continue;
			if ((ha->shader_prefix[0] && rtm_str_prefix_ci(nm, ha->shader_prefix)) ||
				(ha->shader_prefix_alt[0] && rtm_str_prefix_ci(nm, ha->shader_prefix_alt)))
			{
				if (out_recipe_id) *out_recipe_id = (int)ha->recipe_kind;
				return ha;
			}
		}
	}
	return NULL;
}

int rt_mesh_refine_match_recipe(const struct rt_refine_skinned_input *in)
{
	int rid = RT_RECIPE_NONE;
	(void)rt_mesh_refine_match_asset(in, &rid);
	return rid;
}

/* Classify incoming mesh into Near (0), Mid (1), Crowd (2), or -1 (keep stock Far).
 * Wave 22A: Uses exact world_rt.c lod_tier when header metadata is present (immune to
 * per-node rigid sub-mesh splitting!), and whole_model_tris / triangle_count fallback
 * for legacy .rt2 streams and standalone tests. */
static int rtm_classify_asset_tier(
	const struct rt_handoff_asset_record *ha,
	int recipe_id,
	const struct rt_refine_skinned_input *in)
{
	if (in->has_mesh_meta && in->lod_tier >= 0)
	{
		int lt = in->lod_tier;
		if (ha)
		{
			if (lt == 0 && (ha->lods[RT_REFINE_TIER_NEAR].flags & RT_HANDOFF_LOD_ENABLED) != 0u)
				return RT_REFINE_TIER_NEAR;
			if (lt <= 1 && (ha->lods[RT_REFINE_TIER_MID].flags & RT_HANDOFF_LOD_ENABLED) != 0u)
				return RT_REFINE_TIER_MID;
			if (lt <= 2 && (ha->lods[RT_REFINE_TIER_CROWD].flags & RT_HANDOFF_LOD_ENABLED) != 0u)
				return RT_REFINE_TIER_CROWD;
			if ((ha->flags & RT_HANDOFF_ASSET_FALLBACK_CROWD) != 0u)
				return RT_REFINE_TIER_CROWD;
			return -1;
		}
		if (lt <= 2) return lt;
		return -1;
	}

	uint32_t tc = (in->whole_model_tris > in->triangle_count) ? in->whole_model_tris : in->triangle_count;
	if (!ha && !rtm_recipe_is_generic(recipe_id))
		ha = rt_mesh_refine_handoff_for_recipe(recipe_id);
	if (ha)
	{
		if ((ha->lods[RT_REFINE_TIER_NEAR].flags & RT_HANDOFF_LOD_ENABLED) != 0u &&
			tc >= ha->lods[RT_REFINE_TIER_NEAR].stock_min_tris)
			return RT_REFINE_TIER_NEAR;
		if ((ha->lods[RT_REFINE_TIER_MID].flags & RT_HANDOFF_LOD_ENABLED) != 0u &&
			tc >= ha->lods[RT_REFINE_TIER_MID].stock_min_tris)
			return RT_REFINE_TIER_MID;
		if ((ha->lods[RT_REFINE_TIER_CROWD].flags & RT_HANDOFF_LOD_ENABLED) != 0u &&
			tc >= ha->lods[RT_REFINE_TIER_CROWD].stock_min_tris)
			return RT_REFINE_TIER_CROWD;
		if ((ha->flags & RT_HANDOFF_ASSET_FALLBACK_CROWD) != 0u)
			return RT_REFINE_TIER_CROWD;
		return -1;
	}
	switch (recipe_id)
	{
	case RT_RECIPE_MARINE_ARMORED:
		if (tc >= 1250u) return RT_REFINE_TIER_NEAR;
		if (tc >= 950u)  return RT_REFINE_TIER_MID;
		if (tc >= 550u)  return RT_REFINE_TIER_CROWD;
		return -1;
	case RT_RECIPE_MARINE_FIELD:
		if (tc >= 850u) return RT_REFINE_TIER_NEAR;
		if (tc >= 650u) return RT_REFINE_TIER_MID;
		if (tc >= 420u) return RT_REFINE_TIER_CROWD;
		return -1;
	case RT_RECIPE_CREWMAN:
		if (tc >= 800u) return RT_REFINE_TIER_NEAR;
		if (tc >= 550u) return RT_REFINE_TIER_MID;
		return RT_REFINE_TIER_CROWD;
	case RT_RECIPE_PILOT:
		if (tc >= 1500u) return RT_REFINE_TIER_NEAR;
		if (tc >= 900u)  return RT_REFINE_TIER_MID;
		return RT_REFINE_TIER_CROWD;
	case RT_RECIPE_JACKAL:
		if (tc >= 1800u) return RT_REFINE_TIER_NEAR;
		if (tc >= 1200u) return RT_REFINE_TIER_MID;
		if (tc >= 700u)  return RT_REFINE_TIER_CROWD;
		return -1;
	case RT_RECIPE_ELITE:
		/* Standard Elite Near (1,670 tris across all 8 permutations); Mid/Crowd stay retail. */
		if (in && in->node_count == 26u && tc >= 1500u)
			return RT_REFINE_TIER_NEAR;
		return -1;
	case RT_RECIPE_GRUNT:
		/* Standard/shellback Grunt Near (1,608-1,708 tris); Mid/Crowd stay retail. */
		if (in && in->node_count == 17u && tc >= 1500u)
			return RT_REFINE_TIER_NEAR;
		return -1;
	case RT_RECIPE_WARTHOG:
		if (tc >= 2200u) return RT_REFINE_TIER_NEAR;
		if (tc >= 1100u) return RT_REFINE_TIER_MID;
		return RT_REFINE_TIER_CROWD;
	case RT_RECIPE_PELICAN:
		if (tc >= 2600u) return RT_REFINE_TIER_NEAR;
		if (tc >= 250u)  return RT_REFINE_TIER_MID;
		return RT_REFINE_TIER_CROWD;
	case RT_RECIPE_FP_SNIPER:
		if (tc >= 1500u) return RT_REFINE_TIER_NEAR;
		if (tc >= 80u)   return RT_REFINE_TIER_MID;
		return RT_REFINE_TIER_CROWD;
	case RT_RECIPE_FP_PLASMA_RIFLE:
		if (tc >= 1200u) return RT_REFINE_TIER_NEAR;
		if (tc >= 400u)  return RT_REFINE_TIER_MID;
		return RT_REFINE_TIER_CROWD;
	case RT_RECIPE_FP_PLASMA_PISTOL:
		if (tc >= 850u)  return RT_REFINE_TIER_NEAR;
		if (tc >= 120u)  return RT_REFINE_TIER_MID;
		return RT_REFINE_TIER_CROWD;
	case RT_RECIPE_FP_NEEDLER:
		if (tc >= 1100u) return RT_REFINE_TIER_NEAR;
		if (tc >= 400u)  return RT_REFINE_TIER_MID;
		return RT_REFINE_TIER_CROWD;
	case RT_RECIPE_FP_ASSAULT_RIFLE:
		if (tc >= 1200u) return RT_REFINE_TIER_NEAR;
		if (tc >= 80u)   return RT_REFINE_TIER_MID;
		return RT_REFINE_TIER_CROWD;
	case RT_RECIPE_FP_PISTOL:
		if (tc >= 700u)  return RT_REFINE_TIER_NEAR;
		if (tc >= 100u)  return RT_REFINE_TIER_MID;
		return RT_REFINE_TIER_CROWD;
	case RT_RECIPE_FP_SHOTGUN:
		if (tc >= 700u)  return RT_REFINE_TIER_NEAR;
		if (tc >= 110u)  return RT_REFINE_TIER_MID;
		return RT_REFINE_TIER_CROWD;
	case RT_RECIPE_FP_ROCKET_LAUNCHER:
		if (tc >= 900u)  return RT_REFINE_TIER_NEAR;
		if (tc >= 100u)  return RT_REFINE_TIER_MID;
		return RT_REFINE_TIER_CROWD;
	case RT_RECIPE_FP_CYBORG_HANDS:
		if (tc >= 1200u) return RT_REFINE_TIER_NEAR;
		if (tc >= 600u)  return RT_REFINE_TIER_MID;
		return RT_REFINE_TIER_CROWD;
	default:
		return RT_REFINE_TIER_NEAR;
	}
}

struct rtm_subpart_entry
{
	uint16_t mat_id;
	uint32_t tb;
	uint32_t te;
	int      orig_opaque;
	int      is_transparent;
	int      dst_opaque;
};

/* ---------- Native FP Pistol R42 (v42) & FP Sniper R9 (v9) Rigid-Node Providers ---------- */

#if defined(HALO_VULKAN) || defined(RT_FP_RECIPES_LINKED)

struct rtm_fp_node_fp
{
	int      node_index;
	uint16_t part_id;
	uint32_t tri_count;
	uint8_t  canon_uv_sha256[32];
};

/* Exact retail bloodgulch.map per-node 3-corner-sorted UV SHA-256 fingerprints
 * (winding- & strip-parity-invariant, matching world_rt.c per-node rigid split). */
static const struct rtm_fp_node_fp k_pistol_r42_node_fps[] = {
	/* Part 0: weapons/pistol/fp/shaders/silver (total 1156 tris across nodes 0,1,2,3,4,6) */
	{ 0, 0u,  766u, { 0x09,0x05,0x7e,0x41,0xa9,0x9f,0x23,0x6f,0xab,0x0c,0xc7,0x32,0x6f,0x67,0xef,0xab,
	                  0x2c,0xbd,0x22,0x7e,0x33,0xdc,0xf2,0xc8,0x2e,0xa3,0x6d,0x95,0xd7,0x24,0xf1,0x73 } },
	{ 1, 0u,   30u, { 0x5d,0xfe,0x7c,0x3e,0x1d,0x8f,0xe3,0xb3,0xf3,0xee,0xbc,0x58,0x32,0xca,0x45,0x68,
	                  0xdd,0x5e,0x8c,0xed,0xaa,0x0e,0x41,0x7c,0x5a,0xaf,0xf7,0x76,0x96,0x07,0xb0,0x48 } },
	{ 2, 0u,  272u, { 0x55,0x1f,0x4b,0xd1,0x6a,0x9e,0x3e,0xa0,0xee,0xed,0x54,0xa0,0xed,0xb2,0xa8,0x30,
	                  0xc1,0xf4,0x5b,0x4f,0x6f,0x08,0x9c,0xda,0xd5,0xfc,0xe8,0xd0,0xdd,0xa7,0x65,0x36 } },
	{ 3, 0u,   30u, { 0xe4,0x6d,0xe5,0x63,0x06,0xf1,0x8f,0x75,0xb3,0x83,0x7c,0x75,0x82,0x85,0xf3,0x02,
	                  0xf3,0x0e,0x97,0x5c,0x1d,0xf5,0x44,0xef,0x06,0x67,0xd2,0x09,0x4e,0x87,0x2b,0x1c } },
	{ 4, 0u,   42u, { 0x0a,0xe1,0x9a,0x70,0x02,0x31,0xa8,0x7d,0xd3,0x91,0xaa,0x2b,0x51,0x53,0x08,0x48,
	                  0x74,0x15,0x93,0x62,0xda,0x6b,0x45,0x85,0xa8,0xc9,0x03,0x54,0x64,0xa8,0x64,0x96 } },
	{ 6, 0u,   16u, { 0x89,0x94,0x71,0xf4,0xf5,0xe2,0x53,0x3d,0x7b,0xf9,0x72,0x2b,0x01,0x5a,0xe0,0xbd,
	                  0x0e,0xfb,0xf6,0x08,0x48,0x5d,0x9a,0x4f,0x59,0xd1,0xb7,0x8d,0xc2,0x65,0x2f,0x17 } },
	/* Part 1: weapons/pistol/fp/shaders/black (total 276 tris across nodes 0,1,2) */
	{ 0, 1u,   98u, { 0x03,0x7f,0x8f,0x56,0xa9,0xdc,0xcf,0x8a,0x70,0x70,0x1d,0xd9,0x53,0x02,0x64,0x46,
	                  0xc1,0x9f,0x3b,0xbd,0x05,0x19,0x5d,0x01,0x20,0x86,0x52,0xbb,0xbe,0x1f,0xd1,0x7b } },
	{ 1, 1u,   82u, { 0x65,0xa2,0x7b,0x59,0x47,0xff,0x0d,0x9f,0x1a,0x9a,0x5b,0x09,0x69,0x43,0x63,0x30,
	                  0x09,0x01,0xa5,0x6d,0x08,0x03,0xe0,0x38,0x84,0xc2,0x6a,0xd9,0x01,0xdb,0x9c,0xd3 } },
	{ 2, 1u,   96u, { 0xa1,0x29,0xde,0x4a,0x48,0x3f,0xa8,0xd3,0xec,0xf9,0xbf,0x99,0x49,0x9c,0x08,0x28,
	                  0xe7,0x12,0xee,0xed,0x84,0x7c,0x3d,0x84,0x95,0x3a,0xde,0x87,0x7d,0x7f,0x81,0x34 } }
};

static const struct rtm_fp_node_fp k_sniper_r9_node_fps[] = {
	/* Part 0: weapons/sniper rifle/shaders/sniper rifle metal (total 1965 tris across nodes 0..3) */
	{ 0, 0u, 1644u, { 0x68,0xdb,0xc3,0x95,0x57,0x15,0x98,0x0e,0xff,0xbe,0xf5,0xe0,0xb3,0x0f,0x00,0xac,
	                  0xf6,0x01,0x36,0xff,0x2d,0xf9,0xac,0xd0,0xf1,0xd4,0xeb,0x7a,0xcd,0x38,0x52,0x59 } },
	{ 1, 0u,   89u, { 0x55,0x47,0x69,0xd5,0x39,0xfc,0x57,0x0a,0xaf,0x31,0x98,0x44,0x06,0x75,0xc6,0xf3,
	                  0xb3,0x6d,0xed,0x05,0xcf,0x34,0xf2,0x14,0x69,0x9a,0x48,0xcf,0x04,0x50,0x0b,0x94 } },
	{ 2, 0u,   86u, { 0xb6,0x40,0xb9,0x67,0x93,0x8a,0xa4,0x70,0xdd,0xed,0xf4,0x30,0x7d,0x6d,0xe7,0x51,
	                  0x66,0x23,0x2b,0xff,0x75,0x91,0x45,0xd9,0x99,0x8d,0x3e,0x1b,0x6f,0x4b,0x50,0x9c } },
	{ 3, 0u,  146u, { 0x92,0x07,0xd6,0xba,0x6f,0x4e,0x20,0x10,0x49,0x6e,0xbe,0x4a,0xb5,0xe3,0x26,0xc1,
	                  0x35,0xf5,0x12,0xc7,0x12,0xb8,0xb6,0x23,0x7c,0x0a,0xb9,0x4d,0x0d,0xf8,0x83,0x44 } },
	/* Part 1 (retail part 2): weapons/sniper rifle/shaders/sniper rifle grip (total 249 tris across nodes 0..1) */
	{ 0, 1u,  182u, { 0x9d,0xd1,0xb1,0x66,0xbe,0xba,0xbe,0xed,0xad,0xc9,0x4f,0x1a,0xcc,0x76,0xf3,0x51,
	                  0x42,0x0e,0xe8,0xa0,0xa5,0x6b,0x72,0x40,0xd9,0x56,0xf2,0x0e,0x59,0x3a,0x75,0x7c } },
	{ 1, 1u,   67u, { 0xaf,0x06,0xe7,0x0b,0x4a,0x94,0x00,0x75,0xda,0x0d,0x7a,0xca,0x74,0xcc,0x25,0x35,
	                  0xf6,0x79,0x53,0x34,0x7d,0x19,0x97,0x2a,0x8c,0x56,0x0a,0x47,0xb8,0x99,0x1f,0x31 } }
};

/* Exact retail whole-part canonical UV SHA-256 digests (from retail.json) */
static const uint8_t k_pistol_whole_uv_sha256[2][32] = {
	{ 0x38,0x43,0x46,0x09,0x32,0x5e,0x29,0x4c,0x53,0x3a,0xd8,0x7e,0x72,0xed,0x0c,0x9e,
	  0x50,0x4d,0x69,0xd9,0x2f,0x58,0xd8,0x0d,0xc7,0xb6,0x18,0xd5,0x8d,0x42,0xf7,0x23 },
	{ 0x5a,0xb4,0x14,0xcb,0x51,0x66,0x00,0x3b,0x48,0x5d,0x7d,0xd1,0x2b,0x0c,0x41,0x5f,
	  0x8b,0xf6,0x27,0x5f,0xb2,0x62,0x5c,0x56,0x84,0x0f,0x01,0x84,0x85,0x80,0x8b,0x46 }
};

static const uint8_t k_sniper_whole_uv_sha256[2][32] = {
	{ 0xfe,0x44,0x8f,0xe1,0x37,0x19,0xfd,0xeb,0x42,0x72,0xa3,0x53,0xf0,0x2f,0x6c,0x31,
	  0x97,0x73,0xd0,0xb0,0x48,0xfb,0xcd,0x83,0x57,0x24,0x30,0x7e,0xe2,0x1c,0x8b,0x73 },
	{ 0xcf,0xc2,0xff,0xdf,0xb9,0x5c,0xce,0xc0,0x41,0xac,0x3c,0xb8,0x0e,0x52,0x10,0xc6,
	  0x8f,0x04,0xf2,0x90,0x8d,0x60,0x7f,0x2e,0xa7,0xdf,0x27,0x9c,0x87,0xb1,0xce,0x3b }
};

/* Exact retail runtime_default_inverse_matrix (3x4 row-major: [fwd, left, up, pos])
 * mapping bind-space WU -> node-local WU matching world_rt_game.c:2514-2517. */
static const float k_pistol_node_inv[7][3][4] = {
	/* 0: frame gun */
	{ {  1.0000000f,  0.0000000f,  0.0000000f,  0.0007260f },
	  {  0.0000000f,  1.0000000f,  0.0000000f,  0.0000000f },
	  {  0.0000000f,  0.0000000f,  1.0000000f,  0.0012760f } },
	/* 1: frame magazine */
	{ {  0.9832549f,  0.0000000f, -0.1822355f,  0.0004820f },
	  {  0.0000000f,  1.0000000f,  0.0000000f,  0.0000000f },
	  {  0.1822355f,  0.0000000f,  0.9832549f,  0.0013870f } },
	/* 2: frame slide */
	{ {  1.0000000f,  0.0000000f,  0.0000000f,  0.0143750f },
	  {  0.0000000f,  1.0000000f,  0.0000000f,  0.0000000f },
	  {  0.0000000f,  0.0000000f,  1.0000000f, -0.0273130f } },
	/* 3: frame slide_release */
	{ { -1.0000000f,  0.0000000f,  0.0000000f,  0.0036610f },
	  {  0.0000000f,  0.0000000f,  1.0000000f, -0.0165910f },
	  {  0.0000000f,  1.0000000f,  0.0000000f, -0.0054210f } },
	/* 4: frame trigger */
	{ {  1.0000000f,  0.0000000f,  0.0000000f, -0.0166750f },
	  {  0.0000000f,  1.0000000f,  0.0000000f,  0.0028750f },
	  {  0.0000000f,  0.0000000f,  1.0000000f, -0.0131560f } },
	/* 5: frame bullet (never replaced; stays retail) */
	{ {  0.0000000f, -1.0000000f,  0.0000000f,  0.0000000f },
	  {  0.0000000f,  0.0000000f,  1.0000000f, -0.0287640f },
	  { -1.0000000f,  0.0000000f,  0.0000000f,  0.0158010f } },
	/* 6: frame chamber_button */
	{ {  1.0000000f,  0.0000000f,  0.0000000f,  0.0284120f },
	  {  0.0000000f,  1.0000000f,  0.0000000f,  0.0000000f },
	  {  0.0000000f,  0.0000000f,  1.0000000f, -0.0258070f } }
};

static const float k_sniper_node_inv[4][3][4] = {
	/* 0: frame gun */
	{ { 1.0f, 0.0f, 0.0f, -0.0557400f },
	  { 0.0f, 1.0f, 0.0f,  0.0000000f },
	  { 0.0f, 0.0f, 1.0f, -0.0372400f } },
	/* 1: frame magazine */
	{ { 1.0f, 0.0f, 0.0f, -0.0636860f },
	  { 0.0f, 1.0f, 0.0f,  0.0000000f },
	  { 0.0f, 0.0f, 1.0f,  0.0151260f } },
	/* 2: frame ophandle */
	{ { 1.0f, 0.0f, 0.0f, -0.0345240f },
	  { 0.0f, 1.0f, 0.0f, -0.0128580f },
	  { 0.0f, 0.0f, 1.0f, -0.0423020f } },
	/* 3: frame bullet */
	{ { 1.0f, 0.0f, 0.0f, -0.0612270f },
	  { 0.0f, 1.0f, 0.0f,  0.0000000f },
	  { 0.0f, 0.0f, 1.0f, -0.0262140f } }
};

#define RTM_FP_MAX_NODES 7

enum
{
	RTM_FP_SOURCE_AUTO   = 0, /* default: study ONLY when HALO_HANDOFF_STUDY_DIR explicitly set, else retail_procedural */
	RTM_FP_SOURCE_RETAIL = 1, /* force native retail_procedural from collected .map buffers */
	RTM_FP_SOURCE_STUDY  = 2  /* force study_oracle (fail cleanly to stock retail if missing) */
};

struct rtm_fp_retail_part_accum
{
	uint32_t  node_mask;
	float    *pos;
	float    *nrm;
	float    *uv;
	uint16_t *nodes2;
	float    *weights2;
	uint32_t *tris;
	uint32_t  vcount;
	uint32_t  tcount;
	uint32_t  vcap;
	uint32_t  tcap;
	uint16_t  material_id;
};

struct rtm_fp_node_slot
{
	int                                   seen;
	int                                   upgraded;
	int                                   node_index;
	uint32_t                              mesh_id;
	int                                   recipe_id;
	int                                   quality;
	uint32_t                              old_tris;
	const struct rt_handoff_asset_record *ha;
	int                                   part_present[2];
	uint16_t                              part_mat_id[2];
	int                                   part_opaque[2];
	struct rtm_subpart_d                 *extra_subparts;
	uint32_t                              extra_count;
};

struct rtm_fp_weapon_cache
{
	int                             built;
	int                             ok;
	int                             charts_verified;
	uint32_t                        atlas_wait_frames;
	int                             quality;
	int                             used_study;
	struct rt_refine_mesh           mesh;
	struct rt_recipe_surface_meta   meta;
	struct rtm_fp_retail_part_accum parts[2];
	struct rtm_fp_node_slot         slots[RTM_FP_MAX_NODES];
};

static rt_fp_refined_atlas_fn g_fp_refined_atlas_fn = NULL;

void rt_mesh_refine_set_fp_refined_atlas_fn(rt_fp_refined_atlas_fn fn)
{
	g_fp_refined_atlas_fn = fn;
}

static struct
{
	struct rtm_fp_weapon_cache  pistol;
	struct rt_pistol_r42_result pistol_res;
	struct rtm_fp_weapon_cache  sniper;
	struct rt_sniper_r9_result  sniper_res;
} g_fp_cache;

static void rtm_fp_retail_part_free(struct rtm_fp_retail_part_accum *pa)
{
	if (!pa) return;
	free(pa->pos);
	free(pa->nrm);
	free(pa->uv);
	free(pa->nodes2);
	free(pa->weights2);
	free(pa->tris);
	memset(pa, 0, sizeof(*pa));
}

static void rtm_fp_slot_free(struct rtm_fp_node_slot *sl)
{
	if (!sl) return;
	for (uint32_t i = 0u; i < sl->extra_count; i++)
		rtm_subpart_free(&sl->extra_subparts[i]);
	free(sl->extra_subparts);
	memset(sl, 0, sizeof(*sl));
}

static void rtm_fp_weapon_cache_free(struct rtm_fp_weapon_cache *wc)
{
	if (!wc) return;
	rt_refine_mesh_free(&wc->mesh);
	rt_recipe_surface_meta_free(&wc->meta);
	rtm_fp_retail_part_free(&wc->parts[0]);
	rtm_fp_retail_part_free(&wc->parts[1]);
	for (int i = 0; i < RTM_FP_MAX_NODES; i++)
		rtm_fp_slot_free(&wc->slots[i]);
	memset(wc, 0, sizeof(*wc));
}

static void rtm_fp_cache_reset(void)
{
	rtm_fp_weapon_cache_free(&g_fp_cache.pistol);
	rtm_fp_weapon_cache_free(&g_fp_cache.sniper);
	memset(&g_fp_cache, 0, sizeof(g_fp_cache));
}

static int rtm_fp_selected_quality(const struct rt_handoff_asset_record *ha)
{
	const char *env = getenv("HALO_FP_WEAPON_QUALITY");
	if (env && env[0])
	{
		if (rtm_str_contains_ci(env, "compact"))
			return RT_RECIPE_QUALITY_COMPACT;
		return RT_RECIPE_QUALITY_NEAR;
	}
	if (ha && ha->quality_policy == RT_HANDOFF_QUALITY_FIXED_COMPACT)
		return RT_RECIPE_QUALITY_COMPACT;
	return RT_RECIPE_QUALITY_NEAR;
}

static int rtm_fp_source_mode(void)
{
	const char *env = getenv("HALO_FP_SOURCE");
	if (env && env[0])
	{
		if (rtm_str_contains_ci(env, "retail"))
			return RTM_FP_SOURCE_RETAIL;
		if (rtm_str_contains_ci(env, "study"))
			return RTM_FP_SOURCE_STUDY;
	}
	return RTM_FP_SOURCE_AUTO;
}

static int rtm_fp_dir_has_meshes(const char *dir)
{
	char p0[512], p1[512];
	FILE *f0, *f1;
	if (!dir || !dir[0]) return 0;
	snprintf(p0, sizeof(p0), "%s/0.mesh", dir);
	snprintf(p1, sizeof(p1), "%s/1.mesh", dir);
	f0 = fopen(p0, "rb");
	if (!f0) return 0;
	fclose(f0);
	f1 = fopen(p1, "rb");
	if (!f1) return 0;
	fclose(f1);
	return 1;
}

/* Study meshes are explicit developer oracle references ONLY.
 * Default clean-install behavior (HALO_HANDOFF_STUDY_DIR unset, HALO_FP_SOURCE=auto)
 * returns 0 so the native C11 retail-only builder runs 100% from retail .map buffers.
 * Never silently pick up sibling checkouts or HOME installations unless explicitly
 * opted in via HALO_HANDOFF_STUDY_DIR, HALO_FP_ALLOW_STUDY_CACHE=1, or HALO_FP_SOURCE=study. */
static int rtm_fp_find_study_dir(int is_pistol, int quality, char *out_dir, size_t cap)
{
	const char *qname = (quality == RT_RECIPE_QUALITY_COMPACT) ? "compact" : "near";
	const char *sub_ar = is_pistol ? "pistol-r25/opt42" : "sniper-study/opt";
	const char *sub_ho = is_pistol ? "pistol-r42" : "sniper-r9";
	int mode = rtm_fp_source_mode();
	const char *env_dir = getenv("HALO_HANDOFF_STUDY_DIR");
	const char *allow_cache = getenv("HALO_FP_ALLOW_STUDY_CACHE");
	int allow_fallback_dirs = (mode == RTM_FP_SOURCE_STUDY) ||
		(allow_cache && strcmp(allow_cache, "1") == 0);

	out_dir[0] = '\0';
	if (mode == RTM_FP_SOURCE_RETAIL)
		return 0;

	if (env_dir && env_dir[0])
	{
		snprintf(out_dir, cap, "%s/%s/%s", env_dir, sub_ar, qname);
		if (rtm_fp_dir_has_meshes(out_dir)) return 1;
		snprintf(out_dir, cap, "%s/%s/%s", env_dir, sub_ho, qname);
		if (rtm_fp_dir_has_meshes(out_dir)) return 1;
		snprintf(out_dir, cap, "%s/%s", env_dir, qname);
		if (rtm_fp_dir_has_meshes(out_dir)) return 1;
		snprintf(out_dir, cap, "%s", env_dir);
		if (rtm_fp_dir_has_meshes(out_dir)) return 1;
	}

	if (!allow_fallback_dirs)
	{
		out_dir[0] = '\0';
		return 0;
	}

	const char *data_root = getenv("HALO_DATA_ROOT");
	const char *home = getenv("HOME");
	if (data_root && data_root[0])
	{
		snprintf(out_dir, cap, "%s/handoff/%s/%s", data_root, sub_ho, qname);
		if (rtm_fp_dir_has_meshes(out_dir)) return 1;
	}
	static const char *const k_roots[] = {
		"build/ar-study/v2",
		"assets/handoff",
		"share/openh1/handoff",
		"../share/openh1/handoff"
	};
	for (size_t i = 0; i < sizeof(k_roots) / sizeof(k_roots[0]); i++)
	{
		snprintf(out_dir, cap, "%s/%s/%s", k_roots[i], sub_ar, qname);
		if (rtm_fp_dir_has_meshes(out_dir)) return 1;
		snprintf(out_dir, cap, "%s/%s/%s", k_roots[i], sub_ho, qname);
		if (rtm_fp_dir_has_meshes(out_dir)) return 1;
	}
	if (home && home[0])
	{
		snprintf(out_dir, cap, "%s/Applications/OpenH1-Beta2/handoff/%s/%s", home, sub_ho, qname);
		if (rtm_fp_dir_has_meshes(out_dir)) return 1;
		snprintf(out_dir, cap, "%s/dev/goath1/build/ar-study/v2/%s/%s", home, sub_ar, qname);
		if (rtm_fp_dir_has_meshes(out_dir)) return 1;
	}
	out_dir[0] = '\0';
	return 0;
}

static int rtm_fp_verify_subpart_sha(
	const struct rtm_subpart_d *sp,
	const struct rtm_fp_node_fp *table,
	size_t table_len,
	int node_index,
	uint16_t part_id)
{
	const struct rtm_fp_node_fp *exp = NULL;
	for (size_t i = 0; i < table_len; i++)
	{
		if (table[i].node_index == node_index && table[i].part_id == part_id)
		{
			exp = &table[i];
			break;
		}
	}
	if (!exp || sp->tcount != exp->tri_count || sp->vcount == 0u)
		return 0;

	struct rt_sha256_ctx sha;
	rt_sha256_init(&sha);
	for (uint32_t fi = 0u; fi < sp->tcount; fi++)
	{
		float pts[3][2];
		for (int c = 0; c < 3; c++)
		{
			uint32_t vi = sp->tris[fi * 3u + (uint32_t)c];
			float uu = (vi < sp->vcount) ? (float)sp->verts[vi].uv[0] : 0.0f;
			float vv = (vi < sp->vcount) ? (float)sp->verts[vi].uv[1] : 0.0f;
			pts[c][0] = rtm_recover_xbox_snorm16_uv(uu) * 512.0f;
			pts[c][1] = rtm_recover_xbox_snorm16_uv(vv) * 512.0f;
		}
		/* Sort all 3 corners lexicographically by (u, v) for full permutation invariance */
		for (int a = 0; a < 2; a++)
		{
			for (int b = a + 1; b < 3; b++)
			{
				if (pts[b][0] < pts[a][0] || (pts[b][0] == pts[a][0] && pts[b][1] < pts[a][1]))
				{
					float tu = pts[a][0], tv = pts[a][1];
					pts[a][0] = pts[b][0]; pts[a][1] = pts[b][1];
					pts[b][0] = tu;        pts[b][1] = tv;
				}
			}
		}
		rt_sha256_update(&sha, pts, sizeof(pts));
	}
	uint8_t digest[32];
	rt_sha256_final(&sha, digest);
	return memcmp(digest, exp->canon_uv_sha256, 32u) == 0 ? 1 : 0;
}

static void rtm_fp_xform_vec(const float m[3][4], const float v[3], int is_point, float out[3])
{
	float x = m[0][0] * v[0] + m[0][1] * v[1] + m[0][2] * v[2] + (is_point ? m[0][3] : 0.0f);
	float y = m[1][0] * v[0] + m[1][1] * v[1] + m[1][2] * v[2] + (is_point ? m[1][3] : 0.0f);
	float z = m[2][0] * v[0] + m[2][1] * v[1] + m[2][2] * v[2] + (is_point ? m[2][3] : 0.0f);
	if (!is_point)
	{
		float len = sqrtf(x * x + y * y + z * z);
		if (len > 1e-7f) { x /= len; y /= len; z /= len; }
	}
	out[0] = x; out[1] = y; out[2] = z;
}

/* Exact orthonormal rigid inverse of m (bind -> node-local): maps node-local -> bind space
 * via R^T * (p - t) for points and R^T * n (renormalized) for unit vectors. */
static void rtm_fp_unxform_vec(const float m[3][4], const float v[3], int is_point, float out[3])
{
	float vx = is_point ? (v[0] - m[0][3]) : v[0];
	float vy = is_point ? (v[1] - m[1][3]) : v[1];
	float vz = is_point ? (v[2] - m[2][3]) : v[2];
	float x = m[0][0] * vx + m[1][0] * vy + m[2][0] * vz;
	float y = m[0][1] * vx + m[1][1] * vy + m[2][1] * vz;
	float z = m[0][2] * vx + m[1][2] * vy + m[2][2] * vz;
	if (!is_point)
	{
		float len = sqrtf(x * x + y * y + z * z);
		if (len > 1e-7f) { x /= len; y /= len; z /= len; }
	}
	out[0] = x; out[1] = y; out[2] = z;
}

static int rtm_fp_retail_part_append_node(
	struct rtm_fp_retail_part_accum *pa,
	const struct rtm_subpart_d *sp,
	int node_index,
	uint16_t runtime_mat_id,
	const float inv_mat[3][4])
{
	if (!pa || !sp || node_index < 0 || node_index >= RTM_FP_MAX_NODES)
		return 0;
	if ((pa->node_mask & (1u << (uint32_t)node_index)) != 0u)
		return 1;

	uint32_t need_v = pa->vcount + sp->vcount;
	uint32_t need_t = pa->tcount + sp->tcount;
	if (need_v > pa->vcap)
	{
		uint32_t ncap = pa->vcap ? pa->vcap * 2u : 256u;
		while (ncap < need_v) ncap *= 2u;
		float *npos = (float *)realloc(pa->pos, (size_t)ncap * 3u * sizeof(float));
		float *nnrm = (float *)realloc(pa->nrm, (size_t)ncap * 3u * sizeof(float));
		float *nuv  = (float *)realloc(pa->uv, (size_t)ncap * 2u * sizeof(float));
		uint16_t *nnd = (uint16_t *)realloc(pa->nodes2, (size_t)ncap * 2u * sizeof(uint16_t));
		float *nwt  = (float *)realloc(pa->weights2, (size_t)ncap * 2u * sizeof(float));
		if (npos) pa->pos = npos;
		if (nnrm) pa->nrm = nnrm;
		if (nuv)  pa->uv = nuv;
		if (nnd)  pa->nodes2 = nnd;
		if (nwt)  pa->weights2 = nwt;
		if (!npos || !nnrm || !nuv || !nnd || !nwt)
			return 0;
		pa->vcap = ncap;
	}
	if (need_t > pa->tcap)
	{
		uint32_t ncap = pa->tcap ? pa->tcap * 2u : 256u;
		while (ncap < need_t) ncap *= 2u;
		uint32_t *ntris = (uint32_t *)realloc(pa->tris, (size_t)ncap * 3u * sizeof(uint32_t));
		if (!ntris)
			return 0;
		pa->tris = ntris;
		pa->tcap = ncap;
	}

	uint32_t vbase = pa->vcount;
	uint32_t tbase = pa->tcount;
	for (uint32_t i = 0u; i < sp->vcount; i++)
	{
		float lp[3] = { (float)sp->verts[i].p[0], (float)sp->verts[i].p[1], (float)sp->verts[i].p[2] };
		float ln[3] = { (float)sp->verts[i].n[0], (float)sp->verts[i].n[1], (float)sp->verts[i].n[2] };
		uint32_t dst_v = vbase + i;
		rtm_fp_unxform_vec(inv_mat, lp, 1, pa->pos + 3u * dst_v);
		rtm_fp_unxform_vec(inv_mat, ln, 0, pa->nrm + 3u * dst_v);
		pa->uv[2u * dst_v + 0u] = (float)sp->verts[i].uv[0];
		pa->uv[2u * dst_v + 1u] = (float)sp->verts[i].uv[1];
		pa->nodes2[2u * dst_v + 0u] = (uint16_t)node_index;
		pa->nodes2[2u * dst_v + 1u] = 0u;
		pa->weights2[2u * dst_v + 0u] = 1.0f;
		pa->weights2[2u * dst_v + 1u] = 0.0f;
	}
	for (uint32_t t = 0u; t < sp->tcount; t++)
	{
		uint32_t dst_t = tbase + t;
		pa->tris[3u * dst_t + 0u] = vbase + sp->tris[3u * t + 0u];
		pa->tris[3u * dst_t + 1u] = vbase + sp->tris[3u * t + 1u];
		pa->tris[3u * dst_t + 2u] = vbase + sp->tris[3u * t + 2u];
	}
	pa->vcount = need_v;
	pa->tcount = need_t;
	if (pa->material_id == 0u)
		pa->material_id = runtime_mat_id;
	pa->node_mask |= (1u << (uint32_t)node_index);
	return 1;
}

static int rtm_fp_retail_parts_complete(const struct rtm_fp_weapon_cache *wc, int is_pistol)
{
	if (is_pistol)
	{
		/* Part 0: nodes 0,1,2,3,4,6 (0x5F); Part 1: nodes 0,1,2 (0x07). */
		return ((wc->parts[0].node_mask & 0x5Fu) == 0x5Fu &&
		        (wc->parts[1].node_mask & 0x07u) == 0x07u &&
		        wc->parts[0].vcount == RT_RECIPE_PISTOL_R42_RETAIL_PART0_VERTS &&
		        wc->parts[0].tcount == RT_RECIPE_PISTOL_R42_RETAIL_PART0_TRIS &&
		        wc->parts[1].vcount == RT_RECIPE_PISTOL_R42_RETAIL_PART1_VERTS &&
		        wc->parts[1].tcount == RT_RECIPE_PISTOL_R42_RETAIL_PART1_TRIS) ? 1 : 0;
	}
	/* Sniper Part 0: nodes 0,1,2,3 (0x0F); Part 1 (retail part 2): nodes 0,1 (0x03). */
	return ((wc->parts[0].node_mask & 0x0Fu) == 0x0Fu &&
	        (wc->parts[1].node_mask & 0x03u) == 0x03u &&
	        wc->parts[0].tcount == RT_RECIPE_SNIPER_R9_RETAIL_PART0_TRIS &&
	        wc->parts[1].tcount == RT_RECIPE_SNIPER_R9_RETAIL_PART2_TRIS) ? 1 : 0;
}

/* Strictly verify that every triangle in an authored FP weapon cache has valid
 * chart/zone metadata and all 3 vertices' meta->bake_uv lie inside the chart's
 * 8-texel inset in 2048x2048 atlas space. Never trusts weapon name or recipe ID alone. */
static int rtm_fp_verify_charts(
	int is_pistol,
	const struct rt_refine_mesh *mesh,
	const struct rt_recipe_surface_meta *meta)
{
	uint32_t i, t;

	if (!mesh || !meta || !mesh->vcount || !mesh->tcount || !mesh->tris ||
		!meta->bake_uv || !meta->part_id || !meta->chart_id || !meta->rigid_node ||
		meta->vcount != mesh->vcount || meta->tcount != mesh->tcount)
		return 0;

	for (i = 0u; i < mesh->vcount; i++)
	{
		float u = meta->bake_uv[2u * i + 0u];
		float v = meta->bake_uv[2u * i + 1u];
		if (!isfinite(u) || !isfinite(v) || u < 0.0f || u > 1.0f || v < 0.0f || v > 1.0f)
			return 0;
	}

	for (t = 0u; t < mesh->tcount; t++)
	{
		double x0, y0, x1, y1;
		int k;

		if (is_pistol)
		{
			const struct rt_pistol_r42_atlas_chart *c =
				rt_recipe_pistol_r42_find_chart(meta->part_id[t], meta->chart_id[t]);
			if (!c)
				return 0;
			x0 = (double)c->xywh[0] + 7.95;
			y0 = (double)c->xywh[1] + 7.95;
			x1 = (double)(c->xywh[0] + c->xywh[2]) - 7.95;
			y1 = (double)(c->xywh[1] + c->xywh[3]) - 7.95;
		}
		else
		{
			const struct rt_sniper_r9_atlas_zone *z =
				rt_recipe_sniper_r9_find_zone(meta->chart_id[t]);
			if (!z || z->part_id != meta->part_id[t])
				return 0;
			x0 = (double)z->xywh[0] + 7.95;
			y0 = (double)z->xywh[1] + 7.95;
			x1 = (double)(z->xywh[0] + z->xywh[2]) - 7.95;
			y1 = (double)(z->xywh[1] + z->xywh[3]) - 7.95;
		}
		for (k = 0; k < 3; k++)
		{
			uint32_t vi = mesh->tris[3u * t + (uint32_t)k];
			double u_px, v_px;
			if (vi >= mesh->vcount)
				return 0;
			u_px = (double)meta->bake_uv[2u * vi + 0u] * 2048.0;
			v_px = (double)meta->bake_uv[2u * vi + 1u] * 2048.0;
			if (u_px < x0 || u_px > x1 || v_px < y0 || v_px > y1)
				return 0;
		}
	}
	return 1;
}

/* Append all triangles from cached bind-space mesh matching (node_index, part_id),
 * transforming into node-local space using inv_mat and stamping runtime material_id.
 * When use_bake_uv != 0, forwards verified 2048^2 atlas UVs from meta->bake_uv. */
static int rtm_fp_append_node_part_from_cache(
	const struct rt_refine_mesh *src,
	const struct rt_recipe_surface_meta *meta,
	int node_index,
	uint16_t part_id,
	uint16_t runtime_mat_id,
	int use_bake_uv,
	const float inv_mat[3][4],
	struct rt_refine_mesh *dst,
	uint32_t *out_tris)
{
	uint32_t nt = 0u;
	for (uint32_t t = 0u; t < src->tcount; t++)
		if ((int)meta->rigid_node[t] == node_index && meta->part_id[t] == part_id)
			nt++;
	if (nt == 0u)
	{
		if (out_tris) *out_tris = 0u;
		return 1;
	}
	uint32_t *remap = (uint32_t *)malloc((size_t)src->vcount * sizeof(uint32_t));
	if (!remap) return 0;
	for (uint32_t i = 0u; i < src->vcount; i++) remap[i] = UINT32_MAX;

	uint32_t nv = 0u;
	for (uint32_t t = 0u; t < src->tcount; t++)
	{
		if ((int)meta->rigid_node[t] != node_index || meta->part_id[t] != part_id)
			continue;
		for (int c = 0; c < 3; c++)
		{
			uint32_t vi = src->tris[3u * t + (uint32_t)c];
			if (remap[vi] == UINT32_MAX) remap[vi] = nv++;
		}
	}

	float *pos = (float *)malloc((size_t)nv * 3u * sizeof(float));
	float *nrm = (float *)malloc((size_t)nv * 3u * sizeof(float));
	float *tan = (float *)malloc((size_t)nv * 3u * sizeof(float));
	float *bin = (float *)malloc((size_t)nv * 3u * sizeof(float));
	float *uv  = (float *)malloc((size_t)nv * 2u * sizeof(float));
	uint32_t *tris = (uint32_t *)malloc((size_t)nt * 3u * sizeof(uint32_t));
	if (!pos || !nrm || !tan || !bin || !uv || !tris)
	{
		free(remap); free(pos); free(nrm); free(tan); free(bin); free(uv); free(tris);
		return 0;
	}

	const float *uv_src = (use_bake_uv && meta && meta->bake_uv) ? meta->bake_uv : src->uv;
	for (uint32_t i = 0u; i < src->vcount; i++)
	{
		uint32_t dst_i = remap[i];
		if (dst_i == UINT32_MAX) continue;
		rtm_fp_xform_vec(inv_mat, src->pos + 3u * i, 1, pos + 3u * dst_i);
		rtm_fp_xform_vec(inv_mat, src->nrm + 3u * i, 0, nrm + 3u * dst_i);
		rtm_fp_xform_vec(inv_mat, src->tan + 3u * i, 0, tan + 3u * dst_i);
		rtm_fp_xform_vec(inv_mat, src->bin + 3u * i, 0, bin + 3u * dst_i);
		uv[2u * dst_i + 0u] = uv_src[2u * i + 0u];
		uv[2u * dst_i + 1u] = uv_src[2u * i + 1u];
	}
	uint32_t ti = 0u;
	for (uint32_t t = 0u; t < src->tcount; t++)
	{
		if ((int)meta->rigid_node[t] != node_index || meta->part_id[t] != part_id)
			continue;
		tris[3u * ti + 0u] = remap[src->tris[3u * t + 0u]];
		tris[3u * ti + 1u] = remap[src->tris[3u * t + 1u]];
		tris[3u * ti + 2u] = remap[src->tris[3u * t + 2u]];
		ti++;
	}

	struct rt_refine_part_desc desc;
	memset(&desc, 0, sizeof(desc));
	desc.pos = pos;
	desc.nrm = nrm;
	desc.tan = tan;
	desc.bin = bin;
	desc.uv = uv;
	desc.tris = tris;
	desc.vcount = nv;
	desc.tcount = nt;
	desc.material_id = runtime_mat_id;
	desc.rigid_node = (uint16_t)node_index;
	desc.winding_mode = RT_REFINE_WINDING_CCW;
	int ok = rt_mesh_append_part(dst, &desc);
	free(remap); free(pos); free(nrm); free(tan); free(bin); free(uv); free(tris);
	if (ok && out_tris) *out_tris = nt;
	return ok;
}

/* Returns: 1 = cache ready, 0 = failed/unavailable, -1 = waiting for remaining retail nodes. */
static int rtm_fp_ensure_weapon_cache(int is_pistol, int quality, const char **out_fallback_reason)
{
	struct rtm_fp_weapon_cache *wc = is_pistol ? &g_fp_cache.pistol : &g_fp_cache.sniper;
	if (out_fallback_reason) *out_fallback_reason = "none";

	if (wc->built && wc->quality == quality)
	{
		if (!wc->ok && out_fallback_reason)
			*out_fallback_reason = "recipe_build_failed";
		return wc->ok;
	}

	char study_dir[512];
	int have_study = rtm_fp_find_study_dir(is_pistol, quality, study_dir, sizeof(study_dir));
	int src_mode = rtm_fp_source_mode();

	if (src_mode == RTM_FP_SOURCE_STUDY && !have_study)
	{
		if (out_fallback_reason) *out_fallback_reason = "study_dir_missing";
		return 0;
	}

	if (!have_study)
	{
		if (!rtm_fp_retail_parts_complete(wc, is_pistol))
		{
			if (out_fallback_reason) *out_fallback_reason = "deferred_waiting_nodes";
			return -1;
		}
	}

	rt_refine_mesh_free(&wc->mesh);
	rt_recipe_surface_meta_free(&wc->meta);
	wc->built = 1;
	wc->ok = 0;
	wc->quality = quality;
	wc->used_study = have_study ? 1 : 0;

	if (is_pistol)
	{
		memset(&g_fp_cache.pistol_res, 0, sizeof(g_fp_cache.pistol_res));
		struct rt_pistol_r42_input pin;
		memset(&pin, 0, sizeof(pin));
		for (int pk = 0; pk < 2; pk++)
		{
			struct rt_recipe_retail_part *dst = &pin.parts[pk];
			const struct rtm_fp_retail_part_accum *acc = &wc->parts[pk];
			if (!have_study)
			{
				dst->pos = acc->pos;
				dst->nrm = acc->nrm;
				dst->uv = acc->uv;
				dst->nodes2 = acc->nodes2;
				dst->weights2 = acc->weights2;
				dst->tris = acc->tris;
				dst->vcount = acc->vcount;
				dst->tcount = acc->tcount;
				dst->material_id = acc->material_id;
				dst->recover_xbox_snorm16 = 1;
			}
			else
			{
				dst->vcount = (pk == 0) ? RT_RECIPE_PISTOL_R42_RETAIL_PART0_VERTS : RT_RECIPE_PISTOL_R42_RETAIL_PART1_VERTS;
				dst->tcount = (pk == 0) ? RT_RECIPE_PISTOL_R42_RETAIL_PART0_TRIS : RT_RECIPE_PISTOL_R42_RETAIL_PART1_TRIS;
			}
			/* Every node-part already passed cryptographic per-node UV SHA-256 verification. */
			dst->has_canonical_uv_sha256 = 1;
			memcpy(dst->canonical_uv_sha256, k_pistol_whole_uv_sha256[pk], 32u);
		}
		pin.study_tier_dir = have_study ? study_dir : NULL;
		pin.winding_mode = RT_REFINE_WINDING_CCW;
		wc->ok = rt_recipe_pistol_r42_build(
			&pin, quality, &wc->mesh, &wc->meta, &g_fp_cache.pistol_res);
	}
	else
	{
		memset(&g_fp_cache.sniper_res, 0, sizeof(g_fp_cache.sniper_res));
		struct rt_sniper_r9_input sinp;
		memset(&sinp, 0, sizeof(sinp));
		for (int pk = 0; pk < 2; pk++)
		{
			struct rt_recipe_retail_part *dst = (pk == 0) ? &sinp.retail_part0 : &sinp.retail_part2;
			const struct rtm_fp_retail_part_accum *acc = &wc->parts[pk];
			if (!have_study)
			{
				dst->pos = acc->pos;
				dst->nrm = acc->nrm;
				dst->uv = acc->uv;
				dst->nodes2 = acc->nodes2;
				dst->weights2 = acc->weights2;
				dst->tris = acc->tris;
				dst->vcount = acc->vcount;
				dst->tcount = acc->tcount;
				dst->material_id = acc->material_id;
				dst->recover_xbox_snorm16 = 1;
			}
			else
			{
				dst->vcount = (pk == 0) ? 1952u : 292u;
				dst->tcount = (pk == 0) ? RT_RECIPE_SNIPER_R9_RETAIL_PART0_TRIS : RT_RECIPE_SNIPER_R9_RETAIL_PART2_TRIS;
			}
			dst->has_canonical_uv_sha256 = 1;
			memcpy(dst->canonical_uv_sha256, k_sniper_whole_uv_sha256[pk], 32u);
		}
		sinp.study_tier_dir = have_study ? study_dir : NULL;
		sinp.winding_mode = RT_REFINE_WINDING_CCW;
		wc->ok = rt_recipe_sniper_r9_build(
			&sinp, quality, &wc->mesh, &wc->meta, &g_fp_cache.sniper_res);
	}

	if (!wc->ok)
	{
		wc->charts_verified = 0;
		if (out_fallback_reason)
			*out_fallback_reason = "recipe_build_failed";
	}
	else
	{
		wc->charts_verified = rtm_fp_verify_charts(is_pistol, &wc->mesh, &wc->meta);
		wc->atlas_wait_frames = 0u;
	}
	return wc->ok;
}

static int rtm_fp_emit_upgrade_from_slot(
	struct rtm_fp_weapon_cache *wc,
	int is_pistol,
	struct rtm_fp_node_slot *sl,
	struct rt_refine_upgrade *out)
{
	if (!wc || !wc->built || !wc->ok || !sl || !sl->seen || !out)
		return 0;

	int nd = sl->node_index;
	const float (*inv_mat)[4] = is_pistol ? k_pistol_node_inv[nd] : k_sniper_node_inv[nd];
	int use_bake_uv = 0;
	uint16_t src_mats[2] = { 0u, 0u };
	uint16_t dst_mats[2] = { 0u, 0u };

	for (int pk = 0; pk < 2; pk++)
	{
		src_mats[pk] = wc->parts[pk].material_id;
		if (!src_mats[pk])
		{
			for (int k = 0; k < RTM_FP_MAX_NODES; k++)
			{
				if (wc->slots[k].seen && wc->slots[k].part_present[pk] && wc->slots[k].part_mat_id[pk])
				{
					src_mats[pk] = wc->slots[k].part_mat_id[pk];
					break;
				}
			}
		}
		if (!src_mats[pk] && sl->part_present[pk])
			src_mats[pk] = sl->part_mat_id[pk];
	}

	if (g_fp_refined_atlas_fn != NULL)
	{
		if (!wc->charts_verified)
		{
			memset(out, 0, sizeof(*out));
			out->mesh_id = sl->mesh_id;
			out->recipe_id = sl->recipe_id;
			out->expected_provider = is_pistol ? "pistol_r42" : "sniper_r9";
			out->actual_provider = "retail";
			out->degraded = 1;
			out->degraded_reason = "charts_unverified";
			snprintf(out->refine_log, sizeof(out->refine_log),
				"rt_refine: tag=%.64s provider=%s node=%d bake_uv=0 charts=unverified fallback=retail_pair0",
				sl->ha ? sl->ha->tag_path : (is_pistol ? "weapons/pistol/fp/fp" : "weapons/sniper rifle/fp/fp"),
				out->expected_provider, nd);
			return 0;
		}
		int atlas_st = g_fp_refined_atlas_fn(is_pistol, src_mats[0], src_mats[1], dst_mats);
		if (atlas_st < 0)
			return -1;
		if (atlas_st <= 0 || !dst_mats[0] || !dst_mats[1])
		{
			memset(out, 0, sizeof(*out));
			out->mesh_id = sl->mesh_id;
			out->recipe_id = sl->recipe_id;
			out->expected_provider = is_pistol ? "pistol_r42" : "sniper_r9";
			out->actual_provider = "retail";
			out->degraded = 1;
			out->degraded_reason = "refined_atlas_unavailable";
			snprintf(out->refine_log, sizeof(out->refine_log),
				"rt_refine: tag=%.64s provider=%s node=%d bake_uv=0 charts=verified fallback=retail_pair0 reason=atlas_unavailable",
				sl->ha ? sl->ha->tag_path : (is_pistol ? "weapons/pistol/fp/fp" : "weapons/sniper rifle/fp/fp"),
				out->expected_provider, nd);
			return 0;
		}
		use_bake_uv = 1;
	}

	memset(out, 0, sizeof(*out));
	rt_refine_mesh_init(&out->mesh);
	out->mesh_id = sl->mesh_id;
	out->recipe_id = sl->recipe_id;
	out->recipe_name = is_pistol ? "pistol_r42" : "sniper_r9";
	out->expected_provider = out->recipe_name;
	out->actual_provider = out->recipe_name;
	out->degraded_reason = NULL;
	out->degraded = 0;
	out->lod = (sl->quality == RT_RECIPE_QUALITY_COMPACT) ? (int)RT_HANDOFF_TIER_COMPACT : 0;
	out->node_index = nd;
	out->skinned = 0;
	out->fp_bake_uv_active = use_bake_uv;
	out->fp_bake_src_mat[0] = src_mats[0];
	out->fp_bake_src_mat[1] = src_mats[1];
	out->fp_bake_dst_mat[0] = dst_mats[0];
	out->fp_bake_dst_mat[1] = dst_mats[1];
	out->old_tris = sl->old_tris;
	out->min_area_ratio = 1.0;

	uint32_t replaced_batches = 0u;
	uint32_t replaced_tris = 0u;
	for (int dst_pass = 0; dst_pass < 2; dst_pass++)
	{
		int want_opaque = (dst_pass == 0);
		for (int pk = 0; pk < 2; pk++)
		{
			if (!sl->part_present[pk] || sl->part_opaque[pk] != want_opaque)
				continue;
			uint32_t btris = 0u;
			uint16_t mat_id = use_bake_uv ? dst_mats[pk] : sl->part_mat_id[pk];
			if (!rtm_fp_append_node_part_from_cache(&wc->mesh, &wc->meta, nd,
					(uint16_t)pk, mat_id, use_bake_uv, inv_mat, &out->mesh, &btris))
			{
				rt_refine_upgrade_free(out);
				return 0;
			}
			if (btris > 0u)
			{
				replaced_batches++;
				replaced_tris += btris;
			}
		}
		for (uint32_t ei = 0u; ei < sl->extra_count; ei++)
		{
			if (sl->extra_subparts[ei].is_opaque != want_opaque)
				continue;
			if (!rtm_append_subpart_to_mesh(&out->mesh, &sl->extra_subparts[ei], RT_REFINE_WINDING_CCW))
			{
				rt_refine_upgrade_free(out);
				return 0;
			}
		}
		if (dst_pass == 0)
			out->opaque_count = out->mesh.tcount;
	}

	if (out->mesh.tcount == 0u || replaced_tris == 0u)
	{
		rt_refine_upgrade_free(out);
		return 0;
	}

	out->new_tris = out->mesh.tcount;
	sl->upgraded = 1;
	if (!is_pistol)
	{
		const struct rt_sniper_r9_result *sr = &g_fp_cache.sniper_res;
		int full_scope = (sr->scope_tris > 0u && sr->faceplate_tris > 0u && sr->wheel_tris > 0u) ? 1 : 0;
		snprintf(out->refine_log, sizeof(out->refine_log),
			"rt_refine: tag=%.64s variant=first_person provider=sniper_r9 v%u tier=%s source=%s node=%d match=1 batches=%u tris=%u->%u bake_uv=%d charts=%s authored_scope=%d fallback=none",
			sl->ha ? sl->ha->tag_path : "weapons/sniper rifle/fp/fp",
			sl->ha ? sl->ha->recipe_version : 9u,
			(sl->quality == RT_RECIPE_QUALITY_COMPACT) ? "compact" : "near",
			wc->used_study ? "study_oracle" : "retail_procedural",
			nd, replaced_batches, sl->old_tris, out->mesh.tcount,
			use_bake_uv, wc->charts_verified ? "verified" : "unverified", full_scope);
	}
	else
	{
		snprintf(out->refine_log, sizeof(out->refine_log),
			"rt_refine: tag=%.64s variant=first_person provider=pistol_r42 v%u tier=%s source=%s node=%d match=1 batches=%u tris=%u->%u bake_uv=%d charts=%s fallback=none",
			sl->ha ? sl->ha->tag_path : "weapons/pistol/fp/fp",
			sl->ha ? sl->ha->recipe_version : 42u,
			(sl->quality == RT_RECIPE_QUALITY_COMPACT) ? "compact" : "near",
			wc->used_study ? "study_oracle" : "retail_procedural",
			nd, replaced_batches, sl->old_tris, out->mesh.tcount,
			use_bake_uv, wc->charts_verified ? "verified" : "unverified");
	}
	return 1;
}

static int rtm_fp_has_pending_slots(void)
{
	struct rtm_fp_weapon_cache *wcs[2] = { &g_fp_cache.pistol, &g_fp_cache.sniper };
	for (int wi = 0; wi < 2; wi++)
	{
		if (!wcs[wi]->built || !wcs[wi]->ok)
			continue;
		for (int nd = 0; nd < RTM_FP_MAX_NODES; nd++)
			if (wcs[wi]->slots[nd].seen && !wcs[wi]->slots[nd].upgraded)
				return 1;
	}
	return 0;
}

static int rtm_fp_drain_pending_upgrades(
	struct rt_refine_upgrade *out_upgrades,
	int *io_count,
	int max_count)
{
	if (!out_upgrades || !io_count)
		return 0;
	struct rtm_fp_weapon_cache *wcs[2] = { &g_fp_cache.pistol, &g_fp_cache.sniper };
	int is_pistols[2] = { 1, 0 };
	int added = 0;

	for (int wi = 0; wi < 2 && *io_count < max_count; wi++)
	{
		if (!wcs[wi]->built || !wcs[wi]->ok)
			continue;
		for (int nd = 0; nd < RTM_FP_MAX_NODES && *io_count < max_count; nd++)
		{
			struct rtm_fp_node_slot *sl = &wcs[wi]->slots[nd];
			int emit_st;
			if (!sl->seen || sl->upgraded)
				continue;
			emit_st = rtm_fp_emit_upgrade_from_slot(wcs[wi], is_pistols[wi], sl, &out_upgrades[*io_count]);
			if (emit_st > 0)
			{
				(*io_count)++;
				added++;
			}
			else if (emit_st < 0)
			{
				/* Atlas bake still pending for this weapon; stop scanning its other nodes until next frame. */
				break;
			}
			else
			{
				sl->upgraded = 1;
			}
		}
	}
	return added;
}

static void rtm_fp_log_fallback(
	const struct rt_handoff_asset_record *ha,
	int is_pistol,
	int quality,
	int nd,
	const char *reason,
	struct rt_refine_upgrade *out)
{
	const char *prov = is_pistol ? "pistol_r42" : "sniper_r9";
	const char *r = reason ? reason : "retail_mismatch";
	int is_degraded = (strcmp(r, "deferred_waiting_nodes") != 0 &&
	                   strcmp(r, "deferred_waiting_atlas") != 0 &&
	                   strcmp(r, "bullet_node_retail") != 0) ? 1 : 0;

	if (!out) return;
	out->expected_provider = prov;
	out->actual_provider = "retail";
	out->degraded = is_degraded;
	out->degraded_reason = is_degraded ? r : NULL;
	snprintf(out->refine_log, sizeof(out->refine_log),
		"rt_refine: tag=%.64s expected_provider=%s actual_provider=retail v%u tier=%s node=%d degraded=%d fallback=%.32s reason=%.32s",
		ha ? ha->tag_path : (is_pistol ? "weapons/pistol/fp/fp" : "weapons/sniper rifle/fp/fp"),
		prov,
		ha ? ha->recipe_version : (is_pistol ? 42u : 9u),
		(quality == RT_RECIPE_QUALITY_COMPACT) ? "compact" : "near",
		nd, is_degraded, r, r);
}

/* Native provider dispatch for authored FP weapons (RT_HANDOFF_RECIPE_PISTOL_R42 v42
 * and RT_HANDOFF_RECIPE_SNIPER_R9 v9). Strictly enforces NO_GENERIC_BEVEL:
 * on any fingerprint/node/provider mismatch, returns 0 cleanly (retail fallback). */
static int rtm_build_authored_fp_weapon_node(
	const struct rt_handoff_asset_record *ha,
	const struct rt_refine_skinned_input *in,
	const struct rtm_subpart_entry *entries,
	uint32_t entry_count,
	struct rt_refine_upgrade *out)
{
	int is_pistol = (ha->recipe_kind == RT_HANDOFF_RECIPE_PISTOL_R42);
	int is_sniper = (ha->recipe_kind == RT_HANDOFF_RECIPE_SNIPER_R9);
	if (!is_pistol && !is_sniper)
		return 0;
	int quality = rtm_fp_selected_quality(ha);
	if (!in->has_mesh_meta || in->node_index < 0 || !in->is_fp_model)
	{
		rtm_fp_log_fallback(ha, is_pistol, quality, in->has_mesh_meta ? in->node_index : -1, "missing_fp_meta", out);
		return 0;
	}

	int nd = in->node_index;
	if (is_pistol)
	{
		/* Pistol R42 replaces nodes 0,1,2,3,4,6 only; node 5 (frame bullet) stays retail. */
		if (nd == RT_RECIPE_PISTOL_R42_BULLET_NODE)
		{
			rtm_fp_log_fallback(ha, is_pistol, quality, nd, "bullet_node_retail", out);
			return 0;
		}
		if (nd < 0 || nd > 6)
		{
			rtm_fp_log_fallback(ha, is_pistol, quality, nd, "invalid_node", out);
			return 0;
		}
	}
	else
	{
		if (nd < 0 || nd >= 4)
		{
			rtm_fp_log_fallback(ha, is_pistol, quality, nd, "invalid_node", out);
			return 0;
		}
	}

	/* Classify & cryptographically verify incoming retail subparts on this node */
	int part_entry_idx[2] = { -1, -1 };
	uint16_t part_mat_id[2] = { 0u, 0u };
	int part_opaque[2] = { 1, 1 };
	for (uint32_t ei = 0u; ei < entry_count; ei++)
	{
		const char *sname = in->material_name_fn ? in->material_name_fn((uint32_t)entries[ei].mat_id, in->material_name_user) : "";
		if (!sname) sname = "";
		if (is_pistol)
		{
			if (rtm_str_contains_ci(sname, "pistol/fp/shaders/silver") || rtm_str_contains_ci(sname, "pistol\\fp\\shaders\\silver"))
			{
				part_entry_idx[0] = (int)ei;
				part_mat_id[0] = entries[ei].mat_id;
				part_opaque[0] = entries[ei].dst_opaque;
			}
			else if (rtm_str_contains_ci(sname, "pistol/fp/shaders/black") || rtm_str_contains_ci(sname, "pistol\\fp\\shaders\\black"))
			{
				part_entry_idx[1] = (int)ei;
				part_mat_id[1] = entries[ei].mat_id;
				part_opaque[1] = entries[ei].dst_opaque;
			}
		}
		else
		{
			if (rtm_str_contains_ci(sname, "sniper rifle metal"))
			{
				part_entry_idx[0] = (int)ei;
				part_mat_id[0] = entries[ei].mat_id;
				part_opaque[0] = entries[ei].dst_opaque;
			}
			else if (rtm_str_contains_ci(sname, "sniper rifle grip"))
			{
				part_entry_idx[1] = (int)ei;
				part_mat_id[1] = entries[ei].mat_id;
				part_opaque[1] = entries[ei].dst_opaque;
			}
		}
	}
	if (part_entry_idx[0] < 0 && part_entry_idx[1] < 0)
	{
		rtm_fp_log_fallback(ha, is_pistol, quality, nd, "no_matched_subpart", out);
		return 0;
	}

	/* Verify per-node cryptographic canonical UV SHA-256 on every matched subpart
	 * before accumulating any vertices/triangles into the bind-space collector. */
	struct rtm_subpart_d verified_sp[2];
	memset(verified_sp, 0, sizeof(verified_sp));
	for (int pk = 0; pk < 2; pk++)
	{
		if (part_entry_idx[pk] < 0) continue;
		const struct rtm_subpart_entry *e = &entries[part_entry_idx[pk]];
		if (!rtm_extract_subpart_range(in, e->tb, e->te, e->mat_id, e->dst_opaque, 0, &verified_sp[pk]))
		{
			rtm_subpart_free(&verified_sp[0]);
			rtm_subpart_free(&verified_sp[1]);
			rtm_fp_log_fallback(ha, is_pistol, quality, nd, "extract_failed", out);
			return 0;
		}
		int fp_ok = is_pistol
			? rtm_fp_verify_subpart_sha(&verified_sp[pk], k_pistol_r42_node_fps,
				sizeof(k_pistol_r42_node_fps) / sizeof(k_pistol_r42_node_fps[0]), nd, (uint16_t)pk)
			: rtm_fp_verify_subpart_sha(&verified_sp[pk], k_sniper_r9_node_fps,
				sizeof(k_sniper_r9_node_fps) / sizeof(k_sniper_r9_node_fps[0]), nd, (uint16_t)pk);
		if (!fp_ok)
		{
			rtm_subpart_free(&verified_sp[0]);
			rtm_subpart_free(&verified_sp[1]);
			rtm_fp_log_fallback(ha, is_pistol, quality, nd, "retail_mismatch", out);
			return 0;
		}
	}

	struct rtm_fp_weapon_cache *wc = is_pistol ? &g_fp_cache.pistol : &g_fp_cache.sniper;
	const float (*inv_mat)[4] = is_pistol ? k_pistol_node_inv[nd] : k_sniper_node_inv[nd];

	/* Accumulate validated retail geometry back into canonical bind space */
	for (int pk = 0; pk < 2; pk++)
	{
		if (part_entry_idx[pk] < 0) continue;
		if (!rtm_fp_retail_part_append_node(&wc->parts[pk], &verified_sp[pk], nd, part_mat_id[pk], inv_mat))
		{
			rtm_subpart_free(&verified_sp[0]);
			rtm_subpart_free(&verified_sp[1]);
			rtm_fp_log_fallback(ha, is_pistol, quality, nd, "accum_oom", out);
			return 0;
		}
	}
	rtm_subpart_free(&verified_sp[0]);
	rtm_subpart_free(&verified_sp[1]);

	/* Record this rigid node slot (preserving any non-replaced subparts such as
	 * Sniper decals / live waveform display for retroactive or immediate emission). */
	struct rtm_fp_node_slot *sl = &wc->slots[nd];
	rtm_fp_slot_free(sl);
	sl->seen = 1;
	sl->upgraded = 0;
	sl->node_index = nd;
	sl->mesh_id = in->mesh_id;
	sl->recipe_id = is_pistol ? RT_RECIPE_FP_PISTOL : RT_RECIPE_FP_SNIPER;
	sl->quality = quality;
	sl->old_tris = in->triangle_count;
	sl->ha = ha;
	for (int pk = 0; pk < 2; pk++)
	{
		sl->part_present[pk] = (part_entry_idx[pk] >= 0) ? 1 : 0;
		sl->part_mat_id[pk] = part_mat_id[pk];
		sl->part_opaque[pk] = part_opaque[pk];
	}
	uint32_t extra_need = 0u;
	for (uint32_t ei = 0u; ei < entry_count; ei++)
		if ((int)ei != part_entry_idx[0] && (int)ei != part_entry_idx[1])
			extra_need++;
	if (extra_need > 0u)
	{
		sl->extra_subparts = (struct rtm_subpart_d *)calloc(extra_need, sizeof(struct rtm_subpart_d));
		if (!sl->extra_subparts)
		{
			rtm_fp_slot_free(sl);
			rtm_fp_log_fallback(ha, is_pistol, quality, nd, "slot_oom", out);
			return 0;
		}
		uint32_t ek = 0u;
		for (uint32_t ei = 0u; ei < entry_count; ei++)
		{
			if ((int)ei == part_entry_idx[0] || (int)ei == part_entry_idx[1])
				continue;
			const struct rtm_subpart_entry *e = &entries[ei];
			if (rtm_extract_subpart_range(in, e->tb, e->te, e->mat_id, e->dst_opaque, 0, &sl->extra_subparts[ek]))
				ek++;
		}
		sl->extra_count = ek;
	}

	const char *fb_reason = "none";
	int ready = rtm_fp_ensure_weapon_cache(is_pistol, quality, &fb_reason);
	if (ready <= 0)
	{
		/* ready == -1: deferred cleanly until remaining rigid nodes arrive;
		 * ready == 0: explicit study-missing or recipe build failure -> stock retail. */
		rtm_fp_log_fallback(ha, is_pistol, quality, nd, fb_reason, out);
		return 0;
	}

	int emit_st = rtm_fp_emit_upgrade_from_slot(wc, is_pistol, sl, out);
	if (emit_st < 0)
	{
		rtm_fp_log_fallback(ha, is_pistol, quality, nd, "deferred_waiting_atlas", out);
		return 0;
	}
	if (emit_st == 0)
	{
		sl->upgraded = 1;
		if (!out->refine_log[0])
			rtm_fp_log_fallback(ha, is_pistol, quality, nd, "emit_failed", out);
		return 0;
	}
	return 1;
}

#else
void rt_mesh_refine_set_fp_refined_atlas_fn(rt_fp_refined_atlas_fn fn) { (void)fn; }
static void rtm_fp_cache_reset(void) {}
static int rtm_fp_has_pending_slots(void) { return 0; }
static int rtm_fp_drain_pending_upgrades(struct rt_refine_upgrade *out_upgrades, int *io_count, int max_count)
{
	(void)out_upgrades; (void)io_count; (void)max_count;
	return 0;
}
#endif

/* Rigid, whole-mesh seam planning. One decision per undirected edge.
 * Charts share the geometric sample but interpolate their attributes
 * independently. A rigid leaf arriving alone has its own weld domain. */
struct w15_key
{
	float p[3];
	uint32_t index;
	uint16_t node;
};
struct w15_edge
{
	uint32_t a, b, slot;
};
struct w15_plan
{
	int kind, w20_lip;
	double xyz[2][3], normal[3], inset, projection, fraction;
};
struct w15_face
{
	struct rt_refine_vert_d original[3], v[128];
	uint32_t ix[480];
	double w[128][3], normal[3];
	struct rtm_subpart_d part;
};
struct w15_work
{
	const struct rt_refine_mesh *src;
	struct rt_refine_mesh dst;
	uint32_t *weld;
	struct w15_plan *plans;
	double (*normal)[3];
	unsigned char *eligible;
	uint32_t opaque;
	int fixture, longsword, actor;
	int w20_model, w20_node;
	double w20_lo[3], w20_hi[3];
};
static int w15_keys(const void *x, const void *y)
{
	const struct w15_key *a = x, *b = y;
	if (a->node != b->node)
		return a->node < b->node ? -1 : 1;
	for (int k = 0; k < 3; k++)
		if (a->p[k] != b->p[k])
			return a->p[k] < b->p[k] ? -1 : 1;
	return 0;
}
static int w15_edges(const void *x, const void *y)
{
	const struct w15_edge *a = x, *b = y;
	if (a->a != b->a)
		return a->a < b->a ? -1 : 1;
	if (a->b != b->b)
		return a->b < b->b ? -1 : 1;
	return 0;
}
static uint32_t w15_weld(const struct rt_refine_mesh *s, uint32_t *ids)
{
	struct w15_key *p = malloc(sizeof(*p) * s->vcount);
	if (!p)
		return 0;
	for (uint32_t i = 0; i < s->vcount; i++)
	{
		p[i].index = i;
		p[i].node = s->nodes2[2 * i];
		for (int k = 0; k < 3; k++)
		{
			p[i].p[k] = s->pos[3 * i + k];
			if (!isfinite(p[i].p[k]))
			{
				free(p);
				return 0;
			}
		}
	}
	qsort(p, s->vcount, sizeof(*p), w15_keys);
	uint32_t n = 0;
	for (uint32_t i = 0; i < s->vcount; i++)
	{
		n += !i || w15_keys(p + i, p + i - 1) != 0;
		ids[p[i].index] = n - 1;
	}
	free(p);
	return n;
}
static void w15_read(const struct rt_refine_mesh *s, uint32_t i, struct rt_refine_vert_d *v)
{
	for (int k = 0; k < 3; k++)
	{
		v->p[k] = s->pos[3 * i + k];
		v->n[k] = s->nrm[3 * i + k];
		v->t[k] = s->tan[3 * i + k];
		v->b[k] = s->bin[3 * i + k];
	}
	v->uv[0] = s->uv[2 * i];
	v->uv[1] = s->uv[2 * i + 1];
	v->n0 = s->nodes2[2 * i];
	v->n1 = s->nodes2[2 * i + 1];
	v->w0 = s->weights2[2 * i];
	v->w1 = s->weights2[2 * i + 1];
	v->ao = -1;
}
static int w15_sample(struct w15_face *f, const double w[3], const double pos[3], const double normal[3])
{
	uint32_t i = f->part.vcount;
	if (i >= 128)
		return -1;
	struct rt_refine_vert_d *v = f->v + i;
	*v = f->original[0];
	rtm_interp_vert_bary(f->original, f->original + 1, f->original + 2, w[0], w[1], w[2], 64, v);
	for (int k = 0; k < 3; k++)
	{
		f->w[i][k] = w[k];
		v->p[k] = (float)(pos ? pos[k]
							  : w[0] * f->original[0].p[k] + w[1] * f->original[1].p[k] +
									w[2] * f->original[2].p[k]);
		if (normal)
			v->n[k] = normal[k];
	}
	f->part.vcount++;
	return (int)i;
}
static int w15_edge_vertex(struct w15_face *f, int j, double x, double z, const double *p, const double *n)
{
	double w[3];
	w[j] = 1 - x - z;
	w[(j + 1) % 3] = x;
	w[(j + 2) % 3] = z;
	return w15_sample(f, w, p, n);
}
static int w15_triangle(struct w15_face *f, int a, int b, int c)
{
	if (a < 0 || b < 0 || c < 0 || f->part.tcount >= 160)
		return 0;
	double cr[3];
	v3_tri_area(f->v[a].p, f->v[b].p, f->v[c].p, cr);
	if (!(v3_dot(cr, f->normal) > 1e-14))
		return 0;
	uint32_t *ix = f->ix + 3 * f->part.tcount++;
	ix[0] = a;
	ix[1] = b;
	ix[2] = c;
	return 1;
}
/* Wave 20. Exact world model plus exact shader. Several shader names
 * contain /fp/ even on the dropped weapon. No prefix matches here. */
enum w20_model
{
	W20_NONE,
	W20_AR,
	W20_SG,
	W20_RL,
	W20_PR,
	W20_PP,
	W20_NEEDLER
};

static int w20_model_id(uint32_t tag)
{
#define W20_TAG(path) (tag == rt_mesh_refine_tag_hash("weapons/" path "/" path))
	if (W20_TAG("assault rifle"))
		return W20_AR;
	if (W20_TAG("shotgun"))
		return W20_SG;
	if (W20_TAG("rocket launcher"))
		return W20_RL;
	if (W20_TAG("plasma rifle"))
		return W20_PR;
	if (W20_TAG("plasma pistol"))
		return W20_PP;
	if (W20_TAG("needler"))
		return W20_NEEDLER;
#undef W20_TAG
	return W20_NONE;
}

static int w20_surface(const struct rt_refine_mesh *s, const uint32_t *f, int model, const char *name)
{
	if (!name)
		return 0;
	uint32_t shader = rt_mesh_refine_tag_hash(name);
	/* Nonzero multipurpose G, enclosed in 16-texel tiles on the 512 atlas.
	 * Conservative face boxes cover bilinear footprints and wrapped edges. */
	double x = 512, y = 512, u = 0, v = 0;
	for (int j = 0; j < 3; j++)
	{
		double a = s->uv[2 * f[j]] * 512., b = s->uv[2 * f[j] + 1] * 512.;
		if (!(a >= 0 && a <= 512 && b >= 0 && b <= 512))
			return 0;
		x = fmin(x, a - 2);
		y = fmin(y, b - 2);
		u = fmax(u, a + 2);
		v = fmax(v, b + 2);
	}
#define W20_SHADER(path) (shader == rt_mesh_refine_tag_hash("weapons/" path))
#define W20_HIT(a, b, c, d) (x <= (c) * 16 && u >= (a) * 16 && y <= (d) * 16 && v >= (b) * 16)
	switch (model)
	{
	case W20_AR:
		return (W20_SHADER("assault rifle/fp/shaders/gun") ||
				W20_SHADER("assault rifle/fp/shaders/grip")) &&
			   !W20_HIT(2, 26, 4, 28);
	case W20_SG:
		return W20_SHADER("shotgun/shaders/shotgun gun") && !W20_HIT(0, 6, 2, 7) &&
			   !W20_HIT(32, 6, 34, 7) && !W20_HIT(7, 11, 11, 14) && !W20_HIT(17, 26, 19, 28);
	case W20_RL:
		if (W20_SHADER("rocket launcher/shaders/rocket launcher ends"))
			return 1;
		return (W20_SHADER("rocket launcher/shaders/rocket launcher grip") ||
				W20_SHADER("rocket launcher/shaders/rocket launcher body") ||
				W20_SHADER("rocket launcher/shaders/rocket launcher tubes")) &&
			   !W20_HIT(21, 29, 24, 32) && !W20_HIT(21, -3, 24, 0);
	case W20_PR:
		return (W20_SHADER("plasma rifle/fp/shaders/gun") || W20_SHADER("plasma rifle/fp/shaders/dull")) &&
			   !W20_HIT(1, 4, 3, 6) && !W20_HIT(14, 9, 18, 12) && !W20_HIT(17, 13, 23, 15) &&
			   !W20_HIT(16, 17, 20, 19) && !W20_HIT(5, 18, 8, 24) && !W20_HIT(24, 19, 32, 22) &&
			   !W20_HIT(-8, 19, 0, 22);
	case W20_PP:
		return (W20_SHADER("plasma pistol/shaders/pp dull") ||
				W20_SHADER("plasma pistol/shaders/pp shiney")) &&
			   !W20_HIT(-3, 0, 6, 2) && !W20_HIT(29, 0, 38, 2) && !W20_HIT(-3, 32, 6, 34) &&
			   !W20_HIT(29, 32, 38, 34) && !W20_HIT(24, 9, 26, 12) && !W20_HIT(7, 16, 9, 21) &&
			   !W20_HIT(21, 30, 28, 32) && !W20_HIT(21, -2, 28, 0);
	case W20_NEEDLER:
		return (W20_SHADER("needler/shaders/needler gun") || W20_SHADER("needler/shaders/needler dull")) &&
			   !W20_HIT(4, 2, 10, 7) && !W20_HIT(14, 2, 15, 4) && !W20_HIT(0, 7, 1, 8) &&
			   !W20_HIT(32, 7, 33, 8) && !W20_HIT(14, 11, 15, 14) && !W20_HIT(16, 14, 17, 15) &&
			   !W20_HIT(4, 17, 14, 29) && !W20_HIT(14, 17, 17, 31) && !W20_HIT(0, 22, 3, 28) &&
			   !W20_HIT(32, 22, 35, 28);
	default:
		return 0;
	}
#undef W20_HIT
#undef W20_SHADER
}

/* Fitted cross sections in rigid node space. The launcher tubes are
 * slightly skew to local X, and the two drum sections have distinct axes.
 * Preserve the source radius at both ends of a taper. */
struct w20_axis
{
	int model, node;
	double lo, hi, y, z, dy, dz, rmin, rmax;
};
static int w20_fit(struct w15_work *ctx, uint32_t l, uint32_t r, double limit)
{
	static const struct w20_axis axes[] = {
		{W20_AR, 0, .171, .200, 0, .0524, 0, 0, .00346, .00354},
		{W20_AR, 0, .159, .180, 0, .02329, 0, 0, .00665, .00675},
		{W20_SG, 0, -.055, .178, 0, -.003187, 0, 0, .00406, .00414},
		{W20_SG, 0, -.0244, .150, 0, .00885, 0, 0, .00795, .0094},
		{W20_SG, 1, .055, .078, -.00004, -.00703, 0, 0, .00665, .00675},
		{W20_RL, 3, -.257, .165, .007317, -.011271, .0001955, -.000289, .01322, .01328},
		{W20_RL, 3, -.257, .165, -.007669, .010947, .0001955, -.000289, .01322, .01328},
		{W20_RL, 3, -.236, -.184, -.0001456, -.0001221, 0, 0, .02750, .02905},
		{W20_RL, 3, -.101, .001, .0000025, .0000021, 0, 0, .02750, .02905}};
	const struct rt_refine_mesh *s = ctx->src;
	uint32_t i = l / 3, j = r / 3;
	if (!ctx->eligible[i] || !ctx->eligible[j] || i == j)
		return 0;
	uint32_t a = s->tris[l], b = s->tris[3 * i + (l + 1) % 3];
	if (ctx->weld[a] != ctx->weld[s->tris[3 * j + (r + 1) % 3]] || ctx->weld[b] != ctx->weld[s->tris[r]])
		return 0;
	const float *p = s->pos + 3 * a, *q = s->pos + 3 * b;
	for (size_t k = 0; k < sizeof(axes) / sizeof(*axes); k++)
	{
		const struct w20_axis *t = axes + k;
		if (ctx->w20_model != t->model || ctx->w20_node != t->node || fmin(p[0], q[0]) < t->lo ||
			fmax(p[0], q[0]) > t->hi)
			continue;
		double dp = v3_dot(ctx->normal[i], ctx->normal[j]);
		int cap = fabs(p[0] - q[0]) < .00003 &&
				  fmax(fabs(ctx->normal[i][0]), fabs(ctx->normal[j][0])) > .985 &&
				  fmin(fabs(ctx->normal[i][0]), fabs(ctx->normal[j][0])) < .05;
		if (!cap && dp < .40)
			continue;
		/* Leave the slanted front shoulder of the shotgun on the rim path. */
		if (t->model == W20_SG && !cap && fmax(fabs(ctx->normal[i][0]), fabs(ctx->normal[j][0])) > .50)
			continue;
		double ay = p[1] - t->y - p[0] * t->dy, az = p[2] - t->z - p[0] * t->dz;
		double by = q[1] - t->y - q[0] * t->dy, bz = q[2] - t->z - q[0] * t->dz;
		double ra = hypot(ay, az), rb = hypot(by, bz);
		if (t->model == W20_SG && t->node == 0 && fmax(p[2], q[2]) > .017)
			continue;
		if (fmin(ra, rb) < t->rmin || fmax(ra, rb) > t->rmax)
			continue;
		double y = .5 * (ay + by), z = .5 * (az + bz), radius = hypot(y, z);
		if (radius < .84 * .5 * (ra + rb))
			continue;
		if (fabs(ctx->normal[i][0]) > .98 && fabs(ctx->normal[j][0]) > .98)
			continue;
		double bend = fmin(limit, .5 * (ra + rb) - radius);
		double delta[3] = {0, bend * y / radius, bend * z / radius};
		struct w15_plan plan = {.kind = 1};
		for (int h = 0; h < 3; h++)
		{
			double pos = .5 * ((double)p[h] + q[h]) + delta[h];
			plan.xyz[0][h] = plan.xyz[1][h] = (float)rtm_clamp(pos, ctx->w20_lo[h], ctx->w20_hi[h]);
		}
		/* A separate normal on each chart retains the authored end-cap break. */
		uint32_t slots[2] = {l, r};
		/* On a closed tube, roll the new midpoint into the barrel. The two
		 * sides share the arc vertex. Each keeps a separate tangent support,
		 * with UVs derived from the original chart. Do not touch open rims. */
		if (cap && ctx->actor == 1 && bend > .00004 && (t->model != W20_RL || t->rmax < .014))
		{
			double span[3], width = fmin(limit * .18, .035 * radius);
			for (int h = 0; h < 3; h++)
				span[h] = (double)q[h] - p[h];
			double length = v3_unit(span);
			if (length < .0001)
				return 0;
			struct w15_plan side_plan[2] = {plan, plan};
			double dirs[2][3], alt[2], proj[2];
			for (int side = 0; side < 2; side++)
			{
				uint32_t slot = slots[side], opp = s->tris[3 * (slot / 3) + (slot + 2) % 3];
				for (int h = 0; h < 3; h++)
					dirs[side][h] = (double)s->pos[3 * opp + h] - p[h];
				double along = v3_dot(span, dirs[side]);
				proj[side] = side ? 1 - along / length : along / length;
				for (int h = 0; h < 3; h++)
					dirs[side][h] -= along * span[h];
				alt[side] = v3_unit(dirs[side]);
				width = fmin(width, .12 * alt[side] / (1 + fabs(proj[side] - .5)));
			}
			if (width > .000003)
			{
				for (int side = 0; side < 2; side++)
				{
					struct w15_plan *out = side_plan + side;
					out->w20_lip = 1;
					out->inset = width / alt[side];
					out->projection = proj[side];
					for (int h = 0; h < 3; h++)
					{
						double d = dirs[0][h] + dirs[1][h];
						double base =
							.5 * ((double)p[h] + q[h]) + delta[h] * fmin(1., (limit - width) / bend);
						out->xyz[0][h] =
							(float)rtm_clamp(base + .293 * width * d, ctx->w20_lo[h], ctx->w20_hi[h]);
						out->xyz[1][h] =
							(float)rtm_clamp(base + width * dirs[side][h], ctx->w20_lo[h], ctx->w20_hi[h]);
						out->normal[h] = -d;
					}
					v3_unit(out->normal);
				}
				ctx->plans[l] = side_plan[0];
				ctx->plans[r] = side_plan[1];
				return 1;
			}
		}

		for (int side = 0; side < 2; side++)
		{
			uint32_t slot = slots[side], u = s->tris[slot], v = s->tris[3 * (slot / 3) + (slot + 1) % 3];
			struct w15_plan copy = plan;
			for (int h = 0; h < 3; h++)
				copy.normal[h] = (double)s->nrm[3 * u + h] + s->nrm[3 * v + h];
			if (v3_unit(copy.normal) < .5)
				return 0;
			if (fabs(ctx->normal[slot / 3][0]) < .05 &&
				fabs(y * copy.normal[1] + z * copy.normal[2]) > .80 * radius)
			{
				double sign = (y * copy.normal[1] + z * copy.normal[2]) > 0 ? 1. : -1.;
				copy.normal[0] = -sign * (y * t->dy + z * t->dz) / radius;
				copy.normal[1] = sign * y / radius;
				copy.normal[2] = sign * z / radius;
				v3_unit(copy.normal);
			}
			if (!side)
			{
				for (int h = 0; h < 3; h++)
					plan.normal[h] = copy.normal[h];
			}
			else
			{
				ctx->plans[l] = plan;
				ctx->plans[r] = copy;
			}
		}
		return 1;
	}
	return 0;
}

static void w15_pair(struct w15_work *ctx, uint32_t l, uint32_t r, double width, double crease, int pn)
{
	const struct rt_refine_mesh *s = ctx->src;
	uint32_t slots[2] = {l, r}, u = l / 3, v = r / 3;
	if (!ctx->eligible[u] || !ctx->eligible[v] || u == v)
		return;
	const uint32_t *fi = s->tris + 3 * u;
	uint32_t a = fi[l % 3], b = fi[(l + 1) % 3], c = s->tris[r], d = s->tris[3 * v + (r + 1) % 3];
	if (ctx->weld[a] != ctx->weld[d] || ctx->weld[b] != ctx->weld[c])
		return;
	double dp = v3_dot(ctx->normal[u], ctx->normal[v]);
	if ((!ctx->actor && dp > .9998) || dp < -.82)
		return;
	double ab[3], dir[2][3], proj[2], alt[2], n[3], shift[3];
	for (int k = 0; k < 3; k++)
	{
		ab[k] = (double)s->pos[3 * b + k] - s->pos[3 * a + k];
		n[k] = ctx->normal[u][k] + ctx->normal[v][k];
	}
	double length = sqrt(v3_dot(ab, ab));
	if (length < .001 || v3_unit(n) < 1e-6)
		return;
	for (int h = 0; h < 2; h++)
	{
		uint32_t slot = slots[h], opp = s->tris[3 * (slot / 3) + (slot + 2) % 3];
		for (int k = 0; k < 3; k++)
			dir[h][k] = (double)s->pos[3 * opp + k] - s->pos[3 * a + k];
		proj[h] = v3_dot(ab, dir[h]) / (length * length);
		for (int k = 0; k < 3; k++)
			dir[h][k] -= proj[h] * ab[k];
		alt[h] = v3_unit(dir[h]);
		if (alt[h] < .0005)
			return;
		/* The join must lie strictly inside the wedge from the edge to
		 * the face centroid, even for long, obtuse source triangles. */
		width = fmin(width, .12 * alt[h] / (1 + fabs(proj[h] - .5)));
	}
	if (width < .000015)
		return;
	int smooth = dp > crease;
	if (ctx->actor)
	{
		const float *na = s->nrm + 3*a, *nd = s->nrm + 3*d;
		const float *nb = s->nrm + 3*b, *nc = s->nrm + 3*c;
		if (na[0]*nd[0]+na[1]*nd[1]+na[2]*nd[2] < .95 ||
			nb[0]*nc[0]+nb[1]*nc[1]+nb[2]*nc[2] < .95)
		{
			if (dp > .995)
				return;
			smooth = 0;
		}
	}
	/* These long strips already carry a continuous highlight. Moving
	 * the diagonal without its coincident ridge creates a sawtooth. */
	if (smooth && ctx->w20_model == W20_PR &&
		fmin(s->pos[3 * a + 2], s->pos[3 * b + 2]) > .043)
		return;
	if (smooth)
	{
		double na[3], nb[3];
		for (int k = 0; k < 3; k++)
		{
			na[k] = (double)s->nrm[3 * a + k] + s->nrm[3 * d + k];
			nb[k] = (double)s->nrm[3 * b + k] + s->nrm[3 * c + k];
		}
		if (v3_unit(na) < 1.97 || v3_unit(nb) < 1.97)
			return;
		/* Cubic PN edge evaluated at t=1/2, with the displacement bounded by
		 * both incident faces. Use identical end normals across both charts. */
		for (int k = 0; k < 3; k++)
			n[k] = na[k] + nb[k];
		if (v3_unit(n) < 1e-5)
			return;
		double da = v3_dot(ab, na), db = v3_dot(ab, nb);
		for (int k = 0; k < 3; k++)
			shift[k] = ctx->w20_model >= W20_PR ? (db - da) * n[k] * .08 :
							 (db * nb[k] - da * na[k]) * .125;
		double len = sqrt(v3_dot(shift, shift));
		if (len < 1e-7)
			return;
		for (int k = 0; k < 3; k++)
			shift[k] *= fmin(1., width / len);
	}
	else
	{
		if (pn)
			return;
		/* Keep the Longsword's sharp keel if a bevel would interpolate
		 * through an opposing authored normal at either end of the fold. */
		if (ctx->longsword && dp < 0.)
		{
			const uint32_t ends[4] = {a, b, c, d};
			for (int j = 0; j < 4; j++)
			{
				const float *vn = s->nrm + 3 * ends[j];
				if (n[0] * vn[0] + n[1] * vn[1] + n[2] * vn[2] < 0.)
					return;
			}
		}
		/* Halfway along a quadratic with the original edge as control. */
		for (int k = 0; k < 3; k++)
			shift[k] = (dir[0][k] + dir[1][k]) * (width * .25);
	}
	if (ctx->actor && !smooth)
	{
		const float *na = s->nrm + 3*a;
		if (n[0]*na[0] + n[1]*na[1] + n[2]*na[2] < 0)
			for (int k = 0; k < 3; k++)
				n[k] = -n[k];
	}
	struct w15_plan plan = {0};
	plan.kind = smooth ? 1 : 2;
	for (int k = 0; k < 3; k++)
	{
		plan.normal[k] = n[k];
		for (int i = 0; i < 2; i++)
		{
			double x = smooth ? .5 : (i ? .80 : .20);
			double p = s->pos[3 * a + k] + x * ab[k] + shift[k];
			if (smooth)
			{
				double lo = fmin(s->pos[3 * a + k], s->pos[3 * b + k]),
					   hi = fmax(s->pos[3 * a + k], s->pos[3 * b + k]);
				for (int h = 0; h < 2; h++)
				{
					uint32_t slot = slots[h], o = s->tris[3 * (slot / 3) + (slot + 2) % 3];
					lo = fmin(lo, s->pos[3 * o + k]);
					hi = fmax(hi, s->pos[3 * o + k]);
				}
				p = rtm_clamp(p, lo, hi);
			}
			plan.xyz[i][k] = (float)p;
		}
	}
	for (int h = 0; h < 2; h++)
	{
		plan.projection = h ? 1 - proj[h] : proj[h];
		plan.inset = width / alt[h];
		if (h)
			for (int k = 0; k < 3; k++)
			{
				double tmp = plan.xyz[0][k];
				plan.xyz[0][k] = plan.xyz[1][k];
				plan.xyz[1][k] = tmp;
			}
		ctx->plans[slots[h]] = plan;
	}
}
/* Repair one pre-existing T only when an unmatched AB has a unique pair
 * of reverse open edges BC, CA on the same rigid leaf. Never snap nearby
 * disconnected surfaces together. */
static void w15_stitch(struct w15_work *ctx, const uint32_t *open, uint32_t count)
{
	const struct rt_refine_mesh *s = ctx->src;
	if (count > 1024)
		return;
	for (uint32_t i = 0; i < count; i++)
	{
		uint32_t e = open[i], a = s->tris[e], b = s->tris[3 * (e / 3) + (e + 1) % 3];
		if (!ctx->eligible[e / 3])
			continue;
		struct w15_plan plan = {0};
		int found = 0;
		for (uint32_t j = 0; j < count; j++)
		{
			uint32_t z = open[j], c = s->tris[3 * (z / 3) + (z + 1) % 3];
			if (ctx->weld[s->tris[z]] != ctx->weld[b] || !ctx->eligible[z / 3])
				continue;
			double ab[3], ac[3];
			for (int k = 0; k < 3; k++)
			{
				ab[k] = (double)s->pos[3 * b + k] - s->pos[3 * a + k];
				ac[k] = (double)s->pos[3 * c + k] - s->pos[3 * a + k];
			}
			double len2 = v3_dot(ab, ab);
			if (len2 < 1e-10)
				continue;
			double x = v3_dot(ab, ac) / len2;
			if (x < .001 || x > .999)
				continue;
			for (int k = 0; k < 3; k++)
				ac[k] -= x * ab[k];
			if (v3_dot(ac, ac) > 1e-14)
				continue;
			for (uint32_t q = 0; q < count; q++)
			{
				uint32_t h = open[q];
				if (ctx->weld[s->tris[h]] != ctx->weld[c] ||
					ctx->weld[s->tris[3 * (h / 3) + (h + 1) % 3]] != ctx->weld[a] || !ctx->eligible[h / 3])
					continue;
				found++;
				plan.kind = 3;
				plan.fraction = x;
				for (int k = 0; k < 3; k++)
					plan.xyz[0][k] = s->pos[3 * c + k];
			}
		}
		if (found == 1)
			ctx->plans[e] = plan;
	}
}
static int w15_emit(struct w15_face *f, const struct w15_plan *p)
{
	if (!(p[0].kind || p[1].kind || p[2].kind))
		return w15_triangle(f, 0, 1, 2);
	double w[3] = {1. / 3, 1. / 3, 1. / 3};
	int center = w15_sample(f, w, NULL, NULL);
	for (int j = 0; j < 3; j++, p++)
	{
		int h = (j + 1) % 3;
		if (!p->kind)
		{
			if (!w15_triangle(f, j, h, center))
				return 0;
		}
		else if (p->kind == 1 && p->w20_lip)
		{
			double z = p->inset;
			int a = w15_edge_vertex(f, j, .5, 0, p->xyz[0], p->normal);
			int b = w15_edge_vertex(f, j, .5 - z * p->projection, z, p->xyz[1], NULL);
			if (!w15_triangle(f, j, a, b) || !w15_triangle(f, a, h, b) ||
				!w15_triangle(f, j, b, center) || !w15_triangle(f, b, h, center))
				return 0;
		}
		else if (p->kind == 2)
		{
			double z = p->inset;
			int a = w15_edge_vertex(f, j, .2, 0, p->xyz[0], p->normal);
			int b = w15_edge_vertex(f, j, .8, 0, p->xyz[1], p->normal);
			int c = w15_edge_vertex(f, j, .2 - z * p->projection, z, NULL, NULL);
			int d = w15_edge_vertex(f, j, .8 - z * p->projection, z, NULL, NULL);
			if (!w15_triangle(f, j, a, c) || !w15_triangle(f, a, b, d) || !w15_triangle(f, a, d, c) ||
				!w15_triangle(f, b, h, d) || !w15_triangle(f, j, c, center) ||
				!w15_triangle(f, c, d, center) || !w15_triangle(f, d, h, center))
				return 0;
		}
		else
		{
			int a = w15_edge_vertex(f, j, p->kind == 1 ? .5 : p->fraction, 0, p->xyz[0],
									p->kind == 1 ? p->normal : NULL);
			if (!w15_triangle(f, j, a, center) || !w15_triangle(f, a, h, center))
				return 0;
		}
	}
	return 1;
}
/* Near fixtures use source positions and local charts only. An exact tag
 * and an expected solid topology are required before any work is committed. */
static int w15_fixture_id(const struct rt_handoff_asset_record *ha)
{
	if (!strcmp(ha->asset_id, "fixture-wall2-r1"))
		return 1;
	if (!strcmp(ha->asset_id, "fixture-ceiling-r1"))
		return 2;
	if (!strcmp(ha->asset_id, "fixture-ground-r1"))
		return 3;
	if (!strcmp(ha->asset_id, "fixture-ceiling-large-r1"))
		return 4;
	if (!strcmp(ha->asset_id, "fixture-wall3-r1"))
		return 5;
	if (!strcmp(ha->asset_id, "fixture-red-point-light-r1") ||
		!strcmp(ha->asset_id, "fixture-orange-point-light-r1") ||
		!strcmp(ha->asset_id, "fixture-cyan-point-light-r1") ||
		!strcmp(ha->asset_id, "fixture-green-point-light-r1"))
		return 6;
	return 0;
}
static int w15_frame_shader(int type, const char *name)
{
	static const char *frames[] = {"", "levels/b30/devices/light fixtures/shaders/light frame",
								   "levels/a50/devices/light_ceiling/shaders/light fixture metal",
								   "levels/a50/devices/light_ground/shaders/light fixture ground"};
	if (type == 4)
		type = 2;
	else if (type == 5 || type == 6)
		type = 1;
	return name && rt_mesh_refine_tag_hash(name) == rt_mesh_refine_tag_hash(frames[type]);
}
struct w15_caps
{
	unsigned char smooth[2624], type[184], rank[184][3];
	double n[2][3], center[184][3];
};
/* The six columns are ranks of the sorted frame positions, independent
 * of strip order, index base, UV duplication and vertex-fetch order. */
static int w15_column(int r)
{
	static const int rows[6][5] = {{46, 47, 56, 54, 58}, {68, 70, 71, 72, 73}, {78, 80, 90, 91, 92},
								   {79, 81, 93, 94, 95}, {69, 74, 75, 76, 77}, {48, 49, 57, 55, 59}};
	for (int i = 0; i < 6; i++)
		for (int j = 0; j < 5; j++)
			if (r == rows[i][j])
				return i;
	return -1;
}
static int w15_end(int r)
{
	if (r == 73 || r == 77 || r == 92 || r == 95)
		return 1;
	if (r == 54 || r == 55 || r == 78 || r == 79)
		return 2;
	return 0;
}
static int w15_prepare(struct w15_work *ctx, struct w15_caps *caps)
{
	const struct rt_refine_mesh *s = ctx->src;
	uint32_t keys[96], count = 0, solid = 0, cap[2][2], num[2] = {0};
	if (ctx->opaque > 184)
		return 0;
	for (uint32_t t = 0; t < ctx->opaque; t++)
		if (ctx->eligible[t])
		{
			solid++;
			for (int i = 0; i < 3; i++)
			{
				uint32_t key = ctx->weld[s->tris[t * 3 + i]], j = 0;
				while (j < count && keys[j] < key)
					j++;
				if (j < count && keys[j] == key)
					continue;
				if (count == 96)
					return 0;
				memmove(keys + j + 1, keys + j, (count - j) * sizeof(*keys));
				keys[j] = key;
				count++;
			}
		}
	if (ctx->fixture == 1 && (count != 96 || solid != 184))
		return 0;
	/* Wall 3 and the three point housings carry separate area-light
	 * charts. Roll only the metal edges and leave the emitters in place. */
	if (ctx->fixture == 5)
		return count == 72 && solid == 126;
	if (ctx->fixture == 6)
		return count == 86 && solid == 168;
	if ((ctx->fixture == 2 || ctx->fixture == 4) && (count != 32 || solid != 58))
		return 0;
	if (ctx->fixture == 3 && solid != 144 && solid != 116 && solid != 28)
		return 0;
	if (ctx->fixture == 3 && solid == 116)
		return 1; /* separately uploaded mounting bracket */
	for (uint32_t t = 0; t < ctx->opaque; t++)
		if (ctx->eligible[t])
		{
			const uint32_t *ix = s->tris + 3 * t;
			int end = 0;
			if (ctx->fixture == 1)
			{
				int active = 0;
				for (int j = 0; j < 3; j++)
				{
					int r = 0;
					while (keys[r] != ctx->weld[ix[j]])
						r++;
					caps->rank[t][j] = (unsigned char)r;
					active += w15_column(r) >= 0;
					if (!j)
						end = w15_end(r);
					else if (end != w15_end(r))
						end = 0;
				}
				if (active && active != 3)
					return 0;
				if (active)
					caps->type[t] = 3;
			}
			else
			{
				/* The emitting rectangle lies on the front of the .38 x .06 WU
				 * ceiling slot or the .22 x .05 WU swivelling ground head. */
				double lo = 1e9, hi = 0;
				for (int j = 0; j < 3; j++)
				{
					double d2 = 0;
					for (int k = 0; k < 3; k++)
					{
						double delta = (double)s->pos[3 * ix[j] + k] - s->pos[3 * ix[(j + 1) % 3] + k];
						d2 += delta * delta;
					}
					lo = fmin(lo, d2);
					hi = fmax(hi, d2);
				}
				/* The large sibling has a 3x slot facing down. */
				int ceiling = ctx->fixture == 2, large = ctx->fixture == 4;
				double a = large ? 1.14 : ceiling ? .38 : .22, b = large ? .18 : ceiling ? .06 : .05;
				if (fabs(lo - b * b) < .00001 && fabs(hi - a * a - b * b) < .00001 &&
					(large ? -ctx->normal[t][2] : ctx->normal[t][ceiling ? 0 : 2]) > .9)
					end = 1;
			}
			if (end)
			{
				int h = end - 1;
				if (num[h] >= 2)
					return 0;
				cap[h][num[h]++] = t;
				caps->type[t] = (unsigned char)end;
				for (int k = 0; k < 3; k++)
					caps->n[h][k] += ctx->normal[t][k];
			}
		}
	for (int h = 0; h < (ctx->fixture == 1 ? 2 : 1); h++)
	{
		if (num[h] != 2 || v3_unit(caps->n[h]) < 1.999)
			return 0;
		for (int side = 0; side < 2; side++)
		{
			uint32_t t = cap[h][side], other = cap[h][1 - side];
			int hits = 0;
			for (int i = 0; i < 3; i++)
				for (int j = 0; j < 3; j++)
				{
					if (ctx->weld[s->tris[t * 3 + i]] == ctx->weld[s->tris[other * 3 + j]])
					{
						caps->center[t][i] = .5;
						hits++;
					}
				}
			if (hits != 2)
				return 0;
		}
	}
	return 1;
}
static int w15_lattice(struct w15_face *f, const unsigned char *rank, int i, int j)
{
	static const double bulge[6][2] = {{-.004, -.0048}, {.0037, -.0039}, {0, 0},
									   {.0037, .0039},	{-.004, .0048},	 {-.0035, 0}};
	int mult[3] = {6 - i - j, i, j};
	double w[3], p[3] = {0};
	for (int k = 0; k < 3; k++)
	{
		w[k] = mult[k] / 6.;
		for (int q = 0; q < 3; q++)
			p[q] += mult[k] * f->original[k].p[q];
	}
	for (int q = 0; q < 3; q++)
		p[q] /= 6.;
	for (int k = 0; k < 3; k++)
	{
		int a = k, b = (k + 1) % 3;
		if (w15_end(rank[a]) || w15_end(rank[b]))
			continue;
		int l = w15_column(rank[a]), r = w15_column(rank[b]);
		if ((l + 1) % 6 != r)
		{
			if ((r + 1) % 6 != l)
				continue;
			l = r;
		}
		for (int q = 0; q < 2; q++)
			p[q] += 4 * w[a] * w[b] * bulge[l][q];
	}
	return w15_sample(f, w, p, NULL);
}
/* The small ceiling lamp has three lens masks. Both halves use the
 * same normalized 19:3 triangle, rotated around the common diagonal.
 * Columns are long/short barycentric coordinates, lift (WU), then
 * the two local normal slopes. The boundary vertices stay fixed. */
static int w15_ceiling_lenses(struct w15_face *f, const double center[3], const double n[3])
{
	static const double samples[][5] = {
		{ 0.328990469351, 0.671009530649, 0.000000, 0.00000000, 0.00000000 },
		{ 0.206402066041, 0.793597933959, 0.000000, -0.00000000, 0.00000000 },
		{ 0.192283624903, 0.623860099858, 0.000000, -0.00000000, 0.00000000 },
		{ 0.190381274855, 0.432389120806, 0.000000, -0.00000000, -0.00000000 },
		{ 0.201028812246, 0.252781502429, 0.000000, -0.00000000, -0.00000000 },
		{ 0.222357964132, 0.116552142656, 0.000000, -0.00000000, -0.00000000 },
		{ 0.250626205276, 0.047604561879, 0.000000, -0.00000000, -0.00000000 },
		{ 0.280873441321, 0.058036665467, 0.000000, 0.00000000, -0.00000000 },
		{ 0.307792333050, 0.146017981625, 0.000000, 0.00000000, -0.00000000 },
		{ 0.326659550057, 0.296110845604, 0.000000, 0.00000000, -0.00000000 },
		{ 0.334164551153, 0.481979173609, 0.000000, 0.00000000, -0.00000000 },
		{ 0.323910604042, 0.531934777733, 0.002100, 0.04485194, 0.00364737 },
		{ 0.316997610475, 0.683002389525, 0.002100, 0.03985143, 0.02090129 },
		{ 0.218394924918, 0.781605075082, 0.002100, -0.03147285, 0.03216302 },
		{ 0.204469003978, 0.651376377797, 0.002100, -0.04154617, 0.01728918 },
		{ 0.199696009723, 0.497024435031, 0.002100, -0.04499872, -0.00033985 },
		{ 0.204836563552, 0.343146676448, 0.002100, -0.04128030, -0.01791472 },
		{ 0.219071470001, 0.214264966019, 0.002100, -0.03098347, -0.03263471 },
		{ 0.240132263226, 0.130917813013, 0.002100, -0.01574914, -0.04215406 },
		{ 0.264662708308, 0.106387367931, 0.002100, 0.00199496, -0.04495576 },
		{ 0.288753648765, 0.144582787255, 0.002100, 0.01942115, -0.04059334 },
		{ 0.308565967300, 0.239417272701, 0.002100, 0.03375239, -0.02976199 },
		{ 0.320942385144, 0.375778059610, 0.002100, 0.04270488, -0.01418779 },
		{ 0.309648474528, 0.588279344302, 0.000450, 0.26877942, 0.07847053 },
		{ 0.300379484644, 0.699620515356, 0.000450, 0.21659844, 0.17744046 },
		{ 0.235013050748, 0.764986949252, 0.000450, -0.15139037, 0.23554395 },
		{ 0.220778387186, 0.677149431645, 0.000450, -0.23152626, 0.15746616 },
		{ 0.213110253160, 0.561026975643, 0.000450, -0.27469501, 0.05424620 },
		{ 0.213232997497, 0.435160518598, 0.000450, -0.27400401, -0.05763509 },
		{ 0.221127021962, 0.319646794385, 0.000450, -0.22956357, -0.16031396 },
		{ 0.235531910456, 0.232929545910, 0.000450, -0.14846939, -0.23739596 },
		{ 0.254147676014, 0.188854665921, 0.000450, -0.04366952, -0.27657363 },
		{ 0.274001993084, 0.194459463282, 0.000450, 0.06810293, -0.27159159 },
		{ 0.291924780172, 0.248849036175, 0.000450, 0.16900158, -0.22324530 },
		{ 0.305054357598, 0.343339158497, 0.000450, 0.24291624, -0.13925408 },
		{ 0.311294363634, 0.462842865169, 0.000450, 0.27804517, -0.03302856 },
		{ 0.261904761905, 0.500000000000, 0.003600, 0.00000000, 0.00000000 },
		{ 0.428569141349, 0.571430858651, 0.000000, -0.00000000, 0.00000000 },
		{ 0.430749437826, 0.368069955600, 0.000000, -0.00000000, -0.00000000 },
		{ 0.446645657444, 0.190839415859, 0.000000, -0.00000000, -0.00000000 },
		{ 0.473109358953, 0.074841921413, 0.000000, -0.00000000, -0.00000000 },
		{ 0.504899081713, 0.043052198652, 0.000000, 0.00000000, -0.00000000 },
		{ 0.535718481257, 0.101766592046, 0.000000, 0.00000000, -0.00000000 },
		{ 0.559463397530, 0.239355995897, 0.000000, 0.00000000, -0.00000000 },
		{ 0.571430858651, 0.428569141349, 0.000000, 0.00000000, -0.00000000 },
		{ 0.438550746052, 0.561449253948, 0.002100, -0.04444933, 0.00701832 },
		{ 0.440426372278, 0.386505594992, 0.002100, -0.04309260, -0.01296256 },
		{ 0.454101286098, 0.234040894866, 0.002100, -0.03320085, -0.03037604 },
		{ 0.476867003117, 0.134252657285, 0.002100, -0.01673326, -0.04177317 },
		{ 0.504214493876, 0.106905166526, 0.002100, 0.00304856, -0.04489662 },
		{ 0.530727252435, 0.157414928528, 0.002100, 0.02222657, -0.03912774 },
		{ 0.551154101805, 0.275777865466, 0.002100, 0.03700233, -0.02560913 },
		{ 0.561449253948, 0.438550746052, 0.002100, 0.04444933, -0.00701832 },
		{ 0.450871789356, 0.549128210644, 0.000450, -0.27657363, 0.04366952 },
		{ 0.452371338243, 0.409262087367, 0.000450, -0.26813173, -0.08065592 },
		{ 0.463304327718, 0.287367720514, 0.000450, -0.20658304, -0.18900647 },
		{ 0.481505345131, 0.207587784378, 0.000450, -0.10411806, -0.25992197 },
		{ 0.503369455764, 0.185723673745, 0.000450, 0.01896879, -0.27935673 },
		{ 0.524566204358, 0.226105843874, 0.000450, 0.13829863, -0.24346147 },
		{ 0.540897314895, 0.320736110715, 0.000450, 0.23023674, -0.15934568 },
		{ 0.549128210644, 0.450871789356, 0.000450, 0.27657363, -0.04366952 },
		{ 0.500000000000, 0.500000000000, 0.003600, 0.00000000, 0.00000000 },
		{ 0.671009530649, 0.328990469351, 0.000000, -0.00000000, -0.00000000 },
		{ 0.687467522475, 0.172963946534, 0.000000, -0.00000000, -0.00000000 },
		{ 0.712423401563, 0.071830588037, 0.000000, -0.00000000, -0.00000000 },
		{ 0.741688311188, 0.042565678412, 0.000000, 0.00000000, -0.00000000 },
		{ 0.770350121706, 0.090081347303, 0.000000, 0.00000000, -0.00000000 },
		{ 0.793597933959, 0.206402066041, 0.000000, 0.00000000, -0.00000000 },
		{ 0.683002389525, 0.316997610475, 0.002100, -0.03985143, -0.02090129 },
		{ 0.701838476653, 0.179831562188, 0.002100, -0.02622634, -0.03656746 },
		{ 0.728392724314, 0.110821391660, 0.002100, -0.00701832, -0.04444933 },
		{ 0.757012395250, 0.124657643591, 0.002100, 0.01368373, -0.04286905 },
		{ 0.781605075082, 0.218394924918, 0.002100, 0.03147285, -0.03216302 },
		{ 0.699620515356, 0.300379484644, 0.000450, -0.21659844, -0.17744046 },
		{ 0.718762650146, 0.209769894626, 0.000450, -0.10883531, -0.25798232 },
		{ 0.742368019342, 0.186164525430, 0.000450, 0.02405418, -0.27896487 },
		{ 0.764986949252, 0.235013050748, 0.000450, 0.15139037, -0.23554395 },
	};
	static const unsigned char faces[][3] = {
		{4,2,5}, {40,3,13}, {65,47,46}, {1,70,69}, {5,2,6}, {40,13,41},
		{65,46,66}, {1,69,68}, {0,6,2}, {12,41,13}, {45,66,46}, {0,1,44},
		{7,6,0}, {41,12,42}, {66,45,67}, {8,7,0}, {11,42,12}, {44,67,45},
		{9,8,0}, {42,11,43}, {68,67,44}, {10,43,11}, {68,44,1}, {43,10,44},
		{0,44,9}, {9,44,10}, {69,70,75}, {67,68,73}, {65,66,71}, {72,71,66},
		{69,75,74}, {67,72,66}, {69,74,68}, {73,72,67}, {73,68,74}, {74,75,79},
		{72,73,77}, {76,71,72}, {74,79,78}, {77,76,72}, {74,78,73}, {77,73,78},
		{78,79,76}, {76,77,78}, {46,47,54}, {44,45,52}, {42,43,50}, {40,41,48},
		{49,48,41}, {55,54,47}, {42,49,41}, {46,54,53}, {50,49,42}, {46,53,45},
		{51,50,43}, {53,52,45}, {44,51,43}, {44,52,51}, {54,55,63}, {60,52,61},
		{58,50,59}, {48,49,57}, {57,56,48}, {54,63,62}, {57,49,58}, {54,62,61},
		{50,58,49}, {54,61,53}, {51,59,50}, {53,61,52}, {59,51,60}, {52,60,51},
		{62,63,64}, {57,64,56}, {13,3,14}, {11,12,24}, {9,10,22}, {7,8,20},
		{5,6,18}, {16,4,17}, {15,14,3}, {5,17,4}, {13,14,25}, {18,17,5},
		{13,25,12}, {18,6,19}, {24,12,25}, {7,19,6}, {11,24,23}, {20,19,7},
		{11,23,10}, {20,8,21}, {22,10,23}, {9,21,8}, {9,22,21}, {14,15,26},
		{24,25,37}, {22,23,35}, {20,21,33}, {18,19,31}, {16,17,29}, {29,28,16},
		{27,26,15}, {29,17,30}, {14,26,38}, {18,30,17}, {14,38,25}, {31,30,18},
		{37,25,38}, {31,19,32}, {24,37,36}, {20,32,19}, {24,36,23}, {33,32,20},
		{35,23,36}, {33,21,34}, {22,35,34}, {22,34,21}, {39,27,28}, {39,26,27},
		{39,28,29}, {39,29,30}, {39,30,31}, {39,31,32}, {39,32,33}, {39,33,34},
		{39,34,35}, {39,35,36}, {39,36,37}, {39,37,38}, {39,38,26}, {64,57,58},
		{64,58,59}, {64,59,60}, {64,60,61}, {64,61,62},
	};
	int o = !center[0] ? 0 : !center[1] ? 1 : 2;
	int u = (o + 1) % 3, v = (o + 2) % 3;
	double a[3], b[3];
	for (int j = 0; j < 3; j++)
	{
		a[j] = f->original[u].p[j] - f->original[o].p[j];
		b[j] = f->original[v].p[j] - f->original[o].p[j];
	}
	if (fabs(v3_unit(a) - .38) > .0001 || fabs(v3_unit(b) - .06) > .0001)
		return 0;
	int idx[128] = {o, u, v};
	for (size_t i = 0; i < sizeof(samples) / sizeof(samples[0]); i++)
	{
		const double *s = samples[i];
		double w[3], p[3], normal[3];
		/* The right mask is five source texels farther out. Translate
		 * its rings parallel to the diagonal so both halves still weld. */
		double dir = f->original[u].uv[0] > f->original[o].uv[0] ? 1. : -1.;
		double delta = (s[0] - .5) * dir > .12 ? dir * (5. / 231.) : 0.;
		w[u] = s[0] + delta;
		w[v] = s[1] - delta;
		w[o] = fmax(0., 1. - s[0] - s[1]);
		for (int j = 0; j < 3; j++)
		{
			p[j] = w[o] * f->original[o].p[j] + w[u] * f->original[u].p[j] +
				   w[v] * f->original[v].p[j] + s[2] * n[j];
			normal[j] = n[j] + s[3] * a[j] + s[4] * b[j];
		}
		v3_unit(normal);
		idx[3 + i] = w15_sample(f, w, p, normal);
		if (idx[3 + i] < 0)
			return 0;
	}
	for (size_t i = 0; i < sizeof(faces) / sizeof(faces[0]); i++)
		if (!w15_triangle(f, idx[faces[i][0]], idx[faces[i][1]], idx[faces[i][2]]))
			return 0;
	return 1;
}
static int w15_cap_face(struct w15_work *ctx, uint32_t t, struct w15_face *f, const struct w15_caps *caps)
{
	int type = caps->type[t];
	if (ctx->fixture == 2 && type == 1)
		return w15_ceiling_lenses(f, caps->center[t], caps->n[0]);
	if (type == 3)
	{
		int idx[7][7];
		for (int i = 0; i <= 6; i++)
			for (int j = 0; j <= 6 - i; j++)
				idx[i][j] = w15_lattice(f, caps->rank[t], i, j);
		for (int i = 0; i < 6; i++)
			for (int j = 0; j < 6 - i; j++)
			{
				if (!w15_triangle(f, idx[i][j], idx[i + 1][j], idx[i][j + 1]))
					return 0;
				if (i + j + 2 <= 6 && !w15_triangle(f, idx[i + 1][j], idx[i + 1][j + 1], idx[i][j + 1]))
					return 0;
			}
		return 1;
	}
	static const double step[7] = {0, .045, .095, .16, .21, .235, .30};
	static const double depth[7] = {0, .00035, .0013, .00165, .002, .0047, .0054};
	const double *center = caps->center[t], *n = caps->n[type - 1];
	int div = ctx->fixture == 1 ? 6 : 1;
	double scale = ctx->fixture == 4 ? 2.4 : ctx->fixture == 1 ? 1. : .80;
	double mid[3] = {0}, seat[3];
	for (int k = 0; k < 3; k++)
	{
		for (int i = 0; i < 3; i++)
			mid[k] += center[i] * f->original[i].p[k];
		seat[k] = mid[k] - scale * depth[6] * n[k];
	}
	int apex = w15_sample(f, center, seat, n);
	for (int j = 0; j < 3; j++)
	{
		int h = (j + 1) % 3;
		if (center[j] && center[h])
			continue;
		int row[7][7];
		for (int r = 0; r <= 6; r++)
			for (int a = 0; a <= div; a++)
			{
				double w[3], p[3], u = (double)a / div;
				for (int k = 0; k < 3; k++)
				{
					w[k] = center[k] * step[r] + (1 - step[r]) * (k == j ? 1 - u : k == h ? u : 0.);
					double edge = ((div - a) * f->original[j].p[k] + a * f->original[h].p[k]) / div;
					p[k] = edge + (mid[k] - edge) * step[r] - scale * depth[r] * n[k];
				}
				row[r][a] = w15_sample(f, w, p, n);
			}
		for (int a = 0; a < div; a++)
		{
			for (int r = 0; r < 6; r++)
			{
				int x = row[r][a], y = row[r][a + 1], z = row[r + 1][a + 1], q = row[r + 1][a];
				if (!w15_triangle(f, x, y, z) || !w15_triangle(f, x, z, q))
					return 0;
			}
			if (!w15_triangle(f, row[6][a], row[6][a + 1], apex))
				return 0;
		}
	}
	/* For the Covenant slot preserve hard transitions between profile bands.
	 * Vertices are local to each side. Average the two slopes at a rolled edge. */
	if (ctx->fixture != 1)
	{
		double normals[128][3] = {{0}};
		for (uint32_t j = 0; j < f->part.tcount; j++)
		{
			uint32_t *ix = f->ix + 3 * j;
			double g[3];
			v3_tri_area(f->v[ix[0]].p, f->v[ix[1]].p, f->v[ix[2]].p, g);
			v3_unit(g);
			for (int k = 0; k < 3; k++)
				for (int l = 0; l < 3; l++)
					normals[ix[k]][l] += g[l];
		}
		for (uint32_t i = 3; i < f->part.vcount; i++)
			if (v3_unit(normals[i]) > 0)
				memcpy(f->v[i].n, normals[i], sizeof(normals[i]));
	}
	return 1;
}
static int w15_smooth_wall(struct rt_refine_mesh *dst, uint32_t count, const unsigned char *smooth)
{
	/* Smooth by geometric position over coincident UV charts. The fixed
	 * bracket and additive triangles never participate in the filter. */
	if (count != 2624)
		return 0;
	uint32_t *weld = malloc(dst->vcount * sizeof(*weld));
	int *head = malloc(dst->vcount * sizeof(*head)), *next = malloc(3 * count * sizeof(*next));
	double (*normals)[3] = calloc(count, sizeof(*normals));
	int ok = 0;
	if (!weld || !head || !next || !normals || !w15_weld(dst, weld))
		goto end;
	for (uint32_t i = 0; i < dst->vcount; i++)
		head[i] = -1;
	for (uint32_t i = 0; i < count; i++)
	{
		double p[3][3];
		for (int j = 0; j < 3; j++)
		{
			uint32_t slot = i * 3 + j, id = dst->tris[slot], w = weld[id];
			for (int k = 0; k < 3; k++)
				p[j][k] = dst->pos[3 * id + k];
			next[slot] = head[w];
			head[w] = slot;
		}
		v3_tri_area(p[0], p[1], p[2], normals[i]);
		v3_unit(normals[i]);
	}
	for (uint32_t i = 0; i < 3 * count; i++)
	{
		uint32_t id = dst->tris[i];
		if (!smooth[i / 3])
			continue;
		struct rt_refine_vert_d v;
		w15_read(dst, id, &v);
		double n[3] = {0};
		for (int j = head[weld[id]]; j >= 0; j = next[j])
			if (v3_dot(normals[i / 3], normals[j / 3]) > .55)
				for (int k = 0; k < 3; k++)
					n[k] += normals[j / 3][k];
		v3_unit(n);
		memcpy(v.n, n, sizeof(n));
		rtm_vert_reorth_tbn(&v, NULL);
		for (int k = 0; k < 3; k++)
		{
			dst->nrm[3 * id + k] = (float)v.n[k];
			dst->tan[3 * id + k] = (float)v.t[k];
			dst->bin[3 * id + k] = (float)v.b[k];
		}
	}
	ok = 1;
end:
	free(weld);
	free(head);
	free(next);
	free(normals);
	return ok;
}
#ifndef RTM_SEAM_TRACE
#define RTM_SEAM_TRACE(ctx, t, face) ((void)0)
#endif
/* Wave 18. The optical masks share a shader with the metal. Conservatively
 * exclude whole triangles whose UV bounds touch a protected area in the
 * retail bake, including a filter margin. Unknown parts stay stock. */
static int w18_surface(const struct rt_refine_mesh *s, const uint32_t *f, const char *name)
{
	if (!name)
		return 0;
	uint32_t h = rt_mesh_refine_tag_hash(name);
	if (h == rt_mesh_refine_tag_hash("characters/hunter/shaders/hunter arm and legs") ||
		h == rt_mesh_refine_tag_hash("characters/hunter/shaders/hunter arm huge") ||
		h == rt_mesh_refine_tag_hash("characters/floodcombat_human/shaders/floodhuman") ||
		h == rt_mesh_refine_tag_hash("characters/floodcombat elite/shaders/floodcombat elite skin") ||
		h == rt_mesh_refine_tag_hash("characters/floodcarrier/shaders/floodcarrier skin") ||
		h == rt_mesh_refine_tag_hash("characters/flood_infection/shaders/flood_infection") ||
		h == rt_mesh_refine_tag_hash("weapons/plasma grenade/shaders/pg body") ||
		h == rt_mesh_refine_tag_hash("weapons/plasma grenade/shaders/pg button"))
		return 1;
	double x = 256, y = 256, u = 0, v = 0;
	for (int j = 0; j < 3; j++)
	{
		double a = s->uv[f[j] * 2] * 256., b = s->uv[f[j] * 2 + 1] * 256.;
		if (!(a >= 0 && a <= 256 && b >= 0 && b <= 256))
			return 0;
		x = fmin(x, a);
		u = fmax(u, a);
		y = fmin(y, b);
		v = fmax(v, b);
	}
	if (h == rt_mesh_refine_tag_hash("characters/monitor/shaders/monitor"))
		return !(u >= 152 && x <= 226 && v >= 35 && y <= 74) &&
			   !(u >= 152 && x <= 210 && v >= 154 && y <= 207);
	if (h == rt_mesh_refine_tag_hash("characters/sentinel/shaders/sentinel_metal"))
		return !(u >= 239 && v >= 55 && y <= 65) && !(u >= 79 && x <= 121 && v >= 95 && y <= 137) &&
			   !(u >= 175 && v >= 87 && y <= 129) && !(u >= 231 && v >= 167) && !(u >= 191 && v >= 239);
	if (h == rt_mesh_refine_tag_hash("characters/hunter/shaders/fuel_gun"))
		return !(u >= 52 && x <= 132 && v >= 84 && y <= 112);
	if (h == rt_mesh_refine_tag_hash("characters/hunter/shaders/hunter torso"))
		return !(x <= 157 && v >= 45 && y <= 125) && !(u >= 203 && v >= 138);
	if (h == rt_mesh_refine_tag_hash("characters/hunter/shaders/hunter head"))
		return x > 202 || v < 140;
	return 0;
}

/* Wave 19. Only the specific model and shader together opt in. This
 * matters for the world M6D, whose materials are shared with the FP gun. */
static int w19_surface(const struct rt_refine_mesh *s, const uint32_t *f, uint32_t tag, uint32_t h)
{
	uint16_t bone = s->nodes2[2 * f[0]];
	if (tag == rt_mesh_refine_tag_hash("characters/captain/captain") ||
		tag == rt_mesh_refine_tag_hash("characters/captain_ingame/captain_ingame"))
	{
		if (h == rt_mesh_refine_tag_hash("characters/captain/shaders/captain_body"))
			return bone != 9 && bone != 12 && bone != 16 &&
				   (bone < 18 || bone == 30 || bone == 31 ||
					(tag == rt_mesh_refine_tag_hash("characters/captain_ingame/captain_ingame") &&
					 bone <= 19));
		if (h != rt_mesh_refine_tag_hash("characters/captain/shaders/captain_head") || bone != 12)
			return 0;
		/* Only the rear crown, above the ears and behind the eyebrows. */
		for (int j = 0; j < 3; j++)
			if (s->pos[3 * f[j]] > .016f || s->pos[3 * f[j] + 2] < .600f)
				return 0;
		return 1;
	}
	if (tag == rt_mesh_refine_tag_hash("characters/flood_captain/flood_captain"))
	{
		if (h != rt_mesh_refine_tag_hash("characters/flood_captain/shaders/flood_captain") || bone == 2 ||
			bone == 7)
			return 0;
		/* Both the intact and punched head use the same material as the mass. */
		for (int j = 0; j < 3; j++)
		{
			const float *p = s->pos + 3 * f[j];
			if (p[0] > .07f && p[0] < .63f && p[1] > -.09f && p[1] < .46f && p[2] > -.035f && p[2] < .90f)
				return 0;
		}
		return 1;
	}
	if (tag == rt_mesh_refine_tag_hash("characters/elite/elite_corpse/elite_corpse"))
		return h == rt_mesh_refine_tag_hash("characters/elite/shaders/elite arms") ||
			   h == rt_mesh_refine_tag_hash("characters/elite/shaders/elite legs") ||
			   h == rt_mesh_refine_tag_hash("characters/elite/shaders/elite torso");
	if (tag == rt_mesh_refine_tag_hash("weapons/pistol/pistol"))
		return h == rt_mesh_refine_tag_hash("weapons/pistol/fp/shaders/silver") ||
			   h == rt_mesh_refine_tag_hash("weapons/pistol/fp/shaders/black");
	if (tag == rt_mesh_refine_tag_hash("weapons/sniper rifle/sniper rifle"))
		return h == rt_mesh_refine_tag_hash("weapons/sniper rifle/shaders/sniper rifle metal") ||
			   h == rt_mesh_refine_tag_hash("weapons/sniper rifle/shaders/sniper rifle grip");
	if (tag == rt_mesh_refine_tag_hash("weapons/energy sword/energy sword"))
		return h == rt_mesh_refine_tag_hash("weapons/energy sword/shaders/es handle");
	/* Conservative UV extents in 256-unit atlas space including filter padding. */
	double x = 256, y = 256, u = 0, v = 0;
	for (int j = 0; j < 3; j++)
	{
		double a = 256. * s->uv[2 * f[j]], b = 256. * s->uv[2 * f[j] + 1];
		if (!(a >= 0 && a <= 256 && b >= 0 && b <= 256))
			return 0;
		x = fmin(x, a);
		u = fmax(u, a);
		y = fmin(y, b);
		v = fmax(v, b);
	}
	if (tag == rt_mesh_refine_tag_hash("characters/elite/elite_special/elite_special"))
	{
		if (h != rt_mesh_refine_tag_hash("characters/elite/elite_special/shaders/elite special body") ||
			bone >= 22)
			return 0;
		if (bone == 17)
			for (int j = 0; j < 3; j++)
				if (s->pos[3 * f[j] + 2] < .662f)
					return 0;
		return !(u >= 50 && x <= 78 && v >= 110 && y <= 154) &&
			   !(u >= 26 && x <= 50 && v >= 158 && y <= 202) &&
			   !(u >= 178 && x <= 246 && v >= 190 && y <= 242);
	}
	if (tag == rt_mesh_refine_tag_hash("weapons/fuel rod gun/fuel rod gun"))
	{
		if (h == rt_mesh_refine_tag_hash("weapons/fuel rod gun/shaders/fuel rod dull"))
			return 1;
		if (h != rt_mesh_refine_tag_hash("weapons/fuel rod gun/shaders/fuel rod case") &&
			h != rt_mesh_refine_tag_hash("weapons/fuel rod gun/shaders/fuel rod metal"))
			return 0;
		/* The green mask also wraps across the atlas edges. */
		if (x < 2 || y < 2 || u > 254 || v > 254)
			return 0;
		return !(u >= 18 && x <= 106 && y <= 34) && !(u >= 38 && x <= 66 && y <= 66) &&
			   !(u >= 97 && x <= 194 && v >= 86 && y <= 114) && !(u >= 142 && v >= 110 && y <= 146) &&
			   !(u >= 24 && x <= 30 && v >= 126 && y <= 138) &&
			   !(u >= 94 && x <= 150 && v >= 158 && y <= 194) &&
			   !(u >= 29 && x <= 42 && v >= 166 && y <= 202) && !(u >= 126 && v >= 222);
	}
	if (tag == rt_mesh_refine_tag_hash("weapons/flamethrower/flamethrower") ||
		tag == rt_mesh_refine_tag_hash("weapons/flamethrower/fp/fp"))
		return (h == rt_mesh_refine_tag_hash("weapons/flamethrower/shaders/ft gun") ||
				h == rt_mesh_refine_tag_hash("weapons/flamethrower/shaders/ft ammo")) &&
			   !(u >= 81 && x <= 140 && v >= 190 && y <= 234);
	return 0;
}

struct w18_choice
{
	double score;
	uint32_t l, r;
};
static int w18_priority(const void *a, const void *b)
{
	const struct w18_choice *x = a, *y = b;
	if (x->score != y->score)
		return x->score > y->score ? -1 : 1;
	return (x->l > y->l) - (x->l < y->l);
}

/* One plan per matched edge. Rank by actual bend, spending the
 * budget atomically even if the two sides belong to different charts. */
static int w18_select(struct w15_work *ctx, struct w15_edge *edges, uint32_t ne,
					  const struct rt_handoff_lod_tier *lod, double crease, uint32_t tag)
{
	const struct rt_refine_mesh *s = ctx->src;
	if (lod->pn_max_tris <= s->tcount)
		return 0;
	struct w18_choice *choices = malloc(ne / 2 * sizeof(*choices));
	if (!choices)
		return 0;
	uint32_t n = 0;
	for (uint32_t i = 0, j; i < ne; i = j)
	{
		for (j = i + 1; j < ne && !w15_edges(edges + i, edges + j); j++)
		{
		}
		if (j != i + 2)
			continue;
		uint32_t l = edges[i].slot, r = edges[i + 1].slot;
		if (l > r)
		{
			uint32_t tmp = l;
			l = r;
			r = tmp;
		}
		int fitted = ctx->w20_model && ctx->w20_model <= W20_RL && ctx->w20_node >= 0 &&
					 w20_fit(ctx, l, r, lod->max_error_wu);
		if (!fitted)
			w15_pair(ctx, l, r, lod->max_error_wu, crease, 0);
		struct w15_plan *p = ctx->plans + l;
		if (!p->kind)
			continue;
		/* Do not bevel a folded Spec-Ops seam through its authored
		 * normal, even if the geometric winding itself would survive. */
		if (p->kind == 2 && tag == rt_mesh_refine_tag_hash("characters/elite/elite_special/elite_special") &&
			(v3_dot(p->normal, ctx->normal[l / 3]) < .2 || v3_dot(p->normal, ctx->normal[r / 3]) < .2))
		{
			p->kind = ctx->plans[r].kind = 0;
			continue;
		}
		double d[3];
		uint32_t a = s->tris[l], b = s->tris[(l / 3) * 3 + (l + 1) % 3];
		for (int k = 0; k < 3; k++)
		{
			double mid = .5 * (p->xyz[0][k] + p->xyz[1][k]);
			d[k] = mid - .5 * ((double)s->pos[a * 3 + k] + s->pos[b * 3 + k]);
		}
		double score = v3_dot(d, d);
		if (p->kind == 2)
		{
			/* A physical bevel needs a support strip on both sides. Protect
			 * existing bevels on the second pass and spend only on long rims. */
			double length2 = 0;
			for (int k = 0; k < 3; k++)
			{
				double x = (double)s->pos[a * 3 + k] - s->pos[b * 3 + k];
				length2 += x * x;
			}
			score = ctx->actor == 1 && score > 1e-12 ? sqrt(score * length2) * .018 : 0;
		}
		/* Spend the reserved rim budget on creases first, followed by
		 * complete tube sections (including their axial support edges). */
		if (ctx->w20_model && p->kind == 2 && score >= 1e-14)
			score += 2.;
		else if (fitted)
			score += 1. + (ctx->w20_model == W20_RL && (s->pos[3*a] > .15f || s->pos[3*a] < -.25f) ? .5 : 0.);
		choices[n++] = (struct w18_choice){score, l, r};
	}
	qsort(choices, n, sizeof(*choices), w18_priority);
	uint32_t room = lod->pn_max_tris - s->tcount;
	/* Reserve more of a curved shell or organic surface for PN arcs. */
	uint32_t rim = room / 6;
	if (tag == rt_mesh_refine_tag_hash("characters/monitor/monitor"))
		rim = room / 4;
	if (tag == rt_mesh_refine_tag_hash("characters/hunter/hunter") ||
		tag == rt_mesh_refine_tag_hash("characters/elite/elite_special/elite_special"))
		rim = room / 2;
	if (tag == rt_mesh_refine_tag_hash("characters/sentinel/sentinel") ||
		tag == rt_mesh_refine_tag_hash("weapons/energy sword/energy sword") ||
		tag == rt_mesh_refine_tag_hash("weapons/pistol/pistol") ||
		tag == rt_mesh_refine_tag_hash("weapons/sniper rifle/sniper rifle") ||
		tag == rt_mesh_refine_tag_hash("weapons/flamethrower/flamethrower") ||
		tag == rt_mesh_refine_tag_hash("weapons/flamethrower/fp/fp"))
		rim = room;
	if (ctx->w20_model)
		rim = ctx->w20_model == W20_RL && ctx->w20_node == 3 ? room / 4 :
				ctx->w20_model <= W20_RL ? room / 2 : room / 3;
	memset(ctx->eligible, 0, s->tcount);
	for (uint32_t i = 0; i < n; i++)
	{
		uint32_t l = choices[i].l, r = choices[i].r;
		int bevel = ctx->plans[l].kind == 2;
		/* A rolled rim adds two lip triangles to each side of a split. */
		uint32_t cost = bevel ? 16 : (ctx->plans[l].w20_lip ? 6 : 2);
		if (cost > room || choices[i].score < 1e-14 ||
			(bevel && (rim < cost || ctx->eligible[l / 3] || ctx->eligible[r / 3])))
			ctx->plans[l].kind = ctx->plans[r].kind = 0;
		else
		{
			room -= cost;
			if (bevel)
			{
				rim -= cost;
				ctx->eligible[l / 3] = ctx->eligible[r / 3] = 1;
			}
		}
	}
	free(choices);
	return 1;
}

static int w18_face(struct w15_face *f, const struct w15_plan *p)
{
	if (p[0].kind == 2 || p[1].kind == 2 || p[2].kind == 2)
		return w15_emit(f, p);
	int m[3] = {-1, -1, -1}, n = 0, start = 0;
	for (int j = 0; j < 3; j++)
		if (p[j].kind)
		{
			m[j] = w15_edge_vertex(f, j, .5, 0, p[j].xyz[0], p[j].normal);
			if (p[j].w20_lip)
			{
				double z = p[j].inset;
				int support = w15_edge_vertex(f, j, .5 - z * p[j].projection, z, p[j].xyz[1], NULL);
				if (!w15_triangle(f, j, m[j], support) ||
					!w15_triangle(f, m[j], (j + 1) % 3, support))
					return 0;
				m[j] = support;
			}
			n++;
		}
	if (!n)
		return w15_triangle(f, 0, 1, 2);
	if (n == 3)
		return w15_triangle(f, 0, m[0], m[2]) && w15_triangle(f, 1, m[1], m[0]) &&
			   w15_triangle(f, 2, m[2], m[1]) && w15_triangle(f, m[0], m[1], m[2]);
	while (m[start] < 0 || m[(start + 2) % 3] >= 0)
		start++;
	int a = start, b = (a + 1) % 3, c = (a + 2) % 3;
	if (!w15_triangle(f, a, m[a], c))
		return 0;
	if (n == 1)
		return w15_triangle(f, m[a], b, c);
	return w15_triangle(f, m[a], b, m[b]) && w15_triangle(f, m[a], m[b], c);
}

/* Keep stock indices shared across incident triangles. A midpoint still
 * needs its own UV/tangent record on each side of a chart boundary. */
static void w18_index(struct rt_refine_mesh *d, const struct w15_face *f, const uint32_t *src,
					  uint32_t *map)
{
	uint32_t base = d->vcount - f->part.vcount, count = base, ids[12];
	for (uint32_t i = 0; i < f->part.vcount; i++)
	{
		if (i < 3 && map[src[i]])
		{
			ids[i] = map[src[i]] - 1;
			continue;
		}
		if (i < 3)
			map[src[i]] = count + 1;
		ids[i] = count;
		uint32_t from = base + i;
		if (from != count)
		{
			memcpy(d->pos + 3 * count, d->pos + 3 * from, 3 * sizeof(float));
			memcpy(d->nrm + 3 * count, d->nrm + 3 * from, 3 * sizeof(float));
			memcpy(d->tan + 3 * count, d->tan + 3 * from, 3 * sizeof(float));
			memcpy(d->bin + 3 * count, d->bin + 3 * from, 3 * sizeof(float));
			memcpy(d->uv + 2 * count, d->uv + 2 * from, 2 * sizeof(float));
			memcpy(d->nodes2 + 2 * count, d->nodes2 + 2 * from, 2 * sizeof(uint16_t));
			memcpy(d->weights2 + 2 * count, d->weights2 + 2 * from, 2 * sizeof(float));
		}
		count++;
	}
	d->vcount = count;
	for (uint32_t j = 3 * (d->tcount - f->part.tcount); j < 3 * d->tcount; j++)
		d->tris[j] = ids[d->tris[j] - base];
}

/* MA5B Gen-2 world geometry experiment (Astra 039, Binary v1).
 * Default (HALO_MA5B_GEN2_VARIANT unset or "wave20") leaves Wave 20 untouched.
 * When set to "enhanced" or "reference", validates both node0.bin and node2.bin
 * as a pair before overriding Near rigid non-FP nodes 0 (706 tris) and 2 (42 tris). */
static int ma5b_gen2_check_pair(const char *dir, unsigned tier_id)
{
	static const uint32_t expected[2][2][3] = {
		{ { 16049u, 25518u, 706u }, { 975u, 1492u, 42u } },
		{ { 99988u, 184608u, 706u }, { 5854u, 10692u, 42u } }
	};
	static const unsigned nodes[2] = { 0u, 2u };
	const char *sub = (tier_id == 1u) ? "enhanced" : "reference";
	int i;

	if (!dir || !dir[0] || tier_id < 1u || tier_id > 2u)
		return 0;
	for (i = 0; i < 2; i++)
	{
		char path[512];
		uint32_t h[8];
		FILE *fp;
		unsigned n = nodes[i];
		uint32_t op_exp = expected[tier_id - 1u][i][1] - (n ? 0u : 7u);

		snprintf(path, sizeof(path), "%s/%s/node%u.bin", dir, sub, n);
		fp = fopen(path, "rb");
		if (!fp)
			return 0;
		if (fread(h, sizeof(h), 1, fp) != 1 || memcmp(h, "MA5B", 4) != 0 ||
			h[1] != 1u || h[2] != tier_id || h[3] != n ||
			h[4] != expected[tier_id - 1u][i][0] || h[5] != expected[tier_id - 1u][i][1] ||
			h[6] != op_exp || h[7] != expected[tier_id - 1u][i][2])
		{
			fclose(fp);
			return 0;
		}
		fclose(fp);
	}
	return 1;
}

static int ma5b_gen2_load_v1(FILE *fp, unsigned tier_id, unsigned node, const uint16_t ids[3],
	struct rt_refine_mesh *out, uint32_t *opaque)
{
	static const uint32_t expected[2][2][2] = {
		{ { 16049u, 25518u }, { 975u, 1492u } },
		{ { 99988u, 184608u }, { 5854u, 10692u } }
	};
	struct rt_refine_mesh m;
	uint32_t h[8], nv, nt, op, i;
	unsigned counts[3] = { 0u, 0u, 0u };

	rt_refine_mesh_init(&m);
	if (!fp || !out || !ids || !opaque || tier_id < 1u || tier_id > 2u || (node && node != 2u) ||
		fread(h, sizeof(h), 1, fp) != 1 || memcmp(h, "MA5B", 4) != 0 ||
		h[1] != 1u || h[2] != tier_id || h[3] != node || h[7] != (node ? 42u : 706u))
		return 0;
	nv = h[4];
	nt = h[5];
	op = h[6];
	if (nv != expected[tier_id - 1u][node / 2u][0] || nt != expected[tier_id - 1u][node / 2u][1] ||
		op != nt - (node ? 0u : 7u))
		return 0;
	if (!rt_refine_mesh_reserve(&m, nv, nt))
		goto fail;
	m.vcount = nv;
	m.tcount = nt;
	for (i = 0; i < nv; ++i)
	{
		float v[12], nn = 0.0f, tt = 0.0f, d = 0.0f;
		int j;

		if (fread(v, sizeof(v), 1, fp) != 1)
			goto fail;
		for (j = 0; j < 12; ++j)
			if (!isfinite(v[j]) || fabsf(v[j]) > 4.0f)
				goto fail;
		for (j = 0; j < 3; ++j)
		{
			int a = (j + 1) % 3, b = (j + 2) % 3;
			nn += v[j + 3] * v[j + 3];
			tt += v[j + 6] * v[j + 6];
			d += v[j + 3] * v[j + 6];
			m.pos[3 * i + j] = v[j];
			m.nrm[3 * i + j] = v[j + 3];
			m.tan[3 * i + j] = v[j + 6];
			m.bin[3 * i + j] = v[9] * (v[3 + a] * v[6 + b] - v[3 + b] * v[6 + a]);
		}
		if (fabsf(v[9]) != 1.0f || fabsf(nn - 1.0f) > 1e-5f ||
			fabsf(tt - 1.0f) > 1e-5f || fabsf(d) > 1e-5f)
			goto fail;
		m.uv[2 * i] = v[10];
		m.uv[2 * i + 1] = v[11];
		m.nodes2[2 * i] = 0u;
		m.nodes2[2 * i + 1] = 0u;
		m.weights2[2 * i] = 1.0f;
		m.weights2[2 * i + 1] = 0.0f;
	}
	if (fread(m.tris, sizeof(uint32_t), 3 * nt, fp) != 3 * nt ||
		fread(m.mats, sizeof(uint16_t), nt, fp) != nt)
		goto fail;
	for (i = 0; i < 3 * nt; ++i)
		if (m.tris[i] >= nv)
			goto fail;
	for (i = 0; i < nt; ++i)
	{
		uint16_t slot = m.mats[i];
		if (slot > 2u || (slot < 2u) != (i < op) || fgetc(fp) != (int)(i < op))
			goto fail;
		counts[slot]++;
		m.mats[i] = ids[slot];
	}
	if (!counts[0] || !counts[1] || fgetc(fp) != EOF || ferror(fp))
		goto fail;
	*out = m;
	*opaque = op;
	return 1;
fail:
	rt_refine_mesh_free(&m);
	return 0;
}

static int ma5b_gen2_try_override(struct rt_refine_upgrade *out, const struct rt_refine_skinned_input *in,
	int tier)
{
	const char *var = getenv("HALO_MA5B_GEN2_VARIANT");
	const char *dir = getenv("HALO_MA5B_GEN2_DIR");
	unsigned tier_id = 0u, node;
	uint16_t ids[3] = { 0xFFFFu, 0xFFFFu, 0xFFFFu };
	int found[3] = { 0, 0, 0 };
	uint32_t h_grip, h_gun, h_disp, t, op = 0u;
	struct rt_refine_mesh mesh;
	char path[512];
	FILE *fp;

	if (!var || !var[0] || !out || !in || tier != RT_REFINE_TIER_NEAR || in->is_fp_model)
		return 0;
	if (strcmp(var, "enhanced") == 0)
		tier_id = 1u;
	else if (strcmp(var, "reference") == 0)
		tier_id = 2u;
	else
		return 0;
	if (in->model_tag_hash != rt_mesh_refine_tag_hash("weapons/assault rifle/assault rifle"))
		return 0;
	if (in->node_index != 0 && in->node_index != 2)
		return 0;
	node = (unsigned)in->node_index;
	if (in->triangle_count != (node ? 42u : 706u))
		return 0;
	if (!in->material_name_fn)
		return 0;
	if (!dir || !dir[0])
		dir = "build/handoff/ma5b-gen2";
	if (!ma5b_gen2_check_pair(dir, tier_id))
		return 0;

	h_grip = rt_mesh_refine_tag_hash("weapons/assault rifle/fp/shaders/grip");
	h_gun  = rt_mesh_refine_tag_hash("weapons/assault rifle/fp/shaders/gun");
	h_disp = rt_mesh_refine_tag_hash("weapons/assault rifle/fp/shaders/display");
	for (t = 0; t < out->mesh.tcount; ++t)
	{
		uint16_t mid = out->mesh.mats[t];
		const char *mname = in->material_name_fn(mid, in->material_name_user);
		uint32_t mh;
		if (!mname || !mname[0])
			continue;
		mh = rt_mesh_refine_tag_hash(mname);
		if (mh == h_grip) { ids[0] = mid; found[0] = 1; }
		else if (mh == h_gun) { ids[1] = mid; found[1] = 1; }
		else if (mh == h_disp) { ids[2] = mid; found[2] = 1; }
	}
	if (!found[0] || !found[1] || (node == 0u && !found[2]))
		return 0;
	if (node == 2u && !found[2])
		ids[2] = ids[1];

	snprintf(path, sizeof(path), "%s/%s/node%u.bin", dir,
		(tier_id == 1u) ? "enhanced" : "reference", node);
	fp = fopen(path, "rb");
	if (!fp)
		return 0;
	rt_refine_mesh_init(&mesh);
	if (!ma5b_gen2_load_v1(fp, tier_id, node, ids, &mesh, &op))
	{
		fclose(fp);
		return 0;
	}
	fclose(fp);
	rt_refine_mesh_free(&out->mesh);
	out->mesh = mesh;
	out->opaque_count = op;
	out->new_tris = mesh.tcount;
	return 1;
}

static int w15_apply(struct rt_refine_upgrade *out, const struct rt_refine_skinned_input *in,
					 const struct rt_handoff_lod_tier *lod, int pn, int fixture, int actor)
{
	struct w15_work ctx = {.src = &out->mesh, .opaque = out->opaque_count, .fixture = fixture, .actor = actor};
	const struct rt_refine_mesh *s = ctx.src;
	ctx.longsword = in->model_tag_hash == rt_mesh_refine_tag_hash("vehicles/fighterbomber/fighterbomber");
	uint32_t nt = s->tcount, nv = s->vcount, op = 0, ne = 3 * nt, no = 0;
	if (!nt || (actor < 2 && nt != in->triangle_count) || nt > 20000 || nv > 60000 || !lod || !lod->pn_max_tris ||
		s->has_ao)
		return 0;
	struct w15_edge *edges = malloc(ne * sizeof(*edges));
	uint32_t *open = malloc(ne * sizeof(*open));
	int ok = 0;
	if (actor && !in->is_fp_model)
		ctx.w20_model = w20_model_id(in->model_tag_hash);
	ctx.w20_node = in->node_index;
	if (ctx.w20_model && nv)
		for (int k = 0; k < 3; k++)
		{
			ctx.w20_lo[k] = ctx.w20_hi[k] = s->pos[k];
			for (uint32_t j = 1; j < nv; j++)
			{
				ctx.w20_lo[k] = fmin(ctx.w20_lo[k], s->pos[3 * j + k]);
				ctx.w20_hi[k] = fmax(ctx.w20_hi[k], s->pos[3 * j + k]);
			}
		}
	ctx.normal = calloc(nt, sizeof(*ctx.normal));
	ctx.eligible = calloc(nt, 1);
	ctx.weld = malloc(nv * sizeof(*ctx.weld));
	ctx.plans = calloc(ne, sizeof(*ctx.plans));
	if (!edges || !open || !ctx.normal || !ctx.eligible || !ctx.weld || !ctx.plans ||
		!w15_weld(s, ctx.weld))
		goto done;
	for (uint32_t t = 0; t < nt; t++)
	{
		const char *name =
			in->material_name_fn ? in->material_name_fn(s->mats[t], in->material_name_user) : NULL;
		const uint32_t *f = s->tris + 3 * t;
		double p[3][3];
		int rigid = 1;
		for (int j = 0; j < 3; j++)
		{
			if (s->nodes2[2 * f[j]] != s->nodes2[2 * f[0]] || s->weights2[2 * f[j]] != 1.f)
				rigid = 0;
			for (int k = 0; k < 3; k++)
				p[j][k] = s->pos[3 * f[j] + k];
			uint32_t a = ctx.weld[f[j]], b = ctx.weld[f[(j + 1) % 3]];
			edges[3 * t + j] = (struct w15_edge){a < b ? a : b, a < b ? b : a, 3 * t + j};
		}
		v3_tri_area(p[0], p[1], p[2], ctx.normal[t]);
		if (v3_unit(ctx.normal[t]) < 1e-14)
			goto done;
		ctx.eligible[t] =
			rigid && t < ctx.opaque && name &&
			(!rtm_shader_skip_generic_decl(name) ||
			 rt_mesh_refine_tag_hash(name) ==
				 rt_mesh_refine_tag_hash("levels/b30/devices/light fixtures/shaders/light frame"));
		if (actor)
		{
			/* Protect folded or ambiguous faces. */
			double sign = 0;
			for (int j = 0; j < 3; j++)
			{
				const float *n = s->nrm + 3*f[j];
				double dot = 0;
				for (int k = 0; k < 3; k++)
					dot += ctx.normal[t][k]*n[k];
				if (!j)
					sign = dot < 0 ? -1 : 1;
				if (dot*sign < .16)
					rigid = 0;
			}
			/* The generic "ammo" heuristic puts the solid fuel tank in
			 * the cutout pass. Its retail base has alpha 255 throughout.
			 * Retain that pass and require the exact model and shader. */
			uint32_t shader = name ? rt_mesh_refine_tag_hash(name) : 0;
			int tank = shader == rt_mesh_refine_tag_hash("weapons/flamethrower/shaders/ft ammo");
			ctx.eligible[t] = rigid && name &&
				((t < ctx.opaque && w18_surface(s, f, name)) ||
				 ((t < ctx.opaque || tank) && w19_surface(s, f, in->model_tag_hash, shader)));
		}
		if (ctx.w20_model)
			ctx.eligible[t] = rigid && t < ctx.opaque && w20_surface(s, f, ctx.w20_model, name);
		if (fixture)
			ctx.eligible[t] = rigid && t < ctx.opaque && w15_frame_shader(fixture, name);
	}
	struct w15_caps caps = {0};
	if (fixture)
	{
		if (!w15_prepare(&ctx, &caps))
			goto done;
		for (uint32_t t = 0; t < ctx.opaque; t++)
			if (fixture == 1 || caps.type[t])
				ctx.eligible[t] = 0;
	}
	qsort(edges, ne, sizeof(*edges), w15_edges);
	double crease = cos(lod->crease_angle_deg * RT_REFINE_PI / 180.);
	if (actor)
	{
		if (!w18_select(&ctx, edges, ne, lod, crease, in->model_tag_hash))
			goto done;
		memset(ctx.weld, 0, sizeof(*ctx.weld) * nv);
	}
	else
	{
		for (uint32_t i = 0, j; i < ne; i = j)
		{
			for (j = i + 1; j < ne && !w15_edges(edges + i, edges + j); j++)
			{
			}
			if (j == i + 1)
				open[no++] = edges[i].slot;
			if (j == i + 2)
				w15_pair(&ctx, edges[i].slot, edges[i + 1].slot, lod->max_error_wu, crease, pn);
		}
		w15_stitch(&ctx, open, no);
	}

	for (uint32_t t = 0; t < nt; t++)
	{
		struct w15_face f;
		f.part = (struct rtm_subpart_d){.verts = f.v, .tris = f.ix, .vcount = 3, .mat_id = s->mats[t]};
		memcpy(f.normal, ctx.normal[t], sizeof(f.normal));
		for (int j = 0; j < 3; j++)
		{
			w15_read(s, s->tris[t * 3 + j], &f.original[j]);
			f.v[j] = f.original[j];
			for (int k = 0; k < 3; k++)
				f.w[j][k] = (j == k);
		}
		if (fixture && t < ctx.opaque && caps.type[t])
		{
			if (!w15_cap_face(&ctx, t, &f, &caps))
				goto done;
			if (fixture == 1)
			{
				if (ctx.dst.tcount + f.part.tcount > 2624)
					goto done;
				memset(caps.smooth + ctx.dst.tcount, 1, f.part.tcount);
			}
		}
		else if (actor)
		{
			if (!w18_face(&f, ctx.plans + 3 * t))
				goto done;
		}
		else if (!w15_emit(&f, ctx.plans + 3 * t))
			goto done;
		if (ctx.dst.tcount + f.part.tcount > lod->pn_max_tris ||
			!rtm_append_subpart_to_mesh(&ctx.dst, &f.part, RT_REFINE_WINDING_KEEP))
			goto done;
		if (t < ctx.opaque)
			op = ctx.dst.tcount;
		if (actor)
			w18_index(&ctx.dst, &f, s->tris + 3 * t, ctx.weld);
		RTM_SEAM_TRACE(&ctx, t, &f);
	}
	if (fixture == 1 && !w15_smooth_wall(&ctx.dst, op, caps.smooth))
		goto done;
	if (ctx.dst.tcount <= nt)
		goto done;
	for (int k = 0; k < 3; k++)
	{
		float lo = s->pos[k], hi = lo, a = ctx.dst.pos[k], b = a;
		for (uint32_t i = 1; i < nv; i++)
		{
			lo = fminf(lo, s->pos[3 * i + k]);
			hi = fmaxf(hi, s->pos[3 * i + k]);
		}
		for (uint32_t i = 1; i < ctx.dst.vcount; i++)
		{
			float x = ctx.dst.pos[3 * i + k];
			if (!isfinite(x))
				goto done;
			a = fminf(a, x);
			b = fmaxf(b, x);
		}
		if (a != lo || b != hi)
			goto done;
	}
	rt_refine_mesh_free(&out->mesh);
	out->mesh = ctx.dst;
	out->opaque_count = op;
	ok = 1;
done:
	if (!ok)
		rt_refine_mesh_free(&ctx.dst);
	free(open);
	free(edges);
	free(ctx.weld);
	free(ctx.plans);
	free(ctx.eligible);
	free(ctx.normal);
	return ok;
}

static int rtm_build_recipe_internal(
	int recipe_id,
	const struct rt_handoff_asset_record *ha,
	int tier,
	const struct rt_refine_skinned_input *in,
	struct rt_refine_upgrade *out)
{
	if (!in || !out || !in->positions || !in->indices || !in->tri_materials ||
		!in->vertex_count || !in->triangle_count)
		return 0;
	const struct rt_refine_recipe_info *info = rt_mesh_refine_recipe_info(recipe_id);
	int is_ghost_recipe = (recipe_id == (int)RT_HANDOFF_RECIPE_GHOST_R7);
	int is_authored_fp_recipe = (recipe_id == (int)RT_HANDOFF_RECIPE_PISTOL_R42 ||
		recipe_id == (int)RT_HANDOFF_RECIPE_SNIPER_R9);
	if (recipe_id == RT_RECIPE_CHIEF_R15)
		return 0;
	if (!info && !is_ghost_recipe && !is_authored_fp_recipe)
	{
		if (ha && (ha->flags & RT_HANDOFF_ASSET_ROUTE_DEDICATED) != 0u)
		{
			memset(out, 0, sizeof(*out));
			out->mesh_id = in->mesh_id;
			out->recipe_id = recipe_id;
			out->recipe_name = ha->asset_id[0] ? ha->asset_id : "dedicated";
			out->expected_provider = out->recipe_name;
			out->actual_provider = "retail";
			out->degraded = 1;
			out->degraded_reason = "missing_dedicated_dispatch";
			out->node_index = in->has_mesh_meta ? in->node_index : -1;
			snprintf(out->refine_log, sizeof(out->refine_log),
				"rt_refine: tag=%.96s expected_provider=%.48s actual_provider=retail degraded=1 reason=missing_dedicated_dispatch node=%d",
				ha->tag_path[0] ? ha->tag_path : "mesh", out->expected_provider, out->node_index);
		}
		return 0;
	}

	if (!ha && !rtm_recipe_is_generic(recipe_id))
	{
		if (is_ghost_recipe || is_authored_fp_recipe)
			ha = rtm_handoff_find_by_recipe((uint32_t)recipe_id);
		else
			ha = rt_mesh_refine_handoff_for_recipe(recipe_id);
	}
	if (ha && (ha->flags & RT_HANDOFF_ASSET_ROUTE_DEDICATED) != 0u &&
		!rt_mesh_refine_has_dedicated_dispatch(ha->recipe_kind, ha->recipe_version))
	{
		memset(out, 0, sizeof(*out));
		out->mesh_id = in->mesh_id;
		out->recipe_id = recipe_id;
		out->recipe_name = ha->asset_id[0] ? ha->asset_id : "dedicated";
		out->expected_provider = out->recipe_name;
		out->actual_provider = "retail";
		out->degraded = 1;
		out->degraded_reason = "missing_dedicated_dispatch";
		out->node_index = in->has_mesh_meta ? in->node_index : -1;
		snprintf(out->refine_log, sizeof(out->refine_log),
			"rt_refine: tag=%.96s expected_provider=%.48s actual_provider=retail degraded=1 reason=missing_dedicated_dispatch node=%d",
			ha->tag_path[0] ? ha->tag_path : "mesh", out->expected_provider, out->node_index);
		return 0;
	}
	const struct rt_handoff_lod_tier *ha_lod =
		(ha && tier >= 0 && tier < (int)RT_HANDOFF_LOD_TIERS) ? &ha->lods[tier] : NULL;
	uint32_t opaque_in = (in->opaque_count <= in->triangle_count) ? in->opaque_count : in->triangle_count;
	int is_skinned = (in->skin_words != NULL && in->node_count > 0u && in->node_count <= 64u);
	int requires_skinned = ha ? ((ha->flags & RT_HANDOFF_ASSET_REQUIRES_SKINNED) != 0u) : (info ? info->requires_skinned : 0);
	if (requires_skinned && !is_skinned)
		return 0;

	memset(out, 0, sizeof(*out));
	rt_refine_mesh_init(&out->mesh);
	out->mesh_id = in->mesh_id;
	out->recipe_id = recipe_id;
	out->recipe_name = (ha && ha->asset_id[0] && (rtm_recipe_is_generic(recipe_id) || is_ghost_recipe))
		? ha->asset_id : (is_ghost_recipe ? "ghost_r7" : (info ? info->name : (ha ? ha->asset_id : "mesh")));
	out->lod = tier;
	out->node_index = in->has_mesh_meta ? in->node_index : -1;
	out->skinned = is_skinned;
	out->old_tris = in->triangle_count;
	out->min_area_ratio = 1.0;
	if (is_skinned && in->inverses)
	{
		out->node_count = in->node_count;
		memcpy(out->inverses, in->inverses, (size_t)in->node_count * 12u * sizeof(float));
	}

	int shared = ha && (recipe_id == RT_RECIPE_GENERIC_BEVEL || recipe_id == RT_RECIPE_GENERIC_PN) &&
		(rtm_str_prefix_ci(ha->asset_id,"seam-") || rtm_str_prefix_ci(ha->asset_id,"fixture-"));
	int actor = shared && rtm_str_prefix_ci(ha->asset_id, "seam-actor-");
	if (actor && (ha->flags & RT_HANDOFF_ASSET_REQUIRES_SKINNED) && !is_skinned)
		return 0;
	if (shared && ((tier != RT_REFINE_TIER_NEAR && !(actor && tier == RT_REFINE_TIER_MID)) ||
		!in->has_mesh_meta ||
		in->model_tag_hash != rt_mesh_refine_tag_hash(ha->tag_path) || !ha_lod ||
		ha_lod->pn_subdiv_mode != 2u))
		return 0;

	/* Gather all distinct (mat_id, orig_opaque) subparts and classify destination
	 * opacity bucket (opaque vs alpha-tested/transparent) independently of Halo's
	 * default not_alpha_tested==0 flag on solid shader_model tags. */
	struct rtm_subpart_entry entries[128];
	uint32_t entry_count = 0u;
	for (int src_pass = 0; src_pass < 2; src_pass++)
	{
		uint32_t tb = (src_pass == 0) ? 0u : opaque_in;
		uint32_t te = (src_pass == 0) ? opaque_in : in->triangle_count;
		if (tb >= te) continue;
		uint16_t mats[64];
		uint32_t nmat = rtm_collect_distinct_mats(in->tri_materials, tb, te, mats);
		for (uint32_t mi = 0u; mi < nmat && entry_count < 128u; mi++)
		{
			uint16_t mat_id = mats[mi];
			const char *sname = in->material_name_fn ? in->material_name_fn((uint32_t)mat_id, in->material_name_user) : "";
			if (!sname) sname = "";
			struct rtm_subpart_entry *e = &entries[entry_count++];
			e->mat_id = mat_id;
			e->tb = tb;
			e->te = te;
			e->orig_opaque = (src_pass == 0);
			rtm_classify_subpart_opacity(in, mat_id, sname, e->orig_opaque, &e->is_transparent, &e->dst_opaque);
		}
	}

	/* Guard: authored replacements with RT_HANDOFF_ASSET_NO_GENERIC_BEVEL NEVER invoke
	 * legacy rtm_subpart_hard_surface_bevel(); dispatch strictly to their native provider
	 * or fall back cleanly to retail (return 0). */
	if (ha && (ha->flags & RT_HANDOFF_ASSET_NO_GENERIC_BEVEL) != 0u)
	{
#if defined(HALO_VULKAN) || defined(RT_FP_RECIPES_LINKED)
		if (ha->recipe_kind == RT_HANDOFF_RECIPE_PISTOL_R42 ||
			ha->recipe_kind == RT_HANDOFF_RECIPE_SNIPER_R9)
		{
			if (!rtm_build_authored_fp_weapon_node(ha, in, entries, entry_count, out))
			{
				char saved_log[sizeof(out->refine_log)];
				const char *saved_exp = out->expected_provider;
				const char *saved_act = out->actual_provider;
				const char *saved_rsn = out->degraded_reason;
				int saved_deg = out->degraded;
				memcpy(saved_log, out->refine_log, sizeof(saved_log));
				rt_refine_upgrade_free(out);
				memcpy(out->refine_log, saved_log, sizeof(saved_log));
				out->expected_provider = saved_exp;
				out->actual_provider = saved_act;
				out->degraded_reason = saved_rsn;
				out->degraded = saved_deg;
				return 0;
			}
			return 1;
		}
#endif
		rt_refine_upgrade_free(out);
		return 0;
	}

	uint16_t pilot_body_mat = 0xFFFFu;
	int pilot_already_has_visor_glass = 0;
	int used_ghost_r7_dedicated = 0;
	int used_ghost_r7_fallback = 0;
	const char *ghost_fallback_reason = NULL;
	int used_rock_study = 0;
	int used_trellis_rock = 0;
	int used_pickups_r3 = 0;
	int used_health_pack_r3 = 0;
	int used_marine_r7_helmet = 0;
	int used_marine_r8_helmet = 0;
	int marine_r8_fallback = 0;
	uint32_t marine_r8_fallback_tris = 0u;
	int used_elite_r1_geo = 0;
	int elite_r1_fallback = 0;
	int used_grunt_r1_geo = 0;
	int grunt_r1_fallback = 0;
	const char *first_solid_shader = NULL;

	/* Output Pass 0: opaque subparts -> record out->opaque_count
	 * Output Pass 1: alpha-tested cutouts & transparent subparts */
	for (int dst_pass = 0; dst_pass < 2; dst_pass++)
	{
		int want_opaque = (dst_pass == 0);
		for (uint32_t ei = 0u; ei < entry_count; ei++)
		{
			const struct rtm_subpart_entry *e = &entries[ei];
			if (e->dst_opaque != want_opaque)
				continue;
			uint16_t mat_id = e->mat_id;
			const char *sname = in->material_name_fn ? in->material_name_fn((uint32_t)mat_id, in->material_name_user) : "";
			if (!sname) sname = "";

			if (recipe_id == RT_RECIPE_PILOT)
			{
				if (rtm_str_contains_ci(sname, "pilot_body") && pilot_body_mat == 0xFFFFu)
					pilot_body_mat = mat_id;
				if (rtm_str_contains_ci(sname, "pilot_visor_r4_glass"))
					pilot_already_has_visor_glass = 1;
			}

			struct rtm_subpart_d sp;
			if (!rtm_extract_subpart_range(in, e->tb, e->te, mat_id, e->dst_opaque, actor, &sp))
				continue;

			int solid_surface = !e->is_transparent;
			int ref_ok = 1;
			if (solid_surface && !first_solid_shader && sname[0])
				first_solid_shader = sname;

			if (recipe_id == RT_RECIPE_MARINE_ARMORED ||
				recipe_id == RT_RECIPE_MARINE_FIELD ||
				recipe_id == RT_RECIPE_CREWMAN)
			{
				if (solid_surface && !rtm_shader_skip_generic(sname))
				{
					int pn_mode = ha_lod ? (int)ha_lod->pn_subdiv_mode : ((tier <= 0) ? 2 : ((tier == 1) ? 1 : 0));
					uint32_t pn_max = (ha_lod && ha_lod->pn_max_tris > 0u) ? ha_lod->pn_max_tris : 16000u;
					if (recipe_id == RT_RECIPE_MARINE_ARMORED && is_skinned &&
						(tier == RT_REFINE_TIER_NEAR || tier == RT_REFINE_TIER_MID) &&
						rtm_is_exact_marine_helmet_shader(sname) &&
						rtm_env_default_on("HALO_MARINE_R8_HELMET"))
					{
						/* Marine R8 stamped helmet: two conforming PN passes (Near 3,240 tris) or
						 * one pass (Mid 1,138 tris) + crown projection + twin rolled edges +
						 * optical HUD frame + tubular comms boom/capsule + chinstrap + fasteners.
						 * HALO_MARINE_R8_HELMET=0 restores R7 PN35 baseline for A/B. */
						if (rtm_marine_r8(&sp, tier, pn_max))
						{
							used_marine_r8_helmet = 1;
							ref_ok = 1;
						}
						else
						{
							marine_r8_fallback = 1;
							marine_r8_fallback_tris = sp.tcount;
							if (tier <= 0 && pn_mode == 2 && rtm_env_default_on("HALO_MARINE_R7_HELMET"))
							{
								ref_ok = rtm_subpart_pn_refine_ex(&sp, pn_mode, pn_max, 0.8191520442889918);
								if (ref_ok)
									used_marine_r7_helmet = 1;
							}
							else
							{
								ref_ok = rtm_subpart_pn_refine(&sp, pn_mode, pn_max);
							}
						}
					}
					else if (recipe_id == RT_RECIPE_MARINE_ARMORED && tier <= 0 && pn_mode == 2 &&
						rtm_str_contains_ci(sname, "marine_helmet") && !rtm_str_contains_ci(sname, "hud") &&
						rtm_env_default_on("HALO_MARINE_R7_HELMET"))
					{
						/* Marine R7 study: 35 deg crease threshold on Near armored helmet alone
						 * (halves flat crown facet 0.0387->0.0200 WU at identical 488-tri budget;
						 * HALO_MARINE_R7_HELMET=0 restores R6 25 deg baseline for A/B). */
						ref_ok = rtm_subpart_pn_refine_ex(&sp, pn_mode, pn_max, 0.8191520442889918);
						if (ref_ok)
							used_marine_r7_helmet = 1;
					}
					else
					{
						ref_ok = rtm_subpart_pn_refine(&sp, pn_mode, pn_max);
					}
				}
			}
			else if (recipe_id == RT_RECIPE_ELITE)
			{
				unsigned eprof = rtm_elite_r1_shader_profile(sname);
				if (solid_surface && is_skinned && in->node_count == 26u &&
					tier == RT_REFINE_TIER_NEAR && eprof >= 1u && eprof <= 3u &&
					rtm_env_default_on("HALO_ELITE_R1_GEO"))
				{
					/* Covenant Elite R1 Near refinement: rounds helmet/brow/mandible shells
					 * (profiles 2,3) and upper pauldrons (profile 1) with exact skin-weight
					 * preservation; ceiling 2,000 tris/subpart; chest/legs/teeth stay retail. */
					if (rtm_elite_r1(&sp, eprof, tier, 2000u))
						used_elite_r1_geo = 1;
					else
						elite_r1_fallback = 1;
				}
			}
			else if (recipe_id == RT_RECIPE_GRUNT)
			{
				unsigned gprof = rtm_grunt_r1_shader_profile(sname);
				if (solid_surface && is_skinned && in->node_count == 17u &&
					tier == RT_REFINE_TIER_NEAR && gprof >= 1u && gprof <= 2u &&
					rtm_env_default_on("HALO_GRUNT_R1_GEO"))
				{
					/* Covenant Grunt R1 Near refinement: rounds methane pack and respirator
					 * shells (profiles 1,2) on 17-node skeleton with exact weight preservation;
					 * ceiling 2,000 tris/subpart; Mid/Crowd stay retail. */
					if (rtm_grunt_r1(&sp, gprof, tier, 2000u))
						used_grunt_r1_geo = 1;
					else
						grunt_r1_fallback = 1;
				}
			}
			else if (recipe_id == RT_RECIPE_PILOT)
			{
				if (solid_surface && !rtm_shader_skip_generic(sname) && rtm_env_default_on("HALO_MODEL_TESSELLATION"))
				{
					int pn_mode = ha_lod ? (int)ha_lod->pn_subdiv_mode : ((tier <= 0) ? 2 : ((tier == 1) ? 1 : 0));
					uint32_t pn_max = (ha_lod && ha_lod->pn_max_tris > 0u) ? ha_lod->pn_max_tris : 16000u;
					ref_ok = rtm_subpart_pn_refine(&sp, pn_mode, pn_max);
				}
			}
			else if (recipe_id == RT_RECIPE_JACKAL)
			{
				int jrole = rtm_jackal_classify_shader(sname);
				if (jrole == RTM_JACKAL_SHIELD)
					ref_ok = rtm_jackal_refine_shield(&sp, tier);
				else if (jrole == RTM_JACKAL_HEAD || jrole == RTM_JACKAL_EYES || jrole == RTM_JACKAL_ARMS)
				{
					ref_ok = rtm_jackal_refine_opaque(&sp, jrole);
					int pn_mode = ha_lod ? (int)ha_lod->pn_subdiv_mode : ((tier <= 0) ? 1 : 0);
					uint32_t pn_max = (ha_lod && ha_lod->pn_max_tris > 0u) ? ha_lod->pn_max_tris : 12000u;
					if (ref_ok && pn_mode > 0 && (jrole == RTM_JACKAL_HEAD || jrole == RTM_JACKAL_ARMS))
						ref_ok = rtm_subpart_pn_refine(&sp, pn_mode, pn_max);
				}
			}
			else if (recipe_id == RT_RECIPE_WARTHOG)
			{
				if (solid_surface && rtm_str_contains_ci(sname, "warthog") && rtm_str_contains_ci(sname, "hull"))
					ref_ok = rtm_warthog_refine_hull(&sp, tier);
				else if (solid_surface && rtm_str_contains_ci(sname, "tire"))
					ref_ok = rtm_warthog_refine_tires(&sp, tier);
				else if (solid_surface && !rtm_shader_skip_generic(sname) && rtm_env_default_on("HALO_MODEL_TESSELLATION"))
				{
					int pn_mode = ha_lod ? (int)ha_lod->pn_subdiv_mode : ((tier <= 0) ? 2 : ((tier == 1) ? 1 : 0));
					uint32_t pn_max = (ha_lod && ha_lod->pn_max_tris > 0u) ? ha_lod->pn_max_tris : 12000u;
					ref_ok = rtm_subpart_pn_refine(&sp, pn_mode, pn_max);
				}
			}
			else if (recipe_id == RT_RECIPE_PELICAN)
			{
				int prole = rtm_pelican_classify_shader(sname);
				if (solid_surface && prole != RTM_PEL_NONE)
					ref_ok = rtm_pelican_refine_subpart(&sp, prole, tier);
			}
			else if (recipe_id == RT_RECIPE_FP_PLASMA_RIFLE ||
				recipe_id == RT_RECIPE_FP_PLASMA_PISTOL ||
				recipe_id == RT_RECIPE_FP_NEEDLER)
			{
				if (solid_surface && !rtm_shader_skip_generic(sname) &&
					!rtm_str_contains_ci(sname, "gauge") &&
					rtm_env_default_on("HALO_MODEL_TESSELLATION"))
				{
					int pn_mode = ha_lod ? (int)ha_lod->pn_subdiv_mode : ((tier <= 0) ? 3 : ((tier == 1) ? 1 : 0));
					uint32_t pn_max = (ha_lod && ha_lod->pn_max_tris > 0u) ? ha_lod->pn_max_tris : 12000u;
					ref_ok = rtm_subpart_pn_refine(&sp, pn_mode, pn_max);
				}
			}
			else if (recipe_id == RT_RECIPE_FP_ASSAULT_RIFLE ||
				recipe_id == RT_RECIPE_FP_PISTOL ||
				recipe_id == RT_RECIPE_FP_SHOTGUN ||
				recipe_id == RT_RECIPE_FP_SNIPER ||
				recipe_id == RT_RECIPE_FP_ROCKET_LAUNCHER)
			{
				if (solid_surface && !rtm_shader_skip_generic(sname) && !rtm_str_contains_ci(sname, "gauge"))
				{
					int bev_k = (tier <= 0) ? 4 : ((tier == 1) ? 2 : 0);
					uint32_t max_t = (ha_lod && ha_lod->pn_max_tris > 0u) ? ha_lod->pn_max_tris : 11000u;
					int nprof = RTM_FP_PROF_NONE;
					if (recipe_id == RT_RECIPE_FP_SHOTGUN && rtm_str_contains_ci(sname, "shotgun gun"))
						nprof = RTM_FP_PROF_SHOTGUN;
					else if (recipe_id == RT_RECIPE_FP_PISTOL &&
						(rtm_str_contains_ci(sname, "silver") || rtm_str_contains_ci(sname, "black")))
						nprof = RTM_FP_PROF_PISTOL;
					else if (recipe_id == RT_RECIPE_FP_ROCKET_LAUNCHER)
					{
						if (rtm_str_contains_ci(sname, "rocket launcher body"))
							nprof = RTM_FP_PROF_LAUNCHER_BODY;
						else if (rtm_str_contains_ci(sname, "rocket launcher tubes"))
							nprof = RTM_FP_PROF_LAUNCHER_TUBES;
					}
					ref_ok = rtm_subpart_hard_surface_bevel(&sp, bev_k, max_t, nprof);
				}
			}
			else if (recipe_id == RT_RECIPE_FP_CYBORG_HANDS)
			{
				if (solid_surface && !rtm_shader_skip_generic(sname))
				{
					if (rtm_str_contains_ci(sname, "rubber"))
					{
						if (rtm_env_default_on("HALO_MODEL_TESSELLATION"))
						{
							int pn_mode = ha_lod ? (int)ha_lod->pn_subdiv_mode : ((tier <= 0) ? 2 : ((tier == 1) ? 1 : 0));
							uint32_t pn_max = (ha_lod && ha_lod->pn_max_tris > 0u) ? ha_lod->pn_max_tris : 12000u;
							ref_ok = rtm_subpart_pn_refine(&sp, pn_mode, pn_max);
						}
					}
					else
					{
						int bev_k = (tier <= 0) ? 4 : ((tier == 1) ? 2 : 0);
						uint32_t max_t = (ha_lod && ha_lod->pn_max_tris > 0u) ? ha_lod->pn_max_tris : 12000u;
						ref_ok = rtm_subpart_hard_surface_bevel(&sp, bev_k, max_t, RTM_FP_PROF_NONE);
					}
				}
			}
			else if (is_ghost_recipe)
			{
				if (solid_surface && !rtm_shader_skip_generic_decl(sname))
				{
					double crease_cos = (ha_lod && ha_lod->crease_angle_deg > 0.0f)
						? cos((double)ha_lod->crease_angle_deg * RT_REFINE_PI / 180.0) : -2.0;
					uint32_t max_t = (ha_lod && ha_lod->pn_max_tris > 0u) ? ha_lod->pn_max_tris : 14000u;
					const char *fail_reason = NULL;

					if (tier <= 1 && rtm_ghost_r7_refine_subpart(&sp, sname, in, tier, &fail_reason))
					{
						used_ghost_r7_dedicated = 1;
						ref_ok = 1;
					}
					else
					{
						if (tier <= 1 && fail_reason != NULL)
						{
							used_ghost_r7_fallback = 1;
							if (!ghost_fallback_reason)
								ghost_fallback_reason = fail_reason;
						}
						int pn_mode = ha_lod ? (int)ha_lod->pn_subdiv_mode : ((tier <= 0) ? 2 : ((tier == 1) ? 1 : 0));
						ref_ok = rtm_subpart_pn_refine_ex(&sp, pn_mode, max_t, crease_cos);
					}
				}
			}
			else if (!shared && rtm_recipe_is_generic(recipe_id))
			{
				/* Dedicated Pickups R3 study path (Health Pack R3 sculpted octagonal case +
				 * Active Camo / Overshield core, double-walled beveled glass & eased frame)
				 * runs before generic bevel so powerup pickups never degrade to flat boxes. */
				int pickup_part = SCENERY_PICKUP_PART_NONE;
				if (recipe_id == RT_RECIPE_GENERIC_BEVEL && !is_skinned && rtm_pickups_r3_enabled() &&
					rtm_pickups_refine_subpart(&sp, sname, in, tier, &pickup_part))
				{
					used_pickups_r3 = 1;
					if (pickup_part == SCENERY_PICKUP_PART_HEALTH_PACK)
						used_health_pack_r3 = 1;
					ref_ok = 1;
				}
				else
				{
					/* Intentionally generic mesh operator driven directly by rt_handoff_manifest:
					 * skips transparent parts, damaged/decal/tread shaders, and alpha-tested foliage cards. */
					int is_foliage_card = (ha && ha->category == RT_HANDOFF_CAT_SCENERY && !e->dst_opaque);
					if (solid_surface && !is_foliage_card && !rtm_shader_skip_generic_decl(sname))
					{
						double crease_cos = (ha_lod && ha_lod->crease_angle_deg > 0.0f)
							? cos((double)ha_lod->crease_angle_deg * RT_REFINE_PI / 180.0) : -2.0;
						uint32_t max_t = (ha_lod && ha_lod->pn_max_tris > 0u) ? ha_lod->pn_max_tris : 12000u;
						double width_or_amp = (ha_lod && ha_lod->max_error_wu > 0.0f)
							? (double)ha_lod->max_error_wu : 0.0;
						if (recipe_id == RT_RECIPE_GENERIC_PN)
						{
							int pn_mode = ha_lod ? (int)ha_lod->pn_subdiv_mode : ((tier <= 0) ? 2 : ((tier == 1) ? 1 : 0));
							ref_ok = rtm_subpart_pn_refine_ex(&sp, pn_mode, max_t, crease_cos);
						}
						else if (recipe_id == RT_RECIPE_GENERIC_BEVEL)
						{
							int bev_k = ha_lod ? (int)ha_lod->pn_subdiv_mode : ((tier <= 0) ? 4 : ((tier == 1) ? 2 : 0));
							if (bev_k < 2)
								ref_ok = rtm_subpart_pn_refine_ex(&sp, 0, 0u, crease_cos);
							else
								ref_ok = rtm_subpart_hard_surface_bevel_ex(&sp, bev_k, max_t, RTM_FP_PROF_NONE,
									width_or_amp, crease_cos, 0);
						}
						else if (recipe_id == RT_RECIPE_GENERIC_RELIEF)
						{
							if (!is_skinned && rtm_trellis_rocks_dir() &&
								rtm_load_trellis_rock(&sp, sname, in->model_tag_hash, in->is_campaign_map, tier))
							{
								used_trellis_rock = 1;
								ref_ok = 1;
							}
							else if (!is_skinned && rtm_rock_study_enabled() &&
								rtm_study_beach(&sp, sname, in->model_tag_hash, in->is_campaign_map, tier, max_t))
							{
								used_rock_study = 1;
								ref_ok = 1;
							}
							else
							{
								int pn_mode = ha_lod ? (int)ha_lod->pn_subdiv_mode : ((tier <= 0) ? 2 : ((tier == 1) ? 1 : 0));
								ref_ok = rtm_subpart_generic_relief(&sp, pn_mode, max_t, crease_cos, width_or_amp);
							}
						}
					}
				}
			}

			if (!ref_ok || !rtm_append_subpart_to_mesh(&out->mesh, &sp,
				actor ? RT_REFINE_WINDING_KEEP : RT_REFINE_WINDING_CCW))
			{
				rtm_subpart_free(&sp);
				rt_refine_upgrade_free(out);
				return 0;
			}
			rtm_subpart_free(&sp);
		}

		/* Append opaque Pilot R4 visor elastomer rim BEFORE recording opaque_count */
		if (dst_pass == 0 && recipe_id == RT_RECIPE_PILOT &&
			rtm_env_default_on("HALO_MODEL_ATTACHMENTS") &&
			pilot_body_mat != 0xFFFFu && !pilot_already_has_visor_glass)
		{
			int head_node = rtm_pilot_find_head_node(in);
			if (head_node >= 0)
			{
				if (!rtm_pilot_append_visor_rim(&out->mesh, pilot_body_mat, (uint16_t)head_node, tier))
				{
					rt_refine_upgrade_free(out);
					return 0;
				}
			}
		}

		if (dst_pass == 0)
			out->opaque_count = out->mesh.tcount;

		/* Append transparent Pilot R4 smoked optical glass pane AFTER opaque_count */
		if (dst_pass == 1 && recipe_id == RT_RECIPE_PILOT &&
			rtm_env_default_on("HALO_MODEL_ATTACHMENTS") &&
			pilot_body_mat != 0xFFFFu && !pilot_already_has_visor_glass)
		{
			int head_node = rtm_pilot_find_head_node(in);
			if (head_node >= 0)
			{
				if (!rtm_pilot_append_visor_pane(&out->mesh, RT_REFINE_SYNTH_MAT_PILOT_VISOR_GLASS,
						(uint16_t)head_node, tier))
				{
					rt_refine_upgrade_free(out);
					return 0;
				}
				out->needs_pilot_visor_glass_mat = 1;
			}
		}
	}

	if (out->mesh.tcount == 0u || out->mesh.vcount == 0u)
	{
		rt_refine_upgrade_free(out);
		return 0;
	}
	/* A rigid model is uploaded one leaf at a time. Apportion its
	 * ceiling before either pass so 29 Sentinel leaves share one budget. */
	struct rt_handoff_lod_tier local_lod;
	if (actor)
	{
		local_lod = *ha_lod;
		if (in->node_index >= 0 && in->whole_model_tris > in->triangle_count)
			local_lod.pn_max_tris = (uint32_t)((uint64_t)local_lod.pn_max_tris *
				in->triangle_count / in->whole_model_tris);
		if (tier == RT_REFINE_TIER_NEAR)
			local_lod.max_error_wu *= .65f;
		ha_lod = &local_lod;
	}
	if (ma5b_gen2_try_override(out, in, tier))
	{
		/* Astra 039 MA5B Gen-2 world experiment selected via HALO_MA5B_GEN2_VARIANT. */
	}
	else
	{
		if (shared && !w15_apply(out, in, ha_lod, recipe_id == RT_RECIPE_GENERIC_PN, w15_fixture_id(ha), actor))
		{
			rt_refine_upgrade_free(out);
			return 0;
		}
		if (actor && tier == RT_REFINE_TIER_NEAR && out->mesh.tcount + 2 <= ha_lod->pn_max_tris)
		{
			local_lod.max_error_wu *= .35f / .65f;
			(void)w15_apply(out, in, ha_lod, 1, 0, 2);
		}
	}
	out->new_tris = out->mesh.tcount;
	if (!out->refine_log[0])
	{
		static const char *const k_tier_names[4] = { "near", "mid", "crowd", "far" };
		const char *tier_name = (tier >= 0 && tier < 4) ? k_tier_names[tier] : "unknown";
		const char *log_tag = out->recipe_name ? out->recipe_name : "mesh";
		const char *exp_provider = out->recipe_name ? out->recipe_name : (info ? info->name : "mesh");
		const char *act_provider = exp_provider;
		const char *log_source = "retail_procedural";
		const char *deg_reason = NULL;
		int is_degraded = 0;

		if (ha && ha->tag_path[0])
		{
			size_t tlen = strlen(ha->tag_path);
			if (tlen > 0u && ha->tag_path[tlen - 1u] != '/')
				log_tag = ha->tag_path;
			else if (first_solid_shader && first_solid_shader[0])
				log_tag = first_solid_shader;
			else
				log_tag = ha->tag_path;
		}
		else if (info && info->model_tag && info->model_tag[0])
		{
			log_tag = info->model_tag;
		}
		else if (first_solid_shader && first_solid_shader[0])
		{
			log_tag = first_solid_shader;
		}

		if (used_ghost_r7_fallback)
		{
			exp_provider = "ghost_r7";
			act_provider = "generic_pn";
			log_source = "generic_pn_fallback";
			is_degraded = 1;
			deg_reason = ghost_fallback_reason ? ghost_fallback_reason : "ghost_refine_fallback";
		}
		else if (used_ghost_r7_dedicated)
		{
			exp_provider = "ghost_r7";
			act_provider = "ghost_r7";
			log_source = "retail_procedural";
		}
		else if (is_ghost_recipe)
		{
			exp_provider = "ghost_r7";
			act_provider = (tier >= 2) ? "ghost_r7_crowd" : "ghost_r7";
			log_source = (tier >= 2) ? "crowd_fp32_polish" : "retail_procedural";
		}
		else if (used_health_pack_r3)
		{
			exp_provider = "health_pack_r3";
			act_provider = "health_pack_r3";
			log_source = "retail_procedural";
		}
		else if (used_pickups_r3)
		{
			exp_provider = "scenery_pickups_r3";
			act_provider = "scenery_pickups_r3";
			log_source = "retail_procedural";
		}
		else if (used_elite_r1_geo)
		{
			exp_provider = "elite_r1";
			act_provider = "elite_r1";
			log_source = "retail_procedural_elite_r1";
			if (elite_r1_fallback)
			{
				is_degraded = 1;
				deg_reason = "elite_r1_subpart_fallback";
			}
		}
		else if (elite_r1_fallback)
		{
			exp_provider = "elite_r1";
			act_provider = "elite_r1_retail";
			log_source = "retail_passthrough";
			is_degraded = 1;
			deg_reason = "elite_r1_geo_fallback";
		}
		else if (used_grunt_r1_geo)
		{
			exp_provider = "grunt_r1";
			act_provider = "grunt_r1";
			log_source = "retail_procedural_grunt_r1";
			if (grunt_r1_fallback)
			{
				is_degraded = 1;
				deg_reason = "grunt_r1_subpart_fallback";
			}
		}
		else if (grunt_r1_fallback)
		{
			exp_provider = "grunt_r1";
			act_provider = "grunt_r1_retail";
			log_source = "retail_passthrough";
			is_degraded = 1;
			deg_reason = "grunt_r1_geo_fallback";
		}
		else if (used_marine_r8_helmet)
		{
			exp_provider = "marine_armored_r8";
			act_provider = "marine_armored_r8";
			log_source = "retail_procedural_r8";
		}
		else if (used_marine_r7_helmet)
		{
			exp_provider = marine_r8_fallback ? "marine_armored_r8" : "marine_armored_r7";
			act_provider = "marine_armored_r7";
			log_source = "retail_procedural_pn35";
			if (marine_r8_fallback)
			{
				is_degraded = 1;
				deg_reason = (marine_r8_fallback_tris != 122u && marine_r8_fallback_tris != 106u)
					? "marine_r8_source_sig_mismatch"
					: "marine_r8_budget_or_alloc_failed";
			}
		}
		else if (marine_r8_fallback)
		{
			exp_provider = "marine_armored_r8";
			act_provider = "marine_armored";
			log_source = "retail_procedural_pn_fallback";
			is_degraded = 1;
			deg_reason = (marine_r8_fallback_tris != 122u && marine_r8_fallback_tris != 106u)
				? "marine_r8_source_sig_mismatch"
				: "marine_r8_budget_or_alloc_failed";
		}
		else if (used_trellis_rock)
		{
			exp_provider = "generic_relief";
			act_provider = "trellis_rock";
			log_source = "sidecar_trock";
		}
		else if (used_rock_study)
		{
			exp_provider = "generic_relief";
			act_provider = "scenery_rock_study_beach";
			log_source = "retail_procedural_study";
		}
		else if (recipe_id == RT_RECIPE_GENERIC_RELIEF)
		{
			exp_provider = "generic_relief";
			act_provider = "generic_relief";
			log_source = "generic_relief";
		}
		else if (recipe_id == RT_RECIPE_GENERIC_BEVEL)
		{
			exp_provider = "generic_bevel";
			act_provider = "generic_bevel";
			log_source = "generic_bevel";
		}
		else if (recipe_id == RT_RECIPE_GENERIC_PN)
		{
			exp_provider = "generic_pn";
			act_provider = "generic_pn";
			log_source = "generic_pn";
		}

		out->expected_provider = exp_provider;
		out->actual_provider = act_provider;
		out->degraded = is_degraded;
		out->degraded_reason = deg_reason;

		if (is_degraded)
		{
			snprintf(out->refine_log, sizeof(out->refine_log),
				"rt_refine: tag=%s tier=%s expected_provider=%s actual_provider=%s source=%s degraded=1 reason=%s node=%d tris=%u->%u",
				log_tag, tier_name, exp_provider, act_provider, log_source,
				deg_reason ? deg_reason : "unexpected_fallback",
				out->node_index, out->old_tris, out->new_tris);
		}
		else
		{
			snprintf(out->refine_log, sizeof(out->refine_log),
				"rt_refine: tag=%s tier=%s expected_provider=%s actual_provider=%s source=%s degraded=0 node=%d tris=%u->%u",
				log_tag, tier_name, exp_provider, act_provider, log_source,
				out->node_index, out->old_tris, out->new_tris);
		}
	}
	return 1;
}

int rt_mesh_refine_build_recipe(
	int recipe_id,
	int tier,
	const struct rt_refine_skinned_input *in,
	struct rt_refine_upgrade *out)
{
	return rtm_build_recipe_internal(recipe_id, NULL, tier, in, out);
}

int rt_mesh_refine_build_asset(
	const struct rt_handoff_asset_record *asset,
	int tier,
	const struct rt_refine_skinned_input *in,
	struct rt_refine_upgrade *out)
{
	if (!asset) return 0;
	return rtm_build_recipe_internal((int)asset->recipe_kind, asset, tier, in, out);
}

/* ---------- Preload Pending Snapshot Queue (before lt2_material_names_send) ---------- */

struct rtm_pending_mesh
{
	uint32_t                   mesh_id;
	uint32_t                   vertex_count;
	uint32_t                   triangle_count;
	uint32_t                   opaque_count;
	uint32_t                   node_count;
	int                        skinned;
	int                        has_mesh_meta;
	int                        lod_tier;
	int                        node_index;
	uint32_t                   whole_model_tris;
	uint32_t                   model_tag_hash;
	uint32_t                   whole_node_count;
	int                        is_fp_model;
	int                        has_node_from_bind;
	float                      node_from_bind[12];
	const char                *node_from_bind_invalid_reason;
	float                     *positions;
	uint32_t                  *indices;
	uint16_t                  *tri_materials;
	uint32_t                  *skin_words;
	float                     *inverses;
	struct rtm_packed_rt_vertex *rt_attributes;
	float                     *uv;
	float                     *nrm;
	float                     *tan;
	float                     *bin;
};

static struct
{
	struct rtm_pending_mesh *items;
	uint32_t                 count;
	uint32_t                 cap;
	uint32_t                 cursor;
} g_rtm_pending;

static void rtm_pending_item_free(struct rtm_pending_mesh *p)
{
	if (!p) return;
	free(p->positions); free(p->indices); free(p->tri_materials);
	free(p->skin_words); free(p->inverses); free(p->rt_attributes);
	free(p->uv); free(p->nrm); free(p->tan); free(p->bin);
	memset(p, 0, sizeof(*p));
}

static void rtm_pending_clear(void)
{
	for (uint32_t i = 0u; i < g_rtm_pending.count; i++)
		rtm_pending_item_free(&g_rtm_pending.items[i]);
	free(g_rtm_pending.items);
	memset(&g_rtm_pending, 0, sizeof(g_rtm_pending));
}

static int rtm_pending_enqueue(const struct rt_refine_skinned_input *in)
{
	/* Cap preload queue cleanly so huge custom maps never balloon memory */
	if (g_rtm_pending.count >= 4096u)
		return 0;
	int is_skinned = (in->skin_words != NULL && in->node_count > 0u && in->node_count <= 64u);
	if (is_skinned)
	{
		/* Displaced vehicles (e.g. warthog_tires_3d) can exceed 20k tris before host refinement. */
		if (in->triangle_count < 4u || in->triangle_count > 65536u)
			return 0;
	}
	else
	{
		/* Rigid model candidate (vehicles, scenery, pickups, FP weapon nodes):
		 * skip BSPs using tri cap + lightmap_uv == 0 check. */
		if (in->triangle_count < 4u || in->triangle_count > 12000u)
			return 0;
		if (in->rt_attributes)
		{
			const struct rtm_packed_rt_vertex *ra = (const struct rtm_packed_rt_vertex *)in->rt_attributes;
			uint32_t mid = in->vertex_count / 2u;
			if (ra[0].lightmap_uv != 0u || ra[mid].lightmap_uv != 0u || ra[in->vertex_count - 1u].lightmap_uv != 0u)
				return 0;
		}
	}

	if (g_rtm_pending.count >= g_rtm_pending.cap)
	{
		uint32_t ncap = g_rtm_pending.cap ? (g_rtm_pending.cap * 2u) : 64u;
		struct rtm_pending_mesh *ni = (struct rtm_pending_mesh *)realloc(g_rtm_pending.items, (size_t)ncap * sizeof(*ni));
		if (!ni) return 0;
		g_rtm_pending.items = ni;
		g_rtm_pending.cap = ncap;
	}

	struct rtm_pending_mesh *pm = &g_rtm_pending.items[g_rtm_pending.count];
	memset(pm, 0, sizeof(*pm));
	pm->mesh_id = in->mesh_id;
	pm->vertex_count = in->vertex_count;
	pm->triangle_count = in->triangle_count;
	pm->opaque_count = in->opaque_count;
	pm->node_count = is_skinned ? in->node_count : 0u;
	pm->skinned = is_skinned;
	pm->has_mesh_meta = in->has_mesh_meta;
	pm->lod_tier = in->lod_tier;
	pm->node_index = in->node_index;
	pm->whole_model_tris = in->whole_model_tris;
	pm->model_tag_hash = in->model_tag_hash;
	pm->whole_node_count = in->whole_node_count;
	pm->is_fp_model = in->is_fp_model;
	pm->has_node_from_bind = in->has_node_from_bind;
	if (in->has_node_from_bind)
		memcpy(pm->node_from_bind, in->node_from_bind, sizeof(pm->node_from_bind));
	pm->node_from_bind_invalid_reason = in->node_from_bind_invalid_reason;

	pm->positions = (float *)malloc((size_t)in->vertex_count * 3u * sizeof(float));
	pm->indices = (uint32_t *)malloc((size_t)in->triangle_count * 3u * sizeof(uint32_t));
	pm->tri_materials = (uint16_t *)malloc((size_t)in->triangle_count * sizeof(uint16_t));
	if (!pm->positions || !pm->indices || !pm->tri_materials) { rtm_pending_item_free(pm); return 0; }
	memcpy(pm->positions, in->positions, (size_t)in->vertex_count * 3u * sizeof(float));
	memcpy(pm->indices, in->indices, (size_t)in->triangle_count * 3u * sizeof(uint32_t));
	memcpy(pm->tri_materials, in->tri_materials, (size_t)in->triangle_count * sizeof(uint16_t));

	if (is_skinned)
	{
		pm->skin_words = (uint32_t *)malloc((size_t)in->vertex_count * 2u * sizeof(uint32_t));
		if (!pm->skin_words) { rtm_pending_item_free(pm); return 0; }
		memcpy(pm->skin_words, in->skin_words, (size_t)in->vertex_count * 2u * sizeof(uint32_t));
		if (in->inverses)
		{
			pm->inverses = (float *)malloc((size_t)in->node_count * 12u * sizeof(float));
			if (!pm->inverses) { rtm_pending_item_free(pm); return 0; }
			memcpy(pm->inverses, in->inverses, (size_t)in->node_count * 12u * sizeof(float));
		}
	}
	if (in->rt_attributes)
	{
		pm->rt_attributes = (struct rtm_packed_rt_vertex *)malloc((size_t)in->vertex_count * sizeof(*pm->rt_attributes));
		if (!pm->rt_attributes) { rtm_pending_item_free(pm); return 0; }
		memcpy(pm->rt_attributes, in->rt_attributes, (size_t)in->vertex_count * sizeof(*pm->rt_attributes));
	}
	else
	{
		if (in->uv)
		{
			pm->uv = (float *)malloc((size_t)in->vertex_count * 2u * sizeof(float));
			if (!pm->uv) { rtm_pending_item_free(pm); return 0; }
			memcpy(pm->uv, in->uv, (size_t)in->vertex_count * 2u * sizeof(float));
		}
		if (in->nrm)
		{
			pm->nrm = (float *)malloc((size_t)in->vertex_count * 3u * sizeof(float));
			if (!pm->nrm) { rtm_pending_item_free(pm); return 0; }
			memcpy(pm->nrm, in->nrm, (size_t)in->vertex_count * 3u * sizeof(float));
		}
		if (in->tan)
		{
			pm->tan = (float *)malloc((size_t)in->vertex_count * 3u * sizeof(float));
			if (!pm->tan) { rtm_pending_item_free(pm); return 0; }
			memcpy(pm->tan, in->tan, (size_t)in->vertex_count * 3u * sizeof(float));
		}
		if (in->bin)
		{
			pm->bin = (float *)malloc((size_t)in->vertex_count * 3u * sizeof(float));
			if (!pm->bin) { rtm_pending_item_free(pm); return 0; }
			memcpy(pm->bin, in->bin, (size_t)in->vertex_count * 3u * sizeof(float));
		}
	}

	g_rtm_pending.count++;
	return 1;
}

static int rtm_input_has_any_mat_name(const struct rt_refine_skinned_input *in)
{
	if (!in || !in->material_name_fn || !in->tri_materials || !in->triangle_count)
		return 0;
	uint16_t mats[64];
	uint32_t nmat = rtm_collect_distinct_mats(in->tri_materials, 0u, in->triangle_count, mats);
	for (uint32_t k = 0; k < nmat; k++)
	{
		const char *nm = in->material_name_fn((uint32_t)mats[k], in->material_name_user);
		if (nm && nm[0])
			return 1;
	}
	return 0;
}

/* ---------- Public Vulkan Host Ingestion Entry Points ---------- */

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
	if (!rt_mesh_refine_enabled())
		return 0;
	if (!in->positions || !in->indices || !in->tri_materials || !in->vertex_count || !in->triangle_count)
		return 0;

	/* 1. Master Chief R15 fast path (exact Wave 16B multi-LOD + SHA-256 pipeline) */
	int chief_claimed = 0;
	int chief_got = chief_try_skinned(in, out_current, out_has_current, out_retro, out_retro_count, &chief_claimed);
	if (chief_claimed)
		return chief_got;

	/* 2. Data-driven Recipe Registry & Declarative Generic Manifest path */
	if (rtm_input_has_any_mat_name(in))
	{
		int rid = RT_RECIPE_NONE;
		const struct rt_handoff_asset_record *ha = rt_mesh_refine_match_asset(in, &rid);
		if (rid <= RT_RECIPE_CHIEF_R15 || !rtm_asset_enabled(ha, rid))
			return 0;
		if (rtm_asset_is_campaign_only(ha, rid) && in->is_campaign_map != 1)
			return 0;
		int tier = rtm_classify_asset_tier(ha, rid, in);
		if (tier < 0)
			return 0;
		if (rtm_build_recipe_internal(rid, ha, tier, in, out_current))
		{
			*out_has_current = 1;
			int rcnt = 0;
			(void)rtm_fp_drain_pending_upgrades(out_retro, &rcnt, RT_CHIEF_MAX_RETRO);
			*out_retro_count = rcnt;
			return 1;
		}
		return 0;
	}

	/* Material names for this mesh not yet sent (preload or mid-frame new materials):
	 * cache candidate until its material names arrive, except on UI/menu maps (is_campaign_map == 0). */
	if (in->is_campaign_map != 0)
		(void)rtm_pending_enqueue(in);
	return 0;
}

static int chief_has_pending_slots(void)
{
	if (g_chief_cache.rejected_non_campaign || !g_chief_cache.ctx_ready)
		return 0;
	for (int k = 0; k < 4; k++)
		if (g_chief_cache.slots[k].seen && !g_chief_cache.slots[k].upgraded)
			return 1;
	return 0;
}

int rt_mesh_refine_has_pending(void)
{
	if (chief_has_pending_slots())
		return 1;
	if (rtm_fp_has_pending_slots())
		return 1;
	return (g_rtm_pending.cursor < g_rtm_pending.count) ? 1 : 0;
}

int rt_mesh_refine_flush_pending_ex(
	int is_campaign_map,
	rt_refine_material_name_fn material_name_fn,
	void *material_name_user,
	rt_refine_material_flags_fn material_flags_fn,
	void *material_flags_user,
	struct rt_refine_upgrade out_upgrades[RT_CHIEF_MAX_RETRO],
	int *out_count)
{
	if (out_count) *out_count = 0;
	if (!out_upgrades || !out_count || !rt_mesh_refine_has_pending())
		return 0;
	if (is_campaign_map < 0)
		return 0;

	int cnt = 0;

	/* 1. Flush Chief R15 pending slots (campaign + multiplayer; UI/menu stays rejected) */
	if (chief_has_pending_slots())
	{
		if (!rtm_chief_map_allowed(is_campaign_map))
		{
			g_chief_cache.rejected_non_campaign = 1;
			for (int k = 0; k < 4; k++)
				g_chief_cache.slots[k].seen = 0;
		}
		else
		{
			int far_lod_on = rt_mesh_refine_chief_far_lod_enabled();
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
				if (chief_build_upgrade_for_lod(k, far_lod_on, is_campaign_map, &out_upgrades[cnt]))
				{
					sl->upgraded = 1;
					cnt++;
				}
			}
		}
	}

	/* 2. Flush any ready authored FP weapon rigid-node slots */
	if (cnt < RT_CHIEF_MAX_RETRO && rtm_fp_has_pending_slots())
		(void)rtm_fp_drain_pending_upgrades(out_upgrades, &cnt, RT_CHIEF_MAX_RETRO);

	/* 3. Flush bespoke & declarative generic recipe pending snapshots.
	 * Only consume items whose material names have actually arrived; compact any
	 * still-unnamed items in place so mid-level uploads are never dropped prematurely. */
	uint32_t keep = 0u;
	for (uint32_t i = 0u; i < g_rtm_pending.cursor && i < g_rtm_pending.count; i++)
		g_rtm_pending.items[keep++] = g_rtm_pending.items[i];
	while (cnt < RT_CHIEF_MAX_RETRO && g_rtm_pending.cursor < g_rtm_pending.count)
	{
		uint32_t idx = g_rtm_pending.cursor++;
		struct rtm_pending_mesh *pm = &g_rtm_pending.items[idx];
		struct rt_refine_skinned_input rin;
		memset(&rin, 0, sizeof(rin));
		rin.mesh_id = pm->mesh_id;
		rin.vertex_count = pm->vertex_count;
		rin.triangle_count = pm->triangle_count;
		rin.opaque_count = pm->opaque_count;
		rin.node_count = pm->node_count;
		rin.positions = pm->positions;
		rin.indices = pm->indices;
		rin.tri_materials = pm->tri_materials;
		rin.skin_words = pm->skin_words;
		rin.inverses = pm->inverses;
		rin.rt_attributes = pm->rt_attributes;
		rin.uv = pm->uv;
		rin.nrm = pm->nrm;
		rin.tan = pm->tan;
		rin.bin = pm->bin;
		rin.material_name_fn = material_name_fn;
		rin.material_name_user = material_name_user;
		rin.material_flags_fn = material_flags_fn;
		rin.material_flags_user = material_flags_user;
		rin.is_campaign_map = is_campaign_map;
		rin.has_mesh_meta = pm->has_mesh_meta;
		rin.lod_tier = pm->lod_tier;
		rin.node_index = pm->node_index;
		rin.whole_model_tris = pm->whole_model_tris;
		rin.model_tag_hash = pm->model_tag_hash;
		rin.whole_node_count = pm->whole_node_count;
		rin.is_fp_model = pm->is_fp_model;
		rin.has_node_from_bind = pm->has_node_from_bind;
		if (pm->has_node_from_bind)
			memcpy(rin.node_from_bind, pm->node_from_bind, sizeof(rin.node_from_bind));
		rin.node_from_bind_invalid_reason = pm->node_from_bind_invalid_reason;

		if (!rtm_input_has_any_mat_name(&rin))
		{
			if (keep != idx)
				g_rtm_pending.items[keep] = *pm;
			keep++;
			continue;
		}

		int rid = RT_RECIPE_NONE;
		const struct rt_handoff_asset_record *ha = rt_mesh_refine_match_asset(&rin, &rid);
		if (rid > RT_RECIPE_CHIEF_R15 && rtm_asset_enabled(ha, rid))
		{
			if (!rtm_asset_is_campaign_only(ha, rid) || is_campaign_map == 1)
			{
				int tier = rtm_classify_asset_tier(ha, rid, &rin);
				if (tier >= 0 && rtm_build_recipe_internal(rid, ha, tier, &rin, &out_upgrades[cnt]))
					cnt++;
			}
		}
		rtm_pending_item_free(pm);
		if (cnt < RT_CHIEF_MAX_RETRO && rtm_fp_has_pending_slots())
			(void)rtm_fp_drain_pending_upgrades(out_upgrades, &cnt, RT_CHIEF_MAX_RETRO);
	}
	/* Compact any remaining unvisited tail items after the kept-unnamed prefix */
	{
		uint32_t new_cursor = keep;
		for (uint32_t i = g_rtm_pending.cursor; i < g_rtm_pending.count; i++)
		{
			if (keep != i)
				g_rtm_pending.items[keep] = g_rtm_pending.items[i];
			keep++;
		}
		g_rtm_pending.count = keep;
		g_rtm_pending.cursor = (cnt > 0 && new_cursor < keep) ? new_cursor : 0u;
	}

	if (cnt < RT_CHIEF_MAX_RETRO && rtm_fp_has_pending_slots())
		(void)rtm_fp_drain_pending_upgrades(out_upgrades, &cnt, RT_CHIEF_MAX_RETRO);

	if (g_rtm_pending.count == 0u)
		rtm_pending_clear();

	*out_count = cnt;
	return cnt > 0 ? 1 : 0;
}

int rt_mesh_refine_flush_pending(
	int is_campaign_map,
	rt_refine_material_name_fn material_name_fn,
	void *material_name_user,
	struct rt_refine_upgrade out_upgrades[RT_CHIEF_MAX_RETRO],
	int *out_count)
{
	return rt_mesh_refine_flush_pending_ex(is_campaign_map, material_name_fn, material_name_user,
		NULL, NULL, out_upgrades, out_count);
}
