/*
XGPU_VULKAN_TEXTURES.C

The Vulkan backend's cache of the Xbox's textures and the high-res
replacements' images (xgpu_vulkan_textures.h), as the Metal backend's
(port/macos/xgpu_metal_textures.c) has them, with the same decoding
(xbox_texture_decode.c, built into the host beside a stand-in for the
platform header: xgpu_vulkan_platform.h).

An Xbox texture is found by its Data, Format and Size words (and a
palettized one's palette, and the channels a Custom Edition map's texels are
sampled from); its texels are read from the guest's memory where they are.
DXT textures are uploaded as they are (BC1 to BC3), where
the device has them, a volume's decoded; where it has not (most Android
phones' GPUs), ASTC where it has that (below), else decoded; every other
format is decoded to BGRA. The pages it was read from are write-protected (the write tracking,
host_memory_watch.c), and the texture is read again once any of them has
been written: the check is a comparison of the tracking's serial while no
page has been, and a look at the texture's pages' generations otherwise. The
host reads a frame after the game drew it: a texture whose memory the game
has let go of since (a map's, as the next loads) is not read (its pages are
no longer the guest's).

An image (a high-res replacement: port/linux/src/xgpu_images.h) is found by
its number and made again when its serial changes; its levels are made from
its first.

debug.texture_dump_directory writes each 2D Xbox texture's first level as it
is read, decoded to BGRA (texture_dump).

A texture no stage has drawn for half a minute of time is let go.

ASTC (HALO_ASTC, the Android app's build; display.astc_textures,
xgpu_astc_chosen: on a device that samples ASTC 4x4 and not BC): a 2D or
cube DXT texture's blocks are transcoded to ASTC 4x4 blocks as it is read
(port/linux/astc/xgpu_astc.h), a quarter of the bytes its decoded texels
were. A texture with blocks transcoding cannot make exactly (DXT3 and DXT5
alpha that varies inside a block, mostly) is drawn decoded while a worker
encodes those (or finds them in memory or on disk: the app's cache folder,
xgpu_vulkan_textures_astc_folder), and made again as ASTC once it has them
(xgpu_vulkan_textures_frame_end), unless the worker finds it better left
decoded. The Metal backend's (port/macos/xgpu_metal_textures.c) does the
same.

The VR mode's effects, and a flat screen's soft ones (display.soft_particles),
draw an effect's bitmap with its thickness (xgpu_vulkan_effects.h), baked
from its first level the first time an effect is drawn with it (as the map
is prepared: its enumeration draws every bitmap of every effect) and kept
with it, made again with its texels. A texture with a thickness is not let
go while the guest keeps its texels. The bakes are made on the effects'
workers, never on the render thread: until one has come back, the effect
is drawn with none (the stand-in's: no height and no radius, the fade of a
soft effect at its least, as with display.soft_particles off but within
6 cm of the walls), and the preparation waits behind the
loading screen for those it asked for (xgpu_vulkan_textures_thickness_settle).
*/

#include "xgpu.h"
#include "xgpu_backend.h"
#include "xgpu_stream.h"
#include "host.h"
#include "host_render_record.h"
#include "xgpu_vulkan.h"
#include "xgpu_vulkan_effects.h"
#include "xgpu_vulkan_galaxy.h"
#include "xgpu_galaxy.h"
#include "xgpu_vulkan_textures.h"
#ifdef HALO_ASTC
#include "xgpu_astc.h"
#endif

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define BUCKET_COUNT 4096
/* the textures are looked over every SWEEP_SECONDS, and those no stage
has drawn since the look SWEEP_COUNT before are let go: 30 to 40 seconds
after they were last drawn. Counted
in time, not frames: 1800 frames, half a minute at 60 frames a second, was
15 seconds on the Steam Frame at 120 */
#define SWEEP_SECONDS 10
#define IDLE_SECONDS 30
#define SWEEP_COUNT (IDLE_SECONDS / SWEEP_SECONDS)
/* the copies of one texture for its palettes (the game cycles some through
a few) */
#define PALETTE_VARIANTS 8
/* D3DFMT_P8 */
#define FORMAT_PALETTIZED 0x0b

/* the Xbox's contiguous memory, where the textures are */
#define CONTIGUOUS_BASE HALO_GUEST_WINDOW_BASE
#define CONTIGUOUS_SIZE HALO_GUEST_WINDOW_SIZE
/* the ASTC blocks encoded, kept in the cache folder to this many bytes (all
the stock maps' are some 60 MB) */
#define ASTC_CACHE_BYTES (256u << 20)
/* the effects' thickness images made a frame, at most (bytes: a few small
ones, or one of the largest) */
#define THICKNESS_LANDED_BYTES (4u << 20)

enum
{
	_entry_xbox,
	_entry_image,
};

struct entry
{
	struct entry *next;
	uint8_t kind;
	/* an Xbox texture's words, its palette's hash and its channels; an
	image's number (data) and serial (format_word) */
	uint32_t data, format_word, size_word, palette_hash, channels;
	struct xgpu_vulkan_image *image;
	struct xgpu_texture_description description;
	/* (an Xbox texture's) the range read, and its pages' newest generation
	as of the tracking's serial watched_serial */
	uint32_t address, size;
	uint32_t generation, watched_serial;
	uint64_t last_used;
	/* its DXT texels decoded (the device has no BC formats); ASTC (HALO_ASTC),
	and the job encoding the blocks it is waiting for, drawn decoded
	meanwhile */
	int decoded, astc;
	struct xgpu_astc_job *astc_job;
	/* (an Xbox texture's) its thickness for the VR mode's effects, baked
	from its texels of that generation, or not to be (failed: the
	generation it failed at) */
	struct xgpu_vulkan_image *thickness;
	uint32_t thickness_generation, thickness_failed;
	/* the bake on its way (its owner this entry), NULL none */
	struct xgpu_vulkan_thickness_job *thickness_job;
	/* stable 64-bit content hash (metadata + mip-0 texels) cached for content_hash_gen */
	uint64_t content_hash;
	uint32_t content_hash_gen;
	/* minimum mip-0 alpha cached for min_alpha_gen: -2 uncomputed, -1 unknown/non-2D, 0..255 exact */
	int16_t min_alpha;
	uint32_t min_alpha_gen;
};

static struct
{
	struct entry *buckets[BUCKET_COUNT];
	uint64_t frame;
	/* the frames of the last looks over the textures, a look apart, the
	looks made, and the time (seconds) the next is due */
	uint64_t sweep_frames[SWEEP_COUNT];
	unsigned long sweeps;
	double next_sweep;
	/* the decoded texels of the largest level so far */
	DWORD *converted;
	size_t converted_size;
	struct xgpu_vulkan_texture_statistics statistics;
	/* debug.texture_dump_directory (NULL: none), and the textures written
	into it */
	const char *dump_folder;
	unsigned long dumped;
	/* counts the thickness images destroyed (made again, their texture let
	go of or read with another palette) and made (a bake come back): an
	image looked up before, or none, is still the one to draw with while it
	is the same (xgpu_vulkan_textures_thickness_epoch) */
	uint32_t thickness_epoch;
	/* ASTC: to be used (-1 not decided yet), the cache's folder; the DXT
	blocks of the largest texture so far, its ASTC blocks and which are to
	be encoded; the textures waiting for the encoder */
	int astc;
	char astc_folder[1024];
	uint8_t *dxt_blocks, *astc_blocks, *encode;
	size_t blocks_size;
	uint32_t astc_waiting;
} cache = { .astc = -1 };

/* the entry's thickness destroyed, its bake on the way let go of (it comes
back to no one), and not to be taken as failed */
static void thickness_forget(struct entry *entry)
{
	if (entry->thickness)
	{
		xgpu_vulkan_image_destroy(entry->thickness);
		entry->thickness = NULL;
		cache.thickness_epoch++;
	}
	if (entry->thickness_job)
	{
		entry->thickness_job->owner = NULL;
		entry->thickness_job = NULL;
	}
	entry->thickness_generation = entry->thickness_failed = 0;
}

static uint32_t bucket_index(uint32_t data, uint32_t format_word, uint32_t size_word)
{
	uint32_t hash = data * 2654435761u ^ format_word * 2246822519u ^ size_word * 3266489917u;

	return (hash >> 20) % BUCKET_COUNT;
}

static uint32_t palette_hash(const uint32_t *palette)
{
	uint32_t hash = 2166136261u;
	int index;

	if (!palette)
		return 0;
	for (index = 0; index < 256; index++)
		hash = (hash ^ palette[index]) * 16777619u;
	return hash ? hash : 1;
}

/* a palette's hash as its memory has it now (palette: its bytes, at the
guest's address), found again only once its pages have been written: they
are watched as a texture's texels are (xbox_entry_current), so a draw's
lookup no longer hashes 256 words of it each time. One remembered for each
of PALETTES_WATCHED addresses (another at the same place hashed afresh) */
#define PALETTES_WATCHED 64
static struct palette_watched
{
	uint32_t address, hash, generation, watched_serial;
} palettes[PALETTES_WATCHED];

static uint32_t palette_hash_watched(uint32_t address, const uint32_t *palette)
{
	uint32_t size = 256 * sizeof(D3DCOLOR), serial, generation;
	struct palette_watched *slot = &palettes[((address >> 10) * 2654435761u >> 16) % PALETTES_WATCHED];

	/* (outside the window the tracking watches: hashed each time) */
	if (!palette || (uint64_t)address < CONTIGUOUS_BASE ||
		(uint64_t)address + size > (uint64_t)CONTIGUOUS_BASE + CONTIGUOUS_SIZE)
		return palette_hash(palette);
	serial = host_memory_watch_serial();
	if (slot->address == address && slot->generation)
	{
		if (slot->watched_serial == serial)
			return slot->hash;
		generation = host_memory_watch_generation(address, size);
		if (generation <= slot->generation)
		{
			slot->watched_serial = serial;
			return slot->hash;
		}
	}
	/* protect first, so a write racing with the hashing is noticed */
	host_memory_watch_protect(address, size);
	generation = host_memory_watch_generation(address, size);
	slot->address = address;
	slot->generation = generation ? generation : 1;
	slot->hash = palette_hash(palette);
	slot->watched_serial = serial;
	return slot->hash;
}

