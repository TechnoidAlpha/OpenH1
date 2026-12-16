/*
WARTHOG_TIRES_3D.C

F8 #1 & Wave D.3: Real 3D Displaced Warthog Tires & Scorpion Tank Track Cleats.

When a map's tags load:
1. Warthog wheels: locates low-poly stock Warthog wheel geometry parts
   (high-detail LODs, compressed model vertices, <= 1200 vertices) and replaces
   their vertex and index buffers with watertight K=4 (or K=3) subdivided,
   physically displaced 3D tire meshes:
   - True cylindrical rounding + pneumatic crown profile (eliminating the
     12-gon polygon silhouette),
   - Raised 3D rubber chevron tread lugs driven by base_map high-pass luma
     blended with an analytic 26-lug off-road chevron + staggered shoulder
     block pattern,
   - Convex rubber sidewall bulge and radial shoulder buttresses,
   - Deep recessed metallic rim dish, sculpted spokes (driven by
     multipurpose_map red metal mask + base_map luma), and raised center hub,
   - Area-weighted smooth normals with a 55-degree crease threshold and
     Gram-Schmidt re-orthogonalized tangent frames.
2. Scorpion tank tracks: locates Scorpion tread geometry parts (e.g.
   vehicles\scorpion\shaders\scorpion treads / treads), analyzes each track
   pod's local loop frame, scroll axis, and exact 128-bin physical perimeter
   arc-length, applies watertight long-edge refinement + K=4 (or K=3)
   subdivision, and displaces ONLY the outer tread contact belt along its
   loop-plane smooth outward normal with heavy armored tank track cleats /
   grousers (raised transverse steel bars, recessed hinge-pin gaps, beveled
   outer shoulders tapering cleanly to 0 at left/right edges, and a subtle
   center guide-horn groove), with recomputed crease-aware normals and TBN.

Original vertex/triangle buffers are backed up verbatim and restored cleanly
in warthog_tires_3d_tags_unloaded() before map deregistration.
*/

/* ---------- headers */

#include "cseries.h"
#include "cseries/cseries_windows.h"
#include "errors.h"
#include "bitmaps/bitmap_group.h"
#include "bitmaps/bitmap_group_runtime.h"
#include "cache/cache_files.h"
#include "cache/texture_cache.h"
#include "math/real_math.h"
#include "models/model_definitions.h"
#include "rasterizer/rasterizer.h"
#include "rasterizer/rasterizer_geometry.h"
#include "rasterizer/rasterizer_model_types.h"
#include "shaders/shader_definitions.h"
#include "tag_files/tag_groups.h"
#include "warthog_tires_3d.h"
#include "model_tessellate.h"

#include <float.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xtl.h>

/* ---------- external declarations */

extern D3DDevice *global_d3d_device;

boolean tag_index_is_group(long tag_index, long group_tag);
char *tag_get_name(long tag_index);
void platform_log(char const *format, ...);
void d3d8_geometry_named(const void *base, unsigned long size, const char *name);
void d3d8_geometry_unnamed(const void *base);

/* (port/linux/src/xbox_texture_decode.c, matching port/linux/src/xgpu.h) */
struct xgpu_texture_description
{
	DWORD format;
	unsigned long width, height, depth, levels;
	BOOL cube_map;
	BOOL linear;
	BOOL compressed;
	unsigned long pitch;
	BOOL hires;
	BOOL hires_coverage;
	BOOL hires_point_threshold;
	BOOL hires_msdf;
};

void xgpu_texture_describe(DWORD format_word, DWORD size_word, struct xgpu_texture_description *description);
BOOL xgpu_texture_decode_level(const struct xgpu_texture_description *description, unsigned long level,
	const unsigned char *source, const DWORD *palette, DWORD *destination);
void xgpu_texture_decode_dxt(const struct xgpu_texture_description *description, unsigned long level,
	const unsigned char *source, DWORD *destination);

/* ---------- constants */

enum
{
	_wt3d_part_stripped_bit = 0,
	_wt3d_part_local_nodes_bit = 1,
	_wt3d_shader_type_model = 4,
	_wt3d_kind_none = 0,
	_wt3d_kind_warthog_tire = 1,
	_wt3d_kind_scorpion_tread = 2,
	WT3D_MAX_BACKUPS = 128,
	WT3D_MAX_WHEEL_GROUPS = 32,
	WT3D_MAX_TREAD_PODS = 32,
	WT3D_SCORPION_ARC_BINS = 128,
	WT3D_SCORPION_DEFAULT_CLEATS = 24,
	WT3D_SCORPION_MIN_CLEATS = 18,
	WT3D_SCORPION_MAX_CLEATS = 30,
	WT3D_SCORPION_MAX_REFINE_PASSES = 4,
	WT3D_SCORPION_MAX_REFINED_TRIS = 2200,
	WT3D_SCORPION_MAX_REFINED_VERTS = 6000,
	WT3D_MAX_ORIG_VERTICES = 1200,
	WT3D_K4_TRI_THRESHOLD = 550,
	WT3D_MAX_SUBDIV_VERTICES = 60000,
	WT3D_MAX_SUBDIV_TRIANGLES = 24000,
};

#define WT3D_PI 3.14159265358979323846f
#define WT3D_TWO_PI 6.28318530717958647692f
/* cos(55 degrees) */
#define WT3D_CREASE_COS 0.573576436f

/* ---------- structures */

/* This build's model geometry, part and shader reference (as models.c and
mod_models.c define them; no shared header declares them). */
struct wt3d_model_geometry
{
	byte reserved[0x24];
	struct tag_block parts;
};

struct wt3d_model_geometry_part
{
	unsigned long flags;
	short shader_index;
	char previous_part_index;
	char next_part_index;
	short centroid_primary_node_index;
	short centroid_secondary_node_index;
	real centroid_primary_node_weight;
	real centroid_secondary_node_weight;
	real_point3d centroid;
	struct tag_block uncompressed_vertices;
	struct tag_block compressed_vertices;
	struct tag_block triangles;
	struct triangle_buffer triangle_buffer;
	struct vertex_buffer vertex_buffer;
};

struct wt3d_model_shader_reference
{
	struct tag_reference shader;
	short permutation_index;
	word pad;
	long unused[3];
};

/* shader_model fields needed to decode base_map, multipurpose_map and scroll animation */
struct wt3d_shader_model
{
	struct shader shader;
	word flags;
	short type;
	byte reserved2C[0x9C - 0x2C];
	real map_u_scale;
	real map_v_scale;
	struct tag_reference base_map;
	byte reservedB4[0xBC - 0xB4];
	struct tag_reference multipurpose_map;
	byte reservedCC[0xFC - 0xCC];
	struct shader_texture_animation texture_animation;
};

typedef char wt3d_verify_geometry_size[sizeof(struct wt3d_model_geometry) == 0x30 ? 1 : -1];
typedef char wt3d_verify_part_size[sizeof(struct wt3d_model_geometry_part) == 0x68 ? 1 : -1];
typedef char wt3d_verify_shader_ref_size[sizeof(struct wt3d_model_shader_reference) == 0x20 ? 1 : -1];
typedef char wt3d_verify_shader_model_u_scale[offsetof(struct wt3d_shader_model, map_u_scale) == 0x9C ? 1 : -1];
typedef char wt3d_verify_shader_model_base_map[offsetof(struct wt3d_shader_model, base_map.index) == 0xB0 ? 1 : -1];
typedef char wt3d_verify_shader_model_multi_map[offsetof(struct wt3d_shader_model, multipurpose_map.index) == 0xC8 ? 1 : -1];
typedef char wt3d_verify_shader_model_tex_anim[offsetof(struct wt3d_shader_model, texture_animation) == 0xFC ? 1 : -1];

struct wt3d_backup
{
	struct wt3d_model_geometry_part *part;
	struct vertex_buffer orig_vertex_buffer;
	struct triangle_buffer orig_triangle_buffer;
	void *vb_mem;
	boolean vb_contiguous;
	void *ib_mem;
	boolean ib_contiguous;
};

struct wt3d_texture_maps
{
	real *luma;
	real *highpass;
	unsigned long base_w;
	unsigned long base_h;
	real *metal;
	unsigned long multi_w;
	unsigned long multi_h;
	real u_scale;
	real v_scale;
};

struct wt3d_wheel_group
{
	short node_index;
	boolean valid;
	real_point3d center;
	real_vector3d axis_u;
	real_vector3d axis_v;
	real_vector3d axis_a;
	real half_width;
	real radius_outer;
	real radius_rim;
};

struct wt3d_tread_pod
{
	short node_index;
	boolean valid;
	real_point3d center;
	real_point3d bb_min;
	real_point3d bb_max;
	real_vector3d axis_u;
	real_vector3d axis_v;
	real_vector3d axis_a;
	real half_width;
	real u_half;
	real v_half;
	real perimeter;
	real cum_arc[WT3D_SCORPION_ARC_BINS + 1];
	long cleat_count;
};

struct wt3d_edge_entry
{
	unsigned short u_lo;
	unsigned short u_hi;
	long first_vert;
};

/* ---------- globals */

static struct wt3d_backup g_backups[WT3D_MAX_BACKUPS];
static long g_backup_count = 0;

/* ---------- small helpers */

static void safe_free(void *ptr)
{
	if (ptr)
		free(ptr);
}

static void *geometry_mem_alloc(unsigned long size, boolean *contiguous)
{
	void *mem;

	mem = XPhysicalAlloc(size, (unsigned long)-1, 0, PAGE_READWRITE);
	*contiguous = (mem != NULL);
	if (!mem)
		mem = system_malloc((long)size);
	return mem;
}

static void geometry_mem_free(void *mem, boolean contiguous)
{
	if (!mem)
		return;
	if (contiguous)
		XPhysicalFree(mem);
	else
		system_free(mem);
}

static boolean is_finite_real(real v)
{
	return (v >= -FLT_MAX && v <= FLT_MAX);
}

static real clamp01(real x)
{
	if (x < 0.0f)
		return 0.0f;
	if (x > 1.0f)
		return 1.0f;
	return x;
}

static real smoothstep(real edge0, real edge1, real x)
{
	real t;

	if (edge1 <= edge0)
		return x >= edge1 ? 1.0f : 0.0f;
	t = clamp01((x - edge0) / (edge1 - edge0));
	return t * t * (3.0f - 2.0f * t);
}

static real vec3_dot(real_vector3d const *a, real_vector3d const *b)
{
	return a->i * b->i + a->j * b->j + a->k * b->k;
}

static void vec3_cross(real_vector3d const *a, real_vector3d const *b, real_vector3d *out)
{
	real i, j, k;

	i = a->j * b->k - a->k * b->j;
	j = a->k * b->i - a->i * b->k;
	k = a->i * b->j - a->j * b->i;
	out->i = i;
	out->j = j;
	out->k = k;
}

static real vec3_normalize(real_vector3d *v)
{
	real len2, len, inv;

	if (!is_finite_real(v->i) || !is_finite_real(v->j) || !is_finite_real(v->k))
	{
		v->i = 0.0f;
		v->j = 0.0f;
		v->k = 1.0f;
		return 0.0f;
	}
	len2 = v->i * v->i + v->j * v->j + v->k * v->k;
	if (len2 <= 1e-12f)
		return 0.0f;
	len = (real)sqrt((double)len2);
	inv = 1.0f / len;
	v->i = PIN(v->i * inv, -1.0f, 1.0f);
	v->j = PIN(v->j * inv, -1.0f, 1.0f);
	v->k = PIN(v->k * inv, -1.0f, 1.0f);
	return len;
}

static void vec3_ensure_unit(real_vector3d *v, real fi, real fj, real fk)
{
	if (vec3_normalize(v) <= 1e-6f)
	{
		v->i = fi;
		v->j = fj;
		v->k = fk;
	}
}

/* Fold a tag path to lowercase with forward slashes */
static void fold_tag_name(char const *src, char *dst, size_t dst_size)
{
	size_t i;

	if (!src || !dst_size)
	{
		if (dst_size)
			dst[0] = '\0';
		return;
	}
	for (i = 0; src[i] && i + 1 < dst_size; i++)
	{
		char c = src[i];

		if (c == '\\')
			c = '/';
		else if (c >= 'A' && c <= 'Z')
			c = (char)(c - 'A' + 'a');
		dst[i] = c;
	}
	dst[i] = '\0';
}

static boolean shader_name_is_warthog_tire(char const *name)
{
	char folded[256];

	if (!name || !name[0])
		return FALSE;
	fold_tag_name(name, folded, sizeof(folded));
	if (strcmp(folded, "vehicles/warthog/shaders/warthog tires") == 0)
		return TRUE;
	if (strstr(folded, "decal") != NULL || strstr(folded, "tread_mark") != NULL)
		return FALSE;
	if ((strstr(folded, "warthog") != NULL || strstr(folded, "rwarthog") != NULL) &&
		(strstr(folded, "tire") != NULL || strstr(folded, "warthog_tires") != NULL))
	{
		return TRUE;
	}
	return FALSE;
}

static boolean model_name_is_scorpion(char const *name)
{
	char folded[256];

	if (!name || !name[0])
		return FALSE;
	fold_tag_name(name, folded, sizeof(folded));
	return (strstr(folded, "scorpion") != NULL);
}

static boolean shader_name_is_scorpion_tread(char const *name, boolean model_is_scorpion)
{
	char folded[256];

	if (!name || !name[0])
		return FALSE;
	fold_tag_name(name, folded, sizeof(folded));
	if (strcmp(folded, "vehicles/scorpion/shaders/scorpion treads") == 0 ||
		strcmp(folded, "vehicles/scorpion/shaders/treads") == 0)
	{
		return TRUE;
	}
	if (strstr(folded, "decal") != NULL || strstr(folded, "tread_mark") != NULL ||
		strstr(folded, "shroud") != NULL || strstr(folded, "hull") != NULL ||
		strstr(folded, "guard") != NULL)
	{
		return FALSE;
	}
	if (strstr(folded, "tread") != NULL || strstr(folded, "track") != NULL)
	{
		if (model_is_scorpion || strstr(folded, "scorpion") != NULL)
			return TRUE;
	}
	return FALSE;
}

static boolean part_already_backed_up(struct wt3d_model_geometry_part const *part)
{
	long i;

	for (i = 0; i < g_backup_count; i++)
	{
		if (g_backups[i].part == part)
			return TRUE;
	}
	return FALSE;
}

/* ---------- CPU texture map decoding & sampling */

static DWORD *decode_bitmap_2d(
	long bitmap_tag,
	unsigned long *out_width,
	unsigned long *out_height)
{
	struct bitmap_data *bitmap;
	DWORD const *texture;
	D3DLOCKED_RECT locked;
	struct xgpu_texture_description desc;
	DWORD *pixels;
	unsigned long texel_count;

	if (bitmap_tag == NONE || !tag_index_is_group(bitmap_tag, BITMAP_GROUP_TAG))
		return NULL;
	bitmap = bitmap_group_try_and_get_bitmap(bitmap_tag, 0);
	/* 2D textures only, non-palettized (format 17 is P8) */
	if (!bitmap || bitmap->type != 0 || bitmap->format == 17)
		return NULL;
	texture = (DWORD const *)_texture_cache_bitmap_get_hardware_format(bitmap, TRUE, TRUE);
	if (!texture || !texture[1] || texture[1] == 0xFFFFFFFFUL || !texture[3])
		return NULL;
	memset(&desc, 0, sizeof(desc));
	xgpu_texture_describe(texture[3], texture[4], &desc);
	if (!desc.width || !desc.height || desc.width > 2048 || desc.height > 2048 || desc.cube_map || desc.depth > 1)
		return NULL;
	memset(&locked, 0, sizeof(locked));
	IDirect3DTexture8_LockRect((D3DTexture *)texture, 0, &locked, NULL, D3DLOCK_READONLY);
	if (!locked.pBits)
		return NULL;
	texel_count = desc.width * desc.height;
	pixels = (DWORD *)malloc((size_t)texel_count * sizeof(DWORD));
	if (!pixels)
	{
		IDirect3DTexture8_UnlockRect((D3DTexture *)texture, 0);
		return NULL;
	}
	if (desc.compressed)
	{
		xgpu_texture_decode_dxt(&desc, 0, (unsigned char const *)locked.pBits, pixels);
	}
	else if (!xgpu_texture_decode_level(&desc, 0, (unsigned char const *)locked.pBits, NULL, pixels))
	{
		safe_free(pixels);
		IDirect3DTexture8_UnlockRect((D3DTexture *)texture, 0);
		return NULL;
	}
	IDirect3DTexture8_UnlockRect((D3DTexture *)texture, 0);
	*out_width = desc.width;
	*out_height = desc.height;
	return pixels;
}

/* Fast O(w * h) separable wrapping box blur -> normalized high-pass in [0, 1] */
static real *build_highpass_luma(real const *luma, unsigned long w, unsigned long h)
{
	real *temp;
	real *hp;
	long radius;
	long win;
	real inv_win;
	long x, y, k;

	temp = (real *)malloc((size_t)(w * h) * sizeof(real));
	hp = (real *)malloc((size_t)(w * h) * sizeof(real));
	if (!temp || !hp)
	{
		safe_free(temp);
		safe_free(hp);
		return NULL;
	}

	radius = (long)(w / 32);
	if (radius < 2)
		radius = 2;
	if (radius > 16)
		radius = 16;
	win = radius * 2 + 1;
	inv_win = 1.0f / (real)win;

	/* Horizontal wrapping box blur */
	for (y = 0; y < (long)h; y++)
	{
		real const *row = luma + (unsigned long)y * w;
		real *dst = temp + (unsigned long)y * w;
		real sum = 0.0f;

		for (k = -radius; k <= radius; k++)
		{
			long sx = k % (long)w;
			if (sx < 0)
				sx += (long)w;
			sum += row[sx];
		}
		for (x = 0; x < (long)w; x++)
		{
			long rem_x, add_x;

			dst[x] = sum * inv_win;
			rem_x = (x - radius) % (long)w;
			if (rem_x < 0)
				rem_x += (long)w;
			add_x = (x + radius + 1) % (long)w;
			sum += row[add_x] - row[rem_x];
		}
	}

	/* Vertical wrapping box blur + high-pass normalization into [0, 1] */
	for (x = 0; x < (long)w; x++)
	{
		real sum = 0.0f;

		for (k = -radius; k <= radius; k++)
		{
			long sy = k % (long)h;
			if (sy < 0)
				sy += (long)h;
			sum += temp[(unsigned long)sy * w + (unsigned long)x];
		}
		for (y = 0; y < (long)h; y++)
		{
			long rem_y, add_y;
			real blur_val, diff;

			blur_val = sum * inv_win;
			diff = luma[(unsigned long)y * w + (unsigned long)x] - blur_val;
			hp[(unsigned long)y * w + (unsigned long)x] = clamp01(0.5f + diff * 4.5f);

			rem_y = (y - radius) % (long)h;
			if (rem_y < 0)
				rem_y += (long)h;
			add_y = (y + radius + 1) % (long)h;
			sum += temp[(unsigned long)add_y * w + (unsigned long)x] -
				temp[(unsigned long)rem_y * w + (unsigned long)x];
		}
	}

	safe_free(temp);
	return hp;
}

