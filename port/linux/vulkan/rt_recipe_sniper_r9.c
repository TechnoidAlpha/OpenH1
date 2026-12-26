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

/* ---------- Native C11 retail-buffer procedural R9 builder (zero external files) ---------- */

static double rts_clamp(double x, double lo, double hi)
{
	if (x < lo) return lo;
	if (x > hi) return hi;
	return x;
}

static double rts_ramp(double a, double b, double x)
{
	double denom = b - a;
	double t;
	if (fabs(denom) < 1e-12)
		return (x >= b) ? 1.0 : 0.0;
	t = rts_clamp((x - a) / denom, 0.0, 1.0);
	return t * t * (3.0 - 2.0 * t);
}

static double rts_unit3(double v[3])
{
	double len = sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
	if (len > 1e-12)
	{
		v[0] /= len;
		v[1] /= len;
		v[2] /= len;
	}
	return len;
}

static double rts_rr_sdf(double x, double y, double w, double h, double r)
{
	double ax = fabs(x) - w + r;
	double by = fabs(y) - h + r;
	double cx = (ax > 0.0) ? ax : 0.0;
	double cy = (by > 0.0) ? by : 0.0;
	double m = (ax > by) ? ax : by;
	if (m > 0.0) m = 0.0;
	return sqrt(cx * cx + cy * cy) + m - r;
}

/* Exact r4/build.py::height(x, y) in milli-WU for the rear optical faceplate (zone 33). */
static double rts_faceplate_height(double x, double y)
{
	double d_dot = hypot(x - 340.6, y - 483.6) - 7.96;
	double d_wave = rts_rr_sdf(x - 378.1, y - 483.5, 25.62, 7.78, 1.55);
	double ir_r = (y < 483.1) ? 7.7 : 0.52;
	double d_ir = rts_rr_sdf(x - 420.45, y - 483.1, 7.85, 7.72, ir_r);
	double b = (d_dot < d_wave) ? d_dot : d_wave;
	double a = 1e9;
	double h;
	int k;

	if (d_ir < b)
		b = d_ir;
	for (k = 0; k < 4; k++)
	{
		double dk = hypot(x - (340.45 + 18.68 * (double)k), y - 502.0);
		if (dk < a) a = dk;
	}

	/* Dark, turned lip around recessed shallow convex cover glass (stays behind waveform draw). */
	h = 0.32 * rts_ramp(0.46, -0.68, b)
	    - 0.125 * exp(-((b - 0.85) / 0.48) * ((b - 0.85) / 0.48))
	    + 0.08 * exp(-((b - 1.52) / 0.30) * ((b - 1.52) / 0.30));
	h -= 0.102 * rts_ramp(-0.4, -7.0, b);
	/* 4 captive screw heads with bevel, annular seat, and inset drive. */
	h += 0.19 * rts_ramp(3.7, 3.12, a)
	     - 0.29 * rts_ramp(2.95, 2.17, a)
	     + 0.16 * rts_ramp(1.25, 0.69, a);
	return h;
}

/* Exact curve.py::round_edges polar radius + offset + blend for scope housing (x in [18.5, 67.6] mm). */
static double rts_curve_polar(const double a[4], const double b[4], double theta)
{
	int j = 1;
	double h, l, denom;

	if (theta > atan2(a[1], b[1])) j = 2;
	if (theta > atan2(a[2], b[2])) j = 3;
	h = a[j] - a[j - 1];
	l = b[j - 1] - b[j];
	denom = h * cos(theta) + l * sin(theta);
	if (fabs(denom) < 1e-12)
		return 1.0;
	return (h * b[j] + l * a[j]) / denom;
}

static void rts_scope_corner_eval(
	double x_mm, double y_mm, double z_mm,
	double out_off_mm[3], double out_guide[3], double *out_blend)
{
	static const double a1[4] = { 0.0, 0.515, 0.846, 1.0 };
	static const double b1[4] = { 1.0, 0.820, 0.566, 0.0 };
	static const double a2[4] = { 0.0, 0.480, 0.810, 1.0 };
	static const double b2[4] = { 1.0, 0.840, 0.535, 0.0 };
	double k = rts_ramp(26.38, 31.02, x_mm);
	double ry = 4.33 + 1.29 * k;
	double rz = 6.92 + 2.17 * k;
	double cy = 14.90 + 0.97 * k;
	double yrel = y_mm + 11.54;
	double sy = (yrel > 0.0) ? 1.0 : ((yrel < 0.0) ? -1.0 : 0.0);
	double u = fabs(yrel) - cy;
	double w = (z_mm - 66.04) / rz;
	double r, theta, radius, blend, d;

	if (u < 0.0) u = 0.0;
	u /= ry;
	r = hypot(u, w);
	theta = atan2(fabs(w), u);
	radius = rts_curve_polar(a1, b1, theta) * (1.0 - k) + rts_curve_polar(a2, b2, theta) * k;
	if (radius < 0.1) radius = 0.1;
	blend = rts_ramp(18.5, 19.3, x_mm) * rts_ramp(67.6, 66.2, x_mm)
	        * rts_ramp(0.57, 0.98, r) * rts_ramp(1.25, 1.03, r)
	        * rts_ramp(0.0, 0.13, u);
	d = (1.0 / radius - 1.0) * blend;
	out_off_mm[0] = 0.0;
	out_off_mm[1] = sy * ry * u * d;
	out_off_mm[2] = rz * w * d;
	out_guide[0] = 0.0;
	out_guide[1] = sy * u / ry;
	out_guide[2] = w / rz;
	rts_unit3(out_guide);
	if (out_blend != NULL)
		*out_blend = blend;
}

static int rts_meta_ensure_capacity(
	struct rt_recipe_surface_meta *meta,
	uint32_t need_v,
	uint32_t need_t,
	int emit_correspondence)
{
	if (meta == NULL)
		return 1;
	if (need_v > meta->vcount)
	{
		float *nbuv = (float *)realloc(meta->bake_uv, (size_t)need_v * 2u * sizeof(float));
		int8_t *ntsg = (int8_t *)realloc(meta->tan_sign, (size_t)need_v * sizeof(int8_t));
		if (nbuv) meta->bake_uv = nbuv;
		if (ntsg) meta->tan_sign = ntsg;
		if (!nbuv || !ntsg)
			return 0;
		memset(meta->bake_uv + (size_t)meta->vcount * 2u, 0,
		       (size_t)(need_v - meta->vcount) * 2u * sizeof(float));
		memset(meta->tan_sign + meta->vcount, 0,
		       (size_t)(need_v - meta->vcount) * sizeof(int8_t));
		meta->vcount = need_v;
	}
	if (need_t > meta->tcount)
	{
		uint16_t *np = (uint16_t *)realloc(meta->part_id, (size_t)need_t * sizeof(uint16_t));
		uint16_t *nb = (uint16_t *)realloc(meta->batch_id, (size_t)need_t * sizeof(uint16_t));
		uint16_t *nc = (uint16_t *)realloc(meta->chart_id, (size_t)need_t * sizeof(uint16_t));
		int16_t  *nr = (int16_t *)realloc(meta->rigid_node, (size_t)need_t * sizeof(int16_t));
		uint32_t *nf = (uint32_t *)realloc(meta->feature_id, (size_t)need_t * sizeof(uint32_t));
		if (np) meta->part_id = np;
		if (nb) meta->batch_id = nb;
		if (nc) meta->chart_id = nc;
		if (nr) meta->rigid_node = nr;
		if (nf) meta->feature_id = nf;
		if (!np || !nb || !nc || !nr || !nf)
			return 0;
		memset(meta->part_id + meta->tcount, 0, (size_t)(need_t - meta->tcount) * sizeof(uint16_t));
		memset(meta->batch_id + meta->tcount, 0, (size_t)(need_t - meta->tcount) * sizeof(uint16_t));
		memset(meta->chart_id + meta->tcount, 0, (size_t)(need_t - meta->tcount) * sizeof(uint16_t));
		memset(meta->rigid_node + meta->tcount, 0, (size_t)(need_t - meta->tcount) * sizeof(int16_t));
		memset(meta->feature_id + meta->tcount, 0, (size_t)(need_t - meta->tcount) * sizeof(uint32_t));
		if (emit_correspondence)
		{
			uint32_t *ns = (uint32_t *)realloc(meta->source_tri, (size_t)need_t * sizeof(uint32_t));
			float *ncu = (float *)realloc(meta->source_corner_uv, (size_t)need_t * 6u * sizeof(float));
			if (ns) meta->source_tri = ns;
			if (ncu) meta->source_corner_uv = ncu;
			if (!ns || !ncu)
				return 0;
			for (uint32_t k = meta->tcount; k < need_t; k++)
				meta->source_tri[k] = UINT32_MAX;
			memset(meta->source_corner_uv + (size_t)meta->tcount * 6u, 0,
			       (size_t)(need_t - meta->tcount) * 6u * sizeof(float));
		}
		meta->tcount = need_t;
	}
	return 1;
}

static void rts_encode_clamped_bake_uv(
	uint16_t zid,
	const double uv512_in[2],
	float out_buv[2],
	double *io_max_rt_err)
{
	const struct rt_sniper_r9_atlas_zone *z = rt_recipe_sniper_r9_find_zone(zid);
	double u512[2], dec[2];

	if (z != NULL)
	{
		u512[0] = rts_clamp(uv512_in[0], z->min_uv512[0], z->max_uv512[0]);
		u512[1] = rts_clamp(uv512_in[1], z->min_uv512[1], z->max_uv512[1]);
	}
	else
	{
		u512[0] = uv512_in[0];
		u512[1] = uv512_in[1];
	}
	rt_recipe_sniper_r9_encode_uv(zid, u512, out_buv);
	if (io_max_rt_err != NULL && rt_recipe_sniper_r9_decode_uv(zid, out_buv, dec))
	{
		double e0 = fabs(dec[0] - u512[0]);
		double e1 = fabs(dec[1] - u512[1]);
		if (e0 > *io_max_rt_err) *io_max_rt_err = e0;
		if (e1 > *io_max_rt_err) *io_max_rt_err = e1;
	}
}

/* Append a generated authored part into out_mesh + meta with exact per-triangle metadata. */
static int rts_append_authored_part(
	struct rt_refine_mesh *out_mesh,
	struct rt_recipe_surface_meta *meta,
	int emit_correspondence,
	uint16_t part_id,
	uint16_t batch_id,
	uint16_t zone_id,
	int16_t rigid_node,
	uint32_t feature_id,
	uint16_t mat_id,
	int wmode,
	const float *pos,
	const float *nrm,
	const float *uv,
	const float *buv,
	const uint32_t *tris,
	uint32_t nv,
	uint32_t nt)
{
	uint32_t v0 = out_mesh->vcount;
	uint32_t t0 = out_mesh->tcount;
	struct rt_refine_part_desc desc;
	uint32_t i, t;

	if (nv < 3u || nt == 0u)
		return 0;
	memset(&desc, 0, sizeof(desc));
	desc.pos = pos;
	desc.nrm = nrm;
	desc.uv = buv;
	desc.tris = tris;
	desc.vcount = nv;
	desc.tcount = nt;
	desc.material_id = mat_id;
	desc.rigid_node = (uint16_t)rigid_node;
	desc.winding_mode = wmode;
	if (!rt_mesh_append_part(out_mesh, &desc))
		return 0;

	if (meta != NULL)
	{
		if (!rts_meta_ensure_capacity(meta, out_mesh->vcount, out_mesh->tcount, emit_correspondence))
			return 0;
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
			meta->part_id[gt] = part_id;
			meta->batch_id[gt] = batch_id;
			meta->chart_id[gt] = zone_id;
			meta->rigid_node[gt] = rigid_node;
			meta->feature_id[gt] = feature_id;
			if (meta->source_tri != NULL)
				meta->source_tri[gt] = UINT32_MAX;
		}
	}
	return 1;
}

/* ---------- Authored Scope Shell, Optical Barrel, Faceplate, Wheel & Joint Builders ---------- */

/* Build r6/build.py::rounded(x, width, height, rx) contour in milli-WU:
 * 2 * n_arc + 2 * n_flat points (default 36, 12 -> exact 96 points matching r6/build.py). */
static uint32_t rts_build_scope_rounded_ring(
	double x_mm, double width, double height, double rx,
	int n_arc, int n_flat, double *out_xyz_mm)
{
	uint32_t cnt = 0u;
	int i;
	double flat_half = width - rx;

	/* Right semicircular arc (-pi/2 .. +pi/2) */
	for (i = 0; i < n_arc; i++)
	{
		double a = ((double)i - (double)n_arc * 0.5) * (M_PI / (double)n_arc);
		out_xyz_mm[3u * cnt + 0u] = x_mm;
		out_xyz_mm[3u * cnt + 1u] = (flat_half + rx * cos(a)) - 11.54;
		out_xyz_mm[3u * cnt + 2u] = (height * sin(a)) + 66.045;
		cnt++;
	}
	/* Top flat land (+flat_half -> -flat_half) */
	for (i = 0; i < n_flat; i++)
	{
		double f = (double)i / (double)n_flat;
		out_xyz_mm[3u * cnt + 0u] = x_mm;
		out_xyz_mm[3u * cnt + 1u] = (flat_half + (-2.0 * flat_half) * f) - 11.54;
		out_xyz_mm[3u * cnt + 2u] = height + 66.045;
		cnt++;
	}
	/* Left semicircular arc (+pi/2 .. +3*pi/2) */
	for (i = 0; i < n_arc; i++)
	{
		double a = ((double)i - (double)n_arc * 0.5) * (M_PI / (double)n_arc);
		out_xyz_mm[3u * cnt + 0u] = x_mm;
		out_xyz_mm[3u * cnt + 1u] = -(flat_half + rx * cos(a)) - 11.54;
		out_xyz_mm[3u * cnt + 2u] = -(height * sin(a)) + 66.045;
		cnt++;
	}
	/* Bottom flat land (-flat_half -> +flat_half) */
	for (i = 0; i < n_flat; i++)
	{
		double f = (double)i / (double)n_flat;
		out_xyz_mm[3u * cnt + 0u] = x_mm;
		out_xyz_mm[3u * cnt + 1u] = (-flat_half + (2.0 * flat_half) * f) - 11.54;
		out_xyz_mm[3u * cnt + 2u] = -height + 66.045;
		cnt++;
	}
	return cnt;
}

/* Build r6/build.py::circle(x, r) contour in milli-WU. */
static uint32_t rts_build_scope_circle_ring(
	double x_mm, double r_mm, int n_seg, double *out_xyz_mm)
{
	int i;
	for (i = 0; i < n_seg; i++)
	{
		double a = (double)i * (2.0 * M_PI / (double)n_seg);
		out_xyz_mm[3u * (uint32_t)i + 0u] = x_mm;
		out_xyz_mm[3u * (uint32_t)i + 1u] = r_mm * cos(a);
		out_xyz_mm[3u * (uint32_t)i + 2u] = 66.054 + r_mm * sin(a);
	}
	return (uint32_t)n_seg;
}

