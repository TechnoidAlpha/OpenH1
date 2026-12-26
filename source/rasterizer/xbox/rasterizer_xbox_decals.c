/*
RASTERIZER_XBOX_DECALS.C

symbols in this file:
0014A5F0 01b0:
	_D3DDevice_SetRenderState (0000)
0014A7A0 0050:
	_D3DDevice_SetTextureStageState (0000)
0014A7F0 0120:
	_rasterizer_decal_vertices_purge_proc (0000)
0014A910 0090:
	_rasterizer_decal_vertices_locked_proc (0000)
0014A9A0 0040:
	__rasterizer_decals_update_function_pointers (0000)
0014A9E0 0220:
	_IDirect3DDevice8_SetRenderState@12 (0000)
0014AC00 0010:
	__rasterizer_decals_initialize_for_new_map (0000)
0014AC10 0040:
	__rasterizer_decals_dispose_from_old_map (0000)
0014AC50 0040:
	__rasterizer_decals_flush (0000)
0014AC90 0010:
	_rasterizer_decal_vertices_begin_update (0000)
0014ACA0 0010:
	_rasterizer_decal_vertices_end_update (0000)
0014ACB0 0070:
	__rasterizer_decal_vertices_new (0000)
0014AD20 0060:
	_IDirect3DDevice8_SetTextureStageState@16 (0000)
0014AD80 0030:
	_IDirect3DDevice8_DrawPrimitive@16 (0000)
0014ADB0 0070:
	__rasterizer_decal_vertices_delete (0000)
0014AE20 0010:
	_IDirect3DDevice8_SetStreamSource@16 (0000)
0014AE30 0070:
	__rasterizer_decals_end (0000)
0014AEA0 0020:
	_IDirect3DDevice8_SetVertexData4ub@24 (0000)
0014AEC0 0010:
	_D3DVertexBuffer_Unlock@4 (0000)
0014AED0 0010:
	_IDirect3DVertexBuffer8_Release@4 (0000)
0014AEE0 0010:
	_IDirect3DVertexBuffer8_Register@8 (0000)
0014AEF0 0020:
	_IDirect3DVertexBuffer8_Lock@20 (0000)
0014AF10 0010:
	_IDirect3DVertexBuffer8_Unlock@4 (0000)
0014AF20 0110:
	__rasterizer_decals_initialize (0000)
0014B030 00b0:
	__rasterizer_decals_dispose (0000)
0014B0E0 00d0:
	__rasterizer_decal_vertices_lock (0000)
0014B1B0 0010:
	__rasterizer_decal_vertices_unlock (0000)
0014B1C0 02d0:
	__rasterizer_decals_begin (0000)
0014B490 0350:
	__rasterizer_decals_draw (0000)
0028DD18 0058:
	_D3DPRIMITIVETOVERTEXCOUNT (0000)
0028DD70 0012:
	??_C@_0BC@JENGFNKJ@decal_index?$CB?$DNNONE?$AA@ (0000)
0028DD88 005d:
	??_C@_0FN@KMDPMKOA@?$CD?$CD?$CD?5ERROR?5decals?3?5deleting?5perma@ (0000)
0028DDE8 005a:
	??_C@_0FK@BJHCLOEJ@?$CD?$CD?$CD?5ERROR?5decals?3?5deleting?5locke@ (0000)
0028DE44 000f:
	??_C@_0P@MKLHCCBN@decal_index?$CB?$DN0?$AA@ (0000)
0028DE54 000c:
	??_C@_0M@LJKLFPHM@decal_index?$AA@ (0000)
0028DE60 0029:
	??_C@_0CJ@FLPDNPAK@lruv_has_locked_proc?$CIlocal_verte@ (0000)
0028DE8C 0038:
	??_C@_0DI@DFPBIFJA@c?3?2halo?2SOURCE?2rasterizer?2xbox?2r@ (0000)
0028DEC4 0013:
	??_C@_0BD@GMDLIMJM@local_vertex_cache?$AA@ (0000)
0028DED8 002a:
	??_C@_0CK@DKKOCKIP@cache_size?$CFsizeof?$CIstruct?5decal_v@ (0000)
0028DF04 0027:
	??_C@_0CH@FLDEKCGM@cache_size?$DOsizeof?$CIstruct?5decal_v@ (0000)
0028DF2C 0012:
	??_C@_0BC@NONEJICN@cache_index?$CB?$DNNONE?$AA@ (0000)
0028DF40 0013:
	??_C@_0BD@NBMEPDOH@decal?5vertex?5cache?$AA@ (0000)
0028DF54 001e:
	??_C@_0BO@OHOOIFNI@local_d3d_vertex_buffer?9?$DOData?$AA@ (0000)
0028DF74 000f:
	??_C@_0P@PKAEFIHO@decal?5vertices?$AA@ (0000)
0028DF84 0018:
	??_C@_0BI@PCGDDGMG@local_d3d_vertex_buffer?$AA@ (0000)
0028DF9C 0032:
	??_C@_0DC@BMDAFKAI@vertex_data_offset?$CFsizeof?$CIstruct@ (0000)
0028DFD0 0022:
	??_C@_0CC@GHCFEIDO@intensity?$DM?$DNPIXEL32_COMPONENT_MAS@ (0000)
0028DFF4 0031:
	??_C@_0DB@GLODBMEM@?$CD?$CD?$CD?5ERROR?5unsupported?5framebuffe@ (0000)
0030CEF4 0004:
	_last_decal_index_queried_by_lruv_cache (0000)
0045E8E8 0002:
	_local_layer (0000)
0045E8EC 0004:
	_rasterizer_decal_cached_bitmap_group_index (0000)
0045E8F0 0002:
	_rasterizer_decal_cached_bitmap_index (0000)
0045E8F4 0002:
	_local_framebuffer_blend_function (0000)
0045E8F8 0004:
	_local_d3d_vertex_buffer (0000)
0045E8FC 0004:
	_local_vertex_cache (0000)
0045E900 0001:
	_locked_decal_reported (0000)
0045E901 0001:
	_permanent_decal_reported (0000)
0045E902 0001:
	_local_filthy_decal_fog_hack_enabled (0000)
*/

/* ---------- headers */

#include "cseries/cseries.h"
#include "cseries/errors.h"
#include "effects/decal_definitions.h"
#include "effects/decals.h"
#include "math/integer_math.h"
#include "memory/data.h"
#include "memory/lruv_cache.h"
#include "rasterizer/rasterizer.h"
#include "rasterizer/rasterizer_console_vars.h"
/* The XDK's stock D3DINLINE (static __forceinline) definitions supply both the
 * inline expansions used below and the out-of-line wrapper bodies January
 * retains in this object. Do not redefine D3DINLINE, take a wrapper's address
 * or hand-write a wrapper body: any of those changes the emitted ABI. */
#include <xtl.h>
#include "rasterizer/xbox/rasterizer_xbox.h"
#include "rasterizer/xbox/rasterizer_xbox_pixel_shader.h"
#include "saved games/game_state.h"
#include "structures/structures.h" /* port: (decal_orders) */
#include "cache/cache_files.h" /* port: (rasterizer_decals_port_enumerate) */

/* ---------- constants */

enum
{
	NUMBER_OF_DECAL_LAYERS = 5
};

enum
{
	_decal_layer_primary = 0,
	_decal_layer_secondary,
	_decal_layer_light,
	_decal_layer_alpha_tested,
	_decal_layer_water
};

enum
{
	_decal_locked_bit,
	_decal_permanent_bit
};

enum
{
	_shader_framebuffer_blend_function_alpha_blend = 0,
	_shader_framebuffer_blend_function_multiply,
	_shader_framebuffer_blend_function_double_multiply,
	_shader_framebuffer_blend_function_add,
	_shader_framebuffer_blend_function_reverse_subtract,
	_shader_framebuffer_blend_function_min,
	_shader_framebuffer_blend_function_max,
	_shader_framebuffer_blend_function_alpha_multiply_add,
	NUMBER_OF_SHADER_FRAMEBUFFER_BLEND_FUNCTIONS
};

enum
{
	_rasterizer_drawing_mode_normal = 0
};

enum
{
	_rasterizer_statistics_mode_geometry = 2
};

enum
{
	PIXEL32_COMPONENT_MASK = 0xff
};

enum
{
	RASTERIZER_STENCIL_MODE_REJECT = 2,
	RASTERIZER_STENCIL_MODE_WRITE_ALPHA_TESTED_DECAL = 4
};

enum
{
#ifdef HALO_PORT_MAXIMUM_DECALS_PER_MAP
	/* port: raised from the Xbox's 2048 and 2560 (halo_port_capacity.h) */
	MAXIMUM_DECALS_PER_MAP = HALO_PORT_MAXIMUM_DECALS_PER_MAP,
#else
	MAXIMUM_DECALS_PER_MAP = 2048,
#endif
	DECAL_VERTEX_CACHE_PAGE_SIZE_BITS = 6,
#ifdef HALO_PORT_DECAL_VERTEX_CACHE_PAGE_COUNT
	DECAL_VERTEX_CACHE_PAGE_COUNT = HALO_PORT_DECAL_VERTEX_CACHE_PAGE_COUNT,
#else
	DECAL_VERTEX_CACHE_PAGE_COUNT = 2560,
#endif
	DECAL_VERTEX_CACHE_SIZE = DECAL_VERTEX_CACHE_PAGE_COUNT << DECAL_VERTEX_CACHE_PAGE_SIZE_BITS
};

