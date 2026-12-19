/*
XGPU_VULKAN_RT_BLAS.C

Static mesh bottom-level acceleration structure storage, batched build,
compaction, timing/memory accounting, and opacity micromaps
(VK_EXT_opacity_micromap).

Render thread alone, as the core.
*/

#include "xgpu_vulkan_rt_internal.h"

/* ---------- the meshes */

/* room for a mesh's structure in the meshes' storage: its buffer and
offset; 0 if none can be had */
static int rt_storage_take(VkDeviceSize size, VkBuffer *buffer, VkDeviceSize *offset)
{
	VkDeviceSize at = (rt.chunk_used + RT_STRUCTURE_ALIGNMENT - 1) & ~(VkDeviceSize)(RT_STRUCTURE_ALIGNMENT - 1);

	if (!rt.chunk_count || at + size > rt.chunks[rt.chunk_count - 1].size)
	{
		if (rt.chunk_count == RT_CHUNKS || !rt_buffer_make(size > RT_CHUNK_BYTES ? size : RT_CHUNK_BYTES,
			VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, 0, &rt.chunks[rt.chunk_count]))
			return 0;
		rt.chunk_count++;
		at = 0;
	}
	*buffer = rt.chunks[rt.chunk_count - 1].buffer;
	*offset = at;
	rt.chunk_used = at + size;
	return 1;
}

/* the scene's memory logged (when: "now", or "at the map's end, let go
of"): its meshes' structures (the bottom levels: the most this map, and
now), the scenes' (the top levels and their instances), the hit table's
and the skinning's buffers */
void rt_memory_log(const char *when)
{
	VkDeviceSize scenes = 0, chunks = 0;
	int which;
	uint32_t index;

	for (which = 0; which < RT_SCENES; which++)
		scenes += rt.scenes[which].storage.size + rt.scenes[which].instances.size;
	scenes += rt.gpu_instances.size;
	for (index = 0; index < rt.chunk_count; index++)
		chunks += rt.chunks[index].size;
	host_logf(HOST_LOG_INFO, "vulkan: the ray-traced scene's memory %s: bottom levels at most %.2f MB (%.2f MB now, "
		"%.2f MB of storage), top levels %.2f MB, hit table %.2f MB (%.2f MB used), skinning %.2f MB", when,
		(double)rt.live_most / 1048576.0, (double)rt.live_bytes / 1048576.0, (double)chunks / 1048576.0,
		(double)scenes / 1048576.0, (double)rt.hit_buffer.size / 1048576.0, (double)rt.hit_used * 4.0 / 1048576.0,
		(double)(rt.rests.size + rt.outs[0].size + rt.outs[1].size + rt.skin_scratch.size +
			rt.inv_binds.size + rt.keyframes.size) / 1048576.0);
}

void rt_meshes_release(void)
{
	uint32_t id;

	/* (a map's: logged once, as it is let go of) */
	if (rt.live_most || rt.hit_used)
		rt_memory_log("at the map's end, let go of");
	/* (the next scene a new tree: its meshes are new) */
	rt.refit_scene = 0;
	rt.refit_streak = 0;
	rt.gpu_instances_valid = 0;

	for (id = 0; id < XGPU_STREAM_WORLD_AO_MESHES; id++)
	{
		struct rt_mesh *mesh = rt.meshes[id];

		if (!mesh)
			continue;
		if (mesh->structure)
			rt_garbage_add_named(mesh->own.buffer ? &mesh->own : NULL, mesh->structure);
		rt_mesh_glass_release(mesh);
		if (mesh->corners.buffer)
			rt_garbage_add(&mesh->corners, VK_NULL_HANDLE);
		rt_omm_free(mesh);
		free(mesh->triangles);
		free(mesh->inverses);
		free(mesh->parts);
		free(mesh->emitter_materials);
		free(mesh);
		rt.meshes[id] = NULL;
		rt.meshes_serial++;
	}
	rt.compacted_count = 0;
	memset(rt.glass_mesh_owner, 0, sizeof(rt.glass_mesh_owner));
	rt.live_bytes = rt.live_most = 0;
	/* (the skinned objects, their meshes' rest vertices and positions: new
	ones, the GPU may still read the old) */
	while (rt.skinned_count)
		rt_skinned_release(rt.skinned_count - 1);
	rt.free_out_count = 0;
	for (id = 0; id < rt.rests_copy_count; id++)
		rt_garbage_add(&rt.rests_copies[id].src, VK_NULL_HANDLE);
	memset(rt.rests_copies, 0, sizeof(rt.rests_copies));
	rt.rests_copy_count = 0;
	if (rt.rests.buffer)
		rt_garbage_add(&rt.rests, VK_NULL_HANDLE);
	if (rt.outs[0].buffer)
		rt_garbage_add(&rt.outs[0], VK_NULL_HANDLE);
	if (rt.outs[1].buffer)
		rt_garbage_add(&rt.outs[1], VK_NULL_HANDLE);
	if (rt.inv_binds.buffer)
		rt_garbage_add(&rt.inv_binds, VK_NULL_HANDLE);
	if (rt.keyframes.buffer)
		rt_garbage_add(&rt.keyframes, VK_NULL_HANDLE);
	memset(&rt.rests, 0, sizeof(rt.rests));
	memset(rt.outs, 0, sizeof(rt.outs));
	memset(&rt.inv_binds, 0, sizeof(rt.inv_binds));
	memset(&rt.keyframes, 0, sizeof(rt.keyframes));
	rt.rests_used = rt.outs_used = rt.outs_wanted = 0;
	rt.inv_binds_used = rt.kf_slots_used = rt.kf_free_count = 0;
	rt.outs_parity = 0;
	rt.outs_parity_serial = 0;
	rt.outs_sync_serial = 0;
	rt.skin_built_serial = 0;
	rt.skin_due = 0;
	rt.root_latch_frame = UINT64_MAX;
	if (rt.prev_inst[0])
		memset(rt.prev_inst[0], 0, RT_PREV_INST_HASH * sizeof(*rt.prev_inst[0]));
	if (rt.prev_inst[1])
		memset(rt.prev_inst[1], 0, RT_PREV_INST_HASH * sizeof(*rt.prev_inst[1]));
	rt.prev_inst_serial = 0;
	rt_store_forget();
	xgpu_vulkan_scenery_reset();
	xgpu_vulkan_terrain_reset();
	rt_mesh_refine_reset();
	rt.clutter_inst_count = 0u;
	rt.clutter_built_count = 0u;
	rt.clutter_inst_hit_base[0] = 0u;
	rt.clutter_inst_hit_base[1] = 0u;
	rt.clutter_inst_hit_parity = 0u;
	rt.clutter_inst_hit_serial[0] = 0u;
	rt.clutter_inst_hit_serial[1] = 0u;
	rt.clutter_trail_hit_base[0] = 0u;
	rt.clutter_trail_hit_base[1] = 0u;
	rt.clutter_trail_hit_base[2] = 0u;
	rt.clutter_trail_hit_parity = 0u;
	rt.clutter_trail_hit_serial[0] = 0u;
	rt.clutter_trail_hit_serial[1] = 0u;
	rt.clutter_trail_hit_serial[2] = 0u;
	rt.clutter_trail_active_word = 0u;
	rt.clutter_inst_gen++;
	rt.clutter_version++;
	rt.clutter_protos_uploaded = 0;
	rt.clutter_mat_uploaded = 0;
	rt.terrain_scenery_seen_bsp = 0u;
	/* (a new hit table: the GPU may still read the old) */
	if (rt.hit_buffer.buffer)
		rt_garbage_add(&rt.hit_buffer, VK_NULL_HANDLE);
	memset(&rt.hit_buffer, 0, sizeof(rt.hit_buffer));
	if (!rt.hit_uma_direct)
		free(rt.hit_words);
	rt.hit_words = NULL;
	rt.hit_uma_direct = 0;
	rt.hit_used = rt.hit_capacity = 0;
	memset(rt.hit_materials, 0, sizeof(rt.hit_materials));
	memset(rt.eval_arrived, 0, sizeof(rt.eval_arrived));
	memset(rt.materials_kept, 0, sizeof(rt.materials_kept));
	memset(rt.eval_slots, 0, sizeof(rt.eval_slots));
	rt.default_2d_slot = 0u;
	rt.default_add_slot = 0u;
	rt.default_detail_slot = 0u;
	rt.default_bump_slot = 0u;
	memset(rt.host_images, 0, sizeof(rt.host_images));
	memset(rt.texture_usage, 0, sizeof(rt.texture_usage));
	memset(rt.texture_min_alpha, 0, sizeof(rt.texture_min_alpha));
	rt.hit_ssbo_generation++;
	rt.hit_table_version++;
	rt.hit_version++;
	/* (the emitters' list was in it: made again, a new generation, from the
	next map's) */
	rt.emitters_at = rt.emitters_count = 0;
	rt.emitters_gpu = 0;
	if (rt.emitters_jobs.buffer)
		rt_garbage_add(&rt.emitters_jobs, VK_NULL_HANDLE);
	memset(&rt.emitters_jobs, 0, sizeof(rt.emitters_jobs));
	rt.emitter_sources_made_count = 0;
	memset(rt.emitter_lists, 0, sizeof(rt.emitter_lists));
	rt.emitter_slot_count = 0;
	rt.emitter_key_count = 0;
	rt.emitter_keys_version++;
	rt.glows_kept = 0;
	memset(rt.glow_count, 0, sizeof(rt.glow_count));
	for (id = 0; id < rt.chunk_count; id++)
		rt_garbage_add(&rt.chunks[id], VK_NULL_HANDLE);
	memset(rt.chunks, 0, sizeof(rt.chunks));
	rt.chunk_count = 0;
	rt.chunk_used = 0;
	rt.pending = 0;
	rt.structure_bytes = 0;
}

/* (a logged build) its GPU time, once the GPU has written it */
void rt_build_time_read(void)
{
	uint64_t stamps[2];

	if (!rt.timed || xgpu_vulkan_completed() < rt.timed_serial ||
		rt.query_results(rt.device, rt.times, 0, 2, sizeof(stamps), stamps, sizeof(stamps[0]), VK_QUERY_RESULT_64_BIT) !=
			VK_SUCCESS)
	{
		return;
	}
	rt.timed = 0;
	host_logf(HOST_LOG_INFO, "vulkan: the ray-traced scene's meshes built in %.3f ms of GPU time",
		(double)(stamps[1] - stamps[0]) * (double)rt.timestamp_period * 1.0e-6);
}

/* the meshes' structures' bytes now, after a change */
void rt_live_bytes(VkDeviceSize added, VkDeviceSize taken)
{
	rt.live_bytes += added;
	rt.live_bytes -= taken < rt.live_bytes ? taken : rt.live_bytes;
	if (rt.live_bytes > rt.live_most)
		rt.live_most = rt.live_bytes;
}


/* Release a mesh's separated transparent-glass BLAS and virtual hit-table slot. */
void rt_mesh_glass_release(struct rt_mesh *mesh)
{
	if (!mesh)
		return;
	if (mesh->glass_structure)
	{
		rt_garbage_add_named(mesh->glass_own.buffer ? &mesh->glass_own : NULL, mesh->glass_structure);
		rt_live_bytes(0, mesh->glass_bytes);
		memset(&mesh->glass_own, 0, sizeof(mesh->glass_own));
		mesh->glass_structure = VK_NULL_HANDLE;
		mesh->glass_address = 0;
		mesh->glass_bytes = 0;
	}
	if (mesh->glass_mesh_id >= RT_GLASS_MESH_FIRST &&
		mesh->glass_mesh_id < RT_GLASS_MESH_FIRST + RT_GLASS_MESH_SLOTS)
	{
		uint32_t slot = mesh->glass_mesh_id - RT_GLASS_MESH_FIRST;
		static const uint32_t zeros[4] = { 0u, 0u, 0u, 0u };

		rt.glass_mesh_owner[slot] = 0u;
		if (rt.hit_words)
			rt_hit_write(RT_HIT_MESH + mesh->glass_mesh_id * 4u, zeros, 4u);
		mesh->glass_mesh_id = 0u;
	}
	mesh->glass_src_corners = 0u;
}