/* Extract one ordered open boundary ring (low-X or high-X end) from a masked retail region,
 * subdivided by div with round_mesh.py's q^2.4 spacing and curve.py's corner rounding so
 * the lofted shell sews watertightly onto the subdivided body. */
struct rts_edge_key
{
	uint32_t a, b;
};

static int rts_cmp_edge_key(const void *pa, const void *pb)
{
	const struct rts_edge_key *ea = (const struct rts_edge_key *)pa;
	const struct rts_edge_key *eb = (const struct rts_edge_key *)pb;
	if (ea->a != eb->a) return (ea->a < eb->a) ? -1 : 1;
	if (ea->b != eb->b) return (ea->b < eb->b) ? -1 : 1;
	return 0;
}

static uint32_t rts_extract_region_boundary_ring(
	const struct rt_recipe_retail_part *rp,
	const uint8_t *face_mask,
	int want_high_x,
	uint32_t div,
	double corner_strength,
	double *out_xyz_mm,
	uint32_t max_pts)
{
	uint32_t *wmap = NULL;
	double *wpos = NULL;
	struct rts_edge_key *edges = NULL;
	uint32_t nw = 0u, ec = 0u, t, i;
	uint32_t open_a[128], open_b[128], nopen = 0u;
	uint8_t used_e[128];
	uint32_t best_seq[128], best_n = 0u;
	double best_mean_x = want_high_x ? -1e9 : 1e9;
	uint32_t out_n = 0u;
	double lat_t[8];

	if (rp == NULL || face_mask == NULL || out_xyz_mm == NULL || div < 1u || div > 7u)
		return 0u;

	for (i = 0u; i <= div; i++)
	{
		double q0 = pow((double)(div - i), 2.40);
		double q1 = pow((double)i, 2.40);
		lat_t[i] = q1 / (q0 + q1);
	}

	wmap = (uint32_t *)malloc((size_t)rp->vcount * sizeof(uint32_t));
	wpos = (double *)malloc((size_t)rp->vcount * 3u * sizeof(double));
	edges = (struct rts_edge_key *)malloc((size_t)rp->tcount * 3u * sizeof(*edges));
	if (!wmap || !wpos || !edges)
	{
		free(wmap); free(wpos); free(edges);
		return 0u;
	}
	for (i = 0u; i < rp->vcount; i++)
		wmap[i] = UINT32_MAX;

	for (t = 0u; t < rp->tcount; t++)
	{
		uint32_t w3[3];
		int c;
		if (!face_mask[t]) continue;
		for (c = 0; c < 3; c++)
		{
			uint32_t vi = rp->tris[3u * t + (uint32_t)c];
			if (wmap[vi] == UINT32_MAX)
			{
				double px = (double)rp->pos[3u * vi + 0u] * 1000.0;
				double py = (double)rp->pos[3u * vi + 1u] * 1000.0;
				double pz = (double)rp->pos[3u * vi + 2u] * 1000.0;
				uint32_t found = UINT32_MAX;
				for (i = 0u; i < nw; i++)
				{
					if (fabs(wpos[3u * i + 0u] - px) < 1e-3 &&
					    fabs(wpos[3u * i + 1u] - py) < 1e-3 &&
					    fabs(wpos[3u * i + 2u] - pz) < 1e-3)
					{
						found = i;
						break;
					}
				}
				if (found == UINT32_MAX)
				{
					found = nw++;
					wpos[3u * found + 0u] = px;
					wpos[3u * found + 1u] = py;
					wpos[3u * found + 2u] = pz;
				}
				wmap[vi] = found;
			}
			w3[c] = wmap[vi];
		}
		for (c = 0; c < 3; c++)
		{
			uint32_t a = w3[c], b = w3[(c + 1) % 3];
			if (a == b) continue;
			edges[ec].a = (a < b) ? a : b;
			edges[ec].b = (a < b) ? b : a;
			ec++;
		}
	}

	qsort(edges, ec, sizeof(*edges), rts_cmp_edge_key);
	for (i = 0u; i < ec; )
	{
		uint32_t run = 1u;
		while (i + run < ec && edges[i + run].a == edges[i].a && edges[i + run].b == edges[i].b)
			run++;
		if (run == 1u && nopen < 128u)
		{
			open_a[nopen] = edges[i].a;
			open_b[nopen] = edges[i].b;
			nopen++;
		}
		i += run;
	}

	memset(used_e, 0, sizeof(used_e));
	for (i = 0u; i < nopen; i++)
	{
		uint32_t seq[128], sn = 0u;
		uint32_t cur, start;
		double mx = 0.0;
		if (used_e[i]) continue;
		used_e[i] = 1u;
		start = open_a[i];
		cur = open_b[i];
		seq[sn++] = start;
		while (cur != start && sn < 128u)
		{
			uint32_t k, found = UINT32_MAX;
			seq[sn++] = cur;
			for (k = 0u; k < nopen; k++)
			{
				if (used_e[k]) continue;
				if (open_a[k] == cur) { found = open_b[k]; used_e[k] = 1u; break; }
				if (open_b[k] == cur) { found = open_a[k]; used_e[k] = 1u; break; }
			}
			if (found == UINT32_MAX)
				break;
			cur = found;
		}
		if (cur == start && sn >= 6u)
		{
			uint32_t k;
			for (k = 0u; k < sn; k++)
				mx += wpos[3u * seq[k] + 0u];
			mx /= (double)sn;
			if ((want_high_x && mx > best_mean_x) || (!want_high_x && mx < best_mean_x))
			{
				best_mean_x = mx;
				best_n = sn;
				memcpy(best_seq, seq, (size_t)sn * sizeof(uint32_t));
			}
		}
	}

	if (best_n >= 6u && best_n * div <= max_pts)
	{
		for (i = 0u; i < best_n; i++)
		{
			uint32_t a = best_seq[i];
			uint32_t b = best_seq[(i + 1u) % best_n];
			uint32_t s;
			for (s = 0u; s < div; s++)
			{
				double f = lat_t[s];
				double px = wpos[3u * a + 0u] * (1.0 - f) + wpos[3u * b + 0u] * f;
				double py = wpos[3u * a + 1u] * (1.0 - f) + wpos[3u * b + 1u] * f;
				double pz = wpos[3u * a + 2u] * (1.0 - f) + wpos[3u * b + 2u] * f;
				if (corner_strength > 0.0)
				{
					double off[3], guide[3], blend = 0.0;
					rts_scope_corner_eval(px, py, pz, off, guide, &blend);
					px += off[0] * corner_strength;
					py += off[1] * corner_strength;
					pz += off[2] * corner_strength;
				}
				out_xyz_mm[3u * out_n + 0u] = px;
				out_xyz_mm[3u * out_n + 1u] = py;
				out_xyz_mm[3u * out_n + 2u] = pz;
				out_n++;
			}
		}
	}

	free(wmap);
	free(wpos);
	free(edges);
	return out_n;
}

/* Exact r6/build.py::loft() in pure C11: unwraps each closed ring monotonically around
 * (center_y, 66.045), stitches adjacent rings with angular-midpoint zipper triangulation,
 * computes angle-weighted smooth outward normals, unwraps perimeter UV with underside seam split. */
static int rts_build_scope_loft(
	double *const *rings_mm,
	const uint32_t *ring_lens,
	uint32_t n_rings,
	double center_y,
	int is_rear,
	uint16_t mat_id,
	int wmode,
	struct rt_refine_mesh *out_mesh,
	struct rt_recipe_surface_meta *meta,
	int emit_correspondence,
	uint32_t *out_tris,
	double *io_max_rt_err)
{
	uint32_t *off = NULL;
	double *pos_mm = NULL;
	double *ang_arr = NULL;
	double *v_param = NULL;
	double *u512_base = NULL;
	double *nrm_d = NULL;
	uint32_t *faces = NULL;
	uint32_t *seam_map = NULL;
	float *pos = NULL, *nrm = NULL, *uv = NULL, *buv = NULL;
	uint32_t total_v = 0u, max_faces = 0u, nf = 0u, extra_v = 0u;
	uint32_t r, i, f;
	int ok = 0;

	if (n_rings < 2u)
		return 0;
	off = (uint32_t *)malloc((size_t)(n_rings + 1u) * sizeof(uint32_t));
	if (!off) return 0;
	off[0] = 0u;
	for (r = 0u; r < n_rings; r++)
	{
		if (ring_lens[r] < 4u) { free(off); return 0; }
		total_v += ring_lens[r];
		off[r + 1u] = total_v;
		if (r + 1u < n_rings)
			max_faces += ring_lens[r] + ring_lens[r + 1u];
	}

	pos_mm = (double *)malloc((size_t)total_v * 3u * sizeof(double));
	ang_arr = (double *)malloc((size_t)(total_v + n_rings) * sizeof(double));
	v_param = (double *)malloc((size_t)total_v * sizeof(double));
	u512_base = (double *)malloc((size_t)total_v * sizeof(double));
	nrm_d = (double *)calloc((size_t)total_v * 3u, sizeof(double));
	faces = (uint32_t *)malloc((size_t)max_faces * 3u * sizeof(uint32_t));
	seam_map = (uint32_t *)malloc((size_t)total_v * sizeof(uint32_t));
	if (!pos_mm || !ang_arr || !v_param || !u512_base || !nrm_d || !faces || !seam_map)
		goto done;

	/* Normalize & unwrap each loop around (center_y, 66.045) */
	for (r = 0u; r < n_rings; r++)
	{
		uint32_t n = ring_lens[r];
		double *raw = rings_mm[r];
		double *tmp_p = (double *)malloc((size_t)n * 3u * sizeof(double));
		double *tmp_a = (double *)malloc((size_t)n * sizeof(double));
		double *dst_p = pos_mm + (size_t)off[r] * 3u;
		double *dst_a = ang_arr + (size_t)(off[r] + r);
		double unwrap_delta = 0.0;
		uint32_t start_idx = 0u, best_seam = 0u;
		double best_abs_a = 1e9, best_d2 = 1e9, perim = 0.0, accum = 0.0;
		int rev = 0;

		if (!tmp_p || !tmp_a)
		{
			free(tmp_p); free(tmp_a);
			goto done;
		}
		for (i = 0u; i < n; i++)
		{
			tmp_p[3u * i + 0u] = raw[3u * i + 0u];
			tmp_p[3u * i + 1u] = raw[3u * i + 1u];
			tmp_p[3u * i + 2u] = raw[3u * i + 2u];
			tmp_a[i] = atan2(tmp_p[3u * i + 2u] - 66.045, tmp_p[3u * i + 1u] - center_y);
		}
		for (i = 1u; i < n; i++)
		{
			double da = tmp_a[i] - tmp_a[i - 1u];
			while (da > M_PI) da -= 2.0 * M_PI;
			while (da < -M_PI) da += 2.0 * M_PI;
			unwrap_delta += da;
		}
		if (unwrap_delta < 0.0)
			rev = 1;
		for (i = 0u; i < n; i++)
		{
			uint32_t si = rev ? (n - 1u - i) : i;
			double aa = fabs(tmp_a[si]);
			if (aa < best_abs_a)
			{
				best_abs_a = aa;
				start_idx = i;
			}
		}
		for (i = 0u; i < n; i++)
		{
			uint32_t rolled = (start_idx + i) % n;
			uint32_t si = rev ? (n - 1u - rolled) : rolled;
			dst_p[3u * i + 0u] = tmp_p[3u * si + 0u];
			dst_p[3u * i + 1u] = tmp_p[3u * si + 1u];
			dst_p[3u * i + 2u] = tmp_p[3u * si + 2u];
			dst_a[i] = tmp_a[si];
			if (i > 0u)
			{
				double da = dst_a[i] - dst_a[i - 1u];
				while (da > M_PI) da -= 2.0 * M_PI;
				while (da < -M_PI) da += 2.0 * M_PI;
				dst_a[i] = dst_a[i - 1u] + da;
			}
		}
		dst_a[n] = dst_a[0] + 2.0 * M_PI;

		/* Compute underside-seam normalized perimeter UV coordinate v in [0, 1) */
		for (i = 0u; i < n; i++)
		{
			double dy = dst_p[3u * i + 1u] - center_y;
			double dz = dst_p[3u * i + 2u] - 54.0;
			double d2 = dy * dy + dz * dz;
			if (d2 < best_d2)
			{
				best_d2 = d2;
				best_seam = i;
			}
		}
		for (i = 0u; i < n; i++)
		{
			uint32_t ia = (best_seam + i) % n;
			uint32_t ib = (best_seam + i + 1u) % n;
			double dx = dst_p[3u * ib + 0u] - dst_p[3u * ia + 0u];
			double dy = dst_p[3u * ib + 1u] - dst_p[3u * ia + 1u];
			double dz = dst_p[3u * ib + 2u] - dst_p[3u * ia + 2u];
			perim += sqrt(dx * dx + dy * dy + dz * dz);
		}
		if (perim < 1e-9) perim = 1.0;
		for (i = 0u; i < n; i++)
		{
			uint32_t ia = (best_seam + i) % n;
			uint32_t ib = (best_seam + i + 1u) % n;
			v_param[off[r] + ia] = accum / perim;
			u512_base[off[r] + ia] = is_rear
				? (318.0 + (357.0 - 318.0) * ((double)r / (double)(n_rings - 1u)))
				: (303.0 + dst_p[3u * ia + 0u]);
			{
				double dx = dst_p[3u * ib + 0u] - dst_p[3u * ia + 0u];
				double dy = dst_p[3u * ib + 1u] - dst_p[3u * ia + 1u];
				double dz = dst_p[3u * ib + 2u] - dst_p[3u * ia + 2u];
				accum += sqrt(dx * dx + dy * dy + dz * dz);
			}
		}
		free(tmp_p);
		free(tmp_a);
	}

	/* Zipper-triangulate adjacent rings by angular midpoints (r6/build.py lines 51-62) */
	for (r = 0u; r + 1u < n_rings; r++)
	{
		uint32_t na = ring_lens[r];
		uint32_t nb = ring_lens[r + 1u];
		const double *aa = ang_arr + (size_t)(off[r] + r);
		const double *ab = ang_arr + (size_t)(off[r + 1u] + r + 1u);
		uint32_t ia = 0u, ib = 0u;

		while (ia < na || ib < nb)
		{
			uint32_t i0 = off[r] + (ia % na);
			uint32_t k0 = off[r + 1u] + (ib % nb);
			if (ib == nb || (ia < na && (aa[ia + 1u] + aa[ia]) < (ab[ib + 1u] + ab[ib])))
			{
				ia++;
				faces[3u * nf + 0u] = i0;
				faces[3u * nf + 1u] = k0;
				faces[3u * nf + 2u] = off[r] + (ia % na);
				nf++;
			}
			else
			{
				ib++;
				faces[3u * nf + 0u] = i0;
				faces[3u * nf + 1u] = k0;
				faces[3u * nf + 2u] = off[r + 1u] + (ib % nb);
				nf++;
			}
		}
	}

	/* Angle-weighted outward smooth normals (r6/build.py lines 65-72: cross(g, e)) */
	for (f = 0u; f < nf; f++)
	{
		uint32_t idx3[3] = { faces[3u * f + 0u], faces[3u * f + 1u], faces[3u * f + 2u] };
		const double *p0 = pos_mm + 3u * idx3[0];
		const double *p1 = pos_mm + 3u * idx3[1];
		const double *p2 = pos_mm + 3u * idx3[2];
		double e[3] = { p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2] };
		double g[3] = { p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2] };
		double fn[3] = {
			g[1] * e[2] - g[2] * e[1],
			g[2] * e[0] - g[0] * e[2],
			g[0] * e[1] - g[1] * e[0]
		};
		int c;
		if (rts_unit3(fn) <= 1e-12)
			continue;
		for (c = 0; c < 3; c++)
		{
			const double *pc = pos_mm + 3u * idx3[c];
			const double *pa = pos_mm + 3u * idx3[(c + 1) % 3];
			const double *pb = pos_mm + 3u * idx3[(c + 2) % 3];
			double qv[3] = { pa[0] - pc[0], pa[1] - pc[1], pa[2] - pc[2] };
			double rv[3] = { pb[0] - pc[0], pb[1] - pc[1], pb[2] - pc[2] };
			double ang = 1.0;
			if (rts_unit3(qv) > 1e-12 && rts_unit3(rv) > 1e-12)
			{
				double d = rts_clamp(qv[0] * rv[0] + qv[1] * rv[1] + qv[2] * rv[2], -1.0, 1.0);
				ang = acos(d);
			}
			nrm_d[3u * idx3[c] + 0u] += fn[0] * ang;
			nrm_d[3u * idx3[c] + 1u] += fn[1] * ang;
			nrm_d[3u * idx3[c] + 2u] += fn[2] * ang;
		}
	}
	for (i = 0u; i < total_v; i++)
	{
		if (rts_unit3(nrm_d + 3u * i) <= 1e-12)
		{
			nrm_d[3u * i + 0u] = 0.0;
			nrm_d[3u * i + 1u] = 1.0;
			nrm_d[3u * i + 2u] = 0.0;
		}
	}

	/* Split UV wrap seam duplicates where triangle v_param span > 0.5 */
	for (i = 0u; i < total_v; i++)
		seam_map[i] = UINT32_MAX;
	for (f = 0u; f < nf; f++)
	{
		uint32_t a = faces[3u * f + 0u];
		uint32_t b = faces[3u * f + 1u];
		uint32_t c = faces[3u * f + 2u];
		double va = v_param[a], vb = v_param[b], vc = v_param[c];
		double vmin = va, vmax = va;
		if (vb < vmin) vmin = vb; if (vb > vmax) vmax = vb;
		if (vc < vmin) vmin = vc; if (vc > vmax) vmax = vc;
		if (vmax - vmin > 0.5)
		{
			int k;
			for (k = 0; k < 3; k++)
			{
				uint32_t vi = faces[3u * f + (uint32_t)k];
				if (v_param[vi] < 0.5)
				{
					if (seam_map[vi] == UINT32_MAX)
						seam_map[vi] = total_v + extra_v++;
					faces[3u * f + (uint32_t)k] = seam_map[vi];
				}
			}
		}
	}

	{
		uint32_t nv = total_v + extra_v;
		pos = (float *)malloc((size_t)nv * 3u * sizeof(float));
		nrm = (float *)malloc((size_t)nv * 3u * sizeof(float));
		uv = (float *)malloc((size_t)nv * 2u * sizeof(float));
		buv = (float *)malloc((size_t)nv * 2u * sizeof(float));
		if (!pos || !nrm || !uv || !buv)
			goto done;

		for (i = 0u; i < total_v; i++)
		{
			double u512[2] = { u512_base[i], 366.0 + 78.0 * v_param[i] };
			float btmp[2];
			pos[3u * i + 0u] = (float)(pos_mm[3u * i + 0u] * 0.001);
			pos[3u * i + 1u] = (float)(pos_mm[3u * i + 1u] * 0.001);
			pos[3u * i + 2u] = (float)(pos_mm[3u * i + 2u] * 0.001);
			nrm[3u * i + 0u] = (float)nrm_d[3u * i + 0u];
			nrm[3u * i + 1u] = (float)nrm_d[3u * i + 1u];
			nrm[3u * i + 2u] = (float)nrm_d[3u * i + 2u];
			uv[2u * i + 0u] = (float)(u512[0] / 512.0);
			uv[2u * i + 1u] = (float)(u512[1] / 512.0);
			rts_encode_clamped_bake_uv(32u, u512, btmp, io_max_rt_err);
			buv[2u * i + 0u] = btmp[0];
			buv[2u * i + 1u] = btmp[1];

			if (seam_map[i] != UINT32_MAX)
			{
				uint32_t di = seam_map[i];
				double u512_s[2] = { u512_base[i], 366.0 + 78.0 * (v_param[i] + 1.0) };
				pos[3u * di + 0u] = pos[3u * i + 0u];
				pos[3u * di + 1u] = pos[3u * i + 1u];
				pos[3u * di + 2u] = pos[3u * i + 2u];
				nrm[3u * di + 0u] = nrm[3u * i + 0u];
				nrm[3u * di + 1u] = nrm[3u * i + 1u];
				nrm[3u * di + 2u] = nrm[3u * i + 2u];
				uv[2u * di + 0u] = (float)(u512_s[0] / 512.0);
				uv[2u * di + 1u] = (float)(u512_s[1] / 512.0);
				rts_encode_clamped_bake_uv(32u, u512_s, btmp, io_max_rt_err);
				buv[2u * di + 0u] = btmp[0];
				buv[2u * di + 1u] = btmp[1];
			}
		}

		if (!rts_append_authored_part(out_mesh, meta, emit_correspondence,
			0u, 0u, 32u, 0, RT_SNIPER_R9_FEAT_SCOPE_SHELL,
			mat_id, wmode, pos, nrm, uv, buv, faces, nv, nf))
			goto done;
		if (out_tris != NULL)
			*out_tris += nf;
		ok = 1;
	}