/* ---------- macros */

#define DECAL_GET(index) ((struct decal_datum *)datum_get(global_decal_data, (index)))

/* ---------- structures */

struct decal_vertex
{
	real_point3d position;
	unsigned long texcoord;
};

struct decal_datum
{
	short identifier;
	unsigned short flags;
	short cluster_index;
	short layer;
	real_point3d position;
	long creation_time;
	byte sequence_index;
	byte unused_was_frames_remaining;
	byte sprite_index;
	byte bitmap_index;
	real lifetime;
	real decay_time;
	pixel32 color;
	byte intensity;
	byte unused;
	short quad_count;
	long definition_index;
	long previous_decal_index;
	long next_decal_index;
};

typedef char verify_decal_datum_size[
	sizeof(struct decal_datum) == 0x38 ? 1 : -1];

/* Only the fields the rasterizer touches are recovered; the complete decal
   tag definition is not yet authenticated. */
struct decal_shader_definition
{
	byte reserved0000[4];
	short framebuffer_blend_function;
	byte reserved0006[0x16];
	struct tag_reference map;
};

struct decal_definition
{
	byte reserved0000[0xbc];
	struct decal_shader_definition shader;
};

typedef char verify_decal_definition_framebuffer_blend_function_offset[
	offsetof(
		struct decal_definition,
		shader.framebuffer_blend_function) == 0xc0 ? 1 : -1];
typedef char verify_decal_definition_map_index_offset[
	offsetof(
		struct decal_definition,
		shader.map.index) == 0xe4 ? 1 : -1];

/* ---------- prototypes */

static void rasterizer_decal_vertices_purge_proc(
	long decal_index);
static boolean rasterizer_decal_vertices_locked_proc(
	long decal_index);

/* ---------- globals */

extern struct data_array *global_decal_data;
extern D3DDevice *global_d3d_device;
static short local_layer = 0;
static long rasterizer_decal_cached_bitmap_group_index = 0;
static short rasterizer_decal_cached_bitmap_index = 0;
static short local_framebuffer_blend_function = 0;
static D3DVertexBuffer *local_d3d_vertex_buffer = NULL;
static struct lruv_cache *local_vertex_cache = NULL;
static boolean locked_decal_reported = FALSE;
static boolean permanent_decal_reported = FALSE;
static boolean local_filthy_decal_fog_hack_enabled = FALSE;
extern struct pixel_shader_definition pixel_shader;

static long last_decal_index_queried_by_lruv_cache = NONE;

/* port: the decals drawn one after another with the same blend function and
bitmap are one draw, a list of their quads with each decal's color in its
vertices, instead of a draw each. A long fight leaves hundreds of decals in
view, and a draw is work for the command stream and the driver; on the
Xbox each was a few words of push buffer. The
vertices are the decal's own (position, then its texture coordinates as the
declaration's normalized shorts), given as immediate data, packed as the
draw's record has them (d3d8_draw_immediate_packed): each vertex its
position, its texture coordinates and its decal's color, four floats each
(registers 0, 4 and 9, as SetVertexData4f, SetVertexData2f and
SetVertexData4ub gave them), from what is kept of the decal
(decal_draw_kept). */
#define DECAL_BATCH_MAXIMUM_DECALS 256
#define DECAL_BATCH_MAXIMUM_VERTICES 16384
#define DECAL_BATCH_REGISTERS ((1UL << 0) | (1UL << 4) | (1UL << 9))
#define DECAL_BATCH_VERTEX_FLOATS 12
#define DECAL_VERTEX_SLOTS (DECAL_VERTEX_CACHE_SIZE / sizeof(struct decal_vertex))
static struct
{
	real bounds[6]; /* its vertices' box: x0, x1, y0, y1, z0, z1 */
} decal_batch[DECAL_BATCH_MAXIMUM_DECALS];
static short decal_batch_count = 0;
/* (capped at DECAL_BATCH_MAXIMUM_VERTICES: strictly under the 16-bit WORD
index limit in d3d8_draw_immediate_packed(D3DPT_QUADLIST, ...)) */
static float decal_batch_vertices[DECAL_BATCH_MAXIMUM_VERTICES * DECAL_BATCH_VERTEX_FLOATS];
static unsigned long decal_batch_vertex_count = 0;

static void rasterizer_decals_draw_batch(void);

/* port: what drawing a decal takes from it, kept from the first frame it is
drawn on (rasterizer_decal_draw_kept) rather than found again each frame,
for each layer and each of its vertices: its definition's blend function
and bitmap, its key and place in its cluster's draw order, its vertices'
box and its vertices as the draw gives them (decal_vertex_floats, at its
block of the vertex cache). A decal's vertices, definition and bitmap are
made once, with it (decal_new_from_collision writes its vertices under
_rasterizer_decal_vertices_lock, which forgets what was kept of the decal
there); its color and its intensity (fading out) are read every frame. What
is kept is the decal's while its index, its time made, its definition, its
bitmap and its block of the vertex cache are the same, and nothing is kept
once the game state is read back over
(rasterizer_decals_port_game_state_rewritten) or the vertex cache flushed. */
struct decal_draw_kept
{
	long decal_index; /* NONE: nothing kept */
	long creation_time;
	long definition_index;
	unsigned long vertex_offset;
	short quad_count;
	byte bitmap_index;
	short framebuffer_blend_function;
	long map_index;
	/* its key in the order (rasterizer_decals_draw_order): 0xFFFFFFFF if its
	blend function does not commute */
	unsigned long order_key;
	/* its first vertex in decal_vertex_floats (NONE: its vertices could not
	be read, and it is not drawn) */
	long vertex_slot;
	real bounds[6];
	/* the order it was last put in (decal_orders' serial, 0 none) and its
	place in that cluster's list */
	unsigned long order_serial;
	long order_position;
	/* port: cached PBR blood classification & static world-space geometry
	computed once in rasterizer_decal_draw_kept instead of scanning tag names
	and quad geometry on all 8192 decals every frame.
	blood_flags: bit 0 = is_blood, bit 1 = is_smear, bits 4..7 = species. */
	byte blood_flags;
	float blood_normal[3];
	float blood_tangent[3];
	float blood_radius;
	float blood_slab_depth;
	float blood_aspect;
};

static struct decal_draw_kept decal_draw_kepts[MAXIMUM_DECALS_PER_MAP];
/* each vertex of the vertex cache as the draw gives it: its position (and
1), then its texture coordinates (and 0, 1) */
static float decal_vertex_floats[DECAL_VERTEX_SLOTS][8];

/* the box of a decal's vertices: x0, x1, y0, y1, z0, z1 */
static void rasterizer_decal_bounds(
	struct decal_vertex const *vertices,
	short vertex_count,
	real bounds[6])
{
	short vertex_index;

	bounds[0] = bounds[2] = bounds[4] = 1e30f;
	bounds[1] = bounds[3] = bounds[5] = -1e30f;
	for (vertex_index = 0; vertex_index < vertex_count; vertex_index++)
	{
		real_point3d const *point = &vertices[vertex_index].position;

		bounds[0] = MIN(bounds[0], point->x);
		bounds[1] = MAX(bounds[1], point->x);
		bounds[2] = MIN(bounds[2], point->y);
		bounds[3] = MAX(bounds[3], point->y);
		bounds[4] = MIN(bounds[4], point->z);
		bounds[5] = MAX(bounds[5], point->z);
	}

	return;
}

/* port: whether a decal of this box (rasterizer_decal_bounds) overlaps one
already in the batch.
A double multiply decal's draw blends in its pixel shader with display.hdr
(docs/hdr.md: its ceiling at paper white), reading the pixel it draws over,
and a draw's triangles see one another's writes in order only where the GPU
orders those reads (Metal's programmable blending does; Vulkan's local reads
on most desktop GPUs do not). Two such decals one over the other in a draw
(a Scorpion's scorch over the last one) blended each over the pixel as it was
before the draw: the one under was lost inside a lighter patch with a quad's
straight edges, and which one changed from frame to frame. Decals that
overlap are drawn as the Xbox drew them, one draw after another. Their boxes
are grown by a margin: two decals on one flat floor lie a little off it,
each by its own amount. */
#define DECAL_BATCH_OVERLAP_MARGIN 0.05f
static boolean rasterizer_decal_batch_overlaps(
	real const bounds[6])
{
	short batch_index;

	for (batch_index = 0; batch_index < decal_batch_count; batch_index++)
	{
		real const *other = decal_batch[batch_index].bounds;

		if (bounds[0] <= other[1] + DECAL_BATCH_OVERLAP_MARGIN && other[0] <= bounds[1] + DECAL_BATCH_OVERLAP_MARGIN &&
			bounds[2] <= other[3] + DECAL_BATCH_OVERLAP_MARGIN && other[2] <= bounds[3] + DECAL_BATCH_OVERLAP_MARGIN &&
			bounds[4] <= other[5] + DECAL_BATCH_OVERLAP_MARGIN && other[4] <= bounds[5] + DECAL_BATCH_OVERLAP_MARGIN)
			return TRUE;
	}

	return FALSE;
}

