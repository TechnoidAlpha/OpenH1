/*
XGPU_VULKAN_TERRAIN.C

Host-side crack-free red-green BSP terrain subdivision & world-space biome
displacement (Layer 1) plus deterministic chunked 3D opaque micro-clutter:
pebbles, shells, scree, and tapered grass tufts (Layer 3).
*/

#include "xgpu_vulkan_terrain.h"

#include <ctype.h>
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef XGPU_TERRAIN_STANDALONE
#include "xgpu_stream.h"
#include "xgpu_vulkan_lt2.h"
#include "xgpu_vulkan_lt2_materials.h"
#include "host.h"
#endif

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define TERRAIN_DEFAULT_EDGE      0.75f
#define TERRAIN_DEFAULT_MAX_TRIS  140000u
#define TERRAIN_CLUTTER_MAX_TRIS  64000u
#define TERRAIN_PIN_FADE_DIST     1.25f

/* ---------- Math & packing helpers */

static float terrain_clampf(float x, float lo, float hi)
{
	return x < lo ? lo : (x > hi ? hi : x);
}

static float terrain_smoothstep(float e0, float e1, float x)
{
	float t;

	if (e1 <= e0)
		return x >= e1 ? 1.0f : 0.0f;
	t = terrain_clampf((x - e0) / (e1 - e0), 0.0f, 1.0f);
	return t * t * (3.0f - 2.0f * t);
}

static uint32_t terrain_hash_u32(uint32_t x)
{
	x ^= x >> 16;
	x *= 0x7feb352du;
	x ^= x >> 15;
	x *= 0x846ca68bu;
	x ^= x >> 16;
	return x;
}

static uint32_t terrain_hash_2i(int32_t ix, int32_t iy, uint32_t seed)
{
	uint32_t h = (uint32_t)ix * 0x9e3779b1u ^ (uint32_t)iy * 0x85ebca77u ^ seed * 0xc2b2ae3du;
	return terrain_hash_u32(h);
}

static float terrain_hash01(int32_t ix, int32_t iy, uint32_t seed)
{
	return (float)(terrain_hash_2i(ix, iy, seed) & 0x00FFFFFFu) * (1.0f / 16777216.0f);
}

/* Precision-safe C2 quintic 2D value noise in [-1, 1] */
static float terrain_noise2(float x, float y, uint32_t seed)
{
	float fx = floorf(x), fy = floorf(y);
	int32_t ix = (int32_t)fx, iy = (int32_t)fy;
	float tx = x - fx, ty = y - fy;
	float ux = tx * tx * tx * (tx * (tx * 6.0f - 15.0f) + 10.0f);
	float uy = ty * ty * ty * (ty * (ty * 6.0f - 15.0f) + 10.0f);
	float n00 = terrain_hash01(ix,     iy,     seed);
	float n10 = terrain_hash01(ix + 1, iy,     seed);
	float n01 = terrain_hash01(ix,     iy + 1, seed);
	float n11 = terrain_hash01(ix + 1, iy + 1, seed);
	float nx0 = n00 + (n10 - n00) * ux;
	float nx1 = n01 + (n11 - n01) * ux;
	return (nx0 + (nx1 - nx0) * uy) * 2.0f - 1.0f;
}

static void terrain_decode_oct16(uint32_t pk, float out[3])
{
	int16_t ex = (int16_t)(pk & 0xFFFFu);
	int16_t ey = (int16_t)(pk >> 16);
	float ux = ex == -32768 ? -1.0f : (float)ex / 32767.0f;
	float uy = ey == -32768 ? -1.0f : (float)ey / 32767.0f;
	float uz = 1.0f - fabsf(ux) - fabsf(uy);
	float t = uz < 0.0f ? -uz : 0.0f;
	float len;

	ux += ux >= 0.0f ? -t : t;
	uy += uy >= 0.0f ? -t : t;
	len = sqrtf(ux * ux + uy * uy + uz * uz);
	if (len > 1.0e-12f)
	{
		float inv = 1.0f / len;
		out[0] = ux * inv;
		out[1] = uy * inv;
		out[2] = uz * inv;
	}
	else
	{
		out[0] = 0.0f;
		out[1] = 0.0f;
		out[2] = 1.0f;
	}
}

static uint32_t terrain_encode_oct16(float nx, float ny, float nz)
{
	float s = fabsf(nx) + fabsf(ny) + fabsf(nz);
	float ox, oy;

	if (!(s > 1.0e-12f))
		return 0u;
	ox = nx / s;
	oy = ny / s;
	if (nz < 0.0f)
	{
		float tx = (1.0f - fabsf(oy)) * (ox >= 0.0f ? 1.0f : -1.0f);
		float ty = (1.0f - fabsf(ox)) * (oy >= 0.0f ? 1.0f : -1.0f);
		ox = tx;
		oy = ty;
	}
	ox = terrain_clampf(ox, -1.0f, 1.0f);
	oy = terrain_clampf(oy, -1.0f, 1.0f);
	return ((uint32_t)(uint16_t)(int16_t)lrintf(ox * 32767.0f)) |
		(((uint32_t)(uint16_t)(int16_t)lrintf(oy * 32767.0f)) << 16);
}

static uint32_t terrain_pack_unorm2x16(float a, float b)
{
	uint32_t qa = (uint32_t)lrintf(terrain_clampf(a, 0.0f, 1.0f) * 65535.0f);
	uint32_t qb = (uint32_t)lrintf(terrain_clampf(b, 0.0f, 1.0f) * 65535.0f);
	return (qa & 0xFFFFu) | ((qb & 0xFFFFu) << 16);
}

static uint32_t terrain_lerp_snorm2x16(uint32_t a, uint32_t b)
{
	int32_t ax = (int16_t)(a & 0xFFFFu), ay = (int16_t)(a >> 16);
	int32_t bx = (int16_t)(b & 0xFFFFu), by = (int16_t)(b >> 16);
	int16_t mx = (int16_t)((ax + bx) / 2);
	int16_t my = (int16_t)((ay + by) / 2);
	return ((uint32_t)(uint16_t)mx) | (((uint32_t)(uint16_t)my) << 16);
}

static void terrain_ortho_tangent(const float n[3], const float t_in[3], float t_out[3])
{
	float d = n[0] * t_in[0] + n[1] * t_in[1] + n[2] * t_in[2];
	float tx = t_in[0] - n[0] * d;
	float ty = t_in[1] - n[1] * d;
	float tz = t_in[2] - n[2] * d;
	float len2 = tx * tx + ty * ty + tz * tz;

	if (len2 < 1.0e-10f)
	{
		/* Fallback axis orthogonal to n */
		float ax = fabsf(n[0]) < 0.9f ? 1.0f : 0.0f;
		float ay = fabsf(n[0]) < 0.9f ? 0.0f : 1.0f;
		float az = 0.0f;
		d = n[0] * ax + n[1] * ay + n[2] * az;
		tx = ax - n[0] * d;
		ty = ay - n[1] * d;
		tz = az - n[2] * d;
		len2 = tx * tx + ty * ty + tz * tz;
	}
	if (len2 > 1.0e-12f)
	{
		float inv = 1.0f / sqrtf(len2);
		t_out[0] = tx * inv;
		t_out[1] = ty * inv;
		t_out[2] = tz * inv;
	}
	else
	{
		t_out[0] = 1.0f;
		t_out[1] = 0.0f;
		t_out[2] = 0.0f;
	}
}

static uint32_t terrain_face_normal_oct16(const float *p0, const float *p1, const float *p2, uint32_t fallback_oct)
{
	float e1x = p1[0] - p0[0], e1y = p1[1] - p0[1], e1z = p1[2] - p0[2];
	float e2x = p2[0] - p0[0], e2y = p2[1] - p0[1], e2z = p2[2] - p0[2];
	float fx = e1y * e2z - e1z * e2y;
	float fy = e1z * e2x - e1x * e2z;
	float fz = e1x * e2y - e1y * e2x;
	float f2 = fx * fx + fy * fy + fz * fz;

	if (f2 > 1.0e-20f)
	{
		float inv = 1.0f / sqrtf(f2);
		float n0[3];

		terrain_decode_oct16(fallback_oct, n0);
		fx *= inv;
		fy *= inv;
		fz *= inv;
		if (fx * n0[0] + fy * n0[1] + fz * n0[2] < 0.0f)
		{
			fx = -fx;
			fy = -fy;
			fz = -fz;
		}
		return terrain_encode_oct16(fx, fy, fz);
	}
	return fallback_oct;
}

static uint32_t terrain_next_pow2(uint32_t v)
{
	uint32_t p = 64u;
	while (p < v && p < (1u << 26))
		p <<= 1;
	return p;
}

/* ---------- World-space biome displacement + live boulder sandCollar drifts */

float xgpu_terrain_eval_displacement(float x, float y, float z, uint32_t biome,
	const struct xgpu_scenery_rock_footprint *rocks, uint32_t rock_count)
{
	float h = 0.0f;
	uint32_t r;

	switch (biome)
	{
	case XGPU_SCENERY_ROCK_BEACH:
	{
		/* Astra's wind-ripple dunes aligned with (0.82, -0.572) / (0.572, 0.82) */
		float u = x * 0.82f - y * 0.572f;
		float v = x * 0.572f + y * 0.82f;
		float swells = 0.022f * terrain_noise2(u * 0.18f, v * 0.11f, 101u);
		float warp = terrain_noise2(u * 0.35f, v * 0.35f, 103u) * 1.4f;
		float amp = 0.65f + 0.35f * terrain_noise2(u * 0.25f + 13.7f, v * 0.25f, 107u);
		float rip = sinf(u * 2.8f + warp) * 0.011f * amp;
		h = swells + rip;
		break;
	}
	case XGPU_SCENERY_ROCK_DESERT:
	{
		float swells = 0.015f * terrain_noise2(x * 0.22f, y * 0.22f, 201u);
		float ridge = 1.0f - fabsf(terrain_noise2(x * 0.55f + 5.1f, y * 0.40f - 3.2f, 207u));
		h = swells + (ridge * ridge - 0.35f) * 0.010f;
		break;
	}
	case XGPU_SCENERY_ROCK_FOREST:
	{
		h = 0.018f * terrain_noise2(x * 0.28f, y * 0.28f, 301u) +
			0.008f * terrain_noise2(x * 0.72f + 11.3f, y * 0.72f - 7.9f, 309u);
		break;
	}
	case XGPU_SCENERY_ROCK_SNOW:
	{
		float su = x * 0.78f + y * 0.625f;
		float sv = -x * 0.625f + y * 0.78f;
		float drift = 0.028f * terrain_noise2(su * 0.20f, sv * 0.45f, 401u);
		float ridge = (1.0f - fabsf(terrain_noise2(su * 0.38f + 3.1f, sv * 0.95f, 409u))) * 0.018f - 0.009f;
		h = drift + ridge;
		break;
	}
	case XGPU_SCENERY_ROCK_VOLCANIC:
	{
		h = 0.012f * terrain_noise2(x * 0.45f, y * 0.45f, 501u) +
			0.006f * terrain_noise2(x * 1.15f - 4.2f, y * 1.15f + 8.6f, 509u);
		break;
	}
	default:
	{
		h = 0.016f * terrain_noise2(x * 0.25f, y * 0.25f, 601u);
		break;
	}
	}

	if (rocks && rock_count > 0u)
	{
		float best_bank = 0.0f;
		float scour_sum = 0.0f;
		float bank_amp, scour_amp;

		switch (biome)
		{
		case XGPU_SCENERY_ROCK_BEACH:    bank_amp = 0.045f; scour_amp = 0.008f; break;
		case XGPU_SCENERY_ROCK_DESERT:   bank_amp = 0.032f; scour_amp = 0.004f; break;
		case XGPU_SCENERY_ROCK_FOREST:   bank_amp = 0.035f; scour_amp = 0.000f; break;
		case XGPU_SCENERY_ROCK_SNOW:     bank_amp = 0.065f; scour_amp = 0.010f; break;
		case XGPU_SCENERY_ROCK_VOLCANIC: bank_amp = 0.018f; scour_amp = 0.000f; break;
		default:                         bank_amp = 0.030f; scour_amp = 0.000f; break;
		}

		for (r = 0u; r < rock_count; r++)
		{
			const struct xgpu_scenery_rock_footprint *rk = &rocks[r];
			float rad = rk->radius;
			float reach = rad + 0.80f;
			float dx, dy, dz_r, dist_xy, d;

			if (!(rad > 0.01f))
				continue;
			dx = x - rk->cx;
			if (fabsf(dx) > reach)
				continue;
			dy = y - rk->cy;
			if (fabsf(dy) > reach)
				continue;
			dz_r = z - rk->cz;
			if (fabsf(dz_r) > rad + 2.5f)
				continue;
			dist_xy = sqrtf(dx * dx + dy * dy);
			d = dist_xy - rad;
			if (d > -0.20f && d < 0.75f)
			{
				float dc = d < 0.0f ? 0.0f : d;
				float t_bank = 1.0f - terrain_smoothstep(0.0f, 0.45f, dc);
				float wmod = 1.0f;

				if (dist_xy > 1.0e-4f && (biome == XGPU_SCENERY_ROCK_BEACH ||
					biome == XGPU_SCENERY_ROCK_DESERT || biome == XGPU_SCENERY_ROCK_SNOW))
				{
					float wdir = (dx * 0.82f - dy * 0.572f) / dist_xy;
					wmod = 1.0f + 0.22f * wdir;
				}
				{
					float b = bank_amp * t_bank * wmod;
					if (b > best_bank)
						best_bank = b;
				}
				if (scour_amp > 0.0f && dc > 0.25f)
				{
					float s = terrain_smoothstep(0.30f, 0.50f, dc) *
						(1.0f - terrain_smoothstep(0.50f, 0.75f, dc));
					scour_sum += scour_amp * s;
				}
			}
		}
		if (scour_sum > scour_amp * 1.5f)
			scour_sum = scour_amp * 1.5f;
		h += best_bank - scour_sum;
	}
	return h;
}

/* ---------- Welded position hash table (1e-4 wu quantization) */

struct weld_slot
{
	int32_t qx, qy, qz;
	uint32_t wid; /* 1-based (0 = empty) */
};

struct weld_table
{
	struct weld_slot *slots;
	uint32_t mask;
	float *w_pos;      /* w_count * 3 */
	uint8_t *w_pinned; /* w_count */
	uint32_t w_count;
	uint32_t w_cap;
};

static int weld_table_init(struct weld_table *wt, uint32_t expected_verts)
{
	uint32_t table_sz = terrain_next_pow2(expected_verts * 2u + 64u);

	memset(wt, 0, sizeof(*wt));
	wt->slots = (struct weld_slot *)calloc(table_sz, sizeof(*wt->slots));
	wt->w_cap = expected_verts ? expected_verts : 64u;
	wt->w_pos = (float *)malloc((size_t)wt->w_cap * 3u * sizeof(float));
	wt->w_pinned = (uint8_t *)calloc(wt->w_cap, 1u);
	if (!wt->slots || !wt->w_pos || !wt->w_pinned)
	{
		free(wt->slots);
		free(wt->w_pos);
		free(wt->w_pinned);
		memset(wt, 0, sizeof(*wt));
		return 0;
	}
	wt->mask = table_sz - 1u;
	return 1;
}

static void weld_table_free(struct weld_table *wt)
{
	free(wt->slots);
	free(wt->w_pos);
	free(wt->w_pinned);
	memset(wt, 0, sizeof(*wt));
}

static int weld_table_grow_slots(struct weld_table *wt)
{
	uint32_t old_sz = wt->mask + 1u;
	uint32_t new_sz = old_sz * 2u;
	uint32_t new_mask = new_sz - 1u;
	struct weld_slot *ns = (struct weld_slot *)calloc(new_sz, sizeof(*ns));
	uint32_t i;

	if (!ns)
		return 0;
	for (i = 0u; i < old_sz; i++)
	{
		if (wt->slots[i].wid == 0u)
			continue;
		uint32_t h = terrain_hash_u32((uint32_t)wt->slots[i].qx * 73856093u ^
			(uint32_t)wt->slots[i].qy * 19349663u ^ (uint32_t)wt->slots[i].qz * 83492791u) & new_mask;
		while (ns[h].wid != 0u)
			h = (h + 1u) & new_mask;
		ns[h] = wt->slots[i];
	}
	free(wt->slots);
	wt->slots = ns;
	wt->mask = new_mask;
	return 1;
}

static uint32_t weld_table_get_or_add(struct weld_table *wt, const float pos[3], int *ok)
{
	int32_t qx = (int32_t)llround((double)pos[0] * 10000.0);
	int32_t qy = (int32_t)llround((double)pos[1] * 10000.0);
	int32_t qz = (int32_t)llround((double)pos[2] * 10000.0);
	uint32_t h;

	if (wt->w_count * 4u >= (wt->mask + 1u) * 3u)
	{
		if (!weld_table_grow_slots(wt))
		{
			*ok = 0;
			return 0u;
		}
	}
	h = terrain_hash_u32((uint32_t)qx * 73856093u ^ (uint32_t)qy * 19349663u ^
		(uint32_t)qz * 83492791u) & wt->mask;
	for (;;)
	{
		struct weld_slot *s = &wt->slots[h];

		if (s->wid == 0u)
		{
			uint32_t id = wt->w_count;

			if (wt->w_count == wt->w_cap)
			{
				uint32_t ncap = wt->w_cap * 2u;
				float *np = (float *)realloc(wt->w_pos, (size_t)ncap * 3u * sizeof(float));
				uint8_t *npin = (uint8_t *)realloc(wt->w_pinned, ncap);

				if (!np || !npin)
				{
					if (np) wt->w_pos = np;
					if (npin) wt->w_pinned = npin;
					*ok = 0;
					return 0u;
				}
				memset(npin + wt->w_cap, 0, ncap - wt->w_cap);
				wt->w_pos = np;
				wt->w_pinned = npin;
				wt->w_cap = ncap;
			}
			wt->w_pos[id * 3u + 0u] = pos[0];
			wt->w_pos[id * 3u + 1u] = pos[1];
			wt->w_pos[id * 3u + 2u] = pos[2];
			wt->w_pinned[id] = 0u;
			wt->w_count++;
			s->qx = qx;
			s->qy = qy;
			s->qz = qz;
			s->wid = id + 1u;
			return id;
		}
		if (s->qx == qx && s->qy == qy && s->qz == qz)
			return s->wid - 1u;
		h = (h + 1u) & wt->mask;
	}
}

/* ---------- Welded undirected edge table */

struct edge_slot
{
	uint32_t a, b; /* a < b, 1-based (0 = empty) */
	uint16_t adj_count;
	uint8_t flags; /* bit 0: has_ground, bit 1: has_nonground, bit 2: pinned, bit 3: split */
};

#define EDGE_HAS_GROUND    1u
#define EDGE_HAS_NONGROUND 2u
#define EDGE_PINNED        4u
#define EDGE_SPLIT         8u

struct edge_table
{
	struct edge_slot *slots;
	uint32_t mask;
	uint32_t used;
};

static int edge_table_init(struct edge_table *et, uint32_t expected_edges)
{
	uint32_t sz = terrain_next_pow2(expected_edges * 2u + 64u);

	memset(et, 0, sizeof(*et));
	et->slots = (struct edge_slot *)calloc(sz, sizeof(*et->slots));
	if (!et->slots)
		return 0;
	et->mask = sz - 1u;
	return 1;
}

static void edge_table_free(struct edge_table *et)
{
	free(et->slots);
	memset(et, 0, sizeof(*et));
}

static uint32_t edge_hash(uint32_t a, uint32_t b, uint32_t mask)
{
	return terrain_hash_u32(a * 0x9e3779b1u ^ (b * 0x85ebca77u)) & mask;
}

static int edge_table_grow(struct edge_table *et)
{
	uint32_t old_sz = et->mask + 1u;
	uint32_t new_sz = old_sz * 2u;
	uint32_t new_mask = new_sz - 1u;
	struct edge_slot *ns = (struct edge_slot *)calloc(new_sz, sizeof(*ns));
	uint32_t i;

	if (!ns)
		return 0;
	for (i = 0u; i < old_sz; i++)
	{
		if (et->slots[i].a == 0u)
			continue;
		uint32_t h = edge_hash(et->slots[i].a, et->slots[i].b, new_mask);
		while (ns[h].a != 0u)
			h = (h + 1u) & new_mask;
		ns[h] = et->slots[i];
	}
	free(et->slots);
	et->slots = ns;
	et->mask = new_mask;
	return 1;
}

static int edge_table_add(struct edge_table *et, uint32_t wa, uint32_t wb, int is_ground)
{
	uint32_t a, b, h;

	if (wa == wb)
		return 1;
	if (et->used * 4u >= (et->mask + 1u) * 3u)
	{
		if (!edge_table_grow(et))
			return 0;
	}
	a = (wa < wb ? wa : wb) + 1u;
	b = (wa < wb ? wb : wa) + 1u;
	h = edge_hash(a, b, et->mask);
	for (;;)
	{
		struct edge_slot *s = &et->slots[h];

		if (s->a == 0u)
		{
			s->a = a;
			s->b = b;
			s->adj_count = 1u;
			s->flags = is_ground ? EDGE_HAS_GROUND : EDGE_HAS_NONGROUND;
			et->used++;
			return 1;
		}
		if (s->a == a && s->b == b)
		{
			if (s->adj_count < 65535u)
				s->adj_count++;
			s->flags |= is_ground ? EDGE_HAS_GROUND : EDGE_HAS_NONGROUND;
			return 1;
		}
		h = (h + 1u) & et->mask;
	}
}

static const struct edge_slot *edge_table_find(const struct edge_table *et, uint32_t wa, uint32_t wb)
{
	uint32_t a, b, h;

	if (wa == wb || !et->slots)
		return NULL;
	a = (wa < wb ? wa : wb) + 1u;
	b = (wa < wb ? wb : wa) + 1u;
	h = edge_hash(a, b, et->mask);
	for (;;)
	{
		const struct edge_slot *s = &et->slots[h];

		if (s->a == 0u)
			return NULL;
		if (s->a == a && s->b == b)
			return s;
		h = (h + 1u) & et->mask;
	}
}

/* ---------- Raw-edge midpoint vertex map (preserves UV/lightmap islands cleanly) */

struct mid_slot
{
	uint32_t v0, v1; /* v0 < v1, 1-based (0 = empty) */
	uint32_t mid_v;
};

struct mid_table
{
	struct mid_slot *slots;
	uint32_t mask;
	uint32_t used;
};