static void tire_maps_load(
	struct wt3d_texture_maps *maps,
	struct model const *model,
	long shader_tag_index)
{
	struct shader const *shader;
	struct wt3d_shader_model const *sm;
	DWORD *pixels;
	unsigned long w, h, i, count;
	real model_u, model_v, shader_u, shader_v;

	memset(maps, 0, sizeof(*maps));
	model_u = (model->base_map_scale.i != 0.0f && is_finite_real(model->base_map_scale.i)) ? model->base_map_scale.i : 1.0f;
	model_v = (model->base_map_scale.j != 0.0f && is_finite_real(model->base_map_scale.j)) ? model->base_map_scale.j : 1.0f;
	maps->u_scale = model_u;
	maps->v_scale = model_v;

	if (shader_tag_index == NONE || !tag_index_is_group(shader_tag_index, SHADER_DEFINITION_TAG))
		return;
	shader = shader_definition_get(shader_tag_index);
	if (!shader || shader->base.type != _wt3d_shader_type_model)
		return;
	sm = (struct wt3d_shader_model const *)shader;

	shader_u = (sm->map_u_scale != 0.0f && is_finite_real(sm->map_u_scale)) ? sm->map_u_scale : 1.0f;
	shader_v = (sm->map_v_scale != 0.0f && is_finite_real(sm->map_v_scale)) ? sm->map_v_scale : 1.0f;
	maps->u_scale = model_u * shader_u;
	maps->v_scale = model_v * shader_v;

	/* Decode base_map -> luma & high-pass luma */
	pixels = decode_bitmap_2d(sm->base_map.index, &w, &h);
	if (pixels)
	{
		count = w * h;
		maps->luma = (real *)malloc((size_t)count * sizeof(real));
		if (maps->luma)
		{
			for (i = 0; i < count; i++)
			{
				DWORD p = pixels[i];
				real r = (real)((p >> 16) & 0xFF) * (1.0f / 255.0f);
				real g = (real)((p >> 8) & 0xFF) * (1.0f / 255.0f);
				real b = (real)(p & 0xFF) * (1.0f / 255.0f);

				maps->luma[i] = 0.299f * r + 0.587f * g + 0.114f * b;
			}
			maps->base_w = w;
			maps->base_h = h;
			maps->highpass = build_highpass_luma(maps->luma, w, h);
		}
		safe_free(pixels);
	}

	/* Decode multipurpose_map -> red channel (metal / reflection mask) */
	pixels = decode_bitmap_2d(sm->multipurpose_map.index, &w, &h);
	if (pixels)
	{
		count = w * h;
		maps->metal = (real *)malloc((size_t)count * sizeof(real));
		if (maps->metal)
		{
			for (i = 0; i < count; i++)
			{
				DWORD p = pixels[i];

				maps->metal[i] = (real)((p >> 16) & 0xFF) * (1.0f / 255.0f);
			}
			maps->multi_w = w;
			maps->multi_h = h;
		}
		safe_free(pixels);
	}
}

static void tire_maps_free(struct wt3d_texture_maps *maps)
{
	safe_free(maps->luma);
	safe_free(maps->highpass);
	safe_free(maps->metal);
	memset(maps, 0, sizeof(*maps));
}

static real sample_bilinear(real const *data, unsigned long w, unsigned long h, real u, real v)
{
	real fu, fv, fx, fy;
	long ix, iy;
	unsigned long x0, y0, x1, y1;
	real c00, c10, c01, c11, c0, c1;

	fu = u - (real)floor((double)u);
	fv = v - (real)floor((double)v);
	if (fu < 0.0f)
		fu += 1.0f;
	if (fv < 0.0f)
		fv += 1.0f;

	fx = fu * (real)w - 0.5f;
	fy = fv * (real)h - 0.5f;
	ix = (long)floor((double)fx);
	iy = (long)floor((double)fy);
	fx -= (real)ix;
	fy -= (real)iy;

	ix %= (long)w;
	if (ix < 0)
		ix += (long)w;
	iy %= (long)h;
	if (iy < 0)
		iy += (long)h;

	x0 = (unsigned long)ix;
	y0 = (unsigned long)iy;
	x1 = (x0 + 1) % w;
	y1 = (y0 + 1) % h;

	c00 = data[y0 * w + x0];
	c10 = data[y0 * w + x1];
	c01 = data[y1 * w + x0];
	c11 = data[y1 * w + x1];
	c0 = c00 + (c10 - c00) * fx;
	c1 = c01 + (c11 - c01) * fx;
	return c0 + (c1 - c0) * fy;
}

/* ---------- 3x3 symmetric Jacobi eigensolver */

static void jacobi_smallest_eigenvector(double const cov[3][3], real_vector3d *out_axis)
{
	static int const pairs[3][2] = { { 0, 1 }, { 0, 2 }, { 1, 2 } };
	double a[3][3];
	double v[3][3];
	int sweep, pair, row, col, best;

	for (row = 0; row < 3; row++)
	{
		for (col = 0; col < 3; col++)
		{
			a[row][col] = cov[row][col];
			v[row][col] = (row == col) ? 1.0 : 0.0;
		}
	}

	for (sweep = 0; sweep < 16; sweep++)
	{
		for (pair = 0; pair < 3; pair++)
		{
			int p = pairs[pair][0];
			int q = pairs[pair][1];
			int r = 3 - p - q;
			double apq = a[p][q];
			double app, aqq, tau, t, c, s, arp, arq;

			if (fabs(apq) < 1e-12)
				continue;
			app = a[p][p];
			aqq = a[q][q];
			tau = (aqq - app) / (2.0 * apq);
			if (tau >= 0.0)
				t = 1.0 / (tau + sqrt(1.0 + tau * tau));
			else
				t = -1.0 / (-tau + sqrt(1.0 + tau * tau));
			c = 1.0 / sqrt(1.0 + t * t);
			s = t * c;

			a[p][p] = app - t * apq;
			a[q][q] = aqq + t * apq;
			a[p][q] = 0.0;
			a[q][p] = 0.0;

			arp = a[r][p];
			arq = a[r][q];
			a[r][p] = c * arp - s * arq;
			a[p][r] = a[r][p];
			a[r][q] = s * arp + c * arq;
			a[q][r] = a[r][q];

			for (row = 0; row < 3; row++)
			{
				double vrp = v[row][p];
				double vrq = v[row][q];

				v[row][p] = c * vrp - s * vrq;
				v[row][q] = s * vrp + c * vrq;
			}
		}
	}

	best = 0;
	if (a[1][1] < a[best][best])
		best = 1;
	if (a[2][2] < a[best][best])
		best = 2;

	out_axis->i = (real)v[0][best];
	out_axis->j = (real)v[1][best];
	out_axis->k = (real)v[2][best];
	vec3_ensure_unit(out_axis, 0.0f, 1.0f, 0.0f);

	/* Orient axle consistently (dominant axis positive; +Y on Warthog wheels) */
	if ((real)fabs((double)out_axis->j) >= (real)fabs((double)out_axis->i) &&
		(real)fabs((double)out_axis->j) >= (real)fabs((double)out_axis->k))
	{
		if (out_axis->j < 0.0f)
		{
			out_axis->i = -out_axis->i;
			out_axis->j = -out_axis->j;
			out_axis->k = -out_axis->k;
		}
	}
	else if ((real)fabs((double)out_axis->i) >= (real)fabs((double)out_axis->k))
	{
		if (out_axis->i < 0.0f)
		{
			out_axis->i = -out_axis->i;
			out_axis->j = -out_axis->j;
			out_axis->k = -out_axis->k;
		}
	}
	else if (out_axis->k < 0.0f)
	{
		out_axis->i = -out_axis->i;
		out_axis->j = -out_axis->j;
		out_axis->k = -out_axis->k;
	}
}

/* ---------- Wheel frame analysis */

static long analyze_wheel_groups(
	struct model_vertex_uncompressed const *verts,
	long vcount,
	unsigned short const *tris,
	long tcount,
	struct wt3d_wheel_group *groups,
	long max_groups)
{
	long group_count = 0;
	long g, t, i, r, c;

	/* Discover distinct wheel nodes from triangles */
	for (t = 0; t < tcount; t++)
	{
		short node0 = verts[tris[t * 3 + 0]].nodes[0];
		boolean found = FALSE;

		for (g = 0; g < group_count; g++)
		{
			if (groups[g].node_index == node0)
			{
				found = TRUE;
				break;
			}
		}
		if (!found && group_count < max_groups)
		{
			memset(&groups[group_count], 0, sizeof(groups[group_count]));
			groups[group_count].node_index = node0;
			group_count++;
		}
	}

	/* Fit centroid, exact axle axis via area-weighted surface covariance, and
	cylindrical extents (W_k, R_outer, R_rim) for each wheel group */
	for (g = 0; g < group_count; g++)
	{
		short node0 = groups[g].node_index;
		double area_sum = 0.0;
		double cx = 0.0, cy = 0.0, cz = 0.0;
		double cov[3][3];
		real_vector3d ref, u_ax, v_ax, a_ax;
		real axial_min = FLT_MAX, axial_max = -FLT_MAX;
		real r_max_init = 0.0f;
		real r_outer = 0.0f;
		double u_ring_sum = 0.0, v_ring_sum = 0.0;
		long ring_count = 0;

		for (t = 0; t < tcount; t++)
		{
			unsigned short ia = tris[t * 3 + 0];
			unsigned short ib = tris[t * 3 + 1];
			unsigned short ic = tris[t * 3 + 2];
			real_vector3d e1, e2, cr;
			double area;

			if (verts[ia].nodes[0] != node0)
				continue;
			e1.i = verts[ib].position.x - verts[ia].position.x;
			e1.j = verts[ib].position.y - verts[ia].position.y;
			e1.k = verts[ib].position.z - verts[ia].position.z;
			e2.i = verts[ic].position.x - verts[ia].position.x;
			e2.j = verts[ic].position.y - verts[ia].position.y;
			e2.k = verts[ic].position.z - verts[ia].position.z;
			vec3_cross(&e1, &e2, &cr);
			area = 0.5 * sqrt((double)(cr.i * cr.i + cr.j * cr.j + cr.k * cr.k));
			if (area <= 1e-12)
				continue;
			area_sum += area;
			cx += area * ((double)verts[ia].position.x + (double)verts[ib].position.x + (double)verts[ic].position.x) * (1.0 / 3.0);
			cy += area * ((double)verts[ia].position.y + (double)verts[ib].position.y + (double)verts[ic].position.y) * (1.0 / 3.0);
			cz += area * ((double)verts[ia].position.z + (double)verts[ib].position.z + (double)verts[ic].position.z) * (1.0 / 3.0);
		}

		if (area_sum <= 1e-10)
			continue;

		cx /= area_sum;
		cy /= area_sum;
		cz /= area_sum;

		memset(cov, 0, sizeof(cov));
		for (t = 0; t < tcount; t++)
		{
			unsigned short ia = tris[t * 3 + 0];
			unsigned short ib = tris[t * 3 + 1];
			unsigned short ic = tris[t * 3 + 2];
			real_vector3d e1, e2, cr;
			double area, w;
			double pa[3], pb[3], pc[3], pm[3];

			if (verts[ia].nodes[0] != node0)
				continue;
			e1.i = verts[ib].position.x - verts[ia].position.x;
			e1.j = verts[ib].position.y - verts[ia].position.y;
			e1.k = verts[ib].position.z - verts[ia].position.z;
			e2.i = verts[ic].position.x - verts[ia].position.x;
			e2.j = verts[ic].position.y - verts[ia].position.y;
			e2.k = verts[ic].position.z - verts[ia].position.z;
			vec3_cross(&e1, &e2, &cr);
			area = 0.5 * sqrt((double)(cr.i * cr.i + cr.j * cr.j + cr.k * cr.k));
			if (area <= 1e-12)
				continue;

			pa[0] = (double)verts[ia].position.x - cx;
			pa[1] = (double)verts[ia].position.y - cy;
			pa[2] = (double)verts[ia].position.z - cz;
			pb[0] = (double)verts[ib].position.x - cx;
			pb[1] = (double)verts[ib].position.y - cy;
			pb[2] = (double)verts[ib].position.z - cz;
			pc[0] = (double)verts[ic].position.x - cx;
			pc[1] = (double)verts[ic].position.y - cy;
			pc[2] = (double)verts[ic].position.z - cz;
			pm[0] = (pa[0] + pb[0] + pc[0]) * (1.0 / 3.0);
			pm[1] = (pa[1] + pb[1] + pc[1]) * (1.0 / 3.0);
			pm[2] = (pa[2] + pb[2] + pc[2]) * (1.0 / 3.0);

			w = area / (12.0 * area_sum);
			for (r = 0; r < 3; r++)
			{
				for (c = 0; c < 3; c++)
				{
					cov[r][c] += w * (pa[r] * pa[c] + pb[r] * pb[c] + pc[r] * pc[c] + 9.0 * pm[r] * pm[c]);
				}
			}
		}

		jacobi_smallest_eigenvector(cov, &a_ax);

		/* Build orthonormal basis (U_k, V_k, A_k) */
		if ((real)fabs((double)a_ax.k) < 0.9f)
		{
			ref.i = 0.0f;
			ref.j = 0.0f;
			ref.k = 1.0f;
		}
		else
		{
			ref.i = 1.0f;
			ref.j = 0.0f;
			ref.k = 0.0f;
		}
		vec3_cross(&ref, &a_ax, &u_ax);
		vec3_ensure_unit(&u_ax, 1.0f, 0.0f, 0.0f);
		vec3_cross(&a_ax, &u_ax, &v_ax);
		vec3_ensure_unit(&v_ax, 0.0f, 0.0f, 1.0f);

		groups[g].center.x = (real)cx;
		groups[g].center.y = (real)cy;
		groups[g].center.z = (real)cz;
		groups[g].axis_u = u_ax;
		groups[g].axis_v = v_ax;
		groups[g].axis_a = a_ax;

		/* Measure axial span and initial radial extent over group vertices */
		for (i = 0; i < vcount; i++)
		{
			real_vector3d d;
			real ax, uc, vc, rad;

			if (verts[i].nodes[0] != node0)
				continue;
			d.i = verts[i].position.x - groups[g].center.x;
			d.j = verts[i].position.y - groups[g].center.y;
			d.k = verts[i].position.z - groups[g].center.z;
			ax = vec3_dot(&d, &a_ax);
			if (ax < axial_min)
				axial_min = ax;
			if (ax > axial_max)
				axial_max = ax;
			uc = vec3_dot(&d, &u_ax);
			vc = vec3_dot(&d, &v_ax);
			rad = (real)sqrt((double)(uc * uc + vc * vc));
			if (rad > r_max_init)
				r_max_init = rad;
		}

		if (axial_max <= axial_min || r_max_init <= 1e-4f)
			continue;

		/* Center along axle symmetrically */
		{
			real ax_mid = 0.5f * (axial_min + axial_max);

			groups[g].center.x += a_ax.i * ax_mid;
			groups[g].center.y += a_ax.j * ax_mid;
			groups[g].center.z += a_ax.k * ax_mid;
			groups[g].half_width = 0.5f * (axial_max - axial_min);
		}

		/* Refine radial center using outer tire vertices (deduplicated against UV seams) */
		for (i = 0; i < vcount; i++)
		{
			real_vector3d d;
			real uc, vc, rad;
			long j;
			boolean dup = FALSE;

			if (verts[i].nodes[0] != node0)
				continue;
			d.i = verts[i].position.x - groups[g].center.x;
			d.j = verts[i].position.y - groups[g].center.y;
			d.k = verts[i].position.z - groups[g].center.z;
			uc = vec3_dot(&d, &u_ax);
			vc = vec3_dot(&d, &v_ax);
			rad = (real)sqrt((double)(uc * uc + vc * vc));
			if (rad < 0.85f * r_max_init)
				continue;
			for (j = 0; j < i; j++)
			{
				real dx, dy, dz;

				if (verts[j].nodes[0] != node0)
					continue;
				dx = verts[i].position.x - verts[j].position.x;
				dy = verts[i].position.y - verts[j].position.y;
				dz = verts[i].position.z - verts[j].position.z;
				if (dx * dx + dy * dy + dz * dz < 1e-8f)
				{
					dup = TRUE;
					break;
				}
			}
			if (!dup)
			{
				u_ring_sum += (double)uc;
				v_ring_sum += (double)vc;
				ring_count++;
			}
		}
		if (ring_count >= 6)
		{
			real du = (real)(u_ring_sum / (double)ring_count);
			real dv = (real)(v_ring_sum / (double)ring_count);

			groups[g].center.x += u_ax.i * du + v_ax.i * dv;
			groups[g].center.y += u_ax.j * du + v_ax.j * dv;
			groups[g].center.z += u_ax.k * du + v_ax.k * dv;
		}

		/* Measure final circumscribed outer tire radius R_outer */
		for (i = 0; i < vcount; i++)
		{
			real_vector3d d;
			real uc, vc, rad;

			if (verts[i].nodes[0] != node0)
				continue;
			d.i = verts[i].position.x - groups[g].center.x;
			d.j = verts[i].position.y - groups[g].center.y;
			d.k = verts[i].position.z - groups[g].center.z;
			uc = vec3_dot(&d, &u_ax);
			vc = vec3_dot(&d, &v_ax);
			rad = (real)sqrt((double)(uc * uc + vc * vc));
			if (rad > r_outer)
				r_outer = rad;
		}

		groups[g].radius_outer = r_outer;
		groups[g].radius_rim = 0.56f * r_outer;
		/* Sanity check: wheel cylinder has radius > half-width */
		groups[g].valid = (r_outer > 0.02f && groups[g].half_width > 0.005f &&
			r_outer > groups[g].half_width * 1.05f);
	}

	return group_count;
}

static long find_wheel_group(struct wt3d_wheel_group const *groups, long group_count, short node_index)
{
	long g;

	for (g = 0; g < group_count; g++)
	{
		if (groups[g].node_index == node_index)
			return g;
	}
	return NONE;
}

/* ---------- Watertight K-uniform barycentric subdivision */

static void interpolate_vertex(
	struct model_vertex_uncompressed const *va,
	struct model_vertex_uncompressed const *vb,
	struct model_vertex_uncompressed const *vc,
	real wa,
	real wb,
	real wc,
	struct model_vertex_uncompressed *out)
{
	struct model_vertex_uncompressed const *dom;

	out->position.x = va->position.x * wa + vb->position.x * wb + vc->position.x * wc;
	out->position.y = va->position.y * wa + vb->position.y * wb + vc->position.y * wc;
	out->position.z = va->position.z * wa + vb->position.z * wb + vc->position.z * wc;

	out->normal.i = va->normal.i * wa + vb->normal.i * wb + vc->normal.i * wc;
	out->normal.j = va->normal.j * wa + vb->normal.j * wb + vc->normal.j * wc;
	out->normal.k = va->normal.k * wa + vb->normal.k * wb + vc->normal.k * wc;
	vec3_ensure_unit(&out->normal, va->normal.i, va->normal.j, va->normal.k);

	out->binormal.i = va->binormal.i * wa + vb->binormal.i * wb + vc->binormal.i * wc;
	out->binormal.j = va->binormal.j * wa + vb->binormal.j * wb + vc->binormal.j * wc;
	out->binormal.k = va->binormal.k * wa + vb->binormal.k * wb + vc->binormal.k * wc;
	vec3_ensure_unit(&out->binormal, va->binormal.i, va->binormal.j, va->binormal.k);

	out->tangent.i = va->tangent.i * wa + vb->tangent.i * wb + vc->tangent.i * wc;
	out->tangent.j = va->tangent.j * wa + vb->tangent.j * wb + vc->tangent.j * wc;
	out->tangent.k = va->tangent.k * wa + vb->tangent.k * wb + vc->tangent.k * wc;
	vec3_ensure_unit(&out->tangent, va->tangent.i, va->tangent.j, va->tangent.k);

	out->texcoord.x = va->texcoord.x * wa + vb->texcoord.x * wb + vc->texcoord.x * wc;
	out->texcoord.y = va->texcoord.y * wa + vb->texcoord.y * wb + vc->texcoord.y * wc;

	/* Inherit exact rigid skinning from dominant parent vertex */
	dom = va;
	if (wb > wa && wb >= wc)
		dom = vb;
	else if (wc > wa && wc > wb)
		dom = vc;
	out->nodes[0] = dom->nodes[0];
	out->nodes[1] = dom->nodes[1];
	out->node_weights[0] = dom->node_weights[0];
	out->node_weights[1] = dom->node_weights[1];
}

