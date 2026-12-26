/*
XGPU_STREAM_ENCODE.C

The renderer's backend (xgpu_backend.h) as a command stream
(xgpu_stream.h): each call is written as a record into a ring in the
game's memory, and a backend on the 64-bit host plays the frame on a
thread of its own (port/android/host/host_render_stream.c), while the game
goes on to the next. One host call a frame hands the frame over
(host_render_stream_submit); the game waits only when the ring is full or
two frames are still unfinished.

Every build's backend: the host's is Vulkan's (port/linux/vulkan) or
Metal's (port/macos). The calls that answer at once are answered here: the
capabilities and the VR mode's at start-up, by a synchronous record; a
pipeline's success a frame or two late (TRUE until the host says
otherwise); visibility counts from where the host writes them; a texture's
description from its header; a target's pixels (screenshots)
synchronously.

Records are written compactly: pipeline keys and vertex layouts are sent
once and named by a number after, and the draw state, textures and the
inputs no stream feeds only when they change.

Every float the game hands the GPU passes here (its vertex shaders'
constants, the combiners' and fog's, immediate mode's vertices, the
enhanced dynamic lights and their glows): one that is not a number, or is
infinite, goes as 0 (stream_finite), said once in a while with what it was
and where. The Xbox's NV2A computed none, and a GPU draws one as anything:
black, white or blocks.
*/

#include "frame_pacing.h"
#include "xgpu_backend.h"
#include "xgpu_images.h"
#include "xgpu_shader.h"
#include "xgpu_stream.h"
#include "xgpu_stream_describe.h"
#ifndef XGPU_STREAM_TEST
#include "sdl_platform.h"
#endif
#ifdef HALO_VR
#include "vr.h"
#include "vr_visor.h"

#include <stddef.h>
#endif

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

void platform_log(const char *format, ...) __attribute__((format(printf, 1, 2)));

/* port/android/guest/runtime/guest_host.h */
int host_render_stream_open(unsigned int ring);
void host_render_stream_submit(unsigned int flags);
void host_render_stream_wait(unsigned int position);
void host_render_stream_close(void);
unsigned int host_render_stream_frames_generated(void);
void host_render_stream_step(int left_microseconds, unsigned int whole_microseconds, unsigned int cost_microseconds);
int host_render_stream_step_woken(void);
int host_render_stream_step_wait(void);

void xgpu_stream_encode_close(void);
#ifndef XGPU_STREAM_TEST
/* port/linux/game/network_receive.c: the frame's wait for the host and the
display, begun and ended (a host reads its datagrams meanwhile) */
void network_receive_frame_wait_begin(void);
void network_receive_frame_wait_end(void);
/* port/linux/game/network_latency_trace.c: the frame handed to the host */
extern int network_latency_trace_on;
void network_latency_trace_frame_committed(void);
#endif

/* the guest address of guest memory; guest memory at one of the
interface's addresses (DWORD, unsigned long); and at one of the stream's
(32 bits: the same in the guest, from the test's window's base in its
test) */
#define STREAM_ADDRESS(pointer) ((uint32_t)(uintptr_t)(pointer))

/* (a stage's source as the host reads it: xgpu_stream.h) */
_Static_assert(XGPU_STREAM_SOURCE_NONE == XGPU_SOURCE_NONE && XGPU_STREAM_SOURCE_TEXTURE == XGPU_SOURCE_TEXTURE &&
	XGPU_STREAM_SOURCE_TARGET == XGPU_SOURCE_TARGET, "a stage's source on the wire");
#define INTERFACE_POINTER(address) ((const void *)(uintptr_t)(address))
#ifdef XGPU_STREAM_TEST
extern uintptr_t host_guest_base;
#define STREAM_POINTER(address) ((const void *)(host_guest_base + (uint32_t)(address)))
#else
#define STREAM_POINTER(address) ((const void *)(uintptr_t)(address))
#endif

#ifdef XGPU_STREAM_TEST
/* (host_render_stream_test.c: memory in the test's guest window) */
void *xgpu_stream_test_allocate(size_t alignment, size_t size);
#define stream_allocate xgpu_stream_test_allocate
#define stream_free(pointer) ((void)(pointer))
#else
#define stream_allocate aligned_alloc
#define stream_free free
#endif

/* the ring: 32 MB (a busy frame writes a few, most of it vertices); its
frames in flight xgpu_stream.h's XGPU_STREAM_FRAMES_IN_FLIGHT */
#define RING_SIZE_DEFAULT (32u << 20)
#define TARGET_MAXIMUM 4096
#define ASIDE_MAXIMUM 64
/* a map's preparation's records handed to the render thread this often
(preparation_commit) */
#define PREPARATION_SUBMIT (64u << 10)

/* the interface's pieces the format copies as their bytes */
_Static_assert(sizeof(struct xgpu_vertex_instruction) == XGPU_STREAM_VERTEX_INSTRUCTION_SIZE, "vertex instruction");
_Static_assert(sizeof(struct xgpu_texture_stage) == XGPU_STREAM_TEXTURE_STAGE_SIZE, "texture stage");
_Static_assert(sizeof(struct xgpu_combiner_stage) == XGPU_STREAM_COMBINER_STAGE_SIZE, "combiner stage");
_Static_assert(sizeof(struct xgpu_final_combiner) == XGPU_STREAM_FINAL_COMBINER_SIZE, "final combiner");
_Static_assert(sizeof(struct xgpu_vertex_element) == sizeof(struct xgpu_stream_vertex_element), "vertex element");
_Static_assert(sizeof(struct xgpu_draw_uniforms) == sizeof(struct xgpu_stream_draw_uniforms), "draw uniforms");
_Static_assert(XGPU_DYNAMIC_LIGHTS_WORLD_TEXELS == XGPU_STREAM_DYNAMIC_LIGHTS_WORLD_TEXELS, "the dynamic lights' world");
_Static_assert(sizeof(struct xgpu_dynamic_lights_block) == sizeof(struct xgpu_stream_dynamic_lights_block),
	"dynamic lights block");
_Static_assert(XGPU_DYNAMIC_LIGHTS_MAXIMUM == XGPU_STREAM_DYNAMIC_LIGHTS_MAXIMUM, "dynamic lights");
_Static_assert(XGPU_MIP_LEVELS == XGPU_STREAM_MIP_LEVELS, "mip levels");
_Static_assert(XGPU_VERTEX_PROGRAM_MAXIMUM == XGPU_STREAM_VERTEX_PROGRAM_MAXIMUM, "vertex program");
_Static_assert(XGPU_VISIBILITY_TEST_SLOTS == XGPU_STREAM_VISIBILITY_SLOTS, "visibility slots");
_Static_assert(D3DRS_PS_MAX == XGPU_STREAM_COMBINER_STATES, "combiner states");
_Static_assert(sizeof(struct xgpu_pipeline_key) % 4 == 0, "pipeline key");
_Static_assert(XGPU_STREAM_UNIFORM_PIECES <= 64, "uniform pieces");

struct xgpu_backend_capabilities xgpu_backend_capabilities;

/* (the game's ray-traced scene, port/linux/game/world_rt.c) its render
geometry's budget here, in MB: 0 none given */
unsigned long halo_world_rt_budget(void);
unsigned long halo_world_rt_budget(void)
{
	return xgpu_backend_capabilities.rt_budget;
}

/* the numbered definitions (pipeline keys, vertex layouts): their bytes
by number, found by a hash of them */
struct numbering
{
	uint32_t size;      /* of a definition */
	uint32_t limit;     /* the numbers: 1 to limit - 1 */
	uint32_t next;
	uint32_t slot_mask;
	uint16_t *slots;    /* numbers, 0 empty */
	unsigned char *definitions;
	uint32_t last;      /* the number found last */
	uint32_t rounds;    /* the times the numbers have begun again */
	uint32_t begun;     /* rounds as the stream began (its first round) */
};

static struct
{
	BOOL open;
	/* a map's preparation is being written (xgpu_backend_prepare to
	xgpu_backend_prepared): preparation_commit */
	BOOL preparing;
	struct xgpu_stream_ring *ring;
	unsigned char *buffer;
	uint32_t size, mask;
	uint32_t inline_limit;
	/* where the next record goes; where the frame began */
	uint32_t position;
	uint32_t frame_start;
	/* the copies of data too large for the ring, each freed once the
	host has released its record (released at least release) */
	struct aside
	{
		void *data;
		uint32_t release;
		/* a VERTICES record's: the host's vertex input reads it until
		another VERTICES record replaces it (release then set) */
		BOOL pinned;
	} asides[ASIDE_MAXIMUM];
	uint32_t aside_count;
	/* submits so far: the host releases a submit's bytes all at once,
	when the GPU is done with the work of all its records */
	uint32_t batch;
	/* the last VERTICES record whose streamed data the host's vertex
	input reads (inline in the ring, or aside), so that a draw in a later
	submit than it can send it again (its bytes may be released before
	that draw is played): its submit, its size, and what it holds */
	struct
	{
		BOOL streamed, inline_data, sent_mirrored;
		uint32_t batch, position, fixed, size;
		uint32_t layout, present, pinned;
		struct xgpu_stream_vertex_stream streams[16];
	} vertices;
	volatile uint32_t *visibility;
	volatile uint8_t *pipelines;

	uint32_t ring_size, frames_in_flight;
	struct xgpu_stream_capabilities capabilities;
	/* the synchronous records' answers, where the host writes them */
	struct replies
	{
		struct xgpu_stream_capabilities capabilities;
		uint32_t value;
		struct xgpu_stream_vr_info vr_info;
		struct xgpu_stream_gpus gpus;
	} *replies;
	/* the devices the backend can draw with, asked once it is made
	(xgpu_backend_gpus) */
	struct xgpu_stream_gpus gpus;

	/* what the host last had (category: XGPU_STREAM_CATEGORY's value + 1,
	0 none sent) */
	uint32_t category;
	uint32_t pipeline;
	BOOL dynamic_sent, uniforms_sent;
	struct xgpu_stream_dynamic_state dynamic;
	uint32_t uniforms_serial;
	struct xgpu_stream_draw_uniforms uniforms;
	/* the last key's, and its number */
	struct xgpu_pipeline_key last_key;
	BOOL stages_sent[XGPU_STREAM_TEXTURE_STAGES];
	struct xgpu_stream_texture_stage stages[XGPU_STREAM_TEXTURE_STAGES];
	struct xgpu_stream_texture_level levels[XGPU_STREAM_TEXTURE_STAGES][XGPU_STREAM_MIP_LEVELS];
	/* the values of the inputs no stream feeds (set_vertices'), and of
	the registers immediate mode's vertices do not write (each the host's
	own) */
	struct attributes
	{
		uint32_t sent;
		float values[XGPU_VERTEX_ATTRIBUTE_COUNT][4];
	} vertex_attributes, immediate_attributes;

	struct numbering pipeline_keys, layouts;
	struct xgpu_stream_pipeline_key key;
	unsigned char layout[sizeof(struct xgpu_stream_layout_define) + XGPU_VERTEX_ATTRIBUTE_COUNT *
		sizeof(struct xgpu_stream_vertex_element)];

	/* the targets' sizes, for their pixels (xgpu_backend_read_target) */
	struct
	{
		uint32_t width, height;
	} targets[TARGET_MAXIMUM];

	/* the time the game has waited so far, and of it the time paced by
	display.max_fps (xgpu_backend_frame_times), and the host's count of
	its waits as last read */
	uint64_t waited_nanoseconds, capped_nanoseconds;
	uint32_t host_waited;

	/* the dynamic lights' cells as last sent (lights_sent: the host has
	them since the stream opened), which the next change is of */
	unsigned char *lights_cells;
	BOOL lights_sent;

	/* the vertex constants as last sent, and which of them the host is
	known to hold (constants_known, a bit a register): one sent again with
	the same values is not recorded */
	float constants_sent[XGPU_STREAM_PREVIOUS_CONSTANTS][4];
	uint64_t constants_known[(XGPU_STREAM_PREVIOUS_CONSTANTS + 63) / 64];
} stream;

/* (tests and measurements) the ring's size and frames in flight, before
xgpu_backend_initialize; and the ring's header, for its statistics */
void xgpu_stream_encode_configure(unsigned long ring_size, unsigned long frames_in_flight)
{
	stream.ring_size = (uint32_t)ring_size;
	stream.frames_in_flight = (uint32_t)frames_in_flight;
}

const struct xgpu_stream_ring *xgpu_stream_encode_ring(void)
{
	return stream.ring;
}

static uint32_t align_up(uint32_t value, uint32_t alignment)
{
	return (value + alignment - 1) & ~(alignment - 1);
}

static uint32_t load_acquire(const uint32_t *value)
{
	return __atomic_load_n(value, __ATOMIC_ACQUIRE);
}

/* ---------- the ring */

/* what the next frame takes more than the frames do, and the frames it is
told with yet (xgpu_backend_frame_extra) */
static uint32_t frame_extra_microseconds, frame_extra_frames;

static void commit(unsigned int flags)
{
	struct xgpu_stream_ring *ring = stream.ring;

	if (flags & XGPU_STREAM_SUBMIT_FRAME)
	{
		uint32_t bytes = stream.position - stream.frame_start;

		ring->frame_bytes = bytes;
		if (bytes > ring->frame_bytes_most)
			ring->frame_bytes_most = bytes;
		stream.frame_start = stream.position;
		ring->frames_submitted++;
		ring->frame_extra_microseconds = frame_extra_frames ? frame_extra_microseconds : 0;
		if (frame_extra_frames)
			frame_extra_frames--;
	}
	__atomic_store_n(&ring->committed, stream.position, __ATOMIC_RELEASE);
	stream.batch++;
	host_render_stream_submit(flags);
}

static void vertices_keep(uint32_t size);
static void marks_forget(void);
static void marks_draw(void);

/* A map's preparation (render_enumerate.c) writes hundreds of megabytes of
records in one frame, and waits for the render thread to have played them
each time the texture cache makes room (xgpu_backend_consume, a few hundred
times). Handed over only then, they were played while the game waited, and
the render thread waited while the game wrote the next; handed over each
PREPARATION_SUBMIT bytes, they are played as the game writes more. Called
only where a submit may come (before a record that begins a draw's state). */
static void preparation_commit(void)
{
	if (stream.preparing && stream.position - stream.ring->committed >= PREPARATION_SUBMIT)
		commit(0);
}

/* waits until size bytes from position are free */
static void room(uint32_t size)
{
	struct xgpu_stream_ring *ring = stream.ring;

	vertices_keep(size);
	while (stream.position + size - load_acquire(&ring->released) > stream.size)
	{
		commit(0);
		host_render_stream_wait(stream.position + size - stream.size);
	}
}

/* a record of type: its fixed part's bytes and its inline data's, made
room for and its header written; its data's place (16-byte aligned) in
*data. Returns the fixed part, zeroed. */
static void *record_data(uint32_t type, uint32_t fixed, uint32_t data_size, unsigned char **data)
{
	for (;;)
	{
		uint32_t offset = stream.position & stream.mask;
		uint32_t data_offset = data_size ? align_up(offset + fixed, XGPU_STREAM_DATA_ALIGNMENT) - offset : fixed;
		uint32_t size = align_up(data_offset + data_size, XGPU_STREAM_RECORD_ALIGNMENT);
		unsigned char *start;

		if (offset + size > stream.size)
		{
			/* to the ring's end, then from its start */
			uint32_t skip = stream.size - offset;

			room(skip);
			*(uint32_t *)(stream.buffer + offset) = XGPU_STREAM_HEADER(XGPU_STREAM_SKIP, 0);
			stream.position += skip;
			continue;
		}
		room(size);
		start = stream.buffer + offset;
		memset(start, 0, fixed);
		*(uint32_t *)start = XGPU_STREAM_HEADER(type, size);
		if (data)
			*data = start + data_offset;
		stream.position += size;
		return start;
	}
}

static uint32_t record_size(const void *record_body)
{
	return XGPU_STREAM_HEADER_SIZE(*(const uint32_t *)record_body);
}

static void *record(uint32_t type, uint32_t fixed)
{
	return record_data(type, fixed, 0, NULL);
}

static void record_value(uint32_t type, uint32_t value)
{
	struct xgpu_stream_value *record_body = record(type, sizeof(*record_body));

	record_body->value = value;
}

/* the copies the host is done with, freed */
static void asides_free(void)
{
	uint32_t released = load_acquire(&stream.ring->released);
	uint32_t index = 0;

	while (index < stream.aside_count)
	{
		if (!stream.asides[index].pinned && (int32_t)(released - stream.asides[index].release) >= 0)
		{
			stream_free(stream.asides[index].data);
			stream.asides[index] = stream.asides[--stream.aside_count];
		}
		else
		{
			index++;
		}
	}
}

/* bytes of guest data a record carries: inline when they fit the limit
(the size to reserve), else copied aside (0 reserved) */
static uint32_t carried(uint32_t bytes)
{
	return bytes <= stream.inline_limit ? bytes : 0;
}

/* room for count more buffers aside, made before the record that names
them is begun (a record is never submitted half written) */
static void asides_reserve(uint32_t count)
{
	asides_free();
	/* (and the last VERTICES record's, which room may set aside:
	vertices_keep) */
	if (stream.aside_count + count + 16 > ASIDE_MAXIMUM)
	{
		/* (all still the host's: once it is done with them) */
		commit(XGPU_STREAM_SUBMIT_SYNC);
		asides_free();
	}
}

/* a buffer the record just begun names (room reserved), freed once the
host has released the record (pinned: once it has released the record
that replaces it); its address */
static uint32_t aside_pinned(void *copy, BOOL pinned)
{
	if (stream.aside_count == ASIDE_MAXIMUM)
	{
		/* (asides_reserve makes room first: never) */
		stream_free(copy);
		return 0;
	}
	stream.asides[stream.aside_count].data = copy;
	stream.asides[stream.aside_count].release = stream.position;
	stream.asides[stream.aside_count].pinned = pinned;
	stream.aside_count++;
	return STREAM_ADDRESS(copy);
}

static uint32_t aside(void *copy)
{
	return aside_pinned(copy, FALSE);
}

/* the pinned buffers freed once the host has released what is written so
far (a record that replaces them) */
static void asides_unpin(void)
{
	uint32_t index;

	for (index = 0; index < stream.aside_count; index++)
	{
		if (stream.asides[index].pinned)
		{
			stream.asides[index].pinned = FALSE;
			stream.asides[index].release = stream.position;
		}
	}
}

/* data's address in the record: copied to place (if there is one: room
for it was reserved), or to a buffer of its own (pinned: aside_pinned);
0 if there is no memory for that */
static uint32_t carry_pinned(unsigned char **place, const void *data, uint32_t bytes, BOOL pinned)
{
	uint32_t address;
	void *copy;

	if (!bytes)
		return 0;
	if (place)
	{
		memcpy(*place, data, bytes);
		address = STREAM_ADDRESS(*place);
		*place += align_up(bytes, XGPU_STREAM_DATA_ALIGNMENT);
		return address;
	}
	copy = stream_allocate(XGPU_STREAM_DATA_ALIGNMENT, align_up(bytes, XGPU_STREAM_DATA_ALIGNMENT));
	if (!copy)
		return 0;
	memcpy(copy, data, bytes);
	return aside_pinned(copy, pinned);
}

static uint32_t carry(unsigned char **place, const void *data, uint32_t bytes)
{
	return carry_pinned(place, data, bytes, FALSE);
}

/* carry, for data alone in its record (inline if it fits; asides_reserve
made for it if not) */
static uint32_t carry_one(unsigned char **place, const void *data, uint32_t bytes)
{
	return carry(bytes <= stream.inline_limit ? place : NULL, data, bytes);
}

/* carried, for data alone in its record */
static uint32_t carried_one(uint32_t bytes)
{
	if (bytes > stream.inline_limit)
	{
		asides_reserve(1);
		return 0;
	}
	return bytes;
}

/* a synchronous record's answer: the records so far played and done */
static void synchronous(void)
{
	commit(XGPU_STREAM_SUBMIT_SYNC);
}

/* what the host had is unknown to it now (or the stream began): sent
again as it is next used */
static uint32_t sent_forgotten;

static void forget_sent(void)
{
	sent_forgotten++;
	stream.category = 0;
	stream.pipeline = 0;
	stream.dynamic_sent = FALSE;
	stream.uniforms_sent = FALSE;
	memset(stream.stages_sent, 0, sizeof(stream.stages_sent));
	stream.vertex_attributes.sent = 0;
	stream.immediate_attributes.sent = 0;
	stream.vertices.sent_mirrored = FALSE;
	memset(stream.constants_known, 0, sizeof(stream.constants_known));
}

/* ---------- numbered definitions */

static BOOL numbering_initialize(struct numbering *numbering, uint32_t size, uint32_t limit)
{
	numbering->size = size;
	numbering->limit = limit;
	numbering->next = 1;
	numbering->slot_mask = limit * 2 - 1;
	numbering->slots = calloc(limit * 2, sizeof(*numbering->slots));
	numbering->definitions = malloc((size_t)size * limit);
	numbering->last = 0;
	/* (a round of its own: a number of an earlier stream's is not this
	one's, xgpu_backend_pipeline_numbered) */
	numbering->rounds++;
	numbering->begun = numbering->rounds;
	return numbering->slots && numbering->definitions;
}

