/*
XGPU_VULKAN_RT_SKIN.C

GPU skeletal skinning (xgpu_spirv_rt_skin), GPU bone TRS interpolation
(rt_bone_interp.comp), rest/double-buffered output buffer management,
skinned object registry, and skinned BLAS build/refit.

Render thread alone, as the core.
*/

#include "xgpu_vulkan_rt_internal.h"

/* ---------- the skinning */

/* the words a skin buffer of so many used needs room for more, doubled
from RT_SKIN_FIRST_WORDS (0: past most) */
static uint32_t rt_skin_words(uint32_t used, uint32_t more, uint32_t most)
{
	uint64_t words = RT_SKIN_FIRST_WORDS;

	while (words < (uint64_t)used + more)
		words *= 2u;
	return words > most ? 0 : (uint32_t)words;
}

/* the rest buffer made, or made larger, with room for more words (on growth
the old buffer's bytes are copied on the GPU in rt_skin before the compute
pass reads it, then deferred-freed via rt_garbage_add). FALSE: no room */
static int rt_rests_room(uint32_t more)
{
	uint32_t words = rt_skin_words(rt.rests_used, more, RT_SKIN_RESTS);
	struct rt_buffer grown;

	if (!words)
		return 0;
	if (rt.rests.buffer && (VkDeviceSize)words * 4u <= rt.rests.size)
		return 1;
	if (rt.rests.buffer && rt.rests_copy_count >= RT_RESTS_COPIES)
		return 0;
	if (!rt_buffer_make((VkDeviceSize)words * 4u, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
		VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, RT_HOST_NEAR, &grown))
		return 0;
	if (rt.rests.buffer)
	{
		VkDeviceSize start = rt.rests_copy_count ?
			rt.rests_copies[rt.rests_copy_count - 1].offset + rt.rests_copies[rt.rests_copy_count - 1].size : 0;
		VkDeviceSize end = (VkDeviceSize)rt.rests_used * 4u;

		if (end > start)
		{
			rt.rests_copies[rt.rests_copy_count].src = rt.rests;
			rt.rests_copies[rt.rests_copy_count].offset = start;
			rt.rests_copies[rt.rests_copy_count].size = end - start;
			rt.rests_copy_count++;
		}
		else
			rt_garbage_add(&rt.rests, VK_NULL_HANDLE);
	}
	rt.rests = grown;
	return 1;
}

/* a half float of a value of -1 to 1 (a unit vector's component), the
nearest; 0 below the halves' least normal value */
uint32_t rt_half(float value)
{
	uint32_t bits, sign, exponent, mantissa;

	memcpy(&bits, &value, 4);
	sign = (bits >> 16) & 0x8000u;
	exponent = (bits >> 23) & 0xFFu;
	if (!(fabsf(value) >= 6.103515625e-5f))
		return sign;
	if (fabsf(value) > 65504.0f)
		return sign | 0x7BFFu;
	mantissa = bits & 0x7FFFFFu;
	/* (rounded to the nearest of 10 bits: a carry into the exponent is
	the next power of two, as it should be) */
	return sign + ((((exponent - 112u) << 10) | (mantissa >> 13)) + ((mantissa >> 12) & 1u));
}

/* a vertex's packed direction (xgpu_stream.h's struct xgpu_world_rt_vertex:
octahedral, two snorm16, x first), unit (lt/lt2_common.glsl's lt2_unfold) */
static void rt_unfold(uint32_t packed, float out[3])
{
	float e[2], z, t, length;
	int k;

	for (k = 0; k < 2; k++)
	{
		int16_t value = (int16_t)(packed >> (16 * k));

		e[k] = (float)value / 32767.0f;
		e[k] = e[k] < -1.0f ? -1.0f : e[k] > 1.0f ? 1.0f : e[k];
	}
	z = 1.0f - fabsf(e[0]) - fabsf(e[1]);
	t = z < 0.0f ? -z : 0.0f;
	out[0] = e[0] + (e[0] >= 0.0f ? -t : t);
	out[1] = e[1] + (e[1] >= 0.0f ? -t : t);
	out[2] = z;
	length = sqrtf(out[0] * out[0] + out[1] * out[1] + out[2] * out[2]);
	for (k = 0; k < 3; k++)
		out[k] = length > 0.0f ? out[k] / length : (k == 2 ? 1.0f : 0.0f);
}

/* a skinned mesh's rest vertices (position, nodes, weight, normal and
tangent: xgpu_spirv.h's XGPU_SPIRV_RT_SKIN_REST_WORDS) into the rest buffer,
its corners into a buffer of their own, its nodes' default inverses kept
(FALSE: no room) */
int rt_skinned_mesh_keep(struct rt_mesh *mesh, const float *positions, const uint32_t *indices,
	const uint32_t *skin, const struct xgpu_world_rt_vertex *attributes,
	const float *fp32_normals, const float *fp32_tangents, const float *inverses, uint32_t node_count)
{
	uint32_t index, done = 0;

	mesh->inverses = malloc((size_t)node_count * 48u);
	if (!mesh->inverses || !rt_rests_room(mesh->vertex_count * XGPU_SPIRV_RT_SKIN_REST_WORDS) ||
		!rt_buffer_make((VkDeviceSize)mesh->count * 12u, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR,
			RT_HOST_NEAR, &mesh->corners))
	{
		host_logf(HOST_LOG_WARN, "vulkan: the ray-traced scene's skinned meshes have no room: one left out");
		free(mesh->inverses);
		mesh->inverses = NULL;
		return 0;
	}
	memcpy(mesh->inverses, inverses, (size_t)node_count * 48u);
	mesh->node_count = node_count;
	mesh->inv_bind_at = RT_NO_OUT;
	/* (upload inverse-bind matrices ONCE into persistent GPU SSBO for rt_bone_interp.comp) */
	if (!rt.inv_binds.buffer)
	{
		(void)rt_buffer_make((VkDeviceSize)RT_INV_BIND_WORDS * 4u, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
			RT_HOST_NEAR, &rt.inv_binds);
	}
	if (rt.inv_binds.buffer && rt.inv_binds.mapped && rt.inv_binds_used + node_count * 12u <= RT_INV_BIND_WORDS)
	{
		mesh->inv_bind_at = rt.inv_binds_used;
		memcpy((uint32_t *)rt.inv_binds.mapped + mesh->inv_bind_at, inverses, (size_t)node_count * 48u);
		rt.inv_binds_used += node_count * 12u;
	}
	memcpy(mesh->corners.mapped, indices, (size_t)mesh->count * 12u);
	/* (pack into a small cached stack batch and stream sequentially into
	write-combined rest memory) */
	while (done < mesh->vertex_count)
	{
		uint32_t batch[64u * XGPU_SPIRV_RT_SKIN_REST_WORDS];
		uint32_t chunk = mesh->vertex_count - done;

		if (chunk > 64u)
			chunk = 64u;
		for (index = 0; index < chunk; index++)
		{
			uint32_t v = done + index;
			uint32_t *rest = &batch[index * XGPU_SPIRV_RT_SKIN_REST_WORDS];
			float axes[6];

			memcpy(rest, &positions[v * 3u], 12);
			rest[3] = skin[v * 2u];
			rest[4] = skin[v * 2u + 1u];
			/* (its normal and tangent as halves, nx ny, nz tx, ty tz: what the
			skinning turns, lt/hit_skinned.glsl's reading; direct from FP32 when
			supplied by rt_mesh_refine, else unfolded from oct16 attributes) */
			if (fp32_normals && fp32_tangents)
			{
				memcpy(axes, &fp32_normals[v * 3u], 12);
				memcpy(axes + 3, &fp32_tangents[v * 3u], 12);
			}
			else
			{
				rt_unfold(attributes[v].normal, axes);
				rt_unfold(attributes[v].tangent, axes + 3);
			}
			rest[5] = rt_half(axes[0]) | rt_half(axes[1]) << 16;
			rest[6] = rt_half(axes[2]) | rt_half(axes[3]) << 16;
			rest[7] = rt_half(axes[4]) | rt_half(axes[5]) << 16;
		}
		memcpy((uint32_t *)rt.rests.mapped + rt.rests_used + (size_t)done * XGPU_SPIRV_RT_SKIN_REST_WORDS, batch,
			(size_t)chunk * XGPU_SPIRV_RT_SKIN_REST_WORDS * 4u);
		done += chunk;
	}
	mesh->rest_at = rt.rests_used;
	rt.rests_used += mesh->vertex_count * XGPU_SPIRV_RT_SKIN_REST_WORDS;
	mesh->skinned = 1;
	mesh->built = 1;
	return 1;
}

/* Exact host-side keyframe TRS cache indexed in lockstep with rt.skinned[].
 * Avoids reading WC rt.keyframes.mapped and lets xgpu_vulkan_rt_keyframes()
 * skip slot churn, WC writes, kf_generation bumps, skinning, and BLAS updates
 * whenever uploaded TRS bytes are 100% bit-identical (parked vehicles, idle
 * bipeds, flags, substep-snapped stationary vehicles). */
struct rt_kf_cache
{
	uint32_t owner;
	uint32_t mesh;
	uint32_t node_count;
	uint8_t valid;
	uint8_t prev_eq_curr;
	uint8_t last_skinned_still;
	uint8_t pad;
	float last_skinned_pos_offset[3];
	struct xgpu_world_rt_trs prev[XGPU_WORLD_RT_POSE_NODES];
	struct xgpu_world_rt_trs curr[XGPU_WORLD_RT_POSE_NODES];
};

static struct rt_kf_cache *rt_kf_cache[RT_SKINNED];

void rt_skin_cache_clear(void)
{
	uint32_t i;

	for (i = 0; i < RT_SKINNED; i++)
	{
		free(rt_kf_cache[i]);
		rt_kf_cache[i] = NULL;
	}
}

static struct rt_skinned *rt_skinned_of_indexed(uint32_t key, uint32_t mesh_id, uint32_t *out_index);
static int rt_inverse(const float in[3][4], float out[3][4]);

/* the poses that changed (each its object's frames kept, to be skinned at
the next build: rt_skin) */
void xgpu_vulkan_rt_poses(const struct xgpu_world_rt_pose *poses, uint32_t count)
{
	uint32_t pose_index, component;

	if (!rt.ready || !poses)
		return;
	rt_mesh_refine_apply_pending();
	if (count > XGPU_WORLD_RT_POSES)
		count = XGPU_WORLD_RT_POSES;
	for (pose_index = 0; pose_index < count; pose_index++)
	{
		const struct xgpu_world_rt_pose *pose = &poses[pose_index];
		const struct rt_mesh *mesh = pose->mesh < XGPU_STREAM_WORLD_AO_MESHES ? rt.meshes[pose->mesh] : NULL;
		const float *values = &pose->transforms[0][0][0];
		struct rt_skinned *object;
		uint32_t obj_index = RT_SKINNED;
		size_t pose_bytes;
		int pose_unchanged = 0;

		if (!mesh || !mesh->skinned || !pose->key || !pose->node_count || pose->node_count > XGPU_WORLD_RT_POSE_NODES ||
			pose->node_count > mesh->node_count || pose->owner >= XGPU_WORLD_AO_INSTANCE_OWNERS)
			continue;
		for (component = 0; component < pose->node_count * 12u; component++)
		{
			if (!isfinite(values[component]) || fabsf(values[component]) > 1.0e6f)
				break;
		}
		if (component < pose->node_count * 12u)
			continue;
		object = rt_skinned_of_indexed(pose->key, pose->mesh, &obj_index);
		if (!object)
			continue;
		pose_bytes = (size_t)pose->node_count * 48u;
		if (!object->gpu_interp && (object->built || object->camo_only) &&
			object->out_at != RT_NO_OUT &&
			object->out_buf_version[0] != 0 && object->out_buf_version[1] != 0 &&
			object->frame_count == pose->node_count && object->node_count == pose->node_count &&
			!object->due && !object->blas_due && !object->needs_rebuild)
		{
			if (memcmp(object->frames, pose->transforms, pose_bytes) == 0)
			{
				pose_unchanged = 1;
			}
			else if (pose->node_count == 1u && mesh->inverses)
			{
				float inv_check[3][4];

				if (rt_inverse(pose->transforms[0], inv_check) &&
					memcmp(object->last[0], mesh->inverses[0], 48u) == 0)
					pose_unchanged = 1;
			}
		}
		if (!pose_unchanged || pose->node_count == 1u)
			memcpy(object->frames, pose->transforms, pose_bytes);
		memcpy(object->root_transform, pose->transforms[0], sizeof(object->root_transform));
		if (!object->root_valid)
		{
			memcpy(object->prev_root_transform, object->root_transform, sizeof(object->prev_root_transform));
			memcpy(object->committed_root_transform, object->root_transform, sizeof(object->committed_root_transform));
			object->root_valid = 1;
			object->prev_root_valid = 1;
		}
		object->frame_count = pose->node_count;
		if (object->gpu_interp)
		{
			object->gpu_interp = 0;
			if (obj_index < RT_SKINNED && rt_kf_cache[obj_index])
				rt_kf_cache[obj_index]->valid = 0;
		}
		if (!pose_unchanged)
		{
			object->due = 1;
			rt.skin_due = 1;
			rt.skin_built_serial = 0;
		}
	}
}

