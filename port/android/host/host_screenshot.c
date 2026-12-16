/*
HOST_SCREENSHOT.C

The screenshot key's files (controls.screenshot): the frame the guest asks
for (XGPU_STREAM_SCREENSHOT, which host_render_stream.c reads from the
backend, tone mapped) written as a PNG with SDL into the folder the guest
names (its data folder's screenshots), named for the local date and time,
YYYY-MM-DD_HH.MM.SS.png; another in the same second YYYY-MM-DD_HH.MM.SS_2.png,
_3 and on, so that none is written over.

The PNG's deflate takes a 4K frame most of a second, and the record that
asks for it holds the render thread and the game's (which waits for its
answer): the name is chosen and the pixels copied at once, and the file is
written on a thread of its own, as <name>.part, renamed to <name> once
whole, so that a reader that waits for <name> (report.c's zip) never reads
half a picture. host_screenshot_finish waits for those being written.

display.hdr's back buffer comes as its half floats
(host_screenshot_write_halves), tone mapped into BGRA8 on the same thread
(xgpu_hdr_sdr_pixel, as the backends' read_target with tone_map): its powf
a pixel took a 4K frame up to a tenth of a second, which the render thread
had spent on it. Where the backend can, the frame comes still being read
back (host_screenshot_write_later: read_target_later's), and the thread
waits for the GPU and reads it where the GPU left it, so that the render
thread neither waits for the GPU nor copies the frame (a 4K HDR one's
66 MB, with the wait, held it and the game about 50 ms).
*/

#include "host_render_stream.h"
/* (the reference's xgpu_hdr_sdr_pixel: the backends' tone_map) */
#define XGPU_HDR_REFERENCE
#include "xgpu_hdr.h"

#include <SDL3/SDL.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* (pictures in one second, at most) */
#define SCREENSHOT_COLLISIONS 1000
/* (pictures written on their threads at once, at most: each holds a copy
of the frame; past them, written on the caller's) */
#define SCREENSHOT_WRITERS 2

/* a picture written on its thread */
struct screenshot_job
{
	unsigned char *bgra;
	/* (display.hdr's half floats, RGBA, malloc'd: made bgra on the
	thread) */
	uint16_t *halves;
	/* (or the frame still being read back: its pixels, waited for and made
	bgra on the thread, then released) */
	struct host_render_later_pixels *later;
	uint32_t width, height;
	char *path, *part;
	SDL_Thread *thread;
};

static struct
{
	SDL_Mutex *lock;
	struct screenshot_job *jobs[SCREENSHOT_WRITERS];
	int at_exit;
} writers;

void host_screenshot_name(char *name, uint32_t name_size, int year, int month, int day, int hour, int minute,
	int second, unsigned collision)
{
	if (collision)
		snprintf(name, name_size, "%04d-%02d-%02d_%02d.%02d.%02d_%u.png", year, month, day, hour, minute, second,
			collision + 1);
	else
		snprintf(name, name_size, "%04d-%02d-%02d_%02d.%02d.%02d.png", year, month, day, hour, minute, second);
}

/* (a failure's reason in name, for the guest's message) */
static int failed(char *name, uint32_t name_size, const char *reason)
{
	snprintf(name, name_size, "%s", reason);
	return 0;
}

/* a half float's value (IEEE 754's binary16, as the Vulkan backend's
half_value: the largest exponent infinity) */
static float half_value(uint16_t half)
{
	int exponent = (half >> 10) & 31;
	float magnitude = exponent == 0 ? ldexpf((float)(half & 1023), -24) : exponent == 31 ? INFINITY :
		ldexpf((float)((half & 1023) | 1024), exponent - 25);

	return half & 0x8000 ? -magnitude : magnitude;
}

