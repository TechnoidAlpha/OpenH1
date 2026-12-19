/*
XGPU_VULKAN_RT_BINDLESS.INC

Included by xgpu_vulkan_rt.c:
  - Host bindless image registry ([640..1023]: xgpu_vulkan_rt_register_host_image / unregister)
  - Texture & gel slot tracking, stand-in image management, cube/lightmap texture queries
  - Bindless UPDATE_AFTER_BIND and legacy hit descriptor set layout, pool, seeding & dirty updates
*/

/* a texture slot's view changed (or will, by the next frame's
rt_textures_find): the sets written before now name the old one. The
version after the current one, as a change made without a new version
(xgpu_vulkan_rt_textures': its view found again the next frame) still
reaches every set written before it, and a set written later at the
current version writes the slot again, which costs one descriptor */
static void rt_hit_set_bindless_seed(VkImageView stand_in, VkImageView cube_stand_in);

static void rt_bindless_tex_dirty(uint32_t slot)
{
	if (!rt.update_after_bind || slot >= RT_TEXTURE_SLOTS || rt.tex_dirty[slot])
		return;
	rt.tex_dirty[slot] = 1;
	rt.dirty_tex_slots[rt.dirty_tex_count++] = (uint16_t)slot;
	rt.hit_tex_generation++;
}

static void rt_bindless_gel_dirty(uint32_t slot)
{
	if (!rt.update_after_bind || !slot || slot >= XGPU_VULKAN_RT_GELS || rt.gel_dirty[slot])
		return;
	rt.gel_dirty[slot] = 1;
	rt.dirty_gel_slots[rt.dirty_gel_count++] = (uint16_t)slot;
	rt.hit_tex_generation++;
}

static void rt_bindless_dirty_clear(void)
{
	uint32_t i;

	for (i = 0; i < rt.dirty_tex_count; i++)
		rt.tex_dirty[rt.dirty_tex_slots[i]] = 0;
	rt.dirty_tex_count = 0;
	for (i = 0; i < rt.dirty_gel_count; i++)
		rt.gel_dirty[rt.dirty_gel_slots[i]] = 0;
	rt.dirty_gel_count = 0;
}

static void rt_texture_changed(uint32_t slot)
{
	rt.texture_versions[slot] = rt.hit_version + 1u;
}

static void rt_texture_unresolved_set(uint32_t slot)
{
	uint64_t bit = 1ull << (slot & 63u);

	if (!(rt.textures_unresolved[slot >> 6] & bit))
	{
		rt.textures_unresolved[slot >> 6] |= bit;
		rt.textures_unresolved_count++;
	}
}

static void rt_texture_unresolved_clear(uint32_t slot)
{
	uint64_t bit = 1ull << (slot & 63u);

	if (rt.textures_unresolved[slot >> 6] & bit)
	{
		rt.textures_unresolved[slot >> 6] &= ~bit;
		if (rt.textures_unresolved_count)
			rt.textures_unresolved_count--;
	}
}

void xgpu_vulkan_rt_textures(const struct xgpu_world_rt_texture *textures, uint32_t count)
{
	uint32_t index;

	if (!rt.ready || !textures)
		return;
	for (index = 0; index < count && index < XGPU_WORLD_RT_TEXTURES; index++)
	{
		uint32_t slot = textures[index].slot;

		if (!slot || slot >= XGPU_WORLD_RT_TEXTURES)
			continue;
		if (slot >= RT_HOST_TEX_FIRST && rt.host_images[XGPU_WORLD_RT_TEXTURES - 1u - slot])
			continue;
		rt.textures[slot] = textures[index].stage;
		/* (found again at the next frame) */
		if (rt.texture_views[slot] != VK_NULL_HANDLE)
			rt_bindless_tex_dirty(slot);
		if (rt.cube_views[slot] != VK_NULL_HANDLE)
			rt_bindless_gel_dirty(slot);
		rt_texture_changed(slot);
		rt.texture_views[slot] = VK_NULL_HANDLE;
		rt.cube_views[slot] = VK_NULL_HANDLE;
		rt.texture_min_alpha[slot] = 0u;
		if (textures[index].stage.source != XGPU_STREAM_SOURCE_NONE)
		{
			if (slot > rt.texture_max_slot)
				rt.texture_max_slot = slot;
			rt_texture_unresolved_set(slot);
		}
		else
		{
			rt.texture_usage[slot] = 0;
			rt_texture_unresolved_clear(slot);
		}
	}
}

void xgpu_vulkan_rt_fog_screen_maps(const struct xgpu_stream_texture_stage *stages, uint32_t count)
{
	uint32_t layer;

	if (!rt.ready)
		return;
	for (layer = 0; layer < XGPU_VULKAN_RT_FOG_SCREEN_LAYERS; layer++)
	{
		struct xgpu_stream_texture_stage stage;
		uint32_t slot = XGPU_VULKAN_RT_FOG_SCREEN_SLOT + layer;

		memset(&stage, 0, sizeof(stage));
		if (stages && layer < count)
			stage = stages[layer];
		if (!memcmp(&rt.textures[slot], &stage, sizeof(stage)))
			continue;
		rt.textures[slot] = stage;
		/* (found again at the next frame; none: the stand-in) */
		if (rt.texture_views[slot] != VK_NULL_HANDLE)
			rt_bindless_tex_dirty(slot);
		if (slot < XGPU_VULKAN_RT_GELS && rt.cube_views[slot] != VK_NULL_HANDLE)
			rt_bindless_gel_dirty(slot);
		rt_texture_changed(slot);
		rt.texture_views[slot] = VK_NULL_HANDLE;
		rt.cube_views[slot] = VK_NULL_HANDLE;
		rt.texture_min_alpha[slot] = 0u;
		if (stage.source != XGPU_STREAM_SOURCE_NONE)
		{
			if (slot > rt.texture_max_slot)
				rt.texture_max_slot = slot;
			rt_texture_unresolved_set(slot);
		}
		else
			rt_texture_unresolved_clear(slot);
		rt.hit_version++;
	}
}

int xgpu_vulkan_rt_gel_found(uint32_t slot)
{
	return rt.ready && slot && slot < XGPU_WORLD_RT_TEXTURES && rt.cube_views[slot] != VK_NULL_HANDLE;
}

static int rt_is_stand_in_view(VkImageView view)
{
	if (view == VK_NULL_HANDLE)
		return 0;
	if (rt.stand_in && view == xgpu_vulkan_image_view(rt.stand_in))
		return 1;
	if (rt.stand_in_black && view == xgpu_vulkan_image_view(rt.stand_in_black))
		return 1;
	if (rt.stand_in_flat_normal && view == xgpu_vulkan_image_view(rt.stand_in_flat_normal))
		return 1;
	return 0;
}

