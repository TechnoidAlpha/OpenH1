/*
XGPU_VULKAN_PASSES.C

Visibility queries, dynamic rendering passes, covered-region tracking,
MSAA resolve in light, draw recording and descriptor caching, and the
replay ID buffer inspector (xgpu_vulkan_inspect_*).
*/

#include "xgpu_vulkan_internal.h"

/* ---------- queries */

/* The visibility tests' counts reach the game as OpenCE's OpenGL backend's
did: the counts of a frame's tests copied at the next frame's end (by the
GPU, after that frame's work) and read at the end of the frame after it, so
that the game, drawing frame k + 1, has frame k - 2's. Here they are written into the
game's slots at the end of frame k (the frame's queries waited for, which
they have long been): with the guest waiting for each frame's GPU work (as
a test of the same frames does), the game has the same counts in the same
frames as it had with OpenGL. */
XGPU_VK_HIDDEN void queries_publish(uint64_t last, int wait)
{
	/* the latest test of each slot, and its count so far */
	static uint64_t sums[XGPU_VULKAN_VISIBILITY_SLOTS];
	static float areas[XGPU_VULKAN_VISIBILITY_SLOTS];
	static uint32_t tests[XGPU_VULKAN_VISIBILITY_SLOTS];
	static uint8_t seen[XGPU_VULKAN_VISIBILITY_SLOTS];
	/* the game's number for the test each slot's count is of */
	static uint32_t numbers[XGPU_VULKAN_VISIBILITY_SLOTS];

	for (;;)
	{
		struct query_frame *frame = NULL;
		uint64_t *results = NULL;
		uint32_t query;
		int index;

		/* (the oldest frame's first: a slot's latest count wins) */
		for (index = 0; index < QUERY_FRAMES; index++)
		{
			struct query_frame *candidate = &vk.query_frames[index];

			if (candidate->in_use && candidate->serial && candidate->frame <= last &&
				(!frame || candidate->frame < frame->frame))
				frame = candidate;
		}
		if (!frame)
			return;
		if (!wait && !serial_passed(frame->serial))
			return;
		if (wait)
			serial_wait(frame->serial);
		memset(seen, 0, sizeof(seen));
		/* (in the order the tests were made: a slot tested twice in a frame
		has the later's count, a test of several queries their sum) */
		for (query = 0; query < frame->empty_count; query++)
		{
			uint16_t slot = frame->empty[query];

			if (slot < XGPU_VULKAN_VISIBILITY_SLOTS)
			{
				seen[slot] = 1;
				sums[slot] = 0;
				areas[slot] = 1.0f;
				tests[slot] = 0;
				numbers[slot] = frame->empty_numbers[query];
			}
		}
		if (frame->count)
		{
			results = malloc(frame->count * sizeof(*results));
			if (results && vkGetQueryPoolResults(vk.device, frame->pool, 0, frame->count, frame->count * sizeof(*results),
				results, sizeof(*results), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
			{
				for (query = 0; query < frame->count; query++)
				{
					uint16_t slot = frame->slots[query];

					if (slot >= XGPU_VULKAN_VISIBILITY_SLOTS)
						continue;
					if (!seen[slot] || tests[slot] != frame->tests[query])
					{
						sums[slot] = 0;
						tests[slot] = frame->tests[query];
						seen[slot] = 1;
					}
					sums[slot] += results[query];
					areas[slot] = frame->areas[query];
					numbers[slot] = frame->numbers[query];
				}
			}
			free(results);
			vkResetQueryPool(vk.device, frame->pool, 0, frame->count);
		}
		/* The shader counters are in test order: the last test of a slot
		wins, including a test whose count is zero. */
		for (query = 0; query < frame->counter_count; query++)
		{
			uint32_t slot = frame->counter_slots[query];
			uint32_t base = (uint32_t)(frame - vk.query_frames) * (XGPU_VULKAN_VISIBILITY_SLOTS + 1);

			if (slot >= XGPU_VULKAN_VISIBILITY_SLOTS)
				continue;
			seen[slot] = 1;
			sums[slot] = ((volatile uint32_t *)vk.samples->mapped)[base + query];
			areas[slot] = frame->counter_areas[query];
			numbers[slot] = frame->counter_numbers[query];
		}
		if (vk.visibility_output)
		{
			for (query = 0; query < XGPU_VULKAN_VISIBILITY_SLOTS; query++)
			{
				uint64_t count;

				if (!seen[query])
					continue;
				/* the count in the game's pixels (as OpenCE's OpenGL backend
				counted it) */
				count = areas[query] > 1.0f ? (uint64_t)((float)sums[query] / areas[query] + 0.5f) : sums[query];
				vk.visibility_output[query] = count < XGPU_VULKAN_VISIBILITY_MOST ? (uint32_t)count :
					XGPU_VULKAN_VISIBILITY_MOST;
				/* (the test's number after its count: xgpu_stream.h) */
				__atomic_store_n(&vk.visibility_output[XGPU_VULKAN_VISIBILITY_SLOTS + query], numbers[query],
					__ATOMIC_RELEASE);
			}
		}
		frame->count = 0;
		frame->empty_count = 0;
		frame->serial = 0;
		frame->in_use = 0;
	}
}

/* the frame being recorded's queries */
static struct query_frame *queries_current(void)
{
	int index;

	if (vk.queries)
		return vk.queries;
	for (;;)
	{
		for (index = 0; index < QUERY_FRAMES; index++)
		{
			if (!vk.query_frames[index].in_use)
			{
				vk.queries = &vk.query_frames[index];
				vk.queries->in_use = 1;
				vk.queries->serial = 0;
				vk.queries->frame = vk.frame;
				vk.queries->count = 0;
				vk.queries->empty_count = 0;
				vk.queries->counter_count = 0;
				memset((uint32_t *)vk.samples->mapped + index * (XGPU_VULKAN_VISIBILITY_SLOTS + 1), 0,
					(XGPU_VULKAN_VISIBILITY_SLOTS + 1) * sizeof(uint32_t));
				return vk.queries;
			}
		}
		/* (every pool in use: the oldest frame's counts written now) */
		{
			uint64_t oldest = 0;
			int found = 0;

			for (index = 0; index < QUERY_FRAMES; index++)
			{
				if (vk.query_frames[index].serial && (!found || vk.query_frames[index].frame < oldest))
				{
					oldest = vk.query_frames[index].frame;
					found = 1;
				}
			}
			if (!found)
				return NULL;
			queries_publish(oldest, 1);
		}
	}
}

/* a query of the current test begun (in a pass) */
static void test_query_begin(void)
{
	struct query_frame *frame;
	uint32_t views = vk.views ? vk.views : 1;
	uint32_t index;

	if (vk.sample_counting)
		return;
#ifdef VK_EXT_conditional_rendering
	if (vk.occ_query_open)
	{
		vkCmdEndQuery(vk.pass_commands, vk.occ_query_pool, vk.occ_query_index);
		vk.occ_query_open = 0;
		vk.occ_query_valid = 0;
		vk.occ_query_copied = 0;
	}
#endif
	frame = queries_current();
	if (!frame || frame->count + views > QUERIES_A_FRAME || vk.test_query_count >= 64)
		return;
	for (index = 0; index < views; index++)
	{
		frame->slots[frame->count + index] = 0xffff;
		frame->areas[frame->count + index] = 1.0f;
		frame->tests[frame->count + index] = vk.test_number;
	}
	vk.test_query_widths[vk.test_query_count] = (uint8_t)views;
	vk.test_queries[vk.test_query_count++] = frame->count;
	vkCmdBeginQuery(vk.pass_commands, frame->pool, frame->count, VK_QUERY_CONTROL_PRECISE_BIT);
	frame->count += views;
	vk.test_query_open = 1;
}

static void test_query_end(void)
{
	if (!vk.test_query_open)
		return;
	vkCmdEndQuery(vk.pass_commands, vk.queries->pool, vk.test_queries[vk.test_query_count - 1]);
	vk.test_query_open = 0;
}

void xgpu_vulkan_visibility_count_samples(int enabled)
{
	vk.sample_counting = enabled && vk.capabilities.fragment_stores;
}

uint32_t xgpu_vulkan_visibility_counter(void)
{
	struct query_frame *frame = vk.queries;

	if (!frame)
		return 0;
	return (uint32_t)(frame - vk.query_frames) * (XGPU_VULKAN_VISIBILITY_SLOTS + 1) + frame->counter_count;
}

int64_t xgpu_vulkan_visibility_counter_take(uint32_t slot, uint32_t number)
{
	struct query_frame *frame = slot < XGPU_VULKAN_VISIBILITY_SLOTS ? queries_current() : NULL;
	uint32_t word;

	if (!frame || !vk.samples || frame->counter_count >= XGPU_VULKAN_VISIBILITY_SLOTS)
		return -1;
	word = (uint32_t)(frame - vk.query_frames) * (XGPU_VULKAN_VISIBILITY_SLOTS + 1) + frame->counter_count;
	frame->counter_slots[frame->counter_count] = (uint16_t)slot;
	frame->counter_numbers[frame->counter_count] = number;
	frame->counter_areas[frame->counter_count++] = 1.0f;
	return (int64_t)word;
}

struct xgpu_vulkan_buffer *xgpu_vulkan_visibility_counts(void)
{
	return vk.samples;
}

void xgpu_vulkan_visibility_begin(void)
{
	vk.test_active = 1;
	vk.test_number++;
	vk.test_query_count = 0;
	vk.test_query_open = 0;
	if (vk.sample_counting)
		queries_current();
	else if (vk.pass_active)
		test_query_begin();
}

void xgpu_vulkan_visibility_end(uint32_t slot, float area, uint32_t number)
{
	uint32_t index;

	if (!vk.test_active)
		return;
	if (vk.sample_counting)
	{
		struct query_frame *frame = vk.queries;

		if (frame && frame->counter_count < XGPU_VULKAN_VISIBILITY_SLOTS)
		{
			frame->counter_slots[frame->counter_count] = (uint16_t)slot;
			frame->counter_numbers[frame->counter_count] = number;
			frame->counter_areas[frame->counter_count++] = area;
		}
		vk.test_active = 0;
		return;
	}
	test_query_end();
	/* (a test that drew in no pass: its slot's count is 0, as a query
	that counted nothing) */
	if (!vk.test_query_count)
	{
		struct query_frame *frame = queries_current();

		if (frame && frame->empty_count < QUERIES_A_FRAME)
		{
			frame->empty_numbers[frame->empty_count] = number;
			frame->empty[frame->empty_count++] = (uint16_t)slot;
		}
		vk.test_active = 0;
		return;
	}
	for (index = 0; index < vk.test_query_count; index++)
	{
		uint32_t view;

		for (view = 0; view < vk.test_query_widths[index]; view++)
		{
			vk.queries->slots[vk.test_queries[index] + view] = (uint16_t)slot;
			vk.queries->areas[vk.test_queries[index] + view] = area;
			vk.queries->numbers[vk.test_queries[index] + view] = number;
		}
	}
	vk.test_active = 0;
	vk.test_query_count = 0;
}

void xgpu_vulkan_set_visibility_output(volatile uint32_t *counts)
{
	vk.visibility_output = counts;
}


/* ---------- passes */

XGPU_VK_HIDDEN VkImageView attachment_view(struct xgpu_vulkan_image *image, uint32_t layer, uint32_t views)
{
	uint32_t layers = image->description.type == XGPU_VULKAN_IMAGE_2D_ARRAY ? image->description.depth_or_layers : 1;
	uint32_t index, count = layers * 4;

	if (!views || views > 4 || layer >= layers || views > layers - layer)
		return VK_NULL_HANDLE;
	index = layer * 4 + views - 1;
	if (count > image->attachment_count)
	{
		VkImageView *grown = realloc(image->attachments, count * sizeof(*grown));

		if (!grown)
			return VK_NULL_HANDLE;
		memset(grown + image->attachment_count, 0, (count - image->attachment_count) * sizeof(*grown));
		image->attachments = grown;
		image->attachment_count = count;
	}
	if (!image->attachments[index])
		image->attachments[index] = view_make(image, views > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D,
			layer, views, 0);
	return image->attachments[index];
}

/* an attachment of a pass over this area is the whole of its image: all of
it, each of its layers */
static int attachment_whole(const struct xgpu_vulkan_image *image, const VkRect2D *area)
{
	uint32_t layers = image->description.type == XGPU_VULKAN_IMAGE_2D_ARRAY && image->description.depth_or_layers ?
		image->description.depth_or_layers : 1;

	return !area->offset.x && !area->offset.y && area->extent.width == image->description.width &&
		area->extent.height == image->description.height && !vk.layer && vk.views >= layers;
}

/* With discards: the pass begun as a segment of its own, its draws
recorded into a secondary command buffer that inherits its formats, its
rendering made with its stores at the submission (segments_play) */
static void pass_segment_begin(const VkRenderingInfo *rendering)
{
	struct segment *segment = segment_add();
	uint32_t index = vk.segment_count - 1;
	VkCommandBufferInheritanceRenderingInfo inheritance;
	VkFormat color_formats[1 + XGPU_VULKAN_EXTRA_TARGETS];
	struct xgpu_vulkan_image *sized = vk.color ? vk.color : vk.depth;
	uint32_t extra;

	segment->pass = 1;
	segment->owner = vk.pass_owner;
	segment->category = vk.pass_category;
	segment->area = rendering->renderArea;
	segment->view_mask = rendering->viewMask;
	segment->layer = vk.layer;
	segment->views = vk.views;
	memset(&inheritance, 0, sizeof(inheritance));
	inheritance.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDERING_INFO;
	inheritance.viewMask = rendering->viewMask;
	inheritance.rasterizationSamples = sized->description.samples > 1 ?
		(VkSampleCountFlagBits)sized->description.samples : VK_SAMPLE_COUNT_1_BIT;
	if (rendering->colorAttachmentCount)
	{
		const VkRenderingAttachmentInfo *color = &rendering->pColorAttachments[0];

		segment->color.image = vk.color;
		segment->color.info = *color;
		color_formats[0] = vk.color->format;
		inheritance.colorAttachmentCount = 1;
		inheritance.pColorAttachmentFormats = color_formats;
		attachment_use(index, 0, vk.color, 1,
			(color->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR || color->loadOp == VK_ATTACHMENT_LOAD_OP_DONT_CARE) &&
			attachment_whole(vk.color, &rendering->renderArea));
		/* (the extra attachments, display.temporal_aa's motion first, loaded
		and stored) */
		for (extra = 0; extra + 1 < rendering->colorAttachmentCount; extra++)
		{
			const VkRenderingAttachmentInfo *ex = &rendering->pColorAttachments[1 + extra];

			segment->extras[extra].image = vk.extras[extra];
			segment->extras[extra].info = *ex;
			color_formats[1 + extra] = vk.extras[extra]->format;
			attachment_use(index, 2 + (int)extra, vk.extras[extra], 1,
				(ex->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR || ex->loadOp == VK_ATTACHMENT_LOAD_OP_DONT_CARE) &&
				attachment_whole(vk.extras[extra], &rendering->renderArea));
		}
		segment->extra_count = extra;
		inheritance.colorAttachmentCount = 1 + extra;
	}
	if (rendering->pDepthAttachment)
	{
		int whole = attachment_whole(vk.depth, &rendering->renderArea);
		int d_clear = rendering->pDepthAttachment->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR ||
			rendering->pDepthAttachment->loadOp == VK_ATTACHMENT_LOAD_OP_DONT_CARE;
		int s_clear = rendering->pStencilAttachment->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR ||
			rendering->pStencilAttachment->loadOp == VK_ATTACHMENT_LOAD_OP_DONT_CARE;

		segment->depth.image = vk.depth;
		segment->depth.info = *rendering->pDepthAttachment;
		segment->depth.stencil_load = rendering->pStencilAttachment->loadOp;
		inheritance.depthAttachmentFormat = inheritance.stencilAttachmentFormat = vk.depth->format;
		attachment_use(index, 1, vk.depth, 3, !whole ? 0 : (d_clear | (s_clear << 1)));
	}
	aside_pass(index, segment);
	segment->commands = vk.soft_passes ? soft_begin() : secondary_begin(&inheritance);
	vk.pass_commands = segment->commands;
	/* (a secondary command buffer begins with no state bound, and a list is
	played after other passes' commands) */
	vk.bound_pipeline = VK_NULL_HANDLE;
	memset(&vk.bound, 0, sizeof(vk.bound));
	vk.pushed_textures_valid = 0;
}

/* ---------- a pass kept to the part of its target it covers

A tile-based GPU clears, draws and stores a pass tile by tile over the
pass's area, the whole target's if no one says less: the shadow atlas, 1024
by 256 for one caster's 128 by 128, cost a Raspberry Pi 5 more than the
caster. A pass that begins with a clear of XGPU_VULKAN_CLEAR_ALONE needs
nothing of its target outside what it clears and draws: with discards (the
pass's rendering made at the submission) its area is the box about those,
out to the tiles' edges. And a rectangle cleared in such a pass to the
colour its own clear left there, undrawn since, is cleared already: no
clear in the pass, for which Broadcom's driver makes a pipeline each time
and destroys it with the frame's commands (the atlas's cells: the
rectangles drawn are kept each apart, as a box about them all meets the
cells between them, PASS_CLEAR_DRAWN). */

/* the largest tiles of the GPUs with tiles: an area whose edges are theirs
is cleared and stored whole tiles at a time (Broadcom's V3D loads the tiles
an area cuts) */
#define PASS_AREA_TILE 64

/* a rectangle added to a box (none yet: its right not past its left); an
empty rectangle adds nothing */
static void box_add(int32_t box[4], int32_t left, int32_t top, int32_t right, int32_t bottom)
{
	if (right <= left || bottom <= top)
		return;
	if (box[2] <= box[0])
	{
		box[0] = left;
		box[1] = top;
		box[2] = right;
		box[3] = bottom;
		return;
	}
	if (left < box[0])
		box[0] = left;
	if (top < box[1])
		box[1] = top;
	if (right > box[2])
		box[2] = right;
	if (bottom > box[3])
		box[3] = bottom;
}

/* the pass draws, or clears again, a rectangle of its targets */
static void pass_clear_drawn(int32_t left, int32_t top, int32_t right, int32_t bottom)
{
	uint32_t index;

	if (!vk.pass_clear.active || right <= left || bottom <= top)
		return;
	box_add(vk.pass_clear.covered, left, top, right, bottom);
	/* (the last first: a model's draws have one scissor) */
	for (index = vk.pass_clear.drawn_count; index-- > 0;)
	{
		const int32_t *drawn = vk.pass_clear.drawn[index];

		if (left >= drawn[0] && top >= drawn[1] && right <= drawn[2] && bottom <= drawn[3])
			return;
	}
	if (vk.pass_clear.drawn_count < PASS_CLEAR_DRAWN)
	{
		int32_t *drawn = vk.pass_clear.drawn[vk.pass_clear.drawn_count++];

		drawn[0] = left;
		drawn[1] = top;
		drawn[2] = right;
		drawn[3] = bottom;
	}
	else
	{
		box_add(vk.pass_clear.drawn_rest, left, top, right, bottom);
	}
}

static int box_meets(const int32_t box[4], int32_t left, int32_t top, int32_t right, int32_t bottom)
{
	return box[2] > box[0] && left < box[2] && right > box[0] && top < box[3] && bottom > box[1];
}

/* whether the pass's own clear left the rectangle as a clear of all the
colour's channels to color would: it is noted as covered */
static int pass_clear_left(const float color[4], int32_t left, int32_t top, int32_t right, int32_t bottom)
{
	uint32_t index;

	if (!vk.pass_clear.active || memcmp(color, vk.pass_clear.color, sizeof(vk.pass_clear.color)))
		return 0;
	if (box_meets(vk.pass_clear.drawn_rest, left, top, right, bottom))
		return 0;
	for (index = 0; index < vk.pass_clear.drawn_count; index++)
	{
		if (box_meets(vk.pass_clear.drawn[index], left, top, right, bottom))
			return 0;
	}
	box_add(vk.pass_clear.covered, left, top, right, bottom);
	return 1;
}

/* the pass ends: kept to what it covered (with discards: its segment's
area, which every rectangle it drew or cleared is inside) */
static void pass_clear_end(void)
{
	const int32_t *covered = vk.pass_clear.covered;

	if (vk.pass_clear.active && vk.deferred && covered[2] > covered[0] &&
		vk.pass_clear.segment < vk.segment_count)
	{
		VkRect2D *area = &vk.segments[vk.pass_clear.segment].area;
		int32_t left = covered[0] / PASS_AREA_TILE * PASS_AREA_TILE, top = covered[1] / PASS_AREA_TILE * PASS_AREA_TILE;
		int32_t right = (covered[2] + PASS_AREA_TILE - 1) / PASS_AREA_TILE * PASS_AREA_TILE;
		int32_t bottom = (covered[3] + PASS_AREA_TILE - 1) / PASS_AREA_TILE * PASS_AREA_TILE;

		if (right > (int32_t)vk.pass_width)
			right = (int32_t)vk.pass_width;
		if (bottom > (int32_t)vk.pass_height)
			bottom = (int32_t)vk.pass_height;
		area->offset.x = left;
		area->offset.y = top;
		area->extent.width = (uint32_t)(right - left);
		area->extent.height = (uint32_t)(bottom - top);
	}
	vk.pass_clear.active = 0;
}

/* Wave 21C: one-shot attachment load/store hints consumed by the next pass_begin()
and cleared on target switches so hints can never leak across unrelated passes. */
enum
{
	XGPU_VK_HINT_COLOR_DONT_CARE   = 1u << 0,
	XGPU_VK_HINT_DEPTH_DONT_CARE   = 1u << 1,
	XGPU_VK_HINT_STENCIL_DONT_CARE = 1u << 2,
	XGPU_VK_HINT_DEPTH_READ_ONLY   = 1u << 3,
	XGPU_VK_HINT_DEPTH_DISCARD     = 1u << 4,
	XGPU_VK_HINT_CLEAR_EXTRA_2     = 1u << 5,
	XGPU_VK_HINT_EXTRA_1_NONE      = 1u << 6,
	XGPU_VK_HINT_STENCIL_NONE      = 1u << 7,
	XGPU_VK_HINT_DEPTH_SAMPLE_RO   = 1u << 8,
};

static uint32_t next_pass_hints;
static int readonly_depth_env = -1;
static struct xgpu_vulkan_image *pass_depth_ro_image;
static const struct xgpu_vulkan_image *last_texture_ro_depth;
static const struct xgpu_vulkan_image *pushed_texture_ro_depth;

/* HALO_VULKAN_READONLY_DEPTH (default ON = 1): transition single-sampled depth
attachments to VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL during passes
that test and sample depth without writing depth or stencil, eliminating
per-frame full-res depth copies while satisfying driver HTILE/HiZ decompression
requirements (fixes #1247 without vkCmdCopyImage). Set to 0 to fall back to
target_depth_sampled() copies. */
static int readonly_depth_enabled(void)
{
	if (readonly_depth_env < 0)
	{
		const char *env = getenv("HALO_VULKAN_READONLY_DEPTH");

		readonly_depth_env = (!env || !*env || strcmp(env, "0") != 0) ? 1 : 0;
	}
	return readonly_depth_env;
}

int xgpu_vulkan_readonly_depth_active(void)
{
	return readonly_depth_enabled() && !vk.deferred;
}

static void pass_depth_layout_transition(VkCommandBuffer commands, struct xgpu_vulkan_image *image,
	VkImageLayout old_layout, VkImageLayout new_layout)
{
	VkImageMemoryBarrier barrier_info;
	VkPipelineStageFlags src_stages, dst_stages;

	memset(&barrier_info, 0, sizeof(barrier_info));
	barrier_info.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier_info.oldLayout = old_layout;
	barrier_info.newLayout = new_layout;
	barrier_info.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier_info.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier_info.image = image->image;
	barrier_info.subresourceRange.aspectMask = image->aspect;
	barrier_info.subresourceRange.baseMipLevel = 0;
	barrier_info.subresourceRange.levelCount = image->description.levels ? image->description.levels : 1u;
	barrier_info.subresourceRange.baseArrayLayer = 0;
	barrier_info.subresourceRange.layerCount = image->description.depth_or_layers ? image->description.depth_or_layers : 1u;
	if (new_layout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL)
	{
		src_stages = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |
			VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
		dst_stages = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |
			VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
		barrier_info.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
			VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT;
		barrier_info.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
	}
	else
	{
		src_stages = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |
			VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
		dst_stages = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |
			VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
		barrier_info.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
		barrier_info.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
			VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT |
			VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
	}
	vkCmdPipelineBarrier(commands, src_stages, dst_stages, 0, 0, NULL, 0, NULL, 1, &barrier_info);
}

void xgpu_vulkan_pass_next_hint(uint32_t hints)
{
	if (!vk.pass_active)
		next_pass_hints |= hints;
}

void xgpu_vulkan_clear_color_image_direct(struct xgpu_vulkan_image *image, const float color[4])
{
	VkCommandBuffer commands;
	VkClearColorValue clear_val;
	VkImageSubresourceRange range;
	uint32_t layers;

	if (!image || !(image->aspect & VK_IMAGE_ASPECT_COLOR_BIT))
		return;
	memset(&clear_val, 0, sizeof(clear_val));
	if (color)
	{
		if (image->description.format == XGPU_VULKAN_FORMAT_RGBA32_UINT ||
			image->description.format == XGPU_VULKAN_FORMAT_RG32_UINT)
		{
			clear_val.uint32[0] = (uint32_t)color[0];
			clear_val.uint32[1] = (uint32_t)color[1];
			clear_val.uint32[2] = (uint32_t)color[2];
			clear_val.uint32[3] = (uint32_t)color[3];
		}
		else
		{
			memcpy(clear_val.float32, color, sizeof(clear_val.float32));
		}
	}
	layers = image->description.type == XGPU_VULKAN_IMAGE_2D_ARRAY && image->description.depth_or_layers ?
		image->description.depth_or_layers : 1u;
	memset(&range, 0, sizeof(range));
	range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	range.baseMipLevel = 0;
	range.levelCount = image->description.levels ? image->description.levels : 1u;
	range.baseArrayLayer = 0;
	range.layerCount = layers;
	commands = main_commands();
	image->used = vk.serial;
	image_use(image);
	barrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
		VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
	vkCmdClearColorImage(commands, image->image, VK_IMAGE_LAYOUT_GENERAL, &clear_val, 1, &range);
	barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
		VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
}

void xgpu_vulkan_clear_depth_image_direct(struct xgpu_vulkan_image *image, int clear_depth, float depth,
	int clear_stencil, uint32_t stencil)
{
	VkCommandBuffer commands;
	VkClearDepthStencilValue clear_val;
	VkImageSubresourceRange range;
	VkImageAspectFlags aspect;
	uint32_t layers;

	if (!image || (!clear_depth && !clear_stencil))
		return;
	aspect = ((clear_depth ? VK_IMAGE_ASPECT_DEPTH_BIT : 0u) |
		(clear_stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0u)) & image->aspect;
	if (!aspect)
		return;
	if (XGPU_VULKAN_REVERSED_DEPTH)
		depth = 1.0f - depth;
	clear_val.depth = depth;
	clear_val.stencil = stencil & 0xffu;
	layers = image->description.type == XGPU_VULKAN_IMAGE_2D_ARRAY && image->description.depth_or_layers ?
		image->description.depth_or_layers : 1u;
	memset(&range, 0, sizeof(range));
	range.aspectMask = aspect;
	range.baseMipLevel = 0;
	range.levelCount = image->description.levels ? image->description.levels : 1u;
	range.baseArrayLayer = 0;
	range.layerCount = layers;
	commands = main_commands();
	image->used = vk.serial;
	image_use(image);
	barrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
		VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
	vkCmdClearDepthStencilImage(commands, image->image, VK_IMAGE_LAYOUT_GENERAL, &clear_val, 1, &range);
	barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
		VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
}

/* the pass drawing into the bound targets, begun */
static int pass_begin(uint32_t clear_parts, const float clear_color[4], float clear_depth, uint32_t clear_stencil)
{
	VkRenderingAttachmentInfo colors[1 + XGPU_VULKAN_EXTRA_TARGETS], depth, stencil;
	VkRenderingInfo rendering;
	struct xgpu_vulkan_image *size_of = vk.color ? vk.color : vk.depth;
	uint32_t hints;
	int depth_ro_layout = 0;

	if (vk.pass_active)
		return 1;
	if (!size_of)
		return 0;
	hints = next_pass_hints;
	next_pass_hints = 0;
	recording_begin();
	/* (a piece of outside work kept open by its maker ended first: its
	barrier before the pass, as the pass's draws may read what it wrote) */
	if (vk.outside_close)
	{
		void (*close)(void) = vk.outside_close;

		vk.outside_close = NULL;
		close();
	}
	memset(&rendering, 0, sizeof(rendering));
	rendering.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
	rendering.renderArea.extent.width = size_of->description.width;
	rendering.renderArea.extent.height = size_of->description.height;
	rendering.layerCount = 1;
	rendering.viewMask = vk.views > 1 ? (1u << vk.views) - 1 : 0;
	if (vk.color)
	{
		memset(&colors[0], 0, sizeof(colors[0]));
		colors[0].sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
		colors[0].imageView = attachment_view(vk.color, vk.layer, vk.views);
		colors[0].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		if (!colors[0].imageView)
			return 0;
		colors[0].loadOp = (clear_parts & XGPU_VULKAN_CLEAR_COLOR) ? VK_ATTACHMENT_LOAD_OP_CLEAR :
			((hints & XGPU_VK_HINT_COLOR_DONT_CARE) ? VK_ATTACHMENT_LOAD_OP_DONT_CARE : VK_ATTACHMENT_LOAD_OP_LOAD);
		if (clear_parts & XGPU_VULKAN_CLEAR_COLOR)
			memcpy(colors[0].clearValue.color.float32, clear_color, sizeof(colors[0].clearValue.color.float32));
		colors[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
		rendering.colorAttachmentCount = 1;
		rendering.pColorAttachments = colors;
		vk.color->used = vk.serial;
		/* (the extra attachments, display.temporal_aa's motion first, where
		the colour is the image they were set with:
		xgpu_vulkan_set_extra_targets) */
		if (xgpu_vulkan_motion_bound())
		{
			uint32_t extra;

			for (extra = 0; extra < vk.extra_count; extra++)
			{
				VkRenderingAttachmentInfo *info = &colors[1 + extra];

				memset(info, 0, sizeof(*info));
				info->sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
				info->imageView = attachment_view(vk.extras[extra], 0, 1);
				info->imageLayout = VK_IMAGE_LAYOUT_GENERAL;
				int skip_this = (clear_parts & XGPU_VULKAN_CLEAR_SKIP_LAST_EXTRA) && extra + 1 == vk.extra_count;
				int clear_extra_2 = (extra == 2) && (hints & XGPU_VK_HINT_CLEAR_EXTRA_2);
				info->loadOp = (((clear_parts & XGPU_VULKAN_CLEAR_EXTRAS) && !skip_this) || clear_extra_2) ?
					VK_ATTACHMENT_LOAD_OP_CLEAR :
					(skip_this ? VK_ATTACHMENT_LOAD_OP_DONT_CARE : VK_ATTACHMENT_LOAD_OP_LOAD);
				if ((clear_parts & XGPU_VULKAN_CLEAR_EXTRAS) && !skip_this)
					memcpy(info->clearValue.color.float32, clear_color, sizeof(info->clearValue.color.float32));
				info->storeOp = (extra == 1 && (hints & XGPU_VK_HINT_EXTRA_1_NONE)) ?
					VK_ATTACHMENT_STORE_OP_NONE : VK_ATTACHMENT_STORE_OP_STORE;
				if (!info->imageView)
					break;
				vk.extras[extra]->used = vk.serial;
			}
			/* (all of them or none: the draws' pipelines name them all) */
			rendering.colorAttachmentCount = extra == vk.extra_count ? 1 + extra : 1;
		}
		if (vk.depth && (vk.depth->description.width < rendering.renderArea.extent.width ||
			vk.depth->description.height < rendering.renderArea.extent.height))
		{
			rendering.renderArea.extent.width = vk.depth->description.width < rendering.renderArea.extent.width ?
				vk.depth->description.width : rendering.renderArea.extent.width;
			rendering.renderArea.extent.height = vk.depth->description.height < rendering.renderArea.extent.height ?
				vk.depth->description.height : rendering.renderArea.extent.height;
		}
	}
	if (vk.depth)
	{
		depth_ro_layout = vk.pass_reads_depth && !vk.deferred && readonly_depth_enabled() &&
			vk.depth->description.samples <= 1 && !(clear_parts & (XGPU_VULKAN_CLEAR_DEPTH | XGPU_VULKAN_CLEAR_STENCIL));
		memset(&depth, 0, sizeof(depth));
		depth.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
		depth.imageView = attachment_view(vk.depth, vk.layer, vk.views);
		depth.imageLayout = depth_ro_layout ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL;
		if (!depth.imageView)
			return 0;
		depth.clearValue.depthStencil.depth = clear_depth;
		depth.clearValue.depthStencil.stencil = clear_stencil & 0xff;
		if (depth_ro_layout)
		{
			depth.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
			depth.storeOp = VK_ATTACHMENT_STORE_OP_NONE;
			stencil = depth;
		}
		else if ((hints & XGPU_VK_HINT_DEPTH_DISCARD) && !vk.pass_reads_depth)
		{
			depth.loadOp = (clear_parts & XGPU_VULKAN_CLEAR_DEPTH) ?
				VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
			depth.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
			stencil = depth;
			stencil.loadOp = (clear_parts & XGPU_VULKAN_CLEAR_STENCIL) ?
				VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
		}
		else
		{
			depth.loadOp = (clear_parts & XGPU_VULKAN_CLEAR_DEPTH) ? VK_ATTACHMENT_LOAD_OP_CLEAR :
				((hints & XGPU_VK_HINT_DEPTH_DONT_CARE) && !vk.pass_reads_depth ? VK_ATTACHMENT_LOAD_OP_DONT_CARE :
				VK_ATTACHMENT_LOAD_OP_LOAD);
			depth.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
			/* (a pass that samples its depth or only tests it writes none of it:
			nothing to store, which a tiler would write back to memory again) */
			if (vk.pass_reads_depth || (hints & XGPU_VK_HINT_DEPTH_READ_ONLY))
				depth.storeOp = VK_ATTACHMENT_STORE_OP_NONE;
			stencil = depth;
			stencil.loadOp = (clear_parts & XGPU_VULKAN_CLEAR_STENCIL) ? VK_ATTACHMENT_LOAD_OP_CLEAR :
				((hints & XGPU_VK_HINT_STENCIL_DONT_CARE) && !vk.pass_reads_depth ? VK_ATTACHMENT_LOAD_OP_DONT_CARE :
				VK_ATTACHMENT_LOAD_OP_LOAD);
			if (hints & (XGPU_VK_HINT_DEPTH_READ_ONLY | XGPU_VK_HINT_STENCIL_NONE))
				stencil.storeOp = VK_ATTACHMENT_STORE_OP_NONE;
		}
		/* (a stencil alone: XGPU_VULKAN_FORMAT_S8) */
		rendering.pDepthAttachment = vk.depth->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? &depth : NULL;
		rendering.pStencilAttachment = &stencil;
		vk.depth->used = vk.serial;
	}
	if (vk.color)
	{
		vk.statistics.attachment_clears += colors[0].loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR;
		vk.statistics.attachment_loads += colors[0].loadOp == VK_ATTACHMENT_LOAD_OP_LOAD;
	}
	if (vk.depth)
	{
		vk.statistics.attachment_clears += (depth.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) +
			(stencil.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR);
		vk.statistics.attachment_loads += (depth.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD) +
			(stencil.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD);
	}
	if (vk.deferred)
	{
		pass_segment_begin(&rendering);
		kt_pass_begin(vk.pass_commands);
	}
	else
	{
		/* (the pass's state as a segment's, for its timestamp's label; the
		state bound before it stays bound in the main command buffer) */
		direct_outside_mark();
		kt_pass_begin(vk.slot->main);
		memset(&vk.direct_pass, 0, sizeof(vk.direct_pass));
		vk.direct_pass.pass = 1;
		vk.direct_pass.owner = vk.pass_owner;
		vk.direct_pass.category = vk.pass_category;
		vk.direct_pass.area = rendering.renderArea;
		vk.direct_pass.color.image = rendering.colorAttachmentCount ? vk.color : NULL;
		vk.direct_pass.depth.image = rendering.pDepthAttachment ? vk.depth : NULL;
		if (depth_ro_layout)
		{
			pass_depth_layout_transition(vk.slot->main, vk.depth, VK_IMAGE_LAYOUT_GENERAL,
				VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
			pass_depth_ro_image = vk.depth;
		}
		vkCmdBeginRendering(vk.slot->main, &rendering);
		vk.pass_commands = vk.slot->main;
	}
	vk.pass_active = 1;
	vk.outside_work++;
	vk.pass_width = rendering.renderArea.extent.width;
	vk.pass_height = rendering.renderArea.extent.height;
	vk.statistics.passes++;
	vk.passes_recorded++;
	vk.vertex_barrier_unused = 0;
	if (vk.test_active)
		test_query_begin();
	vk.pass_motion = rendering.colorAttachmentCount > 1;
	return 1;
}

/* display.hdr: the writes of the interlocked draws drawn since the last
barrier (their storage image's) seen by what comes after them in the pass,
as the colour attachment's writes, and by what follows the pass as its
writes are: one barrier after a run of interlocked draws, and none between
them (draw_body) */
static void color_stores_seen(VkCommandBuffer commands)
{
	VkMemoryBarrier stored;

	if (!vk.color_stored)
		return;
	memset(&stored, 0, sizeof(stored));
	stored.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	stored.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
	stored.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
		VK_ACCESS_INPUT_ATTACHMENT_READ_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
	vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
		VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_DEPENDENCY_BY_REGION_BIT, 1, &stored, 0, NULL, 0, NULL);
	vk.color_stored = 0;
}

static void pass_end_body(void)
{
	if (!vk.pass_active)
		return;
	pass_clear_end();
	color_stores_seen(vk.pass_commands);
	test_query_end();
#ifdef VK_EXT_conditional_rendering
	/* Pass-split safety: if a render pass closes unexpectedly while a Phase 1
	occlusion predicate query is still open, close the query inside the pass and
	invalidate the predicate so Phase 2 falls back cleanly to unconditional execution. */
	if (vk.occ_query_open)
	{
		vkCmdEndQuery(vk.pass_commands, vk.occ_query_pool, vk.occ_query_index);
		vk.occ_query_open = 0;
		vk.occ_query_valid = 0;
		vk.occ_query_copied = 0;
	}
#endif
	/* (with discards, the pass's draws ended: its rendering, and the
	barrier after it, are made at the submission, segments_play) */
	if (vk.deferred)
	{
		kt_pass_end();
		if (!soft_of(vk.pass_commands))
			check(vkEndCommandBuffer(vk.pass_commands), "vkEndCommandBuffer (pass)");
	}
	else
	{
		vkCmdEndRendering(vk.slot->main);
		if (pass_depth_ro_image)
		{
			pass_depth_layout_transition(vk.slot->main, pass_depth_ro_image,
				VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
			pass_depth_ro_image = NULL;
		}
#ifdef VK_EXT_conditional_rendering
		/* Resolve a cleanly closed Phase 1 occlusion query into its device-local
		predicate buffer right after vkCmdEndRendering (strictly outside any pass),
		so Phase 2 predication works even if an async-stage wait or image copy
		submits this command buffer before xgpu_vulkan_conditional_begin(). */
		if (vk.occ_query_valid && !vk.occ_query_copied && !vk.occ_query_open &&
			vk.occ_query_serial == vk.serial && vk.slot && vk.occ_query_pool && vk.occ_query_buffer)
		{
			vkCmdCopyQueryPoolResults(vk.slot->main, vk.occ_query_pool, vk.occ_query_index, 1u,
				vk.occ_query_buffer, (VkDeviceSize)vk.occ_query_index * 4u, 4u,
				VK_QUERY_RESULT_WAIT_BIT);
			vk.occ_query_copied = 1;
		}
#endif
		pass_barrier(vk.slot->main);
		pass_times_mark_segment(vk.slot->main, &vk.direct_pass, 0);
		timing_mark(vk.slot->main, &vk.direct_pass, 0, 0);
	}
	vk.pass_active = 0;
	vk.pass_motion = 0;
	vk.pass_reads_depth = 0;
}

XGPU_VK_HIDDEN void pass_end_from(const char *caller)
{
	if (vk.pass_active && !vk.deferred)
		vk.direct_pass.ended_by = caller;
	else if (vk.pass_active && vk.segment_count && vk.segments[vk.segment_count - 1].pass)
		vk.segments[vk.segment_count - 1].ended_by = caller;
	pass_end_body();
}

/* ---------- hardware occlusion predication (VK_EXT_conditional_rendering) */

uint32_t xgpu_vulkan_occlusion_predicate_begin(void)
{
#ifdef VK_EXT_conditional_rendering
	uint32_t idx;

	if (!vk.conditional_rendering || vk.deferred || vk.test_active || vk.views > 1 ||
		vk.occ_query_open || vk.conditional_open)
		return 0;
	vk.occ_query_valid = 0;
	vk.occ_query_copied = 0;
	/* Ensure a live graphics render pass is open (also runs recording_begin(),
	which waits for prior GPU work on vk.slot before we reset vk.slot->occ_pool). */
	if (!vk.pass_active && !pass_begin(0, NULL, 0.0f, 0))
		return 0;
	if (!vk.slot || !vk.slot->occ_pool || !vk.slot->occ_buffer || vk.pass_commands != vk.slot->main)
		return 0;
	if (vk.slot->occ_reset_serial != vk.serial)
	{
		/* If a later submission read this slot's predicate buffer across a submit
		boundary, ensure that read has retired before overwriting occ_buffer. */
		if (vk.slot->occ_read_serial)
		{
			serial_wait(vk.slot->occ_read_serial);
			vk.slot->occ_read_serial = 0;
		}
		vkResetQueryPool(vk.device, vk.slot->occ_pool, 0, OCC_PREDICATE_SLOTS);
		vk.slot->occ_used = 0;
		vk.slot->occ_reset_serial = vk.serial;
	}
	if (vk.slot->occ_used >= OCC_PREDICATE_SLOTS)
		return 0;
	idx = vk.slot->occ_used++;
	vkCmdBeginQuery(vk.pass_commands, vk.slot->occ_pool, idx, 0);
	vk.occ_query_open = 1;
	vk.occ_query_valid = 1;
	vk.occ_query_copied = 0;
	vk.occ_query_index = idx;
	vk.occ_query_serial = vk.serial;
	vk.occ_query_pool = vk.slot->occ_pool;
	vk.occ_query_buffer = vk.slot->occ_buffer;
	return idx + 1u;
#else
	return 0;
#endif
}

void xgpu_vulkan_occlusion_predicate_end(uint32_t token)
{
#ifdef VK_EXT_conditional_rendering
	if (!token || !vk.occ_query_open || !vk.pass_active || (token - 1u) != vk.occ_query_index)
		return;
	vkCmdEndQuery(vk.pass_commands, vk.occ_query_pool, vk.occ_query_index);
	vk.occ_query_open = 0;
#else
	(void)token;
#endif
}

void xgpu_vulkan_occlusion_predicate_discard(uint32_t token)
{
#ifdef VK_EXT_conditional_rendering
	if (!token || (token - 1u) != vk.occ_query_index)
		return;
	if (vk.occ_query_open && vk.pass_active)
	{
		vkCmdEndQuery(vk.pass_commands, vk.occ_query_pool, vk.occ_query_index);
		vk.occ_query_open = 0;
	}
	vk.occ_query_valid = 0;
	vk.occ_query_copied = 0;
#else
	(void)token;
#endif
}

int xgpu_vulkan_conditional_begin(uint32_t token)
{
#ifdef VK_EXT_conditional_rendering
	VkBufferMemoryBarrier buf_barrier;
	VkConditionalRenderingBeginInfoEXT begin_info;
	VkDeviceSize offset;
	VkCommandBuffer cmd;

	if (!token || !vk.conditional_rendering || vk.deferred || !vk.occ_query_valid ||
		vk.occ_query_open || vk.conditional_open || (token - 1u) != vk.occ_query_index ||
		!vk.occ_query_buffer)
		return 0;
	/* Reject if the slot owning occ_query_buffer could have been recycled. */
	if (vk.serial < vk.occ_query_serial || (vk.serial - vk.occ_query_serial) >= (uint64_t)SLOTS)
	{
		vk.occ_query_valid = 0;
		vk.occ_query_copied = 0;
		return 0;
	}
	/* Close any open pass (resolving the query into occ_query_buffer via
	pass_end_body if not copied yet) and acquire vk.slot->main outside passes. */
	cmd = main_commands();
	if (!cmd || !vk.slot || cmd != vk.slot->main)
	{
		vk.occ_query_valid = 0;
		vk.occ_query_copied = 0;
		return 0;
	}
	if (!vk.occ_query_copied)
	{
		if (vk.occ_query_serial != vk.serial || !vk.occ_query_pool)
		{
			vk.occ_query_valid = 0;
			return 0;
		}
		vkCmdCopyQueryPoolResults(cmd, vk.occ_query_pool, vk.occ_query_index, 1u,
			vk.occ_query_buffer, (VkDeviceSize)vk.occ_query_index * 4u, 4u,
			VK_QUERY_RESULT_WAIT_BIT);
		vk.occ_query_copied = 1;
	}
	if (vk.occ_query_serial != vk.serial)
	{
		struct slot *src_slot = &vk.slots[vk.occ_query_serial % SLOTS];

		if (vk.serial > src_slot->occ_read_serial)
			src_slot->occ_read_serial = vk.serial;
	}
	offset = (VkDeviceSize)vk.occ_query_index * 4u;
	memset(&buf_barrier, 0, sizeof(buf_barrier));
	buf_barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
	buf_barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	buf_barrier.dstAccessMask = VK_ACCESS_CONDITIONAL_RENDERING_READ_BIT_EXT;
	buf_barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	buf_barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	buf_barrier.buffer = vk.occ_query_buffer;
	buf_barrier.offset = offset;
	buf_barrier.size = 4u;
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
		VK_PIPELINE_STAGE_CONDITIONAL_RENDERING_BIT_EXT, 0,
		0, NULL, 1, &buf_barrier, 0, NULL);
	memset(&begin_info, 0, sizeof(begin_info));
	begin_info.sType = VK_STRUCTURE_TYPE_CONDITIONAL_RENDERING_BEGIN_INFO_EXT;
	begin_info.buffer = vk.occ_query_buffer;
	begin_info.offset = offset;
	begin_info.flags = 0;
	vkCmdBeginConditionalRenderingEXT(cmd, &begin_info);
	vk.conditional_open = 1;
	vk.conditional_serial = vk.serial;
	vk.occ_query_valid = 0;
	vk.occ_query_copied = 0;
	return 1;
#else
	(void)token;
	return 0;
#endif
}

void xgpu_vulkan_conditional_end(void)
{
#ifdef VK_EXT_conditional_rendering
	if (!vk.conditional_open)
		return;
	if (vk.pass_active)
		pass_end();
	if (vk.recording && vk.conditional_serial == vk.serial && vk.slot && vk.slot->main)
		vkCmdEndConditionalRenderingEXT(vk.slot->main);
	vk.conditional_open = 0;
#endif
}

void xgpu_vulkan_set_target_views(struct xgpu_vulkan_image *color, struct xgpu_vulkan_image *depth,
	uint32_t layer, uint32_t views)
{
	if (views != 2 && views != 4)
		views = 1;
	if (color == vk.color && depth == vk.depth && layer == vk.layer && views == vk.views)
		return;
	pass_end();
	next_pass_hints = 0;
	vk.color = color;
	vk.depth = depth;
	vk.layer = layer;
	vk.views = views;
}

void xgpu_vulkan_set_extra_targets(struct xgpu_vulkan_image *const *extras, uint32_t count,
	struct xgpu_vulkan_image *color)
{
	uint32_t index;

	if (!extras || !color)
		count = 0;
	if (count > XGPU_VULKAN_EXTRA_TARGETS)
		count = XGPU_VULKAN_EXTRA_TARGETS;
	for (index = 0; index < count && extras[index]; index++)
		;
	count = index;
	if (count == vk.extra_count && (count ? color : NULL) == vk.extras_of &&
		(!count || !memcmp(vk.extras, extras, count * sizeof(*extras))))
		return;
	if (vk.pass_active && (vk.pass_motion || (count && vk.color == color)))
		pass_end();
	next_pass_hints = 0;
	memset(vk.extras, 0, sizeof(vk.extras));
	if (count)
		memcpy(vk.extras, extras, count * sizeof(*extras));
	vk.extra_count = count;
	vk.extras_of = count ? color : NULL;
}

void xgpu_vulkan_set_motion_target(struct xgpu_vulkan_image *motion, struct xgpu_vulkan_image *color)
{
	xgpu_vulkan_set_extra_targets(&motion, motion ? 1 : 0, color);
}

/* the targets bound now draw the extra attachments too, the motion first
(pass_begin's test): each of the colour's size, within the device's
attachments */
int xgpu_vulkan_motion_bound(void)
{
	uint32_t index;

	if (!vk.extra_count || !vk.color || vk.color != vk.extras_of || vk.views != 1 || vk.layer ||
		1 + vk.extra_count > vk.properties.limits.maxColorAttachments)
		return 0;
	for (index = 0; index < vk.extra_count; index++)
		if (vk.extras[index]->description.width != vk.color->description.width ||
			vk.extras[index]->description.height != vk.color->description.height)
			return 0;
	return 1;
}

/* a pipeline's formats of the extra attachments bound now (none where they
are not: xgpu_vulkan_motion_bound) */
static void extra_formats_bound(struct xgpu_vulkan_pipeline_description *description)
{
	uint32_t index;

	description->motion_format = 0;
	memset(description->extra_formats, 0, sizeof(description->extra_formats));
	if (!xgpu_vulkan_motion_bound())
		return;
	description->motion_format = vk.extras[0]->description.format;
	for (index = 1; index < vk.extra_count; index++)
		description->extra_formats[index - 1] = vk.extras[index]->description.format;
}

void xgpu_vulkan_set_targets(struct xgpu_vulkan_image *color, struct xgpu_vulkan_image *depth, uint32_t layer)
{
	xgpu_vulkan_set_target_views(color, depth, layer, 1);
}

/* the draw set's constants' range (draw_set_make), which the uniforms' fits
in: one range of the ring for both, as the anti-aliasing passes have it */
#define CLEAR_UNIFORMS_RANGE (192 * 16)

/* the pipeline of a clear of some of the bound colour target's channels
(XGPU_VULKAN_CLEAR_RED to _ALPHA), which vkCmdClearAttachments cannot do (it
writes every channel): a triangle over the viewport (the anti-aliasing
passes' vertex shader) writing the uniforms' colour through the channels'
write mask, as OpenGL's glClear through glColorMask, with no depth or stencil
test or write, for the bound targets' formats, samples and views; 0 if
there is none */
static int clear_description(uint32_t channels, struct xgpu_vulkan_pipeline_description *description)
{
	if (!vk.color || !(channels & XGPU_VULKAN_CLEAR_CHANNELS))
		return 0;
	if (!vk.clear_vertex)
		vk.clear_vertex = xgpu_vulkan_shader(xgpu_vulkan_post_vertex.words, xgpu_vulkan_post_vertex.count);
	if (!vk.clear_pixel)
		vk.clear_pixel = xgpu_vulkan_shader(xgpu_vulkan_post_clear.words, xgpu_vulkan_post_clear.count);
	if (!vk.clear_vertex || !vk.clear_pixel)
		return 0;
	memset(description, 0, sizeof(*description));
	description->vertex_shader = vk.clear_vertex;
	description->pixel_shader = vk.clear_pixel;
	description->primitive_class = XGPU_VULKAN_CLASS_TRIANGLES;
	description->color_mask = (uint8_t)(channels & XGPU_VULKAN_CLEAR_CHANNELS);
	description->color_format = vk.color->description.format;
	description->depth_format = vk.depth ? vk.depth->description.format : XGPU_VULKAN_FORMAT_NONE;
	description->samples = vk.color->description.samples > 1 ? vk.color->description.samples : 1;
	description->view_mask = vk.views > 1 ? (uint8_t)((1u << vk.views) - 1) : 0;
	/* (display.temporal_aa: in a pass with the motion, or the extra
	attachments, which it leaves) */
	extra_formats_bound(description);
	return 1;
}

int xgpu_vulkan_clear_prepare(uint32_t parts)
{
	struct xgpu_vulkan_pipeline_description description;

	if (!(parts & XGPU_VULKAN_CLEAR_COLOR) || (parts & XGPU_VULKAN_CLEAR_CHANNELS) == XGPU_VULKAN_CLEAR_CHANNELS ||
		!clear_description(parts, &description))
		return 1;
	return xgpu_vulkan_pipeline_prepare(&description);
}

void xgpu_vulkan_clear(const int32_t (*rectangles)[4], uint32_t count, uint32_t parts, const float color[4], float depth,
	uint32_t stencil)
{
	VkClearAttachment attachments[2];
	VkClearRect *rects;
	uint32_t attachment_count = 0, rect_count = 0, index, clear_parts = 0;
	struct xgpu_vulkan_pipeline_description description;
	struct xgpu_vulkan_draw draw;
	/* (the colour's rectangle alone needed: of a colour target with no depth,
	all its channels, one rectangle) */
	int alone = (parts & XGPU_VULKAN_CLEAR_ALONE) && count == 1 && vk.color && !vk.depth &&
		(parts & (XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS)) == (XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS);
	int began = !vk.pass_active;

	parts &= ~(uint32_t)XGPU_VULKAN_CLEAR_ALONE;
	if (!count || !rectangles || (!vk.color && !vk.depth))
		return;
	if (vk.color && xgpu_vulkan_dlss_rr_linear_pending())
		xgpu_vulkan_dlss_rr_flush_linear(vk.color);
	if (XGPU_VULKAN_REVERSED_DEPTH)
		depth = 1.0f - depth;
	/* (depth or stencil cleared: not in a pass that samples the depth) */
	if (vk.pass_reads_depth && (parts & (XGPU_VULKAN_CLEAR_DEPTH | XGPU_VULKAN_CLEAR_STENCIL)))
		pass_end();
	/* Some of the colour's channels alone are drawn: the pipeline and its
	uniforms first, before the pass, as uploading may submit the recording
	(and end a pass). */
	memset(&draw, 0, sizeof(draw));
	if ((parts & XGPU_VULKAN_CLEAR_COLOR) && (parts & XGPU_VULKAN_CLEAR_CHANNELS) != XGPU_VULKAN_CLEAR_CHANNELS &&
		clear_description(parts, &description))
	{
		float *uniforms;

		draw.pipeline = xgpu_vulkan_pipeline(&description);
		uniforms = draw.pipeline ? xgpu_vulkan_upload(CLEAR_UNIFORMS_RANGE, 256, &draw.uniforms) : NULL;
		if (!uniforms)
			draw.pipeline = VK_NULL_HANDLE;
		else
			memcpy(uniforms, color, 4 * sizeof(float));
		draw.constants = draw.uniforms;
	}
	/* A full-target clear before a pass needs none of the overwritten
	attachment's pixels. Keep other aspects, and all stores: later passes
	may sample the depth or continue drawing over the colour. */
	if (!vk.pass_active)
	{
		struct xgpu_vulkan_image *target = vk.color ? vk.color : vk.depth;
		uint32_t width = target->description.width, height = target->description.height;

		if (vk.depth && vk.depth->description.width < width)
			width = vk.depth->description.width;
		if (vk.depth && vk.depth->description.height < height)
			height = vk.depth->description.height;
		for (index = 0; index < count; index++)
		{
			int64_t right = (int64_t)rectangles[index][0] + rectangles[index][2];
			int64_t bottom = (int64_t)rectangles[index][1] + rectangles[index][3];

			if (rectangles[index][0] <= 0 && rectangles[index][1] <= 0 && right >= width && bottom >= height)
			{
				if (vk.color && (parts & XGPU_VULKAN_CLEAR_COLOR) &&
					(parts & XGPU_VULKAN_CLEAR_CHANNELS) == XGPU_VULKAN_CLEAR_CHANNELS)
				{
					clear_parts |= XGPU_VULKAN_CLEAR_COLOR;
					if (parts & XGPU_VULKAN_CLEAR_EXTRAS)
						clear_parts |= XGPU_VULKAN_CLEAR_EXTRAS;
					if (parts & XGPU_VULKAN_CLEAR_SKIP_LAST_EXTRA)
						clear_parts |= XGPU_VULKAN_CLEAR_SKIP_LAST_EXTRA;
				}
				if (vk.depth)
					clear_parts |= parts & (XGPU_VULKAN_CLEAR_DEPTH | XGPU_VULKAN_CLEAR_STENCIL);
				break;
			}
		}
		/* (the rest of the colour of no use: all of it cleared, as the pass's
		load; the pass kept to what it covers, pass_clear_end) */
		if (alone)
			clear_parts |= XGPU_VULKAN_CLEAR_COLOR;
	}
	if (!pass_begin(clear_parts, color, depth, stencil))
		return;
	if (began)
	{
		memset(&vk.pass_clear, 0, sizeof(vk.pass_clear));
		if (alone)
		{
			int64_t right = (int64_t)rectangles[0][0] + rectangles[0][2], bottom = (int64_t)rectangles[0][1] + rectangles[0][3];
			int32_t left = rectangles[0][0] > 0 ? rectangles[0][0] : 0, top = rectangles[0][1] > 0 ? rectangles[0][1] : 0;

			vk.pass_clear.active = 1;
			vk.pass_clear.segment = vk.segment_count - 1;
			memcpy(vk.pass_clear.color, color, sizeof(vk.pass_clear.color));
			if (right > (int64_t)vk.pass_width)
				right = (int64_t)vk.pass_width;
			if (bottom > (int64_t)vk.pass_height)
				bottom = (int64_t)vk.pass_height;
			/* (a rectangle outside the targets covers nothing: box_add) */
			if (right > left && bottom > top)
				box_add(vk.pass_clear.covered, left, top, (int32_t)right, (int32_t)bottom);
		}
	}
	vk.statistics.clears++;
	parts &= ~clear_parts;
	if ((parts & XGPU_VULKAN_CLEAR_COLOR) && vk.color)
	{
		/* (all of them: cleared, below; some: drawn, after) */
		if ((parts & XGPU_VULKAN_CLEAR_CHANNELS) == XGPU_VULKAN_CLEAR_CHANNELS)
		{
			attachments[attachment_count].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
			attachments[attachment_count].colorAttachment = 0;
			memcpy(attachments[attachment_count].clearValue.color.float32, color, 4 * sizeof(float));
			attachment_count++;
		}
	}
	if ((parts & (XGPU_VULKAN_CLEAR_DEPTH | XGPU_VULKAN_CLEAR_STENCIL)) && vk.depth)
	{
		attachments[attachment_count].aspectMask = (((parts & XGPU_VULKAN_CLEAR_DEPTH) ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) |
			((parts & XGPU_VULKAN_CLEAR_STENCIL) ? VK_IMAGE_ASPECT_STENCIL_BIT : 0)) & vk.depth->aspect;
		attachments[attachment_count].colorAttachment = 0;
		attachments[attachment_count].clearValue.depthStencil.depth = depth;
		attachments[attachment_count].clearValue.depthStencil.stencil = stencil & 0xff;
		attachment_count++;
	}
	if (!attachment_count && !draw.pipeline)
		return;
	rects = malloc(count * sizeof(*rects));
	if (!rects)
		return;
	for (index = 0; index < count; index++)
	{
		int32_t left = rectangles[index][0], top = rectangles[index][1];
		int64_t right = (int64_t)left + rectangles[index][2], bottom = (int64_t)top + rectangles[index][3];

		/* (inside the targets) */
		if (left < 0)
			left = 0;
		if (top < 0)
			top = 0;
		if (right > (int32_t)vk.pass_width)
			right = (int32_t)vk.pass_width;
		if (bottom > (int32_t)vk.pass_height)
			bottom = (int32_t)vk.pass_height;
		if (right <= left || bottom <= top)
			continue;
		/* (all the colour's channels alone, where the pass's own clear left
		them so: cleared already; else the pass draws there) */
		if (attachment_count == 1 && !draw.pipeline && attachments[0].aspectMask == VK_IMAGE_ASPECT_COLOR_BIT &&
			pass_clear_left(color, left, top, (int32_t)right, (int32_t)bottom))
		{
			continue;
		}
		pass_clear_drawn(left, top, (int32_t)right, (int32_t)bottom);
		rects[rect_count].rect.offset.x = left;
		rects[rect_count].rect.offset.y = top;
		rects[rect_count].rect.extent.width = (uint32_t)(right - left);
		rects[rect_count].rect.extent.height = (uint32_t)(bottom - top);
		rects[rect_count].baseArrayLayer = 0;
		rects[rect_count].layerCount = 1;
		rect_count++;
	}
	if (rect_count && attachment_count)
	{
		color_stores_seen(vk.pass_commands);
		vkCmdClearAttachments(vk.pass_commands, attachment_count, attachments, rect_count, rects);
	}
	if (rect_count && draw.pipeline)
	{
		struct xgpu_vulkan_dynamic_state dynamic;
		int counting = vk.test_query_open;

		/* the channels' triangle over each rectangle (into each view, as
		the clear's), counted by no visibility test, as a clear is not */
		test_query_end();
		memset(&dynamic, 0, sizeof(dynamic));
		dynamic.depth_range[1] = 1.0f;
		draw.dynamic = &dynamic;
		draw.topology = XGPU_VULKAN_TOPOLOGY_TRIANGLES;
		draw.count = 3;
		for (index = 0; index < rect_count; index++)
		{
			dynamic.viewport[0] = dynamic.scissor[0] = rects[index].rect.offset.x;
			dynamic.viewport[1] = dynamic.scissor[1] = rects[index].rect.offset.y;
			dynamic.viewport[2] = dynamic.scissor[2] = (int32_t)rects[index].rect.extent.width;
			dynamic.viewport[3] = dynamic.scissor[3] = (int32_t)rects[index].rect.extent.height;
			xgpu_vulkan_draw(&draw);
		}
		vk.statistics.clears_as_draws++;
		if (counting && vk.pass_active)
			test_query_begin();
	}
	free(rects);
}

/* ---------- MSAA's resolve in light (#1227)

The hardware's resolves (a pass's, vkCmdResolveImage) average a pixel's
samples as they are stored: the frame's codes (sRGB's curve), which makes
an edge half covered by a bright detail darker than half its light (a
sample of white and one of black, 50% of the code, about 22% of the
light). Before a multisampled colour is resolved, a draw in a pass over it
reads each pixel's samples where it draws (the core's local reads, as
display.hdr's tone map reads them), makes each linear, and writes their
mean, encoded again, to all of them (the RESOLVE_LIGHT program,
tools/vulkan_post_shaders.py): the resolve after it, in its pass or not,
of equal samples, is that mean. The draw is in the pass that drew the
samples where it is still open, so that they are read where they are and
may still be discarded after the resolve, and a transient image's too.
Where the device has no local reads (Android's, and any without
VK_KHR_dynamic_rendering_local_read), the resolve averages the codes as
before. Depth and stencil keep their first sample. Its samples made the
mean, a pixel no longer knows which surface each was: a resolve of a view
still being drawn into (xgpu_vulkan_image_resolve_kept: the contact
shadows' light, between the level's lightmap pass and its textures) is made
without it, its samples as they were drawn (#1882). */

/* its pipeline, into a multisampled colour of its format and samples, with
a depth attachment beside it or none and the motion's format (none 0),
every channel written, reading the samples it draws over; 0 if there is
none (no local reads, or no input, depth, a layered image, one sample) */
static int resolve_light_description(const struct xgpu_vulkan_image *multisampled, int depth, uint8_t motion_format,
	struct xgpu_vulkan_pipeline_description *description)
{
	const struct xgpu_vulkan_image_description *about = &multisampled->description;

	if (vk.no_resolve_light || !vk.capabilities.color_read || about->samples <= 1 || (multisampled->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) ||
		!(about->usage & XGPU_VULKAN_USAGE_INPUT) || (about->type == XGPU_VULKAN_IMAGE_2D_ARRAY && about->depth_or_layers > 1))
		return 0;
	if (!vk.clear_vertex)
		vk.clear_vertex = xgpu_vulkan_shader(xgpu_vulkan_post_vertex.words, xgpu_vulkan_post_vertex.count);
	if (!vk.resolve_pixel)
		vk.resolve_pixel = xgpu_vulkan_shader(xgpu_vulkan_post_programs[XGPU_VULKAN_POST_RESOLVE_LIGHT].words,
			xgpu_vulkan_post_programs[XGPU_VULKAN_POST_RESOLVE_LIGHT].count);
	if (!vk.clear_vertex || !vk.resolve_pixel)
		return 0;
	memset(description, 0, sizeof(*description));
	description->vertex_shader = vk.clear_vertex;
	description->pixel_shader = vk.resolve_pixel;
	description->primitive_class = XGPU_VULKAN_CLASS_TRIANGLES;
	description->color_mask = XGPU_VULKAN_CLEAR_CHANNELS;
	description->color_format = about->format;
	description->depth_format = depth ? XGPU_VULKAN_FORMAT_D24S8 : XGPU_VULKAN_FORMAT_NONE;
	description->samples = about->samples;
	description->color_read = 1;
	description->motion_format = motion_format;
	return 1;
}

/* the pipelines of a multisampled colour's resolve in light, queued as it
is made (with the depth beside it and alone), so that no frame waits for
them */
XGPU_VK_HIDDEN void resolve_light_prepare(const struct xgpu_vulkan_image *multisampled)
{
	struct xgpu_vulkan_pipeline_description description;
	int depth;

	for (depth = 0; depth < 2; depth++)
	{
		if (resolve_light_description(multisampled, depth, 0, &description))
			(void)xgpu_vulkan_pipeline_prepare(&description);
	}
}

/* a multisampled colour's samples made the mean of each pixel's light,
in the pass drawing into it where it is bound (its depth and motion
beside it), else in one of its own; the targets bound before are bound
after. 0 if it was not drawn (none of its pipeline) */
XGPU_VK_HIDDEN int resolve_in_light(struct xgpu_vulkan_image *multisampled)
{
	struct xgpu_vulkan_image *color = vk.color, *depth = vk.depth;
	uint32_t layer = vk.layer, views = vk.views;
	int bound = vk.color == multisampled && !vk.layer && vk.views == 1;
	struct xgpu_vulkan_pipeline_description description;
	struct xgpu_vulkan_dynamic_state dynamic;
	struct xgpu_vulkan_draw draw;
	float *uniforms;
	int counting, index;

	if (!resolve_light_description(multisampled, bound && vk.depth, 0, &description))
		return 0;
	/* (in the pass drawing into it: its extra attachments, the motion
	first) */
	if (bound)
		extra_formats_bound(&description);
	/* (the pipeline and its uniforms first, as uploading may submit the
	recording, and end a pass) */
	memset(&draw, 0, sizeof(draw));
	draw.pipeline = xgpu_vulkan_pipeline(&description);
	uniforms = draw.pipeline ? xgpu_vulkan_upload(CLEAR_UNIFORMS_RANGE, 256, &draw.uniforms) : NULL;
	if (!uniforms)
		return 0;
	/* (its metrics' x the samples) */
	memset(uniforms, 0, 8 * sizeof(float));
	uniforms[0] = (float)multisampled->description.samples;
	draw.constants = draw.uniforms;
	for (index = 0; index < 4; index++)
		draw.textures[index].kind = XGPU_VULKAN_IMAGE_2D;
	memset(&dynamic, 0, sizeof(dynamic));
	dynamic.viewport[2] = dynamic.scissor[2] = (int32_t)multisampled->description.width;
	dynamic.viewport[3] = dynamic.scissor[3] = (int32_t)multisampled->description.height;
	dynamic.depth_range[1] = 1.0f;
	draw.dynamic = &dynamic;
	draw.topology = XGPU_VULKAN_TOPOLOGY_TRIANGLES;
	draw.count = 3;
	draw.reads_color = 1;
	if (!bound)
		xgpu_vulkan_set_target_views(multisampled, NULL, 0, 1);
	/* (counted by no visibility test) */
	counting = vk.test_query_open;
	test_query_end();
	xgpu_vulkan_draw(&draw);
	if (counting && vk.pass_active)
		test_query_begin();
	xgpu_vulkan_set_target_views(color, depth, layer, views);
	return 1;
}

/* ---------- draws */

static VkDescriptorPool descriptor_pool_get(void)
{
	struct slot *slot = vk.slot;

	if (slot->descriptor_pool_used >= slot->descriptor_pool_count)
	{
		VkDescriptorPoolSize sizes[6];
		VkDescriptorPoolCreateInfo info;
		VkDescriptorPool *grown = realloc(slot->descriptor_pools, (slot->descriptor_pool_count + 1) * sizeof(*grown));

		if (!grown)
			return VK_NULL_HANDLE;
		slot->descriptor_pools = grown;
		/* (the most a set has: the occlusion's, the field's atlas and
		table, the static scenery's pages, the vehicles' fields' atlas,
		the occlusion found once a pixel and the dynamic lights' shadows) */
		sizes[0].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		sizes[0].descriptorCount = SETS_A_POOL * XGPU_VULKAN_TEXTURES;
		/* (display.ambient_occlusion "world"'s block, in the occlusion's
		sets) */
		sizes[1].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
		sizes[1].descriptorCount = SETS_A_POOL;
		/* (XGPU_VULKAN_BINDING_PT_CUBES in vk.occlusion_layout, and
		vk.host_pass_ext_layout's binding 1) */
		sizes[2].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		sizes[2].descriptorCount = SETS_A_POOL;
		memset(&info, 0, sizeof(info));
		info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
		info.maxSets = SETS_A_POOL;
		info.poolSizeCount = 3;
		/* (display.hdr's input sets, where draws can read their colour
		attachment) */
		if (vk.capabilities.color_read)
		{
			sizes[info.poolSizeCount].type = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
			sizes[info.poolSizeCount].descriptorCount = SETS_A_POOL;
			info.poolSizeCount++;
			/* (and, interlocked, as a storage image) */
			if (vk.capabilities.pixel_interlock)
			{
				sizes[info.poolSizeCount].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
				sizes[info.poolSizeCount].descriptorCount = SETS_A_POOL;
				info.poolSizeCount++;
			}
		}
		/* (display.ambient_occlusion "ray_traced"'s scene and its twin, in
		the occlusion's sets, where the device has ray queries) */
		if (vk.capabilities.ray_queries)
		{
			sizes[info.poolSizeCount].type = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
			sizes[info.poolSizeCount].descriptorCount = SETS_A_POOL * 2u;
			info.poolSizeCount++;
		}
		info.pPoolSizes = sizes;
		if (!check(vkCreateDescriptorPool(vk.device, &info, NULL, &slot->descriptor_pools[slot->descriptor_pool_count]),
			"vkCreateDescriptorPool"))
			return VK_NULL_HANDLE;
		slot->descriptor_pool_count++;
	}
	return slot->descriptor_pools[slot->descriptor_pool_used];
}

/* a set of a layout from the slot's pools (good until they are reset, as
the slot is used again), or VK_NULL_HANDLE */
static VkDescriptorSet set_allocate(VkDescriptorSetLayout layout)
{
	VkDescriptorSetAllocateInfo allocate;
	VkDescriptorSet set = VK_NULL_HANDLE;

	for (;;)
	{
		VkDescriptorPool pool = descriptor_pool_get();
		VkResult result;

		if (!pool)
			return VK_NULL_HANDLE;
		memset(&allocate, 0, sizeof(allocate));
		allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
		allocate.descriptorPool = pool;
		allocate.descriptorSetCount = 1;
		allocate.pSetLayouts = &layout;
		result = vkAllocateDescriptorSets(vk.device, &allocate, &set);
		if (result == VK_SUCCESS)
		{
			if (vk.slot->descriptor_pool_dirty <= vk.slot->descriptor_pool_used)
				vk.slot->descriptor_pool_dirty = vk.slot->descriptor_pool_used + 1;
			return set;
		}
		if (result != VK_ERROR_OUT_OF_POOL_MEMORY && result != VK_ERROR_FRAGMENTED_POOL)
		{
			check(result, "vkAllocateDescriptorSets");
			return VK_NULL_HANDLE;
		}
		vk.slot->descriptor_pool_used++;
	}
}

/* display.hdr: the input set of the colour attachment bound (the pass
begun), as a draw that reads it binds it: the last one, where it is of the
same view and submission, else one written now */
static VkDescriptorSet input_set(void)
{
	VkDescriptorImageInfo image;
	VkWriteDescriptorSet write;
	VkImageView view = vk.color ? attachment_view(vk.color, vk.layer, vk.views) : VK_NULL_HANDLE;

	if (!view || !vk.input_layout)
		return VK_NULL_HANDLE;
	if (vk.input_set && vk.input_view == view && vk.input_serial == vk.serial)
		return vk.input_set;
	vk.input_set = set_allocate(vk.input_layout);
	if (!vk.input_set)
		return VK_NULL_HANDLE;
	vk.input_view = view;
	vk.input_serial = vk.serial;
	memset(&image, 0, sizeof(image));
	image.imageView = view;
	image.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	memset(&write, 0, sizeof(write));
	write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	write.dstSet = vk.input_set;
	write.dstBinding = 0;
	write.descriptorCount = 1;
	write.descriptorType = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
	write.pImageInfo = &image;
	vkUpdateDescriptorSets(vk.device, 1, &write, 0, NULL);
	/* (the interlocked draws': the same view as a storage image,
	XGPU_SPIRV_BINDING_STORE, of the half floats' targets, which alone are
	storage images: xgpu_vulkan_image_create; another's, a multisampled
	colour's resolve in light, reads its input alone) */
	if (vk.capabilities.pixel_interlock && vk.color->format == VK_FORMAT_R16G16B16A16_SFLOAT)
	{
		write.dstBinding = XGPU_VULKAN_BINDING_STORE;
		write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
		vkUpdateDescriptorSets(vk.device, 1, &write, 0, NULL);
	}
	return vk.input_set;
}

/* display.ambient_occlusion "world"'s set, as a draw that lights by the
occlusion binds it: the last one, where it is of the same field and
submission, else one written now */
static VkDescriptorSet occlusion_set(void)
{
	VkDescriptorImageInfo field_image, table_image, scenery_image, objects_image, pixels_image, shadows_image, bounce_image;
	VkDescriptorImageInfo lt_table_image, lt_grid_image, lt_glass_image, lt_sky_image, lt2_read_images[XGPU_VULKAN_LT2_READS];
	VkDescriptorBufferInfo block, pt_cubes_info;
	VkWriteDescriptorSet writes[OCCLUSION_BINDINGS];
	VkWriteDescriptorSetAccelerationStructureKHR scene_write, candidates_write;
	VkAccelerationStructureKHR scene = VK_NULL_HANDLE, candidates = VK_NULL_HANDLE;
	struct xgpu_vulkan_image *field = xgpu_vulkan_world_ao_field_image();
	struct xgpu_vulkan_image *table = xgpu_vulkan_world_ao_table_image();
	struct xgpu_vulkan_image *scenery = xgpu_vulkan_world_ao_scenery_image();
	struct xgpu_vulkan_image *objects = xgpu_vulkan_world_ao_objects_image();
	struct xgpu_vulkan_image *pixels = xgpu_vulkan_world_ao_pixels_image();
	struct xgpu_vulkan_image *shadows = vk.light_shadows ? vk.light_shadows : vk.light_shadows_stand_in;
	struct xgpu_vulkan_image *bounce = vk.rt_bounce ? vk.rt_bounce : vk.rt_bounce_stand_in;
	/* (the forward receivers' light table: the empty table, never another
	image read as one: lt2's light, the bounced light's image here before, was
	decoded as light rows by them) */
	struct xgpu_vulkan_image *lt_table = vk.lt_table_stand_in;
	struct xgpu_vulkan_image *lt_grid = vk.lt_grid && vk.lt_grid->sampled ? vk.lt_grid : vk.rt_bounce_stand_in;
	struct xgpu_vulkan_image *lt_glass = vk.lt_glass && vk.lt_glass->sampled ? vk.lt_glass : vk.rt_bounce_stand_in;
	struct xgpu_vulkan_image *lt_sky = vk.lt_sky && vk.lt_sky->sampled ? vk.lt_sky : vk.rt_bounce_stand_in;
	uint64_t serial = vk.serial;
	int index;

	if (!field || !field->sampled || !table || !table->sampled || !scenery || !scenery->sampled ||
		!objects || !objects->sampled || !pixels || !pixels->sampled || !shadows || !shadows->sampled ||
		!bounce || !bounce->sampled || !lt_table || !lt_table->sampled || !lt_grid || !lt_grid->sampled || !lt_glass || !lt_glass->sampled ||
		!lt_sky || !lt_sky->sampled || !vk.occlusion_layout)
		return VK_NULL_HANDLE;
	/* (display.ambient_occlusion "world"'s block in this submission's ring) */
	if (!xgpu_vulkan_world_ao_block(serial, &block))
		return VK_NULL_HANDLE;
	/* (display.ambient_occlusion "ray_traced"'s scene, where the device has
	ray queries: the latest built, or an empty one) */
	if (vk.capabilities.ray_queries)
	{
		scene = xgpu_vulkan_rt_scene();
		candidates = xgpu_vulkan_rt_scene_candidates();
		if (!scene || !candidates)
			return VK_NULL_HANDLE;
	}
	field->used = vk.serial;
	table->used = vk.serial;
	scenery->used = vk.serial;
	objects->used = vk.serial;
	pixels->used = vk.serial;
	shadows->used = vk.serial;
	bounce->used = vk.serial;
	lt_table->used = vk.serial;
	lt_grid->used = vk.serial;
	lt_glass->used = vk.serial;
	lt_sky->used = vk.serial;
	for (index = 0; index < XGPU_VULKAN_LT2_READS; index++)
	{
		struct xgpu_vulkan_image *read = vk.lt2_read[index] && vk.lt2_read[index]->sampled ? vk.lt2_read[index] :
			vk.rt_bounce_stand_in;

		read->used = vk.serial;
	}
	if (vk.occlusion_set && vk.occlusion_serial == vk.serial && vk.occlusion_world_number == xgpu_vulkan_world_ao_number())
		return vk.occlusion_set;
	vk.occlusion_set = set_allocate(vk.occlusion_layout);
	if (!vk.occlusion_set)
		return VK_NULL_HANDLE;
	vk.occlusion_serial = vk.serial;
	vk.occlusion_world_number = xgpu_vulkan_world_ao_number();
	memset(&field_image, 0, sizeof(field_image));
	field_image.sampler = xgpu_vulkan_world_ao_sampler();
	field_image.imageView = field->sampled;
	field_image.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	table_image = field_image;
	table_image.imageView = table->sampled;
	scenery_image = field_image;
	scenery_image.imageView = scenery->sampled;
	objects_image = field_image;
	objects_image.imageView = objects->sampled;
	pixels_image = field_image;
	pixels_image.imageView = pixels->sampled;
	shadows_image = field_image;
	shadows_image.imageView = shadows->sampled;
	bounce_image = field_image;
	bounce_image.imageView = bounce->sampled;
	lt_table_image = field_image;
	lt_table_image.imageView = lt_table->sampled;
	lt_grid_image = field_image;
	lt_grid_image.imageView = lt_grid->sampled;
	lt_glass_image = field_image;
	lt_glass_image.imageView = lt_glass->sampled;
	lt_sky_image = field_image;
	lt_sky_image.imageView = lt_sky->sampled;
	{
		/* (lt2's readers' images with a nearest sampler: lt/lt2_light_read.glsl
		only fetches them, and some are integer images (the pre-pass's inputs
		and guides, RGBA32_UINT), which a linear sampler may not name:
		VUID-vkCmdDraw-magFilter-04553) */
		struct xgpu_vulkan_sampler_description point;
		VkSampler nearest;

		memset(&point, 0, sizeof(point));
		point.minify = point.magnify = XGPU_VULKAN_FILTER_POINT;
		point.mip = XGPU_VULKAN_MIP_NONE;
		point.address[0] = point.address[1] = point.address[2] = XGPU_VULKAN_ADDRESS_CLAMP;
		point.anisotropy = 1;
		nearest = xgpu_vulkan_sampler(&point);
		for (index = 0; index < XGPU_VULKAN_LT2_READS; index++)
		{
			struct xgpu_vulkan_image *read = vk.lt2_read[index] && vk.lt2_read[index]->sampled ? vk.lt2_read[index] :
				vk.rt_bounce_stand_in;

			lt2_read_images[index] = field_image;
			lt2_read_images[index].imageView = read->sampled;
			if (nearest)
				lt2_read_images[index].sampler = nearest;
		}
	}
	memset(writes, 0, sizeof(writes));
	for (index = 0; index < OCCLUSION_IMAGES; index++)
	{
		writes[index].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[index].dstSet = vk.occlusion_set;
		writes[index].descriptorCount = 1;
		writes[index].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	}
	writes[0].dstBinding = XGPU_VULKAN_BINDING_WORLD_SDF;
	writes[0].pImageInfo = &field_image;
	writes[1].dstBinding = XGPU_VULKAN_BINDING_WORLD_AO;
	writes[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
	writes[1].pBufferInfo = &block;
	writes[2].dstBinding = XGPU_VULKAN_BINDING_WORLD_SDF_TABLE;
	writes[2].pImageInfo = &table_image;
	writes[3].dstBinding = XGPU_VULKAN_BINDING_WORLD_AO_SCENERY;
	writes[3].pImageInfo = &scenery_image;
	writes[4].dstBinding = XGPU_VULKAN_BINDING_WORLD_AO_OBJECTS;
	writes[4].pImageInfo = &objects_image;
	writes[5].dstBinding = XGPU_VULKAN_BINDING_WORLD_AO_PIXELS;
	writes[5].pImageInfo = &pixels_image;
	writes[6].dstBinding = XGPU_VULKAN_BINDING_LIGHT_SHADOWS;
	writes[6].pImageInfo = &shadows_image;
	writes[7].dstBinding = XGPU_VULKAN_BINDING_RT_BOUNCE;
	writes[7].pImageInfo = &bounce_image;
	writes[8].dstBinding = XGPU_VULKAN_BINDING_LT_TABLE;
	writes[8].pImageInfo = &lt_table_image;
	writes[9].dstBinding = XGPU_VULKAN_BINDING_LT_GRID;
	writes[9].pImageInfo = &lt_grid_image;
	writes[10].dstBinding = XGPU_VULKAN_BINDING_LT_GLASS;
	writes[10].pImageInfo = &lt_glass_image;
	writes[11].dstBinding = XGPU_VULKAN_BINDING_LT_SKY;
	writes[11].pImageInfo = &lt_sky_image;
	for (index = 0; index < XGPU_VULKAN_LT2_READS; index++)
	{
		writes[12 + index].dstBinding = XGPU_VULKAN_BINDING_LT2_READ + (uint32_t)index;
		writes[12 + index].pImageInfo = &lt2_read_images[index];
	}
	{
		struct xgpu_vulkan_buffer *cubes = vk.pt_cubes ? vk.pt_cubes : vk.pt_cubes_stand_in;

		memset(&pt_cubes_info, 0, sizeof(pt_cubes_info));
		pt_cubes_info.buffer = cubes ? cubes->buffer : VK_NULL_HANDLE;
		pt_cubes_info.offset = 0;
		pt_cubes_info.range = VK_WHOLE_SIZE;
		writes[12 + XGPU_VULKAN_LT2_READS].dstBinding = XGPU_VULKAN_BINDING_PT_CUBES;
		writes[12 + XGPU_VULKAN_LT2_READS].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		writes[12 + XGPU_VULKAN_LT2_READS].pBufferInfo = &pt_cubes_info;
	}
	if (scene)
	{
		memset(&scene_write, 0, sizeof(scene_write));
		scene_write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
		scene_write.accelerationStructureCount = 1;
		scene_write.pAccelerationStructures = &scene;
		writes[OCCLUSION_IMAGES].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[OCCLUSION_IMAGES].pNext = &scene_write;
		writes[OCCLUSION_IMAGES].dstSet = vk.occlusion_set;
		writes[OCCLUSION_IMAGES].dstBinding = XGPU_VULKAN_BINDING_WORLD_AO_SCENE;
		writes[OCCLUSION_IMAGES].descriptorCount = 1;
		writes[OCCLUSION_IMAGES].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
		candidates_write = scene_write;
		candidates_write.pAccelerationStructures = &candidates;
		writes[OCCLUSION_IMAGES + 1] = writes[OCCLUSION_IMAGES];
		writes[OCCLUSION_IMAGES + 1].pNext = &candidates_write;
		writes[OCCLUSION_IMAGES + 1].dstBinding = XGPU_VULKAN_BINDING_WORLD_AO_SCENE_CANDIDATES;
	}
	vkUpdateDescriptorSets(vk.device, scene ? OCCLUSION_BINDINGS : OCCLUSION_BINDINGS - 2, writes, 0, NULL);
	return vk.occlusion_set;
}

/* display.shadows "ray_traced": the dynamic lights' shadows' mask the
occlusion's sets name from now on (xgpu_vulkan_light_shadows.c; NULL: the
stand-in, every light seen whole) */
void xgpu_vulkan_light_shadows_set(struct xgpu_vulkan_image *image)
{
	if (vk.light_shadows == image)
		return;
	vk.light_shadows = image;
	xgpu_vulkan_world_ao_touch();
}

int xgpu_vulkan_light_shadows_bound(const struct xgpu_vulkan_image *image)
{
	return image && vk.light_shadows == image;
}

/* display.rt_bounce: the bounced light the occlusion's sets name from now
on (xgpu_vulkan_gi.c; NULL: the stand-in, none) */
void xgpu_vulkan_rt_bounce_set(struct xgpu_vulkan_image *image)
{
	if (vk.rt_bounce == image)
		return;
	vk.rt_bounce = image;
	xgpu_vulkan_world_ao_touch();
}

int xgpu_vulkan_rt_bounce_bound(const struct xgpu_vulkan_image *image)
{
	return image && vk.rt_bounce == image;
}

/* the light the surfaces read now (NULL none: xgpu_vulkan_rt_bounce_set's) */
struct xgpu_vulkan_image *xgpu_vulkan_rt_bounce_image(void)
{
	return vk.rt_bounce;
}

void xgpu_vulkan_lt_grid_set(struct xgpu_vulkan_image *image)
{
	if (vk.lt_grid == image)
		return;
	vk.lt_grid = image;
	xgpu_vulkan_world_ao_touch();
}

void xgpu_vulkan_lt_glass_set(struct xgpu_vulkan_image *image)
{
	if (vk.lt_glass == image)
		return;
	vk.lt_glass = image;
	xgpu_vulkan_world_ao_touch();
}

void xgpu_vulkan_lt2_read_set(struct xgpu_vulkan_image *const images[XGPU_VULKAN_LT2_READS])
{
	int index, changed = 0;

	for (index = 0; index < XGPU_VULKAN_LT2_READS; index++)
	{
		struct xgpu_vulkan_image *image = images ? images[index] : NULL;

		changed |= vk.lt2_read[index] != image;
		vk.lt2_read[index] = image;
	}
	if (changed)
		xgpu_vulkan_world_ao_touch();
}

void xgpu_vulkan_lt_sky_set(struct xgpu_vulkan_image *image)
{
	if (vk.lt_sky == image)
		return;
	vk.lt_sky = image;
	xgpu_vulkan_world_ao_touch();
}

int xgpu_vulkan_lt_grid_bound(const struct xgpu_vulkan_image *image)
{
	return image && vk.lt_grid == image;
}


void xgpu_vulkan_pt_cubes_set(struct xgpu_vulkan_buffer *buffer)
{
	if (vk.pt_cubes == buffer)
		return;
	vk.pt_cubes = buffer;
	xgpu_vulkan_world_ao_touch();
}

XGPU_VK_HIDDEN int pt_cubes_stand_in_make(void)
{
	static const uint32_t zeros[2 * XGPU_VULKAN_RT_GELS];

	vk.pt_cubes_stand_in = xgpu_vulkan_buffer_create(sizeof(zeros));
	if (!vk.pt_cubes_stand_in)
		return 0;
	xgpu_vulkan_buffer_write(vk.pt_cubes_stand_in, 0, zeros, (uint32_t)sizeof(zeros), 1);
	return 1;
}

XGPU_VK_HIDDEN int rt_bounce_stand_in_make(void)
{
	static const unsigned char none[4] = { 0, 0, 0, 0 };
	struct xgpu_vulkan_image_description description;

	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.format = XGPU_VULKAN_FORMAT_RGBA8;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED;
	description.width = description.height = description.depth_or_layers = description.levels = 1;
	vk.rt_bounce_stand_in = xgpu_vulkan_image_create(&description);
	if (!vk.rt_bounce_stand_in)
		return 0;
	xgpu_vulkan_image_upload(vk.rt_bounce_stand_in, 0, 0, 0, 0, 0, 1, 1, 1, none, 4, 4);
	return 1;
}

/* the light table where the pass gives none (xgpu_vulkan.h's
XGPU_VULKAN_BINDING_LT_TABLE): one row (the table's height, its rows to the
forward receivers) of XGPU_VULKAN_LT_KIND_CLASSIC, a light the pass does not
light. So a forward receiver reads no light of the pass's: no row past it
(the suns', the flashlight's, the lamps' rows are past the height), and the
block's first light, the one row, is the classic sum's as every other
light is; its lights are the game's dynamic lights' classic sum (diffuse
where the light grid has no light, and the highlights) and the light
grid's (lt2's light in the air with lt2, xgpu_vulkan_lt2_lights.c) */
XGPU_VK_HIDDEN int lt_table_stand_in_make(void)
{
	float row[XGPU_VULKAN_LT_TABLE_TEXELS][4];
	struct xgpu_vulkan_image_description description;
	int texel;

	memset(row, 0, sizeof(row));
	for (texel = 0; texel < XGPU_VULKAN_LT_TABLE_TEXELS; texel++)
		row[texel][3] = (float)XGPU_VULKAN_LT_KIND_CLASSIC;
	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.format = XGPU_VULKAN_FORMAT_RGBA32F;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED;
	description.width = XGPU_VULKAN_LT_TABLE_TEXELS;
	description.height = description.depth_or_layers = description.levels = 1;
	vk.lt_table_stand_in = xgpu_vulkan_image_create(&description);
	if (!vk.lt_table_stand_in)
		return 0;
	xgpu_vulkan_image_upload(vk.lt_table_stand_in, 0, 0, 0, 0, 0, XGPU_VULKAN_LT_TABLE_TEXELS, 1, 1, row,
		sizeof(row), sizeof(row));
	return 1;
}

XGPU_VK_HIDDEN int light_shadows_stand_in_make(void)
{
	static const unsigned char seen[4] = { 255, 255, 255, 255 };
	struct xgpu_vulkan_image_description description;

	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.format = XGPU_VULKAN_FORMAT_RGBA8;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED;
	description.width = description.height = description.depth_or_layers = description.levels = 1;
	vk.light_shadows_stand_in = xgpu_vulkan_image_create(&description);
	if (!vk.light_shadows_stand_in)
		return 0;
	xgpu_vulkan_image_upload(vk.light_shadows_stand_in, 0, 0, 0, 0, 0, 1, 1, 1, seen, 4, 4);
	return 1;
}

/* a kept set with these textures, or NULL */
static struct texture_set_entry *texture_set_find(const struct texture_set_key *key, uint32_t bucket)
{
	uint32_t index;

	for (index = vk.texture_set_buckets[bucket]; index; index = vk.texture_sets[index - 1].next)
	{
		if (!memcmp(&vk.texture_sets[index - 1].key, key, sizeof(*key)))
			return &vk.texture_sets[index - 1];
	}
	return NULL;
}

/* the kept set pool, made the first time */
static int texture_set_pool(void)
{
	VkDescriptorPoolSize size;
	VkDescriptorPoolCreateInfo info;

	if (vk.texture_set_pool)
		return 1;
	vk.texture_sets = calloc(TEXTURE_SETS_KEPT, sizeof(*vk.texture_sets));
	if (!vk.texture_sets)
		return 0;
	size.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	size.descriptorCount = TEXTURE_SETS_KEPT * XGPU_VULKAN_TEXTURES;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	info.maxSets = TEXTURE_SETS_KEPT;
	info.poolSizeCount = 1;
	info.pPoolSizes = &size;
	if (!check(vkCreateDescriptorPool(vk.device, &info, NULL, &vk.texture_set_pool), "vkCreateDescriptorPool"))
	{
		free(vk.texture_sets);
		vk.texture_sets = NULL;
		vk.texture_set_pool = VK_NULL_HANDLE;
		return 0;
	}
	return 1;
}

/* a kept set to write these textures to, in their bucket: a new one while
there are fewer than TEXTURE_SETS_KEPT, else the one the GPU finished with
longest ago that is found first after the last taken; NULL if none can be
(every one is read by work the GPU has not done) */
static struct texture_set_entry *texture_set_take(const struct texture_set_key *key, uint32_t bucket)
{
	struct texture_set_entry *entry = NULL;
	uint32_t looked, *link;

	if (!texture_set_pool())
		return NULL;
	if (vk.texture_set_count < TEXTURE_SETS_KEPT)
	{
		VkDescriptorSetAllocateInfo allocate;
		VkDescriptorSet set = VK_NULL_HANDLE;

		memset(&allocate, 0, sizeof(allocate));
		allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
		allocate.descriptorPool = vk.texture_set_pool;
		allocate.descriptorSetCount = 1;
		allocate.pSetLayouts = &vk.texture_layout;
		if (!check(vkAllocateDescriptorSets(vk.device, &allocate, &set), "vkAllocateDescriptorSets"))
			return NULL;
		entry = &vk.texture_sets[vk.texture_set_count++];
		entry->set = set;
	}
	else
	{
		/* (the work done is asked again once, if the first look finds
		none) */
		uint64_t completed = vk.completed;

		for (looked = 0; looked < 2 * TEXTURE_SETS_KEPT && !entry; looked++)
		{
			struct texture_set_entry *candidate = &vk.texture_sets[vk.texture_set_hand];

			vk.texture_set_hand = (vk.texture_set_hand + 1) % TEXTURE_SETS_KEPT;
			if (looked == TEXTURE_SETS_KEPT)
				completed = completed_serial();
			if (candidate->used <= completed && candidate->used < vk.serial)
				entry = candidate;
		}
		if (!entry)
			return NULL;
		/* (out of its bucket) */
		for (link = &vk.texture_set_buckets[entry->bucket]; *link; link = &vk.texture_sets[*link - 1].next)
		{
			if (&vk.texture_sets[*link - 1] == entry)
			{
				*link = entry->next;
				break;
			}
		}
	}
	/* (copied as bytes, its padding too: texture_set_find compares them
	all; a structure's assignment need not copy padding) */
	memcpy(&entry->key, key, sizeof(entry->key));
	entry->bucket = bucket;
	entry->next = vk.texture_set_buckets[bucket];
	vk.texture_set_buckets[bucket] = (uint32_t)(entry - vk.texture_sets) + 1;
	return entry;
}

/* (the stages' images: their views and samplers, and what this submission
uses for a descriptor set or a pushed set) */
static int texture_images(const struct xgpu_vulkan_texture textures[XGPU_VULKAN_TEXTURES],
	VkDescriptorImageInfo images[XGPU_VULKAN_TEXTURES], const struct xgpu_vulkan_image *ro_depth)
{
	struct xgpu_vulkan_image *sampled[XGPU_VULKAN_TEXTURES];
	int stage;

	for (stage = 0; stage < XGPU_VULKAN_TEXTURES; stage++)
	{
		const struct xgpu_vulkan_texture *texture = &textures[stage];
		struct xgpu_vulkan_image *image = texture->image && texture->image->sampled ? texture->image :
			vk.stand_ins[texture->kind & 3];

		images[stage].sampler = texture->sampler ? texture->sampler : vk.stand_in_sampler;
		images[stage].imageView = image->sampled;
		if (texture->kind == XGPU_VULKAN_IMAGE_2D && image->description.type == XGPU_VULKAN_IMAGE_2D_ARRAY)
		{
			if (!image->sampled_2d)
				image->sampled_2d = view_make(image, VK_IMAGE_VIEW_TYPE_2D, 0, 1, 1);
			if (!image->sampled_2d)
				return 0;
			images[stage].imageView = image->sampled_2d;
		}
		/* (a depth/stencil image's stencil, read as unsigned integers: its
		own image or none, never a stand-in, whose texels are not) */
		if (texture->kind == XGPU_VULKAN_IMAGE_2D_STENCIL)
		{
			if (image != texture->image || !(image->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) ||
				image->description.type != XGPU_VULKAN_IMAGE_2D)
				return 0;
			if (!image->sampled_stencil)
				image->sampled_stencil = view_make(image, VK_IMAGE_VIEW_TYPE_2D, 0, 1, VIEW_STENCIL);
			if (!image->sampled_stencil)
				return 0;
			images[stage].imageView = image->sampled_stencil;
		}
		images[stage].imageLayout = (ro_depth && image == ro_depth) ?
			VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL;
		sampled[stage] = image;
	}
	/* (its images used by this submission: destroyed after it) */
	for (stage = 0; stage < XGPU_VULKAN_TEXTURES; stage++)
		sampled[stage]->used = vk.serial;
	return 1;
}

/* the descriptor set of the stages' textures: the last draw's, one kept
with the same views and samplers (the game's draws come back to the same
few, frame after frame), or one written now */
static VkDescriptorSet texture_set_for(const struct xgpu_vulkan_texture textures[XGPU_VULKAN_TEXTURES],
	const struct xgpu_vulkan_image *ro_depth)
{
	VkDescriptorImageInfo images[XGPU_VULKAN_TEXTURES];
	VkWriteDescriptorSet writes[XGPU_VULKAN_TEXTURES];
	VkDescriptorSet set = VK_NULL_HANDLE;
	struct texture_set_key key;
	struct texture_set_entry *entry;
	uint32_t bucket;
	int stage;

	if (vk.last_texture_valid && last_texture_ro_depth == ro_depth &&
		!memcmp(vk.last_textures, textures, sizeof(vk.last_textures)))
		return vk.last_texture_set;
	if (!texture_images(textures, images, ro_depth))
		return VK_NULL_HANDLE;
	memset(&key, 0, sizeof(key));
	for (stage = 0; stage < XGPU_VULKAN_TEXTURES; stage++)
	{
		key.views[stage] = images[stage].imageView;
		key.samplers[stage] = images[stage].sampler;
		key.numbers[stage] = (textures[stage].image && textures[stage].image->sampled ? textures[stage].image :
			vk.stand_ins[textures[stage].kind & 3])->number;
		if (images[stage].imageLayout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL)
			key.numbers[stage] |= ((uint64_t)1u << 63);
	}
	bucket = (uint32_t)(bytes_hash64(&key, sizeof(key)) % TEXTURE_SET_BUCKETS);
	entry = texture_set_find(&key, bucket);
	if (entry)
	{
		entry->used = vk.serial;
		memcpy(vk.last_textures, textures, sizeof(vk.last_textures));
		vk.last_texture_set = entry->set;
		vk.last_texture_valid = 1;
		last_texture_ro_depth = ro_depth;
		vk.statistics.texture_sets_reused++;
		return entry->set;
	}
	/* (a kept one, else one of the slot's pools, good for this submission
	alone) */
	entry = texture_set_take(&key, bucket);
	if (entry)
	{
		entry->used = vk.serial;
		set = entry->set;
	}
	else
	{
		set = set_allocate(vk.texture_layout);
	}
	if (!set)
		return VK_NULL_HANDLE;
	memset(writes, 0, sizeof(writes));
	/* One write per binding: PowerVR's Android driver does not reliably
	advance across bindings when one write contains all four descriptors. */
	for (stage = 0; stage < XGPU_VULKAN_TEXTURES; stage++)
	{
		writes[stage].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[stage].dstSet = set;
		writes[stage].dstBinding = stage;
		writes[stage].descriptorCount = 1;
		writes[stage].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		writes[stage].pImageInfo = &images[stage];
	}
	vkUpdateDescriptorSets(vk.device, XGPU_VULKAN_TEXTURES, writes, 0, NULL);
	memcpy(vk.last_textures, textures, sizeof(vk.last_textures));
	vk.last_texture_set = set;
	vk.last_texture_valid = 1;
	last_texture_ro_depth = ro_depth;
	vk.statistics.texture_sets_written++;
	return set;
}

static VkDescriptorSet texture_set(const struct xgpu_vulkan_texture textures[XGPU_VULKAN_TEXTURES])
{
	return texture_set_for(textures, NULL);
}

/* (the stages' textures pushed into this command buffer, unless its previous
draw pushed the same ones) */
static int texture_push(VkCommandBuffer commands, const struct xgpu_vulkan_texture textures[XGPU_VULKAN_TEXTURES],
	const struct xgpu_vulkan_image *ro_depth)
{
	VkDescriptorImageInfo images[XGPU_VULKAN_TEXTURES];
	VkWriteDescriptorSet writes[XGPU_VULKAN_TEXTURES];
	int stage;

	if (vk.pushed_textures_valid && pushed_texture_ro_depth == ro_depth &&
		!memcmp(vk.pushed_textures, textures, sizeof(vk.pushed_textures)))
		return 1;
	if (!texture_images(textures, images, ro_depth))
		return 0;
	memset(writes, 0, sizeof(writes));
	/* (one write per binding: PowerVR does not reliably advance over a
	multi-binding write, as texture_set) */
	for (stage = 0; stage < XGPU_VULKAN_TEXTURES; stage++)
	{
		writes[stage].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[stage].dstBinding = (uint32_t)stage;
		writes[stage].descriptorCount = 1;
		writes[stage].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		writes[stage].pImageInfo = &images[stage];
	}
	vkCmdPushDescriptorSetKHR(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, vk.pipeline_layout, 1, XGPU_VULKAN_TEXTURES, writes);
	memcpy(vk.pushed_textures, textures, sizeof(vk.pushed_textures));
	vk.pushed_textures_valid = 1;
	pushed_texture_ro_depth = ro_depth;
	return 1;
}

static VkPrimitiveTopology topology_of(uint8_t topology)
{
	switch (topology)
	{
	case XGPU_VULKAN_TOPOLOGY_POINTS: return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
	case XGPU_VULKAN_TOPOLOGY_LINES: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
	case XGPU_VULKAN_TOPOLOGY_LINE_STRIP: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
	case XGPU_VULKAN_TOPOLOGY_TRIANGLE_STRIP: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
	case XGPU_VULKAN_TOPOLOGY_TRIANGLE_FAN: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
	default: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
	}
}

/* ---------- the replay's ID buffer (xgpu_vulkan_inspect_*)

Each draw of a frame's into the target it presents (its image, or its
multisampled image) between the stream's handing it on and its end
(xgpu_vulkan_inspect_next) is drawn in a pass of its own: before it the
target is copied (a multisampled one resolved), after it the copy is
compared with the target (resolved again) by xgpu_vulkan_inspect_shader.c's
pass, which puts the draw's number on top of the stacks of the pixels it
changed. The ID image is a 2D array of R32_UINT, a layer for each place
of the stacks. The work is the main command buffer's, in order with the
draws (outside their passes: the pass breaks here are the replay's alone,
and the stores between them are kept). */

extern const uint32_t xgpu_vulkan_inspect_shader[];
extern const size_t xgpu_vulkan_inspect_shader_size;

#define INSPECT_SETS 64

static struct
{
	/* a frame's (begin to end); the next draw's number (armed: the
	stream's draw being handed on), and its target's images */
	int active, armed, failed, cleared;
	uint32_t depth, number;
	struct xgpu_vulkan_image *image, *multisampled;
	/* the pass: made once */
	VkDescriptorSetLayout set_layout;
	VkPipelineLayout layout;
	VkPipeline pipeline;
	VkDescriptorPool pool;
	VkSampler sampler;
	/* the target's copies (before, and after: a multisampled one's
	resolve) and the ID image, of its size and format */
	struct xgpu_vulkan_image *before, *after;
	VkImage ids;
	struct allocation ids_memory;
	VkImageView ids_view;
	uint32_t width, height, layers;
	uint8_t format;
	/* the sets written, by the image compared after (its number) */
	struct
	{
		uint64_t number;
		VkDescriptorSet set;
	} sets[INSPECT_SETS];
	uint32_t set_count;
} inspect;

static int inspect_pass_make(void)
{
	VkDescriptorSetLayoutBinding bindings[3];
	VkDescriptorSetLayoutCreateInfo set_info;
	VkPushConstantRange push;
	VkPipelineLayoutCreateInfo layout_info;
	VkShaderModuleCreateInfo module_info;
	VkShaderModule module;
	VkComputePipelineCreateInfo pipeline_info;
	VkDescriptorPoolSize sizes[2];
	VkDescriptorPoolCreateInfo pool_info;
	struct xgpu_vulkan_sampler_description sampler;
	int index;

	if (inspect.pipeline)
		return 1;
	memset(bindings, 0, sizeof(bindings));
	for (index = 0; index < 3; index++)
	{
		bindings[index].binding = (uint32_t)index;
		bindings[index].descriptorType = index < 2 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER :
			VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
		bindings[index].descriptorCount = 1;
		bindings[index].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	}
	memset(&set_info, 0, sizeof(set_info));
	set_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	set_info.bindingCount = 3;
	set_info.pBindings = bindings;
	if (!check(vkCreateDescriptorSetLayout(vk.device, &set_info, NULL, &inspect.set_layout),
		"vkCreateDescriptorSetLayout (inspect)"))
		return 0;
	memset(&push, 0, sizeof(push));
	push.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	push.size = 24;
	memset(&layout_info, 0, sizeof(layout_info));
	layout_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	layout_info.setLayoutCount = 1;
	layout_info.pSetLayouts = &inspect.set_layout;
	layout_info.pushConstantRangeCount = 1;
	layout_info.pPushConstantRanges = &push;
	if (!check(vkCreatePipelineLayout(vk.device, &layout_info, NULL, &inspect.layout), "vkCreatePipelineLayout (inspect)"))
		return 0;
	memset(&module_info, 0, sizeof(module_info));
	module_info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	module_info.codeSize = xgpu_vulkan_inspect_shader_size;
	module_info.pCode = xgpu_vulkan_inspect_shader;
	if (!check(vkCreateShaderModule(vk.device, &module_info, NULL, &module), "vkCreateShaderModule (inspect)"))
		return 0;
	memset(&pipeline_info, 0, sizeof(pipeline_info));
	pipeline_info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
	pipeline_info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	pipeline_info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	pipeline_info.stage.module = module;
	pipeline_info.stage.pName = "main";
	pipeline_info.layout = inspect.layout;
	/* (the module is kept: a pass made once) */
	{
		VkResult inspect_result;

		pipeline_cache_rdlock();
		inspect_result = vkCreateComputePipelines(vk.device, vk.pipeline_cache, 1, &pipeline_info, NULL, &inspect.pipeline);
		pipeline_cache_rdunlock();
		if (!check(inspect_result, "vkCreateComputePipelines (inspect)"))
			return 0;
	}
	xgpu_vulkan_pipeline_cache_grew(1);
	sizes[0].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	sizes[0].descriptorCount = INSPECT_SETS * 2;
	sizes[1].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
	sizes[1].descriptorCount = INSPECT_SETS;
	memset(&pool_info, 0, sizeof(pool_info));
	pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool_info.maxSets = INSPECT_SETS;
	pool_info.poolSizeCount = 2;
	pool_info.pPoolSizes = sizes;
	if (!check(vkCreateDescriptorPool(vk.device, &pool_info, NULL, &inspect.pool), "vkCreateDescriptorPool (inspect)"))
		return 0;
	memset(&sampler, 0, sizeof(sampler));
	sampler.minify = sampler.magnify = XGPU_VULKAN_FILTER_POINT;
	sampler.mip = XGPU_VULKAN_MIP_NONE;
	sampler.anisotropy = 1;
	inspect.sampler = xgpu_vulkan_sampler(&sampler);
	return inspect.sampler != VK_NULL_HANDLE;
}

/* the copies and the ID image, of the image's size and format (made again
for another: the GPU waited for first) */
static int inspect_images_make(const struct xgpu_vulkan_image *image)
{
	struct xgpu_vulkan_image_description description;
	VkImageCreateInfo info;
	VkImageViewCreateInfo view;
	VkMemoryRequirements requirements;

	if (inspect.before && inspect.width == image->description.width && inspect.height == image->description.height &&
		inspect.format == image->description.format && inspect.layers == inspect.depth)
		return 1;
	xgpu_vulkan_wait(xgpu_vulkan_fence());
	if (inspect.before)
		xgpu_vulkan_image_destroy(inspect.before);
	if (inspect.after)
		xgpu_vulkan_image_destroy(inspect.after);
	inspect.before = inspect.after = NULL;
	if (inspect.ids_view)
		vkDestroyImageView(vk.device, inspect.ids_view, NULL);
	if (inspect.ids)
	{
		vkDestroyImage(vk.device, inspect.ids, NULL);
		memory_release(&inspect.ids_memory);
	}
	inspect.ids = VK_NULL_HANDLE;
	inspect.ids_view = VK_NULL_HANDLE;
	vkResetDescriptorPool(vk.device, inspect.pool, 0);
	inspect.set_count = 0;
	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.format = image->description.format;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED;
	description.width = image->description.width;
	description.height = image->description.height;
	description.depth_or_layers = 1;
	description.levels = 1;
	inspect.before = xgpu_vulkan_image_create(&description);
	inspect.after = xgpu_vulkan_image_create(&description);
	if (!inspect.before || !inspect.after)
		return 0;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	info.imageType = VK_IMAGE_TYPE_2D;
	info.format = VK_FORMAT_R32_UINT;
	info.extent.width = description.width;
	info.extent.height = description.height;
	info.extent.depth = 1;
	info.mipLevels = 1;
	info.arrayLayers = inspect.depth;
	info.samples = VK_SAMPLE_COUNT_1_BIT;
	info.tiling = VK_IMAGE_TILING_OPTIMAL;
	info.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	if (!check(vkCreateImage(vk.device, &info, NULL, &inspect.ids), "vkCreateImage (inspect)"))
	{
		inspect.ids = VK_NULL_HANDLE;
		return 0;
	}
	vkGetImageMemoryRequirements(vk.device, inspect.ids, &requirements);
	if (!memory_for(&requirements, &inspect.ids_memory) ||
		!check(vkBindImageMemory(vk.device, inspect.ids, inspect.ids_memory.memory, inspect.ids_memory.offset),
			"vkBindImageMemory (inspect)"))
		return 0;
	memset(&view, 0, sizeof(view));
	view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view.image = inspect.ids;
	view.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
	view.format = VK_FORMAT_R32_UINT;
	view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	view.subresourceRange.levelCount = 1;
	view.subresourceRange.layerCount = inspect.depth;
	if (!check(vkCreateImageView(vk.device, &view, NULL, &inspect.ids_view), "vkCreateImageView (inspect)"))
		return 0;
	{
		VkCommandBuffer commands = early_commands();
		VkImageMemoryBarrier transition;

		memset(&transition, 0, sizeof(transition));
		transition.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
		transition.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		transition.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		transition.newLayout = VK_IMAGE_LAYOUT_GENERAL;
		transition.srcQueueFamilyIndex = transition.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		transition.image = inspect.ids;
		transition.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		transition.subresourceRange.levelCount = 1;
		transition.subresourceRange.layerCount = inspect.depth;
		vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0,
			NULL, 1, &transition);
	}
	inspect.width = description.width;
	inspect.height = description.height;
	inspect.format = description.format;
	inspect.layers = inspect.depth;
	return 1;
}

/* the set comparing the copy before with compared (the target, or the
copy after) */
static VkDescriptorSet inspect_set(struct xgpu_vulkan_image *compared)
{
	VkDescriptorSetAllocateInfo allocate;
	VkDescriptorImageInfo images[3];
	VkWriteDescriptorSet writes[3];
	VkDescriptorSet set;
	uint32_t index;

	for (index = 0; index < inspect.set_count; index++)
	{
		if (inspect.sets[index].number == compared->number)
			return inspect.sets[index].set;
	}
	if (inspect.set_count == INSPECT_SETS)
		return VK_NULL_HANDLE;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocate.descriptorPool = inspect.pool;
	allocate.descriptorSetCount = 1;
	allocate.pSetLayouts = &inspect.set_layout;
	if (!check(vkAllocateDescriptorSets(vk.device, &allocate, &set), "vkAllocateDescriptorSets (inspect)"))
		return VK_NULL_HANDLE;
	memset(images, 0, sizeof(images));
	images[0].sampler = images[1].sampler = inspect.sampler;
	images[0].imageView = inspect.before->sampled;
	images[1].imageView = compared->sampled;
	images[2].imageView = inspect.ids_view;
	images[0].imageLayout = images[1].imageLayout = images[2].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	memset(writes, 0, sizeof(writes));
	for (index = 0; index < 3; index++)
	{
		writes[index].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[index].dstSet = set;
		writes[index].dstBinding = index;
		writes[index].descriptorCount = 1;
		writes[index].descriptorType = index < 2 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER :
			VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
		writes[index].pImageInfo = &images[index];
	}
	vkUpdateDescriptorSets(vk.device, 3, writes, 0, NULL);
	inspect.sets[inspect.set_count].number = compared->number;
	inspect.sets[inspect.set_count].set = set;
	inspect.set_count++;
	return set;
}

/* the draw's target, where it is the one looked at (a 2D image's first
layer): the target bound, else NULL */
static struct xgpu_vulkan_image *inspect_looked(void)
{
	struct xgpu_vulkan_image *color = vk.color;

	if (!inspect.active || !inspect.armed || inspect.failed || !color || vk.layer || vk.views > 1 ||
		(color != inspect.image && color != inspect.multisampled) || color->transient)
		return NULL;
	return color;
}

/* everything before it done with, before the transfer and the pass after */
#define INSPECT_STAGES (VK_PIPELINE_STAGE_ALL_COMMANDS_BIT)
#define INSPECT_ACCESS (VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT)

/* the image resolved into, or copied into, to */
static void inspect_copy(VkCommandBuffer commands, struct xgpu_vulkan_image *image, struct xgpu_vulkan_image *to)
{
	vk.transfer_unnumbered = 1;
	if (image->description.samples > 1)
	{
		VkImageResolve resolve;

		memset(&resolve, 0, sizeof(resolve));
		resolve.srcSubresource.aspectMask = resolve.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		resolve.srcSubresource.layerCount = resolve.dstSubresource.layerCount = 1;
		resolve.extent.width = inspect.width;
		resolve.extent.height = inspect.height;
		resolve.extent.depth = 1;
		vkCmdResolveImage(commands, image->image, VK_IMAGE_LAYOUT_GENERAL, to->image, VK_IMAGE_LAYOUT_GENERAL, 1,
			&resolve);
	}
	else
	{
		VkImageCopy copy;

		memset(&copy, 0, sizeof(copy));
		copy.srcSubresource.aspectMask = copy.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		copy.srcSubresource.layerCount = copy.dstSubresource.layerCount = 1;
		copy.extent.width = inspect.width;
		copy.extent.height = inspect.height;
		copy.extent.depth = 1;
		vkCmdCopyImage(commands, image->image, VK_IMAGE_LAYOUT_GENERAL, to->image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
	}
}

static void inspect_before(struct xgpu_vulkan_image *image)
{
	VkCommandBuffer commands;

	/* (the pass ended first: an image made again waits for the GPU, the
	work so far submitted) */
	main_commands();
	if (!inspect_pass_make() || !inspect_images_make(image))
	{
		inspect.failed = 1;
		host_logf(HOST_LOG_WARN, "vulkan: the replay's ID buffer cannot be made");
		return;
	}
	commands = main_commands();
	image_use(image);
	image_use(inspect.before);
	barrier(commands, INSPECT_STAGES, INSPECT_ACCESS, VK_PIPELINE_STAGE_TRANSFER_BIT, INSPECT_ACCESS);
	if (!inspect.cleared)
	{
		VkClearColorValue zero;
		VkImageSubresourceRange range;

		memset(&zero, 0, sizeof(zero));
		memset(&range, 0, sizeof(range));
		range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		range.levelCount = 1;
		range.layerCount = inspect.depth;
		vkCmdClearColorImage(commands, inspect.ids, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &range);
		inspect.cleared = 1;
	}
	inspect_copy(commands, image, inspect.before);
	barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, INSPECT_ACCESS, INSPECT_STAGES, INSPECT_ACCESS);
}

static void inspect_after(struct xgpu_vulkan_image *image)
{
	VkCommandBuffer commands;
	struct xgpu_vulkan_image *compared = image->description.samples > 1 ? inspect.after : image;
	VkDescriptorSet set;
	uint32_t push[6];

	/* (its compute pass and copies take no numbers: inspect_copy) */
	vk.transfer_unnumbered = 1;
	if (inspect.failed)
		return;
	commands = main_commands();
	image_use(image);
	barrier(commands, INSPECT_STAGES, INSPECT_ACCESS, VK_PIPELINE_STAGE_TRANSFER_BIT |
		VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, INSPECT_ACCESS);
	if (compared != image)
	{
		inspect_copy(commands, image, compared);
		barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, INSPECT_ACCESS, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
			INSPECT_ACCESS);
	}
	set = inspect_set(compared);
	if (!set)
	{
		inspect.failed = 1;
		return;
	}
	vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, inspect.pipeline);
	vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, inspect.layout, 0, 1, &set, 0, NULL);
	push[0] = push[1] = 0;
	push[2] = inspect.width;
	push[3] = inspect.height;
	push[4] = inspect.number + 1;
	push[5] = inspect.depth;
	vkCmdPushConstants(commands, inspect.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), push);
	vkCmdDispatch(commands, (inspect.width + 7) / 8, (inspect.height + 7) / 8, 1);
	barrier(commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, INSPECT_ACCESS, INSPECT_STAGES, INSPECT_ACCESS);
	/* (the draws after it bind their state again: the compute pipeline
	took the bind point's descriptor sets' place in the command buffer) */
	vk.bound_pipeline = VK_NULL_HANDLE;
	memset(&vk.bound, 0, sizeof(vk.bound));
}