/* display.hdr's half floats (RGBA) tone mapped into BGRA8 as an SDR
display shows them (xgpu_hdr_sdr_pixel); NULL if out of memory */
static unsigned char *halves_tone_mapped(const uint16_t *halves, uint32_t width, uint32_t height)
{
	size_t pixels = (size_t)width * height, pixel;
	unsigned char *bgra = SDL_malloc(pixels * 4);
	float *values = SDL_malloc(65536 * sizeof(*values));
	uint32_t half;

	if (bgra && values)
	{
		for (half = 0; half < 65536; half++)
			values[half] = half_value((uint16_t)half);
		for (pixel = 0; pixel < pixels; pixel++)
		{
			float rgba[4] = { values[halves[pixel * 4]], values[halves[pixel * 4 + 1]], values[halves[pixel * 4 + 2]],
				values[halves[pixel * 4 + 3]] };

			xgpu_hdr_sdr_pixel(rgba, bgra + pixel * 4);
		}
	}
	else
	{
		SDL_free(bgra);
		bgra = NULL;
	}
	SDL_free(values);
	return bgra;
}

/* the pixels written as a PNG at path: through part (renamed to path once
whole) when part is given; 1 if written */
static int png_write(unsigned char *bgra, uint32_t width, uint32_t height, const char *path, const char *part)
{
	SDL_Surface *surface;
	size_t pixel;
	int written;

	/* (the frame's alpha is the game's scratch, not transparency) */
	for (pixel = 0; pixel < (size_t)width * height; pixel++)
		bgra[pixel * 4 + 3] = 0xff;
	surface = SDL_CreateSurfaceFrom((int)width, (int)height, SDL_PIXELFORMAT_BGRA32, bgra, (int)(width * 4));
	written = surface && SDL_SavePNG(surface, part ? part : path);
	SDL_DestroySurface(surface);
	if (part)
	{
		written = written && SDL_RenamePath(part, path);
		if (!written)
			SDL_RemovePath(part);
	}
	return written;
}

/* the frame read back for a job (job->later): waited for, made BGRA8 (a
copy, whose alpha png_write sets; display.hdr's tone mapped, as
read_target's tone_map; display.output_depth's 16-bit channels rounded to
8, as the Vulkan backend's read_pixels), and let go of; NULL if it never
came or there is no memory */
static unsigned char *later_bgra(struct screenshot_job *job)
{
	const void *pixels = job->later->wait(job->later);
	size_t count = (size_t)job->width * job->height, pixel;
	unsigned char *bgra = NULL;

	if (pixels && job->later->format == HOST_RENDER_LATER_HALVES)
		bgra = halves_tone_mapped(pixels, job->width, job->height);
	else if (pixels && (bgra = SDL_malloc(count * 4)) != NULL)
	{
		if (job->later->format == HOST_RENDER_LATER_DEEP)
		{
			const uint16_t *from = pixels;

			/* (RGBA as BGRA) */
			for (pixel = 0; pixel < count; pixel++)
			{
				bgra[pixel * 4] = (unsigned char)((from[pixel * 4 + 2] * 255u + 32767u) / 65535u);
				bgra[pixel * 4 + 1] = (unsigned char)((from[pixel * 4 + 1] * 255u + 32767u) / 65535u);
				bgra[pixel * 4 + 2] = (unsigned char)((from[pixel * 4] * 255u + 32767u) / 65535u);
				bgra[pixel * 4 + 3] = (unsigned char)((from[pixel * 4 + 3] * 255u + 32767u) / 65535u);
			}
		}
		else
			memcpy(bgra, pixels, count * 4);
	}
	job->later->release(job->later);
	job->later = NULL;
	return bgra;
}

static int SDLCALL job_run(void *data)
{
	struct screenshot_job *job = data;

	if (job->later)
	{
		job->bgra = later_bgra(job);
		if (!job->bgra)
		{
			SDL_RemovePath(job->part);
			SDL_Log("screenshot: %s could not be written (the frame could not be read back)", job->path);
			return 0;
		}
	}
	else if (job->halves)
	{
		job->bgra = halves_tone_mapped(job->halves, job->width, job->height);
		free(job->halves);
		job->halves = NULL;
		if (!job->bgra)
		{
			SDL_RemovePath(job->part);
			SDL_Log("screenshot: %s could not be written (out of memory)", job->path);
			return 0;
		}
	}
	if (!png_write(job->bgra, job->width, job->height, job->path, job->part))
		SDL_Log("screenshot: %s could not be written", job->path);
	return 0;
}

