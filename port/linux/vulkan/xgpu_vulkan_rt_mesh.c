/*
XGPU_VULKAN_RT_MESH.C

Mesh upload and release, hit-table allocation/writes, material registration
and PBR evaluation forwarding, host procedural mesh refinement integration
(rt_mesh_refine), and bindless texture/hit descriptor set management.

Render thread alone, as the core.
*/

#include "xgpu_vulkan_rt_internal.h"
#include "rt_mesh_report.h"
#include "xgpu_vulkan_surface_synth.h"
#include "xgpu_vulkan_scenery.h"

static void rt_mesh_report_record_upgrade(const struct rt_refine_upgrade *u, int declined, uint64_t blas_bytes)
{
	struct rt_mesh_report_entry e;

	if (!u)
		return;
	memset(&e, 0, sizeof(e));
	snprintf(e.model, sizeof(e.model), "%s", (u->recipe_name && u->recipe_name[0]) ? u->recipe_name : "mesh");
	snprintf(e.permutation, sizeof(e.permutation), "default");
	e.node = (int32_t)u->node_index;
	e.tier = (u->lod >= 0 && u->lod <= RT_MESH_REPORT_TIER_SUPERLOW) ? (int32_t)u->lod : RT_MESH_REPORT_TIER_UNKNOWN;
	snprintf(e.expected_provider, sizeof(e.expected_provider), "%s",
		(u->expected_provider && u->expected_provider[0]) ? u->expected_provider :
		((u->recipe_name && u->recipe_name[0]) ? u->recipe_name : "-"));
	snprintf(e.actual_provider, sizeof(e.actual_provider), "%s",
		(u->actual_provider && u->actual_provider[0]) ? u->actual_provider :
		(declined ? "none" : e.expected_provider));
	snprintf(e.source, sizeof(e.source), "%s", declined ? "declined" : "host_recipe");
	e.revision = 0u;
	e.input_tris = u->old_tris;
	e.output_tris = declined ? 0u : u->new_tris;
	e.instance_count = declined ? 0u : 1u;
	e.blas_id = declined ? 0u : (uint64_t)u->mesh_id;
	e.blas_bytes = declined ? 0u : blas_bytes;
	snprintf(e.cache_status, sizeof(e.cache_status), "n/a");
	e.degraded = u->degraded ? 1 : 0;
	e.declined = declined ? 1 : 0;
	if (u->degraded_reason && u->degraded_reason[0])
		snprintf(e.degradation_reason, sizeof(e.degradation_reason), "%s", u->degraded_reason);
	e.resident = declined ? 0 : 1;
	(void)rt_mesh_report_global_upsert(&e);
	(void)rt_mesh_report_global_publish(NULL);
}

void xgpu_vulkan_rt_mesh_release(uint32_t id)
{
	struct rt_mesh *mesh;
	uint32_t index;

	if (!rt.ready || !id || id >= XGPU_STREAM_WORLD_AO_MESHES || !rt.meshes[id])
		return;
	rt_garbage_collect();
	mesh = rt.meshes[id];
	if (mesh->structure)
	{
		rt_garbage_add_named(mesh->own.buffer ? &mesh->own : NULL, mesh->structure);
		rt_live_bytes(0, mesh->bytes);
		/* (the scene built again: the instances may still name it) */
		rt.given_new = 1;
	}
	if (mesh->glass_structure)
		rt.given_new = 1;
	rt_mesh_glass_release(mesh);
	if (!mesh->built && rt.pending)
		rt.pending--;
	if (mesh->corners.buffer)
		rt_garbage_add(&mesh->corners, VK_NULL_HANDLE);
	for (index = 0; index < rt.compacted_count; index++)
	{
		if (rt.compacted_ids[index] == id)
			rt.compacted_ids[index] = 0;
	}
	host_logf(HOST_LOG_INFO, "vulkan: the ray-traced scene's mesh %u let go of (%.2f MB); %.2f MB of meshes now", id,
		(double)mesh->bytes / 1048576.0, (double)rt.live_bytes / 1048576.0);
	rt_omm_free(mesh);
	free(mesh->triangles);
	free(mesh->inverses);
	free(mesh->parts);
	free(mesh->emitter_materials);
	free(mesh);
	rt.meshes[id] = NULL;
	rt.meshes_serial++;
	if (id == rt.store_mesh)
		rt_store_forget();
	/* (its slot may name another mesh next: the next scene a new tree) */
	rt.refit_scene = 0;
	rt.refit_streak = 0;
}

/* a mesh's bounding sphere, of its points: its box's centre, and the
farthest point from it */
void rt_mesh_bounds(struct rt_mesh *mesh, const float *points, uint32_t count)
{
	float low[3], high[3], most = 0.0f;
	uint32_t index, axis;

	for (axis = 0; axis < 3; axis++)
		low[axis] = high[axis] = count ? points[axis] : 0.0f;
	for (index = 0; index < count; index++)
	{
		for (axis = 0; axis < 3; axis++)
		{
			low[axis] = fminf(low[axis], points[index * 3u + axis]);
			high[axis] = fmaxf(high[axis], points[index * 3u + axis]);
		}
	}
	for (axis = 0; axis < 3; axis++)
		mesh->centre[axis] = 0.5f * (low[axis] + high[axis]);
	for (index = 0; index < count; index++)
	{
		float x = points[index * 3u] - mesh->centre[0], y = points[index * 3u + 1u] - mesh->centre[1],
			z = points[index * 3u + 2u] - mesh->centre[2];

		most = fmaxf(most, x * x + y * y + z * z);
	}
	mesh->radius = sqrtf(most);
}

/* (the scene's facts let go of with a map: below) */

void xgpu_vulkan_rt_mesh(uint32_t id, uint32_t count, const float *triangles)
{
	struct rt_mesh *mesh;

	if (!rt.ready)
		return;
	rt_garbage_collect();
	if (!id)
	{
		rt_meshes_release();
		rt_mesh_report_global_reset();
		rt_facts_forget();
		/* (the instances named them) */
		rt.given_count = 0;
		rt.given_new = 1;
		/* (and the textures' slots, which name the map's textures and
		images: their memory goes with the map, and each slot is read
		again every frame, rt_textures_find; the next map's are given
		again) */
		xgpu_vulkan_rt_textures_again();
		xgpu_vulkan_lt2_materials_reset();
		return;
	}
	if (id >= XGPU_STREAM_WORLD_AO_MESHES || !count || count > XGPU_STREAM_WORLD_AO_MESH_TRIANGLES || !triangles ||
		rt.meshes[id])
		return;
	mesh = calloc(1, sizeof(*mesh));
	if (!mesh)
		return;
	mesh->triangles = malloc((size_t)count * 36u);
	if (!mesh->triangles)
	{
		free(mesh);
		return;
	}
	memcpy(mesh->triangles, triangles, (size_t)count * 36u);
	mesh->count = count;
	rt_mesh_bounds(mesh, triangles, count * 3u);
	rt.meshes[id] = mesh;
	rt.meshes_serial++;
	rt.pending++;
}

/* ---------- what a hit reads */

/* room for count more words in the hit table (made with its records the
first time: a larger one copied from its words, the old let go of once
the GPU is done with it); where they start, 0 if there is none */
uint32_t rt_hit_room(uint32_t count)
{
	uint32_t capacity, at;
	struct rt_buffer buffer;
	int first = !rt.hit_words;

	if (first)
		rt.hit_used = RT_HIT_DATA;
	if ((uint64_t)rt.hit_used + count <= rt.hit_capacity)
	{
		at = rt.hit_used;
		rt.hit_used += count;
		return at;
	}
	for (capacity = rt.hit_capacity ? rt.hit_capacity : 1u << 20; (uint64_t)capacity < (uint64_t)rt.hit_used + count;
		capacity *= 2)
	{
		if (capacity >= 1u << 28)
			return 0;
	}
	if (!rt_buffer_make((VkDeviceSize)capacity * 4u, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
		VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, RT_HOST_NEAR_CACHED, &buffer))
		return 0;
	if (buffer.host_cached && buffer.mapped)
	{
		/* UMA / cached-coherent memory: point hit_words directly at buffer.mapped
		(zero 64 MB heap shadow mirror, single memcpy on write). */
		uint32_t *dst = (uint32_t *)buffer.mapped;

		if (first)
		{
			uint32_t slot;

			memset(dst, 0, (size_t)RT_HIT_DATA * 4u);
			for (slot = 0; slot < SCENE_TEXTURE_SLOTS; slot++)
				dst[SCENE_TEXTURE_AT + slot * SCENE_TEXTURE_WORDS + SCENE_TEXTURE_LIGHTMAP_SIZE] = rt.lightmap_sizes[slot];
		}
		else
		{
			memcpy(dst, rt.hit_words, (size_t)rt.hit_used * 4u);
			if (!rt.hit_uma_direct)
				free(rt.hit_words);
		}
		rt.hit_words = dst;
		rt.hit_uma_direct = 1;
	}
	else
	{
		/* Discrete WC BAR / uncached memory: keep a cached heap mirror so CPU
		reads during emitter/glow/store extraction never touch slow WC memory. */
		uint32_t *grown;

		if (rt.hit_uma_direct)
		{
			grown = malloc((size_t)capacity * 4u);
			if (!grown)
			{
				rt_buffer_free(&buffer);
				return 0;
			}
			memcpy(grown, rt.hit_words, (size_t)rt.hit_used * 4u);
		}
		else
		{
			grown = realloc(rt.hit_words, (size_t)capacity * 4u);
			if (!grown)
			{
				rt_buffer_free(&buffer);
				return 0;
			}
			if (first)
			{
				uint32_t slot;

				memset(grown, 0, (size_t)RT_HIT_DATA * 4u);
				for (slot = 0; slot < SCENE_TEXTURE_SLOTS; slot++)
					grown[SCENE_TEXTURE_AT + slot * SCENE_TEXTURE_WORDS + SCENE_TEXTURE_LIGHTMAP_SIZE] = rt.lightmap_sizes[slot];
			}
		}
		rt.hit_words = grown;
		rt.hit_uma_direct = 0;
		memcpy(buffer.mapped, rt.hit_words, (size_t)rt.hit_used * 4u);
	}
	if (rt.hit_buffer.buffer)
		rt_garbage_add(&rt.hit_buffer, VK_NULL_HANDLE);
	rt.hit_buffer = buffer;
	rt.hit_capacity = capacity;
	rt.hit_ssbo_generation++;
	rt.hit_table_version++;
	rt.hit_version++;
	/* (the CPU's copy has no entries the GPU made: the current list's made
	again in the new buffer, before any work recorded from now reads it) */
	rt_emitters_gpu_again();
	at = rt.hit_used;
	rt.hit_used += count;
	return at;
}

