/*
CHECKPOINT_HISTORY.C

Every campaign checkpoint kept, and CONTINUE FROM...'s list of them
(checkpoint_history.h, #1443): the label written beside the image
game_state.c copies, its screenshot, the level's oldest let go, the files
listed, pinned and asked for as a map starts.
*/

/* ---------- headers */

#include "cseries.h"
#include "cseries/errors.h"
#include "game/game.h"
#include "game/players.h"
#include "main/main.h"
#include "objects/objects.h"
#include "saved games/game_state.h"
#include "demo.h"
#include "network_coop.h"
#include "checkpoint_history.h"
#include "memory/zlib/zlib.h"

#include <string.h>
#include <stdlib.h>
#include <time.h>
#include <xtl.h>

/* (the frame's pixels read back: port/linux/src/d3d8_device.c) */
unsigned char *d3d8_back_buffer_read(unsigned long *width, unsigned long *height);
BOOL d3d8_back_buffer_thumbnail(unsigned char *rgb, unsigned long width, unsigned long height, unsigned long samples,
	volatile unsigned int *done);
/* (the build's words: port/linux/src/updater.c) */
void updater_build_text(char *text, size_t size);
/* (players.c) */
void network_player_detach_unit(long player_index);
/* (the menus' pictures' own maps: no checkpoint of theirs is the player's,
menu_pictures_render.c) */
int menu_pictures_preparing(void);
short main_get_solo_level_from_name(char const *name);
/* (cinematics.c) */
wchar_t const *cinematic_port_chapter_title(short title_index);
/* the C library's own allocations, not the game's (cseries.h's malloc):
the frame read back is the platform layer's, and the screenshot handed to
the menus' texture is let go by it (at the file's end) */
static void *checkpoint_platform_malloc(size_t size);
static void *checkpoint_platform_realloc(void *pointer, size_t size);
static void checkpoint_platform_free(void *pointer);
/* (the port's zlib's inflate, whose allocator is the C library's:
port/third_party/zlib/zlib_prefixed.h) */
int z_uncompress(unsigned char *destination, unsigned long *destination_size, const unsigned char *source,
	unsigned long source_size);

/* ---------- constants */

#define CHECKPOINT_FOLDER "checkpoints"
/* a screenshot not taken within this many frames is given up (no frame
drawn: a dedicated host, the null renderer) */
#define CHECKPOINT_SHOT_FRAMES 30
/* the kept image's deflate's level (6: about 1/70 of the image, some
50 ms for its 19 MB on the writer's thread) */
#define CHECKPOINT_PACK_LEVEL 6
/* the samples across each texel of the screenshot, each way */
#define CHECKPOINT_SHOT_SAMPLES 4
#define CHECKPOINT_SHOT_SIZE (CHECKPOINT_SHOT_WIDTH * CHECKPOINT_SHOT_HEIGHT * 3)

typedef char checkpoint_label_size_check[sizeof(struct checkpoint_label) == CHECKPOINT_LABEL_SIZE ? 1 : -1];
typedef char checkpoint_label_shot_check[offsetof(struct checkpoint_label, shot_width) == 0x294 ? 1 : -1];

/* ---------- globals */

static struct
{
	/* the next checkpoint is a load's own: not kept */
	boolean skip_next;
	/* the chapter title shown last, and at the last checkpoint */
	short title_index;
	short checkpoint_title_index;
	/* a screenshot asked for: the label it is written into, how many frames
	since */
	boolean shot_wanted;
	short shot_frames;
	char shot_base[CHECKPOINT_BASE_LENGTH];
	struct checkpoint_label shot_label;
	/* the screenshot begun on the host's thread (d3d8_back_buffer_thumbnail)
	and not taken yet: its pixels and done the host's till done is not 0;
	stale where a checkpoint or a map came since (its picture not theirs);
	sync where the host has no such thread (the frame read whole then) */
	boolean shot_pending, shot_stale, shot_sync;
	volatile unsigned int shot_done;
	/* CONTINUE FROM...'s choice, for the next game of its map */
	char request_base[CHECKPOINT_BASE_LENGTH];
	char request_map[64];
} checkpoint_history = { FALSE, NONE, NONE };

/* ---------- the label */

short checkpoint_label_check(
	struct checkpoint_label const *label,
	long size,
	unsigned int allocation_size_checksum)
{
	if (!label || size < (long)sizeof(*label) || memcmp(label->magic, CHECKPOINT_LABEL_MAGIC, sizeof(label->magic)) ||
		label->version != CHECKPOINT_LABEL_VERSION || label->level < 0 || label->level >= 10 ||
		label->difficulty < 0 || label->difficulty > 3 || !memchr(label->map_name, 0, sizeof(label->map_name)) ||
		(label->shot_width && (label->shot_width != CHECKPOINT_SHOT_WIDTH || label->shot_height != CHECKPOINT_SHOT_HEIGHT)))
	{
		return _checkpoint_unreadable;
	}
	if (label->allocation_size_checksum != allocation_size_checksum)
		return _checkpoint_other_build;
	return _checkpoint_available;
}

