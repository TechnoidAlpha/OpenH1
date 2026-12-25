/*
XGPU_VULKAN_RT_INTERNAL.H

Shared internal state, constants, structures, and module-to-module prototypes
for the ray-traced scene modules (xgpu_vulkan_rt*.c).

Render thread alone, as the core.
*/
#ifndef XGPU_VULKAN_RT_INTERNAL_H
#define XGPU_VULKAN_RT_INTERNAL_H

#include "xgpu.h"
#include "xgpu_spirv.h"
#include "xgpu_stream.h"
#include "xgpu_vulkan.h"
#include "xgpu_vulkan_rt.h"
#include "xgpu_vulkan_lt.h"
#include "xgpu_vulkan_lt2.h"
#include "xgpu_vulkan_lt2_materials.h"
#include "xgpu_vulkan_scenery.h"
#include "xgpu_vulkan_terrain.h"
#include "rt_mesh_refine.h"
#include "xgpu_vulkan_sim_world.h"
#include "xgpu_vulkan_textures.h"
#include "host.h"
#include "host_load_trace.h"
/* (the scene's records start at RT_HIT_SCENE, below: lt/scene_records.glsl) */
#define SCENE_RECORDS_AT RT_HIT_SCENE
#include "lt/scene_records.glsl"
#include "xgpu_vulkan_lt_lights.h"
#include "xgpu_vulkan_lt2.h"

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* (xgpu_vulkan_lt.h's, whose xgpu.h this file leaves out: the light
transport's mode, 0 off; the objects' opacity follows it, rt_instance_of) */
int xgpu_vulkan_lt_mode(void);
/* (xgpu_vulkan.c's shared pipeline cache, populated after device_make) */
VkPipelineCache xgpu_vulkan_pipeline_cache(void);
/* (xgpu_vulkan_textures.c's cached mip-0 minimum alpha [0..255], or -1 if unknown) */
int xgpu_vulkan_texture_stage_min_alpha(const struct xgpu_stream_texture_stage *stage);

/* ---------- constants */

enum
{
	/* the scenes in turn: a scene stays the current one, read by every
	pass that traces (xgpu_vulkan_rt_scene), until the next build replaces
	it, so it is read by the frame it was built in and by the next one up
	to that one's build. When the render thread builds frame k's scene, the
	game's pacing lets the frames from k - XGPU_STREAM_FRAMES_IN_FLIGHT on
	be unfinished (host_render_stream.c's guest wait), and those read the
	scenes built from frame k - XGPU_STREAM_FRAMES_IN_FLIGHT - 1 on: one
	scene more than the frames in flight, and the one built now. With one
	fewer (3), the build waited for frame k - 2, which the pacing lets the
	GPU still have: the render thread held a frame tighter than the game's
	own bound, every frame of a GPU-bound play. A display that bounds the
	frames tighter (vsync's FIFO: frames_ahead_update) leaves one spare */
	/* (ten scenes: enough headroom for in-flight frames plus mailbox/immediate
	swapchain slack so the render thread never stalls waiting for a scene slot) */
	RT_SCENES = XGPU_STREAM_FRAMES_IN_FLIGHT + 8u,
	/* the meshes' storage's buffers, each at least so large */
	RT_CHUNKS = 64,
};

#define RT_CHUNK_BYTES ((VkDeviceSize)16 << 20)
/* the hit table's records (words): each mesh's (four: its corners' first
word, its attributes', its triangles' materials' (two to a word, the
first low), its opaque triangles' count), each material's (sixteen), then
the meshes' data; and the hit sets in turn */
#define RT_HIT_MESH 0u
#define RT_HIT_MATERIAL (XGPU_STREAM_WORLD_AO_MESHES * 4u)
#define RT_HIT_EVAL (RT_HIT_MATERIAL + XGPU_WORLD_RT_MATERIALS * 16u)
#define RT_HIT_EVAL_FRAME (RT_HIT_EVAL + XGPU_WORLD_RT_MATERIALS * 32u)
/* (the animated values in turn, one copy a frame of RT_EVAL_FRAMES, as the
scenes are: the GPU may still read a frame before's) */
#define RT_EVAL_FRAMES 8u
/* (the instances' colours, a copy for each scene, RT_SCENES: by the
scene's built instance, its entries' first word and count, then the
entries: xgpu_stream.h's XGPU_WORLD_AO_MESH_INSTANCE_COLOURS, rt_scene_colours;
widened to SCENE_INSTANCES_MOST = 8192 to match built instance capacity) */
#define RT_HIT_INSTANCES (RT_HIT_EVAL_FRAME + RT_EVAL_FRAMES * XGPU_WORLD_RT_MATERIALS * 8u)
#define RT_INSTANCE_WORDS (2u * SCENE_INSTANCES_MOST + 3u * XGPU_WORLD_RT_INSTANCE_COLOUR_ENTRIES)
/* (the light tree's model emitters' instances this frame, a copy for each
scene: RT_EMITTER_SLOT_WORDS a slot of the emitters' list, its instance's
transform (row-major 3x4), its built instance's id, a skinned one's
positions' word in the skinning's output (RT_NOT_BUILT a rigid one's), and
a GLOW instance's glows' first word and count (0 another's):
the old light tree's tree_corner, tree_glow, xgpu_vulkan_rt_emitter_slots_at) */
#define RT_EMITTER_SLOT_WORDS 16u
#define RT_EMITTER_SLOTS XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM
#define RT_HIT_EMITTER_SLOTS (RT_HIT_INSTANCES + RT_SCENES * RT_INSTANCE_WORDS)
/* (the frame's glows, a copy each time they are given, RT_EVAL_FRAMES in
turn (the GPU may still read the last's): xgpu_stream.h's struct
xgpu_world_rt_glow, by their instances' order; a GLOW instance's slot's
words 14 and 15 its glows' first word and count, the old light tree's
tree_glow, xgpu_vulkan_rt_emitter_slots_at) */
#define RT_GLOW_COPY (XGPU_WORLD_RT_GLOWS * XGPU_WORLD_RT_GLOW_WORDS)
#define RT_HIT_GLOWS (RT_HIT_EMITTER_SLOTS + RT_SCENES * RT_EMITTER_SLOTS * RT_EMITTER_SLOT_WORDS)
/* (grounded rock scenery ground-contact planes, one copy per scene: up to
XGPU_TERRAIN_MAX_ROCKS entries of 4 floats {dz/dx, dz/dy, z0, valid}, indexed
by ((SCENE_INSTANCE_PREV_FLAGS >> 16) - 1) when SCENE_INSTANCE_ROCK_BIT is set;
xgpu_vulkan_rt_rock_planes_word) */
#define RT_ROCK_PLANE_COPY (XGPU_TERRAIN_MAX_ROCKS * 4u)
#define RT_HIT_ROCK_PLANES (RT_HIT_GLOWS + RT_EVAL_FRAMES * RT_GLOW_COPY)
/* (then the scene's records, lt/scene_records.glsl's: each built instance's (a copy
for each scene), each texture slot's and each mesh's; ~/dev/rt2-scene-records.md) */
#define RT_HIT_SCENE (RT_HIT_ROCK_PLANES + RT_SCENES * RT_ROCK_PLANE_COPY)
_Static_assert(XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM <= SCENE_INSTANCES_MOST &&
	SCENE_INSTANCES_MOST == 8192u &&
	XGPU_WORLD_RT_TEXTURES == SCENE_TEXTURE_SLOTS &&
	SCENE_TEXTURE_OFFSET == 0u &&
	SCENE_MESH_OFFSET == SCENE_TEXTURE_OFFSET + SCENE_TEXTURE_SLOTS * SCENE_TEXTURE_WORDS &&
	XGPU_STREAM_WORLD_AO_MESHES == SCENE_MESHES &&
	XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM <= SCENE_INSTANCE_GLOW_INDEX_MASK + 1u &&
	RT_HIT_INSTANCES < RT_HIT_EMITTER_SLOTS &&
	RT_HIT_EMITTER_SLOTS < RT_HIT_GLOWS &&
	RT_HIT_GLOWS < RT_HIT_ROCK_PLANES &&
	RT_HIT_ROCK_PLANES < RT_HIT_SCENE,
	"lt/scene_records.glsl's layout is the hit table's");
