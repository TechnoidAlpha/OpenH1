/*
PT_TRANSIENT_POOL.C

Wave 46A (Carmack #4): Static Lifetime-Interval Aliasing Planner (pure C11)
and Vulkan Transient Physical Memory-Aliasing Pool Manager.
*/

#include "pt_transient_pool.h"

#include <stdlib.h>
#include <string.h>

#ifndef PT_TRANSIENT_POOL_PLANNER_ONLY
#include "xgpu_vulkan.h"
#include "xgpu_vulkan_lt2.h"
#include "host.h"
#endif

/* ============================================================================
 * Part 1: Pure-C11 Static Lifetime-Interval Aliasing Planner
 * ========================================================================== */

struct pt_byte_interval
{
	uint64_t start;
	uint64_t end;
};

static int pt_align_up_checked(uint64_t value, uint64_t alignment, uint64_t *out)
{
	uint64_t rem;

	if (alignment <= 1u)
	{
		*out = value;
		return 1;
	}
	if ((alignment & (alignment - 1u)) == 0u)
	{
		uint64_t mask = alignment - 1u;

		if (value > UINT64_MAX - mask)
			return 0;
		*out = (value + mask) & ~mask;
		return 1;
	}
	rem = value % alignment;
	if (rem == 0u)
	{
		*out = value;
		return 1;
	}
	if (value > UINT64_MAX - (alignment - rem))
		return 0;
	*out = value + (alignment - rem);
	return 1;
}

static int pt_phases_overlap(uint32_t a_first, uint32_t a_last, uint32_t b_first, uint32_t b_last)
{
	return a_first <= b_last && b_first <= a_last;
}

/* Deterministic descending-size comparator for greedy first-fit packing.
   Larger allocations and wider lifetime intervals are placed first so smaller
   short-lived transients pack cleanly into the gaps with minimal fragmentation. */
static int pt_order_before(const struct pt_alias_req *reqs, uint32_t a, uint32_t b)
{
	uint64_t span_a, span_b;

	if (reqs[a].size != reqs[b].size)
		return reqs[a].size > reqs[b].size;
	span_a = (uint64_t)(reqs[a].last_phase - reqs[a].first_phase);
	span_b = (uint64_t)(reqs[b].last_phase - reqs[b].first_phase);
	if (span_a != span_b)
		return span_a > span_b;
	if (reqs[a].alignment != reqs[b].alignment)
		return reqs[a].alignment > reqs[b].alignment;
	if (reqs[a].id != reqs[b].id)
		return reqs[a].id < reqs[b].id;
	return a < b;
}