/* Blend a single TRS pair + pos_offset into a row-major 3x4 affine transform
(identical to rt_bone_interp.comp lane 0, used to keep object->root_transform
current on the host for frustum checks and Stage 3 getters without GPU readback). */
static void rt_trs_to_mat3x4(const struct xgpu_world_rt_trs *a, const struct xgpu_world_rt_trs *b,
	float t, uint32_t flags, const float pos_offset[3], float out[3][4])
{
	float q[4], pos[3], sc;
	float ii, jj, kk, ij, ik, jk, wi, wj, wk;

	if ((flags & (XGPU_WORLD_RT_KEYFRAME_SNAP | XGPU_WORLD_RT_KEYFRAME_STILL)) != 0u)
	{
		memcpy(q, b->q, sizeof(q));
		pos[0] = b->pos[0] + pos_offset[0];
		pos[1] = b->pos[1] + pos_offset[1];
		pos[2] = b->pos[2] + pos_offset[2];
		sc = b->scale;
	}
	else
	{
		float qb[4], dot, len;
		int k;

		dot = a->q[0] * b->q[0] + a->q[1] * b->q[1] + a->q[2] * b->q[2] + a->q[3] * b->q[3];
		for (k = 0; k < 4; k++)
		{
			qb[k] = dot < 0.0f ? -b->q[k] : b->q[k];
			q[k] = a->q[k] + (qb[k] - a->q[k]) * t;
		}
		len = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
		if (len > 1.0e-6f)
		{
			for (k = 0; k < 4; k++)
				q[k] /= len;
		}
		else
		{
			memcpy(q, b->q, sizeof(q));
		}
		for (k = 0; k < 3; k++)
			pos[k] = a->pos[k] + (b->pos[k] - a->pos[k]) * t + pos_offset[k];
		sc = a->scale + (b->scale - a->scale) * t;
	}
	ii = q[0] * q[0];
	jj = q[1] * q[1];
	kk = q[2] * q[2];
	ij = q[0] * q[1];
	ik = q[0] * q[2];
	jk = q[1] * q[2];
	wi = q[3] * q[0];
	wj = q[3] * q[1];
	wk = q[3] * q[2];
	out[0][0] = sc * (1.0f - 2.0f * (jj + kk));
	out[0][1] = sc * (2.0f * (ij - wk));
	out[0][2] = sc * (2.0f * (ik + wj));
	out[0][3] = pos[0];
	out[1][0] = sc * (2.0f * (ij + wk));
	out[1][1] = sc * (1.0f - 2.0f * (ii + kk));
	out[1][2] = sc * (2.0f * (jk - wi));
	out[1][3] = pos[1];
	out[2][0] = sc * (2.0f * (ik - wj));
	out[2][1] = sc * (2.0f * (jk + wi));
	out[2][2] = sc * (1.0f - 2.0f * (ii + jj));
	out[2][3] = pos[2];
}

static void rt_kf_slot_free_push(uint32_t slot, uint64_t used_serial)
{
	if (slot == RT_NO_OUT || rt.kf_free_count >= RT_KF_SLOTS)
		return;
	rt.kf_free[rt.kf_free_count].slot = slot;
	rt.kf_free[rt.kf_free_count].serial = used_serial;
	rt.kf_free_count++;
}

/* Hazard-free keyframe SSBO slot acquisition: never overwrites a slot that an
in-flight GPU submission is still reading. */
static uint32_t rt_kf_slot_acquire(struct rt_skinned *object, uint64_t done)
{
	uint32_t i, best;

	if (!rt.keyframes.buffer)
	{
		if (!rt_buffer_make((VkDeviceSize)RT_KF_SLOTS * RT_KF_SLOT_WORDS * 4u,
			VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, RT_HOST_NEAR, &rt.keyframes))
			return RT_NO_OUT;
	}
	/* Reuse the object's own slot in-place if the GPU is already done with it. */
	if (object->kf_slot != RT_NO_OUT && object->kf_used_serial <= done)
		return object->kf_slot;
	/* Otherwise defer-release the old slot and find a completed free slot. */
	if (object->kf_slot != RT_NO_OUT)
	{
		rt_kf_slot_free_push(object->kf_slot, object->kf_used_serial);
		object->kf_slot = RT_NO_OUT;
	}
	for (i = 0; i < rt.kf_free_count; i++)
	{
		if (rt.kf_free[i].serial <= done)
		{
			uint32_t slot = rt.kf_free[i].slot;

			rt.kf_free[i] = rt.kf_free[--rt.kf_free_count];
			object->kf_slot = slot;
			object->kf_used_serial = 0;
			return slot;
		}
	}
	if (rt.kf_slots_used < RT_KF_SLOTS)
	{
		uint32_t slot = rt.kf_slots_used++;

		object->kf_slot = slot;
		object->kf_used_serial = 0;
		return slot;
	}
	if (rt.kf_free_count > 0)
	{
		best = 0;
		for (i = 1; i < rt.kf_free_count; i++)
		{
			if (rt.kf_free[i].serial < rt.kf_free[best].serial)
				best = i;
		}
		xgpu_vulkan_wait(rt.kf_free[best].serial);
		object->kf_slot = rt.kf_free[best].slot;
		object->kf_used_serial = 0;
		rt.kf_free[best] = rt.kf_free[--rt.kf_free_count];
		return object->kf_slot;
	}
	return RT_NO_OUT;
}

void xgpu_vulkan_rt_keyframes(const struct xgpu_world_rt_keyframe_header *headers, uint32_t count,
	const struct xgpu_world_rt_trs *trs, uint32_t trs_count)
{
	uint64_t done;
	uint32_t i, node, c;

	if (!rt.ready || !headers || !count)
		return;
	done = xgpu_vulkan_completed();
	if (count > XGPU_WORLD_RT_POSES)
		count = XGPU_WORLD_RT_POSES;
	for (i = 0; i < count; i++)
	{
		const struct xgpu_world_rt_keyframe_header *hdr = &headers[i];
		const struct rt_mesh *mesh = hdr->mesh < XGPU_STREAM_WORLD_AO_MESHES ? rt.meshes[hdr->mesh] : NULL;
		struct rt_skinned *object;
		struct rt_kf_cache *cache = NULL;
		uint32_t obj_index = RT_SKINNED;
		uint32_t incoming_flags;
		int was_gpu_interp, now_still, pose_unchanged;

		if (!mesh || !mesh->skinned || !hdr->key || !hdr->node_count ||
			hdr->node_count > XGPU_WORLD_RT_POSE_NODES || hdr->node_count > mesh->node_count ||
			hdr->owner >= XGPU_WORLD_AO_INSTANCE_OWNERS ||
			!isfinite(hdr->t_frac) || !isfinite(hdr->pos_offset[0]) ||
			!isfinite(hdr->pos_offset[1]) || !isfinite(hdr->pos_offset[2]))
			continue;
		object = rt_skinned_of_indexed(hdr->key, hdr->mesh, &obj_index);
		if (!object)
			continue;
		if (obj_index < RT_SKINNED)
		{
			cache = rt_kf_cache[obj_index];
			if (!cache)
			{
				cache = calloc(1, sizeof(*cache));
				rt_kf_cache[obj_index] = cache;
			}
			if (cache && (cache->owner != object->owner || cache->mesh != object->mesh))
			{
				memset(cache, 0, sizeof(*cache));
				cache->owner = object->owner;
				cache->mesh = object->mesh;
			}
		}
		incoming_flags = hdr->flags & ~XGPU_WORLD_RT_KEYFRAME_UPLOAD;
		if (hdr->flags & XGPU_WORLD_RT_KEYFRAME_UPLOAD)
		{
			const struct xgpu_world_rt_trs *prev_src, *curr_src;
			size_t trs_bytes = (size_t)hdr->node_count * sizeof(*prev_src);
			uint32_t slot;
			float *dst;
			int bad = 0, same_prev_curr, upload_same;

			if (!trs || (uint64_t)hdr->trs_offset + (uint64_t)hdr->node_count * 2u > trs_count)
				continue;
			prev_src = trs + hdr->trs_offset;
			curr_src = prev_src + hdr->node_count;
			for (node = 0; node < hdr->node_count && !bad; node++)
			{
				const float *pf = &prev_src[node].q[0];
				const float *cf = &curr_src[node].q[0];

				for (c = 0; c < 8u; c++)
				{
					if (!isfinite(pf[c]) || fabsf(pf[c]) > 1.0e6f ||
						!isfinite(cf[c]) || fabsf(cf[c]) > 1.0e6f)
					{
						bad = 1;
						break;
					}
				}
			}
			if (bad)
				continue;
			same_prev_curr = memcmp(prev_src, curr_src, trs_bytes) == 0;
			if (same_prev_curr)
				incoming_flags |= XGPU_WORLD_RT_KEYFRAME_STILL;
			upload_same = object->kf_slot != RT_NO_OUT && cache && cache->valid &&
				cache->node_count == hdr->node_count &&
				memcmp(cache->curr, curr_src, trs_bytes) == 0 &&
				(same_prev_curr ? (cache->prev_eq_curr != 0) :
					(memcmp(cache->prev, prev_src, trs_bytes) == 0));
			if (!upload_same)
			{
				slot = rt_kf_slot_acquire(object, done);
				if (slot == RT_NO_OUT || !rt.keyframes.mapped)
					continue;
				dst = (float *)rt.keyframes.mapped + (size_t)slot * RT_KF_SLOT_WORDS;
				memcpy(dst, prev_src, trs_bytes);
				memcpy(dst + XGPU_WORLD_RT_POSE_NODES * 8u, curr_src, trs_bytes);
				object->root_prev_trs = prev_src[0];
				object->root_curr_trs = curr_src[0];
				object->kf_generation++;
				if (cache)
				{
					cache->valid = 1;
					cache->node_count = hdr->node_count;
					cache->prev_eq_curr = (uint8_t)same_prev_curr;
					memcpy(cache->curr, curr_src, trs_bytes);
					memcpy(cache->prev, prev_src, trs_bytes);
				}
			}
		}
		if (object->kf_slot == RT_NO_OUT)
			continue;
		if (cache && cache->valid && cache->prev_eq_curr)
			incoming_flags |= XGPU_WORLD_RT_KEYFRAME_STILL;
		was_gpu_interp = object->gpu_interp;
		object->frame_count = hdr->node_count;
		object->kf_t_frac = hdr->t_frac;
		object->kf_flags = incoming_flags;
		object->kf_pos_offset[0] = hdr->pos_offset[0];
		object->kf_pos_offset[1] = hdr->pos_offset[1];
		object->kf_pos_offset[2] = hdr->pos_offset[2];
		rt_trs_to_mat3x4(&object->root_prev_trs, &object->root_curr_trs,
			object->kf_t_frac, object->kf_flags, object->kf_pos_offset, object->root_transform);
		if (!object->root_valid)
		{
			memcpy(object->prev_root_transform, object->root_transform, sizeof(object->prev_root_transform));
			memcpy(object->committed_root_transform, object->root_transform, sizeof(object->committed_root_transform));
			object->root_valid = 1;
			object->prev_root_valid = 1;
		}
		object->gpu_interp = 1;
		now_still = (incoming_flags & (XGPU_WORLD_RT_KEYFRAME_SNAP | XGPU_WORLD_RT_KEYFRAME_STILL)) != 0u;
		pose_unchanged = was_gpu_interp && (object->built || object->camo_only) &&
			object->out_at != RT_NO_OUT &&
			object->out_buf_version[0] != 0 && object->out_buf_version[1] != 0 &&
			object->node_count == hdr->node_count &&
			object->kf_generation == object->last_kf_generation &&
			!object->due && !object->blas_due && !object->needs_rebuild &&
			cache && cache->valid &&
			((now_still && cache->last_skinned_still) ||
				(!now_still && !cache->last_skinned_still &&
					object->kf_flags == object->last_kf_flags &&
					memcmp(&object->kf_t_frac, &object->last_kf_t_frac, 4u) == 0)) &&
			memcmp(object->kf_pos_offset, cache->last_skinned_pos_offset, 12u) == 0;
		if (!pose_unchanged)
		{
			object->due = 1;
			rt.skin_due = 1;
			rt.skin_built_serial = 0;
		}
	}
}