static void job_free(struct screenshot_job *job)
{
	if (job->later)
		job->later->release(job->later);
	SDL_free(job->bgra);
	free(job->halves);
	SDL_free(job->path);
	SDL_free(job->part);
	SDL_free(job);
}

/* the jobs' lock, made once (the first picture is asked for on the render
thread, before any job) */
static SDL_Mutex *writers_lock(void)
{
	if (!writers.lock)
		writers.lock = SDL_CreateMutex();
	return writers.lock;
}

/* (with the lock held) the jobs whose files are written, let go of; wait:
every one waited for */
static void jobs_reap(int wait)
{
	int index, status;

	for (index = 0; index < SCREENSHOT_WRITERS; index++)
	{
		struct screenshot_job *job = writers.jobs[index];

		if (!job)
			continue;
		if (!wait && SDL_GetThreadState(job->thread) != SDL_THREAD_COMPLETE)
			continue;
		SDL_WaitThread(job->thread, &status);
		job_free(job);
		writers.jobs[index] = NULL;
	}
}

void host_screenshot_finish(void)
{
	SDL_Mutex *lock = writers_lock();

	SDL_LockMutex(lock);
	jobs_reap(1);
	SDL_UnlockMutex(lock);
}

static void at_exit(void)
{
	host_screenshot_finish();
}

/* the picture (bgra, copied; or *halves, taken when started: *halves
NULL then; or *later, the same) handed to a thread of its own; 0 if none can
take it (too many being written, or no memory or thread), for the caller to
write it */
static int job_start(const unsigned char *bgra, uint16_t **halves, struct host_render_later_pixels **later,
	uint32_t width, uint32_t height, const char *path)
{
	SDL_Mutex *lock = writers_lock();
	struct screenshot_job *job;
	size_t bytes = (size_t)width * height * 4, part_size = strlen(path) + 6;
	SDL_IOStream *reserve;
	int index, started = 0;

	if (!lock)
		return 0;
	SDL_LockMutex(lock);
	jobs_reap(0);
	for (index = 0; index < SCREENSHOT_WRITERS && writers.jobs[index]; index++)
		;
	job = index < SCREENSHOT_WRITERS ? SDL_calloc(1, sizeof(*job)) : NULL;
	if (job)
	{
		job->bgra = *halves || *later ? NULL : SDL_malloc(bytes);
		job->path = SDL_strdup(path);
		job->part = SDL_malloc(part_size);
		job->width = width;
		job->height = height;
	}
	if (job && (*halves || *later || job->bgra) && job->path && job->part)
	{
		if (!*halves && !*later)
			memcpy(job->bgra, bgra, bytes);
		/* Assign before spawning so the worker thread cannot observe NULL
		 * pointers if scheduled before the caller resumes. */
		job->halves = *halves;
		job->later = *later;
		snprintf(job->part, part_size, "%s.part", path);
		/* (the .part made now: the name taken, for the next picture of
		this second, before its file is written) */
		reserve = SDL_IOFromFile(job->part, "wb");
		if (reserve && SDL_CloseIO(reserve))
		{
			job->thread = SDL_CreateThread(job_run, "screenshot", job);
			started = job->thread != NULL;
			if (!started)
				SDL_RemovePath(job->part);
		}
	}
	if (started)
	{
		/* (the thread's from now on) */
		*halves = NULL;
		*later = NULL;
		writers.jobs[index] = job;
		if (!writers.at_exit)
			writers.at_exit = atexit(at_exit) == 0;
	}
	else if (job)
	{
		/* Keep caller ownership on failure so job_free does not double-free. */
		job->halves = NULL;
		job->later = NULL;
		job_free(job);
	}
	SDL_UnlockMutex(lock);
	return started;
}