/* (of 4-byte words: the definitions are). Four chains of words, each its own
multiplies, so that they run side by side: a pipeline key is some 400 bytes,
hashed for each draw whose pipeline is not the last one's */
static uint32_t hash_words(const void *data, uint32_t size)
{
	const unsigned char *bytes = data;
	uint32_t a = 2166136261u, b = 2166136261u + 1u, c = 2166136261u + 2u, d = 2166136261u + 3u;
	uint32_t index, word, hash;

	for (index = 0; index + 16 <= size; index += 16)
	{
		memcpy(&word, bytes + index, 4);
		a = (a ^ word) * 16777619u;
		memcpy(&word, bytes + index + 4, 4);
		b = (b ^ word) * 16777619u;
		memcpy(&word, bytes + index + 8, 4);
		c = (c ^ word) * 16777619u;
		memcpy(&word, bytes + index + 12, 4);
		d = (d ^ word) * 16777619u;
	}
	hash = a ^ ((b << 7) | (b >> 25)) ^ ((c << 13) | (c >> 19)) ^ ((d << 19) | (d >> 13));
	for (; index + 4 <= size; index += 4)
	{
		memcpy(&word, bytes + index, 4);
		hash = (hash ^ word) * 16777619u;
	}
	hash ^= hash >> 15;
	hash *= 0x85ebca6bu;
	hash ^= hash >> 13;
	return hash;
}

/* the definition's number; *made if it is new (then sent by the caller).
last_differs: the caller has found it is not the last one found */
static uint32_t numbering_find(struct numbering *numbering, const void *definition, BOOL *made, BOOL last_differs)
{
	uint32_t slot;
	uint32_t number;

	*made = FALSE;
	if (!last_differs && numbering->last &&
		!memcmp(numbering->definitions + (size_t)numbering->last * numbering->size, definition, numbering->size))
		return numbering->last;
	for (slot = hash_words(definition, numbering->size) & numbering->slot_mask;
		(number = numbering->slots[slot]) != 0; slot = (slot + 1) & numbering->slot_mask)
	{
		if (!memcmp(numbering->definitions + (size_t)number * numbering->size, definition, numbering->size))
			return numbering->last = number;
	}
	if (numbering->next == numbering->limit)
	{
		/* all numbered: they begin again (the host's are redefined as
		they come) */
		memset(numbering->slots, 0, sizeof(*numbering->slots) * (numbering->slot_mask + 1));
		numbering->next = 1;
		numbering->last = 0;
		numbering->rounds++;
		forget_sent();
		return numbering_find(numbering, definition, made, FALSE);
	}
	number = numbering->next++;
	numbering->slots[slot] = (uint16_t)number;
	memcpy(numbering->definitions + (size_t)number * numbering->size, definition, numbering->size);
	*made = TRUE;
	return numbering->last = number;
}

/* ---------- the backend's life */

void xgpu_backend_initialize(void)
{
	struct xgpu_stream_ring *ring;
	struct xgpu_stream_reply_record *initialize;

	memset(&xgpu_backend_capabilities, 0, sizeof(xgpu_backend_capabilities));
	if (!stream.ring_size)
		stream.ring_size = RING_SIZE_DEFAULT;
	if (!stream.frames_in_flight)
		stream.frames_in_flight = XGPU_STREAM_FRAMES_IN_FLIGHT;
	ring = stream_allocate(XGPU_STREAM_RING_HEADER_ALIGNMENT, sizeof(*ring));
	stream.buffer = stream_allocate(XGPU_STREAM_RING_ALIGNMENT, stream.ring_size);
	/* (the counts, then the numbers of the tests they are of) */
	stream.visibility = stream_allocate(64, XGPU_STREAM_VISIBILITY_SLOTS * 2 * sizeof(uint32_t));
	/* (the pipelines' states, then the frames' GPU times) */
	stream.pipelines = stream_allocate(64, XGPU_STREAM_PIPELINES_AREA);
	stream.replies = stream_allocate(64, sizeof(*stream.replies));
	if (!ring || !stream.buffer || !stream.visibility || !stream.pipelines || !stream.replies ||
		!numbering_initialize(&stream.pipeline_keys, sizeof(struct xgpu_pipeline_key), XGPU_STREAM_PIPELINES) ||
		!numbering_initialize(&stream.layouts, sizeof(stream.layout), XGPU_STREAM_LAYOUTS))
	{
		fprintf(stderr, "the renderer's command stream: no memory for its ring\n");
		return;
	}
	memset(ring, 0, sizeof(*ring));
	memset((void *)stream.visibility, 0, XGPU_STREAM_VISIBILITY_SLOTS * 2 * sizeof(uint32_t));
	memset((void *)stream.pipelines, 0, XGPU_STREAM_PIPELINES_AREA);
	ring->magic = XGPU_STREAM_MAGIC;
	ring->version = XGPU_STREAM_VERSION;
	ring->header_size = sizeof(*ring);
	ring->buffer = STREAM_ADDRESS(stream.buffer);
	ring->size = stream.ring_size;
	ring->frames_in_flight = stream.frames_in_flight;
	ring->visibility = STREAM_ADDRESS(stream.visibility);
	ring->pipelines = STREAM_ADDRESS(stream.pipelines);
	stream.ring = ring;
	stream.size = stream.ring_size;
	stream.mask = stream.size - 1;
	stream.inline_limit = stream.size / 8;
	stream.position = 0;
	stream.frame_start = 0;
	while (stream.aside_count)
		stream_free(stream.asides[--stream.aside_count].data);
	memset(&stream.vertices, 0, sizeof(stream.vertices));
	forget_sent();
	marks_forget();
	stream.lights_sent = FALSE;
	if (host_render_stream_open(STREAM_ADDRESS(ring)))
	{
		fprintf(stderr, "the renderer's command stream: the host has no renderer for it\n");
		return;
	}
	stream.open = TRUE;
#if !defined(HALO_METAL) && !defined(XGPU_STREAM_TEST)
	/* (as the game exits, on its thread, the frames submitted played: the
	last one shown, the VR mode's ended, their screenshots written) */
	atexit(xgpu_stream_encode_close);
#endif

	initialize = record(XGPU_STREAM_INITIALIZE, sizeof(*initialize));
	initialize->reply = STREAM_ADDRESS(&stream.replies->capabilities);
	memset(&stream.replies->capabilities, 0, sizeof(stream.replies->capabilities));
	synchronous();
	stream.capabilities = stream.replies->capabilities;
	xgpu_backend_capabilities.largest_target = stream.capabilities.largest_target;
	xgpu_backend_capabilities.most_samples = stream.capabilities.most_samples;
	xgpu_backend_capabilities.most_anisotropy = stream.capabilities.most_anisotropy;
	xgpu_backend_capabilities.sample_counting = stream.capabilities.sample_counting;
	xgpu_backend_capabilities.alpha_test_drop = (stream.capabilities.cutout_prepass & 1) != 0;
	xgpu_backend_capabilities.cutout_prepass = (stream.capabilities.cutout_prepass & 2) != 0;
	xgpu_backend_capabilities.clear_alone = stream.capabilities.clear_alone;
	xgpu_backend_capabilities.draw_bounds = stream.capabilities.draw_bounds;
	xgpu_backend_capabilities.bgra_vertex_colors = stream.capabilities.bgra_vertex_colors;
	xgpu_backend_capabilities.base_vertex = stream.capabilities.base_vertex;
	xgpu_backend_capabilities.sample_mask = stream.capabilities.sample_mask;
	xgpu_backend_capabilities.mixed_constant_blend = stream.capabilities.mixed_constant_blend;
	xgpu_backend_capabilities.dynamic_lights = stream.capabilities.dynamic_lights;
	xgpu_backend_capabilities.hdr = stream.capabilities.hdr;
	xgpu_backend_capabilities.deep_sdr = stream.capabilities.deep_sdr;
	xgpu_backend_capabilities.ray_queries = (stream.capabilities.ray_queries & 1u) != 0;
	xgpu_backend_capabilities.pt_recommended = (stream.capabilities.ray_queries & 2u) != 0;
	xgpu_backend_capabilities.rt_budget = (unsigned long)stream.capabilities.rt_budget * 8u;
	xgpu_backend_capabilities.soft_effects = stream.capabilities.soft_effects;
	xgpu_backend_capabilities.temporal_upscale = stream.capabilities.temporal_upscale;
	xgpu_backend_capabilities.temporal_dlss = stream.capabilities.temporal_dlss;
	xgpu_backend_capabilities.temporal_metalfx = stream.capabilities.temporal_metalfx;
	xgpu_backend_capabilities.dlss_gpu = stream.capabilities.dlss_gpu;
	xgpu_backend_capabilities.ray_reconstruction = stream.capabilities.ray_reconstruction;
	stream.capabilities.device[sizeof(stream.capabilities.device) - 1] = 0;

	/* (the devices, which stay as they are until the game starts again:
	display.gpu chooses at the start) */
	{
		struct xgpu_stream_reply_record *gpus = record(XGPU_STREAM_GPUS, sizeof(*gpus));
		int32_t index;

		gpus->reply = STREAM_ADDRESS(&stream.replies->gpus);
		memset(&stream.replies->gpus, 0, sizeof(stream.replies->gpus));
		synchronous();
		stream.gpus = stream.replies->gpus;
		if (stream.gpus.count < 0 || stream.gpus.count > XGPU_STREAM_GPUS_MOST)
			stream.gpus.count = 0;
		if (stream.gpus.chosen >= stream.gpus.count)
			stream.gpus.chosen = -1;
		for (index = 0; index < stream.gpus.count; index++)
		{
			stream.gpus.values[index][XGPU_STREAM_GPU_NAME - 1] = 0;
			stream.gpus.names[index][XGPU_STREAM_GPU_NAME - 1] = 0;
		}
	}
}

const char *xgpu_backend_device(void)
{
	return stream.open ? stream.capabilities.device : "";
}

int xgpu_backend_gpus(int index, const char **value, const char **name)
{
	if (!stream.open || index < 0 || index >= stream.gpus.count)
		return -1;
	if (value)
		*value = stream.gpus.values[index];
	if (name)
		*name = stream.gpus.names[index];
	return index == stream.gpus.chosen;
}

int xgpu_backend_gpu_count(void)
{
	return stream.open ? stream.gpus.count : 0;
}

int xgpu_backend_frame_times(struct xgpu_backend_frame_times *times)
{
	times->waited = (unsigned long)(uint32_t)(stream.waited_nanoseconds / 1000u);
	times->paced = (unsigned long)(uint32_t)(stream.capped_nanoseconds / 1000u);
	times->render = 0;
	if (!stream.open)
		return 0;
	times->paced = (unsigned long)(uint32_t)(times->paced + load_acquire(&stream.ring->paced_microseconds));
	times->render = load_acquire(&stream.ring->render_microseconds);
	if (!load_acquire(&stream.ring->gpu_measured))
		return 0;
	times->gpu = load_acquire(&stream.ring->gpu_microseconds);
	return 1;
}

unsigned long xgpu_backend_frames_generated(void)
{
	return stream.open ? host_render_stream_frames_generated() : 0;
}

unsigned long xgpu_backend_frame_number(void)
{
	return stream.open ? stream.ring->frames_submitted : 0;
}

const volatile struct xgpu_stream_gpu_frames *xgpu_backend_gpu_frames(void)
{
	return stream.open ? (const volatile struct xgpu_stream_gpu_frames *)(stream.pipelines + XGPU_STREAM_PIPELINES) :
		NULL;
}

BOOL xgpu_backend_stream_open(void)
{
	return stream.open;
}

unsigned long xgpu_backend_stream_position(void)
{
	return stream.open ? (unsigned long)stream.position : 0;
}

unsigned long xgpu_backend_stream_released(void)
{
	return stream.open ? (unsigned long)load_acquire(&stream.ring->released) : 0;
}

#ifndef XGPU_STREAM_TEST
static uint64_t monotonic_nanoseconds(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000000000u + (uint64_t)now.tv_nsec;
}
#endif

/* (at exit) the frames submitted played, the render thread ended */
void xgpu_stream_encode_close(void)
{
	if (!stream.open)
		return;
	commit(XGPU_STREAM_SUBMIT_SYNC);
	if (stream.aside_count)
		asides_free();
	host_render_stream_close();
	stream.open = FALSE;
}

void xgpu_backend_invalidate(void)
{
	if (!stream.open)
		return;
	record(XGPU_STREAM_INVALIDATE, sizeof(struct xgpu_stream_record));
	forget_sent();
}

void xgpu_backend_flush(void)
{
	if (!stream.open)
		return;
	record(XGPU_STREAM_FLUSH, sizeof(struct xgpu_stream_record));
	/* the host can begin on the frame */
	commit(0);
}

void xgpu_backend_consume(void)
{
	if (!stream.open)
		return;
	record(XGPU_STREAM_FLUSH, sizeof(struct xgpu_stream_record));
	synchronous();
}

void xgpu_backend_anti_aliasing_prepare(BOOL smaa)
{
	if (stream.open)
		record_value(XGPU_STREAM_ANTI_ALIASING_PREPARE, smaa ? 1 : 0);
}

void xgpu_backend_anti_alias(xgpu_target target, BOOL smaa, const long corners[4])
{
	struct xgpu_stream_anti_alias *record_body;
	int index;

	if (!stream.open)
		return;
	record_body = record(XGPU_STREAM_ANTI_ALIAS, sizeof(*record_body));
	record_body->target = target;
	record_body->smaa = smaa ? 1 : 0;
	for (index = 0; index < 4; index++)
		record_body->corners[index] = (int32_t)corners[index];
}

void xgpu_backend_panini(xgpu_target target, const long corners[4], const float projection[8])
{
	struct xgpu_stream_panini *record_body;
	int index;

	if (!stream.open)
		return;
	record_body = record(XGPU_STREAM_PANINI, sizeof(*record_body));
	record_body->target = target;
	for (index = 0; index < 4; index++)
		record_body->corners[index] = (int32_t)corners[index];
	for (index = 0; index < 8; index++)
		record_body->projection[index] = projection[index];
}

void xgpu_backend_hdr(BOOL active, int mode, int paper_white_nits, int paper_white, int ui_nits)
{
	struct xgpu_stream_hdr *record_body;

	if (!stream.open)
		return;
	record_body = record(XGPU_STREAM_HDR, sizeof(*record_body));
	record_body->active = active ? 1 : 0;
	record_body->mode = (uint32_t)mode;
	record_body->paper_white_nits = (uint32_t)paper_white_nits;
	record_body->paper_white = (uint32_t)paper_white;
	record_body->ui_nits = (uint32_t)ui_nits;
}

void xgpu_backend_gamma(float gamma)
{
	uint32_t bits;

	memcpy(&bits, &gamma, sizeof(bits));
	if (stream.open)
		record_value(XGPU_STREAM_GAMMA, bits);
}

void xgpu_backend_color_filter(unsigned int value)
{
	if (stream.open)
		record_value(XGPU_STREAM_COLOR_FILTER, (uint32_t)value);
}

void xgpu_backend_category(int category)
{
	uint32_t value = category >= 0 && category < (int)XGPU_STREAM_CATEGORY_NONE ? (uint32_t)category :
		XGPU_STREAM_CATEGORY_NONE;

	/* (not into a map's preparation: its draws are not timed) */
	if (!stream.open || stream.preparing || stream.category == value + 1)
		return;
	stream.category = value + 1;
	record_value(XGPU_STREAM_CATEGORY, value);
}

/* ---------- debug.render_marks (xgpu_stream.h's MARK records)

The strings the marks name, by their hash: a cache of those sent (the
host keeps every number it was given, so a string the cache lets go is
sent again under a new number); and the owner, sent before the draw that
follows it (marks_draw). */

#define MARK_STRINGS 4096u

static struct
{
	uint64_t hashes[MARK_STRINGS];
	uint32_t numbers[MARK_STRINGS];
	uint32_t count, next;
	/* the owner given (written before the next draw: owners given
	without a draw between them are not sent) and the last sent */
	BOOL owner_given, owner_sent;
	struct xgpu_stream_mark_owner owner, sent;
} marks;

static void marks_forget(void)
{
	memset(&marks, 0, sizeof(marks));
	marks.next = 1;
}

static uint64_t mark_hash(const char *text, uint32_t length)
{
	uint64_t hash = 0xcbf29ce484222325ull;
	uint32_t index;

	for (index = 0; index < length; index++)
		hash = (hash ^ (unsigned char)text[index]) * 0x100000001b3ull;
	return hash ? hash : 1;
}

/* the string's number, sent before if it is new (0: none) */
static uint32_t mark_string(const char *text)
{
	struct xgpu_stream_mark_string *record_body;
	unsigned char *data;
	uint32_t length, slot;
	uint64_t hash;

	if (!text || !*text)
		return 0;
	length = (uint32_t)strnlen(text, 1024);
	hash = mark_hash(text, length);
	for (slot = (uint32_t)hash & (MARK_STRINGS - 1); marks.hashes[slot]; slot = (slot + 1) & (MARK_STRINGS - 1))
	{
		if (marks.hashes[slot] == hash)
			return marks.numbers[slot];
	}
	if (marks.count * 2 >= MARK_STRINGS)
	{
		/* (full: forgotten, the numbers counted on) */
		memset(marks.hashes, 0, sizeof(marks.hashes));
		marks.count = 0;
		slot = (uint32_t)hash & (MARK_STRINGS - 1);
	}
	marks.hashes[slot] = hash;
	marks.numbers[slot] = marks.next++;
	marks.count++;
	record_body = record_data(XGPU_STREAM_MARK_STRING, sizeof(*record_body), length + 1, &data);
	record_body->number = marks.numbers[slot];
	record_body->length = length;
	memcpy(data, text, length);
	data[length] = 0;
	record_body->data = STREAM_ADDRESS(data);
	return marks.numbers[slot];
}

void xgpu_backend_mark_view(const char *map, unsigned long tick, long window, const float position[3],
	const float forward[3], const float up[3], float field_of_view, const long viewport[4])
{
	struct xgpu_stream_mark_view *record_body;
	uint32_t map_number;
	int index;

	if (!stream.open || stream.preparing)
		return;
	map_number = mark_string(map);
	record_body = record(XGPU_STREAM_MARK_VIEW, sizeof(*record_body));
	record_body->map = map_number;
	record_body->tick = (uint32_t)tick;
	record_body->window = window < 0 ? XGPU_STREAM_MARK_NONE : (uint32_t)window;
	for (index = 0; index < 3; index++)
	{
		record_body->position[index] = position ? position[index] : 0.0f;
		record_body->forward[index] = forward ? forward[index] : 0.0f;
		record_body->up[index] = up ? up[index] : 0.0f;
	}
	record_body->field_of_view = field_of_view;
	for (index = 0; index < 4; index++)
		record_body->viewport[index] = viewport ? (int32_t)viewport[index] : 0;
	/* (an owner is said again after a view) */
	marks.owner_sent = FALSE;
	marks.owner_given = TRUE;
}

void xgpu_backend_mark_owner(int kind, long id, const char *label, const char *object, const char *model,
	const char *shader, const char *bitmap, const char *widget, const char *source)
{
	struct xgpu_stream_mark_owner *owner = &marks.owner;

	if (!stream.open || stream.preparing)
		return;
	memset(owner, 0, sizeof(*owner));
	owner->kind = kind >= 0 && kind < XGPU_STREAM_MARK_KINDS ? (uint32_t)kind : XGPU_STREAM_MARK_OTHER;
	owner->id = id < 0 ? XGPU_STREAM_MARK_NONE : (uint32_t)id;
	owner->label = mark_string(label);
	owner->object = mark_string(object);
	owner->model = mark_string(model);
	owner->shader = mark_string(shader);
	owner->bitmap = mark_string(bitmap);
	owner->widget = mark_string(widget);
	owner->source = mark_string(source);
	marks.owner_given = TRUE;
}

/* (before a draw's records) the owner given, if it is not the last sent */
static void marks_draw(void)
{
	struct xgpu_stream_mark_owner *record_body;

	if (!marks.owner_given)
		return;
	marks.owner_given = FALSE;
	if (marks.owner_sent && !memcmp(&marks.owner, &marks.sent, sizeof(marks.sent)))
		return;
	record_body = record(XGPU_STREAM_MARK_OWNER, sizeof(*record_body));
	marks.owner.header = record_body->header;
	*record_body = marks.owner;
	marks.sent = marks.owner;
	marks.owner_sent = TRUE;
}

void xgpu_backend_sharp_upscale(int sharp)
{
	if (stream.open)
		record_value(XGPU_STREAM_SHARP_UPSCALE, sharp ? 1u : 0u);
}

void xgpu_backend_hdr_gamut(int value)
{
	if (stream.open)
		record_value(XGPU_STREAM_HDR_GAMUT, (uint32_t)value);
}

void xgpu_backend_pass_times(int frames)
{
	if (stream.open)
		record_value(XGPU_STREAM_PASS_TIMES, frames > 0 ? (uint32_t)frames : 0u);
}

