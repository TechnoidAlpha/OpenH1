/*
XGPU_VULKAN_FRAMEGEN.C

display.frame_generation in the Vulkan backend (xgpu_vulkan_framegen.h).

- The view (MOTION's _UPSCALE, xgpu_vulkan_stream.c): its depth and motion
  copied into images of this file's, at their size, and the back buffer
  it was upscaled into copied as the frame before its HUD; the camera kept.
  The copies are the frame's: what draws into the targets after them (the
  HUD, the next window) changes none of them.
- The frame's end (xgpu_vulkan.c's frame_present): the generator records
  the generated frame into an image of this file's, the back buffer's size
  and format, which xgpu_vulkan.c presents as it does a drawn frame (its
  last pass and all), then the drawn frame, held for this file's thread.
- The thread: waits for the generated frame's work to be done on the GPU
  (its time is the frame's on screen, with no vsync), then for half the
  drawn frames' interval (the times between generated frames done, an
  average of the last eight), then presents the drawn one. The render
  thread presents nothing more until it has (xgpu_vulkan_framegen_presented).
- A line in the log every 5 seconds while frames are generated: the frames
  drawn and shown a second, and how long after the generated frame the
  drawn one was presented.
*/

#include "xgpu_vulkan_framegen.h"
#include "xgpu_vulkan_dlss.h"
#include "xgpu_vulkan_pacing.h"
#include "host.h"
#include "host_render_stream.h"

#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* the longest a drawn frame's interval is taken to be (a hitch, a load:
the drawn frame then shown at once) */
#define FRAMEGEN_INTERVAL_MOST_NS 100000000ull
/* a wait for the GPU, in parts (the thread stops between them) */
#define FRAMEGEN_WAIT_PART_NS 50000000ull
/* the log's line, every */
#define FRAMEGEN_REPORT_NS 5000000000ull
/* FIFO queue of pending presents on the presenting thread (render thread
enqueues generated + drawn pairs without stalling for half a frame) */
#define FRAMEGEN_QUEUE_CAPACITY 8u
/* median filter window for drawn-frame intervals (rejects single-frame spikes
while adapting to workload transitions in 3 frames) */
#define FRAMEGEN_INTERVAL_SAMPLES 5u

struct framegen_present_job
{
	VkSwapchainKHR swapchain;
	uint32_t index;
	VkSemaphore semaphore;
	uint64_t serial, generated, reflex_id;
	PFN_vkQueuePresentKHR queue_present;
	VkQueue queue_handle;
	int flags;
};

static const struct xgpu_vulkan_framegen_generator framegen_generators[XGPU_VULKAN_FRAMEGEN_COUNT] = {
	{ NULL, NULL, NULL },
	{ "NVIDIA DLSS Frame Generation", xgpu_vulkan_dlss_fg_available, xgpu_vulkan_dlss_fg_generate },
};

static struct
{
	/* display.frame_generation (atomic); as last said in the log */
	uint32_t mode;
	int said_mode;
	const char *said_reason;
	/* the view this frame: windows upscaled, and the one's copies */
	int views, hudless_valid;
	struct xgpu_vulkan_image *depth, *motion, *hudless, *hudless_of, *output;
	/* (display.hdr) the frame encoded (copied out only when hudless also encodes) */
	struct xgpu_vulkan_image *encoded;
	int32_t rectangle[4];
	float near_plane, far_plane, field_of_view;
	float reproject[4][4];
	float jitter[2];
	int reset, generated_last, said_first;
	/* (HALO_FRAME_GENERATION_SHOTS) the pictures written, the generated
	frames since the last */
	uint32_t shots, since_shot;
	/* the generated frame's submission */
	uint64_t generated_serial;
	PFN_vkCmdCopyImage copy_image;
	PFN_vkWaitSemaphores wait_semaphores;
#ifdef VK_NV_low_latency2
	PFN_vkSetLatencyMarkerNV set_latency_marker;
#endif
	VkDevice device;
	VkSemaphore timeline;
	/* the thread, its lock and the queue's */
	pthread_mutex_t lock, queue;
	pthread_cond_t work, idle;
	pthread_t thread;
	int started, stopping;
	/* FIFO queue of pending presents and active-present state (under lock) */
	struct framegen_present_job jobs[FRAMEGEN_QUEUE_CAPACITY];
	uint32_t job_head, job_count;
	int presenting;
	uint64_t completed_presents;
	VkResult result;
	/* (the thread's) the last generated frame done, median-filtered drawn
	frames' interval (nanoseconds) */
	uint64_t last_done, interval;
	uint64_t interval_samples[FRAMEGEN_INTERVAL_SAMPLES];
	uint32_t interval_sample_count, interval_sample_next;
	/* the log's counts: since when, frames drawn and generated, the drawn
	frames' delays after the generated ones (summed under lock) */
	uint64_t report_from, drawn, generated, delays;
} framegen;

static uint64_t framegen_now_ns(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000000000ull + (uint64_t)now.tv_nsec;
}