/* Partition a rigid indexed mesh's non-opaque range [opaque_count..count) into
 * [opaque_count..cutout_end) alpha-cutout and [cutout_end..count) transparent
 * (XGPU_WORLD_RT_MATERIAL_TRANSPARENT). For mixed meshes (cutout_end > 0 and
 * cutout_end < count), allocates a virtual mesh ID whose RT_HIT_MESH record shares
 * corners/attributes/materials zero-copy with record[3] = cutout_end. */
void rt_mesh_prepare_glass_split(uint32_t id, struct rt_mesh *mesh)
{
	const uint32_t *record;
	uint32_t corners_at, attributes_at, materials_at, opaque, total;
	uint32_t t, cutout_n = 0u, trans_n = 0u, need_reorder = 0u;

	if (!mesh)
		return;
	if (!mesh->indexed || mesh->skinned || !rt.hit_words || !mesh->count ||
		!id || id >= XGPU_STREAM_WORLD_AO_MESHES)
	{
		mesh->cutout_end = mesh->count;
		mesh->pure_transparent = 0u;
		return;
	}
	record = &rt.hit_words[RT_HIT_MESH + id * 4u];
	corners_at = record[0];
	attributes_at = record[1];
	materials_at = record[2];
	opaque = mesh->opaque_count;
	total = mesh->count;
	if (opaque >= total)
	{
		mesh->cutout_end = total;
		mesh->pure_transparent = 0u;
		mesh->glass_src_corners = corners_at;
		return;
	}
	for (t = opaque; t < total; t++)
	{
		uint32_t mw = rt.hit_words[materials_at + (t >> 1u)];
		uint32_t mid = (mw >> ((t & 1u) << 4u)) & 0xFFFFu;
		int is_trans = mid < XGPU_WORLD_RT_MATERIALS &&
			(rt.materials_kept[mid].flags & XGPU_WORLD_RT_MATERIAL_TRANSPARENT) != 0u;

		if (is_trans)
			trans_n++;
		else
		{
			if (trans_n > 0u)
				need_reorder = 1u;
			cutout_n++;
		}
	}
	if (!trans_n)
	{
		mesh->cutout_end = total;
		mesh->pure_transparent = 0u;
		mesh->glass_src_corners = corners_at;
		return;
	}
	if (opaque == 0u && cutout_n == 0u)
	{
		mesh->cutout_end = 0u;
		mesh->pure_transparent = 1u;
		mesh->glass_src_corners = corners_at;
		return;
	}
	if (need_reorder)
	{
		uint32_t n = total - opaque;
		uint32_t face_at = materials_at + (total + 1u) / 2u + mesh->vertex_count * 3u;
		uint32_t clusters_at = rt.hit_words[SCENE_MESH_AT + id * SCENE_MESH_WORDS + SCENE_MESH_CLUSTERS];
		uint32_t *new_corners = malloc((size_t)n * 3u * sizeof(uint32_t));
		uint16_t *new_mats = malloc((size_t)n * sizeof(uint16_t));
		uint32_t *new_faces = malloc((size_t)n * sizeof(uint32_t));
		uint16_t *new_clusters = clusters_at ? malloc((size_t)n * sizeof(uint16_t)) : NULL;

		if (new_corners && new_mats && new_faces && (!clusters_at || new_clusters))
		{
			uint32_t dst_cut = 0u, dst_tr = cutout_n, w0, w1, w;

			for (t = opaque; t < total; t++)
			{
				uint32_t mw = rt.hit_words[materials_at + (t >> 1u)];
				uint32_t mid = (mw >> ((t & 1u) << 4u)) & 0xFFFFu;
				int is_trans = mid < XGPU_WORLD_RT_MATERIALS &&
					(rt.materials_kept[mid].flags & XGPU_WORLD_RT_MATERIAL_TRANSPARENT) != 0u;
				uint32_t dst = is_trans ? dst_tr++ : dst_cut++;

				new_corners[dst * 3u + 0u] = rt.hit_words[corners_at + t * 3u + 0u];
				new_corners[dst * 3u + 1u] = rt.hit_words[corners_at + t * 3u + 1u];
				new_corners[dst * 3u + 2u] = rt.hit_words[corners_at + t * 3u + 2u];
				new_mats[dst] = (uint16_t)mid;
				new_faces[dst] = rt.hit_words[face_at + t];
				if (new_clusters)
				{
					uint32_t cw = rt.hit_words[clusters_at + (t >> 1u)];
					new_clusters[dst] = (uint16_t)((cw >> ((t & 1u) << 4u)) & 0xFFFFu);
				}
			}
			rt_hit_write(corners_at + opaque * 3u, new_corners, n * 3u);
			rt_hit_write(face_at + opaque, new_faces, n);
			w0 = opaque >> 1u;
			w1 = (total - 1u) >> 1u;
			for (w = w0; w <= w1; w++)
			{
				uint32_t t0 = w * 2u, t1 = t0 + 1u;
				uint32_t lo = (t0 < opaque) ? (rt.hit_words[materials_at + w] & 0xFFFFu) : (uint32_t)new_mats[t0 - opaque];
				uint32_t hi = (t1 < total) ? (uint32_t)new_mats[t1 - opaque] : 0u;
				uint32_t packed = lo | (hi << 16u);

				rt_hit_write(materials_at + w, &packed, 1u);
				if (new_clusters)
				{
					uint32_t clo = (t0 < opaque) ? (rt.hit_words[clusters_at + w] & 0xFFFFu) :
						(uint32_t)new_clusters[t0 - opaque];
					uint32_t chi = (t1 < total) ? (uint32_t)new_clusters[t1 - opaque] : 0u;
					uint32_t cpacked = clo | (chi << 16u);

					rt_hit_write(clusters_at + w, &cpacked, 1u);
				}
			}
		}
		else
		{
			/* OOM during reorder: fall back to keeping transparents in main Geometry 1 */
			free(new_corners);
			free(new_mats);
			free(new_faces);
			free(new_clusters);
			mesh->cutout_end = total;
			mesh->pure_transparent = 0u;
			mesh->glass_src_corners = corners_at;
			return;
		}
		free(new_corners);
		free(new_mats);
		free(new_faces);
		free(new_clusters);
	}
	mesh->cutout_end = opaque + cutout_n;
	mesh->pure_transparent = 0u;
	mesh->glass_src_corners = corners_at;
	if (!mesh->glass_mesh_id)
	{
		uint32_t s;

		for (s = 0u; s < RT_GLASS_MESH_SLOTS; s++)
		{
			uint32_t cand = RT_GLASS_MESH_FIRST + s;

			if (!rt.meshes[cand] && !rt.glass_mesh_owner[s])
			{
				rt.glass_mesh_owner[s] = (uint16_t)id;
				mesh->glass_mesh_id = cand;
				break;
			}
		}
	}
	if (mesh->glass_mesh_id)
	{
		uint32_t glass_rec[4];

		glass_rec[0] = corners_at;
		glass_rec[1] = attributes_at;
		glass_rec[2] = materials_at;
		glass_rec[3] = mesh->cutout_end;
		rt_hit_write(RT_HIT_MESH + mesh->glass_mesh_id * 4u, glass_rec, 4u);
		rt_hit_write(SCENE_MESH_AT + mesh->glass_mesh_id * SCENE_MESH_WORDS,
			&rt.hit_words[SCENE_MESH_AT + id * SCENE_MESH_WORDS], SCENE_MESH_WORDS);
	}
	else
	{
		mesh->cutout_end = total;
	}
}

static uint32_t rt_mesh_omm_end(const struct rt_mesh *mesh)
{
	if (!mesh->skinned && mesh->indexed && mesh->glass_mesh_id && mesh->cutout_end <= mesh->count)
		return mesh->cutout_end;
	return mesh->count;
}

static int rt_blas_guest_readable(uint32_t address, uint32_t size)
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

/* Cached minimum mip-0 alpha byte (0..255) for texture slot, or -1 if unknown/unreadable.
 * Exact mip-0 check matching lt2_pt_ser_anyhit.rahit and lt/omm.comp (zero false positives). */
static int rt_slot_min_alpha(uint32_t slot)
{
	const struct xgpu_stream_texture_stage *stage;
	int min_a = -1;

	if (slot >= RT_TEXTURE_SLOTS)
		return -1;
	if (!slot)
		return 255;
	if (rt.texture_min_alpha[slot])
		return rt.texture_min_alpha[slot] <= 256u ? (int)(rt.texture_min_alpha[slot] - 1u) : -1;
	stage = &rt.textures[slot];
	if (stage->source == XGPU_STREAM_SOURCE_NONE)
		return -1;
	if (stage->source == XGPU_STREAM_SOURCE_TEXTURE)
	{
		const uint32_t *header;
		uint32_t data, address;
		struct xgpu_texture_description desc;
		unsigned long level_sz;

		if (!stage->resource || !rt_blas_guest_readable(stage->resource, 5u * sizeof(uint32_t)))
			return -1;
		header = (const uint32_t *)host_pointer(stage->resource);
		if (!header)
			return -1;
		data = header[1];
		if (!data)
			return -1;
		xgpu_texture_describe(stage->resource_format, stage->resource_size, &desc);
		if (desc.cube_map || desc.depth > 1ul || !xgpu_texture_size_supported(&desc))
		{
			rt.texture_min_alpha[slot] = 257u;
			return -1;
		}
		/* Inspect mip 0 only (exact match to textureGrad(..., 0, 0) in anyhit & OMM). */
		desc.levels = 1ul;
		if (desc.format == 0x03ul || desc.format == 0x05ul || desc.format == 0x07ul ||
			desc.format == 0x11ul || desc.format == 0x1cul || desc.format == 0x1eul)
		{
			rt.texture_min_alpha[slot] = 256u;
			return 255;
		}
		level_sz = xgpu_texture_level_size(&desc, 0ul);
		address = HALO_GUEST_WINDOW_BASE | data;
		if (level_sz && level_sz <= 0xfffffffful &&
			(uint64_t)address + level_sz <= (uint64_t)HALO_GUEST_WINDOW_BASE + HALO_GUEST_WINDOW_SIZE &&
			rt_blas_guest_readable(address, (uint32_t)level_sz))
		{
			const unsigned char *src = (const unsigned char *)host_pointer(address);

			if (src)
				min_a = xgpu_texture_minimum_alpha(&desc, src);
		}
	}
	else if (stage->source == XGPU_STREAM_SOURCE_IMAGE)
	{
		if (stage->resource_format == XGPU_STREAM_IMAGE_TEXELS)
		{
			struct xgpu_stream_image_texels texels;
			struct xgpu_texture_description desc;
			unsigned long level_sz;

			if (stage->data && rt_blas_guest_readable(stage->data, (uint32_t)sizeof(texels)))
			{
				const void *hdr_ptr = host_pointer(stage->data);

				if (hdr_ptr)
				{
					memcpy(&texels, hdr_ptr, sizeof(texels));
					if (texels.magic == XGPU_STREAM_IMAGE_TEXELS_MAGIC &&
						texels.width == stage->width && texels.height == stage->height &&
						xgpu_texture_texels_describe(texels.format, texels.width, texels.height,
							texels.pitch, texels.levels, texels.bytes, &desc) == stage->levels)
					{
						desc.levels = 1ul;
						level_sz = xgpu_texture_level_size(&desc, 0ul);
						if (level_sz && level_sz <= texels.bytes &&
							rt_blas_guest_readable(texels.texels, (uint32_t)level_sz))
						{
							const unsigned char *src = (const unsigned char *)host_pointer(texels.texels);

							if (src)
								min_a = xgpu_texture_minimum_alpha(&desc, src);
						}
					}
				}
			}
		}
		else if (stage->resource_format == 0u || stage->resource_format == XGPU_STREAM_IMAGE_RGBA_LEVELS)
		{
			uint64_t px_count = (uint64_t)stage->width * (uint64_t)stage->height;
			uint64_t bytes = px_count * 4u;

			if (stage->data && px_count && stage->width <= 4096u && stage->height <= 4096u &&
				bytes <= 0xffffffffu && rt_blas_guest_readable(stage->data, (uint32_t)bytes))
			{
				const uint8_t *src = (const uint8_t *)host_pointer(stage->data);

				if (src)
				{
					uint32_t least = 255u;
					uint64_t p;

					for (p = 0u; p < px_count && least; p++)
					{
						uint32_t a = src[p * 4u + 3u];
						if (a < least)
							least = a;
					}
					min_a = (int)least;
				}
			}
		}
	}
	rt.texture_min_alpha[slot] = (min_a >= 0 && min_a <= 255) ? (uint16_t)(min_a + 1) : 257u;
	return min_a;
}