#define RT_GLASS_MESH_FIRST 4048u
#define RT_GLASS_MESH_SLOTS 32u
_Static_assert(RT_GLASS_MESH_FIRST + RT_GLASS_MESH_SLOTS <= XGPU_TERRAIN_CLUTTER_MESH_BASE &&
	RT_SCENES <= SCENE_TEXTURE_SLOTS,
	"glass virtual mesh pool and per-scene glass flag fit safely");
#define RT_HIT_DATA (RT_HIT_SCENE + SCENE_RECORDS_WORDS(RT_SCENES))
/* (the emitters' lists made in turn: one is made again only once the GPU
is done with every frame that read it) */
#define RT_EMITTER_LISTS 4
/* (the list's entries made on the GPU, lt/emitters.comp: rt_emitters_gpu_make.
Its kernel's sets in turn, the most groups a making dispatches (each
invocation then takes every so manyth triangle), and a mesh's ranks that
cannot be had (rt_emitter_statics)) */
#define RT_EMITTERS_SETS 8
#define RT_EMITTERS_GROUPS 1024u
#define RT_NO_RANKS 0xFFFFFFFFu
#define RT_NOT_BUILT 0xFFFFFFFFu
/* a built instance's record (rt_instances_records, lt/instances.comp's) */
#define RT_RECORD_WORDS 5u
/* a moved instance's upload entry (given, built or RT_NOT_BUILT, 12 transform words) */
#define RT_MOVE_WORDS 14u
/* the instances' pass's buffers (lt/instances.comp's bindings) */
#define RT_INSTANCES_BUFFERS 3u
/* (legacy fallback hit descriptor sets when UPDATE_AFTER_BIND is unavailable
or HALO_VK_BINDLESS=0; bindless mode keeps RT_BINDLESS_SETS solely to rotate
cleanly if an SSBO reallocates) */
#define RT_HIT_SETS 12u
#define RT_BINDLESS_SETS RT_HIT_SETS
_Static_assert(RT_BINDLESS_SETS <= RT_HIT_SETS, "bindless hit sets fit in hit_sets");
/* (the objects demoted from still a map: a power of two, kept below 3/4 full) */
#define RT_DEMOTED 4096u
/* (the placed objects' instances held where they first stood, a map's: a
power of two, kept below 3/4 full; rt_held) */
#define RT_HELD 8192u
#define RT_HELD_NONE 0xFFFFFFFFu
/* (one: its object's handle (0 an empty entry) and its place among its
object's instances in the list, its mesh and transform as first given) */
struct rt_held
{
	uint32_t object, ordinal, mesh;
	float transform[3][4];
};
/* (as the shaders read it: xgpu_spirv.h's XGPU_SPIRV_RT_HIT_*, which
xgpu_vulkan_stream.c checks against these) */
/* the skinning (xgpu_vulkan_rt_skin): its frames in turn, the skinned
objects kept at most (one the instances no longer name let go of),
the rest vertices' and the skinned positions' words, a frame's jobs and
matrices' words, and the frames its GPU time is logged over */
#define RT_SKIN_FRAMES 12u
#define RT_SKINNED 1024u
#define RT_SKINNED_HASH 2048u
#define RT_SKIN_RESTS (8u << 20)
#define RT_SKIN_OUTS (8u << 20)
/* (the rest and output buffers start at so many words, and double as they
must, up to RT_SKIN_RESTS and _OUTS: a map's few characters need a few
hundred thousand) */
#define RT_SKIN_FIRST_WORDS (1u << 18)
/* (at most 5 doublings from RT_SKIN_FIRST_WORDS to RT_SKIN_RESTS) */
#define RT_RESTS_COPIES 8u
#define RT_SKIN_FRAME_WORDS (XGPU_WORLD_RT_POSES * 4u + (1u << 19))
#define RT_SKIN_LOGGED 600u
/* sleeping skinned BLAS rebuild: after enough refits (e.g. a ragdoll collapse),
once poses stop changing for RT_SKIN_SLEEP_FRAMES consecutive frames, run a
one-shot full MODE_BUILD_KHR (at most RT_SKIN_REBUILD_BUDGET per frame) */
#define RT_SKIN_SLEEP_REFITS 12u
#define RT_SKIN_SLEEP_FRAMES 8u
#define RT_SKIN_REBUILD_BUDGET 2u
/* GPU bone interpolation buffers (rt_bone_interp.comp): persistent per-mesh
inverse-bind matrices (uploaded once per skinned mesh) and hazard-free
keyframe slots (2 * 64 TRS entries = 4096 B each, updated once per 30 Hz tick) */
#define RT_INV_BIND_WORDS (1u << 19)
#define RT_KF_SLOTS 1024u
#define RT_KF_SLOT_WORDS (2u * XGPU_WORLD_RT_POSE_NODES * 8u)
#define RT_INTERP_JOB_WORDS 12u
/* previous-frame instance motion history table (SCENE_INSTANCE_PREV) */
#define RT_PREV_INST_HASH 8192u
struct rt_prev_inst
{
	uint32_t object;
	uint32_t mesh;
	uint32_t ordinal;
	uint32_t skinned;
	float transform[3][4];
	uint8_t used;
};
/* the scene's memory is logged every so many frames (rt_memory_log) */
#define RT_MEMORY_LOGGED 1800u
/* the new textures found a frame at most (each may be read from the guest) */
#define RT_TEXTURES_FOUND 16u
/* the textures' slots: the scene's, then the fog screen's layers' maps
(xgpu_vulkan_rt_fog_screen_maps), which the game's slots never name.
Host-managed bindless images (e.g. Track 4 surface synth normal/ORM maps)
allocate from [RT_HOST_TEX_FIRST .. XGPU_WORLD_RT_TEXTURES - 1] (640..1023),
never colliding with guest slots 1..639. */
#ifndef RT_HOST_TEX_FIRST
#define RT_HOST_TEX_FIRST 640u
#endif
#define RT_HOST_TEX_COUNT (XGPU_WORLD_RT_TEXTURES - RT_HOST_TEX_FIRST)
_Static_assert(RT_HOST_TEX_FIRST > 0u && RT_HOST_TEX_FIRST < XGPU_WORLD_RT_TEXTURES && RT_HOST_TEX_COUNT == 384u,
	"host bindless texture range inside XGPU_WORLD_RT_TEXTURES");
