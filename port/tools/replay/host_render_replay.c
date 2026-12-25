/*
HOST_RENDER_REPLAY.C

The replays' shared part (host_render_replay.h). The guest's memory is a
reservation of 4 GB, at a base as the game's host has it with the base
register (host_memory_base.c), else at the low 4 GB of the process as the
x86-64 Linux host has it; the tool is the guest, writing the recorded
records into the ring where they were and submitting them as the encoder
did (a frame's end, a synchronous record, the ring full), and the same
render thread, decoder and backend play them. Before each record is played,
the memory it reads (the recording's chunks) is put back where it was, and
the pages that changed count as written for the textures' cache (the write
tracking's generations, here).

The backend the stream plays into is the platform's, behind a table of the
replay's own that hands each record on and watches the draws, the targets
and the present: the frame asked for is read there, and the draws are
numbered for its ID buffer.

The recording is played again from its start for a frame before the one
last played: the positions in the ring go on (the records' own, moved by
whole rings), so that the render thread sees one stream.
*/

#include "host.h"
#include "host_render_record.h"
#include "host_render_replay.h"
#include "host_render_stream.h"

#ifndef HALO_REPLAY_NO_SDL
#include <SDL3/SDL.h>
#endif
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stddef.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifndef HALO_REPLAY_BUILD
#define HALO_REPLAY_BUILD "unknown"
#endif

#ifdef _WIN32
/* (Windows's: host_render_replay_win.c) */
const unsigned char *host_render_replay_map(const char *path, size_t *size);
int host_render_replay_low_claim(uint32_t address, uint32_t size);
void host_render_replay_low_watch(void);
void host_render_replay_binary_output(void);
#endif

/* ---------- what the host gives the backend and the decoder, here */

#ifdef HALO_GUEST_BASE
uintptr_t host_guest_base;
#endif
void (*host_memory_remapped)(uint32_t address, uint32_t size);
/* (debug.pass_times: off) */
int host_pass_times;
/* (debug.kernel_times, xgpu_vulkan.c's: HALO_KERNEL_TIMES, the replay
having no config.toml; the replay's own frames timed by kernel as the
game's are) */
int host_kernel_times;
int host_render_replay_verbose;

void host_logf(int priority, const char *format, ...)
{
	va_list arguments;

	if (priority < HOST_LOG_WARN && !host_render_replay_verbose)
		return;
	fprintf(stderr, "host: ");
	va_start(arguments, format);
	vfprintf(stderr, format, arguments);
	va_end(arguments);
	fputc('\n', stderr);
}

void host_fatal(const char *format, ...)
{
	va_list arguments;

	va_start(arguments, format);
	vfprintf(stderr, format, arguments);
	va_end(arguments);
	fputc('\n', stderr);
	exit(2);
}

/* (no game's frames: no stalls detected, host_stall.c) */
void host_stall_frame(void)
{
}

void host_stall_render_thread(void)
{
}

void host_stall_note(const char *what)
{
	(void)what;
}

void host_stall_loading(int active)
{
	(void)active;
}

void host_stall_summary(void)
{
}

/* the guest's memory: pages put back (readable) and their generations */
static size_t page_size;
static uint8_t *pages_restored;
static uint32_t *page_generations;
static _Atomic uint32_t watch_serial = 1;

size_t host_page_size(void)
{
	return page_size;
}

/* ranges found readable: a page is never taken back once put back
(pages_mark), so a range readable once stays readable, and the answer is
kept (address and size in one word, 0 none: no range at address 0 is
readable). The textures ask of each stage of each draw, its whole image's
range, which was a tenth of the render thread's time looked at page by
page. A range not found here is looked at as before, eight pages a word */
#define READABLE_KEPT 1024
static _Atomic uint64_t readable_kept[READABLE_KEPT];

static int pages_readable(uint32_t address, uint32_t size)
{
	uint64_t page, last = ((uint64_t)address + size + page_size - 1) / page_size;
	uint64_t key = (uint64_t)address | (uint64_t)size << 32;
	_Atomic uint64_t *kept = &readable_kept[(uint32_t)((key * 0x9e3779b97f4a7c15ull) >> 54) % READABLE_KEPT];

	if (!address)
		return 0;
	if (atomic_load_explicit(kept, memory_order_relaxed) == key)
		return 1;
	/* (a page past the low 4 GB: not readable, as the walk below found) */
	if (last > 0x100000000ull / page_size)
		return 0;
	page = address / page_size;
	for (; page < last && (page & 7); page++)
	{
		if (!pages_restored[page])
			return 0;
	}
	for (; page + 8 <= last; page += 8)
	{
		uint64_t eight;

		memcpy(&eight, pages_restored + page, sizeof(eight));
		if (eight != 0x0101010101010101ull)
			return 0;
	}
	for (; page < last; page++)
	{
		if (!pages_restored[page])
			return 0;
	}
	atomic_store_explicit(kept, key, memory_order_relaxed);
	return 1;
}

/* readable if every page has been put back; the extent is none, so that
the backend copies what it would read in place (the tool rewrites the
memory while frames are in flight, which the game does not) */
int host_memory_readable_extent(uint32_t address, uint32_t size, uint32_t limit_start, uint32_t limit_end,
	uint32_t *start, uint32_t *end)
{
	(void)limit_start;
	(void)limit_end;
	if (!pages_readable(address, size))
		return 0;
	*start = *end = 0;
	return 1;
}

/* (the low 4 GB's: Vulkan's textures ask it where the guest has no base) */
int host_low_owns(uintptr_t address, size_t size)
{
	return address < 0x100000000ull && size <= 0x100000000ull - address &&
		pages_readable((uint32_t)address, (uint32_t)size);
}

void host_memory_watch_protect(uint32_t address, uint32_t size)
{
	(void)address;
	(void)size;
}

uint32_t host_memory_watch_generation(uint32_t address, uint32_t size)
{
	uint64_t page, last = ((uint64_t)address + size + page_size - 1) / page_size;
	uint32_t newest = 0;

	for (page = address / page_size; page < last && page < 0x100000000ull / page_size; page++)
	{
		if (page_generations[page] > newest)
			newest = page_generations[page];
	}
	return newest;
}

uint32_t host_memory_watch_serial(void)
{
	return atomic_load(&watch_serial);
}

/* (no write tracking here: no faults) */
uint64_t host_memory_watch_faults(void)
{
	return 0;
}

static void pages_mark(uint32_t address, uint32_t size, int written)
{
	uint64_t page, last = ((uint64_t)address + size + page_size - 1) / page_size;
	uint32_t serial = written ? atomic_fetch_add(&watch_serial, 1) + 1 : 0;

	for (page = address / page_size; page < last && page < 0x100000000ull / page_size; page++)
	{
		pages_restored[page] = 1;
		if (written)
			page_generations[page] = serial;
	}
}

/* ---------- LZ4 (Apple's framing of it) */