static DWORD *converted_get(size_t texels)
{
	if (texels > cache.converted_size)
	{
		DWORD *grown = realloc(cache.converted, texels * sizeof(DWORD));

		if (!grown)
			return NULL;
		cache.converted = grown;
		cache.converted_size = texels;
	}
	return cache.converted;
}

static uint32_t levels_most(unsigned long width, unsigned long height, unsigned long depth)
{
	unsigned long largest = width > height ? width : height;
	uint32_t levels = 1;

	if (depth > largest)
		largest = depth;
	while (largest > 1)
	{
		largest >>= 1;
		levels++;
	}
	return levels;
}

/* ---------- the textures written out (debug.texture_dump_directory) */

/* a 2D texture's first level as it is read (texels: its BGRA, decoded):
tex<number>_fmt<format>_<width>x<height>.tga, 32-bit, rows from the top,
numbered in the order they are read; texels as stored (a Custom Edition
map's channel orders are the sampler's) */
static void texture_dump(const struct xgpu_texture_description *description, const DWORD *texels)
{
	unsigned long width = description->width, height = description->height;
	unsigned char header[18];
	char path[1024];
	FILE *file;

	snprintf(path, sizeof(path), "%s/tex%05lu_fmt%02x_%lux%lu.tga", cache.dump_folder, cache.dumped++,
		(unsigned)description->format, width, height);
	file = fopen(path, "wb");
	if (!file)
		return;
	memset(header, 0, sizeof(header));
	header[2] = 2;
	header[12] = (unsigned char)width;
	header[13] = (unsigned char)(width >> 8);
	header[14] = (unsigned char)height;
	header[15] = (unsigned char)(height >> 8);
	header[16] = 32;
	header[17] = 0x28;
	fwrite(header, 1, sizeof(header), file);
	fwrite(texels, 4, width * height, file);
	fclose(file);
}

void xgpu_vulkan_textures_dump(const char *folder)
{
	cache.dump_folder = folder && *folder ? folder : NULL;
}

/* ---------- Xbox textures */

/* the least alpha the alpha test of the draws of the entry's copy passes,
whose levels keep the first's share passing (xgpu.h: a 2D texture's of
more levels than one); 0 none, its levels as stored */
static unsigned int coverage_pass(const struct entry *entry)
{
	const struct xgpu_texture_description *description = &entry->description;

	return description->cube_map || description->depth > 1 || description->levels <= 1 ? 0 :
		XGPU_TEXTURE_COVERAGE_PASS(entry->channels);
}

/* the texture's image, made for its description */
static struct xgpu_vulkan_image *xbox_texture_make(struct entry *entry)
{
	const struct xgpu_texture_description *description = &entry->description;
	struct xgpu_vulkan_image_description made;
	struct xgpu_vulkan_capabilities capabilities;
	uint32_t most = levels_most(description->width, description->height, description->depth);
	unsigned int coverage = coverage_pass(entry);

	xgpu_vulkan_capabilities(&capabilities);
	memset(&made, 0, sizeof(made));
	made.type = description->cube_map ? XGPU_VULKAN_IMAGE_CUBE : description->depth > 1 ? XGPU_VULKAN_IMAGE_3D :
		XGPU_VULKAN_IMAGE_2D;
	/* (DXT as it is, but for a volume's, which is decoded, and on a device
	without BC formats: ASTC, or decoded) */
	entry->decoded = description->compressed && (description->depth > 1 || !capabilities.block_compression ||
		cache.astc == 1 || coverage);
	if (description->compressed && !entry->decoded)
		made.format = description->format == 0x0c ? XGPU_VULKAN_FORMAT_DXT1 : description->format == 0x0e ?
			XGPU_VULKAN_FORMAT_DXT3 : XGPU_VULKAN_FORMAT_DXT5;
	else if (entry->astc)
		made.format = XGPU_VULKAN_FORMAT_ASTC;
	else
		made.format = XGPU_VULKAN_FORMAT_BGRA8;
	made.usage = XGPU_VULKAN_USAGE_SAMPLED;
	made.width = (uint32_t)description->width;
	made.height = (uint32_t)description->height;
	made.depth_or_layers = (uint32_t)(description->depth > 1 ? description->depth : 1);
	made.levels = (uint32_t)(description->levels < most ? description->levels : most);
	if (!made.levels)
		made.levels = 1;
	made.channels = entry->channels & ~XGPU_TEXTURE_COVERAGE_MASK;
	return xgpu_vulkan_image_create(&made);
}

/* ---------- ASTC */

void xgpu_vulkan_textures_astc_folder(const char *folder)
{
	snprintf(cache.astc_folder, sizeof(cache.astc_folder), "%s", folder ? folder : "");
}

#ifdef HALO_ASTC

/* whether DXT textures are ASTC here (decided at the first, the device
there): display.astc_textures, and the device's formats */
static int astc_wanted(void)
{
	if (cache.astc < 0)
	{
		struct xgpu_vulkan_capabilities capabilities;

		xgpu_vulkan_capabilities(&capabilities);
		cache.astc = xgpu_astc_chosen(host_astc_textures, capabilities.block_compression, capabilities.astc);
		if (cache.astc)
			xgpu_astc_cache_initialize(*cache.astc_folder ? cache.astc_folder : NULL, ASTC_CACHE_BYTES);
		host_logf(HOST_LOG_INFO, "vulkan: DXT textures %s (display.astc_textures \"%s\"; the device samples BC %s, "
			"ASTC %s)", cache.astc ? "as ASTC 4x4" : capabilities.block_compression ? "as BC" : "decoded",
			host_astc_textures, capabilities.block_compression ? "yes" : "no", capabilities.astc ? "yes" : "no");
	}
	return cache.astc;
}

/* XGPU_ASTC_DXT* of a DXT format */
static int astc_kind(DWORD format)
{
	return format == 0x0c ? XGPU_ASTC_DXT1 : format == 0x0e ? XGPU_ASTC_DXT3 : XGPU_ASTC_DXT5;
}

/* the texture's DXT blocks, its faces' levels one after another, into
cache.dxt_blocks (with room for as many ASTC blocks in cache.astc_blocks,
and their flags); their count, 0 if there is no room */
static uint32_t astc_blocks_read(const struct entry *entry)
{
	const struct xgpu_texture_description *description = &entry->description;
	const unsigned char *base = host_pointer(entry->address);
	unsigned long faces = description->cube_map ? 6 : 1, face_size = xgpu_texture_face_size(description);
	unsigned long levels = xgpu_vulkan_image_description(entry->image)->levels, face, level;
	unsigned block_bytes = xgpu_astc_dxt_block_bytes(astc_kind(description->format));
	uint32_t count = 0, at = 0;

	for (level = 0; level < levels; level++)
		count += (uint32_t)((xgpu_texture_level_dimension(description->width, level) + 3) / 4 *
			((xgpu_texture_level_dimension(description->height, level) + 3) / 4));
	count *= (uint32_t)faces;
	if (!count || (uint64_t)count * block_bytes > entry->size)
		return 0;
	if ((size_t)count * XGPU_ASTC_BLOCK_BYTES > cache.blocks_size)
	{
		uint8_t *dxt = realloc(cache.dxt_blocks, (size_t)count * XGPU_ASTC_BLOCK_BYTES);
		uint8_t *astc = dxt ? realloc(cache.astc_blocks, (size_t)count * XGPU_ASTC_BLOCK_BYTES) : NULL;
		uint8_t *encode = astc ? realloc(cache.encode, count) : NULL;

		if (dxt)
			cache.dxt_blocks = dxt;
		if (astc)
			cache.astc_blocks = astc;
		if (!encode)
			return 0;
		cache.encode = encode;
		cache.blocks_size = (size_t)count * XGPU_ASTC_BLOCK_BYTES;
	}
	for (face = 0; face < faces; face++)
	{
		for (level = 0; level < levels; level++)
		{
			uint32_t blocks = (uint32_t)((xgpu_texture_level_dimension(description->width, level) + 3) / 4 *
				((xgpu_texture_level_dimension(description->height, level) + 3) / 4));

			memcpy(cache.dxt_blocks + (size_t)at * block_bytes,
				base + face * face_size + xgpu_texture_level_offset(description, level), (size_t)blocks * block_bytes);
			at += blocks;
		}
	}
	return at;
}

/* the texture's ASTC blocks (as astc_blocks_read lays them) into it */
static void astc_upload(struct entry *entry, const uint8_t *blocks)
{
	const struct xgpu_texture_description *description = &entry->description;
	unsigned long faces = description->cube_map ? 6 : 1;
	unsigned long levels = xgpu_vulkan_image_description(entry->image)->levels, face, level;

	for (face = 0; face < faces; face++)
	{
		for (level = 0; level < levels; level++)
		{
			uint32_t width = (uint32_t)xgpu_texture_level_dimension(description->width, level);
			uint32_t height = (uint32_t)xgpu_texture_level_dimension(description->height, level);
			uint32_t row = (width + 3) / 4 * XGPU_ASTC_BLOCK_BYTES;

			xgpu_vulkan_image_upload(entry->image, (uint32_t)level, (uint32_t)face, 0, 0, 0, width, height, 1, blocks, row,
				0);
			blocks += (size_t)row * ((height + 3) / 4);
		}
	}
}

/* the entry's image made again as ASTC (astc) or decoded, if it is not so;
zero if it cannot be */
static int astc_format(struct entry *entry, int astc)
{
	if (entry->image && entry->astc == astc)
		return 1;
	xgpu_vulkan_image_destroy(entry->image);
	entry->astc = astc;
	entry->image = xbox_texture_make(entry);
	return entry->image != NULL;
}

