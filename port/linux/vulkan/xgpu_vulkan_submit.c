/*
XGPU_VULKAN_SUBMIT.C

Timeline synchronization, completion watcher, deferred garbage collection,
command recording, pass transfers, discards segments, aside passes,
queue submissions, async compute queue, and NVIDIA Reflex (VK_NV_low_latency2).
*/

#include "xgpu_vulkan_internal.h"

/* ---------- the timeline */

XGPU_VK_HIDDEN uint64_t completed_serial(void)
{
	uint64_t value = vk.completed;

	if (vkGetSemaphoreCounterValue(vk.device, vk.timeline, &value) == VK_SUCCESS && value > vk.completed)
		vk.completed = value;
	return vk.completed;
}

/* whether the GPU has passed serial: completed_serial()'s answer, the
driver asked only where what it said last does not settle it. The timeline
only goes up, so a serial at or before the last value read has passed; it
is signalled only by submit, with the serial being recorded (vk.serial) and
then the next, so that one and later ones have not. (The render thread asks
for each record it plays, a thousand times a frame: a call into the driver
each time.) */
XGPU_VK_HIDDEN int serial_passed(uint64_t serial)
{
	if (serial <= vk.completed)
		return 1;
	if (serial >= vk.serial)
		return 0;
	return serial <= completed_serial();
}



/* (serial_wait) the GPU has not passed serial in SERIAL_STALL_NS: what is
known of it logged, for a GPU that hangs (an endless shader, a dispatch
beyond the device's limits: the driver may stop the work and never signal
the timeline, nor say the device is lost) to be found: the timeline's
value as the driver gives it now, the stuck submission's frame, semaphores
and named work, and where debug.kernel_times times its frame, the first of
its timestamps the GPU never wrote */
static void serial_stalled(uint64_t serial)
{
	const struct slot *slot = &vk.slots[serial % SLOTS];
	uint64_t value = 0;
	VkResult result = vkGetSemaphoreCounterValue(vk.device, vk.timeline, &value);
	char line[512];
	size_t used;
	uint32_t index;

	host_logf(HOST_LOG_ERROR, "vulkan: the GPU has not passed serial %llu in %llu s: the timeline at %llu (%s), "
		"%llu passed, %llu taken, frame %llu", (unsigned long long)serial,
		(unsigned long long)(SERIAL_STALL_NS / 1000000000ull), (unsigned long long)value, result_name(result),
		(unsigned long long)vk.completed, (unsigned long long)vk.serial, (unsigned long long)vk.frame);
	if (slot->serial != serial)
	{
		host_logf(HOST_LOG_ERROR, "vulkan: serial %llu: its slot holds %llu now, nothing more known",
			(unsigned long long)serial, (unsigned long long)slot->serial);
		return;
	}
	/* (submit's: the one queue, a present's acquire semaphore waited for at
	the transfer stage, its presentable semaphore signalled; none of the
	frames without a present) */
	host_logf(HOST_LOG_ERROR, "vulkan: serial %llu: frame %llu's, on the one queue, %u command buffers, "
		"waited for %s semaphore %p, signalled %s semaphore %p besides the timeline", (unsigned long long)serial,
		(unsigned long long)slot->frame, slot->buffers, slot->waited ? "the acquire" : "no",
		(void *)(uintptr_t)slot->waited, slot->signalled ? "the presentable" : "no",
		(void *)(uintptr_t)slot->signalled);
	used = 0;
	line[0] = 0;
	for (index = 0; index < slot->work_count; index++)
	{
		int wrote = slot->work_times[index] > 1 ?
			snprintf(line + used, sizeof(line) - used, "%s%s x%u", used ? ", " : "", slot->works[index],
				slot->work_times[index]) :
			snprintf(line + used, sizeof(line) - used, "%s%s", used ? ", " : "", slot->works[index]);

		if (wrote < 0 || (size_t)wrote >= sizeof(line) - used)
		{
			host_logf(HOST_LOG_ERROR, "vulkan: serial %llu's work: %s", (unsigned long long)serial, line);
			used = 0;
			line[0] = 0;
			index--;
			continue;
		}
		used += (size_t)wrote;
	}
	host_logf(HOST_LOG_ERROR, "vulkan: serial %llu's work: %s%s (%u more not named)", (unsigned long long)serial,
		line, slot->work_count ? "" : "none named", slot->works_dropped);
	kt_stalled(serial);
}

/* (xgpu_vulkan_work_timed) named work recorded into the submission being
recorded, for serial_stalled */
XGPU_VK_HIDDEN void slot_work(const char *name)
{
	struct slot *slot = vk.recording ? vk.slot : NULL;
	char text[SLOT_WORK_NAME];

	if (!slot || !name)
		return;
	if (vk.pass_owner && strcmp(vk.pass_owner, name))
		snprintf(text, sizeof(text), "%s %s", vk.pass_owner, name);
	else
		snprintf(text, sizeof(text), "%s", name);
	if (slot->work_count && !strcmp(slot->works[slot->work_count - 1], text))
		slot->work_times[slot->work_count - 1]++;
	else if (slot->work_count < SLOT_WORKS)
	{
		memcpy(slot->works[slot->work_count], text, sizeof(text));
		slot->work_times[slot->work_count++] = 1;
	}
	else
		slot->works_dropped++;
}

/* waits until the GPU has passed serial */
XGPU_VK_HIDDEN void serial_wait(uint64_t serial)
{
	VkSemaphoreWaitInfo info;
	VkResult result;
	uint64_t stalled;
	double started;

	if (serial_passed(serial))
		return;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
	info.semaphoreCount = 1;
	info.pSemaphores = &vk.timeline;
	info.pValues = &serial;
	started = host_load_trace_enabled() ? host_load_trace_clock(CLOCK_MONOTONIC) : -1.0;
	/* (a wait the GPU has not ended in SERIAL_STALL_NS: reported, then
	waited for still) */
	result = vkWaitSemaphores(vk.device, &info, SERIAL_STALL_NS);
	if (result == VK_TIMEOUT)
	{
		serial_stalled(serial);
		for (stalled = 1; (result = vkWaitSemaphores(vk.device, &info, SERIAL_STALL_NS)) == VK_TIMEOUT; stalled++)
			;
		host_logf(HOST_LOG_WARN, "vulkan: serial %llu passed after %llu s more", (unsigned long long)serial,
			(unsigned long long)(stalled * (SERIAL_STALL_NS / 1000000000ull)));
	}
	check(result, "vkWaitSemaphores");
	if (started >= 0.0)
	{
		double finished = host_load_trace_clock(CLOCK_MONOTONIC);

		if (finished >= started)
		{
			vk.statistics.waits++;
			vk.statistics.wait_seconds += finished - started;
		}
	}
	completed_serial();
	garbage_collect();
	ring_reclaim();
}

/* ---------- the timeline's watcher

The render thread does not wait for the GPU at a frame's end where it can
ask whether a fence has passed (xgpu_vulkan_fence_ready) and be told when
the GPU has done more (xgpu_vulkan_completion_notify): it plays the next
frame's records while the GPU draws this one. Vulkan has no completion
callback, so a thread waits on the timeline for whatever is submitted and
calls the function given after each submission the GPU has passed, with
the serial passed (0 for a lost device: only woken, the render thread's
own wait reports it). */

static struct
{
	pthread_t thread;
	pthread_mutex_t lock;
	pthread_cond_t wake;
	/* the newest serial submitted, and the newest the thread has seen done
	(written under the lock, atomically: xgpu_vulkan_fence_ready reads it
	without) */
	uint64_t wanted, seen;
	int started, stopping;
	void (*completed)(uint64_t serial);
} watcher = { .lock = PTHREAD_MUTEX_INITIALIZER, .wake = PTHREAD_COND_INITIALIZER };

static void *watcher_main(void *unused)
{
	(void)unused;
	pthread_mutex_lock(&watcher.lock);
	while (!watcher.stopping)
	{
		VkSemaphoreWaitInfo info;
		uint64_t next, value = 0;
		VkResult result;

		if (watcher.wanted <= watcher.seen)
		{
			pthread_cond_wait(&watcher.wake, &watcher.lock);
			continue;
		}
		next = watcher.seen + 1;
		pthread_mutex_unlock(&watcher.lock);
		memset(&info, 0, sizeof(info));
		info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
		info.semaphoreCount = 1;
		info.pSemaphores = &vk.timeline;
		info.pValues = &next;
		/* (a wait that ends by itself: the thread is stopped between two.
		Not through the calls' watch, which counts the render thread's:
		xgpu_vulkan_calls_watch) */
		result = vk_wait_semaphores_raw()(vk.device, &info, 50000000ULL);
		if (result == VK_SUCCESS && vk_get_semaphore_counter_raw()(
			vk.device, vk.timeline, &value) != VK_SUCCESS)
		{
			value = next;
		}
		pthread_mutex_lock(&watcher.lock);
		if (result == VK_SUCCESS)
		{
			if (value > watcher.seen)
				__atomic_store_n(&watcher.seen, value, __ATOMIC_RELEASE);
			value = watcher.seen;
			pthread_mutex_unlock(&watcher.lock);
			watcher.completed(value);
			pthread_mutex_lock(&watcher.lock);
		}
		else if (result != VK_TIMEOUT)
		{
			/* (a lost device: nothing more is waited for; the render thread's
			own wait reports it) */
			__atomic_store_n(&watcher.seen, watcher.wanted, __ATOMIC_RELEASE);
			pthread_mutex_unlock(&watcher.lock);
			watcher.completed(0);
			pthread_mutex_lock(&watcher.lock);
		}
	}
	pthread_mutex_unlock(&watcher.lock);
	return NULL;
}

static void watcher_submitted(uint64_t serial)
{
	if (!watcher.started)
		return;
	pthread_mutex_lock(&watcher.lock);
	if (serial > watcher.wanted)
	{
		watcher.wanted = serial;
		pthread_cond_signal(&watcher.wake);
	}
	pthread_mutex_unlock(&watcher.lock);
}

XGPU_VK_HIDDEN void watcher_stop(void)
{
	if (!watcher.started)
		return;
	pthread_mutex_lock(&watcher.lock);
	watcher.stopping = 1;
	pthread_cond_signal(&watcher.wake);
	pthread_mutex_unlock(&watcher.lock);
	pthread_join(watcher.thread, NULL);
	watcher.started = 0;
}