static int mid_table_init(struct mid_table *mt, uint32_t expected)
{
	uint32_t sz = terrain_next_pow2(expected * 2u + 64u);

	memset(mt, 0, sizeof(*mt));
	mt->slots = (struct mid_slot *)calloc(sz, sizeof(*mt->slots));
	if (!mt->slots)
		return 0;
	mt->mask = sz - 1u;
	return 1;
}

static void mid_table_free(struct mid_table *mt)
{
	free(mt->slots);
	memset(mt, 0, sizeof(*mt));
}

static int mid_table_grow(struct mid_table *mt)
{
	uint32_t old_sz = mt->mask + 1u;
	uint32_t new_sz = old_sz * 2u;
	uint32_t new_mask = new_sz - 1u;
	struct mid_slot *ns = (struct mid_slot *)calloc(new_sz, sizeof(*ns));
	uint32_t i;

	if (!ns)
		return 0;
	for (i = 0u; i < old_sz; i++)
	{
		if (mt->slots[i].v0 == 0u)
			continue;
		uint32_t h = edge_hash(mt->slots[i].v0, mt->slots[i].v1, new_mask);
		while (ns[h].v0 != 0u)
			h = (h + 1u) & new_mask;
		ns[h] = mt->slots[i];
	}
	free(mt->slots);
	mt->slots = ns;
	mt->mask = new_mask;
	return 1;
}

static int mid_table_find_or_insert(struct mid_table *mt, uint32_t va, uint32_t vb,
	uint32_t *out_mid, int *was_inserted)
{
	uint32_t v0 = (va < vb ? va : vb) + 1u;
	uint32_t v1 = (va < vb ? vb : va) + 1u;
	uint32_t h;

	if (mt->used * 4u >= (mt->mask + 1u) * 3u)
	{
		if (!mid_table_grow(mt))
			return 0;
	}
	h = edge_hash(v0, v1, mt->mask);
	for (;;)
	{
		struct mid_slot *s = &mt->slots[h];

		if (s->v0 == 0u)
		{
			s->v0 = v0;
			s->v1 = v1;
			s->mid_v = *out_mid;
			mt->used++;
			*was_inserted = 1;
			return 1;
		}
		if (s->v0 == v0 && s->v1 == v1)
		{
			*out_mid = s->mid_v;
			*was_inserted = 0;
			return 1;
		}
		h = (h + 1u) & mt->mask;
	}
}

/* ---------- Dynamic mesh arrays used during subdivision passes */

struct subdiv_mesh
{
	float *pos;
	struct xgpu_terrain_rt_vertex *attr;
	uint32_t *v_wid;
	uint32_t v_count, v_cap;

	uint32_t *idx;
	uint16_t *mat;
	uint16_t *cluster;
	uint8_t *is_ground;
	uint32_t t_count, t_cap;
	int has_clusters;
};

static void subdiv_mesh_free(struct subdiv_mesh *m)
{
	free(m->pos);
	free(m->attr);
	free(m->v_wid);
	free(m->idx);
	free(m->mat);
	free(m->cluster);
	free(m->is_ground);
	memset(m, 0, sizeof(*m));
}

static int subdiv_reserve_verts(struct subdiv_mesh *m, uint32_t need)
{
	uint32_t ncap;
	float *np;
	struct xgpu_terrain_rt_vertex *na;
	uint32_t *nw;

	if (need <= m->v_cap)
		return 1;
	ncap = m->v_cap ? m->v_cap : 1024u;
	while (ncap < need)
		ncap *= 2u;
	np = (float *)realloc(m->pos, (size_t)ncap * 3u * sizeof(float));
	na = (struct xgpu_terrain_rt_vertex *)realloc(m->attr, (size_t)ncap * sizeof(*na));
	nw = (uint32_t *)realloc(m->v_wid, (size_t)ncap * sizeof(uint32_t));
	if (!np || !na || !nw)
	{
		if (np) m->pos = np;
		if (na) m->attr = na;
		if (nw) m->v_wid = nw;
		return 0;
	}
	m->pos = np;
	m->attr = na;
	m->v_wid = nw;
	m->v_cap = ncap;
	return 1;
}

static int subdiv_reserve_tris(struct subdiv_mesh *m, uint32_t need)
{
	uint32_t ncap;
	uint32_t *ni;
	uint16_t *nm, *nc = NULL;
	uint8_t *ng;

	if (need <= m->t_cap)
		return 1;
	ncap = m->t_cap ? m->t_cap : 1024u;
	while (ncap < need)
		ncap *= 2u;
	ni = (uint32_t *)realloc(m->idx, (size_t)ncap * 3u * sizeof(uint32_t));
	nm = (uint16_t *)realloc(m->mat, (size_t)ncap * sizeof(uint16_t));
	ng = (uint8_t *)realloc(m->is_ground, (size_t)ncap);
	if (m->has_clusters)
		nc = (uint16_t *)realloc(m->cluster, (size_t)ncap * sizeof(uint16_t));
	if (!ni || !nm || !ng || (m->has_clusters && !nc))
	{
		if (ni) m->idx = ni;
		if (nm) m->mat = nm;
		if (ng) m->is_ground = ng;
		if (nc) m->cluster = nc;
		return 0;
	}
	m->idx = ni;
	m->mat = nm;
	m->is_ground = ng;
	if (m->has_clusters)
		m->cluster = nc;
	m->t_cap = ncap;
	return 1;
}

static int subdiv_emit_tri(struct subdiv_mesh *dst, uint32_t i0, uint32_t i1, uint32_t i2,
	uint16_t mat, uint16_t cluster, uint8_t is_ground)
{
	uint32_t t;

	if (!subdiv_reserve_tris(dst, dst->t_count + 1u))
		return 0;
	t = dst->t_count++;
	dst->idx[t * 3u + 0u] = i0;
	dst->idx[t * 3u + 1u] = i1;
	dst->idx[t * 3u + 2u] = i2;
	dst->mat[t] = mat;
	dst->is_ground[t] = is_ground;
	if (dst->has_clusters)
		dst->cluster[t] = cluster;
	return 1;
}

static uint32_t subdiv_get_midpoint(struct subdiv_mesh *m, struct weld_table *wt,
	struct mid_table *mt, uint32_t va, uint32_t vb, int *ok)
{
	uint32_t mid = m->v_count;
	int inserted = 0;

	if (!mid_table_find_or_insert(mt, va, vb, &mid, &inserted))
	{
		*ok = 0;
		return 0u;
	}
	if (!inserted)
		return mid;
	if (!subdiv_reserve_verts(m, m->v_count + 1u))
	{
		*ok = 0;
		return 0u;
	}
	{
		uint32_t wa = m->v_wid[va], wb = m->v_wid[vb];
		const float *pa = &wt->w_pos[wa * 3u];
		const float *pb = &wt->w_pos[wb * 3u];
		const struct xgpu_terrain_rt_vertex *aa = &m->attr[va];
		const struct xgpu_terrain_rt_vertex *ab = &m->attr[vb];
		struct xgpu_terrain_rt_vertex out_a;
		float mp[3], na[3], nb[3], nm[3], ta[3], tb[3], tm[3], len;

		mp[0] = 0.5f * (pa[0] + pb[0]);
		mp[1] = 0.5f * (pa[1] + pb[1]);
		mp[2] = 0.5f * (pa[2] + pb[2]);

		terrain_decode_oct16(aa->normal, na);
		terrain_decode_oct16(ab->normal, nb);
		nm[0] = na[0] + nb[0];
		nm[1] = na[1] + nb[1];
		nm[2] = na[2] + nb[2];
		len = sqrtf(nm[0] * nm[0] + nm[1] * nm[1] + nm[2] * nm[2]);
		if (len > 1.0e-8f)
		{
			nm[0] /= len;
			nm[1] /= len;
			nm[2] /= len;
		}
		else
		{
			nm[0] = na[0];
			nm[1] = na[1];
			nm[2] = na[2];
		}

		terrain_decode_oct16(aa->tangent, ta);
		terrain_decode_oct16(ab->tangent, tb);
		tm[0] = ta[0] + tb[0];
		tm[1] = ta[1] + tb[1];
		tm[2] = ta[2] + tb[2];
		terrain_ortho_tangent(nm, tm, tm);

		out_a.uv[0] = 0.5f * (aa->uv[0] + ab->uv[0]);
		out_a.uv[1] = 0.5f * (aa->uv[1] + ab->uv[1]);
		out_a.normal = terrain_encode_oct16(nm[0], nm[1], nm[2]);
		out_a.tangent = terrain_encode_oct16(tm[0], tm[1], tm[2]);
		out_a.lightmap_uv = terrain_lerp_snorm2x16(aa->lightmap_uv, ab->lightmap_uv);
		out_a.flags = aa->flags;

		m->pos[mid * 3u + 0u] = mp[0];
		m->pos[mid * 3u + 1u] = mp[1];
		m->pos[mid * 3u + 2u] = mp[2];
		m->attr[mid] = out_a;
		m->v_wid[mid] = weld_table_get_or_add(wt, mp, ok);
		m->v_count++;
	}
	return mid;
}

static float subdiv_dist2(const float *pos, uint32_t a, uint32_t b)
{
	float dx = pos[a * 3u + 0u] - pos[b * 3u + 0u];
	float dy = pos[a * 3u + 1u] - pos[b * 3u + 1u];
	float dz = pos[a * 3u + 2u] - pos[b * 3u + 2u];
	return dx * dx + dy * dy + dz * dz;
}

/* Estimate ground tri count after 2 subdivision passes for candidate target_edge */
static uint64_t terrain_estimate_ground_tris(const struct subdiv_mesh *m, float target_edge)
{
	uint64_t est = 0u;
	uint32_t t;
	float e1 = target_edge * target_edge;
	float e2 = (target_edge * 2.0f) * (target_edge * 2.0f);

	for (t = 0u; t < m->t_count; t++)
	{
		uint32_t i0, i1, i2;
		float d0, d1, d2, dmax;

		if (!m->is_ground[t])
			continue;
		i0 = m->idx[t * 3u + 0u];
		i1 = m->idx[t * 3u + 1u];
		i2 = m->idx[t * 3u + 2u];
		d0 = subdiv_dist2(m->pos, i0, i1);
		d1 = subdiv_dist2(m->pos, i1, i2);
		d2 = subdiv_dist2(m->pos, i2, i0);
		dmax = fmaxf(d0, fmaxf(d1, d2));
		if (dmax > e2)
			est += 16u;
		else if (dmax > e1)
			est += 4u;
		else
			est += 1u;
	}
	return est;
}

static int terrain_run_subdiv_pass(struct subdiv_mesh *cur, struct weld_table *wt,
	float target_edge, uint32_t opaque_count, uint32_t *out_new_opaque, uint32_t *out_splits)
{
	struct edge_table et;
	struct mid_table mt;
	struct subdiv_mesh next;
	uint32_t t, i, split_edges = 0u;
	float target_edge2 = target_edge * target_edge;
	int ok = 1;

	*out_splits = 0u;
	*out_new_opaque = opaque_count;
	if (!edge_table_init(&et, cur->t_count * 2u))
		return 0;

	/* 1. Build welded undirected edge adjacency across ALL triangles (ground + non-ground) */
	for (t = 0u; t < cur->t_count; t++)
	{
		uint32_t w0 = cur->v_wid[cur->idx[t * 3u + 0u]];
		uint32_t w1 = cur->v_wid[cur->idx[t * 3u + 1u]];
		uint32_t w2 = cur->v_wid[cur->idx[t * 3u + 2u]];
		int g = cur->is_ground[t] != 0u;

		if (!edge_table_add(&et, w0, w1, g) ||
			!edge_table_add(&et, w1, w2, g) ||
			!edge_table_add(&et, w2, w0, g))
		{
			edge_table_free(&et);
			return 0;
		}
		if (!g)
		{
			wt->w_pinned[w0] = 1u;
			wt->w_pinned[w1] = 1u;
			wt->w_pinned[w2] = 1u;
		}
	}

	/* 2. Mark pinned edges & split candidates */
	for (i = 0u; i <= et.mask; i++)
	{
		struct edge_slot *s = &et.slots[i];
		uint32_t wa, wb;

		if (s->a == 0u)
			continue;
		wa = s->a - 1u;
		wb = s->b - 1u;
		if ((s->flags & EDGE_HAS_NONGROUND) != 0u || s->adj_count != 2u || (s->flags & EDGE_HAS_GROUND) == 0u)
		{
			s->flags |= EDGE_PINNED;
			wt->w_pinned[wa] = 1u;
			wt->w_pinned[wb] = 1u;
		}
		else
		{
			float dx = wt->w_pos[wa * 3u + 0u] - wt->w_pos[wb * 3u + 0u];
			float dy = wt->w_pos[wa * 3u + 1u] - wt->w_pos[wb * 3u + 1u];
			float dz = wt->w_pos[wa * 3u + 2u] - wt->w_pos[wb * 3u + 2u];

			if (dx * dx + dy * dy + dz * dz > target_edge2)
			{
				s->flags |= EDGE_SPLIT;
				split_edges++;
			}
		}
	}

	*out_splits = split_edges;
	if (split_edges == 0u)
	{
		edge_table_free(&et);
		return 1;
	}

	if (!mid_table_init(&mt, split_edges * 2u))
	{
		edge_table_free(&et);
		return 0;
	}

	memset(&next, 0, sizeof(next));
	next.has_clusters = cur->has_clusters;
	/* Move vertex buffers into next so midpoints append in-place */
	next.pos = cur->pos; cur->pos = NULL;
	next.attr = cur->attr; cur->attr = NULL;
	next.v_wid = cur->v_wid; cur->v_wid = NULL;
	next.v_count = cur->v_count; cur->v_count = 0u;
	next.v_cap = cur->v_cap; cur->v_cap = 0u;

	if (!subdiv_reserve_tris(&next, cur->t_count + split_edges * 3u))
	{
		ok = 0;
		goto done;
	}

	/* 3. Emit opaque triangles first (subdivided ground + unchanged opaque non-ground),
	 * then unchanged alpha-tested triangles [opaque_count .. cur->t_count - 1]. */
	for (t = 0u; t < cur->t_count && ok; t++)
	{
		uint32_t i0 = cur->idx[t * 3u + 0u];
		uint32_t i1 = cur->idx[t * 3u + 1u];
		uint32_t i2 = cur->idx[t * 3u + 2u];
		uint16_t mat = cur->mat[t];
		uint16_t cl = cur->has_clusters ? cur->cluster[t] : 0u;

		if (t == opaque_count)
			*out_new_opaque = next.t_count;

		if (!cur->is_ground[t] || t >= opaque_count)
		{
			ok = subdiv_emit_tri(&next, i0, i1, i2, mat, cl, 0u);
			continue;
		}

		{
			uint32_t w0 = next.v_wid[i0], w1 = next.v_wid[i1], w2 = next.v_wid[i2];
			const struct edge_slot *e0 = edge_table_find(&et, w0, w1);
			const struct edge_slot *e1 = edge_table_find(&et, w1, w2);
			const struct edge_slot *e2 = edge_table_find(&et, w2, w0);
			int s0 = e0 && ((e0->flags & EDGE_SPLIT) != 0u);
			int s1 = e1 && ((e1->flags & EDGE_SPLIT) != 0u);
			int s2 = e2 && ((e2->flags & EDGE_SPLIT) != 0u);
			int nsplit = s0 + s1 + s2;

			if (nsplit == 0)
			{
				ok = subdiv_emit_tri(&next, i0, i1, i2, mat, cl, 1u);
			}
			else if (nsplit == 3)
			{
				uint32_t m0 = subdiv_get_midpoint(&next, wt, &mt, i0, i1, &ok);
				uint32_t m1 = ok ? subdiv_get_midpoint(&next, wt, &mt, i1, i2, &ok) : 0u;
				uint32_t m2 = ok ? subdiv_get_midpoint(&next, wt, &mt, i2, i0, &ok) : 0u;
				if (ok) ok = subdiv_emit_tri(&next, i0, m0, m2, mat, cl, 1u);
				if (ok) ok = subdiv_emit_tri(&next, m0, i1, m1, mat, cl, 1u);
				if (ok) ok = subdiv_emit_tri(&next, m2, m1, i2, mat, cl, 1u);
				if (ok) ok = subdiv_emit_tri(&next, m0, m1, m2, mat, cl, 1u);
			}
			else if (nsplit == 1)
			{
				/* Rotate so split edge is (a, b) */
				uint32_t a, b, c, m;
				if (s0)      { a = i0; b = i1; c = i2; }
				else if (s1) { a = i1; b = i2; c = i0; }
				else         { a = i2; b = i0; c = i1; }
				m = subdiv_get_midpoint(&next, wt, &mt, a, b, &ok);
				if (ok) ok = subdiv_emit_tri(&next, a, m, c, mat, cl, 1u);
				if (ok) ok = subdiv_emit_tri(&next, m, b, c, mat, cl, 1u);
			}
			else /* nsplit == 2 */
			{
				/* Rotate so the two split edges meet at corner a: (a,b) and (c,a), leaving (b,c) unsplit */
				uint32_t a, b, c, mab, mca;
				if (!s1)      { a = i0; b = i1; c = i2; }
				else if (!s2) { a = i1; b = i2; c = i0; }
				else          { a = i2; b = i0; c = i1; }
				mab = subdiv_get_midpoint(&next, wt, &mt, a, b, &ok);
				mca = ok ? subdiv_get_midpoint(&next, wt, &mt, c, a, &ok) : 0u;
				if (ok) ok = subdiv_emit_tri(&next, a, mab, mca, mat, cl, 1u);
				if (ok)
				{
					/* Split remaining quad (mab, b, c, mca) along its shorter diagonal to avoid slivers */
					if (subdiv_dist2(next.pos, mab, c) <= subdiv_dist2(next.pos, mca, b))
					{
						ok = subdiv_emit_tri(&next, mab, b, c, mat, cl, 1u);
						if (ok) ok = subdiv_emit_tri(&next, mab, c, mca, mat, cl, 1u);
					}
					else
					{
						ok = subdiv_emit_tri(&next, mab, b, mca, mat, cl, 1u);
						if (ok) ok = subdiv_emit_tri(&next, mca, b, c, mat, cl, 1u);
					}
				}
			}
		}
	}
	if (ok && opaque_count >= cur->t_count)
		*out_new_opaque = next.t_count;

done:
	mid_table_free(&mt);
	edge_table_free(&et);
	if (ok)
	{
		free(cur->idx);
		free(cur->mat);
		free(cur->cluster);
		free(cur->is_ground);
		*cur = next;
		return 1;
	}
	/* Restore vertex ownership on failure so caller can free cleanly */
	cur->pos = next.pos; next.pos = NULL;
	cur->attr = next.attr; next.attr = NULL;
	cur->v_wid = next.v_wid; next.v_wid = NULL;
	cur->v_count = next.v_count;
	cur->v_cap = next.v_cap;
	subdiv_mesh_free(&next);
	return 0;
}

/* ---------- Public Pure-C BSP Subdivision + Displacement entry point */

void xgpu_terrain_mesh_output_free(struct xgpu_terrain_mesh_output *out)
{
	if (!out)
		return;
	free(out->positions);
	free(out->attrs);
	free(out->vert_pinned);
	free(out->indices);
	free(out->tri_materials);
	free(out->tri_clusters);
	free(out->face_normals);
	free(out->tri_is_ground);
	memset(out, 0, sizeof(*out));
}

int xgpu_terrain_subdivide_and_displace(const struct xgpu_terrain_mesh_input *in,
	struct xgpu_terrain_mesh_output *out)
{
	struct weld_table wt;
	struct subdiv_mesh m;
	uint32_t v, t, pass, ground_init = 0u, cur_opaque;
	uint32_t max_ground_tris;
	float target_edge;
	int ok = 1;
	float *pin_dist = NULL;
	float *w_weight = NULL;
	float *w_dz = NULL;
	float *w_norm = NULL;
	uint8_t *v_in_ground = NULL;

	if (!in || !out || !in->positions || !in->attrs || !in->indices || !in->tri_materials ||
		!in->mat_is_ground || !in->vertex_count || !in->tri_count)
		return 0;

	memset(out, 0, sizeof(*out));
	memset(&m, 0, sizeof(m));
	m.has_clusters = in->tri_clusters != NULL;
	cur_opaque = in->opaque_count <= in->tri_count ? in->opaque_count : in->tri_count;
	target_edge = in->target_edge > 0.05f ? in->target_edge : TERRAIN_DEFAULT_EDGE;
	max_ground_tris = in->max_ground_tris ? in->max_ground_tris : TERRAIN_DEFAULT_MAX_TRIS;

	if (!weld_table_init(&wt, in->vertex_count))
		return 0;
	if (!subdiv_reserve_verts(&m, in->vertex_count) || !subdiv_reserve_tris(&m, in->tri_count))
	{
		ok = 0;
		goto fail;
	}

	memcpy(m.pos, in->positions, (size_t)in->vertex_count * 3u * sizeof(float));
	memcpy(m.attr, in->attrs, (size_t)in->vertex_count * sizeof(*m.attr));
	m.v_count = in->vertex_count;

	for (v = 0u; v < in->vertex_count && ok; v++)
		m.v_wid[v] = weld_table_get_or_add(&wt, &m.pos[v * 3u], &ok);
	if (!ok)
		goto fail;

	/* Classify walkable ground triangles (opaque ground shader + geometric fn.z > 0.5 * |fn|) */
	memcpy(m.idx, in->indices, (size_t)in->tri_count * 3u * sizeof(uint32_t));
	memcpy(m.mat, in->tri_materials, (size_t)in->tri_count * sizeof(uint16_t));
	if (m.has_clusters)
		memcpy(m.cluster, in->tri_clusters, (size_t)in->tri_count * sizeof(uint16_t));
	m.t_count = in->tri_count;

