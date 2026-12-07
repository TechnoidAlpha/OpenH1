/*
XGPU_VULKAN_KERNEL_TIMES.C

debug.kernel_times' sums and log (xgpu_vulkan_kernel_times.h). Each timed
frame's timestamps are sorted by their times, the GPU's order of the work,
and the time between each and the one before it is the work its label names:
the frame's time from its first timestamp to its last split with nothing
counted twice or left out, the GPU's time between its submissions apart.
Every 30 timed frames the sums are logged as milliseconds a frame, the
largest first, after a line that sets their total against the frame's GPU
time as debug.gpu_stats measures it (tools/kernel_times.py reads them):

  vulkan: kernel times: frames F to L (N timed), timed T ms a frame, span S ms,
    between submissions G ms, measured M ms (P% timed), K timestamps a frame
  vulkan: kernel time: X ms, C a frame, LABEL

(each one line). C is how many pieces of the work a frame: a kernel's
launches, a pass's pieces of one kind of draws.
*/

#include "host.h"
#include "xgpu_vulkan_kernel_times.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define KERNEL_LABELS 1024
#define KERNEL_HASH 4096
#define KERNEL_SUMMARY_FRAMES 30
/* (the label of whatever comes past KERNEL_LABELS) */
#define KERNEL_MORE 1

static struct
{
	char texts[KERNEL_LABELS][XGPU_VULKAN_KERNEL_LABEL];
	uint32_t count;
	/* each text's number plus one, by its hash */
	uint16_t hashed[KERNEL_HASH];
	/* the summary's: each label's milliseconds and pieces, the frames, their
	timed work, first to last timestamp and time between submissions, their
	timestamps; the frames measured by debug.gpu_stats and their time */
	double milliseconds[KERNEL_LABELS], pieces[KERNEL_LABELS];
	double frames, timed, span, between, marks, measured, measured_frames;
	uint64_t first_frame, last_frame;
	uint32_t dropped;
} kernel;

static uint32_t kernel_hash(const char *text)
{
	uint32_t hash = 2166136261u;

	while (*text)
		hash = (hash ^ (uint8_t)*text++) * 16777619u;
	return hash;
}

static uint16_t kernel_add(const char *text)
{
	snprintf(kernel.texts[kernel.count], XGPU_VULKAN_KERNEL_LABEL, "%s", text);
	return (uint16_t)kernel.count++;
}

uint16_t xgpu_vulkan_kernel_label(const char *text)
{
	uint32_t slot;

	if (!kernel.count)
	{
		kernel_add("between submissions");
		kernel_add("more labels");
	}
	for (slot = kernel_hash(text) % KERNEL_HASH; kernel.hashed[slot]; slot = (slot + 1) % KERNEL_HASH)
	{
		if (!strcmp(kernel.texts[kernel.hashed[slot] - 1], text))
			return (uint16_t)(kernel.hashed[slot] - 1);
	}
	if (kernel.count >= KERNEL_LABELS)
		return KERNEL_MORE;
	kernel.hashed[slot] = (uint16_t)(kernel.count + 1);
	return kernel_add(text);
}

const char *xgpu_vulkan_kernel_label_text(uint16_t label)
{
	return label < kernel.count ? kernel.texts[label] : "";
}

struct kernel_sorted
{
	int64_t at;
	uint32_t order;
	uint16_t label;
};

static int kernel_order(const void *a, const void *b)
{
	const struct kernel_sorted *left = a, *right = b;

	if (left->at != right->at)
		return left->at < right->at ? -1 : 1;
	return left->order < right->order ? -1 : left->order > right->order;
}

