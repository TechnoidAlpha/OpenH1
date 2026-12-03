/*
XGPU_VULKAN_LT_INDIRECT.C

The light-transport pass's indirect light and reflections from the dynamic
lights (xgpu_vulkan_lt_indirect.h; ~/dev/rt2-realtime-design.md sections
1.3 and 1.4), lt/e1.frag's kernel built with LT_INDIRECT (lt/indirect.glsl:
its modes there), drawn after the direct light (xgpu_vulkan_lt.c) each frame:

1. the bounce, at half resolution: a texel a 2x2 block, its pixel this
   frame's phase's (the four in turn), one cosine ray; at the hit, its albedo
   (the material record) times one shadow-rayed light there plus the radiance
   cache's indirect light (only dynamic light: the lightmap has the static
   bounce);
2. the reflections, at the guides' specular pixels: one GGX ray, its hit
   Halo's lightmap x albedo plus the same dynamic light, its distance kept;
3. the radiance cache (v2, lt/indirect_cache.glsl: a hashed world cache in
   a storage buffer, the hit set's binding 2, xgpu_vulkan_rt.c's
   xgpu_vulkan_rt_radiance_cache; its cells by place, a level by distance and
   the normal's face; SH L1 moments of the light arriving there, a static and
   a dynamic layer), drawn before the bounce each frame: CACHE_PATHS update
   paths add their samples into it with atomics, then each bucket's entries
   merge them (the resolve); every hit reads it (the bounce's, the
   reflections', the light grid's). Its draws write the buffer from their
   fragments (the device's fragment stores; the backend's barrier after a
   pass makes them visible to the passes after it). No warm-up: the cache
   converges a bounce a frame, each frame's work a normal frame's. A path
   (and a grid cell, 6.) out of every dynamic light's reach, known, is
   drawn in its turn only, a rotating share a frame (lt/indirect.glsl's
   rotation);
4. the bounce upsampled on each pixel's surface and added to the direct
   light's sample: the one diffuse signal the denoiser then takes ("denoise",
   its gradients still the direct light's alone: their previous samples are
   the direct's); or counted in its own history and summed with the direct
   mean (E2, accumulate);
6. the light grid (xgpu.h's XGPU_LT_GRID_*), every level, after the
   cache: each cell's point's light by a plane of a random normal there (its
   direct light and one bounce: lt/indirect.glsl's GRID), its moments counted
   as the bounce's history is (INDIRECT_BOUNCE_CAP), then laid out as the
   transparents and the forward receivers read it (GRID_COPY) and named in
   the occlusion's sets (xgpu_vulkan_lt_grid_set);
5. the reflections' hits' share counted (16 frames), and, after the
   diffuse's, the reflections through the denoiser's specular channel (or
   their own count: E2, accumulate); with the share, the right half of the
   light the surfaces read (xgpu_spirv.c's lt_reflection_texel), which their
   reflection stage takes in place of its cube map's texel where the rays
   met the scene.

Its passes are "LIGHT TRANSPORT" in debug.pass_times, as the pass's.
Render thread alone.
*/

#include "host.h"
#include "xgpu.h"
#include "xgpu_stream.h"
#include "xgpu_vulkan.h"
#include "xgpu_vulkan_denoise.h"
#include "xgpu_vulkan_lt.h"
#include "xgpu_vulkan_lt_indirect.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define INDIRECT_KIND 0xfc
/* (lt/e1.frag's flags, and lt/indirect.glsl's modes) */
#define INDIRECT_VISIBILITY 1
#define INDIRECT_RESET 2
#define INDIRECT_BOUNCE 4096
#define INDIRECT_SPECULAR_RAY 8192
#define INDIRECT_COMBINE 16384
#define INDIRECT_SUM 32768
#define INDIRECT_SPEC_HISTORY 65536
#define INDIRECT_CACHE_RESOLVE 131072
#define INDIRECT_SPEC_FINAL 262144
#define INDIRECT_ACCUMULATE 524288
#define INDIRECT_ONLY 1048576
#define INDIRECT_COVERAGE 2097152
#define INDIRECT_CACHE_ON 4194304
#define INDIRECT_CACHE_UPDATE 33554432
#define INDIRECT_CACHE_CLEAR 536870912
/* (with INDIRECT_RESET: the kept half put back) */
#define INDIRECT_CACHE_KEEP 1073741824
#define INDIRECT_BOUNCE_HISTORY 8388608
/* (with SPECULAR_RAY, HALO_LT_SHINE_VIEW=1, checking: the lights' shine
alone, no ray: lt/indirect.glsl's SHINE_ONLY) */
#define INDIRECT_SHINE_ONLY 16777216
/* (with SPECULAR_RAY: the glass layer's mirror rays, at a forward glass
draw: lt/indirect.glsl's GLASS, xgpu_vulkan_lt_indirect_glass) */
#define INDIRECT_GLASS 256
/* (with SPECULAR_RAY: every lobe GGX-sampled, one ray a pixel, at every
roughness: the raw mode's, DLSS Ray Reconstruction's, which keeps no
history of ours; lt/indirect.glsl's SAMPLED) */
#define INDIRECT_SAMPLED 1024
/* (with SPECULAR_RAY or CACHE_UPDATE: the material pass's diffuse and
specular albedos bound in texture slots 1 and 5, frame->materials: the
pixel's own surface's read there, not traced again; lt/indirect.glsl's
MATERIALS) */
#define INDIRECT_MATERIALS 2048
/* forward glass's draw (xgpu_vulkan_lt_indirect_glass): its flags, and its
target's format (xgpu_vulkan_stream.c's glass.light) */
#define INDIRECT_GLASS_FLAGS (INDIRECT_SPECULAR_RAY | INDIRECT_GLASS)
#define INDIRECT_GLASS_FORMAT XGPU_VULKAN_FORMAT_RGBA16F
/* (the denoisers' guides, the bounce's and the reflections' extra outputs:
lt/e1.frag's GUIDES, xgpu_vulkan_lt.h) */
#define INDIRECT_GUIDES 268435456
/* the light grid's cells and its layout for the surfaces (lt/indirect.glsl's
GRID, GRID_COPY) */
#define INDIRECT_GRID 67108864
#define INDIRECT_GRID_COPY 134217728
/* the light tree's draws (lt/light_tree.glsl's TREE_*: indirect[3].x) */
#define INDIRECT_TREE 64
/* ReSTIR GI, the bounce for DLSS Ray Reconstruction (lt/indirect.glsl's
RESTIR): with BOUNCE each pixel's reservoir (its new sample and its
history), with COMBINE the spatial reuse and the pixel's estimate */
#define INDIRECT_RESTIR 32
#define INDIRECT_TREE_HEAD 0u
#define INDIRECT_TREE_LEAVES 3u
#define INDIRECT_TREE_MATERIALS 5u
/* (a visibility test's rays: lt/light_tree.glsl's TREE_RAYS) */
#define INDIRECT_TREE_RAYS 6u
/* (the leaves' alias table: the powers' scan's steps, the split's steps and
the buckets, lt/light_tree.glsl's TREE_SCAN, TREE_SPLIT and TREE_ALIAS) */
#define INDIRECT_TREE_SCAN 7u
#define INDIRECT_TREE_SPLIT 8u
#define INDIRECT_TREE_ALIAS 11u
/* (each leaf's triangle evaluated once, before the materials' sums and
the leaves read it: lt/light_tree.glsl's TREE_EMIT) */
#define INDIRECT_TREE_EMIT 9u
/* (each material's animated values as its leaves were made from them, after
the leaves: lt/light_tree.glsl's TREE_KEEP; and with a draw's mode, every
leaf made again, none kept: TREE_ALL) */
#define INDIRECT_TREE_KEEP 10u
#define INDIRECT_TREE_ALL 256u
/* (the tree's header's words, a node's, the draws' texels a row:
lt/light_tree.glsl's TREE_HEADER, TREE_NODE_WORDS, TREE_WIDTH) */
#define INDIRECT_TREE_HEADER 64u
#define INDIRECT_TREE_NODE_WORDS 16u
#define INDIRECT_TREE_WIDTH 1024u
/* where its parameters are in the uniforms (lt/e1.frag's indirect[4]) */
#define INDIRECT_PARAMS_OFFSET 1536
/* the light store's draws (lt/store.glsl, its own kernel: indirect_store_frame).
Its flag (16: free in the indirect kernel's flags), its draws' width
(lt/store.glsl's STORE_SIDE) and most rows (a draw's texels at most), its
modes (parameters[3].w: STORE_*), the most texels it holds (each 96 bytes,
twice with its kept half where the replay wants checkpoints: 384 MB), the
samples each texel takes as the map loads (each frame every texel one, so
many frames; the estimate's error then about one in 16 of the light
where its samples vary as much as the light itself, ~/dev/rt2-live-bake-design.md section 2), and its
refinement after them: a load frame's samples spread over as many frames
as the load took (texels / INDIRECT_STORE_LOAD a frame: each texel one
more sample in each such span) */
#define INDIRECT_STORE 16
/* (with CACHE_UPDATE: the update's paths the light store's kernel takes,
the surface paths from the still world's pixels, their hits' static light
the store's: lt/indirect.glsl's STORE_PATHS, a kernel of its own; 8 free
in the indirect kernel's flags) */
#define INDIRECT_CACHE_PATHS 8
/* (with BOUNCE, SPECULAR_RAY or GRID: the part's kernel that reads the light
store, its hits tagged with its triangle (lt/indirect.glsl's STORE_READ),
where the store is on; 4 free in the indirect kernel's flags) */
#define INDIRECT_STORE_READ 4
#define INDIRECT_STORE_SIDE 1024u
#define INDIRECT_STORE_ROWS 256u
#define INDIRECT_STORE_REFINE 0u
#define INDIRECT_STORE_CLEAR 1u
#define INDIRECT_STORE_KEEP 2u
#define INDIRECT_STORE_PUT 3u
#define INDIRECT_STORE_GATHER_CLEAR 4u
#define INDIRECT_STORE_TEXELS (1u << 21)
#define INDIRECT_STORE_LOAD 256u
/* the radiance cache (lt/indirect_cache.glsl's layout, which the harness
test tools/test_rt2_cache_layout.py holds the two to): its buckets, entries
a bucket, words an entry; the update's paths (a draw of
INDIRECT_CACHE_PATH_SIDE squared texels) and the resolve's draw (a texel a
bucket, INDIRECT_CACHE_PATH_SIDE wide) */
#define INDIRECT_CACHE_BUCKETS 32768u
#define INDIRECT_CACHE_BUCKET 8u
#define INDIRECT_CACHE_ENTRY_WORDS 72u
#define INDIRECT_CACHE_PATH_SIDE 256
#define INDIRECT_CACHE_WORDS (INDIRECT_CACHE_BUCKETS + INDIRECT_CACHE_BUCKETS * INDIRECT_CACHE_BUCKET * \
	(1u + INDIRECT_CACHE_ENTRY_WORDS))
/* (twice: the second half the workbench's checkpoint's copy, 153 MB in all) */
#define INDIRECT_CACHE_BYTES ((uint64_t)INDIRECT_CACHE_WORDS * 4u * 2u)
/* the hits' share's history (frames); the bounce's own ahead of the
denoiser ("denoise": its noise counted down before it joins the direct
light's sample, which the denoiser's gradients then follow) */
#define INDIRECT_COVERAGE_CAP 16
#define INDIRECT_BOUNCE_CAP 32
/* a level lit live: the bounce is the sky's light, which stays: a longer
history (a light that comes or goes starts it again by the light-id hash
all the same, lt/indirect.glsl) */
#define INDIRECT_BOUNCE_CAP_LIVE 128

_Static_assert(INDIRECT_PARAMS_OFFSET + 96 <= 192 * 16, "the parameters within the uniforms");

/* the kernel's parts (lt/indirect.glsl's LT_PART_*, tools/vulkan_lt_shaders.py's
e1_indirect_<part>.frag): each mode that light hits its own kernel, the rest
e1_indirect.frag */
enum
{
	INDIRECT_PART_GRID,
	INDIRECT_PART_BOUNCE,
	INDIRECT_PART_SPECULAR,
	INDIRECT_PART_CACHE,
	INDIRECT_PART_STORE,
	INDIRECT_PART_CACHE_PATHS,
	INDIRECT_PART_CACHE_SPLIT,
	INDIRECT_PARTS
};