	for (t = 0u; t < in->tri_count; t++)
	{
		uint16_t mat = in->tri_materials[t];
		int is_g = 0;

		if (t < cur_opaque && mat < 4096u && in->mat_is_ground[mat])
		{
			uint32_t i0 = m.idx[t * 3u + 0u];
			uint32_t i1 = m.idx[t * 3u + 1u];
			uint32_t i2 = m.idx[t * 3u + 2u];
			if (i0 < m.v_count && i1 < m.v_count && i2 < m.v_count)
			{
				const float *p0 = &m.pos[i0 * 3u];
				const float *p1 = &m.pos[i1 * 3u];
				const float *p2 = &m.pos[i2 * 3u];
				float e1x = p1[0] - p0[0], e1y = p1[1] - p0[1], e1z = p1[2] - p0[2];
				float e2x = p2[0] - p0[0], e2y = p2[1] - p0[1], e2z = p2[2] - p0[2];
				float fx = e1y * e2z - e1z * e2y;
				float fy = e1z * e2x - e1x * e2z;
				float fz = e1x * e2y - e1y * e2x;
				float flen = sqrtf(fx * fx + fy * fy + fz * fz);
				if (flen > 1.0e-10f && fabsf(fz) > 0.5f * flen)
				{
					float n0[3], n1[3], n2[3];
					terrain_decode_oct16(m.attr[i0].normal, n0);
					terrain_decode_oct16(m.attr[i1].normal, n1);
					terrain_decode_oct16(m.attr[i2].normal, n2);
					if (n0[2] + n1[2] + n2[2] > 0.0f)
						is_g = 1;
				}
			}
		}
		m.is_ground[t] = (uint8_t)is_g;
		if (is_g)
			ground_init++;
	}

	if (ground_init == 0u)
	{
		/* No walkable ground in this BSP (e.g. Pillar of Autumn / indoor corridor) */
		subdiv_mesh_free(&m);
		weld_table_free(&wt);
		return 0;
	}

	/* Auto-scale target_edge if estimated 2-pass ground tris exceed cap */
	{
		static const float steps[] = { 1.1f, 1.5f, 2.2f, 3.2f };
		size_t si;

		for (si = 0u; si < sizeof(steps) / sizeof(steps[0]); si++)
		{
			if (terrain_estimate_ground_tris(&m, target_edge) <= (uint64_t)max_ground_tris)
				break;
			if (steps[si] > target_edge)
				target_edge = steps[si];
		}
	}

	/* Run up to 2 conforming red-green subdivision passes */
	for (pass = 0u; pass < 2u; pass++)
	{
		uint32_t splits = 0u, new_opaque = cur_opaque, cur_ground = 0u;
		float pass_edge = target_edge;

		if (pass == 1u)
		{
			for (t = 0u; t < m.t_count; t++)
				if (m.is_ground[t])
					cur_ground++;
			if (cur_ground >= (max_ground_tris * 3u) / 4u)
				break;
			if (cur_ground * 4u > max_ground_tris)
				pass_edge = target_edge * 1.45f;
		}
		if (!terrain_run_subdiv_pass(&m, &wt, pass_edge, cur_opaque, &new_opaque, &splits))
		{
			ok = 0;
			goto fail;
		}
		cur_opaque = new_opaque;
		if (splits == 0u)
			break;
	}

	/* Final edge adjacency check to ensure ALL boundary/non-ground vertices are strictly pinned */
	{
		struct edge_table final_et;
		uint32_t i;

		if (!edge_table_init(&final_et, m.t_count * 2u))
		{
			ok = 0;
			goto fail;
		}
		for (t = 0u; t < m.t_count; t++)
		{
			uint32_t w0 = m.v_wid[m.idx[t * 3u + 0u]];
			uint32_t w1 = m.v_wid[m.idx[t * 3u + 1u]];
			uint32_t w2 = m.v_wid[m.idx[t * 3u + 2u]];
			int g = m.is_ground[t] != 0u;

			if (!edge_table_add(&final_et, w0, w1, g) ||
				!edge_table_add(&final_et, w1, w2, g) ||
				!edge_table_add(&final_et, w2, w0, g))
			{
				edge_table_free(&final_et);
				ok = 0;
				goto fail;
			}
			if (!g)
			{
				wt.w_pinned[w0] = 1u;
				wt.w_pinned[w1] = 1u;
				wt.w_pinned[w2] = 1u;
			}
		}
		for (i = 0u; i <= final_et.mask; i++)
		{
			const struct edge_slot *s = &final_et.slots[i];
			if (s->a == 0u)
				continue;
			if ((s->flags & EDGE_HAS_NONGROUND) != 0u || s->adj_count != 2u || (s->flags & EDGE_HAS_GROUND) == 0u)
			{
				wt.w_pinned[s->a - 1u] = 1u;
				wt.w_pinned[s->b - 1u] = 1u;
			}
		}
		edge_table_free(&final_et);
	}

	/* Compute smooth pin-fade distance (4 edge-length relaxation passes over ground triangles) */
	pin_dist = (float *)malloc((size_t)wt.w_count * sizeof(float));
	w_weight = (float *)malloc((size_t)wt.w_count * sizeof(float));
	w_dz = (float *)calloc(wt.w_count, sizeof(float));
	w_norm = (float *)calloc((size_t)wt.w_count * 3u, sizeof(float));
	v_in_ground = (uint8_t *)calloc(m.v_count, 1u);
	if (!pin_dist || !w_weight || !w_dz || !w_norm || !v_in_ground)
	{
		ok = 0;
		goto fail;
	}

	for (v = 0u; v < wt.w_count; v++)
		pin_dist[v] = wt.w_pinned[v] ? 0.0f : 1.0e6f;

	for (pass = 0u; pass < 4u; pass++)
	{
		for (t = 0u; t < m.t_count; t++)
		{
			uint32_t ws[3];
			int e;

			if (!m.is_ground[t])
				continue;
			ws[0] = m.v_wid[m.idx[t * 3u + 0u]];
			ws[1] = m.v_wid[m.idx[t * 3u + 1u]];
			ws[2] = m.v_wid[m.idx[t * 3u + 2u]];
			for (e = 0; e < 3; e++)
			{
				uint32_t wa = ws[e], wb = ws[(e + 1) % 3];
				float dx = wt.w_pos[wa * 3u + 0u] - wt.w_pos[wb * 3u + 0u];
				float dy = wt.w_pos[wa * 3u + 1u] - wt.w_pos[wb * 3u + 1u];
				float dz = wt.w_pos[wa * 3u + 2u] - wt.w_pos[wb * 3u + 2u];
				float len = sqrtf(dx * dx + dy * dy + dz * dz);
				if (pin_dist[wa] + len < pin_dist[wb])
					pin_dist[wb] = pin_dist[wa] + len;
				if (pin_dist[wb] + len < pin_dist[wa])
					pin_dist[wa] = pin_dist[wb] + len;
			}
		}
	}

	for (v = 0u; v < wt.w_count; v++)
	{
		if (wt.w_pinned[v])
		{
			w_weight[v] = 0.0f;
			w_dz[v] = 0.0f;
		}
		else
		{
			float w = terrain_smoothstep(0.0f, TERRAIN_PIN_FADE_DIST, pin_dist[v]);
			w_weight[v] = w;
			if (w > 0.0f)
			{
				float px = wt.w_pos[v * 3u + 0u];
				float py = wt.w_pos[v * 3u + 1u];
				float pz = wt.w_pos[v * 3u + 2u];
				w_dz[v] = w * xgpu_terrain_eval_displacement(px, py, pz, in->biome, in->rocks, in->rock_count);
			}
		}
	}

	/* Mark vertices belonging to ground triangles and apply canonical welded +Z displacement */
	for (t = 0u; t < m.t_count; t++)
	{
		if (!m.is_ground[t])
			continue;
		v_in_ground[m.idx[t * 3u + 0u]] = 1u;
		v_in_ground[m.idx[t * 3u + 1u]] = 1u;
		v_in_ground[m.idx[t * 3u + 2u]] = 1u;
	}
	for (v = 0u; v < m.v_count; v++)
	{
		uint32_t w = m.v_wid[v];
		if (v_in_ground[v] && !wt.w_pinned[w])
			m.pos[v * 3u + 2u] += w_dz[w];
	}

	/* Recompute smooth welded area-weighted normals across displaced ground triangles */
	for (t = 0u; t < m.t_count; t++)
	{
		uint32_t i0, i1, i2, w0, w1, w2;
		const float *p0, *p1, *p2;
		float e1x, e1y, e1z, e2x, e2y, e2z, fx, fy, fz;

		if (!m.is_ground[t])
			continue;
		i0 = m.idx[t * 3u + 0u];
		i1 = m.idx[t * 3u + 1u];
		i2 = m.idx[t * 3u + 2u];
		p0 = &m.pos[i0 * 3u];
		p1 = &m.pos[i1 * 3u];
		p2 = &m.pos[i2 * 3u];
		e1x = p1[0] - p0[0]; e1y = p1[1] - p0[1]; e1z = p1[2] - p0[2];
		e2x = p2[0] - p0[0]; e2y = p2[1] - p0[1]; e2z = p2[2] - p0[2];
		fx = e1y * e2z - e1z * e2y;
		fy = e1z * e2x - e1x * e2z;
		fz = e1x * e2y - e1y * e2x;
		if (fz < 0.0f)
		{
			fx = -fx;
			fy = -fy;
			fz = -fz;
		}
		w0 = m.v_wid[i0]; w1 = m.v_wid[i1]; w2 = m.v_wid[i2];
		w_norm[w0 * 3u + 0u] += fx; w_norm[w0 * 3u + 1u] += fy; w_norm[w0 * 3u + 2u] += fz;
		w_norm[w1 * 3u + 0u] += fx; w_norm[w1 * 3u + 1u] += fy; w_norm[w1 * 3u + 2u] += fz;
		w_norm[w2 * 3u + 0u] += fx; w_norm[w2 * 3u + 1u] += fy; w_norm[w2 * 3u + 2u] += fz;
	}

	for (v = 0u; v < wt.w_count; v++)
	{
		float nx = w_norm[v * 3u + 0u], ny = w_norm[v * 3u + 1u], nz = w_norm[v * 3u + 2u];
		float len = sqrtf(nx * nx + ny * ny + nz * nz);
		if (len > 1.0e-12f)
		{
			w_norm[v * 3u + 0u] = nx / len;
			w_norm[v * 3u + 1u] = ny / len;
			w_norm[v * 3u + 2u] = nz / len;
		}
	}

	/* Blend displaced smooth normals with original authored normals near pinned boundaries
	 * and Gram-Schmidt re-orthogonalize tangents. */
	out->vert_pinned = (uint8_t *)calloc(m.v_count, 1u);
	out->face_normals = (uint32_t *)malloc((size_t)m.t_count * sizeof(uint32_t));
	if (!out->vert_pinned || !out->face_normals)
	{
		ok = 0;
		goto fail;
	}

	for (v = 0u; v < m.v_count; v++)
	{
		uint32_t w = m.v_wid[v];
		out->vert_pinned[v] = wt.w_pinned[w];
		if (!v_in_ground[v] || wt.w_pinned[w])
			continue;
		{
			float wp = w_weight[w];
			float n_orig[3], n_new[3], n_fin[3], t_orig[3], t_fin[3], len;

			n_new[0] = w_norm[w * 3u + 0u];
			n_new[1] = w_norm[w * 3u + 1u];
			n_new[2] = w_norm[w * 3u + 2u];
			if (n_new[0] * n_new[0] + n_new[1] * n_new[1] + n_new[2] * n_new[2] < 0.25f)
				continue;
			terrain_decode_oct16(m.attr[v].normal, n_orig);
			n_fin[0] = n_orig[0] * (1.0f - wp) + n_new[0] * wp;
			n_fin[1] = n_orig[1] * (1.0f - wp) + n_new[1] * wp;
			n_fin[2] = n_orig[2] * (1.0f - wp) + n_new[2] * wp;
			len = sqrtf(n_fin[0] * n_fin[0] + n_fin[1] * n_fin[1] + n_fin[2] * n_fin[2]);
			if (len > 1.0e-8f)
			{
				n_fin[0] /= len;
				n_fin[1] /= len;
				n_fin[2] /= len;
			}
			else
			{
				n_fin[0] = n_orig[0];
				n_fin[1] = n_orig[1];
				n_fin[2] = n_orig[2];
			}
			terrain_decode_oct16(m.attr[v].tangent, t_orig);
			terrain_ortho_tangent(n_fin, t_orig, t_fin);
			m.attr[v].normal = terrain_encode_oct16(n_fin[0], n_fin[1], n_fin[2]);
			m.attr[v].tangent = terrain_encode_oct16(t_fin[0], t_fin[1], t_fin[2]);
		}
	}

	{
		uint32_t gcount = 0u;
		for (t = 0u; t < m.t_count; t++)
		{
			uint32_t i0 = m.idx[t * 3u + 0u];
			uint32_t i1 = m.idx[t * 3u + 1u];
			uint32_t i2 = m.idx[t * 3u + 2u];
			out->face_normals[t] = terrain_face_normal_oct16(
				&m.pos[i0 * 3u], &m.pos[i1 * 3u], &m.pos[i2 * 3u], m.attr[i0].normal);
			if (m.is_ground[t])
				gcount++;
		}
		out->ground_tri_count = gcount;
	}

	out->positions = m.pos; m.pos = NULL;
	out->attrs = m.attr; m.attr = NULL;
	out->vertex_count = m.v_count;
	out->indices = m.idx; m.idx = NULL;
	out->tri_materials = m.mat; m.mat = NULL;
	out->tri_clusters = m.cluster; m.cluster = NULL;
	out->tri_is_ground = m.is_ground; m.is_ground = NULL;
	out->tri_count = m.t_count;
	out->opaque_count = cur_opaque;
	out->used_target_edge = target_edge;

	free(v_in_ground);
	free(w_norm);
	free(w_dz);
	free(w_weight);
	free(pin_dist);
	subdiv_mesh_free(&m);
	weld_table_free(&wt);
	return 1;

fail:
	free(v_in_ground);
	free(w_norm);
	free(w_dz);
	free(w_weight);
	free(pin_dist);
	xgpu_terrain_mesh_output_free(out);
	subdiv_mesh_free(&m);
	weld_table_free(&wt);
	return 0;
}

/* ---------- Layer 3: Deterministic Chunked 3D Opaque Micro-Clutter */

struct clutter_builder
{
	float *pos;
	struct xgpu_terrain_rt_vertex *attr;
	uint32_t v_count, v_cap;
	uint32_t *idx;
	uint16_t *mat;
	uint32_t t_count, t_cap;
};

static void clutter_builder_free(struct clutter_builder *cb)
{
	free(cb->pos);
	free(cb->attr);
	free(cb->idx);
	free(cb->mat);
	memset(cb, 0, sizeof(*cb));
}

static int clutter_builder_reserve(struct clutter_builder *cb, uint32_t add_v, uint32_t add_t)
{
	if (cb->v_count + add_v > cb->v_cap)
	{
		uint32_t ncap = cb->v_cap ? cb->v_cap : 256u;
		float *np;
		struct xgpu_terrain_rt_vertex *na;

		while (ncap < cb->v_count + add_v)
			ncap *= 2u;
		np = (float *)realloc(cb->pos, (size_t)ncap * 3u * sizeof(float));
		na = (struct xgpu_terrain_rt_vertex *)realloc(cb->attr, (size_t)ncap * sizeof(*na));
		if (!np || !na)
		{
			if (np) cb->pos = np;
			if (na) cb->attr = na;
			return 0;
		}
		cb->pos = np;
		cb->attr = na;
		cb->v_cap = ncap;
	}
	if (cb->t_count + add_t > cb->t_cap)
	{
		uint32_t ncap = cb->t_cap ? cb->t_cap : 256u;
		uint32_t *ni;
		uint16_t *nm;

		while (ncap < cb->t_count + add_t)
			ncap *= 2u;
		ni = (uint32_t *)realloc(cb->idx, (size_t)ncap * 3u * sizeof(uint32_t));
		nm = (uint16_t *)realloc(cb->mat, (size_t)ncap * sizeof(uint16_t));
		if (!ni || !nm)
		{
			if (ni) cb->idx = ni;
			if (nm) cb->mat = nm;
			return 0;
		}
		cb->idx = ni;
		cb->mat = nm;
		cb->t_cap = ncap;
	}
	return 1;
}

/* Primitive 1: Astra-inspired low-profile weathered faceted scree stone / pebble / shell.
 * N-sided irregular frustum (N=4 small gravel chip: 8 verts / 10 tris; N=5 weathered stone:
 * 10 verts / 13 tris; N=6 large cobble: 12 verts / 16 tris) with a flattened tilted fracture cap,
 * buried base ring (never floats on slopes), and smooth outward area-weighted vertex normals. */
static int clutter_emit_weathered_stone(struct clutter_builder *cb,
	const float origin[3], const float surf_n[3],
	float radius, float aspect_y, float aspect_z, float yaw,
	const float tint[3], float kind_f, uint32_t seed, int sides, uint16_t mat_id)
{
	float tx[3], ty[3], up[3] = { surf_n[0], surf_n[1], surf_n[2] };
	float cy = cosf(yaw), sy = sinf(yaw);
	float rx = radius, ry = radius * aspect_y, h = radius * aspect_z;
	float lpos[12][3], wpos[12][3], vnorm[12][3], vh[12];
	uint8_t tris[16][3];
	uint32_t vcount, tcount, base_v, i, t;
	float shift_x, shift_y, cut_ca, cut_sa, cut_slope, top_taper;

	if (sides < 4) sides = 4;
	if (sides > 6) sides = 6;
	vcount = (uint32_t)(sides * 2);
	tcount = (uint32_t)(sides * 2 + (sides - 2));

	if (!clutter_builder_reserve(cb, vcount, tcount))
		return 0;
	{
		float ref[3] = { cy, sy, 0.0f };
		terrain_ortho_tangent(up, ref, tx);
		ty[0] = up[1] * tx[2] - up[2] * tx[1];
		ty[1] = up[2] * tx[0] - up[0] * tx[2];
		ty[2] = up[0] * tx[1] - up[1] * tx[0];
	}

	shift_x = ((float)(terrain_hash_u32(seed ^ 0x13579bdfu) & 0xFFFFu) * (1.0f / 65535.0f) - 0.5f) * 0.42f;
	shift_y = ((float)(terrain_hash_u32(seed ^ 0x2468ace0u) & 0xFFFFu) * (1.0f / 65535.0f) - 0.5f) * 0.42f;
	{
		float cut_az = ((float)(terrain_hash_u32(seed ^ 0x55aa33ccu) & 0xFFFFu) * (1.0f / 65535.0f)) * (2.0f * (float)M_PI);
		cut_ca = cosf(cut_az);
		cut_sa = sinf(cut_az);
		cut_slope = 0.18f + 0.24f * ((float)(terrain_hash_u32(seed ^ 0x771199eeu) & 0xFFFFu) * (1.0f / 65535.0f));
		top_taper = 0.50f + 0.24f * ((float)(terrain_hash_u32(seed ^ 0x993355bbu) & 0xFFFFu) * (1.0f / 65535.0f));
	}

	/* Build base ring (0..sides-1, buried into soil) and skewed tilted top fracture ring (sides..2*sides-1) */
	for (i = 0u; i < (uint32_t)sides; i++)
	{
		float r_phi = (float)(terrain_hash_u32(seed + i * 97u + 11u) & 0xFFFFu) * (1.0f / 65535.0f);
		float r_rad = (float)(terrain_hash_u32(seed + i * 193u + 29u) & 0xFFFFu) * (1.0f / 65535.0f);
		float r_top = (float)(terrain_hash_u32(seed + i * 389u + 53u) & 0xFFFFu) * (1.0f / 65535.0f);
		float r_z   = (float)(terrain_hash_u32(seed + i * 769u + 71u) & 0xFFFFu) * (1.0f / 65535.0f);
		float phi = ((float)i + 0.34f * (r_phi - 0.5f)) * (2.0f * (float)M_PI / (float)sides);
		float rad_j = 0.80f + 0.38f * r_rad;
		float cphi = cosf(phi), sphi = sinf(phi);
		float bx = cphi * rad_j * rx;
		float by = sphi * rad_j * ry;
		float bz = -0.38f * h - 0.0018f; /* firmly seated into ground */
		float t_sc = top_taper * (0.86f + 0.28f * r_top);
		float tx_l = (cphi * rad_j * t_sc + shift_x) * rx;
		float ty_l = (sphi * rad_j * t_sc + shift_y) * ry;
		float across = (tx_l / fmaxf(rx, 1.0e-4f)) * cut_ca + (ty_l / fmaxf(ry, 1.0e-4f)) * cut_sa;
		float tz = h * (0.68f + cut_slope * across + 0.16f * (r_z - 0.5f));

		if (tz < 0.20f * h)
			tz = 0.20f * h;

		lpos[i][0] = bx; lpos[i][1] = by; lpos[i][2] = bz;
		vh[i] = 0.0f;

		lpos[(uint32_t)sides + i][0] = tx_l;
		lpos[(uint32_t)sides + i][1] = ty_l;
		lpos[(uint32_t)sides + i][2] = tz;
		vh[(uint32_t)sides + i] = terrain_clampf(tz / fmaxf(h, 1.0e-4f), 0.25f, 1.0f);
	}

	for (i = 0u; i < vcount; i++)
	{
		wpos[i][0] = origin[0] + tx[0] * lpos[i][0] + ty[0] * lpos[i][1] + up[0] * lpos[i][2];
		wpos[i][1] = origin[1] + tx[1] * lpos[i][0] + ty[1] * lpos[i][1] + up[1] * lpos[i][2];
		wpos[i][2] = origin[2] + tx[2] * lpos[i][0] + ty[2] * lpos[i][1] + up[2] * lpos[i][2];
		vnorm[i][0] = 0.0f;
		vnorm[i][1] = 0.0f;
		vnorm[i][2] = 0.0f;
	}

	/* Build CCW outward-wound side quads + top fracture cap fan */
	t = 0u;
	for (i = 0u; i < (uint32_t)sides; i++)
	{
		uint8_t b0 = (uint8_t)i;
		uint8_t b1 = (uint8_t)((i + 1u) % (uint32_t)sides);
		uint8_t t0 = (uint8_t)((uint32_t)sides + b0);
		uint8_t t1 = (uint8_t)((uint32_t)sides + b1);
		tris[t][0] = b0; tris[t][1] = b1; tris[t][2] = t1; t++;
		tris[t][0] = b0; tris[t][1] = t1; tris[t][2] = t0; t++;
	}
	for (i = 1u; i + 1u < (uint32_t)sides; i++)
	{
		tris[t][0] = (uint8_t)sides;
		tris[t][1] = (uint8_t)((uint32_t)sides + i);
		tris[t][2] = (uint8_t)((uint32_t)sides + i + 1u);
		t++;
	}

	/* Accumulate area-weighted outward face normals onto vertices (matches land.py lines 202-206) */
	for (i = 0u; i < tcount; i++)
	{
		const float *p0 = wpos[tris[i][0]];
		const float *p1 = wpos[tris[i][1]];
		const float *p2 = wpos[tris[i][2]];
		float e1x = p1[0] - p0[0], e1y = p1[1] - p0[1], e1z = p1[2] - p0[2];
		float e2x = p2[0] - p0[0], e2y = p2[1] - p0[1], e2z = p2[2] - p0[2];
		float fnx = e1y * e2z - e1z * e2y;
		float fny = e1z * e2x - e1x * e2z;
		float fnz = e1x * e2y - e1y * e2x;
		int k;
		for (k = 0; k < 3; k++)
		{
			uint8_t vi = tris[i][k];
			vnorm[vi][0] += fnx;
			vnorm[vi][1] += fny;
			vnorm[vi][2] += fnz;
		}
	}

	base_v = cb->v_count;
	for (i = 0u; i < vcount; i++)
	{
		float nw[3] = { vnorm[i][0], vnorm[i][1], vnorm[i][2] };
		float nlen = sqrtf(nw[0] * nw[0] + nw[1] * nw[1] + nw[2] * nw[2]);
		float tw[3];
		float vj = 0.88f + 0.22f * ((float)(terrain_hash_u32(seed + i * 1013u + 7u) & 0xFFFFu) * (1.0f / 65535.0f));
		float cr = terrain_clampf(tint[0] * vj, 0.01f, 0.98f);
		float cg = terrain_clampf(tint[1] * vj, 0.01f, 0.98f);
		float cb_c = terrain_clampf(tint[2] * vj, 0.01f, 0.98f);
		struct xgpu_terrain_rt_vertex *a;

		if (nlen > 1.0e-8f)
		{
			nw[0] /= nlen; nw[1] /= nlen; nw[2] /= nlen;
		}
		else
		{
			nw[0] = up[0]; nw[1] = up[1]; nw[2] = up[2];
		}
		/* Gently lift buried base normals toward up so grazing lighting never goes dark */
		if (i < (uint32_t)sides)
		{
			nw[0] = nw[0] * 0.78f + up[0] * 0.22f;
			nw[1] = nw[1] * 0.78f + up[1] * 0.22f;
			nw[2] = nw[2] * 0.78f + up[2] * 0.22f;
			nlen = sqrtf(nw[0] * nw[0] + nw[1] * nw[1] + nw[2] * nw[2]);
			if (nlen > 1.0e-8f) { nw[0] /= nlen; nw[1] /= nlen; nw[2] /= nlen; }
		}
		terrain_ortho_tangent(nw, tx, tw);

		cb->pos[(base_v + i) * 3u + 0u] = wpos[i][0];
		cb->pos[(base_v + i) * 3u + 1u] = wpos[i][1];
		cb->pos[(base_v + i) * 3u + 2u] = wpos[i][2];

		a = &cb->attr[base_v + i];
		a->uv[0] = vh[i];
		a->uv[1] = (float)(seed & 0xFFu) * (1.0f / 255.0f);
		a->normal = terrain_encode_oct16(nw[0], nw[1], nw[2]);
		a->tangent = terrain_encode_oct16(tw[0], tw[1], tw[2]);
		a->lightmap_uv = terrain_pack_unorm2x16(cr, cg);
		a->flags = terrain_pack_unorm2x16(cb_c, kind_f);
	}
	cb->v_count += vcount;

	for (i = 0u; i < tcount; i++)
	{
		uint32_t ti = cb->t_count++;
		cb->idx[ti * 3u + 0u] = base_v + tris[i][0];
		cb->idx[ti * 3u + 1u] = base_v + tris[i][1];
		cb->idx[ti * 3u + 2u] = base_v + tris[i][2];
		cb->mat[ti] = mat_id;
	}
	return 1;
}