static uint32_t rt_slot_stand_in_kind(uint32_t slot)
{
	unsigned char use;

	if (!slot || slot >= XGPU_WORLD_RT_TEXTURES)
		return 0u;
	use = rt.texture_usage[slot];
	if (use & RT_TEX_USE_COLOR)
		return 0u;
	if (use & RT_TEX_USE_NORMAL)
		return 2u;
	if (use & RT_TEX_USE_MASK)
		return 1u;
	return 0u;
}

static VkImageView rt_slot_stand_in_view(uint32_t slot, VkImageView white_stand_in)
{
	uint32_t kind = rt_slot_stand_in_kind(slot);

	if (kind == 2u && rt.stand_in_flat_normal)
		return xgpu_vulkan_image_view(rt.stand_in_flat_normal);
	if (kind == 1u && rt.stand_in_black)
		return xgpu_vulkan_image_view(rt.stand_in_black);
	return white_stand_in;
}

static void rt_texture_mark_usage(uint32_t slot, unsigned char usage)
{
	uint32_t before, after;

	if (!slot || slot >= XGPU_WORLD_RT_TEXTURES)
		return;
	before = rt_slot_stand_in_kind(slot);
	rt.texture_usage[slot] |= usage;
	after = rt_slot_stand_in_kind(slot);
	if (before == after)
		return;
	if (rt.texture_views[slot] == VK_NULL_HANDLE || rt_is_stand_in_view(rt.texture_views[slot]))
	{
		if (rt.texture_views[slot] != VK_NULL_HANDLE && rt.stand_in)
			rt.texture_views[slot] = rt_slot_stand_in_view(slot, xgpu_vulkan_image_view(rt.stand_in));
		rt_texture_changed(slot);
		rt_bindless_tex_dirty(slot);
		rt.hit_version++;
	}
}

/* the hit sets' semantic stand-in textures (1x1 white, black, flat normal) and
their sampler, made once: what a set names in every slot that has no image of
its own, so a set can be made whether or not the scene has been built (its draws
are drawn from the first frame: xgpu_vulkan_rt_hit_set); FALSE if out of memory */
static int rt_stand_in_make(void)
{
	static const unsigned char white[4] = { 255, 255, 255, 255 };
	static const unsigned char black[4] = { 0, 0, 0, 0 };
	static const unsigned char flat_normal[4] = { 128, 128, 255, 255 };
	struct xgpu_vulkan_image_description description;
	struct xgpu_vulkan_sampler_description sampler;

	if (rt.stand_in && rt.stand_in_black && rt.stand_in_flat_normal &&
		rt.cube_stand_in && rt.sampler && rt.gel_sampler)
		return 1;
	if (!rt.stand_in)
	{
		memset(&description, 0, sizeof(description));
		description.type = XGPU_VULKAN_IMAGE_2D;
		description.format = XGPU_VULKAN_FORMAT_RGBA8;
		description.usage = XGPU_VULKAN_USAGE_SAMPLED;
		description.width = description.height = description.depth_or_layers = description.levels = 1;
		rt.stand_in = xgpu_vulkan_image_create(&description);
		if (!rt.stand_in)
			return 0;
		xgpu_vulkan_image_upload(rt.stand_in, 0, 0, 0, 0, 0, 1, 1, 1, white, 4, 4);
	}
	if (!rt.stand_in_black)
	{
		memset(&description, 0, sizeof(description));
		description.type = XGPU_VULKAN_IMAGE_2D;
		description.format = XGPU_VULKAN_FORMAT_RGBA8;
		description.usage = XGPU_VULKAN_USAGE_SAMPLED;
		description.width = description.height = description.depth_or_layers = description.levels = 1;
		rt.stand_in_black = xgpu_vulkan_image_create(&description);
		if (!rt.stand_in_black)
			return 0;
		xgpu_vulkan_image_upload(rt.stand_in_black, 0, 0, 0, 0, 0, 1, 1, 1, black, 4, 4);
	}
	if (!rt.stand_in_flat_normal)
	{
		memset(&description, 0, sizeof(description));
		description.type = XGPU_VULKAN_IMAGE_2D;
		description.format = XGPU_VULKAN_FORMAT_RGBA8;
		description.usage = XGPU_VULKAN_USAGE_SAMPLED;
		description.width = description.height = description.depth_or_layers = description.levels = 1;
		rt.stand_in_flat_normal = xgpu_vulkan_image_create(&description);
		if (!rt.stand_in_flat_normal)
			return 0;
		xgpu_vulkan_image_upload(rt.stand_in_flat_normal, 0, 0, 0, 0, 0, 1, 1, 1, flat_normal, 4, 4);
	}
	if (!rt.cube_stand_in)
	{
		uint32_t face;

		memset(&description, 0, sizeof(description));
		description.type = XGPU_VULKAN_IMAGE_CUBE;
		description.format = XGPU_VULKAN_FORMAT_RGBA8;
		description.usage = XGPU_VULKAN_USAGE_SAMPLED;
		description.width = description.height = description.depth_or_layers = description.levels = 1;
		rt.cube_stand_in = xgpu_vulkan_image_create(&description);
		if (!rt.cube_stand_in)
			return 0;
		for (face = 0; face < 6; face++)
			xgpu_vulkan_image_upload(rt.cube_stand_in, 0, face, 0, 0, 0, 1, 1, 1, white, 4, 4);
	}
	if (!rt.sampler)
	{
		const char *env = getenv("HALO_RT_ANISOTROPY");
		int aniso = 16;

		if (env && *env)
		{
			char *end = NULL;
			long parsed = strtol(env, &end, 10);

			if (end != env && !*end)
				aniso = parsed < 1 ? 1 : parsed > 16 ? 16 : (int)parsed;
		}
		memset(&sampler, 0, sizeof(sampler));
		sampler.minify = sampler.magnify = XGPU_VULKAN_FILTER_LINEAR;
		sampler.mip = XGPU_VULKAN_MIP_LINEAR;
		sampler.address[0] = sampler.address[1] = sampler.address[2] = XGPU_VULKAN_ADDRESS_WRAP;
		sampler.anisotropy = (uint8_t)aniso;
		rt.sampler = xgpu_vulkan_sampler(&sampler);
	}
	if (!rt.gel_sampler)
	{
		memset(&sampler, 0, sizeof(sampler));
		sampler.minify = sampler.magnify = XGPU_VULKAN_FILTER_LINEAR;
		sampler.mip = XGPU_VULKAN_MIP_LINEAR;
		sampler.address[0] = sampler.address[1] = sampler.address[2] = XGPU_VULKAN_ADDRESS_WRAP;
		sampler.anisotropy = 1;
		rt.gel_sampler = xgpu_vulkan_sampler(&sampler);
	}
	/* (every slot without an image of its own names the stand-in, and
	every slot the sampler) */
	rt.textures_all_version = rt.hit_version + 1u;
	rt.hit_version++;
	if (rt.sampler != VK_NULL_HANDLE && rt.gel_sampler != VK_NULL_HANDLE)
	{
		if (rt.update_after_bind)
		{
			rt_hit_set_bindless_seed(xgpu_vulkan_image_view(rt.stand_in),
				xgpu_vulkan_image_view(rt.cube_stand_in));
			if (rt.hit_current >= 0)
			{
				rt.hit_bindless_sync_all = 1;
				rt.hit_tex_generation++;
			}
		}
		return 1;
	}
	return 0;
}

