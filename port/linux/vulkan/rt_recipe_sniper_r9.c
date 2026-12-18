/*
RT_RECIPE_SNIPER_R9.C

Native versioned C11 recipe provider for first-person Sniper Rifle R9
(weapons/sniper rifle/fp/fp, recipe_version = 9).
*/

#include "rt_recipe_sniper_r9.h"

#include <ctype.h>
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* ---------- Exact retail fingerprints (build/handoff/sniper-r9/retail.json) ---------- */

/* Retail part 0: weapons/sniper rifle/shaders/sniper rifle metal (1,965 tris) */
static const uint8_t k_sniper_r9_retail_part0_sha256[32] = {
	0xfeu, 0x44u, 0x8fu, 0xe1u, 0x37u, 0x19u, 0xfdu, 0xebu,
	0x42u, 0x72u, 0xa3u, 0x53u, 0xf0u, 0x2fu, 0x6cu, 0x31u,
	0x97u, 0x73u, 0xd0u, 0xb0u, 0x48u, 0xfbu, 0xcdu, 0x83u,
	0x57u, 0x24u, 0x30u, 0x7eu, 0xe2u, 0x1cu, 0x8bu, 0x73u
};

/* Retail part 2: weapons/sniper rifle/shaders/sniper rifle grip (249 tris) */
static const uint8_t k_sniper_r9_retail_part2_sha256[32] = {
	0xcfu, 0xc2u, 0xffu, 0xdfu, 0xb9u, 0x5cu, 0xceu, 0xc0u,
	0x41u, 0xacu, 0x3cu, 0xb8u, 0x0eu, 0x52u, 0x10u, 0xc6u,
	0x8fu, 0x04u, 0xf2u, 0x90u, 0x8du, 0x60u, 0x7fu, 0x2eu,
	0xa7u, 0xdfu, 0x27u, 0x9cu, 0x87u, 0xb1u, 0xceu, 0x3bu
};

static const char *const k_sniper_r9_node_names[RT_RECIPE_SNIPER_R9_RIGID_NODE_COUNT] = {
	"frame gun",
	"frame magazine",
	"frame ophandle",
	"frame bullet"
};

/* Exact 6-batch order matching geometry/{near,compact}-batches.json */
struct rts_batch_spec
{
	uint16_t part_id; /* 0=metal (recipe 10), 1=grip (recipe 11) */
	int16_t  rigid_node;
};

static const struct rts_batch_spec k_sniper_r9_batches[RT_RECIPE_SNIPER_R9_BATCH_COUNT] = {
	{ 0u, 0 }, /* metal, frame gun */
	{ 0u, 1 }, /* metal, frame magazine */
	{ 0u, 2 }, /* metal, frame ophandle */
	{ 0u, 3 }, /* metal, frame bullet */
	{ 1u, 0 }, /* grip,  frame gun */
	{ 1u, 1 }  /* grip,  frame magazine */
};

/* ---------- Embedded 36-zone 2048x2048 atlas.json table (8-texel gutters) ---------- */

static const struct rt_sniper_r9_atlas_zone k_sniper_r9_atlas[RT_RECIPE_SNIPER_R9_ZONE_COUNT] = {
	{  0u, 0u, 10u, "receiver",   {    0u, 1024u,  341u,  256u }, { -116.93147173266193, -509.4374608987564 }, { -4.4922560463874266, -399.65453574425879 } },
	{  1u, 0u, 10u, "slide",      {  341u, 1024u,  341u,  256u }, { -158.82273594262608, -431.99877927824826 }, { -146.27566948958571, -425.95181200885025 } },
	{  2u, 0u, 10u, "bolt",       {  682u, 1024u,  341u,  256u }, { -286.74656290531777, -431.79565117875944 }, { -274.37137407492179, -426.68619821469446 } },
	{  3u, 1u, 11u, "sockets",    {    0u, 1024u,  512u,  341u }, { -508.65619897764554, -508.32806897077899 }, { -387.34184786755168, -387.66997787441824 } },
	{  4u, 0u, 10u, "saddle",     { 1023u, 1024u,  341u,  256u }, { -44.461615930418859, -295.88732738231477 }, { -28.64887464713512, -283.18400854505228 } },
	{  5u, 0u, 10u, "mag",        { 1364u, 1024u,  341u,  256u }, { -171.19792477302204, -366.48215457389182 }, { -158.58835736629283, -310.54380102235444 } },
	{  6u, 0u, 10u, "ammo",       { 1705u, 1024u,  341u,  256u }, { -318.62204928664073, -328.0596932936599 }, { -297.10609597924775, -321.02833600366216 } },
	{  7u, 0u, 10u, "primer",     {    0u, 1280u,  341u,  256u }, { -452.87409781033034, -328.91908140688184 }, { -448.31152819104295, -322.9814908064393 } },
	{  8u, 0u, 10u, "window",     {  341u, 1280u,  341u,  256u }, { -62.899397268635077, -249.37099259937438 }, { -3.6641184100099182, -134.63486686503396 } },
	{  9u, 0u, 10u, "drum",       {  682u, 1280u,  341u,  256u }, { -248.51160448615244, -253.43355458915084 }, { -134.41611352712292, -130.55667963683527 } },
	{ 10u, 0u, 10u, "ring",       { 1023u, 1280u,  341u,  256u }, { -271.12132448310064, -198.93272297245747 }, { -262.48056763561453, -177.76052491035324 } },
	{ 11u, 0u, 10u, "hinge",      { 1364u, 1280u,  341u,  256u }, { -397.3732509346151, -202.26089875638971 }, { -391.96691844052793, -180.72932021057451 } },
	{ 12u, 0u, 10u, "screw",      { 1705u, 1280u,  341u,  256u }, { -13.36739147020676, -71.74328221560998 }, { -8.3204394598306255, -52.727367055771722 } },
	{ 13u, 0u, 10u, "loop",       {    0u, 1536u,  341u,  256u }, { -249.33974212252994, -104.65003433279927 }, { -137.54116121156633, -31.133287556267643 } },
	{ 14u, 0u, 10u, "legs",       {  341u, 1536u,  341u,  256u }, { -332.57538719768064, -53.852384222171359 }, { -321.82522316319523, -3.6641184100099182 } },
	{ 15u, 0u, 10u, "cylinder",   {  682u, 1536u,  341u,  256u }, { -429.98312352178226, -92.774853131914242 }, { -398.45139238574808, -72.368291752498664 } },
	{ 16u, 0u, 10u, "barrel",     { 1023u, 1536u,  341u,  256u }, { -123.69719996948196, 2.5547264820325015 }, { -3.4609903105210957, 125.44722667277027 } },
	{ 17u, 0u, 10u, "feet",       { 1364u, 1536u,  341u,  256u }, { -204.08905165178913, 83.634088654917221 }, { -150.57261005569543, 116.30646219577325 } },
	{ 18u, 0u, 10u, "brake",      { 1705u, 1536u,  341u,  256u }, { -376.62293430991076, 71.555779354543375 }, { -370.57596704051269, 92.134218356603341 } },
	{ 19u, 0u, 10u, "ports",      {    0u, 1792u,  341u,  256u }, { -503.49987029831385, 74.665201800564589 }, { -499.26543068589302, 90.58731975280385 } },
	{ 20u, 0u, 10u, "crown",      {  341u, 1792u,  341u,  256u }, { -122.96281376363775, 196.71393911650264 }, { -120.22839703974975, 215.54235141527428 } },
	{ 21u, 0u, 10u, "bore",       {  682u, 1792u,  341u,  256u }, { -250.96476691844052, 197.74520485236897 }, { -250.93351644159608, 214.47983520256352 } },
	{ 22u, 1u, 11u, "stock",      {  512u, 1024u,  512u,  341u }, { -330.93473716334785, 131.41606775005721 }, { -260.4336614023041, 157.94772259098193 } },
	{ 23u, 1u, 11u, "pad",        { 1024u, 1024u,  512u,  341u }, { -498.01541161211566, 137.79116502632181 }, { -462.4836194399939, 251.82415503166246 } },
	{ 24u, 1u, 11u, "checkering", { 1536u, 1024u,  512u,  341u }, { -84.040344853894865, 266.76188296330207 }, { -50.680460822461278, 293.87167162584876 } },
	{ 25u, 1u, 11u, "brow",       {    0u, 1365u,  512u,  341u }, { -245.55843442435341, 258.91801327534904 }, { -204.74531166552225, 264.16809338521404 } },
	{ 26u, 1u, 11u, "frame",      {  512u, 1365u,  512u,  341u }, { -381.01362630655376, 258.99613946746013 }, { -304.10620279240101, 296.12170595864808 } },
	{ 27u, 1u, 11u, "lower",      { 1024u, 1365u,  512u,  341u }, { -447.12401007095445, 284.44965285725186 }, { -388.26373693446249, 296.18420691233695 } },
	{ 28u, 1u, 11u, "floor",      { 1536u, 1365u,  512u,  341u }, { -82.477821011673157, 418.09231708247501 }, { -15.758052948805982, 423.74865339131759 } },
	{ 29u, 1u, 11u, "follower",   {    0u, 1706u,  512u,  341u }, { -252.58979171435112, 410.79533073929963 }, { -183.02623025864042, 426.9049515526055 } },
	{ 30u, 1u, 11u, "foregrip",   {    0u,    0u, 1024u, 1024u }, { -381.4198825055314, 386.60746166170748 }, { -258.57425803006026, 509.39058518348975 } },
	{ 31u, 1u, 11u, "grip",       { 1024u,    0u, 1024u, 1024u }, { -509.39058518348975, 386.59183642328526 }, { -386.60746166170748, 509.42183566033418 } },
	{ 32u, 0u, 10u, "scope",      {    0u,    0u, 1024u, 1024u }, { 81.774685282673374, 57.039932860303658 }, { 487.4996261539635, 443.99896238651104 } },
	{ 33u, 0u, 10u, "face",       { 1024u,    0u, 1024u, 1024u }, { 319.88769359884031, 463.35863279163806 }, { 443.29582665751127, 506.59366750591289 } },
	{ 34u, 0u, 10u, "wheel",      { 1023u, 1792u,  341u,  256u }, { 11.992370489051652, 5.9922789349202716 }, { 107.99383535515373, 48.492927443350879 } },
	{ 35u, 1u, 11u, "joint",      {  512u, 1706u,  512u,  341u }, { -117.0877241168841, -247.2928358892195 }, { -66.85258258945602, -136.69739833676661 } }
};