/* (the backend's copy of world_rt.c's world_rt_inverse and _compose, the
same arithmetic: a row-major 3x4 affine transform's inverse, FALSE where it
has none; two composed, b first) */
static int rt_inverse(const float in[3][4], float out[3][4])
{
	float determinant = in[0][0] * (in[1][1] * in[2][2] - in[1][2] * in[2][1]) -
		in[0][1] * (in[1][0] * in[2][2] - in[1][2] * in[2][0]) + in[0][2] * (in[1][0] * in[2][1] - in[1][1] * in[2][0]);
	float scale;
	int row, column;

	if (!(fabsf(determinant) > 1.0e-12f))
		return 0;
	scale = 1.0f / determinant;
	out[0][0] = (in[1][1] * in[2][2] - in[1][2] * in[2][1]) * scale;
	out[0][1] = (in[0][2] * in[2][1] - in[0][1] * in[2][2]) * scale;
	out[0][2] = (in[0][1] * in[1][2] - in[0][2] * in[1][1]) * scale;
	out[1][0] = (in[1][2] * in[2][0] - in[1][0] * in[2][2]) * scale;
	out[1][1] = (in[0][0] * in[2][2] - in[0][2] * in[2][0]) * scale;
	out[1][2] = (in[0][2] * in[1][0] - in[0][0] * in[1][2]) * scale;
	out[2][0] = (in[1][0] * in[2][1] - in[1][1] * in[2][0]) * scale;
	out[2][1] = (in[0][1] * in[2][0] - in[0][0] * in[2][1]) * scale;
	out[2][2] = (in[0][0] * in[1][1] - in[0][1] * in[1][0]) * scale;
	for (row = 0; row < 3; row++)
	{
		out[row][3] = 0.0f;
		for (column = 0; column < 3; column++)
			out[row][3] -= out[row][column] * in[column][3];
	}
	return 1;
}

static void rt_compose(const float a[3][4], const float b[3][4], float out[3][4])
{
	float result[3][4];
	int row, column;

	for (row = 0; row < 3; row++)
	{
		for (column = 0; column < 4; column++)
		{
			result[row][column] = a[row][0] * b[0][column] + a[row][1] * b[1][column] + a[row][2] * b[2][column] +
				(column == 3 ? a[row][3] : 0.0f);
		}
	}
	memcpy(out, result, sizeof(result));
}

/* a skinned object's skinning transforms from its frames: each node's
frame after its default inverse (the model's space into the world, as the
game's skinned vertex programs take its node matrices), into its first
node's space (the instance's) */
static void rt_skinning(const struct rt_mesh *mesh, const struct rt_skinned *object, float transforms[][3][4])
{
	float inverse[3][4], node[3][4];
	uint32_t index;

	if (!object->frame_count)
		return;
	if (!rt_inverse(object->frames[0], inverse))
	{
		memset(transforms, 0, (size_t)object->frame_count * 48u);
		return;
	}
	/* Node 0: inv(frames[0]) * frames[0] * inv_bind[0] == inv_bind[0] identically
	 * (avoids camera/root FP round-off noise on node 0 and 1-bone skinned meshes). */
	memcpy(transforms[0], mesh->inverses[0], 48u);
	for (index = 1; index < object->frame_count; index++)
	{
		rt_compose(object->frames[index], mesh->inverses[index], node);
		rt_compose(inverse, node, transforms[index]);
	}
}

/* Cached VkBuffer bindings for skin_sets[] and interp_sets[] (skips redundant
 * per-frame vkUpdateDescriptorSets when buffer handles are unchanged). */
static VkBuffer rt_skin_bound[RT_SKIN_FRAMES][3];
static VkBuffer rt_interp_bound[RT_SKIN_FRAMES][5];
static VkDevice rt_skin_bound_device;
static VkDevice rt_interp_bound_device;

/* the skinning's pipeline, set layout, pool and sets (FALSE: none: no
skinned object is traced) */
int rt_skin_pipeline_make(void)
{
	uint32_t *words = NULL, word_count = 0;
	VkShaderModuleCreateInfo shader;
	VkShaderModule shader_module = VK_NULL_HANDLE;
	VkDescriptorSetLayoutBinding bindings[3];
	VkDescriptorSetLayoutCreateInfo layout;
	VkPipelineLayoutCreateInfo pipeline_layout;
	VkComputePipelineCreateInfo pipeline;
	VkDescriptorPoolSize size;
	VkDescriptorPoolCreateInfo pool;
	VkDescriptorSetLayout layouts[RT_SKIN_FRAMES];
	VkDescriptorSetAllocateInfo allocate;
	uint32_t which;
	int made = 0;

	if (rt.skin_pipeline)
		return 1;
	if (rt.skin_failed || !rt.create_module || !rt.destroy_module || !rt.create_pipeline_layout || !rt.create_compute ||
		!rt.bind_pipeline || !rt.bind_sets || !rt.dispatch || !xgpu_vulkan_rt_skin_shader(&words, &word_count))
	{
		rt.skin_failed = 1;
		return 0;
	}
	memset(&shader, 0, sizeof(shader));
	shader.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	shader.codeSize = word_count * 4u;
	shader.pCode = words;
	if (rt.create_module(rt.device, &shader, NULL, &shader_module) != VK_SUCCESS)
		goto done;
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
	if (rt.create_layout(rt.device, &layout, NULL, &rt.skin_layout) != VK_SUCCESS)
		goto done;
	memset(&pipeline_layout, 0, sizeof(pipeline_layout));
	pipeline_layout.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	pipeline_layout.setLayoutCount = 1;
	pipeline_layout.pSetLayouts = &rt.skin_layout;
	if (rt.create_pipeline_layout(rt.device, &pipeline_layout, NULL, &rt.skin_pipeline_layout) != VK_SUCCESS)
		goto done;
	memset(&pipeline, 0, sizeof(pipeline));
	pipeline.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
	pipeline.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	pipeline.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	pipeline.stage.module = shader_module;
	pipeline.stage.pName = "main";
	pipeline.layout = rt.skin_pipeline_layout;
	if (rt.create_compute(rt.device, xgpu_vulkan_pipeline_cache(), 1, &pipeline, NULL, &rt.skin_pipeline) != VK_SUCCESS)
	{
		rt.skin_pipeline = VK_NULL_HANDLE;
		goto done;
	}
	xgpu_vulkan_pipeline_cache_grew(1);
	size.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	size.descriptorCount = RT_SKIN_FRAMES * 3u;
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool.maxSets = RT_SKIN_FRAMES;
	pool.poolSizeCount = 1;
	pool.pPoolSizes = &size;
	if (rt.create_pool(rt.device, &pool, NULL, &rt.skin_pool) != VK_SUCCESS)
		goto done;
	for (which = 0; which < RT_SKIN_FRAMES; which++)
		layouts[which] = rt.skin_layout;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocate.descriptorPool = rt.skin_pool;
	allocate.descriptorSetCount = RT_SKIN_FRAMES;
	allocate.pSetLayouts = layouts;
	made = rt.allocate_sets(rt.device, &allocate, rt.skin_sets) == VK_SUCCESS;
	if (made)
	{
		memset(rt_skin_bound, 0, sizeof(rt_skin_bound));
		rt_skin_bound_device = rt.device;
	}
done:
	if (shader_module)
		rt.destroy_module(rt.device, shader_module, NULL);
	free(words);
	if (!made)
	{
		rt.skin_failed = 1;
		host_logf(HOST_LOG_WARN, "vulkan: the ray-traced scene's skinning cannot be made: skinned objects left out");
		if (rt.skin_pipeline)
			rt.destroy_pipeline(rt.device, rt.skin_pipeline, NULL);
		rt.skin_pipeline = VK_NULL_HANDLE;
	}
	return made;
}

/* GPU bone interpolation compute pipeline (lt/rt_bone_interp.comp):
5 storage buffers (jobs, inv_binds, keyframes, skin_frame, root_transforms). */
int rt_bone_interp_pipeline_make(void)
{
	VkShaderModule module;
	VkDescriptorSetLayoutBinding bindings[5];
	VkDescriptorSetLayoutCreateInfo layout;
	VkPipelineLayoutCreateInfo pipeline_layout;
	VkComputePipelineCreateInfo pipeline;
	VkDescriptorPoolSize size;
	VkDescriptorPoolCreateInfo pool;
	VkDescriptorSetLayout layouts[RT_SKIN_FRAMES];
	VkDescriptorSetAllocateInfo allocate;
	uint32_t which;
	int made = 0;

	if (rt.interp_pipeline)
		return 1;
	if (rt.interp_failed || !rt.create_layout || !rt.create_pipeline_layout || !rt.create_compute ||
		!rt.create_pool || !rt.allocate_sets || !rt.bind_pipeline || !rt.bind_sets || !rt.dispatch ||
		!(module = xgpu_vulkan_lt_kernel("rt_bone_interp.comp")))
	{
		rt.interp_failed = 1;
		return 0;
	}
	memset(bindings, 0, sizeof(bindings));
	for (which = 0; which < 5u; which++)
	{
		bindings[which].binding = which;
		bindings[which].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		bindings[which].descriptorCount = 1;
		bindings[which].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	}
	memset(&layout, 0, sizeof(layout));
	layout.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	layout.bindingCount = 5;
	layout.pBindings = bindings;
	if (rt.create_layout(rt.device, &layout, NULL, &rt.interp_layout) != VK_SUCCESS)
		goto done;
	memset(&pipeline_layout, 0, sizeof(pipeline_layout));
	pipeline_layout.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	pipeline_layout.setLayoutCount = 1;
	pipeline_layout.pSetLayouts = &rt.interp_layout;
	if (rt.create_pipeline_layout(rt.device, &pipeline_layout, NULL, &rt.interp_pipeline_layout) != VK_SUCCESS)
		goto done;
	memset(&pipeline, 0, sizeof(pipeline));
	pipeline.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
	pipeline.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	pipeline.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	pipeline.stage.module = module;
	pipeline.stage.pName = "main";
	pipeline.layout = rt.interp_pipeline_layout;
	if (rt.create_compute(rt.device, xgpu_vulkan_pipeline_cache(), 1, &pipeline, NULL, &rt.interp_pipeline) != VK_SUCCESS)
	{
		rt.interp_pipeline = VK_NULL_HANDLE;
		goto done;
	}
	xgpu_vulkan_pipeline_cache_grew(1);
	size.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	size.descriptorCount = RT_SKIN_FRAMES * 5u;
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool.maxSets = RT_SKIN_FRAMES;
	pool.poolSizeCount = 1;
	pool.pPoolSizes = &size;
	if (rt.create_pool(rt.device, &pool, NULL, &rt.interp_pool) != VK_SUCCESS)
		goto done;
	for (which = 0; which < RT_SKIN_FRAMES; which++)
		layouts[which] = rt.interp_layout;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocate.descriptorPool = rt.interp_pool;
	allocate.descriptorSetCount = RT_SKIN_FRAMES;
	allocate.pSetLayouts = layouts;
	made = rt.allocate_sets(rt.device, &allocate, rt.interp_sets) == VK_SUCCESS;
	if (made)
	{
		memset(rt_interp_bound, 0, sizeof(rt_interp_bound));
		rt_interp_bound_device = rt.device;
	}
done:
	if (!made)
	{
		rt.interp_failed = 1;
		host_logf(HOST_LOG_WARN, "vulkan: GPU bone interpolation pipeline unavailable: falling back to CPU pose blending");
		if (rt.interp_pipeline)
			rt.destroy_pipeline(rt.device, rt.interp_pipeline, NULL);
		rt.interp_pipeline = VK_NULL_HANDLE;
	}
	return made;
}

