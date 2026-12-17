/*
XGPU_VULKAN_SURFACE_SYNTH.C

Track 4 — Unified GPU PBR Surface Derivation Layer:
- Data-driven recipe table keyed on Halo shader tag paths.
- Generic mesh dihedral convex/cavity edge-mask extractor operating directly on
  live guest vertex & index buffers (mirror or host memory) on cache miss.
- GPU two-MRT mipmapped texture baker & LRU cache using native engine APIs
  (xgpu_vulkan_draw, xgpu_vulkan_set_extra_targets, xgpu_vulkan_image_make_levels).
*/

#include "xgpu_vulkan_surface_synth.h"
#include "xgpu_vulkan_rt.h"
#include "xgpu_vulkan_lt.h"
#include "xgpu_spirv.h"
#include "host.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define SURFACE_SYNTH_CACHE_SIZE 64
#define SURFACE_SYNTH_UNIFORMS_SIZE ((uint32_t)sizeof(struct xgpu_spirv_uniforms))
#define SURFACE_EDGE_MASK_SIZE 512u
#define SURFACE_EDGE_MAX_TRIS 32768u

struct surface_recipe_desc
{
	const char *material_name;
	uint32_t recipe_id;
	uint32_t bake_width;
	uint32_t bake_height;
	uint32_t expected_src_w; /* 0 = any <= max_src_dim */
	uint32_t expected_src_h;
	uint32_t max_src_dim;    /* protects custom high-res mod packs when expected == 0 */
	int needs_edge_mask;
};

/* Data-driven recipe table (matched case-insensitively across '/' and '\\'). */
static const struct surface_recipe_desc surface_recipes[] = {
	{
		"characters/cyborg/fp/shaders/armor hands",
		XGPU_SURFACE_SYNTH_CYBORG_ARMOR_HANDS,
		2048u, 2048u, 512u, 512u, 512u, 0
	},
	{
		"characters/cyborg/fp/shaders/cyborg hands",
		XGPU_SURFACE_SYNTH_CYBORG_ARMOR_HANDS,
		2048u, 2048u, 512u, 512u, 512u, 0
	},
	{
		"characters/cyborg/fp/shaders/rubber hands",
		XGPU_SURFACE_SYNTH_CYBORG_RUBBER_HANDS,
		2048u, 2048u, 512u, 512u, 512u, 0
	},
	{
		"weapons/assault rifle/fp/shaders/gun",
		XGPU_SURFACE_SYNTH_AR_GUN,
		2048u, 2048u, 512u, 512u, 512u, 1
	},
	{
		"weapons/assault rifle/fp/shaders/grip",
		XGPU_SURFACE_SYNTH_AR_GRIP,
		2048u, 2048u, 512u, 512u, 512u, 1
	},
	{
		"weapons/assault rifle/fp/shaders/display",
		XGPU_SURFACE_SYNTH_AR_DISPLAY,
		1024u, 1024u, 0u, 0u, 512u, 0
	},
	/* M6D Pistol (UNSC) */
	{
		"weapons/pistol/fp/shaders/silver",
		XGPU_SURFACE_SYNTH_PISTOL_SILVER,
		2048u, 2048u, 512u, 512u, 512u, 1
	},
	{
		"weapons/pistol/fp/shaders/black",
		XGPU_SURFACE_SYNTH_PISTOL_BLACK,
		2048u, 2048u, 512u, 512u, 512u, 1
	},
	/* M90 Shotgun (UNSC) */
	{
		"weapons/shotgun/shaders/shotgun gun",
		XGPU_SURFACE_SYNTH_SHOTGUN_GUN,
		2048u, 2048u, 512u, 512u, 512u, 1
	},
	{
		"weapons/shotgun/shaders/shotgun shell",
		XGPU_SURFACE_SYNTH_SHOTGUN_SHELL,
		1024u, 512u, 0u, 0u, 512u, 0
	},
	/* S2 AM Sniper Rifle (UNSC) */
	{
		"weapons/sniper rifle/shaders/sniper rifle metal",
		XGPU_SURFACE_SYNTH_SNIPER_METAL,
		2048u, 2048u, 512u, 512u, 512u, 1
	},
	{
		"weapons/sniper rifle/shaders/sniper rifle grip",
		XGPU_SURFACE_SYNTH_SNIPER_GRIP,
		2048u, 2048u, 512u, 512u, 512u, 1
	},
	/* M19 Rocket Launcher (UNSC) */
	{
		"weapons/rocket launcher/shaders/rocket launcher tubes",
		XGPU_SURFACE_SYNTH_ROCKET_TUBES,
		2048u, 2048u, 512u, 512u, 512u, 1
	},
	{
		"weapons/rocket launcher/shaders/rocket launcher body",
		XGPU_SURFACE_SYNTH_ROCKET_BODY,
		2048u, 2048u, 512u, 512u, 512u, 1
	},
	{
		"weapons/rocket launcher/shaders/rocket launcher grip",
		XGPU_SURFACE_SYNTH_ROCKET_GRIP,
		2048u, 2048u, 512u, 512u, 512u, 1
	},
	/* Covenant Plasma Rifle */
	{
		"weapons/plasma rifle/fp/shaders/gun",
		XGPU_SURFACE_SYNTH_COVENANT_CARAPACE,
		2048u, 2048u, 512u, 512u, 512u, 1
	},
	{
		"weapons/plasma rifle/fp/shaders/dull",
		XGPU_SURFACE_SYNTH_COVENANT_ALLOY,
		2048u, 2048u, 512u, 512u, 512u, 1
	},
	{
		"weapons/plasma rifle/fp/shaders/amber",
		XGPU_SURFACE_SYNTH_COVENANT_ALLOY,
		2048u, 2048u, 512u, 512u, 512u, 1
	},
	{
		"weapons/plasma rifle/fp/shaders/luminous",
		XGPU_SURFACE_SYNTH_COVENANT_LUMINOUS,
		1024u, 1024u, 512u, 512u, 512u, 0
	},
	/* Covenant Plasma Pistol */
	{
		"weapons/plasma pistol/shaders/pp shiney",
		XGPU_SURFACE_SYNTH_COVENANT_CARAPACE,
		2048u, 2048u, 512u, 512u, 512u, 1
	},
	{
		"weapons/plasma pistol/shaders/pp dull",
		XGPU_SURFACE_SYNTH_COVENANT_ALLOY,
		2048u, 2048u, 512u, 512u, 512u, 1
	},
	{
		"weapons/plasma pistol/shaders/pp luminous",
		XGPU_SURFACE_SYNTH_COVENANT_LUMINOUS,
		1024u, 1024u, 512u, 512u, 512u, 0
	},
	/* Covenant Needler */
	{
		"weapons/needler/shaders/needler gun",
		XGPU_SURFACE_SYNTH_COVENANT_CARAPACE,
		2048u, 2048u, 512u, 512u, 512u, 1
	},
	{
		"weapons/needler/shaders/needler dull",
		XGPU_SURFACE_SYNTH_COVENANT_ALLOY,
		2048u, 2048u, 512u, 512u, 512u, 1
	},
};

