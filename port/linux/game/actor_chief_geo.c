/*
ACTOR_CHIEF_GEO.C

Pure deterministic C89 (gnu89) port of Master Chief R15 multi-tier procedural
geometry, 10-pose Jacobian area safeguard, baked fold normals, and bone-skinned
attachments (Astra Chief R15: build_lods.py, parts.py, hardware.py, assemble.py,
fold_normal.glsl, asset_optimizer/__init__.py, retail.json, plates.json).

All transcendentals go through halo_math.h (musl-math); zero FMA; zero system
libm calls outside IEEE-exact sqrt/fabs/floor and halo_math.h macros.
*/

#ifndef ACTOR_CHIEF_GEO_STANDALONE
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
#endif

#include "actor_chief_geo.h"
#include "mcc_sha256.h"

#include <float.h>
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#define CHIEF_PI 3.14159265358979323846
#define CHIEF_MAX_SHELL_TRIS 32000L
#define CHIEF_MAX_SHELL_VERTS 48000L
#define CHIEF_NUM_CHARTS 26
#define CHIEF_NUM_POSES 10
#define CHIEF_VISOR_TERMS 20
#define CHIEF_PLATE_COUNT 17

/* ---------- embedded retail.json & plates.json tables */

static char const *const g_chief_expected_nodes[ACTOR_CHIEF_NODE_COUNT] =
{
	"bip01 pelvis",
	"bip01 l thigh",
	"bip01 r thigh",
	"bip01 spine",
	"bip01 l calf",
	"bip01 r calf",
	"bip01 spine1",
	"bip01 l clavicle",
	"bip01 l foot",
	"bip01 neck",
	"bip01 r clavicle",
	"bip01 r foot",
	"bip01 head",
	"bip01 l upperarm",
	"bip01 r upperarm",
	"bip01 l forearm",
	"bip01 r forearm",
	"bip01 l hand",
	"bip01 r hand"
};

/* Expected SHA-256 of geo[0] armor UV triangles:
   04712754b268b540fe1928ae8c2e9154e5f857c2c68b1e7831960e5578571eaa */
static unsigned char const g_chief_expected_sha256[32] =
{
	0x04u, 0x71u, 0x27u, 0x54u, 0xB2u, 0x68u, 0xB5u, 0x40u,
	0xFEu, 0x19u, 0x28u, 0xAEu, 0x8Cu, 0x2Eu, 0x91u, 0x54u,
	0xE5u, 0xF8u, 0x57u, 0xC2u, 0xC6u, 0x8Bu, 0x1Eu, 0x78u,
	0x31u, 0x96u, 0x0Eu, 0x55u, 0x78u, 0x57u, 0x1Eu, 0xAAu
};

/* retail.json armor_face_ranges (174 contiguous runs, sum = 1880 faces): {count, chart} */
static unsigned char const g_chief_armor_rle[174][2] =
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
static short const g_chief_plate_offsets[CHIEF_PLATE_COUNT + 1] =
{
	0, 27, 40, 86, 104, 150, 164, 195, 220, 315, 325, 343, 357, 365, 370, 381, 407, 422
};

static short const g_chief_plate_verts[422][2] =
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

static struct chief_tier_config const g_chief_tier_configs[ACTOR_CHIEF_TIER_COUNT] =
{
	{  5.0,  5.0,  8.0, 3.8,  5.0 }, /* Tier 0: Near */
	{  8.0,  8.0, 12.0, 7.0, 10.0 }, /* Tier 1: Mid */
	{ 13.0, 13.0, 19.0, 0.0,  0.0 }, /* Tier 2: Crowd */
	{ 16.0, 18.0,  0.0, 0.0,  0.0 }  /* Tier 3: Far */
};

/* ---------- small deterministic math & memory helpers */

static void chief_free(void *p)
{
	if (p)
		free(p);
}

static int chief_stricmp_ascii(char const *a, char const *b)
{
	if (!a || !b)
		return 0;
	while (*a && *b)
	{
		char ca = *a++;
		char cb = *b++;

		if (ca >= 'A' && ca <= 'Z')
			ca = (char)(ca - 'A' + 'a');
		if (cb >= 'A' && cb <= 'Z')
			cb = (char)(cb - 'A' + 'a');
		if (ca != cb)
			return 0;
	}
	return (*a == '\0' && *b == '\0');
}

static double chief_min(double a, double b)
{
	return (a < b) ? a : b;
}

static double chief_max(double a, double b)
{
	return (a > b) ? a : b;
}

static double chief_clamp(double x, double lo, double hi)
{
	if (x < lo)
		return lo;
	if (x > hi)
		return hi;
	return x;
}

static double chief_smooth(double x)
{
	double q = chief_clamp(x, 0.0, 1.0);

	return q * q * (3.0 - 2.0 * q);
}

static double chief_window(double s, double a, double b, double f)
{
	return chief_smooth((s - a) / f) * chief_smooth((b - s) / f);
}

static double chief_hypot(double x, double y)
{
	return sqrt(x * x + y * y);
}

static double chief_sign(double x)
{
	if (x > 0.0)
		return 1.0;
	if (x < 0.0)
		return -1.0;
	return 0.0;
}

static double chief_pow_pos(double base, double exponent)
{
	if (base <= 0.0)
		return 0.0;
	return pow(base, exponent);
}

static void v3_sub(double const a[3], double const b[3], double out[3])
{
	out[0] = a[0] - b[0];
	out[1] = a[1] - b[1];
	out[2] = a[2] - b[2];
}

static void v3_cross(double const a[3], double const b[3], double out[3])
{
	double x = a[1] * b[2] - a[2] * b[1];
	double y = a[2] * b[0] - a[0] * b[2];
	double z = a[0] * b[1] - a[1] * b[0];

	out[0] = x;
	out[1] = y;
	out[2] = z;
}

