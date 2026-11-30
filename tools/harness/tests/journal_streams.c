/* A map's preparation's record played back reads vertex streams only where
they are now (#1169, #1450: port/linux/src/d3d8_device.c's
journal_stream_keep, journal_stream_place and journal_streams_usable, and
xbox_memory.c's platform_contiguous_readable, compiled from the sources). A
draw recorded from a block of the contiguous window (XPhysicalAlloc's, as a
Custom Edition map's or a mod's geometry) that has since been let go, its
pages PROT_NONE, is skipped and counted unknown, never read; one still
there is drawn; a named geometry moved between two loads is found again
where it is now, at the same offset. A cache file's vertex buffer (its
tags' table's, or a structure's) is kept by its table's tag, part and
index: loaded elsewhere (another platform's caches' sizes), it is found
there; a buffer at that place that is not the record's (its first bytes
another's) is refused, never read; a structure's not loaded now is lost
(its draws read elsewhere). A buffer the game made is kept by its length
and its place among those of its length, found again where it was made
since, refused where it is not. The window here is a small one of real
pages, so that a read of a page let go faults as the game's did. */
#include "harness.h"

#include <pthread.h>
#include <stdint.h>
#include <sys/mman.h>

typedef int BOOL;
typedef unsigned long DWORD;

/* (the window wherever the host puts it: a 64-bit Mac's first 4 GB are none
of the process's; its "physical" addresses offsets in it, as the Xbox's) */
static unsigned long window_base;
#define PLATFORM_CONTIGUOUS_BASE window_base
#define PLATFORM_CONTIGUOUS_SIZE 0x1000000UL
#define PLATFORM_PHYSICAL_TO_VIRTUAL(physical) ((void *)((unsigned long)(physical) + PLATFORM_CONTIGUOUS_BASE))
#define PLATFORM_VIRTUAL_TO_PHYSICAL(address) ((unsigned long)(address) - PLATFORM_CONTIGUOUS_BASE)
#define PAGE_SIZE_BYTES 0x1000UL
#define CONTIGUOUS_PAGE_COUNT (0x1000000UL / PAGE_SIZE_BYTES)
#define PAGE_NOACCESS 0x01
#define PAGE_READONLY 0x02
#define PAGE_READWRITE 0x04
#define PAGE_EXECUTE 0x10
#define PAGE_EXECUTE_READ 0x20
#define PAGE_EXECUTE_READWRITE 0x40

static DWORD page_protection[CONTIGUOUS_PAGE_COUNT];
static pthread_mutex_t arena_lock = PTHREAD_MUTEX_INITIALIZER;

/* a vertex buffer as the game's (Common, Data, Lock) */
typedef struct { uint32_t Common, Data, Lock; } D3DVertexBuffer;

static void platform_log(const char *format, ...)
{
	(void)format;
}

/* the device's streams and declaration, as setup_streams reads them */
#define XGPU_VERTEX_NONE_FORMAT 0
struct xgpu_vertex_element { unsigned char reg, stream, format, bytes; unsigned short offset; };
struct vertex_shader_object { unsigned long element_count; struct xgpu_vertex_element elements[16]; };
static struct
{
	struct vertex_shader_object *vertex_shader;
	struct { DWORD data; unsigned long stride; const D3DVertexBuffer *buffer; } streams[16];
} device;
static struct { unsigned long unknown; } journal;

#include "streams.inc"