void xgpu_backend_hdr_peak_nits(int value)
{
	if (stream.open)
		record_value(XGPU_STREAM_HDR_PEAK_NITS, (uint32_t)value);
}

void xgpu_backend_hdr_sdr_curve(int curve)
{
	if (stream.open)
		record_value(XGPU_STREAM_HDR_SDR_CURVE, (uint32_t)curve);
}

void xgpu_backend_picture_top(int top)
{
	/* (0 centered, n + 1 at n pixels from the top) */
	if (stream.open)
		record_value(XGPU_STREAM_PICTURE_POSITION, top < 0 ? 0 : (uint32_t)top + 1);
}

void xgpu_backend_tone_map(xgpu_target target, const long corners[4])
{
	struct xgpu_stream_tone_map *record_body;
	int index;

	if (!stream.open)
		return;
	record_body = record(XGPU_STREAM_TONE_MAP, sizeof(*record_body));
	record_body->target = target;
	for (index = 0; index < 4; index++)
		record_body->corners[index] = (int32_t)corners[index];
}

static void stream_finite(float *values, unsigned long count, const char *what, unsigned long first);

void xgpu_backend_world_ao_window(const struct xgpu_world_ao_block *block)
{
	struct xgpu_stream_world_ao_window *record_body;

	if (!stream.open)
		return;
	record_body = record(XGPU_STREAM_WORLD_AO_WINDOW, sizeof(*record_body));
	record_body->active = block ? 1 : 0;
	record_body->pad[0] = record_body->pad[1] = 0;
	if (block)
	{
		record_body->block = *block;
		/* (its floats: the cells are masks) */
		stream_finite(&record_body->block.field[0][0], offsetof(struct xgpu_world_ao_block, cells) / 4,
			"world occlusion", 0);
	}
	else
	{
		memset(&record_body->block, 0, sizeof(record_body->block));
	}
}

void xgpu_backend_world_ao_field(int part, unsigned long width, unsigned long height, unsigned long depth,
	unsigned long z_first, unsigned long z_count, const void *data)
{
	struct xgpu_stream_world_ao_field *record_body;
	uint32_t size = (uint32_t)(width * height * z_count * XGPU_STREAM_WORLD_AO_TEXEL(part));
	unsigned char *place;

	if (!stream.open)
		return;
	if (!width || !data)
		size = 0;
	record_body = record_data(XGPU_STREAM_WORLD_AO_FIELD, sizeof(*record_body), size ? carried_one(size) : 0, &place);
	record_body->part = (uint32_t)part;
	record_body->width = (uint32_t)width;
	record_body->height = (uint32_t)height;
	record_body->depth = (uint32_t)depth;
	record_body->z_first = (uint32_t)z_first;
	record_body->z_count = (uint32_t)z_count;
	record_body->size = size;
	record_body->data = size ? carry_one(&place, data, size) : 0;
}

void xgpu_backend_motion(int phase, xgpu_target target, const struct xgpu_motion_pass *pass)
{
	struct xgpu_stream_motion *record_body;

	if (!stream.open)
		return;
	record_body = record(XGPU_STREAM_MOTION, sizeof(*record_body));
	/* (the view whole: a record of phase NONE, marked) */
	record_body->phase = (uint32_t)(phase == XGPU_MOTION_VIEW_DRAWN ? XGPU_MOTION_NONE : phase);
	record_body->target = (uint32_t)target;
	record_body->pad = phase == XGPU_MOTION_VIEW_DRAWN ? XGPU_MOTION_NONE_VIEW_DRAWN : 0;
	if (pass)
	{
		record_body->pass = *pass;
		stream_finite(&record_body->pass.reproject[0][0], 24, "motion's reprojection", 0);
	}
	else
	{
		memset(&record_body->pass, 0, sizeof(record_body->pass));
	}
}

void xgpu_backend_temporal(xgpu_target source, xgpu_target destination, const struct xgpu_temporal_pass *pass)
{
	struct xgpu_stream_motion *record_body;

	if (!stream.open || !pass)
		return;
	record_body = record(XGPU_STREAM_MOTION, sizeof(*record_body));
	record_body->phase = XGPU_MOTION_UPSCALE;
	record_body->target = (uint32_t)source;
	record_body->pad = (uint32_t)destination;
	/* (its bytes the pass's: xgpu_stream.h) */
	memcpy(&record_body->pass, pass, sizeof(record_body->pass));
}

/* the window's opaque surfaces walked once and played twice (xgpu_stream.h's
WORLD_AO_PREPASS replay): begun, and the submits so far then (one since:
the walk handed over in parts, its first bytes perhaps released before its
END, so not played again) */
static struct
{
	BOOL open;
	uint32_t batch;
} walk;

/* the compose's ownership of the window as the backend will decide it
(xgpu_backend_compose_leaves_out): the colour last drawn into (the
backend's stream.color, which another clears owned); lit, as the game told
it; the pre-pass's walk begun (walking) with color at its BEGIN
(begin_color), and another colour drawn into since (walk_moved: its replay
then sets the targets apart, which clears owned); owned after its END */
static struct
{
	xgpu_target color, begin_color;
	BOOL lit, walking, walk_moved, owned;
} compose;

void xgpu_backend_compose_lit(int lit)
{
	compose.lit = lit != 0;
}

int xgpu_backend_compose_walk_leaves_out(xgpu_target color)
{
	return stream.open && compose.walking && compose.lit && !compose.walk_moved && color &&
		color == compose.begin_color && color == compose.color;
}

int xgpu_backend_compose_leaves_out(xgpu_target color)
{
	return stream.open && !compose.walking && compose.owned && color && color == compose.color;
}

/* (a WORLD_AO_PREPASS record: the compose's ownership as the backend sets
it, stream_world_ao_prepass; replay, the walk played again from its BEGIN's
targets) */
static void compose_prepass(int phase, BOOL replay)
{
	if (phase == XGPU_WORLD_AO_PREPASS_BEGIN)
	{
		compose.owned = FALSE;
		compose.walking = TRUE;
		compose.walk_moved = FALSE;
		compose.begin_color = compose.color;
	}
	else if (phase == XGPU_WORLD_AO_PREPASS_END && compose.walking)
	{
		compose.walking = FALSE;
		compose.owned = compose.lit && (!replay || (!compose.walk_moved && compose.begin_color == compose.color));
	}
	else if (phase == XGPU_WORLD_AO_PREPASS_NONE)
	{
		/* (the backend's pre-pass no longer active: its walk none) */
		compose.walking = FALSE;
	}
}

/* (ending: a walk's END, played again where the walk is in the same submit
as it, the record's room made first, which may submit) */
static BOOL world_ao_prepass_record(int phase, xgpu_target target, const struct xgpu_world_ao_pass *pass,
	BOOL beginning, BOOL ending)
{
	struct xgpu_stream_world_ao_prepass *record_body;
	BOOL replay;

	record_body = record(XGPU_STREAM_WORLD_AO_PREPASS, sizeof(*record_body));
	replay = beginning || (ending && walk.open && walk.batch == stream.batch);
	walk.open = FALSE;
	record_body->phase = (uint32_t)phase;
	record_body->target = (uint32_t)target;
	record_body->replay = replay ? 1 : 0;
	compose_prepass(phase, replay);
	if (pass)
	{
		record_body->pass = *pass;
		stream_finite(&record_body->pass.camera[0][0], 16, "world occlusion's camera", 0);
		stream_finite(&record_body->pass.cascades[0][0], 32, "world occlusion's cascades and previous camera", 0);
		stream_finite(&record_body->pass.history[0], 4, "world occlusion's history", 0);
	}
	else
	{
		memset(&record_body->pass, 0, sizeof(record_body->pass));
	}
	return replay;
}

/* (a walk ended by another phase is not played again) */
void xgpu_backend_world_ao_prepass(int phase, xgpu_target target, const struct xgpu_world_ao_pass *pass)
{
	if (!stream.open)
		return;
	(void)world_ao_prepass_record(phase, target, pass, FALSE, FALSE);
}

int xgpu_backend_world_ao_walk(int phase, xgpu_target target, const struct xgpu_world_ao_pass *pass)
{
	BOOL beginning = phase == XGPU_WORLD_AO_PREPASS_BEGIN, replay;

	if (!stream.open)
		return FALSE;
	replay = world_ao_prepass_record(phase, target, pass, beginning, !beginning);
	if (beginning)
	{
		walk.open = TRUE;
		walk.batch = stream.batch;
	}
	return replay;
}

void xgpu_backend_world_ao_cascades(unsigned long x, unsigned long y, unsigned long z, unsigned long width,
	unsigned long height, unsigned long depth, const void *data)
{
	struct xgpu_stream_world_ao_cascades *record_body;
	uint32_t size = (uint32_t)(width * height * depth * 2u);
	unsigned char *place;

	if (!stream.open)
		return;
	if (!width || !data)
		size = 0;
	record_body = record_data(XGPU_STREAM_WORLD_AO_CASCADES, sizeof(*record_body), size ? carried_one(size) : 0, &place);
	record_body->x = (uint32_t)x;
	record_body->y = (uint32_t)y;
	record_body->z = (uint32_t)z;
	record_body->width = size ? (uint32_t)width : 0;
	record_body->height = (uint32_t)height;
	record_body->depth = (uint32_t)depth;
	record_body->size = size;
	record_body->data = size ? carry_one(&place, data, size) : 0;
	record_body->pad = 0;
}

void xgpu_backend_world_ao_mesh(unsigned long id, unsigned long count, const float *triangles)
{
	struct xgpu_stream_world_ao_mesh *record_body;
	uint32_t size;
	unsigned char *place;

	if (!stream.open || id >= XGPU_STREAM_WORLD_AO_MESHES || count > XGPU_STREAM_WORLD_AO_MESH_TRIANGLES)
		return;
	if (!id || !triangles)
		count = 0;
	size = (uint32_t)(count * 36u);
	record_body = record_data(XGPU_STREAM_WORLD_AO_MESH, sizeof(*record_body), size ? carried_one(size) : 0, &place);
	record_body->id = (uint32_t)id;
	record_body->count = (uint32_t)count;
	record_body->size = size;
	record_body->data = size ? carry_one(&place, triangles, size) : 0;
	record_body->kind = XGPU_WORLD_AO_MESH_TRIANGLES;
	record_body->pad[0] = record_body->pad[1] = 0;
}

/* (WORLD_AO_MESH, id 0) count records of size bytes each of a kind */
static void world_rt_records(const void *records, unsigned long count, uint32_t each, uint32_t kind,
	unsigned long most)
{
	struct xgpu_stream_world_ao_mesh *record_body;
	unsigned char *place;
	uint32_t size;

	if (!stream.open || !records || !count)
		return;
	if (count > most)
		count = most;
	size = (uint32_t)count * each;
	record_body = record_data(XGPU_STREAM_WORLD_AO_MESH, sizeof(*record_body), carried_one(size), &place);
	record_body->id = 0;
	record_body->count = (uint32_t)count;
	record_body->size = size;
	record_body->data = carry_one(&place, records, size);
	record_body->kind = kind;
	record_body->pad[0] = record_body->pad[1] = 0;
}

void xgpu_backend_world_rt_material_evals(const struct xgpu_world_rt_material_eval *evals, unsigned long count)
{
	world_rt_records(evals, count, (uint32_t)sizeof(*evals), XGPU_WORLD_AO_MESH_MATERIALS, XGPU_WORLD_RT_MATERIALS);
}

void xgpu_backend_world_rt_material_frame(const struct xgpu_world_rt_material_frame *frames, unsigned long count)
{
	world_rt_records(frames, count, (uint32_t)sizeof(*frames), XGPU_WORLD_AO_MESH_MATERIAL_FRAME,
		XGPU_WORLD_RT_MATERIALS);
}

void xgpu_backend_world_rt_instance_colours(const unsigned int *words, unsigned long count)
{
	world_rt_records(words, count, (uint32_t)sizeof(*words), XGPU_WORLD_AO_MESH_INSTANCE_COLOURS,
		2u * XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM + 3u * XGPU_WORLD_RT_INSTANCE_COLOUR_ENTRIES);
}

void xgpu_backend_world_rt_glows(const struct xgpu_world_rt_glow *glows, unsigned long count)
{
	world_rt_records(glows, count, (uint32_t)sizeof(*glows), XGPU_WORLD_AO_MESH_GLOWS, XGPU_WORLD_RT_GLOWS);
}

void xgpu_backend_world_rt_instance_moves(const struct xgpu_world_ao_instance_move *moves, unsigned long count)
{
	world_rt_records(moves, count, (uint32_t)sizeof(*moves), XGPU_WORLD_AO_MESH_INSTANCE_MOVES,
		XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM);
}

void xgpu_backend_world_rt_facts(unsigned int kind, const unsigned int *pairs, unsigned long count)
{
	if (kind == XGPU_WORLD_AO_MESH_INSTANCE_FACTS)
		world_rt_records(pairs, count, 8u, kind, XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM);
	else if (kind == XGPU_WORLD_AO_MESH_TEXTURE_FACTS)
		world_rt_records(pairs, count, 8u, kind, XGPU_WORLD_RT_TEXTURES);
}

void xgpu_backend_world_rt_water_wakes(const void *wakes, unsigned int count);

void xgpu_backend_world_rt_water_wakes(const void *wakes, unsigned int count)
{
	struct xgpu_stream_world_ao_mesh *record_body;
	unsigned char *place;
	uint32_t size;

	if (!stream.open)
		return;
	if (count > XGPU_WORLD_RT_WATER_WAKES)
		count = XGPU_WORLD_RT_WATER_WAKES;
	if (count && !wakes)
		count = 0;
	size = (uint32_t)(count * sizeof(struct xgpu_world_rt_water_wake));
	record_body = record_data(XGPU_STREAM_WORLD_AO_MESH, sizeof(*record_body), size ? carried_one(size) : 0, &place);
	record_body->id = 0;
	record_body->count = count;
	record_body->size = size;
	record_body->data = size ? carry_one(&place, wakes, size) : 0;
	record_body->kind = XGPU_WORLD_AO_MESH_WATER_WAKES;
	record_body->pad[0] = record_body->pad[1] = 0;
}

void xgpu_backend_world_rt_weather(const void *weather);

void xgpu_backend_world_rt_weather(const void *weather)
{
	struct xgpu_stream_world_ao_mesh *record_body;
	unsigned char *place;
	uint32_t size;

	if (!stream.open)
		return;
	size = weather ? (uint32_t)sizeof(struct xgpu_world_rt_weather) : 0u;
	record_body = record_data(XGPU_STREAM_WORLD_AO_MESH, sizeof(*record_body), size ? carried_one(size) : 0, &place);
	record_body->id = 0;
	record_body->count = weather ? 1u : 0u;
	record_body->size = size;
	record_body->data = size ? carry_one(&place, weather, size) : 0;
	record_body->kind = XGPU_WORLD_AO_MESH_WEATHER;
	record_body->pad[0] = record_body->pad[1] = 0;
}

void xgpu_backend_world_rt_blasts(const void *blasts, unsigned int count);

void xgpu_backend_world_rt_blasts(const void *blasts, unsigned int count)
{
	struct xgpu_stream_world_ao_mesh *record_body;
	unsigned char *place;
	uint32_t size;

	if (!stream.open)
		return;
	if (count > XGPU_WORLD_RT_BLASTS)
		count = XGPU_WORLD_RT_BLASTS;
	if (count && !blasts)
		count = 0;
	size = (uint32_t)(count * sizeof(struct xgpu_world_rt_blast));
	record_body = record_data(XGPU_STREAM_WORLD_AO_MESH, sizeof(*record_body), size ? carried_one(size) : 0, &place);
	record_body->id = 0;
	record_body->count = count;
	record_body->size = size;
	record_body->data = size ? carry_one(&place, blasts, size) : 0;
	record_body->kind = XGPU_WORLD_AO_MESH_BLASTS;
	record_body->pad[0] = record_body->pad[1] = 0;
}

void xgpu_backend_world_rt_vol_effects(const void *effects, unsigned int count)
{
	struct xgpu_stream_world_ao_mesh *record_body;
	unsigned char *place;
	uint32_t size;

	if (!stream.open)
		return;
	if (count > XGPU_WORLD_RT_VOL_EFFECTS)
		count = XGPU_WORLD_RT_VOL_EFFECTS;
	if (count && !effects)
		count = 0;
	size = (uint32_t)(count * sizeof(struct xgpu_world_rt_vol_effect));
	record_body = record_data(XGPU_STREAM_WORLD_AO_MESH, sizeof(*record_body), size ? carried_one(size) : 0, &place);
	record_body->id = 0;
	record_body->count = count;
	record_body->size = size;
	record_body->data = size ? carry_one(&place, effects, size) : 0;
	record_body->kind = XGPU_WORLD_AO_MESH_VOL_EFFECTS;
	record_body->pad[0] = record_body->pad[1] = 0;
}

void xgpu_backend_world_rt_sky_atmo(const void *atmo);

void xgpu_backend_world_rt_sky_atmo(const void *atmo)
{
	struct xgpu_stream_world_ao_mesh *record_body;
	unsigned char *place;
	uint32_t size;

	if (!stream.open)
		return;
	size = atmo ? (uint32_t)sizeof(struct xgpu_world_rt_sky_atmo) : 0u;
	record_body = record_data(XGPU_STREAM_WORLD_AO_MESH, sizeof(*record_body), size ? carried_one(size) : 0, &place);
	record_body->id = 0;
	record_body->count = atmo ? 1u : 0u;
	record_body->size = size;
	record_body->data = size ? carry_one(&place, atmo, size) : 0;
	record_body->kind = XGPU_WORLD_AO_MESH_SKY_ATMO;
	record_body->pad[0] = record_body->pad[1] = 0;
}

void xgpu_backend_world_rt_blood_decals(const void *decals, unsigned int count)
{
	struct xgpu_stream_world_ao_mesh *record_body;
	unsigned char *place;
	uint32_t size;

	if (!stream.open)
		return;
	if (count > XGPU_WORLD_RT_BLOOD_DECALS)
		count = XGPU_WORLD_RT_BLOOD_DECALS;
	if (count && !decals)
		count = 0;
	size = (uint32_t)(count * sizeof(struct xgpu_world_rt_blood_decal));
	record_body = record_data(XGPU_STREAM_WORLD_AO_MESH, sizeof(*record_body), size ? carried_one(size) : 0, &place);
	record_body->id = 0;
	record_body->count = count;
	record_body->size = size;
	record_body->data = size ? carry_one(&place, decals, size) : 0;
	record_body->kind = XGPU_WORLD_AO_MESH_BLOOD_DECALS;
	record_body->pad[0] = record_body->pad[1] = 0;
}

void xgpu_backend_world_rt_sim_agents(const void *agents, unsigned int count)
{
	struct xgpu_stream_world_ao_mesh *record_body;
	unsigned char *place;
	uint32_t size;

	if (!stream.open)
		return;
	if (count > XGPU_WORLD_RT_SIM_AGENTS)
		count = XGPU_WORLD_RT_SIM_AGENTS;
	if (count && !agents)
		count = 0;
	size = (uint32_t)(count * sizeof(struct xgpu_world_rt_sim_agent));
	record_body = record_data(XGPU_STREAM_WORLD_AO_MESH, sizeof(*record_body), size ? carried_one(size) : 0, &place);
	record_body->id = 0;
	record_body->count = count;
	record_body->size = size;
	record_body->data = size ? carry_one(&place, agents, size) : 0;
	record_body->kind = XGPU_WORLD_AO_MESH_SIM_AGENTS;
	record_body->pad[0] = record_body->pad[1] = 0;
}

void xgpu_backend_world_rt_cluster_pvs(const void *data, unsigned long size)
{
	struct xgpu_stream_world_ao_mesh *record_body;
	unsigned char *place;
	uint32_t bytes, words;

	if (!stream.open)
		return;
	if (!data || size == 0ul)
	{
		bytes = 0u;
		words = 0u;
	}
	else
	{
		uint32_t min_bytes = XGPU_WORLD_RT_CLUSTER_PVS_HEADER_WORDS * 4u;
		uint32_t max_bytes = XGPU_WORLD_RT_CLUSTER_PVS_MAX_WORDS * 4u;

		if (size < min_bytes || size > max_bytes || (size & 3ul) != 0ul)
			return;
		bytes = (uint32_t)size;
		words = bytes / 4u;
	}
	record_body = record_data(XGPU_STREAM_WORLD_AO_MESH, sizeof(*record_body), bytes ? carried_one(bytes) : 0, &place);
	record_body->id = 0;
	record_body->count = words;
	record_body->size = bytes;
	record_body->data = bytes ? carry_one(&place, data, bytes) : 0;
	record_body->kind = XGPU_WORLD_AO_MESH_CLUSTER_PVS;
	record_body->pad[0] = record_body->pad[1] = 0;
}

static void world_rt_mesh_kind(unsigned long id, const void *data, unsigned long size, uint32_t kind);