static struct
{
	int settings_read, indirect, reflections, cache, only, made, failed, said, shine_only, grid, restir;
	/* the light store (indirect_store_frame): whether the hits read it
	(HALO_LT_STORE=1; off: not made), the most texels it is made for, its
	making (xgpu_vulkan_rt_store's number), the full passes made since
	(the map's load: INDIRECT_STORE_LOAD of them), the next texel refined,
	its draws' targets (in turn, as the cache's), and the workbench's
	checkpoint (its kept half holds the store as it was: store_kept; a
	copy into it or back asked: store_keep, store_put) */
	int store_shown;
	uint32_t store_most, store_passes, store_next;
	uint64_t store_made;
	struct xgpu_vulkan_image *store_targets[2];
	int store_kept, store_keep, store_put, store_turn;
	/* (said once that the samples wait for the sky map) */
	int store_waited;
	/* (this frame's store shown and the cache's: the update's still-world
	surface paths the store's kernel's, INDIRECT_DRAW_CACHE_PATHS) */
	int store_live;
	unsigned generation;
	VkShaderModule vertex, fragment;
	/* the modes that light hits, a kernel each (lt/indirect.glsl's LT_PART_*:
	indirect_kernel's) */
	VkShaderModule parts[INDIRECT_PARTS];
	/* ... with the old samplers at their hits (LT_HIT_OLD: lt/di.glsl's
	di_hit_on, known when a part is built), drawn where this frame's hits
	are theirs (hits_old: HALO_LT_DI=old, comparing), never launched */
	VkShaderModule parts_old[INDIRECT_PARTS];
	int hits_old;
	/* the parts' kernels as ray-tracing pipelines' raygen shaders, where
	the device has them (lt/indirect.glsl's LT_RAYGEN, xgpu_vulkan_trace;
	none elsewhere: the part a draw, as before): indirect_launch */
	VkShaderModule raygens[INDIRECT_PARTS];
	/* the grid's work-list kernels (lt/indirect.glsl's LT_GRID_MARK and
	LT_GRID_LIST: indirect_grid_listed), where the device has raygen kernels;
	grid_listed: HALO_LT_GRID_LIST=0 (checking, measuring) launches it whole */
	VkShaderModule grid_mark, grid_list;
	/* (its list kernel reading the light store: the STORE_READ grid's) */
	VkShaderModule grid_list_store;
	int grid_listed;
	/* (the bounce's, the reflections' and the grid's kernels that read the
	light store, drawn and launched: INDIRECT_STORE_READ) */
	VkShaderModule store_parts[INDIRECT_PARTS], store_raygens[INDIRECT_PARTS];
	/* (ReSTIR GI's combine where the store is on: the pixels the bounce
	lit from its gather layer as it wrote them, lt/indirect.glsl's
	STORE_COMBINE) */
	VkShaderModule combine_store;
	VkSampler sampler;
	/* the draws' pipelines' common part (indirect_pipeline's) */
	struct xgpu_vulkan_pipeline_description base;
	/* the bounce (half resolution), the diffuse signal (the direct and the
	indirect), the indirect's histories (E2, accumulate), the reflections'
	samples, their hits' shares' histories, their radiance's (E2,
	accumulate); the cache in turn; the dump's */
	struct xgpu_vulkan_image *bounce, *total, *histories[2], *specular_raw, *coverage[2], *specular_histories[2];
	/* the cache's draws' targets (nothing is written to them: two, so
	that two of its draws in turn are never one pass); the dump's */
	struct xgpu_vulkan_image *cache_targets[2], *dump;
	/* (the fold's) the bounce's half-resolution histories in turn, the
	bounce pass's second output: the one the denoiser reads this frame */
	struct xgpu_vulkan_image *bounce_histories[2], *bounce_history;
	int bounce_history_valid;
	/* ReSTIR GI's reservoirs (the raw mode's, DLSS Ray Reconstruction's:
	the lighting's resolution, RGBA32F, a pixel's two texels), in turn with
	current: the one drawn this frame the next one's history */
	struct xgpu_vulkan_image *restir_a[2], *restir_b[2];
	int restir_valid;
	int current, cache_valid, cache_had;
	/* the workbench's checkpoint: the kept half holds the cache as it was
	(cache_kept), a copy into it or back asked for the next draw */
	int cache_kept, cache_keep, cache_put;
	/* the open-air clipmap (indirect_air, lt/indirect_cache.glsl's
	cache_air): its stamp (a frame's, never one used before: never started
	again, not by a reload nor a checkpoint put back; 0 none), its buffer's
	making and bytes, the making its stamps were last cleared in (its words
	undefined till then), whether this frame's resolve wrote it */
	uint32_t air_stamp;
	uint64_t air_made, air_bytes, air_cleared;
	int air_drawn;
	unsigned long frames;
	/* this frame's bounce's phase, and whether it was drawn (the fold's) */
	int phase, bounced;
	/* this frame's reflections' radiance (their samples, their count); the
	light the surfaces read (HALO_LT_SPECULAR_DUMP=final's) */
	struct xgpu_vulkan_image *specular_light, *final;
	/* the light grid: its cells' e0 and e1 this frame (GRID's two outputs),
	the surfaces' layout of them in turn (GRID_COPY: the last one's the
	history), whether that one is had */
	struct xgpu_vulkan_image *grid_e0, *grid_e1, *grids[2];
	int grid_current, grid_valid, grid_said;
	/* the window's fog as the game gave it (xgpu_vulkan_lt_fog_given: its
	fog constants, its fogs' colours as 8-bit r, g, b and whether they were
	seen yet), which the grid's layout integrates (lt/fog.glsl) */
	float fog_constants[4][4];
	uint32_t fog_colours[2];
	int fog_colours_known, fog_said;
	/* (the game's FOG record: the fog as lt/fog.glsl holds it, and whether
	the stream sends it) */
	float fog_recorded[3][4];
	int fog_record;
	/* (the open-air e0 of the sky's own lights, the fog colour's reference
	light: xgpu_vulkan_lt_fog_sky; w whether the fog's atmosphere is
	dominant: xgpu_vulkan_lt_fog_eye_share) */
	float fog_sky[4];
	float fog_dominant;
	/* (the fog screen's depth ramp: xgpu_vulkan_lt_fog_screen_ramp) */
	float fog_screen[4];
	/* the denoisers' guides (xgpu_vulkan_lt.h; xgpu_vulkan_lt_indirect.h's
	order: the bounce's, the reflections' direct and indirect), the ones
	this frame drew */
	struct xgpu_vulkan_image *guides[XGPU_VULKAN_LT_INDIRECT_GUIDES];
	uint32_t guides_valid;
	/* (a 1x1 RGBA32Uint of zeros: the uint slots' stand-in, lt/e1.frag's
	inputs, previous_inputs and guides, where a mode binds none: a float
	image there is an unsigned sampler's undefined read) */
	struct xgpu_vulkan_image *uint_stand_in;
	/* the light tree (indirect_light_tree): its draws' targets in turn, the
	emitters' list it was built from (its generation; 0 none), the kernels'
	generation and the buffer's bytes it was built in, the buffer's making
	and the textures' stamp its leaves were made with, and whether a draw of
	its last making was not drawn (every leaf made again at the next) */
	struct xgpu_vulkan_image *tree_targets[2];
	uint64_t tree_made;
	int tree_redo;
	/* (the visibility tests' rays' draws' targets, in turn: no two in a
	row one pass, xgpu_vulkan_lt_indirect_rays) */
	struct xgpu_vulkan_image *ray_targets[2];
	int ray_turn;
	int tree_turn;
	uint32_t tree_generation, tree_kernels;
	uint64_t tree_bytes;
	/* this frame's light transport as the glass draws after it read it
	(xgpu_vulkan_lt_indirect_glass): its frame, its pass and parameters
	kept (the pass's own are gone by the walk), and whether it is this
	frame's (the reflections drawn: cleared as the next frame's begins) */
	struct xgpu_vulkan_lt_indirect_frame kept;
	struct xgpu_world_ao_pass kept_pass;
	unsigned char kept_params[1536 - 1024];
	int kept_valid;
} indirect;

/* the stand-in for an unsigned slot left empty (NULL if it cannot be made) */
static struct xgpu_vulkan_image *indirect_uint_stand_in(void)
{
	static const uint32_t zeros[4] = { 0u, 0u, 0u, 0u };
	struct xgpu_vulkan_image_description description;

	if (indirect.uint_stand_in)
		return indirect.uint_stand_in;
	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.format = XGPU_VULKAN_FORMAT_RGBA32_UINT;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COPIED;
	description.width = 1;
	description.height = 1;
	description.depth_or_layers = 1;
	description.levels = 1;
	indirect.uint_stand_in = xgpu_vulkan_image_create(&description);
	if (indirect.uint_stand_in)
		xgpu_vulkan_image_upload(indirect.uint_stand_in, 0, 0, 0, 0, 0, 1, 1, 1, zeros, 16, 16);
	return indirect.uint_stand_in;
}

static void indirect_settings(void)
{
	const char *given;

	if (indirect.settings_read == (int)xgpu_vulkan_lt_settings_generation())
		return;
	indirect.settings_read = (int)xgpu_vulkan_lt_settings_generation();
	given = getenv("HALO_LT_INDIRECT");
	indirect.indirect = !given || strcmp(given, "0");
	indirect.only = given && !strcmp(given, "only");
	indirect.cache = !given || strcmp(given, "nocache");
	given = getenv("HALO_LT_SPECULAR");
	indirect.reflections = indirect.indirect && (!given || strcmp(given, "0"));
	indirect.shine_only = getenv("HALO_LT_SHINE_VIEW") && atoi(getenv("HALO_LT_SHINE_VIEW")) == 1;
	/* (HALO_LT_GRID=0, checking and measuring: no light grid, the
	transparents as the game draws them) */
	given = getenv("HALO_LT_GRID");
	indirect.grid = !given || strcmp(given, "0");
	/* (HALO_LT_RESTIR=0, checking: the raw mode's bounce the half
	resolution's blocks, upsampled, as the denoiser's fold has it) */
	given = getenv("HALO_LT_RESTIR");
	indirect.restir = !given || strcmp(given, "0");
	/* (HALO_LT_GRID_LIST=0, checking and measuring: the grid's cells
	launched whole, not sorted into work lists: indirect_grid_listed) */
	given = getenv("HALO_LT_GRID_LIST");
	indirect.grid_listed = !given || strcmp(given, "0");
	/* (HALO_LT_STORE=1: the light store, made and read; off until its
	picture's follow-ups are done (its PR's list): the hits read the
	radiance cache alone, as before it. =<n> above 1: a store of at most n
	texels, measuring its density, else INDIRECT_STORE_TEXELS) */
	given = getenv("HALO_LT_STORE");
	indirect.store_shown = given && atoi(given) > 0;
	indirect.store_most = given && atoi(given) > 1 ? (uint32_t)atoi(given) : INDIRECT_STORE_TEXELS;
	if (getenv("HALO_LT_INDIRECT") || getenv("HALO_LT_SPECULAR"))
		host_logf(HOST_LOG_WARN, "vulkan: light transport: indirect %d (only %d, cache %d), reflections %d (checking)",
			indirect.indirect, indirect.only, indirect.cache, indirect.reflections);
}

int xgpu_vulkan_lt_indirect_images(struct xgpu_vulkan_lt_image *out, int most)
{
	struct xgpu_vulkan_lt_image mine[] = { { "bounce", &indirect.bounce }, { "total", &indirect.total },
		{ "histories0", &indirect.histories[0] }, { "histories1", &indirect.histories[1] },
		{ "specular_raw", &indirect.specular_raw }, { "coverage0", &indirect.coverage[0] },
		{ "coverage1", &indirect.coverage[1] }, { "specular_histories0", &indirect.specular_histories[0] },
		{ "specular_histories1", &indirect.specular_histories[1] }, { "bounce_histories0", &indirect.bounce_histories[0] },
		{ "bounce_histories1", &indirect.bounce_histories[1] }, { "grid_e0", &indirect.grid_e0 },
		{ "grid_e1", &indirect.grid_e1 }, { "grids0", &indirect.grids[0] }, { "grids1", &indirect.grids[1] },
		{ "restir_a0", &indirect.restir_a[0] }, { "restir_a1", &indirect.restir_a[1] },
		{ "restir_b0", &indirect.restir_b[0] }, { "restir_b1", &indirect.restir_b[1] } };
	int count = 0, index;

	for (index = 0; index < (int)(sizeof(mine) / sizeof(mine[0])) && count < most; index++)
		out[count++] = mine[index];
	return count;
}

/* the bounce's CPU history (what a reload begins again): its turns, its
count, whether the cache and the bounce's history are had */
struct indirect_history
{
	int current, cache_valid, bounce_history_valid, grid_current, grid_valid, restir_valid;
	unsigned long frames;
	/* (the light store's: its making, full passes and next texel) */
	uint64_t store_made;
	uint32_t store_passes, store_next;
};

size_t xgpu_vulkan_lt_indirect_history(void *blob, int restore)
{
	struct indirect_history *history = blob;

	if (!history)
		return sizeof(*history);
	if (restore)
	{
		indirect.current = history->current;
		/* (the cache put back from the buffer's kept half at the next draw;
		none kept: started again) */
		indirect.cache_valid = history->cache_valid && indirect.cache_kept;
		indirect.cache_put = indirect.cache_valid;
		indirect.cache_keep = 0;
		indirect.bounce_history_valid = history->bounce_history_valid;
		indirect.restir_valid = history->restir_valid;
		indirect.grid_current = history->grid_current;
		indirect.grid_valid = history->grid_valid;
		indirect.frames = history->frames;
		/* (the light store put back from its kept half at the next frame,
		where it is that store's) */
		indirect.store_put = indirect.store_kept && history->store_made == indirect.store_made;
		indirect.store_keep = 0;
		if (indirect.store_put)
		{
			indirect.store_passes = history->store_passes;
			indirect.store_next = history->store_next;
		}
		/* (this frame's, made again by its draw) */
		indirect.bounce_history = indirect.specular_light = indirect.final = NULL;
		indirect.phase = indirect.bounced = 0;
	}
	else
	{
		history->current = indirect.current;
		history->cache_valid = indirect.cache_valid;
		/* (the cache copied into the buffer's kept half at the next draw,
		before that frame's own work: the state the history is of) */
		indirect.cache_keep = indirect.cache_valid;
		indirect.cache_put = 0;
		history->bounce_history_valid = indirect.bounce_history_valid;
		history->restir_valid = indirect.restir_valid;
		history->grid_current = indirect.grid_current;
		history->grid_valid = indirect.grid_valid;
		history->frames = indirect.frames;
		/* (the light store copied into its kept half at the next frame) */
		history->store_made = indirect.store_made;
		history->store_passes = indirect.store_passes;
		history->store_next = indirect.store_next;
		indirect.store_keep = indirect.store_made != 0;
		indirect.store_put = 0;
	}
	return sizeof(*history);
}

int xgpu_vulkan_lt_indirect_on(void)
{
	indirect_settings();
	return indirect.indirect;
}

static int indirect_shaders(void);

/* the kernel a draw's flags' mode draws with: lt/indirect.glsl's main tests
the modes in this order, and each that light hits is its own part's kernel
(LT_PART_*), the rest e1_indirect.frag's */
/* the part a draw's flags take (INDIRECT_PARTS: none, e1_indirect.frag's):
indirect_kernel's order */
static int indirect_part(int flags)
{
	if (flags & INDIRECT_STORE)
		return INDIRECT_PART_STORE;
	if (flags & INDIRECT_TREE)
		return INDIRECT_PARTS;
	if (flags & INDIRECT_GRID)
		return INDIRECT_PART_GRID;
	if (flags & INDIRECT_GRID_COPY)
		return INDIRECT_PARTS;
	if (flags & INDIRECT_BOUNCE)
		return INDIRECT_PART_BOUNCE;
	if (flags & INDIRECT_SPECULAR_RAY)
		return INDIRECT_PART_SPECULAR;
	if (flags & (INDIRECT_SPEC_FINAL | INDIRECT_SUM))
		return INDIRECT_PARTS;
	if (flags & INDIRECT_CACHE_UPDATE)
		return (flags & INDIRECT_CACHE_PATHS) ? INDIRECT_PART_CACHE_PATHS : (flags & INDIRECT_STORE_READ) ?
			INDIRECT_PART_CACHE_SPLIT : INDIRECT_PART_CACHE;
	return INDIRECT_PARTS;
}

static VkShaderModule indirect_kernel(int flags)
{
	int part = indirect_part(flags);

	if (part == INDIRECT_PARTS)
		return (flags & INDIRECT_STORE_READ) && (flags & INDIRECT_COMBINE) && (flags & INDIRECT_RESTIR) ?
			indirect.combine_store : indirect.fragment;
	/* (HALO_LT_DI=old, comparing: the plain parts' old kernels; the light
	store's paths draw nothing then, lt/indirect.glsl's stored_paths) */
	if (indirect.hits_old)
		return part == INDIRECT_PART_CACHE_SPLIT ? indirect.parts_old[INDIRECT_PART_CACHE] :
			part <= INDIRECT_PART_CACHE ? indirect.parts_old[part] : indirect.parts[part];
	/* (the parts reading the light store, where it is on: STORE_READ's) */
	return (flags & INDIRECT_STORE_READ) && part < INDIRECT_PART_CACHE ? indirect.store_parts[part] :
		indirect.parts[part];
}

/* the pipeline of a draw: its flags' kernel into a target of format, with
the outputs its flags draw past the first: the second (the grid's e1, the
fold's bounce history, else the bounce's guide; the reflections' direct
guide) and the third (the fold's bounce guide after its history; the
reflections' indirect guide). Every draw's pipeline is this, so that the
map's preparation makes the frame's from the draws' own flags
(indirect_draw_flags) */
static struct xgpu_vulkan_pipeline_description indirect_pipeline(int flags, uint8_t format)
{
	struct xgpu_vulkan_pipeline_description described = indirect.base;
	int guides = (flags & INDIRECT_GUIDES) != 0;

	described.pixel_shader = indirect_kernel(flags);
	described.color_format = format;
	if ((flags & INDIRECT_GRID) || ((flags & INDIRECT_BOUNCE) && (flags & (INDIRECT_BOUNCE_HISTORY | INDIRECT_RESTIR))))
		described.motion_format = XGPU_VULKAN_FORMAT_RGBA32F;
	else if (guides && (flags & INDIRECT_COMBINE) && (flags & INDIRECT_RESTIR))
		described.motion_format = XGPU_VULKAN_FORMAT_RGBA16F;
	else if (guides && (flags & (INDIRECT_BOUNCE | INDIRECT_SPECULAR_RAY)))
		described.motion_format = XGPU_VULKAN_FORMAT_RGBA16F;
	if (described.motion_format)
		described.motion_mask = 15;
	if (guides && (((flags & INDIRECT_BOUNCE) && (flags & INDIRECT_BOUNCE_HISTORY)) ||
		(flags & INDIRECT_SPECULAR_RAY)))
		described.extra_formats[0] = XGPU_VULKAN_FORMAT_RGBA16F;
	return described;
}