static uint32_t rt_skinned_hash_slot(uint32_t key)
{
	uint32_t h = key * 0x9e3779b1u;

	h ^= h >> 16;
	return h & (RT_SKINNED_HASH - 1u);
}

static void rt_skinned_hash_insert(uint32_t key, uint32_t index)
{
	uint32_t mask = RT_SKINNED_HASH - 1u;
	uint32_t slot = rt_skinned_hash_slot(key);

	while (rt.skinned_hash[slot])
		slot = (slot + 1u) & mask;
	rt.skinned_hash[slot] = (uint16_t)(index + 1u);
}

static void rt_skinned_hash_update(uint32_t key, uint32_t old_index, uint32_t new_index)
{
	uint32_t mask = RT_SKINNED_HASH - 1u;
	uint32_t slot = rt_skinned_hash_slot(key);

	while (rt.skinned_hash[slot])
	{
		if (rt.skinned_hash[slot] == (uint16_t)(old_index + 1u))
		{
			rt.skinned_hash[slot] = (uint16_t)(new_index + 1u);
			return;
		}
		slot = (slot + 1u) & mask;
	}
}

static void rt_skinned_hash_remove(uint32_t key)
{
	uint32_t mask = RT_SKINNED_HASH - 1u;
	uint32_t slot = rt_skinned_hash_slot(key), cur, home;

	while (rt.skinned_hash[slot])
	{
		if (rt.skinned[rt.skinned_hash[slot] - 1u]->owner == key)
			break;
		slot = (slot + 1u) & mask;
	}
	if (!rt.skinned_hash[slot])
		return;
	cur = slot;
	for (;;)
	{
		cur = (cur + 1u) & mask;
		if (!rt.skinned_hash[cur])
			break;
		home = rt_skinned_hash_slot(rt.skinned[rt.skinned_hash[cur] - 1u]->owner);
		if (((cur - home) & mask) >= ((cur - slot) & mask))
		{
			rt.skinned_hash[slot] = rt.skinned_hash[cur];
			slot = cur;
		}
	}
	rt.skinned_hash[slot] = 0u;
}

/* a skinned object let go of (its structure once the GPU is past the work
recorded so far, its output's slot taken again) */
void rt_skinned_release(uint32_t index)
{
	struct rt_skinned *object = rt.skinned[index];
	uint32_t last;

	/* (an instance naming its key names no structure now) */
	rt.instances_serial++;

	if (object->structure)
		rt_garbage_add_named(&object->own, object->structure);
	else if (object->own.buffer)
		rt_garbage_add(&object->own, VK_NULL_HANDLE);
	rt_live_bytes(0, object->bytes);
	if (object->kf_slot != RT_NO_OUT)
		rt_kf_slot_free_push(object->kf_slot, object->kf_used_serial);
	if (object->out_at != RT_NO_OUT && rt.free_out_count < RT_SKINNED)
	{
		rt.free_outs[rt.free_out_count].at = object->out_at;
		rt.free_outs[rt.free_out_count].count = object->vertex_count;
		rt.free_out_count++;
	}
	rt_skinned_hash_remove(object->owner);
	free(object);
	free(rt_kf_cache[index]);
	rt_kf_cache[index] = NULL;
	last = --rt.skinned_count;
	if (index != last)
	{
		rt.skinned[index] = rt.skinned[last];
		rt_kf_cache[index] = rt_kf_cache[last];
		rt_kf_cache[last] = NULL;
		rt_skinned_hash_update(rt.skinned[index]->owner, last, index);
	}
}

/* the skinned object of a key (NULL none) */
struct rt_skinned *rt_skinned_find(uint32_t key)
{
	uint32_t mask = RT_SKINNED_HASH - 1u;
	uint32_t slot = rt_skinned_hash_slot(key);

	while (rt.skinned_hash[slot])
	{
		struct rt_skinned *object = rt.skinned[rt.skinned_hash[slot] - 1u];

		if (object->owner == key)
			return object;
		slot = (slot + 1u) & mask;
	}
	return NULL;
}

/* the skinned object of a key with a mesh (made: NULL none can be; its
output's slot taken as it is first skinned, rt_skinned_out) */
static struct rt_skinned *rt_skinned_of_indexed(uint32_t key, uint32_t mesh_id, uint32_t *out_index)
{
	struct rt_skinned *object;
	uint32_t mask = RT_SKINNED_HASH - 1u;
	uint32_t slot = rt_skinned_hash_slot(key);

	while (rt.skinned_hash[slot])
	{
		uint32_t index = rt.skinned_hash[slot] - 1u;

		if (rt.skinned[index]->owner == key)
		{
			if (rt.skinned[index]->mesh == mesh_id)
			{
				if (out_index)
					*out_index = index;
				return rt.skinned[index];
			}
			/* (another mesh's: an object of the key's index made again) */
			rt_skinned_release(index);
			break;
		}
		slot = (slot + 1u) & mask;
	}
	if (rt.skinned_count >= RT_SKINNED)
		return NULL;
	object = calloc(1, sizeof(*object));
	if (!object)
		return NULL;
	object->owner = key;
	object->mesh = mesh_id;
	object->out_at = RT_NO_OUT;
	object->kf_slot = RT_NO_OUT;
	object->in_frustum = 1;
	object->named = 1;
	rt.skinned[rt.skinned_count] = object;
	rt_kf_cache[rt.skinned_count] = NULL;
	rt_skinned_hash_insert(key, rt.skinned_count);
	if (out_index)
		*out_index = rt.skinned_count;
	rt.skinned_count++;
	return object;
}

/* a skinned object's output's slot: a freed one of its size, else the next
(FALSE: none yet; the output made larger at the next build's skinning,
when it is skinned) */
static int rt_skinned_out(struct rt_skinned *object, const struct rt_mesh *mesh)
{
	uint32_t slot;

	if (object->out_at != RT_NO_OUT)
		return 1;
	for (slot = 0; slot < rt.free_out_count && rt.free_outs[slot].count != mesh->vertex_count; slot++)
		;
	if (slot < rt.free_out_count)
	{
		object->out_at = rt.free_outs[slot].at;
		rt.free_outs[slot] = rt.free_outs[--rt.free_out_count];
	}
	else if ((uint64_t)rt.outs_used + (uint64_t)mesh->vertex_count * XGPU_SPIRV_RT_SKIN_OUT_WORDS <= rt.outs[0].size / 4u)
	{
		object->out_at = rt.outs_used;
		rt.outs_used += mesh->vertex_count * XGPU_SPIRV_RT_SKIN_OUT_WORDS;
	}
	else
	{
		if (rt.outs_used + mesh->vertex_count * XGPU_SPIRV_RT_SKIN_OUT_WORDS > rt.outs_wanted)
			rt.outs_wanted = rt.outs_used + mesh->vertex_count * XGPU_SPIRV_RT_SKIN_OUT_WORDS;
		return 0;
	}
	object->vertex_count = mesh->vertex_count;
	return 1;
}

/* a skinned object's structure's geometries and build (its own buffer made
the first time: building, else refitting unless full_rebuild requests a fresh
MODE_BUILD_KHR in place) */
VkBuildAccelerationStructureFlagsKHR rt_blas_data_access_flag(void)
{
#ifdef VK_KHR_ray_tracing_position_fetch
	static VkDevice cached_device;
	static VkBuildAccelerationStructureFlagsKHR cached_flag;

	if (cached_device != rt.device)
	{
		struct xgpu_vulkan_capabilities caps;

		xgpu_vulkan_capabilities(&caps);
		cached_flag = caps.ray_tracing_position_fetch ? VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_DATA_ACCESS_BIT_KHR : 0;
		cached_device = rt.device;
	}
	return cached_flag;
#else
	return 0;
#endif
}

static void rt_skinned_geometry(const struct rt_mesh *mesh, const struct rt_skinned *object, int full_rebuild,
	VkAccelerationStructureGeometryKHR geometries[2], VkAccelerationStructureBuildRangeInfoKHR ranges[2],
	VkAccelerationStructureBuildGeometryInfoKHR *info, uint32_t primitives[2])
{
	uint32_t index, count = mesh->opaque_count < mesh->count ? 2 : 1;
	int update = object->built && !full_rebuild;

	primitives[0] = mesh->opaque_count;
	primitives[1] = mesh->count - mesh->opaque_count;
	memset(geometries, 0, sizeof(*geometries) * 2);
	memset(ranges, 0, sizeof(*ranges) * 2);
	for (index = 0; index < count; index++)
	{
		geometries[index].sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
		geometries[index].geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
		geometries[index].geometry.triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
		geometries[index].geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
		geometries[index].geometry.triangles.vertexData.deviceAddress = rt.outs[rt.outs_parity].address + (VkDeviceSize)object->out_at * 4u;
		/* (each vertex's position first, its normal and tangent after it) */
		geometries[index].geometry.triangles.vertexStride = XGPU_SPIRV_RT_SKIN_OUT_WORDS * 4u;
		geometries[index].geometry.triangles.maxVertex = mesh->vertex_count - 1;
		geometries[index].geometry.triangles.indexType = VK_INDEX_TYPE_UINT32;
		geometries[index].geometry.triangles.indexData.deviceAddress = mesh->corners.address;
		/* Wave 69: Opaque Geometry 0 never invokes any-hit shaders; omitting NO_DUPLICATE_ANY_HIT
		 * unlocks BVH spatial splits on opaque BSP & models for faster ray traversal. */
		geometries[index].flags = index == 0 ? VK_GEOMETRY_OPAQUE_BIT_KHR :
			VK_GEOMETRY_NO_DUPLICATE_ANY_HIT_INVOCATION_BIT_KHR;
		/* (its alpha-tested triangles' micromap, once made) */
		if (index == 1 && mesh->omm == RT_OMM_MADE)
			geometries[index].geometry.triangles.pNext = &mesh->micromap_link;
		ranges[index].primitiveCount = primitives[index];
		ranges[index].primitiveOffset = index ? primitives[0] * 12u : 0;
	}
	memset(info, 0, sizeof(*info));
	info->sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
	info->type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
	/* Animated skinned character BLASes are small (~500-2500 tris) and refit frequently;
	 * PREFER_FAST_BUILD avoids heavy static-world SAH cost on every update/rebuild. */
	info->flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR |
		VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR | rt_blas_data_access_flag();
	info->mode = update ? VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR :
		VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
	info->srcAccelerationStructure = update ? object->structure : VK_NULL_HANDLE;
	info->dstAccelerationStructure = object->structure;
	info->geometryCount = count;
	info->pGeometries = geometries;
}