void xgpu_backend_world_ao_mesh_indexed(unsigned long id, const void *data, unsigned long size)
{
	world_rt_mesh_kind(id, data, size, XGPU_WORLD_AO_MESH_INDEXED);
}

void *xgpu_backend_world_ao_mesh_alloc(unsigned long size)
{
	if (!stream.open || !size || size > 0x7fffffffUL - XGPU_STREAM_DATA_ALIGNMENT)
		return NULL;
	return stream_allocate(XGPU_STREAM_DATA_ALIGNMENT, align_up((uint32_t)size, XGPU_STREAM_DATA_ALIGNMENT));
}

void xgpu_backend_world_ao_mesh_indexed_owned(unsigned long id, void *data, unsigned long size)
{
	const struct xgpu_world_rt_mesh *mesh = data;
	struct xgpu_stream_world_ao_mesh *record_body;

	if (!data)
		return;
	if (!stream.open || !id || id >= XGPU_STREAM_WORLD_AO_MESHES || size < sizeof(*mesh) ||
		size > 0x7fffffffUL || mesh->triangle_count > XGPU_STREAM_WORLD_AO_MESH_TRIANGLES)
	{
		stream_free(data);
		return;
	}
	asides_reserve(1);
	record_body = record(XGPU_STREAM_WORLD_AO_MESH, sizeof(*record_body));
	record_body->id = (uint32_t)id;
	record_body->count = mesh->triangle_count;
	record_body->size = (uint32_t)size;
	record_body->data = aside(data);
	record_body->kind = XGPU_WORLD_AO_MESH_INDEXED;
	record_body->pad[0] = record_body->pad[1] = 0;
}

void xgpu_backend_world_rt_skinned_mesh(unsigned long id, const void *data, unsigned long size)
{
	world_rt_mesh_kind(id, data, size, XGPU_WORLD_AO_MESH_SKINNED);
}

void xgpu_backend_world_rt_skinned_parts(unsigned long id, const struct xgpu_world_rt_skinned_part *parts,
	unsigned long count)
{
	struct xgpu_stream_world_ao_mesh *record_body;
	unsigned char *place;
	uint32_t size;

	if (!stream.open || !id || id >= XGPU_STREAM_WORLD_AO_MESHES || !parts || !count)
		return;
	if (count > XGPU_WORLD_RT_SKINNED_PARTS_MAX)
		count = XGPU_WORLD_RT_SKINNED_PARTS_MAX;
	size = (uint32_t)(count * sizeof(*parts));
	record_body = record_data(XGPU_STREAM_WORLD_AO_MESH, sizeof(*record_body), carried_one(size), &place);
	record_body->id = (uint32_t)id;
	record_body->count = (uint32_t)count;
	record_body->size = size;
	record_body->data = carry_one(&place, parts, size);
	record_body->kind = XGPU_WORLD_AO_MESH_SKINNED_PARTS;
	record_body->pad[0] = record_body->pad[1] = 0;
}

void xgpu_backend_world_rt_poses(const struct xgpu_world_rt_pose *poses, unsigned long count)
{
	struct xgpu_stream_world_ao_mesh *record_body;
	unsigned char *place;
	uint32_t size;

	if (!stream.open || !poses || !count)
		return;
	if (count > XGPU_WORLD_RT_POSES)
		count = XGPU_WORLD_RT_POSES;
	size = (uint32_t)(count * sizeof(*poses));
	record_body = record_data(XGPU_STREAM_WORLD_AO_MESH, sizeof(*record_body), carried_one(size), &place);
	record_body->id = 0;
	record_body->count = (uint32_t)count;
	record_body->size = size;
	record_body->data = carry_one(&place, poses, size);
	record_body->kind = XGPU_WORLD_AO_MESH_POSES;
	record_body->pad[0] = record_body->pad[1] = 0;
}

void xgpu_backend_world_rt_keyframes(const struct xgpu_world_rt_keyframe_header *headers, unsigned long count,
	const struct xgpu_world_rt_trs *trs, unsigned long trs_count)
{
	struct xgpu_stream_world_rt_keyframes *record_body;
	unsigned char *place;
	uint32_t header_bytes, trs_bytes, total_bytes;
	uint32_t data_address;

	if (!stream.open || !headers || !count)
		return;
	if (count > XGPU_WORLD_RT_POSES)
		count = XGPU_WORLD_RT_POSES;
	if (!trs)
		trs_count = 0;
	if (trs_count > XGPU_WORLD_RT_POSES * XGPU_WORLD_RT_POSE_NODES * 2u)
		trs_count = XGPU_WORLD_RT_POSES * XGPU_WORLD_RT_POSE_NODES * 2u;
	header_bytes = (uint32_t)(count * sizeof(*headers));
	trs_bytes = (uint32_t)(trs_count * sizeof(*trs));
	total_bytes = header_bytes + trs_bytes;
	if (total_bytes <= stream.inline_limit)
	{
		record_body = record_data(XGPU_STREAM_WORLD_RT_KEYFRAMES, sizeof(*record_body), total_bytes, &place);
		memcpy(place, headers, header_bytes);
		if (trs_bytes)
			memcpy(place + header_bytes, trs, trs_bytes);
		data_address = STREAM_ADDRESS(place);
	}
	else
	{
		unsigned char *copy;

		asides_reserve(1);
		copy = stream_allocate(XGPU_STREAM_DATA_ALIGNMENT, align_up(total_bytes, XGPU_STREAM_DATA_ALIGNMENT));
		if (!copy)
			return;
		memcpy(copy, headers, header_bytes);
		if (trs_bytes)
			memcpy(copy + header_bytes, trs, trs_bytes);
		record_body = record_data(XGPU_STREAM_WORLD_RT_KEYFRAMES, sizeof(*record_body), 0, &place);
		data_address = aside(copy);
	}
	record_body->count = (uint32_t)count;
	record_body->trs_count = (uint32_t)trs_count;
	record_body->data = data_address;
	record_body->size = total_bytes;
	record_body->pad = 0;
}

void xgpu_backend_photo_mode(unsigned int active, unsigned int sample_index, unsigned int bounces, unsigned int flags)
{
	struct xgpu_stream_photo_mode *record_body;

	if (!stream.open)
		return;
	record_body = record(XGPU_STREAM_PHOTO_MODE, sizeof(*record_body));
	record_body->active = active ? 1u : 0u;
	record_body->sample_index = (uint32_t)sample_index;
	record_body->bounces = (uint32_t)bounces;
	record_body->flags = (uint32_t)flags;
	record_body->pad = 0u;
}

static void world_rt_mesh_kind(unsigned long id, const void *data, unsigned long size, uint32_t kind)
{
	const struct xgpu_world_rt_mesh *mesh = data;
	struct xgpu_stream_world_ao_mesh *record_body;
	unsigned char *place;

	if (!stream.open || !id || id >= XGPU_STREAM_WORLD_AO_MESHES || !data || size < sizeof(*mesh) ||
		size > 0x7fffffffUL || mesh->triangle_count > XGPU_STREAM_WORLD_AO_MESH_TRIANGLES)
		return;
	record_body = record_data(XGPU_STREAM_WORLD_AO_MESH, sizeof(*record_body), carried_one((uint32_t)size), &place);
	record_body->id = (uint32_t)id;
	record_body->count = mesh->triangle_count;
	record_body->size = (uint32_t)size;
	record_body->data = carry_one(&place, data, (uint32_t)size);
	record_body->kind = kind;
	record_body->pad[0] = record_body->pad[1] = 0;
}

void xgpu_backend_world_rt_textures(const struct xgpu_backend_rt_texture *textures, unsigned long count,
	const void *palette)
{
	struct xgpu_world_rt_texture described[64];
	struct xgpu_stream_world_ao_mesh *record_body;
	unsigned char *place;
	unsigned long index;

	if (!stream.open || !count)
		return;
	/* (a record of at most 64 at a time) */
	if (count > 64)
	{
		xgpu_backend_world_rt_textures(textures, 64, palette);
		xgpu_backend_world_rt_textures(textures + 64, count - 64, palette);
		return;
	}
	memset(described, 0, sizeof(described));
	for (index = 0; index < count; index++)
	{
		struct xgpu_stream_texture_stage *stage = &described[index].stage;

		described[index].slot = (uint32_t)textures[index].slot;
		stage->sampled = 1;
		stage->sampler_type = _xgpu_sampler_2d;
#ifndef XGPU_STREAM_TEST
		if (textures[index].header)
		{
			/* (an Xbox texture's header: its format and size words, as
			the backend reads them: D3D's Common, Data, Lock, Format, Size;
			also resolve high-res / MCC texture replacements so 2D MCC
			textures bind as XGPU_STREAM_SOURCE_IMAGE instead of invalid
			0xFFFFFFFF Xbox addresses in RT/PT) */
			const uint32_t *words = textures[index].header;
			struct xgpu_texture_description description;
			const struct xgpu_image *image;
			unsigned int number;

			xgpu_texture_describe(words[3], words[4], &description);
			number = xgpu_texture_replacement(STREAM_ADDRESS(textures[index].header), &description);
			if ((image = xgpu_image_get(number)) != NULL)
			{
				stage->source = XGPU_STREAM_SOURCE_IMAGE;
				stage->resource = number;
				stage->resource_format = (uint32_t)image->format;
				stage->resource_size = (uint32_t)image->serial;
				stage->data = STREAM_ADDRESS(image->pixels);
				stage->width = (uint32_t)image->width;
				stage->height = (uint32_t)image->height;
				stage->levels = (uint32_t)image->levels;
				stage->palette = 0;
			}
			else
			{
				stage->source = XGPU_SOURCE_TEXTURE;
				stage->resource = STREAM_ADDRESS(textures[index].header);
				stage->resource_format = words[3];
				stage->resource_size = words[4];
				/* (a palettized one's texels the palette's indices: the
				device's, as a draw's stage has it) */
				stage->palette = palette ? STREAM_ADDRESS(palette) : 0;
			}
		}
		else if (textures[index].image)
		{
			const struct xgpu_image *image = xgpu_image_get(textures[index].image);

			if (image)
			{
				stage->source = XGPU_STREAM_SOURCE_IMAGE;
				stage->resource = textures[index].image;
				stage->resource_format = (uint32_t)image->format;
				stage->resource_size = (uint32_t)image->serial;
				stage->data = STREAM_ADDRESS(image->pixels);
				stage->width = (uint32_t)image->width;
				stage->height = (uint32_t)image->height;
				stage->levels = (uint32_t)image->levels;
			}
		}
#endif
	}
	record_body = record_data(XGPU_STREAM_WORLD_AO_MESH, sizeof(*record_body),
		carried_one((uint32_t)(count * sizeof(described[0]))), &place);
	record_body->id = 0;
	record_body->count = (uint32_t)count;
	record_body->size = (uint32_t)(count * sizeof(described[0]));
	record_body->data = carry_one(&place, described, record_body->size);
	record_body->kind = XGPU_WORLD_AO_MESH_TEXTURES;
	record_body->pad[0] = record_body->pad[1] = 0;
}

void xgpu_backend_world_ao_mesh_release(unsigned long id)
{
	struct xgpu_stream_world_ao_mesh *record_body;
	unsigned char *place;

	if (!stream.open || !id || id >= XGPU_STREAM_WORLD_AO_MESHES)
		return;
	record_body = record_data(XGPU_STREAM_WORLD_AO_MESH, sizeof(*record_body), 0, &place);
	record_body->id = (uint32_t)id;
	record_body->count = 0;
	record_body->size = 0;
	record_body->data = 0;
	record_body->kind = XGPU_WORLD_AO_MESH_RELEASE;
	record_body->pad[0] = record_body->pad[1] = 0;
}

void xgpu_backend_world_ao_instances(const struct xgpu_world_ao_instance *instances, unsigned long count)
{
	struct xgpu_stream_world_ao_instances *record_body;
	uint32_t size;
	unsigned char *place;

	if (!stream.open)
		return;
	if (count > XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM)
		count = XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM;
	if (!instances)
		count = 0;
	size = (uint32_t)(count * sizeof(struct xgpu_world_ao_instance));
	record_body = record_data(XGPU_STREAM_WORLD_AO_INSTANCES, sizeof(*record_body), size ? carried_one(size) : 0,
		&place);
	record_body->count = (uint32_t)count;
	record_body->size = size;
	record_body->data = size ? carry_one(&place, instances, size) : 0;
}

/* (the host writes the ring's display_hdr and display_headroom as it looks
at its display) */
BOOL xgpu_backend_display_hdr(float *headroom)
{
	uint32_t bits;
	float value;

	*headroom = 1.0f;
	if (!stream.open)
		return FALSE;
	bits = __atomic_load_n(&stream.ring->display_headroom, __ATOMIC_ACQUIRE);
	memcpy(&value, &bits, sizeof(value));
	if (value >= 1.0f && value < 1000.0f)
		*headroom = value;
	return __atomic_load_n(&stream.ring->display_hdr, __ATOMIC_ACQUIRE) != 0;
}

/* (and display_white, display_white_reported) */
BOOL xgpu_backend_display_white(float *nits)
{
	uint32_t bits;
	float value;

	*nits = 0.0f;
	if (!stream.open)
		return FALSE;
	bits = __atomic_load_n(&stream.ring->display_white, __ATOMIC_ACQUIRE);
	memcpy(&value, &bits, sizeof(value));
	if (value > 0.0f && value < 100000.0f)
		*nits = value;
	return __atomic_load_n(&stream.ring->display_white_reported, __ATOMIC_ACQUIRE) != 0;
}

/* ---------- render targets */

void xgpu_backend_target_create(xgpu_target target, const struct xgpu_target_description *description)
{
	struct xgpu_stream_target_create *record_body;

	if (!stream.open)
		return;
	record_body = record(XGPU_STREAM_TARGET_CREATE, sizeof(*record_body));
	record_body->target = target;
	record_body->width = (uint32_t)description->width;
	record_body->height = (uint32_t)description->height;
	record_body->depth = description->depth ? 1 : 0;
	record_body->layers = (uint8_t)description->layers;
	record_body->format = (uint8_t)(description->depth ? XGPU_FORMAT_D24S8 :
		description->format ? description->format : XGPU_FORMAT_BGRA8);
	if (target < TARGET_MAXIMUM)
	{
		stream.targets[target].width = record_body->width;
		stream.targets[target].height = record_body->height;
	}
}

void xgpu_backend_target_delete(xgpu_target target)
{
	if (!stream.open)
		return;
	record_value(XGPU_STREAM_TARGET_DELETE, target);
	if (target < TARGET_MAXIMUM)
		stream.targets[target].width = stream.targets[target].height = 0;
}

void xgpu_backend_target_multisample(xgpu_target target, int samples)
{
	struct xgpu_stream_target_multisample *record_body;

	if (!stream.open)
		return;
	record_body = record(XGPU_STREAM_TARGET_MULTISAMPLE, sizeof(*record_body));
	record_body->target = target;
	record_body->samples = samples;
}

void xgpu_backend_target_resolve(xgpu_target target)
{
	if (stream.open)
		record_value(XGPU_STREAM_TARGET_RESOLVE, target);
}

void xgpu_backend_set_targets(xgpu_target color, int hud_group, xgpu_target depth, int views, int base, int samples)
{
	struct xgpu_stream_set_targets *record_body;

	if (!stream.open)
		return;
	preparation_commit();
	/* (another colour: the compose's ownership let go of, as the backend's) */
	if (color != compose.color)
	{
		compose.owned = FALSE;
		if (compose.walking)
			compose.walk_moved = TRUE;
	}
	compose.color = color;
	record_body = record(XGPU_STREAM_SET_TARGETS, sizeof(*record_body));
	record_body->color = color;
	record_body->depth = depth;
	record_body->hud_group = (int8_t)hud_group;
	record_body->views = (int8_t)views;
	record_body->base = (uint8_t)base;
	record_body->samples = (uint8_t)samples;
}

void xgpu_backend_clear(unsigned long flags, const float color[4], float depth, unsigned long stencil,
	const long (*rectangles)[4], unsigned long count)
{
	struct xgpu_stream_clear *record_body;
	unsigned long index;
	int corner;

	if (!stream.open)
		return;
	/* (rectangles are few: the viewport's, a split screen's) */
	if (count > 256)
		count = 256;
	record_body = record(XGPU_STREAM_CLEAR, (uint32_t)(sizeof(*record_body) + count * sizeof(record_body->rectangles[0])));
	record_body->flags = (uint32_t)flags;
	memcpy(record_body->color, color, sizeof(record_body->color));
	record_body->depth = depth;
	record_body->stencil = (uint32_t)stencil;
	record_body->count = (uint32_t)count;
	for (index = 0; index < count; index++)
	{
		for (corner = 0; corner < 4; corner++)
			record_body->rectangles[index][corner] = (int32_t)rectangles[index][corner];
	}
}

void xgpu_backend_clear_target(xgpu_target target, const float color[4])
{
	struct xgpu_stream_clear_target *record_body;

	if (!stream.open)
		return;
	record_body = record(XGPU_STREAM_CLEAR_TARGET, sizeof(*record_body));
	record_body->target = target;
	memcpy(record_body->color, color, sizeof(record_body->color));
}

unsigned char *xgpu_backend_read_target(xgpu_target target, int layer, BOOL tone_map)
{
	struct xgpu_stream_read_target *record_body;
	unsigned char *pixels;
	uint32_t size;

	if (!stream.open || target >= TARGET_MAXIMUM || !stream.targets[target].width)
		return NULL;
	size = stream.targets[target].width * stream.targets[target].height * 4;
	pixels = stream_allocate(16, size);
	if (!pixels)
		return NULL;
	record_body = record(XGPU_STREAM_READ_TARGET, sizeof(*record_body));
	record_body->target = target;
	record_body->layer = layer;
	record_body->tone_map = tone_map ? 1 : 0;
	record_body->pixels = STREAM_ADDRESS(pixels);
	record_body->size = size;
	record_body->reply = STREAM_ADDRESS(&stream.replies->value);
	stream.replies->value = 0;
	synchronous();
	if (!stream.replies->value)
	{
		stream_free(pixels);
		return NULL;
	}
	return pixels;
}

unsigned short *xgpu_backend_read_target_halves(xgpu_target target)
{
	struct xgpu_stream_read_target *record_body;
	unsigned char *pixels;
	uint32_t size;

	if (!stream.open || target >= TARGET_MAXIMUM || !stream.targets[target].width)
		return NULL;
	size = stream.targets[target].width * stream.targets[target].height * 8;
	pixels = stream_allocate(16, size);
	if (!pixels)
		return NULL;
	record_body = record(XGPU_STREAM_READ_TARGET, sizeof(*record_body));
	record_body->target = target;
	record_body->layer = -1;
	record_body->tone_map = XGPU_STREAM_READ_HALVES;
	record_body->pixels = STREAM_ADDRESS(pixels);
	record_body->size = size;
	record_body->reply = STREAM_ADDRESS(&stream.replies->value);
	stream.replies->value = 0;
	synchronous();
	if (!stream.replies->value)
	{
		stream_free(pixels);
		return NULL;
	}
	return (unsigned short *)pixels;
}

BOOL xgpu_backend_read_thumbnail(xgpu_target target, unsigned char *rgb, unsigned long width, unsigned long height,
	unsigned long samples, volatile unsigned int *done)
{
	struct xgpu_stream_read_thumbnail *record_body;

	if (!stream.open || target >= TARGET_MAXIMUM || !stream.targets[target].width || !rgb || !done || !width ||
		!height || !samples)
		return FALSE;
	*done = 0;
	record_body = record(XGPU_STREAM_READ_THUMBNAIL, sizeof(*record_body));
	record_body->target = target;
	record_body->source_width = stream.targets[target].width;
	record_body->source_height = stream.targets[target].height;
	record_body->width = (uint32_t)width;
	record_body->height = (uint32_t)height;
	record_body->samples = (uint32_t)samples;
	record_body->pixels = STREAM_ADDRESS(rgb);
	record_body->size = (uint32_t)(width * height * 3);
	record_body->done = STREAM_ADDRESS(done);
	return TRUE;
}

BOOL xgpu_backend_screenshot(xgpu_target target, const char *directory, char *name, unsigned long name_size)
{
	struct xgpu_stream_screenshot *record_body;
	unsigned char *pixels;
	char *written_name;
	uint32_t size, length;
	BOOL written;

	if (!name || !name_size)
		return FALSE;
	name[0] = 0;
	if (!stream.open || target >= TARGET_MAXIMUM || !stream.targets[target].width || !directory || !directory[0])
		return FALSE;
	length = (uint32_t)strlen(directory);
	if (length > 4096)
		return FALSE;
	size = stream.targets[target].width * stream.targets[target].height * 4;
	/* (the pixels, then the name the host writes) */
	pixels = stream_allocate(16, size + XGPU_STREAM_SCREENSHOT_NAME);
	if (!pixels)
		return FALSE;
	written_name = (char *)pixels + size;
	record_body = record(XGPU_STREAM_SCREENSHOT, (uint32_t)sizeof(*record_body) + length + 1);
	record_body->target = target;
	record_body->width = stream.targets[target].width;
	record_body->height = stream.targets[target].height;
	record_body->pixels = STREAM_ADDRESS(pixels);
	record_body->size = size;
	record_body->name = STREAM_ADDRESS(written_name);
	record_body->reply = STREAM_ADDRESS(&stream.replies->value);
	memcpy(record_body->directory, directory, length + 1);
	written_name[0] = 0;
	stream.replies->value = 0;
	synchronous();
	written = stream.replies->value != 0;
	written_name[XGPU_STREAM_SCREENSHOT_NAME - 1] = 0;
	snprintf(name, name_size, "%s", written_name);
	stream_free(pixels);
	return written;
}