/* Absolute CLOCK_MONOTONIC sleep with EINTR retry so timer drift or signal
interruption never causes premature back-to-back presents. */
static void framegen_sleep_until_ns(uint64_t target_ns)
{
	struct timespec until;

	until.tv_sec = (time_t)(target_ns / 1000000000ull);
	until.tv_nsec = (long)(target_ns % 1000000000ull);
	while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &until, NULL) == EINTR)
	{
		if (__atomic_load_n(&framegen.stopping, __ATOMIC_ACQUIRE))
			break;
	}
}

/* Update the drawn-frame interval estimate using a 5-sample median filter:
immune to single-frame spikes while adapting to real scene transitions in 3
frames, and resets cleanly after loads/menus/stalls (>= 100 ms). */
static uint64_t framegen_interval_update(uint64_t done)
{
	uint64_t interval = framegen.interval;

	if (framegen.last_done && done > framegen.last_done)
	{
		uint64_t dt = done - framegen.last_done;

		if (dt < FRAMEGEN_INTERVAL_MOST_NS)
		{
			uint64_t sorted[FRAMEGEN_INTERVAL_SAMPLES];
			uint32_t i, j, count;

			framegen.interval_samples[framegen.interval_sample_next % FRAMEGEN_INTERVAL_SAMPLES] = dt;
			framegen.interval_sample_next++;
			if (framegen.interval_sample_count < FRAMEGEN_INTERVAL_SAMPLES)
				framegen.interval_sample_count++;
			count = framegen.interval_sample_count;
			for (i = 0; i < count; i++)
				sorted[i] = framegen.interval_samples[i];
			for (i = 1; i < count; i++)
			{
				uint64_t key = sorted[i];

				j = i;
				while (j > 0 && sorted[j - 1] > key)
				{
					sorted[j] = sorted[j - 1];
					j--;
				}
				sorted[j] = key;
			}
			interval = sorted[count / 2];
		}
		else
		{
			/* Load screen, menu pause, or major hitch: discard stale history. */
			framegen.interval_sample_count = 0;
			framegen.interval_sample_next = 0;
			interval = 0;
		}
	}
	framegen.last_done = done;
	pthread_mutex_lock(&framegen.lock);
	framegen.interval = interval;
	pthread_mutex_unlock(&framegen.lock);
	return interval;
}

/* (the thread's) 1 once the timeline has reached serial; 0 if the thread is
stopped first */
static int framegen_timeline_wait(uint64_t serial)
{
	VkSemaphoreWaitInfo info;

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
	info.semaphoreCount = 1;
	info.pSemaphores = &framegen.timeline;
	info.pValues = &serial;
	for (;;)
	{
		VkResult result = framegen.wait_semaphores(framegen.device, &info, FRAMEGEN_WAIT_PART_NS);

		if (result != VK_TIMEOUT)
			return result == VK_SUCCESS;
		if (__atomic_load_n(&framegen.stopping, __ATOMIC_ACQUIRE))
			return 0;
	}
}