/* (the GPU time of the last frame's skinning, once written: averaged and
logged every RT_SKIN_LOGGED frames) */
static void rt_skin_time_read(void)
{
	uint64_t stamps[2];

	if (!rt.skin_timed || xgpu_vulkan_completed() < rt.skin_timed_serial ||
		rt.query_results(rt.device, rt.skin_times, 0, 2, sizeof(stamps), stamps, sizeof(stamps[0]), VK_QUERY_RESULT_64_BIT) !=
			VK_SUCCESS)
		return;
	rt.skin_timed = 0;
	rt.skin_ms += (double)(stamps[1] - stamps[0]) * (double)rt.timestamp_period * 1.0e-6;
	if (++rt.skin_samples >= RT_SKIN_LOGGED / 4u)
	{
		host_logf(HOST_LOG_INFO, "vulkan: the ray-traced scene's skinned objects: %.1f a frame, %.1f skinned and refit, "
			"%.3f ms of GPU time a frame they are (%u kept)", (double)rt.skin_objects / (double)rt.skin_counted,
			(double)rt.skin_refits / (double)rt.skin_counted, rt.skin_ms / (double)rt.skin_samples, rt.skinned_count);
		rt.skin_ms = 0.0;
		rt.skin_samples = rt.skin_objects = rt.skin_refits = rt.skin_counted = 0;
	}
}

/* the skinned objects whose poses changed skinned (those whose skinning
transforms changed) and their structures built or refit, in the early
commands, before the scene that names them; one that finds no room yet
skinned at the next build (rt.skin_due kept) */
static int rt_skinning_same(const float a[][3][4], const float b[][3][4], uint32_t count, float rot_eps, float pos_eps)
{
	uint32_t node;
	int row, col;

	if (memcmp(a, b, (size_t)count * 48u) == 0)
		return 1;
	for (node = 0; node < count; node++)
	{
		for (row = 0; row < 3; row++)
		{
			for (col = 0; col < 3; col++)
			{
				if (fabsf(a[node][row][col] - b[node][row][col]) > rot_eps)
					return 0;
			}
			if (fabsf(a[node][row][3] - b[node][row][3]) > pos_eps)
				return 0;
		}
	}
	return 1;
}

VkPipelineStageFlags rt_ser_stage_bit(void)
{
	static VkDevice cached_device;
	static VkPipelineStageFlags cached_stage;

	if (cached_device != rt.device)
	{
		struct xgpu_vulkan_capabilities caps;

		xgpu_vulkan_capabilities(&caps);
		cached_stage = caps.ray_tracing_ser ? VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR : 0u;
		cached_device = rt.device;
	}
	return cached_stage;
}