static long edge_table_get_or_create(
	struct wt3d_edge_entry *table,
	unsigned long table_mask,
	unsigned short u,
	unsigned short v,
	long step_k,
	struct model_vertex_uncompressed *verts,
	long *vcount,
	long vcap)
{
	unsigned short lo = (u < v) ? u : v;
	unsigned short hi = (u < v) ? v : u;
	unsigned long hash = ((unsigned long)lo * 73856093UL) ^ ((unsigned long)hi * 19349663UL);
	unsigned long slot = hash & table_mask;
	long s, first;

	for (;;)
	{
		if (table[slot].first_vert == NONE)
			break;
		if (table[slot].u_lo == lo && table[slot].u_hi == hi)
			return table[slot].first_vert;
		slot = (slot + 1) & table_mask;
	}

	if (*vcount + (step_k - 1) > vcap)
		return NONE;

	first = *vcount;
	for (s = 1; s < step_k; s++)
	{
		real t = (real)s / (real)step_k;
		real w_lo = 1.0f - t;
		real w_hi = t;

		interpolate_vertex(&verts[lo], &verts[hi], &verts[lo], w_lo, w_hi, 0.0f, &verts[*vcount]);
		(*vcount)++;
	}

	table[slot].u_lo = lo;
	table[slot].u_hi = hi;
	table[slot].first_vert = first;
	return first;
}

static boolean subdivide_mesh(
	struct model_vertex_uncompressed const *in_verts,
	long in_vcount,
	unsigned short const *in_tris,
	long in_tcount,
	long step_k,
	struct model_vertex_uncompressed **out_verts,
	long *out_vcount,
	unsigned short **out_tris,
	long *out_tcount)
{
	unsigned long table_size = 64;
	struct wt3d_edge_entry *edge_table = NULL;
	struct model_vertex_uncompressed *verts = NULL;
	unsigned short *tris = NULL;
	long vcap, tcap, vcount, tcount;
	long t, i, j;

	/* Upper bound on subdivided vertices:
	orig_v + (K - 1) * (3 * in_tcount) + ((K - 1) * (K - 2) / 2) * in_tcount */
	vcap = in_vcount + in_tcount * (3 * (step_k - 1) + ((step_k - 1) * (step_k - 2)) / 2) + 16;
	if (vcap > WT3D_MAX_SUBDIV_VERTICES)
		vcap = WT3D_MAX_SUBDIV_VERTICES;
	tcap = in_tcount * step_k * step_k;
	if (tcap <= 0 || tcap > WT3D_MAX_SUBDIV_TRIANGLES)
		return FALSE;

	while (table_size < (unsigned long)in_tcount * 8UL)
		table_size <<= 1;

	edge_table = (struct wt3d_edge_entry *)malloc(table_size * sizeof(*edge_table));
	verts = (struct model_vertex_uncompressed *)malloc((size_t)vcap * sizeof(*verts));
	tris = (unsigned short *)malloc((size_t)(tcap * 3) * sizeof(unsigned short));
	if (!edge_table || !verts || !tris)
	{
		safe_free(edge_table);
		safe_free(verts);
		safe_free(tris);
		return FALSE;
	}

	for (i = 0; i < (long)table_size; i++)
		edge_table[i].first_vert = NONE;

	memcpy(verts, in_verts, (size_t)in_vcount * sizeof(*verts));
	vcount = in_vcount;
	tcount = 0;

	for (t = 0; t < in_tcount; t++)
	{
		unsigned short va = in_tris[t * 3 + 0];
		unsigned short vb = in_tris[t * 3 + 1];
		unsigned short vc = in_tris[t * 3 + 2];
		long e_ab, e_bc, e_ca;
		long grid[5][5];

		e_ab = edge_table_get_or_create(edge_table, table_size - 1, va, vb, step_k, verts, &vcount, vcap);
		e_bc = edge_table_get_or_create(edge_table, table_size - 1, vb, vc, step_k, verts, &vcount, vcap);
		e_ca = edge_table_get_or_create(edge_table, table_size - 1, vc, va, step_k, verts, &vcount, vcap);
		if (e_ab == NONE || e_bc == NONE || e_ca == NONE)
		{
			safe_free(edge_table);
			safe_free(verts);
			safe_free(tris);
			return FALSE;
		}

		/* Populate barycentric grid[i][j] for 0 <= i, 0 <= j, i + j <= step_k */
		for (i = 0; i <= step_k; i++)
		{
			for (j = 0; j <= step_k - i; j++)
			{
				long k = step_k - i - j;

				if (i == 0 && j == 0)
					grid[i][j] = (long)va;
				else if (i == step_k && j == 0)
					grid[i][j] = (long)vb;
				else if (i == 0 && j == step_k)
					grid[i][j] = (long)vc;
				else if (j == 0)
					grid[i][j] = (va < vb) ? (e_ab + (i - 1)) : (e_ab + (step_k - 1 - i));
				else if (k == 0)
					grid[i][j] = (vb < vc) ? (e_bc + (j - 1)) : (e_bc + (step_k - 1 - j));
				else if (i == 0)
					grid[i][j] = (vc < va) ? (e_ca + (k - 1)) : (e_ca + (step_k - 1 - k));
				else
				{
					real wa, wb, wc;

					if (vcount >= vcap)
					{
						safe_free(edge_table);
						safe_free(verts);
						safe_free(tris);
						return FALSE;
					}
					wa = (real)k / (real)step_k;
					wb = (real)i / (real)step_k;
					wc = (real)j / (real)step_k;
					interpolate_vertex(&verts[va], &verts[vb], &verts[vc], wa, wb, wc, &verts[vcount]);
					grid[i][j] = vcount++;
				}
			}
		}

		/* Emit K*K sub-triangles with exact original winding */
		for (i = 0; i < step_k; i++)
		{
			for (j = 0; j < step_k - i; j++)
			{
				tris[tcount * 3 + 0] = (unsigned short)grid[i][j];
				tris[tcount * 3 + 1] = (unsigned short)grid[i + 1][j];
				tris[tcount * 3 + 2] = (unsigned short)grid[i][j + 1];
				tcount++;
				if (i + j + 1 < step_k)
				{
					tris[tcount * 3 + 0] = (unsigned short)grid[i + 1][j];
					tris[tcount * 3 + 1] = (unsigned short)grid[i + 1][j + 1];
					tris[tcount * 3 + 2] = (unsigned short)grid[i][j + 1];
					tcount++;
				}
			}
		}
	}

	safe_free(edge_table);
	*out_verts = verts;
	*out_vcount = vcount;
	*out_tris = tris;
	*out_tcount = tcount;
	return TRUE;
}

/* ---------- Watertight position welding (across UV seams) */

static unsigned long weld_cell_hash(long ix, long iy, long iz, short node0)
{
	unsigned long h = 2166136261UL;

	h = (h ^ (unsigned long)ix) * 16777619UL;
	h = (h ^ (unsigned long)iy) * 16777619UL;
	h = (h ^ (unsigned long)iz) * 16777619UL;
	h = (h ^ (unsigned long)(unsigned short)node0) * 16777619UL;
	return h;
}

static long build_position_welds(
	struct model_vertex_uncompressed const *verts,
	long vcount,
	real cell_size,
	long *vert_weld,
	real_point3d *weld_pos,
	short *weld_node)
{
	unsigned long hash_size = 64;
	unsigned long mask;
	long *head = NULL;
	long *next = NULL;
	long weld_count = 0;
	real inv_cell = 1.0f / cell_size;
	real tol = 0.45f * cell_size;
	real tol2 = tol * tol;
	long v;

	while (hash_size < (unsigned long)vcount * 2UL)
		hash_size <<= 1;
	mask = hash_size - 1;

	head = (long *)malloc(hash_size * sizeof(long));
	next = (long *)malloc((size_t)vcount * sizeof(long));
	if (!head || !next)
	{
		safe_free(head);
		safe_free(next);
		/* Fallback: 1:1 welds */
		for (v = 0; v < vcount; v++)
		{
			vert_weld[v] = v;
			weld_pos[v] = verts[v].position;
			weld_node[v] = verts[v].nodes[0];
		}
		return vcount;
	}

	for (v = 0; v < (long)hash_size; v++)
		head[v] = NONE;

	for (v = 0; v < vcount; v++)
	{
		real_point3d p = verts[v].position;
		short node0 = verts[v].nodes[0];
		long ix = (long)floor((double)(p.x * inv_cell));
		long iy = (long)floor((double)(p.y * inv_cell));
		long iz = (long)floor((double)(p.z * inv_cell));
		long found = NONE;
		int dx, dy, dz;

		for (dx = -1; dx <= 1 && found == NONE; dx++)
		{
			for (dy = -1; dy <= 1 && found == NONE; dy++)
			{
				for (dz = -1; dz <= 1 && found == NONE; dz++)
				{
					unsigned long slot = weld_cell_hash(ix + dx, iy + dy, iz + dz, node0) & mask;
					long w = head[slot];

					while (w != NONE)
					{
						if (weld_node[w] == node0)
						{
							real ex = p.x - weld_pos[w].x;
							real ey = p.y - weld_pos[w].y;
							real ez = p.z - weld_pos[w].z;

							if (ex * ex + ey * ey + ez * ez <= tol2)
							{
								found = w;
								break;
							}
						}
						w = next[w];
					}
				}
			}
		}

		if (found != NONE)
		{
			vert_weld[v] = found;
		}
		else
		{
			unsigned long slot = weld_cell_hash(ix, iy, iz, node0) & mask;
			long w = weld_count++;

			weld_pos[w] = p;
			weld_node[w] = node0;
			next[w] = head[slot];
			head[slot] = w;
			vert_weld[v] = w;
		}
	}

	safe_free(head);
	safe_free(next);
	return weld_count;
}

/* ---------- Physical 3D Tire Displacement */

/* 26 crisp beveled off-road chevron lugs + center channel + staggered shoulder blocks */
static real analytic_chevron_lugs(real theta, real axial_norm)
{
	real abs_a = (real)fabs((double)axial_norm);
	real stagger = (axial_norm >= 0.0f) ? 0.5f : 0.0f;
	real n_lugs = 26.0f;
	real base_angle = theta * (1.0f / WT3D_TWO_PI) * n_lugs;
	real phase_in, f_in, lug_in, center_groove, inner_band;
	real phase_sh, f_sh, lug_sh, shoulder_band;

	/* Inner chevron lug band */
	phase_in = base_angle + 0.38f * abs_a + stagger;
	f_in = phase_in - (real)floor((double)phase_in);
	lug_in = 1.0f - smoothstep(0.20f, 0.32f, (real)fabs((double)(f_in - 0.5f)));
	center_groove = smoothstep(0.06f, 0.16f, abs_a);
	inner_band = center_groove * (1.0f - smoothstep(0.50f, 0.58f, abs_a));

	/* Staggered aggressive shoulder blocks */
	phase_sh = base_angle + 0.15f * abs_a + stagger + 0.25f;
	f_sh = phase_sh - (real)floor((double)phase_sh);
	lug_sh = 1.0f - smoothstep(0.22f, 0.34f, (real)fabs((double)(f_sh - 0.5f)));
	shoulder_band = smoothstep(0.54f, 0.64f, abs_a) * (1.0f - smoothstep(0.92f, 1.02f, abs_a));

	return clamp01(lug_in * inner_band + lug_sh * shoulder_band);
}

static void displace_welded_tires(
	struct model_vertex_uncompressed *verts,
	long vcount,
	long const *vert_weld,
	real_point3d *weld_pos,
	short const *weld_node,
	long weld_count,
	struct wt3d_wheel_group const *groups,
	long group_count,
	struct wt3d_texture_maps const *maps)
{
	real *weld_luma = NULL;
	real *weld_hp = NULL;
	real *weld_metal = NULL;
	long *weld_hits = NULL;
	long v, w;

	weld_luma = (real *)malloc((size_t)weld_count * sizeof(real));
	weld_hp = (real *)malloc((size_t)weld_count * sizeof(real));
	weld_metal = (real *)malloc((size_t)weld_count * sizeof(real));
	weld_hits = (long *)malloc((size_t)weld_count * sizeof(long));
	if (!weld_luma || !weld_hp || !weld_metal || !weld_hits)
	{
		safe_free(weld_luma);
		safe_free(weld_hp);
		safe_free(weld_metal);
		safe_free(weld_hits);
		return;
	}

	memset(weld_luma, 0, (size_t)weld_count * sizeof(real));
	memset(weld_hp, 0, (size_t)weld_count * sizeof(real));
	memset(weld_metal, 0, (size_t)weld_count * sizeof(real));
	memset(weld_hits, 0, (size_t)weld_count * sizeof(long));

	/* Average texture samples across all vertices in each weld so UV seam
	duplicates receive bit-identical displacement */
	for (v = 0; v < vcount; v++)
	{
		real u = verts[v].texcoord.x * maps->u_scale;
		real vt = verts[v].texcoord.y * maps->v_scale;

		w = vert_weld[v];
		if (maps->luma)
			weld_luma[w] += sample_bilinear(maps->luma, maps->base_w, maps->base_h, u, vt);
		if (maps->highpass)
			weld_hp[w] += sample_bilinear(maps->highpass, maps->base_w, maps->base_h, u, vt);
		if (maps->metal)
			weld_metal[w] += sample_bilinear(maps->metal, maps->multi_w, maps->multi_h, u, vt);
		weld_hits[w]++;
	}

	for (w = 0; w < weld_count; w++)
	{
		long g_idx;
		struct wt3d_wheel_group const *wg;
		real_vector3d d, r_dir;
		real axial, axial_norm, s_axial, sign_axial;
		real uc, vc, r, r_norm, theta;
		real inv_hits;
		real luma_val, hp_val, metal_val;
		real r_new, dr_tread, da_sidewall, da_rim, r_final, axial_final;

		g_idx = find_wheel_group(groups, group_count, weld_node[w]);
		if (g_idx == NONE || !groups[g_idx].valid)
			continue;
		wg = &groups[g_idx];

		inv_hits = weld_hits[w] > 0 ? (1.0f / (real)weld_hits[w]) : 1.0f;
		luma_val = weld_luma[w] * inv_hits;
		hp_val = weld_hp[w] * inv_hits;
		metal_val = weld_metal[w] * inv_hits;

		d.i = weld_pos[w].x - wg->center.x;
		d.j = weld_pos[w].y - wg->center.y;
		d.k = weld_pos[w].z - wg->center.z;

		axial = vec3_dot(&d, &wg->axis_a);
		axial_norm = PIN(axial / wg->half_width, -1.0f, 1.0f);
		s_axial = (real)fabs((double)axial_norm);
		sign_axial = (axial >= 0.0f) ? 1.0f : -1.0f;

		uc = vec3_dot(&d, &wg->axis_u);
		vc = vec3_dot(&d, &wg->axis_v);
		r = (real)sqrt((double)(uc * uc + vc * vc));
		r_norm = r / wg->radius_outer;
		theta = (r > 1e-6f) ? (real)atan2((double)vc, (double)uc) : 0.0f;

		if (r > 1e-6f)
		{
			real inv_r = 1.0f / r;

			r_dir.i = (wg->axis_u.i * uc + wg->axis_v.i * vc) * inv_r;
			r_dir.j = (wg->axis_u.j * uc + wg->axis_v.j * vc) * inv_r;
			r_dir.k = (wg->axis_u.k * uc + wg->axis_v.k * vc) * inv_r;
		}
		else
		{
			r_dir.i = 0.0f;
			r_dir.j = 0.0f;
			r_dir.k = 0.0f;
		}

		/* A. True Cylindrical Rounding + Crown Profile (r > 0.78 * R_outer) */
		r_new = r;
		if (r_norm > 0.78f)
		{
			real s_crown = smoothstep(0.72f, 1.0f, s_axial);
			real crown = 1.0f - 0.045f * s_crown * s_crown;
			real r_circle = wg->radius_outer * crown;
			real w_round = smoothstep(0.78f, 0.955f, r_norm);

			r_new = r + (r_circle - r) * w_round;
		}

		/* B. Raised 3D Rubber Tread Lugs (r > 0.85 * R_outer) */
		dr_tread = 0.0f;
		if (r_norm > 0.85f)
		{
			real tread_mask = smoothstep(0.85f, 0.94f, r_norm);
			real shoulder_taper = 1.0f - 0.45f * smoothstep(0.88f, 1.0f, s_axial);
			real h_analytic = analytic_chevron_lugs(theta, axial_norm);
			real h_tread;

			if (maps->highpass)
				h_tread = 0.65f * hp_val + 0.35f * h_analytic;
			else
				h_tread = h_analytic;

			dr_tread = 0.028f * wg->radius_outer * (h_tread - 0.35f) * tread_mask * shoulder_taper;
		}

		/* C. Convex Rubber Sidewall & Shoulder Buttresses (R_rim < r <= 0.88 * R_outer) */
		da_sidewall = 0.0f;
		if (r_norm > 0.56f && r_norm <= 0.88f)
		{
			real side_face = smoothstep(0.45f, 0.78f, s_axial);
			real t_sw = clamp01((r_norm - 0.56f) / (0.88f - 0.56f));
			real bulge = 0.015f * wg->half_width * (real)sin((double)(WT3D_PI * t_sw));
			real b_phase = theta * (1.0f / WT3D_TWO_PI) * 26.0f + ((axial >= 0.0f) ? 0.5f : 0.0f) + 0.25f;
			real bf = b_phase - (real)floor((double)b_phase);
			real b_wave = 1.0f - smoothstep(0.18f, 0.34f, (real)fabs((double)(bf - 0.5f)));
			real b_env = smoothstep(0.42f, 0.75f, t_sw) * (1.0f - smoothstep(0.92f, 1.0f, t_sw));
			real buttress = 0.022f * wg->half_width * b_wave * b_env;
			real lip_env = smoothstep(0.56f, 0.60f, r_norm) * (1.0f - smoothstep(0.60f, 0.68f, r_norm));
			real rim_lip = 0.025f * wg->half_width * lip_env;

			da_sidewall = sign_axial * side_face * (bulge + buttress + rim_lip);
		}

		/* D. Deep Recessed Metallic Rim, Sculpted Spokes & Center Hub (r <= R_rim) */
		da_rim = 0.0f;
		if (r_norm <= 0.57f)
		{
			real side_face = smoothstep(0.35f, 0.70f, s_axial);
			real rim_mask = 1.0f - smoothstep(0.50f, 0.57f, r_norm);
			real spoke_mask;
			real dish_offset, hub_mask, hub_offset, rim_offset;

			if (maps->metal && maps->luma)
			{
				real metal = smoothstep(0.18f, 0.55f, metal_val);
				real luma_m = smoothstep(0.15f, 0.45f, luma_val);

				spoke_mask = clamp01(0.75f * metal + 0.25f * luma_m);
			}
			else if (maps->metal)
			{
				spoke_mask = smoothstep(0.18f, 0.55f, metal_val);
			}
			else if (maps->luma)
			{
				spoke_mask = smoothstep(0.15f, 0.45f, luma_val);
			}
			else
			{
				/* Pure analytic fallback: 5-spoke Warthog wheel rim */
				real sp = theta * (1.0f / WT3D_TWO_PI) * 5.0f;
				real sf = sp - (real)floor((double)sp);

				spoke_mask = 1.0f - smoothstep(0.14f, 0.26f, (real)fabs((double)(sf - 0.5f)));
			}

			/* Dark inter-spoke pockets at -0.42 * W_k, proud metallic spokes at -0.15 * W_k */
			dish_offset = (-0.42f + (0.42f - 0.15f) * spoke_mask) * wg->half_width;
			/* Central hub boss (r < 0.20 * R_outer) raised back out to -0.07 * W_k */
			hub_mask = 1.0f - smoothstep(0.14f, 0.22f, r_norm);
			hub_offset = -0.07f * wg->half_width;
			rim_offset = dish_offset + (hub_offset - dish_offset) * hub_mask;

			da_rim = sign_axial * side_face * rim_mask * rim_offset;
		}

		r_final = r_new + dr_tread;
		if (r_final < 0.0f)
			r_final = 0.0f;
		axial_final = axial + da_sidewall + da_rim;
		/* Prevent opposite wheel faces from ever crossing the wheel midplane */
		if (s_axial >= 0.25f && axial_final * sign_axial < 0.15f * wg->half_width)
			axial_final = sign_axial * 0.15f * wg->half_width;

		weld_pos[w].x = wg->center.x + r_dir.i * r_final + wg->axis_a.i * axial_final;
		weld_pos[w].y = wg->center.y + r_dir.j * r_final + wg->axis_a.j * axial_final;
		weld_pos[w].z = wg->center.z + r_dir.k * r_final + wg->axis_a.k * axial_final;
	}