static void *framegen_presenting_thread(void *unused)
{
	(void)unused;
	pthread_mutex_lock(&framegen.lock);
	for (;;)
	{
		struct framegen_present_job job;
		VkPresentInfoKHR info;
		uint64_t done, at, now, interval;
		VkResult result = VK_SUCCESS;
		int is_generated, is_fifo;

		while (!framegen.job_count && !framegen.stopping)
			pthread_cond_wait(&framegen.work, &framegen.lock);
		if (framegen.stopping && !framegen.job_count)
			break;
		job = framegen.jobs[framegen.job_head];
		framegen.job_head = (framegen.job_head + 1u) % FRAMEGEN_QUEUE_CAPACITY;
		framegen.job_count--;
		framegen.presenting = 1;
		pthread_mutex_unlock(&framegen.lock);

		is_generated = (job.flags & XGPU_VULKAN_FRAMEGEN_PRESENT_GENERATED) != 0;
		is_fifo = (job.flags & XGPU_VULKAN_FRAMEGEN_PRESENT_FIFO) != 0;
		/* Generated frames present immediately in FIFO order after the prior drawn
		frame so WSI flips them the instant their GPU semaphore signals. Drawn frames
		wait for their paired generated frame to finish on GPU, then pace by half the
		median drawn-frame interval (skipped under FIFO/vsync, which paces each
		present to its own refresh). */
		if (!is_generated)
		{
			if (is_fifo)
			{
				framegen.last_done = 0;
				framegen.interval_sample_count = 0;
				framegen.interval_sample_next = 0;
				pthread_mutex_lock(&framegen.lock);
				framegen.interval = 0;
				pthread_mutex_unlock(&framegen.lock);
			}
			else if (framegen_timeline_wait(job.generated))
			{
				done = framegen_now_ns();
				interval = framegen_interval_update(done);
				at = done + interval / 2;
				(void)framegen_timeline_wait(job.serial);
				now = framegen_now_ns();
				if (at > now && !__atomic_load_n(&framegen.stopping, __ATOMIC_ACQUIRE))
					framegen_sleep_until_ns(at);
				now = framegen_now_ns();
				pthread_mutex_lock(&framegen.lock);
				framegen.delays += now - done;
				pthread_mutex_unlock(&framegen.lock);
			}
		}

		memset(&info, 0, sizeof(info));
		info.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
		info.waitSemaphoreCount = job.semaphore ? 1u : 0u;
		info.pWaitSemaphores = job.semaphore ? &job.semaphore : NULL;
		info.swapchainCount = 1;
		info.pSwapchains = &job.swapchain;
		info.pImageIndices = &job.index;
		pthread_mutex_lock(&framegen.queue);
#ifdef VK_NV_low_latency2
		if (framegen.set_latency_marker && job.reflex_id && job.swapchain)
		{
			VkSetLatencyMarkerInfoNV marker;

			memset(&marker, 0, sizeof(marker));
			marker.sType = VK_STRUCTURE_TYPE_SET_LATENCY_MARKER_INFO_NV;
			marker.presentID = job.reflex_id;
			/* Per VK_NV_low_latency2: generated (interpolated) frames use
			OUT_OF_BAND_PRESENT, while real drawn frames use PRESENT so Reflex
			tracks the true frame completion boundary. */
			marker.marker = is_generated ? VK_LATENCY_MARKER_OUT_OF_BAND_PRESENT_START_NV :
				VK_LATENCY_MARKER_PRESENT_START_NV;
			framegen.set_latency_marker(framegen.device, job.swapchain, &marker);
		}
#endif
		result = xgpu_vulkan_pacing_present(job.queue_present, job.queue_handle, &info, 0, job.serial);
#ifdef VK_NV_low_latency2
		if (framegen.set_latency_marker && job.reflex_id && job.swapchain)
		{
			VkSetLatencyMarkerInfoNV marker;

			memset(&marker, 0, sizeof(marker));
			marker.sType = VK_STRUCTURE_TYPE_SET_LATENCY_MARKER_INFO_NV;
			marker.presentID = job.reflex_id;
			marker.marker = is_generated ? VK_LATENCY_MARKER_OUT_OF_BAND_PRESENT_END_NV :
				VK_LATENCY_MARKER_PRESENT_END_NV;
			framegen.set_latency_marker(framegen.device, job.swapchain, &marker);
		}
#endif
		pthread_mutex_unlock(&framegen.queue);
		if (is_generated && (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR))
			host_render_stream_frame_generated();

		pthread_mutex_lock(&framegen.lock);
		if (framegen.result == VK_SUCCESS || result < 0)
			framegen.result = result;
		framegen.presenting = 0;
		framegen.completed_presents++;
		pthread_cond_broadcast(&framegen.idle);
	}
	pthread_mutex_unlock(&framegen.lock);
	return NULL;
}

void xgpu_vulkan_framegen_start(const struct xgpu_vulkan_framegen_device *device)
{
	uint32_t mode = __atomic_load_n(&framegen.mode, __ATOMIC_ACQUIRE);

	memset(&framegen, 0, sizeof(framegen));
	framegen.mode = mode;
	framegen.said_mode = -1;
	framegen.device = device->device;
	framegen.timeline = device->timeline;
	framegen.copy_image = (PFN_vkCmdCopyImage)device->get_device_proc_addr(device->device, "vkCmdCopyImage");
	framegen.wait_semaphores = (PFN_vkWaitSemaphores)device->get_device_proc_addr(device->device, "vkWaitSemaphores");
#ifdef VK_NV_low_latency2
	if (device->low_latency2)
		framegen.set_latency_marker = (PFN_vkSetLatencyMarkerNV)device->get_device_proc_addr(device->device,
			"vkSetLatencyMarkerNV");
#endif
	pthread_mutex_init(&framegen.lock, NULL);
	pthread_mutex_init(&framegen.queue, NULL);
	pthread_cond_init(&framegen.work, NULL);
	pthread_cond_init(&framegen.idle, NULL);
	framegen.result = VK_SUCCESS;
	if (!framegen.copy_image || !framegen.wait_semaphores || !framegen.timeline)
		return;
	if (pthread_create(&framegen.thread, NULL, framegen_presenting_thread, NULL))
	{
		host_logf(HOST_LOG_WARN, "vulkan: frame generation: its presenting thread cannot start");
		return;
	}
	framegen.started = 1;
}

static void framegen_images_free(void)
{
	struct xgpu_vulkan_image **images[] = { &framegen.depth, &framegen.motion, &framegen.hudless, &framegen.output,
		&framegen.encoded };
	size_t index;

	for (index = 0; index < sizeof(images) / sizeof(images[0]); index++)
	{
		if (*images[index])
			xgpu_vulkan_image_destroy(*images[index]);
		*images[index] = NULL;
	}
	framegen.hudless_of = NULL;
	framegen.hudless_valid = 0;
}

void xgpu_vulkan_framegen_stop(void)
{
	if (framegen.started)
	{
		pthread_mutex_lock(&framegen.lock);
		__atomic_store_n(&framegen.stopping, 1, __ATOMIC_RELEASE);
		pthread_cond_broadcast(&framegen.work);
		pthread_mutex_unlock(&framegen.lock);
		pthread_join(framegen.thread, NULL);
		framegen.started = 0;
	}
	framegen_images_free();
}