/* whether a draw's pipeline (its flags' into a target of format) is made
(and asked for where it is not) */
static int indirect_ready(int flags, uint8_t format)
{
	struct xgpu_vulkan_pipeline_description described = indirect_pipeline(flags, format);

	return xgpu_vulkan_pipeline_ready(&described) != VK_NULL_HANDLE;
}

/* a frame's draws (xgpu_vulkan_lt_indirect_draw's and _final's, in order) */
enum
{
	INDIRECT_DRAW_CACHE_KEEP,
	INDIRECT_DRAW_CACHE_CLEAR,
	INDIRECT_DRAW_CACHE_UPDATE,
	INDIRECT_DRAW_CACHE_PATHS,
	INDIRECT_DRAW_CACHE_RESOLVE,
	INDIRECT_DRAW_STORE,
	INDIRECT_DRAW_TREE,
	INDIRECT_DRAW_BOUNCE,
	INDIRECT_DRAW_SPECULAR,
	INDIRECT_DRAW_GRID,
	INDIRECT_DRAW_GRID_COPY,
	INDIRECT_DRAW_COMBINE_COUNTED,
	INDIRECT_DRAW_SUM,
	INDIRECT_DRAW_COMBINE,
	INDIRECT_DRAW_COVERAGE,
	INDIRECT_DRAW_SPECULAR_HISTORY,
	INDIRECT_DRAW_SPECULAR_FINAL,
	INDIRECT_DRAWS
};

/* what of a frame chooses its draws' pipelines: the mode's fold and counts,
whether the guides are drawn, and the settings and device's parts */
struct indirect_shape
{
	int fold, accumulate, counted, guides, reflections, grid, cache, tree, restir, sampled, store;
};

static struct indirect_shape indirect_shape_of(int mode, int fold, int guides)
{
	struct xgpu_vulkan_capabilities capabilities;
	struct indirect_shape shape;

	xgpu_vulkan_capabilities(&capabilities);
	shape.fold = fold;
	shape.accumulate = mode == XGPU_VULKAN_LT_E2 || mode == XGPU_VULKAN_LT_ACCUMULATE;
	/* (folded: the denoiser counts the bounce in its one temporal stage) */
	shape.counted = shape.accumulate || (mode == XGPU_VULKAN_LT_DENOISE && !fold);
	shape.guides = guides;
	shape.reflections = indirect.reflections;
	shape.grid = indirect.grid;
	shape.cache = indirect.cache && capabilities.fragment_stores;
	shape.tree = capabilities.fragment_stores;
	/* (the light store's draws write it from their fragments) */
	shape.store = capabilities.fragment_stores && indirect.store_shown;
	/* (ReSTIR GI: the raw mode's bounce, DLSS Ray Reconstruction's) */
	shape.restir = !fold && !shape.counted && indirect.restir;
	/* (the raw mode's reflections, DLSS Ray Reconstruction's: each pixel's
	lobe sampled, no history of ours) */
	shape.sampled = !fold && !shape.counted;
	return shape;
}

/* a draw's flags that choose its pipeline (its mode, the guides, the
bounce's history: the draw adds the rest), the format of its target where
format is given, and whether a frame of shape draws it: the one place both
the draws and the map's preparation (xgpu_vulkan_lt_indirect_prepare) take
them from */
static int indirect_draw_flags(int draw, const struct indirect_shape *shape, uint8_t *format, int *drawn)
{
	int flags = 0, wide = 0, on = 1;

	switch (draw)
	{
	case INDIRECT_DRAW_CACHE_KEEP:
		flags = INDIRECT_CACHE_KEEP;
		on = shape->cache;
		break;
	case INDIRECT_DRAW_CACHE_CLEAR:
		flags = INDIRECT_CACHE_CLEAR;
		on = shape->cache;
		break;
	case INDIRECT_DRAW_CACHE_UPDATE:
		/* (where the store is on, the kernel that leaves its paths to the
		store's: STORE_SPLIT) */
		flags = INDIRECT_CACHE_UPDATE | (shape->store ? INDIRECT_STORE_READ : 0);
		on = shape->cache;
		break;
	case INDIRECT_DRAW_CACHE_PATHS:
		flags = INDIRECT_CACHE_UPDATE | INDIRECT_CACHE_PATHS;
		on = shape->cache && shape->store;
		break;
	case INDIRECT_DRAW_CACHE_RESOLVE:
		flags = INDIRECT_CACHE_RESOLVE;
		on = shape->cache;
		break;
	case INDIRECT_DRAW_STORE:
		flags = INDIRECT_STORE;
		on = shape->store;
		break;
	case INDIRECT_DRAW_TREE:
		flags = INDIRECT_TREE;
		on = shape->tree;
		break;
	case INDIRECT_DRAW_BOUNCE:
		flags = (shape->restir ? INDIRECT_BOUNCE | INDIRECT_RESTIR : INDIRECT_BOUNCE |
			(shape->fold ? INDIRECT_BOUNCE_HISTORY : 0) | (shape->guides ? INDIRECT_GUIDES : 0)) |
			(shape->store ? INDIRECT_STORE_READ : 0);
		wide = 1;
		break;
	case INDIRECT_DRAW_SPECULAR:
		flags = INDIRECT_SPECULAR_RAY | (shape->guides ? INDIRECT_GUIDES : 0) | (shape->sampled ? INDIRECT_SAMPLED : 0) |
			(shape->store ? INDIRECT_STORE_READ : 0);
		on = shape->reflections;
		break;
	case INDIRECT_DRAW_GRID:
		flags = INDIRECT_GRID | (shape->store ? INDIRECT_STORE_READ : 0);
		wide = 1;
		on = shape->grid;
		break;
	case INDIRECT_DRAW_GRID_COPY:
		flags = INDIRECT_GRID_COPY;
		wide = 1;
		on = shape->grid;
		break;
	case INDIRECT_DRAW_COMBINE_COUNTED:
		flags = INDIRECT_COMBINE | INDIRECT_ACCUMULATE;
		wide = 1;
		on = !shape->fold && shape->counted;
		break;
	case INDIRECT_DRAW_SUM:
		flags = INDIRECT_SUM;
		wide = shape->accumulate;
		on = !shape->fold && shape->counted;
		break;
	case INDIRECT_DRAW_COMBINE:
		flags = INDIRECT_COMBINE | (shape->restir ? INDIRECT_RESTIR | (shape->guides ? INDIRECT_GUIDES : 0) |
			(shape->store ? INDIRECT_STORE_READ : 0) : 0);
		on = !shape->fold && !shape->counted;
		break;
	case INDIRECT_DRAW_COVERAGE:
		flags = INDIRECT_SPEC_HISTORY | INDIRECT_COVERAGE;
		on = shape->reflections;
		break;
	case INDIRECT_DRAW_SPECULAR_HISTORY:
		flags = INDIRECT_SPEC_HISTORY;
		wide = 1;
		on = shape->reflections && shape->accumulate;
		break;
	case INDIRECT_DRAW_SPECULAR_FINAL:
		/* (into the light the surfaces read, lt.final) */
		flags = INDIRECT_SPEC_FINAL;
		wide = 1;
		on = shape->reflections;
		break;
	}
	if (format)
		*format = wide ? XGPU_VULKAN_FORMAT_RGBA32F : XGPU_VULKAN_FORMAT_RGBA16F;
	if (drawn)
		*drawn = on;
	return flags;
}

/* whether every pipeline a frame of shape draws is made (and those that
are not asked for) */
static int indirect_shape_ready(const struct indirect_shape *shape)
{
	int draw, drawn, ready = 1;
	uint8_t format;

	for (draw = 0; draw < INDIRECT_DRAWS; draw++)
	{
		int flags = indirect_draw_flags(draw, shape, &format, &drawn);

		if (drawn)
			ready &= indirect_ready(flags, format);
	}
	return ready;
}

void xgpu_vulkan_lt_indirect_prepare(int mode, int fold)
{
	struct indirect_shape shape;
	int guides, draw, drawn;
	uint8_t format;

	if (!xgpu_vulkan_lt_indirect_on() || !indirect_shaders())
		return;
	/* (each draw's pipeline a frame of the mode draws, the guides' where
	they are on, and without them: a draw whose guides' images cannot be
	had is drawn so) */
	for (guides = xgpu_vulkan_lt_guides_on(); guides >= 0; guides--)
	{
		shape = indirect_shape_of(mode, fold, guides);
		for (draw = 0; draw < INDIRECT_DRAWS; draw++)
		{
			int flags = indirect_draw_flags(draw, &shape, &format, &drawn);

			if (drawn)
			{
				struct xgpu_vulkan_pipeline_description described = indirect_pipeline(flags, format);

				(void)xgpu_vulkan_pipeline_prepare(&described);
			}
		}
	}
	/* (forward glass's mirror rays, xgpu_vulkan_lt_indirect_glass: any
	frame may draw glass) */
	{
		struct xgpu_vulkan_pipeline_description described = indirect_pipeline(INDIRECT_GLASS_FLAGS,
			INDIRECT_GLASS_FORMAT);

		(void)xgpu_vulkan_pipeline_prepare(&described);
	}
}

static int indirect_shaders(void)
{
	struct xgpu_vulkan_sampler_description sampler;
	struct xgpu_vulkan_capabilities capabilities;
	unsigned generation = xgpu_vulkan_lt_kernels_generation();

	if (indirect.generation != generation)
	{
		/* (a reload: the kernels made again, the histories and the cache
		started again) */
		indirect.made = indirect.failed = indirect.cache_valid = indirect.bounce_history_valid = indirect.restir_valid = 0;
		indirect.grid_valid = indirect.grid_current = 0;
		xgpu_vulkan_lt_grid_set(NULL);
		indirect.current = 0;
		indirect.cache_keep = indirect.cache_put = 0;
		/* (the bounce's phase counted from the start again, and its images
made again, as the stream's first frames made them: a replay played from
its start again draws the game's frames, not what the last play left) */
		indirect.frames = 0;
		{
			struct xgpu_vulkan_image **made[] = { &indirect.bounce, &indirect.total, &indirect.histories[0],
				&indirect.histories[1], &indirect.specular_raw, &indirect.coverage[0], &indirect.coverage[1],
				&indirect.specular_histories[0], &indirect.specular_histories[1], &indirect.cache_targets[0],
				&indirect.cache_targets[1], &indirect.bounce_histories[0], &indirect.bounce_histories[1], &indirect.grid_e0,
				&indirect.grid_e1, &indirect.grids[0], &indirect.grids[1], &indirect.restir_a[0], &indirect.restir_a[1],
				&indirect.restir_b[0], &indirect.restir_b[1] };
			size_t index;

			for (index = 0; index < sizeof(made) / sizeof(made[0]); index++)
			{
				if (*made[index] && xgpu_vulkan_rt_bounce_bound(*made[index]))
					xgpu_vulkan_rt_bounce_set(NULL);
				xgpu_vulkan_image_destroy(*made[index]);
				*made[index] = NULL;
			}
			indirect.bounce_history = NULL;
		}
		indirect.phase = indirect.bounced = 0;
		indirect.specular_light = indirect.final = NULL;
		indirect.generation = generation;
	}
	if (indirect.made)
		return 1;
	if (indirect.failed)
		return 0;
	indirect.vertex = xgpu_vulkan_lt_kernel("e1.vert");
	indirect.fragment = xgpu_vulkan_lt_kernel("e1_indirect.frag");
	indirect.parts[INDIRECT_PART_GRID] = xgpu_vulkan_lt_kernel("e1_indirect_grid.frag");
	indirect.parts[INDIRECT_PART_BOUNCE] = xgpu_vulkan_lt_kernel("e1_indirect_bounce.frag");
	indirect.parts[INDIRECT_PART_SPECULAR] = xgpu_vulkan_lt_kernel("e1_indirect_specular.frag");
	/* (the cache's update by the device's float atomic adds where it has
	them: lt/indirect_cache.glsl's cache_add) */
	xgpu_vulkan_capabilities(&capabilities);
	indirect.parts[INDIRECT_PART_CACHE] = xgpu_vulkan_lt_kernel(capabilities.float_atomics ?
		"e1_indirect_cache_atomic.frag" : "e1_indirect_cache.frag");
	indirect.parts[INDIRECT_PART_STORE] = xgpu_vulkan_lt_kernel("e1_indirect_store.frag");
	indirect.store_parts[INDIRECT_PART_GRID] = xgpu_vulkan_lt_kernel("e1_indirect_grid_store.frag");
	indirect.store_parts[INDIRECT_PART_BOUNCE] = xgpu_vulkan_lt_kernel("e1_indirect_bounce_store.frag");
	indirect.store_parts[INDIRECT_PART_SPECULAR] = xgpu_vulkan_lt_kernel("e1_indirect_specular_store.frag");
	indirect.combine_store = xgpu_vulkan_lt_kernel("e1_indirect_combine_store.frag");
	indirect.parts[INDIRECT_PART_CACHE_PATHS] = xgpu_vulkan_lt_kernel(capabilities.float_atomics ?
		"e1_indirect_cache_paths_atomic.frag" : "e1_indirect_cache_paths.frag");
	indirect.parts[INDIRECT_PART_CACHE_SPLIT] = xgpu_vulkan_lt_kernel(capabilities.float_atomics ?
		"e1_indirect_cache_split_atomic.frag" : "e1_indirect_cache_split.frag");
	indirect.parts_old[INDIRECT_PART_GRID] = xgpu_vulkan_lt_kernel("e1_indirect_grid_old.frag");
	indirect.parts_old[INDIRECT_PART_BOUNCE] = xgpu_vulkan_lt_kernel("e1_indirect_bounce_old.frag");
	indirect.parts_old[INDIRECT_PART_SPECULAR] = xgpu_vulkan_lt_kernel("e1_indirect_specular_old.frag");
	indirect.parts_old[INDIRECT_PART_CACHE] = xgpu_vulkan_lt_kernel("e1_indirect_cache_old.frag");
	/* (the parts launched as raygen kernels where the device has them: the
	bounce, its threads reordered, the reflections and the grid; the cache's
	update stays a draw, as launched it hangs the 4090 (Xid 109) without the
	reorder and is slower with it, 2.87 against 1.94 ms on b30) */
	if (capabilities.ray_reorder)
	{
		indirect.raygens[INDIRECT_PART_GRID] = xgpu_vulkan_lt_kernel("e1_indirect_grid.rgen");
		indirect.raygens[INDIRECT_PART_BOUNCE] = xgpu_vulkan_lt_kernel("e1_indirect_bounce.rgen");
		indirect.raygens[INDIRECT_PART_SPECULAR] = xgpu_vulkan_lt_kernel("e1_indirect_specular.rgen");
		indirect.grid_mark = xgpu_vulkan_lt_kernel("e1_indirect_grid_mark.rgen");
		indirect.grid_list = xgpu_vulkan_lt_kernel("e1_indirect_grid_list.rgen");
		indirect.grid_list_store = xgpu_vulkan_lt_kernel("e1_indirect_grid_store_list.rgen");
		indirect.store_raygens[INDIRECT_PART_GRID] = xgpu_vulkan_lt_kernel("e1_indirect_grid_store.rgen");
		indirect.store_raygens[INDIRECT_PART_BOUNCE] = xgpu_vulkan_lt_kernel("e1_indirect_bounce_store.rgen");
		indirect.store_raygens[INDIRECT_PART_SPECULAR] = xgpu_vulkan_lt_kernel("e1_indirect_specular_store.rgen");
	}
	if (!indirect.sampler)
	{
		memset(&sampler, 0, sizeof(sampler));
		sampler.minify = sampler.magnify = XGPU_VULKAN_FILTER_POINT;
		sampler.mip = XGPU_VULKAN_MIP_NONE;
		sampler.address[0] = sampler.address[1] = sampler.address[2] = XGPU_VULKAN_ADDRESS_CLAMP;
		sampler.anisotropy = 1;
		indirect.sampler = xgpu_vulkan_sampler(&sampler);
	}
	if (!indirect.vertex || !indirect.fragment || !indirect.parts[INDIRECT_PART_GRID] ||
		!indirect.parts[INDIRECT_PART_BOUNCE] || !indirect.parts[INDIRECT_PART_SPECULAR] ||
		!indirect.parts[INDIRECT_PART_CACHE] || !indirect.parts[INDIRECT_PART_STORE] ||
		!indirect.parts[INDIRECT_PART_CACHE_PATHS] || !indirect.parts[INDIRECT_PART_CACHE_SPLIT] ||
		!indirect.store_parts[INDIRECT_PART_GRID] ||
		!indirect.store_parts[INDIRECT_PART_BOUNCE] || !indirect.store_parts[INDIRECT_PART_SPECULAR] ||
		!indirect.combine_store || !indirect.parts_old[INDIRECT_PART_GRID] ||
		!indirect.parts_old[INDIRECT_PART_BOUNCE] || !indirect.parts_old[INDIRECT_PART_SPECULAR] ||
		!indirect.parts_old[INDIRECT_PART_CACHE] || !indirect.sampler)
	{
		host_logf(HOST_LOG_WARN, "vulkan: light transport: the indirect light's passes cannot be made");
		indirect.failed = 1;
		return 0;
	}
	memset(&indirect.base, 0, sizeof(indirect.base));
	indirect.base.vertex_shader = indirect.vertex;
	indirect.base.pixel_shader = indirect.fragment;
	indirect.base.primitive_class = XGPU_VULKAN_CLASS_TRIANGLES;
	indirect.base.color_mask = 15;
	indirect.base.samples = 1;
	indirect.made = 1;
	return 1;
}