/* bgra's (copied) or *halves' picture (taken, *halves NULL, when its
thread writes it; else the caller's to free), or *later's (the same; where
no thread takes it, -1: it is not waited for here, on the render thread,
whose work it waits for) */
static int screenshot_write(unsigned char *bgra, uint16_t **halves, struct host_render_later_pixels **later,
	uint32_t width, uint32_t height, const char *directory, char *name, uint32_t name_size)
{
	SDL_Time now;
	SDL_DateTime date;
	size_t path_size;
	unsigned collision;
	char *path;
	int written;

	if (!name_size)
		return 0;
	if (!width || !height || width > INT_MAX / 4 || height > INT_MAX / width)
		return failed(name, name_size, "no picture");
	if (!SDL_CreateDirectory(directory))
		return failed(name, name_size, "the screenshots folder cannot be made");
	if (!SDL_GetCurrentTime(&now) || !SDL_TimeToDateTime(now, &date, true))
		return failed(name, name_size, "no clock");
	path_size = strlen(directory) + 1 + name_size + 5;
	path = SDL_malloc(path_size);
	if (!path)
		return failed(name, name_size, "out of memory");
	for (collision = 0; collision < SCREENSHOT_COLLISIONS; collision++)
	{
		host_screenshot_name(name, name_size, date.year, date.month, date.day, date.hour, date.minute, date.second,
			collision);
		snprintf(path, path_size, "%s/%s.part", directory, name);
		if (SDL_GetPathInfo(path, NULL))
			continue;
		path[strlen(path) - 5] = 0;
		if (!SDL_GetPathInfo(path, NULL))
			break;
	}
	if (collision == SCREENSHOT_COLLISIONS)
	{
		SDL_free(path);
		return failed(name, name_size, "too many in one second");
	}
	/* (on a thread of its own, or, if none takes it, here) */
	written = job_start(bgra, halves, later, width, height, path);
	if (!written && *later)
	{
		SDL_free(path);
		name[0] = 0;
		return -1;
	}
	if (!written && *halves)
	{
		bgra = halves_tone_mapped(*halves, width, height);
		written = bgra && png_write(bgra, width, height, path, NULL);
		SDL_free(bgra);
	}
	else if (!written)
		written = png_write(bgra, width, height, path, NULL);
	SDL_free(path);
	if (!written)
		return failed(name, name_size, "the file cannot be written");
	return 1;
}

int host_screenshot_write(unsigned char *bgra, uint32_t width, uint32_t height, const char *directory, char *name,
	uint32_t name_size)
{
	uint16_t *halves = NULL;
	struct host_render_later_pixels *later = NULL;

	return screenshot_write(bgra, &halves, &later, width, height, directory, name, name_size);
}

int host_screenshot_write_halves(uint16_t *halves, uint32_t width, uint32_t height, const char *directory, char *name,
	uint32_t name_size)
{
	struct host_render_later_pixels *later = NULL;
	int written = screenshot_write(NULL, &halves, &later, width, height, directory, name, name_size);

	free(halves);
	return written;
}

int host_screenshot_write_later(struct host_render_later_pixels *pixels, uint32_t width, uint32_t height,
	const char *directory, char *name, uint32_t name_size)
{
	uint16_t *halves = NULL;
	int written = screenshot_write(NULL, &halves, &pixels, width, height, directory, name, name_size);

	/* (not taken: a failure before a thread, or none free) */
	if (pixels)
		pixels->release(pixels);
	return written;
}

/* ---------- READ_THUMBNAIL's pictures (host_render_stream.c's read_thumbnail)

A kept checkpoint's small picture of the frame: the frame's copy waited for
here, on a thread of its own, and its middle (cut to the picture's shape)
sampled at samples by samples points a texel, each point read as the
screenshot's pixels are (display.hdr's tone mapped, xgpu_hdr_sdr_pixel;
display.output_depth's rounded to 8 bits), their mean the texel: what the
game made of the whole frame read back and tone mapped on the render
thread (checkpoint_history.c's checkpoint_shot_sample), from its few points
alone, with the render thread and the game waiting for neither */

struct thumbnail_job
{
	struct host_render_later_pixels *later;
	uint32_t source_width, source_height, width, height, samples;
	unsigned char *rgb;
	uint32_t *done;
};