int pt_alias_plan_compute(const struct pt_alias_req *reqs, uint32_t count,
	uint64_t *offsets_out, struct pt_alias_plan *plan_out)
{
	enum { STACK_CAP = 64 };
	uint32_t stack_order[STACK_CAP];
	uint32_t stack_placed[STACK_CAP];
	struct pt_byte_interval stack_conflicts[STACK_CAP];
	uint32_t *order = stack_order;
	uint32_t *placed = stack_placed;
	struct pt_byte_interval *conflicts = stack_conflicts;
	uint64_t total_unaliased = 0u;
	uint64_t total_aliased = 0u;
	uint32_t placed_count = 0u;
	int heap_alloc = 0;
	int ok = 1;

	if (plan_out)
		memset(plan_out, 0, sizeof(*plan_out));
	if (count == 0u)
		return 1;
	if (!reqs || !offsets_out)
		return 0;

	for (uint32_t i = 0u; i < count; ++i)
	{
		if (reqs[i].first_phase > reqs[i].last_phase)
			return 0;
		if (total_unaliased > UINT64_MAX - reqs[i].size)
			return 0;
		total_unaliased += reqs[i].size;
		offsets_out[i] = 0u;
	}

	if (count > STACK_CAP)
	{
		order = (uint32_t *)malloc((size_t)count * sizeof(*order));
		placed = (uint32_t *)malloc((size_t)count * sizeof(*placed));
		conflicts = (struct pt_byte_interval *)malloc((size_t)count * sizeof(*conflicts));
		heap_alloc = 1;
		if (!order || !placed || !conflicts)
		{
			free(order);
			free(placed);
			free(conflicts);
			return 0;
		}
	}

	/* Deterministic insertion sort on index permutation (N <= 16 in production). */
	for (uint32_t i = 0u; i < count; ++i)
	{
		uint32_t j = i;

		order[i] = i;
		while (j > 0u && pt_order_before(reqs, order[j], order[j - 1u]))
		{
			uint32_t tmp = order[j - 1u];

			order[j - 1u] = order[j];
			order[j] = tmp;
			--j;
		}
	}

	for (uint32_t k = 0u; k < count; ++k)
	{
		uint32_t idx = order[k];
		const struct pt_alias_req *r = &reqs[idx];
		uint64_t align = r->alignment ? r->alignment : 1u;
		uint32_t c_count = 0u;
		uint64_t cand = 0u;

		if (r->size == 0u)
		{
			offsets_out[idx] = 0u;
			continue;
		}

		/* Gather byte ranges of all already-placed items whose phase interval
		   overlaps r, sorted by start offset ascending. */
		for (uint32_t p = 0u; p < placed_count; ++p)
		{
			uint32_t pidx = placed[p];
			const struct pt_alias_req *pr = &reqs[pidx];

			if (pr->size == 0u)
				continue;
			if (!pt_phases_overlap(r->first_phase, r->last_phase, pr->first_phase, pr->last_phase))
				continue;
			{
				struct pt_byte_interval iv;
				uint32_t ins = c_count;

				iv.start = offsets_out[pidx];
				iv.end = offsets_out[pidx] + pr->size;
				conflicts[c_count++] = iv;
				while (ins > 0u && (conflicts[ins].start < conflicts[ins - 1u].start ||
					(conflicts[ins].start == conflicts[ins - 1u].start &&
					 conflicts[ins].end < conflicts[ins - 1u].end)))
				{
					struct pt_byte_interval tmp = conflicts[ins - 1u];

					conflicts[ins - 1u] = conflicts[ins];
					conflicts[ins] = tmp;
					--ins;
				}
			}
		}

		/* Exact minimum aligned first-fit scan across sorted conflicting ranges
		   (handles overlapping/nested conflicting ranges cleanly). */
		for (uint32_t c = 0u; c < c_count; ++c)
		{
			if (cand > UINT64_MAX - r->size)
			{
				ok = 0;
				break;
			}
			if (cand + r->size <= conflicts[c].start)
				break;
			if (cand < conflicts[c].end)
			{
				if (!pt_align_up_checked(conflicts[c].end, align, &cand))
				{
					ok = 0;
					break;
				}
			}
		}
		if (!ok || cand > UINT64_MAX - r->size)
		{
			ok = 0;
			break;
		}
		offsets_out[idx] = cand;
		placed[placed_count++] = idx;
		if (cand + r->size > total_aliased)
			total_aliased = cand + r->size;
	}

	if (heap_alloc)
	{
		free(order);
		free(placed);
		free(conflicts);
	}

	if (!ok)
		return 0;

	if (plan_out)
	{
		plan_out->total_unaliased_bytes = total_unaliased;
		plan_out->total_aliased_bytes = total_aliased;
		plan_out->saved_bytes = total_unaliased > total_aliased ? (total_unaliased - total_aliased) : 0u;
		plan_out->count = count;
	}
	return 1;
}

int pt_alias_plan_verify(const struct pt_alias_req *reqs, uint32_t count,
	const uint64_t *offsets, const struct pt_alias_plan *plan)
{
	uint64_t sum_unaliased = 0u;
	uint64_t max_end = 0u;

	if (count == 0u)
	{
		if (plan && (plan->count != 0u || plan->total_unaliased_bytes != 0u ||
			plan->total_aliased_bytes != 0u || plan->saved_bytes != 0u))
			return 0;
		return 1;
	}
	if (!reqs || !offsets)
		return 0;

	for (uint32_t i = 0u; i < count; ++i)
	{
		uint64_t align = reqs[i].alignment ? reqs[i].alignment : 1u;

		if (reqs[i].first_phase > reqs[i].last_phase)
			return 0;
		if (sum_unaliased > UINT64_MAX - reqs[i].size)
			return 0;
		sum_unaliased += reqs[i].size;
		if (reqs[i].size == 0u)
			continue;
		if ((offsets[i] % align) != 0u)
			return 0;
		if (offsets[i] > UINT64_MAX - reqs[i].size)
			return 0;
		if (offsets[i] + reqs[i].size > max_end)
			max_end = offsets[i] + reqs[i].size;
	}

	for (uint32_t i = 0u; i < count; ++i)
	{
		if (reqs[i].size == 0u)
			continue;
		for (uint32_t j = i + 1u; j < count; ++j)
		{
			if (reqs[j].size == 0u)
				continue;
			if (!pt_phases_overlap(reqs[i].first_phase, reqs[i].last_phase,
				reqs[j].first_phase, reqs[j].last_phase))
				continue;
			if (offsets[i] < offsets[j] + reqs[j].size &&
				offsets[j] < offsets[i] + reqs[i].size)
				return 0;
		}
	}

	if (plan)
	{
		uint64_t expected_saved = sum_unaliased > max_end ? (sum_unaliased - max_end) : 0u;

		if (plan->count != count ||
			plan->total_unaliased_bytes != sum_unaliased ||
			plan->total_aliased_bytes != max_end ||
			plan->saved_bytes != expected_saved)
			return 0;
	}
	return 1;
}