/* ---------- Binary & math helpers ---------- */

static int rts_streq_ci(const char *a, const char *b)
{
	if (a == NULL || b == NULL)
		return 0;
	while (*a != '\0' && *b != '\0')
	{
		if (tolower((unsigned char)*a) != tolower((unsigned char)*b))
			return 0;
		a++;
		b++;
	}
	return (*a == '\0' && *b == '\0');
}

static uint32_t rts_read_u32_le(const uint8_t *p)
{
	return ((uint32_t)p[0]) |
	       ((uint32_t)p[1] << 8u) |
	       ((uint32_t)p[2] << 16u) |
	       ((uint32_t)p[3] << 24u);
}

static uint16_t rts_read_u16_le(const uint8_t *p)
{
	return (uint16_t)(((uint16_t)p[0]) | ((uint16_t)p[1] << 8u));
}

static int16_t rts_read_i16_le(const uint8_t *p)
{
	return (int16_t)rts_read_u16_le(p);
}

static float rts_read_f32_le(const uint8_t *p)
{
	uint32_t bits = rts_read_u32_le(p);
	float v = 0.0f;
	memcpy(&v, &bits, sizeof(v));
	return v;
}

static void rts_unpack_11_11_10(uint32_t word, float out_v[3])
{
	int32_t ix = (int32_t)((word & 0x7FFu) << 21u) >> 21;
	int32_t iy = (int32_t)(((word >> 11u) & 0x7FFu) << 21u) >> 21;
	int32_t iz = (int32_t)(((word >> 22u) & 0x3FFu) << 22u) >> 22;
	double x = (double)ix / 1023.0;
	double y = (double)iy / 1023.0;
	double z = (double)iz / 511.0;
	double len = sqrt(x * x + y * y + z * z);
	if (len > 1e-12)
	{
		out_v[0] = (float)(x / len);
		out_v[1] = (float)(y / len);
		out_v[2] = (float)(z / len);
	}
	else
	{
		out_v[0] = 0.0f;
		out_v[1] = 0.0f;
		out_v[2] = 1.0f;
	}
}

/* ---------- Atlas lookup, zone classification & UV encode/decode ---------- */

uint32_t rt_recipe_sniper_r9_atlas_zone_count(void)
{
	return RT_RECIPE_SNIPER_R9_ZONE_COUNT;
}

const struct rt_sniper_r9_atlas_zone *rt_recipe_sniper_r9_find_zone(uint16_t zone_id)
{
	if (zone_id >= RT_RECIPE_SNIPER_R9_ZONE_COUNT)
		return NULL;
	return &k_sniper_r9_atlas[zone_id];
}

uint16_t rt_recipe_sniper_r9_classify_zone(const double uv512[2], int rigid_node)
{
	int gx, gy, z;

	if (rigid_node == 2)
		return 34u; /* wheel on frame ophandle (w[:,28] == 6) */
	if (uv512 == NULL)
		return 0u;
	if (uv512[0] > 0.0)
		return (uv512[1] > 460.0) ? 33u : 32u;

	gx = (int)floor((-uv512[0] / 512.0) * 4.0);
	gy = (int)floor((uv512[1] / 512.0 + 1.0) * 4.0);
	z = gx + gy * 4;
	if (z == 8 && uv512[0] < -64.0)
		return 35u; /* right half of material 8: receiver-to-stock joint seal */
	if (z < 0)
		z = 0;
	if (z >= (int)RT_RECIPE_SNIPER_R9_ZONE_COUNT)
		z = 0;
	return (uint16_t)z;
}

int rt_recipe_sniper_r9_encode_uv(
	uint16_t zone_id,
	const double uv512[2],
	float out_bake_uv[2])
{
	const struct rt_sniper_r9_atlas_zone *z;
	int axis;

	if (uv512 == NULL || out_bake_uv == NULL)
		return 0;
	z = rt_recipe_sniper_r9_find_zone(zone_id);
	if (z == NULL)
		return 0;
	for (axis = 0; axis < 2; axis++)
	{
		double start = (double)z->xywh[axis] + (double)RT_RECIPE_SNIPER_R9_ATLAS_GUTTER;
		double size = (double)z->xywh[axis + 2] - 2.0 * (double)RT_RECIPE_SNIPER_R9_ATLAS_GUTTER;
		double span = z->max_uv512[axis] - z->min_uv512[axis];
		double q;
		if (span < 1e-6)
			span = 1e-6;
		q = (uv512[axis] - z->min_uv512[axis]) / span;
		out_bake_uv[axis] = (float)((start + q * size) / (double)RT_RECIPE_SNIPER_R9_ATLAS_SIZE);
	}
	return 1;
}

int rt_recipe_sniper_r9_decode_uv(
	uint16_t zone_id,
	const float bake_uv[2],
	double out_uv512[2])
{
	const struct rt_sniper_r9_atlas_zone *z;
	int axis;

	if (bake_uv == NULL || out_uv512 == NULL)
		return 0;
	z = rt_recipe_sniper_r9_find_zone(zone_id);
	if (z == NULL)
		return 0;
	for (axis = 0; axis < 2; axis++)
	{
		double start = (double)z->xywh[axis] + (double)RT_RECIPE_SNIPER_R9_ATLAS_GUTTER;
		double size = (double)z->xywh[axis + 2] - 2.0 * (double)RT_RECIPE_SNIPER_R9_ATLAS_GUTTER;
		double span = z->max_uv512[axis] - z->min_uv512[axis];
		double q;
		if (span < 1e-6)
			span = 1e-6;
		q = ((double)bake_uv[axis] * (double)RT_RECIPE_SNIPER_R9_ATLAS_SIZE - start) / size;
		out_uv512[axis] = z->min_uv512[axis] + q * span;
	}
	return 1;
}

int rt_recipe_sniper_r9_decode_zone_local(
	uint16_t zone_id,
	const double uv512[2],
	double out_local[2])
{
	if (uv512 == NULL || out_local == NULL || zone_id >= RT_RECIPE_SNIPER_R9_ZONE_COUNT)
		return 0;

	/* Zones 32-34 use positive-coordinate scope, faceplate and wheel branches directly. */
	if (zone_id == 32u || zone_id == 33u || zone_id == 34u || uv512[0] > 0.0)
	{
		out_local[0] = uv512[0];
		out_local[1] = uv512[1];
		return 1;
	}

	/* Negative U: grid = (-U/512, 1 + V/512)*4; local = (fract(grid) - 0.02) / 0.96. */
	{
		double gx = (-uv512[0] / 512.0) * 4.0;
		double gy = (1.0 + uv512[1] / 512.0) * 4.0;
		double fx = gx - floor(gx);
		double fy = gy - floor(gy);
		out_local[0] = (fx - 0.02) / 0.96;
		out_local[1] = (fy - 0.02) / 0.96;
	}
	return 1;
}

/* ---------- Retail fingerprint & optics descriptors ---------- */

int rt_recipe_sniper_r9_validate_retail(const struct rt_sniper_r9_input *in)
{
	uint8_t d0[32], d2[32];
	uint32_t i;

	if (in == NULL)
		return 0;
	if (in->retail_part0.tcount != RT_RECIPE_SNIPER_R9_RETAIL_PART0_TRIS ||
	    in->retail_part2.tcount != RT_RECIPE_SNIPER_R9_RETAIL_PART2_TRIS)
		return 0;
	if (in->retail_part0.vcount == 0u || in->retail_part2.vcount == 0u)
		return 0;

	if (in->retail_part0.has_canonical_uv_sha256)
	{
		memcpy(d0, in->retail_part0.canonical_uv_sha256, 32u);
	}
	else
	{
		if (in->retail_part0.uv == NULL || in->retail_part0.tris == NULL)
			return 0;
		rt_mesh_uv_sha256_canonical(
			in->retail_part0.uv, in->retail_part0.vcount,
			in->retail_part0.tris, in->retail_part0.tcount,
			512.0f, in->retail_part0.recover_xbox_snorm16, d0);
	}

	if (in->retail_part2.has_canonical_uv_sha256)
	{
		memcpy(d2, in->retail_part2.canonical_uv_sha256, 32u);
	}
	else
	{
		if (in->retail_part2.uv == NULL || in->retail_part2.tris == NULL)
			return 0;
		rt_mesh_uv_sha256_canonical(
			in->retail_part2.uv, in->retail_part2.vcount,
			in->retail_part2.tris, in->retail_part2.tcount,
			512.0f, in->retail_part2.recover_xbox_snorm16, d2);
	}

	if (memcmp(d0, k_sniper_r9_retail_part0_sha256, 32u) != 0)
		return 0;
	if (memcmp(d2, k_sniper_r9_retail_part2_sha256, 32u) != 0)
		return 0;

	if (in->node_names != NULL)
	{
		if (in->node_count < RT_RECIPE_SNIPER_R9_RIGID_NODE_COUNT)
			return 0;
		for (i = 0u; i < RT_RECIPE_SNIPER_R9_RIGID_NODE_COUNT; i++)
		{
			if (!rts_streq_ci(in->node_names[i], k_sniper_r9_node_names[i]))
				return 0;
		}
	}

	return 1;
}