void xgpu_vulkan_framegen_mode(int mode)
{
	__atomic_store_n(&framegen.mode, (uint32_t)(mode > 0 && mode < XGPU_VULKAN_FRAMEGEN_COUNT ? mode : 0),
		__ATOMIC_RELEASE);
}

int xgpu_vulkan_framegen_available(int mode)
{
	return mode > 0 && mode < XGPU_VULKAN_FRAMEGEN_COUNT && framegen_generators[mode].available &&
		framegen_generators[mode].available();
}

int xgpu_vulkan_framegen_active(void)
{
	int mode = (int)__atomic_load_n(&framegen.mode, __ATOMIC_ACQUIRE);
	int active = framegen.started && xgpu_vulkan_framegen_available(mode);

	if (mode != framegen.said_mode)
	{
		framegen.said_mode = mode;
		framegen.said_reason = NULL;
		if (mode)
			host_logf(HOST_LOG_INFO, "vulkan: display.frame_generation: %s%s", framegen_generators[mode].name,
				active ? "" : framegen.started ? ": not available on this GPU (or the DLSS add-on is not installed)" :
				": no presenting thread");
		else
			host_logf(HOST_LOG_INFO, "vulkan: display.frame_generation: off");
		framegen.report_from = 0;
	}
	return active;
}

/* (render thread) image made again where it is not of format, width by
height: the copy of a target of that description */
static struct xgpu_vulkan_image *framegen_image_like(struct xgpu_vulkan_image *image, uint8_t format, uint32_t width,
	uint32_t height, uint32_t extra_usage)
{
	struct xgpu_vulkan_image_description description;
	uint32_t usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_TARGET | extra_usage;

	if (image && xgpu_vulkan_image_description(image)->format == format &&
		xgpu_vulkan_image_description(image)->width == width && xgpu_vulkan_image_description(image)->height == height &&
		(xgpu_vulkan_image_description(image)->usage & usage) == usage)
		return image;
	if (image)
		xgpu_vulkan_image_destroy(image);
	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.format = format;
	description.usage = usage;
	description.width = width;
	description.height = height;
	description.depth_or_layers = 1;
	description.levels = 1;
	return xgpu_vulkan_image_create(&description);
}

/* (render thread) from copied whole into to, made like it (its depth alone,
a depth image's); to, NULL if it cannot be */
static struct xgpu_vulkan_image *framegen_copy(struct xgpu_vulkan_image *from, struct xgpu_vulkan_image *to, int depth)
{
	const struct xgpu_vulkan_image_description *source = xgpu_vulkan_image_description(from);
	struct xgpu_vulkan_image *read[1], *written[1];
	VkCommandBuffer commands;
	VkImageCopy region;

	to = framegen_image_like(to, source->format, source->width, source->height, 0);
	if (!to)
		return NULL;
	read[0] = from;
	written[0] = to;
	commands = xgpu_vulkan_outside_begin(read, 1, written, 1);
	memset(&region, 0, sizeof(region));
	region.srcSubresource.aspectMask = region.dstSubresource.aspectMask = depth ? VK_IMAGE_ASPECT_DEPTH_BIT :
		VK_IMAGE_ASPECT_COLOR_BIT;
	region.srcSubresource.layerCount = region.dstSubresource.layerCount = 1;
	region.extent.width = source->width;
	region.extent.height = source->height;
	region.extent.depth = 1;
	framegen.copy_image(commands, xgpu_vulkan_image_handle(from), VK_IMAGE_LAYOUT_GENERAL, xgpu_vulkan_image_handle(to),
		VK_IMAGE_LAYOUT_GENERAL, 1, &region);
	xgpu_vulkan_outside_end(commands);
	return to;
}

void xgpu_vulkan_framegen_view(const struct xgpu_vulkan_framegen_view *view)
{
	int defer_hudless;

	if (!framegen.started || !__atomic_load_n(&framegen.mode, __ATOMIC_ACQUIRE))
		return;
	/* (split screen: none generated this frame) */
	if (++framegen.views > 1)
		return;
	/* HDR / RT / PT views always run tone-map + bloom + sun flare and then call
	 * xgpu_vulkan_framegen_view_redrawn() right before the HUD; skip the redundant
	 * 33 MB 4K pre-tone-map copy here so hudless is copied only once per frame. */
	defer_hudless = view->destination &&
		xgpu_vulkan_image_description(view->destination)->format == XGPU_VULKAN_FORMAT_RGBA16F;
	xgpu_vulkan_pass_owner("FRAME GENERATION");
	framegen.depth = framegen_copy(view->depth, framegen.depth, 1);
	framegen.motion = framegen_copy(view->motion, framegen.motion, 0);
	if (defer_hudless)
	{
		framegen.hudless_of = view->destination;
		framegen.hudless_valid = 0;
	}
	else
	{
		framegen.hudless = framegen_copy(view->destination, framegen.hudless, 0);
		framegen.hudless_of = framegen.hudless ? view->destination : NULL;
		framegen.hudless_valid = framegen.hudless != NULL;
	}
	xgpu_vulkan_pass_owner(NULL);
	memcpy(framegen.rectangle, view->source, sizeof(framegen.rectangle));
	framegen.near_plane = view->near_plane;
	framegen.far_plane = view->far_plane;
	framegen.field_of_view = view->field_of_view;
	memcpy(framegen.reproject, view->reproject, sizeof(framegen.reproject));
	framegen.jitter[0] = view->jitter[0];
	framegen.jitter[1] = view->jitter[1];
	framegen.reset = view->reset;
}

