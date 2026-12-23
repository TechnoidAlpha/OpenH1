/* lt2's bake (port/linux/vulkan/xgpu_vulkan_lt2_bake.c): the lamps' alias table (each lamp drawn by its share of the
power), the half floats its views read, the rounds' ends, and the key's hash. (The disk cache's packed texel read back
on the GPU, lt/lt2_bake_unpack.comp, in the order lt/lt2_bake_pack.comp packs it: test_lt2_bake.py's.) */

#include "harness.h"

#include <math.h>
#include <stdint.h>

#include "decls.inc"

#define LAMP_WORDS (LT2_BAKE_LAMPS_AT + 64u * 18u)
static struct
{
	uint32_t lamp_count, samples;
	uint32_t *lamp_bvh_words;
	uint32_t lamp_bvh_pvs_gen;
	uint64_t grid_generation, grid_key[2];
} bake;
static uint32_t lamp_words[LAMP_WORDS];
static uint32_t dummy_lamp_bvh_words[1];
static uint32_t cluster_pvs_gen;
static struct
{
	struct xgpu_vulkan_lt2_light *still;
	int still_count;
} lt2d;

static uint32_t pt_cluster_pvs_generation(void) { return cluster_pvs_gen; }
static void lt2_bake_lamp_bvh_build(void)
{
	bake.lamp_bvh_words = dummy_lamp_bvh_words;
	bake.lamp_bvh_pvs_gen = pt_cluster_pvs_generation();
}

#include "under_test.inc"

/* the lamps' chances as the alias table draws them: a bucket uniformly, then its own lamp or its alias */
static void case_alias(void)
{
	static const float powers[7] = { 1.0f, 0.25f, 9.0f, 3.0f, 0.0625f, 3.0f, 12.5f };
	uint32_t count = 7, k, alias_at = LT2_BAKE_LAMPS_AT + count * 16u;
	double chance[7] = { 0 }, total = 0.0;

	memset(lamp_words, 0, sizeof(lamp_words));
	for (k = 0; k < count; k++)
	{
		lt2_bake_put(LT2_BAKE_LAMPS_AT + k * 16u + 15u, powers[k]);
		total += powers[k];
	}
	bake.lamp_count = count;
	lt2_bake_alias();
	CHECK(fabs(lt2_bake_get(2u) - total) < 1e-4, "total %f, not %f", lt2_bake_get(2u), total);
	for (k = 0; k < count; k++)
	{
		float keep = lt2_bake_get(alias_at + 2u * k);
		uint32_t alias = lamp_words[alias_at + 2u * k + 1u];

		CHECK(keep >= 0.0f && keep <= 1.0f + 1e-6f && alias < count, "bucket %u: %f, alias %u", k, keep, alias);
		chance[k] += keep / count;
		chance[alias] += (1.0 - keep) / count;
	}
	for (k = 0; k < count; k++)
		CHECK(fabs(chance[k] - powers[k] / total) < 1e-5, "lamp %u drawn %f, its share %f", k, chance[k],
			powers[k] / total);
}

static void case_fixtures(void)
{
	struct xgpu_vulkan_lt2_light lights[3];
	int suns, fixtures, i;

	for (suns = 0; suns <= 2; suns++)
		for (fixtures = 0; fixtures <= 1; fixtures++)
		{
			memset(lights, 0, sizeof(lights));
			for (i = 0; i < suns; i++)
			{
				lights[i].axis[3] = LT2_LIGHT_SUN;
				lights[i].colour[0] = 8.0f;
			}
			if (fixtures)
			{
				lights[suns].axis[3] = LT2_LIGHT_SPOT;
				lights[suns].colour[0] = lights[suns].colour[1] = lights[suns].colour[2] = 0.25f;
			}
			lt2d.still = lights;
			lt2d.still_count = suns + fixtures;
			bake.lamp_count = 0;
			lt2_bake_still_lights();
			CHECK(bake.lamp_count == (uint32_t)fixtures, "%d suns and %d fixtures made %u candidates",
				suns, fixtures, bake.lamp_count);
			if (fixtures)
			{
				CHECK(lamp_words[LT2_BAKE_LAMPS_AT + 3u] == LT2_BAKE_LAMP_STILL &&
					lamp_words[LT2_BAKE_LAMPS_AT + 4u] == 0u, "expected the first GPU fixture row");
				CHECK(fabs(lt2_bake_get(LT2_BAKE_LAMPS_AT + 15u) - 3.14159265f) < 1e-5f,
					"fixture power should be 0.25 times 4 pi");
			}
		}
}