/* a point of the frame as BGRA8, as the screenshot's pixels read */
static void thumbnail_point(const void *pixels, int format, size_t at, unsigned char bgra[4])
{
	if (format == HOST_RENDER_LATER_HALVES)
	{
		const uint16_t *from = (const uint16_t *)pixels + at * 4;
		float rgba[4] = { half_value(from[0]), half_value(from[1]), half_value(from[2]), half_value(from[3]) };

		xgpu_hdr_sdr_pixel(rgba, bgra);
	}
	else if (format == HOST_RENDER_LATER_DEEP)
	{
		const uint16_t *from = (const uint16_t *)pixels + at * 4;

		bgra[0] = (unsigned char)((from[2] * 255u + 32767u) / 65535u);
		bgra[1] = (unsigned char)((from[1] * 255u + 32767u) / 65535u);
		bgra[2] = (unsigned char)((from[0] * 255u + 32767u) / 65535u);
		bgra[3] = (unsigned char)((from[3] * 255u + 32767u) / 65535u);
	}
	else
		memcpy(bgra, (const unsigned char *)pixels + at * 4, 4);
}

/* the frame's middle (cut to the picture's shape) sampled into rgb: width
by height texels, each the mean of samples by samples points */
static void thumbnail_sample(const void *pixels, int format, uint32_t source_width, uint32_t source_height,
	unsigned char *rgb, uint32_t width, uint32_t height, uint32_t samples)
{
	uint64_t crop_width = source_width, crop_height = source_height, x0 = 0, y0 = 0;
	uint32_t x, y, sx, sy, channel, n = samples;

	if ((uint64_t)source_width * height > (uint64_t)source_height * width)
	{
		crop_width = (uint64_t)source_height * width / height;
		x0 = (source_width - crop_width) / 2;
	}
	else
	{
		crop_height = (uint64_t)source_width * height / width;
		y0 = (source_height - crop_height) / 2;
	}
	for (y = 0; y < height; y++)
	{
		for (x = 0; x < width; x++)
		{
			uint32_t sums[3] = { 0, 0, 0 };

			for (sy = 0; sy < n; sy++)
			{
				uint64_t py = y0 + ((uint64_t)y * n + sy) * crop_height / ((uint64_t)height * n);

				for (sx = 0; sx < n; sx++)
				{
					uint64_t px = x0 + ((uint64_t)x * n + sx) * crop_width / ((uint64_t)width * n);
					unsigned char bgra[4];

					thumbnail_point(pixels, format, (size_t)(py * source_width + px), bgra);
					sums[0] += bgra[2];
					sums[1] += bgra[1];
					sums[2] += bgra[0];
				}
			}
			for (channel = 0; channel < 3; channel++)
				rgb[((size_t)y * width + x) * 3 + channel] = (unsigned char)(sums[channel] / (n * n));
		}
	}
}

static int SDLCALL thumbnail_run(void *data)
{
	struct thumbnail_job *job = data;
	const void *pixels = job->later->wait(job->later);
	uint32_t result = 2u;

	if (pixels)
	{
		thumbnail_sample(pixels, job->later->format, job->source_width, job->source_height, job->rgb, job->width,
			job->height, job->samples);
		result = 1u;
	}
	job->later->release(job->later);
	__atomic_store_n(job->done, result, __ATOMIC_RELEASE);
	SDL_free(job);
	return 0;
}

int host_screenshot_thumbnail(struct host_render_later_pixels *pixels, uint32_t source_width, uint32_t source_height,
	unsigned char *rgb, uint32_t width, uint32_t height, uint32_t samples, uint32_t *done)
{
	struct thumbnail_job *job = SDL_calloc(1, sizeof(*job));
	SDL_Thread *thread;

	if (!job)
	{
		pixels->release(pixels);
		return 0;
	}
	job->later = pixels;
	job->source_width = source_width;
	job->source_height = source_height;
	job->rgb = rgb;
	job->width = width;
	job->height = height;
	job->samples = samples;
	job->done = done;
	thread = SDL_CreateThread(thumbnail_run, "thumbnail", job);
	if (!thread)
	{
		pixels->release(pixels);
		SDL_free(job);
		return 0;
	}
	SDL_DetachThread(thread);
	return 1;
}