#define RT_TEXTURE_SLOTS (XGPU_WORLD_RT_TEXTURES + XGPU_VULKAN_RT_FOG_SCREEN_LAYERS)
_Static_assert(XGPU_VULKAN_RT_GELS == XGPU_WORLD_RT_TEXTURES,
	"a gel entry a scene texture slot (lt/lt2_lights.glsl's lt2_gel_cubes)");
_Static_assert(XGPU_VULKAN_RT_FOG_SCREEN_SLOT == XGPU_WORLD_RT_TEXTURES, "the fog screen's slots past the scene's");
/* a mesh of so many triangles has a buffer of its own, and is compacted */
#define RT_OWN_TRIANGLES 1024u
/* the most meshes compacted at once (the compacted sizes' queries) */
#define RT_COMPACTED 64u
/* a build logged has a mesh of so many triangles */
#define RT_LOGGED_TRIANGLES 2048u
/* an acceleration structure's offset in its buffer (the specification's) */
#define RT_STRUCTURE_ALIGNMENT 256u
/* the submissions a structure the current scene may name is kept past its
own at most (rt_garbage_collect) */
#define RT_NAMED_HELD 64u

/* ---------- structures */

/* the opacity micromaps' (rt_omm_*): a mesh's state, the most subdivision
levels a triangle's map takes (VK_EXT_opacity_micromap's 4-state maps go to
12 on the devices that have them: the device's own most is taken where it
is fewer), and the classifying kernel's sets in turn */
#define RT_OMM_NONE 0
#define RT_OMM_WANTED 1
#define RT_OMM_MADE 2
#define RT_OMM_LEVELS 13
/* a micromap build's triangles' entries from a multiple of this many (256
bytes: VkMicromapTriangleEXT is 8) */
#define RT_OMM_TRIANGLES_ALIGN 32u
_Static_assert(sizeof(VkMicromapTriangleEXT) * RT_OMM_TRIANGLES_ALIGN == 256, "a micromap's triangles at 256 bytes");
#define RT_OMM_SETS 8

/* a block of memory the smaller buffers are bound into (rt_buffer_make):
its memory type, mapped where it is host-visible, and its free ranges in
order of their offsets */
struct rt_block
{
	VkDeviceMemory memory;
	VkDeviceSize size;
	uint32_t type;
	void *mapped;
	struct rt_range
	{
		VkDeviceSize offset, size;
	} *free;
	uint32_t free_count, free_capacity;
	struct rt_block *next;
};

/* a buffer with its device address (mapped where it is host-visible), in a
range of a block (block: its offset and the bytes taken) or of memory of
its own (block NULL) */
struct rt_buffer
{
	VkBuffer buffer;
	VkDeviceMemory memory;
	VkDeviceAddress address;
	VkDeviceSize size;
	void *mapped;
	struct rt_block *block;
	VkDeviceSize offset, taken;
	int host_cached;
};

struct rt_mesh
{
	VkAccelerationStructureKHR structure;
	VkDeviceAddress address;
	uint32_t count;
	/* its bounding sphere in its own space (a skinned one's at rest): the
	scene's refit's test, rt_scene_refits */
	float centre[3], radius;
	/* its triangles until it is built (NULL after) */
	float *triangles;
	int built;
	/* (RT_OWN_TRIANGLES or more) its own buffer; its structure's bytes; its
	compacted size's query (its index plus one: asked, not yet read), and
	whether it was asked */
	struct rt_buffer own;
	VkDeviceSize bytes;
	uint32_t compacting;
	int compaction_asked;
	/* (an indexed one: xgpu_vulkan_rt_mesh_indexed) its vertices and its
	opaque triangles (the first so many: the rest alpha-tested); its
	positions and corners live in the hit table (rt.hit_buffer) */
	int indexed;
	uint32_t vertex_count, opaque_count;
	/* (a skinned one: xgpu_vulkan_rt_skin) its rest vertices' first word in
	the rest buffer, its corners for its objects' builds, and its nodes'
	default inverses (the model's space into each node's) */
	int skinned;
	uint32_t rest_at;
	uint32_t inv_bind_at;
	struct rt_buffer corners;
	uint32_t node_count;
	float (*inverses)[3][4];
	/* (Mode 0 hardware raster single-skinning: D3D8 vertex buffer mirror ID ->
	concatenated vertex slice in this skinned mesh) */
	struct xgpu_world_rt_skinned_part *parts;
	uint32_t part_count;
	/* (an indexed one with alpha-tested triangles, where the device has
	opacity micromaps: rt_omm_*) its micromap: RT_OMM_WANTED until its
	maps are found (its vertices' map coordinates and those triangles'
	materials kept till then, and a posed one's positions and corners),
	RT_OMM_MADE once made; the micromap, its storage, its triangles'
	indices into it and their link, which its alpha-tested geometry names
	at each build */
	int omm;
	float *omm_uvs;
	uint16_t *omm_materials;
	VkMicromapEXT micromap;
	struct rt_buffer micromap_storage, micromap_indices;
	VkMicromapUsageEXT micromap_usages[RT_OMM_LEVELS];
	VkAccelerationStructureTrianglesOpacityMicromapEXT micromap_link;
	/* (an indexed one the emitters' list has taken: rt_emitter_statics)
	its triangles' materials, a (material, its triangles) pair each, by
	material, and their count; and the hit table's word of its triangles'
	ranks (each the number of its triangles before it with its material:
	0 not yet found, RT_NO_RANKS where they cannot be had) */
	uint32_t (*emitter_materials)[2];
	uint32_t emitter_material_count, emitter_ranks;
	/* canonical 128-bit content hash (count, vertices, indices, normalized
	materials, positions, UVs): computed lazily on first demand from hit_words */
	uint64_t content_hash[2];
	int content_hash_valid;
	/* 1 if any triangle of this mesh references a material with XGPU_WORLD_RT_MATERIAL_TWO_SIDED */
	uint8_t has_two_sided;
	/* 1 if geometry was replaced on the 64-bit host by rt_mesh_refine (Classic D3D8 vb_id parts do not match) */
	uint8_t host_refined;
	/* Separated transparent-glass BLAS (rigid indexed meshes with XGPU_WORLD_RT_MATERIAL_TRANSPARENT):
	 * [0..opaque_count) opaque, [opaque_count..cutout_end) alpha-cutout (main BLAS),
	 * [cutout_end..count) transparent (glass_structure, indexed via virtual glass_mesh_id whose
	 * RT_HIT_MESH record[3] = cutout_end). Pure-transparent meshes (cutout_end == 0) need no
	 * companion BLAS and set pure_transparent = 1. */
	uint32_t cutout_end;
	uint32_t glass_mesh_id;
	uint32_t glass_src_corners;
	uint8_t pure_transparent;
	VkAccelerationStructureKHR glass_structure;
	VkDeviceAddress glass_address;
	struct rt_buffer glass_own;
	VkDeviceSize glass_bytes;
};

