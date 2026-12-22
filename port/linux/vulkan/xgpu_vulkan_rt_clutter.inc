/*
XGPU_VULKAN_RT_CLUTTER.INC

Included by xgpu_vulkan_rt.c:
  - Layer 1 & Layer 3: Host BSP terrain subdivision/displacement & 3D micro-clutter
  - Clutter prototype/material upload, base texture decoding, trail updates & mesh lifecycle (rt_terrain_*)
*/

/* ---------- Layer 1 & Layer 3: Host BSP terrain subdivision/displacement & 3D micro-clutter */

static uint32_t rt_terrain_alloc_words_cb(uint32_t count, void *ctx)
{
	(void)ctx;
	return rt_hit_room(count);
}

static void rt_terrain_write_words_cb(uint32_t at, const void *words, uint32_t count, void *ctx)
{
	(void)ctx;
	rt_hit_write(at, words, count);
}

static void rt_terrain_release_clutter_meshes(void)
{
	uint32_t p;

	for (p = 0u; p < XGPU_TERRAIN_CLUTTER_PROTO_COUNT; p++)
	{
		uint32_t mid = XGPU_TERRAIN_CLUTTER_MESH_BASE + p;
		if (mid < XGPU_STREAM_WORLD_AO_MESHES && rt.meshes[mid])
			xgpu_vulkan_rt_mesh_release(mid);
	}
	rt.clutter_inst_count = 0u;
	rt.clutter_built_count = 0u;
	rt.clutter_trail_active_word = 0u;
	rt.clutter_inst_gen++;
	rt.clutter_protos_uploaded = 0;
}

static int rt_terrain_guest_readable(uint32_t address, uint32_t size)
{
	uint64_t page = host_page_size();
	uint64_t first = address & ~(page - 1u);
	uint64_t last = ((uint64_t)address + size + page - 1u) & ~(page - 1u);

	if (!address || !size || last > 0xffffffffu)
		return 0;
#ifdef HALO_GUEST_BASE
	{
		uint32_t start, end;
		return host_memory_readable_extent(address, size, (uint32_t)first, (uint32_t)last, &start, &end) != 0;
	}
#else
	if ((uint64_t)address >= HALO_GUEST_WINDOW_BASE &&
		(uint64_t)address + size <= (uint64_t)HALO_GUEST_WINDOW_BASE + HALO_GUEST_WINDOW_SIZE)
		return 1;
	return host_low_owns(host_address((uint32_t)first), (size_t)(last - first)) != 0;
#endif
}

/* Lazily decode ground materials' stage0 base textures into CPU RGBA once per map so clutter placement
 * reads Halo's exact dirt-vs-grass alpha mask (e.g. bloodgulch_ground) and local ground RGB tint.
 * Deduplicates shared texture slots across ground materials within the current build pass. */
static void rt_terrain_decode_base_textures(void)
{
	struct rt_terrain_decoded_slot
	{
		uint32_t slot;
		uint32_t w;
		uint32_t h;
		const uint8_t *rgba;
		uint8_t *owned;
		int ok;
	};
	uint16_t mats[16];
	struct rt_terrain_decoded_slot cache[16];
	uint32_t count, i, cache_count = 0u;

	if (!rt.hit_words)
		return;
	count = xgpu_vulkan_terrain_missing_base_mats(mats, 16u);
	if (!count)
		return;
	if (count > 16u)
		count = 16u;
	for (i = 0u; i < count; i++)
	{
		uint16_t mat = mats[i];
		uint32_t slot, ev_bits, c;
		const struct xgpu_stream_texture_stage *stage;
		struct rt_terrain_decoded_slot *cached = NULL;
		int has_blend_a;

		if (mat >= XGPU_WORLD_RT_MATERIALS)
			continue;
		slot = rt.eval_slots[mat][XGPU_WORLD_RT_EVAL_MAP_BASE];
		if (!slot || slot >= RT_TEXTURE_SLOTS)
			continue;
		ev_bits = rt.hit_words[RT_HIT_EVAL + (uint32_t)mat * 32u + 1u];
		has_blend_a = (ev_bits & 48u) != 0u ? 1 : 0;

		for (c = 0u; c < cache_count; c++)
		{
			if (cache[c].slot == slot)
			{
				cached = &cache[c];
				break;
			}
		}
		if (cached)
		{
			if (cached->ok)
				xgpu_vulkan_terrain_set_base_tex(mat, cached->rgba, cached->w, cached->h, has_blend_a);
			continue;
		}

		cached = &cache[cache_count++];
		memset(cached, 0, sizeof(*cached));
		cached->slot = slot;

		stage = &rt.textures[slot];
		if (stage->source == XGPU_STREAM_SOURCE_NONE)
			continue;

		if (stage->source == XGPU_STREAM_SOURCE_TEXTURE)
		{
			const uint32_t *header;
			uint32_t data, format_word = stage->resource_format, size_word = stage->resource_size;
			uint32_t address;
			struct xgpu_texture_description desc;
			unsigned long level = 0ul, w, h, level_off, level_sz, px_count, p;
			int palettized;
			const D3DCOLOR *palette = NULL;
			DWORD *bgra;
			uint8_t *rgba;

			if (!stage->resource || !rt_terrain_guest_readable(stage->resource, 5u * sizeof(uint32_t)))
				continue;
			header = (const uint32_t *)host_pointer(stage->resource);
			if (!header)
				continue;
			data = header[1];
			xgpu_texture_describe(format_word, size_word, &desc);
			if (desc.cube_map || desc.depth > 1ul || !xgpu_texture_size_supported(&desc))
				continue;
			while (level + 1ul < desc.levels &&
				(xgpu_texture_level_dimension(desc.width, level) > 512ul ||
				 xgpu_texture_level_dimension(desc.height, level) > 512ul))
				level++;
			w = xgpu_texture_level_dimension(desc.width, level);
			h = xgpu_texture_level_dimension(desc.height, level);
			if (!w || !h || w > 512ul || h > 512ul)
				continue;
			level_off = xgpu_texture_level_offset(&desc, level);
			level_sz = xgpu_texture_level_size(&desc, level);
			address = HALO_GUEST_WINDOW_BASE | data;
			if (!level_sz || (uint64_t)address + level_off + level_sz >
				(uint64_t)HALO_GUEST_WINDOW_BASE + HALO_GUEST_WINDOW_SIZE)
				continue;

			palettized = ((format_word & D3DFORMAT_FORMAT_MASK) >> D3DFORMAT_FORMAT_SHIFT) == 0x0bu;
			if (palettized && stage->palette && rt_terrain_guest_readable(stage->palette, 256u * sizeof(D3DCOLOR)))
				palette = (const D3DCOLOR *)host_pointer(stage->palette);

			px_count = w * h;
			bgra = (DWORD *)malloc(px_count * sizeof(DWORD));
			rgba = (uint8_t *)malloc(px_count * 4u);
			if (bgra && rgba)
			{
				const unsigned char *src = (const unsigned char *)host_pointer(address + (uint32_t)level_off);
				int decoded = 0;

				if (src)
				{
					if (desc.compressed)
					{
						xgpu_texture_decode_dxt(&desc, level, src, bgra);
						decoded = 1;
					}
					else if (xgpu_texture_decode_level(&desc, level, src, palette, bgra))
					{
						decoded = 1;
					}
				}
				if (decoded)
				{
					uint8_t a_min = 255u, a_max = 0u;
					unsigned long grass_px = 0ul;

					for (p = 0ul; p < px_count; p++)
					{
						DWORD v = bgra[p];
						uint8_t a = (uint8_t)((v >> 24) & 0xFFu);
						rgba[p * 4u + 0u] = (uint8_t)((v >> 16) & 0xFFu);
						rgba[p * 4u + 1u] = (uint8_t)((v >> 8) & 0xFFu);
						rgba[p * 4u + 2u] = (uint8_t)(v & 0xFFu);
						rgba[p * 4u + 3u] = a;
						if (a < a_min) a_min = a;
						if (a > a_max) a_max = a;
						if (a < 180u) grass_px++;
					}
					host_logf(HOST_LOG_INFO,
						"vulkan: terrain base tex decoded mat=%u slot=%u %lux%lu blend=%d a=[%u..%u] grass_px=%.1f%%",
						mat, slot, w, h, has_blend_a, a_min, a_max,
						px_count ? (100.0 * (double)grass_px / (double)px_count) : 0.0);
					cached->w = (uint32_t)w;
					cached->h = (uint32_t)h;
					cached->rgba = rgba;
					cached->owned = rgba;
					cached->ok = 1;
					rgba = NULL;
					xgpu_vulkan_terrain_set_base_tex(mat, cached->rgba, cached->w, cached->h, has_blend_a);
				}
			}
			free(bgra);
			free(rgba);
		}
		else if (stage->source == XGPU_STREAM_SOURCE_IMAGE &&
			stage->resource_format != XGPU_STREAM_IMAGE_TEXELS &&
			stage->width > 0u && stage->height > 0u && stage->width <= 1024u && stage->height <= 1024u)
		{
			uint64_t bytes = (uint64_t)stage->width * (uint64_t)stage->height * 4u;
			if (stage->data && bytes <= 0xffffffffu && rt_terrain_guest_readable(stage->data, (uint32_t)bytes))
			{
				const uint8_t *src = (const uint8_t *)host_pointer(stage->data);
				if (src)
				{
					host_logf(HOST_LOG_INFO,
						"vulkan: terrain base img decoded mat=%u slot=%u %ux%u blend=%d",
						mat, slot, stage->width, stage->height, has_blend_a);
					cached->w = stage->width;
					cached->h = stage->height;
					cached->rgba = src;
					cached->ok = 1;
					xgpu_vulkan_terrain_set_base_tex(mat, cached->rgba, cached->w, cached->h, has_blend_a);
				}
			}
		}
	}
	for (i = 0u; i < cache_count; i++)
		free(cache[i].owned);
}