/* port: a decal into the batch: its vertices (decal_vertex_floats) each
with its color (a SetVertexData4ub's: each byte over 255) */
static void rasterizer_decal_batch_add(
	float const (*vertices)[8],
	short vertex_count,
	byte const color[4],
	real const bounds[6])
{
	float rgba[4];
	float *out = decal_batch_vertices + decal_batch_vertex_count * DECAL_BATCH_VERTEX_FLOATS;
	short vertex_index;

	rgba[0] = color[0] / 255.0f;
	rgba[1] = color[1] / 255.0f;
	rgba[2] = color[2] / 255.0f;
	rgba[3] = color[3] / 255.0f;
	for (vertex_index = 0; vertex_index < vertex_count; vertex_index++)
	{
		csmemcpy(out, vertices[vertex_index], 8 * sizeof(float));
		csmemcpy(out + 8, rgba, sizeof(rgba));
		out += DECAL_BATCH_VERTEX_FLOATS;
	}
	decal_batch_vertex_count += vertex_count;
	csmemcpy(decal_batch[decal_batch_count].bounds, bounds, 6 * sizeof(real));
	decal_batch_count++;

	return;
}

/* port: the order the decals of a cluster are drawn in. Where it makes no
difference (a run of decals whose blend functions commute: they do not
write depth, and multiplying, adding, the least or the most of the
framebuffer and them comes to the same in any order, but for rounding in
the last bit), they go by their
blend function and bitmap, so that more of them share a batch
(decal_batch): a definition's decals pick among its bitmaps at random.
Each cluster's order of each layer is kept (decal_orders) until its list
changes: a walk of the list finds each decal at the place it had when the
order was made, or the order is made again. */
static long decal_draw_order[MAXIMUM_DECALS_PER_MAP];
static unsigned long decal_draw_keys[MAXIMUM_DECALS_PER_MAP];
static long decal_sort_scratch[MAXIMUM_DECALS_PER_MAP];
static unsigned long decal_sort_scratch_keys[MAXIMUM_DECALS_PER_MAP];

#define DECAL_ORDER_ARENA_SIZE (8 * MAXIMUM_DECALS_PER_MAP)
#define DECAL_ORDER_MINIMUM_CAPACITY 8
static struct
{
	unsigned long serial; /* 0: none kept */
	long count;
	long first; /* in decal_order_arena */
	long capacity;
} decal_orders[NUMBER_OF_DECAL_LAYERS][MAXIMUM_CLUSTERS_PER_STRUCTURE];
static long decal_order_arena[DECAL_ORDER_ARENA_SIZE];
static long decal_order_arena_used = 0;
static unsigned long decal_order_serial = 0;

/* port: nothing kept of any decal or any cluster's order */
static void rasterizer_decals_forget_kept(
	void)
{
	long index;

	for (index = 0; index < MAXIMUM_DECALS_PER_MAP; index++)
	{
		decal_draw_kepts[index].decal_index = NONE;
		decal_draw_kepts[index].order_serial = 0;
	}
	csmemset(decal_orders, 0, sizeof(decal_orders));
	decal_order_arena_used = 0;

	return;
}

/* port: nothing kept of the decal of this index (its vertices written, or
its block given up) */
static void rasterizer_decal_forget_kept(
	long decal_index)
{
	long absolute_index = DATUM_INDEX_TO_ABSOLUTE_INDEX(decal_index);

	if (absolute_index < MAXIMUM_DECALS_PER_MAP)
	{
		decal_draw_kepts[absolute_index].decal_index = NONE;
		decal_draw_kepts[absolute_index].order_serial = 0;
	}

	return;
}

static boolean rasterizer_decal_blend_function_commutes(
	short framebuffer_blend_function)
{
	return framebuffer_blend_function == _shader_framebuffer_blend_function_multiply ||
		framebuffer_blend_function == _shader_framebuffer_blend_function_add ||
		framebuffer_blend_function == _shader_framebuffer_blend_function_min ||
		framebuffer_blend_function == _shader_framebuffer_blend_function_max ||
		framebuffer_blend_function == _shader_framebuffer_blend_function_reverse_subtract;
}

static boolean rasterizer_decal_is_blood_bitmap(long bitmap_group_index);
static boolean rasterizer_decal_name_has_ci(char const *hay, char const *needle);

/* port: what is kept of the decal for drawing it (decal_draw_kept), made
again if what is kept is another's or none */
static struct decal_draw_kept *rasterizer_decal_draw_kept(
	long decal_index)
{
	struct decal_datum *decal = DECAL_GET(decal_index);
	struct decal_draw_kept *kept = &decal_draw_kepts[DATUM_INDEX_TO_ABSOLUTE_INDEX(decal_index)];
	unsigned long vertex_offset = (unsigned long)lruv_block_get_address(local_vertex_cache, decal_index);

	if (kept->decal_index != decal_index || kept->creation_time != decal->creation_time ||
		kept->definition_index != decal->definition_index || kept->vertex_offset != vertex_offset ||
		kept->quad_count != decal->quad_count || kept->bitmap_index != decal->bitmap_index)
	{
		struct decal_definition *definition = decal_definition_get(decal->definition_index);
		short framebuffer_blend_function = definition->shader.framebuffer_blend_function;
		long vertex_count = 4 * decal->quad_count;
		byte *vertex_data;

		kept->decal_index = decal_index;
		kept->creation_time = decal->creation_time;
		kept->definition_index = decal->definition_index;
		kept->vertex_offset = vertex_offset;
		kept->quad_count = decal->quad_count;
		kept->bitmap_index = decal->bitmap_index;
		kept->framebuffer_blend_function = framebuffer_blend_function;
		kept->map_index = definition->shader.map.index;
		kept->order_key = rasterizer_decal_blend_function_commutes(framebuffer_blend_function) ?
			((unsigned long)(framebuffer_blend_function & 0xF) << 28) |
				((unsigned long)(definition->shader.map.index & 0xFFFFF) << 8) |
				(decal->bitmap_index & 0xFF) :
			0xFFFFFFFF;
		kept->vertex_slot = NONE;
		kept->order_serial = 0;
		kept->blood_flags = 0;
		IDirect3DVertexBuffer8_Lock(local_d3d_vertex_buffer, 0, 0, &vertex_data, D3DLOCK_READONLY);
		if (vertex_data && vertex_count > 0 && vertex_offset % sizeof(struct decal_vertex) == 0 &&
			vertex_offset / sizeof(struct decal_vertex) + vertex_count <= DECAL_VERTEX_SLOTS)
		{
			struct decal_vertex const *vertices = (struct decal_vertex const *)(vertex_data + vertex_offset);
			long vertex_index;

			kept->vertex_slot = (long)(vertex_offset / sizeof(struct decal_vertex));
			rasterizer_decal_bounds(vertices, (short)vertex_count, kept->bounds);
			for (vertex_index = 0; vertex_index < vertex_count; vertex_index++)
			{
				struct decal_vertex const *vertex = &vertices[vertex_index];
				float *floats = decal_vertex_floats[kept->vertex_slot + vertex_index];

				floats[0] = vertex->position.x;
				floats[1] = vertex->position.y;
				floats[2] = vertex->position.z;
				floats[3] = 1.0f;
				floats[4] = (real)(short)(vertex->texcoord & 0xFFFF) / 32767.0f;
				floats[5] = (real)(short)(vertex->texcoord >> 16) / 32767.0f;
				floats[6] = 0.0f;
				floats[7] = 1.0f;
			}
		}
		if (rasterizer_decal_is_blood_bitmap(kept->map_index))
		{
			char const *bname = tag_get_name(kept->map_index);
			char const *dname = decal->definition_index != NONE ? tag_get_name(decal->definition_index) : NULL;
			unsigned int species = 0u;
			byte flags = 1u;
			float aspect = 1.0f;

			if (rasterizer_decal_name_has_ci(bname, "elite") || rasterizer_decal_name_has_ci(dname, "elite"))
				species = 1u; /* ELITE */
			else if (rasterizer_decal_name_has_ci(bname, "grunt") || rasterizer_decal_name_has_ci(dname, "grunt"))
				species = 2u; /* GRUNT */
			else if (rasterizer_decal_name_has_ci(bname, "hunter glow") || rasterizer_decal_name_has_ci(dname, "hunter glow") ||
				rasterizer_decal_name_has_ci(bname, "glowingdrip") || rasterizer_decal_name_has_ci(dname, "glowingdrip"))
				species = 4u; /* HUNTER_GLOW */
			else if (rasterizer_decal_name_has_ci(bname, "hunter") || rasterizer_decal_name_has_ci(dname, "hunter"))
				species = 3u; /* HUNTER */
			else if (rasterizer_decal_name_has_ci(bname, "flood") || rasterizer_decal_name_has_ci(dname, "flood"))
				species = 5u; /* FLOOD */
			else if (rasterizer_decal_name_has_ci(bname, "engineer") || rasterizer_decal_name_has_ci(bname, "jackal") ||
				rasterizer_decal_name_has_ci(dname, "engineer") || rasterizer_decal_name_has_ci(dname, "jackal"))
				species = 6u; /* JACKAL / ENGINEER */
			if (rasterizer_decal_name_has_ci(bname, "smear") || rasterizer_decal_name_has_ci(dname, "smear"))
			{
				flags |= 2u;
				aspect = 1.80f;
			}
			kept->blood_flags = (byte)(flags | ((species & 0xFu) << 4));
			kept->blood_aspect = aspect;

			if (kept->vertex_slot != NONE)
			{
				float nx = 0.0f, ny = 0.0f, nz = 0.0f;
				float tx = 1.0f, ty = 0.0f, tz = 0.0f;
				float nlen, tlen, dot_tn;
				float dx, dy, dz, span, radius, slab_depth;
				long q, vbase = kept->vertex_slot;

				for (q = 0; q < (long)decal->quad_count && q < 16; q++)
				{
					float const *v0 = decal_vertex_floats[vbase + q * 4 + 0];
					float const *v1 = decal_vertex_floats[vbase + q * 4 + 1];
					float const *v2 = decal_vertex_floats[vbase + q * 4 + 2];
					float e1x = v1[0] - v0[0], e1y = v1[1] - v0[1], e1z = v1[2] - v0[2];
					float e2x = v2[0] - v0[0], e2y = v2[1] - v0[1], e2z = v2[2] - v0[2];

					nx += e1y * e2z - e1z * e2y;
					ny += e1z * e2x - e1x * e2z;
					nz += e1x * e2y - e1y * e2x;
					if (q == 0)
					{
						tx = e1x;
						ty = e1y;
						tz = e1z;
					}
				}
				nlen = sqrtf(nx * nx + ny * ny + nz * nz);
				if (nlen > 1.0e-6f)
				{
					nx /= nlen;
					ny /= nlen;
					nz /= nlen;
				}
				else
				{
					nx = 0.0f;
					ny = 0.0f;
					nz = 1.0f;
				}
				dot_tn = tx * nx + ty * ny + tz * nz;
				tx -= nx * dot_tn;
				ty -= ny * dot_tn;
				tz -= nz * dot_tn;
				tlen = sqrtf(tx * tx + ty * ty + tz * tz);
				if (tlen > 1.0e-5f)
				{
					tx /= tlen;
					ty /= tlen;
					tz /= tlen;
				}
				else if (fabsf(nz) < 0.9f)
				{
					float il = 1.0f / sqrtf(nx * nx + ny * ny);
					tx = -ny * il;
					ty = nx * il;
					tz = 0.0f;
				}
				else
				{
					tx = 1.0f;
					ty = 0.0f;
					tz = 0.0f;
				}
				dx = kept->bounds[1] - kept->bounds[0];
				dy = kept->bounds[3] - kept->bounds[2];
				dz = kept->bounds[5] - kept->bounds[4];
				span = dx > dy ? (dx > dz ? dx : dz) : (dy > dz ? dy : dz);
				radius = (0.50f * span) / aspect;
				if (radius < 0.06f)
					radius = 0.06f;
				if (radius > 0.36f)
					radius = 0.36f;
				slab_depth = radius * 0.34f;
				if (slab_depth < 0.045f)
					slab_depth = 0.045f;
				if (slab_depth > 0.13f)
					slab_depth = 0.13f;

				kept->blood_normal[0] = nx;
				kept->blood_normal[1] = ny;
				kept->blood_normal[2] = nz;
				kept->blood_tangent[0] = tx;
				kept->blood_tangent[1] = ty;
				kept->blood_tangent[2] = tz;
				kept->blood_radius = radius;
				kept->blood_slab_depth = slab_depth;
			}
		}
	}

	return kept;
}