/* Exact check: returns 1 iff every mip-0 texel of material's alpha_map strictly
 * passes (alpha > alpha_cutoff) and the material is non-transparent. */
int rt_material_alpha_is_solid(uint32_t material)
{
	const struct xgpu_world_rt_material *kept;
	uint32_t slot;
	int min_a;

	if (material >= XGPU_WORLD_RT_MATERIALS || !rt.hit_materials[material])
		return 0;
	kept = &rt.materials_kept[material];
	if ((kept->flags & XGPU_WORLD_RT_MATERIAL_TRANSPARENT) != 0u)
		return 0;
	if (!isfinite(kept->alpha_cutoff) || kept->alpha_cutoff >= 1.0f)
		return 0;
	if (kept->alpha_cutoff < 0.0f)
		return 1;
	slot = kept->alpha_map < RT_TEXTURE_SLOTS ? kept->alpha_map : RT_TEXTURE_SLOTS - 1u;
	if (!slot)
		return 1.0f > kept->alpha_cutoff ? 1 : 0;
	min_a = rt_slot_min_alpha(slot);
	if (min_a < 0)
		return 0;
	return ((float)min_a * (1.0f / 255.0f)) > kept->alpha_cutoff ? 1 : 0;
}

/* Promote provably-solid triangles in [opaque_count .. omm_end) directly into
 * Geometry 0 (VK_GEOMETRY_OPAQUE_BIT_KHR) before a mesh's first BLAS build.
 * Reorders corners/materials/face_normals/clusters (and mesh->corners for skinned)
 * in-place strictly when no BLAS referencing this mesh is in flight. */
int rt_mesh_promote_solid_cutouts(uint32_t id, struct rt_mesh *mesh, int allow_reorder)
{
	const uint32_t *record;
	uint32_t corners_at, materials_at, opaque, omm_end, total;
	uint32_t t, solid_n = 0u, cutout_n = 0u, need_reorder = 0u;
	uint32_t new_opaque;

	if (!allow_reorder || !mesh || !mesh->indexed || mesh->omm == RT_OMM_MADE || !rt.hit_words || !mesh->count ||
		!id || id >= XGPU_STREAM_WORLD_AO_MESHES)
		return 0;
	if (mesh->skinned)
	{
		uint32_t i;

		if (!mesh->corners.mapped)
			return 0;
		for (i = 0u; i < rt.skinned_count; i++)
		{
			if (rt.skinned[i] && rt.skinned[i]->mesh == id && rt.skinned[i]->built)
				return 0;
		}
	}
	else if (mesh->built || mesh->structure)
	{
		return 0;
	}
	record = &rt.hit_words[RT_HIT_MESH + id * 4u];
	corners_at = record[0];
	materials_at = record[2];
	opaque = mesh->opaque_count;
	total = mesh->count;
	omm_end = rt_mesh_omm_end(mesh);
	if (!corners_at || !materials_at || opaque >= omm_end || omm_end > total)
		return 0;

	for (t = opaque; t < omm_end; t++)
	{
		uint32_t mw = rt.hit_words[materials_at + (t >> 1u)];
		uint32_t mid = (mw >> ((t & 1u) << 4u)) & 0xFFFFu;

		if (rt_material_alpha_is_solid(mid))
		{
			if (cutout_n > 0u)
				need_reorder = 1u;
			solid_n++;
		}
		else
		{
			cutout_n++;
		}
	}
	if (!solid_n)
		return 0;

	if (need_reorder)
	{
		uint32_t n = omm_end - opaque;
		uint32_t face_at = materials_at + (total + 1u) / 2u + mesh->vertex_count * 3u;
		uint32_t clusters_at = rt.hit_words[SCENE_MESH_AT + id * SCENE_MESH_WORDS + SCENE_MESH_CLUSTERS];
		uint32_t *new_corners = malloc((size_t)n * 3u * sizeof(uint32_t));
		uint16_t *new_mats = malloc((size_t)n * sizeof(uint16_t));
		uint32_t *new_faces = malloc((size_t)n * sizeof(uint32_t));
		uint16_t *new_clusters = clusters_at ? malloc((size_t)n * sizeof(uint16_t)) : NULL;

		if (!new_corners || !new_mats || !new_faces || (clusters_at && !new_clusters))
		{
			free(new_corners);
			free(new_mats);
			free(new_faces);
			free(new_clusters);
			return 0;
		}
		{
			uint32_t dst_solid = 0u, dst_cut = solid_n, w0, w1, w;

			for (t = opaque; t < omm_end; t++)
			{
				uint32_t mw = rt.hit_words[materials_at + (t >> 1u)];
				uint32_t mid = (mw >> ((t & 1u) << 4u)) & 0xFFFFu;
				uint32_t dst = rt_material_alpha_is_solid(mid) ? dst_solid++ : dst_cut++;

				new_corners[dst * 3u + 0u] = rt.hit_words[corners_at + t * 3u + 0u];
				new_corners[dst * 3u + 1u] = rt.hit_words[corners_at + t * 3u + 1u];
				new_corners[dst * 3u + 2u] = rt.hit_words[corners_at + t * 3u + 2u];
				new_mats[dst] = (uint16_t)mid;
				new_faces[dst] = rt.hit_words[face_at + t];
				if (new_clusters)
				{
					uint32_t cw = rt.hit_words[clusters_at + (t >> 1u)];
					new_clusters[dst] = (uint16_t)((cw >> ((t & 1u) << 4u)) & 0xFFFFu);
				}
			}
			rt_hit_write(corners_at + opaque * 3u, new_corners, n * 3u);
			if (mesh->skinned && mesh->corners.mapped)
				memcpy((uint32_t *)mesh->corners.mapped + opaque * 3u, new_corners, (size_t)n * 3u * sizeof(uint32_t));
			rt_hit_write(face_at + opaque, new_faces, n);
			w0 = opaque >> 1u;
			w1 = (omm_end - 1u) >> 1u;
			for (w = w0; w <= w1; w++)
			{
				uint32_t t0 = w * 2u, t1 = t0 + 1u;
				uint32_t old_mw = rt.hit_words[materials_at + w];
				uint32_t lo = (t0 < opaque) ? (old_mw & 0xFFFFu) : (uint32_t)new_mats[t0 - opaque];
				uint32_t hi = (t1 < omm_end) ? (uint32_t)new_mats[t1 - opaque] : (old_mw >> 16u);
				uint32_t packed = lo | (hi << 16u);

				rt_hit_write(materials_at + w, &packed, 1u);
				if (new_clusters)
				{
					uint32_t old_cw = rt.hit_words[clusters_at + w];
					uint32_t clo = (t0 < opaque) ? (old_cw & 0xFFFFu) : (uint32_t)new_clusters[t0 - opaque];
					uint32_t chi = (t1 < omm_end) ? (uint32_t)new_clusters[t1 - opaque] : (old_cw >> 16u);
					uint32_t cpacked = clo | (chi << 16u);

					rt_hit_write(clusters_at + w, &cpacked, 1u);
				}
			}
		}
		free(new_corners);
		free(new_mats);
		free(new_faces);
		free(new_clusters);
	}

	new_opaque = opaque + solid_n;
	mesh->opaque_count = new_opaque;
	rt_hit_write(RT_HIT_MESH + id * 4u + 3u, &new_opaque, 1u);
	if (mesh->emitter_materials)
	{
		free(mesh->emitter_materials);
		mesh->emitter_materials = NULL;
		mesh->emitter_material_count = 0;
		mesh->emitter_ranks = 0;
	}
	if (new_opaque >= omm_end)
	{
		/* All non-transparent triangles are now hardware Geometry 0 opaque: no OMM needed. */
		free(mesh->omm_uvs);
		free(mesh->omm_materials);
		mesh->omm_uvs = NULL;
		mesh->omm_materials = NULL;
		mesh->omm = RT_OMM_NONE;
	}
	else if (mesh->omm_materials)
	{
		for (t = new_opaque; t < total; t++)
		{
			uint32_t mw = rt.hit_words[materials_at + (t >> 1u)];
			mesh->omm_materials[t - new_opaque] = (uint16_t)((mw >> ((t & 1u) << 4u)) & 0xFFFFu);
		}
	}
	return (int)solid_n;
}

/* Promote all unbuilt meshes whose alpha maps are now readable and provably 100% solid
 * into Geometry 0 (VK_GEOMETRY_OPAQUE_BIT_KHR) before their first BLAS or OMM build. */
void rt_meshes_promote_solid_alpha(void)
{
	uint32_t id, promoted_meshes = 0u, promoted_tris = 0u;

	if (!rt.ready || !rt.hit_words)
		return;
	for (id = 1u; id < XGPU_STREAM_WORLD_AO_MESHES; id++)
	{
		struct rt_mesh *mesh = rt.meshes[id];
		int n;

		if (!mesh || !mesh->indexed || mesh->opaque_count >= rt_mesh_omm_end(mesh))
			continue;
		if (!mesh->skinned && (mesh->built || mesh->structure))
			continue;
		n = rt_mesh_promote_solid_cutouts(id, mesh, 1);
		if (n > 0)
		{
			promoted_meshes++;
			promoted_tris += (uint32_t)n;
		}
	}
	if (promoted_meshes)
	{
		rt.meshes_serial++;
		host_logf(HOST_LOG_INFO, "vulkan: promoted %u provably-solid alpha-tested triangles across %u unbuilt meshes "
			"to Geometry 0 opaque", promoted_tris, promoted_meshes);
	}
}

/* a mesh's temporary build-input staging bytes: unindexed meshes copy their
triangles; indexed meshes build directly from rt.hit_buffer (0 bytes staged) */
static VkDeviceSize rt_mesh_input_bytes(const struct rt_mesh *mesh)
{
	if (mesh->indexed)
		return 0;
	return ((VkDeviceSize)mesh->count * 36u + 15u) & ~(VkDeviceSize)15u;
}