void xgpu_vulkan_framegen_view_redrawn(struct xgpu_vulkan_image *target)
{
	if (framegen.views != 1 || !framegen.hudless_of || !target)
		return;
	xgpu_vulkan_pass_owner("FRAME GENERATION");
	framegen.hudless = framegen_copy(target, framegen.hudless, 0);
	framegen.hudless_of = framegen.hudless ? target : NULL;
	framegen.hudless_valid = framegen.hudless != NULL;
	xgpu_vulkan_pass_owner(NULL);
}

/* ---------- the camera */

/* a 4x4 matrix inverted (16 floats, either order: the inverse's the same);
0 where it has none */
static int framegen_inverse(const float m[16], float out[16])
{
	float inv[16], det;
	int index;

	inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] +
		m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
	inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] -
		m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
	inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] +
		m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
	inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] -
		m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
	inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] -
		m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
	inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] +
		m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
	inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] -
		m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
	inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] +
		m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
	inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] +
		m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
	inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] -
		m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
	inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] +
		m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
	inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] -
		m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
	inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] -
		m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
	inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] +
		m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
	inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] -
		m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
	inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] +
		m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
	det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
	if (det == 0.0f || !isfinite(det))
		return 0;
	for (index = 0; index < 16; index++)
		out[index] = inv[index] / det;
	return 1;
}

/* the inputs' camera: the view's projection (D3D's, left-handed: x right,
y up, z ahead; the depth reversed, 1 near, 0 far, as the depth buffer's),
row vectors (a vector times the matrix), and the motion resolve's
reprojection, from the game's clip position (depth 0 near) to the frame
before's: the same with the depth reversed (z' = w - z on both sides),
transposed into row vectors */
static int framegen_camera(struct xgpu_vulkan_framegen_inputs *inputs, uint32_t width, uint32_t height)
{
	float y_scale, depth_range, reversed[16];
	int row, column;

	memset(inputs->view_to_clip, 0, sizeof(inputs->view_to_clip));
	if (!(framegen.field_of_view > 0.0f) || !(framegen.far_plane > framegen.near_plane) ||
		!(framegen.near_plane > 0.0f) || !width || !height)
		return 0;
	inputs->near_plane = framegen.near_plane;
	inputs->far_plane = framegen.far_plane;
	inputs->field_of_view = framegen.field_of_view;
	inputs->aspect = (float)width / (float)height;
	y_scale = 1.0f / tanf(framegen.field_of_view * 0.5f);
	depth_range = framegen.far_plane - framegen.near_plane;
	inputs->view_to_clip[0] = y_scale / inputs->aspect;
	inputs->view_to_clip[5] = y_scale;
	inputs->view_to_clip[10] = -framegen.near_plane / depth_range;
	inputs->view_to_clip[11] = 1.0f;
	inputs->view_to_clip[14] = framegen.near_plane * framegen.far_plane / depth_range;
	if (!framegen_inverse(inputs->view_to_clip, inputs->clip_to_view))
		return 0;
	/* On history reset (first frame, camera cut, unpause, or first frame after
	 * skipping FG), motion_vectors zeroes reproject; supply identity clip
	 * reprojection with reset=1 so NGX resets cleanly without dropping FG. */
	if (framegen.reset || !framegen.generated_last)
	{
		memset(inputs->clip_to_previous, 0, sizeof(inputs->clip_to_previous));
		memset(inputs->previous_to_clip, 0, sizeof(inputs->previous_to_clip));
		inputs->clip_to_previous[0] = inputs->clip_to_previous[5] =
			inputs->clip_to_previous[10] = inputs->clip_to_previous[15] = 1.0f;
		inputs->previous_to_clip[0] = inputs->previous_to_clip[5] =
			inputs->previous_to_clip[10] = inputs->previous_to_clip[15] = 1.0f;
		inputs->reset = 1;
		return 1;
	}
	/* (F R F, F flipping the depth: F's rows 1 0 0 0, 0 1 0 0, 0 0 -1 1,
	0 0 0 1; then each row of it a column) */
	for (row = 0; row < 4; row++)
	{
		for (column = 0; column < 4; column++)
		{
			float value = framegen.reproject[row][column];

			/* (R F: the depth's column negated, w's column gains it) */
			if (column == 2)
				value = -framegen.reproject[row][2];
			else if (column == 3)
				value = framegen.reproject[row][3] + framegen.reproject[row][2];
			reversed[row * 4 + column] = value;
		}
	}
	/* (F times it: the depth's row is w's row less the depth's) */
	for (column = 0; column < 4; column++)
		reversed[8 + column] = reversed[12 + column] - reversed[8 + column];
	for (row = 0; row < 4; row++)
	{
		for (column = 0; column < 4; column++)
			inputs->clip_to_previous[column * 4 + row] = reversed[row * 4 + column];
	}
	if (!framegen_inverse(inputs->clip_to_previous, inputs->previous_to_clip))
	{
		/* Degenerate reprojection (e.g. abrupt cutscene transition): fall back to
		 * identity with reset=1 rather than dropping a generated frame and breaking cadence. */
		memset(inputs->clip_to_previous, 0, sizeof(inputs->clip_to_previous));
		memset(inputs->previous_to_clip, 0, sizeof(inputs->previous_to_clip));
		inputs->clip_to_previous[0] = inputs->clip_to_previous[5] =
			inputs->clip_to_previous[10] = inputs->clip_to_previous[15] = 1.0f;
		inputs->previous_to_clip[0] = inputs->previous_to_clip[5] =
			inputs->previous_to_clip[10] = inputs->previous_to_clip[15] = 1.0f;
		inputs->reset = 1;
	}
	return 1;
}