static void rt_terrain_upload_clutter_materials(uint32_t biome)
{
	uint32_t hit_mats[XGPU_TERRAIN_CLUTTER_MAT_COUNT][16];
	uint32_t hit_evals[XGPU_TERRAIN_CLUTTER_MAT_COUNT][32];
	uint32_t pt_mats[XGPU_TERRAIN_CLUTTER_MAT_COUNT][16];
	uint32_t k;

	if (!rt.hit_words)
		return;
	xgpu_vulkan_terrain_clutter_material_defs(biome, hit_mats, hit_evals, pt_mats);
	for (k = 0u; k < XGPU_TERRAIN_CLUTTER_MAT_COUNT; k++)
	{
		uint32_t mid = XGPU_TERRAIN_CLUTTER_MAT_BASE + k;
		struct xgpu_world_rt_material_eval ev_def;
		struct xgpu_pbr_material pbr;
		float rough = 0.5f, refl = 0.04f;
		float r, g, b;
		uint32_t surf, flags;

		if (mid >= XGPU_WORLD_RT_MATERIALS)
			continue;
		rt.hit_materials[mid] = 1u;
		rt_hit_write(RT_HIT_MATERIAL + mid * 16u, hit_mats[k], 16u);
		memcpy(&rt.materials_kept[mid], hit_mats[k], sizeof(rt.materials_kept[mid]));
		rt_hit_write(RT_HIT_EVAL + mid * 32u, hit_evals[k], 32u);

		memcpy(&ev_def, hit_evals[k], sizeof(ev_def));
		memcpy(&rough, &pt_mats[k][1], sizeof(rough));
		memcpy(&refl, &pt_mats[k][5], sizeof(refl));
		if (mid == XGPU_TERRAIN_CLUTTER_MAT_GRASS)
		{
			if (rough < 0.50f)
				rough = 0.50f;
			if (refl > 0.028f)
				refl = 0.028f;
		}
		r = powf((float)((ev_def.material_color >> 16u) & 0xFFu) * (1.0f / 255.0f), 2.2f);
		g = powf((float)((ev_def.material_color >> 8u) & 0xFFu) * (1.0f / 255.0f), 2.2f);
		b = powf((float)(ev_def.material_color & 0xFFu) * (1.0f / 255.0f), 2.2f);

		memset(&pbr, 0, sizeof(pbr));
		surf = (mid == XGPU_TERRAIN_CLUTTER_MAT_GRASS) ? PBR_SURF_FOLIAGE_THIN : PBR_SURF_OPAQUE;
		flags = PBR_MAT_VALID | PBR_MAT_INSTANCE_TINT | PBR_MAT_HAS_SPECULAR |
			PBR_MAT_HAS_CURATED_ROUGH | PBR_MAT_HAS_CURATED_REFL | PBR_MAT_CAN_SHARC_CACHE;
		if (mid == XGPU_TERRAIN_CLUTTER_MAT_GRASS)
			flags |= PBR_MAT_FOLIAGE | PBR_MAT_TWO_SIDED;
		pbr.header =
			((PBR_DOMAIN_CLUTTER & PBR_HDR_DOMAIN_MASK) << PBR_HDR_DOMAIN_SHIFT) |
			((surf & PBR_HDR_SURF_MASK) << PBR_HDR_SURF_SHIFT);
		pbr.flags = flags;
		pbr.f0_perp_rg = rt_half(refl) | (rt_half(refl) << 16u);
		pbr.f0_perp_b_rough = rt_half(refl) | (rt_half(rough) << 16u);
		pbr.f0_para_rg = rt_half(refl) | (rt_half(refl) << 16u);
		pbr.f0_para_b_cube_r = rt_half(refl) | (rt_half(0.0f) << 16u);
		pbr.curated_rr = rt_half(rough) | (rt_half(refl) << 16u);
		pbr.base_tint_rg = rt_half(r) | (rt_half(g) << 16u);
		pbr.base_tint_b_ior = rt_half(b) | (rt_half(1.5f) << 16u);
		pbr.uv_scale_0[0] = pbr.uv_scale_0[1] = 1.0f;
		pbr.uv_scale_1[0] = pbr.uv_scale_1[1] = 1.0f;
		pbr.uv_scale_2[0] = pbr.uv_scale_2[1] = 1.0f;
		pbr.uv_scale_3[0] = pbr.uv_scale_3[1] = 1.0f;
		pbr.uv_scale_4 = 1.0f;
		pbr.emit_rad_b_scale = rt_half(0.0f) | (rt_half(1.0f) << 16u);
		pbr.relief_ao_cutoff = rt_half(0.0f) | (rt_half(127.0f / 255.0f) << 16u);
		pbr.coat_bump_scale = rt_half(0.0f) | (rt_half(1.0f) << 16u);
		xgpu_vulkan_lt2_materials_set_synthetic(mid, &pbr);
	}
	rt.clutter_mat_biome = biome;
	rt.clutter_mat_uploaded = 1;
}

static uint32_t rt_clutter_hash_u32(uint32_t x)
{
	x ^= x >> 16u;
	x *= 0x7feb352du;
	x ^= x >> 15u;
	x *= 0x846ca68bu;
	x ^= x >> 16u;
	return x;
}

static float rt_clutter_clampf(float x, float lo, float hi)
{
	return x < lo ? lo : (x > hi ? hi : x);
}

static uint32_t rt_clutter_encode_oct16(float nx, float ny, float nz)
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
	ox = rt_clutter_clampf(ox, -1.0f, 1.0f);
	oy = rt_clutter_clampf(oy, -1.0f, 1.0f);
	return ((uint32_t)(uint16_t)(int16_t)lrintf(ox * 32767.0f)) |
		(((uint32_t)(uint16_t)(int16_t)lrintf(oy * 32767.0f)) << 16u);
}

static uint32_t rt_clutter_pack_unorm2x16(float a, float b)
{
	uint32_t qa = (uint32_t)lrintf(rt_clutter_clampf(a, 0.0f, 1.0f) * 65535.0f);
	uint32_t qb = (uint32_t)lrintf(rt_clutter_clampf(b, 0.0f, 1.0f) * 65535.0f);
	return (qa & 0xFFFFu) | ((qb & 0xFFFFu) << 16u);
}

/* Wave 56B: Rebuild proto 3 (LOD2 far meadow grass mat, 49..146 m) as a sleek, asymmetric
 * 3-subpatch wind-swept Halo 1 emerald meadow mat (8 tapered arching ribbons = 24 tris / 40 verts)
 * with deep root AO and slenderer graceful silhouettes (zero chunky banana-leaf slabs!). */
static void rt_terrain_rebuild_macro_tuft_proto(uint32_t biome,
	struct xgpu_terrain_clutter_chunk_mesh *dst)
{
	static const float t_prof[5]   = { 0.0f, 0.0f, 0.54f, 0.54f, 1.0f };
	static const float s_prof[5]   = { -1.0f, 1.0f, -1.0f, 1.0f, 0.0f };
	static const float w_prof[5]   = { 0.92f, 0.92f, 0.56f, 0.56f, 0.0f };
	static const float lum_prof[5] = { 0.24f, 0.24f, 0.86f, 0.86f, 1.06f };
	static const uint8_t btri[3][3] = {
		{ 0u, 1u, 2u }, { 1u, 3u, 2u }, { 2u, 3u, 4u }
	};
	/* 3 asymmetric sub-patch hubs spanning the wide mat footprint (breaks radial cabbage symmetry) */
	static const float hub_xy[3][2] = {
		{ -0.44f, -0.22f },
		{  0.48f, -0.14f },
		{ -0.06f,  0.46f }
	};
	static const float hub_h[3] = { 0.94f, 1.08f, 0.86f };
	static const uint8_t rib_hub[8] = { 0u, 0u, 0u, 1u, 1u, 1u, 2u, 2u };
	const uint32_t NUM_RIBBONS = 8u;
	const uint32_t vcount = NUM_RIBBONS * 5u;
	const uint32_t tcount = NUM_RIBBONS * 3u;
	float *pos;
	struct xgpu_terrain_rt_vertex *attrs;
	uint32_t *idx;
	uint16_t *mats;
	uint32_t *fnorms;
	float base_r, base_g, base_b, dry_base, footprint_r, h_min, h_span;
	float lo[3], hi[3], ctr[3], r2 = 0.0f;
	uint32_t seed, b, v, t;

	if (!dst || dst->tri_count == 0u)
		return;
	if (biome == XGPU_SCENERY_ROCK_SNOW || biome == XGPU_SCENERY_ROCK_VOLCANIC)
		return;

	pos = (float *)malloc((size_t)vcount * 3u * sizeof(float));
	attrs = (struct xgpu_terrain_rt_vertex *)malloc((size_t)vcount * sizeof(*attrs));
	idx = (uint32_t *)malloc((size_t)tcount * 3u * sizeof(uint32_t));
	mats = (uint16_t *)malloc((size_t)tcount * sizeof(uint16_t));
	fnorms = (uint32_t *)malloc((size_t)tcount * sizeof(uint32_t));
	if (!pos || !attrs || !idx || !mats || !fnorms)
	{
		free(pos);
		free(attrs);
		free(idx);
		free(mats);
		free(fnorms);
		return;
	}

	/* Classic Halo 1 deep emerald-forest chlorophyll palette (rich green body, low blue, restrained straw) */
	if (biome == XGPU_SCENERY_ROCK_FOREST)
	{
		base_r = 0.048f; base_g = 0.175f; base_b = 0.028f;
		dry_base = 0.05f; footprint_r = 0.50f; h_min = 0.078f; h_span = 0.052f;
		seed = 0x7d8e9fa2u;
	}
	else if (biome == XGPU_SCENERY_ROCK_BEACH)
	{
		base_r = 0.062f; base_g = 0.178f; base_b = 0.032f;
		dry_base = 0.10f; footprint_r = 0.48f; h_min = 0.072f; h_span = 0.048f;
		seed = 0x7d8e9fa0u;
	}
	else /* BIOME_DESERT (Blood Gulch lush canyon emerald turf) */
	{
		base_r = 0.066f; base_g = 0.168f; base_b = 0.028f;
		dry_base = 0.12f; footprint_r = 0.46f; h_min = 0.060f; h_span = 0.042f;
		seed = 0x7d8e9fa1u;
	}