/* ============================================================================
 * Part 2: Vulkan Transient Physical Memory-Aliasing Pool Manager
 * ========================================================================== */

#ifndef PT_TRANSIENT_POOL_PLANNER_ONLY

struct pt_transient_slot
{
	int active;
	uint8_t format;
	uint32_t width;
	uint32_t height;
	uint32_t first_phase;
	uint32_t last_phase;
	struct xgpu_vulkan_image *image;
	uint64_t alias_offset;
	uint64_t req_size;
	int aliased;
};

static struct
{
	struct pt_transient_slot slots[PT_TRANSIENT_MAX];
	struct xgpu_vulkan_alias_heap *heap;
	struct pt_alias_plan plan;
	unsigned settings_gen;
	int env_enabled;
	int env_initialized;
	int realised_enabled;
	int realised;
	int dirty;
	uint32_t acquired_mask;
} pt_tpool;

static void pt_tpool_fill_desc(const struct pt_transient_slot *slot,
	struct xgpu_vulkan_image_description *desc)
{
	memset(desc, 0, sizeof(*desc));
	desc->type = XGPU_VULKAN_IMAGE_2D;
	desc->format = slot->format;
	desc->usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COMPUTE;
	desc->width = slot->width;
	desc->height = slot->height;
	desc->depth_or_layers = 1u;
	desc->levels = 1u;
}

static void pt_tpool_release_gpu_resources(void)
{
	for (uint32_t i = 0u; i < PT_TRANSIENT_MAX; ++i)
	{
		if (pt_tpool.slots[i].image)
		{
			xgpu_vulkan_lt2_image_free(pt_tpool.slots[i].image);
			pt_tpool.slots[i].image = NULL;
		}
		pt_tpool.slots[i].aliased = 0;
		pt_tpool.slots[i].alias_offset = 0u;
		pt_tpool.slots[i].req_size = 0u;
	}
	if (pt_tpool.heap)
	{
		xgpu_vulkan_alias_heap_destroy(pt_tpool.heap);
		pt_tpool.heap = NULL;
	}
	memset(&pt_tpool.plan, 0, sizeof(pt_tpool.plan));
	pt_tpool.realised = 0;
}

int pt_transient_pool_enabled(void)
{
	if (!pt_tpool.env_initialized || xgpu_vulkan_lt2_settings_fresh(&pt_tpool.settings_gen))
	{
		const char *env = getenv("HALO_PT_TRANSIENT_ALIAS");
		int enabled = (env && strcmp(env, "0") == 0) ? 0 : 1;

		if (pt_tpool.env_initialized && enabled != pt_tpool.env_enabled)
			pt_tpool.dirty = 1;
		pt_tpool.env_enabled = enabled;
		pt_tpool.env_initialized = 1;
	}
	return pt_tpool.env_enabled;
}

void pt_transient_pool_begin_frame(void)
{
	pt_tpool.acquired_mask = 0u;
	(void)pt_transient_pool_enabled();
}

void pt_transient_pool_reserve(uint32_t id, uint8_t format, uint32_t width, uint32_t height,
	uint32_t first_phase, uint32_t last_phase)
{
	struct pt_transient_slot *slot;

	if (id >= PT_TRANSIENT_MAX)
		return;
	if (width == 0u || height == 0u)
	{
		pt_transient_pool_unreserve(id);
		return;
	}
	if (first_phase > last_phase)
	{
		host_logf(HOST_LOG_WARN, "pt_transient_pool: ignoring invalid phase interval [%u, %u] for id %u",
			first_phase, last_phase, id);
		return;
	}
	slot = &pt_tpool.slots[id];
	if (slot->active &&
		slot->format == format &&
		slot->width == width &&
		slot->height == height &&
		slot->first_phase == first_phase &&
		slot->last_phase == last_phase)
		return;
	slot->active = 1;
	slot->format = format;
	slot->width = width;
	slot->height = height;
	slot->first_phase = first_phase;
	slot->last_phase = last_phase;
	pt_tpool.dirty = 1;
}