done:
	free(off);
	free(pos_mm);
	free(ang_arr);
	free(v_param);
	free(u512_base);
	free(nrm_d);
	free(faces);
	free(seam_map);
	free(pos);
	free(nrm);
	free(uv);
	free(buv);
	return ok;
}

/* R9 rear plate in the original 512 chart. Sweep the glass seats along
 * their own contours. A single set of concentric hull rings undersamples
 * the narrow turned lips and cuts diagonally across the corners.
 * Apertures in order are dial, waveform, IR, then four drive sockets. */
static const unsigned rts_seat_counts[7] = { 56, 112, 58, 22, 22, 22, 22 };

static void rts_seat_center(unsigned part, double *x, double *y)
{
	*x = part == 0 ? 340.6 : part == 1 ? 378.1 : part == 2 ? 420.45 : 340.45 + 18.68 * (part - 3);
	*y = part == 0 ? 483.6 : part == 1 ? 483.5 : part == 2 ? 483.1 : 502.;
}

/* d is signed distance from the seal or radius for the screw. Round the
 * two lower IR corners independently of its semicircular upper window. */
static void rts_seat_point(unsigned part, unsigned i, double d, double *x, double *y)
{
	int k;
	rts_seat_center(part, x, y);
	if (part == 0 || part >= 3)
	{
		double a = (2. * M_PI / rts_seat_counts[part]) * i;
		double r = part == 0 ? 7.96 + d : d;
		*x += r * cos(a);
		*y += r * sin(a);
		return;
	}
	for (k = 0; k < 4; k++)
	{
		const int bottom = k < 2;
		const double sx = k == 0 || k == 3 ? 1. : -1.;
		const double sy = bottom ? 1. : -1.;
		const double w = (part == 1 ? 25.62 : 7.85) + d;
		const double h = (part == 1 ? 7.78 : 7.72) + d;
		const double rb = fmax(.16, (part == 1 ? 1.55 : .52) + d);
		const double rt = part == 1 ? rb : 7.70 + d;
		const double r = bottom ? rb : rt;
		const unsigned arc = part == 1 ? 6 : bottom ? 5 : 11;
		const unsigned line = part == 1 ? (k % 2 ? 13 : 31) : (k % 2 ? 7 : bottom ? 10 : 2);
		if (i < arc)
		{
			double a = (k + (double)i / arc) * (.5 * M_PI);
			*x += sx * (w - r) + r * cos(a);
			*y += sy * (h - r) + r * sin(a);
			return;
		}
		i -= arc;
		if (i < line)
		{
			double t = (double)i / line;
			*x += sx * (k % 2 ? w : (w - r) * (1. - 2. * t));
			*y += sy * (k % 2 ? h - r - t * (2. * h - rb - rt) : h);
			return;
		}
		i -= line;
	}
}

/* Flat web between rim 0..95 and the seven row-zero contours.
 * Fixed clockwise triangulation in chart space, shared by both LODs.
 * Delaunay on the rim + outer loops, discarding aperture interiors. */
static const uint16_t rts_lands[][3] = {
	{9,8,116}, {68,67,319}, {68,320,69}, {68,319,320}, {76,75,267},
	{76,267,77}, {12,11,118}, {14,120,15}, {225,41,40}, {0,331,1},
	{7,335,8}, {66,318,67}, {67,318,319}, {78,77,268}, {77,267,268},
	{78,268,79}, {80,79,268}, {74,266,75}, {75,266,267}, {74,73,266},
	{18,124,19}, {16,122,17}, {14,119,120}, {14,13,119}, {12,118,119},
	{12,119,13}, {91,376,92}, {91,375,376}, {92,376,377}, {39,220,40},
	{148,206,207}, {6,5,334}, {6,334,7}, {7,334,335}, {66,65,316},
	{80,269,81}, {80,268,269}, {82,81,269}, {82,269,83}, {72,265,73},
	{73,265,266}, {72,71,265}, {275,276,85}, {275,85,274}, {311,58,57},
	{64,63,314}, {39,38,215}, {37,36,138}, {9,116,117}, {9,117,10},
	{11,117,118}, {11,10,117}, {18,123,124}, {18,17,123}, {17,122,123},
	{16,15,121}, {16,121,122}, {120,121,15}, {92,377,344}, {39,218,219},
	{39,219,220}, {42,234,43}, {45,44,244}, {366,89,399}, {378,379,179},
	{378,179,180}, {181,364,180}, {225,226,41}, {41,226,227}, {4,333,5},
	{5,333,334}, {4,3,333}, {116,8,115}, {8,335,115}, {338,110,111},
	{338,111,337}, {66,317,318}, {66,316,317}, {64,315,65}, {65,315,316},
	{64,314,315}, {84,83,270}, {83,269,270}, {84,270,271}, {70,264,71},
	{71,264,265}, {70,69,264}, {47,46,300}, {46,299,300}, {47,300,301},
	{297,298,46}, {46,298,299}, {55,309,310}, {311,57,310}, {47,305,48},
	{278,85,277}, {85,276,277}, {87,86,409}, {278,86,85}, {311,59,58},
	{314,62,313}, {314,63,62}, {61,313,62}, {39,217,218}, {37,138,139},
	{34,135,35}, {211,143,144}, {211,212,143}, {38,214,215}, {338,339,110},
	{341,107,340}, {92,344,345}, {378,180,365}, {364,365,180}, {181,182,364},
	{355,322,94}, {0,95,327}, {95,326,327}, {40,220,221}, {40,221,222},
	{44,43,239}, {297,46,248}, {91,374,375}, {91,373,374}, {91,371,372},
	{91,372,373}, {91,90,371}, {177,178,379}, {179,379,178}, {40,222,223},
	{385,386,170}, {2,332,3}, {3,332,333}, {2,1,332}, {1,331,332},
	{113,336,337}, {113,337,112}, {337,111,112}, {84,273,85}, {85,273,274},
	{69,320,321}, {69,321,264}, {55,54,309}, {309,54,53}, {55,310,56},
	{57,56,310}, {48,307,49}, {278,279,86}, {311,312,59}, {60,59,312},
	{61,312,313}, {61,60,312}, {39,215,216}, {39,216,217}, {37,140,141},
	{37,139,140}, {36,35,136}, {35,135,136}, {208,147,207}, {208,146,147},
	{148,207,147}, {211,144,210}, {38,142,212}, {212,142,143}, {37,142,38},
	{37,141,142}, {38,212,213}, {38,213,214}, {340,109,339}, {110,339,109},
	{342,106,341}, {341,106,107}, {347,92,346}, {92,345,346}, {92,348,93},
	{347,348,92}, {95,94,323}, {94,322,323}, {195,196,101}, {45,247,46},
	{46,247,248}, {177,379,380}, {225,40,224}, {40,223,224}, {168,386,387},
	{42,233,234}, {385,170,171}, {385,171,384}, {172,384,171}, {168,169,386},
	{386,169,170}, {113,114,336}, {335,336,114}, {335,114,115}, {84,271,272},
	{84,272,273}, {47,304,305}, {47,303,304}, {48,305,306}, {48,306,307},
	{51,308,52}, {309,53,308}, {53,52,308}, {49,307,50}, {307,308,50},
	{51,50,308}, {406,159,160}, {281,86,280}, {86,279,280}, {406,160,405},
	{36,137,138}, {36,136,137}, {27,131,28}, {31,30,133}, {27,26,130},
	{27,130,131}, {25,130,26}, {208,209,146}, {340,107,108}, {340,108,109},
	{342,343,191}, {356,191,343}, {183,362,363}, {183,363,182}, {364,182,363},
	{190,191,357}, {356,357,191}, {360,361,186}, {95,323,324}, {0,330,331},
	{0,329,330}, {0,327,328}, {0,328,329}, {197,100,196}, {196,100,101},
	{195,102,194}, {195,101,102}, {43,238,239}, {43,237,238}, {234,235,43},
	{44,239,240}, {44,240,241}, {44,241,242}, {403,404,163}, {403,163,164},
	{45,244,245}, {47,301,302}, {47,302,303}, {371,90,370}, {89,367,90},
	{90,367,368}, {366,367,89}, {89,88,395}, {89,395,396}, {89,396,397},
	{381,176,380}, {177,380,176}, {383,174,382}, {383,173,174}, {383,384,173},
	{172,173,384}, {42,41,229}, {168,387,400}, {42,231,232}, {42,232,233},
	{406,407,159}, {281,156,86}, {409,86,156}, {31,133,32}, {34,134,135},
	{34,33,134}, {33,32,134}, {133,134,32}, {29,28,132}, {131,132,28},
	{29,132,30}, {30,132,133}, {25,24,129}, {25,129,130}, {146,209,145},
	{210,145,209}, {144,145,210}, {342,105,106}, {342,191,105}, {358,359,188},
	{358,188,189}, {358,189,357}, {190,357,189}, {199,98,198}, {186,361,185},
	{362,185,361}, {94,352,353}, {95,325,326}, {95,324,325}, {148,149,205},
	{148,205,206}, {204,205,149}, {201,96,97}, {98,200,97}, {199,200,98},
	{201,97,200}, {151,203,150}, {204,149,150}, {204,150,203}, {193,194,103},
	{194,102,103}, {104,193,103}, {43,236,237}, {43,235,236}, {44,243,244},
	{44,242,243}, {401,165,166}, {401,402,165}, {164,165,402}, {403,164,402},
	{160,161,405}, {45,246,247}, {45,245,246}, {90,368,369}, {90,369,370},
	{399,89,398}, {89,397,398}, {381,175,176}, {381,382,175}, {174,175,382},
	{42,230,231}, {42,229,230}, {408,158,407}, {159,407,158}, {23,128,24},
	{24,128,129}, {104,105,192}, {191,192,105}, {104,192,193}, {360,187,359},
	{360,186,187}, {188,359,187}, {98,99,198}, {197,99,100}, {197,198,99},
	{183,184,362}, {362,184,185}, {93,348,349}, {93,349,350}, {93,350,351},
	{94,93,351}, {94,351,352}, {355,94,354}, {94,353,354}, {151,96,202},
	{151,202,203}, {201,202,96}, {401,167,400}, {401,166,167}, {168,400,167},
	{404,162,163}, {404,405,162}, {405,161,162}, {297,248,249}, {41,227,228},
	{41,228,229}, {408,157,158}, {409,157,408}, {409,156,157}, {285,286,263},
	{23,22,127}, {23,127,128}, {297,249,296}, {250,296,249}, {250,295,296},
	{88,394,395}, {88,393,394}, {88,392,393}, {87,392,88}, {87,391,392},
	{87,409,388}, {87,388,389}, {87,390,391}, {87,389,390}, {259,289,290},
	{287,288,261}, {21,126,22}, {22,126,127}, {294,251,252}, {294,295,251},
	{250,251,295}, {294,253,293}, {294,252,253}, {254,293,253}, {291,256,257},
	{291,292,256}, {254,292,293}, {288,260,261}, {259,260,289}, {289,260,288},
	{287,262,286}, {287,261,262}, {286,262,263}, {124,125,19}, {19,125,20},
	{21,20,125}, {21,125,126}, {291,258,290}, {291,257,258}, {259,290,258},
	{254,255,292}, {256,292,255}, {283,154,282}, {281,155,156}, {281,282,155},
	{154,155,282}, {285,152,284}, {285,263,152}, {284,153,283}, {284,152,153},
	{283,153,154}, {378,365,377}, {377,365,344}, {355,356,343}, {355,343,322},
	{366,400,387}, {366,399,400},
};