static struct xgpu_vulkan_image *indirect_image_of(struct xgpu_vulkan_image *image, uint8_t format, uint32_t width,
	uint32_t height, uint8_t usage)
{
	struct xgpu_vulkan_image_description description;

	if (image && xgpu_vulkan_image_description(image)->width == width &&
		xgpu_vulkan_image_description(image)->height == height)
		return image;
	/* (never one the sets still name) */
	if (xgpu_vulkan_rt_bounce_bound(image))
		xgpu_vulkan_rt_bounce_set(NULL);
	if (xgpu_vulkan_lt_grid_bound(image))
		xgpu_vulkan_lt_grid_set(NULL);
	xgpu_vulkan_image_destroy(image);
	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.format = format;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_TARGET | usage;
	description.width = width;
	description.height = height;
	description.depth_or_layers = 1;
	description.levels = 1;
	return xgpu_vulkan_image_create(&description);
}

static struct xgpu_vulkan_image *indirect_image(struct xgpu_vulkan_image *image, uint8_t format, uint32_t width,
	uint32_t height)
{
	return indirect_image_of(image, format, width, height, 0);
}

/* ... one a part writes (its target, its second and third outputs):
written by its raygen kernel too, where the device has it (indirect_launch) */
static struct xgpu_vulkan_image *indirect_launch_image(struct xgpu_vulkan_image *image, uint8_t format, uint32_t width,
	uint32_t height)
{
	return indirect_image_of(image, format, width, height, XGPU_VULKAN_USAGE_STORAGE);
}

/* a draw's textures (its six slots: an empty one a stand-in) and uniforms
(the frame's pass and parameters, its flags, cap and the indirect
parameters): indirect_pass's, and the parts' raygen kernels'
(indirect_launch); its control words into control (four: an array
parameter is a pointer, so their size is said, not sizeof'd) */
static int indirect_inputs(const struct xgpu_vulkan_lt_indirect_frame *frame, int flags, int cap,
	struct xgpu_vulkan_image *const textures[6], const float parameters[4][4],
	struct xgpu_vulkan_texture drawn[XGPU_VULKAN_TEXTURES], struct xgpu_vulkan_range *uniforms,
	int32_t control[4])
{
	unsigned char *bytes;
	int stage;

	for (stage = 0; stage < 6; stage++)
	{
		/* (an empty slot: lt/e1.frag's unsigned ones (0 inputs, 2
		previous_inputs, 3 guides) a zero uint image, the float ones the
		table) */
		int unsigned_slot = stage == 0 || stage == 2 || stage == 3;

		drawn[stage].kind = XGPU_VULKAN_IMAGE_2D;
		drawn[stage].sampler = indirect.sampler;
		drawn[stage].image = textures[stage] ? textures[stage] : unsigned_slot && indirect_uint_stand_in() ?
			indirect_uint_stand_in() : frame->table;
	}
	bytes = xgpu_vulkan_upload(192 * 16, 256, uniforms);
	if (!bytes)
		return 0;
	memset(bytes, 0, 192 * 16);
	memcpy(bytes, frame->pass, sizeof(*frame->pass));
	memcpy(bytes + 1024, frame->params, frame->params_size);
	memcpy(control, bytes + 1024 + frame->control_offset, sizeof(int32_t) * 4);
	control[0] = cap;
	control[3] = (control[3] & INDIRECT_VISIBILITY) | flags | (indirect.cache && indirect.cache_valid ?
		INDIRECT_CACHE_ON : 0);
	memcpy(bytes + 1024 + frame->control_offset, control, sizeof(int32_t) * 4);
	memcpy(bytes + INDIRECT_PARAMS_OFFSET, parameters, sizeof(float) * 16);
	/* (lt/e1.frag's fog_sky: the fog colour's reference light, lt/fog.glsl's fog_step_scatter; w the
	atmosphere dominant, fog_eye_share) */
	memcpy(bytes + INDIRECT_PARAMS_OFFSET + 64, indirect.fog_sky, sizeof(indirect.fog_sky));
	/* (lt/e1.frag's fog_screen: the fog screen's depth ramp, lt/fog.glsl's fog_screen_ramp) */
	memcpy(bytes + INDIRECT_PARAMS_OFFSET + 80, indirect.fog_screen, sizeof(indirect.fog_screen));
	return 1;
}

/* one of the kernel's draws over rectangle of into: its mode's flags (the
direct light's shadow setting kept), the count's cap, its six textures (a
NULL slot the light table's), the indirect's parameters */
static int indirect_pass(struct xgpu_vulkan_image *into, const int32_t rectangle[4],
	const struct xgpu_vulkan_lt_indirect_frame *frame, int flags, int cap, struct xgpu_vulkan_image *const textures[6],
	const float parameters[4][4])
{
	struct xgpu_vulkan_pipeline_description described;
	struct xgpu_vulkan_dynamic_state dynamic;
	struct xgpu_vulkan_draw draw;
	int32_t control[4];
	int stage;

	memset(&draw, 0, sizeof(draw));
	/* (the draw's pipeline: its flags' into its target, indirect_pipeline) */
	described = indirect_pipeline(flags, xgpu_vulkan_image_description(into)->format);
	draw.pipeline = xgpu_vulkan_pipeline_ready(&described);
	if (!draw.pipeline)
		return 0;
	if (!indirect_inputs(frame, flags, cap, textures, parameters, draw.textures, &draw.uniforms, control))
		return 0;
	draw.constants = draw.uniforms;
	memset(&dynamic, 0, sizeof(dynamic));
	dynamic.viewport[0] = dynamic.scissor[0] = rectangle[0];
	dynamic.viewport[1] = dynamic.scissor[1] = rectangle[1];
	dynamic.viewport[2] = dynamic.scissor[2] = rectangle[2] - rectangle[0];
	dynamic.viewport[3] = dynamic.scissor[3] = rectangle[3] - rectangle[1];
	dynamic.depth_range[1] = 1.0f;
	draw.dynamic = &dynamic;
	draw.topology = XGPU_VULKAN_TOPOLOGY_TRIANGLES;
	draw.count = 3;
	draw.ambient_occlusion = 1;
	draw.dynamic_lights = 1;
	draw.kind[0] = INDIRECT_KIND;
	/* (HALO_VULKAN_DRAW_TIMES' sub-pass: the mode's lowest bit from BOUNCE's, 12 on) */
	for (stage = 12; stage < 26 && !(flags & (1 << stage)); stage++)
		;
	draw.kind[1] = (uint8_t)stage;
	/* (and the flags' high byte and low one, which tell apart the draws
	whose lowest bit is past 25: the grid's, the tree's, the cache's) */
	draw.kind[2] = (uint8_t)((unsigned)flags >> 24);
	draw.kind[3] = (uint8_t)flags;
	xgpu_vulkan_set_target_views(into, NULL, 0, 1);
	xgpu_vulkan_draw(&draw);
	xgpu_vulkan_lt_work_note(&described, rectangle, control);
	return 1;
}

/* a part's draw over rectangle of into (its flags' mode: the bounce, the
reflections, the grid), its second and third outputs
where its flags have them (indirect_pipeline's; else NULL): where the device
has ray-tracing pipelines, its raygen kernel (lt/indirect.glsl's LT_RAYGEN:
the same main, its outputs stored; the bounce's threads put in the order of
their rays' hits before the hits are shaded, LT_REORDER), else (and until
that kernel's pipeline is made) the draw as before. The same code is faster launched than drawn on
a 4090 (b30 1814: the bounce 2.76 ms drawn, 2.48 launched, 2.29 launched
and reordered; the grid and the reflections launched, the frame -0.8 ms;
the reorder slows those two) */
/* the grid's launch (work, its rectangle's) as work lists, where the device
has them (xgpu_vulkan_trace_lists) and its three kernels are made: a MARK
over every cell (lt/indirect.glsl's LT_GRID_MARK: the hidden cells' and the
kept ones' texels written, the others sorted into the front list (known: the
cache holds their point, no ray) and the back list (each traces its indirect
ray)), then a launch over each list (LT_GRID_LIST), its count the GPU's, so
that the cells lit run in full waves of like work, not scattered among the
hidden ones (~/dev/rt2-engine-wishlist.md, GPU-sized passes). Every cell's
texel is written once, by the mark or by its list's launch, as the whole
launch writes it (one grid_cell sort, one function of its texel). FALSE
where nothing was launched; a mark whose lists cannot be launched after it
has the whole launch made after it, which writes every texel again */
static int indirect_grid_listed(const struct xgpu_vulkan_trace *whole, const int32_t control[4])
{
	struct xgpu_vulkan_trace work = *whole;
	/* (the lists' kernel the whole launch's kind: the light store's reader
	where the whole is its) */
	VkShaderModule lister = whole->raygen == indirect.store_raygens[INDIRECT_PART_GRID] ? indirect.grid_list_store :
		indirect.grid_list;
	uint32_t list;

	if (!indirect.grid_listed || !indirect.grid_mark || !lister || !xgpu_vulkan_trace_lists() ||
		!xgpu_vulkan_trace_ready(indirect.grid_mark) || !xgpu_vulkan_trace_ready(lister) ||
		!xgpu_vulkan_trace_ready(whole->raygen))
		return 0;
	work.raygen = indirect.grid_mark;
	work.list = XGPU_VULKAN_TRACE_MARK;
	work.room = whole->width * whole->height;
	if (!xgpu_vulkan_trace(&work))
		return 0;
	xgpu_vulkan_lt_work_launch(work.raygen, work.origin, work.width, work.height, control);
	work.raygen = lister;
	for (list = XGPU_VULKAN_TRACE_FRONT; list <= XGPU_VULKAN_TRACE_BACK; list++)
	{
		work.list = list;
		if (!xgpu_vulkan_trace(&work))
		{
			/* (the whole launch, every texel again; failing that, the
			caller's draw) */
			if (!xgpu_vulkan_trace(whole))
				return 0;
			xgpu_vulkan_lt_work_launch(whole->raygen, whole->origin, whole->width, whole->height, control);
			return 1;
		}
		/* (noted at the rectangle's size: the GPU's count is not known here) */
		xgpu_vulkan_lt_work_launch(work.raygen, work.origin, work.width, work.height, control);
	}
	return 1;
}

static void indirect_launch(struct xgpu_vulkan_image *into, struct xgpu_vulkan_image *second,
	struct xgpu_vulkan_image *third, const int32_t rectangle[4], const struct xgpu_vulkan_lt_indirect_frame *frame,
	int flags, int cap, struct xgpu_vulkan_image *const textures[6], const float parameters[4][4])
{
	int part = indirect_part(flags);

	VkShaderModule raygen = part < INDIRECT_PARTS && !indirect.hits_old ? ((flags & INDIRECT_STORE_READ) ?
		indirect.store_raygens : indirect.raygens)[part] : VK_NULL_HANDLE;

	if (raygen && rectangle[2] > rectangle[0] && rectangle[3] > rectangle[1])
	{
		struct xgpu_vulkan_trace work;
		int32_t control[4];

		memset(&work, 0, sizeof(work));
		work.raygen = raygen;
		work.outputs[0] = into;
		work.outputs[1] = second;
		work.outputs[2] = third;
		work.origin[0] = rectangle[0];
		work.origin[1] = rectangle[1];
		work.width = (uint32_t)(rectangle[2] - rectangle[0]);
		work.height = (uint32_t)(rectangle[3] - rectangle[1]);
		int inputs = indirect_inputs(frame, flags, cap, textures, parameters, work.textures, &work.uniforms, control);

		/* (the grid's as work lists, which note their own launches) */
		if (inputs && part == INDIRECT_PART_GRID && indirect_grid_listed(&work, control))
			return;
		if (inputs && xgpu_vulkan_trace(&work))
		{
			xgpu_vulkan_lt_work_launch(work.raygen, work.origin, work.width, work.height, control);
			return;
		}
	}
	if (third)
	{
		struct xgpu_vulkan_image *extras[2] = { second, third };

		xgpu_vulkan_set_extra_targets(extras, 2, into);
	}
	else if (second)
		xgpu_vulkan_set_motion_target(second, into);
	indirect_pass(into, rectangle, frame, flags, cap, textures, parameters);
	if (second)
		xgpu_vulkan_set_motion_target(NULL, NULL);
}

static void indirect_parameters(const struct xgpu_vulkan_lt_indirect_frame *frame, float parameters[4][4])
{
	const struct xgpu_vulkan_image_description *size = xgpu_vulkan_image_description(frame->inputs);

	memset(parameters, 0, sizeof(float) * 16);
	parameters[0][0] = (float)((size->width + 1) / 2);
	parameters[0][1] = (float)((size->height + 1) / 2);
	parameters[1][0] = (float)size->width;
	parameters[1][1] = (float)(indirect.frames & 3);
	parameters[1][3] = (float)INDIRECT_COVERAGE_CAP;
	/* (the frame's number from 1, its bits: the cache's stamps) */
	{
		uint32_t number = (uint32_t)(indirect.frames + 1u);

		memcpy(&parameters[2][0], &number, sizeof(number));
	}
}

/* ray_lift's least (lt/e1.frag's ray_lift: 0.004 + 1.5 pixel_wide, so no
cache cell is finer than its level, floor(log2 0.004)) */
#define INDIRECT_AIR_LIFT 0.004f
/* a clipmap cell's bytes: its stamp and its 8 words (lt/indirect_cache.glsl's
cache_air_cells) */
#define INDIRECT_AIR_CELL_BYTES 36u