	/* Scatter displaced weld positions back to every vertex */
	for (v = 0; v < vcount; v++)
		verts[v].position = weld_pos[vert_weld[v]];

	safe_free(weld_luma);
	safe_free(weld_hp);
	safe_free(weld_metal);
	safe_free(weld_hits);
}

/* ---------- Recompute Normals (55-deg crease) & Gram-Schmidt TBN */

static void recompute_normals_and_tangents(
	struct model_vertex_uncompressed *verts,
	long vcount,
	unsigned short const *tris,
	long tcount,
	long const *vert_weld,
	long weld_count,
	real winding_sign)
{
	real_vector3d *face_area_n = NULL;
	real_vector3d *face_unit_n = NULL;
	long *vert_tri_off = NULL;
	long *vert_tri_idx = NULL;
	long *weld_tri_off = NULL;
	long *weld_tri_idx = NULL;
	long *cursor = NULL;
	long t, v, w, k;

	face_area_n = (real_vector3d *)malloc((size_t)tcount * sizeof(*face_area_n));
	face_unit_n = (real_vector3d *)malloc((size_t)tcount * sizeof(*face_unit_n));
	vert_tri_off = (long *)malloc((size_t)(vcount + 1) * sizeof(long));
	vert_tri_idx = (long *)malloc((size_t)(tcount * 3) * sizeof(long));
	weld_tri_off = (long *)malloc((size_t)(weld_count + 1) * sizeof(long));
	weld_tri_idx = (long *)malloc((size_t)(tcount * 3) * sizeof(long));
	cursor = (long *)malloc((size_t)(MAX(vcount, weld_count)) * sizeof(long));
	if (!face_area_n || !face_unit_n || !vert_tri_off || !vert_tri_idx ||
		!weld_tri_off || !weld_tri_idx || !cursor)
	{
		safe_free(face_area_n);
		safe_free(face_unit_n);
		safe_free(vert_tri_off);
		safe_free(vert_tri_idx);
		safe_free(weld_tri_off);
		safe_free(weld_tri_idx);
		safe_free(cursor);
		return;
	}

	memset(vert_tri_off, 0, (size_t)(vcount + 1) * sizeof(long));
	memset(weld_tri_off, 0, (size_t)(weld_count + 1) * sizeof(long));

	/* 1. Compute area-weighted and unit face normals, and count CSR degrees */
	for (t = 0; t < tcount; t++)
	{
		unsigned short ia = tris[t * 3 + 0];
		unsigned short ib = tris[t * 3 + 1];
		unsigned short ic = tris[t * 3 + 2];
		real_vector3d e1, e2, fn, un;

		e1.i = verts[ib].position.x - verts[ia].position.x;
		e1.j = verts[ib].position.y - verts[ia].position.y;
		e1.k = verts[ib].position.z - verts[ia].position.z;
		e2.i = verts[ic].position.x - verts[ia].position.x;
		e2.j = verts[ic].position.y - verts[ia].position.y;
		e2.k = verts[ic].position.z - verts[ia].position.z;
		vec3_cross(&e1, &e2, &fn);
		fn.i *= winding_sign;
		fn.j *= winding_sign;
		fn.k *= winding_sign;
		face_area_n[t] = fn;

		un = fn;
		if (vec3_normalize(&un) <= 1e-8f)
		{
			un.i = 0.0f;
			un.j = 0.0f;
			un.k = 0.0f;
		}
		face_unit_n[t] = un;

		vert_tri_off[ia + 1]++;
		vert_tri_off[ib + 1]++;
		vert_tri_off[ic + 1]++;
		weld_tri_off[vert_weld[ia] + 1]++;
		weld_tri_off[vert_weld[ib] + 1]++;
		weld_tri_off[vert_weld[ic] + 1]++;
	}

	for (v = 0; v < vcount; v++)
		vert_tri_off[v + 1] += vert_tri_off[v];
	for (w = 0; w < weld_count; w++)
		weld_tri_off[w + 1] += weld_tri_off[w];

	memcpy(cursor, vert_tri_off, (size_t)vcount * sizeof(long));
	for (t = 0; t < tcount; t++)
	{
		unsigned short ia = tris[t * 3 + 0];
		unsigned short ib = tris[t * 3 + 1];
		unsigned short ic = tris[t * 3 + 2];

		vert_tri_idx[cursor[ia]++] = t;
		vert_tri_idx[cursor[ib]++] = t;
		vert_tri_idx[cursor[ic]++] = t;
	}

	memcpy(cursor, weld_tri_off, (size_t)weld_count * sizeof(long));
	for (t = 0; t < tcount; t++)
	{
		long wa = vert_weld[tris[t * 3 + 0]];
		long wb = vert_weld[tris[t * 3 + 1]];
		long wc = vert_weld[tris[t * 3 + 2]];

		weld_tri_idx[cursor[wa]++] = t;
		weld_tri_idx[cursor[wb]++] = t;
		weld_tri_idx[cursor[wc]++] = t;
	}

	/* 2. Accumulate smooth normals per welded position with 55-deg crease threshold,
	and Gram-Schmidt re-orthogonalize tangent and binormal */
	for (v = 0; v < vcount; v++)
	{
		real_vector3d old_n = verts[v].normal;
		real_vector3d old_t = verts[v].tangent;
		real_vector3d old_b = verts[v].binormal;
		real_vector3d ref_n, acc, new_n, new_t, new_b, cross_nt;
		real hand, dt;
		long start, end;

		ref_n.i = 0.0f;
		ref_n.j = 0.0f;
		ref_n.k = 0.0f;
		start = vert_tri_off[v];
		end = vert_tri_off[v + 1];
		for (k = start; k < end; k++)
		{
			long ti = vert_tri_idx[k];

			ref_n.i += face_area_n[ti].i;
			ref_n.j += face_area_n[ti].j;
			ref_n.k += face_area_n[ti].k;
		}
		if (vec3_normalize(&ref_n) <= 1e-6f)
		{
			ref_n = old_n;
			vec3_ensure_unit(&ref_n, 0.0f, 0.0f, 1.0f);
		}

		acc.i = 0.0f;
		acc.j = 0.0f;
		acc.k = 0.0f;
		w = vert_weld[v];
		start = weld_tri_off[w];
		end = weld_tri_off[w + 1];
		for (k = start; k < end; k++)
		{
			long ti = weld_tri_idx[k];

			if (vec3_dot(&face_unit_n[ti], &ref_n) >= WT3D_CREASE_COS)
			{
				acc.i += face_area_n[ti].i;
				acc.j += face_area_n[ti].j;
				acc.k += face_area_n[ti].k;
			}
		}

		new_n = acc;
		if (vec3_normalize(&new_n) <= 1e-6f)
			new_n = ref_n;

		/* Preserve original tangent-space handedness */
		vec3_cross(&old_n, &old_t, &cross_nt);
		hand = (vec3_dot(&cross_nt, &old_b) < 0.0f) ? -1.0f : 1.0f;

		/* Gram-Schmidt orthogonalize tangent against new_n */
		dt = vec3_dot(&old_t, &new_n);
		new_t.i = old_t.i - new_n.i * dt;
		new_t.j = old_t.j - new_n.j * dt;
		new_t.k = old_t.k - new_n.k * dt;
		if (vec3_normalize(&new_t) <= 1e-5f)
		{
			real_vector3d basis;

			if ((real)fabs((double)new_n.k) < 0.9f)
			{
				basis.i = 0.0f;
				basis.j = 0.0f;
				basis.k = 1.0f;
			}
			else
			{
				basis.i = 1.0f;
				basis.j = 0.0f;
				basis.k = 0.0f;
			}
			vec3_cross(&basis, &new_n, &new_t);
			vec3_ensure_unit(&new_t, 1.0f, 0.0f, 0.0f);
		}

		vec3_cross(&new_n, &new_t, &new_b);
		new_b.i *= hand;
		new_b.j *= hand;
		new_b.k *= hand;
		vec3_ensure_unit(&new_b, 0.0f, 1.0f, 0.0f);

		verts[v].normal = new_n;
		verts[v].tangent = new_t;
		verts[v].binormal = new_b;
	}

	safe_free(face_area_n);
	safe_free(face_unit_n);
	safe_free(vert_tri_off);
	safe_free(vert_tri_idx);
	safe_free(weld_tri_off);
	safe_free(weld_tri_idx);
	safe_free(cursor);
}

/* ---------- Per-part processing */

static boolean process_tire_part(
	struct model const *model,
	struct wt3d_model_geometry_part *part,
	long shader_tag_index,
	long *out_old_tris,
	long *out_new_tris)
{
	struct model_vertex_uncompressed *orig_verts = NULL;
	unsigned short *orig_tris = NULL;
	struct model_vertex_uncompressed *sub_verts = NULL;
	unsigned short *sub_tris = NULL;
	long *vert_weld = NULL;
	real_point3d *weld_pos = NULL;
	short *weld_node = NULL;
	struct wt3d_texture_maps maps;
	struct wt3d_wheel_group groups[WT3D_MAX_WHEEL_GROUPS];
	long group_count = 0;
	long valid_groups = 0;
	long orig_vcount, orig_tcount = 0, index_count;
	long sub_vcount = 0, sub_tcount = 0, weld_count = 0;
	long step_k, i, t;
	byte *locked_vb = NULL;
	byte *locked_ib = NULL;
	real winding_accum = 0.0f;
	real winding_sign = 1.0f;
	real max_radius = 0.0f;
	real cell_size;
	void *vb_mem = NULL;
	void *ib_mem = NULL;
	boolean vb_contiguous = FALSE;
	boolean ib_contiguous = FALSE;
	unsigned long vb_bytes = 0, ib_bytes = 0;
	struct vertex_buffer new_vb;
	struct triangle_buffer new_ib;
	char geo_name[64];
	boolean ok = FALSE;

	memset(&maps, 0, sizeof(maps));
	memset(&new_vb, 0, sizeof(new_vb));
	memset(&new_ib, 0, sizeof(new_ib));

	if (g_backup_count >= WT3D_MAX_BACKUPS)
		return FALSE;

	orig_vcount = part->vertex_buffer.count;
	if (orig_vcount <= 0 || orig_vcount > WT3D_MAX_ORIG_VERTICES)
		return FALSE;

	if (part->triangle_buffer.type == _triangle_buffer_type_precompiled_strip)
		index_count = part->triangle_buffer.count + 2;
	else if (part->triangle_buffer.type == _triangle_buffer_type_triangles)
		index_count = part->triangle_buffer.count * 3;
	else
		return FALSE;

	if (index_count < 3)
		return FALSE;

	/* 1. Lock original buffers and uncompress vertices + decode triangle list */
	IDirect3DVertexBuffer8_Lock((IDirect3DVertexBuffer8 *)part->vertex_buffer.hardware_format,
		0, 0, &locked_vb, D3DLOCK_READONLY);
	IDirect3DIndexBuffer8_Lock((IDirect3DIndexBuffer8 *)part->triangle_buffer.hardware_format,
		0, 0, &locked_ib, D3DLOCK_READONLY);
	if (!locked_vb || !locked_ib)
	{
		if (locked_vb)
			IDirect3DVertexBuffer8_Unlock((IDirect3DVertexBuffer8 *)part->vertex_buffer.hardware_format);
		if (locked_ib)
			IDirect3DIndexBuffer8_Unlock((IDirect3DIndexBuffer8 *)part->triangle_buffer.hardware_format);
		return FALSE;
	}

	orig_verts = (struct model_vertex_uncompressed *)malloc((size_t)orig_vcount * sizeof(*orig_verts));
	orig_tris = (unsigned short *)malloc((size_t)index_count * 3 * sizeof(unsigned short));
	if (!orig_verts || !orig_tris)
	{
		IDirect3DVertexBuffer8_Unlock((IDirect3DVertexBuffer8 *)part->vertex_buffer.hardware_format);
		IDirect3DIndexBuffer8_Unlock((IDirect3DIndexBuffer8 *)part->triangle_buffer.hardware_format);
		goto cleanup;
	}

	{
		struct model_vertex_compressed const *src = (struct model_vertex_compressed const *)locked_vb;

		for (i = 0; i < orig_vcount; i++)
		{
			struct model_vertex_uncompressed *dst = &orig_verts[i];

			dst->position = src[i].position;
			if (!is_finite_real(dst->position.x) || !is_finite_real(dst->position.y) || !is_finite_real(dst->position.z))
			{
				dst->position.x = 0.0f;
				dst->position.y = 0.0f;
				dst->position.z = 0.0f;
			}
			dst->normal = uncompress_int32_to_real_vector3d(src[i].normal);
			dst->binormal = uncompress_int32_to_real_vector3d(src[i].binormal);
			dst->tangent = uncompress_int32_to_real_vector3d(src[i].tangent);
			vec3_ensure_unit(&dst->normal, 0.0f, 0.0f, 1.0f);
			vec3_ensure_unit(&dst->tangent, 1.0f, 0.0f, 0.0f);
			vec3_ensure_unit(&dst->binormal, 0.0f, 1.0f, 0.0f);

			dst->texcoord.x = ((real)src[i].texcoord.x * 2.0f + 1.0f) * (1.0f / 65535.0f);
			dst->texcoord.y = ((real)src[i].texcoord.y * 2.0f + 1.0f) * (1.0f / 65535.0f);
			dst->nodes[0] = (short)(src[i].nodes[0] / 3);
			dst->nodes[1] = (short)(src[i].nodes[1] / 3);
			dst->node_weights[0] = clamp01((real)src[i].node_weight * (1.0f / 32767.0f));
			dst->node_weights[1] = 1.0f - dst->node_weights[0];
		}
	}

	{
		unsigned short const *indices = (unsigned short const *)locked_ib;
		long step = (part->triangle_buffer.type == _triangle_buffer_type_precompiled_strip) ? 1 : 3;

		for (i = 0; i + 2 < index_count; i += step)
		{
			unsigned short a = indices[i];
			unsigned short b = indices[i + 1];
			unsigned short c = indices[i + 2];

			if (a == b || b == c || a == c ||
				a >= (unsigned short)orig_vcount ||
				b >= (unsigned short)orig_vcount ||
				c >= (unsigned short)orig_vcount)
			{
				continue;
			}
			if (part->triangle_buffer.type == _triangle_buffer_type_precompiled_strip && (i & 1))
			{
				unsigned short swap = b;

				b = c;
				c = swap;
			}
			orig_tris[orig_tcount * 3 + 0] = a;
			orig_tris[orig_tcount * 3 + 1] = b;
			orig_tris[orig_tcount * 3 + 2] = c;
			orig_tcount++;
		}
	}

	IDirect3DVertexBuffer8_Unlock((IDirect3DVertexBuffer8 *)part->vertex_buffer.hardware_format);
	IDirect3DIndexBuffer8_Unlock((IDirect3DIndexBuffer8 *)part->triangle_buffer.hardware_format);

	if (orig_tcount <= 0)
		goto cleanup;

	/* Self-calibrate triangle winding sign against original vertex normals */
	for (t = 0; t < orig_tcount; t++)
	{
		unsigned short ia = orig_tris[t * 3 + 0];
		unsigned short ib = orig_tris[t * 3 + 1];
		unsigned short ic = orig_tris[t * 3 + 2];
		real_vector3d e1, e2, fn, avg_n;

		e1.i = orig_verts[ib].position.x - orig_verts[ia].position.x;
		e1.j = orig_verts[ib].position.y - orig_verts[ia].position.y;
		e1.k = orig_verts[ib].position.z - orig_verts[ia].position.z;
		e2.i = orig_verts[ic].position.x - orig_verts[ia].position.x;
		e2.j = orig_verts[ic].position.y - orig_verts[ia].position.y;
		e2.k = orig_verts[ic].position.z - orig_verts[ia].position.z;
		vec3_cross(&e1, &e2, &fn);
		avg_n.i = orig_verts[ia].normal.i + orig_verts[ib].normal.i + orig_verts[ic].normal.i;
		avg_n.j = orig_verts[ia].normal.j + orig_verts[ib].normal.j + orig_verts[ic].normal.j;
		avg_n.k = orig_verts[ia].normal.k + orig_verts[ib].normal.k + orig_verts[ic].normal.k;
		winding_accum += vec3_dot(&fn, &avg_n);
	}
	winding_sign = (winding_accum < 0.0f) ? -1.0f : 1.0f;

	/* 2. Analyze wheel groups (one per wheel node) */
	group_count = analyze_wheel_groups(orig_verts, orig_vcount, orig_tris, orig_tcount, groups, WT3D_MAX_WHEEL_GROUPS);
	for (i = 0; i < group_count; i++)
	{
		if (groups[i].valid)
		{
			valid_groups++;
			if (groups[i].radius_outer > max_radius)
				max_radius = groups[i].radius_outer;
		}
	}
	if (valid_groups <= 0 || max_radius <= 0.0f)
		goto cleanup;

	/* 3. Choose watertight subdivision factor K (K=4, fallback K=3 if > 550 tris) */
	step_k = (orig_tcount > WT3D_K4_TRI_THRESHOLD) ? 3 : 4;
	while (step_k > 2 && orig_tcount * step_k * step_k > WT3D_MAX_SUBDIV_TRIANGLES)
		step_k--;

	if (!subdivide_mesh(orig_verts, orig_vcount, orig_tris, orig_tcount, step_k,
		&sub_verts, &sub_vcount, &sub_tris, &sub_tcount))
	{
		goto cleanup;
	}
	if (sub_vcount <= 0 || sub_vcount >= UNSIGNED_SHORT_MAX || sub_tcount <= 0)
		goto cleanup;

	/* 4. Weld coincident positions (watertight across UV seams) */
	vert_weld = (long *)malloc((size_t)sub_vcount * sizeof(long));
	weld_pos = (real_point3d *)malloc((size_t)sub_vcount * sizeof(*weld_pos));
	weld_node = (short *)malloc((size_t)sub_vcount * sizeof(short));
	if (!vert_weld || !weld_pos || !weld_node)
		goto cleanup;

	cell_size = MAX(1e-4f, 0.0015f * max_radius);
	weld_count = build_position_welds(sub_verts, sub_vcount, cell_size, vert_weld, weld_pos, weld_node);

	/* 5. Decode tire textures on CPU (graceful analytic fallback if unavailable) */
	tire_maps_load(&maps, model, shader_tag_index);

	/* 6. Apply watertight 3D tire displacement */
	displace_welded_tires(sub_verts, sub_vcount, vert_weld, weld_pos, weld_node, weld_count,
		groups, group_count, &maps);

	/* 7. Recompute crease-aware smooth normals and re-orthogonalize TBN */
	recompute_normals_and_tangents(sub_verts, sub_vcount, sub_tris, sub_tcount,
		vert_weld, weld_count, winding_sign);

	/* 8. Compress vertices & allocate persistent backing geometry buffers */
	vb_bytes = (unsigned long)sub_vcount * (unsigned long)sizeof(struct model_vertex_compressed);
	ib_bytes = (unsigned long)sub_tcount * 3UL * (unsigned long)sizeof(unsigned short);
	vb_mem = geometry_mem_alloc(vb_bytes, &vb_contiguous);
	ib_mem = geometry_mem_alloc(ib_bytes, &ib_contiguous);
	if (!vb_mem || !ib_mem)
		goto cleanup;

	rasterizer_geometry_compress_vertices(
		_rasterizer_vertex_type_model_uncompressed,
		sub_vcount,
		vb_mem,
		(long)vb_bytes,
		sub_verts,
		sub_vcount * (long)sizeof(struct model_vertex_uncompressed));
	memcpy(ib_mem, sub_tris, (size_t)ib_bytes);

	snprintf(geo_name, sizeof(geo_name), "warthog_tires_3d vb %ld", g_backup_count);
	d3d8_geometry_named(vb_mem, vb_bytes, geo_name);
	snprintf(geo_name, sizeof(geo_name), "warthog_tires_3d ib %ld", g_backup_count);
	d3d8_geometry_named(ib_mem, ib_bytes, geo_name);

	if (!rasterizer_vertex_buffer_new(&new_vb, _rasterizer_vertex_type_model_compressed,
			sub_vcount, vb_mem, (long)vb_bytes) ||
		!rasterizer_triangle_buffer_new(&new_ib, _triangle_buffer_type_triangles,
			sub_tcount, ib_mem))
	{
		rasterizer_triangle_buffer_delete(&new_ib);
		rasterizer_vertex_buffer_delete(&new_vb);
		goto cleanup;
	}

	/* Record backup and swap part buffers */
	{
		struct wt3d_backup *b = &g_backups[g_backup_count++];

		b->part = part;
		b->orig_vertex_buffer = part->vertex_buffer;
		b->orig_triangle_buffer = part->triangle_buffer;
		b->vb_mem = vb_mem;
		b->vb_contiguous = vb_contiguous;
		b->ib_mem = ib_mem;
		b->ib_contiguous = ib_contiguous;

		part->vertex_buffer = new_vb;
		part->triangle_buffer = new_ib;
	}

	/* Ownership transferred to g_backups */
	vb_mem = NULL;
	ib_mem = NULL;
	*out_old_tris = orig_tcount;
	*out_new_tris = sub_tcount;
	ok = TRUE;

cleanup:
	tire_maps_free(&maps);
	if (vb_mem)
	{
		d3d8_geometry_unnamed(vb_mem);
		geometry_mem_free(vb_mem, vb_contiguous);
	}
	if (ib_mem)
	{
		d3d8_geometry_unnamed(ib_mem);
		geometry_mem_free(ib_mem, ib_contiguous);
	}
	safe_free(vert_weld);
	safe_free(weld_pos);
	safe_free(weld_node);
	safe_free(sub_verts);
	safe_free(sub_tris);
	safe_free(orig_verts);
	safe_free(orig_tris);
	return ok;
}