/* words written into the hit table, and its buffer */
void rt_hit_write(uint32_t at, const void *words, uint32_t count)
{
	if (!rt.hit_uma_direct)
		memcpy(rt.hit_words + at, words, (size_t)count * 4u);
	memcpy((uint32_t *)rt.hit_buffer.mapped + at, words, (size_t)count * 4u);
}

#define RT_TEX_USE_COLOR  1u
#define RT_TEX_USE_MASK   2u
#define RT_TEX_USE_NORMAL 4u
static void rt_texture_mark_usage(uint32_t slot, unsigned char usage);

/* Deduce Xbox default stand-in bitmap slots (multiplicative/white, detail/grey, bump/flat)
 * by comparing HIT_MATERIALS (0 when shader omits map) against HIT_EVALS (non-zero default slot). */
static void rt_detect_default_slots(uint32_t mat_id)
{
	struct xgpu_world_rt_material_eval ev;
	uint32_t cls;
	int changed = 0;

	if (!rt.hit_words || mat_id >= XGPU_WORLD_RT_MATERIALS || !rt.eval_arrived[mat_id])
		return;
	memcpy(&ev, rt.hit_words + RT_HIT_EVAL + mat_id * 32u, sizeof(ev));
	cls = ev.class_bits & XGPU_WORLD_RT_EVAL_CLASS_MASK;
	if (cls == XGPU_WORLD_RT_EVAL_CLASS_ENVIRONMENT)
	{
		if ((ev.class_bits & XGPU_WORLD_RT_EVAL_BIT_BUMP_IS_SPECULAR_MASK) &&
			ev.slots[XGPU_WORLD_RT_EVAL_MAP_BUMP] && !rt.default_bump_slot)
		{
			rt.default_bump_slot = ev.slots[XGPU_WORLD_RT_EVAL_MAP_BUMP];
			changed = 1;
		}
		if (rt.hit_materials[mat_id])
		{
			const struct xgpu_world_rt_material *m = &rt.materials_kept[mat_id];

			if (!m->base_map && ev.slots[XGPU_WORLD_RT_EVAL_MAP_BASE] && !rt.default_2d_slot)
			{
				rt.default_2d_slot = ev.slots[XGPU_WORLD_RT_EVAL_MAP_BASE];
				changed = 1;
			}
			if (!m->detail_map && ev.slots[XGPU_WORLD_RT_EVAL_MAP_PRIMARY_DETAIL] && !rt.default_detail_slot)
			{
				rt.default_detail_slot = ev.slots[XGPU_WORLD_RT_EVAL_MAP_PRIMARY_DETAIL];
				changed = 1;
			}
			if (!m->bump_map && ev.slots[XGPU_WORLD_RT_EVAL_MAP_BUMP] && !rt.default_bump_slot)
			{
				rt.default_bump_slot = ev.slots[XGPU_WORLD_RT_EVAL_MAP_BUMP];
				changed = 1;
			}
		}
	}
	else if (cls == XGPU_WORLD_RT_EVAL_CLASS_MODEL && rt.hit_materials[mat_id])
	{
		const struct xgpu_world_rt_material *m = &rt.materials_kept[mat_id];

		if (!m->base_map && ev.slots[0] && !rt.default_2d_slot)
		{
			rt.default_2d_slot = ev.slots[0];
			changed = 1;
		}
		if (!m->detail_map && ev.slots[1] && !rt.default_detail_slot)
		{
			rt.default_detail_slot = ev.slots[1];
			changed = 1;
		}
		if (!(ev.class_bits & XGPU_WORLD_RT_EVAL_BIT_ENVIRONMENT_ON_MODEL) &&
			!m->multipurpose_map && ev.slots[2] && !rt.default_2d_slot)
		{
			rt.default_2d_slot = ev.slots[2];
			changed = 1;
		}
		if ((ev.class_bits & XGPU_WORLD_RT_EVAL_BIT_ENVIRONMENT_ON_MODEL) &&
			!(m->flags & XGPU_WORLD_RT_MATERIAL_ALPHA_TESTED) && ev.slots[2] && !rt.default_2d_slot)
		{
			rt.default_2d_slot = ev.slots[2];
			changed = 1;
		}
	}
	if (changed)
		rt.evals_serial++;
}

static void rt_push_material_to_pbr(const struct xgpu_world_rt_material *m)
{
	struct xgpu_pbr_eval_input in;

	if (!m || m->index >= PBR_MATERIALS_MAX)
		return;
	rt_detect_default_slots(m->index);
	memset(&in, 0, sizeof(in));
	in.present_mask = XGPU_PBR_EVAL_HAS_MATERIAL;
	in.mat_kind = m->kind;
	in.mat_flags = m->flags;
	in.alpha_cutoff = m->alpha_cutoff;
	in.alpha_map = m->alpha_map;
	in.alpha_scale[0] = m->alpha_scale[0];
	in.alpha_scale[1] = m->alpha_scale[1];
	in.base_map = m->base_map;
	in.detail_map = m->detail_map;
	in.detail_scale = m->detail_scale;
	in.multipurpose_map = m->multipurpose_map;
	in.bump_map = m->bump_map;
	in.normal_map = m->normal_map;
	in.orm_map = m->orm_map;
	in.lightmap = m->lightmap;
	in.self_illumination = m->self_illumination;
	if (rt.default_2d_slot || rt.default_add_slot || rt.default_detail_slot || rt.default_bump_slot)
	{
		in.present_mask |= XGPU_PBR_EVAL_HAS_DEFAULTS;
		in.default_2d_slot = rt.default_2d_slot;
		in.default_add_slot = rt.default_add_slot;
		in.default_detail_slot = rt.default_detail_slot;
		in.default_bump_slot = rt.default_bump_slot;
	}
	xgpu_vulkan_lt2_materials_set_eval_fields(m->index, &in);
}

static void rt_push_eval_to_pbr(const struct xgpu_world_rt_material_eval *ev)
{
	struct xgpu_pbr_eval_input in;

	if (!ev || ev->index >= PBR_MATERIALS_MAX)
		return;
	rt_detect_default_slots(ev->index);
	memset(&in, 0, sizeof(in));
	in.present_mask = XGPU_PBR_EVAL_HAS_EVAL;
	in.eval_class_bits = ev->class_bits;
	memcpy(in.eval_slots, ev->slots, sizeof(in.eval_slots));
	memcpy(in.eval_detail_scale, ev->detail_scale, sizeof(in.eval_detail_scale));
	memcpy(in.eval_bump_scale, ev->bump_scale, sizeof(in.eval_bump_scale));
	in.eval_illumination_scale = ev->illumination_scale;
	in.eval_material_color = ev->material_color;
	in.eval_plasma_on = ev->plasma_on;
	in.eval_plasma_off = ev->plasma_off;
	in.eval_reflection_perpendicular = ev->reflection_perpendicular;
	in.eval_reflection_parallel = ev->reflection_parallel;
	in.eval_specular_brightness = ev->specular_brightness;
	in.eval_lightmap_brightness_scale = ev->lightmap_brightness_scale;
	in.eval_specular_perpendicular = ev->specular_perpendicular;
	in.eval_specular_parallel = ev->specular_parallel;
	memcpy(in.eval_intensity, ev->intensity, sizeof(in.eval_intensity));
	in.eval_radiosity_power = ev->radiosity_power;
	if (rt.default_2d_slot || rt.default_add_slot || rt.default_detail_slot || rt.default_bump_slot)
	{
		in.present_mask |= XGPU_PBR_EVAL_HAS_DEFAULTS;
		in.default_2d_slot = rt.default_2d_slot;
		in.default_add_slot = rt.default_add_slot;
		in.default_detail_slot = rt.default_detail_slot;
		in.default_bump_slot = rt.default_bump_slot;
	}
	xgpu_vulkan_lt2_materials_set_eval_fields(ev->index, &in);
}