/* sorts first to last (exclusive) of decal_draw_order by decal_draw_keys,
keeping the order of equal keys (a merge sort) */
static void rasterizer_decals_sort_run(
	long first,
	long last)
{
	long width, start;

	for (width = 1; width < last - first; width *= 2)
	{
		for (start = first; start < last; start += 2 * width)
		{
			long middle = MIN(start + width, last);
			long end = MIN(start + 2 * width, last);
			long left = start, right = middle, out = start;

			while (left < middle || right < end)
			{
				long from = right < end && (left >= middle || decal_draw_keys[right] < decal_draw_keys[left]) ?
					right++ : left++;

				decal_sort_scratch[out] = decal_draw_order[from];
				decal_sort_scratch_keys[out] = decal_draw_keys[from];
				out++;
			}
		}
		csmemcpy(&decal_draw_order[first], &decal_sort_scratch[first], (last - first) * sizeof(long));
		csmemcpy(&decal_draw_keys[first], &decal_sort_scratch_keys[first], (last - first) * sizeof(unsigned long));
	}

	return;
}

/* the cluster's decals of the layer in the order they are drawn, and their
count; what is kept of each (decal_draw_kept) is current */
static long const *rasterizer_decals_draw_order(
	short cluster_index,
	long *decal_count)
{
	long count = 0, first, decal_index;
	long first_decal_index = decal_get_first_decal_index(cluster_index, local_layer);
	boolean same;

	*decal_count = 0;
	if (first_decal_index == NONE)
		return decal_draw_order;
	/* (the order kept: each decal of the list where it was when it was made) */
	same = decal_orders[local_layer][cluster_index].serial != 0;
	for (decal_index = first_decal_index;
		decal_index != NONE && count < MAXIMUM_DECALS_PER_MAP;
		decal_index = DECAL_GET(decal_index)->next_decal_index)
	{
		struct decal_draw_kept const *kept = rasterizer_decal_draw_kept(decal_index);

		if (kept->order_serial != decal_orders[local_layer][cluster_index].serial || kept->order_position != count)
			same = FALSE;
		count++;
	}
	if (same && count == decal_orders[local_layer][cluster_index].count)
	{
		*decal_count = count;
		return &decal_order_arena[decal_orders[local_layer][cluster_index].first];
	}

	/* (made again) */
	if (++decal_order_serial == 0)
	{
		rasterizer_decals_forget_kept();
		decal_order_serial = 1;
	}
	count = 0;
	for (decal_index = first_decal_index;
		decal_index != NONE && count < MAXIMUM_DECALS_PER_MAP;
		decal_index = DECAL_GET(decal_index)->next_decal_index)
	{
		struct decal_draw_kept *kept = rasterizer_decal_draw_kept(decal_index);

		kept->order_serial = decal_order_serial;
		kept->order_position = count;
		decal_draw_order[count] = decal_index;
		decal_draw_keys[count] = local_layer != _decal_layer_alpha_tested ? kept->order_key : 0xFFFFFFFF;
		count++;
	}
	for (first = 0; first < count; )
	{
		long last = first;

		while (last < count && decal_draw_keys[last] != 0xFFFFFFFF)
			last++;
		if (last - first > 1)
			rasterizer_decals_sort_run(first, last);
		first = last + 1;
	}
	*decal_count = count;

	/* (kept) */
	if (decal_orders[local_layer][cluster_index].capacity < count)
	{
		long capacity = MAX(DECAL_ORDER_MINIMUM_CAPACITY, 2 * count);

		if (decal_order_arena_used + capacity > DECAL_ORDER_ARENA_SIZE)
		{
			/* (the arena full: every order kept is made again when its
			cluster is next drawn) */
			csmemset(decal_orders, 0, sizeof(decal_orders));
			decal_order_arena_used = 0;
		}
		decal_orders[local_layer][cluster_index].first = decal_order_arena_used;
		decal_orders[local_layer][cluster_index].capacity = capacity;
		decal_order_arena_used += capacity;
	}
	csmemcpy(&decal_order_arena[decal_orders[local_layer][cluster_index].first], decal_draw_order,
		count * sizeof(long));
	decal_orders[local_layer][cluster_index].serial = decal_order_serial;
	decal_orders[local_layer][cluster_index].count = count;

	return decal_draw_order;
}

/* ---------- public code */

void rasterizer_decal_vertices_end_update(
	void)
{
	return;
}

void *_rasterizer_decal_vertices_lock(
	long cache_index,
	long cache_size)
{
	byte *vertex_data = NULL;
	unsigned long vertex_data_offset;

	match_assert(
		"c:\\halo\\SOURCE\\rasterizer\\xbox\\rasterizer_xbox_decals.c",
		217,
		cache_index!=NONE);
	match_assert(
		"c:\\halo\\SOURCE\\rasterizer\\xbox\\rasterizer_xbox_decals.c",
		218,
		local_vertex_cache);
	match_assert(
		"c:\\halo\\SOURCE\\rasterizer\\xbox\\rasterizer_xbox_decals.c",
		219,
		global_d3d_device);
	vertex_data_offset = (unsigned long)lruv_block_get_address(
		local_vertex_cache,
		cache_index);
	rasterizer_decal_forget_kept(cache_index); /* port: (decal_draw_kept: its vertices written) */
	rasterizer_globals.current_lock_operation = _rasterizer_lock_decal_vertices;
	IDirect3DVertexBuffer8_Lock(
		local_d3d_vertex_buffer,
		vertex_data_offset,
		cache_size,
		&vertex_data,
		D3DLOCK_READONLY);
	rasterizer_globals.current_lock_operation = _rasterizer_lock_none;

	return vertex_data;
}