	for (b = 0u; b < NUM_RIBBONS; b++)
	{
		uint32_t bs = rt_clutter_hash_u32(seed ^ (b * 0x9e3779b1u + 0x243f6a88u));
		float r0 = (float)(bs & 0xFFFFu) * (1.0f / 65535.0f);
		float r1 = (float)((bs >> 16u) & 0xFFFFu) * (1.0f / 65535.0f);
		uint32_t bs2 = rt_clutter_hash_u32(bs ^ 0x85ebca6bu);
		float r2 = (float)(bs2 & 0xFFFFu) * (1.0f / 65535.0f);
		float r3 = (float)((bs2 >> 16u) & 0xFFFFu) * (1.0f / 65535.0f);
		uint32_t bs3 = rt_clutter_hash_u32(bs2 ^ 0xc2b2ae35u);
		float r4 = (float)(bs3 & 0xFFFFu) * (1.0f / 65535.0f);
		float r5 = (float)((bs3 >> 16u) & 0xFFFFu) * (1.0f / 65535.0f);
		uint32_t hi_idx = (uint32_t)rib_hub[b];
		float blade_rank = 0.08f + 0.90f * r4;

		/* Asymmetric sub-patch root placement across the wide mat (no central starburst hub) */
		float sub_ang = (float)b * 2.39996323f + (r0 - 0.5f) * 1.10f;
		float sub_r = footprint_r * (0.14f + 0.34f * sqrtf(r1));
		float root_lx = hub_xy[hi_idx][0] * footprint_r + cosf(sub_ang) * sub_r;
		float root_ly = hub_xy[hi_idx][1] * footprint_r + sinf(sub_ang) * sub_r;
		float rad_u = rt_clutter_clampf(sqrtf(root_lx * root_lx + root_ly * root_ly) / footprint_r, 0.0f, 1.25f);

		/* Sweeping wind-combed flow axis (+X local with organic +/-36 deg natural splay) */
		float phi = (r0 - 0.5f) * 1.26f + ((b & 1u) ? 0.24f : -0.20f) + 0.18f * (float)hi_idx;
		float cphi = cosf(phi), sphi = sinf(phi);
		float rt_x = -sphi, rt_y = cphi;

		float bh = (h_min + h_span * r2) * hub_h[hi_idx] * (1.0f - 0.14f * rad_u);
		float bw = 0.022f + 0.012f * r3;
		float dry = rt_clutter_clampf(dry_base * (0.40f + 0.75f * r5), 0.0f, 0.38f);
		float droop = 0.26f + 0.26f * r5;
		float lean_mag = 0.58f + 0.40f * r1;
		float lean_lx = bh * (cphi * lean_mag + 0.26f);
		float lean_ly = bh * (sphi * lean_mag + 0.08f * (r3 - 0.5f));
		float twist = (r3 - 0.5f) * 0.55f;

		float var_shade = 0.84f + 0.28f * r1;
		float gr_r = base_r * var_shade;
		float gr_g = base_g * var_shade;
		float gr_b = base_b * var_shade;
		float straw_val = 0.84f + 0.22f * r2;
		float st_r = 0.265f * straw_val;
		float st_g = 0.205f * straw_val;
		float st_b = 0.052f * straw_val;
		uint32_t base_v = b * 5u;
		uint32_t k, ti;

		for (k = 0u; k < 5u; k++)
		{
			float tv = t_prof[k];
			float side = s_prof[k];
			float curve = tv * tv * 0.62f + tv * 0.38f;
			float w_t = bw * side * w_prof[k];
			float lx = root_lx + lean_lx * curve + (rt_x + cphi * twist * tv) * w_t;
			float ly = root_ly + lean_ly * curve + (rt_y + sphi * twist * tv) * w_t;
			/* Deep root burial + gentle outer dish drop so wide mats hug 35-50 deg hills flush */
			float lz_base = -0.0240f - 0.0140f * rad_u * rad_u;
			float lz = lz_base + bh * (1.24f * tv - 0.28f * tv * tv - 0.56f * droop * tv * tv * tv);
			float dry_w = dry * (0.36f + 0.64f * tv);
			float lum = lum_prof[k];
			float cr = rt_clutter_clampf((gr_r * (1.0f - dry_w) + st_r * dry_w) * lum, 0.010f, 0.72f);
			float cg = rt_clutter_clampf((gr_g * (1.0f - dry_w) + st_g * dry_w) * lum, 0.016f, 0.72f);
			float cb_c = rt_clutter_clampf((gr_b * (1.0f - dry_w) + st_b * dry_w) * lum, 0.006f, 0.64f);
			float lat_x = rt_x + cphi * twist * tv;
			float lat_y = rt_y + sphi * twist * tv;
			float lat_s = (side < -0.5f) ? -1.0f : 1.0f;
			float sx = lat_x * lat_s;
			float sy = lat_y * lat_s;
			float slen = sqrtf(sx * sx + sy * sy);
			float nw[3], tw[3], nlen;
			struct xgpu_terrain_rt_vertex *a;

			if (tv > 0.0f && lz < 0.0025f)
				lz = 0.0025f;

			pos[(base_v + k) * 3u + 0u] = lx;
			pos[(base_v + k) * 3u + 1u] = ly;
			pos[(base_v + k) * 3u + 2u] = lz;

			if (slen > 1.0e-8f) { tw[0] = sx / slen; tw[1] = sy / slen; tw[2] = 0.0f; }
			else { tw[0] = 1.0f; tw[1] = 0.0f; tw[2] = 0.0f; }

			/* Terrain-hugging upward meadow normal + transverse cross-blade cylindrical rounding */
			nw[0] = cphi * (0.30f - 0.12f * tv) + tw[0] * (0.24f * (1.0f - 0.50f * tv));
			nw[1] = sphi * (0.30f - 0.12f * tv) + tw[1] * (0.24f * (1.0f - 0.50f * tv));
			nw[2] = 0.78f + 0.14f * tv;
			nlen = sqrtf(nw[0] * nw[0] + nw[1] * nw[1] + nw[2] * nw[2]);
			if (nlen > 1.0e-8f) { nw[0] /= nlen; nw[1] /= nlen; nw[2] /= nlen; }
			else { nw[0] = 0.0f; nw[1] = 0.0f; nw[2] = 1.0f; }

			a = &attrs[base_v + k];
			a->uv[0] = tv;
			a->uv[1] = dry;
			a->normal = rt_clutter_encode_oct16(nw[0], nw[1], nw[2]);
			a->tangent = rt_clutter_encode_oct16(tw[0], tw[1], tw[2]);
			a->lightmap_uv = rt_clutter_pack_unorm2x16(cr, cg);
			a->flags = rt_clutter_pack_unorm2x16(cb_c, blade_rank);
		}

		for (ti = 0u; ti < 3u; ti++)
		{
			uint32_t idx_t = b * 3u + ti;
			idx[idx_t * 3u + 0u] = base_v + (uint32_t)btri[ti][0];
			idx[idx_t * 3u + 1u] = base_v + (uint32_t)btri[ti][1];
			idx[idx_t * 3u + 2u] = base_v + (uint32_t)btri[ti][2];
			mats[idx_t] = XGPU_TERRAIN_CLUTTER_MAT_GRASS;
		}
	}