/* a material's slots in range (FALSE: not) */
static int rt_material_checked(const struct xgpu_world_rt_material *material)
{
	return material->index < XGPU_WORLD_RT_MATERIALS && isfinite(material->alpha_cutoff) &&
		isfinite(material->alpha_scale[0]) && isfinite(material->alpha_scale[1]) && isfinite(material->detail_scale) &&
		material->alpha_map < XGPU_WORLD_RT_TEXTURES && material->base_map < XGPU_WORLD_RT_TEXTURES &&
		material->detail_map < XGPU_WORLD_RT_TEXTURES && material->multipurpose_map < XGPU_WORLD_RT_TEXTURES &&
		material->bump_map < XGPU_WORLD_RT_TEXTURES && material->normal_map < XGPU_WORLD_RT_TEXTURES &&
		material->orm_map < XGPU_WORLD_RT_TEXTURES && material->lightmap < XGPU_WORLD_RT_TEXTURES;
}

static uint32_t rt_fold_oct16(const float v[3])
{
	float nx = v[0], ny = v[1], nz = v[2];
	float s = fabsf(nx) + fabsf(ny) + fabsf(nz);
	float ox = 0.0f, oy = 0.0f;

	if (s > 1.0e-12f)
	{
		ox = nx / s;
		oy = ny / s;
		if (nz < 0.0f)
		{
			float tx = (1.0f - fabsf(oy)) * (ox >= 0.0f ? 1.0f : -1.0f);
			float ty = (1.0f - fabsf(ox)) * (oy >= 0.0f ? 1.0f : -1.0f);

			ox = tx;
			oy = ty;
		}
		if (ox < -1.0f) ox = -1.0f;
		if (ox > 1.0f) ox = 1.0f;
		if (oy < -1.0f) oy = -1.0f;
		if (oy > 1.0f) oy = 1.0f;
	}
	return ((uint32_t)(uint16_t)(int16_t)lrintf(ox * 32767.0f)) |
		(((uint32_t)(uint16_t)(int16_t)lrintf(oy * 32767.0f)) << 16);
}

static const char *rt_refine_mat_name_cb(uint32_t mat_id, void *user)
{
	(void)user;
	return xgpu_vulkan_lt2_material_name(mat_id);
}

struct rt_refine_mat_flags_ctx
{
	const struct xgpu_world_rt_material *incoming;
	uint32_t incoming_count;
};

static int rt_refine_mat_flags_cb(uint32_t mat_id, uint32_t *out_kind, uint32_t *out_flags, void *user)
{
	const struct rt_refine_mat_flags_ctx *ctx = (const struct rt_refine_mat_flags_ctx *)user;

	if (ctx && ctx->incoming)
	{
		uint32_t i;

		for (i = 0u; i < ctx->incoming_count; i++)
		{
			if (ctx->incoming[i].index == mat_id)
			{
				if (out_kind) *out_kind = ctx->incoming[i].kind;
				if (out_flags) *out_flags = ctx->incoming[i].flags;
				return 1;
			}
		}
	}
	if (mat_id < XGPU_WORLD_RT_MATERIALS && rt.hit_materials[mat_id])
	{
		if (out_kind) *out_kind = rt.materials_kept[mat_id].kind;
		if (out_flags) *out_flags = rt.materials_kept[mat_id].flags;
		return 1;
	}
	return 0;
}

static int rt_refine_campaign_status(void)
{
	const char *names[XGPU_WORLD_RT_MATERIALS];
	uint32_t k;
	int any_level = 0;

	for (k = 0; k < XGPU_WORLD_RT_MATERIALS; k++)
	{
		const char *nm = xgpu_vulkan_lt2_material_name(k);

		names[k] = (nm && nm[0]) ? nm : NULL;
		if (names[k] && !any_level &&
			(names[k][0] == 'l' || names[k][0] == 'L') &&
			(names[k][1] == 'e' || names[k][1] == 'E') &&
			(names[k][2] == 'v' || names[k][2] == 'V') &&
			(names[k][3] == 'e' || names[k][3] == 'E') &&
			(names[k][4] == 'l' || names[k][4] == 'L') &&
			(names[k][5] == 's' || names[k][5] == 'S') &&
			(names[k][6] == '/' || names[k][6] == '\\'))
		{
			any_level = 1;
		}
	}
	if (!any_level)
		return -1;
	return xgpu_vulkan_scenery_map_scope(names, XGPU_WORLD_RT_MATERIALS);
}

static void rt_register_mesh_materials(const struct xgpu_world_rt_material *materials, uint32_t material_count)
{
	uint32_t index;

	for (index = 0; index < material_count; index++)
	{
		if (rt.hit_materials[materials[index].index])
			continue;
		rt.hit_materials[materials[index].index] = 1;
		rt_hit_write(RT_HIT_MATERIAL + materials[index].index * 16u, &materials[index], 16);
		rt.materials_kept[materials[index].index] = materials[index];
		rt_texture_mark_usage(materials[index].base_map, RT_TEX_USE_COLOR);
		rt_texture_mark_usage(materials[index].detail_map, RT_TEX_USE_COLOR);
		rt_texture_mark_usage(materials[index].alpha_map, RT_TEX_USE_COLOR);
		rt_texture_mark_usage(materials[index].orm_map, RT_TEX_USE_COLOR);
		rt_texture_mark_usage(materials[index].lightmap, RT_TEX_USE_COLOR);
		rt_texture_mark_usage(materials[index].multipurpose_map, RT_TEX_USE_MASK);
		rt_texture_mark_usage(materials[index].normal_map, RT_TEX_USE_NORMAL);
		rt_texture_mark_usage(materials[index].bump_map, RT_TEX_USE_NORMAL);
		rt_push_material_to_pbr(&materials[index]);
	}
}

/* Ensure a host-synthesized transparent smoked optical glass material for Pilot R4
 * visor pane (exact match to model_attachments.inc g_pilot_r4_visor_glass_spec:
 * tint=(0.48, 0.625, 0.74), F0=(0.047, 0.068, 0.097), F90=(1, 1, 1)). */
static uint16_t rt_ensure_pilot_visor_glass_material(void)
{
	uint32_t slot = XGPU_WORLD_RT_MATERIALS - 1u;
	struct xgpu_world_rt_material gm;

	if (!rt.hit_materials[slot])
	{
		memset(&gm, 0, sizeof(gm));
		gm.index = slot;
		gm.kind = 8u; /* _shader_type_transparent_glass */
		/* lum(0.047,0.068,0.097)*128 = 8, lum(1,1,1)*128 = 128, roughness step 1 */
		gm.flags = XGPU_WORLD_RT_MATERIAL_TRANSPARENT |
			(8u << XGPU_WORLD_RT_MATERIAL_REFLECTION_PERPENDICULAR_SHIFT) |
			(128u << XGPU_WORLD_RT_MATERIAL_REFLECTION_PARALLEL_SHIFT) |
			(1u << XGPU_WORLD_RT_MATERIAL_ROUGHNESS_SHIFT);
		gm.alpha_cutoff = 127.0f / 255.0f;
		gm.alpha_scale[0] = 1.0f;
		gm.alpha_scale[1] = 1.0f;
		gm.detail_scale = 1.0f;
		/* transmission_word(0.48, 0.625, 0.74, COLOUR) */
		gm.self_illumination = (XGPU_WORLD_RT_TRANSMISSION_COLOUR << XGPU_WORLD_RT_TRANSMISSION_MODE_SHIFT) |
			61u | (79u << 8) | (94u << 16);
		rt_register_mesh_materials(&gm, 1u);
	}
	return (uint16_t)slot;
}

/* Clone hit-table material + eval words from retail src_mat into dedicated refined FP dst_mat
 * (4084..4087) without overwriting surface_synth's canonical PbrMaterial, and register an
 * instance_colours alias so live SI/CC (e.g. Magnum tritium sights) forward identically. */
static void rt_ensure_fp_refined_hit_material(uint16_t src_mat, uint16_t dst_mat)
{
	uint32_t i;

	if (!src_mat || !dst_mat || src_mat >= XGPU_WORLD_RT_MATERIALS || dst_mat >= XGPU_WORLD_RT_MATERIALS)
		return;
	if (rt.hit_materials[src_mat])
	{
		struct xgpu_world_rt_material cloned = rt.materials_kept[src_mat];
		cloned.index = dst_mat;
		rt.hit_materials[dst_mat] = 1u;
		rt.materials_kept[dst_mat] = cloned;
		rt_hit_write(RT_HIT_MATERIAL + (uint32_t)dst_mat * 16u, &cloned, 16u);
	}
	if (rt.hit_words)
	{
		uint32_t eval_words[32];
		memcpy(eval_words, rt.hit_words + RT_HIT_EVAL + (uint32_t)src_mat * 32u, sizeof(eval_words));
		rt_hit_write(RT_HIT_EVAL + (uint32_t)dst_mat * 32u, eval_words, 32u);
	}
	for (i = 0u; i < rt.fp_colour_alias_count; i++)
	{
		if (rt.fp_colour_alias_dst[i] == dst_mat)
		{
			if (rt.fp_colour_alias_src[i] != src_mat)
			{
				rt.fp_colour_alias_src[i] = src_mat;
				rt.colours_version++;
			}
			return;
		}
	}
	if (rt.fp_colour_alias_count < 4u)
	{
		rt.fp_colour_alias_src[rt.fp_colour_alias_count] = src_mat;
		rt.fp_colour_alias_dst[rt.fp_colour_alias_count] = dst_mat;
		rt.fp_colour_alias_count++;
		rt.colours_version++;
	}
}