/* the textures' slots' images found for this submission (each frame: so
the texture cache keeps them, and one made again is seen), at most
RT_TEXTURES_FOUND new ones; a slot whose view changed changes the hit
sets' version */
/* (xgpu_vulkan_rt_loading's: the scene settled now, every already-received
texture slot found at once without the per-frame cap) */
static int rt_settling;

/* a slot's image found now (its views, the stand-in where it has none) */
static void rt_texture_find(uint32_t slot)
{
	const struct xgpu_stream_texture_stage *stage = &rt.textures[slot];
	struct xgpu_vulkan_image *image = NULL;
	VkImageView view;

	/* (as a draw's stage: an Xbox texture with its palette, a P8 bump
	map's vector palette, not its indices as grey) */
	if (stage->source == XGPU_STREAM_SOURCE_TEXTURE || stage->source == XGPU_STREAM_SOURCE_IMAGE)
		image = xgpu_vulkan_textures_get(stage);
	/* (a cube map, a light's gel, in the gels' array at its slot) */
	view = image && xgpu_vulkan_image_description(image)->type == XGPU_VULKAN_IMAGE_CUBE ?
		xgpu_vulkan_image_view(image) : VK_NULL_HANDLE;
	if (view != rt.cube_views[slot])
	{
		rt.cube_views[slot] = view;
		rt_texture_changed(slot);
		rt_bindless_gel_dirty(slot);
		rt.hit_version++;
	}
	/* (a 2D one alone: the array is of 2D images) */
	view = image && xgpu_vulkan_image_description(image)->type == XGPU_VULKAN_IMAGE_2D ?
		xgpu_vulkan_image_view(image) : VK_NULL_HANDLE;
	if (!view)
		view = rt_slot_stand_in_view(slot, xgpu_vulkan_image_view(rt.stand_in));
	if (view != rt.texture_views[slot])
	{
		rt_texture_changed(slot);
		rt.texture_views[slot] = view;
		rt.texture_min_alpha[slot] = 0u;
		rt_bindless_tex_dirty(slot);
		rt.hit_version++;
	}
	rt_texture_unresolved_clear(slot);
}

uint64_t xgpu_vulkan_rt_cube_version(uint32_t slot)
{
	if (slot >= XGPU_WORLD_RT_TEXTURES || !rt.cube_views[slot])
		return 0;
	return rt.texture_versions[slot] > rt.textures_all_version ? rt.texture_versions[slot] : rt.textures_all_version;
}

static void rt_textures_find(void)
{
	uint32_t slot, id, found = 0, limit;
	uint64_t serial = xgpu_vulkan_serial();

	if (rt.textures_serial == serial || !rt.hit_layout)
		return;
	rt.textures_serial = serial;
	if (!rt_stand_in_make())
		return;
	/* Eagerly bind alpha maps of meshes awaiting opacity micromaps so
	rt_omm_make() can build their OMMs before rt_meshes_build() builds their
	first BLAS, avoiding a throwaway non-OMM BLAS build and compaction on BSP
	switches. */
	if (rt.micromaps && !rt.omm_failed && rt.omm_wanted_any)
	{
		int any_wanted = 0;

		for (id = 1; id < XGPU_STREAM_WORLD_AO_MESHES; id++)
		{
			const struct rt_mesh *mesh = rt.meshes[id];
			uint32_t index;

			if (!mesh || mesh->omm != RT_OMM_WANTED || !mesh->omm_materials)
				continue;
			any_wanted = 1;
			for (index = 0; index < mesh->count - mesh->opaque_count; index++)
			{
				uint32_t material = mesh->omm_materials[index];
				uint32_t alpha_slot;

				if (index && material == mesh->omm_materials[index - 1u])
					continue;
				if (rt.materials_kept[material].flags & XGPU_WORLD_RT_MATERIAL_TRANSPARENT)
					continue;
				alpha_slot = rt.materials_kept[material].alpha_map;
				if (alpha_slot && alpha_slot < RT_TEXTURE_SLOTS &&
					rt.textures[alpha_slot].source != XGPU_STREAM_SOURCE_NONE &&
					(!rt.texture_views[alpha_slot] ||
						(rt_is_stand_in_view(rt.texture_views[alpha_slot]) &&
							(rt.textures_unresolved[alpha_slot >> 6] & (1ull << (alpha_slot & 63u))))))
					rt_texture_find(alpha_slot);
			}
		}
		if (!any_wanted)
			rt.omm_wanted_any = 0;
	}
	limit = rt.texture_max_slot;
	if (!limit)
		return;
	if (limit >= RT_TEXTURE_SLOTS)
		limit = RT_TEXTURE_SLOTS - 1u;
	if (rt_settling)
	{
		/* (under the loading screen every already-received slot: rt_settle) */
		for (slot = 1; slot <= limit; slot++)
		{
			if (rt.textures[slot].source == XGPU_STREAM_SOURCE_NONE)
				continue;
			rt_texture_find(slot);
		}
		return;
	}
	/* Resolve newly arrived / unresolved slots first (up to RT_TEXTURES_FOUND per frame)
	using the sparse unresolved bitset so steady-state frames do zero full-table scans. */
	if (rt.textures_unresolved_count)
	{
		uint32_t words = (limit >> 6) + 1u, w;

		for (w = 0; w < words && found < RT_TEXTURES_FOUND; w++)
		{
			uint64_t mask = rt.textures_unresolved[w];

			while (mask && found < RT_TEXTURES_FOUND)
			{
				uint32_t bit = (uint32_t)__builtin_ctzll(mask);
				uint32_t s = (w << 6) | bit;

				mask &= mask - 1ull;
				if (s == 0 || s > limit || rt.textures[s].source == XGPU_STREAM_SOURCE_NONE)
				{
					rt_texture_unresolved_clear(s);
					continue;
				}
				if (!rt.texture_views[s])
					found++;
				rt_texture_find(s);
			}
		}
	}
	/* Rolling 1/32 keep-alive slice over already-resolved active slots so every texture
	stays fresh in the 30-second cache and sees updates without scanning all 4100 slots
	on every frame. */
	{
		uint32_t budget = (limit + 31u) / 32u, checked;

		if (budget < 16u)
			budget = 16u;
		if (budget > limit)
			budget = limit;
		slot = rt.texture_keepalive_cursor;
		if (slot < 1u || slot > limit)
			slot = 1u;
		for (checked = 0; checked < budget; checked++)
		{
			if (rt.textures[slot].source != XGPU_STREAM_SOURCE_NONE && rt.texture_views[slot])
				rt_texture_find(slot);
			slot = slot < limit ? slot + 1u : 1u;
		}
		rt.texture_keepalive_cursor = slot;
	}
}