/* ---------- the frame's end */

static void framegen_report(int generated)
{
	uint64_t now = framegen_now_ns(), delays, interval;

	if (!framegen.report_from)
	{
		framegen.report_from = now;
		framegen.drawn = framegen.generated = 0;
		pthread_mutex_lock(&framegen.lock);
		framegen.delays = 0;
		pthread_mutex_unlock(&framegen.lock);
		return;
	}
	framegen.drawn++;
	framegen.generated += generated != 0;
	if (now - framegen.report_from < FRAMEGEN_REPORT_NS)
		return;
	pthread_mutex_lock(&framegen.lock);
	delays = framegen.delays;
	interval = framegen.interval;
	framegen.delays = 0;
	pthread_mutex_unlock(&framegen.lock);
	{
		double seconds = (double)(now - framegen.report_from) / 1e9;

		host_logf(HOST_LOG_INFO, "vulkan: frame generation: %.1f s: %llu frames drawn, %llu generated: %.1f drawn "
			"and %.1f shown a second; the drawn frame presented %.2f ms after the generated one (half the drawn "
			"frames' interval: %.2f ms)", seconds, (unsigned long long)framegen.drawn,
			(unsigned long long)framegen.generated, (double)framegen.drawn / seconds,
			(double)(framegen.drawn + framegen.generated) / seconds,
			framegen.generated ? (double)delays / 1e6 / (double)framegen.generated : 0.0,
			(double)interval / 2e6);
	}
	framegen.report_from = now;
	framegen.drawn = framegen.generated = 0;
}

/* (a test's) HALO_FRAME_GENERATION_SHOTS=<folder>: every 300th generated
frame (HALO_FRAME_GENERATION_SHOT_EVERY), four at most, written there as
PPM beside the drawn frame after it (generated-<n>.ppm, drawn-<n>.ppm): the
generated frame is presented, never read by the game's own screenshots */
static void framegen_shot_write(struct xgpu_vulkan_image *image, const char *folder, const char *name)
{
	const struct xgpu_vulkan_image_description *description = xgpu_vulkan_image_description(image);
	uint32_t width = description->width, height = description->height, index;
	unsigned char *pixels = malloc((size_t)width * height * 4);
	char path[1100];
	FILE *file;

	if (!pixels)
		return;
	snprintf(path, sizeof(path), "%s/%s-%u.ppm", folder, name, framegen.shots);
	if (xgpu_vulkan_read_pixels(image, 0, pixels, width * 4, 0) && (file = fopen(path, "wb")) != NULL)
	{
		int ten = description->format == XGPU_VULKAN_FORMAT_RGB10A2;

		/* (HDR10's PQ codes as they are, 10 bits: 16-bit PPM) */
		fprintf(file, "P6\n%u %u\n%u\n", width, height, ten ? 1023u : 255u);
		/* (BGRA rows: RGB; A2B10G10R10's words: red's 10 bits lowest) */
		for (index = 0; index < width * height; index++)
		{
			if (ten)
			{
				uint32_t word = (uint32_t)pixels[index * 4] | (uint32_t)pixels[index * 4 + 1] << 8 |
					(uint32_t)pixels[index * 4 + 2] << 16 | (uint32_t)pixels[index * 4 + 3] << 24;
				unsigned char rgb[6];
				int channel;

				for (channel = 0; channel < 3; channel++)
				{
					uint32_t code = word >> (channel * 10) & 1023u;

					rgb[channel * 2] = (unsigned char)(code >> 8);
					rgb[channel * 2 + 1] = (unsigned char)code;
				}
				fwrite(rgb, 1, 6, file);
			}
			else
			{
				unsigned char rgb[3] = { pixels[index * 4 + 2], pixels[index * 4 + 1], pixels[index * 4] };

				fwrite(rgb, 1, 3, file);
			}
		}
		fclose(file);
		host_logf(HOST_LOG_INFO, "vulkan: frame generation: wrote %s", path);
	}
	free(pixels);
}