static uint32_t load32(const unsigned char *bytes)
{
	return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 | (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

/* a block of LZ4's format into to + at (its matches may reach back into
what was decoded before it, from to); the bytes decoded, or SIZE_MAX */
static size_t lz4_block(unsigned char *to, size_t at, size_t to_size, const unsigned char *from, size_t from_size)
{
	size_t in = 0, out = at;

	while (in < from_size)
	{
		unsigned token = from[in++];
		size_t literals = token >> 4, match, offset;
		unsigned char more;

		if (literals == 15)
		{
			do
			{
				if (in >= from_size)
					return SIZE_MAX;
				more = from[in++];
				literals += more;
			} while (more == 255);
		}
		if (literals > from_size - in || literals > to_size - out)
			return SIZE_MAX;
		memcpy(to + out, from + in, literals);
		in += literals;
		out += literals;
		/* (the last sequence has literals alone) */
		if (in == from_size)
			break;
		if (from_size - in < 2)
			return SIZE_MAX;
		offset = (size_t)from[in] | (size_t)from[in + 1] << 8;
		in += 2;
		if (!offset || offset > out)
			return SIZE_MAX;
		match = token & 15;
		if (match == 15)
		{
			do
			{
				if (in >= from_size)
					return SIZE_MAX;
				more = from[in++];
				match += more;
			} while (more == 255);
		}
		match += 4;
		if (match > to_size - out)
			return SIZE_MAX;
		if (offset >= match)
			memcpy(to + out, to + out - offset, match);
		else
		{
			size_t index;

			for (index = 0; index < match; index++)
				to[out + index] = to[out - offset + index];
		}
		out += match;
	}
	return out - at;
}

size_t host_render_replay_lz4_decode(unsigned char *to, size_t to_size, const unsigned char *from, size_t from_size)
{
	size_t in = 0, out = 0;

	while (from_size - in >= 4)
	{
		const unsigned char *header = from + in;

		if (!memcmp(header, "bv4$", 4))
			return out;
		if (!memcmp(header, "bv4-", 4))
		{
			uint32_t size;

			if (from_size - in < 8)
				return 0;
			size = load32(header + 4);
			in += 8;
			if (size > from_size - in || size > to_size - out)
				return 0;
			memcpy(to + out, from + in, size);
			in += size;
			out += size;
		}
		else if (!memcmp(header, "bv41", 4))
		{
			uint32_t decoded, encoded;

			if (from_size - in < 12)
				return 0;
			decoded = load32(header + 4);
			encoded = load32(header + 8);
			in += 12;
			if (encoded > from_size - in || decoded > to_size - out ||
				lz4_block(to, out, out + decoded, from + in, encoded) != decoded)
				return 0;
			in += encoded;
			out += decoded;
		}
		else
		{
			return 0;
		}
	}
	return out;
}

char *host_render_replay_base64(const unsigned char *data, size_t size)
{
	static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	char *text = malloc((size + 2) / 3 * 4 + 1), *to = text;
	size_t index;

	if (!text)
		return NULL;
	for (index = 0; index + 2 < size; index += 3)
	{
		uint32_t triple = (uint32_t)data[index] << 16 | (uint32_t)data[index + 1] << 8 | data[index + 2];

		*to++ = alphabet[triple >> 18];
		*to++ = alphabet[(triple >> 12) & 63];
		*to++ = alphabet[(triple >> 6) & 63];
		*to++ = alphabet[triple & 63];
	}
	if (index < size)
	{
		uint32_t triple = (uint32_t)data[index] << 16 | (index + 1 < size ? (uint32_t)data[index + 1] << 8 : 0);

		*to++ = alphabet[triple >> 18];
		*to++ = alphabet[(triple >> 12) & 63];
		*to++ = index + 1 < size ? alphabet[(triple >> 6) & 63] : '=';
		*to++ = '=';
	}
	*to = 0;
	return text;
}

/* ---------- the recording */

struct chunk
{
	uint32_t address, size;
	const unsigned char *data;
	/* its memory was other than this when the frame was last played in
	order (not again after itself): what the CPU's cost plays count as
	written again */
	uint8_t changed;
};

struct record
{
	uint32_t position, type, size, bytes;
	const unsigned char *data;
	uint32_t chunk_first, chunk_count;
};

/* a frame: its records (first, to the one after its FRAME_END), the
target it presents (0 none) and its size, its draws */
struct frame
{
	uint32_t first, end;
	uint32_t present, width, height;
	uint32_t draws;
	/* its first draw's number in the recording's (marks.draw_owners'), and
	its views (marks.views') */
	uint32_t draw_first, view_first, view_count;
};

static struct
{
	const unsigned char *map;
	size_t map_size;
	/* the blocks' bytes, together: the events */
	unsigned char *body;
	size_t body_size;
	struct host_render_record_file header;
	struct record *records;
	uint32_t record_count;
	struct chunk *chunks;
	uint32_t chunk_count;
	/* the contents by hash (open table) */
	uint64_t *hashes;
	const unsigned char **contents;
	uint32_t content_mask;
	struct frame *frames;
	uint32_t frame_count;
	uint64_t content_bytes;
} recording;

static const unsigned char *content_find(uint64_t hash)
{
	uint32_t index;

	for (index = (uint32_t)hash & recording.content_mask; recording.hashes[index];
		index = (index + 1) & recording.content_mask)
	{
		if (recording.hashes[index] == hash)
			return recording.contents[index];
	}
	return NULL;
}

static void content_put(uint64_t hash, const unsigned char *data)
{
	uint32_t index;

	for (index = (uint32_t)hash & recording.content_mask; recording.hashes[index];
		index = (index + 1) & recording.content_mask)
	{
		if (recording.hashes[index] == hash)
			return;
	}
	recording.hashes[index] = hash;
	recording.contents[index] = data;
}

static int is_draw(uint32_t type)
{
	return type == XGPU_STREAM_DRAW || type == XGPU_STREAM_DRAW_INDICES || type == XGPU_STREAM_DRAW_INDEXED ||
		type == XGPU_STREAM_DRAW_IMMEDIATE;
}

/* ---------- debug.render_marks: what the recording's MARK records say of
its draws (xgpu_stream.h): the strings by their numbers, the owners in
their order, each draw's owner and the game renderer's category it was
drawn in (the CATEGORY records, which every recording has), the views */

static const char *const mark_kind_names[XGPU_STREAM_MARK_KINDS] =
{
	"other", "world_object", "first_person", "bsp", "sky", "decal", "effect", "particle", "contrail", "lightning",
	"weather", "water", "hud", "text", "menu_widget", "cinematic_letterbox", "debug", "detail_object", "lens_flare",
	"fog", "screen_effect", "light_volume", "shadow", "clear",
};

/* rasterizer.h's _rasterizer_profile_* */
static const char *const category_names[] =
{
	"clear", "model_sky", "models", "environment_lightmaps", "environment_shadows", "environment_diffuse_lights",
	"environment_decals_light", "environment_decals_alpha_tested", "environment_textures",
	"environment_decals_primary", "environment_decals_secondary", "environment_specular_lights",
	"environment_specular_lightmaps", "environment_reflection_lightmap_masks", "environment_reflection_mirrors",
	"environment_reflections", "environment_transparents", "environment_fog", "environment_fog_screen", "water",
	"environment_decals_water", "detail_objects", "queued_transparents", "lens_flare_occlusion_submit",
	"lens_flare_occlusion_query", "lens_flares", "screen_effect", "hud", "screen_flash",
};

#define CATEGORY_NAMES (sizeof(category_names) / sizeof(*category_names))

static struct
{
	/* the recording has MARK records */
	int present;
	char **strings;
	uint32_t string_capacity;
	struct xgpu_stream_mark_owner *owners;
	uint32_t owner_count, owner_capacity;
	struct xgpu_stream_mark_view *views;
	uint32_t view_count, view_capacity;
	/* each draw's owner (its index plus one, 0 none) and category (plus
	one, 0 none) */
	uint32_t *draw_owners;
	uint8_t *draw_categories;
} marks;

static int grow(void **array, uint32_t *capacity, uint32_t wanted, size_t size)
{
	uint32_t larger = *capacity ? *capacity : 64;
	void *grown;

	if (wanted < *capacity)
		return 1;
	while (larger <= wanted)
		larger *= 2;
	grown = realloc(*array, (size_t)larger * size);
	if (!grown)
		return 0;
	memset((unsigned char *)grown + (size_t)*capacity * size, 0, (size_t)(larger - *capacity) * size);
	*array = grown;
	*capacity = larger;
	return 1;
}

/* a string of the stream's, kept: bytes that are not UTF-8 as '?' (a
label cut in a character), control characters as spaces */
static char *mark_text(const unsigned char *from, uint32_t length)
{
	char *text = malloc((size_t)length + 1);
	uint32_t at = 0, to = 0;

	if (!text)
		return NULL;
	while (at < length)
	{
		unsigned char byte = from[at];
		uint32_t extra = byte < 0x80 ? 0 : (byte & 0xe0) == 0xc0 ? 1 : (byte & 0xf0) == 0xe0 ? 2 :
			(byte & 0xf8) == 0xf0 ? 3 : 4, index;
		int whole = extra < 4 && at + extra < length;

		for (index = 1; whole && index <= extra; index++)
			whole = (from[at + index] & 0xc0) == 0x80;
		if (!whole || (extra && byte < 0xc2))
		{
			text[to++] = '?';
			at++;
			continue;
		}
		if (!extra)
			text[to++] = byte < 0x20 ? ' ' : (char)byte;
		else
		{
			memcpy(text + to, from + at, extra + 1);
			to += extra + 1;
		}
		at += extra + 1;
	}
	text[to] = 0;
	return text;
}

/* (the frames' index) a MARK record */
static void mark_index(const struct record *record, struct frame *frame, uint32_t *owner)
{
	uint32_t mask = recording.header.ring.size - 1;

	marks.present = 1;
	if (record->type == XGPU_STREAM_MARK_STRING && record->bytes >= sizeof(struct xgpu_stream_mark_string))
	{
		struct xgpu_stream_mark_string string;
		uint32_t offset;

		memcpy(&string, record->data, sizeof(string));
		offset = string.data - (recording.header.ring.buffer + (record->position & mask));
		if (string.number && string.number < 0x1000000u && offset >= sizeof(string) && offset <= record->bytes &&
			string.length < record->bytes - offset &&
			grow((void **)&marks.strings, &marks.string_capacity, string.number, sizeof(*marks.strings)))
		{
			free(marks.strings[string.number]);
			marks.strings[string.number] = mark_text(record->data + offset, string.length);
		}
	}
	else if (record->type == XGPU_STREAM_MARK_VIEW && record->bytes >= sizeof(struct xgpu_stream_mark_view) &&
		grow((void **)&marks.views, &marks.view_capacity, marks.view_count, sizeof(*marks.views)))
	{
		memcpy(&marks.views[marks.view_count++], record->data, sizeof(*marks.views));
		frame->view_count++;
	}
	else if (record->type == XGPU_STREAM_MARK_OWNER && record->bytes >= sizeof(struct xgpu_stream_mark_owner) &&
		grow((void **)&marks.owners, &marks.owner_capacity, marks.owner_count, sizeof(*marks.owners)))
	{
		memcpy(&marks.owners[marks.owner_count++], record->data, sizeof(*marks.owners));
		*owner = marks.owner_count;
	}
}

static const char *mark_string(uint32_t number)
{
	return number && number < marks.string_capacity ? marks.strings[number] : NULL;
}

/* the frames: their records, what they present and its size (the
targets' sizes as they were made before it), their draws */
#define TARGETS_MOST 4096

static int frames_index(void)
{
	static uint32_t widths[TARGETS_MOST], heights[TARGETS_MOST];
	uint32_t index, frame = 0, first = 0, draws = 0, present = 0, all_draws = 0, drawn = 0, owner = 0, category = 0;
	struct frame next = { 0 };

	recording.frames = calloc(recording.frame_count ? recording.frame_count : 1, sizeof(*recording.frames));
	for (index = 0; index < recording.record_count; index++)
		all_draws += is_draw(recording.records[index].type);
	marks.draw_owners = calloc(all_draws ? all_draws : 1, sizeof(*marks.draw_owners));
	marks.draw_categories = calloc(all_draws ? all_draws : 1, 1);
	if (!recording.frames || !marks.draw_owners || !marks.draw_categories)
		return 0;
	for (index = 0; index < recording.record_count; index++)
	{
		const struct record *record = &recording.records[index];

		if (record->type == XGPU_STREAM_MARK_STRING || record->type == XGPU_STREAM_MARK_VIEW ||
			record->type == XGPU_STREAM_MARK_OWNER)
			mark_index(record, &next, &owner);
		else if (record->type == XGPU_STREAM_CATEGORY && record->bytes >= sizeof(struct xgpu_stream_value))
		{
			struct xgpu_stream_value value;

			memcpy(&value, record->data, sizeof(value));
			category = value.value < CATEGORY_NAMES ? value.value + 1 : 0;
		}
		else if (is_draw(record->type) && drawn < all_draws)
		{
			marks.draw_owners[drawn] = owner;
			marks.draw_categories[drawn++] = (uint8_t)category;
		}

		if (record->type == XGPU_STREAM_TARGET_CREATE && record->bytes >= sizeof(struct xgpu_stream_target_create))
		{
			struct xgpu_stream_target_create create;

			memcpy(&create, record->data, sizeof(create));
			if (create.target < TARGETS_MOST)
			{
				widths[create.target] = create.width;
				heights[create.target] = create.height;
			}
		}
		else if (record->type == XGPU_STREAM_PRESENT && record->bytes >= sizeof(struct xgpu_stream_value))
		{
			struct xgpu_stream_value value;

			memcpy(&value, record->data, sizeof(value));
			present = value.value;
		}
		draws += is_draw(record->type);
		if (record->type == XGPU_STREAM_FRAME_END)
		{
			struct frame *to = &recording.frames[frame++];

			*to = next;
			to->draw_first = drawn - draws;
			to->view_first = marks.view_count - next.view_count;
			next.view_count = 0;
			to->first = first;
			to->end = index + 1;
			to->present = present;
			to->width = present < TARGETS_MOST ? widths[present] : 0;
			to->height = present < TARGETS_MOST ? heights[present] : 0;
			to->draws = draws;
			first = index + 1;
			draws = 0;
			present = 0;
		}
	}
	return 1;
}

/* the blocks decompressed into the body, on threads of their own (each
block alone: its place in the body is the sizes before it) */
#define DECODE_THREADS 8

struct block_job
{
	const unsigned char *from;
	uint32_t stored, size;
	size_t at;
};

static struct
{
	struct block_job *jobs;
	uint32_t count;
	_Atomic uint32_t next;
	_Atomic int failed;
} decoding;

static void *blocks_decode_thread(void *unused)
{
	uint32_t index;

	(void)unused;
	while ((index = atomic_fetch_add(&decoding.next, 1)) < decoding.count)
	{
		const struct block_job *job = &decoding.jobs[index];

		if (job->stored == job->size)
			memcpy(recording.body + job->at, job->from, job->size);
		else if (host_render_replay_lz4_decode(recording.body + job->at, job->size, job->from, job->stored) != job->size)
			atomic_store(&decoding.failed, 1);
	}
	return NULL;
}

static int blocks_decode(const unsigned char *place, const unsigned char *map_end)
{
	pthread_t threads[DECODE_THREADS];
	uint32_t capacity = 0, index, started = 0;

	decoding.jobs = NULL;
	decoding.count = 0;
	while (place + sizeof(struct host_render_record_block) <= map_end)
	{
		struct host_render_record_block block;

		memcpy(&block, place, sizeof(block));
		if ((size_t)(map_end - place) - sizeof(block) < block.stored)
		{
			fprintf(stderr, "halo_replay: the recording is cut short (its last %zu bytes)\n", (size_t)(map_end - place));
			break;
		}
		if (!grow((void **)&decoding.jobs, &capacity, decoding.count, sizeof(*decoding.jobs)))
			return 0;
		decoding.jobs[decoding.count].from = place + sizeof(block);
		decoding.jobs[decoding.count].stored = block.stored;
		decoding.jobs[decoding.count].size = block.size;
		decoding.jobs[decoding.count].at = recording.body_size;
		decoding.count++;
		recording.body_size += block.size;
		place += sizeof(block) + block.stored;
	}
	atomic_store(&decoding.next, 0);
	atomic_store(&decoding.failed, 0);
	for (index = 0; index < DECODE_THREADS && index < decoding.count; index++)
		started += !pthread_create(&threads[started], NULL, blocks_decode_thread, NULL);
	/* (and this thread, which finishes them if none started) */
	blocks_decode_thread(NULL);
	for (index = 0; index < started; index++)
		pthread_join(threads[index], NULL);
	free(decoding.jobs);
	if (atomic_load(&decoding.failed))
	{
		fprintf(stderr, "halo_replay: a block does not decompress\n");
		return 0;
	}
	return 1;
}

static int recording_load(const char *path)
{
	const unsigned char *place, *end;
	uint32_t records = 0, chunks = 0, contents = 0, record_capacity, chunk_capacity, size;
	uint32_t pending_first = 0;

#ifdef _WIN32
	recording.map = host_render_replay_map(path, &recording.map_size);
	if (!recording.map || recording.map_size < sizeof(recording.header))
	{
		fprintf(stderr, "halo_replay: cannot read %s\n", path);
		return 0;
	}
#else
	{
		int descriptor = open(path, O_RDONLY);
		struct stat status;

		if (descriptor < 0 || fstat(descriptor, &status) || (size_t)status.st_size < sizeof(recording.header))
		{
			fprintf(stderr, "halo_replay: cannot read %s\n", path);
			if (descriptor >= 0)
				close(descriptor);
			return 0;
		}
		recording.map_size = (size_t)status.st_size;
		recording.map = mmap(NULL, recording.map_size, PROT_READ, MAP_PRIVATE, descriptor, 0);
		close(descriptor);
		if (recording.map == MAP_FAILED)
			return 0;
	}
#endif
	memcpy(&recording.header, recording.map, sizeof(recording.header));
	/* (a recording of 1: the stream's 21, the same records but the marks) */
	if (recording.header.magic != HOST_RENDER_RECORD_MAGIC || recording.header.version < 1 ||
		recording.header.version > HOST_RENDER_RECORD_VERSION || recording.header.header_size != sizeof(recording.header) ||
		recording.header.ring.version != XGPU_STREAM_VERSION - (HOST_RENDER_RECORD_VERSION - recording.header.version))
	{
		fprintf(stderr, "halo_replay: %s is not a recording of this version (%u, the stream's %u)\n", path,
			recording.header.version, recording.header.ring.version);
		return 0;
	}
	/* the blocks, decompressed */
	{
		const unsigned char *block_place = recording.map + sizeof(recording.header), *map_end = recording.map +
			recording.map_size;
		size_t total = 0;

		for (place = block_place; place + sizeof(struct host_render_record_block) <= map_end;)
		{
			struct host_render_record_block block;

			memcpy(&block, place, sizeof(block));
			if ((size_t)(map_end - place) - sizeof(block) < block.stored)
				break;
			total += block.size;
			place += sizeof(block) + block.stored;
		}
		recording.body = malloc(total ? total : 1);
		if (!recording.body || !blocks_decode(block_place, map_end))
			return 0;
	}
	/* (counted first, then indexed) */
	end = recording.body + recording.body_size;
	for (place = recording.body; place + sizeof(struct host_render_record_event) <= end;)
	{
		struct host_render_record_event event;

		memcpy(&event, place, sizeof(event));
		if ((size_t)(end - place) - sizeof(event) < event.size)
			break;
		records += event.type == HOST_RENDER_EVENT_RECORD;
		chunks += event.type == HOST_RENDER_EVENT_CHUNK;
		contents += event.type == HOST_RENDER_EVENT_CONTENT;
		place += sizeof(event) + event.size;
	}
	record_capacity = records ? records : 1;
	chunk_capacity = chunks ? chunks : 1;
	recording.records = calloc(record_capacity, sizeof(*recording.records));
	recording.chunks = calloc(chunk_capacity, sizeof(*recording.chunks));
	for (size = 16; size < contents * 2 + 2; size *= 2)
		;
	recording.content_mask = size - 1;
	recording.hashes = calloc(size, sizeof(*recording.hashes));
	recording.contents = calloc(size, sizeof(*recording.contents));
	if (!recording.records || !recording.chunks || !recording.hashes || !recording.contents)
		return 0;
	for (place = recording.body; place + sizeof(struct host_render_record_event) <= end;)
	{
		struct host_render_record_event event;
		const unsigned char *body = place + sizeof(event);

		memcpy(&event, place, sizeof(event));
		if ((size_t)(end - place) - sizeof(event) < event.size)
		{
			fprintf(stderr, "halo_replay: the recording is cut short (its last %zu bytes)\n", (size_t)(end - place));
			break;
		}
		place = body + event.size;
		if (event.type == HOST_RENDER_EVENT_CONTENT && event.size >= 8)
		{
			uint64_t hash;

			memcpy(&hash, body, 8);
			content_put(hash, body + 8);
			recording.content_bytes += event.size - 8;
		}
		else if (event.type == HOST_RENDER_EVENT_CHUNK && event.size >= sizeof(struct host_render_record_chunk))
		{
			struct host_render_record_chunk chunk;
			struct chunk *to = &recording.chunks[recording.chunk_count];

			memcpy(&chunk, body, sizeof(chunk));
			to->address = chunk.address;
			to->size = chunk.size;
			to->data = content_find((uint64_t)chunk.hash[0] | (uint64_t)chunk.hash[1] << 32);
			if (!to->data)
			{
				fprintf(stderr, "halo_replay: a chunk of %u bytes at %08x has no content\n", chunk.size, chunk.address);
				continue;
			}
			recording.chunk_count++;
		}
		else if (event.type == HOST_RENDER_EVENT_RECORD && event.size >= 8)
		{
			struct record *to = &recording.records[recording.record_count++];
			uint32_t header;

			memcpy(&to->position, body, 4);
			memcpy(&header, body + 4, 4);
			to->data = body + 4;
			to->bytes = event.size - 4;
			to->type = XGPU_STREAM_HEADER_TYPE(header);
			to->size = XGPU_STREAM_HEADER_SIZE(header);
			if (to->type == XGPU_STREAM_SKIP && !to->size)
				to->size = recording.header.ring.size - (to->position & (recording.header.ring.size - 1));
			to->chunk_first = pending_first;
			to->chunk_count = recording.chunk_count - pending_first;
			pending_first = recording.chunk_count;
			recording.frame_count += to->type == XGPU_STREAM_FRAME_END;
		}
	}
	return recording.record_count > 0 && frames_index();
}

/* ---------- the guest's memory */

static int memory_make(void)
{
	const struct host_render_record_ring *ring = &recording.header.ring;
	uint64_t pages;

	page_size = (size_t)sysconf(_SC_PAGESIZE);
	if (recording.header.page_size && recording.header.page_size != page_size)
		fprintf(stderr, "halo_replay: recorded with %u-byte pages, replayed with %zu\n", recording.header.page_size,
			page_size);
	pages = 0x100000000ull / page_size;
	pages_restored = calloc(pages, 1);
	page_generations = calloc(pages, sizeof(*page_generations));
	if (!pages_restored || !page_generations)
		return 0;
#ifdef HALO_GUEST_BASE
	{
		/* (4 GB-aligned, as host_memory_base.c places it) */
		uintptr_t reservation = (uintptr_t)mmap(NULL, 0x200000000ull, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE,
			-1, 0);

		if ((void *)reservation == MAP_FAILED)
			return 0;
		host_guest_base = (reservation + 0xffffffffull) & ~(uintptr_t)0xffffffffull;
		if (mmap((void *)host_guest_base, 0x100000000ull, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED |
			MAP_NORESERVE, -1, 0) == MAP_FAILED)
			return 0;
	}
#elif defined(_WIN32)
	{
		/* the low 4 GB, as the Windows host has the guest's: the memory the
		recording names claimed now, before the driver loads, and any other
		free granule the stream writes as it does (host_render_replay_win.c) */
		uint32_t index;

		for (index = 0; index < recording.chunk_count; index++)
		{
			if (!host_render_replay_low_claim(recording.chunks[index].address, recording.chunks[index].size))
				return 0;
		}
		if (!host_render_replay_low_claim(recording.header.ring_address, sizeof(struct xgpu_stream_ring)) ||
			!host_render_replay_low_claim(ring->buffer, ring->size) ||
			(ring->visibility && !host_render_replay_low_claim(ring->visibility, XGPU_STREAM_VISIBILITY_SLOTS * 2 * 4)) ||
			(ring->pipelines && !host_render_replay_low_claim(ring->pipelines, XGPU_STREAM_PIPELINES)))
			return 0;
		host_render_replay_low_watch();
	}
#else
	{
		/* the low 4 GB, as the host without a base has the guest's (from
		64 KB: the kernel keeps the lowest pages; nothing of the process may
		be there yet) */
		uintptr_t first = 0x10000;

		if (mmap((void *)first, 0x100000000ull - first, PROT_READ | PROT_WRITE,
			MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0) != (void *)first)
		{
			fprintf(stderr, "halo_replay: the low 4 GB are not free (%s)\n", strerror(errno));
			return 0;
		}
	}
#endif
	/* the ring's header, its bytes and the host's answers, where they were */
	pages_mark(ring->buffer, ring->size, 0);
	pages_mark(ring->visibility, XGPU_STREAM_VISIBILITY_SLOTS * 2 * 4, 0);
	pages_mark(ring->pipelines, XGPU_STREAM_PIPELINES, 0);
	return 1;
}

/* ---------- the frame inspected: its picture, ID buffer and draws */

struct draw_seen
{
	uint32_t type, primitive, count;
	uint32_t pipeline, color, depth;
	struct
	{
		uint8_t source;
		uint32_t resource, target, format, width, height;
	} textures[4];
};

static struct
{
	/* the frame wanted (UINT32_MAX none), and what of it */
	uint32_t frame;
	int pixels_wanted, ids_wanted;
	/* (the render thread) what it gave */
	unsigned char *pixels;
	uint32_t width, height;
	uint32_t *ids;
	uint32_t ids_width, ids_height;
	struct draw_seen *draws;
	uint32_t draw_count, draw_capacity;
	int ids_active;
	/* (the cost) its GPU time wanted, and being measured; the draws left
	out of it, [skip_from, skip_to) */
	int cost_wanted, cost_active;
	uint32_t skip_from, skip_to, skip_pass;
} inspect = { .frame = UINT32_MAX, .skip_pass = UINT32_MAX };

/* the CPU's time on a frame (the cost's "cpu", serve_cost): each record's,
by the render thread's clock about it (record_begin, record_played), the
records of each draw (those after the draw before it, to it) added to it,
and the driver's calls the backend made among them (platform->calls_watch:
each kind's time and count) */
#define CPU_KINDS_MOST 32

static struct
{
	/* (the service) the next play of inspect.frame measured, with the
	driver's calls watched; the chunks the frame's play in order found
	changed counted as written again (as they were then, so that the
	textures and vertices made again then are again) */
	int wanted, watched, forcing;
	/* (the service, before the play) room for the frame's draws */
	uint32_t draw_capacity;
	uint64_t *draw_ticks, *draw_own, *draw_driver, *draw_counts;
	/* (the render thread) measuring; the record being played (its type,
	its draw or UINT32_MAX, its start, the driver's total then) */
	int active, ended;
	uint32_t kinds, type, draw;
	uint64_t record_start, driver_start, frame_start, frame_end;
	/* the records since the last draw: their time, the driver's, its calls
	when they began */
	uint64_t span_ticks, span_driver, span_counts[CPU_KINDS_MOST + 1];
	/* the backend's counters (the last the total) */
	uint64_t ticks[CPU_KINDS_MOST + 1], counts[CPU_KINDS_MOST + 1];
	/* the frame's: each record type's time, the driver's and their count,
	all the records', those after the last draw */
	uint64_t type_ticks[XGPU_STREAM_RECORD_TYPES], type_driver[XGPU_STREAM_RECORD_TYPES];
	uint32_t type_count[XGPU_STREAM_RECORD_TYPES];
	uint64_t records_ticks, after_ticks, after_driver;
	/* the clock's own cost, in ticks (taken off each record's time and each
	call's) */
	uint64_t clock_ticks;
} cpu;

uint64_t host_render_replay_ticks(void)
{
#if defined(__x86_64__) || defined(_M_X64)
	return __builtin_ia32_rdtsc();
#elif defined(__aarch64__)
	uint64_t value;

	__asm__ volatile("mrs %0, cntvct_el0" : "=r"(value));
	return value;
#else
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000000000ull + (uint64_t)now.tv_nsec;
#endif
}


/* ---------- playing: the render thread's side */

struct frame_measure
{
	double interval_ms, cpu_ms, gpu_ms, compile_ms, shader_ms;
	uint32_t draws, compiles, shaders;
	uint32_t gpu_tag;
	int gpu_tagged;
};

static const struct host_render_replay_platform *platform;

static struct
{
	/* the records played: the next expected (its index), and the offset of
	the play's positions from the recording's (a multiple of the ring) */
	uint32_t index, offset;
	/* the frame being played (its number in the recording) and its draws
	so far; the draw being handed to the backend (its number in the frame) */
	uint32_t frame, frame_draws, draw;
	uint32_t loop, loops;
	uint32_t first_frame, last_frame;
	double last_end;
	struct frame_measure *frames;
	size_t gpu_tagged_count, gpu_cursor;
	const char *shots, *shot_frames;
	int window, unpaced, quiet, measuring;
	/* a hitch: an interval over this (and twice the median) */
	double hitch_ms;
	uint32_t mismatches;
	uint64_t restored_bytes;
	/* the backend's state the draws are handed with */
	uint32_t pipeline, color, depth;
	struct host_render_texture_stage stages[4];
	/* the backend's own table, and the replay's in front of it */
	const struct host_render_backend *inner;
	struct host_render_backend outer;
} play;

static double seconds_now(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (double)now.tv_sec + (double)now.tv_nsec * 1.0e-9;
}

static void replay_gpu_frame(uint32_t tag, uint64_t nanoseconds)
{
	size_t i;

	if (!play.frames || !tag)
		return;
	while (play.gpu_cursor < play.gpu_tagged_count && play.frames[play.gpu_cursor].gpu_tag < tag)
		play.gpu_cursor++;
	for (i = play.gpu_cursor; i < play.gpu_tagged_count; i++)
	{
		if (play.frames[i].gpu_tag == tag)
		{
			play.frames[i].gpu_ms = (double)nanoseconds * 1.0e-6;
			play.frames[i].gpu_tagged = 1;
			if (i == play.gpu_cursor)
				play.gpu_cursor++;
			return;
		}
		if (play.frames[i].gpu_tag > tag)
			return;
	}
}

/* (the render thread) a frame's end has been played */
static void frame_closed(void)
{
	struct host_render_replay_statistics statistics;
	double now = seconds_now();
	uint32_t frame = play.frame;

	memset(&statistics, 0, sizeof(statistics));
	if (platform->frame_statistics)
		platform->frame_statistics(&statistics);
	if (play.measuring && frame >= play.first_frame && frame <= play.last_frame && play.loop < play.loops)
	{
		struct frame_measure *measure = &play.frames[(size_t)play.loop * (play.last_frame - play.first_frame + 1) +
			(frame - play.first_frame)];

		measure->interval_ms = (now - play.last_end) * 1000.0;
		measure->cpu_ms = statistics.cpu_ms;
		if (!measure->gpu_tagged)
			measure->gpu_ms = statistics.gpu_ms;
		measure->compile_ms = statistics.compile_ms;
		measure->draws = statistics.draws;
		measure->compiles = statistics.compiles;
		measure->shader_ms = statistics.shader_ms;
		measure->shaders = statistics.shaders;
	}
	play.last_end = now;
	play.frame++;
	play.frame_draws = 0;
	if (play.window && play.frame == play.first_frame && platform->set_unpaced)
		platform->set_unpaced(play.unpaced);
}

/* (the render thread) the recording begins again */
static void loop_begin(void)
{
	char directory[1100];

	play.frame = 0;
	play.frame_draws = 0;
	host_render_record_set_frame(0);
	if (play.window && platform->set_unpaced)
		platform->set_unpaced(play.first_frame > 0 ? 1 : play.unpaced);
	if (play.shots)
	{
		if (play.loops > 1)
		{
			mkdir(play.shots, 0755);
			snprintf(directory, sizeof(directory), "%s/loop%u", play.shots, play.loop);
		}
		else
		{
			snprintf(directory, sizeof(directory), "%s", play.shots);
		}
		host_render_record_shots(directory, play.shot_frames);
	}
	play.last_end = seconds_now();
}

/* (the render thread, the frame's first record) */
static void cpu_begin(void)
{
	cpu.active = 1;
	cpu.ended = 0;
	cpu.kinds = platform->calls_watch && platform->call_kinds <= CPU_KINDS_MOST ? platform->call_kinds : 0;
	cpu.span_ticks = cpu.span_driver = 0;
	cpu.records_ticks = cpu.after_ticks = cpu.after_driver = 0;
	memset(cpu.ticks, 0, sizeof(cpu.ticks));
	memset(cpu.counts, 0, sizeof(cpu.counts));
	memset(cpu.span_counts, 0, sizeof(cpu.span_counts));
	memset(cpu.type_ticks, 0, sizeof(cpu.type_ticks));
	memset(cpu.type_driver, 0, sizeof(cpu.type_driver));
	memset(cpu.type_count, 0, sizeof(cpu.type_count));
	if (cpu.draw_capacity)
	{
		memset(cpu.draw_ticks, 0, cpu.draw_capacity * sizeof(*cpu.draw_ticks));
		memset(cpu.draw_own, 0, cpu.draw_capacity * sizeof(*cpu.draw_own));
		memset(cpu.draw_driver, 0, cpu.draw_capacity * sizeof(*cpu.draw_driver));
		memset(cpu.draw_counts, 0, (size_t)cpu.draw_capacity * (CPU_KINDS_MOST + 1) * sizeof(*cpu.draw_counts));
	}
	if (cpu.watched && cpu.kinds)
		platform->calls_watch(cpu.ticks, cpu.counts);
	cpu.frame_start = host_render_replay_ticks();
}

/* (the render thread, the last thing before a record is played) */
static void record_begin(uint32_t type)
{
	cpu.type = type < XGPU_STREAM_RECORD_TYPES ? type : XGPU_STREAM_SKIP;
	cpu.draw = is_draw(type) ? play.draw : UINT32_MAX;
	cpu.driver_start = cpu.ticks[cpu.kinds];
	cpu.record_start = host_render_replay_ticks();
}

/* (the render thread) the record played (host_render_record_set_played) */
static void record_played(void)
{
	uint64_t now, elapsed, driver;
	uint32_t kind;

	if (!cpu.active)
		return;
	now = host_render_replay_ticks();
	elapsed = now - cpu.record_start;
	elapsed = elapsed > cpu.clock_ticks ? elapsed - cpu.clock_ticks : 0;
	driver = cpu.ticks[cpu.kinds] - cpu.driver_start;
	cpu.type_ticks[cpu.type] += elapsed;
	cpu.type_driver[cpu.type] += driver;
	cpu.type_count[cpu.type]++;
	cpu.records_ticks += elapsed;
	cpu.span_ticks += elapsed;
	cpu.span_driver += driver;
	if (cpu.draw != UINT32_MAX)
	{
		if (cpu.draw < cpu.draw_capacity)
		{
			cpu.draw_ticks[cpu.draw] = cpu.span_ticks;
			cpu.draw_own[cpu.draw] = elapsed;
			cpu.draw_driver[cpu.draw] = cpu.span_driver;
			for (kind = 0; kind <= cpu.kinds; kind++)
				cpu.draw_counts[(size_t)cpu.draw * (CPU_KINDS_MOST + 1) + kind] = cpu.counts[kind] - cpu.span_counts[kind];
		}
		memcpy(cpu.span_counts, cpu.counts, sizeof(cpu.span_counts));
		cpu.span_ticks = cpu.span_driver = 0;
	}
	if (cpu.type == XGPU_STREAM_FRAME_END)
	{
		cpu.after_ticks = cpu.span_ticks;
		cpu.after_driver = cpu.span_driver;
		cpu.frame_end = now;
		if (cpu.watched && cpu.kinds)
			platform->calls_watch(NULL, NULL);
		cpu.active = 0;
		cpu.ended = 1;
	}
}

/* the frame is played again where it is (the cost's plays: frame_again) */
static int play_again_here;

/* (the render thread) the memory a record reads put back */
static void chunks_restore(const struct record *record)
{
	uint32_t c;

	for (c = 0; c < record->chunk_count; c++)
	{
		struct chunk *chunk = &recording.chunks[record->chunk_first + c];
		void *to = host_pointer(chunk->address);

		int changed = memcmp(to, chunk->data, chunk->size) != 0;

		/* (in order: what the CPU's cost plays of the frame count as
		written again) */
		if (!play_again_here)
			chunk->changed = (uint8_t)changed;
		if (changed)
		{
			memcpy(to, chunk->data, chunk->size);
			pages_mark(chunk->address, chunk->size, 1);
			play.restored_bytes += chunk->size;
		}
		else
		{
			pages_mark(chunk->address, chunk->size, cpu.forcing && chunk->changed);
		}
	}
}

/* (the render thread) before each record is played: the memory it reads
put back */
static void restore_memory(uint32_t position, uint32_t type, const unsigned char *bytes)
{
	const struct record *record;

	(void)bytes;
	if (play.index >= recording.record_count ||
		(uint32_t)(recording.records[play.index].position + play.offset) != position)
	{
		/* (the tool's own skips, to a play's start) */
		if (type != XGPU_STREAM_SKIP && play.mismatches++ < 8)
			fprintf(stderr, "halo_replay: a record played at %u is not the recording's %u\n", position,
				play.index < recording.record_count ? recording.records[play.index].position + play.offset : 0);
		return;
	}
	if (play.index == 0)
		loop_begin();
	record = &recording.records[play.index++];
	/* (a record the play left out, on its way to a frame: a SKIP where it
	was, play_to) */
	if (type == XGPU_STREAM_SKIP && record->type != XGPU_STREAM_SKIP)
	{
		chunks_restore(record);
		if (is_draw(record->type))
			play.frame_draws++;
		return;
	}
	chunks_restore(record);
	/* (the frame inspected begins) */
	if (play.frame == inspect.frame && play.frame < recording.frame_count &&
		play.index - 1 == recording.frames[play.frame].first)
	{
		inspect.draw_count = 0;
		inspect.ids_active = inspect.ids_wanted && platform->ids_begin &&
			platform->ids_begin(recording.frames[play.frame].present, HOST_RENDER_REPLAY_ID_DEPTH);
		inspect.cost_active = inspect.cost_wanted && platform->cost_begin && platform->cost_begin();
		if (cpu.wanted)
			cpu_begin();
	}
	if (is_draw(type))
		play.draw = play.frame_draws++;
}

static void restore(uint32_t position, uint32_t type, const unsigned char *bytes)
{
	restore_memory(position, type, bytes);
	/* (the CPU's measure of the record begins once its memory is back) */
	if (cpu.active)
		record_begin(type);
}

/* ---------- the replay's table, in front of the backend's */

static void outer_set_targets(void *context, const struct xgpu_stream_set_targets *record)
{
	play.color = record->color;
	play.depth = record->depth;
	play.inner->set_targets(context, record);
}

static void outer_set_textures(void *context, const struct host_render_texture_stage stages[4])
{
	memcpy(play.stages, stages, sizeof(play.stages));
	play.inner->set_textures(context, stages);
}

static int outer_pipeline(void *context, uint32_t id, const struct xgpu_stream_pipeline_define *definition)
{
	play.pipeline = id;
	return play.inner->pipeline(context, id, definition);
}

/* (a draw of the frame inspected) what it was handed with */
static void draw_seen(uint32_t type, uint32_t primitive, uint32_t count)
{
	struct draw_seen *seen;
	int stage;

	/* (nor while the CPU's time is measured: the replay's own) */
	if (play.frame != inspect.frame || cpu.active)
		return;
	if (inspect.ids_active)
		platform->ids_draw(play.draw);
	if (inspect.cost_active)
		platform->cost_draw(play.draw);
	/* (numbered as the records are: a draw the decoder did not hand on
	leaves its number empty) */
	if (play.draw >= inspect.draw_capacity)
	{
		uint32_t capacity = inspect.draw_capacity ? inspect.draw_capacity * 2 : 1024;
		struct draw_seen *grown;

		while (capacity <= play.draw)
			capacity *= 2;
		grown = realloc(inspect.draws, capacity * sizeof(*grown));
		if (!grown)
			return;
		memset(grown + inspect.draw_capacity, 0, (capacity - inspect.draw_capacity) * sizeof(*grown));
		inspect.draws = grown;
		inspect.draw_capacity = capacity;
	}
	if (play.draw + 1 > inspect.draw_count)
		inspect.draw_count = play.draw + 1;
	seen = &inspect.draws[play.draw];
	seen->type = type;
	seen->primitive = primitive;
	seen->count = count;
	seen->pipeline = play.pipeline;
	seen->color = play.color;
	seen->depth = play.depth;
	for (stage = 0; stage < 4; stage++)
	{
		const struct xgpu_stream_texture_stage *from = &play.stages[stage].stage;

		seen->textures[stage].source = from->source;
		seen->textures[stage].resource = from->resource;
		seen->textures[stage].target = from->target;
		seen->textures[stage].format = from->resource_format;
		seen->textures[stage].width = from->width;
		seen->textures[stage].height = from->height;
	}
}

/* (the draw handed on) */
static void draw_done(void)
{
	if (inspect.ids_active && play.frame == inspect.frame)
		platform->ids_draw(UINT32_MAX);
	if (inspect.cost_active && play.frame == inspect.frame)
		platform->cost_draw(UINT32_MAX);
}

/* (the cost) the draw is one left out: not handed on. skip_draw_pass:
each draw's pass, the frame's whole play's (inspect.skip_pass's draws are
left out) */
static const uint32_t *skip_draw_pass;
static uint32_t skip_draw_count;

static int draw_skipped(void)
{
	return play.frame == inspect.frame && ((play.draw >= inspect.skip_from && play.draw < inspect.skip_to) ||
		(inspect.skip_pass != UINT32_MAX && play.draw < skip_draw_count && skip_draw_pass[play.draw] == inspect.skip_pass));
}

static void outer_draw(void *context, const struct xgpu_stream_draw *record)
{
	draw_seen(XGPU_STREAM_DRAW, record->primitive, record->count);
	if (!draw_skipped())
		play.inner->draw(context, record);
	draw_done();
}

static void outer_draw_indices(void *context, const struct xgpu_stream_draw_indices *record)
{
	draw_seen(XGPU_STREAM_DRAW_INDICES, record->primitive, record->count);
	if (!draw_skipped())
		play.inner->draw_indices(context, record);
	draw_done();
}

static void outer_draw_indexed(void *context, const struct xgpu_stream_draw_indexed *record)
{
	draw_seen(XGPU_STREAM_DRAW_INDEXED, record->primitive, record->count);
	if (!draw_skipped())
		play.inner->draw_indexed(context, record);
	draw_done();
}

static void outer_draw_immediate(void *context, const struct xgpu_stream_draw_immediate *record,
	const float (*attributes)[4])
{
	draw_seen(XGPU_STREAM_DRAW_IMMEDIATE, record->primitive, record->index_count ? record->index_count : record->count);
	if (!draw_skipped())
		play.inner->draw_immediate(context, record, attributes);
	draw_done();
}

/* the pictures of the frames played on the way to one asked for (the
RECENT before it), kept so that a step back is not the recording played
again from its start; recent_from: the first of them wanted */
#define RECENT 16

static struct
{
	uint32_t frame;
	unsigned char *pixels;
	uint32_t width, height;
} recent[RECENT];
static uint32_t recent_from = UINT32_MAX;
/* (not while the timeline's thumbnails are taken) */
static int recent_keep = 1;

/* (rt_frames' "halves") the half floats of the frame inspected, read at
its present where wanted */
static struct
{
	int wanted;
	uint16_t *values;
	uint32_t width, height;
} halves_read;

static void outer_present(void *context, uint32_t back_buffer)
{
	if (play.frame >= recent_from && play.frame < inspect.frame && inspect.frame != UINT32_MAX && platform->read_target)
	{
		uint32_t slot = play.frame % RECENT;

		free(recent[slot].pixels);
		recent[slot].frame = play.frame;
		recent[slot].pixels = platform->read_target(back_buffer, &recent[slot].width, &recent[slot].height);
	}
	if (play.frame == inspect.frame)
	{
		if (inspect.pixels_wanted && platform->read_target && !inspect.pixels)
			inspect.pixels = platform->read_target(back_buffer, &inspect.width, &inspect.height);
		if (halves_read.wanted && platform->read_halves && !halves_read.values)
			halves_read.values = platform->read_halves(back_buffer, &halves_read.width, &halves_read.height);
		if (inspect.ids_active)
		{
			inspect.ids = platform->ids_read(back_buffer, &inspect.ids_width, &inspect.ids_height);
			platform->ids_end();
			inspect.ids_active = 0;
		}
	}
	play.inner->present(context, back_buffer);
}

static void outer_frame_end(void *context)
{
	if (play.measuring && play.frames && play.frame >= play.first_frame && play.frame <= play.last_frame &&
		play.loop < play.loops)
	{
		size_t slot = (size_t)play.loop * (play.last_frame - play.first_frame + 1) + (play.frame - play.first_frame);

		play.frames[slot].gpu_tag = host_render_stream_frame_playing();
		if (slot + 1 > play.gpu_tagged_count)
			play.gpu_tagged_count = slot + 1;
	}
	play.inner->frame_end(context);
	/* (a frame inspected that presented nothing) */
	if (inspect.ids_active && play.frame == inspect.frame)
	{
		platform->ids_end();
		inspect.ids_active = 0;
	}
	frame_closed();
}

/* ---------- the light-list unit (HALO_LT_UNIT=<lt_lights_unit.so>)

The game's light list built again from its recorded inputs (xgpu_stream.h's
LT_INPUTS, sent before each LT_LIGHTS while the game recorded) by the
unit's code: port/linux/game/lt_lights_build.c built alone (ninja
linux_lt_unit, or tools/rt2_bench.py run --unit), so a change to how the
list is built is tried on a recording without recording again. Each rebuilt
list goes to the backend in place of the recorded one (platform's
lt_lights_take) and is compared with it: unchanged code gives the recorded
list byte for byte (info's "lt_unit"). A list whose inputs did not come
just before it (an older recording) plays as recorded. */

typedef int (*lt_unit_build_function)(const void *record, unsigned int bytes, const struct xgpu_stream_lt_light *recorded,
	int recorded_count, struct xgpu_stream_lt_light *out, int maximum);

static struct
{
	int tried;
	SDL_SharedObject *object;
	lt_unit_build_function build;
	char path[1024];
	/* each window's last inputs: their bytes, the game's list count they
	were sent with */
	unsigned char *inputs[4];
	uint32_t bytes[4], capacity[4], frame[4];
	int have[4];
	/* the list rebuilt (lights_room of room: it grows) */
	struct xgpu_stream_lt_light *lights;
	uint32_t lights_room;
	/* lists rebuilt, of them the same as recorded, the others, the first
	other's list count; lists played as recorded (no inputs) */
	uint32_t rebuilt, same, differ, first_differ, as_recorded;
} unit;

/* (loaded again when the setting names another: rt_set, rt_reload) */
static void unit_load(void)
{
	const char *path = getenv("HALO_LT_UNIT");

	if (!path)
		path = "";
	if (unit.tried && !strcmp(path, unit.path))
		return;
	unit.tried = 1;
	if (unit.object)
		SDL_UnloadObject(unit.object);
	unit.object = NULL;
	unit.build = NULL;
	unit.rebuilt = unit.same = unit.differ = unit.first_differ = unit.as_recorded = 0;
	snprintf(unit.path, sizeof(unit.path), "%s", path);
	if (!*path || !platform->lt_lights_take)
		return;
	unit.object = SDL_LoadObject(path);
	if (unit.object)
		unit.build = (lt_unit_build_function)(void (*)(void))SDL_LoadFunction(unit.object, "lt_lights_unit_build");
	if (!unit.build)
		fprintf(stderr, "halo_replay: the light-list unit %s could not be loaded (%s)\n", path, SDL_GetError());
	else
		fprintf(stderr, "halo_replay: the light list built again by %s\n", path);
}

/* the kept inputs forgotten (a play from the recording's start: none of
the play before may reach its first lists) */
static void unit_forget(void)
{
	memset(unit.have, 0, sizeof(unit.have));
}

static void outer_lt_inputs(void *context, const struct xgpu_stream_lt_inputs *record)
{
	int window = record->window;

	if (play.inner->lt_inputs)
		play.inner->lt_inputs(context, record);
	unit_load();
	if (!unit.build || window < 0 || window > 3)
		return;
	if (unit.capacity[window] < record->bytes)
	{
		unsigned char *grown = realloc(unit.inputs[window], record->bytes);

		if (!grown)
			return;
		unit.inputs[window] = grown;
		unit.capacity[window] = record->bytes;
	}
	memcpy(unit.inputs[window], host_pointer(record->inputs), record->bytes);
	unit.bytes[window] = record->bytes;
	unit.frame[window] = record->frame;
	unit.have[window] = 1;
}

static void outer_lt_lights(void *context, const struct xgpu_stream_lt_lights *record)
{
	int window = record->window, count;
	const struct xgpu_stream_lt_light *recorded = record->count ? host_pointer(record->lights) : NULL;

	unit_load();
	if (!unit.build || window < 0 || window > 3 || !unit.have[window] || unit.frame[window] != record->frame)
	{
		if (unit.build && window >= 0)
			unit.as_recorded++;
		play.inner->lt_lights(context, record);
		return;
	}
	unit.have[window] = 0;
	/* (room for every record the inputs and the recorded list can make: each
	of the inputs' lights and lamps, its header's sky lights among them, is
	more than 16 bytes) */
	{
		uint32_t room = record->count + unit.bytes[window] / 16u + 128u;

		if (room > unit.lights_room)
		{
			struct xgpu_stream_lt_light *grown = realloc(unit.lights, (size_t)room * sizeof(*grown));

			if (!grown)
			{
				unit.as_recorded++;
				play.inner->lt_lights(context, record);
				return;
			}
			unit.lights = grown;
			unit.lights_room = room;
		}
	}
	count = unit.build(unit.inputs[window], unit.bytes[window], recorded, (int)record->count, unit.lights,
		(int)unit.lights_room);
	if (count < 0)
	{
		unit.as_recorded++;
		play.inner->lt_lights(context, record);
		return;
	}
	unit.rebuilt++;
	if ((uint32_t)count == record->count && (!count || !memcmp(unit.lights, recorded, (size_t)count * sizeof(*recorded))))
		unit.same++;
	else if (!unit.differ++)
		unit.first_differ = record->frame;
	platform->lt_lights_take(unit.lights, (uint32_t)count, window, record->frame);
}

static void outer_install(void)
{
	play.inner = host_render_stream_backend();
	play.outer = *play.inner;
	if (play.inner->set_targets)
		play.outer.set_targets = outer_set_targets;
	if (play.inner->set_textures)
		play.outer.set_textures = outer_set_textures;
	if (play.inner->pipeline)
		play.outer.pipeline = outer_pipeline;
	if (play.inner->draw)
		play.outer.draw = outer_draw;
	if (play.inner->draw_indices)
		play.outer.draw_indices = outer_draw_indices;
	if (play.inner->draw_indexed)
		play.outer.draw_indexed = outer_draw_indexed;
	if (play.inner->draw_immediate)
		play.outer.draw_immediate = outer_draw_immediate;
	if (play.inner->present)
		play.outer.present = outer_present;
	if (play.inner->frame_end)
		play.outer.frame_end = outer_frame_end;
	if (play.inner->lt_lights)
		play.outer.lt_lights = outer_lt_lights;
	play.outer.lt_inputs = outer_lt_inputs;
	host_render_stream_set_backend(&play.outer);
}

/* ---------- playing: the guest's side */

static struct xgpu_stream_ring *ring;
/* the end of the records written so far (all of them may be played), and
the next record to write */
static uint32_t written;
static uint32_t next_record;

static void submit(uint32_t position, uint32_t flags)
{
	__atomic_store_n(&ring->committed, position, __ATOMIC_RELEASE);
	host_render_stream_submit(flags);
}

/* waits until the ring's bytes [position, position + size) are free (what
is written so far submitted: a wait for room that only records written and
not yet submitted would free never ends) */
static void room(uint32_t position, uint32_t size)
{
	while (position + size - __atomic_load_n(&ring->released, __ATOMIC_ACQUIRE) > ring->size)
	{
		submit(written, 0);
		host_render_stream_wait(position + size - ring->size);
	}
}

static void skip_write(uint32_t position, uint32_t size)
{
	uint32_t header = XGPU_STREAM_HEADER(XGPU_STREAM_SKIP, size);

	room(position, size ? size : ring->size - (position & (ring->size - 1)));
	memcpy((unsigned char *)host_pointer(ring->buffer) + (position & (ring->size - 1)), &header, 4);
	written = position + (size ? size : ring->size - (position & (ring->size - 1)));
}

static int synchronous(uint32_t type)
{
	return type == XGPU_STREAM_INITIALIZE || type == XGPU_STREAM_READ_TARGET || type == XGPU_STREAM_VR_SUPPORTED ||
		type == XGPU_STREAM_VR_INITIALIZE || type == XGPU_STREAM_GPUS;
}

/* everything written played (the render thread is waiting for more) */
static void sync_all(void)
{
	submit(written, XGPU_STREAM_SUBMIT_SYNC);
}

/* what a play on its way to a frame leaves out of the frames well before
it (play_to's skip): the GPU's work of their draws, clears, anti-aliasing,
tone map, Panini pass and present, whose pictures nothing reads (the frames played whole before the one asked
for, SEEK_WHOLE_FRAMES, draw what it shows, the way the game had); the
state and the memory every record gives are kept (an immediate draw's
attributes: its vertices left out) */
#define SEEK_WHOLE_FRAMES 8

static int left_out(uint32_t type)
{
	return type == XGPU_STREAM_DRAW || type == XGPU_STREAM_DRAW_INDICES || type == XGPU_STREAM_DRAW_INDEXED ||
		type == XGPU_STREAM_CLEAR || type == XGPU_STREAM_CLEAR_TARGET || type == XGPU_STREAM_ANTI_ALIAS ||
		type == XGPU_STREAM_TONE_MAP || type == XGPU_STREAM_PANINI || type == XGPU_STREAM_PRESENT;
}

/* The hold (serve_hold): a frame played again where it is, after itself,
as though the world stood still and time went on. Each record of its
play is written to the ring as the recording has it, then changed here:
- the reprojection is the identity: MOTION's RESOLVE reprojects a pixel to
  where it is (the camera has not moved), the pre-pass's previous camera
  and corners are its own, and the previous frame's constants (CONSTANTS
  past XGPU_STREAM_PREVIOUS_CONSTANTS) are left out (a SKIP in their
  place), so that the backend's copy of the current ones stands for them
  (xgpu_vulkan_stream.c's stream_set_constants);
- the frame's number advances: the pre-pass's history[1], which every
  ray-traced pass turns its noise by (the occlusion's rays, the lights'
  shadows, the bounce's pixel a tile), is the recorded one plus the play's;
- with reset, the first play's histories begin again (the pre-pass's
  history[0] 0, MOTION's motion[3] 0, the temporal technique's reset 1);
- time goes on: FRAME_END's frames' clock and input time (lt2's clock,
  xgpu_vulkan_lt2.c's lt2_seconds) a sixtieth of a second later each play.
The jitter stays the frame's (it is in its projection). */
static struct
{
	int active, reset, pt_mean;
	/* the play (0 the frame as recorded, played exactly) */
	uint32_t play;
} hold;

static void hold_patch(unsigned char *bytes, const struct record *record)
{
	if (record->type == XGPU_STREAM_CONSTANTS && record->bytes >= sizeof(struct xgpu_stream_constants))
	{
		const struct xgpu_stream_constants *constants = (const void *)bytes;

		if (constants->first >= XGPU_STREAM_PREVIOUS_CONSTANTS)
		{
			uint32_t header = XGPU_STREAM_HEADER(XGPU_STREAM_SKIP, record->size);

			memcpy(bytes, &header, 4);
		}
	}
	else if (record->type == XGPU_STREAM_MOTION && record->bytes >= sizeof(struct xgpu_stream_motion))
	{
		struct xgpu_stream_motion *motion = (void *)bytes;

		if (motion->phase == XGPU_MOTION_RESOLVE)
		{
			int row, column;

			for (row = 0; row < 4; row++)
				for (column = 0; column < 4; column++)
					motion->pass.reproject[row][column] = row == column ? 1.0f : 0.0f;
			motion->pass.motion[3] = hold.pt_mean || (hold.reset && hold.play == 1) ? 0.0f : 1.0f;
		}
		else if (motion->phase == XGPU_MOTION_UPSCALE)
		{
			struct xgpu_temporal_pass *temporal = (void *)&motion->pass;

			temporal->reset = hold.pt_mean || (hold.reset && hold.play == 1);
		}
	}
	else if (record->type == XGPU_STREAM_FRAME_END && record->bytes >= offsetof(struct xgpu_stream_frame_end, clock_low))
	{
		struct xgpu_stream_frame_end *end = (void *)bytes;
		uint64_t input = (uint64_t)end->input_high << 32 | end->input_low;

		if (input)
		{
			input += (uint64_t)hold.play * (1000000000u / 60u);
			end->input_low = (uint32_t)input;
			end->input_high = (uint32_t)(input >> 32);
		}
		if (record->bytes >= sizeof(struct xgpu_stream_frame_end))
		{
			uint64_t clock = (uint64_t)end->clock_high << 32 | end->clock_low;

			if (clock)
			{
				clock += (uint64_t)hold.play * (1000000u / 60u);
				end->clock_low = (uint32_t)clock;
				end->clock_high = (uint32_t)(clock >> 32);
			}
		}
	}
	else if (record->type == XGPU_STREAM_WORLD_AO_PREPASS && record->bytes >= sizeof(struct xgpu_stream_world_ao_prepass))
	{
		struct xgpu_stream_world_ao_prepass *prepass = (void *)bytes;

		if (prepass->phase == XGPU_WORLD_AO_PREPASS_BEGIN || prepass->phase == XGPU_WORLD_AO_PREPASS_END)
		{
			struct xgpu_world_ao_pass *pass = &prepass->pass;

			memcpy(pass->previous, pass->camera, sizeof(pass->previous));
			memcpy(pass->previous_corners, pass->corners, sizeof(pass->previous_corners));
			pass->history[1] = fmodf(pass->history[1] + (float)hold.play, 65536.0f);
			if (hold.reset && hold.play == 1)
				pass->history[0] = 0.0f;
		}
	}
}

/* the records written to (not including) last; those before skip that
draw or clear left out (a SKIP in their place, which restore knows) */
/* within a map's preparation (its PREPARE to its PREPARED): its draws and
clears are its pipelines' requests, never skipped, so that a play that
skips its way to a frame has the map's pipelines made as the game had them
(a skipped preparation left every pipeline to its first frame drawn whole,
each said as one the preparation missed) */
static int play_preparing;

static void play_to_skipping(uint32_t last, uint32_t skip)
{
	uint32_t mask = ring->size - 1;

	for (; next_record < last; next_record++)
	{
		const struct record *record = &recording.records[next_record];
		uint32_t at = record->position + play.offset;

		if (record->type == XGPU_STREAM_PREPARE)
			play_preparing = 1;
		else if (record->type == XGPU_STREAM_PREPARED)
			play_preparing = 0;
		if (next_record < skip && !play_preparing && left_out(record->type))
		{
			skip_write(at, record->size);
			continue;
		}
		room(at, record->size);
		memcpy((unsigned char *)host_pointer(ring->buffer) + (at & mask), record->data, record->bytes);
		if (hold.active)
			hold_patch((unsigned char *)host_pointer(ring->buffer) + (at & mask), record);
		if (next_record < skip && !play_preparing && record->type == XGPU_STREAM_DRAW_IMMEDIATE &&
			record->bytes >= sizeof(struct xgpu_stream_draw_immediate))
		{
			struct xgpu_stream_draw_immediate *draw = (void *)((unsigned char *)host_pointer(ring->buffer) + (at & mask));

			draw->count = 0;
			draw->index_count = 0;
		}
		written = at + record->size;
		if (record->type == XGPU_STREAM_FRAME_END)
		{
			ring->frames_submitted++;
			submit(written, XGPU_STREAM_SUBMIT_FRAME);
		}
		else if (synchronous(record->type))
		{
			submit(written, XGPU_STREAM_SUBMIT_SYNC);
		}
	}
}

static void play_to(uint32_t last)
{
	play_to_skipping(last, 0);
}

/* skips written to start (ahead of what is written, within a ring of
it): to the ring's end, then in records no larger than a record may be */
static void skips_to(uint32_t start)
{
	uint32_t mask = ring->size - 1;

	while (written != start)
	{
		uint32_t offset = written & mask, gap = start - written;

		if (offset + gap > ring->size)
			skip_write(written, 0);
		else
			skip_write(written, gap > XGPU_STREAM_RECORD_MAXIMUM ? (XGPU_STREAM_RECORD_MAXIMUM & ~15u) : gap);
	}
}

static uint32_t held_scene_frame = UINT32_MAX;

/* the recording played again from its start: what was written played,
then skips to a position of the ring's where its first record was */
static void play_again(void)
{
	uint32_t mask = ring->size - 1, start;

	sync_all();
	/* (the next start: the first record's offset in the ring, past what
	was written) */
	start = recording.records[0].position + play.offset;
	start += ((written - start) + mask) & ~mask;
	skips_to(start);
	sync_all();
	play.offset = start - recording.records[0].position;
	play.index = 0;
	next_record = 0;
	play_preparing = 0;
	held_scene_frame = UINT32_MAX;
	/* (the backend's temporal passes begun again, as at the stream's start:
	their histories are the frames played since, as the game's were; the
	light-list unit's inputs with them) */
	unit_forget();
	if (platform->shaders_reload)
		platform->shaders_reload(NULL);
}

/* the frame just played (frame n: the records played to its end) to be
played again where it is: skips to the ring's next position where its
first record was, so that its records play there as they did, after
themselves. The stream's state is the frame's end's, not its start's: what
it draws from targets an earlier frame drew is this frame's (the cost's
plays; a frame played after them is played from the start again) */
static void frame_again(uint32_t n)
{
	uint32_t mask = ring->size - 1, first = recording.frames[n].first, start;

	sync_all();
	start = recording.records[first].position + play.offset;
	start += ((written - start) + mask) & ~mask;
	skips_to(start);
	sync_all();
	play.offset = start - recording.records[first].position;
	play.index = first;
	next_record = first;
	play.frame = n;
	play.frame_draws = 0;
}

/* the records of the frames measured, played play.loops times (done once
they have been) */
static _Atomic int played_all;

static void *play_loops(void *unused)
{
	uint32_t last = recording.frames[play.last_frame].end, loop;

	(void)unused;
	for (loop = 0; loop < play.loops; loop++)
	{
		if (loop)
			play_again();
		play.loop = loop;
		play_to(last);
		sync_all();
	}
	atomic_store(&played_all, 1);
	return NULL;
}

/* ---------- the report */

static int double_compare(const void *a, const void *b)
{
	double x = *(const double *)a, y = *(const double *)b;

	return x < y ? -1 : x > y;
}

static void report(uint32_t loop, double seconds)
{
	uint32_t count = play.last_frame - play.first_frame + 1, index, hitches = 0, compiles = 0, shaders = 0;
	double shader_ms = 0;
	struct frame_measure *frames = &play.frames[(size_t)loop * count];
	double *sorted = malloc(sizeof(double) * count), median, threshold, cpu = 0, gpu = 0, compile_ms = 0, sum = 0;
	char hitch_list[512] = "";
	size_t used = 0;

	if (!sorted)
		return;
	for (index = 0; index < count; index++)
		sorted[index] = frames[index].interval_ms;
	qsort(sorted, count, sizeof(double), double_compare);
	median = sorted[count / 2];
	threshold = median * 2.0 > play.hitch_ms ? median * 2.0 : play.hitch_ms;
	for (index = 0; index < count; index++)
	{
		const struct frame_measure *frame = &frames[index];
		/* (a shot's frame waits for its picture's PNG: not counted) */
		int shot = play.shots && host_render_record_shot_wanted(play.first_frame + index);
		int hitch = !shot && frame->interval_ms > threshold;

		if (!play.quiet)
			printf("frame %6u  %7.2f ms  cpu %6.2f  gpu %6.2f  draws %5u  pipelines %3u (%6.1f ms)  shaders %3u (%6.1f ms)%s\n",
				play.first_frame + index, frame->interval_ms, frame->cpu_ms, frame->gpu_ms, frame->draws, frame->compiles,
				frame->compile_ms, frame->shaders, frame->shader_ms, hitch ? "  HITCH" : shot ? "  (shot)" : "");
		if (hitch)
		{
			hitches++;
			if (used < sizeof(hitch_list) - 48)
				used += (size_t)snprintf(hitch_list + used, sizeof(hitch_list) - used, frame->shaders || frame->compiles ?
					" %u (%.1f ms; compiling %.1f)" : " %u (%.1f ms)", play.first_frame + index, frame->interval_ms,
					frame->shader_ms + frame->compile_ms);
		}
		cpu += frame->cpu_ms;
		gpu += frame->gpu_ms;
		compiles += frame->compiles;
		compile_ms += frame->compile_ms;
		shaders += frame->shaders;
		shader_ms += frame->shader_ms;
		sum += frame->interval_ms;
	}
	printf("loop %u: frames %u-%u (%u) in %.2f s (%.1f fps; the whole replay %.2f s): interval mean %.2f ms, median %.2f, "
		"p95 %.2f, p99 %.2f, max %.2f; render CPU %.2f ms a frame, GPU %.2f; pipelines made %u (%.1f ms), shaders "
		"compiled %u (%.1f ms); hitches %u (over %.2f ms)%s\n",
		loop, play.first_frame, play.last_frame, count, sum / 1000.0, count * 1000.0 / sum, seconds, sum / count, median,
		sorted[(size_t)(count * 0.95)], sorted[(size_t)(count * 0.99)], sorted[count - 1], cpu / count, gpu / count,
		compiles, compile_ms, shaders, shader_ms, hitches, threshold, hitches ? ":" : "");
	if (hitches)
		printf("  hitches:%s%s\n", hitch_list, used >= sizeof(hitch_list) - 48 ? " ..." : "");
	if (platform->report)
		platform->report();
	free(sorted);
}

/* ---------- pictures */

/* ---------- deflate ("compress": the service's replies made smaller)

zlib's format, compressed by a matcher of its own (greedy, a hash of 3
bytes, the last position of each, 32 KB back) into one block of the fixed
Huffman codes: fast and plain, and the ID buffers, runs of a draw's number,
shrink a hundredfold. */

struct bits
{
	unsigned char *data;
	size_t used, capacity;
	uint32_t value;
	int count;
};

static int bits_put(struct bits *bits, uint32_t value, int count)
{
	bits->value |= value << bits->count;
	bits->count += count;
	while (bits->count >= 8)
	{
		if (bits->used == bits->capacity)
		{
			size_t capacity = bits->capacity * 2 + 4096;
			unsigned char *grown = realloc(bits->data, capacity);

			if (!grown)
				return 0;
			bits->data = grown;
			bits->capacity = capacity;
		}
		bits->data[bits->used++] = (unsigned char)bits->value;
		bits->value >>= 8;
		bits->count -= 8;
	}
	return 1;
}

/* a Huffman code (written from its first bit) */
static int bits_code(struct bits *bits, uint32_t code, int length)
{
	uint32_t reversed = 0;
	int bit;

	for (bit = 0; bit < length; bit++)
		reversed |= ((code >> bit) & 1) << (length - 1 - bit);
	return bits_put(bits, reversed, length);
}

static int literal_put(struct bits *bits, uint32_t symbol)
{
	if (symbol < 144)
		return bits_code(bits, 0x30 + symbol, 8);
	if (symbol < 256)
		return bits_code(bits, 0x190 + symbol - 144, 9);
	if (symbol < 280)
		return bits_code(bits, symbol - 256, 7);
	return bits_code(bits, 0xc0 + symbol - 280, 8);
}

static const uint16_t length_bases[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67,
	83, 99, 115, 131, 163, 195, 227, 258 };
static const uint8_t length_extra[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5,
	5, 5, 0 };
static const uint16_t distance_bases[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513,
	769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
static const uint8_t distance_extra[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11,
	11, 12, 12, 13, 13 };

static int match_put(struct bits *bits, uint32_t length, uint32_t distance)
{
	int code = 28, distance_code = 29;

	while (length_bases[code] > length)
		code--;
	while (distance_bases[distance_code] > distance)
		distance_code--;
	return literal_put(bits, 257 + (uint32_t)code) &&
		bits_put(bits, length - length_bases[code], length_extra[code]) &&
		bits_code(bits, (uint32_t)distance_code, 5) &&
		bits_put(bits, distance - distance_bases[distance_code], distance_extra[distance_code]);
}

#define DEFLATE_HASH_BITS 15
#define DEFLATE_WINDOW 32768

/* size bytes as a zlib stream, malloc'd (*compressed its size) */
static unsigned char *deflate_bytes(const unsigned char *data, size_t size, size_t *compressed)
{
	struct bits bits = { NULL, 0, 0, 0, 0 };
	uint32_t *last = malloc(sizeof(uint32_t) << DEFLATE_HASH_BITS), adler_a = 1, adler_b = 0;
	size_t at = 0, index;
	int ok;

	if (!last)
		return NULL;
	memset(last, 0xff, sizeof(uint32_t) << DEFLATE_HASH_BITS);
	ok = bits_put(&bits, 0x78, 8) && bits_put(&bits, 0x01, 8) && bits_put(&bits, 1, 1) && bits_put(&bits, 1, 2);
	while (ok && at < size)
	{
		uint32_t length = 0, distance = 0;

		if (size - at >= 3)
		{
			uint32_t key = ((uint32_t)data[at] << 16 | (uint32_t)data[at + 1] << 8 | data[at + 2]) * 2654435761u >>
				(32 - DEFLATE_HASH_BITS);
			uint32_t candidate = last[key];

			last[key] = (uint32_t)at;
			if (candidate != 0xffffffffu && at - candidate <= DEFLATE_WINDOW)
			{
				size_t most = size - at < 258 ? size - at : 258;

				while (length < most && data[candidate + length] == data[at + length])
					length++;
				distance = (uint32_t)(at - candidate);
			}
		}
		if (length >= 3)
		{
			ok = match_put(&bits, length, distance);
			at += length;
		}
		else
		{
			ok = literal_put(&bits, data[at]);
			at++;
		}
	}
	ok = ok && literal_put(&bits, 256) && bits_put(&bits, 0, (8 - bits.count) & 7);
	for (index = 0; index < size; index++)
	{
		adler_a = (adler_a + data[index]) % 65521;
		adler_b = (adler_b + adler_a) % 65521;
	}
	ok = ok && bits_put(&bits, adler_b >> 8, 8) && bits_put(&bits, adler_b & 0xff, 8) && bits_put(&bits, adler_a >> 8, 8) &&
		bits_put(&bits, adler_a & 0xff, 8);
	free(last);
	if (!ok)
	{
		free(bits.data);
		return NULL;
	}
	*compressed = bits.used;
	return bits.data;
}

/* ---------- PNG files written

The service's pictures are written as they are, uncompressed (deflate's
stored blocks): a frame's PNG in a few milliseconds, where SDL's took 130
ms of a 1280x720 frame for a file two thirds as large, and a client
waits for each. */

static uint32_t crc_table[8][256];

static uint32_t crc_update(uint32_t crc, const unsigned char *data, size_t size)
{
	size_t index = 0;

	if (!crc_table[0][1])
	{
		uint32_t value, bit, slice;

		for (value = 0; value < 256; value++)
		{
			uint32_t entry = value;

			for (bit = 0; bit < 8; bit++)
				entry = entry & 1 ? 0xedb88320u ^ (entry >> 1) : entry >> 1;
			crc_table[0][value] = entry;
		}
		for (value = 0; value < 256; value++)
			for (slice = 1; slice < 8; slice++)
				crc_table[slice][value] = (crc_table[slice - 1][value] >> 8) ^
					crc_table[0][crc_table[slice - 1][value] & 0xff];
	}
	/* (eight bytes at a time: the tables of a byte's CRC shifted on by
	one to seven more) */
	for (; index + 8 <= size; index += 8)
	{
		uint32_t low = crc ^ ((uint32_t)data[index] | (uint32_t)data[index + 1] << 8 | (uint32_t)data[index + 2] << 16 |
			(uint32_t)data[index + 3] << 24);

		crc = crc_table[7][low & 0xff] ^ crc_table[6][(low >> 8) & 0xff] ^ crc_table[5][(low >> 16) & 0xff] ^
			crc_table[4][low >> 24] ^ crc_table[3][data[index + 4]] ^ crc_table[2][data[index + 5]] ^
			crc_table[1][data[index + 6]] ^ crc_table[0][data[index + 7]];
	}
	for (; index < size; index++)
		crc = crc_table[0][(crc ^ data[index]) & 0xff] ^ (crc >> 8);
	return crc;
}

static void store32(unsigned char *to, uint32_t value)
{
	to[0] = (unsigned char)(value >> 24);
	to[1] = (unsigned char)(value >> 16);
	to[2] = (unsigned char)(value >> 8);
	to[3] = (unsigned char)value;
}

/* a chunk's length, type and data at to (its CRC after them); past it */
static unsigned char *chunk_close(unsigned char *start, unsigned char *end)
{
	uint32_t length = (uint32_t)(end - start - 8);

	store32(start, length);
	store32(end, crc_update(0xffffffffu, start + 4, length + 4) ^ 0xffffffffu);
	return end + 4;
}

/* BGRA pixels (rows from the top) as an RGB PNG's bytes, malloc'd */
static unsigned char *png_encode(const unsigned char *bgra, uint32_t width, uint32_t height, size_t *size)
{
	size_t row_bytes = (size_t)width * 3 + 1, raw = row_bytes * height, blocks = (raw + 65534) / 65535;
	size_t capacity = 8 + 25 + 12 + 2 + raw + blocks * 5 + 4 + 12;
	unsigned char *png = malloc(capacity), *place, *chunk;
	uint32_t adler_a = 1, adler_b = 0, row, column;
	size_t left = raw, in_block = 0;

	if (!png || !width || !height)
	{
		free(png);
		return NULL;
	}
	memcpy(png, "\x89PNG\r\n\x1a\n", 8);
	chunk = png + 8;
	memcpy(chunk + 4, "IHDR", 4);
	store32(chunk + 8, width);
	store32(chunk + 12, height);
	/* (8 bits a channel, RGB, deflate, no filter method's choice, no interlace) */
	memcpy(chunk + 16, "\x08\x02\x00\x00\x00", 5);
	place = chunk_close(chunk, chunk + 21);
	chunk = place;
	memcpy(chunk + 4, "IDAT", 4);
	place = chunk + 8;
	*place++ = 0x78;
	*place++ = 0x01;
	for (row = 0; row < height; row++)
	{
		const unsigned char *from = bgra + (size_t)row * width * 4;
		unsigned char line[3 * 16384 + 1];
		size_t at, length = row_bytes;

		/* (filter none, then the pixels as RGB) */
		line[0] = 0;
		for (column = 0; column < width && column < 16384; column++)
		{
			line[1 + column * 3] = from[column * 4 + 2];
			line[2 + column * 3] = from[column * 4 + 1];
			line[3 + column * 3] = from[column * 4];
		}
		/* (Adler-32 reduced once each 5552 bytes, zlib's NMAX: no sum
		overflows before) */
		for (at = 0; at < length;)
		{
			size_t run = length - at < 5552 ? length - at : 5552, end = at + run;

			for (; at < end; at++)
			{
				adler_a += line[at];
				adler_b += adler_a;
			}
			adler_a %= 65521;
			adler_b %= 65521;
		}
		for (at = 0; at < length;)
		{
			size_t part;

			if (!in_block)
			{
				uint32_t block = left > 65535 ? 65535 : (uint32_t)left;

				*place++ = left <= 65535;
				*place++ = (unsigned char)block;
				*place++ = (unsigned char)(block >> 8);
				*place++ = (unsigned char)~block;
				*place++ = (unsigned char)(~block >> 8);
				in_block = block;
			}
			part = length - at < in_block ? length - at : in_block;
			memcpy(place, line + at, part);
			place += part;
			at += part;
			in_block -= part;
			left -= part;
		}
	}
	store32(place, adler_b << 16 | adler_a);
	place = chunk_close(chunk, place + 4);
	memcpy(place + 4, "IEND", 4);
	place = chunk_close(place, place + 8);
	*size = (size_t)(place - png);
	return png;
}

/* ---------- QOI ("image": "qoi")

The Quite OK Image format (qoiformat.org's specification, written here from
it): a pixel is a run of the last, an index into the 64 seen most lately
(by a hash), a small difference from the last, or itself. Lossless, made
in one pass a few times faster than deflate and smaller on the game's
frames. Written as RGB (3 channels, sRGB). */

static unsigned char *qoi_encode(const unsigned char *bgra, uint32_t width, uint32_t height, size_t *size)
{
	size_t pixels = (size_t)width * height, index;
	unsigned char *qoi = malloc(14 + pixels * 4 + 8), *place;
	unsigned char seen[64][3], last[3] = { 0, 0, 0 };
	uint32_t run = 0;

	if (!qoi || !width || !height)
	{
		free(qoi);
		return NULL;
	}
	memset(seen, 0, sizeof(seen));
	memcpy(qoi, "qoif", 4);
	store32(qoi + 4, width);
	store32(qoi + 8, height);
	qoi[12] = 3;
	qoi[13] = 0;
	place = qoi + 14;
	for (index = 0; index < pixels; index++)
	{
		const unsigned char *from = bgra + index * 4;
		unsigned char pixel[3] = { from[2], from[1], from[0] };
		uint32_t slot;

		if (!memcmp(pixel, last, 3))
		{
			if (++run == 62 || index + 1 == pixels)
			{
				*place++ = (unsigned char)(0xc0 | (run - 1));
				run = 0;
			}
			continue;
		}
		if (run)
		{
			*place++ = (unsigned char)(0xc0 | (run - 1));
			run = 0;
		}
		/* (alpha 255: its 11 * 255 in the hash) */
		slot = (pixel[0] * 3u + pixel[1] * 5u + pixel[2] * 7u + 255u * 11u) % 64u;
		if (!memcmp(seen[slot], pixel, 3))
		{
			*place++ = (unsigned char)slot;
		}
		else
		{
			signed char red = (signed char)(pixel[0] - last[0]), green = (signed char)(pixel[1] - last[1]);
			signed char blue = (signed char)(pixel[2] - last[2]);
			int red_green = red - green, blue_green = blue - green;

			memcpy(seen[slot], pixel, 3);
			if (red >= -2 && red <= 1 && green >= -2 && green <= 1 && blue >= -2 && blue <= 1)
				*place++ = (unsigned char)(0x40 | (red + 2) << 4 | (green + 2) << 2 | (blue + 2));
			else if (green >= -32 && green <= 31 && red_green >= -8 && red_green <= 7 && blue_green >= -8 &&
				blue_green <= 7)
			{
				*place++ = (unsigned char)(0x80 | (green + 32));
				*place++ = (unsigned char)((red_green + 8) << 4 | (blue_green + 8));
			}
			else
			{
				*place++ = 0xfe;
				memcpy(place, pixel, 3);
				place += 3;
			}
		}
		memcpy(last, pixel, 3);
	}
	memcpy(place, "\0\0\0\0\0\0\0\1", 8);
	place += 8;
	*size = (size_t)(place - qoi);
	return qoi;
}

/* PNG's filters (1 sub: the pixel to the left; 2 up: the one above; 4
Paeth's predictor of the three) */
static unsigned char paeth(int left, int above, int corner)
{
	int estimate = left + above - corner, to_left = abs(estimate - left), to_above = abs(estimate - above);
	int to_corner = abs(estimate - corner);

	return (unsigned char)(to_left <= to_above && to_left <= to_corner ? left : to_above <= to_corner ? above : corner);
}

/* BGRA pixels as a PNG's bytes, compressed (deflate_bytes, its rows
filtered by filter), malloc'd */
static unsigned char *png_encode_compressed(const unsigned char *bgra, uint32_t width, uint32_t height, int filter,
	size_t *size)
{
	size_t row_bytes = (size_t)width * 3 + 1, deflated = 0;
	unsigned char *raw = malloc(row_bytes * height), *compressed, *png, *place, *chunk;
	uint32_t row, column;

	if (!raw || !width || !height)
	{
		free(raw);
		return NULL;
	}
	for (row = 0; row < height; row++)
	{
		unsigned char *line = raw + row * row_bytes;
		const unsigned char *from = bgra + (size_t)row * width * 4, *above_row = row ? from - (size_t)width * 4 : NULL;

		line[0] = (unsigned char)filter;
		for (column = 0; column < width; column++)
		{
			const unsigned char *pixel = from + column * 4;
			int channel;

			for (channel = 0; channel < 3; channel++)
			{
				/* (RGB from BGRA) */
				int at = 2 - channel, value = pixel[at];
				int left = column ? pixel[at - 4] : 0, above = above_row ? above_row[column * 4 + at] : 0;
				int corner = column && above_row ? above_row[(column - 1) * 4 + at] : 0;
				int predicted = filter == 1 ? left : filter == 2 ? above : filter == 4 ? paeth(left, above, corner) : 0;

				line[1 + column * 3 + channel] = (unsigned char)(value - predicted);
			}
		}
	}
	compressed = deflate_bytes(raw, row_bytes * height, &deflated);
	free(raw);
	png = compressed ? malloc(8 + 25 + 12 + deflated + 12) : NULL;
	if (!png)
	{
		free(compressed);
		return NULL;
	}
	memcpy(png, "\x89PNG\r\n\x1a\n", 8);
	chunk = png + 8;
	memcpy(chunk + 4, "IHDR", 4);
	store32(chunk + 8, width);
	store32(chunk + 12, height);
	memcpy(chunk + 16, "\x08\x02\x00\x00\x00", 5);
	place = chunk_close(chunk, chunk + 21);
	chunk = place;
	memcpy(chunk + 4, "IDAT", 4);
	memcpy(chunk + 8, compressed, deflated);
	place = chunk_close(chunk, chunk + 8 + deflated);
	memcpy(place + 4, "IEND", 4);
	place = chunk_close(place, place + 8);
	free(compressed);
	*size = (size_t)(place - png);
	return png;
}

/* BGRA pixels as a PNG file */
static int png_write(const unsigned char *bgra, uint32_t width, uint32_t height, const char *path)
{
	size_t size;
	unsigned char *bytes = png_encode(bgra, width, height, &size);
	FILE *file;
	int written = 0;

	if (!bytes)
		return 0;
	file = fopen(path, "wb");
	if (file)
	{
		written = fwrite(bytes, 1, size, file) == size;
		written = fclose(file) == 0 && written;
	}
	free(bytes);
	return written;
}

/* BGRA pixels made width wide (each of its pixels the mean of the
pixels it covers), malloc'd; *height made the picture's at that width */
static unsigned char *picture_scale(const unsigned char *bgra, uint32_t from_width, uint32_t from_height,
	uint32_t width, uint32_t *height)
{
	unsigned char *scaled;
	uint32_t x, y;

	*height = (uint32_t)((double)from_height * width / (from_width ? from_width : 1) + 0.5);
	if (!*height)
		*height = 1;
	scaled = malloc((size_t)width * *height * 4);
	if (!scaled)
		return NULL;
	for (y = 0; y < *height; y++)
	{
		uint32_t top = (uint32_t)((uint64_t)y * from_height / *height);
		uint32_t bottom = (uint32_t)((uint64_t)(y + 1) * from_height / *height);

		if (bottom <= top)
			bottom = top + 1;
		for (x = 0; x < width; x++)
		{
			uint32_t left = (uint32_t)((uint64_t)x * from_width / width);
			uint32_t right = (uint32_t)((uint64_t)(x + 1) * from_width / width), row, column, channel;
			uint32_t sums[4] = { 0, 0, 0, 0 }, count;

			if (right <= left)
				right = left + 1;
			count = (bottom - top) * (right - left);
			for (row = top; row < bottom && row < from_height; row++)
			{
				for (column = left; column < right && column < from_width; column++)
				{
					for (channel = 0; channel < 4; channel++)
						sums[channel] += bgra[((size_t)row * from_width + column) * 4 + channel];
				}
			}
			for (channel = 0; channel < 4; channel++)
				scaled[((size_t)y * width + x) * 4 + channel] = (unsigned char)((sums[channel] + count / 2) / count);
		}
	}
	return scaled;
}

#ifndef HALO_REPLAY_NO_SDL
/* a PNG's pixels, BGRA */
static unsigned char *png_read(const char *path, size_t *width, size_t *height)
{
	SDL_Surface *loaded = SDL_LoadPNG(path), *converted;
	unsigned char *pixels = NULL;

	if (!loaded)
		return NULL;
	converted = SDL_ConvertSurface(loaded, SDL_PIXELFORMAT_BGRA32);
	SDL_DestroySurface(loaded);
	if (!converted)
		return NULL;
	*width = (size_t)converted->w;
	*height = (size_t)converted->h;
	pixels = malloc(*width * *height * 4);
	if (pixels)
	{
		size_t row;

		for (row = 0; row < *height; row++)
			memcpy(pixels + row * *width * 4, (const unsigned char *)converted->pixels + row * (size_t)converted->pitch,
				*width * 4);
	}
	SDL_DestroySurface(converted);
	return pixels;
}

/* (for --compare's listing) */
static int name_compare(const void *a, const void *b)
{
	return strcmp(*(char *const *)a, *(char *const *)b);
}

static SDL_EnumerationResult SDLCALL name_add(void *userdata, const char *directory, const char *name)
{
	struct
	{
		char **names;
		int count, capacity;
	} *list = userdata;

	(void)directory;
	if (strlen(name) < 4 || strcmp(name + strlen(name) - 4, ".png"))
		return SDL_ENUM_CONTINUE;
	if (list->count == list->capacity)
	{
		int capacity = list->capacity ? list->capacity * 2 : 64;
		char **grown = realloc(list->names, (size_t)capacity * sizeof(*grown));

		if (!grown)
			return SDL_ENUM_FAILURE;
		list->names = grown;
		list->capacity = capacity;
	}
	list->names[list->count++] = strdup(name);
	return SDL_ENUM_CONTINUE;
}

static int compare(const char *first, const char *second)
{
	struct
	{
		char **names;
		int count, capacity;
	} list = { NULL, 0, 0 };
	int compared = 0, differ = 0, index;

	SDL_EnumerateDirectory(first, name_add, &list);
	if (list.count)
		qsort(list.names, (size_t)list.count, sizeof(*list.names), name_compare);
	for (index = 0; index < list.count; index++)
	{
		const char *name = list.names[index];
		char path_a[4200], path_b[4200];
		size_t width_a = 0, height_a = 0, width_b = 0, height_b = 0, pixel, different = 0;
		unsigned char *a, *b;
		int most = 0;

		snprintf(path_a, sizeof(path_a), "%s/%s", first, name);
		snprintf(path_b, sizeof(path_b), "%s/%s", second, name);
		a = png_read(path_a, &width_a, &height_a);
		b = png_read(path_b, &width_b, &height_b);
		compared++;
		if (!a || !b || width_a != width_b || height_a != height_b)
		{
			printf("%s: %s\n", name, !b ? "missing in the second" : !a ? "unreadable" : "of another size");
			differ++;
		}
		else
		{
			for (pixel = 0; pixel < width_a * height_a; pixel++)
			{
				int channel, pixel_differs = 0;

				for (channel = 0; channel < 3; channel++)
				{
					int delta = abs((int)a[pixel * 4 + channel] - (int)b[pixel * 4 + channel]);

					if (delta)
						pixel_differs = 1;
					if (delta > most)
						most = delta;
				}
				different += pixel_differs;
			}
			printf("%s: %s (%zu of %zu pixels differ, by at most %d)\n", name, different ? "DIFFERENT" : "identical",
				different, width_a * height_a, most);
			differ += different != 0;
		}
		free(a);
		free(b);
		free(list.names[index]);
	}
	free(list.names);
	printf("%d compared, %d differ\n", compared, differ);
	return compared && !differ ? 0 : 1;
}
#else
/* (the tests' build, without SDL: no PNG read) */
static int compare(const char *first, const char *second)
{
	(void)first;
	(void)second;
	fprintf(stderr, "halo_replay: --compare is not built in\n");
	return 2;
}
#endif

/* ---------- the service: JSON */

struct text
{
	char *data;
	size_t used, capacity;
};

static void text_add(struct text *text, const char *data, size_t size)
{
	if (text->used + size + 1 > text->capacity)
	{
		size_t capacity = text->capacity ? text->capacity : 4096;
		char *grown;

		while (capacity < text->used + size + 1)
			capacity *= 2;
		grown = realloc(text->data, capacity);
		if (!grown)
			return;
		text->data = grown;
		text->capacity = capacity;
	}
	memcpy(text->data + text->used, data, size);
	text->used += size;
	text->data[text->used] = 0;
}

/* (a string literal's bytes) */
#define TEXT(text, literal) text_add(text, literal, sizeof(literal) - 1)

static void text_printf(struct text *text, const char *format, ...) __attribute__((format(printf, 2, 3)));

static void text_printf(struct text *text, const char *format, ...)
{
	char small[512];
	va_list arguments;
	int length;

	va_start(arguments, format);
	length = vsnprintf(small, sizeof(small), format, arguments);
	va_end(arguments);
	if (length < 0)
		return;
	if ((size_t)length < sizeof(small))
	{
		text_add(text, small, (size_t)length);
		return;
	}
	{
		char *large = malloc((size_t)length + 1);

		if (!large)
			return;
		va_start(arguments, format);
		vsnprintf(large, (size_t)length + 1, format, arguments);
		va_end(arguments);
		text_add(text, large, (size_t)length);
		free(large);
	}
}

static void text_string(struct text *text, const char *string)
{
	const unsigned char *place;

	TEXT(text, "\"");
	for (place = (const unsigned char *)string; *place; place++)
	{
		if (*place == '"' || *place == '\\')
		{
			char escaped[2] = { '\\', (char)*place };

			text_add(text, escaped, 2);
		}
		else if (*place < 0x20)
			text_printf(text, "\\u%04x", *place);
		else
			text_add(text, (const char *)place, 1);
	}
	TEXT(text, "\"");
}

/* a request's values: its keys at the top level (numbers, strings,
booleans; an array of numbers) */
#define REQUEST_VALUES 16
#define REQUEST_NUMBERS 4096

struct request
{
	int count;
	struct
	{
		char key[32];
		char string[4096];
		double number;
		int kind; /* 's' string, 'n' number, 'b' boolean, 'a' numbers */
	} values[REQUEST_VALUES];
	double numbers[REQUEST_NUMBERS];
	int number_count;
};

static const char *skip_space(const char *place)
{
	while (*place == ' ' || *place == '\t' || *place == '\r' || *place == '\n')
		place++;
	return place;
}

/* a JSON string at place (after its quote) into to; past it, or NULL */
static const char *string_parse(const char *place, char *to, size_t size)
{
	size_t used = 0;

	while (*place && *place != '"')
	{
		char character = *place++;

		if (character == '\\')
		{
			character = *place++;
			if (character == 'n')
				character = '\n';
			else if (character == 't')
				character = '\t';
			else if (character == 'u')
			{
				/* (\u of ASCII alone; others as '?') */
				unsigned value = 0;
				int digit;

				for (digit = 0; digit < 4 && *place; digit++, place++)
					value = value * 16 + (unsigned)(*place <= '9' ? *place - '0' : (*place | 32) - 'a' + 10);
				character = value < 0x80 ? (char)value : '?';
			}
			else if (!character)
				return NULL;
		}
		if (used + 1 < size)
			to[used++] = character;
	}
	to[used] = 0;
	return *place == '"' ? place + 1 : NULL;
}

static int request_parse(const char *line, struct request *request)
{
	const char *place = skip_space(line);

	memset(request, 0, offsetof(struct request, numbers));
	request->number_count = 0;
	if (*place++ != '{')
		return 0;
	for (;;)
	{
		char key[32];
		int slot;

		place = skip_space(place);
		if (*place == '}')
			return 1;
		if (*place++ != '"' || !(place = string_parse(place, key, sizeof(key))))
			return 0;
		place = skip_space(place);
		if (*place++ != ':')
			return 0;
		place = skip_space(place);
		slot = request->count < REQUEST_VALUES ? request->count++ : REQUEST_VALUES - 1;
		snprintf(request->values[slot].key, sizeof(request->values[slot].key), "%s", key);
		if (*place == '"')
		{
			request->values[slot].kind = 's';
			if (!(place = string_parse(place + 1, request->values[slot].string, sizeof(request->values[slot].string))))
				return 0;
		}
		else if (!strncmp(place, "true", 4) || !strncmp(place, "false", 5))
		{
			request->values[slot].kind = 'b';
			request->values[slot].number = *place == 't';
			place += *place == 't' ? 4 : 5;
		}
		else if (!strncmp(place, "null", 4))
		{
			request->values[slot].kind = 0;
			place += 4;
		}
		else if (*place == '[')
		{
			request->values[slot].kind = 'a';
			place = skip_space(place + 1);
			while (*place && *place != ']')
			{
				char *end;
				double value = strtod(place, &end);

				if (end == place)
					return 0;
				if (request->number_count < REQUEST_NUMBERS)
					request->numbers[request->number_count++] = value;
				place = skip_space(end);
				if (*place == ',')
					place = skip_space(place + 1);
			}
			if (*place++ != ']')
				return 0;
		}
		else
		{
			char *end;

			request->values[slot].kind = 'n';
			request->values[slot].number = strtod(place, &end);
			if (end == place)
				return 0;
			place = end;
		}
		place = skip_space(place);
		if (*place == ',')
			place++;
		else if (*place != '}')
			return 0;
	}
}

static int request_find(const struct request *request, const char *key)
{
	int index;

	for (index = 0; index < request->count; index++)
	{
		if (!strcmp(request->values[index].key, key) && request->values[index].kind)
			return index;
	}
	return -1;
}

static const char *request_string(const struct request *request, const char *key)
{
	int index = request_find(request, key);

	return index >= 0 && request->values[index].kind == 's' ? request->values[index].string : NULL;
}

static int request_number(const struct request *request, const char *key, double *value)
{
	int index = request_find(request, key);

	if (index < 0 || (request->values[index].kind != 'n' && request->values[index].kind != 'b'))
		return 0;
	*value = request->values[index].number;
	return 1;
}

static int request_true(const struct request *request, const char *key)
{
	double value;

	return request_number(request, key, &value) && value != 0.0;
}

/* a PNG's bytes inline in a reply: ,"png_base64":"..." */
static int file_write(const char *path, const void *data, size_t size);

/* a request's picture format ("image": "png", the default, or "qoi"):
nonzero for QOI */
static int request_qoi(const struct request *request)
{
	const char *image = request_string(request, "image");

	return image && !strcmp(image, "qoi");
}

/* a picture's file bytes: QOI's, or a PNG (deflated with compress) */
static unsigned char *picture_encode(const unsigned char *bgra, uint32_t width, uint32_t height, int qoi, int compress,
	size_t *size)
{
	return qoi ? qoi_encode(bgra, width, height, size) : compress ?
		png_encode_compressed(bgra, width, height, 1, size) : png_encode(bgra, width, height, size);
}

static int picture_write(const unsigned char *bgra, uint32_t width, uint32_t height, int qoi, const char *path)
{
	size_t size;
	unsigned char *bytes = picture_encode(bgra, width, height, qoi, 0, &size);
	int written = bytes && file_write(path, bytes, size);

	free(bytes);
	return written;
}

/* a picture's bytes inline in a reply: ,"png_base64":"..." (or
"qoi_base64") */
static void picture_inline(struct text *text, const unsigned char *bgra, uint32_t width, uint32_t height, int qoi,
	int compress)
{
	size_t size;
	unsigned char *bytes = picture_encode(bgra, width, height, qoi, compress, &size);
	char *encoded = bytes ? host_render_replay_base64(bytes, size) : NULL;

	if (encoded)
	{
		if (qoi)
			TEXT(text, ",\"qoi_base64\":\"");
		else
			TEXT(text, ",\"png_base64\":\"");
		text_add(text, encoded, strlen(encoded));
		TEXT(text, "\"");
	}
	free(encoded);
	free(bytes);
}

/* ---------- the service: frames */

/* the frame last inspected, kept: its picture, ID buffer and draws */
struct inspected
{
	uint32_t frame;
	unsigned char *pixels;
	uint32_t width, height;
	uint32_t *ids;
	uint32_t ids_width, ids_height;
	struct draw_seen *draws;
	uint32_t draw_count;
	int draws_seen;
	double ms;
};

static struct inspected kept = { .frame = UINT32_MAX };

/* The frames inspected with their ID buffers before it, kept whole (the
newest first) while they take no more than INSPECTED_BYTES: a step back to
one is not the recording played again. The pictures kept on the way
(recent) are not these: an ID buffer is drawn with the frame, each draw
compared (a frame's more GPU time), and a 1440p frame's stacks are 118 MB,
so the frames passed on the way are not given theirs. */
#define INSPECTED_KEPT 8
#define INSPECTED_BYTES (512u << 20)

static struct inspected inspected[INSPECTED_KEPT];

static void inspected_free(struct inspected *entry)
{
	free(entry->pixels);
	free(entry->ids);
	free(entry->draws);
	memset(entry, 0, sizeof(*entry));
	entry->frame = UINT32_MAX;
}

static size_t inspected_bytes(const struct inspected *entry)
{
	return entry->pixels ? (size_t)entry->width * entry->height * 4 + (size_t)entry->ids_width * entry->ids_height *
		HOST_RENDER_REPLAY_ID_DEPTH * 4 + (size_t)entry->draw_count * sizeof(struct draw_seen) : 0;
}

static void kept_forget(void)
{
	size_t total;
	int index;

	if (kept.ids && kept.pixels && kept.draws_seen)
	{
		/* (into the newest place; the oldest let go, and those past the bytes) */
		inspected_free(&inspected[INSPECTED_KEPT - 1]);
		memmove(&inspected[1], &inspected[0], sizeof(*inspected) * (INSPECTED_KEPT - 1));
		inspected[0] = kept;
		for (total = 0, index = 0; index < INSPECTED_KEPT; index++)
		{
			total += inspected_bytes(&inspected[index]);
			if (total > INSPECTED_BYTES && index)
				inspected_free(&inspected[index]);
		}
		memset(&kept, 0, sizeof(kept));
	}
	inspected_free(&kept);
}

/* frame n's ID buffer, picture and draws, kept: into kept (nonzero), or
none */
static int inspected_take(uint32_t n)
{
	int index;

	for (index = 0; index < INSPECTED_KEPT; index++)
	{
		if (inspected[index].pixels && inspected[index].frame == n)
		{
			kept = inspected[index];
			memmove(&inspected[index], &inspected[index + 1], sizeof(*inspected) * (INSPECTED_KEPT - 1 - (size_t)index));
			memset(&inspected[INSPECTED_KEPT - 1], 0, sizeof(*inspected));
			inspected[INSPECTED_KEPT - 1].frame = UINT32_MAX;
			return 1;
		}
	}
	return 0;
}

/* nonzero once the backend can no longer draw what the records ask
(platform->failed): said once on stderr as a replay error */
static char backend_why[256];

static int backend_failed(void)
{
	static int said;

	if (!platform->failed || !platform->failed(backend_why, sizeof(backend_why)))
		return 0;
	if (!said)
		fprintf(stderr, "halo_replay: error: the backend cannot draw what the recording asks (%s): every picture "
			"from here on is wrong\n", backend_why);
	said = 1;
	return 1;
}

/* (HALO_REPLAY_SEEK_SKIPS=0: every frame on the way played whole) */
static int seek_skips = 1;
/* the frames played whole before the one asked for (SEEK_WHOLE_FRAMES; an
rt_frames's "warm"): the rest before them without their GPU work */
static uint32_t seek_whole = SEEK_WHOLE_FRAMES;
/* the play is not where the recording had it (a cost played a frame again
after itself): the next frame is played from the start */
static int play_inexact;

/* frame n played exactly, its picture read (and its ID buffer with ids):
into kept, with its draws unless it is a step back to a picture kept
(draws: they are wanted too; played: it is played, not taken from what was
kept); NULL, or the reason it was not */
static const char *frame_play_as(uint32_t n, int ids, int draws, int played)
{
	double started = seconds_now();
	uint32_t slot = n % RECENT;

	if (n >= recording.frame_count)
		return "no such frame";
	if (!played && kept.frame == n && kept.pixels && (!ids || kept.ids) && (!draws || kept.draws_seen))
		return NULL;
	if (ids && !platform->ids_begin)
		return "this backend has no ID buffer";
	kept_forget();
	if (played && inspected_take(n))
		inspected_free(&kept);
	if (!played && inspected_take(n))
	{
		kept.ms = (seconds_now() - started) * 1000.0;
		return NULL;
	}
	if (!played && !ids && !draws && recent[slot].pixels && recent[slot].frame == n)
	{
		kept.frame = n;
		kept.pixels = malloc((size_t)recent[slot].width * recent[slot].height * 4);
		if (!kept.pixels)
			return "out of memory";
		memcpy(kept.pixels, recent[slot].pixels, (size_t)recent[slot].width * recent[slot].height * 4);
		kept.width = recent[slot].width;
		kept.height = recent[slot].height;
		kept.ms = (seconds_now() - started) * 1000.0;
		return NULL;
	}
	/* (the frame is played again: from the start for one played already) */
	if (play_inexact || play.frame > n || (play.frame == n && next_record > recording.frames[n].first))
	{
		uint32_t index;

		play_inexact = 0;
		play_again();
		for (index = 0; index < RECENT; index++)
			recent[index].frame = UINT32_MAX;
	}
	recent_from = !recent_keep ? UINT32_MAX : n >= RECENT ? n - (RECENT - 1) : 0;
	inspect.frame = n;
	{
		uint32_t whole = n > seek_whole ? n - seek_whole : 0;

		/* (the pictures kept only of frames drawn whole) */
		if (recent_from != UINT32_MAX && recent_from < whole && next_record < recording.frames[whole].first)
			recent_from = whole;
		play_to_skipping(recording.frames[n].first, seek_skips ? recording.frames[whole].first : 0);
	}
	inspect.pixels_wanted = 1;
	inspect.ids_wanted = ids;
	play_to(recording.frames[n].end);
	sync_all();
	inspect.frame = UINT32_MAX;
	recent_from = UINT32_MAX;
	kept.frame = n;
	kept.pixels = inspect.pixels;
	kept.width = inspect.width;
	kept.height = inspect.height;
	kept.ids = inspect.ids;
	kept.ids_width = inspect.ids_width;
	kept.ids_height = inspect.ids_height;
	kept.draws = inspect.draws;
	kept.draw_count = inspect.draw_count;
	kept.draws_seen = 1;
	held_scene_frame = n;
	inspect.pixels = NULL;
	inspect.ids = NULL;
	inspect.draws = NULL;
	inspect.draw_count = inspect.draw_capacity = 0;
	kept.ms = (seconds_now() - started) * 1000.0;
	if (backend_failed())
		return "the backend failed: its picture is wrong (the backend's error above)";
	if (!kept.pixels)
		return "the frame's picture was not read";
	if (ids && !kept.ids)
		return "the frame's ID buffer was not read";
	return NULL;
}

static const char *frame_play(uint32_t n, int ids, int draws)
{
	return frame_play_as(n, ids, draws, 0);
}

static int file_write(const char *path, const void *data, size_t size)
{
	FILE *file = fopen(path, "wb");
	int done;

	if (!file)
		return 0;
	done = fwrite(data, 1, size, file) == size;
	return fclose(file) == 0 && done;
}

static const char *primitive_name(uint32_t primitive)
{
	static const char *names[] = { "points", "lines", "line_loop", "line_strip", "triangles", "triangle_strip",
		"triangle_fan" };

	return primitive < sizeof(names) / sizeof(*names) ? names[primitive] : "unknown";
}

static uint32_t primitives_of(uint32_t primitive, uint32_t count)
{
	switch (primitive)
	{
	case 0: return count;
	case 1: return count / 2;
	case 2: return count;
	case 3: return count > 1 ? count - 1 : 0;
	case 4: return count / 3;
	default: return count > 2 ? count - 2 : 0;
	}
}

static const char *draw_type_name(uint32_t type)
{
	return type == XGPU_STREAM_DRAW ? "draw" : type == XGPU_STREAM_DRAW_INDICES ? "draw_indices" :
		type == XGPU_STREAM_DRAW_INDEXED ? "draw_indexed" : type == XGPU_STREAM_DRAW_IMMEDIATE ? "draw_immediate" :
		"none";
}

/* what the marks say of a draw of the frame kept (its kind, label, id,
tags, a menu widget's tag and generator source, the category): without
them, the record's kind and primitive as its label */
static void draw_marks_json(struct text *text, uint32_t index)
{
	const struct frame *frame = &recording.frames[kept.frame];
	const struct draw_seen *draw = index < kept.draw_count ? &kept.draws[index] : NULL;
	uint32_t global = frame->draw_first + index, owner_number = 0, category = 0;
	const struct xgpu_stream_mark_owner *owner = NULL;
	const char *label = NULL, *source;

	if (index < frame->draws)
	{
		owner_number = marks.draw_owners[global];
		category = marks.draw_categories[global];
	}
	if (owner_number)
		owner = &marks.owners[owner_number - 1];
	TEXT(text, ",\"kind\":");
	text_string(text, owner && owner->kind < XGPU_STREAM_MARK_KINDS ? mark_kind_names[owner->kind] : "other");
	TEXT(text, ",\"label\":");
	if (owner && (label = mark_string(owner->label)))
		text_string(text, label);
	else if (draw && draw->type)
		text_printf(text, "\"%s %s\"", draw_type_name(draw->type), primitive_name(draw->primitive));
	else
		TEXT(text, "\"(not drawn)\"");
	if (owner && owner->id != XGPU_STREAM_MARK_NONE)
		text_printf(text, ",\"id\":%u", owner->id);
	else
		TEXT(text, ",\"id\":null");
	TEXT(text, ",\"tags\":{");
	if (owner)
	{
		static const char *const names[4] = { "object", "model", "shader", "bitmap" };
		const uint32_t numbers[4] = { owner->object, owner->model, owner->shader, owner->bitmap };
		int tag, first = 1;

		for (tag = 0; tag < 4; tag++)
		{
			const char *path = mark_string(numbers[tag]);

			if (!path)
				continue;
			text_printf(text, "%s\"%s\":", first ? "" : ",", names[tag]);
			text_string(text, path);
			first = 0;
		}
	}
	TEXT(text, "}");
	if (owner && mark_string(owner->widget))
	{
		TEXT(text, ",\"widget\":");
		text_string(text, mark_string(owner->widget));
	}
	/* (tools/menu_sources.py's source attribute: its file, and its text
	whole, which menu_sources.locate reads) */
	if (owner && (source = mark_string(owner->source)))
	{
		const char *space = strchr(source, ' ');
		char file[512];

		snprintf(file, sizeof(file), "%.*s", space ? (int)(space - source) : (int)strlen(source), source);
		TEXT(text, ",\"source\":{\"file\":");
		text_string(text, file);
		TEXT(text, ",\"text\":");
		text_string(text, source);
		TEXT(text, "}");
	}
	else
		TEXT(text, ",\"source\":null");
	TEXT(text, ",\"category\":");
	if (category)
		text_string(text, category_names[category - 1]);
	else
		TEXT(text, "null");
}

/* a view mark's fields */
static void view_json(struct text *text, const struct xgpu_stream_mark_view *view)
{
	const char *map = mark_string(view->map);

	TEXT(text, "\"map\":");
	if (map)
		text_string(text, map);
	else
		TEXT(text, "null");
	text_printf(text, ",\"tick\":%u,\"window\":", view->tick);
	if (view->window == XGPU_STREAM_MARK_NONE)
		TEXT(text, "null");
	else
		text_printf(text, "%u", view->window);
	text_printf(text, ",\"camera\":{\"position\":[%.9g,%.9g,%.9g],\"forward\":[%.9g,%.9g,%.9g],"
		"\"up\":[%.9g,%.9g,%.9g],\"fov\":%.9g},\"viewport\":[%d,%d,%d,%d]", view->position[0], view->position[1],
		view->position[2], view->forward[0], view->forward[1], view->forward[2], view->up[0], view->up[1], view->up[2],
		view->field_of_view, view->viewport[0], view->viewport[1], view->viewport[2], view->viewport[3]);
}

/* the frame kept's marks: its first window's view (or the frame's start's,
for the map and the tick), and every view */
static void frame_marks_json(struct text *text)
{
	const struct frame *frame = &recording.frames[kept.frame];
	const struct xgpu_stream_mark_view *main_view = NULL;
	uint32_t index;

	for (index = 0; index < frame->view_count; index++)
	{
		const struct xgpu_stream_mark_view *view = &marks.views[frame->view_first + index];

		if (!main_view || (main_view->window == XGPU_STREAM_MARK_NONE && view->window != XGPU_STREAM_MARK_NONE))
			main_view = view;
	}
	if (!main_view)
		return;
	TEXT(text, ",");
	view_json(text, main_view);
	TEXT(text, ",\"views\":[");
	for (index = 0; index < frame->view_count; index++)
	{
		if (index)
			TEXT(text, ",");
		TEXT(text, "{");
		view_json(text, &marks.views[frame->view_first + index]);
		TEXT(text, "}");
	}
	TEXT(text, "]");
}

/* a draw of the frame kept, as the service gives it */
static void draw_json(struct text *text, uint32_t index)
{
	const struct draw_seen *draw = index < kept.draw_count ? &kept.draws[index] : NULL;
	int stage, first = 1;

	text_printf(text, "{\"i\":%u", index);
	if (!draw || !draw->type)
	{
		draw_marks_json(text, index);
		TEXT(text, ",\"textures\":[]}");
		return;
	}
	draw_marks_json(text, index);
	text_printf(text, ",\"record\":\"%s\",\"primitive\":\"%s\",\"count\":%u,\"prims\":%u,\"pipeline\":\"%u\","
		"\"target\":%u,\"depth_target\":%u", draw_type_name(draw->type), primitive_name(draw->primitive), draw->count,
		primitives_of(draw->primitive, draw->count), draw->pipeline, draw->color, draw->depth);
	TEXT(text, ",\"textures\":[");
	for (stage = 0; stage < 4; stage++)
	{
		const char *source;

		if (!draw->textures[stage].source)
			continue;
		source = draw->textures[stage].source == XGPU_STREAM_SOURCE_IMAGE ? "image" :
			draw->textures[stage].target ? "target" : "texture";
		text_printf(text, "%s{\"stage\":%d,\"source\":\"%s\",\"resource\":\"%08x\",\"target\":%u,\"format\":\"%08x\"}",
			first ? "" : ",", stage, source, draw->textures[stage].resource, draw->textures[stage].target,
			draw->textures[stage].format);
		first = 0;
	}
	TEXT(text, "]}");
}

static void reply_error(struct text *text, const char *error)
{
	text->used = 0;
	TEXT(text, "{\"ok\":false,\"error\":");
	text_string(text, error);
	TEXT(text, "}");
}

static void serve_info(struct text *text)
{
	const struct frame *last = recording.frame_count ? &recording.frames[recording.frame_count - 1] : NULL;

	text_printf(text, "{\"ok\":true,\"protocol\":%u,\"protocols\":[1,2,3],\"frames\":%u,\"width\":%u,\"height\":%u,"
		"\"backend\":\"%s\",\"build\":\"%s\",\"marks\":%s,\"records\":%u", HOST_RENDER_REPLAY_PROTOCOL,
		recording.frame_count, last ? last->width : 0, last ? last->height : 0, platform->backend, HALO_REPLAY_BUILD,
		marks.present ? "true" : "false", recording.record_count);
	/* (the light-list unit: HALO_LT_UNIT) */
	unit_load();
	if (unit.tried && unit.path[0])
	{
		TEXT(text, ",\"lt_unit\":{\"path\":");
		text_string(text, unit.path);
		text_printf(text, ",\"loaded\":%s,\"rebuilt\":%u,\"same\":%u,\"differ\":%u,\"first_differ\":%u,"
			"\"as_recorded\":%u}", unit.build ? "true" : "false", unit.rebuilt, unit.same, unit.differ, unit.first_differ,
			unit.as_recorded);
	}
	/* (what this service does: the requests beyond version 1's, and what a
	backend may lack) */
	TEXT(text, ",\"capabilities\":[\"frame\",\"draws\",\"thumbs\"");
	if (platform->read_target)
		TEXT(text, ",\"hold\",\"linear\"");
	if (platform->ids_begin)
		TEXT(text, ",\"ids\",\"pick\"");
	if (platform->cost_begin && platform->cost_end)
		TEXT(text, ",\"cost\",\"cpu_cost\"");
	if (platform->shaders_reload)
		TEXT(text, ",\"reload\",\"rt_set\"");
	if (platform->shaders_reload_keep_scene)
		TEXT(text, ",\"keep_held\"");
	if (platform->rt_mesh_swap)
		TEXT(text, ",\"rt_mesh_swap\"");
	if (platform->shaders_reload && platform->read_target)
		TEXT(text, ",\"rt_frames\"");
	if (platform->view_read && platform->read_target)
		TEXT(text, ",\"rt_view\"");
	if (platform->pt_mean_begin && platform->pt_mean_end)
		TEXT(text, ",\"pt_mean\"");
	if (platform->read_halves && platform->shaders_reload)
		TEXT(text, ",\"halves\"");
	TEXT(text, "]");
	/* (the frames in which the game read a target back: its screenshots,
	debug.screenshot_at's among them, so that a client finds the frame of a
	picture the game saved; at most 256) */
	{
		uint32_t f, r, listed = 0;

		TEXT(text, ",\"target_reads\":[");
		for (f = 0; f < recording.frame_count && listed < 256; f++)
			for (r = recording.frames[f].first; r < recording.frames[f].end; r++)
				if (recording.records[r].type == XGPU_STREAM_READ_TARGET)
				{
					text_printf(text, "%s%u", listed++ ? "," : "", f);
					break;
				}
		TEXT(text, "]");
	}
	/* (the kinds of the driver's calls cost's "cpu" counts, if any) */
	if (platform->calls_watch && platform->call_kinds && platform->call_kinds <= CPU_KINDS_MOST)
	{
		uint32_t kind;

		TEXT(text, ",\"call_kinds\":[");
		for (kind = 0; kind < platform->call_kinds; kind++)
		{
			if (kind)
				TEXT(text, ",");
			text_string(text, platform->call_kind_names[kind]);
		}
		TEXT(text, "]");
	}
	if (platform->cost_begin && platform->cost_end)
	{
		TEXT(text, ",\"cost_methods\":[\"subtract\"");
		if (platform->cost_draw_method)
		{
			TEXT(text, ",");
			text_string(text, platform->cost_draw_method);
		}
		TEXT(text, "]");
	}
	TEXT(text, "}");
}

static void serve_frame(struct text *text, const struct request *request)
{
	double number;
	int qoi = request_qoi(request);
	const char *png = request_string(request, qoi && request_string(request, "qoi") ? "qoi" : "png");
	const char *ids_path = request_string(request, "ids"), *error;
	int inline_reply = request_true(request, "inline"), ids = ids_path != NULL || request_true(request, "ids");
	int compress = request_true(request, "compress");
	uint32_t n;

	if (!request_number(request, "n", &number) || number < 0)
	{
		reply_error(text, "no frame (n)");
		return;
	}
	n = (uint32_t)number;
	if ((error = frame_play(n, ids, 0)))
	{
		reply_error(text, error);
		return;
	}
	text_printf(text, "{\"ok\":true,\"n\":%u,\"ms\":%.1f,\"width\":%u,\"height\":%u", n, kept.ms, kept.width,
		kept.height);
	if (png && !inline_reply)
	{
		if (!picture_write(kept.pixels, kept.width, kept.height, qoi, png))
		{
			reply_error(text, "the picture cannot be written");
			return;
		}
	}
	else if (inline_reply)
	{
		picture_inline(text, kept.pixels, kept.width, kept.height, qoi, compress);
	}
	if (ids)
	{
		/* (the topmost of each pixel's) */
		size_t pixels = (size_t)kept.ids_width * kept.ids_height, pixel;
		uint32_t *top = malloc(pixels * 4 + 1);

		if (!top)
		{
			reply_error(text, "out of memory");
			return;
		}
		for (pixel = 0; pixel < pixels; pixel++)
			top[pixel] = kept.ids[pixel * HOST_RENDER_REPLAY_ID_DEPTH];
		if (kept.ids_width != kept.width || kept.ids_height != kept.height)
			fprintf(stderr, "halo_replay: frame %u's ID buffer is %ux%u, its picture %ux%u\n", n, kept.ids_width,
				kept.ids_height, kept.width, kept.height);
		if (ids_path && !inline_reply)
		{
			if (!file_write(ids_path, top, pixels * 4))
			{
				free(top);
				reply_error(text, "the ID buffer cannot be written");
				return;
			}
		}
		else
		{
			size_t deflated = 0;
			unsigned char *compressed = compress ? deflate_bytes((const unsigned char *)top, pixels * 4, &deflated) : NULL;
			char *encoded = compressed ? host_render_replay_base64(compressed, deflated) :
				host_render_replay_base64((const unsigned char *)top, pixels * 4);

			free(compressed);
			if (encoded && compress)
			{
				TEXT(text, ",\"ids_zlib_base64\":\"");
				text_add(text, encoded, strlen(encoded));
				TEXT(text, "\"");
			}
			else if (encoded)
			{
				TEXT(text, ",\"ids_base64\":\"");
				text_add(text, encoded, strlen(encoded));
				TEXT(text, "\"");
			}
			free(encoded);
		}
		free(top);
	}
	TEXT(text, "}");
}

/* ---------- the service: the hold, and linear pictures */

/* a little-endian word (EXR's) */
static void store32le(unsigned char *to, uint32_t value)
{
	to[0] = (unsigned char)value;
	to[1] = (unsigned char)(value >> 8);
	to[2] = (unsigned char)(value >> 16);
	to[3] = (unsigned char)(value >> 24);
}

/* a float as a half (rounded to nearest; no denormals kept below 2^-24) */
static uint16_t half_from(float value)
{
	union { float f; uint32_t u; } bits = { value };
	uint32_t sign = (bits.u >> 16) & 0x8000u, exponent = (bits.u >> 23) & 0xffu, mantissa = bits.u & 0x7fffffu;
	int e;

	if (exponent == 0xffu)
		return (uint16_t)(sign | 0x7c00u | (mantissa ? 0x200u : 0));
	e = (int)exponent - 127 + 15;
	if (e >= 31)
		return (uint16_t)(sign | 0x7c00u);
	if (e <= 0)
	{
		if (e < -10)
			return (uint16_t)sign;
		mantissa |= 0x800000u;
		return (uint16_t)(sign | ((mantissa >> (14 - e)) + ((mantissa >> (13 - e)) & 1u)));
	}
	return (uint16_t)((sign | ((uint32_t)e << 10) | (mantissa >> 13)) + ((mantissa >> 12) & 1u));
}

/* an sRGB-encoded byte's linear light (IEC 61966-2-1) */
static float srgb_linear(unsigned char byte)
{
	float c = (float)byte / 255.0f;

	return c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f);
}

/* the picture's linear light as an OpenEXR file (scanline, uncompressed,
half B, G, R: what any EXR reader reads); malloc'd, its size in size */
static unsigned char *exr_encode(const unsigned char *bgra, uint32_t width, uint32_t height, size_t *size)
{
	static const char channels[] = "B\0\1\0\0\0\0\0\0\0\1\0\0\0\1\0\0\0"
		"G\0\1\0\0\0\0\0\0\0\1\0\0\0\1\0\0\0"
		"R\0\1\0\0\0\0\0\0\0\1\0\0\0\1\0\0\0";
	float table[256];
	unsigned char header[512], *bytes, *at;
	size_t header_size = 0, line_bytes = 8 + (size_t)width * 6, total;
	uint32_t x, y;
	int i;

#define EXR_PUT(data, count) (memcpy(header + header_size, (data), (count)), header_size += (count))
#define EXR_ATTRIBUTE(name, type, count) (EXR_PUT(name, strlen(name) + 1), EXR_PUT(type, strlen(type) + 1), \
	store32le(header + header_size, (uint32_t)(count)), header_size += 4)
	{
		uint32_t words[4];
		float one = 1.0f, zeros[2] = { 0.0f, 0.0f };
		unsigned char none = 0;

		store32le(header, 20000630u);
		store32le(header + 4, 2u);
		header_size = 8;
		EXR_ATTRIBUTE("channels", "chlist", sizeof(channels));
		EXR_PUT(channels, sizeof(channels));
		EXR_ATTRIBUTE("compression", "compression", 1);
		EXR_PUT(&none, 1);
		words[0] = words[1] = 0;
		words[2] = width - 1;
		words[3] = height - 1;
		EXR_ATTRIBUTE("dataWindow", "box2i", 16);
		for (i = 0; i < 4; i++)
			store32le(header + header_size + 4 * (size_t)i, words[i]);
		header_size += 16;
		EXR_ATTRIBUTE("displayWindow", "box2i", 16);
		for (i = 0; i < 4; i++)
			store32le(header + header_size + 4 * (size_t)i, words[i]);
		header_size += 16;
		EXR_ATTRIBUTE("lineOrder", "lineOrder", 1);
		EXR_PUT(&none, 1);
		EXR_ATTRIBUTE("pixelAspectRatio", "float", 4);
		EXR_PUT(&one, 4);
		EXR_ATTRIBUTE("screenWindowCenter", "v2f", 8);
		EXR_PUT(zeros, 8);
		EXR_ATTRIBUTE("screenWindowWidth", "float", 4);
		EXR_PUT(&one, 4);
		EXR_PUT(&none, 1);
	}
#undef EXR_ATTRIBUTE
#undef EXR_PUT
	for (i = 0; i < 256; i++)
		table[i] = srgb_linear((unsigned char)i);
	total = header_size + 8 * (size_t)height + line_bytes * height;
	bytes = malloc(total);
	if (!bytes)
		return NULL;
	memcpy(bytes, header, header_size);
	at = bytes + header_size + 8 * (size_t)height;
	for (y = 0; y < height; y++)
	{
		uint64_t offset = (uint64_t)(at - bytes);
		const unsigned char *row = bgra + (size_t)y * width * 4;
		int channel;

		store32le(bytes + header_size + 8 * (size_t)y, (uint32_t)offset);
		store32le(bytes + header_size + 8 * (size_t)y + 4, (uint32_t)(offset >> 32));
		store32le(at, y);
		store32le(at + 4, (uint32_t)(width * 6));
		at += 8;
		/* (B, G, R: the channels in their names' order, each a run of the
		line's halves; the picture's bytes are BGRA) */
		for (channel = 0; channel < 3; channel++)
		{
			for (x = 0; x < width; x++)
			{
				uint16_t half = half_from(table[row[4 * x + (uint32_t)channel]]);

				at[0] = (unsigned char)half;
				at[1] = (unsigned char)(half >> 8);
				at += 2;
			}
		}
	}
	*size = total;
	return bytes;
}

static int hold_shot_wanted(const struct request *request, uint32_t k)
{
	int index;

	if (request_find(request, "shots") < 0)
		return k == 1 || k == 30 || k == 120;
	for (index = 0; index < request->number_count; index++)
	{
		if ((uint32_t)request->numbers[index] == k)
			return 1;
	}
	return 0;
}

/* a held play of frame n (the k'th: hold.play from it), after frame n was played exactly: its picture (wanted),
or NULL */
static unsigned char *hold_play(uint32_t n, uint32_t k, int wanted, uint32_t *width, uint32_t *height)
{
	unsigned char *pixels;

	hold.play = hold.reset ? k : k - 1;
	frame_again(n);
	play_inexact = 1;
	inspect.frame = n;
	inspect.pixels_wanted = wanted;
	inspect.ids_wanted = 0;
	hold.active = 1;
	play_again_here = 1;
	play_to(recording.frames[n].end);
	sync_all();
	play_again_here = 0;
	hold.active = 0;
	inspect.frame = UINT32_MAX;
	play.frame = n;
	held_scene_frame = n;
	pixels = inspect.pixels;
	*width = inspect.width;
	*height = inspect.height;
	inspect.pixels = NULL;
	return pixels;
}

/* {"cmd":"hold","n":N,"frames":F,"shots":[1,30,120],"dir":"<folder>","linear":true}: frame n held (hold, above)
F plays in all, the shots' pictures kept: the first the frame as recorded, played exactly (with "reset": the
first held play, its histories begun again) */
static void serve_hold(struct text *text, const struct request *request)
{
	const char *directory = request_string(request, "dir"), *error;
	int qoi = request_qoi(request), linear = request_true(request, "linear"), first = 1;
	int inline_reply = request_true(request, "inline") || !directory, compress = request_true(request, "compress");
	int keep_held = request_true(request, "keep_held");
	double number, frames = 120, started = seconds_now();
	uint32_t n, count, k;
	uint32_t out_width = 0, out_height = 0;

	if (!request_number(request, "n", &number) || number < 0)
	{
		reply_error(text, "no frame (n)");
		return;
	}
	n = (uint32_t)number;
	request_number(request, "frames", &frames);
	if (frames < 1 || frames > 1000000)
	{
		reply_error(text, "frames: 1 to 1000000");
		return;
	}
	count = (uint32_t)frames;
	if (!platform->read_target)
	{
		reply_error(text, "this backend reads no pictures");
		return;
	}
	if (directory)
		mkdir(directory, 0755);
	hold.reset = request_true(request, "reset");
	hold.active = 0;
	if (keep_held && held_scene_frame == n && n < recording.frame_count)
	{
		/* Frame n is already resident in the backend: re-render in place without rewinding to frame 0. */
		hold.reset = 1;
	}
	else if ((error = frame_play_as(n, 0, 0, 1)))
	{
		reply_error(text, error);
		return;
	}
	else
	{
		out_width = kept.width;
		out_height = kept.height;
	}
	text_printf(text, "{\"ok\":true,\"n\":%u,\"frames\":%u,\"reset\":%s,\"keep_held\":%s,\"reprojection\":\"identity\"", n, count,
		hold.reset ? "true" : "false", (keep_held && held_scene_frame == n) ? "true" : "false");
	if (linear)
		TEXT(text, ",\"linear_source\":\"display\"");
	TEXT(text, ",\"shots\":[");
	for (k = 1; k <= count; k++)
	{
		int wanted = hold_shot_wanted(request, k);
		unsigned char *pixels = NULL;
		uint32_t width = 0, height = 0;

		if (k == 1 && !hold.reset && kept.pixels)
		{
			pixels = kept.pixels;
			width = kept.width;
			height = kept.height;
		}
		else
		{
			pixels = hold_play(n, k, wanted, &width, &height);
			if (ring->error)
				break;
			if (width && height)
			{
				out_width = width;
				out_height = height;
			}
		}
		if (wanted && pixels)
		{
			char path[4096];

			text_printf(text, "%s{\"k\":%u", first ? "" : ",", k);
			first = 0;
			if (inline_reply)
			{
				picture_inline(text, pixels, width, height, qoi, compress);
			}
			else
			{
				snprintf(path, sizeof(path), "%s/hold_%u_%u.%s", directory, n, k, qoi ? "qoi" : "png");
				if (picture_write(pixels, width, height, qoi, path))
				{
					TEXT(text, qoi ? ",\"qoi\":" : ",\"png\":");
					text_string(text, path);
				}
			}
			if (linear)
			{
				size_t size;
				unsigned char *exr = exr_encode(pixels, width, height, &size);

				if (exr && inline_reply)
				{
					char *encoded = host_render_replay_base64(exr, size);

					if (encoded)
					{
						TEXT(text, ",\"exr_base64\":\"");
						text_add(text, encoded, strlen(encoded));
						TEXT(text, "\"");
					}
					free(encoded);
				}
				else if (exr)
				{
					snprintf(path, sizeof(path), "%s/hold_%u_%u.exr", directory, n, k);
					if (file_write(path, exr, size))
					{
						TEXT(text, ",\"exr\":");
						text_string(text, path);
					}
				}
				free(exr);
			}
			TEXT(text, "}");
		}
		if (pixels != kept.pixels)
			free(pixels);
	}
	text_printf(text, "],\"width\":%u,\"height\":%u,\"ms\":%.1f}", out_width, out_height,
		(seconds_now() - started) * 1000.0);
}

/* ---------- the lighting workbench (tools/rt2_bench.py): rt_set, rt_reload, rt_frames */

static void pictures_forget_keep_play(void)
{
	uint32_t index;

	inspected_free(&kept);
	for (index = 0; index < INSPECTED_KEPT; index++)
		inspected_free(&inspected[index]);
	for (index = 0; index < RECENT; index++)
	{
		free(recent[index].pixels);
		recent[index].pixels = NULL;
		recent[index].frame = UINT32_MAX;
	}
}

/* every picture kept let go, and the next frame played from the start: what was drawn before a reload or a
setting's change is not what the frames draw now */
static void pictures_forget(void)
{
	pictures_forget_keep_play();
	play_inexact = 1;
}

/* "env": "VAR=value VAR2=value -VAR3": the replay's own environment set (-VAR: unset); NULL, or what is wrong */
static const char *environment_set(const char *given, struct text *said)
{
	char word[1024];
	int first = 1;

	while (given && *given)
	{
		size_t length = 0;
		char *equals;

		while (*given == ' ' || *given == '\t' || *given == '\n')
			given++;
		while (*given && *given != ' ' && *given != '\t' && *given != '\n' && length + 1 < sizeof(word))
			word[length++] = *given++;
		word[length] = 0;
		if (!length)
			break;
		equals = strchr(word, '=');
		if (word[0] == '-' && !equals)
		{
#ifdef _WIN32
			_putenv_s(word + 1, "");
#else
			unsetenv(word + 1);
#endif
		}
		else if (equals && equals != word)
		{
			*equals = 0;
#ifdef _WIN32
			_putenv_s(word, equals + 1);
#else
			setenv(word, equals + 1, 1);
#endif
			*equals = '=';
		}
		else
			return "env: VAR=value or -VAR, separated by spaces";
		if (!first)
			TEXT(said, ",");
		text_string(said, word);
		first = 0;
	}
	return NULL;
}

/* {"cmd":"rt_set","env":"HALO_LT_SUN=0 -HALO_LT_DROP"} and {"cmd":"rt_reload","dir":"<folder>","env":"..."}: the
light pass's settings (its HALO_LT_* environment) changed and read again, and with rt_reload its kernels read again
from the folder's SPIR-V (reload's), or the build's own where it names none ("dir" left out or ""): a reload naming
no folder kept the last folder's kernels, so a try that asked for the build's own drew another try's; the next frame
is played from the start */
static void serve_rt_set(struct text *text, const struct request *request, int kernels)
{
	const char *directory = request_string(request, "dir"), *error;
	int keep_held = request_true(request, "keep_held") && platform->shaders_reload_keep_scene &&
		held_scene_frame != UINT32_MAX;
	struct text said = { NULL, 0, 0 };

	if (!platform->shaders_reload)
	{
		reply_error(text, "this backend has no light pass to set");
		return;
	}
	if ((error = environment_set(request_string(request, "env"), &said)))
	{
		free(said.data);
		reply_error(text, error);
		return;
	}
	if (keep_held)
	{
		sync_all();
		platform->shaders_reload_keep_scene(kernels ? (directory ? directory : "") : NULL);
		pictures_forget_keep_play();
	}
	else
	{
		platform->shaders_reload(kernels ? (directory ? directory : "") : NULL);
		pictures_forget();
	}
	TEXT(text, "{\"ok\":true,\"set\":[");
	if (said.used)
		text_add(text, said.data, said.used);
	text_printf(text, "],\"keep_held\":%s,\"dir\":", keep_held ? "true" : "false");
	if (kernels && directory && *directory)
		text_string(text, directory);
	else
		TEXT(text, "null");
	TEXT(text, "}");
	free(said.data);
}

static int float_compare(const void *a, const void *b)
{
	float x = *(const float *)a, y = *(const float *)b;

	return x < y ? -1 : x > y;
}

/* tools/rt2_stability.py's percentile: the sorted values' [p/100 x count] */
static double percentile_of(float *values, size_t count, double p)
{
	size_t at;

	if (!count)
		return 0.0;
	qsort(values, count, sizeof(float), float_compare);
	at = (size_t)(p / 100.0 * (double)count);
	return values[at < count ? at : count - 1];
}

/* the measured plays' luminance (the presented picture's sRGB decoded to linear light, Rec. 709's weights:
tools/rt2_stability.py's), each pixel's sum and sum of squares */
struct rt_measure
{
	uint32_t width, height, plays, first, last;
	double *sum, *squares, rgb[3];
	float lut[256];
};

static int rt_measure_add(struct rt_measure *measure, const unsigned char *bgra, uint32_t width, uint32_t height,
	uint32_t k)
{
	size_t pixel, count = (size_t)width * height;

	if (!measure->sum)
	{
		uint32_t index;

		measure->width = width;
		measure->height = height;
		measure->sum = calloc(count, sizeof(double));
		measure->squares = calloc(count, sizeof(double));
		if (!measure->sum || !measure->squares)
			return 0;
		for (index = 0; index < 256; index++)
			measure->lut[index] = (float)srgb_linear((unsigned char)index);
		measure->first = k;
	}
	if (width != measure->width || height != measure->height)
		return 0;
	for (pixel = 0; pixel < count; pixel++)
	{
		double r = measure->lut[bgra[pixel * 4 + 2]], g = measure->lut[bgra[pixel * 4 + 1]],
			b = measure->lut[bgra[pixel * 4]], luminance = 0.2126 * r + 0.7152 * g + 0.0722 * b;

		measure->sum[pixel] += luminance;
		measure->squares[pixel] += luminance * luminance;
		measure->rgb[0] += r;
		measure->rgb[1] += g;
		measure->rgb[2] += b;
	}
	measure->plays++;
	measure->last = k;
	return 1;
}

/* the measures as ,"stats":{...}: the mean luminance and colour, the temporal standard deviation's p50 and p99
(absolute, and relative to the pixel's mean where it is above 0.002), and each region's mean and its pixels'
deviation's mean (absolute, and relative to the region's mean) */
static void rt_measure_json(struct text *text, const struct rt_measure *measure, const struct request *request)
{
	size_t count = (size_t)measure->width * measure->height, pixel, relative_count = 0;
	float *deviation = malloc(count * sizeof(float)), *relative = malloc(count * sizeof(float));
	double plays = measure->plays, total = 0;
	int region, regions = request_find(request, "regions") >= 0 ? request->number_count / 4 : 0;

	if (!measure->plays || !deviation || !relative)
	{
		free(deviation);
		free(relative);
		return;
	}
	for (pixel = 0; pixel < count; pixel++)
	{
		double mean = measure->sum[pixel] / plays, variance = measure->squares[pixel] / plays - mean * mean;

		deviation[pixel] = (float)sqrt(variance > 0.0 ? variance : 0.0);
		total += mean;
		if (mean > 0.002)
			relative[relative_count++] = (float)(deviation[pixel] / mean);
	}
	text_printf(text, ",\"stats\":{\"plays\":[%u,%u],\"measured\":%u,\"mean\":%.6f,\"rgb\":[%.6f,%.6f,%.6f]",
		measure->first, measure->last, measure->plays, total / (double)count, measure->rgb[0] / (plays * count),
		measure->rgb[1] / (plays * count), measure->rgb[2] / (plays * count));
	TEXT(text, ",\"regions\":[");
	for (region = 0; region < regions; region++)
	{
		const double *box = &request->numbers[region * 4];
		uint32_t x0 = box[0] > 0 ? (uint32_t)box[0] : 0, y0 = box[1] > 0 ? (uint32_t)box[1] : 0, x, y;
		uint32_t x1 = (uint32_t)(box[0] + box[2]), y1 = (uint32_t)(box[1] + box[3]);
		double sum = 0, deviations = 0;
		size_t inside = 0;

		x1 = x1 < measure->width ? x1 : measure->width;
		y1 = y1 < measure->height ? y1 : measure->height;
		for (y = y0; y < y1; y++)
			for (x = x0; x < x1; x++)
			{
				pixel = (size_t)y * measure->width + x;
				sum += measure->sum[pixel] / plays;
				deviations += deviation[pixel];
				inside++;
			}
		text_printf(text, "%s{\"box\":[%g,%g,%g,%g],\"pixels\":%zu,\"mean\":%.6f,\"std\":%.6f,\"relative_std\":%.6f}",
			region ? "," : "", box[0], box[1], box[2], box[3], inside, inside ? sum / (double)inside : 0.0,
			inside ? deviations / (double)inside : 0.0, sum > 0 ? deviations / sum : 0.0);
	}
	TEXT(text, "]");
	if (measure->plays > 1)
	{
		double p50 = percentile_of(deviation, count, 50), p99 = percentile_of(deviation, count, 99);
		double r50 = percentile_of(relative, relative_count, 50), r99 = percentile_of(relative, relative_count, 99);

		text_printf(text, ",\"temporal_std\":{\"p50\":%.6f,\"p99\":%.6f,\"relative_p50\":%.6f,\"relative_p99\":%.6f}",
			p50, p99, r50, r99);
	}
	TEXT(text, "}");
	free(deviation);
	free(relative);
}

/* (rt_view's accumulation: called after each measured play, k of plays, with the measured plays' first; TRUE ends
the plays there) */
static int (*rt_frames_each)(uint32_t k, uint32_t first, uint32_t plays);
/* {"cmd":"rt_frames","n":N,"count":30,"warm":8,"last":20,"regions":[x,y,w,h,...],"dir":"<folder>"} and, held,
{"cmd":"rt_frames","n":N,"hold":120,...}: the frames n to n+count-1 played exactly, as recorded (the world, the
camera and the lights moving as they did; the temporal passes' histories as the game's), from the recording's start,
the warm frames before n played whole and the rest without their GPU work; or, with hold, frame n played exactly and
held for hold plays in all (hold's, without its reset unless "reset"). The last plays measured (rt_measure_json); the
last play's picture kept (and every "every"th), as rt_<n>_<k>.png in dir or inline */
static void serve_rt_frames(struct text *text, const struct request *request)
{
	const char *directory = request_string(request, "dir"), *error = NULL;
	int qoi = request_qoi(request), first = 1, halves = request_true(request, "halves");
	int pt_mean = request_true(request, "pt_mean");
	/* (a hold ended once the bake is whole: tools/lt2_classic_drift.py's bake, made before the measured frames) */
	int until_baked = request_true(request, "until_baked") && platform->lt2_baked, baked = 0;
	int inline_reply = request_true(request, "inline") || !directory, compress = request_true(request, "compress");
	double number, count = 30, held = 0, warm = SEEK_WHOLE_FRAMES, last = 20, every = 0, started = seconds_now();
	double switch_every = 0;
	/* (a hold's settings switched in turn: "switch_env"'s '|'-separated sets, one every "switch_every" plays
	after the first, each without the lighting's restart: lt2's views of one held moment, tools/lt2_classic_drift.py's) */
	const char *switch_env = request_string(request, "switch_env");
	struct rt_measure measure;
	uint32_t n, plays, k, measured_from, mean_plays = 0;

	memset(&measure, 0, sizeof(measure));
	if (!request_number(request, "n", &number) || number < 0)
	{
		reply_error(text, "no frame (n)");
		return;
	}
	n = (uint32_t)number;
	request_number(request, "count", &count);
	request_number(request, "hold", &held);
	request_number(request, "warm", &warm);
	if (pt_mean)
		last = held;
	request_number(request, "last", &last);
	request_number(request, "every", &every);
	request_number(request, "switch_every", &switch_every);
	if (pt_mean && (!(held >= 1 && held <= 100000 && held == floor(held)) || switch_env || until_baked ||
		!platform->pt_mean_begin || !platform->pt_mean_end))
	{
		reply_error(text, "pt_mean requires a fixed hold on a backend with a scene-linear PT reference");
		return;
	}
	if (switch_env && (!held || switch_every < 1 || !platform->lt_settings_changed))
	{
		reply_error(text, "switch_env: a hold, switch_every 1 or more and a backend whose settings change");
		return;
	}
	plays = held >= 1 ? (uint32_t)held : (uint32_t)(count >= 1 ? count : 1);
	if (plays > 100000 || (!held && (uint64_t)n + plays > recording.frame_count))
	{
		reply_error(text, held ? "hold: 1 to 100000" : "past the recording's frames");
		return;
	}
	if (!platform->read_target)
	{
		reply_error(text, "this backend reads no pictures");
		return;
	}
	/* (the wanted plays' half floats too, beside their pictures, into dir) */
	if (halves && (!platform->read_halves || !directory))
	{
		reply_error(text, "halves: a backend with half floats and a dir");
		return;
	}
	if (directory)
		mkdir(directory, 0755);
	measured_from = last >= 1 && (uint32_t)last < plays ? plays - (uint32_t)last + 1 : 1;
	/* (warm < 0: every frame before n played whole) */
	seek_whole = warm < 0 ? UINT32_MAX : (uint32_t)warm;
	hold.reset = request_true(request, "reset");
	hold.active = 0;
	/* (always from the start: the histories the game's, whatever was played before) */
	play_inexact = 1;
	/* The seek may draw many frames. Begin the mean only on a repeat of the requested frame. */
	if (pt_mean)
		error = frame_play_as(n, 0, 0, 1);
	text_printf(text, "{\"ok\":true,\"n\":%u,\"mode\":\"%s\",\"plays\":%u,\"warm\":%d", n, held ? "hold" : "frames",
		plays, warm < 0 ? -1 : (int)warm);
	TEXT(text, ",\"pictures\":[");
	for (k = 1; k <= plays && !error; k++)
	{
		int wanted = k == plays || (every >= 1 && k % (uint32_t)every == 0), measured = k >= measured_from;
		unsigned char *pixels = NULL;
		uint32_t width = 0, height = 0;

		/* (with switch_env: the first play and each set's last kept, the next set taken before its first) */
		if (switch_env)
		{
			uint32_t group = (uint32_t)switch_every;

			wanted = k == 1 || (k - 1) % group == 0;
			if (k > 1 && (k - 2) % group == 0)
			{
				const char *at = switch_env;
				uint32_t index = (k - 2) / group;
				char set[2048];
				size_t length;

				while (index-- && at)
					at = (at = strchr(at, '|')) ? at + 1 : NULL;
				length = at ? strcspn(at, "|") : 0;
				if (length >= sizeof(set))
					length = sizeof(set) - 1;
				memcpy(set, at ? at : "", length);
				set[length] = 0;
				{
					struct text said = { NULL, 0, 0 };

					error = environment_set(set, &said);
					free(said.data);
				}
				if (error)
					break;
				platform->lt_settings_changed();
			}
		}

		if (pt_mean && measured)
		{
			/* The current image will already be the mean. Old TAA/upscaler frames contain earlier partial means. */
			hold.pt_mean = 1;
			platform->pt_mean_begin(k - measured_from + 1);
		}
		if (!pt_mean && (k == 1 || !held))
		{
			/* (frame n+k-1 played exactly, after the one before it) */
			uint32_t frame = held ? n : n + k - 1;

			if (held && hold.reset)
			{
				if ((error = frame_play_as(n, 0, 0, 1)))
					break;
				pixels = hold_play(n, k, wanted || measured, &width, &height);
			}
			else
			{
				free(halves_read.values);
				halves_read.values = NULL;
				halves_read.wanted = halves && wanted;
				error = frame_play_as(frame, 0, 0, 1);
				halves_read.wanted = 0;
				if (error)
					break;
				pixels = kept.pixels;
				width = kept.width;
				height = kept.height;
			}
		}
		else
		{
			free(halves_read.values);
			halves_read.values = NULL;
			halves_read.wanted = halves && wanted;
			pixels = hold_play(n, k, wanted || measured, &width, &height);
			halves_read.wanted = 0;
		}
		if (pt_mean && measured)
		{
			hold.pt_mean = 0;
			mean_plays = platform->pt_mean_end();
			if (mean_plays != k - measured_from + 1)
			{
				if (pixels != kept.pixels)
					free(pixels);
				error = "pt_mean requires exactly one source-lit raw PT reference view on every measured play";
				break;
			}
		}
		if (ring->error)
			error = "the stream stopped";
		if (until_baked && k < plays && platform->lt2_baked())
		{
			baked = 1;
			plays = k;
		}
		if (!pixels)
		{
			if (!error && (wanted || measured))
				error = "a play's picture was not read";
			continue;
		}
		if (measured && rt_frames_each && rt_frames_each(k, measured_from, plays))
		{
			plays = k;
			wanted |= pt_mean;
		}
		if (measured && !rt_measure_add(&measure, pixels, width, height, k))
			error = "the plays' pictures differ in size";
		if (wanted)
		{
			char path[4096];

			text_printf(text, "%s{\"k\":%u,\"frame\":%u", first ? "" : ",", k, held ? n : n + k - 1);
			first = 0;
			if (inline_reply)
				picture_inline(text, pixels, width, height, qoi, compress);
			else
			{
				snprintf(path, sizeof(path), "%s/rt_%u_%u.%s", directory, n, k, qoi ? "qoi" : "png");
				if (picture_write(pixels, width, height, qoi, path))
				{
					TEXT(text, qoi ? ",\"qoi\":" : ",\"png\":");
					text_string(text, path);
				}
				/* (the half floats as debug.screenshot_halves writes them:
				"H1HALF16", the width and height, then RGBA halves) */
				if (halves && halves_read.values)
				{
					size_t bytes = (size_t)halves_read.width * halves_read.height * 8;
					unsigned char *file = malloc(16 + bytes);

					snprintf(path, sizeof(path), "%s/rt_%u_%u.rgba16f", directory, n, k);
					if (file)
					{
						memcpy(file, "H1HALF16", 8);
						memcpy(file + 8, &halves_read.width, 4);
						memcpy(file + 12, &halves_read.height, 4);
						memcpy(file + 16, halves_read.values, bytes);
						if (file_write(path, file, 16 + bytes))
						{
							TEXT(text, ",\"halves\":");
							text_string(text, path);
						}
						free(file);
					}
				}
				else if (halves)
					TEXT(text, ",\"halves\":null");
			}
			TEXT(text, "}");
		}
		if (pixels != kept.pixels)
			free(pixels);
	}
	seek_whole = SEEK_WHOLE_FRAMES;
	free(halves_read.values);
	halves_read.values = NULL;
	if (held)
		play_inexact = 1;
	if (error)
	{
		free(measure.sum);
		free(measure.squares);
		text->used = 0;
		reply_error(text, error);
		return;
	}
	TEXT(text, "]");
	/* (lt2's bake whole at the last play, made or read: every reply, where the backend says) */
	if (platform->lt2_baked)
		text_printf(text, ",\"baked\":%s", baked || platform->lt2_baked() ? "true" : "false");
	if (until_baked)
		text_printf(text, ",\"baked_at\":%u", plays);
	if (pt_mean)
		text_printf(text, ",\"pt_mean_plays\":%u", mean_plays);
	rt_measure_json(text, &measure, request);
	text_printf(text, ",\"width\":%u,\"height\":%u,\"ms\":%.1f}", measure.width, measure.height,
		(seconds_now() - started) * 1000.0);
	free(measure.sum);
	free(measure.squares);
}

/* ---------- rt_view: the light pass's internals of the last frame played (tools/rt2_bench.py view) */

/* a pixel's flags: the denoiser's view's eighth field (1 drawn, 16 disoccluded, ...); a view of four fields (a
guide's texel, the sample, the light: r g b a) has none, every pixel drawn (its alpha is its own value, never read
as the flags: its next pixel's alpha was, which hid every pixel beside one whose alpha is not odd) */
static int rt_view_flags(const struct host_render_replay_view *view, const float *at)
{
	return view->fields > 7 ? (int)at[7] : 1;
}

/* a view's field's or derived quantity's value at a pixel (fields: the backend's names; NAN where it has none) */
static float rt_view_value(const struct host_render_replay_view *view, const float *at, const char *what)
{
	uint32_t field;
	int flags = rt_view_flags(view, at);

	if (!strcmp(what, "cut_share"))
		return at[0] > 0.0f ? 1.0f - (at[2] < at[0] ? at[2] : at[0]) / at[0] : NAN;
	if (!strcmp(what, "disocclusion"))
		return flags & 16 ? 1.0f : 0.0f;
	if (!strcmp(what, "history"))
		return at[3];
	if (!strcmp(what, "grad_change") && view->fields > 11)
	{
		float a = at[8], b = at[9], larger = a > b ? a : b;

		return a >= 0.0f && larger > 1.0e-8f ? fabsf(b - a) / larger : NAN;
	}
	if (!strcmp(what, "lit_change") && view->fields > 11)
	{
		float a = at[10], b = at[11], larger = a > b ? a : b;

		return a >= 0.0f && larger > 1.0e-8f ? fabsf(b - a) / larger : NAN;
	}
	for (field = 0; field < view->fields; field++)
		if (!strcmp(view->names[field], what))
		{
			/* (the bounce's hold and the gradients' inputs: -1 where there are none) */
			if ((field == 5 || (field >= 8 && field <= 11)) && at[field] < 0.0f)
				return NAN;
			return at[field];
		}
	return NAN;
}

static const char *const rt_view_derived[] = { "cut_share", "disocclusion", "grad_change", "lit_change" };

/* a box's numbers: each field's and derived quantity's mean over the pixels drawn (where it has a value), and the
shares of the pixels with each flag */
static void rt_view_box_json(struct text *text, const struct host_render_replay_view *view, const double box[4])
{
	static const struct
	{
		int bit;
		const char *name;
	} shares[] = { { 8, "found" }, { 16, "disoccluded" }, { 32, "gradients" }, { 64, "gradient_cut" },
		{ 128, "sample_cut" }, { 256, "bounce_hold" }, { 512, "moving" }, { 1024, "relit" } };
	uint32_t x0 = box[0] > 0 ? (uint32_t)box[0] : 0, y0 = box[1] > 0 ? (uint32_t)box[1] : 0, x, y, field, k;
	uint32_t x1 = (uint32_t)(box[0] + box[2]), y1 = (uint32_t)(box[1] + box[3]);
	uint32_t total = view->fields + (uint32_t)(sizeof(rt_view_derived) / sizeof(rt_view_derived[0]));
	double sums[64], counted[64], flagged[8];
	size_t drawn = 0, inside = 0;

	memset(sums, 0, sizeof(sums));
	memset(counted, 0, sizeof(counted));
	memset(flagged, 0, sizeof(flagged));
	x1 = x1 < view->width ? x1 : view->width;
	y1 = y1 < view->height ? y1 : view->height;
	for (y = y0; y < y1; y++)
		for (x = x0; x < x1; x++)
		{
			const float *at = &view->values[((size_t)y * view->width + x) * view->fields];
			int flags = rt_view_flags(view, at);

			inside++;
			if (!(flags & 1))
				continue;
			drawn++;
			for (field = 0; field < total && field < 64; field++)
			{
				float value = rt_view_value(view, at, field < view->fields ? view->names[field] :
					rt_view_derived[field - view->fields]);

				if (isfinite(value))
				{
					sums[field] += value;
					counted[field]++;
				}
			}
			for (k = 0; k < 8; k++)
				flagged[k] += (flags & shares[k].bit) != 0;
		}
	text_printf(text, "{\"box\":[%g,%g,%g,%g],\"pixels\":%zu,\"drawn\":%zu,\"mean\":{", box[0], box[1], box[2], box[3],
		inside, drawn);
	for (field = 0, k = 0; field < total && field < 64; field++)
	{
		const char *name = field < view->fields ? view->names[field] : rt_view_derived[field - view->fields];

		if (!strcmp(name, "flags"))
			continue;
		text_printf(text, "%s\"%s\":", k++ ? "," : "", name);
		if (counted[field])
			text_printf(text, "%.6g", sums[field] / counted[field]);
		else
			TEXT(text, "null");
	}
	TEXT(text, "},\"share\":{");
	for (k = 0; k < 8; k++)
		text_printf(text, "%s\"%s\":%.6f", k ? "," : "", shares[k].name, drawn ? flagged[k] / (double)drawn : 0.0);
	TEXT(text, "}}");
}

/* rt_view's "accumulate": each listed view's fields summed over the measured plays (its first three as a colour,
the luminance of them) and saved: <save>/<view>.f32, 13 floats a pixel, rows from the top: the mean colour, the
mean luminance, the luminance's deviation over the plays, then the mean luminance of each of 8 batches of the plays
in turn (their spread the mean's error where the plays are correlated).
With "converge": the plays end once the first view's error is under it: every 32 plays after 64, the mean
luminance of each square of "tile" pixels (128) a side in each batch, and over the squares (those dark below 2% of
the picture's mean counted as that) the 90th percentile of their means' standard error over their means; the
batches then the plays in turn (play k in batch k mod 8: the plays independent, as the reference's are), the hold
the most plays. Its reply says "converged" and the error reached */
#define RT_ACCUMULATED 4
#define RT_BATCHES 8
static struct
{
	int count;
	char names[RT_ACCUMULATED][32];
	double *sums[RT_ACCUMULATED];
	uint32_t width[RT_ACCUMULATED], height[RT_ACCUMULATED], plays[RT_ACCUMULATED], batch_plays[RT_BATCHES];
	const char *error;
	double converge, error_reached;
	uint32_t tile;
	int converged;
} rt_accumulated;

static int rt_accumulate_compare(const void *a, const void *b)
{
	double x = *(const double *)a, y = *(const double *)b;

	return x < y ? -1 : x > y;
}

/* the first view's error as "converge" reads it (see rt_accumulated); a negative one when it has no squares */
static double rt_accumulate_error(void)
{
	uint32_t width = rt_accumulated.width[0], height = rt_accumulated.height[0], size = rt_accumulated.tile;
	uint32_t across = width / size, down = height / size, tx, ty, x, y, batch, squares = 0;
	double *errors, *means, total = 0.0, floor, result;

	if (!rt_accumulated.sums[0] || !across || !down)
		return -1.0;
	errors = malloc(sizeof(double) * across * down);
	means = malloc(sizeof(double) * across * down * RT_BATCHES);
	if (!errors || !means)
	{
		free(errors);
		free(means);
		return -1.0;
	}
	for (ty = 0; ty < down; ty++)
		for (tx = 0; tx < across; tx++)
		{
			double *mean = &means[(ty * across + tx) * RT_BATCHES];

			for (batch = 0; batch < RT_BATCHES; batch++)
				mean[batch] = 0.0;
			for (y = ty * size; y < (ty + 1) * size; y++)
				for (x = tx * size; x < (tx + 1) * size; x++)
				{
					const double *sum = &rt_accumulated.sums[0][((size_t)y * width + x) * (5 + RT_BATCHES)];

					for (batch = 0; batch < RT_BATCHES; batch++)
						mean[batch] += sum[5 + batch];
				}
			for (batch = 0; batch < RT_BATCHES; batch++)
			{
				mean[batch] /= (double)size * size * rt_accumulated.batch_plays[batch];
				total += mean[batch];
			}
		}
	floor = 0.02 * total / ((double)across * down * RT_BATCHES);
	for (ty = 0; ty < down; ty++)
		for (tx = 0; tx < across; tx++)
		{
			const double *mean = &means[(ty * across + tx) * RT_BATCHES];
			double average = 0.0, spread = 0.0;

			for (batch = 0; batch < RT_BATCHES; batch++)
				average += mean[batch] / RT_BATCHES;
			for (batch = 0; batch < RT_BATCHES; batch++)
				spread += (mean[batch] - average) * (mean[batch] - average);
			errors[squares++] = sqrt(spread / (RT_BATCHES - 1) / RT_BATCHES) / (average > floor ? average : floor);
		}
	qsort(errors, squares, sizeof(double), rt_accumulate_compare);
	result = errors[(squares * 9) / 10 < squares ? (squares * 9) / 10 : squares - 1];
	free(errors);
	free(means);
	return result;
}

static int rt_accumulate_play(uint32_t k, uint32_t first, uint32_t plays)
{
	int index;
	uint32_t batch = rt_accumulated.converge > 0 ? (k - first) % RT_BATCHES :
		(uint32_t)((uint64_t)(k - first) * RT_BATCHES / (plays - first + 1));

	if (batch >= RT_BATCHES)
		batch = RT_BATCHES - 1;
	for (index = 0; index < rt_accumulated.count; index++)
	{
		struct host_render_replay_view view;
		size_t pixel, count;

		if (!platform->view_read(rt_accumulated.names[index], &view) || view.fields < 3)
		{
			free(view.values);
			rt_accumulated.error = "a view to accumulate was not drawn";
			return 1;
		}
		count = (size_t)view.width * view.height;
		if (!rt_accumulated.sums[index])
		{
			rt_accumulated.sums[index] = calloc(count * (5 + RT_BATCHES), sizeof(double));
			rt_accumulated.width[index] = view.width;
			rt_accumulated.height[index] = view.height;
		}
		if (!rt_accumulated.sums[index] || rt_accumulated.width[index] != view.width ||
			rt_accumulated.height[index] != view.height)
		{
			free(view.values);
			rt_accumulated.error = "a view's size changed";
			return 1;
		}
		for (pixel = 0; pixel < count; pixel++)
		{
			const float *at = &view.values[pixel * view.fields];
			double *sum = &rt_accumulated.sums[index][pixel * (5 + RT_BATCHES)];
			double r = isfinite(at[0]) ? at[0] : 0.0, g = isfinite(at[1]) ? at[1] : 0.0;
			double b = isfinite(at[2]) ? at[2] : 0.0, l = 0.2126 * r + 0.7152 * g + 0.0722 * b;

			sum[0] += r;
			sum[1] += g;
			sum[2] += b;
			sum[3] += l;
			sum[4] += l * l;
			sum[5 + batch] += l;
		}
		rt_accumulated.plays[index]++;
		free(view.values);
	}
	rt_accumulated.batch_plays[batch]++;
	if (rt_accumulated.converge > 0 && k - first + 1 >= 64 && (k - first + 1) % 32 == 0)
	{
		rt_accumulated.error_reached = rt_accumulate_error();
		if (rt_accumulated.error_reached >= 0 && rt_accumulated.error_reached < rt_accumulated.converge)
		{
			rt_accumulated.converged = 1;
			return 1;
		}
	}
	return 0;
}

/* the sums saved (see rt_accumulated) and let go of; their files listed in the reply */
static void rt_accumulate_save(struct text *text, const char *directory)
{
	int index;

	if (rt_accumulated.converge > 0)
		text_printf(text, ",\"converged\":%s,\"error\":%.3g", rt_accumulated.converged ? "true" : "false",
			rt_accumulated.error_reached);
	TEXT(text, ",\"accumulated\":[");
	for (index = 0; index < rt_accumulated.count; index++)
	{
		size_t count = (size_t)rt_accumulated.width[index] * rt_accumulated.height[index], pixel;
		double plays = rt_accumulated.plays[index];
		float *out = rt_accumulated.sums[index] && plays ? malloc(count * (5 + RT_BATCHES) * sizeof(float)) : NULL;
		char path[4096];
		int batch;

		if (index)
			TEXT(text, ",");
		TEXT(text, "{\"view\":");
		text_string(text, rt_accumulated.names[index]);
		text_printf(text, ",\"plays\":%u,\"width\":%u,\"height\":%u,\"batches\":[", rt_accumulated.plays[index],
			rt_accumulated.width[index], rt_accumulated.height[index]);
		for (batch = 0; batch < RT_BATCHES; batch++)
			text_printf(text, "%s%u", batch ? "," : "", rt_accumulated.batch_plays[batch]);
		TEXT(text, "]");
		if (out && directory)
		{
			for (pixel = 0; pixel < count; pixel++)
			{
				const double *sum = &rt_accumulated.sums[index][pixel * (5 + RT_BATCHES)];
				float *to = &out[pixel * (5 + RT_BATCHES)];
				double mean = sum[3] / plays, variance = sum[4] / plays - mean * mean;

				to[0] = (float)(sum[0] / plays);
				to[1] = (float)(sum[1] / plays);
				to[2] = (float)(sum[2] / plays);
				to[3] = (float)mean;
				to[4] = (float)sqrt(variance > 0.0 ? variance : 0.0);
				for (batch = 0; batch < RT_BATCHES; batch++)
					to[5 + batch] = rt_accumulated.batch_plays[batch] ?
						(float)(sum[5 + batch] / rt_accumulated.batch_plays[batch]) : NAN;
			}
			snprintf(path, sizeof(path), "%s/%s.f32", directory, rt_accumulated.names[index]);
			if (file_write(path, out, count * (5 + RT_BATCHES) * sizeof(float)))
			{
				TEXT(text, ",\"f32\":");
				text_string(text, path);
			}
		}
		TEXT(text, "}");
		free(out);
		free(rt_accumulated.sums[index]);
		rt_accumulated.sums[index] = NULL;
	}
	TEXT(text, "]");
	rt_accumulated.count = 0;
}

/* {"cmd":"rt_view","view":"denoise","show":"cut_share","scale":1,"n":N,"count":30|"hold":H,"warm":-1,
"regions":[x,y,w,h,...],"inline":true}: rt_frames's play and reply, then the backend's view of the last play's frame
(platform->view_read): its fields, the whole picture's and each region's numbers, and a picture of one field or
derived quantity each (show, a comma between; grey = value / scale, clamped; scale 0 or none: the drawn pixels' 99th percentile; a pixel
not drawn, or without a value, dark purple). The view's setting is turned on first where it is not (a reload: the
play then not the game's exactly, as after rt_set; "exact" says) */
static void serve_rt_view(struct text *text, const struct request *request)
{
	const char *name = request_string(request, "view"), *show = request_string(request, "show"), *setting;
	const char *directory = request_string(request, "dir");
	struct host_render_replay_view view;
	struct text frames = { NULL, 0, 0 };
	char word[256], *equals;
	const char *now;
	double scale = 0, whole[4];
	int exact = 1, region, regions = request_find(request, "regions") >= 0 ? request->number_count / 4 : 0;
	int inline_reply = request_true(request, "inline") || !directory;

	name = name ? name : "denoise";
	show = show ? show : "cut_share";
	request_number(request, "scale", &scale);
	if (!platform->view_read || !platform->view_setting || !(setting = platform->view_setting(name)))
	{
		reply_error(text, "this backend has no such view (rt_view: \"denoise\")");
		return;
	}
	snprintf(word, sizeof(word), "%s", setting);
	equals = strchr(word, '=');
	if (equals)
	{
		*equals = 0;
		now = getenv(word);
		if (!now || strcmp(now, equals + 1))
		{
#ifdef _WIN32
			_putenv_s(word, equals + 1);
#else
			setenv(word, equals + 1, 1);
#endif
			if (platform->shaders_reload)
				platform->shaders_reload(NULL);
			pictures_forget();
			exact = 0;
		}
	}
	/* (the views to accumulate over the measured plays: "sample,light") */
	memset(&rt_accumulated, 0, sizeof(rt_accumulated));
	{
		const char *list = request_string(request, "accumulate");

		while (list && *list && rt_accumulated.count < RT_ACCUMULATED)
		{
			size_t length = strcspn(list, ",");

			snprintf(rt_accumulated.names[rt_accumulated.count++], 32, "%.*s", (int)(length < 31 ? length : 31), list);
			list += length + (list[length] == ',');
		}
		if (rt_accumulated.count)
		{
			double tile = 128;

			request_number(request, "converge", &rt_accumulated.converge);
			request_number(request, "tile", &tile);
			rt_accumulated.tile = tile >= 1 ? (uint32_t)tile : 128;
			rt_accumulated.error_reached = -1.0;
			rt_frames_each = rt_accumulate_play;
		}
	}
	serve_rt_frames(&frames, request);
	rt_frames_each = NULL;
	if (rt_accumulated.error && frames.used >= 10 && !strncmp(frames.data, "{\"ok\":true", 10))
	{
		frames.used = 0;
		reply_error(&frames, rt_accumulated.error);
	}
	if (frames.used < 2 || strncmp(frames.data, "{\"ok\":true", 10))
	{
		int index;

		for (index = 0; index < rt_accumulated.count; index++)
			free(rt_accumulated.sums[index]);
		rt_accumulated.count = 0;
		text_add(text, frames.data, frames.used);
		free(frames.data);
		return;
	}
	/* (accumulation alone: the sums saved into "save", no view of the last play) */
	if (rt_accumulated.count && !request_string(request, "show"))
	{
		text_add(text, frames.data, frames.used - 1);
		free(frames.data);
		text_printf(text, ",\"exact\":%s", exact ? "true" : "false");
		rt_accumulate_save(text, request_string(request, "save"));
		TEXT(text, "}");
		return;
	}
	/* (with show too: the sums not kept) */
	{
		int index;

		for (index = 0; index < rt_accumulated.count; index++)
			free(rt_accumulated.sums[index]);
		rt_accumulated.count = 0;
	}
	if (!platform->view_read(name, &view))
	{
		free(frames.data);
		reply_error(text, "the view was not drawn (the ray-traced lighting off at this frame?)");
		return;
	}
	text_add(text, frames.data, frames.used - 1);
	free(frames.data);
	text_printf(text, ",\"exact\":%s,\"view\":{\"name\":", exact ? "true" : "false");
	text_string(text, name);
	TEXT(text, ",\"show\":");
	text_string(text, show);
	TEXT(text, ",\"fields\":[");
	{
		uint32_t field;

		for (field = 0; field < view.fields; field++)
		{
			if (field)
				TEXT(text, ",");
			text_string(text, view.names[field]);
		}
	}
	whole[0] = whole[1] = 0;
	whole[2] = view.width;
	whole[3] = view.height;
	TEXT(text, "],\"whole\":");
	rt_view_box_json(text, &view, whole);
	TEXT(text, ",\"regions\":[");
	for (region = 0; region < regions; region++)
	{
		if (region)
			TEXT(text, ",");
		rt_view_box_json(text, &view, &request->numbers[region * 4]);
	}
	TEXT(text, "]");
	/* the pictures of show's quantities (a comma between) */
	TEXT(text, ",\"pictures\":[");
	{
		size_t count = (size_t)view.width * view.height, pixel;
		float *values = malloc(count * sizeof(float)), *sorted = malloc(count * sizeof(float));
		unsigned char *bgra = malloc(count * 4);
		const char *at_show = show;
		int first = 1;

		while (values && sorted && bgra && *at_show)
		{
			char what[64];
			size_t length = strcspn(at_show, ","), valued = 0;
			double used = scale;

			snprintf(what, sizeof(what), "%.*s", (int)(length < 63 ? length : 63), at_show);
			at_show += length + (at_show[length] == ',');
			for (pixel = 0; pixel < count; pixel++)
			{
				const float *at = &view.values[pixel * view.fields];

				values[pixel] = (rt_view_flags(&view, at) & 1) ? rt_view_value(&view, at, what) : NAN;
				if (!isfinite(values[pixel]))
					values[pixel] = NAN;
				else
					sorted[valued++] = fabsf(values[pixel]);
			}
			if (used <= 0)
				used = valued ? percentile_of(sorted, valued, 99) : 1.0;
			if (!(used > 0) || !isfinite(used))
				used = 1.0;
			for (pixel = 0; pixel < count; pixel++)
			{
				float v = values[pixel];

				if (v != v)
				{
					bgra[pixel * 4] = 48;
					bgra[pixel * 4 + 1] = 0;
					bgra[pixel * 4 + 2] = 32;
				}
				else
				{
					double t = fabs(v) / used;

					bgra[pixel * 4] = bgra[pixel * 4 + 1] = bgra[pixel * 4 + 2] =
						(unsigned char)(t >= 1.0 ? 255 : t * 255.0 + 0.5);
				}
				bgra[pixel * 4 + 3] = 255;
			}
			if (!first)
				TEXT(text, ",");
			TEXT(text, "{\"show\":");
			first = 0;
			text_string(text, what);
			text_printf(text, ",\"scale\":%.6g", used);
			if (inline_reply)
				picture_inline(text, bgra, view.width, view.height, 0, request_true(request, "compress"));
			else
			{
				char path[4096];

				snprintf(path, sizeof(path), "%s/view_%s_%s.png", directory, name, what);
				if (picture_write(bgra, view.width, view.height, 0, path))
				{
					TEXT(text, ",\"png\":");
					text_string(text, path);
				}
			}
			TEXT(text, "}");
		}
		free(values);
		free(sorted);
		free(bgra);
	}
	TEXT(text, "]");
	TEXT(text, "}}");
	free(view.values);
}

/* {"cmd":"reload","dir":"<folder>"}: the backend's kernels read again from the folder's files (the one it read
from already, without "dir") as the next play begins; that play's history begins again */
static void serve_reload(struct text *text, const struct request *request)
{
	const char *directory = request_string(request, "dir");
	int keep_held = request_true(request, "keep_held") && platform->shaders_reload_keep_scene &&
		held_scene_frame != UINT32_MAX;

	if (!platform->shaders_reload)
	{
		reply_error(text, "this backend reads no kernels from files");
		return;
	}
	if (keep_held)
	{
		sync_all();
		platform->shaders_reload_keep_scene(directory);
		pictures_forget_keep_play();
	}
	else
	{
		platform->shaders_reload(directory);
		pictures_forget();
	}
	text_printf(text, "{\"ok\":true,\"keep_held\":%s,\"dir\":", keep_held ? "true" : "false");
	if (directory)
		text_string(text, directory);
	else
		TEXT(text, "null");
	TEXT(text, "}");
}

static uint32_t replay_tag_hash(const char *tag_path)
{
	uint32_t h = 2166136261u;

	if (!tag_path || !tag_path[0])
		return 0u;
	while (*tag_path)
	{
		unsigned char c = (unsigned char)*tag_path++;
		if (c == '\\')
			c = '/';
		else if (c >= 'A' && c <= 'Z')
			c = (unsigned char)(c - 'A' + 'a');
		h ^= (uint32_t)c;
		h *= 16777619u;
	}
	return h;
}

/* {"cmd":"rt_mesh_swap","tag":"weapons/assault rifle/assault rifle","env":"HALO_MA5B_GEN2_VARIANT=enhanced"}:
hot-swap matching RT mesh IDs in place on the currently held frame without rewinding or rebuilding other BLASes. */
static void serve_rt_mesh_swap(struct text *text, const struct request *request)
{
	const char *tag = request_string(request, "tag"), *error;
	double id_num = -1.0, started = seconds_now();
	int has_id = request_number(request, "id", &id_num) && id_num > 0.0;
	uint32_t filter_id = has_id ? (uint32_t)id_num : 0u;
	uint32_t tag_hash = tag && *tag ? replay_tag_hash(tag) : 0u;
	uint32_t *latest = NULL;
	uint32_t limit, i, id, swapped = 0;
	struct text said = { NULL, 0, 0 };

	if (!platform->rt_mesh_swap)
	{
		reply_error(text, "this backend does not support rt_mesh_swap");
		return;
	}
	if (held_scene_frame == UINT32_MAX || held_scene_frame >= recording.frame_count)
	{
		reply_error(text, "rt_mesh_swap requires an already-loaded frame (run hold or frame first)");
		return;
	}
	if (!has_id && !tag_hash)
	{
		reply_error(text, "rt_mesh_swap requires \"tag\" or \"id\"");
		return;
	}
	if ((error = environment_set(request_string(request, "env"), &said)))
	{
		free(said.data);
		reply_error(text, error);
		return;
	}
	latest = malloc(XGPU_STREAM_WORLD_AO_MESHES * sizeof(*latest));
	if (!latest)
	{
		free(said.data);
		reply_error(text, "out of memory");
		return;
	}
	for (id = 0; id < XGPU_STREAM_WORLD_AO_MESHES; id++)
		latest[id] = UINT32_MAX;
	limit = recording.frames[held_scene_frame].end;
	for (i = 0; i < limit && i < recording.record_count; i++)
	{
		const struct record *rec = &recording.records[i];
		const struct xgpu_stream_world_ao_mesh *m;

		if (rec->type != XGPU_STREAM_WORLD_AO_MESH || rec->bytes < sizeof(*m))
			continue;
		m = (const struct xgpu_stream_world_ao_mesh *)rec->data;
		if (!m->id || m->id >= XGPU_STREAM_WORLD_AO_MESHES)
			continue;
		if (m->kind == XGPU_WORLD_AO_MESH_RELEASE)
			latest[m->id] = UINT32_MAX;
		else if (m->kind == XGPU_WORLD_AO_MESH_INDEXED || m->kind == XGPU_WORLD_AO_MESH_SKINNED)
			latest[m->id] = i;
	}
	sync_all();
	if (platform->rt_mesh_swap_begin)
		platform->rt_mesh_swap_begin();
	for (id = 1; id < XGPU_STREAM_WORLD_AO_MESHES; id++)
	{
		const struct record *rec;
		const struct xgpu_stream_world_ao_mesh *m;
		const struct xgpu_world_rt_mesh *hdr;
		const void *payload;

		if (latest[id] == UINT32_MAX)
			continue;
		if (has_id && id != filter_id)
			continue;
		rec = &recording.records[latest[id]];
		m = (const struct xgpu_stream_world_ao_mesh *)rec->data;
		{
			uint32_t mask = recording.header.ring.size - 1u;
			uint32_t rec_guest = recording.header.ring.buffer + (rec->position & mask);

			if (m->size && m->data >= rec_guest && (uint64_t)(m->data - rec_guest) + m->size <= rec->bytes)
				payload = rec->data + (m->data - rec_guest);
			else
			{
				chunks_restore(rec);
				payload = m->size ? host_pointer(m->data) : NULL;
			}
		}
		if (tag_hash)
		{
			if (!payload || m->size < sizeof(*hdr))
				continue;
			hdr = (const struct xgpu_world_rt_mesh *)payload;
			if ((hdr->pad[0] >> 16) != XGPU_WORLD_RT_MESH_META_MAGIC || hdr->pad[2] != tag_hash)
				continue;
		}
		if (platform->rt_mesh_swap(id, payload, m->size, m->kind == XGPU_WORLD_AO_MESH_SKINNED))
			swapped++;
	}
	if (platform->rt_mesh_swap_end)
		platform->rt_mesh_swap_end();
	pictures_forget_keep_play();
	free(latest);
	text_printf(text, "{\"ok\":true,\"swapped\":%u,\"n\":%u,\"ms\":%.1f,\"set\":[",
		swapped, held_scene_frame, (seconds_now() - started) * 1000.0);
	if (said.used)
		text_add(text, said.data, said.used);
	TEXT(text, "]}");
	free(said.data);
}

static void serve_draws(struct text *text, const struct request *request)
{
	double number;
	const char *error;
	uint32_t index;

	if (!request_number(request, "n", &number) || number < 0)
	{
		reply_error(text, "no frame (n)");
		return;
	}
	if ((error = frame_play((uint32_t)number, 0, 1)))
	{
		reply_error(text, error);
		return;
	}
	text_printf(text, "{\"ok\":true,\"n\":%u,\"frame\":{\"n\":%u,\"present\":%u", kept.frame, kept.frame,
		recording.frames[kept.frame].present);
	frame_marks_json(text);
	TEXT(text, "},\"draws\":[");
	for (index = 0; index < kept.draw_count; index++)
	{
		if (index)
			TEXT(text, ",");
		draw_json(text, index);
	}
	TEXT(text, "]}");
}

static void serve_pick(struct text *text, const struct request *request)
{
	double number, x, y;
	const char *error;
	const uint32_t *stack;
	int depth;

	if (!request_number(request, "n", &number) || number < 0 || !request_number(request, "x", &x) ||
		!request_number(request, "y", &y))
	{
		reply_error(text, "no frame and pixel (n, x, y)");
		return;
	}
	if ((error = frame_play((uint32_t)number, 1, 1)))
	{
		reply_error(text, error);
		return;
	}
	if (x < 0 || y < 0 || x >= kept.ids_width || y >= kept.ids_height)
	{
		reply_error(text, "the pixel is outside the frame");
		return;
	}
	stack = &kept.ids[((size_t)y * kept.ids_width + (size_t)x) * HOST_RENDER_REPLAY_ID_DEPTH];
	text_printf(text, "{\"ok\":true,\"n\":%u,\"x\":%d,\"y\":%d,\"stack\":[", kept.frame, (int)x, (int)y);
	for (depth = 0; depth < HOST_RENDER_REPLAY_ID_DEPTH && stack[depth]; depth++)
	{
		if (depth)
			TEXT(text, ",");
		draw_json(text, stack[depth] - 1);
	}
	TEXT(text, "]}");
}

static void serve_thumbs(struct text *text, const struct request *request)
{
	const char *directory = request_string(request, "dir");
	int inline_reply = request_true(request, "inline") || !directory, index, count, first = 1;
	double every = 30, width = 160;
	uint32_t *wanted;

	request_number(request, "every", &every);
	request_number(request, "width", &width);
	if (every < 1)
		every = 1;
	if (width < 8)
		width = 8;
	if (request_find(request, "frames") >= 0)
		count = request->number_count;
	else
		count = (int)((recording.frame_count + (uint32_t)every - 1) / (uint32_t)every);
	wanted = malloc(sizeof(*wanted) * (size_t)(count ? count : 1));
	if (!wanted)
	{
		reply_error(text, "out of memory");
		return;
	}
	for (index = 0; index < count; index++)
		wanted[index] = request_find(request, "frames") >= 0 ? (uint32_t)request->numbers[index] :
			(uint32_t)index * (uint32_t)every;
	if (directory)
		mkdir(directory, 0755);
	TEXT(text, "{\"ok\":true,\"thumbs\":[");
	recent_keep = 0;
	for (index = 0; index < count; index++)
	{
		uint32_t n = wanted[index], height;
		unsigned char *scaled;

		if (n >= recording.frame_count || frame_play(n, 0, 0) ||
			!(scaled = picture_scale(kept.pixels, kept.width, kept.height, (uint32_t)width, &height)))
			continue;
		text_printf(text, "%s{\"n\":%u", first ? "" : ",", n);
		first = 0;
		if (!inline_reply)
		{
			char path[4200];

			snprintf(path, sizeof(path), "%s/thumb_%u.%s", directory, n, request_qoi(request) ? "qoi" : "png");
			if (picture_write(scaled, (uint32_t)width, height, request_qoi(request), path))
			{
				if (request_qoi(request))
					TEXT(text, ",\"qoi\":");
				else
					TEXT(text, ",\"png\":");
				text_string(text, path);
			}
		}
		else
		{
			picture_inline(text, scaled, (uint32_t)width, height, request_qoi(request), request_true(request, "compress"));
		}
		TEXT(text, "}");
		free(scaled);
	}
	recent_keep = 1;
	TEXT(text, "]}");
	free(wanted);
}

/* ---------- the cost: a frame's GPU time, its passes' and its draws'

The frame is played again where it is (frame_again), each play timed by the
backend (cost_begin, cost_end): the GPU's time on the frame and on each of
its passes. A draw's cost is subtracted: the frame played with the draw left
out, between plays of it whole (COST_BATCH draws between two, each draw's
whole the mean of the two about it, so that a drift of the GPU's clocks or
of others' work on it over the plays cancels), the time from the draw's pass
on taken from the whole's (the passes that began before it cannot be changed
by it: their time is only noise); the median of the repeats, with their
spread. A pass's draws are taken out together too (its "draws_ms"), and the
frame's whole time (its "ms" each). Where the backend times each draw itself
(draw_ms: its timestamps about it), its method gives that instead.
docs/replay_protocol.md, "cost", says what the figures mean and how far
they can be trusted. */

#define COST_REPEATS_MOST 64
#define COST_WARMUPS 2
#define COST_BATCH 8

static double median_of(double *values, uint32_t count, double *spread)
{
	double *distances, middle;
	uint32_t index;

	*spread = 0.0;
	if (!count || !(distances = malloc(count * sizeof(*distances))))
		return 0.0;
	qsort(values, count, sizeof(*values), double_compare);
	middle = count % 2 ? values[count / 2] : (values[count / 2 - 1] + values[count / 2]) * 0.5;
	/* (the spread: the median of the distances from the median, scaled to
	a normal distribution's standard deviation) */
	for (index = 0; index < count; index++)
		distances[index] = fabs(values[index] - middle);
	qsort(distances, count, sizeof(*distances), double_compare);
	*spread = (count % 2 ? distances[count / 2] : (distances[count / 2 - 1] + distances[count / 2]) * 0.5) * 1.4826;
	free(distances);
	return middle;
}

/* what a cost play leaves out: a draw, or every draw of a pass */
struct cost_entry
{
	uint32_t draw, pass;
	int group;
};

/* the frame just played (n) played again, entry's draws left out (NULL:
none), and timed into cost; pixels: its picture read too, into
inspect.pixels. Nonzero if timed. */
static int cost_play(uint32_t n, const struct cost_entry *entry, int pixels, struct host_render_replay_cost *cost)
{
	int timed;

	frame_again(n);
	play_inexact = 1;
	inspect.frame = n;
	inspect.pixels_wanted = pixels;
	inspect.ids_wanted = 0;
	inspect.cost_wanted = 1;
	inspect.cost_active = 0;
	inspect.skip_from = entry && !entry->group ? entry->draw : 0;
	inspect.skip_to = entry && !entry->group ? entry->draw + 1 : 0;
	inspect.skip_pass = entry && entry->group ? entry->pass : UINT32_MAX;
	play_again_here = 1;
	play_to(recording.frames[n].end);
	sync_all();
	play_again_here = 0;
	timed = inspect.cost_active;
	inspect.frame = UINT32_MAX;
	inspect.cost_wanted = 0;
	inspect.cost_active = 0;
	inspect.skip_from = inspect.skip_to = 0;
	inspect.skip_pass = UINT32_MAX;
	memset(cost, 0, sizeof(*cost));
	return timed && platform->cost_end(cost) && cost->frame_ms > 0.0;
}

/* a play's time from a pass on: the frame's, less the passes made before it
(a smaller number) that began on the GPU before it did (earlier: before,
in the frame's whole play given) — the passes a draw of it cannot change,
whose time is only noise. The aside passes, made later but run first, are
counted; and the pass a draw left out may have taken with it is not
needed. */
static double cost_from_pass(const struct host_render_replay_pass_time *passes, uint32_t count, double frame_ms,
	const struct host_render_replay_pass_time *earlier, uint32_t earlier_count, uint32_t pass)
{
	uint32_t index;

	if (pass == UINT32_MAX || pass >= earlier_count)
		return frame_ms;
	for (index = 0; index < pass && index < count; index++)
	{
		if (earlier[index].start_ms < earlier[pass].start_ms)
			frame_ms -= passes[index].ms;
	}
	return frame_ms;
}

struct cost_whole
{
	struct host_render_replay_pass_time *passes;
	uint32_t count, capacity;
	double frame_ms;
};

static int cost_whole_keep(struct cost_whole *whole, const struct host_render_replay_cost *cost)
{
	if (cost->pass_count > whole->capacity)
	{
		struct host_render_replay_pass_time *grown = realloc(whole->passes, cost->pass_count * sizeof(*grown));

		if (!grown)
			return 0;
		whole->passes = grown;
		whole->capacity = cost->pass_count;
	}
	if (cost->pass_count)
		memcpy(whole->passes, cost->passes, cost->pass_count * sizeof(*whole->passes));
	whole->count = cost->pass_count;
	whole->frame_ms = cost->frame_ms;
	return 1;
}

/* ---------- the cost's CPU time ("cpu"): the frame played again where it
is, without the GPU's timestamps, its records timed on the render thread
(record_begin, record_played); every other play with the driver's calls
watched (the backend's calls_watch), whose own time (the clock read about
each) is left out of the plays' others. The chunks the frame's play in
order found changed count as written again (cpu.forcing), so that the
backend makes again the textures and vertices it made then. */

static const char *const record_type_names[XGPU_STREAM_RECORD_TYPES] =
{
	[XGPU_STREAM_SKIP] = "skip", [XGPU_STREAM_INITIALIZE] = "initialize", [XGPU_STREAM_INVALIDATE] = "invalidate",
	[XGPU_STREAM_FLUSH] = "flush", [XGPU_STREAM_ANTI_ALIASING_PREPARE] = "anti_aliasing_prepare",
	[XGPU_STREAM_ANTI_ALIAS] = "anti_alias", [XGPU_STREAM_TARGET_CREATE] = "target_create",
	[XGPU_STREAM_TARGET_DELETE] = "target_delete", [XGPU_STREAM_TARGET_MULTISAMPLE] = "target_multisample",
	[XGPU_STREAM_TARGET_RESOLVE] = "target_resolve", [XGPU_STREAM_SET_TARGETS] = "set_targets",
	[XGPU_STREAM_CLEAR] = "clear", [XGPU_STREAM_CLEAR_TARGET] = "clear_target", [XGPU_STREAM_READ_TARGET] = "read_target",
	[XGPU_STREAM_SET_TEXTURES] = "set_textures", [XGPU_STREAM_CONSTANTS] = "constants",
	[XGPU_STREAM_VERTEX_PROGRAM] = "vertex_program", [XGPU_STREAM_VERTEX_LIGHTING] = "vertex_lighting",
	[XGPU_STREAM_PIPELINE_DEFINE] = "pipeline_define", [XGPU_STREAM_PIPELINE] = "pipeline",
	[XGPU_STREAM_DRAW_STATE] = "draw_state", [XGPU_STREAM_MIRROR_WRITE] = "mirror_write",
	[XGPU_STREAM_LAYOUT_DEFINE] = "layout_define", [XGPU_STREAM_VERTICES] = "vertices", [XGPU_STREAM_DRAW] = "draw",
	[XGPU_STREAM_DRAW_INDICES] = "draw_indices", [XGPU_STREAM_DRAW_INDEXED] = "draw_indexed",
	[XGPU_STREAM_DRAW_IMMEDIATE] = "draw_immediate", [XGPU_STREAM_VISIBILITY_BEGIN] = "visibility_begin",
	[XGPU_STREAM_VISIBILITY_END] = "visibility_end", [XGPU_STREAM_VISIBILITY_FRAME] = "visibility_frame",
	[XGPU_STREAM_PRESENT] = "present", [XGPU_STREAM_FRAME_END] = "frame_end",
	[XGPU_STREAM_DYNAMIC_LIGHTS_PREPARE] = "dynamic_lights_prepare",
	[XGPU_STREAM_DYNAMIC_LIGHTS_UPLOAD] = "dynamic_lights_upload", [XGPU_STREAM_DYNAMIC_LIGHTS_HALOS] = "dynamic_lights_halos",
	[XGPU_STREAM_PREPARED] = "prepared", [XGPU_STREAM_PREPARE] = "prepare", [XGPU_STREAM_LOADING] = "loading",
	[XGPU_STREAM_HDR] = "hdr", [XGPU_STREAM_TONE_MAP] = "tone_map", [XGPU_STREAM_SCREENSHOT] = "screenshot",
	[XGPU_STREAM_PICTURE_POSITION] = "picture_position", [XGPU_STREAM_GAMMA] = "gamma", [XGPU_STREAM_PANINI] = "panini",
	[XGPU_STREAM_COLOR_FILTER] = "color_filter", [XGPU_STREAM_BAKE_HOLD] = "bake_hold",
	[XGPU_STREAM_BAKE_ASK] = "bake_ask", [XGPU_STREAM_READ_THUMBNAIL] = "read_thumbnail",
	[XGPU_STREAM_LT_LEVEL_STARTED] = "lt_level_started",
	[XGPU_STREAM_SHARP_UPSCALE] = "sharp_upscale", [XGPU_STREAM_HDR_SDR_CURVE] = "hdr_sdr_curve",
	[XGPU_STREAM_HDR_PEAK_NITS] = "hdr_peak_nits",
	[XGPU_STREAM_HDR_GAMUT] = "hdr_gamut",
	[XGPU_STREAM_PASS_TIMES] = "pass_times", [XGPU_STREAM_MOTION] = "motion", [XGPU_STREAM_RT_SHADOWS] = "rt_shadows",
	[XGPU_STREAM_CONTACT_SHADOWS] = "contact_shadows", [XGPU_STREAM_GPUS] = "gpus", [XGPU_STREAM_RT_BOUNCE] = "rt_bounce", [XGPU_STREAM_LT_LIGHTS] = "lt_lights", [XGPU_STREAM_LT_INPUTS] = "lt_inputs", [XGPU_STREAM_FOG] = "fog", [XGPU_STREAM_VISIBILITY_RAYS] = "visibility_rays", [XGPU_STREAM_LT_EFFECTS] = "lt_effects", [XGPU_STREAM_LT_MATERIAL_NAMES] = "lt_material_names",
	[XGPU_STREAM_WORLD_AO_WINDOW] = "world_ao_window", [XGPU_STREAM_WORLD_AO_FIELD] = "world_ao_field",
	[XGPU_STREAM_PIPELINE_STAND_IN] = "pipeline_stand_in", [XGPU_STREAM_CATEGORY] = "category",
	[XGPU_STREAM_DYNAMIC_LIGHTS_WORLD] = "dynamic_lights_world", [XGPU_STREAM_WORLD_AO_PREPASS] = "world_ao_prepass",
	[XGPU_STREAM_WORLD_AO_CASCADES] = "world_ao_cascades", [XGPU_STREAM_WORLD_AO_MESH] = "world_ao_mesh",
	[XGPU_STREAM_WORLD_AO_INSTANCES] = "world_ao_instances", [XGPU_STREAM_MARK_STRING] = "mark_string",
	[XGPU_STREAM_MARK_VIEW] = "mark_view", [XGPU_STREAM_MARK_OWNER] = "mark_owner",
	[XGPU_STREAM_DYNAMIC_LIGHTS_CHANGE] = "dynamic_lights_change",
	[XGPU_STREAM_WORLD_RT_KEYFRAMES] = "world_rt_keyframes",
	[XGPU_STREAM_PHOTO_MODE] = "photo_mode",
};

/* the frame just played (n) played again, its CPU time measured into cpu
(watched: the driver's calls too); nonzero if it was */
static int cpu_play(uint32_t n, int watched)
{
	frame_again(n);
	play_inexact = 1;
	inspect.frame = n;
	inspect.pixels_wanted = 0;
	inspect.ids_wanted = 0;
	inspect.cost_wanted = 0;
	inspect.cost_active = 0;
	inspect.skip_from = inspect.skip_to = 0;
	inspect.skip_pass = UINT32_MAX;
	cpu.watched = watched;
	cpu.ended = 0;
	cpu.wanted = 1;
	cpu.forcing = 1;
	play_again_here = 1;
	play_to(recording.frames[n].end);
	sync_all();
	play_again_here = 0;
	cpu.forcing = 0;
	cpu.wanted = 0;
	inspect.frame = UINT32_MAX;
	return cpu.ended && !cpu.active;
}

/* the clock's own cost (the ticks between two reads, the least of many) */
static uint64_t clock_cost(void)
{
	uint64_t least = UINT64_MAX;
	uint32_t round, index;

	for (round = 0; round < 64; round++)
	{
		uint64_t start = host_render_replay_ticks(), end;

		for (index = 0; index < 64; index++)
			host_render_replay_ticks();
		end = host_render_replay_ticks();
		if ((end - start) / 65 < least)
			least = (end - start) / 65;
	}
	return least;
}

/* a measure's repeats: the median of count values (each per_ms ticks a
millisecond) printed as name ("ms") and its spread (name's "spread", or
"<name>_spread") */
static double ticks_median(const uint64_t *values, uint32_t count, uint32_t stride, double per_ms, double *spread,
	double *column)
{
	uint32_t index;

	for (index = 0; index < count; index++)
		column[index] = (double)values[(size_t)index * stride] / per_ms;
	return median_of(column, count, spread);
}

/* the CPU's figures of frame n (its draws' passes draw_pass, of the frame's
pass_count), the median of repeats plays (and repeats more watched), into
text as "cpu"; NULL, or the reason not */
static const char *cost_cpu(struct text *text, uint32_t n, uint32_t repeats, const uint32_t *draw_pass, uint32_t draws,
	uint32_t pass_count)
{
	uint32_t kinds = platform->calls_watch && platform->call_kinds <= CPU_KINDS_MOST ? platform->call_kinds : 0;
	uint32_t index, repeat, kind, stride = kinds + 1, type, calls_total = 0, first;
	size_t frame_values = (size_t)repeats;
	uint64_t *draw_ticks = NULL, *draw_own = NULL, *draw_driver = NULL, *draw_counts = NULL, *frame = NULL;
	uint64_t *type_ticks = NULL, *type_driver = NULL, *kind_ticks = NULL, *kind_counts = NULL, *pass_ticks = NULL;
	uint64_t *pass_driver = NULL;
	uint32_t type_count[XGPU_STREAM_RECORD_TYPES];
	double *column = NULL, per_ms, spread, started_seconds, ms, driver_ms, sum = 0.0;
	uint64_t started_ticks;
	const char *error = NULL;
	/* (each play's: all its records, its wall time, after its last draw,
	the driver's in the watched, all its records in the watched) */
	enum { FRAME_RECORDS, FRAME_WALL, FRAME_AFTER, FRAME_DRIVER, FRAME_AFTER_DRIVER, FRAME_WATCHED, FRAME_FIELDS };

	cpu.draw_capacity = draws;
	cpu.draw_ticks = calloc(draws ? draws : 1, sizeof(*cpu.draw_ticks));
	cpu.draw_own = calloc(draws ? draws : 1, sizeof(*cpu.draw_own));
	cpu.draw_driver = calloc(draws ? draws : 1, sizeof(*cpu.draw_driver));
	cpu.draw_counts = calloc((size_t)(draws ? draws : 1) * (CPU_KINDS_MOST + 1), sizeof(*cpu.draw_counts));
	draw_ticks = calloc((size_t)(draws ? draws : 1) * repeats, sizeof(*draw_ticks));
	draw_own = calloc((size_t)(draws ? draws : 1) * repeats, sizeof(*draw_own));
	draw_driver = calloc((size_t)(draws ? draws : 1) * repeats, sizeof(*draw_driver));
	draw_counts = calloc((size_t)(draws ? draws : 1) * stride, sizeof(*draw_counts));
	frame = calloc(frame_values * FRAME_FIELDS, sizeof(*frame));
	type_ticks = calloc((size_t)XGPU_STREAM_RECORD_TYPES * repeats, sizeof(*type_ticks));
	type_driver = calloc((size_t)XGPU_STREAM_RECORD_TYPES * repeats, sizeof(*type_driver));
	kind_ticks = calloc((size_t)stride * repeats, sizeof(*kind_ticks));
	kind_counts = calloc(stride, sizeof(*kind_counts));
	pass_ticks = calloc((size_t)(pass_count + 1) * repeats, sizeof(*pass_ticks));
	pass_driver = calloc((size_t)(pass_count + 1) * repeats, sizeof(*pass_driver));
	column = malloc(sizeof(*column) * (repeats + 1));
	if (!cpu.draw_ticks || !cpu.draw_own || !cpu.draw_driver || !cpu.draw_counts || !draw_ticks || !draw_own ||
		!draw_driver || !draw_counts || !frame || !type_ticks || !type_driver || !kind_ticks || !kind_counts ||
		!pass_ticks || !pass_driver || !column)
	{
		error = "out of memory";
		goto done;
	}
	memset(type_count, 0, sizeof(type_count));
	cpu.clock_ticks = clock_cost();
	started_ticks = host_render_replay_ticks();
	started_seconds = seconds_now();
	/* (one of each first, not counted: what the first play made again,
	once) */
	if (!cpu_play(n, 0) || (kinds && !cpu_play(n, 1)))
	{
		error = ring->error ? "the stream stopped" : "the frame's CPU time was not measured";
		goto done;
	}
	for (repeat = 0; repeat < repeats; repeat++)
	{
		uint64_t *values = frame + (size_t)repeat * FRAME_FIELDS;

		/* (in turn, plain and watched, so that a drift of the clocks
		cancels) */
		if (!cpu_play(n, 0))
		{
			error = ring->error ? "the stream stopped" : "the frame's CPU time was not measured";
			goto done;
		}
		values[FRAME_RECORDS] = cpu.records_ticks;
		values[FRAME_WALL] = cpu.frame_end - cpu.frame_start;
		values[FRAME_AFTER] = cpu.after_ticks;
		for (index = 0; index < draws; index++)
		{
			draw_ticks[(size_t)index * repeats + repeat] = cpu.draw_ticks[index];
			draw_own[(size_t)index * repeats + repeat] = cpu.draw_own[index];
			if (draw_pass[index] < pass_count)
				pass_ticks[(size_t)draw_pass[index] * repeats + repeat] += cpu.draw_ticks[index];
			else
				pass_ticks[(size_t)pass_count * repeats + repeat] += cpu.draw_ticks[index];
		}
		for (type = 0; type < XGPU_STREAM_RECORD_TYPES; type++)
		{
			type_ticks[(size_t)type * repeats + repeat] = cpu.type_ticks[type];
			type_count[type] = cpu.type_count[type];
		}
		if (!kinds)
			continue;
		if (!cpu_play(n, 1))
		{
			error = ring->error ? "the stream stopped" : "the frame's CPU time was not measured";
			goto done;
		}
		/* (each call's time less the clock's own) */
		for (kind = 0; kind <= kinds; kind++)
		{
			uint64_t own = cpu.counts[kind] * cpu.clock_ticks;

			kind_ticks[(size_t)kind * repeats + repeat] = cpu.ticks[kind] > own ? cpu.ticks[kind] - own : 0;
			kind_counts[kind] = cpu.counts[kind];
		}
		values[FRAME_DRIVER] = kind_ticks[(size_t)kinds * repeats + repeat];
		values[FRAME_WATCHED] = cpu.records_ticks;
		values[FRAME_AFTER_DRIVER] = cpu.after_driver;
		for (index = 0; index < draws; index++)
		{
			uint64_t calls = cpu.draw_counts[(size_t)index * (CPU_KINDS_MOST + 1) + kinds], own = calls * cpu.clock_ticks;
			uint64_t driver = cpu.draw_driver[index] > own ? cpu.draw_driver[index] - own : 0;

			draw_driver[(size_t)index * repeats + repeat] = driver;
			for (kind = 0; kind <= kinds; kind++)
				draw_counts[(size_t)index * stride + kind] = cpu.draw_counts[(size_t)index * (CPU_KINDS_MOST + 1) + kind];
			if (draw_pass[index] < pass_count)
				pass_driver[(size_t)draw_pass[index] * repeats + repeat] += driver;
			else
				pass_driver[(size_t)pass_count * repeats + repeat] += driver;
		}
		for (type = 0; type < XGPU_STREAM_RECORD_TYPES; type++)
			type_driver[(size_t)type * repeats + repeat] = cpu.type_driver[type];
	}
	per_ms = (double)(host_render_replay_ticks() - started_ticks) / ((seconds_now() - started_seconds) * 1000.0);
	if (!(per_ms > 0.0))
	{
		error = "the CPU's clock did not run";
		goto done;
	}

	/* the figures */
	ms = ticks_median(frame + FRAME_RECORDS, repeats, FRAME_FIELDS, per_ms, &spread, column);
	text_printf(text, ",\"cpu\":{\"repeats\":%u,\"clock_ns\":%.2f,\"ticks_per_ms\":%.1f,\"frame_ms\":%.4f,"
		"\"frame_spread\":%.4f", repeats, (double)cpu.clock_ticks / per_ms * 1.0e6, per_ms, ms, spread);
	ms = ticks_median(frame + FRAME_WALL, repeats, FRAME_FIELDS, per_ms, &spread, column);
	text_printf(text, ",\"wall_ms\":%.4f", ms);
	ms = ticks_median(frame + FRAME_AFTER, repeats, FRAME_FIELDS, per_ms, &spread, column);
	text_printf(text, ",\"after_ms\":%.4f", ms);
	if (kinds)
	{
		ms = ticks_median(frame + FRAME_DRIVER, repeats, FRAME_FIELDS, per_ms, &spread, column);
		text_printf(text, ",\"driver_ms\":%.4f,\"driver_spread\":%.4f,\"calls\":%llu", ms, spread,
			(unsigned long long)kind_counts[kinds]);
		ms = ticks_median(frame + FRAME_AFTER_DRIVER, repeats, FRAME_FIELDS, per_ms, &spread, column);
		text_printf(text, ",\"after_driver_ms\":%.4f", ms);
		ms = ticks_median(frame + FRAME_WATCHED, repeats, FRAME_FIELDS, per_ms, &spread, column);
		text_printf(text, ",\"watched_ms\":%.4f", ms);
		TEXT(text, ",\"kinds\":[");
		for (kind = 0, first = 1; kind < kinds; kind++)
		{
			if (!kind_counts[kind])
				continue;
			ms = ticks_median(kind_ticks + (size_t)kind * repeats, repeats, 1, per_ms, &spread, column);
			text_printf(text, "%s{\"kind\":", first ? "" : ",");
			text_string(text, platform->call_kind_names[kind]);
			text_printf(text, ",\"calls\":%llu,\"ms\":%.4f,\"spread\":%.4f}", (unsigned long long)kind_counts[kind], ms,
				spread);
			first = 0;
		}
		TEXT(text, "]");
	}
	TEXT(text, ",\"records\":[");
	for (type = 0, first = 1; type < XGPU_STREAM_RECORD_TYPES; type++)
	{
		if (!type_count[type])
			continue;
		ms = ticks_median(type_ticks + (size_t)type * repeats, repeats, 1, per_ms, &spread, column);
		text_printf(text, "%s{\"type\":", first ? "" : ",");
		text_string(text, record_type_names[type] ? record_type_names[type] : "other");
		text_printf(text, ",\"count\":%u,\"ms\":%.4f,\"spread\":%.4f", type_count[type], ms, spread);
		if (kinds)
		{
			driver_ms = ticks_median(type_driver + (size_t)type * repeats, repeats, 1, per_ms, &spread, column);
			text_printf(text, ",\"driver_ms\":%.4f", driver_ms);
		}
		TEXT(text, "}");
		first = 0;
	}
	TEXT(text, "],\"passes\":[");
	for (index = 0; index <= pass_count; index++)
	{
		uint32_t count = 0, draw;
		uint64_t calls = 0;

		for (draw = 0; draw < draws; draw++)
		{
			if (index < pass_count ? draw_pass[draw] == index : draw_pass[draw] >= pass_count)
			{
				count++;
				calls += draw_counts[(size_t)draw * stride + kinds];
			}
		}
		if (index == pass_count && !count)
			break;
		ms = ticks_median(pass_ticks + (size_t)index * repeats, repeats, 1, per_ms, &spread, column);
		text_printf(text, "%s{\"i\":", index ? "," : "");
		if (index < pass_count)
			text_printf(text, "%u", index);
		else
			TEXT(text, "null");
		text_printf(text, ",\"draws\":%u,\"ms\":%.4f,\"spread\":%.4f", count, ms, spread);
		if (kinds)
		{
			driver_ms = ticks_median(pass_driver + (size_t)index * repeats, repeats, 1, per_ms, &spread, column);
			text_printf(text, ",\"driver_ms\":%.4f,\"calls\":%llu", driver_ms, (unsigned long long)calls);
		}
		TEXT(text, "}");
	}
	TEXT(text, "],\"draws\":[");
	for (index = 0; index < draws; index++)
	{
		double own_ms, own_spread;

		ms = ticks_median(draw_ticks + (size_t)index * repeats, repeats, 1, per_ms, &spread, column);
		own_ms = ticks_median(draw_own + (size_t)index * repeats, repeats, 1, per_ms, &own_spread, column);
		sum += ms;
		text_printf(text, "%s{\"i\":%u,\"pass\":", index ? "," : "", index);
		if (draw_pass[index] < pass_count)
			text_printf(text, "%u", draw_pass[index]);
		else
			TEXT(text, "null");
		text_printf(text, ",\"ms\":%.4f,\"spread\":%.4f,\"own_ms\":%.4f", ms, spread, own_ms);
		if (kinds)
		{
			driver_ms = ticks_median(draw_driver + (size_t)index * repeats, repeats, 1, per_ms, &spread, column);
			text_printf(text, ",\"driver_ms\":%.4f,\"driver_spread\":%.4f,\"calls\":{", driver_ms, spread);
			for (kind = 0, first = 1; kind < kinds; kind++)
			{
				uint64_t count = draw_counts[(size_t)index * stride + kind];

				if (!count)
					continue;
				text_printf(text, "%s", first ? "" : ",");
				text_string(text, platform->call_kind_names[kind]);
				text_printf(text, ":%llu", (unsigned long long)count);
				first = 0;
			}
			TEXT(text, "}");
		}
		TEXT(text, "}");
		calls_total += (uint32_t)(kinds ? draw_counts[(size_t)index * stride + kinds] : 0);
	}
	text_printf(text, "],\"draws_ms\":%.4f", sum);
	if (kinds)
		text_printf(text, ",\"draws_calls\":%u", calls_total);
	TEXT(text, "}");
done:
	free(cpu.draw_ticks);
	free(cpu.draw_own);
	free(cpu.draw_driver);
	free(cpu.draw_counts);
	cpu.draw_ticks = cpu.draw_own = cpu.draw_driver = cpu.draw_counts = NULL;
	cpu.draw_capacity = 0;
	free(draw_ticks);
	free(draw_own);
	free(draw_driver);
	free(draw_counts);
	free(frame);
	free(type_ticks);
	free(type_driver);
	free(kind_ticks);
	free(kind_counts);
	free(pass_ticks);
	free(pass_driver);
	free(column);
	return error;
}

static void serve_cost(struct text *text, const struct request *request)
{
	double number, repeats_asked = 5, started = seconds_now(), spread;
	struct host_render_replay_cost cost;
	struct cost_whole before = { NULL, 0, 0, 0.0 }, after = { NULL, 0, 0, 0.0 }, layout = { NULL, 0, 0, 0.0 };
	struct cost_entry *entries = NULL;
	uint32_t n, repeats, draws, entry_count = 0, wanted_count = 0, index, repeat, pass_count = 0, *draw_pass = NULL;
	uint32_t full_count = 0, batch, plays = 0, different = 0;
	double *full = NULL, *pass_ms = NULL, *entry_cost = NULL, *draw_own = NULL, *column = NULL;
	const char *error = NULL, *method, *note;
	int subtract, all = request_true(request, "all"), exact = -1;
	unsigned char *reference = NULL;
	uint32_t reference_width = 0, reference_height = 0;

	if (!request_number(request, "n", &number) || number < 0)
	{
		reply_error(text, "no frame (n)");
		return;
	}
	n = (uint32_t)number;
	if (!platform->cost_begin || !platform->cost_end)
	{
		reply_error(text, "this backend has no GPU timing");
		return;
	}
	if (n >= recording.frame_count)
	{
		reply_error(text, "no such frame");
		return;
	}
	request_number(request, "repeats", &repeats_asked);
	repeats = repeats_asked < 1 ? 1 : repeats_asked > COST_REPEATS_MOST ? COST_REPEATS_MOST : (uint32_t)repeats_asked;
	draws = recording.frames[n].draws;
	if (request_find(request, "draws") >= 0)
	{
		for (index = 0; index < (uint32_t)request->number_count; index++)
		{
			if (request->numbers[index] < 0 || request->numbers[index] >= draws)
			{
				reply_error(text, "no such draw");
				return;
			}
		}
	}
	/* (played exactly first, unless it was the frame last played: its
	picture the one the plays again are checked against) */
	if (!(play.frame == n + 1 && next_record == recording.frames[n].end && play.index == recording.frames[n].end))
	{
		if ((error = frame_play_as(n, 0, 1, 1)))
		{
			reply_error(text, error);
			return;
		}
	}
	if (kept.frame == n && kept.pixels)
	{
		reference = kept.pixels;
		reference_width = kept.width;
		reference_height = kept.height;
	}
	/* (the GPU's clocks up and the pipelines made: plays not counted; one
	checked against the frame's picture, its read a pass of its own) */
	for (index = 0; index < COST_WARMUPS + (reference != NULL); index++)
	{
		int check = reference && index == COST_WARMUPS;

		if (!cost_play(n, NULL, check, &cost))
		{
			error = ring->error ? "the stream stopped" : "the frame was not timed";
			goto failed;
		}
		if (check)
		{
			exact = inspect.pixels && inspect.width == reference_width && inspect.height == reference_height &&
				!memcmp(inspect.pixels, reference, (size_t)reference_width * reference_height * 4);
			free(inspect.pixels);
			inspect.pixels = NULL;
			if (!cost_play(n, NULL, 0, &cost))
			{
				error = ring->error ? "the stream stopped" : "the frame was not timed";
				goto failed;
			}
		}
	}
	method = cost.draw_ms ? cost.draw_method : "subtract";
	if (request_string(request, "method"))
	{
		method = request_string(request, "method");
		if (strcmp(method, "subtract") && (!cost.draw_ms || strcmp(method, cost.draw_method)))
		{
			error = "this backend has no such method";
			goto failed;
		}
	}
	subtract = !strcmp(method, "subtract");
	note = cost.note;
	/* (each draw's pass, the whole's: the time from it on, and the groups) */
	pass_count = cost.pass_count;
	if (!cost_whole_keep(&layout, &cost) || !(draw_pass = malloc(sizeof(*draw_pass) * (draws ? draws : 1))))
	{
		error = "out of memory";
		goto failed;
	}
	for (index = 0; index < draws; index++)
		draw_pass[index] = index < cost.draw_count ? cost.draw_pass[index] : UINT32_MAX;
	skip_draw_pass = draw_pass;
	skip_draw_count = draws;
	/* what is left out in turn: the draws asked for (or all), then, with
	all, each pass's draws together */
	wanted_count = all ? draws : request_find(request, "draws") >= 0 ? (uint32_t)request->number_count : 0;
	if (!(entries = malloc(sizeof(*entries) * (wanted_count + pass_count + 1))))
	{
		error = "out of memory";
		goto failed;
	}
	for (index = 0; index < wanted_count; index++)
	{
		entries[entry_count].draw = all ? index : (uint32_t)request->numbers[index];
		entries[entry_count].pass = draw_pass[entries[entry_count].draw];
		entries[entry_count++].group = 0;
	}
	if (subtract && all)
	{
		for (index = 0; index < pass_count; index++)
		{
			uint32_t draw;

			for (draw = 0; draw < draws && draw_pass[draw] != index; draw++)
				;
			if (draw == draws)
				continue;
			entries[entry_count].draw = UINT32_MAX;
			entries[entry_count].pass = index;
			entries[entry_count++].group = 1;
		}
	}
	if (!subtract)
		entry_count = 0;
	batch = (entry_count + COST_BATCH - 1) / COST_BATCH;
	full = calloc((size_t)repeats * (batch + 1), sizeof(*full));
	pass_ms = calloc((size_t)repeats * (batch + 1) * (pass_count ? pass_count : 1), sizeof(*pass_ms));
	entry_cost = calloc((size_t)repeats * (entry_count ? entry_count : 1), sizeof(*entry_cost));
	draw_own = !subtract ? calloc((size_t)repeats * (draws ? draws : 1), sizeof(*draw_own)) : NULL;
	column = malloc(sizeof(*column) * ((size_t)repeats * (batch + 1) + draws + 1));
	if (!full || !pass_ms || !entry_cost || (!subtract && !draw_own) || !column)
	{
		error = "out of memory";
		goto failed;
	}
	for (repeat = 0; repeat < repeats; repeat++)
	{
		uint32_t chunk;

		for (chunk = 0; chunk <= batch; chunk++)
		{
			uint32_t at = chunk * COST_BATCH, end = at + COST_BATCH < entry_count ? at + COST_BATCH : entry_count, k;

			if (!cost_play(n, NULL, 0, &cost) || !cost_whole_keep(&after, &cost))
			{
				error = ring->error ? "the stream stopped" : "the frame was not timed";
				goto failed;
			}
			plays++;
			full[full_count] = cost.frame_ms;
			if (cost.pass_count == pass_count)
			{
				for (index = 0; index < pass_count; index++)
					pass_ms[(size_t)full_count * pass_count + index] = cost.passes[index].ms;
			}
			else
			{
				/* (a whole of another layout of passes: its passes not counted) */
				for (index = 0; index < pass_count; index++)
					pass_ms[(size_t)full_count * pass_count + index] = -1.0;
				different++;
			}
			full_count++;
			if (!subtract)
			{
				for (index = 0; index < draws && index < cost.draw_count; index++)
					draw_own[(size_t)repeat * draws + index] = cost.draw_ms[index];
				continue;
			}
			/* (the batch before it: each left out's time from its pass on,
			subtracted from the mean of the wholes' about it) */
			if (chunk > 0)
			{
				for (k = at - COST_BATCH; k < at && k < entry_count; k++)
				{
					uint32_t pass = entries[k].pass;
					double whole = (cost_from_pass(before.passes, before.count, before.frame_ms, layout.passes, layout.count,
						pass) + cost_from_pass(after.passes, after.count, after.frame_ms, layout.passes, layout.count, pass)) * 0.5;

					entry_cost[(size_t)repeat * entry_count + k] = whole - entry_cost[(size_t)repeat * entry_count + k];
				}
			}
			{
				struct cost_whole swap = before;

				before = after;
				after = swap;
			}
			if (chunk == batch)
				break;
			for (k = at; k < end; k++)
			{
				if (!cost_play(n, &entries[k], 0, &cost))
				{
					error = ring->error ? "the stream stopped" : "the frame was not timed";
					goto failed;
				}
				plays++;
				entry_cost[(size_t)repeat * entry_count + k] = cost_from_pass(cost.passes, cost.pass_count, cost.frame_ms,
					layout.passes, layout.count, entries[k].pass);
			}
		}
	}
	{
		double frame_ms, sum = 0.0;
		uint32_t first = 1;

		memcpy(column, full, full_count * sizeof(*column));
		frame_ms = median_of(column, full_count, &spread);
		text_printf(text, "{\"ok\":true,\"n\":%u,\"method\":", n);
		text_string(text, method);
		text_printf(text, ",\"repeats\":%u,\"plays\":%u,\"frame_ms\":%.4f,\"frame_spread\":%.4f", repeats, plays,
			frame_ms, spread);
		if (exact >= 0)
			text_printf(text, ",\"repeat_exact\":%s", exact ? "true" : "false");
		TEXT(text, ",\"passes\":[");
		for (index = 0; index < pass_count; index++)
		{
			uint32_t r, count = 0, draw, k;
			double ms;

			for (r = 0; r < full_count; r++)
			{
				if (pass_ms[(size_t)r * pass_count + index] >= 0.0)
					column[count++] = pass_ms[(size_t)r * pass_count + index];
			}
			ms = median_of(column, count, &spread);
			for (count = 0, draw = 0; draw < draws; draw++)
				count += draw_pass[draw] == index;
			text_printf(text, "%s{\"i\":%u,\"kind\":", index ? "," : "", index);
			text_string(text, cost.passes && index < cost.pass_count && cost.passes[index].kind ? cost.passes[index].kind :
				"other");
			text_printf(text, ",\"width\":%u,\"height\":%u,\"draws\":%u,\"ms\":%.4f,\"spread\":%.4f",
				cost.passes && index < cost.pass_count ? cost.passes[index].width : 0,
				cost.passes && index < cost.pass_count ? cost.passes[index].height : 0, count, ms, spread);
			/* (its draws left out together; and its draws' own, summed) */
			for (k = 0; k < entry_count; k++)
			{
				if (entries[k].group && entries[k].pass == index)
				{
					double sum_draws = 0.0, own_spread;

					for (r = 0; r < repeats; r++)
						column[r] = entry_cost[(size_t)r * entry_count + k];
					ms = median_of(column, repeats, &spread);
					for (draw = 0; draw < entry_count; draw++)
					{
						if (!entries[draw].group && entries[draw].pass == index)
						{
							for (r = 0; r < repeats; r++)
								column[r] = entry_cost[(size_t)r * entry_count + draw];
							sum_draws += median_of(column, repeats, &own_spread);
						}
					}
					text_printf(text, ",\"draws_ms\":%.4f,\"draws_spread\":%.4f,\"draws_sum_ms\":%.4f", ms, spread, sum_draws);
				}
			}
			TEXT(text, "}");
		}
		TEXT(text, "],\"draws\":[");
		for (index = 0; index < entry_count; index++)
		{
			uint32_t r;
			double ms;

			if (entries[index].group)
				continue;
			for (r = 0; r < repeats; r++)
				column[r] = entry_cost[(size_t)r * entry_count + index];
			ms = median_of(column, repeats, &spread);
			sum += ms;
			text_printf(text, "%s{\"i\":%u,\"pass\":", first ? "" : ",", entries[index].draw);
			first = 0;
			if (entries[index].pass == UINT32_MAX)
				TEXT(text, "null");
			else
				text_printf(text, "%u", entries[index].pass);
			text_printf(text, ",\"ms\":%.4f,\"spread\":%.4f}", ms, spread);
		}
		if (!subtract)
		{
			for (index = 0; index < draws; index++)
			{
				uint32_t r, w;
				double ms;

				for (w = 0; w < wanted_count && !all && (uint32_t)request->numbers[w] != index; w++)
					;
				if (!all && w == wanted_count)
					continue;
				for (r = 0; r < repeats; r++)
					column[r] = draw_own[(size_t)r * draws + index];
				ms = median_of(column, repeats, &spread);
				sum += ms;
				text_printf(text, "%s{\"i\":%u,\"pass\":", first ? "" : ",", index);
				first = 0;
				if (draw_pass[index] == UINT32_MAX)
					TEXT(text, "null");
				else
					text_printf(text, "%u", draw_pass[index]);
				text_printf(text, ",\"ms\":%.4f,\"spread\":%.4f}", ms, spread);
			}
		}
		text_printf(text, "],\"draws_ms\":%.4f,\"frame_draws\":%u", sum, draws);
		if (different)
			text_printf(text, ",\"passes_differed\":%u", different);
		if (note)
		{
			TEXT(text, ",\"note\":");
			text_string(text, note);
		}
		/* (the CPU's time too) */
		if (request_true(request, "cpu") && (error = cost_cpu(text, n, repeats, draw_pass, draws, pass_count)))
			goto failed;
		text_printf(text, ",\"seconds\":%.2f}", seconds_now() - started);
	}
failed:
	skip_draw_pass = NULL;
	skip_draw_count = 0;
	free(entries);
	free(full);
	free(pass_ms);
	free(entry_cost);
	free(draw_own);
	free(column);
	free(draw_pass);
	free(before.passes);
	free(after.passes);
	free(layout.passes);
	if (error)
		reply_error(text, error);
}

/* a line of file into *line (grown as needed, *capacity its size), its
newline kept; 0 at the end (getline's, which Windows's C runtime has not) */
static int line_read(char **line, size_t *capacity, FILE *file)
{
	size_t used = 0;

	for (;;)
	{
		if (*capacity - used < 2)
		{
			size_t grown = *capacity ? *capacity * 2 : 4096;
			char *bigger = realloc(*line, grown);

			if (!bigger)
				return 0;
			*line = bigger;
			*capacity = grown;
		}
		if (!fgets(*line + used, (int)(*capacity - used), file))
			return used > 0;
		used += strlen(*line + used);
		if (used && (*line)[used - 1] == '\n')
			return 1;
	}
}

static int serve(void)
{
	char *line = NULL;
	size_t capacity = 0;
	struct text reply = { NULL, 0, 0 };
	struct request *request = malloc(sizeof(*request));

	if (!request)
		return 2;
	if (getenv("HALO_REPLAY_SEEK_SKIPS") && *getenv("HALO_REPLAY_SEEK_SKIPS"))
		seek_skips = atoi(getenv("HALO_REPLAY_SEEK_SKIPS")) != 0;
#ifdef _WIN32
	host_render_replay_binary_output();
#endif
	fprintf(stderr, "halo_replay: serving (%u frames)\n", recording.frame_count);
	while (line_read(&line, &capacity, stdin))
	{
		const char *command;

		reply.used = 0;
		if (*skip_space(line) == 0)
			continue;
		if (!request_parse(line, request) || !(command = request_string(request, "cmd")))
			reply_error(&reply, "not a request");
		else if (!strcmp(command, "info"))
			serve_info(&reply);
		else if (!strcmp(command, "frame"))
			serve_frame(&reply, request);
		else if (!strcmp(command, "draws"))
			serve_draws(&reply, request);
		else if (!strcmp(command, "pick"))
			serve_pick(&reply, request);
		else if (!strcmp(command, "thumbs"))
			serve_thumbs(&reply, request);
		else if (!strcmp(command, "cost"))
			serve_cost(&reply, request);
		else if (!strcmp(command, "hold"))
			serve_hold(&reply, request);
		else if (!strcmp(command, "reload"))
			serve_reload(&reply, request);
		else if (!strcmp(command, "rt_set"))
			serve_rt_set(&reply, request, 0);
		else if (!strcmp(command, "rt_reload"))
			serve_rt_set(&reply, request, 1);
		else if (!strcmp(command, "rt_mesh_swap"))
			serve_rt_mesh_swap(&reply, request);
		else if (!strcmp(command, "rt_frames"))
			serve_rt_frames(&reply, request);
		else if (!strcmp(command, "rt_view"))
			serve_rt_view(&reply, request);
		else if (!strcmp(command, "quit"))
			break;
		else
			reply_error(&reply, "unknown command");
		if (ring->error)
		{
			fprintf(stderr, "halo_replay: the stream stopped (error %u)\n", ring->error);
			reply_error(&reply, "the stream stopped");
		}
		else if (backend_failed())
		{
			char said[384];

			/* (its own reason: an image or buffer not made for want of
			memory, a pipeline not made, a pass that could not draw) */
			snprintf(said, sizeof(said), "the backend failed (%s): its pictures are wrong", backend_why);
			reply_error(&reply, said);
		}
		text_add(&reply, "\n", 1);
		fwrite(reply.data, 1, reply.used, stdout);
		fflush(stdout);
		if (ring->error || backend_failed())
			break;
	}
	free(line);
	free(reply.data);
	free(request);
	return 0;
}

/* ---------- main */

static void usage(void)
{
	fprintf(stderr, "usage: halo_replay <file> [--frames a-b] [--window] [--unpaced] [--shots dir] [--shot-frames list]\n"
		"\t[--loop N] [--hitch ms] [--quiet] [--verbose]\n"
		"       halo_replay <file> --serve\n"
		"       halo_replay --compare <shots> <shots>\n");
}

int host_render_replay_main(int argc, char *argv[], const struct host_render_replay_platform *given)
{
	const char *path = NULL, *frames = NULL;
	char shot_default[64];
	int index, serving = 0, status = 0;
	double started;

	platform = given;
	/* (lt2's bake sliced by work, not by the GPU's time: a replay draws the
	same frames the same, xgpu_vulkan_lt2_bake.c) */
	if (!getenv("HALO_LT2_BAKE_BY_WORK"))
	{
#ifdef _WIN32
		_putenv_s("HALO_LT2_BAKE_BY_WORK", "1");
#else
		setenv("HALO_LT2_BAKE_BY_WORK", "1", 0);
#endif
	}
	if (getenv("HALO_KERNEL_TIMES") && *getenv("HALO_KERNEL_TIMES"))
		host_kernel_times = atoi(getenv("HALO_KERNEL_TIMES"));
	if (argc == 4 && !strcmp(argv[1], "--compare"))
		return compare(argv[2], argv[3]);
	play.loops = 1;
	/* (1.5 refreshes at 120 Hz: a frame that misses one) */
	play.hitch_ms = 12.5;
	for (index = 1; index < argc; index++)
	{
		if (!strcmp(argv[index], "--frames") && index + 1 < argc)
			frames = argv[++index];
		else if (!strcmp(argv[index], "--window") && platform->window_supported)
			play.window = 1;
		else if (!strcmp(argv[index], "--unpaced"))
			play.unpaced = 1;
		else if (!strcmp(argv[index], "--shots") && index + 1 < argc)
			play.shots = argv[++index];
		else if (!strcmp(argv[index], "--shot-frames") && index + 1 < argc)
			play.shot_frames = argv[++index];
		else if (!strcmp(argv[index], "--loop") && index + 1 < argc)
			play.loops = (uint32_t)atoi(argv[++index]);
		else if (!strcmp(argv[index], "--hitch") && index + 1 < argc)
			play.hitch_ms = atof(argv[++index]);
		else if (!strcmp(argv[index], "--quiet"))
			play.quiet = 1;
		else if (!strcmp(argv[index], "--verbose"))
			host_render_replay_verbose = 1;
		else if (!strcmp(argv[index], "--serve"))
			serving = 1;
		else if (argv[index][0] != '-' && !path)
			path = argv[index];
		else
		{
			usage();
			return 2;
		}
	}
	if (!path || play.loops < 1 || (serving && (play.window || play.shots || frames || play.loops > 1)))
	{
		usage();
		return 2;
	}
	started = seconds_now();
	if (!recording_load(path) || !recording.frame_count)
	{
		fprintf(stderr, "halo_replay: no frames in %s\n", path);
		return 2;
	}
	fprintf(serving ? stderr : stdout, "%s: %u records, %u frames, %u chunks, %.1f MB of contents (read in %.2f s)\n",
		path, recording.record_count, recording.frame_count, recording.chunk_count, recording.content_bytes / 1048576.0,
		seconds_now() - started);
	play.first_frame = 0;
	play.last_frame = recording.frame_count - 1;
	if (frames)
	{
		char *end;

		play.first_frame = (uint32_t)strtoul(frames, &end, 10);
		play.last_frame = *end == '-' ? (uint32_t)strtoul(end + 1, NULL, 10) : play.first_frame;
	}
	if (play.last_frame >= recording.frame_count)
		play.last_frame = recording.frame_count - 1;
	if (play.first_frame > play.last_frame)
	{
		fprintf(stderr, "halo_replay: no frames %s (the recording has %u)\n", frames, recording.frame_count);
		return 2;
	}
	if (play.shots && !play.shot_frames)
	{
		snprintf(shot_default, sizeof(shot_default), "%u-%u", play.first_frame, play.last_frame);
		play.shot_frames = shot_default;
	}
	play.measuring = !serving;
	play.frames = calloc((size_t)play.loops * (play.last_frame - play.first_frame + 1), sizeof(*play.frames));
	if (!play.frames || !memory_make())
	{
		fprintf(stderr, "halo_replay: cannot reserve the guest's memory\n");
		return 2;
	}
	{
		/* (the size of the first target presented: the back buffer's) */
		uint32_t frame, width = 1280, height = 720;

		for (frame = 0; frame < recording.frame_count; frame++)
		{
			if (recording.frames[frame].width >= 320)
			{
				width = recording.frames[frame].width;
				height = recording.frames[frame].height;
				break;
			}
		}
		if (!platform->initialize(play.window, (int)width, (int)height))
		{
			fprintf(stderr, "halo_replay: no %s device\n", platform->backend);
			return 2;
		}
	}
	outer_install();
	host_render_record_set_restorer(restore);
	host_render_record_set_played(record_played);
	/* (the Screenshot key's pictures are the game's, not the replay's) */
	host_render_stream_set_screenshot_writer(NULL);
	/* (nor the frames' own GPU times: the recording's guest memory past
	the pipelines' states, an older one's, holds no table for them) */
	host_render_stream_gpu_frames(0);
	host_render_stream_set_gpu_frame_listener(replay_gpu_frame);

	/* the ring's header, as it was when the recording began */
	ring = host_pointer(recording.header.ring_address);
	pages_mark(recording.header.ring_address, sizeof(*ring), 0);
	memset(ring, 0, sizeof(*ring));
	ring->magic = recording.header.ring.magic;
	/* (a recording of the stream's 21 is a stream of 22 without marks) */
	ring->version = XGPU_STREAM_VERSION;
	ring->header_size = (uint32_t)sizeof(*ring);
	ring->buffer = recording.header.ring.buffer;
	ring->size = recording.header.ring.size;
	ring->frames_in_flight = recording.header.ring.frames_in_flight;
	ring->visibility = recording.header.ring.visibility;
	ring->pipelines = recording.header.ring.pipelines;
	ring->committed = ring->released = written = recording.records[0].position;
	ring->error = 0;
	if (host_render_stream_open(recording.header.ring_address))
	{
		fprintf(stderr, "halo_replay: the stream did not open\n");
		return 2;
	}
	started = seconds_now();
	if (serving)
	{
		status = serve();
	}
	else
	{
		/* (the guest's side on a thread of its own: the main thread keeps
		the window's events going) */
		pthread_t thread;

		if (pthread_create(&thread, NULL, play_loops, NULL))
			return 2;
		if (play.window && platform->pump)
		{
			struct timespec pause = { 0, 2000000 };

			while (!atomic_load(&played_all))
			{
				platform->pump();
				nanosleep(&pause, NULL);
			}
		}
		pthread_join(thread, NULL);
	}
	host_render_stream_close();
	if (platform->gpu_time_drain)
		platform->gpu_time_drain();
	host_render_stream_set_gpu_frame_listener(NULL);
	if (!serving)
	{
		double seconds = seconds_now() - started;
		uint32_t loop;

		for (loop = 0; loop < play.loops; loop++)
			report(loop, seconds);
		printf("replayed %u records x %u in %.2f s; %.1f MB of memory put back; %u records out of place\n",
			recording.frames[play.last_frame].end, play.loops, seconds, play.restored_bytes / 1048576.0, play.mismatches);
	}
	if (platform->shutdown)
		platform->shutdown();
	return status;
}