static int rt_mesh_upload_refined(const struct rt_refine_upgrade *u, int replace_existing)
{
	const struct rt_refine_mesh *rm = &u->mesh;
	uint32_t id = u->mesh_id;
	uint32_t vertex_count = rm->vcount;
	uint32_t triangle_count = rm->tcount;
	uint32_t opaque_count = (u->opaque_count <= triangle_count) ? u->opaque_count : triangle_count;
	uint32_t corners_at, attributes_at, materials_at, record[4], index, t;
	struct xgpu_world_rt_vertex *attrs = NULL;
	uint32_t *skin_words = NULL;
	uint32_t *face_normals = NULL;
	uint16_t *mats_resolved = NULL;
	const uint16_t *tri_mats = rm->mats;
	struct rt_mesh *mesh = NULL;

	if (!rt.ready || !id || id >= XGPU_STREAM_WORLD_AO_MESHES ||
		!vertex_count || vertex_count > XGPU_WORLD_RT_VERTICES ||
		!triangle_count || triangle_count > XGPU_STREAM_WORLD_AO_MESH_TRIANGLES)
		return 0;

	if (replace_existing)
	{
		struct rt_mesh *old = rt.meshes[id];

		if (!old || (old->skinned != (u->skinned ? 1 : 0)))
			return 0;
	}
	else if (rt.meshes[id])
	{
		return 0;
	}

	attrs = calloc(vertex_count, sizeof(*attrs));
	if (u->skinned)
		skin_words = malloc((size_t)vertex_count * 2u * sizeof(uint32_t));
	face_normals = malloc((size_t)triangle_count * sizeof(uint32_t));
	mesh = calloc(1, sizeof(*mesh));
	if (u->fp_bake_uv_active)
	{
		rt_ensure_fp_refined_hit_material(u->fp_bake_src_mat[0], u->fp_bake_dst_mat[0]);
		rt_ensure_fp_refined_hit_material(u->fp_bake_src_mat[1], u->fp_bake_dst_mat[1]);
	}

	if (u->needs_pilot_visor_glass_mat)
		mats_resolved = malloc((size_t)triangle_count * sizeof(uint16_t));
	if (!attrs || (u->skinned && !skin_words) || !face_normals || !mesh ||
		(u->needs_pilot_visor_glass_mat && !mats_resolved))
	{
		free(attrs);
		free(skin_words);
		free(face_normals);
		free(mats_resolved);
		free(mesh);
		return 0;
	}

	if (u->fp_bake_uv_active)
	{
		rt_ensure_fp_refined_hit_material(u->fp_bake_src_mat[0], u->fp_bake_dst_mat[0]);
		rt_ensure_fp_refined_hit_material(u->fp_bake_src_mat[1], u->fp_bake_dst_mat[1]);
	}

	if (u->needs_pilot_visor_glass_mat)
	{
		uint16_t glass_slot = rt_ensure_pilot_visor_glass_material();

		for (t = 0; t < triangle_count; t++)
		{
			uint16_t m = rm->mats[t];

			mats_resolved[t] = (m == RT_REFINE_SYNTH_MAT_PILOT_VISOR_GLASS) ? glass_slot : m;
		}
		tri_mats = mats_resolved;
	}

	uint16_t osnm_slot = (rm->has_ao == 2u && rm->osnm_path[0])
		? xgpu_vulkan_surface_synth_register_trellis_osnm(rm->osnm_path) : 0u;
	uint32_t osnm_hi = 0xA000u | (osnm_slot ? (uint32_t)(osnm_slot & 0x0FFFu) : 1u);

	/* Pack full FP32 UVs and FP32-derived oct16 normals/tangents with preserved handedness */
	for (index = 0; index < vertex_count; index++)
	{
		const float *n = rm->nrm + index * 3u;
		const float *tv = rm->tan + index * 3u;
		const float *b = rm->bin + index * 3u;
		float cx = n[1] * tv[2] - n[2] * tv[1];
		float cy = n[2] * tv[0] - n[0] * tv[2];
		float cz = n[0] * tv[1] - n[1] * tv[0];

		attrs[index].uv[0] = rm->uv[index * 2u + 0u];
		attrs[index].uv[1] = rm->uv[index * 2u + 1u];
		attrs[index].normal = rt_fold_oct16(n);
		if (rm->has_ao == 2u && rm->ao && rm->ao[index] >= 0.0f)
		{
			float ao = rm->ao[index];
			float u2 = tv[0], v2 = tv[1];
			if (ao < 0.0f) ao = 0.0f; else if (ao > 1.0f) ao = 1.0f;
			if (u2 < 0.0f) u2 = 0.0f; else if (u2 > 1.0f) u2 = 1.0f;
			if (v2 < 0.0f) v2 = 0.0f; else if (v2 > 1.0f) v2 = 1.0f;
			attrs[index].tangent = (uint32_t)lroundf(u2 * 65535.0f) | ((uint32_t)lroundf(v2 * 65535.0f) << 16u);
			attrs[index].lightmap_uv = (osnm_hi << 16u) | (uint32_t)lroundf(ao * 65535.0f);
		}
		else if (rm->has_ao && rm->ao && rm->ao[index] >= 0.0f)
		{
			float ao = rm->ao[index];
			if (ao < 0.0f) ao = 0.0f;
			else if (ao > 1.0f) ao = 1.0f;
			attrs[index].tangent = rt_fold_oct16(tv);
			attrs[index].lightmap_uv = (0xA000u << 16u) | (uint32_t)lroundf(ao * 65535.0f);
		}
		else
		{
			attrs[index].tangent = rt_fold_oct16(tv);
			attrs[index].lightmap_uv = 0u;
		}
		attrs[index].flags = (cx * b[0] + cy * b[1] + cz * b[2] < 0.0f) ?
			XGPU_WORLD_RT_VERTEX_BITANGENT_NEGATIVE : 0u;

		if (u->skinned)
		{
			uint32_t wbits = 0u;
			float w0 = rm->weights2[index * 2u + 0u];

			memcpy(&wbits, &w0, 4u);
			skin_words[index * 2u + 0u] = ((uint32_t)rm->nodes2[index * 2u + 0u] & 0xFFu) |
				(((uint32_t)rm->nodes2[index * 2u + 1u] & 0xFFu) << 8);
			skin_words[index * 2u + 1u] = wbits;
		}
	}

	/* Precompute per-triangle oct16 face normals directly from FP32 positions + FP32 normals */
	for (t = 0; t < triangle_count; t++)
	{
		uint32_t i0 = rm->tris[t * 3u + 0u];
		uint32_t i1 = rm->tris[t * 3u + 1u];
		uint32_t i2 = rm->tris[t * 3u + 2u];
		const float *p0 = rm->pos + i0 * 3u;
		const float *p1 = rm->pos + i1 * 3u;
		const float *p2 = rm->pos + i2 * 3u;
		const float *n0 = rm->nrm + i0 * 3u;
		float e1x = p1[0] - p0[0], e1y = p1[1] - p0[1], e1z = p1[2] - p0[2];
		float e2x = p2[0] - p0[0], e2y = p2[1] - p0[1], e2z = p2[2] - p0[2];
		float fx = e1y * e2z - e1z * e2y;
		float fy = e1z * e2x - e1x * e2z;
		float fz = e1x * e2y - e1y * e2x;
		float f2 = fx * fx + fy * fy + fz * fz;

		if (f2 > 1.0e-20f)
		{
			float inv = 1.0f / sqrtf(f2);
			float fn[3] = { fx * inv, fy * inv, fz * inv };

			if (fn[0] * n0[0] + fn[1] * n0[1] + fn[2] * n0[2] < 0.0f)
			{
				fn[0] = -fn[0];
				fn[1] = -fn[1];
				fn[2] = -fn[2];
			}
			face_normals[t] = rt_fold_oct16(fn);
		}
		else
		{
			face_normals[t] = attrs[i0].normal;
		}
	}

	corners_at = rt_hit_room(triangle_count * 3u + vertex_count * 6u + (triangle_count + 1u) / 2u +
		vertex_count * 3u + triangle_count);
	if (!corners_at)
	{
		free(attrs);
		free(skin_words);
		free(face_normals);
		free(mats_resolved);
		free(mesh);
		return 0;
	}

	rt_mesh_bounds(mesh, rm->pos, vertex_count);
	mesh->indexed = 1;
	mesh->count = triangle_count;
	mesh->vertex_count = vertex_count;
	mesh->opaque_count = opaque_count;
	mesh->host_refined = 1u;

	if (u->skinned && !rt_skinned_mesh_keep(mesh, rm->pos, rm->tris, skin_words, attrs, rm->nrm, rm->tan, u->inverses, u->node_count))
	{
		free(attrs);
		free(skin_words);
		free(face_normals);
		free(mats_resolved);
		free(mesh);
		return 0;
	}

	if (replace_existing)
	{
		struct rt_mesh *old = rt.meshes[id];

		if (!old->skinned && !old->built && rt.pending)
			rt.pending--;
		if (old->structure)
			rt_garbage_add_named(old->own.buffer ? &old->own : NULL, old->structure);
		rt_mesh_glass_release(old);
		if (old->corners.buffer)
			rt_garbage_add(&old->corners, VK_NULL_HANDLE);
		rt_omm_free(old);
		free(old->triangles);
		free(old->inverses);
		free(old->parts);
		free(old->emitter_materials);
		free(old);
		rt.meshes[id] = NULL;
	}

	attributes_at = corners_at + triangle_count * 3u;
	materials_at = attributes_at + vertex_count * 6u;
	rt_hit_write(corners_at, rm->tris, triangle_count * 3u);
	rt_hit_write(attributes_at, attrs, vertex_count * 6u);
	rt_hit_write(materials_at, tri_mats, triangle_count / 2u);
	if (triangle_count & 1u)
	{
		uint32_t last = tri_mats[triangle_count - 1u];

		rt_hit_write(materials_at + triangle_count / 2u, &last, 1);
	}
	rt_hit_write(materials_at + (triangle_count + 1u) / 2u, rm->pos, vertex_count * 3u);
	rt_hit_write(materials_at + (triangle_count + 1u) / 2u + vertex_count * 3u, face_normals, triangle_count);

	record[0] = corners_at;
	record[1] = attributes_at;
	record[2] = materials_at;
	record[3] = opaque_count;
	rt_hit_write(RT_HIT_MESH + id * 4u, record, 4);
	{
		uint32_t scene_mesh[SCENE_MESH_WORDS];
		float centre_err = (fabsf(mesh->centre[0]) + fabsf(mesh->centre[1]) + fabsf(mesh->centre[2])) * 0.0005f;
		float radius_ceil = mesh->radius * 1.02f + 0.05f + centre_err;

		scene_mesh[SCENE_MESH_CLUSTERS] = 0u;
		scene_mesh[SCENE_MESH_TRI_COUNT] = triangle_count;
		scene_mesh[SCENE_MESH_BOUNDS_XY] = rt_half(mesh->centre[0]) | (rt_half(mesh->centre[1]) << 16);
		scene_mesh[SCENE_MESH_BOUNDS_ZR] = rt_half(mesh->centre[2]) | (rt_half(radius_ceil) << 16);
		rt_hit_write(SCENE_MESH_AT + id * SCENE_MESH_WORDS, scene_mesh, SCENE_MESH_WORDS);
	}

	if (!mesh->skinned)
		rt_mesh_prepare_glass_split(id, mesh);
	else
		mesh->cutout_end = triangle_count;
	(void)rt_mesh_promote_solid_cutouts(id, mesh, 1);

	/* Track whether any opaque triangle [0 .. opaque_count) uses a two-sided material
	 * (SCENE_INSTANCE_TWO_SIDED_BIT). Cutouts [opaque_count .. cutout_end) route to
	 * Stream 2 (per-material VISBUF_MAT_TWO_SIDED); transparents [cutout_end .. count)
	 * are never rasterized in VisBuf. */
	mesh->has_two_sided = 0u;
	for (index = 0; index < mesh->opaque_count; index++)
	{
		uint32_t mw = rt.hit_words[materials_at + (index >> 1u)];
		uint32_t mat_id = (mw >> ((index & 1u) << 4u)) & 0xFFFFu;

		if (mat_id < XGPU_WORLD_RT_MATERIALS &&
			(rt.materials_kept[mat_id].flags & XGPU_WORLD_RT_MATERIAL_TWO_SIDED) != 0u)
		{
			mesh->has_two_sided = 1u;
			break;
		}
	}

	if (rt.micromaps && mesh->opaque_count < (mesh->skinned ? triangle_count : mesh->cutout_end))
	{
		mesh->omm_uvs = malloc((size_t)vertex_count * 8u);
		mesh->omm_materials = malloc((size_t)(triangle_count - mesh->opaque_count) * 2u);
		if (mesh->omm_uvs && mesh->omm_materials)
		{
			for (index = 0; index < vertex_count; index++)
			{
				mesh->omm_uvs[index * 2u] = attrs[index].uv[0];
				mesh->omm_uvs[index * 2u + 1u] = attrs[index].uv[1];
			}
			for (index = mesh->opaque_count; index < triangle_count; index++)
			{
				uint32_t mw = rt.hit_words[materials_at + (index >> 1u)];

				mesh->omm_materials[index - mesh->opaque_count] = (uint16_t)((mw >> ((index & 1u) << 4u)) & 0xFFFFu);
			}
			mesh->omm = RT_OMM_WANTED;
			rt.omm_wanted_any = 1;
		}
		else
		{
			free(mesh->omm_uvs);
			free(mesh->omm_materials);
			mesh->omm_uvs = NULL;
			mesh->omm_materials = NULL;
		}
	}

	rt.meshes[id] = mesh;
	rt.meshes_serial++;
	if (!mesh->skinned)
		rt.pending++;
	else if (replace_existing)
	{
		/* Rebind any live GPU-skinned instances referencing this mesh ID cleanly:
		 * defer-free their old BLAS, release their old skinning output slot, and
		 * queue an immediate re-skin + fresh BLAS build on the upgraded mesh. */
		int rebound = 0;

		for (index = 0; index < rt.skinned_count; index++)
		{
			struct rt_skinned *obj = rt.skinned[index];

			if (!obj || obj->mesh != id)
				continue;
			if (obj->structure)
				rt_garbage_add_named(&obj->own, obj->structure);
			else if (obj->own.buffer)
				rt_garbage_add(&obj->own, VK_NULL_HANDLE);
			rt_live_bytes(0, obj->bytes);
			obj->structure = VK_NULL_HANDLE;
			memset(&obj->own, 0, sizeof(obj->own));
			obj->address = 0;
			obj->bytes = 0;
			obj->update_scratch = 0;
			obj->sizes_cached = 0;
			if (obj->out_at != RT_NO_OUT && rt.free_out_count < RT_SKINNED)
			{
				rt.free_outs[rt.free_out_count].at = obj->out_at;
				rt.free_outs[rt.free_out_count].count = obj->vertex_count;
				rt.free_out_count++;
			}
			obj->out_at = RT_NO_OUT;
			obj->vertex_count = 0;
			obj->built = 0;
			obj->node_count = 0;
			obj->last_kf_generation = 0;
			obj->last_skin_serial = 0;
			obj->last_blas_serial = 0;
			obj->out_buf_version[0] = 0;
			obj->out_buf_version[1] = 0;
			obj->needs_rebuild = 0;
			obj->blas_due = 0;
			obj->due = 1;
			rebound = 1;
		}
		if (rebound)
		{
			rt.skin_due = 1;
			rt.skin_built_serial = 0;
			rt.instances_serial++;
		}
	}
	free(attrs);
	free(skin_words);
	free(face_normals);
	free(mats_resolved);
	if (u->refine_log[0])
	{
		host_logf(u->degraded ? HOST_LOG_WARN : HOST_LOG_INFO, "vulkan: %s (%s FP32 host, opaque=%u)",
			u->refine_log, u->skinned ? "skinned" : "rigid", opaque_count);
	}
	else if (u->node_index >= 0)
	{
		host_logf(HOST_LOG_INFO, "vulkan: rt_mesh_refine: upgraded %s LOD %d node %d (%u -> %u tris, %s FP32 host, opaque=%u)",
			u->recipe_name ? u->recipe_name : "mesh", u->lod, u->node_index, u->old_tris, u->new_tris,
			u->skinned ? "skinned" : "rigid", opaque_count);
	}
	else
	{
		host_logf(HOST_LOG_INFO, "vulkan: rt_mesh_refine: upgraded %s LOD %d (%u -> %u tris, %s FP32 host, opaque=%u)",
			u->recipe_name ? u->recipe_name : "mesh", u->lod, u->old_tris, u->new_tris,
			u->skinned ? "skinned" : "rigid", opaque_count);
	}
	rt_mesh_report_record_upgrade(u, 0, (uint64_t)mesh->bytes);
	return 1;
}