/* a DXT texture read as ASTC: its blocks transcoded, and uploaded if they
all were, or if the workers have the rest in memory (the same texels read
before at another address); else it is made decoded (xbox_texture_upload
goes on: zero) and its blocks go to a worker, unless it is known to be
better decoded. Nonzero if it was uploaded, or has no image to upload
into. */
static int astc_read(struct entry *entry)
{
	int kind = astc_kind(entry->description.format), remembered = 0;
	uint32_t count, left = 0;

	if (entry->astc_job)
	{
		xgpu_astc_cancel(entry->astc_job);
		entry->astc_job = NULL;
		cache.astc_waiting--;
	}
	count = astc_blocks_read(entry);
	if (count)
	{
		left = xgpu_astc_transcode(kind, cache.dxt_blocks, count, cache.astc_blocks, cache.encode);
		if (left)
			remembered = xgpu_astc_remembered(kind, cache.dxt_blocks, count, cache.astc_blocks, cache.encode, left);
	}
	if (count && (!left || remembered > 0))
	{
		if (!astc_format(entry, 1))
			return 1;
		astc_upload(entry, cache.astc_blocks);
		return 1;
	}
	if (count && !remembered)
	{
		entry->astc_job = xgpu_astc_submit(kind, cache.dxt_blocks, count, entry);
		if (entry->astc_job)
			cache.astc_waiting++;
	}
	return !astc_format(entry, 0);
}

#endif

/* the workers' finished jobs: their textures made again as ASTC (the
texels the same: a job is cancelled when its texture is read again) */
static void astc_finished(void)
{
#ifdef HALO_ASTC
	struct xgpu_astc_job *job;

	if (!cache.astc_waiting)
		return;
	while ((job = xgpu_astc_finished()) != NULL)
	{
		struct entry *entry = xgpu_astc_job_owner(job);
		const uint8_t *blocks = xgpu_astc_job_blocks(job);

		entry->astc_job = NULL;
		cache.astc_waiting--;
		if (blocks && astc_format(entry, 1))
			astc_upload(entry, blocks);
		xgpu_astc_job_free(job);
	}
#endif
}

/* the entry's image let go (and its job, if it waits for one) */
static void image_release(struct entry *entry)
{
	if (entry->image)
		xgpu_vulkan_image_destroy(entry->image);
	entry->image = NULL;
#ifdef HALO_ASTC
	if (entry->astc_job)
	{
		xgpu_astc_cancel(entry->astc_job);
		entry->astc_job = NULL;
		cache.astc_waiting--;
	}
#endif
}

/* ---------- multi-threaded texture decode worker pool */

/* Up to 4 concurrent decode threads (calling thread + up to 3 background
workers), gated by HALO_MT_TEXTURE_DECODE (default 1). All Vulkan image
uploads remain strictly sequential on the calling render thread. */
#define DECODE_POOL_MAX_WORKERS 3
#define DECODE_MT_MIN_TEXELS 65536u

struct decode_job
{
	const struct xgpu_texture_description *description;
	unsigned long level;
	const unsigned char *source;
	const D3DCOLOR *palette;
	DWORD *destination;
	unsigned long total_units; /* block rows for compressed, texel rows for uncompressed */
	unsigned long width;
	unsigned long height;
	unsigned long face_size;
	size_t face_texels;
	unsigned long num_slices;
	int compressed;
	int swap_rb;
	int cubemap;
	int failed;
};

static struct
{
	pthread_mutex_t lock;
	pthread_cond_t work_ready;
	pthread_cond_t work_done;
	pthread_t threads[DECODE_POOL_MAX_WORKERS];
	int initialized;
	int atexit_registered;
	int worker_count;
	int shutdown;
	uint64_t generation;
	int active_workers;
	unsigned long next_face;
	struct decode_job job;
} decode_pool = {
	.lock = PTHREAD_MUTEX_INITIALIZER,
	.work_ready = PTHREAD_COND_INITIALIZER,
	.work_done = PTHREAD_COND_INITIALIZER,
};

void xgpu_vulkan_textures_shutdown(void);

static int decode_run_slice(const struct decode_job *job, unsigned long slice)
{
	if (job->cubemap)
	{
		unsigned long face;

		while ((face = __atomic_fetch_add(&decode_pool.next_face, 1ul, __ATOMIC_RELAXED)) < 6ul)
		{
			const unsigned char *face_source = job->source + face * job->face_size;
			DWORD *face_dest = job->destination + face * job->face_texels;

			if (job->compressed)
				xgpu_texture_decode_dxt(job->description, job->level, face_source, face_dest);
			else if (!xgpu_texture_decode_level(job->description, job->level, face_source, job->palette, face_dest))
				return 0;
		}
		return 1;
	}
	{
		unsigned long u0 = (job->total_units * slice) / job->num_slices;
		unsigned long u1 = (job->total_units * (slice + 1)) / job->num_slices;

		if (u0 >= u1)
			return 1;
		if (job->compressed)
			xgpu_texture_decode_dxt_rows(job->description, job->level, job->source, job->destination, u0, u1);
		else if (!xgpu_texture_decode_level_rows(job->description, job->level, job->source, job->palette,
			job->destination, u0, u1))
			return 0;
		if (job->swap_rb)
		{
			unsigned long y_start = job->compressed ? u0 * 4 : u0;
			unsigned long y_end = job->compressed ? u1 * 4 : u1;
			size_t index, end;

			if (y_end > job->height)
				y_end = job->height;
			end = (size_t)y_end * job->width;
			for (index = (size_t)y_start * job->width; index < end; index++)
			{
				DWORD value = job->destination[index];

				job->destination[index] = (value & 0xff00ff00UL) | ((value >> 16) & 0xffUL) | ((value & 0xffUL) << 16);
			}
		}
		return 1;
	}
}

static void *decode_pool_worker(void *argument)
{
	unsigned long slice = (unsigned long)(uintptr_t)argument;
	uint64_t seen = 0;

	pthread_mutex_lock(&decode_pool.lock);
	for (;;)
	{
		struct decode_job job;
		int ok;

		while (!decode_pool.shutdown && decode_pool.generation == seen)
			pthread_cond_wait(&decode_pool.work_ready, &decode_pool.lock);
		if (decode_pool.shutdown)
			break;
		seen = decode_pool.generation;
		job = decode_pool.job;
		pthread_mutex_unlock(&decode_pool.lock);
		ok = decode_run_slice(&job, slice);
		pthread_mutex_lock(&decode_pool.lock);
		if (!ok)
			decode_pool.job.failed = 1;
		decode_pool.active_workers--;
		if (decode_pool.active_workers == 0)
			pthread_cond_signal(&decode_pool.work_done);
	}
	pthread_mutex_unlock(&decode_pool.lock);
	return NULL;
}

static int decode_pool_ensure_init(void)
{
	const char *env;
	long processors;
	int total, wanted, i;

	if (decode_pool.initialized)
		return decode_pool.worker_count;
	decode_pool.initialized = 1;
	decode_pool.worker_count = 0;
	env = getenv("HALO_MT_TEXTURE_DECODE");
	if (env && (!strcmp(env, "0") || !strcmp(env, "false") || !strcmp(env, "off")))
		return 0;
	processors = sysconf(_SC_NPROCESSORS_ONLN);
	total = processors > 0 ? (int)(processors / 2) : 1;
	if (total < 1)
		total = 1;
	if (total > DECODE_POOL_MAX_WORKERS + 1)
		total = DECODE_POOL_MAX_WORKERS + 1;
	wanted = total - 1;
	for (i = 0; i < wanted; i++)
	{
		pthread_attr_t attributes;
		int made;

		pthread_attr_init(&attributes);
		pthread_attr_setstacksize(&attributes, 512u << 10);
		made = pthread_create(&decode_pool.threads[decode_pool.worker_count], &attributes, decode_pool_worker,
			(void *)(uintptr_t)(decode_pool.worker_count + 1)) == 0;
		pthread_attr_destroy(&attributes);
		if (!made)
			break;
		decode_pool.worker_count++;
	}
	if (decode_pool.worker_count > 0 && !decode_pool.atexit_registered)
	{
		decode_pool.atexit_registered = 1;
		atexit(xgpu_vulkan_textures_shutdown);
	}
	return decode_pool.worker_count;
}

void xgpu_vulkan_textures_shutdown(void)
{
	int count, i;

	pthread_mutex_lock(&decode_pool.lock);
	if (!decode_pool.worker_count || decode_pool.shutdown)
	{
		pthread_mutex_unlock(&decode_pool.lock);
		return;
	}
	decode_pool.shutdown = 1;
	count = decode_pool.worker_count;
	pthread_cond_broadcast(&decode_pool.work_ready);
	pthread_mutex_unlock(&decode_pool.lock);
	for (i = 0; i < count; i++)
		pthread_join(decode_pool.threads[i], NULL);
	pthread_mutex_lock(&decode_pool.lock);
	decode_pool.worker_count = 0;
	decode_pool.initialized = 0;
	decode_pool.shutdown = 0;
	decode_pool.generation = 0;
	decode_pool.active_workers = 0;
	pthread_mutex_unlock(&decode_pool.lock);
}

static int decode_dispatch(const struct decode_job *job)
{
	int ok, failed;

	pthread_mutex_lock(&decode_pool.lock);
	if (decode_pool.shutdown || !decode_pool.worker_count)
	{
		pthread_mutex_unlock(&decode_pool.lock);
		return 0;
	}
	decode_pool.job = *job;
	decode_pool.job.failed = 0;
	decode_pool.next_face = 0;
	decode_pool.active_workers = decode_pool.worker_count;
	decode_pool.generation++;
	pthread_cond_broadcast(&decode_pool.work_ready);
	pthread_mutex_unlock(&decode_pool.lock);
	ok = decode_run_slice(job, 0);
	pthread_mutex_lock(&decode_pool.lock);
	while (decode_pool.active_workers > 0)
		pthread_cond_wait(&decode_pool.work_done, &decode_pool.lock);
	failed = !ok || decode_pool.job.failed;
	pthread_mutex_unlock(&decode_pool.lock);
	return !failed;
}