/* the meshes not yet built, built in one call into the early commands (a
mesh that cannot be is left out from then on). Under live gameplay
(!rt_settling), always build structure meshes immediately so level geometry
never misses a frame, and budget non-structure dynamic batches across frames. */
void rt_meshes_build(VkCommandBuffer commands)
{
	VkAccelerationStructureBuildGeometryInfoKHR *infos = NULL;
	VkAccelerationStructureGeometryKHR *geometries = NULL;
	VkAccelerationStructureBuildRangeInfoKHR *ranges = NULL;
	const VkAccelerationStructureBuildRangeInfoKHR **range_pointers = NULL;
	struct rt_buffer vertices, scratch;
	VkDeviceSize vertex_bytes = 0, scratch_bytes = 0, *scratch_offsets = NULL, built_bytes = 0, largest_bytes = 0;
	uint32_t *selected = NULL, selected_count = 0, selected_triangles = 0;
	unsigned char required[XGPU_STREAM_WORLD_AO_MESHES];
	uint32_t id, count = 0, index, triangles = 0, largest = 0, s;
	VkMemoryBarrier barrier;
	int logged, own, alloc_ok = 0;
	uint32_t geometry_count = 0;

	if (!rt.pending)
		return;
	rt_meshes_promote_solid_alpha();
	memset(&vertices, 0, sizeof(vertices));
	memset(&scratch, 0, sizeof(scratch));
	memset(required, 0, sizeof(required));
	if (!rt_settling_get())
	{
		for (index = 0; index < rt.given_count; index++)
		{
			uint32_t mid = rt.given[index].mesh;

			if (rt.given[index].kind == XGPU_WORLD_AO_INSTANCE_STRUCTURE && mid < XGPU_STREAM_WORLD_AO_MESHES)
				required[mid] = 1;
		}
	}
	selected = malloc(rt.pending * sizeof(*selected));
	if (!selected)
		goto done;
	if (rt_settling_get())
	{
		for (id = 1; id < XGPU_STREAM_WORLD_AO_MESHES && selected_count < rt.pending; id++)
		{
			if (rt.meshes[id] && !rt.meshes[id]->skinned && !rt.meshes[id]->built)
				selected[selected_count++] = id;
		}
	}
	else
	{
		/* Pass 1: all structure & large meshes (never defer level geometry). */
		for (id = 1; id < XGPU_STREAM_WORLD_AO_MESHES && selected_count < rt.pending; id++)
		{
			struct rt_mesh *mesh = rt.meshes[id];

			if (!mesh || mesh->skinned || mesh->built)
				continue;
			if (required[id] || mesh->count >= RT_OWN_TRIANGLES)
			{
				selected[selected_count++] = id;
				selected_triangles += mesh->count;
			}
		}
		/* Pass 2: remaining dynamic/glow/pane meshes up to live-frame budget
		(always build at least 1 mesh so progress is guaranteed). */
		for (id = 1; id < XGPU_STREAM_WORLD_AO_MESHES && selected_count < rt.pending; id++)
		{
			struct rt_mesh *mesh = rt.meshes[id];

			if (!mesh || mesh->skinned || mesh->built || required[id] || mesh->count >= RT_OWN_TRIANGLES)
				continue;
			if (selected_count > 0 && (selected_count >= 16u || selected_triangles >= 16384u))
				break;
			selected[selected_count++] = id;
			selected_triangles += mesh->count;
		}
	}
	if (!selected_count)
	{
		alloc_ok = 1;
		goto done;
	}
	/* (the meshes' structures and addresses as the instances name them) */
	rt.instances_serial++;
	infos = calloc(selected_count * 2u, sizeof(*infos));
	/* (up to two geometries for main BLAS + two geometries for companion glass BLAS) */
	geometries = calloc(selected_count * 4u, sizeof(*geometries));
	ranges = calloc(selected_count * 4u, sizeof(*ranges));
	range_pointers = calloc(selected_count * 2u, sizeof(*range_pointers));
	scratch_offsets = calloc(selected_count * 2u, sizeof(*scratch_offsets));
	if (!infos || !geometries || !ranges || !range_pointers || !scratch_offsets)
		goto done;
	for (s = 0; s < selected_count; s++)
		vertex_bytes += rt_mesh_input_bytes(rt.meshes[selected[s]]);
	if (vertex_bytes && !rt_buffer_make(vertex_bytes, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, 1,
		&vertices))
		goto done;
	alloc_ok = 1;
	vertex_bytes = 0;
	for (s = 0; s < selected_count; s++)
	{
		struct rt_mesh *mesh = rt.meshes[selected[s]];
		const uint32_t *record;
		VkAccelerationStructureBuildSizesInfoKHR sizes;
		VkAccelerationStructureCreateInfoKHR create;
		VkAccelerationStructureDeviceAddressInfoKHR address;
		VkAccelerationStructureGeometryKHR *geometry = &geometries[geometry_count];
		VkAccelerationStructureBuildGeometryInfoKHR *info = &infos[count];
		uint32_t primitives[2], geometry_index, mesh_geometries, main_end;

		if (!mesh || mesh->built)
			continue;
		record = mesh->indexed ? &rt.hit_words[RT_HIT_MESH + selected[s] * 4u] : NULL;
		if (mesh->indexed && !mesh->skinned && record && record[0] != mesh->glass_src_corners)
		{
			rt_mesh_glass_release(mesh);
			rt_mesh_prepare_glass_split(selected[s], mesh);
		}
		/* (left out from now on, whether it is built or not) */
		mesh->built = 1;
		/* its geometries: a mesh of triangles' one, an indexed one's opaque
		triangles (geometry 0, opaque: never a ray's candidate) and, where
		it has them, its alpha-tested ones (geometry 1, which the pass's
		candidate loop tests), built directly from rt.hit_buffer. When transparent
		triangles are split into mesh->glass_structure, main BLAS stops at cutout_end. */
		main_end = (mesh->indexed && !mesh->skinned && mesh->glass_mesh_id && mesh->cutout_end <= mesh->count) ?
			mesh->cutout_end : mesh->count;
		mesh_geometries = mesh->indexed && mesh->opaque_count < main_end ? 2 : 1;
		primitives[0] = mesh->indexed ? mesh->opaque_count : mesh->count;
		primitives[1] = main_end - primitives[0];
		for (geometry_index = 0; geometry_index < mesh_geometries; geometry_index++)
		{
			VkAccelerationStructureGeometryKHR *each = &geometry[geometry_index];

			each->sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
			each->geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
			each->geometry.triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
			each->geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
			each->geometry.triangles.vertexStride = 12;
			if (mesh->indexed)
			{
				each->geometry.triangles.vertexData.deviceAddress = rt.hit_buffer.address +
					(VkDeviceSize)(record[2] + (mesh->count + 1u) / 2u) * 4u;
				each->geometry.triangles.maxVertex = mesh->vertex_count - 1;
				each->geometry.triangles.indexType = VK_INDEX_TYPE_UINT32;
				each->geometry.triangles.indexData.deviceAddress = rt.hit_buffer.address +
					(VkDeviceSize)record[0] * 4u;
			}
			else
			{
				each->geometry.triangles.vertexData.deviceAddress = vertices.address + vertex_bytes;
				each->geometry.triangles.maxVertex = mesh->count * 3 - 1;
				each->geometry.triangles.indexType = VK_INDEX_TYPE_NONE_KHR;
			}
			each->flags = geometry_index == 0 ? VK_GEOMETRY_OPAQUE_BIT_KHR :
				VK_GEOMETRY_NO_DUPLICATE_ANY_HIT_INVOCATION_BIT_KHR;
			/* (its alpha-tested triangles' micromap, once made) */
			if (geometry_index == 1 && mesh->omm == RT_OMM_MADE)
				each->geometry.triangles.pNext = &mesh->micromap_link;
			ranges[geometry_count + geometry_index].primitiveCount = primitives[geometry_index];
			/* (the alpha-tested ones' corners after the opaque ones', in bytes) */
			ranges[geometry_count + geometry_index].primitiveOffset = geometry_index ? primitives[0] * 12u : 0;
		}
		if (!mesh->indexed)
		{
			memcpy((unsigned char *)vertices.mapped + vertex_bytes, mesh->triangles, (size_t)mesh->count * 36u);
			vertex_bytes += rt_mesh_input_bytes(mesh);
		}
		own = mesh->count >= RT_OWN_TRIANGLES;
		info->sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
		info->type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
		info->flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR |
			(own && rt.compacted_sizes ? VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR : 0) |
			rt_blas_data_access_flag();
		info->mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
		info->geometryCount = mesh_geometries;
		info->pGeometries = geometry;
		memset(&sizes, 0, sizeof(sizes));
		sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
		rt.sizes(rt.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, info, primitives, &sizes);
		memset(&create, 0, sizeof(create));
		create.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
		create.size = sizes.accelerationStructureSize;
		create.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
		if (own)
		{
			if (rt_buffer_make(sizes.accelerationStructureSize, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, 0,
				&mesh->own))
				create.buffer = mesh->own.buffer;
		}
		else if (!rt_storage_take(sizes.accelerationStructureSize, &create.buffer, &create.offset))
			create.buffer = VK_NULL_HANDLE;
		if (!create.buffer || rt.create(rt.device, &create, NULL, &mesh->structure) != VK_SUCCESS)
		{
			mesh->structure = VK_NULL_HANDLE;
			if (mesh->own.buffer)
				rt_buffer_free(&mesh->own);
			continue;
		}
		mesh->bytes = sizes.accelerationStructureSize;
		rt_live_bytes(mesh->bytes, 0);
		memset(&address, 0, sizeof(address));
		address.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
		address.accelerationStructure = mesh->structure;
		mesh->address = rt.structure_address(rt.device, &address);
		info->dstAccelerationStructure = mesh->structure;
		built_bytes += sizes.accelerationStructureSize;
		triangles += mesh->count;
		if (mesh->count > largest)
		{
			largest = mesh->count;
			largest_bytes = sizes.accelerationStructureSize;
		}
		scratch_offsets[count] = scratch_bytes;
		scratch_bytes += (sizes.buildScratchSize + rt.scratch_alignment - 1) & ~(VkDeviceSize)(rt.scratch_alignment - 1);
		range_pointers[count] = &ranges[geometry_count];
		geometry_count += mesh_geometries;
		count++;
		/* Companion transparent-glass BLAS (Geometry 0 = 0 tris, Geometry 1 = [cutout_end..count))
		 * so shaders see gl_GeometryIndexEXT == 1 and virtual glass_mesh_id decodes exact primitives. */
		if (mesh->indexed && !mesh->skinned && mesh->glass_mesh_id &&
			mesh->cutout_end < mesh->count && !mesh->glass_structure)
		{
			VkAccelerationStructureGeometryKHR *ggeom = &geometries[geometry_count];
			VkAccelerationStructureBuildGeometryInfoKHR *ginfo = &infos[count];
			uint32_t gprim[2];
			int gown;

			gprim[0] = 0u;
			gprim[1] = mesh->count - mesh->cutout_end;
			for (geometry_index = 0; geometry_index < 2u; geometry_index++)
			{
				VkAccelerationStructureGeometryKHR *each = &ggeom[geometry_index];

				each->sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
				each->geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
				each->geometry.triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
				each->geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
				each->geometry.triangles.vertexStride = 12;
				each->geometry.triangles.vertexData.deviceAddress = rt.hit_buffer.address +
					(VkDeviceSize)(record[2] + (mesh->count + 1u) / 2u) * 4u;
				each->geometry.triangles.maxVertex = mesh->vertex_count - 1;
				each->geometry.triangles.indexType = VK_INDEX_TYPE_UINT32;
				each->geometry.triangles.indexData.deviceAddress = rt.hit_buffer.address +
					(VkDeviceSize)record[0] * 4u;
				each->flags = geometry_index == 0 ? VK_GEOMETRY_OPAQUE_BIT_KHR :
					VK_GEOMETRY_NO_DUPLICATE_ANY_HIT_INVOCATION_BIT_KHR;
				ranges[geometry_count + geometry_index].primitiveCount = gprim[geometry_index];
				ranges[geometry_count + geometry_index].primitiveOffset = geometry_index ? mesh->cutout_end * 12u : 0u;
			}
			gown = gprim[1] >= RT_OWN_TRIANGLES;
			ginfo->sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
			ginfo->type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
			ginfo->flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR | rt_blas_data_access_flag();
			ginfo->mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
			ginfo->geometryCount = 2u;
			ginfo->pGeometries = ggeom;
			memset(&sizes, 0, sizeof(sizes));
			sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
			rt.sizes(rt.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, ginfo, gprim, &sizes);
			memset(&create, 0, sizeof(create));
			create.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
			create.size = sizes.accelerationStructureSize;
			create.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
			if (gown)
			{
				if (rt_buffer_make(sizes.accelerationStructureSize,
					VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, 0, &mesh->glass_own))
					create.buffer = mesh->glass_own.buffer;
			}
			else if (!rt_storage_take(sizes.accelerationStructureSize, &create.buffer, &create.offset))
				create.buffer = VK_NULL_HANDLE;
			if (create.buffer && rt.create(rt.device, &create, NULL, &mesh->glass_structure) == VK_SUCCESS)
			{
				mesh->glass_bytes = sizes.accelerationStructureSize;
				rt_live_bytes(mesh->glass_bytes, 0);
				memset(&address, 0, sizeof(address));
				address.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
				address.accelerationStructure = mesh->glass_structure;
				mesh->glass_address = rt.structure_address(rt.device, &address);
				ginfo->dstAccelerationStructure = mesh->glass_structure;
				built_bytes += sizes.accelerationStructureSize;
				scratch_offsets[count] = scratch_bytes;
				scratch_bytes += (sizes.buildScratchSize + rt.scratch_alignment - 1) &
					~(VkDeviceSize)(rt.scratch_alignment - 1);
				range_pointers[count] = &ranges[geometry_count];
				geometry_count += 2u;
				count++;
				host_logf(HOST_LOG_INFO, "vulkan: glass BLAS split for mesh %u -> virtual %u "
					"(%u opaque, %u cutout, %u glass tris, %.1f KB)", selected[s], mesh->glass_mesh_id,
					mesh->opaque_count, mesh->cutout_end - mesh->opaque_count, gprim[1],
					(double)mesh->glass_bytes / 1024.0);
			}
			else
			{
				mesh->glass_structure = VK_NULL_HANDLE;
				if (mesh->glass_own.buffer)
					rt_buffer_free(&mesh->glass_own);
			}
		}
	}
	if (!count)
		goto done;
	if (!rt_buffer_make(scratch_bytes + rt.scratch_alignment, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 0, &scratch))
	{
		/* (none built: their structures let go of, never named) */
		for (index = 0; index < count; index++)
		{
			for (id = 1; id < XGPU_STREAM_WORLD_AO_MESHES; id++)
			{
				if (rt.meshes[id] && rt.meshes[id]->structure == infos[index].dstAccelerationStructure)
				{
					rt_garbage_add(rt.meshes[id]->own.buffer ? &rt.meshes[id]->own : NULL, rt.meshes[id]->structure);
					memset(&rt.meshes[id]->own, 0, sizeof(rt.meshes[id]->own));
					rt.meshes[id]->structure = VK_NULL_HANDLE;
					rt_live_bytes(0, rt.meshes[id]->bytes);
				}
				if (rt.meshes[id] && rt.meshes[id]->glass_structure == infos[index].dstAccelerationStructure)
				{
					rt_garbage_add(rt.meshes[id]->glass_own.buffer ? &rt.meshes[id]->glass_own : NULL,
						rt.meshes[id]->glass_structure);
					memset(&rt.meshes[id]->glass_own, 0, sizeof(rt.meshes[id]->glass_own));
					rt.meshes[id]->glass_structure = VK_NULL_HANDLE;
					rt.meshes[id]->glass_address = 0;
					rt_live_bytes(0, rt.meshes[id]->glass_bytes);
					rt.meshes[id]->glass_bytes = 0;
				}
			}
		}
		goto done;
	}
	for (index = 0; index < count; index++)
	{
		VkDeviceAddress at = (scratch.address + rt.scratch_alignment - 1) & ~(VkDeviceAddress)(rt.scratch_alignment - 1);

		infos[index].scratchData.deviceAddress = at + scratch_offsets[index];
	}
	logged = largest >= RT_LOGGED_TRIANGLES;
	if (logged && rt.times && !rt.timed)
	{
		rt.reset_queries(commands, rt.times, 0, 2);
		rt.timestamp(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, rt.times, 0);
	}
	rt.build(commands, count, infos, range_pointers);
	rt.structure_bytes += built_bytes;
	if (logged)
	{
		if (rt.times && !rt.timed)
		{
			rt.timestamp(commands, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, rt.times, 1);
			rt.timed = 1;
			rt.timed_serial = xgpu_vulkan_serial();
		}
		host_logf(HOST_LOG_INFO, "vulkan: the ray-traced scene's meshes built: %u, %u triangles, %.2f MB of structures "
			"(the largest %u triangles, %.2f MB, %.1f B a triangle), %.2f MB of scratch; %.2f MB of meshes built so far, "
			"%.2f MB now (at most %.2f MB)", count, triangles, (double)built_bytes / 1048576.0, largest,
			(double)largest_bytes / 1048576.0, (double)largest_bytes / (double)largest, (double)scratch_bytes / 1048576.0,
			(double)rt.structure_bytes / 1048576.0, (double)rt.live_bytes / 1048576.0, (double)rt.live_most / 1048576.0);
	}
	/* (the meshes built before the scene that names them) */
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
	barrier.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
	rt.barrier(commands, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
		VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
		rt_ser_stage_bit(),
		0, 1, &barrier, 0, NULL, 0, NULL);
done:
	/* (every mesh tried: their triangles let go of, but a posed one's whose
	micromap is yet to be made, which is built again with it; recount pending
	for any meshes deferred by the live-frame budget) */
	rt.pending = 0;
	for (id = 1; id < XGPU_STREAM_WORLD_AO_MESHES; id++)
	{
		struct rt_mesh *mesh = rt.meshes[id];

		if (!mesh)
			continue;
		if (mesh->built && mesh->omm != RT_OMM_WANTED)
		{
			free(mesh->triangles);
			mesh->triangles = NULL;
		}
		else if (alloc_ok && !mesh->skinned && !mesh->built)
			rt.pending++;
	}
	if (vertices.buffer)
		rt_garbage_add(&vertices, VK_NULL_HANDLE);
	if (scratch.buffer)
		rt_garbage_add(&scratch, VK_NULL_HANDLE);
	free(selected);
	free(infos);
	free(geometries);
	free(ranges);
	free(range_pointers);
	free(scratch_offsets);
}

