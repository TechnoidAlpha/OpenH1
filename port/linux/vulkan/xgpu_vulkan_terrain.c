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
#include "xgpu_vulkan.h"
#include "xgpu_vulkan_rt.h"
#include "xgpu_vulkan_lt.h"
#include "xgpu_vulkan_lt2.h"
#include "xgpu_vulkan_lt2_materials.h"
#include "pt/pt_cluster_pvs.h"
#include "host.h"
#include "host_load_trace.h"
#endif

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define TERRAIN_DEFAULT_EDGE        0.75f
#define TERRAIN_BEACH_DEFAULT_EDGE  0.48f
#define TERRAIN_DEFAULT_MAX_TRIS    140000u
#define TERRAIN_CLUTTER_MAX_TRIS    64000u
#define TERRAIN_PIN_FADE_DIST       1.25f
#define TERRAIN_BEACH_PIN_FADE_DIST 2.00f

/* ---------- Math & packing helpers */

static inline float terrain_clampf(float x, float lo, float hi)
{
	return x < lo ? lo : (x > hi ? hi : x);
}

static inline float terrain_smoothstep(float e0, float e1, float x)
{
	float t;

	if (e1 <= e0)
		return x >= e1 ? 1.0f : 0.0f;
	t = terrain_clampf((x - e0) / (e1 - e0), 0.0f, 1.0f);
	return t * t * (3.0f - 2.0f * t);
}

static inline uint32_t terrain_hash_u32(uint32_t x)
{
	x ^= x >> 16;
	x *= 0x7feb352du;
	x ^= x >> 15;
	x *= 0x846ca68bu;
	x ^= x >> 16;
	return x;
}

static inline uint32_t terrain_hash_2i(int32_t ix, int32_t iy, uint32_t seed)
{
	uint32_t h = (uint32_t)ix * 0x9e3779b1u ^ (uint32_t)iy * 0x85ebca77u ^ seed * 0xc2b2ae3du;
	return terrain_hash_u32(h);
}

static inline float terrain_hash01(int32_t ix, int32_t iy, uint32_t seed)
{
	return (float)(terrain_hash_2i(ix, iy, seed) & 0x00FFFFFFu) * (1.0f / 16777216.0f);
}

static inline int32_t terrain_fast_floori(float x)
{
	int32_t i = (int32_t)x;
	return i - (x < (float)i ? 1 : 0);
}

/* Precision-safe C2 quintic 2D value noise in [-1, 1] */
static inline float terrain_noise2(float x, float y, uint32_t seed)
{
	int32_t ix = terrain_fast_floori(x), iy = terrain_fast_floori(y);
	float tx = x - (float)ix, ty = y - (float)iy;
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
		/* Collision-honest coastal sand swells: gentle [-0.032, +0.042] wu (~10-13 cm) relief
		 * aligned with terr_beach_dunes() so Warthogs & Marines never float or sink. */
		float bu = x * 0.342020f - y * 0.939693f;
		float bv = x * 0.939693f + y * 0.342020f;
		float b_warp = terrain_noise2(bu * 0.24f + 3.1f, bv * 0.24f - 5.4f, 101u);
		float b_bank = terrain_noise2(bu * 0.16f - 7.3f, bv * 0.16f + 4.8f, 102u);
		float b_env = 0.55f + 0.45f * terrain_smoothstep(-0.55f, 0.55f, b_bank);
		float b_meander = 1.25f * sinf(bu * 0.42f + 0.45f * sinf(bv * 0.30f));
		float b_phase = 2.15f * bv + b_meander + 1.65f * b_warp;
		float b_wave = (sinf(b_phase) + 0.24f * sinf(2.0f * b_phase - 0.55f)) * 0.85f;
		float h_macro = 0.024f * b_env * b_wave +
			0.011f * terrain_noise2(bu * 0.19f + 11.2f, bv * 0.15f - 6.7f, 105u);

		float u = x * 0.82f - y * 0.572f;
		float v = x * 0.572f + y * 0.82f;
		float d_warp = terrain_noise2(u * 0.55f, v * 0.45f, 103u) * 1.45f;
		float d_env = 0.40f + 0.60f * terrain_smoothstep(-0.50f, 0.55f,
			terrain_noise2(u * 0.38f + 13.7f, v * 0.32f - 4.1f, 107u));
		float d_phase = 5.90f * v + 1.10f * sinf(u * 1.05f + 0.50f * sinf(v * 0.72f)) + d_warp;
		float d_wave = (sinf(d_phase) + 0.26f * sinf(2.0f * d_phase - 0.60f)) * 0.84f;
		float h_drift = 0.010f * d_env * d_wave;

		h = terrain_clampf(h_macro + h_drift + 0.004f, -0.032f, 0.042f);
		break;
	}
	case XGPU_SCENERY_ROCK_DESERT:
	{
		/* Collision-honest Blood Gulch / a50 canyon floor micro-undulation:
		 * softly bounded to [-0.024, +0.032] wu (~7-10 cm) so flat canyon roads stay true. */
		float du = x * 0.766044f - y * 0.642788f;
		float dv = x * 0.642788f + y * 0.766044f;
		float d_warp = terrain_noise2(du * 0.22f + 4.3f, dv * 0.22f - 2.9f, 201u);
		float d_env = 0.45f + 0.55f * terrain_smoothstep(-0.55f, 0.55f,
			terrain_noise2(du * 0.14f - 6.1f, dv * 0.14f + 5.7f, 203u));
		float d_phase = 1.85f * dv + 1.15f * sinf(du * 0.36f + 0.40f * sinf(dv * 0.25f)) + 1.45f * d_warp;
		float d_wave = (sinf(d_phase) + 0.24f * sinf(2.0f * d_phase - 0.55f)) * 0.84f;
		float h_swell = 0.018f * d_env * d_wave +
			0.008f * terrain_noise2(du * 0.18f + 9.4f, dv * 0.15f - 7.2f, 205u);

		float w_warp = terrain_noise2(du * 0.52f, dv * 0.44f, 207u) * 1.25f;
		float w_phase = 5.10f * dv + 0.90f * sinf(du * 0.95f) + w_warp;
		float h_wind = 0.007f * (0.45f + 0.55f * d_env) * (sinf(w_phase) + 0.22f * sinf(2.0f * w_phase - 0.60f)) * 0.85f;

		float trail_coord = du * 0.28f + 0.85f * sinf(dv * 0.14f + 1.2f * d_warp);
		float trail_s = fabsf(sinf(trail_coord));
		float rut_l = 1.0f - terrain_smoothstep(0.05f, 0.22f, fabsf(trail_s - 0.14f));
		float rut_r = 1.0f - terrain_smoothstep(0.05f, 0.22f, fabsf(trail_s - 0.34f));
		float rut_mask = terrain_smoothstep(-0.20f, 0.45f,
			terrain_noise2(x * 0.09f - 3.7f, y * 0.09f + 8.1f, 211u));
		float h_rut = -0.008f * rut_mask * fmaxf(rut_l, rut_r);

		h = terrain_clampf(h_swell + h_wind + h_rut + 0.003f, -0.024f, 0.032f);
		break;
	}
	case XGPU_SCENERY_ROCK_FOREST:
	{
		/* Collision-honest woodland / swamp micro-undulations (a30, c10, beavercreek): [-0.022, +0.030] wu. */
		float fu = x * 0.838671f + y * 0.544639f;
		float fv = -x * 0.544639f + y * 0.838671f;
		float h_roll = 0.018f * terrain_noise2(fu * 0.24f + 2.3f, fv * 0.24f - 5.1f, 301u);
		float hummock = 0.5f + 0.5f * terrain_noise2(fu * 0.62f + 11.3f, fv * 0.58f - 7.9f, 309u);
		float h_knoll = (hummock * hummock - 0.38f) * 0.015f;
		float h_micro = 0.005f * terrain_noise2(x * 1.15f - 4.7f, y * 1.15f + 6.2f, 313u);
		h = terrain_clampf(h_roll + h_knoll + h_micro + 0.003f, -0.022f, 0.030f);
		break;
	}
	case XGPU_SCENERY_ROCK_SNOW:
	{
		/* Gentle, collision-honest alpine wind-sculpted micro-relief (b40, c40, sidewinder):
		 * strictly bounded to [-0.008, +0.012] wu (~2.5-3.7 cm) so flat snowfields stay flat
		 * and never create fake 4-foot snow banks or BSP material-boundary steps!
		 * (Frozen ice lakes are excluded from mat_is_ground entirely -> 0.000 wu displacement.) */
		float su = x * 0.78f + y * 0.625f;
		float sv = -x * 0.625f + y * 0.78f;
		float s_warp = terrain_noise2(su * 0.20f + 5.7f, sv * 0.24f - 3.4f, 401u);
		float s_env = 0.45f + 0.55f * terrain_smoothstep(-0.50f, 0.55f,
			terrain_noise2(su * 0.15f - 8.2f, sv * 0.18f + 4.9f, 403u));
		float s_phase = 1.95f * sv + 1.20f * sinf(su * 0.38f + 0.45f * sinf(sv * 0.28f)) + 1.55f * s_warp;
		float s_wave = (sinf(s_phase) + 0.24f * sinf(2.0f * s_phase - 0.65f)) * 0.84f;
		float h_drift = 0.0070f * s_env * s_wave +
			0.0030f * terrain_noise2(su * 0.18f + 3.1f, sv * 0.36f - 6.8f, 405u);

		float r_warp = terrain_noise2(su * 0.48f, sv * 0.65f, 407u) * 1.15f;
		float r_ridge = 1.0f - fabsf(terrain_noise2(su * 0.42f + 3.1f + 0.35f * r_warp, sv * 0.92f + r_warp, 409u));
		float h_sastrugi = (r_ridge * r_ridge - 0.36f) * 0.0036f * s_env;

		h = terrain_clampf(h_drift + h_sastrugi + 0.0015f, -0.008f, 0.012f);
		break;
	}
	case XGPU_SCENERY_ROCK_VOLCANIC:
	{
		/* Subtle collision-honest fractured basalt micro-relief (d20): [-0.020, +0.028] wu. */
		float vu = x * 0.68f - y * 0.73f;
		float vv = x * 0.73f + y * 0.68f;
		float v_base = 0.014f * terrain_noise2(vu * 0.34f, vv * 0.34f, 501u);
		float v_ridge = 1.0f - fabsf(terrain_noise2(vu * 0.78f - 4.2f, vv * 0.58f + 8.6f, 509u));
		float h_shelf = (v_ridge * v_ridge - 0.38f) * 0.014f;
		float h_crag = 0.004f * terrain_noise2(x * 1.25f + 7.1f, y * 1.25f - 5.3f, 513u);
		h = terrain_clampf(v_base + h_shelf + h_crag + 0.002f, -0.020f, 0.028f);
		break;
	}
	default:
	{
		h = 0.010f * terrain_noise2(x * 0.25f, y * 0.25f, 601u);
		break;
	}
	}

	if (rocks && rock_count > 0u)
	{
		float best_bank = 0.0f;
		float scour_sum = 0.0f;
		float min_rock_d = 10.0f;
		float bank_amp, scour_amp;

		switch (biome)
		{
		case XGPU_SCENERY_ROCK_BEACH:    bank_amp = 0.024f; scour_amp = 0.005f; break;
		case XGPU_SCENERY_ROCK_DESERT:   bank_amp = 0.020f; scour_amp = 0.004f; break;
		case XGPU_SCENERY_ROCK_FOREST:   bank_amp = 0.018f; scour_amp = 0.000f; break;
		case XGPU_SCENERY_ROCK_SNOW:     bank_amp = 0.014f; scour_amp = 0.003f; break;
		case XGPU_SCENERY_ROCK_VOLCANIC: bank_amp = 0.015f; scour_amp = 0.000f; break;
		default:                         bank_amp = 0.015f; scour_amp = 0.000f; break;
		}

		for (r = 0u; r < rock_count; r++)
		{
			const struct xgpu_scenery_rock_footprint *rk = &rocks[r];
			float rad = rk->radius;
			float reach = rad + 1.40f;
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
			if (d < min_rock_d)
				min_rock_d = d;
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
		if (min_rock_d < 1.35f)
		{
			/* Smoothly damp macro terrain undulations right around boulder footprints across ALL biomes
			 * so placed rocks sit 100% flush with their sculpted windward collar (never buried or floating). */
			h *= terrain_smoothstep(0.10f, 1.35f, min_rock_d);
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
	uint16_t mat_id;
	uint8_t flags; /* bit 0: has_ground, bit 1: has_nonground, bit 2: pinned, bit 3: split, bit 4: mat_boundary */
};

#define EDGE_HAS_GROUND    1u
#define EDGE_HAS_NONGROUND 2u
#define EDGE_PINNED        4u
#define EDGE_SPLIT         8u
#define EDGE_MAT_BOUNDARY  16u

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

static int edge_table_add(struct edge_table *et, uint32_t wa, uint32_t wb, int is_ground, uint16_t mat)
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
			s->mat_id = mat;
			s->flags = is_ground ? EDGE_HAS_GROUND : EDGE_HAS_NONGROUND;
			et->used++;
			return 1;
		}
		if (s->a == a && s->b == b)
		{
			if (s->adj_count < 65535u)
				s->adj_count++;
			if (is_ground && (s->flags & EDGE_HAS_GROUND) != 0u && s->mat_id != mat)
				s->flags |= EDGE_MAT_BOUNDARY;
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

/* Estimate ground tri count after up to max_passes subdivision passes for candidate target_edge */
static uint64_t terrain_estimate_ground_tris(const struct subdiv_mesh *m, float target_edge, uint32_t max_passes)
{
	uint64_t est = 0u;
	uint32_t t;
	float e1 = target_edge * target_edge;
	float e2 = (target_edge * 2.0f) * (target_edge * 2.0f);
	float e3 = (target_edge * 4.0f) * (target_edge * 4.0f);
	float e4 = (target_edge * 8.0f) * (target_edge * 8.0f);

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
		if (max_passes >= 4u && dmax > e4)
			est += 256u;
		else if (max_passes >= 3u && dmax > e3)
			est += 64u;
		else if (max_passes >= 2u && dmax > e2)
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

		if (!edge_table_add(&et, w0, w1, g, cur->mat[t]) ||
			!edge_table_add(&et, w1, w2, g, cur->mat[t]) ||
			!edge_table_add(&et, w2, w0, g, cur->mat[t]))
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
	uint32_t max_ground_tris, max_subdiv_passes, relax_passes;
	float target_edge, pin_fade_dist;
	float min_ground_z = FLT_MAX, max_ground_z = -FLT_MAX;
	int use_water_pin = 0;
	float water_z = 0.0f;
	int ok = 1;
	float *pin_dist = NULL;
	float *w_weight = NULL;
	float *w_dz = NULL;
	float *w_norm = NULL;
	float *w_orig_norm = NULL;
	uint8_t *v_in_ground = NULL;

	if (!in || !out || !in->positions || !in->attrs || !in->indices || !in->tri_materials ||
		!in->mat_is_ground || !in->vertex_count || !in->tri_count)
		return 0;

	memset(out, 0, sizeof(*out));
	memset(&m, 0, sizeof(m));
	m.has_clusters = in->tri_clusters != NULL;
	cur_opaque = in->opaque_count <= in->tri_count ? in->opaque_count : in->tri_count;
	if (in->target_edge > 0.05f)
		target_edge = in->target_edge;
	else
		target_edge = (in->biome == XGPU_SCENERY_ROCK_BEACH) ? TERRAIN_BEACH_DEFAULT_EDGE : TERRAIN_DEFAULT_EDGE;
	max_ground_tris = in->max_ground_tris ? in->max_ground_tris : TERRAIN_DEFAULT_MAX_TRIS;
	max_subdiv_passes = (in->biome == XGPU_SCENERY_ROCK_BEACH) ? 4u : 3u;
	pin_fade_dist = 2.00f;
	relax_passes = 8u;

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
		{
			uint32_t k;
			for (k = 0u; k < 3u; k++)
			{
				float pz = m.pos[m.idx[t * 3u + k] * 3u + 2u];
				if (pz < min_ground_z) min_ground_z = pz;
				if (pz > max_ground_z) max_ground_z = pz;
			}
			ground_init++;
		}
	}

	if (ground_init == 0u)
	{
		/* No walkable ground in this BSP (e.g. Pillar of Autumn / indoor corridor) */
		subdiv_mesh_free(&m);
		weld_table_free(&wt);
		return 0;
	}

	if (in->has_water_z)
	{
		use_water_pin = 1;
		water_z = in->water_z;
	}
	else if (in->biome == XGPU_SCENERY_ROCK_BEACH && min_ground_z < -0.20f && max_ground_z > 0.50f)
	{
		/* b30 ocean plane lies at z = 0.0; seabed extends below z = 0 */
		use_water_pin = 1;
		water_z = 0.0f;
	}

	/* Auto-scale target_edge if estimated multi-pass ground tris exceed cap */
	{
		static const float steps[] = { 0.62f, 0.80f, 1.1f, 1.5f, 2.2f, 3.2f };
		size_t si;

		for (si = 0u; si < sizeof(steps) / sizeof(steps[0]); si++)
		{
			if (terrain_estimate_ground_tris(&m, target_edge, max_subdiv_passes) <= (uint64_t)max_ground_tris)
				break;
			if (steps[si] > target_edge)
				target_edge = steps[si];
		}
	}

	/* Run adaptive conforming red-green subdivision passes (up to 4 on beach for smooth ~3m drifts) */
	for (pass = 0u; pass < max_subdiv_passes; pass++)
	{
		uint32_t splits = 0u, new_opaque = cur_opaque, cur_ground = 0u;
		float pass_edge = target_edge;

		if (pass > 0u)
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

			if (!edge_table_add(&final_et, w0, w1, g, m.mat[t]) ||
				!edge_table_add(&final_et, w1, w2, g, m.mat[t]) ||
				!edge_table_add(&final_et, w2, w0, g, m.mat[t]))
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
			if ((s->flags & (EDGE_HAS_NONGROUND | EDGE_MAT_BOUNDARY)) != 0u ||
				s->adj_count != 2u || (s->flags & EDGE_HAS_GROUND) == 0u)
			{
				wt.w_pinned[s->a - 1u] = 1u;
				wt.w_pinned[s->b - 1u] = 1u;
			}
		}
		edge_table_free(&final_et);
	}

	/* Compute smooth pin-fade distance (edge-length relaxation passes over ground triangles) */
	pin_dist = (float *)malloc((size_t)wt.w_count * sizeof(float));
	w_weight = (float *)malloc((size_t)wt.w_count * sizeof(float));
	w_dz = (float *)calloc(wt.w_count, sizeof(float));
	w_norm = (float *)calloc((size_t)wt.w_count * 3u, sizeof(float));
	w_orig_norm = (float *)calloc((size_t)wt.w_count * 3u, sizeof(float));
	v_in_ground = (uint8_t *)calloc(m.v_count, 1u);
	if (!pin_dist || !w_weight || !w_dz || !w_norm || !w_orig_norm || !v_in_ground)
	{
		ok = 0;
		goto fail;
	}

	/* Accumulate pre-displacement welded ground normals so steep slopes damp dunes smoothly to 0 */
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
		if (fz < 0.0f) { fx = -fx; fy = -fy; fz = -fz; }
		w0 = m.v_wid[i0]; w1 = m.v_wid[i1]; w2 = m.v_wid[i2];
		w_orig_norm[w0 * 3u + 0u] += fx; w_orig_norm[w0 * 3u + 1u] += fy; w_orig_norm[w0 * 3u + 2u] += fz;
		w_orig_norm[w1 * 3u + 0u] += fx; w_orig_norm[w1 * 3u + 1u] += fy; w_orig_norm[w1 * 3u + 2u] += fz;
		w_orig_norm[w2 * 3u + 0u] += fx; w_orig_norm[w2 * 3u + 1u] += fy; w_orig_norm[w2 * 3u + 2u] += fz;
	}

	for (v = 0u; v < wt.w_count; v++)
		pin_dist[v] = wt.w_pinned[v] ? 0.0f : 1.0e6f;

	for (pass = 0u; pass < relax_passes; pass++)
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
			float w = terrain_smoothstep(0.0f, pin_fade_dist, pin_dist[v]);
			if (w > 0.0f)
			{
				float px = wt.w_pos[v * 3u + 0u];
				float py = wt.w_pos[v * 3u + 1u];
				float pz = wt.w_pos[v * 3u + 2u];

				/* Pin smoothly to 0 on steep cliff-side banks & near waterlines across ALL biomes
				 * so macro relief never tears cliff transitions, base thresholds, or shorelines. */
				{
					float onx = w_orig_norm[v * 3u + 0u];
					float ony = w_orig_norm[v * 3u + 1u];
					float onz = w_orig_norm[v * 3u + 2u];
					float olen = sqrtf(onx * onx + ony * ony + onz * onz);
					float orig_nz = olen > 1.0e-12f ? (onz / olen) : 1.0f;
					float slope_w = terrain_smoothstep(0.74f, 0.90f, orig_nz);
					float water_w = use_water_pin ?
						terrain_smoothstep(water_z + 0.12f, water_z + 0.60f, pz) : 1.0f;
					w *= slope_w * water_w;
				}
				w_weight[v] = w;
				if (w > 0.0f)
					w_dz[v] = w * xgpu_terrain_eval_displacement(px, py, pz, in->biome, in->rocks, in->rock_count);
			}
			else
			{
				w_weight[v] = 0.0f;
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
	free(w_orig_norm);
	free(w_norm);
	free(w_dz);
	free(w_weight);
	free(pin_dist);
	subdiv_mesh_free(&m);
	weld_table_free(&wt);
	return 1;

fail:
	free(v_in_ground);
	free(w_orig_norm);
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
		float bz = -0.44f * h - 0.0060f; /* deeply seated into sloped ground so rocks never float */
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
		float vj = 0.90f + 0.20f * ((float)(terrain_hash_u32(seed + i * 1013u + 7u) & 0xFFFFu) * (1.0f / 65535.0f));
		float is_top = (i >= (uint32_t)sides) ? 1.0f : 0.0f;
		float shade_v = (is_top > 0.5f ? 1.08f : 0.78f) * vj;
		float dust_lift = (is_top > 0.5f && mat_id != XGPU_TERRAIN_CLUTTER_MAT_SCREE) ? 0.014f : 0.0f;
		float cr = terrain_clampf(tint[0] * shade_v + dust_lift, 0.015f, 0.98f);
		float cg = terrain_clampf(tint[1] * shade_v + dust_lift * 0.82f, 0.015f, 0.98f);
		float cb_c = terrain_clampf(tint[2] * shade_v + dust_lift * 0.60f, 0.012f, 0.98f);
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
		float blade_rank = (float)(terrain_hash_u32(bs3 ^ 0x9e3779b1u) & 0xFFFFu) * (1.0f / 65535.0f);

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
			a->flags = terrain_pack_unorm2x16(cb_c, blade_rank);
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

/* High-contrast desert canyon stone palette for 1..35m silhouette readability against orange sand:
 * 40% Pale Sunlit Sandstone, 35% Deep Stratified Red-Brown Canyon Shale/Ironstone,
 * 25% Cool Sun-Bleached Grey-Tan Desert Limestone. */
static void clutter_desert_stone_color(const float soil_lin[3], float r_pal, float r_luma, float out[3])
{
	float shade = 0.84f + 0.32f * r_luma;

	if (r_pal < 0.40f)
	{
		/* Pale sunlit buff sandstone (brighter than canyon dirt) */
		out[0] = terrain_clampf(fmaxf(soil_lin[0] * 1.32f, 0.30f) * shade, 0.18f, 0.84f);
		out[1] = terrain_clampf(fmaxf(soil_lin[1] * 1.28f, 0.23f) * shade, 0.14f, 0.78f);
		out[2] = terrain_clampf(fmaxf(soil_lin[2] * 1.24f, 0.155f) * shade, 0.10f, 0.68f);
	}
	else if (r_pal < 0.75f)
	{
		/* Deeper stratified canyon red-brown shale / ironstone (crisp dark value contrast) */
		out[0] = terrain_clampf((soil_lin[0] * 0.68f + 0.032f) * shade, 0.08f, 0.46f);
		out[1] = terrain_clampf((soil_lin[1] * 0.60f + 0.022f) * shade, 0.055f, 0.36f);
		out[2] = terrain_clampf((soil_lin[2] * 0.56f + 0.016f) * shade, 0.038f, 0.28f);
	}
	else
	{
		/* Cool sun-bleached grey-tan weathered limestone */
		out[0] = terrain_clampf((0.26f * 0.62f + soil_lin[0] * 0.75f * 0.38f) * shade, 0.13f, 0.70f);
		out[1] = terrain_clampf((0.25f * 0.62f + soil_lin[1] * 0.75f * 0.38f) * shade, 0.12f, 0.68f);
		out[2] = terrain_clampf((0.23f * 0.62f + soil_lin[2] * 0.75f * 0.38f) * shade, 0.11f, 0.66f);
	}
}

/* Tier B medium angular scree stone: 4-sided buried base + 2-vertex tilted fracture ridge
 * (6 verts / 6 watertight outward CCW tris, never floating, pale dusty top faces). */
static int clutter_emit_scree_medium(struct clutter_builder *cb,
	const float origin[3], const float surf_n[3],
	float radius, float aspect_y, float aspect_z, float yaw,
	const float tint[3], float kind_f, uint32_t seed, uint16_t mat_id)
{
	static const uint8_t tris[6][3] = {
		{ 0, 1, 4 }, { 1, 2, 5 }, { 1, 5, 4 },
		{ 2, 3, 5 }, { 3, 0, 4 }, { 3, 4, 5 }
	};
	float tx[3], ty[3], up[3] = { surf_n[0], surf_n[1], surf_n[2] };
	float cy = cosf(yaw), sy = sinf(yaw);
	float rx = radius, ry = radius * aspect_y, h = radius * aspect_z;
	float lpos[6][3], wpos[6][3], vnorm[6][3], vh[6];
	uint32_t base_v, i;

	if (!clutter_builder_reserve(cb, 6u, 6u))
		return 0;
	{
		float ref[3] = { cy, sy, 0.0f };
		terrain_ortho_tangent(up, ref, tx);
		ty[0] = up[1] * tx[2] - up[2] * tx[1];
		ty[1] = up[2] * tx[0] - up[0] * tx[2];
		ty[2] = up[0] * tx[1] - up[1] * tx[0];
	}

	for (i = 0u; i < 4u; i++)
	{
		float r_phi = (float)(terrain_hash_u32(seed + i * 97u + 13u) & 0xFFFFu) * (1.0f / 65535.0f);
		float r_rad = (float)(terrain_hash_u32(seed + i * 193u + 31u) & 0xFFFFu) * (1.0f / 65535.0f);
		float phi = ((float)i + 0.36f * (r_phi - 0.5f)) * (0.5f * (float)M_PI);
		float rj = 0.78f + 0.42f * r_rad;
		lpos[i][0] = cosf(phi) * rj * rx;
		lpos[i][1] = sinf(phi) * rj * ry;
		lpos[i][2] = -0.42f * h - 0.0045f;
		vh[i] = 0.0f;
	}
	{
		float r0 = (float)(terrain_hash_u32(seed ^ 0x41c64e6du) & 0xFFFFu) * (1.0f / 65535.0f);
		float r1 = (float)(terrain_hash_u32(seed ^ 0x6c078965u) & 0xFFFFu) * (1.0f / 65535.0f);
		float r2 = (float)(terrain_hash_u32(seed ^ 0x9e3779b9u) & 0xFFFFu) * (1.0f / 65535.0f);
		float r3 = (float)(terrain_hash_u32(seed ^ 0x85ebca6bu) & 0xFFFFu) * (1.0f / 65535.0f);
		/* Asymmetric tilted ridge vertices 4 (near edge 0-1-3) and 5 (near edge 1-2-3) */
		lpos[4][0] = (0.28f + 0.18f * (r0 - 0.5f)) * rx;
		lpos[4][1] = (-0.18f + 0.24f * (r1 - 0.5f)) * ry;
		lpos[4][2] = h * (0.78f + 0.28f * r2);
		vh[4] = 0.92f;

		lpos[5][0] = (-0.28f + 0.18f * (r1 - 0.5f)) * rx;
		lpos[5][1] = (0.18f + 0.24f * (r0 - 0.5f)) * ry;
		lpos[5][2] = h * (0.64f + 0.30f * r3);
		vh[5] = 0.84f;
	}

	for (i = 0u; i < 6u; i++)
	{
		wpos[i][0] = origin[0] + tx[0] * lpos[i][0] + ty[0] * lpos[i][1] + up[0] * lpos[i][2];
		wpos[i][1] = origin[1] + tx[1] * lpos[i][0] + ty[1] * lpos[i][1] + up[1] * lpos[i][2];
		wpos[i][2] = origin[2] + tx[2] * lpos[i][0] + ty[2] * lpos[i][1] + up[2] * lpos[i][2];
		vnorm[i][0] = vnorm[i][1] = vnorm[i][2] = 0.0f;
	}
	for (i = 0u; i < 6u; i++)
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
			vnorm[vi][0] += fnx; vnorm[vi][1] += fny; vnorm[vi][2] += fnz;
		}
	}

	base_v = cb->v_count;
	for (i = 0u; i < 6u; i++)
	{
		float nw[3] = { vnorm[i][0], vnorm[i][1], vnorm[i][2] };
		float nlen = sqrtf(nw[0] * nw[0] + nw[1] * nw[1] + nw[2] * nw[2]);
		float tw[3];
		float vj = 0.90f + 0.20f * ((float)(terrain_hash_u32(seed + i * 613u + 5u) & 0xFFFFu) * (1.0f / 65535.0f));
		float shade_v = (i >= 4u ? 1.08f : 0.78f) * vj;
		float dust = (i >= 4u && mat_id != XGPU_TERRAIN_CLUTTER_MAT_SCREE) ? 0.014f : 0.0f;
		float cr = terrain_clampf(tint[0] * shade_v + dust, 0.015f, 0.98f);
		float cg = terrain_clampf(tint[1] * shade_v + dust * 0.82f, 0.015f, 0.98f);
		float cb_c = terrain_clampf(tint[2] * shade_v + dust * 0.60f, 0.012f, 0.98f);
		struct xgpu_terrain_rt_vertex *a;

		if (nlen > 1.0e-8f) { nw[0] /= nlen; nw[1] /= nlen; nw[2] /= nlen; }
		else { nw[0] = up[0]; nw[1] = up[1]; nw[2] = up[2]; }
		if (i < 4u)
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
	cb->v_count += 6u;

	for (i = 0u; i < 6u; i++)
	{
		uint32_t ti = cb->t_count++;
		cb->idx[ti * 3u + 0u] = base_v + tris[i][0];
		cb->idx[ti * 3u + 1u] = base_v + tris[i][1];
		cb->idx[ti * 3u + 2u] = base_v + tris[i][2];
		cb->mat[ti] = mat_id;
	}
	return 1;
}

/* Tier C fine gravel chip: crisp closed 4-vert / 4-tri tetrahedral pebble buried into dirt. */
static int clutter_emit_gravel_chip(struct clutter_builder *cb,
	const float origin[3], const float surf_n[3],
	float radius, float aspect_y, float aspect_z, float yaw,
	const float tint[3], float kind_f, uint32_t seed, uint16_t mat_id)
{
	static const uint8_t tris[4][3] = {
		{ 0, 1, 3 }, { 1, 2, 3 }, { 2, 0, 3 }, { 0, 2, 1 }
	};
	float tx[3], ty[3], up[3] = { surf_n[0], surf_n[1], surf_n[2] };
	float cy = cosf(yaw), sy = sinf(yaw);
	float rx = radius, ry = radius * aspect_y, h = radius * aspect_z;
	float lpos[4][3], wpos[4][3], vnorm[4][3];
	uint32_t base_v, i;

	if (!clutter_builder_reserve(cb, 4u, 4u))
		return 0;
	{
		float ref[3] = { cy, sy, 0.0f };
		terrain_ortho_tangent(up, ref, tx);
		ty[0] = up[1] * tx[2] - up[2] * tx[1];
		ty[1] = up[2] * tx[0] - up[0] * tx[2];
		ty[2] = up[0] * tx[1] - up[1] * tx[0];
	}

	for (i = 0u; i < 3u; i++)
	{
		float r_phi = (float)(terrain_hash_u32(seed + i * 107u + 17u) & 0xFFFFu) * (1.0f / 65535.0f);
		float r_rad = (float)(terrain_hash_u32(seed + i * 211u + 37u) & 0xFFFFu) * (1.0f / 65535.0f);
		float phi = ((float)i + 0.34f * (r_phi - 0.5f)) * (2.0f * (float)M_PI / 3.0f);
		float rj = 0.80f + 0.40f * r_rad;
		lpos[i][0] = cosf(phi) * rj * rx;
		lpos[i][1] = sinf(phi) * rj * ry;
		lpos[i][2] = -0.38f * h - 0.0030f;
	}
	{
		float r0 = (float)(terrain_hash_u32(seed ^ 0x517cc1b7u) & 0xFFFFu) * (1.0f / 65535.0f);
		float r1 = (float)(terrain_hash_u32(seed ^ 0x2545f491u) & 0xFFFFu) * (1.0f / 65535.0f);
		lpos[3][0] = (r0 - 0.5f) * 0.42f * rx;
		lpos[3][1] = (r1 - 0.5f) * 0.42f * ry;
		lpos[3][2] = 0.88f * h;
	}

	for (i = 0u; i < 4u; i++)
	{
		wpos[i][0] = origin[0] + tx[0] * lpos[i][0] + ty[0] * lpos[i][1] + up[0] * lpos[i][2];
		wpos[i][1] = origin[1] + tx[1] * lpos[i][0] + ty[1] * lpos[i][1] + up[1] * lpos[i][2];
		wpos[i][2] = origin[2] + tx[2] * lpos[i][0] + ty[2] * lpos[i][1] + up[2] * lpos[i][2];
		vnorm[i][0] = vnorm[i][1] = vnorm[i][2] = 0.0f;
	}
	/* Accumulate upward side faces for clean sunlit lighting (skip buried bottom face 3) */
	for (i = 0u; i < 3u; i++)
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
			vnorm[vi][0] += fnx; vnorm[vi][1] += fny; vnorm[vi][2] += fnz;
		}
	}

	base_v = cb->v_count;
	for (i = 0u; i < 4u; i++)
	{
		float nw[3] = { vnorm[i][0], vnorm[i][1], vnorm[i][2] };
		float nlen = sqrtf(nw[0] * nw[0] + nw[1] * nw[1] + nw[2] * nw[2]);
		float tw[3];
		float shade_v = (i == 3u) ? 1.08f : 0.80f;
		float dust = (i == 3u && mat_id != XGPU_TERRAIN_CLUTTER_MAT_SCREE) ? 0.015f : 0.0f;
		float cr = terrain_clampf(tint[0] * shade_v + dust, 0.015f, 0.98f);
		float cg = terrain_clampf(tint[1] * shade_v + dust * 0.82f, 0.015f, 0.98f);
		float cb_c = terrain_clampf(tint[2] * shade_v + dust * 0.60f, 0.012f, 0.98f);
		struct xgpu_terrain_rt_vertex *a;

		if (nlen > 1.0e-8f) { nw[0] /= nlen; nw[1] /= nlen; nw[2] /= nlen; }
		else { nw[0] = up[0]; nw[1] = up[1]; nw[2] = up[2]; }
		nw[0] = nw[0] * 0.75f + up[0] * 0.25f;
		nw[1] = nw[1] * 0.75f + up[1] * 0.25f;
		nw[2] = nw[2] * 0.75f + up[2] * 0.25f;
		nlen = sqrtf(nw[0] * nw[0] + nw[1] * nw[1] + nw[2] * nw[2]);
		if (nlen > 1.0e-8f) { nw[0] /= nlen; nw[1] /= nlen; nw[2] /= nlen; }
		terrain_ortho_tangent(nw, tx, tw);

		cb->pos[(base_v + i) * 3u + 0u] = wpos[i][0];
		cb->pos[(base_v + i) * 3u + 1u] = wpos[i][1];
		cb->pos[(base_v + i) * 3u + 2u] = wpos[i][2];

		a = &cb->attr[base_v + i];
		a->uv[0] = (i == 3u) ? 0.90f : 0.05f;
		a->uv[1] = (float)(seed & 0xFFu) * (1.0f / 255.0f);
		a->normal = terrain_encode_oct16(nw[0], nw[1], nw[2]);
		a->tangent = terrain_encode_oct16(tw[0], tw[1], tw[2]);
		a->lightmap_uv = terrain_pack_unorm2x16(cr, cg);
		a->flags = terrain_pack_unorm2x16(cb_c, kind_f);
	}
	cb->v_count += 4u;

	for (i = 0u; i < 4u; i++)
	{
		uint32_t ti = cb->t_count++;
		cb->idx[ti * 3u + 0u] = base_v + tris[i][0];
		cb->idx[ti * 3u + 1u] = base_v + tris[i][1];
		cb->idx[ti * 3u + 2u] = base_v + tris[i][2];
		cb->mat[ti] = mat_id;
	}
	return 1;
}

/* Wave 56B Hero Tier SOTA 3D Grass Blade Tuft:
 * 3..10 slender, gracefully arched 3-segment blades (7 verts / 5 tris each, smooth cubic droop &
 * needle taper), golden-angle fan, deep root burial (-0.014 wu), rich Classic Halo 1 emerald-forest
 * chlorophyll base harmonized with local soil_lin, and exact uv[0] = tip_t [0..1] for root-to-tip AO
 * and backlit chlorophyll subsurface transmission. */
static int clutter_emit_grass_tuft_hero(struct clutter_builder *cb,
	const float origin[3], const float surf_n[3],
	float base_height, float yaw0, const float soil_lin[3],
	float grass_mask, float clump, float vigor, float wind_x, float wind_y,
	float patch_dry, float aridity, uint32_t seed, int blade_count)
{
	static const float t_prof[7]   = { 0.0f, 0.0f, 0.36f, 0.36f, 0.72f, 0.72f, 1.0f };
	static const float s_prof[7]   = { -1.0f, 1.0f, -1.0f, 1.0f, -1.0f, 1.0f, 0.0f };
	static const float w_prof[7]   = { 1.00f, 1.00f, 0.74f, 0.74f, 0.36f, 0.36f, 0.0f };
	static const float lum_prof[7] = { 0.24f, 0.24f, 0.64f, 0.64f, 0.96f, 0.96f, 1.12f };
	static const uint8_t btri[5][3] = {
		{ 0, 1, 2 }, { 1, 3, 2 }, { 2, 3, 4 }, { 3, 5, 4 }, { 4, 5, 6 }
	};
	float up[3], tx[3], ty[3];
	int b;

	if (blade_count < 3) blade_count = 3;
	if (blade_count > 10) blade_count = 10;
	if (!clutter_builder_reserve(cb, (uint32_t)(blade_count * 7), (uint32_t)(blade_count * 5)))
		return 0;

	/* Blend growth axis toward world +Z for natural upright meadow tufts on hillsides */
	up[0] = surf_n[0] * 0.35f;
	up[1] = surf_n[1] * 0.35f;
	up[2] = surf_n[2] * 0.35f + 0.65f;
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
		float blade_rank = (float)(terrain_hash_u32(bs3 ^ 0x9e3779b1u) & 0xFFFFu) * (1.0f / 65535.0f);

		float phi = yaw0 + ((float)b * 0.381966f + 0.16f * (r0 - 0.5f)) * (2.0f * (float)M_PI);
		float cphi = cosf(phi), sphi = sinf(phi);
		float dr_x = cphi, dr_y = sphi;
		float rt_x = -sphi, rt_y = cphi;
		float root_r = 0.0020f + 0.0150f * sqrtf(r1);
		float root_lx = dr_x * root_r;
		float root_ly = dr_y * root_r;

		/* Natural lush meadow height variation + occasional graceful tall tip blades */
		float bh = base_height * (0.72f + 0.56f * r2);
		if (r5 > 0.88f && grass_mask > 0.45f && aridity <= 1.20f)
			bh = terrain_clampf(bh * 1.28f, 0.10f, 0.19f);

		/* Restrained organic per-blade warmth/straw cure (keeps healthy meadows lush emerald green!) */
		float rq_x = (origin[0] + root_lx) * 0.8f + (origin[1] + root_ly) * 0.6f;
		float rq_y = (origin[1] + root_ly) * 0.8f - (origin[0] + root_lx) * 0.6f;
		float local_patch = 0.62f * (0.5f + 0.5f * terrain_noise2(rq_x * 2.94f, rq_y * 2.94f, 931u)) +
			0.38f * (0.5f + 0.5f * terrain_noise2(rq_x * 11.9f, rq_y * 11.9f, 937u));
		float patch_eff = 0.55f * local_patch + 0.45f * patch_dry;
		float h_lo = (aridity > 1.20f) ? 0.055f : 0.036f;
		float h_hi = (aridity > 1.20f) ? 0.130f : 0.092f;
		float short_f = 1.0f - terrain_smoothstep(h_lo, h_hi, bh);
		float arid_eff = terrain_clampf(aridity * (0.75f + 0.30f * (1.0f - grass_mask)) +
			0.20f * (1.0f - vigor), 0.0f, 1.50f);
		float chance = short_f * (0.18f + 0.24f * arid_eff + 0.90f * (patch_eff - 0.5f));
		float dry = 0.62f * terrain_smoothstep(0.0f, 1.0f, short_f * 2.5f) *
			terrain_smoothstep(0.0f, 1.0f, (chance - r4 + 0.04f) * 5.2f);
		if (aridity > 1.20f)
		{
			float border_p = terrain_smoothstep(0.10f, 0.24f, r4 + 0.25f * (patch_eff - 0.5f));
			float border_floor = (0.30f + 0.56f * border_p);
			if (border_floor > dry)
				dry = border_floor;
			bh *= (1.0f - 0.10f * dry);
		}

		/* Slender, realistic Halo 1 meadow blade half-width (0.0022..0.0036 wu = 1.3..2.2 cm full width
		 * at soil root, tapering smoothly through 74% -> 36% -> needle tip — ZERO corn-stalk ribbons!). */
		float bw = (0.0022f + 0.0014f * r3) * (1.0f - 0.10f * dry);

		float droop = terrain_clampf(0.28f + 0.48f * r5 * r5 + 0.35f * dry, 0.12f, 0.95f);
		float lean_mag = 0.28f + 0.44f * r0 + 0.38f * droop;
		float lean_lx = bh * (dr_x * lean_mag + wind_x * (0.48f + 0.42f * clump));
		float lean_ly = bh * (dr_y * lean_mag + wind_y * (0.48f + 0.42f * clump));
		float twist = (r3 - 0.5f) * 0.72f;

		/* Deep Classic Halo 1 emerald-forest chlorophyll base harmonized with local soil_lin */
		float var_shade = 0.84f + 0.34f * r1;
		float soil_gr_r = terrain_clampf(soil_lin[0] * 0.54f, 0.032f, 0.12f);
		float soil_gr_g = terrain_clampf(soil_lin[1] * 1.12f, 0.130f, 0.26f);
		float soil_gr_b = terrain_clampf(soil_lin[2] * 0.42f, 0.014f, 0.055f);
		float gr_r = (0.058f * 0.62f + soil_gr_r * 0.38f) * var_shade;
		float gr_g = (0.195f * 0.62f + soil_gr_g * 0.38f) * var_shade;
		float gr_b = (0.032f * 0.62f + soil_gr_b * 0.38f) * var_shade;

		float straw_val = 0.84f + 0.26f * r2;
		float sr_d = terrain_clampf((0.86f + (r5 - 0.5f) * 0.06f) * straw_val, 0.05f, 1.0f);
		float sg_d = terrain_clampf((0.72f + (r5 - 0.5f) * 0.08f) * straw_val, 0.05f, 1.0f);
		float sb_d = terrain_clampf((0.34f + (r5 - 0.5f) * 0.14f) * straw_val, 0.02f, 1.0f);
		float st_r = sr_d * sr_d * (0.82f + 0.18f * sr_d) * 0.52f;
		float st_g = sg_d * sg_d * (0.82f + 0.18f * sg_d) * 0.52f;
		float st_b = sb_d * sb_d * (0.82f + 0.18f * sb_d) * 0.52f;

		uint32_t base_v = cb->v_count;
		uint32_t k, ti;

		for (k = 0u; k < 7u; k++)
		{
			float t = t_prof[k];
			float side = s_prof[k];
			float curve = t * t * 0.72f + t * 0.28f;
			float w_t = bw * side * w_prof[k];
			float lx = root_lx + lean_lx * curve + (rt_x + dr_x * twist * t) * w_t;
			float ly = root_ly + lean_ly * curve + (rt_y + dr_y * twist * t) * w_t;
			/* Deep -0.014 wu root burial hugs uneven hills & ridges cleanly with zero floating */
			float lz = -0.0140f + bh * (1.28f * t - 0.20f * t * t - 0.64f * droop * t * t * t);
			float dry_w = dry * (0.45f + 0.55f * t);
			float lum = lum_prof[k];
			float cr = terrain_clampf((gr_r * (1.0f - dry_w) + st_r * dry_w) * lum, 0.010f, 0.90f);
			float cg = terrain_clampf((gr_g * (1.0f - dry_w) + st_g * dry_w) * lum, 0.018f, 0.90f);
			float cb_c = terrain_clampf((gr_b * (1.0f - dry_w) + st_b * dry_w) * lum, 0.006f, 0.84f);
			float nw[3], tw[3], nlen;
			struct xgpu_terrain_rt_vertex *a;

			if (t > 0.0f && lz < 0.0020f)
				lz = 0.0020f;

			cb->pos[(base_v + k) * 3u + 0u] = origin[0] + tx[0] * lx + ty[0] * ly + up[0] * lz;
			cb->pos[(base_v + k) * 3u + 1u] = origin[1] + tx[1] * lx + ty[1] * ly + up[1] * lz;
			cb->pos[(base_v + k) * 3u + 2u] = origin[2] + tx[2] * lx + ty[2] * ly + up[2] * lz;

			{
				float ox = tx[0] * dr_x + ty[0] * dr_y;
				float oy = tx[1] * dr_x + ty[1] * dr_y;
				float oz = tx[2] * dr_x + ty[2] * dr_y;
				float lat_x = rt_x + dr_x * twist * t;
				float lat_y = rt_y + dr_y * twist * t;
				float lat_s = (side < -0.5f) ? -1.0f : 1.0f;
				float sx = (tx[0] * lat_x + ty[0] * lat_y) * lat_s;
				float sy = (tx[1] * lat_x + ty[1] * lat_y) * lat_s;
				float sz = (tx[2] * lat_x + ty[2] * lat_y) * lat_s;
				float slen = sqrtf(sx * sx + sy * sy + sz * sz);

				/* Smooth upward sky-bent canopy normal + gentle arch curvature along blade */
				nw[0] = up[0] * (0.58f + 0.32f * t) + ox * (0.42f - 0.22f * t);
				nw[1] = up[1] * (0.58f + 0.32f * t) + oy * (0.42f - 0.22f * t);
				nw[2] = up[2] * (0.58f + 0.32f * t) + oz * (0.42f - 0.22f * t);
				nlen = sqrtf(nw[0] * nw[0] + nw[1] * nw[1] + nw[2] * nw[2]);
				if (nlen > 1.0e-8f) { nw[0] /= nlen; nw[1] /= nlen; nw[2] /= nlen; }
				else { nw[0] = up[0]; nw[1] = up[1]; nw[2] = up[2]; }
				if (slen > 1.0e-8f) { tw[0] = sx / slen; tw[1] = sy / slen; tw[2] = sz / slen; }
				else { tw[0] = tx[0]; tw[1] = tx[1]; tw[2] = tx[2]; }
			}

			a = &cb->attr[base_v + k];
			a->uv[0] = t;
			a->uv[1] = dry;
			a->normal = terrain_encode_oct16(nw[0], nw[1], nw[2]);
			a->tangent = terrain_encode_oct16(tw[0], tw[1], tw[2]);
			a->lightmap_uv = terrain_pack_unorm2x16(cr, cg);
			a->flags = terrain_pack_unorm2x16(cb_c, blade_rank);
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

/* Wave 56B LOD1 Mid-Range Seamless Blade Carpet (proto_id = 2 across BEACH, DESERT, FOREST):
 * 9 slender gracefully arched 2-segment blades (45 verts / 27 tris) across 3 organic asymmetric
 * micro-hubs spanning a 0.26 wu (79 cm) footprint, bridging 17..68.6 m smoothly with zero gaps! */
static int clutter_emit_mid_carpet_tuft(struct clutter_builder *cb,
	uint32_t biome, float footprint_r, float height_scale, float dry_base, uint32_t seed)
{
	static const float t_prof[5]   = { 0.0f, 0.0f, 0.52f, 0.52f, 1.0f };
	static const float s_prof[5]   = { -1.0f, 1.0f, -1.0f, 1.0f, 0.0f };
	static const float w_prof[5]   = { 0.96f, 0.96f, 0.56f, 0.56f, 0.0f };
	static const float lum_prof[5] = { 0.24f, 0.24f, 0.84f, 0.84f, 1.10f };
	static const uint8_t btri[3][3] = {
		{ 0, 1, 2 }, { 1, 3, 2 }, { 2, 3, 4 }
	};
	static const float hub_xy[3][2] = {
		{ -0.40f, -0.24f },
		{  0.44f, -0.14f },
		{ -0.04f,  0.42f }
	};
	static const float hub_h[3] = { 0.94f, 1.06f, 0.90f };
	static const uint8_t rib_hub[9] = { 0u, 0u, 0u, 1u, 1u, 1u, 2u, 2u, 2u };
	const int NUM_BLADES = 9;
	float base_r, base_g, base_b, h_min, h_span;
	int b;

	if (!clutter_builder_reserve(cb, (uint32_t)(NUM_BLADES * 5), (uint32_t)(NUM_BLADES * 3)))
		return 0;

	if (biome == XGPU_SCENERY_ROCK_FOREST)
	{
		base_r = 0.050f; base_g = 0.185f; base_b = 0.030f;
		h_min = 0.070f; h_span = 0.056f;
	}
	else if (biome == XGPU_SCENERY_ROCK_BEACH)
	{
		base_r = 0.062f; base_g = 0.188f; base_b = 0.034f;
		h_min = 0.064f; h_span = 0.050f;
	}
	else /* DESERT (Blood Gulch canyon emerald turf) */
	{
		base_r = 0.066f; base_g = 0.175f; base_b = 0.030f;
		h_min = 0.056f; h_span = 0.044f;
	}

	for (b = 0; b < NUM_BLADES; b++)
	{
		uint32_t bs = terrain_hash_u32(seed ^ ((uint32_t)b * 0x9e3779b1u + 0x3c6ef372u));
		float r0 = (float)(bs & 0xFFFFu) * (1.0f / 65535.0f);
		float r1 = (float)((bs >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
		uint32_t bs2 = terrain_hash_u32(bs ^ 0x85ebca6bu);
		float r2 = (float)(bs2 & 0xFFFFu) * (1.0f / 65535.0f);
		float r3 = (float)((bs2 >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
		uint32_t bs3 = terrain_hash_u32(bs2 ^ 0xc2b2ae35u);
		float r4 = (float)(bs3 & 0xFFFFu) * (1.0f / 65535.0f);
		float r5 = (float)((bs3 >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
		uint32_t hi = (uint32_t)rib_hub[b];
		float blade_rank = 0.06f + 0.92f * r4;

		float sub_ang = (float)b * 2.39996323f + (r0 - 0.5f) * 1.10f;
		float sub_r = footprint_r * (0.10f + 0.30f * sqrtf(r1));
		float root_lx = hub_xy[hi][0] * footprint_r + cosf(sub_ang) * sub_r;
		float root_ly = hub_xy[hi][1] * footprint_r + sinf(sub_ang) * sub_r;
		float rad_u = terrain_clampf(sqrtf(root_lx * root_lx + root_ly * root_ly) / footprint_r, 0.0f, 1.25f);

		float phi = (float)b * 2.39996323f + (r0 - 0.5f) * 0.85f;
		float cphi = cosf(phi), sphi = sinf(phi);
		float rt_x = -sphi, rt_y = cphi;

		float bh = (h_min + h_span * r2) * height_scale * hub_h[hi] * (1.0f - 0.12f * rad_u);
		float bw = 0.0055f + 0.0030f * r3;
		float dry = terrain_clampf(dry_base * (0.35f + 0.70f * r5), 0.0f, 0.36f);
		float droop = 0.24f + 0.32f * r5;
		float lean_mag = 0.38f + 0.40f * r1;
		float lean_lx = bh * (cphi * lean_mag + 0.18f);
		float lean_ly = bh * (sphi * lean_mag + 0.06f * (r3 - 0.5f));
		float twist = (r3 - 0.5f) * 0.62f;

		float var_shade = 0.84f + 0.30f * r1;
		float gr_r = base_r * var_shade;
		float gr_g = base_g * var_shade;
		float gr_b = base_b * var_shade;
		float straw_val = 0.84f + 0.22f * r2;
		float st_r = 0.265f * straw_val;
		float st_g = 0.205f * straw_val;
		float st_b = 0.052f * straw_val;
		uint32_t base_v = cb->v_count;
		uint32_t k, ti;

		for (k = 0u; k < 5u; k++)
		{
			float t = t_prof[k];
			float side = s_prof[k];
			float curve = t * t * 0.66f + t * 0.34f;
			float w_t = bw * side * w_prof[k];
			float lx = root_lx + lean_lx * curve + (rt_x + cphi * twist * t) * w_t;
			float ly = root_ly + lean_ly * curve + (rt_y + sphi * twist * t) * w_t;
			float lz = -0.0180f - 0.0080f * rad_u * rad_u +
				bh * (1.26f * t - 0.24f * t * t - 0.60f * droop * t * t * t);
			float dry_w = dry * (0.40f + 0.60f * t);
			float lum = lum_prof[k];
			float cr = terrain_clampf((gr_r * (1.0f - dry_w) + st_r * dry_w) * lum, 0.010f, 0.88f);
			float cg = terrain_clampf((gr_g * (1.0f - dry_w) + st_g * dry_w) * lum, 0.016f, 0.88f);
			float cb_c = terrain_clampf((gr_b * (1.0f - dry_w) + st_b * dry_w) * lum, 0.006f, 0.80f);
			float lat_x = rt_x + cphi * twist * t;
			float lat_y = rt_y + sphi * twist * t;
			float lat_s = (side < -0.5f) ? -1.0f : 1.0f;
			float sx = lat_x * lat_s;
			float sy = lat_y * lat_s;
			float slen = sqrtf(sx * sx + sy * sy);
			float nw[3], tw[3], nlen;
			struct xgpu_terrain_rt_vertex *a;

			if (t > 0.0f && lz < 0.0025f)
				lz = 0.0025f;

			cb->pos[(base_v + k) * 3u + 0u] = lx;
			cb->pos[(base_v + k) * 3u + 1u] = ly;
			cb->pos[(base_v + k) * 3u + 2u] = lz;

			if (slen > 1.0e-8f) { tw[0] = sx / slen; tw[1] = sy / slen; tw[2] = 0.0f; }
			else { tw[0] = 1.0f; tw[1] = 0.0f; tw[2] = 0.0f; }

			nw[0] = cphi * (0.36f - 0.16f * t) + tw[0] * (0.20f * (1.0f - 0.50f * t));
			nw[1] = sphi * (0.36f - 0.16f * t) + tw[1] * (0.20f * (1.0f - 0.50f * t));
			nw[2] = 0.72f + 0.18f * t;
			nlen = sqrtf(nw[0] * nw[0] + nw[1] * nw[1] + nw[2] * nw[2]);
			if (nlen > 1.0e-8f) { nw[0] /= nlen; nw[1] /= nlen; nw[2] /= nlen; }
			else { nw[0] = 0.0f; nw[1] = 0.0f; nw[2] = 1.0f; }

			a = &cb->attr[base_v + k];
			a->uv[0] = t;
			a->uv[1] = dry;
			a->normal = terrain_encode_oct16(nw[0], nw[1], nw[2]);
			a->tangent = terrain_encode_oct16(tw[0], tw[1], tw[2]);
			a->lightmap_uv = terrain_pack_unorm2x16(cr, cg);
			a->flags = terrain_pack_unorm2x16(cb_c, blade_rank);
		}
		cb->v_count += 5u;

		for (ti = 0u; ti < 3u; ti++)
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

/* Tier 2 Midfield & Far Merged Macro-Tuft Clump (Wave 53B, proto_id = 3):
 * Broad, chunky, low-poly merged meadow-tuft silhouette (8 clustered arching ribbons = 40 verts / 24 tris!)
 * spanning 0.44..0.60 wu footprint x 0.12..0.20 wu tall. Each ribbon represents a merged sheaf of 4-6 blades
 * (0.052..0.088 wu wide at base/mid-height) so silhouettes stay >= 1.3 px wide out to 40+ wu under 0.58x FSR
 * + ReBLUR, catching sunlit highlights and coherent wind waves across entire Halo valleys at 35x fewer tris! */
static int clutter_emit_macro_tuft(struct clutter_builder *cb,
	uint32_t biome, float footprint_r, float height_scale, float dry_base, uint32_t seed)
{
	static const float t_prof[5]   = { 0.0f, 0.0f, 0.52f, 0.52f, 1.0f };
	static const float s_prof[5]   = { -1.0f, 1.0f, -1.0f, 1.0f, 0.0f };
	static const float w_prof[5]   = { 0.88f, 0.88f, 0.94f, 0.94f, 0.0f };
	static const float lum_prof[5] = { 0.32f, 0.32f, 0.92f, 0.92f, 1.16f };
	static const uint8_t btri[3][3] = {
		{ 0, 1, 2 }, { 1, 3, 2 }, { 2, 3, 4 }
	};
	static const float up[3] = { 0.0f, 0.0f, 1.0f };
	const int NUM_RIBBONS = 8;
	float base_r, base_g, base_b;
	int b;

	if (!clutter_builder_reserve(cb, (uint32_t)(NUM_RIBBONS * 5), (uint32_t)(NUM_RIBBONS * 3)))
		return 0;

	/* Biome-matched lush chlorophyll palette harmonized with near-hero grass & volumetric turf */
	if (biome == XGPU_SCENERY_ROCK_FOREST)
	{
		base_r = 0.088f; base_g = 0.215f; base_b = 0.036f;
	}
	else if (biome == XGPU_SCENERY_ROCK_BEACH)
	{
		base_r = 0.118f; base_g = 0.198f; base_b = 0.044f;
	}
	else /* DESERT (Blood Gulch warm olive-emerald valleys) */
	{
		base_r = 0.094f; base_g = 0.172f; base_b = 0.034f;
	}

	for (b = 0; b < NUM_RIBBONS; b++)
	{
		uint32_t bs = terrain_hash_u32(seed ^ ((uint32_t)b * 0x9e3779b1u + 0x243f6a88u));
		float r0 = (float)(bs & 0xFFFFu) * (1.0f / 65535.0f);
		float r1 = (float)((bs >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
		uint32_t bs2 = terrain_hash_u32(bs ^ 0x85ebca6bu);
		float r2 = (float)(bs2 & 0xFFFFu) * (1.0f / 65535.0f);
		float r3 = (float)((bs2 >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
		uint32_t bs3 = terrain_hash_u32(bs2 ^ 0xc2b2ae35u);
		float r4 = (float)(bs3 & 0xFFFFu) * (1.0f / 65535.0f);
		float r5 = (float)((bs3 >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
		int is_crown = (b < 2);
		/* Inner crown blades survive slightly longer in per-blade retirement stagger */
		float blade_rank = is_crown ? (0.72f + 0.28f * r4) : (0.10f + 0.68f * r4);

		float phi = is_crown
			? ((float)b * (float)M_PI + 0.85f * r0)
			: (((float)(b - 2) + 0.28f * (r0 - 0.5f)) * (2.0f * (float)M_PI / 6.0f) + 0.35f);
		float cphi = cosf(phi), sphi = sinf(phi);
		float rt_x = -sphi, rt_y = cphi;
		float root_r = is_crown
			? (footprint_r * (0.06f + 0.14f * r1))
			: (footprint_r * (0.24f + 0.36f * r1));
		float root_lx = cphi * root_r;
		float root_ly = sphi * root_r;

		float bh = (is_crown ? (0.195f + 0.052f * r2) : (0.152f + 0.054f * r2)) * height_scale;
		float bw = (is_crown ? (0.028f + 0.012f * r3) : (0.032f + 0.014f * r3));
		float dry = terrain_clampf(dry_base * (0.55f + 0.75f * r5) - (is_crown ? 0.12f : 0.0f), 0.0f, 0.78f);
		float droop = is_crown ? (0.16f + 0.14f * r5) : (0.28f + 0.26f * r5);
		float lean_mag = is_crown ? (0.24f + 0.22f * r0) : (0.52f + 0.36f * r0);
		float lean_lx = bh * (cphi * lean_mag + (biome == XGPU_SCENERY_ROCK_BEACH ? 0.28f : 0.14f));
		float lean_ly = bh * (sphi * lean_mag + (biome == XGPU_SCENERY_ROCK_BEACH ? 0.14f : 0.06f));
		float twist = (r3 - 0.5f) * 0.65f;

		float var_shade = 0.84f + 0.32f * r1;
		float gr_r = base_r * var_shade;
		float gr_g = base_g * var_shade;
		float gr_b = base_b * var_shade;
		float straw_val = 0.86f + 0.24f * r2;
		float st_r = 0.44f * straw_val;
		float st_g = 0.29f * straw_val;
		float st_b = 0.072f * straw_val;
		uint32_t base_v = cb->v_count;
		uint32_t k, ti;

		for (k = 0u; k < 5u; k++)
		{
			float t = t_prof[k];
			float side = s_prof[k];
			float curve = t * t * 0.64f + t * 0.36f;
			float w_t = bw * side * w_prof[k];
			float lx = root_lx + lean_lx * curve + (rt_x + cphi * twist * t) * w_t;
			float ly = root_ly + lean_ly * curve + (rt_y + sphi * twist * t) * w_t;
			/* Deeply buried root (-0.018 wu) so macro-tufts never float on 35-deg valley hillsides */
			float lz = -0.0180f + bh * (1.30f * t - 0.28f * t * t - 0.62f * droop * t * t * t);
			float dry_w = dry * (0.42f + 0.58f * t);
			float lum = lum_prof[k];
			float cr = terrain_clampf((gr_r * (1.0f - dry_w) + st_r * dry_w) * lum, 0.010f, 0.94f);
			float cg = terrain_clampf((gr_g * (1.0f - dry_w) + st_g * dry_w) * lum, 0.016f, 0.94f);
			float cb_c = terrain_clampf((gr_b * (1.0f - dry_w) + st_b * dry_w) * lum, 0.006f, 0.94f);
			float nw[3], tw[3], nlen;
			struct xgpu_terrain_rt_vertex *a;

			if (t > 0.0f && lz < 0.0040f)
				lz = 0.0040f;

			cb->pos[(base_v + k) * 3u + 0u] = lx;
			cb->pos[(base_v + k) * 3u + 1u] = ly;
			cb->pos[(base_v + k) * 3u + 2u] = lz;

			{
				float lat_x = rt_x + cphi * twist * t;
				float lat_y = rt_y + sphi * twist * t;
				float lat_s = (side < -0.5f) ? -1.0f : 1.0f;
				float sx = lat_x * lat_s;
				float sy = lat_y * lat_s;
				float slen = sqrtf(sx * sx + sy * sy);

				/* Distinct outward-arching ribbon normal for crisp sunlit vs shaded 3D clump contrast */
				nw[0] = cphi * (0.58f - 0.22f * t) + sx * 0.16f;
				nw[1] = sphi * (0.58f - 0.22f * t) + sy * 0.16f;
				nw[2] = up[2] * (0.52f + 0.36f * t);
				nlen = sqrtf(nw[0] * nw[0] + nw[1] * nw[1] + nw[2] * nw[2]);
				if (nlen > 1.0e-8f) { nw[0] /= nlen; nw[1] /= nlen; nw[2] /= nlen; }
				else { nw[0] = 0.0f; nw[1] = 0.0f; nw[2] = 1.0f; }
				if (slen > 1.0e-8f) { tw[0] = sx / slen; tw[1] = sy / slen; tw[2] = 0.0f; }
				else { tw[0] = 1.0f; tw[1] = 0.0f; tw[2] = 0.0f; }
			}

			a = &cb->attr[base_v + k];
			a->uv[0] = t;
			a->uv[1] = dry;
			a->normal = terrain_encode_oct16(nw[0], nw[1], nw[2]);
			a->tangent = terrain_encode_oct16(tw[0], tw[1], tw[2]);
			a->lightmap_uv = terrain_pack_unorm2x16(cr, cg);
			a->flags = terrain_pack_unorm2x16(cb_c, blade_rank);
		}
		cb->v_count += 5u;

		for (ti = 0u; ti < 3u; ti++)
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

/* Primitive 3: Compact bent dry straw thatch ribbon lying on soil in drying grass gaps
 * (4 verts / 2 tris, golden-straw palette matching earth6grass-0-0.webp). */
static int clutter_emit_straw(struct clutter_builder *cb,
	const float origin[3], const float surf_n[3],
	float length, float yaw, uint32_t seed)
{
	static const uint8_t stri[2][3] = { { 0, 1, 2 }, { 1, 3, 2 } };
	float tx[3], ty[3], up[3] = { surf_n[0], surf_n[1], surf_n[2] };
	float cy = cosf(yaw), sy = sinf(yaw);
	float r0 = (float)(terrain_hash_u32(seed ^ 0x3c6ef372u) & 0xFFFFu) * (1.0f / 65535.0f);
	float r1 = (float)(terrain_hash_u32(seed ^ 0xbb67ae85u) & 0xFFFFu) * (1.0f / 65535.0f);
	float r2 = (float)(terrain_hash_u32(seed ^ 0xa54ff53au) & 0xFFFFu) * (1.0f / 65535.0f);
	float hw = 0.0016f + 0.0014f * r0;
	float bend = 0.22f * (r1 - 0.5f) * length;
	float shade = 0.84f + 0.29f * r2;
	float cr = terrain_clampf(0.40f * shade, 0.12f, 0.86f);
	float cg = terrain_clampf(0.255f * shade, 0.08f, 0.68f);
	float cb_c = terrain_clampf(0.064f * shade, 0.02f, 0.26f);
	float straw_rank = (float)(terrain_hash_u32(seed ^ 0x6a09e667u) & 0xFFFFu) * (1.0f / 65535.0f);
	uint32_t lm_uv = terrain_pack_unorm2x16(cr, cg);
	uint32_t flg = terrain_pack_unorm2x16(cb_c, straw_rank);
	uint32_t base_v, k, ti;
	float pts[4][3];

	if (!clutter_builder_reserve(cb, 4u, 2u))
		return 0;
	{
		float ref[3] = { cy, sy, 0.0f };
		terrain_ortho_tangent(up, ref, tx);
		ty[0] = up[1] * tx[2] - up[2] * tx[1];
		ty[1] = up[2] * tx[0] - up[0] * tx[2];
		ty[2] = up[0] * tx[1] - up[1] * tx[0];
	}

	/* Arching straw strip: root (-0.5L, ±hw) -> bent tip (+0.5L, bend ± 0.35*hw) */
	pts[0][0] = -0.5f * length; pts[0][1] = -hw;               pts[0][2] = 0.0016f;
	pts[1][0] = -0.5f * length; pts[1][1] =  hw;               pts[1][2] = 0.0016f;
	pts[2][0] =  0.5f * length; pts[2][1] = bend - 0.35f * hw; pts[2][2] = 0.0038f;
	pts[3][0] =  0.5f * length; pts[3][1] = bend + 0.35f * hw; pts[3][2] = 0.0038f;

	base_v = cb->v_count;
	for (k = 0u; k < 4u; k++)
	{
		struct xgpu_terrain_rt_vertex *a;
		float lat_s = (k & 1u) ? 1.0f : -1.0f;
		cb->pos[(base_v + k) * 3u + 0u] = origin[0] + tx[0] * pts[k][0] + ty[0] * pts[k][1] + up[0] * pts[k][2];
		cb->pos[(base_v + k) * 3u + 1u] = origin[1] + tx[1] * pts[k][0] + ty[1] * pts[k][1] + up[1] * pts[k][2];
		cb->pos[(base_v + k) * 3u + 2u] = origin[2] + tx[2] * pts[k][0] + ty[2] * pts[k][1] + up[2] * pts[k][2];

		a = &cb->attr[base_v + k];
		a->uv[0] = k < 2u ? 0.40f : 0.90f;
		a->uv[1] = 1.0f;
		a->normal = terrain_encode_oct16(up[0], up[1], up[2]);
		a->tangent = terrain_encode_oct16(ty[0] * lat_s, ty[1] * lat_s, ty[2] * lat_s);
		a->lightmap_uv = lm_uv;
		a->flags = flg;
	}
	cb->v_count += 4u;

	for (ti = 0u; ti < 2u; ti++)
	{
		uint32_t idx_t = cb->t_count++;
		cb->idx[idx_t * 3u + 0u] = base_v + stri[ti][0];
		cb->idx[idx_t * 3u + 1u] = base_v + stri[ti][1];
		cb->idx[idx_t * 3u + 2u] = base_v + stri[ti][2];
		cb->mat[idx_t] = XGPU_TERRAIN_CLUTTER_MAT_GRASS;
	}
	return 1;
}

/* Primitive 4: Tall sunlit meadow seed-stalk accent (6 verts / 4 tris):
 * Slender arching chlorophyll stem transitioning into a warm golden-wheat spindle seed-head. */
static int clutter_emit_seed_stalk(struct clutter_builder *cb,
	const float origin[3], const float surf_n[3],
	float height, float yaw, float wind_x, float wind_y, uint32_t seed)
{
	static const float t_prof[6] = { 0.0f, 0.0f, 0.72f, 0.72f, 0.86f, 1.0f };
	static const float s_prof[6] = { -1.0f, 1.0f, -1.0f, 1.0f, 0.0f, 0.0f };
	static const uint8_t btri[4][3] = {
		{ 0, 1, 2 }, { 1, 3, 2 }, { 2, 3, 4 }, { 2, 4, 5 }
	};
	float up[3] = { surf_n[0], surf_n[1], surf_n[2] };
	float tx[3], ty[3];
	float cphi = cosf(yaw), sphi = sinf(yaw);
	float rt_x = -sphi, rt_y = cphi;
	float r0 = (float)(terrain_hash_u32(seed ^ 0x517cc1b7u) & 0xFFFFu) * (1.0f / 65535.0f);
	float r1 = (float)(terrain_hash_u32(seed ^ 0x9e3779b9u) & 0xFFFFu) * (1.0f / 65535.0f);
	float stalk_rank = (float)(terrain_hash_u32(seed ^ 0xbb67ae85u) & 0xFFFFu) * (1.0f / 65535.0f);
	float bw = 0.0028f + 0.0016f * r0;
	float lean_mag = 0.34f + 0.30f * r1;
	float lean_lx = height * (cphi * lean_mag + wind_x * 0.65f);
	float lean_ly = height * (sphi * lean_mag + wind_y * 0.65f);
	float droop = 0.35f + 0.30f * r0;
	uint32_t base_v, k, ti;

	if (!clutter_builder_reserve(cb, 6u, 4u))
		return 0;
	{
		float ref[3] = { 1.0f, 0.0f, 0.0f };
		terrain_ortho_tangent(up, ref, tx);
		ty[0] = up[1] * tx[2] - up[2] * tx[1];
		ty[1] = up[2] * tx[0] - up[0] * tx[2];
		ty[2] = up[0] * tx[1] - up[1] * tx[0];
	}

	base_v = cb->v_count;
	for (k = 0u; k < 6u; k++)
	{
		float t = t_prof[k];
		float side = s_prof[k];
		float curve = t * t * 0.68f + t * 0.32f;
		float w_scale = (k == 2u || k == 3u) ? 1.85f : (k == 4u ? 1.45f : (k == 5u ? 0.0f : 0.85f));
		float w_t = bw * side * w_scale;
		float lx = lean_lx * curve + rt_x * w_t + (k == 4u ? cphi * bw * 1.4f : 0.0f);
		float ly = lean_ly * curve + rt_y * w_t + (k == 4u ? sphi * bw * 1.4f : 0.0f);
		float lz = -0.0030f + height * (1.28f * t - 0.28f * t * t - 0.68f * droop * t * t * t);
		/* Stem olive-green -> warm golden-wheat seed-head tip */
		float head_w = terrain_smoothstep(0.55f, 0.80f, t);
		float lum = 0.56f + 0.78f * t;
		float cr = terrain_clampf((0.12f * (1.0f - head_w) + 0.34f * head_w) * lum, 0.02f, 0.94f);
		float cg = terrain_clampf((0.20f * (1.0f - head_w) + 0.26f * head_w) * lum, 0.03f, 0.94f);
		float cb_c = terrain_clampf((0.042f * (1.0f - head_w) + 0.095f * head_w) * lum, 0.01f, 0.94f);
		float nw[3], tw[3], nlen;
		struct xgpu_terrain_rt_vertex *a;

		cb->pos[(base_v + k) * 3u + 0u] = origin[0] + tx[0] * lx + ty[0] * ly + up[0] * lz;
		cb->pos[(base_v + k) * 3u + 1u] = origin[1] + tx[1] * lx + ty[1] * ly + up[1] * lz;
		cb->pos[(base_v + k) * 3u + 2u] = origin[2] + tx[2] * lx + ty[2] * ly + up[2] * lz;

		nw[0] = up[0] * (0.55f + 0.35f * t) + (tx[0] * cphi + ty[0] * sphi) * (0.45f - 0.20f * t);
		nw[1] = up[1] * (0.55f + 0.35f * t) + (tx[1] * cphi + ty[1] * sphi) * (0.45f - 0.20f * t);
		nw[2] = up[2] * (0.55f + 0.35f * t) + (tx[2] * cphi + ty[2] * sphi) * (0.45f - 0.20f * t);
		nlen = sqrtf(nw[0] * nw[0] + nw[1] * nw[1] + nw[2] * nw[2]);
		if (nlen > 1.0e-8f) { nw[0] /= nlen; nw[1] /= nlen; nw[2] /= nlen; }
		else { nw[0] = up[0]; nw[1] = up[1]; nw[2] = up[2]; }
		{
			float lat_s = (side < -0.5f) ? -1.0f : 1.0f;
			float sx = (tx[0] * rt_x + ty[0] * rt_y) * lat_s;
			float sy = (tx[1] * rt_x + ty[1] * rt_y) * lat_s;
			float sz = (tx[2] * rt_x + ty[2] * rt_y) * lat_s;
			float slen = sqrtf(sx * sx + sy * sy + sz * sz);
			if (slen > 1.0e-8f) { tw[0] = sx / slen; tw[1] = sy / slen; tw[2] = sz / slen; }
			else { tw[0] = tx[0]; tw[1] = tx[1]; tw[2] = tx[2]; }
		}

		a = &cb->attr[base_v + k];
		a->uv[0] = t;
		a->uv[1] = head_w;
		a->normal = terrain_encode_oct16(nw[0], nw[1], nw[2]);
		a->tangent = terrain_encode_oct16(tw[0], tw[1], tw[2]);
		a->lightmap_uv = terrain_pack_unorm2x16(cr, cg);
		a->flags = terrain_pack_unorm2x16(cb_c, stalk_rank);
	}
	cb->v_count += 6u;

	for (ti = 0u; ti < 4u; ti++)
	{
		uint32_t idx_t = cb->t_count++;
		cb->idx[idx_t * 3u + 0u] = base_v + btri[ti][0];
		cb->idx[idx_t * 3u + 1u] = base_v + btri[ti][1];
		cb->idx[idx_t * 3u + 2u] = base_v + btri[ti][2];
		cb->mat[idx_t] = XGPU_TERRAIN_CLUTTER_MAT_GRASS;
	}
	return 1;
}

/* Primitive 5: Arid desert canyon scrub / sagebrush rosette (5 verts / 3 tris per splayed sprig):
 * Woody stem anchored into sand flaring outward into wide cupped silvery-olive & golden-ochre sprigs. */
static int clutter_emit_arid_scrub_tuft(struct clutter_builder *cb,
	const float origin[3], const float surf_n[3],
	float base_height, float yaw0, uint32_t seed, int sprig_count)
{
	static const float t_prof[5]   = { 0.0f, 0.0f, 0.44f, 0.44f, 1.0f };
	static const float s_prof[5]   = { -1.0f, 1.0f, -1.0f, 1.0f, 0.0f };
	static const float w_prof[5]   = { 0.58f, 0.58f, 1.48f, 1.48f, 0.0f };
	static const float lum_prof[5] = { 0.44f, 0.44f, 0.96f, 0.96f, 1.20f };
	static const uint8_t btri[3][3] = { { 0, 1, 2 }, { 1, 3, 2 }, { 2, 3, 4 } };
	float up[3], tx[3], ty[3];
	int b;

	if (sprig_count < 3) sprig_count = 3;
	if (sprig_count > 7) sprig_count = 7;
	if (!clutter_builder_reserve(cb, (uint32_t)(sprig_count * 5), (uint32_t)(sprig_count * 3)))
		return 0;

	up[0] = surf_n[0] * 0.45f;
	up[1] = surf_n[1] * 0.45f;
	up[2] = surf_n[2] * 0.45f + 0.55f;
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

	for (b = 0; b < sprig_count; b++)
	{
		uint32_t bs = terrain_hash_u32(seed ^ ((uint32_t)b * 0x9e3779b1u + 0x243f6a88u));
		float r0 = (float)(bs & 0xFFFFu) * (1.0f / 65535.0f);
		float r1 = (float)((bs >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
		uint32_t bs2 = terrain_hash_u32(bs ^ 0x85ebca6bu);
		float r2 = (float)(bs2 & 0xFFFFu) * (1.0f / 65535.0f);
		float r3 = (float)((bs2 >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
		float rank = (float)(terrain_hash_u32(bs2 ^ 0xc2b2ae35u) & 0xFFFFu) * (1.0f / 65535.0f);

		float phi = yaw0 + ((float)b * 0.381966f + 0.16f * (r0 - 0.5f)) * (2.0f * (float)M_PI);
		float cphi = cosf(phi), sphi = sinf(phi);
		float rt_x = -sphi, rt_y = cphi;
		float root_r = 0.0035f + 0.016f * r1;
		float bh = base_height * (0.72f + 0.58f * r2);
		float bw = 0.0068f + 0.0046f * r3;
		float splay = 0.78f + 0.68f * r0;
		float lean_lx = bh * cphi * splay;
		float lean_ly = bh * sphi * splay;
		float sage_mix = 0.35f + 0.50f * r1;
		float dry_tag = 0.72f + 0.24f * r3;
		float shade = 0.82f + 0.34f * r2;
		/* Woody stem base -> dusty silvery-sage & dry canyon ochre sprig tips */
		float stem_r = 0.165f * shade, stem_g = 0.125f * shade, stem_b = 0.072f * shade;
		float leaf_r = (0.20f * sage_mix + 0.34f * (1.0f - sage_mix)) * shade;
		float leaf_g = (0.23f * sage_mix + 0.25f * (1.0f - sage_mix)) * shade;
		float leaf_b = (0.145f * sage_mix + 0.095f * (1.0f - sage_mix)) * shade;
		uint32_t base_v = cb->v_count, k, ti;

		for (k = 0u; k < 5u; k++)
		{
			float t = t_prof[k];
			float side = s_prof[k];
			float curve = t * (0.48f + 0.52f * t);
			float w_t = bw * side * w_prof[k];
			float lx = cphi * root_r + lean_lx * curve + rt_x * w_t;
			float ly = sphi * root_r + lean_ly * curve + rt_y * w_t;
			float lz = -0.0080f + bh * (1.16f * t - 0.34f * t * t);
			float lf = terrain_smoothstep(0.18f, 0.55f, t);
			float lum = lum_prof[k];
			float cr = terrain_clampf((stem_r * (1.0f - lf) + leaf_r * lf) * lum, 0.015f, 0.90f);
			float cg = terrain_clampf((stem_g * (1.0f - lf) + leaf_g * lf) * lum, 0.015f, 0.90f);
			float cb_c = terrain_clampf((stem_b * (1.0f - lf) + leaf_b * lf) * lum, 0.010f, 0.86f);
			float nw[3], tw[3], nlen;
			struct xgpu_terrain_rt_vertex *a;

			if (t > 0.0f && lz < 0.0020f)
				lz = 0.0020f;

			cb->pos[(base_v + k) * 3u + 0u] = origin[0] + tx[0] * lx + ty[0] * ly + up[0] * lz;
			cb->pos[(base_v + k) * 3u + 1u] = origin[1] + tx[1] * lx + ty[1] * ly + up[1] * lz;
			cb->pos[(base_v + k) * 3u + 2u] = origin[2] + tx[2] * lx + ty[2] * ly + up[2] * lz;

			{
				float ox = tx[0] * cphi + ty[0] * sphi;
				float oy = tx[1] * cphi + ty[1] * sphi;
				float oz = tx[2] * cphi + ty[2] * sphi;
				float lat_s = (side < -0.5f) ? -1.0f : 1.0f;
				float sx = (tx[0] * rt_x + ty[0] * rt_y) * lat_s;
				float sy = (tx[1] * rt_x + ty[1] * rt_y) * lat_s;
				float sz = (tx[2] * rt_x + ty[2] * rt_y) * lat_s;
				float slen = sqrtf(sx * sx + sy * sy + sz * sz);

				nw[0] = up[0] * (0.58f + 0.30f * t) + ox * (0.42f - 0.18f * t);
				nw[1] = up[1] * (0.58f + 0.30f * t) + oy * (0.42f - 0.18f * t);
				nw[2] = up[2] * (0.58f + 0.30f * t) + oz * (0.42f - 0.18f * t);
				nlen = sqrtf(nw[0] * nw[0] + nw[1] * nw[1] + nw[2] * nw[2]);
				if (nlen > 1.0e-8f) { nw[0] /= nlen; nw[1] /= nlen; nw[2] /= nlen; }
				else { nw[0] = up[0]; nw[1] = up[1]; nw[2] = up[2]; }
				if (slen > 1.0e-8f) { tw[0] = sx / slen; tw[1] = sy / slen; tw[2] = sz / slen; }
				else { tw[0] = tx[0]; tw[1] = tx[1]; tw[2] = tx[2]; }
			}

			a = &cb->attr[base_v + k];
			a->uv[0] = t;
			a->uv[1] = dry_tag;
			a->normal = terrain_encode_oct16(nw[0], nw[1], nw[2]);
			a->tangent = terrain_encode_oct16(tw[0], tw[1], tw[2]);
			a->lightmap_uv = terrain_pack_unorm2x16(cr, cg);
			a->flags = terrain_pack_unorm2x16(cb_c, rank);
		}
		cb->v_count += 5u;

		for (ti = 0u; ti < 3u; ti++)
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

/* Primitive 6: Broad arching woodland fern / sedge rosette (7 verts / 5 tris per frond):
 * 5..7 wide ribbed tapering fronds fanning outward in a lush shaded forest crown. */
static int clutter_emit_woodland_fern(struct clutter_builder *cb,
	const float origin[3], const float surf_n[3],
	float frond_len, float yaw0, uint32_t seed, int frond_count)
{
	static const float t_prof[7]   = { 0.0f, 0.0f, 0.38f, 0.38f, 0.74f, 0.74f, 1.0f };
	static const float s_prof[7]   = { -1.0f, 1.0f, -1.0f, 1.0f, -1.0f, 1.0f, 0.0f };
	static const float w_prof[7]   = { 0.38f, 0.38f, 1.00f, 1.00f, 0.64f, 0.64f, 0.0f };
	static const float lum_prof[7] = { 0.36f, 0.36f, 0.88f, 0.88f, 1.12f, 1.12f, 1.28f };
	static const uint8_t btri[5][3] = {
		{ 0, 1, 2 }, { 1, 3, 2 }, { 2, 3, 4 }, { 4, 3, 5 }, { 4, 5, 6 }
	};
	float up[3], tx[3], ty[3];
	int b;

	if (frond_count < 4) frond_count = 4;
	if (frond_count > 7) frond_count = 7;
	if (!clutter_builder_reserve(cb, (uint32_t)(frond_count * 7), (uint32_t)(frond_count * 5)))
		return 0;

	up[0] = surf_n[0] * 0.35f;
	up[1] = surf_n[1] * 0.35f;
	up[2] = surf_n[2] * 0.35f + 0.65f;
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

	for (b = 0; b < frond_count; b++)
	{
		uint32_t bs = terrain_hash_u32(seed ^ ((uint32_t)b * 0x9e3779b1u + 0x6a09e667u));
		float r0 = (float)(bs & 0xFFFFu) * (1.0f / 65535.0f);
		float r1 = (float)((bs >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
		uint32_t bs2 = terrain_hash_u32(bs ^ 0xbb67ae85u);
		float r2 = (float)(bs2 & 0xFFFFu) * (1.0f / 65535.0f);
		float r3 = (float)((bs2 >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
		float rank = (float)(terrain_hash_u32(bs2 ^ 0x3c6ef372u) & 0xFFFFu) * (1.0f / 65535.0f);

		float phi = yaw0 + (((float)b + 0.24f * (r0 - 0.5f)) / (float)frond_count) * (2.0f * (float)M_PI);
		float cphi = cosf(phi), sphi = sinf(phi);
		float rt_x = -sphi, rt_y = cphi;
		float fl = frond_len * (0.80f + 0.44f * r1);
		float fw = fl * (0.185f + 0.075f * r2);
		float arch = 0.85f + 0.35f * r3;
		float droop = 0.56f + 0.34f * r0;
		float shade = 0.82f + 0.34f * r2;
		/* Rich woodland fern emerald */
		float gr_r = (0.052f + 0.022f * r3) * shade;
		float gr_g = (0.175f + 0.055f * r1) * shade;
		float gr_b = (0.032f + 0.014f * r0) * shade;
		uint32_t base_v = cb->v_count, k, ti;

		for (k = 0u; k < 7u; k++)
		{
			float t = t_prof[k];
			float side = s_prof[k];
			float reach = fl * arch * (0.45f * t + 0.55f * t * t);
			float w_t = fw * side * w_prof[k];
			/* Subtle upward V-cup on frond edges so sunlight models realistic leaf blade volume */
			float v_cup = fabsf(side) * fw * 0.20f * (1.0f - 0.45f * t);
			float lx = cphi * (0.0020f + reach) + rt_x * w_t;
			float ly = sphi * (0.0020f + reach) + rt_y * w_t;
			float lz = -0.0080f + fl * (1.08f * t - 0.38f * t * t - 0.54f * droop * t * t * t) + v_cup;
			float lum = lum_prof[k];
			float cr = terrain_clampf(gr_r * lum, 0.010f, 0.90f);
			float cg = terrain_clampf(gr_g * lum, 0.020f, 0.92f);
			float cb_c = terrain_clampf(gr_b * lum, 0.006f, 0.80f);
			float nw[3], tw[3], nlen;
			struct xgpu_terrain_rt_vertex *a;

			if (t > 0.0f && lz < 0.0024f)
				lz = 0.0024f;

			cb->pos[(base_v + k) * 3u + 0u] = origin[0] + tx[0] * lx + ty[0] * ly + up[0] * lz;
			cb->pos[(base_v + k) * 3u + 1u] = origin[1] + tx[1] * lx + ty[1] * ly + up[1] * lz;
			cb->pos[(base_v + k) * 3u + 2u] = origin[2] + tx[2] * lx + ty[2] * ly + up[2] * lz;

			{
				float ox = tx[0] * cphi + ty[0] * sphi;
				float oy = tx[1] * cphi + ty[1] * sphi;
				float oz = tx[2] * cphi + ty[2] * sphi;
				float lat_s = (side < -0.5f) ? -1.0f : 1.0f;
				float sx = (tx[0] * rt_x + ty[0] * rt_y) * lat_s;
				float sy = (tx[1] * rt_x + ty[1] * rt_y) * lat_s;
				float sz = (tx[2] * rt_x + ty[2] * rt_y) * lat_s;
				float slen = sqrtf(sx * sx + sy * sy + sz * sz);

				/* Upward arching frond normal with slight cross-rib tilt */
				nw[0] = up[0] * (0.72f + 0.18f * t) + ox * (0.34f * t - 0.10f) - sx * 0.16f;
				nw[1] = up[1] * (0.72f + 0.18f * t) + oy * (0.34f * t - 0.10f) - sy * 0.16f;
				nw[2] = up[2] * (0.72f + 0.18f * t) + oz * (0.34f * t - 0.10f) - sz * 0.16f;
				nlen = sqrtf(nw[0] * nw[0] + nw[1] * nw[1] + nw[2] * nw[2]);
				if (nlen > 1.0e-8f) { nw[0] /= nlen; nw[1] /= nlen; nw[2] /= nlen; }
				else { nw[0] = up[0]; nw[1] = up[1]; nw[2] = up[2]; }
				if (slen > 1.0e-8f) { tw[0] = sx / slen; tw[1] = sy / slen; tw[2] = sz / slen; }
				else { tw[0] = tx[0]; tw[1] = tx[1]; tw[2] = tx[2]; }
			}

			a = &cb->attr[base_v + k];
			a->uv[0] = t;
			a->uv[1] = 0.04f;
			a->normal = terrain_encode_oct16(nw[0], nw[1], nw[2]);
			a->tangent = terrain_encode_oct16(tw[0], tw[1], tw[2]);
			a->lightmap_uv = terrain_pack_unorm2x16(cr, cg);
			a->flags = terrain_pack_unorm2x16(cb_c, rank);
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

/* Primitive 7: Low wind-sculpted sastrugi snow/ice crust ridge (8 verts / 10 tris):
 * Aerodynamic wind-carved keel with sharp windward lip, long sloping leeward tail,
 * and deep buried base skirt so it merges invisibly into snowfields on slopes. */
static int clutter_emit_snow_crust_ridge(struct clutter_builder *cb,
	const float origin[3], const float surf_n[3],
	float length, float width, float height, float yaw, uint32_t seed)
{
	static const uint8_t tris[10][3] = {
		{ 0, 1, 5 }, { 0, 5, 4 },
		{ 1, 2, 6 }, { 1, 6, 5 },
		{ 2, 3, 7 }, { 2, 7, 6 },
		{ 3, 0, 4 }, { 3, 4, 7 },
		{ 4, 5, 6 }, { 4, 6, 7 }
	};
	float up[3] = { surf_n[0], surf_n[1], surf_n[2] };
	float tx[3], ty[3], lpos[8][3], wpos[8][3], vnorm[8][3], vh[8];
	float cy = cosf(yaw), sy = sinf(yaw);
	float r0 = (float)(terrain_hash_u32(seed ^ 0x13579bdfu) & 0xFFFFu) * (1.0f / 65535.0f);
	float r1 = (float)(terrain_hash_u32(seed ^ 0x2468ace0u) & 0xFFFFu) * (1.0f / 65535.0f);
	float hl = 0.5f * length, hw = 0.5f * width;
	float skew = (r0 - 0.5f) * 0.25f * hw;
	uint32_t base_v, i;

	if (!clutter_builder_reserve(cb, 8u, 10u))
		return 0;
	{
		float ref[3] = { cy, sy, 0.0f };
		terrain_ortho_tangent(up, ref, tx);
		ty[0] = up[1] * tx[2] - up[2] * tx[1];
		ty[1] = up[2] * tx[0] - up[0] * tx[2];
		ty[2] = up[0] * tx[1] - up[1] * tx[0];
	}

	/* Deeply buried footprint ring (0..3) so bold wind ridges melt cleanly into sloped snow */
	{
		float bz = -0.45f * height - 0.0080f;
		lpos[0][0] = -hl;          lpos[0][1] = -hw * 0.55f; lpos[0][2] = bz; vh[0] = 0.0f;
		lpos[1][0] =  hl * 0.82f;  lpos[1][1] = -hw;         lpos[1][2] = bz; vh[1] = 0.0f;
		lpos[2][0] =  hl;          lpos[2][1] =  hw * 0.72f; lpos[2][2] = bz; vh[2] = 0.0f;
		lpos[3][0] = -hl * 0.85f;  lpos[3][1] =  hw * 0.80f; lpos[3][2] = bz; vh[3] = 0.0f;
	}

	/* Asymmetric wind-sculpted icy crest (4..7): taller windward nose (+X), tapering leeward tail (-X) */
	lpos[4][0] = -hl * 0.55f; lpos[4][1] = skew - hw * 0.18f; lpos[4][2] = height * (0.34f + 0.16f * r1); vh[4] = 0.52f;
	lpos[5][0] =  hl * 0.52f; lpos[5][1] = skew - hw * 0.30f; lpos[5][2] = height * (0.94f + 0.14f * r0); vh[5] = 1.00f;
	lpos[6][0] =  hl * 0.62f; lpos[6][1] = skew + hw * 0.22f; lpos[6][2] = height * (0.84f + 0.14f * r1); vh[6] = 0.92f;
	lpos[7][0] = -hl * 0.48f; lpos[7][1] = skew + hw * 0.20f; lpos[7][2] = height * (0.30f + 0.14f * r0); vh[7] = 0.48f;

	for (i = 0u; i < 8u; i++)
	{
		wpos[i][0] = origin[0] + tx[0] * lpos[i][0] + ty[0] * lpos[i][1] + up[0] * lpos[i][2];
		wpos[i][1] = origin[1] + tx[1] * lpos[i][0] + ty[1] * lpos[i][1] + up[1] * lpos[i][2];
		wpos[i][2] = origin[2] + tx[2] * lpos[i][0] + ty[2] * lpos[i][1] + up[2] * lpos[i][2];
		vnorm[i][0] = vnorm[i][1] = vnorm[i][2] = 0.0f;
	}
	for (i = 0u; i < 10u; i++)
	{
		const float *p0 = wpos[tris[i][0]], *p1 = wpos[tris[i][1]], *p2 = wpos[tris[i][2]];
		float e1x = p1[0] - p0[0], e1y = p1[1] - p0[1], e1z = p1[2] - p0[2];
		float e2x = p2[0] - p0[0], e2y = p2[1] - p0[1], e2z = p2[2] - p0[2];
		float fnx = e1y * e2z - e1z * e2y;
		float fny = e1z * e2x - e1x * e2z;
		float fnz = e1x * e2y - e1y * e2x;
		int k;
		for (k = 0; k < 3; k++)
		{
			uint8_t vi = tris[i][k];
			vnorm[vi][0] += fnx; vnorm[vi][1] += fny; vnorm[vi][2] += fnz;
		}
	}

	base_v = cb->v_count;
	for (i = 0u; i < 8u; i++)
	{
		float nw[3] = { vnorm[i][0], vnorm[i][1], vnorm[i][2] };
		float nlen = sqrtf(nw[0] * nw[0] + nw[1] * nw[1] + nw[2] * nw[2]);
		float tw[3];
		float h = vh[i];
		/* Crisp snow-white glazed crest over pale cool blue-white snow shadow */
		float cr = terrain_clampf(0.68f + 0.22f * h, 0.50f, 0.94f);
		float cg = terrain_clampf(0.74f + 0.18f * h, 0.56f, 0.96f);
		float cb_c = terrain_clampf(0.82f + 0.14f * h, 0.64f, 0.98f);
		struct xgpu_terrain_rt_vertex *a;

		if (nlen > 1.0e-8f) { nw[0] /= nlen; nw[1] /= nlen; nw[2] /= nlen; }
		else { nw[0] = up[0]; nw[1] = up[1]; nw[2] = up[2]; }
		/* Base ring blends strongly toward ground normal so wind drifts melt seamlessly into snow */
		if (i < 4u)
		{
			nw[0] = nw[0] * 0.35f + up[0] * 0.65f;
			nw[1] = nw[1] * 0.35f + up[1] * 0.65f;
			nw[2] = nw[2] * 0.35f + up[2] * 0.65f;
			nlen = sqrtf(nw[0] * nw[0] + nw[1] * nw[1] + nw[2] * nw[2]);
			if (nlen > 1.0e-8f) { nw[0] /= nlen; nw[1] /= nlen; nw[2] /= nlen; }
		}
		terrain_ortho_tangent(nw, tx, tw);

		cb->pos[(base_v + i) * 3u + 0u] = wpos[i][0];
		cb->pos[(base_v + i) * 3u + 1u] = wpos[i][1];
		cb->pos[(base_v + i) * 3u + 2u] = wpos[i][2];

		a = &cb->attr[base_v + i];
		a->uv[0] = h;
		a->uv[1] = (float)(seed & 0xFFu) * (1.0f / 255.0f);
		a->normal = terrain_encode_oct16(nw[0], nw[1], nw[2]);
		a->tangent = terrain_encode_oct16(tw[0], tw[1], tw[2]);
		a->lightmap_uv = terrain_pack_unorm2x16(cr, cg);
		a->flags = terrain_pack_unorm2x16(cb_c, 0.5f);
	}
	cb->v_count += 8u;

	for (i = 0u; i < 10u; i++)
	{
		uint32_t ti = cb->t_count++;
		cb->idx[ti * 3u + 0u] = base_v + tris[i][0];
		cb->idx[ti * 3u + 1u] = base_v + tris[i][1];
		cb->idx[ti * 3u + 2u] = base_v + tris[i][2];
		cb->mat[ti] = XGPU_TERRAIN_CLUTTER_MAT_PEBBLE;
	}
	return 1;
}

/* Primitive 8: Sharp crystalline faceted spire / angular cleaved shard (N=4 or 5 sided prism
 * tapering to a tilted sheared crystal tip: 2N+1 verts / 3N tris, crisp beveled facets).
 * Used for both glacial blue-white ice shards (SNOW, mat 4081) and fractured obsidian/basalt
 * splinters (VOLCANIC, mat 4081/4083). */
static int clutter_emit_faceted_shard(struct clutter_builder *cb,
	const float origin[3], const float surf_n[3],
	float radius, float height, float aspect_y, float tilt, float yaw,
	const float base_col[3], const float tip_col[3],
	uint32_t seed, int sides, uint16_t mat_id)
{
	float up[3] = { surf_n[0], surf_n[1], surf_n[2] };
	float tx[3], ty[3], lpos[11][3], wpos[11][3], vnorm[11][3], vh[11];
	uint8_t tris[15][3];
	uint32_t vcount, tcount, base_v, i, t;
	float cy = cosf(yaw), sy = sinf(yaw);
	float tilt_x, tilt_y, mid_taper;

	if (sides < 4) sides = 4;
	if (sides > 5) sides = 5;
	vcount = (uint32_t)(sides * 2 + 1);
	tcount = (uint32_t)(sides * 3);
	if (!clutter_builder_reserve(cb, vcount, tcount))
		return 0;

	{
		float ref[3] = { cy, sy, 0.0f };
		terrain_ortho_tangent(up, ref, tx);
		ty[0] = up[1] * tx[2] - up[2] * tx[1];
		ty[1] = up[2] * tx[0] - up[0] * tx[2];
		ty[2] = up[0] * tx[1] - up[1] * tx[0];
	}

	{
		float r0 = (float)(terrain_hash_u32(seed ^ 0x517cc1b7u) & 0xFFFFu) * (1.0f / 65535.0f);
		float r1 = (float)(terrain_hash_u32(seed ^ 0x9e3779b9u) & 0xFFFFu) * (1.0f / 65535.0f);
		float t_az = r0 * (2.0f * (float)M_PI);
		tilt_x = cosf(t_az) * height * tilt;
		tilt_y = sinf(t_az) * height * tilt;
		mid_taper = 0.56f + 0.20f * r1;
	}

	for (i = 0u; i < (uint32_t)sides; i++)
	{
		float r_phi = (float)(terrain_hash_u32(seed + i * 97u + 11u) & 0xFFFFu) * (1.0f / 65535.0f);
		float r_rad = (float)(terrain_hash_u32(seed + i * 193u + 29u) & 0xFFFFu) * (1.0f / 65535.0f);
		float r_z   = (float)(terrain_hash_u32(seed + i * 389u + 53u) & 0xFFFFu) * (1.0f / 65535.0f);
		float phi = ((float)i + 0.28f * (r_phi - 0.5f)) * (2.0f * (float)M_PI / (float)sides);
		float rj = 0.78f + 0.40f * r_rad;
		float bx = cosf(phi) * rj * radius;
		float by = sinf(phi) * rj * radius * aspect_y;
		float mid_h = height * (0.58f + 0.24f * r_z);

		/* Buried base ring */
		lpos[i][0] = bx;
		lpos[i][1] = by;
		lpos[i][2] = -0.34f * height - 0.0065f;
		vh[i] = 0.0f;

		/* Upper crystal shoulder ring (sheared along tilt) */
		lpos[(uint32_t)sides + i][0] = bx * mid_taper + tilt_x * 0.62f;
		lpos[(uint32_t)sides + i][1] = by * mid_taper + tilt_y * 0.62f;
		lpos[(uint32_t)sides + i][2] = mid_h;
		vh[(uint32_t)sides + i] = terrain_clampf(mid_h / fmaxf(height, 1.0e-4f), 0.45f, 0.90f);
	}
	/* Sharp spire apex vertex */
	lpos[vcount - 1u][0] = tilt_x;
	lpos[vcount - 1u][1] = tilt_y;
	lpos[vcount - 1u][2] = height;
	vh[vcount - 1u] = 1.0f;

	for (i = 0u; i < vcount; i++)
	{
		wpos[i][0] = origin[0] + tx[0] * lpos[i][0] + ty[0] * lpos[i][1] + up[0] * lpos[i][2];
		wpos[i][1] = origin[1] + tx[1] * lpos[i][0] + ty[1] * lpos[i][1] + up[1] * lpos[i][2];
		wpos[i][2] = origin[2] + tx[2] * lpos[i][0] + ty[2] * lpos[i][1] + up[2] * lpos[i][2];
		vnorm[i][0] = vnorm[i][1] = vnorm[i][2] = 0.0f;
	}

	t = 0u;
	for (i = 0u; i < (uint32_t)sides; i++)
	{
		uint8_t b0 = (uint8_t)i;
		uint8_t b1 = (uint8_t)((i + 1u) % (uint32_t)sides);
		uint8_t m0 = (uint8_t)((uint32_t)sides + b0);
		uint8_t m1 = (uint8_t)((uint32_t)sides + b1);
		uint8_t ap = (uint8_t)(vcount - 1u);
		tris[t][0] = b0; tris[t][1] = b1; tris[t][2] = m1; t++;
		tris[t][0] = b0; tris[t][1] = m1; tris[t][2] = m0; t++;
		tris[t][0] = m0; tris[t][1] = m1; tris[t][2] = ap; t++;
	}

	for (i = 0u; i < tcount; i++)
	{
		const float *p0 = wpos[tris[i][0]], *p1 = wpos[tris[i][1]], *p2 = wpos[tris[i][2]];
		float e1x = p1[0] - p0[0], e1y = p1[1] - p0[1], e1z = p1[2] - p0[2];
		float e2x = p2[0] - p0[0], e2y = p2[1] - p0[1], e2z = p2[2] - p0[2];
		float fnx = e1y * e2z - e1z * e2y;
		float fny = e1z * e2x - e1x * e2z;
		float fnz = e1x * e2y - e1y * e2x;
		int k;
		for (k = 0; k < 3; k++)
		{
			uint8_t vi = tris[i][k];
			vnorm[vi][0] += fnx; vnorm[vi][1] += fny; vnorm[vi][2] += fnz;
		}
	}

	base_v = cb->v_count;
	for (i = 0u; i < vcount; i++)
	{
		float nw[3] = { vnorm[i][0], vnorm[i][1], vnorm[i][2] };
		float nlen = sqrtf(nw[0] * nw[0] + nw[1] * nw[1] + nw[2] * nw[2]);
		float tw[3];
		float h = vh[i];
		float vj = 0.92f + 0.16f * ((float)(terrain_hash_u32(seed + i * 733u + 3u) & 0xFFFFu) * (1.0f / 65535.0f));
		float cr = terrain_clampf((base_col[0] * (1.0f - h) + tip_col[0] * h) * vj, 0.012f, 0.98f);
		float cg = terrain_clampf((base_col[1] * (1.0f - h) + tip_col[1] * h) * vj, 0.012f, 0.98f);
		float cb_c = terrain_clampf((base_col[2] * (1.0f - h) + tip_col[2] * h) * vj, 0.012f, 0.98f);
		struct xgpu_terrain_rt_vertex *a;

		if (nlen > 1.0e-8f) { nw[0] /= nlen; nw[1] /= nlen; nw[2] /= nlen; }
		else { nw[0] = up[0]; nw[1] = up[1]; nw[2] = up[2]; }
		terrain_ortho_tangent(nw, tx, tw);

		cb->pos[(base_v + i) * 3u + 0u] = wpos[i][0];
		cb->pos[(base_v + i) * 3u + 1u] = wpos[i][1];
		cb->pos[(base_v + i) * 3u + 2u] = wpos[i][2];

		a = &cb->attr[base_v + i];
		a->uv[0] = h;
		a->uv[1] = (float)(seed & 0xFFu) * (1.0f / 255.0f);
		a->normal = terrain_encode_oct16(nw[0], nw[1], nw[2]);
		a->tangent = terrain_encode_oct16(tw[0], tw[1], tw[2]);
		a->lightmap_uv = terrain_pack_unorm2x16(cr, cg);
		a->flags = terrain_pack_unorm2x16(cb_c, 0.85f);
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

/* Primitive 9: Weathered driftwood plank chip / woodland bark-root splinter (8 verts / 10 tris):
 * Elongated irregular bevel-topped wooden chip half-buried in beach sand or forest humus. */
static int clutter_emit_wood_chip(struct clutter_builder *cb,
	const float origin[3], const float surf_n[3],
	float length, float width, float height, float yaw,
	const float tint[3], uint32_t seed, uint16_t mat_id)
{
	static const uint8_t tris[10][3] = {
		{ 0, 1, 5 }, { 0, 5, 4 },
		{ 1, 2, 6 }, { 1, 6, 5 },
		{ 2, 3, 7 }, { 2, 7, 6 },
		{ 3, 0, 4 }, { 3, 4, 7 },
		{ 4, 5, 6 }, { 4, 6, 7 }
	};
	float up[3] = { surf_n[0], surf_n[1], surf_n[2] };
	float tx[3], ty[3], lpos[8][3], wpos[8][3], vnorm[8][3];
	float cy = cosf(yaw), sy = sinf(yaw);
	float r0 = (float)(terrain_hash_u32(seed ^ 0x3c6ef372u) & 0xFFFFu) * (1.0f / 65535.0f);
	float r1 = (float)(terrain_hash_u32(seed ^ 0xbb67ae85u) & 0xFFFFu) * (1.0f / 65535.0f);
	float hl = 0.5f * length, hw = 0.5f * width;
	float bow = (r0 - 0.5f) * 0.45f * hw;
	float pitch = (r1 - 0.5f) * 0.40f * height;
	uint32_t base_v, i;

	if (!clutter_builder_reserve(cb, 8u, 10u))
		return 0;
	{
		float ref[3] = { cy, sy, 0.0f };
		terrain_ortho_tangent(up, ref, tx);
		ty[0] = up[1] * tx[2] - up[2] * tx[1];
		ty[1] = up[2] * tx[0] - up[0] * tx[2];
		ty[2] = up[0] * tx[1] - up[1] * tx[0];
	}

	{
		float bz = -0.42f * height - 0.0060f;
		lpos[0][0] = -hl;         lpos[0][1] = -hw * 0.85f; lpos[0][2] = bz;
		lpos[1][0] =  hl;         lpos[1][1] = -hw + bow;   lpos[1][2] = bz;
		lpos[2][0] =  hl * 0.92f; lpos[2][1] =  hw + bow;   lpos[2][2] = bz;
		lpos[3][0] = -hl * 0.94f; lpos[3][1] =  hw * 0.90f; lpos[3][2] = bz;
	}

	lpos[4][0] = -hl * 0.86f; lpos[4][1] = -hw * 0.55f;       lpos[4][2] = height - pitch;
	lpos[5][0] =  hl * 0.82f; lpos[5][1] = -hw * 0.65f + bow; lpos[5][2] = height + pitch;
	lpos[6][0] =  hl * 0.78f; lpos[6][1] =  hw * 0.58f + bow; lpos[6][2] = height + pitch * 0.8f;
	lpos[7][0] = -hl * 0.80f; lpos[7][1] =  hw * 0.60f;       lpos[7][2] = height - pitch * 0.8f;

	for (i = 0u; i < 8u; i++)
	{
		wpos[i][0] = origin[0] + tx[0] * lpos[i][0] + ty[0] * lpos[i][1] + up[0] * lpos[i][2];
		wpos[i][1] = origin[1] + tx[1] * lpos[i][0] + ty[1] * lpos[i][1] + up[1] * lpos[i][2];
		wpos[i][2] = origin[2] + tx[2] * lpos[i][0] + ty[2] * lpos[i][1] + up[2] * lpos[i][2];
		vnorm[i][0] = vnorm[i][1] = vnorm[i][2] = 0.0f;
	}
	for (i = 0u; i < 10u; i++)
	{
		const float *p0 = wpos[tris[i][0]], *p1 = wpos[tris[i][1]], *p2 = wpos[tris[i][2]];
		float e1x = p1[0] - p0[0], e1y = p1[1] - p0[1], e1z = p1[2] - p0[2];
		float e2x = p2[0] - p0[0], e2y = p2[1] - p0[1], e2z = p2[2] - p0[2];
		float fnx = e1y * e2z - e1z * e2y;
		float fny = e1z * e2x - e1x * e2z;
		float fnz = e1x * e2y - e1y * e2x;
		int k;
		for (k = 0; k < 3; k++)
		{
			uint8_t vi = tris[i][k];
			vnorm[vi][0] += fnx; vnorm[vi][1] += fny; vnorm[vi][2] += fnz;
		}
	}

	base_v = cb->v_count;
	for (i = 0u; i < 8u; i++)
	{
		float nw[3] = { vnorm[i][0], vnorm[i][1], vnorm[i][2] };
		float nlen = sqrtf(nw[0] * nw[0] + nw[1] * nw[1] + nw[2] * nw[2]);
		float tw[3];
		float shade = (i >= 4u) ? 1.08f : 0.72f;
		float cr = terrain_clampf(tint[0] * shade, 0.02f, 0.94f);
		float cg = terrain_clampf(tint[1] * shade, 0.02f, 0.94f);
		float cb_c = terrain_clampf(tint[2] * shade, 0.015f, 0.92f);
		struct xgpu_terrain_rt_vertex *a;

		if (nlen > 1.0e-8f) { nw[0] /= nlen; nw[1] /= nlen; nw[2] /= nlen; }
		else { nw[0] = up[0]; nw[1] = up[1]; nw[2] = up[2]; }
		terrain_ortho_tangent(nw, tx, tw);

		cb->pos[(base_v + i) * 3u + 0u] = wpos[i][0];
		cb->pos[(base_v + i) * 3u + 1u] = wpos[i][1];
		cb->pos[(base_v + i) * 3u + 2u] = wpos[i][2];

		a = &cb->attr[base_v + i];
		a->uv[0] = (i >= 4u) ? 0.85f : 0.0f;
		a->uv[1] = (float)(seed & 0xFFu) * (1.0f / 255.0f);
		a->normal = terrain_encode_oct16(nw[0], nw[1], nw[2]);
		a->tangent = terrain_encode_oct16(tw[0], tw[1], tw[2]);
		a->lightmap_uv = terrain_pack_unorm2x16(cr, cg);
		a->flags = terrain_pack_unorm2x16(cb_c, 0.65f);
	}
	cb->v_count += 8u;

	for (i = 0u; i < 10u; i++)
	{
		uint32_t ti = cb->t_count++;
		cb->idx[ti * 3u + 0u] = base_v + tris[i][0];
		cb->idx[ti * 3u + 1u] = base_v + tris[i][1];
		cb->idx[ti * 3u + 2u] = base_v + tris[i][2];
		cb->mat[ti] = mat_id;
	}
	return 1;
}

/* The beach's scanned stones: Poly Haven's CC0 stone scans, each split into its stones, laid on its
 * flattest side a third buried, as the scan (angular) and smoothed as the sea wears it (worn), at two
 * details. beach_stones.bin, in HALO_PT_BEACH_SCAN's folder: u32 magic 'BSTN', u32 version 2, u32
 * count, then per stone u32 flags (CLUTTER_SCAN_STONE_WORN, _COBBLE), u32 vertex and triangle counts,
 * the vertices as 8 floats (position with half-length 1 and the ground at z 0, normal, the albedo's
 * luminance relative to the stone's mean, roughness: both from the scan's maps around the vertex),
 * the triangles as 3 u16. Without the file the beach keeps its procedural stones. */
#define CLUTTER_SCAN_STONE_WORN    1u
#define CLUTTER_SCAN_STONE_COBBLE  2u
#define CLUTTER_SCAN_STONES_MAX    256u
#define CLUTTER_SCAN_STONE_VERTS   1024u
#define CLUTTER_SCAN_STONE_TRIS    2048u

struct clutter_scan_stone
{
	uint32_t flags, v_count, t_count;
	float *v;        /* 8 floats a vertex */
	uint16_t *t;
};

static struct
{
	int tried;
	uint32_t count;
	struct clutter_scan_stone s[CLUTTER_SCAN_STONES_MAX];
} g_scan_stones;

static uint32_t clutter_scan_read_u32(const unsigned char *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void clutter_scan_stones_free(int reset_tried)
{
	uint32_t k;

	for (k = 0u; k < g_scan_stones.count && k < CLUTTER_SCAN_STONES_MAX; k++)
	{
		free(g_scan_stones.s[k].v);
		free(g_scan_stones.s[k].t);
		g_scan_stones.s[k].v = NULL;
		g_scan_stones.s[k].t = NULL;
		g_scan_stones.s[k].v_count = 0u;
		g_scan_stones.s[k].t_count = 0u;
		g_scan_stones.s[k].flags = 0u;
	}
	g_scan_stones.count = 0u;
	if (reset_tried)
		g_scan_stones.tried = 0;
}

static void clutter_scan_stones_load(void)
{
	const char *dir = getenv("HALO_PT_BEACH_SCAN");
	char path[1024];
	unsigned char *blob = NULL;
	long size;
	size_t at, n;
	uint32_t count, k;
	int failed = 0;
	FILE *f;

	if (g_scan_stones.tried)
		return;
	g_scan_stones.tried = 1;
	if (!dir || !dir[0] || snprintf(path, sizeof(path), "%s/beach_stones.bin", dir) >= (int)sizeof(path))
		return;
	f = fopen(path, "rb");
	if (!f)
		return;
	if (fseek(f, 0, SEEK_END) == 0 && (size = ftell(f)) >= 12 && size <= (8L << 20) && fseek(f, 0, SEEK_SET) == 0)
	{
		blob = (unsigned char *)malloc((size_t)size);
		if (blob && fread(blob, 1, (size_t)size, f) != (size_t)size)
		{
			free(blob);
			blob = NULL;
		}
	}
	fclose(f);
	if (!blob)
		return;
	n = (size_t)size;
	count = clutter_scan_read_u32(blob + 8);
	if (clutter_scan_read_u32(blob) != 0x4E545342u || clutter_scan_read_u32(blob + 4) != 2u ||
		count == 0u || count > CLUTTER_SCAN_STONES_MAX)
	{
		failed = 1;
		count = 0u;
	}
	at = 12u;
	for (k = 0u; k < count; k++)
	{
		struct clutter_scan_stone *s = &g_scan_stones.s[g_scan_stones.count];
		uint32_t vc, tc, i;
		size_t vbytes, tbytes;
		int ok = 1;

		if (n - at < 12u)
		{
			failed = 1;
			break;
		}
		s->flags = clutter_scan_read_u32(blob + at);
		vc = clutter_scan_read_u32(blob + at + 4u);
		tc = clutter_scan_read_u32(blob + at + 8u);
		at += 12u;
		if (vc < 4u || vc > CLUTTER_SCAN_STONE_VERTS || tc < 4u || tc > CLUTTER_SCAN_STONE_TRIS)
		{
			failed = 1;
			break;
		}
		vbytes = (size_t)vc * 32u;
		tbytes = (size_t)tc * 6u;
		if (n - at < vbytes + tbytes)
		{
			failed = 1;
			break;
		}
		s->v = (float *)malloc(vbytes);
		s->t = (uint16_t *)malloc(tbytes);
		if (!s->v || !s->t)
			ok = 0;
		if (ok)
		{
			memcpy(s->v, blob + at, vbytes);
			memcpy(s->t, blob + at + vbytes, tbytes);
			for (i = 0u; ok && i < vc * 8u; i++)
			{
				float x = s->v[i];
				uint32_t c = i & 7u;
				if (!(x == x) || fabsf(x) > 4.0f || (c == 6u && !(x >= 0.2f && x <= 2.0f)) ||
					(c == 7u && !(x >= 0.0f && x <= 1.0f)))
					ok = 0;
			}
			for (i = 0u; ok && i < tc * 3u; i++)
			{
				if (s->t[i] >= vc)
					ok = 0;
			}
		}
		at += vbytes + tbytes;
		if (!ok)
		{
			free(s->v);
			free(s->t);
			s->v = NULL;
			s->t = NULL;
			failed = 1;
			break;
		}
		s->v_count = vc;
		s->t_count = tc;
		g_scan_stones.count++;
	}
	free(blob);
	if (failed || g_scan_stones.count != count)
	{
		uint32_t partial = g_scan_stones.count;

		/* Atomic rollback: reject partial/corrupt stone library and fall back to procedural stones. */
		clutter_scan_stones_free(0);
#ifndef XGPU_TERRAIN_STANDALONE
		host_logf(HOST_LOG_WARN,
			"vulkan: terrain: [beach-scan] rejected %s (validated %u of %u); using procedural stones",
			path, (unsigned)partial, (unsigned)count);
#else
		(void)partial;
#endif
		return;
	}
#ifndef XGPU_TERRAIN_STANDALONE
	host_logf(HOST_LOG_INFO, "vulkan: terrain: [beach-scan] stones: %u loaded from %s",
		(unsigned)g_scan_stones.count, path);
#endif
}

/* One scanned stone, chosen by seed among those of its kind (worn or angular; cobble detail above
 * 2.2 cm of half-length), resting on surf_n at origin with half-length radius. Its vertices carry
 * what the path tracer shades it with: the albedo (the tint's colour and level times the scan's
 * relative luminance) in the colour words, and its roughness as -uv.y (procedural clutter keeps a
 * seed in 0..1 there: a negative uv.y marks a scanned stone). 0 without the library. */
static int clutter_emit_scan_stone(struct clutter_builder *cb,
	const float origin[3], const float surf_n[3], float radius, float yaw,
	const float tint[3], uint32_t seed, int worn, uint16_t mat_id)
{
	uint32_t want = (worn ? CLUTTER_SCAN_STONE_WORN : 0u) | (radius > 0.022f ? CLUTTER_SCAN_STONE_COBBLE : 0u);
	uint32_t matches = 0u, pick, i, k;
	const struct clutter_scan_stone *s = NULL;
	float tx[3], ty[3], up[3] = { surf_n[0], surf_n[1], surf_n[2] };
	float zmax = 1.0e-4f, mirror;
	uint32_t base_v;

	clutter_scan_stones_load();
	for (k = 0u; k < g_scan_stones.count; k++)
		matches += (g_scan_stones.s[k].flags == want) ? 1u : 0u;
	if (matches == 0u)
		return 0;
	pick = terrain_hash_u32(seed ^ 0x5bd1e995u) % matches;
	for (k = 0u; k < g_scan_stones.count; k++)
	{
		if (g_scan_stones.s[k].flags != want)
			continue;
		if (pick-- == 0u)
		{
			s = &g_scan_stones.s[k];
			break;
		}
	}
	if (!s || !clutter_builder_reserve(cb, s->v_count, s->t_count))
		return 0;
	{
		float ref[3] = { cosf(yaw), sinf(yaw), 0.0f };
		terrain_ortho_tangent(up, ref, tx);
		ty[0] = up[1] * tx[2] - up[2] * tx[1];
		ty[1] = up[2] * tx[0] - up[0] * tx[2];
		ty[2] = up[0] * tx[1] - up[1] * tx[0];
	}
	/* Its mirror image half the time: twice the shapes */
	mirror = (terrain_hash_u32(seed ^ 0x2f6b9e1du) & 1u) ? -1.0f : 1.0f;
	for (i = 0u; i < s->v_count; i++)
		if (s->v[i * 8u + 2u] > zmax)
			zmax = s->v[i * 8u + 2u];

	base_v = cb->v_count;
	for (i = 0u; i < s->v_count; i++)
	{
		const float *sv = &s->v[i * 8u];
		float lx = sv[0] * radius, ly = sv[1] * radius * mirror, lz = sv[2] * radius;
		float nw[3], tw[3], nlen;
		float rel = sv[6], rough = sv[7];
		struct xgpu_terrain_rt_vertex *a = &cb->attr[base_v + i];

		cb->pos[(base_v + i) * 3u + 0u] = origin[0] + tx[0] * lx + ty[0] * ly + up[0] * lz;
		cb->pos[(base_v + i) * 3u + 1u] = origin[1] + tx[1] * lx + ty[1] * ly + up[1] * lz;
		cb->pos[(base_v + i) * 3u + 2u] = origin[2] + tx[2] * lx + ty[2] * ly + up[2] * lz;
		nw[0] = tx[0] * sv[3] + ty[0] * sv[4] * mirror + up[0] * sv[5];
		nw[1] = tx[1] * sv[3] + ty[1] * sv[4] * mirror + up[1] * sv[5];
		nw[2] = tx[2] * sv[3] + ty[2] * sv[4] * mirror + up[2] * sv[5];
		nlen = sqrtf(nw[0] * nw[0] + nw[1] * nw[1] + nw[2] * nw[2]);
		if (nlen > 1.0e-8f) { nw[0] /= nlen; nw[1] /= nlen; nw[2] /= nlen; }
		else { nw[0] = up[0]; nw[1] = up[1]; nw[2] = up[2]; }
		terrain_ortho_tangent(nw, tx, tw);

		a->uv[0] = terrain_clampf(sv[2] / zmax, 0.0f, 1.0f);
		a->uv[1] = -terrain_clampf(rough, 0.02f, 1.0f);
		a->normal = terrain_encode_oct16(nw[0], nw[1], nw[2]);
		a->tangent = terrain_encode_oct16(tw[0], tw[1], tw[2]);
		/* Linear albedo below 0.6: word 4's high half then never reads as the terrain's AO tag (0xA000) */
		a->lightmap_uv = terrain_pack_unorm2x16(terrain_clampf(tint[0] * rel, 0.015f, 0.60f),
			terrain_clampf(tint[1] * rel, 0.015f, 0.60f));
		/* Bit 0 of word 5 is the bitangent's sign (XGPU_WORLD_RT_VERTEX_BITANGENT_NEGATIVE): kept clear */
		a->flags = terrain_pack_unorm2x16(terrain_clampf(tint[2] * rel, 0.015f, 0.60f), 0.0f) & ~1u;
	}
	cb->v_count += s->v_count;
	for (i = 0u; i < s->t_count; i++)
	{
		uint32_t ti = cb->t_count++;
		uint32_t a0 = s->t[i * 3u + 0u], a1 = s->t[i * 3u + 1u], a2 = s->t[i * 3u + 2u];
		cb->idx[ti * 3u + 0u] = base_v + a0;
		cb->idx[ti * 3u + 1u] = base_v + (mirror < 0.0f ? a2 : a1);
		cb->idx[ti * 3u + 2u] = base_v + (mirror < 0.0f ? a1 : a2);
		cb->mat[ti] = mat_id;
	}
	return 1;
}

/* Primitive 9b: Astra-inspired weathered coastal pebble (nacre/land.py:97-208).
 * 3-ring rounded stone + apex (sides=6: 19 verts/30 tris; sides=7: 22 verts/35 tris) intersected
 * with two tilted fracture planes, bevel-relaxed along the upper rings, deeply buried at the base
 * so zero stones float on beach slopes, with smooth outward area-weighted vertex normals. */
static int clutter_emit_coastal_pebble(struct clutter_builder *cb,
	const float origin[3], const float surf_n[3],
	float radius, float aspect_y, float aspect_z, float yaw,
	const float tint[3], uint32_t seed, int sides, uint16_t mat_id)
{
	float tx[3], ty[3], up[3] = { surf_n[0], surf_n[1], surf_n[2] };
	float cy = cosf(yaw), sy = sinf(yaw);
	float rx = radius, ry = radius * aspect_y, h = radius * aspect_z;
	float lpos[22][3], rpos[22][3], wpos[22][3], vnorm[22][3], vh[22];
	uint8_t tris[35][3];
	uint32_t vcount, tcount, base_v, i, t, ap;
	float shift_x, shift_y, az;

	if (sides < 6) sides = 6;
	if (sides > 7) sides = 7;
	vcount = (uint32_t)(sides * 3 + 1);
	tcount = (uint32_t)(sides * 5);
	ap = (uint32_t)(sides * 3);

	if (!clutter_builder_reserve(cb, vcount, tcount))
		return 0;
	{
		float ref[3] = { cy, sy, 0.0f };
		terrain_ortho_tangent(up, ref, tx);
		ty[0] = up[1] * tx[2] - up[2] * tx[1];
		ty[1] = up[2] * tx[0] - up[0] * tx[2];
		ty[2] = up[0] * tx[1] - up[1] * tx[0];
	}

	shift_x = ((float)(terrain_hash_u32(seed ^ 0x13579bdfu) & 0xFFFFu) * (1.0f / 65535.0f) - 0.5f) * 0.36f;
	shift_y = ((float)(terrain_hash_u32(seed ^ 0x2468ace0u) & 0xFFFFu) * (1.0f / 65535.0f) - 0.5f) * 0.36f;
	az = ((float)(terrain_hash_u32(seed ^ 0x55aa33ccu) & 0xFFFFu) * (1.0f / 65535.0f)) * (2.0f * (float)M_PI);

	/* Three irregular rings: buried base (0), rounded belly (1), beveled crown (2), plus dome apex */
	for (i = 0u; i < (uint32_t)sides; i++)
	{
		float r_phi = (float)(terrain_hash_u32(seed + i * 97u + 11u) & 0xFFFFu) * (1.0f / 65535.0f);
		float r_rad = (float)(terrain_hash_u32(seed + i * 193u + 29u) & 0xFFFFu) * (1.0f / 65535.0f);
		float r_wob = (float)(terrain_hash_u32(seed + i * 389u + 53u) & 0xFFFFu) * (1.0f / 65535.0f);
		float r_z   = (float)(terrain_hash_u32(seed + i * 769u + 71u) & 0xFFFFu) * (1.0f / 65535.0f);
		float phi = ((float)i + 0.34f * (r_phi - 0.5f)) * (2.0f * (float)M_PI / (float)sides);
		float rj = 0.80f + 0.38f * r_rad;
		float cphi = cosf(phi), sphi = sinf(phi);
		float wob = 0.90f + 0.20f * r_wob;
		uint32_t i0 = i;
		uint32_t i1 = (uint32_t)sides + i;
		uint32_t i2 = (uint32_t)(sides * 2) + i;

		/* Ring 0: deeply seated buried base so stones never float on sloped sand */
		lpos[i0][0] = (cphi * rj * 0.84f) * rx;
		lpos[i0][1] = (sphi * rj * 0.84f) * ry;
		lpos[i0][2] = -0.46f * h - 0.0055f;

		/* Ring 1: rounded coastal belly */
		lpos[i1][0] = (cphi * rj * 1.00f * wob + shift_x * 0.16f) * rx;
		lpos[i1][1] = (sphi * rj * 1.00f * wob + shift_y * 0.16f) * ry;
		lpos[i1][2] = (0.20f + 0.16f * (r_z - 0.5f)) * h;

		/* Ring 2: beveled upper shoulder */
		lpos[i2][0] = (cphi * rj * 0.62f * wob + shift_x * 0.48f) * rx;
		lpos[i2][1] = (sphi * rj * 0.62f * wob + shift_y * 0.48f) * ry;
		lpos[i2][2] = (0.78f + 0.18f * (r_wob - 0.5f)) * h;
	}
	lpos[ap][0] = shift_x * 0.65f * rx;
	lpos[ap][1] = shift_y * 0.65f * ry;
	lpos[ap][2] = 1.00f * h;

	/* Intersect upper rings with two tilted fracture planes along rays from interior center
	 * (nacre/land.py:187-198), preserving strict star-convexity & CCW winding. */
	{
		static const float cut_turns[2]  = { 0.0f, 2.20f };
		static const float cut_slopes[2] = { 0.36f, 1.15f };
		float ctr[3] = { shift_x * 0.18f * rx, shift_y * 0.18f * ry, 0.04f * h };
		float lim[22];
		int p_idx;

		for (i = 0u; i < vcount; i++)
			lim[i] = 1.0f;

		for (p_idx = 0; p_idx < 2; p_idx++)
		{
			float rj0 = (float)(terrain_hash_u32(seed ^ (uint32_t)(0x771199eeu + p_idx * 0x27d4eb2du)) & 0xFFFFu) * (1.0f / 65535.0f);
			float rj1 = (float)(terrain_hash_u32(seed ^ (uint32_t)(0x993355bbu + p_idx * 0x165667b1u)) & 0xFFFFu) * (1.0f / 65535.0f);
			float yaw_p = az + cut_turns[p_idx] + (rj0 - 0.5f) * 0.72f;
			float px = cut_slopes[p_idx] * cosf(yaw_p);
			float py = cut_slopes[p_idx] * sinf(yaw_p);
			float pz = 1.0f;
			float max_proj = 1.0e-6f;
			float reach;

			for (i = (uint32_t)sides; i < vcount; i++)
			{
				float proj = (lpos[i][0] - ctr[0]) * px + (lpos[i][1] - ctr[1]) * py + (lpos[i][2] - ctr[2]) * pz;
				if (proj > max_proj)
					max_proj = proj;
			}
			reach = max_proj * (0.68f + 0.24f * rj1);
			for (i = (uint32_t)sides; i < vcount; i++)
			{
				float proj = (lpos[i][0] - ctr[0]) * px + (lpos[i][1] - ctr[1]) * py + (lpos[i][2] - ctr[2]) * pz;
				if (proj > 1.0e-6f)
				{
					float ratio = reach / proj;
					float mn = ratio < lim[i] ? ratio : lim[i];
					float d = 0.08f - fabsf(ratio - lim[i]);
					if (d > 0.0f)
						mn -= (d * d) * (1.0f / 0.32f);
					if (mn < 0.32f)
						mn = 0.32f;
					lim[i] = mn;
				}
			}
		}
		for (i = (uint32_t)sides; i < vcount; i++)
		{
			lpos[i][0] = ctr[0] + (lpos[i][0] - ctr[0]) * lim[i];
			lpos[i][1] = ctr[1] + (lpos[i][1] - ctr[1]) * lim[i];
			lpos[i][2] = ctr[2] + (lpos[i][2] - ctr[2]) * lim[i];
		}
	}

	/* One gentle bevel-relaxation pass on upper rings so wave-worn stones read smooth & tactile */
	for (i = 0u; i < vcount; i++)
	{
		rpos[i][0] = lpos[i][0];
		rpos[i][1] = lpos[i][1];
		rpos[i][2] = lpos[i][2];
	}
	for (i = 0u; i < (uint32_t)sides; i++)
	{
		uint32_t prev = (i + (uint32_t)sides - 1u) % (uint32_t)sides;
		uint32_t next = (i + 1u) % (uint32_t)sides;
		uint32_t i1 = (uint32_t)sides + i;
		uint32_t i2 = (uint32_t)(sides * 2) + i;
		int c;
		for (c = 0; c < 3; c++)
		{
			float avg1 = 0.25f * (lpos[(uint32_t)sides + prev][c] + lpos[(uint32_t)sides + next][c] +
				lpos[i][c] + lpos[i2][c]);
			float avg2 = 0.25f * (lpos[(uint32_t)(sides * 2) + prev][c] + lpos[(uint32_t)(sides * 2) + next][c] +
				lpos[i1][c] + lpos[ap][c]);
			rpos[i1][c] = 0.72f * lpos[i1][c] + 0.28f * avg1;
			rpos[i2][c] = 0.68f * lpos[i2][c] + 0.32f * avg2;
		}
	}

	{
		float max_z = fmaxf(h * 0.5f, 1.0e-4f);
		for (i = 0u; i < vcount; i++)
		{
			if (rpos[i][2] > max_z)
				max_z = rpos[i][2];
		}
		for (i = 0u; i < vcount; i++)
		{
			vh[i] = (i < (uint32_t)sides) ? 0.0f : terrain_clampf(rpos[i][2] / max_z, 0.08f, 1.0f);
			wpos[i][0] = origin[0] + tx[0] * rpos[i][0] + ty[0] * rpos[i][1] + up[0] * rpos[i][2];
			wpos[i][1] = origin[1] + tx[1] * rpos[i][0] + ty[1] * rpos[i][1] + up[1] * rpos[i][2];
			wpos[i][2] = origin[2] + tx[2] * rpos[i][0] + ty[2] * rpos[i][1] + up[2] * rpos[i][2];
			vnorm[i][0] = vnorm[i][1] = vnorm[i][2] = 0.0f;
		}
	}

	/* Strictly outward CCW side bands (0->1, 1->2) + dome cap fan (2->ap) */
	t = 0u;
	for (i = 0u; i < (uint32_t)sides; i++)
	{
		uint32_t j = (i + 1u) % (uint32_t)sides;
		uint8_t r0a = (uint8_t)i, r0b = (uint8_t)j;
		uint8_t r1a = (uint8_t)((uint32_t)sides + i), r1b = (uint8_t)((uint32_t)sides + j);
		uint8_t r2a = (uint8_t)((uint32_t)(sides * 2) + i), r2b = (uint8_t)((uint32_t)(sides * 2) + j);
		tris[t][0] = r0a; tris[t][1] = r0b; tris[t][2] = r1b; t++;
		tris[t][0] = r0a; tris[t][1] = r1b; tris[t][2] = r1a; t++;
		tris[t][0] = r1a; tris[t][1] = r1b; tris[t][2] = r2b; t++;
		tris[t][0] = r1a; tris[t][1] = r2b; tris[t][2] = r2a; t++;
		tris[t][0] = r2a; tris[t][1] = r2b; tris[t][2] = (uint8_t)ap; t++;
	}

	for (i = 0u; i < tcount; i++)
	{
		const float *p0 = wpos[tris[i][0]], *p1 = wpos[tris[i][1]], *p2 = wpos[tris[i][2]];
		float e1x = p1[0] - p0[0], e1y = p1[1] - p0[1], e1z = p1[2] - p0[2];
		float e2x = p2[0] - p0[0], e2y = p2[1] - p0[1], e2z = p2[2] - p0[2];
		float fnx = e1y * e2z - e1z * e2y;
		float fny = e1z * e2x - e1x * e2z;
		float fnz = e1x * e2y - e1y * e2x;
		int k;
		for (k = 0; k < 3; k++)
		{
			uint8_t vi = tris[i][k];
			vnorm[vi][0] += fnx; vnorm[vi][1] += fny; vnorm[vi][2] += fnz;
		}
	}

	base_v = cb->v_count;
	for (i = 0u; i < vcount; i++)
	{
		float nw[3] = { vnorm[i][0], vnorm[i][1], vnorm[i][2] };
		float nlen = sqrtf(nw[0] * nw[0] + nw[1] * nw[1] + nw[2] * nw[2]);
		float tw[3];
		float vj = 0.88f + 0.22f * ((float)(terrain_hash_u32(seed + i * 1013u + 7u) & 0xFFFFu) * (1.0f / 65535.0f));
		float shade_v = (0.80f + 0.24f * vh[i]) * vj;
		float cr = terrain_clampf(tint[0] * shade_v, 0.015f, 0.45f);
		float cg = terrain_clampf(tint[1] * shade_v, 0.015f, 0.45f);
		float cb_c = terrain_clampf(tint[2] * shade_v, 0.015f, 0.45f);
		struct xgpu_terrain_rt_vertex *a;

		if (nlen > 1.0e-8f) { nw[0] /= nlen; nw[1] /= nlen; nw[2] /= nlen; }
		else { nw[0] = up[0]; nw[1] = up[1]; nw[2] = up[2]; }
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
		a->flags = terrain_pack_unorm2x16(cb_c, 0.0f);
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

/* Primitive 9c: Astra-inspired broken ribbed scalloped fan-shell (nacre/land.py:214-265).
 * 11 angular columns x 4 radial rings = 44 verts / 60 tris with phase-aligned sinusoidal ribs,
 * natural chipped outer lip, arched dome seated into the sand (hinge & outer rim z < 0 so nothing
 * floats on slopes), warm ivory/coral-hinge vertex coloration, and smooth outward area-weighted normals. */
static int clutter_emit_scallop_shell(struct clutter_builder *cb,
	const float origin[3], const float surf_n[3],
	float radius, float yaw, uint32_t seed)
{
	enum { SHELL_SEG = 11, SHELL_NR = 4, SHELL_V = 44, SHELL_T = 60 };
	float tx[3], ty[3], up[3] = { surf_n[0], surf_n[1], surf_n[2] };
	float cy = cosf(yaw), sy = sinf(yaw);
	float lpos[SHELL_V][3], wpos[SHELL_V][3], vnorm[SHELL_V][3];
	float vh[SHELL_V], vrib[SHELL_V], vf[SHELL_V];
	uint8_t tris[SHELL_T][3];
	float base_col[3];
	float sweep, side, tilt, nick, nick_depth, rib_j, max_lz;
	uint32_t base_v, i, j, t;

	if (!clutter_builder_reserve(cb, (uint32_t)SHELL_V, (uint32_t)SHELL_T))
		return 0;
	{
		float ref[3] = { cy, sy, 0.0f };
		terrain_ortho_tangent(up, ref, tx);
		ty[0] = up[1] * tx[2] - up[2] * tx[1];
		ty[1] = up[2] * tx[0] - up[0] * tx[2];
		ty[2] = up[0] * tx[1] - up[1] * tx[0];
	}

	{
		uint32_t h0 = terrain_hash_u32(seed ^ 0x3731a55au);
		uint32_t h1 = terrain_hash_u32(h0 ^ 0x9e3779b9u);
		uint32_t h2 = terrain_hash_u32(h1 ^ 0x85ebca6bu);
		float r_sw   = (float)(h0 & 0xFFFFu) * (1.0f / 65535.0f);
		float r_tilt = (float)((h0 >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
		float r_nick = (float)(h1 & 0xFFFFu) * (1.0f / 65535.0f);
		float r_chip = (float)((h1 >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
		float r_pal  = (float)(h2 & 0xFFFFu) * (1.0f / 65535.0f);
		float r_val  = (float)((h2 >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
		float val_mul = 0.86f + 0.22f * r_val;

		sweep = 1.08f + 0.64f * r_sw;
		side = ((h0 & 1u) != 0u) ? 1.0f : -1.0f;
		tilt = r_tilt - 0.44f;
		nick = sweep * side * (0.13f + 0.24f * r_nick);
		nick_depth = 0.16f + 0.22f * r_chip;
		rib_j = (r_chip - 0.5f) * 0.26f;

		/* Warm bleached-ivory / cream / coral-tinted coastal scallop shell palette */
		if (r_pal < 0.38f)
		{
			base_col[0] = 0.87f * val_mul;
			base_col[1] = 0.80f * val_mul;
			base_col[2] = 0.70f * val_mul;
		}
		else if (r_pal < 0.74f)
		{
			base_col[0] = 0.83f * val_mul;
			base_col[1] = 0.74f * val_mul;
			base_col[2] = 0.62f * val_mul;
		}
		else
		{
			base_col[0] = 0.89f * val_mul;
			base_col[1] = 0.76f * val_mul;
			base_col[2] = 0.65f * val_mul;
		}
	}

	max_lz = 1.0e-4f;
	for (i = 0u; i < (uint32_t)SHELL_SEG; i++)
	{
		float u = (float)i / (float)(SHELL_SEG - 1);
		float phi_raw = (u - 0.5f) * sweep;
		float phi = phi_raw + 0.045f * sinf(4.1f * phi_raw) * side;
		float ribphase = (float)i * (float)M_PI + rib_j;
		float ridge = cosf(ribphase);
		float r_edge = (float)(terrain_hash_u32(seed + i * 193u + 17u) & 0xFFFFu) * (1.0f / 65535.0f);
		float d_nick = (phi - nick) / fmaxf(0.14f * sweep, 0.08f);
		float corner = terrain_clampf(0.28f + 1.55f * side * phi / fmaxf(sweep, 0.20f), 0.0f, 1.0f);
		float outer = 1.0f - 0.042f * r_edge + 0.055f * ridge
			- expf(-(d_nick * d_nick)) * nick_depth
			- 0.22f * corner * corner;
		outer = terrain_clampf(outer, 0.42f, 1.08f);

		for (j = 0u; j < (uint32_t)SHELL_NR; j++)
		{
			float f = (float)j / (float)(SHELL_NR - 1);
			float r = 0.14f + (outer - 0.14f) * f;
			float x1 = r * cosf(phi) - 0.56f;
			float y1 = r * sinf(phi) + 0.068f * side * f * f;
			float sin_f = sinf((float)M_PI * f);
			float rib_wave = cosf(ribphase + 0.28f * f);
			float edge_tuck = (j == 0u || j == (uint32_t)(SHELL_NR - 1)) ? -0.115f : 0.0f;
			float side_tuck = (i == 0u || i == (uint32_t)(SHELL_SEG - 1)) ? -0.055f : 0.0f;
			float z1 = -0.042f + 0.39f * sin_f - 0.26f * y1 * y1
				+ 0.068f * rib_wave * (0.28f + 0.72f * f)
				+ 0.11f * tilt * x1 + 0.055f * side * y1
				+ edge_tuck + side_tuck;
			float lz = radius * z1 - ((j == 0u || j == (uint32_t)(SHELL_NR - 1)) ? 0.0032f : 0.0f);
			uint32_t idx = j * (uint32_t)SHELL_SEG + i;

			lpos[idx][0] = radius * x1;
			lpos[idx][1] = radius * y1;
			lpos[idx][2] = lz;
			vrib[idx] = 0.5f + 0.5f * rib_wave;
			vf[idx] = f;
			if (lz > max_lz)
				max_lz = lz;
		}
	}

	for (i = 0u; i < (uint32_t)SHELL_V; i++)
	{
		vh[i] = terrain_clampf((lpos[i][2] + 0.0018f) / (max_lz + 0.0018f), 0.0f, 1.0f);
		wpos[i][0] = origin[0] + tx[0] * lpos[i][0] + ty[0] * lpos[i][1] + up[0] * lpos[i][2];
		wpos[i][1] = origin[1] + tx[1] * lpos[i][0] + ty[1] * lpos[i][1] + up[1] * lpos[i][2];
		wpos[i][2] = origin[2] + tx[2] * lpos[i][0] + ty[2] * lpos[i][1] + up[2] * lpos[i][2];
		vnorm[i][0] = vnorm[i][1] = vnorm[i][2] = 0.0f;
	}

	/* Strictly CCW upward (+Z) fan grid triangles */
	t = 0u;
	for (j = 0u; j + 1u < (uint32_t)SHELL_NR; j++)
	{
		for (i = 0u; i + 1u < (uint32_t)SHELL_SEG; i++)
		{
			uint8_t a = (uint8_t)(j * (uint32_t)SHELL_SEG + i);
			uint8_t b = (uint8_t)((j + 1u) * (uint32_t)SHELL_SEG + i);
			uint8_t c = (uint8_t)(a + 1u);
			uint8_t d = (uint8_t)(b + 1u);
			tris[t][0] = a; tris[t][1] = b; tris[t][2] = c; t++;
			tris[t][0] = c; tris[t][1] = b; tris[t][2] = d; t++;
		}
	}

	for (i = 0u; i < (uint32_t)SHELL_T; i++)
	{
		const float *p0 = wpos[tris[i][0]], *p1 = wpos[tris[i][1]], *p2 = wpos[tris[i][2]];
		float e1x = p1[0] - p0[0], e1y = p1[1] - p0[1], e1z = p1[2] - p0[2];
		float e2x = p2[0] - p0[0], e2y = p2[1] - p0[1], e2z = p2[2] - p0[2];
		float fnx = e1y * e2z - e1z * e2y;
		float fny = e1z * e2x - e1x * e2z;
		float fnz = e1x * e2y - e1y * e2x;
		int k;
		for (k = 0; k < 3; k++)
		{
			uint8_t vi = tris[i][k];
			vnorm[vi][0] += fnx; vnorm[vi][1] += fny; vnorm[vi][2] += fnz;
		}
	}

	base_v = cb->v_count;
	for (i = 0u; i < (uint32_t)SHELL_V; i++)
	{
		float nw[3] = { vnorm[i][0], vnorm[i][1], vnorm[i][2] };
		float nlen = sqrtf(nw[0] * nw[0] + nw[1] * nw[1] + nw[2] * nw[2]);
		float tw[3];
		float hinge_w = (1.0f - vf[i]) * (1.0f - vf[i]);
		float rib_shade = 0.84f + 0.22f * vrib[i];
		/* Subtle warm coral-peach / ochre umbo hinge blending into creamy bleached-ivory ribs */
		float hr = 1.0f + 0.04f * hinge_w;
		float hg = 1.0f - 0.16f * hinge_w;
		float hb = 1.0f - 0.30f * hinge_w;
		float cr = terrain_clampf(base_col[0] * hr * rib_shade, 0.04f, 0.96f);
		float cg = terrain_clampf(base_col[1] * hg * rib_shade, 0.04f, 0.95f);
		float cb_c = terrain_clampf(base_col[2] * hb * rib_shade, 0.03f, 0.92f);
		struct xgpu_terrain_rt_vertex *a;

		if (nlen > 1.0e-8f) { nw[0] /= nlen; nw[1] /= nlen; nw[2] /= nlen; }
		else { nw[0] = up[0]; nw[1] = up[1]; nw[2] = up[2]; }
		if (nw[0] * up[0] + nw[1] * up[1] + nw[2] * up[2] < 0.0f)
		{
			nw[0] = -nw[0]; nw[1] = -nw[1]; nw[2] = -nw[2];
		}
		terrain_ortho_tangent(nw, tx, tw);

		cb->pos[(base_v + i) * 3u + 0u] = wpos[i][0];
		cb->pos[(base_v + i) * 3u + 1u] = wpos[i][1];
		cb->pos[(base_v + i) * 3u + 2u] = wpos[i][2];

		a = &cb->attr[base_v + i];
		a->uv[0] = vh[i];
		a->uv[1] = vrib[i]; /* rib trough (0) -> crest (1) for nacre & valley tint in frag shader */
		a->normal = terrain_encode_oct16(nw[0], nw[1], nw[2]);
		a->tangent = terrain_encode_oct16(tw[0], tw[1], tw[2]);
		a->lightmap_uv = terrain_pack_unorm2x16(cr, cg);
		a->flags = terrain_pack_unorm2x16(cb_c, 0.33f);
	}
	cb->v_count += (uint32_t)SHELL_V;

	for (i = 0u; i < (uint32_t)SHELL_T; i++)
	{
		uint32_t ti = cb->t_count++;
		cb->idx[ti * 3u + 0u] = base_v + tris[i][0];
		cb->idx[ti * 3u + 1u] = base_v + tris[i][1];
		cb->idx[ti * 3u + 2u] = base_v + tris[i][2];
		cb->mat[ti] = XGPU_TERRAIN_CLUTTER_MAT_SHELL;
	}
	return 1;
}

/* A beach's stones are a mixed lot, mostly paler than wet sand is dark: buff sandstone, grey
 * granite, brown ironstone, a few of dark basalt and of pale quartz. Stones all of one dark
 * colour read as specks on the sand. */
static void clutter_coastal_stone_tint(uint32_t seed, float out[3])
{
	static const float palette[5][3] = {
		{ 0.400f, 0.340f, 0.250f },  /* buff sandstone */
		{ 0.300f, 0.295f, 0.280f },  /* grey granite */
		{ 0.215f, 0.160f, 0.110f },  /* brown ironstone */
		{ 0.092f, 0.096f, 0.106f },  /* dark basalt */
		{ 0.560f, 0.540f, 0.500f },  /* pale quartz */
	};
	uint32_t h0 = terrain_hash_u32(seed ^ 0x6a09e667u);
	float r_cls = (float)(h0 & 0xFFFFu) * (1.0f / 65535.0f);
	float r_val = (float)((h0 >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
	float shade = 0.80f + 0.40f * r_val;
	uint32_t cls = (r_cls < 0.32f) ? 0u : (r_cls < 0.58f) ? 1u : (r_cls < 0.78f) ? 2u : (r_cls < 0.91f) ? 3u : 4u;

	out[0] = terrain_clampf(palette[cls][0] * shade, 0.05f, 0.66f);
	out[1] = terrain_clampf(palette[cls][1] * shade, 0.05f, 0.64f);
	out[2] = terrain_clampf(palette[cls][2] * shade, 0.05f, 0.60f);
}

/* Finalize a clutter_builder into a HitTable-ready local-space prototype mesh with face normals & bounds. */
static int clutter_finalize_proto(struct clutter_builder *cb, struct xgpu_terrain_clutter_chunk_mesh *dst)
{
	float lo[3] = { FLT_MAX, FLT_MAX, FLT_MAX };
	float hi[3] = { -FLT_MAX, -FLT_MAX, -FLT_MAX };
	float ctr[3], r2 = 0.0f;
	uint32_t v, t;

	memset(dst, 0, sizeof(*dst));
	if (!cb || cb->t_count == 0u || cb->v_count == 0u)
	{
		if (cb)
			clutter_builder_free(cb);
		return 0;
	}
	dst->face_normals = (uint32_t *)malloc((size_t)cb->t_count * sizeof(uint32_t));
	if (!dst->face_normals)
	{
		clutter_builder_free(cb);
		return 0;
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
	clutter_builder_free(cb);
	return 1;
}

void xgpu_terrain_prototypes_free(
	struct xgpu_terrain_clutter_chunk_mesh protos[XGPU_TERRAIN_CLUTTER_PROTO_COUNT])
{
	uint32_t p;

	if (!protos)
		return;
	for (p = 0u; p < XGPU_TERRAIN_CLUTTER_PROTO_COUNT; p++)
	{
		free(protos[p].positions);
		free(protos[p].attrs);
		free(protos[p].indices);
		free(protos[p].tri_materials);
		free(protos[p].face_normals);
	}
	memset(protos, 0, sizeof(*protos) * XGPU_TERRAIN_CLUTTER_PROTO_COUNT);
}

/* ---------- Data-Driven Per-Biome Micro-Clutter Table & Archetype Builders (Wave 56B)
 *
 * One unified table governs prototype geometry, per-slot HitTable budgets (strictly summing to
 * XGPU_TERRAIN_CLUTTER_MAX_INSTANCES = 65536 for zero-sort GPU scatter), stone lattice spacing,
 * and wind amplitude across ALL 5 outdoor biomes (BEACH, DESERT, FOREST, SNOW, VOLCANIC). */

enum terrain_clutter_archetype
{
	CLUTTER_ARCH_NONE = 0,
	CLUTTER_ARCH_MEADOW_GRASS,        /* LOD0 near-hero slender 3-segment blade carpet (protos 0, 1) */
	CLUTTER_ARCH_TALL_SEED_GRASS,     /* LOD0 tall sunlit meadow / sea-oats + arching seed-head stalks */
	CLUTTER_ARCH_DUNE_GRASS,          /* LOD0 wind-swept coastal meadow blade carpet (protos 0, 1) */
	CLUTTER_ARCH_MID_CARPET,          /* LOD1 mid-range seamless 9-blade carpet (proto 2 across all grassy biomes) */
	CLUTTER_ARCH_MACRO_TUFT,          /* LOD2 far broad asymmetric meadow-mat silhouette (proto 3) */
	CLUTTER_ARCH_ARID_SCRUB,          /* Dry desert sagebrush / arid canyon scrub (retired on Blood Gulch) */
	CLUTTER_ARCH_WOODLAND_FERN,       /* Broad radial woodland fern / sedge rosettes + forest grass (proto 4) */
	CLUTTER_ARCH_SANDSTONE_TALUS,     /* Stratified angular canyon sandstone talus slabs & gravel */
	CLUTTER_ARCH_MOSSY_STONE,         /* Woodland moss-capped stones & damp bark/root clusters */
	CLUTTER_ARCH_COASTAL_COBBLE,      /* Smooth tide-worn coastal cobbles & rock-base pebbles */
	CLUTTER_ARCH_COASTAL_WRACK,       /* Sun-bleached shells, weathered driftwood chips & tide pebbles */
	CLUTTER_ARCH_SNOW_CRUST_RIDGE,    /* Low wind-sculpted sastrugi snow/ice crust ridges */
	CLUTTER_ARCH_GLACIAL_ICE_SHARD,   /* Sharp crystalline faceted blue-white glacial ice shards */
	CLUTTER_ARCH_FROST_SLATE_SCREE,   /* Frost-rimed dark slate talus scree (rock/slope margins only) */
	CLUTTER_ARCH_BASALT_SHARD,        /* Sharp fractured angular dark basalt & glassy obsidian shards */
};

struct terrain_proto_spec
{
	uint8_t archetype;
	uint8_t variant;
	uint32_t budget;
	float radius;
	float height_scale;
	float aridity;
	float dry_base;
	uint32_t seed_salt;
};

struct terrain_biome_clutter_spec
{
	uint8_t has_grass;
	uint8_t has_outer_scree;
	float stone_step;
	float wind_amp;
	struct terrain_proto_spec protos[XGPU_TERRAIN_CLUTTER_PROTO_COUNT];
};

static const struct terrain_biome_clutter_spec g_biome_clutter_specs[5] = {
	/* 0: BIOME_BEACH (b30, deathisland): Wave 58 pure slender coastal dune grass carpet + Wave 63D Astra pebbles & scallop shells */
	{
		1u, 1u, 0.76f, 1.15f,
		{
			{ CLUTTER_ARCH_DUNE_GRASS,      0u, 15500u, 0.12f, 1.02f, 0.24f, 0.12f, 0x1a2b3c4du },
			{ CLUTTER_ARCH_DUNE_GRASS,      1u, 15500u, 0.12f, 1.12f, 0.20f, 0.10f, 0x3b4c5d6eu },
			{ CLUTTER_ARCH_MID_CARPET,      0u, 17500u, 0.26f, 1.04f, 0.22f, 0.12f, 0x5c6d7e8fu },
			{ CLUTTER_ARCH_MACRO_TUFT,      0u, 14536u, 0.48f, 1.00f, 0.20f, 0.12f, 0x7d8e9fa0u },
			{ CLUTTER_ARCH_NONE,            0u,     0u, 0.00f, 0.00f, 0.00f, 0.00f, 0x00000000u },
			{ CLUTTER_ARCH_NONE,            0u,     0u, 0.00f, 0.00f, 0.00f, 0.00f, 0x00000000u },
			{ CLUTTER_ARCH_COASTAL_COBBLE,  0u,   625u, 0.44f, 1.60f, 0.00f, 0.00f, 0x243f6a88u },
			{ CLUTTER_ARCH_COASTAL_COBBLE,  1u,   625u, 0.46f, 1.90f, 0.00f, 0.00f, 0x45607b99u },
			{ CLUTTER_ARCH_NONE,            0u,     0u, 0.00f, 0.00f, 0.00f, 0.00f, 0x00000000u },
			{ CLUTTER_ARCH_NONE,            0u,     0u, 0.00f, 0.00f, 0.00f, 0.00f, 0x00000000u },
			{ CLUTTER_ARCH_COASTAL_WRACK,   0u,   625u, 0.42f, 1.50f, 0.00f, 0.00f, 0xdeadbeefu },
			{ CLUTTER_ARCH_COASTAL_WRACK,   1u,   625u, 0.44f, 1.70f, 0.00f, 0.00f, 0xcafebabeu },
		}
	},
	/* 1: BIOME_DESERT (bloodgulch, a50, ratrace): Wave 58 pure slender Halo CE canyon emerald meadow grass
	 * strictly on green turf patches; ZERO tall seed stalks, ZERO pebble blocks, ZERO scrub on bare sand! */
	{
		1u, 0u, 0.90f, 0.92f,
		{
			{ CLUTTER_ARCH_MEADOW_GRASS,    0u, 17500u, 0.12f, 0.80f, 0.22f, 0.10f, 0x1a2b3c4du },
			{ CLUTTER_ARCH_MEADOW_GRASS,    1u, 17500u, 0.12f, 0.88f, 0.18f, 0.08f, 0x3b4c5d6eu },
			{ CLUTTER_ARCH_MID_CARPET,      1u, 16500u, 0.26f, 0.82f, 0.20f, 0.10f, 0x5c6d7e8fu },
			{ CLUTTER_ARCH_MACRO_TUFT,      1u, 14036u, 0.46f, 0.78f, 0.18f, 0.10f, 0x7d8e9fa0u },
			{ CLUTTER_ARCH_NONE,            0u,     0u, 0.00f, 0.00f, 0.00f, 0.00f, 0x00000000u },
			{ CLUTTER_ARCH_NONE,            0u,     0u, 0.00f, 0.00f, 0.00f, 0.00f, 0x00000000u },
			{ CLUTTER_ARCH_NONE,            0u,     0u, 0.00f, 0.00f, 0.00f, 0.00f, 0x00000000u },
			{ CLUTTER_ARCH_NONE,            0u,     0u, 0.00f, 0.00f, 0.00f, 0.00f, 0x00000000u },
			{ CLUTTER_ARCH_NONE,            0u,     0u, 0.00f, 0.00f, 0.00f, 0.00f, 0x00000000u },
			{ CLUTTER_ARCH_NONE,            0u,     0u, 0.00f, 0.00f, 0.00f, 0.00f, 0x00000000u },
			{ CLUTTER_ARCH_NONE,            0u,     0u, 0.00f, 0.00f, 0.00f, 0.00f, 0x00000000u },
			{ CLUTTER_ARCH_NONE,            0u,     0u, 0.00f, 0.00f, 0.00f, 0.00f, 0x00000000u },
		}
	},
	/* 2: BIOME_FOREST (a30, c10, beavercreek, timberland): Wave 58 pure slender highland emerald carpet
	 * + mossy stones along margins/boulders (ferns & tall seed stalks retired; Bungie scenery owns larger flora) */
	{
		1u, 1u, 0.86f, 0.95f,
		{
			{ CLUTTER_ARCH_MEADOW_GRASS,    0u, 15500u, 0.12f, 1.08f, 0.10f, 0.06f, 0x1a2b3c4du },
			{ CLUTTER_ARCH_MEADOW_GRASS,    1u, 15500u, 0.12f, 1.18f, 0.08f, 0.05f, 0x3b4c5d6eu },
			{ CLUTTER_ARCH_MID_CARPET,      2u, 18000u, 0.26f, 1.08f, 0.10f, 0.06f, 0x5c6d7e8fu },
			{ CLUTTER_ARCH_MACRO_TUFT,      2u, 14036u, 0.50f, 1.04f, 0.08f, 0.06f, 0x7d8e9fa0u },
			{ CLUTTER_ARCH_NONE,            0u,     0u, 0.00f, 0.00f, 0.00f, 0.00f, 0x00000000u },
			{ CLUTTER_ARCH_NONE,            0u,     0u, 0.00f, 0.00f, 0.00f, 0.00f, 0x00000000u },
			{ CLUTTER_ARCH_MOSSY_STONE,     0u,   410u, 0.36f, 1.00f, 0.65f, 0.00f, 0x243f6a88u },
			{ CLUTTER_ARCH_MOSSY_STONE,     1u,   410u, 0.36f, 1.10f, 0.72f, 0.00f, 0x45607b99u },
			{ CLUTTER_ARCH_MOSSY_STONE,     2u,   410u, 0.36f, 0.96f, 0.68f, 0.00f, 0x66818caau },
			{ CLUTTER_ARCH_MOSSY_STONE,     3u,   410u, 0.36f, 1.16f, 0.75f, 0.00f, 0x87a29dbbu },
			{ CLUTTER_ARCH_MOSSY_STONE,     4u,   430u, 0.40f, 1.26f, 0.85f, 0.00f, 0xa8c3aeccu },
			{ CLUTTER_ARCH_MOSSY_STONE,     5u,   430u, 0.40f, 1.32f, 0.85f, 0.00f, 0xc9e4bfddu },
		}
	},
	/* 3: BIOME_SNOW (b40, c40, sidewinder): ZERO grass, ZERO origami snow-crust ridges, ZERO ice shards!
	 * Clean shading + subsurface sparkle carry open snow & ice; only low rounded frost-slate cobbles
	 * nestled tightly against large boulder bases (rock_talus > 0.42). */
	{
		0u, 0u, 0.90f, 0.00f,
		{
			{ CLUTTER_ARCH_NONE,              0u,     0u, 0.00f, 0.00f, 0.00f, 0.00f, 0x00000000u },
			{ CLUTTER_ARCH_NONE,              0u,     0u, 0.00f, 0.00f, 0.00f, 0.00f, 0x00000000u },
			{ CLUTTER_ARCH_NONE,              0u,     0u, 0.00f, 0.00f, 0.00f, 0.00f, 0x00000000u },
			{ CLUTTER_ARCH_NONE,              0u,     0u, 0.00f, 0.00f, 0.00f, 0.00f, 0x00000000u },
			{ CLUTTER_ARCH_NONE,              0u,     0u, 0.00f, 0.00f, 0.00f, 0.00f, 0x00000000u },
			{ CLUTTER_ARCH_NONE,              0u,     0u, 0.00f, 0.00f, 0.00f, 0.00f, 0x00000000u },
			{ CLUTTER_ARCH_NONE,              0u,     0u, 0.00f, 0.00f, 0.00f, 0.00f, 0x00000000u },
			{ CLUTTER_ARCH_NONE,              0u,     0u, 0.00f, 0.00f, 0.00f, 0.00f, 0x00000000u },
			{ CLUTTER_ARCH_NONE,              0u,     0u, 0.00f, 0.00f, 0.00f, 0.00f, 0x00000000u },
			{ CLUTTER_ARCH_NONE,              0u,     0u, 0.00f, 0.00f, 0.00f, 0.00f, 0x00000000u },
			{ CLUTTER_ARCH_FROST_SLATE_SCREE, 0u, 32768u, 0.36f, 0.78f, 0.72f, 0.00f, 0xa8c3aeccu },
			{ CLUTTER_ARCH_FROST_SLATE_SCREE, 1u, 32768u, 0.36f, 0.86f, 0.80f, 0.00f, 0xc9e4bfddu },
		}
	},
	/* 4: BIOME_VOLCANIC (d20): ZERO grass! Jagged angular dark basalt/obsidian shards + charred talus */
	{
		0u, 1u, 0.74f, 0.00f,
		{
			{ CLUTTER_ARCH_NONE,         0u,     0u, 0.00f, 0.00f, 0.00f, 0.00f, 0x00000000u },
			{ CLUTTER_ARCH_NONE,         0u,     0u, 0.00f, 0.00f, 0.00f, 0.00f, 0x00000000u },
			{ CLUTTER_ARCH_NONE,         0u,     0u, 0.00f, 0.00f, 0.00f, 0.00f, 0x00000000u },
			{ CLUTTER_ARCH_NONE,         0u,     0u, 0.00f, 0.00f, 0.00f, 0.00f, 0x00000000u },
			{ CLUTTER_ARCH_NONE,         0u,     0u, 0.00f, 0.00f, 0.00f, 0.00f, 0x00000000u },
			{ CLUTTER_ARCH_NONE,         0u,     0u, 0.00f, 0.00f, 0.00f, 0.00f, 0x00000000u },
			{ CLUTTER_ARCH_BASALT_SHARD, 0u, 10928u, 0.38f, 1.00f, 0.35f, 0.00f, 0x243f6a88u },
			{ CLUTTER_ARCH_BASALT_SHARD, 1u, 10928u, 0.38f, 1.12f, 0.45f, 0.00f, 0x45607b99u },
			{ CLUTTER_ARCH_BASALT_SHARD, 2u, 10928u, 0.38f, 0.96f, 0.30f, 0.00f, 0x66818caau },
			{ CLUTTER_ARCH_BASALT_SHARD, 3u, 10928u, 0.38f, 1.16f, 0.50f, 0.00f, 0x87a29dbbu },
			{ CLUTTER_ARCH_BASALT_SHARD, 4u, 10912u, 0.42f, 1.26f, 0.22f, 0.00f, 0xa8c3aeccu },
			{ CLUTTER_ARCH_BASALT_SHARD, 5u, 10912u, 0.42f, 1.34f, 0.25f, 0.00f, 0xc9e4bfddu },
		}
	},
};

static const struct terrain_biome_clutter_spec *terrain_biome_clutter_spec_get(uint32_t biome)
{
	return &g_biome_clutter_specs[(biome < 5u) ? biome : XGPU_SCENERY_ROCK_DESERT];
}

void xgpu_terrain_compute_proto_budgets(uint32_t biome, float grass_ratio,
	uint32_t out_first[XGPU_TERRAIN_CLUTTER_PROTO_COUNT],
	uint32_t out_cap[XGPU_TERRAIN_CLUTTER_PROTO_COUNT])
{
	const struct terrain_biome_clutter_spec *bspec = terrain_biome_clutter_spec_get(biome);
	uint32_t cap[XGPU_TERRAIN_CLUTTER_PROTO_COUNT];
	uint32_t p, total = 0u, off = 0u;
	const uint32_t MAX_INST = XGPU_TERRAIN_CLUTTER_MAX_INSTANCES;

	memset(cap, 0, sizeof(cap));
	if (!bspec->has_grass)
	{
		for (p = 0u; p < XGPU_TERRAIN_CLUTTER_PROTO_COUNT; p++)
			cap[p] = bspec->protos[p].budget;
	}
	else if (biome == XGPU_SCENERY_ROCK_DESERT)
	{
		/* Wave 58: 100% of Blood Gulch's 65,536 slots serve pure slender 4-tier Halo CE canyon
		 * emerald meadow grass (Phase 7 0.06 wu ultra-near + LOD0/LOD1/LOD2; protos 4..5 retired). */
		(void)grass_ratio;
		cap[0] = (MAX_INST * 27u) / 100u; /* Ultra-Near + LOD0 Near A: ~17,694 */
		cap[1] = (MAX_INST * 27u) / 100u; /* Ultra-Near + LOD0 Near B: ~17,694 */
		cap[2] = (MAX_INST * 25u) / 100u; /* LOD1 Mid Carpet: ~16,384 */
		cap[3] = MAX_INST - cap[0] - cap[1] - cap[2]; /* LOD2 Far Macro: ~13,764 */
		cap[4] = 0u;
		cap[5] = 0u;
		cap[6] = 0u;
		cap[7] = 0u;
		cap[8] = 0u;
		cap[9] = 0u;
		cap[10] = 0u;
		cap[11] = 0u;
	}
	else if (biome == XGPU_SCENERY_ROCK_BEACH)
	{
		/* Wave 58: Pure slender 4-tier coastal dune grass carpet (~95-97% grass, ~3-5% cobbles/wrack;
		 * tall seed stalks in protos 4..5 retired and reallocated into fine dune grass). */
		float g = (grass_ratio >= 0.0f) ? terrain_clampf(grass_ratio, 0.0f, 1.0f) : 0.45f;
		uint32_t grass_n = (uint32_t)lrintf((float)MAX_INST * terrain_clampf(0.945f + 0.025f * g, 0.945f, 0.970f));
		uint32_t min_n = MAX_INST - grass_n;
		uint32_t g_mid = (grass_n * 27u) / 100u;
		uint32_t g_macro = (grass_n * 22u) / 100u;
		uint32_t g_main = (grass_n - g_mid - g_macro) / 2u;
		uint32_t m_q = min_n / 4u;

		cap[0] = g_main;
		cap[1] = grass_n - g_mid - g_macro - g_main;
		cap[2] = g_mid;
		cap[3] = g_macro;
		cap[4] = 0u;
		cap[5] = 0u;
		cap[6] = m_q;
		cap[7] = m_q;
		cap[8] = 0u;
		cap[9] = 0u;
		cap[10] = m_q;
		cap[11] = min_n - m_q * 3u;
	}
	else /* BIOME_FOREST (a30, c10, beavercreek, timberland, infinity) */
	{
		/* Wave 58: Pure slender 4-tier highland emerald grass carpet (~95-97% grass, ~3-5% mossy stones;
		 * woodland fern rosettes & tall seed stalks in protos 4..5 retired into fine blade carpet). */
		float g = (grass_ratio >= 0.0f) ? terrain_clampf(grass_ratio, 0.0f, 1.0f) : 0.72f;
		uint32_t grass_n = (uint32_t)lrintf((float)MAX_INST * terrain_clampf(0.950f + 0.020f * g, 0.950f, 0.970f));
		uint32_t stone_n = MAX_INST - grass_n;
		uint32_t g_mid = (grass_n * 28u) / 100u;
		uint32_t g_macro = (grass_n * 22u) / 100u;
		uint32_t g_main = (grass_n - g_mid - g_macro) / 2u;
		uint32_t s_reg = (stone_n * 16u) / 100u;
		uint32_t s_hvy = (stone_n - s_reg * 4u) / 2u;

		cap[0] = g_main;
		cap[1] = grass_n - g_mid - g_macro - g_main;
		cap[2] = g_mid;
		cap[3] = g_macro;
		cap[4] = 0u;
		cap[5] = 0u;
		cap[6] = s_reg;
		cap[7] = s_reg;
		cap[8] = s_reg;
		cap[9] = s_reg;
		cap[10] = s_hvy;
		cap[11] = stone_n - s_reg * 4u - s_hvy;
	}

	/* Guarantee exact sum == XGPU_TERRAIN_CLUTTER_MAX_INSTANCES across active slots (never inflate NONE) */
	for (p = 0u; p < XGPU_TERRAIN_CLUTTER_PROTO_COUNT; p++)
	{
		if (bspec->protos[p].archetype == CLUTTER_ARCH_NONE)
			cap[p] = 0u;
		total += cap[p];
	}
	if (total > 0u && total != MAX_INST)
	{
		uint32_t best_p = XGPU_TERRAIN_CLUTTER_PROTO_COUNT;
		for (p = 0u; p < XGPU_TERRAIN_CLUTTER_PROTO_COUNT; p++)
		{
			if (bspec->protos[p].archetype == CLUTTER_ARCH_NONE)
				continue;
			if (best_p >= XGPU_TERRAIN_CLUTTER_PROTO_COUNT || cap[p] > cap[best_p])
				best_p = p;
		}
		if (best_p < XGPU_TERRAIN_CLUTTER_PROTO_COUNT)
		{
			if (total < MAX_INST)
				cap[best_p] += (MAX_INST - total);
			else if (cap[best_p] >= (total - MAX_INST))
				cap[best_p] -= (total - MAX_INST);
		}
	}

	for (p = 0u; p < XGPU_TERRAIN_CLUTTER_PROTO_COUNT; p++)
	{
		if (out_first)
			out_first[p] = off;
		if (out_cap)
			out_cap[p] = cap[p];
		off += cap[p];
	}
}

static int clutter_build_proto_from_spec(uint32_t biome, const struct terrain_proto_spec *spec,
	struct xgpu_terrain_clutter_chunk_mesh *dst)
{
	static const float up_z[3] = { 0.0f, 0.0f, 1.0f };
	static const float grass_ref_soil[3] = { 0.145f, 0.205f, 0.068f };
	static const float desert_ref_soil[3] = { 0.34f, 0.27f, 0.20f };
	struct clutter_builder cb;
	uint32_t i;

	memset(dst, 0, sizeof(*dst));
	if (!spec || spec->archetype == CLUTTER_ARCH_NONE || spec->budget == 0u)
		return 1;

	memset(&cb, 0, sizeof(cb));

	switch (spec->archetype)
	{
	case CLUTTER_ARCH_MEADOW_GRASS:
	case CLUTTER_ARCH_DUNE_GRASS:
	{
		const int is_dune = (spec->archetype == CLUTTER_ARCH_DUNE_GRASS);
		const float R = spec->radius;
		/* Wave 56B: Tight terrain-hugging 3-micro-tuft LOD0 cluster (15 slender 3-segment curved
		 * blades = 75 tris / 105 verts across a 36 cm radius footprint -> 8.5x leaner per instance
		 * than Wave 55's 650-tri stamp, hugs 40-deg hills flush with zero floating, zero straw litter!) */
		const uint32_t NUM_CLUMPS = 3u;
		const uint32_t seed0 = spec->seed_salt;
		static const float micro_xy[3][2] = {
			{ -0.44f, -0.26f },
			{  0.48f, -0.18f },
			{ -0.04f,  0.46f }
		};
		static const float micro_h[3] = { 0.94f, 1.08f, 0.92f };

		(void)clutter_builder_reserve(&cb, 128u, 96u);
		for (i = 0u; i < NUM_CLUMPS; i++)
		{
			uint32_t hs = terrain_hash_u32(seed0 ^ (i * 0x85ebca6bu + 0x517cc1b7u));
			float r0 = (float)(hs & 0xFFFFu) * (1.0f / 65535.0f);
			float r1 = (float)((hs >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
			uint32_t hs2 = terrain_hash_u32(hs ^ 0xc2b2ae35u);
			float r2 = (float)(hs2 & 0xFFFFu) * (1.0f / 65535.0f);
			float r3 = (float)((hs2 >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
			float ox = micro_xy[i][0] * R + (r0 - 0.5f) * 0.30f * R;
			float oy = micro_xy[i][1] * R + (r1 - 0.5f) * 0.30f * R;
			float rad_u = terrain_clampf(sqrtf(ox * ox + oy * oy) / fmaxf(R, 0.01f), 0.0f, 1.2f);
			float origin[3];
			float clump_v = 0.65f + 0.35f * (1.0f - 0.40f * rad_u * rad_u);
			float base_h = (is_dune ? 0.062f : 0.058f) + (is_dune ? 0.044f : 0.042f) * r2;
			float yaw = r3 * (2.0f * (float)M_PI) + (float)spec->variant * 1.17f;
			float wind_x = is_dune ? (0.34f + 0.14f * cosf(yaw)) : (0.18f + 0.14f * cosf(yaw));
			float wind_y = is_dune ? (0.18f + 0.10f * sinf(yaw)) : (0.08f + 0.12f * sinf(yaw));

			base_h *= spec->height_scale * micro_h[i];
			origin[0] = ox;
			origin[1] = oy;
			origin[2] = -0.0040f - 0.0025f * rad_u * rad_u;

			(void)clutter_emit_grass_tuft_hero(&cb, origin, up_z, base_h, yaw, grass_ref_soil,
				0.96f, clump_v, 0.78f + 0.20f * r1, wind_x, wind_y, spec->dry_base,
				spec->aridity, hs ^ 0x336699u, 5);
		}
		break;
	}

	case CLUTTER_ARCH_MID_CARPET:
	{
		/* LOD1 Mid-Range Seamless 9-Blade Carpet (proto_id = 2 across all grassy biomes: 27 tris / 45 verts) */
		(void)clutter_emit_mid_carpet_tuft(&cb, biome, spec->radius, spec->height_scale,
			spec->dry_base, spec->seed_salt);
		break;
	}

	case CLUTTER_ARCH_MACRO_TUFT:
	{
		/* LOD2 Far Merged Macro-Tuft Mat (proto_id = 3, 24 tris / 40 verts) */
		(void)clutter_emit_macro_tuft(&cb, biome, spec->radius, spec->height_scale,
			spec->dry_base, spec->seed_salt);
		break;
	}

	case CLUTTER_ARCH_TALL_SEED_GRASS:
	{
		const float R = spec->radius;
		const uint32_t NUM_CLUMPS = 2u;
		const uint32_t NUM_STALKS = 4u;
		const uint32_t seed0 = spec->seed_salt;

		(void)clutter_builder_reserve(&cb, 128u, 96u);
		for (i = 0u; i < NUM_CLUMPS; i++)
		{
			uint32_t hs = terrain_hash_u32(seed0 ^ (i * 0x85ebca6bu + 0x7f4a7c15u));
			float r0 = (float)(hs & 0xFFFFu) * (1.0f / 65535.0f);
			float r1 = (float)((hs >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
			uint32_t hs2 = terrain_hash_u32(hs ^ 0xc2b2ae35u);
			float r2 = (float)(hs2 & 0xFFFFu) * (1.0f / 65535.0f);
			float r3 = (float)((hs2 >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
			float theta = (float)i * (float)M_PI + (r1 - 0.5f) * 0.90f + (float)spec->variant * 0.9f;
			float r = R * (0.28f + 0.36f * r0);
			float origin[3];
			float base_h = (0.068f + 0.044f * r2) * spec->height_scale;
			float wind_x = (biome == XGPU_SCENERY_ROCK_BEACH ? 0.30f : 0.20f) + 0.14f * cosf(theta);
			float wind_y = (biome == XGPU_SCENERY_ROCK_BEACH ? 0.16f : 0.10f) + 0.12f * sinf(theta);

			origin[0] = cosf(theta) * r;
			origin[1] = sinf(theta) * r;
			origin[2] = -0.0040f;

			(void)clutter_emit_grass_tuft_hero(&cb, origin, up_z, base_h, r3 * (2.0f * (float)M_PI),
				grass_ref_soil, 0.96f, 0.85f, 0.78f + 0.20f * r1, wind_x, wind_y,
				spec->dry_base, spec->aridity, hs ^ 0x55aa33u, 5);
		}
		for (i = 0u; i < NUM_STALKS; i++)
		{
			uint32_t hs = terrain_hash_u32(seed0 ^ 0xa54ff53au ^ (i * 0x9e3779b1u));
			float r0 = (float)(hs & 0xFFFFu) * (1.0f / 65535.0f);
			float r1 = (float)((hs >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
			float r = R * 0.58f * sqrtf(((float)i + 0.5f * r0) / (float)NUM_STALKS);
			float theta = (float)i * 2.39996323f + r1 * 0.6f;
			float origin[3] = { cosf(theta) * r, sinf(theta) * r, -0.0080f };
			float sh = (0.110f + 0.055f * r0) * spec->height_scale;
			(void)clutter_emit_seed_stalk(&cb, origin, up_z, sh, r1 * (2.0f * (float)M_PI), 0.22f, 0.12f, hs);
		}
		break;
	}

	case CLUTTER_ARCH_ARID_SCRUB:
	{
		/* Bold woody desert canyon sagebrush / arid scrub bushes (0.20..0.42 wu spread, knee-high
		 * sprigs) + dry golden desert bunchgrass so Blood Gulch / a50 dirt reads unmistakably at 30m! */
		const float R = spec->radius;
		const uint32_t NUM_SCRUB = 18u;
		const uint32_t NUM_DRY_TUFTS = 22u;
		const uint32_t NUM_STRAW = 16u;
		const uint32_t seed0 = spec->seed_salt;

		(void)clutter_builder_reserve(&cb, 1200u, 720u);
		for (i = 0u; i < NUM_SCRUB; i++)
		{
			uint32_t hs = terrain_hash_u32(seed0 ^ (i * 0x85ebca6bu + 0x13572468u));
			float r0 = (float)(hs & 0xFFFFu) * (1.0f / 65535.0f);
			float r1 = (float)((hs >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
			uint32_t hs2 = terrain_hash_u32(hs ^ 0xc2b2ae35u);
			float r2 = (float)(hs2 & 0xFFFFu) * (1.0f / 65535.0f);
			float v = ((float)i + 0.20f + 0.60f * r0) / (float)NUM_SCRUB;
			float rad_u = sqrtf(fmaxf(0.0f, 1.0f - sqrtf(fmaxf(0.0f, 1.0f - v))));
			float r = R * 0.78f * rad_u;
			float th = (float)i * 2.39996323f + (r1 - 0.5f) * 0.65f;
			float origin[3] = { cosf(th) * r, sinf(th) * r, -0.0070f - 0.0030f * rad_u * rad_u };
			float sh = (0.068f + 0.072f * r2) * spec->height_scale * (1.0f - 0.20f * rad_u * rad_u);
			int sprigs = (rad_u < 0.52f) ? 6 : 5;
			(void)clutter_emit_arid_scrub_tuft(&cb, origin, up_z, sh, r1 * (2.0f * (float)M_PI), hs, sprigs);
		}
		for (i = 0u; i < NUM_DRY_TUFTS; i++)
		{
			uint32_t hs = terrain_hash_u32(seed0 ^ 0x55aa33ccu ^ (i * 0x9e3779b1u));
			float r0 = (float)(hs & 0xFFFFu) * (1.0f / 65535.0f);
			float r1 = (float)((hs >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
			uint32_t hs2 = terrain_hash_u32(hs ^ 0x27d4eb2du);
			float r2 = (float)(hs2 & 0xFFFFu) * (1.0f / 65535.0f);
			float v = ((float)i + 0.15f + 0.70f * r0) / (float)NUM_DRY_TUFTS;
			float rad_u = sqrtf(fmaxf(0.0f, 1.0f - sqrtf(fmaxf(0.0f, 1.0f - v))));
			float r = R * rad_u;
			float th = (float)i * 2.39996323f + (r1 - 0.5f) * 0.55f;
			float origin[3] = { cosf(th) * r, sinf(th) * r, -0.0055f - 0.0025f * rad_u * rad_u };
			float bh = (0.042f + 0.056f * r2) * spec->height_scale;
			(void)clutter_emit_grass_tuft_hero(&cb, origin, up_z, bh, r1 * (2.0f * (float)M_PI),
				grass_ref_soil, 0.28f, 0.65f, 0.45f + 0.25f * r0, 0.20f, 0.10f,
				spec->dry_base, spec->aridity, hs ^ 0x778899u, 4);
		}
		for (i = 0u; i < NUM_STRAW; i++)
		{
			uint32_t hs = terrain_hash_u32(seed0 ^ 0x771199eeu ^ (i * 0x27d4eb2du));
			float r0 = (float)(hs & 0xFFFFu) * (1.0f / 65535.0f);
			float r1 = (float)((hs >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
			float r = R * 0.92f * sqrtf(((float)i + 0.5f * r0) / (float)NUM_STRAW);
			float th = (float)i * 2.39996323f + r1 * 0.6f;
			float origin[3] = { cosf(th) * r, sinf(th) * r, -0.0030f };
			(void)clutter_emit_straw(&cb, origin, up_z, 0.045f + 0.055f * r0, r1 * (2.0f * (float)M_PI), hs);
		}
		break;
	}

	case CLUTTER_ARCH_WOODLAND_FERN:
	{
		/* Wave 56B: Crisp single-rosette woodland/swamp fern (7 arching fronds + 6 meadow blades = 65 tris) */
		const float R = spec->radius;
		const uint32_t seed0 = spec->seed_salt;
		float f_origin[3] = { 0.0f, 0.0f, -0.0080f };
		float g_origin[3];

		(void)clutter_builder_reserve(&cb, 128u, 96u);
		(void)clutter_emit_woodland_fern(&cb, f_origin, up_z, 0.145f * spec->height_scale, 0.35f, seed0, 7);
		g_origin[0] = 0.025f * R;
		g_origin[1] = -0.020f * R;
		g_origin[2] = -0.0050f;
		(void)clutter_emit_grass_tuft_hero(&cb, g_origin, up_z, 0.072f * spec->height_scale, 1.1f,
			grass_ref_soil, 0.96f, 0.82f, 0.84f, 0.14f, 0.08f, spec->dry_base, spec->aridity,
			seed0 ^ 0x112233u, 6);
		break;
	}

	case CLUTTER_ARCH_SANDSTONE_TALUS:
	{
		/* Chunky stratified angular canyon sandstone rocks (0.08..0.32 wu diameter) + medium scree + gravel */
		const float R = spec->radius;
		const int is_heavy = (spec->variant >= 4u);
		const uint32_t NUM_TIER_A = is_heavy ? 4u : 3u;
		const uint32_t NUM_TIER_B = is_heavy ? 9u : 8u;
		const uint32_t NUM_TIER_C = is_heavy ? 16u : 18u;
		const uint16_t primary_mat = is_heavy ? XGPU_TERRAIN_CLUTTER_MAT_SCREE : XGPU_TERRAIN_CLUTTER_MAT_PEBBLE;
		const uint32_t seed0 = spec->seed_salt;
		float cobble_xy[8][3];
		uint32_t cobble_n = 0u;

		(void)clutter_builder_reserve(&cb, 320u, 320u);
		for (i = 0u; i < NUM_TIER_A; i++)
		{
			uint32_t hs = terrain_hash_u32(seed0 ^ (i * 0x85ebca6bu + 0x11111111u));
			float r0 = (float)(hs & 0xFFFFu) * (1.0f / 65535.0f);
			float r1 = (float)((hs >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
			uint32_t hs2 = terrain_hash_u32(hs ^ 0xc2b2ae35u);
			float r2 = (float)(hs2 & 0xFFFFu) * (1.0f / 65535.0f);
			float r3 = (float)((hs2 >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
			float rad = (is_heavy ? 0.052f : 0.036f) + (is_heavy ? 0.068f : 0.052f) * r0;
			float ay = 0.56f + 0.42f * r1;
			/* Bold stratified sedimentary chunks with crisp vertical profile */
			float az = (is_heavy ? 0.48f : 0.44f) + 0.34f * r2;
			float px = 0.0f, py = 0.0f;
			int attempt, placed = 0;

			rad *= spec->height_scale;
			for (attempt = 0; attempt < 8; attempt++)
			{
				uint32_t as = terrain_hash_u32(hs2 ^ ((uint32_t)attempt * 0x517cc1b7u + 0x99u));
				float ra = (float)(as & 0xFFFFu) * (1.0f / 65535.0f);
				float rb = (float)((as >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
				float r = R * 0.72f * sqrtf(((float)i + 0.22f + 0.52f * ra) / (float)NUM_TIER_A);
				float th = (float)i * 2.39996323f + (rb - 0.5f) * 0.90f + (float)attempt * 0.75f;
				uint32_t j;
				int overlap = 0;

				px = cosf(th) * r; py = sinf(th) * r;
				for (j = 0u; j < cobble_n; j++)
				{
					float dx = px - cobble_xy[j][0], dy = py - cobble_xy[j][1];
					float md = (rad + cobble_xy[j][2]) * 0.85f + 0.015f;
					if (dx * dx + dy * dy < md * md) { overlap = 1; break; }
				}
				if (!overlap) { placed = 1; break; }
			}
			if (!placed) continue;
			cobble_xy[cobble_n][0] = px; cobble_xy[cobble_n][1] = py; cobble_xy[cobble_n][2] = rad;
			cobble_n++;
			{
				float origin[3] = { px, py, -0.0080f };
				float tint[3];
				clutter_desert_stone_color(desert_ref_soil, r1, r2, tint);
				(void)clutter_emit_weathered_stone(&cb, origin, up_z, rad, ay, az, r3 * (2.0f * (float)M_PI),
					tint, is_heavy ? 0.65f : 0.0f, hs, (i < 2u) ? 5 : 4, primary_mat);
			}
		}
		for (i = 0u; i < NUM_TIER_B; i++)
		{
			uint32_t hs = terrain_hash_u32(seed0 ^ 0x44556677u ^ (i * 0x85ebca6bu));
			float r0 = (float)(hs & 0xFFFFu) * (1.0f / 65535.0f);
			float r1 = (float)((hs >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
			uint32_t hs2 = terrain_hash_u32(hs ^ 0x9e3779b9u);
			float r2 = (float)(hs2 & 0xFFFFu) * (1.0f / 65535.0f);
			float r3 = (float)((hs2 >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
			float v = ((float)i + 0.2f + 0.6f * r0) / (float)NUM_TIER_B;
			float rad_u = sqrtf(fmaxf(0.0f, 1.0f - sqrtf(fmaxf(0.0f, 1.0f - v))));
			float r = R * rad_u;
			float th = (float)i * 2.39996323f + (r1 - 0.5f) * 0.65f + (float)spec->variant * 1.3f;
			float origin[3] = { cosf(th) * r, sinf(th) * r, -0.0065f - 0.0030f * rad_u * rad_u };
			float rad = (0.020f + 0.026f * r2) * spec->height_scale;
			float tint[3];
			clutter_desert_stone_color(desert_ref_soil, r1, r2, tint);
			(void)clutter_emit_scree_medium(&cb, origin, up_z, rad, 0.52f + 0.44f * r3, 0.44f + 0.34f * r0,
				r3 * (2.0f * (float)M_PI), tint, 0.25f, hs, XGPU_TERRAIN_CLUTTER_MAT_PEBBLE);
		}
		for (i = 0u; i < NUM_TIER_C; i++)
		{
			uint32_t hs = terrain_hash_u32(seed0 ^ 0x8899aabbu ^ (i * 0x27d4eb2du));
			float r0 = (float)(hs & 0xFFFFu) * (1.0f / 65535.0f);
			float r1 = (float)((hs >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
			uint32_t hs2 = terrain_hash_u32(hs ^ 0x7f4a7c15u);
			float r2 = (float)(hs2 & 0xFFFFu) * (1.0f / 65535.0f);
			float r3 = (float)((hs2 >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
			float v = ((float)i + 0.15f + 0.70f * r0) / (float)NUM_TIER_C;
			float rad_u = sqrtf(fmaxf(0.0f, 1.0f - sqrtf(fmaxf(0.0f, 1.0f - v))));
			float r = R * rad_u;
			float th = (float)i * 2.39996323f + (r1 - 0.5f) * 0.75f + (float)spec->variant * 0.7f;
			float origin[3] = { cosf(th) * r, sinf(th) * r, -0.0045f - 0.0025f * rad_u * rad_u };
			float rad = 0.0095f + 0.0135f * r2;
			float tint[3];
			clutter_desert_stone_color(desert_ref_soil, r1, r2, tint);
			(void)clutter_emit_gravel_chip(&cb, origin, up_z, rad, 0.54f + 0.46f * r3, 0.46f + 0.36f * r0,
				r3 * (2.0f * (float)M_PI), tint, 0.0f, hs, XGPU_TERRAIN_CLUTTER_MAT_PEBBLE);
		}
		break;
	}

	case CLUTTER_ARCH_MOSSY_STONE:
	{
		/* Woodland & swamp moss-capped cobbles/boulders + gnarled protruding bog/forest roots */
		const float R = spec->radius;
		const int is_heavy = (spec->variant >= 4u);
		const uint32_t NUM_STONES = is_heavy ? 5u : 4u;
		const uint32_t NUM_PEBBLES = 8u;
		const uint32_t NUM_ROOTS = is_heavy ? 5u : 4u;
		const uint32_t seed0 = spec->seed_salt;

		(void)clutter_builder_reserve(&cb, 320u, 320u);
		for (i = 0u; i < NUM_STONES; i++)
		{
			uint32_t hs = terrain_hash_u32(seed0 ^ (i * 0x85ebca6bu + 0x22334455u));
			float r0 = (float)(hs & 0xFFFFu) * (1.0f / 65535.0f);
			float r1 = (float)((hs >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
			uint32_t hs2 = terrain_hash_u32(hs ^ 0xc2b2ae35u);
			float r2 = (float)(hs2 & 0xFFFFu) * (1.0f / 65535.0f);
			float r = R * 0.74f * sqrtf(((float)i + 0.25f + 0.50f * r0) / (float)NUM_STONES);
			float th = (float)i * 2.39996323f + (r1 - 0.5f) * 0.75f;
			float origin[3] = { cosf(th) * r, sinf(th) * r, -0.0080f };
			float rad = (is_heavy ? 0.044f : 0.034f) + (is_heavy ? 0.052f : 0.038f) * r0;
			float shade = 0.84f + 0.28f * r2;
			float tint[3] = { 0.20f * shade, 0.22f * shade, 0.18f * shade };
			(void)clutter_emit_weathered_stone(&cb, origin, up_z, rad * spec->height_scale,
				0.68f + 0.30f * r1, 0.48f + 0.32f * r2, r2 * (2.0f * (float)M_PI),
				tint, spec->aridity, hs, 6, XGPU_TERRAIN_CLUTTER_MAT_PEBBLE);
		}
		for (i = 0u; i < NUM_PEBBLES; i++)
		{
			uint32_t hs = terrain_hash_u32(seed0 ^ 0x55aa55aau ^ (i * 0x9e3779b1u));
			float r0 = (float)(hs & 0xFFFFu) * (1.0f / 65535.0f);
			float r1 = (float)((hs >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
			float r = R * 0.90f * sqrtf(((float)i + 0.20f + 0.60f * r0) / (float)NUM_PEBBLES);
			float th = (float)i * 2.39996323f + r1 * 0.8f;
			float origin[3] = { cosf(th) * r, sinf(th) * r, -0.0055f };
			float rad = 0.016f + 0.022f * r0;
			float shade = 0.85f + 0.25f * r1;
			float tint[3] = { 0.22f * shade, 0.24f * shade, 0.20f * shade };
			(void)clutter_emit_scree_medium(&cb, origin, up_z, rad, 0.62f + 0.36f * r0,
				0.44f + 0.30f * r1, r1 * (2.0f * (float)M_PI), tint, spec->aridity, hs, XGPU_TERRAIN_CLUTTER_MAT_PEBBLE);
		}
		for (i = 0u; i < NUM_ROOTS; i++)
		{
			uint32_t hs = terrain_hash_u32(seed0 ^ 0x778899aau ^ (i * 0x27d4eb2du));
			float r0 = (float)(hs & 0xFFFFu) * (1.0f / 65535.0f);
			float r1 = (float)((hs >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
			float r = R * 0.84f * sqrtf(((float)i + 0.30f + 0.40f * r0) / (float)NUM_ROOTS);
			float th = (float)i * 2.39996323f + r1 * 0.9f;
			float origin[3] = { cosf(th) * r, sinf(th) * r, -0.0050f };
			float len = (0.095f + 0.115f * r0) * spec->height_scale;
			float wid = 0.024f + 0.020f * r1;
			float h = 0.022f + 0.022f * r0;
			float shade = 0.80f + 0.30f * r1;
			float tint[3] = { 0.14f * shade, 0.105f * shade, 0.065f * shade };
			(void)clutter_emit_wood_chip(&cb, origin, up_z, len, wid, h, r1 * (2.0f * (float)M_PI),
				tint, hs, XGPU_TERRAIN_CLUTTER_MAT_SCREE);
		}
		break;
	}

	case CLUTTER_ARCH_COASTAL_COBBLE:
	{
		/* Wave 63D: Astra weathered boulder-apron & beach cobble/pebble/gravel cluster
		 * (4 small cobbles + 5 medium pebbles + 7 fine gravel chips = 211 verts / 318 tris). */
		const float R = spec->radius;
		const uint32_t NUM_COBBLES = 4u;
		const uint32_t NUM_PEBBLES = 5u;
		const uint32_t NUM_GRAVEL  = 7u;
		const uint32_t seed0 = spec->seed_salt;

		(void)clutter_builder_reserve(&cb, 224u, 336u);
		for (i = 0u; i < NUM_COBBLES; i++)
		{
			uint32_t hs = terrain_hash_u32(seed0 ^ (i * 0x85ebca6bu + 0x1122u));
			float r0 = (float)(hs & 0xFFFFu) * (1.0f / 65535.0f);
			float r1 = (float)((hs >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
			uint32_t hs2 = terrain_hash_u32(hs ^ 0xc2b2ae35u);
			float r2 = (float)(hs2 & 0xFFFFu) * (1.0f / 65535.0f);
			/* Gathered toward the cluster's middle, at any angle: an even spiral reads as sprinkled */
			float r = R * 0.62f * ((float)i + 0.20f + 0.80f * r2) / (float)NUM_COBBLES;
			float th = r1 * (2.0f * (float)M_PI) + (float)i * 1.7f;
			float origin[3] = { cosf(th) * r, sinf(th) * r, 0.0f };
			/* Mostly small cobbles, a few two or three times their size (ring 0 is under the sand) */
			float rad = (0.0130f + 0.0340f * (r0 * r0 * r0)) * spec->height_scale;
			float tint[3];
			clutter_coastal_stone_tint(hs2, tint);
			/* By the boulders: the scans as they are, broken and angular */
			if (!clutter_emit_scan_stone(&cb, origin, up_z, rad, r2 * (2.0f * (float)M_PI), tint, hs, 0,
					XGPU_TERRAIN_CLUTTER_MAT_PEBBLE))
				(void)clutter_emit_coastal_pebble(&cb, origin, up_z, rad, 0.60f + 0.36f * r1,
					0.36f + 0.22f * r2, r2 * (2.0f * (float)M_PI), tint, hs, 7, XGPU_TERRAIN_CLUTTER_MAT_PEBBLE);
		}
		for (i = 0u; i < NUM_PEBBLES; i++)
		{
			uint32_t hs = terrain_hash_u32(seed0 ^ 0x55aa55aau ^ (i * 0x9e3779b1u));
			float r0 = (float)(hs & 0xFFFFu) * (1.0f / 65535.0f);
			float r1 = (float)((hs >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
			uint32_t hs2 = terrain_hash_u32(hs ^ 0x27d4eb2du);
			float r2 = (float)(hs2 & 0xFFFFu) * (1.0f / 65535.0f);
			float r = R * 0.86f * powf(((float)i + 0.20f + 0.60f * r2) / (float)NUM_PEBBLES, 1.3f);
			float th = r1 * (2.0f * (float)M_PI) + (float)i * 2.1f;
			float origin[3] = { cosf(th) * r, sinf(th) * r, 0.0f };
			float rad = (0.0070f + 0.0110f * (r0 * r0)) * spec->height_scale;
			float tint[3];
			clutter_coastal_stone_tint(hs2, tint);
			if (!clutter_emit_scan_stone(&cb, origin, up_z, rad, r1 * (2.0f * (float)M_PI), tint, hs, 0,
					XGPU_TERRAIN_CLUTTER_MAT_PEBBLE))
				(void)clutter_emit_coastal_pebble(&cb, origin, up_z, rad, 0.58f + 0.38f * r1,
					0.38f + 0.24f * r2, r1 * (2.0f * (float)M_PI), tint, hs, 6, XGPU_TERRAIN_CLUTTER_MAT_PEBBLE);
		}
		for (i = 0u; i < NUM_GRAVEL; i++)
		{
			uint32_t hs = terrain_hash_u32(seed0 ^ 0x336699ccu ^ (i * 0x165667b1u));
			float r0 = (float)(hs & 0xFFFFu) * (1.0f / 65535.0f);
			float r1 = (float)((hs >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
			float r = R * 0.98f * sqrtf(((float)i + 0.15f + 0.70f * r0) / (float)NUM_GRAVEL);
			float th = (float)i * 2.39996323f + r1 * 1.25f + 1.4f;
			float origin[3] = { cosf(th) * r, sinf(th) * r, 0.0f };
			/* 0.5..1.2 cm fine coastal gravel chips (0.0038..0.0066 wu radius) */
			float rad = 0.0038f + 0.0028f * r0;
			float tint[3];
			clutter_coastal_stone_tint(hs, tint);
			(void)clutter_emit_gravel_chip(&cb, origin, up_z, rad, 0.62f + 0.34f * r1,
				0.48f + 0.22f * r0, r1 * (2.0f * (float)M_PI), tint, 0.0f, hs, XGPU_TERRAIN_CLUTTER_MAT_PEBBLE);
		}
		break;
	}

	case CLUTTER_ARCH_COASTAL_WRACK:
	{
		/* Wave 63D: Astra broken ribbed scalloped fan-shells + dark weathered coastal pebbles + gravel
		 * (2..3 ribbed scallop shells + 3 rounded pebbles + 6 gravel chips = 169..213 verts / 234..294 tris).
		 * ZERO rectangular driftwood planks/sticks! */
		const float R = spec->radius;
		const uint32_t NUM_SHELLS  = (spec->variant == 0u) ? 2u : 3u;
		const uint32_t NUM_PEBBLES = 3u;
		const uint32_t NUM_GRAVEL  = 6u;
		const uint32_t seed0 = spec->seed_salt;

		(void)clutter_builder_reserve(&cb, 224u, 304u);
		for (i = 0u; i < NUM_SHELLS; i++)
		{
			uint32_t hs = terrain_hash_u32(seed0 ^ (i * 0x85ebca6bu + 0x1234u));
			float r0 = (float)(hs & 0xFFFFu) * (1.0f / 65535.0f);
			float r1 = (float)((hs >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
			float r = R * 0.78f * sqrtf(((float)i + 0.28f + 0.44f * r0) / (float)NUM_SHELLS);
			float th = (float)i * 2.39996323f + r1 * 1.10f;
			float origin[3] = { cosf(th) * r, sinf(th) * r, 0.0f };
			/* Shells a player on foot can see: about the cobbles' size */
			float rad = (0.0260f + 0.0200f * r0) * spec->height_scale;
			(void)clutter_emit_scallop_shell(&cb, origin, up_z, rad, r1 * (2.0f * (float)M_PI), hs);
		}
		for (i = 0u; i < NUM_PEBBLES; i++)
		{
			uint32_t hs = terrain_hash_u32(seed0 ^ 0x55aa55aau ^ (i * 0x9e3779b1u));
			float r0 = (float)(hs & 0xFFFFu) * (1.0f / 65535.0f);
			float r1 = (float)((hs >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
			uint32_t hs2 = terrain_hash_u32(hs ^ 0x27d4eb2du);
			float r2 = (float)(hs2 & 0xFFFFu) * (1.0f / 65535.0f);
			float r = R * 0.88f * sqrtf(((float)i + 0.22f + 0.56f * r0) / (float)NUM_PEBBLES);
			float th = (float)i * 2.39996323f + r1 * 1.05f + 0.9f;
			float origin[3] = { cosf(th) * r, sinf(th) * r, 0.0f };
			float rad = (0.0075f + 0.0150f * (r0 * r0)) * spec->height_scale;
			float tint[3];
			clutter_coastal_stone_tint(hs2, tint);
			/* At the waterline: the sea-worn copies */
			if (!clutter_emit_scan_stone(&cb, origin, up_z, rad, r2 * (2.0f * (float)M_PI), tint, hs, 1,
					XGPU_TERRAIN_CLUTTER_MAT_PEBBLE))
				(void)clutter_emit_coastal_pebble(&cb, origin, up_z, rad, 0.60f + 0.36f * r1,
					0.46f + 0.22f * r2, r2 * (2.0f * (float)M_PI), tint, hs, 6, XGPU_TERRAIN_CLUTTER_MAT_PEBBLE);
		}
		for (i = 0u; i < NUM_GRAVEL; i++)
		{
			uint32_t hs = terrain_hash_u32(seed0 ^ 0x778899aau ^ (i * 0x27d4eb2du));
			float r0 = (float)(hs & 0xFFFFu) * (1.0f / 65535.0f);
			float r1 = (float)((hs >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
			float r = R * 0.96f * sqrtf(((float)i + 0.18f + 0.64f * r0) / (float)NUM_GRAVEL);
			float th = (float)i * 2.39996323f + r1 * 1.20f + 1.8f;
			float origin[3] = { cosf(th) * r, sinf(th) * r, 0.0f };
			float rad = 0.0038f + 0.0028f * r0;
			float tint[3];
			clutter_coastal_stone_tint(hs, tint);
			(void)clutter_emit_gravel_chip(&cb, origin, up_z, rad, 0.62f + 0.34f * r1,
				0.48f + 0.20f * r0, r1 * (2.0f * (float)M_PI), tint, 0.0f, hs, XGPU_TERRAIN_CLUTTER_MAT_PEBBLE);
		}
		break;
	}

	case CLUTTER_ARCH_SNOW_CRUST_RIDGE:
	{
		/* Sculpted wind-carved sastrugi snow-crust ridges (0.15..0.35 wu long, unmistakable 1..35m relief!) */
		const float R = spec->radius;
		const uint32_t NUM_RIDGES = 3u;
		const uint32_t NUM_FLAKES = 5u;
		const uint32_t seed0 = spec->seed_salt;

		(void)clutter_builder_reserve(&cb, 96u, 96u);
		for (i = 0u; i < NUM_RIDGES; i++)
		{
			uint32_t hs = terrain_hash_u32(seed0 ^ (i * 0x85ebca6bu + 0x7331u));
			float r0 = (float)(hs & 0xFFFFu) * (1.0f / 65535.0f);
			float r1 = (float)((hs >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
			uint32_t hs2 = terrain_hash_u32(hs ^ 0xc2b2ae35u);
			float r2 = (float)(hs2 & 0xFFFFu) * (1.0f / 65535.0f);
			float r = R * 0.62f * sqrtf(((float)i + 0.22f + 0.52f * r0) / (float)NUM_RIDGES);
			float th = (float)i * 2.39996323f + (r1 - 0.5f) * 0.70f;
			float origin[3] = { cosf(th) * r, sinf(th) * r, -0.0060f };
			float len = (0.175f + 0.165f * r0) * spec->height_scale;
			float wid = (0.072f + 0.068f * r1) * spec->height_scale;
			float h = (0.032f + 0.038f * r2) * spec->height_scale;
			/* Coherent wind alignment (±12 deg jitter) so sastrugi ridges read as wind-carved */
			float yaw = (r2 - 0.5f) * 0.42f;
			(void)clutter_emit_snow_crust_ridge(&cb, origin, up_z, len, wid, h, yaw, hs);
		}
		for (i = 0u; i < NUM_FLAKES; i++)
		{
			uint32_t hs = terrain_hash_u32(seed0 ^ 0x44556677u ^ (i * 0x27d4eb2du));
			float r0 = (float)(hs & 0xFFFFu) * (1.0f / 65535.0f);
			float r1 = (float)((hs >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
			float r = R * 0.88f * sqrtf(((float)i + 0.25f + 0.50f * r0) / (float)NUM_FLAKES);
			float th = (float)i * 2.39996323f + r1 * 0.9f;
			float origin[3] = { cosf(th) * r, sinf(th) * r, -0.0050f };
			float tint[3] = { 0.76f, 0.82f, 0.90f };
			(void)clutter_emit_gravel_chip(&cb, origin, up_z, 0.026f + 0.026f * r0,
				0.52f + 0.30f * r1, 0.30f + 0.20f * r0, (r1 - 0.5f) * 0.65f, tint, 0.5f, hs,
				XGPU_TERRAIN_CLUTTER_MAT_PEBBLE);
		}
		break;
	}

	case CLUTTER_ARCH_GLACIAL_ICE_SHARD:
	{
		/* Sharp crystalline faceted blue-white glacial ice spires + crystal splinters */
		const float R = spec->radius;
		const uint32_t NUM_SHARDS = 4u;
		const uint32_t NUM_CHUNKS = 6u;
		const uint32_t seed0 = spec->seed_salt;
		static const float ice_base[3] = { 0.36f, 0.62f, 0.86f };
		static const float ice_tip[3]  = { 0.86f, 0.94f, 0.98f };

		(void)clutter_builder_reserve(&cb, 160u, 180u);
		for (i = 0u; i < NUM_SHARDS; i++)
		{
			uint32_t hs = terrain_hash_u32(seed0 ^ (i * 0x85ebca6bu + 0x99887766u));
			float r0 = (float)(hs & 0xFFFFu) * (1.0f / 65535.0f);
			float r1 = (float)((hs >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
			uint32_t hs2 = terrain_hash_u32(hs ^ 0xc2b2ae35u);
			float r2 = (float)(hs2 & 0xFFFFu) * (1.0f / 65535.0f);
			float r3 = (float)((hs2 >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
			/* Hero spire near center, flanking crystal splinters orbiting closely */
			float r = (i == 0u) ? (R * 0.14f * r0) : (R * (0.28f + 0.44f * sqrtf((float)i / (float)NUM_SHARDS)));
			float th = (float)i * 2.39996323f + r1 * 0.85f;
			float origin[3] = { cosf(th) * r, sinf(th) * r, -0.0080f };
			float rad = ((i == 0u) ? (0.048f + 0.032f * r0) : (0.024f + 0.026f * r0)) * spec->height_scale;
			float h = ((i == 0u) ? (0.110f + 0.080f * r2) : (0.055f + 0.055f * r2)) * spec->height_scale;
			float tilt = 0.24f + 0.36f * r3;
			(void)clutter_emit_faceted_shard(&cb, origin, up_z, rad, h, 0.56f + 0.34f * r1,
				tilt, r3 * (2.0f * (float)M_PI), ice_base, ice_tip, hs, (i == 0u) ? 5 : 4,
				XGPU_TERRAIN_CLUTTER_MAT_SHELL);
		}
		for (i = 0u; i < NUM_CHUNKS; i++)
		{
			uint32_t hs = terrain_hash_u32(seed0 ^ 0x55aa55aau ^ (i * 0x27d4eb2du));
			float r0 = (float)(hs & 0xFFFFu) * (1.0f / 65535.0f);
			float r1 = (float)((hs >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
			float r = R * 0.88f * sqrtf(((float)i + 0.25f + 0.50f * r0) / (float)NUM_CHUNKS);
			float th = (float)i * 2.39996323f + r1 * 0.9f;
			float origin[3] = { cosf(th) * r, sinf(th) * r, -0.0055f };
			float tint[3] = { 0.54f + 0.18f * r1, 0.74f + 0.14f * r1, 0.88f + 0.08f * r1 };
			(void)clutter_emit_scree_medium(&cb, origin, up_z, 0.022f + 0.024f * r0,
				0.54f + 0.38f * r0, 0.52f + 0.36f * r1, r1 * (2.0f * (float)M_PI),
				tint, 0.80f, hs, XGPU_TERRAIN_CLUTTER_MAT_SHELL);
		}
		break;
	}

	case CLUTTER_ARCH_FROST_SLATE_SCREE:
	{
		/* Low, rounded frost-dusted dark alpine cobbles nestled tightly at boulder collars only
		 * (ZERO spiky origami shards or pyramids!). */
		const float R = spec->radius;
		const uint32_t NUM_COBBLES = 4u;
		const uint32_t NUM_PEBBLES = 6u;
		const uint32_t seed0 = spec->seed_salt;

		(void)clutter_builder_reserve(&cb, 180u, 180u);
		for (i = 0u; i < NUM_COBBLES; i++)
		{
			uint32_t hs = terrain_hash_u32(seed0 ^ (i * 0x85ebca6bu + 0x11111111u));
			float r0 = (float)(hs & 0xFFFFu) * (1.0f / 65535.0f);
			float r1 = (float)((hs >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
			uint32_t hs2 = terrain_hash_u32(hs ^ 0xc2b2ae35u);
			float r2 = (float)(hs2 & 0xFFFFu) * (1.0f / 65535.0f);
			float r = R * 0.70f * sqrtf(((float)i + 0.25f + 0.50f * r0) / (float)NUM_COBBLES);
			float th = (float)i * 2.39996323f + r1 * 0.8f;
			float origin[3] = { cosf(th) * r, sinf(th) * r, -0.0085f };
			float rad = (0.026f + 0.028f * r0) * spec->height_scale;
			float l = 0.10f + 0.08f * r2;
			float tint[3] = { l, l * 1.08f, l * 1.22f };
			(void)clutter_emit_weathered_stone(&cb, origin, up_z, rad, 0.68f + 0.30f * r1,
				0.24f + 0.14f * r2, r2 * (2.0f * (float)M_PI), tint, spec->aridity, hs, 6,
				XGPU_TERRAIN_CLUTTER_MAT_SCREE);
		}
		for (i = 0u; i < NUM_PEBBLES; i++)
		{
			uint32_t hs = terrain_hash_u32(seed0 ^ 0x44556677u ^ (i * 0x85ebca6bu));
			float r0 = (float)(hs & 0xFFFFu) * (1.0f / 65535.0f);
			float r1 = (float)((hs >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
			float r = R * 0.88f * sqrtf(((float)i + 0.20f + 0.60f * r0) / (float)NUM_PEBBLES);
			float th = (float)i * 2.39996323f + r1 * 0.8f;
			float origin[3] = { cosf(th) * r, sinf(th) * r, -0.0065f };
			float l = 0.11f + 0.09f * r1;
			float tint[3] = { l, l * 1.08f, l * 1.24f };
			(void)clutter_emit_weathered_stone(&cb, origin, up_z, (0.015f + 0.016f * r0) * spec->height_scale,
				0.64f + 0.32f * r1, 0.22f + 0.14f * r0, r1 * (2.0f * (float)M_PI), tint, spec->aridity, hs, 5,
				XGPU_TERRAIN_CLUTTER_MAT_SCREE);
		}
		break;
	}

	case CLUTTER_ARCH_BASALT_SHARD:
	{
		/* Jagged fractured angular dark basalt spires + glassy obsidian splinters + volcanic scree */
		const float R = spec->radius;
		const int is_talus = (spec->variant >= 4u);
		const uint32_t NUM_SHARDS = is_talus ? 5u : 4u;
		const uint32_t NUM_SCREE = 8u;
		const uint32_t NUM_CINDER = 10u;
		const uint32_t seed0 = spec->seed_salt;
		static const float basalt_base[3] = { 0.048f, 0.046f, 0.050f };
		static const float basalt_tip[3]  = { 0.120f, 0.115f, 0.125f };
		static const float obsid_base[3]  = { 0.032f, 0.030f, 0.038f };
		static const float obsid_tip[3]   = { 0.095f, 0.090f, 0.115f };

		(void)clutter_builder_reserve(&cb, 220u, 240u);
		for (i = 0u; i < NUM_SHARDS; i++)
		{
			uint32_t hs = terrain_hash_u32(seed0 ^ (i * 0x85ebca6bu + 0x55443322u));
			float r0 = (float)(hs & 0xFFFFu) * (1.0f / 65535.0f);
			float r1 = (float)((hs >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
			uint32_t hs2 = terrain_hash_u32(hs ^ 0xc2b2ae35u);
			float r2 = (float)(hs2 & 0xFFFFu) * (1.0f / 65535.0f);
			float r3 = (float)((hs2 >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
			float r = R * 0.74f * sqrtf(((float)i + 0.22f + 0.56f * r0) / (float)NUM_SHARDS);
			float th = (float)i * 2.39996323f + r1 * 0.85f;
			float origin[3] = { cosf(th) * r, sinf(th) * r, -0.0080f };
			int is_obsidian = (!is_talus && r2 < spec->aridity);
			float rad = (is_talus ? 0.046f : 0.036f) + 0.044f * r0;
			float h = rad * (is_obsidian ? (1.45f + 0.80f * r3) : (0.85f + 0.65f * r3));
			(void)clutter_emit_faceted_shard(&cb, origin, up_z, rad * spec->height_scale, h * spec->height_scale,
				0.50f + 0.36f * r1, 0.26f + 0.34f * r3, r3 * (2.0f * (float)M_PI),
				is_obsidian ? obsid_base : basalt_base,
				is_obsidian ? obsid_tip : basalt_tip,
				hs, is_obsidian ? 4 : 5,
				is_obsidian ? XGPU_TERRAIN_CLUTTER_MAT_SHELL : XGPU_TERRAIN_CLUTTER_MAT_SCREE);
		}
		for (i = 0u; i < NUM_SCREE; i++)
		{
			uint32_t hs = terrain_hash_u32(seed0 ^ 0x44556677u ^ (i * 0x85ebca6bu));
			float r0 = (float)(hs & 0xFFFFu) * (1.0f / 65535.0f);
			float r1 = (float)((hs >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
			float r = R * 0.88f * sqrtf(((float)i + 0.20f + 0.60f * r0) / (float)NUM_SCREE);
			float th = (float)i * 2.39996323f + r1 * 0.8f;
			float origin[3] = { cosf(th) * r, sinf(th) * r, -0.0060f };
			float l = 0.075f + 0.065f * r1;
			float tint[3] = { l * 1.04f, l, l * 1.02f };
			(void)clutter_emit_scree_medium(&cb, origin, up_z, (0.022f + 0.026f * r0) * spec->height_scale,
				0.50f + 0.44f * r1, 0.46f + 0.36f * r0, r1 * (2.0f * (float)M_PI),
				tint, 1.0f, hs, XGPU_TERRAIN_CLUTTER_MAT_SCREE);
		}
		for (i = 0u; i < NUM_CINDER; i++)
		{
			uint32_t hs = terrain_hash_u32(seed0 ^ 0x8899aabbu ^ (i * 0x27d4eb2du));
			float r0 = (float)(hs & 0xFFFFu) * (1.0f / 65535.0f);
			float r1 = (float)((hs >> 16) & 0xFFFFu) * (1.0f / 65535.0f);
			float r = R * 0.92f * sqrtf(((float)i + 0.20f + 0.60f * r0) / (float)NUM_CINDER);
			float th = (float)i * 2.39996323f + r1 * 0.9f;
			float origin[3] = { cosf(th) * r, sinf(th) * r, -0.0045f };
			float l = 0.070f + 0.060f * r1;
			float tint[3] = { l * 1.04f, l, l * 1.02f };
			(void)clutter_emit_gravel_chip(&cb, origin, up_z, 0.011f + 0.014f * r0,
				0.52f + 0.44f * r1, 0.48f + 0.36f * r0, r1 * (2.0f * (float)M_PI),
				tint, 1.0f, hs, XGPU_TERRAIN_CLUTTER_MAT_PEBBLE);
		}
		break;
	}

	default:
		return 1;
	}

	return clutter_finalize_proto(&cb, dst);
}

int xgpu_terrain_build_prototypes(uint32_t biome,
	struct xgpu_terrain_clutter_chunk_mesh out_protos[XGPU_TERRAIN_CLUTTER_PROTO_COUNT])
{
	const struct terrain_biome_clutter_spec *bspec = terrain_biome_clutter_spec_get(biome);
	uint32_t p;

	if (!out_protos)
		return 0;
	memset(out_protos, 0, sizeof(*out_protos) * XGPU_TERRAIN_CLUTTER_PROTO_COUNT);

	for (p = 0u; p < XGPU_TERRAIN_CLUTTER_PROTO_COUNT; p++)
	{
		if (!clutter_build_proto_from_spec(biome, &bspec->protos[p], &out_protos[p]))
		{
			xgpu_terrain_prototypes_free(out_protos);
			return 0;
		}
	}
	return 1;
}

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

/* ---------- Shared spatial ground grid & two-zone instanced clutter scatterer
 *            (compiled in both host and XGPU_TERRAIN_STANDALONE builds) */

#define TERRAIN_MAX_BASE_TEX 16u
/* Zero-collision toroidal world-cell caches (diameter 40 wu / 0.32 = 125 <= 128 grass cells;
 * diameter 27 wu / 0.54 = 50 <= 64 stone cells). On a 1.60 wu Warthog anchor shift, ~90% of
 * world-locked cells hit directly in O(1) without repeating ground/noise/trig evaluation! */
#define TERRAIN_GRASS_CACHE_DIM  128u
#define TERRAIN_GRASS_CACHE_MASK (TERRAIN_GRASS_CACHE_DIM - 1u)
#define TERRAIN_GRASS_CACHE_SIZE (TERRAIN_GRASS_CACHE_DIM * TERRAIN_GRASS_CACHE_DIM)
#define TERRAIN_STONE_CACHE_DIM  64u
#define TERRAIN_STONE_CACHE_MASK (TERRAIN_STONE_CACHE_DIM - 1u)
#define TERRAIN_STONE_CACHE_SIZE (TERRAIN_STONE_CACHE_DIM * TERRAIN_STONE_CACHE_DIM)

struct terrain_cell_cache_tag
{
	int32_t gx, gy;
	uint32_t gen;
	uint8_t occupied;
	uint8_t pad[3];
};

#define TERRAIN_PVS_MASK_WORDS 16u

struct terrain_ground_tri
{
	float p0[3];
	float dz1, dz2;
	float uv0[2];
	float du1, du2, dv1, dv2;
	float fn[3];
	float e1x_inv, e1y_inv, e2x_inv, e2y_inv;
	float x0, x1, y0, y1;
	uint16_t mat;
	uint16_t cluster;
	uint8_t is_grass_name;
	uint8_t has_overhang;
	uint8_t shade_canopy; /* 0..255: load-time BSP horizon obstruction + cliff/boulder skirt shade */
	uint8_t pad_eco;
};

struct terrain_base_tex_entry
{
	uint16_t mat;
	uint8_t has_blend_a;
	uint8_t valid;
	uint32_t width;
	uint32_t height;
	float grass_coverage;
	uint8_t *rgba;
};

struct terrain_grid_state
{
	struct terrain_ground_tri *ground_tris;
	uint32_t ground_tri_count;
	float grid_min_x, grid_min_y, grid_cell_sz, grid_inv_cell_sz;
	uint32_t grid_w, grid_h;
	uint32_t grid_total_refs;
	uint32_t *grid_offsets;
	uint32_t *grid_tri_ids;
	struct terrain_cell_cache_tag *grass_cache_tags;
	struct xgpu_terrain_clutter_instance *grass_cache_insts;
	struct terrain_cell_cache_tag *stone_cache_tags;
	struct xgpu_terrain_clutter_instance *stone_cache_insts;
	uint32_t cell_cache_gen;
	struct xgpu_scenery_rock_footprint rocks[XGPU_TERRAIN_MAX_ROCKS];
	uint32_t rock_count;
	struct terrain_base_tex_entry base_tex[TERRAIN_MAX_BASE_TEX];
	uint32_t base_tex_count;
	int8_t mat_to_base_tex[4096];
	uint8_t mat_used_ground[4096];
	uint32_t ground_cluster_mask[TERRAIN_PVS_MASK_WORDS];
	int has_ground_clusters;
	int has_untagged_ground;
	int has_water_z;
	float water_z;
	uint32_t biome;
};

static void terrain_grid_invalidate_cache(struct terrain_grid_state *gs)
{
	gs->cell_cache_gen++;
	if (gs->cell_cache_gen == 0u)
	{
		gs->cell_cache_gen = 1u;
		if (gs->grass_cache_tags)
			memset(gs->grass_cache_tags, 0, TERRAIN_GRASS_CACHE_SIZE * sizeof(*gs->grass_cache_tags));
		if (gs->stone_cache_tags)
			memset(gs->stone_cache_tags, 0, TERRAIN_STONE_CACHE_SIZE * sizeof(*gs->stone_cache_tags));
	}
}

static void terrain_grid_free_geom(struct terrain_grid_state *gs)
{
	free(gs->ground_tris);
	free(gs->grid_offsets);
	free(gs->grid_tri_ids);
	free(gs->grass_cache_tags);
	free(gs->grass_cache_insts);
	free(gs->stone_cache_tags);
	free(gs->stone_cache_insts);
	gs->ground_tris = NULL;
	gs->grid_offsets = NULL;
	gs->grid_tri_ids = NULL;
	gs->grass_cache_tags = NULL;
	gs->grass_cache_insts = NULL;
	gs->stone_cache_tags = NULL;
	gs->stone_cache_insts = NULL;
	gs->cell_cache_gen = 0u;
	gs->ground_tri_count = 0u;
	gs->grid_w = 0u;
	gs->grid_h = 0u;
	gs->grid_total_refs = 0u;
	gs->rock_count = 0u;
	memset(gs->mat_used_ground, 0, sizeof(gs->mat_used_ground));
	memset(gs->ground_cluster_mask, 0, sizeof(gs->ground_cluster_mask));
	gs->has_ground_clusters = 0;
	gs->has_untagged_ground = 0;
	gs->has_water_z = 0;
	gs->water_z = 0.0f;
}

static void terrain_grid_free(struct terrain_grid_state *gs)
{
	uint32_t i;

	terrain_grid_free_geom(gs);
	for (i = 0u; i < TERRAIN_MAX_BASE_TEX; i++)
	{
		free(gs->base_tex[i].rgba);
		gs->base_tex[i].rgba = NULL;
		gs->base_tex[i].valid = 0u;
	}
	gs->base_tex_count = 0u;
	memset(gs->mat_to_base_tex, -1, sizeof(gs->mat_to_base_tex));
}

/* Build 2D uniform CSR spatial index over displaced walkable ground triangles (runs once per BSP). */
static void terrain_grid_build(struct terrain_grid_state *gs, const struct xgpu_terrain_mesh_output *bsp,
	const char *const *mat_names, uint32_t biome,
	const struct xgpu_scenery_rock_footprint *rocks, uint32_t rock_count)
{
	uint32_t t, count = 0u, cell_total, total_refs = 0u, c;
	float min_x = FLT_MAX, min_y = FLT_MAX, max_x = -FLT_MAX, max_y = -FLT_MAX;
	float max_ground_z = -FLT_MAX;
	float cell_sz = XGPU_TERRAIN_CLUTTER_GRID_CELL;
	uint32_t gw, gh;
	uint32_t *write_pos = NULL;
	int8_t mat_is_grass[4096];

	terrain_grid_free_geom(gs);
	gs->biome = biome;
	if (!bsp || !bsp->tri_is_ground || !bsp->tri_count)
		return;
	memset(mat_is_grass, -1, sizeof(mat_is_grass));

	/* Pass 1: count walkable clutter-eligible triangles (slope <= ~56 deg for rolling hills) and measure XY bounds */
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
		if (!(flen > 1.0e-8f) || fabsf(fz) < 0.55f * flen || fabsf(det) < 1.0e-8f)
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
				if (pts[k][2] > max_ground_z) max_ground_z = pts[k][2];
			}
		}
		count++;
	}
	if (!count || !(max_x > min_x) || !(max_y > min_y))
		return;

	gs->ground_tris = (struct terrain_ground_tri *)malloc((size_t)count * sizeof(*gs->ground_tris));
	if (!gs->ground_tris)
		return;

	/* Populate ground triangles (with CW-corrected upward face normals fn[2] > 0) */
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
			if (!(flen > 1.0e-8f) || fabsf(fz) < 0.55f * flen || fabsf(det) < 1.0e-8f)
				continue;
			if (fz < 0.0f) { fx = -fx; fy = -fy; fz = -fz; }

			{
				float inv_det = 1.0f / det;
				float u0 = bsp->attrs[i0].uv[0], v0 = bsp->attrs[i0].uv[1];

				gt = &gs->ground_tris[wi++];
				gt->p0[0] = p0[0]; gt->p0[1] = p0[1]; gt->p0[2] = p0[2];
				gt->dz1 = p1[2] - p0[2];
				gt->dz2 = p2[2] - p0[2];
				gt->uv0[0] = u0; gt->uv0[1] = v0;
				gt->du1 = bsp->attrs[i1].uv[0] - u0;
				gt->dv1 = bsp->attrs[i1].uv[1] - v0;
				gt->du2 = bsp->attrs[i2].uv[0] - u0;
				gt->dv2 = bsp->attrs[i2].uv[1] - v0;
				gt->fn[0] = fx / flen; gt->fn[1] = fy / flen; gt->fn[2] = fz / flen;
				gt->e1x_inv = e1x * inv_det;
				gt->e1y_inv = e1y * inv_det;
				gt->e2x_inv = e2x * inv_det;
				gt->e2y_inv = e2y * inv_det;
				gt->x0 = fminf(p0[0], fminf(p1[0], p2[0]));
				gt->x1 = fmaxf(p0[0], fmaxf(p1[0], p2[0]));
				gt->y0 = fminf(p0[1], fminf(p1[1], p2[1]));
				gt->y1 = fmaxf(p0[1], fmaxf(p1[1], p2[1]));
				mat = bsp->tri_materials[t];
				gt->mat = mat;
				gt->cluster = bsp->tri_clusters ? bsp->tri_clusters[t] : 0xFFFFu;
				if (gt->cluster < TERRAIN_PVS_MASK_WORDS * 32u)
				{
					gs->ground_cluster_mask[gt->cluster >> 5u] |= (1u << (gt->cluster & 31u));
					gs->has_ground_clusters = 1;
				}
				else
				{
					gs->has_untagged_ground = 1;
				}
				if (mat < 4096u)
				{
					if (mat_is_grass[mat] < 0)
					{
						mat_is_grass[mat] = (mat_names && mat_names[mat] &&
							(clutter_shader_has_word(mat_names[mat], "grass") ||
							 clutter_shader_has_word(mat_names[mat], "moss"))) ? 1 : 0;
					}
					gt->is_grass_name = (uint8_t)mat_is_grass[mat];
					gs->mat_used_ground[mat] = 1u;
				}
				else
				{
					gt->is_grass_name = 0u;
				}
				gt->has_overhang = 0u;
				gt->shade_canopy = 0u;
				gt->pad_eco = 0u;
			}
		}
		gs->ground_tri_count = wi;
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

	gs->grid_offsets = (uint32_t *)calloc((size_t)cell_total + 1u, sizeof(uint32_t));
	write_pos = (uint32_t *)calloc((size_t)cell_total, sizeof(uint32_t));
	if (!gs->grid_offsets || !write_pos)
	{
		free(write_pos);
		terrain_grid_free(gs);
		return;
	}

	for (t = 0u; t < gs->ground_tri_count; t++)
	{
		const struct terrain_ground_tri *gt = &gs->ground_tris[t];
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
				gs->grid_offsets[(uint32_t)cy * gw + (uint32_t)cx + 1u]++;
	}
	for (c = 0u; c < cell_total; c++)
	{
		total_refs += gs->grid_offsets[c + 1u];
		gs->grid_offsets[c + 1u] = total_refs;
		write_pos[c] = gs->grid_offsets[c];
	}
	gs->grid_tri_ids = (uint32_t *)malloc((size_t)(total_refs ? total_refs : 1u) * sizeof(uint32_t));
	if (!gs->grid_tri_ids)
	{
		free(write_pos);
		terrain_grid_free(gs);
		return;
	}
	for (t = 0u; t < gs->ground_tri_count; t++)
	{
		const struct terrain_ground_tri *gt = &gs->ground_tris[t];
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
				gs->grid_tri_ids[write_pos[ci]++] = t;
			}
	}
	free(write_pos);

	/* Wave 57A: Load-Time Ecological & Geometric Field (< 3 ms once per BSP, 0.00 ms per frame).
	 * Builds a 2D cliff/wall/boulder elevation grid over the ground spatial cells, then evaluates
	 * 8-direction horizon obstruction + immediate cliff/boulder skirt proximity + steep bank shade
	 * per ground triangle, packing shade_canopy [0..255] into terrain_ground_tri with zero bloat. */
	{
		float *cell_wall_z = (float *)malloc((size_t)cell_total * sizeof(float));
		uint8_t *cell_steep = (uint8_t *)calloc((size_t)cell_total, 1u);

		if (cell_wall_z && cell_steep)
		{
			uint32_t wall_tri_limit = (bsp->opaque_count > 0u && bsp->opaque_count <= bsp->tri_count)
				? bsp->opaque_count : bsp->tri_count;
			float inv_cell = 1.0f / cell_sz;
			int8_t mat_is_sky[4096];
			uint32_t r;

			memset(mat_is_sky, -1, sizeof(mat_is_sky));
			for (c = 0u; c < cell_total; c++)
				cell_wall_z[c] = -FLT_MAX;

			for (t = 0u; t < wall_tri_limit; t++)
			{
				uint16_t tm = bsp->tri_materials ? bsp->tri_materials[t] : 0u;
				uint32_t i0, i1, i2;
				const float *p0, *p1, *p2;
				float tx0, tx1, ty0, ty1, tz_min, tz_max;
				int is_wall = !bsp->tri_is_ground[t];

				if (tm < 4096u)
				{
					if (mat_is_sky[tm] < 0)
						mat_is_sky[tm] = (mat_names && mat_names[tm] &&
							clutter_shader_has_word(mat_names[tm], "sky")) ? 1 : 0;
					if (mat_is_sky[tm])
						continue;
				}
				i0 = bsp->indices[t * 3u + 0u];
				i1 = bsp->indices[t * 3u + 1u];
				i2 = bsp->indices[t * 3u + 2u];
				if (i0 >= bsp->vertex_count || i1 >= bsp->vertex_count || i2 >= bsp->vertex_count)
					continue;
				p0 = &bsp->positions[i0 * 3u];
				p1 = &bsp->positions[i1 * 3u];
				p2 = &bsp->positions[i2 * 3u];

				if (!is_wall)
				{
					float e1x = p1[0] - p0[0], e1y = p1[1] - p0[1], e1z = p1[2] - p0[2];
					float e2x = p2[0] - p0[0], e2y = p2[1] - p0[1], e2z = p2[2] - p0[2];
					float fx = e1y * e2z - e1z * e2y;
					float fy = e1z * e2x - e1x * e2z;
					float fz = e1x * e2y - e1y * e2x;
					float flen = sqrtf(fx * fx + fy * fy + fz * fz);
					if (!(flen > 1.0e-8f) || fabsf(fz) >= 0.65f * flen)
						continue;
				}

				tx0 = fminf(p0[0], fminf(p1[0], p2[0]));
				tx1 = fmaxf(p0[0], fmaxf(p1[0], p2[0]));
				ty0 = fminf(p0[1], fminf(p1[1], p2[1]));
				ty1 = fmaxf(p0[1], fmaxf(p1[1], p2[1]));
				tz_min = fminf(p0[2], fminf(p1[2], p2[2]));
				tz_max = fmaxf(p0[2], fmaxf(p1[2], p2[2]));

				/* Skip giant skybox caps / high ceiling planes unrelated to local cliff occlusion */
				if (tx1 - tx0 > 48.0f || ty1 - ty0 > 48.0f || tz_min > max_ground_z + 18.0f)
					continue;
				if (tx1 < min_x || tx0 > max_x || ty1 < min_y || ty0 > max_y)
					continue;

				{
					int32_t cx0 = (int32_t)floorf((tx0 - min_x) * inv_cell);
					int32_t cx1 = (int32_t)floorf((tx1 - min_x) * inv_cell);
					int32_t cy0 = (int32_t)floorf((ty0 - min_y) * inv_cell);
					int32_t cy1 = (int32_t)floorf((ty1 - min_y) * inv_cell);

					if (cx0 < 0) cx0 = 0;
					if (cy0 < 0) cy0 = 0;
					if (cx1 >= (int32_t)gw) cx1 = (int32_t)gw - 1;
					if (cy1 >= (int32_t)gh) cy1 = (int32_t)gh - 1;

					if ((cx1 - cx0) <= 16 && (cy1 - cy0) <= 16)
					{
						int32_t cx, cy;
						for (cy = cy0; cy <= cy1; cy++)
						{
							for (cx = cx0; cx <= cx1; cx++)
							{
								uint32_t ci = (uint32_t)cy * gw + (uint32_t)cx;
								if (tz_max > cell_wall_z[ci])
									cell_wall_z[ci] = tz_max;
								cell_steep[ci] = 1u;
							}
						}
					}
					else
					{
						float samples[7][2];
						int si;
						samples[0][0] = p0[0]; samples[0][1] = p0[1];
						samples[1][0] = p1[0]; samples[1][1] = p1[1];
						samples[2][0] = p2[0]; samples[2][1] = p2[1];
						samples[3][0] = 0.5f * (p0[0] + p1[0]); samples[3][1] = 0.5f * (p0[1] + p1[1]);
						samples[4][0] = 0.5f * (p1[0] + p2[0]); samples[4][1] = 0.5f * (p1[1] + p2[1]);
						samples[5][0] = 0.5f * (p2[0] + p0[0]); samples[5][1] = 0.5f * (p2[1] + p0[1]);
						samples[6][0] = (p0[0] + p1[0] + p2[0]) * (1.0f / 3.0f);
						samples[6][1] = (p0[1] + p1[1] + p2[1]) * (1.0f / 3.0f);
						for (si = 0; si < 7; si++)
						{
							int32_t sx = (int32_t)floorf((samples[si][0] - min_x) * inv_cell);
							int32_t sy = (int32_t)floorf((samples[si][1] - min_y) * inv_cell);
							if (sx >= 0 && sy >= 0 && sx < (int32_t)gw && sy < (int32_t)gh)
							{
								uint32_t ci = (uint32_t)sy * gw + (uint32_t)sx;
								if (tz_max > cell_wall_z[ci])
									cell_wall_z[ci] = tz_max;
								cell_steep[ci] = 1u;
							}
						}
					}
				}
			}

			/* Stamp grounded boulders/rocks into the ecological shade field as local understory cover */
			if (rocks && rock_count > 0u)
			{
				uint32_t rc = rock_count > XGPU_TERRAIN_MAX_ROCKS ? XGPU_TERRAIN_MAX_ROCKS : rock_count;
				for (r = 0u; r < rc; r++)
				{
					float rad = rocks[r].radius;
					float r_reach = rad + 0.50f;
					float z_top = rocks[r].cz + rad * 1.15f;
					int32_t cx0, cx1, cy0, cy1, cx, cy;

					if (!(rad > 0.10f))
						continue;
					cx0 = (int32_t)floorf((rocks[r].cx - r_reach - min_x) * inv_cell);
					cx1 = (int32_t)floorf((rocks[r].cx + r_reach - min_x) * inv_cell);
					cy0 = (int32_t)floorf((rocks[r].cy - r_reach - min_y) * inv_cell);
					cy1 = (int32_t)floorf((rocks[r].cy + r_reach - min_y) * inv_cell);
					if (cx1 < 0 || cy1 < 0 || cx0 >= (int32_t)gw || cy0 >= (int32_t)gh)
						continue;
					if (cx0 < 0) cx0 = 0;
					if (cy0 < 0) cy0 = 0;
					if (cx1 >= (int32_t)gw) cx1 = (int32_t)gw - 1;
					if (cy1 >= (int32_t)gh) cy1 = (int32_t)gh - 1;
					for (cy = cy0; cy <= cy1; cy++)
					{
						for (cx = cx0; cx <= cx1; cx++)
						{
							uint32_t ci = (uint32_t)cy * gw + (uint32_t)cx;
							if (z_top > cell_wall_z[ci])
								cell_wall_z[ci] = z_top;
							cell_steep[ci] = 1u;
						}
					}
				}
			}

			/* Evaluate per-ground-triangle horizon obstruction + cliff-base proximity + bank shade */
			{
				static const int8_t dirs[8][2] = {
					{  1,  0 }, { -1,  0 }, {  0,  1 }, {  0, -1 },
					{  1,  1 }, { -1,  1 }, {  1, -1 }, { -1, -1 }
				};
				static const int8_t steps[3] = { 1, 2, 4 };

				for (t = 0u; t < gs->ground_tri_count; t++)
				{
					struct terrain_ground_tri *gt = &gs->ground_tris[t];
					float mx = 0.5f * (gt->x0 + gt->x1);
					float my = 0.5f * (gt->y0 + gt->y1);
					float mz = gt->p0[2] + (gt->dz1 + gt->dz2) * (1.0f / 3.0f);
					int32_t cx = (int32_t)floorf((mx - min_x) * inv_cell);
					int32_t cy = (int32_t)floorf((my - min_y) * inv_cell);
					float occ_sum = 0.0f, cliff_hits = 0.0f, self_bonus = 0.0f;
					int d;

					if (cx < 0) cx = 0;
					if (cy < 0) cy = 0;
					if (cx >= (int32_t)gw) cx = (int32_t)gw - 1;
					if (cy >= (int32_t)gh) cy = (int32_t)gh - 1;

					{
						uint32_t ci0 = (uint32_t)cy * gw + (uint32_t)cx;
						if (cell_steep[ci0] && cell_wall_z[ci0] > mz + 0.35f)
						{
							cliff_hits += 1.50f;
							self_bonus = 0.30f;
						}
					}

					for (d = 0; d < 8; d++)
					{
						float ray_tan = 0.0f;
						float diag_m = (dirs[d][0] != 0 && dirs[d][1] != 0) ? 1.41421356f : 1.0f;
						int si;

						for (si = 0; si < 3; si++)
						{
							int32_t st = (int32_t)steps[si];
							int32_t nx = cx + (int32_t)dirs[d][0] * st;
							int32_t ny = cy + (int32_t)dirs[d][1] * st;
							float hz;

							if (nx < 0 || ny < 0 || nx >= (int32_t)gw || ny >= (int32_t)gh)
								continue;
							hz = cell_wall_z[(uint32_t)ny * gw + (uint32_t)nx];
							if (hz > mz + 0.30f)
							{
								float d_xy = diag_m * (float)st * cell_sz;
								float tan_e = (hz - mz) / fmaxf(d_xy, 0.50f);
								if (tan_e > ray_tan)
									ray_tan = tan_e;
								if (st <= 2 && cell_steep[(uint32_t)ny * gw + (uint32_t)nx] && hz > mz + 0.35f)
									cliff_hits += (st == 1) ? 1.00f : 0.45f;
							}
						}
						occ_sum += terrain_smoothstep(0.22f, 1.05f, ray_tan);
					}

					{
						float horizon_occ = occ_sum * 0.125f;
						float cliff_prox = terrain_smoothstep(0.0f, 2.20f, cliff_hits);
						float bank_shade = (1.0f - terrain_smoothstep(0.60f, 0.86f, gt->fn[2])) * 0.32f;
						float shade = terrain_clampf(
							horizon_occ * 0.72f + cliff_prox * 0.56f + bank_shade + self_bonus, 0.0f, 1.0f);
						gt->shade_canopy = (uint8_t)lrintf(shade * 255.0f);
					}
				}
			}
		}
		free(cell_wall_z);
		free(cell_steep);
	}

	/* Detect true multi-layer overhangs (e.g. bridges over terrain) once per BSP so 99.9% of
	 * single-sheet terrain triangles enable O(1) last-hit cache + instant early exit. */
	for (c = 0u; c < cell_total; c++)
	{
		uint32_t s = gs->grid_offsets[c];
		uint32_t e = gs->grid_offsets[c + 1u];
		uint32_t n = e - s, i, j;

		if (n <= 1u)
			continue;
		if (n > 24u)
		{
			for (i = s; i < e; i++)
				gs->ground_tris[gs->grid_tri_ids[i]].has_overhang = 1u;
			continue;
		}
		for (i = s; i < e; i++)
		{
			struct terrain_ground_tri *ta = &gs->ground_tris[gs->grid_tri_ids[i]];
			float az0 = ta->p0[2], az1 = az0 + ta->dz1, az2 = az0 + ta->dz2;
			float amin = fminf(az0, fminf(az1, az2));
			float amax = fmaxf(az0, fmaxf(az1, az2));

			for (j = i + 1u; j < e; j++)
			{
				struct terrain_ground_tri *tb = &gs->ground_tris[gs->grid_tri_ids[j]];
				float bz0, bz1, bz2, bmin, bmax;

				if (ta->x0 >= tb->x1 - 1.0e-4f || tb->x0 >= ta->x1 - 1.0e-4f ||
					ta->y0 >= tb->y1 - 1.0e-4f || tb->y0 >= ta->y1 - 1.0e-4f)
					continue;
				bz0 = tb->p0[2]; bz1 = bz0 + tb->dz1; bz2 = bz0 + tb->dz2;
				bmin = fminf(bz0, fminf(bz1, bz2));
				bmax = fmaxf(bz0, fmaxf(bz1, bz2));
				if (bmax > amin + 0.20f)
					ta->has_overhang = 1u;
				if (amax > bmin + 0.20f)
					tb->has_overhang = 1u;
			}
		}
	}

	gs->grid_min_x = min_x;
	gs->grid_min_y = min_y;
	gs->grid_cell_sz = cell_sz;
	gs->grid_inv_cell_sz = 1.0f / cell_sz;
	gs->grid_w = gw;
	gs->grid_h = gh;
	gs->grid_total_refs = total_refs;
	gs->grass_cache_tags = (struct terrain_cell_cache_tag *)calloc(TERRAIN_GRASS_CACHE_SIZE,
		sizeof(*gs->grass_cache_tags));
	gs->grass_cache_insts = (struct xgpu_terrain_clutter_instance *)malloc(TERRAIN_GRASS_CACHE_SIZE *
		sizeof(*gs->grass_cache_insts));
	gs->stone_cache_tags = (struct terrain_cell_cache_tag *)calloc(TERRAIN_STONE_CACHE_SIZE,
		sizeof(*gs->stone_cache_tags));
	gs->stone_cache_insts = (struct xgpu_terrain_clutter_instance *)malloc(TERRAIN_STONE_CACHE_SIZE *
		sizeof(*gs->stone_cache_insts));
	if (!gs->grass_cache_tags || !gs->grass_cache_insts)
	{
		free(gs->grass_cache_tags); free(gs->grass_cache_insts);
		gs->grass_cache_tags = NULL; gs->grass_cache_insts = NULL;
	}
	if (!gs->stone_cache_tags || !gs->stone_cache_insts)
	{
		free(gs->stone_cache_tags); free(gs->stone_cache_insts);
		gs->stone_cache_tags = NULL; gs->stone_cache_insts = NULL;
	}
	gs->cell_cache_gen = 0u;
	terrain_grid_invalidate_cache(gs);
	if (rocks && rock_count > 0u)
	{
		if (rock_count > XGPU_TERRAIN_MAX_ROCKS)
			rock_count = XGPU_TERRAIN_MAX_ROCKS;
		memcpy(gs->rocks, rocks, (size_t)rock_count * sizeof(*rocks));
		gs->rock_count = rock_count;
	}
}

/* Bilinear wrapped sample of a ground shader's stage0 base texture (matches dust/land.py:37). */
static int terrain_grid_sample_base(const struct terrain_grid_state *gs,
	uint16_t mat, uint8_t is_grass_name, float u, float v,
	uint32_t biome, float patch_noise, float out_soil_lin[3], float *out_grass_mask)
{
	int8_t ti = (mat < 4096u) ? gs->mat_to_base_tex[mat] : -1;

	if (ti >= 0 && (uint32_t)ti < gs->base_tex_count && gs->base_tex[ti].valid)
	{
		const struct terrain_base_tex_entry *e = &gs->base_tex[ti];
		int w = (int)e->width, h = (int)e->height;
		float fx = u * (float)w - 0.5f;
		float fy = v * (float)h - 0.5f;
		int ix = terrain_fast_floori(fx), iy = terrain_fast_floori(fy);
		float tx = fx - (float)ix, ty = fy - (float)iy;
		int x0, x1, y0, y1;
		if (((w & (w - 1)) | (h & (h - 1))) == 0)
		{
			int wm = w - 1, hm = h - 1;
			x0 = ix & wm; x1 = (x0 + 1) & wm;
			y0 = iy & hm; y1 = (y0 + 1) & hm;
		}
		else
		{
			x0 = ((ix % w) + w) % w; x1 = (x0 + 1) % w;
			y0 = ((iy % h) + h) % h; y1 = (y0 + 1) % h;
		}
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
		float r_c = terrain_clampf(r, 0.0f, 1.0f);
		float g_c = terrain_clampf(g, 0.0f, 1.0f);
		float b_c = terrain_clampf(b, 0.0f, 1.0f);
		/* Fast gamma 2.2 approximation (max error < 0.006, 20x faster than powf) */
		float r_lin = r_c * r_c * (0.82f + 0.18f * r_c);
		float g_lin = g_c * g_c * (0.82f + 0.18f * g_c);
		float b_lin = b_c * b_c * (0.82f + 0.18f * b_c);

		out_soil_lin[0] = r_lin;
		out_soil_lin[1] = g_lin;
		out_soil_lin[2] = b_lin;
		/* Wave 58: Chrominance-gated worn-path preservation across ALL biomes (bit-identical with
		 * lt2_clutter_scatter.comp & terrain_pbr.glsl). Never lets is_grass_name or inverted c10 alpha
		 * overgrow Bungie's painted brown/tan/ochre/mud Warthog roads & footpaths! */
		if (biome == XGPU_SCENERY_ROCK_SNOW || biome == XGPU_SCENERY_ROCK_VOLCANIC)
		{
			*out_grass_mask = 0.0f;
		}
		else if (biome == XGPU_SCENERY_ROCK_DESERT)
		{
			float max_rb = fmaxf(r_lin, b_lin);
			float g_ratio = g_lin / fmaxf(r_lin, 0.008f);
			float g_ratio_rb = g_lin / fmaxf(max_rb, 0.008f);
			float gdom_desert = terrain_smoothstep(1.02f, 1.18f, g_ratio_rb) *
				terrain_smoothstep(0.004f, 0.025f, g_lin - max_rb);
			if (e->has_blend_a)
			{
				float blend_g = terrain_smoothstep(0.30f, 0.66f, 1.0f - a);
				float chroma_ok = terrain_smoothstep(0.66f, 0.78f, g_ratio) *
					terrain_smoothstep(0.002f, 0.018f, g_lin - b_lin * 1.15f) *
					(1.0f - terrain_smoothstep(0.22f, 0.30f, r_lin));
				*out_grass_mask = terrain_clampf(fmaxf(blend_g * chroma_ok, gdom_desert), 0.0f, 1.0f);
			}
			else
			{
				*out_grass_mask = gdom_desert;
			}
		}
		else if (biome == XGPU_SCENERY_ROCK_BEACH)
		{
			float max_rb = fmaxf(r_lin, b_lin);
			float green_ex = g_lin - max_rb;
			float g_ratio = g_lin / fmaxf(max_rb, 0.008f);
			float chroma_ok = terrain_smoothstep(1.01f, 1.14f, g_ratio) *
				terrain_smoothstep(0.002f, 0.012f, green_ex);
			float gdom = terrain_smoothstep(1.04f, 1.22f, g_ratio) *
				terrain_smoothstep(0.004f, 0.018f, green_ex);
			if (e->has_blend_a)
			{
				float blend_g = terrain_smoothstep(0.22f, 0.62f, 1.0f - a);
				*out_grass_mask = terrain_clampf(fmaxf(blend_g * chroma_ok, gdom), 0.0f, 1.0f);
			}
			else
			{
				*out_grass_mask = gdom;
			}
		}
		else /* BIOME_FOREST (a30, c10, beavercreek, timberland, infinity) */
		{
			float max_rb = fmaxf(r_lin, b_lin);
			float green_ex = g_lin - max_rb;
			float g_ratio = g_lin / fmaxf(max_rb, 0.008f);
			float chroma_ok = terrain_smoothstep(1.00f, 1.12f, g_ratio) *
				terrain_smoothstep(0.001f, 0.010f, green_ex);
			float gdom = terrain_smoothstep(1.03f, 1.18f, g_ratio) *
				terrain_smoothstep(0.003f, 0.016f, green_ex);
			if (e->has_blend_a)
			{
				float blend_g = terrain_smoothstep(0.20f, 0.58f, 1.0f - a);
				*out_grass_mask = terrain_clampf(fmaxf(blend_g * chroma_ok, gdom), 0.0f, 1.0f);
			}
			else
			{
				*out_grass_mask = gdom;
			}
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

static inline int terrain_tri_eval_point(const struct terrain_ground_tri *gt,
	float px, float py, float *out_z, float *out_u, float *out_v)
{
	float rx, ry, bu, bv;

	if (px < gt->x0 || px > gt->x1 || py < gt->y0 || py > gt->y1)
		return 0;
	rx = px - gt->p0[0];
	ry = py - gt->p0[1];
	bu = rx * gt->e2y_inv - ry * gt->e2x_inv;
	if (bu < -1.0e-5f || bu > 1.00001f)
		return 0;
	bv = gt->e1x_inv * ry - gt->e1y_inv * rx;
	if (bv < -1.0e-5f || bu + bv > 1.00001f)
		return 0;
	*out_z = gt->p0[2] + bu * gt->dz1 + bv * gt->dz2;
	*out_u = gt->uv0[0] + bu * gt->du1 + bv * gt->du2;
	*out_v = gt->uv0[1] + bu * gt->dv1 + bv * gt->dv2;
	return 1;
}

/* Cached O(1) ground-height query with last-hit triangle fast path & single-sheet early exit. */
static const struct terrain_ground_tri *terrain_grid_query_point(const struct terrain_grid_state *gs,
	float px, float py, const struct terrain_ground_tri **last_gt,
	float *out_z, float *out_u, float *out_v)
{
	const struct terrain_ground_tri *cached = last_gt ? *last_gt : NULL;
	int32_t cx, cy;
	uint32_t ci, start, end, k;
	const struct terrain_ground_tri *best = NULL;
	float best_z = -FLT_MAX;

	/* Fast path: scanline coherence hits the previous triangle ~70% of the time with ZERO grid lookup */
	if (cached && !cached->has_overhang && terrain_tri_eval_point(cached, px, py, out_z, out_u, out_v))
		return cached;

	if (!gs->ground_tri_count || !gs->grid_offsets || !gs->grid_w || !gs->grid_h)
		return NULL;
	cx = (int32_t)floorf((px - gs->grid_min_x) * gs->grid_inv_cell_sz);
	cy = (int32_t)floorf((py - gs->grid_min_y) * gs->grid_inv_cell_sz);
	if (cx < 0 || cy < 0 || cx >= (int32_t)gs->grid_w || cy >= (int32_t)gs->grid_h)
		return NULL;
	ci = (uint32_t)cy * gs->grid_w + (uint32_t)cx;
	start = gs->grid_offsets[ci];
	end = gs->grid_offsets[ci + 1u];

	for (k = start; k < end; k++)
	{
		const struct terrain_ground_tri *gt = &gs->ground_tris[gs->grid_tri_ids[k]];
		float z, u, v;

		if (gt == cached && !gt->has_overhang)
			continue;
		if (!terrain_tri_eval_point(gt, px, py, &z, &u, &v))
			continue;
		if (!gt->has_overhang)
		{
			*out_z = z;
			*out_u = u;
			*out_v = v;
			if (last_gt)
				*last_gt = gt;
			return gt;
		}
		if (!best || z > best_z)
		{
			best = gt;
			best_z = z;
			*out_z = z;
			*out_u = u;
			*out_v = v;
		}
	}
	if (best && last_gt)
		*last_gt = best;
	return best;
}

/* Pack per-instance linear tint multiplier (rgb in [0..2], 128 = 1.0x neutral) + alpha weight in RGBA8 unorm. */
static inline uint32_t terrain_pack_tint_rgba8(float mr, float mg, float mb, float a)
{
	uint32_t r = (uint32_t)(terrain_clampf(mr * 0.5f, 0.0f, 1.0f) * 255.0f + 0.5f);
	uint32_t g = (uint32_t)(terrain_clampf(mg * 0.5f, 0.0f, 1.0f) * 255.0f + 0.5f);
	uint32_t b = (uint32_t)(terrain_clampf(mb * 0.5f, 0.0f, 1.0f) * 255.0f + 0.5f);
	uint32_t q = (uint32_t)(terrain_clampf(a, 0.0f, 1.0f) * 255.0f + 0.5f);
	uint32_t pk = (r & 0xFFu) | ((g & 0xFFu) << 8) | ((b & 0xFFu) << 16) | ((q & 0xFFu) << 24);
	/* Avoid sentinel values 0x00000000 and 0xFFFFFFFF */
	if (pk == 0u) pk = 0x00808080u;
	if (pk == 0xFFFFFFFFu) pk = 0xFEFFFFFFu;
	return pk;
}

/* Pack underlying terrain linear soil albedo (sqrt-encoded RGB8) + biome context weight A8
 * into instance word 15 for physical root-to-ground albedo/materiality grounding in draw.frag. */
static inline uint32_t terrain_pack_soil_meta(const float soil_lin[3], float ctx_w)
{
	uint32_t r = (uint32_t)(sqrtf(terrain_clampf(soil_lin[0], 0.0f, 1.0f)) * 255.0f + 0.5f);
	uint32_t g = (uint32_t)(sqrtf(terrain_clampf(soil_lin[1], 0.0f, 1.0f)) * 255.0f + 0.5f);
	uint32_t b = (uint32_t)(sqrtf(terrain_clampf(soil_lin[2], 0.0f, 1.0f)) * 255.0f + 0.5f);
	uint32_t a = (uint32_t)(terrain_clampf(ctx_w, 0.0f, 1.0f) * 255.0f + 0.5f);
	uint32_t pk = (r & 0xFFu) | ((g & 0xFFu) << 8) | ((b & 0xFFu) << 16) | ((a & 0xFFu) << 24);
	return pk ? pk : 0x01010101u;
}

static float g_terrain_cos_lut[512];
static float g_terrain_sin_lut[512];
static int g_terrain_lut_ready = 0;

static void terrain_ensure_sincos_lut(void)
{
	uint32_t i;

	if (g_terrain_lut_ready)
		return;
	for (i = 0u; i < 512u; i++)
	{
		float a = (float)i * (2.0f * (float)M_PI / 512.0f);
		g_terrain_cos_lut[i] = cosf(a);
		g_terrain_sin_lut[i] = sinf(a);
	}
	g_terrain_lut_ready = 1;
}

/* Build strict rigid right-handed rotation aligned to CW-corrected surf_n + yaw, scaled by UNIFORM s > 0. */
static void terrain_build_rigid_xform(const float pos[3], const float surf_n[3], float yaw, float scale,
	float out_xform[3][4])
{
	float bz[3], bx[3], by[3];
	float len2 = surf_n[0] * surf_n[0] + surf_n[1] * surf_n[1] + surf_n[2] * surf_n[2];
	uint32_t lut_i = (uint32_t)(yaw * (512.0f / (2.0f * (float)M_PI))) & 511u;
	float ref[3] = { g_terrain_cos_lut[lut_i], g_terrain_sin_lut[lut_i], 0.0f };

	if (fabsf(len2 - 1.0f) < 1.0e-3f)
	{
		bz[0] = surf_n[0];
		bz[1] = surf_n[1];
		bz[2] = surf_n[2];
	}
	else if (len2 > 1.0e-16f)
	{
		float inv_len = 1.0f / sqrtf(len2);
		bz[0] = surf_n[0] * inv_len;
		bz[1] = surf_n[1] * inv_len;
		bz[2] = surf_n[2] * inv_len;
	}
	else
	{
		bz[0] = 0.0f; bz[1] = 0.0f; bz[2] = 1.0f;
	}
	terrain_ortho_tangent(bz, ref, bx);
	/* by = bz x bx guarantees det([bx, by, bz]) == +1 (strictly right-handed, never flips winding) */
	by[0] = bz[1] * bx[2] - bz[2] * bx[1];
	by[1] = bz[2] * bx[0] - bz[0] * bx[2];
	by[2] = bz[0] * bx[1] - bz[1] * bx[0];

	out_xform[0][0] = scale * bx[0]; out_xform[0][1] = scale * by[0]; out_xform[0][2] = scale * bz[0]; out_xform[0][3] = pos[0];
	out_xform[1][0] = scale * bx[1]; out_xform[1][1] = scale * by[1]; out_xform[1][2] = scale * bz[1]; out_xform[1][3] = pos[1];
	out_xform[2][0] = scale * bx[2]; out_xform[2][1] = scale * by[2]; out_xform[2][2] = scale * bz[2]; out_xform[2][3] = pos[2];
}

/* Compute grass per-instance packed_tint from local soil_lin, biome, proto_id & Astra straw_w.
 * packed_tint.rgb multiplies prototype vertex RGB by [0..2]; packed_tint.a carries exact straw_w
 * into terrain_clutter.frag for dry-straw vs live-chlorophyll curing & matte fibrous roughness. */
static uint32_t terrain_compute_grass_tint(const float soil_lin[3], uint32_t biome,
	uint32_t proto_id, float straw_w, float r_pal, float r_luma)
{
	float hue_j = (r_pal - 0.5f) * 0.16f;
	float luma_j = 0.88f + 0.24f * r_luma;
	float mr, mg, mb;

	if (proto_id == 2u && biome == XGPU_SCENERY_ROCK_DESERT)
	{
		/* Prototype 2 already bakes Astra sun-cured golden-straw vertices; modulate gently
		 * around neutral 1.0x so straw stays warm sunlit wheat without double-boosting R. */
		mr = terrain_clampf((0.98f + 0.14f * hue_j) * luma_j, 0.82f, 1.18f);
		mg = terrain_clampf((0.97f + 0.08f * hue_j) * luma_j, 0.80f, 1.15f);
		mb = terrain_clampf((0.95f - 0.10f * hue_j) * luma_j, 0.76f, 1.14f);
	}
	else
	{
		float sr = terrain_clampf(soil_lin[0] / 0.16f, 0.78f, 1.32f);
		float sg = terrain_clampf(soil_lin[1] / 0.20f, 0.82f, 1.32f);
		float sb = terrain_clampf(soil_lin[2] / 0.08f, 0.75f, 1.28f);
		float shift_w = (biome == XGPU_SCENERY_ROCK_FOREST) ? (straw_w * 0.20f) : straw_w;

		mr = terrain_clampf((0.65f + 0.35f * sr + 0.34f * shift_w + hue_j) * luma_j, 0.78f, 1.48f);
		mg = terrain_clampf((0.68f + 0.32f * sg - 0.06f * shift_w - 0.06f * hue_j) * luma_j, 0.76f, 1.32f);
		mb = terrain_clampf((0.70f + 0.30f * sb - 0.04f * shift_w - 0.10f * hue_j) * luma_j, 0.70f, 1.26f);
	}
	return terrain_pack_tint_rgba8(mr, mg, mb, straw_w);
}

static uint32_t terrain_compute_stone_tint(const float soil_lin[3], uint32_t biome,
	float wash, float r_luma)
{
	float mr, mg, mb, dust_a;

	if (biome == XGPU_SCENERY_ROCK_DESERT)
	{
		/* Strictly sunlit >= 0.85 so desert sandstone cobbles stay pale & dusty, NEVER dark spots */
		float luma_j = 0.92f + 0.22f * r_luma;
		float sr = terrain_clampf(0.55f + 0.45f * (soil_lin[0] / 0.30f), 0.88f, 1.28f);
		float sg = terrain_clampf(0.55f + 0.45f * (soil_lin[1] / 0.22f), 0.86f, 1.24f);
		float sb = terrain_clampf(0.55f + 0.45f * (soil_lin[2] / 0.15f), 0.85f, 1.22f);
		mr = terrain_clampf(sr * luma_j, 0.86f, 1.32f);
		mg = terrain_clampf(sg * luma_j, 0.85f, 1.28f);
		mb = terrain_clampf(sb * luma_j, 0.85f, 1.26f);
		dust_a = 0.22f + 0.28f * wash;
	}
	else if (biome == XGPU_SCENERY_ROCK_BEACH)
	{
		/* Restrained per-instance coastal mineral variation so dark basalt & cream shells stay true */
		float luma_j = 0.88f + 0.24f * r_luma;
		mr = terrain_clampf(luma_j * 1.01f, 0.84f, 1.15f);
		mg = terrain_clampf(luma_j * 1.00f, 0.84f, 1.14f);
		mb = terrain_clampf(luma_j * 0.99f, 0.82f, 1.12f);
		dust_a = 0.18f + 0.22f * wash;
	}
	else if (biome == XGPU_SCENERY_ROCK_FOREST)
	{
		float luma_j = 0.88f + 0.24f * r_luma;
		mr = 0.94f * luma_j;
		mg = 1.00f * luma_j;
		mb = 0.92f * luma_j;
		dust_a = 0.14f + 0.20f * wash;
	}
	else /* SNOW / VOLCANIC (prototypes already encode cool slate / dark basalt) */
	{
		float luma_j = 0.88f + 0.26f * r_luma;
		mr = luma_j;
		mg = luma_j;
		mb = luma_j * (biome == XGPU_SCENERY_ROCK_SNOW ? 1.06f : 1.0f);
		dust_a = 0.08f;
	}
	return terrain_pack_tint_rgba8(mr, mg, mb, dust_a);
}

/* Check grounded boulder exclusion, scree wash halo (r + 0.90 wu), and dry-straw boulder collar
 * ring (r + 0.18..2.00 wu) against pre-filtered nearby rocks. Never allows placement inside r + min_clear. */
static int terrain_check_rocks(const struct terrain_grid_state *gs,
	const uint32_t *near_rocks, uint32_t near_count,
	float px, float py, float pz, float min_clear,
	float *out_rock_near, float *out_rock_collar)
{
	uint32_t r;
	float rock_near = 0.0f;
	float rock_collar = 0.0f;

	for (r = 0u; r < near_count; r++)
	{
		const struct xgpu_scenery_rock_footprint *rk = &gs->rocks[near_rocks[r]];
		float dx = px - rk->cx, dy = py - rk->cy;
		float exc = rk->radius + min_clear;
		float halo = rk->radius + 0.90f;
		float collar_r = rk->radius + 2.00f;
		float d2;

		if (fabsf(dx) > collar_r || fabsf(dy) > collar_r || fabsf(pz - rk->cz) > rk->radius + 2.5f)
			continue;
		d2 = dx * dx + dy * dy;
		if (d2 < exc * exc)
			return 1; /* blocked by solid boulder footprint + clearance */
		if (d2 < collar_r * collar_r)
		{
			float dist = sqrtf(d2);
			float d_surf = dist - rk->radius;
			if (dist < halo)
			{
				float nr = 1.0f - (dist - exc) / fmaxf(halo - exc, 0.01f);
				if (nr > rock_near)
					rock_near = nr;
			}
			{
				float cr = 1.0f - terrain_smoothstep(0.18f, 2.00f, d_surf);
				if (cr > rock_collar)
					rock_collar = cr;
			}
		}
	}
	if (out_rock_near)
		*out_rock_near = rock_near;
	if (out_rock_collar)
		*out_rock_collar = rock_collar;
	return 0;
}

/* Scratch buffer for O(N) contiguous bucket sort by proto_id 0..11 (off-stack to avoid stack bloat). */
static struct xgpu_terrain_clutter_instance g_scatter_scratch[XGPU_TERRAIN_CLUTTER_MAX_INSTANCES];

/* Evaluate one deterministic world-locked grass cell (gx, gy) on the unified STEP lattice.
 * Position, prototype, yaw, scale, tint, and tier depend ONLY on world (gx, gy) — NEVER on
 * camera position or view direction — so a clump never moves, swaps grids, or jumps scale! */
static int terrain_emit_grass_cell(const struct terrain_grid_state *gs,
	const uint32_t *near_rocks, uint32_t near_count, uint32_t biome,
	uint32_t jh, int is_coarse, float px, float py,
	const struct terrain_ground_tri **last_gt,
	struct xgpu_terrain_clutter_instance *inst)
{
	float pz, u, v, rock_near = 0.0f, rock_collar = 0.0f;
	const struct terrain_ground_tri *gt;
	float soil_lin[3], grass_mask, plx, ply, clump, vigor, patch_dry = 0.0f, patch_n;
	float border_dry, soil_arid, straw_w, dry_scale, macro_clump;
	float roll, r_sz, r_pal, r_luma, r_type, yaw, grass_p;
	float interior, border_p, meadow_p, edge_f, clump_h, base_scale, scale;
	uint32_t cell_h, h2, h3, proto_id, tier, lod_q;
	int is_collar_skirt = 0, patch_dry_valid = 0;
	float pos[3];

	gt = terrain_grid_query_point(gs, px, py, last_gt, &pz, &u, &v);
	if (!gt)
		return 0;
	if (biome == XGPU_SCENERY_ROCK_BEACH && gs->has_water_z && pz < gs->water_z + 0.25f)
		return 0;
	if (near_count && terrain_check_rocks(gs, near_rocks, near_count, px, py, pz, 0.18f, &rock_near, &rock_collar))
		return 0;

	patch_n = (gt->mat < 4096u && gs->mat_to_base_tex[gt->mat] >= 0) ? 0.0f :
		terrain_noise2(px * 0.18f, py * 0.18f, 743u);
	terrain_grid_sample_base(gs, gt->mat, gt->is_grass_name, u, v, biome, patch_n, soil_lin, &grass_mask);

	plx = px * 0.79f + py * 0.613f;
	ply = -px * 0.613f + py * 0.79f;
	macro_clump = terrain_clampf(
		0.62f * (0.5f + 0.5f * terrain_noise2(plx * 0.16f, ply * 0.16f, 613u)) +
		0.38f * (0.5f + 0.5f * terrain_noise2(plx * 0.52f, ply * 0.52f, 619u)), 0.0f, 1.0f);

	if (biome == XGPU_SCENERY_ROCK_DESERT)
	{
		/* Strict green-turf anchor on Blood Gulch: ZERO grass or scrub on bare red-orange canyon sand! */
		if (grass_mask <= 0.14f)
			return 0;
		clump = terrain_clampf(0.48f + 0.56f * terrain_noise2(plx * 1.15f, ply * 0.72f, 251u) +
			0.24f * terrain_noise2(plx * 2.60f, ply * 2.60f, 257u), 0.0f, 1.0f);
		interior = terrain_smoothstep(0.28f, 0.50f, grass_mask);
		border_p = terrain_smoothstep(0.14f, 0.38f, grass_mask) * (0.45f + 0.55f * clump);
		meadow_p = (0.86f + 0.14f * macro_clump) * (0.94f + 0.06f * clump);
		grass_p = border_p + (meadow_p - border_p) * interior;
	}
	else if (biome == XGPU_SCENERY_ROCK_BEACH)
	{
		if (grass_mask <= 0.09f)
			return 0;
		clump = terrain_clampf(0.48f + 0.55f * terrain_noise2(plx * 1.20f, ply * 0.80f, 251u), 0.0f, 1.0f);
		interior = terrain_smoothstep(0.24f, 0.42f, grass_mask);
		border_p = terrain_clampf((grass_mask - 0.09f) * 3.00f, 0.0f, 1.0f) * (0.32f + 0.68f * clump);
		meadow_p = (0.78f + 0.22f * macro_clump) * (0.92f + 0.08f * clump);
		grass_p = border_p + (meadow_p - border_p) * interior;
	}
	else /* FOREST (a30, beavercreek, c10) */
	{
		if (grass_mask <= 0.10f)
			return 0;
		clump = terrain_clampf(0.56f + 0.44f * terrain_noise2(plx * 1.35f, ply * 1.35f, 251u), 0.25f, 1.0f);
		interior = terrain_smoothstep(0.24f, 0.48f, grass_mask);
		border_p = (0.22f + 0.78f * terrain_smoothstep(0.10f, 0.42f, grass_mask)) * (0.65f + 0.35f * clump);
		meadow_p = (0.78f + 0.22f * macro_clump) * (0.90f + 0.10f * clump);
		grass_p = border_p + (meadow_p - border_p) * interior;
	}

	cell_h = terrain_hash_u32(jh ^ 0x9e3779b9u);
	roll = (float)(cell_h & 0xFFFFu) * (1.0f / 65535.0f);
	if (roll >= grass_p)
		return 0;

	if (!patch_dry_valid && biome != XGPU_SCENERY_ROCK_FOREST)
	{
		float rqx = px * 0.8f + py * 0.6f;
		float rqy = py * 0.8f - px * 0.6f;
		patch_dry = 0.62f * (0.5f + 0.5f * terrain_noise2(rqx * 0.68f, rqy * 0.68f, 931u)) +
			0.38f * (0.5f + 0.5f * terrain_noise2(rqx * 2.45f, rqy * 2.45f, 937u));
	}

	h2 = terrain_hash_u32(cell_h ^ 0x85ebca6bu);
	h3 = terrain_hash_u32(h2 ^ 0xc2b2ae35u);
	r_sz = (float)(cell_h >> 16) * (1.0f / 65535.0f);
	r_pal = (float)(h2 & 0xFFFFu) * (1.0f / 65535.0f);
	r_luma = (float)(h2 >> 16) * (1.0f / 65535.0f);
	r_type = (float)(h3 & 0xFFFFu) * (1.0f / 65535.0f);
	yaw = (float)(h3 >> 16) * (2.0f * (float)M_PI / 65535.0f);

	vigor = terrain_clampf(0.52f + 0.48f * terrain_noise2(plx * 0.55f, ply * 0.38f, 223u), 0.0f, 1.0f);
	border_dry = 1.0f - terrain_smoothstep(0.08f, 0.36f, grass_mask);
	soil_arid = terrain_smoothstep(0.62f, 1.42f, soil_lin[0] / fmaxf(0.015f, soil_lin[1]));

	if (biome == XGPU_SCENERY_ROCK_DESERT)
	{
		float interior_dry = terrain_smoothstep(0.50f, 0.90f,
			(1.0f - vigor) * 0.50f + patch_dry * 0.56f + 0.16f * soil_arid) * 0.46f;
		float edge_dry = border_dry * (0.52f + 0.40f * patch_dry) + 0.18f * border_dry * soil_arid;
		float collar_dry = rock_collar * (0.70f + 0.28f * patch_dry);
		straw_w = terrain_clampf(fmaxf(fmaxf(edge_dry, collar_dry), interior_dry), 0.0f, 0.96f);
		if (is_collar_skirt)
			straw_w = terrain_clampf(0.80f + 0.16f * patch_dry, 0.78f, 0.96f);
	}
	else if (biome == XGPU_SCENERY_ROCK_BEACH)
	{
		straw_w = terrain_clampf(border_dry * (0.44f + 0.20f * patch_dry) + 0.22f * rock_collar +
			0.10f * (1.0f - vigor), 0.0f, 0.58f);
	}
	else
	{
		straw_w = terrain_clampf(0.08f * (1.0f - vigor) + 0.10f * border_dry, 0.0f, 0.18f);
	}

	/* Wave 58: Pure slender fine-blade Halo 1 grass carpet across ALL grassy biomes (protos 0, 1);
	 * ferns & tall seed stalks (protos 4, 5) retired. Subtle organic shade_canopy height variation in FOREST. */
	(void)r_type;
	proto_id = cell_h & 1u;

	/* Natural path verge tapering: short trampled blades at trail borders -> full lush meadow interior */
	edge_f = 0.38f + 0.62f * terrain_smoothstep(0.16f, 0.58f, grass_mask);
	clump_h = 0.86f + 0.34f * (0.55f * macro_clump + 0.45f * clump);
	if (biome == XGPU_SCENERY_ROCK_FOREST)
		clump_h *= (1.0f + 0.10f * ((float)gt->shade_canopy * (1.0f / 255.0f)));
	dry_scale = 1.0f - (biome == XGPU_SCENERY_ROCK_DESERT ? 0.10f : 0.06f) * straw_w;
	base_scale = is_coarse ? (1.12f + 0.28f * r_sz) : (0.96f + 0.26f * r_sz);
	scale = is_collar_skirt ? (base_scale * (0.78f + 0.36f * clump)) : (base_scale * edge_f * clump_h * dry_scale);
	pos[0] = px; pos[1] = py; pos[2] = pz;

	tier = is_coarse ? XGPU_TERRAIN_CLUTTER_TIER_COARSE_GRASS : XGPU_TERRAIN_CLUTTER_TIER_FINE_GRASS;
	lod_q = (terrain_hash_u32(jh ^ 0x517cc1b7u) >> 26u) & 63u;
	terrain_build_rigid_xform(pos, gt->fn, yaw, scale, inst->xform);
	inst->packed_tint = terrain_compute_grass_tint(soil_lin, biome, proto_id, straw_w, r_pal, r_luma);
	inst->proto_flags = proto_id | (tier << 8u) | (lod_q << 10u);
	inst->pad[0] = (uint32_t)gt->cluster + 1u;
	inst->pad[1] = terrain_pack_soil_meta(soil_lin, rock_collar);
	return 1;
}

/* Wave 53B: Evaluate one deterministic world-locked Tier 2 Midfield/Far Macro-Tuft cell (proto_id = 3).
 * Strictly placed on green valley/meadow turf (0 wasted on bare desert dirt, 0 on wet beach sand,
 * 0 on snow/volcanic) with smooth pop-free scale handoff across 7.0..11.2 wu -> 38..42 wu. */
static int terrain_emit_macro_grass_cell(const struct terrain_grid_state *gs,
	const uint32_t *near_rocks, uint32_t near_count, uint32_t biome,
	uint32_t jh, float px, float py,
	const struct terrain_ground_tri **last_gt,
	struct xgpu_terrain_clutter_instance *inst)
{
	float pz, u, v, rock_near = 0.0f, rock_collar = 0.0f;
	const struct terrain_ground_tri *gt;
	float soil_lin[3], grass_mask, plx, ply, macro_clump, patch_n;
	float border_dry, straw_w, macro_p, roll, r_sz, r_pal, r_luma, yaw, scale;
	uint32_t cell_h, h2, h3, lod_q;
	float pos[3];

	gt = terrain_grid_query_point(gs, px, py, last_gt, &pz, &u, &v);
	if (!gt)
		return 0;
	if (biome == XGPU_SCENERY_ROCK_BEACH && gs->has_water_z && pz < gs->water_z + 0.25f)
		return 0;
	if (near_count && terrain_check_rocks(gs, near_rocks, near_count, px, py, pz, 0.20f, &rock_near, &rock_collar))
		return 0;

	patch_n = (gt->mat < 4096u && gs->mat_to_base_tex[gt->mat] >= 0) ? 0.0f :
		terrain_noise2(px * 0.18f, py * 0.18f, 743u);
	terrain_grid_sample_base(gs, gt->mat, gt->is_grass_name, u, v, biome, patch_n, soil_lin, &grass_mask);

	if (biome == XGPU_SCENERY_ROCK_DESERT && grass_mask <= 0.14f)
		return 0;
	if (biome == XGPU_SCENERY_ROCK_BEACH && grass_mask <= 0.11f)
		return 0;
	if (biome == XGPU_SCENERY_ROCK_FOREST && grass_mask <= 0.10f)
		return 0;

	plx = px * 0.79f + py * 0.613f;
	ply = -px * 0.613f + py * 0.79f;
	macro_clump = terrain_clampf(
		0.62f * (0.5f + 0.5f * terrain_noise2(plx * 0.16f, ply * 0.16f, 613u)) +
		0.38f * (0.5f + 0.5f * terrain_noise2(plx * 0.52f, ply * 0.52f, 619u)), 0.0f, 1.0f);

	if (biome == XGPU_SCENERY_ROCK_DESERT)
		macro_p = (0.24f + 0.76f * terrain_smoothstep(0.14f, 0.46f, grass_mask)) * (0.82f + 0.18f * macro_clump);
	else if (biome == XGPU_SCENERY_ROCK_BEACH)
		macro_p = (0.24f + 0.76f * terrain_smoothstep(0.11f, 0.44f, grass_mask)) * (0.80f + 0.20f * macro_clump);
	else
		macro_p = (0.24f + 0.76f * terrain_smoothstep(0.10f, 0.42f, grass_mask)) * (0.82f + 0.18f * macro_clump);

	cell_h = terrain_hash_u32(jh ^ 0x6a09e667u);
	roll = (float)(cell_h & 0xFFFFu) * (1.0f / 65535.0f);
	if (roll >= macro_p)
		return 0;

	h2 = terrain_hash_u32(cell_h ^ 0xbb67ae85u);
	h3 = terrain_hash_u32(h2 ^ 0x3c6ef372u);
	r_sz = (float)(cell_h >> 16) * (1.0f / 65535.0f);
	r_pal = (float)(h2 & 0xFFFFu) * (1.0f / 65535.0f);
	r_luma = (float)(h2 >> 16) * (1.0f / 65535.0f);
	yaw = (float)(h3 >> 16) * (2.0f * (float)M_PI / 65535.0f);

	border_dry = 1.0f - terrain_smoothstep(0.10f, 0.42f, grass_mask);
	if (biome == XGPU_SCENERY_ROCK_DESERT)
		straw_w = terrain_clampf(0.14f + 0.42f * border_dry + 0.24f * rock_collar, 0.0f, 0.68f);
	else if (biome == XGPU_SCENERY_ROCK_BEACH)
		straw_w = terrain_clampf(0.12f + 0.34f * border_dry + 0.18f * rock_collar, 0.0f, 0.52f);
	else
		straw_w = terrain_clampf(0.06f + 0.10f * border_dry, 0.0f, 0.16f);

	{
		float edge_f = 0.45f + 0.55f * terrain_smoothstep(0.18f, 0.58f, grass_mask);
		float clump_h = 0.88f + 0.28f * macro_clump;
		float base_scale = (biome == XGPU_SCENERY_ROCK_DESERT) ? (0.94f + 0.28f * r_sz) : (1.04f + 0.32f * r_sz);
		scale = base_scale * edge_f * clump_h;
	}
	pos[0] = px; pos[1] = py; pos[2] = pz;

	lod_q = (terrain_hash_u32(jh ^ 0xa54ff53au) >> 26u) & 63u;
	terrain_build_rigid_xform(pos, gt->fn, yaw, scale, inst->xform);
	inst->packed_tint = terrain_compute_grass_tint(soil_lin, biome, 3u, straw_w, r_pal, r_luma);
	inst->proto_flags = 3u | (XGPU_TERRAIN_CLUTTER_TIER_COARSE_GRASS << 8u) | (lod_q << 10u);
	inst->pad[0] = (uint32_t)gt->cluster + 1u;
	inst->pad[1] = terrain_pack_soil_meta(soil_lin, rock_collar);
	return 1;
}

/* Evaluate one deterministic world-locked stone/scree/ice/shell cell (gx, gy) on the unified stone lattice. */
static int terrain_emit_stone_cell(const struct terrain_grid_state *gs,
	const uint32_t *near_rocks, uint32_t near_count, uint32_t biome,
	int32_t gx, int32_t gy, int is_coarse, int has_outer_scree,
	float px, float py, uint32_t *beach_emitted,
	const struct terrain_ground_tri **last_gt,
	struct xgpu_terrain_clutter_instance *inst)
{
	float pz, u, v, rock_near = 0.0f, rock_collar = 0.0f;
	const struct terrain_ground_tri *gt;
	float soil_lin[3], grass_mask, plx, ply, wash, wash_n, macro_clump, patch_n;
	float slope_w, steep_talus, rock_talus, ctx_w = 0.25f;
	float roll, r_sz, r_luma, yaw, scale;
	uint32_t cell_h, proto_id, tier, stone_lod_q;
	int is_hero_coarse, is_med_coarse;
	float pos[3];

	(void)beach_emitted;
	(void)is_coarse;
	gt = terrain_grid_query_point(gs, px, py, last_gt, &pz, &u, &v);
	if (!gt || gt->fn[2] < 0.62f)
		return 0;
	if (near_count && terrain_check_rocks(gs, near_rocks, near_count, px, py, pz, 0.16f, &rock_near, &rock_collar))
		return 0;

	patch_n = (biome == XGPU_SCENERY_ROCK_BEACH || !(gt->mat < 4096u && gs->mat_to_base_tex[gt->mat] >= 0)) ?
		terrain_noise2(px * 0.18f, py * 0.18f, 743u) : 0.0f;
	terrain_grid_sample_base(gs, gt->mat, gt->is_grass_name, u, v, biome, patch_n, soil_lin, &grass_mask);

	if (biome == XGPU_SCENERY_ROCK_DESERT && grass_mask >= 0.46f)
		return 0;
	if (biome == XGPU_SCENERY_ROCK_BEACH && (grass_mask >= 0.10f || gt->fn[2] < 0.70f))
		return 0;
	if (biome == XGPU_SCENERY_ROCK_FOREST && grass_mask > 0.72f && rock_collar < 0.16f)
		return 0;

	plx = px * 0.79f + py * 0.613f;
	ply = -px * 0.613f + py * 0.79f;
	macro_clump = terrain_clampf(
		0.62f * (0.5f + 0.5f * terrain_noise2(plx * 0.16f, ply * 0.16f, 613u)) +
		0.38f * (0.5f + 0.5f * terrain_noise2(plx * 0.52f, ply * 0.52f, 619u)), 0.0f, 1.0f);
	wash_n = 0.5f + 0.5f * terrain_noise2(plx * 1.15f, ply * 1.15f, 317u);
	slope_w = 1.0f - terrain_smoothstep(0.80f, 0.965f, gt->fn[2]);
	steep_talus = 1.0f - terrain_smoothstep(0.72f, 0.93f, gt->fn[2]);
	rock_talus = fmaxf(rock_near, rock_collar * 0.78f);
	wash = terrain_clampf(0.32f + 0.44f * macro_clump +
		0.22f * (wash_n * 2.0f - 1.0f) +
		0.55f * rock_talus + 0.40f * steep_talus, 0.05f, 1.0f);
	roll = terrain_hash01(gx, gy, 4129u);
	yaw = terrain_hash01(gx, gy, 4157u) * (2.0f * (float)M_PI);
	cell_h = terrain_hash_2i(gx, gy, 4133u);
	r_sz = terrain_hash01(gx, gy, 4139u);

	is_hero_coarse = has_outer_scree && ((gx & 1) == 0) && ((gy & 1) == 0);
	is_med_coarse = has_outer_scree && !is_hero_coarse && ((((uint32_t)gx ^ (uint32_t)gy) & 1u) == 0u);
	stone_lod_q = is_hero_coarse ? (28u + ((cell_h >> 8u) & 31u)) : 0u;

	if (biome == XGPU_SCENERY_ROCK_DESERT)
	{
		/* Retired flat untextured tan desert pebble blocks (terrain_pbr.glsl handles desert grit cleanly). */
		return 0;
	}
	else if (biome == XGPU_SCENERY_ROCK_BEACH)
	{
		/* Wave 63D: Organic Astra coastal pebble & scalloped shell scatter across boulder aprons,
		 * wet/damp waterline, and open dry beach sand (tapering off on high inland cliff roads). */
		float dz = gs->has_water_z ? (pz - gs->water_z) : pz;
		float shore_band = 0.0f;
		float beach_keep = 1.0f;
		float water_prox;

		if (gs->has_water_z)
		{
			if (dz < -0.015f)
				return 0;
			shore_band = terrain_smoothstep(-0.015f, 0.05f, dz) * (1.0f - terrain_smoothstep(0.28f, 0.85f, dz));
			beach_keep = 1.0f - terrain_smoothstep(2.60f, 5.20f, dz);
		}
		else
		{
			shore_band = terrain_smoothstep(0.45f, 0.82f, patch_n) * 0.65f;
		}
		/* Encode exact normalized height above water_z in [0..0.45 wu] cleanly into ctx_w */
		water_prox = terrain_clampf(1.0f - dz * (1.0f / 0.45f), 0.0f, 1.0f);
		ctx_w = water_prox;

		if (rock_talus > 0.14f)
		{
			/* Denser dark coastal cobble/gravel apron around TRELLIS.2 boulder footholds */
			float cob_p = terrain_clampf(0.34f + rock_talus * (0.56f + 0.34f * macro_clump), 0.0f, 0.95f);
			if (roll >= cob_p)
				return 0;
			proto_id = ((cell_h & 3u) == 0u) ? (10u + ((cell_h >> 2u) & 1u)) : (6u + ((cell_h >> 2u) & 1u));
			scale = (is_hero_coarse || is_med_coarse) ? (0.94f + 0.34f * r_sz) : (0.78f + 0.34f * r_sz);
		}
		else if (shore_band > 0.06f)
		{
			/* Wet surf & capillary damp waterline: ribbed scallop shells + glossy dark pebbles */
			float wrack_p = shore_band * (0.24f + 0.56f * terrain_smoothstep(0.30f, 0.75f, macro_clump));
			if (roll >= wrack_p)
				return 0;
			proto_id = ((cell_h & 7u) < 5u) ? (10u + ((cell_h >> 3u) & 1u)) : (6u + ((cell_h >> 3u) & 1u));
			scale = (is_hero_coarse || is_med_coarse) ? (0.90f + 0.34f * r_sz) : (0.76f + 0.32f * r_sz);
		}
		else if (beach_keep > 0.04f)
		{
			/* Open dry beach sand: tasteful understated scatter of dark pebbles & sparse shells */
			float rhythm = 0.55f * macro_clump + 0.45f * wash_n;
			/* Drifts of stones with bare sand between them, not an even sprinkle */
			float open_p = beach_keep * (0.04f + 0.70f * terrain_smoothstep(0.46f, 0.74f, rhythm));
			if (roll >= open_p)
				return 0;
			proto_id = ((cell_h & 7u) < 3u) ? (10u + ((cell_h >> 3u) & 1u)) : (6u + ((cell_h >> 3u) & 1u));
			scale = (is_hero_coarse || is_med_coarse) ? (0.88f + 0.32f * r_sz) : (0.74f + 0.32f * r_sz);
		}
		else
		{
			return 0;
		}
	}
	else if (biome == XGPU_SCENERY_ROCK_FOREST)
	{
		float bog_w = 1.0f - terrain_smoothstep(0.05f, 0.13f, soil_lin[1]);
		float geo_w = fmaxf(rock_talus * 0.90f, slope_w * 0.60f);
		/* Keep flat worn Warthog road centers clear of random stones; cluster along margins, cliffs & boulders */
		float flat_path_center = (1.0f - terrain_smoothstep(0.02f, 0.14f, grass_mask))
			* terrain_smoothstep(0.90f, 0.96f, gt->fn[2])
			* (1.0f - terrain_smoothstep(0.04f, 0.20f, rock_talus))
			* terrain_smoothstep(0.07f, 0.12f, soil_lin[0]);
		float floor_w = terrain_smoothstep(0.32f, 0.82f, macro_clump) * (0.26f + 0.18f * bog_w)
			* (1.0f - 0.92f * flat_path_center);
		float stone_p = terrain_clampf(floor_w + geo_w * (0.48f + 0.52f * macro_clump), 0.0f, 0.84f);
		int heavy_root;
		if (roll >= stone_p)
			return 0;
		heavy_root = (geo_w > 0.28f || bog_w > 0.35f) && ((cell_h & 3u) < 2u);
		proto_id = heavy_root ? (10u + (cell_h & 1u)) : (6u + (cell_h & 3u));
		scale = (is_hero_coarse || is_med_coarse) ? (0.94f + 0.42f * r_sz) : (0.76f + 0.38f * r_sz);
		ctx_w = terrain_clampf(0.42f + 0.45f * macro_clump + 0.25f * rock_collar, 0.0f, 1.0f);
	}
	else if (biome == XGPU_SCENERY_ROCK_SNOW)
	{
		/* ZERO origami snow-crust ridges & ZERO glacial ice shards!
		 * Only subtle low rounded frost-slate cobbles nestled tightly at large boulder bases. */
		if (rock_talus > 0.42f && roll < (rock_talus - 0.35f) * 0.55f)
		{
			proto_id = 10u + (cell_h & 1u);
			scale = 0.72f + 0.30f * r_sz;
			ctx_w = terrain_clampf(0.55f + 0.45f * (1.0f - steep_talus), 0.30f, 1.0f);
		}
		else
		{
			return 0;
		}
	}
	else /* VOLCANIC */
	{
		float geo_w = fmaxf(rock_talus * 0.92f, steep_talus * 0.82f);
		float flat_open = terrain_smoothstep(0.93f, 0.98f, gt->fn[2]) * (1.0f - terrain_smoothstep(0.05f, 0.22f, rock_talus));
		float band_w = terrain_smoothstep(0.28f, 0.78f, macro_clump) * (0.32f + 0.20f * wash_n) * (1.0f - 0.55f * flat_open);
		float stone_p = terrain_clampf(band_w + geo_w * (0.50f + 0.50f * macro_clump), 0.0f, 0.90f);
		int heavy_shard;
		if (roll >= stone_p)
			return 0;
		heavy_shard = (geo_w > 0.32f && (cell_h & 3u) < 2u) || (is_hero_coarse && (cell_h & 3u) == 0u);
		proto_id = heavy_shard ? (10u + (cell_h & 1u)) : (6u + (cell_h & 3u));
		scale = is_hero_coarse ? (1.04f + 0.44f * r_sz) : (0.80f + 0.40f * r_sz);
		ctx_w = terrain_clampf(0.30f + 0.70f * steep_talus, 0.0f, 1.0f);
	}

	r_luma = terrain_hash01(gx, gy, 4153u);
	pos[0] = px; pos[1] = py; pos[2] = pz;
	tier = is_hero_coarse ? XGPU_TERRAIN_CLUTTER_TIER_FINE_GRASS :
		(is_med_coarse ? XGPU_TERRAIN_CLUTTER_TIER_COARSE_SCREE : XGPU_TERRAIN_CLUTTER_TIER_FINE_STONE);
	terrain_build_rigid_xform(pos, gt->fn, yaw, scale, inst->xform);
	inst->packed_tint = terrain_compute_stone_tint(soil_lin, biome, wash, r_luma);
	inst->proto_flags = proto_id | (tier << 8u) | ((stone_lod_q & 63u) << 10u);
	inst->pad[0] = (uint32_t)gt->cluster + 1u;
	inst->pad[1] = terrain_pack_soil_meta(soil_lin, ctx_w);
	return 1;
}

/* Compile-time verification of the strict pop-free invariant (R_SCATTER - ANCHOR_HYST > R_ZERO) */
_Static_assert(XGPU_TERRAIN_CLUTTER_R_OUTER_SCATTER_CWU - XGPU_TERRAIN_CLUTTER_ANCHOR_HYST_CWU >
	XGPU_TERRAIN_CLUTTER_R_OUTER_ZERO_CWU, "Tier 0 coarse grass pop-free invariant");
_Static_assert(XGPU_TERRAIN_CLUTTER_R_INNER_SCATTER_CWU - XGPU_TERRAIN_CLUTTER_ANCHOR_HYST_CWU >
	XGPU_TERRAIN_CLUTTER_R_INNER_ZERO_CWU, "Tier 1 fine grass pop-free invariant");
_Static_assert(XGPU_TERRAIN_CLUTTER_R_STONE_SCATTER_CWU - XGPU_TERRAIN_CLUTTER_ANCHOR_HYST_CWU >
	XGPU_TERRAIN_CLUTTER_R_STONE_ZERO_CWU, "Tier 2 fine stone pop-free invariant");
_Static_assert(XGPU_TERRAIN_CLUTTER_R_SCREE_SCATTER_CWU - XGPU_TERRAIN_CLUTTER_ANCHOR_HYST_CWU >
	XGPU_TERRAIN_CLUTTER_R_SCREE_ZERO_CWU, "Tier 3 coarse scree pop-free invariant");
_Static_assert(XGPU_TERRAIN_CLUTTER_R_HERO_STONE_SCATTER_CWU - XGPU_TERRAIN_CLUTTER_ANCHOR_HYST_CWU >
	1520, "Tier 1 hero stone pop-free invariant");
_Static_assert(XGPU_TERRAIN_CLUTTER_R_LOD1_IN_ZERO_CWU - XGPU_TERRAIN_CLUTTER_ANCHOR_HYST_CWU >
	XGPU_TERRAIN_CLUTTER_R_LOD1_IN_SCATTER_CWU, "LOD1 mid-carpet inner pop-free invariant");
_Static_assert(XGPU_TERRAIN_CLUTTER_R_MACRO_IN_ZERO_CWU - XGPU_TERRAIN_CLUTTER_ANCHOR_HYST_CWU >
	XGPU_TERRAIN_CLUTTER_R_MACRO_IN_SCATTER_CWU, "LOD2 macro-tuft inner pop-free invariant");

/* Zero-popping unified world-locked hierarchical radial scatterer (< 0.15 ms every ~4.9m):
 *   Pure radial disks (NO cam_fwd wedge distortion -> turning camera NEVER pops side grass!).
 *   ONE unified grass lattice (STEP = 0.45 wu):
 *     - Tier 0 (Coarse Persistent Meadow: checkerboard ((gx^gy)&1)==0, 50% of cells, ~0.64 wu spacing):
 *         scattered to R_OUTER_SCATTER = 23.00 wu (~70.1m); GPU grows 0->1 across 21.00..15.00 wu.
 *     - Tier 1 (Fine Infill: remaining 50% of cells):
 *         scattered to R_INNER_SCATTER = 17.50 wu (~53.3m); GPU grows 0->1 across 15.50..9.50 wu.
 *   ONE unified stone/scree lattice (STEP_STONE = 0.56..0.72 wu):
 *     - Tier 2 (Fine Stones/Shells): scattered to 9.50 wu; GPU grows 0->1 across 7.60..5.00 wu.
 *     - Tier 3 (Coarse Scree, even-even on desert/volcanic/snow): scattered to 13.50 wu; GPU grows 11.50..7.80 wu.
 *   Inner disk is emitted BEFORE outer annulus so near-player hero foliage can never be truncated.
 *   Outputs instances grouped contiguously by proto_id 0..11 for <= 12 single instanced raster draws! */
static inline int terrain_lookup_or_emit_grass(struct terrain_grid_state *gs,
	const uint32_t *near_rocks, uint32_t near_count, uint32_t biome,
	int32_t gx, int32_t gy, uint32_t jh, int is_coarse, float px, float py,
	const struct terrain_ground_tri **last_gt,
	struct xgpu_terrain_clutter_instance *out_inst)
{
	if (gs->grass_cache_tags && gs->grass_cache_insts)
	{
		uint32_t slot = (((uint32_t)gy & TERRAIN_GRASS_CACHE_MASK) << 7) |
			((uint32_t)gx & TERRAIN_GRASS_CACHE_MASK);
		struct terrain_cell_cache_tag *tag = &gs->grass_cache_tags[slot];

		if (tag->gen == gs->cell_cache_gen && tag->gx == gx && tag->gy == gy)
		{
			if (!tag->occupied)
				return 0;
			*out_inst = gs->grass_cache_insts[slot];
			return 1;
		}
		if (terrain_emit_grass_cell(gs, near_rocks, near_count, biome,
			jh, is_coarse, px, py, last_gt, out_inst))
		{
			gs->grass_cache_insts[slot] = *out_inst;
			tag->gx = gx;
			tag->gy = gy;
			tag->gen = gs->cell_cache_gen;
			tag->occupied = 1u;
			return 1;
		}
		tag->gx = gx;
		tag->gy = gy;
		tag->gen = gs->cell_cache_gen;
		tag->occupied = 0u;
		return 0;
	}
	return terrain_emit_grass_cell(gs, near_rocks, near_count, biome,
		jh, is_coarse, px, py, last_gt, out_inst);
}

static inline int terrain_lookup_or_emit_stone(struct terrain_grid_state *gs,
	const uint32_t *near_rocks, uint32_t near_count, uint32_t biome,
	int32_t gx, int32_t gy, int is_coarse, int has_outer_scree,
	float px, float py, uint32_t *beach_emitted,
	const struct terrain_ground_tri **last_gt,
	struct xgpu_terrain_clutter_instance *out_inst)
{
	/* Beach shells have a dynamic 24-instance per-scatter cap, so only cache deterministic non-beach biomes. */
	if (biome != XGPU_SCENERY_ROCK_BEACH && gs->stone_cache_tags && gs->stone_cache_insts)
	{
		uint32_t slot = (((uint32_t)gy & TERRAIN_STONE_CACHE_MASK) << 6) |
			((uint32_t)gx & TERRAIN_STONE_CACHE_MASK);
		struct terrain_cell_cache_tag *tag = &gs->stone_cache_tags[slot];

		if (tag->gen == gs->cell_cache_gen && tag->gx == gx && tag->gy == gy)
		{
			if (!tag->occupied)
				return 0;
			*out_inst = gs->stone_cache_insts[slot];
			return 1;
		}
		if (terrain_emit_stone_cell(gs, near_rocks, near_count, biome,
			gx, gy, is_coarse, has_outer_scree, px, py, beach_emitted, last_gt, out_inst))
		{
			gs->stone_cache_insts[slot] = *out_inst;
			tag->gx = gx;
			tag->gy = gy;
			tag->gen = gs->cell_cache_gen;
			tag->occupied = 1u;
			return 1;
		}
		tag->gx = gx;
		tag->gy = gy;
		tag->gen = gs->cell_cache_gen;
		tag->occupied = 0u;
		return 0;
	}
	return terrain_emit_stone_cell(gs, near_rocks, near_count, biome,
		gx, gy, is_coarse, has_outer_scree, px, py, beach_emitted, last_gt, out_inst);
}

static uint32_t terrain_scatter_instances_core(struct terrain_grid_state *gs,
	const float eye[3], const float cam_fwd[3],
	struct xgpu_terrain_clutter_instance *out_insts, uint32_t max_insts,
	uint32_t out_proto_first[XGPU_TERRAIN_CLUTTER_PROTO_COUNT],
	uint32_t out_proto_count[XGPU_TERRAIN_CLUTTER_PROTO_COUNT])
{
	enum { MAX_NEAR_ROCKS = 256 };
	uint32_t near_rocks[MAX_NEAR_ROCKS];
	uint32_t near_count = 0u;
	uint32_t raw_count = 0u, limit, biome, r, i, p;
	uint32_t p_counts[XGPU_TERRAIN_CLUTTER_PROTO_COUNT];
	uint32_t p_cursor[XGPU_TERRAIN_CLUTTER_PROTO_COUNT];
	uint32_t beach_emitted = 0u;
	const struct terrain_ground_tri *last_gt = NULL;
	const float R_OUTER = XGPU_TERRAIN_CLUTTER_R_OUTER_SCATTER;
	const float R_INNER = XGPU_TERRAIN_CLUTTER_R_INNER_SCATTER;
	const float R_STONE = XGPU_TERRAIN_CLUTTER_R_STONE_SCATTER;
	const float R_SCREE = XGPU_TERRAIN_CLUTTER_R_SCREE_SCATTER;
	const float R_INNER2 = R_INNER * R_INNER;
	const float R_OUTER2 = R_OUTER * R_OUTER;
	const float R_STONE2 = R_STONE * R_STONE;
	const float R_SCREE2 = R_SCREE * R_SCREE;
	int has_grass, has_outer_scree;
	float stone_step, inv_stone_step;

	(void)cam_fwd; /* pure radial symmetry: turning camera NEVER distorts or pops foliage */
	terrain_ensure_sincos_lut();
	memset(out_proto_first, 0, sizeof(uint32_t) * XGPU_TERRAIN_CLUTTER_PROTO_COUNT);
	memset(out_proto_count, 0, sizeof(uint32_t) * XGPU_TERRAIN_CLUTTER_PROTO_COUNT);
	memset(p_counts, 0, sizeof(p_counts));
	if (!gs || !gs->ground_tri_count || !gs->grid_offsets || !eye || !out_insts || !max_insts)
		return 0u;
	if (!isfinite(eye[0]) || !isfinite(eye[1]))
		return 0u;

	limit = max_insts;
	if (limit > XGPU_TERRAIN_CLUTTER_MAX_INSTANCES)
		limit = XGPU_TERRAIN_CLUTTER_MAX_INSTANCES;
	biome = gs->biome;
	{
		const struct terrain_biome_clutter_spec *bspec = terrain_biome_clutter_spec_get(biome);
		has_grass = bspec->has_grass ? 1 : 0;
		has_outer_scree = bspec->has_outer_scree ? 1 : 0;
		stone_step = bspec->stone_step;
	}
	inv_stone_step = 1.0f / stone_step;

	/* Pre-filter grounded boulders whose 2.0 wu dry-straw collar overlaps outer scan radius */
	for (r = 0u; r < gs->rock_count && near_count < MAX_NEAR_ROCKS; r++)
	{
		float dx = gs->rocks[r].cx - eye[0];
		float dy = gs->rocks[r].cy - eye[1];
		float reach = R_OUTER + gs->rocks[r].radius + 2.4f;
		if (fabsf(dx) <= reach && fabsf(dy) <= reach)
			near_rocks[near_count++] = r;
	}

	/* ---- PASS 1A: Inner Grass Disk (d <= R_INNER = 17.50 wu: ALL Tier 0 + Tier 1 cells) ---- */
	if (has_grass)
	{
		const float STEP = XGPU_TERRAIN_CLUTTER_GRASS_STEP;
		const float INV_STEP = 1.0f / STEP;
		int32_t gy0 = (int32_t)floorf((eye[1] - R_INNER) * INV_STEP) - 1;
		int32_t gy1 = (int32_t)floorf((eye[1] + R_INNER) * INV_STEP) + 1;
		int32_t gx, gy;

		for (gy = gy0; gy <= gy1 && raw_count < limit; gy++)
		{
			float dy_row = fabsf(((float)gy + 0.5f) * STEP - eye[1]) - STEP;
			float dy_eff = dy_row > 0.0f ? dy_row : 0.0f;
			float x_span;
			int32_t gx0, gx1;

			if (dy_eff > R_INNER)
				continue;
			x_span = sqrtf(fmaxf(0.0f, R_INNER2 - dy_eff * dy_eff)) + STEP;
			gx0 = (int32_t)floorf((eye[0] - x_span) * INV_STEP) - 1;
			gx1 = (int32_t)floorf((eye[0] + x_span) * INV_STEP) + 1;
			for (gx = gx0; gx <= gx1 && raw_count < limit; gx++)
			{
				uint32_t jh = terrain_hash_2i(gx, gy, 3101u);
				float jx = (float)(jh & 0xFFFFu) * (1.0f / 65535.0f);
				float jy = (float)(jh >> 16) * (1.0f / 65535.0f);
				float px = ((float)gx + 0.08f + 0.84f * jx) * STEP;
				float py = ((float)gy + 0.08f + 0.84f * jy) * STEP;
				float dx = px - eye[0], dy = py - eye[1];
				int is_coarse;

				if (dx * dx + dy * dy > R_INNER2)
					continue;
				is_coarse = ((((uint32_t)gx ^ (uint32_t)gy) & 1u) == 0u) ? 1 : 0;
				if (terrain_lookup_or_emit_grass(gs, near_rocks, near_count, biome,
					gx, gy, jh, is_coarse, px, py, &last_gt, &g_scatter_scratch[raw_count]))
				{
					uint32_t pid = g_scatter_scratch[raw_count].proto_flags & 0xFFu;
					if (pid < XGPU_TERRAIN_CLUTTER_PROTO_COUNT)
						p_counts[pid]++;
					raw_count++;
				}
			}
		}
	}

	/* ---- PASS 1B: Inner Stones / Scree / Coastal Shells (d <= R_STONE = 9.50 wu) ---- */
	{
		int32_t gy0 = (int32_t)floorf((eye[1] - R_STONE) * inv_stone_step) - 1;
		int32_t gy1 = (int32_t)floorf((eye[1] + R_STONE) * inv_stone_step) + 1;
		int32_t gx, gy;

		for (gy = gy0; gy <= gy1 && raw_count < limit; gy++)
		{
			float dy_row = fabsf(((float)gy + 0.5f) * stone_step - eye[1]) - stone_step;
			float dy_eff = dy_row > 0.0f ? dy_row : 0.0f;
			float x_span;
			int32_t gx0, gx1;

			if (dy_eff > R_STONE)
				continue;
			x_span = sqrtf(fmaxf(0.0f, R_STONE2 - dy_eff * dy_eff)) + stone_step;
			gx0 = (int32_t)floorf((eye[0] - x_span) * inv_stone_step) - 1;
			gx1 = (int32_t)floorf((eye[0] + x_span) * inv_stone_step) + 1;
			for (gx = gx0; gx <= gx1 && raw_count < limit; gx++)
			{
				float jx = terrain_hash01(gx, gy, 4111u);
				float jy = terrain_hash01(gx, gy, 4127u);
				float px = ((float)gx + 0.10f + 0.80f * jx) * stone_step;
				float py = ((float)gy + 0.10f + 0.80f * jy) * stone_step;
				float dx = px - eye[0], dy = py - eye[1];
				int is_coarse;

				if (dx * dx + dy * dy > R_STONE2)
					continue;
				is_coarse = (((gx & 1) == 0) && ((gy & 1) == 0)) ? 1 : 0;
				if (terrain_lookup_or_emit_stone(gs, near_rocks, near_count, biome,
					gx, gy, is_coarse, has_outer_scree, px, py, &beach_emitted,
					&last_gt, &g_scatter_scratch[raw_count]))
				{
					uint32_t pid = g_scatter_scratch[raw_count].proto_flags & 0xFFu;
					if (pid < XGPU_TERRAIN_CLUTTER_PROTO_COUNT)
						p_counts[pid]++;
					raw_count++;
				}
			}
		}
	}

	/* ---- PASS 2A: Mid/Far Macro-Tuft Continuum (R_MACRO_IN_SCATTER = 5.00 < d <= R_OUTER, proto_id = 3) ---- */
	if (has_grass && raw_count < limit)
	{
		const float STEP = XGPU_TERRAIN_CLUTTER_GRASS_STEP;
		const float INV_STEP = 1.0f / STEP;
		const float R_MIN2 = XGPU_TERRAIN_CLUTTER_R_MACRO_IN_SCATTER * XGPU_TERRAIN_CLUTTER_R_MACRO_IN_SCATTER;
		int32_t gy0 = (int32_t)floorf((eye[1] - R_OUTER) * INV_STEP) - 1;
		int32_t gy1 = (int32_t)floorf((eye[1] + R_OUTER) * INV_STEP) + 1;
		int32_t gx, gy;

		for (gy = gy0; gy <= gy1 && raw_count < limit; gy++)
		{
			float row_abs_dy = fabsf(((float)gy + 0.5f) * STEP - eye[1]);
			float dy_out = row_abs_dy - STEP;
			float dy_eff = dy_out > 0.0f ? dy_out : 0.0f;
			float x_span;
			int32_t gx0, gx1;

			if (biome != XGPU_SCENERY_ROCK_DESERT && (gy & 1) != 0)
				continue;
			if (dy_eff > R_OUTER)
				continue;
			x_span = sqrtf(fmaxf(0.0f, R_OUTER2 - dy_eff * dy_eff)) + STEP;
			gx0 = (int32_t)floorf((eye[0] - x_span) * INV_STEP) - 2;
			gx1 = (int32_t)floorf((eye[0] + x_span) * INV_STEP) + 2;
			if (biome != XGPU_SCENERY_ROCK_DESERT)
			{
				if ((gx0 & 1) != 0)
					gx0--;
			}
			else if ((((uint32_t)gx0 ^ (uint32_t)gy) & 1u) != 0u)
			{
				gx0--;
			}
			for (gx = gx0; gx <= gx1 && raw_count < limit; gx += 2)
			{
				uint32_t jh;
				float jx, jy, px, py, dx, dy, d2;

				jh = terrain_hash_2i(gx, gy, 3101u);
				jx = (float)(jh & 0xFFFFu) * (1.0f / 65535.0f);
				jy = (float)(jh >> 16) * (1.0f / 65535.0f);
				px = ((float)gx + 0.08f + 0.84f * jx) * STEP;
				py = ((float)gy + 0.08f + 0.84f * jy) * STEP;
				dx = px - eye[0]; dy = py - eye[1];
				d2 = dx * dx + dy * dy;

				if (d2 < R_MIN2 || d2 > R_OUTER2)
					continue;
				if (terrain_emit_macro_grass_cell(gs, near_rocks, near_count, biome,
					jh, px, py, &last_gt, &g_scatter_scratch[raw_count]))
				{
					p_counts[3u]++;
					raw_count++;
				}
			}
		}
	}

	/* ---- PASS 2B: Outer Annulus Coarse Stones/Ridges (R_STONE < d <= R_HERO_STONE_SCATTER = 17.50 wu, checkerboard) ---- */
	if (has_outer_scree && raw_count < limit)
	{
		const float R_HERO = XGPU_TERRAIN_CLUTTER_R_HERO_STONE_SCATTER;
		const float R_HERO2 = R_HERO * R_HERO;
		int32_t gy0 = (int32_t)floorf((eye[1] - R_HERO) * inv_stone_step) - 2;
		int32_t gy1 = (int32_t)floorf((eye[1] + R_HERO) * inv_stone_step) + 2;
		int32_t gx, gy;

		for (gy = gy0; gy <= gy1 && raw_count < limit; gy++)
		{
			float row_abs_dy = fabsf(((float)gy + 0.5f) * stone_step - eye[1]);
			float dy_out = row_abs_dy - stone_step;
			float dy_eff = dy_out > 0.0f ? dy_out : 0.0f;
			float dy_in = row_abs_dy + stone_step;
			float x_span;
			int32_t gx0, gx1, skip_lo = 1, skip_hi = 0;

			if (dy_eff > R_HERO)
				continue;
			x_span = sqrtf(fmaxf(0.0f, R_HERO2 - dy_eff * dy_eff)) + stone_step;
			gx0 = (int32_t)floorf((eye[0] - x_span) * inv_stone_step) - 2;
			gx1 = (int32_t)floorf((eye[0] + x_span) * inv_stone_step) + 2;
			if ((((uint32_t)gx0 ^ (uint32_t)gy) & 1u) != 0u) gx0--;
			if (dy_in < R_STONE)
			{
				float x_in = sqrtf(fmaxf(0.0f, R_STONE2 - dy_in * dy_in)) - stone_step;
				if (x_in > 0.0f)
				{
					skip_lo = (int32_t)ceilf((eye[0] - x_in) * inv_stone_step);
					skip_hi = (int32_t)floorf((eye[0] + x_in) * inv_stone_step);
					if ((((uint32_t)skip_lo ^ (uint32_t)gy) & 1u) != 0u) skip_lo++;
					if ((((uint32_t)skip_hi ^ (uint32_t)gy) & 1u) != 0u) skip_hi--;
				}
			}
			for (gx = gx0; gx <= gx1 && raw_count < limit; gx += 2)
			{
				float jx, jy, px, py, dx, dy, d2;
				int is_hero;

				if (gx >= skip_lo && gx <= skip_hi)
				{
					gx = skip_hi;
					continue;
				}
				jx = terrain_hash01(gx, gy, 4111u);
				jy = terrain_hash01(gx, gy, 4127u);
				px = ((float)gx + 0.10f + 0.80f * jx) * stone_step;
				py = ((float)gy + 0.10f + 0.80f * jy) * stone_step;
				dx = px - eye[0]; dy = py - eye[1];
				d2 = dx * dx + dy * dy;

				is_hero = ((gx & 1) == 0) && ((gy & 1) == 0);
				if (d2 <= R_STONE2 || d2 > (is_hero ? R_HERO2 : R_SCREE2))
					continue;
				if (terrain_lookup_or_emit_stone(gs, near_rocks, near_count, biome,
					gx, gy, 1, 1, px, py, &beach_emitted, &last_gt, &g_scatter_scratch[raw_count]))
				{
					uint32_t pid = g_scatter_scratch[raw_count].proto_flags & 0xFFu;
					if (pid < XGPU_TERRAIN_CLUTTER_PROTO_COUNT)
						p_counts[pid]++;
					raw_count++;
				}
			}
		}
	}

	/* O(N) contiguous bucket sort by proto_id 0..11 so raster draws are <= 12 single instanced calls */
	{
		uint32_t offset = 0u;
		for (p = 0u; p < XGPU_TERRAIN_CLUTTER_PROTO_COUNT; p++)
		{
			out_proto_first[p] = offset;
			out_proto_count[p] = p_counts[p];
			p_cursor[p] = offset;
			offset += p_counts[p];
		}
		for (i = 0u; i < raw_count; i++)
		{
			uint32_t pid = g_scatter_scratch[i].proto_flags & 0xFFu;
			if (pid < XGPU_TERRAIN_CLUTTER_PROTO_COUNT)
				out_insts[p_cursor[pid]++] = g_scatter_scratch[i];
		}
	}
	return raw_count;
}

#ifdef XGPU_TERRAIN_STANDALONE
float xgpu_terrain_standalone_sample_grass_mask(uint32_t biome, int is_grass_name, int has_blend_a,
	uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
	struct terrain_grid_state gs;
	uint8_t texel[4];
	float soil_lin[3];
	float mask = 0.0f;

	texel[0] = r;
	texel[1] = g;
	texel[2] = b;
	texel[3] = a;
	memset(&gs, 0, sizeof(gs));
	memset(gs.mat_to_base_tex, -1, sizeof(gs.mat_to_base_tex));
	gs.base_tex[0].mat = 0u;
	gs.base_tex[0].has_blend_a = has_blend_a ? 1u : 0u;
	gs.base_tex[0].valid = 1u;
	gs.base_tex[0].width = 1u;
	gs.base_tex[0].height = 1u;
	gs.base_tex[0].rgba = texel;
	gs.base_tex_count = 1u;
	gs.mat_to_base_tex[0] = 0;

	terrain_grid_sample_base(&gs, 0u, is_grass_name ? 1u : 0u, 0.5f, 0.5f, biome, 0.0f, soil_lin, &mask);
	return mask;
}

uint32_t xgpu_terrain_standalone_scatter_with_tex(const struct xgpu_terrain_mesh_output *bsp,
	const char *const *material_names, uint32_t biome,
	const struct xgpu_scenery_rock_footprint *rocks, uint32_t rock_count,
	uint16_t tex_mat, const uint8_t *tex_rgba, uint32_t tex_w, uint32_t tex_h, int tex_has_blend_a,
	const float eye[3], const float cam_fwd[3],
	struct xgpu_terrain_clutter_instance *out_insts, uint32_t max_insts,
	uint32_t out_proto_first[XGPU_TERRAIN_CLUTTER_PROTO_COUNT],
	uint32_t out_proto_count[XGPU_TERRAIN_CLUTTER_PROTO_COUNT])
{
	struct terrain_grid_state gs;
	uint32_t n;

	memset(&gs, 0, sizeof(gs));
	memset(gs.mat_to_base_tex, -1, sizeof(gs.mat_to_base_tex));
	terrain_grid_build(&gs, bsp, material_names, biome, rocks, rock_count);
	if (tex_rgba && tex_w > 0u && tex_h > 0u && tex_mat < 4096u)
	{
		size_t bytes = (size_t)tex_w * (size_t)tex_h * 4u;
		uint8_t *copy = (uint8_t *)malloc(bytes);
		if (copy)
		{
			memcpy(copy, tex_rgba, bytes);
			gs.base_tex[0].mat = tex_mat;
			gs.base_tex[0].has_blend_a = tex_has_blend_a ? 1u : 0u;
			gs.base_tex[0].valid = 1u;
			gs.base_tex[0].width = tex_w;
			gs.base_tex[0].height = tex_h;
			gs.base_tex[0].rgba = copy;
			gs.base_tex_count = 1u;
			gs.mat_to_base_tex[tex_mat] = 0;
		}
	}
	n = terrain_scatter_instances_core(&gs, eye, cam_fwd, out_insts, max_insts, out_proto_first, out_proto_count);
	terrain_grid_free(&gs);
	return n;
}

uint32_t xgpu_terrain_standalone_scatter(const struct xgpu_terrain_mesh_output *bsp,
	const char *const *material_names, uint32_t biome,
	const struct xgpu_scenery_rock_footprint *rocks, uint32_t rock_count,
	const float eye[3], const float cam_fwd[3],
	struct xgpu_terrain_clutter_instance *out_insts, uint32_t max_insts,
	uint32_t out_proto_first[XGPU_TERRAIN_CLUTTER_PROTO_COUNT],
	uint32_t out_proto_count[XGPU_TERRAIN_CLUTTER_PROTO_COUNT])
{
	return xgpu_terrain_standalone_scatter_with_tex(bsp, material_names, biome, rocks, rock_count,
		0u, NULL, 0u, 0u, 0, eye, cam_fwd, out_insts, max_insts, out_proto_first, out_proto_count);
}
#endif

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

int xgpu_vulkan_terrain_clutter_gpu_scatter_enabled(void)
{
	return xgpu_vulkan_terrain_clutter_enabled() &&
		terrain_env_enabled("HALO_SCENERY_CLUTTER_GPU_SCATTER");
}

int xgpu_vulkan_terrain_clutter_gpu_cull_enabled(void)
{
	return terrain_env_enabled("HALO_CLUTTER_GPU_CULL");
}

_Static_assert(TERRAIN_PVS_MASK_WORDS == PT_PVS_MASK_WORDS, "terrain PVS mask width matches pt_cluster_pvs");

static int clutter_gpu_get_grid_buffers(VkBuffer *out_tris_vk, VkBuffer *out_grid_vk,
	uint32_t *out_tri_ids_off, uint32_t *out_tri_count);

static void clutter_gpu_mark_grid_dirty(void);
static void clutter_gpu_mark_base_tex_dirty(void);
static void clutter_gpu_reset_static_buffers(void);
static void clutter_gpu_shutdown(void);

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

static int terrain_is_sep_char(char c)
{
	return c == '\0' || c == '/' || c == '_' || c == ' ' || c == '-' || c == '.';
}

static int terrain_has_token(const char *s, const char *tok)
{
	size_t tlen;
	const char *p;

	if (!s || !tok || !tok[0])
		return 0;
	tlen = strlen(tok);
	p = s;
	while ((p = strstr(p, tok)) != NULL)
	{
		int left_ok = (p == s) || terrain_is_sep_char(p[-1]);
		int right_ok = terrain_is_sep_char(p[tlen]);
		if (left_ok && right_ok)
			return 1;
		p += 1;
	}
	return 0;
}

/* Match flat glacial ice / frozen lake floor shaders (b40_cliff_ice*, sidewinder ice, glacier/frozen):
 * these MUST have 0.0 vertex displacement, 0.0 rock banking, and 0 clutter so frozen ponds stay mirror-flat! */
static int terrain_is_flat_ice_shader(const char *name)
{
	char folded[256];
	const char *slash, *leaf;

	if (!name || !name[0])
		return 0;
	terrain_fold_shader(name, folded, sizeof(folded));
	slash = strrchr(folded, '/');
	leaf = slash ? (slash + 1) : folded;
	if (strstr(leaf, "cliff_ice") != NULL || strcmp(leaf, "sidewinder ice") == 0 ||
		terrain_has_token(leaf, "ice") || terrain_has_token(leaf, "glacier") ||
		terrain_has_token(leaf, "glacial") || terrain_has_token(leaf, "frozen"))
		return 1;
	return 0;
}

#define TERRAIN_BSP_CACHE_MAX 8

struct terrain_bsp_cache_entry
{
	int valid;
	uint64_t lru_stamp;
	uint32_t bsp_id;
	uint32_t orig_corners_at;
	uint32_t orig_vertex_count;
	uint32_t orig_tri_count;
	uint32_t published_corners_at;
	uint32_t built_tri_count;
	uint32_t built_rock_count;
	int built_with_rocks;
	uint32_t built_mat_gen;
	uint32_t biome;
	struct xgpu_terrain_draw_group groups[XGPU_TERRAIN_MAX_GROUPS];
	uint32_t group_count;
	int16_t mat_to_group[4096];
	/* Per-BSP spatial ground grid geometry (map-wide base_tex lives in g_terrain.grid) */
	struct terrain_ground_tri *ground_tris;
	uint32_t ground_tri_count;
	float grid_min_x, grid_min_y, grid_cell_sz, grid_inv_cell_sz;
	uint32_t grid_w, grid_h, grid_total_refs;
	uint32_t *grid_offsets;
	uint32_t *grid_tri_ids;
	struct terrain_cell_cache_tag *grass_cache_tags;
	struct xgpu_terrain_clutter_instance *grass_cache_insts;
	struct terrain_cell_cache_tag *stone_cache_tags;
	struct xgpu_terrain_clutter_instance *stone_cache_insts;
	uint32_t cell_cache_gen;
	struct xgpu_scenery_rock_footprint rocks[XGPU_TERRAIN_MAX_ROCKS];
	uint32_t rock_count;
	uint8_t mat_used_ground[4096];
	uint32_t ground_cluster_mask[TERRAIN_PVS_MASK_WORDS];
	int has_ground_clusters;
	int has_untagged_ground;
	int has_water_z;
	float water_z;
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

	/* Mode 0 instanced clutter prototype draw descriptors (12 shared BLAS prototypes) */
	struct xgpu_terrain_clutter_proto_draw protos[XGPU_TERRAIN_CLUTTER_PROTO_COUNT];
	uint32_t inst_base_word;
	uint32_t inst_total_count;

	/* Spatial ground grid + map-wide decoded stage0 base textures */
	struct terrain_grid_state grid;
	int base_tex_inited;

	/* Per-BSP subdivided cache (cleared on full map reset, preserved across BSP switches) */
	struct terrain_bsp_cache_entry bsp_cache[TERRAIN_BSP_CACHE_MAX];
	uint64_t bsp_cache_stamp;

	/* Anchor hysteresis: recompute instance list on tight GPU threshold (0.85 wu), > 30 deg turn,
	 * + smooth travel-velocity lead, and view-weighted ultra-near micro-ring forward direction. */
	int anchor_valid;
	int scatter_dirty;
	float last_anchor_eye[3];
	int prev_eye_valid;
	float prev_eye[3];
	float vel_lead_xy[2];
	float cam_fwd_xy[2];
	int cam_fwd_valid;
	float last_anchor_fwd[2];
	int last_anchor_fwd_valid;
} g_terrain;

static void terrain_ensure_base_tex_init(void)
{
	if (!g_terrain.base_tex_inited)
	{
		memset(g_terrain.grid.mat_to_base_tex, -1, sizeof(g_terrain.grid.mat_to_base_tex));
		g_terrain.grid.base_tex_count = 0u;
		g_terrain.base_tex_inited = 1;
	}
}

static void terrain_bsp_cache_free_entry(struct terrain_bsp_cache_entry *e)
{
	if (!e)
		return;
	free(e->ground_tris);
	free(e->grid_offsets);
	free(e->grid_tri_ids);
	free(e->grass_cache_tags);
	free(e->grass_cache_insts);
	free(e->stone_cache_tags);
	free(e->stone_cache_insts);
	memset(e, 0, sizeof(*e));
}

static void terrain_bsp_cache_clear(void)
{
	int i;

	for (i = 0; i < TERRAIN_BSP_CACHE_MAX; i++)
		terrain_bsp_cache_free_entry(&g_terrain.bsp_cache[i]);
	g_terrain.bsp_cache_stamp = 0u;
}

static void terrain_bsp_cache_stash_current(void)
{
	int i, slot = -1;
	uint64_t oldest = UINT64_MAX;
	struct terrain_bsp_cache_entry *e;

	if (!g_terrain.built || !g_terrain.built_bsp_id || !g_terrain.published_corners_at ||
		!g_terrain.grid.ground_tri_count || !g_terrain.grid.ground_tris)
		return;

	for (i = 0; i < TERRAIN_BSP_CACHE_MAX; i++)
	{
		if (g_terrain.bsp_cache[i].valid && g_terrain.bsp_cache[i].bsp_id == g_terrain.built_bsp_id)
		{
			slot = i;
			break;
		}
		if (!g_terrain.bsp_cache[i].valid && slot < 0)
			slot = i;
	}
	if (slot < 0)
	{
		for (i = 0; i < TERRAIN_BSP_CACHE_MAX; i++)
		{
			if (g_terrain.bsp_cache[i].lru_stamp < oldest)
			{
				oldest = g_terrain.bsp_cache[i].lru_stamp;
				slot = i;
			}
		}
	}
	if (slot < 0)
		return;
	e = &g_terrain.bsp_cache[slot];
	terrain_bsp_cache_free_entry(e);
	e->valid = 1;
	e->lru_stamp = ++g_terrain.bsp_cache_stamp;
	e->bsp_id = g_terrain.built_bsp_id;
	e->orig_corners_at = g_terrain.built_corners_at;
	e->orig_vertex_count = g_terrain.orig_vertex_count;
	e->orig_tri_count = g_terrain.orig_tri_count;
	e->published_corners_at = g_terrain.published_corners_at;
	e->built_tri_count = g_terrain.built_tri_count;
	e->built_rock_count = g_terrain.built_rock_count;
	e->built_with_rocks = g_terrain.built_with_rocks;
	e->built_mat_gen = g_terrain.built_mat_gen;
	e->biome = g_terrain.biome;
	memcpy(e->groups, g_terrain.groups, sizeof(e->groups));
	e->group_count = g_terrain.group_count;
	memcpy(e->mat_to_group, g_terrain.mat_to_group, sizeof(e->mat_to_group));
	/* Transfer ownership of active BSP's spatial grid allocations in O(1) */
	e->ground_tris = g_terrain.grid.ground_tris;
	e->ground_tri_count = g_terrain.grid.ground_tri_count;
	e->grid_min_x = g_terrain.grid.grid_min_x;
	e->grid_min_y = g_terrain.grid.grid_min_y;
	e->grid_cell_sz = g_terrain.grid.grid_cell_sz;
	e->grid_inv_cell_sz = g_terrain.grid.grid_inv_cell_sz;
	e->grid_w = g_terrain.grid.grid_w;
	e->grid_h = g_terrain.grid.grid_h;
	e->grid_total_refs = g_terrain.grid.grid_total_refs;
	e->grid_offsets = g_terrain.grid.grid_offsets;
	e->grid_tri_ids = g_terrain.grid.grid_tri_ids;
	e->grass_cache_tags = g_terrain.grid.grass_cache_tags;
	e->grass_cache_insts = g_terrain.grid.grass_cache_insts;
	e->stone_cache_tags = g_terrain.grid.stone_cache_tags;
	e->stone_cache_insts = g_terrain.grid.stone_cache_insts;
	e->cell_cache_gen = g_terrain.grid.cell_cache_gen;
	memcpy(e->rocks, g_terrain.grid.rocks, sizeof(e->rocks));
	e->rock_count = g_terrain.grid.rock_count;
	memcpy(e->mat_used_ground, g_terrain.grid.mat_used_ground, sizeof(e->mat_used_ground));
	memcpy(e->ground_cluster_mask, g_terrain.grid.ground_cluster_mask, sizeof(e->ground_cluster_mask));
	e->has_ground_clusters = g_terrain.grid.has_ground_clusters;
	e->has_untagged_ground = g_terrain.grid.has_untagged_ground;
	e->has_water_z = g_terrain.grid.has_water_z;
	e->water_z = g_terrain.grid.water_z;

	g_terrain.grid.ground_tris = NULL;
	g_terrain.grid.grid_offsets = NULL;
	g_terrain.grid.grid_tri_ids = NULL;
	g_terrain.grid.grass_cache_tags = NULL;
	g_terrain.grid.grass_cache_insts = NULL;
	g_terrain.grid.stone_cache_tags = NULL;
	g_terrain.grid.stone_cache_insts = NULL;
	g_terrain.grid.ground_tri_count = 0u;
	g_terrain.grid.grid_w = 0u;
	g_terrain.grid.grid_h = 0u;
	g_terrain.grid.grid_total_refs = 0u;
	g_terrain.grid.rock_count = 0u;
	g_terrain.grid.has_ground_clusters = 0;
	g_terrain.grid.has_untagged_ground = 0;
	memset(g_terrain.grid.mat_used_ground, 0, sizeof(g_terrain.grid.mat_used_ground));
	memset(g_terrain.grid.ground_cluster_mask, 0, sizeof(g_terrain.grid.ground_cluster_mask));
}

static void terrain_free_ground_grid(void)
{
	terrain_grid_free(&g_terrain.grid);
	g_terrain.base_tex_inited = 1;
	g_terrain.anchor_valid = 0;
	g_terrain.scatter_dirty = 1;
	g_terrain.prev_eye_valid = 0;
	g_terrain.vel_lead_xy[0] = 0.0f;
	g_terrain.vel_lead_xy[1] = 0.0f;
	g_terrain.last_anchor_fwd_valid = 0;
	clutter_gpu_mark_grid_dirty();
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
	terrain_bsp_cache_clear();
	terrain_free_pristine();
	terrain_free_ground_grid();
	clutter_scan_stones_free(1);
	clutter_gpu_reset_static_buffers();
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
	g_terrain.inst_base_word = 0u;
	g_terrain.inst_total_count = 0u;
	g_terrain.prev_eye_valid = 0;
	g_terrain.vel_lead_xy[0] = 0.0f;
	g_terrain.vel_lead_xy[1] = 0.0f;
	memset(g_terrain.groups, 0, sizeof(g_terrain.groups));
	memset(g_terrain.protos, 0, sizeof(g_terrain.protos));
	memset(g_terrain.mat_to_group, -1, sizeof(g_terrain.mat_to_group));
}

void xgpu_vulkan_terrain_bsp_switch(void)
{
	terrain_ensure_base_tex_init();
	terrain_bsp_cache_stash_current();
	terrain_free_pristine();
	terrain_grid_free_geom(&g_terrain.grid);
	g_terrain.anchor_valid = 0;
	g_terrain.scatter_dirty = 1;
	g_terrain.prev_eye_valid = 0;
	g_terrain.vel_lead_xy[0] = 0.0f;
	g_terrain.vel_lead_xy[1] = 0.0f;
	g_terrain.last_anchor_fwd_valid = 0;
	clutter_gpu_mark_grid_dirty();
	g_terrain.built = 0;
	g_terrain.built_with_rocks = 0;
	g_terrain.built_bsp_id = 0u;
	g_terrain.built_corners_at = 0u;
	g_terrain.built_tri_count = 0u;
	g_terrain.built_rock_count = 0u;
	g_terrain.built_mat_gen = 0u;
	g_terrain.published_corners_at = 0u;
	g_terrain.group_count = 0u;
	g_terrain.inst_base_word = 0u;
	g_terrain.inst_total_count = 0u;
	g_terrain.prev_eye_valid = 0;
	g_terrain.vel_lead_xy[0] = 0.0f;
	g_terrain.vel_lead_xy[1] = 0.0f;
	memset(g_terrain.groups, 0, sizeof(g_terrain.groups));
	memset(g_terrain.mat_to_group, -1, sizeof(g_terrain.mat_to_group));
}

int xgpu_vulkan_terrain_try_restore_bsp(uint32_t bsp_id, uint32_t corners_at, uint32_t mat_gen,
	uint32_t *out_biome)
{
	int i;

	if (!bsp_id || !corners_at)
		return 0;
	if (g_terrain.built && g_terrain.built_bsp_id == bsp_id &&
		g_terrain.published_corners_at == corners_at && g_terrain.built_mat_gen == mat_gen)
	{
		if (out_biome)
			*out_biome = g_terrain.biome;
		return 1;
	}
	for (i = 0; i < TERRAIN_BSP_CACHE_MAX; i++)
	{
		struct terrain_bsp_cache_entry *e = &g_terrain.bsp_cache[i];

		if (!e->valid || e->bsp_id != bsp_id || e->published_corners_at != corners_at ||
			e->built_mat_gen != mat_gen)
			continue;

		terrain_ensure_base_tex_init();
		terrain_free_pristine();
		terrain_grid_free_geom(&g_terrain.grid);

		g_terrain.orig_bsp_id = e->bsp_id;
		g_terrain.orig_corners_at = e->orig_corners_at;
		g_terrain.orig_vertex_count = e->orig_vertex_count;
		g_terrain.orig_tri_count = e->orig_tri_count;
		g_terrain.built = 1;
		g_terrain.built_with_rocks = e->built_with_rocks;
		g_terrain.built_bsp_id = e->bsp_id;
		g_terrain.built_corners_at = e->orig_corners_at;
		g_terrain.built_tri_count = e->built_tri_count;
		g_terrain.built_rock_count = e->built_rock_count;
		g_terrain.built_mat_gen = e->built_mat_gen;
		g_terrain.published_corners_at = e->published_corners_at;
		g_terrain.biome = e->biome;
		memcpy(g_terrain.groups, e->groups, sizeof(g_terrain.groups));
		g_terrain.group_count = e->group_count;
		memcpy(g_terrain.mat_to_group, e->mat_to_group, sizeof(g_terrain.mat_to_group));

		g_terrain.grid.biome = e->biome;
		g_terrain.grid.ground_tris = e->ground_tris;
		g_terrain.grid.ground_tri_count = e->ground_tri_count;
		g_terrain.grid.grid_min_x = e->grid_min_x;
		g_terrain.grid.grid_min_y = e->grid_min_y;
		g_terrain.grid.grid_cell_sz = e->grid_cell_sz;
		g_terrain.grid.grid_inv_cell_sz = e->grid_inv_cell_sz;
		g_terrain.grid.grid_w = e->grid_w;
		g_terrain.grid.grid_h = e->grid_h;
		g_terrain.grid.grid_total_refs = e->grid_total_refs;
		g_terrain.grid.grid_offsets = e->grid_offsets;
		g_terrain.grid.grid_tri_ids = e->grid_tri_ids;
		g_terrain.grid.grass_cache_tags = e->grass_cache_tags;
		g_terrain.grid.grass_cache_insts = e->grass_cache_insts;
		g_terrain.grid.stone_cache_tags = e->stone_cache_tags;
		g_terrain.grid.stone_cache_insts = e->stone_cache_insts;
		g_terrain.grid.cell_cache_gen = e->cell_cache_gen;
		memcpy(g_terrain.grid.rocks, e->rocks, sizeof(g_terrain.grid.rocks));
		g_terrain.grid.rock_count = e->rock_count;
		memcpy(g_terrain.grid.mat_used_ground, e->mat_used_ground, sizeof(g_terrain.grid.mat_used_ground));
		memcpy(g_terrain.grid.ground_cluster_mask, e->ground_cluster_mask, sizeof(g_terrain.grid.ground_cluster_mask));
		g_terrain.grid.has_ground_clusters = e->has_ground_clusters;
		g_terrain.grid.has_untagged_ground = e->has_untagged_ground;
		g_terrain.grid.has_water_z = e->has_water_z;
		g_terrain.grid.water_z = e->water_z;

		memset(e, 0, sizeof(*e));
		g_terrain.anchor_valid = 0;
		g_terrain.scatter_dirty = 1;
		g_terrain.last_anchor_fwd_valid = 0;
		g_terrain.inst_base_word = 0u;
		g_terrain.inst_total_count = 0u;
		clutter_gpu_mark_grid_dirty();
		if (out_biome)
			*out_biome = g_terrain.biome;
		return 1;
	}
	return 0;
}

static void terrain_build_ground_grid(const struct xgpu_terrain_mesh_output *bsp,
	const char *const *mat_names, const struct xgpu_scenery_rock_footprint *rocks, uint32_t rock_count)
{
	terrain_ensure_base_tex_init();
	terrain_grid_build(&g_terrain.grid, bsp, mat_names, g_terrain.biome, rocks, rock_count);
	g_terrain.anchor_valid = 0;
	g_terrain.scatter_dirty = 1;
	g_terrain.prev_eye_valid = 0;
	g_terrain.vel_lead_xy[0] = 0.0f;
	g_terrain.vel_lead_xy[1] = 0.0f;
	g_terrain.last_anchor_fwd_valid = 0;
	clutter_gpu_mark_grid_dirty();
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
	g_terrain.inst_total_count = 0u;
	g_terrain.inst_base_word = 0u;
}

int xgpu_vulkan_terrain_shader_shapes(const char *name)
{
	char folded[256];

	if (!name || !name[0])
		return 0;
	if (xgpu_vulkan_scenery_is_ground_shader(name))
		return 1;
	terrain_fold_shader(name, folded, sizeof(folded));
	return strstr(folded, "water") != NULL || strstr(folded, "ocean") != NULL;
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
		/* Frozen lakes / glacial ice floors MUST remain 100% flat (0 displacement, 0 banking, 0 clutter) */
		mat_is_ground[m] = (nm && nm[0] && xgpu_vulkan_scenery_is_ground_shader(nm) &&
			!terrain_is_flat_ice_shader(nm)) ? 1u : 0u;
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
	in.target_edge = (biome == XGPU_SCENERY_ROCK_BEACH) ? TERRAIN_BEACH_DEFAULT_EDGE : TERRAIN_DEFAULT_EDGE;
	in.max_ground_tris = TERRAIN_DEFAULT_MAX_TRIS;
	/* Auto-detect horizontal ocean / water plane elevation from BSP water shader triangles */
	{
		uint8_t mat_is_water[4096];
		double water_z_sum = 0.0;
		uint32_t water_z_n = 0u, t;

		for (m = 0u; m < 4096u; m++)
		{
			char folded[256];
			mat_is_water[m] = 0u;
			if (!mat_names[m])
				continue;
			terrain_fold_shader(mat_names[m], folded, sizeof(folded));
			if (strstr(folded, "water") || strstr(folded, "ocean"))
				mat_is_water[m] = 1u;
		}
		for (t = 0u; t < g_terrain.orig_tri_count; t++)
		{
			uint16_t tm = g_terrain.orig_tri_materials[t];
			if (tm < 4096u && mat_is_water[tm])
			{
				uint32_t i0 = g_terrain.orig_indices[t * 3u + 0u];
				uint32_t i1 = g_terrain.orig_indices[t * 3u + 1u];
				uint32_t i2 = g_terrain.orig_indices[t * 3u + 2u];
				if (i0 < g_terrain.orig_vertex_count &&
					i1 < g_terrain.orig_vertex_count &&
					i2 < g_terrain.orig_vertex_count)
				{
					float z0 = g_terrain.orig_positions[i0 * 3u + 2u];
					float z1 = g_terrain.orig_positions[i1 * 3u + 2u];
					float z2 = g_terrain.orig_positions[i2 * 3u + 2u];
					float zmin = fminf(z0, fminf(z1, z2));
					float zmax = fmaxf(z0, fmaxf(z1, z2));
					if (zmax - zmin < 0.08f)
					{
						water_z_sum += (double)(z0 + z1 + z2) * (1.0 / 3.0);
						water_z_n++;
					}
				}
			}
		}
		if (water_z_n > 0u)
		{
			in.has_water_z = 1;
			in.water_z = (float)(water_z_sum / (double)water_z_n);
		}
	}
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
	g_terrain.grid.has_water_z = in.has_water_z;
	g_terrain.grid.water_z = in.water_z;

	if (out_clutter && xgpu_vulkan_terrain_clutter_enabled())
	{
		(void)xgpu_terrain_generate_clutter(out_bsp, mat_names, biome,
			rocks, rock_count, TERRAIN_CLUTTER_MAX_TRIS, out_clutter);
	}

	host_logf(HOST_LOG_INFO,
		"vulkan: terrain bsp %u biome=%u rocks=%u edge=%.2f: %u -> %u tris (%u ground, %u grid_tris), %u -> %u verts",
		bsp_id, biome, rock_count, (double)out_bsp->used_target_edge,
		g_terrain.orig_tri_count, out_bsp->tri_count, out_bsp->ground_tri_count,
		g_terrain.grid.ground_tri_count,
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

void xgpu_vulkan_terrain_publish_proto(uint32_t proto_id,
	const struct xgpu_terrain_clutter_proto_draw *draw, uint32_t biome)
{
	if (proto_id >= XGPU_TERRAIN_CLUTTER_PROTO_COUNT)
		return;
	if (draw)
	{
		uint32_t prev_first = g_terrain.protos[proto_id].first_inst;
		uint32_t prev_count = g_terrain.protos[proto_id].inst_count;
		g_terrain.protos[proto_id] = *draw;
		g_terrain.protos[proto_id].first_inst = prev_first;
		g_terrain.protos[proto_id].inst_count = prev_count;
	}
	else
	{
		memset(&g_terrain.protos[proto_id], 0, sizeof(g_terrain.protos[proto_id]));
	}
	g_terrain.biome = biome;
}

void xgpu_vulkan_terrain_publish_instances(uint32_t inst_base_word,
	const uint32_t proto_first[XGPU_TERRAIN_CLUTTER_PROTO_COUNT],
	const uint32_t proto_count[XGPU_TERRAIN_CLUTTER_PROTO_COUNT],
	uint32_t total_insts, uint32_t biome)
{
	uint32_t p;

	g_terrain.inst_base_word = inst_base_word;
	g_terrain.inst_total_count = total_insts;
	g_terrain.biome = biome;
	for (p = 0u; p < XGPU_TERRAIN_CLUTTER_PROTO_COUNT; p++)
	{
		g_terrain.protos[p].first_inst = proto_first ? proto_first[p] : 0u;
		g_terrain.protos[p].inst_count = proto_count ? proto_count[p] : 0u;
	}
}

int xgpu_vulkan_terrain_clutter_ready(uint32_t *out_biome)
{
	if (out_biome)
		*out_biome = g_terrain.biome;
	return (xgpu_vulkan_terrain_clutter_enabled() && g_terrain.built &&
		g_terrain.grid.ground_tri_count > 0u && g_terrain.grid.grid_offsets != NULL) ? 1 : 0;
}

static uint32_t g_terrain_drape_grid_gen = 1u;

int xgpu_vulkan_terrain_has_ground_grid(void)
{
	return (g_terrain.built && g_terrain.grid.ground_tri_count > 0u &&
		g_terrain.grid.grid_offsets != NULL && g_terrain.grid.grid_w > 0u &&
		g_terrain.grid.grid_h > 0u) ? 1 : 0;
}

uint32_t xgpu_vulkan_terrain_ground_grid_gen(void)
{
	return xgpu_vulkan_terrain_has_ground_grid() ? g_terrain_drape_grid_gen : 0u;
}

/* Inline helper: evaluate displaced ground triangle at (px, py) within vertical tolerance. */
static inline int terrain_drape_eval_tri(const struct terrain_ground_tri *gt,
	float px, float py, float z_ref, float max_dz, float *out_z, float *out_nz, float *out_adz)
{
	float rx, ry, bu, bv, z, adz;

	if (px < gt->x0 - 1.0e-4f || px > gt->x1 + 1.0e-4f ||
		py < gt->y0 - 1.0e-4f || py > gt->y1 + 1.0e-4f)
		return 0;
	rx = px - gt->p0[0];
	ry = py - gt->p0[1];
	bu = rx * gt->e2y_inv - ry * gt->e2x_inv;
	if (bu < -1.0e-4f || bu > 1.0001f)
		return 0;
	bv = gt->e1x_inv * ry - gt->e1y_inv * rx;
	if (bv < -1.0e-4f || bu + bv > 1.0001f)
		return 0;
	if (bu < 0.0f) bu = 0.0f;
	if (bv < 0.0f) bv = 0.0f;
	if (bu + bv > 1.0f)
	{
		float inv_s = 1.0f / (bu + bv);
		bu *= inv_s;
		bv *= inv_s;
	}
	z = gt->p0[2] + bu * gt->dz1 + bv * gt->dz2;
	adz = fabsf(z - z_ref);
	if (adz > max_dz)
		return 0;
	*out_z = z;
	*out_nz = gt->fn[2];
	*out_adz = adz;
	return 1;
}

/* Query exact displaced terrain surface Z at world (px, py) closest to retail BSP
 * reference z_ref within vertical tolerance max_dz, with O(1) last-hit triangle fast path
 * and single-sheet early exit. When out_single_tri is non-NULL, writes the unique
 * non-overhang ground triangle index (or UINT32_MAX if the triangle has overhangs / missed). */
int xgpu_vulkan_terrain_drape_point_hint(float px, float py, float z_ref, float max_dz,
	float *out_z, float *out_nz, uint32_t *hint_tri_io, uint32_t *out_single_tri)
{
	const struct terrain_grid_state *gs = &g_terrain.grid;
	uint32_t hint_id = hint_tri_io ? *hint_tri_io : UINT32_MAX;
	int32_t cx, cy;
	uint32_t ci, start, end, k;
	int found = 0;
	float best_abs_dz = max_dz;
	float best_z = z_ref;
	float best_nz = 1.0f;
	uint32_t best_tri = UINT32_MAX;

	if (out_single_tri)
		*out_single_tri = UINT32_MAX;
	if (!g_terrain.built || !gs->ground_tri_count || !gs->grid_offsets || !gs->grid_w || !gs->grid_h)
		return 0;

	/* Fast path: spatial coherence hits the previous non-overhang triangle with ZERO grid lookup. */
	if (hint_id < gs->ground_tri_count)
	{
		const struct terrain_ground_tri *cached = &gs->ground_tris[hint_id];
		float z, nz, adz;

		if (!cached->has_overhang && terrain_drape_eval_tri(cached, px, py, z_ref, max_dz, &z, &nz, &adz))
		{
			if (out_z) *out_z = z;
			if (out_nz) *out_nz = nz;
			if (out_single_tri) *out_single_tri = hint_id;
			return 1;
		}
	}

	cx = (int32_t)floorf((px - gs->grid_min_x) * gs->grid_inv_cell_sz);
	cy = (int32_t)floorf((py - gs->grid_min_y) * gs->grid_inv_cell_sz);
	if (cx < 0 || cy < 0 || cx >= (int32_t)gs->grid_w || cy >= (int32_t)gs->grid_h)
		return 0;
	ci = (uint32_t)cy * gs->grid_w + (uint32_t)cx;
	start = gs->grid_offsets[ci];
	end = gs->grid_offsets[ci + 1u];

	for (k = start; k < end; k++)
	{
		uint32_t tid = gs->grid_tri_ids[k];
		const struct terrain_ground_tri *gt = &gs->ground_tris[tid];
		float z, nz, adz;

		if (tid == hint_id && !gt->has_overhang)
			continue;
		if (!terrain_drape_eval_tri(gt, px, py, z_ref, best_abs_dz, &z, &nz, &adz))
			continue;
		if (!gt->has_overhang)
		{
			if (hint_tri_io) *hint_tri_io = tid;
			if (out_z) *out_z = z;
			if (out_nz) *out_nz = nz;
			if (out_single_tri) *out_single_tri = tid;
			return 1;
		}
		best_abs_dz = adz;
		best_z = z;
		best_nz = nz;
		best_tri = tid;
		found = 1;
	}
	if (!found)
		return 0;
	if (hint_tri_io && best_tri != UINT32_MAX)
		*hint_tri_io = best_tri;
	if (out_z)
		*out_z = best_z;
	if (out_nz)
		*out_nz = best_nz;
	return 1;
}

int xgpu_vulkan_terrain_drape_point(float px, float py, float z_ref, float max_dz,
	float *out_z, float *out_nz)
{
	return xgpu_vulkan_terrain_drape_point_hint(px, py, z_ref, max_dz, out_z, out_nz, NULL, NULL);
}

uint32_t xgpu_vulkan_terrain_missing_base_mats(uint16_t *out_mats, uint32_t max_out)
{
	uint32_t m, n = 0u;

	if (!out_mats || !max_out || g_terrain.grid.base_tex_count >= TERRAIN_MAX_BASE_TEX)
		return 0u;
	for (m = 0u; m < 4096u && n < max_out; m++)
	{
		if (g_terrain.grid.mat_used_ground[m] && g_terrain.grid.mat_to_base_tex[m] < 0)
			out_mats[n++] = (uint16_t)m;
	}
	return n;
}

static float terrain_grid_grass_ratio(const struct terrain_grid_state *gs)
{
	double sum = 0.0;
	uint32_t i, used = 0u, fallback_n = 0u;
	double fallback_sum = 0.0;

	if (!gs || gs->base_tex_count == 0u)
		return -1.0f;
	for (i = 0u; i < gs->base_tex_count && i < TERRAIN_MAX_BASE_TEX; i++)
	{
		const struct terrain_base_tex_entry *e = &gs->base_tex[i];
		if (!e->valid)
			continue;
		fallback_sum += (double)e->grass_coverage;
		fallback_n++;
		if (e->mat < 4096u && gs->mat_used_ground[e->mat])
		{
			sum += (double)e->grass_coverage;
			used++;
		}
	}
	if (used > 0u)
		return (float)(sum / (double)used);
	if (fallback_n > 0u)
		return (float)(fallback_sum / (double)fallback_n);
	return -1.0f;
}

void xgpu_vulkan_terrain_set_base_tex(uint16_t mat, const uint8_t *rgba,
	uint32_t width, uint32_t height, int has_blend_a)
{
	struct terrain_base_tex_entry *e;
	uint8_t *copy;
	size_t bytes, px_count, p;
	double grass_sum = 0.0;

	if (mat >= 4096u || !rgba || !width || !height || width > 1024u || height > 1024u)
		return;
	if (g_terrain.grid.mat_to_base_tex[mat] >= 0)
		return;
	if (g_terrain.grid.base_tex_count >= TERRAIN_MAX_BASE_TEX)
		return;
	px_count = (size_t)width * (size_t)height;
	bytes = px_count * 4u;
	copy = (uint8_t *)malloc(bytes);
	if (!copy)
		return;
	memcpy(copy, rgba, bytes);
	for (p = 0u; p < px_count; p++)
	{
		const uint8_t *px = rgba + p * 4u;
		float r = (float)px[0] * (1.0f / 255.0f);
		float g = (float)px[1] * (1.0f / 255.0f);
		float b = (float)px[2] * (1.0f / 255.0f);
		float rl = r * r * (0.82f + 0.18f * r);
		float gl = g * g * (0.82f + 0.18f * g);
		float bl = b * b * (0.82f + 0.18f * b);
		float max_rb = fmaxf(rl, bl);
		float g_ratio = gl / fmaxf(max_rb, 0.008f);
		float gdom = terrain_smoothstep(1.03f, 1.18f, g_ratio) *
			terrain_smoothstep(0.003f, 0.016f, gl - max_rb);
		if (has_blend_a)
		{
			float blend_g = terrain_smoothstep(0.22f, 0.62f, (float)(255u - px[3]) * (1.0f / 255.0f));
			float chroma_ok = terrain_smoothstep(0.68f, 1.08f, g_ratio) *
				terrain_smoothstep(0.002f, 0.016f, gl - bl * 1.15f);
			grass_sum += (double)terrain_clampf(fmaxf(blend_g * chroma_ok, gdom), 0.0f, 1.0f);
		}
		else
		{
			grass_sum += (double)gdom;
		}
	}
	e = &g_terrain.grid.base_tex[g_terrain.grid.base_tex_count];
	e->mat = mat;
	e->has_blend_a = has_blend_a ? 1u : 0u;
	e->valid = 1u;
	e->width = width;
	e->height = height;
	e->grass_coverage = px_count ? (float)(grass_sum / (double)px_count) : 0.0f;
	e->rgba = copy;
	g_terrain.grid.mat_to_base_tex[mat] = (int8_t)g_terrain.grid.base_tex_count;
	g_terrain.grid.base_tex_count++;
	terrain_grid_invalidate_cache(&g_terrain.grid);
	/* Force one-shot re-scatter with exact stage0 dirt-vs-grass alpha mask & adaptive budget */
	g_terrain.scatter_dirty = 1;
	clutter_gpu_mark_base_tex_dirty();
}

int xgpu_vulkan_terrain_update_instances(const float eye[3], const float cam_fwd[3],
	struct xgpu_terrain_clutter_instance *out_insts, uint32_t max_insts,
	uint32_t *out_count,
	uint32_t out_proto_first[XGPU_TERRAIN_CLUTTER_PROTO_COUNT],
	uint32_t out_proto_count[XGPU_TERRAIN_CLUTTER_PROTO_COUNT])
{
	uint32_t count;

	if (!eye || !out_insts || !max_insts || !out_count || !xgpu_vulkan_terrain_clutter_ready(NULL))
		return 0;
	if (!isfinite(eye[0]) || !isfinite(eye[1]))
		return 0;

	/* 0.00 ms steady-state fast path: skip completely while camera stays within anchor hysteresis */
	if (!g_terrain.scatter_dirty && g_terrain.anchor_valid)
	{
		float dx = eye[0] - g_terrain.last_anchor_eye[0];
		float dy = eye[1] - g_terrain.last_anchor_eye[1];
		float dz = eye[2] - g_terrain.last_anchor_eye[2];
		if (dx * dx + dy * dy <= XGPU_TERRAIN_CLUTTER_ANCHOR_HYST * XGPU_TERRAIN_CLUTTER_ANCHOR_HYST &&
			fabsf(dz) <= XGPU_TERRAIN_CLUTTER_ANCHOR_HYST_Z)
			return 0;
	}

	g_terrain.last_anchor_eye[0] = eye[0];
	g_terrain.last_anchor_eye[1] = eye[1];
	g_terrain.last_anchor_eye[2] = eye[2];
	g_terrain.anchor_valid = 1;
	g_terrain.scatter_dirty = 0;

	count = terrain_scatter_instances_core(&g_terrain.grid, eye, cam_fwd,
		out_insts, max_insts, out_proto_first, out_proto_count);
	*out_count = count;
	return 1;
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

uint32_t xgpu_vulkan_terrain_clutter_protos(const struct xgpu_terrain_clutter_proto_draw **out_protos,
	uint32_t *out_inst_base_word, uint32_t *out_biome)
{
	if (out_protos)
		*out_protos = g_terrain.protos;
	if (out_inst_base_word)
		*out_inst_base_word = g_terrain.inst_base_word;
	if (out_biome)
		*out_biome = g_terrain.biome;
	return (g_terrain.inst_base_word && g_terrain.inst_total_count > 0u) ? XGPU_TERRAIN_CLUTTER_PROTO_COUNT : 0u;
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
	float roughs[4] = { 0.82f, 0.46f, 0.48f, 0.84f };
	float refls[4]  = { 0.032f, 0.045f, 0.030f, 0.032f };
	float colors[4][3] = {
		{ 0.48f, 0.43f, 0.36f }, /* 4080 pebble / snow crust */
		{ 0.80f, 0.74f, 0.64f }, /* 4081 shell / glacial ice / obsidian */
		{ 0.14f, 0.24f, 0.06f }, /* 4082 grass / fern / scrub */
		{ 0.16f, 0.17f, 0.19f }, /* 4083 scree / driftwood / frost slate / basalt */
	};
	uint32_t k;

	if (biome == XGPU_SCENERY_ROCK_BEACH)
	{
		colors[0][0] = 0.54f; colors[0][1] = 0.50f; colors[0][2] = 0.43f;
		colors[3][0] = 0.44f; colors[3][1] = 0.39f; colors[3][2] = 0.32f; /* driftwood */
		roughs[0] = 0.56f; roughs[3] = 0.86f;
	}
	else if (biome == XGPU_SCENERY_ROCK_DESERT)
	{
		colors[0][0] = 0.42f; colors[0][1] = 0.31f; colors[0][2] = 0.21f;
		colors[2][0] = 0.14f; colors[2][1] = 0.22f; colors[2][2] = 0.055f;
		colors[3][0] = 0.38f; colors[3][1] = 0.28f; colors[3][2] = 0.19f;
	}
	else if (biome == XGPU_SCENERY_ROCK_FOREST)
	{
		colors[0][0] = 0.22f; colors[0][1] = 0.26f; colors[0][2] = 0.19f; /* mossy stone */
		colors[2][0] = 0.10f; colors[2][1] = 0.25f; colors[2][2] = 0.055f;
		colors[3][0] = 0.14f; colors[3][1] = 0.11f; colors[3][2] = 0.07f; /* root/bark */
		roughs[0] = 0.72f; roughs[3] = 0.88f;
	}
	else if (biome == XGPU_SCENERY_ROCK_SNOW)
	{
		colors[0][0] = 0.76f; colors[0][1] = 0.82f; colors[0][2] = 0.90f; /* snow crust ridge */
		colors[1][0] = 0.62f; colors[1][1] = 0.82f; colors[1][2] = 0.95f; /* glacial ice shard */
		colors[3][0] = 0.15f; colors[3][1] = 0.18f; colors[3][2] = 0.23f; /* frost-rimed slate */
		roughs[0] = 0.52f; roughs[1] = 0.20f; roughs[3] = 0.76f;
		refls[0] = 0.036f; refls[1] = 0.048f; refls[3] = 0.034f;
	}
	else /* VOLCANIC */
	{
		colors[0][0] = 0.09f; colors[0][1] = 0.085f; colors[0][2] = 0.09f; /* cinder */
		colors[1][0] = 0.05f; colors[1][1] = 0.048f; colors[1][2] = 0.06f; /* obsidian */
		colors[3][0] = 0.08f; colors[3][1] = 0.078f; colors[3][2] = 0.084f; /* basalt */
		roughs[1] = 0.24f; roughs[3] = 0.82f;
		refls[1] = 0.052f;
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

/* ---------- Wave 3D: Mode 2 (HALO_PT_VISBUF=1) D3D8-free GPU-indirect clutter pass */

#define CLUTTER_M2_POOLS         8
#define CLUTTER_M2_POOL_SETS     16
#define CLUTTER_M2_DS_VIEWS      8
#define CLUTTER_M2_DROPPED_MOST  16
#define CLUTTER_M2_RING          4u
#define CLUTTER_M2_INDIRECT_STRIDE 256u
#define CLUTTER_M2_VISIBLE_STRIDE  (XGPU_TERRAIN_CLUTTER_MAX_INSTANCES * (uint32_t)sizeof(uint32_t))

#define CLUTTER_M2_FUNCTIONS(F) \
	F(vkCreateDescriptorSetLayout) F(vkDestroyDescriptorSetLayout) \
	F(vkCreatePipelineLayout) F(vkDestroyPipelineLayout) \
	F(vkCreateDescriptorPool) F(vkDestroyDescriptorPool) F(vkResetDescriptorPool) \
	F(vkAllocateDescriptorSets) F(vkUpdateDescriptorSets) \
	F(vkCreateComputePipelines) F(vkCreateGraphicsPipelines) F(vkDestroyPipeline) \
	F(vkCreateImageView) F(vkDestroyImageView) \
	F(vkCmdBindPipeline) F(vkCmdBindDescriptorSets) \
	F(vkCmdDispatch) F(vkCmdUpdateBuffer) F(vkCmdPipelineBarrier) \
	F(vkCmdBeginRendering) F(vkCmdEndRendering) \
	F(vkCmdSetViewport) F(vkCmdSetScissor) F(vkCmdDrawIndirect)

/* Matches ClutterMode2UBO (std140) in lt2_clutter_cull.comp (55 vec4 = 880 bytes);
 * first 46 vec4 (736 bytes) stay bit-identical for lt2_clutter_draw.{vert,frag}. */
struct clutter_mode2_ubo
{
	float world_to_clip[4][4];
	float prev_world_to_clip[4][4];
	float frustum[6][4];
	float cam_eye_time[4];
	float bend_spheres[4][4];
	float fade_params[4];
	uint32_t trail_meta[4];
	uint32_t proto_meta[XGPU_TERRAIN_CLUTTER_PROTO_COUNT][4];
	uint32_t proto_extra[XGPU_TERRAIN_CLUTTER_PROTO_COUNT][4];
	uint32_t global_meta[4];
	/* Wave 15C: GPU PVS cluster + current-frame depth occlusion culling (lt2_clutter_cull.comp only) */
	float cull_viewport[4];
	int32_t cull_rect[4];
	float cull_grid_origin[4];
	uint32_t cull_grid_dims[4];
	uint32_t cull_meta[4];
	uint32_t pvs_mask[TERRAIN_PVS_MASK_WORDS];
};
_Static_assert(sizeof(struct clutter_mode2_ubo) == 55u * 16u, "clutter_mode2_ubo 880 bytes");

#define CLUTTER_M2_CULL_FLAG_PVS_ACTIVE (1u << 0u)
#define CLUTTER_M2_CULL_FLAG_SKY_CULLED (1u << 1u)
#define CLUTTER_M2_CULL_FLAG_DEPTH_OCCL (1u << 2u)

/* Select GPU-tier-aware outer grass scatter/fade radii.
 * With per-cell stochastic dropout filtering in lt2_clutter_scatter.comp (d_anchor <= r_cell_zero + 2.0),
 * discrete RT GPUs extend Tier 0 sparse canopy grass smoothly out to 36.0 wu (~110m; 38.0 wu scatter)
 * and integrated GPUs to 26.0 wu (~79m; 28.0 wu scatter) while keeping total scattered instances strictly
 * inside every prototype cap and reducing drawn triangle load via per-blade stochastic thinning.
 * When GPU scatter is disabled (CPU fallback scatters to R_OUTER_SCATTER = 23.0 wu), clamp to 23/21 wu
 * to preserve the strict pop-free invariant (R_SCATTER - ANCHOR_HYST > R_ZERO). */
static void clutter_gpu_tier_radii(float *out_outer_scatter, float *out_outer_zero, float *out_mid_zero)
{
	struct xgpu_vulkan_capabilities caps;
	int gpu_scatter = xgpu_vulkan_terrain_clutter_gpu_scatter_enabled();
	int discrete;

	xgpu_vulkan_capabilities(&caps);
	discrete = (caps.pt_recommended != 0);
	if (!gpu_scatter)
	{
		if (out_outer_scatter)
			*out_outer_scatter = XGPU_TERRAIN_CLUTTER_R_OUTER_SCATTER;
		if (out_outer_zero)
			*out_outer_zero = XGPU_TERRAIN_CLUTTER_R_OUTER_ZERO;
		if (out_mid_zero)
			*out_mid_zero = XGPU_TERRAIN_CLUTTER_R_INNER_ZERO;
		return;
	}
	if (out_outer_scatter)
		*out_outer_scatter = discrete ? 50.40f : 44.40f;
	if (out_outer_zero)
		*out_outer_zero = discrete ? 48.00f : 42.00f;
	if (out_mid_zero)
		*out_mid_zero = discrete ? 22.50f : 19.50f;
}

/* Squared horizontal distance from eye.xy to the active BSP's ground spatial grid AABB
 * (0.0f when inside or if eye/grid is unavailable). */
static float terrain_grid_xy_dist2(const float eye[3])
{
	float min_x, min_y, max_x, max_y, dx = 0.0f, dy = 0.0f;

	if (!eye || !isfinite(eye[0]) || !isfinite(eye[1]) ||
		g_terrain.grid.grid_w == 0u || g_terrain.grid.grid_h == 0u ||
		!(g_terrain.grid.grid_cell_sz > 0.0f))
		return 0.0f;

	min_x = g_terrain.grid.grid_min_x;
	min_y = g_terrain.grid.grid_min_y;
	max_x = min_x + (float)g_terrain.grid.grid_w * g_terrain.grid.grid_cell_sz;
	max_y = min_y + (float)g_terrain.grid.grid_h * g_terrain.grid.grid_cell_sz;

	if (eye[0] < min_x)
		dx = min_x - eye[0];
	else if (eye[0] > max_x)
		dx = eye[0] - max_x;
	if (eye[1] < min_y)
		dy = min_y - eye[1];
	else if (eye[1] > max_y)
		dy = eye[1] - max_y;
	return dx * dx + dy * dy;
}

/* In BIOME_SNOW, both CPU and GPU clutter scatter strictly emit frost-slate cobbles when
 * rock_talus > 0.42 (within rock.radius + 2.0 wu of a grounded rock). Returns 1 if any
 * grounded rock is close enough for clutter to spawn/survive radius culling, else 0. */
static int terrain_snow_has_near_rock(const float eye[3], float max_stone_r)
{
	uint32_t r;

	if (g_terrain.grid.rock_count == 0u)
		return 0;
	if (!eye || !isfinite(eye[0]) || !isfinite(eye[1]))
		return 1;
	for (r = 0u; r < g_terrain.grid.rock_count; r++)
	{
		float reach = max_stone_r + g_terrain.grid.rocks[r].radius + 2.50f;
		float dx = eye[0] - g_terrain.grid.rocks[r].cx;
		float dy = eye[1] - g_terrain.grid.rocks[r].cy;

		if (dx * dx + dy * dy <= reach * reach)
			return 1;
	}
	return 0;
}

/* Query live camera BSP PVS visibility for clutter.
 * Returns 1 if clutter may be visible (including all conservative fallbacks when PVS is
 * unavailable/invalid/outside BSP), or 0 when geometry/PVS proves zero clutter can be seen. */
static int terrain_query_camera_pvs(const float eye[3], uint32_t out_mask[TERRAIN_PVS_MASK_WORDS],
	uint32_t *out_cluster_count, int *out_pvs_active, int *out_sky_culled)
{
	uint32_t mask[TERRAIN_PVS_MASK_WORDS];
	uint32_t w, pvs_count = 0u;
	int pvs_active = 0, sky_culled = 0;

	for (w = 0u; w < TERRAIN_PVS_MASK_WORDS; w++)
		mask[w] = 0xFFFFFFFFu;

	if (xgpu_vulkan_terrain_clutter_gpu_cull_enabled())
	{
		sky_culled = xgpu_vulkan_lt2_sky_pvs_culled() ? 1 : 0;

		if (eye && isfinite(eye[0]) && isfinite(eye[1]) && isfinite(eye[2]) && pt_cluster_pvs_ready())
		{
			int cam_cl = pt_cluster_at_point(eye);
			if (cam_cl >= 0)
			{
				uint32_t any_bit = 0u;
				pt_cluster_pvs_mask_for_cluster(cam_cl, mask);
				for (w = 0u; w < TERRAIN_PVS_MASK_WORDS; w++)
					any_bit |= mask[w];
				if (any_bit != 0u)
				{
					pvs_count = pt_cluster_pvs_count();
					if (pvs_count > TERRAIN_PVS_MASK_WORDS * 32u)
						pvs_count = TERRAIN_PVS_MASK_WORDS * 32u;
					if (pvs_count > 0u)
						pvs_active = 1;
				}
				else
				{
					for (w = 0u; w < TERRAIN_PVS_MASK_WORDS; w++)
						mask[w] = 0xFFFFFFFFu;
				}
			}
		}
	}

	if (out_mask)
		memcpy(out_mask, mask, sizeof(mask));
	if (out_cluster_count)
		*out_cluster_count = pvs_count;
	if (out_pvs_active)
		*out_pvs_active = pvs_active;
	if (out_sky_culled)
		*out_sky_culled = sky_culled;

	/* Zero walkable ground in active BSP (e.g. indoor hallways, a10, c20, c40 BSP 2) -> zero clutter */
	if (!g_terrain.built || g_terrain.grid.ground_tri_count == 0u ||
		!g_terrain.grid.grid_offsets || g_terrain.grid.grid_w == 0u || g_terrain.grid.grid_h == 0u)
		return 0;

	if (!xgpu_vulkan_terrain_clutter_gpu_cull_enabled())
		return 1;

	/* Exact BSP ground-cluster PVS rejection: zero overlap with walkable ground clusters -> skip all */
	if (pvs_active && g_terrain.grid.has_ground_clusters &&
		!g_terrain.grid.has_untagged_ground)
	{
		uint32_t overlap = 0u;
		for (w = 0u; w < TERRAIN_PVS_MASK_WORDS; w++)
			overlap |= (mask[w] & g_terrain.grid.ground_cluster_mask[w]);
		if (overlap == 0u)
			return 0;
	}

	/* Deep indoor cluster with zero sky visibility: beach & desert only spawn outdoor clutter */
	if (sky_culled &&
		(g_terrain.biome == XGPU_SCENERY_ROCK_BEACH || g_terrain.biome == XGPU_SCENERY_ROCK_DESERT))
		return 0;

	/* Exact XY AABB proximity rejection against active BSP walkable ground */
	{
		const struct terrain_biome_clutter_spec *bspec = terrain_biome_clutter_spec_get(g_terrain.biome);
		float max_r;

		if (bspec->has_grass && !sky_culled)
		{
			float r_outer_scatter = 0.0f;
			clutter_gpu_tier_radii(&r_outer_scatter, NULL, NULL);
			max_r = r_outer_scatter + 4.0f;
		}
		else
		{
			max_r = XGPU_TERRAIN_CLUTTER_R_HERO_STONE_SCATTER + 4.5f;
		}
		if (terrain_grid_xy_dist2(eye) > max_r * max_r)
			return 0;
	}

	/* Snow biome only spawns frost-slate cobbles tightly around grounded boulder bases */
	if (g_terrain.biome == XGPU_SCENERY_ROCK_SNOW &&
		!terrain_snow_has_near_rock(eye, XGPU_TERRAIN_CLUTTER_R_HERO_STONE_SCATTER + 4.5f))
		return 0;

	return 1;
}

int xgpu_vulkan_terrain_clutter_pvs_visible(const float eye[3])
{
	return terrain_query_camera_pvs(eye, NULL, NULL, NULL, NULL);
}

/* Query whether any walkable terrain ground in the active BSP is visible/within the 40x40 wu
 * persistent snow-track clipmap around eye[3] (terrain_pbr.glsl fades snow tracks out at 22 wu).
 * Returns 0 when geometry/PVS proves zero snow terrain can sample LT2_IMAGE_SURFACE_SIM. */
int xgpu_vulkan_terrain_surface_sim_visible(const float eye[3])
{
	const float SIM_RADIUS = 24.0f;
	uint32_t mask[TERRAIN_PVS_MASK_WORDS];
	uint32_t w, pvs_count = 0u;
	int pvs_active = 0;

	if (!xgpu_vulkan_terrain_enabled())
		return 1;
	if (!g_terrain.built)
		return 1;
	if (g_terrain.grid.ground_tri_count == 0u || !g_terrain.grid.grid_offsets ||
		g_terrain.grid.grid_w == 0u || g_terrain.grid.grid_h == 0u)
		return 0;
	if (!eye || !isfinite(eye[0]) || !isfinite(eye[1]) || !isfinite(eye[2]))
		return 1;

	/* Fast XY AABB distance check against the active BSP's walkable ground */
	if (terrain_grid_xy_dist2(eye) > SIM_RADIUS * SIM_RADIUS)
		return 0;

	/* Exact BSP ground-cluster PVS rejection */
	if (pt_cluster_pvs_ready())
	{
		int cam_cl = pt_cluster_at_point(eye);
		if (cam_cl >= 0)
		{
			uint32_t any_bit = 0u;
			pt_cluster_pvs_mask_for_cluster(cam_cl, mask);
			for (w = 0u; w < TERRAIN_PVS_MASK_WORDS; w++)
				any_bit |= mask[w];
			if (any_bit != 0u)
			{
				pvs_count = pt_cluster_pvs_count();
				if (pvs_count > TERRAIN_PVS_MASK_WORDS * 32u)
					pvs_count = TERRAIN_PVS_MASK_WORDS * 32u;
				if (pvs_count > 0u)
					pvs_active = 1;
			}
		}
	}

	if (pvs_active && g_terrain.grid.has_ground_clusters && !g_terrain.grid.has_untagged_ground)
	{
		uint32_t overlap = 0u;
		for (w = 0u; w < TERRAIN_PVS_MASK_WORDS; w++)
			overlap |= (mask[w] & g_terrain.grid.ground_cluster_mask[w]);
		if (overlap == 0u)
			return 0;
	}

	/* Local 2D spatial grid check: verify at least one PVS-visible ground tri exists within +/-24 wu */
	{
		int cx0 = (int)floorf((eye[0] - SIM_RADIUS - g_terrain.grid.grid_min_x) * g_terrain.grid.grid_inv_cell_sz);
		int cx1 = (int)floorf((eye[0] + SIM_RADIUS - g_terrain.grid.grid_min_x) * g_terrain.grid.grid_inv_cell_sz);
		int cy0 = (int)floorf((eye[1] - SIM_RADIUS - g_terrain.grid.grid_min_y) * g_terrain.grid.grid_inv_cell_sz);
		int cy1 = (int)floorf((eye[1] + SIM_RADIUS - g_terrain.grid.grid_min_y) * g_terrain.grid.grid_inv_cell_sz);
		int cx, cy;

		if (cx0 < 0) cx0 = 0;
		if (cy0 < 0) cy0 = 0;
		if (cx1 >= (int)g_terrain.grid.grid_w) cx1 = (int)g_terrain.grid.grid_w - 1;
		if (cy1 >= (int)g_terrain.grid.grid_h) cy1 = (int)g_terrain.grid.grid_h - 1;
		for (cy = cy0; cy <= cy1; cy++)
		{
			uint32_t row_off = (uint32_t)cy * g_terrain.grid.grid_w;
			for (cx = cx0; cx <= cx1; cx++)
			{
				uint32_t ci = row_off + (uint32_t)cx;
				uint32_t s = g_terrain.grid.grid_offsets[ci];
				uint32_t e = g_terrain.grid.grid_offsets[ci + 1u];
				uint32_t k;

				for (k = s; k < e; k++)
				{
					uint32_t ti = g_terrain.grid.grid_tri_ids[k];
					const struct terrain_ground_tri *gt;

					if (ti >= g_terrain.grid.ground_tri_count)
						continue;
					gt = &g_terrain.grid.ground_tris[ti];
					if (pvs_active && gt->cluster < pvs_count &&
						(mask[gt->cluster >> 5u] & (1u << (gt->cluster & 31u))) == 0u)
						continue;
					if (fabsf(gt->p0[2] - eye[2]) <= 28.0f)
						return 1;
				}
			}
		}
		return 0;
	}
}

static struct
{
	int made, failed;
	VkDevice device;
	VkPipelineCache cache;
#define X(name) PFN_##name name;
	CLUTTER_M2_FUNCTIONS(X)
#undef X

	VkDescriptorSetLayout set_layout;
	VkPipelineLayout pipeline_layout;
	VkDescriptorPool pools[CLUTTER_M2_POOLS];
	uint64_t pool_used[CLUTTER_M2_POOLS];
	uint32_t pool_alloc[CLUTTER_M2_POOLS];
	int pool_cur;

	unsigned reloads_seen;
	VkPipeline pipe_cull;
	VkPipeline pipe_draw;
	VkFormat pipe_formats[5]; /* diffuse, emission, inputs, guides, depth */

	struct
	{
		VkPipeline pipeline;
		uint64_t serial;
	} dropped[CLUTTER_M2_DROPPED_MOST];
	int dropped_count;

	struct
	{
		uint64_t stamp;
		VkImage image;
		VkFormat format;
		VkImageView view;
		uint64_t used;
	} ds_views[CLUTTER_M2_DS_VIEWS];

	struct xgpu_vulkan_buffer *indirect_buf;
	struct xgpu_vulkan_buffer *visible_buf;
	struct xgpu_vulkan_buffer *dummy_buf;
	struct xgpu_vulkan_image *dummy_reblur;
	struct xgpu_vulkan_image *dummy_rr;
	struct xgpu_vulkan_image *dummy_motion;
	double time_origin;
	float prev_wind_time;
	int prev_wind_valid;
} g_clutter_m2;

static int clutter_m2_frames_fixed(void)
{
	static int fixed = -1;

	if (fixed < 0)
	{
		const char *seconds = getenv("HALO_FRAME_TIME");
		fixed = (seconds && atof(seconds) > 0.0) ? 1 : 0;
	}
	return fixed;
}

static void clutter_m2_drop_pipeline(VkPipeline *pipe)
{
	if (!*pipe)
		return;
	if (g_clutter_m2.dropped_count < CLUTTER_M2_DROPPED_MOST)
	{
		g_clutter_m2.dropped[g_clutter_m2.dropped_count].pipeline = *pipe;
		g_clutter_m2.dropped[g_clutter_m2.dropped_count].serial = xgpu_vulkan_serial();
		g_clutter_m2.dropped_count++;
	}
	else if (g_clutter_m2.vkDestroyPipeline)
	{
		g_clutter_m2.vkDestroyPipeline(g_clutter_m2.device, *pipe, NULL);
	}
	*pipe = VK_NULL_HANDLE;
}

static void clutter_m2_reap_dropped(void)
{
	uint64_t completed = xgpu_vulkan_completed();
	int k, kept = 0;

	for (k = 0; k < g_clutter_m2.dropped_count; k++)
	{
		if (g_clutter_m2.dropped[k].serial <= completed && g_clutter_m2.vkDestroyPipeline)
			g_clutter_m2.vkDestroyPipeline(g_clutter_m2.device, g_clutter_m2.dropped[k].pipeline, NULL);
		else
			g_clutter_m2.dropped[kept++] = g_clutter_m2.dropped[k];
	}
	g_clutter_m2.dropped_count = kept;
}

static void clutter_m2_check_reloads(void)
{
	unsigned reloads = xgpu_vulkan_lt_shaders_reloads();
	int k;

	clutter_m2_reap_dropped();
	if (reloads == g_clutter_m2.reloads_seen)
		return;
	g_clutter_m2.reloads_seen = reloads;
	clutter_m2_drop_pipeline(&g_clutter_m2.pipe_cull);
	clutter_m2_drop_pipeline(&g_clutter_m2.pipe_draw);
	for (k = 0; k < 5; k++)
		g_clutter_m2.pipe_formats[k] = VK_FORMAT_UNDEFINED;
}

static int clutter_m2_init(void)
{
	struct xgpu_vulkan_fsr_device dev;
	VkDescriptorSetLayoutBinding bindings[12];
	VkDescriptorSetLayoutCreateInfo set_info;
	VkDescriptorSetLayout layouts[2];
	VkPipelineLayoutCreateInfo pipe_layout_info;
	VkDescriptorPoolSize pool_sizes[4];
	VkDescriptorPoolCreateInfo pool_info;
	struct xgpu_vulkan_image_description dummy_desc;
	int k;

	if (g_clutter_m2.made || g_clutter_m2.failed)
		return g_clutter_m2.made;
	g_clutter_m2.failed = 1;
	xgpu_vulkan_lt2_device(&dev);
	if (!dev.device || !dev.get_device_proc_addr || !xgpu_vulkan_rt_hit_layout())
		return 0;
	g_clutter_m2.device = dev.device;
	g_clutter_m2.cache = dev.cache;
#define X(name) g_clutter_m2.name = (PFN_##name)dev.get_device_proc_addr(dev.device, #name); if (!g_clutter_m2.name) return 0;
	CLUTTER_M2_FUNCTIONS(X)
#undef X

	memset(bindings, 0, sizeof(bindings));
	/* 0: ClutterMode2UBO */
	bindings[0].binding = 0;
	bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
	bindings[0].descriptorCount = 1;
	bindings[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
	/* 1: IndirectCmds SSBO (12 x VkDrawIndirectCommand) */
	bindings[1].binding = 1;
	bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	bindings[1].descriptorCount = 1;
	bindings[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	/* 2: VisibleIndices SSBO (compacted surviving instance IDs) */
	bindings[2].binding = 2;
	bindings[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	bindings[2].descriptorCount = 1;
	bindings[2].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_VERTEX_BIT;
	/* 3: Current-frame G-buffer inputs (LT2_IMAGE_FULL_INPUTS, RGBA32UI) for depth occlusion cull */
	bindings[3].binding = 3;
	bindings[3].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
	bindings[3].descriptorCount = 1;
	bindings[3].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	/* 4: GroundTris SSBO (per-BSP ground triangles with cluster ID in v4.w) */
	bindings[4].binding = 4;
	bindings[4].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	bindings[4].descriptorCount = 1;
	bindings[4].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	/* 5: GridData SSBO (2D CSR spatial index for GPU-scattered cluster lookup) */
	bindings[5].binding = 5;
	bindings[5].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	bindings[5].descriptorCount = 1;
	bindings[5].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	/* 6..11: Optional canonical guide & direct motion storage images (out_reblur_guide, out_rr_*, out_motion) */
	for (k = 6; k <= 11; k++)
	{
		bindings[k].binding = (uint32_t)k;
		bindings[k].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
		bindings[k].descriptorCount = 1;
		bindings[k].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	}

	memset(&set_info, 0, sizeof(set_info));
	set_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	set_info.bindingCount = 12;
	set_info.pBindings = bindings;
	if (g_clutter_m2.vkCreateDescriptorSetLayout(g_clutter_m2.device, &set_info, NULL, &g_clutter_m2.set_layout) != VK_SUCCESS)
		return 0;

	layouts[0] = g_clutter_m2.set_layout;
	layouts[1] = xgpu_vulkan_rt_hit_layout();
	memset(&pipe_layout_info, 0, sizeof(pipe_layout_info));
	pipe_layout_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	pipe_layout_info.setLayoutCount = 2;
	pipe_layout_info.pSetLayouts = layouts;
	if (g_clutter_m2.vkCreatePipelineLayout(g_clutter_m2.device, &pipe_layout_info, NULL, &g_clutter_m2.pipeline_layout) != VK_SUCCESS)
		return 0;

	pool_sizes[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
	pool_sizes[0].descriptorCount = CLUTTER_M2_POOL_SETS;
	pool_sizes[1].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	pool_sizes[1].descriptorCount = CLUTTER_M2_POOL_SETS * 4u;
	pool_sizes[2].type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
	pool_sizes[2].descriptorCount = CLUTTER_M2_POOL_SETS;
	pool_sizes[3].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
	pool_sizes[3].descriptorCount = CLUTTER_M2_POOL_SETS * 6u;
	memset(&pool_info, 0, sizeof(pool_info));
	pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool_info.maxSets = CLUTTER_M2_POOL_SETS;
	pool_info.poolSizeCount = 4;
	pool_info.pPoolSizes = pool_sizes;
	for (k = 0; k < CLUTTER_M2_POOLS; k++)
	{
		if (g_clutter_m2.vkCreateDescriptorPool(g_clutter_m2.device, &pool_info, NULL, &g_clutter_m2.pools[k]) != VK_SUCCESS)
			return 0;
	}

	g_clutter_m2.indirect_buf = xgpu_vulkan_buffer_create_device(CLUTTER_M2_RING * CLUTTER_M2_INDIRECT_STRIDE);
	g_clutter_m2.visible_buf = xgpu_vulkan_buffer_create_device(CLUTTER_M2_RING * CLUTTER_M2_VISIBLE_STRIDE);
	g_clutter_m2.dummy_buf = xgpu_vulkan_buffer_create_device(256u);
	memset(&dummy_desc, 0, sizeof(dummy_desc));
	dummy_desc.type = XGPU_VULKAN_IMAGE_2D;
	dummy_desc.format = XGPU_VULKAN_FORMAT_RG32_UINT;
	dummy_desc.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COMPUTE;
	dummy_desc.width = 1;
	dummy_desc.height = 1;
	dummy_desc.depth_or_layers = 1;
	dummy_desc.levels = 1;
	g_clutter_m2.dummy_reblur = xgpu_vulkan_image_create(&dummy_desc);
	dummy_desc.format = XGPU_VULKAN_FORMAT_RGBA8;
	g_clutter_m2.dummy_rr = xgpu_vulkan_image_create(&dummy_desc);
	dummy_desc.format = XGPU_VULKAN_FORMAT_RG16F;
	g_clutter_m2.dummy_motion = xgpu_vulkan_image_create(&dummy_desc);
	if (!g_clutter_m2.indirect_buf || !g_clutter_m2.visible_buf || !g_clutter_m2.dummy_buf ||
		!g_clutter_m2.dummy_reblur || !g_clutter_m2.dummy_rr || !g_clutter_m2.dummy_motion)
		return 0;

	g_clutter_m2.reloads_seen = xgpu_vulkan_lt_shaders_reloads();
	for (k = 0; k < 5; k++)
		g_clutter_m2.pipe_formats[k] = VK_FORMAT_UNDEFINED;
	g_clutter_m2.failed = 0;
	g_clutter_m2.made = 1;
	return 1;
}

static VkPipeline clutter_m2_make_cull_pipeline(void)
{
	VkShaderModule mod = xgpu_vulkan_lt2_kernel("lt2_clutter_cull.comp");
	VkComputePipelineCreateInfo info;
	VkPipeline pipe = VK_NULL_HANDLE;

	if (!mod)
	{
		host_logf(HOST_LOG_WARN, "vulkan: terrain clutter mode2: missing shader lt2_clutter_cull.comp");
		return VK_NULL_HANDLE;
	}
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
	info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	info.stage.module = mod;
	info.stage.pName = "main";
	info.layout = g_clutter_m2.pipeline_layout;
	{
		VkResult res;

		if (g_clutter_m2.cache)
			xgpu_vulkan_pipeline_cache_rdlock();
		res = g_clutter_m2.vkCreateComputePipelines(g_clutter_m2.device, g_clutter_m2.cache, 1, &info, NULL, &pipe);
		if (g_clutter_m2.cache)
			xgpu_vulkan_pipeline_cache_rdunlock();
		if (res != VK_SUCCESS)
		{
			host_logf(HOST_LOG_WARN, "vulkan: terrain clutter mode2: failed to build cull compute pipeline");
			return VK_NULL_HANDLE;
		}
	}
	xgpu_vulkan_pipeline_cache_grew(1);
	return pipe;
}

static VkPipeline clutter_m2_make_draw_pipeline(const VkFormat fmts[5])
{
	VkShaderModule vs = xgpu_vulkan_lt2_kernel("lt2_clutter_draw.vert");
	VkShaderModule fs = xgpu_vulkan_lt2_kernel("lt2_clutter_draw.frag");
	VkPipelineShaderStageCreateInfo stages[2];
	VkPipelineVertexInputStateCreateInfo vi;
	VkPipelineInputAssemblyStateCreateInfo ia;
	VkPipelineViewportStateCreateInfo vp;
	VkPipelineRasterizationStateCreateInfo rs;
	VkPipelineMultisampleStateCreateInfo ms;
	VkPipelineDepthStencilStateCreateInfo ds;
	VkPipelineColorBlendAttachmentState cb_atts[4];
	VkPipelineColorBlendStateCreateInfo cb;
	VkDynamicState dyn_states[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
	VkPipelineDynamicStateCreateInfo dyn;
	VkPipelineRenderingCreateInfo rend;
	VkGraphicsPipelineCreateInfo info;
	VkPipeline pipe = VK_NULL_HANDLE;
	int k;

	if (!vs || !fs)
	{
		host_logf(HOST_LOG_WARN, "vulkan: terrain clutter mode2: missing lt2_clutter_draw.{vert,frag}");
		return VK_NULL_HANDLE;
	}
	for (k = 0; k < 5; k++)
		if (fmts[k] == VK_FORMAT_UNDEFINED)
			return VK_NULL_HANDLE;

	memset(stages, 0, sizeof(stages));
	stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
	stages[0].module = vs;
	stages[0].pName = "main";
	stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
	stages[1].module = fs;
	stages[1].pName = "main";

	memset(&vi, 0, sizeof(vi));
	vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;

	memset(&ia, 0, sizeof(ia));
	ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
	ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

	memset(&vp, 0, sizeof(vp));
	vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
	vp.viewportCount = 1;
	vp.scissorCount = 1;

	memset(&rs, 0, sizeof(rs));
	rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
	rs.polygonMode = VK_POLYGON_MODE_FILL;
	rs.cullMode = VK_CULL_MODE_NONE; /* two-sided for 3D grass blades */
	rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
	rs.lineWidth = 1.0f;

	memset(&ms, 0, sizeof(ms));
	ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
	ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

	memset(&ds, 0, sizeof(ds));
	ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
	ds.depthTestEnable = VK_TRUE;
	ds.depthWriteEnable = VK_TRUE;
	ds.depthCompareOp = XGPU_VULKAN_REVERSED_DEPTH ? VK_COMPARE_OP_GREATER_OR_EQUAL : VK_COMPARE_OP_LESS_OR_EQUAL;
	/* Stencil bit 0 == 1 marks FP weapon pixels: clutter must never overwrite FP weapon! */
	ds.stencilTestEnable = VK_TRUE;
	ds.front.failOp = VK_STENCIL_OP_KEEP;
	ds.front.passOp = VK_STENCIL_OP_KEEP;
	ds.front.depthFailOp = VK_STENCIL_OP_KEEP;
	ds.front.compareOp = VK_COMPARE_OP_EQUAL;
	ds.front.compareMask = 1u;
	ds.front.writeMask = 0u;
	ds.front.reference = 0u;
	ds.back = ds.front;

	memset(cb_atts, 0, sizeof(cb_atts));
	for (k = 0; k < 4; k++)
	{
		cb_atts[k].blendEnable = VK_FALSE;
		cb_atts[k].colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
			VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
	}
	memset(&cb, 0, sizeof(cb));
	cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
	cb.attachmentCount = 4;
	cb.pAttachments = cb_atts;

	memset(&dyn, 0, sizeof(dyn));
	dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
	dyn.dynamicStateCount = 2;
	dyn.pDynamicStates = dyn_states;

	memset(&rend, 0, sizeof(rend));
	rend.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
	rend.colorAttachmentCount = 4;
	rend.pColorAttachmentFormats = &fmts[0];
	rend.depthAttachmentFormat = fmts[4];
	rend.stencilAttachmentFormat = fmts[4];

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
	info.pNext = &rend;
	info.stageCount = 2;
	info.pStages = stages;
	info.pVertexInputState = &vi;
	info.pInputAssemblyState = &ia;
	info.pViewportState = &vp;
	info.pRasterizationState = &rs;
	info.pMultisampleState = &ms;
	info.pDepthStencilState = &ds;
	info.pColorBlendState = &cb;
	info.pDynamicState = &dyn;
	info.layout = g_clutter_m2.pipeline_layout;

	{
		VkResult res;

		if (g_clutter_m2.cache)
			xgpu_vulkan_pipeline_cache_rdlock();
		res = g_clutter_m2.vkCreateGraphicsPipelines(g_clutter_m2.device, g_clutter_m2.cache, 1, &info, NULL, &pipe);
		if (g_clutter_m2.cache)
			xgpu_vulkan_pipeline_cache_rdunlock();
		if (res != VK_SUCCESS)
		{
			host_logf(HOST_LOG_WARN, "vulkan: terrain clutter mode2: failed to build draw graphics pipeline");
			return VK_NULL_HANDLE;
		}
	}
	xgpu_vulkan_pipeline_cache_grew(1);
	return pipe;
}

static VkImageView clutter_m2_depth_stencil_view(struct xgpu_vulkan_image *depth)
{
	uint64_t stamp = xgpu_vulkan_image_content(depth);
	VkImage image = xgpu_vulkan_image_handle(depth);
	VkFormat format = xgpu_vulkan_image_format(depth);
	uint64_t serial = xgpu_vulkan_serial();
	uint64_t completed = xgpu_vulkan_completed();
	VkImageViewCreateInfo info;
	int k, free_slot = -1;

	if (!stamp || !image || format == VK_FORMAT_UNDEFINED)
		return VK_NULL_HANDLE;
	for (k = 0; k < CLUTTER_M2_DS_VIEWS; k++)
	{
		if (g_clutter_m2.ds_views[k].view && g_clutter_m2.ds_views[k].stamp == stamp &&
			g_clutter_m2.ds_views[k].image == image && g_clutter_m2.ds_views[k].format == format)
		{
			g_clutter_m2.ds_views[k].used = serial;
			return g_clutter_m2.ds_views[k].view;
		}
		if (free_slot < 0 && (!g_clutter_m2.ds_views[k].view || g_clutter_m2.ds_views[k].used <= completed))
			free_slot = k;
	}
	if (free_slot < 0)
		return VK_NULL_HANDLE;
	if (g_clutter_m2.ds_views[free_slot].view)
	{
		g_clutter_m2.vkDestroyImageView(g_clutter_m2.device, g_clutter_m2.ds_views[free_slot].view, NULL);
		g_clutter_m2.ds_views[free_slot].view = VK_NULL_HANDLE;
	}
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	info.image = image;
	info.viewType = VK_IMAGE_VIEW_TYPE_2D;
	info.format = format;
	info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
	info.subresourceRange.baseMipLevel = 0;
	info.subresourceRange.levelCount = 1;
	info.subresourceRange.baseArrayLayer = 0;
	info.subresourceRange.layerCount = 1;
	if (g_clutter_m2.vkCreateImageView(g_clutter_m2.device, &info, NULL, &g_clutter_m2.ds_views[free_slot].view) != VK_SUCCESS)
		return VK_NULL_HANDLE;
	g_clutter_m2.ds_views[free_slot].stamp = stamp;
	g_clutter_m2.ds_views[free_slot].image = image;
	g_clutter_m2.ds_views[free_slot].format = format;
	g_clutter_m2.ds_views[free_slot].used = serial;
	return g_clutter_m2.ds_views[free_slot].view;
}

static VkDescriptorSet clutter_m2_alloc_set(void)
{
	uint64_t serial = xgpu_vulkan_serial();
	uint64_t completed = xgpu_vulkan_completed();
	VkDescriptorSetAllocateInfo alloc;
	VkDescriptorSet set = VK_NULL_HANDLE;
	int k;

	if (g_clutter_m2.pool_used[g_clutter_m2.pool_cur] == serial &&
		g_clutter_m2.pool_alloc[g_clutter_m2.pool_cur] < CLUTTER_M2_POOL_SETS)
	{
		memset(&alloc, 0, sizeof(alloc));
		alloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
		alloc.descriptorPool = g_clutter_m2.pools[g_clutter_m2.pool_cur];
		alloc.descriptorSetCount = 1;
		alloc.pSetLayouts = &g_clutter_m2.set_layout;
		if (g_clutter_m2.vkAllocateDescriptorSets(g_clutter_m2.device, &alloc, &set) == VK_SUCCESS)
		{
			g_clutter_m2.pool_alloc[g_clutter_m2.pool_cur]++;
			return set;
		}
	}

	for (k = 0; k < CLUTTER_M2_POOLS; k++)
	{
		int idx = (g_clutter_m2.pool_cur + 1 + k) % CLUTTER_M2_POOLS;

		if (g_clutter_m2.pool_used[idx] <= completed)
		{
			g_clutter_m2.vkResetDescriptorPool(g_clutter_m2.device, g_clutter_m2.pools[idx], 0);
			g_clutter_m2.pool_alloc[idx] = 0;
			g_clutter_m2.pool_cur = idx;
			break;
		}
	}
	memset(&alloc, 0, sizeof(alloc));
	alloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	alloc.descriptorPool = g_clutter_m2.pools[g_clutter_m2.pool_cur];
	alloc.descriptorSetCount = 1;
	alloc.pSetLayouts = &g_clutter_m2.set_layout;
	if (g_clutter_m2.vkAllocateDescriptorSets(g_clutter_m2.device, &alloc, &set) != VK_SUCCESS)
		return VK_NULL_HANDLE;
	g_clutter_m2.pool_used[g_clutter_m2.pool_cur] = serial;
	g_clutter_m2.pool_alloc[g_clutter_m2.pool_cur]++;
	return set;
}

static void clutter_m2_barrier(VkCommandBuffer cmd, VkPipelineStageFlags src_stage, VkAccessFlags src_access,
	VkPipelineStageFlags dst_stage, VkAccessFlags dst_access)
{
	VkMemoryBarrier mb;

	memset(&mb, 0, sizeof(mb));
	mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	mb.srcAccessMask = src_access;
	mb.dstAccessMask = dst_access;
	g_clutter_m2.vkCmdPipelineBarrier(cmd, src_stage, dst_stage, 0, 1, &mb, 0, NULL, 0, NULL);
}

int xgpu_vulkan_terrain_clutter_draw_mode2(const struct xgpu_terrain_clutter_mode2_params *params)
{
	const struct xgpu_vulkan_image_description *in_desc;
	VkDescriptorSet hit_set, set0;
	VkFormat fmts[5];
	VkImageView ds_view;
	VkCommandBuffer cmd;
	VkBuffer indirect_vk, visible_vk, tris_vk = VK_NULL_HANDLE, grid_vk = VK_NULL_HANDLE, dummy_vk;
	VkDeviceSize indirect_off, visible_off;
	struct xgpu_vulkan_range u_range;
	struct clutter_mode2_ubo *u;
	VkDescriptorBufferInfo buf_info[5];
	VkDescriptorImageInfo inputs_img_info;
	VkDescriptorImageInfo guide_img_info[6];
	VkWriteDescriptorSet writes[12];
	VkDescriptorSet sets[2];
	VkDrawIndirectCommand init_cmds[XGPU_TERRAIN_CLUTTER_PROTO_COUNT];
	VkRenderingAttachmentInfo color_atts[4];
	VkRenderingAttachmentInfo depth_att, stencil_att;
	VkRenderingInfo rend;
	VkViewport vp;
	VkRect2D scissor;
	float live_eye[3], eye_use[3], bend_spheres[4][4], wind_time = 0.0f, prev_wind_time = 0.0f, wind_amp = 0.0f;
	float off_x = 0.0f, off_y = 0.0f;
	uint32_t pvs_mask[TERRAIN_PVS_MASK_WORDS];
	uint32_t pvs_cluster_count = 0u, cull_flags = 0u, grid_tri_ids_off = 0u, grid_tri_count = 0u;
	uint32_t total_insts, p, width, height, rect_w, rect_h, slot, any_active = 0u;
	int32_t x0, y0, x1, y1;
	int own_cmd = 0, use_param_eye, motion_valid = 0;
	int gpu_cull_on = 0, pvs_active = 0, sky_culled = 0, have_gpu_grid = 0;

	if (!xgpu_vulkan_terrain_clutter_enabled() || !params ||
		!params->depth || !params->diffuse || !params->emission || !params->inputs || !params->guides)
		return 0;
	if (!g_terrain.inst_base_word || g_terrain.inst_total_count == 0u)
		return 0;

	xgpu_vulkan_rt_clutter_frame_info(live_eye, bend_spheres);
	use_param_eye = isfinite(params->cam_eye[0]) && isfinite(params->cam_eye[1]) && isfinite(params->cam_eye[2]) &&
		(params->cam_eye[0] != 0.0f || params->cam_eye[1] != 0.0f || params->cam_eye[2] != 0.0f);
	eye_use[0] = use_param_eye ? params->cam_eye[0] : live_eye[0];
	eye_use[1] = use_param_eye ? params->cam_eye[1] : live_eye[1];
	eye_use[2] = use_param_eye ? params->cam_eye[2] : live_eye[2];

	/* Wave 57A: Derive exact live horizontal camera forward vector from Vulkan projection row 3
	 * (clip.w = dot(world_to_clip[3].xyz, p) + w increases strictly along +cam_fwd).
	 * Triggers view-weighted re-scatter cleanly when camera rotates > 30 deg (dot < 0.866)
	 * while the 203..221 deg kept forward cone + 360 deg inner safety halo guarantee 0% pop-in! */
	{
		float fx = params->world_to_clip[3][0];
		float fy = params->world_to_clip[3][1];
		float flen = sqrtf(fx * fx + fy * fy);
		if (isfinite(flen) && flen > 1.0e-4f)
		{
			g_terrain.cam_fwd_xy[0] = fx / flen;
			g_terrain.cam_fwd_xy[1] = fy / flen;
			g_terrain.cam_fwd_valid = 1;
			if (g_terrain.anchor_valid)
			{
				if (!g_terrain.last_anchor_fwd_valid)
				{
					g_terrain.scatter_dirty = 1;
				}
				else
				{
					float fdot = g_terrain.cam_fwd_xy[0] * g_terrain.last_anchor_fwd[0] +
						g_terrain.cam_fwd_xy[1] * g_terrain.last_anchor_fwd[1];
					if (fdot < 0.866f)
						g_terrain.scatter_dirty = 1;
				}
			}
		}
	}

	/* Self-heal anchor tracking if live render camera moved (e.g. Photo Mode / debug_camera_set / teleport) */
	if (g_terrain.anchor_valid && isfinite(eye_use[0]) && isfinite(eye_use[1]))
	{
		float hyst = xgpu_vulkan_terrain_clutter_gpu_scatter_enabled() ? 0.85f : XGPU_TERRAIN_CLUTTER_ANCHOR_HYST;
		float adx = eye_use[0] - g_terrain.last_anchor_eye[0];
		float ady = eye_use[1] - g_terrain.last_anchor_eye[1];
		float adz = eye_use[2] - g_terrain.last_anchor_eye[2];
		if (adx * adx + ady * ady > hyst * hyst ||
			fabsf(adz) > XGPU_TERRAIN_CLUTTER_ANCHOR_HYST_Z)
			g_terrain.scatter_dirty = 1;
	}

	gpu_cull_on = xgpu_vulkan_terrain_clutter_gpu_cull_enabled();
	if (!terrain_query_camera_pvs(eye_use, pvs_mask, &pvs_cluster_count, &pvs_active, &sky_culled))
		return 0;

	for (p = 0u; p < XGPU_TERRAIN_CLUTTER_PROTO_COUNT; p++)
	{
		if (gpu_cull_on && sky_culled && p < 6u)
			continue;
		if (g_terrain.protos[p].tri_count > 0u && g_terrain.protos[p].inst_count > 0u)
		{
			any_active = 1u;
			break;
		}
	}
	if (!any_active)
		return 0;

	hit_set = xgpu_vulkan_rt_hit_set();
	if (!hit_set || !clutter_m2_init())
		return 0;

	in_desc = xgpu_vulkan_image_description(params->inputs);
	if (!in_desc || in_desc->width == 0u || in_desc->height == 0u)
		return 0;
	width = in_desc->width;
	height = in_desc->height;

	if (params->rectangle[2] > params->rectangle[0] && params->rectangle[3] > params->rectangle[1])
	{
		x0 = params->rectangle[0] < 0 ? 0 : params->rectangle[0];
		y0 = params->rectangle[1] < 0 ? 0 : params->rectangle[1];
		x1 = params->rectangle[2] > (int32_t)width ? (int32_t)width : params->rectangle[2];
		y1 = params->rectangle[3] > (int32_t)height ? (int32_t)height : params->rectangle[3];
	}
	else
	{
		x0 = 0;
		y0 = 0;
		x1 = (int32_t)width;
		y1 = (int32_t)height;
	}
	if (x1 <= x0 || y1 <= y0)
		return 0;
	rect_w = (uint32_t)(x1 - x0);
	rect_h = (uint32_t)(y1 - y0);

	fmts[0] = xgpu_vulkan_image_format(params->diffuse);
	fmts[1] = xgpu_vulkan_image_format(params->emission);
	fmts[2] = xgpu_vulkan_image_format(params->inputs);
	fmts[3] = xgpu_vulkan_image_format(params->guides);
	fmts[4] = xgpu_vulkan_image_format(params->depth);
	ds_view = clutter_m2_depth_stencil_view(params->depth);
	if (!ds_view)
		return 0;

	clutter_m2_check_reloads();
	if (!g_clutter_m2.pipe_cull)
		g_clutter_m2.pipe_cull = clutter_m2_make_cull_pipeline();
	if (!g_clutter_m2.pipe_draw || memcmp(g_clutter_m2.pipe_formats, fmts, sizeof(fmts)) != 0)
	{
		clutter_m2_drop_pipeline(&g_clutter_m2.pipe_draw);
		g_clutter_m2.pipe_draw = clutter_m2_make_draw_pipeline(fmts);
		if (g_clutter_m2.pipe_draw)
			memcpy(g_clutter_m2.pipe_formats, fmts, sizeof(fmts));
		else
			memset(g_clutter_m2.pipe_formats, 0, sizeof(g_clutter_m2.pipe_formats));
	}
	if (!g_clutter_m2.pipe_cull || !g_clutter_m2.pipe_draw)
		return 0;

	total_insts = g_terrain.inst_total_count;
	if (total_insts > XGPU_TERRAIN_CLUTTER_MAX_INSTANCES)
		total_insts = XGPU_TERRAIN_CLUTTER_MAX_INSTANCES;

	u = (struct clutter_mode2_ubo *)xgpu_vulkan_upload((uint32_t)sizeof(*u), 256u, &u_range);
	if (!u)
		return 0;
	memset(u, 0, sizeof(*u));
	memcpy(u->world_to_clip, params->world_to_clip, sizeof(u->world_to_clip));
	memcpy(u->prev_world_to_clip, params->prev_valid ? params->prev_world_to_clip : params->world_to_clip,
		sizeof(u->prev_world_to_clip));
	memcpy(u->frustum, params->frustum, sizeof(u->frustum));

	if (params->viewport[2] > 0.0f && params->viewport[3] > 0.0f)
	{
		vp.x = params->viewport[0];
		vp.y = params->viewport[1];
		vp.width = params->viewport[2];
		vp.height = params->viewport[3];
	}
	else
	{
		vp.x = (float)x0;
		vp.y = (float)y0;
		vp.width = (float)rect_w;
		vp.height = (float)rect_h;
	}
	vp.minDepth = 0.0f;
	vp.maxDepth = 1.0f;

	if (!clutter_m2_frames_fixed())
	{
		double now = host_load_trace_clock(CLOCK_MONOTONIC);
		if (g_clutter_m2.time_origin <= 0.0)
			g_clutter_m2.time_origin = now;
		wind_time = (float)fmod(now - g_clutter_m2.time_origin, 6283.18530718);
	}
	prev_wind_time = wind_time;
	if (params->prev_valid)
	{
		motion_valid = 1;
		if (g_clutter_m2.prev_wind_valid && fabsf(wind_time - g_clutter_m2.prev_wind_time) <= 1.0f)
			prev_wind_time = g_clutter_m2.prev_wind_time;
		/* Recover exact Halton TAA jitter (off_x, off_y) baked into params->world_to_clip (vk_rows)
		 * so lt2_clutter_draw.vert reconstructs unjittered D3D8 clip-space matching prev_world_to_clip
		 * and pt_eval_surface.glsl bit-for-bit without growing ClutterMode2UBO. */
		{
			const float (*w)[4] = params->world_to_clip;
			const float (*pm)[4] = params->prev_world_to_clip;
			float w3_n2 = w[3][0] * w[3][0] + w[3][1] * w[3][1] + w[3][2] * w[3][2];
			float p3_n2 = pm[3][0] * pm[3][0] + pm[3][1] * pm[3][1] + pm[3][2] * pm[3][2];
			if (w3_n2 > 1.0e-12f && p3_n2 > 1.0e-12f)
			{
				float prev_skew_x = (pm[0][0] * pm[3][0] + pm[0][1] * pm[3][1] + pm[0][2] * pm[3][2]) / p3_n2;
				float prev_skew_y = (pm[1][0] * pm[3][0] + pm[1][1] * pm[3][1] + pm[1][2] * pm[3][2]) / p3_n2;
				float w0_dot_w3 = (w[0][0] * w[3][0] + w[0][1] * w[3][1] + w[0][2] * w[3][2]) / w3_n2;
				float w1_dot_w3 = (w[1][0] * w[3][0] + w[1][1] * w[3][1] + w[1][2] * w[3][2]) / w3_n2;
				off_x = prev_skew_x - w0_dot_w3;
				off_y = -prev_skew_y - w1_dot_w3;
				if (!isfinite(off_x) || fabsf(off_x) > 0.25f)
					off_x = 0.0f;
				if (!isfinite(off_y) || fabsf(off_y) > 0.25f)
					off_y = 0.0f;
			}
		}
	}
	g_clutter_m2.prev_wind_time = wind_time;
	g_clutter_m2.prev_wind_valid = 1;
	u->cam_eye_time[0] = eye_use[0];
	u->cam_eye_time[1] = eye_use[1];
	u->cam_eye_time[2] = eye_use[2];
	u->cam_eye_time[3] = wind_time;
	memcpy(u->bend_spheres, bend_spheres, sizeof(u->bend_spheres));

	wind_amp = terrain_biome_clutter_spec_get(g_terrain.biome)->wind_amp;
	u->fade_params[0] = wind_amp;
	u->fade_params[1] = prev_wind_time;
	u->fade_params[2] = off_x;
	u->fade_params[3] = off_y;
	u->trail_meta[0] = xgpu_vulkan_rt_clutter_trail_word();
	u->trail_meta[1] = motion_valid ? 1u : 0u;
	{
		float r_outer_zero, r_mid_zero;
		clutter_gpu_tier_radii(NULL, &r_outer_zero, &r_mid_zero);
		u->trail_meta[2] = terrain_f32_bits(r_outer_zero);
		u->trail_meta[3] = terrain_f32_bits(r_mid_zero);
	}

	for (p = 0u; p < XGPU_TERRAIN_CLUTTER_PROTO_COUNT; p++)
	{
		const struct xgpu_terrain_clutter_proto_draw *pr = &g_terrain.protos[p];
		u->proto_meta[p][0] = pr->corners_word;
		u->proto_meta[p][1] = pr->positions_word;
		u->proto_meta[p][2] = pr->attributes_word;
		u->proto_meta[p][3] = pr->materials_word;
		u->proto_extra[p][0] = pr->tri_count;
		u->proto_extra[p][1] = pr->first_inst;
		u->proto_extra[p][2] = pr->inst_count;
		u->proto_extra[p][3] = terrain_f32_bits(pr->local_radius);

		init_cmds[p].vertexCount = pr->tri_count * 3u;
		init_cmds[p].instanceCount = 0u;
		init_cmds[p].firstVertex = 0u;
		init_cmds[p].firstInstance = pr->first_inst;
	}
	u->global_meta[0] = g_terrain.inst_base_word;
	u->global_meta[1] = total_insts;
	u->global_meta[2] = g_terrain.biome;
	u->global_meta[3] = (xgpu_vulkan_lt2_pt_native_flags() & 3u) | ((params->guide_flags & 31u) << 2u);

	/* Wave 15C: populate GPU PVS + current-frame depth occlusion culling parameters */
	u->cull_viewport[0] = vp.x;
	u->cull_viewport[1] = vp.y;
	u->cull_viewport[2] = vp.width;
	u->cull_viewport[3] = vp.height;
	u->cull_rect[0] = x0;
	u->cull_rect[1] = y0;
	u->cull_rect[2] = x1;
	u->cull_rect[3] = y1;
	have_gpu_grid = clutter_gpu_get_grid_buffers(&tris_vk, &grid_vk, &grid_tri_ids_off, &grid_tri_count);
	if (have_gpu_grid && g_terrain.grid.grid_w > 0u && g_terrain.grid.grid_h > 0u)
	{
		u->cull_grid_origin[0] = g_terrain.grid.grid_min_x;
		u->cull_grid_origin[1] = g_terrain.grid.grid_min_y;
		u->cull_grid_origin[2] = g_terrain.grid.grid_inv_cell_sz;
		u->cull_grid_origin[3] = 0.0f;
		u->cull_grid_dims[0] = g_terrain.grid.grid_w;
		u->cull_grid_dims[1] = g_terrain.grid.grid_h;
		u->cull_grid_dims[2] = grid_tri_ids_off;
		u->cull_grid_dims[3] = grid_tri_count;
	}
	if (gpu_cull_on)
	{
		if (pvs_active)
			cull_flags |= CLUTTER_M2_CULL_FLAG_PVS_ACTIVE;
		if (sky_culled)
			cull_flags |= CLUTTER_M2_CULL_FLAG_SKY_CULLED;
		if (params->inputs_depth_valid && xgpu_vulkan_image_view(params->inputs))
			cull_flags |= CLUTTER_M2_CULL_FLAG_DEPTH_OCCL;
	}
	u->cull_meta[0] = cull_flags;
	u->cull_meta[1] = pvs_cluster_count;
	u->cull_meta[2] = 0u;
	u->cull_meta[3] = 0u;
	memcpy(u->pvs_mask, pvs_mask, sizeof(u->pvs_mask));

	set0 = clutter_m2_alloc_set();
	if (!set0)
		return 0;

	slot = (uint32_t)(xgpu_vulkan_serial() & (CLUTTER_M2_RING - 1u));
	indirect_vk = xgpu_vulkan_buffer_handle(g_clutter_m2.indirect_buf);
	visible_vk = xgpu_vulkan_buffer_handle(g_clutter_m2.visible_buf);
	dummy_vk = xgpu_vulkan_buffer_handle(g_clutter_m2.dummy_buf);
	indirect_off = (VkDeviceSize)slot * CLUTTER_M2_INDIRECT_STRIDE;
	visible_off = (VkDeviceSize)slot * CLUTTER_M2_VISIBLE_STRIDE;

	memset(buf_info, 0, sizeof(buf_info));
	buf_info[0].buffer = u_range.buffer;
	buf_info[0].offset = u_range.offset;
	buf_info[0].range = sizeof(struct clutter_mode2_ubo);
	buf_info[1].buffer = indirect_vk;
	buf_info[1].offset = indirect_off;
	buf_info[1].range = sizeof(init_cmds);
	buf_info[2].buffer = visible_vk;
	buf_info[2].offset = visible_off;
	buf_info[2].range = CLUTTER_M2_VISIBLE_STRIDE;
	buf_info[3].buffer = have_gpu_grid ? tris_vk : dummy_vk;
	buf_info[3].offset = 0;
	buf_info[3].range = VK_WHOLE_SIZE;
	buf_info[4].buffer = have_gpu_grid ? grid_vk : dummy_vk;
	buf_info[4].offset = 0;
	buf_info[4].range = VK_WHOLE_SIZE;

	memset(&inputs_img_info, 0, sizeof(inputs_img_info));
	inputs_img_info.imageView = xgpu_vulkan_image_view(params->inputs);
	inputs_img_info.imageLayout = VK_IMAGE_LAYOUT_GENERAL;

	memset(guide_img_info, 0, sizeof(guide_img_info));
	guide_img_info[0].imageView = xgpu_vulkan_image_view(
		params->reblur_guide ? params->reblur_guide : g_clutter_m2.dummy_reblur);
	guide_img_info[0].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	for (p = 0u; p < 4u; p++)
	{
		guide_img_info[1u + p].imageView = xgpu_vulkan_image_view(
			params->rr_guides[p] ? params->rr_guides[p] : g_clutter_m2.dummy_rr);
		guide_img_info[1u + p].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	}
	guide_img_info[5].imageView = xgpu_vulkan_image_view(
		params->motion ? params->motion : g_clutter_m2.dummy_motion);
	guide_img_info[5].imageLayout = VK_IMAGE_LAYOUT_GENERAL;

	memset(writes, 0, sizeof(writes));
	writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	writes[0].dstSet = set0;
	writes[0].dstBinding = 0;
	writes[0].descriptorCount = 1;
	writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
	writes[0].pBufferInfo = &buf_info[0];
	writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	writes[1].dstSet = set0;
	writes[1].dstBinding = 1;
	writes[1].descriptorCount = 1;
	writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	writes[1].pBufferInfo = &buf_info[1];
	writes[2].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	writes[2].dstSet = set0;
	writes[2].dstBinding = 2;
	writes[2].descriptorCount = 1;
	writes[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	writes[2].pBufferInfo = &buf_info[2];
	writes[3].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	writes[3].dstSet = set0;
	writes[3].dstBinding = 3;
	writes[3].descriptorCount = 1;
	writes[3].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
	writes[3].pImageInfo = &inputs_img_info;
	writes[4].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	writes[4].dstSet = set0;
	writes[4].dstBinding = 4;
	writes[4].descriptorCount = 1;
	writes[4].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	writes[4].pBufferInfo = &buf_info[3];
	writes[5].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	writes[5].dstSet = set0;
	writes[5].dstBinding = 5;
	writes[5].descriptorCount = 1;
	writes[5].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	writes[5].pBufferInfo = &buf_info[4];
	for (p = 0u; p < 6u; p++)
	{
		writes[6u + p].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[6u + p].dstSet = set0;
		writes[6u + p].dstBinding = 6u + p;
		writes[6u + p].descriptorCount = 1;
		writes[6u + p].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
		writes[6u + p].pImageInfo = &guide_img_info[p];
	}
	g_clutter_m2.vkUpdateDescriptorSets(g_clutter_m2.device, 12, writes, 0, NULL);

	if (params->cmd)
	{
		cmd = (VkCommandBuffer)params->cmd;
	}
	else
	{
		struct xgpu_vulkan_image *written[5] = {
			params->diffuse, params->emission, params->inputs, params->guides, params->depth
		};
		xgpu_vulkan_outside_kernel("lt2_clutter_mode2");
		cmd = xgpu_vulkan_outside_begin(written, 5u, written, 5u);
		if (!cmd)
		{
			xgpu_vulkan_outside_kernel(NULL);
			return 0;
		}
		own_cmd = 1;
	}

	sets[0] = set0;
	sets[1] = hit_set;

	/* 1. Initialize the 12 VkDrawIndirectCommand records (instanceCount = 0, firstInstance = proto_first[p]) */
	clutter_m2_barrier(cmd,
		VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,
		VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_SHADER_READ_BIT,
		VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
		VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT);
	g_clutter_m2.vkCmdUpdateBuffer(cmd, indirect_vk, indirect_off, sizeof(init_cmds), init_cmds);
	clutter_m2_barrier(cmd,
		VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
		VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);

	/* 2. GPU radius + frustum cull and direct per-prototype compaction */
	g_clutter_m2.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_clutter_m2.pipe_cull);
	g_clutter_m2.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_clutter_m2.pipeline_layout,
		0, 2, sets, 0, NULL);
	g_clutter_m2.vkCmdDispatch(cmd, (total_insts + 63u) / 64u, 1u, 1u);

	/* Sync cull outputs + preceding compute G-buffer/guide writes into dynamic rendering */
	clutter_m2_barrier(cmd,
		VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
		VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
			VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
			VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
		VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
			VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
			VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);

	/* 3. Dynamic rendering into existing 4-MRT G-buffer + depth/stencil (stencil == 0 preserves FP weapon) */
	memset(color_atts, 0, sizeof(color_atts));
	for (p = 0u; p < 4u; p++)
	{
		color_atts[p].sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
		color_atts[p].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		color_atts[p].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
		color_atts[p].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	}
	color_atts[0].imageView = xgpu_vulkan_image_view(params->diffuse);
	color_atts[1].imageView = xgpu_vulkan_image_view(params->emission);
	color_atts[2].imageView = xgpu_vulkan_image_view(params->inputs);
	color_atts[3].imageView = xgpu_vulkan_image_view(params->guides);

	memset(&depth_att, 0, sizeof(depth_att));
	depth_att.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
	depth_att.imageView = ds_view;
	depth_att.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	depth_att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
	depth_att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	stencil_att = depth_att;

	memset(&rend, 0, sizeof(rend));
	rend.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
	rend.renderArea.offset.x = x0;
	rend.renderArea.offset.y = y0;
	rend.renderArea.extent.width = rect_w;
	rend.renderArea.extent.height = rect_h;
	rend.layerCount = 1;
	rend.colorAttachmentCount = 4;
	rend.pColorAttachments = color_atts;
	rend.pDepthAttachment = &depth_att;
	rend.pStencilAttachment = &stencil_att;

	scissor = rend.renderArea;

	g_clutter_m2.vkCmdBeginRendering(cmd, &rend);
	g_clutter_m2.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g_clutter_m2.pipe_draw);
	g_clutter_m2.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g_clutter_m2.pipeline_layout,
		0, 2, sets, 0, NULL);
	g_clutter_m2.vkCmdSetViewport(cmd, 0, 1, &vp);
	g_clutter_m2.vkCmdSetScissor(cmd, 0, 1, &scissor);
	g_clutter_m2.vkCmdDrawIndirect(cmd, indirect_vk, indirect_off,
		XGPU_TERRAIN_CLUTTER_PROTO_COUNT, (uint32_t)sizeof(VkDrawIndirectCommand));
	g_clutter_m2.vkCmdEndRendering(cmd);

	if (own_cmd)
	{
		xgpu_vulkan_outside_end(cmd);
		xgpu_vulkan_outside_kernel(NULL);
	}
	else
	{
		clutter_m2_barrier(cmd,
			VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |
				VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
			VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
				VK_ACCESS_SHADER_WRITE_BIT,
			VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
				VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
			VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
				VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
	}
	return 1;
}

void xgpu_vulkan_terrain_clutter_mode2_shutdown(void)
{
	int k;

	clutter_scan_stones_free(1);
	clutter_gpu_shutdown();
	if (g_clutter_m2.indirect_buf)
	{
		xgpu_vulkan_lt2_buffer_free(g_clutter_m2.indirect_buf);
		g_clutter_m2.indirect_buf = NULL;
	}
	if (g_clutter_m2.visible_buf)
	{
		xgpu_vulkan_lt2_buffer_free(g_clutter_m2.visible_buf);
		g_clutter_m2.visible_buf = NULL;
	}
	if (g_clutter_m2.dummy_buf)
	{
		xgpu_vulkan_lt2_buffer_free(g_clutter_m2.dummy_buf);
		g_clutter_m2.dummy_buf = NULL;
	}
	if (g_clutter_m2.dummy_reblur)
	{
		xgpu_vulkan_image_destroy(g_clutter_m2.dummy_reblur);
		g_clutter_m2.dummy_reblur = NULL;
	}
	if (g_clutter_m2.dummy_rr)
	{
		xgpu_vulkan_image_destroy(g_clutter_m2.dummy_rr);
		g_clutter_m2.dummy_rr = NULL;
	}
	if (g_clutter_m2.dummy_motion)
	{
		xgpu_vulkan_image_destroy(g_clutter_m2.dummy_motion);
		g_clutter_m2.dummy_motion = NULL;
	}
	if (g_clutter_m2.device)
	{
		if (g_clutter_m2.vkDestroyPipeline)
		{
			if (g_clutter_m2.pipe_cull)
				g_clutter_m2.vkDestroyPipeline(g_clutter_m2.device, g_clutter_m2.pipe_cull, NULL);
			if (g_clutter_m2.pipe_draw)
				g_clutter_m2.vkDestroyPipeline(g_clutter_m2.device, g_clutter_m2.pipe_draw, NULL);
			for (k = 0; k < g_clutter_m2.dropped_count; k++)
				if (g_clutter_m2.dropped[k].pipeline)
					g_clutter_m2.vkDestroyPipeline(g_clutter_m2.device, g_clutter_m2.dropped[k].pipeline, NULL);
		}
		if (g_clutter_m2.vkDestroyImageView)
		{
			for (k = 0; k < CLUTTER_M2_DS_VIEWS; k++)
				if (g_clutter_m2.ds_views[k].view)
					g_clutter_m2.vkDestroyImageView(g_clutter_m2.device, g_clutter_m2.ds_views[k].view, NULL);
		}
		if (g_clutter_m2.vkDestroyDescriptorPool)
		{
			for (k = 0; k < CLUTTER_M2_POOLS; k++)
				if (g_clutter_m2.pools[k])
					g_clutter_m2.vkDestroyDescriptorPool(g_clutter_m2.device, g_clutter_m2.pools[k], NULL);
		}
		if (g_clutter_m2.pipeline_layout && g_clutter_m2.vkDestroyPipelineLayout)
			g_clutter_m2.vkDestroyPipelineLayout(g_clutter_m2.device, g_clutter_m2.pipeline_layout, NULL);
		if (g_clutter_m2.set_layout && g_clutter_m2.vkDestroyDescriptorSetLayout)
			g_clutter_m2.vkDestroyDescriptorSetLayout(g_clutter_m2.device, g_clutter_m2.set_layout, NULL);
	}
	memset(&g_clutter_m2, 0, sizeof(g_clutter_m2));
}

/* ---------- Wave 4C: GPU-Driven Clutter Scatter & Trail Evaluator (lt/lt2_clutter_scatter.comp) */

#define CLUTTER_GPU_POOLS         8
#define CLUTTER_GPU_POOL_SETS     16
#define CLUTTER_GPU_DROPPED_MOST  16
#define CLUTTER_GPU_MAX_NEAR_ROCKS 256u
#define CLUTTER_GPU_UPLOAD_CHUNK  (4u << 20)

#define CLUTTER_GPU_FUNCTIONS(F) \
	F(vkCreateDescriptorSetLayout) F(vkDestroyDescriptorSetLayout) \
	F(vkCreatePipelineLayout) F(vkDestroyPipelineLayout) \
	F(vkCreateDescriptorPool) F(vkDestroyDescriptorPool) F(vkResetDescriptorPool) \
	F(vkAllocateDescriptorSets) F(vkUpdateDescriptorSets) \
	F(vkCreateComputePipelines) F(vkDestroyPipeline) \
	F(vkCmdBindPipeline) F(vkCmdBindDescriptorSets) F(vkCmdPushConstants) \
	F(vkCmdDispatch) F(vkCmdCopyBuffer) F(vkCmdPipelineBarrier)

struct clutter_scatter_push
{
	uint32_t phase;
	int32_t gx0;
	int32_t gy0;
	uint32_t dims;
};
_Static_assert(sizeof(struct clutter_scatter_push) == 16u, "clutter_scatter_push 16 bytes");

/* Matches ClutterScatterUBO (std140) in lt/lt2_clutter_scatter.comp */
struct clutter_scatter_ubo
{
	float eye_step[4];
	float grid_origin[4];
	uint32_t grid_dims[4];
	uint32_t meta[4];
	uint32_t target_words[4];
	float trail_aabb[4];
	uint32_t proto_slice[XGPU_TERRAIN_CLUTTER_PROTO_COUNT][4];
	uint32_t base_tex_meta[TERRAIN_MAX_BASE_TEX][4];
	float near_rocks[CLUTTER_GPU_MAX_NEAR_ROCKS][4];
	float trail_pos[XGPU_TERRAIN_CLUTTER_TRAIL_MAX][4];
	float trail_dir[XGPU_TERRAIN_CLUTTER_TRAIL_MAX][4];
};
_Static_assert(sizeof(struct clutter_scatter_ubo) == 418u * 16u, "clutter_scatter_ubo 6688 bytes");

static struct
{
	int made, failed;
	VkDevice device;
	VkPipelineCache cache;
#define X(name) PFN_##name name;
	CLUTTER_GPU_FUNCTIONS(X)
#undef X

	VkDescriptorSetLayout set_layout;
	VkPipelineLayout pipeline_layout;
	VkDescriptorPool pools[CLUTTER_GPU_POOLS];
	uint64_t pool_used[CLUTTER_GPU_POOLS];
	uint32_t pool_alloc[CLUTTER_GPU_POOLS];
	int pool_cur;

	unsigned reloads_seen;
	VkPipeline pipe_scatter;
	struct
	{
		VkPipeline pipeline;
		uint64_t serial;
	} dropped[CLUTTER_GPU_DROPPED_MOST];
	int dropped_count;

	/* Immutable per-BSP / per-base-tex device-local SSBOs */
	struct xgpu_vulkan_buffer *ground_tris_buf;
	struct xgpu_vulkan_buffer *grid_buf;
	struct xgpu_vulkan_buffer *base_tex_buf;
	struct xgpu_vulkan_buffer *counters_buf;
	struct xgpu_vulkan_buffer *dummy_buf;

	uint32_t grid_tri_ids_off;
	uint32_t uploaded_tri_count;
	uint32_t base_tex_meta[TERRAIN_MAX_BASE_TEX][4];
	uint32_t uploaded_base_tex_count;

	int gpu_grid_dirty;
	int gpu_base_tex_dirty;
	int ever_scattered;
	uint64_t last_hit_ssbo_gen;
} g_clutter_gpu;

static int clutter_gpu_get_grid_buffers(VkBuffer *out_tris_vk, VkBuffer *out_grid_vk,
	uint32_t *out_tri_ids_off, uint32_t *out_tri_count)
{
	if (g_clutter_gpu.gpu_grid_dirty || !g_clutter_gpu.ground_tris_buf || !g_clutter_gpu.grid_buf ||
		g_clutter_gpu.uploaded_tri_count == 0u)
		return 0;
	if (out_tris_vk)
		*out_tris_vk = xgpu_vulkan_buffer_handle(g_clutter_gpu.ground_tris_buf);
	if (out_grid_vk)
		*out_grid_vk = xgpu_vulkan_buffer_handle(g_clutter_gpu.grid_buf);
	if (out_tri_ids_off)
		*out_tri_ids_off = g_clutter_gpu.grid_tri_ids_off;
	if (out_tri_count)
		*out_tri_count = g_clutter_gpu.uploaded_tri_count;
	return 1;
}

static void clutter_gpu_mark_grid_dirty(void)
{
	g_terrain_drape_grid_gen++;
	if (!g_terrain_drape_grid_gen)
		g_terrain_drape_grid_gen = 1u;
	g_clutter_gpu.gpu_grid_dirty = 1;
	if (g_clutter_gpu.uploaded_base_tex_count != g_terrain.grid.base_tex_count || !g_clutter_gpu.base_tex_buf)
		g_clutter_gpu.gpu_base_tex_dirty = 1;
	g_clutter_gpu.ever_scattered = 0;
}

static void clutter_gpu_mark_base_tex_dirty(void)
{
	g_clutter_gpu.gpu_base_tex_dirty = 1;
}

static void clutter_gpu_reset_static_buffers(void)
{
	if (g_clutter_gpu.ground_tris_buf)
	{
		xgpu_vulkan_lt2_buffer_free(g_clutter_gpu.ground_tris_buf);
		g_clutter_gpu.ground_tris_buf = NULL;
	}
	if (g_clutter_gpu.grid_buf)
	{
		xgpu_vulkan_lt2_buffer_free(g_clutter_gpu.grid_buf);
		g_clutter_gpu.grid_buf = NULL;
	}
	if (g_clutter_gpu.base_tex_buf)
	{
		xgpu_vulkan_lt2_buffer_free(g_clutter_gpu.base_tex_buf);
		g_clutter_gpu.base_tex_buf = NULL;
	}
	g_clutter_gpu.grid_tri_ids_off = 0u;
	g_clutter_gpu.uploaded_tri_count = 0u;
	g_clutter_gpu.uploaded_base_tex_count = 0u;
	memset(g_clutter_gpu.base_tex_meta, 0, sizeof(g_clutter_gpu.base_tex_meta));
	g_clutter_gpu.gpu_grid_dirty = 1;
	g_clutter_gpu.gpu_base_tex_dirty = 1;
	g_clutter_gpu.ever_scattered = 0;
	g_clutter_gpu.last_hit_ssbo_gen = 0u;
}

static void clutter_gpu_drop_pipeline(VkPipeline *pipe)
{
	if (!*pipe)
		return;
	if (g_clutter_gpu.dropped_count < CLUTTER_GPU_DROPPED_MOST)
	{
		g_clutter_gpu.dropped[g_clutter_gpu.dropped_count].pipeline = *pipe;
		g_clutter_gpu.dropped[g_clutter_gpu.dropped_count].serial = xgpu_vulkan_serial();
		g_clutter_gpu.dropped_count++;
	}
	else if (g_clutter_gpu.vkDestroyPipeline)
	{
		g_clutter_gpu.vkDestroyPipeline(g_clutter_gpu.device, *pipe, NULL);
	}
	*pipe = VK_NULL_HANDLE;
}

static void clutter_gpu_reap_dropped(void)
{
	uint64_t completed = xgpu_vulkan_completed();
	int k, kept = 0;

	for (k = 0; k < g_clutter_gpu.dropped_count; k++)
	{
		if (g_clutter_gpu.dropped[k].serial <= completed && g_clutter_gpu.vkDestroyPipeline)
			g_clutter_gpu.vkDestroyPipeline(g_clutter_gpu.device, g_clutter_gpu.dropped[k].pipeline, NULL);
		else
			g_clutter_gpu.dropped[kept++] = g_clutter_gpu.dropped[k];
	}
	g_clutter_gpu.dropped_count = kept;
}

static void clutter_gpu_check_reloads(void)
{
	unsigned reloads = xgpu_vulkan_lt_shaders_reloads();

	clutter_gpu_reap_dropped();
	if (reloads == g_clutter_gpu.reloads_seen)
		return;
	g_clutter_gpu.reloads_seen = reloads;
	clutter_gpu_drop_pipeline(&g_clutter_gpu.pipe_scatter);
	g_terrain.scatter_dirty = 1;
}

static int clutter_gpu_init(void)
{
	struct xgpu_vulkan_fsr_device dev;
	VkDescriptorSetLayoutBinding bindings[6];
	VkDescriptorSetLayoutCreateInfo set_info;
	VkPushConstantRange push_range;
	VkPipelineLayoutCreateInfo pipe_layout_info;
	VkDescriptorPoolSize pool_sizes[2];
	VkDescriptorPoolCreateInfo pool_info;
	int k;

	if (g_clutter_gpu.made || g_clutter_gpu.failed)
		return g_clutter_gpu.made;
	g_clutter_gpu.failed = 1;
	xgpu_vulkan_lt2_device(&dev);
	if (!dev.device || !dev.get_device_proc_addr)
		return 0;
	g_clutter_gpu.device = dev.device;
	g_clutter_gpu.cache = dev.cache;
#define X(name) g_clutter_gpu.name = (PFN_##name)dev.get_device_proc_addr(dev.device, #name); if (!g_clutter_gpu.name) return 0;
	CLUTTER_GPU_FUNCTIONS(X)
#undef X

	memset(bindings, 0, sizeof(bindings));
	/* 0: ClutterScatterUBO */
	bindings[0].binding = 0;
	bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
	bindings[0].descriptorCount = 1;
	bindings[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	/* 1: GroundTris SSBO, 2: GridData SSBO, 3: BaseTexPixels SSBO, 4: ScatterCounters SSBO, 5: HitTable SSBO */
	for (k = 1; k < 6; k++)
	{
		bindings[k].binding = (uint32_t)k;
		bindings[k].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		bindings[k].descriptorCount = 1;
		bindings[k].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	}

	memset(&set_info, 0, sizeof(set_info));
	set_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	set_info.bindingCount = 6;
	set_info.pBindings = bindings;
	if (g_clutter_gpu.vkCreateDescriptorSetLayout(g_clutter_gpu.device, &set_info, NULL, &g_clutter_gpu.set_layout) != VK_SUCCESS)
		return 0;

	memset(&push_range, 0, sizeof(push_range));
	push_range.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	push_range.offset = 0;
	push_range.size = (uint32_t)sizeof(struct clutter_scatter_push);

	memset(&pipe_layout_info, 0, sizeof(pipe_layout_info));
	pipe_layout_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	pipe_layout_info.setLayoutCount = 1;
	pipe_layout_info.pSetLayouts = &g_clutter_gpu.set_layout;
	pipe_layout_info.pushConstantRangeCount = 1;
	pipe_layout_info.pPushConstantRanges = &push_range;
	if (g_clutter_gpu.vkCreatePipelineLayout(g_clutter_gpu.device, &pipe_layout_info, NULL, &g_clutter_gpu.pipeline_layout) != VK_SUCCESS)
		return 0;

	pool_sizes[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
	pool_sizes[0].descriptorCount = CLUTTER_GPU_POOL_SETS;
	pool_sizes[1].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	pool_sizes[1].descriptorCount = CLUTTER_GPU_POOL_SETS * 5u;
	memset(&pool_info, 0, sizeof(pool_info));
	pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool_info.maxSets = CLUTTER_GPU_POOL_SETS;
	pool_info.poolSizeCount = 2;
	pool_info.pPoolSizes = pool_sizes;
	for (k = 0; k < CLUTTER_GPU_POOLS; k++)
	{
		if (g_clutter_gpu.vkCreateDescriptorPool(g_clutter_gpu.device, &pool_info, NULL, &g_clutter_gpu.pools[k]) != VK_SUCCESS)
			return 0;
	}

	g_clutter_gpu.counters_buf = xgpu_vulkan_buffer_create_device(64u);
	g_clutter_gpu.dummy_buf = xgpu_vulkan_buffer_create_device(256u);
	if (!g_clutter_gpu.counters_buf || !g_clutter_gpu.dummy_buf)
		return 0;

	g_clutter_gpu.reloads_seen = xgpu_vulkan_lt_shaders_reloads();
	g_clutter_gpu.gpu_grid_dirty = 1;
	g_clutter_gpu.gpu_base_tex_dirty = 1;
	g_clutter_gpu.failed = 0;
	g_clutter_gpu.made = 1;
	return 1;
}

static VkPipeline clutter_gpu_make_scatter_pipeline(void)
{
	VkShaderModule mod = xgpu_vulkan_lt2_kernel("lt2_clutter_scatter.comp");
	VkComputePipelineCreateInfo info;
	VkPipeline pipe = VK_NULL_HANDLE;

	if (!mod)
	{
		host_logf(HOST_LOG_WARN, "vulkan: terrain clutter gpu scatter: missing shader lt2_clutter_scatter.comp");
		return VK_NULL_HANDLE;
	}
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
	info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	info.stage.module = mod;
	info.stage.pName = "main";
	info.layout = g_clutter_gpu.pipeline_layout;
	{
		VkResult res;

		if (g_clutter_gpu.cache)
			xgpu_vulkan_pipeline_cache_rdlock();
		res = g_clutter_gpu.vkCreateComputePipelines(g_clutter_gpu.device, g_clutter_gpu.cache, 1, &info, NULL, &pipe);
		if (g_clutter_gpu.cache)
			xgpu_vulkan_pipeline_cache_rdunlock();
		if (res != VK_SUCCESS)
		{
			host_logf(HOST_LOG_WARN, "vulkan: terrain clutter gpu scatter: failed to build compute pipeline");
			return VK_NULL_HANDLE;
		}
	}
	xgpu_vulkan_pipeline_cache_grew(1);
	return pipe;
}

static VkDescriptorSet clutter_gpu_alloc_set(void)
{
	uint64_t serial = xgpu_vulkan_serial();
	uint64_t completed = xgpu_vulkan_completed();
	VkDescriptorSetAllocateInfo alloc;
	VkDescriptorSet set = VK_NULL_HANDLE;
	int k;

	if (g_clutter_gpu.pool_used[g_clutter_gpu.pool_cur] == serial &&
		g_clutter_gpu.pool_alloc[g_clutter_gpu.pool_cur] < CLUTTER_GPU_POOL_SETS)
	{
		memset(&alloc, 0, sizeof(alloc));
		alloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
		alloc.descriptorPool = g_clutter_gpu.pools[g_clutter_gpu.pool_cur];
		alloc.descriptorSetCount = 1;
		alloc.pSetLayouts = &g_clutter_gpu.set_layout;
		if (g_clutter_gpu.vkAllocateDescriptorSets(g_clutter_gpu.device, &alloc, &set) == VK_SUCCESS)
		{
			g_clutter_gpu.pool_alloc[g_clutter_gpu.pool_cur]++;
			return set;
		}
	}

	for (k = 0; k < CLUTTER_GPU_POOLS; k++)
	{
		int idx = (g_clutter_gpu.pool_cur + 1 + k) % CLUTTER_GPU_POOLS;

		if (g_clutter_gpu.pool_used[idx] <= completed)
		{
			g_clutter_gpu.vkResetDescriptorPool(g_clutter_gpu.device, g_clutter_gpu.pools[idx], 0);
			g_clutter_gpu.pool_alloc[idx] = 0;
			g_clutter_gpu.pool_cur = idx;
			break;
		}
	}
	memset(&alloc, 0, sizeof(alloc));
	alloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	alloc.descriptorPool = g_clutter_gpu.pools[g_clutter_gpu.pool_cur];
	alloc.descriptorSetCount = 1;
	alloc.pSetLayouts = &g_clutter_gpu.set_layout;
	if (g_clutter_gpu.vkAllocateDescriptorSets(g_clutter_gpu.device, &alloc, &set) != VK_SUCCESS)
		return VK_NULL_HANDLE;
	g_clutter_gpu.pool_used[g_clutter_gpu.pool_cur] = serial;
	g_clutter_gpu.pool_alloc[g_clutter_gpu.pool_cur]++;
	return set;
}

static void clutter_gpu_barrier(VkCommandBuffer cmd, VkPipelineStageFlags src_stage, VkAccessFlags src_access,
	VkPipelineStageFlags dst_stage, VkAccessFlags dst_access)
{
	VkMemoryBarrier mb;

	memset(&mb, 0, sizeof(mb));
	mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	mb.srcAccessMask = src_access;
	mb.dstAccessMask = dst_access;
	g_clutter_gpu.vkCmdPipelineBarrier(cmd, src_stage, dst_stage, 0, 1, &mb, 0, NULL, 0, NULL);
}

/* Upload immutable static SSBO data into device-local memory via early_commands() staging copies. */
static int clutter_gpu_upload_device_buf(struct xgpu_vulkan_buffer **dst, const void *src, uint32_t bytes)
{
	struct xgpu_vulkan_buffer *buf;
	VkBuffer dst_vk;
	uint32_t off = 0u;

	if (*dst)
	{
		xgpu_vulkan_lt2_buffer_free(*dst);
		*dst = NULL;
	}
	if (!src || !bytes)
		return 1;
	buf = xgpu_vulkan_buffer_create_device(bytes);
	if (!buf)
		return 0;
	dst_vk = xgpu_vulkan_buffer_handle(buf);
	while (off < bytes)
	{
		uint32_t chunk = bytes - off;
		struct xgpu_vulkan_range range;
		void *staging;
		VkCommandBuffer cmd;
		VkBufferCopy copy;

		if (chunk > CLUTTER_GPU_UPLOAD_CHUNK)
			chunk = CLUTTER_GPU_UPLOAD_CHUNK;
		staging = xgpu_vulkan_upload(chunk, 16u, &range);
		if (!staging)
		{
			xgpu_vulkan_lt2_buffer_free(buf);
			return 0;
		}
		memcpy(staging, (const uint8_t *)src + off, chunk);
		cmd = xgpu_vulkan_early_commands();
		memset(&copy, 0, sizeof(copy));
		copy.srcOffset = range.offset;
		copy.dstOffset = off;
		copy.size = chunk;
		g_clutter_gpu.vkCmdCopyBuffer(cmd, range.buffer, dst_vk, 1, &copy);
		off += chunk;
	}
	*dst = buf;
	return 1;
}

static int clutter_gpu_upload_static_grid(const struct terrain_grid_state *gs)
{
	uint32_t tri_count = gs->ground_tri_count;
	uint32_t cell_total = gs->grid_w * gs->grid_h;
	uint32_t offsets_count = cell_total + 1u;
	uint32_t refs_count = gs->grid_total_refs ? gs->grid_total_refs : 1u;
	uint32_t tri_bytes, grid_bytes, i;
	float *tri_pack;
	uint32_t *grid_pack;
	int ok;

	if (!tri_count || !cell_total || !gs->ground_tris || !gs->grid_offsets || !gs->grid_tri_ids)
		return 0;

	/* 5 x vec4 (20 floats = 80 bytes) per ground triangle */
	if ((uint64_t)tri_count * 80u > (uint64_t)UINT32_MAX ||
		(uint64_t)(offsets_count + refs_count) * 4u > (uint64_t)UINT32_MAX)
		return 0;
	tri_bytes = tri_count * 80u;
	grid_bytes = (offsets_count + refs_count) * 4u;

	tri_pack = (float *)malloc(tri_bytes);
	grid_pack = (uint32_t *)malloc(grid_bytes);
	if (!tri_pack || !grid_pack)
	{
		free(tri_pack);
		free(grid_pack);
		return 0;
	}

	for (i = 0u; i < tri_count; i++)
	{
		const struct terrain_ground_tri *gt = &gs->ground_tris[i];
		float *dst = tri_pack + (size_t)i * 20u;
		uint32_t mat_flags = (uint32_t)gt->mat |
			((uint32_t)(gt->is_grass_name ? 1u : 0u) << 16u) |
			((uint32_t)(gt->has_overhang ? 1u : 0u) << 17u) |
			((uint32_t)gt->shade_canopy << 24u);

		dst[0]  = gt->p0[0];
		dst[1]  = gt->p0[1];
		dst[2]  = gt->p0[2];
		dst[3]  = gt->dz1;

		dst[4]  = gt->uv0[0];
		dst[5]  = gt->uv0[1];
		dst[6]  = gt->dz2;
		memcpy(&dst[7], &mat_flags, sizeof(mat_flags));

		dst[8]  = gt->du1;
		dst[9]  = gt->dv1;
		dst[10] = gt->du2;
		dst[11] = gt->dv2;

		dst[12] = gt->fn[0];
		dst[13] = gt->fn[1];
		dst[14] = gt->fn[2];
		dst[15] = gt->e1x_inv;

		{
			uint32_t cluster_u32 = (uint32_t)gt->cluster;
			dst[16] = gt->e1y_inv;
			dst[17] = gt->e2x_inv;
			dst[18] = gt->e2y_inv;
			memcpy(&dst[19], &cluster_u32, sizeof(cluster_u32));
		}
	}

	memcpy(grid_pack, gs->grid_offsets, (size_t)offsets_count * sizeof(uint32_t));
	memcpy(grid_pack + offsets_count, gs->grid_tri_ids, (size_t)refs_count * sizeof(uint32_t));

	ok = clutter_gpu_upload_device_buf(&g_clutter_gpu.ground_tris_buf, tri_pack, tri_bytes) &&
		clutter_gpu_upload_device_buf(&g_clutter_gpu.grid_buf, grid_pack, grid_bytes);
	free(tri_pack);
	free(grid_pack);

	if (!ok)
		return 0;
	g_clutter_gpu.grid_tri_ids_off = offsets_count;
	g_clutter_gpu.uploaded_tri_count = tri_count;
	g_clutter_gpu.gpu_grid_dirty = 0;
	host_logf(HOST_LOG_INFO,
		"vulkan: terrain clutter gpu grid uploaded: %u tris (%.2f MB), %ux%u cells + %u refs (%.2f MB)",
		tri_count, (double)tri_bytes / (1024.0 * 1024.0),
		gs->grid_w, gs->grid_h, gs->grid_total_refs, (double)grid_bytes / (1024.0 * 1024.0));
	return 1;
}

static int clutter_gpu_upload_base_textures(const struct terrain_grid_state *gs)
{
	uint64_t total_pixels = 0u;
	uint32_t ti, count = gs->base_tex_count, out_n = 0u;
	uint32_t *packed = NULL;
	uint32_t cursor = 0u;
	int ok = 1;

	if (count > TERRAIN_MAX_BASE_TEX)
		count = TERRAIN_MAX_BASE_TEX;
	memset(g_clutter_gpu.base_tex_meta, 0, sizeof(g_clutter_gpu.base_tex_meta));
	for (ti = 0u; ti < count; ti++)
	{
		const struct terrain_base_tex_entry *e = &gs->base_tex[ti];
		if (!e->valid || !e->rgba || !e->width || !e->height)
			continue;
		total_pixels += (uint64_t)e->width * (uint64_t)e->height;
	}
	if (total_pixels == 0u)
	{
		if (g_clutter_gpu.base_tex_buf)
		{
			xgpu_vulkan_lt2_buffer_free(g_clutter_gpu.base_tex_buf);
			g_clutter_gpu.base_tex_buf = NULL;
		}
		g_clutter_gpu.uploaded_base_tex_count = 0u;
		g_clutter_gpu.gpu_base_tex_dirty = 0;
		return 1;
	}
	if (total_pixels * 4u > (uint64_t)UINT32_MAX)
		return 0;
	packed = (uint32_t *)malloc((size_t)(total_pixels * 4u));
	if (!packed)
		return 0;

	for (ti = 0u; ti < count && out_n < TERRAIN_MAX_BASE_TEX; ti++)
	{
		const struct terrain_base_tex_entry *e = &gs->base_tex[ti];
		uint32_t n_pix, p;

		if (!e->valid || !e->rgba || !e->width || !e->height)
			continue;
		n_pix = e->width * e->height;
		for (p = 0u; p < n_pix; p++)
		{
			const uint8_t *px = e->rgba + (size_t)p * 4u;
			packed[cursor + p] = (uint32_t)px[0] |
				((uint32_t)px[1] << 8u) |
				((uint32_t)px[2] << 16u) |
				((uint32_t)px[3] << 24u);
		}
		g_clutter_gpu.base_tex_meta[out_n][0] = cursor;
		g_clutter_gpu.base_tex_meta[out_n][1] = (e->width & 0xFFFFu) | ((e->height & 0xFFFFu) << 16u);
		g_clutter_gpu.base_tex_meta[out_n][2] = (uint32_t)e->mat | ((uint32_t)(e->has_blend_a ? 1u : 0u) << 16u);
		g_clutter_gpu.base_tex_meta[out_n][3] = 0u;
		cursor += n_pix;
		out_n++;
	}

	ok = clutter_gpu_upload_device_buf(&g_clutter_gpu.base_tex_buf, packed, cursor * 4u);
	free(packed);
	if (!ok)
		return 0;
	g_clutter_gpu.uploaded_base_tex_count = out_n;
	g_clutter_gpu.gpu_base_tex_dirty = 0;
	return 1;
}

/* Per-surface adaptive prototype budgets summing to exactly XGPU_TERRAIN_CLUTTER_MAX_INSTANCES (8192)
 * using the decoded ground grass_coverage ratio so bare desert/snow/beach surfaces never starve. */
static void clutter_gpu_proto_budgets(uint32_t biome,
	uint32_t out_first[XGPU_TERRAIN_CLUTTER_PROTO_COUNT],
	uint32_t out_cap[XGPU_TERRAIN_CLUTTER_PROTO_COUNT])
{
	float grass_ratio = terrain_grid_grass_ratio(&g_terrain.grid);
	xgpu_terrain_compute_proto_budgets(biome, grass_ratio, out_first, out_cap);
}

int xgpu_vulkan_terrain_gpu_scatter_step(const struct xgpu_terrain_clutter_gpu_scatter_params *params,
	int *out_scattered, int *out_trails_written,
	uint32_t out_proto_first[XGPU_TERRAIN_CLUTTER_PROTO_COUNT],
	uint32_t out_proto_count[XGPU_TERRAIN_CLUTTER_PROTO_COUNT])
{
	const struct terrain_grid_state *gs = &g_terrain.grid;
	VkBuffer hit_vk;
	struct xgpu_vulkan_range u_range;
	struct clutter_scatter_ubo *u;
	VkDescriptorSet set0;
	VkDescriptorBufferInfo buf_info[6];
	VkWriteDescriptorSet writes[6];
	VkCommandBuffer cmd;
	uint32_t proto_first[XGPU_TERRAIN_CLUTTER_PROTO_COUNT];
	uint32_t proto_cap[XGPU_TERRAIN_CLUTTER_PROTO_COUNT];
	uint32_t biome, p, r, near_count = 0u, trail_count = 0u;
	int has_grass, has_outer_scree, need_scatter = 0, need_trails = 0, uploaded_static = 0;
	float stone_step, inv_stone_step, r_outer_scatter;

	if (out_scattered)
		*out_scattered = 0;
	if (out_trails_written)
		*out_trails_written = 0;
	if (!xgpu_vulkan_terrain_clutter_gpu_scatter_enabled() || !params ||
		!params->hit_buffer_vk_ptr || !params->eye || !xgpu_vulkan_terrain_clutter_ready(&biome))
		return 0;
	if (!isfinite(params->eye[0]) || !isfinite(params->eye[1]))
		return 0;
	hit_vk = *(const VkBuffer *)params->hit_buffer_vk_ptr;
	if (!hit_vk || !params->inst_base_word_next)
		return 0;
	if (!clutter_gpu_init())
		return 0;

	clutter_gpu_check_reloads();
	if (!g_clutter_gpu.pipe_scatter)
		g_clutter_gpu.pipe_scatter = clutter_gpu_make_scatter_pipeline();
	if (!g_clutter_gpu.pipe_scatter)
		return 0;

	/* Track smooth horizontal travel velocity (Warthog/Ghost anticipation up to +1.20 wu ahead of
	 * travel direction, strictly bounded so SCATTER_MARGIN (2.40) > MAX_LEAD (1.20) + GPU_HYST (0.85)
	 * -> 100% pop-free in all 360 degrees even on instant 180-degree camera turns!). */
	{
		const float GPU_ANCHOR_HYST = 0.85f;
		const float MAX_VEL_LEAD = 1.20f;
		if (g_terrain.prev_eye_valid)
		{
			float vx = params->eye[0] - g_terrain.prev_eye[0];
			float vy = params->eye[1] - g_terrain.prev_eye[1];
			float v2 = vx * vx + vy * vy;
			if (v2 > 16.0f)
			{
				/* Teleport / respawn: reset velocity lead cleanly */
				g_terrain.vel_lead_xy[0] = 0.0f;
				g_terrain.vel_lead_xy[1] = 0.0f;
			}
			else
			{
				float speed = sqrtf(v2);
				float target_lx = 0.0f, target_ly = 0.0f;
				if (speed > 0.03f)
				{
					/* Smoothly ramp forward lead when moving fast (Warthog ~0.08..0.25 wu/frame) */
					float lead_mag = terrain_clampf((speed - 0.03f) * 14.0f, 0.0f, MAX_VEL_LEAD);
					target_lx = (vx / speed) * lead_mag;
					target_ly = (vy / speed) * lead_mag;
				}
				g_terrain.vel_lead_xy[0] = g_terrain.vel_lead_xy[0] * 0.82f + target_lx * 0.18f;
				g_terrain.vel_lead_xy[1] = g_terrain.vel_lead_xy[1] * 0.82f + target_ly * 0.18f;
			}
		}
		g_terrain.prev_eye[0] = params->eye[0];
		g_terrain.prev_eye[1] = params->eye[1];
		g_terrain.prev_eye[2] = params->eye[2];
		g_terrain.prev_eye_valid = 1;

		if (g_terrain.scatter_dirty || !g_terrain.anchor_valid || !g_clutter_gpu.ever_scattered ||
			g_clutter_gpu.gpu_grid_dirty || g_clutter_gpu.gpu_base_tex_dirty ||
			params->hit_ssbo_gen != g_clutter_gpu.last_hit_ssbo_gen)
		{
			need_scatter = 1;
		}
		else
		{
			float dx = params->eye[0] - g_terrain.last_anchor_eye[0];
			float dy = params->eye[1] - g_terrain.last_anchor_eye[1];
			float dz = params->eye[2] - g_terrain.last_anchor_eye[2];
			if (dx * dx + dy * dy > GPU_ANCHOR_HYST * GPU_ANCHOR_HYST ||
				fabsf(dz) > XGPU_TERRAIN_CLUTTER_ANCHOR_HYST_Z)
				need_scatter = 1;
		}
	}

	trail_count = (params->trail_pos && params->trail_dir) ? params->trail_count : 0u;
	if (trail_count > XGPU_TERRAIN_CLUTTER_TRAIL_MAX)
		trail_count = XGPU_TERRAIN_CLUTTER_TRAIL_MAX;
	if ((params->update_trails || need_scatter) && trail_count > 0u && params->trail_base_word_next != 0u &&
		(need_scatter || params->inst_base_word_active != 0u))
		need_trails = 1;

	/* 0.00 ms steady-state fast path */
	if (!need_scatter && !need_trails)
		return 1;

	if (need_scatter)
	{
		if (g_clutter_gpu.gpu_grid_dirty || !g_clutter_gpu.ground_tris_buf || !g_clutter_gpu.grid_buf)
		{
			if (!clutter_gpu_upload_static_grid(gs))
				return 0;
			uploaded_static = 1;
		}
		if (g_clutter_gpu.gpu_base_tex_dirty)
		{
			if (!clutter_gpu_upload_base_textures(gs))
				return 0;
			uploaded_static = 1;
		}
	}

	clutter_gpu_proto_budgets(biome, proto_first, proto_cap);
	{
		const struct terrain_biome_clutter_spec *bspec = terrain_biome_clutter_spec_get(biome);
		has_grass = bspec->has_grass ? 1 : 0;
		has_outer_scree = bspec->has_outer_scree ? 1 : 0;
		stone_step = bspec->stone_step;
	}
	inv_stone_step = 1.0f / stone_step;

	u = (struct clutter_scatter_ubo *)xgpu_vulkan_upload((uint32_t)sizeof(*u), 256u, &u_range);
	if (!u)
		return 0;
	memset(u, 0, sizeof(*u));

	{
		float anchor_x = params->eye[0] + g_terrain.vel_lead_xy[0];
		float anchor_y = params->eye[1] + g_terrain.vel_lead_xy[1];
		u->eye_step[0] = anchor_x;
		u->eye_step[1] = anchor_y;
		u->eye_step[2] = params->eye[2];
		u->eye_step[3] = stone_step;
	}

	clutter_gpu_tier_radii(&r_outer_scatter, NULL, NULL);
	u->grid_origin[0] = gs->grid_min_x;
	u->grid_origin[1] = gs->grid_min_y;
	u->grid_origin[2] = gs->grid_inv_cell_sz;
	u->grid_origin[3] = r_outer_scatter;

	u->grid_dims[0] = gs->grid_w;
	u->grid_dims[1] = gs->grid_h;
	u->grid_dims[2] = g_clutter_gpu.grid_tri_ids_off;
	u->grid_dims[3] = g_clutter_gpu.uploaded_tri_count;

	u->meta[0] = biome;
	u->meta[1] = (uint32_t)has_grass;
	u->meta[2] = (uint32_t)has_outer_scree;
	u->meta[3] = g_clutter_gpu.uploaded_base_tex_count;

	for (p = 0u; p < XGPU_TERRAIN_CLUTTER_PROTO_COUNT; p++)
	{
		u->proto_slice[p][0] = proto_first[p];
		u->proto_slice[p][1] = proto_cap[p];
	}
	/* Pack optional waterline elevation into unused proto_slice[0].zw, live camera forward XY into
	 * proto_slice[1].zw, un-leaded live eye XY into proto_slice[2].zw, and cam_fwd_valid into
	 * proto_slice[3].z (zero UBO size growth: stays 418 * 16 = 6688 bytes). */
	u->proto_slice[0][2] = gs->has_water_z ? 1u : 0u;
	u->proto_slice[0][3] = terrain_f32_bits(gs->water_z);
	u->proto_slice[1][2] = terrain_f32_bits(g_terrain.cam_fwd_valid ? g_terrain.cam_fwd_xy[0] : 0.0f);
	u->proto_slice[1][3] = terrain_f32_bits(g_terrain.cam_fwd_valid ? g_terrain.cam_fwd_xy[1] : 0.0f);
	u->proto_slice[2][2] = terrain_f32_bits(params->eye[0]);
	u->proto_slice[2][3] = terrain_f32_bits(params->eye[1]);
	u->proto_slice[3][2] = g_terrain.cam_fwd_valid ? 1u : 0u;
	u->proto_slice[3][3] = 0u;
	memcpy(u->base_tex_meta, g_clutter_gpu.base_tex_meta, sizeof(u->base_tex_meta));

	if (need_scatter)
	{
		float anchor_x = u->eye_step[0];
		float anchor_y = u->eye_step[1];
		for (r = 0u; r < gs->rock_count && near_count < CLUTTER_GPU_MAX_NEAR_ROCKS; r++)
		{
			float dx = gs->rocks[r].cx - anchor_x;
			float dy = gs->rocks[r].cy - anchor_y;
			float reach = r_outer_scatter + gs->rocks[r].radius + 2.4f;
			if (fabsf(dx) <= reach && fabsf(dy) <= reach)
			{
				u->near_rocks[near_count][0] = gs->rocks[r].cx;
				u->near_rocks[near_count][1] = gs->rocks[r].cy;
				u->near_rocks[near_count][2] = gs->rocks[r].cz;
				u->near_rocks[near_count][3] = gs->rocks[r].radius;
				near_count++;
			}
		}
	}

	if (need_trails)
	{
		float min_x = params->trail_pos[0][0] - params->trail_pos[0][3];
		float max_x = params->trail_pos[0][0] + params->trail_pos[0][3];
		float min_y = params->trail_pos[0][1] - params->trail_pos[0][3];
		float max_y = params->trail_pos[0][1] + params->trail_pos[0][3];
		uint32_t ti;

		for (ti = 1u; ti < trail_count; ti++)
		{
			float x = params->trail_pos[ti][0], y = params->trail_pos[ti][1], rad = params->trail_pos[ti][3];
			if (x - rad < min_x) min_x = x - rad;
			if (x + rad > max_x) max_x = x + rad;
			if (y - rad < min_y) min_y = y - rad;
			if (y + rad > max_y) max_y = y + rad;
		}
		u->trail_aabb[0] = min_x;
		u->trail_aabb[1] = max_x;
		u->trail_aabb[2] = min_y;
		u->trail_aabb[3] = max_y;
		memcpy(u->trail_pos, params->trail_pos, (size_t)trail_count * sizeof(float) * 4u);
		memcpy(u->trail_dir, params->trail_dir, (size_t)trail_count * sizeof(float) * 4u);
	}

	u->target_words[0] = need_scatter ? params->inst_base_word_next : params->inst_base_word_active;
	u->target_words[1] = need_trails ? params->trail_base_word_next : 0u;
	u->target_words[2] = near_count;
	u->target_words[3] = need_trails ? trail_count : 0u;

	set0 = clutter_gpu_alloc_set();
	if (!set0)
		return 0;

	memset(buf_info, 0, sizeof(buf_info));
	buf_info[0].buffer = u_range.buffer;
	buf_info[0].offset = u_range.offset;
	buf_info[0].range = sizeof(struct clutter_scatter_ubo);
	buf_info[1].buffer = xgpu_vulkan_buffer_handle(g_clutter_gpu.ground_tris_buf ?
		g_clutter_gpu.ground_tris_buf : g_clutter_gpu.dummy_buf);
	buf_info[1].range = VK_WHOLE_SIZE;
	buf_info[2].buffer = xgpu_vulkan_buffer_handle(g_clutter_gpu.grid_buf ?
		g_clutter_gpu.grid_buf : g_clutter_gpu.dummy_buf);
	buf_info[2].range = VK_WHOLE_SIZE;
	buf_info[3].buffer = xgpu_vulkan_buffer_handle(g_clutter_gpu.base_tex_buf ?
		g_clutter_gpu.base_tex_buf : g_clutter_gpu.dummy_buf);
	buf_info[3].range = VK_WHOLE_SIZE;
	buf_info[4].buffer = xgpu_vulkan_buffer_handle(g_clutter_gpu.counters_buf);
	buf_info[4].range = VK_WHOLE_SIZE;
	buf_info[5].buffer = hit_vk;
	buf_info[5].range = VK_WHOLE_SIZE;

	memset(writes, 0, sizeof(writes));
	for (p = 0u; p < 6u; p++)
	{
		writes[p].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[p].dstSet = set0;
		writes[p].dstBinding = p;
		writes[p].descriptorCount = 1;
		writes[p].descriptorType = (p == 0u) ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		writes[p].pBufferInfo = &buf_info[p];
	}
	g_clutter_gpu.vkUpdateDescriptorSets(g_clutter_gpu.device, 6, writes, 0, NULL);

	/* Acquire early_commands() AFTER all xgpu_vulkan_upload() calls in case the ring flushed */
	cmd = xgpu_vulkan_early_commands();
	if (uploaded_static)
	{
		clutter_gpu_barrier(cmd,
			VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
			VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
	}
	clutter_gpu_barrier(cmd,
		VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
			VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
		VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT,
		VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
		VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);

	g_clutter_gpu.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_clutter_gpu.pipe_scatter);
	g_clutter_gpu.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_clutter_gpu.pipeline_layout,
		0, 1, &set0, 0, NULL);

	if (need_scatter)
	{
		struct clutter_scatter_push pc;
		const float STEP = XGPU_TERRAIN_CLUTTER_GRASS_STEP;
		const float INV_STEP = 1.0f / STEP;
		const float GPU_R_LOD0_SCATTER = XGPU_TERRAIN_CLUTTER_R_NEAR_HERO;
		const float GPU_R_LOD1_SCATTER = XGPU_TERRAIN_CLUTTER_R_INNER_SCATTER;
		const float anchor_x = params->eye[0] + g_terrain.vel_lead_xy[0];
		const float anchor_y = params->eye[1] + g_terrain.vel_lead_xy[1];
		const int has_stones = (proto_cap[6] + proto_cap[7] + proto_cap[8] +
			proto_cap[9] + proto_cap[10] + proto_cap[11]) > 0u;

		/* Phase 0: Clear all 65,536 HitTable clutter slots + 16 atomic counters (1024 WGs x 64 threads) */
		pc.phase = 0u;
		pc.gx0 = 0;
		pc.gy0 = 0;
		pc.dims = 0u;
		g_clutter_gpu.vkCmdPushConstants(cmd, g_clutter_gpu.pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT,
			0, (uint32_t)sizeof(pc), &pc);
		g_clutter_gpu.vkCmdDispatch(cmd, (XGPU_TERRAIN_CLUTTER_MAX_INSTANCES + 63u) / 64u, 1u, 1u);

		clutter_gpu_barrier(cmd,
			VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
			VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);

		/* Wave 57A — Phase 7: View-Weighted Ultra-Near Micro-Ring (MICRO_STEP = 0.06 wu = 18.3 cm,
		 * centered on un-leaded live eye, r <= 4.25 wu; 360-deg safety halo 0..2.2 wu + 203-deg forward cone).
		 * Dispatched FIRST so immediate foreground tufts ALWAYS claim proto 0/1 slots before outer LOD0! */
		if (has_grass)
		{
			const float MICRO_STEP = XGPU_TERRAIN_CLUTTER_MICRO_STEP;
			const float INV_MICRO_STEP = 1.0f / MICRO_STEP;
			const float GPU_R_MICRO = g_terrain.cam_fwd_valid ? XGPU_TERRAIN_CLUTTER_R_MICRO_SCATTER : 3.20f;
			const float live_x = params->eye[0];
			const float live_y = params->eye[1];
			int32_t gx0 = (int32_t)floorf((live_x - GPU_R_MICRO) * INV_MICRO_STEP) - 1;
			int32_t gx1 = (int32_t)floorf((live_x + GPU_R_MICRO) * INV_MICRO_STEP) + 1;
			int32_t gy0 = (int32_t)floorf((live_y - GPU_R_MICRO) * INV_MICRO_STEP) - 1;
			int32_t gy1 = (int32_t)floorf((live_y + GPU_R_MICRO) * INV_MICRO_STEP) + 1;
			uint32_t cx = (uint32_t)(gx1 - gx0 + 1);
			uint32_t cy = (uint32_t)(gy1 - gy0 + 1);

			pc.phase = 7u;
			pc.gx0 = gx0;
			pc.gy0 = gy0;
			pc.dims = (cx & 0xFFFFu) | ((cy & 0xFFFFu) << 16u);
			g_clutter_gpu.vkCmdPushConstants(cmd, g_clutter_gpu.pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT,
				0, (uint32_t)sizeof(pc), &pc);
			g_clutter_gpu.vkCmdDispatch(cmd, (cx + 7u) / 8u, (cy + 7u) / 8u, 1u);

			clutter_gpu_barrier(cmd,
				VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
				VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
		}

		/* Ring 0 — Phase 1: LOD0 Fine Near Blade Carpet (d <= 11.60 wu, STEP = 0.10 wu, view-weighted) */
		if (has_grass)
		{
			int32_t gx0 = (int32_t)floorf((anchor_x - GPU_R_LOD0_SCATTER) * INV_STEP) - 1;
			int32_t gx1 = (int32_t)floorf((anchor_x + GPU_R_LOD0_SCATTER) * INV_STEP) + 1;
			int32_t gy0 = (int32_t)floorf((anchor_y - GPU_R_LOD0_SCATTER) * INV_STEP) - 1;
			int32_t gy1 = (int32_t)floorf((anchor_y + GPU_R_LOD0_SCATTER) * INV_STEP) + 1;
			uint32_t cx = (uint32_t)(gx1 - gx0 + 1);
			uint32_t cy = (uint32_t)(gy1 - gy0 + 1);

			pc.phase = 1u;
			pc.gx0 = gx0;
			pc.gy0 = gy0;
			pc.dims = (cx & 0xFFFFu) | ((cy & 0xFFFFu) << 16u);
			g_clutter_gpu.vkCmdPushConstants(cmd, g_clutter_gpu.pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT,
				0, (uint32_t)sizeof(pc), &pc);
			g_clutter_gpu.vkCmdDispatch(cmd, (cx + 7u) / 8u, (cy + 7u) / 8u, 1u);
		}

		/* Ring 0 — Phase 2: Near Hero Stone/Cobble/Wrack Disk (d <= R_STONE_SCATTER = 9.50 wu, disjoint slices) */
		if (has_stones)
		{
			int32_t gx0 = (int32_t)floorf((anchor_x - XGPU_TERRAIN_CLUTTER_R_STONE_SCATTER) * inv_stone_step) - 1;
			int32_t gx1 = (int32_t)floorf((anchor_x + XGPU_TERRAIN_CLUTTER_R_STONE_SCATTER) * inv_stone_step) + 1;
			int32_t gy0 = (int32_t)floorf((anchor_y - XGPU_TERRAIN_CLUTTER_R_STONE_SCATTER) * inv_stone_step) - 1;
			int32_t gy1 = (int32_t)floorf((anchor_y + XGPU_TERRAIN_CLUTTER_R_STONE_SCATTER) * inv_stone_step) + 1;
			uint32_t cx = (uint32_t)(gx1 - gx0 + 1);
			uint32_t cy = (uint32_t)(gy1 - gy0 + 1);

			pc.phase = 2u;
			pc.gx0 = gx0;
			pc.gy0 = gy0;
			pc.dims = (cx & 0xFFFFu) | ((cy & 0xFFFFu) << 16u);
			g_clutter_gpu.vkCmdPushConstants(cmd, g_clutter_gpu.pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT,
				0, (uint32_t)sizeof(pc), &pc);
			g_clutter_gpu.vkCmdDispatch(cmd, (cx + 7u) / 8u, (cy + 7u) / 8u, 1u);
		}

		/* Stratified Ring Barrier 0->1: LOD0 Near Foreground ALWAYS claims slots before LOD1 Mid Carpet! */
		if (has_grass || (has_stones && has_outer_scree))
		{
			clutter_gpu_barrier(cmd,
				VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
				VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
		}

		/* Ring 1 — Phase 6: LOD1 Mid Seamless Carpet (3.20 <= d <= 24.90 wu, exact world-locked 2x2 checkerboard!) */
		if (has_grass)
		{
			int32_t gx_min = (int32_t)floorf((anchor_x - GPU_R_LOD1_SCATTER) * INV_STEP) - 4;
			int32_t gx_max = (int32_t)floorf((anchor_x + GPU_R_LOD1_SCATTER) * INV_STEP) + 4;
			int32_t gy_min = (int32_t)floorf((anchor_y - GPU_R_LOD1_SCATTER) * INV_STEP) - 2;
			int32_t gy_max = (int32_t)floorf((anchor_y + GPU_R_LOD1_SCATTER) * INV_STEP) + 2;
			int32_t gx0 = gx_min & ~3;
			int32_t gy0 = gy_min & ~1;
			uint32_t cx = (uint32_t)((gx_max - gx0) / 4 + 2);
			uint32_t cy = (uint32_t)((gy_max - gy0) / 2 + 2);

			pc.phase = 6u;
			pc.gx0 = gx0;
			pc.gy0 = gy0;
			pc.dims = (cx & 0xFFFFu) | ((cy & 0xFFFFu) << 16u);
			g_clutter_gpu.vkCmdPushConstants(cmd, g_clutter_gpu.pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT,
				0, (uint32_t)sizeof(pc), &pc);
			g_clutter_gpu.vkCmdDispatch(cmd, (cx + 7u) / 8u, (cy + 7u) / 8u, 1u);
		}

		/* Ring 1 — Phase 4: Mid/Far Coarse Stone Ring (checkerboard ((gx^gy)&1)==0, d <= 17.50 wu) */
		if (has_stones && has_outer_scree)
		{
			int32_t gx_min = (int32_t)floorf((anchor_x - XGPU_TERRAIN_CLUTTER_R_HERO_STONE_SCATTER) * inv_stone_step) - 2;
			int32_t gx_max = (int32_t)floorf((anchor_x + XGPU_TERRAIN_CLUTTER_R_HERO_STONE_SCATTER) * inv_stone_step) + 2;
			int32_t gy0 = (int32_t)floorf((anchor_y - XGPU_TERRAIN_CLUTTER_R_HERO_STONE_SCATTER) * inv_stone_step) - 1;
			int32_t gy1 = (int32_t)floorf((anchor_y + XGPU_TERRAIN_CLUTTER_R_HERO_STONE_SCATTER) * inv_stone_step) + 1;
			int32_t gx0 = gx_min - 1;
			uint32_t cx = (uint32_t)((gx_max - gx0) / 2 + 2);
			uint32_t cy = (uint32_t)(gy1 - gy0 + 1);

			pc.phase = 4u;
			pc.gx0 = gx0;
			pc.gy0 = gy0;
			pc.dims = (cx & 0xFFFFu) | ((cy & 0xFFFFu) << 16u);
			g_clutter_gpu.vkCmdPushConstants(cmd, g_clutter_gpu.pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT,
				0, (uint32_t)sizeof(pc), &pc);
			g_clutter_gpu.vkCmdDispatch(cmd, (cx + 7u) / 8u, (cy + 7u) / 8u, 1u);
		}

		/* Stratified Ring Barrier 1->2: LOD1 Mid Field claims slots before LOD2 Far Macro Mats! */
		if (has_grass)
		{
			clutter_gpu_barrier(cmd,
				VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
				VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
		}

		/* Ring 2 — Phase 3: LOD2 Far Macro Turf Mats (13.00 <= d <= r_outer_scatter, exact world-locked 4x4 checkerboard!) */
		if (has_grass)
		{
			int32_t gx_min = (int32_t)floorf((anchor_x - r_outer_scatter) * INV_STEP) - 8;
			int32_t gx_max = (int32_t)floorf((anchor_x + r_outer_scatter) * INV_STEP) + 8;
			int32_t gy_min = (int32_t)floorf((anchor_y - r_outer_scatter) * INV_STEP) - 4;
			int32_t gy_max = (int32_t)floorf((anchor_y + r_outer_scatter) * INV_STEP) + 4;
			int32_t gx0 = gx_min & ~7;
			int32_t gy0 = gy_min & ~3;
			uint32_t cx = (uint32_t)((gx_max - gx0) / 8 + 2);
			uint32_t cy = (uint32_t)((gy_max - gy0) / 4 + 2);

			pc.phase = 3u;
			pc.gx0 = gx0;
			pc.gy0 = gy0;
			pc.dims = (cx & 0xFFFFu) | ((cy & 0xFFFFu) << 16u);
			g_clutter_gpu.vkCmdPushConstants(cmd, g_clutter_gpu.pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT,
				0, (uint32_t)sizeof(pc), &pc);
			g_clutter_gpu.vkCmdDispatch(cmd, (cx + 7u) / 8u, (cy + 7u) / 8u, 1u);
		}
	}

	if (need_trails)
	{
		struct clutter_scatter_push pc;

		if (need_scatter)
		{
			clutter_gpu_barrier(cmd,
				VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
				VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
		}
		pc.phase = 5u;
		pc.gx0 = 0;
		pc.gy0 = 0;
		pc.dims = 0u;
		g_clutter_gpu.vkCmdPushConstants(cmd, g_clutter_gpu.pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT,
			0, (uint32_t)sizeof(pc), &pc);
		g_clutter_gpu.vkCmdDispatch(cmd, (XGPU_TERRAIN_CLUTTER_MAX_INSTANCES + 63u) / 64u, 1u, 1u);
	}

	/* Make HitTable instance & trail writes visible to Mode 0 vertex pull and Mode 2 cull/draw */
	clutter_gpu_barrier(cmd,
		VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
		VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);

	if (need_scatter)
	{
		g_terrain.last_anchor_eye[0] = params->eye[0];
		g_terrain.last_anchor_eye[1] = params->eye[1];
		g_terrain.last_anchor_eye[2] = params->eye[2];
		g_terrain.anchor_valid = 1;
		if (g_terrain.cam_fwd_valid)
		{
			g_terrain.last_anchor_fwd[0] = g_terrain.cam_fwd_xy[0];
			g_terrain.last_anchor_fwd[1] = g_terrain.cam_fwd_xy[1];
			g_terrain.last_anchor_fwd_valid = 1;
		}
		else
		{
			g_terrain.last_anchor_fwd_valid = 0;
		}
		g_terrain.scatter_dirty = 0;
		g_clutter_gpu.last_hit_ssbo_gen = params->hit_ssbo_gen;
		g_clutter_gpu.ever_scattered = 1;
		if (out_proto_first)
			memcpy(out_proto_first, proto_first, sizeof(proto_first));
		if (out_proto_count)
			memcpy(out_proto_count, proto_cap, sizeof(proto_cap));
		if (out_scattered)
			*out_scattered = 1;
	}
	if (need_trails && out_trails_written)
		*out_trails_written = 1;
	return 1;
}

void xgpu_vulkan_terrain_clutter_prepare(int primary_mode)
{
	struct xgpu_vulkan_capabilities caps;
	VkFormat fmts[5];
	VkFormat depth_fmt;

	if (!xgpu_vulkan_terrain_enabled() || !xgpu_vulkan_terrain_clutter_enabled())
		return;
	if (xgpu_vulkan_terrain_clutter_gpu_scatter_enabled() && clutter_gpu_init())
	{
		clutter_gpu_check_reloads();
		if (!g_clutter_gpu.pipe_scatter)
		{
			g_clutter_gpu.pipe_scatter = clutter_gpu_make_scatter_pipeline();
			xgpu_vulkan_preparation_serve();
		}
	}
	if (primary_mode == 2 && clutter_m2_init())
	{
		clutter_m2_check_reloads();
		if (!g_clutter_m2.pipe_cull)
		{
			g_clutter_m2.pipe_cull = clutter_m2_make_cull_pipeline();
			xgpu_vulkan_preparation_serve();
		}
		depth_fmt = xgpu_vulkan_depth_format();
		if (depth_fmt != VK_FORMAT_UNDEFINED)
		{
			xgpu_vulkan_capabilities(&caps);
			fmts[0] = caps.rgba8_material ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_R16G16B16A16_SFLOAT;
			fmts[1] = caps.r11g11b10f_material ? VK_FORMAT_B10G11R11_UFLOAT_PACK32 : VK_FORMAT_R16G16B16A16_SFLOAT;
			fmts[2] = VK_FORMAT_R32G32B32A32_UINT;
			fmts[3] = VK_FORMAT_R32G32B32A32_UINT;
			fmts[4] = depth_fmt;
			if (!g_clutter_m2.pipe_draw || memcmp(g_clutter_m2.pipe_formats, fmts, sizeof(fmts)) != 0)
			{
				clutter_m2_drop_pipeline(&g_clutter_m2.pipe_draw);
				g_clutter_m2.pipe_draw = clutter_m2_make_draw_pipeline(fmts);
				if (g_clutter_m2.pipe_draw)
					memcpy(g_clutter_m2.pipe_formats, fmts, sizeof(fmts));
				else
					memset(g_clutter_m2.pipe_formats, 0, sizeof(g_clutter_m2.pipe_formats));
				xgpu_vulkan_preparation_serve();
			}
		}
	}
}

static void clutter_gpu_shutdown(void)
{
	int k;

	clutter_gpu_reset_static_buffers();
	if (g_clutter_gpu.counters_buf)
	{
		xgpu_vulkan_lt2_buffer_free(g_clutter_gpu.counters_buf);
		g_clutter_gpu.counters_buf = NULL;
	}
	if (g_clutter_gpu.dummy_buf)
	{
		xgpu_vulkan_lt2_buffer_free(g_clutter_gpu.dummy_buf);
		g_clutter_gpu.dummy_buf = NULL;
	}
	if (g_clutter_gpu.device)
	{
		if (g_clutter_gpu.vkDestroyPipeline)
		{
			if (g_clutter_gpu.pipe_scatter)
				g_clutter_gpu.vkDestroyPipeline(g_clutter_gpu.device, g_clutter_gpu.pipe_scatter, NULL);
			for (k = 0; k < g_clutter_gpu.dropped_count; k++)
				if (g_clutter_gpu.dropped[k].pipeline)
					g_clutter_gpu.vkDestroyPipeline(g_clutter_gpu.device, g_clutter_gpu.dropped[k].pipeline, NULL);
		}
		if (g_clutter_gpu.vkDestroyDescriptorPool)
		{
			for (k = 0; k < CLUTTER_GPU_POOLS; k++)
				if (g_clutter_gpu.pools[k])
					g_clutter_gpu.vkDestroyDescriptorPool(g_clutter_gpu.device, g_clutter_gpu.pools[k], NULL);
		}
		if (g_clutter_gpu.pipeline_layout && g_clutter_gpu.vkDestroyPipelineLayout)
			g_clutter_gpu.vkDestroyPipelineLayout(g_clutter_gpu.device, g_clutter_gpu.pipeline_layout, NULL);
		if (g_clutter_gpu.set_layout && g_clutter_gpu.vkDestroyDescriptorSetLayout)
			g_clutter_gpu.vkDestroyDescriptorSetLayout(g_clutter_gpu.device, g_clutter_gpu.set_layout, NULL);
	}
	memset(&g_clutter_gpu, 0, sizeof(g_clutter_gpu));
}

#endif /* !XGPU_TERRAIN_STANDALONE */