void xgpu_vulkan_rt_mesh_swap_begin(void)
{
	rt_mesh_refine_reset();
}

void xgpu_vulkan_rt_mesh_swap_end(void)
{
	rt_mesh_refine_apply_pending();
}

void rt_mesh_refine_apply_pending(void)
{
	struct rt_refine_upgrade upgrades[RT_CHIEF_MAX_RETRO];
	int camp, batches = 0;

	rt_mesh_refine_set_fp_refined_atlas_fn(xgpu_vulkan_surface_synth_fp_refined_atlas);
	if (!rt.ready || !rt_mesh_refine_has_pending())
		return;
	camp = rt_refine_campaign_status();
	if (camp < 0)
		return;
	while (rt_mesh_refine_has_pending() && batches < 1024)
	{
		int count = 0, k;

		memset(upgrades, 0, sizeof(upgrades));
		if (!rt_mesh_refine_flush_pending_ex(camp, rt_refine_mat_name_cb, NULL,
				rt_refine_mat_flags_cb, NULL, upgrades, &count))
			break;
		for (k = 0; k < count; k++)
		{
			if (!rt_mesh_upload_refined(&upgrades[k], 1))
			{
				host_logf(HOST_LOG_WARN, "vulkan: rt_mesh_refine: failed to upload pending %s mesh %u (%u -> %u tris, %s)",
					upgrades[k].recipe_name ? upgrades[k].recipe_name : "mesh", upgrades[k].mesh_id,
					upgrades[k].old_tris, upgrades[k].new_tris, upgrades[k].skinned ? "skinned" : "rigid");
			}
			rt_refine_upgrade_free(&upgrades[k]);
		}
		batches++;
	}
}

#include "rt_bsp_refine.inc"

