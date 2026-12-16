/*
XGPU_VULKAN_SURFACE_SYNTH.C

Track 4 — Unified GPU PBR Surface Derivation Layer:
Data-driven recipe table + GPU two-MRT mipmapped texture baker & LRU cache.
Uses the engine's native Vulkan draw & mipmap generation APIs (xgpu_vulkan_draw,
xgpu_vulkan_set_extra_targets, xgpu_vulkan_image_make_levels) so synthesized
2048x2048 PBR normal + ORM maps work across all Vulkan drivers and fake-GPU unit
tests with zero raw Vulkan boilerplate.
*/

#include "xgpu_vulkan_surface_synth.h"
#include "xgpu_vulkan_lt.h"
#include "xgpu_spirv.h"
#include "host.h"

#include <stdlib.h>
#include <string.h>

#define SURFACE_SYNTH_CACHE_SIZE 64
#define SURFACE_SYNTH_UNIFORMS_SIZE ((uint32_t)sizeof(struct xgpu_spirv_uniforms))

struct surface_recipe_desc
{
	const char *material_name;
	uint32_t recipe_id;
	uint32_t bake_width;
	uint32_t bake_height;
	uint32_t expected_src_w;
	uint32_t expected_src_h;
};

/* Data-driven recipe table keyed on normalized Halo shader tag paths
 * (xgpu_vulkan_lt2_material_name: lowercase with forward slashes). */
static const struct surface_recipe_desc surface_recipes[] = {
	{
		"characters/cyborg/fp/shaders/armor hands",
		XGPU_SURFACE_SYNTH_CYBORG_ARMOR_HANDS,
		2048u, 2048u, 512u, 512u
	},
	{
		"characters/cyborg/fp/shaders/cyborg hands",
		XGPU_SURFACE_SYNTH_CYBORG_ARMOR_HANDS,
		2048u, 2048u, 512u, 512u
	},
	{
		"characters/cyborg/fp/shaders/rubber hands",
		XGPU_SURFACE_SYNTH_CYBORG_RUBBER_HANDS,
		2048u, 2048u, 512u, 512u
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
			xgpu_vulkan_image_destroy(synth.cache[i].normal_map);
			synth.cache[i].normal_map = NULL;
		}
		if (synth.cache[i].orm_map)
		{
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
		if (!synth.sampler)
		{
			synth.failed = 1;
			return 0;
		}
	}
	return 1;
}

int xgpu_vulkan_surface_synth_resolve(const char *material_name,
	const struct xgpu_vulkan_texture *stage0,
	const struct xgpu_vulkan_texture *stage1,
	const struct xgpu_vulkan_texture *stage2,
	void (*before_bake)(void),
	struct xgpu_surface_synth_result *out)
{
	const struct surface_recipe_desc *recipe;
	const struct xgpu_vulkan_image_description *src_desc;
	const struct xgpu_vulkan_image *src0, *src2;
	int i, slot = -1;
	uint64_t oldest = UINT64_MAX;
	struct xgpu_vulkan_image_description idesc;
	struct xgpu_vulkan_image *normal_img = NULL, *orm_img = NULL;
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
	/* Verify source bitmap dimensions match retail UV layout (leave custom-res mods untouched). */
	if (recipe->expected_src_w && recipe->expected_src_h &&
		(src_desc->width != recipe->expected_src_w || src_desc->height != recipe->expected_src_h))
		return 0;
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

	/* Cache miss: allocate mipmapped normal & ORM images and run single 2-MRT GPU bake */
	memset(&idesc, 0, sizeof(idesc));
	idesc.type = XGPU_VULKAN_IMAGE_2D;
	idesc.format = XGPU_VULKAN_FORMAT_RGBA8;
	idesc.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_TARGET;
	idesc.width = recipe->bake_width;
	idesc.height = recipe->bake_height;
	idesc.depth_or_layers = 1;
	idesc.levels = mip_count(recipe->bake_width, recipe->bake_height);
	normal_img = xgpu_vulkan_image_create(&idesc);
	orm_img = normal_img ? xgpu_vulkan_image_create(&idesc) : NULL;
	if (!normal_img || !orm_img)
	{
		if (normal_img)
			xgpu_vulkan_image_destroy(normal_img);
		if (orm_img)
			xgpu_vulkan_image_destroy(orm_img);
		return 0;
	}

	memset(&bpipe, 0, sizeof(bpipe));
	bpipe.vertex_shader = synth.vertex_shader;
	bpipe.pixel_shader = synth.fragment_shader;
	bpipe.primitive_class = XGPU_VULKAN_CLASS_TRIANGLES;
	bpipe.color_format = XGPU_VULKAN_FORMAT_RGBA8;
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

	bdraw.constants = bdraw.uniforms;
	bdraw.textures[0] = *stage0;
	bdraw.textures[1] = (stage1 && stage1->image) ? *stage1 : *stage0;
	bdraw.textures[2] = (stage2 && stage2->image) ? *stage2 : *stage0;
	bdraw.textures[3] = *stage0;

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

	if (synth.cache[slot].normal_map)
		xgpu_vulkan_image_destroy(synth.cache[slot].normal_map);
	if (synth.cache[slot].orm_map)
		xgpu_vulkan_image_destroy(synth.cache[slot].orm_map);

	synth.cache[slot].recipe_id = recipe->recipe_id;
	synth.cache[slot].src0 = src0;
	synth.cache[slot].src2 = src2;
	synth.cache[slot].src_w = src_desc->width;
	synth.cache[slot].src_h = src_desc->height;
	synth.cache[slot].normal_map = normal_img;
	synth.cache[slot].orm_map = orm_img;
	synth.cache[slot].used_frame = synth.frame;

	host_logf(HOST_LOG_INFO, "vulkan: surface synth baked '%s' (%ux%u, %u mips, recipe %u)",
		recipe->material_name, recipe->bake_width, recipe->bake_height, idesc.levels, recipe->recipe_id);

	out->normal_map = normal_img;
	out->orm_map = orm_img;
	out->sampler = synth.sampler;
	out->baked_now = 1;
	return 1;
}