struct surface_cache_entry
{
	uint32_t recipe_id;
	const struct xgpu_vulkan_image *src0;
	const struct xgpu_vulkan_image *src2;
	uint32_t src_w, src_h;
	struct xgpu_vulkan_image *normal_map;
	struct xgpu_vulkan_image *orm_map;
	uint64_t used_frame;
};

static struct
{
	int enabled_checked;
	int enabled;
	int failed;
	unsigned generation;
	unsigned reloads;
	uint64_t frame;
	VkShaderModule vertex_shader;
	VkShaderModule fragment_shader;
	VkSampler sampler;
	VkSampler mask_sampler;
	struct surface_cache_entry cache[SURFACE_SYNTH_CACHE_SIZE];
} synth;

static int surface_synth_enabled(void)
{
	if (!synth.enabled_checked)
	{
		const char *env = getenv("HALO_SURFACE_SYNTH");

		synth.enabled_checked = 1;
		synth.enabled = (!env || env[0] == '\0' || strcmp(env, "0") != 0) ? 1 : 0;
	}
	return synth.enabled;
}

static uint32_t mip_count(uint32_t width, uint32_t height)
{
	uint32_t dim = width > height ? width : height;
	uint32_t levels = 1u;

	while (dim > 1u)
	{
		dim >>= 1u;
		levels++;
	}
	return levels;
}

static int path_equal_folded(const char *a, const char *b)
{
	while (*a && *b)
	{
		unsigned char ca = (unsigned char)*a++;
		unsigned char cb = (unsigned char)*b++;

		if (ca == '\\')
			ca = '/';
		else if (ca >= 'A' && ca <= 'Z')
			ca = (unsigned char)(ca - 'A' + 'a');
		if (cb == '\\')
			cb = '/';
		else if (cb >= 'A' && cb <= 'Z')
			cb = (unsigned char)(cb - 'A' + 'a');
		if (ca != cb)
			return 0;
	}
	return *a == '\0' && *b == '\0';
}

static const struct surface_recipe_desc *recipe_find(const char *material_name)
{
	size_t i;

	if (!material_name || !material_name[0])
		return NULL;
	for (i = 0; i < sizeof(surface_recipes) / sizeof(surface_recipes[0]); i++)
	{
		if (path_equal_folded(material_name, surface_recipes[i].material_name))
			return &surface_recipes[i];
	}
	return NULL;
}

void xgpu_vulkan_surface_synth_reset(void)
{
	int i;

	for (i = 0; i < SURFACE_SYNTH_CACHE_SIZE; i++)
	{
		if (synth.cache[i].normal_map)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.cache[i].normal_map);
			xgpu_vulkan_image_destroy(synth.cache[i].normal_map);
			synth.cache[i].normal_map = NULL;
		}
		if (synth.cache[i].orm_map)
		{
			xgpu_vulkan_rt_unregister_host_image(synth.cache[i].orm_map);
			xgpu_vulkan_image_destroy(synth.cache[i].orm_map);
			synth.cache[i].orm_map = NULL;
		}
		synth.cache[i].recipe_id = 0;
		synth.cache[i].src0 = NULL;
		synth.cache[i].src2 = NULL;
		synth.cache[i].src_w = 0;
		synth.cache[i].src_h = 0;
		synth.cache[i].used_frame = 0;
	}
	synth.vertex_shader = VK_NULL_HANDLE;
	synth.fragment_shader = VK_NULL_HANDLE;
	synth.sampler = VK_NULL_HANDLE;
	synth.mask_sampler = VK_NULL_HANDLE;
	synth.failed = 0;
}