/* a skinned object (its key's): its mesh, its structure (refit from the
second time it is skinned), where its skinned positions are in the
skinning's output (RT_NO_OUT: none yet), its nodes' frames as last given
(their count) and whether they are yet to be skinned, and the skinning
transforms it was last skinned in (not skinned again while it holds them:
a biped standing still while it moves about). Kept while the instances
name it (xgpu_vulkan_rt_instances) */
#define RT_NO_OUT 0xFFFFFFFFu
struct rt_skinned
{
	uint32_t owner, mesh;
	VkAccelerationStructureKHR structure;
	VkDeviceAddress address;
	struct rt_buffer own;
	VkDeviceSize bytes, update_scratch;
	VkAccelerationStructureBuildSizesInfoKHR cached_sizes;
	uint32_t cached_vertex_count, cached_opaque_count, cached_tri_count, cached_part_count;
	int cached_omm, sizes_cached;
	uint32_t out_at, vertex_count;
	int built, due, named;
	/* (sleeping BLAS rebuild: refits accumulated since last full build,
	consecutive static frames since last pose change, and whether a one-shot
	full MODE_BUILD_KHR is queued to restore SAH quality after settling) */
	uint32_t refit_count, static_frames;
	uint8_t needs_rebuild;
	uint8_t first_person;
	uint8_t camo_only;
	uint8_t blas_due;
	uint64_t last_skin_serial;
	uint64_t last_blas_serial;
	float frames[XGPU_WORLD_RT_POSE_NODES][3][4];
	uint32_t frame_count;
	float last[XGPU_WORLD_RT_POSE_NODES][3][4];
	uint32_t node_count;
	/* GPU bone interpolation state (XGPU_STREAM_WORLD_RT_KEYFRAMES) */
	int gpu_interp;
	int in_frustum;
	uint32_t kf_slot;
	uint64_t kf_used_serial;
	uint64_t kf_generation, last_kf_generation;
	float kf_t_frac, last_kf_t_frac;
	uint32_t kf_flags, last_kf_flags;
	float kf_pos_offset[3];
	struct xgpu_world_rt_trs root_prev_trs, root_curr_trs;
	float root_transform[3][4];
	float prev_root_transform[3][4];
	float committed_root_transform[3][4];
	int root_valid;
	int prev_root_valid;
	/* double-buffered skinning output sync tracking (rt.outs[0] / rt.outs[1]) */
	uint64_t skin_version;
	uint64_t out_buf_version[2];
};

struct rt_scene
{
	VkAccelerationStructureKHR structure;
	struct rt_buffer storage, instances;
	VkDeviceSize scratch_offset;
	uint32_t capacity;
	/* the last submission that reads it */
	uint64_t used;
	/* (built: its instances' count, which a refit of it keeps) */
	int built;
	uint32_t count;
	/* (a scene's, with the instances written on the GPU: rt_instances_*)
	its upload (four words of the pass's, the records, the moves) and the
	records' version it holds */
	struct rt_buffer upload;
	uint64_t records_version;
	/* (cached buffers last written to rt.instances_sets[which]: skips per-frame
	vkUpdateDescriptorSets when buffer handles are unchanged) */
	VkBuffer instances_bound[RT_INSTANCES_BUFFERS];
	/* (a scene's) its copy of the instances' colours in the hit table as
	last written: the colours', the records' and the hit table's versions
	(rt_scene_colours) */
	uint64_t colours_key[3];
	/* (a scene's) its copy of Layer 3 instanced clutter records in the hit table as
	last written: (clutter_version, records_version, hit_table_version) so steady-state
	refit frames skip the clutter record write/memcmp loop completely */
	uint64_t clutter_records_key[3];
};

struct rt_garbage
{
	uint64_t serial;
	struct rt_buffer buffer;
	VkAccelerationStructureKHR structure;
	VkMicromapEXT micromap;
	/* (a mesh's or skinned object's structure: the scene current as it was
	let go of (its index plus one, 0 none) and its generation then) */
	uint32_t scene;
	uint64_t generation;
};

/* ---------- globals */

/* buffer host-visibility modes for rt_buffer_make */
#define RT_HOST 1
#define RT_HOST_NEAR 2
#define RT_HOST_NEAR_CACHED 3