static int rts_build_rear_faceplate(
	int quality,
	uint16_t mat_id,
	int wmode,
	struct rt_refine_mesh *out_mesh,
	struct rt_recipe_surface_meta *meta,
	int emit_correspondence,
	uint32_t *out_tris,
	double *io_max_rt_err)
{
	static const double window_near[] = { 1.90, 1.72, 1.51, 1.24, 1.04, .84, .62, .39, .11, -.22, -.61, -1.20, -4.2 };
	static const double window_mid[] = { 1.90, .85, .15, -.68, -3.8 };
	static const double wave_mid[] = { 1.90, 1.50, .85, .42, -.10, -.68, -3.8 };
	static const double screw_near[] = { 3.86, 3.61, 3.31, 3.10, 2.88, 2.57, 2.24, 1.91, 1.27, .98, .67 };
	static const double screw_mid[] = { 3.86, 3.10, 2.16, .85 };
	const int close_lod = quality == RT_RECIPE_QUALITY_NEAR;
	const uint32_t nv = close_lod ? 4009u : 1809u;
	const uint32_t nt = 2u * nv - 96u - 2u;
	double rim[96 * 3];
	uint32_t edges[7];
	uint32_t vi = 0, ti = 0, i, p, row;
	float *pos = (float *)malloc(nv * 3 * sizeof(float));
	float *nrm = (float *)malloc(nv * 3 * sizeof(float));
	float *uv = (float *)malloc(nv * 2 * sizeof(float));
	float *buv = (float *)malloc(nv * 2 * sizeof(float));
	uint32_t *tris = (uint32_t *)malloc(nt * 3 * sizeof(uint32_t));
	int ok = 0;

	if (!pos || !nrm || !uv || !buv || !tris)
		goto done;
	rts_build_scope_rounded_ring(19.352, 18.78, 6.56, 5.15, 36, 12, rim);
	for (i = 0; i < 96; i++, vi++)
	{
		double y = rim[3*i+1], z = rim[3*i+2];
		double xy[2] = { (104.6-y)/.30436, (213.25-z)/.30353 };
		pos[3*i] = (float)(19.352 * .001);
		pos[3*i+1] = (float)(y * .001);
		pos[3*i+2] = (float)(z * .001);
		nrm[3*i] = -1.f;
		nrm[3*i+1] = nrm[3*i+2] = 0.f;
		uv[2*i] = (float)(xy[0]/512.);
		uv[2*i+1] = (float)(xy[1]/512.);
		rts_encode_clamped_bake_uv(33u, xy, buv + 2*i, io_max_rt_err);
	}
	/* Shared land and outermost loops first, then concentric quads.
	 * Resolve all normals from the same profile as the actual relief. */
	for (row = 0; row <= (close_lod ? 13u : 7u); row++)
	{
		for (p = 0; p < 7; p++)
		{
			const double *levels = p >= 3 ? (close_lod ? screw_near : screw_mid)
				: close_lod ? window_near : p == 1 ? wave_mid : window_mid;
			const uint32_t rows = p >= 3 ? (close_lod ? 11u : 4u)
				: close_lod ? 13u : p == 1 ? 7u : 5u;
			const uint32_t count = rts_seat_counts[p], start = vi;
			const uint32_t nodes = row == rows ? 1u : count;
			if (row > rows) continue;
			if (vi + nodes > nv) goto done;
			for (i = 0; i < nodes; i++, vi++)
			{
				double xy[2], x, y, slope[3];
				const double e = .125;
				if (row == rows)
					rts_seat_center(p, &x, &y);
				else
					rts_seat_point(p, i, levels[row], &x, &y);
				xy[0] = x;
				xy[1] = y;
				pos[3*vi] = (float)((19.352 + (row ? rts_faceplate_height(x,y) : 0.)) * .001);
				pos[3*vi+1] = (float)((104.6 - .30436*x) * .001);
				pos[3*vi+2] = (float)((213.25 - .30353*y) * .001);
				slope[0] = -1.;
				slope[1] = row ? (rts_faceplate_height(x-e,y) - rts_faceplate_height(x+e,y)) / (2.*e*.30436) : 0.;
				slope[2] = row ? (rts_faceplate_height(x,y-e) - rts_faceplate_height(x,y+e)) / (2.*e*.30353) : 0.;
				rts_unit3(slope);
				nrm[3*vi] = (float)slope[0];
				nrm[3*vi+1] = (float)slope[1];
				nrm[3*vi+2] = (float)slope[2];
				uv[2*vi] = (float)(x / 512.);
				uv[2*vi+1] = (float)(y / 512.);
				rts_encode_clamped_bake_uv(33u, xy, buv + 2*vi, io_max_rt_err);
			}
			if (row)
			{
				if (ti + count * (row == rows ? 1u : 2u) > nt) goto done;
				for (i = 0; i < count; i++)
				{
					uint32_t j = (i+1) % count;
					uint32_t a = edges[p]+i, b = edges[p]+j;
					uint32_t c = row == rows ? start : start+i;
					tris[3*ti] = a;
					tris[3*ti+1] = c;
					tris[3*ti+2] = b;
					ti++;
					if (row != rows)
					{
						tris[3*ti] = b;
						tris[3*ti+1] = c;
						tris[3*ti+2] = start+j;
						ti++;
					}
				}
			}
			edges[p] = start;
		}
	}
	if (vi != nv || ti + sizeof(rts_lands)/sizeof(rts_lands[0]) != nt) goto done;
	for (i = 0; ti < nt; ti++, i++)
	{
		tris[3*ti] = rts_lands[i][0];
		tris[3*ti+1] = rts_lands[i][1];
		tris[3*ti+2] = rts_lands[i][2];
	}

	if (!rts_append_authored_part(out_mesh, meta, emit_correspondence,
		0u, 0u, 33u, 0, RT_SNIPER_R9_FEAT_REAR_FACEPLATE,
		mat_id, wmode, pos, nrm, uv, buv, tris, vi, ti))
		goto done;
	if (out_tris != NULL)
		*out_tris += ti;
	ok = 1;

done:
	free(pos);
	free(nrm);
	free(uv);
	free(buv);
	free(tris);
	return ok;
}

/* Exact r7/build.py 16-flute machined closed-lathe wheel for batch 2 (frame ophandle, zone 34). */
static int rts_build_machined_wheel(
	int quality,
	uint16_t mat_id,
	int wmode,
	struct rt_refine_mesh *out_mesh,
	struct rt_recipe_surface_meta *meta,
	int emit_correspondence,
	uint32_t *out_tris,
	double *io_max_rt_err)
{
	static const double rows[18][3] = {
		{  7.400, 1.680, 0.0 }, {  7.470, 1.820, 0.0 }, { 12.550, 2.270, 0.0 },
		{ 12.720, 2.310, 0.0 }, { 13.620, 2.890, 0.0 }, { 13.780, 2.943, 0.0 },
		{ 14.050, 2.949, 0.2 }, { 14.400, 2.952, 1.0 }, { 18.310, 2.952, 1.0 },
		{ 18.620, 2.948, 0.2 }, { 18.760, 2.936, 0.0 }, { 18.890, 2.860, 0.0 },
		{ 18.936, 2.780, 0.0 }, { 18.936, 2.190, 0.0 }, { 18.860, 2.080, 0.0 },
		{ 18.720, 2.040, 0.0 }, { 14.140, 1.310, 0.0 }, { 13.995, 1.230, 0.0 }
	};
	const uint32_t nrows = 18u;
	const uint32_t L = (quality == RT_RECIPE_QUALITY_NEAR) ? 96u : 64u;
	uint32_t base_nv = nrows * L + 2u;
	uint32_t nv = base_nv + nrows; /* +nrows seam duplicates */
	uint32_t nt = (nrows - 1u) * L * 2u + 2u * L;
	double *q_mm = NULL, *a_uv = NULL, *nrm_d = NULL;
	uint32_t *tris = NULL;
	float *pos = NULL, *nrm = NULL, *uv = NULL, *buv = NULL;
	uint32_t r, i, ti = 0u;
	int ok = 0;

	q_mm = (double *)malloc((size_t)nv * 3u * sizeof(double));
	a_uv = (double *)malloc((size_t)nv * 2u * sizeof(double));
	nrm_d = (double *)calloc((size_t)base_nv * 3u, sizeof(double));
	tris = (uint32_t *)malloc((size_t)nt * 3u * sizeof(uint32_t));
	pos = (float *)malloc((size_t)nv * 3u * sizeof(float));
	nrm = (float *)malloc((size_t)nv * 3u * sizeof(float));
	uv = (float *)malloc((size_t)nv * 2u * sizeof(float));
	buv = (float *)malloc((size_t)nv * 2u * sizeof(float));
	if (!q_mm || !a_uv || !nrm_d || !tris || !pos || !nrm || !uv || !buv)
		goto done;

	for (r = 0u; r < nrows; r++)
	{
		for (i = 0u; i < L; i++)
		{
			uint32_t vi = r * L + i;
			double ang = (double)i * (2.0 * M_PI / (double)L);
			double tc = cos(16.0 * ang);
			double tooth = (tc > 0.0) ? (tc * tc) : 0.0;
			double rr = rows[r][1] - 0.215 * rows[r][2] * tooth;
			q_mm[3u * vi + 0u] = 34.58 + rr * cos(ang);
			q_mm[3u * vi + 1u] = rows[r][0];
			q_mm[3u * vi + 2u] = 42.307 + rr * sin(ang);
			a_uv[2u * vi + 0u] = 12.0 + 96.0 * (double)i / (double)L;
			a_uv[2u * vi + 1u] = 6.0 + 2.5 * (double)r;
		}
	}
	/* Two end cap centers */
	q_mm[3u * (nrows * L + 0u) + 0u] = 34.58;
	q_mm[3u * (nrows * L + 0u) + 1u] = rows[0][0];
	q_mm[3u * (nrows * L + 0u) + 2u] = 42.307;
	a_uv[2u * (nrows * L + 0u) + 0u] = 60.0;
	a_uv[2u * (nrows * L + 0u) + 1u] = 6.0;

	q_mm[3u * (nrows * L + 1u) + 0u] = 34.58;
	q_mm[3u * (nrows * L + 1u) + 1u] = rows[nrows - 1u][0];
	q_mm[3u * (nrows * L + 1u) + 2u] = 42.307;
	a_uv[2u * (nrows * L + 1u) + 0u] = 60.0;
	a_uv[2u * (nrows * L + 1u) + 1u] = 6.0 + 2.5 * (double)(nrows - 1u);

	for (r = 1u; r < nrows; r++)
	{
		for (i = 0u; i < L; i++)
		{
			uint32_t a = (r - 1u) * L + i;
			uint32_t b = (r - 1u) * L + ((i + 1u) % L);
			tris[3u * ti + 0u] = a; tris[3u * ti + 1u] = b; tris[3u * ti + 2u] = a + L; ti++;
			tris[3u * ti + 0u] = b; tris[3u * ti + 1u] = b + L; tris[3u * ti + 2u] = a + L; ti++;
		}
	}
	for (i = 0u; i < L; i++)
	{
		uint32_t a = i, b = (i + 1u) % L;
		tris[3u * ti + 0u] = a; tris[3u * ti + 1u] = nrows * L + 0u; tris[3u * ti + 2u] = b; ti++;
	}
	for (i = 0u; i < L; i++)
	{
		uint32_t a = (nrows - 1u) * L + i, b = (nrows - 1u) * L + ((i + 1u) % L);
		tris[3u * ti + 0u] = a; tris[3u * ti + 1u] = b; tris[3u * ti + 2u] = nrows * L + 1u; ti++;
	}

	/* Angle-weighted smooth normals (r7/build.py lines 65-72) */
	for (ti = 0u; ti < nt; ti++)
	{
		uint32_t idx3[3] = { tris[3u * ti + 0u], tris[3u * ti + 1u], tris[3u * ti + 2u] };
		const double *p0 = q_mm + 3u * idx3[0];
		const double *p1 = q_mm + 3u * idx3[1];
		const double *p2 = q_mm + 3u * idx3[2];
		double e1[3] = { p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2] };
		double e2[3] = { p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2] };
		double fn[3] = {
			e2[1] * e1[2] - e2[2] * e1[1],
			e2[2] * e1[0] - e2[0] * e1[2],
			e2[0] * e1[1] - e2[1] * e1[0]
		};
		int c;
		if (rts_unit3(fn) <= 1e-12) continue;
		for (c = 0; c < 3; c++)
		{
			const double *pc = q_mm + 3u * idx3[c];
			const double *pa = q_mm + 3u * idx3[(c + 1) % 3];
			const double *pb = q_mm + 3u * idx3[(c + 2) % 3];
			double qv[3] = { pa[0] - pc[0], pa[1] - pc[1], pa[2] - pc[2] };
			double rv[3] = { pb[0] - pc[0], pb[1] - pc[1], pb[2] - pc[2] };
			double ang = 1.0;
			if (rts_unit3(qv) > 1e-12 && rts_unit3(rv) > 1e-12)
				ang = acos(rts_clamp(qv[0] * rv[0] + qv[1] * rv[1] + qv[2] * rv[2], -1.0, 1.0));
			nrm_d[3u * idx3[c] + 0u] += fn[0] * ang;
			nrm_d[3u * idx3[c] + 1u] += fn[1] * ang;
			nrm_d[3u * idx3[c] + 2u] += fn[2] * ang;
		}
	}
	for (i = 0u; i < base_nv; i++)
		if (rts_unit3(nrm_d + 3u * i) <= 1e-12) { nrm_d[3u * i + 1u] = 1.0; }

	/* Seam duplicates for unwrapped fluting (r7/build.py lines 76-80) */
	for (r = 0u; r < nrows; r++)
	{
		uint32_t src = r * L;
		uint32_t dst = base_nv + r;
		q_mm[3u * dst + 0u] = q_mm[3u * src + 0u];
		q_mm[3u * dst + 1u] = q_mm[3u * src + 1u];
		q_mm[3u * dst + 2u] = q_mm[3u * src + 2u];
		a_uv[2u * dst + 0u] = a_uv[2u * src + 0u] + 96.0;
		a_uv[2u * dst + 1u] = a_uv[2u * src + 1u];
	}
	for (ti = 0u; ti < nt; ti++)
	{
		uint32_t a = tris[3u * ti + 0u], b = tris[3u * ti + 1u], c = tris[3u * ti + 2u];
		double ua = a_uv[2u * a], ub = a_uv[2u * b], uc = a_uv[2u * c];
		double umin = ua, umax = ua;
		if (ub < umin) umin = ub; if (ub > umax) umax = ub;
		if (uc < umin) umin = uc; if (uc > umax) umax = uc;
		if (umax - umin > 60.0)
		{
			int k;
			for (k = 0; k < 3; k++)
			{
				uint32_t vi = tris[3u * ti + (uint32_t)k];
				if (vi < nrows * L && (vi % L) == 0u)
					tris[3u * ti + (uint32_t)k] = base_nv + vi / L;
			}
		}
	}

	for (i = 0u; i < nv; i++)
	{
		uint32_t ni = (i < base_nv) ? i : ((i - base_nv) * L);
		float btmp[2];
		pos[3u * i + 0u] = (float)(q_mm[3u * i + 0u] * 0.001);
		pos[3u * i + 1u] = (float)(q_mm[3u * i + 1u] * 0.001);
		pos[3u * i + 2u] = (float)(q_mm[3u * i + 2u] * 0.001);
		nrm[3u * i + 0u] = (float)nrm_d[3u * ni + 0u];
		nrm[3u * i + 1u] = (float)nrm_d[3u * ni + 1u];
		nrm[3u * i + 2u] = (float)nrm_d[3u * ni + 2u];
		uv[2u * i + 0u] = (float)(a_uv[2u * i + 0u] / 512.0);
		uv[2u * i + 1u] = (float)(a_uv[2u * i + 1u] / 512.0);
		rts_encode_clamped_bake_uv(34u, a_uv + 2u * i, btmp, io_max_rt_err);
		buv[2u * i + 0u] = btmp[0];
		buv[2u * i + 1u] = btmp[1];
	}

	if (!rts_append_authored_part(out_mesh, meta, emit_correspondence,
		0u, 2u, 34u, 2, RT_SNIPER_R9_FEAT_MACHINED_WHEEL,
		mat_id, wmode, pos, nrm, uv, buv, tris, nv, nt))
		goto done;
	if (out_tris != NULL)
		*out_tris += nt;
	ok = 1;