void xgpu_vulkan_surface_synth_frame(uint64_t frame)
{
	synth.frame = frame;
}

static int surface_synth_ready(void)
{
	unsigned gen = xgpu_vulkan_lt_kernels_generation();
	unsigned reloads = xgpu_vulkan_lt_shaders_reloads();

	if ((synth.vertex_shader || synth.fragment_shader) &&
		(synth.generation != gen || synth.reloads != reloads))
	{
		xgpu_vulkan_surface_synth_reset();
	}
	if (synth.failed)
		return 0;
	if (!synth.fragment_shader)
	{
		synth.vertex_shader = xgpu_vulkan_lt_kernel("e1.vert");
		synth.fragment_shader = xgpu_vulkan_lt_kernel("surface_bake.frag");
		synth.generation = gen;
		synth.reloads = reloads;
		if (!synth.vertex_shader || !synth.fragment_shader)
		{
			synth.failed = 1;
			return 0;
		}
	}
	if (!synth.sampler)
	{
		struct xgpu_vulkan_sampler_description sdesc;

		memset(&sdesc, 0, sizeof(sdesc));
		sdesc.minify = XGPU_VULKAN_FILTER_LINEAR;
		sdesc.magnify = XGPU_VULKAN_FILTER_LINEAR;
		sdesc.mip = XGPU_VULKAN_MIP_LINEAR;
		sdesc.address[0] = XGPU_VULKAN_ADDRESS_WRAP;
		sdesc.address[1] = XGPU_VULKAN_ADDRESS_WRAP;
		sdesc.address[2] = XGPU_VULKAN_ADDRESS_WRAP;
		sdesc.anisotropy = 8;
		synth.sampler = xgpu_vulkan_sampler(&sdesc);
		sdesc.mip = XGPU_VULKAN_MIP_NONE;
		sdesc.anisotropy = 1;
		synth.mask_sampler = xgpu_vulkan_sampler(&sdesc);
		if (!synth.sampler || !synth.mask_sampler)
		{
			synth.failed = 1;
			return 0;
		}
	}
	return 1;
}

/* ---------- Generic Mesh Dihedral Convex/Cavity Edge-Mask Extractor ---------- */

struct edge_pos_q
{
	int32_t x, y, z;
};

struct edge_key
{
	struct edge_pos_q a, b;
};

struct edge_link
{
	float pa[3], pb[3], pc[3];
	float uva[2], uvb[2];
	float fn[3];
};

struct edge_slot
{
	uint8_t count;
	struct edge_key key;
	struct edge_link links[2];
};

static int pos_q_cmp(struct edge_pos_q p, struct edge_pos_q q)
{
	if (p.x != q.x) return p.x < q.x ? -1 : 1;
	if (p.y != q.y) return p.y < q.y ? -1 : 1;
	if (p.z != q.z) return p.z < q.z ? -1 : 1;
	return 0;
}

static struct edge_pos_q quantize_pos(const float p[3])
{
	struct edge_pos_q q;

	q.x = (int32_t)floorf(p[0] * 10000.0f + 0.5f);
	q.y = (int32_t)floorf(p[1] * 10000.0f + 0.5f);
	q.z = (int32_t)floorf(p[2] * 10000.0f + 0.5f);
	return q;
}

static uint32_t edge_key_hash(const struct edge_key *k)
{
	uint32_t h = 2166136261u;
	const uint32_t vals[6] = {
		(uint32_t)k->a.x, (uint32_t)k->a.y, (uint32_t)k->a.z,
		(uint32_t)k->b.x, (uint32_t)k->b.y, (uint32_t)k->b.z
	};
	int i;

	for (i = 0; i < 6; i++)
	{
		h ^= vals[i];
		h *= 16777619u;
	}
	h ^= h >> 16;
	return h;
}

static int edge_key_eq(const struct edge_key *x, const struct edge_key *y)
{
	return memcmp(x, y, sizeof(*x)) == 0;
}

static float smoothstep_f(float a, float b, float x)
{
	float t;

	if (fabsf(b - a) < 1.0e-8f)
		return x >= b ? 1.0f : 0.0f;
	t = (x - a) / (b - a);
	if (t < 0.0f) t = 0.0f;
	if (t > 1.0f) t = 1.0f;
	return t * t * (3.0f - 2.0f * t);
}