/* a triangle's solid angle seen from the origin, its corners' unit
directions (lt/indirect_cache.glsl's triangle_solid_angle) */
static float indirect_solid_angle(const float a[3], const float b[3], const float c[3])
{
	float bc[3] = { b[1] * c[2] - b[2] * c[1], b[2] * c[0] - b[0] * c[2], b[0] * c[1] - b[1] * c[0] };
	float numerator = fabsf(a[0] * bc[0] + a[1] * bc[1] + a[2] * bc[2]);
	float denominator = 1.0f + (a[0] * b[0] + a[1] * b[1] + a[2] * b[2]) + (a[0] * c[0] + a[1] * c[1] + a[2] * c[2]) +
		(b[0] * c[0] + b[1] * c[1] + b[2] * c[2]);

	return 2.0f * atan2f(numerator, denominator);
}

/* the open-air clipmap's frame (lt/indirect_cache.glsl's note above
cache_hash): its shape from the view (the open-air cells' angle a,
cache_volume_angle's: a cascade 2 ceil(2 / a + 1.5) + 1 cells a side, the
cascades from ray_lift's least level to the far clip's corner ray's plus
one), its buffer made where the cache is cleared this frame (clearing: its
clear draw clears the clipmap's stamps too) as large as that shape needs,
never larger than the radiance cache's own buffer (the copy of the
open-air entries never outgrows what it copies; where it has no room for
every cascade, the lowest are read from the hash, as before: the same
answer). Into parameters[2]'s y (the stamp: 0 where no buffer), z (the side
| the cascades << 16: 0 none) and w (the lowest cascade's level) */
static void indirect_air(const struct xgpu_vulkan_lt_indirect_frame *frame, float parameters[4][4], int clearing)
{
	const float (*camera)[4] = (const float (*)[4])frame->pass->camera;
	float corners[4][3], longest = 0.0f, omega, near, far, angle;
	uint32_t stamp = 0, shape = 0;
	int32_t lowest = 0;
	uint64_t size = 0;
	int k, axis;

	for (k = 0; k < 4; k++)
	{
		float length = 0.0f;

		for (axis = 0; axis < 3; axis++)
		{
			corners[k][axis] = camera[1][axis] + camera[2][axis] * ((k & 1) ? 1.0f : -1.0f) +
				camera[3][axis] * ((k & 2) ? 1.0f : -1.0f);
			length += corners[k][axis] * corners[k][axis];
		}
		length = sqrtf(length);
		if (length > longest)
			longest = length;
		for (axis = 0; axis < 3; axis++)
			corners[k][axis] = length > 0.0f ? corners[k][axis] / length : 0.0f;
	}
	omega = indirect_solid_angle(corners[0], corners[1], corners[3]) +
		indirect_solid_angle(corners[0], corners[3], corners[2]);
	near = fmaxf(camera[0][3], 1.0e-4f);
	far = fmaxf(camera[1][3], 2.0f * near);
	angle = cbrtf(omega * logf(far / near) / (float)(INDIRECT_CACHE_PATH_SIDE * INDIRECT_CACHE_PATH_SIDE));
	if (angle > 0.0f && isfinite(angle) && isfinite(longest) && 2.0f / angle + 1.5f < 32767.0f)
	{
		uint64_t side = 2u * (uint64_t)ceilf(2.0f / angle + 1.5f) + 1u, cube = side * side * side;
		int32_t least = (int32_t)floorf(log2f(INDIRECT_AIR_LIFT)), highest;
		uint64_t levels, room = (INDIRECT_CACHE_BYTES / INDIRECT_AIR_CELL_BYTES) & ~(uint64_t)7u, cells, cascades;

		highest = (int32_t)floorf(log2f(fmaxf(far * longest * angle, INDIRECT_AIR_LIFT))) + 1;
		levels = (uint64_t)(highest - least + 1);
		cells = (levels * cube + 7u) & ~(uint64_t)7u;
		if (cells > room)
			cells = room;
		/* (made where the cache is cleared: its clear clears the stamps; else
		the one had, its making checked: made again, it waits for a clear) */
		if (clearing || indirect.air_bytes)
			indirect.air_made = xgpu_vulkan_rt_cache_air(clearing && cells * INDIRECT_AIR_CELL_BYTES >
				indirect.air_bytes ? cells * INDIRECT_AIR_CELL_BYTES : indirect.air_bytes, &size);
		indirect.air_bytes = indirect.air_made ? size : 0;
		cascades = indirect.air_bytes / INDIRECT_AIR_CELL_BYTES / cube;
		if (cascades > levels)
			cascades = levels;
		if (indirect.air_made)
		{
			if (++indirect.air_stamp == 0u)
				indirect.air_stamp = 1u;
			stamp = indirect.air_stamp;
			if (cascades)
			{
				shape = (uint32_t)side | (uint32_t)cascades << 16;
				lowest = highest - (int32_t)cascades + 1;
			}
		}
	}
	memcpy(&parameters[2][1], &stamp, sizeof(stamp));
	memcpy(&parameters[2][2], &shape, sizeof(shape));
	memcpy(&parameters[2][3], &lowest, sizeof(lowest));
}

/* the next of the cache's draws' targets, in turn: no two of its draws in
a row draw into one target, which would make them one pass, with no barrier
between their writes to the buffer */
static struct xgpu_vulkan_image *indirect_cache_target(void)
{
	static int turn;

	turn ^= 1;
	return indirect.cache_targets[turn];
}

/* one of the light tree's draws (lt/light_tree.glsl): mode (with
INDIRECT_TREE_ALL or not), the codes' half it reads, a sort's step, over
items texels (TREE_WIDTH a row). Whether it was drawn (none to draw is) */
static int indirect_tree_pass(const struct xgpu_vulkan_lt_indirect_frame *frame, const struct indirect_shape *shape,
	const float parameters[4][4], uint32_t mode, uint32_t half, uint32_t list, uint32_t padded, uint32_t step,
	uint32_t items)
{
	struct xgpu_vulkan_image *textures[6] = { NULL, NULL, NULL, NULL, NULL, NULL };
	float given[4][4];
	uint32_t words[4];
	int32_t rectangle[4];

	if (!items)
		return 1;
	memcpy(given, parameters, sizeof(given));
	words[0] = mode | half << 4;
	words[1] = list;
	words[2] = padded;
	words[3] = step;
	memcpy(given[3], words, sizeof(words));
	rectangle[0] = rectangle[1] = 0;
	rectangle[2] = (int32_t)(items < INDIRECT_TREE_WIDTH ? items : INDIRECT_TREE_WIDTH);
	rectangle[3] = (int32_t)((items + INDIRECT_TREE_WIDTH - 1u) / INDIRECT_TREE_WIDTH);
	indirect.tree_turn ^= 1;
	return indirect_pass(indirect.tree_targets[indirect.tree_turn], rectangle, frame,
		indirect_draw_flags(INDIRECT_DRAW_TREE, shape, NULL, NULL), frame->cap, textures, given);
}

/* the light tree's frame (lt/light_tree.glsl): built again where the
level's emitters' list is new (its codes, their bitonic sort, the shape),
then its leaves' power from their materials' emission and its refit, where
their inputs changed (the materials' animation, an object's place). Nothing
where the device cannot store from its draws or the level has no emitter.

The leaves are made again only from inputs that changed, found exactly,
never guessed: a leaf's power and radiance (TREE_EMIT, TREE_MATERIALS,
TREE_LEAVES) are a function of the list (its generation: the structure's
places, the meshes, the materials' evaluations), the hit sets' textures
(their images' texels' stamps, xgpu_vulkan_rt_textures_same), its material's animated
values this frame (its frame copy's 8 words) and, for an object's, its
place, skinning and colours this frame. So a structure leaf whose material's
animated values are the ones it was made from (lt/light_tree.glsl's
tree_still, against TREE_KEEP's copy) keeps what it holds: the same
evaluation of the same inputs, the same bits. Every leaf is made again
(TREE_ALL) with a new list, buffer, kernels or textures, or after a making
whose draws were not all drawn; an object's material's leaves each frame
the tree is made. The alias table (TREE_SCAN, TREE_SPLIT, TREE_ALIAS) is made
again whenever any leaf may have changed, and nothing at all where no input
did (xgpu_vulkan_rt_emitters_still: no material's animated values changed,
and the list's objects' entries as they were: each slot's instance unmoved,
none skinned, its glows and the instances' colours not given again, #1699) */
static void indirect_light_tree(const struct xgpu_vulkan_lt_indirect_frame *frame, const struct indirect_shape *shape,
	const float parameters[4][4])
{
	struct xgpu_vulkan_capabilities capabilities;
	uint32_t list, count, generation, padded = 1, k, index, all;
	uint64_t bytes, made;
	int head, textures, still, drawn = 1;

	xgpu_vulkan_capabilities(&capabilities);
	generation = xgpu_vulkan_rt_emitters(&list, &count);
	if (!capabilities.fragment_stores || !generation || !count)
		return;
	while (padded < count)
		padded *= 2;
	/* (the header, the alias table's buckets, the nodes, the material
	table, the map from the list's emitters to their leaves, the power
	table's sums' two halves and the split's two halves of pairs, 16-byte
	aligned; then each material's animated values its leaves were made
	from, TREE_KEEP's) */
	bytes = ((uint64_t)INDIRECT_TREE_HEADER + 4u * (uint64_t)padded + INDIRECT_TREE_NODE_WORDS * 2u * (uint64_t)count +
		XGPU_WORLD_RT_MATERIALS + count + 3u + 6u * (uint64_t)padded + 8u * (uint64_t)XGPU_WORLD_RT_MATERIALS) * 4u;
	made = xgpu_vulkan_rt_light_tree(bytes);
	if (!made)
		return;
	for (index = 0; index < 2; index++)
	{
		indirect.tree_targets[index] = indirect_image(indirect.tree_targets[index], XGPU_VULKAN_FORMAT_RGBA16F,
			INDIRECT_TREE_WIDTH, (padded + INDIRECT_TREE_WIDTH - 1u) / INDIRECT_TREE_WIDTH);
		if (!indirect.tree_targets[index])
			return;
	}
	if (!indirect_ready(indirect_draw_flags(INDIRECT_DRAW_TREE, shape, NULL, NULL), XGPU_VULKAN_FORMAT_RGBA16F))
		return;
	/* (a new list, kernels or buffer: its header again; leaf i is the
	list's emitter i, so nothing is sorted or built) */
	head = generation != indirect.tree_generation || indirect.tree_kernels != xgpu_vulkan_lt_kernels_generation() ||
		bytes > indirect.tree_bytes || made != indirect.tree_made;
	/* (both asked every frame the tree gets here, each keeping what it
	found: so a change either is drawn from now or leaves tree_redo) */
	textures = xgpu_vulkan_rt_textures_same();
	still = xgpu_vulkan_rt_emitters_still();
	if (!head && !indirect.tree_redo && textures && still)
		return;
	all = head || indirect.tree_redo || !textures ? INDIRECT_TREE_ALL : 0u;
	if (head)
	{
		if (!indirect_tree_pass(frame, shape, parameters, INDIRECT_TREE_HEAD, 0, list, padded, 0, count))
			return;
		indirect.tree_generation = generation;
		indirect.tree_kernels = xgpu_vulkan_lt_kernels_generation();
		indirect.tree_bytes = bytes > indirect.tree_bytes ? bytes : indirect.tree_bytes;
		indirect.tree_made = made;
		host_logf(HOST_LOG_INFO, "vulkan: light transport: the light table made over %u emitters", count);
	}
	/* (each leaf's triangle evaluated, a texel each; then each shader's
	normalization from them, then the leaves by it: at most a range a
	material; each where its inputs changed, or all) */
	drawn &= indirect_tree_pass(frame, shape, parameters, INDIRECT_TREE_EMIT | all, 0, list, padded, 0, count);
	drawn &= indirect_tree_pass(frame, shape, parameters, INDIRECT_TREE_MATERIALS | all, 0, list, padded, 0,
		count < XGPU_WORLD_RT_MATERIALS ? count : XGPU_WORLD_RT_MATERIALS);
	drawn &= indirect_tree_pass(frame, shape, parameters, INDIRECT_TREE_LEAVES | all, 0, list, padded, 0, count);
	/* (the leaves' alias table the samples draw from, made again with the
	leaves (kept as it is, with the records it was made from, in the frames
	that make none): the powers' scan's log2 P steps (their total), the
	split's log2 P + 1, then the buckets) */
	for (k = 0; (2u << k) <= padded; k++)
		drawn &= indirect_tree_pass(frame, shape, parameters, INDIRECT_TREE_SCAN, 0, list, padded, k, padded);
	for (k = 0; (1u << k) <= padded; k++)
		drawn &= indirect_tree_pass(frame, shape, parameters, INDIRECT_TREE_SPLIT, 0, list, padded, k, padded);
	drawn &= indirect_tree_pass(frame, shape, parameters, INDIRECT_TREE_ALIAS, 0, list, padded, 0, padded);
	/* (the animated values the leaves now hold, after every draw that
	compares them) */
	drawn &= indirect_tree_pass(frame, shape, parameters, INDIRECT_TREE_KEEP, 0, list, padded, 0,
		count < XGPU_WORLD_RT_MATERIALS ? count : XGPU_WORLD_RT_MATERIALS);
	indirect.tree_redo = !drawn;
}