	lo[0] = lo[1] = lo[2] = 1.0e30f;
	hi[0] = hi[1] = hi[2] = -1.0e30f;
	for (v = 0u; v < vcount; v++)
	{
		const float *p = &pos[v * 3u];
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
	for (v = 0u; v < vcount; v++)
	{
		float dx = pos[v * 3u + 0u] - ctr[0];
		float dy = pos[v * 3u + 1u] - ctr[1];
		float dz = pos[v * 3u + 2u] - ctr[2];
		float d2 = dx * dx + dy * dy + dz * dz;
		if (d2 > r2)
			r2 = d2;
	}
	for (t = 0u; t < tcount; t++)
	{
		uint32_t i0 = idx[t * 3u + 0u];
		uint32_t i1 = idx[t * 3u + 1u];
		uint32_t i2 = idx[t * 3u + 2u];
		const float *p0 = &pos[i0 * 3u];
		const float *p1 = &pos[i1 * 3u];
		const float *p2 = &pos[i2 * 3u];
		float e1x = p1[0] - p0[0], e1y = p1[1] - p0[1], e1z = p1[2] - p0[2];
		float e2x = p2[0] - p0[0], e2y = p2[1] - p0[1], e2z = p2[2] - p0[2];
		float fx = e1y * e2z - e1z * e2y;
		float fy = e1z * e2x - e1x * e2z;
		float fz = e1x * e2y - e1y * e2x;
		float f2 = fx * fx + fy * fy + fz * fz;
		if (f2 > 1.0e-20f)
		{
			float inv = 1.0f / sqrtf(f2);
			if (fz < 0.0f) { fx = -fx; fy = -fy; fz = -fz; }
			fnorms[t] = rt_clutter_encode_oct16(fx * inv, fy * inv, fz * inv);
		}
		else
		{
			fnorms[t] = attrs[i0].normal;
		}
	}

	free(dst->positions);
	free(dst->attrs);
	free(dst->indices);
	free(dst->tri_materials);
	free(dst->face_normals);
	dst->positions = pos;
	dst->attrs = attrs;
	dst->indices = idx;
	dst->tri_materials = mats;
	dst->face_normals = fnorms;
	dst->vertex_count = vcount;
	dst->tri_count = tcount;
	dst->centre[0] = ctr[0];
	dst->centre[1] = ctr[1];
	dst->centre[2] = ctr[2];
	dst->radius = sqrtf(r2);
}

/* Build & upload all 12 static micro-clutter prototypes ONCE per BSP into HitTable for Mode 0
 * hardware-instanced G-buffer rasterization (NOT added to RT BLAS/TLAS -> zero BLAS build/VRAM
 * overhead and zero grass BLAS traversal cost on secondary/shadow rays!). */
static int rt_terrain_upload_prototypes(uint32_t biome)
{
	struct xgpu_terrain_clutter_chunk_mesh protos[XGPU_TERRAIN_CLUTTER_PROTO_COUNT];
	uint32_t p, total_tris = 0u, total_verts = 0u, total_words = 0u;

	if (!rt.ready || !rt.hit_words)
		return 0;
	if (!xgpu_terrain_build_prototypes(biome, protos))
		return 0;

	/* Replace proto 3 starburst with Wave 53.5B wide low-profile asymmetric wild meadow mat */
	rt_terrain_rebuild_macro_tuft_proto(biome, &protos[3]);

	rt_terrain_release_clutter_meshes();

	for (p = 0u; p < XGPU_TERRAIN_CLUTTER_PROTO_COUNT; p++)
	{
		const struct xgpu_terrain_clutter_chunk_mesh *chunk = &protos[p];
		uint32_t mesh_id = XGPU_TERRAIN_CLUTTER_MESH_BASE + p;
		uint32_t tri_count, vert_count, mat_words, words_need;
		uint32_t corners_at, attrs_at, mats_at, pos_at;
		struct xgpu_terrain_clutter_proto_draw pdraw;

		if (!chunk->tri_count || !chunk->vertex_count || mesh_id >= XGPU_STREAM_WORLD_AO_MESHES)
			continue;
		tri_count = chunk->tri_count;
		vert_count = chunk->vertex_count;
		mat_words = (tri_count + 1u) / 2u;
		words_need = tri_count * 3u + vert_count * 6u + mat_words + vert_count * 3u;
		corners_at = rt_hit_room(words_need);
		if (!corners_at)
			break;

		attrs_at = corners_at + tri_count * 3u;
		mats_at = attrs_at + vert_count * 6u;
		pos_at = mats_at + mat_words;

		rt_hit_write(corners_at, chunk->indices, tri_count * 3u);
		rt_hit_write(attrs_at, chunk->attrs, vert_count * 6u);
		rt_hit_write(mats_at, chunk->tri_materials, tri_count / 2u);
		if (tri_count & 1u)
		{
			uint32_t last = chunk->tri_materials[tri_count - 1u];
			rt_hit_write(mats_at + tri_count / 2u, &last, 1u);
		}
		rt_hit_write(pos_at, chunk->positions, vert_count * 3u);

		memset(&pdraw, 0, sizeof(pdraw));
		pdraw.mesh_id = mesh_id;
		pdraw.corners_word = corners_at;
		pdraw.positions_word = pos_at;
		pdraw.attributes_word = attrs_at;
		pdraw.materials_word = mats_at;
		pdraw.tri_count = tri_count;
		pdraw.local_radius = chunk->radius;
		xgpu_vulkan_terrain_publish_proto(p, &pdraw, biome);

		total_tris += tri_count;
		total_verts += vert_count;
		total_words += words_need;
	}

	xgpu_terrain_prototypes_free(protos);
	rt.clutter_proto_biome = biome;
	rt.clutter_protos_uploaded = 1;
	host_logf(HOST_LOG_INFO,
		"vulkan: terrain clutter prototypes built once (raster-only, biome=%u): %u protos, %u tris, %u verts, %.2f MB HitTable",
		biome, XGPU_TERRAIN_CLUTTER_PROTO_COUNT, total_tris, total_verts,
		(double)total_words * 4.0 / (1024.0 * 1024.0));
	return 1;
}

/* Live per-frame camera eye & up to 4 dynamic grass-bending spheres populated from Phase 1A's
 * ground-truth physics feed (xgpu_vulkan_sim_world_get: exact FOOT, WHEEL, HOVER_JET, CHASSIS,
 * BLAST positions), with a safe dynamic-BLAS fallback when sim_count == 0 (legacy replays). */
void xgpu_vulkan_rt_clutter_frame_info(float out_eye[3], float out_bend_spheres[4][4])
{
	struct xgpu_world_rt_sim_agent sim_agents[XGPU_WORLD_RT_SIM_AGENTS];
	uint32_t sim_count;

	if (out_eye)
		memset(out_eye, 0, sizeof(float) * 3u);
	if (out_bend_spheres)
		memset(out_bend_spheres, 0, sizeof(float) * 16u);
	if (!rt.ready || !rt.eye_valid)
		return;
	if (out_eye)
	{
		out_eye[0] = rt.eye[0];
		out_eye[1] = rt.eye[1];
		out_eye[2] = rt.eye[2];
	}
	if (!out_bend_spheres)
		return;

	sim_count = xgpu_vulkan_sim_world_get(sim_agents, XGPU_WORLD_RT_SIM_AGENTS);
	if (sim_count > 0u)
	{
		struct
		{
			float score;
			float sphere[4];
		} chosen[4];
		uint32_t chosen_count = 0u, i, k;

		for (i = 0u; i < sim_count; i++)
		{
			const struct xgpu_world_rt_sim_agent *a = &sim_agents[i];
			float cx, cy, cz, bend_r, dx, dy, dist2, score;
			int grounded = (a->flags & XGPU_WORLD_RT_SIM_AGENT_FLAG_GROUNDED) != 0u;

			if (a->kind == XGPU_WORLD_RT_SIM_AGENT_PROJECTILE)
				continue;
			if (a->kind == XGPU_WORLD_RT_SIM_AGENT_FOOT ||
				a->kind == XGPU_WORLD_RT_SIM_AGENT_WHEEL ||
				a->kind == XGPU_WORLD_RT_SIM_AGENT_CHASSIS)
			{
				if (!grounded && a->height > 0.60f)
					continue;
			}
			else if (a->kind == XGPU_WORLD_RT_SIM_AGENT_HOVER_JET)
			{
				if (a->height > 2.40f)
					continue;
			}
			else if (a->kind != XGPU_WORLD_RT_SIM_AGENT_BLAST)
			{
				continue;
			}

			cx = a->pos[0];
			cy = a->pos[1];
			cz = a->pos[2];
			if (a->kind == XGPU_WORLD_RT_SIM_AGENT_HOVER_JET && a->height > 0.0f)
				cz -= (a->height < 2.2f ? a->height : 2.2f);
			if (!isfinite(cx) || !isfinite(cy) || !isfinite(cz))
				continue;

			dx = cx - rt.eye[0];
			dy = cy - rt.eye[1];
			dist2 = dx * dx + dy * dy;
			if (dist2 > 18.0f * 18.0f || fabsf(cz - rt.eye[2]) > 5.0f)
				continue;

			bend_r = a->radius > 0.14f ? a->radius : 0.28f;
			if (a->kind == XGPU_WORLD_RT_SIM_AGENT_FOOT)
			{
				bend_r *= 1.35f;
				if (bend_r < 0.28f) bend_r = 0.28f;
				if (bend_r > 0.55f) bend_r = 0.55f;
			}
			else if (a->kind == XGPU_WORLD_RT_SIM_AGENT_WHEEL)
			{
				bend_r *= 1.30f;
				if (bend_r < 0.28f) bend_r = 0.28f;
				if (bend_r > 0.58f) bend_r = 0.58f;
			}
			else if (a->kind == XGPU_WORLD_RT_SIM_AGENT_HOVER_JET)
			{
				bend_r *= 1.35f;
				if (bend_r < 0.80f) bend_r = 0.80f;
				if (bend_r > 1.80f) bend_r = 1.80f;
			}
			else if (a->kind == XGPU_WORLD_RT_SIM_AGENT_CHASSIS)
			{
				bend_r *= 1.05f;
				if (bend_r < 0.50f) bend_r = 0.50f;
				if (bend_r > 1.50f) bend_r = 1.50f;
			}
			else /* BLAST */
			{
				bend_r *= 1.15f;
				if (bend_r < 1.00f) bend_r = 1.00f;
				if (bend_r > 3.20f) bend_r = 3.20f;
			}

			/* Rank closer ground-contact agents first; slight bias toward direct wheels/hover jets/local player */
			score = dist2;
			if (a->kind == XGPU_WORLD_RT_SIM_AGENT_CHASSIS)
				score += 0.60f;
			else if ((a->flags & XGPU_WORLD_RT_SIM_AGENT_FLAG_LOCAL_PLAYER) != 0u)
				score *= 0.65f;

			/* Deduplicate tightly overlapping spheres (e.g. chassis over wheel/foot): keep larger radius */
			for (k = 0u; k < chosen_count; k++)
			{
				float ex = cx - chosen[k].sphere[0];
				float ey = cy - chosen[k].sphere[1];
				float ez = cz - chosen[k].sphere[2];
				if (ex * ex + ey * ey + ez * ez < 0.22f * 0.22f)
				{
					if (bend_r > chosen[k].sphere[3])
					{
						chosen[k].sphere[0] = cx;
						chosen[k].sphere[1] = cy;
						chosen[k].sphere[2] = cz;
						chosen[k].sphere[3] = bend_r;
						if (score < chosen[k].score)
							chosen[k].score = score;
					}
					break;
				}
			}
			if (k < chosen_count)
				continue;

			if (chosen_count < 4u)
			{
				k = chosen_count++;
			}
			else
			{
				uint32_t worst = 0u;
				for (k = 1u; k < 4u; k++)
				{
					if (chosen[k].score > chosen[worst].score)
						worst = k;
				}
				if (score >= chosen[worst].score)
					continue;
				k = worst;
			}
			chosen[k].score = score;
			chosen[k].sphere[0] = cx;
			chosen[k].sphere[1] = cy;
			chosen[k].sphere[2] = cz;
			chosen[k].sphere[3] = bend_r;
		}
		for (k = 0u; k < chosen_count; k++)
			memcpy(out_bend_spheres[k], chosen[k].sphere, sizeof(float) * 4u);
		return;
	}

	/* Safe fallback when sim_world has 0 agents (legacy recordings without XGPU_WORLD_AO_MESH_SIM_AGENTS) */
	{
		struct
		{
			uint32_t key;
			float dist2;
			float sphere[4];
		} best[3];
		uint32_t best_count = 0u, index, k;

		/* Sphere 0: Player boots (Chief eye is ~0.62 wu above ground) */
		out_bend_spheres[0][0] = rt.eye[0];
		out_bend_spheres[0][1] = rt.eye[1];
		out_bend_spheres[0][2] = rt.eye[2] - 0.55f;
		out_bend_spheres[0][3] = 0.42f;

		/* Spheres 1..3: Up to 3 nearest dynamic vehicles/bipeds within 16 wu (~49m) */
		for (index = 0u; index < rt.given_count && index < XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM; index++)
		{
			const struct xgpu_world_ao_instance *given = &rt.given[index];
			const struct rt_mesh *mesh;
			int is_dynamic = 0;
			float col2_max = 0.0f, rad, bend_r, cx, cy, cz, dx, dy, dist2;
			uint32_t key;
			int c;

			if (given->kind != XGPU_WORLD_AO_INSTANCE_OBJECT && given->kind != XGPU_WORLD_AO_INSTANCE_PLAYER)
				continue;
			if (given->pad & XGPU_WORLD_AO_INSTANCE_GLASS)
				continue;
			if (given->mesh >= XGPU_STREAM_WORLD_AO_MESHES)
				continue;
			mesh = rt.meshes[given->mesh];
			if (!mesh || !(mesh->radius > 0.05f))
				continue;

			if (mesh->skinned || given->kind == XGPU_WORLD_AO_INSTANCE_PLAYER || rt.built_flags[index] != 0u)
				is_dynamic = 1;
			else if (rt.facts_known && rt.facts && index < rt.facts_capacity &&
				!(rt.facts[index][1] & XGPU_WORLD_RT_FACT_STILL))
				is_dynamic = 1;
			if (!is_dynamic)
				continue;

			for (c = 0; c < 3; c++)
			{
				float col2 = given->transform[0][c] * given->transform[0][c] +
					given->transform[1][c] * given->transform[1][c] +
					given->transform[2][c] * given->transform[2][c];
				if (col2 > col2_max)
					col2_max = col2;
			}
			rad = mesh->radius * sqrtf(col2_max > 1.0e-6f ? col2_max : 1.0f);
			if (rad < 0.18f || rad > 2.20f)
				continue;

			cx = given->transform[0][0] * mesh->centre[0] + given->transform[0][1] * mesh->centre[1] +
				given->transform[0][2] * mesh->centre[2] + given->transform[0][3];
			cy = given->transform[1][0] * mesh->centre[0] + given->transform[1][1] * mesh->centre[1] +
				given->transform[1][2] * mesh->centre[2] + given->transform[1][3];
			cz = given->transform[2][0] * mesh->centre[0] + given->transform[2][1] * mesh->centre[1] +
				given->transform[2][2] * mesh->centre[2] + given->transform[2][3];
			if (!isfinite(cx) || !isfinite(cy) || !isfinite(cz))
				continue;

			dx = cx - rt.eye[0];
			dy = cy - rt.eye[1];
			dist2 = dx * dx + dy * dy;
			if (dist2 > 16.0f * 16.0f || fabsf(cz - rt.eye[2]) > 4.5f)
				continue;
			/* Skip local player's own small shadow body (already covered by Sphere 0),
			 * while keeping larger vehicles (e.g. Warthog the player is driving!). */
			if (dist2 < 0.35f * 0.35f && rad < 0.55f)
				continue;

			bend_r = rad * 0.95f;
			if (bend_r < 0.32f) bend_r = 0.32f;
			if (bend_r > 1.35f) bend_r = 1.35f;
			cz -= rad * 0.35f;

			key = (rt.facts_known && rt.facts && index < rt.facts_capacity && rt.facts[index][0] != 0xFFFFFFFFu) ?
				rt.facts[index][0] : (0x80000000u | (given->owner & 0xFFFFu));

			/* Deduplicate multi-part objects (e.g. Warthog wheels/turret/chassis): keep largest part */
			for (k = 0u; k < best_count; k++)
			{
				if (best[k].key == key)
				{
					if (bend_r > best[k].sphere[3])
					{
						best[k].dist2 = dist2;
						best[k].sphere[0] = cx;
						best[k].sphere[1] = cy;
						best[k].sphere[2] = cz;
						best[k].sphere[3] = bend_r;
					}
					break;
				}
			}
			if (k < best_count)
				continue;

			if (best_count < 3u)
			{
				k = best_count++;
			}
			else
			{
				uint32_t worst = 0u;
				for (k = 1u; k < 3u; k++)
				{
					if (best[k].dist2 > best[worst].dist2)
						worst = k;
				}
				if (dist2 >= best[worst].dist2)
					continue;
				k = worst;
			}
			best[k].key = key;
			best[k].dist2 = dist2;
			best[k].sphere[0] = cx;
			best[k].sphere[1] = cy;
			best[k].sphere[2] = cz;
			best[k].sphere[3] = bend_r;
		}

		for (k = 0u; k < best_count; k++)
			memcpy(out_bend_spheres[1u + k], best[k].sphere, sizeof(float) * 4u);
	}
}

/* Persistent world-space grass trail stamp ring populated from Phase 1A's ground-truth physics feed
 * (xgpu_vulkan_sim_world_get: Warthog 4 tires, Ghost hover-jets, Spartan boots, grenade blasts).
 * Evaluated 1x per clutter instance on CPU with AABB early-out (< 0.03 ms CPU) and written into a
 * compact triple-buffered HitTable word array so terrain_clutter.vert does 1 single L1-cached fetch
 * instead of a 64-iteration loop per vertex, with zero VkPipelineLayout changes! */
static uint32_t rt_clutter_collect_trails(float out_pos[XGPU_TERRAIN_CLUTTER_TRAIL_MAX][4],
	float out_dir[XGPU_TERRAIN_CLUTTER_TRAIL_MAX][4])
{
	struct clutter_trail_stamp
	{
		float x, y, z, radius;
		float dx, dy, init_strength, radial;
		double birth_time, lifetime;
	};
	static struct clutter_trail_stamp stamps[XGPU_TERRAIN_CLUTTER_TRAIL_MAX];
	static uint32_t stamp_count = 0u;
	static uint32_t last_map_gen = 0u;
	static float last_eye[3] = { 0.0f, 0.0f, 0.0f };
	static int last_eye_valid = 0;
	static uint64_t last_frame = 0u;
	struct xgpu_world_rt_sim_agent sim_agents[XGPU_WORLD_RT_SIM_AGENTS];
	uint32_t sim_count, i, w, out_n = 0u;
	uint32_t map_gen = xgpu_vulkan_lt2_materials_terrain_gen();
	uint64_t frame_num = xgpu_vulkan_frame_number();
	double now = host_load_trace_clock(CLOCK_MONOTONIC);

	if (!out_pos || !out_dir)
		return 0u;
	if (!rt.ready || !rt.eye_valid)
	{
		stamp_count = 0u;
		last_eye_valid = 0;
		return 0u;
	}
	if (map_gen != last_map_gen)
	{
		stamp_count = 0u;
		last_map_gen = map_gen;
		last_eye_valid = 0;
	}
	if (last_eye_valid)
	{
		float ex = rt.eye[0] - last_eye[0];
		float ey = rt.eye[1] - last_eye[1];
		float ez = rt.eye[2] - last_eye[2];
		if (ex * ex + ey * ey + ez * ez > 28.0f * 28.0f)
			stamp_count = 0u;
	}
	last_eye[0] = rt.eye[0];
	last_eye[1] = rt.eye[1];
	last_eye[2] = rt.eye[2];
	last_eye_valid = 1;

	/* Expire old/distant stamps and ingest new ground-truth physics agents at most once per frame */
	if (frame_num != last_frame)
	{
		last_frame = frame_num;
		for (i = 0u, w = 0u; i < stamp_count; i++)
		{
			double age = now - stamps[i].birth_time;
			float dx = stamps[i].x - rt.eye[0];
			float dy = stamps[i].y - rt.eye[1];

			if (age < 0.0 || age >= stamps[i].lifetime || dx * dx + dy * dy > 24.0f * 24.0f)
				continue;
			if (w != i)
				stamps[w] = stamps[i];
			w++;
		}
		stamp_count = w;

		sim_count = xgpu_vulkan_sim_world_get(sim_agents, XGPU_WORLD_RT_SIM_AGENTS);
		for (i = 0u; i < sim_count; i++)
		{
			const struct xgpu_world_rt_sim_agent *a = &sim_agents[i];
			float px, py, pz, r, strength, vx, vy, spd, dir_x, dir_y, radial, min_sep;
			double life;
			int grounded = (a->flags & XGPU_WORLD_RT_SIM_AGENT_FLAG_GROUNDED) != 0u;
			uint32_t j;
			int merged = 0;

			if (a->kind == XGPU_WORLD_RT_SIM_AGENT_PROJECTILE)
				continue;
			if (a->kind == XGPU_WORLD_RT_SIM_AGENT_FOOT)
			{
				if (!grounded && a->height > 0.45f)
					continue;
				r = a->radius > 0.14f ? a->radius * 1.40f : 0.34f;
				if (r < 0.28f) r = 0.28f;
				if (r > 0.55f) r = 0.55f;
				strength = 0.72f;
				life = 14.0;
				min_sep = 0.42f;
			}
			else if (a->kind == XGPU_WORLD_RT_SIM_AGENT_WHEEL)
			{
				if (!grounded && a->height > 0.45f)
					continue;
				r = a->radius > 0.14f ? a->radius * 1.35f : 0.38f;
				if (r < 0.30f) r = 0.30f;
				if (r > 0.62f) r = 0.62f;
				strength = 0.92f;
				life = 22.0;
				min_sep = 0.46f;
			}
			else if (a->kind == XGPU_WORLD_RT_SIM_AGENT_HOVER_JET)
			{
				if (a->height > 2.20f)
					continue;
				r = a->radius > 0.30f ? a->radius * 1.35f : 0.95f;
				if (r < 0.75f) r = 0.75f;
				if (r > 1.75f) r = 1.75f;
				strength = 0.95f * (1.0f - (a->height > 0.0f ? a->height / 2.60f : 0.0f));
				life = 18.0;
				min_sep = 0.78f;
			}
			else if (a->kind == XGPU_WORLD_RT_SIM_AGENT_BLAST)
			{
				r = a->radius > 0.60f ? a->radius * 1.15f : 1.60f;
				if (r < 1.00f) r = 1.00f;
				if (r > 3.20f) r = 3.20f;
				strength = 1.00f;
				life = 24.0;
				min_sep = 1.25f;
			}
			else
			{
				continue;
			}

			px = a->pos[0];
			py = a->pos[1];
			pz = a->pos[2];
			if (a->kind == XGPU_WORLD_RT_SIM_AGENT_HOVER_JET && a->height > 0.0f)
				pz -= (a->height < 2.2f ? a->height : 2.2f);
			if (!isfinite(px) || !isfinite(py) || !isfinite(pz))
				continue;
			if ((px - rt.eye[0]) * (px - rt.eye[0]) + (py - rt.eye[1]) * (py - rt.eye[1]) > 22.0f * 22.0f)
				continue;

			vx = isfinite(a->vel[0]) ? a->vel[0] : 0.0f;
			vy = isfinite(a->vel[1]) ? a->vel[1] : 0.0f;
			spd = sqrtf(vx * vx + vy * vy);
			if (a->kind == XGPU_WORLD_RT_SIM_AGENT_BLAST || spd < 0.25f)
			{
				dir_x = 0.0f;
				dir_y = 0.0f;
				radial = 1.0f;
			}
			else
			{
				dir_x = vx / spd;
				dir_y = vy / spd;
				radial = 0.0f;
			}

			/* Refresh an overlapping recent stamp instead of flooding the 64-entry ring while idling */
			for (j = 0u; j < stamp_count; j++)
			{
				float dx = px - stamps[j].x;
				float dy = py - stamps[j].y;
				float dz = pz - stamps[j].z;

				if (dx * dx + dy * dy < min_sep * min_sep && fabsf(dz) < 1.2f)
				{
					stamps[j].birth_time = now;
					if (r > stamps[j].radius)
						stamps[j].radius = r;
					if (strength > stamps[j].init_strength)
						stamps[j].init_strength = strength;
					if (radial < 0.5f)
					{
						stamps[j].dx = dir_x;
						stamps[j].dy = dir_y;
						stamps[j].radial = 0.0f;
					}
					merged = 1;
					break;
				}
			}
			if (merged)
				continue;

			if (stamp_count < XGPU_TERRAIN_CLUTTER_TRAIL_MAX)
			{
				j = stamp_count++;
			}
			else
			{
				/* Evict oldest stamp */
				uint32_t oldest = 0u;
				for (j = 1u; j < stamp_count; j++)
				{
					if (stamps[j].birth_time < stamps[oldest].birth_time)
						oldest = j;
				}
				j = oldest;
			}
			stamps[j].x = px;
			stamps[j].y = py;
			stamps[j].z = pz;
			stamps[j].radius = r;
			stamps[j].dx = dir_x;
			stamps[j].dy = dir_y;
			stamps[j].init_strength = strength;
			stamps[j].radial = radial;
			stamps[j].birth_time = now;
			stamps[j].lifetime = life;
		}
	}

	for (i = 0u; i < stamp_count && out_n < XGPU_TERRAIN_CLUTTER_TRAIL_MAX; i++)
	{
		double age = now - stamps[i].birth_time;
		float fade = 1.0f - (float)(age / stamps[i].lifetime);
		float s;

		if (fade <= 0.01f)
			continue;
		if (fade > 1.0f)
			fade = 1.0f;
		s = stamps[i].init_strength * fade * fade;
		if (s <= 0.01f)
			continue;
		out_pos[out_n][0] = stamps[i].x;
		out_pos[out_n][1] = stamps[i].y;
		out_pos[out_n][2] = stamps[i].z;
		out_pos[out_n][3] = stamps[i].radius;
		out_dir[out_n][0] = stamps[i].dx;
		out_dir[out_n][1] = stamps[i].dy;
		out_dir[out_n][2] = s;
		out_dir[out_n][3] = stamps[i].radial;
		out_n++;
	}
	return out_n;
}

static void rt_terrain_update_clutter_trails(uint64_t serial, int force_write)
{
	static uint64_t last_bake_frame = 0u;
	static uint64_t last_bake_inst_gen = 0u;
	float trail_pos[XGPU_TERRAIN_CLUTTER_TRAIL_MAX][4];
	float trail_dir[XGPU_TERRAIN_CLUTTER_TRAIL_MAX][4];
	uint32_t out_n, i, ti, next_tp, trail_base;
	uint64_t frame_num = xgpu_vulkan_frame_number();
	float min_x, max_x, min_y, max_y;

	if (!rt.clutter_inst_count || !rt.clutter_trail_hit_base[0])
	{
		rt.clutter_trail_active_word = 0u;
		return;
	}
	if (!force_write && frame_num == last_bake_frame && rt.clutter_inst_gen == last_bake_inst_gen)
	{
		if (rt.clutter_trail_active_word)
			rt.clutter_trail_hit_serial[rt.clutter_trail_hit_parity] = serial;
		return;
	}

	out_n = rt_clutter_collect_trails(trail_pos, trail_dir);
	last_bake_frame = frame_num;
	last_bake_inst_gen = rt.clutter_inst_gen;
	if (!out_n)
	{
		rt.clutter_trail_active_word = 0u;
		return;
	}

	min_x = trail_pos[0][0] - trail_pos[0][3];
	max_x = trail_pos[0][0] + trail_pos[0][3];
	min_y = trail_pos[0][1] - trail_pos[0][3];
	max_y = trail_pos[0][1] + trail_pos[0][3];
	for (ti = 1u; ti < out_n; ti++)
	{
		float x = trail_pos[ti][0], y = trail_pos[ti][1], r = trail_pos[ti][3];
		if (x - r < min_x) min_x = x - r;
		if (x + r > max_x) max_x = x + r;
		if (y - r < min_y) min_y = y - r;
		if (y + r > max_y) max_y = y + r;
	}

	for (i = 0u; i < rt.clutter_inst_count; i++)
	{
		const struct xgpu_terrain_clutter_instance *ci = &rt.clutter_insts[i];
		uint32_t proto_id = ci->proto_flags & 0xFFu;
		float ix, iy, iz, sim_bend_x, sim_bend_y, sim_flatten;

		if (proto_id >= 6u)
		{
			rt.clutter_trail_words[i] = 0u;
			continue;
		}
		ix = ci->xform[0][3];
		iy = ci->xform[1][3];
		if (ix < min_x || ix > max_x || iy < min_y || iy > max_y)
		{
			rt.clutter_trail_words[i] = 0u;
			continue;
		}
		iz = ci->xform[2][3];
		sim_bend_x = 0.0f;
		sim_bend_y = 0.0f;
		sim_flatten = 0.0f;
		for (ti = 0u; ti < out_n; ti++)
		{
			float dvx = ix - trail_pos[ti][0];
			float dvy = iy - trail_pos[ti][1];
			float r = trail_pos[ti][3];
			float d2 = dvx * dvx + dvy * dvy;

			if (d2 < r * r && fabsf(iz - trail_pos[ti][2]) < 1.35f)
			{
				float d = sqrtf(d2);
				float inv_r = r > 1.0e-4f ? (1.0f / r) : 1.0e4f;
				float w = 1.0f - d * inv_r;
				w = w * w * (3.0f - 2.0f * w) * trail_dir[ti][2];
				if (w > 1.0e-4f)
				{
					float out_x = (d > 1.0e-4f) ? (dvx / d) : 1.0f;
					float out_y = (d > 1.0e-4f) ? (dvy / d) : 0.0f;
					float bdir_x, bdir_y;

					if (w > sim_flatten)
						sim_flatten = w;
					if (trail_dir[ti][3] > 0.5f)
					{
						bdir_x = out_x;
						bdir_y = out_y;
					}
					else
					{
						float tx = trail_dir[ti][0] + 0.35f * out_x + 1.0e-5f;
						float ty = trail_dir[ti][1] + 0.35f * out_y;
						float tlen = sqrtf(tx * tx + ty * ty);
						if (tlen > 1.0e-6f)
						{
							bdir_x = tx / tlen;
							bdir_y = ty / tlen;
						}
						else
						{
							bdir_x = out_x;
							bdir_y = out_y;
						}
					}
					sim_bend_x += bdir_x * w;
					sim_bend_y += bdir_y * w;
				}
			}
		}
		if (sim_flatten > 1.0e-3f || (sim_bend_x * sim_bend_x + sim_bend_y * sim_bend_y) > 1.0e-6f)
		{
			float blen = sqrtf(sim_bend_x * sim_bend_x + sim_bend_y * sim_bend_y);
			int32_t qx, qy;
			uint32_t qf;

			if (sim_flatten > 1.0f)
				sim_flatten = 1.0f;
			if (blen > 1.0f)
			{
				sim_bend_x /= blen;
				sim_bend_y /= blen;
			}
			qx = (int32_t)lrintf(sim_bend_x * 127.0f);
			qy = (int32_t)lrintf(sim_bend_y * 127.0f);
			if (qx < -127) qx = -127; else if (qx > 127) qx = 127;
			if (qy < -127) qy = -127; else if (qy > 127) qy = 127;
			qf = (uint32_t)lrintf(sim_flatten * 255.0f);
			if (qf > 255u)
				qf = 255u;
			rt.clutter_trail_words[i] = ((uint32_t)(uint8_t)(int8_t)qx) |
				(((uint32_t)(uint8_t)(int8_t)qy) << 8u) | (qf << 16u);
		}
		else
		{
			rt.clutter_trail_words[i] = 0u;
		}
	}

	next_tp = (rt.clutter_trail_hit_parity + 1u) % 3u;
	if (rt.clutter_trail_hit_serial[next_tp] > xgpu_vulkan_completed())
		xgpu_vulkan_wait(rt.clutter_trail_hit_serial[next_tp]);
	trail_base = rt.clutter_trail_hit_base[next_tp];
	rt_hit_write(trail_base, rt.clutter_trail_words, rt.clutter_inst_count);
	rt.clutter_trail_hit_parity = next_tp;
	rt.clutter_trail_hit_serial[next_tp] = serial;
	rt.clutter_trail_active_word = trail_base;
}

uint32_t xgpu_vulkan_rt_clutter_trail_word(void)
{
	return rt.clutter_trail_active_word;
}

/* Refresh rasterized clutter placements ONLY when player moves > 1.60 wu (~4.9m) from anchor
 * or on initial BSP / stage0 base-texture load. Clutter is 100% G-buffer rasterized (NOT in the
 * RT TLAS) so anchor shifts incur ZERO TLAS rebuilds! */
static void rt_terrain_update_clutter(void)
{
	static const float default_fwd[3] = { 1.0f, 0.0f, 0.0f };
	static uint64_t last_gpu_trail_frame = 0u;
	static uint64_t last_gpu_trail_ssbo_gen = 0u;
	uint32_t proto_first[XGPU_TERRAIN_CLUTTER_PROTO_COUNT];
	uint32_t proto_count[XGPU_TERRAIN_CLUTTER_PROTO_COUNT];
	const float *cam_fwd;
	uint32_t biome = XGPU_SCENERY_ROCK_BEACH;
	uint32_t inst_count = 0u, next_parity, base_word;
	uint64_t serial = xgpu_vulkan_serial();
	int scattered = 0;

	if (!rt.ready || !rt.hit_words || !rt.eye_valid || !xgpu_vulkan_terrain_clutter_ready(&biome))
		return;
	if (!rt.clutter_mat_uploaded || rt.clutter_mat_biome != biome)
		rt_terrain_upload_clutter_materials(biome);
	if (!rt.clutter_protos_uploaded || rt.clutter_proto_biome != biome)
	{
		if (!rt_terrain_upload_prototypes(biome))
			return;
	}

	rt_terrain_decode_base_textures();

	/* Allocate double-buffered instance slice + triple-buffered per-instance trail words once
	 * before GPU/CPU scatter so rt.hit_buffer.buffer is stable for the dispatch. */
	if (!rt.clutter_inst_hit_base[0])
	{
		const uint32_t slice_words = XGPU_TERRAIN_CLUTTER_MAX_INSTANCES * XGPU_TERRAIN_CLUTTER_INST_WORDS;
		const uint32_t trail_words = XGPU_TERRAIN_CLUTTER_MAX_INSTANCES;
		uint32_t alloc_at = rt_hit_room(slice_words * 2u + trail_words * 3u);
		if (!alloc_at)
			return;
		rt.clutter_inst_hit_base[0] = alloc_at;
		rt.clutter_inst_hit_base[1] = alloc_at + slice_words;
		rt.clutter_inst_hit_parity = 0u;
		rt.clutter_inst_hit_serial[0] = 0u;
		rt.clutter_inst_hit_serial[1] = 0u;
		rt.clutter_trail_hit_base[0] = alloc_at + slice_words * 2u;
		rt.clutter_trail_hit_base[1] = alloc_at + slice_words * 2u + trail_words;
		rt.clutter_trail_hit_base[2] = alloc_at + slice_words * 2u + trail_words * 2u;
		rt.clutter_trail_hit_parity = 0u;
		rt.clutter_trail_hit_serial[0] = 0u;
		rt.clutter_trail_hit_serial[1] = 0u;
		rt.clutter_trail_hit_serial[2] = 0u;
		rt.clutter_trail_active_word = 0u;
	}

	/* Wave 15C: Skip indoor clutter scatter/trails completely when BSP PVS proves zero ground
	 * clutter clusters are visible from eye (e.g. deep inside b30/a30/c40 indoor tunnels).
	 * Preserves anchor state so stepping back out to a portal immediately resumes scattering. */
	if (xgpu_vulkan_terrain_clutter_gpu_cull_enabled() &&
		!xgpu_vulkan_terrain_clutter_pvs_visible(rt.eye))
	{
		if (rt.clutter_inst_hit_base[rt.clutter_inst_hit_parity])
			rt.clutter_inst_hit_serial[rt.clutter_inst_hit_parity] = serial;
		rt.clutter_built_count = 0u;
		return;
	}

	/* Wave 4C: GPU-driven scatter & persistent trail pass directly into HitTable (0.00 ms CPU scatter,
	 * zero staging upload, zero CPU-GPU wait). Falls back cleanly to CPU scatter if disabled/unavailable. */
	if (xgpu_vulkan_terrain_clutter_gpu_scatter_enabled() && rt.hit_buffer.buffer)
	{
		float trail_pos[XGPU_TERRAIN_CLUTTER_TRAIL_MAX][4];
		float trail_dir[XGPU_TERRAIN_CLUTTER_TRAIL_MAX][4];
		struct xgpu_terrain_clutter_gpu_scatter_params gp;
		uint64_t frame_num = xgpu_vulkan_frame_number();
		uint32_t trail_count = rt_clutter_collect_trails(trail_pos, trail_dir);
		uint32_t next_tp = (rt.clutter_trail_hit_parity + 1u) % 3u;
		int gpu_scattered = 0, gpu_trails = 0;

		next_parity = rt.clutter_inst_hit_parity ^ 1u;
		memset(&gp, 0, sizeof(gp));
		gp.hit_buffer_vk_ptr = &rt.hit_buffer.buffer;
		gp.hit_ssbo_gen = rt.hit_ssbo_generation;
		gp.eye = rt.eye;
		gp.inst_base_word_next = rt.clutter_inst_hit_base[next_parity];
		gp.inst_base_word_active = rt.clutter_inst_count ? rt.clutter_inst_hit_base[rt.clutter_inst_hit_parity] : 0u;
		gp.trail_base_word_next = rt.clutter_trail_hit_base[next_tp];
		gp.trail_pos = trail_count ? trail_pos : NULL;
		gp.trail_dir = trail_count ? trail_dir : NULL;
		gp.trail_count = trail_count;
		gp.update_trails = (trail_count > 0u &&
			(frame_num != last_gpu_trail_frame || rt.hit_ssbo_generation != last_gpu_trail_ssbo_gen)) ? 1 : 0;

		if (xgpu_vulkan_terrain_gpu_scatter_step(&gp, &gpu_scattered, &gpu_trails, proto_first, proto_count))
		{
			if (gpu_scattered)
			{
				uint32_t g_n = proto_count[0] + proto_count[1] + proto_count[2] + proto_count[3] +
					proto_count[4] + proto_count[5];
				uint32_t s_n = proto_count[6] + proto_count[7] + proto_count[8] + proto_count[9];
				uint32_t sh_n = proto_count[10] + proto_count[11];

				base_word = rt.clutter_inst_hit_base[next_parity];
				rt.clutter_inst_hit_parity = next_parity;
				rt.clutter_inst_hit_serial[next_parity] = serial;
				rt.clutter_inst_count = XGPU_TERRAIN_CLUTTER_MAX_INSTANCES;
				rt.clutter_inst_gen++;
				xgpu_vulkan_terrain_publish_instances(base_word, proto_first, proto_count,
					XGPU_TERRAIN_CLUTTER_MAX_INSTANCES, biome);
				host_logf(HOST_LOG_INFO,
					"vulkan: terrain clutter gpu scatter biome=%u cap=%u (grass=%u stone=%u shell=%u) eye=(%.2f,%.2f,%.2f)",
					biome, XGPU_TERRAIN_CLUTTER_MAX_INSTANCES, g_n, s_n, sh_n,
					(double)rt.eye[0], (double)rt.eye[1], (double)rt.eye[2]);
			}
			else if (rt.clutter_inst_hit_base[rt.clutter_inst_hit_parity])
			{
				rt.clutter_inst_hit_serial[rt.clutter_inst_hit_parity] = serial;
			}

			if (gpu_trails)
			{
				rt.clutter_trail_hit_parity = next_tp;
				rt.clutter_trail_hit_serial[next_tp] = serial;
				rt.clutter_trail_active_word = rt.clutter_trail_hit_base[next_tp];
				last_gpu_trail_frame = frame_num;
				last_gpu_trail_ssbo_gen = rt.hit_ssbo_generation;
			}
			else if (trail_count == 0u)
			{
				rt.clutter_trail_active_word = 0u;
			}
			else if (rt.clutter_trail_active_word)
			{
				rt.clutter_trail_hit_serial[rt.clutter_trail_hit_parity] = serial;
			}
			return;
		}
	}

	cam_fwd = rt.camera_valid ? rt.cam_fwd : default_fwd;
	if (!xgpu_vulkan_terrain_update_instances(rt.eye, cam_fwd, rt.clutter_insts,
		XGPU_TERRAIN_CLUTTER_MAX_INSTANCES, &inst_count, proto_first, proto_count))
	{
		/* Steady-state 0.00 ms fast path: keep current active instance slice marked in-use */
		if (rt.clutter_inst_hit_base[rt.clutter_inst_hit_parity])
			rt.clutter_inst_hit_serial[rt.clutter_inst_hit_parity] = serial;
		rt_terrain_update_clutter_trails(serial, 0);
		return;
	}

	next_parity = rt.clutter_inst_hit_parity ^ 1u;
	if (rt.clutter_inst_hit_serial[next_parity] > xgpu_vulkan_completed())
		xgpu_vulkan_wait(rt.clutter_inst_hit_serial[next_parity]);
	base_word = rt.clutter_inst_hit_base[next_parity];
	if (inst_count > 0u)
	{
		rt_hit_write(base_word, rt.clutter_insts, inst_count * XGPU_TERRAIN_CLUTTER_INST_WORDS);
	}
	rt.clutter_inst_hit_parity = next_parity;
	rt.clutter_inst_hit_serial[next_parity] = serial;
	rt.clutter_inst_count = inst_count;
	rt.clutter_inst_gen++;
	scattered = 1;

	xgpu_vulkan_terrain_publish_instances(base_word, proto_first, proto_count, inst_count, biome);
	rt_terrain_update_clutter_trails(serial, scattered);
	{
		uint32_t g_n = proto_count[0] + proto_count[1] + proto_count[2] + proto_count[3] + proto_count[4] + proto_count[5];
		uint32_t s_n = proto_count[6] + proto_count[7] + proto_count[8] + proto_count[9];
		uint32_t sh_n = proto_count[10] + proto_count[11];
		uint32_t st_tint = s_n ? rt.clutter_insts[proto_first[6] + (proto_count[6] ? 0u : proto_count[7] ? proto_first[7] - proto_first[6] : 0u)].packed_tint : 0u;
		host_logf(HOST_LOG_INFO,
			"vulkan: terrain clutter scatter biome=%u total=%u (grass=%u stone=%u shell=%u) st_tint=0x%08x eye=(%.2f,%.2f,%.2f)",
			biome, inst_count, g_n, s_n, sh_n, st_tint,
			(double)rt.eye[0], (double)rt.eye[1], (double)rt.eye[2]);
	}
}

static void rt_terrain_apply_if_needed(void)
{
	static struct xgpu_scenery_rock_footprint rocks_tmp[XGPU_TERRAIN_MAX_ROCKS];
	uint32_t bsp_id, rock_count, mat_gen, biome = XGPU_SCENERY_ROCK_BEACH;
	struct rt_mesh *mesh;
	struct xgpu_terrain_mesh_output bsp_out;
	uint32_t corners_at, attrs_at, mats_at, pos_at, face_at, clusters_at = 0u;
	uint32_t mat_words, record[4], scene_mesh[SCENE_MESH_WORDS], i;
	float centre_err, radius_ceil;

	if (!rt.ready || !rt.hit_words || !xgpu_vulkan_terrain_enabled())
		return;
	bsp_id = rt_store_structure();
	if (!bsp_id)
		bsp_id = rt.store_mesh;
	if (!bsp_id || bsp_id >= XGPU_STREAM_WORLD_AO_MESHES)
		return;
	mesh = rt.meshes[bsp_id];
	if (!mesh || !mesh->indexed || mesh->skinned || !mesh->count)
		return;

	mat_gen = xgpu_vulkan_lt2_materials_terrain_gen();
	/* O(1) fast-path when revisiting a BSP already subdivided in this map: restores its
	 * cached ground spatial grid and shader groups with zero double-subdivision or BLAS rebuild. */
	if (xgpu_vulkan_terrain_try_restore_bsp(bsp_id,
		rt.hit_words[RT_HIT_MESH + bsp_id * 4u], mat_gen, &biome))
	{
		if (!rt.clutter_mat_uploaded || rt.clutter_mat_biome != biome)
			rt_terrain_upload_clutter_materials(biome);
		if (xgpu_vulkan_terrain_clutter_enabled())
		{
			if (!rt.clutter_protos_uploaded || rt.clutter_proto_biome != biome)
				(void)rt_terrain_upload_prototypes(biome);
		}
		else
		{
			rt_terrain_release_clutter_meshes();
		}
		rt.terrain_scenery_seen_bsp = bsp_id;
		return;
	}

	/* Snapshot pristine BSP once (no-op on subsequent calls for the same BSP) */
	xgpu_vulkan_terrain_capture_bsp(bsp_id,
		rt.hit_words[RT_HIT_MESH + bsp_id * 4u],
		mesh->count, rt.hit_words, rt.hit_used, RT_HIT_MESH,
		rt.hit_words[SCENE_MESH_AT + bsp_id * SCENE_MESH_WORDS + SCENE_MESH_CLUSTERS]);
	/* Ensure grounded rocks have been scanned for this BSP BEFORE initial subdivision,
	 * eliminating the redundant double BSP build (rocks=0 -> rocks=13) hitch on first spawn! */
	if (rt.terrain_scenery_seen_bsp != bsp_id)
	{
		if (!rt.given_count || !rt.facts_known || !rt.facts)
			return;
		xgpu_vulkan_scenery_scene_begin(rt.hit_words, rt.hit_used, RT_HIT_MESH,
			bsp_id, mesh->count, mat_gen);
		for (i = 0u; i < rt.given_count && i < rt.facts_capacity &&
			i < XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM; i++)
		{
			const struct rt_mesh *im = rt.given[i].mesh < XGPU_STREAM_WORLD_AO_MESHES ?
				rt.meshes[rt.given[i].mesh] : NULL;
			uint32_t obj_key = rt.facts[i][0];

			if (im && im->indexed && !im->skinned &&
				obj_key != 0xFFFFFFFFu && obj_key != 0u)
			{
				xgpu_vulkan_scenery_instance(rt.hit_words, rt.hit_used, RT_HIT_MESH,
					obj_key, rt.given[i].mesh, im->count, rt.given[i].transform);
			}
		}
		xgpu_vulkan_scenery_scene_end();
		rt.terrain_scenery_seen_bsp = bsp_id;
	}

	rock_count = xgpu_vulkan_scenery_get_rocks(rocks_tmp, XGPU_TERRAIN_MAX_ROCKS);
	if (!xgpu_vulkan_terrain_needs_build(bsp_id, rock_count, mat_gen))
		return;

	memset(&bsp_out, 0, sizeof(bsp_out));
	if (!xgpu_vulkan_terrain_build(bsp_id, mat_gen, &bsp_out, NULL, &biome))
	{
		xgpu_terrain_mesh_output_free(&bsp_out);
		return;
	}

	mat_words = (bsp_out.tri_count + 1u) / 2u;
	corners_at = rt_hit_room(bsp_out.tri_count * 3u + bsp_out.vertex_count * 6u +
		mat_words + bsp_out.vertex_count * 3u + bsp_out.tri_count);
	if (!corners_at)
	{
		xgpu_terrain_mesh_output_free(&bsp_out);
		return;
	}
	attrs_at = corners_at + bsp_out.tri_count * 3u;
	mats_at = attrs_at + bsp_out.vertex_count * 6u;
	pos_at = mats_at + mat_words;
	face_at = pos_at + bsp_out.vertex_count * 3u;

	rt_hit_write(corners_at, bsp_out.indices, bsp_out.tri_count * 3u);
	rt_hit_write(attrs_at, bsp_out.attrs, bsp_out.vertex_count * 6u);
	rt_hit_write(mats_at, bsp_out.tri_materials, bsp_out.tri_count / 2u);
	if (bsp_out.tri_count & 1u)
	{
		uint32_t last = bsp_out.tri_materials[bsp_out.tri_count - 1u];
		rt_hit_write(mats_at + bsp_out.tri_count / 2u, &last, 1u);
	}
	rt_hit_write(pos_at, bsp_out.positions, bsp_out.vertex_count * 3u);
	rt_hit_write(face_at, bsp_out.face_normals, bsp_out.tri_count);

	if (bsp_out.tri_clusters)
	{
		clusters_at = rt_hit_room(mat_words);
		if (clusters_at)
		{
			rt_hit_write(clusters_at, bsp_out.tri_clusters, bsp_out.tri_count / 2u);
			if (bsp_out.tri_count & 1u)
			{
				uint32_t last = bsp_out.tri_clusters[bsp_out.tri_count - 1u];
				rt_hit_write(clusters_at + bsp_out.tri_count / 2u, &last, 1u);
			}
		}
	}

	record[0] = corners_at;
	record[1] = attrs_at;
	record[2] = mats_at;
	record[3] = bsp_out.opaque_count;
	rt_hit_write(RT_HIT_MESH + bsp_id * 4u, record, 4u);

	rt_mesh_bounds(mesh, bsp_out.positions, bsp_out.vertex_count);
	centre_err = (fabsf(mesh->centre[0]) + fabsf(mesh->centre[1]) + fabsf(mesh->centre[2])) * 0.0005f;
	radius_ceil = mesh->radius * 1.02f + 0.05f + centre_err;
	scene_mesh[SCENE_MESH_CLUSTERS] = clusters_at;
	scene_mesh[SCENE_MESH_TRI_COUNT] = bsp_out.tri_count;
	scene_mesh[SCENE_MESH_BOUNDS_XY] = rt_half(mesh->centre[0]) | (rt_half(mesh->centre[1]) << 16);
	scene_mesh[SCENE_MESH_BOUNDS_ZR] = rt_half(mesh->centre[2]) | (rt_half(radius_ceil) << 16);
	rt_hit_write(SCENE_MESH_AT + bsp_id * SCENE_MESH_WORDS, scene_mesh, SCENE_MESH_WORDS);

	/* Retire old BSP BLAS cleanly via garbage collector and trigger rebuild in this frame */
	for (i = 0u; i < rt.compacted_count; i++)
	{
		if (rt.compacted_ids[i] == bsp_id)
			rt.compacted_ids[i] = 0u;
	}
	if (mesh->structure)
	{
		rt_garbage_add_named(mesh->own.buffer ? &mesh->own : NULL, mesh->structure);
		rt_live_bytes(0, mesh->bytes);
		mesh->structure = VK_NULL_HANDLE;
		mesh->address = 0;
		memset(&mesh->own, 0, sizeof(mesh->own));
		mesh->bytes = 0;
		mesh->compaction_asked = 0;
		mesh->compacting = 0;
	}
	mesh->count = bsp_out.tri_count;
	mesh->vertex_count = bsp_out.vertex_count;
	mesh->opaque_count = bsp_out.opaque_count;
	/* (the rocks are fitted again to the subdivided ground, once, by rt_scene_build():
	 * the triangle count it sees changes; the boulders' bases and the beach's mask are
	 * made from that fit) */
	/* Refresh glass/cutout split immediately so mesh->cutout_end is never stale before
	 * rt_omm_make() runs later in this same frame. Also release any stale pristine-BSP
	 * OMM already built during rt_settle() so it is cleanly rebuilt for the subdivided
	 * triangle topology in the same rt_build() pass. */
	rt_mesh_glass_release(mesh);
	rt_mesh_prepare_glass_split(bsp_id, mesh);
	mesh->has_two_sided = 0u;
	for (i = 0u; i < mesh->opaque_count; i++)
	{
		uint32_t mw = rt.hit_words[mats_at + (i >> 1u)];
		uint32_t mat_id = (mw >> ((i & 1u) << 4u)) & 0xFFFFu;

		if (mat_id < XGPU_WORLD_RT_MATERIALS &&
			(rt.materials_kept[mat_id].flags & XGPU_WORLD_RT_MATERIAL_TWO_SIDED) != 0u)
		{
			mesh->has_two_sided = 1u;
			break;
		}
	}
	if (mesh->omm == RT_OMM_MADE)
	{
		rt_omm_free(mesh);
		if (rt.micromaps && mesh->opaque_count < mesh->cutout_end)
			mesh->omm = RT_OMM_WANTED;
	}
	if (mesh->omm == RT_OMM_WANTED)
	{
		free(mesh->omm_uvs);
		free(mesh->omm_materials);
		mesh->omm_uvs = NULL;
		mesh->omm_materials = NULL;
		if (rt.micromaps && mesh->opaque_count < mesh->cutout_end)
		{
			mesh->omm_uvs = malloc((size_t)bsp_out.vertex_count * 8u);
			mesh->omm_materials = malloc((size_t)(bsp_out.tri_count - mesh->opaque_count) * 2u);
			if (mesh->omm_uvs && mesh->omm_materials)
			{
				for (i = 0u; i < bsp_out.vertex_count; i++)
				{
					mesh->omm_uvs[i * 2u] = bsp_out.attrs[i].uv[0];
					mesh->omm_uvs[i * 2u + 1u] = bsp_out.attrs[i].uv[1];
				}
				for (i = mesh->opaque_count; i < bsp_out.tri_count; i++)
				{
					uint32_t mw = rt.hit_words[mats_at + (i >> 1u)];

					mesh->omm_materials[i - mesh->opaque_count] = (uint16_t)((mw >> ((i & 1u) << 4u)) & 0xFFFFu);
				}
				rt.omm_wanted_any = 1;
			}
			else
			{
				free(mesh->omm_uvs);
				free(mesh->omm_materials);
				mesh->omm_uvs = NULL;
				mesh->omm_materials = NULL;
				mesh->omm = RT_OMM_NONE;
			}
		}
		else
		{
			mesh->omm = RT_OMM_NONE;
		}
	}
	free(mesh->emitter_materials);
	mesh->emitter_materials = NULL;
	mesh->emitter_material_count = 0;
	mesh->emitter_ranks = 0;
	if (mesh->built)
	{
		mesh->built = 0;
		rt.pending++;
	}

	/* Invalidate lt2 bake metadata without wiping scenery's solved rock footprints
	 * or zeroing RT_STORE_HEADER[1] (table.words[1] = bsp_id) before VisBuf runs on
	 * this same frame. */
	if (rt.store_mesh == bsp_id)
	{
		uint32_t updated[4] = { 0u, bsp_id, bsp_out.tri_count, 1u };
		if (rt.hit_words && rt.hit_buffer.mapped && rt.hit_used >= RT_HIT_DATA)
			rt_store_header_write(0u, updated, 4u);
		rt.store_mesh = rt.store_texels = rt.store_most = 0u;
	}

	/* Publish canonical terrain shader groups for Mode 0 vertex-pull draw */
	xgpu_vulkan_terrain_publish_bsp(bsp_id, &bsp_out, corners_at, pos_at, attrs_at,
		rt_terrain_alloc_words_cb, rt_terrain_write_words_cb, NULL);

	/* Build & upload 12 static shared prototypes ONCE per map biome + clutter materials */
	if (!rt.clutter_mat_uploaded || rt.clutter_mat_biome != biome)
		rt_terrain_upload_clutter_materials(biome);
	xgpu_vulkan_terrain_publish_instances(0u, NULL, NULL, 0u, biome);
	if (xgpu_vulkan_terrain_clutter_enabled())
	{
		if (!rt.clutter_protos_uploaded || rt.clutter_proto_biome != biome)
			(void)rt_terrain_upload_prototypes(biome);
	}
	else
		rt_terrain_release_clutter_meshes();

	rt.meshes_serial++;
	rt.hit_table_version++;
	rt.hit_version++;
	rt.given_new = 1;
	rt.refit_scene = 0;
	rt.refit_streak = 0;
	rt_instances_lost();

	xgpu_terrain_mesh_output_free(&bsp_out);
}