void rt_skin(VkCommandBuffer commands)
{
	VkAccelerationStructureBuildGeometryInfoKHR infos[XGPU_WORLD_RT_POSES];
	VkAccelerationStructureGeometryKHR geometries[XGPU_WORLD_RT_POSES][2];
	VkAccelerationStructureBuildRangeInfoKHR ranges[XGPU_WORLD_RT_POSES][2];
	const VkAccelerationStructureBuildRangeInfoKHR *range_pointers[XGPU_WORLD_RT_POSES];
	VkDeviceSize scratch_offsets[XGPU_WORLD_RT_POSES], scratch_bytes = 0;
	struct rt_skinned *job_objects[XGPU_WORLD_RT_POSES];
	int job_built[XGPU_WORLD_RT_POSES];
	uint32_t job_refits[XGPU_WORLD_RT_POSES];
	uint8_t job_needs_rebuild[XGPU_WORLD_RT_POSES];
	uint8_t job_first_frame[XGPU_WORLD_RT_POSES];
	VkBufferCopy sync_copies[RT_SKINNED], init_copies[XGPU_WORLD_RT_POSES];
	struct rt_skinned *sync_objects[RT_SKINNED];
	uint64_t sync_prev_versions[RT_SKINNED];
	uint32_t sync_copy_count = 0, init_copy_count = 0;
	uint32_t jobs = 0, blas_jobs = 0, interp_count = 0, most = 0, matrices_at = XGPU_WORLD_RT_POSES * 4u, frame_slot, index, posed = 0;
	static uint32_t job_headers[XGPU_WORLD_RT_POSES * 4u];
	static uint32_t interp_headers[XGPU_WORLD_RT_POSES * RT_INTERP_JOB_WORDS];
	uint32_t *words, *interp_words = NULL;
	uint32_t parity = rt.outs_parity, prev_parity = parity ^ 1u;
	uint64_t serial = xgpu_vulkan_serial(), done = xgpu_vulkan_completed();
	struct xgpu_vulkan_capabilities skin_caps;
	uint32_t rebuild_budget;
	VkMemoryBarrier barrier;
	int timed = 0, interp_ready = 0;

	xgpu_vulkan_capabilities(&skin_caps);
	rebuild_budget = skin_caps.pt_recommended ? RT_SKIN_REBUILD_BUDGET : 1u;

	rt_skin_time_read();
	if ((!rt.skin_due && !(rt.outs_sync_serial && rt.outs_sync_serial < serial)) || !rt_skin_pipeline_make())
		return;
	rt.skin_due = 0;
	if (rt.skin_rebuild_serial != serial)
	{
		rt.skin_rebuild_serial = serial;
		rt.skin_rebuild_count = 0;
	}
	/* (double-buffered unified skinning outputs rt.outs[0..1], made or grown
	together with VERTEX_BUFFER_BIT for Stage 3 unified raster/VisBuf/PT plus
	TRANSFER bits for first-frame init & stationary buffer sync copies) */
	if (!rt.outs[0].buffer || !rt.outs[1].buffer || (VkDeviceSize)rt.outs_wanted * 4u > rt.outs[0].size)
	{
		uint32_t out_words = rt_skin_words(rt.outs_wanted, 0, RT_SKIN_OUTS);
		VkBufferUsageFlags out_usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
			VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
			VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
			VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
			VK_BUFFER_USAGE_TRANSFER_DST_BIT;
		struct rt_buffer grown0, grown1;

		memset(&grown0, 0, sizeof(grown0));
		memset(&grown1, 0, sizeof(grown1));
		if (out_words &&
			rt_buffer_make((VkDeviceSize)out_words * 4u, out_usage, 0, &grown0) &&
			rt_buffer_make((VkDeviceSize)out_words * 4u, out_usage, 0, &grown1))
		{
			if (rt.outs[0].buffer)
				rt_garbage_add(&rt.outs[0], VK_NULL_HANDLE);
			if (rt.outs[1].buffer)
				rt_garbage_add(&rt.outs[1], VK_NULL_HANDLE);
			rt.outs[0] = grown0;
			rt.outs[1] = grown1;
			rt.hit_ssbo_generation++;
			rt.hit_version++;
			for (index = 0; index < rt.skinned_count; index++)
			{
				if (rt.skinned[index]->out_at != RT_NO_OUT)
				{
					rt.skinned[index]->node_count = 0;
					rt.skinned[index]->last_kf_generation = 0;
					rt.skinned[index]->last_skin_serial = 0;
					rt.skinned[index]->out_buf_version[0] = 0;
					rt.skinned[index]->out_buf_version[1] = 0;
					rt.skinned[index]->due = 1;
				}
			}
		}
		else
		{
			if (grown0.buffer)
				rt_buffer_free(&grown0);
			if (grown1.buffer)
				rt_buffer_free(&grown1);
		}
		rt.outs_wanted = 0;
		if (!rt.outs[0].buffer || !rt.outs[1].buffer)
		{
			rt.skin_due = 1;
			return;
		}
	}
	/* (a frame's jobs and matrices no work not yet done reads; the oldest
	waited for where none is) */
	for (frame_slot = 0; frame_slot < RT_SKIN_FRAMES; frame_slot++)
	{
		if (rt.skin_frame_used[frame_slot] < serial && rt.skin_frame_used[frame_slot] <= done)
			break;
	}
	if (frame_slot == RT_SKIN_FRAMES)
	{
		frame_slot = 0;
		for (index = 1; index < RT_SKIN_FRAMES; index++)
		{
			if (rt.skin_frame_used[index] < rt.skin_frame_used[frame_slot])
				frame_slot = index;
		}
		if (rt.skin_frame_used[frame_slot] >= serial)
		{
			rt.skin_due = 1;
			return;
		}
		xgpu_vulkan_wait(rt.skin_frame_used[frame_slot]);
	}
	if (!rt.skin_frames[frame_slot].buffer && !rt_buffer_make((VkDeviceSize)RT_SKIN_FRAME_WORDS * 4u,
		VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, RT_HOST_NEAR, &rt.skin_frames[frame_slot]))
	{
		rt.skin_due = 1;
		return;
	}
	words = rt.skin_frames[frame_slot].mapped;
	/* Lazily ensure GPU bone interp pipeline & per-frame job/root buffers when keyframes exist. */
	if (rt.keyframes.buffer && rt.inv_binds.buffer && rt_bone_interp_pipeline_make())
	{
		if (!rt.interp_jobs[frame_slot].buffer)
			(void)rt_buffer_make((VkDeviceSize)XGPU_WORLD_RT_POSES * RT_INTERP_JOB_WORDS * 4u,
				VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, RT_HOST_NEAR, &rt.interp_jobs[frame_slot]);
		if (!rt.interp_roots[frame_slot].buffer)
			(void)rt_buffer_make((VkDeviceSize)XGPU_WORLD_RT_POSES * 12u * 4u,
				VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, RT_HOST_NEAR, &rt.interp_roots[frame_slot]);
		if (rt.interp_jobs[frame_slot].buffer && rt.interp_jobs[frame_slot].mapped &&
			rt.interp_roots[frame_slot].buffer)
		{
			interp_words = rt.interp_jobs[frame_slot].mapped;
			interp_ready = 1;
		}
	}
	for (index = 0; index < rt.skinned_count; index++)
	{
		struct rt_skinned *object = rt.skinned[index];
		struct rt_mesh *mesh = object->mesh < XGPU_STREAM_WORLD_AO_MESHES ? rt.meshes[object->mesh] : NULL;
		uint32_t node, primitives[2], cadence = 1u, blas_cadence = 1u;
		float transforms[XGPU_WORLD_RT_POSE_NODES][3][4];
		float rot_eps = object->first_person ? 0.0f : 1.5e-3f;
		float pos_eps = object->first_person ? 0.0f : 1.0e-3f;
		VkAccelerationStructureBuildSizesInfoKHR sizes;
		int full_rebuild = 0, use_gpu_interp = 0, skinned_this_frame = 0, do_blas = 1;

		if (!mesh || !mesh->skinned || !mesh->inverses)
			continue;
		object->in_frustum = (object->first_person || !rt.camera_valid) ? 1 :
			rt_object_in_frustum(mesh, object->root_transform);
		if (!object->due && !object->needs_rebuild && !object->blas_due)
			goto check_sync_copy;
		if (!object->due && !object->blas_due)
		{
			/* (budget sleeping-BLAS full rebuilds per frame; any remaining
			stay queued via needs_rebuild for the next frame's check) */
			if (rt.skin_rebuild_count >= rebuild_budget)
				goto check_sync_copy;
			full_rebuild = 1;
		}
		if (jobs >= XGPU_WORLD_RT_POSES || matrices_at + XGPU_WORLD_RT_POSE_NODES * 12u > RT_SKIN_FRAME_WORDS)
		{
			rt.skin_due = 1;
			goto check_sync_copy;
		}
		/* Distance-adaptive skinning & BLAS refit cadence:
		 * - First-person weapon & visible actors ALWAYS run vertex skinning at cadence = 1
		 *   (~0.02 ms) so Mode 0 hardware raster single-skinning never freezes or loses motion
		 *   vectors on distant visible actors.
		 * - Distant visible actors still step down BLAS refit cadence to 2/4.
		 * - Off-screen casters use tighter cadence 2/4 for both skinning and BLAS refit. */
		if (rt.eye_valid && !object->first_person && object->frame_count > 0u)
		{
			float dx = object->root_transform[0][3] - rt.eye[0];
			float dy = object->root_transform[1][3] - rt.eye[1];
			float dz = object->root_transform[2][3] - rt.eye[2];
			float d2 = dx * dx + dy * dy + dz * dz;

			if (!object->in_frustum)
			{
				float d4 = skin_caps.pt_recommended ? 28.0f : 18.0f;
				float d2_lim = skin_caps.pt_recommended ? 12.0f : 8.0f;

				if (d2 >= d4 * d4)
				{
					rot_eps = 1.0e-2f;
					pos_eps = 8.0e-3f;
					cadence = blas_cadence = 4u;
				}
				else if (d2 >= d2_lim * d2_lim)
				{
					rot_eps = 4.0e-3f;
					pos_eps = 3.0e-3f;
					cadence = blas_cadence = 2u;
				}
			}
			else if (object->built)
			{
				if (!skin_caps.pt_recommended && d2 >= 28.0f * 28.0f)
					blas_cadence = 4u;
				else if (d2 >= (skin_caps.pt_recommended ? 36.0f * 36.0f : 14.0f * 14.0f))
					blas_cadence = 2u;
			}
		}
		do_blas = !object->camo_only && (!object->built || full_rebuild || blas_cadence <= 1u ||
			(uint32_t)(object->owner & (blas_cadence - 1u)) == (uint32_t)(serial & (blas_cadence - 1u)) ||
			serial < object->last_blas_serial || (serial - object->last_blas_serial) >= (uint64_t)blas_cadence);
		if (!object->due && !full_rebuild && object->blas_due && !do_blas)
		{
			if (!object->camo_only)
				rt.skin_due = 1;
			goto check_sync_copy;
		}
		posed++;
		use_gpu_interp = object->gpu_interp && object->kf_slot != RT_NO_OUT &&
			mesh->inv_bind_at != RT_NO_OUT && interp_ready;
		if (use_gpu_interp)
		{
			struct rt_kf_cache *cache = rt_kf_cache[index];
			int now_still = (object->kf_flags & (XGPU_WORLD_RT_KEYFRAME_SNAP | XGPU_WORLD_RT_KEYFRAME_STILL)) != 0u;
			int last_still = (object->last_kf_flags & (XGPU_WORLD_RT_KEYFRAME_SNAP | XGPU_WORLD_RT_KEYFRAME_STILL)) != 0u;
			int pos_same = !cache || !cache->valid ||
				memcmp(object->kf_pos_offset, cache->last_skinned_pos_offset, 12u) == 0;
			int kf_same = (object->built || object->camo_only) && object->out_buf_version[parity] != 0 &&
				object->node_count == object->frame_count &&
				object->kf_generation == object->last_kf_generation &&
				pos_same &&
				((now_still && last_still) ||
					(!now_still && !last_still &&
						object->kf_flags == object->last_kf_flags &&
						memcmp(&object->kf_t_frac, &object->last_kf_t_frac, 4u) == 0));

			if (kf_same && !(object->blas_due && do_blas))
			{
				object->due = 0;
				if (object->blas_due)
					rt.skin_due = 1;
				if (!object->needs_rebuild || rt.skin_rebuild_count >= rebuild_budget)
					goto check_sync_copy;
				full_rebuild = 1;
				do_blas = 1;
			}
			else if (object->built && !full_rebuild && cadence > 1u &&
				(uint32_t)(object->owner & (cadence - 1u)) != (uint32_t)(serial & (cadence - 1u)) &&
				serial >= object->last_skin_serial && (serial - object->last_skin_serial) < (uint64_t)cadence)
			{
				object->due = 1;
				rt.skin_due = 1;
				goto check_sync_copy;
			}
		}
		else
		{
			/* If keyframes arrived on this object but GPU interp shader/buffer is
			unavailable, blend TRS on CPU into object->frames as a graceful fallback. */
			if (object->gpu_interp && object->kf_slot != RT_NO_OUT && rt.keyframes.mapped)
			{
				const struct xgpu_world_rt_trs *slot_trs = (const struct xgpu_world_rt_trs *)
					((const uint32_t *)rt.keyframes.mapped + (size_t)object->kf_slot * RT_KF_SLOT_WORDS);

				for (node = 0; node < object->frame_count; node++)
				{
					rt_trs_to_mat3x4(&slot_trs[node], &slot_trs[XGPU_WORLD_RT_POSE_NODES + node],
						object->kf_t_frac, object->kf_flags, object->kf_pos_offset, object->frames[node]);
				}
			}
			rt_skinning(mesh, object, transforms);
			/* (in the skinning it was last skinned in within epsilon: keep object->last
			unchanged so slow drift accumulates cleanly, unless doing a one-shot
			sleeping BLAS rebuild) */
			if ((object->built || object->camo_only) && object->out_buf_version[parity] != 0 &&
				object->node_count == object->frame_count &&
				rt_skinning_same(object->last, transforms, object->frame_count, rot_eps, pos_eps) &&
				!(object->blas_due && do_blas))
			{
				object->due = 0;
				if (object->blas_due)
					rt.skin_due = 1;
				if (!object->needs_rebuild || rt.skin_rebuild_count >= rebuild_budget)
					goto check_sync_copy;
				full_rebuild = 1;
				do_blas = 1;
			}
			else if (object->built && object->node_count == object->frame_count && !full_rebuild && cadence > 1u &&
				(uint32_t)(object->owner & (cadence - 1u)) != (uint32_t)(serial & (cadence - 1u)) &&
				serial >= object->last_skin_serial && (serial - object->last_skin_serial) < (uint64_t)cadence)
			{
				object->due = 1;
				rt.skin_due = 1;
				goto check_sync_copy;
			}
		}
		if (!rt_skinned_out(object, mesh))
		{
			rt.skin_due = 1;
			continue;
		}
		if (do_blas)
		{
			/* its structure, the first time (or a fresh MODE_BUILD_KHR in place) */
			rt_skinned_geometry(mesh, object, full_rebuild, geometries[blas_jobs], ranges[blas_jobs],
				&infos[blas_jobs], primitives);
			{
				int has_omm = mesh->omm == RT_OMM_MADE;

				if (object->sizes_cached && object->cached_vertex_count == mesh->vertex_count &&
					object->cached_opaque_count == mesh->opaque_count && object->cached_tri_count == mesh->count &&
					object->cached_part_count == infos[blas_jobs].geometryCount && object->cached_omm == has_omm)
				{
					sizes = object->cached_sizes;
				}
				else
				{
					memset(&sizes, 0, sizeof(sizes));
					sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
					rt.sizes(rt.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &infos[blas_jobs],
						primitives, &sizes);
					object->cached_sizes = sizes;
					object->cached_vertex_count = mesh->vertex_count;
					object->cached_opaque_count = mesh->opaque_count;
					object->cached_tri_count = mesh->count;
					object->cached_part_count = infos[blas_jobs].geometryCount;
					object->cached_omm = has_omm;
					object->sizes_cached = 1;
				}
			}
			if (!object->structure)
			{
				VkAccelerationStructureCreateInfoKHR create;
				VkAccelerationStructureDeviceAddressInfoKHR address;

				if (!rt_buffer_make(sizes.accelerationStructureSize, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, 0,
					&object->own))
					continue;
				memset(&create, 0, sizeof(create));
				create.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
				create.buffer = object->own.buffer;
				create.size = sizes.accelerationStructureSize;
				create.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
				if (rt.create(rt.device, &create, NULL, &object->structure) != VK_SUCCESS)
				{
					object->structure = VK_NULL_HANDLE;
					rt_buffer_free(&object->own);
					continue;
				}
				memset(&address, 0, sizeof(address));
				address.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
				address.accelerationStructure = object->structure;
				object->address = rt.structure_address(rt.device, &address);
				object->bytes = sizes.accelerationStructureSize;
				rt_live_bytes(object->bytes, 0);
				infos[blas_jobs].dstAccelerationStructure = object->structure;
			}
			scratch_offsets[blas_jobs] = scratch_bytes;
			scratch_bytes += (((object->built && !full_rebuild) ? sizes.updateScratchSize : sizes.buildScratchSize) +
				rt.scratch_alignment - 1) & ~(VkDeviceSize)(rt.scratch_alignment - 1);
			range_pointers[blas_jobs] = ranges[blas_jobs];
			/* (built now, refit from the next; or one-shot full rebuild on sleep) */
			infos[blas_jobs].mode = (object->built && !full_rebuild) ? VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR :
				VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
			blas_jobs++;
		}
		/* Stage skinning job header in cached RAM and flush in one sequential
		   burst after the loop so WC ReBAR fill buffers never interleave partial
		   header lines with 3 KB matrix blocks. */
		job_headers[jobs * 4u] = mesh->rest_at;
		job_headers[jobs * 4u + 1u] = mesh->vertex_count;
		job_headers[jobs * 4u + 2u] = matrices_at;
		job_headers[jobs * 4u + 3u] = object->out_at;
		if (use_gpu_interp)
		{
			uint32_t *jb = &interp_headers[interp_count * RT_INTERP_JOB_WORDS];

			jb[0] = mesh->inv_bind_at;
			jb[1] = object->kf_slot * RT_KF_SLOT_WORDS;
			jb[2] = matrices_at;
			jb[3] = interp_count * 12u;
			jb[4] = object->frame_count;
			jb[5] = object->kf_flags;
			memcpy(&jb[6], &object->kf_t_frac, 4);
			memcpy(&jb[7], &object->kf_pos_offset[0], 4);
			memcpy(&jb[8], &object->kf_pos_offset[1], 4);
			memcpy(&jb[9], &object->kf_pos_offset[2], 4);
			jb[10] = 0u;
			jb[11] = 0u;
			interp_count++;
			object->kf_used_serial = serial;
			object->last_kf_generation = object->kf_generation;
			object->last_kf_t_frac = object->kf_t_frac;
			object->last_kf_flags = object->kf_flags;
			object->node_count = object->frame_count;
			if (rt_kf_cache[index])
			{
				rt_kf_cache[index]->last_skinned_still =
					(uint8_t)((object->kf_flags & (XGPU_WORLD_RT_KEYFRAME_SNAP | XGPU_WORLD_RT_KEYFRAME_STILL)) != 0u);
				memcpy(rt_kf_cache[index]->last_skinned_pos_offset, object->kf_pos_offset, 12u);
			}
		}
		else
		{
			/* Sequential write-only stream into WC mapped skin_frames (every node slot
			   0..XGPU_WORLD_RT_POSE_NODES-1 is written once, avoiding a double-write memset). */
			if (object->frame_count)
			{
				memcpy(&words[matrices_at], transforms, object->frame_count * 48u);
				for (node = object->frame_count; node < XGPU_WORLD_RT_POSE_NODES; node++)
					memcpy(&words[matrices_at + node * 12u], transforms[0], 48u);
				memcpy(object->last, transforms, object->frame_count * 48u);
			}
			else
				memset(&words[matrices_at], 0, XGPU_WORLD_RT_POSE_NODES * 48u);
			object->node_count = object->frame_count;
		}
		matrices_at += XGPU_WORLD_RT_POSE_NODES * 12u;
		object->last_skin_serial = serial;
		object->due = 0;
		if (mesh->vertex_count > most)
			most = mesh->vertex_count;
		job_objects[jobs] = object;
		job_built[jobs] = object->built;
		job_refits[jobs] = object->refit_count;
		job_needs_rebuild[jobs] = object->needs_rebuild;
		/* First frame of a new object (or after outs growth): copy outs[parity] -> outs[prev_parity]
		after skinning so newly created objects never emit garbage motion vectors. */
		job_first_frame[jobs] = (!object->built || object->out_buf_version[prev_parity] == 0) ? 1u : 0u;
		if (do_blas)
		{
			if (full_rebuild)
			{
				object->refit_count = 0;
				object->static_frames = 0;
				object->needs_rebuild = 0;
				rt.skin_rebuild_count++;
			}
			else if (object->built)
			{
				object->refit_count++;
				object->static_frames = 0;
				object->needs_rebuild = 0;
			}
			else
			{
				object->refit_count = 0;
				object->static_frames = 0;
				object->needs_rebuild = 0;
			}
			object->last_blas_serial = serial;
			object->blas_due = 0;
		}
		else if (!object->camo_only)
		{
			object->static_frames = 0;
			object->blas_due = 1;
			rt.skin_due = 1;
		}
		/* (its structure named from now on: rt_skinned_address; camo-only objects
		never build a BLAS so keep built=0 until they uncloak into the opaque TLAS) */
		if (do_blas)
		{
			if (!object->built)
				rt.instances_serial++;
			object->built = 1;
		}
		object->skin_version = ++rt.skin_ver_counter;
		object->out_buf_version[parity] = object->skin_version;
		skinned_this_frame = 1;
		jobs++;

	check_sync_copy:
		/* If this object was NOT skinned this frame, ensure rt.outs[parity] holds
		its current vertices (copied from rt.outs[prev_parity] once when transitioning
		from moving to stationary, zero work on subsequent stationary frames). */
		if (!skinned_this_frame && (object->built || object->camo_only) && object->out_at != RT_NO_OUT &&
			object->out_buf_version[parity] != object->skin_version &&
			object->out_buf_version[prev_parity] == object->skin_version &&
			sync_copy_count < RT_SKINNED)
		{
			sync_copies[sync_copy_count].srcOffset = (VkDeviceSize)object->out_at * 4u;
			sync_copies[sync_copy_count].dstOffset = (VkDeviceSize)object->out_at * 4u;
			sync_copies[sync_copy_count].size = (VkDeviceSize)object->vertex_count * XGPU_SPIRV_RT_SKIN_OUT_WORDS * 4u;
			sync_objects[sync_copy_count] = object;
			sync_prev_versions[sync_copy_count] = object->out_buf_version[parity];
			sync_copy_count++;
			object->out_buf_version[parity] = object->skin_version;
		}
	}
	rt.skin_objects += posed;
	rt.skin_refits += jobs;
	rt.skin_counted++;
	/* (any newly skinned object will need a 1-shot sync on the next frame serial if it stops moving) */
	rt.outs_sync_serial = jobs > 0 ? serial : 0;
	if (!jobs && !sync_copy_count)
		return;
	if (!jobs)
	{
		VkBufferMemoryBarrier out_barrier;
		VkPipelineStageFlags ser_stage = rt_ser_stage_bit();

		/* WAR-only execution barrier: prior frames only read rt.outs[parity], so no
		 * L2 cache flush/invalidate is required before transfer writes. */
		rt.barrier(commands, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
			VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR |
			VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | ser_stage,
			VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 0, NULL);
		rt.copy_buffer(commands, rt.outs[prev_parity].buffer, rt.outs[parity].buffer, sync_copy_count, sync_copies);
		memset(&out_barrier, 0, sizeof(out_barrier));
		out_barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
		out_barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		out_barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR |
			VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
		out_barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		out_barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		out_barrier.buffer = rt.outs[parity].buffer;
		out_barrier.offset = 0;
		out_barrier.size = VK_WHOLE_SIZE;
		rt.barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
			VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
			VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR | VK_PIPELINE_STAGE_VERTEX_INPUT_BIT |
			VK_PIPELINE_STAGE_TRANSFER_BIT | ser_stage,
			0, 0, NULL, 1, &out_barrier, 0, NULL);
		return;
	}
	/* Flush batched job headers sequentially into WC persistent-mapped memory. */
	memcpy(words, job_headers, (size_t)jobs * 16u);
	if (interp_count > 0 && interp_words)
		memcpy(interp_words, interp_headers, (size_t)interp_count * RT_INTERP_JOB_WORDS * 4u);
	/* (none of them traced where its build cannot be recorded) */
	/* (the refits' scratch, made larger as it must be; its last use ordered
	before this by the barrier below, which takes in all earlier work) */
	if (blas_jobs > 0 && scratch_bytes + rt.scratch_alignment > rt.skin_scratch.size)
	{
		if (rt.skin_scratch.buffer)
			rt_garbage_add(&rt.skin_scratch, VK_NULL_HANDLE);
		if (!rt_buffer_make((scratch_bytes + rt.scratch_alignment) * 2u, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 0,
			&rt.skin_scratch))
		{
			/* (the objects built for the first time now have no structure
			to trace; the rest keep their last; all skinned again at the
			next build) */
			memset(&rt.skin_scratch, 0, sizeof(rt.skin_scratch));
			rt.instances_serial++;
			for (index = 0; index < jobs; index++)
			{
				job_objects[index]->built = job_built[index];
				job_objects[index]->refit_count = job_refits[index];
				job_objects[index]->needs_rebuild = job_needs_rebuild[index];
				job_objects[index]->node_count = 0;
				job_objects[index]->last_kf_generation = 0;
				job_objects[index]->out_buf_version[parity] = 0;
				job_objects[index]->last_skin_serial = 0;
				job_objects[index]->due = 1;
			}
			for (index = 0; index < sync_copy_count; index++)
				sync_objects[index]->out_buf_version[parity] = sync_prev_versions[index];
			rt.skin_due = 1;
			return;
		}
	}
	for (index = 0; index < blas_jobs; index++)
	{
		infos[index].scratchData.deviceAddress = ((rt.skin_scratch.address + rt.scratch_alignment - 1) &
			~(VkDeviceAddress)(rt.scratch_alignment - 1)) + scratch_offsets[index];
	}
	if (rt.skin_times && !rt.skin_timed)
	{
		rt.reset_queries(commands, rt.skin_times, 0, 2);
		rt.timestamp(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, rt.skin_times, 0);
		timed = 1;
	}
	/* (flush any pending GPU copies from earlier rest buffer growths into
	the current rt.rests before the skinning compute pass reads it) */
	{
		int rests_copied = 0;
		VkPipelineStageFlags ser_stage = rt_ser_stage_bit();
		VkBufferMemoryBarrier pre_bufs[2];
		uint32_t pre_buf_count = 0;
		VkPipelineStageFlags pre_src, pre_dst;

		if (rt.rests_copy_count)
		{
			memset(&barrier, 0, sizeof(barrier));
			barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
			barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
			barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
			rt.barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &barrier, 0,
				NULL, 0, NULL);
			for (index = 0; index < rt.rests_copy_count; index++)
			{
				VkBufferCopy copy;

				memset(&copy, 0, sizeof(copy));
				copy.srcOffset = rt.rests_copies[index].offset;
				copy.dstOffset = rt.rests_copies[index].offset;
				copy.size = rt.rests_copies[index].size;
				rt.copy_buffer(commands, rt.rests_copies[index].src.buffer, rt.rests.buffer, 1, &copy);
				rt_garbage_add(&rt.rests_copies[index].src, VK_NULL_HANDLE);
			}
			memset(rt.rests_copies, 0, sizeof(rt.rests_copies));
			rt.rests_copy_count = 0;
			rests_copied = 1;
		}
		/* Pass 1: GPU bone interpolation (rt_bone_interp.comp) writes skin_local matrices
		 * directly into skin_frames[frame_slot] (a completed slot). Runs immediately with
		 * ZERO preceding barrier so it overlaps with prior-frame tail work. */
		if (interp_count > 0)
		{
			if (rt_interp_bound_device != rt.device ||
				rt_interp_bound[frame_slot][0] != rt.interp_jobs[frame_slot].buffer ||
				rt_interp_bound[frame_slot][1] != rt.inv_binds.buffer ||
				rt_interp_bound[frame_slot][2] != rt.keyframes.buffer ||
				rt_interp_bound[frame_slot][3] != rt.skin_frames[frame_slot].buffer ||
				rt_interp_bound[frame_slot][4] != rt.interp_roots[frame_slot].buffer)
			{
				VkDescriptorBufferInfo ibufs[5];
				VkWriteDescriptorSet iwrite;

				memset(ibufs, 0, sizeof(ibufs));
				ibufs[0].buffer = rt.interp_jobs[frame_slot].buffer;
				ibufs[1].buffer = rt.inv_binds.buffer;
				ibufs[2].buffer = rt.keyframes.buffer;
				ibufs[3].buffer = rt.skin_frames[frame_slot].buffer;
				ibufs[4].buffer = rt.interp_roots[frame_slot].buffer;
				for (index = 0; index < 5u; index++)
					ibufs[index].range = VK_WHOLE_SIZE;
				memset(&iwrite, 0, sizeof(iwrite));
				iwrite.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
				iwrite.dstSet = rt.interp_sets[frame_slot];
				iwrite.dstBinding = 0;
				iwrite.descriptorCount = 5;
				iwrite.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
				iwrite.pBufferInfo = ibufs;
				rt.update_sets(rt.device, 1, &iwrite, 0, NULL);
				rt_interp_bound_device = rt.device;
				for (index = 0; index < 5u; index++)
					rt_interp_bound[frame_slot][index] = ibufs[index].buffer;
			}
			rt.bind_pipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, rt.interp_pipeline);
			rt.bind_sets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, rt.interp_pipeline_layout, 0, 1,
				&rt.interp_sets[frame_slot], 0, NULL);
			rt.dispatch(commands, 1, interp_count, 1);
		}
		/* Single merged pre-skin barrier:
		 * - Execution-only WAR against prior shaders/AS/vertex-input reading rt.outs[parity]
		 *   and skinned BLASes (no global L2 flush on read-only WAR accesses).
		 * - Buffer-scoped RAW for skin_frames[frame_slot] (Pass 1 -> Pass 2) and rt.rests (if grown). */
		pre_src = VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
			VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
			VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | ser_stage;
		pre_dst = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
		if (sync_copy_count > 0)
			pre_dst |= VK_PIPELINE_STAGE_TRANSFER_BIT;
		if (interp_count > 0)
		{
			memset(&pre_bufs[pre_buf_count], 0, sizeof(pre_bufs[pre_buf_count]));
			pre_bufs[pre_buf_count].sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
			pre_bufs[pre_buf_count].srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
			pre_bufs[pre_buf_count].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
			pre_bufs[pre_buf_count].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			pre_bufs[pre_buf_count].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			pre_bufs[pre_buf_count].buffer = rt.skin_frames[frame_slot].buffer;
			pre_bufs[pre_buf_count].offset = 0;
			pre_bufs[pre_buf_count].size = VK_WHOLE_SIZE;
			pre_buf_count++;
		}
		if (rests_copied)
		{
			pre_src |= VK_PIPELINE_STAGE_TRANSFER_BIT;
			memset(&pre_bufs[pre_buf_count], 0, sizeof(pre_bufs[pre_buf_count]));
			pre_bufs[pre_buf_count].sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
			pre_bufs[pre_buf_count].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
			pre_bufs[pre_buf_count].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
			pre_bufs[pre_buf_count].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			pre_bufs[pre_buf_count].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			pre_bufs[pre_buf_count].buffer = rt.rests.buffer;
			pre_bufs[pre_buf_count].offset = 0;
			pre_bufs[pre_buf_count].size = VK_WHOLE_SIZE;
			pre_buf_count++;
		}
		rt.barrier(commands, pre_src, pre_dst, 0, 0, NULL, pre_buf_count, pre_buf_count ? pre_bufs : NULL, 0, NULL);
		/* Pass 2: Unified GPU vertex skinning (xgpu_spirv_rt_skin) into rt.outs[parity],
		 * running concurrently with any disjoint stationary sync_copies into rt.outs[parity]. */
		if (rt_skin_bound_device != rt.device ||
			rt_skin_bound[frame_slot][0] != rt.rests.buffer ||
			rt_skin_bound[frame_slot][1] != rt.skin_frames[frame_slot].buffer ||
			rt_skin_bound[frame_slot][2] != rt.outs[parity].buffer)
		{
			VkDescriptorBufferInfo buffers[3];
			VkWriteDescriptorSet write;

			memset(buffers, 0, sizeof(buffers));
			buffers[0].buffer = rt.rests.buffer;
			buffers[1].buffer = rt.skin_frames[frame_slot].buffer;
			buffers[2].buffer = rt.outs[parity].buffer;
			for (index = 0; index < 3; index++)
				buffers[index].range = VK_WHOLE_SIZE;
			memset(&write, 0, sizeof(write));
			write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
			write.dstSet = rt.skin_sets[frame_slot];
			write.dstBinding = 0;
			write.descriptorCount = 3;
			write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
			write.pBufferInfo = buffers;
			rt.update_sets(rt.device, 1, &write, 0, NULL);
			rt_skin_bound_device = rt.device;
			for (index = 0; index < 3; index++)
				rt_skin_bound[frame_slot][index] = buffers[index].buffer;
		}
		rt.bind_pipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, rt.skin_pipeline);
		rt.bind_sets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, rt.skin_pipeline_layout, 0, 1, &rt.skin_sets[frame_slot], 0,
			NULL);
		rt.dispatch(commands, (most + XGPU_VULKAN_RT_SKIN_GROUP - 1) / XGPU_VULKAN_RT_SKIN_GROUP, jobs, 1);
		if (sync_copy_count > 0)
			rt.copy_buffer(commands, rt.outs[prev_parity].buffer, rt.outs[parity].buffer, sync_copy_count, sync_copies);
		rt.skin_frame_used[frame_slot] = serial;
		/* Initialize rt.outs[prev_parity] for brand-new objects so frame 0 produces zero motion vectors. */
		for (index = 0; index < jobs; index++)
		{
			if (job_first_frame[index])
			{
				struct rt_skinned *object = job_objects[index];

				init_copies[init_copy_count].srcOffset = (VkDeviceSize)object->out_at * 4u;
				init_copies[init_copy_count].dstOffset = (VkDeviceSize)object->out_at * 4u;
				init_copies[init_copy_count].size = (VkDeviceSize)object->vertex_count * XGPU_SPIRV_RT_SKIN_OUT_WORDS * 4u;
				init_copy_count++;
				object->out_buf_version[prev_parity] = object->skin_version;
			}
		}
		/* Single merged post-skin / pre-BLAS barrier:
		 * - Buffer-scoped RAW on rt.outs[parity] for BLAS builds, shaders, vertex input, and copies.
		 * - WAW/RAW on prior AS_BUILD (skin_scratch + in-place BLAS update) only when blas_jobs > 0. */
		{
			VkBufferMemoryBarrier out_barrier;
			VkPipelineStageFlags post_src = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
			VkPipelineStageFlags post_dst = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
				VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
				VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT | ser_stage;
			uint32_t mem_count = 0;

			memset(&out_barrier, 0, sizeof(out_barrier));
			out_barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
			out_barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
			out_barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT |
				VK_ACCESS_TRANSFER_READ_BIT;
			out_barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			out_barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			out_barrier.buffer = rt.outs[parity].buffer;
			out_barrier.offset = 0;
			out_barrier.size = VK_WHOLE_SIZE;
			if (sync_copy_count > 0)
			{
				post_src |= VK_PIPELINE_STAGE_TRANSFER_BIT;
				out_barrier.srcAccessMask |= VK_ACCESS_TRANSFER_WRITE_BIT;
			}
			if (blas_jobs > 0)
			{
				post_src |= VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
				post_dst |= VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
				out_barrier.dstAccessMask |= VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
				memset(&barrier, 0, sizeof(barrier));
				barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
				barrier.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
				barrier.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR |
					VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
				mem_count = 1;
			}
			rt.barrier(commands, post_src, post_dst, 0, mem_count, mem_count ? &barrier : NULL,
				1, &out_barrier, 0, NULL);
		}
		if (init_copy_count > 0)
			rt.copy_buffer(commands, rt.outs[parity].buffer, rt.outs[prev_parity].buffer, init_copy_count, init_copies);
		if (blas_jobs > 0)
			rt.build(commands, blas_jobs, infos, range_pointers);
		/* Single merged final barrier for BLAS builds (before TLAS/rays) and init_copies (before shaders). */
		if (blas_jobs > 0 || init_copy_count > 0)
		{
			VkBufferMemoryBarrier prev_barrier;
			VkPipelineStageFlags fin_src = 0, fin_dst = 0;
			uint32_t mem_count = 0, buf_count = 0;

			if (blas_jobs > 0)
			{
				fin_src |= VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
				fin_dst |= VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR |
					VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | ser_stage;
				memset(&barrier, 0, sizeof(barrier));
				barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
				barrier.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
				barrier.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR |
					VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
				mem_count = 1;
			}
			if (init_copy_count > 0)
			{
				fin_src |= VK_PIPELINE_STAGE_TRANSFER_BIT;
				fin_dst |= VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
					VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_INPUT_BIT |
					VK_PIPELINE_STAGE_TRANSFER_BIT | ser_stage;
				memset(&prev_barrier, 0, sizeof(prev_barrier));
				prev_barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
				prev_barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
				prev_barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT |
					VK_ACCESS_TRANSFER_READ_BIT;
				prev_barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
				prev_barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
				prev_barrier.buffer = rt.outs[prev_parity].buffer;
				prev_barrier.offset = 0;
				prev_barrier.size = VK_WHOLE_SIZE;
				buf_count = 1;
			}
			rt.barrier(commands, fin_src, fin_dst, 0, mem_count, mem_count ? &barrier : NULL,
				buf_count, buf_count ? &prev_barrier : NULL, 0, NULL);
		}
	}
	if (timed)
	{
		rt.timestamp(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, rt.skin_times, 1);
		rt.skin_timed = 1;
		rt.skin_timed_serial = serial;
	}
}