/* the radiance cache's frame (lt/indirect_cache.glsl), before the bounce
reads it: the kept half copied (a checkpoint) or put back, the cache
cleared where it starts again, then the update's paths and the resolve.
Its draws over their targets' rectangles; FALSE where the device or the
buffer cannot have it (the hits then read no cache) */
static int indirect_cache_frame(const struct xgpu_vulkan_lt_indirect_frame *frame, const struct indirect_shape *shape,
	int reset, const float parameters[4][4])
{
	/* (two texels a path: its open-air vertex's and its surface path's,
	lt/indirect.glsl's cache_update_main) */
	static const int32_t paths[4] = { 0, 0, INDIRECT_CACHE_PATH_SIDE, 2 * INDIRECT_CACHE_PATH_SIDE };
	static const int32_t buckets[4] = { 0, 0, INDIRECT_CACHE_PATH_SIDE,
		(int32_t)(INDIRECT_CACHE_BUCKETS / INDIRECT_CACHE_PATH_SIDE) };
	struct xgpu_vulkan_capabilities capabilities;
	int index;

	xgpu_vulkan_capabilities(&capabilities);
	if (!capabilities.fragment_stores || !xgpu_vulkan_rt_radiance_cache(INDIRECT_CACHE_BYTES))
	{
		if (indirect.cache_had)
			host_logf(HOST_LOG_WARN, "vulkan: light transport: the radiance cache cannot be had (fragment stores %d)",
				capabilities.fragment_stores);
		indirect.cache_had = indirect.cache_valid = indirect.cache_kept = 0;
		return 0;
	}
	if (!indirect.cache_had)
	{
		/* (a new buffer: nothing in it yet, its kept half neither) */
		indirect.cache_had = 1;
		indirect.cache_valid = indirect.cache_kept = indirect.cache_put = 0;
	}
	for (index = 0; index < 2; index++)
	{
		indirect.cache_targets[index] = indirect_image(indirect.cache_targets[index], XGPU_VULKAN_FORMAT_RGBA16F,
			INDIRECT_CACHE_PATH_SIDE, 2 * INDIRECT_CACHE_PATH_SIDE);
		if (!indirect.cache_targets[index])
			return 0;
	}
	{
		struct xgpu_vulkan_image *textures[6] = { frame->inputs, NULL, frame->previous_inputs, frame->guides,
			frame->table, NULL };

		if (indirect.cache_put && indirect.cache_kept)
			indirect_pass(indirect_cache_target(), buckets, frame,
				indirect_draw_flags(INDIRECT_DRAW_CACHE_KEEP, shape, NULL, NULL) | INDIRECT_RESET, frame->cap, textures,
				parameters);
		indirect.cache_put = 0;
		if (reset || !indirect.cache_valid)
		{
			/* (the open-air clipmap's stamps with it: indirect_air) */
			if (indirect_pass(indirect_cache_target(), buckets, frame,
				indirect_draw_flags(INDIRECT_DRAW_CACHE_CLEAR, shape, NULL, NULL), frame->cap, textures, parameters) &&
				indirect.air_made)
				indirect.air_cleared = indirect.air_made;
			indirect.cache_valid = 1;
		}
		if (indirect.cache_keep)
		{
			indirect_pass(indirect_cache_target(), buckets, frame,
				indirect_draw_flags(INDIRECT_DRAW_CACHE_KEEP, shape, NULL, NULL), frame->cap, textures, parameters);
			indirect.cache_kept = 1;
		}
		indirect.cache_keep = 0;
		{
			/* (the paths' first vertices' surfaces: their albedos the
			material pass's where it drew them) */
			struct xgpu_vulkan_image *update[6] = { frame->inputs, frame->materials[0], frame->previous_inputs,
				frame->guides, frame->table, frame->materials[1] };
			int materials = frame->materials[0] && frame->materials[1] ? INDIRECT_MATERIALS : 0;

			if (!materials)
				update[1] = update[5] = NULL;
			indirect_pass(indirect_cache_target(), paths, frame,
				indirect_draw_flags(INDIRECT_DRAW_CACHE_UPDATE, shape, NULL, NULL) | materials, frame->cap, update,
				parameters);
			/* (the still world's surface paths, where the light store is
			shown: their own kernel's, the surface rows of the paths' draw;
			the draw above leaves them out by the store's header) */
			if (indirect.store_live)
			{
				static const int32_t surfaces[4] = { 0, INDIRECT_CACHE_PATH_SIDE, INDIRECT_CACHE_PATH_SIDE,
					2 * INDIRECT_CACHE_PATH_SIDE };

				indirect_pass(indirect_cache_target(), surfaces, frame,
					indirect_draw_flags(INDIRECT_DRAW_CACHE_PATHS, shape, NULL, NULL) | materials, frame->cap, update,
					parameters);
			}
		}
		indirect.air_drawn = indirect_pass(indirect_cache_target(), buckets, frame,
			indirect_draw_flags(INDIRECT_DRAW_CACHE_RESOLVE, shape, NULL, NULL), frame->cap, textures, parameters);
	}
	return 1;
}

/* the light store's draws of one mode over count texels from first (in
turn about its texels): each a slice of INDIRECT_STORE_ROWS rows at most,
into its targets in turn (no two of its draws one pass) */
static void indirect_store_draws(const struct xgpu_vulkan_lt_indirect_frame *frame, const struct indirect_shape *shape,
	const float parameters[4][4], uint32_t mode, uint32_t first, uint32_t count, uint32_t texels)
{
	struct xgpu_vulkan_image *textures[6] = { frame->inputs, NULL, frame->previous_inputs, frame->guides, frame->table,
		NULL };
	uint32_t done = 0;

	while (done < count)
	{
		uint32_t slice = count - done < INDIRECT_STORE_SIDE * INDIRECT_STORE_ROWS ? count - done :
			INDIRECT_STORE_SIDE * INDIRECT_STORE_ROWS, words[4];
		int32_t rectangle[4];
		float given[4][4];

		memcpy(given, parameters, sizeof(given));
		words[0] = (first + done) % texels;
		words[1] = slice;
		words[2] = 0u;
		words[3] = mode;
		memcpy(given[3], words, sizeof(words));
		rectangle[0] = rectangle[1] = 0;
		rectangle[2] = (int32_t)(slice < INDIRECT_STORE_SIDE ? slice : INDIRECT_STORE_SIDE);
		rectangle[3] = (int32_t)((slice + INDIRECT_STORE_SIDE - 1u) / INDIRECT_STORE_SIDE);
		indirect.store_turn ^= 1;
		if (!indirect_pass(indirect.store_targets[indirect.store_turn], rectangle, frame,
			indirect_draw_flags(INDIRECT_DRAW_STORE, shape, NULL, NULL), frame->cap, textures, given))
			return;
		done += slice;
	}
}

/* the light store's frame (lt/store.glsl), after the radiance cache's (a
sample's gather reads the cache where the store holds nothing yet), before
the hits read it: made for the structure where it is new (its texels
cleared, the map's load's full passes started again), its kept half
copied (a checkpoint) or put back, then this frame's samples: a sample
for every texel a frame while the map loads (INDIRECT_STORE_LOAD frames,
each draw's work bounded), then texels / INDIRECT_STORE_LOAD a frame in
turn, each taken only in a frame whose sky map is whole (frame->sky_whole).
Shown or not (HALO_LT_STORE=0: its header names no mesh, so neither the
hits nor its own samples read it, and none is taken) */
static void indirect_store_frame(const struct xgpu_vulkan_lt_indirect_frame *frame, const struct indirect_shape *shape,
	const float parameters[4][4])
{
	uint64_t made;
	uint32_t texels;
	int index;

	indirect.store_live = 0;
	if (!shape->store)
	{
		/* (switched off: a store made before let go of) */
		(void)xgpu_vulkan_rt_store(0u, 0, &made);
		return;
	}
	/* (shown only with the radiance cache: HALO_LT_INDIRECT=nocache, the
	workbench's reference, traces its hits' light with neither store) */
	texels = xgpu_vulkan_rt_store(indirect.store_most, indirect.store_shown && indirect.cache, &made);
	if (!texels)
		return;
	indirect.store_live = indirect.store_shown && indirect.cache;
	for (index = 0; index < 2; index++)
	{
		indirect.store_targets[index] = indirect_image(indirect.store_targets[index], XGPU_VULKAN_FORMAT_RGBA16F,
			INDIRECT_STORE_SIDE, INDIRECT_STORE_ROWS);
		if (!indirect.store_targets[index])
			return;
	}
	if (made != indirect.store_made)
	{
		indirect.store_made = made;
		indirect.store_passes = indirect.store_next = 0;
		indirect.store_kept = indirect.store_keep = indirect.store_put = 0;
		indirect_store_draws(frame, shape, parameters, INDIRECT_STORE_CLEAR, 0u, texels, texels);
		host_logf(HOST_LOG_INFO, "vulkan: light store: %u texels, lit over the next %u frames", texels,
			INDIRECT_STORE_LOAD);
	}
	/* (a store made without its kept half, the game's: no checkpoint of it,
	xgpu_vulkan_rt_store_checkpoints) */
	if (!xgpu_vulkan_rt_store_kept_half())
		indirect.store_keep = indirect.store_put = indirect.store_kept = 0;
	if (indirect.store_put && indirect.store_kept)
		indirect_store_draws(frame, shape, parameters, INDIRECT_STORE_PUT, 0u, texels, texels);
	indirect.store_put = 0;
	if (indirect.store_keep)
	{
		indirect_store_draws(frame, shape, parameters, INDIRECT_STORE_KEEP, 0u, texels, texels);
		indirect.store_kept = 1;
	}
	indirect.store_keep = 0;
	if (!indirect.store_shown || !indirect.cache)
		return;
	/* (no samples from a frame without the sky map (frame->sky_whole): its
	gathers that leave the scene would read no sky, kept in the mean for
	good. The load waits for the map: its passes are counted only as they
	are taken) */
	if (!frame->sky_whole)
	{
		if (!indirect.store_waited)
			host_logf(HOST_LOG_INFO, "vulkan: light store: no samples until the sky map is made");
		indirect.store_waited = 1;
		return;
	}
	/* (the gather layer started again half way through the load: the
	samples whose gathers read a store still filling dropped, lt/store.glsl) */
	if (indirect.store_passes == INDIRECT_STORE_LOAD / 2u)
		indirect_store_draws(frame, shape, parameters, INDIRECT_STORE_GATHER_CLEAR, 0u, texels, texels);
	if (indirect.store_passes < INDIRECT_STORE_LOAD)
	{
		indirect_store_draws(frame, shape, parameters, INDIRECT_STORE_REFINE, 0u, texels, texels);
		indirect.store_passes++;
		return;
	}
	indirect_store_draws(frame, shape, parameters, INDIRECT_STORE_REFINE, indirect.store_next,
		(texels + INDIRECT_STORE_LOAD - 1u) / INDIRECT_STORE_LOAD, texels);
	indirect.store_next = (uint32_t)(((uint64_t)indirect.store_next + (texels + INDIRECT_STORE_LOAD - 1u) /
		INDIRECT_STORE_LOAD) % texels);
}

void xgpu_vulkan_lt_fog_given(const float constants[4][4])
{
	memcpy(indirect.fog_constants, constants, sizeof(indirect.fog_constants));
}

void xgpu_vulkan_lt_fog_sky(const float e0[3])
{
	memcpy(indirect.fog_sky, e0, sizeof(float) * 3);
	indirect.fog_sky[3] = indirect.fog_dominant;
}

void xgpu_vulkan_lt_fog_eye_share(float share)
{
	indirect.fog_dominant = share >= 1.0f ? 1.0f : 0.0f;
	indirect.fog_sky[3] = indirect.fog_dominant;
}

void xgpu_vulkan_lt_fog_screen_ramp(const float ramp[4])
{
	memcpy(indirect.fog_screen, ramp, sizeof(indirect.fog_screen));
}

void xgpu_vulkan_lt_fog_colours(uint32_t atmospheric, uint32_t planar)
{
	indirect.fog_colours[0] = atmospheric & 0xffffffu;
	indirect.fog_colours[1] = planar & 0xffffffu;
	indirect.fog_colours_known = 1;
}

/* a fog colour (the tag's, 0 to 1) as 8-bit r, g, b, as the game's own
fog draws had it */
static uint32_t indirect_fog_colour(const float colour[4])
{
	uint32_t packed = 0;
	int axis;

	for (axis = 0; axis < 3; axis++)
	{
		float v = colour[axis] < 0.0f ? 0.0f : colour[axis] > 1.0f ? 1.0f : colour[axis];

		packed = packed << 8 | (uint32_t)(v * 255.0f + 0.5f);
	}
	return packed;
}

void xgpu_vulkan_lt_fog_record(const float plane[4], const float atmospheric[4], const float planar[4],
	const float colours[2][4])
{
	memcpy(indirect.fog_recorded[0], plane, sizeof(indirect.fog_recorded[0]));
	memcpy(indirect.fog_recorded[1], atmospheric, sizeof(indirect.fog_recorded[1]));
	indirect.fog_recorded[2][0] = planar[0];
	indirect.fog_recorded[2][1] = planar[1];
	indirect.fog_recorded[2][2] = (float)indirect_fog_colour(colours[0]);
	indirect.fog_recorded[2][3] = (float)indirect_fog_colour(colours[1]);
	indirect.fog_record = 1;
}

/* the fog's twelve numbers as lt/fog.glsl's struct Fog holds them, from
the window's fog constants (rasterizer_xbox.c's _rasterizer_window_fog:
c0 the view's axis over the atmospheric range and -(start + the eye's
distance along the axis) over it, c1 the plane's -n and d over the planar
depth, c2 the axis over the planar distance, c3 the atmospheric density,
the eye's planar share and the planar density, each clamped to [0, 1]) and
the eye (the view's, the game's camera's place); all zero (no fog) where
the constants hold no fog */
static void indirect_fog(const float eye[3], float fog[3][4])
{
	const float (*c)[4] = (const float (*)[4])indirect.fog_constants;
	float atmospheric = sqrtf(c[0][0] * c[0][0] + c[0][1] * c[0][1] + c[0][2] * c[0][2]);
	float planar = sqrtf(c[1][0] * c[1][0] + c[1][1] * c[1][1] + c[1][2] * c[1][2]);
	float distance = sqrtf(c[2][0] * c[2][0] + c[2][1] * c[2][1] + c[2][2] * c[2][2]);
	float range, depth, along;
	int axis;

	memset(fog, 0, sizeof(float) * 12);
	/* (the game's own record, where the stream sends it: exact, this
	frame's colours) */
	if (indirect.fog_record)
	{
		memcpy(fog, indirect.fog_recorded, sizeof(indirect.fog_recorded));
		if (fog[1][2] <= 0.0f && fog[2][1] <= 0.0f)
			memset(fog, 0, sizeof(float) * 12);
		return;
	}
	if (!(atmospheric > 0.0f) || !(planar > 0.0f) || !(distance > 0.0f) || (c[3][0] <= 0.0f && c[3][2] <= 0.0f))
		return;
	range = 1.0f / atmospheric;
	depth = 1.0f / planar;
	along = 0.0f;
	for (axis = 0; axis < 3; axis++)
	{
		along += eye[axis] * c[0][axis] * range;
		fog[0][axis] = -c[1][axis] * depth;
	}
	fog[0][3] = c[1][3] * depth;
	fog[1][0] = -c[0][3] * range - along;
	fog[1][1] = fog[1][0] + range;
	fog[1][2] = c[3][0];
	fog[1][3] = depth;
	fog[2][0] = 1.0f / distance;
	fog[2][1] = c[3][2];
	fog[2][2] = (float)indirect.fog_colours[0];
	fog[2][3] = (float)indirect.fog_colours[1];
	if (!indirect.fog_colours_known && !indirect.fog_said)
	{
		indirect.fog_said = 1;
		host_logf(HOST_LOG_WARN, "vulkan: light transport: the fog's colours not given yet (the game's fog pass not "
			"seen): the fog scatters no light until they are");
	}
}