static int decode_level_parallel(const struct xgpu_texture_description *description, unsigned long level,
	const unsigned char *source, const D3DCOLOR *palette, DWORD *destination, int swap_rb)
{
	unsigned long width = xgpu_texture_level_dimension(description->width, level);
	unsigned long height = xgpu_texture_level_dimension(description->height, level);
	unsigned long depth = xgpu_texture_level_dimension(description->depth, level);
	unsigned long total_units = description->compressed ? (height + 3) / 4 : height;
	uint64_t texels = (uint64_t)width * height * depth;
	int workers = texels >= DECODE_MT_MIN_TEXELS && total_units >= 4 ? decode_pool_ensure_init() : 0;

	if (workers > 0)
	{
		struct decode_job job;

		memset(&job, 0, sizeof(job));
		job.description = description;
		job.level = level;
		job.source = source;
		job.palette = palette;
		job.destination = destination;
		job.total_units = total_units;
		job.width = width;
		job.height = height;
		job.num_slices = (unsigned long)workers + 1ul;
		job.compressed = description->compressed ? 1 : 0;
		job.swap_rb = swap_rb;
		return decode_dispatch(&job);
	}
	if (description->compressed)
		xgpu_texture_decode_dxt(description, level, source, destination);
	else if (!xgpu_texture_decode_level(description, level, source, palette, destination))
		return 0;
	if (swap_rb)
	{
		size_t index, count = (size_t)width * height;

		for (index = 0; index < count; index++)
		{
			DWORD value = destination[index];

			destination[index] = (value & 0xff00ff00UL) | ((value >> 16) & 0xffUL) | ((value & 0xffUL) << 16);
		}
	}
	return 1;
}

static int decode_cubemap_level_parallel(const struct xgpu_texture_description *description, unsigned long level,
	const unsigned char *level_base, unsigned long face_size, const D3DCOLOR *palette, DWORD *destination,
	size_t face_texels)
{
	uint64_t total_texels = (uint64_t)face_texels * 6u;
	int workers = total_texels >= DECODE_MT_MIN_TEXELS ? decode_pool_ensure_init() : 0;
	unsigned long face;

	if (workers > 0)
	{
		struct decode_job job;

		memset(&job, 0, sizeof(job));
		job.description = description;
		job.level = level;
		job.source = level_base;
		job.palette = palette;
		job.destination = destination;
		job.face_size = face_size;
		job.face_texels = face_texels;
		job.compressed = description->compressed ? 1 : 0;
		job.cubemap = 1;
		return decode_dispatch(&job);
	}
	for (face = 0; face < 6; face++)
	{
		const unsigned char *face_source = level_base + face * face_size;
		DWORD *face_dest = destination + face * face_texels;

		if (description->compressed)
			xgpu_texture_decode_dxt(description, level, face_source, face_dest);
		else if (!xgpu_texture_decode_level(description, level, face_source, palette, face_dest))
			return 0;
	}
	return 1;
}

static double seconds(void);

/* Xbox texture formats with no alpha channel (hardware always samples alpha = 1.0) */
static int xbox_format_alpha_opaque(DWORD format)
{
	return format == 0x03ul || format == 0x05ul || format == 0x07ul ||
		format == 0x11ul || format == 0x1cul || format == 0x1eul;
}

/* Whether a stage's Custom Edition channel swizzle remaps a non-alpha channel into alpha */
static int stage_alpha_swizzled(uint32_t channels)
{
	return (channels & 0x100u) != 0u && ((channels >> 6) & 3u) != 3u;
}

/* Minimum alpha byte across decoded 32-bit BGRA/RGBA DWORD texels (alpha in bits 24..31) */
static int texels32_min_alpha(const DWORD *texels, size_t count)
{
	uint32_t least = 255u;
	size_t i;

	if (!texels || !count)
		return -1;
	for (i = 0; i < count && least; i++)
	{
		uint32_t a = (uint32_t)((texels[i] >> 24) & 0xffu);
		if (a < least)
			least = a;
	}
	return (int)least;
}

/* Minimum alpha byte across tightly packed RGBA8 bytes (alpha at byte offset +3) */
static int rgba8_min_alpha(const uint8_t *pixels, size_t count)
{
	uint32_t least = 255u;
	size_t i;

	if (!pixels || !count)
		return -1;
	for (i = 0; i < count && least; i++)
	{
		uint32_t a = pixels[i * 4u + 3u];
		if (a < least)
			least = a;
	}
	return (int)least;
}

/* Minimum mip-0 alpha [0..255] from raw Xbox texels in guest memory, or -1 if unknown/non-2D.
 * Matches textureGrad(..., 0, 0) in RT anyhit & OMM (mip 0 only). */
static int xbox_raw_mip0_min_alpha(const struct xgpu_texture_description *description, uint32_t channels,
	const unsigned char *base, uint64_t available_bytes, const D3DCOLOR *palette)
{
	struct xgpu_texture_description mip0;
	unsigned long level_sz;

	if (!description || description->cube_map || description->depth > 1ul ||
		!xgpu_texture_size_supported(description) || stage_alpha_swizzled(channels))
		return -1;
	if (xbox_format_alpha_opaque(description->format))
		return 255;
	if (!base)
		return -1;
	mip0 = *description;
	mip0.levels = 1ul;
	level_sz = xgpu_texture_level_size(&mip0, 0ul);
	if (!level_sz || (uint64_t)level_sz > available_bytes)
		return -1;
	if (mip0.format == FORMAT_PALETTIZED)
	{
		uint32_t least = 255u;
		unsigned long i;

		if (!palette)
			return -1;
		for (i = 0; i < level_sz && least; i++)
		{
			uint32_t a = (uint32_t)((palette[base[i]] >> 24) & 0xffu);
			if (a < least)
				least = a;
		}
		return (int)least;
	}
	return xgpu_texture_minimum_alpha(&mip0, base);
}

/* reads the texture's texels into it */
static void xbox_texture_upload(struct entry *entry, const D3DCOLOR *palette)
{
	const struct xgpu_texture_description *description = &entry->description;
	const unsigned char *base = host_pointer(entry->address);
	unsigned long faces = description->cube_map ? 6 : 1, face_size = xgpu_texture_face_size(description);
	unsigned long levels = xgpu_vulkan_image_description(entry->image)->levels, face, level;
	int blocks = description->compressed && !entry->decoded;
	/* (a 2D texture's first level written out) */
	int dump = cache.dump_folder && !description->cube_map && description->depth <= 1;
	unsigned int pass = coverage_pass(entry);
	struct xgpu_texture_coverage coverage;
	double started = pass ? seconds() : 0.0;

	if (description->cube_map || description->depth > 1ul || stage_alpha_swizzled(entry->channels))
		entry->min_alpha = -1;
	else if (xbox_format_alpha_opaque(description->format))
		entry->min_alpha = 255;
	else
		entry->min_alpha = -2;
	entry->min_alpha_gen = 0;
#ifdef HALO_ASTC
	if (description->compressed && description->depth <= 1 && cache.astc == 1 && !pass && astc_read(entry))
	{
		DWORD *converted;

		if (entry->min_alpha == -2)
			entry->min_alpha = (int16_t)xbox_raw_mip0_min_alpha(description, entry->channels, base, entry->size, palette);
		entry->min_alpha_gen = entry->generation;
		if (dump && (converted = converted_get(description->width * description->height)) != NULL)
		{
			xgpu_texture_decode_dxt(description, 0, base, converted);
			texture_dump(description, converted);
		}
		cache.statistics.bytes += entry->size;
		return;
	}
	/* (made again as it is drawn, decoded) */
	levels = xgpu_vulkan_image_description(entry->image)->levels;
	blocks = description->compressed && !entry->decoded;
#endif
	xgpu_texture_coverage_begin(&coverage, pass);
	if (description->cube_map && !blocks)
	{
		for (level = 0; level < levels; level++)
		{
			const unsigned char *level_base = base + xgpu_texture_level_offset(description, level);
			uint32_t width = (uint32_t)xgpu_texture_level_dimension(description->width, level);
			uint32_t height = (uint32_t)xgpu_texture_level_dimension(description->height, level);
			size_t face_texels = (size_t)width * height;
			DWORD *converted = converted_get(faces * face_texels);

			if (!converted || !decode_cubemap_level_parallel(description, level, level_base, face_size, palette,
				converted, face_texels))
			{
				xgpu_texture_coverage_end(&coverage);
				return;
			}
			for (face = 0; face < faces; face++)
			{
				xgpu_vulkan_image_upload(entry->image, (uint32_t)level, (uint32_t)face, 0, 0, 0, width, height, 1,
					converted + face * face_texels, width * 4, width * height * 4);
			}
		}
	}
	else
	{
		for (face = 0; face < faces; face++)
		{
			for (level = 0; level < levels; level++)
			{
				const unsigned char *source = base + face * face_size + xgpu_texture_level_offset(description, level);
				uint32_t width = (uint32_t)xgpu_texture_level_dimension(description->width, level);
				uint32_t height = (uint32_t)xgpu_texture_level_dimension(description->height, level);
				uint32_t depth = (uint32_t)xgpu_texture_level_dimension(description->depth, level);
				DWORD *converted;

				if (blocks)
				{
					uint32_t row = (uint32_t)xgpu_texture_level_pitch(description, level);

					if (!face && !level && entry->min_alpha == -2)
						entry->min_alpha = (int16_t)xbox_raw_mip0_min_alpha(description, entry->channels, base,
							entry->size, palette);
					xgpu_vulkan_image_upload(entry->image, (uint32_t)level, (uint32_t)face, 0, 0, 0, width, height, 1,
						source, row, 0);
					/* (decoded to be written out) */
					if (dump && !level && (converted = converted_get((size_t)width * height)) != NULL)
					{
						xgpu_texture_decode_dxt(description, level, source, converted);
						texture_dump(description, converted);
					}
					continue;
				}
				converted = converted_get((size_t)width * height * depth);
				if (!converted || !decode_level_parallel(description, level, source, palette, converted, 0))
				{
					xgpu_texture_coverage_end(&coverage);
					return;
				}
				if (dump && !level)
					texture_dump(description, converted);
				if (pass)
					xgpu_texture_coverage_level(&coverage, level, width, height, converted);
				if (!face && !level && entry->min_alpha == -2)
					entry->min_alpha = (int16_t)texels32_min_alpha(converted, (size_t)width * height);
				xgpu_vulkan_image_upload(entry->image, (uint32_t)level, (uint32_t)face, 0, 0, 0, width, height, depth,
					converted, width * 4, width * height * 4);
			}
		}
	}
	xgpu_texture_coverage_end(&coverage);
	if (entry->min_alpha == -2)
		entry->min_alpha = -1;
	entry->min_alpha_gen = entry->generation;
	if (pass)
	{
		cache.statistics.coverage++;
		cache.statistics.coverage_seconds += seconds() - started;
	}
	cache.statistics.bytes += entry->size;
}