int rt_recipe_sniper_r9_get_optics(
	struct rt_recipe_optic_desc out_optics[2],
	uint32_t *out_count)
{
	if (out_count != NULL)
		*out_count = 2u;
	if (out_optics == NULL)
		return 1;

	memset(out_optics, 0, 2u * sizeof(*out_optics));

	/* Sealed analytical laminated side window (statusWindow, zone 8, frame gun) */
	out_optics[0].name = "status_window";
	out_optics[0].kind = RT_RECIPE_OPTIC_ANALYTICAL_WINDOW;
	out_optics[0].part_id = 0u;
	out_optics[0].chart_id = 8u;
	out_optics[0].rigid_node = 0;
	out_optics[0].interfaces = 1u;
	out_optics[0].ior = 1.49f;
	out_optics[0].f0 = 0.0387f; /* ((1.49-1)/(1.49+1))^2 */
	out_optics[0].roughness = 0.115f;
	out_optics[0].layer_depth_wu = 0.00043f;
	out_optics[0].absorption_rgb[0] = 0.31f;
	out_optics[0].absorption_rgb[1] = 0.105f;
	out_optics[0].absorption_rgb[2] = 0.22f;
	out_optics[0].emission_rgb[0] = 0.0f;
	out_optics[0].emission_rgb[1] = 0.0f;
	out_optics[0].emission_rgb[2] = 0.0f;
	out_optics[0].separate_draw_preserved = 0;

	/* Separate live rear scope waveform display mounted over zone 33 faceplate */
	out_optics[1].name = "rear_waveform_display";
	out_optics[1].kind = RT_RECIPE_OPTIC_LIVE_WAVEFORM_MOUNT;
	out_optics[1].part_id = 0u;
	out_optics[1].chart_id = 33u;
	out_optics[1].rigid_node = 0;
	out_optics[1].interfaces = 0u;
	out_optics[1].ior = 1.0f;
	out_optics[1].f0 = 0.0f;
	out_optics[1].roughness = 0.0f;
	out_optics[1].layer_depth_wu = 0.0f;
	out_optics[1].separate_draw_preserved = 1;

	return 1;
}

static uint32_t rts_feature_for_zone(uint16_t zone_id)
{
	switch (zone_id)
	{
	case 3u:  return RT_SNIPER_R9_FEAT_SOCKETS_RECESSED;
	case 8u:  return RT_SNIPER_R9_FEAT_SIDE_WINDOW;
	case 30u: return RT_SNIPER_R9_FEAT_FOREGRIP_PAD;
	case 31u: return RT_SNIPER_R9_FEAT_PISTOL_GRIP_PAD;
	case 32u: return RT_SNIPER_R9_FEAT_SCOPE_SHELL;
	case 33u: return RT_SNIPER_R9_FEAT_REAR_FACEPLATE;
	case 34u: return RT_SNIPER_R9_FEAT_MACHINED_WHEEL;
	case 35u: return RT_SNIPER_R9_FEAT_JOINT_SEAL;
	default:  return RT_SNIPER_R9_FEAT_RETAIL_REFINED | (uint32_t)zone_id;
	}
}

static int rts_alloc_meta(
	struct rt_recipe_surface_meta *meta,
	uint32_t vcount,
	uint32_t tcount,
	int emit_correspondence)
{
	rt_recipe_surface_meta_init(meta);
	meta->part_id = (uint16_t *)calloc((size_t)tcount, sizeof(uint16_t));
	meta->batch_id = (uint16_t *)calloc((size_t)tcount, sizeof(uint16_t));
	meta->chart_id = (uint16_t *)calloc((size_t)tcount, sizeof(uint16_t));
	meta->rigid_node = (int16_t *)calloc((size_t)tcount, sizeof(int16_t));
	meta->feature_id = (uint32_t *)calloc((size_t)tcount, sizeof(uint32_t));
	meta->bake_uv = (float *)calloc((size_t)vcount * 2u, sizeof(float));
	meta->tan_sign = (int8_t *)calloc((size_t)vcount, sizeof(int8_t));
	if (emit_correspondence)
	{
		meta->source_tri = (uint32_t *)malloc((size_t)tcount * sizeof(uint32_t));
		meta->source_corner_uv = (float *)calloc((size_t)tcount * 6u, sizeof(float));
	}
	if (meta->part_id == NULL || meta->batch_id == NULL || meta->chart_id == NULL ||
	    meta->rigid_node == NULL || meta->feature_id == NULL || meta->bake_uv == NULL ||
	    meta->tan_sign == NULL ||
	    (emit_correspondence && (meta->source_tri == NULL || meta->source_corner_uv == NULL)))
	{
		rt_recipe_surface_meta_free(meta);
		return 0;
	}
	meta->vcount = vcount;
	meta->tcount = tcount;
	return 1;
}

/* ---------- Analytical sealed side window generator (r9/build.py window()) ---------- */

static uint32_t rts_build_rounded_contour(
	double a,
	double b,
	double r,
	int n_arc,
	int nx,
	int ny,
	double *out_xy)
{
	static const double sx[4] = { 1.0, -1.0, -1.0, 1.0 };
	static const double sy[4] = { 1.0, 1.0, -1.0, -1.0 };
	uint32_t count = 0u;
	int i, j;

	for (i = 0; i < 4; i++)
	{
		double last_x = 0.0, last_y = 0.0;
		double next_x, next_y;
		int seg_n = (i % 2 == 0) ? nx : ny;

		for (j = 0; j <= n_arc; j++)
		{
			double phi = ((double)i + (double)j / (double)n_arc) * (M_PI * 0.5);
			double px = sx[i] * (a - r) + r * cos(phi);
			double py = sy[i] * (b - r) + r * sin(phi);
			out_xy[2u * count + 0u] = px;
			out_xy[2u * count + 1u] = py;
			last_x = px;
			last_y = py;
			count++;
		}
		next_x = (i % 2 == 0) ? -last_x : last_x;
		next_y = (i % 2 == 0) ? last_y : -last_y;
		for (j = 1; j < seg_n; j++)
		{
			double t = (double)j / (double)seg_n;
			out_xy[2u * count + 0u] = last_x + t * (next_x - last_x);
			out_xy[2u * count + 1u] = last_y + t * (next_y - last_y);
			count++;
		}
	}
	return count;
}

int rt_recipe_sniper_r9_build_side_window(
	uint16_t metal_material_id,
	int winding_mode,
	struct rt_refine_mesh *out_mesh,
	struct rt_recipe_surface_meta *out_meta)
{
	static const double base_profiles[12][4] = {
		{ 4.82, 7.47, 3.00, -0.34 }, { 4.82, 7.47, 3.00,  0.01 },
		{ 4.68, 7.33, 2.86,  0.16 }, { 4.51, 7.16, 2.69,  0.21 },
		{ 4.17, 6.82, 2.35,  0.21 }, { 4.00, 6.65, 2.18,  0.13 },
		{ 3.92, 6.57, 2.10, -0.02 }, { 3.89, 6.54, 2.07, -0.18 },
		{ 3.78, 6.43, 1.96, -0.20 }, { 3.63, 6.28, 1.81, -0.19 },
		{ 3.56, 6.21, 1.74, -0.14 }, { 3.48, 6.13, 1.66, -0.12 }
	};
	double profiles[28][4];
	const int n_arc = 8, nx = 6, ny = 18;
	const uint32_t rows = 28u;
	uint32_t ring_n = (uint32_t)(4 * (n_arc + 1) + 2 * (nx - 1) + 2 * (ny - 1));
	uint32_t nv = rows * ring_n + 1u;
	uint32_t nt = (rows - 1u) * ring_n * 2u + ring_n;
	double *ring_xy = NULL;
	double *pos_mm = NULL;
	double *nrm_d = NULL;
	float *pos = NULL, *nrm = NULL, *uv = NULL, *buv = NULL;
	uint32_t *tris = NULL;
	uint32_t r, i, t, v0, t0;
	struct rt_refine_part_desc desc;
	int ok = 0;

	if (out_mesh == NULL)
		return 0;

	for (r = 0u; r < 12u; r++)
	{
		profiles[r][0] = base_profiles[r][0];
		profiles[r][1] = base_profiles[r][1];
		profiles[r][2] = base_profiles[r][2];
		profiles[r][3] = base_profiles[r][3];
	}
	for (r = 0u; r < 16u; r++)
	{
		double f = 0.94 + (0.07 - 0.94) * ((double)r / 15.0);
		profiles[12u + r][0] = 3.48 * f;
		profiles[12u + r][1] = 6.13 * f;
		profiles[12u + r][2] = 1.66 * f;
		profiles[12u + r][3] = -0.12 + 0.082 * (1.0 - f * f);
	}