/* a skinned instance's object's structure's address (0: none, or not yet
built): its key's (its pad), of its mesh */
VkDeviceAddress rt_skinned_address(const struct xgpu_world_ao_instance *given)
{
	const struct rt_skinned *object = given->pad ? rt_skinned_find(given->pad) : NULL;

	return object && object->mesh == given->mesh && object->built ? object->address : 0;
}


int xgpu_vulkan_rt_skinned_buffers(struct xgpu_vulkan_rt_skinned_buffers *out)
{
	uint32_t p, prev_p;

	if (!out)
		return 0;
	memset(out, 0, sizeof(*out));
	if (!rt.ready || !rt.outs[0].buffer || !rt.outs[1].buffer)
		return 0;
	p = rt.outs_parity;
	prev_p = p ^ 1u;
	out->current = rt.outs[p].buffer;
	out->previous = rt.outs[prev_p].buffer;
	out->current_size = rt.outs[p].size;
	out->previous_size = rt.outs[prev_p].size;
	out->parity = p;
	return 1;
}

int xgpu_vulkan_rt_skinned_object(uint32_t key, struct xgpu_vulkan_rt_skinned_object *out)
{
	const struct rt_skinned *object;
	uint32_t prev_p;

	if (!out)
		return 0;
	memset(out, 0, sizeof(*out));
	if (!rt.ready || !key)
		return 0;
	object = rt_skinned_find(key);
	if (!object || !object->built || object->out_at == RT_NO_OUT)
		return 0;
	prev_p = rt.outs_parity ^ 1u;
	out->key = object->owner;
	out->mesh = object->mesh;
	out->out_at = object->out_at;
	out->vertex_count = object->vertex_count;
	out->in_frustum = object->in_frustum;
	out->prev_valid = object->out_buf_version[prev_p] != 0 ? 1 : 0;
	memcpy(out->root_transform, object->root_transform, sizeof(out->root_transform));
	return 1;
}