/* Primitive 2: Astra-inspired curved multi-segment 3D grass tuft (from dust/land.py:212-240 & grass.py).
 * Each tuft has 3..4 gracefully arching, tapered blades; each blade is 3 segments (7 verts, 5 tris)
 * with golden-angle fan, wind lean, droop, root-to-tip brightness ramp (0.47 -> 1.38), and grass.py dry straw tinting. */
static int clutter_emit_grass_tuft_sota(struct clutter_builder *cb,
	const float origin[3], const float surf_n[3],
	float base_height, float yaw0, const float soil_lin[3],
	float grass_mask, float vigor, float wind_val, float patch_dry,
	uint32_t seed, int blade_count)
{
	/* Exact dust/land.py line 231 & 239-240 blade profile */
	static const float t_prof[7]   = { 0.0f, 0.0f, 0.51f, 0.51f, 0.83f, 0.83f, 1.0f };
	static const float s_prof[7]   = { -1.0f, 1.0f, -1.0f, 1.0f, -1.0f, 1.0f, 0.0f };
	static const float lum_prof[7] = { 0.47f, 0.47f, 0.89f, 0.89f, 1.08f, 1.08f, 1.38f };
	static const uint8_t btri[5][3] = {
		{ 0, 1, 2 }, { 1, 3, 2 }, { 2, 3, 4 }, { 4, 3, 5 }, { 4, 5, 6 }
	};
	float up[3], tx[3], ty[3];
	int b;

	if (blade_count < 2) blade_count = 2;
	if (blade_count > 5) blade_count = 5;
	if (!clutter_builder_reserve(cb, (uint32_t)(blade_count * 7), (uint32_t)(blade_count * 5)))
		return 0;

	/* Blend growth axis toward world +Z for natural upright tufts */
	up[0] = surf_n[0] * 0.40f;
	up[1] = surf_n[1] * 0.40f;
	up[2] = surf_n[2] * 0.40f + 0.60f;
	{
		float ulen = sqrtf(up[0] * up[0] + up[1] * up[1] + up[2] * up[2]);
		if (ulen > 1.0e-6f) { up[0] /= ulen; up[1] /= ulen; up[2] /= ulen; }
		else { up[0] = 0.0f; up[1] = 0.0f; up[2] = 1.0f; }
	}
	{
		float ref[3] = { 1.0f, 0.0f, 0.0f };
		terrain_ortho_tangent(up, ref, tx);
		ty[0] = up[1] * tx[2] - up[2] * tx[1];
		ty[1] = up[2] * tx[0] - up[0] * tx[2];
		ty[2] = up[0] * tx[1] - up[1] * tx[0];
	}

	for (b = 0; b < blade_count; b++)
	{
		uint32_t bs = terrain_hash_u32(seed ^ ((uint32_t)b * 0x9e3779b1u + 0x517cc1b7u));
		float r0 = (float)(bs & 0xFFFFu) * (1.0f / 65535.0f);
		float r1 = (float)((bs >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
		uint32_t bs2 = terrain_hash_u32(bs ^ 0x85ebca6bu);
		float r2 = (float)(bs2 & 0xFFFFu) * (1.0f / 65535.0f);
		float r3 = (float)((bs2 >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
		uint32_t bs3 = terrain_hash_u32(bs2 ^ 0xc2b2ae35u);
		float r4 = (float)(bs3 & 0xFFFFu) * (1.0f / 65535.0f);
		float r5 = (float)((bs3 >> 16) & 0xFFFFu) * (1.0f / 65535.0f);

		/* Golden-angle distribution around tuft crown (land.py line 219) */
		float phi = yaw0 + ((float)b * 0.381966f + 0.12f * (r0 - 0.5f)) * (2.0f * (float)M_PI);
		float cphi = cosf(phi), sphi = sinf(phi);
		float dr_x = cphi, dr_y = sphi;
		float rt_x = -sphi, rt_y = cphi;
		float root_r = 0.0012f + 0.0095f * r1 * r1;
		float root_lx = dr_x * root_r;
		float root_ly = dr_y * root_r;

		float bh = base_height * (0.68f + 0.64f * r2);
		float bw = 0.0020f + 0.0022f * r3;
		float short_f = 1.0f - terrain_smoothstep(0.016f, 0.044f, bh);
		float dry = terrain_clampf(
			0.62f * (1.0f - vigor) + 0.34f * (1.0f - grass_mask) +
			0.48f * short_f * (0.35f + 0.75f * patch_dry) +
			0.55f * (r4 * r4 * r4 * r4) - 0.18f, 0.0f, 1.0f);
		float droop = terrain_clampf(0.52f * r5 * r5 + 0.78f * dry, 0.0f, 1.0f);
		float lean_mag = 0.26f + 0.42f * r0 + 0.52f * droop;
		float lean_lx = bh * (dr_x * lean_mag + 0.24f + 0.36f * wind_val);
		float lean_ly = bh * (dr_y * lean_mag + 0.20f * wind_val);
		float twist = (r3 - 0.5f) * 0.9f;

		/* Base chlorophyll green from local soil + grass.py dry straw color (linear space) */
		float var_shade = 0.74f + 0.52f * r1;
		float gr_r = terrain_clampf(soil_lin[0] * 0.60f, 0.020f, 0.36f) * var_shade;
		float gr_g = terrain_clampf(soil_lin[1] * 1.24f, 0.055f, 0.52f) * var_shade;
		float gr_b = terrain_clampf(soil_lin[2] * 0.36f, 0.008f, 0.16f) * var_shade;
		float straw_val = 0.84f + 0.28f * r4;
		float st_r = (0.46f + 0.05f * (r5 - 0.5f)) * straw_val;
		float st_g = (0.29f + 0.05f * (r5 - 0.5f)) * straw_val;
		float st_b = (0.072f + 0.03f * (r5 - 0.5f)) * straw_val;

		uint32_t base_v = cb->v_count;
		uint32_t k, ti;

		for (k = 0u; k < 7u; k++)
		{
			float t = t_prof[k];
			float side = s_prof[k];
			float curve = t * t * 0.66f + t * 0.34f;
			float w_t = bw * side * (1.0f - t * t * 0.88f);
			float lx = root_lx + lean_lx * curve + (rt_x + dr_x * twist * t) * w_t;
			float ly = root_ly + lean_ly * curve + (rt_y + dr_y * twist * t) * w_t;
			float lz = -0.0024f + bh * (1.30f * t - 0.30f * t * t - 0.82f * droop * t * t * t);
			float dry_w = dry * (0.54f + 0.46f * t); /* grass.py line 50: tips dry out more */
			float lum = lum_prof[k];
			float cr = terrain_clampf((gr_r * (1.0f - dry_w) + st_r * dry_w) * lum, 0.008f, 0.96f);
			float cg = terrain_clampf((gr_g * (1.0f - dry_w) + st_g * dry_w) * lum, 0.008f, 0.96f);
			float cb_c = terrain_clampf((gr_b * (1.0f - dry_w) + st_b * dry_w) * lum, 0.006f, 0.96f);
			float nw[3], tw[3], nlen;
			struct xgpu_terrain_rt_vertex *a;

			if (t > 0.0f && lz < 0.0018f)
				lz = 0.0018f;

			cb->pos[(base_v + k) * 3u + 0u] = origin[0] + tx[0] * lx + ty[0] * ly + up[0] * lz;
			cb->pos[(base_v + k) * 3u + 1u] = origin[1] + tx[1] * lx + ty[1] * ly + up[1] * lz;
			cb->pos[(base_v + k) * 3u + 2u] = origin[2] + tx[2] * lx + ty[2] * ly + up[2] * lz;

			/* Smooth arching normal perpendicular to blade ribbon */
			{
				float ox = tx[0] * dr_x + ty[0] * dr_y;
				float oy = tx[1] * dr_x + ty[1] * dr_y;
				float oz = tx[2] * dr_x + ty[2] * dr_y;
				float sx = tx[0] * rt_x + ty[0] * rt_y;
				float sy = tx[1] * rt_x + ty[1] * rt_y;
				float sz = tx[2] * rt_x + ty[2] * rt_y;
				float sv[3] = { sx, sy, sz };

				nw[0] = up[0] * (0.45f + 0.42f * t) + ox * (0.55f - 0.28f * t);
				nw[1] = up[1] * (0.45f + 0.42f * t) + oy * (0.55f - 0.28f * t);
				nw[2] = up[2] * (0.45f + 0.42f * t) + oz * (0.55f - 0.28f * t);
				nlen = sqrtf(nw[0] * nw[0] + nw[1] * nw[1] + nw[2] * nw[2]);
				if (nlen > 1.0e-8f) { nw[0] /= nlen; nw[1] /= nlen; nw[2] /= nlen; }
				else { nw[0] = up[0]; nw[1] = up[1]; nw[2] = up[2]; }
				terrain_ortho_tangent(nw, sv, tw);
			}

			a = &cb->attr[base_v + k];
			a->uv[0] = t;
			a->uv[1] = dry;
			a->normal = terrain_encode_oct16(nw[0], nw[1], nw[2]);
			a->tangent = terrain_encode_oct16(tw[0], tw[1], tw[2]);
			a->lightmap_uv = terrain_pack_unorm2x16(cr, cg);
			a->flags = terrain_pack_unorm2x16(cb_c, 0.67f);
		}
		cb->v_count += 7u;

		for (ti = 0u; ti < 5u; ti++)
		{
			uint32_t idx_t = cb->t_count++;
			cb->idx[idx_t * 3u + 0u] = base_v + btri[ti][0];
			cb->idx[idx_t * 3u + 1u] = base_v + btri[ti][1];
			cb->idx[idx_t * 3u + 2u] = base_v + btri[ti][2];
			cb->mat[idx_t] = XGPU_TERRAIN_CLUTTER_MAT_GRASS;
		}
	}
	return 1;
}

#ifndef XGPU_TERRAIN_STANDALONE
/* Primitive 3: Scattered flat bent dry straw ribbon lying on soil in drying grass gaps
 * (ported from dust/land.py lines 242-256: 2 segments = 6 verts, 4 tris). */
static int clutter_emit_straw(struct clutter_builder *cb,
	const float origin[3], const float surf_n[3],
	float length, float yaw, uint32_t seed)
{
	static const float t_seg[3] = { 0.0f, 0.5f, 1.0f };
	static const uint8_t stri[4][3] = {
		{ 0, 1, 2 }, { 1, 3, 2 }, { 2, 3, 4 }, { 3, 5, 4 }
	};
	float tx[3], ty[3], up[3] = { surf_n[0], surf_n[1], surf_n[2] };
	float cy = cosf(yaw), sy = sinf(yaw);
	float r0 = (float)(terrain_hash_u32(seed ^ 0x3c6ef372u) & 0xFFFFu) * (1.0f / 65535.0f);
	float r1 = (float)(terrain_hash_u32(seed ^ 0xbb67ae85u) & 0xFFFFu) * (1.0f / 65535.0f);
	float r2 = (float)(terrain_hash_u32(seed ^ 0xa54ff53au) & 0xFFFFu) * (1.0f / 65535.0f);
	float width = 0.0014f + 0.0014f * r0;
	float bend = 0.19f * (r1 - 0.5f) * length;
	float shade = 0.65f + 0.55f * r2;
	float cr = terrain_clampf(0.46f * shade, 0.05f, 0.90f);
	float cg = terrain_clampf(0.28f * shade, 0.03f, 0.72f);
	float cb_c = terrain_clampf(0.080f * shade, 0.01f, 0.30f);
	uint32_t lm_uv = terrain_pack_unorm2x16(cr, cg);
	uint32_t flg = terrain_pack_unorm2x16(cb_c, 0.67f);
	uint32_t base_v, s, side_i, ti;

	if (!clutter_builder_reserve(cb, 6u, 4u))
		return 0;
	{
		float ref[3] = { cy, sy, 0.0f };
		terrain_ortho_tangent(up, ref, tx);
		ty[0] = up[1] * tx[2] - up[2] * tx[1];
		ty[1] = up[2] * tx[0] - up[0] * tx[2];
		ty[2] = up[0] * tx[1] - up[1] * tx[0];
	}

	base_v = cb->v_count;
	for (s = 0u; s < 3u; s++)
	{
		float t = t_seg[s];
		float arch = 0.0015f + 0.0020f * sinf((float)M_PI * t);
		float along = (t - 0.5f) * length;
		float lat_bend = bend * 4.0f * t * (1.0f - t);
		float hw = width * (1.0f - 0.65f * t);

		for (side_i = 0u; side_i < 2u; side_i++)
		{
			uint32_t k = s * 2u + side_i;
			float side = side_i == 0u ? -1.0f : 1.0f;
			float lat = lat_bend + hw * side;
			struct xgpu_terrain_rt_vertex *a;

			cb->pos[(base_v + k) * 3u + 0u] = origin[0] + tx[0] * along + ty[0] * lat + up[0] * arch;
			cb->pos[(base_v + k) * 3u + 1u] = origin[1] + tx[1] * along + ty[1] * lat + up[1] * arch;
			cb->pos[(base_v + k) * 3u + 2u] = origin[2] + tx[2] * along + ty[2] * lat + up[2] * arch;

			a = &cb->attr[base_v + k];
			a->uv[0] = 0.55f + 0.35f * sinf((float)M_PI * t);
			a->uv[1] = 1.0f;
			a->normal = terrain_encode_oct16(up[0], up[1], up[2]);
			a->tangent = terrain_encode_oct16(tx[0], tx[1], tx[2]);
			a->lightmap_uv = lm_uv;
			a->flags = flg;
		}
	}
	cb->v_count += 6u;

	for (ti = 0u; ti < 4u; ti++)
	{
		uint32_t idx_t = cb->t_count++;
		cb->idx[idx_t * 3u + 0u] = base_v + stri[ti][0];
		cb->idx[idx_t * 3u + 1u] = base_v + stri[ti][1];
		cb->idx[idx_t * 3u + 2u] = base_v + stri[ti][2];
		cb->mat[idx_t] = XGPU_TERRAIN_CLUTTER_MAT_GRASS;
	}
	return 1;
}
#endif /* !XGPU_TERRAIN_STANDALONE */

static int clutter_shader_has_word(const char *name, const char *word)
{
	char folded[256];
	size_t i = 0u;

	if (!name || !name[0])
		return 0;
	for (; name[i] && i + 1u < sizeof(folded); i++)
		folded[i] = (name[i] == '\\') ? '/' : (char)tolower((unsigned char)name[i]);
	folded[i] = '\0';
	return strstr(folded, word) != NULL;
}

void xgpu_terrain_clutter_output_free(struct xgpu_terrain_clutter_output *out)
{
	uint32_t c;

	if (!out)
		return;
	for (c = 0u; c < XGPU_TERRAIN_CLUTTER_MAX_CHUNKS; c++)
	{
		free(out->chunks[c].positions);
		free(out->chunks[c].attrs);
		free(out->chunks[c].indices);
		free(out->chunks[c].tri_materials);
		free(out->chunks[c].face_normals);
	}
	memset(out, 0, sizeof(*out));
}

int xgpu_terrain_generate_clutter(const struct xgpu_terrain_mesh_output *bsp,
	const char *const *material_names, uint32_t biome,
	const struct xgpu_scenery_rock_footprint *rocks, uint32_t rock_count,
	uint32_t max_total_tris, struct xgpu_terrain_clutter_output *out)
{
	struct clutter_builder builders[XGPU_TERRAIN_CLUTTER_MAX_CHUNKS];
	float min_x = FLT_MAX, min_y = FLT_MAX, max_x = -FLT_MAX, max_y = -FLT_MAX;
	double walkable_area = 0.0;
	float cell_sz, inv_span_x, inv_span_y;
	uint32_t t, c, total_tris = 0u, cap_tris;
	uint8_t mat_grass_hint[4096];

	if (!bsp || !out || !bsp->tri_is_ground || !bsp->tri_count)
		return 0;

	memset(out, 0, sizeof(*out));
	memset(builders, 0, sizeof(builders));
	memset(mat_grass_hint, 0, sizeof(mat_grass_hint));
	cap_tris = max_total_tris ? max_total_tris : TERRAIN_CLUTTER_MAX_TRIS;

	if (material_names)
	{
		uint32_t m;
		for (m = 0u; m < 4096u; m++)
		{
			if (material_names[m] && (clutter_shader_has_word(material_names[m], "grass") ||
				clutter_shader_has_word(material_names[m], "moss")))
				mat_grass_hint[m] = 1u;
		}
	}

	/* Pass 1: measure walkable ground area and XY bounds for 4x4 chunking */
	for (t = 0u; t < bsp->tri_count; t++)
	{
		uint32_t i0, i1, i2;
		const float *p0, *p1, *p2;
		float e1x, e1y, e1z, e2x, e2y, e2z, fx, fy, fz, flen;

		if (!bsp->tri_is_ground[t])
			continue;
		i0 = bsp->indices[t * 3u + 0u];
		i1 = bsp->indices[t * 3u + 1u];
		i2 = bsp->indices[t * 3u + 2u];
		p0 = &bsp->positions[i0 * 3u];
		p1 = &bsp->positions[i1 * 3u];
		p2 = &bsp->positions[i2 * 3u];
		e1x = p1[0] - p0[0]; e1y = p1[1] - p0[1]; e1z = p1[2] - p0[2];
		e2x = p2[0] - p0[0]; e2y = p2[1] - p0[1]; e2z = p2[2] - p0[2];
		fx = e1y * e2z - e1z * e2y;
		fy = e1z * e2x - e1x * e2z;
		fz = e1x * e2y - e1y * e2x;
		flen = sqrtf(fx * fx + fy * fy + fz * fz);
		if (!(flen > 1.0e-8f) || fabsf(fz) < 0.70f * flen)
			continue;
		walkable_area += 0.5 * (double)flen;
		{
			const float *pts[3] = { p0, p1, p2 };
			int k;
			for (k = 0; k < 3; k++)
			{
				if (pts[k][0] < min_x) min_x = pts[k][0];
				if (pts[k][0] > max_x) max_x = pts[k][0];
				if (pts[k][1] < min_y) min_y = pts[k][1];
				if (pts[k][1] > max_y) max_y = pts[k][1];
			}
		}
	}
	if (!(walkable_area > 0.1) || !(max_x > min_x) || !(max_y > min_y))
		return 0;

	/* Adaptive deterministic cell spacing so total tris stay compactly under cap_tris */
	{
		/* Average ~2.2 tris per cell after biome density filter */
		double desired_cells = (double)cap_tris / 2.6;
		cell_sz = (float)sqrt(walkable_area / fmax(desired_cells, 1.0));
		if (cell_sz < 0.45f)
			cell_sz = 0.45f;
		if (cell_sz > 2.4f)
			cell_sz = 2.4f;
	}
	inv_span_x = 4.0f / fmaxf(max_x - min_x, 1.0f);
	inv_span_y = 4.0f / fmaxf(max_y - min_y, 1.0f);

	/* Pass 2: deterministic XY cell-over-triangle placement */
	for (t = 0u; t < bsp->tri_count && total_tris + 8u <= cap_tris; t++)
	{
		uint32_t i0, i1, i2;
		const float *p0, *p1, *p2;
		float e1x, e1y, e1z, e2x, e2y, e2z, fx, fy, fz, flen;
		float tx0, tx1, ty0, ty1, det;
		int32_t gx0, gx1, gy0, gy1, gx, gy;
		uint16_t tri_mat;

		if (!bsp->tri_is_ground[t])
			continue;
		i0 = bsp->indices[t * 3u + 0u];
		i1 = bsp->indices[t * 3u + 1u];
		i2 = bsp->indices[t * 3u + 2u];
		p0 = &bsp->positions[i0 * 3u];
		p1 = &bsp->positions[i1 * 3u];
		p2 = &bsp->positions[i2 * 3u];
		e1x = p1[0] - p0[0]; e1y = p1[1] - p0[1]; e1z = p1[2] - p0[2];
		e2x = p2[0] - p0[0]; e2y = p2[1] - p0[1]; e2z = p2[2] - p0[2];
		fx = e1y * e2z - e1z * e2y;
		fy = e1z * e2x - e1x * e2z;
		fz = e1x * e2y - e1y * e2x;
		flen = sqrtf(fx * fx + fy * fy + fz * fz);
		if (!(flen > 1.0e-8f) || fabsf(fz) < 0.70f * flen)
			continue;
		if (fz < 0.0f)
		{
			fx = -fx;
			fy = -fy;
			fz = -fz;
		}
		det = e1x * e2y - e1y * e2x;
		if (fabsf(det) < 1.0e-8f)
			continue;

		tx0 = fminf(p0[0], fminf(p1[0], p2[0]));
		tx1 = fmaxf(p0[0], fmaxf(p1[0], p2[0]));
		ty0 = fminf(p0[1], fminf(p1[1], p2[1]));
		ty1 = fmaxf(p0[1], fmaxf(p1[1], p2[1]));
		gx0 = (int32_t)floorf(tx0 / cell_sz);
		gx1 = (int32_t)floorf(tx1 / cell_sz);
		gy0 = (int32_t)floorf(ty0 / cell_sz);
		gy1 = (int32_t)floorf(ty1 / cell_sz);
		tri_mat = bsp->tri_materials[t];

		for (gy = gy0; gy <= gy1 && total_tris + 8u <= cap_tris; gy++)
		{
			for (gx = gx0; gx <= gx1 && total_tris + 8u <= cap_tris; gx++)
			{
				float jx = terrain_hash01(gx, gy, 701u);
				float jy = terrain_hash01(gx, gy, 709u);
				float px = ((float)gx + 0.12f + 0.76f * jx) * cell_sz;
				float py = ((float)gy + 0.12f + 0.76f * jy) * cell_sz;
				float rx = px - p0[0], ry = py - p0[1];
				float bu = (rx * e2y - ry * e2x) / det;
				float bv = (e1x * ry - e1y * rx) / det;
				float bw, pz, pos[3], surf_n[3];
				float roll, var, yaw, patch;
				int cx_i, cy_i, blocked = 0;
				uint32_t r, chunk_id;

				if (bu < 0.0f || bv < 0.0f || bu + bv > 1.0f)
					continue;
				bw = 1.0f - bu - bv;
				pz = bw * p0[2] + bu * p1[2] + bv * p2[2];
				pos[0] = px; pos[1] = py; pos[2] = pz;

				/* Exclude grounded boulder footprints (+0.18 wu clearance) */
				for (r = 0u; r < rock_count; r++)
				{
					float dx = px - rocks[r].cx;
					float dy = py - rocks[r].cy;
					float rr = rocks[r].radius + 0.18f;
					if (fabsf(dx) < rr && fabsf(dy) < rr &&
						fabsf(pz - rocks[r].cz) < rocks[r].radius + 2.5f &&
						dx * dx + dy * dy < rr * rr)
					{
						blocked = 1;
						break;
					}
				}
				if (blocked)
					continue;

				surf_n[0] = fx / flen;
				surf_n[1] = fy / flen;
				surf_n[2] = fz / flen;

				roll = terrain_hash01(gx, gy, 719u);
				var = terrain_hash01(gx, gy, 727u);
				yaw = terrain_hash01(gx, gy, 733u) * (2.0f * (float)M_PI);
				patch = terrain_noise2(px * 0.14f, py * 0.14f, 743u);

				cx_i = (int)((px - min_x) * inv_span_x);
				cy_i = (int)((py - min_y) * inv_span_y);
				if (cx_i < 0) cx_i = 0;
				if (cx_i > 3) cx_i = 3;
				if (cy_i < 0) cy_i = 0;
				if (cy_i > 3) cy_i = 3;
				chunk_id = (uint32_t)(cy_i * 4 + cx_i);

				{
					int is_grass_shader = (tri_mat < 4096u && mat_grass_hint[tri_mat]);
					int emit_kind = 0; /* 0=none, 1=pebble, 2=shell, 3=grass, 4=scree */

					switch (biome)
					{
					case XGPU_SCENERY_ROCK_BEACH:
						if ((is_grass_shader || (patch > 0.28f && surf_n[2] > 0.80f)) && roll < 0.34f)
							emit_kind = 3;
						else if (roll < 0.22f)
							emit_kind = 1;
						else if (roll < 0.32f)
							emit_kind = 2;
						break;
					case XGPU_SCENERY_ROCK_DESERT:
						if ((is_grass_shader || patch > 0.16f) && roll < 0.30f)
							emit_kind = 3;
						else if (roll < 0.26f)
							emit_kind = 1;
						break;
					case XGPU_SCENERY_ROCK_FOREST:
						if ((is_grass_shader || patch > -0.10f) && roll < 0.42f)
							emit_kind = 3;
						else if (roll < 0.20f)
							emit_kind = 1;
						break;
					case XGPU_SCENERY_ROCK_SNOW:
						if (patch > 0.05f && roll < 0.22f)
							emit_kind = 4;
						else if (roll < 0.10f)
							emit_kind = 1;
						break;
					case XGPU_SCENERY_ROCK_VOLCANIC:
						if (roll < 0.28f)
							emit_kind = 4;
						else if (roll < 0.36f)
							emit_kind = 1;
						break;
					default:
						if (roll < 0.20f)
							emit_kind = 1;
						break;
					}

					if (emit_kind == 1) /* Weathered stone / pebble */
					{
						float rad = 0.010f + 0.018f * var * var;
						float ay = 0.62f + 0.40f * terrain_hash01(gx, gy, 751u);
						float az = 0.36f + 0.32f * terrain_hash01(gx, gy, 757u);
						uint32_t hseed = terrain_hash_2i(gx, gy, 809u);
						float tint[3];
						if (biome == XGPU_SCENERY_ROCK_BEACH)
						{
							tint[0] = 0.50f + 0.20f * var;
							tint[1] = 0.46f + 0.18f * var;
							tint[2] = 0.38f + 0.16f * var;
						}
						else if (biome == XGPU_SCENERY_ROCK_DESERT)
						{
							tint[0] = 0.34f + 0.16f * var;
							tint[1] = 0.22f + 0.11f * var;
							tint[2] = 0.14f + 0.07f * var;
						}
						else if (biome == XGPU_SCENERY_ROCK_FOREST)
						{
							tint[0] = 0.18f + 0.10f * var;
							tint[1] = 0.20f + 0.10f * var;
							tint[2] = 0.17f + 0.09f * var;
						}
						else
						{
							tint[0] = 0.26f + 0.14f * var;
							tint[1] = 0.27f + 0.14f * var;
							tint[2] = 0.29f + 0.14f * var;
						}
						if (clutter_emit_weathered_stone(&builders[chunk_id], pos, surf_n, rad, ay, az, yaw,
							tint, 0.0f, hseed, 5, XGPU_TERRAIN_CLUTTER_MAT_PEBBLE))
							total_tris += 13u;
					}
					else if (emit_kind == 2) /* Shell chip */
					{
						float rad = 0.014f + 0.018f * var;
						float ay = 0.78f + 0.22f * terrain_hash01(gx, gy, 761u);
						float az = 0.20f + 0.12f * terrain_hash01(gx, gy, 769u);
						uint32_t hseed = terrain_hash_2i(gx, gy, 811u);
						float tint[3] = {
							0.74f + 0.18f * var,
							0.68f + 0.16f * var,
							0.58f + 0.14f * var
						};
						if (clutter_emit_weathered_stone(&builders[chunk_id], pos, surf_n, rad, ay, az, yaw,
							tint, 0.33f, hseed, 5, XGPU_TERRAIN_CLUTTER_MAT_SHELL))
							total_tris += 13u;
					}
					else if (emit_kind == 3) /* 3D tapered curved grass tuft */
					{
						float gh = (biome == XGPU_SCENERY_ROCK_FOREST ? 0.042f : 0.028f) + 0.036f * var;
						uint32_t hseed = terrain_hash_2i(gx, gy, 821u);
						float soil_lin[3] = { 0.22f, 0.24f, 0.11f };
						if (clutter_emit_grass_tuft_sota(&builders[chunk_id], pos, surf_n, gh, yaw,
							soil_lin, 0.85f, 0.55f + 0.35f * patch, 0.2f, 0.4f, hseed, 3))
							total_tris += 15u;
					}
					else if (emit_kind == 4) /* Dark scree / volcanic basalt chip */
					{
						float rad = 0.012f + 0.020f * var * var;
						float ay = 0.60f + 0.38f * terrain_hash01(gx, gy, 773u);
						float az = 0.30f + 0.24f * terrain_hash01(gx, gy, 787u);
						uint32_t hseed = terrain_hash_2i(gx, gy, 823u);
						float tint[3] = {
							0.10f + 0.08f * var,
							0.11f + 0.08f * var,
							(biome == XGPU_SCENERY_ROCK_SNOW ? 0.15f : 0.10f) + 0.08f * var
						};
						if (clutter_emit_weathered_stone(&builders[chunk_id], pos, surf_n, rad, ay, az, yaw,
							tint, 1.0f, hseed, 5, XGPU_TERRAIN_CLUTTER_MAT_SCREE))
							total_tris += 13u;
					}
				}
			}
		}
	}

	/* Compact non-empty chunks, compute face normals and tight bounding spheres */
	for (c = 0u; c < XGPU_TERRAIN_CLUTTER_MAX_CHUNKS; c++)
	{
		struct clutter_builder *cb = &builders[c];
		struct xgpu_terrain_clutter_chunk_mesh *dst;
		float lo[3] = { FLT_MAX, FLT_MAX, FLT_MAX };
		float hi[3] = { -FLT_MAX, -FLT_MAX, -FLT_MAX };
		float ctr[3], r2 = 0.0f;
		uint32_t v;

		if (cb->t_count == 0u)
		{
			clutter_builder_free(cb);
			continue;
		}
		dst = &out->chunks[out->chunk_count];
		dst->face_normals = (uint32_t *)malloc((size_t)cb->t_count * sizeof(uint32_t));
		if (!dst->face_normals)
		{
			clutter_builder_free(cb);
			continue;
		}
		for (v = 0u; v < cb->v_count; v++)
		{
			const float *p = &cb->pos[v * 3u];
			if (p[0] < lo[0]) lo[0] = p[0];
			if (p[1] < lo[1]) lo[1] = p[1];
			if (p[2] < lo[2]) lo[2] = p[2];
			if (p[0] > hi[0]) hi[0] = p[0];
			if (p[1] > hi[1]) hi[1] = p[1];
			if (p[2] > hi[2]) hi[2] = p[2];
		}
		ctr[0] = 0.5f * (lo[0] + hi[0]);
		ctr[1] = 0.5f * (lo[1] + hi[1]);
		ctr[2] = 0.5f * (lo[2] + hi[2]);
		for (v = 0u; v < cb->v_count; v++)
		{
			float dx = cb->pos[v * 3u + 0u] - ctr[0];
			float dy = cb->pos[v * 3u + 1u] - ctr[1];
			float dz = cb->pos[v * 3u + 2u] - ctr[2];
			float d2 = dx * dx + dy * dy + dz * dz;
			if (d2 > r2)
				r2 = d2;
		}
		for (t = 0u; t < cb->t_count; t++)
		{
			uint32_t i0 = cb->idx[t * 3u + 0u];
			uint32_t i1 = cb->idx[t * 3u + 1u];
			uint32_t i2 = cb->idx[t * 3u + 2u];
			dst->face_normals[t] = terrain_face_normal_oct16(
				&cb->pos[i0 * 3u], &cb->pos[i1 * 3u], &cb->pos[i2 * 3u], cb->attr[i0].normal);
		}
		dst->positions = cb->pos; cb->pos = NULL;
		dst->attrs = cb->attr; cb->attr = NULL;
		dst->indices = cb->idx; cb->idx = NULL;
		dst->tri_materials = cb->mat; cb->mat = NULL;
		dst->vertex_count = cb->v_count;
		dst->tri_count = cb->t_count;
		dst->centre[0] = ctr[0];
		dst->centre[1] = ctr[1];
		dst->centre[2] = ctr[2];
		dst->radius = sqrtf(r2);
		out->total_tris += cb->t_count;
		out->chunk_count++;
		clutter_builder_free(cb);
	}
	return out->chunk_count > 0u ? 1 : 0;
}

/* ---------- Host runtime state (non-standalone builds) */
#ifndef XGPU_TERRAIN_STANDALONE

static int terrain_env_enabled(const char *var_name)
{
	const char *val = getenv(var_name);
	return !(val && strcmp(val, "0") == 0);
}

int xgpu_vulkan_terrain_enabled(void)
{
	return terrain_env_enabled("HALO_SCENERY_TERRAIN");
}

int xgpu_vulkan_terrain_clutter_enabled(void)
{
	return terrain_env_enabled("HALO_SCENERY_CLUTTER");
}

static void terrain_fold_shader(const char *src, char *dst, size_t dst_sz)
{
	size_t i = 0u;

	if (!dst || !dst_sz)
		return;
	if (src)
	{
		for (; src[i] && i + 1u < dst_sz; i++)
		{
			char c = src[i];
			dst[i] = (c == '\\') ? '/' : (char)tolower((unsigned char)c);
		}
	}
	dst[i] = '\0';
}

#define TERRAIN_MAX_BASE_TEX 16u

struct terrain_ground_tri
{
	float p0[3], p1[3], p2[3];
	float uv0[2], uv1[2], uv2[2];
	float fn[3];
	float det;
	float x0, x1, y0, y1;
	uint16_t mat;
	uint8_t is_grass_name;
	uint8_t pad;
};

struct terrain_base_tex_entry
{
	uint16_t mat;
	uint8_t has_blend_a;
	uint8_t valid;
	uint32_t width;
	uint32_t height;
	uint8_t *rgba;
};

struct terrain_ring_slot
{
	int valid;
	int32_t tx, ty;
};

static struct
{
	/* Pristine snapshot of original BSP mesh in host RAM (so a second pass once rocks arrive
	 * displaces cleanly from the pristine BSP with zero double-displacement). */
	uint32_t orig_bsp_id;
	uint32_t orig_corners_at;
	uint32_t orig_vertex_count;
	uint32_t orig_tri_count;
	uint32_t orig_opaque_count;
	float *orig_positions;
	struct xgpu_terrain_rt_vertex *orig_attrs;
	uint32_t *orig_indices;
	uint16_t *orig_tri_materials;
	uint16_t *orig_tri_clusters;

	/* Last built key */
	int built;
	int built_with_rocks;
	uint32_t built_bsp_id;
	uint32_t built_corners_at;
	uint32_t built_tri_count;
	uint32_t built_rock_count;
	uint32_t built_mat_gen;
	uint32_t published_corners_at;
	uint32_t biome;

	/* Mode 0 displaced terrain canonical shader groups */
	struct xgpu_terrain_draw_group groups[XGPU_TERRAIN_MAX_GROUPS];
	uint32_t group_count;
	int16_t mat_to_group[4096];

	/* Mode 0 clutter chunk draw descriptors (indexed by ring slot 0..15) */
	struct xgpu_terrain_clutter_draw clutter[XGPU_TERRAIN_CLUTTER_MAX_CHUNKS];
	uint32_t clutter_count;

	/* Spatial grid over displaced walkable ground triangles (built once per BSP) */
	struct terrain_ground_tri *ground_tris;
	uint32_t ground_tri_count;
	float grid_min_x, grid_min_y, grid_cell_sz;
	uint32_t grid_w, grid_h;
	uint32_t *grid_offsets;
	uint32_t *grid_tri_ids;
	struct xgpu_scenery_rock_footprint rocks[XGPU_TERRAIN_MAX_ROCKS];
	uint32_t rock_count;

	/* Cached CPU RGBA copies of ground shader stage0 base maps (exact dirt-vs-grass mask & RGB tint) */
	struct terrain_base_tex_entry base_tex[TERRAIN_MAX_BASE_TEX];
	uint32_t base_tex_count;
	int8_t mat_to_base_tex[4096];
	uint8_t mat_used_ground[4096];

	/* 4x4 toroidal camera-centered streaming clutter ring */
	int ring_cam_valid;
	int32_t ring_cx, ring_cy;
	struct terrain_ring_slot ring_slots[XGPU_TERRAIN_CLUTTER_MAX_CHUNKS];
} g_terrain;

static void terrain_free_ground_grid(void)
{
	uint32_t i;

	free(g_terrain.ground_tris);
	free(g_terrain.grid_offsets);
	free(g_terrain.grid_tri_ids);
	g_terrain.ground_tris = NULL;
	g_terrain.grid_offsets = NULL;
	g_terrain.grid_tri_ids = NULL;
	g_terrain.ground_tri_count = 0u;
	g_terrain.grid_w = 0u;
	g_terrain.grid_h = 0u;
	g_terrain.rock_count = 0u;
	for (i = 0u; i < TERRAIN_MAX_BASE_TEX; i++)
	{
		free(g_terrain.base_tex[i].rgba);
		g_terrain.base_tex[i].rgba = NULL;
		g_terrain.base_tex[i].valid = 0u;
	}
	g_terrain.base_tex_count = 0u;
	memset(g_terrain.mat_to_base_tex, -1, sizeof(g_terrain.mat_to_base_tex));
	memset(g_terrain.mat_used_ground, 0, sizeof(g_terrain.mat_used_ground));
	g_terrain.ring_cam_valid = 0;
	memset(g_terrain.ring_slots, 0, sizeof(g_terrain.ring_slots));
}

static void terrain_free_pristine(void)
{
	free(g_terrain.orig_positions);
	free(g_terrain.orig_attrs);
	free(g_terrain.orig_indices);
	free(g_terrain.orig_tri_materials);
	free(g_terrain.orig_tri_clusters);
	g_terrain.orig_positions = NULL;
	g_terrain.orig_attrs = NULL;
	g_terrain.orig_indices = NULL;
	g_terrain.orig_tri_materials = NULL;
	g_terrain.orig_tri_clusters = NULL;
	g_terrain.orig_bsp_id = 0u;
	g_terrain.orig_corners_at = 0u;
	g_terrain.orig_vertex_count = 0u;
	g_terrain.orig_tri_count = 0u;
	g_terrain.orig_opaque_count = 0u;
}

void xgpu_vulkan_terrain_reset(void)
{
	terrain_free_pristine();
	terrain_free_ground_grid();
	g_terrain.built = 0;
	g_terrain.built_with_rocks = 0;
	g_terrain.built_bsp_id = 0u;
	g_terrain.built_corners_at = 0u;
	g_terrain.built_tri_count = 0u;
	g_terrain.built_rock_count = 0u;
	g_terrain.built_mat_gen = 0u;
	g_terrain.published_corners_at = 0u;
	g_terrain.biome = XGPU_SCENERY_ROCK_BEACH;
	g_terrain.group_count = 0u;
	g_terrain.clutter_count = 0u;
	memset(g_terrain.groups, 0, sizeof(g_terrain.groups));
	memset(g_terrain.clutter, 0, sizeof(g_terrain.clutter));
	memset(g_terrain.mat_to_group, -1, sizeof(g_terrain.mat_to_group));
}

/* Build 2D uniform CSR spatial index over displaced walkable ground triangles (runs once per BSP). */
static void terrain_build_ground_grid(const struct xgpu_terrain_mesh_output *bsp,
	const char *const *mat_names, const struct xgpu_scenery_rock_footprint *rocks, uint32_t rock_count)
{
	uint32_t t, count = 0u, cell_total, total_refs = 0u, c;
	float min_x = FLT_MAX, min_y = FLT_MAX, max_x = -FLT_MAX, max_y = -FLT_MAX;
	float cell_sz = XGPU_TERRAIN_CLUTTER_TILE_SIZE;
	uint32_t gw, gh;
	uint32_t *write_pos = NULL;

	terrain_free_ground_grid();
	if (!bsp || !bsp->tri_is_ground || !bsp->tri_count)
		return;

	/* Pass 1: count walkable clutter-eligible triangles (slope <= ~45 deg) and measure XY bounds */
	for (t = 0u; t < bsp->tri_count; t++)
	{
		uint32_t i0, i1, i2;
		const float *p0, *p1, *p2;
		float e1x, e1y, e1z, e2x, e2y, e2z, fx, fy, fz, flen, det;

		if (!bsp->tri_is_ground[t])
			continue;
		i0 = bsp->indices[t * 3u + 0u];
		i1 = bsp->indices[t * 3u + 1u];
		i2 = bsp->indices[t * 3u + 2u];
		p0 = &bsp->positions[i0 * 3u];
		p1 = &bsp->positions[i1 * 3u];
		p2 = &bsp->positions[i2 * 3u];
		e1x = p1[0] - p0[0]; e1y = p1[1] - p0[1]; e1z = p1[2] - p0[2];
		e2x = p2[0] - p0[0]; e2y = p2[1] - p0[1]; e2z = p2[2] - p0[2];
		fx = e1y * e2z - e1z * e2y;
		fy = e1z * e2x - e1x * e2z;
		fz = e1x * e2y - e1y * e2x;
		flen = sqrtf(fx * fx + fy * fy + fz * fz);
		det = e1x * e2y - e1y * e2x;
		if (!(flen > 1.0e-8f) || fabsf(fz) < 0.70f * flen || fabsf(det) < 1.0e-8f)
			continue;
		{
			const float *pts[3] = { p0, p1, p2 };
			int k;
			for (k = 0; k < 3; k++)
			{
				if (pts[k][0] < min_x) min_x = pts[k][0];
				if (pts[k][0] > max_x) max_x = pts[k][0];
				if (pts[k][1] < min_y) min_y = pts[k][1];
				if (pts[k][1] > max_y) max_y = pts[k][1];
			}
		}
		count++;
	}
	if (!count || !(max_x > min_x) || !(max_y > min_y))
		return;

	g_terrain.ground_tris = (struct terrain_ground_tri *)malloc((size_t)count * sizeof(*g_terrain.ground_tris));
	if (!g_terrain.ground_tris)
		return;

	/* Populate ground triangles */
	{
		uint32_t wi = 0u;
		for (t = 0u; t < bsp->tri_count && wi < count; t++)
		{
			uint32_t i0, i1, i2;
			const float *p0, *p1, *p2;
			float e1x, e1y, e1z, e2x, e2y, e2z, fx, fy, fz, flen, det;
			struct terrain_ground_tri *gt;
			uint16_t mat;

			if (!bsp->tri_is_ground[t])
				continue;
			i0 = bsp->indices[t * 3u + 0u];
			i1 = bsp->indices[t * 3u + 1u];
			i2 = bsp->indices[t * 3u + 2u];
			p0 = &bsp->positions[i0 * 3u];
			p1 = &bsp->positions[i1 * 3u];
			p2 = &bsp->positions[i2 * 3u];
			e1x = p1[0] - p0[0]; e1y = p1[1] - p0[1]; e1z = p1[2] - p0[2];
			e2x = p2[0] - p0[0]; e2y = p2[1] - p0[1]; e2z = p2[2] - p0[2];
			fx = e1y * e2z - e1z * e2y;
			fy = e1z * e2x - e1x * e2z;
			fz = e1x * e2y - e1y * e2x;
			flen = sqrtf(fx * fx + fy * fy + fz * fz);
			det = e1x * e2y - e1y * e2x;
			if (!(flen > 1.0e-8f) || fabsf(fz) < 0.70f * flen || fabsf(det) < 1.0e-8f)
				continue;
			if (fz < 0.0f) { fx = -fx; fy = -fy; fz = -fz; }

			gt = &g_terrain.ground_tris[wi++];
			gt->p0[0] = p0[0]; gt->p0[1] = p0[1]; gt->p0[2] = p0[2];
			gt->p1[0] = p1[0]; gt->p1[1] = p1[1]; gt->p1[2] = p1[2];
			gt->p2[0] = p2[0]; gt->p2[1] = p2[1]; gt->p2[2] = p2[2];
			gt->uv0[0] = bsp->attrs[i0].uv[0]; gt->uv0[1] = bsp->attrs[i0].uv[1];
			gt->uv1[0] = bsp->attrs[i1].uv[0]; gt->uv1[1] = bsp->attrs[i1].uv[1];
			gt->uv2[0] = bsp->attrs[i2].uv[0]; gt->uv2[1] = bsp->attrs[i2].uv[1];
			gt->fn[0] = fx / flen; gt->fn[1] = fy / flen; gt->fn[2] = fz / flen;
			gt->det = det;
			gt->x0 = fminf(p0[0], fminf(p1[0], p2[0]));
			gt->x1 = fmaxf(p0[0], fmaxf(p1[0], p2[0]));
			gt->y0 = fminf(p0[1], fminf(p1[1], p2[1]));
			gt->y1 = fmaxf(p0[1], fmaxf(p1[1], p2[1]));
			mat = bsp->tri_materials[t];
			gt->mat = mat;
			gt->is_grass_name = (mat < 4096u && mat_names && mat_names[mat] &&
				(clutter_shader_has_word(mat_names[mat], "grass") ||
				 clutter_shader_has_word(mat_names[mat], "moss"))) ? 1u : 0u;
			gt->pad = 0u;
			if (mat < 4096u)
				g_terrain.mat_used_ground[mat] = 1u;
		}
		g_terrain.ground_tri_count = wi;
	}

	/* Choose cell size so grid stays <= 256 x 256 cells */
	{
		float span = fmaxf(max_x - min_x, max_y - min_y);
		if (span / cell_sz > 255.0f)
			cell_sz = span / 255.0f;
	}
	gw = (uint32_t)floorf((max_x - min_x) / cell_sz) + 1u;
	gh = (uint32_t)floorf((max_y - min_y) / cell_sz) + 1u;
	if (gw > 256u) gw = 256u;
	if (gh > 256u) gh = 256u;
	cell_total = gw * gh;

	g_terrain.grid_offsets = (uint32_t *)calloc((size_t)cell_total + 1u, sizeof(uint32_t));
	write_pos = (uint32_t *)calloc((size_t)cell_total, sizeof(uint32_t));
	if (!g_terrain.grid_offsets || !write_pos)
	{
		free(write_pos);
		terrain_free_ground_grid();
		return;
	}

	/* Count triangle references per grid cell */
	for (t = 0u; t < g_terrain.ground_tri_count; t++)
	{
		const struct terrain_ground_tri *gt = &g_terrain.ground_tris[t];
		int32_t cx0 = (int32_t)floorf((gt->x0 - min_x) / cell_sz);
		int32_t cx1 = (int32_t)floorf((gt->x1 - min_x) / cell_sz);
		int32_t cy0 = (int32_t)floorf((gt->y0 - min_y) / cell_sz);
		int32_t cy1 = (int32_t)floorf((gt->y1 - min_y) / cell_sz);
		int32_t cx, cy;

		if (cx0 < 0) cx0 = 0;
		if (cy0 < 0) cy0 = 0;
		if (cx1 >= (int32_t)gw) cx1 = (int32_t)gw - 1;
		if (cy1 >= (int32_t)gh) cy1 = (int32_t)gh - 1;
		for (cy = cy0; cy <= cy1; cy++)
			for (cx = cx0; cx <= cx1; cx++)
				g_terrain.grid_offsets[(uint32_t)cy * gw + (uint32_t)cx + 1u]++;
	}
	for (c = 0u; c < cell_total; c++)
	{
		total_refs += g_terrain.grid_offsets[c + 1u];
		g_terrain.grid_offsets[c + 1u] = total_refs;
		write_pos[c] = g_terrain.grid_offsets[c];
	}
	g_terrain.grid_tri_ids = (uint32_t *)malloc((size_t)(total_refs ? total_refs : 1u) * sizeof(uint32_t));
	if (!g_terrain.grid_tri_ids)
	{
		free(write_pos);
		terrain_free_ground_grid();
		return;
	}
	for (t = 0u; t < g_terrain.ground_tri_count; t++)
	{
		const struct terrain_ground_tri *gt = &g_terrain.ground_tris[t];
		int32_t cx0 = (int32_t)floorf((gt->x0 - min_x) / cell_sz);
		int32_t cx1 = (int32_t)floorf((gt->x1 - min_x) / cell_sz);
		int32_t cy0 = (int32_t)floorf((gt->y0 - min_y) / cell_sz);
		int32_t cy1 = (int32_t)floorf((gt->y1 - min_y) / cell_sz);
		int32_t cx, cy;

		if (cx0 < 0) cx0 = 0;
		if (cy0 < 0) cy0 = 0;
		if (cx1 >= (int32_t)gw) cx1 = (int32_t)gw - 1;
		if (cy1 >= (int32_t)gh) cy1 = (int32_t)gh - 1;
		for (cy = cy0; cy <= cy1; cy++)
			for (cx = cx0; cx <= cx1; cx++)
			{
				uint32_t ci = (uint32_t)cy * gw + (uint32_t)cx;
				g_terrain.grid_tri_ids[write_pos[ci]++] = t;
			}
	}
	free(write_pos);

	g_terrain.grid_min_x = min_x;
	g_terrain.grid_min_y = min_y;
	g_terrain.grid_cell_sz = cell_sz;
	g_terrain.grid_w = gw;
	g_terrain.grid_h = gh;
	if (rocks && rock_count > 0u)
	{
		if (rock_count > XGPU_TERRAIN_MAX_ROCKS)
			rock_count = XGPU_TERRAIN_MAX_ROCKS;
		memcpy(g_terrain.rocks, rocks, (size_t)rock_count * sizeof(*rocks));
		g_terrain.rock_count = rock_count;
	}
}

void xgpu_vulkan_terrain_capture_bsp(uint32_t bsp_id, uint32_t orig_corners_at, uint32_t orig_tri_count,
	const uint32_t *hit_words, uint32_t hit_used, uint32_t hit_mesh_base, uint32_t clusters_at)
{
	const uint32_t *record;
	uint32_t corners_at, attrs_at, mats_at, opaque_count, positions_at, vertex_count, t;

	if (!bsp_id || !orig_corners_at || !orig_tri_count || !hit_words)
		return;
	if (g_terrain.orig_bsp_id == bsp_id && g_terrain.orig_positions != NULL &&
		(g_terrain.orig_corners_at == orig_corners_at ||
		 (g_terrain.published_corners_at != 0u && g_terrain.published_corners_at == orig_corners_at)))
		return;

	if (hit_mesh_base + bsp_id * 4u + 4u > hit_used)
		return;
	record = hit_words + hit_mesh_base + bsp_id * 4u;
	corners_at = record[0];
	attrs_at = record[1];
	mats_at = record[2];
	opaque_count = record[3];
	if (!corners_at || !attrs_at || !mats_at || attrs_at < corners_at || mats_at < attrs_at)
		return;
	if ((attrs_at - corners_at) != orig_tri_count * 3u)
		return;
	if (((mats_at - attrs_at) % 6u) != 0u)
		return;
	vertex_count = (mats_at - attrs_at) / 6u;
	positions_at = mats_at + (orig_tri_count + 1u) / 2u;
	if (!vertex_count || positions_at + vertex_count * 3u > hit_used)
		return;

	terrain_free_pristine();
	g_terrain.orig_positions = (float *)malloc((size_t)vertex_count * 3u * sizeof(float));
	g_terrain.orig_attrs = (struct xgpu_terrain_rt_vertex *)malloc((size_t)vertex_count * sizeof(*g_terrain.orig_attrs));
	g_terrain.orig_indices = (uint32_t *)malloc((size_t)orig_tri_count * 3u * sizeof(uint32_t));
	g_terrain.orig_tri_materials = (uint16_t *)malloc((size_t)orig_tri_count * sizeof(uint16_t));
	if (clusters_at && clusters_at + (orig_tri_count + 1u) / 2u <= hit_used)
		g_terrain.orig_tri_clusters = (uint16_t *)malloc((size_t)orig_tri_count * sizeof(uint16_t));

	if (!g_terrain.orig_positions || !g_terrain.orig_attrs || !g_terrain.orig_indices ||
		!g_terrain.orig_tri_materials)
	{
		terrain_free_pristine();
		return;
	}

	memcpy(g_terrain.orig_positions, hit_words + positions_at, (size_t)vertex_count * 3u * sizeof(float));
	memcpy(g_terrain.orig_attrs, hit_words + attrs_at, (size_t)vertex_count * sizeof(*g_terrain.orig_attrs));
	memcpy(g_terrain.orig_indices, hit_words + corners_at, (size_t)orig_tri_count * 3u * sizeof(uint32_t));
	for (t = 0u; t < orig_tri_count; t++)
	{
		uint32_t w = hit_words[mats_at + (t >> 1)];
		g_terrain.orig_tri_materials[t] = (uint16_t)((w >> ((t & 1u) << 4)) & 0xFFFFu);
	}
	if (g_terrain.orig_tri_clusters)
	{
		for (t = 0u; t < orig_tri_count; t++)
		{
			uint32_t w = hit_words[clusters_at + (t >> 1)];
			g_terrain.orig_tri_clusters[t] = (uint16_t)((w >> ((t & 1u) << 4)) & 0xFFFFu);
		}
	}
	g_terrain.orig_bsp_id = bsp_id;
	g_terrain.orig_corners_at = corners_at;
	g_terrain.orig_vertex_count = vertex_count;
	g_terrain.orig_tri_count = orig_tri_count;
	g_terrain.orig_opaque_count = opaque_count <= orig_tri_count ? opaque_count : orig_tri_count;
	g_terrain.built = 0;
	g_terrain.built_with_rocks = 0;
	g_terrain.published_corners_at = 0u;
	memset(g_terrain.mat_to_group, -1, sizeof(g_terrain.mat_to_group));
	g_terrain.group_count = 0u;
	g_terrain.clutter_count = 0u;
}

int xgpu_vulkan_terrain_needs_build(uint32_t bsp_id, uint32_t rock_count, uint32_t mat_gen)
{
	if (!xgpu_vulkan_terrain_enabled())
		return 0;
	if (!bsp_id || g_terrain.orig_bsp_id != bsp_id || !g_terrain.orig_positions)
		return 0;
	if (!g_terrain.built)
		return 1;
	if (g_terrain.built_bsp_id != bsp_id ||
		g_terrain.built_corners_at != g_terrain.orig_corners_at ||
		g_terrain.built_tri_count != g_terrain.orig_tri_count ||
		g_terrain.built_mat_gen != mat_gen)
		return 1;
	if (!g_terrain.built_with_rocks && rock_count > 0u)
		return 1;
	return 0;
}

int xgpu_vulkan_terrain_build(uint32_t bsp_id, uint32_t mat_gen,
	struct xgpu_terrain_mesh_output *out_bsp,
	struct xgpu_terrain_clutter_output *out_clutter,
	uint32_t *out_biome)
{
	struct xgpu_scenery_rock_footprint rocks[XGPU_TERRAIN_MAX_ROCKS];
	const char *mat_names[4096];
	uint8_t mat_is_ground[4096];
	uint32_t rock_count, m, biome;
	struct xgpu_terrain_mesh_input in;
	int has_ground = 0;

	if (out_bsp)
		memset(out_bsp, 0, sizeof(*out_bsp));
	if (out_clutter)
		memset(out_clutter, 0, sizeof(*out_clutter));
	if (out_biome)
		*out_biome = XGPU_SCENERY_ROCK_BEACH;
	if (!xgpu_vulkan_terrain_enabled() || !bsp_id || g_terrain.orig_bsp_id != bsp_id || !g_terrain.orig_positions)
		return 0;

	rock_count = xgpu_vulkan_scenery_get_rocks(rocks, XGPU_TERRAIN_MAX_ROCKS);
	for (m = 0u; m < 4096u; m++)
	{
		const char *nm = xgpu_vulkan_lt2_material_name(m);
		mat_names[m] = (nm && nm[0]) ? nm : NULL;
		mat_is_ground[m] = (nm && nm[0] && xgpu_vulkan_scenery_is_ground_shader(nm)) ? 1u : 0u;
		if (mat_is_ground[m])
			has_ground = 1;
	}
	biome = xgpu_vulkan_scenery_detect_map_biome(mat_names, 4096u);
	if (biome == UINT32_MAX)
		biome = XGPU_SCENERY_ROCK_BEACH;

	/* Record build key even if no ground triangles exist so we never retry every frame */
	g_terrain.built = 1;
	g_terrain.built_with_rocks = (rock_count > 0u) ? 1 : 0;
	g_terrain.built_bsp_id = bsp_id;
	g_terrain.built_corners_at = g_terrain.orig_corners_at;
	g_terrain.built_tri_count = g_terrain.orig_tri_count;
	g_terrain.built_rock_count = rock_count;
	g_terrain.built_mat_gen = mat_gen;
	g_terrain.biome = biome;
	if (out_biome)
		*out_biome = biome;

	if (!has_ground || !out_bsp)
		return 0;

	memset(&in, 0, sizeof(in));
	in.positions = g_terrain.orig_positions;
	in.attrs = g_terrain.orig_attrs;
	in.vertex_count = g_terrain.orig_vertex_count;
	in.indices = g_terrain.orig_indices;
	in.tri_materials = g_terrain.orig_tri_materials;
	in.tri_clusters = g_terrain.orig_tri_clusters;
	in.tri_count = g_terrain.orig_tri_count;
	in.opaque_count = g_terrain.orig_opaque_count;
	in.mat_is_ground = mat_is_ground;
	in.biome = biome;
	in.rocks = rocks;
	in.rock_count = rock_count;
	in.target_edge = TERRAIN_DEFAULT_EDGE;
	in.max_ground_tris = TERRAIN_DEFAULT_MAX_TRIS;
	{
		const char *env_edge = getenv("HALO_TERRAIN_EDGE");
		if (env_edge && env_edge[0])
		{
			float e = strtof(env_edge, NULL);
			if (e >= 0.25f && e <= 4.0f)
				in.target_edge = e;
		}
	}

	if (!xgpu_terrain_subdivide_and_displace(&in, out_bsp))
		return 0;

	/* Build spatial ground index once per BSP for O(1) camera-centered clutter tile streaming */
	terrain_build_ground_grid(out_bsp, mat_names, rocks, rock_count);

	if (out_clutter && xgpu_vulkan_terrain_clutter_enabled())
	{
		(void)xgpu_terrain_generate_clutter(out_bsp, mat_names, biome,
			rocks, rock_count, TERRAIN_CLUTTER_MAX_TRIS, out_clutter);
	}

	host_logf(HOST_LOG_INFO,
		"vulkan: terrain bsp %u biome=%u rocks=%u edge=%.2f: %u -> %u tris (%u ground, %u grid_tris), %u -> %u verts",
		bsp_id, biome, rock_count, (double)out_bsp->used_target_edge,
		g_terrain.orig_tri_count, out_bsp->tri_count, out_bsp->ground_tri_count,
		g_terrain.ground_tri_count,
		g_terrain.orig_vertex_count, out_bsp->vertex_count);
	return 1;
}

void xgpu_vulkan_terrain_publish_bsp(uint32_t bsp_id, const struct xgpu_terrain_mesh_output *bsp,
	uint32_t bsp_corners_word, uint32_t bsp_positions_word, uint32_t bsp_attributes_word,
	uint32_t (*alloc_hit_words)(uint32_t count, void *ctx),
	void (*write_hit_words)(uint32_t at, const void *words, uint32_t count, void *ctx),
	void *ctx)
{
	char group_names[XGPU_TERRAIN_MAX_GROUPS][256];
	uint32_t group_tri_counts[XGPU_TERRAIN_MAX_GROUPS];
	uint32_t group_offsets[XGPU_TERRAIN_MAX_GROUPS];
	uint32_t group_write[XGPU_TERRAIN_MAX_GROUPS];
	uint32_t group_count = 0u, total_indices = 0u, t, g, base_word;
	uint32_t *flat_indices = NULL;

	(void)bsp_id;
	g_terrain.published_corners_at = bsp_corners_word;
	memset(g_terrain.groups, 0, sizeof(g_terrain.groups));
	memset(g_terrain.mat_to_group, -1, sizeof(g_terrain.mat_to_group));
	g_terrain.group_count = 0u;

	if (!bsp || !bsp->tri_count || !bsp->vertex_count || !alloc_hit_words || !write_hit_words)
		return;

	memset(group_tri_counts, 0, sizeof(group_tri_counts));

	/* 1. Discover unique canonical ground shader names present in subdivided ground triangles */
	for (t = 0u; t < bsp->opaque_count; t++)
	{
		uint16_t mat = bsp->tri_materials[t];
		char folded[256];

		if (!bsp->tri_is_ground[t] || mat >= 4096u)
			continue;
		if (g_terrain.mat_to_group[mat] >= 0)
			continue;
		terrain_fold_shader(xgpu_vulkan_lt2_material_name(mat), folded, sizeof(folded));
		if (!folded[0])
			continue;
		for (g = 0u; g < group_count; g++)
		{
			if (strcmp(group_names[g], folded) == 0)
				break;
		}
		if (g == group_count)
		{
			if (group_count >= XGPU_TERRAIN_MAX_GROUPS)
				continue;
			memcpy(group_names[group_count], folded, sizeof(folded));
			group_count++;
		}
		g_terrain.mat_to_group[mat] = (int16_t)g;
	}
	if (group_count == 0u)
		return;

	/* Also map any other material index sharing the exact same canonical shader name (e.g. other
	 * lightmap pages whose triangles happened to be steeper) so Mode 0 never drops steep banks! */
	for (t = 0u; t < 4096u; t++)
	{
		char folded[256];
		if (g_terrain.mat_to_group[t] >= 0)
			continue;
		terrain_fold_shader(xgpu_vulkan_lt2_material_name(t), folded, sizeof(folded));
		if (!folded[0])
			continue;
		for (g = 0u; g < group_count; g++)
		{
			if (strcmp(group_names[g], folded) == 0)
			{
				g_terrain.mat_to_group[t] = (int16_t)g;
				break;
			}
		}
	}

	/* 2. Count ALL opaque BSP triangles belonging to each ground shader group */
	for (t = 0u; t < bsp->opaque_count; t++)
	{
		uint16_t mat = bsp->tri_materials[t];
		int16_t gi = mat < 4096u ? g_terrain.mat_to_group[mat] : -1;
		if (gi >= 0)
			group_tri_counts[gi]++;
	}
	for (g = 0u; g < group_count; g++)
	{
		group_offsets[g] = total_indices;
		group_write[g] = total_indices;
		total_indices += group_tri_counts[g] * 3u;
	}
	if (total_indices == 0u)
		return;

	flat_indices = (uint32_t *)malloc((size_t)total_indices * sizeof(uint32_t));
	if (!flat_indices)
		return;

	for (t = 0u; t < bsp->opaque_count; t++)
	{
		uint16_t mat = bsp->tri_materials[t];
		int16_t gi = mat < 4096u ? g_terrain.mat_to_group[mat] : -1;
		if (gi >= 0)
		{
			uint32_t dst = group_write[gi];
			flat_indices[dst + 0u] = bsp->indices[t * 3u + 0u];
			flat_indices[dst + 1u] = bsp->indices[t * 3u + 1u];
			flat_indices[dst + 2u] = bsp->indices[t * 3u + 2u];
			group_write[gi] = dst + 3u;
		}
	}

	base_word = alloc_hit_words(total_indices, ctx);
	if (!base_word)
	{
		free(flat_indices);
		memset(g_terrain.mat_to_group, -1, sizeof(g_terrain.mat_to_group));
		return;
	}
	write_hit_words(base_word, flat_indices, total_indices, ctx);
	free(flat_indices);

	for (g = 0u; g < group_count; g++)
	{
		g_terrain.groups[g].corners_word = base_word + group_offsets[g];
		g_terrain.groups[g].positions_word = bsp_positions_word;
		g_terrain.groups[g].attributes_word = bsp_attributes_word;
		g_terrain.groups[g].vertex_count = group_tri_counts[g] * 3u;
		g_terrain.groups[g].max_vertex_index = bsp->vertex_count - 1u;
	}
	g_terrain.group_count = group_count;
}

void xgpu_vulkan_terrain_publish_clutter(const struct xgpu_terrain_clutter_draw *chunks,
	uint32_t count, uint32_t biome)
{
	memset(g_terrain.clutter, 0, sizeof(g_terrain.clutter));
	if (count > XGPU_TERRAIN_CLUTTER_MAX_CHUNKS)
		count = XGPU_TERRAIN_CLUTTER_MAX_CHUNKS;
	if (chunks && count > 0u)
		memcpy(g_terrain.clutter, chunks, (size_t)count * sizeof(*chunks));
	g_terrain.clutter_count = count;
	g_terrain.biome = biome;
}

void xgpu_vulkan_terrain_publish_clutter_slot(uint32_t slot,
	const struct xgpu_terrain_clutter_draw *draw, uint32_t biome)
{
	if (slot >= XGPU_TERRAIN_CLUTTER_MAX_CHUNKS)
		return;
	if (draw)
		g_terrain.clutter[slot] = *draw;
	else
		memset(&g_terrain.clutter[slot], 0, sizeof(g_terrain.clutter[slot]));
	g_terrain.clutter_count = XGPU_TERRAIN_CLUTTER_MAX_CHUNKS;
	g_terrain.biome = biome;
}

int xgpu_vulkan_terrain_ring_ready(uint32_t *out_biome)
{
	if (out_biome)
		*out_biome = g_terrain.biome;
	return (xgpu_vulkan_terrain_clutter_enabled() && g_terrain.built &&
		g_terrain.ground_tri_count > 0u && g_terrain.grid_offsets != NULL) ? 1 : 0;
}

uint32_t xgpu_vulkan_terrain_missing_base_mats(uint16_t *out_mats, uint32_t max_out)
{
	uint32_t m, n = 0u;

	if (!out_mats || !max_out || g_terrain.base_tex_count >= TERRAIN_MAX_BASE_TEX)
		return 0u;
	for (m = 0u; m < 4096u && n < max_out; m++)
	{
		if (g_terrain.mat_used_ground[m] && g_terrain.mat_to_base_tex[m] < 0)
			out_mats[n++] = (uint16_t)m;
	}
	return n;
}

void xgpu_vulkan_terrain_set_base_tex(uint16_t mat, const uint8_t *rgba,
	uint32_t width, uint32_t height, int has_blend_a)
{
	struct terrain_base_tex_entry *e;
	uint8_t *copy;
	size_t bytes;

	if (mat >= 4096u || !rgba || !width || !height || width > 1024u || height > 1024u)
		return;
	if (g_terrain.mat_to_base_tex[mat] >= 0)
		return;
	if (g_terrain.base_tex_count >= TERRAIN_MAX_BASE_TEX)
		return;
	bytes = (size_t)width * (size_t)height * 4u;
	copy = (uint8_t *)malloc(bytes);
	if (!copy)
		return;
	memcpy(copy, rgba, bytes);
	e = &g_terrain.base_tex[g_terrain.base_tex_count];
	e->mat = mat;
	e->has_blend_a = has_blend_a ? 1u : 0u;
	e->valid = 1u;
	e->width = width;
	e->height = height;
	e->rgba = copy;
	g_terrain.mat_to_base_tex[mat] = (int8_t)g_terrain.base_tex_count;
	g_terrain.base_tex_count++;
	/* Invalidate cached ring slots so tiles rebuild cleanly with exact stage0 dirt/grass mask & tint */
	memset(g_terrain.ring_slots, 0, sizeof(g_terrain.ring_slots));
}

void xgpu_vulkan_terrain_ring_defer_slot(uint32_t slot)
{
	if (slot < XGPU_TERRAIN_CLUTTER_MAX_CHUNKS)
		g_terrain.ring_slots[slot].valid = 0;
}

void xgpu_vulkan_terrain_slot_update_free(struct xgpu_terrain_clutter_slot_update *upd)
{
	if (!upd)
		return;
	free(upd->mesh.positions);
	free(upd->mesh.attrs);
	free(upd->mesh.indices);
	free(upd->mesh.tri_materials);
	free(upd->mesh.face_normals);
	memset(&upd->mesh, 0, sizeof(upd->mesh));
}

/* Bilinear wrapped sample of a ground shader's stage0 base texture (matches dust/land.py:37).
 * Returns 1 if exact texture was sampled, 0 if falling back to biome heuristic. */
static int terrain_sample_ground_base(uint16_t mat, uint8_t is_grass_name, float u, float v,
	uint32_t biome, float patch_noise, float out_soil_lin[3], float *out_grass_mask)
{
	int8_t ti = (mat < 4096u) ? g_terrain.mat_to_base_tex[mat] : -1;

	if (ti >= 0 && (uint32_t)ti < g_terrain.base_tex_count && g_terrain.base_tex[ti].valid)
	{
		const struct terrain_base_tex_entry *e = &g_terrain.base_tex[ti];
		int w = (int)e->width, h = (int)e->height;
		float fx = u * (float)w - 0.5f;
		float fy = v * (float)h - 0.5f;
		int ix = (int)floorf(fx), iy = (int)floorf(fy);
		float tx = fx - (float)ix, ty = fy - (float)iy;
		int x0 = ((ix % w) + w) % w, x1 = (x0 + 1) % w;
		int y0 = ((iy % h) + h) % h, y1 = (y0 + 1) % h;
		const uint8_t *p00 = e->rgba + ((size_t)y0 * (size_t)w + (size_t)x0) * 4u;
		const uint8_t *p10 = e->rgba + ((size_t)y0 * (size_t)w + (size_t)x1) * 4u;
		const uint8_t *p01 = e->rgba + ((size_t)y1 * (size_t)w + (size_t)x0) * 4u;
		const uint8_t *p11 = e->rgba + ((size_t)y1 * (size_t)w + (size_t)x1) * 4u;
		float w00 = (1.0f - tx) * (1.0f - ty);
		float w10 = tx * (1.0f - ty);
		float w01 = (1.0f - tx) * ty;
		float w11 = tx * ty;
		float r = (w00 * p00[0] + w10 * p10[0] + w01 * p01[0] + w11 * p11[0]) * (1.0f / 255.0f);
		float g = (w00 * p00[1] + w10 * p10[1] + w01 * p01[1] + w11 * p11[1]) * (1.0f / 255.0f);
		float b = (w00 * p00[2] + w10 * p10[2] + w01 * p01[2] + w11 * p11[2]) * (1.0f / 255.0f);
		float a = (w00 * p00[3] + w10 * p10[3] + w01 * p01[3] + w11 * p11[3]) * (1.0f / 255.0f);
		float r_lin = powf(terrain_clampf(r, 0.0f, 1.0f), 2.2f);
		float g_lin = powf(terrain_clampf(g, 0.0f, 1.0f), 2.2f);
		float b_lin = powf(terrain_clampf(b, 0.0f, 1.0f), 2.2f);

		out_soil_lin[0] = r_lin;
		out_soil_lin[1] = g_lin;
		out_soil_lin[2] = b_lin;
		if (e->has_blend_a)
		{
			/* Exact Halo senv blended mask: 1.0 = dirt/sand, 0.0 = grass (matches dust/land.py) */
			*out_grass_mask = terrain_clampf(1.0f - a, 0.0f, 1.0f);
		}
		else
		{
			float gdom = terrain_smoothstep(0.012f, 0.09f, g_lin - fmaxf(r_lin, b_lin) * 0.90f);
			*out_grass_mask = is_grass_name ? fmaxf(0.85f, gdom) : gdom;
		}
		return 1;
	}

	/* Clean fallback before stage0 base texture arrives */
	if (biome == XGPU_SCENERY_ROCK_BEACH)
	{
		out_soil_lin[0] = 0.42f; out_soil_lin[1] = 0.37f; out_soil_lin[2] = 0.28f;
		*out_grass_mask = is_grass_name ? 0.90f : terrain_smoothstep(0.22f, 0.58f, patch_noise);
	}
	else if (biome == XGPU_SCENERY_ROCK_DESERT)
	{
		out_soil_lin[0] = 0.29f; out_soil_lin[1] = 0.19f; out_soil_lin[2] = 0.11f;
		*out_grass_mask = is_grass_name ? 0.90f : terrain_smoothstep(0.20f, 0.60f, patch_noise) * 0.65f;
	}
	else if (biome == XGPU_SCENERY_ROCK_FOREST)
	{
		out_soil_lin[0] = 0.14f; out_soil_lin[1] = 0.21f; out_soil_lin[2] = 0.08f;
		*out_grass_mask = is_grass_name ? 0.95f : terrain_smoothstep(-0.25f, 0.30f, patch_noise);
	}
	else if (biome == XGPU_SCENERY_ROCK_SNOW)
	{
		out_soil_lin[0] = 0.52f; out_soil_lin[1] = 0.55f; out_soil_lin[2] = 0.60f;
		*out_grass_mask = 0.0f;
	}
	else
	{
		out_soil_lin[0] = 0.14f; out_soil_lin[1] = 0.13f; out_soil_lin[2] = 0.14f;
		*out_grass_mask = 0.0f;
	}
	return 0;
}

/* Query highest walkable ground triangle covering world (px, py) from the tile's candidate list. */
static const struct terrain_ground_tri *terrain_find_ground_at(
	const uint32_t *cand_ids, uint32_t cand_count, float px, float py,
	float *out_z, float *out_u, float *out_v)
{
	const struct terrain_ground_tri *best = NULL;
	float best_z = -FLT_MAX;
	uint32_t i;

	for (i = 0u; i < cand_count; i++)
	{
		const struct terrain_ground_tri *gt = &g_terrain.ground_tris[cand_ids[i]];
		float rx, ry, e1x, e1y, e2x, e2y, bu, bv, bw, z;

		if (px < gt->x0 || px > gt->x1 || py < gt->y0 || py > gt->y1)
			continue;
		rx = px - gt->p0[0];
		ry = py - gt->p0[1];
		e1x = gt->p1[0] - gt->p0[0]; e1y = gt->p1[1] - gt->p0[1];
		e2x = gt->p2[0] - gt->p0[0]; e2y = gt->p2[1] - gt->p0[1];
		bu = (rx * e2y - ry * e2x) / gt->det;
		if (bu < -1.0e-5f || bu > 1.00001f)
			continue;
		bv = (e1x * ry - e1y * rx) / gt->det;
		if (bv < -1.0e-5f || bu + bv > 1.00001f)
			continue;
		bw = 1.0f - bu - bv;
		z = bw * gt->p0[2] + bu * gt->p1[2] + bv * gt->p2[2];
		if (!best || z > best_z)
		{
			best = gt;
			best_z = z;
			*out_z = z;
			*out_u = bw * gt->uv0[0] + bu * gt->uv1[0] + bv * gt->uv2[0];
			*out_v = bw * gt->uv0[1] + bu * gt->uv1[1] + bv * gt->uv2[1];
		}
	}
	return best;
}

/* Deterministic world-space clutter tile builder for tile (tx, ty) covering 2.0 x 2.0 wu (~6m x 6m). */
static void terrain_build_clutter_tile(int32_t tx, int32_t ty, struct xgpu_terrain_clutter_chunk_mesh *out)
{
	enum { MAX_TILE_CAND = 2048, MAX_TILE_ROCKS = 64 };
	uint32_t cand_ids[MAX_TILE_CAND];
	uint32_t cand_count = 0u;
	uint32_t tile_rocks[MAX_TILE_ROCKS];
	uint32_t tile_rock_count = 0u;
	float x0 = (float)tx * XGPU_TERRAIN_CLUTTER_TILE_SIZE;
	float y0 = (float)ty * XGPU_TERRAIN_CLUTTER_TILE_SIZE;
	float x1 = x0 + XGPU_TERRAIN_CLUTTER_TILE_SIZE;
	float y1 = y0 + XGPU_TERRAIN_CLUTTER_TILE_SIZE;
	struct clutter_builder cb;
	uint32_t biome = g_terrain.biome;
	int32_t cx0, cx1, cy0, cy1, cx, cy, lx, ly;
	uint32_t r;

	memset(out, 0, sizeof(*out));
	memset(&cb, 0, sizeof(cb));
	if (!g_terrain.ground_tri_count || !g_terrain.grid_offsets)
		return;

	/* 1. Gather unique ground triangles overlapping [x0..x1] x [y0..y1] from spatial grid */
	cx0 = (int32_t)floorf((x0 - g_terrain.grid_min_x) / g_terrain.grid_cell_sz);
	cx1 = (int32_t)floorf((x1 - g_terrain.grid_min_x) / g_terrain.grid_cell_sz);
	cy0 = (int32_t)floorf((y0 - g_terrain.grid_min_y) / g_terrain.grid_cell_sz);
	cy1 = (int32_t)floorf((y1 - g_terrain.grid_min_y) / g_terrain.grid_cell_sz);
	if (cx1 < 0 || cy1 < 0 || cx0 >= (int32_t)g_terrain.grid_w || cy0 >= (int32_t)g_terrain.grid_h)
		return;
	if (cx0 < 0) cx0 = 0;
	if (cy0 < 0) cy0 = 0;
	if (cx1 >= (int32_t)g_terrain.grid_w) cx1 = (int32_t)g_terrain.grid_w - 1;
	if (cy1 >= (int32_t)g_terrain.grid_h) cy1 = (int32_t)g_terrain.grid_h - 1;

	for (cy = cy0; cy <= cy1; cy++)
	{
		for (cx = cx0; cx <= cx1; cx++)
		{
			uint32_t ci = (uint32_t)cy * g_terrain.grid_w + (uint32_t)cx;
			uint32_t start = g_terrain.grid_offsets[ci];
			uint32_t end = g_terrain.grid_offsets[ci + 1u];
			uint32_t k;

			for (k = start; k < end && cand_count < MAX_TILE_CAND; k++)
			{
				uint32_t tid = g_terrain.grid_tri_ids[k];
				const struct terrain_ground_tri *gt = &g_terrain.ground_tris[tid];
				uint32_t j;
				int dup = 0;

				if (gt->x1 < x0 || gt->x0 > x1 || gt->y1 < y0 || gt->y0 > y1)
					continue;
				for (j = 0u; j < cand_count; j++)
				{
					if (cand_ids[j] == tid) { dup = 1; break; }
				}
				if (!dup)
					cand_ids[cand_count++] = tid;
			}
		}
	}
	if (!cand_count)
		return;

	/* 2. Pre-filter grounded rock footprints overlapping this tile */
	for (r = 0u; r < g_terrain.rock_count && tile_rock_count < MAX_TILE_ROCKS; r++)
	{
		float rr = g_terrain.rocks[r].radius + 0.20f;
		if (g_terrain.rocks[r].cx + rr < x0 || g_terrain.rocks[r].cx - rr > x1 ||
			g_terrain.rocks[r].cy + rr < y0 || g_terrain.rocks[r].cy - rr > y1)
			continue;
		tile_rocks[tile_rock_count++] = r;
	}

	/* 3. Pass A: Primary 16x16 deterministic world sub-cells (0.125 wu = ~37 cm spacing)
	 *    Emits weathered 5-sided scree stones, coastal pebbles/shells, and curved 3-4 blade grass tufts. */
	{
		const int SUB_A = 16;
		const float STEP_A = XGPU_TERRAIN_CLUTTER_TILE_SIZE / (float)SUB_A;

		for (ly = 0; ly < SUB_A; ly++)
		{
			for (lx = 0; lx < SUB_A; lx++)
			{
				int32_t gx = tx * SUB_A + lx;
				int32_t gy = ty * SUB_A + ly;
				float jx, jy, px, py, pz, u, v;
				const struct terrain_ground_tri *gt;
				float pos[3], soil_lin[3], grass_mask;
				float plx, ply, loose, vigor, wind_val, patch_dry, patch_n;
				float roll, r_sz, r_col, r_luma, yaw;
				uint32_t cell_seed;
				int blocked = 0;

				if (cb.t_count + 24u > XGPU_TERRAIN_CLUTTER_TILE_TRIS ||
					cb.v_count + 32u > XGPU_TERRAIN_CLUTTER_TILE_VERTS)
					break;

				jx = terrain_hash01(gx, gy, 1701u);
				jy = terrain_hash01(gx, gy, 1709u);
				px = ((float)gx + 0.08f + 0.84f * jx) * STEP_A;
				py = ((float)gy + 0.08f + 0.84f * jy) * STEP_A;
				gt = terrain_find_ground_at(cand_ids, cand_count, px, py, &pz, &u, &v);
				if (!gt)
					continue;

				for (r = 0u; r < tile_rock_count; r++)
				{
					const struct xgpu_scenery_rock_footprint *rk = &g_terrain.rocks[tile_rocks[r]];
					float dx = px - rk->cx, dy = py - rk->cy;
					float rr = rk->radius + 0.16f;
					if (fabsf(dx) < rr && fabsf(dy) < rr &&
						fabsf(pz - rk->cz) < rk->radius + 2.5f &&
						dx * dx + dy * dy < rr * rr)
					{
						blocked = 1;
						break;
					}
				}
				if (blocked)
					continue;

				pos[0] = px; pos[1] = py; pos[2] = pz;
				plx = px * 0.79f + py * 0.613f;
				ply = -px * 0.613f + py * 0.79f;
				loose = terrain_clampf(0.55f + 0.60f * terrain_noise2(plx * 0.55f, ply * 0.55f, 201u) +
					0.32f * terrain_noise2(plx * 1.6f, ply * 1.6f, 209u), 0.05f, 1.0f);
				vigor = terrain_clampf(0.49f + 0.56f * terrain_noise2(plx * 1.1f, ply * 0.70f, 223u) +
					0.30f * terrain_noise2(plx * 2.5f, ply * 2.5f, 227u), 0.0f, 1.0f);
				wind_val = terrain_noise2(plx * 0.78f, ply * 0.42f, 233u);
				patch_dry = 0.5f + 0.5f * terrain_noise2(px * 0.55f, py * 0.55f, 239u);
				patch_n = terrain_noise2(px * 0.18f, py * 0.18f, 743u);

				terrain_sample_ground_base(gt->mat, gt->is_grass_name, u, v, biome, patch_n, soil_lin, &grass_mask);

				cell_seed = terrain_hash_2i(gx, gy, 1741u);
				roll = terrain_hash01(gx, gy, 1721u);
				r_sz = terrain_hash01(gx, gy, 1723u);
				r_col = terrain_hash01(gx, gy, 1733u);
				r_luma = terrain_hash01(gx, gy, 1747u);
				yaw = terrain_hash01(gx, gy, 1753u) * (2.0f * (float)M_PI);

				if (biome == XGPU_SCENERY_ROCK_DESERT)
				{
					float grass_p = terrain_clampf((grass_mask - 0.06f) * 1.45f, 0.0f, 0.90f) * (0.36f + 0.64f * vigor);
					float stone_p = 0.78f * (0.24f + 0.76f * loose) * (1.0f - 0.76f * grass_mask);

					if (grass_mask > 0.06f && roll < grass_p)
					{
						int blades = (grass_mask > 0.35f && vigor > 0.35f) ? 5 : 4;
						float gh = (0.028f + 0.046f * r_sz) * (0.76f + 0.32f * grass_mask) * (0.76f + 0.46f * vigor);
						(void)clutter_emit_grass_tuft_sota(&cb, pos, gt->fn, gh, yaw,
							soil_lin, grass_mask, vigor, wind_val, patch_dry, cell_seed, blades);
					}
					else if (roll < stone_p)
					{
						/* land.py lines 116-119 iron-rich desert sandstone & weathered grey cobble variants */
						int big_cobble = (r_sz > 0.84f);
						float rad = big_cobble ? (0.018f + 0.016f * (r_sz - 0.84f) * 6.25f)
							: (0.009f + 0.013f * r_sz * r_sz);
						float ay = 0.52f + 0.52f * terrain_hash01(gx, gy, 1759u);
						float az = 0.38f + 0.38f * terrain_hash01(gx, gy, 1777u);
						float v3 = r_col * r_col * r_col;
						float shade = 0.82f + 0.58f * r_luma;
						float tint[3];
						tint[0] = terrain_clampf(soil_lin[0] * 0.96f * shade * (1.0f - v3 * 0.52f) + v3 * 0.52f * 0.24f, 0.06f, 0.82f);
						tint[1] = terrain_clampf(soil_lin[1] * 1.02f * shade * (1.0f - v3 * 0.52f) + v3 * 0.52f * 0.22f, 0.05f, 0.78f);
						tint[2] = terrain_clampf(soil_lin[2] * 1.15f * shade * (1.0f - v3 * 0.52f) + v3 * 0.52f * 0.19f, 0.04f, 0.72f);
						(void)clutter_emit_weathered_stone(&cb, pos, gt->fn, rad, ay, az, yaw,
							tint, 0.0f, cell_seed, 5, XGPU_TERRAIN_CLUTTER_MAT_PEBBLE);
					}
				}
				else if (biome == XGPU_SCENERY_ROCK_BEACH)
				{
					float grass_p = terrain_clampf((grass_mask - 0.08f) * 1.40f, 0.0f, 0.88f) * (0.40f + 0.60f * vigor);
					/* Keep dry coastal dunes clean & wind-rippled (Astra strata study): light sun-bleached
					 * pebbles & shells clustered sparsely rather than dark stones across every dune. */
					float beach_cluster = terrain_smoothstep(0.15f, 0.65f, patch_n);
					if (grass_mask > 0.10f && roll < grass_p)
					{
						float gh = (0.028f + 0.046f * r_sz) * (0.78f + 0.34f * vigor);
						(void)clutter_emit_grass_tuft_sota(&cb, pos, gt->fn, gh, yaw,
							soil_lin, grass_mask, vigor, wind_val, patch_dry * 0.65f, cell_seed, 4);
					}
					else if (roll < (0.07f + 0.14f * beach_cluster) * (1.0f - 0.80f * grass_mask))
					{
						float rad = 0.008f + 0.013f * r_sz * r_sz;
						float ay = 0.60f + 0.42f * terrain_hash01(gx, gy, 1759u);
						float az = 0.30f + 0.28f * terrain_hash01(gx, gy, 1777u);
						float shade = 0.92f + 0.45f * r_luma;
						float tint[3] = {
							terrain_clampf(soil_lin[0] * 1.12f * shade + 0.04f, 0.18f, 0.86f),
							terrain_clampf(soil_lin[1] * 1.10f * shade + 0.04f, 0.16f, 0.82f),
							terrain_clampf(soil_lin[2] * 1.06f * shade + 0.03f, 0.13f, 0.76f)
						};
						(void)clutter_emit_weathered_stone(&cb, pos, gt->fn, rad, ay, az, yaw,
							tint, 0.0f, cell_seed, 5, XGPU_TERRAIN_CLUTTER_MAT_PEBBLE);
					}
					else if (roll < (0.14f + 0.20f * beach_cluster) * (1.0f - 0.85f * grass_mask))
					{
						float rad = 0.008f + 0.011f * r_sz;
						float ay = 0.76f + 0.24f * terrain_hash01(gx, gy, 1759u);
						float az = 0.16f + 0.12f * terrain_hash01(gx, gy, 1777u);
						float tint[3] = { 0.76f + 0.16f * r_luma, 0.71f + 0.15f * r_luma, 0.62f + 0.13f * r_luma };
						(void)clutter_emit_weathered_stone(&cb, pos, gt->fn, rad, ay, az, yaw,
							tint, 0.33f, cell_seed, 5, XGPU_TERRAIN_CLUTTER_MAT_SHELL);
					}
				}
				else if (biome == XGPU_SCENERY_ROCK_FOREST)
				{
					float grass_p = terrain_clampf(0.18f + 0.76f * grass_mask, 0.0f, 0.90f) * (0.45f + 0.55f * vigor);
					if (roll < grass_p)
					{
						float gh = (0.032f + 0.052f * r_sz) * (0.76f + 0.42f * vigor);
						(void)clutter_emit_grass_tuft_sota(&cb, pos, gt->fn, gh, yaw,
							soil_lin, fmaxf(grass_mask, 0.65f), fmaxf(vigor, 0.45f), wind_val, patch_dry * 0.4f, cell_seed, 4);
					}
					else if (roll < grass_p + 0.24f)
					{
						float rad = 0.010f + 0.016f * r_sz * r_sz;
						float ay = 0.58f + 0.42f * terrain_hash01(gx, gy, 1759u);
						float az = 0.36f + 0.32f * terrain_hash01(gx, gy, 1777u);
						float tint[3] = { 0.16f + 0.10f * r_luma, 0.18f + 0.11f * r_luma, 0.14f + 0.09f * r_luma };
						(void)clutter_emit_weathered_stone(&cb, pos, gt->fn, rad, ay, az, yaw,
							tint, 0.0f, cell_seed, 5, XGPU_TERRAIN_CLUTTER_MAT_PEBBLE);
					}
				}
				else if (biome == XGPU_SCENERY_ROCK_SNOW)
				{
					if (roll < 0.30f * (0.35f + 0.65f * loose))
					{
						float rad = 0.010f + 0.018f * r_sz * r_sz;
						float ay = 0.56f + 0.44f * terrain_hash01(gx, gy, 1759u);
						float az = 0.32f + 0.30f * terrain_hash01(gx, gy, 1777u);
						float tint[3] = { 0.11f + 0.09f * r_luma, 0.12f + 0.09f * r_luma, 0.16f + 0.10f * r_luma };
						(void)clutter_emit_weathered_stone(&cb, pos, gt->fn, rad, ay, az, yaw,
							tint, 1.0f, cell_seed, 5, XGPU_TERRAIN_CLUTTER_MAT_SCREE);
					}
				}
				else /* VOLCANIC */
				{
					if (roll < 0.62f)
					{
						float rad = 0.009f + 0.016f * r_sz * r_sz;
						float ay = 0.54f + 0.46f * terrain_hash01(gx, gy, 1759u);
						float az = 0.34f + 0.36f * terrain_hash01(gx, gy, 1777u);
						float tint[3] = { 0.09f + 0.08f * r_luma, 0.09f + 0.08f * r_luma, 0.10f + 0.08f * r_luma };
						(void)clutter_emit_weathered_stone(&cb, pos, gt->fn, rad, ay, az, yaw,
							tint, 1.0f, cell_seed, 5, XGPU_TERRAIN_CLUTTER_MAT_SCREE);
					}
				}
			}
		}
	}

	/* 4. Pass B: Secondary 12x12 deterministic world sub-cells (small angular gravel chips + bent dry straw) */
	{
		const int SUB_B = 12;
		const float STEP_B = XGPU_TERRAIN_CLUTTER_TILE_SIZE / (float)SUB_B;

		for (ly = 0; ly < SUB_B; ly++)
		{
			for (lx = 0; lx < SUB_B; lx++)
			{
				int32_t gx = tx * SUB_B + lx;
				int32_t gy = ty * SUB_B + ly;
				float jx, jy, px, py, pz, u, v;
				const struct terrain_ground_tri *gt;
				float pos[3], soil_lin[3], grass_mask;
				float plx, ply, vigor, patch_n, roll2, r_sz, r_col, r_luma, yaw;
				uint32_t cell_seed;
				int blocked = 0;

				if (cb.t_count + 12u > XGPU_TERRAIN_CLUTTER_TILE_TRIS ||
					cb.v_count + 12u > XGPU_TERRAIN_CLUTTER_TILE_VERTS)
					break;

				jx = terrain_hash01(gx, gy, 2707u);
				jy = terrain_hash01(gx, gy, 2713u);
				px = ((float)gx + 0.10f + 0.80f * jx) * STEP_B;
				py = ((float)gy + 0.10f + 0.80f * jy) * STEP_B;
				gt = terrain_find_ground_at(cand_ids, cand_count, px, py, &pz, &u, &v);
				if (!gt)
					continue;

				for (r = 0u; r < tile_rock_count; r++)
				{
					const struct xgpu_scenery_rock_footprint *rk = &g_terrain.rocks[tile_rocks[r]];
					float dx = px - rk->cx, dy = py - rk->cy;
					float rr = rk->radius + 0.14f;
					if (fabsf(dx) < rr && fabsf(dy) < rr &&
						fabsf(pz - rk->cz) < rk->radius + 2.5f &&
						dx * dx + dy * dy < rr * rr)
					{
						blocked = 1;
						break;
					}
				}
				if (blocked)
					continue;

				pos[0] = px; pos[1] = py; pos[2] = pz;
				plx = px * 0.79f + py * 0.613f;
				ply = -px * 0.613f + py * 0.79f;
				vigor = terrain_clampf(0.49f + 0.56f * terrain_noise2(plx * 1.1f, ply * 0.70f, 223u) +
					0.30f * terrain_noise2(plx * 2.5f, ply * 2.5f, 227u), 0.0f, 1.0f);
				patch_n = terrain_noise2(px * 0.18f, py * 0.18f, 743u);
				terrain_sample_ground_base(gt->mat, gt->is_grass_name, u, v, biome, patch_n, soil_lin, &grass_mask);

				cell_seed = terrain_hash_2i(gx, gy, 2749u);
				roll2 = terrain_hash01(gx, gy, 2719u);
				r_sz = terrain_hash01(gx, gy, 2729u);
				r_col = terrain_hash01(gx, gy, 2731u);
				r_luma = terrain_hash01(gx, gy, 2741u);
				yaw = terrain_hash01(gx, gy, 2753u) * (2.0f * (float)M_PI);

				if (grass_mask > 0.10f && (biome == XGPU_SCENERY_ROCK_DESERT ||
					biome == XGPU_SCENERY_ROCK_BEACH || biome == XGPU_SCENERY_ROCK_FOREST))
				{
					float straw_p = terrain_clampf(grass_mask * 1.65f, 0.0f, 0.85f) *
						(0.24f + 0.70f * (1.0f - vigor));
					if (roll2 < straw_p)
					{
						float slen = 0.016f + 0.028f * r_sz;
						(void)clutter_emit_straw(&cb, pos, gt->fn, slen, yaw, cell_seed);
					}
				}
				else if (biome != XGPU_SCENERY_ROCK_SNOW)
				{
					float chip_p = (biome == XGPU_SCENERY_ROCK_DESERT ? 0.76f : 0.48f) * (1.0f - 0.75f * grass_mask);
					if (roll2 < chip_p)
					{
						float rad = 0.0048f + 0.0062f * r_sz;
						float ay = 0.48f + 0.54f * terrain_hash01(gx, gy, 2767u);
						float az = 0.34f + 0.34f * terrain_hash01(gx, gy, 2777u);
						float v3 = r_col * r_col * r_col;
						float shade = 0.58f + 0.62f * r_luma;
						uint16_t mat_id = (biome == XGPU_SCENERY_ROCK_VOLCANIC) ?
							XGPU_TERRAIN_CLUTTER_MAT_SCREE : XGPU_TERRAIN_CLUTTER_MAT_PEBBLE;
						float tint[3];
						tint[0] = terrain_clampf(soil_lin[0] * 0.86f * shade * (1.0f - v3 * 0.65f) + v3 * 0.65f * 0.074f, 0.02f, 0.78f);
						tint[1] = terrain_clampf(soil_lin[1] * 0.95f * shade * (1.0f - v3 * 0.65f) + v3 * 0.65f * 0.056f, 0.02f, 0.72f);
						tint[2] = terrain_clampf(soil_lin[2] * 1.12f * shade * (1.0f - v3 * 0.65f) + v3 * 0.65f * 0.044f, 0.015f, 0.66f);
						(void)clutter_emit_weathered_stone(&cb, pos, gt->fn, rad, ay, az, yaw,
							tint, mat_id == XGPU_TERRAIN_CLUTTER_MAT_SCREE ? 1.0f : 0.0f, cell_seed, 4, mat_id);
					}
				}
			}
		}
	}

	if (cb.t_count == 0u)
	{
		clutter_builder_free(&cb);
		return;
	}

	/* 5. Compute tight bounding sphere & per-triangle face normals */
	out->face_normals = (uint32_t *)malloc((size_t)cb.t_count * sizeof(uint32_t));
	if (!out->face_normals)
	{
		clutter_builder_free(&cb);
		return;
	}
	{
		float lo[3] = { FLT_MAX, FLT_MAX, FLT_MAX };
		float hi[3] = { -FLT_MAX, -FLT_MAX, -FLT_MAX };
		float ctr[3], r2 = 0.0f;
		uint32_t v, t;

		for (v = 0u; v < cb.v_count; v++)
		{
			const float *p = &cb.pos[v * 3u];
			if (p[0] < lo[0]) lo[0] = p[0];
			if (p[1] < lo[1]) lo[1] = p[1];
			if (p[2] < lo[2]) lo[2] = p[2];
			if (p[0] > hi[0]) hi[0] = p[0];
			if (p[1] > hi[1]) hi[1] = p[1];
			if (p[2] > hi[2]) hi[2] = p[2];
		}
		ctr[0] = 0.5f * (lo[0] + hi[0]);
		ctr[1] = 0.5f * (lo[1] + hi[1]);
		ctr[2] = 0.5f * (lo[2] + hi[2]);
		for (v = 0u; v < cb.v_count; v++)
		{
			float dx = cb.pos[v * 3u + 0u] - ctr[0];
			float dy = cb.pos[v * 3u + 1u] - ctr[1];
			float dz = cb.pos[v * 3u + 2u] - ctr[2];
			float d2 = dx * dx + dy * dy + dz * dz;
			if (d2 > r2)
				r2 = d2;
		}
		for (t = 0u; t < cb.t_count; t++)
		{
			uint32_t i0 = cb.idx[t * 3u + 0u];
			uint32_t i1 = cb.idx[t * 3u + 1u];
			uint32_t i2 = cb.idx[t * 3u + 2u];
			out->face_normals[t] = terrain_face_normal_oct16(
				&cb.pos[i0 * 3u], &cb.pos[i1 * 3u], &cb.pos[i2 * 3u], cb.attr[i0].normal);
		}
		out->positions = cb.pos; cb.pos = NULL;
		out->attrs = cb.attr; cb.attr = NULL;
		out->indices = cb.idx; cb.idx = NULL;
		out->tri_materials = cb.mat; cb.mat = NULL;
		out->vertex_count = cb.v_count;
		out->tri_count = cb.t_count;
		out->centre[0] = ctr[0];
		out->centre[1] = ctr[1];
		out->centre[2] = ctr[2];
		out->radius = sqrtf(r2);
	}
	clutter_builder_free(&cb);
}

uint32_t xgpu_vulkan_terrain_ring_step(const float eye[3], uint32_t max_updates,
	struct xgpu_terrain_clutter_slot_update *out_updates)
{
	struct pending_tile { uint32_t slot; int32_t tx, ty; float dist2; };
	struct pending_tile todo[XGPU_TERRAIN_CLUTTER_MAX_CHUNKS];
	uint32_t todo_count = 0u, out_count = 0u, i, j;
	const float tile_sz = XGPU_TERRAIN_CLUTTER_TILE_SIZE;
	int32_t dx, dy;

	if (!eye || !max_updates || !out_updates || !xgpu_vulkan_terrain_ring_ready(NULL))
		return 0u;
	if (!isfinite(eye[0]) || !isfinite(eye[1]))
		return 0u;

	/* Update 4x4 ring center with 0.25*tile_sz hysteresis so strafing on a border never ping-pongs */
	if (!g_terrain.ring_cam_valid)
	{
		g_terrain.ring_cx = (int32_t)floorf(eye[0] / tile_sz + 0.5f);
		g_terrain.ring_cy = (int32_t)floorf(eye[1] / tile_sz + 0.5f);
		g_terrain.ring_cam_valid = 1;
	}
	else
	{
		float center_x = (float)g_terrain.ring_cx * tile_sz;
		float center_y = (float)g_terrain.ring_cy * tile_sz;
		float thresh = tile_sz * 0.625f;

		if (fabsf(eye[0] - center_x) > thresh)
			g_terrain.ring_cx = (int32_t)floorf(eye[0] / tile_sz + 0.5f);
		if (fabsf(eye[1] - center_y) > thresh)
			g_terrain.ring_cy = (int32_t)floorf(eye[1] / tile_sz + 0.5f);
	}

	/* Check all 16 toroidal slots in [cx-2..cx+1] x [cy-2..cy+1] */
	for (dy = -2; dy <= 1; dy++)
	{
		for (dx = -2; dx <= 1; dx++)
		{
			int32_t tx = g_terrain.ring_cx + dx;
			int32_t ty = g_terrain.ring_cy + dy;
			uint32_t slot = ((uint32_t)(tx & 3)) + ((uint32_t)(ty & 3)) * 4u;

			if (!g_terrain.ring_slots[slot].valid ||
				g_terrain.ring_slots[slot].tx != tx ||
				g_terrain.ring_slots[slot].ty != ty)
			{
				float tcx = ((float)tx + 0.5f) * tile_sz;
				float tcy = ((float)ty + 0.5f) * tile_sz;
				float ddx = tcx - eye[0];
				float ddy = tcy - eye[1];
				todo[todo_count].slot = slot;
				todo[todo_count].tx = tx;
				todo[todo_count].ty = ty;
				todo[todo_count].dist2 = ddx * ddx + ddy * ddy;
				todo_count++;
			}
		}
	}

	/* Fast path: 0.0 ms when camera stays in same tile and ring is full! */
	if (!todo_count)
		return 0u;

	/* Sort nearest tiles to camera first so ground directly at the player's feet fills first */
	for (i = 0u; i + 1u < todo_count; i++)
	{
		for (j = i + 1u; j < todo_count; j++)
		{
			if (todo[j].dist2 < todo[i].dist2)
			{
				struct pending_tile tmp = todo[i];
				todo[i] = todo[j];
				todo[j] = tmp;
			}
		}
	}

	if (max_updates > XGPU_TERRAIN_CLUTTER_MAX_CHUNKS)
		max_updates = XGPU_TERRAIN_CLUTTER_MAX_CHUNKS;
	for (i = 0u; i < todo_count && out_count < max_updates; i++)
	{
		struct xgpu_terrain_clutter_slot_update *u = &out_updates[out_count];
		uint32_t slot = todo[i].slot;

		memset(u, 0, sizeof(*u));
		u->slot = slot;
		u->tile_x = todo[i].tx;
		u->tile_y = todo[i].ty;
		terrain_build_clutter_tile(todo[i].tx, todo[i].ty, &u->mesh);
		g_terrain.ring_slots[slot].valid = 1;
		g_terrain.ring_slots[slot].tx = todo[i].tx;
		g_terrain.ring_slots[slot].ty = todo[i].ty;
		out_count++;
	}
	return out_count;
}

int xgpu_vulkan_terrain_group_for_material(uint32_t material_index, struct xgpu_terrain_draw_group *out)
{
	int16_t gi;

	if (material_index >= 4096u || g_terrain.group_count == 0u)
		return -1;
	gi = g_terrain.mat_to_group[material_index];
	if (gi < 0 || (uint32_t)gi >= g_terrain.group_count || g_terrain.groups[gi].vertex_count == 0u)
		return -1;
	if (out)
		*out = g_terrain.groups[gi];
	return (int)gi;
}

uint32_t xgpu_vulkan_terrain_clutter_chunks(const struct xgpu_terrain_clutter_draw **out_chunks,
	uint32_t *out_biome)
{
	if (out_chunks)
		*out_chunks = g_terrain.clutter;
	if (out_biome)
		*out_biome = g_terrain.biome;
	return g_terrain.clutter_count;
}

static uint32_t terrain_f32_bits(float v)
{
	uint32_t u;
	memcpy(&u, &v, sizeof(u));
	return u;
}

static uint32_t terrain_d3dcolor_gamma(float lr, float lg, float lb)
{
	uint32_t r = (uint32_t)lrintf(powf(terrain_clampf(lr, 0.0f, 1.0f), 1.0f / 2.2f) * 255.0f);
	uint32_t g = (uint32_t)lrintf(powf(terrain_clampf(lg, 0.0f, 1.0f), 1.0f / 2.2f) * 255.0f);
	uint32_t b = (uint32_t)lrintf(powf(terrain_clampf(lb, 0.0f, 1.0f), 1.0f / 2.2f) * 255.0f);
	return 0xFF000000u | ((r & 0xFFu) << 16) | ((g & 0xFFu) << 8) | (b & 0xFFu);
}

void xgpu_vulkan_terrain_clutter_material_defs(uint32_t biome,
	uint32_t out_hit_materials[XGPU_TERRAIN_CLUTTER_MAT_COUNT][16],
	uint32_t out_hit_evals[XGPU_TERRAIN_CLUTTER_MAT_COUNT][32],
	uint32_t out_pt_mat_words[XGPU_TERRAIN_CLUTTER_MAT_COUNT][16])
{
	static const float roughs[4] = { 0.75f, 0.46f, 0.58f, 0.78f };
	static const float refls[4]  = { 0.032f, 0.045f, 0.028f, 0.032f };
	float colors[4][3] = {
		{ 0.42f, 0.38f, 0.32f }, /* 4080 pebble */
		{ 0.78f, 0.72f, 0.62f }, /* 4081 shell */
		{ 0.16f, 0.25f, 0.08f }, /* 4082 grass */
		{ 0.14f, 0.15f, 0.17f }, /* 4083 scree */
	};
	uint32_t k;

	if (biome == XGPU_SCENERY_ROCK_BEACH)
	{
		colors[0][0] = 0.56f; colors[0][1] = 0.52f; colors[0][2] = 0.44f;
	}
	else if (biome == XGPU_SCENERY_ROCK_DESERT)
	{
		colors[0][0] = 0.48f; colors[0][1] = 0.34f; colors[0][2] = 0.23f;
		colors[2][0] = 0.24f; colors[2][1] = 0.26f; colors[2][2] = 0.10f;
	}
	else if (biome == XGPU_SCENERY_ROCK_FOREST)
	{
		colors[0][0] = 0.26f; colors[0][1] = 0.28f; colors[0][2] = 0.24f;
		colors[2][0] = 0.13f; colors[2][1] = 0.26f; colors[2][2] = 0.07f;
	}

	for (k = 0u; k < XGPU_TERRAIN_CLUTTER_MAT_COUNT; k++)
	{
		uint32_t mid = XGPU_TERRAIN_CLUTTER_MAT_BASE + k;
		struct xgpu_world_rt_material mat;
		struct xgpu_world_rt_material_eval ev;
		uint32_t pt[16];

		memset(&mat, 0, sizeof(mat));
		mat.index = mid;
		/* Grass (k == 2) marks kind=4 & flags=3 so wf_is_foliage_material() enables backlit translucency;
		 * geometry 0 is still VK_GEOMETRY_OPAQUE_BIT_KHR because opaque_count == tri_count. */
		mat.kind = (k == 2u) ? 4u : 3u;
		mat.flags = (k == 2u) ? (XGPU_WORLD_RT_MATERIAL_ALPHA_TESTED | XGPU_WORLD_RT_MATERIAL_TWO_SIDED) : 0u;
		memcpy(out_hit_materials[k], &mat, sizeof(mat));

		memset(&ev, 0, sizeof(ev));
		ev.index = mid;
		/* EVAL_CLASS_ENVIRONMENT | detail_fn=_multiply | micro_fn=_multiply | BUMP_IS_SPECULAR_MASK
		 * -> m.texture_result = vec3(1.0) from slot 0 white stand-in, m.normal = smooth vertex normal,
		 *    m.diffuse = linear(material_color). */
		ev.class_bits = XGPU_WORLD_RT_EVAL_CLASS_ENVIRONMENT |
			(1u << XGPU_WORLD_RT_EVAL_SHIFT_DETAIL_FUNCTION) |
			(1u << XGPU_WORLD_RT_EVAL_SHIFT_MICRO_FUNCTION) |
			XGPU_WORLD_RT_EVAL_BIT_BUMP_IS_SPECULAR_MASK;
		ev.detail_scale[0] = ev.detail_scale[1] = 1.0f;
		ev.detail_scale[2] = ev.detail_scale[3] = 1.0f;
		ev.detail_scale[4] = ev.detail_scale[5] = 1.0f;
		ev.bump_scale[0] = ev.bump_scale[1] = 1.0f;
		ev.illumination_scale = 1.0f;
		ev.material_color = terrain_d3dcolor_gamma(colors[k][0], colors[k][1], colors[k][2]);
		memcpy(out_hit_evals[k], &ev, sizeof(ev));

		memset(pt, 0, sizeof(pt));
		/* Curated roughness (bit 0) + reflectance (bit 4) + pre-baked PT_MAT block (words 8..15) */
		pt[0] = (1u << 0) | (1u << 4);
		pt[1] = terrain_f32_bits(roughs[k]);
		pt[5] = terrain_f32_bits(refls[k]);
		pt[8] = (1u << 0) | (1u << 2) | (1u << 5) | (1u << 6); /* VALID | IS_ENV | CURATED_ROUGH | CURATED_REFL */
		pt[12] = terrain_f32_bits(roughs[k]);
		pt[13] = terrain_f32_bits(refls[k]);
		pt[14] = terrain_f32_bits(1.0f);
		memcpy(out_pt_mat_words[k], pt, sizeof(pt));
	}
}

#endif /* !XGPU_TERRAIN_STANDALONE */