done:
	free(q_mm); free(a_uv); free(nrm_d); free(tris);
	free(pos); free(nrm); free(uv); free(buv);
	return ok;
}

/* Exact r9/build.py::joint(side) rolled receiver-to-stock seals (both sides, batch 4, zone 35). */
static int rts_build_joint_seals(
	uint16_t mat_id,
	int wmode,
	struct rt_refine_mesh *out_mesh,
	struct rt_recipe_surface_meta *meta,
	int emit_correspondence,
	uint32_t *out_tris,
	double *io_max_rt_err)
{
	static const double prof[3][3] = {
		{ -61.60, 6.71, 24.25 },
		{ -63.13, 8.55, 36.45 },
		{ -67.16, 6.81, 43.09 }
	};
	static const double bands[13][2] = {
		{ -1.62, -0.400 }, { -1.57,  0.100 }, { -1.36,  0.350 }, { -1.17,  0.390 },
		{ -0.92,  0.390 }, { -0.68,  0.210 }, { -0.46,  0.095 }, {  0.38,  0.106 },
		{  0.62,  0.245 }, {  0.76,  0.359 }, {  0.98,  0.360 }, {  1.20,  0.162 },
		{  1.30, -0.450 }
	};
	const uint32_t rows = 30u;
	const uint32_t cols = 13u;
	const uint32_t nv = rows * cols;
	const uint32_t nt = (rows - 1u) * cols * 2u;
	int side_idx;

	for (side_idx = 0; side_idx < 2; side_idx++)
	{
		double side = (side_idx == 0) ? -1.0 : 1.0;
		double *p_mm = (double *)malloc((size_t)nv * 3u * sizeof(double));
		double *nrm_d = (double *)calloc((size_t)nv * 3u, sizeof(double));
		float *pos = (float *)malloc((size_t)nv * 3u * sizeof(float));
		float *nrm = (float *)malloc((size_t)nv * 3u * sizeof(float));
		float *uv = (float *)malloc((size_t)nv * 2u * sizeof(float));
		float *buv = (float *)malloc((size_t)nv * 2u * sizeof(float));
		uint32_t *tris = (uint32_t *)malloc((size_t)nt * 3u * sizeof(uint32_t));
		uint32_t r, c, ti = 0u, i;
		int ok_side;

		if (!p_mm || !nrm_d || !pos || !nrm || !uv || !buv || !tris)
		{
			free(p_mm); free(nrm_d); free(pos); free(nrm); free(uv); free(buv); free(tris);
			return 0;
		}
		for (r = 0u; r < rows; r++)
		{
			double t = (r < 17u) ? ((double)r / 16.0) : (1.03 + (2.0 - 1.03) * ((double)(r - 17u) / 12.0));
			double sp[3];
			int d;
			for (d = 0; d < 3; d++)
			{
				if (t <= 1.0) sp[d] = prof[0][d] + (prof[1][d] - prof[0][d]) * t;
				else sp[d] = prof[1][d] + (prof[2][d] - prof[1][d]) * (t - 1.0);
			}
			for (c = 0u; c < cols; c++)
			{
				uint32_t vi = r * cols + c;
				double py = sp[1] + bands[c][1] - ((r == 0u || r + 1u == rows) ? 0.57 : 0.0);
				double q0 = 0.75 + bands[c][0] * 0.14;
				double q1 = t * 0.45 + 0.05;
				double u512[2];
				float btmp[2];
				p_mm[3u * vi + 0u] = sp[0] + bands[c][0];
				p_mm[3u * vi + 1u] = py * side;
				p_mm[3u * vi + 2u] = sp[2];
				u512[0] = -((q0 * 0.96 + 0.02) + 0.0) * 128.0;
				u512[1] = (((q1 * 0.96 + 0.02) + 2.0) * 0.25 - 1.0) * 512.0;
				uv[2u * vi + 0u] = (float)q0;
				uv[2u * vi + 1u] = (float)q1;
				rts_encode_clamped_bake_uv(35u, u512, btmp, io_max_rt_err);
				buv[2u * vi + 0u] = btmp[0];
				buv[2u * vi + 1u] = btmp[1];
			}
		}
		for (r = 0u; r + 1u < rows; r++)
		{
			for (c = 0u; c < cols; c++)
			{
				uint32_t a = r * cols + c;
				uint32_t b = r * cols + ((c + 1u) % cols);
				if (side < 0.0)
				{
					tris[3u * ti + 0u] = a; tris[3u * ti + 1u] = b + cols; tris[3u * ti + 2u] = b; ti++;
					tris[3u * ti + 0u] = a; tris[3u * ti + 1u] = a + cols; tris[3u * ti + 2u] = b + cols; ti++;
				}
				else
				{
					tris[3u * ti + 0u] = a; tris[3u * ti + 1u] = b; tris[3u * ti + 2u] = b + cols; ti++;
					tris[3u * ti + 0u] = a; tris[3u * ti + 1u] = b + cols; tris[3u * ti + 2u] = a + cols; ti++;
				}
			}
		}
		for (ti = 0u; ti < nt; ti++)
		{
			uint32_t a = tris[3u * ti + 0u], b = tris[3u * ti + 1u], c2 = tris[3u * ti + 2u];
			double e1[3] = { p_mm[3u * b] - p_mm[3u * a], p_mm[3u * b + 1u] - p_mm[3u * a + 1u], p_mm[3u * b + 2u] - p_mm[3u * a + 2u] };
			double e2[3] = { p_mm[3u * c2] - p_mm[3u * a], p_mm[3u * c2 + 1u] - p_mm[3u * a + 1u], p_mm[3u * c2 + 2u] - p_mm[3u * a + 2u] };
			double fn[3] = { e2[1] * e1[2] - e2[2] * e1[1], e2[2] * e1[0] - e2[0] * e1[2], e2[0] * e1[1] - e2[1] * e1[0] };
			if (rts_unit3(fn) > 1e-12)
			{
				nrm_d[3u * a] += fn[0]; nrm_d[3u * a + 1u] += fn[1]; nrm_d[3u * a + 2u] += fn[2];
				nrm_d[3u * b] += fn[0]; nrm_d[3u * b + 1u] += fn[1]; nrm_d[3u * b + 2u] += fn[2];
				nrm_d[3u * c2] += fn[0]; nrm_d[3u * c2 + 1u] += fn[1]; nrm_d[3u * c2 + 2u] += fn[2];
			}
		}
		for (i = 0u; i < nv; i++)
		{
			if (rts_unit3(nrm_d + 3u * i) <= 1e-12) nrm_d[3u * i + 1u] = side;
			pos[3u * i + 0u] = (float)(p_mm[3u * i + 0u] * 0.001);
			pos[3u * i + 1u] = (float)(p_mm[3u * i + 1u] * 0.001);
			pos[3u * i + 2u] = (float)(p_mm[3u * i + 2u] * 0.001);
			nrm[3u * i + 0u] = (float)nrm_d[3u * i + 0u];
			nrm[3u * i + 1u] = (float)nrm_d[3u * i + 1u];
			nrm[3u * i + 2u] = (float)nrm_d[3u * i + 2u];
		}
		ok_side = rts_append_authored_part(out_mesh, meta, emit_correspondence,
			1u, 4u, 35u, 0, RT_SNIPER_R9_FEAT_JOINT_SEAL,
			mat_id, wmode, pos, nrm, uv, buv, tris, nv, nt);
		free(p_mm); free(nrm_d); free(pos); free(nrm); free(uv); free(buv); free(tris);
		if (!ok_side) return 0;
		if (out_tris != NULL)
			*out_tris += nt;
	}
	return 1;
}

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

/* Spatial + UV region classifier on retail part 0 (order-independent across node reassembly). */
enum
{
	RTS_REGION_KEEP       = 0,
	RTS_REGION_FACEPLATE  = 1,
	RTS_REGION_REAR_BEZEL = 2,
	RTS_REGION_TUBE       = 3
};

static uint8_t rts_classify_metal_face(const struct rt_recipe_retail_part *rp, uint32_t st)
{
	uint32_t i0 = rp->tris[3u * st + 0u];
	uint32_t i1 = rp->tris[3u * st + 1u];
	uint32_t i2 = rp->tris[3u * st + 2u];
	double xmin = 1e9, xmax = -1e9, zmin = 1e9, zmax = -1e9;
	double umin = 1e9, umax = -1e9, vmin = 1e9, vmax = -1e9;
	uint32_t idx[3] = { i0, i1, i2 };
	int c;

	if ((int16_t)rp->nodes2[2u * i0] != 0)
		return RTS_REGION_KEEP;

	for (c = 0; c < 3; c++)
	{
		double px = (double)rp->pos[3u * idx[c] + 0u] * 1000.0;
		double pz = (double)rp->pos[3u * idx[c] + 2u] * 1000.0;
		double pu = (double)rp->uv[2u * idx[c] + 0u] * 512.0;
		double pv = (double)rp->uv[2u * idx[c] + 1u] * 512.0;
		if (px < xmin) xmin = px; if (px > xmax) xmax = px;
		if (pz < zmin) zmin = pz; if (pz > zmax) zmax = pz;
		if (pu < umin) umin = pu; if (pu > umax) umax = pu;
		if (pv < vmin) vmin = pv; if (pv > vmax) vmax = pv;
	}
	if (xmax < 20.5 && xmin > 18.5 && vmin > 460.0)
		return RTS_REGION_FACEPLATE;
	if (xmin > 18.0 && xmax < 32.0 && zmin > 55.0 && zmax < 77.0)
		return RTS_REGION_REAR_BEZEL;
	if (xmin > 60.0 && xmax < 127.0 && umin > 315.0 && umax < 445.0 && vmin > 352.0 && vmax < 460.0)
		return RTS_REGION_TUBE;
	return RTS_REGION_KEEP;
}

/* Convex-edge beveling (exact round_mesh.py parameters) + div lattice subdivision +
 * curve.py scope rounding + r3/finish.py normal alignment + r7/build.py loop rounding. */
struct rts_bevel_edge
{
	uint32_t w0, w1;
	uint32_t face;
	uint8_t  edge;
	uint32_t va, vb, vc;
};