/* ---------- textures */

void xgpu_backend_texture_describe(DWORD resource, DWORD palette, struct xgpu_texture_description *description,
	int *kind)
{
	const D3DBaseTexture *header = INTERFACE_POINTER(resource);

	(void)palette;
	xgpu_texture_describe(header->Format, header->Size, description);
	*kind = description->cube_map ? XGPU_TEXTURE_KIND_CUBE : description->depth > 1 ? XGPU_TEXTURE_KIND_3D :
		XGPU_TEXTURE_KIND_2D;
	/* (a high-res replacement's levels, and what it is) */
#ifndef XGPU_STREAM_TEST
	xgpu_texture_replacement(resource, description);
#endif
}

static void texture_stage_describe(const struct xgpu_texture_source *source, int stage_index,
	struct xgpu_stream_texture_stage *stage, struct xgpu_stream_texture_level *levels)
{
	uint32_t index;

#ifdef XGPU_STREAM_TEST
	(void)stage_index;
#endif
	memset(stage, 0, sizeof(*stage));
	stage->source = source->source;
	stage->sampler_type = source->sampler_type;
	stage->sampled = source->sampled;
	stage->resource = (uint32_t)source->resource;
	stage->palette = (uint32_t)source->palette;
	stage->target = source->target;
	stage->drawn = source->drawn;
	stage->data = (uint32_t)source->data;
	stage->width = (uint32_t)source->width;
	stage->height = (uint32_t)source->height;
	stage->levels = (uint32_t)source->levels;
	stage->rendered_levels = (uint32_t)source->rendered_levels;
	stage->level_count = (uint8_t)(source->rendered_levels < XGPU_MIP_LEVELS ? source->rendered_levels : XGPU_MIP_LEVELS);
	for (index = 0; index < stage->level_count; index++)
	{
		levels[index].target = source->level_targets[index];
		levels[index].written = (uint32_t)source->level_written[index];
	}
	stage->sampler.minify = source->sampler.minify;
	stage->sampler.mip = source->sampler.mip;
	stage->sampler.magnify = source->sampler.magnify;
	memcpy(stage->sampler.address, source->sampler.address, sizeof(stage->sampler.address));
	stage->sampler.lod_bias = source->sampler.lod_bias;
	stage->sampler.first_level = (uint32_t)source->sampler.first_level;
	stage->sampler.anisotropy = (uint32_t)source->sampler.anisotropy;
	stage->sampler.border_color = (uint32_t)source->sampler.border_color;
	if (source->source == XGPU_SOURCE_TEXTURE && source->resource)
	{
		const D3DBaseTexture *header = INTERFACE_POINTER(source->resource);
#ifndef XGPU_STREAM_TEST
		struct xgpu_texture_description description;
		const struct xgpu_image *image;
		unsigned int number;

		/* (a high-res replacement drawn in its place: its image) */
		xgpu_texture_describe(header->Format, header->Size, &description);
		number = xgpu_texture_replacement(source->resource, &description);
		if ((image = xgpu_image_get(number)) != NULL)
		{
			stage->source = XGPU_STREAM_SOURCE_IMAGE;
			stage->resource = number;
			stage->resource_format = (uint32_t)image->format;
			stage->resource_size = (uint32_t)image->serial;
			stage->data = STREAM_ADDRESS(image->pixels);
			stage->width = (uint32_t)image->width;
			stage->height = (uint32_t)image->height;
			stage->levels = (uint32_t)image->levels;
			stage->palette = 0;
		}
		else
#endif
		{
			stage->resource_format = (uint32_t)header->Format;
			stage->resource_size = (uint32_t)header->Size;
#ifndef XGPU_STREAM_TEST
			/* (its channels; or, as they are, the copy whose levels keep the
			draw's alpha test's coverage it is drawn from: xgpu.h) */
			stage->target = (uint32_t)xgpu_texture_channels((unsigned long)PLATFORM_PHYSICAL_TO_VIRTUAL(header->Data),
				stage_index);
			if (!stage->target)
				stage->target = (uint32_t)(source->target & XGPU_TEXTURE_COVERAGE_MASK);
#endif
		}
	}
}

/* the stages described sent (count of them, from first: the four stages,
or the material maps' past them): those that differ from what the host has */
static void textures_send_stages(const struct xgpu_stream_texture_stage *described,
	const struct xgpu_stream_texture_level (*levels)[XGPU_STREAM_MIP_LEVELS], int first, int count)
{
	struct xgpu_stream_set_textures *record_body;
	uint32_t changed = 0;
	uint32_t size = sizeof(*record_body);
	unsigned char *place;
	int index;

	for (index = 0; index < count; index++)
	{
		int stage = first + index;
		uint32_t level_bytes = described[index].level_count * sizeof(levels[0][0]);

		if (stream.stages_sent[stage] && !memcmp(&described[index], &stream.stages[stage], sizeof(described[index])) &&
			!memcmp(levels[index], stream.levels[stage], level_bytes))
			continue;
		changed |= 1u << stage;
		size += sizeof(described[index]) + level_bytes;
	}
	if (!changed)
		return;
	record_body = record(XGPU_STREAM_SET_TEXTURES, size);
	record_body->changed = changed;
	place = (unsigned char *)(record_body + 1);
	for (index = 0; index < count; index++)
	{
		int stage = first + index;
		uint32_t level_bytes = described[index].level_count * sizeof(levels[0][0]);

		if (!(changed & (1u << stage)))
			continue;
		memcpy(place, &described[index], sizeof(described[index]));
		place += sizeof(described[index]);
		memcpy(place, levels[index], level_bytes);
		place += level_bytes;
		stream.stages[stage] = described[index];
		memcpy(stream.levels[stage], levels[index], level_bytes);
		stream.stages_sent[stage] = TRUE;
	}
}

static void textures_send(const struct xgpu_stream_texture_stage described[4],
	const struct xgpu_stream_texture_level levels[4][XGPU_STREAM_MIP_LEVELS])
{
	textures_send_stages(described, levels, 0, 4);
}

/* a model's material maps (xgpu_backend.h): images, or none */
void xgpu_backend_set_material(const struct xgpu_sampler *sampler, unsigned int normal_map, unsigned int orm_map)
{
	struct xgpu_stream_texture_stage described[XGPU_STREAM_TEXTURE_STAGES - XGPU_STREAM_MATERIAL_STAGE];
	struct xgpu_stream_texture_level levels[XGPU_STREAM_TEXTURE_STAGES - XGPU_STREAM_MATERIAL_STAGE][XGPU_STREAM_MIP_LEVELS];
	unsigned int images[2];
	int index;

	if (!stream.open)
		return;
	images[0] = normal_map;
	images[1] = orm_map;
	memset(described, 0, sizeof(described));
	memset(levels, 0, sizeof(levels));
	for (index = 0; index < 2; index++)
	{
		struct xgpu_stream_texture_stage *stage = &described[index];
#ifndef XGPU_STREAM_TEST
		const struct xgpu_image *image = images[index] ? xgpu_image_get(images[index]) : NULL;

		if (!image)
			continue;
		stage->source = XGPU_STREAM_SOURCE_IMAGE;
		stage->sampler_type = _xgpu_sampler_2d;
		stage->sampled = 1;
		stage->resource = images[index];
		stage->resource_format = (uint32_t)image->format;
		stage->resource_size = (uint32_t)image->serial;
		stage->data = STREAM_ADDRESS(image->pixels);
		stage->width = (uint32_t)image->width;
		stage->height = (uint32_t)image->height;
		stage->levels = (uint32_t)image->levels;
		stage->sampler.minify = sampler->minify;
		stage->sampler.mip = sampler->mip;
		stage->sampler.magnify = sampler->magnify;
		memcpy(stage->sampler.address, sampler->address, sizeof(stage->sampler.address));
		stage->sampler.lod_bias = sampler->lod_bias;
		stage->sampler.first_level = (uint32_t)sampler->first_level;
		stage->sampler.anisotropy = (uint32_t)sampler->anisotropy;
		stage->sampler.border_color = (uint32_t)sampler->border_color;
#else
		(void)stage;
		(void)sampler;
#endif
	}
	textures_send_stages(described, (const struct xgpu_stream_texture_level (*)[XGPU_STREAM_MIP_LEVELS])levels,
		XGPU_STREAM_MATERIAL_STAGE, XGPU_STREAM_TEXTURE_STAGES - XGPU_STREAM_MATERIAL_STAGE);
}

void xgpu_backend_set_textures(const struct xgpu_texture_source stages[4])
{
	struct xgpu_stream_texture_stage described[4];
	struct xgpu_stream_texture_level levels[4][XGPU_STREAM_MIP_LEVELS];
	int stage;

	if (!stream.open)
		return;
	for (stage = 0; stage < 4; stage++)
		texture_stage_describe(&stages[stage], stage, &described[stage], levels[stage]);
	textures_send(described, (const struct xgpu_stream_texture_level (*)[XGPU_STREAM_MIP_LEVELS])levels);
}

/* (xgpu_backend_textures_kept's words: the stages, then their levels) */
struct textures_described
{
	struct xgpu_stream_texture_stage stages[4];
	struct xgpu_stream_texture_level levels[4][XGPU_STREAM_MIP_LEVELS];
};
_Static_assert(sizeof(struct textures_described) <= sizeof(((struct xgpu_backend_textures_kept *)0)->words),
	"kept textures");

void xgpu_backend_set_textures_kept(const struct xgpu_texture_source stages[4], struct xgpu_backend_textures_kept *kept,
	unsigned long frame)
{
	struct textures_described *described = (struct textures_described *)kept->words;
	int stage;

	if (!stream.open)
		return;
	/* (described as xgpu_backend_set_textures describes them, the first
	time in the frame: a replacement's use is noted once in a frame) */
	if (kept->frame != frame + 1)
	{
		for (stage = 0; stage < 4; stage++)
			texture_stage_describe(&stages[stage], stage, &described->stages[stage], described->levels[stage]);
		kept->frame = frame + 1;
	}
	textures_send(described->stages,
		(const struct xgpu_stream_texture_level (*)[XGPU_STREAM_MIP_LEVELS])described->levels);
}

BOOL xgpu_backend_textures_kept_same(const struct xgpu_texture_source stages[4],
	struct xgpu_backend_textures_kept *kept, unsigned long frame)
{
	struct textures_described *described = (struct textures_described *)kept->words;
	struct textures_described now;
	int stage;

	memset(&now, 0, sizeof(now));
	for (stage = 0; stage < 4; stage++)
		texture_stage_describe(&stages[stage], stage, &now.stages[stage], now.levels[stage]);
	if (kept->frame != frame + 1)
	{
		*described = now;
		kept->frame = frame + 1;
		return TRUE;
	}
	for (stage = 0; stage < 4; stage++)
	{
		if (memcmp(&now.stages[stage], &described->stages[stage], sizeof(now.stages[stage])) ||
			memcmp(now.levels[stage], described->levels[stage], now.stages[stage].level_count * sizeof(now.levels[0][0])))
			return FALSE;
	}
	return TRUE;
}

/* ---------- pipelines */

/* ---------- numbers (above) */

/* the floats made finite: each not a number or infinite made 0, and said
(what, and the first's register or place) once in a thousand */
static void stream_finite(float *values, unsigned long count, const char *what, unsigned long first)
{
	static unsigned long made;
	unsigned long index;

	for (index = 0; index < count; index++)
	{
		uint32_t bits;

		memcpy(&bits, &values[index], sizeof(bits));
		if ((bits & 0x7f800000u) != 0x7f800000u)
			continue;
		if (made++ % 1000 == 0)
			platform_log("GPU: %s %lu.%c's %s (%08x) drawn as 0 (%lu so far)", what, first + index / 4,
				"xyzw"[index % 4], bits & 0x007fffffu ? "number not a number" : "infinity", (unsigned)bits, made);
		values[index] = 0.0f;
	}
}

/* (a 16-byte vec4/uniform piece compared in place as 64-bit words rather
than by a memcmp call for each) */
static BOOL piece_equal(const unsigned char *now, const unsigned char *had, uint32_t bytes)
{
	uint64_t a[2], b[2];

	if (bytes != 16)
		return !memcmp(now, had, bytes);
	__builtin_memcpy(a, now, 16);
	__builtin_memcpy(b, had, 16);
	return ((a[0] ^ b[0]) | (a[1] ^ b[1])) == 0;
}

/* the registers first to end (not included) known to the host, or not */
static void constants_mark(unsigned long first, unsigned long end, BOOL known)
{
	for (; first < end; first++)
	{
		if (known)
			stream.constants_known[first >> 6] |= 1ull << (first & 63);
		else
			stream.constants_known[first >> 6] &= ~(1ull << (first & 63));
	}
}

static BOOL constant_known(unsigned long reg)
{
	return (stream.constants_known[reg >> 6] & (1ull << (reg & 63))) != 0;
}

void xgpu_backend_set_constants(unsigned long first, const float (*values)[4], unsigned long count)
{
	struct xgpu_stream_constants *record_body;

	if (!stream.open || !count)
		return;
	if (first < XGPU_STREAM_PREVIOUS_CONSTANTS)
	{
		unsigned long end;

		/* (trim leading and trailing registers the host already holds unchanged) */
		if (first + count <= XGPU_STREAM_PREVIOUS_CONSTANTS)
		{
			while (count && constant_known(first) &&
				piece_equal((const unsigned char *)values[0], (const unsigned char *)stream.constants_sent[first], 16))
			{
				first++;
				values++;
				count--;
			}
			if (!count)
				return;
			while (count > 1 && constant_known(first + count - 1) &&
				piece_equal((const unsigned char *)values[count - 1],
					(const unsigned char *)stream.constants_sent[first + count - 1], 16))
			{
				count--;
			}
		}
		end = first + count > XGPU_STREAM_PREVIOUS_CONSTANTS ? XGPU_STREAM_PREVIOUS_CONSTANTS : first + count;
		memcpy(stream.constants_sent[first], values, (end - first) * sizeof(stream.constants_sent[0]));
		constants_mark(first, end, TRUE);
	}
	else if (first < 2 * XGPU_STREAM_PREVIOUS_CONSTANTS)
	{
		unsigned long previous = first - XGPU_STREAM_PREVIOUS_CONSTANTS;
		unsigned long end = previous + count > XGPU_STREAM_PREVIOUS_CONSTANTS ? XGPU_STREAM_PREVIOUS_CONSTANTS : previous + count;

		/* (the previous frame's, set apart: the host copies a register's
		record into its previous one too, so the next record of these is
		sent whatever its values) */
		constants_mark(previous, end, FALSE);
	}
	record_body = record(XGPU_STREAM_CONSTANTS, (uint32_t)(sizeof(*record_body) + count * sizeof(record_body->values[0])));
	record_body->first = (uint32_t)first;
	record_body->count = (uint32_t)count;
	memcpy(record_body->values, values, count * sizeof(record_body->values[0]));
	stream_finite(&record_body->values[0][0], count * 4, "vertex constant", first);
}

void xgpu_backend_vertex_program(unsigned long id, const struct xgpu_vertex_program *program)
{
	struct xgpu_stream_vertex_program *record_body;
	uint32_t count = (uint32_t)program->instruction_count;

	if (!stream.open)
		return;
	if (count > XGPU_STREAM_VERTEX_PROGRAM_MAXIMUM)
		count = XGPU_STREAM_VERTEX_PROGRAM_MAXIMUM;
	record_body = record(XGPU_STREAM_VERTEX_PROGRAM, sizeof(*record_body) + count * XGPU_STREAM_VERTEX_INSTRUCTION_SIZE);
	record_body->id = (uint32_t)id;
	record_body->hash[0] = (uint32_t)program->hash;
	record_body->hash[1] = (uint32_t)(program->hash >> 32);
	record_body->instruction_count = count;
	record_body->projects = program->projects;
	memcpy(record_body->instructions, program->instructions, count * XGPU_STREAM_VERTEX_INSTRUCTION_SIZE);
}

void xgpu_backend_vertex_lighting(unsigned long long program, const struct nv2a_vertex_lighting *lighting)
{
	struct xgpu_stream_vertex_lighting *record_body;

	if (!stream.open)
		return;
	record_body = record(XGPU_STREAM_VERTEX_LIGHTING, sizeof(*record_body));
	record_body->hash[0] = (uint32_t)program;
	record_body->hash[1] = (uint32_t)(program >> 32);
	record_body->lights = lighting->lights;
	record_body->normal_instruction = (uint32_t)lighting->normal_instruction;
	record_body->normal_register = (uint32_t)lighting->normal_register;
	record_body->position_instruction = (uint32_t)lighting->position_instruction;
	record_body->position_register = (uint32_t)lighting->position_register;
	record_body->world_found = lighting->world_found ? 1 : 0;
	record_body->world_instruction = (uint32_t)lighting->world_instruction;
	record_body->world_register = (uint32_t)lighting->world_register;
}

/* port/linux/game/render_marks.c: a new pipeline in play named in the log */
void render_marks_pipeline_unprepared(void);

BOOL xgpu_backend_pipeline(const struct xgpu_pipeline_key *key)
{
	uint32_t id;
	BOOL made;

	if (!stream.open)
		return FALSE;
	/* (numbered by the key as the front end has it, zeroed then filled:
	made the stream's only when it is new) */
	if (stream.pipeline && !memcmp(key, &stream.last_key, sizeof(*key)))
		return __atomic_load_n(&stream.pipelines[stream.pipeline], __ATOMIC_RELAXED) != XGPU_STREAM_PIPELINE_FAILED;
	/* (the last key found is last_key, unless the numbers began again) */
	id = numbering_find(&stream.pipeline_keys, key, &made,
		stream.pipeline && stream.pipeline_keys.last == stream.pipeline);
	memcpy(&stream.last_key, key, sizeof(*key));
	if (made)
	{
		struct xgpu_stream_pipeline_define *define = record(XGPU_STREAM_PIPELINE_DEFINE, sizeof(*define));
		struct xgpu_pixel_program program;

		xgpu_stream_pipeline_key_describe(key, &stream.key);
		define->id = id;
		define->key = stream.key;
		nv2a_pixel_program_decode(&key->pixel, &program);
		xgpu_stream_pixel_program_describe(&program, &define->pixel_program);
		/* (the host's answer comes later) */
		__atomic_store_n(&stream.pipelines[id], XGPU_STREAM_PIPELINE_UNKNOWN, __ATOMIC_RELAXED);
		stream.pipeline = 0;
		if (!stream.preparing)
			render_marks_pipeline_unprepared();
	}
	if (id != stream.pipeline)
	{
		record_value(XGPU_STREAM_PIPELINE, id);
		stream.pipeline = id;
	}
	return __atomic_load_n(&stream.pipelines[id], __ATOMIC_RELAXED) != XGPU_STREAM_PIPELINE_FAILED;
}

void xgpu_backend_pipeline_stand_in(unsigned long number)
{
	struct xgpu_stream_pipeline_stand_in *record_body;

	if (!stream.open || !stream.pipeline)
		return;
	record_body = record(XGPU_STREAM_PIPELINE_STAND_IN, sizeof(*record_body));
	record_body->id = stream.pipeline;
	/* (the same round of numbers alone: XGPU_STREAM_PIPELINES' 14 bits) */
	record_body->stand_in = number >> 16 == stream.pipeline_keys.rounds ? (uint32_t)(number & 0xffff) : 0;
}

BOOL xgpu_backend_pipeline_numbered(unsigned long number, const struct xgpu_pipeline_key *key)
{
	uint32_t id = (uint32_t)(number & 0xffff);

	if (!stream.open)
		return FALSE;
	/* (a number of this round of them is its key's alone: numbering_find) */
	if (!id || number >> 16 != stream.pipeline_keys.rounds || id >= stream.pipeline_keys.next)
		return xgpu_backend_pipeline(key);
	if (id != stream.pipeline)
	{
		/* (as xgpu_backend_pipeline finds it: the last key found, and bound) */
		stream.pipeline_keys.last = id;
		memcpy(&stream.last_key, key, sizeof(*key));
		record_value(XGPU_STREAM_PIPELINE, id);
		stream.pipeline = id;
	}
	return __atomic_load_n(&stream.pipelines[id], __ATOMIC_RELAXED) != XGPU_STREAM_PIPELINE_FAILED;
}

unsigned long xgpu_backend_sent_serial(void)
{
	return sent_forgotten;
}

BOOL xgpu_backend_pipeline_usable(void)
{
	return stream.open && stream.pipeline &&
		__atomic_load_n(&stream.pipelines[stream.pipeline], __ATOMIC_RELAXED) != XGPU_STREAM_PIPELINE_FAILED;
}