	ring_xy = (double *)malloc((size_t)ring_n * 2u * sizeof(double));
	pos_mm = (double *)malloc((size_t)nv * 3u * sizeof(double));
	nrm_d = (double *)calloc((size_t)nv * 3u, sizeof(double));
	pos = (float *)malloc((size_t)nv * 3u * sizeof(float));
	nrm = (float *)malloc((size_t)nv * 3u * sizeof(float));
	uv = (float *)malloc((size_t)nv * 2u * sizeof(float));
	buv = (float *)malloc((size_t)nv * 2u * sizeof(float));
	tris = (uint32_t *)malloc((size_t)nt * 3u * sizeof(uint32_t));
	if (ring_xy == NULL || pos_mm == NULL || nrm_d == NULL || pos == NULL ||
	    nrm == NULL || uv == NULL || buv == NULL || tris == NULL)
		goto done;

	for (r = 0u; r < rows; r++)
	{
		uint32_t cnt = rts_build_rounded_contour(
			profiles[r][0], profiles[r][1], profiles[r][2],
			n_arc, nx, ny, ring_xy);
		if (cnt != ring_n)
			goto done;
		for (i = 0u; i < ring_n; i++)
		{
			uint32_t vi = r * ring_n + i;
			double x = ring_xy[2u * i + 0u];
			double h = ring_xy[2u * i + 1u];
			double y = 9.95 - 0.035 * h * h - 0.000168 * h * h * h * h + profiles[r][3];
			double q0 = x / 20.0 + 0.25;
			double q1 = h / 16.0 + 0.5;
			double uv512[2];
			float btmp[2];

			pos_mm[3u * vi + 0u] = 42.36 + x;
			pos_mm[3u * vi + 1u] = y;
			pos_mm[3u * vi + 2u] = 66.05 + h;
			pos[3u * vi + 0u] = (float)(pos_mm[3u * vi + 0u] * 0.001);
			pos[3u * vi + 1u] = (float)(pos_mm[3u * vi + 1u] * 0.001);
			pos[3u * vi + 2u] = (float)(pos_mm[3u * vi + 2u] * 0.001);

			/* Zone 8 signed uv512 encoding from r9/build.py loft() */
			uv512[0] = -((q0 * 0.96 + 0.02) + 0.0) * 128.0;
			uv512[1] = (((q1 * 0.96 + 0.02) + 2.0) * 0.25 - 1.0) * 512.0;
			rt_recipe_sniper_r9_encode_uv(8u, uv512, btmp);
			uv[2u * vi + 0u] = (float)q0;
			uv[2u * vi + 1u] = (float)q1;
			buv[2u * vi + 0u] = btmp[0];
			buv[2u * vi + 1u] = btmp[1];
		}
	}

	/* Center cap vertex */
	{
		uint32_t cvi = rows * ring_n;
		double cx = 0.0, cy = 0.0, cz = 0.0;
		double uv512[2];
		float btmp[2];
		for (i = 0u; i < ring_n; i++)
		{
			uint32_t vi = (rows - 1u) * ring_n + i;
			cx += pos_mm[3u * vi + 0u];
			cy += pos_mm[3u * vi + 1u];
			cz += pos_mm[3u * vi + 2u];
		}
		cx /= (double)ring_n;
		cy /= (double)ring_n;
		cz /= (double)ring_n;
		pos_mm[3u * cvi + 0u] = cx;
		pos_mm[3u * cvi + 1u] = cy;
		pos_mm[3u * cvi + 2u] = cz;
		pos[3u * cvi + 0u] = (float)(cx * 0.001);
		pos[3u * cvi + 1u] = (float)(cy * 0.001);
		pos[3u * cvi + 2u] = (float)(cz * 0.001);
		uv512[0] = -(0.25 * 0.96 + 0.02) * 128.0;
		uv512[1] = (((0.5 * 0.96 + 0.02) + 2.0) * 0.25 - 1.0) * 512.0;
		rt_recipe_sniper_r9_encode_uv(8u, uv512, btmp);
		uv[2u * cvi + 0u] = 0.25f;
		uv[2u * cvi + 1u] = 0.5f;
		buv[2u * cvi + 0u] = btmp[0];
		buv[2u * cvi + 1u] = btmp[1];
	}

	/* Build triangles (matching r9/build.py loft) */
	t = 0u;
	for (r = 0u; r < rows - 1u; r++)
	{
		for (i = 0u; i < ring_n; i++)
		{
			uint32_t a = r * ring_n + i;
			uint32_t b = r * ring_n + ((i + 1u) % ring_n);
			tris[3u * t + 0u] = a;
			tris[3u * t + 1u] = b;
			tris[3u * t + 2u] = b + ring_n;
			t++;
			tris[3u * t + 0u] = a;
			tris[3u * t + 1u] = b + ring_n;
			tris[3u * t + 2u] = a + ring_n;
			t++;
		}
	}
	for (i = 0u; i < ring_n; i++)
	{
		uint32_t a = (rows - 1u) * ring_n + i;
		uint32_t b = (rows - 1u) * ring_n + ((i + 1u) % ring_n);
		tris[3u * t + 0u] = a;
		tris[3u * t + 1u] = b;
		tris[3u * t + 2u] = rows * ring_n;
		t++;
	}

	/* Smooth unit normals (r9/build.py: cross(c-a, b-a)) */
	for (t = 0u; t < nt; t++)
	{
		uint32_t a = tris[3u * t + 0u];
		uint32_t b = tris[3u * t + 1u];
		uint32_t c = tris[3u * t + 2u];
		double ux = pos_mm[3u * c + 0u] - pos_mm[3u * a + 0u];
		double uy = pos_mm[3u * c + 1u] - pos_mm[3u * a + 1u];
		double uz = pos_mm[3u * c + 2u] - pos_mm[3u * a + 2u];
		double vx = pos_mm[3u * b + 0u] - pos_mm[3u * a + 0u];
		double vy = pos_mm[3u * b + 1u] - pos_mm[3u * a + 1u];
		double vz = pos_mm[3u * b + 2u] - pos_mm[3u * a + 2u];
		double nx = uy * vz - uz * vy;
		double ny = uz * vx - ux * vz;
		double nz = ux * vy - uy * vx;
		double len = sqrt(nx * nx + ny * ny + nz * nz);
		if (len > 1e-12)
		{
			nx /= len; ny /= len; nz /= len;
			nrm_d[3u * a + 0u] += nx; nrm_d[3u * a + 1u] += ny; nrm_d[3u * a + 2u] += nz;
			nrm_d[3u * b + 0u] += nx; nrm_d[3u * b + 1u] += ny; nrm_d[3u * b + 2u] += nz;
			nrm_d[3u * c + 0u] += nx; nrm_d[3u * c + 1u] += ny; nrm_d[3u * c + 2u] += nz;
		}
	}
	for (i = 0u; i < nv; i++)
	{
		double nx = nrm_d[3u * i + 0u];
		double ny = nrm_d[3u * i + 1u];
		double nz = nrm_d[3u * i + 2u];
		double len = sqrt(nx * nx + ny * ny + nz * nz);
		if (len > 1e-12)
		{
			nrm[3u * i + 0u] = (float)(nx / len);
			nrm[3u * i + 1u] = (float)(ny / len);
			nrm[3u * i + 2u] = (float)(nz / len);
		}
		else
		{
			nrm[3u * i + 0u] = 0.0f;
			nrm[3u * i + 1u] = 1.0f;
			nrm[3u * i + 2u] = 0.0f;
		}
	}

	v0 = out_mesh->vcount;
	t0 = out_mesh->tcount;
	memset(&desc, 0, sizeof(desc));
	desc.pos = pos;
	desc.nrm = nrm;
	desc.uv = buv;
	desc.tris = tris;
	desc.vcount = nv;
	desc.tcount = nt;
	desc.material_id = metal_material_id ? metal_material_id : 10u;
	desc.rigid_node = 0u;
	desc.winding_mode = (winding_mode == RT_REFINE_WINDING_CW)
		? RT_REFINE_WINDING_CW : RT_REFINE_WINDING_CCW;

	if (!rt_mesh_append_part(out_mesh, &desc))
		goto done;

	if (out_meta != NULL)
	{
		if (out_meta->vcount == 0u && out_meta->tcount == 0u)
		{
			if (!rts_alloc_meta(out_meta, out_mesh->vcount, out_mesh->tcount, 1))
				goto done;
		}
		if (out_meta->vcount >= v0 + nv && out_meta->tcount >= t0 + nt)
		{
			for (i = 0u; i < nv; i++)
			{
				uint32_t gv = v0 + i;
				const float *mn = out_mesh->nrm + 3u * gv;
				const float *mt = out_mesh->tan + 3u * gv;
				const float *mb = out_mesh->bin + 3u * gv;
				float handed = (mn[1] * mt[2] - mn[2] * mt[1]) * mb[0] +
				               (mn[2] * mt[0] - mn[0] * mt[2]) * mb[1] +
				               (mn[0] * mt[1] - mn[1] * mt[0]) * mb[2];
				out_mesh->uv[2u * gv + 0u] = uv[2u * i + 0u];
				out_mesh->uv[2u * gv + 1u] = uv[2u * i + 1u];
				out_meta->bake_uv[2u * gv + 0u] = buv[2u * i + 0u];
				out_meta->bake_uv[2u * gv + 1u] = buv[2u * i + 1u];
				out_meta->tan_sign[gv] = (handed < 0.0f) ? (int8_t)-1 : (int8_t)1;
			}
			for (t = 0u; t < nt; t++)
			{
				uint32_t gt = t0 + t;
				out_meta->part_id[gt] = 0u;
				out_meta->batch_id[gt] = 0u;
				out_meta->chart_id[gt] = 8u;
				out_meta->rigid_node[gt] = 0;
				out_meta->feature_id[gt] = RT_SNIPER_R9_FEAT_SIDE_WINDOW;
				if (out_meta->source_tri != NULL)
					out_meta->source_tri[gt] = UINT32_MAX;
			}
		}
	}