static void case_half(void)
{
	CHECK(lt2_bake_half(0x3C00u) == 1.0f, "1");
	CHECK(lt2_bake_half(0xC000u) == -2.0f, "-2");
	CHECK(lt2_bake_half(0x0001u) == ldexpf(1.0f, -24), "the least subnormal");
	CHECK(lt2_bake_half(0x7BFFu) == 65504.0f, "the largest");
	CHECK(isinf(lt2_bake_half(0x7C00u)), "infinity");
	CHECK(lt2_bake_half(0x8000u) == 0.0f && signbit(lt2_bake_half(0x8000u)), "-0");
}

/* the rounds' ends: 640 samples' at 8, 24, 56 and 120 (each round twice the last), none past; a few samples' each
pass from the first */
static void case_rounds(void)
{
	static const uint32_t ends[4] = { 8u, 24u, 56u, 120u };
	uint32_t pass, found = 0;

	bake.samples = 640u;
	for (pass = 0; pass <= 640u; pass++)
		if (lt2_bake_round_end(pass))
		{
			CHECK(found < 4u && pass == ends[found], "a round ends at %u", pass);
			found++;
		}
	CHECK(found == 4u, "%u rounds' ends", found);
	bake.samples = 16u;
	CHECK(lt2_bake_round_end(1u) && lt2_bake_round_end(3u) && lt2_bake_round_end(7u) && lt2_bake_round_end(15u) &&
		!lt2_bake_round_end(16u) && !lt2_bake_round_end(0u), "16 samples' rounds");
}

/* FNV-1a's 64 bits over "a" (its published value) from the first base; the second its own */
static void case_hash(void)
{
	uint64_t hash[2], again[2];

	lt2_bake_hash_start(hash);
	lt2_bake_hash(hash, "a", 1);
	CHECK(hash[0] == 0xaf63dc4c8601ec8cull, "%016llx", (unsigned long long)hash[0]);
	lt2_bake_hash_start(again);
	lt2_bake_hash(again, "b", 1);
	CHECK(again[0] != hash[0] && again[1] != hash[1], "a and b alike");
}

static void case_grid(void)
{
	struct xgpu_vulkan_lt2_light lights[2];

	memset(lights, 0, sizeof(lights));
	lights[0].axis[3] = LT2_LIGHT_SUN;
	lights[1].colour[0] = 1.0f;
	lt2d.still = lights;
	lt2d.still_count = 2;
	lt2_bake_still_lights();
	lt2_bake_grid_update();
	CHECK(bake.grid_generation == 1, "no initial grid");
	lamp_words[3] = 1;
	lamp_words[LT2_BAKE_SKY_AT] = 23;
	lights[0].colour[0] = 1.0f;
	lt2_bake_grid_update();
	CHECK(bake.grid_generation == 1, "sky change invalidated local lamp grid");
	lt2d.still++;
	lt2d.still_count--;
	lt2_bake_grid_update();
	CHECK(bake.grid_generation == 1, "sun removal shifted fixture indices");
	lights[1].position[0] = 3.0f;
	lt2_bake_grid_update();
	CHECK(bake.grid_generation == 2, "moving a fixture at constant power left a stale grid");
	lamp_words[LT2_BAKE_LAMPS_AT + 15]++;
	lt2_bake_grid_update();
	CHECK(bake.grid_generation == 3, "lamp power change ignored");
	bake.lamp_count = 0;
	lt2d.still_count = 0;
	lt2_bake_grid_update();
	CHECK(bake.grid_generation == 4, "last lamp removed without clearing grid");
}

int main(int argc, char **argv)
{
	if (argc < 2)
		return 2;
	if (!strcmp(argv[1], "alias"))
		case_alias();
	else if (!strcmp(argv[1], "fixtures"))
		case_fixtures();
	else if (!strcmp(argv[1], "grid"))
		case_grid();
	else if (!strcmp(argv[1], "half"))
		case_half();
	else if (!strcmp(argv[1], "rounds"))
		case_rounds();
	else if (!strcmp(argv[1], "hash"))
		case_hash();
	else
		return 2;
	return 0;
}