void xgpu_vulkan_rt_mesh_indexed(uint32_t id, const void *data, uint32_t size, int skinned)
{
	rt_mesh_refine_set_fp_refined_atlas_fn(xgpu_vulkan_surface_synth_fp_refined_atlas);
	const struct xgpu_world_rt_mesh *header = data;
	const float *positions;
	const uint32_t *indices;
	const struct xgpu_world_rt_vertex *attributes;
	const uint16_t *triangle_materials;
	const struct xgpu_world_rt_material *materials;
	struct rt_mesh *mesh;
	uint32_t vertex_count, triangle_count, opaque_count, index, record[4], corners_at, attributes_at, materials_at, node_count = 0;
	const float *inverses = NULL;
	uint64_t base_expected, expected;
	int has_node_from_bind = 0;
	float node_from_bind[12];
	const char *node_from_bind_invalid_reason = NULL;
	struct rt_bsp_refined bsp_ref;
	int has_bsp_ref = 0;

	memset(&bsp_ref, 0, sizeof(bsp_ref));

	if (!rt.ready || !id || id >= XGPU_STREAM_WORLD_AO_MESHES || rt.meshes[id] || !data || size < sizeof(*header))
		return;
	rt_garbage_collect();
	vertex_count = header->vertex_count;
	triangle_count = header->triangle_count;
	opaque_count = header->opaque_count;
	if (!vertex_count || vertex_count > XGPU_WORLD_RT_VERTICES || !triangle_count ||
		triangle_count > XGPU_STREAM_WORLD_AO_MESH_TRIANGLES || header->opaque_count > triangle_count ||
		header->material_count > XGPU_WORLD_RT_MATERIALS)
		return;
	base_expected = sizeof(*header) + (uint64_t)vertex_count * 12u + (uint64_t)triangle_count * 12u +
		(uint64_t)vertex_count * sizeof(struct xgpu_world_rt_vertex) + (((uint64_t)triangle_count * 2u + 3u) & ~(uint64_t)3u) +
		(uint64_t)header->material_count * sizeof(struct xgpu_world_rt_material);
	expected = base_expected;
	/* (a skinned one's skinning after: two words a vertex; then its nodes'
	count and their default inverses) */
	if (skinned)
	{
		expected += (uint64_t)vertex_count * 8u;
		if (expected + 4u > size)
			return;
		memcpy(&node_count, (const unsigned char *)data + expected, 4);
		if (!node_count || node_count > XGPU_WORLD_RT_POSE_NODES)
			return;
		inverses = (const float *)((const unsigned char *)data + expected + 4u);
		expected += 4u + (uint64_t)node_count * 48u;
		if (expected != size)
			return;
	}
	else
	{
		int has_meta = ((header->pad[0] >> 16) == XGPU_WORLD_RT_MESH_META_MAGIC);
		int has_rigid_ext = (has_meta && (header->pad[3] & XGPU_WORLD_RT_MESH_META_FLAG_RIGID_EXT) != 0u);

		if (!has_rigid_ext)
		{
			if (expected != size)
				return;
		}
		else if (size == base_expected)
		{
			node_from_bind_invalid_reason = "node_from_bind_ext_truncated";
		}
		else
		{
			struct xgpu_world_rt_rigid_ext ext;

			if (size < base_expected + sizeof(ext))
				return;
			memcpy(&ext, (const unsigned char *)data + base_expected, sizeof(ext));
			if (ext.magic != XGPU_WORLD_RT_RIGID_EXT_MAGIC || ext.version == 0u ||
				ext.byte_length < sizeof(ext) || base_expected + (uint64_t)ext.byte_length != size)
				return;
			if ((ext.flags & XGPU_WORLD_RT_RIGID_EXT_HAS_NODE_FROM_BIND) != 0u)
			{
				memcpy(node_from_bind, ext.node_from_bind, sizeof(node_from_bind));
				if (rt_mesh_refine_validate_node_from_bind(node_from_bind, &node_from_bind_invalid_reason))
				{
					has_node_from_bind = 1;
					node_from_bind_invalid_reason = NULL;
				}
			}
		}
	}
	for (index = 0; index < node_count * 12u; index++)
	{
		if (!isfinite(inverses[index]) || fabsf(inverses[index]) > 1.0e6f)
			return;
	}
	positions = (const float *)(header + 1);
	indices = (const uint32_t *)(positions + (size_t)vertex_count * 3u);
	attributes = (const struct xgpu_world_rt_vertex *)(indices + (size_t)triangle_count * 3u);
	triangle_materials = (const uint16_t *)(attributes + vertex_count);
	materials = (const struct xgpu_world_rt_material *)((const unsigned char *)triangle_materials +
		(((size_t)triangle_count * 2u + 3u) & ~(size_t)3u));
	/* (every position, corner, material and slot in range: the shaders
	read them unchecked) */
	for (index = 0; index < vertex_count * 3u; index++)
	{
		if (!isfinite(positions[index]) || fabsf(positions[index]) > 1.0e6f)
			return;
	}
	for (index = 0; index < triangle_count * 3u; index++)
	{
		if (indices[index] >= vertex_count)
			return;
	}
	for (index = 0; index < vertex_count; index++)
	{
		if (!isfinite(attributes[index].uv[0]) || !isfinite(attributes[index].uv[1]))
			return;
	}
	for (index = 0; index < triangle_count; index++)
	{
		if (triangle_materials[index] >= XGPU_WORLD_RT_MATERIALS)
			return;
	}
	for (index = 0; index < header->material_count; index++)
	{
		if (!rt_material_checked(&materials[index]))
			return;
	}
	{
		const uint32_t *skin = NULL;

		if (skinned)
		{
			skin = (const uint32_t *)(materials + header->material_count);
			for (index = 0; index < vertex_count; index++)
			{
				float weight;

				memcpy(&weight, &skin[index * 2u + 1u], 4);
				if ((skin[index * 2u] & 0xFFFFu) != skin[index * 2u] || (skin[index * 2u] & 0xFFu) >= XGPU_WORLD_RT_POSE_NODES ||
					(skin[index * 2u] >> 8) >= XGPU_WORLD_RT_POSE_NODES || !(weight >= 0.0f && weight <= 1.0f))
					return;
			}
		}
		/* 64-bit host FP32 procedural mesh refinement (Chief R15, Marines, Crewman,
		 * Pilot + R4 visor, Jackal R4, Warthog R8, Pelican R6, FP viewmodels, and
		 * declarative generic vehicles/scenery/pickups/frag) */
		if (rt_mesh_refine_enabled())
		{
			struct rt_refine_skinned_input rin;
			struct rt_refine_mat_flags_ctx fctx;
			struct rt_refine_upgrade cur_up;
			struct rt_refine_upgrade retro_up[RT_CHIEF_MAX_RETRO];
			int has_cur = 0, retro_count = 0, rk;

			memset(&rin, 0, sizeof(rin));
			memset(&cur_up, 0, sizeof(cur_up));
			memset(retro_up, 0, sizeof(retro_up));
			fctx.incoming = materials;
			fctx.incoming_count = header->material_count;
			rin.mesh_id = id;
			rin.vertex_count = vertex_count;
			rin.triangle_count = triangle_count;
			rin.opaque_count = header->opaque_count;
			rin.node_count = skinned ? node_count : 0u;
			rin.positions = positions;
			rin.indices = indices;
			rin.tri_materials = triangle_materials;
			rin.skin_words = skin;
			rin.inverses = skinned ? inverses : NULL;
			rin.rt_attributes = attributes;
			rin.material_name_fn = rt_refine_mat_name_cb;
			rin.material_flags_fn = rt_refine_mat_flags_cb;
			rin.material_flags_user = &fctx;
			rin.is_campaign_map = rt_refine_campaign_status();
			rin.node_index = -1;
			rin.lod_tier = -1;
			if ((header->pad[0] >> 16) == XGPU_WORLD_RT_MESH_META_MAGIC)
			{
				uint32_t raw_tier = (header->pad[0] >> 12) & 0xFu;
				uint32_t raw_node = header->pad[0] & 0x3FFu;

				rin.has_mesh_meta = 1;
				rin.lod_tier = (raw_tier < 15u) ? (int)raw_tier : -1;
				rin.node_index = (raw_node == 0x3FFu) ? -1 : (int)raw_node;
				rin.whole_model_tris = header->pad[1];
				rin.model_tag_hash = header->pad[2];
				rin.whole_node_count = header->pad[3] & 0xFFFFu;
				rin.is_fp_model = (int)((header->pad[3] >> 16) & 1u);
			}
			if (!skinned)
			{
				rin.has_node_from_bind = has_node_from_bind;
				if (has_node_from_bind)
					memcpy(rin.node_from_bind, node_from_bind, sizeof(rin.node_from_bind));
				rin.node_from_bind_invalid_reason = node_from_bind_invalid_reason;
			}

			if (rt_mesh_refine_try_skinned(&rin, &cur_up, &has_cur, retro_up, &retro_count))
			{
				if (!rt.hit_words)
					(void)rt_hit_room(0);
				if (rt.hit_words)
					rt_register_mesh_materials(materials, header->material_count);
				for (rk = 0; rk < retro_count; rk++)
				{
					(void)rt_mesh_upload_refined(&retro_up[rk], 1);
					rt_refine_upgrade_free(&retro_up[rk]);
				}
				if (has_cur)
				{
					int uploaded = rt_mesh_upload_refined(&cur_up, 0);

					rt_refine_upgrade_free(&cur_up);
					if (uploaded)
						return;
				}
			}
			else if (cur_up.refine_log[0] &&
				!strstr(cur_up.refine_log, "deferred_waiting_nodes"))
			{
				host_logf(cur_up.degraded ? HOST_LOG_WARN : HOST_LOG_INFO, "vulkan: %s", cur_up.refine_log);
				rt_mesh_report_record_upgrade(&cur_up, 1, 0u);
			}
		}
	}
	/* General-purpose watertight architectural BSP edge beveler + ceiling lamp louvers */
	if (!skinned && ((header->pad[0] >> 16) != XGPU_WORLD_RT_MESH_META_MAGIC) &&
		triangle_count >= 500u && opaque_count > 0u)
	{
		if (rt_bsp_refine_arch(id, positions, indices, attributes, triangle_materials,
			vertex_count, triangle_count, opaque_count, materials, header->material_count, &bsp_ref))
		{
			positions = bsp_ref.positions;
			indices = bsp_ref.indices;
			attributes = bsp_ref.attributes;
			triangle_materials = bsp_ref.tri_materials;
			vertex_count = bsp_ref.vertex_count;
			triangle_count = bsp_ref.triangle_count;
			opaque_count = bsp_ref.opaque_count;
			has_bsp_ref = 1;
		}
	}
	mesh = calloc(1, sizeof(*mesh));
	if (!mesh)
	{
		if (has_bsp_ref) rt_bsp_refined_free(&bsp_ref);
		return;
	}
	/* (its positions after its triangles' materials, the mesh's own space:
	the material evaluation's footprint, lt/material.glsl's material_hit, at
	materials + (triangles + 1) / 2; followed by Wave 63D precomputed oct16
	face normals per triangle at positions + vertex_count * 3 so RADV trace.comp
	reads hit_face in 1 SSBO load instead of 13 scattered loads) */
	corners_at = rt_hit_room(triangle_count * 3u + vertex_count * 6u + (triangle_count + 1u) / 2u +
		vertex_count * 3u + triangle_count);
	if (!corners_at)
	{
		free(mesh);
		if (has_bsp_ref) rt_bsp_refined_free(&bsp_ref);
		return;
	}
	rt_mesh_bounds(mesh, positions, vertex_count);
	mesh->indexed = 1;
	mesh->count = triangle_count;
	mesh->vertex_count = vertex_count;
	mesh->opaque_count = opaque_count;
	/* its data and record in the hit table */
	attributes_at = corners_at + triangle_count * 3u;
	materials_at = attributes_at + vertex_count * 6u;
	rt_hit_write(corners_at, indices, triangle_count * 3u);
	rt_hit_write(attributes_at, attributes, vertex_count * 6u);
	rt_hit_write(materials_at, triangle_materials, triangle_count / 2u);
	if (triangle_count & 1u)
	{
		uint32_t last = triangle_materials[triangle_count - 1];

		rt_hit_write(materials_at + triangle_count / 2u, &last, 1);
	}
	rt_hit_write(materials_at + (triangle_count + 1u) / 2u, positions, vertex_count * 3u);
	{
		uint32_t *face_normals = malloc((size_t)triangle_count * sizeof(uint32_t));
		uint32_t t;

		if (face_normals)
		{
			for (t = 0; t < triangle_count; t++)
			{
				uint32_t i0 = indices[t * 3u + 0u];
				uint32_t i1 = indices[t * 3u + 1u];
				uint32_t i2 = indices[t * 3u + 2u];
				const float *p0 = positions + i0 * 3u;
				const float *p1 = positions + i1 * 3u;
				const float *p2 = positions + i2 * 3u;
				float e1x = p1[0] - p0[0], e1y = p1[1] - p0[1], e1z = p1[2] - p0[2];
				float e2x = p2[0] - p0[0], e2y = p2[1] - p0[1], e2z = p2[2] - p0[2];
				float fx = e1y * e2z - e1z * e2y;
				float fy = e1z * e2x - e1x * e2z;
				float fz = e1x * e2y - e1y * e2x;
				float f2 = fx * fx + fy * fy + fz * fz;
				uint32_t n0_pk = attributes[i0].normal;
				uint32_t pk = n0_pk;

				if (f2 > 1.0e-20f)
				{
					float inv = 1.0f / sqrtf(f2);
					float nx, ny, nz, s, ox, oy;
					int16_t ex = (int16_t)(n0_pk & 0xFFFFu), ey = (int16_t)(n0_pk >> 16);
					float ux = ex == -32768 ? -1.0f : (float)ex / 32767.0f;
					float uy = ey == -32768 ? -1.0f : (float)ey / 32767.0f;
					float uz = 1.0f - fabsf(ux) - fabsf(uy);
					float ut = uz < 0.0f ? -uz : 0.0f;

					ux += ux >= 0.0f ? -ut : ut;
					uy += uy >= 0.0f ? -ut : ut;
					nx = fx * inv;
					ny = fy * inv;
					nz = fz * inv;
					if (nx * ux + ny * uy + nz * uz < 0.0f)
					{
						nx = -nx;
						ny = -ny;
						nz = -nz;
					}
					s = fabsf(nx) + fabsf(ny) + fabsf(nz);
					if (s > 1.0e-12f)
					{
						ox = nx / s;
						oy = ny / s;
						if (nz < 0.0f)
						{
							float tx = (1.0f - fabsf(oy)) * (ox >= 0.0f ? 1.0f : -1.0f);
							float ty = (1.0f - fabsf(ox)) * (oy >= 0.0f ? 1.0f : -1.0f);
							ox = tx;
							oy = ty;
						}
						if (ox < -1.0f) ox = -1.0f;
						if (ox > 1.0f) ox = 1.0f;
						if (oy < -1.0f) oy = -1.0f;
						if (oy > 1.0f) oy = 1.0f;
						pk = ((uint32_t)(uint16_t)(int16_t)lrintf(ox * 32767.0f)) |
							(((uint32_t)(uint16_t)(int16_t)lrintf(oy * 32767.0f)) << 16);
					}
				}
				face_normals[t] = pk;
			}
			rt_hit_write(materials_at + (triangle_count + 1u) / 2u + vertex_count * 3u,
				face_normals, triangle_count);
			free(face_normals);
		}
	}
	record[0] = corners_at;
	record[1] = attributes_at;
	record[2] = materials_at;
	/* VisBuf must draw the refined opaque range, including newly inserted triangles. */
	record[3] = opaque_count;
	rt_hit_write(RT_HIT_MESH + id * 4u, record, 4);
	{
		uint32_t scene_mesh[SCENE_MESH_WORDS];
		float centre_err = (fabsf(mesh->centre[0]) + fabsf(mesh->centre[1]) + fabsf(mesh->centre[2])) * 0.0005f;
		float radius_ceil = mesh->radius * 1.02f + 0.05f + centre_err;

		scene_mesh[SCENE_MESH_CLUSTERS] = 0u;
		scene_mesh[SCENE_MESH_TRI_COUNT] = triangle_count;
		scene_mesh[SCENE_MESH_BOUNDS_XY] = rt_half(mesh->centre[0]) | (rt_half(mesh->centre[1]) << 16);
		scene_mesh[SCENE_MESH_BOUNDS_ZR] = rt_half(mesh->centre[2]) | (rt_half(radius_ceil) << 16);
		rt_hit_write(SCENE_MESH_AT + id * SCENE_MESH_WORDS, scene_mesh, SCENE_MESH_WORDS);
	}
	/* (a skinned one: its rest vertices for the skinning, its corners kept
	for its objects' builds; no structure of its own) */
	if (skinned && !rt_skinned_mesh_keep(mesh, positions, indices, (const uint32_t *)(materials + header->material_count),
		attributes, NULL, NULL, inverses, node_count))
	{
		free(mesh);
		return;
	}
	/* (a material once a map: the GPU may be reading it) */
	rt_register_mesh_materials(materials, header->material_count);
	if (!skinned)
		rt_mesh_prepare_glass_split(id, mesh);
	else
		mesh->cutout_end = triangle_count;
	(void)rt_mesh_promote_solid_cutouts(id, mesh, 1);
	/* Track whether any opaque triangle [0 .. opaque_count) uses a two-sided material
	 * (SCENE_INSTANCE_TWO_SIDED_BIT). Cutouts [opaque_count .. cutout_end) route to
	 * Stream 2 (per-material VISBUF_MAT_TWO_SIDED); transparents [cutout_end .. count)
	 * are never rasterized in VisBuf. */
	mesh->has_two_sided = 0u;
	for (index = 0; index < mesh->opaque_count; index++)
	{
		uint32_t mw = rt.hit_words[materials_at + (index >> 1u)];
		uint32_t mat_id = (mw >> ((index & 1u) << 4u)) & 0xFFFFu;

		if (mat_id < XGPU_WORLD_RT_MATERIALS &&
			(rt.materials_kept[mat_id].flags & XGPU_WORLD_RT_MATERIAL_TWO_SIDED) != 0u)
		{
			mesh->has_two_sided = 1u;
			break;
		}
	}
	/* (its alpha-tested triangles' micromap, made once their maps are
	found: their map coordinates and materials kept till then) */
	if (rt.micromaps && mesh->opaque_count < (skinned ? triangle_count : mesh->cutout_end))
	{
		mesh->omm_uvs = malloc((size_t)vertex_count * 8u);
		mesh->omm_materials = malloc((size_t)(triangle_count - mesh->opaque_count) * 2u);
		if (mesh->omm_uvs && mesh->omm_materials)
		{
			for (index = 0; index < vertex_count; index++)
			{
				mesh->omm_uvs[index * 2u] = attributes[index].uv[0];
				mesh->omm_uvs[index * 2u + 1u] = attributes[index].uv[1];
			}
			for (index = mesh->opaque_count; index < triangle_count; index++)
			{
				uint32_t mw = rt.hit_words[materials_at + (index >> 1u)];

				mesh->omm_materials[index - mesh->opaque_count] = (uint16_t)((mw >> ((index & 1u) << 4u)) & 0xFFFFu);
			}
			mesh->omm = RT_OMM_WANTED;
			rt.omm_wanted_any = 1;
		}
		else
		{
			free(mesh->omm_uvs);
			free(mesh->omm_materials);
			mesh->omm_uvs = NULL;
			mesh->omm_materials = NULL;
		}
	}
	rt.meshes[id] = mesh;
	rt.meshes_serial++;
	if (!mesh->skinned)
		rt.pending++;
	if (has_bsp_ref)
		rt_bsp_refined_free(&bsp_ref);
}