long checkpoint_history_prune_choose(
	struct checkpoint_label const *const *labels,
	long count,
	long keep,
	unsigned char *remove)
{
	long index, kept = 0, removed = 0;

	for (index = 0; index < count; index++)
	{
		remove[index] = FALSE;
		if (labels[index]->flags & FLAG(_checkpoint_label_pinned_bit))
			continue;
		if (kept < keep)
		{
			kept++;
			continue;
		}
		remove[index] = TRUE;
		removed++;
	}
	return removed;
}

/* ---------- the files */

/* the profile's checkpoints folder (an Xbox path, its separator at its
end): FALSE without a profile */
static boolean checkpoint_folder(
	char *folder,
	long size)
{
	char path[256];

	if (!game_state_port_coop_storage_file(path, CHECKPOINT_FOLDER))
		return FALSE;
	if (snprintf(folder, (size_t)size, "%s\\", path) >= size)
		return FALSE;
	return TRUE;
}

/* a map's short name: its scenario's last part (levels\a30\a30: a30) */
static char const *checkpoint_map_short_name(
	char const *map_name)
{
	char const *last = strrchr(map_name, '\\');

	return last ? last + 1 : map_name;
}

static boolean checkpoint_file_name(
	char *path,
	long size,
	char const *base,
	char const *extension)
{
	return snprintf(path, (size_t)size, "%s.%s", base, extension) < size;
}