/* ---------- Wave D.3: 3D Displaced Scorpion Tank Track Cleats */

static void orient_axis_positive(real_vector3d *axis)
{
	if ((real)fabs((double)axis->j) >= (real)fabs((double)axis->i) &&
		(real)fabs((double)axis->j) >= (real)fabs((double)axis->k))
	{
		if (axis->j < 0.0f)
		{
			axis->i = -axis->i;
			axis->j = -axis->j;
			axis->k = -axis->k;
		}
	}
	else if ((real)fabs((double)axis->i) >= (real)fabs((double)axis->k))
	{
		if (axis->i < 0.0f)
		{
			axis->i = -axis->i;
			axis->j = -axis->j;
			axis->k = -axis->k;
		}
	}
	else if (axis->k < 0.0f)
	{
		axis->i = -axis->i;
		axis->j = -axis->j;
		axis->k = -axis->k;
	}
}

static void jacobi_eigensystem(double const cov[3][3], double evals[3], double evecs[3][3])
{
	static int const pairs[3][2] = { { 0, 1 }, { 0, 2 }, { 1, 2 } };
	double a[3][3];
	int sweep, pair, row, col;

	for (row = 0; row < 3; row++)
	{
		for (col = 0; col < 3; col++)
		{
			a[row][col] = cov[row][col];
			evecs[row][col] = (row == col) ? 1.0 : 0.0;
		}
	}

	for (sweep = 0; sweep < 16; sweep++)
	{
		for (pair = 0; pair < 3; pair++)
		{
			int p = pairs[pair][0];
			int q = pairs[pair][1];
			int r = 3 - p - q;
			double apq = a[p][q];
			double app, aqq, tau, t, c, s, arp, arq;

			if (fabs(apq) < 1e-12)
				continue;
			app = a[p][p];
			aqq = a[q][q];
			tau = (aqq - app) / (2.0 * apq);
			if (tau >= 0.0)
				t = 1.0 / (tau + sqrt(1.0 + tau * tau));
			else
				t = -1.0 / (-tau + sqrt(1.0 + tau * tau));
			c = 1.0 / sqrt(1.0 + t * t);
			s = t * c;

			a[p][p] = app - t * apq;
			a[q][q] = aqq + t * apq;
			a[p][q] = 0.0;
			a[q][p] = 0.0;

			arp = a[r][p];
			arq = a[r][q];
			a[r][p] = c * arp - s * arq;
			a[p][r] = a[r][p];
			a[r][q] = s * arp + c * arq;
			a[q][r] = a[r][q];

			for (row = 0; row < 3; row++)
			{
				double vrp = evecs[row][p];
				double vrq = evecs[row][q];

				evecs[row][p] = c * vrp - s * vrq;
				evecs[row][q] = s * vrp + c * vrq;
			}
		}
	}

	evals[0] = a[0][0];
	evals[1] = a[1][1];
	evals[2] = a[2][2];
}

static int scorpion_shader_scroll_hint(long shader_tag_index)
{
	struct shader const *shader;
	struct wt3d_shader_model const *sm;
	boolean u_anim, v_anim;

	if (shader_tag_index == NONE || !tag_index_is_group(shader_tag_index, SHADER_DEFINITION_TAG))
		return -1;
	shader = shader_definition_get(shader_tag_index);
	if (!shader || shader->base.type != _wt3d_shader_type_model)
		return -1;
	sm = (struct wt3d_shader_model const *)shader;

	u_anim = (sm->texture_animation.u_source != 0 ||
		(sm->texture_animation.u_function != 0 && sm->texture_animation.u_period != 0.0f));
	v_anim = (sm->texture_animation.v_source != 0 ||
		(sm->texture_animation.v_function != 0 && sm->texture_animation.v_period != 0.0f));
	if (v_anim && !u_anim)
		return 1;
	if (u_anim && !v_anim)
		return 0;
	return -1;
}

/* Estimate number of transverse cleats per 1.0 UV tile along scroll_axis (0=U, 1=V) */
static long estimate_cleats_per_uv_tile(struct wt3d_texture_maps const *maps, int scroll_axis)
{
	unsigned long len, w_span, w_lo, w_hi, i, j;
	double *prof = NULL;
	double mean = 0.0, var_sum = 0.0;
	double best_power = 0.0;
	long k, max_k, k_best = 0;

	if (!maps->luma || maps->base_w < 8 || maps->base_h < 8)
		return 0;

	if (scroll_axis == 1)
	{
		len = maps->base_h;
		w_span = maps->base_w;
	}
	else
	{
		len = maps->base_w;
		w_span = maps->base_h;
	}

	prof = (double *)malloc((size_t)len * sizeof(double));
	if (!prof)
		return 0;

	w_lo = w_span / 5UL;
	w_hi = w_span - w_lo;
	if (w_hi <= w_lo)
	{
		w_lo = 0;
		w_hi = w_span;
	}

	for (i = 0; i < len; i++)
	{
		double sum = 0.0;

		for (j = w_lo; j < w_hi; j++)
		{
			unsigned long idx = (scroll_axis == 1) ? (i * maps->base_w + j) : (j * maps->base_w + i);

			sum += (double)maps->luma[idx];
		}
		prof[i] = sum / (double)(w_hi - w_lo);
		mean += prof[i];
	}
	mean /= (double)len;

	for (i = 0; i < len; i++)
	{
		prof[i] -= mean;
		var_sum += prof[i] * prof[i];
	}
	if (var_sum <= 1e-6)
	{
		safe_free(prof);
		return 0;
	}

	max_k = (long)(len / 4UL);
	if (max_k > 10)
		max_k = 10;

	for (k = 1; k <= max_k; k++)
	{
		double c_sum = 0.0, s_sum = 0.0;
		double freq = (double)WT3D_TWO_PI * (double)k / (double)len;
		double power;

		for (i = 0; i < len; i++)
		{
			double ang = freq * (double)i;

			c_sum += prof[i] * cos(ang);
			s_sum += prof[i] * sin(ang);
		}
		power = (c_sum * c_sum + s_sum * s_sum) * 2.0 / ((double)len * (double)len);
		if (power > best_power)
		{
			best_power = power;
			k_best = k;
		}
	}

	safe_free(prof);
	if (best_power < 0.12 * (var_sum / (double)len))
		return 0;
	return k_best;
}

static long uf_find(long *parent, long x)
{
	long root = x;

	while (parent[root] != root)
		root = parent[root];
	while (parent[x] != root)
	{
		long next = parent[x];

		parent[x] = root;
		x = next;
	}
	return root;
}

static void uf_union(long *parent, long a, long b)
{
	long ra = uf_find(parent, a);
	long rb = uf_find(parent, b);

	if (ra != rb)
		parent[rb] = ra;
}