/* the large meshes built (their builds' barrier recorded) and not yet
compacted: their compacted sizes asked, where none are being, read a few
frames later */
void rt_compaction_ask(VkCommandBuffer commands)
{
	VkAccelerationStructureKHR structures[RT_COMPACTED];
	uint32_t id, count = 0;

	if (!rt.compacted_sizes || rt.compacted_count)
		return;
	for (id = 1; id < XGPU_STREAM_WORLD_AO_MESHES && count < RT_COMPACTED; id++)
	{
		struct rt_mesh *mesh = rt.meshes[id];

		if (!mesh || !mesh->built || !mesh->structure || !mesh->own.buffer || mesh->compaction_asked)
			continue;
		/* Don't waste a compaction copy on a non-OMM BLAS whose OMM is ready to
		replace it on the next frame. */
		if (mesh->omm == RT_OMM_WANTED && rt.micromaps && !rt.omm_failed && rt_omm_ready(mesh))
			continue;
		mesh->compaction_asked = 1;
		mesh->compacting = count + 1;
		structures[count] = mesh->structure;
		rt.compacted_ids[count++] = id;
	}
	if (!count)
		return;
	rt.reset_queries(commands, rt.compacted_sizes, 0, count);
	rt.properties(commands, count, structures, VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR,
		rt.compacted_sizes, 0);
	rt.compacted_count = count;
	rt.compacted_serial = xgpu_vulkan_serial();
}

/* the large meshes whose compacted sizes the GPU has written, copied into
structures of those sizes (in the early commands, before the scene that
names them), the first let go of */
void rt_meshes_compact(VkCommandBuffer commands)
{
	VkDeviceSize sizes[RT_COMPACTED];
	VkDeviceSize before = 0, after = 0;
	uint32_t index, copied = 0;

	if (rt.query_results(rt.device, rt.compacted_sizes, 0, rt.compacted_count, sizeof(sizes), sizes, sizeof(sizes[0]),
		VK_QUERY_RESULT_64_BIT) != VK_SUCCESS)
	{
		rt.compacted_count = 0;
		return;
	}
	for (index = 0; index < rt.compacted_count; index++)
	{
		uint32_t id = rt.compacted_ids[index];
		struct rt_mesh *mesh = id ? rt.meshes[id] : NULL;
		VkAccelerationStructureCreateInfoKHR create;
		VkCopyAccelerationStructureInfoKHR copy;
		VkAccelerationStructureDeviceAddressInfoKHR address;
		VkAccelerationStructureKHR compact = VK_NULL_HANDLE;
		struct rt_buffer buffer;

		if (!mesh || !mesh->structure || mesh->compacting != index + 1)
			continue;
		mesh->compacting = 0;
		if (!sizes[index] || sizes[index] >= mesh->bytes ||
			!rt_buffer_make(sizes[index], VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, 0, &buffer))
			continue;
		memset(&create, 0, sizeof(create));
		create.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
		create.buffer = buffer.buffer;
		create.size = sizes[index];
		create.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
		if (rt.create(rt.device, &create, NULL, &compact) != VK_SUCCESS)
		{
			rt_buffer_free(&buffer);
			continue;
		}
		memset(&copy, 0, sizeof(copy));
		copy.sType = VK_STRUCTURE_TYPE_COPY_ACCELERATION_STRUCTURE_INFO_KHR;
		copy.src = mesh->structure;
		copy.dst = compact;
		copy.mode = VK_COPY_ACCELERATION_STRUCTURE_MODE_COMPACT_KHR;
		rt.copy(commands, &copy);
		rt_garbage_add_named(&mesh->own, mesh->structure);
		mesh->own = buffer;
		mesh->structure = compact;
		memset(&address, 0, sizeof(address));
		address.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
		address.accelerationStructure = compact;
		mesh->address = rt.structure_address(rt.device, &address);
		before += mesh->bytes;
		after += sizes[index];
		rt_live_bytes(sizes[index], mesh->bytes);
		mesh->bytes = sizes[index];
		copied++;
	}
	rt.compacted_count = 0;
	if (copied)
	{
		VkMemoryBarrier barrier;

		memset(&barrier, 0, sizeof(barrier));
		barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
		barrier.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
		barrier.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
		rt.barrier(commands, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
			VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, 0, 1, &barrier, 0, NULL, 0, NULL);
		/* (the scene built again, naming the compacted ones) */
		rt.given_new = 1;
		rt.instances_serial++;
		host_logf(HOST_LOG_INFO, "vulkan: the ray-traced scene's meshes compacted: %u, %.2f MB to %.2f MB; %.2f MB of "
			"meshes now", copied, (double)before / 1048576.0, (double)after / 1048576.0, (double)rt.live_bytes / 1048576.0);
	}
}

/* ---------- opacity micromaps (VK_EXT_opacity_micromap)

An indexed mesh's alpha-tested triangles (its geometry 1) are candidates:
the pass reads each one's alpha map where a ray meets it (the old light pass's
candidate_taken). Where the device has opacity micromaps, once the maps of
a mesh's alpha-tested triangles are found, each triangle is cut into
micro-triangles (4^level, a micro-triangle about a texel of the map's
largest level: the triangle's area in those texels, to the device's most
levels) and each one's state found by lt/omm.comp from the very maps the
pass reads: opaque where every read inside it passes the test, transparent
where every one fails, unknown otherwise. The hardware then takes or passes
the hits on the first two with no shader, and only the unknown ones are
candidates as before: exact (omm.comp says why). A transparent material's
triangles (glass, water: tinted) stay candidates (their special index
FULLY_UNKNOWN_OPAQUE). The mesh's structure is built again naming its
micromap (a posed one's: kept positions and corners; a skinned one's
objects': built anew at their next skinning). */

void rt_omm_free(struct rt_mesh *mesh)
{
	free(mesh->omm_uvs);
	free(mesh->omm_materials);
	mesh->omm_uvs = NULL;
	mesh->omm_materials = NULL;
	/* (held as the mesh's structure is, rt_garbage_add_named: the structure
	the current scene may still name was built with the micromap, which
	its traversals read; let go of by the serial alone, its block's range
	could be another's while that scene is drawn) */
	if (mesh->micromap || mesh->micromap_storage.buffer)
	{
		uint32_t at = rt.garbage_count;

		rt_garbage_add_named(mesh->micromap_storage.buffer ? &mesh->micromap_storage : NULL, VK_NULL_HANDLE);
		if (rt.garbage_count == at + 1)
			rt.garbage[at].micromap = mesh->micromap;
		else if (mesh->micromap)
			rt.destroy_micromap(rt.device, mesh->micromap, NULL);
	}
	if (mesh->micromap_indices.buffer)
		rt_garbage_add_named(&mesh->micromap_indices, VK_NULL_HANDLE);
	mesh->micromap = VK_NULL_HANDLE;
	memset(&mesh->micromap_storage, 0, sizeof(mesh->micromap_storage));
	memset(&mesh->micromap_indices, 0, sizeof(mesh->micromap_indices));
	mesh->omm = RT_OMM_NONE;
}