void pt_transient_pool_unreserve(uint32_t id)
{
	struct pt_transient_slot *slot;

	if (id >= PT_TRANSIENT_MAX)
		return;
	slot = &pt_tpool.slots[id];
	if (!slot->active && !slot->image)
		return;
	slot->active = 0;
	slot->width = 0u;
	slot->height = 0u;
	pt_tpool.dirty = 1;
}

int pt_transient_pool_realise(void)
{
	int enabled = pt_transient_pool_enabled();
	uint32_t active_count = 0u;

	if (!pt_tpool.dirty && pt_tpool.realised && pt_tpool.realised_enabled == enabled)
		return 1;

	pt_tpool_release_gpu_resources();

	for (uint32_t i = 0u; i < PT_TRANSIENT_MAX; ++i)
		if (pt_tpool.slots[i].active)
			active_count++;

	if (active_count == 0u)
	{
		pt_tpool.dirty = 0;
		pt_tpool.realised = 1;
		pt_tpool.realised_enabled = enabled;
		return 1;
	}

	if (enabled)
	{
		struct pt_alias_req reqs[PT_TRANSIENT_MAX];
		uint32_t req_slot_ids[PT_TRANSIENT_MAX];
		uint64_t offsets[PT_TRANSIENT_MAX];
		uint32_t req_count = 0u;
		uint32_t common_type_bits = ~0u;
		struct pt_alias_plan plan;
		int alias_ok = 1;

		memset(&plan, 0, sizeof(plan));
		for (uint32_t i = 0u; i < PT_TRANSIENT_MAX; ++i)
		{
			struct pt_transient_slot *slot = &pt_tpool.slots[i];
			struct xgpu_vulkan_image_description desc;
			uint64_t sz = 0u, align = 1u;
			uint32_t type_bits = 0u;
			int req_ded = 0;

			if (!slot->active)
				continue;
			pt_tpool_fill_desc(slot, &desc);
			if (xgpu_vulkan_image_query_alias_reqs(&desc, &sz, &align, &type_bits, &req_ded) &&
				!req_ded && sz > 0u && type_bits != 0u)
			{
				reqs[req_count].id = i;
				reqs[req_count].size = sz;
				reqs[req_count].alignment = align;
				reqs[req_count].first_phase = slot->first_phase;
				reqs[req_count].last_phase = slot->last_phase;
				req_slot_ids[req_count] = i;
				slot->req_size = sz;
				common_type_bits &= type_bits;
				req_count++;
			}
		}

		if (req_count > 0u && common_type_bits != 0u &&
			pt_alias_plan_compute(reqs, req_count, offsets, &plan) &&
			pt_alias_plan_verify(reqs, req_count, offsets, &plan) &&
			plan.total_aliased_bytes > 0u)
		{
			struct xgpu_vulkan_alias_heap *heap =
				xgpu_vulkan_alias_heap_create(plan.total_aliased_bytes, common_type_bits);

			if (heap)
			{
				pt_tpool.heap = heap;
				for (uint32_t k = 0u; k < req_count; ++k)
				{
					uint32_t id = req_slot_ids[k];
					struct pt_transient_slot *slot = &pt_tpool.slots[id];
					struct xgpu_vulkan_image_description desc;

					pt_tpool_fill_desc(slot, &desc);
					slot->image = xgpu_vulkan_image_create_aliased(&desc, heap, offsets[k]);
					if (!slot->image || !xgpu_vulkan_image_storage(slot->image))
					{
						alias_ok = 0;
						break;
					}
					slot->alias_offset = offsets[k];
					slot->aliased = 1;
				}
				if (alias_ok)
				{
					/* Any active slot with requiresDedicatedAllocation gets its own
					   unaliased image without preventing the remaining slots from aliasing. */
					uint64_t dedicated_bytes = 0u;
					uint32_t dedicated_count = 0u;
					int all_ok = 1;

					for (uint32_t i = 0u; i < PT_TRANSIENT_MAX; ++i)
					{
						struct pt_transient_slot *slot = &pt_tpool.slots[i];

						if (!slot->active || slot->image)
							continue;
						slot->image = xgpu_vulkan_lt2_image(NULL, slot->format, slot->width, slot->height);
						if (!slot->image || !xgpu_vulkan_image_storage(slot->image))
						{
							all_ok = 0;
							break;
						}
						slot->aliased = 0;
						dedicated_count++;
						dedicated_bytes += slot->req_size;
					}
					if (all_ok)
					{
						const double mb = 1024.0 * 1024.0;

						pt_tpool.plan = plan;
						pt_tpool.dirty = 0;
						pt_tpool.realised = 1;
						pt_tpool.realised_enabled = enabled;
						if (dedicated_count == 0u)
						{
							host_logf(HOST_LOG_INFO,
								"pt_transient_pool: %u images, %.2f MB aliased (was %.2f MB, saved %.2f MB)",
								req_count,
								(double)plan.total_aliased_bytes / mb,
								(double)plan.total_unaliased_bytes / mb,
								(double)plan.saved_bytes / mb);
						}
						else
						{
							host_logf(HOST_LOG_INFO,
								"pt_transient_pool: %u images, %.2f MB aliased (was %.2f MB, saved %.2f MB; +%u dedicated %.2f MB)",
								req_count,
								(double)plan.total_aliased_bytes / mb,
								(double)plan.total_unaliased_bytes / mb,
								(double)plan.saved_bytes / mb,
								dedicated_count,
								(double)dedicated_bytes / mb);
						}
						return 1;
					}
				}
				/* Cleanly tear down partial aliased allocations and fall back. */
				pt_tpool_release_gpu_resources();
			}
		}
	}

	/* Unaliased fallback (HALO_PT_TRANSIENT_ALIAS=0 or device/heap fallback). */
	{
		uint64_t fallback_bytes = 0u;
		int all_ok = 1;

		for (uint32_t i = 0u; i < PT_TRANSIENT_MAX; ++i)
		{
			struct pt_transient_slot *slot = &pt_tpool.slots[i];
			struct xgpu_vulkan_image_description desc;
			uint64_t sz = 0u;

			if (!slot->active)
				continue;
			pt_tpool_fill_desc(slot, &desc);
			if (xgpu_vulkan_image_query_alias_reqs(&desc, &sz, NULL, NULL, NULL))
				fallback_bytes += sz;
			slot->image = xgpu_vulkan_lt2_image(NULL, slot->format, slot->width, slot->height);
			slot->aliased = 0;
			slot->alias_offset = 0u;
			if (!slot->image || !xgpu_vulkan_image_storage(slot->image))
				all_ok = 0;
		}
		pt_tpool.dirty = 0;
		pt_tpool.realised = all_ok;
		pt_tpool.realised_enabled = enabled;
		host_logf(HOST_LOG_INFO,
			"pt_transient_pool: %u images, unaliased %s (%.2f MB)",
			active_count,
			enabled ? "fallback" : "mode (HALO_PT_TRANSIENT_ALIAS=0)",
			(double)fallback_bytes / (1024.0 * 1024.0));
		return all_ok;
	}
}