static int read_vertex_pos_uv(const struct xgpu_surface_synth_mesh *mesh,
	const unsigned char *vbase, uint32_t vlimit, int32_t raw_idx,
	float out_pos[3], float out_uv[2])
{
	int32_t v = raw_idx + mesh->vertex_offset;
	uint64_t byte_off;
	const unsigned char *vp;
	float raw_uv[2] = { 0.0f, 0.0f };

	if (v < 0)
		return 0;
	byte_off = (uint64_t)mesh->vertex_offset_bytes + (uint64_t)(uint32_t)v * (uint64_t)mesh->vertex_stride;
	if (byte_off + mesh->vertex_stride > (uint64_t)vlimit)
		return 0;
	vp = vbase + byte_off;

	if (mesh->pos_format == VK_FORMAT_R32G32B32_SFLOAT ||
		mesh->pos_format == VK_FORMAT_R32G32B32A32_SFLOAT)
	{
		if (mesh->pos_offset + 12u > mesh->vertex_stride)
			return 0;
		memcpy(out_pos, vp + mesh->pos_offset, 12);
	}
	else
	{
		return 0;
	}

	if (mesh->uv_format == VK_FORMAT_R32G32_SFLOAT ||
		mesh->uv_format == VK_FORMAT_R32G32B32_SFLOAT ||
		mesh->uv_format == VK_FORMAT_R32G32B32A32_SFLOAT)
	{
		if (mesh->uv_offset + 8u > mesh->vertex_stride)
			return 0;
		memcpy(raw_uv, vp + mesh->uv_offset, 8);
	}
	else if (mesh->uv_format == VK_FORMAT_R16G16_SNORM ||
		mesh->uv_format == VK_FORMAT_R16G16B16A16_SNORM)
	{
		int16_t s[2];

		if (mesh->uv_offset + 4u > mesh->vertex_stride)
			return 0;
		memcpy(s, vp + mesh->uv_offset, 4);
		raw_uv[0] = (float)s[0] / 32767.0f;
		raw_uv[1] = (float)s[1] / 32767.0f;
	}
	else if (mesh->uv_format == VK_FORMAT_R16G16_SINT ||
		mesh->uv_format == VK_FORMAT_R16G16_SSCALED)
	{
		int16_t s[2];

		if (mesh->uv_offset + 4u > mesh->vertex_stride)
			return 0;
		memcpy(s, vp + mesh->uv_offset, 4);
		raw_uv[0] = (float)s[0];
		raw_uv[1] = (float)s[1];
	}
	else
	{
		return 0;
	}

	if (fabsf(mesh->uv_u[0]) + fabsf(mesh->uv_u[1]) > 1.0e-6f &&
		fabsf(mesh->uv_v[0]) + fabsf(mesh->uv_v[1]) > 1.0e-6f)
	{
		out_uv[0] = raw_uv[0] * mesh->uv_u[0] + raw_uv[1] * mesh->uv_u[1] + mesh->uv_u[3];
		out_uv[1] = raw_uv[0] * mesh->uv_v[0] + raw_uv[1] * mesh->uv_v[1] + mesh->uv_v[3];
	}
	else
	{
		out_uv[0] = raw_uv[0];
		out_uv[1] = raw_uv[1];
	}
	return 1;
}

static void rasterize_edge_segment(float *mask_rg, uint32_t size, int channel,
	const float uva[2], const float uvb[2], float weight, float radius_512)
{
	float scale = (float)size;
	float sx = uva[0] * scale, sy = uva[1] * scale;
	float ex = uvb[0] * scale, ey = uvb[1] * scale;
	float dx = ex - sx, dy = ey - sy;
	float len2 = dx * dx + dy * dy;
	float rad = radius_512 * (scale / 512.0f);
	float pad = rad + 1.0f;
	int x0, y0, x1, y1, ix, iy;

	/* Skip degenerate micro-edges and wild UV wrap jumps */
	if (len2 < 0.36f * (scale / 512.0f) * (scale / 512.0f) || len2 > scale * scale * 0.65f)
		return;
	x0 = (int)floorf((sx < ex ? sx : ex) - pad);
	x1 = (int)ceilf((sx > ex ? sx : ex) + pad);
	y0 = (int)floorf((sy < ey ? sy : ey) - pad);
	y1 = (int)ceilf((sy > ey ? sy : ey) + pad);
	if (x1 - x0 > (int)size) x1 = x0 + (int)size;
	if (y1 - y0 > (int)size) y1 = y0 + (int)size;

	for (iy = y0; iy <= y1; iy++)
	{
		int wy = iy & ((int)size - 1);
		float py = (float)iy + 0.5f;

		for (ix = x0; ix <= x1; ix++)
		{
			int wx = ix & ((int)size - 1);
			float px = (float)ix + 0.5f;
			float ux = px - sx, uy = py - sy;
			float t = (ux * dx + uy * dy) / len2;
			float rx, ry, dist, val;
			size_t idx;

			if (t < 0.0f) t = 0.0f;
			if (t > 1.0f) t = 1.0f;
			rx = ux - t * dx;
			ry = uy - t * dy;
			dist = sqrtf(rx * rx + ry * ry);
			if (dist >= rad)
				continue;
			val = weight * smoothstep_f(rad, 0.0f, dist);
			idx = ((size_t)wy * (size_t)size + (size_t)wx) * 2u + (size_t)channel;
			if (val > mask_rg[idx])
				mask_rg[idx] = val;
		}
	}
}