static struct entry *xbox_entry_find(const struct xgpu_stream_texture_stage *stage, const D3DCOLOR *palette)
{
	const uint32_t *header = host_pointer(stage->resource);
	uint32_t data, format_word = stage->resource_format, size_word = stage->resource_size;
	BOOL palettized = ((format_word & D3DFORMAT_FORMAT_MASK) >> D3DFORMAT_FORMAT_SHIFT) == FORMAT_PALETTIZED;
	uint32_t hash = palettized ? palette_hash_watched(stage->palette, palette) : 0;
	struct entry **bucket, *entry, *oldest = NULL;
	unsigned long variants = 0;

	if (!header || !header[1])
		return NULL;
	data = header[1];
	bucket = &cache.buckets[bucket_index(data, format_word, size_word)];
	for (entry = *bucket; entry; entry = entry->next)
	{
		if (entry->kind != _entry_xbox || entry->data != data || entry->format_word != format_word ||
			entry->size_word != size_word || entry->channels != stage->target)
			continue;
		if (entry->palette_hash == hash)
			return entry;
		variants++;
		if (!oldest || entry->last_used < oldest->last_used)
			oldest = entry;
	}
	if (variants >= PALETTE_VARIANTS)
	{
		/* (a palette that keeps changing: the stalest copy is read again) */
		oldest->palette_hash = hash;
		oldest->generation = 0;
		oldest->content_hash = 0;
		oldest->content_hash_gen = 0;
		oldest->min_alpha = -2;
		oldest->min_alpha_gen = 0;
		/* (its thickness was the other palette's: the generation read again
		may be the one it was baked at) */
		thickness_forget(oldest);
		return oldest;
	}
	entry = calloc(1, sizeof(*entry));
	if (!entry)
		return NULL;
	entry->kind = _entry_xbox;
	entry->min_alpha = -2;
	entry->data = data;
	entry->format_word = format_word;
	entry->size_word = size_word;
	entry->palette_hash = hash;
	entry->channels = stage->target;
	xgpu_texture_describe(format_word, size_word, &entry->description);
	entry->address = CONTIGUOUS_BASE | data;
#ifdef HALO_ASTC
	/* (made ASTC from the start where it most likely will be: most DXT1
	textures transcode exactly, most DXT3 and DXT5 ones wait for a worker) */
	entry->astc = entry->description.compressed && entry->description.depth <= 1 && astc_wanted() &&
		entry->description.format == 0x0c && !coverage_pass(entry);
#endif
	/* (one larger than the device takes is never drawn, nor one outside the
	contiguous memory) */
	if (xgpu_texture_size_supported(&entry->description))
	{
		uint64_t size = (uint64_t)xgpu_texture_face_size(&entry->description) * (entry->description.cube_map ? 6 : 1);

		if (size && entry->address >= CONTIGUOUS_BASE && (uint64_t)entry->address + size <=
			(uint64_t)CONTIGUOUS_BASE + CONTIGUOUS_SIZE)
			entry->size = (uint32_t)size;
	}
	if (entry->size)
		entry->image = xbox_texture_make(entry);
	if (!entry->size || !entry->image)
		host_logf(HOST_LOG_WARN, "vulkan: a %lux%lux%lu texture of format %02x at %08x is not drawn",
			entry->description.width, entry->description.height, entry->description.depth,
			(unsigned)entry->description.format, data);
	entry->next = *bucket;
	*bucket = entry;
	cache.statistics.made++;
	return entry;
}

static struct entry *xbox_entry_current(const struct xgpu_stream_texture_stage *stage, const D3DCOLOR **palette_out);

/* the guest's pages of a range are mapped and readable (looked at on whole
host pages, the extent's limits: no further). Without the base register
(the low 4 GB: the Steam Frame's and x86-64's guests) the memory layer keeps
no such account: the Xbox's contiguous window is mapped whole, and other
ranges are mapped if mincore finds their pages. The memory the guest's
heaps and image come from (host_memory.c's pools, its image's range, and
the window) is mapped from the start to the end, reserved where it is not
in use, so mincore would find every page of a range inside one of them
(host_low_owns, which takes no lock and makes no system call): each stage
of each draw asked the kernel, which was a noticeable part of the render
thread's time on the Steam Frame. */
static BOOL readable(uint32_t address, uint32_t size)
{
	uint64_t page = host_page_size();
	uint64_t first = address & ~(page - 1), last = ((uint64_t)address + size + page - 1) & ~(page - 1);

	if (!address || last > 0xffffffffu)
		return FALSE;
#ifdef HALO_GUEST_BASE
	{
		uint32_t start, end;

		return host_memory_readable_extent(address, size, (uint32_t)first, (uint32_t)last, &start, &end) != 0;
	}
#else
	if ((uint64_t)address >= CONTIGUOUS_BASE && (uint64_t)address + size <= (uint64_t)CONTIGUOUS_BASE + CONTIGUOUS_SIZE)
		return TRUE;
	if (host_low_owns(host_address((uint32_t)first), (size_t)(last - first)))
		return TRUE;
	{
		unsigned char residency[64];
		uint64_t at;

		/* (ENOMEM for a page that is not mapped) */
		for (at = first; at < last; at += page * sizeof(residency))
		{
			uint64_t length = last - at < page * sizeof(residency) ? last - at : page * sizeof(residency);

			if (mincore(host_pointer((uint32_t)at), (size_t)length, residency) != 0)
				return FALSE;
		}
		return TRUE;
	}
#endif
}

static struct xgpu_vulkan_image *xbox_texture_get(const struct xgpu_stream_texture_stage *stage)
{
	struct entry *entry = xbox_entry_current(stage, NULL);

	return entry ? entry->image : NULL;
}

/* the stage's texture's entry, its texels as the guest's memory has them now
(palette: its palette, NULL none) */
static struct entry *xbox_entry_current(const struct xgpu_stream_texture_stage *stage, const D3DCOLOR **palette_out)
{
	/* (the palette's pages looked at only where it is read: a palettized
	texture's, or the caller's; only P8 texels read it) */
	BOOL palettized = ((stage->resource_format & D3DFORMAT_FORMAT_MASK) >> D3DFORMAT_FORMAT_SHIFT) == FORMAT_PALETTIZED;
	const D3DCOLOR *palette = (palettized || palette_out) && readable(stage->palette, 256 * sizeof(D3DCOLOR)) ?
		host_pointer(stage->palette) : NULL;
	struct entry *entry;
	uint32_t serial, generation;

	if (palette_out)
		*palette_out = palette;
	if (!readable(stage->resource, 5 * sizeof(uint32_t)))
		return NULL;
	/* (what is read of the guest's memory, for a recording) */
	if (host_render_record_active)
	{
		host_render_record_note(stage->resource, 5 * sizeof(uint32_t));
		if (palette && palettized)
			host_render_record_note(stage->palette, 256 * sizeof(D3DCOLOR));
	}
	entry = xbox_entry_find(stage, palette);
	if (!entry || !entry->image)
		return NULL;
	entry->last_used = cache.frame;
	serial = host_memory_watch_serial();
	if (entry->generation && entry->watched_serial == serial)
		return entry;
	generation = host_memory_watch_generation(entry->address, entry->size);
	if ((!entry->generation || generation > entry->generation) && readable(entry->address, entry->size))
	{
		if (entry->generation)
			cache.statistics.remade++;
		/* protect first, so a write racing with the reading is noticed */
		host_memory_watch_protect(entry->address, entry->size);
		entry->generation = host_memory_watch_generation(entry->address, entry->size);
		if (!entry->generation)
			entry->generation = 1;
		entry->content_hash = 0;
		entry->content_hash_gen = 0;
		entry->min_alpha = -2;
		entry->min_alpha_gen = 0;
		if (host_render_record_active)
			host_render_record_note(entry->address, entry->size);
		xbox_texture_upload(entry, palette);
	}
	entry->watched_serial = serial;
	return entry;
}

/* ---------- the effects' thickness (xgpu_vulkan_effects.h) */

static double seconds(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (double)now.tv_sec + (double)now.tv_nsec * 1.0e-9;
}

/* what a bake is made from: the first level's texels as the guest had them
when it was asked for, and the palette (a copy each: the worker reads
nothing of the guest's) */
struct thickness_input
{
	struct xgpu_texture_description description;
	int has_palette;
	D3DCOLOR palette[256];
	unsigned char texels[];
};

/* (on a worker) */
static int thickness_decode(const struct xgpu_vulkan_thickness_job *job, uint32_t *texels)
{
	const struct thickness_input *input = job->input;

	if (input->description.compressed)
	{
		xgpu_texture_decode_dxt(&input->description, 0, input->texels, (DWORD *)texels);
		return 1;
	}
	return xgpu_texture_decode_level(&input->description, 0, input->texels, input->has_palette ? input->palette : NULL,
		(DWORD *)texels) != 0;
}