int xgpu_vulkan_completion_notify(void (*completed)(uint64_t serial))
{
	if (watcher.started || !completed || !vk.device)
		return watcher.started;
	watcher.completed = completed;
	watcher.stopping = 0;
	watcher.seen = watcher.wanted = completed_serial();
	watcher.started = pthread_create(&watcher.thread, NULL, watcher_main, NULL) == 0;
	return watcher.started;
}

/* (with the watcher: a fence it has not seen done is not asked of the
driver. The stream asks for its oldest fence between every two batches of
records it plays, which was most of a thousand calls a frame, nearly all
"not yet". The watcher waits for each fence submitted (watcher_submitted)
and, once it has seen it, calls the stream back, which asks again: so a
"not yet" here is followed by that call, as one from the driver was by the
stream's next look. A fence it has seen is asked of the driver as before,
whose count is at least the watcher's (the timeline only goes up), and a
lost device's (the watcher's seen set to all) gets the driver's answer) */
int xgpu_vulkan_fence_ready(uint64_t fence)
{
	if (fence <= vk.completed)
		return 1;
	if (watcher.started && fence > __atomic_load_n(&watcher.seen, __ATOMIC_ACQUIRE))
		return 0;
	return serial_passed(fence);
}

/* ---------- garbage */

/* latest async compute timeline value observed completed (non-blocking poll) */
static uint64_t async_completed_serial(void)
{
	uint64_t value = vk.async_completed;

	if (!vk.async_queue || vk.async_completed >= vk.async_serial ||
		!vk.async_timeline || !vkGetSemaphoreCounterValue)
		return vk.async_completed;
	if (vkGetSemaphoreCounterValue(vk.device, vk.async_timeline, &value) == VK_SUCCESS &&
		value > vk.async_completed)
		vk.async_completed = value;
	return vk.async_completed;
}

/* highest async compute serial submitted at or before graphics_serial (0 if none in flight) */
static uint64_t async_serial_up_to(uint64_t graphics_serial)
{
	uint64_t needed = 0;
	uint32_t index;

	if (!vk.async_queue || vk.async_serial <= vk.async_completed)
		return 0;
	for (index = 0; index < SLOTS; index++)
	{
		if (vk.async_serials[index] > needed && vk.async_graphics_serials[index] <= graphics_serial)
			needed = vk.async_serials[index];
	}
	return needed;
}

XGPU_VK_HIDDEN void garbage_add(const struct garbage *item)
{
	if (vk.garbage_count == vk.garbage_capacity)
	{
		uint32_t capacity = vk.garbage_capacity ? vk.garbage_capacity * 2 : 256;
		struct garbage *grown = realloc(vk.garbage, capacity * sizeof(*grown));

		if (!grown)
			return;
		vk.garbage = grown;
		vk.garbage_capacity = capacity;
	}
	vk.garbage[vk.garbage_count] = *item;
	vk.garbage[vk.garbage_count].async_serial = vk.async_serial;
	vk.garbage_count++;
}

static void garbage_free(struct garbage *item)
{
	switch (item->kind)
	{
	case _garbage_image:
		vkDestroyImage(vk.device, item->image, NULL);
		memory_release(&item->memory);
		break;
	case _garbage_buffer:
		vkDestroyBuffer(vk.device, item->buffer, NULL);
		memory_release(&item->memory);
		break;
	default:
		vkDestroyImageView(vk.device, item->view, NULL);
		break;
	}
}

XGPU_VK_HIDDEN void garbage_collect(void)
{
	uint64_t done = vk.completed;
	uint64_t async_done = async_completed_serial();
	uint32_t index = 0;

	while (index < vk.garbage_count)
	{
		if (vk.garbage[index].serial <= done && vk.garbage[index].async_serial <= async_done)
		{
			garbage_free(&vk.garbage[index]);
			vk.garbage[index] = vk.garbage[--vk.garbage_count];
		}
		else
		{
			index++;
		}
	}
}

/* ---------- recording */

XGPU_VK_HIDDEN void barrier(VkCommandBuffer commands, VkPipelineStageFlags source_stages, VkAccessFlags source_access,
	VkPipelineStageFlags destination_stages, VkAccessFlags destination_access)
{
	VkMemoryBarrier memory;

	memset(&memory, 0, sizeof(memory));
	memory.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	memory.srcAccessMask = source_access;
	memory.dstAccessMask = destination_access;
	vkCmdPipelineBarrier(commands, source_stages, destination_stages, 0, 1, &memory, 0, NULL, 0, NULL);
}

/* the barrier after a write to an image, or (vertex_read) to what a vertex
stage reads */
XGPU_VK_HIDDEN void written_barrier(VkCommandBuffer commands, VkPipelineStageFlags stages, VkAccessFlags access, int vertex_read)
{
	if (vertex_read || !vk.narrow_barriers)
		barrier(commands, stages, access, AFTER_STAGES, AFTER_ACCESS);
	else
		barrier(commands, stages, access, AFTER_IMAGE_STAGES, AFTER_IMAGE_ACCESS);
}

/* ---------- the transfers a pass waits for

A transfer of the main command buffer (a copy between images, an image's
levels made, the presentation's blit) is to be done before the pass that
samples or draws into its images. The barrier that says so was the
transfer's own, after it, and for the presentation's blit the next frame's
first. But a barrier names no image to a tile-based GPU's driver (Mesa's
V3DV): the next pass to begin waits for the last transfer queued, whichever
pass it is and whatever the transfer. So each frame's first pass waited for
the frame before to be presented (its blit, and the window system's copy
after it), and the passes after a copy for that copy behind them, though
only the frame's main pass uses any of them: on a Raspberry Pi 5 the
renderer sat idle for most of a millisecond of every frame, with the
shadows' and the other small passes ready to be drawn.

Where the frame's passes are recorded in segments (vk.deferred), the barrier
is put before the pass that needs it instead. The transfers are numbered in
the order they are recorded. An image holds the number of its last one, a
pass's segment the greatest of the images it uses (image_use,
attachment_use), a segment of work outside passes the greatest it holds.
As the segments are played, a pass that uses a transfer no barrier has put
before the passes yet is given that barrier, which puts every transfer
played so far before every pass after it. The frame's first barrier then
names no transfer as its source. The pixels are the same: only what waits
for what changes.

The early commands' transfers and the buffers' have no numbers: a vertex
stage may read what they write, and their own barriers put them before
everything, as before. Such a barrier is used by the first pass after it,
and where its submission had none the next one's first barrier is the one
of before (barrier_carried), as it is after a transfer that took no number
(the inspector's). */


static int transfers_tracked(void)
{
	return vk.narrow_barriers && vk.pass_transfers && vk.deferred;
}

/* a transfer recorded into these commands, which wrote and read the images
(either may be none): given its number, theirs and its segment's now; 0
where it has none (the early commands', or without segments) and its own
barrier must put it before the passes */
XGPU_VK_HIDDEN int transfer_numbered(VkCommandBuffer commands, struct xgpu_vulkan_image *written, struct xgpu_vulkan_image *read)
{
	struct segment *segment = vk.segment_open && vk.segment_count ? &vk.segments[vk.segment_count - 1] : NULL;

	if (!transfers_tracked() || !segment || segment->pass || segment->commands != commands)
		return 0;
	segment->transfer = ++vk.transfers;
	if (written)
		written->transfer = vk.transfers;
	if (read)
		read->transfer = vk.transfers;
	return 1;
}

/* the pass of this segment uses the image: after the image's last transfer */
XGPU_VK_HIDDEN void pass_uses_image(uint32_t segment, const struct xgpu_vulkan_image *image)
{
	if (image->transfer > vk.segments[segment].transfer)
		vk.segments[segment].transfer = image->transfer;
}

/* before a pass recorded with the work outside passes (a transient image's
clear, a resolve): after the transfers of what it draws into */
XGPU_VK_HIDDEN void pass_after_transfers(VkCommandBuffer commands, const struct xgpu_vulkan_image *image,
	const struct xgpu_vulkan_image *other)
{
	if (image->transfer || (other && other->transfer))
		barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
			PASS_STAGES, PASS_ACCESS);
}