/* Build a temporary 512x512 RGBA8 image storing R=convex dihedral edge mask,
 * G=concave cavity edge mask, extracted generically from the draw's 3D mesh. */
static struct xgpu_vulkan_image *surface_synth_build_edge_mask(const struct xgpu_surface_synth_mesh *mesh)
{
	const unsigned char *vbase = NULL;
	const uint16_t *indices = NULL;
	uint32_t vlimit = 0u, max_tris, cap, mask, i, tcount = 0u, sharp_edges = 0u;
	struct edge_slot *table = NULL;
	float *mask_rg = NULL;
	uint8_t *rgba = NULL;
	struct xgpu_vulkan_image_description idesc;
	struct xgpu_vulkan_image *img = NULL;

	if (!mesh || !mesh->valid || mesh->index_count < 3u || !mesh->vertex_stride)
		return NULL;

	if (mesh->vertex_buffer)
	{
		vbase = (const unsigned char *)xgpu_vulkan_buffer_contents(mesh->vertex_buffer);
		vlimit = mesh->vertex_limit_bytes;
	}
	else if (mesh->vertex_data)
	{
		vbase = (const unsigned char *)mesh->vertex_data;
		vlimit = mesh->vertex_limit_bytes;
	}
	if (!vbase || !vlimit)
		return NULL;

	if (mesh->index_buffer)
	{
		const unsigned char *ibase = (const unsigned char *)xgpu_vulkan_buffer_contents(mesh->index_buffer);
		if (!ibase)
			return NULL;
		indices = (const uint16_t *)(ibase + mesh->index_offset_bytes);
	}
	else
	{
		indices = mesh->indices;
	}

	max_tris = (mesh->primitive == XGPU_SURFACE_SYNTH_PRIM_TRI_STRIP) ?
		(mesh->index_count >= 2u ? mesh->index_count - 2u : 0u) :
		(mesh->index_count / 3u);
	if (max_tris == 0u || max_tris > SURFACE_EDGE_MAX_TRIS)
		return NULL;

	cap = 256u;
	while (cap < max_tris * 6u)
		cap <<= 1u;
	mask = cap - 1u;
	table = (struct edge_slot *)calloc(cap, sizeof(*table));
	if (!table)
		return NULL;

	/* Walk triangles and insert each undirected 3D edge into the adjacency table */
	for (i = 0; i < max_tris; i++)
	{
		int32_t tri[3];
		float p[3][3], uv[3][2];
		float e1[3], e2[3], fn[3], fn_len;
		int j;

		if (mesh->primitive == XGPU_SURFACE_SYNTH_PRIM_TRI_STRIP)
		{
			uint16_t i0 = indices ? indices[i] : (uint16_t)i;
			uint16_t i1 = indices ? indices[i + 1u] : (uint16_t)(i + 1u);
			uint16_t i2 = indices ? indices[i + 2u] : (uint16_t)(i + 2u);
			if (i0 == 0xFFFFu || i1 == 0xFFFFu || i2 == 0xFFFFu || i0 == i1 || i1 == i2 || i0 == i2)
				continue;
			if (i & 1u)
			{
				tri[0] = (int32_t)i0;
				tri[1] = (int32_t)i2;
				tri[2] = (int32_t)i1;
			}
			else
			{
				tri[0] = (int32_t)i0;
				tri[1] = (int32_t)i1;
				tri[2] = (int32_t)i2;
			}
		}
		else
		{
			uint16_t i0 = indices ? indices[i * 3u] : (uint16_t)(i * 3u);
			uint16_t i1 = indices ? indices[i * 3u + 1u] : (uint16_t)(i * 3u + 1u);
			uint16_t i2 = indices ? indices[i * 3u + 2u] : (uint16_t)(i * 3u + 2u);
			if (i0 == i1 || i1 == i2 || i0 == i2)
				continue;
			tri[0] = (int32_t)i0;
			tri[1] = (int32_t)i1;
			tri[2] = (int32_t)i2;
		}

		if (!read_vertex_pos_uv(mesh, vbase, vlimit, tri[0], p[0], uv[0]) ||
			!read_vertex_pos_uv(mesh, vbase, vlimit, tri[1], p[1], uv[1]) ||
			!read_vertex_pos_uv(mesh, vbase, vlimit, tri[2], p[2], uv[2]))
			continue;

		/* Match Halo's CW winding: fn = normalize(cross(p2 - p0, p1 - p0)) */
		e1[0] = p[2][0] - p[0][0]; e1[1] = p[2][1] - p[0][1]; e1[2] = p[2][2] - p[0][2];
		e2[0] = p[1][0] - p[0][0]; e2[1] = p[1][1] - p[0][1]; e2[2] = p[1][2] - p[0][2];
		fn[0] = e1[1] * e2[2] - e1[2] * e2[1];
		fn[1] = e1[2] * e2[0] - e1[0] * e2[2];
		fn[2] = e1[0] * e2[1] - e1[1] * e2[0];
		fn_len = sqrtf(fn[0] * fn[0] + fn[1] * fn[1] + fn[2] * fn[2]);
		if (fn_len < 1.0e-10f)
			continue;
		fn[0] /= fn_len; fn[1] /= fn_len; fn[2] /= fn_len;
		tcount++;

		for (j = 0; j < 3; j++)
		{
			int ia = j, ib = (j + 1) % 3, ic = (j + 2) % 3;
			struct edge_pos_q qa = quantize_pos(p[ia]);
			struct edge_pos_q qb = quantize_pos(p[ib]);
			struct edge_key key;
			uint32_t h;

			if (pos_q_cmp(qa, qb) <= 0)
			{
				key.a = qa;
				key.b = qb;
			}
			else
			{
				key.a = qb;
				key.b = qa;
			}
			h = edge_key_hash(&key) & mask;
			for (;;)
			{
				struct edge_slot *s = &table[h];
				if (s->count == 0u)
				{
					s->key = key;
					s->count = 1u;
					memcpy(s->links[0].pa, p[ia], 12);
					memcpy(s->links[0].pb, p[ib], 12);
					memcpy(s->links[0].pc, p[ic], 12);
					memcpy(s->links[0].uva, uv[ia], 8);
					memcpy(s->links[0].uvb, uv[ib], 8);
					memcpy(s->links[0].fn, fn, 12);
					break;
				}
				if (edge_key_eq(&s->key, &key))
				{
					if (s->count == 1u)
					{
						memcpy(s->links[1].pa, p[ia], 12);
						memcpy(s->links[1].pb, p[ib], 12);
						memcpy(s->links[1].pc, p[ic], 12);
						memcpy(s->links[1].uva, uv[ia], 8);
						memcpy(s->links[1].uvb, uv[ib], 8);
						memcpy(s->links[1].fn, fn, 12);
					}
					if (s->count < 255u)
						s->count++;
					break;
				}
				h = (h + 1u) & mask;
			}
		}
	}