void xgpu_vulkan_rt_skinned_parts(uint32_t id, const struct xgpu_world_rt_skinned_part *parts, uint32_t count)
{
	struct rt_mesh *mesh;
	struct xgpu_world_rt_skinned_part *copy;

	if (!rt.ready || !id || id >= XGPU_STREAM_WORLD_AO_MESHES || !parts || !count)
		return;
	mesh = rt.meshes[id];
	if (!mesh || !mesh->skinned || mesh->host_refined)
		return;
	if (count > XGPU_WORLD_RT_SKINNED_PARTS_MAX)
		count = XGPU_WORLD_RT_SKINNED_PARTS_MAX;
	copy = malloc((size_t)count * sizeof(*copy));
	if (!copy)
		return;
	memcpy(copy, parts, (size_t)count * sizeof(*copy));
	free(mesh->parts);
	mesh->parts = copy;
	mesh->part_count = count;
}

void xgpu_vulkan_rt_latch_roots(uint64_t frame_id)
{
	uint32_t index;

	if (!rt.ready || rt.root_latch_frame == frame_id)
		return;
	rt.root_latch_frame = frame_id;
	for (index = 0; index < rt.skinned_count; index++)
	{
		struct rt_skinned *object = rt.skinned[index];

		if (!object->root_valid)
			continue;
		memcpy(object->prev_root_transform, object->committed_root_transform, sizeof(object->prev_root_transform));
		memcpy(object->committed_root_transform, object->root_transform, sizeof(object->committed_root_transform));
		object->prev_root_valid = 1;
	}
}

int xgpu_vulkan_rt_skinned_part_offset(uint32_t key, uint32_t vb_id,
	struct xgpu_vulkan_rt_skinned_part_info *out)
{
	const struct rt_skinned *object;
	const struct rt_mesh *mesh;
	uint32_t i, parity, prev_p;

	if (!out || !rt.ready || !key || !vb_id || !rt.outs[0].buffer || !rt.outs[1].buffer)
		return 0;
	object = rt_skinned_find(key);
	if (!object || !object->built || object->due || object->out_at == RT_NO_OUT || !object->root_valid ||
		object->mesh >= XGPU_STREAM_WORLD_AO_MESHES)
		return 0;
	parity = rt.outs_parity;
	prev_p = parity ^ 1u;
	if (object->out_buf_version[parity] == 0)
		return 0;
	mesh = rt.meshes[object->mesh];
	if (!mesh || !mesh->skinned || !mesh->parts || !mesh->part_count)
		return 0;
	for (i = 0; i < mesh->part_count; i++)
	{
		const struct xgpu_world_rt_skinned_part *part = &mesh->parts[i];

		if (part->vb_id == vb_id && part->vertex_count > 0 &&
			(uint64_t)part->first_vertex + part->vertex_count <= object->vertex_count)
		{
			out->skin_base_word = object->out_at + part->first_vertex * XGPU_SPIRV_RT_SKIN_OUT_WORDS;
			out->vertex_count = part->vertex_count;
			out->prev_valid = (object->prev_root_valid && object->out_buf_version[prev_p] != 0) ? 1 : 0;
			memcpy(out->curr_root_transform, object->root_transform, sizeof(out->curr_root_transform));
			memcpy(out->prev_root_transform,
				out->prev_valid ? object->prev_root_transform : object->root_transform,
				sizeof(out->prev_root_transform));
			return 1;
		}
	}
	return 0;
}

int xgpu_vulkan_rt_camo_mesh(uint32_t key, struct xgpu_vulkan_rt_camo_mesh *out)
{
	const struct rt_skinned *object;
	const struct rt_mesh *mesh;
	uint32_t parity;

	if (!rt.ready || !key || !rt.outs[0].buffer || !rt.outs[1].buffer || !rt.hit_words)
		return 0;
	object = rt_skinned_find(key);
	if (!object || object->out_at == RT_NO_OUT || !object->root_valid ||
		object->mesh == 0u || object->mesh >= XGPU_STREAM_WORLD_AO_MESHES)
		return 0;
	parity = rt.outs_parity;
	if (object->out_buf_version[parity] == 0)
		return 0;
	mesh = rt.meshes[object->mesh];
	if (!mesh || !mesh->skinned || !mesh->host_refined || !mesh->count)
		return 0;
	if (out)
	{
		out->corners_at = rt.hit_words[RT_HIT_MESH + object->mesh * 4u + 0u];
		out->skinned_at = object->out_at;
		out->triangle_count = mesh->count;
		out->mesh_id = object->mesh;
		memcpy(out->root_transform, object->root_transform, sizeof(out->root_transform));
	}
	return 1;
}