void _rasterizer_decal_vertices_unlock(
	void)
{
	IDirect3DVertexBuffer8_Unlock(local_d3d_vertex_buffer);

	return;
}

void _rasterizer_decals_initialize_for_new_map(
	void)
{
	/* port: the vertex cache's frames counted from the map's start (the
	cache was flushed at the old map's end), as render.frame_index is
	(render.c) */
	local_vertex_cache->tick = 1;
	rasterizer_decals_forget_kept(); /* port: (decal_draw_kept) */
	return;
}

void _rasterizer_decals_dispose_from_old_map(
	void)
{
	match_assert(
		"c:\\halo\\SOURCE\\rasterizer\\xbox\\rasterizer_xbox_decals.c",
		131,
		local_vertex_cache);
	decals_unlock(TRUE);
	lruv_flush(local_vertex_cache);
	rasterizer_decals_forget_kept(); /* port: (decal_draw_kept) */

	return;
}

void rasterizer_decal_vertices_begin_update(
	void)
{
	lruv_idle(local_vertex_cache);

	return;
}

void _rasterizer_decals_update_function_pointers(
	void)
{
	match_assert(
		"c:\\halo\\SOURCE\\rasterizer\\xbox\\rasterizer_xbox_decals.c",
		116,
		local_vertex_cache);
	lruv_update_function_pointers(
		local_vertex_cache,
		rasterizer_decal_vertices_purge_proc,
		rasterizer_decal_vertices_locked_proc);

	return;
}

void _rasterizer_decals_initialize(
	void)
{
	match_assert(
		"c:\\halo\\SOURCE\\rasterizer\\xbox\\rasterizer_xbox_decals.c",
		89,
		global_d3d_device);
	local_d3d_vertex_buffer = match_malloc(
		"c:\\halo\\SOURCE\\rasterizer\\xbox\\rasterizer_xbox_decals.c",
		91,
		sizeof(D3DVertexBuffer));
	match_assert(
		"c:\\halo\\SOURCE\\rasterizer\\xbox\\rasterizer_xbox_decals.c",
		92,
		local_d3d_vertex_buffer);
	local_d3d_vertex_buffer->Common = 1;
	local_d3d_vertex_buffer->Data = (unsigned long)game_state_gpu_malloc(
		"decal vertices",
		NULL,
		DECAL_VERTEX_CACHE_SIZE);
	local_d3d_vertex_buffer->Lock = 0;
	match_assert(
		"c:\\halo\\SOURCE\\rasterizer\\xbox\\rasterizer_xbox_decals.c",
		96,
		local_d3d_vertex_buffer->Data);
	IDirect3DVertexBuffer8_Register(
		local_d3d_vertex_buffer,
		NULL);
	local_vertex_cache = game_state_lruv_cache_new(
		"decal vertex cache",
		DECAL_VERTEX_CACHE_PAGE_COUNT,
		DECAL_VERTEX_CACHE_PAGE_SIZE_BITS,
		MAXIMUM_DECALS_PER_MAP,
		rasterizer_decal_vertices_purge_proc,
		rasterizer_decal_vertices_locked_proc);
	match_assert(
		"c:\\halo\\SOURCE\\rasterizer\\xbox\\rasterizer_xbox_decals.c",
		106,
		local_vertex_cache);

	return;
}

void _rasterizer_decals_dispose(
	void)
{
	match_assert(
		"c:\\halo\\SOURCE\\rasterizer\\xbox\\rasterizer_xbox_decals.c",
		0x99,
		local_vertex_cache);
	match_assert(
		"c:\\halo\\SOURCE\\rasterizer\\xbox\\rasterizer_xbox_decals.c",
		0x9A,
		local_d3d_vertex_buffer);
	match_assert(
		"c:\\halo\\SOURCE\\rasterizer\\xbox\\rasterizer_xbox_decals.c",
		0x9B,
		global_d3d_device);
	if (local_d3d_vertex_buffer)
	{
		IDirect3DVertexBuffer8_Release(local_d3d_vertex_buffer);
		local_d3d_vertex_buffer = NULL;
	}
	lruv_delete(local_vertex_cache);

	return;
}

long _rasterizer_decal_vertices_new(
	long cache_size)
{
	match_assert(
		"c:\\halo\\SOURCE\\rasterizer\\xbox\\rasterizer_xbox_decals.c",
		204,
		cache_size>sizeof(struct decal_vertex));
	match_assert(
		"c:\\halo\\SOURCE\\rasterizer\\xbox\\rasterizer_xbox_decals.c",
		205,
		cache_size%sizeof(struct decal_vertex)==0);

	return lruv_block_new(local_vertex_cache, cache_size);
}

void _rasterizer_decal_vertices_delete(
	long cache_index)
{
	match_assert(
		"c:\\halo\\SOURCE\\rasterizer\\xbox\\rasterizer_xbox_decals.c",
		0x106,
		cache_index!=NONE);
	match_assert(
		"c:\\halo\\SOURCE\\rasterizer\\xbox\\rasterizer_xbox_decals.c",
		0x107,
		local_vertex_cache);
	lruv_block_delete(local_vertex_cache, cache_index);
	rasterizer_decal_forget_kept(cache_index); /* port: (decal_draw_kept) */

	return;
}

void _rasterizer_decals_begin(
	short layer)
{
	match_assert(
		"c:\\halo\\SOURCE\\rasterizer\\xbox\\rasterizer_xbox_decals.c",
		283,
		global_d3d_device);

	{
		short decal_layer_profiles[NUMBER_OF_DECAL_LAYERS] =
		{
			_rasterizer_profile_environment_decals_primary,
			_rasterizer_profile_environment_decals_secondary,
			_rasterizer_profile_environment_decals_light,
			_rasterizer_profile_environment_decals_alpha_tested,
			_rasterizer_profile_environment_decals_water
		};

		if (layer >= 0 && layer < NUMBER_OF_DECAL_LAYERS)
			rasterizer_profile_begin(decal_layer_profiles[layer]);
	}

	local_layer = layer;
	if (rasterizer_debug_options.drawing_mode != _rasterizer_drawing_mode_normal)
		return;
	if (!rasterizer_debug_options.draw_environment_decals)
		return;

	match_assert(
		"c:\\halo\\SOURCE\\rasterizer\\xbox\\rasterizer_xbox_decals.c",
		307,
		layer>=0 && layer<NUMBER_OF_DECAL_LAYERS);
	local_framebuffer_blend_function = NONE;
	rasterizer_decal_cached_bitmap_index = NONE;
	rasterizer_decal_cached_bitmap_group_index = NONE;
	local_filthy_decal_fog_hack_enabled = FALSE;
	rasterizer_set_texture(0, 0, 1, NONE, 0);
	IDirect3DDevice8_SetTextureStageState(
		global_d3d_device,
		0,
		D3DTSS_ADDRESSU,
		D3DTADDRESS_CLAMP);
	IDirect3DDevice8_SetTextureStageState(
		global_d3d_device,
		0,
		D3DTSS_ADDRESSV,
		D3DTADDRESS_CLAMP);
	IDirect3DDevice8_SetTextureStageState(
		global_d3d_device,
		0,
		D3DTSS_MAGFILTER,
		D3DTEXF_LINEAR);
	IDirect3DDevice8_SetTextureStageState(
		global_d3d_device,
		0,
		D3DTSS_MINFILTER,
		D3DTEXF_LINEAR);
	IDirect3DDevice8_SetTextureStageState(
		global_d3d_device,
		0,
		D3DTSS_MIPFILTER,
		D3DTEXF_LINEAR);
	IDirect3DDevice8_SetRenderState(
		global_d3d_device,
		D3DRS_CULLMODE,
		D3DCULL_CCW);
	IDirect3DDevice8_SetRenderState(
		global_d3d_device,
		D3DRS_ALPHABLENDENABLE,
		TRUE);
	IDirect3DDevice8_SetRenderState(
		global_d3d_device,
		D3DRS_ZENABLE,
		TRUE);
	IDirect3DDevice8_SetRenderState(
		global_d3d_device,
		D3DRS_ZWRITEENABLE,
		FALSE);
	IDirect3DDevice8_SetRenderState(
		global_d3d_device,
		D3DRS_ZFUNC,
		D3DCMP_LESSEQUAL);
	IDirect3DDevice8_SetRenderState(
		global_d3d_device,
		D3DRS_ZBIAS,
		rasterizer_debug_options.zbias);
	if (layer == _decal_layer_alpha_tested)
	{
		IDirect3DDevice8_SetRenderState(
			global_d3d_device,
			D3DRS_ALPHATESTENABLE,
			TRUE);
		IDirect3DDevice8_SetRenderState(
			global_d3d_device,
			D3DRS_ALPHAREF,
			0x7f);
		rasterizer_set_stencil_mode(RASTERIZER_STENCIL_MODE_WRITE_ALPHA_TESTED_DECAL);
	}
	else
	{
		if (rasterizer_debug_options.filthy_decal_fog_hack_enabled &&
			global_window_parameters.fog.atmospheric_maximum_density == 1.0f)
			local_filthy_decal_fog_hack_enabled = TRUE;
		if (local_filthy_decal_fog_hack_enabled)
		{
			IDirect3DDevice8_SetRenderState(
				global_d3d_device,
				D3DRS_ALPHATESTENABLE,
				TRUE);
			IDirect3DDevice8_SetRenderState(
				global_d3d_device,
				D3DRS_ALPHAREF,
				0);
		}
		else
		{
			IDirect3DDevice8_SetRenderState(
				global_d3d_device,
				D3DRS_ALPHATESTENABLE,
				FALSE);
		}
	}
	rasterizer_set_vertex_shader_permutation(1, 10, 0);
	csmemset(&pixel_shader, 0, sizeof(pixel_shader));
	pixel_shader.texture_modes = 1;
	pixel_shader.rgb_outputs[0] = 0xc00;
	pixel_shader.alpha_outputs[1] = 0xc00;
	pixel_shader.rgb_outputs[1] = 0xc00;
	if (local_filthy_decal_fog_hack_enabled)
	{
		pixel_shader.combiner_count = 3;
		pixel_shader.constant_0[0] = 0x1000000;
		pixel_shader.alpha_inputs[2] = 0x1c151115;
		pixel_shader.alpha_outputs[2] = 0xc00;
	}
	else
	{
		pixel_shader.combiner_count = 2;
	}
	pixel_shader.final_combiner_inputs_abcd = 0xc;
	pixel_shader.final_combiner_inputs_efg = 0x1c00;
	IDirect3DDevice8_SetStreamSource(
		global_d3d_device,
		0,
		local_d3d_vertex_buffer,
		sizeof(struct decal_vertex));

	return;
}