static long analyze_scorpion_pods(
	struct model_vertex_uncompressed const *verts,
	long vcount,
	unsigned short const *tris,
	long tcount,
	real winding_sign,
	struct wt3d_texture_maps const *maps,
	int scroll_hint,
	struct wt3d_tread_pod *pods,
	long max_pods)
{
	long *vert_weld = NULL;
	real_point3d *weld_pos = NULL;
	short *weld_node = NULL;
	long *uf_parent = NULL;
	long *tri_pod = NULL;
	long *comp_root = NULL;
	short *comp_node = NULL;
	real_point3d *comp_min = NULL;
	real_point3d *comp_max = NULL;
	long *comp_merge = NULL;
	long weld_count = 0;
	long comp_count = 0;
	long pod_count = 0;
	real_point3d part_min, part_max;
	real part_diag, weld_cell, merge_pad;
	long i, t, g, r, c;

	if (vcount <= 0 || tcount <= 0 || max_pods <= 0)
		return 0;

	part_min = verts[0].position;
	part_max = verts[0].position;
	for (i = 1; i < vcount; i++)
	{
		if (verts[i].position.x < part_min.x) part_min.x = verts[i].position.x;
		if (verts[i].position.y < part_min.y) part_min.y = verts[i].position.y;
		if (verts[i].position.z < part_min.z) part_min.z = verts[i].position.z;
		if (verts[i].position.x > part_max.x) part_max.x = verts[i].position.x;
		if (verts[i].position.y > part_max.y) part_max.y = verts[i].position.y;
		if (verts[i].position.z > part_max.z) part_max.z = verts[i].position.z;
	}
	part_diag = (real)sqrt((double)(
		(part_max.x - part_min.x) * (part_max.x - part_min.x) +
		(part_max.y - part_min.y) * (part_max.y - part_min.y) +
		(part_max.z - part_min.z) * (part_max.z - part_min.z)));
	if (part_diag <= 1e-4f)
		return 0;

	vert_weld = (long *)malloc((size_t)vcount * sizeof(long));
	weld_pos = (real_point3d *)malloc((size_t)vcount * sizeof(*weld_pos));
	weld_node = (short *)malloc((size_t)vcount * sizeof(short));
	tri_pod = (long *)malloc((size_t)tcount * sizeof(long));
	if (!vert_weld || !weld_pos || !weld_node || !tri_pod)
		goto cleanup;

	weld_cell = MAX(1e-4f, 0.0015f * part_diag);
	weld_count = build_position_welds(verts, vcount, weld_cell, vert_weld, weld_pos, weld_node);
	if (weld_count <= 0)
		goto cleanup;

	uf_parent = (long *)malloc((size_t)weld_count * sizeof(long));
	if (!uf_parent)
		goto cleanup;
	for (i = 0; i < weld_count; i++)
		uf_parent[i] = i;

	for (t = 0; t < tcount; t++)
	{
		long wa = vert_weld[tris[t * 3 + 0]];
		long wb = vert_weld[tris[t * 3 + 1]];
		long wc = vert_weld[tris[t * 3 + 2]];

		if (weld_node[wa] == weld_node[wb])
			uf_union(uf_parent, wa, wb);
		if (weld_node[wa] == weld_node[wc])
			uf_union(uf_parent, wa, wc);
		if (weld_node[wb] == weld_node[wc])
			uf_union(uf_parent, wb, wc);
	}

	comp_root = (long *)malloc((size_t)weld_count * sizeof(long));
	comp_node = (short *)malloc((size_t)weld_count * sizeof(short));
	comp_min = (real_point3d *)malloc((size_t)weld_count * sizeof(*comp_min));
	comp_max = (real_point3d *)malloc((size_t)weld_count * sizeof(*comp_max));
	comp_merge = (long *)malloc((size_t)weld_count * sizeof(long));
	if (!comp_root || !comp_node || !comp_min || !comp_max || !comp_merge)
		goto cleanup;

	/* Discover connected components across triangles */
	for (t = 0; t < tcount; t++)
	{
		unsigned short ia = tris[t * 3 + 0];
		unsigned short ib = tris[t * 3 + 1];
		unsigned short ic = tris[t * 3 + 2];
		long root = uf_find(uf_parent, vert_weld[ia]);
		long found = NONE;
		long ci;
		unsigned short idx[3];
		int k;

		for (ci = 0; ci < comp_count; ci++)
		{
			if (comp_root[ci] == root)
			{
				found = ci;
				break;
			}
		}
		if (found == NONE)
		{
			found = comp_count++;
			comp_root[found] = root;
			comp_node[found] = verts[ia].nodes[0];
			comp_min[found] = verts[ia].position;
			comp_max[found] = verts[ia].position;
			comp_merge[found] = found;
		}
		tri_pod[t] = found;

		idx[0] = ia;
		idx[1] = ib;
		idx[2] = ic;
		for (k = 0; k < 3; k++)
		{
			real_point3d p = verts[idx[k]].position;

			if (p.x < comp_min[found].x) comp_min[found].x = p.x;
			if (p.y < comp_min[found].y) comp_min[found].y = p.y;
			if (p.z < comp_min[found].z) comp_min[found].z = p.z;
			if (p.x > comp_max[found].x) comp_max[found].x = p.x;
			if (p.y > comp_max[found].y) comp_max[found].y = p.y;
			if (p.z > comp_max[found].z) comp_max[found].z = p.z;
		}
	}

	/* Merge disconnected sub-pieces of the same pod (same node + overlapping padded AABB) */
	merge_pad = MAX(0.01f, 0.015f * part_diag);
	for (i = 0; i < comp_count; i++)
	{
		long j;

		for (j = i + 1; j < comp_count; j++)
		{
			long ri = uf_find(comp_merge, i);
			long rj = uf_find(comp_merge, j);

			if (ri == rj || comp_node[ri] != comp_node[rj])
				continue;
			if (comp_min[ri].x - merge_pad <= comp_max[rj].x &&
				comp_max[ri].x + merge_pad >= comp_min[rj].x &&
				comp_min[ri].y - merge_pad <= comp_max[rj].y &&
				comp_max[ri].y + merge_pad >= comp_min[rj].y &&
				comp_min[ri].z - merge_pad <= comp_max[rj].z &&
				comp_max[ri].z + merge_pad >= comp_min[rj].z)
			{
				comp_merge[rj] = ri;
				if (comp_min[rj].x < comp_min[ri].x) comp_min[ri].x = comp_min[rj].x;
				if (comp_min[rj].y < comp_min[ri].y) comp_min[ri].y = comp_min[rj].y;
				if (comp_min[rj].z < comp_min[ri].z) comp_min[ri].z = comp_min[rj].z;
				if (comp_max[rj].x > comp_max[ri].x) comp_max[ri].x = comp_max[rj].x;
				if (comp_max[rj].y > comp_max[ri].y) comp_max[ri].y = comp_max[rj].y;
				if (comp_max[rj].z > comp_max[ri].z) comp_max[ri].z = comp_max[rj].z;
			}
		}
	}

	/* Assign compact pod indices 0..pod_count-1 */
	for (i = 0; i < comp_count; i++)
		comp_root[i] = NONE;
	for (t = 0; t < tcount; t++)
	{
		long root = uf_find(comp_merge, tri_pod[t]);

		if (comp_root[root] == NONE)
		{
			if (pod_count < max_pods)
			{
				memset(&pods[pod_count], 0, sizeof(pods[pod_count]));
				pods[pod_count].node_index = comp_node[root];
				pods[pod_count].bb_min = comp_min[root];
				pods[pod_count].bb_max = comp_max[root];
				comp_root[root] = pod_count++;
			}
		}
		tri_pod[t] = comp_root[root];
	}

	/* Analyze each track pod's local coordinate frame, scroll axis, and 128-bin arc-length profile */
	for (g = 0; g < pod_count; g++)
	{
		double cov_n[3][3], cov_u[3][3], cov_v[3][3];
		double evals[3], evecs[3][3];
		double uv_area_sum = 0.0, du_rate_sum = 0.0, dv_rate_sum = 0.0;
		double total_area = 0.0;
		double lin_u = 0.0, lin_v = 0.0;
		double trace_n;
		int scroll_axis;
		real_vector3d a_ax, b0, b1, ref, u_ax, v_ax;
		double c2_00 = 0.0, c2_01 = 0.0, c2_11 = 0.0;
		double ang2d, ca2d, sa2d;
		real_point3d approx_c;
		real u_min = FLT_MAX, u_max = -FLT_MAX;
		real v_min = FLT_MAX, v_max = -FLT_MAX;
		real a_min = FLT_MAX, a_max = -FLT_MAX;
		real r_prof[WT3D_SCORPION_ARC_BINS];
		real r_tmp[WT3D_SCORPION_ARC_BINS];
		long b, valid_bins = 0, outer_belt_tris = 0;
		long cleats_per_tile;

		memset(cov_n, 0, sizeof(cov_n));
		memset(cov_u, 0, sizeof(cov_u));
		memset(cov_v, 0, sizeof(cov_v));

		for (t = 0; t < tcount; t++)
		{
			unsigned short ia, ib, ic;
			real_vector3d e1, e2, fn, un;
			double area;
			double u0, v0, u1, v1, u2, v2, du1, dv1, du2, dv2, det;

			if (tri_pod[t] != g)
				continue;
			ia = tris[t * 3 + 0];
			ib = tris[t * 3 + 1];
			ic = tris[t * 3 + 2];

			e1.i = verts[ib].position.x - verts[ia].position.x;
			e1.j = verts[ib].position.y - verts[ia].position.y;
			e1.k = verts[ib].position.z - verts[ia].position.z;
			e2.i = verts[ic].position.x - verts[ia].position.x;
			e2.j = verts[ic].position.y - verts[ia].position.y;
			e2.k = verts[ic].position.z - verts[ia].position.z;
			vec3_cross(&e1, &e2, &fn);
			fn.i *= winding_sign;
			fn.j *= winding_sign;
			fn.k *= winding_sign;
			area = 0.5 * sqrt((double)(fn.i * fn.i + fn.j * fn.j + fn.k * fn.k));
			if (area <= 1e-12)
				continue;
			total_area += area;

			un = fn;
			if (vec3_normalize(&un) > 1e-8f)
			{
				double nv[3];

				nv[0] = (double)un.i;
				nv[1] = (double)un.j;
				nv[2] = (double)un.k;
				for (r = 0; r < 3; r++)
				{
					for (c = 0; c < 3; c++)
						cov_n[r][c] += area * nv[r] * nv[c];
				}
			}

			u0 = (double)verts[ia].texcoord.x * (double)maps->u_scale;
			v0 = (double)verts[ia].texcoord.y * (double)maps->v_scale;
			u1 = (double)verts[ib].texcoord.x * (double)maps->u_scale;
			v1 = (double)verts[ib].texcoord.y * (double)maps->v_scale;
			u2 = (double)verts[ic].texcoord.x * (double)maps->u_scale;
			v2 = (double)verts[ic].texcoord.y * (double)maps->v_scale;
			du1 = u1 - u0;
			dv1 = v1 - v0;
			du2 = u2 - u0;
			dv2 = v2 - v0;
			det = du1 * dv2 - du2 * dv1;
			if (fabs(det) > 1e-8)
			{
				double inv_det = 1.0 / det;
				double dp_du[3], dp_dv[3];
				double len_u, len_v;

				dp_du[0] = ((double)e1.i * dv2 - (double)e2.i * dv1) * inv_det;
				dp_du[1] = ((double)e1.j * dv2 - (double)e2.j * dv1) * inv_det;
				dp_du[2] = ((double)e1.k * dv2 - (double)e2.k * dv1) * inv_det;
				dp_dv[0] = ((double)e2.i * du1 - (double)e1.i * du2) * inv_det;
				dp_dv[1] = ((double)e2.j * du1 - (double)e1.j * du2) * inv_det;
				dp_dv[2] = ((double)e2.k * du1 - (double)e1.k * du2) * inv_det;
				len_u = sqrt(dp_du[0] * dp_du[0] + dp_du[1] * dp_du[1] + dp_du[2] * dp_du[2]);
				len_v = sqrt(dp_dv[0] * dp_dv[0] + dp_dv[1] * dp_dv[1] + dp_dv[2] * dp_dv[2]);
				if (len_u > 1e-6 && len_v > 1e-6)
				{
					double eu[3], ev[3];

					eu[0] = dp_du[0] / len_u;
					eu[1] = dp_du[1] / len_u;
					eu[2] = dp_du[2] / len_u;
					ev[0] = dp_dv[0] / len_v;
					ev[1] = dp_dv[1] / len_v;
					ev[2] = dp_dv[2] / len_v;
					for (r = 0; r < 3; r++)
					{
						for (c = 0; c < 3; c++)
						{
							cov_u[r][c] += area * eu[r] * eu[c];
							cov_v[r][c] += area * ev[r] * ev[c];
						}
					}
					du_rate_sum += area / len_u;
					dv_rate_sum += area / len_v;
					uv_area_sum += area;
				}
			}
		}

		if (total_area <= 1e-8)
			continue;

		/* Compute UV tangent linearity for U and V */
		if (uv_area_sum > 1e-8)
		{
			double tr_u = cov_u[0][0] + cov_u[1][1] + cov_u[2][2];
			double tr_v = cov_v[0][0] + cov_v[1][1] + cov_v[2][2];

			if (tr_u > 1e-10)
			{
				double max_e;

				jacobi_eigensystem(cov_u, evals, evecs);
				max_e = evals[0];
				if (evals[1] > max_e) max_e = evals[1];
				if (evals[2] > max_e) max_e = evals[2];
				lin_u = max_e / tr_u;
			}
			if (tr_v > 1e-10)
			{
				double max_e;

				jacobi_eigensystem(cov_v, evals, evecs);
				max_e = evals[0];
				if (evals[1] > max_e) max_e = evals[1];
				if (evals[2] > max_e) max_e = evals[2];
				lin_v = max_e / tr_v;
			}
		}

		if (scroll_hint >= 0)
			scroll_axis = scroll_hint;
		else if (uv_area_sum > 1e-8 && lin_u > lin_v + 0.05)
			scroll_axis = 1;
		else if (uv_area_sum > 1e-8 && lin_v > lin_u + 0.05)
			scroll_axis = 0;
		else if (uv_area_sum > 1e-8)
			scroll_axis = (dv_rate_sum >= du_rate_sum) ? 1 : 0;
		else
			scroll_axis = 1;

		/* Determine lateral width axis A: prefer coherent width UV tangent, fallback to smallest normal eigenvector */
		trace_n = cov_n[0][0] + cov_n[1][1] + cov_n[2][2];
		{
			boolean got_axis = FALSE;
			double lin_w = (scroll_axis == 1) ? lin_u : lin_v;

			if (uv_area_sum > 1e-8 && lin_w >= 0.78)
			{
				int best = 0;
				double n_align = 0.0;

				jacobi_eigensystem((scroll_axis == 1) ? cov_u : cov_v, evals, evecs);
				if (evals[1] > evals[best]) best = 1;
				if (evals[2] > evals[best]) best = 2;
				a_ax.i = (real)evecs[0][best];
				a_ax.j = (real)evecs[1][best];
				a_ax.k = (real)evecs[2][best];
				vec3_ensure_unit(&a_ax, 0.0f, 1.0f, 0.0f);

				if (trace_n > 1e-10)
				{
					double av[3];

					av[0] = (double)a_ax.i;
					av[1] = (double)a_ax.j;
					av[2] = (double)a_ax.k;
					for (r = 0; r < 3; r++)
					{
						for (c = 0; c < 3; c++)
							n_align += av[r] * cov_n[r][c] * av[c];
					}
					n_align /= trace_n;
				}
				if (n_align < 0.45)
					got_axis = TRUE;
			}
			if (!got_axis)
			{
				int best = 0;

				jacobi_eigensystem(cov_n, evals, evecs);
				if (evals[1] < evals[best]) best = 1;
				if (evals[2] < evals[best]) best = 2;
				a_ax.i = (real)evecs[0][best];
				a_ax.j = (real)evecs[1][best];
				a_ax.k = (real)evecs[2][best];
				vec3_ensure_unit(&a_ax, 0.0f, 1.0f, 0.0f);
			}
			orient_axis_positive(&a_ax);
		}

		/* Build orthonormal loop-plane basis (U, V) with U aligned to pod's longest axis */
		if ((real)fabs((double)a_ax.k) < 0.9f)
		{
			ref.i = 0.0f;
			ref.j = 0.0f;
			ref.k = 1.0f;
		}
		else
		{
			ref.i = 1.0f;
			ref.j = 0.0f;
			ref.k = 0.0f;
		}
		vec3_cross(&ref, &a_ax, &b0);
		vec3_ensure_unit(&b0, 1.0f, 0.0f, 0.0f);
		vec3_cross(&a_ax, &b0, &b1);
		vec3_ensure_unit(&b1, 0.0f, 0.0f, 1.0f);

		approx_c.x = 0.5f * (pods[g].bb_min.x + pods[g].bb_max.x);
		approx_c.y = 0.5f * (pods[g].bb_min.y + pods[g].bb_max.y);
		approx_c.z = 0.5f * (pods[g].bb_min.z + pods[g].bb_max.z);

		for (t = 0; t < tcount; t++)
		{
			int k;

			if (tri_pod[t] != g)
				continue;
			for (k = 0; k < 3; k++)
			{
				real_point3d p = verts[tris[t * 3 + k]].position;
				real_vector3d d;
				double x0, y0;

				d.i = p.x - approx_c.x;
				d.j = p.y - approx_c.y;
				d.k = p.z - approx_c.z;
				x0 = (double)vec3_dot(&d, &b0);
				y0 = (double)vec3_dot(&d, &b1);
				c2_00 += x0 * x0;
				c2_01 += x0 * y0;
				c2_11 += y0 * y0;
			}
		}

		ang2d = 0.5 * atan2(2.0 * c2_01, c2_00 - c2_11);
		ca2d = cos(ang2d);
		sa2d = sin(ang2d);
		u_ax.i = (real)((double)b0.i * ca2d + (double)b1.i * sa2d);
		u_ax.j = (real)((double)b0.j * ca2d + (double)b1.j * sa2d);
		u_ax.k = (real)((double)b0.k * ca2d + (double)b1.k * sa2d);
		vec3_ensure_unit(&u_ax, b0.i, b0.j, b0.k);
		vec3_cross(&a_ax, &u_ax, &v_ax);
		vec3_ensure_unit(&v_ax, b1.i, b1.j, b1.k);

		/* Measure exact pod extents in (U, V, A) */
		for (t = 0; t < tcount; t++)
		{
			int k;

			if (tri_pod[t] != g)
				continue;
			for (k = 0; k < 3; k++)
			{
				real_point3d p = verts[tris[t * 3 + k]].position;
				real_vector3d d;
				real uc, vc, ac;

				d.i = p.x - approx_c.x;
				d.j = p.y - approx_c.y;
				d.k = p.z - approx_c.z;
				uc = vec3_dot(&d, &u_ax);
				vc = vec3_dot(&d, &v_ax);
				ac = vec3_dot(&d, &a_ax);
				if (uc < u_min) u_min = uc;
				if (uc > u_max) u_max = uc;
				if (vc < v_min) v_min = vc;
				if (vc > v_max) v_max = vc;
				if (ac < a_min) a_min = ac;
				if (ac > a_max) a_max = ac;
			}
		}

		if (u_max <= u_min || v_max <= v_min || a_max <= a_min)
			continue;

		{
			real um = 0.5f * (u_min + u_max);
			real vm = 0.5f * (v_min + v_max);
			real am = 0.5f * (a_min + a_max);

			pods[g].center.x = approx_c.x + u_ax.i * um + v_ax.i * vm + a_ax.i * am;
			pods[g].center.y = approx_c.y + u_ax.j * um + v_ax.j * vm + a_ax.j * am;
			pods[g].center.z = approx_c.z + u_ax.k * um + v_ax.k * vm + a_ax.k * am;
		}
		pods[g].axis_u = u_ax;
		pods[g].axis_v = v_ax;
		pods[g].axis_a = a_ax;
		pods[g].u_half = 0.5f * (u_max - u_min);
		pods[g].v_half = 0.5f * (v_max - v_min);
		pods[g].half_width = 0.5f * (a_max - a_min);

		if (pods[g].half_width <= 0.005f || pods[g].u_half <= 0.02f || pods[g].v_half <= 0.02f)
			continue;

		/* Sample 128-bin outer belt polar radius envelope along outer belt triangle edges */
		for (b = 0; b < WT3D_SCORPION_ARC_BINS; b++)
			r_prof[b] = -1.0f;

		for (t = 0; t < tcount; t++)
		{
			unsigned short ia, ib, ic;
			real_vector3d e1, e2, fn, un, d_mid, d_ellip;
			real uc_m, vc_m;
			real_point3d pts[3];
			int ei, s;

			if (tri_pod[t] != g)
				continue;
			ia = tris[t * 3 + 0];
			ib = tris[t * 3 + 1];
			ic = tris[t * 3 + 2];
			pts[0] = verts[ia].position;
			pts[1] = verts[ib].position;
			pts[2] = verts[ic].position;

			e1.i = pts[1].x - pts[0].x;
			e1.j = pts[1].y - pts[0].y;
			e1.k = pts[1].z - pts[0].z;
			e2.i = pts[2].x - pts[0].x;
			e2.j = pts[2].y - pts[0].y;
			e2.k = pts[2].z - pts[0].z;
			vec3_cross(&e1, &e2, &fn);
			fn.i *= winding_sign;
			fn.j *= winding_sign;
			fn.k *= winding_sign;
			un = fn;
			if (vec3_normalize(&un) <= 1e-6f)
				continue;

			/* Reject side faces */
			if ((real)fabs((double)vec3_dot(&un, &a_ax)) >= 0.70f)
				continue;

			/* Reject inward-facing inner belt faces via elliptically normalized outward direction */
			d_mid.i = (pts[0].x + pts[1].x + pts[2].x) * (1.0f / 3.0f) - pods[g].center.x;
			d_mid.j = (pts[0].y + pts[1].y + pts[2].y) * (1.0f / 3.0f) - pods[g].center.y;
			d_mid.k = (pts[0].z + pts[1].z + pts[2].z) * (1.0f / 3.0f) - pods[g].center.z;
			uc_m = vec3_dot(&d_mid, &u_ax) / pods[g].u_half;
			vc_m = vec3_dot(&d_mid, &v_ax) / pods[g].v_half;
			d_ellip.i = u_ax.i * uc_m + v_ax.i * vc_m;
			d_ellip.j = u_ax.j * uc_m + v_ax.j * vc_m;
			d_ellip.k = u_ax.k * uc_m + v_ax.k * vc_m;
			if (vec3_normalize(&d_ellip) <= 1e-6f)
				continue;
			if (vec3_dot(&un, &d_ellip) < 0.05f)
				continue;

			outer_belt_tris++;

			for (ei = 0; ei < 3; ei++)
			{
				real_point3d pa = pts[ei];
				real_point3d pb = pts[(ei + 1) % 3];

				for (s = 0; s <= 16; s++)
				{
					real frac = (real)s * (1.0f / 16.0f);
					real_vector3d d;
					real uc, vc, rad, theta;
					long bin;

					d.i = pa.x + (pb.x - pa.x) * frac - pods[g].center.x;
					d.j = pa.y + (pb.y - pa.y) * frac - pods[g].center.y;
					d.k = pa.z + (pb.z - pa.z) * frac - pods[g].center.z;
					uc = vec3_dot(&d, &u_ax);
					vc = vec3_dot(&d, &v_ax);
					rad = (real)sqrt((double)(uc * uc + vc * vc));
					if (rad <= 1e-6f)
						continue;
					theta = (real)atan2((double)vc, (double)uc);
					bin = (long)floor((double)((theta + WT3D_PI) * ((real)WT3D_SCORPION_ARC_BINS / WT3D_TWO_PI)) + 0.5);
					if (bin < 0)
						bin = 0;
					bin &= (WT3D_SCORPION_ARC_BINS - 1);
					if (rad > r_prof[bin])
						r_prof[bin] = rad;
				}
			}
		}

		for (b = 0; b < WT3D_SCORPION_ARC_BINS; b++)
		{
			if (r_prof[b] > 0.0f)
				valid_bins++;
		}
		if (outer_belt_tris < 4 || valid_bins < 8)
			continue;

		/* Circularly interpolate any unpopulated polar bins */
		for (b = 0; b < WT3D_SCORPION_ARC_BINS; b++)
		{
			if (r_prof[b] > 0.0f)
				continue;
			{
				long dl = 1, dr = 1;
				long bl = b, br = b;

				while (dl < WT3D_SCORPION_ARC_BINS)
				{
					bl = (b - dl) & (WT3D_SCORPION_ARC_BINS - 1);
					if (r_prof[bl] > 0.0f)
						break;
					dl++;
				}
				while (dr < WT3D_SCORPION_ARC_BINS)
				{
					br = (b + dr) & (WT3D_SCORPION_ARC_BINS - 1);
					if (r_prof[br] > 0.0f)
						break;
					dr++;
				}
				r_prof[b] = (r_prof[bl] * (real)dr + r_prof[br] * (real)dl) / (real)(dl + dr);
			}
		}

		/* Two light circular smoothing passes for C1 arc-length integration */
		for (i = 0; i < 2; i++)
		{
			for (b = 0; b < WT3D_SCORPION_ARC_BINS; b++)
			{
				long prev = (b - 1) & (WT3D_SCORPION_ARC_BINS - 1);
				long next = (b + 1) & (WT3D_SCORPION_ARC_BINS - 1);

				r_tmp[b] = 0.25f * r_prof[prev] + 0.5f * r_prof[b] + 0.25f * r_prof[next];
			}
			memcpy(r_prof, r_tmp, sizeof(r_prof));
		}

		/* Integrate physical perimeter arc length cum_arc[0..128] */
		pods[g].cum_arc[0] = 0.0f;
		for (b = 0; b < WT3D_SCORPION_ARC_BINS; b++)
		{
			long b_next = (b + 1) & (WT3D_SCORPION_ARC_BINS - 1);
			double th0 = -(double)WT3D_PI + (double)b * ((double)WT3D_TWO_PI / (double)WT3D_SCORPION_ARC_BINS);
			double th1 = -(double)WT3D_PI + (double)(b + 1) * ((double)WT3D_TWO_PI / (double)WT3D_SCORPION_ARC_BINS);
			double x0 = (double)r_prof[b] * cos(th0);
			double y0 = (double)r_prof[b] * sin(th0);
			double x1 = (double)r_prof[b_next] * cos(th1);
			double y1 = (double)r_prof[b_next] * sin(th1);
			double ds = sqrt((x1 - x0) * (x1 - x0) + (y1 - y0) * (y1 - y0));

			pods[g].cum_arc[b + 1] = pods[g].cum_arc[b] + (real)ds;
		}
		pods[g].perimeter = pods[g].cum_arc[WT3D_SCORPION_ARC_BINS];
		if (pods[g].perimeter <= 0.05f)
			continue;

		/* Align cleat count with scrolling tread texture repeat frequency when available */
		cleats_per_tile = estimate_cleats_per_uv_tile(maps, scroll_axis);
		pods[g].cleat_count = WT3D_SCORPION_DEFAULT_CLEATS;
		if (cleats_per_tile > 0 && uv_area_sum > 1e-8)
		{
			double uv_per_unit = ((scroll_axis == 1) ? dv_rate_sum : du_rate_sum) / uv_area_sum;
			double uv_wraps = uv_per_unit * (double)pods[g].perimeter;

			if (uv_wraps > 0.5 && uv_wraps < 32.0)
			{
				long est = (long)floor(uv_wraps * (double)cleats_per_tile + 0.5);

				if (est > 0)
					pods[g].cleat_count = PIN(est, WT3D_SCORPION_MIN_CLEATS, WT3D_SCORPION_MAX_CLEATS);
			}
		}
		pods[g].valid = TRUE;
	}

cleanup:
	safe_free(vert_weld);
	safe_free(weld_pos);
	safe_free(weld_node);
	safe_free(uf_parent);
	safe_free(tri_pod);
	safe_free(comp_root);
	safe_free(comp_node);
	safe_free(comp_min);
	safe_free(comp_max);
	safe_free(comp_merge);
	return pod_count;
}

static long find_scorpion_pod(
	struct wt3d_tread_pod const *pods,
	long pod_count,
	short node_index,
	real_point3d const *pos)
{
	long g;
	long match_count = 0;
	long single_match = NONE;
	long best = NONE;
	real best_d2 = FLT_MAX;

	for (g = 0; g < pod_count; g++)
	{
		if (!pods[g].valid || pods[g].node_index != node_index)
			continue;
		match_count++;
		single_match = g;
	}
	if (match_count == 1)
		return single_match;

	for (g = 0; g < pod_count; g++)
	{
		real margin, dx, dy, dz, d2;

		if (!pods[g].valid)
			continue;
		if (match_count > 0 && pods[g].node_index != node_index)
			continue;
		margin = 0.05f * pods[g].perimeter;
		if (pos->x >= pods[g].bb_min.x - margin && pos->x <= pods[g].bb_max.x + margin &&
			pos->y >= pods[g].bb_min.y - margin && pos->y <= pods[g].bb_max.y + margin &&
			pos->z >= pods[g].bb_min.z - margin && pos->z <= pods[g].bb_max.z + margin)
		{
			dx = pos->x - pods[g].center.x;
			dy = pos->y - pods[g].center.y;
			dz = pos->z - pods[g].center.z;
			d2 = dx * dx + dy * dy + dz * dz;
			if (d2 < best_d2)
			{
				best_d2 = d2;
				best = g;
			}
		}
	}
	if (best != NONE)
		return best;

	for (g = 0; g < pod_count; g++)
	{
		real dx, dy, dz, d2;

		if (!pods[g].valid)
			continue;
		if (match_count > 0 && pods[g].node_index != node_index)
			continue;
		dx = pos->x - pods[g].center.x;
		dy = pos->y - pods[g].center.y;
		dz = pos->z - pods[g].center.z;
		d2 = dx * dx + dy * dy + dz * dz;
		if (d2 < best_d2)
		{
			best_d2 = d2;
			best = g;
		}
	}
	return best;
}

static long refine_edge_lookup(
	struct wt3d_edge_entry const *table,
	unsigned long table_mask,
	unsigned short u,
	unsigned short v)
{
	unsigned short lo = (u < v) ? u : v;
	unsigned short hi = (u < v) ? v : u;
	unsigned long hash = ((unsigned long)lo * 73856093UL) ^ ((unsigned long)hi * 19349663UL);
	unsigned long slot = hash & table_mask;

	for (;;)
	{
		if (table[slot].first_vert == NONE)
			return NONE;
		if (table[slot].u_lo == lo && table[slot].u_hi == hi)
			return table[slot].first_vert;
		slot = (slot + 1) & table_mask;
	}
}

static void refine_edge_mark(
	struct wt3d_edge_entry *table,
	unsigned long table_mask,
	unsigned short u,
	unsigned short v,
	long *split_count)
{
	unsigned short lo = (u < v) ? u : v;
	unsigned short hi = (u < v) ? v : u;
	unsigned long hash = ((unsigned long)lo * 73856093UL) ^ ((unsigned long)hi * 19349663UL);
	unsigned long slot = hash & table_mask;

	for (;;)
	{
		if (table[slot].first_vert == NONE)
		{
			table[slot].u_lo = lo;
			table[slot].u_hi = hi;
			table[slot].first_vert = (*split_count)++;
			return;
		}
		if (table[slot].u_lo == lo && table[slot].u_hi == hi)
			return;
		slot = (slot + 1) & table_mask;
	}
}