	if (tcount == 0u)
	{
		free(table);
		return NULL;
	}

	mask_rg = (float *)calloc((size_t)SURFACE_EDGE_MASK_SIZE * SURFACE_EDGE_MASK_SIZE * 2u, sizeof(float));
	rgba = (uint8_t *)malloc((size_t)SURFACE_EDGE_MASK_SIZE * SURFACE_EDGE_MASK_SIZE * 4u);
	if (!mask_rg || !rgba)
	{
		free(table);
		free(mask_rg);
		free(rgba);
		return NULL;
	}

	for (i = 0; i < cap; i++)
	{
		const struct edge_slot *s = &table[i];
		float ndot, angle;
		int side;

		if (s->count != 2u)
			continue;
		ndot = s->links[0].fn[0] * s->links[1].fn[0] +
			s->links[0].fn[1] * s->links[1].fn[1] +
			s->links[0].fn[2] * s->links[1].fn[2];
		angle = sqrtf(fmaxf(0.0f, (1.0f - ndot) * 0.5f));
		/* Threshold 0.13 captures both raw 90-deg creases AND Phase 3 multi-strip beveled fillets
		 * (~16..26 deg per strip) while keeping flat panels (angle ~ 0) completely clean. */
		if (angle < 0.13f)
			continue;
		sharp_edges++;

		for (side = 0; side < 2; side++)
		{
			const struct edge_link *cur = &s->links[side];
			const struct edge_link *other = &s->links[1 - side];
			float dc[3] = {
				cur->pc[0] - cur->pa[0],
				cur->pc[1] - cur->pa[1],
				cur->pc[2] - cur->pa[2]
			};
			/* mode 0 = convex sharp edge (wear), mode 1 = concave inner crease (cavity AO) */
			int mode = (dc[0] * other->fn[0] + dc[1] * other->fn[1] + dc[2] * other->fn[2]) > 0.0f ? 1 : 0;
			float radius = mode ? 1.7f : 1.15f;
			float w = smoothstep_f(0.11f, 0.32f, angle) * fmaxf(angle, 0.48f);

			rasterize_edge_segment(mask_rg, SURFACE_EDGE_MASK_SIZE, mode, cur->uva, cur->uvb, w, radius);
		}
	}
	free(table);

	for (i = 0; i < SURFACE_EDGE_MASK_SIZE * SURFACE_EDGE_MASK_SIZE; i++)
	{
		float r = mask_rg[i * 2u];
		float g = mask_rg[i * 2u + 1u];
		if (r > 1.0f) r = 1.0f;
		if (g > 1.0f) g = 1.0f;
		rgba[i * 4u + 0u] = (uint8_t)floorf(r * 255.0f + 0.5f);
		rgba[i * 4u + 1u] = (uint8_t)floorf(g * 255.0f + 0.5f);
		rgba[i * 4u + 2u] = 0u;
		rgba[i * 4u + 3u] = 255u;
	}
	free(mask_rg);