/* the light grid (INDIRECT_GRID, INDIRECT_GRID_COPY) drawn, and named in the
occlusion's sets; reset: the counts start again. Its layout (xgpu.h's
XGPU_LT_GRID_*) is four times WIDTH wide here: beside each cell's e0 and
e1, at x + 2 WIDTH, the fog's in-scattered light from the eye to the cell's
middle and the transmittance there (lt/indirect.glsl's grid_fog), at x + 3
WIDTH the luminance of e0's share from the lights and the dome alone (the
fog's light, no bounce: its history) and, in its other three channels, the
fog screen's in-scattered light from the eye to the cell's middle by its
noise (lt/indirect.glsl's grid_fog_screen); and the view row's texels
INDIRECT_GRID_FOG to + 2 the window's fog (lt/fog.glsl's struct Fog) and
+ 4 the fog screen's depth ramp, which the compose reads */
static void indirect_grid(const struct xgpu_vulkan_lt_indirect_frame *frame, const struct indirect_shape *shape,
	const float parameters[4][4], int reset)
{
	const uint32_t cells_high = XGPU_LT_GRID_HEIGHT * XGPU_LT_GRID_DEPTH;
	int32_t cells[4] = { 0, 0, XGPU_LT_GRID_WIDTH, (int32_t)cells_high };
	int32_t laid[4] = { 0, 0, 4 * XGPU_LT_GRID_WIDTH, XGPU_LT_GRID_ROWS };
	float counted[4][4];
	int index;

	indirect.grid_e0 = indirect_launch_image(indirect.grid_e0, XGPU_VULKAN_FORMAT_RGBA32F, XGPU_LT_GRID_WIDTH, cells_high);
	indirect.grid_e1 = indirect_launch_image(indirect.grid_e1, XGPU_VULKAN_FORMAT_RGBA32F, XGPU_LT_GRID_WIDTH, cells_high);
	for (index = 0; index < 2; index++)
	{
		if (!indirect.grids[index])
			indirect.grid_valid = 0;
		indirect.grids[index] = indirect_image(indirect.grids[index], XGPU_VULKAN_FORMAT_RGBA32F,
			4 * XGPU_LT_GRID_WIDTH, XGPU_LT_GRID_ROWS);
	}
	if (!indirect.grid_e0 || !indirect.grid_e1 || !indirect.grids[0] || !indirect.grids[1])
	{
		indirect.grid_valid = 0;
		xgpu_vulkan_lt_grid_set(NULL);
		return;
	}
	memcpy(counted, parameters, sizeof(counted));
	counted[3][3] = (float)INDIRECT_BOUNCE_CAP;
	{
		/* (the cells: the history the last layout; the cache the buffer) */
		struct xgpu_vulkan_image *textures[6] = { frame->inputs, NULL,
			frame->previous_inputs, frame->guides, frame->table, indirect.grids[indirect.grid_current] };

		indirect_launch(indirect.grid_e0, indirect.grid_e1, NULL, cells, frame,
			indirect_draw_flags(INDIRECT_DRAW_GRID, shape, NULL, NULL) | (reset || !indirect.grid_valid ? INDIRECT_RESET : 0),
			frame->cap, textures, counted);
	}
	{
		struct xgpu_vulkan_image *textures[6] = { frame->inputs, indirect.grid_e0, NULL, NULL, NULL, indirect.grid_e1 };
		float view[4][4];
		int axis;

		/* (the view row's corners the output's, which the surfaces' gl_FragCoord
		counts, not the reduced lighting's; the fog in the first three) */
		memcpy(view, parameters, sizeof(view));
		indirect_fog(frame->pass->camera[0], view);
		for (axis = 0; axis < 4; axis++)
			view[3][axis] = (float)(frame->output_corners ? frame->output_corners[axis] : frame->pass->corners[axis]);
		indirect_pass(indirect.grids[indirect.grid_current ^ 1], laid, frame,
			indirect_draw_flags(INDIRECT_DRAW_GRID_COPY, shape, NULL, NULL), frame->cap, textures, view);
	}
	indirect.grid_current ^= 1;
	indirect.grid_valid = 1;
	xgpu_vulkan_lt_grid_set(indirect.grids[indirect.grid_current]);
	if (!indirect.grid_said)
	{
		indirect.grid_said = 1;
		host_logf(HOST_LOG_INFO, "vulkan: light transport: the light grid (%dx%dx%d cells) lights the transparents "
			"and the forward receivers", XGPU_LT_GRID_WIDTH, XGPU_LT_GRID_HEIGHT, XGPU_LT_GRID_DEPTH);
	}
}

void xgpu_vulkan_lt_indirect_settle(void)
{
	if (xgpu_vulkan_lt_indirect_on())
		(void)indirect_shaders();
}

struct xgpu_vulkan_image *xgpu_vulkan_lt_indirect_draw(const struct xgpu_vulkan_lt_indirect_frame *frame)
{
	const struct xgpu_vulkan_image_description *size;
	struct xgpu_vulkan_image *before;
	uint32_t width, height, half_width, half_height;
	int32_t half[4];
	float parameters[4][4];
	struct indirect_shape shape;
	uint8_t format;
	int reset, accumulate, counted, axis, index, guides;

	indirect.specular_light = NULL;
	indirect.bounced = 0;
	indirect.guides_valid = 0;
	indirect.kept_valid = 0;
	if (!xgpu_vulkan_lt_indirect_on() || !frame->inputs || !frame->direct || !frame->table || !frame->guides ||
		!indirect_shaders())
		return NULL;
	/* (whose samplers light the hits: the parts' kernels the frame's draws
	and its glass draws take, indirect_kernel) */
	indirect.hits_old = frame->hits_old;
	/* (every pipeline the frame draws without the guides made, before any
	of its draws: the map's preparation's, xgpu_vulkan_lt_indirect_prepare) */
	shape = indirect_shape_of(frame->mode, frame->fold, 0);
	if (!indirect_shape_ready(&shape))
		return NULL;
	size = xgpu_vulkan_image_description(frame->inputs);
	width = size->width;
	height = size->height;
	half_width = (width + 1) / 2;
	half_height = (height + 1) / 2;
	accumulate = shape.accumulate;
	counted = shape.counted;
	/* (the total's format follows the mode: E2's and accumulate's means in
	full floats) */
	if (indirect.total && (xgpu_vulkan_image_description(indirect.total)->format != (accumulate ?
		XGPU_VULKAN_FORMAT_RGBA32F : XGPU_VULKAN_FORMAT_RGBA16F) ||
		xgpu_vulkan_image_description(indirect.total)->width != width ||
		xgpu_vulkan_image_description(indirect.total)->height != height))
	{
		if (xgpu_vulkan_rt_bounce_bound(indirect.total))
			xgpu_vulkan_rt_bounce_set(NULL);
		xgpu_vulkan_image_destroy(indirect.total);
		indirect.total = NULL;
		indirect.cache_valid = 0;
	}
	indirect.bounce = indirect_launch_image(indirect.bounce, XGPU_VULKAN_FORMAT_RGBA32F, half_width, half_height);
	if (frame->fold)
	{
		for (index = 0; index < 2; index++)
		{
			if (!indirect.bounce_histories[index] ||
				xgpu_vulkan_image_description(indirect.bounce_histories[index])->width != half_width ||
				xgpu_vulkan_image_description(indirect.bounce_histories[index])->height != half_height)
				indirect.bounce_history_valid = 0;
			indirect.bounce_histories[index] = indirect_launch_image(indirect.bounce_histories[index],
				XGPU_VULKAN_FORMAT_RGBA32F, half_width, half_height);
			if (!indirect.bounce_histories[index])
				return NULL;
		}
	}
	else
		indirect.bounce_history_valid = 0;
	/* (ReSTIR GI's reservoirs, at the lighting's resolution: made again
	at a new size, their history let go) */
	if (shape.restir)
	{
		for (index = 0; index < 2; index++)
		{
			struct xgpu_vulkan_image **pair[2] = { &indirect.restir_a[index], &indirect.restir_b[index] };
			int side;

			for (side = 0; side < 2; side++)
			{
				if (!*pair[side] || xgpu_vulkan_image_description(*pair[side])->width != width ||
					xgpu_vulkan_image_description(*pair[side])->height != height)
					indirect.restir_valid = 0;
				*pair[side] = indirect_launch_image(*pair[side], XGPU_VULKAN_FORMAT_RGBA32F, width, height);
				if (!*pair[side])
					return NULL;
			}
		}
	}
	else
		indirect.restir_valid = 0;
	if (!frame->fold)
		indirect.total = indirect_image(indirect.total, accumulate ? XGPU_VULKAN_FORMAT_RGBA32F :
			XGPU_VULKAN_FORMAT_RGBA16F, width, height);
	for (index = 0; index < 2; index++)
	{
		if (counted)
			indirect.histories[index] = indirect_image(indirect.histories[index], XGPU_VULKAN_FORMAT_RGBA32F, width,
				height);
		if (indirect.reflections)
		{
			indirect.coverage[index] = indirect_image(indirect.coverage[index], XGPU_VULKAN_FORMAT_RGBA16F, width,
				height);
			if (accumulate)
				indirect.specular_histories[index] = indirect_image(indirect.specular_histories[index],
					XGPU_VULKAN_FORMAT_RGBA32F, width, height);
		}
	}
	if (indirect.reflections)
		indirect.specular_raw = indirect_launch_image(indirect.specular_raw, XGPU_VULKAN_FORMAT_RGBA16F, width, height);
	/* (the denoisers' guides, xgpu_vulkan_lt.h: the bounce's at its half
	resolution (ReSTIR GI's at the lighting's), the reflections' at the
	lighting's) */
	guides = xgpu_vulkan_lt_guides_on();
	if (guides)
	{
		indirect.guides[0] = indirect_launch_image(indirect.guides[0], XGPU_VULKAN_FORMAT_RGBA16F,
			shape.restir ? width : half_width, shape.restir ? height : half_height);
		for (index = 1; index < XGPU_VULKAN_LT_INDIRECT_GUIDES && indirect.reflections; index++)
			indirect.guides[index] = indirect_launch_image(indirect.guides[index], XGPU_VULKAN_FORMAT_RGBA16F, width, height);
		/* (each pipeline with them made, else the draw as it was: a draw is
		never left out for its guides) */
		shape.guides = 1;
		guides = indirect.guides[0] != NULL && indirect_ready(indirect_draw_flags(shape.restir ? INDIRECT_DRAW_COMBINE :
			INDIRECT_DRAW_BOUNCE, &shape, &format, NULL), format);
		shape.guides = guides;
	}
	if (!indirect.bounce || (!frame->fold && !indirect.total) || (counted && (!indirect.histories[0] || !indirect.histories[1])) ||
		(indirect.reflections && (!indirect.specular_raw || !indirect.coverage[0] || !indirect.coverage[1] ||
		(accumulate && (!indirect.specular_histories[0] || !indirect.specular_histories[1])))))
		return NULL;
	reset = frame->start || !frame->previous_valid;
	for (axis = 0; axis < 2; axis++)
	{
		half[axis] = frame->rectangle[axis] / 2;
		half[axis + 2] = (frame->rectangle[axis + 2] + 1) / 2;
	}
	indirect_parameters(frame, parameters);
	indirect.phase = (int)(indirect.frames & 3);
	xgpu_vulkan_pass_owner("LIGHT TRANSPORT");
	/* 0: the radiance cache's frame (this frame's, which the hits read),
	its open-air clipmap's shape before it (the resolve writes it) */
	indirect.air_drawn = 0;
	if (indirect.cache && shape.cache)
		indirect_air(frame, parameters, reset || !indirect.cache_valid);
	/* (the light store's first: its samples this frame (a sample's gather
	reads the cache as the last frame left it), which the cache's update
	and the hits after read, and whether it is shown, which splits the
	update's paths) */
	indirect_store_frame(frame, &shape, parameters);
	if (indirect.cache && !indirect_cache_frame(frame, &shape, reset, parameters))
		indirect.cache_valid = 0;
	/* (the clipmap read by the draws after only where this frame's resolve
	wrote it into a buffer whose stamps were cleared: else every lookup the
	hash's, as before) */
	if (!indirect.air_drawn || !indirect.air_made || indirect.air_cleared != indirect.air_made)
		memset(&parameters[2][2], 0, sizeof(float));
	/* (the light tree's: built and refit) */
	indirect_light_tree(frame, &shape, parameters);
	/* 1, 2: the bounce and the reflections' rays */
	{
		struct xgpu_vulkan_image *textures[6] = { frame->inputs, NULL,
			frame->previous_inputs, frame->guides, frame->table, NULL };
		int materials = 0;

		if (shape.restir)
		{
			/* (ReSTIR GI: each pixel's reservoir, the last frame's its
			history; its two texels the target and the second output) */
			textures[1] = indirect.restir_a[indirect.current];
			textures[5] = indirect.restir_b[indirect.current];
			indirect_launch(indirect.restir_a[indirect.current ^ 1], indirect.restir_b[indirect.current ^ 1], NULL,
				frame->rectangle, frame, indirect_draw_flags(INDIRECT_DRAW_BOUNCE, &shape, NULL, NULL) |
				(reset || !indirect.restir_valid ? INDIRECT_RESET : 0), frame->cap, textures, parameters);
			textures[1] = textures[5] = NULL;
			indirect.restir_valid = 1;
		}
		else if (frame->fold)
		{
			/* (the fold: the bounce's half-resolution history counted by the
			same pass, its second output, from the last frame's) */
			float counted[4][4];
			int history_reset = reset || !indirect.bounce_history_valid;

			memcpy(counted, parameters, sizeof(counted));
			counted[3][0] = (float)(frame->live ? INDIRECT_BOUNCE_CAP_LIVE : INDIRECT_BOUNCE_CAP);
			textures[5] = indirect.bounce_histories[indirect.current];
			indirect.bounce_history = indirect.bounce_histories[indirect.current ^ 1];
			indirect_launch(indirect.bounce, indirect.bounce_history, guides ? indirect.guides[0] : NULL, half, frame,
				indirect_draw_flags(INDIRECT_DRAW_BOUNCE, &shape, NULL, NULL) | (history_reset ? INDIRECT_RESET : 0),
				frame->cap, textures, counted);
			textures[5] = NULL;
			indirect.bounce_history_valid = 1;
		}
		else
			indirect_launch(indirect.bounce, guides ? indirect.guides[0] : NULL, NULL, half, frame,
				indirect_draw_flags(INDIRECT_DRAW_BOUNCE, &shape, NULL, NULL) | (reset ? INDIRECT_RESET : 0), frame->cap,
				textures, parameters);
		if (guides && !shape.restir)
			indirect.guides_valid |= 1u;
		indirect.bounced = 1;
		/* (the reflections read no light to decide where they trace: every
		specular lobe is traced, lt/indirect.glsl's reflection_strength; its
		strength the material pass's specular albedo where it drew it) */
		textures[5] = NULL;
		if (frame->materials[0] && frame->materials[1])
		{
			textures[1] = frame->materials[0];
			textures[5] = frame->materials[1];
			materials = INDIRECT_MATERIALS;
		}
		if (indirect.reflections && guides && indirect.guides[1] && indirect.guides[2] &&
			indirect_ready(indirect_draw_flags(INDIRECT_DRAW_SPECULAR, &shape, &format, NULL), format))
		{
			indirect_launch(indirect.specular_raw, indirect.guides[1], indirect.guides[2], frame->rectangle, frame,
				indirect_draw_flags(INDIRECT_DRAW_SPECULAR, &shape, NULL, NULL) | (reset ? INDIRECT_RESET : 0) |
				(indirect.shine_only ? INDIRECT_SHINE_ONLY : 0) | materials, frame->cap, textures, parameters);
			indirect.guides_valid |= 2u | 4u;
		}
		else if (indirect.reflections)
		{
			/* (without the guides: their images or pipeline not had) */
			struct indirect_shape plain = shape;

			plain.guides = 0;
			indirect_launch(indirect.specular_raw, NULL, NULL, frame->rectangle, frame,
				indirect_draw_flags(INDIRECT_DRAW_SPECULAR, &plain, NULL, NULL) | (reset ? INDIRECT_RESET : 0) |
				(indirect.shine_only ? INDIRECT_SHINE_ONLY : 0) | materials, frame->cap, textures, parameters);
		}
	}
	/* 6: the light grid (this frame's cache), its layout for the
	surfaces, named in the occlusion's sets: the light of every transparent
	and forward receiver with the pass on */
	if (indirect.grid)
		indirect_grid(frame, &shape, parameters, reset);
	else
	{
		indirect.grid_valid = 0;
		xgpu_vulkan_lt_grid_set(NULL);
	}
	/* 4: the diffuse signal: the bounce upsampled, counted in its own
	history (E2's and accumulate's cap; "denoise" INDIRECT_BOUNCE_CAP) and
	summed with the direct light (its mean, or the sample the denoiser takes),
	or (raw) added to the direct sample as it is */
	before = counted ? indirect.histories[indirect.current] : NULL;
	if (frame->fold)
		;
	else if (counted)
	{
		struct xgpu_vulkan_image *now = indirect.histories[indirect.current ^ 1];
		struct xgpu_vulkan_image *textures[6] = { frame->inputs, frame->direct, frame->previous_inputs, frame->guides,
			before, indirect.bounce };
		struct xgpu_vulkan_image *sum[6] = { frame->inputs, frame->direct, NULL, NULL, NULL, now };

		indirect_pass(now, frame->rectangle, frame, indirect_draw_flags(INDIRECT_DRAW_COMBINE_COUNTED, &shape, NULL,
			NULL) | (reset ? INDIRECT_RESET : 0), accumulate ? frame->cap : INDIRECT_BOUNCE_CAP, textures, parameters);
		indirect_pass(indirect.total, frame->rectangle, frame, indirect_draw_flags(INDIRECT_DRAW_SUM, &shape, NULL,
			NULL) | (indirect.only ? INDIRECT_ONLY : 0), frame->cap, sum, parameters);
	}
	else
	{
		struct xgpu_vulkan_image *textures[6] = { frame->inputs, frame->direct, frame->previous_inputs, frame->guides,
			NULL, indirect.bounce };

		/* (ReSTIR GI: the spatial reuse of this frame's reservoirs, the
		guide its second output) */
		if (shape.restir)
		{
			textures[4] = indirect.restir_b[indirect.current ^ 1];
			textures[5] = indirect.restir_a[indirect.current ^ 1];
			if (guides)
				xgpu_vulkan_set_motion_target(indirect.guides[0], indirect.total);
		}
		indirect_pass(indirect.total, frame->rectangle, frame, indirect_draw_flags(INDIRECT_DRAW_COMBINE, &shape, NULL,
			NULL) | (indirect.only ? INDIRECT_ONLY : 0), frame->cap, textures, parameters);
		if (shape.restir && guides)
		{
			xgpu_vulkan_set_motion_target(NULL, NULL);
			indirect.guides_valid |= 1u;
		}
	}
	/* 5: the reflections' hits' share counted; their radiance counted (E2,
	accumulate) or as sampled (raw; "denoise": the denoiser's, after the
	diffuse's: xgpu_vulkan_lt_indirect_final) */
	if (indirect.reflections)
	{
		struct xgpu_vulkan_image *textures[6] = { frame->inputs, indirect.coverage[indirect.current],
			frame->previous_inputs, frame->guides, NULL, indirect.specular_raw };

		indirect_pass(indirect.coverage[indirect.current ^ 1], frame->rectangle, frame,
			indirect_draw_flags(INDIRECT_DRAW_COVERAGE, &shape, NULL, NULL) | (reset ? INDIRECT_RESET : 0), frame->cap,
			textures, parameters);
		indirect.specular_light = indirect.specular_raw;
		if (accumulate)
		{
			float counted[4][4];

			memcpy(counted, parameters, sizeof(counted));
			counted[1][3] = (float)frame->cap;
			textures[1] = indirect.specular_histories[indirect.current];
			indirect_pass(indirect.specular_histories[indirect.current ^ 1], frame->rectangle, frame,
				indirect_draw_flags(INDIRECT_DRAW_SPECULAR_HISTORY, &shape, NULL, NULL) | (reset ? INDIRECT_RESET : 0),
				frame->cap, textures, counted);
			indirect.specular_light = indirect.specular_histories[indirect.current ^ 1];
		}
	}
	/* (kept for the frame's glass, drawn after it: xgpu_vulkan_lt_indirect_glass) */
	if (frame->params_size <= sizeof(indirect.kept_params))
	{
		indirect.kept = *frame;
		indirect.kept_pass = *frame->pass;
		memcpy(indirect.kept_params, frame->params, frame->params_size);
		indirect.kept.pass = &indirect.kept_pass;
		indirect.kept.params = indirect.kept_params;
		indirect.kept.rectangle = NULL;
		indirect.kept.output_corners = NULL;
		indirect.kept_valid = 1;
	}
	indirect.current ^= 1;
	xgpu_vulkan_pass_owner(NULL);
	indirect.frames++;
	if (!indirect.said)
	{
		indirect.said = 1;
		host_logf(HOST_LOG_INFO, "vulkan: light transport: the dynamic lights' bounce (half resolution, the radiance "
			"cache %s) and reflections %s", indirect.cache ? "on" : "off", indirect.reflections ? "on" : "off");
	}
	return frame->fold ? frame->direct : indirect.total;
}