static void framegen_shot(struct xgpu_vulkan_image *drawn)
{
	const char *folder = getenv("HALO_FRAME_GENERATION_SHOTS");
	const char *every = getenv("HALO_FRAME_GENERATION_SHOT_EVERY");
	uint32_t interval = every && atoi(every) > 0 ? (uint32_t)atoi(every) : 300;

	if (!folder || !*folder || framegen.shots >= 4 || ++framegen.since_shot < interval)
		return;
	framegen.since_shot = 0;
	framegen_shot_write(framegen.output, folder, "generated");
	framegen_shot_write(drawn, folder, "drawn");
	framegen.shots++;
}

struct xgpu_vulkan_image *xgpu_vulkan_framegen_generate(struct xgpu_vulkan_image *image, int hdr,
	xgpu_vulkan_framegen_encode encode, struct xgpu_vulkan_image **drawn)
{
	struct xgpu_vulkan_image *color = image, *hudless = NULL;
	int mode = (int)__atomic_load_n(&framegen.mode, __ATOMIC_ACQUIRE), views = framegen.views;
	int hudless_valid = framegen.hudless_valid;
	struct xgpu_vulkan_image *hudless_of = framegen.hudless_of;
	float jitter[2] = { framegen.jitter[0], framegen.jitter[1] };
	const struct xgpu_vulkan_image_description *description;
	struct xgpu_vulkan_framegen_inputs inputs;
	const char *reason = NULL;

	framegen.views = 0;
	framegen.hudless_valid = 0;
	framegen.hudless_of = NULL;
	framegen.jitter[0] = framegen.jitter[1] = 0.0f;
	if (!mode || !xgpu_vulkan_framegen_active())
	{
		framegen.generated_last = 0;
		return NULL;
	}
	if (!image)
		reason = "no frame";
	else if (views > 1)
		reason = "split screen's windows are not generated";
	else if (!views || !framegen.depth || !framegen.motion)
		reason = "no 3D view upscaled this frame (display.temporal_aa off, or a menu)";
	/* (the frame before its HUD only where it is this frame's back buffer's:
	else none, the HUD then found by the generator itself) */
	if (!reason)
		hudless = hudless_valid && hudless_of == image ? framegen.hudless : NULL;
	/* (display.hdr / RGBA16F PT: encode color and hudless through the frame's
	last pass. Copy color out of the pass's shared target only when hudless
	must also be encoded; hudless stays directly in the pass's target for
	fg_evaluate with zero extra 4K copy.) */
	if (!reason && hdr)
	{
		struct xgpu_vulkan_image *encoded = encode ? encode(image) : NULL;

		xgpu_vulkan_pass_owner("FRAME GENERATION");
		if (encoded && hudless)
		{
			color = framegen.encoded = framegen_copy(encoded, framegen.encoded, 0);
			hudless = color ? encode(hudless) : NULL;
		}
		else
			color = encoded;
		xgpu_vulkan_pass_owner(NULL);
		if (!color)
			reason = "display.hdr's frame cannot be encoded for it (scRGB's output is not one it takes, HDR10's is)";
	}
	if (!reason)
	{
		description = xgpu_vulkan_image_description(color);
		memset(&inputs, 0, sizeof(inputs));
		if (!framegen_camera(&inputs, (uint32_t)(framegen.rectangle[2] - framegen.rectangle[0]),
			(uint32_t)(framegen.rectangle[3] - framegen.rectangle[1])))
			reason = "the view's camera is not one it can take";
		else if (!(framegen.output = framegen_image_like(framegen.output, description->format, description->width,
			description->height, XGPU_VULKAN_USAGE_COMPUTE)))
			reason = "its frame's image cannot be made";
	}
	if (reason)
	{
		/* (said once for each reason in a row) */
		if (framegen.said_reason != reason)
		{
			host_logf(HOST_LOG_INFO, "vulkan: frame generation: none generated: %s", reason);
			framegen.said_reason = reason;
		}
		framegen.generated_last = 0;
		if (framegen.report_from)
			framegen_report(0);
		return NULL;
	}
	framegen.said_reason = NULL;
	inputs.color = color;
	inputs.hudless = hudless;
	inputs.hdr = hdr && description->format == XGPU_VULKAN_FORMAT_RGB10A2 &&
		xgpu_vulkan_image_format(color) == VK_FORMAT_A2B10G10R10_UNORM_PACK32;
	inputs.depth = framegen.depth;
	inputs.motion = framegen.motion;
	memcpy(inputs.rectangle, framegen.rectangle, sizeof(inputs.rectangle));
	inputs.jitter[0] = jitter[0];
	inputs.jitter[1] = jitter[1];
	inputs.reset = inputs.reset || framegen.reset || !framegen.generated_last;
	xgpu_vulkan_pass_owner("FRAME GENERATION");
	if (!framegen_generators[mode].generate(&inputs, framegen.output))
	{
		xgpu_vulkan_pass_owner(NULL);
		framegen.generated_last = 0;
		framegen_report(0);
		return NULL;
	}
	xgpu_vulkan_pass_owner(NULL);
	if (!framegen.said_first)
	{
		host_logf(HOST_LOG_INFO, "vulkan: frame generation: %s: the first frame generated (%ux%u, the view %dx%d%s)",
			framegen_generators[mode].name, description->width, description->height,
			(int)(inputs.rectangle[2] - inputs.rectangle[0]), (int)(inputs.rectangle[3] - inputs.rectangle[1]),
			inputs.hudless ? ", the frame before its HUD given" : ", no frame before its HUD");
		if (hdr)
			host_logf(HOST_LOG_INFO, "vulkan: frame generation: display.hdr's frame generated from its encoding (%s)",
				inputs.hdr ? "HDR10's PQ" : "an SDR display's");
		framegen.said_first = 1;
	}
	framegen.generated_last = 1;
	framegen_report(1);
	framegen_shot(color);
	if (drawn)
		*drawn = color;
	return framegen.output;
}