/* a material's alpha map's size (its largest level's texels, 1 by 1 where
it has none: the stand-in's); FALSE where its map is not yet found (its
slot's view the stand-in, or none) */
static int rt_omm_map_levels(uint32_t material, uint32_t *width, uint32_t *height, uint32_t *levels);
static int rt_omm_map_size(uint32_t material, uint32_t *width, uint32_t *height)
{
	uint32_t levels;

	return rt_omm_map_levels(material, width, height, &levels);
}

/* rt_omm_map_size's, and its levels (lt/omm_windows.comp's, the windows'
words of each) */
static int rt_omm_map_levels(uint32_t material, uint32_t *width, uint32_t *height, uint32_t *levels)
{
	const struct xgpu_world_rt_material *kept = &rt.materials_kept[material];
	uint32_t slot = kept->alpha_map < RT_TEXTURE_SLOTS ? kept->alpha_map : RT_TEXTURE_SLOTS - 1;
	struct xgpu_vulkan_image *image;

	*width = *height = *levels = 1;
	/* (slot 0: none, the stand-in read as it always is) */
	if (!slot)
		return 1;
	if (!rt.stand_in || !rt.texture_views[slot] || rt_view_is_stand_in(rt.texture_views[slot]))
		return 0;
	if (rt.textures[slot].source != XGPU_STREAM_SOURCE_TEXTURE && rt.textures[slot].source != XGPU_STREAM_SOURCE_IMAGE)
		return 0;
	image = xgpu_vulkan_textures_get(&rt.textures[slot]);
	if (!image || xgpu_vulkan_image_view(image) != rt.texture_views[slot])
		return 0;
	*width = xgpu_vulkan_image_description(image)->width;
	*height = xgpu_vulkan_image_description(image)->height;
	*levels = xgpu_vulkan_image_description(image)->levels ? xgpu_vulkan_image_description(image)->levels : 1;
	return 1;
}

/* whether a mesh's micromap can be made now (its alpha maps found; allowed
before the mesh's first BLAS build so rt_omm_make + rt_meshes_build produce the
OMM BLAS in a single pass, and never while compaction is under way) */
int rt_omm_ready(const struct rt_mesh *mesh)
{
	uint32_t index, width, height, omm_end = rt_mesh_omm_end(mesh);

	if (mesh->omm != RT_OMM_WANTED || (!mesh->skinned && mesh->compacting))
		return 0;
	if (omm_end <= mesh->opaque_count)
		return 0;
	for (index = 0; index < omm_end - mesh->opaque_count; index++)
	{
		uint32_t material = mesh->omm_materials[index];

		/* (a part's triangles are together: its material asked once) */
		if (index && material == mesh->omm_materials[index - 1u])
			continue;
		if (!(rt.materials_kept[material].flags & XGPU_WORLD_RT_MATERIAL_TRANSPARENT) &&
			!rt_material_alpha_is_solid(material) &&
			!rt_omm_map_size(material, &width, &height))
			return 0;
	}
	return 1;
}

int rt_omm_due(void)
{
	uint32_t id;

	if (!rt.micromaps || rt.omm_failed)
		return 0;
	for (id = 1; id < XGPU_STREAM_WORLD_AO_MESHES; id++)
	{
		if (rt.meshes[id] && rt_omm_ready(rt.meshes[id]))
			return 1;
	}
	return 0;
}

/* the classifying kernel's pipeline, layout and sets (FALSE: none: no
micromap is made) */
int rt_omm_pipeline_make(void)
{
	VkShaderModule module, windows_module;
	VkDescriptorSetLayoutBinding bindings[3];
	VkDescriptorSetLayoutCreateInfo layout;
	VkDescriptorSetLayout set_layouts[2];
	VkPipelineLayoutCreateInfo pipeline_layout;
	VkComputePipelineCreateInfo pipeline;
	VkDescriptorPoolSize size;
	VkDescriptorPoolCreateInfo pool;
	VkDescriptorSetLayout layouts[RT_OMM_SETS];
	VkDescriptorSetAllocateInfo allocate;
	uint32_t which;

	if (rt.omm_pipeline)
		return 1;
	if (rt.omm_failed || !rt.create_pipeline_layout || !rt.create_compute || !rt.bind_pipeline || !rt.bind_sets ||
		!rt.dispatch || !rt.fill || !rt.hit_layout || !(module = xgpu_vulkan_lt_kernel("omm.comp")) ||
		!(windows_module = xgpu_vulkan_lt_kernel("omm_windows.comp")))
		goto failed;
	memset(bindings, 0, sizeof(bindings));
	for (which = 0; which < 3; which++)
	{
		bindings[which].binding = which;
		bindings[which].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		bindings[which].descriptorCount = 1;
		bindings[which].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	}
	memset(&layout, 0, sizeof(layout));
	layout.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	layout.bindingCount = 3;
	layout.pBindings = bindings;
	if (rt.create_layout(rt.device, &layout, NULL, &rt.omm_layout) != VK_SUCCESS)
		goto failed;
	set_layouts[0] = rt.omm_layout;
	set_layouts[1] = rt.hit_layout;
	memset(&pipeline_layout, 0, sizeof(pipeline_layout));
	pipeline_layout.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	pipeline_layout.setLayoutCount = 2;
	pipeline_layout.pSetLayouts = set_layouts;
	if (rt.create_pipeline_layout(rt.device, &pipeline_layout, NULL, &rt.omm_pipeline_layout) != VK_SUCCESS)
		goto failed;
	memset(&pipeline, 0, sizeof(pipeline));
	pipeline.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
	pipeline.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	pipeline.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	pipeline.stage.module = module;
	pipeline.stage.pName = "main";
	pipeline.layout = rt.omm_pipeline_layout;
	if (rt.create_compute(rt.device, xgpu_vulkan_pipeline_cache(), 1, &pipeline, NULL, &rt.omm_pipeline) != VK_SUCCESS)
	{
		rt.omm_pipeline = VK_NULL_HANDLE;
		goto failed;
	}
	xgpu_vulkan_pipeline_cache_grew(1);
	/* (the windows' kernel: the same layout and sets, lt/omm_windows.comp) */
	pipeline.stage.module = windows_module;
	if (rt.create_compute(rt.device, xgpu_vulkan_pipeline_cache(), 1, &pipeline, NULL, &rt.omm_windows_pipeline) != VK_SUCCESS)
	{
		rt.omm_windows_pipeline = VK_NULL_HANDLE;
		goto failed;
	}
	xgpu_vulkan_pipeline_cache_grew(1);
	size.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	size.descriptorCount = RT_OMM_SETS * 3u;
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool.maxSets = RT_OMM_SETS;
	pool.poolSizeCount = 1;
	pool.pPoolSizes = &size;
	if (rt.create_pool(rt.device, &pool, NULL, &rt.omm_pool) != VK_SUCCESS)
		goto failed;
	for (which = 0; which < RT_OMM_SETS; which++)
		layouts[which] = rt.omm_layout;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocate.descriptorPool = rt.omm_pool;
	allocate.descriptorSetCount = RT_OMM_SETS;
	allocate.pSetLayouts = layouts;
	if (rt.allocate_sets(rt.device, &allocate, rt.omm_sets) != VK_SUCCESS)
		goto failed;
	return 1;
failed:
	rt.omm_failed = 1;
	host_logf(HOST_LOG_WARN, "vulkan: the ray-traced scene's opacity micromaps cannot be made: alpha-tested triangles "
		"read by the shaders alone");
	if (rt.omm_pipeline)
		rt.destroy_pipeline(rt.device, rt.omm_pipeline, NULL);
	rt.omm_pipeline = VK_NULL_HANDLE;
	if (rt.omm_windows_pipeline)
		rt.destroy_pipeline(rt.device, rt.omm_windows_pipeline, NULL);
	rt.omm_windows_pipeline = VK_NULL_HANDLE;
	return 0;
}

/* a triangle's subdivision level: a micro-triangle about a texel of its
map's largest level (the triangle's area in those texels; 0 where it has
none), and no more micro-triangles than its map has texels (a triangle
over the map repeated many times, a tiled grate's: its states' memory
bounded by its map's, the repeats it spans left unknown where they mix),
to the device's most */
static uint32_t rt_omm_level(const struct rt_mesh *mesh, uint32_t id, uint32_t triangle, uint32_t width, uint32_t height)
{
	const struct xgpu_world_rt_material *kept = &rt.materials_kept[mesh->omm_materials[triangle - mesh->opaque_count]];
	/* (its corners in the hit table's CPU copy: written in
	xgpu_vulkan_rt_mesh_indexed) */
	const uint32_t *corners = &(rt.hit_words + rt.hit_words[RT_HIT_MESH + id * 4u])[triangle * 3u];
	const float *a = &mesh->omm_uvs[corners[0] * 2u], *b = &mesh->omm_uvs[corners[1] * 2u];
	const float *c = &mesh->omm_uvs[corners[2] * 2u];
	double su = fabs((double)kept->alpha_scale[0]) * (double)width;
	double sv = fabs((double)kept->alpha_scale[1]) * (double)height;
	double ab_u = (double)(b[0] - a[0]) * su, ab_v = (double)(b[1] - a[1]) * sv;
	double bc_u = (double)(c[0] - b[0]) * su, bc_v = (double)(c[1] - b[1]) * sv;
	double ca_u = (double)(a[0] - c[0]) * su, ca_v = (double)(a[1] - c[1]) * sv;
	double area = fabs(ab_u * (-ca_v) - ab_v * (-ca_u)) * 0.5;
	double e0 = ab_u * ab_u + ab_v * ab_v;
	double e1 = bc_u * bc_u + bc_v * bc_v;
	double e2 = ca_u * ca_u + ca_v * ca_v;
	double max_e2 = e0 > e1 ? (e0 > e2 ? e0 : e2) : (e1 > e2 ? e1 : e2);
	double texels = (double)width * (double)height;
	/* Match both UV area and elongated strip longest-edge density (edge / 2^level <= 2 texels)
	 * so skinny palm frond, fern, and grate triangles do not under-subdivide into UNKNOWN halos. */
	double target = area > 0.25 * max_e2 ? area : 0.25 * max_e2;
	uint32_t level = 0;

	if (target > texels)
		target = texels;
	while (level < rt.micromap_levels && (double)(1u << (2u * level)) < target)
		level++;
	return level;
}

/* a material's windows' set (lt/omm_windows.comp's): the one of its map's
slot and alpha reference (lt/omm.comp's words of its record), made where
none is yet; its words the map's levels' texels, two bits each (FALSE: no
memory) */
static int rt_omm_set_of(uint32_t material, uint32_t width, uint32_t height, uint32_t levels, int32_t *material_set,
	uint32_t *set_material, uint32_t *set_words, uint32_t *set_count)
{
	const struct xgpu_world_rt_material *kept = &rt.materials_kept[material];
	uint32_t slot = kept->alpha_map < RT_TEXTURE_SLOTS ? kept->alpha_map : RT_TEXTURE_SLOTS - 1, index, level;
	uint64_t total = 0;

	for (index = 0; index < *set_count; index++)
	{
		const struct xgpu_world_rt_material *other = &rt.materials_kept[set_material[index]];
		uint32_t other_slot = other->alpha_map < RT_TEXTURE_SLOTS ? other->alpha_map : RT_TEXTURE_SLOTS - 1;

		if (other_slot == slot && !memcmp(&other->alpha_cutoff, &kept->alpha_cutoff, sizeof(kept->alpha_cutoff)))
		{
			material_set[material] = (int32_t)index;
			return 1;
		}
	}
	/* (mip 0 only, matching lt/omm_windows.comp and lt/omm.comp) */
	(void)levels;
	(void)level;
	total = ((uint64_t)width * height + 15u) / 16u;
	if (total > UINT32_MAX / 4u)
		return 0;
	set_material[*set_count] = material;
	set_words[*set_count] = (uint32_t)total;
	material_set[material] = (int32_t)(*set_count)++;
	return 1;
}