	ok = 1;

done:
	free(ring_xy);
	free(pos_mm);
	free(nrm_d);
	free(pos);
	free(nrm);
	free(uv);
	free(buv);
	free(tris);
	return ok;
}

/* ---------- Study .mesh loader (exact Near 49,897 / Compact 36,279 parity) ---------- */

struct rts_raw_study_mesh
{
	uint32_t  nv;
	uint32_t  nt;
	uint8_t  *verts;
	uint16_t *tris;
};

static void rts_raw_study_mesh_free(struct rts_raw_study_mesh *m)
{
	if (m == NULL)
		return;
	free(m->verts);
	free(m->tris);
	memset(m, 0, sizeof(*m));
}

static int rts_load_study_mesh(const char *path, struct rts_raw_study_mesh *out)
{
	FILE *fp;
	uint8_t hdr[8];
	uint32_t nv, ni;
	size_t vbytes, ibytes;

	memset(out, 0, sizeof(*out));
	fp = fopen(path, "rb");
	if (fp == NULL)
		return 0;
	if (fread(hdr, 1u, 8u, fp) != 8u)
	{
		fclose(fp);
		return 0;
	}
	nv = rts_read_u32_le(hdr);
	ni = rts_read_u32_le(hdr + 4u);
	if (nv == 0u || ni == 0u || (ni % 3u) != 0u || nv > 65535u)
	{
		fclose(fp);
		return 0;
	}
	vbytes = (size_t)nv * 32u;
	ibytes = (size_t)ni * 2u;
	out->verts = (uint8_t *)malloc(vbytes);
	out->tris = (uint16_t *)malloc(ibytes);
	if (out->verts == NULL || out->tris == NULL)
	{
		fclose(fp);
		rts_raw_study_mesh_free(out);
		return 0;
	}
	if (fread(out->verts, 1u, vbytes, fp) != vbytes ||
	    fread(out->tris, 1u, ibytes, fp) != ibytes)
	{
		fclose(fp);
		rts_raw_study_mesh_free(out);
		return 0;
	}
	fclose(fp);
	out->nv = nv;
	out->nt = ni / 3u;
	return 1;
}

static int rts_build_from_study_dir(
	const struct rt_sniper_r9_input *in,
	int quality,
	struct rt_refine_mesh *out_mesh,
	struct rt_recipe_surface_meta *out_meta,
	struct rt_sniper_r9_result *out_result)
{
	struct rts_raw_study_mesh raw[2];
	uint16_t *v_zone[2] = { NULL, NULL };
	double *v_uv512[2] = { NULL, NULL };
	float *v_bake_uv[2] = { NULL, NULL };
	int16_t *v_node[2] = { NULL, NULL };
	double max_rt_err = 0.0;
	uint32_t total_v = 0u, total_t = 0u;
	uint32_t batch_v[RT_RECIPE_SNIPER_R9_BATCH_COUNT];
	uint32_t batch_t[RT_RECIPE_SNIPER_R9_BATCH_COUNT];
	uint32_t window_tris = 0u, scope_tris = 0u, face_tris = 0u, wheel_tris = 0u, joint_tris = 0u;
	struct rt_recipe_surface_meta local_meta;
	struct rt_recipe_surface_meta *meta;
	int ok = 0;
	int k;
	uint32_t bi;

	memset(raw, 0, sizeof(raw));
	memset(batch_v, 0, sizeof(batch_v));
	memset(batch_t, 0, sizeof(batch_t));
	rt_recipe_surface_meta_init(&local_meta);
	meta = (out_meta != NULL) ? out_meta : &local_meta;

	for (k = 0; k < 2; k++)
	{
		char path[1024];
		uint32_t i;

		if (snprintf(path, sizeof(path), "%s/%d.mesh", in->study_tier_dir, k) >= (int)sizeof(path))
			goto fail;
		if (!rts_load_study_mesh(path, &raw[k]))
			goto fail;

		v_zone[k] = (uint16_t *)malloc((size_t)raw[k].nv * sizeof(uint16_t));
		v_uv512[k] = (double *)malloc((size_t)raw[k].nv * 2u * sizeof(double));
		v_bake_uv[k] = (float *)malloc((size_t)raw[k].nv * 2u * sizeof(float));
		v_node[k] = (int16_t *)malloc((size_t)raw[k].nv * sizeof(int16_t));
		if (v_zone[k] == NULL || v_uv512[k] == NULL ||
		    v_bake_uv[k] == NULL || v_node[k] == NULL)
			goto fail;

		for (i = 0u; i < raw[k].nv; i++)
		{
			const uint8_t *vr = raw[k].verts + (size_t)i * 32u;
			int16_t su = rts_read_i16_le(vr + 24u);
			int16_t sv = rts_read_i16_le(vr + 26u);
			int16_t nd = (int16_t)(vr[28] / 3u);
			double u512[2], dec[2];
			uint16_t zid;
			const struct rt_sniper_r9_atlas_zone *zinfo;
			float buv[2];
			double e0, e1;

			if (nd < 0 || nd >= (int16_t)RT_RECIPE_SNIPER_R9_RIGID_NODE_COUNT)
				goto fail;
			u512[0] = ((double)su * 2.0 + 1.0) * 512.0 / 65535.0;
			u512[1] = ((double)sv * 2.0 + 1.0) * 512.0 / 65535.0;
			zid = rt_recipe_sniper_r9_classify_zone(u512, nd);
			zinfo = rt_recipe_sniper_r9_find_zone(zid);
			if (zinfo == NULL || zinfo->part_id != (uint16_t)k)
				goto fail;
			if (!rt_recipe_sniper_r9_encode_uv(zid, u512, buv))
				goto fail;
			if (!(buv[0] > 0.0f && buv[0] < 1.0f && buv[1] > 0.0f && buv[1] < 1.0f))
				goto fail;
			if (!rt_recipe_sniper_r9_decode_uv(zid, buv, dec))
				goto fail;
			e0 = fabs(dec[0] - u512[0]);
			e1 = fabs(dec[1] - u512[1]);
			if (e0 > max_rt_err)
				max_rt_err = e0;
			if (e1 > max_rt_err)
				max_rt_err = e1;

			v_node[k][i] = nd;
			v_zone[k][i] = zid;
			v_uv512[k][2u * i + 0u] = u512[0];
			v_uv512[k][2u * i + 1u] = u512[1];
			v_bake_uv[k][2u * i + 0u] = buv[0];
			v_bake_uv[k][2u * i + 1u] = buv[1];
		}

		for (i = 0u; i < raw[k].nt; i++)
		{
			uint16_t a = raw[k].tris[3u * i + 0u];
			uint16_t b = raw[k].tris[3u * i + 1u];
			uint16_t c = raw[k].tris[3u * i + 2u];
			if (a >= raw[k].nv || b >= raw[k].nv || c >= raw[k].nv)
				goto fail;
			if (v_zone[k][a] != v_zone[k][b] || v_zone[k][a] != v_zone[k][c])
				goto fail;
			if (v_node[k][a] != v_node[k][b] || v_node[k][a] != v_node[k][c])
				goto fail;
		}
	}

	/* First pass: exact per-batch counts across all 6 rigid batches */
	for (bi = 0u; bi < RT_RECIPE_SNIPER_R9_BATCH_COUNT; bi++)
	{
		uint16_t pk = k_sniper_r9_batches[bi].part_id;
		int16_t nd = k_sniper_r9_batches[bi].rigid_node;
		uint8_t *used = (uint8_t *)calloc((size_t)raw[pk].nv, 1u);
		uint32_t t, vcnt = 0u, tcnt = 0u;

		if (used == NULL)
			goto fail;
		for (t = 0u; t < raw[pk].nt; t++)
		{
			uint16_t a = raw[pk].tris[3u * t + 0u];
			if (v_node[pk][a] == nd)
			{
				uint16_t b = raw[pk].tris[3u * t + 1u];
				uint16_t c = raw[pk].tris[3u * t + 2u];
				used[a] = 1u;
				used[b] = 1u;
				used[c] = 1u;
				tcnt++;
			}
		}
		for (t = 0u; t < raw[pk].nv; t++)
			if (used[t])
				vcnt++;
		free(used);
		if (vcnt == 0u || tcnt == 0u)
			goto fail;
		batch_v[bi] = vcnt;
		batch_t[bi] = tcnt;
		total_v += vcnt;
		total_t += tcnt;
	}

	if (!rt_refine_mesh_reserve(out_mesh, total_v, total_t))
		goto fail;
	if (!rts_alloc_meta(meta, total_v, total_t, in->emit_correspondence))
		goto fail;