XGPU_VK_HIDDEN void recording_begin(void)
{
	struct slot *slot;
	VkCommandBufferBeginInfo begin;

	if (vk.recording)
	{
		gpu_time_start();
		return;
	}
	slot = &vk.slots[vk.serial % SLOTS];
	if (slot->serial)
		serial_wait(slot->serial);
	vk.slot = slot;
	slot->serial = vk.serial;
	slot->ring_end = 0;
	slot->frame = vk.frame;
	slot->waited = slot->signalled = VK_NULL_HANDLE;
	slot->buffers = slot->work_count = slot->works_dropped = 0;
	vkResetCommandPool(vk.device, slot->pool, 0);
	/* (only the pools sets were allocated from: the others are empty) */
	if (slot->descriptor_pool_dirty)
	{
		uint32_t index;

		for (index = 0; index < slot->descriptor_pool_dirty; index++)
			vkResetDescriptorPool(vk.device, slot->descriptor_pools[index], 0);
	}
	slot->descriptor_pool_used = 0;
	slot->descriptor_pool_dirty = 0;
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	check(vkBeginCommandBuffer(slot->main, &begin), "vkBeginCommandBuffer");
	/* A submission can have no early uploads. Its draws still need to
	wait for prior reads, notably the previous frame's presentation blit
	from the same color target. The timeline tracks completion for the
	CPU; signaling it alone does not order the next submission's work.
	Not its vertex stages (AFTER_IMAGE_STAGES): what they read was
	ordered before them by its own write's barrier, in whichever
	submission it was (transfer_done, the early commands' end). And with
	the transfers numbered, each pass waits for those it uses itself
	("the transfers a pass waits for"): this barrier is then for the
	passes before alone. */
	if (vk.barrier_carried || !vk.narrow_barriers)
	{
		barrier(slot->main, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
			VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
		vk.transfers_ordered = vk.transfers;
	}
	else
		barrier(slot->main, transfers_tracked() ? VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT : VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
			VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, AFTER_IMAGE_STAGES,
			VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
	vk.barrier_carried = 0;
	vk.vertex_barrier_unused = 0;
	vk.passes_recorded = 0;
	vk.recording = 1;
	vk.early_recording = 0;
	vk.early_work = 0;
	slot->secondary_used = 0;
	soft_reset();
	vk.segment_count = 0;
	vk.segment_open = 0;
	vk.bound_pipeline = VK_NULL_HANDLE;
	memset(&vk.bound, 0, sizeof(vk.bound));
	vk.pushed_textures_valid = 0;
	vk.last_texture_valid = 0;
	/* (without discards the main command buffer is recorded as drawn: its
	timestamps written as it is, segments_play's otherwise) */
	vk.direct_outside = 0;
	vk.outside_work++;
	kt_frame_begin();
	if (!vk.deferred)
	{
		pass_times_mark(slot->main, NULL);
		timing_mark(slot->main, NULL, 0, 0);
		kt_start(slot->main);
	}
	gpu_time_start();
}

/* the early command buffer, begun, after everything submitted before */
XGPU_VK_HIDDEN VkCommandBuffer early_commands_begun(void)
{
	recording_begin();
	if (!vk.early_recording)
	{
		VkCommandBufferBeginInfo begin;

		memset(&begin, 0, sizeof(begin));
		begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
		begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
		check(vkBeginCommandBuffer(vk.slot->early, &begin), "vkBeginCommandBuffer");
		barrier(vk.slot->early, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
			VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
		vk.early_recording = 1;
		timing_early(vk.slot->early, 0);
		kt_start(vk.slot->early);
	}
	return vk.slot->early;
}

/* ... for work the main command buffer's comes after */
XGPU_VK_HIDDEN VkCommandBuffer early_commands(void)
{
	VkCommandBuffer commands = early_commands_begun();

	vk.early_work = 1;
	kt_early(commands);
	return commands;
}
VkCommandBuffer xgpu_vulkan_early_commands(void)
{
	return early_commands();
}

uint64_t xgpu_vulkan_completed(void)
{
	return completed_serial();
}

/* (the first reason the backend could no longer draw what it is asked) */
static char failed_why[256];
static int failed_said;

void xgpu_vulkan_fail(const char *what, ...)
{
	va_list arguments;

	if (__atomic_load_n(&failed_said, __ATOMIC_ACQUIRE))
		return;
	va_start(arguments, what);
	vsnprintf(failed_why, sizeof(failed_why), what, arguments);
	va_end(arguments);
	__atomic_store_n(&failed_said, 1, __ATOMIC_RELEASE);
	host_logf(HOST_LOG_ERROR, "vulkan: %s: the pictures from here on are wrong (what it is missing left out)",
		failed_why);
}

int xgpu_vulkan_failed(char *why, uint32_t why_size)
{
	if (!__atomic_load_n(&failed_said, __ATOMIC_ACQUIRE))
		return 0;
	if (why && why_size)
		snprintf(why, why_size, "%s", failed_why);
	return 1;
}

/* ---------- HALO_VULKAN_DISCARDS: the main command buffer in segments

A pass's stores are chosen as its vkCmdBeginRendering is made, before its
draws, but what the later work of the frame does with its attachments is
known only after them. With discards on, the main command buffer's work is
recorded in segments, each into a secondary command buffer: the work
outside passes (copies, uploads, barriers, the present's blit), and each
pass's draws (begun with VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT
and the pass's formats inherited). At the submission (segments_play) each
pass's vkCmdBeginRendering, vkCmdExecuteCommands and vkCmdEndRendering are
made in the main command buffer, in order with the rest, with stores chosen
from what came after it:

- an attachment that a later pass of the submission clears whole (each
  layer, all of the area) before anything else uses it is not stored
  (DONT_CARE): the clear writes over all of it;
- an attachment that anything else uses after the pass (a later pass that
  loads it or draws over part of it, a draw that samples it, a copy, a
  resolve outside the pass, a readback, the present) is stored, as before;
- the frame's last pass with a depth/stencil image or a multisampled one
  (whose samples are the frame's to draw) does not store what the next
  frame clears first: an image whose first use in each of the last
  DISCARD_FRAMES frames cleared that aspect whole. Any other first use
  starts the count again, and, if the frame before discarded it, is logged
  once (its pixels were undefined for that frame).

A multisampled image's resolve right after the pass that drew it is made
in that pass (resolveMode AVERAGE for colour, SAMPLE_ZERO for depth and
stencil: VK_KHR_depth_stencil_resolve, Vulkan 1.2's), so a tiler writes
the resolved pixels from its tile memory, not the samples, which are then
stored only where something later loads them; a resolve of samples not
drawn since they were last resolved into the same image, unchanged since,
is not made again (the stream resolves a target it bound and did not draw
into, which would read samples a frame's end discarded). Where the device has lazily
allocated memory, multisampled images are transient attachments in it
(attachments alone: their clear as they are made and their resolves outside
a pass are passes too), whose memory a tiler need never commit. A transient
image that is loaded is still correct: its lazily allocated memory is then
committed (Vulkan's lazily allocated memory keeps what is stored in it,
unlike Metal's memoryless textures).

Without discards (HALO_VULKAN_DISCARDS=0), passes are recorded into the main command
buffer as they are drawn, with every attachment stored. */

/* frames whose first use of an image cleared it whole before its end is
discarded (#131's) */
#define DISCARD_FRAMES 30

/* a secondary command buffer of the slot's pool begun: for a pass's draws
(the pass's formats inherited) or for work outside passes (NULL) */
XGPU_VK_HIDDEN VkCommandBuffer secondary_begin(const VkCommandBufferInheritanceRenderingInfo *rendering)
{
	struct slot *slot = vk.slot;
	VkCommandBufferInheritanceInfo inheritance;
	VkCommandBufferBeginInfo begin;
	VkCommandBuffer commands;

	if (slot->secondary_used == slot->secondary_count)
	{
		VkCommandBufferAllocateInfo allocate;
		uint32_t count = slot->secondary_count ? slot->secondary_count : 16;
		VkCommandBuffer *grown = realloc(slot->secondaries, (slot->secondary_count + count) * sizeof(*grown));

		if (!grown)
			host_fatal("vulkan: no memory for secondary command buffers");
		slot->secondaries = grown;
		memset(&allocate, 0, sizeof(allocate));
		allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
		allocate.commandPool = slot->pool;
		allocate.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
		allocate.commandBufferCount = count;
		if (!check(vkAllocateCommandBuffers(vk.device, &allocate, slot->secondaries + slot->secondary_count),
			"vkAllocateCommandBuffers (secondary)"))
			host_fatal("vulkan: no secondary command buffers");
		slot->secondary_count += count;
	}
	commands = slot->secondaries[slot->secondary_used++];
	memset(&inheritance, 0, sizeof(inheritance));
	inheritance.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO;
	inheritance.pNext = rendering;
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT |
		(rendering ? VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT : 0);
	begin.pInheritanceInfo = &inheritance;
	check(vkBeginCommandBuffer(commands, &begin), "vkBeginCommandBuffer (secondary)");
	return commands;
}

/* the segment of work outside passes being recorded, ended */
static void segment_close(void)
{
	if (!vk.segment_open)
		return;
	check(vkEndCommandBuffer(vk.segments[vk.segment_count - 1].commands), "vkEndCommandBuffer (secondary)");
	vk.segment_open = 0;
}

/* a new segment of the submission (its index: segment_count - 1) */
XGPU_VK_HIDDEN struct segment *segment_add(void)
{
	struct segment *segment;

	segment_close();
	if (vk.segment_count == vk.segment_capacity)
	{
		uint32_t capacity = vk.segment_capacity ? vk.segment_capacity * 2 : 64;
		struct segment *grown = realloc(vk.segments, capacity * sizeof(*grown));

		if (!grown)
			host_fatal("vulkan: no memory for the passes' segments");
		vk.segments = grown;
		vk.segment_capacity = capacity;
	}
	segment = &vk.segments[vk.segment_count++];
	memset(segment, 0, sizeof(*segment));
	return segment;
}

/* the depth/stencil images and the multisampled ones: what the frame's
last pass may discard */
static int image_discardable(const struct xgpu_vulkan_image *image)
{
	return (image->aspect & DEPTH_STENCIL_ASPECTS) || image->description.samples > 1;
}

/* the first use in a frame of an image whose end-of-frame contents may be
discarded: whether it cleared each aspect (bits 1 colour or depth, 2
stencil) whole */
XGPU_VK_HIDDEN void image_first_use(struct xgpu_vulkan_image *image, int cleared, const char *use)
{
	int aspect;

	if (image->first_use_frame == vk.frame + 1 || !image_discardable(image))
		return;
	image->first_use_frame = vk.frame + 1;
	for (aspect = 0; aspect < 2; aspect++)
	{
		if (cleared & (1 << aspect))
		{
			if (image->clears[aspect] < 255)
				image->clears[aspect]++;
		}
		else
		{
			if (image->discarded[aspect] && !vk.discard_logged)
			{
				host_logf(HOST_LOG_WARN, "vulkan: a %ux%u %s's contents were discarded at a frame's end and then "
					"read (frame %llu, by %s): undefined for a frame (logged once)", image->description.width,
					image->description.height, image->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? (aspect ? "stencil" : "depth") :
					"multisampled target", (unsigned long long)vk.frame, use);
				vk.discard_logged = 1;
			}
			image->clears[aspect] = 0;
		}
		image->discarded[aspect] = 0;
	}
}

static struct pass_attachment *segment_attachment(uint32_t segment, int slot)
{
	return slot >= 2 ? &vk.segments[segment].extras[slot - 2] : slot ? &vk.segments[segment].depth :
		&vk.segments[segment].color;
}

static void aside_image_read(struct xgpu_vulkan_image *image);

/* An image used other than as a pass's attachment (sampled, copied,
resolved outside a pass, read back, presented, uploaded into): the last
pass that drew into it in this submission stores it. */
XGPU_VK_HIDDEN void image_use(struct xgpu_vulkan_image *image)
{
	if (!vk.deferred || !image)
		return;
	/* (sampled by the pass being recorded: after its last transfer) */
	if (vk.pass_active && vk.segment_count && vk.segments[vk.segment_count - 1].pass)
		pass_uses_image(vk.segment_count - 1, image);
	aside_image_read(image);
	image_first_use(image, 0, "a use outside a pass");
	if (image->pass_serial == vk.serial && image->pass_segment)
	{
		struct pass_attachment *before = segment_attachment(image->pass_segment - 1, image->pass_slot);

		before->keep[0] = before->keep[1] = 1;
	}
	image->use_serial = vk.serial;
	image->use_mark = vk.segment_count;
}

/* with discards: an image written outside a pass (a copy's, an upload's
destination) */
XGPU_VK_HIDDEN void image_written(struct xgpu_vulkan_image *image)
{
	image->content = ++vk.image_contents;
	if (vk.deferred)
		image->writes++;
	aside_image_written(image);
}

/* An image an attachment of the pass of this segment (slot 0 colour, 1
depth and stencil), with the aspects (bits 1 colour or depth, 2 stencil)
it has and those it clears whole as the pass begins: the pass before with
the image stores what this one loads, and need not store what this one
clears. */
XGPU_VK_HIDDEN void attachment_use(uint32_t segment, int slot, struct xgpu_vulkan_image *image, int aspects, int cleared)
{
	int aspect;

	pass_uses_image(segment, image);
	image_first_use(image, cleared, "a pass that loads it");
	image->writes++;
	if (image->pass_serial == vk.serial && image->pass_segment)
	{
		struct pass_attachment *before = segment_attachment(image->pass_segment - 1, image->pass_slot);

		for (aspect = 0; aspect < 2; aspect++)
		{
			if (!(aspects & (1 << aspect)))
				continue;
			if (cleared & (1 << aspect))
				before->killed[aspect] = 1;
			else
				before->keep[aspect] = 1;
		}
	}
	image->pass_serial = vk.serial;
	image->pass_segment = segment + 1;
	image->pass_slot = (uint8_t)slot;
}

/* the store of an aspect of a pass's attachment (segments_play) */
static VkAttachmentStoreOp store_choose(uint32_t segment, struct pass_attachment *attachment, int aspect)
{
	struct xgpu_vulkan_image *image = attachment->image;

	if (attachment->keep[aspect] || attachment->info.storeOp != VK_ATTACHMENT_STORE_OP_STORE)
		return attachment->info.storeOp;
	if (attachment->killed[aspect])
	{
		vk.statistics.stores_discarded++;
		return VK_ATTACHMENT_STORE_OP_DONT_CARE;
	}
	/* (the frame's last pass with it) */
	if (image && vk.frame_ending && image->pass_serial == vk.serial && image->pass_segment == segment + 1 &&
		image_discardable(image) && image->clears[aspect] >= DISCARD_FRAMES)
	{
		image->discarded[aspect] = 1;
		/* (its next use checked as a first use, even in this frame) */
		image->first_use_frame = 0;
		vk.statistics.stores_discarded++;
		vk.statistics.frame_end_discards++;
		return VK_ATTACHMENT_STORE_OP_DONT_CARE;
	}
	return attachment->info.storeOp;
}

/* ---------- aside passes

The game draws into other targets in the middle of its 3D view (the
shadows, the motion sensor, the effects' targets), each in a pass of its
own, which ends the view's pass; the view's next pass then loads what the
one before stored: on a tiler, the whole view written out of tile memory
and read back each time (#335). With aside passes (on with discards;
HALO_VULKAN_ASIDE=0: none), as the Metal backend puts passes aside
(port/macos/xgpu_metal.m):

- a pass that draws colour alone, not multisampled, into other targets
  than the pass recorded before it, and the copies and image uploads
  about it, are put aside: played before that pass, the chain's first;
- the chain's next pass of the same targets, area, layer and views, which
  loads every attachment and stores as the one before it, continues it:
  its pieces are played as one rendering, each piece's secondary command
  buffer executed in it, begun with the first's loads and ended with the
  last's stores and resolves.

What is put aside then comes before pieces drawn before it, which keeps
the frame's pixels where neither reads what the other writes: what is put
aside may not read the chain's targets (sample, copy, resolve them) or
write an image a piece sampled (aside_read). That, a pass with depth or
multisampled, or any other work outside passes (a buffer written in order,
a readback, the lights' upload, the present) ends the chain: from there
everything is played in the order drawn, and the next pass may begin
another chain. A piece resolved in its pass is the chain's last. A buffer the
submission reads that is written again is renamed (buffer_rename), not
written in order, so that it ends no chain. */

/* the chain ended: no more of its pieces, nothing more put aside */
XGPU_VK_HIDDEN void aside_break(void)
{
	vk.chain_head = vk.chain_last = 0;
	vk.chain_color = vk.chain_depth = NULL;
}

/* the pass being recorded is the chain's last piece */
static int aside_in_piece(void)
{
	return vk.chain_head && vk.pass_active && vk.chain_last == vk.segment_count;
}

/* an image read (sampled, copied from or into, resolved, read back): by a
piece, marked; by anything else, not one of the chain's targets */
static void aside_image_read(struct xgpu_vulkan_image *image)
{
	if (!vk.chain_head || !image)
		return;
	if (aside_in_piece())
		image->aside_read = vk.chain_number;
	else if (image == vk.chain_color || image == vk.chain_depth)
		aside_break();
}

/* an image written outside a pass (a copy's, an upload's, a resolve's): not
one of the chain's targets, nor one a piece sampled */
XGPU_VK_HIDDEN void aside_image_written(struct xgpu_vulkan_image *image)
{
	if (vk.chain_head && image && (image == vk.chain_color || image == vk.chain_depth ||
		image->aside_read == vk.chain_number))
		aside_break();
}

/* whether the pass of this segment continues the chain's last piece: its
targets, area, layer and views, each attachment loaded and stored as the
piece's, and the piece resolves nothing */
static int aside_continues(const struct segment *segment)
{
	const struct segment *last = &vk.segments[vk.chain_last - 1];

	if (segment->extra_count || last->extra_count ||
		segment->color.image != vk.chain_color || segment->depth.image != vk.chain_depth ||
		segment->color.info.imageView != last->color.info.imageView ||
		segment->depth.info.imageView != last->depth.info.imageView ||
		memcmp(&segment->area, &last->area, sizeof(segment->area)) || segment->view_mask != last->view_mask ||
		segment->layer != last->layer || segment->views != last->views ||
		last->color.resolve_view || last->depth.resolve_view)
		return 0;
	if (segment->color.info.imageView && (segment->color.info.loadOp != VK_ATTACHMENT_LOAD_OP_LOAD ||
		segment->color.info.storeOp != last->color.info.storeOp))
		return 0;
	if (segment->depth.info.imageView && (segment->depth.info.loadOp != VK_ATTACHMENT_LOAD_OP_LOAD ||
		segment->depth.stencil_load != VK_ATTACHMENT_LOAD_OP_LOAD ||
		segment->depth.info.storeOp != last->depth.info.storeOp))
		return 0;
	return 1;
}

/* the pass of this segment (its attachments known) begun: a piece of the
chain, put aside, or another chain's first */
XGPU_VK_HIDDEN void aside_pass(uint32_t index, struct segment *segment)
{
	if (!vk.aside)
		return;
	if (vk.chain_head)
	{
		if (aside_continues(segment))
		{
			segment->piece = 1;
			vk.chain_last = index + 1;
			vk.segments[vk.chain_head - 1].chain_last = vk.chain_last;
			vk.statistics.passes_continued++;
			return;
		}
		if (segment->color.image && !segment->depth.image && segment->color.image->description.samples <= 1 &&
			segment->color.image != vk.chain_color && segment->color.image->aside_read != vk.chain_number)
			return;
	}
	vk.chain_number++;
	vk.chain_head = vk.chain_last = index + 1;
	vk.chain_color = segment->color.image;
	vk.chain_depth = segment->depth.image;
	segment->chain_last = index + 1;
}

/* the barrier after a pass: what it wrote (and resolved) before what comes
after it */
XGPU_VK_HIDDEN void pass_barrier(VkCommandBuffer commands)
{
	/* (with fragment stores, its shaders' writes too: a storage buffer a
	pass's fragments write, the light transport's radiance cache
	(the old light pass), read and written by the passes after it.
	The stages are as before: the fragment stage is earlier than the
	attachments' output, so only what is made visible grows) */
	if (vk.capabilities.fragment_stores)
	{
		barrier(commands, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
			VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
			VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT,
			vk.narrow_barriers ? AFTER_IMAGE_STAGES : AFTER_STAGES,
			(vk.narrow_barriers ? AFTER_IMAGE_ACCESS : AFTER_ACCESS) | VK_ACCESS_SHADER_WRITE_BIT);
		return;
	}
	written_barrier(commands, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
		VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
		VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, 0);
}

/* a pass played: the first piece's to the last's (the same segment where
it has no other), begun with the first's loads, ended with the last's stores
and resolves, the pieces between executed in it */
static void pass_play(VkCommandBuffer main, uint32_t first, uint32_t last)
{
	struct segment *segment = &vk.segments[first], *end = &vk.segments[last];
	VkRenderingAttachmentInfo colors[1 + XGPU_VULKAN_EXTRA_TARGETS], depth, stencil;
	VkRenderingInfo rendering;
	uint32_t index;

	memset(&rendering, 0, sizeof(rendering));
	rendering.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
	/* (a chain's pieces are all lists or all secondary command buffers) */
	rendering.flags = soft_of(segment->commands) ? 0 : VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT;
	rendering.renderArea = segment->area;
	rendering.layerCount = 1;
	rendering.viewMask = segment->view_mask;
	if (segment->color.info.imageView)
	{
		colors[0] = segment->color.info;
		colors[0].storeOp = store_choose(last, &end->color, 0);
		if (end->color.resolve_view)
		{
			colors[0].resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
			colors[0].resolveImageView = end->color.resolve_view;
			colors[0].resolveImageLayout = VK_IMAGE_LAYOUT_GENERAL;
		}
		rendering.colorAttachmentCount = 1;
		rendering.pColorAttachments = colors;
		/* (the extra attachments, display.temporal_aa's motion first, stored:
		the resolve reads it) */
		for (index = 0; index < segment->extra_count && segment->extras[index].info.imageView; index++)
		{
			colors[1 + index] = segment->extras[index].info;
			rendering.colorAttachmentCount = 2 + index;
		}
	}
	if (segment->depth.info.imageView)
	{
		depth = segment->depth.info;
		stencil = segment->depth.info;
		depth.storeOp = store_choose(last, &end->depth, 0);
		stencil.storeOp = store_choose(last, &end->depth, 1);
		stencil.loadOp = segment->depth.stencil_load;
		if (end->depth.resolve_view)
		{
			depth.resolveMode = stencil.resolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
			depth.resolveImageView = stencil.resolveImageView = end->depth.resolve_view;
			depth.resolveImageLayout = stencil.resolveImageLayout = VK_IMAGE_LAYOUT_GENERAL;
		}
		/* (a stencil alone: XGPU_VULKAN_FORMAT_S8) */
		rendering.pDepthAttachment = !end->depth.image || (end->depth.image->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) ?
			&depth : NULL;
		rendering.pStencilAttachment = &stencil;
	}
	/* (after the transfers its pieces use, where no barrier has put them
	before the passes yet: "the transfers a pass waits for") */
	if (transfers_tracked())
	{
		uint64_t transfer = 0;

		for (index = first; index <= last; index++)
		{
			if ((index == first || vk.segments[index].piece) && vk.segments[index].transfer > transfer)
				transfer = vk.segments[index].transfer;
		}
		if (transfer > vk.transfers_ordered)
		{
			barrier(main, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
				PASS_STAGES, PASS_ACCESS);
			vk.transfers_ordered = vk.transfers_played;
		}
	}
	vkCmdBeginRendering(main, &rendering);
	for (index = first; index <= last; index++)
	{
		if (index == first || vk.segments[index].piece)
		{
			const struct soft_commands *soft = soft_of(vk.segments[index].commands);

			if (soft)
				soft_play(main, soft);
			else
				vkCmdExecuteCommands(main, 1, &vk.segments[index].commands);
		}
	}
	vkCmdEndRendering(main);
	pass_barrier(main);
}

/* the submission's segments into the main command buffer, in order but for
what was put aside (before the chain it was put aside from, whose pieces
are then one pass): each pass begun with the stores chosen now */
static void segments_play(void)
{
	VkCommandBuffer main = vk.slot->main;
	uint32_t index, between;

	segment_close();
	pass_times_mark(main, NULL);
	timing_mark(main, NULL, 0, 0);
	kt_start(main);
	for (index = 0; index < vk.segment_count; index++)
	{
		struct segment *segment = &vk.segments[index];

		if (!segment->pass)
		{
			vkCmdExecuteCommands(main, 1, &segment->commands);
			if (segment->transfer > vk.transfers_played)
				vk.transfers_played = segment->transfer;
			pass_times_mark(main, segment->owner ? segment->owner : "outside passes");
			timing_outside_owner(segment->owner);
			timing_mark(main, NULL, 0, 1);
			kt_play(main, segment);
			continue;
		}
		if (segment->chain_last > index + 1)
		{
			uint32_t last = segment->chain_last - 1;

			for (between = index + 1; between < last; between++)
			{
				struct segment *aside = &vk.segments[between];

				if (aside->piece)
					continue;
				if (aside->pass)
				{
					pass_play(main, between, between);
					vk.statistics.passes_aside++;
					pass_times_mark_segment(main, aside, 1);
					timing_mark(main, aside, 1, 0);
					kt_play(main, aside);
				}
				else
				{
					vkCmdExecuteCommands(main, 1, &aside->commands);
					if (aside->transfer > vk.transfers_played)
						vk.transfers_played = aside->transfer;
					pass_times_mark(main, aside->owner ? aside->owner : "outside passes");
					timing_outside_owner(aside->owner);
					timing_mark(main, NULL, 0, 1);
					kt_play(main, aside);
				}
			}
			pass_play(main, index, last);
			pass_times_mark_segment(main, segment, 0);
			timing_mark(main, segment, 0, 0);
			kt_play(main, &vk.segments[last]);
			index = last;
			continue;
		}
		pass_play(main, index, index);
		pass_times_mark_segment(main, segment, 0);
		timing_mark(main, segment, 0, 0);
		kt_play(main, segment);
	}
	vk.segment_count = 0;
	soft_reset();
	aside_break();
}

/* the commands of work outside passes: the main command buffer's, or with
discards the segment of them being recorded */
static VkCommandBuffer outside_commands(void)
{
	struct segment *segment;

	if (!vk.deferred)
	{
		if (!vk.direct_outside)
			vk.direct_outside_owner = vk.pass_owner;
		vk.direct_outside = 1;
		kt_outside(vk.slot->main);
		return vk.slot->main;
	}
	if (vk.segment_open)
	{
		kt_outside(vk.segments[vk.segment_count - 1].commands);
		return vk.segments[vk.segment_count - 1].commands;
	}
	segment = segment_add();
	segment->owner = vk.pass_owner;
	segment->commands = secondary_begin(NULL);
	vk.segment_open = 1;
	kt_outside(segment->commands);
	return segment->commands;
}

/* without discards: the work outside passes recorded since the last
timestamp, timed (before a pass, and as the submission is made) */
XGPU_VK_HIDDEN void direct_outside_mark(void)
{
	if (vk.deferred || !vk.direct_outside)
		return;
	vk.direct_outside = 0;
	pass_times_mark(vk.slot->main, vk.direct_outside_owner ? vk.direct_outside_owner : "outside passes");
	timing_outside_owner(vk.direct_outside_owner);
	timing_mark(vk.slot->main, NULL, 0, 1);
}

/* the main command buffer, outside a pass */
XGPU_VK_HIDDEN VkCommandBuffer main_commands_from(const char *caller)
{
	vk.outside_work++;
	recording_begin();
	pass_end_from(caller);
	/* (put aside only where it is a copy or an image's upload, whose images
	are checked: other work ends the chain) */
	if (!vk.aside_allowed)
		aside_break();
	vk.aside_allowed = 0;
	return outside_commands();
}


/* ---------- submissions */

/* ---------- NVIDIA Reflex (VK_NV_low_latency2) */

#ifdef VK_NV_low_latency2
/* Render-thread tracking of the last presentID that emitted RENDERSUBMIT_START
so multi-submission frames (async compute prepass/post kicks + present) bracket
their true first-submit start to last-submit end without stale frame IDs. */
static uint64_t reflex_rendersubmit_started;

XGPU_VK_HIDDEN void reflex_marker(VkSwapchainKHR swapchain, uint64_t id, VkLatencyMarkerNV which)
{
	VkSetLatencyMarkerInfoNV info;

	if (!vk.low_latency2 || !vkSetLatencyMarkerNV || !swapchain || !id)
		return;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_SET_LATENCY_MARKER_INFO_NV;
	info.presentID = id;
	info.marker = which;
	vkSetLatencyMarkerNV(vk.device, swapchain, &info);
}

XGPU_VK_HIDDEN void reflex_swapchain_set(VkSwapchainKHR swapchain)
{
	if (!vk.reflex_lock_init)
		return;
	pthread_mutex_lock(&vk.reflex_lock);
	vk.reflex_swapchain = swapchain;
	if (!swapchain)
	{
		while (vk.reflex_in_flight > 0)
			pthread_cond_wait(&vk.reflex_idle, &vk.reflex_lock);
		vk.reflex_mode = -1;
		reflex_rendersubmit_started = 0;
	}
	pthread_mutex_unlock(&vk.reflex_lock);
}

XGPU_VK_HIDDEN void reflex_mode_update(int force)
{
	uint32_t mode;
	int fg, enable;
	VkLatencySleepModeInfoNV info;

	if (!vk.low_latency2 || !vkSetLatencySleepModeNV || !vk.swapchain)
		return;
	mode = __atomic_load_n(&vk.low_latency, __ATOMIC_ACQUIRE);
	fg = xgpu_vulkan_framegen_active();
	/* Enable Reflex only when DLSS Frame Generation is active, or when
	display.low_latency is on/auto/VRR and software display pacing
	(display_wait) is NOT already pacing the game. */
	enable = fg || ((mode != 2u && mode != 4u) && !vk.paced);
	if (!force && vk.reflex_mode == enable && vk.reflex_fg == fg)
		return;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_LATENCY_SLEEP_MODE_INFO_NV;
	info.lowLatencyMode = enable ? VK_TRUE : VK_FALSE;
	info.lowLatencyBoost = enable ? VK_TRUE : VK_FALSE;
	info.minimumIntervalUs = 0;
	if (vkSetLatencySleepModeNV(vk.device, vk.swapchain, &info) != VK_SUCCESS)
		return;
	if (vk.reflex_lock_init)
	{
		pthread_mutex_lock(&vk.reflex_lock);
		vk.reflex_mode = enable;
		vk.reflex_fg = fg;
		pthread_mutex_unlock(&vk.reflex_lock);
	}
	else
	{
		vk.reflex_mode = enable;
		vk.reflex_fg = fg;
	}
	host_logf(HOST_LOG_INFO, "vulkan: NVIDIA Reflex (VK_NV_low_latency2) %s%s",
		enable ? "on (boost)" : "off", fg ? " [Frame Generation]" : "");
}

XGPU_VK_HIDDEN void reflex_guest_sim_end(uint64_t frame_id)
{
	VkSwapchainKHR swapchain;

	if (!vk.low_latency2 || !vk.reflex_lock_init || !frame_id)
		return;
	pthread_mutex_lock(&vk.reflex_lock);
	swapchain = vk.reflex_swapchain;
	if (!swapchain)
	{
		pthread_mutex_unlock(&vk.reflex_lock);
		return;
	}
	vk.reflex_in_flight++;
	pthread_mutex_unlock(&vk.reflex_lock);
	reflex_marker(swapchain, frame_id, VK_LATENCY_MARKER_SIMULATION_END_NV);
	pthread_mutex_lock(&vk.reflex_lock);
	if (--vk.reflex_in_flight == 0)
		pthread_cond_broadcast(&vk.reflex_idle);
	pthread_mutex_unlock(&vk.reflex_lock);
}

XGPU_VK_HIDDEN void reflex_guest_sleep(uint64_t next_frame_id, int do_sleep)
{
	VkSwapchainKHR swapchain;
	int enabled;
	uint64_t sleep_val = 0;

	if (!vk.low_latency2 || !vk.reflex_lock_init || !next_frame_id)
		return;
	pthread_mutex_lock(&vk.reflex_lock);
	swapchain = vk.reflex_swapchain;
	enabled = vk.reflex_mode > 0;
	if (!swapchain)
	{
		pthread_mutex_unlock(&vk.reflex_lock);
		return;
	}
	if (do_sleep && enabled && vk.reflex_semaphore)
		sleep_val = ++vk.reflex_sleep_value;
	vk.reflex_in_flight++;
	pthread_mutex_unlock(&vk.reflex_lock);
	if (sleep_val && vkLatencySleepNV && vkWaitSemaphores)
	{
		VkLatencySleepInfoNV sleep_info;

		memset(&sleep_info, 0, sizeof(sleep_info));
		sleep_info.sType = VK_STRUCTURE_TYPE_LATENCY_SLEEP_INFO_NV;
		sleep_info.signalSemaphore = vk.reflex_semaphore;
		sleep_info.value = sleep_val;
		if (vkLatencySleepNV(vk.device, swapchain, &sleep_info) == VK_SUCCESS)
		{
			VkSemaphoreWaitInfo wait_info;

			memset(&wait_info, 0, sizeof(wait_info));
			wait_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
			wait_info.semaphoreCount = 1;
			wait_info.pSemaphores = &vk.reflex_semaphore;
			wait_info.pValues = &sleep_val;
			/* Bounded wait (100 ms) so a stalled driver can never hang the game thread. */
			(void)vkWaitSemaphores(vk.device, &wait_info, 100000000ull);
		}
	}
	reflex_marker(swapchain, next_frame_id, VK_LATENCY_MARKER_SIMULATION_START_NV);
	reflex_marker(swapchain, next_frame_id, VK_LATENCY_MARKER_INPUT_SAMPLE_NV);
	pthread_mutex_lock(&vk.reflex_lock);
	if (--vk.reflex_in_flight == 0)
		pthread_cond_broadcast(&vk.reflex_idle);
	pthread_mutex_unlock(&vk.reflex_lock);
}
#else
XGPU_VK_HIDDEN void reflex_swapchain_set(VkSwapchainKHR swapchain) { (void)swapchain; }
XGPU_VK_HIDDEN void reflex_mode_update(int force) { (void)force; }
#endif

/* the recording submitted, with the semaphores of a present (VK_NULL_HANDLE:
none); returns its number */
XGPU_VK_HIDDEN uint64_t submit(VkSemaphore wait_semaphore, VkSemaphore signal_semaphore)
{
	VkSubmitInfo info;
	VkTimelineSemaphoreSubmitInfo timeline;
#ifdef VK_NV_low_latency2
	VkLatencySubmissionPresentIdNV latency_present_id;
	uint64_t reflex_id = 0;
#endif
	VkCommandBuffer buffers[2];
	VkSemaphore waits[2], signals[2];
	uint64_t values[2] = { 0, 0 }, wait_values[2] = { 0, 0 };
	VkPipelineStageFlags wait_stages[2];
	uint32_t count = 0, wait_count = 0;
	uint64_t serial;

	if (!vk.recording)
		return vk.serial - 1;
	pass_end();
	if (vk.deferred)
		segments_play();
	else
		direct_outside_mark();
	kt_submit_main();
	if (vk.early_recording)
	{
		/* (its transfers before the main commands' work: none, where it
		holds a timestamp alone, and nothing for that work to wait for) */
		if (vk.early_work || !vk.narrow_barriers)
			barrier(vk.slot->early, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
				VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
		if (vk.early_work && !vk.passes_recorded)
			vk.vertex_barrier_unused = 1;
		timing_early(vk.slot->early, 1);
		kt_submit_early();
		check(vkEndCommandBuffer(vk.slot->early), "vkEndCommandBuffer");
		buffers[count++] = vk.slot->early;
	}
	check(vkEndCommandBuffer(vk.slot->main), "vkEndCommandBuffer");
	buffers[count++] = vk.slot->main;
	/* (a barrier no pass came after, a transfer with no number: the next
	submission's first barrier is for them, "the transfers a pass waits
	for") */
	vk.barrier_carried = vk.vertex_barrier_unused || vk.transfer_unnumbered;
	vk.transfer_unnumbered = 0;
	serial = vk.serial;
	if (wait_semaphore)
	{
		waits[wait_count] = wait_semaphore;
		wait_values[wait_count] = 0;
		wait_stages[wait_count] = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
		wait_count++;
	}
	if (vk.async_wait_serial && vk.async_timeline)
	{
		waits[wait_count] = vk.async_timeline;
		wait_values[wait_count] = vk.async_wait_serial;
		wait_stages[wait_count] = vk.async_wait_stage ? vk.async_wait_stage : VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
		wait_count++;
		vk.async_wait_serial = 0;
		vk.async_wait_stage = 0;
	}
	signals[0] = vk.timeline;
	values[0] = serial;
	signals[1] = signal_semaphore;
	memset(&timeline, 0, sizeof(timeline));
	timeline.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
	timeline.signalSemaphoreValueCount = signal_semaphore ? 2 : 1;
	timeline.pSignalSemaphoreValues = values;
	timeline.waitSemaphoreValueCount = wait_count;
	timeline.pWaitSemaphoreValues = wait_count ? wait_values : NULL;
#ifdef VK_NV_low_latency2
	if (vk.low_latency2 && vk.swapchain)
	{
		reflex_id = vk.reflex_frame_id;
		/* Mid-frame submissions (async compute kicks / fences before present)
		resolve the current playing frame ID instead of reusing a stale ID
		from the previous frame. Present submissions with reflex_frame_id == 0
		(loading screen / battery-saver repeats) intentionally emit no marker. */
		if (!reflex_id && !wait_semaphore && !signal_semaphore)
			reflex_id = (uint64_t)host_render_stream_frame_playing();
	}
	if (reflex_id)
	{
		memset(&latency_present_id, 0, sizeof(latency_present_id));
		latency_present_id.sType = VK_STRUCTURE_TYPE_LATENCY_SUBMISSION_PRESENT_ID_NV;
		latency_present_id.presentID = reflex_id;
		timeline.pNext = &latency_present_id;
	}
#endif
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	info.pNext = &timeline;
	info.waitSemaphoreCount = wait_count;
	info.pWaitSemaphores = wait_count ? waits : NULL;
	info.pWaitDstStageMask = wait_count ? wait_stages : NULL;
	info.commandBufferCount = count;
	info.pCommandBuffers = buffers;
	info.signalSemaphoreCount = signal_semaphore ? 2 : 1;
	info.pSignalSemaphores = signals;
	/* (one at a time with display.frame_generation's presenting thread) */
	vk.slot->waited = wait_semaphore;
	vk.slot->signalled = signal_semaphore;
	vk.slot->buffers = count;
	xgpu_vulkan_framegen_queue_lock();
#ifdef VK_NV_low_latency2
	if (reflex_id)
	{
		if (vk.reflex_submit_oob)
			reflex_marker(vk.swapchain, reflex_id, VK_LATENCY_MARKER_OUT_OF_BAND_RENDERSUBMIT_START_NV);
		else if (reflex_rendersubmit_started != reflex_id)
		{
			reflex_rendersubmit_started = reflex_id;
			reflex_marker(vk.swapchain, reflex_id, VK_LATENCY_MARKER_RENDERSUBMIT_START_NV);
		}
	}
#endif
	check(vkQueueSubmit(vk.queue, 1, &info, VK_NULL_HANDLE), "vkQueueSubmit");
#ifdef VK_NV_low_latency2
	if (reflex_id)
		reflex_marker(vk.swapchain, reflex_id, vk.reflex_submit_oob ?
			VK_LATENCY_MARKER_OUT_OF_BAND_RENDERSUBMIT_END_NV : VK_LATENCY_MARKER_RENDERSUBMIT_END_NV);
#endif
	xgpu_vulkan_framegen_queue_unlock();
	vk.slot->ring_end = vk.ring_head;
	vk.recording = 0;
	vk.early_recording = 0;
	vk.serial++;
	vk.statistics.submissions++;
	return serial;
}

uint64_t xgpu_vulkan_frame_number(void)
{
	return vk.frame;
}

uint64_t xgpu_vulkan_serial(void)
{
	return vk.serial;
}

uint64_t xgpu_vulkan_fence(void)
{
	uint64_t fence = submit(VK_NULL_HANDLE, VK_NULL_HANDLE);

	watcher_submitted(fence);
	return fence;
}

/* the upload ring's bytes the done submissions read, free again */
XGPU_VK_HIDDEN void ring_reclaim(void)
{
	uint64_t async_done = async_completed_serial();
	uint32_t index;

	for (index = 0; index < SLOTS; index++)
	{
		struct slot *slot = &vk.slots[index];

		if (slot->serial && slot->serial <= vk.completed && slot->ring_end > vk.ring_free_from)
		{
			uint64_t async_needed = async_serial_up_to(slot->serial);

			if (!async_needed || async_needed <= async_done)
				vk.ring_free_from = slot->ring_end;
		}
	}
}

XGPU_VK_HIDDEN void async_compute_destroy(void)
{
	uint32_t index;

	if (vk.direct_stats_env || vk.async_sched_batches[0] || vk.async_sched_batches[1])
	{
		if (vk.direct_stats_env)
			host_logf(HOST_LOG_INFO, "vulkan: stats: async_sched total prepass_batches=%llu (%llu jobs) post_batches=%llu (%llu jobs)",
				(unsigned long long)vk.async_sched_batches[XGPU_VULKAN_ASYNC_STAGE_PREPASS],
				(unsigned long long)vk.async_sched_jobs[XGPU_VULKAN_ASYNC_STAGE_PREPASS],
				(unsigned long long)vk.async_sched_batches[XGPU_VULKAN_ASYNC_STAGE_POST],
				(unsigned long long)vk.async_sched_jobs[XGPU_VULKAN_ASYNC_STAGE_POST]);
	}
	if (vk.device)
	{
		for (index = 0; index < SLOTS; index++)
		{
			if (vk.async_pools[index] && vkDestroyCommandPool)
				vkDestroyCommandPool(vk.device, vk.async_pools[index], NULL);
			vk.async_pools[index] = VK_NULL_HANDLE;
			vk.async_cmds[index] = VK_NULL_HANDLE;
			vk.async_serials[index] = 0;
			vk.async_graphics_serials[index] = 0;
		}
		if (vk.async_timeline && vkDestroySemaphore)
			vkDestroySemaphore(vk.device, vk.async_timeline, NULL);
	}
	vk.async_timeline = VK_NULL_HANDLE;
	vk.async_queue = VK_NULL_HANDLE;
	vk.async_family = UINT32_MAX;
	vk.async_serial = 0;
	vk.async_completed = 0;
	vk.async_slot = 0;
	vk.async_wait_serial = 0;
	vk.async_wait_stage = 0;
	memset(vk.async_stages, 0, sizeof(vk.async_stages));
	memset(vk.async_sched_batches, 0, sizeof(vk.async_sched_batches));
	memset(vk.async_sched_jobs, 0, sizeof(vk.async_sched_jobs));
	vk.async_sched_stats_frame = 0;
	vk.async_sched_env = 0;
	vk.async_sched_logged = 0;
}

static void async_serial_wait(uint64_t serial)
{
	VkSemaphoreWaitInfo info;
	uint64_t value = vk.async_completed;
	VkResult result;

	if (!serial || serial <= vk.async_completed || !vk.async_timeline)
		return;
	if (vkGetSemaphoreCounterValue(vk.device, vk.async_timeline, &value) == VK_SUCCESS && value > vk.async_completed)
		vk.async_completed = value;
	if (serial <= vk.async_completed)
		return;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
	info.semaphoreCount = 1;
	info.pSemaphores = &vk.async_timeline;
	info.pValues = &serial;
	result = vkWaitSemaphores(vk.device, &info, SERIAL_STALL_NS);
	if (result == VK_TIMEOUT)
	{
		host_logf(HOST_LOG_ERROR, "vulkan: async compute has not passed serial %llu in %llu s",
			(unsigned long long)serial, (unsigned long long)(SERIAL_STALL_NS / 1000000000ull));
		while ((result = vkWaitSemaphores(vk.device, &info, SERIAL_STALL_NS)) == VK_TIMEOUT)
			;
	}
	check(result, "vkWaitSemaphores(async)");
	if (vkGetSemaphoreCounterValue(vk.device, vk.async_timeline, &value) == VK_SUCCESS && value > vk.async_completed)
		vk.async_completed = value;
}

int xgpu_vulkan_update_after_bind(void)
{
	return vk.update_after_bind;
}

int xgpu_vulkan_async_compute_available(void)
{
	return async_compute_active() && vk.async_timeline != VK_NULL_HANDLE;
}

int xgpu_vulkan_async_images_available(void)
{
	return async_compute_active() && vk.async_timeline != VK_NULL_HANDLE && vk.async_images_concurrent;
}

int xgpu_vulkan_prefer_wave32(void)
{
	return vk.prefer_wave32;
}

void xgpu_vulkan_image_async_hint(int async_shared)
{
	vk.async_image_hint = async_shared != 0;
}

void xgpu_vulkan_buffer_async_hint(int async_shared)
{
	vk.async_buffer_hint = async_shared != 0;
}

void xgpu_vulkan_rt_pipeline_properties(uint32_t *handle_size, uint32_t *base_align, uint32_t *handle_align)
{
	if (handle_size)
		*handle_size = vk.ser_handle_size;
	if (base_align)
		*base_align = vk.ser_base_align;
	if (handle_align)
		*handle_align = vk.ser_handle_align;
}

int xgpu_vulkan_device_addr_buffer_create(uint32_t size, VkBufferUsageFlags usage, int host_visible,
	VkBuffer *out_buf, VkDeviceMemory *out_mem, VkDeviceAddress *out_addr, void **out_mapped)
{
	PFN_vkGetBufferDeviceAddress get_addr;
	VkBufferCreateInfo info;
	VkMemoryRequirements req;
	VkMemoryAllocateFlagsInfo flags_info;
	VkMemoryAllocateInfo alloc;
	VkBufferDeviceAddressInfo addr_info;
	VkBuffer buf = VK_NULL_HANDLE;
	VkDeviceMemory mem = VK_NULL_HANDLE;
	int type;

	if (!vk.device || !size || !out_buf || !out_mem || !out_addr)
		return 0;
	*out_buf = VK_NULL_HANDLE;
	*out_mem = VK_NULL_HANDLE;
	*out_addr = 0;
	if (out_mapped)
		*out_mapped = NULL;
	get_addr = (PFN_vkGetBufferDeviceAddress)vkGetDeviceProcAddr(vk.device, "vkGetBufferDeviceAddress");
	if (!get_addr)
		return 0;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	info.size = size;
	info.usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
	info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	if (vkCreateBuffer(vk.device, &info, NULL, &buf) != VK_SUCCESS)
		return 0;
	vkGetBufferMemoryRequirements(vk.device, buf, &req);
	type = host_visible
		? memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0)
		: memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
	if (type < 0)
	{
		vkDestroyBuffer(vk.device, buf, NULL);
		return 0;
	}
	memset(&flags_info, 0, sizeof(flags_info));
	flags_info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
	flags_info.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
	memset(&alloc, 0, sizeof(alloc));
	alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	alloc.pNext = &flags_info;
	alloc.allocationSize = req.size;
	alloc.memoryTypeIndex = (uint32_t)type;
	if (vkAllocateMemory(vk.device, &alloc, NULL, &mem) != VK_SUCCESS ||
		vkBindBufferMemory(vk.device, buf, mem, 0) != VK_SUCCESS)
	{
		if (mem)
			vkFreeMemory(vk.device, mem, NULL);
		vkDestroyBuffer(vk.device, buf, NULL);
		return 0;
	}
	if (out_mapped && host_visible && vkMapMemory(vk.device, mem, 0, VK_WHOLE_SIZE, 0, out_mapped) != VK_SUCCESS)
	{
		vkFreeMemory(vk.device, mem, NULL);
		vkDestroyBuffer(vk.device, buf, NULL);
		return 0;
	}
	memset(&addr_info, 0, sizeof(addr_info));
	addr_info.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
	addr_info.buffer = buf;
	*out_buf = buf;
	*out_mem = mem;
	*out_addr = get_addr(vk.device, &addr_info);
	return *out_addr != 0;
}

void xgpu_vulkan_device_addr_buffer_destroy(VkBuffer buf, VkDeviceMemory mem)
{
	if (!vk.device)
		return;
	if (buf)
		vkDestroyBuffer(vk.device, buf, NULL);
	if (mem)
		vkFreeMemory(vk.device, mem, NULL);
}

VkCommandBuffer xgpu_vulkan_async_compute_begin(void)
{
	uint32_t slot;
	VkCommandBufferBeginInfo begin;

	if (!xgpu_vulkan_async_compute_available())
		return VK_NULL_HANDLE;
	slot = vk.async_slot % SLOTS;
	if (vk.async_serials[slot])
		async_serial_wait(vk.async_serials[slot]);
	vk.async_serials[slot] = 0;
	vk.async_graphics_serials[slot] = 0;
	if (!check(vkResetCommandPool(vk.device, vk.async_pools[slot], 0), "vkResetCommandPool(async)"))
		return VK_NULL_HANDLE;
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	if (!check(vkBeginCommandBuffer(vk.async_cmds[slot], &begin), "vkBeginCommandBuffer(async)"))
		return VK_NULL_HANDLE;
	vk.async_slot = (slot + 1) % SLOTS;
	return vk.async_cmds[slot];
}

static uint64_t async_compute_submit_ex(VkCommandBuffer cmd, uint64_t wait_graphics_serial,
	VkPipelineStageFlags wait_stage)
{
	VkSubmitInfo info;
	VkTimelineSemaphoreSubmitInfo timeline;
	uint64_t serial;
	uint32_t index;

	if (!cmd || !xgpu_vulkan_async_compute_available())
		return 0;
	if (!wait_stage)
		wait_stage = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
	if (!vk.capabilities.ray_queries)
		wait_stage &= ~(VkPipelineStageFlags)VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
	if (!wait_stage)
		wait_stage = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
	if (!check(vkEndCommandBuffer(cmd), "vkEndCommandBuffer(async)"))
		return 0;
	serial = ++vk.async_serial;
	memset(&timeline, 0, sizeof(timeline));
	timeline.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
	if (wait_graphics_serial > 0)
	{
		timeline.waitSemaphoreValueCount = 1;
		timeline.pWaitSemaphoreValues = &wait_graphics_serial;
	}
	timeline.signalSemaphoreValueCount = 1;
	timeline.pSignalSemaphoreValues = &serial;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	info.pNext = &timeline;
	if (wait_graphics_serial > 0)
	{
		info.waitSemaphoreCount = 1;
		info.pWaitSemaphores = &vk.timeline;
		info.pWaitDstStageMask = &wait_stage;
	}
	info.commandBufferCount = 1;
	info.pCommandBuffers = &cmd;
	info.signalSemaphoreCount = 1;
	info.pSignalSemaphores = &vk.async_timeline;
	check(vkQueueSubmit(vk.async_queue, 1, &info, VK_NULL_HANDLE), "vkQueueSubmit(async)");
	{
		uint64_t g_serial = vk.recording ? vk.serial : (vk.serial > 1 ? vk.serial - 1 : 0);

		if (wait_graphics_serial > g_serial)
			g_serial = wait_graphics_serial;
		for (index = 0; index < SLOTS; index++)
		{
			if (vk.async_cmds[index] == cmd)
			{
				vk.async_serials[index] = serial;
				vk.async_graphics_serials[index] = g_serial;
				break;
			}
		}
	}
	return serial;
}

uint64_t xgpu_vulkan_async_compute_submit(VkCommandBuffer cmd, uint64_t wait_graphics_serial)
{
	return async_compute_submit_ex(cmd, wait_graphics_serial, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
}

void xgpu_vulkan_async_compute_wait_main(uint64_t async_serial, VkPipelineStageFlags dst_stage)
{
	if (!async_serial || !xgpu_vulkan_async_compute_available())
		return;
	if (!vk.capabilities.ray_queries)
		dst_stage &= ~(VkPipelineStageFlags)VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
	if (!vk.capabilities.ray_tracing_ser)
		dst_stage &= ~(VkPipelineStageFlags)VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR;
	if (!dst_stage)
		dst_stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
	if (async_serial > vk.async_wait_serial)
		vk.async_wait_serial = async_serial;
	vk.async_wait_stage |= dst_stage;
}

int xgpu_vulkan_async_sched_enabled(void)
{
	if (!xgpu_vulkan_async_compute_available())
		return 0;
	if (!vk.async_sched_env)
	{
		const char *env = getenv("HALO_VULKAN_ASYNC_SCHED");

		vk.async_sched_env = (env && env[0] == '0' && env[1] == '\0') ? -1 : 1;
		if (!vk.async_sched_logged)
		{
			if (vk.async_sched_env > 0)
				host_logf(HOST_LOG_INFO, "vulkan: async compute scheduler active "
					"(prepass_batch=as_scene+lights_grid+lights_glow+weather_roof, "
					"post_batch=lights_air+sharc_resolve+regir_build)");
			else
				host_logf(HOST_LOG_INFO, "vulkan: async compute scheduler prepass disabled via "
					"HALO_VULKAN_ASYNC_SCHED=0 (prepass_batch=off, "
					"post_batch=lights_air+sharc_resolve+regir_build)");
			vk.async_sched_logged = 1;
		}
	}
	return vk.async_sched_env > 0;
}

uint64_t xgpu_vulkan_async_completed(void)
{
	return async_completed_serial();
}

int xgpu_vulkan_async_queue_families(uint32_t *out_gfx, uint32_t *out_async)
{
	if (!xgpu_vulkan_async_compute_available())
		return 0;
	if (out_gfx)
		*out_gfx = vk.queue_family;
	if (out_async)
		*out_async = vk.async_family;
	return 1;
}

int xgpu_vulkan_async_stage_arm(int stage)
{
	if (stage < 0 || stage >= XGPU_VULKAN_ASYNC_STAGES || !xgpu_vulkan_async_compute_available())
		return 0;
	if (vk.async_stages[stage].job_count > 0)
		xgpu_vulkan_async_stage_cancel(stage);
	vk.async_stages[stage].armed = 1;
	vk.async_stages[stage].job_count = 0;
	return 1;
}

int xgpu_vulkan_async_stage_armed(int stage)
{
	if (stage < 0 || stage >= XGPU_VULKAN_ASYNC_STAGES)
		return 0;
	return vk.async_stages[stage].armed != 0;
}

uint64_t xgpu_vulkan_async_stage_in_flight(int stage)
{
	if (stage < 0 || stage >= XGPU_VULKAN_ASYNC_STAGES)
		return 0;
	return vk.async_stages[stage].in_flight_serial;
}

int xgpu_vulkan_async_stage_add_job(int stage, const char *name,
	xgpu_vulkan_async_record_fn record_fn, xgpu_vulkan_async_record_fn release_fn,
	xgpu_vulkan_async_finish_fn finish_fn, xgpu_vulkan_async_finish_fn acquire_fn, void *ctx)
{
	uint32_t idx;

	if (stage < 0 || stage >= XGPU_VULKAN_ASYNC_STAGES || !vk.async_stages[stage].armed)
		return 0;
	idx = vk.async_stages[stage].job_count;
	if (idx >= XGPU_VULKAN_ASYNC_STAGE_JOBS_MAX)
		return 0;
	vk.async_stages[stage].jobs[idx].name = name;
	vk.async_stages[stage].jobs[idx].record_fn = record_fn;
	vk.async_stages[stage].jobs[idx].release_fn = release_fn;
	vk.async_stages[stage].jobs[idx].finish_fn = finish_fn;
	vk.async_stages[stage].jobs[idx].acquire_fn = acquire_fn;
	vk.async_stages[stage].jobs[idx].ctx = ctx;
	vk.async_stages[stage].job_count = idx + 1u;
	return 1;
}

void xgpu_vulkan_async_stage_cancel(int stage)
{
	uint32_t i, count;
	struct
	{
		xgpu_vulkan_async_finish_fn finish_fn;
		void *ctx;
	} pending[XGPU_VULKAN_ASYNC_STAGE_JOBS_MAX];

	if (stage < 0 || stage >= XGPU_VULKAN_ASYNC_STAGES)
		return;
	count = vk.async_stages[stage].job_count;
	for (i = 0; i < count && i < XGPU_VULKAN_ASYNC_STAGE_JOBS_MAX; i++)
	{
		pending[i].finish_fn = vk.async_stages[stage].jobs[i].finish_fn;
		pending[i].ctx = vk.async_stages[stage].jobs[i].ctx;
	}
	vk.async_stages[stage].armed = 0;
	vk.async_stages[stage].job_count = 0;
	for (i = 0; i < count; i++)
	{
		if (pending[i].finish_fn)
			pending[i].finish_fn(0, pending[i].ctx);
	}
}

uint64_t xgpu_vulkan_async_stage_kick(int stage, VkPipelineStageFlags async_wait_stages)
{
	VkCommandBuffer acmd;
	uint64_t g_serial, async_serial = 0;
	uint32_t i, count;

	if (stage < 0 || stage >= XGPU_VULKAN_ASYNC_STAGES)
		return 0;
	count = vk.async_stages[stage].job_count;
	if (!vk.async_stages[stage].armed || !count)
	{
		vk.async_stages[stage].armed = 0;
		vk.async_stages[stage].job_count = 0;
		return 0;
	}
	/* Defensively drain any stale in-flight batch on the same stage before replacing it. */
	if (vk.async_stages[stage].in_flight_serial)
		xgpu_vulkan_async_stage_wait(stage, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0);
	/* Flush prior graphics work (e.g. G1: uploads, rt_skin, QFOT releases, layout transitions)
	 * so ONE async command buffer submission waits on a concrete graphics timeline value. */
	g_serial = xgpu_vulkan_fence();
	acmd = xgpu_vulkan_async_compute_begin();
	if (!acmd)
	{
		xgpu_vulkan_async_stage_cancel(stage);
		return 0;
	}
	for (i = 0; i < count; i++)
	{
		if (vk.async_stages[stage].jobs[i].record_fn)
			vk.async_stages[stage].jobs[i].record_fn(acmd, vk.async_stages[stage].jobs[i].ctx);
	}
	for (i = 0; i < count; i++)
	{
		if (vk.async_stages[stage].jobs[i].release_fn)
			vk.async_stages[stage].jobs[i].release_fn(acmd, vk.async_stages[stage].jobs[i].ctx);
	}
	async_serial = async_compute_submit_ex(acmd, g_serial, async_wait_stages);
	if (!async_serial)
	{
		xgpu_vulkan_async_stage_cancel(stage);
		return 0;
	}
	memcpy(vk.async_stages[stage].in_flight, vk.async_stages[stage].jobs,
		(size_t)count * sizeof(vk.async_stages[stage].jobs[0]));
	vk.async_stages[stage].in_flight_count = count;
	vk.async_stages[stage].in_flight_serial = async_serial;
	vk.async_stages[stage].armed = 0;
	vk.async_stages[stage].job_count = 0;
	for (i = 0; i < count; i++)
	{
		if (vk.async_stages[stage].in_flight[i].finish_fn)
			vk.async_stages[stage].in_flight[i].finish_fn(async_serial, vk.async_stages[stage].in_flight[i].ctx);
	}
	vk.async_sched_batches[stage]++;
	vk.async_sched_jobs[stage] += count;
	if (!vk.async_sched_logged)
		(void)xgpu_vulkan_async_sched_enabled();
	if (vk.direct_stats_env && vk.frame >= vk.async_sched_stats_frame + 600u)
	{
		vk.async_sched_stats_frame = vk.frame;
		host_logf(HOST_LOG_INFO, "vulkan: stats: async_sched prepass_batches=%llu (%llu jobs) post_batches=%llu (%llu jobs)",
			(unsigned long long)vk.async_sched_batches[XGPU_VULKAN_ASYNC_STAGE_PREPASS],
			(unsigned long long)vk.async_sched_jobs[XGPU_VULKAN_ASYNC_STAGE_PREPASS],
			(unsigned long long)vk.async_sched_batches[XGPU_VULKAN_ASYNC_STAGE_POST],
			(unsigned long long)vk.async_sched_jobs[XGPU_VULKAN_ASYNC_STAGE_POST]);
	}
	return async_serial;
}

void xgpu_vulkan_async_stage_wait(int stage, VkPipelineStageFlags dst_stage, int flush_overlapped_gfx)
{
	uint64_t serial;
	uint32_t i, count;
	struct
	{
		xgpu_vulkan_async_finish_fn acquire_fn;
		void *ctx;
	} pending[XGPU_VULKAN_ASYNC_STAGE_JOBS_MAX];

	if (stage < 0 || stage >= XGPU_VULKAN_ASYNC_STAGES)
		return;
	serial = vk.async_stages[stage].in_flight_serial;
	if (!serial)
		return;
	count = vk.async_stages[stage].in_flight_count;
	for (i = 0; i < count && i < XGPU_VULKAN_ASYNC_STAGE_JOBS_MAX; i++)
	{
		pending[i].acquire_fn = vk.async_stages[stage].in_flight[i].acquire_fn;
		pending[i].ctx = vk.async_stages[stage].in_flight[i].ctx;
	}
	vk.async_stages[stage].in_flight_serial = 0;
	vk.async_stages[stage].in_flight_count = 0;
	/* Submit overlapped graphics work (e.g. G2 VisBuf) WITHOUT waiting on this async batch,
	 * then attach the timeline semaphore wait to the consumer graphics batch (G3) that follows. */
	if (flush_overlapped_gfx && vk.recording)
		(void)xgpu_vulkan_fence();
	xgpu_vulkan_async_compute_wait_main(serial, dst_stage);
	for (i = 0; i < count; i++)
	{
		if (pending[i].acquire_fn)
			pending[i].acquire_fn(serial, pending[i].ctx);
	}
}

/* Wait until graphics serial `fence` AND any async compute work submitted at or before
 * `fence` have completed. Never drain newer in-flight async work from a later frame
 * (calling vkQueueWaitIdle(vk.async_queue) here previously stalled frame N-1 retirement
 * behind frame N's in-flight graphics + async work, causing a ~5.5 ms inter-frame bubble
 * on AMD RADV). */
void xgpu_vulkan_wait(uint64_t fence)
{
	uint64_t async_needed;

	serial_wait(fence);
	async_needed = async_serial_up_to(fence);
	if (async_needed)
		async_serial_wait(async_needed);
	ring_reclaim();
	garbage_collect();
}