/* (lt2's objects' glows: xgpu_vulkan_lt2_lights.c) the glows' maps from the
hit table's word at, count records (as xgpu_vulkan_rt_store_glow_maps_found
reads them), each slot given and not looked for yet found now: a glow new
to the frame is summed the frame it comes, not once rt_textures_find's
RT_TEXTURES_FOUND a frame (a load's spreading over frames, for the scene's
other slots) reaches its maps */
void xgpu_vulkan_rt_textures_find_glows(uint32_t at, uint32_t count)
{
	uint32_t index, k;

	if (!rt.ready || !rt.hit_words || !rt.hit_layout || !rt_stand_in_make())
		return;
	for (index = 0; index < count; index++)
	{
		struct xgpu_world_rt_glow glow;

		memcpy(&glow, rt.hit_words + at + index * XGPU_WORLD_RT_GLOW_WORDS, sizeof(glow));
		for (k = 0; k < glow.map_count && k < 4u; k++)
			if (glow.slots[k] && glow.slots[k] < RT_TEXTURE_SLOTS &&
				rt.textures[glow.slots[k]].source != XGPU_STREAM_SOURCE_NONE && !rt.texture_views[glow.slots[k]])
				rt_texture_find(glow.slots[k]);
	}
}

void xgpu_vulkan_rt_textures_find_material(uint32_t material)
{
	uint32_t map;

	if (!rt.ready || !rt.hit_layout || material >= XGPU_WORLD_RT_MATERIALS || !rt_stand_in_make())
		return;
	for (map = 0; map < XGPU_WORLD_RT_EVAL_MAPS; map++)
	{
		uint32_t slot = rt.eval_slots[material][map];

		if (slot && slot < RT_TEXTURE_SLOTS &&
			rt.textures[slot].source != XGPU_STREAM_SOURCE_NONE && !rt.texture_views[slot])
			rt_texture_find(slot);
	}
}

void xgpu_vulkan_rt_textures_find_gel(uint32_t slot)
{
	if (!rt.ready || !rt.hit_layout || !slot || slot >= XGPU_WORLD_RT_TEXTURES || !rt_stand_in_make())
		return;
	if (rt.textures[slot].source != XGPU_STREAM_SOURCE_NONE && !rt.cube_views[slot])
		rt_texture_find(slot);
}

const struct xgpu_stream_texture_stage *xgpu_vulkan_rt_texture_stage(uint32_t slot)
{
	if (!rt.ready || !slot || slot >= XGPU_WORLD_RT_TEXTURES ||
		rt.textures[slot].source == XGPU_STREAM_SOURCE_NONE)
		return NULL;
	if (rt_is_stand_in_view(rt.texture_views[slot]) && !rt.cube_views[slot])
		return NULL;
	return &rt.textures[slot];
}

void xgpu_vulkan_rt_textures_again(void)
{
	/* (a replay played from its start again: the slots as at the stream's
	start, none given, until the stream gives them again; each image then
	found, RT_TEXTURES_FOUND a frame) */
	memset(rt.textures, 0, sizeof(rt.textures));
	memset(rt.texture_views, 0, sizeof(rt.texture_views));
	memset(rt.texture_usage, 0, sizeof(rt.texture_usage));
	memset(rt.texture_min_alpha, 0, sizeof(rt.texture_min_alpha));
	memset(rt.host_images, 0, sizeof(rt.host_images));
	rt.textures_all_version = rt.hit_version + 1u;
	memset(rt.cube_views, 0, sizeof(rt.cube_views));
	rt_bindless_dirty_clear();
	if (rt.update_after_bind)
	{
		rt.hit_bindless_sync_all = 1;
		rt.hit_tex_generation++;
	}
	memset(rt.textures_unresolved, 0, sizeof(rt.textures_unresolved));
	rt.textures_unresolved_count = 0;
	rt.texture_max_slot = 0;
	rt.texture_keepalive_cursor = 1;
	rt.textures_serial = 0;
	rt.hit_version++;
}

uint16_t xgpu_vulkan_rt_register_host_image(struct xgpu_vulkan_image *img, uint32_t usage)
{
	VkImageView view;
	uint32_t i;

	if (!rt.ready || !img)
		return 0u;
	view = xgpu_vulkan_image_view(img);
	if (view == VK_NULL_HANDLE)
		return 0u;
	/* Deduplicate by image pointer so each baked recipe registers at most once. */
	for (i = 0u; i < RT_HOST_TEX_COUNT; i++)
	{
		uint32_t slot = XGPU_WORLD_RT_TEXTURES - 1u - i;

		if (rt.host_images[i] == img)
		{
			rt.texture_usage[slot] |= (unsigned char)(usage & 7u);
			rt.texture_min_alpha[slot] = 0u;
			if (rt.texture_views[slot] != view)
			{
				rt.texture_views[slot] = view;
				rt_texture_changed(slot);
				rt_bindless_tex_dirty(slot);
				rt.hit_version++;
			}
			return (uint16_t)slot;
		}
	}
	/* Allocate top-down from dedicated host range [640..1023], never colliding with guest slots. */
	for (i = 0u; i < RT_HOST_TEX_COUNT; i++)
	{
		uint32_t slot = XGPU_WORLD_RT_TEXTURES - 1u - i;

		if (!rt.host_images[i] && rt.textures[slot].source == XGPU_STREAM_SOURCE_NONE)
		{
			rt.host_images[i] = img;
			rt.texture_usage[slot] = (unsigned char)(usage & 7u);
			rt.texture_min_alpha[slot] = 0u;
			rt.texture_views[slot] = view;
			rt.cube_views[slot] = VK_NULL_HANDLE;
			rt_texture_unresolved_clear(slot);
			rt_texture_changed(slot);
			rt_bindless_tex_dirty(slot);
			rt.hit_version++;
			return (uint16_t)slot;
		}
	}
	return 0u;
}

void xgpu_vulkan_rt_unregister_host_image(const struct xgpu_vulkan_image *img)
{
	uint32_t i;

	if (!rt.ready || !img)
		return;
	for (i = 0u; i < RT_HOST_TEX_COUNT; i++)
	{
		uint32_t slot = XGPU_WORLD_RT_TEXTURES - 1u - i;

		if (rt.host_images[i] == img)
		{
			rt.host_images[i] = NULL;
			rt.texture_views[slot] = VK_NULL_HANDLE;
			rt.texture_usage[slot] = 0u;
			rt.texture_min_alpha[slot] = 0u;
			rt_texture_changed(slot);
			rt_bindless_tex_dirty(slot);
			rt.hit_version++;
		}
	}
}