int xgpu_vulkan_inspect_begin(uint32_t depth)
{
	inspect.image = inspect.multisampled = NULL;
	inspect.depth = depth ? depth : 1;
	inspect.active = 1;
	inspect.armed = inspect.failed = inspect.cleared = 0;
	return 1;
}

void xgpu_vulkan_inspect_next(uint32_t number, struct xgpu_vulkan_image *image, struct xgpu_vulkan_image *multisampled)
{
	inspect.armed = number != UINT32_MAX;
	inspect.number = number;
	inspect.image = image;
	inspect.multisampled = multisampled;
}

uint32_t *xgpu_vulkan_inspect_read(struct xgpu_vulkan_image *image, uint32_t *width, uint32_t *height)
{
	VkDeviceSize layer_size, size;
	VkCommandBuffer commands;
	VkBufferImageCopy copy;
	uint32_t *ids, layer;
	size_t pixel, pixels;

	if (!inspect.active || inspect.failed || !image)
		return NULL;
	*width = image->description.width;
	*height = image->description.height;
	pixels = (size_t)*width * *height;
	ids = calloc(pixels * inspect.depth, sizeof(*ids));
	if (!ids)
		return NULL;
	/* (no draw was looked at: none drew into the target) */
	if (!inspect.before || !inspect.cleared || inspect.width != *width || inspect.height != *height)
		return ids;
	layer_size = (VkDeviceSize)pixels * 4;
	size = layer_size * inspect.depth;
	if (size > vk.readback_size)
	{
		if (vk.readback)
		{
			vkDestroyBuffer(vk.device, vk.readback, NULL);
			memory_release(&vk.readback_memory);
			vk.readback = VK_NULL_HANDLE;
		}
		if (!buffer_make(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, BUFFER_READBACK, &vk.readback, &vk.readback_memory,
			(void **)&vk.readback_mapped, NULL))
		{
			vk.readback_size = 0;
			free(ids);
			return NULL;
		}
		vk.readback_size = size;
	}
	commands = main_commands();
	barrier(commands, INSPECT_STAGES, INSPECT_ACCESS, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
	memset(&copy, 0, sizeof(copy));
	copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.imageSubresource.layerCount = inspect.depth;
	copy.imageExtent.width = *width;
	copy.imageExtent.height = *height;
	copy.imageExtent.depth = 1;
	vkCmdCopyImageToBuffer(commands, inspect.ids, VK_IMAGE_LAYOUT_GENERAL, vk.readback, 1, &copy);
	barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
		VK_ACCESS_HOST_READ_BIT);
	xgpu_vulkan_wait(xgpu_vulkan_fence());
	/* (layer by layer, into each pixel's stack) */
	for (layer = 0; layer < inspect.depth; layer++)
	{
		const uint32_t *from = (const uint32_t *)(vk.readback_mapped + layer * layer_size);

		for (pixel = 0; pixel < pixels; pixel++)
			ids[pixel * inspect.depth + layer] = from[pixel];
	}
	return ids;
}