unsigned long xgpu_backend_pipeline_number(void)
{
	/* (XGPU_STREAM_PIPELINES: 14 bits) */
	return (unsigned long)stream.pipeline | (unsigned long)stream.pipeline_keys.rounds << 16;
}

unsigned long xgpu_backend_pipelines_defined(void)
{
	/* (numbers 1 to limit - 1 each round) */
	const struct numbering *keys = &stream.pipeline_keys;

	if (!keys->next)
		return 0;
	return (unsigned long)(keys->rounds - keys->begun) * (unsigned long)(keys->limit - 1u) +
		(unsigned long)(keys->next - 1u);
}

static void dynamic_state_describe(const struct xgpu_dynamic_state *dynamic, struct xgpu_stream_dynamic_state *wire)
{
	int index;

	for (index = 0; index < 4; index++)
	{
		wire->viewport[index] = (int32_t)dynamic->viewport[index];
		wire->scissor[index] = (int32_t)dynamic->scissor[index];
		wire->blend_color[index] = dynamic->blend_color[index];
	}
	wire->depth_range[0] = dynamic->depth_range[0];
	wire->depth_range[1] = dynamic->depth_range[1];
	wire->stencil_reference = (uint32_t)dynamic->stencil_reference;
	wire->depth_bias[0] = dynamic->depth_bias[0];
	wire->depth_bias[1] = dynamic->depth_bias[1];
}

void xgpu_backend_draw_state(const struct xgpu_dynamic_state *dynamic, const struct xgpu_draw_uniforms *uniforms,
	unsigned long uniforms_serial)
{
	const unsigned char *now = (const unsigned char *)uniforms;
	unsigned char *had = (unsigned char *)&stream.uniforms;
	struct xgpu_stream_dynamic_state wire;
	struct xgpu_stream_draw_state *record_body;
	uint32_t parts = 0, pieces[2] = {0, 0};
	uint32_t size = sizeof(*record_body);
	unsigned char *place;
	uint32_t piece;

	if (!stream.open)
		return;
	/* (dynamic_state_describe writes every field of wire; 68 bytes, no padding) */
	dynamic_state_describe(dynamic, &wire);
	if (!stream.dynamic_sent || memcmp(&wire, &stream.dynamic, sizeof(wire)))
	{
		parts |= XGPU_STREAM_DRAW_DYNAMIC;
		size += sizeof(wire);
	}
	if (!stream.uniforms_sent || (uint32_t)uniforms_serial != stream.uniforms_serial)
	{
		/* (the pieces that changed: a few constants of the combiners, the
		viewport's, a texture's scale) */
		for (piece = 0; piece < XGPU_STREAM_UNIFORM_PIECES; piece++)
		{
			uint32_t offset = piece * 16;
			uint32_t bytes = sizeof(stream.uniforms) - offset < 16 ? sizeof(stream.uniforms) - offset : 16;

			if (!stream.uniforms_sent || !piece_equal(now + offset, had + offset, bytes))
			{
				pieces[piece / 32] |= 1u << (piece % 32);
				size += 16;
			}
		}
		parts |= XGPU_STREAM_DRAW_UNIFORMS;
	}
	if (!parts)
		return;
	record_body = record(XGPU_STREAM_DRAW_STATE, size);
	record_body->parts = parts;
	record_body->uniforms_serial = (uint32_t)uniforms_serial;
	record_body->pieces[0] = pieces[0];
	record_body->pieces[1] = pieces[1];
	place = (unsigned char *)(record_body + 1);
	if (parts & XGPU_STREAM_DRAW_DYNAMIC)
	{
		memcpy(place, &wire, sizeof(wire));
		place += sizeof(wire);
		stream.dynamic = wire;
		stream.dynamic_sent = TRUE;
	}
	if (pieces[0] | pieces[1])
	{
		uint32_t word;

		for (word = 0; word < 2; word++)
		{
			uint32_t mask = pieces[word];

			while (mask)
			{
				uint32_t bit = (uint32_t)__builtin_ctz(mask);
				uint32_t offset, bytes;

				mask &= mask - 1u;
				piece = word * 32u + bit;
				offset = piece * 16u;
				bytes = sizeof(stream.uniforms) - offset < 16u ? (uint32_t)(sizeof(stream.uniforms) - offset) : 16u;
				memcpy(place, now + offset, bytes);
				memcpy(had + offset, now + offset, bytes);
				stream_finite((float *)place, bytes / 4u, "draw uniform", piece * 4u);
				place += 16;
			}
		}
	}
	if (parts & XGPU_STREAM_DRAW_UNIFORMS)
	{
		stream.uniforms_serial = (uint32_t)uniforms_serial;
		stream.uniforms_sent = TRUE;
	}
}

/* ---------- vertices and draws */

void xgpu_backend_mirror_write(unsigned long segment, unsigned long offset, unsigned long size, const void *data,
	BOOL unused)
{
	struct xgpu_stream_mirror_write *record_body;
	unsigned char *place;

	if (!stream.open || !size)
		return;
	record_body = record_data(XGPU_STREAM_MIRROR_WRITE, sizeof(*record_body), carried_one((uint32_t)size), &place);
	record_body->segment = (uint32_t)segment;
	record_body->offset = (uint32_t)offset;
	record_body->size = (uint32_t)size;
	record_body->unused = unused ? 1 : 0;
	record_body->data = carry_one(&place, data, (uint32_t)size);
}

/* the registers of values that differ from what the host has, those
values now its */
static uint32_t attributes_changed(struct attributes *host, const float (*values)[4], uint32_t registers)
{
	uint32_t mask = registers & ((1u << XGPU_VERTEX_ATTRIBUTE_COUNT) - 1u);
	uint32_t changed = 0;

	while (mask)
	{
		uint32_t reg = (uint32_t)__builtin_ctz(mask);
		uint32_t bit = 1u << reg;

		mask &= mask - 1u;
		if (!(host->sent & bit) ||
			!piece_equal((const unsigned char *)host->values[reg], (const unsigned char *)values[reg], 16))
		{
			memcpy(host->values[reg], values[reg], sizeof(values[reg]));
			changed |= bit;
		}
	}
	host->sent |= changed;
	return changed;
}

static void attributes_write(unsigned char *place, const struct attributes *host, uint32_t changed)
{
	uint32_t mask = changed & ((1u << XGPU_VERTEX_ATTRIBUTE_COUNT) - 1u);

	while (mask)
	{
		uint32_t reg = (uint32_t)__builtin_ctz(mask);

		mask &= mask - 1u;
		memcpy(place, host->values[reg], sizeof(host->values[reg]));
		place += sizeof(host->values[reg]);
	}
}

static int bits(uint32_t value)
{
	return __builtin_popcount(value);
}

static void vertices_write(uint32_t layout, uint32_t present, const struct xgpu_stream_vertex_stream wire[16],
	const void *const sources[16], uint32_t changed, uint32_t pinned);

void xgpu_backend_set_vertices(const struct xgpu_vertex_input *input)
{
	struct xgpu_stream_layout_define *layout = (struct xgpu_stream_layout_define *)stream.layout;
	struct xgpu_stream_vertex_stream wire[16];
	const void *sources[16];
	uint32_t element_count = (uint32_t)input->element_count;
	uint32_t present = 0, fed = 0, pinned = 0, changed;
	uint32_t id, index;
	BOOL made;
	int s;

	if (!stream.open)
		return;
	preparation_commit();
	if (element_count > XGPU_VERTEX_ATTRIBUTE_COUNT)
		element_count = XGPU_VERTEX_ATTRIBUTE_COUNT;
	memset(stream.layout, 0, sizeof(stream.layout));
	layout->declaration = (uint32_t)input->declaration;
	layout->element_count = element_count;
	layout->packed_mask = (uint32_t)input->packed_mask;
	memcpy(layout->elements, input->elements, element_count * sizeof(layout->elements[0]));
	for (index = 0; index < element_count; index++)
		fed |= 1u << (input->elements[index].reg & 15);
	id = numbering_find(&stream.layouts, stream.layout, &made, FALSE);
	if (made)
	{
		struct xgpu_stream_layout_define *define = record(XGPU_STREAM_LAYOUT_DEFINE,
			align_up(sizeof(*define) + element_count * sizeof(define->elements[0]), XGPU_STREAM_RECORD_ALIGNMENT));

		stream.vertices.sent_mirrored = FALSE;
		define->id = id;
		define->declaration = layout->declaration;
		define->element_count = element_count;
		define->packed_mask = layout->packed_mask;
		memcpy(define->elements, layout->elements, element_count * sizeof(define->elements[0]));
	}
	memset(wire, 0, sizeof(wire));
	memset(sources, 0, sizeof(sources));

	for (s = 0; s < 16; s++)
	{
		if (!input->streams[s].present)
			continue;
		present |= 1u << s;
		if (input->streams[s].segment == XGPU_VERTEX_SEGMENT_PINNED)
		{
			pinned |= 1u << s;
			wire[s].segment = -1;
		}
		else
		{
			wire[s].segment = (int32_t)input->streams[s].segment;
		}
		wire[s].offset = (uint32_t)input->streams[s].offset;
		wire[s].bytes = (uint32_t)input->streams[s].bytes;
		wire[s].stride = (uint32_t)input->streams[s].stride;
		sources[s] = wire[s].segment < 0 ? INTERFACE_POINTER(input->streams[s].data) : NULL;
	}
	changed = attributes_changed(&stream.vertex_attributes, input->attributes, ~fed & 0xffff);
	vertices_write(id, present, wire, sources, changed, pinned);
}

/* the VERTICES record: the layout's id, the streams present (their
streamed data at sources, copied into the record, or aside if too large;
pinned streams stay in their frame-cycled guest slots without copying;
sent again, sources NULL: as the last record had them), the inputs' values
that changed */
static void vertices_write(uint32_t layout, uint32_t present, const struct xgpu_stream_vertex_stream wire[16],
	const void *const sources[16], uint32_t changed, uint32_t pinned)
{
	BOOL again = sources == NULL;
	struct xgpu_stream_vertices *record_body;
	struct xgpu_stream_vertex_stream *streams;
	uint32_t streamed = 0, data_size = 0, fixed;
	BOOL inline_data = TRUE;
	unsigned char *place;
	int s;

	for (s = 0; s < 16; s++)
	{
		if ((present & (1u << s)) && wire[s].segment < 0 && !(pinned & (1u << s)))
			streamed += align_up(wire[s].bytes, XGPU_STREAM_DATA_ALIGNMENT);
	}
	if (!again && !streamed && !pinned && !changed && stream.vertices.sent_mirrored &&
		stream.vertices.layout == layout && stream.vertices.present == present)
	{
		BOOL same = TRUE;

		for (s = 0; s < 16; s++)
		{
			if (!(present & (1u << s)))
				continue;
			if (wire[s].segment != stream.vertices.streams[s].segment ||
				wire[s].offset != stream.vertices.streams[s].offset ||
				wire[s].bytes != stream.vertices.streams[s].bytes ||
				wire[s].stride != stream.vertices.streams[s].stride)
			{
				same = FALSE;
				break;
			}
		}
		if (same)
			return;
	}
	if (again)
	{
		/* (as before: inline again if it was, else the same buffers aside) */
		inline_data = stream.vertices.inline_data;
		data_size = inline_data ? streamed : 0;
	}
	else if (streamed)
	{
		data_size = carried(streamed);
		inline_data = data_size != 0;
		if (!inline_data)
			asides_reserve((uint32_t)bits(present & ~pinned));
	}
	fixed = sizeof(*record_body) + bits(present) * sizeof(*streams) +
		bits(changed) * sizeof(stream.vertex_attributes.values[0]);
	record_body = record_data(XGPU_STREAM_VERTICES, fixed, data_size, &place);
	if (!again)
	{
		/* (the buffers aside the last one named are the host's until it
		has this one) */
		asides_unpin();
	}
	record_body->layout = layout;
	record_body->streams = (uint16_t)present;
	record_body->attributes = (uint16_t)changed;
	streams = (struct xgpu_stream_vertex_stream *)(record_body + 1);
	for (s = 0; s < 16; s++)
	{
		if (!(present & (1u << s)))
			continue;
		*streams = wire[s];
		if (wire[s].segment < 0)
		{
			if (pinned & (1u << s))
			{
				if (!again)
					streams->data = wire[s].bytes ? STREAM_ADDRESS(sources[s]) : 0;
			}
			else
			{
				const void *source = again ? STREAM_POINTER(wire[s].data) : sources[s];

				if (inline_data)
					streams->data = carry(&place, source, wire[s].bytes);
				else if (!again)
					streams->data = carry_pinned(NULL, source, wire[s].bytes, TRUE);
			}
		}
		stream.vertices.streams[s] = *streams;
		streams++;
	}
	attributes_write((unsigned char *)streams, &stream.vertex_attributes, changed);
	stream.vertices.streamed = streamed != 0;
	stream.vertices.sent_mirrored = streamed == 0 && pinned == 0 && !stream.preparing;
	stream.vertices.inline_data = inline_data;
	stream.vertices.batch = stream.batch;
	stream.vertices.position = stream.position - record_size(record_body);
	stream.vertices.fixed = fixed;
	stream.vertices.size = fixed + (inline_data ? streamed + XGPU_STREAM_DATA_ALIGNMENT : 0);
	stream.vertices.layout = layout;
	stream.vertices.present = present;
	stream.vertices.pinned = pinned;
}

/* before size bytes are written from position: if they would reach the
last VERTICES record's (a ring later), its streamed data is set aside
(the draws after it may need it sent again: vertices_ensure), and the
host's copy is no longer the one to read */
static void vertices_keep(uint32_t size)
{
	int s;

	if (!stream.vertices.streamed || !stream.vertices.inline_data ||
		stream.position + size - stream.vertices.position <= stream.size)
		return;
	for (s = 0; s < 16; s++)
	{
		struct xgpu_stream_vertex_stream *kept = &stream.vertices.streams[s];
		void *copy;

		if (!(stream.vertices.present & (1u << s)) || kept->segment >= 0 || (stream.vertices.pinned & (1u << s)))
			continue;
		copy = stream_allocate(XGPU_STREAM_DATA_ALIGNMENT, align_up(kept->bytes, XGPU_STREAM_DATA_ALIGNMENT));
		if (!copy)
		{
			/* (no memory: not sent again) */
			stream.vertices.streamed = FALSE;
			return;
		}
		memcpy(copy, STREAM_POINTER(kept->data), kept->bytes);
		kept->data = aside_pinned(copy, TRUE);
	}
	stream.vertices.inline_data = FALSE;
	stream.vertices.size = stream.vertices.fixed;
	/* (the next draw sends them again) */
	stream.vertices.batch = stream.batch - 1;
}

/* before a draw of size bytes (its record, with its data): the VERTICES
record it reads is in the same submit as it, sent again if a submit came
between (the host may release a submit's bytes before the next is
played), and no submit comes before the draw is written */
static void vertices_ensure(uint32_t size)
{
	if (!stream.vertices.streamed)
		return;
	/* (twice: either may be preceded by a skip to the ring's end, no
	larger than itself) */
	room(2 * size + 2 * XGPU_STREAM_DATA_ALIGNMENT);
	if (stream.vertices.batch == stream.batch)
		return;
	room(2 * (stream.vertices.size + size) + 2 * XGPU_STREAM_DATA_ALIGNMENT);
	{
		/* (from the copy: the next write would overwrite it) */
		struct xgpu_stream_vertex_stream last[16];

		memcpy(last, stream.vertices.streams, sizeof(last));
		stream.ring->vertices_again++;
		vertices_write(stream.vertices.layout, stream.vertices.present, last, NULL, 0, stream.vertices.pinned);
	}
}

void xgpu_backend_draw(int primitive, unsigned long count)
{
	struct xgpu_stream_draw *record_body;

	if (!stream.open)
		return;
	marks_draw();
	vertices_ensure(sizeof(*record_body));
	record_body = record(XGPU_STREAM_DRAW, sizeof(*record_body));
	record_body->primitive = (uint32_t)primitive;
	record_body->count = (uint32_t)count;
}

void xgpu_backend_draw_indices(int primitive, const WORD *indices, unsigned long count)
{
	struct xgpu_stream_draw_indices *record_body;
	uint32_t bytes = (uint32_t)count * sizeof(WORD), data_size;
	unsigned char *place;

	if (!stream.open)
		return;
	marks_draw();
	data_size = carried_one(bytes);
	vertices_ensure(sizeof(*record_body) + data_size + XGPU_STREAM_DATA_ALIGNMENT);
	record_body = record_data(XGPU_STREAM_DRAW_INDICES, sizeof(*record_body), data_size, &place);
	record_body->primitive = (uint32_t)primitive;
	record_body->count = (uint32_t)count;
	record_body->indices = carry_one(&place, indices, bytes);
}

void xgpu_backend_draw_indexed(int primitive, const WORD *indices, unsigned long count, unsigned long minimum,
	long segment, unsigned long offset, BOOL temporary)
{
	struct xgpu_stream_draw_indexed *record_body;
	uint32_t bytes = segment < 0 ? (uint32_t)count * sizeof(WORD) : 0, data_size;
	unsigned char *place;

	if (!stream.open)
		return;
	marks_draw();
	data_size = carried_one(bytes);
	vertices_ensure(sizeof(*record_body) + data_size + XGPU_STREAM_DATA_ALIGNMENT);
	record_body = record_data(XGPU_STREAM_DRAW_INDEXED, sizeof(*record_body), data_size, &place);
	record_body->primitive = (uint32_t)primitive;
	record_body->count = (uint32_t)count;
	record_body->minimum = (uint32_t)minimum;
	record_body->segment = (int32_t)segment;
	record_body->offset = (uint32_t)offset;
	record_body->temporary = temporary ? 1 : 0;
	record_body->indices = carry_one(&place, indices, bytes);
}

static void draw_immediate(int primitive, const float *vertices, BOOL vertices_packed, unsigned long count,
	unsigned long written, const float (*attributes)[4], const WORD *indices, unsigned long index_count)
{
	struct xgpu_stream_draw_immediate *record_body;
	uint32_t registers = (uint32_t)written & 0xffff;
	uint32_t vertex_bytes = (uint32_t)count * bits(registers) * 16;
	uint32_t index_bytes = (uint32_t)index_count * sizeof(WORD);
	uint32_t changed, data_size, packed_bytes;
	float *packed = NULL;
	unsigned char *place;
	unsigned long vertex;

	if (!stream.open)
		return;
	marks_draw();
	/* the written registers' values alone, vertex by vertex (immediate
	mode's vertices are few: lens flares, text, the HUD) */
	changed = attributes_changed(&stream.immediate_attributes, attributes, ~registers & 0xffff);
	packed_bytes = align_up(vertex_bytes, XGPU_STREAM_DATA_ALIGNMENT);
	data_size = carried(packed_bytes) + carried(index_bytes);
	if (packed_bytes > stream.inline_limit || index_bytes > stream.inline_limit)
		asides_reserve(2);
	if (packed_bytes > stream.inline_limit)
	{
		packed = stream_allocate(XGPU_STREAM_DATA_ALIGNMENT, packed_bytes);
		if (!packed)
			return;
	}
	record_body = record_data(XGPU_STREAM_DRAW_IMMEDIATE, sizeof(*record_body) +
		bits(changed) * sizeof(stream.immediate_attributes.values[0]), data_size, &place);
	record_body->primitive = (uint32_t)primitive;
	record_body->count = (uint32_t)count;
	record_body->written = (uint16_t)registers;
	record_body->attributes = (uint16_t)changed;
	record_body->index_count = (uint32_t)index_count;
	attributes_write((unsigned char *)(record_body + 1), &stream.immediate_attributes, changed);
	if (vertex_bytes)
	{
		float *values = packed ? packed : (float *)place;

		if (vertices_packed)
		{
			memcpy(values, vertices, vertex_bytes);
		}
		else
		{
			for (vertex = 0; vertex < count; vertex++)
			{
				int reg;

				for (reg = 0; reg < XGPU_VERTEX_ATTRIBUTE_COUNT; reg++)
				{
					if (registers & (1u << reg))
					{
						memcpy(values, vertices + (vertex * XGPU_VERTEX_ATTRIBUTE_COUNT + reg) * 4, 16);
						values += 4;
					}
				}
			}
		}
		stream_finite(packed ? packed : (float *)place, (unsigned long)count * bits(registers) * 4, "immediate vertex value",
			0);
		if (packed)
		{
			record_body->vertices = aside(packed);
		}
		else
		{
			record_body->vertices = STREAM_ADDRESS(place);
			place += packed_bytes;
		}
	}
	record_body->indices = carry_one(&place, indices, index_bytes);
}

void xgpu_backend_draw_immediate(int primitive, const float *vertices, unsigned long count, unsigned long written,
	const float (*attributes)[4], const WORD *indices, unsigned long index_count)
{
	draw_immediate(primitive, vertices, FALSE, count, written, attributes, indices, index_count);
}