void xgpu_vulkan_framegen_generated(uint64_t serial)
{
	framegen.generated_serial = serial;
}

/* ---------- the presenting */

void xgpu_vulkan_framegen_present_later(PFN_vkQueuePresentKHR queue_present, VkQueue queue,
	const VkPresentInfoKHR *info, uint64_t serial, uint64_t reflex_id, int flags)
{
	struct framegen_present_job *job;

	if (!framegen.started)
		return;
	pthread_mutex_lock(&framegen.lock);
	while (framegen.job_count >= FRAMEGEN_QUEUE_CAPACITY)
		pthread_cond_wait(&framegen.idle, &framegen.lock);
	job = &framegen.jobs[(framegen.job_head + framegen.job_count) % FRAMEGEN_QUEUE_CAPACITY];
	job->swapchain = info->pSwapchains[0];
	job->index = info->pImageIndices[0];
	job->semaphore = info->waitSemaphoreCount ? info->pWaitSemaphores[0] : VK_NULL_HANDLE;
	job->serial = serial;
	job->generated = (flags & XGPU_VULKAN_FRAMEGEN_PRESENT_GENERATED) ? 0 :
		(framegen.generated_serial ? framegen.generated_serial : serial);
	job->reflex_id = reflex_id;
	job->queue_present = queue_present;
	job->queue_handle = queue;
	job->flags = flags;
	framegen.job_count++;
	pthread_cond_broadcast(&framegen.work);
	pthread_mutex_unlock(&framegen.lock);
}

uint32_t xgpu_vulkan_framegen_pending(void)
{
	uint32_t pending;

	if (!framegen.started)
		return 0;
	pthread_mutex_lock(&framegen.lock);
	pending = framegen.job_count + (framegen.presenting ? 1u : 0u);
	pthread_mutex_unlock(&framegen.lock);
	return pending;
}

void xgpu_vulkan_framegen_wait_below(uint32_t limit)
{
	if (!framegen.started)
		return;
	pthread_mutex_lock(&framegen.lock);
	while (framegen.job_count + (framegen.presenting ? 1u : 0u) >= limit)
		pthread_cond_wait(&framegen.idle, &framegen.lock);
	pthread_mutex_unlock(&framegen.lock);
}

void xgpu_vulkan_framegen_wait_progress(uint64_t timeout_ns)
{
	uint64_t completed;
	struct timespec until;

	if (!framegen.started)
		return;
	pthread_mutex_lock(&framegen.lock);
	if (!framegen.job_count && !framegen.presenting)
	{
		pthread_mutex_unlock(&framegen.lock);
		return;
	}
	completed = framegen.completed_presents;
	clock_gettime(CLOCK_REALTIME, &until);
	until.tv_sec += (time_t)(timeout_ns / 1000000000ull);
	until.tv_nsec += (long)(timeout_ns % 1000000000ull);
	if (until.tv_nsec >= 1000000000L)
	{
		until.tv_sec++;
		until.tv_nsec -= 1000000000L;
	}
	while (framegen.completed_presents == completed && (framegen.job_count || framegen.presenting))
	{
		if (pthread_cond_timedwait(&framegen.idle, &framegen.lock, &until) == ETIMEDOUT)
			break;
	}
	pthread_mutex_unlock(&framegen.lock);
}

VkResult xgpu_vulkan_framegen_poll_result(void)
{
	VkResult result;

	if (!framegen.started)
		return VK_SUCCESS;
	pthread_mutex_lock(&framegen.lock);
	result = framegen.result;
	framegen.result = VK_SUCCESS;
	pthread_mutex_unlock(&framegen.lock);
	return result;
}

VkResult xgpu_vulkan_framegen_presented(void)
{
	VkResult result;

	if (!framegen.started)
		return VK_SUCCESS;
	pthread_mutex_lock(&framegen.lock);
	while (framegen.job_count || framegen.presenting)
		pthread_cond_wait(&framegen.idle, &framegen.lock);
	result = framegen.result;
	framegen.result = VK_SUCCESS;
	pthread_mutex_unlock(&framegen.lock);
	return result;
}

void xgpu_vulkan_framegen_queue_lock(void)
{
	if (framegen.started)
		pthread_mutex_lock(&framegen.queue);
}

void xgpu_vulkan_framegen_queue_unlock(void)
{
	if (framegen.started)
		pthread_mutex_unlock(&framegen.queue);
}