/* port: the state of a run of decals of a blend function, set as
_rasterizer_decals_draw sets it (and rasterizer_decals_port_enumerate) */
static void rasterizer_decals_blend_function_set(
	short framebuffer_blend_function)
{
	rasterizer_decals_draw_batch(); /* port: (decal_batch) */
	local_framebuffer_blend_function = framebuffer_blend_function;
	if (framebuffer_blend_function == _shader_framebuffer_blend_function_multiply ||
		framebuffer_blend_function == _shader_framebuffer_blend_function_double_multiply)
	{
		IDirect3DDevice8_SetRenderState(
			global_d3d_device,
			D3DRS_COLORWRITEENABLE,
			D3DCOLORWRITEENABLE_ALL);
	}
	else
	{
		IDirect3DDevice8_SetRenderState(
			global_d3d_device,
			D3DRS_COLORWRITEENABLE,
			D3DCOLORWRITEENABLE_RED|D3DCOLORWRITEENABLE_GREEN|D3DCOLORWRITEENABLE_BLUE);
	}
	switch (local_framebuffer_blend_function)
	{
		case _shader_framebuffer_blend_function_add:
		case _shader_framebuffer_blend_function_reverse_subtract:
		case _shader_framebuffer_blend_function_max:
			pixel_shader.rgb_inputs[0] = 0x08040000;
			pixel_shader.rgb_inputs[1] = 0x340c0000;
			break;

		case _shader_framebuffer_blend_function_multiply:
		case _shader_framebuffer_blend_function_min:
			pixel_shader.rgb_inputs[0] = 0x28240820;
			pixel_shader.rgb_inputs[1] = 0x340c1420;
			pixel_shader.alpha_inputs[1] = 0x341c1420;
			break;

		case _shader_framebuffer_blend_function_double_multiply:
			pixel_shader.rgb_inputs[0] = 0xa8240820;
			pixel_shader.rgb_inputs[1] = 0x340c14a0;
			pixel_shader.alpha_inputs[1] = 0x341c14a0;
			break;

		case _shader_framebuffer_blend_function_alpha_blend:
			pixel_shader.rgb_inputs[0] = 0x08040000;
			pixel_shader.rgb_inputs[1] = 0x200c0000;
			pixel_shader.alpha_inputs[1] = 0x34180000;
			break;

		case _shader_framebuffer_blend_function_alpha_multiply_add:
			pixel_shader.rgb_inputs[0] = 0x08040000;
			pixel_shader.rgb_inputs[1] = 0x340c0000;
			pixel_shader.alpha_inputs[1] = 0x34180000;
			break;

		default:
			match_vassert(
				"c:\\halo\\SOURCE\\rasterizer\\xbox\\rasterizer_xbox_decals.c",
				470,
				FALSE,
				"### ERROR unsupported framebuffer blend function");
			break;
	}
	rasterizer_set_framebuffer_blend_function(local_framebuffer_blend_function);
	rasterizer_set_pixel_shader(&pixel_shader);
	if (rasterizer_debug_options.statistics_mode == _rasterizer_statistics_mode_geometry)
		rasterizer_frame_statistics.decal_shader_change_count++;

	return;
}

static int rasterizer_decal_pbr_blood_active = 0;

static boolean rasterizer_decal_is_blood_bitmap(long bitmap_group_index)
{
	char const *name;
	char const *p;

	if (bitmap_group_index == NONE)
		return FALSE;
	name = tag_get_name(bitmap_group_index);
	if (!name)
		return FALSE;
	for (p = name; *p; p++)
	{
		if ((p[0] == 'b' || p[0] == 'B') &&
			(p[1] == 'l' || p[1] == 'L') &&
			(p[2] == 'o' || p[2] == 'O') &&
			(p[3] == 'o' || p[3] == 'O') &&
			(p[4] == 'd' || p[4] == 'D'))
			return TRUE;
		if ((p[0] == 'g' || p[0] == 'G') &&
			(p[1] == 'l' || p[1] == 'L') &&
			(p[2] == 'o' || p[2] == 'O') &&
			(p[3] == 'w' || p[3] == 'W') &&
			(p[4] == 'i' || p[4] == 'I') &&
			(p[5] == 'n' || p[5] == 'N') &&
			(p[6] == 'g' || p[6] == 'G') &&
			(p[7] == 'd' || p[7] == 'D') &&
			(p[8] == 'r' || p[8] == 'R') &&
			(p[9] == 'i' || p[9] == 'I') &&
			(p[10] == 'p' || p[10] == 'P'))
			return TRUE;
	}
	return FALSE;
}

static boolean rasterizer_decal_name_has_ci(char const *hay, char const *needle)
{
	char const *p;
	size_t nlen;

	if (!hay || !needle)
		return FALSE;
	nlen = strlen(needle);
	if (!nlen)
		return FALSE;
	for (p = hay; *p; p++)
	{
		size_t i;
		for (i = 0; i < nlen; i++)
		{
			char a = p[i];
			char b = needle[i];
			if (!a)
				return FALSE;
			if (a >= 'A' && a <= 'Z')
				a = (char)(a + ('a' - 'A'));
			if (b >= 'A' && b <= 'Z')
				b = (char)(b + ('a' - 'A'));
			if (a != b)
				break;
		}
		if (i == nlen)
			return TRUE;
	}
	return FALSE;
}