/* the micromaps of the meshes whose maps are found, made in the commands
(before the meshes' structures are built: a posed mesh's built again
naming it, in rt_meshes_build; a skinned one's objects' at their next
skinning) */
void rt_omm_make(VkCommandBuffer commands)
{
	struct rt_buffer states, jobs, triangles, scratch, windows;
	VkMicromapBuildInfoEXT *infos = NULL;
	uint32_t *mesh_of = NULL, mesh_count = 0, job_count = 0, words = 0, id, index, set, row;
	uint8_t *mesh_special_opaque = NULL;
	/* (lt/omm_windows.comp's sets: each map and alpha reference the jobs
	use, by a material of it; each material's set) */
	uint32_t *set_material = NULL, *set_words = NULL, set_count = 0, window_words = 0, most_set_words = 0;
	uint32_t solid_special_total = 0u;
	int32_t *material_set = NULL;
	VkDeviceSize scratch_bytes = 0, storage_bytes = 0;
	uint64_t serial = xgpu_vulkan_serial(), done = xgpu_vulkan_completed();
	VkDescriptorSet sets[2];
	VkDescriptorBufferInfo buffers[3];
	VkWriteDescriptorSet writes[3];
	VkMemoryBarrier barrier;
	uint32_t *job_words, *job_set, triangle_at = 0, triangle_base = 0;
	VkMicromapTriangleEXT *triangle_words;

	memset(&windows, 0, sizeof(windows));
	memset(&states, 0, sizeof(states));
	memset(&jobs, 0, sizeof(jobs));
	memset(&triangles, 0, sizeof(triangles));
	memset(&scratch, 0, sizeof(scratch));
	/* Promote provably-solid unbuilt meshes straight into Geometry 0 before OMM budgeting. */
	rt_meshes_promote_solid_alpha();
	if (!rt_omm_due() || !rt_omm_pipeline_make())
		return;
	for (set = 0; set < RT_OMM_SETS && !(rt.omm_set_used[set] < serial && rt.omm_set_used[set] <= done); set++)
		;
	if (set == RT_OMM_SETS || !(sets[1] = xgpu_vulkan_rt_hit_set()))
		return;
	sets[0] = rt.omm_sets[set];
	/* (the meshes, their jobs and their states' words counted) */
	mesh_of = calloc(XGPU_STREAM_WORLD_AO_MESHES, sizeof(*mesh_of));
	mesh_special_opaque = calloc(XGPU_STREAM_WORLD_AO_MESHES, sizeof(*mesh_special_opaque));
	infos = calloc(XGPU_STREAM_WORLD_AO_MESHES, sizeof(*infos));
	/* (a set a material at most) */
	material_set = malloc(XGPU_WORLD_RT_MATERIALS * sizeof(*material_set));
	set_material = malloc(XGPU_WORLD_RT_MATERIALS * sizeof(*set_material));
	set_words = malloc(XGPU_WORLD_RT_MATERIALS * sizeof(*set_words));
	if (!mesh_of || !mesh_special_opaque || !infos || !material_set || !set_material || !set_words)
		goto done;
	memset(material_set, 0xFF, XGPU_WORLD_RT_MATERIALS * sizeof(*material_set));
	/* Pass 0: prioritize unbuilt structure/BSP meshes so their OMM is built
	BEFORE rt_meshes_build() constructs their first BLAS; Pass 1: other unbuilt
	non-skinned meshes; Pass 2: already-built and skinned meshes awaiting
	deferred OMM upgrade. On live frames (!rt_settling), budget non-BSP
	OMM builds per frame so combat never stalls. */
	{
		unsigned char structure_mesh[XGPU_STREAM_WORLD_AO_MESHES];
		int pass;

		memset(structure_mesh, 0, sizeof(structure_mesh));
		if (!rt_settling_get())
		{
			for (index = 0; index < rt.given_count; index++)
			{
				uint32_t mid = rt.given[index].mesh;

				if (rt.given[index].kind == XGPU_WORLD_AO_INSTANCE_STRUCTURE && mid < XGPU_STREAM_WORLD_AO_MESHES)
					structure_mesh[mid] = 1;
			}
		}
		for (pass = 0; pass < 3; pass++)
		{
			if (!rt_settling_get() && pass > 0 && (job_count >= 2048u || (job_count > 0u && mesh_count >= 4u) || mesh_count >= 8u))
				break;
			for (id = 1; id < XGPU_STREAM_WORLD_AO_MESHES; id++)
			{
				struct rt_mesh *mesh = rt.meshes[id];
				uint32_t triangle, width, height, levels;

				if (!mesh || !rt_omm_ready(mesh))
					continue;
				if (pass == 0 && (mesh->skinned || mesh->built || !structure_mesh[id]))
					continue;
				if (pass == 1 && (mesh->skinned || mesh->built || structure_mesh[id]))
					continue;
				if (pass == 2 && !mesh->skinned && !mesh->built)
					continue;
				if (!rt_settling_get() && pass > 0 && (job_count >= 2048u || (job_count > 0u && mesh_count >= 4u) || mesh_count >= 8u))
					break;
				for (triangle = mesh->opaque_count; triangle < rt_mesh_omm_end(mesh); triangle++)
				{
					uint32_t material = mesh->omm_materials[triangle - mesh->opaque_count];

					if (rt.materials_kept[material].flags & XGPU_WORLD_RT_MATERIAL_TRANSPARENT)
						continue;
					if (rt_material_alpha_is_solid(material))
					{
						solid_special_total++;
						continue;
					}
					if (!rt_omm_map_levels(material, &width, &height, &levels))
						continue;
					if (material_set[material] < 0 && !rt_omm_set_of(material, width, height, levels, material_set,
						set_material, set_words, &set_count))
						goto done;
					job_count++;
					words += ((1u << (2u * rt_omm_level(mesh, id, triangle, width, height))) * 2u + 31u) / 32u;
				}
				mesh_of[mesh_count++] = id;
			}
		}
	}
	for (index = 0; index < set_count; index++)
	{
		window_words += set_words[index];
		most_set_words = set_words[index] > most_set_words ? set_words[index] : most_set_words;
	}
	if (!mesh_count)
		goto done;
	/* (the states in the device's own memory, cleared there: the kernel
	ORs each micro-triangle's state into them, an atomic a write, and the
	builds read them. In the host's memory every one of those atomics
	crossed the bus, hundreds of ms of GPU time for a map's first meshes
	(b30's: 300 ms, the main menu's 22 MB of states: 540 ms) in the first
	frames of play) */
	if (job_count && (!rt_buffer_make((VkDeviceSize)words * 4u, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
		VK_BUFFER_USAGE_MICROMAP_BUILD_INPUT_READ_ONLY_BIT_EXT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, 0, &states) ||
		!rt_buffer_make(((VkDeviceSize)4u + job_count * 5u + set_count * 4u) * 4u, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 1,
			&jobs) ||
		!rt_buffer_make((VkDeviceSize)(window_words ? window_words : 1u) * 4u, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 0,
			&windows) ||
		!rt_buffer_make(((VkDeviceSize)job_count + (VkDeviceSize)(mesh_count + 1u) * RT_OMM_TRIANGLES_ALIGN) *
			sizeof(VkMicromapTriangleEXT), VK_BUFFER_USAGE_MICROMAP_BUILD_INPUT_READ_ONLY_BIT_EXT, 1, &triangles)))
		goto done;
	if (job_count)
	{
		rt.fill(commands, states.buffer, 0, VK_WHOLE_SIZE, 0);
		memset(&barrier, 0, sizeof(barrier));
		barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
		barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
		rt.barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &barrier, 0,
			NULL, 0, NULL);
	}
	job_words = jobs.mapped;
	/* (each job's set after the jobs, then the sets' records:
	lt/omm.comp's Jobs) */
	job_set = job_count ? job_words + 4u + job_count * 4u : NULL;
	if (job_count)
	{
		uint32_t first = 0;

		job_words[2] = set_count;
		job_words[3] = 4u + job_count * 5u;
		for (index = 0; index < set_count; index++)
		{
			job_words[job_words[3] + index * 4u] = set_material[index];
			job_words[job_words[3] + index * 4u + 1u] = first;
			job_words[job_words[3] + index * 4u + 2u] = set_words[index];
			job_words[job_words[3] + index * 4u + 3u] = 0;
			first += set_words[index];
		}
	}
	triangle_words = triangles.mapped;
	/* (each mesh's triangles from an entry whose address is a multiple of
	256, as a micromap's build asks (VUID-vkCmdBuildMicromapsEXT-pInfos-07515):
	the first from the buffer's first such address) */
	if (triangles.buffer)
		triangle_base = triangle_at = (uint32_t)((((triangles.address + 255u) & ~(VkDeviceAddress)255u) -
			triangles.address) / sizeof(VkMicromapTriangleEXT));
	/* (each mesh's jobs, triangles and indices; its micromap) */
	job_count = words = 0;
	for (index = 0; index < mesh_count; index++)
	{
		struct rt_mesh *mesh = rt.meshes[mesh_of[index]];
		uint32_t omm_end = rt_mesh_omm_end(mesh);
		uint32_t triangle, first = job_count, alpha = omm_end > mesh->opaque_count ? (omm_end - mesh->opaque_count) : 0u;
		uint32_t *indices, level, usages = 0;
		VkMicromapBuildSizesInfoEXT sizes;
		VkMicromapCreateInfoEXT create;
		VkMicromapBuildInfoEXT *info = &infos[index];
		uint32_t triangle_first = triangle_base + ((triangle_at - triangle_base + RT_OMM_TRIANGLES_ALIGN - 1u) &
			~(RT_OMM_TRIANGLES_ALIGN - 1u));

		memset(mesh->micromap_usages, 0, sizeof(mesh->micromap_usages));
		if (!alpha || !rt_buffer_make((VkDeviceSize)alpha * 4u,
			VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, 1, &mesh->micromap_indices))
			continue;
		indices = mesh->micromap_indices.mapped;
		for (triangle = mesh->opaque_count; triangle < omm_end; triangle++)
		{
			uint32_t material = mesh->omm_materials[triangle - mesh->opaque_count], width, height;

			if (rt.materials_kept[material].flags & XGPU_WORLD_RT_MATERIAL_TRANSPARENT)
			{
				indices[triangle - mesh->opaque_count] = (uint32_t)VK_OPACITY_MICROMAP_SPECIAL_INDEX_FULLY_UNKNOWN_OPAQUE_EXT;
				continue;
			}
			if (rt_material_alpha_is_solid(material))
			{
				indices[triangle - mesh->opaque_count] = (uint32_t)VK_OPACITY_MICROMAP_SPECIAL_INDEX_FULLY_OPAQUE_EXT;
				mesh_special_opaque[index] = 1u;
				continue;
			}
			if (!rt_omm_map_size(material, &width, &height))
			{
				indices[triangle - mesh->opaque_count] = (uint32_t)VK_OPACITY_MICROMAP_SPECIAL_INDEX_FULLY_UNKNOWN_OPAQUE_EXT;
				continue;
			}
			level = rt_omm_level(mesh, mesh_of[index], triangle, width, height);
			job_words[(job_count + 1u) * 4u] = mesh_of[index] << 2;
			job_words[(job_count + 1u) * 4u + 1u] = triangle;
			job_words[(job_count + 1u) * 4u + 2u] = level;
			job_words[(job_count + 1u) * 4u + 3u] = words;
			job_set[job_count] = (uint32_t)material_set[material];
			triangle_words[triangle_first + job_count - first].dataOffset = words * 4u;
			triangle_words[triangle_first + job_count - first].subdivisionLevel = (uint16_t)level;
			triangle_words[triangle_first + job_count - first].format = VK_OPACITY_MICROMAP_FORMAT_4_STATE_EXT;
			indices[triangle - mesh->opaque_count] = job_count - first;
			mesh->micromap_usages[level].count++;
			job_count++;
			words += ((1u << (2u * level)) * 2u + 31u) / 32u;
		}
		triangle_at = triangle_first + job_count - first;
		for (level = 0; level < RT_OMM_LEVELS; level++)
		{
			if (!mesh->micromap_usages[level].count)
				continue;
			mesh->micromap_usages[usages].count = mesh->micromap_usages[level].count;
			mesh->micromap_usages[usages].subdivisionLevel = level;
			mesh->micromap_usages[usages].format = VK_OPACITY_MICROMAP_FORMAT_4_STATE_EXT;
			usages++;
		}
		/* (no triangle of its own: every one transparent, the indices alone) */
		if (!usages)
			continue;
		info->sType = VK_STRUCTURE_TYPE_MICROMAP_BUILD_INFO_EXT;
		info->type = VK_MICROMAP_TYPE_OPACITY_MICROMAP_EXT;
		info->flags = VK_BUILD_MICROMAP_PREFER_FAST_TRACE_BIT_EXT;
		info->mode = VK_BUILD_MICROMAP_MODE_BUILD_EXT;
		info->usageCountsCount = usages;
		info->pUsageCounts = mesh->micromap_usages;
		info->data.deviceAddress = states.address;
		info->triangleArray.deviceAddress = triangles.address + (VkDeviceAddress)triangle_first *
			sizeof(VkMicromapTriangleEXT);
		info->triangleArrayStride = sizeof(VkMicromapTriangleEXT);
		memset(&sizes, 0, sizeof(sizes));
		sizes.sType = VK_STRUCTURE_TYPE_MICROMAP_BUILD_SIZES_INFO_EXT;
		rt.micromap_sizes(rt.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, info, &sizes);
		if (!rt_buffer_make(sizes.micromapSize, VK_BUFFER_USAGE_MICROMAP_STORAGE_BIT_EXT, 0, &mesh->micromap_storage))
		{
			info->sType = 0;
			continue;
		}
		memset(&create, 0, sizeof(create));
		create.sType = VK_STRUCTURE_TYPE_MICROMAP_CREATE_INFO_EXT;
		create.buffer = mesh->micromap_storage.buffer;
		create.size = sizes.micromapSize;
		create.type = VK_MICROMAP_TYPE_OPACITY_MICROMAP_EXT;
		if (rt.create_micromap(rt.device, &create, NULL, &mesh->micromap) != VK_SUCCESS)
		{
			mesh->micromap = VK_NULL_HANDLE;
			rt_buffer_free(&mesh->micromap_storage);
			info->sType = 0;
			continue;
		}
		info->dstMicromap = mesh->micromap;
		/* (its scratch's offset, for now, in its address) */
		info->scratchData.deviceAddress = scratch_bytes;
		scratch_bytes += (sizes.buildScratchSize + rt.scratch_alignment - 1) & ~(VkDeviceSize)(rt.scratch_alignment - 1);
		storage_bytes += sizes.micromapSize;
	}
	if (scratch_bytes && !rt_buffer_make(scratch_bytes + rt.scratch_alignment, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 0,
		&scratch))
		goto done;
	/* (the states found: the kernel, a group a triangle) */
	if (job_count)
	{
		job_words[0] = job_count;
		job_words[1] = row = job_count < 65535u ? job_count : 65535u;
		memset(buffers, 0, sizeof(buffers));
		buffers[0].buffer = states.buffer;
		buffers[0].range = VK_WHOLE_SIZE;
		buffers[1].buffer = jobs.buffer;
		buffers[1].range = VK_WHOLE_SIZE;
		buffers[2].buffer = windows.buffer;
		buffers[2].range = VK_WHOLE_SIZE;
		memset(writes, 0, sizeof(writes));
		for (index = 0; index < 3; index++)
		{
			writes[index].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
			writes[index].dstSet = sets[0];
			writes[index].dstBinding = index;
			writes[index].descriptorCount = 1;
			writes[index].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
			writes[index].pBufferInfo = &buffers[index];
		}
		rt.update_sets(rt.device, 3, writes, 0, NULL);
		rt.omm_set_used[set] = serial;
		/* (the sets' windows first: lt/omm_windows.comp, an invocation a
		word, a row of groups a set) */
		rt.bind_pipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, rt.omm_windows_pipeline);
		rt.bind_sets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, rt.omm_pipeline_layout, 0, 2, sets, 0, NULL);
		rt.dispatch(commands, (most_set_words + 63u) / 64u, set_count, 1);
		memset(&barrier, 0, sizeof(barrier));
		barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
		barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
		barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
		rt.barrier(commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &barrier, 0,
			NULL, 0, NULL);
		rt.bind_pipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, rt.omm_pipeline);
		rt.dispatch(commands, row, (job_count + row - 1u) / row, 1);
		/* (the states written before the micromaps' builds read them: narrowed
		to compute -> micromap build via synchronization2 when available) */
		if (rt.barrier2)
		{
			VkMemoryBarrier2 barrier2;
			VkDependencyInfo dep;

			memset(&barrier2, 0, sizeof(barrier2));
			barrier2.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
			barrier2.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
			barrier2.srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT;
			barrier2.dstStageMask = VK_PIPELINE_STAGE_2_MICROMAP_BUILD_BIT_EXT;
			barrier2.dstAccessMask = VK_ACCESS_2_MICROMAP_READ_BIT_EXT | VK_ACCESS_2_SHADER_READ_BIT;
			memset(&dep, 0, sizeof(dep));
			dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
			dep.memoryBarrierCount = 1;
			dep.pMemoryBarriers = &barrier2;
			rt.barrier2(commands, &dep);
		}
		else
		{
			memset(&barrier, 0, sizeof(barrier));
			barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
			barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
			barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
			rt.barrier(commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &barrier, 0,
				NULL, 0, NULL);
		}
	}
	/* (the micromaps built, each its scratch, before the structures that
	name them are built) */
	{
		VkMicromapBuildInfoEXT *built = calloc(mesh_count, sizeof(*built));
		uint32_t built_count = 0;
		VkDeviceAddress at = (scratch.address + rt.scratch_alignment - 1) & ~(VkDeviceAddress)(rt.scratch_alignment - 1);

		for (index = 0; built && index < mesh_count; index++)
		{
			if (infos[index].sType != VK_STRUCTURE_TYPE_MICROMAP_BUILD_INFO_EXT)
				continue;
			built[built_count] = infos[index];
			built[built_count].scratchData.deviceAddress = at + infos[index].scratchData.deviceAddress;
			built_count++;
		}
		if (built_count)
		{
			rt.build_micromaps(commands, built_count, built);
			if (rt.barrier2)
			{
				VkMemoryBarrier2 barrier2;
				VkDependencyInfo dep;

				memset(&barrier2, 0, sizeof(barrier2));
				barrier2.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
				barrier2.srcStageMask = VK_PIPELINE_STAGE_2_MICROMAP_BUILD_BIT_EXT;
				barrier2.srcAccessMask = VK_ACCESS_2_MICROMAP_WRITE_BIT_EXT;
				barrier2.dstStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
				barrier2.dstAccessMask = VK_ACCESS_2_MICROMAP_READ_BIT_EXT |
					VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR;
				memset(&dep, 0, sizeof(dep));
				dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
				dep.memoryBarrierCount = 1;
				dep.pMemoryBarriers = &barrier2;
				rt.barrier2(commands, &dep);
			}
			else
			{
				memset(&barrier, 0, sizeof(barrier));
				barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
				barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
				barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
				rt.barrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &barrier, 0,
					NULL, 0, NULL);
			}
		}
		free(built);
	}
	/* (each mesh's structure built again naming its micromap) */
	for (index = 0; index < mesh_count; index++)
	{
		struct rt_mesh *mesh = rt.meshes[mesh_of[index]];
		uint32_t usages = infos[index].usageCountsCount, object;

		free(mesh->omm_uvs);
		free(mesh->omm_materials);
		mesh->omm_uvs = NULL;
		mesh->omm_materials = NULL;
		/* (none: its structure as it is, every alpha-tested triangle a
		candidate; a mesh of transparent ones alone among them; special-index
		FULLY_OPAQUE-only meshes attach micromap = VK_NULL_HANDLE per spec) */
		if (!mesh->micromap_indices.buffer || (!usages && !mesh_special_opaque[index]) || (usages && !mesh->micromap))
		{
			if (mesh->micromap_indices.buffer)
				rt_garbage_add(&mesh->micromap_indices, VK_NULL_HANDLE);
			memset(&mesh->micromap_indices, 0, sizeof(mesh->micromap_indices));
			mesh->omm = RT_OMM_NONE;
			continue;
		}
		memset(&mesh->micromap_link, 0, sizeof(mesh->micromap_link));
		mesh->micromap_link.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_TRIANGLES_OPACITY_MICROMAP_EXT;
		mesh->micromap_link.indexType = VK_INDEX_TYPE_UINT32;
		mesh->micromap_link.indexBuffer.deviceAddress = mesh->micromap_indices.address;
		mesh->micromap_link.indexStride = 4;
		mesh->micromap_link.usageCountsCount = usages;
		mesh->micromap_link.pUsageCounts = usages ? mesh->micromap_usages : NULL;
		mesh->micromap_link.micromap = usages ? mesh->micromap : VK_NULL_HANDLE;
		mesh->omm = RT_OMM_MADE;
		if (mesh->skinned)
		{
			for (object = 0; object < rt.skinned_count; object++)
			{
				struct rt_skinned *each = rt.skinned[object];

				if (each->mesh != mesh_of[index] || !each->structure)
					continue;
				rt_garbage_add(&each->own, each->structure);
				memset(&each->own, 0, sizeof(each->own));
				rt_live_bytes(0, each->bytes);
				each->structure = VK_NULL_HANDLE;
				each->address = 0;
				each->built = 0;
				each->refit_count = 0;
				each->static_frames = 0;
				each->needs_rebuild = 0;
				each->due = 1;
				rt.skin_due = 1;
				rt.skin_built_serial = 0;
			}
			continue;
		}
		if (mesh->structure)
		{
			rt_garbage_add(mesh->own.buffer ? &mesh->own : NULL, mesh->structure);
			memset(&mesh->own, 0, sizeof(mesh->own));
			rt_live_bytes(0, mesh->bytes);
			mesh->structure = VK_NULL_HANDLE;
			mesh->address = 0;
		}
		if (mesh->built)
		{
			mesh->built = 0;
			mesh->compaction_asked = 0;
			rt.pending++;
		}
	}
	host_logf(HOST_LOG_INFO, "vulkan: the ray-traced scene's opacity micromaps made: %u meshes, %u triangles (%u solid "
		"special), %.2f MB of states, %.2f MB of micromaps", mesh_count, job_count, solid_special_total,
		(double)words * 4.0 / 1048576.0, (double)storage_bytes / 1048576.0);
	rt.given_new = 1;
	rt.instances_serial++;
done:
	if (windows.buffer)
		rt_garbage_add(&windows, VK_NULL_HANDLE);
	free(set_material);
	free(set_words);
	free(material_set);
	if (states.buffer)
		rt_garbage_add(&states, VK_NULL_HANDLE);
	if (jobs.buffer)
		rt_garbage_add(&jobs, VK_NULL_HANDLE);
	if (triangles.buffer)
		rt_garbage_add(&triangles, VK_NULL_HANDLE);
	if (scratch.buffer)
		rt_garbage_add(&scratch, VK_NULL_HANDLE);
	free(mesh_of);
	free(mesh_special_opaque);
	free(infos);
}