/* the materials' evaluations (xgpu_stream.h's WORLD_AO_MESH _MATERIALS),
each in its place in the hit table, checked as the materials are (every
slot in range, every number finite: the shaders read them unchecked) */
void xgpu_vulkan_rt_material_evals(const struct xgpu_world_rt_material_eval *evals, uint32_t count)
{
	uint32_t index, map, field;

	if (!rt.ready || !evals || (!rt.hit_words && !rt_hit_room(0)))
		return;
	for (index = 0; index < count && index < XGPU_WORLD_RT_MATERIALS; index++)
	{
		const struct xgpu_world_rt_material_eval *eval = &evals[index];
		const float *numbers = eval->detail_scale;
		int good = eval->index < XGPU_WORLD_RT_MATERIALS;

		for (map = 0; map < XGPU_WORLD_RT_EVAL_MAPS; map++)
			good = good && eval->slots[map] < XGPU_WORLD_RT_TEXTURES;
		/* (detail_scale, bump_scale and illumination_scale, nine floats) */
		for (field = 0; field < 9; field++)
			good = good && isfinite(numbers[field]);
		good = good && isfinite(eval->specular_brightness) && isfinite(eval->lightmap_brightness_scale);
		/* (the shader's intensity and radiosity power, four floats) */
		for (field = 0; field < 3; field++)
			good = good && isfinite(eval->intensity[field]);
		good = good && isfinite(eval->radiosity_power);
		/* (a change counted: the emitters' list is made from them) */
		if (good && memcmp(rt.hit_words + RT_HIT_EVAL + eval->index * 32u, eval, 128))
		{
			rt_hit_write(RT_HIT_EVAL + eval->index * 32u, eval, 32);
			rt.eval_arrived[eval->index] = 1;
			for (map = 0; map < XGPU_WORLD_RT_EVAL_MAPS; map++)
				rt.eval_slots[eval->index][map] = (uint16_t)eval->slots[map];
			if ((eval->class_bits & XGPU_WORLD_RT_EVAL_CLASS_MASK) == XGPU_WORLD_RT_EVAL_CLASS_ENVIRONMENT)
			{
				rt_texture_mark_usage(eval->slots[0], RT_TEX_USE_COLOR);
				rt_texture_mark_usage(eval->slots[1], RT_TEX_USE_COLOR);
				rt_texture_mark_usage(eval->slots[2], RT_TEX_USE_COLOR);
				rt_texture_mark_usage(eval->slots[3], RT_TEX_USE_COLOR);
				rt_texture_mark_usage(eval->slots[4],
					(eval->class_bits & XGPU_WORLD_RT_EVAL_BIT_BUMP_IS_SPECULAR_MASK) ?
						RT_TEX_USE_COLOR : RT_TEX_USE_NORMAL);
				rt_texture_mark_usage(eval->slots[5], RT_TEX_USE_MASK);
			}
			else if ((eval->class_bits & XGPU_WORLD_RT_EVAL_CLASS_MASK) == XGPU_WORLD_RT_EVAL_CLASS_MODEL)
			{
				rt_texture_mark_usage(eval->slots[0], RT_TEX_USE_COLOR);
				rt_texture_mark_usage(eval->slots[1], RT_TEX_USE_COLOR);
			}
			rt.evals_serial++;
			rt_push_eval_to_pbr(eval);
		}
	}
}