/* the entry's thickness asked of the workers, from its first level's texels
(as they are now: the entry made current first); taken as failed at this
generation where it cannot be (a cube, a volume, too large, out of memory) */
static void thickness_request(struct entry *entry, const D3DCOLOR *palette)
{
	const struct xgpu_texture_description *description = &entry->description;
	uint32_t width = (uint32_t)description->width, height = (uint32_t)description->height;
	const unsigned char *source = host_pointer(entry->address);
	unsigned long offset = xgpu_texture_level_offset(description, 0), bytes = xgpu_texture_level_size(description, 0);
	struct xgpu_vulkan_thickness_job *job;
	struct thickness_input *input;
	static int unqueued_said;

	thickness_forget(entry);
	entry->thickness_failed = entry->generation;
	if (description->cube_map || description->depth > 1 || !source || !width || !height ||
		width > XGPU_VULKAN_THICKNESS_LARGEST || height > XGPU_VULKAN_THICKNESS_LARGEST || !bytes ||
		(uint64_t)offset + bytes > entry->size)
		return;
	job = calloc(1, sizeof(*job));
	input = malloc(sizeof(*input) + bytes);
	if (!job || !input)
	{
		free(job);
		free(input);
		return;
	}
	input->description = *description;
	input->has_palette = palette != NULL;
	if (palette)
		memcpy(input->palette, palette, sizeof(input->palette));
	memcpy(input->texels, source + offset, bytes);
	job->width = width;
	job->height = height;
	job->decode = thickness_decode;
	job->input = input;
	job->owner = entry;
	job->generation = entry->generation;
	if (!xgpu_vulkan_thickness_submit(job))
	{
		if (!unqueued_said)
			host_logf(HOST_LOG_WARN, "vulkan: the effects' thickness workers could not be started: "
				"effects drawn without their thickness");
		unqueued_said = 1;
		xgpu_vulkan_thickness_free(job);
		return;
	}
	entry->thickness_job = job;
	entry->thickness_failed = 0;
}

/* a bake come back (on the render thread): its image made, where its entry
still wants it (not let go of, its texels those it was baked from) */
static void thickness_land(struct xgpu_vulkan_thickness_job *job)
{
	struct entry *entry = job->owner;
	struct xgpu_vulkan_image_description made;
	double started = seconds();

	cache.statistics.thickness_seconds += job->seconds;
	if (!entry)
		return;
	entry->thickness_job = NULL;
	if (job->generation != entry->generation)
		return;
	entry->thickness_failed = job->generation;
	if (!job->thickness)
		return;
	memset(&made, 0, sizeof(made));
	made.type = XGPU_VULKAN_IMAGE_2D;
	made.format = XGPU_VULKAN_FORMAT_RGBA8;
	made.usage = XGPU_VULKAN_USAGE_SAMPLED;
	made.width = job->width;
	made.height = job->height;
	made.depth_or_layers = 1;
	made.levels = 1;
	entry->thickness = xgpu_vulkan_image_create(&made);
	if (!entry->thickness)
		return;
	xgpu_vulkan_image_upload(entry->thickness, 0, 0, 0, 0, 0, job->width, job->height, 1, job->thickness,
		job->width * 4, 0);
	entry->thickness_generation = job->generation;
	entry->thickness_failed = 0;
	/* (the streams that found none look again) */
	cache.thickness_epoch++;
	cache.statistics.thickness++;
	cache.statistics.thickness_landing_seconds += seconds() - started;
}

/* the bakes come back landed, as many as come to bytes of their images at
most (at least one; 0: all of them) */
static void thickness_collect(uint64_t bytes)
{
	struct xgpu_vulkan_thickness_job *job;
	uint64_t landed = 0;

	while ((!bytes || landed < bytes) && (job = xgpu_vulkan_thickness_finished()) != NULL)
	{
		landed += (uint64_t)job->width * job->height * 4;
		thickness_land(job);
		xgpu_vulkan_thickness_free(job);
	}
}

struct xgpu_vulkan_image *xgpu_vulkan_textures_thickness(const struct xgpu_stream_texture_stage *stage)
{
	const D3DCOLOR *palette;
	struct entry *entry;

	if (stage->source != XGPU_SOURCE_TEXTURE || !stage->resource || !(entry = xbox_entry_current(stage, &palette)))
		return NULL;
	/* (texels never read, their pages not readable: nothing to bake from,
	and not to be read here either) */
	if (!entry->generation)
		return NULL;
	if (entry->thickness && entry->thickness_generation == entry->generation)
		return entry->thickness;
	if (entry->thickness_failed && entry->thickness_failed == entry->generation)
		return NULL;
	/* (on its way: none until it comes back, the epoch moving on then) */
	if (entry->thickness_job && entry->thickness_job->generation == entry->generation)
		return NULL;
	thickness_request(entry, palette);
	return NULL;
}

uint32_t xgpu_vulkan_textures_thickness_settle(double seconds_most)
{
	uint32_t before = cache.statistics.thickness;

	xgpu_vulkan_thickness_wait(seconds_most);
	thickness_collect(0);
	return cache.statistics.thickness - before;
}

uint32_t xgpu_vulkan_textures_thickness_epoch(void)
{
	return cache.thickness_epoch;
}

/* ---------- images */

static struct xgpu_vulkan_image *image_get(const struct xgpu_stream_texture_stage *stage)
{
	struct entry **bucket = &cache.buckets[bucket_index(stage->resource, 0, 1)];
	struct entry *entry;
	const void *pixels = host_pointer(stage->data);
	uint32_t width = stage->width, height = stage->height;
	/* (XGPU_IMAGE_RGBA, xgpu_images.h: 4 bytes a pixel) */
	uint32_t texel = 4;
	uint64_t bytes;
	struct xgpu_stream_image_texels texels;
	struct xgpu_texture_description texels_description;

	if (stage->resource_format == XGPU_GALAXY_IMAGE_FORMAT)
	{
		const struct xgpu_galaxy_block *block = host_pointer(stage->data);
		uint64_t rows;

		if (!block || !readable(stage->data, sizeof(*block)) || block->magic != XGPU_GALAXY_MAGIC ||
			block->version != XGPU_GALAXY_VERSION || block->instance_count > 2000000u)
			return NULL;
		rows = (uint64_t)block->instance_count * 16;
		if (rows > 0xffffffffu || (rows && !readable(block->instance_data, (uint32_t)rows)))
			return NULL;
		if (host_render_record_active)
		{
			host_render_record_note(stage->data, sizeof(*block));
			if (rows)
				host_render_record_note(block->instance_data, (uint32_t)rows);
		}
		return xgpu_vulkan_galaxy_image(stage);
	}

	/* (an XGPU_STREAM_IMAGE_RGBA_LEVELS image's levels as stored, each after
	the one before; an XGPU_STREAM_IMAGE_TEXELS image's decoded from its
	texels; another's first, its others made from it here) */
	bytes = xgpu_stream_image_bytes(stage);
	if (stage->resource_format == XGPU_STREAM_IMAGE_TEXELS)
	{
		if (!pixels || !bytes || !readable(stage->data, sizeof(texels)))
			return NULL;
		memcpy(&texels, pixels, sizeof(texels));
		if (texels.magic != XGPU_STREAM_IMAGE_TEXELS_MAGIC || texels.width != width || texels.height != height ||
			xgpu_texture_texels_describe(texels.format, texels.width, texels.height, texels.pitch, texels.levels,
				texels.bytes, &texels_description) != stage->levels || !readable(texels.texels, texels.bytes))
			return NULL;
	}
	else if (!pixels || !bytes || bytes > 0xffffffffu || !readable(stage->data, (uint32_t)bytes))
		return NULL;
	for (entry = *bucket; entry; entry = entry->next)
	{
		if (entry->kind == _entry_image && entry->data == stage->resource)
			break;
	}
	if (!entry)
	{
		entry = calloc(1, sizeof(*entry));
		if (!entry)
			return NULL;
		entry->kind = _entry_image;
		entry->data = stage->resource;
		entry->min_alpha = -2;
		entry->next = *bucket;
		*bucket = entry;
	}
	entry->last_used = cache.frame;
	if (entry->image && entry->format_word == stage->resource_size)
		return entry->image;
	/* (its pixels changed, or it is another image of the number's) */
	if (!entry->image || entry->description.width != width || entry->description.height != height ||
		entry->description.levels != stage->levels || entry->size_word != stage->resource_format)
	{
		struct xgpu_vulkan_image_description made;
		uint32_t most = levels_most(width, height, 1);

		if (entry->image)
			xgpu_vulkan_image_destroy(entry->image);
		memset(&made, 0, sizeof(made));
		made.type = XGPU_VULKAN_IMAGE_2D;
		made.format = XGPU_VULKAN_FORMAT_RGBA8;
		made.usage = XGPU_VULKAN_USAGE_SAMPLED;
		made.width = width;
		made.height = height;
		made.depth_or_layers = 1;
		made.levels = stage->levels > 1 ? (stage->levels < most ? stage->levels : most) : 1;
		entry->image = xgpu_vulkan_image_create(&made);
		entry->description.width = width;
		entry->description.height = height;
		entry->description.levels = stage->levels;
		entry->size_word = stage->resource_format;
		if (!entry->image)
			return NULL;
	}
	entry->format_word = stage->resource_size;
	entry->content_hash = 0;
	entry->content_hash_gen = 0;
	entry->min_alpha = -2;
	entry->min_alpha_gen = 0;
	if (stage->resource_format == XGPU_STREAM_IMAGE_TEXELS)
	{
		const unsigned char *source = host_pointer(texels.texels);
		uint32_t level, most = levels_most(width, height, 1);
		/* (the image's, as it was made above) */
		uint32_t levels = stage->levels > 1 ? (stage->levels < most ? stage->levels : most) : 1;

		if (host_render_record_active)
		{
			host_render_record_note(stage->data, sizeof(texels));
			host_render_record_note(texels.texels, texels.bytes);
		}
		for (level = 0; level < levels; level++)
		{
			uint32_t level_width = width >> level ? width >> level : 1;
			uint32_t level_height = height >> level ? height >> level : 1;
			const unsigned char *level_source = source + xgpu_texture_level_offset(&texels_description, level);
			DWORD *converted = converted_get((size_t)level_width * level_height);

			/* (drawn again as it is next used) */
			if (!converted || !decode_level_parallel(&texels_description, level, level_source, NULL, converted, 1))
			{
				entry->format_word = 0;
				entry->min_alpha = -2;
				entry->min_alpha_gen = 0;
				return NULL;
			}
			if (!level)
				entry->min_alpha = (int16_t)texels32_min_alpha(converted, (size_t)level_width * level_height);
			xgpu_vulkan_image_upload(entry->image, level, 0, 0, 0, 0, level_width, level_height, 1, converted,
				level_width * texel, 0);
		}
		entry->min_alpha_gen = stage->resource_size;
	}
	else if (stage->resource_format == XGPU_STREAM_IMAGE_RGBA_LEVELS)
	{
		const unsigned char *level_pixels = pixels;
		uint32_t level, most = levels_most(width, height, 1);
		/* (the image's, as it was made above) */
		uint32_t levels = stage->levels > 1 ? (stage->levels < most ? stage->levels : most) : 1;

		if (host_render_record_active)
			host_render_record_note(stage->data, (uint32_t)bytes);
		for (level = 0; level < levels; level++)
		{
			uint32_t level_width = width >> level ? width >> level : 1;
			uint32_t level_height = height >> level ? height >> level : 1;

			if (!level)
				entry->min_alpha = (int16_t)rgba8_min_alpha(level_pixels, (size_t)level_width * level_height);
			xgpu_vulkan_image_upload(entry->image, level, 0, 0, 0, 0, level_width, level_height, 1, level_pixels,
				level_width * texel, 0);
			level_pixels += (size_t)level_width * level_height * texel;
		}
		entry->min_alpha_gen = stage->resource_size;
	}
	else
	{
		if (host_render_record_active)
			host_render_record_note(stage->data, (uint32_t)bytes);
		entry->min_alpha = (int16_t)rgba8_min_alpha((const uint8_t *)pixels, (size_t)width * height);
		entry->min_alpha_gen = stage->resource_size;
		xgpu_vulkan_image_upload(entry->image, 0, 0, 0, 0, 0, width, height, 1, pixels, width * texel, 0);
		if (stage->levels > 1)
			xgpu_vulkan_image_make_levels(entry->image, 1);
	}
	cache.statistics.images++;
	cache.statistics.bytes += bytes;
	return entry->image;
}