struct rt_state
{
	int ready, flip;
	VkDevice device;
	VkPhysicalDeviceMemoryProperties memory;
	uint32_t scratch_alignment;
	/* the stages its hit set is read by besides the fragment and compute
	ones (xgpu_vulkan_rt_device's) */
	VkShaderStageFlags stages;
	PFN_vkCreateAccelerationStructureKHR create;
	PFN_vkDestroyAccelerationStructureKHR destroy;
	PFN_vkGetAccelerationStructureBuildSizesKHR sizes;
	PFN_vkCmdBuildAccelerationStructuresKHR build;
	PFN_vkGetAccelerationStructureDeviceAddressKHR structure_address;
	PFN_vkGetBufferDeviceAddress buffer_address;
	PFN_vkCreateBuffer create_buffer;
	PFN_vkDestroyBuffer destroy_buffer;
	PFN_vkGetBufferMemoryRequirements requirements;
	PFN_vkAllocateMemory allocate;
	PFN_vkFreeMemory free_memory;
	PFN_vkBindBufferMemory bind;
	PFN_vkMapMemory map;
	PFN_vkCmdPipelineBarrier barrier;
	PFN_vkCmdPipelineBarrier2 barrier2;
	PFN_vkCmdFillBuffer fill;
	PFN_vkCmdCopyBuffer copy_buffer;
	PFN_vkCreateQueryPool create_queries;
	PFN_vkDestroyQueryPool destroy_queries;
	PFN_vkCmdResetQueryPool reset_queries;
	PFN_vkCmdWriteTimestamp timestamp;
	PFN_vkGetQueryPoolResults query_results;
	/* (a logged build's) its GPU time's two timestamps (VK_NULL_HANDLE: not
	timed), whether they are yet to be read (once the GPU is done with its
	submission), and a timestamp's nanoseconds; the meshes' structures'
	bytes so far */
	VkQueryPool times;
	int timed;
	uint64_t timed_serial;
	float timestamp_period;
	VkDeviceSize structure_bytes;
	/* the meshes' structures' bytes now (less those let go of and what
	compaction saved), and the most they have been this map */
	VkDeviceSize live_bytes, live_most;
	/* the compacted sizes asked (the meshes' ids; 0 one let go of since),
	read once the GPU is past the submission that asked */
	PFN_vkCmdWriteAccelerationStructuresPropertiesKHR properties;
	PFN_vkCmdCopyAccelerationStructureKHR copy;
	VkQueryPool compacted_sizes;
	uint32_t compacted_ids[RT_COMPACTED], compacted_count;
	uint64_t compacted_serial;
	/* what a hit reads: the hit table (its words, those used, the buffer
	they are copied into), the materials written, the textures' slots (as
	described, and the view each was last found as), the stand-in, the
	sampler; the hit sets' layout, pool and sets (each its contents'
	version and the last submission that read it), the version now, the
	last set handed out, and the submission the textures were last found
	for */
	PFN_vkCreateDescriptorSetLayout create_layout;
	PFN_vkDestroyDescriptorSetLayout destroy_layout;
	PFN_vkCreateDescriptorPool create_pool;
	PFN_vkDestroyDescriptorPool destroy_pool;
	PFN_vkAllocateDescriptorSets allocate_sets;
	PFN_vkUpdateDescriptorSets update_sets;
	uint32_t *hit_words;
	int hit_uma_direct;
	uint32_t hit_used, hit_capacity;
	struct rt_buffer hit_buffer;
	/* lt2's bake's lattice (xgpu_vulkan_rt_store_lattice): the structure's
	mesh it is of (0 none), its texels and the most it was made for */
	uint32_t store_mesh, store_texels, store_most;
	/* (its share by the lightmap's texel: every lit triangle's page size
	known when it was made; else one spacing, made again once they are) */
	int store_by_lightmap;
	/* the level's emitters' list in the hit table (xgpu_vulkan_rt_emitters): its
	word, its count, its generation; the materials' evaluations' changes */
	uint32_t emitters_at, emitters_count, emitters_generation;
	uint64_t evals_serial;
	/* (what the list is made from, as words: this frame's and those it was
	last made from, their counts (made: 0 none), compared:
	xgpu_vulkan_rt_emitters) */
	uint32_t *emitter_sources_now, *emitter_sources_made;
	uint32_t emitter_sources_count, emitter_sources_made_count, emitter_sources_room;
	/* (the lists' room in turn: its word, its words, the last submission
	that read it; the one now) */
	struct { uint32_t at, capacity; uint64_t used; } emitter_lists[RT_EMITTER_LISTS];
	int emitter_list;
	/* (the list's model instances, its slots: each an (owner, mesh) pair,
	by owner then mesh) */
	uint32_t (*emitter_slots)[2];
	/* (the list's sources in its order: mesh, owner, index) */
	uint32_t (*emitter_order)[3];
	/* (the objects' keys the list holds: mesh, owner, material, glow, in
	that order; kept as objects come and go) and the meshes' changes */
	uint32_t (*emitter_keys)[4];
	uint32_t emitter_key_count;
	/* (emitter_keys' changes: each one counted) */
	uint32_t emitter_keys_version;
	uint64_t meshes_serial;
	uint32_t emitter_slot_count;
	/* (the list's entries made on the GPU: rt_emitters_gpu_make) its kernel's
	layout, pipeline layout, pipeline, pool and sets (each its last
	submission); 1 where it cannot be had (HALO_RT_EMITTERS_CPU=1 asks for
	the CPU's making, checking); the current list's jobs (kept while it is
	the list: a larger hit table has its entries made again, from them:
	rt_emitters_gpu_again), their triangles, and whether the current list's
	entries are the GPU's */
	VkDescriptorSetLayout emitters_layout;
	VkPipelineLayout emitters_pipeline_layout;
	VkPipeline emitters_pipeline;
	VkDescriptorPool emitters_pool;
	VkDescriptorSet emitters_sets[RT_EMITTERS_SETS];
	uint64_t emitters_set_used[RT_EMITTERS_SETS];
	int emitters_gpu_failed, emitters_gpu;
	struct rt_buffer emitters_jobs;
	uint32_t emitters_jobs_triangles;
	PFN_vkCmdPushConstants push_constants;
	/* (each given instance's built id in the current scene, or
	RT_NOT_BUILT) */
	uint32_t built_of[XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM];
	unsigned char hit_materials[XGPU_WORLD_RT_MATERIALS];
	unsigned char eval_arrived[XGPU_WORLD_RT_MATERIALS];
	/* Detected Xbox default stand-in bitmap RT texture slots (0 = not yet seen) */
	uint32_t default_2d_slot;
	uint32_t default_add_slot;
	uint32_t default_detail_slot;
	uint32_t default_bump_slot;
	/* Host-managed bindless images in top range [RT_HOST_TEX_FIRST .. XGPU_WORLD_RT_TEXTURES - 1] */
	struct xgpu_vulkan_image *host_images[RT_HOST_TEX_COUNT];
	/* (the animated values' copy this frame's: xgpu_vulkan_rt_material_frame) */
	uint32_t eval_frame;
	/* (the glows' copy now, and each given instance's glows in it: their
	first and count, xgpu_vulkan_rt_glows) */
	uint32_t glow_copy, glows_kept;
	uint16_t glow_first[XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM], glow_count[XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM];
	/* (each GLOW instance's first glow's material: lt2's glows' logs name it) */
	uint16_t glow_material[XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM];
	struct xgpu_stream_texture_stage textures[RT_TEXTURE_SLOTS];
	/* (each evaluated material's maps' slots, as its record holds them:
	xgpu_vulkan_rt_material_map) */
	uint16_t eval_slots[XGPU_WORLD_RT_MATERIALS][XGPU_WORLD_RT_EVAL_MAPS];
	VkImageView texture_views[RT_TEXTURE_SLOTS];
	/* (the hit version from which each slot's view is the one it names now,
	and from which every slot's is (a set made again, the stand-in or the
	sampler made): a hit set written at an earlier version names an older
	one, so writing a set again writes only the slots changed since its
	own version, rt_texture_changed, xgpu_vulkan_rt_hit_set) */
	uint64_t texture_versions[RT_TEXTURE_SLOTS], textures_all_version;
	/* (each slot's cube map's view, a light's gel: VK_NULL_HANDLE none;
	the gels' entries, one a slot) and their stand-in, a white cube */
	VkImageView cube_views[RT_TEXTURE_SLOTS];
	struct xgpu_vulkan_image *cube_stand_in;
	struct xgpu_vulkan_image *stand_in;
	struct xgpu_vulkan_image *stand_in_black;
	struct xgpu_vulkan_image *stand_in_flat_normal;
	/* Per-slot semantic usage bitmask so unresolved/evicted mask and normal
	 * slots fall back to stand_in_black / stand_in_flat_normal instead of white. */
	unsigned char texture_usage[RT_TEXTURE_SLOTS];
	/* Cached minimum mip-0 alpha byte per texture slot for exact Geometry 0
	 * promotion (VK_GEOMETRY_OPAQUE_BIT_KHR): 0 = untested, 1..256 = (min_alpha + 1),
	 * 257 = unreadable/conservative. */
	uint16_t texture_min_alpha[RT_TEXTURE_SLOTS];
	VkSampler sampler, gel_sampler;
	int update_after_bind;
	VkDescriptorSetLayout hit_layout;
	VkDescriptorPool hit_pool;
	VkDescriptorSet hit_sets[RT_HIT_SETS];
	uint64_t hit_set_versions[RT_HIT_SETS], hit_set_used[RT_HIT_SETS];
	/* (bindless UPDATE_AFTER_BIND state: per-parity cached descriptor sets so
	toggling rt.outs_parity between 0 and 1 reuses already-populated sets with
	zero vkUpdateDescriptorSets calls in steady-state gameplay) */
	VkBuffer hit_set_table[RT_HIT_SETS], hit_set_skinned[RT_HIT_SETS], hit_set_skinned_prev[RT_HIT_SETS];
	VkDeviceSize hit_set_table_size[RT_HIT_SETS], hit_set_skinned_size[RT_HIT_SETS], hit_set_skinned_prev_size[RT_HIT_SETS];
	uint64_t hit_set_ssbo_gen[RT_HIT_SETS], hit_set_tex_gen[RT_HIT_SETS];
	uint64_t hit_ssbo_generation, hit_tex_generation, hit_table_version;
	int hit_parity_set[2];
	int hit_bindless_seeded, hit_bindless_sync_all;
	unsigned char tex_dirty[RT_TEXTURE_SLOTS];
	uint16_t dirty_tex_slots[RT_TEXTURE_SLOTS];
	uint32_t dirty_tex_count;
	unsigned char gel_dirty[XGPU_VULKAN_RT_GELS];
	uint16_t dirty_gel_slots[XGPU_VULKAN_RT_GELS];
	uint32_t dirty_gel_count;
	uint64_t hit_version, textures_serial;
	uint64_t textures_unresolved[(RT_TEXTURE_SLOTS + 63u) / 64u];
	uint32_t textures_unresolved_count, texture_max_slot, texture_keepalive_cursor;
	int omm_wanted_any;
	int hit_current;
	/* the skinning: its pipeline (made at its first use), the rest
	vertices' buffer (words used), the output's (its slots: bump, then the
	freed ones taken again by size), the frames' jobs and matrices in turn
	(each its last submission), the refits' scratch, the frame's poses, the
	skinned objects, and (debug.pass_times-like) its GPU time's timestamps */
	PFN_vkCreateShaderModule create_module;
	PFN_vkDestroyShaderModule destroy_module;
	PFN_vkCreatePipelineLayout create_pipeline_layout;
	PFN_vkDestroyPipelineLayout destroy_pipeline_layout;
	PFN_vkCreateComputePipelines create_compute;
	PFN_vkDestroyPipeline destroy_pipeline;
	PFN_vkCmdBindPipeline bind_pipeline;
	PFN_vkCmdBindDescriptorSets bind_sets;
	PFN_vkCmdDispatch dispatch;
	/* the opacity micromaps (rt_omm_*): on where the device has them, its
	4-state maps' most levels, the functions, the classifying kernel's
	pipeline (made at its first use) and sets (each its last submission),
	and each material's record as given (its alpha map's slot, cutoff and
	scale, and whether it is transparent) */
	int micromaps, omm_failed;
	uint32_t micromap_levels;
	PFN_vkCreateMicromapEXT create_micromap;
	PFN_vkDestroyMicromapEXT destroy_micromap;
	PFN_vkCmdBuildMicromapsEXT build_micromaps;
	PFN_vkGetMicromapBuildSizesEXT micromap_sizes;
	VkDescriptorSetLayout omm_layout;
	VkPipelineLayout omm_pipeline_layout;
	VkPipeline omm_pipeline, omm_windows_pipeline;
	VkDescriptorPool omm_pool;
	VkDescriptorSet omm_sets[RT_OMM_SETS];
	uint64_t omm_set_used[RT_OMM_SETS];
	struct xgpu_world_rt_material materials_kept[XGPU_WORLD_RT_MATERIALS];
	int skin_failed;
	VkDescriptorSetLayout skin_layout;
	VkPipelineLayout skin_pipeline_layout;
	VkPipeline skin_pipeline;
	VkDescriptorPool skin_pool;
	VkDescriptorSet skin_sets[RT_SKIN_FRAMES];
	struct rt_buffer skin_frames[RT_SKIN_FRAMES];
	uint64_t skin_frame_used[RT_SKIN_FRAMES];
	/* GPU bone interpolation pipeline & persistent buffers (rt_bone_interp.comp) */
	int interp_failed;
	VkDescriptorSetLayout interp_layout;
	VkPipelineLayout interp_pipeline_layout;
	VkPipeline interp_pipeline;
	VkDescriptorPool interp_pool;
	VkDescriptorSet interp_sets[RT_SKIN_FRAMES];
	struct rt_buffer interp_jobs[RT_SKIN_FRAMES];
	struct rt_buffer interp_roots[RT_SKIN_FRAMES];
	struct rt_buffer inv_binds;
	uint32_t inv_binds_used;
	struct rt_buffer keyframes;
	uint32_t kf_slots_used;
	struct { uint32_t slot; uint64_t serial; } kf_free[RT_KF_SLOTS];
	uint32_t kf_free_count;
	struct rt_buffer rests, outs[2], skin_scratch;
	uint32_t outs_parity;
	uint64_t outs_parity_serial;
	uint64_t outs_sync_serial;
	uint64_t skin_built_serial;
	uint64_t skin_ver_counter;
	/* (the hit sets' skinning output until it is made: rt_hit_set) */
	struct rt_buffer skin_stand_in;
	uint32_t rests_used, outs_used, outs_wanted;
	/* (pending GPU copies from previous rest buffers after rt_rests_room
	grew rt.rests: flushed in rt_skin before the skinning compute pass) */
	struct { struct rt_buffer src; VkDeviceSize offset, size; } rests_copies[RT_RESTS_COPIES];
	uint32_t rests_copy_count;
	struct rt_slot { uint32_t at, count; } free_outs[RT_SKINNED];
	uint32_t free_out_count;
	struct rt_skinned *skinned[RT_SKINNED];
	uint32_t skinned_count;
	uint16_t skinned_hash[RT_SKINNED_HASH];
	/* (some object's pose is yet to be skinned: the scene built again) */
	int skin_due;
	/* (camera eye and frustum basis cached for frustum-aware skinning cadence) */
	float eye[3];
	int eye_valid;
	float cam_eye[3], cam_fwd[3], cam_rx[3], cam_ry[3];
	float cam_tan_x, cam_tan_y, cam_off_x, cam_off_y, cam_sec_x, cam_sec_y;
	int camera_valid;
	/* (previous-frame instance motion history keyed by (object, mesh, ordinal)) */
	struct rt_prev_inst *prev_inst[2];
	uint32_t prev_inst_cur;
	uint64_t prev_inst_serial;
	/* (sleeping skinned BLAS rebuild: last frame serial checked for sleep,
	and last frame serial + count of budgeted one-shot full rebuilds) */
	uint64_t skin_sleep_serial, skin_rebuild_serial;
	uint64_t root_latch_frame;
	uint32_t skin_rebuild_count;
	VkQueryPool skin_times;
	int skin_timed;
	uint64_t skin_timed_serial;
	double skin_ms;
	uint32_t skin_samples, skin_objects, skin_refits, skin_counted;
	/* the meshes (by id) and those not yet built */
	struct rt_mesh *meshes[XGPU_STREAM_WORLD_AO_MESHES];
	uint32_t pending;
	/* Virtual mesh ID pool [RT_GLASS_MESH_FIRST..RT_GLASS_MESH_FIRST+RT_GLASS_MESH_SLOTS) for
	 * separated transparent-glass companion BLASes (strictly below XGPU_TERRAIN_CLUTTER_MESH_BASE). */
	uint16_t glass_mesh_owner[RT_GLASS_MESH_SLOTS];
	int glass_separated;
	uint32_t glass_built[XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM];
	uint32_t glass_built_given[XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM];
	uint32_t glass_built_count;
	uint32_t glass_built_of[XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM];
	uint32_t glass_trans_instances;
	/* Layer 3: 12 static rasterized micro-clutter prototypes (HitTable-only, NOT in RT TLAS)
	 * + per-instance transforms & triple-buffered 1x-per-instance physics trails in HitTable. */
	struct xgpu_terrain_clutter_instance clutter_insts[XGPU_TERRAIN_CLUTTER_MAX_INSTANCES];
	uint32_t clutter_inst_count;
	uint32_t clutter_built[XGPU_TERRAIN_CLUTTER_MAX_INSTANCES];
	uint32_t clutter_built_src[XGPU_TERRAIN_CLUTTER_MAX_INSTANCES];
	uint32_t clutter_built_count;
	uint32_t clutter_inst_hit_base[2];
	uint32_t clutter_inst_hit_parity;
	uint64_t clutter_inst_hit_serial[2];
	uint32_t clutter_trail_hit_base[3];
	uint32_t clutter_trail_hit_parity;
	uint64_t clutter_trail_hit_serial[3];
	uint32_t clutter_trail_active_word;
	uint64_t clutter_inst_gen;
	uint32_t clutter_trail_words[XGPU_TERRAIN_CLUTTER_MAX_INSTANCES];
	uint64_t clutter_version;
	uint32_t clutter_proto_biome;
	int clutter_protos_uploaded;
	uint32_t clutter_mat_biome;
	int clutter_mat_uploaded;
	uint32_t terrain_scenery_seen_bsp;
	/* the meshes' storage: its buffers, and what of the last is taken */
	struct rt_buffer chunks[RT_CHUNKS];
	uint32_t chunk_count;
	VkDeviceSize chunk_used;
	/* the instances given (the last list, with the moves since), and
	whether they were built since */
	struct xgpu_world_ao_instance *given;
	uint32_t given_count, given_capacity;
	int given_new;
	/* whether the scenes' objects are built with their geometries' own
	opacity (the light-transport pass: rt_instance_of), as last built */
	int objects_opaque;
	/* the frame's instances' colours as given (words; their count), in
	the given instances' order; and where the current scene's copy starts */
	uint32_t *colours;
	uint32_t colour_count;
	uint32_t instances_at;
	/* Dedicated refined FP draw-material aliases (src retail mat -> dedicated R42/R9 mat)
	 * so instance_colours() forwards live SI & CC (e.g. Magnum tritium sights). */
	uint16_t fp_colour_alias_src[4];
	uint16_t fp_colour_alias_dst[4];
	uint32_t fp_colour_alias_count;
	/* the scenes in turn (current: the latest built, -1 none) and the empty
	one */
	struct rt_scene scenes[RT_SCENES], empty;
	int current;
	/* (the instances as the current scene was built and as this build
	makes them, host copies; the scene the next build may refit (its index
	plus one, 0 none); each built instance's world bounding sphere at the
	last full build, by built id; the builds and refits since logged) */
	VkAccelerationStructureInstanceKHR *instances_last, *instances_now;
	uint32_t instances_room, instances_last_count;
	int refit_scene;
	float (*built_spheres)[4];
	uint32_t scene_builds, scene_refits, refit_streak;
	/* the instances written on the GPU (rt_instances_*, lt/instances.comp),
	where its pipelines can be made (else on the CPU): its pipelines (the
	build's, MOVE's), their set's layout, pool and sets (a scene's each),
	whether made or failed; the given instances' transforms kept on the GPU
	(twelve words each, as of the last build that wrote them: all of them
	sent again where transforms_whole); the given instances moved since
	(their indices, each once), the records (rt_instances_records: six
	words a built instance, as of instances_last) and their version; and
	whether the last build was made so (instances_kept: instances_last,
	built_of, the records and the transforms kept are this list's, its
	state other than the moved instances' transforms as of
	instances_seen and meshes_seen) */
	VkPipeline instances_pipelines[2];
	VkPipelineLayout instances_pipeline_layout;
	VkDescriptorSetLayout instances_layout;
	VkDescriptorPool instances_pool;
	VkDescriptorSet instances_sets[RT_SCENES];
	int instances_made, instances_failed;
	struct rt_buffer transforms, gpu_instances;
	int transforms_whole, instances_kept, gpu_instances_valid;
	uint32_t moved[XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM], moved_count;
	unsigned char moved_flags[XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM];
	/* the scene's facts (#1699, lt/scene_records.glsl, ~/dev/rt2-scene-records.md):
	the facts given for the next instances (_INSTANCE_FACTS: count of pairs,
	-1 none), the given instances' (known: their count is the list's), the given
	instances changed since the last xgpu_vulkan_rt_build (each once: moved,
	new; and as of the last build, its flags), the objects demoted (classed
	still, seen to move: open addressing by handle, 0 empty), and the frame's
	change record as the last build made it */
	uint32_t (*facts_next)[2], (*facts)[2];
	int facts_next_count, facts_known;
	uint32_t facts_capacity;
	uint32_t changed[XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM], changed_count;
	unsigned char changed_flags[XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM];
	unsigned char built_flags[XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM];
	int changed_whole;
	uint32_t demoted[RT_DEMOTED];
	uint32_t demoted_count;
	/* (the placed objects' instances as they first stood, XGPU_WORLD_RT_FACT
	_PLACED: rt_held; each given instance's entry, RT_HELD_NONE none) */
	struct rt_held held[RT_HELD];
	uint32_t held_count;
	uint32_t held_of[XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM];
	/* (the lightmap pages' sizes by texture slot, _TEXTURE_FACTS: kept here
	too, for a hit table made after they came) */
	uint32_t lightmap_sizes[SCENE_TEXTURE_SLOTS];
	struct scene_changes changes;
	uint32_t *records;
	uint64_t records_version;
	/* (the instances' state other than their transforms (rt_instance_of's
	every input but the transform: the list, the meshes' and skinned
	objects' structures, the objects' opacity) counted as it changes, and
	as the last records were made; the colours' changes) */
	uint64_t instances_serial, instances_seen, meshes_seen, colours_version;
	struct rt_garbage *garbage;
	uint32_t garbage_count, garbage_capacity;
	/* (the current scene's changes counted: a mesh's or skinned object's
	structure let go of is kept while the scene current then is, which may
	name it, rt_garbage_add_named) */
	uint64_t scene_generation;
	/* (#1765's stress, debug only: HALO_RT_STRICT_MEMORY=1 gives every
	buffer memory of its own, never a block's range, so a buffer let go of is
	unmapped at once and any later read of it faults; HALO_RT_SCENE_REMAKE=N
	makes every Nth scene's structure again as one the instances outgrew is,
	rt_scene_room) */
	int strict_memory;
	uint32_t remake_every, remakes;
	/* the blocks the smaller buffers are bound into (rt_buffer_make) */
	struct rt_block *blocks;
	int failed_said;
	uint32_t memory_frames;
};