/* (the same record: the vertices already packed, the decals' kept from
frame to frame: rasterizer_xbox_decals.c) */
void xgpu_backend_draw_immediate_packed(int primitive, const float *vertices, unsigned long count,
	unsigned long written, const float (*attributes)[4], const WORD *indices, unsigned long index_count)
{
	draw_immediate(primitive, vertices, TRUE, count, written, attributes, indices, index_count);
}

/* ---------- visibility tests */

void xgpu_backend_visibility_begin(void)
{
	if (stream.open)
		record(XGPU_STREAM_VISIBILITY_BEGIN, sizeof(struct xgpu_stream_record));
}

void xgpu_backend_visibility_end(unsigned long slot, float area, int views, int samples, unsigned long test)
{
	struct xgpu_stream_visibility_end *record_body;

	if (!stream.open)
		return;
	record_body = record(XGPU_STREAM_VISIBILITY_END, sizeof(*record_body));
	record_body->slot = (uint32_t)slot;
	record_body->area = area;
	record_body->views = views;
	record_body->samples = samples;
	record_body->test = (uint32_t)test;
}

void xgpu_backend_visibility_rays(unsigned long slot, unsigned long test, const float eye[3], const float corner[3],
	const float across[3], const float down[3], unsigned long width, unsigned long height)
{
	struct xgpu_stream_visibility_rays *record_body;

	if (!stream.open || slot >= XGPU_STREAM_VISIBILITY_SLOTS || !width || !height ||
		(unsigned long long)width * height > XGPU_STREAM_VISIBILITY_RAYS_MOST)
		return;
	record_body = record(XGPU_STREAM_VISIBILITY_RAYS, sizeof(*record_body));
	record_body->slot = (uint32_t)slot;
	record_body->test = (uint32_t)test;
	record_body->width = (uint32_t)width;
	record_body->height = (uint32_t)height;
	memcpy(record_body->eye, eye, sizeof(record_body->eye));
	memcpy(record_body->corner, corner, sizeof(record_body->corner));
	memcpy(record_body->across, across, sizeof(record_body->across));
	memcpy(record_body->down, down, sizeof(record_body->down));
}

void xgpu_backend_lt_effects_textured(const struct xgpu_lt_effect *effects, unsigned long count,
	const float eye[3], uint32_t texture_header)
{
	struct xgpu_stream_lt_effects *record_body;
	unsigned char *place;
	uint32_t size;

	if (!stream.open || !effects || !count)
		return;
	/* (a record of at most XGPU_STREAM_LT_EFFECTS_MOST at a time) */
	if (count > XGPU_STREAM_LT_EFFECTS_MOST)
	{
		xgpu_backend_lt_effects_textured(effects, XGPU_STREAM_LT_EFFECTS_MOST, eye, texture_header);
		xgpu_backend_lt_effects_textured(effects + XGPU_STREAM_LT_EFFECTS_MOST, count - XGPU_STREAM_LT_EFFECTS_MOST,
			eye, texture_header);
		return;
	}
	size = (uint32_t)(count * sizeof(effects[0]));
	record_body = record_data(XGPU_STREAM_LT_EFFECTS, sizeof(*record_body), carried_one(size), &place);
	record_body->count = (uint32_t)count;
	record_body->size = size;
	record_body->data = carry_one(&place, effects, size);
	memcpy(record_body->eye, eye, sizeof(record_body->eye));
	record_body->pad = texture_header;
}

void xgpu_backend_lt_effects(const struct xgpu_lt_effect *effects, unsigned long count, const float eye[3])
{
	xgpu_backend_lt_effects_textured(effects, count, eye, 0u);
}

void xgpu_backend_lt_material_names(const struct xgpu_lt_material_name *names, unsigned long count)
{
	struct xgpu_stream_lt_material_names *record_body;
	unsigned char *place;
	uint32_t size;

	if (!stream.open || (count && !names))
		return;
	/* (a record of at most XGPU_STREAM_LT_MATERIAL_NAMES_MOST at a time) */
	if (count > XGPU_STREAM_LT_MATERIAL_NAMES_MOST)
	{
		xgpu_backend_lt_material_names(names, XGPU_STREAM_LT_MATERIAL_NAMES_MOST);
		xgpu_backend_lt_material_names(names + XGPU_STREAM_LT_MATERIAL_NAMES_MOST,
			count - XGPU_STREAM_LT_MATERIAL_NAMES_MOST);
		return;
	}
	size = (uint32_t)(count * sizeof(names[0]));
	record_body = record_data(XGPU_STREAM_LT_MATERIAL_NAMES, sizeof(*record_body), size ? carried_one(size) : 0,
		&place);
	record_body->count = (uint32_t)count;
	record_body->size = size;
	record_body->data = size ? carry_one(&place, names, size) : 0;
}

UINT xgpu_backend_visibility_result(unsigned long slot, unsigned long *test)
{
	*test = 0;
	if (!stream.open || slot >= XGPU_STREAM_VISIBILITY_SLOTS)
		return 0;
	/* (the test's number first: the count is of it or of a later test) */
	*test = __atomic_load_n(&stream.visibility[XGPU_STREAM_VISIBILITY_SLOTS + slot], __ATOMIC_ACQUIRE);
	return __atomic_load_n(&stream.visibility[slot], __ATOMIC_RELAXED);
}

void xgpu_backend_visibility_frame(void)
{
	if (stream.open)
		record(XGPU_STREAM_VISIBILITY_FRAME, sizeof(struct xgpu_stream_record));
}

/* ---------- frames */

void xgpu_backend_present(xgpu_target back_buffer)
{
	if (stream.open)
		record_value(XGPU_STREAM_PRESENT, back_buffer);
}

/* (display.step_in_wait) the game's step that the host's wait for the
display may wake for (main.c's main_frame_step_lead: FALSE, none), told
before each wait; and whether the last wait woke for it */
static int (*frame_step_lead)(int *left_microseconds, unsigned int *whole_microseconds,
	unsigned int *cost_microseconds);
static int frame_step_woken;

void xgpu_backend_frame_step_hook(int (*lead)(int *left_microseconds, unsigned int *whole_microseconds,
	unsigned int *cost_microseconds))
{
	frame_step_lead = lead;
}

static void frame_step_tell(void)
{
	int left = 0;
	unsigned int whole = 0, cost = 0;

	if (!frame_step_lead || !frame_step_lead(&left, &whole, &cost))
	{
		left = 0;
		whole = 0;
		cost = 0;
	}
	host_render_stream_step(left, whole, cost);
}

int xgpu_backend_frame_woken_for_step(void)
{
	return frame_step_woken;
}

int xgpu_backend_frame_step_wait(void)
{
	frame_step_woken = 0;
	if (!stream.open)
		return 0;
	frame_step_tell();
	frame_step_woken = host_render_stream_step_wait() != 0;
	return frame_step_woken;
}

void xgpu_backend_frame_end(void)
{
	struct xgpu_stream_frame_end *record_body;
	uint64_t input = 0, clock = 0;

	if (!stream.open)
		return;
#ifndef XGPU_STREAM_TEST
	input = d3d_frame_input_time();
	clock = (uint64_t)main_frames_clock_microseconds() + 1u;
#endif
	record_body = record(XGPU_STREAM_FRAME_END, sizeof(*record_body));
	record_body->input_low = (uint32_t)input;
	record_body->input_high = (uint32_t)(input >> 32);
	record_body->clock_low = (uint32_t)clock;
	record_body->clock_high = (uint32_t)(clock >> 32);
#ifndef XGPU_STREAM_TEST
	/* (from here to the frame cap's sleep's end the game's thread waits for
	the host and the display and touches nothing of the game: a host of a
	network game reads its datagrams meanwhile on a thread of its own,
	network_receive.c) */
	network_receive_frame_wait_begin();
	if (network_latency_trace_on)
		network_latency_trace_frame_committed();
#endif
	/* (a step that falls due in the host's wait for the display run then:
	xgpu_backend_frame_woken_for_step) */
	frame_step_tell();
	commit(XGPU_STREAM_SUBMIT_FRAME);
	if (stream.aside_count)
		asides_free();
	frame_step_woken = host_render_stream_step_woken() != 0;
#ifndef XGPU_STREAM_TEST
	/* (the deleted images' pixels freed once no frame in flight reads them) */
	xgpu_images_frame_end();
	xgpu_texture_cache_begin_frame();
#endif
	/* (the game's waits for the host this frame: room, a frame retired, a
	synchronous record, the display's pacing; a report's) */
	{
		uint32_t host_waited = stream.ring->wait_nanoseconds;

		stream.waited_nanoseconds += (uint32_t)(host_waited - stream.host_waited);
		stream.host_waited = host_waited;
	}
#ifndef XGPU_STREAM_TEST
	/* (the frames paced by display.max_fps while the host shows this one:
	sdl_platform.c; with vsync on, the Metal host's display paces them
	instead, frame_pacing.h) */
	{
		uint64_t swap_start = monotonic_nanoseconds(), swapped;

		platform_video_swap();
		swapped = monotonic_nanoseconds() - swap_start;
		stream.waited_nanoseconds += swapped;
		stream.capped_nanoseconds += swapped;
	}
	network_receive_frame_wait_end();
#endif
}

/* ---------- enhanced dynamic lights */

BOOL xgpu_backend_dynamic_lights_prepare(void)
{
	if (!stream.open || !stream.capabilities.dynamic_lights_preparable)
		return FALSE;
	record(XGPU_STREAM_DYNAMIC_LIGHTS_PREPARE, sizeof(struct xgpu_stream_record));
	return TRUE;
}

#define DYNAMIC_LIGHTS_CELLS_SIZE XGPU_DYNAMIC_LIGHTS_CELLS_BYTES

/* The cells change little from frame to frame (where the lights reach
around the camera, and the clusters' masks): only the bytes from the first
16 that differ from those last sent to the last that do are sent, and none
where none differ; the first after the stream opens are all of them. (All
278 KB of them were sent each frame, copied into the ring and again by the
host.) */
#define DYNAMIC_LIGHTS_ROW 512u

typedef uint64_t __attribute__((may_alias)) lights_word;

/* whether bytes bytes (a multiple of 16) at a and b are the same: their
words' differences or'd, which the compiler makes vector instructions of
(musl's memcmp is a byte at a time) */
static BOOL lights_same(const void *a, const void *b, uint32_t bytes)
{
	const lights_word *x = a, *y = b;
	uint64_t difference = 0;
	uint32_t index;

	for (index = 0; index < bytes / 8; index++)
		difference |= x[index] ^ y[index];
	return !difference;
}

static void dynamic_lights_changed(const unsigned char *cells, uint32_t *first, uint32_t *end)
{
	const unsigned char *sent = stream.lights_cells;
	uint32_t low = 0, high = DYNAMIC_LIGHTS_CELLS_SIZE;

	/* (a row of 32 cells at a time, then the cells in the row) */
	while (low < high && lights_same(sent + low, cells + low, DYNAMIC_LIGHTS_ROW))
		low += DYNAMIC_LIGHTS_ROW;
	while (low < high && lights_same(sent + low, cells + low, 16))
		low += 16;
	while (high > low && lights_same(sent + high - DYNAMIC_LIGHTS_ROW, cells + high - DYNAMIC_LIGHTS_ROW,
		DYNAMIC_LIGHTS_ROW))
		high -= DYNAMIC_LIGHTS_ROW;
	while (high > low && lights_same(sent + high - 16, cells + high - 16, 16))
		high -= 16;
	*first = low;
	*end = high;
}

void xgpu_backend_dynamic_lights_upload(const struct xgpu_dynamic_lights_block *block, const void *cells)
{
	static const float zero[4];
	struct xgpu_stream_dynamic_lights_change *record_body;
	uint32_t count = XGPU_DYNAMIC_LIGHTS_MAXIMUM;
	uint32_t light, first = 0, end = DYNAMIC_LIGHTS_CELLS_SIZE;
	unsigned char *place;

	if (!stream.open)
		return;
	if (!stream.lights_cells)
		stream.lights_cells = malloc(DYNAMIC_LIGHTS_CELLS_SIZE);
	if (!stream.lights_cells)
		stream.lights_sent = FALSE;
	else if (stream.lights_sent)
	{
		dynamic_lights_changed(cells, &first, &end);
		if (first >= end)
			first = end = 0;
	}
	/* the lights past the last that is there are zeros */
	while (count && !memcmp(block->position[count - 1], zero, 16) && !memcmp(block->color[count - 1], zero, 16) &&
		!memcmp(block->cone[count - 1], zero, 16))
		count--;
	record_body = record_data(XGPU_STREAM_DYNAMIC_LIGHTS_CHANGE, sizeof(*record_body),
		end > first ? carried_one(end - first) : 0, &place);
	record_body->count = count;
	record_body->offset = first;
	record_body->size = end - first;
	memcpy(record_body->block.grid, block->grid, sizeof(record_body->block.grid));
	for (light = 0; light < count; light++)
	{
		memcpy(record_body->block.position[light], block->position[light], 16);
		memcpy(record_body->block.color[light], block->color[light], 16);
		memcpy(record_body->block.cone[light], block->cone[light], 16);
	}
	stream_finite(&record_body->block.grid[0][0], sizeof(record_body->block.grid) / 4, "dynamic lights' grid", 0);
	stream_finite(&record_body->block.position[0][0], count * 4, "dynamic light place", 0);
	stream_finite(&record_body->block.color[0][0], count * 4, "dynamic light colour", 0);
	stream_finite(&record_body->block.cone[0][0], count * 4, "dynamic light cone", 0);
	if (end > first)
	{
		record_body->cells = carry_one(&place, (const unsigned char *)cells + first, end - first);
		if (stream.lights_cells)
		{
			memcpy(stream.lights_cells + first, (const unsigned char *)cells + first, end - first);
			stream.lights_sent = TRUE;
		}
	}
}

void xgpu_backend_dynamic_lights_world(const void *texels, int count)
{
	struct xgpu_stream_dynamic_lights_world *record_body;
	unsigned char *place;

	if (!stream.open || count < 1 || count > XGPU_DYNAMIC_LIGHTS_WORLD_TEXELS)
		return;
	record_body = record_data(XGPU_STREAM_DYNAMIC_LIGHTS_WORLD, sizeof(*record_body),
		carried_one((uint32_t)count * 16), &place);
	record_body->count = (uint32_t)count;
	record_body->texels = carry_one(&place, texels, (uint32_t)count * 16);
}

void xgpu_backend_dynamic_lights_halos(xgpu_target color, xgpu_target depth, int layers,
	const struct xgpu_dynamic_lights_halos *halos)
{
	struct xgpu_stream_dynamic_lights_halos *record_body;
	int count = halos->count;

	if (!stream.open)
		return;
	if (count < 0)
		count = 0;
	if (count > XGPU_DYNAMIC_LIGHTS_MAXIMUM)
		count = XGPU_DYNAMIC_LIGHTS_MAXIMUM;
	record_body = record(XGPU_STREAM_DYNAMIC_LIGHTS_HALOS, sizeof(*record_body) + count * 2 * sizeof(record_body->halos[0]));
	record_body->color = color;
	record_body->depth = depth;
	record_body->layers = layers;
	record_body->count = count;
	memcpy(record_body->camera_right, halos->camera_right, sizeof(record_body->camera_right));
	memcpy(record_body->camera_up, halos->camera_up, sizeof(record_body->camera_up));
	memcpy(record_body->projection, halos->projection, sizeof(record_body->projection));
	memcpy(record_body->viewport_scale, halos->viewport_scale, sizeof(record_body->viewport_scale));
	memcpy(record_body->viewport_offset, halos->viewport_offset, sizeof(record_body->viewport_offset));
	memcpy(record_body->camera, halos->camera, sizeof(record_body->camera));
	record_body->softness = halos->softness;
	record_body->screen_offset = halos->screen_offset;
	memcpy(record_body->halos, halos->halos, count * 2 * sizeof(record_body->halos[0]));
	stream_finite(&record_body->halos[0][0], (unsigned long)count * 2 * 4, "dynamic light glow value", 0);
}

_Static_assert(sizeof(struct xgpu_rt_shadow_caster) == sizeof(struct xgpu_stream_rt_shadow_caster) &&
	XGPU_RT_SHADOWS_CASTERS == XGPU_STREAM_RT_SHADOWS_CASTERS, "a ray-traced shadow's caster (xgpu_stream.h)");

static void rt_shadows_record(uint32_t type, int most, xgpu_target color, xgpu_target depth,
	const struct xgpu_rt_shadows *shadows)
{
	struct xgpu_stream_rt_shadows *record_body;
	int count = shadows->count;

	if (!stream.open)
		return;
	if (count < 0)
		count = 0;
	if (count > most)
		count = most;
	record_body = record(type, sizeof(*record_body) + count * sizeof(record_body->casters[0]));
	record_body->color = color;
	record_body->depth = depth;
	record_body->count = count;
	memcpy(record_body->projection, shadows->projection, sizeof(record_body->projection));
	memcpy(record_body->viewport_scale, shadows->viewport_scale, sizeof(record_body->viewport_scale));
	memcpy(record_body->viewport_offset, shadows->viewport_offset, sizeof(record_body->viewport_offset));
	memcpy(record_body->camera, shadows->camera, sizeof(record_body->camera));
	record_body->screen_offset = shadows->screen_offset;
	memcpy(record_body->casters, shadows->casters, count * sizeof(record_body->casters[0]));
}

void xgpu_backend_rt_shadows(xgpu_target color, xgpu_target depth, const struct xgpu_rt_shadows *shadows)
{
	rt_shadows_record(XGPU_STREAM_RT_SHADOWS, XGPU_RT_SHADOWS_CASTERS, color, depth, shadows);
}

void xgpu_backend_contact_shadows(xgpu_target color, xgpu_target depth, const struct xgpu_rt_shadows *shadows)
{
	rt_shadows_record(XGPU_STREAM_CONTACT_SHADOWS, XGPU_CONTACT_SHADOWS_CASTERS, color, depth, shadows);
}

_Static_assert(sizeof(struct xgpu_rt_bounce_light) == sizeof(struct xgpu_stream_rt_bounce_light) &&
	XGPU_RT_BOUNCE_LIGHTS == XGPU_STREAM_RT_BOUNCE_LIGHTS, "a bounced light (xgpu_stream.h)");

void xgpu_backend_rt_bounce(const struct xgpu_rt_bounce *bounce)
{
	struct xgpu_stream_rt_bounce *record_body;
	int count = bounce->count < 0 ? 0 : bounce->count > XGPU_RT_BOUNCE_LIGHTS ? XGPU_RT_BOUNCE_LIGHTS : bounce->count;

	if (!stream.open)
		return;
	record_body = record(XGPU_STREAM_RT_BOUNCE, sizeof(*record_body));
	record_body->count = count;
	record_body->window = bounce->window;
	record_body->seconds = bounce->seconds;
	memset(record_body->lights, 0, sizeof(record_body->lights));
	memcpy(record_body->lights, bounce->lights, (size_t)count * sizeof(record_body->lights[0]));
	stream_finite(&record_body->lights[0].position[0], (unsigned long)count * 12, "bounced light value", 0);
}

void xgpu_backend_lt_lights(const void *lights, int count, int window, unsigned int frame)
{
	struct xgpu_stream_lt_lights *record_body;
	unsigned char *place;
	uint32_t bytes;

	if (!stream.open || count < 0 || count > XGPU_STREAM_LT_LIGHTS_MAXIMUM)
		return;
	bytes = (uint32_t)count * (uint32_t)sizeof(struct xgpu_stream_lt_light);
	record_body = record_data(XGPU_STREAM_LT_LIGHTS, sizeof(*record_body), bytes ? carried_one(bytes) : 0, &place);
	record_body->count = (uint32_t)count;
	record_body->window = window;
	record_body->frame = frame;
	/* (its floats made finite by the game: lt_lights.c) */
	record_body->lights = bytes ? carry_one(&place, lights, bytes) : 0;
}

void xgpu_backend_lt_level_started(BOOL started)
{
	struct xgpu_stream_value *record_body;

	if (!stream.open)
		return;
	record_body = record(XGPU_STREAM_LT_LEVEL_STARTED, sizeof(*record_body));
	record_body->value = started ? 1u : 0u;
}

void xgpu_backend_fog(const float values[5][4], float lit)
{
	struct xgpu_stream_fog *record_body;

	if (!stream.open)
		return;
	record_body = record(XGPU_STREAM_FOG, sizeof(*record_body));
	memset(record_body->pad, 0, sizeof(record_body->pad));
	record_body->classic = lit < 0.0f ? 1.0f : lit > 1.0f ? 0.0f : 1.0f - lit;
	memcpy(record_body->plane, values[0], sizeof(record_body->plane));
	memcpy(record_body->atmospheric, values[1], sizeof(record_body->atmospheric));
	memcpy(record_body->planar, values[2], sizeof(record_body->planar));
	memcpy(record_body->colours, values[3], sizeof(record_body->colours));
	stream_finite(record_body->plane, 20, "fog value", 0);
}