/* ---------- the cache */

struct xgpu_vulkan_image *xgpu_vulkan_textures_get(const struct xgpu_stream_texture_stage *stage)
{
	if (stage->source == XGPU_STREAM_SOURCE_IMAGE)
		return image_get(stage);
	return stage->resource ? xbox_texture_get(stage) : NULL;
}

struct xgpu_vulkan_image *xgpu_vulkan_textures_header(uint32_t header)
{
	struct xgpu_stream_texture_stage stage;
	const uint32_t *words;

	if (!readable(header, 5 * sizeof(uint32_t)))
		return NULL;
	words = host_pointer(header);
	memset(&stage, 0, sizeof(stage));
	stage.source = XGPU_SOURCE_TEXTURE;
	stage.resource = header;
	stage.resource_format = words[3];
	stage.resource_size = words[4];
	return xbox_texture_get(&stage);
}

static uint64_t texture_fnv1a(uint64_t hash, const void *bytes, size_t size)
{
	const unsigned char *at = bytes;
	const uint64_t prime = 0x100000001b3ull;
	size_t limit = size & ~(size_t)3u;
	size_t k = 0;

	for (; k < limit; k += 4)
	{
		hash = (hash ^ at[k]) * prime;
		hash = (hash ^ at[k + 1]) * prime;
		hash = (hash ^ at[k + 2]) * prime;
		hash = (hash ^ at[k + 3]) * prime;
	}
	for (; k < size; k++)
		hash = (hash ^ at[k]) * prime;
	return hash;
}

uint64_t xgpu_vulkan_textures_content_hash(const struct xgpu_stream_texture_stage *stage)
{
	uint64_t hash = 0xcbf29ce484222325ull;

	if (!stage || stage->source == XGPU_STREAM_SOURCE_NONE)
		return 0;
	if (stage->source == XGPU_STREAM_SOURCE_IMAGE)
	{
		struct entry **bucket = &cache.buckets[bucket_index(stage->resource, 0, 1)];
		struct entry *entry = NULL;
		uint32_t meta[5];
		uint64_t bytes;

		if (stage->resource_format == XGPU_GALAXY_IMAGE_FORMAT)
		{
			meta[0] = 3u;
			meta[1] = stage->width;
			meta[2] = stage->height;
			meta[3] = stage->levels;
			meta[4] = stage->resource_size;
			hash = texture_fnv1a(hash, meta, sizeof(meta));
			return hash ? hash : 1ull;
		}
		for (entry = *bucket; entry; entry = entry->next)
		{
			if (entry->kind == _entry_image && entry->data == stage->resource)
				break;
		}
		if (entry && entry->content_hash && entry->format_word == stage->resource_size &&
			entry->content_hash_gen == stage->resource_size)
			return entry->content_hash;
		bytes = xgpu_stream_image_bytes(stage);
		if (!stage->data || !bytes)
			return 0;
		meta[0] = (uint32_t)_entry_image + 1u;
		meta[1] = stage->width;
		meta[2] = stage->height;
		meta[3] = stage->levels;
		meta[4] = stage->resource_format;
		hash = texture_fnv1a(hash, meta, sizeof(meta));
		if (stage->resource_format == XGPU_STREAM_IMAGE_TEXELS)
		{
			struct xgpu_stream_image_texels texels;
			struct xgpu_texture_description desc;
			const void *header_ptr = host_pointer(stage->data);
			unsigned long mip0_offset, mip0_bytes;

			if (!header_ptr || !readable(stage->data, sizeof(texels)))
				return 0;
			memcpy(&texels, header_ptr, sizeof(texels));
			if (texels.magic != XGPU_STREAM_IMAGE_TEXELS_MAGIC || texels.width != stage->width ||
				texels.height != stage->height ||
				xgpu_texture_texels_describe(texels.format, texels.width, texels.height, texels.pitch, texels.levels,
					texels.bytes, &desc) != stage->levels || !texels.bytes || !readable(texels.texels, texels.bytes))
				return 0;
			{
				uint32_t tmeta[3] = { texels.format, texels.pitch, texels.bytes };

				hash = texture_fnv1a(hash, tmeta, sizeof(tmeta));
			}
			mip0_offset = xgpu_texture_level_offset(&desc, 0);
			mip0_bytes = xgpu_texture_level_size(&desc, 0);
			if (mip0_bytes && (uint64_t)mip0_offset + mip0_bytes <= texels.bytes)
			{
				const unsigned char *src = host_pointer(texels.texels);

				if (src)
					hash = texture_fnv1a(hash, src + mip0_offset, mip0_bytes);
			}
		}
		else
		{
			uint64_t mip0 = (uint64_t)stage->width * stage->height * 4u;

			if (!mip0 || mip0 > bytes || mip0 > 0xffffffffu || !readable(stage->data, (uint32_t)mip0))
				return 0;
			{
				const void *pixels = host_pointer(stage->data);

				if (!pixels)
					return 0;
				hash = texture_fnv1a(hash, pixels, (size_t)mip0);
			}
		}
		if (!hash)
			hash = 1ull;
		if (entry && entry->format_word == stage->resource_size)
		{
			entry->content_hash = hash;
			entry->content_hash_gen = stage->resource_size;
		}
		return hash;
	}
	if (stage->source == XGPU_STREAM_SOURCE_TEXTURE)
	{
		const uint32_t *header;
		uint32_t data, format_word = stage->resource_format, size_word = stage->resource_size;
		BOOL palettized = ((format_word & D3DFORMAT_FORMAT_MASK) >> D3DFORMAT_FORMAT_SHIFT) == FORMAT_PALETTIZED;
		const D3DCOLOR *palette;
		uint32_t pal_hash, address;
		struct entry **bucket, *entry;
		struct xgpu_texture_description desc;
		unsigned long faces, face_size, mip0_offset, mip0_bytes, face;
		uint64_t total_size;
		uint32_t meta[8];

		if (!stage->resource || !readable(stage->resource, 5 * sizeof(uint32_t)))
			return 0;
		header = host_pointer(stage->resource);
		if (!header || !header[1])
			return 0;
		data = header[1];
		palette = palettized && readable(stage->palette, 256 * sizeof(D3DCOLOR)) ?
			host_pointer(stage->palette) : NULL;
		pal_hash = palettized ? palette_hash_watched(stage->palette, palette) : 0;
		bucket = &cache.buckets[bucket_index(data, format_word, size_word)];
		for (entry = *bucket; entry; entry = entry->next)
		{
			if (entry->kind == _entry_xbox && entry->data == data && entry->format_word == format_word &&
				entry->size_word == size_word && entry->channels == stage->target && entry->palette_hash == pal_hash)
				break;
		}
		if (entry && entry->content_hash && entry->generation && entry->content_hash_gen == entry->generation)
		{
			uint32_t serial = host_memory_watch_serial();

			if (entry->watched_serial == serial ||
				host_memory_watch_generation(entry->address, entry->size) <= entry->generation)
				return entry->content_hash;
		}
		xgpu_texture_describe(format_word, size_word, &desc);
		if (!xgpu_texture_size_supported(&desc))
			return 0;
		faces = desc.cube_map ? 6 : 1;
		face_size = xgpu_texture_face_size(&desc);
		total_size = (uint64_t)face_size * faces;
		address = CONTIGUOUS_BASE | data;
		if (!total_size || address < CONTIGUOUS_BASE ||
			(uint64_t)address + total_size > (uint64_t)CONTIGUOUS_BASE + CONTIGUOUS_SIZE)
			return 0;
		meta[0] = (uint32_t)_entry_xbox + 1u;
		meta[1] = (uint32_t)desc.width;
		meta[2] = (uint32_t)desc.height;
		meta[3] = (uint32_t)desc.depth;
		meta[4] = (uint32_t)desc.levels;
		meta[5] = (uint32_t)desc.format | (desc.cube_map ? 0x10000u : 0u);
		meta[6] = stage->target;
		meta[7] = pal_hash;
		hash = texture_fnv1a(hash, meta, sizeof(meta));
		mip0_offset = xgpu_texture_level_offset(&desc, 0);
		mip0_bytes = xgpu_texture_level_size(&desc, 0);
		if (mip0_bytes && mip0_offset + mip0_bytes <= face_size && readable(address, (uint32_t)total_size))
		{
			const unsigned char *base = host_pointer(address);

			if (base)
			{
				for (face = 0; face < faces; face++)
					hash = texture_fnv1a(hash, base + face * face_size + mip0_offset, mip0_bytes);
			}
		}
		if (!hash)
			hash = 1ull;
		if (entry && entry->generation)
		{
			entry->content_hash = hash;
			entry->content_hash_gen = entry->generation;
		}
		return hash;
	}
	return 0;
}