extern struct rt_state rt;

/* ---------- internal cross-module prototypes */

/* xgpu_vulkan_rt.c (memory, garbage, light-store lattice) */
int rt_buffer_make(VkDeviceSize size, VkBufferUsageFlags usage, int host, struct rt_buffer *buffer);
void rt_buffer_free(struct rt_buffer *buffer);
void rt_garbage_collect(void);
void rt_garbage_add(const struct rt_buffer *buffer, VkAccelerationStructureKHR structure);
void rt_garbage_add_named(const struct rt_buffer *buffer, VkAccelerationStructureKHR structure);
void rt_store_forget(void);
uint32_t rt_store_structure(void);
void rt_store_hash_words(uint64_t hash[2], const uint32_t *words, uint32_t count);
void rt_store_unfold(uint32_t packed, float n[3]);

/* xgpu_vulkan_rt_blas.c (BLAS storage, build, compaction, opacity micromaps) */
void rt_memory_log(const char *when);
void rt_meshes_release(void);
void rt_build_time_read(void);
void rt_live_bytes(VkDeviceSize added, VkDeviceSize taken);
void rt_meshes_build(VkCommandBuffer commands);
void rt_compaction_ask(VkCommandBuffer commands);
void rt_meshes_compact(VkCommandBuffer commands);
void rt_omm_free(struct rt_mesh *mesh);
int rt_omm_ready(const struct rt_mesh *mesh);
int rt_omm_due(void);
int rt_omm_pipeline_make(void);
void rt_omm_make(VkCommandBuffer commands);
void rt_mesh_glass_release(struct rt_mesh *mesh);
void rt_mesh_prepare_glass_split(uint32_t id, struct rt_mesh *mesh);
int rt_material_alpha_is_solid(uint32_t material);
int rt_mesh_promote_solid_cutouts(uint32_t id, struct rt_mesh *mesh, int allow_reorder);
void rt_meshes_promote_solid_alpha(void);