static double v3_dot(double const a[3], double const b[3])
{
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static double v3_len(double const a[3])
{
	return sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
}

static double v3_unit(double v[3])
{
	double len = v3_len(v);
	double denom = (len > 1e-14) ? len : 1e-14;

	v[0] /= denom;
	v[1] /= denom;
	v[2] /= denom;
	return len;
}

static void v3_tri_area(double const p0[3], double const p1[3], double const p2[3], double out[3])
{
	double e1[3], e2[3];

	v3_sub(p1, p0, e1);
	v3_sub(p2, p0, e2);
	v3_cross(e1, e2, out);
}

/* ---------- public config & Frozen Cross-Track UV gutter */

int actor_chief_geo_enabled(void)
{
	char const *env = getenv("HALO_ACTOR_CHIEF_GEO");

	if (env && strcmp(env, "0") == 0)
		return 0;
	return 1;
}

int actor_chief_far_lod_enabled(void)
{
	char const *env = getenv("HALO_ACTOR_CHIEF_FAR_LOD");

	if (env && strcmp(env, "1") == 0)
		return 1;
	return 0;
}

int actor_chief_is_model(char const *folded_name)
{
	if (!folded_name)
		return 0;
	return (strcmp(folded_name, "characters/cyborg/cyborg") == 0) ? 1 : 0;
}

int actor_chief_material_uv(int material_id, float *out_u, float *out_v)
{
	float u_px = 0.0f;
	float v_px = 0.0f;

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
	if (out_u)
		*out_u = u_px / 512.0f;
	if (out_v)
		*out_v = v_px / 512.0f;
	return 1;
}

/* ---------- sparse 2-bone canonical skinning representation */

struct chief_vert
{
	double p[3];   /* study mm = WU * 1000 */
	double uv[2];  /* scaled [0, 1] chart UV */
	double n[3];   /* unit normal */
	double t[3];   /* tangent */
	double b[3];   /* binormal */
	short n0;
	short n1;      /* -1 if single-bone */
	double w0;
	double w1;     /* 0 if single-bone */
};

static void chief_skin_canonicalize(short n0, double w0, short n1, double w1,
	short *out_n0, double *out_w0, short *out_n1, double *out_w1)
{
	double sum;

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
		*out_n0 = (n0 >= 0 && n0 < ACTOR_CHIEF_NODE_COUNT) ? n0 : 0;
		*out_w0 = 1.0;
		*out_n1 = -1;
		*out_w1 = 0.0;
		return;
	}
	if (w0 <= 1e-12)
	{
		*out_n0 = n1;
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
	sum = w0 + w1;
	w0 /= sum;
	w1 /= sum;
	if (n0 > n1)
	{
		short tn = n0;
		double tw = w0;
		n0 = n1; w0 = w1;
		n1 = tn; w1 = tw;
	}
	*out_n0 = n0;
	*out_w0 = w0;
	*out_n1 = n1;
	*out_w1 = w1;
}

static double chief_vert_bone_weight(struct chief_vert const *v, short bone)
{
	double w = 0.0;

	if (v->n0 == bone)
		w += v->w0;
	if (v->n1 == bone)
		w += v->w1;
	return w;
}

static int chief_skin_equal(struct chief_vert const *a, struct chief_vert const *b)
{
	if (a->n0 != b->n0 || a->n1 != b->n1)
		return 0;
	if (fabs(a->w0 - b->w0) > 1e-9 || fabs(a->w1 - b->w1) > 1e-9)
		return 0;
	return 1;
}

/* Compute midpoint skin weights of a and b; returns unique bone count (1..4). */
static int chief_skin_midpoint(struct chief_vert const *a, struct chief_vert const *b,
	short *out_n0, double *out_w0, short *out_n1, double *out_w1)
{
	short bones[4];
	double weights[4];
	int count = 0;
	int i, j;
	short src_n[4];
	double src_w[4];

	src_n[0] = a->n0; src_w[0] = 0.5 * a->w0;
	src_n[1] = a->n1; src_w[1] = 0.5 * a->w1;
	src_n[2] = b->n0; src_w[2] = 0.5 * b->w0;
	src_n[3] = b->n1; src_w[3] = 0.5 * b->w1;

	for (i = 0; i < 4; i++)
	{
		int found = 0;

		if (src_n[i] < 0 || src_w[i] <= 1e-12)
			continue;
		for (j = 0; j < count; j++)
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
	{
		chief_skin_canonicalize(bones[0], weights[0], -1, 0.0, out_n0, out_w0, out_n1, out_w1);
	}
	else if (count == 2)
	{
		chief_skin_canonicalize(bones[0], weights[0], bones[1], weights[1], out_n0, out_w0, out_n1, out_w1);
	}
	return count;
}

/* Blend up to 3 vertices with barycentric weights (clamped >= 0), keep top 2 bones,
 * normalize w0 + w1 = 1. */
static void chief_skin_bary_top2(
	struct chief_vert const *v0,
	struct chief_vert const *v1,
	struct chief_vert const *v2,
	double b0,
	double b1,
	double b2,
	short *out_n0,
	double *out_w0,
	short *out_n1,
	double *out_w1)
{
	double dense[ACTOR_CHIEF_NODE_COUNT];
	int i;
	int best0 = -1, best1 = -1;

	memset(dense, 0, sizeof(dense));
	if (b0 > 0.0)
	{
		if (v0->n0 >= 0) dense[v0->n0] += b0 * v0->w0;
		if (v0->n1 >= 0) dense[v0->n1] += b0 * v0->w1;
	}
	if (b1 > 0.0)
	{
		if (v1->n0 >= 0) dense[v1->n0] += b1 * v1->w0;
		if (v1->n1 >= 0) dense[v1->n1] += b1 * v1->w1;
	}
	if (b2 > 0.0)
	{
		if (v2->n0 >= 0) dense[v2->n0] += b2 * v2->w0;
		if (v2->n1 >= 0) dense[v2->n1] += b2 * v2->w1;
	}

	for (i = 0; i < ACTOR_CHIEF_NODE_COUNT; i++)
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
	{
		chief_skin_canonicalize(v0->n0, 1.0, -1, 0.0, out_n0, out_w0, out_n1, out_w1);
		return;
	}
	if (best1 < 0)
	{
		chief_skin_canonicalize((short)best0, 1.0, -1, 0.0, out_n0, out_w0, out_n1, out_w1);
		return;
	}
	chief_skin_canonicalize((short)best0, dense[best0], (short)best1, dense[best1],
		out_n0, out_w0, out_n1, out_w1);
}

/* ---------- 4x4 pose matrices (10 poses from build_lods.py) */

typedef double chief_mat4[4][4];

static void mat4_eye(chief_mat4 m)
{
	int r, c;

	for (r = 0; r < 4; r++)
		for (c = 0; c < 4; c++)
			m[r][c] = (r == c) ? 1.0 : 0.0;
}

static void mat4_mul(chief_mat4 const a, chief_mat4 const b, chief_mat4 out)
{
	chief_mat4 tmp;
	int r, c, k;

	for (r = 0; r < 4; r++)
	{
		for (c = 0; c < 4; c++)
		{
			double s = 0.0;

			for (k = 0; k < 4; k++)
				s += a[r][k] * b[k][c];
			tmp[r][c] = s;
		}
	}
	memcpy(out, tmp, sizeof(tmp));
}

/* Extrinsic XYZ Euler rotation (Rz @ Ry @ Rx, degrees), matching scipy Rotation.from_euler('xyz')
 * and build_lods.py::rotation(). */
static void mat3_euler_xyz(double rx_deg, double ry_deg, double rz_deg, double r[3][3])
{
	double rx = rx_deg * (CHIEF_PI / 180.0);
	double ry = ry_deg * (CHIEF_PI / 180.0);
	double rz = rz_deg * (CHIEF_PI / 180.0);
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

static void mat4_about_pivot(double const r[3][3], double const p[3], chief_mat4 out)
{
	int i, j;

	mat4_eye(out);
	for (i = 0; i < 3; i++)
	{
		double rp = r[i][0] * p[0] + r[i][1] * p[1] + r[i][2] * p[2];

		for (j = 0; j < 3; j++)
			out[i][j] = r[i][j];
		out[i][3] = p[i] - rp;
	}
}

static void chief_apply_synthetic_step(
	chief_mat4 pose_mats[ACTOR_CHIEF_NODE_COUNT],
	double const pivots[ACTOR_CHIEF_NODE_COUNT][3],
	int pivot_node,
	int const *group,
	int group_count,
	double rx,
	double ry,
	double rz)
{
	double rot[3][3];
	chief_mat4 q;
	int i;

	mat3_euler_xyz(rx, ry, rz, rot);
	mat4_about_pivot(rot, pivots[pivot_node], q);
	for (i = 0; i < group_count; i++)
		mat4_mul(q, pose_mats[group[i]], pose_mats[group[i]]);
}

static void chief_build_fit_skin_pose(chief_mat4 skin[ACTOR_CHIEF_NODE_COUNT])
{
	int b, si;

	for (b = 0; b < ACTOR_CHIEF_NODE_COUNT; b++)
		mat4_eye(skin[b]);

	for (si = 0; si < 2; si++)
	{
		double sign = (si == 0) ? 1.0 : -1.0;
		int leg = (si == 0) ? 1 : 2;
		int calf = leg + 3;
		int foot = (si == 0) ? 8 : 11;
		int arm = (si == 0) ? 13 : 14;
		double r[3][3], rc[3][3], rf[3][3], r_calf_t[3][3], r_comb[3][3];
		double p[3];
		chief_mat4 q;
		int i, j, k;

		mat3_euler_xyz(4.7 * sign, -4.2 * sign, 0.0, r);
		p[0] = -0.007; p[1] = 0.042 * sign; p[2] = 0.39;
		mat4_about_pivot(r, p, skin[leg]);

		mat3_euler_xyz(0.0, 2.4, 0.0, rc);
		p[0] = 0.0; p[1] = sign * 0.055; p[2] = 0.219;
		mat4_about_pivot(rc, p, q);
		mat4_mul(skin[leg], q, skin[calf]);

		for (i = 0; i < 3; i++)
			for (j = 0; j < 3; j++)
				r_calf_t[i][j] = skin[calf][j][i];
		mat3_euler_xyz(0.0, 0.0, sign * 9.0, rf);
		for (i = 0; i < 3; i++)
			for (j = 0; j < 3; j++)
			{
				double s = 0.0;
				for (k = 0; k < 3; k++)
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
	double const pivots[ACTOR_CHIEF_NODE_COUNT][3],
	chief_mat4 poses[CHIEF_NUM_POSES][ACTOR_CHIEF_NODE_COUNT])
{
	static int const g_head[1] = { 12 };
	static int const g_spine[9] = { 3, 6, 12, 13, 14, 15, 16, 17, 18 };
	static int const g_larm[3] = { 13, 15, 17 };
	static int const g_lfore[2] = { 15, 17 };
	static int const g_rfore[2] = { 16, 18 };
	static int const g_lleg[3] = { 1, 4, 8 };
	static int const g_rleg[3] = { 2, 5, 11 };
	static int const g_lcalf[2] = { 4, 8 };
	static int const g_rcalf[2] = { 5, 11 };
	int p, b, si;

	for (p = 0; p < CHIEF_NUM_POSES; p++)
		for (b = 0; b < ACTOR_CHIEF_NODE_COUNT; b++)
			mat4_eye(poses[p][b]);

	/* Pose 0: bind identity */
	p = 1;
	for (si = 0; si < 2; si++)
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
	/* Pose 9: relaxed fit pose */
	chief_build_fit_skin_pose(poses[9]);
}

static void chief_pose_point(
	double const p_mm[3],
	short n0, double w0, short n1, double w1,
	chief_mat4 const pose_mats[ACTOR_CHIEF_NODE_COUNT],
	double out_mm[3])
{
	double m[3][4];
	int r, c;

	if (n1 < 0 || w1 <= 1e-12)
	{
		for (r = 0; r < 3; r++)
		{
			out_mm[r] = pose_mats[n0][r][0] * p_mm[0]
				+ pose_mats[n0][r][1] * p_mm[1]
				+ pose_mats[n0][r][2] * p_mm[2]
				+ pose_mats[n0][r][3] * 1000.0;
		}
		return;
	}
	for (r = 0; r < 3; r++)
		for (c = 0; c < 4; c++)
			m[r][c] = w0 * pose_mats[n0][r][c] + w1 * pose_mats[n1][r][c];
	for (r = 0; r < 3; r++)
		out_mm[r] = m[r][0] * p_mm[0] + m[r][1] * p_mm[1] + m[r][2] * p_mm[2] + m[r][3] * 1000.0;
}

/* ---------- rounded plates.json analytic SDF (clearance(v)) */

struct chief_plate_loop
{
	double *xy; /* 2 * count in 512px space */
	long count;
	double min_x, min_y, max_x, max_y;
};

struct chief_plates_sdf
{
	struct chief_plate_loop loops[CHIEF_PLATE_COUNT];
	int initialized;
};

static void chief_plates_free(struct chief_plates_sdf *sdf)
{
	int i;

	if (!sdf)
		return;
	for (i = 0; i < CHIEF_PLATE_COUNT; i++)
	{
		chief_free(sdf->loops[i].xy);
		sdf->loops[i].xy = NULL;
		sdf->loops[i].count = 0;
	}
	sdf->initialized = 0;
}

static int chief_plates_init(struct chief_plates_sdf *sdf)
{
	int pi;

	memset(sdf, 0, sizeof(*sdf));
	for (pi = 0; pi < CHIEF_PLATE_COUNT; pi++)
	{
		long start = g_chief_plate_offsets[pi];
		long n = g_chief_plate_offsets[pi + 1] - start;
		long out_n = n * 8L;
		double *xy = (double *)malloc((size_t)out_n * 2UL * sizeof(double));
		long i, ti, wi = 0;
		double min_x = 1e9, min_y = 1e9, max_x = -1e9, max_y = -1e9;

		if (!xy)
		{
			chief_plates_free(sdf);
			return 0;
		}
		for (i = 0; i < n; i++)
		{
			long ia = start + ((i + n - 1L) % n);
			long ib = start + i;
			long ic = start + ((i + 1L) % n);
			double bx = (double)g_chief_plate_verts[ib][0];
			double by = (double)g_chief_plate_verts[ib][1];
			double dax = (double)g_chief_plate_verts[ia][0] - bx;
			double day = (double)g_chief_plate_verts[ia][1] - by;
			double dcx = (double)g_chief_plate_verts[ic][0] - bx;
			double dcy = (double)g_chief_plate_verts[ic][1] - by;
			double la = chief_hypot(dax, day);
			double lc = chief_hypot(dcx, dcy);
			double sa = (la > 1e-9) ? chief_min(0.37, 2.8 / la) : 0.0;
			double sc = (lc > 1e-9) ? chief_min(0.37, 2.8 / lc) : 0.0;
			double cax = dax * sa, cay = day * sa;
			double ccx = dcx * sc, ccy = dcy * sc;

			for (ti = 0; ti < 8L; ti++)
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

/* Signed clearance in 512px space: positive = outside plates (undersuit/joints),
 * negative = inside olive armor plates, clamped to [-12.7, 12.8]. */
static double chief_clearance(struct chief_plates_sdf const *sdf, double u_norm, double v_norm)
{
	double u = chief_clamp(u_norm * 512.0, 0.0, 512.0);
	double v = chief_clamp(v_norm * 512.0, 0.0, 512.0);
	int inside_any = 0;
	double min_d2 = 1e18;
	int pi;

	for (pi = 0; pi < CHIEF_PLATE_COUNT; pi++)
	{
		struct chief_plate_loop const *lp = &sdf->loops[pi];
		double dx_box = 0.0, dy_box = 0.0;
		int inside = 0;
		long i, n = lp->count;
		double const *xy = lp->xy;

		if (u < lp->min_x) dx_box = lp->min_x - u;
		else if (u > lp->max_x) dx_box = u - lp->max_x;
		if (v < lp->min_y) dy_box = lp->min_y - v;
		else if (v > lp->max_y) dy_box = v - lp->max_y;

		if ((dx_box > 0.0 || dy_box > 0.0) && (dx_box * dx_box + dy_box * dy_box >= min_d2))
			continue;

		for (i = 0; i < n; i++)
		{
			long j = (i + 1L < n) ? (i + 1L) : 0L;
			double x0 = xy[i * 2 + 0], y0 = xy[i * 2 + 1];
			double x1 = xy[j * 2 + 0], y1 = xy[j * 2 + 1];
			int on_border;

			if (dx_box == 0.0 && dy_box == 0.0)
			{
				if (((y0 > v) != (y1 > v)) &&
					(u < (x1 - x0) * (v - y0) / (y1 - y0) + x0))
				{
					inside = !inside;
				}
			}

			/* Image-border edges are clamped in EDT; skip them for interior distance */
			on_border = ((x0 <= 0.01 && x1 <= 0.01) || (x0 >= 511.99 && x1 >= 511.99) ||
				(y0 <= 0.01 && y1 <= 0.01) || (y0 >= 511.99 && y1 >= 511.99));
			if (!on_border)
			{
				double ex = x1 - x0;
				double ey = y1 - y0;
				double wx = u - x0;
				double wy = v - y0;
				double ee = ex * ex + ey * ey;
				double t = (ee > 1e-20) ? chief_clamp((wx * ex + wy * ey) / ee, 0.0, 1.0) : 0.0;
				double rx = wx - ex * t;
				double ry = wy - ey * t;
				double d2 = rx * rx + ry * ry;

				if (d2 < min_d2)
					min_d2 = d2;
			}
		}
		if (inside)
			inside_any = 1;
	}
	{
		double dist = sqrt(min_d2);
		double sd = inside_any ? -dist : dist;

		return chief_clamp(sd, -12.7, 12.8);
	}
}

/* ---------- generic K-D tree (3D and 5D) */

struct chief_kdtree
{
	int dim;
	long count;
	double const *pts; /* dim * count */
	long *order;
	int *split_axis;
	double *split_val;
	long *left_child;
	long *right_child;
	long *start_idx;
	long *end_idx;
	long node_count;
	long node_cap;
};

static void chief_kdtree_free(struct chief_kdtree *kd)
{
	if (!kd)
		return;
	chief_free(kd->order);
	chief_free(kd->split_axis);
	chief_free(kd->split_val);
	chief_free(kd->left_child);
	chief_free(kd->right_child);
	chief_free(kd->start_idx);
	chief_free(kd->end_idx);
	memset(kd, 0, sizeof(*kd));
}

static long chief_kd_partition(
	struct chief_kdtree *kd,
	long lo,
	long hi,
	int axis,
	double pivot_val)
{
	long i = lo, j = hi - 1L;
	int dim = kd->dim;

	while (i <= j)
	{
		while (i <= j && kd->pts[kd->order[i] * dim + axis] < pivot_val)
			i++;
		while (i <= j && kd->pts[kd->order[j] * dim + axis] >= pivot_val)
			j--;
		if (i < j)
		{
			long tmp = kd->order[i];
			kd->order[i] = kd->order[j];
			kd->order[j] = tmp;
			i++;
			j--;
		}
	}
	return i;
}

static long chief_kd_build_rec(struct chief_kdtree *kd, long lo, long hi)
{
	long nid = kd->node_count++;
	long n = hi - lo;
	int dim = kd->dim;
	int best_axis = 0;
	double best_span = -1.0;
	double best_mid = 0.0;
	int d;
	long i, mid;

	kd->start_idx[nid] = lo;
	kd->end_idx[nid] = hi;
	kd->left_child[nid] = -1L;
	kd->right_child[nid] = -1L;
	kd->split_axis[nid] = -1;
	kd->split_val[nid] = 0.0;

	if (n <= 16L)
		return nid;

	for (d = 0; d < dim; d++)
	{
		double mn = kd->pts[kd->order[lo] * dim + d];
		double mx = mn;

		for (i = lo + 1L; i < hi; i++)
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

	mid = chief_kd_partition(kd, lo, hi, best_axis, best_mid);
	if (mid <= lo || mid >= hi)
		return nid;

	kd->split_axis[nid] = best_axis;
	kd->split_val[nid] = best_mid;
	kd->left_child[nid] = chief_kd_build_rec(kd, lo, mid);
	kd->right_child[nid] = chief_kd_build_rec(kd, mid, hi);
	return nid;
}

static int chief_kdtree_build(struct chief_kdtree *kd, double const *pts, long count, int dim)
{
	long i;

	memset(kd, 0, sizeof(*kd));
	if (!pts || count <= 0 || dim <= 0)
		return 0;
	kd->dim = dim;
	kd->count = count;
	kd->pts = pts;
	kd->node_cap = count * 2L + 4L;
	kd->order = (long *)malloc((size_t)count * sizeof(long));
	kd->split_axis = (int *)malloc((size_t)kd->node_cap * sizeof(int));
	kd->split_val = (double *)malloc((size_t)kd->node_cap * sizeof(double));
	kd->left_child = (long *)malloc((size_t)kd->node_cap * sizeof(long));
	kd->right_child = (long *)malloc((size_t)kd->node_cap * sizeof(long));
	kd->start_idx = (long *)malloc((size_t)kd->node_cap * sizeof(long));
	kd->end_idx = (long *)malloc((size_t)kd->node_cap * sizeof(long));
	if (!kd->order || !kd->split_axis || !kd->split_val ||
		!kd->left_child || !kd->right_child || !kd->start_idx || !kd->end_idx)
	{
		chief_kdtree_free(kd);
		return 0;
	}
	for (i = 0; i < count; i++)
		kd->order[i] = i;
	chief_kd_build_rec(kd, 0L, count);
	return 1;
}

struct chief_knn_state
{
	double const *query;
	int k;
	int found;
	long *ids;
	double *d2s;
	double worst_d2;
};

static void chief_knn_insert(struct chief_knn_state *st, long id, double d2)
{
	int pos;

	if (st->found < st->k)
	{
		pos = st->found++;
	}
	else if (d2 < st->d2s[st->k - 1])
	{
		pos = st->k - 1;
	}
	else
	{
		return;
	}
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

static void chief_kd_knn_rec(struct chief_kdtree const *kd, long nid, struct chief_knn_state *st)
{
	int axis = kd->split_axis[nid];
	int dim = kd->dim;

	if (axis < 0)
	{
		long i, lo = kd->start_idx[nid], hi = kd->end_idx[nid];

		for (i = lo; i < hi; i++)
		{
			long idx = kd->order[i];
			double const *p = &kd->pts[idx * dim];
			double d2 = 0.0;
			int d;

			for (d = 0; d < dim; d++)
			{
				double diff = st->query[d] - p[d];
				d2 += diff * diff;
			}
			if (st->found < st->k || d2 < st->worst_d2)
				chief_knn_insert(st, idx, d2);
		}
		return;
	}
	{
		double diff = st->query[axis] - kd->split_val[nid];
		long first = (diff < 0.0) ? kd->left_child[nid] : kd->right_child[nid];
		long second = (diff < 0.0) ? kd->right_child[nid] : kd->left_child[nid];

		if (first >= 0)
			chief_kd_knn_rec(kd, first, st);
		if (second >= 0 && (st->found < st->k || diff * diff < st->worst_d2))
			chief_kd_knn_rec(kd, second, st);
	}
}

static int chief_kdtree_knn(
	struct chief_kdtree const *kd,
	double const *query,
	int k,
	long *out_ids,
	double *out_d2)
{
	struct chief_knn_state st;

	st.query = query;
	st.k = (k > (int)kd->count) ? (int)kd->count : k;
	st.found = 0;
	st.ids = out_ids;
	st.d2s = out_d2;
	st.worst_d2 = DBL_MAX;
	if (st.k <= 0 || kd->node_count <= 0)
		return 0;
	chief_kd_knn_rec(kd, 0L, &st);
	return st.found;
}

/* ---------- analytic deformation field formulas (build_lods.py) */

static double chief_join_smooth(double a, double b, double r)
{
	double m = chief_min(a, b);
	double h = chief_max(r - fabs(a - b), 0.0);

	return m - (h * h) / (4.0 * r);
}

static double chief_crown_margin(double x, double y)
{
	double ay = fabs(y);
	double d0 = (x + 8.2 + 0.39 * (ay - 18.1)) / chief_hypot(1.0, 0.39);
	double d1 = chief_join_smooth(d0, ay - 17.7, 3.4);
	double d2 = chief_join_smooth(d1, (ay - 17.7 - 0.39 * (x - 7.0)) / chief_hypot(1.0, 0.39), 2.25);

	return chief_join_smooth(d2, (ay - 19.6 - 1.07 * (x - 12.0)) / chief_hypot(1.0, 1.07), 2.9);
}

static double chief_crown_drop(double x, double y, double z)
{
	double d = chief_crown_margin(x, y);
	double mouth = chief_smooth((32.2 + 0.068 * x - fabs(y)) / 5.3) * chief_smooth((z - 687.0) / 7.0);
	double bump_t = (d + 0.65) / 1.14;

	return mouth * (2.36 * chief_smooth((d + 0.55) / 3.65) - 0.22 * exp(-(bump_t * bump_t)));
}

static double chief_waist_roll(double d, double w)
{
	double v = d / w;
	double base = 1.0 - v * v;

	return chief_pow_pos(base, 1.51) * (1.0 + 0.18 * v);
}

static void chief_waist_displace(double const p[3], double out[3])
{
	double x = p[0], y = p[1], z = p[2];
	double r = chief_max(1.0, chief_hypot(x, y));
	double c = x / r;
	double sy = y / r;
	double side = sy * sy;
	double flank = chief_smooth((0.86 - c) / 0.84);
	double h = z - 453.3;
	double lobes = 2.51 * chief_waist_roll(h + 10.9, 6.93)
		+ 2.77 * chief_waist_roll(h, 7.16)
		+ 2.2 * chief_waist_roll(h - 10.9, 7.88);
	double lower = 422.0 + 16.2 * side;
	double upper = 476.8 - 3.0 * side;
	double gate = chief_smooth((x + 16.0) / 30.0)
		* chief_smooth((z - lower) / 8.3)
		* chief_smooth((upper - z) / 12.5);
	double target = 51.6 + 0.052 * (z - 451.0) + 0.52 * side + 6.0 * side * side;
	double scale = gate * (target - r + lobes * (1.0 - 0.30 * flank));

	out[0] = (x / r) * scale;
	out[1] = (y / r) * scale;
	out[2] = 0.0;
}

static double chief_rim_lobe(double s)
{
	return chief_pow_pos(1.0 - s * s, 1.36) * (1.0 + 0.21 * s);
}

static double chief_collar_lip(double s, double center, double w)
{
	double d = (s - center) / w;

	return chief_pow_pos(1.0 - d * d, 1.36) * (1.0 + 0.27 * d);
}

static double chief_collar_ridges(double s)
{
	return 2.83 * chief_collar_lip(s, 11.0, 8.0)
		+ 3.62 * chief_collar_lip(s, -4.9, 8.95)
		+ 3.9 * chief_collar_lip(s, -22.4, 10.2);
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
			+ 2.9 * chief_rim_lobe(elbow / 6.7)
			+ 2.25 * chief_rim_lobe((elbow - 11.6) / 7.1);
		double w = 1.32 * chief_rim_lobe((wrist + 4.1) / 5.1)
			+ 1.71 * chief_rim_lobe((wrist - 4.2) / 4.9);

		*out_h = e + w;
		*out_mask = chief_max(chief_window(z, 427.0, 486.0, 10.0), chief_window(z, 348.0, 381.0, 7.0));
	}
	else if (tag_plus_30 == 34)
	{
		double da = a - 37.0;
		double s = z - 385.0 - 0.79 * da + 0.004 * da * da + 0.04 * x;

		*out_h = 2.28 * chief_rim_lobe((s + 6.8) / 7.9)
			+ 2.64 * chief_rim_lobe((s - 6.8) / 8.0);
		*out_mask = chief_window(a, 10.0, 77.0, 12.0) * chief_window(z, 348.0, 431.0, 12.0);
	}
	else if (tag_plus_30 == 45)
	{
		double dz = z - 542.0;
		double s = a - 72.0 - 0.0029 * dz * dz + 0.082 * x;

		*out_h = 1.9 * chief_rim_lobe((s + 4.5) / 5.5)
			+ 2.15 * chief_rim_lobe((s - 5.3) / 6.0);
		*out_mask = chief_window(a, 54.0, 96.0, 10.0) * chief_window(z, 491.0, 598.0, 21.0);
	}
	else if (tag_plus_30 == 33)
	{
		double da = a - 68.0;
		double s = z - 224.0 + 0.21 * x - 0.0031 * da * da;

		*out_h = 2.45 * chief_rim_lobe((s + 14.0) / 8.0)
			+ 3.05 * chief_rim_lobe(s / 8.2)
			+ 2.54 * chief_rim_lobe((s - 14.0) / 8.5);
		*out_mask = chief_window(z, 193.0, 258.0, 11.0);
	}
	else if (tag_plus_30 == 30)
	{
		double da = a - 87.0;
		double s = z - 79.0 + 0.11 * x - 0.0029 * da * da;

		*out_h = 2.1 * chief_rim_lobe((s + 6.7) / 8.0)
			+ 2.53 * chief_rim_lobe((s - 6.6) / 7.6);
		*out_mask = chief_window(z, 57.0, 105.0, 10.0);
	}
	else
	{
		*out_h = 0.0;
		*out_mask = 0.0;
	}
}

/* ---------- position welding & edge hashing */

struct chief_pos_bucket
{
	long pos_idx;
	long next;
};

static unsigned long chief_hash_pos_key(long kx, long ky, long kz)
{
	unsigned long h = 2166136261UL;

	h = (h ^ (unsigned long)kx) * 16777619UL;
	h = (h ^ (unsigned long)ky) * 16777619UL;
	h = (h ^ (unsigned long)kz) * 16777619UL;
	return h;
}

static long chief_quant_mm(double x)
{
	return (long)floor(x * 1e5 + 0.5);
}

/* Weld vertices with identical positions (within 1e-6 mm). Returns unique count. */
static long chief_weld_positions(
	struct chief_vert const *verts,
	long vcount,
	long *out_ix,
	double *out_pos /* 3 * vcount capacity */)
{
	unsigned long hcap = 64UL;
	unsigned long mask;
	long *head = NULL;
	long *next = NULL;
	long i, npos = 0;

	while (hcap < (unsigned long)vcount * 2UL)
		hcap <<= 1;
	mask = hcap - 1UL;
	head = (long *)malloc(hcap * sizeof(long));
	next = (long *)malloc((size_t)vcount * sizeof(long));
	if (!head || !next)
	{
		chief_free(head);
		chief_free(next);
		return -1L;
	}
	for (i = 0; i < (long)hcap; i++)
		head[i] = -1L;

	for (i = 0; i < vcount; i++)
	{
		double px = verts[i].p[0], py = verts[i].p[1], pz = verts[i].p[2];
		long kx = chief_quant_mm(px);
		long ky = chief_quant_mm(py);
		long kz = chief_quant_mm(pz);
		long found = -1L;
		int dx, dy, dz;

		for (dx = -1; dx <= 1 && found < 0; dx++)
		{
			for (dy = -1; dy <= 1 && found < 0; dy++)
			{
				for (dz = -1; dz <= 1 && found < 0; dz++)
				{
					unsigned long slot = chief_hash_pos_key(kx + dx, ky + dy, kz + dz) & mask;
					long cur = head[slot];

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
			out_ix[i] = found;
		}
		else
		{
			unsigned long slot = chief_hash_pos_key(kx, ky, kz) & mask;

			out_pos[npos * 3 + 0] = px;
			out_pos[npos * 3 + 1] = py;
			out_pos[npos * 3 + 2] = pz;
			out_ix[i] = npos;
			next[npos] = head[slot];
			head[slot] = npos;
			npos++;
		}
	}

	chief_free(head);
	chief_free(next);
	return npos;
}

struct chief_edge_slot
{
	long lo;
	long hi;
	long count;
	long votes;
	long he0;
	long he1;
	long mid_vert;
};

static unsigned long chief_edge_hash(long lo, long hi)
{
	return ((unsigned long)lo * 73856093UL) ^ ((unsigned long)hi * 19349663UL);
}

static long chief_edge_find_or_insert(
	struct chief_edge_slot *table,
	unsigned long mask,
	long a,
	long b,
	int *out_is_new)
{
	long lo = (a < b) ? a : b;
	long hi = (a < b) ? b : a;
	unsigned long slot = chief_edge_hash(lo, hi) & mask;

	for (;;)
	{
		if (table[slot].count == 0)
		{
			table[slot].lo = lo;
			table[slot].hi = hi;
			table[slot].count = 0;
			table[slot].votes = 0;
			table[slot].he0 = -1L;
			table[slot].he1 = -1L;
			table[slot].mid_vert = -1L;
			if (out_is_new)
				*out_is_new = 1;
			return (long)slot;
		}
		if (table[slot].lo == lo && table[slot].hi == hi)
		{
			if (out_is_new)
				*out_is_new = 0;
			return (long)slot;
		}
		slot = (slot + 1UL) & mask;
	}
}

/* ---------- selective 5-pass refinement (asset_optimizer/__init__.py::refine) */

struct chief_shell_mesh
{
	struct chief_vert *verts;
	long vcount;
	long *faces;        /* 3 * tcount */
	long *source_faces; /* tcount */
	unsigned char *tags;/* tcount (chart ID 0..25) */
	unsigned char *ids; /* tcount (tags + 30, or 0 on helmet) */
	long tcount;
	double min_area_ratio;
	long displaced_positions;
};

static void chief_shell_free(struct chief_shell_mesh *m)
{
	if (!m)
		return;
	chief_free(m->verts);
	chief_free(m->faces);
	chief_free(m->source_faces);
	chief_free(m->tags);
	chief_free(m->ids);
	memset(m, 0, sizeof(*m));
}

static int chief_select_edge(
	struct chief_vert const *va,
	struct chief_vert const *vb,
	struct chief_tier_config const *cfg,
	struct chief_plates_sdf const *plates)
{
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
			double w_s1_hd = 0.5 * (chief_vert_bone_weight(va, 6) + chief_vert_bone_weight(vb, 6)
				+ chief_vert_bone_weight(va, 12) + chief_vert_bone_weight(vb, 12));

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

			if (span > thresh)
			{
				if (chief_clearance(plates, mu, mv) > -1.3)
					return 1;
			}
		}
	}
	return 0;
}

static int chief_refine_shell(
	struct chief_vert const *in_verts,
	long in_vcount,
	long const *in_faces,
	long in_tcount,
	struct chief_tier_config const *cfg,
	struct chief_plates_sdf const *plates,
	struct chief_vert **out_verts,
	long *out_vcount,
	long **out_faces,
	long *out_tcount,
	long **out_source_faces)
{
	struct chief_vert *verts = NULL;
	long *faces = NULL;
	long *sources = NULL;
	long vcount = in_vcount;
	long tcount = in_tcount;
	long i;
	int step;

	verts = (struct chief_vert *)malloc((size_t)vcount * sizeof(*verts));
	faces = (long *)malloc((size_t)tcount * 3UL * sizeof(long));
	sources = (long *)malloc((size_t)tcount * sizeof(long));
	if (!verts || !faces || !sources)
	{
		chief_free(verts);
		chief_free(faces);
		chief_free(sources);
		return 0;
	}
	memcpy(verts, in_verts, (size_t)vcount * sizeof(*verts));
	memcpy(faces, in_faces, (size_t)tcount * 3UL * sizeof(long));
	for (i = 0; i < tcount; i++)
		sources[i] = i;

	for (step = 0; step < 5; step++)
	{
		long *weld_ix = NULL;
		double *weld_pos = NULL;
		unsigned char *cand = NULL;
		unsigned char *split = NULL;
		long *he_geo_slot = NULL;
		struct chief_edge_slot *geo_tbl = NULL;
		struct chief_edge_slot *vert_tbl = NULL;
		long *mid_idx = NULL;
		unsigned long geo_cap = 64UL, geo_mask;
		unsigned long vert_cap = 64UL, vert_mask;
		long fi, e, split_count = 0, new_verts = 0;
		long new_tcount;
		struct chief_vert *next_verts = NULL;
		long *next_faces = NULL;
		long *next_sources = NULL;
		long out_fi = 0;

		while (geo_cap < (unsigned long)tcount * 6UL)
			geo_cap <<= 1;
		geo_mask = geo_cap - 1UL;

		weld_ix = (long *)malloc((size_t)vcount * sizeof(long));
		weld_pos = (double *)malloc((size_t)vcount * 3UL * sizeof(double));
		cand = (unsigned char *)calloc((size_t)tcount * 3UL, 1);
		split = (unsigned char *)calloc((size_t)tcount * 3UL, 1);
		he_geo_slot = (long *)malloc((size_t)tcount * 3UL * sizeof(long));
		geo_tbl = (struct chief_edge_slot *)calloc(geo_cap, sizeof(*geo_tbl));
		if (!weld_ix || !weld_pos || !cand || !split || !he_geo_slot || !geo_tbl)
		{
			chief_free(weld_ix); chief_free(weld_pos); chief_free(cand);
			chief_free(split); chief_free(he_geo_slot); chief_free(geo_tbl);
			chief_free(verts); chief_free(faces); chief_free(sources);
			return 0;
		}

		if (chief_weld_positions(verts, vcount, weld_ix, weld_pos) < 0)
		{
			chief_free(weld_ix); chief_free(weld_pos); chief_free(cand);
			chief_free(split); chief_free(he_geo_slot); chief_free(geo_tbl);
			chief_free(verts); chief_free(faces); chief_free(sources);
			return 0;
		}

		for (fi = 0; fi < tcount; fi++)
		{
			for (e = 0; e < 3; e++)
			{
				long va = faces[fi * 3 + e];
				long vb = faces[fi * 3 + ((e + 1) % 3)];
				long wa = weld_ix[va];
				long wb = weld_ix[vb];
				long he = fi * 3 + e;
				long slot = chief_edge_find_or_insert(geo_tbl, geo_mask, wa, wb, NULL);
				short mn0, mn1;
				double mw0, mw1;
				int sel = 0;

				if (chief_skin_midpoint(&verts[va], &verts[vb], &mn0, &mw0, &mn1, &mw1) <= 2)
					sel = chief_select_edge(&verts[va], &verts[vb], cfg, plates);

				cand[he] = (unsigned char)sel;
				he_geo_slot[he] = slot;
				if (geo_tbl[slot].count == 0)
					geo_tbl[slot].he0 = he;
				else if (geo_tbl[slot].count == 1)
					geo_tbl[slot].he1 = he;
				geo_tbl[slot].count++;
				geo_tbl[slot].votes += sel;
			}
		}

		/* Resolve geometric edge splits & check seam weight consistency */
		for (fi = 0; fi < tcount; fi++)
		{
			for (e = 0; e < 3; e++)
			{
				long he = fi * 3 + e;
				struct chief_edge_slot const *es = &geo_tbl[he_geo_slot[he]];

				if (es->count == 2 && es->votes == 2)
				{
					long h0 = es->he0, h1 = es->he1;
					long f0 = h0 / 3, e0 = h0 % 3;
					long f1 = h1 / 3, e1 = h1 % 3;
					long a0 = faces[f0 * 3 + e0], b0 = faces[f0 * 3 + ((e0 + 1) % 3)];
					long a1 = faces[f1 * 3 + e1], b1 = faces[f1 * 3 + ((e1 + 1) % 3)];

					if (weld_ix[a0] > weld_ix[b0]) { long tmp = a0; a0 = b0; b0 = tmp; }
					if (weld_ix[a1] > weld_ix[b1]) { long tmp = a1; a1 = b1; b1 = tmp; }
					if (chief_skin_equal(&verts[a0], &verts[a1]) &&
						chief_skin_equal(&verts[b0], &verts[b1]))
					{
						split[he] = 1;
						split_count++;
					}
				}
			}
		}

		if (split_count == 0)
		{
			chief_free(weld_ix); chief_free(weld_pos); chief_free(cand);
			chief_free(split); chief_free(he_geo_slot); chief_free(geo_tbl);
			break;
		}

		while (vert_cap < (unsigned long)split_count * 4UL)
			vert_cap <<= 1;
		vert_mask = vert_cap - 1UL;
		vert_tbl = (struct chief_edge_slot *)calloc(vert_cap, sizeof(*vert_tbl));
		mid_idx = (long *)malloc((size_t)tcount * 3UL * sizeof(long));
		if (!vert_tbl || !mid_idx)
		{
			chief_free(vert_tbl); chief_free(mid_idx);
			chief_free(weld_ix); chief_free(weld_pos); chief_free(cand);
			chief_free(split); chief_free(he_geo_slot); chief_free(geo_tbl);
			chief_free(verts); chief_free(faces); chief_free(sources);
			return 0;
		}

		for (fi = 0; fi < tcount; fi++)
		{
			for (e = 0; e < 3; e++)
			{
				long he = fi * 3 + e;

				mid_idx[he] = -1L;
				if (!split[he])
					continue;
				{
					long va = faces[fi * 3 + e];
					long vb = faces[fi * 3 + ((e + 1) % 3)];
					int is_new = 0;
					long slot = chief_edge_find_or_insert(vert_tbl, vert_mask, va, vb, &is_new);

					if (is_new)
					{
						vert_tbl[slot].count = 1;
						vert_tbl[slot].mid_vert = vcount + new_verts;
						new_verts++;
					}
					mid_idx[he] = vert_tbl[slot].mid_vert;
				}
			}
		}

		new_tcount = tcount + split_count;
		if (vcount + new_verts > CHIEF_MAX_SHELL_VERTS || new_tcount > CHIEF_MAX_SHELL_TRIS)
		{
			chief_free(vert_tbl); chief_free(mid_idx);
			chief_free(weld_ix); chief_free(weld_pos); chief_free(cand);
			chief_free(split); chief_free(he_geo_slot); chief_free(geo_tbl);
			break;
		}

		next_verts = (struct chief_vert *)malloc((size_t)(vcount + new_verts) * sizeof(*next_verts));
		next_faces = (long *)malloc((size_t)new_tcount * 3UL * sizeof(long));
		next_sources = (long *)malloc((size_t)new_tcount * sizeof(long));
		if (!next_verts || !next_faces || !next_sources)
		{
			chief_free(next_verts); chief_free(next_faces); chief_free(next_sources);
			chief_free(vert_tbl); chief_free(mid_idx);
			chief_free(weld_ix); chief_free(weld_pos); chief_free(cand);
			chief_free(split); chief_free(he_geo_slot); chief_free(geo_tbl);
			chief_free(verts); chief_free(faces); chief_free(sources);
			return 0;
		}
		memcpy(next_verts, verts, (size_t)vcount * sizeof(*next_verts));

		/* Create midpoint vertices (raw linear average of n/t/b before final normalize,
		 * matching build_lods.py lines 84-86). */
		for (i = 0; i < (long)vert_cap; i++)
		{
			if (vert_tbl[i].count > 0)
			{
				struct chief_vert const *va = &verts[vert_tbl[i].lo];
				struct chief_vert const *vb = &verts[vert_tbl[i].hi];
				struct chief_vert *dst = &next_verts[vert_tbl[i].mid_vert];
				int k;

				for (k = 0; k < 3; k++)
				{
					dst->p[k] = 0.5 * (va->p[k] + vb->p[k]);
					dst->n[k] = 0.5 * (va->n[k] + vb->n[k]);
					dst->t[k] = 0.5 * (va->t[k] + vb->t[k]);
					dst->b[k] = 0.5 * (va->b[k] + vb->b[k]);
				}
				dst->uv[0] = 0.5 * (va->uv[0] + vb->uv[0]);
				dst->uv[1] = 0.5 * (va->uv[1] + vb->uv[1]);
				chief_skin_midpoint(va, vb, &dst->n0, &dst->w0, &dst->n1, &dst->w1);
			}
		}

		/* Canonical triangulation keeping original winding */
		for (fi = 0; fi < tcount; fi++)
		{
			int s0 = (int)split[fi * 3 + 0];
			int s1 = (int)split[fi * 3 + 1];
			int s2 = (int)split[fi * 3 + 2];
			int deg = s0 + s1 + s2;
			long src = sources[fi];

			if (deg == 0)
			{
				next_faces[out_fi * 3 + 0] = faces[fi * 3 + 0];
				next_faces[out_fi * 3 + 1] = faces[fi * 3 + 1];
				next_faces[out_fi * 3 + 2] = faces[fi * 3 + 2];
				next_sources[out_fi++] = src;
			}
			else
			{
				int start = 0;
				long a, b, c, ab, bc, ca;

				if (deg == 1)
					start = s0 ? 0 : (s1 ? 1 : 2);
				else if (deg == 2)
					start = (!s0) ? 0 : ((!s1) ? 1 : 2);
				else
					start = 0;

				a = faces[fi * 3 + start];
				b = faces[fi * 3 + ((start + 1) % 3)];
				c = faces[fi * 3 + ((start + 2) % 3)];
				ab = mid_idx[fi * 3 + start];
				bc = mid_idx[fi * 3 + ((start + 1) % 3)];
				ca = mid_idx[fi * 3 + ((start + 2) % 3)];

				if (deg == 1)
				{
					next_faces[out_fi * 3 + 0] = a;  next_faces[out_fi * 3 + 1] = ab; next_faces[out_fi * 3 + 2] = c;  next_sources[out_fi++] = src;
					next_faces[out_fi * 3 + 0] = ab; next_faces[out_fi * 3 + 1] = b;  next_faces[out_fi * 3 + 2] = c;  next_sources[out_fi++] = src;
				}
				else if (deg == 2)
				{
					next_faces[out_fi * 3 + 0] = a;  next_faces[out_fi * 3 + 1] = b;  next_faces[out_fi * 3 + 2] = bc; next_sources[out_fi++] = src;
					next_faces[out_fi * 3 + 0] = a;  next_faces[out_fi * 3 + 1] = bc; next_faces[out_fi * 3 + 2] = ca; next_sources[out_fi++] = src;
					next_faces[out_fi * 3 + 0] = ca; next_faces[out_fi * 3 + 1] = bc; next_faces[out_fi * 3 + 2] = c;  next_sources[out_fi++] = src;
				}
				else
				{
					next_faces[out_fi * 3 + 0] = a;  next_faces[out_fi * 3 + 1] = ab; next_faces[out_fi * 3 + 2] = ca; next_sources[out_fi++] = src;
					next_faces[out_fi * 3 + 0] = b;  next_faces[out_fi * 3 + 1] = bc; next_faces[out_fi * 3 + 2] = ab; next_sources[out_fi++] = src;
					next_faces[out_fi * 3 + 0] = c;  next_faces[out_fi * 3 + 1] = ca; next_faces[out_fi * 3 + 2] = bc; next_sources[out_fi++] = src;
					next_faces[out_fi * 3 + 0] = ab; next_faces[out_fi * 3 + 1] = bc; next_faces[out_fi * 3 + 2] = ca; next_sources[out_fi++] = src;
				}
			}
		}

		chief_free(vert_tbl); chief_free(mid_idx);
		chief_free(weld_ix); chief_free(weld_pos); chief_free(cand);
		chief_free(split); chief_free(he_geo_slot); chief_free(geo_tbl);
		chief_free(verts); chief_free(faces); chief_free(sources);

		verts = next_verts;
		faces = next_faces;
		sources = next_sources;
		vcount += new_verts;
		tcount = out_fi;
	}

	/* Normalize interpolated vertex normals & tangents after all passes */
	for (i = 0; i < vcount; i++)
	{
		v3_unit(verts[i].n);
		v3_unit(verts[i].t);
		v3_unit(verts[i].b);
	}

	*out_verts = verts;
	*out_vcount = vcount;
	*out_faces = faces;
	*out_tcount = tcount;
	*out_source_faces = sources;
	return 1;
}

/* ---------- geometric area-weighted normals aligned to reference normals */

static void chief_compute_geom_normals(
	double const *pos,
	long const *ix,
	long vcount,
	long const *faces,
	long tcount,
	struct chief_vert const *ref_verts,
	double *out_nrm /* 3 * vcount */)
{
	long i, fi;

	memset(out_nrm, 0, (size_t)vcount * 3UL * sizeof(double));
	for (fi = 0; fi < tcount; fi++)
	{
		long i0 = faces[fi * 3 + 0];
		long i1 = faces[fi * 3 + 1];
		long i2 = faces[fi * 3 + 2];
		double g[3], ravg[3];
		double s;
		int k;

		v3_tri_area(&pos[ix[i0] * 3], &pos[ix[i1] * 3], &pos[ix[i2] * 3], g);
		for (k = 0; k < 3; k++)
			ravg[k] = (ref_verts[i0].n[k] + ref_verts[i1].n[k] + ref_verts[i2].n[k]) / 3.0;
		s = chief_sign(v3_dot(g, ravg));
		for (k = 0; k < 3; k++)
		{
			double gk = g[k] * s;
			out_nrm[i0 * 3 + k] += gk;
			out_nrm[i1 * 3 + k] += gk;
			out_nrm[i2 * 3 + k] += gk;
		}
	}
	for (i = 0; i < vcount; i++)
		v3_unit(&out_nrm[i * 3]);
}

/* Helper: mark welded positions purely interior to faces matching chart_tag */
static void chief_mark_uniform_chart(
	unsigned char const *tags,
	long const *ff,
	long tcount,
	long npos,
	unsigned char chart_tag,
	unsigned char *out_sel)
{
	long fi;

	memset(out_sel, 0, (size_t)npos);
	for (fi = 0; fi < tcount; fi++)
	{
		if (tags[fi] == chart_tag)
		{
			out_sel[ff[fi * 3 + 0]] = 1;
			out_sel[ff[fi * 3 + 1]] = 1;
			out_sel[ff[fi * 3 + 2]] = 1;
		}
	}
	for (fi = 0; fi < tcount; fi++)
	{
		if (tags[fi] != chart_tag)
		{
			out_sel[ff[fi * 3 + 0]] = 0;
			out_sel[ff[fi * 3 + 1]] = 0;
			out_sel[ff[fi * 3 + 2]] = 0;
		}
	}
}

/* ---------- shared context (plates SDF, 10 poses, 5D chart transfer, visor poly) */

struct chief_build_ctx
{
	struct chief_plates_sdf plates;
	chief_mat4 poses[CHIEF_NUM_POSES][ACTOR_CHIEF_NODE_COUNT];
	double visor_coeff[CHIEF_VISOR_TERMS];
	struct chief_vert *g0_armor_verts;
	long g0_armor_vcount;
	long *g0_armor_faces;
	long g0_armor_tcount;
	unsigned char *g0_armor_tags;
	double *g0_kd5_pts;
	unsigned char *g0_kd5_tags;
	struct chief_kdtree g0_kd5;
	double head_unique_pts[124][3];
	int head_unique_valid;
};

static void chief_ctx_free(struct chief_build_ctx *ctx)
{
	if (!ctx)
		return;
	chief_plates_free(&ctx->plates);
	chief_kdtree_free(&ctx->g0_kd5);
	chief_free(ctx->g0_kd5_pts);
	chief_free(ctx->g0_kd5_tags);
	chief_free(ctx->g0_armor_verts);
	chief_free(ctx->g0_armor_faces);
	chief_free(ctx->g0_armor_tags);
	memset(ctx, 0, sizeof(*ctx));
}

/* Unpack a snapshot into chief_vert array in study mm (WU * 1000). */
static int chief_unpack_snapshot(
	struct actor_chief_part_snapshot const *snap,
	float uv_su,
	float uv_sv,
	struct chief_vert **out_verts,
	long **out_faces)
{
	struct chief_vert *verts;
	long *faces;
	long i;

	if (!snap || !snap->verts || !snap->tris || snap->vcount < 3 || snap->tcount <= 0)
		return 0;
	verts = (struct chief_vert *)malloc((size_t)snap->vcount * sizeof(*verts));
	faces = (long *)malloc((size_t)snap->tcount * 3UL * sizeof(long));
	if (!verts || !faces)
	{
		chief_free(verts);
		chief_free(faces);
		return 0;
	}
	for (i = 0; i < snap->vcount; i++)
	{
		struct model_vertex_uncompressed const *src = &snap->verts[i];
		struct chief_vert *dst = &verts[i];

		dst->p[0] = (double)src->position.x * 1000.0;
		dst->p[1] = (double)src->position.y * 1000.0;
		dst->p[2] = (double)src->position.z * 1000.0;
		dst->uv[0] = (double)src->texcoord.x * (double)uv_su;
		dst->uv[1] = (double)src->texcoord.y * (double)uv_sv;
		dst->n[0] = (double)src->normal.i;
		dst->n[1] = (double)src->normal.j;
		dst->n[2] = (double)src->normal.k;
		v3_unit(dst->n);
		dst->t[0] = (double)src->tangent.i;
		dst->t[1] = (double)src->tangent.j;
		dst->t[2] = (double)src->tangent.k;
		v3_unit(dst->t);
		dst->b[0] = (double)src->binormal.i;
		dst->b[1] = (double)src->binormal.j;
		dst->b[2] = (double)src->binormal.k;
		v3_unit(dst->b);
		chief_skin_canonicalize(src->nodes[0], (double)src->node_weights[0],
			src->nodes[1], (double)src->node_weights[1],
			&dst->n0, &dst->w0, &dst->n1, &dst->w1);
	}
	for (i = 0; i < snap->tcount * 3L; i++)
		faces[i] = (long)snap->tris[i];
	*out_verts = verts;
	*out_faces = faces;
	return 1;
}

static void chief_compute_uv_sha256(
	struct actor_chief_part_snapshot const *snap,
	float uv_su,
	float uv_sv,
	unsigned char out_digest[32])
{
	struct mcc_sha256 sha;
	long fi;

	if (snap->has_uv_sha256)
	{
		memcpy(out_digest, snap->uv_sha256, 32);
		return;
	}
	mcc_sha256_begin(&sha);
	for (fi = 0; fi < snap->tcount; fi++)
	{
		float uv6[6];
		int c;

		for (c = 0; c < 3; c++)
		{
			unsigned short vi = snap->tris[fi * 3 + c];
			uv6[c * 2 + 0] = snap->verts[vi].texcoord.x * uv_su * 512.0f;
			uv6[c * 2 + 1] = snap->verts[vi].texcoord.y * uv_sv * 512.0f;
		}
		mcc_sha256_add(&sha, uv6, (int)sizeof(uv6));
	}
	mcc_sha256_end(&sha, out_digest);
}

/* 20-term optical visor polynomial least-squares fit (parts.py lines 33-40) */
static void chief_visor_terms(double t, double z, double out[CHIEF_VISOR_TERMS])
{
	int i, j;

	for (i = 0; i < 5; i++)
	{
		double ci = cos((double)i * t);
		double zp = 1.0;

		for (j = 0; j < 4; j++)
		{
			out[i * 4 + j] = ci * zp;
			zp *= z;
		}
	}
}

static void chief_visor_skin(double const coeff[CHIEF_VISOR_TERMS], double t, double z, double out[3])
{
	double basis[CHIEF_VISOR_TERMS];
	double rho = 0.0;
	int k;

	chief_visor_terms(t, z, basis);
	for (k = 0; k < CHIEF_VISOR_TERMS; k++)
		rho += basis[k] * coeff[k];
	out[0] = rho * cos(t);
	out[1] = rho * sin(t);
	out[2] = 654.0 + 20.0 * z;
}

static int chief_solve_linear_20(double a[CHIEF_VISOR_TERMS][CHIEF_VISOR_TERMS],
	double b[CHIEF_VISOR_TERMS], double x[CHIEF_VISOR_TERMS])
{
	int i, j, k, piv;

	for (i = 0; i < CHIEF_VISOR_TERMS; i++)
	{
		double best = fabs(a[i][i]);
		piv = i;
		for (j = i + 1; j < CHIEF_VISOR_TERMS; j++)
		{
			double v = fabs(a[j][i]);
			if (v > best)
			{
				best = v;
				piv = j;
			}
		}
		if (best < 1e-18)
			return 0;
		if (piv != i)
		{
			double tmp;
			for (k = i; k < CHIEF_VISOR_TERMS; k++)
			{
				tmp = a[i][k]; a[i][k] = a[piv][k]; a[piv][k] = tmp;
			}
			tmp = b[i]; b[i] = b[piv]; b[piv] = tmp;
		}
		for (j = i + 1; j < CHIEF_VISOR_TERMS; j++)
		{
			double f = a[j][i] / a[i][i];
			for (k = i; k < CHIEF_VISOR_TERMS; k++)
				a[j][k] -= f * a[i][k];
			b[j] -= f * b[i];
		}
	}
	for (i = CHIEF_VISOR_TERMS - 1; i >= 0; i--)
	{
		double s = b[i];
		for (k = i + 1; k < CHIEF_VISOR_TERMS; k++)
			s -= a[i][k] * x[k];
		x[i] = s / a[i][i];
	}
	return 1;
}

static int chief_fit_visor_poly(
	struct actor_chief_part_snapshot const *visor_snap,
	double out_coeff[CHIEF_VISOR_TERMS])
{
	double ata[CHIEF_VISOR_TERMS][CHIEF_VISOR_TERMS];
	double atb[CHIEF_VISOR_TERMS];
	long vi;
	int r, c;

	if (!visor_snap || !visor_snap->verts || visor_snap->vcount < CHIEF_VISOR_TERMS)
		return 0;
	memset(ata, 0, sizeof(ata));
	memset(atb, 0, sizeof(atb));
	for (vi = 0; vi < visor_snap->vcount; vi++)
	{
		double x = (double)visor_snap->verts[vi].position.x * 1000.0;
		double y = (double)visor_snap->verts[vi].position.y * 1000.0;
		double z = ((double)visor_snap->verts[vi].position.z * 1000.0 - 654.0) / 20.0;
		double t = atan2(y, x);
		double rho = chief_hypot(x, y);
		double row[CHIEF_VISOR_TERMS];

		chief_visor_terms(t, z, row);
		for (r = 0; r < CHIEF_VISOR_TERMS; r++)
		{
			atb[r] += row[r] * rho;
			for (c = 0; c < CHIEF_VISOR_TERMS; c++)
				ata[r][c] += row[r] * row[c];
		}
	}
	return chief_solve_linear_20(ata, atb, out_coeff);
}

static int chief_cmp_vec3_lex(void const *pa, void const *pb)
{
	double const *a = (double const *)pa;
	double const *b = (double const *)pb;
	int k;

	for (k = 0; k < 3; k++)
	{
		if (a[k] < b[k]) return -1;
		if (a[k] > b[k]) return 1;
	}
	return 0;
}

static int chief_extract_head_unique_pts(struct chief_build_ctx *ctx)
{
	double *tmp;
	long i, cnt = 0, uniq = 0;

	tmp = (double *)malloc((size_t)ctx->g0_armor_vcount * 3UL * sizeof(double));
	if (!tmp)
		return 0;
	for (i = 0; i < ctx->g0_armor_vcount; i++)
	{
		if (chief_vert_bone_weight(&ctx->g0_armor_verts[i], 12) > 0.99)
		{
			tmp[cnt * 3 + 0] = ctx->g0_armor_verts[i].p[0];
			tmp[cnt * 3 + 1] = ctx->g0_armor_verts[i].p[1];
			tmp[cnt * 3 + 2] = ctx->g0_armor_verts[i].p[2];
			cnt++;
		}
	}
	qsort(tmp, (size_t)cnt, 3UL * sizeof(double), chief_cmp_vec3_lex);
	for (i = 0; i < cnt; i++)
	{
		if (uniq == 0 ||
			fabs(tmp[i * 3 + 0] - tmp[(i - 1) * 3 + 0]) > 1e-6 ||
			fabs(tmp[i * 3 + 1] - tmp[(i - 1) * 3 + 1]) > 1e-6 ||
			fabs(tmp[i * 3 + 2] - tmp[(i - 1) * 3 + 2]) > 1e-6)
		{
			if (uniq < 124)
			{
				ctx->head_unique_pts[uniq][0] = tmp[i * 3 + 0];
				ctx->head_unique_pts[uniq][1] = tmp[i * 3 + 1];
				ctx->head_unique_pts[uniq][2] = tmp[i * 3 + 2];
			}
			uniq++;
		}
	}
	chief_free(tmp);
	ctx->head_unique_valid = (uniq == 124) ? 1 : 0;
	return ctx->head_unique_valid;
}

static int chief_ctx_init(struct chief_build_ctx *ctx, struct actor_chief_input const *input)
{
	unsigned char digest[32];
	double pivots[ACTOR_CHIEF_NODE_COUNT][3];
	long i, fi, rle_pos;

	memset(ctx, 0, sizeof(*ctx));
	if (!input || input->node_count != ACTOR_CHIEF_NODE_COUNT)
		return 0;

	/* Verify exact 19-node bip01 skeleton */
	for (i = 0; i < ACTOR_CHIEF_NODE_COUNT; i++)
	{
		if (!chief_stricmp_ascii(input->node_names[i], g_chief_expected_nodes[i]))
			return 0;
		pivots[i][0] = (double)input->node_pivots[i][0];
		pivots[i][1] = (double)input->node_pivots[i][1];
		pivots[i][2] = (double)input->node_pivots[i][2];
	}

	/* Verify geo[0] armor SHA-256 fingerprint */
	if (input->geo0_armor.tcount != 1880L)
		return 0;
	chief_compute_uv_sha256(&input->geo0_armor, input->uv_scale_u, input->uv_scale_v, digest);
	if (memcmp(digest, g_chief_expected_sha256, 32) != 0)
		return 0;

	if (!chief_plates_init(&ctx->plates))
		return 0;
	chief_build_10_poses(pivots, ctx->poses);
	if (!chief_fit_visor_poly(&input->geo0_visor, ctx->visor_coeff))
	{
		chief_ctx_free(ctx);
		return 0;
	}
	if (!chief_unpack_snapshot(&input->geo0_armor, input->uv_scale_u, input->uv_scale_v,
			&ctx->g0_armor_verts, &ctx->g0_armor_faces))
	{
		chief_ctx_free(ctx);
		return 0;
	}
	ctx->g0_armor_vcount = input->geo0_armor.vcount;
	ctx->g0_armor_tcount = input->geo0_armor.tcount;

	/* Expand retail.json RLE armor_face_ranges */
	ctx->g0_armor_tags = (unsigned char *)malloc((size_t)ctx->g0_armor_tcount);
	if (!ctx->g0_armor_tags)
	{
		chief_ctx_free(ctx);
		return 0;
	}
	rle_pos = 0;
	for (i = 0; i < (long)(sizeof(g_chief_armor_rle) / sizeof(g_chief_armor_rle[0])); i++)
	{
		long cnt = (long)g_chief_armor_rle[i][0];
		unsigned char ch = g_chief_armor_rle[i][1];
		long k;

		for (k = 0; k < cnt && rle_pos < ctx->g0_armor_tcount; k++)
			ctx->g0_armor_tags[rle_pos++] = ch;
	}
	if (rle_pos != ctx->g0_armor_tcount)
	{
		chief_ctx_free(ctx);
		return 0;
	}

	if (!chief_extract_head_unique_pts(ctx))
	{
		chief_ctx_free(ctx);
		return 0;
	}

	/* Build 5D KD-tree (u*512, v*512, x*0.34, y*0.34, z*0.34) for geo[2] chart transfer:
	 * 7 sample points per geo[0] face (3 corners + centroid + 3 edge midpoints). */
	{
		long n5 = ctx->g0_armor_tcount * 7L;

		ctx->g0_kd5_pts = (double *)malloc((size_t)n5 * 5UL * sizeof(double));
		ctx->g0_kd5_tags = (unsigned char *)malloc((size_t)n5);
		if (!ctx->g0_kd5_pts || !ctx->g0_kd5_tags)
		{
			chief_ctx_free(ctx);
			return 0;
		}
		for (fi = 0; fi < ctx->g0_armor_tcount; fi++)
		{
			double tri5[3][5];
			int c, d;
			unsigned char ch = ctx->g0_armor_tags[fi];

			for (c = 0; c < 3; c++)
			{
				struct chief_vert const *vc = &ctx->g0_armor_verts[ctx->g0_armor_faces[fi * 3 + c]];
				tri5[c][0] = vc->uv[0] * 512.0;
				tri5[c][1] = vc->uv[1] * 512.0;
				tri5[c][2] = vc->p[0] * 0.34;
				tri5[c][3] = vc->p[1] * 0.34;
				tri5[c][4] = vc->p[2] * 0.34;
			}
			for (c = 0; c < 3; c++)
			{
				long idx = fi * 7L + c;
				for (d = 0; d < 5; d++)
					ctx->g0_kd5_pts[idx * 5 + d] = tri5[c][d];
				ctx->g0_kd5_tags[idx] = ch;
			}
			/* Centroid */
			{
				long idx = fi * 7L + 3L;
				for (d = 0; d < 5; d++)
					ctx->g0_kd5_pts[idx * 5 + d] = (tri5[0][d] + tri5[1][d] + tri5[2][d]) / 3.0;
				ctx->g0_kd5_tags[idx] = ch;
			}
			/* 3 edge midpoints */
			for (c = 0; c < 3; c++)
			{
				long idx = fi * 7L + 4L + c;
				int cn = (c + 1) % 3;
				for (d = 0; d < 5; d++)
					ctx->g0_kd5_pts[idx * 5 + d] = 0.5 * (tri5[c][d] + tri5[cn][d]);
				ctx->g0_kd5_tags[idx] = ch;
			}
		}
		if (!chief_kdtree_build(&ctx->g0_kd5, ctx->g0_kd5_pts, n5, 5))
		{
			chief_ctx_free(ctx);
			return 0;
		}
	}
	return 1;
}

static int chief_transfer_charts_5d(
	struct chief_build_ctx const *ctx,
	struct chief_vert const *verts,
	long const *faces,
	long tcount,
	unsigned char **out_tags)
{
	unsigned char *tags = (unsigned char *)malloc((size_t)tcount);
	long fi;

	if (!tags)
		return 0;
	for (fi = 0; fi < tcount; fi++)
	{
		double pts[4][5];
		double votes[CHIEF_NUM_CHARTS];
		int c, d, best_ch = 0;
		double best_v = -1.0;

		memset(votes, 0, sizeof(votes));
		for (c = 0; c < 3; c++)
		{
			struct chief_vert const *vc = &verts[faces[fi * 3 + c]];
			pts[c][0] = vc->uv[0] * 512.0;
			pts[c][1] = vc->uv[1] * 512.0;
			pts[c][2] = vc->p[0] * 0.34;
			pts[c][3] = vc->p[1] * 0.34;
			pts[c][4] = vc->p[2] * 0.34;
		}
		for (d = 0; d < 5; d++)
			pts[3][d] = (pts[0][d] + pts[1][d] + pts[2][d]) / 3.0;

		for (c = 0; c < 4; c++)
		{
			long ids[4];
			double d2s[4];
			int got = chief_kdtree_knn(&ctx->g0_kd5, pts[c], 4, ids, d2s);
			double mul = (c == 3) ? 1.5 : 1.0;
			int j;

			for (j = 0; j < got; j++)
			{
				double dist = sqrt(d2s[j]);
				votes[ctx->g0_kd5_tags[ids[j]]] += mul / (0.5 + dist);
			}
		}
		for (c = 0; c < CHIEF_NUM_CHARTS; c++)
		{
			if (votes[c] > best_v)
			{
				best_v = votes[c];
				best_ch = c;
			}
		}
		tags[fi] = (unsigned char)best_ch;
	}
	*out_tags = tags;
	return 1;
}

/* ---------- build shell for one tier (build_lods.py::build) */

static int chief_build_shell(
	struct chief_build_ctx const *ctx,
	struct actor_chief_input const *input,
	int tier,
	struct chief_shell_mesh *out)
{
	struct chief_tier_config const *cfg = &g_chief_tier_configs[tier];
	struct chief_vert *src_verts = NULL;
	long *src_faces = NULL;
	unsigned char *src_tags = NULL;
	int own_src = 0;
	long src_vcount = 0, src_tcount = 0;

	struct chief_vert *verts = NULL;
	long *faces = NULL;
	long *source_faces = NULL;
	unsigned char *tags = NULL;
	unsigned char *ids = NULL;
	long vcount = 0, tcount = 0;

	long *ix = NULL;
	double *pos = NULL;
	double *dst = NULL;
	double *delta = NULL;
	long *ff = NULL;
	unsigned char *fixed = NULL;
	double *skin_dist = NULL;
	unsigned char *waist_sel = NULL;
	unsigned char *sel_buf = NULL;
	double *posed_pos = NULL;
	double *orig_vn = NULL;
	double *n0 = NULL;
	double *n1 = NULL;
	long npos = 0;
	long i, fi;
	double min_ratio = 1.0;
	long displaced_positions = 0;
	int ok = 0;

	memset(out, 0, sizeof(*out));
	if (tier <= 2)
	{
		src_verts = ctx->g0_armor_verts;
		src_vcount = ctx->g0_armor_vcount;
		src_faces = ctx->g0_armor_faces;
		src_tcount = ctx->g0_armor_tcount;
		src_tags = ctx->g0_armor_tags;
		own_src = 0;
	}
	else
	{
		if (!chief_unpack_snapshot(&input->geo2_armor, input->uv_scale_u, input->uv_scale_v,
				&src_verts, &src_faces))
		{
			return 0;
		}
		src_vcount = input->geo2_armor.vcount;
		src_tcount = input->geo2_armor.tcount;
		if (!chief_transfer_charts_5d(ctx, src_verts, src_faces, src_tcount, &src_tags))
		{
			chief_free(src_verts);
			chief_free(src_faces);
			return 0;
		}
		own_src = 1;
	}

	if (!chief_refine_shell(src_verts, src_vcount, src_faces, src_tcount, cfg, &ctx->plates,
			&verts, &vcount, &faces, &tcount, &source_faces))
	{
		goto cleanup;
	}

	tags = (unsigned char *)malloc((size_t)tcount);
	ids = (unsigned char *)malloc((size_t)tcount);
	ix = (long *)malloc((size_t)vcount * sizeof(long));
	pos = (double *)malloc((size_t)vcount * 3UL * sizeof(double));
	ff = (long *)malloc((size_t)tcount * 3UL * sizeof(long));
	if (!tags || !ids || !ix || !pos || !ff)
		goto cleanup;

	for (fi = 0; fi < tcount; fi++)
		tags[fi] = src_tags[source_faces[fi]];

	npos = chief_weld_positions(verts, vcount, ix, pos);
	if (npos <= 0)
		goto cleanup;
	for (fi = 0; fi < tcount * 3L; fi++)
		ff[fi] = ix[faces[fi]];

	dst = (double *)malloc((size_t)npos * 3UL * sizeof(double));
	delta = (double *)malloc((size_t)npos * 3UL * sizeof(double));
	fixed = (unsigned char *)calloc((size_t)npos, 1);
	skin_dist = (double *)malloc((size_t)npos * sizeof(double));
	waist_sel = (unsigned char *)calloc((size_t)npos, 1);
	sel_buf = (unsigned char *)calloc((size_t)npos, 1);
	posed_pos = (double *)calloc((size_t)npos * 3UL, sizeof(double));
	orig_vn = (double *)malloc((size_t)vcount * 3UL * sizeof(double));
	n0 = (double *)malloc((size_t)vcount * 3UL * sizeof(double));
	n1 = (double *)malloc((size_t)vcount * 3UL * sizeof(double));
	if (!dst || !delta || !fixed || !skin_dist || !waist_sel || !sel_buf ||
		!posed_pos || !orig_vn || !n0 || !n1)
	{
		goto cleanup;
	}

	memcpy(dst, pos, (size_t)npos * 3UL * sizeof(double));

	/* Pin open/non-manifold boundaries */
	{
		unsigned long ecap = 64UL, emask;
		struct chief_edge_slot *etbl;

		while (ecap < (unsigned long)tcount * 6UL)
			ecap <<= 1;
		emask = ecap - 1UL;
		etbl = (struct chief_edge_slot *)calloc(ecap, sizeof(*etbl));
		if (!etbl)
			goto cleanup;
		for (fi = 0; fi < tcount; fi++)
		{
			int e;
			for (e = 0; e < 3; e++)
			{
				long wa = ff[fi * 3 + e];
				long wb = ff[fi * 3 + ((e + 1) % 3)];
				long slot = chief_edge_find_or_insert(etbl, emask, wa, wb, NULL);
				etbl[slot].count++;
			}
		}
		for (i = 0; i < (long)ecap; i++)
		{
			if (etbl[i].count > 0 && etbl[i].count != 2)
			{
				fixed[etbl[i].lo] = 1;
				fixed[etbl[i].hi] = 1;
			}
		}
		chief_free(etbl);
	}

	/* Pin welded vertices whose coincident duplicates have mismatched bone weights */
	{
		long *first_v = (long *)malloc((size_t)npos * sizeof(long));

		if (!first_v)
			goto cleanup;
		for (i = 0; i < npos; i++)
			first_v[i] = -1L;
		for (i = 0; i < vcount; i++)
		{
			long pi = ix[i];
			if (first_v[pi] < 0)
				first_v[pi] = i;
			else if (!chief_skin_equal(&verts[first_v[pi]], &verts[i]))
				fixed[pi] = 1;
		}
		chief_free(first_v);
	}

	/* Minimum clearance across all UV duplicates at each welded position */
	for (i = 0; i < npos; i++)
		skin_dist[i] = 20.0;
	for (i = 0; i < vcount; i++)
	{
		double c = chief_clearance(&ctx->plates, verts[i].uv[0], verts[i].uv[1]);
		if (c < skin_dist[ix[i]])
			skin_dist[ix[i]] = c;
	}

	/* 1. Waist displacement */
	if (cfg->waist > 0.0)
	{
		chief_mark_uniform_chart(tags, ff, tcount, npos, 15, waist_sel);
		for (i = 0; i < vcount; i++)
		{
			if (verts[i].uv[1] * 512.0 <= 464.0)
				waist_sel[ix[i]] = 0;
		}
		for (i = 0; i < npos; i++)
		{
			if (!waist_sel[i])
				continue;
			{
				double d[3];
				double x = pos[i * 3 + 0], y = pos[i * 3 + 1], z = pos[i * 3 + 2];

				chief_waist_displace(&pos[i * 3], d);
				dst[i * 3 + 0] += d[0];
				dst[i * 3 + 1] += d[1];
				dst[i * 3 + 2] += d[2];

				if (x < -4.0 && fabs(y) > 34.6)
				{
					double ay = fabs(y);
					double h = z - 459.0 - 0.12 * (ay - 43.0) + 0.055 * (x + 55.0);
					double amp = 2.01 * chief_rim_lobe((h + 10.0) / 6.5)
						+ 2.54 * chief_rim_lobe(h / 6.1)
						+ 2.05 * chief_rim_lobe((h - 10.1) / 6.5);
					double gate = chief_smooth((-4.0 - x) / 32.0)
						* chief_window(z, 443.0, 478.0, 6.0)
						* chief_smooth((ay - 34.6) / 7.0);
					double r = chief_max(1e-14, chief_hypot(x, y));

					dst[i * 3 + 0] += (x / r) * (amp * gate);
					dst[i * 3 + 1] += (y / r) * (amp * gate);
				}
			}
		}
	}

	/* 2. Collar displacement */
	if (cfg->collar > 0.0)
	{
		double *h_col = (double *)calloc((size_t)npos, sizeof(double));

		if (!h_col)
			goto cleanup;
		for (i = 0; i < npos; i++)
		{
			double x = pos[i * 3 + 0], y = pos[i * 3 + 1], z = pos[i * 3 + 2];
			double c_at = skin_dist[i];
			double s = 0.71 * (z - 578.0 - x + 30.0) - 0.016 * y * y;
			double h = chief_collar_ridges(s);
			double seat = 0.707 * (z + x - 608.0) + 0.007 * y * y;
			double mask;
			double g_t;

			h += chief_smooth((s + 27.0) / 11.0) * chief_smooth((20.0 - s) / 10.0) * (5.25 - seat);
			mask = chief_smooth((x - 3.0) / 11.0)
				* chief_smooth((42.0 - fabs(y)) / 21.0)
				* chief_smooth((z - 542.0) / 9.0)
				* chief_smooth((605.0 - z) / 8.0);
			g_t = (c_at - 1.51) / 0.69;
			h_col[i] = (h * chief_smooth((c_at - 0.95) / 5.9) + 0.55 * exp(-(g_t * g_t))) * mask;
		}
		for (i = 0; i < vcount; i++)
		{
			if (chief_vert_bone_weight(&verts[i], 6) + chief_vert_bone_weight(&verts[i], 12) < 0.99999)
				h_col[ix[i]] = 0.0;
		}
		for (i = 0; i < npos; i++)
		{
			dst[i * 3 + 0] += h_col[i] * 0.707;
			dst[i * 3 + 2] += h_col[i] * 0.707;
		}
		chief_free(h_col);
	}

	/* 3. Helmet crown die-edge groove */
	if (cfg->crown > 0.0)
	{
		for (i = 0; i < npos; i++)
			dst[i * 3 + 2] -= chief_crown_drop(pos[i * 3 + 0], pos[i * 3 + 1], pos[i * 3 + 2]);
	}

	/* 4. Undersuit joint folds in relaxed fit pose (charts 0, 1, 3, 4, 15) */
	if (cfg->joint > 0.0)
	{
		static unsigned char const joint_charts[5] = { 0, 1, 3, 4, 15 };
		double *front = (double *)calloc((size_t)npos * 3UL, sizeof(double));
		int ci;

		if (!front)
			goto cleanup;
		for (i = 0; i < vcount; i++)
		{
			long pi = ix[i];
			front[pi * 3 + 0] += verts[i].n[0];
			front[pi * 3 + 1] += verts[i].n[1];
			front[pi * 3 + 2] += verts[i].n[2];
			chief_pose_point(verts[i].p, verts[i].n0, verts[i].w0, verts[i].n1, verts[i].w1,
				ctx->poses[9], &posed_pos[pi * 3]);
		}
		for (i = 0; i < npos; i++)
			v3_unit(&front[i * 3]);

		for (ci = 0; ci < 5; ci++)
		{
			unsigned char k = joint_charts[ci];

			chief_mark_uniform_chart(tags, ff, tcount, npos, k, sel_buf);
			for (i = 0; i < npos; i++)
			{
				double h, mask, amp;

				if (!sel_buf[i])
					continue;
				chief_joint_form((int)k + 30,
					posed_pos[i * 3 + 0], posed_pos[i * 3 + 1], posed_pos[i * 3 + 2],
					&h, &mask);
				amp = h * mask * chief_smooth((skin_dist[i] - 0.65) / 4.2);
				dst[i * 3 + 0] += front[i * 3 + 0] * amp;
				dst[i * 3 + 1] += front[i * 3 + 1] * amp;
				dst[i * 3 + 2] += front[i * 3 + 2] * amp;
			}
		}
		chief_free(front);
	}

	/* 5. Back intakes */
	if (cfg->intakes > 0.0)
	{
		static double const intake_boxes[3][4] =
		{
			{ 398.2, 129.8,  5.4, 6.1 },
			{ 411.0, 128.5,  5.4, 6.1 },
			{ 440.0, 132.0, 16.0, 3.8 }
		};
		double *sink = (double *)calloc((size_t)npos, sizeof(double));

		if (!sink)
			goto cleanup;
		for (i = 0; i < vcount; i++)
		{
			double u512 = verts[i].uv[0] * 512.0;
			double v512 = verts[i].uv[1] * 512.0;
			double vent = 0.0;
			int bi;

			for (bi = 0; bi < 3; bi++)
			{
				double q = chief_max(fabs(u512 - intake_boxes[bi][0]) / intake_boxes[bi][2],
					fabs(v512 - intake_boxes[bi][1]) / intake_boxes[bi][3]);
				double val = chief_smooth((1.0 - q) / 0.55) * 2.5;
				if (val > vent)
					vent = val;
			}
			if (vent > sink[ix[i]])
				sink[ix[i]] = vent;
		}
		chief_mark_uniform_chart(tags, ff, tcount, npos, 23, sel_buf);
		for (i = 0; i < npos; i++)
		{
			if (sel_buf[i])
				dst[i * 3 + 0] += sink[i];
		}
		chief_free(sink);
	}

	/* 6. Forearm/hand mitten shrink (Tiers 0, 1, 2) */
	if (tier <= 2)
	{
		chief_mark_uniform_chart(tags, ff, tcount, npos, 13, sel_buf);
		for (i = 0; i < npos; i++)
		{
			double sh;

			if (!sel_buf[i])
				continue;
			sh = chief_clamp((313.0 - pos[i * 3 + 2]) / 18.0, 0.0, 1.0);
			if (sh > 0.0)
			{
				dst[i * 3 + 0] += sh * 0.12 * (17.0 - pos[i * 3 + 0]);
				dst[i * 3 + 1] += sh * 0.12 * (chief_sign(pos[i * 3 + 1]) * 122.0 - pos[i * 3 + 1]);
				dst[i * 3 + 2] += sh * 5.5;
			}
		}
	}

	/* Pin delta on fixed vertices */
	for (i = 0; i < npos; i++)
	{
		if (fixed[i])
		{
			delta[i * 3 + 0] = 0.0;
			delta[i * 3 + 1] = 0.0;
			delta[i * 3 + 2] = 0.0;
		}
		else
		{
			delta[i * 3 + 0] = dst[i * 3 + 0] - pos[i * 3 + 0];
			delta[i * 3 + 1] = dst[i * 3 + 1] - pos[i * 3 + 1];
			delta[i * 3 + 2] = dst[i * 3 + 2] - pos[i * 3 + 2];
		}
	}

	/* 7. 10-Pose Jacobian Area Guard (48-iter Gaussian damping until min_area_ratio >= 0.12) */
	{
		long *active_faces = (long *)malloc((size_t)tcount * sizeof(long));
		long active_count = 0;

		if (!active_faces)
			goto cleanup;
		for (fi = 0; fi < tcount; fi++)
		{
			int c, moved = 0;
			for (c = 0; c < 3; c++)
			{
				long pi = ff[fi * 3 + c];
				if (delta[pi * 3 + 0] != 0.0 || delta[pi * 3 + 1] != 0.0 || delta[pi * 3 + 2] != 0.0)
				{
					moved = 1;
					break;
				}
			}
			if (moved)
				active_faces[active_count++] = fi;
		}

		if (active_count > 0)
		{
			long *vert_remap = (long *)malloc((size_t)vcount * sizeof(long));
			long *used_verts = (long *)malloc((size_t)vcount * sizeof(long));
			long *af_idx = (long *)malloc((size_t)active_count * 3UL * sizeof(long));
			long used_count = 0;
			double *orig_areas = NULL;
			double *orig_norms = NULL;
			double *posed_tmp = NULL;
			unsigned char *bad_pos_mark = NULL;
			double *bad_pts = NULL;
			int p, it;

			if (!vert_remap || !used_verts || !af_idx)
			{
				chief_free(vert_remap); chief_free(used_verts); chief_free(af_idx);
				chief_free(active_faces);
				goto cleanup;
			}
			for (i = 0; i < vcount; i++)
				vert_remap[i] = -1L;
			for (i = 0; i < active_count; i++)
			{
				long f = active_faces[i];
				int c;
				for (c = 0; c < 3; c++)
				{
					long vi = faces[f * 3 + c];
					if (vert_remap[vi] < 0)
					{
						vert_remap[vi] = used_count;
						used_verts[used_count++] = vi;
					}
					af_idx[i * 3 + c] = vert_remap[vi];
				}
			}

			orig_areas = (double *)malloc((size_t)CHIEF_NUM_POSES * (size_t)active_count * 3UL * sizeof(double));
			orig_norms = (double *)malloc((size_t)CHIEF_NUM_POSES * (size_t)active_count * sizeof(double));
			posed_tmp = (double *)malloc((size_t)used_count * 3UL * sizeof(double));
			bad_pos_mark = (unsigned char *)malloc((size_t)npos);
			bad_pts = (double *)malloc((size_t)npos * 3UL * sizeof(double));
			if (!orig_areas || !orig_norms || !posed_tmp || !bad_pos_mark || !bad_pts)
			{
				chief_free(orig_areas); chief_free(orig_norms); chief_free(posed_tmp);
				chief_free(bad_pos_mark); chief_free(bad_pts);
				chief_free(vert_remap); chief_free(used_verts); chief_free(af_idx);
				chief_free(active_faces);
				goto cleanup;
			}

			/* Precompute reference areas in all 10 poses */
			for (p = 0; p < CHIEF_NUM_POSES; p++)
			{
				for (i = 0; i < used_count; i++)
				{
					struct chief_vert const *vc = &verts[used_verts[i]];
					chief_pose_point(vc->p, vc->n0, vc->w0, vc->n1, vc->w1,
						ctx->poses[p], &posed_tmp[i * 3]);
				}
				for (i = 0; i < active_count; i++)
				{
					double a[3];
					long idx_base = ((long)p * active_count + i);

					v3_tri_area(&posed_tmp[af_idx[i * 3 + 0] * 3],
						&posed_tmp[af_idx[i * 3 + 1] * 3],
						&posed_tmp[af_idx[i * 3 + 2] * 3], a);
					orig_areas[idx_base * 3 + 0] = a[0];
					orig_areas[idx_base * 3 + 1] = a[1];
					orig_areas[idx_base * 3 + 2] = a[2];
					orig_norms[idx_base] = v3_dot(a, a);
				}
			}

			/* Up to 48 Gaussian damping iterations */
			for (it = 0; it < 48; it++)
			{
				long bad_pt_count = 0;
				double iter_min_ratio = 1e9;

				memset(bad_pos_mark, 0, (size_t)npos);
				for (p = 0; p < CHIEF_NUM_POSES; p++)
				{
					for (i = 0; i < used_count; i++)
					{
						long vi = used_verts[i];
						long pi = ix[vi];
						struct chief_vert const *vc = &verts[vi];
						double cp[3];

						cp[0] = vc->p[0] + delta[pi * 3 + 0];
						cp[1] = vc->p[1] + delta[pi * 3 + 1];
						cp[2] = vc->p[2] + delta[pi * 3 + 2];
						chief_pose_point(cp, vc->n0, vc->w0, vc->n1, vc->w1,
							ctx->poses[p], &posed_tmp[i * 3]);
					}
					for (i = 0; i < active_count; i++)
					{
						double a[3];
						long idx_base = ((long)p * active_count + i);
						double nrm = orig_norms[idx_base];
						double ratio;

						if (nrm <= 1e-18)
							continue;
						v3_tri_area(&posed_tmp[af_idx[i * 3 + 0] * 3],
							&posed_tmp[af_idx[i * 3 + 1] * 3],
							&posed_tmp[af_idx[i * 3 + 2] * 3], a);
						ratio = v3_dot(a, &orig_areas[idx_base * 3]) / nrm;
						if (ratio < iter_min_ratio)
							iter_min_ratio = ratio;
						if (ratio < 0.12)
						{
							long f = active_faces[i];
							bad_pos_mark[ff[f * 3 + 0]] = 1;
							bad_pos_mark[ff[f * 3 + 1]] = 1;
							bad_pos_mark[ff[f * 3 + 2]] = 1;
						}
					}
				}
				min_ratio = iter_min_ratio;
				for (i = 0; i < npos; i++)
				{
					if (bad_pos_mark[i])
					{
						bad_pts[bad_pt_count * 3 + 0] = pos[i * 3 + 0];
						bad_pts[bad_pt_count * 3 + 1] = pos[i * 3 + 1];
						bad_pts[bad_pt_count * 3 + 2] = pos[i * 3 + 2];
						bad_pt_count++;
					}
				}
				if (bad_pt_count == 0)
					break;

				{
					struct chief_kdtree bad_kd;

					if (!chief_kdtree_build(&bad_kd, bad_pts, bad_pt_count, 3))
					{
						chief_free(orig_areas); chief_free(orig_norms); chief_free(posed_tmp);
						chief_free(bad_pos_mark); chief_free(bad_pts);
						chief_free(vert_remap); chief_free(used_verts); chief_free(af_idx);
						chief_free(active_faces);
						goto cleanup;
					}
					for (i = 0; i < npos; i++)
					{
						long nid;
						double d2;
						double damp;

						if (fixed[i])
							continue;
						if (delta[i * 3 + 0] == 0.0 && delta[i * 3 + 1] == 0.0 && delta[i * 3 + 2] == 0.0)
							continue;
						chief_kdtree_knn(&bad_kd, &pos[i * 3], 1, &nid, &d2);
						if (d2 < 400.0)
						{
							damp = 1.0 - 0.28 * exp(-0.5 * d2 / 9.0);
							delta[i * 3 + 0] *= damp;
							delta[i * 3 + 1] *= damp;
							delta[i * 3 + 2] *= damp;
						}
					}
					chief_kdtree_free(&bad_kd);
				}
			}

			chief_free(orig_areas); chief_free(orig_norms); chief_free(posed_tmp);
			chief_free(bad_pos_mark); chief_free(bad_pts);
			chief_free(vert_remap); chief_free(used_verts); chief_free(af_idx);
		}
		chief_free(active_faces);
	}

	for (i = 0; i < npos; i++)
	{
		dst[i * 3 + 0] = pos[i * 3 + 0] + delta[i * 3 + 0];
		dst[i * 3 + 1] = pos[i * 3 + 1] + delta[i * 3 + 1];
		dst[i * 3 + 2] = pos[i * 3 + 2] + delta[i * 3 + 2];
		if (delta[i * 3 + 0] != 0.0 || delta[i * 3 + 1] != 0.0 || delta[i * 3 + 2] != 0.0)
			displaced_positions++;
	}

	/* 8. Shading normals + baked waist/joint/collar fold normals */
	for (i = 0; i < vcount; i++)
	{
		orig_vn[i * 3 + 0] = verts[i].n[0];
		orig_vn[i * 3 + 1] = verts[i].n[1];
		orig_vn[i * 3 + 2] = verts[i].n[2];
	}
	chief_compute_geom_normals(pos, ix, vcount, faces, tcount, verts, n0);
	chief_compute_geom_normals(dst, ix, vcount, faces, tcount, verts, n1);
	for (i = 0; i < vcount; i++)
	{
		verts[i].n[0] += n1[i * 3 + 0] - n0[i * 3 + 0];
		verts[i].n[1] += n1[i * 3 + 1] - n0[i * 3 + 1];
		verts[i].n[2] += n1[i * 3 + 2] - n0[i * 3 + 2];
		v3_unit(verts[i].n);
	}

	/* Waist baked fold normal */
	if (cfg->waist > 0.0)
	{
		for (i = 0; i < vcount; i++)
		{
			long pi = ix[i];
			double const *p;
			double xx, yy, zz, rad, tx, ty;
			double qp[3], qm[3], sp[3], sm[3], dp[3], dm[3], up[3], td[3], ideal[3];
			double mix;
			int k;

			if (!waist_sel[pi])
				continue;
			p = &pos[pi * 3];
			xx = p[0]; yy = p[1]; zz = p[2];
			rad = chief_max(1e-12, chief_hypot(xx, yy));
			tx = -yy / rad;
			ty = xx / rad;

			/* up = target(p + (0,0,1.8)) - target(p - (0,0,1.8)) */
			qp[0] = xx; qp[1] = yy; qp[2] = zz + 1.8;
			qm[0] = xx; qm[1] = yy; qm[2] = zz - 1.8;
			sp[0] = qp[0] * (53.0 / rad); sp[1] = qp[1] * (53.0 / rad); sp[2] = qp[2];
			sm[0] = qm[0] * (53.0 / rad); sm[1] = qm[1] * (53.0 / rad); sm[2] = qm[2];
			chief_waist_displace(sp, dp);
			chief_waist_displace(sm, dm);
			for (k = 0; k < 3; k++)
				up[k] = (sp[k] + dp[k]) - (sm[k] + dm[k]);

			/* td = target(p + 1.8*tangent) - target(p - 1.8*tangent) */
			qp[0] = xx + tx * 1.8; qp[1] = yy + ty * 1.8; qp[2] = zz;
			qm[0] = xx - tx * 1.8; qm[1] = yy - ty * 1.8; qm[2] = zz;
			{
				double rp = chief_max(1e-12, chief_hypot(qp[0], qp[1]));
				double rm = chief_max(1e-12, chief_hypot(qm[0], qm[1]));

				sp[0] = qp[0] * (53.0 / rp); sp[1] = qp[1] * (53.0 / rp); sp[2] = qp[2];
				sm[0] = qm[0] * (53.0 / rm); sm[1] = qm[1] * (53.0 / rm); sm[2] = qm[2];
			}
			chief_waist_displace(sp, dp);
			chief_waist_displace(sm, dm);
			for (k = 0; k < 3; k++)
				td[k] = (sp[k] + dp[k]) - (sm[k] + dm[k]);

			v3_cross(td, up, ideal);
			v3_unit(ideal);
			mix = chief_smooth((xx + 4.0) / 23.0)
				* chief_smooth((zz - 427.0 - 11.0 * (yy / rad) * (yy / rad)) / 7.0)
				* chief_smooth((476.0 - zz) / 8.0);
			for (k = 0; k < 3; k++)
				verts[i].n[k] = verts[i].n[k] * (1.0 - mix) + ideal[k] * mix;
			v3_unit(verts[i].n);
		}
	}

	/* Joint baked fold normals */
	if (cfg->joint > 0.0)
	{
		static unsigned char const joint_charts[5] = { 0, 1, 3, 4, 15 };
		int ci;

		for (ci = 0; ci < 5; ci++)
		{
			unsigned char k = joint_charts[ci];
			int tag30 = (int)k + 30;

			chief_mark_uniform_chart(tags, ff, tcount, npos, k, sel_buf);
			for (i = 0; i < vcount; i++)
			{
				long pi = ix[i];
				double const *p;
				double grad_p[3], grad_b[3], ideal[3];
				double rot[3][3];
				double h0, m0, hp, mp, hm, mm, mask, dot_rg;
				int ax, r, c;

				if (!sel_buf[pi])
					continue;
				p = &posed_pos[pi * 3];
				for (ax = 0; ax < 3; ax++)
				{
					double qp[3], qm[3];
					qp[0] = p[0]; qp[1] = p[1]; qp[2] = p[2];
					qm[0] = p[0]; qm[1] = p[1]; qm[2] = p[2];
					qp[ax] += 1.8;
					qm[ax] -= 1.8;
					chief_joint_form(tag30, qp[0], qp[1], qp[2], &hp, &mp);
					chief_joint_form(tag30, qm[0], qm[1], qm[2], &hm, &mm);
					grad_p[ax] = (hp * mp - hm * mm) / 3.6;
				}
				/* Blended pose rotation matrix rot; grad_b = rot^T @ grad_p */
				for (r = 0; r < 3; r++)
				{
					for (c = 0; c < 3; c++)
					{
						double rv = verts[i].w0 * ctx->poses[9][verts[i].n0][r][c];
						if (verts[i].n1 >= 0)
							rv += verts[i].w1 * ctx->poses[9][verts[i].n1][r][c];
						rot[r][c] = rv;
					}
				}
				for (c = 0; c < 3; c++)
					grad_b[c] = rot[0][c] * grad_p[0] + rot[1][c] * grad_p[1] + rot[2][c] * grad_p[2];

				dot_rg = v3_dot(&orig_vn[i * 3], grad_b);
				for (c = 0; c < 3; c++)
				{
					grad_b[c] -= orig_vn[i * 3 + c] * dot_rg;
					ideal[c] = orig_vn[i * 3 + c] - grad_b[c];
				}
				v3_unit(ideal);

				chief_joint_form(tag30, p[0], p[1], p[2], &h0, &m0);
				mask = m0 * chief_smooth((skin_dist[pi] - 0.6) / 3.8);
				if (k == 15)
					mask *= chief_smooth((fabs(p[1]) - 48.0) / 10.0);
				for (c = 0; c < 3; c++)
					verts[i].n[c] = verts[i].n[c] * (1.0 - mask) + ideal[c] * mask;
				v3_unit(verts[i].n);
			}
		}
	}

	/* Collar baked fold normals */
	if (cfg->collar > 0.0)
	{
		chief_mark_uniform_chart(tags, ff, tcount, npos, 15, sel_buf);
		for (i = 0; i < vcount; i++)
		{
			long pi = ix[i];
			double xx, yy, zz, s, dh, mask;
			double ideal[3];
			int c;

			if (!sel_buf[pi])
				continue;
			xx = pos[pi * 3 + 0]; yy = pos[pi * 3 + 1]; zz = pos[pi * 3 + 2];
			s = 0.71 * (zz - 578.0 - xx + 30.0) - 0.016 * yy * yy;
			dh = (chief_collar_ridges(s + 1.8) - chief_collar_ridges(s - 1.8)) / 3.6;
			ideal[0] = 0.707 + 0.71 * dh;
			ideal[1] = 0.014 * yy + 0.032 * yy * dh;
			ideal[2] = 0.707 - 0.71 * dh;
			v3_unit(ideal);
			mask = chief_window(xx, 3.0, 68.0, 11.0)
				* chief_window(zz, 542.0, 605.0, 9.0)
				* chief_smooth((42.0 - fabs(yy)) / 21.0)
				* chief_smooth((skin_dist[pi] - 0.95) / 5.9)
				* chief_window(s, -33.0, 23.0, 8.0);
			for (c = 0; c < 3; c++)
				verts[i].n[c] = verts[i].n[c] * (1.0 - mask) + ideal[c] * mask;
			v3_unit(verts[i].n);
		}
	}

	/* Write displaced positions back to vertices & Gram-Schmidt re-orthogonalize TBN */
	for (i = 0; i < vcount; i++)
	{
		long pi = ix[i];
		double cross_orig[3], cross_new[3], tv[3], bv[3];
		double orig_hand, dot_nt;

		verts[i].p[0] = dst[pi * 3 + 0];
		verts[i].p[1] = dst[pi * 3 + 1];
		verts[i].p[2] = dst[pi * 3 + 2];

		v3_cross(&orig_vn[i * 3], verts[i].t, cross_orig);
		orig_hand = (v3_dot(cross_orig, verts[i].b) < 0.0) ? -1.0 : 1.0;

		dot_nt = v3_dot(verts[i].n, verts[i].t);
		tv[0] = verts[i].t[0] - verts[i].n[0] * dot_nt;
		tv[1] = verts[i].t[1] - verts[i].n[1] * dot_nt;
		tv[2] = verts[i].t[2] - verts[i].n[2] * dot_nt;
		if (v3_len(tv) <= 1e-6)
		{
			double ref[3];
			ref[0] = (fabs(verts[i].n[0]) < 0.9) ? 1.0 : 0.0;
			ref[1] = (fabs(verts[i].n[0]) < 0.9) ? 0.0 : 1.0;
			ref[2] = 0.0;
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
	for (fi = 0; fi < tcount; fi++)
	{
		long i0 = faces[fi * 3 + 0];
		long i1 = faces[fi * 3 + 1];
		long i2 = faces[fi * 3 + 2];
		double zavg = (verts[i0].p[2] + verts[i1].p[2] + verts[i2].p[2]) / 3.0;

		ids[fi] = (unsigned char)(tags[fi] + 30);
		if (chief_vert_bone_weight(&verts[i0], 12) > 0.9999 &&
			chief_vert_bone_weight(&verts[i1], 12) > 0.9999 &&
			chief_vert_bone_weight(&verts[i2], 12) > 0.9999 &&
			zavg > 601.0)
		{
			ids[fi] = 0;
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
	chief_free(n1);
	chief_free(n0);
	chief_free(orig_vn);
	chief_free(posed_pos);
	chief_free(sel_buf);
	chief_free(waist_sel);
	chief_free(skin_dist);
	chief_free(fixed);
	chief_free(delta);
	chief_free(dst);
	chief_free(ff);
	chief_free(pos);
	chief_free(ix);
	chief_free(ids);
	chief_free(tags);
	chief_free(source_faces);
	chief_free(faces);
	chief_free(verts);
	if (own_src)
	{
		chief_free(src_tags);
		chief_free(src_faces);
		chief_free(src_verts);
	}
	return ok;
}

/* ---------- dynamic attachment mesh accumulator (bind-space WU, CW outward winding) */

struct chief_attach_builder
{
	float *pos;
	float *nrm;
	float *uv;
	short *nodes2;
	float *weights2;
	unsigned short *tris;
	long vcount, vcap;
	long tcount, tcap;
	int failed;
};

static void chief_ab_free(struct chief_attach_builder *ab)
{
	if (!ab)
		return;
	chief_free(ab->pos);
	chief_free(ab->nrm);
	chief_free(ab->uv);
	chief_free(ab->nodes2);
	chief_free(ab->weights2);
	chief_free(ab->tris);
	memset(ab, 0, sizeof(*ab));
}

static int chief_ab_reserve_v(struct chief_attach_builder *ab, long add)
{
	long need = ab->vcount + add;
	long cap;
	float *np, *nn, *nu, *nw;
	short *n2;

	if (ab->failed || need >= 65535L)
	{
		ab->failed = 1;
		return 0;
	}
	if (need <= ab->vcap)
		return 1;
	cap = (ab->vcap > 0) ? ab->vcap : 256L;
	while (cap < need)
		cap *= 2L;
	np = (float *)realloc(ab->pos, (size_t)cap * 3UL * sizeof(float));
	nn = (float *)realloc(ab->nrm, (size_t)cap * 3UL * sizeof(float));
	nu = (float *)realloc(ab->uv, (size_t)cap * 2UL * sizeof(float));
	n2 = (short *)realloc(ab->nodes2, (size_t)cap * 2UL * sizeof(short));
	nw = (float *)realloc(ab->weights2, (size_t)cap * 2UL * sizeof(float));
	if (!np || !nn || !nu || !n2 || !nw)
	{
		if (np) ab->pos = np;
		if (nn) ab->nrm = nn;
		if (nu) ab->uv = nu;
		if (n2) ab->nodes2 = n2;
		if (nw) ab->weights2 = nw;
		ab->failed = 1;
		return 0;
	}
	ab->pos = np; ab->nrm = nn; ab->uv = nu; ab->nodes2 = n2; ab->weights2 = nw;
	ab->vcap = cap;
	return 1;
}

static int chief_ab_reserve_t(struct chief_attach_builder *ab, long add)
{
	long need = ab->tcount + add;
	long cap;
	unsigned short *nt;

	if (ab->failed)
		return 0;
	if (need <= ab->tcap)
		return 1;
	cap = (ab->tcap > 0) ? ab->tcap : 256L;
	while (cap < need)
		cap *= 2L;
	nt = (unsigned short *)realloc(ab->tris, (size_t)cap * 3UL * sizeof(unsigned short));
	if (!nt)
	{
		ab->failed = 1;
		return 0;
	}
	ab->tris = nt;
	ab->tcap = cap;
	return 1;
}

static long chief_ab_add_vert(
	struct chief_attach_builder *ab,
	double const p_mm[3],
	double const n_in[3],
	int material_id,
	short n0,
	double w0,
	short n1,
	double w1)
{
	double n[3];
	float u = 0.0f, v = 0.0f;
	long vi;

	if (!chief_ab_reserve_v(ab, 1L))
		return -1L;
	n[0] = n_in[0]; n[1] = n_in[1]; n[2] = n_in[2];
	v3_unit(n);
	actor_chief_material_uv(material_id, &u, &v);
	vi = ab->vcount++;
	/* Convert study mm to Halo bind-space WU directly */
	ab->pos[vi * 3 + 0] = (float)(p_mm[0] * 0.001);
	ab->pos[vi * 3 + 1] = (float)(p_mm[1] * 0.001);
	ab->pos[vi * 3 + 2] = (float)(p_mm[2] * 0.001);
	ab->nrm[vi * 3 + 0] = (float)n[0];
	ab->nrm[vi * 3 + 1] = (float)n[1];
	ab->nrm[vi * 3 + 2] = (float)n[2];
	ab->uv[vi * 2 + 0] = u;
	ab->uv[vi * 2 + 1] = v;
	ab->nodes2[vi * 2 + 0] = n0;
	ab->nodes2[vi * 2 + 1] = (n1 >= 0) ? n1 : n0;
	ab->weights2[vi * 2 + 0] = (float)w0;
	ab->weights2[vi * 2 + 1] = (n1 >= 0) ? (float)w1 : 0.0f;
	return vi;
}

/* Append triangle enforced to Halo CW outward winding: dot(cross(p1-p0, p2-p0), n_avg) < 0 */
static void chief_ab_add_tri_cw(struct chief_attach_builder *ab, long i0, long i1, long i2)
{
	double p0[3], p1[3], p2[3], g[3], navg[3];
	long ti;

	if (ab->failed || i0 < 0 || i1 < 0 || i2 < 0)
		return;
	if (!chief_ab_reserve_t(ab, 1L))
		return;

	p0[0] = (double)ab->pos[i0 * 3 + 0]; p0[1] = (double)ab->pos[i0 * 3 + 1]; p0[2] = (double)ab->pos[i0 * 3 + 2];
	p1[0] = (double)ab->pos[i1 * 3 + 0]; p1[1] = (double)ab->pos[i1 * 3 + 1]; p1[2] = (double)ab->pos[i1 * 3 + 2];
	p2[0] = (double)ab->pos[i2 * 3 + 0]; p2[1] = (double)ab->pos[i2 * 3 + 1]; p2[2] = (double)ab->pos[i2 * 3 + 2];
	v3_tri_area(p0, p1, p2, g);
	navg[0] = (double)ab->nrm[i0 * 3 + 0] + (double)ab->nrm[i1 * 3 + 0] + (double)ab->nrm[i2 * 3 + 0];
	navg[1] = (double)ab->nrm[i0 * 3 + 1] + (double)ab->nrm[i1 * 3 + 1] + (double)ab->nrm[i2 * 3 + 1];
	navg[2] = (double)ab->nrm[i0 * 3 + 2] + (double)ab->nrm[i1 * 3 + 2] + (double)ab->nrm[i2 * 3 + 2];

	/* Halo CW outward means cross(p1-p0, p2-p0) points OPPOSITE to outward normal */
	if (v3_dot(g, navg) > 0.0)
	{
		long tmp = i1;
		i1 = i2;
		i2 = tmp;
	}
	ti = ab->tcount++;
	ab->tris[ti * 3 + 0] = (unsigned short)i0;
	ab->tris[ti * 3 + 1] = (unsigned short)i1;
	ab->tris[ti * 3 + 2] = (unsigned short)i2;
}

static int chief_ab_finish(
	struct chief_attach_builder *ab,
	char const *label,
	short default_node,
	struct actor_chief_attach_mesh *out)
{
	if (ab->failed || ab->vcount < 3 || ab->tcount <= 0)
	{
		chief_ab_free(ab);
		return 0;
	}
	out->label = label;
	out->pos = ab->pos;
	out->nrm = ab->nrm;
	out->uv = ab->uv;
	out->tris = ab->tris;
	out->nodes2 = ab->nodes2;
	out->weights2 = ab->weights2;
	out->vcount = ab->vcount;
	out->tcount = ab->tcount;
	out->default_node = default_node;
	memset(ab, 0, sizeof(*ab));
	return 1;
}

/* ---------- 1. Visor lens() (parts.py lines 41-56) */

static void chief_fill_uncompressed_tbn(
	struct model_vertex_uncompressed *verts,
	long vcount,
	unsigned short const *tris,
	long tcount)
{
	double *acc_t = (double *)calloc((size_t)vcount * 3UL, sizeof(double));
	double *acc_b = (double *)calloc((size_t)vcount * 3UL, sizeof(double));
	long i, t;

	if (!acc_t || !acc_b)
	{
		chief_free(acc_t);
		chief_free(acc_b);
		return;
	}
	for (t = 0; t < tcount; t++)
	{
		unsigned short i0 = tris[t * 3 + 0];
		unsigned short i1 = tris[t * 3 + 1];
		unsigned short i2 = tris[t * 3 + 2];
		double e1x = verts[i1].position.x - verts[i0].position.x;
		double e1y = verts[i1].position.y - verts[i0].position.y;
		double e1z = verts[i1].position.z - verts[i0].position.z;
		double e2x = verts[i2].position.x - verts[i0].position.x;
		double e2y = verts[i2].position.y - verts[i0].position.y;
		double e2z = verts[i2].position.z - verts[i0].position.z;
		double du1 = verts[i1].texcoord.x - verts[i0].texcoord.x;
		double dv1 = verts[i1].texcoord.y - verts[i0].texcoord.y;
		double du2 = verts[i2].texcoord.x - verts[i0].texcoord.x;
		double dv2 = verts[i2].texcoord.y - verts[i0].texcoord.y;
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

			acc_t[i0 * 3 + 0] += tx; acc_t[i0 * 3 + 1] += ty; acc_t[i0 * 3 + 2] += tz;
			acc_t[i1 * 3 + 0] += tx; acc_t[i1 * 3 + 1] += ty; acc_t[i1 * 3 + 2] += tz;
			acc_t[i2 * 3 + 0] += tx; acc_t[i2 * 3 + 1] += ty; acc_t[i2 * 3 + 2] += tz;
			acc_b[i0 * 3 + 0] += bx; acc_b[i0 * 3 + 1] += by; acc_b[i0 * 3 + 2] += bz;
			acc_b[i1 * 3 + 0] += bx; acc_b[i1 * 3 + 1] += by; acc_b[i1 * 3 + 2] += bz;
			acc_b[i2 * 3 + 0] += bx; acc_b[i2 * 3 + 1] += by; acc_b[i2 * 3 + 2] += bz;
		}
	}
	for (i = 0; i < vcount; i++)
	{
		double n[3], tv[3], bv[3], cnt[3];
		double dot_nt, hand;

		n[0] = verts[i].normal.i; n[1] = verts[i].normal.j; n[2] = verts[i].normal.k;
		v3_unit(n);
		tv[0] = acc_t[i * 3 + 0]; tv[1] = acc_t[i * 3 + 1]; tv[2] = acc_t[i * 3 + 2];
		dot_nt = v3_dot(n, tv);
		tv[0] -= n[0] * dot_nt; tv[1] -= n[1] * dot_nt; tv[2] -= n[2] * dot_nt;
		if (v3_len(tv) <= 1e-6)
		{
			double ref[3];
			ref[0] = (fabs(n[0]) < 0.9) ? 1.0 : 0.0;
			ref[1] = (fabs(n[0]) < 0.9) ? 0.0 : 1.0;
			ref[2] = 0.0;
			v3_cross(n, ref, tv);
		}
		v3_unit(tv);
		v3_cross(n, tv, cnt);
		hand = (v3_dot(cnt, &acc_b[i * 3]) < 0.0) ? -1.0 : 1.0;
		bv[0] = cnt[0] * hand; bv[1] = cnt[1] * hand; bv[2] = cnt[2] * hand;
		v3_unit(bv);
		verts[i].normal.i = (real)n[0]; verts[i].normal.j = (real)n[1]; verts[i].normal.k = (real)n[2];
		verts[i].tangent.i = (real)tv[0]; verts[i].tangent.j = (real)tv[1]; verts[i].tangent.k = (real)tv[2];
		verts[i].binormal.i = (real)bv[0]; verts[i].binormal.j = (real)bv[1]; verts[i].binormal.k = (real)bv[2];
	}
	chief_free(acc_t);
	chief_free(acc_b);
}

static int chief_build_visor(
	struct chief_build_ctx const *ctx,
	struct actor_chief_input const *input,
	int tier,
	struct model_vertex_uncompressed **out_verts,
	long *out_vcount,
	unsigned short **out_tris,
	long *out_tcount)
{
	struct actor_chief_part_snapshot const *snap = (tier == ACTOR_CHIEF_TIER_FAR)
		? &input->geo2_visor : &input->geo0_visor;

	if (!snap || !snap->verts || !snap->tris || snap->vcount < 3 || snap->tcount <= 0)
		return 0;

	/* Tiers 2 & 3 keep the retail visor directly */
	if (tier >= 2)
	{
		struct model_vertex_uncompressed *v =
			(struct model_vertex_uncompressed *)malloc((size_t)snap->vcount * sizeof(*v));
		unsigned short *f =
			(unsigned short *)malloc((size_t)snap->tcount * 3UL * sizeof(unsigned short));

		if (!v || !f)
		{
			chief_free(v);
			chief_free(f);
			return 0;
		}
		memcpy(v, snap->verts, (size_t)snap->vcount * sizeof(*v));
		memcpy(f, snap->tris, (size_t)snap->tcount * 3UL * sizeof(unsigned short));
		{
			long vi;
			for (vi = 0; vi < snap->vcount; vi++)
			{
				short cn0, cn1;
				double cw0, cw1;

				chief_skin_canonicalize(v[vi].nodes[0], (double)v[vi].node_weights[0],
					v[vi].nodes[1], (double)v[vi].node_weights[1], &cn0, &cw0, &cn1, &cw1);
				v[vi].nodes[0] = cn0;
				v[vi].nodes[1] = (cn1 >= 0) ? cn1 : cn0;
				v[vi].node_weights[0] = (real)cw0;
				v[vi].node_weights[1] = (cn1 >= 0) ? (real)cw1 : 0.0f;
			}
		}
		*out_verts = v;
		*out_vcount = snap->vcount;
		*out_tris = f;
		*out_tcount = snap->tcount;
		return 1;
	}

	/* Tiers 0 & 1: 1x uniform subdivision in optical (t, z) coordinates */
	{
		unsigned long ecap = 64UL, emask;
		struct chief_edge_slot *etbl = NULL;
		long *edge_mid = NULL;
		long n_new = 0, fi, i;
		long vcount, tcount;
		double *tz = NULL;
		double *uv = NULL;
		struct model_vertex_uncompressed *verts = NULL;
		unsigned short *tris = NULL;

		while (ecap < (unsigned long)snap->tcount * 6UL)
			ecap <<= 1;
		emask = ecap - 1UL;
		etbl = (struct chief_edge_slot *)calloc(ecap, sizeof(*etbl));
		edge_mid = (long *)malloc((size_t)snap->tcount * 3UL * sizeof(long));
		if (!etbl || !edge_mid)
		{
			chief_free(etbl);
			chief_free(edge_mid);
			return 0;
		}
		for (fi = 0; fi < snap->tcount; fi++)
		{
			int e;
			for (e = 0; e < 3; e++)
			{
				long a = (long)snap->tris[fi * 3 + e];
				long b = (long)snap->tris[fi * 3 + ((e + 1) % 3)];
				int is_new = 0;
				long slot = chief_edge_find_or_insert(etbl, emask, a, b, &is_new);

				if (is_new)
				{
					etbl[slot].count = 1;
					etbl[slot].mid_vert = snap->vcount + n_new;
					n_new++;
				}
				edge_mid[fi * 3 + e] = etbl[slot].mid_vert;
			}
		}

		vcount = snap->vcount + n_new;
		tcount = snap->tcount * 4L;
		tz = (double *)malloc((size_t)vcount * 2UL * sizeof(double));
		uv = (double *)malloc((size_t)vcount * 2UL * sizeof(double));
		verts = (struct model_vertex_uncompressed *)calloc((size_t)vcount, sizeof(*verts));
		tris = (unsigned short *)malloc((size_t)tcount * 3UL * sizeof(unsigned short));
		if (!tz || !uv || !verts || !tris)
		{
			chief_free(tz); chief_free(uv); chief_free(verts); chief_free(tris);
			chief_free(etbl); chief_free(edge_mid);
			return 0;
		}

		for (i = 0; i < snap->vcount; i++)
		{
			double x = (double)snap->verts[i].position.x * 1000.0;
			double y = (double)snap->verts[i].position.y * 1000.0;
			double z = (double)snap->verts[i].position.z * 1000.0;

			tz[i * 2 + 0] = atan2(y, x);
			tz[i * 2 + 1] = (z - 654.0) / 20.0;
			uv[i * 2 + 0] = (double)snap->verts[i].texcoord.x;
			uv[i * 2 + 1] = (double)snap->verts[i].texcoord.y;
			{
				short cn0, cn1;
				double cw0, cw1;

				chief_skin_canonicalize(snap->verts[i].nodes[0], (double)snap->verts[i].node_weights[0],
					snap->verts[i].nodes[1], (double)snap->verts[i].node_weights[1], &cn0, &cw0, &cn1, &cw1);
				verts[i].nodes[0] = cn0;
				verts[i].nodes[1] = (cn1 >= 0) ? cn1 : cn0;
				verts[i].node_weights[0] = (real)cw0;
				verts[i].node_weights[1] = (cn1 >= 0) ? (real)cw1 : 0.0f;
			}
		}
		for (i = 0; i < (long)ecap; i++)
		{
			if (etbl[i].count > 0)
			{
				long a = etbl[i].lo;
				long b = etbl[i].hi;
				long mv = etbl[i].mid_vert;

				tz[mv * 2 + 0] = 0.5 * (tz[a * 2 + 0] + tz[b * 2 + 0]);
				tz[mv * 2 + 1] = 0.5 * (tz[a * 2 + 1] + tz[b * 2 + 1]);
				uv[mv * 2 + 0] = 0.5 * (uv[a * 2 + 0] + uv[b * 2 + 0]);
				uv[mv * 2 + 1] = 0.5 * (uv[a * 2 + 1] + uv[b * 2 + 1]);
				verts[mv].nodes[0] = 12;
				verts[mv].nodes[1] = 12;
				verts[mv].node_weights[0] = 1.0f;
				verts[mv].node_weights[1] = 0.0f;
			}
		}

		for (i = 0; i < vcount; i++)
		{
			double t = tz[i * 2 + 0], z = tz[i * 2 + 1];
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

			verts[i].position.x = (real)(p[0] * 0.001);
			verts[i].position.y = (real)(p[1] * 0.001);
			verts[i].position.z = (real)(p[2] * 0.001);
			verts[i].normal.i = (real)n[0];
			verts[i].normal.j = (real)n[1];
			verts[i].normal.k = (real)n[2];
			verts[i].texcoord.x = (real)uv[i * 2 + 0];
			verts[i].texcoord.y = (real)uv[i * 2 + 1];
		}

		for (fi = 0; fi < snap->tcount; fi++)
		{
			long a = (long)snap->tris[fi * 3 + 0];
			long b = (long)snap->tris[fi * 3 + 1];
			long c = (long)snap->tris[fi * 3 + 2];
			long ab = edge_mid[fi * 3 + 0];
			long bc = edge_mid[fi * 3 + 1];
			long ca = edge_mid[fi * 3 + 2];
			long sub[4][3];
			int si;

			sub[0][0] = a;  sub[0][1] = ab; sub[0][2] = ca;
			sub[1][0] = ab; sub[1][1] = b;  sub[1][2] = bc;
			sub[2][0] = ca; sub[2][1] = bc; sub[2][2] = c;
			sub[3][0] = ab; sub[3][1] = bc; sub[3][2] = ca;
			for (si = 0; si < 4; si++)
			{
				long i0 = sub[si][0], i1 = sub[si][1], i2 = sub[si][2];
				double p0[3], p1[3], p2[3], g[3], navg[3];
				long out_t = fi * 4L + si;

				p0[0] = verts[i0].position.x; p0[1] = verts[i0].position.y; p0[2] = verts[i0].position.z;
				p1[0] = verts[i1].position.x; p1[1] = verts[i1].position.y; p1[2] = verts[i1].position.z;
				p2[0] = verts[i2].position.x; p2[1] = verts[i2].position.y; p2[2] = verts[i2].position.z;
				v3_tri_area(p0, p1, p2, g);
				navg[0] = verts[i0].normal.i + verts[i1].normal.i + verts[i2].normal.i;
				navg[1] = verts[i0].normal.j + verts[i1].normal.j + verts[i2].normal.j;
				navg[2] = verts[i0].normal.k + verts[i1].normal.k + verts[i2].normal.k;
				if (v3_dot(g, navg) > 0.0)
				{
					long tmp = i1;
					i1 = i2;
					i2 = tmp;
				}
				tris[out_t * 3 + 0] = (unsigned short)i0;
				tris[out_t * 3 + 1] = (unsigned short)i1;
				tris[out_t * 3 + 2] = (unsigned short)i2;
			}
		}

		chief_fill_uncompressed_tbn(verts, vcount, tris, tcount);
		chief_free(tz); chief_free(uv); chief_free(etbl); chief_free(edge_mid);
		*out_verts = verts;
		*out_vcount = vcount;
		*out_tris = tris;
		*out_tcount = tcount;
		return 1;
	}
}

/* ---------- 2. Visor surround seal() (parts.py lines 58-130) */

/* Fritsch-Carlson / SciPy PCHIP 1D interpolation on 11 knots */
static double chief_pchip_eval(double const *xk, double const *yk, int n, double x)
{
	double h[16], delta[16], d[16];
	int i, seg;
	double t, t2, t3, h00, h10, h01, h11;

	for (i = 0; i < n - 1; i++)
	{
		h[i] = xk[i + 1] - xk[i];
		delta[i] = (yk[i + 1] - yk[i]) / h[i];
	}
	for (i = 1; i < n - 1; i++)
	{
		if (delta[i - 1] * delta[i] <= 0.0)
		{
			d[i] = 0.0;
		}
		else
		{
			double w1 = 2.0 * h[i] + h[i - 1];
			double w2 = h[i] + 2.0 * h[i - 1];
			d[i] = (w1 + w2) / (w1 / delta[i - 1] + w2 / delta[i]);
		}
	}
	/* Endpoint slopes (SciPy _edge_case) */
	{
		double d0 = ((2.0 * h[0] + h[1]) * delta[0] - h[0] * delta[1]) / (h[0] + h[1]);
		if (chief_sign(d0) != chief_sign(delta[0]))
			d0 = 0.0;
		else if (chief_sign(delta[0]) != chief_sign(delta[1]) && fabs(d0) > fabs(3.0 * delta[0]))
			d0 = 3.0 * delta[0];
		d[0] = d0;
	}
	{
		int m = n - 1;
		double dm = ((2.0 * h[m - 1] + h[m - 2]) * delta[m - 1] - h[m - 1] * delta[m - 2]) / (h[m - 1] + h[m - 2]);
		if (chief_sign(dm) != chief_sign(delta[m - 1]))
			dm = 0.0;
		else if (chief_sign(delta[m - 1]) != chief_sign(delta[m - 2]) && fabs(dm) > fabs(3.0 * delta[m - 1]))
			dm = 3.0 * delta[m - 1];
		d[m] = dm;
	}

	seg = 0;
	for (i = 0; i < n - 2; i++)
	{
		if (x >= xk[i + 1])
			seg = i + 1;
	}
	t = (x - xk[seg]) / h[seg];
	t2 = t * t;
	t3 = t2 * t;
	h00 = 2.0 * t3 - 3.0 * t2 + 1.0;
	h10 = t3 - 2.0 * t2 + t;
	h01 = -2.0 * t3 + 3.0 * t2;
	h11 = t3 - t2;
	return h00 * yk[seg] + h10 * h[seg] * d[seg] + h01 * yk[seg + 1] + h11 * h[seg] * d[seg + 1];
}

static void chief_dp_split_rings(
	double const rings[12][801][3],
	int i,
	int j,
	double tol,
	unsigned char keep[801])
{
	double best_err = 0.0;
	int best_k = i;
	int k, r;
	double inv_span = 1.0 / (double)(j - i);

	for (k = i; k <= j; k++)
	{
		double a = (double)(k - i) * inv_span;
		double max_r_err = 0.0;

		for (r = 0; r < 12; r++)
		{
			double lx = (1.0 - a) * rings[r][i][0] + a * rings[r][j][0] - rings[r][k][0];
			double ly = (1.0 - a) * rings[r][i][1] + a * rings[r][j][1] - rings[r][k][1];
			double lz = (1.0 - a) * rings[r][i][2] + a * rings[r][j][2] - rings[r][k][2];
			double err = sqrt(lx * lx + ly * ly + lz * lz);

			if (err > max_r_err)
				max_r_err = err;
		}
		if (max_r_err > best_err)
		{
			best_err = max_r_err;
			best_k = k;
		}
	}
	if (best_err > tol && best_k > i && best_k < j)
	{
		keep[best_k] = 1;
		chief_dp_split_rings(rings, i, best_k, tol, keep);
		chief_dp_split_rings(rings, best_k, j, tol, keep);
	}
}

static int chief_build_seal(
	struct chief_build_ctx const *ctx,
	struct chief_shell_mesh const *body,
	int tier,
	struct actor_chief_attach_mesh *out)
{
	static double const seed_x[11] = { 0.0, 0.24, 0.48, 0.72, 0.88, 0.94, 0.98, 1.2, 1.33, 1.44, 1.5 };
	static double const seed_y[11] = { 635.2, 635.3, 637.0, 640.6, 644.1, 649.3, 653.4, 655.2, 654.0, 654.7, 656.7 };
	static double const temple_pts[5][2] =
	{
		{ 1.524 * 44.0, 657.7 },
		{ 1.540 * 44.0, 659.5 },
		{ 1.537 * 44.0, 661.9 },
		{ 1.505 * 44.0, 666.2 },
		{ 1.460 * 44.0, 672.8 }
	};
	static double const section[12][2] =
	{
		{ -0.51, -0.44 }, { -0.16, 0.46 }, { -0.035, 0.64 }, { 0.09, 0.71 },
		{  0.22,  0.63 }, {  0.29, 0.45 }, {  0.32,  0.23 }, { 0.39, 0.22 },
		{  0.49,  0.30 }, {  0.62, 0.27 }, {  0.73,  0.16 }, { 0.81, -0.32 }
	};
	static int const rows_t0[8] = { 0, 1, 3, 5, 6, 8, 10, 11 };
	static int const rows_t1[7] = { 0, 1, 3, 5, 6, 10, 11 };

	double *shell_tris = NULL;
	double *shell_centers = NULL;
	long shell_count = 0, fi, i, j;
	struct chief_kdtree kd;
	double arc[613][2];
	double arc_u[613];
	double raw_curve[801][2];
	double curve[801][2];
	double tangent[801][2];
	double width[801];
	double temple[801];
	double (*rings)[801][3] = NULL;
	unsigned char keep[801];
	int ix[801];
	int nix = 0;
	int const *rows = (tier == 0) ? rows_t0 : rows_t1;
	int nrows = (tier == 0) ? 8 : 7;
	double tol = (tier == 0) ? 0.12 : 0.26;
	struct chief_attach_builder ab;
	int ok = 0;

	memset(&kd, 0, sizeof(kd));
	memset(&ab, 0, sizeof(ab));

	/* Collect helmet triangles (ids == 0) */
	for (fi = 0; fi < body->tcount; fi++)
		if (body->ids[fi] == 0)
			shell_count++;
	if (shell_count <= 0)
		return 0;

	shell_tris = (double *)malloc((size_t)shell_count * 9UL * sizeof(double));
	shell_centers = (double *)malloc((size_t)shell_count * 3UL * sizeof(double));
	rings = (double (*)[801][3])malloc(12UL * 801UL * 3UL * sizeof(double));
	if (!shell_tris || !shell_centers || !rings)
		goto cleanup;

	{
		long si = 0;
		for (fi = 0; fi < body->tcount; fi++)
		{
			if (body->ids[fi] != 0)
				continue;
			{
				double const *p0 = body->verts[body->faces[fi * 3 + 0]].p;
				double const *p1 = body->verts[body->faces[fi * 3 + 1]].p;
				double const *p2 = body->verts[body->faces[fi * 3 + 2]].p;
				int k;

				for (k = 0; k < 3; k++)
				{
					shell_tris[si * 9 + 0 + k] = p0[k];
					shell_tris[si * 9 + 3 + k] = p1[k];
					shell_tris[si * 9 + 6 + k] = p2[k];
					shell_centers[si * 3 + k] = (p0[k] + p1[k] + p2[k]) / 3.0;
				}
				si++;
			}
		}
	}
	if (!chief_kdtree_build(&kd, shell_centers, shell_count, 3))
		goto cleanup;

	/* Bisect 302 angles [0..1.505] step 0.005 against helmet shell */
	for (i = 0; i < 302; i++)
	{
		double ang = (double)i * 0.005;
		double seed = chief_pchip_eval(seed_x, seed_y, 11, ang);
		double lo = seed - 1.6;
		double hi = seed + 1.6;
		double ray_a[3];
		int it;

		ray_a[0] = cos(ang); ray_a[1] = sin(ang); ray_a[2] = 0.0;
		for (it = 0; it < 10; it++)
		{
			double mid = 0.5 * (lo + hi);
			double o[3];
			long sel[128];
			double d2s[128];
			int got;
			double max_dz = -10.0;
			int si;

			chief_visor_skin(ctx->visor_coeff, ang, (mid - 654.0) / 20.0, o);
			got = chief_kdtree_knn(&kd, o, 128, sel, d2s);
			for (si = 0; si < got; si++)
			{
				double const *tri = &shell_tris[sel[si] * 9];
				double e[3], f[3], ef[3], t_v[3], fa[3], ae[3];
				double det, dx, dy, dz;

				v3_sub(&tri[3], &tri[0], e);
				v3_sub(&tri[6], &tri[0], f);
				v3_cross(e, f, ef);
				det = v3_dot(ef, ray_a);
				v3_sub(o, &tri[0], t_v);
				v3_cross(f, ray_a, fa);
				v3_cross(ray_a, e, ae);
				dx = v3_dot(t_v, fa) / (det + 1e-20);
				dy = v3_dot(t_v, ae) / (det + 1e-20);
				dz = -v3_dot(t_v, ef) / (det + 1e-20);
				if (dx >= -1e-4 && dy >= -1e-4 && dx + dy <= 1.00001 && fabs(dz) < 11.0)
				{
					if (dz > max_dz)
						max_dz = dz;
				}
			}
			if (max_dz > 0.0)
				lo = mid;
			else
				hi = mid;
		}
		arc[306 + i][0] = ang * 44.0;
		arc[306 + i][1] = 0.5 * (lo + hi);
	}
	for (i = 0; i < 5; i++)
	{
		arc[306 + 302 + i][0] = temple_pts[i][0];
		arc[306 + 302 + i][1] = temple_pts[i][1];
	}
	/* Mirror negative-angle side: arc[0..305] = arc[612..307] * (-1, 1) */
	for (i = 0; i < 306; i++)
	{
		arc[i][0] = -arc[612 - i][0];
		arc[i][1] = arc[612 - i][1];
	}

	/* Resample uniformly by arc length to 801 samples */
	arc_u[0] = 0.0;
	for (i = 1; i < 613; i++)
		arc_u[i] = arc_u[i - 1] + chief_hypot(arc[i][0] - arc[i - 1][0], arc[i][1] - arc[i - 1][1]);
	{
		double u_max = arc_u[612];
		long seg = 0;

		for (i = 0; i < 801; i++)
		{
			double s = u_max * ((double)i / 800.0);
			double t;

			while (seg < 611 && arc_u[seg + 1] < s)
				seg++;
			t = (arc_u[seg + 1] > arc_u[seg]) ? (s - arc_u[seg]) / (arc_u[seg + 1] - arc_u[seg]) : 0.0;
			raw_curve[i][0] = arc[seg][0] + t * (arc[seg + 1][0] - arc[seg][0]);
			raw_curve[i][1] = arc[seg][1] + t * (arc[seg + 1][1] - arc[seg][1]);
		}
	}

	/* 1D Gaussian filter sigma = 2.35, mode = 'nearest' (truncate=4 -> radius=9) */
	{
		double kern[19];
		double ksum = 0.0;
		int r;

		for (r = -9; r <= 9; r++)
		{
			double v = exp(-0.5 * ((double)r / 2.35) * ((double)r / 2.35));
			kern[r + 9] = v;
			ksum += v;
		}
		for (r = 0; r < 19; r++)
			kern[r] /= ksum;
		for (i = 0; i < 801; i++)
		{
			double sx = 0.0, sy = 0.0;
			for (r = -9; r <= 9; r++)
			{
				long idx = i + r;
				if (idx < 0) idx = 0;
				if (idx > 800) idx = 800;
				sx += kern[r + 9] * raw_curve[idx][0];
				sy += kern[r + 9] * raw_curve[idx][1];
			}
			curve[i][0] = sx;
			curve[i][1] = sy;
		}
	}

	/* Tangent, curvature-limited width, and 12 section rings */
	{
		double ds = arc_u[612] / 800.0;

		for (i = 0; i < 801; i++)
		{
			double gx, gy, gl;

			if (i == 0)
			{
				gx = curve[1][0] - curve[0][0];
				gy = curve[1][1] - curve[0][1];
			}
			else if (i == 800)
			{
				gx = curve[800][0] - curve[799][0];
				gy = curve[800][1] - curve[799][1];
			}
			else
			{
				gx = 0.5 * (curve[i + 1][0] - curve[i - 1][0]);
				gy = 0.5 * (curve[i + 1][1] - curve[i - 1][1]);
			}
			gl = chief_max(1e-14, chief_hypot(gx, gy));
			tangent[i][0] = gx / gl;
			tangent[i][1] = gy / gl;
			temple[i] = chief_smooth((curve[i][1] - 654.9) / 7.0);
		}
		for (i = 0; i < 801; i++)
		{
			double tx, ty, turn;

			if (i == 0)
			{
				tx = tangent[1][0] - tangent[0][0];
				ty = tangent[1][1] - tangent[0][1];
			}
			else if (i == 800)
			{
				tx = tangent[800][0] - tangent[799][0];
				ty = tangent[800][1] - tangent[799][1];
			}
			else
			{
				tx = 0.5 * (tangent[i + 1][0] - tangent[i - 1][0]);
				ty = 0.5 * (tangent[i + 1][1] - tangent[i - 1][1]);
			}
			turn = chief_hypot(tx, ty) / ds;
			width[i] = chief_min(1.0, 0.76 / chief_max(turn, 1e-6)) * (1.0 - 0.44 * temple[i]);
		}
		for (j = 0; j < 12; j++)
		{
			double w_s = section[j][0], h_s = section[j][1];

			for (i = 0; i < 801; i++)
			{
				double to_lx = -tangent[i][1];
				double to_ly = tangent[i][0];
				double tt = (curve[i][0] + to_lx * w_s * width[i]) / 44.0;
				double zz = ((curve[i][1] + to_ly * w_s * width[i]) - 654.0) / 20.0;
				double pt_p[3], pt_m[3], pz_p[3], pz_m[3], dt[3], dz[3], n[3], p[3];
				double h_eff = h_s * (1.0 - 0.33 * temple[i]);

				chief_visor_skin(ctx->visor_coeff, tt + 1e-3, zz, pt_p);
				chief_visor_skin(ctx->visor_coeff, tt - 1e-3, zz, pt_m);
				chief_visor_skin(ctx->visor_coeff, tt, zz + 1e-3, pz_p);
				chief_visor_skin(ctx->visor_coeff, tt, zz - 1e-3, pz_m);
				v3_sub(pt_p, pt_m, dt);
				v3_sub(pz_p, pz_m, dz);
				v3_cross(dt, dz, n);
				v3_unit(n);
				chief_visor_skin(ctx->visor_coeff, tt, zz, p);
				rings[j][i][0] = p[0] + n[0] * h_eff;
				rings[j][i][1] = p[1] + n[1] * h_eff;
				rings[j][i][2] = p[2] + n[2] * h_eff;
			}
		}
	}

	/* Adaptive longitudinal cuts shared across all 12 rings */
	memset(keep, 0, sizeof(keep));
	keep[0] = 1; keep[400] = 1; keep[800] = 1;
	chief_dp_split_rings((double const (*)[801][3])rings, 0, 400, tol, keep);
	chief_dp_split_rings((double const (*)[801][3])rings, 400, 800, tol, keep);
	for (i = 0; i < 801; i++)
	{
		if (keep[i])
			ix[nix++] = (int)i;
	}

	/* Emit the two material bands (0..5 id=80, 5..11 id=81) */
	{
		static int const bands[2][3] = { { 0, 5, 80 }, { 5, 11, 81 } };
		int bi;

		for (bi = 0; bi < 2; bi++)
		{
			int first = bands[bi][0], end = bands[bi][1], mat_id = bands[bi][2];
			int nr = end - first + 1;
			double (*band_n)[801][3] = (double (*)[801][3])malloc((size_t)nr * 801UL * 3UL * sizeof(double));
			int keys[8], nkeys = 0;
			int r, c, k;
			long base_v;
			double sign_flip = 1.0;

			if (!band_n)
				goto cleanup;
			for (r = 0; r < nr; r++)
			{
				for (c = 0; c < 801; c++)
				{
					double g1[3], g0[3], n[3];
					int cm = (c > 0) ? c - 1 : 0;
					int cp = (c < 800) ? c + 1 : 800;
					double sc1 = (c == 0 || c == 800) ? 1.0 : 0.5;
					int rm = (r > 0) ? r - 1 : 0;
					int rp = (r < nr - 1) ? r + 1 : nr - 1;
					double sc0 = (r == 0 || r == nr - 1) ? 1.0 : 0.5;

					for (k = 0; k < 3; k++)
					{
						g1[k] = (rings[first + r][cp][k] - rings[first + r][cm][k]) * sc1;
						g0[k] = (rings[first + rp][c][k] - rings[first + rm][c][k]) * sc0;
					}
					v3_cross(g1, g0, n);
					v3_unit(n);
					band_n[r][c][0] = n[0];
					band_n[r][c][1] = n[1];
					band_n[r][c][2] = n[2];
				}
			}
			if (band_n[0][400][0] < 0.0)
				sign_flip = -1.0;

			for (r = 0; r < nrows; r++)
			{
				if (rows[r] >= first && rows[r] <= end)
					keys[nkeys++] = rows[r];
			}

			base_v = ab.vcount;
			for (r = 0; r < nkeys; r++)
			{
				int rk = keys[r];
				for (c = 0; c < nix; c++)
				{
					int ic = ix[c];
					double n[3];
					n[0] = band_n[rk - first][ic][0] * sign_flip;
					n[1] = band_n[rk - first][ic][1] * sign_flip;
					n[2] = band_n[rk - first][ic][2] * sign_flip;
					chief_ab_add_vert(&ab, rings[rk][ic], n, mat_id, 12, 1.0, -1, 0.0);
				}
			}
			for (r = 0; r < nkeys - 1; r++)
			{
				for (c = 0; c < nix - 1; c++)
				{
					long a0 = base_v + (long)r * nix + c;
					long b0 = a0 + 1L;
					long a1 = a0 + nix;
					long b1 = b0 + nix;
					chief_ab_add_tri_cw(&ab, a0, b0, a1);
					chief_ab_add_tri_cw(&ab, a1, b0, b1);
				}
			}
			chief_free(band_n);
		}
	}

	/* Two end caps (id = 81) */
	{
		static int const ends[2][2] = { { 0, 1 }, { 800, 799 } };
		int ei, r;

		for (ei = 0; ei < 2; ei++)
		{
			int e_idx = ends[ei][0], adj_idx = ends[ei][1];
			long base_v = ab.vcount;

			for (r = 0; r < nrows; r++)
			{
				double n[3];
				v3_sub(rings[rows[r]][e_idx], rings[rows[r]][adj_idx], n);
				v3_unit(n);
				chief_ab_add_vert(&ab, rings[rows[r]][e_idx], n, 81, 12, 1.0, -1, 0.0);
			}
			for (r = 1; r < nrows - 1; r++)
				chief_ab_add_tri_cw(&ab, base_v, base_v + r, base_v + r + 1);
		}
	}

	ok = chief_ab_finish(&ab, "chief_r15_seal", 12, out);

cleanup:
	chief_kdtree_free(&kd);
	chief_free(rings);
	chief_free(shell_centers);
	chief_free(shell_tris);
	if (!ok)
		chief_ab_free(&ab);
	return ok;
}

/* ---------- 3. Helmet face() lamps & chin vents (parts.py lines 131-165) */

static int chief_build_face(
	struct chief_build_ctx const *ctx,
	int tier,
	struct actor_chief_attach_mesh *out)
{
	static double const lamp_prof[4][2] = { { 3.45, -0.56 }, { 3.36, 0.34 }, { 2.64, 0.43 }, { 2.42, 0.13 } };
	static int const lamp_band_mat[3] = { 2, 19, 17 };
	static double const lamp_h[2] = { 0.276, 0.748 };
	static double const vent_u[8] = { -1.0, -0.8, 0.8, 1.0, 1.0, 0.8, -0.8, -1.0 };
	static double const vent_v[8] = { -0.5, -1.0, -1.0, -0.5, 0.5, 1.0, 1.0, 0.5 };
	static double const vent_prof[4][3] = { { 9.1, 2.63, -1.2 }, { 9.0, 2.63, 0.76 }, { 7.1, 1.5, 1.05 }, { 6.6, 1.26, 0.23 } };
	static double const vent_ys[3] = { -5.25, 0.0, 5.25 };
	static int const vent_band_mat[3] = { 6, 6, 17 };

	struct chief_attach_builder ab;
	int si;

	if (!ctx->head_unique_valid)
		return 0;
	memset(&ab, 0, sizeof(ab));

	for (si = 0; si < 2; si++)
	{
		double side = (si == 0) ? -1.0 : 1.0;
		double const *a = ctx->head_unique_pts[51];
		double const *b = ctx->head_unique_pts[53];
		double const *c = ctx->head_unique_pts[55];
		double const *d = ctx->head_unique_pts[57];
		double ba[3], da[3], z[3], x[3], y[3];
		int k_seg = (tier == 0) ? 10 : 6;
		double rad[10][3];
		int j, hi, r, d_i;

		v3_sub(b, a, ba);
		v3_sub(d, a, da);
		v3_cross(ba, da, z);
		v3_unit(z);
		if (z[0] < 0.0) { z[0] = -z[0]; z[1] = -z[1]; z[2] = -z[2]; }
		x[0] = ba[0]; x[1] = ba[1]; x[2] = ba[2];
		v3_unit(x);
		v3_cross(z, x, y);
		v3_unit(y);

		for (j = 0; j < k_seg; j++)
		{
			double ang = (double)j * (2.0 * CHIEF_PI / (double)k_seg);
			double ca = cos(ang), sa = sin(ang);
			for (d_i = 0; d_i < 3; d_i++)
				rad[j][d_i] = ca * x[d_i] + sa * y[d_i];
		}

		/* Two lamps per side */
		for (hi = 0; hi < 2; hi++)
		{
			double h = lamp_h[hi];
			double q[3];
			double ring_p[4][10][3];
			double ring_n[4][10][3];

			for (d_i = 0; d_i < 3; d_i++)
				q[d_i] = (a[d_i] * (1.0 - h) + d[d_i] * h) * 0.477 + (b[d_i] * (1.0 - h) + c[d_i] * h) * 0.523;
			for (r = 0; r < 4; r++)
			{
				for (j = 0; j < k_seg; j++)
				{
					double nr[3];
					for (d_i = 0; d_i < 3; d_i++)
						ring_p[r][j][d_i] = (q[d_i] + rad[j][d_i] * lamp_prof[r][0] + z[d_i] * lamp_prof[r][1]) * ((d_i == 1) ? side : 1.0);
					if (r == 0) { nr[0] = rad[j][0]; nr[1] = rad[j][1]; nr[2] = rad[j][2]; }
					else if (r == 1) { nr[0] = rad[j][0] + z[0]; nr[1] = rad[j][1] + z[1]; nr[2] = rad[j][2] + z[2]; v3_unit(nr); }
					else if (r == 2) { nr[0] = z[0] - rad[j][0]; nr[1] = z[1] - rad[j][1]; nr[2] = z[2] - rad[j][2]; v3_unit(nr); }
					else { nr[0] = z[0]; nr[1] = z[1]; nr[2] = z[2]; }
					ring_n[r][j][0] = nr[0];
					ring_n[r][j][1] = nr[1] * side;
					ring_n[r][j][2] = nr[2];
				}
			}

			/* Emit each ring-strip with pure per-material vertices (no UV gutter bleeding) */
			for (r = 0; r < 3; r++)
			{
				int mat = lamp_band_mat[r];
				long b0 = ab.vcount;
				long b1;

				for (j = 0; j < k_seg; j++)
					chief_ab_add_vert(&ab, ring_p[r][j], ring_n[r][j], mat, 12, 1.0, -1, 0.0);
				b1 = ab.vcount;
				for (j = 0; j < k_seg; j++)
					chief_ab_add_vert(&ab, ring_p[r + 1][j], ring_n[r + 1][j], mat, 12, 1.0, -1, 0.0);
				for (j = 0; j < k_seg; j++)
				{
					long jn = (j + 1) % k_seg;
					chief_ab_add_tri_cw(&ab, b0 + j, b0 + jn, b1 + j);
					chief_ab_add_tri_cw(&ab, b1 + j, b0 + jn, b1 + jn);
				}
			}
			/* Inner cap (id = 17) */
			{
				long bc = ab.vcount;
				for (j = 0; j < k_seg; j++)
					chief_ab_add_vert(&ab, ring_p[3][j], ring_n[3][j], 17, 12, 1.0, -1, 0.0);
				for (j = 1; j < k_seg - 1; j++)
					chief_ab_add_tri_cw(&ab, bc, bc + j, bc + j + 1);
			}
		}

		/* Three chin vents per side */
		{
			double const *A = ctx->head_unique_pts[91];
			double const *B = ctx->head_unique_pts[110];
			double const *C = ctx->head_unique_pts[104];
			double const *D = ctx->head_unique_pts[83];
			double X[3], Y[3], Z[3], DA[3], center[3], z_flip[3];
			int vi;

			v3_sub(B, A, X); v3_unit(X);
			v3_sub(D, A, DA);
			v3_cross(X, DA, Z); v3_unit(Z);
			if (Z[0] < 0.0) { Z[0] = -Z[0]; Z[1] = -Z[1]; Z[2] = -Z[2]; }
			v3_cross(Z, X, Y); v3_unit(Y);
			if (Y[2] > 0.0) { Y[0] = -Y[0]; Y[1] = -Y[1]; Y[2] = -Y[2]; }
			for (d_i = 0; d_i < 3; d_i++)
				center[d_i] = 0.25 * (A[d_i] + B[d_i] + C[d_i] + D[d_i]);
			z_flip[0] = Z[0]; z_flip[1] = Z[1] * side; z_flip[2] = Z[2];

			for (vi = 0; vi < 3; vi++)
			{
				double vy = vent_ys[vi];
				double q[4][8][3];

				for (r = 0; r < 4; r++)
				{
					double w = vent_prof[r][0], h = vent_prof[r][1], t = vent_prof[r][2];
					for (j = 0; j < 8; j++)
					{
						double uu = vent_u[j] * w;
						double vv = vent_v[j] * h + vy;
						double cx = uu * (1.0 - 0.006 * vv) - 0.31 * vv;
						for (d_i = 0; d_i < 3; d_i++)
							q[r][j][d_i] = (center[d_i] + cx * X[d_i] + vv * Y[d_i] + t * Z[d_i]) * ((d_i == 1) ? side : 1.0);
					}
				}
				/* Strip 0->1 (id=6) and 1->2 (id=6) share ring 1; strip 2->3 (id=17) split; cap (id=7) split */
				for (r = 0; r < 3; r++)
				{
					int mat = vent_band_mat[r];
					long b0 = ab.vcount;
					long b1;

					for (j = 0; j < 8; j++)
						chief_ab_add_vert(&ab, q[r][j], z_flip, mat, 12, 1.0, -1, 0.0);
					b1 = ab.vcount;
					for (j = 0; j < 8; j++)
						chief_ab_add_vert(&ab, q[r + 1][j], z_flip, mat, 12, 1.0, -1, 0.0);
					for (j = 0; j < 8; j++)
					{
						long jn = (j + 1) % 8;
						chief_ab_add_tri_cw(&ab, b0 + j, b0 + jn, b1 + j);
						chief_ab_add_tri_cw(&ab, b1 + j, b0 + jn, b1 + jn);
					}
				}
				{
					long bc = ab.vcount;
					for (j = 0; j < 8; j++)
						chief_ab_add_vert(&ab, q[3][j], z_flip, 7, 12, 1.0, -1, 0.0);
					for (j = 1; j < 7; j++)
						chief_ab_add_tri_cw(&ab, bc, bc + j, bc + j + 1);
				}
			}
		}
	}
	return chief_ab_finish(&ab, "chief_r15_face", 12, out);
}

/* ---------- 4. Boot sole tread() (parts.py lines 166-186) */

static void chief_emit_lug(
	struct chief_attach_builder *ab,
	double side,
	short node,
	double x,
	double y,
	double l,
	double w,
	double depth)
{
	static double const corners[4][2] = { { -0.5, -0.5 }, { 0.5, -0.5 }, { 0.5, 0.5 }, { -0.5, 0.5 } };
	static double const cap_n[3] = { 0.07, 0.0, -1.0 };
	double shrinks[3];
	double ds[3];
	double q[3][4][3];
	double n[3][4][3];
	int r, j;
	long base_v;

	shrinks[0] = 1.0; shrinks[1] = 1.0; shrinks[2] = 0.84;
	ds[0] = 2.1; ds[1] = -0.62 * depth; ds[2] = -depth;

	for (r = 0; r < 3; r++)
	{
		double mean[3] = { 0.0, 0.0, 0.0 };
		for (j = 0; j < 4; j++)
		{
			double qx = corners[j][0] * l * shrinks[r] + x;
			double qy = corners[j][1] * w * shrinks[r] + y;
			q[r][j][0] = qx;
			q[r][j][1] = side * (62.0 + qy);
			q[r][j][2] = ds[r] + 0.067 * chief_max(qx - 7.0, 0.0);
			mean[0] += q[r][j][0]; mean[1] += q[r][j][1]; mean[2] += q[r][j][2];
		}
		mean[0] *= 0.25; mean[1] *= 0.25; mean[2] *= 0.25;
		for (j = 0; j < 4; j++)
		{
			v3_sub(q[r][j], mean, n[r][j]);
			v3_unit(n[r][j]);
			if (r == 2)
			{
				n[r][j][2] = -2.0;
				v3_unit(n[r][j]);
			}
		}
	}

	base_v = ab->vcount;
	for (r = 0; r < 3; r++)
		for (j = 0; j < 4; j++)
			chief_ab_add_vert(ab, q[r][j], n[r][j], 56, node, 1.0, -1, 0.0);
	for (r = 0; r < 2; r++)
	{
		for (j = 0; j < 4; j++)
		{
			long jn = (j + 1) % 4;
			long a0 = base_v + r * 4L + j;
			long b0 = base_v + r * 4L + jn;
			long a1 = a0 + 4L;
			long b1 = b0 + 4L;
			chief_ab_add_tri_cw(ab, a0, b0, a1);
			chief_ab_add_tri_cw(ab, a1, b0, b1);
		}
	}

	base_v = ab->vcount;
	for (j = 0; j < 4; j++)
		chief_ab_add_vert(ab, q[2][j], cap_n, 56, node, 1.0, -1, 0.0);
	chief_ab_add_tri_cw(ab, base_v, base_v + 1, base_v + 2);
	chief_ab_add_tri_cw(ab, base_v, base_v + 2, base_v + 3);
}

static int chief_build_tread(int tier, struct actor_chief_attach_mesh *out)
{
	static double const center_lugs[5][3] =
	{
		{ -55.0, 14.0, 23.0 }, { -38.5, 14.0, 26.0 }, { 15.0, 12.0, 27.0 },
		{  30.5, 14.0, 27.0 }, {  47.0, 14.0, 23.0 }
	};
	static double const perim_lugs[8][2] =
	{
		{ -60.0, 16.0 }, { -47.0, 20.0 }, { -33.0, 22.0 }, { 13.0, 22.0 },
		{  26.0, 21.0 }, {  39.0, 19.0 }, {  52.0, 16.0 }, { 61.0, 12.0 }
	};
	struct chief_attach_builder ab;
	int si, i;

	memset(&ab, 0, sizeof(ab));
	for (si = 0; si < 2; si++)
	{
		double side = (si == 0) ? 1.0 : -1.0;
		short node = (si == 0) ? 8 : 11;

		for (i = 0; i < 5; i++)
			chief_emit_lug(&ab, side, node, center_lugs[i][0], 0.0, center_lugs[i][1], center_lugs[i][2], 2.0);
		if (tier == 0)
		{
			for (i = 0; i < 8; i++)
			{
				chief_emit_lug(&ab, side, node, perim_lugs[i][0], perim_lugs[i][1], 8.0, 7.0, 3.0);
				chief_emit_lug(&ab, side, node, perim_lugs[i][0], -perim_lugs[i][1], 8.0, 7.0, 3.0);
			}
			chief_emit_lug(&ab, side, node, -65.0, 0.0, 7.0, 12.0, 3.0);
			chief_emit_lug(&ab, side, node, 63.0, 0.0, 7.0, 12.0, 3.0);
		}
	}
	return chief_ab_finish(&ab, "chief_r15_tread", 8, out);
}

/* ---------- 5. Spline fingers() (hardware.py lines 118-145) */

/* Natural cubic spline evaluation (identical to scipy.interpolate.CubicSpline(..., bc_type='natural')) */
static void chief_natural_cubic_spline(
	double const *u,
	double const *y,
	int n,
	double const *ts,
	int nt,
	double *out)
{
	double h[8], a[8], b[8], c[8], rhs[8], m[8];
	int i, j;

	for (i = 0; i < n - 1; i++)
		h[i] = u[i + 1] - u[i];
	m[0] = 0.0;
	m[n - 1] = 0.0;
	if (n > 2)
	{
		int k = n - 2;
		for (i = 0; i < k; i++)
		{
			a[i] = h[i];
			b[i] = 2.0 * (h[i] + h[i + 1]);
			c[i] = h[i + 1];
			rhs[i] = 6.0 * ((y[i + 2] - y[i + 1]) / h[i + 1] - (y[i + 1] - y[i]) / h[i]);
		}
		/* Thomas algorithm */
		for (i = 1; i < k; i++)
		{
			double f = a[i] / b[i - 1];
			b[i] -= f * c[i - 1];
			rhs[i] -= f * rhs[i - 1];
		}
		m[n - 2] = rhs[k - 1] / b[k - 1];
		for (i = k - 2; i >= 0; i--)
			m[i + 1] = (rhs[i] - c[i] * m[i + 2]) / b[i];
	}
	for (j = 0; j < nt; j++)
	{
		double t = ts[j];
		int seg = 0;
		double dx, hi, A_c, B_c, C_c, D_c;

		for (i = 0; i < n - 2; i++)
			if (t >= u[i + 1])
				seg = i + 1;
		hi = h[seg];
		dx = t - u[seg];
		A_c = y[seg];
		B_c = (y[seg + 1] - y[seg]) / hi - hi * (2.0 * m[seg] + m[seg + 1]) / 6.0;
		C_c = 0.5 * m[seg];
		D_c = (m[seg + 1] - m[seg]) / (6.0 * hi);
		out[j] = A_c + dx * (B_c + dx * (C_c + dx * D_c));
	}
}

static void chief_emit_finger(
	struct chief_attach_builder *ab,
	double const path[][3],
	int path_n,
	double r,
	short node,
	double side,
	int tier)
{
	int k_seg = (tier == 0) ? 8 : 5;
	int n_samp = (tier == 0) ? 9 : 6;
	int n_rings = n_samp + 1;
	double u[8], ts[10], coord[8], c[10][3], tang[10][3];
	double width[10];
	int i, j, d;
	long base_v;

	u[0] = 0.0;
	for (i = 1; i < path_n; i++)
	{
		double dx = path[i][0] - path[i - 1][0];
		double dy = path[i][1] - path[i - 1][1];
		double dz = path[i][2] - path[i - 1][2];
		u[i] = u[i - 1] + sqrt(dx * dx + dy * dy + dz * dz);
	}
	for (i = 0; i < n_samp; i++)
		ts[i] = u[path_n - 1] * ((double)i / (double)(n_samp - 1));
	for (d = 0; d < 3; d++)
	{
		double out_c[10];
		for (i = 0; i < path_n; i++)
			coord[i] = path[i][d];
		chief_natural_cubic_spline(u, coord, path_n, ts, n_samp, out_c);
		for (i = 0; i < n_samp; i++)
			c[i][d] = out_c[i];
	}
	for (i = 0; i < n_samp; i++)
	{
		int im = (i > 0) ? i - 1 : 0;
		int ip = (i < n_samp - 1) ? i + 1 : n_samp - 1;
		double sc = (i == 0 || i == n_samp - 1) ? 1.0 : 0.5;
		for (d = 0; d < 3; d++)
			tang[i][d] = (c[ip][d] - c[im][d]) * sc;
		v3_unit(tang[i]);
	}
	for (d = 0; d < 3; d++)
	{
		c[n_samp][d] = c[n_samp - 1][d] + r * 0.75 * tang[n_samp - 1][d];
		tang[n_samp][d] = tang[n_samp - 1][d];
	}
	for (i = 0; i < n_rings; i++)
		width[i] = 1.0;
	width[n_rings - 1] = 0.66;
	width[n_rings / 2] = 0.91;

	base_v = ab->vcount;
	for (i = 0; i < n_rings; i++)
	{
		double ref_x[3] = { 1.0, 0.0, 0.0 };
		double B[3], A[3];

		v3_cross(tang[i], ref_x, B);
		v3_unit(B);
		v3_cross(B, tang[i], A);
		v3_unit(A);

		for (j = 0; j < k_seg; j++)
		{
			double ang = (double)j * (2.0 * CHIEF_PI / (double)k_seg);
			double ca = cos(ang), sa = sin(ang);
			double nm[3], q[3];

			for (d = 0; d < 3; d++)
			{
				nm[d] = A[d] * ca + B[d] * sa;
				q[d] = c[i][d] + nm[d] * r * width[i];
			}
			if (i == n_rings - 1)
			{
				for (d = 0; d < 3; d++)
					nm[d] += 1.3 * tang[i][d];
				v3_unit(nm);
			}
			q[1] *= side;
			nm[1] *= side;
			chief_ab_add_vert(ab, q, nm, 69, node, 1.0, -1, 0.0);
		}
	}

	for (i = 0; i < n_rings - 1; i++)
	{
		for (j = 0; j < k_seg; j++)
		{
			long jn = (j + 1) % k_seg;
			long a0 = base_v + i * k_seg + j;
			long b0 = base_v + i * k_seg + jn;
			long a1 = a0 + k_seg;
			long b1 = b0 + k_seg;
			chief_ab_add_tri_cw(ab, a0, b0, a1);
			chief_ab_add_tri_cw(ab, a1, b0, b1);
		}
	}
	{
		long tip_base = base_v + (n_rings - 1) * k_seg;
		for (j = 1; j < k_seg - 1; j++)
			chief_ab_add_tri_cw(ab, tip_base, tip_base + j, tip_base + j + 1);
	}
}

static int chief_build_digits(int tier, struct actor_chief_attach_mesh *out)
{
	static double const finger_xs[4] = { 0.3, 11.75, 23.5, 35.25 };
	static double const thumb_path[5][3] =
	{
		{ 31.0, 125.0, 329.0 }, { 35.0, 119.0, 326.0 }, { 36.4, 112.0, 323.8 },
		{ 35.0, 106.0, 321.0 }, { 31.0, 102.0, 316.0 }
	};
	struct chief_attach_builder ab;
	int si, fi;

	memset(&ab, 0, sizeof(ab));
	for (si = 0; si < 2; si++)
	{
		double side = (si == 0) ? 1.0 : -1.0;
		short node = (si == 0) ? 17 : 18;

		for (fi = 0; fi < 4; fi++)
		{
			double x = finger_xs[fi];
			double z = 296.7 - (double)fi * 0.88;
			double path[7][3];

			path[0][0] = x;        path[0][1] = 132.0; path[0][2] = 318.0;
			path[1][0] = x;        path[1][1] = 135.0; path[1][2] = 310.0;
			path[2][0] = x;        path[2][1] = 133.5; path[2][2] = z + 6.0;
			path[3][0] = x;        path[3][1] = 128.0; path[3][2] = z + 0.25;
			path[4][0] = x + 0.44; path[4][1] = 119.0; path[4][2] = z - 3.6;
			path[5][0] = x + 0.9;  path[5][1] = 112.0; path[5][2] = z - 4.1;
			path[6][0] = x + 1.28; path[6][1] = 107.7; path[6][2] = z - 1.54;
			chief_emit_finger(&ab, path, 7, 5.88, node, side, tier);
		}
		chief_emit_finger(&ab, thumb_path, 5, 6.2, node, side, tier);
	}
	return chief_ab_finish(&ab, "chief_r15_digits", 17, out);
}

/* ---------- 6. Barycentric UV-projected fittings panels() (hardware.py lines 5-116) */

struct chief_prof_step
{
	double scale;
	double height;
	int mat;
};

struct chief_panel_proj
{
	struct chief_shell_mesh const *body;
	long *choices;
	double *inv; /* 9 * count: 3x3 inverse of [uv0 1; uv1 1; uv2 1] */
	long count;
};

static void chief_proj_free(struct chief_panel_proj *pr)
{
	if (!pr)
		return;
	chief_free(pr->choices);
	chief_free(pr->inv);
	memset(pr, 0, sizeof(*pr));
}

static int chief_proj_init(
	struct chief_panel_proj *pr,
	struct chief_shell_mesh const *body,
	int tag,
	int side)
{
	long fi, cnt = 0;

	memset(pr, 0, sizeof(*pr));
	pr->body = body;
	pr->choices = (long *)malloc((size_t)body->tcount * sizeof(long));
	pr->inv = (double *)malloc((size_t)body->tcount * 9UL * sizeof(double));
	if (!pr->choices || !pr->inv)
	{
		chief_proj_free(pr);
		return 0;
	}

	for (fi = 0; fi < body->tcount; fi++)
	{
		long i0, i1, i2;
		double u0, v0, u1, v1, u2, v2, det;
		double *im;

		if ((int)body->ids[fi] != tag)
			continue;
		i0 = body->faces[fi * 3 + 0];
		i1 = body->faces[fi * 3 + 1];
		i2 = body->faces[fi * 3 + 2];
		if (side != 0)
		{
			double yavg = (body->verts[i0].p[1] + body->verts[i1].p[1] + body->verts[i2].p[1]) / 3.0;
			if (yavg * (double)side <= 0.0)
				continue;
		}
		if (tag == 34)
		{
			double xmin = chief_min(body->verts[i0].p[0], chief_min(body->verts[i1].p[0], body->verts[i2].p[0]));
			if (xmin <= 34.0)
				continue;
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
		/* Matrix M = [u0 v0 1; u1 v1 1; u2 v2 1]; bary = [px py 1] @ inv(M) */
		det = u0 * (v1 - v2) - v0 * (u1 - u2) + (u1 * v2 - v1 * u2);
		if (fabs(det) <= 1e-7)
			continue;
		im = &pr->inv[cnt * 9L];
		/* inv(M) row-major:
		   col0 of inv = [(v1-v2), (u2-u1), (u1*v2-u2*v1)] / det
		   col1 of inv = [(v2-v0), (u0-u2), (u2*v0-u0*v2)] / det
		   col2 of inv = [(v0-v1), (u1-u0), (u0*v1-u1*v0)] / det */
		im[0] = (v1 - v2) / det;         im[1] = (v2 - v0) / det;         im[2] = (v0 - v1) / det;
		im[3] = (u2 - u1) / det;         im[4] = (u0 - u2) / det;         im[5] = (u1 - u0) / det;
		im[6] = (u1 * v2 - u2 * v1) / det; im[7] = (u2 * v0 - u0 * v2) / det; im[8] = (u0 * v1 - u1 * v0) / det;
		pr->choices[cnt++] = fi;
	}
	pr->count = cnt;
	return (cnt > 0) ? 1 : 0;
}

static int chief_proj_sample(
	struct chief_panel_proj const *pr,
	double px,
	double py,
	double height,
	double out_xyz[3],
	double out_nrm[3],
	short *out_n0,
	double *out_w0,
	short *out_n1,
	double *out_w1)
{
	long i, best_i = -1L;
	double best_min_b = -1e18;
	double best_b0 = 0.0, best_b1 = 0.0, best_b2 = 0.0;
	long fi, i0, i1, i2;
	struct chief_vert const *v0, *v1, *v2;
	int k;

	for (i = 0; i < pr->count; i++)
	{
		double const *im = &pr->inv[i * 9L];
		double b0 = px * im[0] + py * im[3] + im[6];
		double b1 = px * im[1] + py * im[4] + im[7];
		double b2 = px * im[2] + py * im[5] + im[8];
		double mb = chief_min(b0, chief_min(b1, b2));

		if (mb > best_min_b)
		{
			best_min_b = mb;
			best_i = i;
			best_b0 = b0;
			best_b1 = b1;
			best_b2 = b2;
		}
	}
	if (best_i < 0 || best_min_b < -0.48)
		return 0;

	fi = pr->choices[best_i];
	i0 = pr->body->faces[fi * 3 + 0];
	i1 = pr->body->faces[fi * 3 + 1];
	i2 = pr->body->faces[fi * 3 + 2];
	v0 = &pr->body->verts[i0];
	v1 = &pr->body->verts[i1];
	v2 = &pr->body->verts[i2];

	for (k = 0; k < 3; k++)
		out_nrm[k] = best_b0 * v0->n[k] + best_b1 * v1->n[k] + best_b2 * v2->n[k];
	v3_unit(out_nrm);
	for (k = 0; k < 3; k++)
		out_xyz[k] = best_b0 * v0->p[k] + best_b1 * v1->p[k] + best_b2 * v2->p[k] + out_nrm[k] * height;

	if (out_n0)
	{
		chief_skin_bary_top2(v0, v1, v2,
			chief_max(best_b0, 0.0), chief_max(best_b1, 0.0), chief_max(best_b2, 0.0),
			out_n0, out_w0, out_n1, out_w1);
	}
	return 1;
}

static int chief_emit_panel_poly(
	struct chief_attach_builder *ab,
	struct chief_panel_proj const *pr,
	int tier,
	double const corners[][2],
	int n_corners,
	struct chief_prof_step const *raw_prof,
	int raw_nprof)
{
	double poly[32][2];
	int k = n_corners;
	struct chief_prof_step prof[8];
	int nprof = raw_nprof;
	double cx = 0.0, cy = 0.0;
	double min_x = 1e9, max_x = -1e9, min_y = 1e9, max_y = -1e9;
	double ring_xyz[4][32][3];
	double ring_nrm[4][32][3];
	double center_xyz[3], center_nrm[3];
	short anchor_n0 = 0, anchor_n1 = -1;
	double anchor_w0 = 1.0, anchor_w1 = 0.0;
	int i, r;

	for (i = 0; i < n_corners; i++)
	{
		double x = corners[i][0], y = corners[i][1];
		cx += x; cy += y;
		if (x < min_x) min_x = x;
		if (x > max_x) max_x = x;
		if (y < min_y) min_y = y;
		if (y > max_y) max_y = y;
		poly[i][0] = x;
		poly[i][1] = y;
	}
	cx /= (double)n_corners;
	cy /= (double)n_corners;

	/* Tier 0 corner bevel when max span > 8 (hardware.py lines 22-23) */
	if (tier == 0 && chief_max(max_x - min_x, max_y - min_y) > 8.0)
	{
		double bev[32][2];
		for (i = 0; i < n_corners; i++)
		{
			int prev = (i + n_corners - 1) % n_corners;
			int next = (i + 1) % n_corners;
			bev[i * 2 + 0][0] = poly[i][0] + 0.13 * (poly[prev][0] - poly[i][0]);
			bev[i * 2 + 0][1] = poly[i][1] + 0.13 * (poly[prev][1] - poly[i][1]);
			bev[i * 2 + 1][0] = poly[i][0] + 0.13 * (poly[next][0] - poly[i][0]);
			bev[i * 2 + 1][1] = poly[i][1] + 0.13 * (poly[next][1] - poly[i][1]);
		}
		k = n_corners * 2;
		memcpy(poly, bev, (size_t)k * 2UL * sizeof(double));
	}

	/* Profile thinning (hardware.py lines 24-25) */
	if (raw_nprof > 3)
	{
		int wp = 0;
		prof[wp++] = raw_prof[0];
		if (tier == 0 || raw_nprof > 4)
			prof[wp++] = raw_prof[raw_nprof / 2];
		prof[wp++] = raw_prof[raw_nprof - 1];
		nprof = wp;
	}
	else
	{
		for (i = 0; i < raw_nprof; i++)
			prof[i] = raw_prof[i];
		nprof = raw_nprof;
	}

	/* MANDATORY center-anchor weight rule: sample center point first and copy
	 * its top-2 normalized bone pair to EVERY vertex of this fitting! */
	if (!chief_proj_sample(pr, cx, cy, prof[nprof - 1].height,
			center_xyz, center_nrm, &anchor_n0, &anchor_w0, &anchor_n1, &anchor_w1))
	{
		return 0;
	}

	if (tier == 2)
	{
		/* Crowd tier: cap only */
		long base_v, center_v;
		int cap_mat = prof[nprof - 1].mat;
		double sc = prof[nprof - 1].scale;
		double ht = prof[nprof - 1].height;

		for (i = 0; i < k; i++)
		{
			double px = cx + sc * (poly[i][0] - cx);
			double py = cy + sc * (poly[i][1] - cy);
			if (!chief_proj_sample(pr, px, py, ht, ring_xyz[0][i], ring_nrm[0][i], NULL, NULL, NULL, NULL))
				return 0;
		}
		base_v = ab->vcount;
		for (i = 0; i < k; i++)
			chief_ab_add_vert(ab, ring_xyz[0][i], ring_nrm[0][i], cap_mat, anchor_n0, anchor_w0, anchor_n1, anchor_w1);
		center_v = chief_ab_add_vert(ab, center_xyz, center_nrm, cap_mat, anchor_n0, anchor_w0, anchor_n1, anchor_w1);
		for (i = 0; i < k; i++)
			chief_ab_add_tri_cw(ab, base_v + i, base_v + ((i + 1) % k), center_v);
		return 1;
	}

	/* Tiers 0 & 1: full bevel rings + cap */
	for (r = 0; r < nprof; r++)
	{
		double sc = prof[r].scale;
		double ht = prof[r].height;
		for (i = 0; i < k; i++)
		{
			double px = cx + sc * (poly[i][0] - cx);
			double py = cy + sc * (poly[i][1] - cy);
			if (!chief_proj_sample(pr, px, py, ht, ring_xyz[r][i], ring_nrm[r][i], NULL, NULL, NULL, NULL))
				return 0;
		}
	}

	/* Tilt base ring normals outward toward skirt flank (hardware.py lines 54-55) */
	{
		double mean[3] = { 0.0, 0.0, 0.0 };
		for (i = 0; i < k; i++)
		{
			mean[0] += ring_xyz[0][i][0];
			mean[1] += ring_xyz[0][i][1];
			mean[2] += ring_xyz[0][i][2];
		}
		mean[0] /= (double)k; mean[1] /= (double)k; mean[2] /= (double)k;
		for (i = 0; i < k; i++)
		{
			double flank[3];
			v3_sub(ring_xyz[0][i], mean, flank);
			v3_unit(flank);
			ring_nrm[0][i][0] = ring_nrm[0][i][0] * 0.27 + flank[0];
			ring_nrm[0][i][1] = ring_nrm[0][i][1] * 0.27 + flank[1];
			ring_nrm[0][i][2] = ring_nrm[0][i][2] * 0.27 + flank[2];
			v3_unit(ring_nrm[0][i]);
		}
	}

	/* Emit strips with per-material vertices so UV gutter tiles never bleed */
	{
		long top_ring_base = -1L;
		long center_v;

		for (r = 0; r < nprof - 1; r++)
		{
			int mat = prof[r + 1].mat;
			long b0, b1;

			if (r > 0 && prof[r].mat == mat && top_ring_base >= 0)
			{
				b0 = top_ring_base;
			}
			else
			{
				b0 = ab->vcount;
				for (i = 0; i < k; i++)
					chief_ab_add_vert(ab, ring_xyz[r][i], ring_nrm[r][i], mat, anchor_n0, anchor_w0, anchor_n1, anchor_w1);
			}
			b1 = ab->vcount;
			for (i = 0; i < k; i++)
				chief_ab_add_vert(ab, ring_xyz[r + 1][i], ring_nrm[r + 1][i], mat, anchor_n0, anchor_w0, anchor_n1, anchor_w1);
			for (i = 0; i < k; i++)
			{
				long jn = (i + 1) % k;
				chief_ab_add_tri_cw(ab, b0 + i, b0 + jn, b1 + i);
				chief_ab_add_tri_cw(ab, b1 + i, b0 + jn, b1 + jn);
			}
			top_ring_base = b1;
		}
		/* Cap shares top_ring_base (same material prof[nprof - 1].mat) */
		center_v = chief_ab_add_vert(ab, center_xyz, center_nrm, prof[nprof - 1].mat,
			anchor_n0, anchor_w0, anchor_n1, anchor_w1);
		for (i = 0; i < k; i++)
			chief_ab_add_tri_cw(ab, top_ring_base + i, top_ring_base + ((i + 1) % k), center_v);
	}
	return 1;
}

static int chief_emit_panel_box(
	struct chief_attach_builder *ab,
	struct chief_panel_proj const *pr,
	int tier,
	double x,
	double y,
	double w,
	double h,
	struct chief_prof_step const *prof,
	int nprof)
{
	double box[4][2];

	box[0][0] = x - 0.5 * w; box[0][1] = y - 0.5 * h;
	box[1][0] = x + 0.5 * w; box[1][1] = y - 0.5 * h;
	box[2][0] = x + 0.5 * w; box[2][1] = y + 0.5 * h;
	box[3][0] = x - 0.5 * w; box[3][1] = y + 0.5 * h;
	return chief_emit_panel_poly(ab, pr, tier, box, 4, prof, nprof);
}

static int chief_build_fittings(
	struct chief_shell_mesh const *body,
	int tier,
	struct actor_chief_attach_mesh *out)
{
	static struct chief_prof_step const p_bezel[7] =
	{
		{ 1.03, -0.64, 70 }, { 1.03, 0.08, 70 }, { 0.96, 0.84, 70 }, { 0.90, 1.02, 70 },
		{ 0.86,  0.87, 71 }, { 0.80, 0.19, 71 }, { 0.75, 0.19, 71 }
	};
	static struct chief_prof_step const p_glint[5] =
	{
		{ 1.24, 0.15, 71 }, { 1.17, 0.42, 71 }, { 0.99, 0.54, 72 }, { 0.79, 0.66, 72 }, { 0.54, 0.72, 72 }
	};
	static struct chief_prof_step const p_frame[6] =
	{
		{ 1.0, -0.42, 60 }, { 0.99, 0.4, 60 }, { 0.94, 1.1, 73 },
		{ 0.87, 1.45, 73 }, { 0.78, 0.6, 74 }, { 0.71, 0.6, 74 }
	};
	static struct chief_prof_step const p_latch[4] =
	{
		{ 1.0, 0.32, 60 }, { 0.97, 1.52, 60 }, { 0.87, 2.09, 74 }, { 0.79, 2.24, 74 }
	};
	static struct chief_prof_step const p_lknob[2] =
	{
		{ 1.0, 2.04, 60 }, { 0.90, 2.48, 60 }
	};
	static struct chief_prof_step const p_sigcov[3] =
	{
		{ 1.0, -0.56, 70 }, { 0.96, 0.41, 70 }, { 0.85, 0.47, 73 }
	};
	static struct chief_prof_step const p_sigbar[3] =
	{
		{ 1.0, 0.13, 73 }, { 0.97, 0.61, 72 }, { 0.83, 0.84, 72 }
	};
	static struct chief_prof_step const p_pbar[3] =
	{
		{ 1.0, -0.5, 60 }, { 0.94, 0.48, 73 }, { 0.81, 0.55, 74 }
	};
	static struct chief_prof_step const p_rail_out[3] =
	{
		{ 1.0, -0.45, 60 }, { 0.99, 0.44, 60 }, { 0.86, 0.87, 74 }
	};
	static struct chief_prof_step const p_rail_in[3] =
	{
		{ 1.0, 0.63, 60 }, { 0.91, 1.14, 73 }, { 0.77, 1.34, 72 }
	};
	static struct chief_prof_step const p_ret[3] =
	{
		{ 1.0, -0.41, 60 }, { 0.94, 0.67, 73 }, { 0.67, 1.0, 72 }
	};
	static struct chief_prof_step const p_rubber[4] =
	{
		{ 1.0, -0.8, 77 }, { 1.0, 0.28, 77 }, { 0.94, 1.28, 78 }, { 0.79, 1.62, 78 }
	};
	static struct chief_prof_step const p_pelvis[5] =
	{
		{ 1.0, -1.06, 77 }, { 1.0, 0.11, 77 }, { 0.975, 0.27, 77 }, { 0.94, 1.04, 76 }, { 0.82, 1.47, 76 }
	};
	static struct chief_prof_step const p_cuff_side[4] =
	{
		{ 1.0, -1.1, 60 }, { 1.0, 0.07, 60 }, { 0.95, 0.34, 67 }, { 0.84, 0.67, 67 }
	};
	static struct chief_prof_step const p_cuff_mid[4] =
	{
		{ 1.0, -0.8, 60 }, { 1.0, 0.18, 60 }, { 0.91, 0.72, 67 }, { 0.73, 1.28, 67 }
	};
	static struct chief_prof_step const p_ind[3] =
	{
		{ 1.0, -0.5, 60 }, { 1.0, 0.35, 60 }, { 0.79, 0.71, 66 }
	};
	static struct chief_prof_step const p_rib1[3] =
	{
		{ 1.0, -0.6, 60 }, { 0.98, 0.31, 60 }, { 0.83, 0.97, 67 }
	};
	static struct chief_prof_step const p_rib2[3] =
	{
		{ 1.0, -0.65, 60 }, { 0.98, 0.26, 60 }, { 0.83, 1.06, 67 }
	};

	struct chief_attach_builder ab;
	struct chief_panel_proj pr;
	int si, i;

	memset(&ab, 0, sizeof(ab));
	memset(&pr, 0, sizeof(pr));

	/* 1. Shoulder optics (tag 45, side +1, -1) */
	for (si = 0; si < 2; si++)
	{
		static double const opt1[5][2] = { { 478.9, 293.2 }, { 491.5, 298.2 }, { 491.4, 300.8 }, { 486.2, 306.9 }, { 479.0, 307.2 } };
		static double const opt2[5][2] = { { 488.4, 308.2 }, { 493.2, 303.8 }, { 497.3, 303.8 }, { 497.1, 313.2 }, { 488.5, 313.3 } };
		static double const glints[6][4] =
		{
			{ 482.3, 297.6, 2.3, 1.4 }, { 486.7, 299.9, 1.7, 2.3 }, { 483.7, 303.1, 2.1, 1.2 },
			{ 482.2, 301.4, 1.1, 2.6 }, { 494.2, 306.5, 1.7, 1.1 }, { 491.7, 310.5, 1.4, 1.2 }
		};
		int side = (si == 0) ? 1 : -1;

		if (!chief_proj_init(&pr, body, 45, side)) goto fail;
		if (!chief_emit_panel_poly(&ab, &pr, tier, opt1, 5, p_bezel, 7)) goto fail;
		if (!chief_emit_panel_poly(&ab, &pr, tier, opt2, 5, p_bezel, 7)) goto fail;
		for (i = 0; i < 6; i++)
			if (!chief_emit_panel_box(&ab, &pr, tier, glints[i][0], glints[i][1], glints[i][2], glints[i][3], p_glint, 5))
				goto fail;
		chief_proj_free(&pr);
	}

	/* 2. Rear latch, lower-right pack signals, and pack bars (tag 53, side 0) */
	{
		static double const hourglass[12][2] =
		{
			{ 415.8, 240.0 }, { 465.2, 240.0 }, { 465.2, 244.0 }, { 461.0, 248.0 },
			{ 461.0, 256.0 }, { 465.0, 260.0 }, { 465.0, 264.0 }, { 416.0, 264.0 },
			{ 416.0, 260.0 }, { 420.0, 256.0 }, { 420.0, 248.0 }, { 416.0, 244.0 }
		};

		if (!chief_proj_init(&pr, body, 53, 0)) goto fail;
		if (!chief_emit_panel_poly(&ab, &pr, tier, hourglass, 12, p_frame, 6)) goto fail;
		if (!chief_emit_panel_box(&ab, &pr, tier, 440.4, 252.0, 22.0, 20.6, p_latch, 4)) goto fail;
		if (!chief_emit_panel_box(&ab, &pr, tier, 434.5, 246.8, 3.0, 1.45, p_lknob, 2)) goto fail;
		if (!chief_emit_panel_box(&ab, &pr, tier, 434.5, 249.4, 3.0, 1.45, p_lknob, 2)) goto fail;
		if (!chief_emit_panel_box(&ab, &pr, tier, 462.2, 200.2, 10.3, 9.4, p_sigcov, 3)) goto fail;
		if (!chief_emit_panel_box(&ab, &pr, tier, 462.2, 198.2, 8.2, 2.9, p_sigbar, 3)) goto fail;
		if (!chief_emit_panel_box(&ab, &pr, tier, 462.2, 202.3, 8.2, 2.9, p_sigbar, 3)) goto fail;
		if (!chief_emit_panel_box(&ab, &pr, tier, 429.0, 213.5, 20.0, 3.1, p_pbar, 3)) goto fail;
		if (!chief_emit_panel_box(&ab, &pr, tier, 452.0, 213.5, 20.0, 3.1, p_pbar, 3)) goto fail;
		chief_proj_free(&pr);
	}

	/* 3. Paired stepped side rails and small returns (tag 42, side +1, -1) */
	for (si = 0; si < 2; si++)
	{
		static double const rails[7][2] =
		{
			{ 260, 368 }, { 252, 382 }, { 244, 398 }, { 241, 426 },
			{ 242, 444 }, { 243, 460 }, { 245, 471 }
		};
		static double const rets[8][2] =
		{
			{ 251, 368 }, { 246, 381 }, { 237, 394 }, { 230, 407 },
			{ 228, 426 }, { 230, 442 }, { 232, 459 }, { 235, 468 }
		};
		int side = (si == 0) ? 1 : -1;

		if (!chief_proj_init(&pr, body, 42, side)) goto fail;
		for (i = 0; i < 7; i++)
		{
			if (!chief_emit_panel_box(&ab, &pr, tier, rails[i][0], rails[i][1], 8.0, 8.0, p_rail_out, 3)) goto fail;
			if (!chief_emit_panel_box(&ab, &pr, tier, rails[i][0], rails[i][1], 5.4, 2.85, p_rail_in, 3)) goto fail;
		}
		for (i = 0; i < 8; i++)
			if (!chief_emit_panel_box(&ab, &pr, tier, rets[i][0], rets[i][1], 4.25, 4.15, p_ret, 3)) goto fail;
		chief_proj_free(&pr);
	}

	/* 4. Belt rubber pads (tag 45, side 0) */
	{
		static double const belt_c[6][2] =
		{
			{ 429.5, 465.0 }, { 429.5, 454.0 }, { 432.0, 451.0 },
			{ 449.0, 451.0 }, { 451.5, 454.0 }, { 451.5, 465.0 }
		};
		static double const belt_s[4][2] =
		{
			{ 32.7, 454.0 }, { 43.8, 463.0 }, { 44.1, 468.0 }, { 32.7, 466.0 }
		};

		if (!chief_proj_init(&pr, body, 45, 0)) goto fail;
		if (!chief_emit_panel_poly(&ab, &pr, tier, belt_c, 6, p_rubber, 4)) goto fail;
		for (si = 0; si < 2; si++)
		{
			double s = (si == 0) ? -1.0 : 1.0;
			double pts[4][2];
			for (i = 0; i < 4; i++)
			{
				pts[i][0] = 440.5 + s * belt_s[i][0];
				pts[i][1] = belt_s[i][1];
			}
			if (!chief_emit_panel_poly(&ab, &pr, tier, pts, 4, p_rubber, 4)) goto fail;
		}
		chief_proj_free(&pr);
	}

	/* 5. Olive pelvic plate (tag 34, side 0, YZ projection) */
	{
		static double const pelv[8][2] =
		{
			{ -16, -411 }, { -13, -419 }, { 13, -419 }, { 16, -411 },
			{  11, -363 }, {   9, -361 }, { -9, -361 }, { -11, -363 }
		};

		if (!chief_proj_init(&pr, body, 34, 0)) goto fail;
		if (!chief_emit_panel_poly(&ab, &pr, tier, pelv, 8, p_pelvis, 5)) goto fail;
		chief_proj_free(&pr);
	}

	/* 6. Forearm cuffs (tag 31, side -1, +1) */
	for (si = 0; si < 2; si++)
	{
		static double const cuff_line[10][2] =
		{
			{ 55, 152.9 }, { 66, 154 }, { 78, 159 }, { 93, 174 }, { 102, 174 },
			{ 102, 205 }, { 86, 205 }, { 83, 203 }, { 81, 181 }, { 72, 164 }
		};
		static double const cuff_mid[4][2] =
		{
			{ 105, 166 }, { 119, 166 }, { 119, 204 }, { 106, 204 }
		};
		int side = (si == 0) ? -1 : 1;
		int mi;

		if (!chief_proj_init(&pr, body, 31, side)) goto fail;
		for (mi = 0; mi < 2; mi++)
		{
			double mirror = (mi == 0) ? -1.0 : 1.0;
			double pts[10][2];
			for (i = 0; i < 10; i++)
			{
				pts[i][0] = 112.0 + mirror * (cuff_line[i][0] - 112.0);
				pts[i][1] = cuff_line[i][1];
			}
			if (!chief_emit_panel_poly(&ab, &pr, tier, pts, 10, p_cuff_side, 4)) goto fail;
		}
		if (!chief_emit_panel_poly(&ab, &pr, tier, cuff_mid, 4, p_cuff_mid, 4)) goto fail;
		chief_proj_free(&pr);
	}

	/* 7. Indicators & chest/side bellows pads (side -1, +1) */
	for (si = 0; si < 2; si++)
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
		if (!chief_emit_panel_box(&ab, &pr, tier, 492.0, 406.0, 8.4, 8.35, p_rib1, 3)) goto fail;
		if (!chief_emit_panel_box(&ab, &pr, tier, 492.0, 416.0, 8.4, 8.35, p_rib1, 3)) goto fail;
		if (!chief_emit_panel_box(&ab, &pr, tier, 302.0, 402.0, 13.4, 10.8, p_rib2, 3)) goto fail;
		if (!chief_emit_panel_box(&ab, &pr, tier, 302.0, 414.0, 13.4, 10.8, p_rib2, 3)) goto fail;
		if (!chief_emit_panel_box(&ab, &pr, tier, 302.0, 426.0, 13.4, 10.8, p_rib2, 3)) goto fail;
		chief_proj_free(&pr);
	}

	return chief_ab_finish(&ab, "chief_r15_fittings", 6, out);

fail:
	chief_proj_free(&pr);
	chief_ab_free(&ab);
	return 0;
}

/* ---------- assemble one complete tier */

static int chief_build_one_tier_with_ctx(
	struct chief_build_ctx const *ctx,
	struct actor_chief_input const *input,
	int tier,
	struct actor_chief_tier_result *out)
{
	struct chief_shell_mesh body;
	struct model_vertex_uncompressed *sverts = NULL;
	unsigned short *stris = NULL;
	float inv_su = (input->uv_scale_u > 1e-6f || input->uv_scale_u < -1e-6f) ? (1.0f / input->uv_scale_u) : 1.0f;
	float inv_sv = (input->uv_scale_v > 1e-6f || input->uv_scale_v < -1e-6f) ? (1.0f / input->uv_scale_v) : 1.0f;
	long i, ai;

	memset(out, 0, sizeof(*out));
	memset(&body, 0, sizeof(body));
	out->tier = tier;

	if (tier < 0 || tier >= ACTOR_CHIEF_TIER_COUNT)
		return 0;

	if (!chief_build_shell(ctx, input, tier, &body))
		return 0;

	/* Pack shell into Halo model_vertex_uncompressed (WU, pre-divided UVs, CW outward winding) */
	sverts = (struct model_vertex_uncompressed *)malloc((size_t)body.vcount * sizeof(*sverts));
	stris = (unsigned short *)malloc((size_t)body.tcount * 3UL * sizeof(unsigned short));
	if (!sverts || !stris)
	{
		chief_free(sverts);
		chief_free(stris);
		chief_shell_free(&body);
		return 0;
	}
	for (i = 0; i < body.vcount; i++)
	{
		struct chief_vert const *sv = &body.verts[i];
		struct model_vertex_uncompressed *dv = &sverts[i];

		dv->position.x = (real)(sv->p[0] * 0.001);
		dv->position.y = (real)(sv->p[1] * 0.001);
		dv->position.z = (real)(sv->p[2] * 0.001);
		dv->normal.i = (real)sv->n[0];
		dv->normal.j = (real)sv->n[1];
		dv->normal.k = (real)sv->n[2];
		dv->tangent.i = (real)sv->t[0];
		dv->tangent.j = (real)sv->t[1];
		dv->tangent.k = (real)sv->t[2];
		dv->binormal.i = (real)sv->b[0];
		dv->binormal.j = (real)sv->b[1];
		dv->binormal.k = (real)sv->b[2];
		dv->texcoord.x = (real)(sv->uv[0] * (double)inv_su);
		dv->texcoord.y = (real)(sv->uv[1] * (double)inv_sv);
		dv->nodes[0] = sv->n0;
		dv->nodes[1] = (sv->n1 >= 0) ? sv->n1 : sv->n0;
		dv->node_weights[0] = (real)sv->w0;
		dv->node_weights[1] = (sv->n1 >= 0) ? (real)sv->w1 : 0.0f;
	}
	for (i = 0; i < body.tcount * 3L; i++)
		stris[i] = (unsigned short)body.faces[i];

	out->shell_verts = sverts;
	out->shell_vcount = body.vcount;
	out->shell_tris = stris;
	out->shell_tcount = body.tcount;
	out->min_area_ratio = body.min_area_ratio;
	out->displaced_positions = body.displaced_positions;

	/* Build visor (part 3) */
	if (!chief_build_visor(ctx, input, tier,
			&out->visor_verts, &out->visor_vcount, &out->visor_tris, &out->visor_tcount))
	{
		chief_shell_free(&body);
		actor_chief_tier_free(out);
		return 0;
	}

	/* Build separate attachment parts (all shader_index = 2, bind-space WU) */
	if (tier < 2)
	{
		if (!chief_build_seal(ctx, &body, tier, &out->attachments[out->attachment_count])) goto fail_attach;
		out->attachment_count++;
		if (!chief_build_face(ctx, tier, &out->attachments[out->attachment_count])) goto fail_attach;
		out->attachment_count++;
		if (!chief_build_tread(tier, &out->attachments[out->attachment_count])) goto fail_attach;
		out->attachment_count++;
		if (!chief_build_fittings(&body, tier, &out->attachments[out->attachment_count])) goto fail_attach;
		out->attachment_count++;
		if (!chief_build_digits(tier, &out->attachments[out->attachment_count])) goto fail_attach;
		out->attachment_count++;
	}
	else if (tier == 2)
	{
		if (!chief_build_digits(tier, &out->attachments[out->attachment_count])) goto fail_attach;
		out->attachment_count++;
		if (!chief_build_fittings(&body, tier, &out->attachments[out->attachment_count])) goto fail_attach;
		out->attachment_count++;
		if (!chief_build_face(ctx, tier, &out->attachments[out->attachment_count])) goto fail_attach;
		out->attachment_count++;
	}

	out->total_verts = out->shell_vcount + out->visor_vcount;
	out->total_tris = out->shell_tcount + out->visor_tcount;
	for (ai = 0; ai < out->attachment_count; ai++)
	{
		out->total_verts += out->attachments[ai].vcount;
		out->total_tris += out->attachments[ai].tcount;
	}
	out->valid = 1;
	chief_shell_free(&body);
	return 1;

fail_attach:
	chief_shell_free(&body);
	actor_chief_tier_free(out);
	return 0;
}

/* ---------- public API */

void actor_chief_tier_free(struct actor_chief_tier_result *res)
{
	long i;

	if (!res)
		return;
	chief_free(res->shell_verts);
	chief_free(res->shell_tris);
	chief_free(res->visor_verts);
	chief_free(res->visor_tris);
	for (i = 0; i < ACTOR_CHIEF_ATTACH_MAX; i++)
	{
		chief_free(res->attachments[i].pos);
		chief_free(res->attachments[i].nrm);
		chief_free(res->attachments[i].uv);
		chief_free(res->attachments[i].tris);
		chief_free(res->attachments[i].nodes2);
		chief_free(res->attachments[i].weights2);
	}
	memset(res, 0, sizeof(*res));
}

int actor_chief_build_all(
	struct actor_chief_input const *input,
	int build_far_tier,
	struct actor_chief_tier_result out_tiers[ACTOR_CHIEF_TIER_COUNT])
{
	struct chief_build_ctx ctx;
	int t, max_tier = build_far_tier ? ACTOR_CHIEF_TIER_FAR : ACTOR_CHIEF_TIER_CROWD;

	if (!out_tiers)
		return 0;
	for (t = 0; t < ACTOR_CHIEF_TIER_COUNT; t++)
		memset(&out_tiers[t], 0, sizeof(out_tiers[t]));

	if (!chief_ctx_init(&ctx, input))
		return 0;

	for (t = 0; t <= max_tier; t++)
	{
		if (!chief_build_one_tier_with_ctx(&ctx, input, t, &out_tiers[t]))
		{
			int j;
			for (j = 0; j < t; j++)
				actor_chief_tier_free(&out_tiers[j]);
			chief_ctx_free(&ctx);
			return 0;
		}
	}
	chief_ctx_free(&ctx);
	return 1;
}

int actor_chief_build_tier(
	struct actor_chief_input const *input,
	int tier,
	struct actor_chief_tier_result *out)
{
	struct chief_build_ctx ctx;
	int ok;

	if (!out || tier < 0 || tier >= ACTOR_CHIEF_TIER_COUNT)
		return 0;
	memset(out, 0, sizeof(*out));
	if (!chief_ctx_init(&ctx, input))
		return 0;
	ok = chief_build_one_tier_with_ctx(&ctx, input, tier, out);
	chief_ctx_free(&ctx);
	return ok;
}