	/* Second pass: emit all 6 rigid batches in exact batches.json order */
	for (bi = 0u; bi < RT_RECIPE_SNIPER_R9_BATCH_COUNT; bi++)
	{
		uint16_t pk = k_sniper_r9_batches[bi].part_id;
		int16_t nd = k_sniper_r9_batches[bi].rigid_node;
		uint32_t nv = batch_v[bi];
		uint32_t nt = batch_t[bi];
		uint32_t *remap = (uint32_t *)malloc((size_t)raw[pk].nv * sizeof(uint32_t));
		float *pos = (float *)malloc((size_t)nv * 3u * sizeof(float));
		float *nrm = (float *)malloc((size_t)nv * 3u * sizeof(float));
		float *uv = (float *)malloc((size_t)nv * 2u * sizeof(float));
		float *buv = (float *)malloc((size_t)nv * 2u * sizeof(float));
		uint32_t *tris = (uint32_t *)malloc((size_t)nt * 3u * sizeof(uint32_t));
		uint16_t *t_zones = (uint16_t *)malloc((size_t)nt * sizeof(uint16_t));
		uint32_t i, t, vi = 0u, ti = 0u;
		uint32_t v0 = out_mesh->vcount;
		uint32_t t0 = out_mesh->tcount;
		struct rt_refine_part_desc desc;
		uint16_t mat_id = (pk == 0u)
			? (in->retail_part0.material_id ? in->retail_part0.material_id : 10u)
			: (in->retail_part2.material_id ? in->retail_part2.material_id : 11u);
		int wmode = (in->winding_mode == RT_REFINE_WINDING_CW)
			? RT_REFINE_WINDING_CW : RT_REFINE_WINDING_CCW;

		if (remap == NULL || pos == NULL || nrm == NULL || uv == NULL ||
		    buv == NULL || tris == NULL || t_zones == NULL)
		{
			free(remap); free(pos); free(nrm); free(uv);
			free(buv); free(tris); free(t_zones);
			goto fail;
		}
		for (i = 0u; i < raw[pk].nv; i++)
			remap[i] = UINT32_MAX;

		for (t = 0u; t < raw[pk].nt; t++)
		{
			uint16_t a = raw[pk].tris[3u * t + 0u];
			if (v_node[pk][a] == nd)
			{
				uint16_t b = raw[pk].tris[3u * t + 1u];
				uint16_t c = raw[pk].tris[3u * t + 2u];
				remap[a] = 0u;
				remap[b] = 0u;
				remap[c] = 0u;
			}
		}
		for (i = 0u; i < raw[pk].nv; i++)
		{
			if (remap[i] == 0u)
			{
				const uint8_t *vr = raw[pk].verts + (size_t)i * 32u;
				double loc[2];
				remap[i] = vi;
				pos[3u * vi + 0u] = rts_read_f32_le(vr + 0u);
				pos[3u * vi + 1u] = rts_read_f32_le(vr + 4u);
				pos[3u * vi + 2u] = rts_read_f32_le(vr + 8u);
				rts_unpack_11_11_10(rts_read_u32_le(vr + 12u), nrm + 3u * vi);
				/* Separate retail/zone-local UV in mesh->uv and 2048^2 atlas UV in meta->bake_uv */
				if (v_zone[pk][i] >= 32u && v_zone[pk][i] <= 34u)
				{
					uv[2u * vi + 0u] = (float)(v_uv512[pk][2u * i + 0u] / 512.0);
					uv[2u * vi + 1u] = (float)(v_uv512[pk][2u * i + 1u] / 512.0);
				}
				else
				{
					rt_recipe_sniper_r9_decode_zone_local(v_zone[pk][i], v_uv512[pk] + 2u * i, loc);
					uv[2u * vi + 0u] = (float)loc[0];
					uv[2u * vi + 1u] = (float)loc[1];
				}
				buv[2u * vi + 0u] = v_bake_uv[pk][2u * i + 0u];
				buv[2u * vi + 1u] = v_bake_uv[pk][2u * i + 1u];
				vi++;
			}
		}
		for (t = 0u; t < raw[pk].nt; t++)
		{
			uint16_t a = raw[pk].tris[3u * t + 0u];
			if (v_node[pk][a] == nd)
			{
				uint16_t b = raw[pk].tris[3u * t + 1u];
				uint16_t c = raw[pk].tris[3u * t + 2u];
				tris[3u * ti + 0u] = remap[a];
				tris[3u * ti + 1u] = remap[b];
				tris[3u * ti + 2u] = remap[c];
				t_zones[ti] = v_zone[pk][a];
				ti++;
			}
		}

		memset(&desc, 0, sizeof(desc));
		desc.pos = pos;
		desc.nrm = nrm;
		desc.uv = buv;
		desc.tris = tris;
		desc.vcount = nv;
		desc.tcount = nt;
		desc.material_id = mat_id;
		desc.rigid_node = (uint16_t)nd;
		desc.winding_mode = wmode;

		if (!rt_mesh_append_part(out_mesh, &desc))
		{
			free(remap); free(pos); free(nrm); free(uv);
			free(buv); free(tris); free(t_zones);
			goto fail;
		}

		for (i = 0u; i < nv; i++)
		{
			uint32_t gv = v0 + i;
			const float *mn = out_mesh->nrm + 3u * gv;
			const float *mt = out_mesh->tan + 3u * gv;
			const float *mb = out_mesh->bin + 3u * gv;
			float handed = (mn[1] * mt[2] - mn[2] * mt[1]) * mb[0] +
			               (mn[2] * mt[0] - mn[0] * mt[2]) * mb[1] +
			               (mn[0] * mt[1] - mn[1] * mt[0]) * mb[2];
			out_mesh->uv[2u * gv + 0u] = uv[2u * i + 0u];
			out_mesh->uv[2u * gv + 1u] = uv[2u * i + 1u];
			meta->bake_uv[2u * gv + 0u] = buv[2u * i + 0u];
			meta->bake_uv[2u * gv + 1u] = buv[2u * i + 1u];
			meta->tan_sign[gv] = (handed < 0.0f) ? (int8_t)-1 : (int8_t)1;
		}

		for (t = 0u; t < nt; t++)
		{
			uint32_t gt = t0 + t;
			uint16_t zid = t_zones[t];
			meta->part_id[gt] = pk;
			meta->batch_id[gt] = (uint16_t)bi;
			meta->chart_id[gt] = zid;
			meta->rigid_node[gt] = nd;
			meta->feature_id[gt] = rts_feature_for_zone(zid);
			if (meta->source_tri != NULL)
				meta->source_tri[gt] = UINT32_MAX;
			if (zid == 8u) window_tris++;
			else if (zid == 32u) scope_tris++;
			else if (zid == 33u) face_tris++;
			else if (zid == 34u) wheel_tris++;
			else if (zid == 35u) joint_tris++;
		}

		if (out_result != NULL)
		{
			struct rt_recipe_batch_desc *bd = &out_result->batches[bi];
			bd->part_id = pk;
			bd->material_id = mat_id;
			bd->rigid_node = nd;
			bd->reserved = 0u;
			bd->bone_name = k_sniper_r9_node_names[nd];
			bd->first_vert = v0;
			bd->vcount = nv;
			bd->first_tri = t0;
			bd->tcount = nt;
			bd->node_scale_hint = 1.0f;
		}

		free(remap);
		free(pos);
		free(nrm);
		free(uv);
		free(buv);
		free(tris);
		free(t_zones);
	}

	if (window_tris == 0u || scope_tris == 0u || face_tris == 0u || wheel_tris == 0u)
		goto fail;

	if (out_result != NULL)
	{
		out_result->recipe_version = RT_RECIPE_SNIPER_R9_VERSION;
		out_result->quality = quality;
		out_result->used_study_tier = 1;
		out_result->retail_fingerprint_ok = 1;
		out_result->batch_count = RT_RECIPE_SNIPER_R9_BATCH_COUNT;
		out_result->rigid_node_count = RT_RECIPE_SNIPER_R9_RIGID_NODE_COUNT;
		out_result->window_tris = window_tris;
		out_result->scope_tris = scope_tris;
		out_result->faceplate_tris = face_tris;
		out_result->wheel_tris = wheel_tris;
		out_result->joint_tris = joint_tris;
		out_result->total_verts = out_mesh->vcount;
		out_result->total_tris = out_mesh->tcount;
		rt_recipe_sniper_r9_get_optics(out_result->optics, &out_result->optic_count);
		out_result->max_uv_roundtrip_err = max_rt_err;
	}

	ok = 1;

fail:
	for (k = 0; k < 2; k++)
	{
		rts_raw_study_mesh_free(&raw[k]);
		free(v_zone[k]);
		free(v_uv512[k]);
		free(v_bake_uv[k]);
		free(v_node[k]);
	}
	if (out_meta == NULL)
		rt_recipe_surface_meta_free(&local_meta);
	else if (!ok)
		rt_recipe_surface_meta_free(out_meta);
	if (!ok)
		rt_refine_mesh_free(out_mesh);
	return ok;
}

/* ---------- Native C11 retail-buffer procedural fallback (zero external files) ---------- */

static uint16_t rts_pick_zone_for_retail_face(uint16_t part_id, int16_t node, const double uv512[2])
{
	if (part_id == 0u)
	{
		if (node == 2)
			return 34u; /* wheel */
		if (node == 1)
			return 5u;  /* mag */
		if (node == 3)
			return 6u;  /* ammo */
		if (uv512[1] > 460.0 && uv512[0] > 315.0 && uv512[0] < 450.0)
			return 33u; /* rear faceplate */
		if (uv512[0] > 80.0 && uv512[1] > 55.0 && uv512[1] < 460.0)
			return 32u; /* scope */
		return 0u; /* receiver */
	}
	if (node == 1)
		return 28u; /* mag floor / follower */
	return 22u; /* composite stock */
}