/* port: world-space path-traced PBR blood collector (Track 3).
Reads live blood decals from global_decal_data + cached blood metadata in
decal_draw_kepts into out_decals (struct world_rt_blood_decal: 16 floats/uint32s
= 64 bytes each) using an O(log K) max-heap on age_sec to keep the K newest
decals, and enables suppression of Halo's 2001 2D sprite-sheet blood quads in
_rasterizer_decals_draw(). */
#define DECAL_PBR_BLOOD_HEAP_MAX 512u
unsigned int rasterizer_decals_port_collect_blood_pbr(void *out_decals, unsigned int maximum, int enable)
{
	struct pbr_blood_record
	{
		float pos[3];
		float radius;
		float normal[3];
		float age_sec;
		float tangent[3];
		float aspect;
		unsigned int species_flags;
		unsigned int seed;
		float intensity;
		float slab_depth;
	};
	struct pbr_blood_heap_item
	{
		float age_sec;
		float intensity;
		long decal_index;
	};
	struct pbr_blood_record *dst = (struct pbr_blood_record *)out_decals;
	struct pbr_blood_heap_item heap[DECAL_PBR_BLOOD_HEAP_MAX];
	unsigned int use_heap;
	unsigned int count = 0u;
	unsigned int oldest_slot = 0u;
	float oldest_age = -1.0f;
	long decal_index;
	long now_ticks;
	extern long game_time_get(void);

	rasterizer_decal_pbr_blood_active = 0;
	if (!enable || !dst || !maximum || !global_decal_data || !global_decal_data->valid ||
		!local_vertex_cache || !local_d3d_vertex_buffer)
		return 0u;

	rasterizer_decal_pbr_blood_active = 1;
	now_ticks = game_time_get();
	use_heap = (maximum <= DECAL_PBR_BLOOD_HEAP_MAX) ? 1u : 0u;

	for (decal_index = data_next_index(global_decal_data, NONE);
		decal_index != NONE;
		decal_index = data_next_index(global_decal_data, decal_index))
	{
		struct decal_datum *decal = DECAL_GET(decal_index);
		struct decal_draw_kept *kept;
		unsigned long alpha_byte;
		float intensity_f;
		float age_sec;

		if (!decal || decal->cluster_index == NONE || decal->quad_count <= 0 ||
			decal->definition_index == NONE)
			continue;
		kept = rasterizer_decal_draw_kept(decal_index);
		if (!kept || kept->vertex_slot == NONE || !(kept->blood_flags & 1u))
			continue;

		alpha_byte = (decal->intensity * (decal->color >> 24) + 127ul) >> 8;
		intensity_f = (float)alpha_byte * (1.0f / 255.0f);
		if (intensity_f <= 0.01f)
			continue;

		age_sec = (float)(now_ticks - decal->creation_time) * (1.0f / 30.0f);
		if (age_sec < 0.0f)
			age_sec = 0.0f;

		if (use_heap)
		{
			if (count < maximum)
			{
				unsigned int pos = count++;
				while (pos > 0u)
				{
					unsigned int parent = (pos - 1u) >> 1;
					if (heap[parent].age_sec >= age_sec)
						break;
					heap[pos] = heap[parent];
					pos = parent;
				}
				heap[pos].age_sec = age_sec;
				heap[pos].intensity = intensity_f;
				heap[pos].decal_index = decal_index;
			}
			else if (age_sec < heap[0].age_sec)
			{
				unsigned int pos = 0u;
				for (;;)
				{
					unsigned int left = pos * 2u + 1u;
					unsigned int right = left + 1u;
					unsigned int largest = left;

					if (left >= count)
						break;
					if (right < count && heap[right].age_sec > heap[left].age_sec)
						largest = right;
					if (heap[largest].age_sec <= age_sec)
						break;
					heap[pos] = heap[largest];
					pos = largest;
				}
				heap[pos].age_sec = age_sec;
				heap[pos].intensity = intensity_f;
				heap[pos].decal_index = decal_index;
			}
		}
		else
		{
			unsigned int slot;

			if (count >= maximum && age_sec >= oldest_age)
				continue;
			if (count < maximum)
			{
				slot = count++;
				if (age_sec > oldest_age)
				{
					oldest_age = age_sec;
					oldest_slot = slot;
				}
			}
			else
			{
				slot = oldest_slot;
			}
			dst[slot].pos[0] = decal->position.x;
			dst[slot].pos[1] = decal->position.y;
			dst[slot].pos[2] = decal->position.z;
			dst[slot].radius = kept->blood_radius;
			dst[slot].normal[0] = kept->blood_normal[0];
			dst[slot].normal[1] = kept->blood_normal[1];
			dst[slot].normal[2] = kept->blood_normal[2];
			dst[slot].age_sec = age_sec;
			dst[slot].tangent[0] = kept->blood_tangent[0];
			dst[slot].tangent[1] = kept->blood_tangent[1];
			dst[slot].tangent[2] = kept->blood_tangent[2];
			dst[slot].aspect = kept->blood_aspect;
			dst[slot].species_flags = ((unsigned int)(kept->blood_flags >> 4) & 0xFu) |
				((kept->blood_flags & 2u) ? (1u << 8) : 0u);
			dst[slot].seed = ((unsigned int)DATUM_INDEX_TO_ABSOLUTE_INDEX(decal_index) * 2654435761u) ^
				((unsigned int)decal->creation_time * 2246822519u) ^
				((unsigned int)decal->sprite_index * 3266489917u) ^ 1u;
			dst[slot].intensity = intensity_f;
			dst[slot].slab_depth = kept->blood_slab_depth;

			if (slot == oldest_slot && count >= maximum)
			{
				unsigned int i;

				oldest_slot = 0u;
				oldest_age = dst[0].age_sec;
				for (i = 1u; i < count; i++)
				{
					if (dst[i].age_sec > oldest_age)
					{
						oldest_age = dst[i].age_sec;
						oldest_slot = i;
					}
				}
			}
		}
	}

	if (use_heap)
	{
		unsigned int i;

		for (i = 0u; i < count; i++)
		{
			long idx = heap[i].decal_index;
			struct decal_datum const *decal = DECAL_GET(idx);
			struct decal_draw_kept const *kept = &decal_draw_kepts[DATUM_INDEX_TO_ABSOLUTE_INDEX(idx)];

			dst[i].pos[0] = decal->position.x;
			dst[i].pos[1] = decal->position.y;
			dst[i].pos[2] = decal->position.z;
			dst[i].radius = kept->blood_radius;
			dst[i].normal[0] = kept->blood_normal[0];
			dst[i].normal[1] = kept->blood_normal[1];
			dst[i].normal[2] = kept->blood_normal[2];
			dst[i].age_sec = heap[i].age_sec;
			dst[i].tangent[0] = kept->blood_tangent[0];
			dst[i].tangent[1] = kept->blood_tangent[1];
			dst[i].tangent[2] = kept->blood_tangent[2];
			dst[i].aspect = kept->blood_aspect;
			dst[i].species_flags = ((unsigned int)(kept->blood_flags >> 4) & 0xFu) |
				((kept->blood_flags & 2u) ? (1u << 8) : 0u);
			dst[i].seed = ((unsigned int)DATUM_INDEX_TO_ABSOLUTE_INDEX(idx) * 2654435761u) ^
				((unsigned int)decal->creation_time * 2246822519u) ^
				((unsigned int)decal->sprite_index * 3266489917u) ^ 1u;
			dst[i].intensity = heap[i].intensity;
			dst[i].slab_depth = kept->blood_slab_depth;
		}
	}

	return count;
}

void _rasterizer_decals_draw(
	short cluster_index)
{
	long decal_index;
	long decal_count, decal_order_index; /* port: (rasterizer_decals_draw_order) */
	long const *decal_order; /* port: (rasterizer_decals_draw_order) */

	match_assert(
		"c:\\halo\\SOURCE\\rasterizer\\xbox\\rasterizer_xbox_decals.c",
		408,
		global_d3d_device);
	if (rasterizer_debug_options.drawing_mode != _rasterizer_drawing_mode_normal)
		return;
	if (!rasterizer_debug_options.draw_environment_decals)
		return;

	/* port: in the order rasterizer_decals_draw_order gives, from what is
	kept of each decal (decal_draw_kept) */
	decal_order = rasterizer_decals_draw_order(cluster_index, &decal_count);
	for (decal_order_index = 0; decal_order_index < decal_count; decal_order_index++)
	{
		struct decal_datum *decal = DECAL_GET(decal_index = decal_order[decal_order_index]);
		struct decal_draw_kept const *kept = &decal_draw_kepts[DATUM_INDEX_TO_ABSOLUTE_INDEX(decal_index)];
		short framebuffer_blend_function = kept->framebuffer_blend_function;
		unsigned long vertex_data_offset;
		pixel32 color;
		unsigned long intensity;

		if (rasterizer_decal_pbr_blood_active && (kept->blood_flags & 1u))
			continue;

		if (local_framebuffer_blend_function != framebuffer_blend_function)
		{
			rasterizer_decals_blend_function_set(framebuffer_blend_function); /* port: (the run's state) */
		}

		if (rasterizer_decal_cached_bitmap_group_index != kept->map_index ||
			rasterizer_decal_cached_bitmap_index != (char)decal->bitmap_index)
		{
			rasterizer_decals_draw_batch(); /* port: (decal_batch) */
			rasterizer_decal_cached_bitmap_group_index = kept->map_index;
			rasterizer_decal_cached_bitmap_index = (char)decal->bitmap_index;
			halo_decal_blood_draw(
				(kept->blood_flags & 1u)
					? ((int)rasterizer_decal_cached_bitmap_index & 63) : -1);
			rasterizer_set_texture(
				0,
				0,
				1,
				rasterizer_decal_cached_bitmap_group_index,
				rasterizer_decal_cached_bitmap_index);
			if (rasterizer_debug_options.statistics_mode == _rasterizer_statistics_mode_geometry)
				rasterizer_frame_statistics.decal_texture_change_count++;
		}

		vertex_data_offset = kept->vertex_offset;
		color = decal->color;
		intensity = (decal->intensity * (color >> 24) + 127) >> 8;
		match_assert(
			"c:\\halo\\SOURCE\\rasterizer\\xbox\\rasterizer_xbox_decals.c",
			510,
			intensity<=PIXEL32_COMPONENT_MASK);
		match_assert(
			"c:\\halo\\SOURCE\\rasterizer\\xbox\\rasterizer_xbox_decals.c",
			511,
			vertex_data_offset%sizeof(struct decal_vertex)==0);
		/* port: batched (decal_batch), in place of
		SetVertexData4ub(9, color) and DrawPrimitive(D3DPT_QUADLIST) */
		if (kept->vertex_slot != NONE)
		{
			short vertex_count = (short)(4 * decal->quad_count);
			boolean overlaps = framebuffer_blend_function == _shader_framebuffer_blend_function_double_multiply &&
				rasterizer_decal_batch_overlaps(kept->bounds);
			byte decal_color[4];

			if (decal_batch_count == DECAL_BATCH_MAXIMUM_DECALS || overlaps ||
				decal_batch_vertex_count + vertex_count > DECAL_BATCH_MAXIMUM_VERTICES)
				rasterizer_decals_draw_batch();
			decal_color[0] = (byte)(color >> 16);
			decal_color[1] = (byte)(color >> 8);
			decal_color[2] = (byte)color;
			decal_color[3] = (byte)(PIXEL32_COMPONENT_MASK - intensity);
			rasterizer_decal_batch_add(
				(float const (*)[8])decal_vertex_floats[kept->vertex_slot],
				vertex_count,
				decal_color,
				kept->bounds);
		}
		if (rasterizer_debug_options.statistics_mode == _rasterizer_statistics_mode_geometry)
		{
			rasterizer_frame_statistics.decal_draw_count++;
			rasterizer_frame_statistics.decal_triangle_count += 2*decal->quad_count;
			rasterizer_frame_statistics.decal_vertex_count += 4*decal->quad_count;
		}

	}
	/* port: (the batch goes on into the next cluster's decals:
	_rasterizer_decals_end draws it) */

	return;
}