void xgpu_vulkan_inspect_end(void)
{
	inspect.active = inspect.armed = 0;
	inspect.image = inspect.multisampled = NULL;
}

static void draw_body(const struct xgpu_vulkan_draw *draw);

void xgpu_vulkan_draw(const struct xgpu_vulkan_draw *draw)
{
	struct xgpu_vulkan_image *looked = inspect_looked();

	if (xgpu_vulkan_dlss_rr_linear_pending())
	{
		int stage;
		if (vk.color)
			xgpu_vulkan_dlss_rr_flush_linear(vk.color);
		for (stage = 0; stage < 4 && xgpu_vulkan_dlss_rr_linear_pending(); stage++)
			if (draw->textures[stage].image)
				xgpu_vulkan_dlss_rr_flush_linear(draw->textures[stage].image);
	}
	if (!looked)
	{
		draw_body(draw);
		return;
	}
	inspect_before(looked);
	draw_body(draw);
	/* (its pass ended: the comparison is outside it) */
	inspect_after(looked);
}

/* HALO_VULKAN_HDR_SERIAL (checking display.hdr's reads: each triangle
ordered after the one before), -1 until read */
static int hdr_serial = -1;

static void draw_body(const struct xgpu_vulkan_draw *draw)
{
	const struct xgpu_vulkan_dynamic_state *dynamic = draw->dynamic;
	VkCommandBuffer commands;
	VkViewport viewport;
	VkRect2D scissor;
	VkDescriptorSet sets[2];
	VkPipelineLayout active_layout;
	uint8_t layout_kind;
	uint32_t offsets[2], index;
	int32_t left, top, right, bottom;

	if (!draw->pipeline || !draw->count || dynamic->viewport[2] <= 0 || dynamic->viewport[3] <= 0)
		return;
	layout_kind = (vk.bound_pipeline == draw->pipeline && vk.bound.layout) ?
		vk.bound.layout_kind : pipeline_layout_kind_of(draw->pipeline);
	active_layout = layout_kind == XGPU_VULKAN_LAYOUT_HOST_PASS ?
		vk.host_pass_layout : vk.pipeline_layout;
	/* A draw that samples the depth attachment it is tested against (soft
	effects, halos, shadows, refraction) runs in a read-only depth pass that
	writes neither depth nor stencil (transitioned to
	VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL when HALO_VULKAN_READONLY_DEPTH
	is enabled on direct passes), which draws that write neither may share; one
	that writes depth or stencil splits the pass cleanly back to GENERAL. */
	recording_begin();
	if (vk.pass_active && ((draw->reads_depth && !vk.pass_reads_depth) || (draw->writes_depth && vk.pass_reads_depth)))
		pass_end();
	if (!vk.pass_active)
	{
		int want_ro = draw->reads_depth && !draw->writes_depth && vk.depth;

		if (!want_ro && !draw->writes_depth && vk.depth && (next_pass_hints & XGPU_VK_HINT_DEPTH_SAMPLE_RO) &&
			xgpu_vulkan_readonly_depth_active() && vk.depth->description.samples <= 1)
			want_ro = 1;
		vk.pass_reads_depth = want_ro;
	}
	if (layout_kind == XGPU_VULKAN_LAYOUT_GAME && !vk.push_textures)
	{
		const struct xgpu_vulkan_image *ro_depth = (vk.pass_reads_depth && xgpu_vulkan_readonly_depth_active() &&
			vk.depth && vk.depth->description.samples <= 1) ? vk.depth : NULL;

		sets[1] = texture_set_for(draw->textures, ro_depth);
		if (!sets[1])
		{
			if (!vk.pass_active)
				vk.pass_reads_depth = 0;
			return;
		}
	}
	if (!pass_begin(0, NULL, 0.0f, 0))
	{
		vk.pass_reads_depth = 0;
		return;
	}
	/* (with discards: what the draw samples, used in this pass) */
	if (vk.deferred)
	{
		if (layout_kind == XGPU_VULKAN_LAYOUT_GAME)
		{
			for (index = 0; index < 4; index++)
				image_use(draw->textures[index].image);
		}
		/* (and the enhanced dynamic lights' cells, which the draws' set
		names: no upload of them put aside before this pass) */
		if (draw->dynamic_lights)
		{
			image_use(vk.lights_cells);
			image_use(vk.flashlight_shadow);
		}
		/* (and display.ambient_occlusion "world"'s) */
		if (draw->ambient_occlusion)
		{
			image_use(xgpu_vulkan_world_ao_field_image());
			image_use(xgpu_vulkan_world_ao_table_image());
			image_use(xgpu_vulkan_world_ao_scenery_image());
			image_use(xgpu_vulkan_world_ao_objects_image());
		}
	}
	commands = vk.pass_commands;
	if (vk.bound_pipeline != draw->pipeline)
	{
		vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, draw->pipeline);
		vk.bound_pipeline = draw->pipeline;
	}
	/* Vulkan Descriptor Set Compatibility: vk.pipeline_layout (GAME) and
	vk.host_pass_layout (HOST_PASS) share set 0 (vk.draw_layout), so set 0
	remains compatible across switches, while sets >= 1 differ and must be
	invalidated so they re-bind under the new VkPipelineLayout. */
	if (vk.bound.layout != active_layout)
	{
		if (vk.bound.layout != VK_NULL_HANDLE)
		{
			vk.bound.sets[1] = VK_NULL_HANDLE;
			vk.bound.input = VK_NULL_HANDLE;
			vk.bound.occlusion = VK_NULL_HANDLE;
			vk.bound.hits = VK_NULL_HANDLE;
			vk.pushed_textures_valid = 0;
		}
		vk.bound.layout = active_layout;
		vk.bound.layout_kind = layout_kind;
	}
	if (layout_kind == XGPU_VULKAN_LAYOUT_GAME && vk.push_textures &&
		!texture_push(commands, draw->textures, pass_depth_ro_image))
		return;
	{
		VkPrimitiveTopology topology = topology_of(draw->topology);

		/* fast path: skip viewport/scissor recomputation and individual dynamic-state
		memcmp calls when the incoming dynamic state and pass dimensions match the last
		bound draw */
		if (vk.bound.dynamic && vk.bound.last_pass_width == vk.pass_width &&
			vk.bound.last_pass_height == vk.pass_height &&
			!memcmp(&vk.bound.last_dynamic, dynamic, sizeof(*dynamic)))
		{
			if (vk.pass_clear.active)
				pass_clear_drawn(vk.bound.scissor.offset.x, vk.bound.scissor.offset.y,
					vk.bound.scissor.offset.x + (int32_t)vk.bound.scissor.extent.width,
					vk.bound.scissor.offset.y + (int32_t)vk.bound.scissor.extent.height);
			if (vk.bound.topology != topology)
			{
				vkCmdSetPrimitiveTopology(commands, topology);
				vk.bound.topology = topology;
			}
		}
		else
		{
			viewport.x = (float)dynamic->viewport[0];
			viewport.y = (float)dynamic->viewport[1];
			viewport.width = (float)dynamic->viewport[2];
			viewport.height = (float)dynamic->viewport[3];
			viewport.minDepth = XGPU_VULKAN_REVERSED_DEPTH ? 1.0f - dynamic->depth_range[1] : dynamic->depth_range[0];
			viewport.maxDepth = XGPU_VULKAN_REVERSED_DEPTH ? 1.0f - dynamic->depth_range[0] : dynamic->depth_range[1];
			/* (the scissor rectangle where it is one, else the whole target, as
			OpenGL's scissor test is enabled; inside the targets) */
			if (dynamic->scissor[2] > 0 && dynamic->scissor[3] > 0)
			{
				left = dynamic->scissor[0];
				top = dynamic->scissor[1];
				right = left + dynamic->scissor[2];
				bottom = top + dynamic->scissor[3];
			}
			else
			{
				left = top = 0;
				right = (int32_t)vk.pass_width;
				bottom = (int32_t)vk.pass_height;
			}
			if (left < 0)
				left = 0;
			if (top < 0)
				top = 0;
			if (right > (int32_t)vk.pass_width)
				right = (int32_t)vk.pass_width;
			if (bottom > (int32_t)vk.pass_height)
				bottom = (int32_t)vk.pass_height;
			if (right <= left || bottom <= top)
				return;
			pass_clear_drawn(left, top, right, bottom);
			scissor.offset.x = left;
			scissor.offset.y = top;
			scissor.extent.width = (uint32_t)(right - left);
			scissor.extent.height = (uint32_t)(bottom - top);
			/* (each only where it differs from what the command buffer has: the
			game's draws mostly repeat their neighbours' state) */
			if (!vk.bound.dynamic || memcmp(&vk.bound.viewport, &viewport, sizeof(viewport)))
			{
				vkCmdSetViewport(commands, 0, 1, &viewport);
				vk.bound.viewport = viewport;
			}
			if (!vk.bound.dynamic || memcmp(&vk.bound.scissor, &scissor, sizeof(scissor)))
			{
				vkCmdSetScissor(commands, 0, 1, &scissor);
				vk.bound.scissor = scissor;
			}
			if (!vk.bound.dynamic || memcmp(vk.bound.depth_bias, dynamic->depth_bias, sizeof(vk.bound.depth_bias)))
			{
				/* (reversed: the constant bias the shaders', the slope's turned) */
				if (XGPU_VULKAN_REVERSED_DEPTH)
					vkCmdSetDepthBias(commands, 0.0f, 0.0f, -dynamic->depth_bias[0]);
				else
					vkCmdSetDepthBias(commands, dynamic->depth_bias[1], 0.0f, dynamic->depth_bias[0]);
				memcpy(vk.bound.depth_bias, dynamic->depth_bias, sizeof(vk.bound.depth_bias));
			}
			if (!vk.bound.dynamic || memcmp(vk.bound.blend, dynamic->blend_color, sizeof(vk.bound.blend)))
			{
				vkCmdSetBlendConstants(commands, dynamic->blend_color);
				memcpy(vk.bound.blend, dynamic->blend_color, sizeof(vk.bound.blend));
			}
			if (!vk.bound.dynamic || vk.bound.stencil_reference != (dynamic->stencil_reference & 0xff))
			{
				vkCmdSetStencilReference(commands, VK_STENCIL_FACE_FRONT_AND_BACK, dynamic->stencil_reference & 0xff);
				vk.bound.stencil_reference = dynamic->stencil_reference & 0xff;
			}
			if (!vk.bound.dynamic || vk.bound.topology != topology)
			{
				vkCmdSetPrimitiveTopology(commands, topology);
				vk.bound.topology = topology;
			}
			vk.bound.last_dynamic = *dynamic;
			vk.bound.last_pass_width = vk.pass_width;
			vk.bound.last_pass_height = vk.pass_height;
			vk.bound.dynamic = 1;
		}
	}
	/* display.hdr: a draw that reads its colour attachment binds it as its
	input, and, unless the device orders the reads in rasterization order,
	sees the pass's draws before it through a framebuffer-local barrier
	(local reads' dependency: a memory barrier between framebuffer-space
	stages, by region); an interlocked one, which reads and writes it as a
	storage image, the same, its shader's reads and writes (and the draws
	after it see its writes: below) */
	if (!draw->stores_color)
		color_stores_seen(commands);
	if (layout_kind == XGPU_VULKAN_LAYOUT_GAME && draw->reads_color)
	{
		VkDescriptorSet input = input_set();

		if (!input)
			return;
		/* (an interlocked draw right after another, none: the interlock
		orders the two draws' triangles over the same pixel as it orders one
		draw's, in primitive order, which runs on from one draw to the next
		in a pass, and their coherent reads and writes of the storage image
		inside it see each other's) */
		if (!vk.capabilities.raster_order && !(draw->stores_color && vk.color_stored))
		{
			VkMemoryBarrier local;

			memset(&local, 0, sizeof(local));
			local.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
			local.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
			local.dstAccessMask = draw->stores_color ? VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT :
				VK_ACCESS_INPUT_ATTACHMENT_READ_BIT;
			vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
				VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_DEPENDENCY_BY_REGION_BIT, 1, &local, 0, NULL, 0, NULL);
			vk.statistics.local_reads++;
		}
		if (vk.bound.input != input)
		{
			vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, active_layout, 2, 1, &input, 0, NULL);
			vk.bound.input = input;
		}
	}
	/* (display.ambient_occlusion "world": the field and block the draw
	lights by) */
	if (draw->ambient_occlusion)
	{
		VkDescriptorSet occlusion = occlusion_set();
		uint32_t occ_set = layout_kind == XGPU_VULKAN_LAYOUT_HOST_PASS ?
			XGPU_VULKAN_HOST_SET_OCCLUSION : XGPU_VULKAN_SET_OCCLUSION;

		if (!occlusion)
			return;
		if (vk.bound.occlusion != occlusion)
		{
			vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, active_layout,
				occ_set, 1, &occlusion, 0, NULL);
			vk.bound.occlusion = occlusion;
		}
		/* (and, with ray queries, what their hits read: xgpu_vulkan_rt.c) */
		if (vk.capabilities.ray_queries && xgpu_vulkan_rt_hit_layout())
		{
			VkDescriptorSet hits = xgpu_vulkan_rt_hit_set();
			uint32_t hit_set = layout_kind == XGPU_VULKAN_LAYOUT_HOST_PASS ?
				XGPU_VULKAN_HOST_SET_RT_HITS : XGPU_VULKAN_SET_RT_HITS;

			if (!hits)
				return;
			if (vk.bound.hits != hits)
			{
				vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, active_layout,
					hit_set, 1, &hits, 0, NULL);
				vk.bound.hits = hits;
			}
		}
	}
	/* (the lights written after this are written after it: in order) */
	if (draw->dynamic_lights)
	{
		vk.lights_block->used = vk.lights_cells->used = vk.serial;
		if (vk.flashlight_shadow)
			vk.flashlight_shadow->used = vk.serial;
	}
	sets[0] = vk.draw_set;
	offsets[0] = (uint32_t)draw->constants.offset;
	offsets[1] = (uint32_t)draw->uniforms.offset;
	if (layout_kind == XGPU_VULKAN_LAYOUT_HOST_PASS || vk.push_textures)
	{
		if (vk.bound.sets[0] != sets[0] || vk.bound.offsets[0] != offsets[0] || vk.bound.offsets[1] != offsets[1])
		{
			vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, active_layout, 0, 1, sets, 2, offsets);
			vk.bound.sets[0] = sets[0];
			vk.bound.offsets[0] = offsets[0];
			vk.bound.offsets[1] = offsets[1];
		}
	}
	else if (vk.bound.sets[0] != sets[0] || vk.bound.sets[1] != sets[1] ||
		vk.bound.offsets[0] != offsets[0] || vk.bound.offsets[1] != offsets[1])
	{
		vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, active_layout, 0, 2, sets, 2, offsets);
		vk.bound.sets[0] = sets[0];
		vk.bound.sets[1] = sets[1];
		vk.bound.offsets[0] = offsets[0];
		vk.bound.offsets[1] = offsets[1];
	}
	{
		uint32_t mask, binding = 0;

		for (mask = draw->bindings & ((1u << XGPU_VULKAN_BINDINGS) - 1u); mask; mask &= mask - 1u, binding++)
		{
			index = (uint32_t)__builtin_ctz(mask);
			if (!draw->vertices[index].buffer)
				continue;
			if (vk.bound.vertices[binding] == draw->vertices[index].buffer &&
				vk.bound.vertex_offsets[binding] == draw->vertices[index].offset)
				continue;
			vkCmdBindVertexBuffers(commands, binding, 1, &draw->vertices[index].buffer, &draw->vertices[index].offset);
			vk.bound.vertices[binding] = draw->vertices[index].buffer;
			vk.bound.vertex_offsets[binding] = draw->vertices[index].offset;
		}
	}
	kt_draw(commands, draw);
	if (draw->indices.buffer)
	{
		if (vk.bound.indices != draw->indices.buffer || vk.bound.index_offset != draw->indices.offset)
		{
			vkCmdBindIndexBuffer(commands, draw->indices.buffer, draw->indices.offset, VK_INDEX_TYPE_UINT16);
			vk.bound.indices = draw->indices.buffer;
			vk.bound.index_offset = draw->indices.offset;
		}
		draw_times_draw(commands, draw, 0);
		timing_draw_mark(commands, 0);
		/* (HALO_VULKAN_HDR_SERIAL read once: not a scan of the environment a
		draw) */
		if (draw->reads_color && hdr_serial < 0)
			hdr_serial = getenv("HALO_VULKAN_HDR_SERIAL") != NULL;
		if (draw->reads_color && hdr_serial > 0 && draw->topology == XGPU_VULKAN_TOPOLOGY_TRIANGLES)
		{
			uint32_t triangle;

			for (triangle = 0; triangle + 3 <= draw->count; triangle += 3)
			{
				VkMemoryBarrier local;

				memset(&local, 0, sizeof(local));
				local.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
				local.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
				local.dstAccessMask = VK_ACCESS_INPUT_ATTACHMENT_READ_BIT;
				vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
					VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_DEPENDENCY_BY_REGION_BIT, 1, &local, 0, NULL, 0, NULL);
				vkCmdDrawIndexed(commands, 3, 1, draw->first_index + triangle, draw->vertex_offset, 0);
			}
		}
		else
			vkCmdDrawIndexed(commands, draw->count, draw->instance_count ? draw->instance_count : 1u,
				draw->first_index, draw->vertex_offset, draw->first_instance);
	}
	else
	{
		draw_times_draw(commands, draw, 0);
		timing_draw_mark(commands, 0);
		vkCmdDraw(commands, draw->count, draw->instance_count ? draw->instance_count : 1u, 0, draw->first_instance);
	}
	draw_times_draw(commands, draw, 1);
	timing_draw_mark(commands, 1);
	/* (an interlocked draw's writes: seen by what comes after its run,
	color_stores_seen) */
	if (draw->stores_color)
	{
		vk.color_stored = 1;
		vk.statistics.color_stores++;
	}
	vk.statistics.draws++;
}