static int rts_build_from_retail_only(
	const struct rt_sniper_r9_input *in,
	int quality,
	struct rt_refine_mesh *out_mesh,
	struct rt_recipe_surface_meta *out_meta,
	struct rt_sniper_r9_result *out_result)
{
	uint32_t div = (quality == RT_RECIPE_QUALITY_NEAR) ? 4u : 3u;
	uint32_t v_per_tri = (div + 1u) * (div + 2u) / 2u;
	uint32_t t_per_tri = div * div;
	uint32_t batch_src_t[RT_RECIPE_SNIPER_R9_BATCH_COUNT];
	uint32_t total_v = 0u, total_t = 0u;
	/* Side window adds 28 * 80 + 1 = 2241 verts, 27 * 80 * 2 + 80 = 4400 tris */
	const uint32_t win_v = 28u * 80u + 1u;
	const uint32_t win_t = 27u * 80u * 2u + 80u;
	struct rt_recipe_surface_meta local_meta;
	struct rt_recipe_surface_meta *meta;
	uint32_t bi;
	double max_rt_err = 0.0;
	uint32_t scope_tris = 0u, face_tris = 0u, wheel_tris = 0u;
	int wmode = (in->winding_mode == RT_REFINE_WINDING_CW)
		? RT_REFINE_WINDING_CW : RT_REFINE_WINDING_CCW;

	memset(batch_src_t, 0, sizeof(batch_src_t));
	rt_recipe_surface_meta_init(&local_meta);
	meta = (out_meta != NULL) ? out_meta : &local_meta;

	for (bi = 0u; bi < RT_RECIPE_SNIPER_R9_BATCH_COUNT; bi++)
	{
		uint16_t pk = k_sniper_r9_batches[bi].part_id;
		int16_t nd = k_sniper_r9_batches[bi].rigid_node;
		const struct rt_recipe_retail_part *rp = (pk == 0u) ? &in->retail_part0 : &in->retail_part2;
		uint32_t t;
		if (rp->pos == NULL || rp->uv == NULL || rp->tris == NULL || rp->nodes2 == NULL)
			return 0;
		for (t = 0u; t < rp->tcount; t++)
		{
			uint32_t i0 = rp->tris[3u * t];
			if ((int16_t)rp->nodes2[2u * i0] == nd)
				batch_src_t[bi]++;
		}
		total_v += batch_src_t[bi] * v_per_tri;
		total_t += batch_src_t[bi] * t_per_tri;
	}

	total_v += win_v;
	total_t += win_t;
	if (!rt_refine_mesh_reserve(out_mesh, total_v, total_t))
		return 0;
	if (!rts_alloc_meta(meta, total_v, total_t, in->emit_correspondence))
	{
		rt_refine_mesh_free(out_mesh);
		return 0;
	}