static real point3d_dist2(real_point3d const *a, real_point3d const *b)
{
	real dx = a->x - b->x;
	real dy = a->y - b->y;
	real dz = a->z - b->z;

	return dx * dx + dy * dy + dz * dz;
}

/* One watertight, T-junction-free edge-length refinement pass.
Splits every edge longer than max_edge_len at its exact midpoint while
preserving original triangle winding and UV-seam symmetry. */
static boolean refine_long_edges_pass(
	struct model_vertex_uncompressed const *in_verts,
	long in_vcount,
	unsigned short const *in_tris,
	long in_tcount,
	real max_edge_len,
	struct model_vertex_uncompressed **out_verts,
	long *out_vcount,
	unsigned short **out_tris,
	long *out_tcount)
{
	unsigned long table_size = 64;
	unsigned long table_mask;
	struct wt3d_edge_entry *edge_table = NULL;
	struct model_vertex_uncompressed *verts = NULL;
	unsigned short *tris = NULL;
	real max_len2 = max_edge_len * max_edge_len;
	long split_count = 0;
	long new_vcount, new_tcount = 0, emit_t = 0;
	long t;
	unsigned long slot;

	while (table_size < (unsigned long)in_tcount * 8UL)
		table_size <<= 1;
	table_mask = table_size - 1;

	edge_table = (struct wt3d_edge_entry *)malloc(table_size * sizeof(*edge_table));
	if (!edge_table)
		return FALSE;
	for (slot = 0; slot < table_size; slot++)
		edge_table[slot].first_vert = NONE;

	/* Pass 1: mark every edge longer than max_edge_len */
	for (t = 0; t < in_tcount; t++)
	{
		unsigned short a = in_tris[t * 3 + 0];
		unsigned short b = in_tris[t * 3 + 1];
		unsigned short c = in_tris[t * 3 + 2];

		if (point3d_dist2(&in_verts[a].position, &in_verts[b].position) > max_len2)
			refine_edge_mark(edge_table, table_mask, a, b, &split_count);
		if (point3d_dist2(&in_verts[b].position, &in_verts[c].position) > max_len2)
			refine_edge_mark(edge_table, table_mask, b, c, &split_count);
		if (point3d_dist2(&in_verts[c].position, &in_verts[a].position) > max_len2)
			refine_edge_mark(edge_table, table_mask, c, a, &split_count);
	}

	if (split_count <= 0)
	{
		safe_free(edge_table);
		return FALSE;
	}

	/* Pass 2: count exact resulting triangle count and check budget */
	for (t = 0; t < in_tcount; t++)
	{
		unsigned short a = in_tris[t * 3 + 0];
		unsigned short b = in_tris[t * 3 + 1];
		unsigned short c = in_tris[t * 3 + 2];
		long sc = 0;

		if (refine_edge_lookup(edge_table, table_mask, a, b) != NONE) sc++;
		if (refine_edge_lookup(edge_table, table_mask, b, c) != NONE) sc++;
		if (refine_edge_lookup(edge_table, table_mask, c, a) != NONE) sc++;
		new_tcount += (sc + 1);
	}

	new_vcount = in_vcount + split_count;
	if (new_vcount > WT3D_SCORPION_MAX_REFINED_VERTS ||
		new_tcount > WT3D_SCORPION_MAX_REFINED_TRIS)
	{
		safe_free(edge_table);
		return FALSE;
	}

	verts = (struct model_vertex_uncompressed *)malloc((size_t)new_vcount * sizeof(*verts));
	tris = (unsigned short *)malloc((size_t)(new_tcount * 3) * sizeof(unsigned short));
	if (!verts || !tris)
	{
		safe_free(edge_table);
		safe_free(verts);
		safe_free(tris);
		return FALSE;
	}

	memcpy(verts, in_verts, (size_t)in_vcount * sizeof(*verts));
	for (slot = 0; slot < table_size; slot++)
	{
		if (edge_table[slot].first_vert != NONE)
		{
			long mid = in_vcount + edge_table[slot].first_vert;
			unsigned short lo = edge_table[slot].u_lo;
			unsigned short hi = edge_table[slot].u_hi;

			edge_table[slot].first_vert = mid;
			interpolate_vertex(&verts[lo], &verts[hi], &verts[lo], 0.5f, 0.5f, 0.0f, &verts[mid]);
		}
	}

	/* Pass 3: emit exact watertight 1/2/3/4-triangle splits preserving original winding */
	for (t = 0; t < in_tcount; t++)
	{
		unsigned short a = in_tris[t * 3 + 0];
		unsigned short b = in_tris[t * 3 + 1];
		unsigned short c = in_tris[t * 3 + 2];
		long e_ab = refine_edge_lookup(edge_table, table_mask, a, b);
		long e_bc = refine_edge_lookup(edge_table, table_mask, b, c);
		long e_ca = refine_edge_lookup(edge_table, table_mask, c, a);
		int sc = (e_ab != NONE ? 1 : 0) + (e_bc != NONE ? 1 : 0) + (e_ca != NONE ? 1 : 0);

		if (sc == 0)
		{
			tris[emit_t * 3 + 0] = a;
			tris[emit_t * 3 + 1] = b;
			tris[emit_t * 3 + 2] = c;
			emit_t++;
		}
		else if (sc == 1)
		{
			unsigned short v0, v1, v2, m01;

			if (e_ab != NONE)
			{
				v0 = a; v1 = b; v2 = c; m01 = (unsigned short)e_ab;
			}
			else if (e_bc != NONE)
			{
				v0 = b; v1 = c; v2 = a; m01 = (unsigned short)e_bc;
			}
			else
			{
				v0 = c; v1 = a; v2 = b; m01 = (unsigned short)e_ca;
			}
			tris[emit_t * 3 + 0] = v0;
			tris[emit_t * 3 + 1] = m01;
			tris[emit_t * 3 + 2] = v2;
			emit_t++;
			tris[emit_t * 3 + 0] = m01;
			tris[emit_t * 3 + 1] = v1;
			tris[emit_t * 3 + 2] = v2;
			emit_t++;
		}
		else if (sc == 2)
		{
			unsigned short v0, v1, v2, m01, m20;
			real d1, d2;

			if (e_bc == NONE)
			{
				v0 = a; v1 = b; v2 = c; m01 = (unsigned short)e_ab; m20 = (unsigned short)e_ca;
			}
			else if (e_ca == NONE)
			{
				v0 = b; v1 = c; v2 = a; m01 = (unsigned short)e_bc; m20 = (unsigned short)e_ab;
			}
			else
			{
				v0 = c; v1 = a; v2 = b; m01 = (unsigned short)e_ca; m20 = (unsigned short)e_bc;
			}
			tris[emit_t * 3 + 0] = v0;
			tris[emit_t * 3 + 1] = m01;
			tris[emit_t * 3 + 2] = m20;
			emit_t++;

			d1 = point3d_dist2(&verts[m01].position, &verts[v2].position);
			d2 = point3d_dist2(&verts[m20].position, &verts[v1].position);
			if (d1 <= d2)
			{
				tris[emit_t * 3 + 0] = m01;
				tris[emit_t * 3 + 1] = v1;
				tris[emit_t * 3 + 2] = v2;
				emit_t++;
				tris[emit_t * 3 + 0] = m01;
				tris[emit_t * 3 + 1] = v2;
				tris[emit_t * 3 + 2] = m20;
				emit_t++;
			}
			else
			{
				tris[emit_t * 3 + 0] = m01;
				tris[emit_t * 3 + 1] = v1;
				tris[emit_t * 3 + 2] = m20;
				emit_t++;
				tris[emit_t * 3 + 0] = m20;
				tris[emit_t * 3 + 1] = v1;
				tris[emit_t * 3 + 2] = v2;
				emit_t++;
			}
		}
		else
		{
			unsigned short mab = (unsigned short)e_ab;
			unsigned short mbc = (unsigned short)e_bc;
			unsigned short mca = (unsigned short)e_ca;

			tris[emit_t * 3 + 0] = a;
			tris[emit_t * 3 + 1] = mab;
			tris[emit_t * 3 + 2] = mca;
			emit_t++;
			tris[emit_t * 3 + 0] = mab;
			tris[emit_t * 3 + 1] = b;
			tris[emit_t * 3 + 2] = mbc;
			emit_t++;
			tris[emit_t * 3 + 0] = mca;
			tris[emit_t * 3 + 1] = mbc;
			tris[emit_t * 3 + 2] = c;
			emit_t++;
			tris[emit_t * 3 + 0] = mab;
			tris[emit_t * 3 + 1] = mbc;
			tris[emit_t * 3 + 2] = mca;
			emit_t++;
		}
	}

	safe_free(edge_table);
	*out_verts = verts;
	*out_vcount = new_vcount;
	*out_tris = tris;
	*out_tcount = emit_t;
	return TRUE;
}

static real scorpion_pod_arc_length(struct wt3d_tread_pod const *pod, real theta)
{
	real fbin = (theta + WT3D_PI) * ((real)WT3D_SCORPION_ARC_BINS / WT3D_TWO_PI);
	long b0;
	real frac;

	while (fbin < 0.0f)
		fbin += (real)WT3D_SCORPION_ARC_BINS;
	while (fbin >= (real)WT3D_SCORPION_ARC_BINS)
		fbin -= (real)WT3D_SCORPION_ARC_BINS;
	b0 = (long)floor((double)fbin);
	if (b0 < 0)
		b0 = 0;
	if (b0 >= WT3D_SCORPION_ARC_BINS)
		b0 = WT3D_SCORPION_ARC_BINS - 1;
	frac = fbin - (real)b0;
	return pod->cum_arc[b0] + (pod->cum_arc[b0 + 1] - pod->cum_arc[b0]) * frac;
}

/* Watertight 3D Scorpion tank track cleats / grousers displacement */
static void displace_welded_scorpion_treads(
	struct model_vertex_uncompressed *verts,
	long vcount,
	unsigned short const *tris,
	long tcount,
	long const *vert_weld,
	real_point3d *weld_pos,
	short const *weld_node,
	long weld_count,
	real winding_sign,
	struct wt3d_tread_pod const *pods,
	long pod_count)
{
	real_vector3d *weld_n = NULL;
	long t, v, w;

	weld_n = (real_vector3d *)malloc((size_t)weld_count * sizeof(*weld_n));
	if (!weld_n)
		return;
	memset(weld_n, 0, (size_t)weld_count * sizeof(*weld_n));

	/* 1. Accumulate deterministic area-weighted smooth normal per welded position */
	for (t = 0; t < tcount; t++)
	{
		unsigned short ia = tris[t * 3 + 0];
		unsigned short ib = tris[t * 3 + 1];
		unsigned short ic = tris[t * 3 + 2];
		long wa = vert_weld[ia];
		long wb = vert_weld[ib];
		long wc = vert_weld[ic];
		real_vector3d e1, e2, fn;

		e1.i = verts[ib].position.x - verts[ia].position.x;
		e1.j = verts[ib].position.y - verts[ia].position.y;
		e1.k = verts[ib].position.z - verts[ia].position.z;
		e2.i = verts[ic].position.x - verts[ia].position.x;
		e2.j = verts[ic].position.y - verts[ia].position.y;
		e2.k = verts[ic].position.z - verts[ia].position.z;
		vec3_cross(&e1, &e2, &fn);
		fn.i *= winding_sign;
		fn.j *= winding_sign;
		fn.k *= winding_sign;

		weld_n[wa].i += fn.i; weld_n[wa].j += fn.j; weld_n[wa].k += fn.k;
		weld_n[wb].i += fn.i; weld_n[wb].j += fn.j; weld_n[wb].k += fn.k;
		weld_n[wc].i += fn.i; weld_n[wc].j += fn.j; weld_n[wc].k += fn.k;
	}
	for (w = 0; w < weld_count; w++)
		vec3_normalize(&weld_n[w]);

	/* 2. Displace outer tread belt welds outward with heavy armored track cleats */
	for (w = 0; w < weld_count; w++)
	{
		long g_idx;
		struct wt3d_tread_pod const *pod;
		real_vector3d d, d_ellip, disp_dir;
		real axial, s_axial, uc, vc, r, eu, ev;
		real n_axial, belt_mask, outward_dot, outward_mask, edge_taper, mask;
		real theta, arc_s, phase_u, phase, dp;
		real link_plate, grouser_bar, hinge_gap, center_groove, shoulder_bevel;
		real h_bar, h_total, cleat_amp, disp;

		g_idx = find_scorpion_pod(pods, pod_count, weld_node[w], &weld_pos[w]);
		if (g_idx == NONE || !pods[g_idx].valid)
			continue;
		pod = &pods[g_idx];

		d.i = weld_pos[w].x - pod->center.x;
		d.j = weld_pos[w].y - pod->center.y;
		d.k = weld_pos[w].z - pod->center.z;

		axial = vec3_dot(&d, &pod->axis_a);
		s_axial = clamp01((real)fabs((double)axial) / pod->half_width);
		uc = vec3_dot(&d, &pod->axis_u);
		vc = vec3_dot(&d, &pod->axis_v);
		r = (real)sqrt((double)(uc * uc + vc * vc));
		if (r <= 1e-6f)
			continue;

		/* Elliptically normalized outward direction in loop plane */
		eu = uc / pod->u_half;
		ev = vc / pod->v_half;
		d_ellip.i = pod->axis_u.i * eu + pod->axis_v.i * ev;
		d_ellip.j = pod->axis_u.j * eu + pod->axis_v.j * ev;
		d_ellip.k = pod->axis_u.k * eu + pod->axis_v.k * ev;
		if (vec3_normalize(&d_ellip) <= 1e-6f)
			continue;

		/* Mask out side faces, inner underside faces, and taper smoothly to 0 at left/right tread edges */
		n_axial = (real)fabs((double)vec3_dot(&weld_n[w], &pod->axis_a));
		belt_mask = 1.0f - smoothstep(0.45f, 0.72f, n_axial);
		outward_dot = vec3_dot(&weld_n[w], &d_ellip);
		outward_mask = smoothstep(0.08f, 0.35f, outward_dot);
		edge_taper = 1.0f - smoothstep(0.84f, 0.985f, s_axial);
		mask = belt_mask * outward_mask * edge_taper;
		if (mask <= 1e-5f)
			continue;

		/* Project smooth normal strictly into loop plane so cleats never bulge laterally into hull/shrouds */
		{
			real na = vec3_dot(&weld_n[w], &pod->axis_a);

			disp_dir.i = weld_n[w].i - pod->axis_a.i * na;
			disp_dir.j = weld_n[w].j - pod->axis_a.j * na;
			disp_dir.k = weld_n[w].k - pod->axis_a.k * na;
			if (vec3_normalize(&disp_dir) <= 1e-5f)
				disp_dir = d_ellip;
		}

		/* Uniform physical arc-length phase around closed track loop (zero seam!) */
		theta = (real)atan2((double)vc, (double)uc);
		arc_s = scorpion_pod_arc_length(pod, theta);
		phase_u = (arc_s / pod->perimeter) * (real)pod->cleat_count;
		phase = phase_u - (real)floor((double)phase_u);
		dp = (real)fabs((double)(phase - 0.5f));

		/* Heavy armored tank track cleat / grouser profile:
		   - blocky raised steel track shoe plate (dp <= 0.24, chamfered to 0.37)
		   - bold transverse traction grouser bar on link crown (dp <= 0.11, beveled to 0.21)
		   - deep recessed hinge-pin gap between consecutive links (dp >= 0.36)
		   - subtle center guide-horn groove splitting twin left/right pads (s_axial < 0.14)
		   - beveled outer cleat shoulders tapering cleanly into edge_taper */
		link_plate = 1.0f - smoothstep(0.24f, 0.37f, dp);
		grouser_bar = 1.0f - smoothstep(0.11f, 0.21f, dp);
		hinge_gap = smoothstep(0.36f, 0.46f, dp);
		center_groove = 1.0f - smoothstep(0.03f, 0.14f, s_axial);
		shoulder_bevel = 1.0f - 0.30f * smoothstep(0.72f, 0.86f, s_axial);

		h_bar = (0.65f * link_plate + 0.35f * grouser_bar) * shoulder_bevel;
		h_bar -= 0.36f * center_groove * link_plate;
		h_total = h_bar - 0.26f * hinge_gap;

		cleat_amp = MIN(0.11f * pod->half_width, 0.011f * pod->perimeter);
		if (cleat_amp > 0.07f * pod->v_half)
			cleat_amp = 0.07f * pod->v_half;

		disp = cleat_amp * h_total * mask;
		weld_pos[w].x += disp_dir.i * disp;
		weld_pos[w].y += disp_dir.j * disp;
		weld_pos[w].z += disp_dir.k * disp;
	}

	/* 3. Scatter bit-identical welded positions back to every vertex */
	for (v = 0; v < vcount; v++)
		verts[v].position = weld_pos[vert_weld[v]];

	safe_free(weld_n);
}