static int rts_cmp_bevel_edge(const void *pa, const void *pb)
{
	const struct rts_bevel_edge *ea = (const struct rts_bevel_edge *)pa;
	const struct rts_bevel_edge *eb = (const struct rts_bevel_edge *)pb;
	if (ea->w0 != eb->w0) return (ea->w0 < eb->w0) ? -1 : 1;
	if (ea->w1 != eb->w1) return (ea->w1 < eb->w1) ? -1 : 1;
	return 0;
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
	uint8_t *metal_region = NULL;
	uint8_t *rear_mask = NULL;
	uint8_t *tube_mask = NULL;
	uint32_t n_face_src = 0u, n_rear_src = 0u, n_tube_src = 0u;
	int use_authored_scope = 0;
	double corner_strength_used = 0.0;
	struct rt_recipe_surface_meta local_meta;
	struct rt_recipe_surface_meta *meta;
	uint32_t bi, st;
	double max_rt_err = 0.0;
	uint32_t scope_tris = 0u, face_tris = 0u, wheel_tris = 0u, joint_tris = 0u;
	const uint32_t win_t = 27u * 80u * 2u + 80u;
	int wmode = (in->winding_mode == RT_REFINE_WINDING_CW)
		? RT_REFINE_WINDING_CW : RT_REFINE_WINDING_CCW;
	double lat_w[28][3];
	uint32_t row_off[8];
	uint32_t y, x, li = 0u;

	rt_recipe_surface_meta_init(&local_meta);
	meta = (out_meta != NULL) ? out_meta : &local_meta;

	if (in->retail_part0.pos == NULL || in->retail_part0.uv == NULL ||
	    in->retail_part0.tris == NULL || in->retail_part0.nodes2 == NULL ||
	    in->retail_part2.pos == NULL || in->retail_part2.uv == NULL ||
	    in->retail_part2.tris == NULL || in->retail_part2.nodes2 == NULL)
		return 0;

	/* Precompute normalized round_mesh.py barycentric lattice (q^2.40) */
	for (y = 0u; y <= div; y++)
	{
		row_off[y] = li;
		for (x = 0u; x <= div - y; x++)
		{
			uint32_t z = div - x - y;
			double qz = pow((double)z, 2.40);
			double qx = pow((double)x, 2.40);
			double qy = pow((double)y, 2.40);
			double qs = qz + qx + qy;
			lat_w[li][0] = qz / qs;
			lat_w[li][1] = qx / qs;
			lat_w[li][2] = qy / qs;
			li++;
		}
	}

	/* Classify retail part 0 faces into kept body vs authored faceplate / rear bezel / barrel */
	metal_region = (uint8_t *)calloc((size_t)in->retail_part0.tcount, 1u);
	rear_mask = (uint8_t *)calloc((size_t)in->retail_part0.tcount, 1u);
	tube_mask = (uint8_t *)calloc((size_t)in->retail_part0.tcount, 1u);
	if (!metal_region || !rear_mask || !tube_mask)
	{
		free(metal_region); free(rear_mask); free(tube_mask);
		return 0;
	}
	for (st = 0u; st < in->retail_part0.tcount; st++)
	{
		uint8_t reg = rts_classify_metal_face(&in->retail_part0, st);
		metal_region[st] = reg;
		if (reg == RTS_REGION_FACEPLATE) n_face_src++;
		else if (reg == RTS_REGION_REAR_BEZEL) { n_rear_src++; rear_mask[st] = 1u; }
		else if (reg == RTS_REGION_TUBE) { n_tube_src++; tube_mask[st] = 1u; }
	}
	/* Require exact stock scope/faceplate/barrel region counts before replacing */
	if (n_face_src == 12u && n_rear_src == 58u && n_tube_src == 48u)
		use_authored_scope = 1;

	/* Reserve generous initial capacity for out_mesh and meta */
	if (!rt_refine_mesh_reserve(out_mesh, 65536u, 70000u))
	{
		free(metal_region); free(rear_mask); free(tube_mask);
		return 0;
	}

	for (bi = 0u; bi < RT_RECIPE_SNIPER_R9_BATCH_COUNT; bi++)
	{
		uint16_t pk = k_sniper_r9_batches[bi].part_id;
		int16_t nd = k_sniper_r9_batches[bi].rigid_node;
		const struct rt_recipe_retail_part *rp = (pk == 0u) ? &in->retail_part0 : &in->retail_part2;
		uint16_t mat_id = rp->material_id ? rp->material_id : (uint16_t)(10u + pk);
		uint32_t v0 = out_mesh->vcount;
		uint32_t t0 = out_mesh->tcount;

		/* Batch 2 (metal, frame ophandle): replace stock 86-tri wheel with authored 16-flute lathe */
		if (bi == 2u && use_authored_scope)
		{
			if (!rts_build_machined_wheel(quality, mat_id, wmode, out_mesh, meta,
				in->emit_correspondence, &wheel_tris, &max_rt_err))
				goto fail;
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
			continue;
		}

		/* Count kept source triangles in this batch */
		uint32_t nt_src = 0u;
		uint32_t *src_faces = (uint32_t *)malloc((size_t)rp->tcount * sizeof(uint32_t));
		if (!src_faces) goto fail;
		for (st = 0u; st < rp->tcount; st++)
		{
			uint32_t i0 = rp->tris[3u * st];
			if ((int16_t)rp->nodes2[2u * i0] != nd)
				continue;
			if (pk == 0u && use_authored_scope && metal_region[st] != RTS_REGION_KEEP)
				continue;
			src_faces[nt_src++] = st;
		}

		if (nt_src > 0u)
		{
			uint32_t nv = nt_src * v_per_tri;
			uint32_t nt = nt_src * t_per_tri;
			uint32_t *wkey = (uint32_t *)malloc((size_t)rp->vcount * sizeof(uint32_t));
			int64_t *wq = (int64_t *)malloc((size_t)rp->vcount * 3u * sizeof(int64_t));
			double *fn_src = (double *)malloc((size_t)nt_src * 3u * sizeof(double));
			struct rts_bevel_edge *bedges = (struct rts_bevel_edge *)malloc((size_t)nt_src * 3u * sizeof(*bedges));
			uint8_t *has_bevel = (uint8_t *)calloc((size_t)nt_src * 3u, 1u);
			double *bev_shift = (double *)calloc((size_t)nt_src * 3u * 3u, sizeof(double));
			double *bev_mid = (double *)calloc((size_t)nt_src * 3u * 3u, sizeof(double));
			double *v_shift_sum = NULL, *v_mid_sum = NULL;
			uint32_t *v_bev_cnt = NULL;
			double *base_xyz = (double *)malloc((size_t)nv * 3u * sizeof(double));
			double *cur_xyz = (double *)malloc((size_t)nv * 3u * sizeof(double));
			double *cur_nrm = (double *)malloc((size_t)nv * 3u * sizeof(double));
			float *pos = (float *)malloc((size_t)nv * 3u * sizeof(float));
			float *nrm = (float *)malloc((size_t)nv * 3u * sizeof(float));
			float *uv = (float *)malloc((size_t)nv * 2u * sizeof(float));
			float *buv = (float *)malloc((size_t)nv * 2u * sizeof(float));
			uint32_t *tris = (uint32_t *)malloc((size_t)nt * 3u * sizeof(uint32_t));
			uint16_t *t_zones = (uint16_t *)malloc((size_t)nt * sizeof(uint16_t));
			uint32_t *t_src = in->emit_correspondence ? (uint32_t *)malloc((size_t)nt * sizeof(uint32_t)) : NULL;
			float *t_cuv = in->emit_correspondence ? (float *)malloc((size_t)nt * 6u * sizeof(float)) : NULL;
			uint32_t nw = 0u, fi, k, vi = 0u, ti = 0u, ec = 0u;
			int batch_ok = 0;

			if (!wkey || !wq || !fn_src || !bedges || !has_bevel || !bev_shift || !bev_mid ||
			    !base_xyz || !cur_xyz || !cur_nrm || !pos || !nrm || !uv || !buv || !tris || !t_zones ||
			    (in->emit_correspondence && (!t_src || !t_cuv)))
				goto batch_cleanup;

			/* 1. Weld retail vertices by rounded 1e-6 WU position for convex edge detection */
			for (k = 0u; k < rp->vcount; k++)
				wkey[k] = UINT32_MAX;
			for (fi = 0u; fi < nt_src; fi++)
			{
				uint32_t fidx = src_faces[fi];
				uint32_t idx[3] = {
					rp->tris[3u * fidx + 0u],
					rp->tris[3u * fidx + 1u],
					rp->tris[3u * fidx + 2u]
				};
				double e1[3], e2[3], fn[3];
				int c;
				for (c = 0; c < 3; c++)
				{
					e1[c] = (double)rp->pos[3u * idx[1] + c] - (double)rp->pos[3u * idx[0] + c];
					e2[c] = (double)rp->pos[3u * idx[2] + c] - (double)rp->pos[3u * idx[0] + c];
				}
				fn[0] = e2[1] * e1[2] - e2[2] * e1[1];
				fn[1] = e2[2] * e1[0] - e2[0] * e1[2];
				fn[2] = e2[0] * e1[1] - e2[1] * e1[0];
				if (rts_unit3(fn) <= 1e-12) { fn[0] = 0.0; fn[1] = 0.0; fn[2] = 1.0; }
				fn_src[3u * fi + 0u] = fn[0];
				fn_src[3u * fi + 1u] = fn[1];
				fn_src[3u * fi + 2u] = fn[2];

				for (c = 0; c < 3; c++)
				{
					uint32_t rv = idx[c];
					if (wkey[rv] == UINT32_MAX)
					{
						int64_t qx = llround((double)rp->pos[3u * rv + 0u] * 1e6);
						int64_t qy = llround((double)rp->pos[3u * rv + 1u] * 1e6);
						int64_t qz = llround((double)rp->pos[3u * rv + 2u] * 1e6);
						uint32_t found = UINT32_MAX;
						for (k = 0u; k < nw; k++)
						{
							if (wq[3u * k + 0u] == qx && wq[3u * k + 1u] == qy && wq[3u * k + 2u] == qz)
							{
								found = k;
								break;
							}
						}
						if (found == UINT32_MAX)
						{
							found = nw++;
							wq[3u * found + 0u] = qx;
							wq[3u * found + 1u] = qy;
							wq[3u * found + 2u] = qz;
						}
						wkey[rv] = found;
					}
				}
				for (c = 0; c < 3; c++)
				{
					uint32_t va = idx[c], vb = idx[(c + 1) % 3], vc = idx[(c + 2) % 3];
					uint32_t wa = wkey[va], wb = wkey[vb];
					if (wa == wb) continue;
					bedges[ec].w0 = (wa < wb) ? wa : wb;
					bedges[ec].w1 = (wa < wb) ? wb : wa;
					bedges[ec].face = fi;
					bedges[ec].edge = (uint8_t)c;
					bedges[ec].va = va;
					bedges[ec].vb = vb;
					bedges[ec].vc = vc;
					ec++;
				}
			}

			v_shift_sum = (double *)calloc((size_t)(nw + 1u) * 3u, sizeof(double));
			v_mid_sum = (double *)calloc((size_t)(nw + 1u) * 3u, sizeof(double));
			v_bev_cnt = (uint32_t *)calloc((size_t)(nw + 1u), sizeof(uint32_t));
			if (!v_shift_sum || !v_mid_sum || !v_bev_cnt)
				goto batch_cleanup;

			/* 2. Exact round_mesh.py convex 2-face edge bevel parameters */
			qsort(bedges, ec, sizeof(*bedges), rts_cmp_bevel_edge);
			for (k = 0u; k < ec; )
			{
				uint32_t run = 1u;
				while (k + run < ec && bedges[k + run].w0 == bedges[k].w0 && bedges[k + run].w1 == bedges[k].w1)
					run++;
				if (run == 2u)
				{
					const struct rts_bevel_edge *e0 = &bedges[k];
					const struct rts_bevel_edge *e1 = &bedges[k + 1u];
					const double *n0 = fn_src + 3u * e0->face;
					const double *n1 = fn_src + 3u * e1->face;
					double dot = n0[0] * n1[0] + n0[1] * n1[1] + n0[2] * n1[2];
					if (dot >= -0.49 && dot <= 0.974)
					{
						double pa[3] = { rp->pos[3u * e0->va], rp->pos[3u * e0->va + 1u], rp->pos[3u * e0->va + 2u] };
						double pb[3] = { rp->pos[3u * e0->vb], rp->pos[3u * e0->vb + 1u], rp->pos[3u * e0->vb + 2u] };
						double pc[3] = { rp->pos[3u * e0->vc], rp->pos[3u * e0->vc + 1u], rp->pos[3u * e0->vc + 2u] };
						double pcc[3] = { rp->pos[3u * e1->vc], rp->pos[3u * e1->vc + 1u], rp->pos[3u * e1->vc + 2u] };
						double opp_depth = n1[0] * (pc[0] - pa[0]) + n1[1] * (pc[1] - pa[1]) + n1[2] * (pc[2] - pa[2]);
						if (opp_depth < -1e-6)
						{
							double axis[3] = { pb[0] - pa[0], pb[1] - pa[1], pb[2] - pa[2] };
							double elen = rts_unit3(axis);
							double dc[3] = { pc[0] - pa[0], pc[1] - pa[1], pc[2] - pa[2] };
							double dcc[3] = { pcc[0] - pa[0], pcc[1] - pa[1], pcc[2] - pa[2] };
							double cr1[3] = { axis[1] * dc[2] - axis[2] * dc[1], axis[2] * dc[0] - axis[0] * dc[2], axis[0] * dc[1] - axis[1] * dc[0] };
							double cr2[3] = { axis[1] * dcc[2] - axis[2] * dcc[1], axis[2] * dcc[0] - axis[0] * dcc[2], axis[0] * dcc[1] - axis[1] * dcc[0] };
							double alt1 = sqrt(cr1[0] * cr1[0] + cr1[1] * cr1[1] + cr1[2] * cr1[2]);
							double alt2 = sqrt(cr2[0] * cr2[0] + cr2[1] * cr2[1] + cr2[2] * cr2[2]);
							double alt = (alt1 < alt2) ? alt1 : alt2;
							if (alt >= 0.00018 && elen > 1e-6)
							{
								double mid[3] = { n0[0] + n1[0], n0[1] + n1[1], n0[2] + n1[2] };
								if (rts_unit3(mid) > 1e-12)
								{
									double r = 0.00046;
									double setback, s_mag;
									uint32_t slot0 = e0->face * 3u + e0->edge;
									uint32_t slot1 = e1->face * 3u + e1->edge;
									if (0.17 * alt < r) r = 0.17 * alt;
									if (0.10 * elen < r) r = 0.10 * elen;
									setback = r * (1.0 / sqrt(0.5 * (1.0 + dot)) - 1.0);
									s_mag = (setback < 0.00024) ? setback : 0.00024;
									has_bevel[slot0] = 1u;
									has_bevel[slot1] = 1u;
									for (int d = 0; d < 3; d++)
									{
										double sh = -mid[d] * s_mag;
										bev_shift[3u * slot0 + d] = sh;
										bev_shift[3u * slot1 + d] = sh;
										bev_mid[3u * slot0 + d] = mid[d];
										bev_mid[3u * slot1 + d] = mid[d];
										v_shift_sum[3u * e0->w0 + d] += sh;
										v_shift_sum[3u * e0->w1 + d] += sh;
										v_mid_sum[3u * e0->w0 + d] += mid[d];
										v_mid_sum[3u * e0->w1 + d] += mid[d];
									}
									v_bev_cnt[e0->w0]++;
									v_bev_cnt[e0->w1]++;
								}
							}
						}
					}
				}
				k += run;
			}

			/* 3. Build subdivided barycentric lattice with edge beveling & corner blending */
			for (fi = 0u; fi < nt_src; fi++)
			{
				uint32_t fidx = src_faces[fi];
				uint32_t idx[3] = {
					rp->tris[3u * fidx + 0u],
					rp->tris[3u * fidx + 1u],
					rp->tris[3u * fidx + 2u]
				};
				double uv512_c[2];
				uint16_t zid;
				const struct rt_sniper_r9_atlas_zone *zinfo;
				uint32_t base_v = vi;
				uint32_t p_i;

				uv512_c[0] = ((double)rp->uv[2u * idx[0]] + (double)rp->uv[2u * idx[1]] + (double)rp->uv[2u * idx[2]]) * (512.0 / 3.0);
				uv512_c[1] = ((double)rp->uv[2u * idx[0] + 1u] + (double)rp->uv[2u * idx[1] + 1u] + (double)rp->uv[2u * idx[2] + 1u]) * (512.0 / 3.0);
				zid = rts_pick_zone_for_retail_face(pk, nd, uv512_c);
				zinfo = rt_recipe_sniper_r9_find_zone(zid);

				for (p_i = 0u; p_i < v_per_tri; p_i++)
				{
					double bz = lat_w[p_i][0], bx = lat_w[p_i][1], by = lat_w[p_i][2];
					double px = bz * rp->pos[3u * idx[0] + 0u] + bx * rp->pos[3u * idx[1] + 0u] + by * rp->pos[3u * idx[2] + 0u];
					double py = bz * rp->pos[3u * idx[0] + 1u] + bx * rp->pos[3u * idx[1] + 1u] + by * rp->pos[3u * idx[2] + 1u];
					double pz = bz * rp->pos[3u * idx[0] + 2u] + bx * rp->pos[3u * idx[1] + 2u] + by * rp->pos[3u * idx[2] + 2u];
					double nn[3];
					double ru = bz * rp->uv[2u * idx[0] + 0u] + bx * rp->uv[2u * idx[1] + 0u] + by * rp->uv[2u * idx[2] + 0u];
					double rv = bz * rp->uv[2u * idx[0] + 1u] + bx * rp->uv[2u * idx[1] + 1u] + by * rp->uv[2u * idx[2] + 1u];
					double u512[2];
					float btmp[2];

					if (rp->nrm != NULL)
					{
						nn[0] = bz * rp->nrm[3u * idx[0] + 0u] + bx * rp->nrm[3u * idx[1] + 0u] + by * rp->nrm[3u * idx[2] + 0u];
						nn[1] = bz * rp->nrm[3u * idx[0] + 1u] + bx * rp->nrm[3u * idx[1] + 1u] + by * rp->nrm[3u * idx[2] + 1u];
						nn[2] = bz * rp->nrm[3u * idx[0] + 2u] + bx * rp->nrm[3u * idx[1] + 2u] + by * rp->nrm[3u * idx[2] + 2u];
					}
					else
					{
						nn[0] = fn_src[3u * fi + 0u];
						nn[1] = fn_src[3u * fi + 1u];
						nn[2] = fn_src[3u * fi + 2u];
					}
					if (rts_unit3(nn) <= 1e-12)
					{
						nn[0] = fn_src[3u * fi + 0u];
						nn[1] = fn_src[3u * fi + 1u];
						nn[2] = fn_src[3u * fi + 2u];
					}

					base_xyz[3u * vi + 0u] = px;
					base_xyz[3u * vi + 1u] = py;
					base_xyz[3u * vi + 2u] = pz;
					cur_xyz[3u * vi + 0u] = px;
					cur_xyz[3u * vi + 1u] = py;
					cur_xyz[3u * vi + 2u] = pz;
					cur_nrm[3u * vi + 0u] = nn[0];
					cur_nrm[3u * vi + 1u] = nn[1];
					cur_nrm[3u * vi + 2u] = nn[2];

					if (zinfo != NULL)
					{
						u512[0] = zinfo->min_uv512[0] + (zinfo->max_uv512[0] - zinfo->min_uv512[0]) * rts_clamp(ru, 0.0, 1.0);
						u512[1] = zinfo->min_uv512[1] + (zinfo->max_uv512[1] - zinfo->min_uv512[1]) * rts_clamp(rv, 0.0, 1.0);
					}
					else
					{
						u512[0] = ru * 512.0;
						u512[1] = rv * 512.0;
					}
					rts_encode_clamped_bake_uv(zid, u512, btmp, &max_rt_err);
					uv[2u * vi + 0u] = (float)ru;
					uv[2u * vi + 1u] = (float)rv;
					buv[2u * vi + 0u] = btmp[0];
					buv[2u * vi + 1u] = btmp[1];
					vi++;
				}

				/* Apply edge bevel falloff (round_mesh.py lines 55-65) */
				for (int e = 0; e < 3; e++)
				{
					uint32_t slot = fi * 3u + (uint32_t)e;
					int b = (e + 1) % 3, c = (e + 2) % 3;
					double a0[3], a1[3], a2[3], axis[3], dc[3], cr[3], alt;
					if (!has_bevel[slot]) continue;
					for (int d = 0; d < 3; d++)
					{
						a0[d] = rp->pos[3u * idx[e] + d];
						a1[d] = rp->pos[3u * idx[b] + d];
						a2[d] = rp->pos[3u * idx[c] + d];
						axis[d] = a1[d] - a0[d];
						dc[d] = a2[d] - a0[d];
					}
					if (rts_unit3(axis) <= 1e-12) continue;
					cr[0] = axis[1] * dc[2] - axis[2] * dc[1];
					cr[1] = axis[2] * dc[0] - axis[0] * dc[2];
					cr[2] = axis[0] * dc[1] - axis[1] * dc[0];
					alt = sqrt(cr[0] * cr[0] + cr[1] * cr[1] + cr[2] * cr[2]);
					for (p_i = 0u; p_i < v_per_tri; p_i++)
					{
						if (lat_w[p_i][e] > 0.0 && lat_w[p_i][b] > 0.0)
						{
							double fade = 1.0 - lat_w[p_i][c] * alt / 0.00059;
							if (fade > 0.0)
							{
								double app = pow(fade, 1.6);
								double *vp = cur_xyz + 3u * (base_v + p_i);
								double *vn = cur_nrm + 3u * (base_v + p_i);
								for (int d = 0; d < 3; d++)
								{
									vn[d] += (bev_mid[3u * slot + d] - vn[d]) * app;
									vp[d] += bev_shift[3u * slot + d] * (app * app);
								}
								rts_unit3(vn);
							}
						}
					}
				}
				/* Apply shared corner bevel displacement & blended normal (round_mesh.py lines 67-73) */
				{
					uint32_t corner_p[3] = { 0u, div, row_off[div] };
					for (int c = 0; c < 3; c++)
					{
						uint32_t w = wkey[idx[c]];
						if (v_bev_cnt[w] > 0u)
						{
							double inv_c = 1.0 / (double)v_bev_cnt[w];
							double *vp = cur_xyz + 3u * (base_v + corner_p[c]);
							double *vn = cur_nrm + 3u * (base_v + corner_p[c]);
							double ms[3] = { v_mid_sum[3u * w], v_mid_sum[3u * w + 1u], v_mid_sum[3u * w + 2u] };
							rts_unit3(ms);
							for (int d = 0; d < 3; d++)
							{
								vp[d] += v_shift_sum[3u * w + d] * inv_c;
								double norig = (rp->nrm != NULL) ? (double)rp->nrm[3u * idx[c] + d] : fn_src[3u * fi + d];
								vn[d] = norig + ms[d] * 0.85;
							}
							rts_unit3(vn);
						}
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
							t_src[ti] = fidx;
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
								t_src[ti] = fidx;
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

			/* 4. Per-triangle 22-step inversion backoff (round_mesh.py lines 84-90) */
			for (int step = 0; step < 22; step++)
			{
				int any_bad = 0;
				for (uint32_t t = 0u; t < ti; t++)
				{
					uint32_t a = tris[3u * t + 0u], b = tris[3u * t + 1u], c = tris[3u * t + 2u];
					const double *fn = fn_src + 3u * (t / t_per_tri);
					double be1[3], be2[3], bcr[3], ce1[3], ce2[3], ccr[3], ba, ca;
					for (int d = 0; d < 3; d++)
					{
						be1[d] = base_xyz[3u * b + d] - base_xyz[3u * a + d];
						be2[d] = base_xyz[3u * c + d] - base_xyz[3u * a + d];
						ce1[d] = cur_xyz[3u * b + d] - cur_xyz[3u * a + d];
						ce2[d] = cur_xyz[3u * c + d] - cur_xyz[3u * a + d];
					}
					bcr[0] = be2[1] * be1[2] - be2[2] * be1[1];
					bcr[1] = be2[2] * be1[0] - be2[0] * be1[2];
					bcr[2] = be2[0] * be1[1] - be2[1] * be1[0];
					ccr[0] = ce2[1] * ce1[2] - ce2[2] * ce1[1];
					ccr[1] = ce2[2] * ce1[0] - ce2[0] * ce1[2];
					ccr[2] = ce2[0] * ce1[1] - ce2[1] * ce1[0];
					ba = bcr[0] * fn[0] + bcr[1] * fn[1] + bcr[2] * fn[2];
					ca = ccr[0] * fn[0] + ccr[1] * fn[1] + ccr[2] * fn[2];
					if (ca < ba * 0.24)
					{
						uint32_t vs[3] = { a, b, c };
						for (int m = 0; m < 3; m++)
							for (int d = 0; d < 3; d++)
								cur_xyz[3u * vs[m] + d] = base_xyz[3u * vs[m] + d] +
									(cur_xyz[3u * vs[m] + d] - base_xyz[3u * vs[m] + d]) * 0.45;
						any_bad = 1;
					}
				}
				if (!any_bad) break;
			}

			/* 5. Batch 0 (metal, frame gun): curve.py scope rounding + r3/finish.py tapered normals + r7/build.py loop */
			if (bi == 0u && use_authored_scope)
			{
				static const double strengths[7] = { 0.97, 0.84, 0.65, 0.50, 0.35, 0.20, 0.0 };
				double *off_mm = (double *)malloc((size_t)vi * 3u * sizeof(double));
				double *guide_v = (double *)malloc((size_t)vi * 3u * sizeof(double));
				double *blend_v = (double *)malloc((size_t)vi * sizeof(double));
				double *area_before = (double *)malloc((size_t)ti * 3u * sizeof(double));
				if (off_mm && guide_v && blend_v && area_before)
				{
					uint32_t i, t;
					double chosen = 0.0;
					for (i = 0u; i < vi; i++)
					{
						rts_scope_corner_eval(
							cur_xyz[3u * i + 0u] * 1000.0,
							cur_xyz[3u * i + 1u] * 1000.0,
							cur_xyz[3u * i + 2u] * 1000.0,
							off_mm + 3u * i, guide_v + 3u * i, &blend_v[i]);
					}
					for (t = 0u; t < ti; t++)
					{
						uint32_t a = tris[3u * t], b = tris[3u * t + 1u], c = tris[3u * t + 2u];
						double e1[3], e2[3];
						for (int d = 0; d < 3; d++)
						{
							e1[d] = (cur_xyz[3u * b + d] - cur_xyz[3u * a + d]) * 1000.0;
							e2[d] = (cur_xyz[3u * c + d] - cur_xyz[3u * a + d]) * 1000.0;
						}
						area_before[3u * t + 0u] = e1[1] * e2[2] - e1[2] * e2[1];
						area_before[3u * t + 1u] = e1[2] * e2[0] - e1[0] * e2[2];
						area_before[3u * t + 2u] = e1[0] * e2[1] - e1[1] * e2[0];
					}
					for (int si = 0; si < 7; si++)
					{
						double s = strengths[si];
						int ok_s = 1;
						for (t = 0u; t < ti; t++)
						{
							uint32_t a = tris[3u * t], b = tris[3u * t + 1u], c = tris[3u * t + 2u];
							double e1[3], e2[3], cr[3], dot_ba, norm_b2;
							for (int d = 0; d < 3; d++)
							{
								double pa = cur_xyz[3u * a + d] * 1000.0 + off_mm[3u * a + d] * s;
								double pb = cur_xyz[3u * b + d] * 1000.0 + off_mm[3u * b + d] * s;
								double pc = cur_xyz[3u * c + d] * 1000.0 + off_mm[3u * c + d] * s;
								e1[d] = pb - pa;
								e2[d] = pc - pa;
							}
							cr[0] = e1[1] * e2[2] - e1[2] * e2[1];
							cr[1] = e1[2] * e2[0] - e1[0] * e2[2];
							cr[2] = e1[0] * e2[1] - e1[1] * e2[0];
							dot_ba = cr[0] * area_before[3u * t] + cr[1] * area_before[3u * t + 1u] + cr[2] * area_before[3u * t + 2u];
							norm_b2 = area_before[3u * t] * area_before[3u * t] +
							          area_before[3u * t + 1u] * area_before[3u * t + 1u] +
							          area_before[3u * t + 2u] * area_before[3u * t + 2u];
							if (dot_ba < 0.12 * norm_b2)
							{
								ok_s = 0;
								break;
							}
						}
						if (ok_s) { chosen = s; break; }
					}
					corner_strength_used = chosen;
					for (i = 0u; i < vi; i++)
					{
						double *vp = cur_xyz + 3u * i;
						double *vn = cur_nrm + 3u * i;
						double xm, ym, zm;
						for (int d = 0; d < 3; d++)
							vp[d] += (off_mm[3u * i + d] * chosen) * 0.001;

						/* curve.py side-wall normal smoothing */
						{
							double s_lat = sqrt(rts_clamp(1.0 - vn[0] * vn[0], 0.0, 1.0));
							double g[3] = { vn[0], guide_v[3u * i + 1u] * s_lat, guide_v[3u * i + 2u] * s_lat };
							double gn_dot, tb;
							rts_unit3(g);
							gn_dot = g[0] * vn[0] + g[1] * vn[1] + g[2] * vn[2];
							tb = 0.90 * blend_v[i] * rts_ramp(0.64, 0.935, gn_dot) * rts_ramp(0.72, 0.22, fabs(vn[0]));
							if (tb > 0.001)
							{
								for (int d = 0; d < 3; d++) vn[d] += tb * (g[d] - vn[d]);
								rts_unit3(vn);
							}
						}

						/* r3/finish.py tapered ellipse normal alignment */
						xm = vp[0] * 1000.0; ym = vp[1] * 1000.0; zm = vp[2] * 1000.0;
						{
							double u_px = (double)uv[2u * i + 0u] * 512.0;
							double v_px = (double)uv[2u * i + 1u] * 512.0;
							if (xm > 20.0 && xm < 66.3 && u_px > 359.0 && u_px < 445.0 && v_px < 350.0 && fabs(vn[0]) < 0.58)
							{
								double kr = rts_clamp((xm - 26.38) / 4.64, 0.0, 1.0);
								double ry = 4.33 + 1.29 * kr;
								double rz = 6.92 + 2.17 * kr;
								double dy = fabs(ym + 11.54) - 14.90 - 0.97 * kr;
								double dz = (zm - 66.04) / rz;
								if (dy < 0.0) dy = 0.0;
								dy /= ry;
								if (fabs(hypot(dy, dz) - 1.0) < 0.14)
								{
									double slope = rts_ramp(25.21, 27.50, xm) * rts_ramp(32.52, 29.54, xm);
									double sy = (ym + 11.54 >= 0.0) ? 1.0 : -1.0;
									double g[3] = {
										-slope * ((1.29 + 0.97) * dy * dy / ry + 2.17 * dz * dz / rz) / 4.64,
										sy * dy / ry,
										dz / rz
									};
									rts_unit3(g);
									if (g[0] * vn[0] + g[1] * vn[1] + g[2] * vn[2] > 0.72)
									{
										vn[0] = g[0]; vn[1] = g[1]; vn[2] = g[2];
									}
								}
							}
						}

						/* r7/build.py protective front loop re-rounding (x ~ 148.81 mm) */
						{
							double u_px = (double)uv[2u * i + 0u] * 512.0;
							double v_px = (double)uv[2u * i + 1u] * 512.0;
							if (zm > 46.44 && fabs(u_px - 385.0) < 33.0 && fabs(v_px - 112.0) < 35.0)
							{
								double cy = (ym >= 0.0 ? 1.0 : -1.0) * 16.14;
								double cz = rts_clamp(zm, 46.44, 71.71);
								double dx, dy, dz, nlen;
								if (zm > 71.71)
								{
									double sy = (ym >= 0.0) ? 1.0 : -1.0;
									double dyc = ym - sy * 8.44;
									double dzc = zm - 71.71;
									double dl = hypot(dyc, dzc);
									if (dl > 1e-9)
									{
										cy = sy * 8.44 + (dyc / dl) * 7.7;
										cz = 71.71 + (dzc / dl) * 7.7;
									}
								}
								if (fabs(ym) < 8.44 && zm > 76.5)
								{
									cy = ym;
									cz = 79.41;
								}
								dx = xm - 148.81; dy = ym - cy; dz = zm - cz;
								nlen = sqrt(dx * dx + dy * dy + dz * dz);
								if (nlen > 1e-6 && nlen < 2.22)
								{
									double ng[3] = { dx / nlen, dy / nlen, dz / nlen };
									double bl = rts_clamp((zm - 46.44) / 4.0, 0.0, 1.0);
									vp[0] += (bl * (ng[0] * 1.795 - dx)) * 0.001;
									vp[1] += (bl * (ng[1] * 1.795 - dy)) * 0.001;
									vp[2] += (bl * (ng[2] * 1.795 - dz)) * 0.001;
									vn[0] = ng[0] * bl + vn[0] * (1.0 - bl);
									vn[1] = ng[1] * bl + vn[1] * (1.0 - bl);
									vn[2] = ng[2] * bl + vn[2] * (1.0 - bl);
									rts_unit3(vn);
								}
							}
						}
					}
				}
				free(off_mm); free(guide_v); free(blend_v); free(area_before);
			}

			for (k = 0u; k < vi; k++)
			{
				pos[3u * k + 0u] = (float)cur_xyz[3u * k + 0u];
				pos[3u * k + 1u] = (float)cur_xyz[3u * k + 1u];
				pos[3u * k + 2u] = (float)cur_xyz[3u * k + 2u];
				nrm[3u * k + 0u] = (float)cur_nrm[3u * k + 0u];
				nrm[3u * k + 1u] = (float)cur_nrm[3u * k + 1u];
				nrm[3u * k + 2u] = (float)cur_nrm[3u * k + 2u];
			}

			{
				struct rt_refine_part_desc desc;
				uint32_t bv0 = out_mesh->vcount;
				uint32_t bt0 = out_mesh->tcount;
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
					goto batch_cleanup;
				if (!rts_meta_ensure_capacity(meta, out_mesh->vcount, out_mesh->tcount, in->emit_correspondence))
					goto batch_cleanup;

				for (k = 0u; k < vi; k++)
				{
					uint32_t gv = bv0 + k;
					const float *mn = out_mesh->nrm + 3u * gv;
					const float *mt = out_mesh->tan + 3u * gv;
					const float *mb = out_mesh->bin + 3u * gv;
					float handed = (mn[1] * mt[2] - mn[2] * mt[1]) * mb[0] +
					               (mn[2] * mt[0] - mn[0] * mt[2]) * mb[1] +
					               (mn[0] * mt[1] - mn[1] * mt[0]) * mb[2];
					out_mesh->uv[2u * gv + 0u] = uv[2u * k + 0u];
					out_mesh->uv[2u * gv + 1u] = uv[2u * k + 1u];
					meta->bake_uv[2u * gv + 0u] = buv[2u * k + 0u];
					meta->bake_uv[2u * gv + 1u] = buv[2u * k + 1u];
					meta->tan_sign[gv] = (handed < 0.0f) ? (int8_t)-1 : (int8_t)1;
				}
				for (k = 0u; k < ti; k++)
				{
					uint32_t gt = bt0 + k;
					uint16_t zid = t_zones[k];
					meta->part_id[gt] = pk;
					meta->batch_id[gt] = (uint16_t)bi;
					meta->chart_id[gt] = zid;
					meta->rigid_node[gt] = nd;
					meta->feature_id[gt] = rts_feature_for_zone(zid);
					if (meta->source_tri != NULL)
					{
						meta->source_tri[gt] = t_src[k];
						memcpy(meta->source_corner_uv + 6u * gt, t_cuv + 6u * k, 6u * sizeof(float));
					}
					if (zid == 32u) scope_tris++;
					else if (zid == 33u) face_tris++;
					else if (zid == 34u) wheel_tris++;
				}
				batch_ok = 1;
			}

batch_cleanup:
			free(wkey); free(wq); free(fn_src); free(bedges);
			free(has_bevel); free(bev_shift); free(bev_mid);
			free(v_shift_sum); free(v_mid_sum); free(v_bev_cnt);
			free(base_xyz); free(cur_xyz); free(cur_nrm);
			free(pos); free(nrm); free(uv); free(buv);
			free(tris); free(t_zones); free(t_src); free(t_cuv);
			free(src_faces);
			if (!batch_ok) goto fail;
		}
		else
		{
			free(src_faces);
		}

		/* Batch 0 (metal, frame gun): append authored rear scope shell, optical barrel,
		 * rear faceplate, and sealed analytical side status window! */
		if (bi == 0u)
		{
			if (use_authored_scope)
			{
				/* 1) Rear scope bezel & flared shoulder (exact r6/build.py bezel[31] + rim + body ring) */
				static const double k_bezel[31][4] = {
					{ 19.343, 18.85, 6.612, 5.17 }, { 19.264, 18.93, 6.670, 5.20 },
					{ 19.250, 19.00, 6.720, 5.22 }, { 19.324, 19.07, 6.780, 5.24 },
					{ 19.487, 19.12, 6.820, 5.25 }, { 19.510, 19.22, 6.890, 5.28 },
					{ 19.450, 19.30, 6.950, 5.32 }, { 19.260, 19.36, 7.010, 5.34 },
					{ 19.130, 19.46, 7.110, 5.38 }, { 19.070, 19.54, 7.190, 5.40 },
					{ 19.130, 19.67, 7.300, 5.45 }, { 19.250, 19.77, 7.370, 5.48 },
					{ 19.520, 19.82, 7.410, 5.50 }, { 20.020, 19.83, 7.410, 5.49 },
					{ 20.380, 19.84, 7.420, 5.48 }, { 20.560, 19.78, 7.370, 5.42 },
					{ 20.680, 19.56, 7.160, 5.27 }, { 20.790, 19.53, 7.130, 5.26 },
					{ 21.050, 19.53, 7.130, 5.26 }, { 21.150, 19.64, 7.240, 5.31 },
					{ 21.260, 19.78, 7.380, 5.40 }, { 21.480, 19.87, 7.450, 5.44 },
					{ 22.000, 19.89, 7.470, 5.41 }, { 23.700, 19.91, 7.490, 5.34 },
					{ 24.550, 19.96, 7.540, 5.28 }, { 25.300, 20.08, 7.660, 5.26 },
					{ 26.100, 20.31, 7.890, 5.28 }, { 27.100, 20.66, 8.240, 5.35 },
					{ 28.350, 21.09, 8.680, 5.45 }, { 29.250, 21.34, 8.940, 5.53 },
					{ 30.100, 21.46, 9.060, 5.59 }
				};
				double *r_ptrs[33];
				uint32_t r_lens[33];
				double ring_buf[32][96 * 3];
				double body_ring[256 * 3];
				uint32_t body_n, ri;

				r_lens[0] = rts_build_scope_rounded_ring(19.352, 18.78, 6.56, 5.15, 36, 12, ring_buf[0]);
				r_ptrs[0] = ring_buf[0];
				for (ri = 0u; ri < 31u; ri++)
				{
					r_lens[ri + 1u] = rts_build_scope_rounded_ring(
						k_bezel[ri][0], k_bezel[ri][1], k_bezel[ri][2], k_bezel[ri][3],
						36, 12, ring_buf[ri + 1u]);
					r_ptrs[ri + 1u] = ring_buf[ri + 1u];
				}
				body_n = rts_extract_region_boundary_ring(&in->retail_part0, rear_mask, 1, div,
					corner_strength_used, body_ring, 256u);
				if (body_n < 6u)
					body_n = rts_build_scope_rounded_ring(31.019, 21.49, 9.09, 5.62, 36, 12, body_ring);
				r_lens[32] = body_n;
				r_ptrs[32] = body_ring;

				if (!rts_build_scope_loft(r_ptrs, r_lens, 33u, -11.54, 1, mat_id, wmode,
					out_mesh, meta, in->emit_correspondence, &scope_tris, &max_rt_err))
					goto fail;

				/* 2) Authored optical barrel (exact r6/build.py barrel[25] + start/end rings) */
				{
					static const double k_barrel[25][2] = {
						{  65.00,  6.98 }, {  71.00,  8.64 }, {  74.00,  9.47 }, {  74.55,  9.60 },
						{  74.82,  9.56 }, {  75.00,  9.44 }, {  75.28,  9.51 }, {  75.45,  9.82 },
						{  75.80, 10.11 }, {  76.42, 10.34 }, {  77.35, 10.51 }, {  78.32, 10.60 },
						{  79.56, 10.63 }, { 114.00, 10.57 }, { 117.70, 10.55 }, { 118.20, 10.51 },
						{ 118.46, 10.32 }, { 118.60, 10.29 }, { 118.95, 10.29 }, { 119.16, 10.42 },
						{ 119.33, 10.57 }, { 119.70, 10.62 }, { 124.40, 10.61 }, { 125.31, 10.58 },
						{ 125.75, 10.54 }
					};
					int n_seg = (quality == RT_RECIPE_QUALITY_NEAR) ? 72 : 48;
					double *t_ptrs[27];
					uint32_t t_lens[27];
					double t_buf[25][72 * 3];
					double t_start[256 * 3], t_end[256 * 3];
					uint32_t sn = rts_extract_region_boundary_ring(&in->retail_part0, tube_mask, 0, div,
						corner_strength_used, t_start, 256u);
					uint32_t en = rts_extract_region_boundary_ring(&in->retail_part0, tube_mask, 1, div,
						0.0, t_end, 256u);
					if (sn < 6u) sn = rts_build_scope_circle_ring(60.596, 5.765, n_seg, t_start);
					if (en < 6u) en = rts_build_scope_circle_ring(126.146, 10.543, n_seg, t_end);
					t_ptrs[0] = t_start; t_lens[0] = sn;
					for (ri = 0u; ri < 25u; ri++)
					{
						t_lens[ri + 1u] = rts_build_scope_circle_ring(k_barrel[ri][0], k_barrel[ri][1], n_seg, t_buf[ri]);
						t_ptrs[ri + 1u] = t_buf[ri];
					}
					t_ptrs[26] = t_end; t_lens[26] = en;
					if (!rts_build_scope_loft(t_ptrs, t_lens, 27u, 0.0, 0, mat_id, wmode,
						out_mesh, meta, in->emit_correspondence, &scope_tris, &max_rt_err))
						goto fail;
				}

				/* 3) Authored rear faceplate (zone 33, r4/build.py relief + r6/panel.py 96-pt rim) */
				if (!rts_build_rear_faceplate(quality, mat_id, wmode, out_mesh, meta,
					in->emit_correspondence, &face_tris, &max_rt_err))
					goto fail;
			}

			/* 4) Sealed analytical side status window (zone 8, r9/build.py window()) */
			if (!rts_meta_ensure_capacity(meta, out_mesh->vcount + 28u * 80u + 1u,
				out_mesh->tcount + win_t, in->emit_correspondence))
				goto fail;
			if (!rt_recipe_sniper_r9_build_side_window(mat_id, wmode, out_mesh, meta))
				goto fail;
		}

		/* Batch 4 (grip, frame gun): append authored receiver-to-stock joint seals (zone 35) */
		if (bi == 4u && use_authored_scope)
		{
			if (!rts_build_joint_seals(mat_id, wmode, out_mesh, meta,
				in->emit_correspondence, &joint_tris, &max_rt_err))
				goto fail;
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
		out_result->joint_tris = joint_tris;
		out_result->total_verts = out_mesh->vcount;
		out_result->total_tris = out_mesh->tcount;
		rt_recipe_sniper_r9_get_optics(out_result->optics, &out_result->optic_count);
		out_result->max_uv_roundtrip_err = max_rt_err;
	}

	free(metal_region);
	free(rear_mask);
	free(tube_mask);
	if (out_meta == NULL)
		rt_recipe_surface_meta_free(&local_meta);
	return 1;

fail:
	free(metal_region);
	free(rear_mask);
	free(tube_mask);
	rt_refine_mesh_free(out_mesh);
	if (out_meta == NULL)
		rt_recipe_surface_meta_free(&local_meta);
	else
		rt_recipe_surface_meta_free(out_meta);
	return 0;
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