	for (bi = 0u; bi < RT_RECIPE_SNIPER_R9_BATCH_COUNT; bi++)
	{
		uint16_t pk = k_sniper_r9_batches[bi].part_id;
		int16_t nd = k_sniper_r9_batches[bi].rigid_node;
		const struct rt_recipe_retail_part *rp = (pk == 0u) ? &in->retail_part0 : &in->retail_part2;
		uint32_t nt_src = batch_src_t[bi];
		uint32_t nv = nt_src * v_per_tri;
		uint32_t nt = nt_src * t_per_tri;
		float *pos = NULL, *nrm = NULL, *uv = NULL, *buv = NULL;
		uint32_t *tris = NULL;
		uint16_t *t_zones = NULL;
		uint32_t *t_src = NULL;
		float *t_cuv = NULL;
		uint32_t v0 = out_mesh->vcount;
		uint32_t t0 = out_mesh->tcount;
		uint32_t vi = 0u, ti = 0u, st;
		struct rt_refine_part_desc desc;
		uint16_t mat_id = rp->material_id ? rp->material_id : (uint16_t)(10u + pk);

		if (nt_src == 0u)
			continue;

		pos = (float *)malloc((size_t)nv * 3u * sizeof(float));
		nrm = (float *)malloc((size_t)nv * 3u * sizeof(float));
		uv = (float *)malloc((size_t)nv * 2u * sizeof(float));
		buv = (float *)malloc((size_t)nv * 2u * sizeof(float));
		tris = (uint32_t *)malloc((size_t)nt * 3u * sizeof(uint32_t));
		t_zones = (uint16_t *)malloc((size_t)nt * sizeof(uint16_t));
		if (in->emit_correspondence)
		{
			t_src = (uint32_t *)malloc((size_t)nt * sizeof(uint32_t));
			t_cuv = (float *)malloc((size_t)nt * 6u * sizeof(float));
		}
		if (pos == NULL || nrm == NULL || uv == NULL || buv == NULL ||
		    tris == NULL || t_zones == NULL ||
		    (in->emit_correspondence && (t_src == NULL || t_cuv == NULL)))
		{
			free(pos); free(nrm); free(uv); free(buv);
			free(tris); free(t_zones); free(t_src); free(t_cuv);
			rt_refine_mesh_free(out_mesh);
			if (out_meta == NULL)
				rt_recipe_surface_meta_free(&local_meta);
			else
				rt_recipe_surface_meta_free(out_meta);
			return 0;
		}

		for (st = 0u; st < rp->tcount; st++)
		{
			uint32_t idx[3];
			double uv512_c[2];
			uint16_t zid;
			const struct rt_sniper_r9_atlas_zone *zinfo;
			uint32_t base_v = vi;
			uint32_t row_off[8];
			uint32_t y, x;
			double fn[3], e1[3], e2[3], flen;

			idx[0] = rp->tris[3u * st + 0u];
			idx[1] = rp->tris[3u * st + 1u];
			idx[2] = rp->tris[3u * st + 2u];
			if ((int16_t)rp->nodes2[2u * idx[0]] != nd)
				continue;

			uv512_c[0] = ((double)rp->uv[2u * idx[0]] + (double)rp->uv[2u * idx[1]] + (double)rp->uv[2u * idx[2]]) * (512.0 / 3.0);
			uv512_c[1] = ((double)rp->uv[2u * idx[0] + 1u] + (double)rp->uv[2u * idx[1] + 1u] + (double)rp->uv[2u * idx[2] + 1u]) * (512.0 / 3.0);
			zid = rts_pick_zone_for_retail_face(pk, nd, uv512_c);
			zinfo = rt_recipe_sniper_r9_find_zone(zid);

			e1[0] = (double)rp->pos[3u * idx[1] + 0u] - (double)rp->pos[3u * idx[0] + 0u];
			e1[1] = (double)rp->pos[3u * idx[1] + 1u] - (double)rp->pos[3u * idx[0] + 1u];
			e1[2] = (double)rp->pos[3u * idx[1] + 2u] - (double)rp->pos[3u * idx[0] + 2u];
			e2[0] = (double)rp->pos[3u * idx[2] + 0u] - (double)rp->pos[3u * idx[0] + 0u];
			e2[1] = (double)rp->pos[3u * idx[2] + 1u] - (double)rp->pos[3u * idx[0] + 1u];
			e2[2] = (double)rp->pos[3u * idx[2] + 2u] - (double)rp->pos[3u * idx[0] + 2u];
			fn[0] = e2[1] * e1[2] - e2[2] * e1[1];
			fn[1] = e2[2] * e1[0] - e2[0] * e1[2];
			fn[2] = e2[0] * e1[1] - e2[1] * e1[0];
			flen = sqrt(fn[0] * fn[0] + fn[1] * fn[1] + fn[2] * fn[2]);
			if (flen > 1e-12)
			{
				fn[0] /= flen; fn[1] /= flen; fn[2] /= flen;
			}
			else
			{
				fn[0] = 0.0; fn[1] = 0.0; fn[2] = 1.0;
			}

			for (y = 0u; y <= div; y++)
			{
				row_off[y] = vi - base_v;
				for (x = 0u; x <= div - y; x++)
				{
					double bx = (double)x / (double)div;
					double by = (double)y / (double)div;
					double bz = 1.0 - bx - by;
					double px = bz * rp->pos[3u * idx[0] + 0u] + bx * rp->pos[3u * idx[1] + 0u] + by * rp->pos[3u * idx[2] + 0u];
					double py = bz * rp->pos[3u * idx[0] + 1u] + bx * rp->pos[3u * idx[1] + 1u] + by * rp->pos[3u * idx[2] + 1u];
					double pz = bz * rp->pos[3u * idx[0] + 2u] + bx * rp->pos[3u * idx[1] + 2u] + by * rp->pos[3u * idx[2] + 2u];
					double nx, ny, nz, nlen;
					double ru, rv, u512[2], dec[2];
					float btmp[2];

					if (rp->nrm != NULL)
					{
						nx = bz * rp->nrm[3u * idx[0] + 0u] + bx * rp->nrm[3u * idx[1] + 0u] + by * rp->nrm[3u * idx[2] + 0u];
						ny = bz * rp->nrm[3u * idx[0] + 1u] + bx * rp->nrm[3u * idx[1] + 1u] + by * rp->nrm[3u * idx[2] + 1u];
						nz = bz * rp->nrm[3u * idx[0] + 2u] + bx * rp->nrm[3u * idx[1] + 2u] + by * rp->nrm[3u * idx[2] + 2u];
					}
					else
					{
						nx = fn[0]; ny = fn[1]; nz = fn[2];
					}
					nlen = sqrt(nx * nx + ny * ny + nz * nz);
					if (nlen > 1e-12)
					{
						nx /= nlen; ny /= nlen; nz /= nlen;
					}
					else
					{
						nx = fn[0]; ny = fn[1]; nz = fn[2];
					}

					ru = bz * rp->uv[2u * idx[0] + 0u] + bx * rp->uv[2u * idx[1] + 0u] + by * rp->uv[2u * idx[2] + 0u];
					rv = bz * rp->uv[2u * idx[0] + 1u] + bx * rp->uv[2u * idx[1] + 1u] + by * rp->uv[2u * idx[2] + 1u];
					if (zinfo != NULL)
					{
						u512[0] = zinfo->min_uv512[0] + (zinfo->max_uv512[0] - zinfo->min_uv512[0]) * (ru < 0.0 ? 0.0 : (ru > 1.0 ? 1.0 : ru));
						u512[1] = zinfo->min_uv512[1] + (zinfo->max_uv512[1] - zinfo->min_uv512[1]) * (rv < 0.0 ? 0.0 : (rv > 1.0 ? 1.0 : rv));
					}
					else
					{
						u512[0] = ru * 512.0;
						u512[1] = rv * 512.0;
					}
					rt_recipe_sniper_r9_encode_uv(zid, u512, btmp);
					if (rt_recipe_sniper_r9_decode_uv(zid, btmp, dec))
					{
						double e0 = fabs(dec[0] - u512[0]);
						double e1_ = fabs(dec[1] - u512[1]);
						if (e0 > max_rt_err) max_rt_err = e0;
						if (e1_ > max_rt_err) max_rt_err = e1_;
					}

					pos[3u * vi + 0u] = (float)px;
					pos[3u * vi + 1u] = (float)py;
					pos[3u * vi + 2u] = (float)pz;
					nrm[3u * vi + 0u] = (float)nx;
					nrm[3u * vi + 1u] = (float)ny;
					nrm[3u * vi + 2u] = (float)nz;
					uv[2u * vi + 0u] = (float)ru;
					uv[2u * vi + 1u] = (float)rv;
					buv[2u * vi + 0u] = btmp[0];
					buv[2u * vi + 1u] = btmp[1];
					vi++;
				}
			}

			for (y = 0u; y < div; y++)
			{
				for (x = 0u; x < div - y; x++)
				{
					uint32_t a = base_v + row_off[y] + x;
					uint32_t b = base_v + row_off[y] + x + 1u;
					uint32_t c = base_v + row_off[y + 1u] + x;
					tris[3u * ti + 0u] = a;
					tris[3u * ti + 1u] = b;
					tris[3u * ti + 2u] = c;
					t_zones[ti] = zid;
					if (in->emit_correspondence)
					{
						t_src[ti] = st;
						t_cuv[6u * ti + 0u] = (float)x / (float)div;
						t_cuv[6u * ti + 1u] = (float)y / (float)div;
						t_cuv[6u * ti + 2u] = (float)(x + 1u) / (float)div;
						t_cuv[6u * ti + 3u] = (float)y / (float)div;
						t_cuv[6u * ti + 4u] = (float)x / (float)div;
						t_cuv[6u * ti + 5u] = (float)(y + 1u) / (float)div;
					}
					ti++;
					if (x + y + 1u < div)
					{
						uint32_t d = base_v + row_off[y + 1u] + x + 1u;
						tris[3u * ti + 0u] = b;
						tris[3u * ti + 1u] = d;
						tris[3u * ti + 2u] = c;
						t_zones[ti] = zid;
						if (in->emit_correspondence)
						{
							t_src[ti] = st;
							t_cuv[6u * ti + 0u] = (float)(x + 1u) / (float)div;
							t_cuv[6u * ti + 1u] = (float)y / (float)div;
							t_cuv[6u * ti + 2u] = (float)(x + 1u) / (float)div;
							t_cuv[6u * ti + 3u] = (float)(y + 1u) / (float)div;
							t_cuv[6u * ti + 4u] = (float)x / (float)div;
							t_cuv[6u * ti + 5u] = (float)(y + 1u) / (float)div;
						}
						ti++;
					}
				}
			}
		}

		memset(&desc, 0, sizeof(desc));
		desc.pos = pos;
		desc.nrm = nrm;
		desc.uv = buv;
		desc.tris = tris;
		desc.vcount = vi;
		desc.tcount = ti;
		desc.material_id = mat_id;
		desc.rigid_node = (uint16_t)nd;
		desc.winding_mode = wmode;

		if (!rt_mesh_append_part(out_mesh, &desc))
		{
			free(pos); free(nrm); free(uv); free(buv);
			free(tris); free(t_zones); free(t_src); free(t_cuv);
			rt_refine_mesh_free(out_mesh);
			if (out_meta == NULL)
				rt_recipe_surface_meta_free(&local_meta);
			else
				rt_recipe_surface_meta_free(out_meta);
			return 0;
		}

		for (st = 0u; st < vi; st++)
		{
			uint32_t gv = v0 + st;
			const float *mn = out_mesh->nrm + 3u * gv;
			const float *mt = out_mesh->tan + 3u * gv;
			const float *mb = out_mesh->bin + 3u * gv;
			float handed = (mn[1] * mt[2] - mn[2] * mt[1]) * mb[0] +
			               (mn[2] * mt[0] - mn[0] * mt[2]) * mb[1] +
			               (mn[0] * mt[1] - mn[1] * mt[0]) * mb[2];
			out_mesh->uv[2u * gv + 0u] = uv[2u * st + 0u];
			out_mesh->uv[2u * gv + 1u] = uv[2u * st + 1u];
			meta->bake_uv[2u * gv + 0u] = buv[2u * st + 0u];
			meta->bake_uv[2u * gv + 1u] = buv[2u * st + 1u];
			meta->tan_sign[gv] = (handed < 0.0f) ? (int8_t)-1 : (int8_t)1;
		}
		for (st = 0u; st < ti; st++)
		{
			uint32_t gt = t0 + st;
			uint16_t zid = t_zones[st];
			meta->part_id[gt] = pk;
			meta->batch_id[gt] = (uint16_t)bi;
			meta->chart_id[gt] = zid;
			meta->rigid_node[gt] = nd;
			meta->feature_id[gt] = rts_feature_for_zone(zid);
			if (meta->source_tri != NULL)
			{
				meta->source_tri[gt] = t_src[st];
				memcpy(meta->source_corner_uv + 6u * gt, t_cuv + 6u * st, 6u * sizeof(float));
			}
			if (zid == 32u) scope_tris++;
			else if (zid == 33u) face_tris++;
			else if (zid == 34u) wheel_tris++;
		}

		/* Append analytical sealed side window directly into batch 0 (metal, frame gun) */
		if (bi == 0u)
		{
			if (!rt_recipe_sniper_r9_build_side_window(mat_id, wmode, out_mesh, meta))
			{
				free(pos); free(nrm); free(uv); free(buv);
				free(tris); free(t_zones); free(t_src); free(t_cuv);
				rt_refine_mesh_free(out_mesh);
				if (out_meta == NULL)
					rt_recipe_surface_meta_free(&local_meta);
				else
					rt_recipe_surface_meta_free(out_meta);
				return 0;
			}
		}

		if (out_result != NULL)
		{
			struct rt_recipe_batch_desc *bd = &out_result->batches[bi];
			bd->part_id = pk;
			bd->material_id = mat_id;
			bd->rigid_node = nd;
			bd->reserved = 0u;
			bd->bone_name = k_sniper_r9_node_names[nd];
			bd->first_vert = v0;
			bd->vcount = out_mesh->vcount - v0;
			bd->first_tri = t0;
			bd->tcount = out_mesh->tcount - t0;
			bd->node_scale_hint = 1.0f;
		}

		free(pos); free(nrm); free(uv); free(buv);
		free(tris); free(t_zones); free(t_src); free(t_cuv);
	}

	if (out_result != NULL)
	{
		out_result->recipe_version = RT_RECIPE_SNIPER_R9_VERSION;
		out_result->quality = quality;
		out_result->used_study_tier = 0;
		out_result->retail_fingerprint_ok = 1;
		out_result->batch_count = RT_RECIPE_SNIPER_R9_BATCH_COUNT;
		out_result->rigid_node_count = RT_RECIPE_SNIPER_R9_RIGID_NODE_COUNT;
		out_result->window_tris = win_t;
		out_result->scope_tris = scope_tris;
		out_result->faceplate_tris = face_tris;
		out_result->wheel_tris = wheel_tris;
		out_result->joint_tris = 0u;
		out_result->total_verts = out_mesh->vcount;
		out_result->total_tris = out_mesh->tcount;
		rt_recipe_sniper_r9_get_optics(out_result->optics, &out_result->optic_count);
		out_result->max_uv_roundtrip_err = max_rt_err;
	}

	if (out_meta == NULL)
		rt_recipe_surface_meta_free(&local_meta);
	return 1;
}

/* ---------- Public build entry point ---------- */

int rt_recipe_sniper_r9_build(
	const struct rt_sniper_r9_input *in,
	int quality,
	struct rt_refine_mesh *out_mesh,
	struct rt_recipe_surface_meta *out_meta,
	struct rt_sniper_r9_result *out_result)
{
	if (out_mesh != NULL)
		rt_refine_mesh_init(out_mesh);
	if (out_meta != NULL)
		rt_recipe_surface_meta_init(out_meta);
	if (out_result != NULL)
		memset(out_result, 0, sizeof(*out_result));

	if (in == NULL || out_mesh == NULL)
		return 0;
	if (quality != RT_RECIPE_QUALITY_NEAR && quality != RT_RECIPE_QUALITY_COMPACT)
		return 0;

	/* Strict retail fingerprint gate: abort cleanly on mismatch (zero generic beveling). */
	if (!rt_recipe_sniper_r9_validate_retail(in))
		return 0;

	if (in->study_tier_dir != NULL && in->study_tier_dir[0] != '\0')
		return rts_build_from_study_dir(in, quality, out_mesh, out_meta, out_result);

	return rts_build_from_retail_only(in, quality, out_mesh, out_meta, out_result);
}