static boolean process_scorpion_tread_part(
	struct model const *model,
	struct wt3d_model_geometry_part *part,
	long shader_tag_index,
	long *out_old_tris,
	long *out_new_tris)
{
	struct model_vertex_uncompressed *orig_verts = NULL;
	unsigned short *orig_tris = NULL;
	struct model_vertex_uncompressed *cur_verts = NULL;
	unsigned short *cur_tris = NULL;
	struct model_vertex_uncompressed *sub_verts = NULL;
	unsigned short *sub_tris = NULL;
	long *vert_weld = NULL;
	real_point3d *weld_pos = NULL;
	short *weld_node = NULL;
	struct wt3d_tread_pod *pods = NULL;
	struct wt3d_texture_maps maps;
	long pod_count = 0, valid_pods = 0;
	long orig_vcount, orig_tcount = 0, index_count;
	long cur_vcount = 0, cur_tcount = 0;
	long sub_vcount = 0, sub_tcount = 0, weld_count = 0;
	long step_k, i, t, pass;
	int scroll_hint;
	byte *locked_vb = NULL;
	byte *locked_ib = NULL;
	real winding_accum = 0.0f;
	real winding_sign = 1.0f;
	real min_pitch = FLT_MAX;
	real max_pod_scale = 0.0f;
	real cell_size;
	void *vb_mem = NULL;
	void *ib_mem = NULL;
	boolean vb_contiguous = FALSE;
	boolean ib_contiguous = FALSE;
	unsigned long vb_bytes = 0, ib_bytes = 0;
	struct vertex_buffer new_vb;
	struct triangle_buffer new_ib;
	char geo_name[64];
	boolean ok = FALSE;

	memset(&maps, 0, sizeof(maps));
	memset(&new_vb, 0, sizeof(new_vb));
	memset(&new_ib, 0, sizeof(new_ib));

	if (g_backup_count >= WT3D_MAX_BACKUPS)
		return FALSE;

	orig_vcount = part->vertex_buffer.count;
	if (orig_vcount <= 0 || orig_vcount > WT3D_MAX_ORIG_VERTICES)
		return FALSE;

	if (part->triangle_buffer.type == _triangle_buffer_type_precompiled_strip)
		index_count = part->triangle_buffer.count + 2;
	else if (part->triangle_buffer.type == _triangle_buffer_type_triangles)
		index_count = part->triangle_buffer.count * 3;
	else
		return FALSE;

	if (index_count < 3)
		return FALSE;

	/* 1. Lock original buffers and uncompress vertices + decode triangle list */
	IDirect3DVertexBuffer8_Lock((IDirect3DVertexBuffer8 *)part->vertex_buffer.hardware_format,
		0, 0, &locked_vb, D3DLOCK_READONLY);
	IDirect3DIndexBuffer8_Lock((IDirect3DIndexBuffer8 *)part->triangle_buffer.hardware_format,
		0, 0, &locked_ib, D3DLOCK_READONLY);
	if (!locked_vb || !locked_ib)
	{
		if (locked_vb)
			IDirect3DVertexBuffer8_Unlock((IDirect3DVertexBuffer8 *)part->vertex_buffer.hardware_format);
		if (locked_ib)
			IDirect3DIndexBuffer8_Unlock((IDirect3DIndexBuffer8 *)part->triangle_buffer.hardware_format);
		return FALSE;
	}

	orig_verts = (struct model_vertex_uncompressed *)malloc((size_t)orig_vcount * sizeof(*orig_verts));
	orig_tris = (unsigned short *)malloc((size_t)index_count * 3 * sizeof(unsigned short));
	pods = (struct wt3d_tread_pod *)malloc((size_t)WT3D_MAX_TREAD_PODS * sizeof(*pods));
	if (!orig_verts || !orig_tris || !pods)
	{
		IDirect3DVertexBuffer8_Unlock((IDirect3DVertexBuffer8 *)part->vertex_buffer.hardware_format);
		IDirect3DIndexBuffer8_Unlock((IDirect3DIndexBuffer8 *)part->triangle_buffer.hardware_format);
		goto cleanup;
	}

	{
		struct model_vertex_compressed const *src = (struct model_vertex_compressed const *)locked_vb;

		for (i = 0; i < orig_vcount; i++)
		{
			struct model_vertex_uncompressed *dst = &orig_verts[i];

			dst->position = src[i].position;
			if (!is_finite_real(dst->position.x) || !is_finite_real(dst->position.y) || !is_finite_real(dst->position.z))
			{
				dst->position.x = 0.0f;
				dst->position.y = 0.0f;
				dst->position.z = 0.0f;
			}
			dst->normal = uncompress_int32_to_real_vector3d(src[i].normal);
			dst->binormal = uncompress_int32_to_real_vector3d(src[i].binormal);
			dst->tangent = uncompress_int32_to_real_vector3d(src[i].tangent);
			vec3_ensure_unit(&dst->normal, 0.0f, 0.0f, 1.0f);
			vec3_ensure_unit(&dst->tangent, 1.0f, 0.0f, 0.0f);
			vec3_ensure_unit(&dst->binormal, 0.0f, 1.0f, 0.0f);

			dst->texcoord.x = ((real)src[i].texcoord.x * 2.0f + 1.0f) * (1.0f / 65535.0f);
			dst->texcoord.y = ((real)src[i].texcoord.y * 2.0f + 1.0f) * (1.0f / 65535.0f);
			dst->nodes[0] = (short)(src[i].nodes[0] / 3);
			dst->nodes[1] = (short)(src[i].nodes[1] / 3);
			dst->node_weights[0] = clamp01((real)src[i].node_weight * (1.0f / 32767.0f));
			dst->node_weights[1] = 1.0f - dst->node_weights[0];
		}
	}

	{
		unsigned short const *indices = (unsigned short const *)locked_ib;
		long step = (part->triangle_buffer.type == _triangle_buffer_type_precompiled_strip) ? 1 : 3;

		for (i = 0; i + 2 < index_count; i += step)
		{
			unsigned short a = indices[i];
			unsigned short b = indices[i + 1];
			unsigned short c = indices[i + 2];

			if (a == b || b == c || a == c ||
				a >= (unsigned short)orig_vcount ||
				b >= (unsigned short)orig_vcount ||
				c >= (unsigned short)orig_vcount)
			{
				continue;
			}
			if (part->triangle_buffer.type == _triangle_buffer_type_precompiled_strip && (i & 1))
			{
				unsigned short swap = b;

				b = c;
				c = swap;
			}
			orig_tris[orig_tcount * 3 + 0] = a;
			orig_tris[orig_tcount * 3 + 1] = b;
			orig_tris[orig_tcount * 3 + 2] = c;
			orig_tcount++;
		}
	}

	IDirect3DVertexBuffer8_Unlock((IDirect3DVertexBuffer8 *)part->vertex_buffer.hardware_format);
	IDirect3DIndexBuffer8_Unlock((IDirect3DIndexBuffer8 *)part->triangle_buffer.hardware_format);

	if (orig_tcount <= 0)
		goto cleanup;

	/* Self-calibrate triangle winding sign against original vertex normals */
	for (t = 0; t < orig_tcount; t++)
	{
		unsigned short ia = orig_tris[t * 3 + 0];
		unsigned short ib = orig_tris[t * 3 + 1];
		unsigned short ic = orig_tris[t * 3 + 2];
		real_vector3d e1, e2, fn, avg_n;

		e1.i = orig_verts[ib].position.x - orig_verts[ia].position.x;
		e1.j = orig_verts[ib].position.y - orig_verts[ia].position.y;
		e1.k = orig_verts[ib].position.z - orig_verts[ia].position.z;
		e2.i = orig_verts[ic].position.x - orig_verts[ia].position.x;
		e2.j = orig_verts[ic].position.y - orig_verts[ia].position.y;
		e2.k = orig_verts[ic].position.z - orig_verts[ia].position.z;
		vec3_cross(&e1, &e2, &fn);
		avg_n.i = orig_verts[ia].normal.i + orig_verts[ib].normal.i + orig_verts[ic].normal.i;
		avg_n.j = orig_verts[ia].normal.j + orig_verts[ib].normal.j + orig_verts[ic].normal.j;
		avg_n.k = orig_verts[ia].normal.k + orig_verts[ib].normal.k + orig_verts[ic].normal.k;
		winding_accum += vec3_dot(&fn, &avg_n);
	}
	winding_sign = (winding_accum < 0.0f) ? -1.0f : 1.0f;

	/* 2. Decode tread texture & inspect scroll animation for cleat-pitch alignment */
	tire_maps_load(&maps, model, shader_tag_index);
	scroll_hint = scorpion_shader_scroll_hint(shader_tag_index);

	/* 3. Analyze Scorpion track pods (1 per track assembly) */
	pod_count = analyze_scorpion_pods(orig_verts, orig_vcount, orig_tris, orig_tcount,
		winding_sign, &maps, scroll_hint, pods, WT3D_MAX_TREAD_PODS);
	for (i = 0; i < pod_count; i++)
	{
		if (pods[i].valid)
		{
			real pitch = pods[i].perimeter / (real)pods[i].cleat_count;

			valid_pods++;
			if (pitch < min_pitch)
				min_pitch = pitch;
			if (pods[i].u_half > max_pod_scale)
				max_pod_scale = pods[i].u_half;
		}
	}
	if (valid_pods <= 0 || min_pitch >= FLT_MAX || max_pod_scale <= 0.0f)
		goto cleanup;

	/* 4. Watertight long-edge refinement so flat top/bottom runs & track widths
	   have uniform resolution before K=3/K=4 barycentric subdivision */
	cur_verts = orig_verts;
	cur_vcount = orig_vcount;
	cur_tris = orig_tris;
	cur_tcount = orig_tcount;
	orig_verts = NULL;
	orig_tris = NULL;

	for (pass = 0; pass < WT3D_SCORPION_MAX_REFINE_PASSES; pass++)
	{
		struct model_vertex_uncompressed *next_verts = NULL;
		unsigned short *next_tris = NULL;
		long next_vcount = 0, next_tcount = 0;
		real max_edge_len = 1.0f * min_pitch;

		if (!refine_long_edges_pass(cur_verts, cur_vcount, cur_tris, cur_tcount, max_edge_len,
			&next_verts, &next_vcount, &next_tris, &next_tcount))
		{
			break;
		}
		safe_free(cur_verts);
		safe_free(cur_tris);
		cur_verts = next_verts;
		cur_vcount = next_vcount;
		cur_tris = next_tris;
		cur_tcount = next_tcount;
	}

	/* 5. Watertight K-uniform subdivision (K=4, fallback K=3 to stay inside 24k tris / 60k verts) */
	step_k = (cur_tcount > 1450) ? 3 : 4;
	while (step_k > 2 && cur_tcount * step_k * step_k > WT3D_MAX_SUBDIV_TRIANGLES)
		step_k--;
	if (cur_tcount * step_k * step_k > WT3D_MAX_SUBDIV_TRIANGLES)
		step_k = 1;

	if (!subdivide_mesh(cur_verts, cur_vcount, cur_tris, cur_tcount, step_k,
		&sub_verts, &sub_vcount, &sub_tris, &sub_tcount))
	{
		goto cleanup;
	}
	if (sub_vcount <= 0 || sub_vcount >= UNSIGNED_SHORT_MAX || sub_tcount <= 0)
		goto cleanup;

	/* 6. Weld coincident positions (watertight across UV seams & hard edges) */
	vert_weld = (long *)malloc((size_t)sub_vcount * sizeof(long));
	weld_pos = (real_point3d *)malloc((size_t)sub_vcount * sizeof(*weld_pos));
	weld_node = (short *)malloc((size_t)sub_vcount * sizeof(short));
	if (!vert_weld || !weld_pos || !weld_node)
		goto cleanup;

	cell_size = MAX(1e-4f, 0.0012f * max_pod_scale);
	weld_count = build_position_welds(sub_verts, sub_vcount, cell_size, vert_weld, weld_pos, weld_node);

	/* 7. Apply watertight 3D Scorpion tank track cleat displacement */
	displace_welded_scorpion_treads(sub_verts, sub_vcount, sub_tris, sub_tcount,
		vert_weld, weld_pos, weld_node, weld_count, winding_sign, pods, pod_count);

	/* 8. Recompute crease-aware smooth normals and re-orthogonalize TBN */
	recompute_normals_and_tangents(sub_verts, sub_vcount, sub_tris, sub_tcount,
		vert_weld, weld_count, winding_sign);

	/* 9. Compress vertices & allocate persistent backing geometry buffers */
	vb_bytes = (unsigned long)sub_vcount * (unsigned long)sizeof(struct model_vertex_compressed);
	ib_bytes = (unsigned long)sub_tcount * 3UL * (unsigned long)sizeof(unsigned short);
	vb_mem = geometry_mem_alloc(vb_bytes, &vb_contiguous);
	ib_mem = geometry_mem_alloc(ib_bytes, &ib_contiguous);
	if (!vb_mem || !ib_mem)
		goto cleanup;

	rasterizer_geometry_compress_vertices(
		_rasterizer_vertex_type_model_uncompressed,
		sub_vcount,
		vb_mem,
		(long)vb_bytes,
		sub_verts,
		sub_vcount * (long)sizeof(struct model_vertex_uncompressed));
	memcpy(ib_mem, sub_tris, (size_t)ib_bytes);

	snprintf(geo_name, sizeof(geo_name), "scorpion_treads_3d vb %ld", g_backup_count);
	d3d8_geometry_named(vb_mem, vb_bytes, geo_name);
	snprintf(geo_name, sizeof(geo_name), "scorpion_treads_3d ib %ld", g_backup_count);
	d3d8_geometry_named(ib_mem, ib_bytes, geo_name);

	if (!rasterizer_vertex_buffer_new(&new_vb, _rasterizer_vertex_type_model_compressed,
			sub_vcount, vb_mem, (long)vb_bytes) ||
		!rasterizer_triangle_buffer_new(&new_ib, _triangle_buffer_type_triangles,
			sub_tcount, ib_mem))
	{
		rasterizer_triangle_buffer_delete(&new_ib);
		rasterizer_vertex_buffer_delete(&new_vb);
		goto cleanup;
	}

	/* Record backup and swap part buffers */
	{
		struct wt3d_backup *b = &g_backups[g_backup_count++];

		b->part = part;
		b->orig_vertex_buffer = part->vertex_buffer;
		b->orig_triangle_buffer = part->triangle_buffer;
		b->vb_mem = vb_mem;
		b->vb_contiguous = vb_contiguous;
		b->ib_mem = ib_mem;
		b->ib_contiguous = ib_contiguous;

		part->vertex_buffer = new_vb;
		part->triangle_buffer = new_ib;
	}

	/* Ownership transferred to g_backups */
	vb_mem = NULL;
	ib_mem = NULL;
	*out_old_tris = orig_tcount;
	*out_new_tris = sub_tcount;
	ok = TRUE;

cleanup:
	tire_maps_free(&maps);
	if (vb_mem)
	{
		d3d8_geometry_unnamed(vb_mem);
		geometry_mem_free(vb_mem, vb_contiguous);
	}
	if (ib_mem)
	{
		d3d8_geometry_unnamed(ib_mem);
		geometry_mem_free(ib_mem, ib_contiguous);
	}
	safe_free(pods);
	safe_free(vert_weld);
	safe_free(weld_pos);
	safe_free(weld_node);
	safe_free(sub_verts);
	safe_free(sub_tris);
	safe_free(cur_verts);
	safe_free(cur_tris);
	safe_free(orig_verts);
	safe_free(orig_tris);
	return ok;
}

/* ---------- public code */

int warthog_tires_3d_part_modified(void const *part)
{
	return part_already_backed_up((struct wt3d_model_geometry_part const *)part) ? 1 : 0;
}

void warthog_tires_3d_tags_loaded(void)
{
	long tag_idx;
	long displaced_parts = 0;
	long total_old_tris = 0;
	long total_new_tris = 0;
	long scorpion_parts = 0;
	long scorpion_old_tris = 0;
	long scorpion_new_tris = 0;

	if (!global_d3d_device || !global_tag_instances || global_tag_count <= 0)
		return;

	for (tag_idx = 0; tag_idx < global_tag_count; tag_idx++)
	{
		struct cache_file_tag_instance const *inst = &global_tag_instances[tag_idx];
		struct model *model;
		int shader_kind[MAXIMUM_SHADERS_PER_MODEL];
		long shader_tags[MAXIMUM_SHADERS_PER_MODEL];
		boolean any_target_shader = FALSE;
		boolean is_scorpion_model = FALSE;
		long s_idx, r_idx;

		if (inst->group_tag != MODELS_GROUP_TAG || !inst->base_address)
			continue;
		model = (struct model *)inst->base_address;
		if (model->shaders.count <= 0 || model->shaders.count > MAXIMUM_SHADERS_PER_MODEL || !model->shaders.address ||
			model->geometries.count <= 0 || model->geometries.count > MAXIMUM_GEOMETRIES_PER_MODEL || !model->geometries.address ||
			model->regions.count <= 0 || model->regions.count > MAXIMUM_REGIONS_PER_MODEL || !model->regions.address)
		{
			continue;
		}

		is_scorpion_model = model_name_is_scorpion(inst->name);

		for (s_idx = 0; s_idx < model->shaders.count; s_idx++)
		{
			struct wt3d_model_shader_reference const *sref =
				TAG_BLOCK_GET_ELEMENT(&model->shaders, s_idx, struct wt3d_model_shader_reference);
			char const *sname = NULL;

			shader_kind[s_idx] = _wt3d_kind_none;
			shader_tags[s_idx] = NONE;
			if (!sref)
				continue;
			if (sref->shader.index != NONE && tag_index_is_group(sref->shader.index, SHADER_DEFINITION_TAG))
			{
				sname = tag_get_name(sref->shader.index);
				shader_tags[s_idx] = sref->shader.index;
			}
			else if (sref->shader.name)
			{
				sname = sref->shader.name;
			}
			if (sname && shader_name_is_warthog_tire(sname))
			{
				shader_kind[s_idx] = _wt3d_kind_warthog_tire;
				any_target_shader = TRUE;
			}
			else if (sname && shader_name_is_scorpion_tread(sname, is_scorpion_model))
			{
				shader_kind[s_idx] = _wt3d_kind_scorpion_tread;
				any_target_shader = TRUE;
			}
		}

		if (!any_target_shader)
			continue;

		/* Inspect high-detail geometries (super-high [4] and high [3]) */
		for (r_idx = 0; r_idx < model->regions.count; r_idx++)
		{
			struct model_region const *region = TAG_BLOCK_GET_ELEMENT(&model->regions, r_idx, struct model_region);
			long perm_idx;

			if (!region || region->permutations.count <= 0 || !region->permutations.address)
				continue;
			for (perm_idx = 0; perm_idx < region->permutations.count; perm_idx++)
			{
				struct model_region_permutation const *perm =
					TAG_BLOCK_GET_ELEMENT(&region->permutations, perm_idx, struct model_region_permutation);
				long lod_slot;

				if (!perm)
					continue;
				for (lod_slot = 4; lod_slot >= 3; lod_slot--)
				{
					short geom_idx = perm->geometry_indices[lod_slot];
					struct wt3d_model_geometry *geom;
					long part_idx;

					if (!VALID_INDEX(geom_idx, model->geometries.count))
						continue;
					geom = TAG_BLOCK_GET_ELEMENT(&model->geometries, geom_idx, struct wt3d_model_geometry);
					if (!geom || geom->parts.count <= 0 || geom->parts.count > MAXIMUM_PARTS_PER_MODEL_GEOMETRY ||
						!geom->parts.address)
					{
						continue;
					}
					for (part_idx = 0; part_idx < geom->parts.count; part_idx++)
					{
						struct wt3d_model_geometry_part *part =
							TAG_BLOCK_GET_ELEMENT(&geom->parts, part_idx, struct wt3d_model_geometry_part);
						long old_tris = 0, new_tris = 0;
						int kind;

						if (!part || !VALID_INDEX(part->shader_index, model->shaders.count))
							continue;
						kind = shader_kind[part->shader_index];
						if (kind == _wt3d_kind_none)
							continue;
						if (part_already_backed_up(part))
							continue;
						if (TEST_FLAG(part->flags, _wt3d_part_stripped_bit) ||
							TEST_FLAG(part->flags, _wt3d_part_local_nodes_bit))
						{
							continue;
						}
						if (part->vertex_buffer.type != _rasterizer_vertex_type_model_compressed ||
							!part->vertex_buffer.hardware_format ||
							part->vertex_buffer.count <= 0 ||
							part->vertex_buffer.count > WT3D_MAX_ORIG_VERTICES)
						{
							continue;
						}
						if (!part->triangle_buffer.hardware_format ||
							part->triangle_buffer.count <= 0 ||
							(part->triangle_buffer.type != _triangle_buffer_type_triangles &&
							 part->triangle_buffer.type != _triangle_buffer_type_precompiled_strip))
						{
							continue;
						}

						if (kind == _wt3d_kind_warthog_tire)
						{
							if (process_tire_part(model, part, shader_tags[part->shader_index], &old_tris, &new_tris))
							{
								displaced_parts++;
								total_old_tris += old_tris;
								total_new_tris += new_tris;
							}
						}
						else if (kind == _wt3d_kind_scorpion_tread)
						{
							if (process_scorpion_tread_part(model, part, shader_tags[part->shader_index], &old_tris, &new_tris))
							{
								scorpion_parts++;
								scorpion_old_tris += old_tris;
								scorpion_new_tris += new_tris;
							}
						}
					}
				}
			}
		}
	}

	if (displaced_parts > 0)
	{
		platform_log("warthog_tires_3d: displaced %ld wheel parts (%ld -> %ld tris)",
			displaced_parts, total_old_tris, total_new_tris);
	}
	if (scorpion_parts > 0)
	{
		platform_log("warthog_tires_3d: displaced %ld scorpion tread parts (%ld -> %ld tris)",
			scorpion_parts, scorpion_old_tris, scorpion_new_tris);
	}

	model_tessellate_tags_loaded();
}

void warthog_tires_3d_tags_unloaded(void)
{
	long i;

	model_tessellate_tags_unloaded();

	for (i = g_backup_count - 1; i >= 0; i--)
	{
		struct wt3d_backup *b = &g_backups[i];

		if (b->part)
		{
			rasterizer_triangle_buffer_delete(&b->part->triangle_buffer);
			rasterizer_vertex_buffer_delete(&b->part->vertex_buffer);
			b->part->vertex_buffer = b->orig_vertex_buffer;
			b->part->triangle_buffer = b->orig_triangle_buffer;
		}
		if (b->vb_mem)
		{
			d3d8_geometry_unnamed(b->vb_mem);
			geometry_mem_free(b->vb_mem, b->vb_contiguous);
		}
		if (b->ib_mem)
		{
			d3d8_geometry_unnamed(b->ib_mem);
			geometry_mem_free(b->ib_mem, b->ib_contiguous);
		}
	}
	g_backup_count = 0;
}