/* ---------- hit descriptor set layout, bindless UPDATE_AFTER_BIND & legacy updates */

VkDescriptorSetLayout xgpu_vulkan_rt_hit_layout(void)
{
	return rt.ready ? rt.hit_layout : VK_NULL_HANDLE;
}

static void rt_sort_u16(uint16_t *values, uint32_t count)
{
	uint32_t i;

	for (i = 1; i < count; i++)
	{
		uint16_t key = values[i];
		uint32_t j = i;

		while (j > 0 && values[j - 1u] > key)
		{
			values[j] = values[j - 1u];
			j--;
		}
		values[j] = key;
	}
}

static void rt_hit_set_bindless_seed(VkImageView stand_in, VkImageView cube_stand_in)
{
	VkDescriptorImageInfo images[RT_TEXTURE_SLOTS], gels[XGPU_VULKAN_RT_GELS];
	VkWriteDescriptorSet writes[RT_BINDLESS_SETS * 2u];
	uint32_t slot, which;

	if (!rt.update_after_bind || rt.hit_bindless_seeded || !rt.hit_pool || !stand_in || !cube_stand_in ||
		!rt.sampler || !rt.gel_sampler)
		return;
	for (slot = 0; slot < RT_TEXTURE_SLOTS; slot++)
	{
		images[slot].sampler = rt.sampler;
		images[slot].imageView = rt_slot_stand_in_view(slot, stand_in);
		images[slot].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	}
	for (slot = 0; slot < XGPU_VULKAN_RT_GELS; slot++)
	{
		gels[slot].sampler = rt.gel_sampler;
		gels[slot].imageView = cube_stand_in;
		gels[slot].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	}
	memset(writes, 0, sizeof(writes));
	for (which = 0; which < RT_BINDLESS_SETS; which++)
	{
		writes[which * 2u].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[which * 2u].dstSet = rt.hit_sets[which];
		writes[which * 2u].dstBinding = 1;
		writes[which * 2u].descriptorCount = RT_TEXTURE_SLOTS;
		writes[which * 2u].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		writes[which * 2u].pImageInfo = images;
		writes[which * 2u + 1u].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[which * 2u + 1u].dstSet = rt.hit_sets[which];
		writes[which * 2u + 1u].dstBinding = 4;
		writes[which * 2u + 1u].descriptorCount = XGPU_VULKAN_RT_GELS;
		writes[which * 2u + 1u].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		writes[which * 2u + 1u].pImageInfo = gels;
	}
	rt.update_sets(rt.device, RT_BINDLESS_SETS * 2u, writes, 0, NULL);
	rt.hit_bindless_seeded = 1;
}

static void rt_hit_set_bindless_sync_all(VkDescriptorSet dst, VkBuffer table_buf, VkBuffer skinned_buf,
	VkBuffer skinned_prev_buf, VkImageView stand_in, VkImageView cube_stand_in, int write_ssbos)
{
	VkDescriptorBufferInfo table, skinned, skinned_prev;
	VkDescriptorImageInfo images[RT_TEXTURE_SLOTS], gels[XGPU_VULKAN_RT_GELS];
	VkWriteDescriptorSet writes[5];
	uint32_t slot, count = 0;

	memset(writes, 0, sizeof(writes));
	if (write_ssbos)
	{
		memset(&table, 0, sizeof(table));
		table.buffer = table_buf;
		table.range = VK_WHOLE_SIZE;
		writes[count].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[count].dstSet = dst;
		writes[count].dstBinding = 0;
		writes[count].descriptorCount = 1;
		writes[count].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		writes[count].pBufferInfo = &table;
		count++;

		memset(&skinned, 0, sizeof(skinned));
		skinned.buffer = skinned_buf;
		skinned.range = VK_WHOLE_SIZE;
		writes[count].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[count].dstSet = dst;
		writes[count].dstBinding = 2;
		writes[count].descriptorCount = 1;
		writes[count].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		writes[count].pBufferInfo = &skinned;
		count++;

		memset(&skinned_prev, 0, sizeof(skinned_prev));
		skinned_prev.buffer = skinned_prev_buf;
		skinned_prev.range = VK_WHOLE_SIZE;
		writes[count].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[count].dstSet = dst;
		writes[count].dstBinding = 3;
		writes[count].descriptorCount = 1;
		writes[count].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		writes[count].pBufferInfo = &skinned_prev;
		count++;
	}
	for (slot = 0; slot < RT_TEXTURE_SLOTS; slot++)
	{
		images[slot].sampler = rt.sampler;
		images[slot].imageView = rt.texture_views[slot] ? rt.texture_views[slot] : rt_slot_stand_in_view(slot, stand_in);
		images[slot].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	}
	writes[count].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	writes[count].dstSet = dst;
	writes[count].dstBinding = 1;
	writes[count].descriptorCount = RT_TEXTURE_SLOTS;
	writes[count].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	writes[count].pImageInfo = images;
	count++;

	for (slot = 0; slot < XGPU_VULKAN_RT_GELS; slot++)
	{
		gels[slot].sampler = rt.gel_sampler;
		gels[slot].imageView = slot && rt.cube_views[slot] ? rt.cube_views[slot] : cube_stand_in;
		gels[slot].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	}
	writes[count].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	writes[count].dstSet = dst;
	writes[count].dstBinding = 4;
	writes[count].descriptorCount = XGPU_VULKAN_RT_GELS;
	writes[count].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	writes[count].pImageInfo = gels;
	count++;

	rt.update_sets(rt.device, count, writes, 0, NULL);
	rt.hit_bindless_sync_all = 0;
	rt_bindless_dirty_clear();
}