struct xgpu_vulkan_image *pt_transient_pool_get_image(uint32_t id)
{
	if (id >= PT_TRANSIENT_MAX || !pt_tpool.slots[id].active)
		return NULL;
	return pt_tpool.slots[id].image;
}

void pt_transient_pool_acquire_many(struct xgpu_vulkan_lt2_frame *frame,
	const uint32_t *ids, uint32_t count)
{
	struct xgpu_vulkan_image *imgs[PT_TRANSIENT_MAX];
	uint32_t n = 0u;

	if (!frame || !ids || !count)
		return;
	for (uint32_t i = 0u; i < count; ++i)
	{
		uint32_t id = ids[i];
		struct xgpu_vulkan_image *img;

		if (id >= PT_TRANSIENT_MAX)
			continue;
		img = pt_tpool.slots[id].image;
		if (!img || !pt_tpool.slots[id].aliased)
			continue;
		if (n < PT_TRANSIENT_MAX)
			imgs[n++] = img;
		pt_tpool.acquired_mask |= (1u << id);
	}
	if (n > 0u)
		xgpu_vulkan_lt2_alias_acquire_batch(frame, imgs, n);
}

void pt_transient_pool_acquire(struct xgpu_vulkan_lt2_frame *frame, uint32_t id)
{
	pt_transient_pool_acquire_many(frame, &id, 1u);
}

void pt_transient_pool_shutdown(void)
{
	pt_tpool_release_gpu_resources();
	memset(&pt_tpool, 0, sizeof(pt_tpool));
}

#endif /* !PT_TRANSIENT_POOL_PLANNER_ONLY */
