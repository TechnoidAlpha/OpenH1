/*
RT_MESH_CACHE.C

Standalone deterministic CPU geometry cache for 64-bit host Vulkan RT mesh
refinement (Part 3 Proposal C).
*/

#define _POSIX_C_SOURCE 200809L

#include "rt_mesh_cache.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#include <process.h>
#include <sys/stat.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <fcntl.h>
#include <pthread.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#endif

/* ---------- status strings ---------- */

const char *rt_mesh_cache_status_name(enum rt_mesh_cache_status status)
{
	switch (status)
	{
	case RT_MESH_CACHE_MISS:             return "miss";
	case RT_MESH_CACHE_MEM_HIT:          return "mem_hit";
	case RT_MESH_CACHE_DISK_HIT:         return "disk_hit";
	case RT_MESH_CACHE_STORED:           return "stored";
	case RT_MESH_CACHE_CORRUPT_FALLBACK: return "corrupt_fallback";
	case RT_MESH_CACHE_UNWRITABLE:       return "unwritable";
	case RT_MESH_CACHE_INVALID:          return "invalid";
	default:                             return "unknown";
	}
}

/* ---------- self-contained SHA-256 & IEEE CRC-32 ---------- */

struct rtmc_sha256_ctx
{
	uint32_t state[8];
	uint64_t bitlen;
	uint8_t  buf[64];
	size_t   buflen;
};