/* the frame's animated values (_MATERIAL_FRAME) into the next copy, which
the frame's passes read (xgpu_vulkan_rt_eval_frame_at); a material not
given this frame keeps what the copy held: a material that animates is
sent every frame, world_rt.c) */
void xgpu_vulkan_rt_material_frame(const struct xgpu_world_rt_material_frame *frames, uint32_t count)
{
	uint32_t index, at;
	static const uint32_t zeros[8];

	if (!rt.ready || (!rt.hit_words && !rt_hit_room(0)))
		return;
	rt.eval_frame = (rt.eval_frame + 1u) % RT_EVAL_FRAMES;
	at = RT_HIT_EVAL_FRAME + rt.eval_frame * XGPU_WORLD_RT_MATERIALS * 8u;
	for (index = 0; frames && index < count && index < XGPU_WORLD_RT_MATERIALS; index++)
	{
		const struct xgpu_world_rt_material_frame *frame = &frames[index];

		if (frame->index < XGPU_WORLD_RT_MATERIALS)
			rt_hit_write(at + frame->index * 8u, isfinite(frame->offset[0]) && isfinite(frame->offset[1]) ? (const void *)frame :
				(const void *)zeros, 8);
	}
}

struct xgpu_vulkan_image *xgpu_vulkan_rt_material_map(uint32_t material, uint32_t map)
{
	uint32_t slot;

	if (!rt.ready || material >= XGPU_WORLD_RT_MATERIALS || map >= XGPU_WORLD_RT_EVAL_MAPS)
		return NULL;
	slot = rt.eval_slots[material][map];
	if (!slot || slot >= XGPU_WORLD_RT_TEXTURES || rt.textures[slot].source == XGPU_STREAM_SOURCE_NONE)
		return NULL;
	return xgpu_vulkan_textures_get(&rt.textures[slot]);
}

uint32_t xgpu_vulkan_rt_material_class(uint32_t material)
{
	if (!rt.ready || !rt.hit_words || material >= XGPU_WORLD_RT_MATERIALS)
		return 0;
	return rt.hit_words[RT_HIT_EVAL + material * 32u + 1u];
}

/* where this frame's animated values start in the hit table (words) */
uint32_t xgpu_vulkan_rt_scene_records_at(void)
{
	return RT_HIT_SCENE;
}

uint32_t xgpu_vulkan_rt_scene_copy(void)
{
	return rt.current >= 0 ? (uint32_t)rt.current : 0u;
}

uint32_t xgpu_vulkan_rt_eval_frame_at(void)
{
	return RT_HIT_EVAL_FRAME + rt.eval_frame * XGPU_WORLD_RT_MATERIALS * 8u;
}

/* the frame's glows (_GLOWS) into the next copy, each given instance's
noted (its first and count): those in order of their instances, each whole
(its material, maps and slots in range, its numbers finite); the rest left
out */
void xgpu_vulkan_rt_glows(const struct xgpu_world_rt_glow *glows, uint32_t count)
{
	uint32_t index, at, kept = 0, last = 0;

	if (!rt.ready || (!rt.hit_words && !rt_hit_room(0)))
		return;
	rt.glow_copy = (rt.glow_copy + 1u) % RT_EVAL_FRAMES;
	at = RT_HIT_GLOWS + rt.glow_copy * RT_GLOW_COPY;
	memset(rt.glow_count, 0, sizeof(rt.glow_count));
	for (index = 0; glows && index < count && index < XGPU_WORLD_RT_GLOWS; index++)
	{
		const struct xgpu_world_rt_glow *glow = &glows[index];
		const float *numbers = &glow->transforms[0][0][0];
		int good = glow->instance < XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM && glow->instance >= last &&
			glow->material < XGPU_WORLD_RT_MATERIALS && glow->map_count >= 1u && glow->map_count <= 4u &&
			isfinite(glow->fade), k;

		for (k = 0; good && k < 4; k++)
			good = glow->slots[k] < XGPU_WORLD_RT_TEXTURES;
		for (k = 0; good && k < 32; k++)
			good = isfinite(numbers[k]);
		if (!good)
			break;
		if (!rt.glow_count[glow->instance])
		{
			rt.glow_first[glow->instance] = (uint16_t)kept;
			rt.glow_material[glow->instance] = (uint16_t)glow->material;
		}
		rt.glow_count[glow->instance]++;
		rt_hit_write(at + kept * XGPU_WORLD_RT_GLOW_WORDS, glow, XGPU_WORLD_RT_GLOW_WORDS);
		last = glow->instance;
		kept++;
	}
	rt.glows_kept = kept;
}

void xgpu_vulkan_rt_glow_draws(uint32_t *at, uint32_t *count)
{
	*at = RT_HIT_GLOWS + rt.glow_copy * RT_GLOW_COPY;
	*count = rt.glows_kept;
}

#include "xgpu_vulkan_rt_bindless.inc"


/* Internal bridges for static helpers defined in xgpu_vulkan_rt_bindless.inc */
int rt_hit_sets_make_init(void)
{
	return rt_hit_sets_make();
}

int rt_view_is_stand_in(VkImageView view)
{
	return rt_is_stand_in_view(view);
}

void rt_textures_find_run(void)
{
	rt_textures_find();
}

int rt_settling_get(void)
{
	return rt_settling;
}

void rt_settling_set(int active)
{
	rt_settling = active;
}