uint64_t xgpu_vulkan_rt_texture_slot_hash(uint32_t slot)
{
	const struct xgpu_stream_texture_stage *stage = xgpu_vulkan_rt_texture_stage(slot);

	return stage ? xgpu_vulkan_textures_content_hash(stage) : 0;
}

int xgpu_vulkan_texture_stage_min_alpha(const struct xgpu_stream_texture_stage *stage)
{
	if (!stage || stage->source == XGPU_STREAM_SOURCE_NONE)
		return -1;
	if (stage->source == XGPU_STREAM_SOURCE_TEXTURE)
	{
		const uint32_t *header;
		uint32_t data, format_word = stage->resource_format, size_word = stage->resource_size;
		BOOL palettized = ((format_word & D3DFORMAT_FORMAT_MASK) >> D3DFORMAT_FORMAT_SHIFT) == FORMAT_PALETTIZED;
		const D3DCOLOR *palette;
		uint32_t pal_hash;
		struct entry **bucket, *entry;
		struct xgpu_texture_description desc;
		int entry_fresh = 0, min_a = -1;

		if (stage_alpha_swizzled(stage->target))
			return -1;
		if (!stage->resource || !readable(stage->resource, 5u * sizeof(uint32_t)))
			return -1;
		header = host_pointer(stage->resource);
		if (!header)
			return -1;
		data = header[1];
		if (!data)
			return -1;
		palette = palettized && readable(stage->palette, 256u * sizeof(D3DCOLOR)) ?
			host_pointer(stage->palette) : NULL;
		pal_hash = palettized ? palette_hash_watched(stage->palette, palette) : 0u;
		bucket = &cache.buckets[bucket_index(data, format_word, size_word)];
		for (entry = *bucket; entry; entry = entry->next)
		{
			if (entry->kind == _entry_xbox && entry->data == data && entry->format_word == format_word &&
				entry->size_word == size_word && entry->channels == stage->target && entry->palette_hash == pal_hash)
				break;
		}
		if (entry && entry->generation)
		{
			uint32_t serial = host_memory_watch_serial();

			entry_fresh = entry->watched_serial == serial ||
				host_memory_watch_generation(entry->address, entry->size) <= entry->generation;
			if (entry_fresh && entry->min_alpha != -2 && entry->min_alpha_gen == entry->generation)
				return entry->min_alpha;
		}
		xgpu_texture_describe(format_word, size_word, &desc);
		if (desc.cube_map || desc.depth > 1ul || !xgpu_texture_size_supported(&desc))
		{
			min_a = -1;
		}
		else if (xbox_format_alpha_opaque(desc.format))
		{
			min_a = 255;
		}
		else
		{
			struct xgpu_texture_description mip0 = desc;
			unsigned long level_sz;
			uint32_t address;

			mip0.levels = 1ul;
			level_sz = xgpu_texture_level_size(&mip0, 0ul);
			address = CONTIGUOUS_BASE | data;
			if (level_sz && level_sz <= 0xfffffffful &&
				(uint64_t)address + level_sz <= (uint64_t)CONTIGUOUS_BASE + CONTIGUOUS_SIZE &&
				readable(address, (uint32_t)level_sz))
			{
				const unsigned char *src = host_pointer(address);

				if (src)
					min_a = xbox_raw_mip0_min_alpha(&desc, stage->target, src, (uint64_t)level_sz, palette);
			}
		}
		if (entry_fresh)
		{
			entry->min_alpha = (int16_t)min_a;
			entry->min_alpha_gen = entry->generation;
		}
		return min_a;
	}
	if (stage->source == XGPU_STREAM_SOURCE_IMAGE)
	{
		struct entry **bucket = &cache.buckets[bucket_index(stage->resource, 0, 1)];
		struct entry *entry = NULL;
		int min_a = -1;

		if (stage->resource_format == XGPU_GALAXY_IMAGE_FORMAT)
			return -1;
		for (entry = *bucket; entry; entry = entry->next)
		{
			if (entry->kind == _entry_image && entry->data == stage->resource)
				break;
		}
		if (entry && entry->min_alpha != -2 && entry->format_word == stage->resource_size &&
			entry->min_alpha_gen == stage->resource_size)
			return entry->min_alpha;
		if (stage->resource_format == XGPU_STREAM_IMAGE_TEXELS)
		{
			struct xgpu_stream_image_texels texels;
			struct xgpu_texture_description desc;
			unsigned long level_sz;

			if (stage->data && readable(stage->data, (uint32_t)sizeof(texels)))
			{
				const void *hdr_ptr = host_pointer(stage->data);

				if (hdr_ptr)
				{
					memcpy(&texels, hdr_ptr, sizeof(texels));
					if (texels.magic == XGPU_STREAM_IMAGE_TEXELS_MAGIC &&
						texels.width == stage->width && texels.height == stage->height &&
						xgpu_texture_texels_describe(texels.format, texels.width, texels.height,
							texels.pitch, texels.levels, texels.bytes, &desc) == stage->levels)
					{
						if (xbox_format_alpha_opaque(desc.format))
						{
							min_a = 255;
						}
						else
						{
							desc.levels = 1ul;
							level_sz = xgpu_texture_level_size(&desc, 0ul);
							if (level_sz && level_sz <= texels.bytes &&
								readable(texels.texels, (uint32_t)level_sz))
							{
								const unsigned char *src = host_pointer(texels.texels);

								if (src)
									min_a = xgpu_texture_minimum_alpha(&desc, src);
							}
						}
					}
				}
			}
		}
		else if (stage->resource_format == 0u || stage->resource_format == XGPU_STREAM_IMAGE_RGBA_LEVELS)
		{
			uint64_t px_count = (uint64_t)stage->width * (uint64_t)stage->height;
			uint64_t bytes = px_count * 4u;

			if (stage->data && px_count && stage->width <= 4096u && stage->height <= 4096u &&
				bytes <= 0xffffffffu && readable(stage->data, (uint32_t)bytes))
			{
				const uint8_t *src = host_pointer(stage->data);

				if (src)
					min_a = rgba8_min_alpha(src, (size_t)px_count);
			}
		}
		if (entry && entry->format_word == stage->resource_size)
		{
			entry->min_alpha = (int16_t)min_a;
			entry->min_alpha_gen = stage->resource_size;
		}
		return min_a;
	}
	return -1;
}

/* an idle entry kept for its thickness: one baked from its texels as the
guest still has them (none of its pages written since they were read).
The thicknesses are baked as the map is prepared so that play does not
bake them (a millisecond or so each on the Steam Frame, in the frames
with the most effects); let go with an idle texture, an effect's bitmap
not seen for half a minute (a grenade's smoke) was baked again at the
next explosion. Kept, it goes once the guest writes its pages (the next
map, or another texture read into them): its texels are no longer the
ones baked. */
static int thickness_keeps(const struct entry *entry)
{
	return entry->thickness && entry->thickness_generation == entry->generation &&
		(entry->watched_serial == host_memory_watch_serial() ||
			host_memory_watch_generation(entry->address, entry->size) <= entry->generation);
}

void xgpu_vulkan_textures_frame_end(void)
{
	unsigned long index;
	uint64_t idle_since;
	double now = seconds();

	cache.frame++;
	xgpu_vulkan_galaxy_frame_end();
	astc_finished();
	/* (the bakes come back, a few images' worth a frame) */
	thickness_collect(THICKNESS_LANDED_BYTES);
	if (now < cache.next_sweep)
		return;
	cache.next_sweep = now + SWEEP_SECONDS;
	/* the textures not drawn since the look half a minute ago (none before
	the first looks, which find frame 0) */
	idle_since = cache.sweep_frames[cache.sweeps % SWEEP_COUNT];
	cache.sweep_frames[cache.sweeps % SWEEP_COUNT] = cache.frame;
	cache.sweeps++;
	for (index = 0; index < BUCKET_COUNT; index++)
	{
		struct entry **link = &cache.buckets[index];

		while (*link)
		{
			struct entry *entry = *link;

			if (entry->last_used < idle_since && !thickness_keeps(entry))
			{
				*link = entry->next;
				image_release(entry);
				thickness_forget(entry);
				free(entry);
			}
			else
			{
				link = &entry->next;
			}
		}
	}
}

void xgpu_vulkan_textures_statistics_peek(struct xgpu_vulkan_texture_statistics *statistics)
{
	*statistics = cache.statistics;
}

void xgpu_vulkan_textures_statistics(struct xgpu_vulkan_texture_statistics *statistics)
{
	*statistics = cache.statistics;
	memset(&cache.statistics, 0, sizeof(cache.statistics));
}