	memset(&idesc, 0, sizeof(idesc));
	idesc.type = XGPU_VULKAN_IMAGE_2D;
	idesc.format = XGPU_VULKAN_FORMAT_RGBA8;
	idesc.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COPIED;
	idesc.width = SURFACE_EDGE_MASK_SIZE;
	idesc.height = SURFACE_EDGE_MASK_SIZE;
	idesc.depth_or_layers = 1;
	idesc.levels = 1;
	img = xgpu_vulkan_image_create(&idesc);
	if (img)
	{
		uint32_t row = SURFACE_EDGE_MASK_SIZE * 4u;
		xgpu_vulkan_image_upload(img, 0, 0, 0, 0, 0,
			SURFACE_EDGE_MASK_SIZE, SURFACE_EDGE_MASK_SIZE, 1,
			rgba, row, row * SURFACE_EDGE_MASK_SIZE);
		host_logf(HOST_LOG_INFO, "vulkan: surface synth edge-mask extracted (%u tris, %u sharp edges)",
			tcount, sharp_edges);
	}
	free(rgba);
	return img;
}

int xgpu_vulkan_surface_synth_resolve(const char *material_name,
	const struct xgpu_vulkan_texture *stage0,
	const struct xgpu_vulkan_texture *stage1,
	const struct xgpu_vulkan_texture *stage2,
	const struct xgpu_surface_synth_mesh *mesh,
	void (*before_bake)(void),
	struct xgpu_surface_synth_result *out)
{
	const struct surface_recipe_desc *recipe;
	const struct xgpu_vulkan_image_description *src_desc;
	const struct xgpu_vulkan_image *src0, *src2;
	int i, slot = -1;
	uint64_t oldest = UINT64_MAX;
	struct xgpu_vulkan_image_description idesc;
	struct xgpu_vulkan_image *normal_img = NULL, *orm_img = NULL, *edge_mask_img = NULL;
	struct xgpu_vulkan_pipeline_description bpipe;
	struct xgpu_vulkan_draw bdraw;
	struct xgpu_vulkan_dynamic_state bdyn;
	struct xgpu_spirv_uniforms *bu;

	if (!out || !surface_synth_enabled() || !stage0 || !stage0->image)
		return 0;
	recipe = recipe_find(material_name);
	if (!recipe)
		return 0;
	src0 = stage0->image;
	src_desc = xgpu_vulkan_image_description(src0);
	if (!src_desc || src_desc->type != XGPU_VULKAN_IMAGE_2D)
		return 0;
	/* Verify source bitmap dimensions match retail UV layout (leave custom high-res mods untouched). */
	if (recipe->expected_src_w && recipe->expected_src_h)
	{
		if (src_desc->width != recipe->expected_src_w || src_desc->height != recipe->expected_src_h)
			return 0;
	}
	else if (recipe->max_src_dim &&
		(src_desc->width > recipe->max_src_dim || src_desc->height > recipe->max_src_dim))
	{
		return 0;
	}
	if (!surface_synth_ready())
		return 0;
	src2 = (stage2 && stage2->image) ? stage2->image : src0;

	/* Fast O(1) cache lookup */
	for (i = 0; i < SURFACE_SYNTH_CACHE_SIZE; i++)
	{
		struct surface_cache_entry *e = &synth.cache[i];

		if (e->normal_map && e->orm_map && e->recipe_id == recipe->recipe_id &&
			e->src0 == src0 && e->src2 == src2 &&
			e->src_w == src_desc->width && e->src_h == src_desc->height)
		{
			e->used_frame = synth.frame;
			out->normal_map = e->normal_map;
			out->orm_map = e->orm_map;
			out->sampler = synth.sampler;
			out->baked_now = 0;
			return 1;
		}
		if (!e->normal_map)
		{
			if (slot < 0 || synth.cache[slot].normal_map)
				slot = i;
		}
		else if ((slot < 0 || synth.cache[slot].normal_map) && e->used_frame < oldest)
		{
			oldest = e->used_frame;
			slot = i;
		}
	}
	if (slot < 0)
		return 0;

	/* Cache miss: allocate mipmapped RGBA16F HDR normal & RGBA8 ORM images and optional dihedral edge mask */
	memset(&idesc, 0, sizeof(idesc));
	idesc.type = XGPU_VULKAN_IMAGE_2D;
	idesc.format = XGPU_VULKAN_FORMAT_RGBA16F;
	idesc.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_TARGET;
	idesc.width = recipe->bake_width;
	idesc.height = recipe->bake_height;
	idesc.depth_or_layers = 1;
	idesc.levels = mip_count(recipe->bake_width, recipe->bake_height);
	normal_img = xgpu_vulkan_image_create(&idesc);
	idesc.format = XGPU_VULKAN_FORMAT_RGBA8;
	orm_img = normal_img ? xgpu_vulkan_image_create(&idesc) : NULL;
	if (!normal_img || !orm_img)
	{
		if (normal_img)
			xgpu_vulkan_image_destroy(normal_img);
		if (orm_img)
			xgpu_vulkan_image_destroy(orm_img);
		return 0;
	}

	if (recipe->needs_edge_mask && mesh && mesh->valid)
		edge_mask_img = surface_synth_build_edge_mask(mesh);