void xgpu_backend_lt_inputs(const void *inputs, unsigned int bytes, int window, unsigned int frame)
{
	struct xgpu_stream_lt_inputs *record_body;
	unsigned char *place;

	if (!stream.open || !bytes || bytes > XGPU_STREAM_LT_INPUTS_MOST)
		return;
	record_body = record_data(XGPU_STREAM_LT_INPUTS, sizeof(*record_body), carried_one(bytes), &place);
	record_body->bytes = bytes;
	record_body->window = window;
	record_body->frame = frame;
	record_body->inputs = carry_one(&place, inputs, bytes);
}

/* ---------- the VR mode */

BOOL xgpu_backend_vr_supported(void)
{
	struct xgpu_stream_reply_record *record_body;

	if (!stream.open)
		return FALSE;
	record_body = record(XGPU_STREAM_VR_SUPPORTED, sizeof(*record_body));
	record_body->reply = STREAM_ADDRESS(&stream.replies->value);
	stream.replies->value = 0;
	synchronous();
	return stream.replies->value != 0;
}

void xgpu_backend_prepare(void)
{
	if (!stream.open)
		return;
	record(XGPU_STREAM_PREPARE, sizeof(struct xgpu_stream_record));
	stream.preparing = TRUE;
	stream.vertices.sent_mirrored = FALSE;
}

unsigned long xgpu_backend_frame_extra_pending(void)
{
	return frame_extra_frames;
}

void xgpu_backend_frame_extra(unsigned long microseconds)
{
	frame_extra_microseconds = (uint32_t)microseconds;
	frame_extra_frames = microseconds ? XGPU_FRAME_EXTRA_FRAMES : 0;
}

void xgpu_backend_loading_art(const unsigned char *rgba, const unsigned char *source)
{
	struct xgpu_stream_value *body;
	uint32_t bytes = rgba ? XGPU_STREAM_LOADING_ART_BYTES + (source ? XGPU_STREAM_LOADING_ART_SOURCE_BYTES : 0) : 0;

	if (!stream.open)
		return;
	body = record(XGPU_STREAM_LOADING_ART, sizeof(*body) + bytes);
	body->value = bytes;
	if (bytes)
		memcpy(body + 1, rgba, XGPU_STREAM_LOADING_ART_BYTES);
	if (bytes > XGPU_STREAM_LOADING_ART_BYTES)
		memcpy((unsigned char *)(body + 1) + XGPU_STREAM_LOADING_ART_BYTES, source, XGPU_STREAM_LOADING_ART_SOURCE_BYTES);
	synchronous();
}

void xgpu_backend_loading_scene(const void *data, unsigned long bytes)
{
	struct xgpu_stream_value *body;

	if (!stream.open || bytes > XGPU_STREAM_RECORD_MAXIMUM - sizeof(*body) - 64)
		return;
	body = record(XGPU_STREAM_LOADING_SCENE, sizeof(*body) + (uint32_t)bytes);
	body->value = (uint32_t)bytes;
	if (bytes)
		memcpy(body + 1, data, bytes);
}

void xgpu_backend_dev_command(const char *text)
{
	struct xgpu_stream_value *body;
	size_t bytes = text ? strlen(text) : 0;

	if (!stream.open || !bytes || bytes > XGPU_STREAM_DEV_COMMAND_MOST)
		return;
	body = record(XGPU_STREAM_DEV_COMMAND, sizeof(*body) + (uint32_t)bytes);
	body->value = (uint32_t)bytes;
	memcpy(body + 1, text, bytes);
}

void xgpu_backend_loading_progress(float progress)
{
	uint32_t bits;

	if (!stream.open)
		return;
	memcpy(&bits, &progress, sizeof(bits));
	record_value(XGPU_STREAM_LOADING_PROGRESS, bits);
}

void xgpu_backend_loading_mode(int follow_progress)
{
	if (!stream.open)
		return;
	record_value(XGPU_STREAM_LOADING_MODE, follow_progress ? 1u : 0u);
}

void xgpu_backend_loading_caption(const unsigned char *coverage, unsigned long width, unsigned long height)
{
	struct xgpu_stream_value *body;
	uint32_t size[2], bytes;

	if (!stream.open)
		return;
	if (!coverage || !width || !height || width > 8192 || height > 512)
		width = height = 0;
	bytes = width ? (uint32_t)(sizeof(size) + width * height) : 0;
	if (bytes > XGPU_STREAM_RECORD_MAXIMUM - sizeof(*body) - 64)
		return;
	body = record(XGPU_STREAM_LOADING_CAPTION, sizeof(*body) + bytes);
	body->value = bytes;
	if (bytes)
	{
		size[0] = (uint32_t)width;
		size[1] = (uint32_t)height;
		memcpy(body + 1, size, sizeof(size));
		memcpy((unsigned char *)(body + 1) + sizeof(size), coverage, width * height);
	}
}

void xgpu_backend_loading_glyph(unsigned int piece, const unsigned char *coverage, unsigned long width,
	unsigned long height)
{
	struct xgpu_stream_value *body;
	uint32_t head[3], bytes;

	if (!stream.open || piece >= XGPU_STREAM_GLYPHS || !coverage || !width || !height || width > 8192 ||
		height > 256)
	{
		return;
	}
	bytes = (uint32_t)(sizeof(head) + width * height);
	if (bytes > XGPU_STREAM_RECORD_MAXIMUM - sizeof(*body) - 64)
		return;
	body = record(XGPU_STREAM_LOADING_GLYPH, sizeof(*body) + bytes);
	body->value = bytes;
	head[0] = piece;
	head[1] = (uint32_t)width;
	head[2] = (uint32_t)height;
	memcpy(body + 1, head, sizeof(head));
	memcpy((unsigned char *)(body + 1) + sizeof(head), coverage, width * height);
}

void xgpu_backend_loading(int active)
{
	if (!stream.open)
		return;
	record_value(XGPU_STREAM_LOADING, (uint32_t)active);
	/* Readiness travels with the first real picture. Publishing it alone
	would stop loading presentation while the game builds that picture. */
	if (active != 2)
		synchronous();
}

int xgpu_backend_lt2_bake_hold(int screen, float *progress, unsigned long *seconds_left)
{
	struct xgpu_stream_reply_record *record_body;
	uint32_t hold;

	*progress = 0.0f;
	*seconds_left = 0;
	if (!stream.open)
		return 0;
	record_body = record(screen ? XGPU_STREAM_BAKE_HOLD : XGPU_STREAM_BAKE_ASK, sizeof(*record_body));
	record_body->reply = STREAM_ADDRESS(&stream.replies->value);
	stream.replies->value = 0;
	synchronous();
	hold = stream.replies->value;
	if (!(hold & XGPU_STREAM_BAKE_HOLD_HELD))
		return 0;
	*progress = (float)(hold & 0x3ffu) / 1000.0f;
	*seconds_left = (unsigned long)((hold >> XGPU_STREAM_BAKE_HOLD_SECONDS_SHIFT) & 0xffffu);
	return XGPU_BAKE_WAIT | (hold & XGPU_STREAM_BAKE_HOLD_WHOLE ? XGPU_BAKE_WHOLE : 0) |
		(hold & XGPU_STREAM_BAKE_HOLD_FRESH ? XGPU_BAKE_FRESH : 0);
}

int xgpu_backend_loading_owned(void)
{
	struct xgpu_stream_reply_record *record_body;

	if (!stream.open)
		return 0;
	record_body = record(XGPU_STREAM_LOADING_OWNED, sizeof(*record_body));
	record_body->reply = STREAM_ADDRESS(&stream.replies->value);
	stream.replies->value = 0;
	synchronous();
	return stream.replies->value != 0;
}

double xgpu_backend_prepared(void)
{
	struct xgpu_stream_reply_record *record_body;

	if (!stream.open)
		return 0.0;
	stream.preparing = FALSE;
	stream.vertices.sent_mirrored = FALSE;
	record_body = record(XGPU_STREAM_PREPARED, sizeof(*record_body));
	record_body->reply = STREAM_ADDRESS(&stream.replies->value);
	stream.replies->value = 0;
	synchronous();
	return stream.replies->value / 1000.0;
}

void xgpu_backend_vr_initialize(struct xgpu_vr_info *info)
{
	struct xgpu_stream_reply_record *record_body;
	struct xgpu_stream_vr_info *wire = &stream.replies->vr_info;

	if (!stream.open)
		return;
	wire->eye_width = info->eye_width;
	wire->eye_height = info->eye_height;
	wire->hud_width = info->hud_width;
	wire->hud_height = info->hud_height;
	wire->scope_size = info->scope_size;
	wire->statistics = (info->statistics ? XGPU_STREAM_VR_STATISTICS : 0) |
		(info->gpu_time ? XGPU_STREAM_VR_GPU_TIME : 0);
	wire->foveated = info->foveated;
	wire->fovea_width = info->fovea_width;
	wire->fovea_height = info->fovea_height;
	wire->sample_counting = xgpu_backend_capabilities.sample_counting;
#ifdef HALO_VR
	wire->foveation_inset = halo_vr_foveation_inset();
	snprintf(wire->foveation_name, sizeof(wire->foveation_name), "%s", halo_vr_foveation_name());
#else
	wire->foveation_inset = 0.0f;
	wire->foveation_name[0] = 0;
#endif
	record_body = record(XGPU_STREAM_VR_INITIALIZE, sizeof(*record_body));
	record_body->reply = STREAM_ADDRESS(wire);
	synchronous();
	info->foveated = wire->foveated;
	info->fovea_width = wire->fovea_width;
	info->fovea_height = wire->fovea_height;
	xgpu_backend_capabilities.sample_counting = wire->sample_counting != 0;
}

void xgpu_backend_vr_eyes(xgpu_target eye_target, unsigned int image)
{
	struct xgpu_stream_vr_eyes *record_body;

	if (!stream.open)
		return;
	record_body = record(XGPU_STREAM_VR_EYES, sizeof(*record_body));
	record_body->eye_target = eye_target;
	record_body->image = image;
	record_body->foveation = 0;
	record_body->latched = 0;
#ifdef HALO_VR
	/* (where the backend asks, foveated: host_vulkan_vr.c's fovea_place) */
	if (xgpu_foveated)
		record_body->foveation = halo_vr_foveation(record_body->centres);
	{
		struct vr_host_latch latch;

		if (halo_vr_latch(&latch))
		{
			record_body->latched = 1;
			memcpy(record_body->latch, &latch, sizeof(latch));
		}
	}
#endif
}

void xgpu_backend_vr_pass(int pass)
{
	if (stream.open)
		record_value(XGPU_STREAM_VR_PASS, (uint32_t)pass);
}

void xgpu_backend_vr_groups_reset(void)
{
	if (stream.open)
		record(XGPU_STREAM_VR_GROUPS_RESET, sizeof(struct xgpu_stream_record));
}

void xgpu_backend_vr_timing(int mark)
{
	if (stream.open)
		record_value(XGPU_STREAM_VR_TIMING, (uint32_t)mark);
}

/* (VR_SUBMIT's: the rest is the caller's) */
static struct xgpu_stream_vr_frame_record *vr_frame_record(uint32_t type, const struct xgpu_vr_frame *frame,
	BOOL screenshot)
{
	struct xgpu_stream_vr_frame_record *record_body;

	if (!stream.open)
		return NULL;
	record_body = record(type, type == XGPU_STREAM_VR_SUBMIT ? sizeof(struct xgpu_stream_vr_submit) : sizeof(*record_body));
	record_body->frame.eyes_drawn = frame->eyes_drawn;
	record_body->frame.hud_drawn = frame->hud_drawn;
	record_body->frame.scope_drawn = frame->scope_drawn;
	record_body->frame.hud_panels = frame->hud_panels;
	record_body->frame.eye_target = frame->eye_target;
	record_body->frame.eye_depth = frame->eye_depth;
	record_body->frame.scope = frame->scope;
	record_body->frame.hud = frame->hud;
	record_body->frame.eye_depth_layers = frame->eye_depth_layers;
	record_body->screenshot = screenshot ? 1 : 0;
	return record_body;
}

#ifdef HALO_VR
_Static_assert(sizeof(struct vr_host_layers) == XGPU_STREAM_VR_LAYERS_WORDS * 4, "VR layers");
_Static_assert(sizeof(struct vr_host_pose) == XGPU_STREAM_VR_POSE_WORDS * 4, "VR pose");
_Static_assert(sizeof(struct halo_vr_scope_window) == XGPU_STREAM_VR_SCOPE_WINDOW_WORDS * 4, "VR scope window");
_Static_assert(sizeof(struct halo_vr_cockpit_window) == XGPU_STREAM_VR_COCKPIT_WINDOW_WORDS * 4, "VR cockpit window");
_Static_assert(sizeof(struct halo_vr_cockpit_display) == XGPU_STREAM_VR_COCKPIT_DISPLAY_WORDS * 4,
	"VR cockpit display");
_Static_assert(sizeof(struct vr_visor_hud_image) == XGPU_STREAM_VR_HUD_IMAGE_WORDS * 4, "VR HUD image");
_Static_assert(sizeof(struct vr_visor_panel) == XGPU_STREAM_VR_PANEL_WORDS * 4, "VR panel");
_Static_assert(offsetof(struct vr_visor_image, noise_texture) == XGPU_STREAM_VR_VISOR_IMAGE_WORDS * 4, "VR visor image");
_Static_assert(sizeof(struct vr_visor_rim) == XGPU_STREAM_VR_RIM_WORDS * 4, "VR rim");

/* what the composition will ask of vr.c and vr_visor.c, as they answer now
(xgpu_stream.h's VR_STATE) */
static void vr_state_record(void)
{
	struct xgpu_stream_vr_state *record_body = record(XGPU_STREAM_VR_STATE, sizeof(*record_body));
	struct halo_vr_scope_window window;
	struct halo_vr_cockpit_window cockpit;
	struct halo_vr_cockpit_display display;
	struct vr_visor_hud_image hud;
	struct vr_visor_panel panels[VR_PANEL_COUNT];
	struct vr_visor_image visor;
	struct vr_visor_rim rim;
	int loaded = 0, carried = 0;

	memset((unsigned char *)record_body + sizeof(record_body->header), 0, sizeof(*record_body) - sizeof(record_body->header));
	record_body->scope_zoom = halo_vr_scope_zoom(&record_body->scope_zoom_height);
	if (halo_vr_scope_smartlink(record_body->scope_reticle))
		record_body->answered |= XGPU_STREAM_VR_STATE_SMARTLINK;
	if (halo_vr_scope_window(&window))
	{
		record_body->answered |= XGPU_STREAM_VR_STATE_SCOPE_WINDOW;
		memcpy(record_body->scope_window, &window, sizeof(window));
	}
	halo_vr_scope_readout(&record_body->scope_range, &loaded, &carried);
	record_body->scope_rounds_loaded = loaded;
	record_body->scope_rounds_carried = carried;
	halo_vr_scope_animation(&record_body->scope_animation[0], &record_body->scope_animation[1],
		&record_body->scope_animation[2]);
	halo_vr_scope_shape(&record_body->scope_shape[0], &record_body->scope_shape[1], &record_body->scope_shape[2]);
	record_body->scope_gun = halo_vr_scope_gun();
	if (halo_vr_cockpit_window(&cockpit, &display))
	{
		record_body->answered |= XGPU_STREAM_VR_STATE_COCKPIT;
		memcpy(record_body->cockpit_window, &cockpit, sizeof(cockpit));
		memcpy(record_body->cockpit_display, &display, sizeof(display));
	}
	record_body->vignette = halo_vr_vignette(record_body->vignette_fov);
	vr_visor_hud_image(&hud);
	memcpy(record_body->hud_image, &hud, sizeof(hud));
	if (vr_visor_panels(panels))
	{
		record_body->answered |= XGPU_STREAM_VR_STATE_PANELS;
		memcpy(record_body->panels, panels, sizeof(panels));
	}
	vr_visor_image(&visor);
	memcpy(record_body->visor_image, &visor, sizeof(record_body->visor_image));
	record_body->visor_noise[0] = STREAM_ADDRESS(visor.noise_texture[0]);
	record_body->visor_noise[1] = STREAM_ADDRESS(visor.noise_texture[1]);
	record_body->visor_time = visor.time;
	if (vr_visor_rim(&rim))
	{
		record_body->answered |= XGPU_STREAM_VR_STATE_RIM;
		memcpy(record_body->rim, &rim, sizeof(rim));
	}
	if (halo_vr_depth_wanted())
		record_body->answered |= XGPU_STREAM_VR_STATE_DEPTH;
	if (halo_vr_frame_waited())
		record_body->answered |= XGPU_STREAM_VR_STATE_FRAME;
}
#endif

void xgpu_backend_vr_compose(const struct xgpu_vr_frame *frame)
{
#ifdef HALO_VR
	if (stream.open)
		vr_state_record();
#endif
	vr_frame_record(XGPU_STREAM_VR_COMPOSE, frame, FALSE);
}

void xgpu_backend_vr_submit(const struct xgpu_vr_frame *frame, BOOL screenshot)
{
	struct xgpu_stream_vr_submit *submit;
#ifdef HALO_VR
	struct vr_host_layers layers;
	struct vr_host_pose head;
#endif

	if (!stream.open)
		return;
	/* (the layers made as the guest's backend has them made as it submits,
	every image taken as acquired: the host leaves out those it has not) */
#ifdef HALO_VR
	halo_vr_present(frame->eyes_drawn, frame->hud_drawn, frame->scope_drawn);
#endif
	submit = (struct xgpu_stream_vr_submit *)vr_frame_record(XGPU_STREAM_VR_SUBMIT, frame, screenshot);
	submit->waited = 0;
#ifdef XGPU_STREAM_TEST
	submit->shot = 0;
#else
	submit->shot = (uint32_t)xgpu_screenshot_number();
#endif
	memset(submit->layers, 0, sizeof(submit->layers));
	memset(submit->head, 0, sizeof(submit->head));
#ifdef HALO_VR
	if (halo_vr_submitted(&layers, &head))
	{
		submit->waited = 1;
		memcpy(submit->layers, &layers, sizeof(layers));
		memcpy(submit->head, &head, sizeof(head));
	}
#endif
}

#ifdef HALO_VR
/* (vr.h: what vr.c sets in the backend as it draws, in its place among the
records) */
static void vr_values_record(uint32_t type, const float *values, uint32_t count)
{
	struct xgpu_stream_vr_values *record_body;

	if (!stream.open)
		return;
	record_body = record(type, (uint32_t)(sizeof(*record_body) + count * sizeof(float)));
	memcpy(record_body->values, values, count * sizeof(float));
}

_Static_assert(sizeof(struct vr_host_latch) == XGPU_STREAM_VR_LATCH_WORDS * 4, "VR latch");

/* the late latch's for the next eye transforms and screen corrections
(halo_vr_eye_latch, halo_vr_screen_point) */
static struct
{
	int latch;
	float clip_from_eye[2][16];
	float point[4];
	float viewport[2];
} vr_latch;

void halo_vr_eye_latch(int latch, const float clip_from_eye[2][16])
{
	vr_latch.latch = latch;
	memcpy(vr_latch.clip_from_eye, clip_from_eye, sizeof(vr_latch.clip_from_eye));
}

void halo_vr_screen_point(const float clip[4], float width, float height)
{
	memcpy(vr_latch.point, clip, sizeof(vr_latch.point));
	vr_latch.viewport[0] = width;
	vr_latch.viewport[1] = height;
}

void halo_vr_set_eye_transforms(const float transforms[2][16])
{
	struct xgpu_stream_vr_eye_transforms *record_body;

	if (!stream.open)
		return;
	record_body = record(XGPU_STREAM_VR_EYE_TRANSFORMS, sizeof(*record_body));
	record_body->latch = vr_latch.latch;
	memcpy(record_body->transforms, transforms, sizeof(record_body->transforms));
	memcpy(record_body->clip_from_eye, vr_latch.clip_from_eye, sizeof(record_body->clip_from_eye));
	vr_latch.latch = XGPU_STREAM_VR_LATCH_NONE;
}

void halo_vr_set_screen_corrections(const float corrections[2][4])
{
	struct xgpu_stream_vr_screen_corrections *record_body;

	if (!stream.open)
		return;
	record_body = record(XGPU_STREAM_VR_SCREEN_CORRECTIONS, sizeof(*record_body));
	memcpy(record_body->corrections, corrections, sizeof(record_body->corrections));
	memcpy(record_body->point, vr_latch.point, sizeof(record_body->point));
	memcpy(record_body->viewport, vr_latch.viewport, sizeof(record_body->viewport));
	memset(vr_latch.point, 0, sizeof(vr_latch.point));
}

void halo_vr_sky(int sky)
{
	halo_gpu_preparation_sky(sky);
	if (stream.open)
		record_value(XGPU_STREAM_VR_SKY, (uint32_t)sky);
}

void halo_vr_eye_feed(float squash, float shrink, float bright, float noise, float red, float look, float interference)
{
	const float feed[7] = { squash, shrink, bright, noise, red, look, interference };

	vr_values_record(XGPU_STREAM_VR_EYE_FEED, feed, 7);
}

void halo_vr_eye_tint(float red, float green, float blue)
{
	const float tint[3] = { red, green, blue };

	vr_values_record(XGPU_STREAM_VR_EYE_TINT, tint, 3);
}
#endif