void xgpu_vulkan_lt_indirect_glass_forget(void)
{
	indirect.kept_valid = 0;
}

int xgpu_vulkan_lt_indirect_glass_ready(void)
{
	return indirect.kept_valid && indirect.made && indirect_ready(INDIRECT_GLASS_FLAGS, INDIRECT_GLASS_FORMAT);
}

/* the mirror rays of a glass draw's layer (lt/indirect.glsl's GLASS): the
specular kernel's pipeline, this frame's pass kept (the last indirect
draw's), its window corners the layer's whole window (the pass may light at
a reduced resolution; the layer is the window's), the layer at the guides'
slot */
int xgpu_vulkan_lt_indirect_glass(struct xgpu_vulkan_image *layer, struct xgpu_vulkan_image *into,
	const int32_t rectangle[4])
{
	struct xgpu_vulkan_image *textures[6];
	float parameters[4][4];

	if (!layer || !into || !xgpu_vulkan_lt_indirect_glass_ready())
		return 0;
	memcpy(indirect.kept_pass.corners, rectangle, sizeof(indirect.kept_pass.corners));
	textures[0] = indirect.kept.inputs;
	textures[1] = NULL;
	textures[2] = indirect.kept.previous_inputs;
	textures[3] = layer;
	textures[4] = indirect.kept.table;
	textures[5] = NULL;
	indirect_parameters(&indirect.kept, parameters);
	/* (the frame's number as the pass drew it: indirect_parameters counts
	the next one by now) */
	{
		uint32_t number = (uint32_t)indirect.frames;

		memcpy(&parameters[2][0], &number, sizeof(number));
		parameters[1][1] = (float)((indirect.frames - 1u) & 3);
	}
	xgpu_vulkan_pass_owner("LIGHT TRANSPORT");
	indirect_pass(into, rectangle, &indirect.kept, INDIRECT_GLASS_FLAGS, indirect.kept.cap, textures, parameters);
	xgpu_vulkan_pass_owner(NULL);
	return 1;
}

int xgpu_vulkan_lt_indirect_rays(const struct xgpu_stream_visibility_rays *rays, uint32_t counter)
{
	struct xgpu_vulkan_image *textures[6] = { NULL, NULL, NULL, NULL, NULL, NULL };
	struct xgpu_vulkan_capabilities capabilities;
	uint32_t items = rays->width * rays->height, words[4];
	float given[4][4];
	int32_t rectangle[4];

	xgpu_vulkan_capabilities(&capabilities);
	if (!capabilities.fragment_stores || !items || !xgpu_vulkan_lt_indirect_glass_ready() ||
		!indirect_ready(INDIRECT_TREE, XGPU_VULKAN_FORMAT_RGBA16F))
		return 0;
	indirect.ray_turn ^= 1;
	indirect.ray_targets[indirect.ray_turn] = indirect_image(indirect.ray_targets[indirect.ray_turn],
		XGPU_VULKAN_FORMAT_RGBA16F, INDIRECT_TREE_WIDTH, (items + INDIRECT_TREE_WIDTH - 1u) / INDIRECT_TREE_WIDTH);
	if (!indirect.ray_targets[indirect.ray_turn])
		return 0;
	/* (lt/light_tree.glsl's tree_rays: the eye and the width, the first
	point and the counter's word, a pixel's step across and the height; the
	mode and a pixel's step down) */
	memcpy(given[0], rays->eye, sizeof(rays->eye));
	memcpy(&given[0][3], &rays->width, sizeof(rays->width));
	memcpy(given[1], rays->corner, sizeof(rays->corner));
	memcpy(&given[1][3], &counter, sizeof(counter));
	memcpy(given[2], rays->across, sizeof(rays->across));
	memcpy(&given[2][3], &rays->height, sizeof(rays->height));
	words[0] = INDIRECT_TREE_RAYS;
	memcpy(&words[1], rays->down, sizeof(rays->down));
	memcpy(given[3], words, sizeof(words));
	rectangle[0] = rectangle[1] = 0;
	rectangle[2] = (int32_t)(items < INDIRECT_TREE_WIDTH ? items : INDIRECT_TREE_WIDTH);
	rectangle[3] = (int32_t)((items + INDIRECT_TREE_WIDTH - 1u) / INDIRECT_TREE_WIDTH);
	xgpu_vulkan_pass_owner("LIGHT TRANSPORT");
	indirect_pass(indirect.ray_targets[indirect.ray_turn], rectangle, &indirect.kept, INDIRECT_TREE, indirect.kept.cap,
		textures, given);
	xgpu_vulkan_pass_owner(NULL);
	return 1;
}

struct xgpu_vulkan_image *xgpu_vulkan_lt_indirect_specular(struct xgpu_vulkan_image **coverage)
{
	/* (this frame's hits' share: the history drawn last, in turn) */
	*coverage = indirect.coverage[indirect.current];
	return indirect.reflections && indirect.specular_light ? indirect.specular_raw : NULL;
}

void xgpu_vulkan_lt_indirect_finished(struct xgpu_vulkan_image *final, struct xgpu_vulkan_image *specular)
{
	indirect.final = final;
	if (specular)
		indirect.specular_light = specular;
}

void xgpu_vulkan_lt_indirect_guides(struct xgpu_vulkan_image **images, uint32_t *valid)
{
	memcpy(images, indirect.guides, sizeof(indirect.guides));
	*valid = indirect.guides_valid;
}

struct xgpu_vulkan_image *xgpu_vulkan_lt_indirect_bounce(int *phase, int *only)
{
	*phase = indirect.phase;
	*only = indirect.only;
	return indirect.bounced && indirect.bounce_history_valid ? indirect.bounce_history : NULL;
}

void xgpu_vulkan_lt_indirect_final(const struct xgpu_vulkan_lt_indirect_frame *frame, struct xgpu_vulkan_image *final)
{
	struct xgpu_vulkan_image *light = indirect.specular_light;
	struct indirect_shape shape;
	float parameters[4][4];
	int32_t right[4];

	indirect.final = final;
	if (!final || !indirect.made || !frame->inputs)
		return;
	indirect_parameters(frame, parameters);
	right[0] = frame->rectangle[0] + (int32_t)parameters[1][0];
	right[1] = frame->rectangle[1];
	right[2] = frame->rectangle[2] + (int32_t)parameters[1][0];
	right[3] = frame->rectangle[3];
	if (light && frame->mode == XGPU_VULKAN_LT_DENOISE)
	{
		struct xgpu_vulkan_image *denoised = xgpu_vulkan_denoise_specular_draw(light, frame->inputs, frame->guides,
			frame->pass, frame->rectangle);

		if (denoised)
			light = denoised;
	}
	xgpu_vulkan_pass_owner("LIGHT TRANSPORT");
	if (light)
	{
		/* (this frame's hits' share: the history drawn last, in turn) */
		struct xgpu_vulkan_image *textures[6] = { frame->inputs, light, NULL, NULL, NULL,
			indirect.coverage[indirect.current] };

		indirect.specular_light = light;
		shape = indirect_shape_of(frame->mode, frame->fold, 0);
		indirect_pass(final, right, frame, indirect_draw_flags(INDIRECT_DRAW_SPECULAR_FINAL, &shape, NULL, NULL),
			frame->cap, textures, parameters);
	}
	else
	{
		/* (no reflections: the right half nothing, the cube maps kept) */
		static const float none[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
		int32_t rectangle[1][4] = { { right[0], right[1], right[2] - right[0], right[3] - right[1] } };

		xgpu_vulkan_set_target_views(final, NULL, 0, 1);
		xgpu_vulkan_clear((const int32_t (*)[4])rectangle, 1, XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS, none,
			1.0f, 0);
	}
	xgpu_vulkan_pass_owner(NULL);
}

void xgpu_vulkan_lt_indirect_dump(const struct xgpu_vulkan_lt_indirect_frame *frame, unsigned long since)
{
	const struct xgpu_vulkan_image_description *size;
	const char *folder = getenv("HALO_LT_E1_DUMP_DIR");
	struct xgpu_vulkan_image *textures[6];
	uint16_t *halves = NULL;
	float parameters[4][4];
	uint32_t header[4];
	char path[1024];
	FILE *file;

	if (!getenv("HALO_LT_SPECULAR_DUMP") || !indirect.specular_light || !frame->inputs)
		return;
	/* ("raw": the reflections' rays as traced: a less than 0 where none was) */
	if (!strcmp(getenv("HALO_LT_SPECULAR_DUMP"), "raw"))
	{
		struct xgpu_vulkan_image *raw = indirect.specular_raw;

		size = xgpu_vulkan_image_description(raw);
		if (xgpu_vulkan_read_halves(raw, 0, &halves) != 1 || !halves)
			return;
		snprintf(path, sizeof(path), "%s/lt_spec_raw_%lu.rgba16f", folder && *folder ? folder : ".", since);
		goto write;
	}
	size = xgpu_vulkan_image_description(frame->inputs);
	indirect.dump = indirect_image(indirect.dump, XGPU_VULKAN_FORMAT_RGBA16F, size->width, size->height);
	if (!indirect.dump)
		return;
	indirect_parameters(frame, parameters);
	parameters[1][0] = 0.0f;
	memset(textures, 0, sizeof(textures));
	textures[0] = frame->inputs;
	textures[1] = indirect.specular_light;
	textures[5] = indirect.coverage[indirect.current];
	/* ("final": the right half of the light the surfaces read, its rgb, its
	red again in alpha) */
	if (!strcmp(getenv("HALO_LT_SPECULAR_DUMP"), "final") && indirect.final)
	{
		parameters[1][0] = -(float)size->width;
		textures[1] = textures[5] = indirect.final;
	}
	indirect_pass(indirect.dump, frame->rectangle, frame, INDIRECT_SPEC_FINAL, frame->cap, textures, parameters);
	if (xgpu_vulkan_read_halves(indirect.dump, 0, &halves) != 1 || !halves)
		return;
	snprintf(path, sizeof(path), "%s/lt_spec_%lu.rgba16f", folder && *folder ? folder : ".", since);
write:
	file = fopen(path, "wb");
	if (file)
	{
		memcpy(header, "LTE1", 4);
		header[1] = size->width;
		header[2] = size->height;
		header[3] = (uint32_t)since;
		fwrite(header, sizeof(header), 1, file);
		fwrite(halves, (size_t)size->width * size->height * 8, 1, file);
		fclose(file);
		host_logf(HOST_LOG_INFO, "vulkan: light transport: frame %lu's reflections written (%s)", since, path);
	}
	free(halves);
}

/* the window's fog now as lt/fog.glsl's struct Fog holds it (fog[0] the
plane's, fog[1] the atmosphere's, fog[2] the planar fog's and the colours)
and fog[3] = { the atmosphere dominant at the eye (0 or 1:
xgpu_vulkan_lt_fog_eye_share), 0, 0, 0 }, for the eye given (lt2's lane V,
for recordings without the stream's fog record); 0 where the window has no
fog */
int xgpu_vulkan_lt_fog_now(const float eye[3], float fog[4][4])
{
	memset(fog[3], 0, sizeof(fog[3]));
	indirect_fog(eye, (float (*)[4])fog);
	fog[3][0] = indirect.fog_dominant;
	return fog[1][2] > 0.0f || fog[2][1] > 0.0f;
}

/* the fog screen's depth ramp now (xgpu_vulkan_lt_fog_screen_ramp's: near,
far, the near density over the far, the colour; all zero none), for lt2's
lane V */
void xgpu_vulkan_lt_fog_screen_now(float ramp[4])
{
	memcpy(ramp, indirect.fog_screen, sizeof(indirect.fog_screen));
}