static void rt_hit_set_bindless_flush_dirty(VkDescriptorSet dst, VkImageView stand_in, VkImageView cube_stand_in)
{
	VkDescriptorImageInfo images[RT_TEXTURE_SLOTS], gels[XGPU_VULKAN_RT_GELS];
	VkWriteDescriptorSet writes[(RT_TEXTURE_SLOTS + 1u) / 2u + (XGPU_VULKAN_RT_GELS + 1u) / 2u];
	uint32_t write_count = 0, tex_writes_start, gel_writes_start, i, slot;

	if (rt.dirty_tex_count > 64u)
	{
		uint32_t n = 0;

		for (slot = 0; slot < RT_TEXTURE_SLOTS; slot++)
		{
			if (rt.tex_dirty[slot])
				rt.dirty_tex_slots[n++] = (uint16_t)slot;
		}
		rt.dirty_tex_count = n;
	}
	else if (rt.dirty_tex_count > 1u)
		rt_sort_u16(rt.dirty_tex_slots, rt.dirty_tex_count);

	if (rt.dirty_gel_count > 64u)
	{
		uint32_t n = 0;

		for (slot = 0; slot < XGPU_VULKAN_RT_GELS; slot++)
		{
			if (rt.gel_dirty[slot])
				rt.dirty_gel_slots[n++] = (uint16_t)slot;
		}
		rt.dirty_gel_count = n;
	}
	else if (rt.dirty_gel_count > 1u)
		rt_sort_u16(rt.dirty_gel_slots, rt.dirty_gel_count);

	tex_writes_start = write_count;
	for (i = 0; i < rt.dirty_tex_count; i++)
	{
		uint32_t s = rt.dirty_tex_slots[i];

		images[i].sampler = rt.sampler;
		images[i].imageView = rt.texture_views[s] ? rt.texture_views[s] : rt_slot_stand_in_view(s, stand_in);
		images[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		if (write_count > tex_writes_start &&
			writes[write_count - 1u].dstArrayElement + writes[write_count - 1u].descriptorCount == s)
		{
			writes[write_count - 1u].descriptorCount++;
		}
		else
		{
			VkWriteDescriptorSet *w = &writes[write_count++];

			memset(w, 0, sizeof(*w));
			w->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
			w->dstSet = dst;
			w->dstBinding = 1;
			w->dstArrayElement = s;
			w->descriptorCount = 1;
			w->descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
			w->pImageInfo = &images[i];
		}
	}

	gel_writes_start = write_count;
	for (i = 0; i < rt.dirty_gel_count; i++)
	{
		uint32_t s = rt.dirty_gel_slots[i];

		gels[i].sampler = rt.gel_sampler;
		gels[i].imageView = s && rt.cube_views[s] ? rt.cube_views[s] : cube_stand_in;
		gels[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		if (write_count > gel_writes_start &&
			writes[write_count - 1u].dstArrayElement + writes[write_count - 1u].descriptorCount == s)
		{
			writes[write_count - 1u].descriptorCount++;
		}
		else
		{
			VkWriteDescriptorSet *w = &writes[write_count++];

			memset(w, 0, sizeof(*w));
			w->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
			w->dstSet = dst;
			w->dstBinding = 4;
			w->dstArrayElement = s;
			w->descriptorCount = 1;
			w->descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
			w->pImageInfo = &gels[i];
		}
	}

	if (write_count)
		rt.update_sets(rt.device, write_count, writes, 0, NULL);
	rt_bindless_dirty_clear();
}

static VkDescriptorSet rt_hit_set_bindless(uint64_t serial, VkImageView stand_in, VkImageView cube_stand_in)
{
	uint32_t p = rt.outs_parity, prev_p = p ^ 1u;
	VkBuffer table_buf = rt.hit_buffer.buffer;
	VkDeviceSize table_size = rt.hit_buffer.size;
	VkBuffer skinned_buf = rt.outs[p].buffer ? rt.outs[p].buffer : rt.skin_stand_in.buffer;
	VkDeviceSize skinned_size = rt.outs[p].buffer ? rt.outs[p].size : rt.skin_stand_in.size;
	VkBuffer skinned_prev_buf = rt.outs[prev_p].buffer ? rt.outs[prev_p].buffer : rt.skin_stand_in.buffer;
	VkDeviceSize skinned_prev_size = rt.outs[prev_p].buffer ? rt.outs[prev_p].size : rt.skin_stand_in.size;
	int cached;
	int ssbo_changed;

	if (!rt.hit_bindless_seeded)
		rt_hit_set_bindless_seed(stand_in, cube_stand_in);

	cached = rt.hit_parity_set[p];
	ssbo_changed = cached < 0 || rt.hit_set_ssbo_gen[cached] != rt.hit_ssbo_generation ||
		table_buf != rt.hit_set_table[cached] || table_size != rt.hit_set_table_size[cached] ||
		skinned_buf != rt.hit_set_skinned[cached] || skinned_size != rt.hit_set_skinned_size[cached] ||
		skinned_prev_buf != rt.hit_set_skinned_prev[cached] || skinned_prev_size != rt.hit_set_skinned_prev_size[cached];
	if (!ssbo_changed)
	{
		int tex_stale = rt.hit_set_tex_gen[cached] != rt.hit_tex_generation;
		int needs_update = tex_stale || rt.hit_bindless_sync_all || rt.dirty_tex_count || rt.dirty_gel_count;

		if (!needs_update)
		{
			rt.hit_set_versions[cached] = rt.hit_version;
			rt.hit_set_used[cached] = serial;
			rt.hit_current = cached;
			return rt.hit_sets[cached];
		}
		if (rt.hit_set_used[cached] < serial && rt.hit_set_used[cached] <= xgpu_vulkan_completed())
		{
			if (rt.hit_bindless_sync_all || tex_stale)
				rt_hit_set_bindless_sync_all(rt.hit_sets[cached], table_buf, skinned_buf,
					skinned_prev_buf, stand_in, cube_stand_in, 0);
			else
				rt_hit_set_bindless_flush_dirty(rt.hit_sets[cached], stand_in, cube_stand_in);
			rt.hit_set_tex_gen[cached] = rt.hit_tex_generation;
			rt.hit_set_versions[cached] = rt.hit_version;
			rt.hit_set_used[cached] = serial;
			rt.hit_current = cached;
			return rt.hit_sets[cached];
		}
	}
	/* (SSBO handle/size changed, initial bind, or texture/gel slots changed while
	cached set is still in flight: rotate to a spare completed set so in-flight
	GPU warps never read a mutated descriptor table) */
	{
		uint64_t done = xgpu_vulkan_completed();
		uint32_t which;

		for (which = 0; which < RT_BINDLESS_SETS; which++)
		{
			if ((int)which != cached && (int)which != rt.hit_parity_set[prev_p] &&
				rt.hit_set_used[which] < serial && rt.hit_set_used[which] <= done)
				break;
		}
		if (which == RT_BINDLESS_SETS)
		{
			for (which = 0; which < RT_BINDLESS_SETS; which++)
			{
				if ((int)which != cached && rt.hit_set_used[which] < serial && rt.hit_set_used[which] <= done)
					break;
			}
		}
		if (which == RT_BINDLESS_SETS)
		{
			uint32_t oldest = RT_BINDLESS_SETS;

			for (which = 0; which < RT_BINDLESS_SETS; which++)
			{
				if ((int)which != cached && rt.hit_set_used[which] < serial &&
					(oldest == RT_BINDLESS_SETS || rt.hit_set_used[which] < rt.hit_set_used[oldest]))
					oldest = which;
			}
			if (oldest == RT_BINDLESS_SETS)
			{
				if (rt.hit_current < 0)
					return VK_NULL_HANDLE;
				rt.hit_set_used[rt.hit_current] = serial;
				return rt.hit_sets[rt.hit_current];
			}
			xgpu_vulkan_wait(rt.hit_set_used[oldest]);
			which = oldest;
		}
		rt_hit_set_bindless_sync_all(rt.hit_sets[which], table_buf, skinned_buf, skinned_prev_buf,
			stand_in, cube_stand_in, 1);
		rt.hit_set_table[which] = table_buf;
		rt.hit_set_table_size[which] = table_size;
		rt.hit_set_skinned[which] = skinned_buf;
		rt.hit_set_skinned_size[which] = skinned_size;
		rt.hit_set_skinned_prev[which] = skinned_prev_buf;
		rt.hit_set_skinned_prev_size[which] = skinned_prev_size;
		rt.hit_set_ssbo_gen[which] = rt.hit_ssbo_generation;
		rt.hit_set_tex_gen[which] = rt.hit_tex_generation;
		rt.hit_set_versions[which] = rt.hit_version;
		rt.hit_set_used[which] = serial;
		if (rt.hit_parity_set[prev_p] == (int)which)
			rt.hit_parity_set[prev_p] = -1;
		rt.hit_parity_set[p] = (int)which;
		rt.hit_current = (int)which;
		return rt.hit_sets[which];
	}
}

static VkDescriptorSet rt_hit_set_legacy(uint64_t serial, VkImageView stand_in, VkImageView cube_stand_in)
{
	uint32_t p = rt.outs_parity, prev_p = p ^ 1u;
	VkDescriptorBufferInfo table, skinned, skinned_prev;
	VkDescriptorImageInfo images[RT_TEXTURE_SLOTS], gels[XGPU_VULKAN_RT_GELS];
	/* (the buffers' and the gels' writes, then a run of changed texture
	slots each: at most every other slot) */
	VkWriteDescriptorSet writes[4 + (RT_TEXTURE_SLOTS + 1u) / 2u];
	uint64_t done, since;
	uint32_t which, slot, count;

	if (rt.hit_current >= 0 && rt.hit_set_versions[rt.hit_current] == rt.hit_version)
	{
		rt.hit_set_used[rt.hit_current] = serial;
		return rt.hit_sets[rt.hit_current];
	}
	/* (the GPU's progress asked of the driver only here, where a set is
	written: every draw that reads the hits asks for the set, and the set
	kept is its usual answer) */
	done = xgpu_vulkan_completed();
	/* (one no work not yet done reads; none: the oldest waited for, an
	earlier submission's, never a set kept as it was: the table it names
	may have grown since and the old one be let go of once the GPU is done
	with the submissions that read it, so a later one must not; the last,
	as it was, where every other is this submission's, whose table is let
	go of after it) */
	for (which = 0; which < RT_HIT_SETS; which++)
	{
		if ((int)which != rt.hit_current && rt.hit_set_used[which] < serial && rt.hit_set_used[which] <= done)
			break;
	}
	if (which == RT_HIT_SETS)
	{
		uint32_t oldest = RT_HIT_SETS;

		for (which = 0; which < RT_HIT_SETS; which++)
		{
			if ((int)which != rt.hit_current && rt.hit_set_used[which] < serial &&
				(oldest == RT_HIT_SETS || rt.hit_set_used[which] < rt.hit_set_used[oldest]))
				oldest = which;
		}
		if (oldest == RT_HIT_SETS)
		{
			if (rt.hit_current < 0)
				return VK_NULL_HANDLE;
			rt.hit_set_used[rt.hit_current] = serial;
			return rt.hit_sets[rt.hit_current];
		}
		xgpu_vulkan_wait(rt.hit_set_used[oldest]);
		which = oldest;
	}
	memset(&table, 0, sizeof(table));
	table.buffer = rt.hit_buffer.buffer;
	table.range = VK_WHOLE_SIZE;
	memset(writes, 0, sizeof(writes));
	writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	writes[0].dstSet = rt.hit_sets[which];
	writes[0].dstBinding = 0;
	writes[0].descriptorCount = 1;
	writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	writes[0].pBufferInfo = &table;
	/* (the gels the lights project: lt/lt2_lights.glsl's lt2_gel_cubes) */
	for (slot = 0; slot < XGPU_VULKAN_RT_GELS; slot++)
	{
		gels[slot].sampler = rt.gel_sampler;
		gels[slot].imageView = slot && rt.cube_views[slot] ? rt.cube_views[slot] : cube_stand_in;
		gels[slot].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	}
	writes[1] = writes[0];
	writes[1].dstBinding = 4;
	writes[1].descriptorCount = XGPU_VULKAN_RT_GELS;
	writes[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	writes[1].pBufferInfo = NULL;
	writes[1].pImageInfo = gels;
	/* (the skinning's output, made again larger as it must be (its
	version then the set's); until it is made, a stand-in of no object's:
	lt/hit_skinned.glsl reads it only for an instance its scene record
	names skinned) */
	memset(&skinned, 0, sizeof(skinned));
	skinned.buffer = rt.outs[p].buffer ? rt.outs[p].buffer : rt.skin_stand_in.buffer;
	skinned.range = VK_WHOLE_SIZE;
	writes[2] = writes[0];
	writes[2].dstBinding = 2;
	writes[2].pBufferInfo = &skinned;
	memset(&skinned_prev, 0, sizeof(skinned_prev));
	skinned_prev.buffer = rt.outs[prev_p].buffer ? rt.outs[prev_p].buffer : rt.skin_stand_in.buffer;
	skinned_prev.range = VK_WHOLE_SIZE;
	writes[3] = writes[0];
	writes[3].dstBinding = 3;
	writes[3].pBufferInfo = &skinned_prev;
	count = 4;
	/* (the textures' array: only the slots whose view changed since this
	set was last written, each run of them one write; a set never written
	(version 0), or written before every slot changed, all of them. The
	other bindings are a few descriptors and are written each time) */
	since = rt.hit_set_versions[which];
	for (slot = 0; slot < RT_TEXTURE_SLOTS; slot++)
	{
		images[slot].sampler = rt.sampler;
		images[slot].imageView = rt.texture_views[slot] ? rt.texture_views[slot] : rt_slot_stand_in_view(slot, stand_in);
		images[slot].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		if (since && since >= rt.textures_all_version && since >= rt.texture_versions[slot])
			continue;
		if (count > 4 && writes[count - 1].dstArrayElement + writes[count - 1].descriptorCount == slot)
		{
			writes[count - 1].descriptorCount++;
			continue;
		}
		writes[count] = writes[1];
		writes[count].dstBinding = 1;
		writes[count].dstArrayElement = slot;
		writes[count].descriptorCount = 1;
		writes[count].pImageInfo = &images[slot];
		count++;
	}
	rt.update_sets(rt.device, count, writes, 0, NULL);
	rt.hit_set_versions[which] = rt.hit_version;
	rt.hit_set_used[which] = serial;
	rt.hit_current = (int)which;
	return rt.hit_sets[which];
}

VkDescriptorSet xgpu_vulkan_rt_hit_set(void)
{
	uint64_t serial = xgpu_vulkan_serial();
	VkImageView stand_in, cube_stand_in;

	if (!rt.ready || !rt.hit_pool)
		return VK_NULL_HANDLE;
	/* (a table and the stand-in made, so a set has something to name: here,
	not only as the scene's textures are found, which a frame with no scene
	never does; without a set every draw of display.ambient_occlusion
	"world" was dropped, the level's structure with them, until a scene was
	first built) */
	if (!rt.hit_buffer.buffer && !rt_hit_room(0))
		return VK_NULL_HANDLE;
	if (!rt_stand_in_make())
		return VK_NULL_HANDLE;
	if ((!rt.outs[0].buffer || !rt.outs[1].buffer) && !rt.skin_stand_in.buffer &&
		!rt_buffer_make(256u, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 0, &rt.skin_stand_in))
		return VK_NULL_HANDLE;
	stand_in = xgpu_vulkan_image_view(rt.stand_in);
	cube_stand_in = xgpu_vulkan_image_view(rt.cube_stand_in);
	if (!stand_in || !cube_stand_in || !rt.sampler || !rt.gel_sampler)
		return VK_NULL_HANDLE;
	if (rt.update_after_bind)
		return rt_hit_set_bindless(serial, stand_in, cube_stand_in);
	return rt_hit_set_legacy(serial, stand_in, cube_stand_in);
}

/* the hit sets' layout, pool and sets (FALSE: none can be made) */
static int rt_hit_sets_make(void)
{
	VkDescriptorSetLayoutBinding bindings[5];
	VkDescriptorBindingFlags binding_flags[5];
	VkDescriptorSetLayoutBindingFlagsCreateInfo binding_flags_info;
	VkDescriptorSetLayoutCreateInfo layout;
	VkDescriptorPoolSize sizes[2];
	VkDescriptorPoolCreateInfo pool;
	VkDescriptorSetLayout layouts[RT_HIT_SETS];
	VkDescriptorSetAllocateInfo allocate;
	uint32_t which, set_count;

	if (!rt.create_layout || !rt.destroy_layout || !rt.create_pool || !rt.destroy_pool || !rt.allocate_sets ||
		!rt.update_sets)
		return 0;
	set_count = rt.update_after_bind ? RT_BINDLESS_SETS : RT_HIT_SETS;
	memset(bindings, 0, sizeof(bindings));
	bindings[0].binding = 0;
	bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	bindings[0].descriptorCount = 1;
	/* (and the opacity micromaps' kernel's: rt_omm_make; vertex stage for lt2_visbuf.vert) */
	bindings[0].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT |
		VK_SHADER_STAGE_COMPUTE_BIT | rt.stages;
	bindings[1].binding = 1;
	bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	bindings[1].descriptorCount = RT_TEXTURE_SLOTS;
	bindings[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT | rt.stages;
	/* (the gels: lt/lt2_lights.glsl's) */
	bindings[2] = bindings[1];
	bindings[2].binding = 4;
	bindings[2].descriptorCount = XGPU_VULKAN_RT_GELS;
	/* (the skinning's output: current frame skinned vertices, lt/hit_skinned.glsl;
	vertex stage for lt2_visbuf.vert) */
	bindings[3] = bindings[0];
	bindings[3].binding = 2;
	/* (previous frame skinned vertices for motion vectors: hit_skinned_prev, binding 3;
	vertex stage for Mode 0 material_skinned.vert) */
	bindings[4] = bindings[0];
	bindings[4].binding = 3;
	bindings[4].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT |
		VK_SHADER_STAGE_COMPUTE_BIT | rt.stages;
	memset(&layout, 0, sizeof(layout));
	layout.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	layout.bindingCount = 5;
	layout.pBindings = bindings;
	if (rt.update_after_bind)
	{
		binding_flags[0] = 0;
		binding_flags[1] = VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT | VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT;
		binding_flags[2] = VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT | VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT;
		binding_flags[3] = 0;
		binding_flags[4] = 0;
		memset(&binding_flags_info, 0, sizeof(binding_flags_info));
		binding_flags_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO;
		binding_flags_info.bindingCount = 5;
		binding_flags_info.pBindingFlags = binding_flags;
		layout.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
		layout.pNext = &binding_flags_info;
	}
	if (rt.create_layout(rt.device, &layout, NULL, &rt.hit_layout) != VK_SUCCESS)
	{
		rt.hit_layout = VK_NULL_HANDLE;
		return 0;
	}
	sizes[0].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	sizes[0].descriptorCount = set_count * 3u;
	sizes[1].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	sizes[1].descriptorCount = set_count * (RT_TEXTURE_SLOTS + XGPU_VULKAN_RT_GELS);
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	if (rt.update_after_bind)
		pool.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
	pool.maxSets = set_count;
	pool.poolSizeCount = 2;
	pool.pPoolSizes = sizes;
	if (rt.create_pool(rt.device, &pool, NULL, &rt.hit_pool) != VK_SUCCESS)
	{
		rt.hit_pool = VK_NULL_HANDLE;
		return 0;
	}
	for (which = 0; which < set_count; which++)
		layouts[which] = rt.hit_layout;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocate.descriptorPool = rt.hit_pool;
	allocate.descriptorSetCount = set_count;
	allocate.pSetLayouts = layouts;
	if (rt.allocate_sets(rt.device, &allocate, rt.hit_sets) != VK_SUCCESS)
	{
		rt.destroy_pool(rt.device, rt.hit_pool, NULL);
		rt.hit_pool = VK_NULL_HANDLE;
		return 0;
	}
	rt.hit_current = -1;
	rt.hit_parity_set[0] = rt.hit_parity_set[1] = -1;
	if (rt.update_after_bind)
		host_logf(HOST_LOG_INFO, "vulkan: ray-traced hit table using bindless UPDATE_AFTER_BIND descriptors");
	return 1;
}


/* ---------- lightmap texture facts & size queries */

void xgpu_vulkan_rt_texture_facts(const uint32_t *pairs, uint32_t count)
{
	uint32_t index;

	if (!rt.ready || !pairs)
		return;
	for (index = 0; index < count && index < XGPU_WORLD_RT_TEXTURES; index++)
	{
		uint32_t slot = pairs[2u * index], size = pairs[2u * index + 1u];

		if (!slot || slot >= SCENE_TEXTURE_SLOTS)
			continue;
		rt.lightmap_sizes[slot] = size;
		if (rt.hit_words)
			rt_hit_write(SCENE_TEXTURE_AT + slot * SCENE_TEXTURE_WORDS + SCENE_TEXTURE_LIGHTMAP_SIZE, &size, 1);
	}
}

uint32_t xgpu_vulkan_rt_lightmap_size(uint32_t slot, uint32_t *width, uint32_t *height)
{
	uint32_t size = rt.ready && slot && slot < SCENE_TEXTURE_SLOTS ? rt.lightmap_sizes[slot] : 0u;

	if (width)
		*width = size & 0xFFFFu;
	if (height)
		*height = size >> 16;
	return size;
}

