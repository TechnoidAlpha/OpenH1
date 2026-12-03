/* lt2's bake (port/linux/vulkan/xgpu_vulkan_lt2_bake.c): the lamps' alias table (each lamp drawn by its share of the
power), the disk cache's half floats and its packed texel read back into the bake's 24 words in the order
lt/lt2_bake_pack.comp packs them, and the key's hash. */

#include "harness.h"

#include <math.h>
#include <stdint.h>

#include "decls.inc"

#define LAMP_WORDS (LT2_BAKE_LAMPS_AT + 64u * 18u)
static struct
{
	uint32_t lamp_count;
} bake;
static uint32_t lamp_words[LAMP_WORDS];

#include "under_test.inc"

/* a float exactly a half's, as its bits (normal values only) */
static uint16_t half_of(float value)
{
	uint32_t bits;

	memcpy(&bits, &value, sizeof(bits));
	if (!(bits & 0x7FFFFFFFu))
		return (uint16_t)(bits >> 16);
	return (uint16_t)(((bits >> 16) & 0x8000u) | ((((bits >> 23) & 0xFFu) - 112u) << 10) | ((bits >> 13) & 0x3FFu));
}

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

static void case_half(void)
{
	CHECK(lt2_bake_half(0x3C00u) == 1.0f, "1");
	CHECK(lt2_bake_half(0xC000u) == -2.0f, "-2");
	CHECK(lt2_bake_half(0x0001u) == ldexpf(1.0f, -24), "the least subnormal");
	CHECK(lt2_bake_half(0x7BFFu) == 65504.0f, "the largest");
	CHECK(isinf(lt2_bake_half(0x7C00u)), "infinity");
	CHECK(lt2_bake_half(0x8000u) == 0.0f && signbit(lt2_bake_half(0x8000u)), "-0");
}

/* a texel packed as lt/lt2_bake_pack.comp packs it: the lamps, the back share, the direction, the gather, its moment
(14 halves, two a word, the first in the low bits), then the suns' visibilities as unorm bytes */
static void case_unpack(void)
{
	static const float h[14] = { 0.5f, 1.0f, 1.5f, 0.25f, -0.75f, 0.125f, 2.0f, 6.0f, 7.0f, 8.0f, -0.5f, 0.375f,
		0.0625f, 0.0f };
	uint32_t packed[8];
	float out[24];
	int k;

	for (k = 0; k < 7; k++)
		packed[k] = (uint32_t)half_of(h[2 * k]) | (uint32_t)half_of(h[2 * k + 1]) << 16;
	packed[7] = 255u | 0u << 8 | 51u << 16 | 102u << 24;
	lt2_bake_unpack(packed, out);
	/* (0 the lamps and a count of 1; 1 the direction and the back share; 2 the suns' visibilities; 3 the gather, a
	count of 1; 4 its moment; 5 the gather again, frozen) */
	CHECK(out[0] == 0.5f && out[1] == 1.0f && out[2] == 1.5f && out[3] == 1.0f, "the lamps");
	CHECK(out[4] == -0.75f && out[5] == 0.125f && out[6] == 2.0f && out[7] == 0.25f, "the direction and back share");
	CHECK(out[8] == 1.0f && out[9] == 0.0f && fabsf(out[10] - 0.2f) < 1e-6f && fabsf(out[11] - 0.4f) < 1e-6f,
		"the suns' visibilities %f %f %f %f", out[8], out[9], out[10], out[11]);
	CHECK(out[12] == 6.0f && out[13] == 7.0f && out[14] == 8.0f && out[15] == 1.0f, "the gather");
	CHECK(out[16] == -0.5f && out[17] == 0.375f && out[18] == 0.0625f && out[19] == 0.0f, "the moment");
	CHECK(out[20] == 6.0f && out[21] == 7.0f && out[22] == 8.0f && out[23] == 1.0f, "the frozen gather");
	/* (a texel of no samples packs a back share of 1: never held, 2 x 1 > 1) */
	packed[1] = (uint32_t)half_of(1.5f) | (uint32_t)half_of(1.0f) << 16;
	lt2_bake_unpack(packed, out);
	CHECK(2.0f * out[7] > out[3], "an empty texel held");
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

int main(int argc, char **argv)
{
	if (argc < 2)
		return 2;
	if (!strcmp(argv[1], "alias"))
		case_alias();
	else if (!strcmp(argv[1], "half"))
		case_half();
	else if (!strcmp(argv[1], "unpack"))
		case_unpack();
	else if (!strcmp(argv[1], "hash"))
		case_hash();
	else
		return 2;
	return 0;
}