/* port: draws the decals batched (decal_batch), as Begin(D3DPT_QUADLIST),
SetVertexData4ub(9), SetVertexData2f(4) and SetVertexData4f(0) for each
vertex and End drew them */
static void rasterizer_decals_draw_batch(
	void)
{
	if (!decal_batch_count)
		return;
	d3d8_draw_immediate_packed(D3DPT_QUADLIST, DECAL_BATCH_REGISTERS, decal_batch_vertices, decal_batch_vertex_count);
	decal_batch_count = 0;
	decal_batch_vertex_count = 0;

	return;
}

void _rasterizer_decals_end(
	void)
{
	rasterizer_decals_draw_batch(); /* port: (decal_batch) */
	halo_decal_blood_draw(-1);
	if (local_layer == _decal_layer_alpha_tested)
		rasterizer_set_stencil_mode(RASTERIZER_STENCIL_MODE_REJECT);

	{
		short decal_layer_profiles[NUMBER_OF_DECAL_LAYERS] =
		{
			_rasterizer_profile_environment_decals_primary,
			_rasterizer_profile_environment_decals_secondary,
			_rasterizer_profile_environment_decals_light,
			_rasterizer_profile_environment_decals_alpha_tested,
			_rasterizer_profile_environment_decals_water
		};

		if (local_layer >= 0 && local_layer < NUMBER_OF_DECAL_LAYERS)
			rasterizer_profile_end(decal_layer_profiles[local_layer]);
	}

	return;
}

void _rasterizer_decals_flush(
	void)
{
	match_assert(
		"c:\\halo\\SOURCE\\rasterizer\\xbox\\rasterizer_xbox_decals.c",
		0x8E,
		local_vertex_cache);
	decals_unlock(FALSE);
	lruv_flush(local_vertex_cache);
	rasterizer_decals_forget_kept(); /* port: (decal_draw_kept) */

	return;
}

/* port: the game state read back over (game_state_port_rewritten): the
decals and their vertices are its, and nothing kept of them is theirs now
(decal_draw_kept) */
void rasterizer_decals_port_game_state_rewritten(
	void)
{
	rasterizer_decals_forget_kept();

	return;
}

/* ---------- private code */

static void rasterizer_decal_vertices_purge_proc(
	long decal_index)
{
	match_assert(
		"c:\\halo\\SOURCE\\rasterizer\\xbox\\rasterizer_xbox_decals.c",
		29,
		lruv_has_locked_proc(local_vertex_cache));
	match_assert(
		"c:\\halo\\SOURCE\\rasterizer\\xbox\\rasterizer_xbox_decals.c",
		30,
		decal_index);
	match_assert(
		"c:\\halo\\SOURCE\\rasterizer\\xbox\\rasterizer_xbox_decals.c",
		31,
		decal_index!=NONE);
	match_assert(
		"c:\\halo\\SOURCE\\rasterizer\\xbox\\rasterizer_xbox_decals.c",
		32,
		decal_index!=0);
	if (TEST_FLAG(DECAL_GET(decal_index)->flags, _decal_locked_bit) &&
		!locked_decal_reported)
	{
		error(
			2,
			"### ERROR decals: deleting locked decal (#%d, queried=#%d) in rasterizer -- tell Bernie!!",
			decal_index,
			last_decal_index_queried_by_lruv_cache);
		locked_decal_reported = TRUE;
	}
	if (TEST_FLAG(DECAL_GET(decal_index)->flags, _decal_permanent_bit) &&
		!permanent_decal_reported)
	{
		error(
			2,
			"### ERROR decals: deleting permanent decal (#%d, queried=#%d) in rasterizer -- tell Bernie!!",
			decal_index,
			last_decal_index_queried_by_lruv_cache);
		permanent_decal_reported = TRUE;
	}
	decal_delete(decal_index);

	return;
}

static boolean rasterizer_decal_vertices_locked_proc(
	long decal_index)
{
	struct decal_datum *decal;
	boolean locked;

	match_assert(
		"c:\\halo\\SOURCE\\rasterizer\\xbox\\rasterizer_xbox_decals.c",
		71,
		decal_index);
	match_assert(
		"c:\\halo\\SOURCE\\rasterizer\\xbox\\rasterizer_xbox_decals.c",
		72,
		decal_index!=NONE);
	match_assert(
		"c:\\halo\\SOURCE\\rasterizer\\xbox\\rasterizer_xbox_decals.c",
		73,
		decal_index!=0);
	decal = DECAL_GET(decal_index);
	locked = TEST_FLAG(decal->flags, _decal_locked_bit) ||
		TEST_FLAG(decal->flags, _decal_permanent_bit);
	last_decal_index_queried_by_lruv_cache = decal_index;

	return locked;
}

/* port: a quad of every decal definition drawn in every layer, as
_rasterizer_decals_draw draws its decals: a map's first frame drawn
through every shader (port/linux/game/render_enumerate.c). A run's state
keeps what the run before it set and it does not (the add, max and
subtract runs keep the second combiner's alpha): each blend function the
map's decals have is drawn first in a layer and after each other */
static void rasterizer_decals_port_quad(
	long definition_index)
{
	/* (four vertices at 0, as the draw gives them) */
	static float const vertices[4][8] =
	{
		{ 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f },
		{ 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f },
		{ 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f },
		{ 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f }
	};
	static byte const color[4] = { 0xff, 0xff, 0xff, 0x80 };
	static real const bounds[6] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
	struct decal_shader_definition *shader = &decal_definition_get(definition_index)->shader;

	if (local_framebuffer_blend_function != shader->framebuffer_blend_function)
		rasterizer_decals_blend_function_set(shader->framebuffer_blend_function);
	rasterizer_decals_draw_batch();
	rasterizer_decal_cached_bitmap_group_index = shader->map.index;
	rasterizer_decal_cached_bitmap_index = 0;
	rasterizer_set_texture(0, 0, 1, shader->map.index, 0);
	rasterizer_decal_batch_add(vertices, 4, color, bounds);
	rasterizer_decals_draw_batch();

	return;
}

void rasterizer_decals_port_enumerate(
	short stencil_mode)
{
	/* a definition of each blend function the map's decals have */
	long blend_definitions[NUMBER_OF_SHADER_FRAMEBUFFER_BLEND_FUNCTIONS];
	struct tag_iterator iterator;
	short layer, blend, before;
	long tag_index;

	for (blend = 0; blend < NUMBER_OF_SHADER_FRAMEBUFFER_BLEND_FUNCTIONS; blend++)
		blend_definitions[blend] = NONE;
	tag_iterator_new(&iterator, DECAL_GROUP_TAG);
	while ((tag_index = tag_iterator_next(&iterator)) != NONE)
	{
		short function = decal_definition_get(tag_index)->shader.framebuffer_blend_function;

		if (function >= 0 && function < NUMBER_OF_SHADER_FRAMEBUFFER_BLEND_FUNCTIONS)
		{
			if (blend_definitions[function] == NONE)
				blend_definitions[function] = tag_index;
		}
	}
	for (layer = 0; layer < NUMBER_OF_DECAL_LAYERS; layer++)
	{
		for (before = NONE; before < NUMBER_OF_SHADER_FRAMEBUFFER_BLEND_FUNCTIONS; before++)
		{
			if (before != NONE && blend_definitions[before] == NONE)
				continue;
			/* port: an alpha-tested run leaves stencil rejection enabled */
			rasterizer_set_stencil_mode(stencil_mode);
			rasterizer_decals_begin(layer);
			if (rasterizer_debug_options.drawing_mode == _rasterizer_drawing_mode_normal &&
				rasterizer_debug_options.draw_environment_decals)
			{
				for (blend = 0; blend < NUMBER_OF_SHADER_FRAMEBUFFER_BLEND_FUNCTIONS; blend++)
				{
					if (blend_definitions[blend] == NONE || blend == before)
						continue;
					if (before != NONE)
						rasterizer_decals_port_quad(blend_definitions[before]);
					rasterizer_decals_port_quad(blend_definitions[blend]);
				}
			}
			rasterizer_decals_end();
		}
	}
	/* (every definition's bitmap) */
	rasterizer_set_stencil_mode(stencil_mode); /* port: preserve this preparation context */
	rasterizer_decals_begin(_decal_layer_primary);
	tag_iterator_new(&iterator, DECAL_GROUP_TAG);
	while ((tag_index = tag_iterator_next(&iterator)) != NONE)
		rasterizer_decals_port_quad(tag_index);
	rasterizer_decals_end();

	return;
}