/* a file's size, NONE if there is none */
static long checkpoint_file_size(
	char const *path)
{
	HANDLE file = CreateFileA(path, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
	unsigned long size;

	if (file == INVALID_HANDLE_VALUE)
		return NONE;
	size = GetFileSize(file, NULL);
	CloseHandle(file);
	return size == INVALID_FILE_SIZE ? NONE : (long)size;
}

static void checkpoint_files_delete(
	char const *base)
{
	static char const *const extensions[] = { "label", "bin", "homes", "battles" };
	char path[CHECKPOINT_BASE_LENGTH + 16];
	long index;

	for (index = 0; index < NUMBEROF(extensions); index++)
	{
		if (checkpoint_file_name(path, sizeof(path), base, extensions[index]))
			DeleteFileA(path);
	}
}

/* a label read (its head: no screenshot) and checked; the image's presence
too */
static short checkpoint_label_read(
	char const *base,
	struct checkpoint_label *label)
{
	char path[CHECKPOINT_BASE_LENGTH + 16];
	long size = 0;
	short availability;

	memset(label, 0, sizeof(*label));
	if (!checkpoint_file_name(path, sizeof(path), base, "label") ||
		!game_state_port_file_read_head(path, label, (long)sizeof(*label), &size))
	{
		return _checkpoint_unreadable;
	}
	label->map_name[sizeof(label->map_name) - 1] = 0;
	label->build[sizeof(label->build) - 1] = 0;
	availability = checkpoint_label_check(label, size, game_state_port_allocation_size_checksum());
	if (availability == _checkpoint_available)
	{
		unsigned char head[CHECKPOINT_PACKED_HEAD];
		unsigned long image_size = 0;
		long head_size = 0;

		/* (its packed file's head: of the label's image) */
		if (!checkpoint_file_name(path, sizeof(path), base, "bin") ||
			!game_state_port_file_read_head(path, head, (long)sizeof(head), &head_size) ||
			!checkpoint_image_packed_size(head, head_size, &image_size) || image_size != label->image_size)
		{
			availability = _checkpoint_image_missing;
		}
	}
	return availability;
}

/* ---------- the image's file */

static void checkpoint_put32(
	unsigned char *bytes,
	unsigned long value)
{
	bytes[0] = (unsigned char)value;
	bytes[1] = (unsigned char)(value >> 8);
	bytes[2] = (unsigned char)(value >> 16);
	bytes[3] = (unsigned char)(value >> 24);
}

static unsigned long checkpoint_get32(
	unsigned char const *bytes)
{
	return (unsigned long)bytes[0] | (unsigned long)bytes[1] << 8 | (unsigned long)bytes[2] << 16 |
		(unsigned long)bytes[3] << 24;
}

/* (the deflate's own allocations, on the writer's thread: the C
library's) */
static voidpf checkpoint_zalloc(
	voidpf opaque,
	uInt items,
	uInt size)
{
	void *pointer = checkpoint_platform_malloc((size_t)items * size);

	(void)opaque;
	if (pointer)
		memset(pointer, 0, (size_t)items * size);
	return pointer;
}

static void checkpoint_zfree(
	voidpf opaque,
	voidpf address)
{
	(void)opaque;
	checkpoint_platform_free(address);
}

void *checkpoint_image_pack(
	void const *image,
	unsigned long size,
	unsigned long *packed_size)
{
	z_stream stream;
	unsigned char *packed;
	unsigned long capacity = size / 16 + 4096;
	int result = Z_OK;

	*packed_size = 0;
	packed = checkpoint_platform_malloc(capacity);
	if (!packed)
		return NULL;
	memset(&stream, 0, sizeof(stream));
	stream.zalloc = checkpoint_zalloc;
	stream.zfree = checkpoint_zfree;
	if (deflateInit(&stream, CHECKPOINT_PACK_LEVEL) != Z_OK)
	{
		checkpoint_platform_free(packed);
		return NULL;
	}
	stream.next_in = (Bytef *)image;
	stream.avail_in = (uInt)size;
	stream.next_out = packed + CHECKPOINT_PACKED_HEAD;
	stream.avail_out = (uInt)(capacity - CHECKPOINT_PACKED_HEAD);
	while (result == Z_OK)
	{
		/* (out of room: twice as much) */
		if (!stream.avail_out)
		{
			unsigned char *larger = checkpoint_platform_realloc(packed, capacity * 2);

			if (!larger)
				break;
			packed = larger;
			stream.next_out = packed + CHECKPOINT_PACKED_HEAD + stream.total_out;
			stream.avail_out = (uInt)(capacity * 2 - CHECKPOINT_PACKED_HEAD - stream.total_out);
			capacity *= 2;
		}
		result = deflate(&stream, Z_FINISH);
	}
	deflateEnd(&stream);
	if (result != Z_STREAM_END)
	{
		checkpoint_platform_free(packed);
		return NULL;
	}
	memcpy(packed, CHECKPOINT_PACKED_MAGIC, 4);
	checkpoint_put32(packed + 4, size);
	checkpoint_put32(packed + 8, stream.total_out);
	*packed_size = CHECKPOINT_PACKED_HEAD + stream.total_out;
	return packed;
}

boolean checkpoint_image_packed_size(
	void const *head,
	long head_size,
	unsigned long *image_size)
{
	unsigned char const *bytes = head;

	*image_size = 0;
	if (!head || head_size < CHECKPOINT_PACKED_HEAD || memcmp(bytes, CHECKPOINT_PACKED_MAGIC, 4))
		return FALSE;
	*image_size = checkpoint_get32(bytes + 4);
	return *image_size != 0;
}

boolean checkpoint_image_unpack(
	void const *file,
	long file_size,
	void *image,
	unsigned long image_size)
{
	unsigned char const *bytes = file;
	unsigned long packed, unpacked = image_size, size;

	if (!checkpoint_image_packed_size(file, file_size, &size) || size != image_size)
		return FALSE;
	packed = checkpoint_get32(bytes + 8);
	if (packed > (unsigned long)file_size - CHECKPOINT_PACKED_HEAD)
		return FALSE;
	return z_uncompress(image, &unpacked, bytes + CHECKPOINT_PACKED_HEAD, packed) == 0 && unpacked == image_size;
}

/* the folder's labels whose names match pattern ("a30_*.label"): their
bases, at most maximum; how many */
static long checkpoint_bases(
	char const *folder,
	char const *pattern,
	char (*bases)[CHECKPOINT_BASE_LENGTH],
	long maximum)
{
	char search[CHECKPOINT_BASE_LENGTH + 32];
	WIN32_FIND_DATAA data;
	HANDLE find;
	long count = 0;

	if (snprintf(search, sizeof(search), "%s%s", folder, pattern) >= (int)sizeof(search))
		return 0;
	find = FindFirstFileA(search, &data);
	if (find == INVALID_HANDLE_VALUE)
		return 0;
	do
	{
		char name[sizeof(data.cFileName) + 1];
		size_t length;

		if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
			continue;
		memcpy(name, data.cFileName, sizeof(data.cFileName));
		name[sizeof(data.cFileName)] = 0;
		length = strlen(name);
		if (length <= 6 || strcmp(name + length - 6, ".label"))
			continue;
		name[length - 6] = 0;
		if (count < maximum &&
			snprintf(bases[count], CHECKPOINT_BASE_LENGTH, "%s%s", folder, name) < CHECKPOINT_BASE_LENGTH)
		{
			count++;
		}
	} while (FindNextFileA(find, &data));
	CloseHandle(find);
	return count;
}

/* newest first: by the time saved, then the tick */
static int checkpoint_entry_newer(
	struct checkpoint_label const *a,
	struct checkpoint_label const *b)
{
	if (a->saved_time != b->saved_time)
		return a->saved_time > b->saved_time ? -1 : 1;
	if (a->tick != b->tick)
		return a->tick > b->tick ? -1 : 1;
	return 0;
}

static int checkpoint_entry_compare(
	void const *a,
	void const *b)
{
	struct checkpoint_entry const *first = a, *second = b;

	if (first->label.level != second->label.level)
		return first->label.level - second->label.level;
	return checkpoint_entry_newer(&first->label, &second->label);
}

/* ---------- keeping */

boolean checkpoint_history_wanted(
	char const *map_name,
	boolean *coop,
	char *base)
{
	char folder[CHECKPOINT_BASE_LENGTH];
	time_t now = time(NULL);
	struct tm const *moment;
	char short_name[32];

	if (checkpoint_history.skip_next)
	{
		checkpoint_history.skip_next = FALSE;
		return FALSE;
	}
	if (demo_playing() || menu_pictures_preparing() || main_get_solo_level_from_name(map_name) == NONE)
		return FALSE;
	if (game_connection() == _game_connection_network_server && network_coop_active())
		*coop = TRUE;
	else if (game_connection() == _game_connection_local && player_spawn_count == 1)
		*coop = FALSE;
	else
		return FALSE;
	if (!checkpoint_folder(folder, sizeof(folder)))
		return FALSE;
	/* (the folder made the first time: the profile's own is there) */
	folder[strlen(folder) - 1] = 0;
	CreateDirectoryA(folder, NULL);
	strcat(folder, "\\");
	moment = localtime(&now);
	snprintf(short_name, sizeof(short_name), "%s", checkpoint_map_short_name(map_name));
	if (!moment || snprintf(base, CHECKPOINT_BASE_LENGTH, "%s%s_%04d%02d%02d_%02d%02d%02d_%ld", folder, short_name,
		moment->tm_year + 1900, moment->tm_mon + 1, moment->tm_mday, moment->tm_hour, moment->tm_min, moment->tm_sec,
		(long)game_time_get()) >= CHECKPOINT_BASE_LENGTH)
	{
		return FALSE;
	}
	return TRUE;
}

void checkpoint_history_skip_next(
	void)
{
	checkpoint_history.skip_next = TRUE;
}

/* UTF-16 from the game's wide words, ended and cut to size */
static void checkpoint_wide_copy(
	unsigned short *out,
	wchar_t const *in,
	long size)
{
	long index;

	for (index = 0; index < size - 1 && in && in[index]; index++)
		out[index] = (unsigned short)in[index];
	out[index] = 0;
}

/* a chapter title's words on one line: its lines, each trimmed, between
": " */
static void checkpoint_chapter_words(
	unsigned short *out,
	wchar_t const *in,
	long size)
{
	long length = 0;
	boolean line_pending = FALSE;

	out[0] = 0;
	for (; in && *in && length < size - 1; in++)
	{
		wchar_t c = *in;

		if (c == '\r' || c == '\n')
		{
			line_pending = length > 0;
			continue;
		}
		if (c < ' ' || (c == ' ' && (length == 0 || out[length - 1] == ' ')))
			continue;
		if (line_pending)
		{
			while (length > 0 && out[length - 1] == ' ')
				length--;
			if (length + 2 >= size - 1)
				break;
			out[length++] = ':';
			out[length++] = ' ';
			line_pending = FALSE;
		}
		out[length++] = (unsigned short)c;
	}
	while (length > 0 && out[length - 1] == ' ')
		length--;
	out[length] = 0;
}

/* the level's kept checkpoints past the last CHECKPOINT_HISTORY_KEPT_PER_LEVEL,
not pinned, let go */
static void checkpoint_history_prune(
	char const *map_name)
{
	static char bases[CHECKPOINT_HISTORY_MAXIMUM][CHECKPOINT_BASE_LENGTH];
	static struct checkpoint_entry entries[CHECKPOINT_HISTORY_MAXIMUM];
	struct checkpoint_label const *labels[CHECKPOINT_HISTORY_MAXIMUM];
	unsigned char remove[CHECKPOINT_HISTORY_MAXIMUM];
	char folder[CHECKPOINT_BASE_LENGTH], pattern[48];
	long count, index;

	if (!checkpoint_folder(folder, sizeof(folder)))
		return;
	snprintf(pattern, sizeof(pattern), "%s_*.label", checkpoint_map_short_name(map_name));
	count = checkpoint_bases(folder, pattern, bases, CHECKPOINT_HISTORY_MAXIMUM);
	for (index = 0; index < count; index++)
	{
		snprintf(entries[index].base, sizeof(entries[index].base), "%s", bases[index]);
		entries[index].availability = checkpoint_label_read(bases[index], &entries[index].label);
	}
	/* (a label this build cannot read is another's to keep: only those of
	this map's that it reads count) */
	for (index = 0; index < count;)
	{
		if (entries[index].availability == _checkpoint_unreadable ||
			strcmp(entries[index].label.map_name, map_name))
		{
			entries[index] = entries[--count];
			continue;
		}
		index++;
	}
	qsort(entries, (size_t)count, sizeof(entries[0]), checkpoint_entry_compare);
	for (index = 0; index < count; index++)
		labels[index] = &entries[index].label;
	if (!checkpoint_history_prune_choose(labels, count, CHECKPOINT_HISTORY_KEPT_PER_LEVEL, remove))
		return;
	for (index = 0; index < count; index++)
	{
		if (remove[index])
		{
			checkpoint_files_delete(entries[index].base);
			error(_error_silent, "checkpoints: %s let go (past the last %d of its level)", entries[index].base,
				CHECKPOINT_HISTORY_KEPT_PER_LEVEL);
		}
	}
}

/* the label written (with its screenshot, shot: NULL, none yet) */
static boolean checkpoint_label_write(
	char const *base,
	struct checkpoint_label const *label,
	unsigned char const *shot)
{
	static byte file[sizeof(struct checkpoint_label) + CHECKPOINT_SHOT_SIZE];
	char path[CHECKPOINT_BASE_LENGTH + 16];
	long size = (long)sizeof(*label);

	memcpy(file, label, sizeof(*label));
	if (shot && label->shot_width)
	{
		memcpy(file + sizeof(*label), shot, CHECKPOINT_SHOT_SIZE);
		size += CHECKPOINT_SHOT_SIZE;
	}
	return checkpoint_file_name(path, sizeof(path), base, "label") && game_state_port_file_write(path, file, size);
}

void checkpoint_history_saved(
	char const *base,
	char const *map_name,
	short difficulty,
	boolean coop,
	unsigned int allocation_size_checksum,
	unsigned int cache_file_checksum,
	unsigned int image_size)
{
	struct checkpoint_label *label = &checkpoint_history.shot_label;
	struct data_iterator iterator;
	struct player_datum *player;
	char build[64];

	memset(label, 0, sizeof(*label));
	memcpy(label->magic, CHECKPOINT_LABEL_MAGIC, sizeof(label->magic));
	label->version = CHECKPOINT_LABEL_VERSION;
	label->allocation_size_checksum = allocation_size_checksum;
	label->cache_file_checksum = cache_file_checksum;
	label->image_size = image_size;
	label->flags = coop ? FLAG(_checkpoint_label_coop_bit) : 0;
	label->visited_structure_bsps = (unsigned int)players_coop_visited_structure_bsps();
	label->saved_time = (long long)time(NULL);
	label->tick = (int)game_time_get();
	label->level = main_get_solo_level_from_name(map_name);
	label->difficulty = difficulty;
	label->chapter_title_index = checkpoint_history.checkpoint_title_index;
	snprintf(label->map_name, sizeof(label->map_name), "%s", map_name);
	updater_build_text(build, sizeof(build));
	snprintf(label->build, sizeof(label->build), "%s", build);
	if (label->chapter_title_index != NONE)
		checkpoint_chapter_words(label->chapter, cinematic_port_chapter_title(label->chapter_title_index),
			CHECKPOINT_LABEL_CHAPTER_LENGTH);
	data_iterator_new(&iterator, player_data);
	while ((player = data_iterator_next(&iterator)) != NULL)
	{
		if (player->quit_out_of_game || label->player_count >= CHECKPOINT_LABEL_PLAYERS)
			continue;
		checkpoint_wide_copy(label->players[label->player_count++], player->name, CHECKPOINT_LABEL_NAME_LENGTH);
	}
	if (!checkpoint_label_write(base, label, NULL))
	{
		error(_error_silent, "checkpoints: the label of %s could not be written", base);
		return;
	}
	error(_error_silent, "checkpoints: kept %s (%s, %d players, tick %ld)", base, coop ? "co-op" : "solo",
		label->player_count, (long)label->tick);
	snprintf(checkpoint_history.shot_base, sizeof(checkpoint_history.shot_base), "%s", base);
	checkpoint_history.shot_wanted = TRUE;
	checkpoint_history.shot_frames = 0;
	if (checkpoint_history.shot_pending)
		checkpoint_history.shot_stale = TRUE;
	checkpoint_history_prune(map_name);
}

/* the frame's middle, cut to the screenshot's shape, sampled down to it:
RGB, rows from the top (bgra: the frame's, rows from the top) */
static void checkpoint_shot_sample(
	unsigned char const *bgra,
	unsigned long width,
	unsigned long height,
	unsigned char *rgb)
{
	unsigned long crop_width = width, crop_height = height, x0 = 0, y0 = 0;
	long x, y;

	if (width * CHECKPOINT_SHOT_HEIGHT > height * CHECKPOINT_SHOT_WIDTH)
	{
		crop_width = height * CHECKPOINT_SHOT_WIDTH / CHECKPOINT_SHOT_HEIGHT;
		x0 = (width - crop_width) / 2;
	}
	else
	{
		crop_height = width * CHECKPOINT_SHOT_HEIGHT / CHECKPOINT_SHOT_WIDTH;
		y0 = (height - crop_height) / 2;
	}
	for (y = 0; y < CHECKPOINT_SHOT_HEIGHT; y++)
	{
		for (x = 0; x < CHECKPOINT_SHOT_WIDTH; x++)
		{
			unsigned long sums[3] = { 0, 0, 0 };
			long sx, sy, channel;

			for (sy = 0; sy < CHECKPOINT_SHOT_SAMPLES; sy++)
			{
				unsigned long py = y0 + ((unsigned long)y * CHECKPOINT_SHOT_SAMPLES + sy) * crop_height /
					(CHECKPOINT_SHOT_HEIGHT * CHECKPOINT_SHOT_SAMPLES);

				for (sx = 0; sx < CHECKPOINT_SHOT_SAMPLES; sx++)
				{
					unsigned long px = x0 + ((unsigned long)x * CHECKPOINT_SHOT_SAMPLES + sx) * crop_width /
						(CHECKPOINT_SHOT_WIDTH * CHECKPOINT_SHOT_SAMPLES);
					unsigned char const *texel = bgra + (py * width + px) * 4;

					sums[0] += texel[2];
					sums[1] += texel[1];
					sums[2] += texel[0];
				}
			}
			for (channel = 0; channel < 3; channel++)
				rgb[(y * CHECKPOINT_SHOT_WIDTH + x) * 3 + channel] =
					(unsigned char)(sums[channel] / (CHECKPOINT_SHOT_SAMPLES * CHECKPOINT_SHOT_SAMPLES));
		}
	}
}

/* the screenshot written into the label it was asked for (the label still
there: not let go by a checkpoint since) */
static void checkpoint_shot_write(
	unsigned char const *shot)
{
	char path[CHECKPOINT_BASE_LENGTH + 16];

	checkpoint_history.shot_label.shot_width = CHECKPOINT_SHOT_WIDTH;
	checkpoint_history.shot_label.shot_height = CHECKPOINT_SHOT_HEIGHT;
	if (checkpoint_file_name(path, sizeof(path), checkpoint_history.shot_base, "label") &&
		checkpoint_file_size(path) != NONE &&
		!checkpoint_label_write(checkpoint_history.shot_base, &checkpoint_history.shot_label, shot))
	{
		error(_error_silent, "checkpoints: the screenshot of %s could not be written", checkpoint_history.shot_base);
	}
}

void checkpoint_history_frame_drawn(
	void)
{
	static unsigned char shot[CHECKPOINT_SHOT_SIZE];
	unsigned long width = 0, height = 0;
	unsigned char *bgra;

	/* (the picture begun on the host's thread: taken once it is done, its
	pixels the host's till then) */
	if (checkpoint_history.shot_pending)
	{
		unsigned int done = __atomic_load_n(&checkpoint_history.shot_done, __ATOMIC_ACQUIRE);

		if (!done)
			return;
		checkpoint_history.shot_pending = FALSE;
		if (!checkpoint_history.shot_stale)
		{
			if (done == 1)
			{
				checkpoint_shot_write(shot);
				return;
			}
			/* (none made: the frame read whole, this frame's) */
			checkpoint_history.shot_sync = TRUE;
			checkpoint_history.shot_wanted = TRUE;
		}
		checkpoint_history.shot_stale = FALSE;
	}
	if (!checkpoint_history.shot_wanted)
		return;
	/* (the frame after the checkpoint's: the one the save was made in may
	be half the menus' fade, half the game) */
	if (++checkpoint_history.shot_frames < 2)
		return;
	/* (the picture sampled from the frame on the host's thread as the
	GPU finishes it, not the frame read whole and tone mapped on the render
	thread while the game waited: a 4K display.hdr frame's 55 ms stall at
	each checkpoint) */
	if (!checkpoint_history.shot_sync && d3d8_back_buffer_thumbnail(shot, CHECKPOINT_SHOT_WIDTH,
		CHECKPOINT_SHOT_HEIGHT, CHECKPOINT_SHOT_SAMPLES, &checkpoint_history.shot_done))
	{
		checkpoint_history.shot_wanted = FALSE;
		checkpoint_history.shot_pending = TRUE;
		checkpoint_history.shot_stale = FALSE;
		return;
	}
	bgra = d3d8_back_buffer_read(&width, &height);
	if (!bgra || width < 16 || height < 16)
	{
		checkpoint_platform_free(bgra);
		if (checkpoint_history.shot_frames >= CHECKPOINT_SHOT_FRAMES)
			checkpoint_history.shot_wanted = FALSE;
		return;
	}
	checkpoint_history.shot_wanted = FALSE;
	checkpoint_shot_sample(bgra, width, height, shot);
	checkpoint_platform_free(bgra);
	checkpoint_shot_write(shot);
}

/* ---------- the chapter titles */

void checkpoint_history_new_map(
	void)
{
	checkpoint_history.title_index = NONE;
	checkpoint_history.checkpoint_title_index = NONE;
	checkpoint_history.shot_wanted = FALSE;
	if (checkpoint_history.shot_pending)
		checkpoint_history.shot_stale = TRUE;
}

void checkpoint_history_checkpoint_saved(
	void)
{
	checkpoint_history.checkpoint_title_index = checkpoint_history.title_index;
}

void checkpoint_history_after_load(
	void)
{
	checkpoint_history.title_index = checkpoint_history.checkpoint_title_index;
}

void checkpoint_history_note_title(
	short title_index)
{
	checkpoint_history.title_index = title_index;
}

void checkpoint_history_loaded(
	struct checkpoint_label const *label)
{
	checkpoint_history.title_index = label->chapter_title_index;
	checkpoint_history.checkpoint_title_index = label->chapter_title_index;
}

/* ---------- the menus' */

long checkpoint_history_list(
	struct checkpoint_entry *entries,
	long maximum)
{
	static char bases[CHECKPOINT_HISTORY_MAXIMUM][CHECKPOINT_BASE_LENGTH];
	char folder[CHECKPOINT_BASE_LENGTH];
	long count, index;

	if (!checkpoint_folder(folder, sizeof(folder)))
		return 0;
	count = checkpoint_bases(folder, "*.label", bases, MIN(maximum, CHECKPOINT_HISTORY_MAXIMUM));
	for (index = 0; index < count; index++)
	{
		snprintf(entries[index].base, sizeof(entries[index].base), "%s", bases[index]);
		entries[index].availability = checkpoint_label_read(bases[index], &entries[index].label);
		/* (one it cannot read at all listed last, as a level past the
		campaign's) */
		if (entries[index].availability == _checkpoint_unreadable)
			entries[index].label.level = 10;
	}
	qsort(entries, (size_t)count, sizeof(entries[0]), checkpoint_entry_compare);
	return count;
}

boolean checkpoint_history_any(
	void)
{
	char folder[CHECKPOINT_BASE_LENGTH], search[CHECKPOINT_BASE_LENGTH + 16];
	WIN32_FIND_DATAA data;
	HANDLE find;

	if (!checkpoint_folder(folder, sizeof(folder)))
		return FALSE;
	snprintf(search, sizeof(search), "%s*.label", folder);
	find = FindFirstFileA(search, &data);
	if (find == INVALID_HANDLE_VALUE)
		return FALSE;
	CloseHandle(find);
	return TRUE;
}

unsigned char *checkpoint_history_shot(
	char const *base,
	unsigned long *width,
	unsigned long *height)
{
	char path[CHECKPOINT_BASE_LENGTH + 16];
	long size = 0, index;
	byte *file;
	struct checkpoint_label label;
	unsigned char *rgba = NULL;

	if (!checkpoint_file_name(path, sizeof(path), base, "label") || !(file = game_state_port_file_read(path, &size)))
		return NULL;
	if (size >= (long)sizeof(label))
		memcpy(&label, file, sizeof(label));
	if (size == (long)sizeof(label) + CHECKPOINT_SHOT_SIZE && label.shot_width == CHECKPOINT_SHOT_WIDTH &&
		label.shot_height == CHECKPOINT_SHOT_HEIGHT &&
		(rgba = checkpoint_platform_malloc(CHECKPOINT_SHOT_WIDTH * CHECKPOINT_SHOT_HEIGHT * 4)) != NULL)
	{
		byte const *rgb = file + sizeof(label);

		for (index = 0; index < CHECKPOINT_SHOT_WIDTH * CHECKPOINT_SHOT_HEIGHT; index++)
		{
			rgba[index * 4] = rgb[index * 3];
			rgba[index * 4 + 1] = rgb[index * 3 + 1];
			rgba[index * 4 + 2] = rgb[index * 3 + 2];
			rgba[index * 4 + 3] = 255;
		}
		*width = CHECKPOINT_SHOT_WIDTH;
		*height = CHECKPOINT_SHOT_HEIGHT;
	}
	free(file);
	return rgba;
}

boolean checkpoint_history_pin(
	char const *base,
	boolean pinned)
{
	char path[CHECKPOINT_BASE_LENGTH + 16];
	long size = 0;
	byte *file;
	boolean written;
	struct checkpoint_label *label;

	if (!checkpoint_file_name(path, sizeof(path), base, "label") || !(file = game_state_port_file_read(path, &size)))
		return FALSE;
	label = (struct checkpoint_label *)file;
	if (checkpoint_label_check(label, size, label->allocation_size_checksum) == _checkpoint_unreadable)
	{
		free(file);
		return FALSE;
	}
	if (pinned)
		label->flags |= FLAG(_checkpoint_label_pinned_bit);
	else
		label->flags &= ~FLAG(_checkpoint_label_pinned_bit);
	written = game_state_port_file_write(path, file, size);
	free(file);
	/* (a level with more than it keeps, once unpinned: its oldest let go
	with its next checkpoint) */
	return written;
}

char const *checkpoint_history_unavailable_reason(
	short availability)
{
	switch (availability)
	{
	case _checkpoint_unreadable:
		return "Unavailable: this checkpoint's label cannot be read.";
	case _checkpoint_other_build:
		return "Unavailable: saved by another version of GOAT H1, whose saved games this one cannot load.";
	case _checkpoint_image_missing:
		return "Unavailable: its saved game is missing or was not written whole.";
	default:
		return NULL;
	}
}

void checkpoint_history_request(
	char const *base,
	char const *map_name)
{
	snprintf(checkpoint_history.request_base, sizeof(checkpoint_history.request_base), "%s", base ? base : "");
	snprintf(checkpoint_history.request_map, sizeof(checkpoint_history.request_map), "%s",
		base && map_name ? map_name : "");
}

boolean checkpoint_history_take(
	char const *map_name,
	char *base,
	struct checkpoint_label *label)
{
	boolean taken = FALSE;

	if (!checkpoint_history.request_base[0])
		return FALSE;
	if (!strcmp(checkpoint_history.request_map, map_name))
	{
		short availability = checkpoint_label_read(checkpoint_history.request_base, label);

		if (availability == _checkpoint_available && !strcmp(label->map_name, map_name))
		{
			snprintf(base, CHECKPOINT_BASE_LENGTH, "%s", checkpoint_history.request_base);
			taken = TRUE;
		}
		else
		{
			error(_error_silent, "checkpoints: %s is not loaded (%s)", checkpoint_history.request_base,
				availability == _checkpoint_available ? "of another map" :
				checkpoint_history_unavailable_reason(availability));
		}
	}
	checkpoint_history_request(NULL, NULL);
	return taken;
}

/* ---------- the players */

void checkpoint_history_solo_players(
	void)
{
	struct data_iterator iterator;
	struct player_datum *player;

	data_iterator_new(&iterator, player_data);
	while ((player = data_iterator_next(&iterator)) != NULL)
	{
		short local_player_index;
		boolean local = FALSE;
		long unit_index;

		for (local_player_index = 0; local_player_index < MAXIMUM_LOCAL_PLAYERS; local_player_index++)
			local |= local_player_get_player_index(local_player_index) == iterator.datum_index;
		if (local || player->quit_out_of_game)
			continue;
		/* (as a saved co-op partner who is absent leaves: its datum kept,
		quit, its unit gone) */
		unit_index = player->unit_index;
		network_player_detach_unit(iterator.datum_index);
		if (unit_index != NONE)
			object_delete(unit_index);
		machine_remove_player(iterator.datum_index);
		player->quit_out_of_game = TRUE;
		player->quit_out_of_game_time = NONE;
		error(_error_silent, "checkpoints: a player of the co-op game saved leaves the solo game");
	}
}

/* ---------- the C library's allocations */

#undef malloc
#undef realloc
#undef free
#undef calloc
#undef strdup

static void *checkpoint_platform_malloc(
	size_t size)
{
	return malloc(size);
}

static void *checkpoint_platform_realloc(
	void *pointer,
	size_t size)
{
	return realloc(pointer, size);
}

static void checkpoint_platform_free(
	void *pointer)
{
	free(pointer);
}