	memset(&bpipe, 0, sizeof(bpipe));
	bpipe.vertex_shader = synth.vertex_shader;
	bpipe.pixel_shader = synth.fragment_shader;
	bpipe.primitive_class = XGPU_VULKAN_CLASS_TRIANGLES;
	bpipe.color_format = XGPU_VULKAN_FORMAT_RGBA16F;
	bpipe.color_mask = 15;
	bpipe.motion_format = XGPU_VULKAN_FORMAT_RGBA8;
	bpipe.motion_mask = 15;
	bpipe.samples = 1;

	memset(&bdraw, 0, sizeof(bdraw));
	bdraw.pipeline = xgpu_vulkan_pipeline(&bpipe);
	bu = bdraw.pipeline ? (struct xgpu_spirv_uniforms *)xgpu_vulkan_upload(
		SURFACE_SYNTH_UNIFORMS_SIZE, 256, &bdraw.uniforms) : NULL;
	if (!bu)
	{
		if (edge_mask_img)
			xgpu_vulkan_image_destroy(edge_mask_img);
		xgpu_vulkan_image_destroy(normal_img);
		xgpu_vulkan_image_destroy(orm_img);
		return 0;
	}

	memset(bu, 0, SURFACE_SYNTH_UNIFORMS_SIZE);
	bu->texture_scale[0][0] = 1.0f / (float)recipe->bake_width;
	bu->texture_scale[0][1] = 1.0f / (float)recipe->bake_height;
	bu->material[0] = (float)recipe->recipe_id;
	bu->material[1] = (float)src_desc->width;
	bu->material[2] = (float)src_desc->height;
	bu->material[3] = (float)recipe->bake_width;
	bu->material[4] = (float)recipe->bake_height;
	bu->material[5] = edge_mask_img ? 1.0f : 0.0f;
	bu->material[6] = (stage2 && stage2->image) ? 1.0f : 0.0f;

	bdraw.constants = bdraw.uniforms;
	bdraw.textures[0] = *stage0;
	bdraw.textures[1] = (stage1 && stage1->image) ? *stage1 : *stage0;
	bdraw.textures[2] = (stage2 && stage2->image) ? *stage2 : *stage0;
	if (edge_mask_img)
	{
		bdraw.textures[3].image = edge_mask_img;
		bdraw.textures[3].kind = XGPU_VULKAN_IMAGE_2D;
		bdraw.textures[3].sampler = synth.mask_sampler;
	}
	else
	{
		bdraw.textures[3] = *stage0;
	}

	memset(&bdyn, 0, sizeof(bdyn));
	bdyn.viewport[2] = bdyn.scissor[2] = (int32_t)recipe->bake_width;
	bdyn.viewport[3] = bdyn.scissor[3] = (int32_t)recipe->bake_height;
	bdyn.depth_range[1] = 1.0f;
	bdraw.dynamic = &bdyn;
	bdraw.topology = XGPU_VULKAN_TOPOLOGY_TRIANGLES;
	bdraw.count = 3;
	bdraw.kind[0] = 0xfa;
	bdraw.kind[1] = 'S';

	if (before_bake)
		before_bake();
	xgpu_vulkan_set_extra_targets(&orm_img, 1, normal_img);
	xgpu_vulkan_set_target_views(normal_img, NULL, 0, 1);
	xgpu_vulkan_draw(&bdraw);
	xgpu_vulkan_set_extra_targets(NULL, 0, NULL);
	xgpu_vulkan_image_make_levels(normal_img, 1);
	xgpu_vulkan_image_make_levels(orm_img, 1);

	/* Temporary edge mask is safely garbage-collected by xgpu_vulkan_image_destroy after GPU completes. */
	if (edge_mask_img)
		xgpu_vulkan_image_destroy(edge_mask_img);

	if (synth.cache[slot].normal_map)
	{
		xgpu_vulkan_rt_unregister_host_image(synth.cache[slot].normal_map);
		xgpu_vulkan_image_destroy(synth.cache[slot].normal_map);
	}
	if (synth.cache[slot].orm_map)
	{
		xgpu_vulkan_rt_unregister_host_image(synth.cache[slot].orm_map);
		xgpu_vulkan_image_destroy(synth.cache[slot].orm_map);
	}

	synth.cache[slot].recipe_id = recipe->recipe_id;
	synth.cache[slot].src0 = src0;
	synth.cache[slot].src2 = src2;
	synth.cache[slot].src_w = src_desc->width;
	synth.cache[slot].src_h = src_desc->height;
	synth.cache[slot].normal_map = normal_img;
	synth.cache[slot].orm_map = orm_img;
	synth.cache[slot].used_frame = synth.frame;

	host_logf(HOST_LOG_INFO, "vulkan: surface synth baked '%s' (%ux%u RGBA16F+ORM, %u mips, recipe %u, edge_mask=%d)",
		recipe->material_name, recipe->bake_width, recipe->bake_height, idesc.levels, recipe->recipe_id,
		edge_mask_img ? 1 : 0);

	out->normal_map = normal_img;
	out->orm_map = orm_img;
	out->sampler = synth.sampler;
	out->baked_now = 1;
	return 1;
}