/* a block of the window, as XPhysicalAlloc gives one, and let go */
static void *block_make(unsigned long offset, unsigned long size, unsigned char fill)
{
	void *at = (void *)(PLATFORM_CONTIGUOUS_BASE + offset);
	unsigned long page;

	CHECK(mmap(at, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == at, "block");
	for (page = offset / PAGE_SIZE_BYTES; page < (offset + size) / PAGE_SIZE_BYTES; page++)
		page_protection[page] = PAGE_READWRITE;
	memset(at, fill, size);
	return at;
}

static void block_free(void *at, unsigned long size)
{
	unsigned long offset = (unsigned long)at - PLATFORM_CONTIGUOUS_BASE, page;

	mmap(at, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0);
	for (page = offset / PAGE_SIZE_BYTES; page < (offset + size) / PAGE_SIZE_BYTES; page++)
		page_protection[page] = 0;
}

static struct vertex_shader_object declaration = { 1, { { 0, 0, 1, 12, 0 } } };
#define STRIDE 32
#define BLOCK 0x4000
/* (a structure's tag, as cache_files.c registers its tables by) */
#define STRUCTURE_TAG 0xE1A40007UL

/* the device's stream 0 as SetStreamSource sets it, kept */
static void keep(DWORD data, const D3DVertexBuffer *buffer, uint32_t kept[JOURNAL_STREAM_WORDS])
{
	device.streams[0].data = data;
	device.streams[0].stride = STRIDE;
	device.streams[0].buffer = buffer;
	journal_stream_keep(0, kept);
	memset(&device.streams[0], 0, sizeof(device.streams[0]));
}

/* an indexed draw played back, as journal_play makes it: its stream from
the record, its one vertex at base read (as setup_streams' mirror reads it);
whether it was drawn, and the byte read */
static int play(const uint32_t kept[JOURNAL_STREAM_WORDS], unsigned long base, unsigned char *read)
{
	unsigned long status;
	volatile const unsigned char *vertex;

	journal_lost_streams = journal_unmatched_streams = 0;
	device.streams[0].data = journal_stream_place(kept, &status);
	device.streams[0].stride = kept[JOURNAL_STREAM_STRIDE];
	if (status == JOURNAL_STREAM_LOST)
		journal_lost_streams |= 1u;
	else if (status == JOURNAL_STREAM_UNMATCHED)
		journal_unmatched_streams |= 1u;
	if (!journal_streams_usable(base, 1))
	{
		journal.unknown++;
		return 0;
	}
	vertex = (volatile const unsigned char *)PLATFORM_PHYSICAL_TO_VIRTUAL(device.streams[0].data) + base * STRIDE;
	*read = *vertex;
	return 1;
}

/* a cache file's vertices (a model part's each, with its own first bytes)
at a place in the window, and its table of buffers over them, registered
as the map loads */
static void *geometry_load(unsigned long offset, D3DVertexBuffer *table, unsigned long count, unsigned long owner,
	unsigned long part, unsigned char salt)
{
	unsigned char *geometry = block_make(offset, BLOCK, 0);
	unsigned long index;

	for (index = 0; index < count; index++)
	{
		memset(geometry + index * 0x400, (int)(index * 16 + salt), 0x400);
		table[index].Common = 1;
		table[index].Data = (uint32_t)PLATFORM_VIRTUAL_TO_PHYSICAL(geometry + index * 0x400);
	}
	d3d8_vertex_buffers_registered(table, (long)count, owner, part);
	return geometry;
}

int main(int argc, char **argv)
{
	const char *which = argc > 1 ? argv[1] : "";
	uint32_t kept[JOURNAL_STREAM_WORDS];
	unsigned char read = 0;
	void *block, *moved;

	void *window = mmap(NULL, PLATFORM_CONTIGUOUS_SIZE, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);

	CHECK(window != MAP_FAILED, "window");
	window_base = (unsigned long)window;
	device.vertex_shader = &declaration;
	if (!strcmp(which, "table") || !strcmp(which, "unmatched") || !strcmp(which, "structure"))
	{
		static D3DVertexBuffer tags[4], structure[4];
		unsigned long owner = !strcmp(which, "structure") ? STRUCTURE_TAG : 0xffffffffUL;
		D3DVertexBuffer *table = !strcmp(which, "structure") ? structure : tags;
		void *geometry = geometry_load(0x800000, table, 4, owner, !strcmp(which, "structure") ? 1 : 0, 3);

		/* (a draw of the third part's, at its fifth vertex) */
		keep(table[2].Data + 5 * STRIDE, &table[2], kept);
		CHECK(kept[JOURNAL_STREAM_KIND] == _journal_stream_table && kept[JOURNAL_STREAM_OWNER] == (uint32_t)owner &&
			(kept[JOURNAL_STREAM_INDEX] & 0xffffff) == 2 && kept[JOURNAL_STREAM_OFFSET] == 5 * STRIDE &&
			kept[JOURNAL_STREAM_CHECK], "a cache file's buffer kept by its table's tag, part and index");
		d3d8_vertex_buffers_deregistered(table);
		block_free(geometry, BLOCK);
		if (!strcmp(which, "structure"))
		{
			/* (another structure loaded now: its own buffers lost, not refused) */
			unsigned long status;

			CHECK(!play(kept, 0, &read) && journal_lost_streams == 1 && !journal_unmatched_streams,
				"a structure not loaded now: its draw lost");
			CHECK(journal_stream_place(kept, &status) == 0 && status == JOURNAL_STREAM_LOST, "lost");
			return 0;
		}
		/* (the map loaded again where another platform's caches put it, 1 MB
		lower; for "unmatched", another map's, whose buffers are others') */
		moved = geometry_load(0x700000, table, 4, owner, 0, !strcmp(which, "unmatched") ? 7 : 3);
		if (!strcmp(which, "unmatched"))
		{
			CHECK(!play(kept, 0, &read) && journal_unmatched_streams == 1 && journal.unknown == 1,
				"a buffer at the record's place not the record's: refused (read %02x)", read);
			return 0;
		}
		CHECK(play(kept, 0, &read) && read == 2 * 16 + 3 && journal.unknown == 0,
			"the cache file's buffer read where it is now (read %02x, unknown %lu)", read, journal.unknown);
		CHECK(device.streams[0].data == PLATFORM_VIRTUAL_TO_PHYSICAL((unsigned char *)moved + 2 * 0x400) + 5 * STRIDE,
			"at the same offset in it");
		return 0;
	}
	if (!strcmp(which, "made"))
	{
		static D3DVertexBuffer made[3];
		unsigned char *memory = block_make(0x600000, BLOCK, 0x11);

		/* (two of one length, and one of another, made in that order) */
		made[0].Data = (uint32_t)PLATFORM_VIRTUAL_TO_PHYSICAL(memory);
		made[1].Data = (uint32_t)PLATFORM_VIRTUAL_TO_PHYSICAL(memory + 0x1000);
		made[2].Data = (uint32_t)PLATFORM_VIRTUAL_TO_PHYSICAL(memory + 0x2000);
		d3d8_vertex_buffer_made(&made[0], 0x800);
		d3d8_vertex_buffer_made(&made[2], 0x400);
		d3d8_vertex_buffer_made(&made[1], 0x800);
		keep(made[1].Data + STRIDE, &made[1], kept);
		CHECK(kept[JOURNAL_STREAM_KIND] == _journal_stream_made && kept[JOURNAL_STREAM_OWNER] == 0x800 &&
			kept[JOURNAL_STREAM_INDEX] == 1 && kept[JOURNAL_STREAM_OFFSET] == STRIDE,
			"a made buffer kept by its length and place among those of its length");
		/* (made again, elsewhere: the second of that length found) */
		d3d8_vertex_buffer_freed(&made[0]);
		d3d8_vertex_buffer_freed(&made[1]);
		d3d8_vertex_buffer_freed(&made[2]);
		made[0].Data = (uint32_t)PLATFORM_VIRTUAL_TO_PHYSICAL(memory + 0x3000);
		made[1].Data = made[0].Data - 0x800;
		d3d8_vertex_buffer_made(&made[1], 0x800);
		CHECK(!play(kept, 0, &read) && journal_unmatched_streams == 1, "the second of its length not there: refused");
		d3d8_vertex_buffer_made(&made[0], 0x800);
		CHECK(play(kept, 0, &read) && device.streams[0].data == made[0].Data + STRIDE,
			"the second of its length found where it is now");
		return 0;
	}
	/* (top-down, as XPhysicalAlloc places what is not asked for at an address) */
	block = block_make(0xF00000, BLOCK, 0x5a);
	if (!strcmp(which, "freed") || !strcmp(which, "allocated"))
	{
		/* (no name, no table, not made: its address kept) */
		keep((DWORD)PLATFORM_VIRTUAL_TO_PHYSICAL(block), NULL, kept);
		CHECK(kept[JOURNAL_STREAM_KIND] == _journal_stream_address, "an unnamed block kept by its address");
		if (!strcmp(which, "freed"))
			block_free(block, BLOCK);
		if (!strcmp(which, "freed"))
		{
			CHECK(!play(kept, 3, &read) && journal.unknown == 1, "a draw from memory let go skipped, unknown %lu",
				journal.unknown);
		}
		else
		{
			CHECK(play(kept, 3, &read) && read == 0x5a && journal.unknown == 0, "a draw from memory there made");
		}
		return 0;
	}
	if (!strcmp(which, "moved") || !strcmp(which, "lost"))
	{
		/* (a Custom Edition map's structure, named; its next load's top-down
		place another, below what else is loaded now) */
		d3d8_geometry_named(block, BLOCK, "custom edition structure 16384");
		keep((DWORD)PLATFORM_VIRTUAL_TO_PHYSICAL(block) + 5 * STRIDE, NULL, kept);
		CHECK(kept[JOURNAL_STREAM_KIND] == _journal_stream_named && kept[JOURNAL_STREAM_OFFSET] == 5 * STRIDE,
			"a named block kept by its name and offset");
		d3d8_geometry_unnamed(block);
		block_free(block, BLOCK);
		if (!strcmp(which, "lost"))
		{
			CHECK(!play(kept, 0, &read) && journal.unknown == 1, "a draw of geometry not loaded now skipped");
			return 0;
		}
		moved = block_make(0xE00000, BLOCK, 0x77);
		d3d8_geometry_named(moved, BLOCK, "custom edition structure 16384");
		CHECK(play(kept, 0, &read) && read == 0x77 && journal.unknown == 0,
			"the moved geometry's vertex read where it is now (read %02x, unknown %lu)", read, journal.unknown);
		CHECK(device.streams[0].data == PLATFORM_VIRTUAL_TO_PHYSICAL(moved) + 5 * STRIDE, "at the same offset");
		return 0;
	}
	CHECK(0, "no case %s", which);
	return 0;
}