/* xgpu_vulkan_rt_mesh.c (meshes, hit table, materials, refinement, bindless) */
void rt_mesh_bounds(struct rt_mesh *mesh, const float *points, uint32_t count);
uint32_t rt_hit_room(uint32_t count);
void rt_hit_write(uint32_t at, const void *words, uint32_t count);
void rt_mesh_refine_apply_pending(void);
int rt_hit_sets_make_init(void);
int rt_view_is_stand_in(VkImageView view);
void rt_textures_find_run(void);
int rt_settling_get(void);
void rt_settling_set(int active);

/* xgpu_vulkan_rt_emitters.c (emitters list, GPU emitters compute, object glows) */
int rt_emitters_pipeline_make(void);
void rt_emitters_gpu_again(void);
int rt_object_in_frustum(const struct rt_mesh *mesh, const float transform[3][4]);

/* xgpu_vulkan_rt_skin.c (GPU skinning, bone interpolation, skinned BLAS) */
uint32_t rt_half(float value);
int rt_skinned_mesh_keep(struct rt_mesh *mesh, const float *positions, const uint32_t *indices,
	const uint32_t *skin, const struct xgpu_world_rt_vertex *attributes,
	const float *fp32_normals, const float *fp32_tangents, const float *inverses, uint32_t node_count);