static const uint32_t k_sha256_k[64] = {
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

static uint32_t rtmc_rotr32(uint32_t x, uint32_t n)
{
	return (x >> n) | (x << (32u - n));
}

static void rtmc_sha256_transform(struct rtmc_sha256_ctx *ctx, const uint8_t block[64])
{
	uint32_t w[64];
	uint32_t a, b, c, d, e, f, g, h;
	int i;

	for (i = 0; i < 16; i++)
	{
		w[i] = ((uint32_t)block[i * 4 + 0] << 24)
			 | ((uint32_t)block[i * 4 + 1] << 16)
			 | ((uint32_t)block[i * 4 + 2] << 8)
			 | ((uint32_t)block[i * 4 + 3]);
	}
	for (i = 16; i < 64; i++)
	{
		uint32_t s0 = rtmc_rotr32(w[i - 15], 7u) ^ rtmc_rotr32(w[i - 15], 18u) ^ (w[i - 15] >> 3);
		uint32_t s1 = rtmc_rotr32(w[i - 2], 17u) ^ rtmc_rotr32(w[i - 2], 19u) ^ (w[i - 2] >> 10);
		w[i] = w[i - 16] + s0 + w[i - 7] + s1;
	}

	a = ctx->state[0];
	b = ctx->state[1];
	c = ctx->state[2];
	d = ctx->state[3];
	e = ctx->state[4];
	f = ctx->state[5];
	g = ctx->state[6];
	h = ctx->state[7];

	for (i = 0; i < 64; i++)
	{
		uint32_t S1 = rtmc_rotr32(e, 6u) ^ rtmc_rotr32(e, 11u) ^ rtmc_rotr32(e, 25u);
		uint32_t ch = (e & f) ^ ((~e) & g);
		uint32_t t1 = h + S1 + ch + k_sha256_k[i] + w[i];
		uint32_t S0 = rtmc_rotr32(a, 2u) ^ rtmc_rotr32(a, 13u) ^ rtmc_rotr32(a, 22u);
		uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
		uint32_t t2 = S0 + maj;

		h = g;
		g = f;
		f = e;
		e = d + t1;
		d = c;
		c = b;
		b = a;
		a = t1 + t2;
	}

	ctx->state[0] += a;
	ctx->state[1] += b;
	ctx->state[2] += c;
	ctx->state[3] += d;
	ctx->state[4] += e;
	ctx->state[5] += f;
	ctx->state[6] += g;
	ctx->state[7] += h;
}

static void rtmc_sha256_init(struct rtmc_sha256_ctx *ctx)
{
	ctx->state[0] = 0x6a09e667u;
	ctx->state[1] = 0xbb67ae85u;
	ctx->state[2] = 0x3c6ef372u;
	ctx->state[3] = 0xa54ff53au;
	ctx->state[4] = 0x510e527fu;
	ctx->state[5] = 0x9b05688cu;
	ctx->state[6] = 0x1f83d9abu;
	ctx->state[7] = 0x5be0cd19u;
	ctx->bitlen = 0u;
	ctx->buflen = 0u;
}

static void rtmc_sha256_update(struct rtmc_sha256_ctx *ctx, const void *data, size_t len)
{
	const uint8_t *p = (const uint8_t *)data;
	while (len > 0u)
	{
		size_t take = 64u - ctx->buflen;
		if (take > len)
			take = len;
		memcpy(ctx->buf + ctx->buflen, p, take);
		ctx->buflen += take;
		p += take;
		len -= take;
		if (ctx->buflen == 64u)
		{
			rtmc_sha256_transform(ctx, ctx->buf);
			ctx->bitlen += 512u;
			ctx->buflen = 0u;
		}
	}
}

static void rtmc_sha256_final(struct rtmc_sha256_ctx *ctx, uint8_t out_digest[32])
{
	uint64_t total_bits = ctx->bitlen + (uint64_t)ctx->buflen * 8u;
	size_t i;

	ctx->buf[ctx->buflen++] = 0x80u;
	if (ctx->buflen > 56u)
	{
		memset(ctx->buf + ctx->buflen, 0, 64u - ctx->buflen);
		rtmc_sha256_transform(ctx, ctx->buf);
		ctx->buflen = 0u;
	}
	memset(ctx->buf + ctx->buflen, 0, 56u - ctx->buflen);
	for (i = 0; i < 8; i++)
		ctx->buf[56u + i] = (uint8_t)(total_bits >> (56u - i * 8u));
	rtmc_sha256_transform(ctx, ctx->buf);

	for (i = 0; i < 8; i++)
	{
		out_digest[i * 4 + 0] = (uint8_t)(ctx->state[i] >> 24);
		out_digest[i * 4 + 1] = (uint8_t)(ctx->state[i] >> 16);
		out_digest[i * 4 + 2] = (uint8_t)(ctx->state[i] >> 8);
		out_digest[i * 4 + 3] = (uint8_t)(ctx->state[i]);
	}
}

static uint32_t rtmc_crc32(uint32_t crc, const void *data, size_t len)
{
	const uint8_t *p = (const uint8_t *)data;
	uint32_t c = ~crc;
	size_t i;

	for (i = 0; i < len; i++)
	{
		uint32_t b = p[i];
		int bit;
		c ^= b;
		for (bit = 0; bit < 8; bit++)
			c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
	}
	return ~c;
}

/* ---------- canonical LE writers/readers ---------- */

static void rtmc_put_u16(uint8_t *dst, uint16_t v)
{
	dst[0] = (uint8_t)(v & 0xFFu);
	dst[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void rtmc_put_u32(uint8_t *dst, uint32_t v)
{
	dst[0] = (uint8_t)(v & 0xFFu);
	dst[1] = (uint8_t)((v >> 8) & 0xFFu);
	dst[2] = (uint8_t)((v >> 16) & 0xFFu);
	dst[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void rtmc_put_u64(uint8_t *dst, uint64_t v)
{
	int i;
	for (i = 0; i < 8; i++)
		dst[i] = (uint8_t)((v >> (i * 8)) & 0xFFu);
}

static uint16_t rtmc_get_u16(const uint8_t *src)
{
	return (uint16_t)((uint16_t)src[0] | ((uint16_t)src[1] << 8));
}

static uint32_t rtmc_get_u32(const uint8_t *src)
{
	return ((uint32_t)src[0])
		 | ((uint32_t)src[1] << 8)
		 | ((uint32_t)src[2] << 16)
		 | ((uint32_t)src[3] << 24);
}

static uint64_t rtmc_get_u64(const uint8_t *src)
{
	uint64_t v = 0u;
	int i;
	for (i = 0; i < 8; i++)
		v |= ((uint64_t)src[i]) << (i * 8);
	return v;
}

static uint32_t rtmc_float_canonical_bits(float f)
{
	uint32_t bits = 0u;
	if (f == 0.0f)
		f = 0.0f; /* fold -0.0f -> +0.0f */
	memcpy(&bits, &f, sizeof(bits));
	return bits;
}

static uint64_t rtmc_double_canonical_bits(double d)
{
	uint64_t bits = 0u;
	if (d == 0.0)
		d = 0.0; /* fold -0.0 -> +0.0 */
	memcpy(&bits, &d, sizeof(bits));
	return bits;
}

static void rtmc_sha_u8(struct rtmc_sha256_ctx *ctx, uint8_t v)
{
	rtmc_sha256_update(ctx, &v, 1u);
}

static void rtmc_sha_u32(struct rtmc_sha256_ctx *ctx, uint32_t v)
{
	uint8_t b[4];
	rtmc_put_u32(b, v);
	rtmc_sha256_update(ctx, b, 4u);
}

static void rtmc_sha_i32(struct rtmc_sha256_ctx *ctx, int32_t v)
{
	rtmc_sha_u32(ctx, (uint32_t)v);
}

static void rtmc_sha_u64(struct rtmc_sha256_ctx *ctx, uint64_t v)
{
	uint8_t b[8];
	rtmc_put_u64(b, v);
	rtmc_sha256_update(ctx, b, 8u);
}

static void rtmc_sha_f32(struct rtmc_sha256_ctx *ctx, float v)
{
	rtmc_sha_u32(ctx, rtmc_float_canonical_bits(v));
}

static void rtmc_sha_str(struct rtmc_sha256_ctx *ctx, const char *s, int normalize_tag_path)
{
	if (!s || !s[0])
	{
		rtmc_sha_u32(ctx, 0u);
		return;
	}
	if (!normalize_tag_path)
	{
		size_t n = strlen(s);
		rtmc_sha_u32(ctx, (uint32_t)n);
		rtmc_sha256_update(ctx, s, n);
		return;
	}
	/* Normalize Halo tag path: strip leading ./ or /, lowercase ASCII, '\' -> '/' */
	while (s[0] == '/' || s[0] == '\\' || (s[0] == '.' && (s[1] == '/' || s[1] == '\\')))
	{
		if (s[0] == '.')
			s += 2;
		else
			s += 1;
	}
	{
		char stack_buf[256];
		size_t n = strlen(s);
		char *buf = (n <= sizeof(stack_buf)) ? stack_buf : (char *)malloc(n);
		size_t i;
		if (!buf)
		{
			rtmc_sha_u32(ctx, 0u);
			return;
		}
		for (i = 0; i < n; i++)
		{
			unsigned char c = (unsigned char)s[i];
			if (c == '\\')
				c = '/';
			else if (c >= 'A' && c <= 'Z')
				c = (unsigned char)(c - 'A' + 'a');
			buf[i] = (char)c;
		}
		rtmc_sha_u32(ctx, (uint32_t)n);
		rtmc_sha256_update(ctx, buf, n);
		if (buf != stack_buf)
			free(buf);
	}
}

static int rtmc_sha_f32_array(struct rtmc_sha256_ctx *ctx, const float *arr, size_t count)
{
	uint8_t chunk[256];
	size_t i = 0u;

	while (i < count)
	{
		size_t n = count - i;
		size_t k;
		if (n > 64u)
			n = 64u;
		for (k = 0; k < n; k++)
		{
			float v = arr[i + k];
			if (!isfinite(v))
				return 0;
			rtmc_put_u32(chunk + k * 4u, rtmc_float_canonical_bits(v));
		}
		rtmc_sha256_update(ctx, chunk, n * 4u);
		i += n;
	}
	return 1;
}

static void rtmc_sha_u16_array(struct rtmc_sha256_ctx *ctx, const uint16_t *arr, size_t count)
{
	uint8_t chunk[256];
	size_t i = 0u;

	while (i < count)
	{
		size_t n = count - i;
		size_t k;
		if (n > 128u)
			n = 128u;
		for (k = 0; k < n; k++)
			rtmc_put_u16(chunk + k * 2u, arr[i + k]);
		rtmc_sha256_update(ctx, chunk, n * 2u);
		i += n;
	}
}

static void rtmc_sha_u32_array(struct rtmc_sha256_ctx *ctx, const uint32_t *arr, size_t count)
{
	uint8_t chunk[256];
	size_t i = 0u;

	while (i < count)
	{
		size_t n = count - i;
		size_t k;
		if (n > 64u)
			n = 64u;
		for (k = 0; k < n; k++)
			rtmc_put_u32(chunk + k * 4u, arr[i + k]);
		rtmc_sha256_update(ctx, chunk, n * 4u);
		i += n;
	}
}

/* ---------- public fingerprinting & key API ---------- */

void rt_mesh_cache_hash_bytes(const void *data, size_t len, uint8_t out_digest[32])
{
	struct rtmc_sha256_ctx ctx;
	rtmc_sha256_init(&ctx);
	if (data && len > 0u)
		rtmc_sha256_update(&ctx, data, len);
	rtmc_sha256_final(&ctx, out_digest);
}

int rt_mesh_cache_hash_source(
	const struct rt_mesh_cache_source_desc *src,
	uint8_t out_digest[32])
{
	struct rtmc_sha256_ctx ctx;
	uint32_t present_mask = 0u;

	if (!src || !out_digest)
		return 0;
	if (src->vcount == 0u || src->tcount == 0u)
		return 0;
	if (src->vcount > RT_MESH_CACHE_MAX_VERTS || src->tcount > RT_MESH_CACHE_MAX_TRIS)
		return 0;
	if (!src->pos || !src->nrm || !src->tris)
		return 0;

	if (src->tan)                present_mask |= (1u << 0);
	if (src->bin)                present_mask |= (1u << 1);
	if (src->uv)                 present_mask |= (1u << 2);
	if (src->nodes2)             present_mask |= (1u << 3);
	if (src->weights2)           present_mask |= (1u << 4);
	if (src->mats)               present_mask |= (1u << 5);
	if (src->has_node_from_bind) present_mask |= (1u << 6);
	if (src->has_relief_digest)  present_mask |= (1u << 7);

	rtmc_sha256_init(&ctx);
	rtmc_sha256_update(&ctx, "H1MC_SRC_V1", 11u);
	rtmc_sha_u32(&ctx, src->vcount);
	rtmc_sha_u32(&ctx, src->tcount);
	rtmc_sha_u32(&ctx, present_mask);

	if (!rtmc_sha_f32_array(&ctx, src->pos, (size_t)src->vcount * 3u))
		return 0;
	if (!rtmc_sha_f32_array(&ctx, src->nrm, (size_t)src->vcount * 3u))
		return 0;
	if (src->tan && !rtmc_sha_f32_array(&ctx, src->tan, (size_t)src->vcount * 3u))
		return 0;
	if (src->bin && !rtmc_sha_f32_array(&ctx, src->bin, (size_t)src->vcount * 3u))
		return 0;
	if (src->uv && !rtmc_sha_f32_array(&ctx, src->uv, (size_t)src->vcount * 2u))
		return 0;
	if (src->nodes2)
		rtmc_sha_u16_array(&ctx, src->nodes2, (size_t)src->vcount * 2u);
	if (src->weights2 && !rtmc_sha_f32_array(&ctx, src->weights2, (size_t)src->vcount * 2u))
		return 0;

	/* Topology */
	rtmc_sha_u32_array(&ctx, src->tris, (size_t)src->tcount * 3u);
	if (src->mats)
		rtmc_sha_u16_array(&ctx, src->mats, (size_t)src->tcount);

	/* Optional node_from_bind (missing != identity because present_mask records it) */
	if (src->has_node_from_bind)
	{
		if (!rtmc_sha_f32_array(&ctx, src->node_from_bind, 12u))
			return 0;
	}

	/* Optional sampled relief fingerprint */
	if (src->has_relief_digest)
		rtmc_sha256_update(&ctx, src->relief_digest, 32u);

	rtmc_sha256_final(&ctx, out_digest);
	return 1;
}

void rt_mesh_cache_key_parent(
	const struct rt_mesh_cache_key_desc *desc,
	struct rt_mesh_cache_key *out_parent)
{
	struct rtmc_sha256_ctx ctx;
	uint32_t schema;

	if (!out_parent)
		return;
	memset(out_parent, 0, sizeof(*out_parent));
	if (!desc)
		return;

	schema = desc->mesh_format_version ? desc->mesh_format_version : (uint32_t)RT_MESH_CACHE_SCHEMA_VERSION;
	out_parent->schema_version = schema;
	out_parent->tier = RT_MESH_CACHE_TIER_PARENT;
	out_parent->is_parent = 1u;

	rtmc_sha256_init(&ctx);
	rtmc_sha256_update(&ctx, "H1MC_PARENT_V1", 14u);
	rtmc_sha_u32(&ctx, schema);

	/* Stable model, region, permutation, rigid node, source LOD */
	rtmc_sha_str(&ctx, desc->model_tag, 1);
	rtmc_sha_str(&ctx, desc->region_name, 1);
	rtmc_sha_str(&ctx, desc->permutation_name, 1);
	rtmc_sha_i32(&ctx, desc->permutation_index);
	rtmc_sha_i32(&ctx, desc->rigid_node_index);
	rtmc_sha_i32(&ctx, desc->source_lod);

	/* Source & relief fingerprints */
	rtmc_sha_u8(&ctx, desc->has_source_digest ? 1u : 0u);
	if (desc->has_source_digest)
		rtmc_sha256_update(&ctx, desc->source_digest, 32u);
	rtmc_sha_u8(&ctx, desc->has_relief_digest ? 1u : 0u);
	if (desc->has_relief_digest)
		rtmc_sha256_update(&ctx, desc->relief_digest, 32u);

	/* Recipe, generator, seed, canonical parameters */
	rtmc_sha_u32(&ctx, desc->recipe_id);
	rtmc_sha_str(&ctx, desc->recipe_name, 0);
	rtmc_sha_u32(&ctx, desc->recipe_rev);
	rtmc_sha_u32(&ctx, desc->generator_rev);
	rtmc_sha_u32(&ctx, desc->generator_settings_hash);
	rtmc_sha_u8(&ctx, desc->has_generator_settings_digest ? 1u : 0u);
	if (desc->has_generator_settings_digest)
		rtmc_sha256_update(&ctx, desc->generator_settings_digest, 32u);
	rtmc_sha_u64(&ctx, desc->shape_seed);
	rtmc_sha_u8(&ctx, desc->has_param_digest ? 1u : 0u);
	if (desc->has_param_digest)
		rtmc_sha256_update(&ctx, desc->param_digest, 32u);

	/* Material profile ONLY when geometry depends on it (material-only shading
	 * edits keep geometry reusable when geometry_depends_on_material_profile == 0). */
	rtmc_sha_u8(&ctx, desc->geometry_depends_on_material_profile ? 1u : 0u);
	if (desc->geometry_depends_on_material_profile)
	{
		rtmc_sha_u32(&ctx, desc->material_profile_id);
		rtmc_sha_str(&ctx, desc->material_profile_name, 0);
	}

	rtmc_sha256_final(&ctx, out_parent->digest);
}

void rt_mesh_cache_key_child(
	const struct rt_mesh_cache_key *parent_key,
	int32_t tier,
	const struct rt_mesh_cache_reduction_desc *reduction,
	struct rt_mesh_cache_key *out_child)
{
	struct rtmc_sha256_ctx ctx;
	struct rt_mesh_cache_reduction_desc zero_red;
	const struct rt_mesh_cache_reduction_desc *r;

	if (!out_child)
		return;
	memset(out_child, 0, sizeof(*out_child));
	if (!parent_key)
		return;

	memset(&zero_red, 0, sizeof(zero_red));
	r = reduction ? reduction : &zero_red;

	out_child->schema_version = parent_key->schema_version;
	out_child->tier = tier;
	out_child->is_parent = 0u;

	rtmc_sha256_init(&ctx);
	rtmc_sha256_update(&ctx, "H1MC_CHILD_V1", 13u);
	rtmc_sha_u32(&ctx, parent_key->schema_version);
	rtmc_sha256_update(&ctx, parent_key->digest, 32u);
	rtmc_sha_i32(&ctx, tier);
	rtmc_sha_u32(&ctx, r->simplifier_rev);
	rtmc_sha_u32(&ctx, r->target_tris);
	rtmc_sha_f32(&ctx, isfinite(r->target_error) ? r->target_error : 0.0f);
	rtmc_sha_u32(&ctx, r->flags);
	rtmc_sha_u8(&ctx, r->has_extra_digest ? 1u : 0u);
	if (r->has_extra_digest)
		rtmc_sha256_update(&ctx, r->extra_digest, 32u);

	rtmc_sha256_final(&ctx, out_child->digest);
}

void rt_mesh_cache_key_compute(
	const struct rt_mesh_cache_key_desc *desc,
	struct rt_mesh_cache_key *out_key)
{
	struct rt_mesh_cache_key parent;
	if (!desc || !out_key)
		return;
	rt_mesh_cache_key_parent(desc, &parent);
	rt_mesh_cache_key_child(&parent, desc->tier, &desc->reduction, out_key);
}

int rt_mesh_cache_key_equal(
	const struct rt_mesh_cache_key *a,
	const struct rt_mesh_cache_key *b)
{
	if (!a || !b)
		return 0;
	return a->schema_version == b->schema_version
		&& a->tier == b->tier
		&& a->is_parent == b->is_parent
		&& memcmp(a->digest, b->digest, 32u) == 0;
}

void rt_mesh_cache_key_hex(
	const struct rt_mesh_cache_key *key,
	char out_hex[65])
{
	static const char hex[] = "0123456789abcdef";
	int i;

	if (!out_hex)
		return;
	if (!key)
	{
		out_hex[0] = '\0';
		return;
	}
	for (i = 0; i < 32; i++)
	{
		out_hex[i * 2 + 0] = hex[(key->digest[i] >> 4) & 0xFu];
		out_hex[i * 2 + 1] = hex[key->digest[i] & 0xFu];
	}
	out_hex[64] = '\0';
}

/* ---------- payload helpers & strict validation ---------- */

void rt_mesh_cache_payload_init(struct rt_mesh_cache_payload *p)
{
	if (!p)
		return;
	memset(p, 0, sizeof(*p));
}

void rt_mesh_cache_payload_free(struct rt_mesh_cache_payload *p)
{
	if (!p)
		return;
	free(p->pos);
	free(p->nrm);
	free(p->tan);
	free(p->bin);
	free(p->uv);
	free(p->nodes2);
	free(p->weights2);
	free(p->tris);
	free(p->mats);
	memset(p, 0, sizeof(*p));
}

static int rtmc_payload_expected_bytes(
	uint32_t vcount,
	uint32_t tcount,
	uint32_t flags,
	uint64_t *out_bytes)
{
	uint64_t v = vcount;
	uint64_t t = tcount;
	uint64_t bytes = 0u;

	if (vcount == 0u || tcount == 0u)
		return 0;
	if (vcount > RT_MESH_CACHE_MAX_VERTS || tcount > RT_MESH_CACHE_MAX_TRIS)
		return 0;

	/* pos(3f) + nrm(3f) + tan(3f) + bin(3f) + uv(2f) = 14 floats = 56 bytes/vert */
	bytes += v * 14u * sizeof(float);
	if (flags & RT_MESH_CACHE_FLAG_SKINNED)
		bytes += v * (2u * sizeof(uint16_t) + 2u * sizeof(float));
	/* tris(3u32) = 12 bytes/tri */
	bytes += t * 3u * sizeof(uint32_t);
	if (flags & RT_MESH_CACHE_FLAG_HAS_MATS)
		bytes += t * sizeof(uint16_t);

	if (out_bytes)
		*out_bytes = bytes;
	return 1;
}

uint64_t rt_mesh_cache_payload_bytes(const struct rt_mesh_cache_payload *p)
{
	uint64_t bytes = 0u;
	if (!p)
		return 0u;
	if (!rtmc_payload_expected_bytes(p->vcount, p->tcount, p->flags, &bytes))
		return 0u;
	return bytes;
}

int rt_mesh_cache_payload_alloc(
	struct rt_mesh_cache_payload *p,
	uint32_t vcount,
	uint32_t tcount,
	uint32_t flags)
{
	if (!p)
		return 0;
	rt_mesh_cache_payload_init(p);
	if (!rtmc_payload_expected_bytes(vcount, tcount, flags, NULL))
		return 0;

	p->pos  = (float *)calloc((size_t)vcount * 3u, sizeof(float));
	p->nrm  = (float *)calloc((size_t)vcount * 3u, sizeof(float));
	p->tan  = (float *)calloc((size_t)vcount * 3u, sizeof(float));
	p->bin  = (float *)calloc((size_t)vcount * 3u, sizeof(float));
	p->uv   = (float *)calloc((size_t)vcount * 2u, sizeof(float));
	p->tris = (uint32_t *)calloc((size_t)tcount * 3u, sizeof(uint32_t));
	if (flags & RT_MESH_CACHE_FLAG_SKINNED)
	{
		p->nodes2   = (uint16_t *)calloc((size_t)vcount * 2u, sizeof(uint16_t));
		p->weights2 = (float *)calloc((size_t)vcount * 2u, sizeof(float));
	}
	if (flags & RT_MESH_CACHE_FLAG_HAS_MATS)
		p->mats = (uint16_t *)calloc((size_t)tcount, sizeof(uint16_t));

	if (!p->pos || !p->nrm || !p->tan || !p->bin || !p->uv || !p->tris
		|| ((flags & RT_MESH_CACHE_FLAG_SKINNED) && (!p->nodes2 || !p->weights2))
		|| ((flags & RT_MESH_CACHE_FLAG_HAS_MATS) && !p->mats))
	{
		rt_mesh_cache_payload_free(p);
		return 0;
	}

	p->vcount = vcount;
	p->tcount = tcount;
	p->opaque_count = tcount;
	p->flags = flags;
	return 1;
}

int rt_mesh_cache_payload_copy(
	struct rt_mesh_cache_payload *dst,
	const struct rt_mesh_cache_payload *src)
{
	if (!dst || !src)
		return 0;
	if (!rt_mesh_cache_payload_alloc(dst, src->vcount, src->tcount, src->flags))
		return 0;

	dst->opaque_count   = src->opaque_count;
	dst->source_tcount  = src->source_tcount;
	dst->recipe_id      = src->recipe_id;
	dst->recipe_rev     = src->recipe_rev;
	dst->tier           = src->tier;
	dst->min_area_ratio = src->min_area_ratio;

	memcpy(dst->pos, src->pos, (size_t)src->vcount * 3u * sizeof(float));
	memcpy(dst->nrm, src->nrm, (size_t)src->vcount * 3u * sizeof(float));
	memcpy(dst->tan, src->tan, (size_t)src->vcount * 3u * sizeof(float));
	memcpy(dst->bin, src->bin, (size_t)src->vcount * 3u * sizeof(float));
	memcpy(dst->uv,  src->uv,  (size_t)src->vcount * 2u * sizeof(float));
	memcpy(dst->tris, src->tris, (size_t)src->tcount * 3u * sizeof(uint32_t));
	if (src->flags & RT_MESH_CACHE_FLAG_SKINNED)
	{
		memcpy(dst->nodes2, src->nodes2, (size_t)src->vcount * 2u * sizeof(uint16_t));
		memcpy(dst->weights2, src->weights2, (size_t)src->vcount * 2u * sizeof(float));
	}
	if (src->flags & RT_MESH_CACHE_FLAG_HAS_MATS)
		memcpy(dst->mats, src->mats, (size_t)src->tcount * sizeof(uint16_t));

	return 1;
}

static void rtmc_set_err(char *err_buf, size_t err_size, const char *msg)
{
	if (err_buf && err_size > 0u)
		snprintf(err_buf, err_size, "%s", msg ? msg : "invalid");
}

int rt_mesh_cache_validate_payload(
	const struct rt_mesh_cache_payload *p,
	char *err_buf,
	size_t err_size)
{
	uint32_t i;

	if (err_buf && err_size > 0u)
		err_buf[0] = '\0';
	if (!p)
	{
		rtmc_set_err(err_buf, err_size, "null payload");
		return 0;
	}
	if (p->vcount == 0u || p->tcount == 0u)
	{
		rtmc_set_err(err_buf, err_size, "zero vertex or triangle count");
		return 0;
	}
	if (p->vcount > RT_MESH_CACHE_MAX_VERTS || p->tcount > RT_MESH_CACHE_MAX_TRIS)
	{
		rtmc_set_err(err_buf, err_size, "vertex or triangle count exceeds limit");
		return 0;
	}
	if (p->opaque_count > p->tcount)
	{
		rtmc_set_err(err_buf, err_size, "opaque_count exceeds tcount");
		return 0;
	}
	if (!isfinite(p->min_area_ratio))
	{
		rtmc_set_err(err_buf, err_size, "non-finite min_area_ratio");
		return 0;
	}
	if (!p->pos || !p->nrm || !p->tan || !p->bin || !p->uv || !p->tris)
	{
		rtmc_set_err(err_buf, err_size, "missing required attribute array");
		return 0;
	}
	if ((p->flags & RT_MESH_CACHE_FLAG_SKINNED) && (!p->nodes2 || !p->weights2))
	{
		rtmc_set_err(err_buf, err_size, "skinned flag set without skinning arrays");
		return 0;
	}
	if ((p->flags & RT_MESH_CACHE_FLAG_HAS_MATS) && !p->mats)
	{
		rtmc_set_err(err_buf, err_size, "has_mats flag set without mats array");
		return 0;
	}

	for (i = 0u; i < p->vcount; i++)
	{
		const float *pos = p->pos + (size_t)i * 3u;
		const float *nrm = p->nrm + (size_t)i * 3u;
		const float *tan = p->tan + (size_t)i * 3u;
		const float *bin = p->bin + (size_t)i * 3u;
		const float *uv  = p->uv  + (size_t)i * 2u;
		float n2, t2, b2;

		if (!isfinite(pos[0]) || !isfinite(pos[1]) || !isfinite(pos[2]))
		{
			rtmc_set_err(err_buf, err_size, "non-finite vertex position");
			return 0;
		}
		if (!isfinite(nrm[0]) || !isfinite(nrm[1]) || !isfinite(nrm[2])
			|| !isfinite(tan[0]) || !isfinite(tan[1]) || !isfinite(tan[2])
			|| !isfinite(bin[0]) || !isfinite(bin[1]) || !isfinite(bin[2]))
		{
			rtmc_set_err(err_buf, err_size, "non-finite TBN attribute");
			return 0;
		}
		n2 = nrm[0] * nrm[0] + nrm[1] * nrm[1] + nrm[2] * nrm[2];
		t2 = tan[0] * tan[0] + tan[1] * tan[1] + tan[2] * tan[2];
		b2 = bin[0] * bin[0] + bin[1] * bin[1] + bin[2] * bin[2];
		if (!(n2 > 1e-12f) || !(t2 > 1e-12f) || !(b2 > 1e-12f))
		{
			rtmc_set_err(err_buf, err_size, "degenerate zero-length TBN vector");
			return 0;
		}
		if (!isfinite(uv[0]) || !isfinite(uv[1]))
		{
			rtmc_set_err(err_buf, err_size, "non-finite UV attribute");
			return 0;
		}
		if (p->flags & RT_MESH_CACHE_FLAG_SKINNED)
		{
			float w0 = p->weights2[(size_t)i * 2u + 0u];
			float w1 = p->weights2[(size_t)i * 2u + 1u];
			if (!isfinite(w0) || !isfinite(w1) || w0 < -1e-4f || w1 < -1e-4f || (w0 + w1) <= 1e-6f)
			{
				rtmc_set_err(err_buf, err_size, "invalid skinning weights");
				return 0;
			}
		}
	}

	for (i = 0u; i < p->tcount * 3u; i++)
	{
		if (p->tris[i] >= p->vcount)
		{
			rtmc_set_err(err_buf, err_size, "triangle index out of range");
			return 0;
		}
	}

	return 1;
}

/* ---------- binary disk serialization (128-byte fixed header) ---------- */

#define RTMC_FILE_HEADER_BYTES 128u
#define RTMC_FILE_MAGIC_0 'H'
#define RTMC_FILE_MAGIC_1 '1'
#define RTMC_FILE_MAGIC_2 'M'
#define RTMC_FILE_MAGIC_3 'C'

/*
 * Serialized header layout (128 bytes, little-endian):
 *   [  0..  3] magic ("H1MC")
 *   [  4..  7] schema_version (u32)
 *   [  8.. 11] header_bytes   (u32 = 128)
 *   [ 12.. 15] flags          (u32)
 *   [ 16.. 47] key_digest     (32 bytes)
 *   [ 48.. 51] vcount         (u32)
 *   [ 52.. 55] tcount         (u32)
 *   [ 56.. 59] opaque_count   (u32)
 *   [ 60.. 63] source_tcount  (u32)
 *   [ 64.. 67] recipe_id      (u32)
 *   [ 68.. 71] recipe_rev     (u32)
 *   [ 72.. 75] tier           (i32)
 *   [ 76.. 79] reserved       (u32 = 0)
 *   [ 80.. 87] min_area_ratio (f64 bits)
 *   [ 88.. 95] payload_bytes  (u64)
 *   [ 96..127] payload_sha256 (32 bytes) -> wait: we also want CRC32!
 *
 * Revised 136-byte header layout (136 bytes, little-endian):
 *   [  0..  3] magic ("H1MC")
 *   [  4..  7] schema_version (u32)
 *   [  8.. 11] header_bytes   (u32 = 136)
 *   [ 12.. 15] flags          (u32)
 *   [ 16.. 47] key_digest     (32 bytes)
 *   [ 48.. 51] vcount         (u32)
 *   [ 52.. 55] tcount         (u32)
 *   [ 56.. 59] opaque_count   (u32)
 *   [ 60.. 63] source_tcount  (u32)
 *   [ 64.. 67] recipe_id      (u32)
 *   [ 68.. 71] recipe_rev     (u32)
 *   [ 72.. 75] tier           (i32)
 *   [ 76.. 79] payload_crc32  (u32)
 *   [ 80.. 87] min_area_ratio (f64 bits)
 *   [ 88.. 95] payload_bytes  (u64)
 *   [ 96..127] payload_sha256 (32 bytes)
 *   [128..131] header_crc32   (u32 over bytes [0..127])
 *   [132..135] reserved       (u32 = 0)
 */
#undef RTMC_FILE_HEADER_BYTES
#define RTMC_FILE_HEADER_BYTES 136u

static uint8_t *rtmc_pack_payload(const struct rt_mesh_cache_payload *p, size_t *out_len)
{
	uint64_t total_u64 = 0u;
	uint8_t *buf;
	uint8_t *cur;
	size_t i;

	if (!rtmc_payload_expected_bytes(p->vcount, p->tcount, p->flags, &total_u64))
		return NULL;
	if (total_u64 > (uint64_t)((size_t)-1))
		return NULL;

	buf = (uint8_t *)malloc((size_t)total_u64);
	if (!buf)
		return NULL;
	cur = buf;

	for (i = 0; i < (size_t)p->vcount * 3u; i++, cur += 4u)
		rtmc_put_u32(cur, rtmc_float_canonical_bits(p->pos[i]));
	for (i = 0; i < (size_t)p->vcount * 3u; i++, cur += 4u)
		rtmc_put_u32(cur, rtmc_float_canonical_bits(p->nrm[i]));
	for (i = 0; i < (size_t)p->vcount * 3u; i++, cur += 4u)
		rtmc_put_u32(cur, rtmc_float_canonical_bits(p->tan[i]));
	for (i = 0; i < (size_t)p->vcount * 3u; i++, cur += 4u)
		rtmc_put_u32(cur, rtmc_float_canonical_bits(p->bin[i]));
	for (i = 0; i < (size_t)p->vcount * 2u; i++, cur += 4u)
		rtmc_put_u32(cur, rtmc_float_canonical_bits(p->uv[i]));
	if (p->flags & RT_MESH_CACHE_FLAG_SKINNED)
	{
		for (i = 0; i < (size_t)p->vcount * 2u; i++, cur += 2u)
			rtmc_put_u16(cur, p->nodes2[i]);
		for (i = 0; i < (size_t)p->vcount * 2u; i++, cur += 4u)
			rtmc_put_u32(cur, rtmc_float_canonical_bits(p->weights2[i]));
	}
	for (i = 0; i < (size_t)p->tcount * 3u; i++, cur += 4u)
		rtmc_put_u32(cur, p->tris[i]);
	if (p->flags & RT_MESH_CACHE_FLAG_HAS_MATS)
	{
		for (i = 0; i < (size_t)p->tcount; i++, cur += 2u)
			rtmc_put_u16(cur, p->mats[i]);
	}

	*out_len = (size_t)total_u64;
	return buf;
}

static int rtmc_unpack_payload(
	const uint8_t *buf,
	size_t len,
	uint32_t vcount,
	uint32_t tcount,
	uint32_t flags,
	struct rt_mesh_cache_payload *out)
{
	uint64_t expected = 0u;
	const uint8_t *cur = buf;
	size_t i;

	if (!rtmc_payload_expected_bytes(vcount, tcount, flags, &expected))
		return 0;
	if ((uint64_t)len != expected)
		return 0;
	if (!rt_mesh_cache_payload_alloc(out, vcount, tcount, flags))
		return 0;

	for (i = 0; i < (size_t)vcount * 3u; i++, cur += 4u)
	{
		uint32_t bits = rtmc_get_u32(cur);
		memcpy(&out->pos[i], &bits, 4u);
	}
	for (i = 0; i < (size_t)vcount * 3u; i++, cur += 4u)
	{
		uint32_t bits = rtmc_get_u32(cur);
		memcpy(&out->nrm[i], &bits, 4u);
	}
	for (i = 0; i < (size_t)vcount * 3u; i++, cur += 4u)
	{
		uint32_t bits = rtmc_get_u32(cur);
		memcpy(&out->tan[i], &bits, 4u);
	}
	for (i = 0; i < (size_t)vcount * 3u; i++, cur += 4u)
	{
		uint32_t bits = rtmc_get_u32(cur);
		memcpy(&out->bin[i], &bits, 4u);
	}
	for (i = 0; i < (size_t)vcount * 2u; i++, cur += 4u)
	{
		uint32_t bits = rtmc_get_u32(cur);
		memcpy(&out->uv[i], &bits, 4u);
	}
	if (flags & RT_MESH_CACHE_FLAG_SKINNED)
	{
		for (i = 0; i < (size_t)vcount * 2u; i++, cur += 2u)
			out->nodes2[i] = rtmc_get_u16(cur);
		for (i = 0; i < (size_t)vcount * 2u; i++, cur += 4u)
		{
			uint32_t bits = rtmc_get_u32(cur);
			memcpy(&out->weights2[i], &bits, 4u);
		}
	}
	for (i = 0; i < (size_t)tcount * 3u; i++, cur += 4u)
		out->tris[i] = rtmc_get_u32(cur);
	if (flags & RT_MESH_CACHE_FLAG_HAS_MATS)
	{
		for (i = 0; i < (size_t)tcount; i++, cur += 2u)
			out->mats[i] = rtmc_get_u16(cur);
	}

	return 1;
}

/* ---------- OS directory, atomic write, and cache root ---------- */

static int rtmc_mkdir_one(const char *path)
{
#ifdef _WIN32
	if (_mkdir(path) == 0 || errno == EEXIST)
		return 1;
	return 0;
#else
	if (mkdir(path, 0755) == 0 || errno == EEXIST)
		return 1;
	return 0;
#endif
}

static int rtmc_mkdir_p(const char *path)
{
	char buf[1024];
	char *p;
	size_t n;

	if (!path || !path[0])
		return 0;
	n = strlen(path);
	if (n >= sizeof(buf))
		return 0;
	memcpy(buf, path, n + 1u);

	for (p = buf + 1; *p; p++)
	{
		if (*p == '/' || *p == '\\')
		{
			char saved = *p;
			*p = '\0';
#ifdef _WIN32
			if (!(p - buf == 2 && buf[1] == ':'))
#endif
				rtmc_mkdir_one(buf);
			*p = saved;
		}
	}
	return rtmc_mkdir_one(buf);
}

static void rtmc_resolve_default_root(char *out, size_t out_size)
{
	const char *env_override = getenv("HALO_RT_MESH_CACHE_DIR");
	const char *xdg = getenv("XDG_CACHE_HOME");
	const char *home = getenv("HOME");

	out[0] = '\0';
	if (env_override && env_override[0])
	{
		snprintf(out, out_size, "%s", env_override);
		return;
	}
#ifdef _WIN32
	{
		const char *local = getenv("LOCALAPPDATA");
		(void)xdg;
		(void)home;
		if (local && local[0])
			snprintf(out, out_size, "%s\\OpenH1\\rt_mesh_cache", local);
	}
#else
	if (xdg && xdg[0])
		snprintf(out, out_size, "%s/openh1/rt_mesh_cache", xdg);
	else if (home && home[0])
		snprintf(out, out_size, "%s/.cache/openh1/rt_mesh_cache", home);
#endif
}

static int rtmc_write_all_fd(int fd, const uint8_t *data, size_t len)
{
#ifdef _WIN32
	(void)fd;
	(void)data;
	(void)len;
	return 0;
#else
	size_t off = 0u;
	while (off < len)
	{
		ssize_t w = write(fd, data + off, len - off);
		if (w < 0)
		{
			if (errno == EINTR)
				continue;
			return 0;
		}
		if (w == 0)
			return 0;
		off += (size_t)w;
	}
	return 1;
#endif
}

static int rtmc_disk_write_atomic(
	const char *root,
	const struct rt_mesh_cache_key *key,
	const struct rt_mesh_cache_payload *payload,
	uint64_t seq)
{
	char hex[65];
	char final_path[1200];
	char tmp_path[1280];
	uint8_t header[RTMC_FILE_HEADER_BYTES];
	uint8_t *body = NULL;
	size_t body_len = 0u;
	uint8_t body_sha[32];
	uint32_t body_crc;
	uint32_t hdr_crc;
	unsigned long pid;
	int ok = 0;

	if (!root || !root[0] || !key || !payload)
		return 0;
	if (!rtmc_mkdir_p(root))
		return 0;

	body = rtmc_pack_payload(payload, &body_len);
	if (!body)
		return 0;

	rt_mesh_cache_hash_bytes(body, body_len, body_sha);
	body_crc = rtmc_crc32(0u, body, body_len);

	memset(header, 0, sizeof(header));
	header[0] = RTMC_FILE_MAGIC_0;
	header[1] = RTMC_FILE_MAGIC_1;
	header[2] = RTMC_FILE_MAGIC_2;
	header[3] = RTMC_FILE_MAGIC_3;
	rtmc_put_u32(header + 4u, key->schema_version ? key->schema_version : (uint32_t)RT_MESH_CACHE_SCHEMA_VERSION);
	rtmc_put_u32(header + 8u, RTMC_FILE_HEADER_BYTES);
	rtmc_put_u32(header + 12u, payload->flags);
	memcpy(header + 16u, key->digest, 32u);
	rtmc_put_u32(header + 48u, payload->vcount);
	rtmc_put_u32(header + 52u, payload->tcount);
	rtmc_put_u32(header + 56u, payload->opaque_count);
	rtmc_put_u32(header + 60u, payload->source_tcount);
	rtmc_put_u32(header + 64u, payload->recipe_id);
	rtmc_put_u32(header + 68u, payload->recipe_rev);
	rtmc_put_u32(header + 72u, (uint32_t)payload->tier);
	rtmc_put_u32(header + 76u, body_crc);
	rtmc_put_u64(header + 80u, rtmc_double_canonical_bits(payload->min_area_ratio));
	rtmc_put_u64(header + 88u, (uint64_t)body_len);
	memcpy(header + 96u, body_sha, 32u);
	hdr_crc = rtmc_crc32(0u, header, 128u);
	rtmc_put_u32(header + 128u, hdr_crc);
	rtmc_put_u32(header + 132u, 0u);

	rt_mesh_cache_key_hex(key, hex);
#ifdef _WIN32
	pid = (unsigned long)_getpid();
	if (snprintf(final_path, sizeof(final_path), "%s\\%s.h1mc", root, hex) >= (int)sizeof(final_path)
		|| snprintf(tmp_path, sizeof(tmp_path), "%s\\.%s.tmp.%lu.%llu",
			root, hex, pid, (unsigned long long)seq) >= (int)sizeof(tmp_path))
	{
		free(body);
		return 0;
	}
	{
		FILE *fp = fopen(tmp_path, "wb");
		if (fp)
		{
			ok = (fwrite(header, 1u, sizeof(header), fp) == sizeof(header))
				&& (fwrite(body, 1u, body_len, fp) == body_len)
				&& (fflush(fp) == 0);
			if (fclose(fp) != 0)
				ok = 0;
			if (ok)
			{
				if (!MoveFileExA(tmp_path, final_path, MOVEFILE_REPLACE_EXISTING))
					ok = 0;
			}
			if (!ok)
				remove(tmp_path);
		}
	}
#else
	pid = (unsigned long)getpid();
	if (snprintf(final_path, sizeof(final_path), "%s/%s.h1mc", root, hex) >= (int)sizeof(final_path)
		|| snprintf(tmp_path, sizeof(tmp_path), "%s/.%s.tmp.%lu.%llu",
			root, hex, pid, (unsigned long long)seq) >= (int)sizeof(tmp_path))
	{
		free(body);
		return 0;
	}
	{
		int fd = open(tmp_path, O_CREAT | O_EXCL | O_WRONLY, 0644);
		if (fd >= 0)
		{
			ok = rtmc_write_all_fd(fd, header, sizeof(header))
				&& rtmc_write_all_fd(fd, body, body_len);
			if (ok)
				(void)fsync(fd);
			if (close(fd) != 0)
				ok = 0;
			if (ok)
			{
				if (rename(tmp_path, final_path) != 0)
					ok = 0;
			}
			if (!ok)
				unlink(tmp_path);
		}
	}
#endif

	free(body);
	return ok;
}

/* Load and strictly validate an on-disk entry.
 * Returns:
 *   RT_MESH_CACHE_DISK_HIT         (valid; out_payload populated)
 *   RT_MESH_CACHE_MISS             (file does not exist)
 *   RT_MESH_CACHE_CORRUPT_FALLBACK (file exists but failed any check) */
static enum rt_mesh_cache_status rtmc_disk_load(
	const char *root,
	const struct rt_mesh_cache_key *key,
	struct rt_mesh_cache_payload *out_payload)
{
	char hex[65];
	char path[1200];
	FILE *fp = NULL;
	uint8_t header[RTMC_FILE_HEADER_BYTES];
	uint8_t *body = NULL;
	long long file_size = -1;
	uint32_t schema, hdr_bytes, flags, vcount, tcount, opaque_count, source_tcount;
	uint32_t recipe_id, recipe_rev, payload_crc, hdr_crc, calc_hdr_crc, calc_body_crc;
	int32_t tier;
	uint64_t payload_bytes = 0u, expected_bytes = 0u, min_area_bits = 0u;
	uint8_t calc_sha[32];
	char err_buf[128];

	if (!root || !root[0] || !key || !out_payload)
		return RT_MESH_CACHE_MISS;

	rt_mesh_cache_key_hex(key, hex);
#ifdef _WIN32
	if (snprintf(path, sizeof(path), "%s\\%s.h1mc", root, hex) >= (int)sizeof(path))
		return RT_MESH_CACHE_MISS;
#else
	if (snprintf(path, sizeof(path), "%s/%s.h1mc", root, hex) >= (int)sizeof(path))
		return RT_MESH_CACHE_MISS;
#endif

	fp = fopen(path, "rb");
	if (!fp)
		return RT_MESH_CACHE_MISS;

	if (fseek(fp, 0, SEEK_END) != 0)
	{
		fclose(fp);
		return RT_MESH_CACHE_CORRUPT_FALLBACK;
	}
	file_size = (long long)ftell(fp);
	if (file_size < (long long)RTMC_FILE_HEADER_BYTES || fseek(fp, 0, SEEK_SET) != 0)
	{
		fclose(fp);
		return RT_MESH_CACHE_CORRUPT_FALLBACK;
	}
	if (fread(header, 1u, RTMC_FILE_HEADER_BYTES, fp) != RTMC_FILE_HEADER_BYTES)
	{
		fclose(fp);
		return RT_MESH_CACHE_CORRUPT_FALLBACK;
	}

	/* Verify magic, header size, schema, header CRC32, and key digest */
	if (header[0] != RTMC_FILE_MAGIC_0 || header[1] != RTMC_FILE_MAGIC_1
		|| header[2] != RTMC_FILE_MAGIC_2 || header[3] != RTMC_FILE_MAGIC_3)
	{
		fclose(fp);
		return RT_MESH_CACHE_CORRUPT_FALLBACK;
	}
	schema       = rtmc_get_u32(header + 4u);
	hdr_bytes    = rtmc_get_u32(header + 8u);
	flags        = rtmc_get_u32(header + 12u);
	vcount       = rtmc_get_u32(header + 48u);
	tcount       = rtmc_get_u32(header + 52u);
	opaque_count = rtmc_get_u32(header + 56u);
	source_tcount = rtmc_get_u32(header + 60u);
	recipe_id    = rtmc_get_u32(header + 64u);
	recipe_rev   = rtmc_get_u32(header + 68u);
	tier         = (int32_t)rtmc_get_u32(header + 72u);
	payload_crc  = rtmc_get_u32(header + 76u);
	min_area_bits = rtmc_get_u64(header + 80u);
	payload_bytes = rtmc_get_u64(header + 88u);
	hdr_crc      = rtmc_get_u32(header + 128u);

	calc_hdr_crc = rtmc_crc32(0u, header, 128u);
	if (hdr_bytes != RTMC_FILE_HEADER_BYTES || hdr_crc != calc_hdr_crc)
	{
		fclose(fp);
		return RT_MESH_CACHE_CORRUPT_FALLBACK;
	}
	if (schema != (key->schema_version ? key->schema_version : (uint32_t)RT_MESH_CACHE_SCHEMA_VERSION))
	{
		fclose(fp);
		return RT_MESH_CACHE_CORRUPT_FALLBACK;
	}
	if (memcmp(header + 16u, key->digest, 32u) != 0)
	{
		fclose(fp);
		return RT_MESH_CACHE_CORRUPT_FALLBACK;
	}
	if (!rtmc_payload_expected_bytes(vcount, tcount, flags, &expected_bytes)
		|| payload_bytes != expected_bytes
		|| (uint64_t)file_size != (uint64_t)RTMC_FILE_HEADER_BYTES + payload_bytes)
	{
		fclose(fp);
		return RT_MESH_CACHE_CORRUPT_FALLBACK;
	}

	body = (uint8_t *)malloc((size_t)payload_bytes);
	if (!body)
	{
		fclose(fp);
		return RT_MESH_CACHE_CORRUPT_FALLBACK;
	}
	if (fread(body, 1u, (size_t)payload_bytes, fp) != (size_t)payload_bytes)
	{
		free(body);
		fclose(fp);
		return RT_MESH_CACHE_CORRUPT_FALLBACK;
	}
	fclose(fp);

	calc_body_crc = rtmc_crc32(0u, body, (size_t)payload_bytes);
	rt_mesh_cache_hash_bytes(body, (size_t)payload_bytes, calc_sha);
	if (calc_body_crc != payload_crc || memcmp(calc_sha, header + 96u, 32u) != 0)
	{
		free(body);
		return RT_MESH_CACHE_CORRUPT_FALLBACK;
	}

	rt_mesh_cache_payload_init(out_payload);
	if (!rtmc_unpack_payload(body, (size_t)payload_bytes, vcount, tcount, flags, out_payload))
	{
		free(body);
		rt_mesh_cache_payload_free(out_payload);
		return RT_MESH_CACHE_CORRUPT_FALLBACK;
	}
	free(body);

	out_payload->opaque_count  = opaque_count;
	out_payload->source_tcount = source_tcount;
	out_payload->recipe_id     = recipe_id;
	out_payload->recipe_rev    = recipe_rev;
	out_payload->tier          = tier;
	memcpy(&out_payload->min_area_ratio, &min_area_bits, sizeof(double));

	if (!rt_mesh_cache_validate_payload(out_payload, err_buf, sizeof(err_buf)))
	{
		rt_mesh_cache_payload_free(out_payload);
		return RT_MESH_CACHE_CORRUPT_FALLBACK;
	}

	return RT_MESH_CACHE_DISK_HIT;
}

/* ---------- thread-safe cache instance & single-flight dedup ---------- */

struct rtmc_entry
{
	struct rt_mesh_cache_key     key;
	struct rt_mesh_cache_payload payload;
	uint64_t                     resident_bytes;
	uint64_t                     hits;
	struct rtmc_entry           *next;
};

struct rtmc_inflight
{
	struct rt_mesh_cache_key key;
	struct rtmc_inflight    *next;
};

struct rt_mesh_cache
{
#ifdef _WIN32
	CRITICAL_SECTION   lock;
	CONDITION_VARIABLE cv;
#else
	pthread_mutex_t    lock;
	pthread_cond_t     cv;
#endif
	char                       root[1024];
	struct rtmc_entry         *entries;
	struct rtmc_inflight      *inflight;
	uint64_t                   tmp_seq;
	struct rt_mesh_cache_stats stats;
};

static void rtmc_lock(struct rt_mesh_cache *c)
{
#ifdef _WIN32
	EnterCriticalSection(&c->lock);
#else
	pthread_mutex_lock(&c->lock);
#endif
}

static void rtmc_unlock(struct rt_mesh_cache *c)
{
#ifdef _WIN32
	LeaveCriticalSection(&c->lock);
#else
	pthread_mutex_unlock(&c->lock);
#endif
}

static void rtmc_wait(struct rt_mesh_cache *c)
{
#ifdef _WIN32
	SleepConditionVariableCS(&c->cv, &c->lock, INFINITE);
#else
	pthread_cond_wait(&c->cv, &c->lock);
#endif
}

static void rtmc_broadcast(struct rt_mesh_cache *c)
{
#ifdef _WIN32
	WakeAllConditionVariable(&c->cv);
#else
	pthread_cond_broadcast(&c->cv);
#endif
}

static struct rtmc_entry *rtmc_find_locked(
	struct rt_mesh_cache *c,
	const struct rt_mesh_cache_key *key)
{
	struct rtmc_entry *e;
	for (e = c->entries; e; e = e->next)
	{
		if (rt_mesh_cache_key_equal(&e->key, key))
			return e;
	}
	return NULL;
}

static struct rtmc_inflight *rtmc_find_inflight_locked(
	struct rt_mesh_cache *c,
	const struct rt_mesh_cache_key *key)
{
	struct rtmc_inflight *f;
	for (f = c->inflight; f; f = f->next)
	{
		if (rt_mesh_cache_key_equal(&f->key, key))
			return f;
	}
	return NULL;
}

static void rtmc_remove_inflight_locked(
	struct rt_mesh_cache *c,
	struct rtmc_inflight *node)
{
	struct rtmc_inflight **pp = &c->inflight;
	while (*pp)
	{
		if (*pp == node)
		{
			*pp = node->next;
			return;
		}
		pp = &(*pp)->next;
	}
}

struct rt_mesh_cache *rt_mesh_cache_create(const char *cache_root_override)
{
	struct rt_mesh_cache *c = (struct rt_mesh_cache *)calloc(1u, sizeof(*c));
	if (!c)
		return NULL;
#ifdef _WIN32
	InitializeCriticalSection(&c->lock);
	InitializeConditionVariable(&c->cv);
#else
	pthread_mutex_init(&c->lock, NULL);
	pthread_cond_init(&c->cv, NULL);
#endif
	if (cache_root_override && cache_root_override[0])
		snprintf(c->root, sizeof(c->root), "%s", cache_root_override);
	else
		rtmc_resolve_default_root(c->root, sizeof(c->root));
	return c;
}

void rt_mesh_cache_clear_memory(struct rt_mesh_cache *cache)
{
	struct rtmc_entry *e;
	if (!cache)
		return;
	rtmc_lock(cache);
	e = cache->entries;
	cache->entries = NULL;
	cache->stats.resident_entries = 0u;
	cache->stats.resident_bytes = 0u;
	rtmc_unlock(cache);

	while (e)
	{
		struct rtmc_entry *next = e->next;
		rt_mesh_cache_payload_free(&e->payload);
		free(e);
		e = next;
	}
}

void rt_mesh_cache_destroy(struct rt_mesh_cache *cache)
{
	if (!cache)
		return;
	rt_mesh_cache_clear_memory(cache);
#ifdef _WIN32
	DeleteCriticalSection(&cache->lock);
#else
	pthread_cond_destroy(&cache->cv);
	pthread_mutex_destroy(&cache->lock);
#endif
	free(cache);
}

const char *rt_mesh_cache_root(const struct rt_mesh_cache *cache)
{
	return cache ? cache->root : "";
}

int rt_mesh_cache_entry_path(
	const struct rt_mesh_cache *cache,
	const struct rt_mesh_cache_key *key,
	char *out_path,
	size_t out_size)
{
	char hex[65];
	if (!cache || !key || !out_path || out_size == 0u || !cache->root[0])
		return 0;
	rt_mesh_cache_key_hex(key, hex);
#ifdef _WIN32
	return snprintf(out_path, out_size, "%s\\%s.h1mc", cache->root, hex) < (int)out_size;
#else
	return snprintf(out_path, out_size, "%s/%s.h1mc", cache->root, hex) < (int)out_size;
#endif
}

/* Insert an already-validated payload (takes ownership of payload buffers on success). */
static struct rtmc_entry *rtmc_insert_owned_locked(
	struct rt_mesh_cache *c,
	const struct rt_mesh_cache_key *key,
	struct rt_mesh_cache_payload *owned_payload,
	int *out_already_existed)
{
	struct rtmc_entry *existing = rtmc_find_locked(c, key);
	struct rtmc_entry *entry;

	if (existing)
	{
		if (out_already_existed)
			*out_already_existed = 1;
		existing->hits++;
		rt_mesh_cache_payload_free(owned_payload);
		return existing;
	}
	if (out_already_existed)
		*out_already_existed = 0;

	entry = (struct rtmc_entry *)calloc(1u, sizeof(*entry));
	if (!entry)
	{
		rt_mesh_cache_payload_free(owned_payload);
		return NULL;
	}
	entry->key = *key;
	entry->payload = *owned_payload;
	memset(owned_payload, 0, sizeof(*owned_payload));
	entry->resident_bytes = rt_mesh_cache_payload_bytes(&entry->payload);
	entry->hits = 1u;
	entry->next = c->entries;
	c->entries = entry;
	c->stats.resident_entries++;
	c->stats.resident_bytes += entry->resident_bytes;
	return entry;
}

enum rt_mesh_cache_status rt_mesh_cache_lookup(
	struct rt_mesh_cache *cache,
	const struct rt_mesh_cache_key *key,
	const struct rt_mesh_cache_payload **out_payload)
{
	struct rtmc_entry *e;
	struct rt_mesh_cache_payload loaded;
	enum rt_mesh_cache_status disk_st;
	char root_copy[1024];

	if (out_payload)
		*out_payload = NULL;
	if (!cache || !key)
		return RT_MESH_CACHE_INVALID;

	rtmc_lock(cache);
	e = rtmc_find_locked(cache, key);
	if (e)
	{
		e->hits++;
		cache->stats.mem_hits++;
		if (out_payload)
			*out_payload = &e->payload;
		rtmc_unlock(cache);
		return RT_MESH_CACHE_MEM_HIT;
	}
	snprintf(root_copy, sizeof(root_copy), "%s", cache->root);
	rtmc_unlock(cache);

	rt_mesh_cache_payload_init(&loaded);
	disk_st = rtmc_disk_load(root_copy, key, &loaded);
	if (disk_st == RT_MESH_CACHE_DISK_HIT)
	{
		int existed = 0;
		rtmc_lock(cache);
		e = rtmc_insert_owned_locked(cache, key, &loaded, &existed);
		if (!e)
		{
			rtmc_unlock(cache);
			return RT_MESH_CACHE_MISS;
		}
		if (existed)
			cache->stats.mem_hits++;
		else
			cache->stats.disk_hits++;
		if (out_payload)
			*out_payload = &e->payload;
		rtmc_unlock(cache);
		return existed ? RT_MESH_CACHE_MEM_HIT : RT_MESH_CACHE_DISK_HIT;
	}

	rtmc_lock(cache);
	if (disk_st == RT_MESH_CACHE_CORRUPT_FALLBACK)
		cache->stats.corrupt_fallbacks++;
	else
		cache->stats.misses++;
	rtmc_unlock(cache);
	return disk_st;
}

enum rt_mesh_cache_status rt_mesh_cache_store(
	struct rt_mesh_cache *cache,
	const struct rt_mesh_cache_key *key,
	const struct rt_mesh_cache_payload *payload,
	const struct rt_mesh_cache_payload **out_resident)
{
	struct rt_mesh_cache_payload copy;
	struct rtmc_entry *e;
	char root_copy[1024];
	char err_buf[128];
	uint64_t seq;
	int existed = 0;
	int wrote_disk = 0;

	if (out_resident)
		*out_resident = NULL;
	if (!cache || !key || !payload)
		return RT_MESH_CACHE_INVALID;

	if (!rt_mesh_cache_validate_payload(payload, err_buf, sizeof(err_buf)))
		return RT_MESH_CACHE_INVALID;

	rt_mesh_cache_payload_init(&copy);
	if (!rt_mesh_cache_payload_copy(&copy, payload))
		return RT_MESH_CACHE_INVALID;

	rtmc_lock(cache);
	e = rtmc_insert_owned_locked(cache, key, &copy, &existed);
	if (!e)
	{
		rtmc_unlock(cache);
		return RT_MESH_CACHE_INVALID;
	}
	if (out_resident)
		*out_resident = &e->payload;
	if (existed)
	{
		cache->stats.mem_hits++;
		rtmc_unlock(cache);
		return RT_MESH_CACHE_MEM_HIT;
	}
	seq = ++cache->tmp_seq;
	snprintf(root_copy, sizeof(root_copy), "%s", cache->root);
	rtmc_unlock(cache);

	wrote_disk = rtmc_disk_write_atomic(root_copy, key, &e->payload, seq);

	rtmc_lock(cache);
	if (wrote_disk)
		cache->stats.stores++;
	else
		cache->stats.unwritable_fallbacks++;
	rtmc_unlock(cache);

	return wrote_disk ? RT_MESH_CACHE_STORED : RT_MESH_CACHE_UNWRITABLE;
}

enum rt_mesh_cache_status rt_mesh_cache_get_or_build(
	struct rt_mesh_cache *cache,
	const struct rt_mesh_cache_key *key,
	rt_mesh_cache_build_fn build_fn,
	void *user,
	const struct rt_mesh_cache_payload **out_payload)
{
	struct rtmc_inflight inflight_node;
	struct rtmc_entry *e;
	struct rt_mesh_cache_payload built;
	enum rt_mesh_cache_status disk_st;
	char root_copy[1024];
	char err_buf[128];
	uint64_t seq;
	int built_ok = 0;
	int wrote_disk = 0;

	if (out_payload)
		*out_payload = NULL;
	if (!cache || !key || !build_fn)
		return RT_MESH_CACHE_INVALID;

	rtmc_lock(cache);
	for (;;)
	{
		e = rtmc_find_locked(cache, key);
		if (e)
		{
			e->hits++;
			cache->stats.mem_hits++;
			if (out_payload)
				*out_payload = &e->payload;
			rtmc_unlock(cache);
			return RT_MESH_CACHE_MEM_HIT;
		}
		if (!rtmc_find_inflight_locked(cache, key))
			break;
		cache->stats.dedup_waits++;
		rtmc_wait(cache);
	}

	/* Claim single-flight ownership for this key. */
	inflight_node.key = *key;
	inflight_node.next = cache->inflight;
	cache->inflight = &inflight_node;
	snprintf(root_copy, sizeof(root_copy), "%s", cache->root);
	rtmc_unlock(cache);

	/* Check disk first under single-flight protection so concurrent threads
	 * do not duplicate disk reads or builds. */
	rt_mesh_cache_payload_init(&built);
	disk_st = rtmc_disk_load(root_copy, key, &built);
	if (disk_st == RT_MESH_CACHE_DISK_HIT)
	{
		int existed = 0;
		rtmc_lock(cache);
		e = rtmc_insert_owned_locked(cache, key, &built, &existed);
		cache->stats.disk_hits++;
		if (e && out_payload)
			*out_payload = &e->payload;
		rtmc_remove_inflight_locked(cache, &inflight_node);
		rtmc_broadcast(cache);
		rtmc_unlock(cache);
		return e ? RT_MESH_CACHE_DISK_HIT : RT_MESH_CACHE_MISS;
	}

	if (disk_st == RT_MESH_CACHE_CORRUPT_FALLBACK)
	{
		rtmc_lock(cache);
		cache->stats.corrupt_fallbacks++;
		rtmc_unlock(cache);
	}
	else
	{
		rtmc_lock(cache);
		cache->stats.misses++;
		rtmc_unlock(cache);
	}

	/* Build once outside the lock. */
	rt_mesh_cache_payload_init(&built);
	built_ok = build_fn(key, &built, user)
		&& rt_mesh_cache_validate_payload(&built, err_buf, sizeof(err_buf));

	if (!built_ok)
	{
		rt_mesh_cache_payload_free(&built);
		rtmc_lock(cache);
		rtmc_remove_inflight_locked(cache, &inflight_node);
		rtmc_broadcast(cache);
		rtmc_unlock(cache);
		return RT_MESH_CACHE_INVALID;
	}

	rtmc_lock(cache);
	{
		int existed = 0;
		e = rtmc_insert_owned_locked(cache, key, &built, &existed);
		seq = ++cache->tmp_seq;
	}
	rtmc_unlock(cache);

	if (!e)
	{
		rtmc_lock(cache);
		rtmc_remove_inflight_locked(cache, &inflight_node);
		rtmc_broadcast(cache);
		rtmc_unlock(cache);
		return RT_MESH_CACHE_INVALID;
	}

	wrote_disk = rtmc_disk_write_atomic(root_copy, key, &e->payload, seq);

	rtmc_lock(cache);
	if (wrote_disk)
		cache->stats.stores++;
	else
		cache->stats.unwritable_fallbacks++;
	if (out_payload)
		*out_payload = &e->payload;
	rtmc_remove_inflight_locked(cache, &inflight_node);
	rtmc_broadcast(cache);
	rtmc_unlock(cache);

	return wrote_disk ? RT_MESH_CACHE_STORED : RT_MESH_CACHE_UNWRITABLE;
}

void rt_mesh_cache_get_stats(
	const struct rt_mesh_cache *cache,
	struct rt_mesh_cache_stats *out)
{
	struct rt_mesh_cache *mutable_cache = (struct rt_mesh_cache *)cache;
	if (!out)
		return;
	memset(out, 0, sizeof(*out));
	if (!mutable_cache)
		return;
	rtmc_lock(mutable_cache);
	*out = mutable_cache->stats;
	rtmc_unlock(mutable_cache);
}