static void kernel_summary(void)
{
	static uint16_t order[KERNEL_LABELS];
	uint32_t count = 0, index, other;
	double frames = kernel.frames;
	char measured[96];

	if (kernel.measured_frames > 0.0)
	{
		double mean = kernel.measured / kernel.measured_frames;

		snprintf(measured, sizeof(measured), "%.3f ms (%.1f%% timed)", mean,
			mean > 0.0 ? 100.0 * kernel.timed / frames / mean : 0.0);
	}
	else
		snprintf(measured, sizeof(measured), "none");
	host_logf(HOST_LOG_INFO, "vulkan: kernel times: frames %llu to %llu (%.0f timed), timed %.3f ms a frame, span "
		"%.3f ms, between submissions %.3f ms, measured %s, %.0f timestamps a frame%s",
		(unsigned long long)kernel.first_frame, (unsigned long long)kernel.last_frame, frames, kernel.timed / frames,
		kernel.span / frames, kernel.between / frames, measured, kernel.marks / frames,
		kernel.dropped ? " (frames left out since the last summary: see the warnings)" : "");
	for (index = 1; index < kernel.count; index++)
	{
		if (kernel.milliseconds[index] > 0.0 || kernel.pieces[index] > 0.0)
			order[count++] = (uint16_t)index;
	}
	/* (the largest first) */
	for (index = 0; index < count; index++)
	{
		uint32_t largest = index;
		uint16_t swap;

		for (other = index + 1; other < count; other++)
		{
			if (kernel.milliseconds[order[other]] > kernel.milliseconds[order[largest]])
				largest = other;
		}
		swap = order[index];
		order[index] = order[largest];
		order[largest] = swap;
		host_logf(HOST_LOG_INFO, "vulkan: kernel time: %.3f ms, %.2f a frame, %s",
			kernel.milliseconds[order[index]] / frames, kernel.pieces[order[index]] / frames,
			kernel.texts[order[index]]);
	}
	memset(kernel.milliseconds, 0, sizeof(kernel.milliseconds));
	memset(kernel.pieces, 0, sizeof(kernel.pieces));
	kernel.frames = kernel.timed = kernel.span = kernel.between = kernel.marks = 0.0;
	kernel.measured = kernel.measured_frames = 0.0;
	kernel.dropped = 0;
}

void xgpu_vulkan_kernel_frame(uint64_t frame, struct xgpu_vulkan_kernel_mark *marks, uint32_t count,
	double tick_milliseconds, uint64_t mask)
{
	static struct kernel_sorted sorted[8192];
	uint32_t index;
	double timed = 0.0, between = 0.0;

	if (count < 2)
		return;
	if (count > sizeof(sorted) / sizeof(sorted[0]))
	{
		xgpu_vulkan_kernel_dropped("more timestamps than the sort holds");
		return;
	}
	for (index = 0; index < count; index++)
	{
		if (!marks[index].available)
		{
			xgpu_vulkan_kernel_dropped("a timestamp never written");
			return;
		}
	}
	for (index = 0; index < count; index++)
	{
		/* (from the first recorded, which need not be the first run: the
		early commands run before the main commands begun before them) */
		uint64_t ahead = (marks[index].ticks - marks[0].ticks) & mask;

		sorted[index].at = ahead > (mask >> 1) ? -(int64_t)((mask - ahead) + 1) : (int64_t)ahead;
		sorted[index].order = index;
		sorted[index].label = marks[index].label < kernel.count ? marks[index].label : KERNEL_MORE;
		if (marks[index].counted && marks[index].label != XGPU_VULKAN_KERNEL_GAP)
			kernel.pieces[sorted[index].label]++;
	}
	qsort(sorted, count, sizeof(sorted[0]), kernel_order);
	for (index = 1; index < count; index++)
	{
		double milliseconds = (double)(sorted[index].at - sorted[index - 1].at) * tick_milliseconds;

		if (sorted[index].label == XGPU_VULKAN_KERNEL_GAP)
			between += milliseconds;
		else
		{
			kernel.milliseconds[sorted[index].label] += milliseconds;
			timed += milliseconds;
		}
	}
	if (!kernel.frames)
		kernel.first_frame = frame;
	kernel.last_frame = frame;
	kernel.frames++;
	kernel.timed += timed;
	kernel.between += between;
	kernel.span += (double)(sorted[count - 1].at - sorted[0].at) * tick_milliseconds;
	kernel.marks += count;
	if (kernel.frames >= KERNEL_SUMMARY_FRAMES)
		kernel_summary();
}

void xgpu_vulkan_kernel_measured(double milliseconds)
{
	kernel.measured += milliseconds;
	kernel.measured_frames++;
}

void xgpu_vulkan_kernel_dropped(const char *why)
{
	static uint32_t said;

	kernel.dropped++;
	/* (the first few alone) */
	if (said < 8)
	{
		said++;
		host_logf(HOST_LOG_WARN, "vulkan: kernel times: a timed frame left out: %s", why);
	}
}