int rt_skin_pipeline_make(void);
int rt_bone_interp_pipeline_make(void);
void rt_skinned_release(uint32_t index);
struct rt_skinned *rt_skinned_find(uint32_t key);
VkBuildAccelerationStructureFlagsKHR rt_blas_data_access_flag(void);
VkPipelineStageFlags rt_ser_stage_bit(void);
void rt_skin(VkCommandBuffer commands);
VkDeviceAddress rt_skinned_address(const struct xgpu_world_ao_instance *given);

/* xgpu_vulkan_rt_scene.c (instances, facts, changes, TLAS, GPU instance writer) */
void rt_moved_clear(void);
const struct rt_held *rt_held_of(uint32_t given);
uint32_t rt_instance_flags(uint32_t given);
void rt_changes_publish(void);
void rt_facts_forget(void);
int rt_instance_of(const struct xgpu_world_ao_instance *given, VkAccelerationStructureInstanceKHR *instance);
int rt_glass_instance_of(const struct xgpu_world_ao_instance *given, VkAccelerationStructureInstanceKHR *instance);
int rt_scene_refits(uint32_t count);
int rt_scene_refits_moved(uint32_t count);
int rt_instances_pipeline_make(void);
int rt_instances_moved_only(void);
void rt_instances_records(uint32_t count);
void rt_instances_lost(void);
int rt_empty_scene(void);
int rt_scene_make(VkCommandBuffer commands, uint64_t serial, uint32_t count, const struct rt_scene *from, int gpu,
	int moved_only);

#endif /* XGPU_VULKAN_RT_INTERNAL_H */
