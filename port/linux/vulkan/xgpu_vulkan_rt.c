/*
XGPU_VULKAN_RT.C

display.ambient_occlusion "ray_traced" in the Vulkan backend (docs/world-ao.md,
"Hardware ray queries"; xgpu_stream.h's WORLD_AO_MESH and _INSTANCES): the
ray-traced scene's acceleration structures, which the occlusion's pass reads
with ray queries (VK_KHR_ray_query, VK_KHR_acceleration_structure) where the
device has them (the core asks for them as it makes the device and starts
this file: xgpu_vulkan_rt_create).

- Each mesh is a bottom-level structure, built once (fast to trace): its
  triangles kept as they come and built at the next frame's scene with any
  others that came, in one call, then let go of. The small ones live in
  large buffers of their own (a map's few hundred, never one allocation
  each), let go of together with the meshes (id 0, a map's end). One of
  RT_OWN_TRIANGLES or more (a level's) has a buffer of its own and is
  compacted once built (its compacted size read a few frames later, never
  waited for, then copied into a buffer of that size, the first let go
  of), so that it can be let go of alone (xgpu_vulkan_rt_mesh_release: the
  level's collision mesh once its render mesh is in the scene).
- The frame's instances are a top-level structure, built again (fast to
  build) before the pass that first reads them: three in turn, each written
  only once the GPU is done with the work that read it. An instance whose
  mesh never came, or whose owner, kind or transform is out of bounds, is
  left out. Its flags: the structure's triangles opaque and either way
  facing; an object's not opaque (so that the pass leaves a pixel's own
  out) and facing front where wound counterclockwise seen from outside
  (HALO_VULKAN_RT_FLIP=1 turns that, to check it).
- The builds go in the early commands (xgpu_vulkan_early_commands), before
  the submission's draws, which the main commands' first barrier orders
  after them; they never end a pass.
- Until a scene is built, the draws' occlusion set names an empty one.
- A skinned mesh (a biped's: its joints blend two nodes) has no structure
  of its own: its rest vertices go into the rest buffer, its nodes' default
  inverses are kept, and each object of it (its key's) has its own. The
  game sends an object's node frames only as they change; its skinning
  transforms are made from them here (the first node's inverse, the node,
  its default inverse), and it is skinned in the early commands by a
  compute pass (xgpu_spirv_rt_skin: the game's linear blend of two nodes)
  into the output buffer (each vertex's position, normal and tangent:
  what its structure is built from and what a hit on it reads, the hit
  sets' binding 2, its first word in the instance's scene record:
  lt/hit_skinned.glsl), then built once (allowing updates) and refit from
  then on, never built again while its mesh is the same. An object whose
  skinning is what it was last skinned in is neither skinned nor refit. One
  the instances no longer name is let go of. The skinning's and refits' GPU
  time is logged every RT_SKIN_LOGGED frames.
- The scene (the top level) is built again only when the instances change:
  the game sends the whole list as its set changes and the moved instances'
  transforms otherwise (WORLD_AO_MESH _INSTANCE_MOVES), and nothing on a
  frame where nothing moved; a skinned object refit, a mesh built or
  compacted builds it again too. It is always built whole (NVIDIA's advice
  at a few hundred instances: a rebuild is cheap and keeps it tight).
- What a ray's hit reads (docs/rt-plan/1-geometry.md, "Per-hit data"):
  the hit table, one storage buffer (host-visible, its words kept beside
  it to grow it), and the textures' slots, a bindless array of
  XGPU_WORLD_RT_TEXTURES (their images found again each frame, which keeps
  them in the texture cache; the empty ones a white stand-in), both in the
  hit set (XGPU_VULKAN_SET_RT_HITS), written again only as they change.
  The table: each mesh's record (RT_HIT_MESH: its corners', attributes' and
  triangles' materials' words and its opaque triangles' count; its data
  its corners, its attributes, its triangles' materials and its vertices'
  positions (three floats each, its own space) in turn; a mesh of
  triangles' all 0), each material's (RT_HIT_MATERIAL: xgpu_stream.h's
  struct xgpu_world_rt_material, sixteen words), each material's
  evaluation (RT_HIT_EVAL: struct xgpu_world_rt_material_eval, 32 words)
  and its animated values (RT_HIT_EVAL_FRAME: _frame, 8 words), then the
  meshes' data. An
  instance names its mesh by its shader binding table offset, which ray
  queries have no other use for. Everything there is checked as it comes
  (every corner, material and slot in range), so the shaders read it
  unchecked. Nothing is taken out of it until the map's end, which makes
  another (the GPU may still read the last frames' meshes).
- A build with a mesh of RT_LOGGED_TRIANGLES or more (the level's) is
  logged: its meshes, triangles, structures' and scratch's bytes, the
  meshes' storage so far, and its GPU time where the queue has timestamps
  (read a few frames later, never waited for).

Render thread alone, as the core.
*/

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
	XGPU_STREAM_WORLD_AO_MESHES == SCENE_MESHES &&
	XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM <= SCENE_INSTANCE_GLOW_INDEX_MASK + 1u &&
	RT_HIT_INSTANCES < RT_HIT_EMITTER_SLOTS &&
	RT_HIT_EMITTER_SLOTS < RT_HIT_GLOWS &&
	RT_HIT_GLOWS < RT_HIT_ROCK_PLANES &&
	RT_HIT_ROCK_PLANES < RT_HIT_SCENE,
	"lt/scene_records.glsl's layout is the hit table's");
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
allocate from [RT_HOST_TEX_FIRST .. XGPU_WORLD_RT_TEXTURES - 1] (476..511),
never colliding with guest slots 1..475. */
#define RT_HOST_TEX_FIRST 476u
#define RT_HOST_TEX_COUNT (XGPU_WORLD_RT_TEXTURES - RT_HOST_TEX_FIRST)
_Static_assert(RT_HOST_TEX_FIRST > 0u && RT_HOST_TEX_FIRST < XGPU_WORLD_RT_TEXTURES,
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
#define RT_OMM_SETS 4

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

static struct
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
} rt;

/* ---------- memory */

static void rt_skinned_release(uint32_t index);
static struct rt_skinned *rt_skinned_find(uint32_t key);
static void rt_omm_free(struct rt_mesh *mesh);
static void rt_store_hash_words(uint64_t hash[2], const uint32_t *words, uint32_t count);
static void rt_emitters_gpu_again(void);
static void rt_store_forget(void);
static int rt_skinned_mesh_keep(struct rt_mesh *mesh, const float *positions, const uint32_t *indices,
	const uint32_t *skin, const struct xgpu_world_rt_vertex *attributes, const float *inverses, uint32_t node_count);
static uint32_t rt_half(float value);

static int rt_memory_type(uint32_t bits, VkMemoryPropertyFlags wanted)
{
	/* Prefer cached memory types (avoid VK_MEMORY_PROPERTY_DEVICE_UNCACHED_BIT_AMD = 0x80).
	When pure device-local memory is requested (not host-visible), prefer non-host-visible
	VRAM first so discrete GPUs do not place device-only buffers in BAR/WC memory; UMA
	devices fall through to the host-visible device-local type. */
	uint32_t index;

	if ((wanted & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) && !(wanted & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))
	{
		for (index = 0; index < rt.memory.memoryTypeCount; index++)
		{
			VkMemoryPropertyFlags flags = rt.memory.memoryTypes[index].propertyFlags;

			if ((bits & (1u << index)) && (flags & wanted) == wanted &&
				!(flags & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | 0x00000080u)))
				return (int)index;
		}
	}
	for (index = 0; index < rt.memory.memoryTypeCount; index++)
	{
		VkMemoryPropertyFlags flags = rt.memory.memoryTypes[index].propertyFlags;

		if ((bits & (1u << index)) && (flags & wanted) == wanted && !(flags & 0x00000080u))
			return (int)index;
	}
	for (index = 0; index < rt.memory.memoryTypeCount; index++)
	{
		if ((bits & (1u << index)) && (rt.memory.memoryTypes[index].propertyFlags & wanted) == wanted)
			return (int)index;
	}
	return -1;
}

/* the blocks: a buffer no larger than a quarter of RT_BLOCK_BYTES is bound
into a range of one (each vkAllocateMemory a system call and the driver's
bookkeeping, a few milliseconds over the first frames of a map whose every
mesh, skinned object, micromap and build's temporaries had their own); a
larger one has its memory to itself, as the backend's images do
(xgpu_vulkan.c's memory_for). A block is the meshes' storage chunks' size
(RT_CHUNK_BYTES), allocated with device addresses and mapped whole where its
type is host-visible; a block emptied is let go of unless it is its type's
last, so the temporaries made and let go of every build come and go in a
kept one. Ranges start at multiples of their buffer's alignment and of 256
bytes, the offset Vulkan asks of an acceleration structure or micromap in
its buffer (VkAccelerationStructureCreateInfoKHR's offset), so a range's
start is as good as a buffer's own memory's */
#define RT_BLOCK_BYTES RT_CHUNK_BYTES
#define RT_BLOCK_ALIGNMENT ((VkDeviceSize)256)

/* (a free range into the block's list, merged with its neighbours where
they touch; 0 if the list could not grow: the range is lost to the block
until it is let go of) */
static int rt_block_give(struct rt_block *block, VkDeviceSize offset, VkDeviceSize size)
{
	uint32_t at = 0;

	while (at < block->free_count && block->free[at].offset < offset)
		at++;
	if (at > 0 && block->free[at - 1].offset + block->free[at - 1].size == offset)
	{
		block->free[at - 1].size += size;
		if (at < block->free_count && block->free[at - 1].offset + block->free[at - 1].size == block->free[at].offset)
		{
			block->free[at - 1].size += block->free[at].size;
			memmove(&block->free[at], &block->free[at + 1], (block->free_count - at - 1) * sizeof(block->free[0]));
			block->free_count--;
		}
		return 1;
	}
	if (at < block->free_count && offset + size == block->free[at].offset)
	{
		block->free[at].offset = offset;
		block->free[at].size += size;
		return 1;
	}
	if (block->free_count == block->free_capacity)
	{
		uint32_t capacity = block->free_capacity ? block->free_capacity * 2 : 16;
		struct rt_range *grown = realloc(block->free, capacity * sizeof(*grown));

		if (!grown)
			return 0;
		block->free = grown;
		block->free_capacity = capacity;
	}
	memmove(&block->free[at + 1], &block->free[at], (block->free_count - at) * sizeof(block->free[0]));
	block->free[at].offset = offset;
	block->free[at].size = size;
	block->free_count++;
	return 1;
}

/* a range of size bytes at alignment in the block (first fit): its offset,
or VK_WHOLE_SIZE if it has none */
static VkDeviceSize rt_block_take(struct rt_block *block, VkDeviceSize size, VkDeviceSize alignment)
{
	uint32_t index;

	for (index = 0; index < block->free_count; index++)
	{
		struct rt_range range = block->free[index];
		VkDeviceSize start = (range.offset + alignment - 1) & ~(alignment - 1);

		if (start + size > range.offset + range.size)
			continue;
		/* (the range becomes what is left before and after it) */
		memmove(&block->free[index], &block->free[index + 1], (block->free_count - index - 1) * sizeof(block->free[0]));
		block->free_count--;
		if (start > range.offset)
			(void)rt_block_give(block, range.offset, start - range.offset);
		if (start + size < range.offset + range.size)
			(void)rt_block_give(block, start + size, range.offset + range.size - (start + size));
		return start;
	}
	return VK_WHOLE_SIZE;
}

/* a new block of the memory type (NULL if it cannot be had) */
static struct rt_block *rt_block_make(uint32_t type)
{
	VkMemoryAllocateFlagsInfo flags;
	VkMemoryAllocateInfo allocate;
	struct rt_block *block = calloc(1, sizeof(*block));

	if (!block)
		return NULL;
	memset(&flags, 0, sizeof(flags));
	flags.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
	flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.pNext = &flags;
	allocate.allocationSize = RT_BLOCK_BYTES;
	allocate.memoryTypeIndex = type;
	if (rt.allocate(rt.device, &allocate, NULL, &block->memory) != VK_SUCCESS)
	{
		free(block);
		return NULL;
	}
	if ((rt.memory.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) &&
		rt.map(rt.device, block->memory, 0, VK_WHOLE_SIZE, 0, &block->mapped) != VK_SUCCESS)
	{
		rt.free_memory(rt.device, block->memory, NULL);
		free(block);
		return NULL;
	}
	block->size = RT_BLOCK_BYTES;
	block->type = type;
	if (!rt_block_give(block, 0, RT_BLOCK_BYTES))
	{
		rt.free_memory(rt.device, block->memory, NULL);
		free(block);
		return NULL;
	}
	block->next = rt.blocks;
	rt.blocks = block;
	return block;
}

static void rt_block_free(struct rt_block *block)
{
	struct rt_block **link;

	for (link = &rt.blocks; *link; link = &(*link)->next)
	{
		if (*link == block)
		{
			*link = block->next;
			break;
		}
	}
	rt.free_memory(rt.device, block->memory, NULL);
	free(block->free);
	free(block);
}

/* the buffer bound into a range of a block of the memory type (one made
where none has room, if make), mapped where host asks it; 0 if none */
static int rt_block_bind(uint32_t type, int make, const VkMemoryRequirements *requirements, int host,
	struct rt_buffer *buffer)
{
	VkDeviceSize alignment = requirements->alignment > RT_BLOCK_ALIGNMENT ? requirements->alignment :
		RT_BLOCK_ALIGNMENT, offset = VK_WHOLE_SIZE;
	struct rt_block *block;

	for (block = rt.blocks; block; block = block->next)
	{
		if (block->type == type && (!host || block->mapped) &&
			(offset = rt_block_take(block, requirements->size, alignment)) != VK_WHOLE_SIZE)
			break;
	}
	if (!block && make)
	{
		block = rt_block_make(type);
		if (block && host && !block->mapped)
			block = NULL;
		else if (block && (offset = rt_block_take(block, requirements->size, alignment)) == VK_WHOLE_SIZE)
			block = NULL;
	}
	if (!block)
		return 0;
	if (rt.bind(rt.device, buffer->buffer, block->memory, offset) != VK_SUCCESS)
	{
		(void)rt_block_give(block, offset, requirements->size);
		return 0;
	}
	buffer->block = block;
	buffer->memory = block->memory;
	buffer->offset = offset;
	buffer->taken = requirements->size;
	buffer->mapped = block->mapped ? (unsigned char *)block->mapped + offset : NULL;
	return 1;
}

/* a buffer of size bytes for usage (and its device address), in memory of
its own: host (RT_HOST_NEAR, RT_HOST or 0) host-visible or the device's; 0
if it cannot be. RT_HOST_NEAR: one the CPU writes and the GPU reads every
frame (the hit table, the rest vertices, the skinning's frames, a skinned
mesh's corners, the scenes' instances), in the device's own memory the CPU
writes through the BAR where there is some with room (xgpu_vulkan_bar_type:
a resizable BAR's, within its heap's budget), read by the GPU from its own
memory rather than across the bus; elsewhere, or where it cannot be had,
the host's as RT_HOST. That memory is write-combined and uncached: the CPU
writes it in order and never reads it (a copy of its own kept where it
reads the words again: the hit table's, the rest vertices') */
#define RT_HOST 1
#define RT_HOST_NEAR 2
#define RT_HOST_NEAR_CACHED 3
static int rt_buffer_make(VkDeviceSize size, VkBufferUsageFlags usage, int host, struct rt_buffer *buffer)
{
	VkBufferCreateInfo info;
	VkMemoryRequirements requirements;
	VkMemoryAllocateFlagsInfo flags;
	VkMemoryAllocateInfo allocate;
	VkBufferDeviceAddressInfo address;
	VkResult result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
	int type, bar, chosen_type = -1, near = host == RT_HOST_NEAR || host == RT_HOST_NEAR_CACHED;
	const VkMemoryPropertyFlags cached_coherent = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
		VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;

	memset(buffer, 0, sizeof(*buffer));
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	info.size = size;
	info.usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
	info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	if (rt.create_buffer(rt.device, &info, NULL, &buffer->buffer) != VK_SUCCESS)
		return 0;
	rt.requirements(rt.device, buffer->buffer, &requirements);
	if (host == RT_HOST_NEAR_CACHED)
	{
		/* On UMA / non-BAR devices where BAR is not used, prefer cached coherent
		memory (device-local first, then GTT/system WB) so CPU reads hit L3/DRAM
		directly without needing a 64 MB heap shadow mirror. */
		type = rt_memory_type(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | cached_coherent);
		if (type < 0)
			type = rt_memory_type(requirements.memoryTypeBits, cached_coherent);
		if (type < 0)
			type = rt_memory_type(requirements.memoryTypeBits,
				VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	}
	else
	{
		type = rt_memory_type(requirements.memoryTypeBits, host ?
			VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	}
	if (type < 0 && !host)
		type = rt_memory_type(requirements.memoryTypeBits, 0);
	memset(&flags, 0, sizeof(flags));
	flags.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
	flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.pNext = &flags;
	allocate.allocationSize = requirements.size;
	/* (a smaller one in a block: RT_HOST_NEAR's in a bar block with room,
	or a new one the heap's budget has room for, else in one of the type's;
	never with HALO_RT_STRICT_MEMORY) */
	if (requirements.size <= RT_BLOCK_BYTES / 4 && !rt.strict_memory)
	{
		bar = near ? xgpu_vulkan_bar_type(0) : -1;
		if (bar >= 0 && (requirements.memoryTypeBits & (1u << bar)) &&
			rt_block_bind((uint32_t)bar, xgpu_vulkan_bar_type(RT_BLOCK_BYTES) == bar, &requirements, host, buffer))
		{
			result = VK_SUCCESS;
			chosen_type = bar;
		}
		else if (type >= 0 && rt_block_bind((uint32_t)type, 1, &requirements, host, buffer))
		{
			result = VK_SUCCESS;
			chosen_type = type;
		}
		if (result == VK_SUCCESS)
		{
			memset(&address, 0, sizeof(address));
			address.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
			address.buffer = buffer->buffer;
			buffer->address = rt.buffer_address(rt.device, &address);
			buffer->size = size;
			buffer->host_cached = host && chosen_type >= 0 &&
				(rt.memory.memoryTypes[chosen_type].propertyFlags & cached_coherent) == cached_coherent;
			return 1;
		}
	}
	bar = near ? xgpu_vulkan_bar_type(requirements.size) : -1;
	if (bar >= 0 && (requirements.memoryTypeBits & (1u << bar)))
	{
		allocate.memoryTypeIndex = (uint32_t)bar;
		result = rt.allocate(rt.device, &allocate, NULL, &buffer->memory);
		if (result == VK_SUCCESS)
			chosen_type = bar;
	}
	if (result != VK_SUCCESS && type >= 0)
	{
		allocate.memoryTypeIndex = (uint32_t)type;
		result = rt.allocate(rt.device, &allocate, NULL, &buffer->memory);
		if (result == VK_SUCCESS)
			chosen_type = type;
	}
	if (result != VK_SUCCESS)
	{
		rt.destroy_buffer(rt.device, buffer->buffer, NULL);
		memset(buffer, 0, sizeof(*buffer));
		return 0;
	}
	if (rt.bind(rt.device, buffer->buffer, buffer->memory, 0) != VK_SUCCESS ||
		(host && rt.map(rt.device, buffer->memory, 0, VK_WHOLE_SIZE, 0, &buffer->mapped) != VK_SUCCESS))
	{
		rt.destroy_buffer(rt.device, buffer->buffer, NULL);
		rt.free_memory(rt.device, buffer->memory, NULL);
		memset(buffer, 0, sizeof(*buffer));
		return 0;
	}
	memset(&address, 0, sizeof(address));
	address.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
	address.buffer = buffer->buffer;
	buffer->address = rt.buffer_address(rt.device, &address);
	buffer->size = size;
	buffer->host_cached = host && chosen_type >= 0 &&
		(rt.memory.memoryTypes[chosen_type].propertyFlags & cached_coherent) == cached_coherent;
	return 1;
}

static void rt_buffer_free(struct rt_buffer *buffer)
{
	struct rt_block *block = buffer->block, *other;

	if (buffer->buffer)
		rt.destroy_buffer(rt.device, buffer->buffer, NULL);
	if (block)
	{
		/* (its range given back; a block emptied let go of, unless it is
		its type's last) */
		(void)rt_block_give(block, buffer->offset, buffer->taken);
		if (block->free_count == 1 && block->free[0].size == block->size)
		{
			for (other = rt.blocks; other && (other == block || other->type != block->type); other = other->next)
				;
			if (other)
				rt_block_free(block);
		}
	}
	else if (buffer->memory)
		rt.free_memory(rt.device, buffer->memory, NULL);
	memset(buffer, 0, sizeof(*buffer));
}

/* ---------- garbage: let go of once the GPU is past the work recorded now */

static void rt_garbage_collect(void)
{
	uint64_t done = xgpu_vulkan_completed();
	uint32_t index = 0;

	while (index < rt.garbage_count)
	{
		struct rt_garbage *item = &rt.garbage[index];

		/* (a structure the scene current as it was let go of may name: kept
		while that scene is still the current one, which the passes read
		until the next build, and then until the GPU is past its last
		reader (#1765). A scene not built again for RT_NAMED_HELD
		submissions (no pass that traces drawn) is no longer handed out, the
		empty one in its place until the next build, so nothing is held for
		long) */
		if (item->scene && item->generation == rt.scene_generation && done >= item->serial + RT_NAMED_HELD)
		{
			rt.current = -1;
	rt.root_latch_frame = UINT64_MAX;
			rt.scene_generation++;
			rt.given_new = 1;
		}
		if (item->serial > done || (item->scene && (item->generation == rt.scene_generation ||
			rt.scenes[item->scene - 1].used > done)))
		{
			index++;
			continue;
		}
		if (item->structure)
			rt.destroy(rt.device, item->structure, NULL);
		if (item->micromap)
			rt.destroy_micromap(rt.device, item->micromap, NULL);
		rt_buffer_free(&item->buffer);
		rt.garbage[index] = rt.garbage[--rt.garbage_count];
	}
}

static void rt_garbage_add(const struct rt_buffer *buffer, VkAccelerationStructureKHR structure)
{
	struct rt_garbage *item;

	if (rt.garbage_count == rt.garbage_capacity)
	{
		uint32_t capacity = rt.garbage_capacity ? rt.garbage_capacity * 2 : 64;
		struct rt_garbage *grown = realloc(rt.garbage, capacity * sizeof(*grown));

		/* (none: waited for, then let go of now) */
		if (!grown)
		{
			xgpu_vulkan_wait(xgpu_vulkan_fence());
			if (structure)
				rt.destroy(rt.device, structure, NULL);
			if (buffer)
			{
				struct rt_buffer copy = *buffer;

				rt_buffer_free(&copy);
			}
			return;
		}
		rt.garbage = grown;
		rt.garbage_capacity = capacity;
	}
	item = &rt.garbage[rt.garbage_count++];
	memset(item, 0, sizeof(*item));
	item->serial = xgpu_vulkan_serial();
	if (buffer)
		item->buffer = *buffer;
	item->structure = structure;
}

/* a mesh's or skinned object's structure let go of: as rt_garbage_add, and
kept past its submission while the current scene, which may name it, is
current (the scene is built again only at the next xgpu_vulkan_rt_build,
and is handed out until then, in later submissions too), then until the
GPU is past that scene's last reader. Let go of by the serial alone, a
structure the current scene names was read freed: a page fault (#1765) */
static void rt_garbage_add_named(const struct rt_buffer *buffer, VkAccelerationStructureKHR structure)
{
	uint32_t at = rt.garbage_count;

	rt_garbage_add(buffer, structure);
	if (rt.garbage_count == at + 1 && rt.current >= 0)
	{
		rt.garbage[at].scene = (uint32_t)rt.current + 1u;
		rt.garbage[at].generation = rt.scene_generation;
	}
}

/* ---------- the meshes */

/* room for a mesh's structure in the meshes' storage: its buffer and
offset; 0 if none can be had */
static int rt_storage_take(VkDeviceSize size, VkBuffer *buffer, VkDeviceSize *offset)
{
	VkDeviceSize at = (rt.chunk_used + RT_STRUCTURE_ALIGNMENT - 1) & ~(VkDeviceSize)(RT_STRUCTURE_ALIGNMENT - 1);

	if (!rt.chunk_count || at + size > rt.chunks[rt.chunk_count - 1].size)
	{
		if (rt.chunk_count == RT_CHUNKS || !rt_buffer_make(size > RT_CHUNK_BYTES ? size : RT_CHUNK_BYTES,
			VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, 0, &rt.chunks[rt.chunk_count]))
			return 0;
		rt.chunk_count++;
		at = 0;
	}
	*buffer = rt.chunks[rt.chunk_count - 1].buffer;
	*offset = at;
	rt.chunk_used = at + size;
	return 1;
}

/* the scene's memory logged (when: "now", or "at the map's end, let go
of"): its meshes' structures (the bottom levels: the most this map, and
now), the scenes' (the top levels and their instances), the hit table's
and the skinning's buffers */
static void rt_memory_log(const char *when)
{
	VkDeviceSize scenes = 0, chunks = 0;
	int which;
	uint32_t index;

	for (which = 0; which < RT_SCENES; which++)
		scenes += rt.scenes[which].storage.size + rt.scenes[which].instances.size;
	scenes += rt.gpu_instances.size;
	for (index = 0; index < rt.chunk_count; index++)
		chunks += rt.chunks[index].size;
	host_logf(HOST_LOG_INFO, "vulkan: the ray-traced scene's memory %s: bottom levels at most %.2f MB (%.2f MB now, "
		"%.2f MB of storage), top levels %.2f MB, hit table %.2f MB (%.2f MB used), skinning %.2f MB", when,
		(double)rt.live_most / 1048576.0, (double)rt.live_bytes / 1048576.0, (double)chunks / 1048576.0,
		(double)scenes / 1048576.0, (double)rt.hit_buffer.size / 1048576.0, (double)rt.hit_used * 4.0 / 1048576.0,
		(double)(rt.rests.size + rt.outs[0].size + rt.outs[1].size + rt.skin_scratch.size +
			rt.inv_binds.size + rt.keyframes.size) / 1048576.0);
}

static void rt_meshes_release(void)
{
	uint32_t id;

	/* (a map's: logged once, as it is let go of) */
	if (rt.live_most || rt.hit_used)
		rt_memory_log("at the map's end, let go of");
	/* (the next scene a new tree: its meshes are new) */
	rt.refit_scene = 0;
	rt.refit_streak = 0;
	rt.gpu_instances_valid = 0;

	for (id = 0; id < XGPU_STREAM_WORLD_AO_MESHES; id++)
	{
		struct rt_mesh *mesh = rt.meshes[id];

		if (!mesh)
			continue;
		if (mesh->structure)
			rt_garbage_add_named(mesh->own.buffer ? &mesh->own : NULL, mesh->structure);
		if (mesh->corners.buffer)
			rt_garbage_add(&mesh->corners, VK_NULL_HANDLE);
		rt_omm_free(mesh);
		free(mesh->triangles);
		free(mesh->inverses);
		free(mesh->parts);
		free(mesh->emitter_materials);
		free(mesh);
		rt.meshes[id] = NULL;
		rt.meshes_serial++;
	}
	rt.compacted_count = 0;
	rt.live_bytes = rt.live_most = 0;
	/* (the skinned objects, their meshes' rest vertices and positions: new
	ones, the GPU may still read the old) */
	while (rt.skinned_count)
		rt_skinned_release(rt.skinned_count - 1);
	rt.free_out_count = 0;
	for (id = 0; id < rt.rests_copy_count; id++)
		rt_garbage_add(&rt.rests_copies[id].src, VK_NULL_HANDLE);
	memset(rt.rests_copies, 0, sizeof(rt.rests_copies));
	rt.rests_copy_count = 0;
	if (rt.rests.buffer)
		rt_garbage_add(&rt.rests, VK_NULL_HANDLE);
	if (rt.outs[0].buffer)
		rt_garbage_add(&rt.outs[0], VK_NULL_HANDLE);
	if (rt.outs[1].buffer)
		rt_garbage_add(&rt.outs[1], VK_NULL_HANDLE);
	if (rt.inv_binds.buffer)
		rt_garbage_add(&rt.inv_binds, VK_NULL_HANDLE);
	if (rt.keyframes.buffer)
		rt_garbage_add(&rt.keyframes, VK_NULL_HANDLE);
	memset(&rt.rests, 0, sizeof(rt.rests));
	memset(rt.outs, 0, sizeof(rt.outs));
	memset(&rt.inv_binds, 0, sizeof(rt.inv_binds));
	memset(&rt.keyframes, 0, sizeof(rt.keyframes));
	rt.rests_used = rt.outs_used = rt.outs_wanted = 0;
	rt.inv_binds_used = rt.kf_slots_used = rt.kf_free_count = 0;
	rt.outs_parity = 0;
	rt.outs_parity_serial = 0;
	rt.outs_sync_serial = 0;
	rt.skin_built_serial = 0;
	rt.skin_due = 0;
	rt.root_latch_frame = UINT64_MAX;
	if (rt.prev_inst[0])
		memset(rt.prev_inst[0], 0, RT_PREV_INST_HASH * sizeof(*rt.prev_inst[0]));
	if (rt.prev_inst[1])
		memset(rt.prev_inst[1], 0, RT_PREV_INST_HASH * sizeof(*rt.prev_inst[1]));
	rt.prev_inst_serial = 0;
	rt_store_forget();
	xgpu_vulkan_scenery_reset();
	xgpu_vulkan_terrain_reset();
	rt.clutter_inst_count = 0u;
	rt.clutter_built_count = 0u;
	rt.clutter_inst_hit_base[0] = 0u;
	rt.clutter_inst_hit_base[1] = 0u;
	rt.clutter_inst_hit_parity = 0u;
	rt.clutter_inst_hit_serial[0] = 0u;
	rt.clutter_inst_hit_serial[1] = 0u;
	rt.clutter_trail_hit_base[0] = 0u;
	rt.clutter_trail_hit_base[1] = 0u;
	rt.clutter_trail_hit_base[2] = 0u;
	rt.clutter_trail_hit_parity = 0u;
	rt.clutter_trail_hit_serial[0] = 0u;
	rt.clutter_trail_hit_serial[1] = 0u;
	rt.clutter_trail_hit_serial[2] = 0u;
	rt.clutter_trail_active_word = 0u;
	rt.clutter_inst_gen++;
	rt.clutter_version++;
	rt.clutter_protos_uploaded = 0;
	rt.clutter_mat_uploaded = 0;
	rt.terrain_scenery_seen_bsp = 0u;
	/* (a new hit table: the GPU may still read the old) */
	if (rt.hit_buffer.buffer)
		rt_garbage_add(&rt.hit_buffer, VK_NULL_HANDLE);
	memset(&rt.hit_buffer, 0, sizeof(rt.hit_buffer));
	if (!rt.hit_uma_direct)
		free(rt.hit_words);
	rt.hit_words = NULL;
	rt.hit_uma_direct = 0;
	rt.hit_used = rt.hit_capacity = 0;
	memset(rt.hit_materials, 0, sizeof(rt.hit_materials));
	memset(rt.eval_arrived, 0, sizeof(rt.eval_arrived));
	memset(rt.materials_kept, 0, sizeof(rt.materials_kept));
	memset(rt.eval_slots, 0, sizeof(rt.eval_slots));
	rt.default_2d_slot = 0u;
	rt.default_add_slot = 0u;
	rt.default_detail_slot = 0u;
	rt.default_bump_slot = 0u;
	memset(rt.host_images, 0, sizeof(rt.host_images));
	memset(rt.texture_usage, 0, sizeof(rt.texture_usage));
	rt.hit_ssbo_generation++;
	rt.hit_table_version++;
	rt.hit_version++;
	/* (the emitters' list was in it: made again, a new generation, from the
	next map's) */
	rt.emitters_at = rt.emitters_count = 0;
	rt.emitters_gpu = 0;
	if (rt.emitters_jobs.buffer)
		rt_garbage_add(&rt.emitters_jobs, VK_NULL_HANDLE);
	memset(&rt.emitters_jobs, 0, sizeof(rt.emitters_jobs));
	rt.emitter_sources_made_count = 0;
	memset(rt.emitter_lists, 0, sizeof(rt.emitter_lists));
	rt.emitter_slot_count = 0;
	rt.emitter_key_count = 0;
	rt.emitter_keys_version++;
	rt.glows_kept = 0;
	memset(rt.glow_count, 0, sizeof(rt.glow_count));
	for (id = 0; id < rt.chunk_count; id++)
		rt_garbage_add(&rt.chunks[id], VK_NULL_HANDLE);
	memset(rt.chunks, 0, sizeof(rt.chunks));
	rt.chunk_count = 0;
	rt.chunk_used = 0;
	rt.pending = 0;
	rt.structure_bytes = 0;
}

/* (a logged build) its GPU time, once the GPU has written it */
static void rt_build_time_read(void)
{
	uint64_t stamps[2];

	if (!rt.timed || xgpu_vulkan_completed() < rt.timed_serial ||
		rt.query_results(rt.device, rt.times, 0, 2, sizeof(stamps), stamps, sizeof(stamps[0]), VK_QUERY_RESULT_64_BIT) !=
			VK_SUCCESS)
	{
		return;
	}
	rt.timed = 0;
	host_logf(HOST_LOG_INFO, "vulkan: the ray-traced scene's meshes built in %.3f ms of GPU time",
		(double)(stamps[1] - stamps[0]) * (double)rt.timestamp_period * 1.0e-6);
}

/* the meshes' structures' bytes now, after a change */
static void rt_live_bytes(VkDeviceSize added, VkDeviceSize taken)
{
	rt.live_bytes += added;
	rt.live_bytes -= taken < rt.live_bytes ? taken : rt.live_bytes;
	if (rt.live_bytes > rt.live_most)
		rt.live_most = rt.live_bytes;
}

void xgpu_vulkan_rt_mesh_release(uint32_t id)
{
	struct rt_mesh *mesh;
	uint32_t index;

	if (!rt.ready || !id || id >= XGPU_STREAM_WORLD_AO_MESHES || !rt.meshes[id])
		return;
	rt_garbage_collect();
	mesh = rt.meshes[id];
	if (mesh->structure)
	{
		rt_garbage_add_named(mesh->own.buffer ? &mesh->own : NULL, mesh->structure);
		rt_live_bytes(0, mesh->bytes);
		/* (the scene built again: the instances may still name it) */
		rt.given_new = 1;
	}
	if (!mesh->built && rt.pending)
		rt.pending--;
	if (mesh->corners.buffer)
		rt_garbage_add(&mesh->corners, VK_NULL_HANDLE);
	for (index = 0; index < rt.compacted_count; index++)
	{
		if (rt.compacted_ids[index] == id)
			rt.compacted_ids[index] = 0;
	}
	host_logf(HOST_LOG_INFO, "vulkan: the ray-traced scene's mesh %u let go of (%.2f MB); %.2f MB of meshes now", id,
		(double)mesh->bytes / 1048576.0, (double)rt.live_bytes / 1048576.0);
	rt_omm_free(mesh);
	free(mesh->triangles);
	free(mesh->inverses);
	free(mesh->parts);
	free(mesh->emitter_materials);
	free(mesh);
	rt.meshes[id] = NULL;
	rt.meshes_serial++;
	if (id == rt.store_mesh)
		rt_store_forget();
	/* (its slot may name another mesh next: the next scene a new tree) */
	rt.refit_scene = 0;
	rt.refit_streak = 0;
}

/* a mesh's bounding sphere, of its points: its box's centre, and the
farthest point from it */
static void rt_mesh_bounds(struct rt_mesh *mesh, const float *points, uint32_t count)
{
	float low[3], high[3], most = 0.0f;
	uint32_t index, axis;

	for (axis = 0; axis < 3; axis++)
		low[axis] = high[axis] = count ? points[axis] : 0.0f;
	for (index = 0; index < count; index++)
	{
		for (axis = 0; axis < 3; axis++)
		{
			low[axis] = fminf(low[axis], points[index * 3u + axis]);
			high[axis] = fmaxf(high[axis], points[index * 3u + axis]);
		}
	}
	for (axis = 0; axis < 3; axis++)
		mesh->centre[axis] = 0.5f * (low[axis] + high[axis]);
	for (index = 0; index < count; index++)
	{
		float x = points[index * 3u] - mesh->centre[0], y = points[index * 3u + 1u] - mesh->centre[1],
			z = points[index * 3u + 2u] - mesh->centre[2];

		most = fmaxf(most, x * x + y * y + z * z);
	}
	mesh->radius = sqrtf(most);
}

/* (the scene's facts let go of with a map: below) */
static void rt_facts_forget(void);

void xgpu_vulkan_rt_mesh(uint32_t id, uint32_t count, const float *triangles)
{
	struct rt_mesh *mesh;

	if (!rt.ready)
		return;
	rt_garbage_collect();
	if (!id)
	{
		rt_meshes_release();
		rt_facts_forget();
		/* (the instances named them) */
		rt.given_count = 0;
		rt.given_new = 1;
		/* (and the textures' slots, which name the map's textures and
		images: their memory goes with the map, and each slot is read
		again every frame, rt_textures_find; the next map's are given
		again) */
		xgpu_vulkan_rt_textures_again();
		xgpu_vulkan_lt2_materials_reset();
		return;
	}
	if (id >= XGPU_STREAM_WORLD_AO_MESHES || !count || count > XGPU_STREAM_WORLD_AO_MESH_TRIANGLES || !triangles ||
		rt.meshes[id])
		return;
	mesh = calloc(1, sizeof(*mesh));
	if (!mesh)
		return;
	mesh->triangles = malloc((size_t)count * 36u);
	if (!mesh->triangles)
	{
		free(mesh);
		return;
	}
	memcpy(mesh->triangles, triangles, (size_t)count * 36u);
	mesh->count = count;
	rt_mesh_bounds(mesh, triangles, count * 3u);
	rt.meshes[id] = mesh;
	rt.meshes_serial++;
	rt.pending++;
}

/* ---------- what a hit reads */

/* room for count more words in the hit table (made with its records the
first time: a larger one copied from its words, the old let go of once
the GPU is done with it); where they start, 0 if there is none */
static uint32_t rt_hit_room(uint32_t count)
{
	uint32_t capacity, at;
	struct rt_buffer buffer;
	int first = !rt.hit_words;

	if (first)
		rt.hit_used = RT_HIT_DATA;
	if ((uint64_t)rt.hit_used + count <= rt.hit_capacity)
	{
		at = rt.hit_used;
		rt.hit_used += count;
		return at;
	}
	for (capacity = rt.hit_capacity ? rt.hit_capacity : 1u << 20; (uint64_t)capacity < (uint64_t)rt.hit_used + count;
		capacity *= 2)
	{
		if (capacity >= 1u << 28)
			return 0;
	}
	if (!rt_buffer_make((VkDeviceSize)capacity * 4u, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
		VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, RT_HOST_NEAR_CACHED, &buffer))
		return 0;
	if (buffer.host_cached && buffer.mapped)
	{
		/* UMA / cached-coherent memory: point hit_words directly at buffer.mapped
		(zero 64 MB heap shadow mirror, single memcpy on write). */
		uint32_t *dst = (uint32_t *)buffer.mapped;

		if (first)
		{
			uint32_t slot;

			memset(dst, 0, (size_t)RT_HIT_DATA * 4u);
			for (slot = 0; slot < SCENE_TEXTURE_SLOTS; slot++)
				dst[SCENE_TEXTURE_AT + slot * SCENE_TEXTURE_WORDS + SCENE_TEXTURE_LIGHTMAP_SIZE] = rt.lightmap_sizes[slot];
		}
		else
		{
			memcpy(dst, rt.hit_words, (size_t)rt.hit_used * 4u);
			if (!rt.hit_uma_direct)
				free(rt.hit_words);
		}
		rt.hit_words = dst;
		rt.hit_uma_direct = 1;
	}
	else
	{
		/* Discrete WC BAR / uncached memory: keep a cached heap mirror so CPU
		reads during emitter/glow/store extraction never touch slow WC memory. */
		uint32_t *grown;

		if (rt.hit_uma_direct)
		{
			grown = malloc((size_t)capacity * 4u);
			if (!grown)
			{
				rt_buffer_free(&buffer);
				return 0;
			}
			memcpy(grown, rt.hit_words, (size_t)rt.hit_used * 4u);
		}
		else
		{
			grown = realloc(rt.hit_words, (size_t)capacity * 4u);
			if (!grown)
			{
				rt_buffer_free(&buffer);
				return 0;
			}
			if (first)
			{
				uint32_t slot;

				memset(grown, 0, (size_t)RT_HIT_DATA * 4u);
				for (slot = 0; slot < SCENE_TEXTURE_SLOTS; slot++)
					grown[SCENE_TEXTURE_AT + slot * SCENE_TEXTURE_WORDS + SCENE_TEXTURE_LIGHTMAP_SIZE] = rt.lightmap_sizes[slot];
			}
		}
		rt.hit_words = grown;
		rt.hit_uma_direct = 0;
		memcpy(buffer.mapped, rt.hit_words, (size_t)rt.hit_used * 4u);
	}
	if (rt.hit_buffer.buffer)
		rt_garbage_add(&rt.hit_buffer, VK_NULL_HANDLE);
	rt.hit_buffer = buffer;
	rt.hit_capacity = capacity;
	rt.hit_ssbo_generation++;
	rt.hit_table_version++;
	rt.hit_version++;
	/* (the CPU's copy has no entries the GPU made: the current list's made
	again in the new buffer, before any work recorded from now reads it) */
	rt_emitters_gpu_again();
	at = rt.hit_used;
	rt.hit_used += count;
	return at;
}

/* words written into the hit table, and its buffer */
static void rt_hit_write(uint32_t at, const void *words, uint32_t count)
{
	if (!rt.hit_uma_direct)
		memcpy(rt.hit_words + at, words, (size_t)count * 4u);
	memcpy((uint32_t *)rt.hit_buffer.mapped + at, words, (size_t)count * 4u);
}

#define RT_TEX_USE_COLOR  1u
#define RT_TEX_USE_MASK   2u
#define RT_TEX_USE_NORMAL 4u
static void rt_texture_mark_usage(uint32_t slot, unsigned char usage);

/* Deduce Xbox default stand-in bitmap slots (multiplicative/white, detail/grey, bump/flat)
 * by comparing HIT_MATERIALS (0 when shader omits map) against HIT_EVALS (non-zero default slot). */
static void rt_detect_default_slots(uint32_t mat_id)
{
	struct xgpu_world_rt_material_eval ev;
	uint32_t cls;
	int changed = 0;

	if (!rt.hit_words || mat_id >= XGPU_WORLD_RT_MATERIALS || !rt.eval_arrived[mat_id])
		return;
	memcpy(&ev, rt.hit_words + RT_HIT_EVAL + mat_id * 32u, sizeof(ev));
	cls = ev.class_bits & XGPU_WORLD_RT_EVAL_CLASS_MASK;
	if (cls == XGPU_WORLD_RT_EVAL_CLASS_ENVIRONMENT)
	{
		if ((ev.class_bits & XGPU_WORLD_RT_EVAL_BIT_BUMP_IS_SPECULAR_MASK) &&
			ev.slots[XGPU_WORLD_RT_EVAL_MAP_BUMP] && !rt.default_bump_slot)
		{
			rt.default_bump_slot = ev.slots[XGPU_WORLD_RT_EVAL_MAP_BUMP];
			changed = 1;
		}
		if (rt.hit_materials[mat_id])
		{
			const struct xgpu_world_rt_material *m = &rt.materials_kept[mat_id];

			if (!m->base_map && ev.slots[XGPU_WORLD_RT_EVAL_MAP_BASE] && !rt.default_2d_slot)
			{
				rt.default_2d_slot = ev.slots[XGPU_WORLD_RT_EVAL_MAP_BASE];
				changed = 1;
			}
			if (!m->detail_map && ev.slots[XGPU_WORLD_RT_EVAL_MAP_PRIMARY_DETAIL] && !rt.default_detail_slot)
			{
				rt.default_detail_slot = ev.slots[XGPU_WORLD_RT_EVAL_MAP_PRIMARY_DETAIL];
				changed = 1;
			}
			if (!m->bump_map && ev.slots[XGPU_WORLD_RT_EVAL_MAP_BUMP] && !rt.default_bump_slot)
			{
				rt.default_bump_slot = ev.slots[XGPU_WORLD_RT_EVAL_MAP_BUMP];
				changed = 1;
			}
		}
	}
	else if (cls == XGPU_WORLD_RT_EVAL_CLASS_MODEL && rt.hit_materials[mat_id])
	{
		const struct xgpu_world_rt_material *m = &rt.materials_kept[mat_id];

		if (!m->base_map && ev.slots[0] && !rt.default_2d_slot)
		{
			rt.default_2d_slot = ev.slots[0];
			changed = 1;
		}
		if (!m->detail_map && ev.slots[1] && !rt.default_detail_slot)
		{
			rt.default_detail_slot = ev.slots[1];
			changed = 1;
		}
		if (!(ev.class_bits & XGPU_WORLD_RT_EVAL_BIT_ENVIRONMENT_ON_MODEL) &&
			!m->multipurpose_map && ev.slots[2] && !rt.default_2d_slot)
		{
			rt.default_2d_slot = ev.slots[2];
			changed = 1;
		}
		if ((ev.class_bits & XGPU_WORLD_RT_EVAL_BIT_ENVIRONMENT_ON_MODEL) &&
			!(m->flags & XGPU_WORLD_RT_MATERIAL_ALPHA_TESTED) && ev.slots[2] && !rt.default_2d_slot)
		{
			rt.default_2d_slot = ev.slots[2];
			changed = 1;
		}
	}
	if (changed)
		rt.evals_serial++;
}

static void rt_push_material_to_pbr(const struct xgpu_world_rt_material *m)
{
	struct xgpu_pbr_eval_input in;

	if (!m || m->index >= PBR_MATERIALS_MAX)
		return;
	rt_detect_default_slots(m->index);
	memset(&in, 0, sizeof(in));
	in.present_mask = XGPU_PBR_EVAL_HAS_MATERIAL;
	in.mat_kind = m->kind;
	in.mat_flags = m->flags;
	in.alpha_cutoff = m->alpha_cutoff;
	in.alpha_map = m->alpha_map;
	in.alpha_scale[0] = m->alpha_scale[0];
	in.alpha_scale[1] = m->alpha_scale[1];
	in.base_map = m->base_map;
	in.detail_map = m->detail_map;
	in.detail_scale = m->detail_scale;
	in.multipurpose_map = m->multipurpose_map;
	in.bump_map = m->bump_map;
	in.normal_map = m->normal_map;
	in.orm_map = m->orm_map;
	in.lightmap = m->lightmap;
	in.self_illumination = m->self_illumination;
	if (rt.default_2d_slot || rt.default_add_slot || rt.default_detail_slot || rt.default_bump_slot)
	{
		in.present_mask |= XGPU_PBR_EVAL_HAS_DEFAULTS;
		in.default_2d_slot = rt.default_2d_slot;
		in.default_add_slot = rt.default_add_slot;
		in.default_detail_slot = rt.default_detail_slot;
		in.default_bump_slot = rt.default_bump_slot;
	}
	xgpu_vulkan_lt2_materials_set_eval_fields(m->index, &in);
}

static void rt_push_eval_to_pbr(const struct xgpu_world_rt_material_eval *ev)
{
	struct xgpu_pbr_eval_input in;

	if (!ev || ev->index >= PBR_MATERIALS_MAX)
		return;
	rt_detect_default_slots(ev->index);
	memset(&in, 0, sizeof(in));
	in.present_mask = XGPU_PBR_EVAL_HAS_EVAL;
	in.eval_class_bits = ev->class_bits;
	memcpy(in.eval_slots, ev->slots, sizeof(in.eval_slots));
	memcpy(in.eval_detail_scale, ev->detail_scale, sizeof(in.eval_detail_scale));
	memcpy(in.eval_bump_scale, ev->bump_scale, sizeof(in.eval_bump_scale));
	in.eval_illumination_scale = ev->illumination_scale;
	in.eval_material_color = ev->material_color;
	in.eval_plasma_on = ev->plasma_on;
	in.eval_plasma_off = ev->plasma_off;
	in.eval_reflection_perpendicular = ev->reflection_perpendicular;
	in.eval_reflection_parallel = ev->reflection_parallel;
	in.eval_specular_brightness = ev->specular_brightness;
	in.eval_lightmap_brightness_scale = ev->lightmap_brightness_scale;
	in.eval_specular_perpendicular = ev->specular_perpendicular;
	in.eval_specular_parallel = ev->specular_parallel;
	memcpy(in.eval_intensity, ev->intensity, sizeof(in.eval_intensity));
	in.eval_radiosity_power = ev->radiosity_power;
	if (rt.default_2d_slot || rt.default_add_slot || rt.default_detail_slot || rt.default_bump_slot)
	{
		in.present_mask |= XGPU_PBR_EVAL_HAS_DEFAULTS;
		in.default_2d_slot = rt.default_2d_slot;
		in.default_add_slot = rt.default_add_slot;
		in.default_detail_slot = rt.default_detail_slot;
		in.default_bump_slot = rt.default_bump_slot;
	}
	xgpu_vulkan_lt2_materials_set_eval_fields(ev->index, &in);
}

/* a material's slots in range (FALSE: not) */
static int rt_material_checked(const struct xgpu_world_rt_material *material)
{
	return material->index < XGPU_WORLD_RT_MATERIALS && isfinite(material->alpha_cutoff) &&
		isfinite(material->alpha_scale[0]) && isfinite(material->alpha_scale[1]) && isfinite(material->detail_scale) &&
		material->alpha_map < XGPU_WORLD_RT_TEXTURES && material->base_map < XGPU_WORLD_RT_TEXTURES &&
		material->detail_map < XGPU_WORLD_RT_TEXTURES && material->multipurpose_map < XGPU_WORLD_RT_TEXTURES &&
		material->bump_map < XGPU_WORLD_RT_TEXTURES && material->normal_map < XGPU_WORLD_RT_TEXTURES &&
		material->orm_map < XGPU_WORLD_RT_TEXTURES && material->lightmap < XGPU_WORLD_RT_TEXTURES;
}

void xgpu_vulkan_rt_mesh_indexed(uint32_t id, const void *data, uint32_t size, int skinned)
{
	const struct xgpu_world_rt_mesh *header = data;
	const float *positions;
	const uint32_t *indices;
	const struct xgpu_world_rt_vertex *attributes;
	const uint16_t *triangle_materials;
	const struct xgpu_world_rt_material *materials;
	struct rt_mesh *mesh;
	uint32_t vertex_count, triangle_count, index, record[4], corners_at, attributes_at, materials_at, node_count = 0;
	const float *inverses = NULL;
	uint64_t expected;

	if (!rt.ready || !id || id >= XGPU_STREAM_WORLD_AO_MESHES || rt.meshes[id] || !data || size < sizeof(*header))
		return;
	rt_garbage_collect();
	vertex_count = header->vertex_count;
	triangle_count = header->triangle_count;
	if (!vertex_count || vertex_count > XGPU_WORLD_RT_VERTICES || !triangle_count ||
		triangle_count > XGPU_STREAM_WORLD_AO_MESH_TRIANGLES || header->opaque_count > triangle_count ||
		header->material_count > XGPU_WORLD_RT_MATERIALS)
		return;
	expected = sizeof(*header) + (uint64_t)vertex_count * 12u + (uint64_t)triangle_count * 12u +
		(uint64_t)vertex_count * sizeof(struct xgpu_world_rt_vertex) + (((uint64_t)triangle_count * 2u + 3u) & ~(uint64_t)3u) +
		(uint64_t)header->material_count * sizeof(struct xgpu_world_rt_material);
	/* (a skinned one's skinning after: two words a vertex; then its nodes'
	count and their default inverses) */
	if (skinned)
	{
		expected += (uint64_t)vertex_count * 8u;
		if (expected + 4u > size)
			return;
		memcpy(&node_count, (const unsigned char *)data + expected, 4);
		if (!node_count || node_count > XGPU_WORLD_RT_POSE_NODES)
			return;
		inverses = (const float *)((const unsigned char *)data + expected + 4u);
		expected += 4u + (uint64_t)node_count * 48u;
	}
	if (expected != size)
		return;
	for (index = 0; index < node_count * 12u; index++)
	{
		if (!isfinite(inverses[index]) || fabsf(inverses[index]) > 1.0e6f)
			return;
	}
	positions = (const float *)(header + 1);
	indices = (const uint32_t *)(positions + (size_t)vertex_count * 3u);
	attributes = (const struct xgpu_world_rt_vertex *)(indices + (size_t)triangle_count * 3u);
	triangle_materials = (const uint16_t *)(attributes + vertex_count);
	materials = (const struct xgpu_world_rt_material *)((const unsigned char *)triangle_materials +
		(((size_t)triangle_count * 2u + 3u) & ~(size_t)3u));
	/* (every position, corner, material and slot in range: the shaders
	read them unchecked) */
	for (index = 0; index < vertex_count * 3u; index++)
	{
		if (!isfinite(positions[index]) || fabsf(positions[index]) > 1.0e6f)
			return;
	}
	for (index = 0; index < triangle_count * 3u; index++)
	{
		if (indices[index] >= vertex_count)
			return;
	}
	for (index = 0; index < vertex_count; index++)
	{
		if (!isfinite(attributes[index].uv[0]) || !isfinite(attributes[index].uv[1]))
			return;
	}
	for (index = 0; index < triangle_count; index++)
	{
		if (triangle_materials[index] >= XGPU_WORLD_RT_MATERIALS)
			return;
	}
	for (index = 0; index < header->material_count; index++)
	{
		if (!rt_material_checked(&materials[index]))
			return;
	}
	if (skinned)
	{
		const uint32_t *skin = (const uint32_t *)(materials + header->material_count);

		for (index = 0; index < vertex_count; index++)
		{
			float weight;

			memcpy(&weight, &skin[index * 2u + 1u], 4);
			if ((skin[index * 2u] & 0xFFFFu) != skin[index * 2u] || (skin[index * 2u] & 0xFFu) >= XGPU_WORLD_RT_POSE_NODES ||
				(skin[index * 2u] >> 8) >= XGPU_WORLD_RT_POSE_NODES || !(weight >= 0.0f && weight <= 1.0f))
				return;
		}
	}
	mesh = calloc(1, sizeof(*mesh));
	if (!mesh)
		return;
	/* (its positions after its triangles' materials, the mesh's own space:
	the material evaluation's footprint, lt/material.glsl's material_hit, at
	materials + (triangles + 1) / 2; followed by Wave 63D precomputed oct16
	face normals per triangle at positions + vertex_count * 3 so RADV trace.comp
	reads hit_face in 1 SSBO load instead of 13 scattered loads) */
	corners_at = rt_hit_room(triangle_count * 3u + vertex_count * 6u + (triangle_count + 1u) / 2u +
		vertex_count * 3u + triangle_count);
	if (!corners_at)
	{
		free(mesh);
		return;
	}
	rt_mesh_bounds(mesh, positions, vertex_count);
	mesh->indexed = 1;
	mesh->count = triangle_count;
	mesh->vertex_count = vertex_count;
	mesh->opaque_count = header->opaque_count;
	/* its data and record in the hit table */
	attributes_at = corners_at + triangle_count * 3u;
	materials_at = attributes_at + vertex_count * 6u;
	rt_hit_write(corners_at, indices, triangle_count * 3u);
	rt_hit_write(attributes_at, attributes, vertex_count * 6u);
	rt_hit_write(materials_at, triangle_materials, triangle_count / 2u);
	if (triangle_count & 1u)
	{
		uint32_t last = triangle_materials[triangle_count - 1];

		rt_hit_write(materials_at + triangle_count / 2u, &last, 1);
	}
	rt_hit_write(materials_at + (triangle_count + 1u) / 2u, positions, vertex_count * 3u);
	{
		uint32_t *face_normals = malloc((size_t)triangle_count * sizeof(uint32_t));
		uint32_t t;

		if (face_normals)
		{
			for (t = 0; t < triangle_count; t++)
			{
				uint32_t i0 = indices[t * 3u + 0u];
				uint32_t i1 = indices[t * 3u + 1u];
				uint32_t i2 = indices[t * 3u + 2u];
				const float *p0 = positions + i0 * 3u;
				const float *p1 = positions + i1 * 3u;
				const float *p2 = positions + i2 * 3u;
				float e1x = p1[0] - p0[0], e1y = p1[1] - p0[1], e1z = p1[2] - p0[2];
				float e2x = p2[0] - p0[0], e2y = p2[1] - p0[1], e2z = p2[2] - p0[2];
				float fx = e1y * e2z - e1z * e2y;
				float fy = e1z * e2x - e1x * e2z;
				float fz = e1x * e2y - e1y * e2x;
				float f2 = fx * fx + fy * fy + fz * fz;
				uint32_t n0_pk = attributes[i0].normal;
				uint32_t pk = n0_pk;

				if (f2 > 1.0e-20f)
				{
					float inv = 1.0f / sqrtf(f2);
					float nx, ny, nz, s, ox, oy;
					int16_t ex = (int16_t)(n0_pk & 0xFFFFu), ey = (int16_t)(n0_pk >> 16);
					float ux = ex == -32768 ? -1.0f : (float)ex / 32767.0f;
					float uy = ey == -32768 ? -1.0f : (float)ey / 32767.0f;
					float uz = 1.0f - fabsf(ux) - fabsf(uy);
					float ut = uz < 0.0f ? -uz : 0.0f;

					ux += ux >= 0.0f ? -ut : ut;
					uy += uy >= 0.0f ? -ut : ut;
					nx = fx * inv;
					ny = fy * inv;
					nz = fz * inv;
					if (nx * ux + ny * uy + nz * uz < 0.0f)
					{
						nx = -nx;
						ny = -ny;
						nz = -nz;
					}
					s = fabsf(nx) + fabsf(ny) + fabsf(nz);
					if (s > 1.0e-12f)
					{
						ox = nx / s;
						oy = ny / s;
						if (nz < 0.0f)
						{
							float tx = (1.0f - fabsf(oy)) * (ox >= 0.0f ? 1.0f : -1.0f);
							float ty = (1.0f - fabsf(ox)) * (oy >= 0.0f ? 1.0f : -1.0f);
							ox = tx;
							oy = ty;
						}
						if (ox < -1.0f) ox = -1.0f;
						if (ox > 1.0f) ox = 1.0f;
						if (oy < -1.0f) oy = -1.0f;
						if (oy > 1.0f) oy = 1.0f;
						pk = ((uint32_t)(uint16_t)(int16_t)lrintf(ox * 32767.0f)) |
							(((uint32_t)(uint16_t)(int16_t)lrintf(oy * 32767.0f)) << 16);
					}
				}
				face_normals[t] = pk;
			}
			rt_hit_write(materials_at + (triangle_count + 1u) / 2u + vertex_count * 3u,
				face_normals, triangle_count);
			free(face_normals);
		}
	}
	record[0] = corners_at;
	record[1] = attributes_at;
	record[2] = materials_at;
	record[3] = header->opaque_count;
	rt_hit_write(RT_HIT_MESH + id * 4u, record, 4);
	{
		uint32_t scene_mesh[SCENE_MESH_WORDS];
		float centre_err = (fabsf(mesh->centre[0]) + fabsf(mesh->centre[1]) + fabsf(mesh->centre[2])) * 0.0005f;
		float radius_ceil = mesh->radius * 1.02f + 0.05f + centre_err;

		scene_mesh[SCENE_MESH_CLUSTERS] = 0u;
		scene_mesh[SCENE_MESH_TRI_COUNT] = triangle_count;
		scene_mesh[SCENE_MESH_BOUNDS_XY] = rt_half(mesh->centre[0]) | (rt_half(mesh->centre[1]) << 16);
		scene_mesh[SCENE_MESH_BOUNDS_ZR] = rt_half(mesh->centre[2]) | (rt_half(radius_ceil) << 16);
		rt_hit_write(SCENE_MESH_AT + id * SCENE_MESH_WORDS, scene_mesh, SCENE_MESH_WORDS);
	}
	/* (a skinned one: its rest vertices for the skinning, its corners kept
	for its objects' builds; no structure of its own) */
	if (skinned && !rt_skinned_mesh_keep(mesh, positions, indices, (const uint32_t *)(materials + header->material_count),
		attributes, inverses, node_count))
	{
		free(mesh);
		return;
	}
	/* (a material once a map: the GPU may be reading it) */
	for (index = 0; index < header->material_count; index++)
	{
		if (rt.hit_materials[materials[index].index])
			continue;
		rt.hit_materials[materials[index].index] = 1;
		rt_hit_write(RT_HIT_MATERIAL + materials[index].index * 16u, &materials[index], 16);
		rt.materials_kept[materials[index].index] = materials[index];
		rt_texture_mark_usage(materials[index].base_map, RT_TEX_USE_COLOR);
		rt_texture_mark_usage(materials[index].detail_map, RT_TEX_USE_COLOR);
		rt_texture_mark_usage(materials[index].alpha_map, RT_TEX_USE_COLOR);
		rt_texture_mark_usage(materials[index].orm_map, RT_TEX_USE_COLOR);
		rt_texture_mark_usage(materials[index].lightmap, RT_TEX_USE_COLOR);
		rt_texture_mark_usage(materials[index].multipurpose_map, RT_TEX_USE_MASK);
		rt_texture_mark_usage(materials[index].normal_map, RT_TEX_USE_NORMAL);
		rt_texture_mark_usage(materials[index].bump_map, RT_TEX_USE_NORMAL);
		rt_push_material_to_pbr(&materials[index]);
	}
	/* Track whether any triangle of this mesh uses a two-sided material (SCENE_INSTANCE_TWO_SIDED_BIT) */
	for (index = 0; index < triangle_count; index++)
	{
		uint32_t mat_id = triangle_materials[index];

		if (mat_id < XGPU_WORLD_RT_MATERIALS &&
			(rt.materials_kept[mat_id].flags & XGPU_WORLD_RT_MATERIAL_TWO_SIDED) != 0u)
		{
			mesh->has_two_sided = 1u;
			break;
		}
	}
	/* (its alpha-tested triangles' micromap, made once their maps are
	found: their map coordinates and materials kept till then) */
	if (rt.micromaps && header->opaque_count < triangle_count)
	{
		mesh->omm_uvs = malloc((size_t)vertex_count * 8u);
		mesh->omm_materials = malloc((size_t)(triangle_count - header->opaque_count) * 2u);
		if (mesh->omm_uvs && mesh->omm_materials)
		{
			for (index = 0; index < vertex_count; index++)
			{
				mesh->omm_uvs[index * 2u] = attributes[index].uv[0];
				mesh->omm_uvs[index * 2u + 1u] = attributes[index].uv[1];
			}
			for (index = header->opaque_count; index < triangle_count; index++)
				mesh->omm_materials[index - header->opaque_count] = triangle_materials[index];
			mesh->omm = RT_OMM_WANTED;
			rt.omm_wanted_any = 1;
		}
		else
		{
			free(mesh->omm_uvs);
			free(mesh->omm_materials);
			mesh->omm_uvs = NULL;
			mesh->omm_materials = NULL;
		}
	}
	rt.meshes[id] = mesh;
	rt.meshes_serial++;
	if (!mesh->skinned)
		rt.pending++;
}

/* the materials' evaluations (xgpu_stream.h's WORLD_AO_MESH _MATERIALS),
each in its place in the hit table, checked as the materials are (every
slot in range, every number finite: the shaders read them unchecked) */
void xgpu_vulkan_rt_material_evals(const struct xgpu_world_rt_material_eval *evals, uint32_t count)
{
	uint32_t index, map, field;

	if (!rt.ready || !evals || (!rt.hit_words && !rt_hit_room(0)))
		return;
	for (index = 0; index < count && index < XGPU_WORLD_RT_MATERIALS; index++)
	{
		const struct xgpu_world_rt_material_eval *eval = &evals[index];
		const float *numbers = eval->detail_scale;
		int good = eval->index < XGPU_WORLD_RT_MATERIALS;

		for (map = 0; map < XGPU_WORLD_RT_EVAL_MAPS; map++)
			good = good && eval->slots[map] < XGPU_WORLD_RT_TEXTURES;
		/* (detail_scale, bump_scale and illumination_scale, nine floats) */
		for (field = 0; field < 9; field++)
			good = good && isfinite(numbers[field]);
		good = good && isfinite(eval->specular_brightness) && isfinite(eval->lightmap_brightness_scale);
		/* (the shader's intensity and radiosity power, four floats) */
		for (field = 0; field < 3; field++)
			good = good && isfinite(eval->intensity[field]);
		good = good && isfinite(eval->radiosity_power);
		/* (a change counted: the emitters' list is made from them) */
		if (good && memcmp(rt.hit_words + RT_HIT_EVAL + eval->index * 32u, eval, 128))
		{
			rt_hit_write(RT_HIT_EVAL + eval->index * 32u, eval, 32);
			rt.eval_arrived[eval->index] = 1;
			for (map = 0; map < XGPU_WORLD_RT_EVAL_MAPS; map++)
				rt.eval_slots[eval->index][map] = (uint16_t)eval->slots[map];
			if ((eval->class_bits & XGPU_WORLD_RT_EVAL_CLASS_MASK) == XGPU_WORLD_RT_EVAL_CLASS_ENVIRONMENT)
			{
				rt_texture_mark_usage(eval->slots[0], RT_TEX_USE_COLOR);
				rt_texture_mark_usage(eval->slots[1], RT_TEX_USE_COLOR);
				rt_texture_mark_usage(eval->slots[2], RT_TEX_USE_COLOR);
				rt_texture_mark_usage(eval->slots[3], RT_TEX_USE_COLOR);
				rt_texture_mark_usage(eval->slots[4],
					(eval->class_bits & XGPU_WORLD_RT_EVAL_BIT_BUMP_IS_SPECULAR_MASK) ?
						RT_TEX_USE_COLOR : RT_TEX_USE_NORMAL);
				rt_texture_mark_usage(eval->slots[5], RT_TEX_USE_MASK);
			}
			else if ((eval->class_bits & XGPU_WORLD_RT_EVAL_CLASS_MASK) == XGPU_WORLD_RT_EVAL_CLASS_MODEL)
			{
				rt_texture_mark_usage(eval->slots[0], RT_TEX_USE_COLOR);
				rt_texture_mark_usage(eval->slots[1], RT_TEX_USE_COLOR);
			}
			rt.evals_serial++;
			rt_push_eval_to_pbr(eval);
		}
	}
}

/* the frame's animated values (_MATERIAL_FRAME) into the next copy, which
the frame's passes read (xgpu_vulkan_rt_eval_frame_at); a material not
given this frame keeps what the copy held: a material that animates is
sent every frame, world_rt.c) */
void xgpu_vulkan_rt_material_frame(const struct xgpu_world_rt_material_frame *frames, uint32_t count)
{
	uint32_t index, at;
	static const uint32_t zeros[8];

	if (!rt.ready || (!rt.hit_words && !rt_hit_room(0)))
		return;
	rt.eval_frame = (rt.eval_frame + 1u) % RT_EVAL_FRAMES;
	at = RT_HIT_EVAL_FRAME + rt.eval_frame * XGPU_WORLD_RT_MATERIALS * 8u;
	for (index = 0; frames && index < count && index < XGPU_WORLD_RT_MATERIALS; index++)
	{
		const struct xgpu_world_rt_material_frame *frame = &frames[index];

		if (frame->index < XGPU_WORLD_RT_MATERIALS)
			rt_hit_write(at + frame->index * 8u, isfinite(frame->offset[0]) && isfinite(frame->offset[1]) ? (const void *)frame :
				(const void *)zeros, 8);
	}
}

struct xgpu_vulkan_image *xgpu_vulkan_rt_material_map(uint32_t material, uint32_t map)
{
	uint32_t slot;

	if (!rt.ready || material >= XGPU_WORLD_RT_MATERIALS || map >= XGPU_WORLD_RT_EVAL_MAPS)
		return NULL;
	slot = rt.eval_slots[material][map];
	if (!slot || slot >= XGPU_WORLD_RT_TEXTURES || rt.textures[slot].source == XGPU_STREAM_SOURCE_NONE)
		return NULL;
	return xgpu_vulkan_textures_get(&rt.textures[slot]);
}

uint32_t xgpu_vulkan_rt_material_class(uint32_t material)
{
	if (!rt.ready || !rt.hit_words || material >= XGPU_WORLD_RT_MATERIALS)
		return 0;
	return rt.hit_words[RT_HIT_EVAL + material * 32u + 1u];
}

/* where this frame's animated values start in the hit table (words) */
uint32_t xgpu_vulkan_rt_scene_records_at(void)
{
	return RT_HIT_SCENE;
}

uint32_t xgpu_vulkan_rt_scene_copy(void)
{
	return rt.current >= 0 ? (uint32_t)rt.current : 0u;
}

uint32_t xgpu_vulkan_rt_eval_frame_at(void)
{
	return RT_HIT_EVAL_FRAME + rt.eval_frame * XGPU_WORLD_RT_MATERIALS * 8u;
}

/* the frame's glows (_GLOWS) into the next copy, each given instance's
noted (its first and count): those in order of their instances, each whole
(its material, maps and slots in range, its numbers finite); the rest left
out */
void xgpu_vulkan_rt_glows(const struct xgpu_world_rt_glow *glows, uint32_t count)
{
	uint32_t index, at, kept = 0, last = 0;

	if (!rt.ready || (!rt.hit_words && !rt_hit_room(0)))
		return;
	rt.glow_copy = (rt.glow_copy + 1u) % RT_EVAL_FRAMES;
	at = RT_HIT_GLOWS + rt.glow_copy * RT_GLOW_COPY;
	memset(rt.glow_count, 0, sizeof(rt.glow_count));
	for (index = 0; glows && index < count && index < XGPU_WORLD_RT_GLOWS; index++)
	{
		const struct xgpu_world_rt_glow *glow = &glows[index];
		const float *numbers = &glow->transforms[0][0][0];
		int good = glow->instance < XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM && glow->instance >= last &&
			glow->material < XGPU_WORLD_RT_MATERIALS && glow->map_count >= 1u && glow->map_count <= 4u &&
			isfinite(glow->fade), k;

		for (k = 0; good && k < 4; k++)
			good = glow->slots[k] < XGPU_WORLD_RT_TEXTURES;
		for (k = 0; good && k < 32; k++)
			good = isfinite(numbers[k]);
		if (!good)
			break;
		if (!rt.glow_count[glow->instance])
		{
			rt.glow_first[glow->instance] = (uint16_t)kept;
			rt.glow_material[glow->instance] = (uint16_t)glow->material;
		}
		rt.glow_count[glow->instance]++;
		rt_hit_write(at + kept * XGPU_WORLD_RT_GLOW_WORDS, glow, XGPU_WORLD_RT_GLOW_WORDS);
		last = glow->instance;
		kept++;
	}
	rt.glows_kept = kept;
}

void xgpu_vulkan_rt_glow_draws(uint32_t *at, uint32_t *count)
{
	*at = RT_HIT_GLOWS + rt.glow_copy * RT_GLOW_COPY;
	*count = rt.glows_kept;
}

/* a texture slot's view changed (or will, by the next frame's
rt_textures_find): the sets written before now name the old one. The
version after the current one, as a change made without a new version
(xgpu_vulkan_rt_textures': its view found again the next frame) still
reaches every set written before it, and a set written later at the
current version writes the slot again, which costs one descriptor */
static void rt_hit_set_bindless_seed(VkImageView stand_in, VkImageView cube_stand_in);

static void rt_bindless_tex_dirty(uint32_t slot)
{
	if (!rt.update_after_bind || slot >= RT_TEXTURE_SLOTS || rt.tex_dirty[slot])
		return;
	rt.tex_dirty[slot] = 1;
	rt.dirty_tex_slots[rt.dirty_tex_count++] = (uint16_t)slot;
	rt.hit_tex_generation++;
}

static void rt_bindless_gel_dirty(uint32_t slot)
{
	if (!rt.update_after_bind || !slot || slot >= XGPU_VULKAN_RT_GELS || rt.gel_dirty[slot])
		return;
	rt.gel_dirty[slot] = 1;
	rt.dirty_gel_slots[rt.dirty_gel_count++] = (uint16_t)slot;
	rt.hit_tex_generation++;
}

static void rt_bindless_dirty_clear(void)
{
	uint32_t i;

	for (i = 0; i < rt.dirty_tex_count; i++)
		rt.tex_dirty[rt.dirty_tex_slots[i]] = 0;
	rt.dirty_tex_count = 0;
	for (i = 0; i < rt.dirty_gel_count; i++)
		rt.gel_dirty[rt.dirty_gel_slots[i]] = 0;
	rt.dirty_gel_count = 0;
}

static void rt_texture_changed(uint32_t slot)
{
	rt.texture_versions[slot] = rt.hit_version + 1u;
}

static void rt_texture_unresolved_set(uint32_t slot)
{
	uint64_t bit = 1ull << (slot & 63u);

	if (!(rt.textures_unresolved[slot >> 6] & bit))
	{
		rt.textures_unresolved[slot >> 6] |= bit;
		rt.textures_unresolved_count++;
	}
}

static void rt_texture_unresolved_clear(uint32_t slot)
{
	uint64_t bit = 1ull << (slot & 63u);

	if (rt.textures_unresolved[slot >> 6] & bit)
	{
		rt.textures_unresolved[slot >> 6] &= ~bit;
		if (rt.textures_unresolved_count)
			rt.textures_unresolved_count--;
	}
}

void xgpu_vulkan_rt_textures(const struct xgpu_world_rt_texture *textures, uint32_t count)
{
	uint32_t index;

	if (!rt.ready || !textures)
		return;
	for (index = 0; index < count && index < XGPU_WORLD_RT_TEXTURES; index++)
	{
		uint32_t slot = textures[index].slot;

		if (!slot || slot >= XGPU_WORLD_RT_TEXTURES)
			continue;
		if (slot >= RT_HOST_TEX_FIRST && rt.host_images[XGPU_WORLD_RT_TEXTURES - 1u - slot])
			continue;
		rt.textures[slot] = textures[index].stage;
		/* (found again at the next frame) */
		if (rt.texture_views[slot] != VK_NULL_HANDLE)
			rt_bindless_tex_dirty(slot);
		if (rt.cube_views[slot] != VK_NULL_HANDLE)
			rt_bindless_gel_dirty(slot);
		rt_texture_changed(slot);
		rt.texture_views[slot] = VK_NULL_HANDLE;
		rt.cube_views[slot] = VK_NULL_HANDLE;
		if (textures[index].stage.source != XGPU_STREAM_SOURCE_NONE)
		{
			if (slot > rt.texture_max_slot)
				rt.texture_max_slot = slot;
			rt_texture_unresolved_set(slot);
		}
		else
		{
			rt.texture_usage[slot] = 0;
			rt_texture_unresolved_clear(slot);
		}
	}
}

void xgpu_vulkan_rt_fog_screen_maps(const struct xgpu_stream_texture_stage *stages, uint32_t count)
{
	uint32_t layer;

	if (!rt.ready)
		return;
	for (layer = 0; layer < XGPU_VULKAN_RT_FOG_SCREEN_LAYERS; layer++)
	{
		struct xgpu_stream_texture_stage stage;
		uint32_t slot = XGPU_VULKAN_RT_FOG_SCREEN_SLOT + layer;

		memset(&stage, 0, sizeof(stage));
		if (stages && layer < count)
			stage = stages[layer];
		if (!memcmp(&rt.textures[slot], &stage, sizeof(stage)))
			continue;
		rt.textures[slot] = stage;
		/* (found again at the next frame; none: the stand-in) */
		if (rt.texture_views[slot] != VK_NULL_HANDLE)
			rt_bindless_tex_dirty(slot);
		if (slot < XGPU_VULKAN_RT_GELS && rt.cube_views[slot] != VK_NULL_HANDLE)
			rt_bindless_gel_dirty(slot);
		rt_texture_changed(slot);
		rt.texture_views[slot] = VK_NULL_HANDLE;
		rt.cube_views[slot] = VK_NULL_HANDLE;
		if (stage.source != XGPU_STREAM_SOURCE_NONE)
		{
			if (slot > rt.texture_max_slot)
				rt.texture_max_slot = slot;
			rt_texture_unresolved_set(slot);
		}
		else
			rt_texture_unresolved_clear(slot);
		rt.hit_version++;
	}
}

int xgpu_vulkan_rt_gel_found(uint32_t slot)
{
	return rt.ready && slot && slot < XGPU_WORLD_RT_TEXTURES && rt.cube_views[slot] != VK_NULL_HANDLE;
}

static int rt_is_stand_in_view(VkImageView view)
{
	if (view == VK_NULL_HANDLE)
		return 0;
	if (rt.stand_in && view == xgpu_vulkan_image_view(rt.stand_in))
		return 1;
	if (rt.stand_in_black && view == xgpu_vulkan_image_view(rt.stand_in_black))
		return 1;
	if (rt.stand_in_flat_normal && view == xgpu_vulkan_image_view(rt.stand_in_flat_normal))
		return 1;
	return 0;
}

static uint32_t rt_slot_stand_in_kind(uint32_t slot)
{
	unsigned char use;

	if (!slot || slot >= XGPU_WORLD_RT_TEXTURES)
		return 0u;
	use = rt.texture_usage[slot];
	if (use & RT_TEX_USE_COLOR)
		return 0u;
	if (use & RT_TEX_USE_NORMAL)
		return 2u;
	if (use & RT_TEX_USE_MASK)
		return 1u;
	return 0u;
}

static VkImageView rt_slot_stand_in_view(uint32_t slot, VkImageView white_stand_in)
{
	uint32_t kind = rt_slot_stand_in_kind(slot);

	if (kind == 2u && rt.stand_in_flat_normal)
		return xgpu_vulkan_image_view(rt.stand_in_flat_normal);
	if (kind == 1u && rt.stand_in_black)
		return xgpu_vulkan_image_view(rt.stand_in_black);
	return white_stand_in;
}

static void rt_texture_mark_usage(uint32_t slot, unsigned char usage)
{
	uint32_t before, after;

	if (!slot || slot >= XGPU_WORLD_RT_TEXTURES)
		return;
	before = rt_slot_stand_in_kind(slot);
	rt.texture_usage[slot] |= usage;
	after = rt_slot_stand_in_kind(slot);
	if (before == after)
		return;
	if (rt.texture_views[slot] == VK_NULL_HANDLE || rt_is_stand_in_view(rt.texture_views[slot]))
	{
		if (rt.texture_views[slot] != VK_NULL_HANDLE && rt.stand_in)
			rt.texture_views[slot] = rt_slot_stand_in_view(slot, xgpu_vulkan_image_view(rt.stand_in));
		rt_texture_changed(slot);
		rt_bindless_tex_dirty(slot);
		rt.hit_version++;
	}
}

/* the hit sets' semantic stand-in textures (1x1 white, black, flat normal) and
their sampler, made once: what a set names in every slot that has no image of
its own, so a set can be made whether or not the scene has been built (its draws
are drawn from the first frame: xgpu_vulkan_rt_hit_set); FALSE if out of memory */
static int rt_stand_in_make(void)
{
	static const unsigned char white[4] = { 255, 255, 255, 255 };
	static const unsigned char black[4] = { 0, 0, 0, 0 };
	static const unsigned char flat_normal[4] = { 128, 128, 255, 255 };
	struct xgpu_vulkan_image_description description;
	struct xgpu_vulkan_sampler_description sampler;

	if (rt.stand_in && rt.stand_in_black && rt.stand_in_flat_normal &&
		rt.cube_stand_in && rt.sampler && rt.gel_sampler)
		return 1;
	if (!rt.stand_in)
	{
		memset(&description, 0, sizeof(description));
		description.type = XGPU_VULKAN_IMAGE_2D;
		description.format = XGPU_VULKAN_FORMAT_RGBA8;
		description.usage = XGPU_VULKAN_USAGE_SAMPLED;
		description.width = description.height = description.depth_or_layers = description.levels = 1;
		rt.stand_in = xgpu_vulkan_image_create(&description);
		if (!rt.stand_in)
			return 0;
		xgpu_vulkan_image_upload(rt.stand_in, 0, 0, 0, 0, 0, 1, 1, 1, white, 4, 4);
	}
	if (!rt.stand_in_black)
	{
		memset(&description, 0, sizeof(description));
		description.type = XGPU_VULKAN_IMAGE_2D;
		description.format = XGPU_VULKAN_FORMAT_RGBA8;
		description.usage = XGPU_VULKAN_USAGE_SAMPLED;
		description.width = description.height = description.depth_or_layers = description.levels = 1;
		rt.stand_in_black = xgpu_vulkan_image_create(&description);
		if (!rt.stand_in_black)
			return 0;
		xgpu_vulkan_image_upload(rt.stand_in_black, 0, 0, 0, 0, 0, 1, 1, 1, black, 4, 4);
	}
	if (!rt.stand_in_flat_normal)
	{
		memset(&description, 0, sizeof(description));
		description.type = XGPU_VULKAN_IMAGE_2D;
		description.format = XGPU_VULKAN_FORMAT_RGBA8;
		description.usage = XGPU_VULKAN_USAGE_SAMPLED;
		description.width = description.height = description.depth_or_layers = description.levels = 1;
		rt.stand_in_flat_normal = xgpu_vulkan_image_create(&description);
		if (!rt.stand_in_flat_normal)
			return 0;
		xgpu_vulkan_image_upload(rt.stand_in_flat_normal, 0, 0, 0, 0, 0, 1, 1, 1, flat_normal, 4, 4);
	}
	if (!rt.cube_stand_in)
	{
		uint32_t face;

		memset(&description, 0, sizeof(description));
		description.type = XGPU_VULKAN_IMAGE_CUBE;
		description.format = XGPU_VULKAN_FORMAT_RGBA8;
		description.usage = XGPU_VULKAN_USAGE_SAMPLED;
		description.width = description.height = description.depth_or_layers = description.levels = 1;
		rt.cube_stand_in = xgpu_vulkan_image_create(&description);
		if (!rt.cube_stand_in)
			return 0;
		for (face = 0; face < 6; face++)
			xgpu_vulkan_image_upload(rt.cube_stand_in, 0, face, 0, 0, 0, 1, 1, 1, white, 4, 4);
	}
	if (!rt.sampler)
	{
		const char *env = getenv("HALO_RT_ANISOTROPY");
		int aniso = 16;

		if (env && *env)
		{
			char *end = NULL;
			long parsed = strtol(env, &end, 10);

			if (end != env && !*end)
				aniso = parsed < 1 ? 1 : parsed > 16 ? 16 : (int)parsed;
		}
		memset(&sampler, 0, sizeof(sampler));
		sampler.minify = sampler.magnify = XGPU_VULKAN_FILTER_LINEAR;
		sampler.mip = XGPU_VULKAN_MIP_LINEAR;
		sampler.address[0] = sampler.address[1] = sampler.address[2] = XGPU_VULKAN_ADDRESS_WRAP;
		sampler.anisotropy = (uint8_t)aniso;
		rt.sampler = xgpu_vulkan_sampler(&sampler);
	}
	if (!rt.gel_sampler)
	{
		memset(&sampler, 0, sizeof(sampler));
		sampler.minify = sampler.magnify = XGPU_VULKAN_FILTER_LINEAR;
		sampler.mip = XGPU_VULKAN_MIP_LINEAR;
		sampler.address[0] = sampler.address[1] = sampler.address[2] = XGPU_VULKAN_ADDRESS_WRAP;
		sampler.anisotropy = 1;
		rt.gel_sampler = xgpu_vulkan_sampler(&sampler);
	}
	/* (every slot without an image of its own names the stand-in, and
	every slot the sampler) */
	rt.textures_all_version = rt.hit_version + 1u;
	rt.hit_version++;
	if (rt.sampler != VK_NULL_HANDLE && rt.gel_sampler != VK_NULL_HANDLE)
	{
		if (rt.update_after_bind)
		{
			rt_hit_set_bindless_seed(xgpu_vulkan_image_view(rt.stand_in),
				xgpu_vulkan_image_view(rt.cube_stand_in));
			if (rt.hit_current >= 0)
			{
				rt.hit_bindless_sync_all = 1;
				rt.hit_tex_generation++;
			}
		}
		return 1;
	}
	return 0;
}

/* the textures' slots' images found for this submission (each frame: so
the texture cache keeps them, and one made again is seen), at most
RT_TEXTURES_FOUND new ones; a slot whose view changed changes the hit
sets' version */
/* (xgpu_vulkan_rt_loading's: the scene settled now, every already-received
texture slot found at once without the per-frame cap) */
static int rt_settling;

/* a slot's image found now (its views, the stand-in where it has none) */
static void rt_texture_find(uint32_t slot)
{
	const struct xgpu_stream_texture_stage *stage = &rt.textures[slot];
	struct xgpu_vulkan_image *image = NULL;
	VkImageView view;

	/* (as a draw's stage: an Xbox texture with its palette, a P8 bump
	map's vector palette, not its indices as grey) */
	if (stage->source == XGPU_STREAM_SOURCE_TEXTURE || stage->source == XGPU_STREAM_SOURCE_IMAGE)
		image = xgpu_vulkan_textures_get(stage);
	/* (a cube map, a light's gel, in the gels' array at its slot) */
	view = image && xgpu_vulkan_image_description(image)->type == XGPU_VULKAN_IMAGE_CUBE ?
		xgpu_vulkan_image_view(image) : VK_NULL_HANDLE;
	if (view != rt.cube_views[slot])
	{
		rt.cube_views[slot] = view;
		rt_texture_changed(slot);
		rt_bindless_gel_dirty(slot);
		rt.hit_version++;
	}
	/* (a 2D one alone: the array is of 2D images) */
	view = image && xgpu_vulkan_image_description(image)->type == XGPU_VULKAN_IMAGE_2D ?
		xgpu_vulkan_image_view(image) : VK_NULL_HANDLE;
	if (!view)
		view = rt_slot_stand_in_view(slot, xgpu_vulkan_image_view(rt.stand_in));
	if (view != rt.texture_views[slot])
	{
		rt_texture_changed(slot);
		rt.texture_views[slot] = view;
		rt_bindless_tex_dirty(slot);
		rt.hit_version++;
	}
	rt_texture_unresolved_clear(slot);
}

uint64_t xgpu_vulkan_rt_cube_version(uint32_t slot)
{
	if (slot >= XGPU_WORLD_RT_TEXTURES || !rt.cube_views[slot])
		return 0;
	return rt.texture_versions[slot] > rt.textures_all_version ? rt.texture_versions[slot] : rt.textures_all_version;
}

static void rt_textures_find(void)
{
	uint32_t slot, id, found = 0, limit;
	uint64_t serial = xgpu_vulkan_serial();

	if (rt.textures_serial == serial || !rt.hit_layout)
		return;
	rt.textures_serial = serial;
	if (!rt_stand_in_make())
		return;
	/* Eagerly bind alpha maps of meshes awaiting opacity micromaps so
	rt_omm_make() can build their OMMs before rt_meshes_build() builds their
	first BLAS, avoiding a throwaway non-OMM BLAS build and compaction on BSP
	switches. */
	if (rt.micromaps && !rt.omm_failed && rt.omm_wanted_any)
	{
		int any_wanted = 0;

		for (id = 1; id < XGPU_STREAM_WORLD_AO_MESHES; id++)
		{
			const struct rt_mesh *mesh = rt.meshes[id];
			uint32_t index;

			if (!mesh || mesh->omm != RT_OMM_WANTED || !mesh->omm_materials)
				continue;
			any_wanted = 1;
			for (index = 0; index < mesh->count - mesh->opaque_count; index++)
			{
				uint32_t material = mesh->omm_materials[index];
				uint32_t alpha_slot;

				if (index && material == mesh->omm_materials[index - 1u])
					continue;
				if (rt.materials_kept[material].flags & XGPU_WORLD_RT_MATERIAL_TRANSPARENT)
					continue;
				alpha_slot = rt.materials_kept[material].alpha_map;
				if (alpha_slot && alpha_slot < RT_TEXTURE_SLOTS &&
					rt.textures[alpha_slot].source != XGPU_STREAM_SOURCE_NONE && !rt.texture_views[alpha_slot])
					rt_texture_find(alpha_slot);
			}
		}
		if (!any_wanted)
			rt.omm_wanted_any = 0;
	}
	limit = rt.texture_max_slot;
	if (!limit)
		return;
	if (limit >= RT_TEXTURE_SLOTS)
		limit = RT_TEXTURE_SLOTS - 1u;
	if (rt_settling)
	{
		/* (under the loading screen every already-received slot: rt_settle) */
		for (slot = 1; slot <= limit; slot++)
		{
			if (rt.textures[slot].source == XGPU_STREAM_SOURCE_NONE)
				continue;
			rt_texture_find(slot);
		}
		return;
	}
	/* Resolve newly arrived / unresolved slots first (up to RT_TEXTURES_FOUND per frame)
	using the sparse unresolved bitset so steady-state frames do zero full-table scans. */
	if (rt.textures_unresolved_count)
	{
		uint32_t words = (limit >> 6) + 1u, w;

		for (w = 0; w < words && found < RT_TEXTURES_FOUND; w++)
		{
			uint64_t mask = rt.textures_unresolved[w];

			while (mask && found < RT_TEXTURES_FOUND)
			{
				uint32_t bit = (uint32_t)__builtin_ctzll(mask);
				uint32_t s = (w << 6) | bit;

				mask &= mask - 1ull;
				if (s == 0 || s > limit || rt.textures[s].source == XGPU_STREAM_SOURCE_NONE)
				{
					rt_texture_unresolved_clear(s);
					continue;
				}
				if (!rt.texture_views[s])
					found++;
				rt_texture_find(s);
			}
		}
	}
	/* Rolling 1/32 keep-alive slice over already-resolved active slots so every texture
	stays fresh in the 30-second cache and sees updates without scanning all 4100 slots
	on every frame. */
	{
		uint32_t budget = (limit + 31u) / 32u, checked;

		if (budget < 16u)
			budget = 16u;
		if (budget > limit)
			budget = limit;
		slot = rt.texture_keepalive_cursor;
		if (slot < 1u || slot > limit)
			slot = 1u;
		for (checked = 0; checked < budget; checked++)
		{
			if (rt.textures[slot].source != XGPU_STREAM_SOURCE_NONE && rt.texture_views[slot])
				rt_texture_find(slot);
			slot = slot < limit ? slot + 1u : 1u;
		}
		rt.texture_keepalive_cursor = slot;
	}
}

/* (lt2's objects' glows: xgpu_vulkan_lt2_lights.c) the glows' maps from the
hit table's word at, count records (as xgpu_vulkan_rt_store_glow_maps_found
reads them), each slot given and not looked for yet found now: a glow new
to the frame is summed the frame it comes, not once rt_textures_find's
RT_TEXTURES_FOUND a frame (a load's spreading over frames, for the scene's
other slots) reaches its maps */
void xgpu_vulkan_rt_textures_find_glows(uint32_t at, uint32_t count)
{
	uint32_t index, k;

	if (!rt.ready || !rt.hit_words || !rt.hit_layout || !rt_stand_in_make())
		return;
	for (index = 0; index < count; index++)
	{
		struct xgpu_world_rt_glow glow;

		memcpy(&glow, rt.hit_words + at + index * XGPU_WORLD_RT_GLOW_WORDS, sizeof(glow));
		for (k = 0; k < glow.map_count && k < 4u; k++)
			if (glow.slots[k] && glow.slots[k] < RT_TEXTURE_SLOTS &&
				rt.textures[glow.slots[k]].source != XGPU_STREAM_SOURCE_NONE && !rt.texture_views[glow.slots[k]])
				rt_texture_find(glow.slots[k]);
	}
}

void xgpu_vulkan_rt_textures_find_material(uint32_t material)
{
	uint32_t map;

	if (!rt.ready || !rt.hit_layout || material >= XGPU_WORLD_RT_MATERIALS || !rt_stand_in_make())
		return;
	for (map = 0; map < XGPU_WORLD_RT_EVAL_MAPS; map++)
	{
		uint32_t slot = rt.eval_slots[material][map];

		if (slot && slot < RT_TEXTURE_SLOTS &&
			rt.textures[slot].source != XGPU_STREAM_SOURCE_NONE && !rt.texture_views[slot])
			rt_texture_find(slot);
	}
}

void xgpu_vulkan_rt_textures_find_gel(uint32_t slot)
{
	if (!rt.ready || !rt.hit_layout || !slot || slot >= XGPU_WORLD_RT_TEXTURES || !rt_stand_in_make())
		return;
	if (rt.textures[slot].source != XGPU_STREAM_SOURCE_NONE && !rt.cube_views[slot])
		rt_texture_find(slot);
}

const struct xgpu_stream_texture_stage *xgpu_vulkan_rt_texture_stage(uint32_t slot)
{
	if (!rt.ready || !slot || slot >= XGPU_WORLD_RT_TEXTURES ||
		rt.textures[slot].source == XGPU_STREAM_SOURCE_NONE)
		return NULL;
	if (rt_is_stand_in_view(rt.texture_views[slot]) && !rt.cube_views[slot])
		return NULL;
	return &rt.textures[slot];
}

void xgpu_vulkan_rt_textures_again(void)
{
	/* (a replay played from its start again: the slots as at the stream's
	start, none given, until the stream gives them again; each image then
	found, RT_TEXTURES_FOUND a frame) */
	memset(rt.textures, 0, sizeof(rt.textures));
	memset(rt.texture_views, 0, sizeof(rt.texture_views));
	memset(rt.texture_usage, 0, sizeof(rt.texture_usage));
	memset(rt.host_images, 0, sizeof(rt.host_images));
	rt.textures_all_version = rt.hit_version + 1u;
	memset(rt.cube_views, 0, sizeof(rt.cube_views));
	rt_bindless_dirty_clear();
	if (rt.update_after_bind)
	{
		rt.hit_bindless_sync_all = 1;
		rt.hit_tex_generation++;
	}
	memset(rt.textures_unresolved, 0, sizeof(rt.textures_unresolved));
	rt.textures_unresolved_count = 0;
	rt.texture_max_slot = 0;
	rt.texture_keepalive_cursor = 1;
	rt.textures_serial = 0;
	rt.hit_version++;
}

uint16_t xgpu_vulkan_rt_register_host_image(struct xgpu_vulkan_image *img, uint32_t usage)
{
	VkImageView view;
	uint32_t i;

	if (!rt.ready || !img)
		return 0u;
	view = xgpu_vulkan_image_view(img);
	if (view == VK_NULL_HANDLE)
		return 0u;
	/* Deduplicate by image pointer so each baked recipe registers at most once. */
	for (i = 0u; i < RT_HOST_TEX_COUNT; i++)
	{
		uint32_t slot = XGPU_WORLD_RT_TEXTURES - 1u - i;

		if (rt.host_images[i] == img)
		{
			rt.texture_usage[slot] |= (unsigned char)(usage & 7u);
			if (rt.texture_views[slot] != view)
			{
				rt.texture_views[slot] = view;
				rt_texture_changed(slot);
				rt_bindless_tex_dirty(slot);
				rt.hit_version++;
			}
			return (uint16_t)slot;
		}
	}
	/* Allocate top-down from dedicated host range [476..511], never colliding with guest slots. */
	for (i = 0u; i < RT_HOST_TEX_COUNT; i++)
	{
		uint32_t slot = XGPU_WORLD_RT_TEXTURES - 1u - i;

		if (!rt.host_images[i] && rt.textures[slot].source == XGPU_STREAM_SOURCE_NONE)
		{
			rt.host_images[i] = img;
			rt.texture_usage[slot] = (unsigned char)(usage & 7u);
			rt.texture_views[slot] = view;
			rt.cube_views[slot] = VK_NULL_HANDLE;
			rt_texture_unresolved_clear(slot);
			rt_texture_changed(slot);
			rt_bindless_tex_dirty(slot);
			rt.hit_version++;
			return (uint16_t)slot;
		}
	}
	return 0u;
}

void xgpu_vulkan_rt_unregister_host_image(const struct xgpu_vulkan_image *img)
{
	uint32_t i;

	if (!rt.ready || !img)
		return;
	for (i = 0u; i < RT_HOST_TEX_COUNT; i++)
	{
		uint32_t slot = XGPU_WORLD_RT_TEXTURES - 1u - i;

		if (rt.host_images[i] == img)
		{
			rt.host_images[i] = NULL;
			rt.texture_views[slot] = VK_NULL_HANDLE;
			rt.texture_usage[slot] = 0u;
			rt_texture_changed(slot);
			rt_bindless_tex_dirty(slot);
			rt.hit_version++;
		}
	}
}

/* ---------- the store's lattice (lt2's bake: xgpu_vulkan_lt2_bake.c,
lt/lt2_bake.glsl; ~/dev/rt2-live-bake-design.md)

The still world's light on the level's structure, a lattice of texels on
each of its triangles whose material has a lightmap page (the surfaces
the level's makers lit; never a texel of it read). Shared out as the
level's makers shared their lightmap's texels: each triangle's spacing
the same scale lambda of its own lightmap texel's side (its area over
its texels on its page: its UV area times the page's width and height,
the sizes the engine sends, xgpu_vulkan_rt_lightmap_size), lambda the
least whose texels fit the bake's (xgpu_vulkan_rt_store_lattice). So b30's ocean
backdrop (125 m a lightmap texel) stays coarse and its island (2-4 m)
and a10's rooms (under 1.5 m) take the texels. Where a page's size is not
known (a recording made before the engine sent them), one world spacing
for every lit triangle, a triangle's subdivisions at most
RT_STORE_BACKDROP_R (the backdrop's few vast triangles: b30's 53 ocean
ones, ~1.3 km a side, a coarse lattice), made again by the sizes once
they come */

/* the lattice's header in the hit table: mesh 0's record (no mesh has id 0,
xgpu_vulkan_rt_mesh_indexed): the triangles' table's word, the mesh, its
triangles, its texels (lt/lt2_bake.glsl's); the table a word a triangle,
then the edges' table, three words a triangle (rt_store_edges) */
#define RT_STORE_HEADER (RT_HIT_MESH + 0u)
/* the most subdivisions a triangle's side takes (its table word's low 10
bits; its first texel the 22 above, so 4M texels at most) */
#define RT_STORE_MOST_R 1023u
#define RT_STORE_MOST_TEXELS (1u << 22)
/* (one world spacing, the lightmap's sizes not known) the most
subdivisions a triangle takes: its texels at most 2,145, a 1.3 km
backdrop triangle ~20 m a texel; never reached by the playable world's
triangles at the spacings the budget gives (b30: under ~0.6 m a texel
where a triangle is under ~40 m) */
#define RT_STORE_BACKDROP_R 64u

/* (lt2's bake's own timing, xgpu_vulkan_lt2_bake.c: a timestamp's
nanoseconds on the queue, 0 none) */
float xgpu_vulkan_rt_timestamp_period(void);
float xgpu_vulkan_rt_timestamp_period(void)
{
	return rt.ready ? rt.timestamp_period : 0.0f;
}

/* the lattice's header written (words at RT_STORE_HEADER + at): in the
mapped hit table, in place, which the submitted frames' kernels read as
they run (lt/lt2_bake.glsl's lt2_bake_point: the triangles' table, their
texels in the bake's buffer bound with them), so once the GPU is past them:
a frame before the change read with the new lattice indexes its bake's
buffer by another BSP's triangles, past its end where that lattice has
more texels. A lattice changes at a BSP's switch and a map's end alone */
static void rt_store_header_write(uint32_t at, const uint32_t *words, uint32_t count)
{
	uint64_t submitted = xgpu_vulkan_serial() - 1u;

	if (!memcmp(rt.hit_words + RT_STORE_HEADER + at, words, (size_t)count * 4u))
		return;
	if (submitted)
		xgpu_vulkan_wait(submitted);
	rt_hit_write(RT_STORE_HEADER + at, words, count);
}

static void rt_terrain_release_clutter_meshes(void);

/* the lattice let go of (its structure's mesh gone, the map's end): its
header says none */
static void rt_store_forget(void)
{
	static const uint32_t none[4] = { 0u, 0u, 0u, 0u };

	if (rt.hit_words && rt.hit_buffer.mapped && rt.hit_used >= RT_HIT_DATA)
		rt_store_header_write(0u, none, 4u);
	rt.store_mesh = rt.store_texels = rt.store_most = 0;
	rt.hit_version++;
	xgpu_vulkan_scenery_reset();
	xgpu_vulkan_terrain_reset();
	rt_terrain_release_clutter_meshes();
	rt.clutter_mat_uploaded = 0;
	rt.terrain_scenery_seen_bsp = 0u;
}

/* a lattice of r subdivisions' texels */
static uint64_t rt_store_points(uint32_t r)
{
	return (uint64_t)(r + 1u) * (r + 2u) / 2u;
}

/* a triangle's subdivisions at spacing lambda: its longest side over
lambda, at least 1 (its corners), at most RT_STORE_BACKDROP_R; 0 where
it is not lit by its makers (lit 0: no lightmap page) */
static uint32_t rt_store_r(float longest, float texel, double lambda, int by_lightmap)
{
	double r;

	if (!(texel > 0.0f))
		return 0u;
	r = ceil((double)longest / (lambda * (double)texel));
	return r < 1.0 ? 1u : r > (double)(by_lightmap ? RT_STORE_MOST_R : RT_STORE_BACKDROP_R) ?
		(by_lightmap ? RT_STORE_MOST_R : RT_STORE_BACKDROP_R) : (uint32_t)r;
}

/* the structure's mesh the store is of: a structure instance at the
world's own place (its BSP: world_rt.c's first instance, its transform
the identity; the scenery's placements are structure instances too,
placed) whose mesh has attributes in the hit table, the largest such; 0
none */
static uint32_t rt_store_structure(void)
{
	static const float identity[3][4] = { { 1.0f, 0.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f, 0.0f },
		{ 0.0f, 0.0f, 1.0f, 0.0f } };
	uint32_t index, best = 0, most = 0;

	if (!rt.hit_words)
		return 0;
	for (index = 0; index < rt.given_count; index++)
	{
		const struct xgpu_world_ao_instance *given = &rt.given[index];
		const struct rt_mesh *mesh = given->mesh < XGPU_STREAM_WORLD_AO_MESHES ? rt.meshes[given->mesh] : NULL;

		if (given->kind != XGPU_WORLD_AO_INSTANCE_STRUCTURE || !mesh || !mesh->indexed || mesh->skinned ||
			memcmp(given->transform, identity, sizeof(identity)) ||
			!rt.hit_words[RT_HIT_MESH + given->mesh * 4u + 1u] || mesh->count <= most)
			continue;
		best = given->mesh;
		most = mesh->count;
	}
	return best;
}

/* the store's layout's inputs for mesh id: each triangle's longest side
(world units) into longest, and into lit 1 where its makers lit it (a
lightmap page, its layout's area on it not 0), else 0. FALSE: none */
static int rt_store_sides(uint32_t id, float *longest, float *texel, int *by_lightmap)
{
	const struct rt_mesh *mesh = rt.meshes[id];
	const uint32_t *record = rt.hit_words + RT_HIT_MESH + id * 4u;
	uint32_t corners = record[0], attributes = record[1], materials = record[2];
	uint32_t positions = materials + (mesh->count + 1u) / 2u, t;

	*by_lightmap = 1;
	for (t = 0; t < mesh->count; t++)
	{
		float p[3][3], uv[3][2], e[3][3], cross[3], area, uv_area;
		uint32_t material = (rt.hit_words[materials + t / 2u] >> ((t & 1u) * 16u)) & 0xFFFFu, slot, c, k;

		for (c = 0; c < 3; c++)
		{
			uint32_t v = rt.hit_words[corners + t * 3u + c], packed = rt.hit_words[attributes + v * 6u + 4u];

			memcpy(p[c], rt.hit_words + positions + v * 3u, sizeof(p[c]));
			uv[c][0] = (float)(int16_t)(packed & 0xFFFFu) / 32767.0f;
			uv[c][1] = (float)(int16_t)(packed >> 16) / 32767.0f;
		}
		for (c = 0; c < 3; c++)
		{
			for (k = 0; k < 3; k++)
				e[c][k] = p[(c + 1u) % 3u][k] - p[c][k];
		}
		longest[t] = 0.0f;
		for (c = 0; c < 3; c++)
		{
			float length = sqrtf(e[c][0] * e[c][0] + e[c][1] * e[c][1] + e[c][2] * e[c][2]);

			if (length > longest[t])
				longest[t] = length;
		}
		cross[0] = e[0][1] * e[1][2] - e[0][2] * e[1][1];
		cross[1] = e[0][2] * e[1][0] - e[0][0] * e[1][2];
		cross[2] = e[0][0] * e[1][1] - e[0][1] * e[1][0];
		area = 0.5f * sqrtf(cross[0] * cross[0] + cross[1] * cross[1] + cross[2] * cross[2]);
		uv_area = 0.5f * fabsf((uv[1][0] - uv[0][0]) * (uv[2][1] - uv[0][1]) - (uv[2][0] - uv[0][0]) *
			(uv[1][1] - uv[0][1]));
		slot = material < XGPU_WORLD_RT_MATERIALS && rt.hit_materials[material] ? rt.materials_kept[material].lightmap : 0u;
		/* (lit by its makers: a lightmap page and a layout of its own on it;
		its lightmap texel's side where its page's size is known: the
		square root of its area over its texels there, its UV area times
		the page's width and height, Bungie's own share) */
		texel[t] = 0.0f;
		if (slot && slot < XGPU_WORLD_RT_TEXTURES && uv_area > 0.0f && area > 0.0f && isfinite(area))
		{
			uint32_t width, height;

			if (xgpu_vulkan_rt_lightmap_size(slot, &width, &height) && width && height)
				texel[t] = sqrtf(area / (uv_area * (float)width * (float)height));
			else
			{
				texel[t] = 1.0f;
				*by_lightmap = 0;
			}
		}
	}
	/* (one unknown page: every lit triangle by one spacing) */
	if (!*by_lightmap)
	{
		for (t = 0; t < mesh->count; t++)
			texel[t] = texel[t] > 0.0f ? 1.0f : 0.0f;
	}
	return 1;
}

/* whether every lit triangle's lightmap page size is known for mesh id
(the first unknown one ends the search: none known, as with a recording
made before the sizes were sent, costs a triangle or two) */
static int rt_store_sizes_known(uint32_t id)
{
	const struct rt_mesh *mesh = rt.meshes[id];
	uint32_t materials = rt.hit_words[RT_HIT_MESH + id * 4u + 2u], t, last = 0xFFFFFFFFu;

	for (t = 0; t < mesh->count; t++)
	{
		uint32_t material = (rt.hit_words[materials + t / 2u] >> ((t & 1u) * 16u)) & 0xFFFFu, slot;

		if (material == last)
			continue;
		last = material;
		slot = material < XGPU_WORLD_RT_MATERIALS && rt.hit_materials[material] ? rt.materials_kept[material].lightmap : 0u;
		if (slot && slot < XGPU_WORLD_RT_TEXTURES && !xgpu_vulkan_rt_lightmap_size(slot, NULL, NULL))
			return 0;
	}
	return 1;
}

/* ---------- the lattice's edges (lt/lt2_bake_stitch.comp)

Each triangle's lattice is sampled on its own, its texels' samples
drawn within it (a point on an edge from the half of its hat inside its
triangle), so two triangles sharing an edge each held their own estimate
of the light along it and the bake stepped there by a few percent. The
stitch makes them one: each edge texel the mean of its own and the
neighbour's light at the same point, each corner the mean of the fan's.
Its table: three words a triangle, after the triangles' table in the same
room (the edge from corner k to corner k + 1, k = 0, 1, 2), each the
triangle across that edge (<< 3), whether its edge runs the same way
(bit 2) and which of its edges it is (bits 0-1); RT_STORE_EDGE_NONE where
the edge is the surface's border, is shared by more than two triangles,
or is a crease: the faces turned more than RT_STORE_STITCH_FACE_COS's
angle apart, or their vertex normals at either end apart (a hard edge
the shading keeps), where the light rightly differs. The corners are
welded by position (RT_STORE_WELD), not by vertex: a vertex split for its
texture or lightmap coordinates is still one point of the surface. */
#define RT_STORE_EDGE_NONE 0xFFFFFFFFu
/* (world units: well under any edge of the structure, well over its
positions' float error) */
#define RT_STORE_WELD (1.0 / 1024.0)
/* (30 degrees between the faces; 10 between the vertex normals at an end) */
#define RT_STORE_STITCH_FACE_COS 0.866f
#define RT_STORE_STITCH_NORMAL_COS 0.985f

struct rt_store_weld
{
	int32_t at[3];
	uint32_t vertex;
};

struct rt_store_edge
{
	uint32_t low, high, which;
};

static int rt_store_weld_order(const void *a, const void *b)
{
	const struct rt_store_weld *x = a, *y = b;
	int k;

	for (k = 0; k < 3; k++)
		if (x->at[k] != y->at[k])
			return x->at[k] < y->at[k] ? -1 : 1;
	return x->vertex < y->vertex ? -1 : x->vertex > y->vertex;
}

static int rt_store_edge_order(const void *a, const void *b)
{
	const struct rt_store_edge *x = a, *y = b;

	if (x->low != y->low)
		return x->low < y->low ? -1 : 1;
	if (x->high != y->high)
		return x->high < y->high ? -1 : 1;
	return x->which < y->which ? -1 : x->which > y->which;
}

/* a triangle's face normal (unit; 0 where it has no area) */
static void rt_store_face(const uint32_t *corners, const uint32_t *positions, uint32_t t, float n[3])
{
	float p0[3], p1[3], p2[3], e1[3], e2[3], length;
	int k;

	memcpy(p0, positions + corners[t * 3u] * 3u, sizeof(p0));
	memcpy(p1, positions + corners[t * 3u + 1u] * 3u, sizeof(p1));
	memcpy(p2, positions + corners[t * 3u + 2u] * 3u, sizeof(p2));
	for (k = 0; k < 3; k++)
	{
		e1[k] = p1[k] - p0[k];
		e2[k] = p2[k] - p0[k];
	}
	n[0] = e1[1] * e2[2] - e1[2] * e2[1];
	n[1] = e1[2] * e2[0] - e1[0] * e2[2];
	n[2] = e1[0] * e2[1] - e1[1] * e2[0];
	length = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
	for (k = 0; k < 3; k++)
		n[k] = length > 0.0f && isfinite(length) ? n[k] / length : 0.0f;
}

static void rt_store_unfold(uint32_t packed, float n[3]);

/* the edges' table (3 words a triangle) of count triangles: corners (3 a
triangle, vertex indices), positions (3 floats' bits a vertex), attributes (6
words a vertex, its normal packed in word 2). The edges stitched; -1 out
of memory */
static int64_t rt_store_edges(const uint32_t *corners, const uint32_t *positions, const uint32_t *attributes,
	uint32_t count, uint32_t *edges)
{
	struct rt_store_weld *welds;
	struct rt_store_edge *list;
	uint32_t *weld_of, vertices = 0, t, k, distinct = 0, listed = 0;
	int64_t stitched = 0;

	for (k = 0; k < count * 3u; k++)
	{
		edges[k] = RT_STORE_EDGE_NONE;
		vertices = corners[k] + 1u > vertices ? corners[k] + 1u : vertices;
	}
	welds = malloc(sizeof(*welds) * (vertices ? vertices : 1u));
	weld_of = malloc(sizeof(*weld_of) * (vertices ? vertices : 1u));
	list = malloc(sizeof(*list) * (count ? count * 3u : 1u));
	if (!welds || !weld_of || !list)
	{
		free(welds);
		free(weld_of);
		free(list);
		return -1;
	}
	/* (the vertices welded: sorted by their place on the grid, each run one
	point) */
	for (k = 0; k < vertices; k++)
	{
		float p[3];
		int c;

		memcpy(p, positions + k * 3u, sizeof(p));
		for (c = 0; c < 3; c++)
		{
			double q = isfinite(p[c]) ? floor((double)p[c] / RT_STORE_WELD + 0.5) : 0.0;

			welds[k].at[c] = q > 2.0e9 ? 2000000000 : q < -2.0e9 ? -2000000000 : (int32_t)q;
		}
		welds[k].vertex = k;
	}
	qsort(welds, vertices, sizeof(*welds), rt_store_weld_order);
	for (k = 0; k < vertices; k++)
	{
		if (k && memcmp(welds[k].at, welds[k - 1u].at, sizeof(welds[k].at)))
			distinct++;
		weld_of[welds[k].vertex] = distinct;
	}
	/* (each edge by its two welded ends, the lower first) */
	for (t = 0; t < count; t++)
	{
		for (k = 0; k < 3u; k++)
		{
			uint32_t a = weld_of[corners[t * 3u + k]], b = weld_of[corners[t * 3u + (k + 1u) % 3u]];

			if (a == b)
				continue;
			list[listed].low = a < b ? a : b;
			list[listed].high = a < b ? b : a;
			list[listed].which = t * 3u + k;
			listed++;
		}
	}
	qsort(list, listed, sizeof(*list), rt_store_edge_order);
	for (k = 0; k < listed;)
	{
		uint32_t run = 1;

		while (k + run < listed && list[k + run].low == list[k].low && list[k + run].high == list[k].high)
			run++;
		/* (an edge of two triangles alone, not a crease) */
		if (run == 2)
		{
			uint32_t x = list[k].which, y = list[k + 1u].which, tx = x / 3u, ty = y / 3u, ex = x % 3u, ey = y % 3u;
			uint32_t x0 = corners[tx * 3u + ex], x1 = corners[tx * 3u + (ex + 1u) % 3u];
			uint32_t y0 = corners[ty * 3u + ey], y1 = corners[ty * 3u + (ey + 1u) % 3u];
			int same = weld_of[x0] == weld_of[y0];
			float fx[3], fy[3], nx[2][3], ny[2][3], turn[2];
			int smooth = tx != ty, c;

			rt_store_unfold(attributes[x0 * 6u + 2u], nx[0]);
			rt_store_unfold(attributes[x1 * 6u + 2u], nx[1]);
			rt_store_unfold(attributes[(same ? y0 : y1) * 6u + 2u], ny[0]);
			rt_store_unfold(attributes[(same ? y1 : y0) * 6u + 2u], ny[1]);
			/* (each face's normal on its vertex normals' side, as the bake
			takes it: a triangle wound the other way is the same surface) */
			rt_store_face(corners, positions, tx, fx);
			rt_store_face(corners, positions, ty, fy);
			turn[0] = fx[0] * nx[0][0] + fx[1] * nx[0][1] + fx[2] * nx[0][2] < 0.0f ? -1.0f : 1.0f;
			turn[1] = fy[0] * ny[0][0] + fy[1] * ny[0][1] + fy[2] * ny[0][2] < 0.0f ? -1.0f : 1.0f;
			for (c = 0; c < 3; c++)
			{
				fx[c] *= turn[0];
				fy[c] *= turn[1];
			}
			smooth = smooth && fx[0] * fy[0] + fx[1] * fy[1] + fx[2] * fy[2] >= RT_STORE_STITCH_FACE_COS;
			smooth = smooth && nx[0][0] * ny[0][0] + nx[0][1] * ny[0][1] + nx[0][2] * ny[0][2] >=
				RT_STORE_STITCH_NORMAL_COS;
			smooth = smooth && nx[1][0] * ny[1][0] + nx[1][1] * ny[1][1] + nx[1][2] * ny[1][2] >=
				RT_STORE_STITCH_NORMAL_COS;
			if (smooth && ty < (1u << 29) && tx < (1u << 29))
			{
				edges[x] = ty << 3 | (uint32_t)same << 2 | ey;
				edges[y] = tx << 3 | (uint32_t)same << 2 | ex;
				stitched++;
			}
		}
		k += run;
	}
	free(welds);
	free(weld_of);
	free(list);
	return stitched;
}

static uint64_t rt_store_making;

/* the lattice made for at most most texels (xgpu_vulkan_rt_store_lattice:
lt2's bake, whose texels are its own buffer's) */
static uint32_t rt_store_make(uint32_t most, uint64_t *made)
{
	uint32_t id, count, t, *words, *edges, header[4];
	float *longest, *texel;
	double low = 1.0e-4, high = 1.0e5;
	uint64_t total = 0, first = 0;
	int64_t stitched = -1;
	int step, by_lightmap = 0;

	*made = rt_store_making;
	if (!rt.ready)
		return 0;
	/* (none wanted: one made let go of, its header none) */
	if (!most)
	{
		if (rt.store_mesh)
			rt_store_forget();
		return 0;
	}
	if (most > RT_STORE_MOST_TEXELS)
		most = RT_STORE_MOST_TEXELS;
	id = rt_store_structure();
	if (!id)
	{
		if (rt.store_mesh)
			rt_store_forget();
		return 0;
	}
	/* (made by one spacing while the lightmap's sizes were not known: made
	again by them once they are, the page of the first lit material's the
	sign) */
	if (id == rt.store_mesh && most == rt.store_most && !rt.store_by_lightmap && rt_store_sizes_known(id))
		rt_store_forget();
	if (id == rt.store_mesh && most == rt.store_most)
	{
		rt_store_header_write(1u, &id, 1u);
		return rt.store_texels;
	}
	if (rt.store_mesh)
		rt_store_forget();
	count = rt.meshes[id]->count;
	longest = malloc(sizeof(float) * count);
	texel = malloc(sizeof(float) * count);
	words = malloc(sizeof(uint32_t) * count);
	if (!longest || !texel || !words || !rt_store_sides(id, longest, texel, &by_lightmap))
	{
		free(longest);
		free(texel);
		free(words);
		return 0;
	}
	/* (lambda: the least whose texels fit, by bisection on its log; the
	texels fall as it grows) */
	for (step = 0; step < 64; step++)
	{
		double lambda = sqrt(low * high);

		total = 0;
		for (t = 0; t < count; t++)
		{
			uint32_t r = rt_store_r(longest[t], texel[t], lambda, by_lightmap);

			total += r ? rt_store_points(r) : 0u;
		}
		if (total > most)
			low = lambda;
		else
			high = lambda;
	}
	for (t = 0; t < count; t++)
	{
		uint32_t r = rt_store_r(longest[t], texel[t], high, by_lightmap);

		words[t] = (uint32_t)first << 10 | r;
		first += r ? rt_store_points(r) : 0u;
	}
	free(longest);
	free(texel);
	/* (the edges' table after the triangles' own, in one room) */
	edges = malloc(sizeof(uint32_t) * 3u * count);
	if (edges)
	{
		const uint32_t *record = rt.hit_words + RT_HIT_MESH + id * 4u;

		stitched = rt_store_edges(rt.hit_words + record[0],
			rt.hit_words + record[2] + (count + 1u) / 2u, rt.hit_words + record[1], count, edges);
	}
	header[0] = first && first <= most && edges && stitched >= 0 ? rt_hit_room(count * 4u) : 0u;
	if (!header[0])
	{
		free(words);
		free(edges);
		return 0;
	}
	rt_hit_write(header[0], words, count);
	rt_hit_write(header[0] + count, edges, count * 3u);
	free(words);
	free(edges);
	header[1] = id;
	header[2] = count;
	header[3] = (uint32_t)first;
	rt_store_header_write(0u, header, 4u);
	rt.store_mesh = id;
	rt.store_texels = (uint32_t)first;
	rt.store_most = most;
	rt.store_by_lightmap = by_lightmap;
	rt.hit_version++;
	*made = ++rt_store_making;
	host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: lattice of mesh %u, %u triangles, %u texels, %.4f %s, %lld edges "
		"stitched", id, count, rt.store_texels, high, by_lightmap ? "of each triangle's lightmap texel's side" :
		"world units a texel (the lightmap's sizes not known)", (long long)stitched);
	return rt.store_texels;
}


/* ---------- lt2's bake (xgpu_vulkan_lt2_bake.c): the store's lattice
alone, what it is of, and the structure's self-illuminated emitters. The
lattice is the store's (the table of each triangle's first texel and
subdivisions in the hit table, its header at RT_STORE_HEADER), its texels
lt2's own buffer (lt/lt2_bake.glsl). Declared in xgpu_vulkan_lt2_bake.c,
whose alone they are */
uint32_t xgpu_vulkan_rt_store_lattice(uint32_t most, uint64_t *made);
uint32_t xgpu_vulkan_rt_store_metadata_only(uint64_t *made);
int xgpu_vulkan_rt_store_info(uint32_t *mesh, uint32_t *triangles, uint64_t hash[2]);
int xgpu_vulkan_rt_store_emitters(float (*out)[16], int most);
uint32_t xgpu_vulkan_rt_store_texels_in(const float (*boxes)[2][3], int count, uint32_t *list, uint32_t most);
void xgpu_vulkan_rt_store_lightmaps(uint32_t *pages, uint32_t *loaded);

uint32_t xgpu_vulkan_rt_store_lattice(uint32_t most, uint64_t *made)
{
	return rt_store_make(most, made);
}

/* Lightweight metadata-only structure bind for pure wavefront PT (which never reads
 * the 2M-texel bake lattice or per-triangle edge stitch table): publishes the active
 * BSP mesh id in RT_STORE_HEADER and bumps *made in O(1) without a ~500 ms BSP-switch stall. */
uint32_t xgpu_vulkan_rt_store_metadata_only(uint64_t *made)
{
	uint32_t id, count, header[4];

	*made = rt_store_making;
	if (!rt.ready)
		return 0;
	id = rt_store_structure();
	if (!id)
	{
		if (rt.store_mesh)
			rt_store_forget();
		return 0;
	}
	if (id == rt.store_mesh && rt.store_texels)
	{
		rt_store_header_write(1u, &id, 1u);
		return rt.store_texels;
	}
	if (rt.store_mesh)
		rt_store_forget();
	count = rt.meshes[id]->count;
	header[0] = 0u;
	header[1] = id;
	header[2] = count;
	header[3] = 1u;
	rt_store_header_write(0u, header, 4u);
	rt.store_mesh = id;
	rt.store_texels = 1u;
	rt.store_most = 1u;
	rt.store_by_lightmap = 1;
	rt.hit_version++;
	*made = ++rt_store_making;
	return rt.store_texels;
}

int xgpu_vulkan_rt_has_structure(void)
{
	return rt.ready && rt_store_structure() != 0;
}

uint32_t xgpu_vulkan_rt_structure_mesh(void)
{
	if (!rt.ready)
		return 0u;
	return rt.store_mesh ? rt.store_mesh : rt_store_structure();
}

uint32_t xgpu_vulkan_rt_built_instance_count(void)
{
	return rt.ready && rt.current >= 0 && rt.current < RT_SCENES ? rt.scenes[rt.current].count : 0u;
}

uint32_t xgpu_vulkan_rt_rock_planes_word(void)
{
	if (!rt.ready || rt.current < 0 || rt.current >= RT_SCENES)
		return 0u;
	return RT_HIT_ROCK_PLANES + (uint32_t)rt.current * RT_ROCK_PLANE_COPY;
}

/* the bake audit's (xgpu_vulkan_lt2_bake.c's lt2_bake_audit_dump,
HALO_LT2_AUDIT): the store's mesh as lt2's bake sees it, and the bake's
lamps, written to path-<triangles>.bin: "LT2DUMP1", the triangles' count, then each
triangle's corners (9 floats), packed vertex normals (3 words), lattice
word, lightmap texel side and longest side; then the lamps' word count and
words */
int xgpu_vulkan_rt_store_dump(const char *path, const uint32_t *lamps, uint32_t lamp_count_words);
int xgpu_vulkan_rt_store_dump(const char *path, const uint32_t *lamps, uint32_t lamp_count_words)
{
	const uint32_t *record, *header;
	uint32_t id = rt.store_mesh, count, t, corners, attributes, positions, table;
	float *longest, *texel;
	int by_lightmap = 0;
	FILE *file;
	char named[512];

	if (!rt.ready || !id || !rt.hit_words)
		return 0;
	record = rt.hit_words + RT_HIT_MESH + id * 4u;
	header = rt.hit_words + RT_STORE_HEADER;
	count = rt.meshes[id]->count;
	corners = record[0];
	attributes = record[1];
	positions = record[2] + (count + 1u) / 2u;
	table = header[0];
	longest = malloc(sizeof(float) * count);
	texel = malloc(sizeof(float) * count);
	snprintf(named, sizeof(named), "%s-%u.bin", path, rt.meshes[id]->count);
	file = fopen(named, "wb");
	if (!longest || !texel || !file || !rt_store_sides(id, longest, texel, &by_lightmap))
	{
		free(longest);
		free(texel);
		if (file)
			fclose(file);
		return 0;
	}
	fwrite("LT2DUMP1", 1, 8, file);
	fwrite(&count, 4, 1, file);
	for (t = 0; t < count; t++)
	{
		uint32_t c;

		for (c = 0; c < 3; c++)
			fwrite(rt.hit_words + positions + 3u * rt.hit_words[corners + t * 3u + c], 4, 3, file);
		for (c = 0; c < 3; c++)
			fwrite(rt.hit_words + attributes + 6u * rt.hit_words[corners + t * 3u + c] + 2u, 4, 1, file);
		fwrite(rt.hit_words + table + t, 4, 1, file);
		fwrite(&texel[t], 4, 1, file);
		fwrite(&longest[t], 4, 1, file);
	}
	fwrite(&lamp_count_words, 4, 1, file);
	fwrite(lamps, 4, lamp_count_words, file);
	fclose(file);
	free(longest);
	free(texel);
	host_logf(HOST_LOG_WARN, "vulkan: lt2 bake: audit: the store's %u triangles and %u lamp words written to %s", count,
		lamp_count_words, named);
	return 1;
}

/* the lightmap pages the engine named (their sizes sent: a slot a page)
into pages, and of them those whose texels the hit set holds (its slot's
view a texture's, not the stand-in) into loaded: the pages lt2's anchor
reads (lt/lt2_still.glsl's lt2_still_lightmap_page) */
void xgpu_vulkan_rt_store_lightmaps(uint32_t *pages, uint32_t *loaded)
{
	uint32_t slot;

	*pages = *loaded = 0;
	if (!rt.ready)
		return;
	for (slot = 1; slot < SCENE_TEXTURE_SLOTS; slot++)
	{
		if (!rt.lightmap_sizes[slot])
			continue;
		(*pages)++;
		if (rt.texture_views[slot] && !rt_is_stand_in_view(rt.texture_views[slot]))
			(*loaded)++;
	}
}

/* (FNV-1a, 64 bits, over words: two of them from two bases, the key's) */
static void rt_store_hash_words(uint64_t hash[2], const uint32_t *words, uint32_t count)
{
	uint32_t k;
	int b;

	for (k = 0; k < count; k++)
	{
		for (b = 0; b < 4; b++)
		{
			uint32_t byte = (words[k] >> (b * 8)) & 0xFFu;

			hash[0] = (hash[0] ^ byte) * 0x100000001b3ull;
			hash[1] = (hash[1] ^ byte) * 0x100000001b3ull;
		}
	}
}

/* what the lattice is of: its mesh, its triangles, and a hash of
everything of the structure the bake's light depends on and the hit table
holds: its corners, positions, vertex attributes, triangles' materials,
the lattice's table, and each of its materials' records and evaluations
(but their texture slots, which are the load's order, not the map's).
FALSE: no lattice */
int xgpu_vulkan_rt_store_info(uint32_t *mesh, uint32_t *triangles, uint64_t hash[2])
{
	const uint32_t *record;
	uint32_t count, corners, attributes, materials, positions, vertices = 0, t, last = 0xFFFFFFFFu;

	hash[0] = 0xcbf29ce484222325ull;
	hash[1] = 0x84222325cbf29ce4ull;
	if (!rt.hit_words || !rt.store_mesh || !rt.meshes[rt.store_mesh])
		return 0;
	record = rt.hit_words + RT_HIT_MESH + rt.store_mesh * 4u;
	count = rt.meshes[rt.store_mesh]->count;
	corners = record[0];
	attributes = record[1];
	materials = record[2];
	positions = materials + (count + 1u) / 2u;
	for (t = 0; t < count * 3u; t++)
		if (rt.hit_words[corners + t] + 1u > vertices)
			vertices = rt.hit_words[corners + t] + 1u;
	*mesh = rt.store_mesh;
	*triangles = count;
	rt_store_hash_words(hash, &count, 1u);
	rt_store_hash_words(hash, record + 3, 1u);
	rt_store_hash_words(hash, rt.hit_words + corners, count * 3u);
	rt_store_hash_words(hash, rt.hit_words + materials, (count + 1u) / 2u);
	rt_store_hash_words(hash, rt.hit_words + positions, vertices * 3u);
	/* (each vertex's attributes, its flags' bitangent bit alone: the
	incident radiosity in the rest is the lightmap's shading, not the bake's
	light, xgpu_stream.h's XGPU_WORLD_RT_VERTEX_INCIDENT_*) */
	for (t = 0; t < vertices; t++)
	{
		uint32_t words[6];

		memcpy(words, rt.hit_words + attributes + t * 6u, sizeof(words));
		words[5] &= XGPU_WORLD_RT_VERTEX_BITANGENT_NEGATIVE;
		rt_store_hash_words(hash, words, 6u);
	}
	{
		uint32_t table_at = rt.hit_words[RT_STORE_HEADER];

		if (table_at)
			rt_store_hash_words(hash, rt.hit_words + table_at, count);
		else
			rt_store_hash_words(hash, &table_at, 1u);
	}
	rt_store_hash_words(hash, rt.hit_words + RT_STORE_HEADER + 2u, 2u);
	for (t = 0; t < count; t++)
	{
		uint32_t material = (rt.hit_words[materials + t / 2u] >> ((t & 1u) * 16u)) & 0xFFFFu;
		const uint32_t *words;

		if (material == last || material >= XGPU_WORLD_RT_MATERIALS)
			continue;
		last = material;
		rt_store_hash_words(hash, &material, 1u);
		/* (the material's record: its flags, cutoff, scales and
		transmission; its slots left out) */
		words = rt.hit_words + RT_HIT_MATERIAL + material * 16u;
		rt_store_hash_words(hash, words + 2, 2u);
		rt_store_hash_words(hash, words + 5, 2u);
		rt_store_hash_words(hash, words + 15, 1u);
		/* (its evaluation: all but its maps' slots, words 2 to 9) */
		words = rt.hit_words + RT_HIT_EVAL + material * 32u;
		rt_store_hash_words(hash, words, 2u);
		rt_store_hash_words(hash, words + 10, 22u);
	}
	return 1;
}

/* an octahedral normal's unit vector (the old light pass's unfold) */
static void rt_store_unfold(uint32_t packed, float n[3])
{
	float e[2], a[2], z, t, length;
	int k;

	e[0] = (float)(int16_t)(packed & 0xFFFFu) / 32767.0f;
	e[1] = (float)(int16_t)(packed >> 16) / 32767.0f;
	for (k = 0; k < 2; k++)
	{
		e[k] = e[k] < -1.0f ? -1.0f : e[k];
		a[k] = fabsf(e[k]);
	}
	z = 1.0f - a[0] - a[1];
	t = z < 0.0f ? -z : 0.0f;
	n[0] = e[0] + (e[0] >= 0.0f ? -t : t);
	n[1] = e[1] + (e[1] >= 0.0f ? -t : t);
	n[2] = z;
	length = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
	for (k = 0; k < 3; k++)
		n[k] = length > 0.0f ? n[k] / length : 0.0f;
}

/* the lattice's structure's triangles whose shader glows by its own
evaluation (an environment shader with a self-illumination map and
radiosity power: lt_emitters.c leaves those to the evaluation, the light
tree's), each as lt/lt2_bake.glsl's lamp record: its first corner and
kind, its two edges (wound so that their cross is its lit side, its
vertex normals' side) and area, its radiance (the evaluation's intensity,
the shader's emitted radiance in the one unit: its pattern's mean),
16 floats. The count of them all: past most, only the first most are
written (the caller says so) */
static int rt_store_self_lit(float (*out)[16], int most, int glows);

int xgpu_vulkan_rt_store_emitters(float (*out)[16], int most)
{
	return rt_store_self_lit(out, most, 0);
}

/* the same triangles and those of the self-illuminated shaders with no
radiosity power (the glows: lt2's Remaster light, lt/lt2_glow_measure.comp),
each its record as above but its word 3 its triangle and word 11 its
material (their bits), its radiance the intensity (0 a glow's) and word 15
its radiosity power (0 a glow's). The count of them all, as above */
int xgpu_vulkan_rt_store_glows(float (*out)[16], int most)
{
	return rt_store_self_lit(out, most, 1);
}

/* whether a model material's evaluated maps are found (lt/lt2_bake_object_glow.comp's jobs, as
xgpu_vulkan_rt_store_glow_maps_found for the glows' draws): each slot its evaluation names given and its image
looked for, else the measure reads none of it */
int xgpu_vulkan_rt_store_material_maps_found(uint32_t material)
{
	uint32_t map, limit = XGPU_WORLD_RT_EVAL_MAPS, slot;

	if (!rt.ready || material >= XGPU_WORLD_RT_MATERIALS)
		return 0;
	if (rt.hit_words)
	{
		uint32_t cls = rt.hit_words[RT_HIT_EVAL + material * 32u + 1u] & XGPU_WORLD_RT_EVAL_CLASS_MASK;

		if (cls == XGPU_WORLD_RT_EVAL_CLASS_MODEL)
			limit = 3u;
		else if (cls == XGPU_WORLD_RT_EVAL_CLASS_ENVIRONMENT)
			limit = 6u;
	}
	for (map = 0; map < limit; map++)
	{
		slot = rt.eval_slots[material][map];
		if (slot && slot < RT_TEXTURE_SLOTS &&
			(rt.textures[slot].source == XGPU_STREAM_SOURCE_NONE || !rt.texture_views[slot]))
			return 0;
	}
	return 1;
}

/* whether the glows' maps are found (lane C's measures: lt/lt2_bake_glow_draw.comp's jobs): count records from
the hit table's word at, each of its map_count slots given and its image looked for (rt_textures_find's view, the
stand-in where it has none). A slot not yet looked for (RT_TEXTURES_FOUND a frame) holds no view, and a measure
then reads no texel of it: a50's field generators' shields measured clamped white for their mask and offset maps
not yet found, where the draw is purple. A measure waits for them, as for the lightmap's pages */
int xgpu_vulkan_rt_store_glow_maps_found(uint32_t at, uint32_t count)
{
	uint32_t index, k;

	if (!rt.ready || !rt.hit_words)
		return 0;
	for (index = 0; index < count; index++)
	{
		struct xgpu_world_rt_glow glow;

		memcpy(&glow, rt.hit_words + at + index * XGPU_WORLD_RT_GLOW_WORDS, sizeof(glow));
		for (k = 0; k < glow.map_count && k < 4u; k++)
			if (glow.slots[k] && glow.slots[k] < RT_TEXTURE_SLOTS &&
				(rt.textures[glow.slots[k]].source == XGPU_STREAM_SOURCE_NONE || !rt.texture_views[glow.slots[k]]))
				return 0;
	}
	return 1;
}

/* the structure's glows (GLOW instances whose pad has XGPU_WORLD_AO_
INSTANCE_STILL_GLOW: world_rt.c's structure glows, the additive surfaces the
traced mesh leaves out, at the identity), each triangle as the glows'
records above (its first corner, edges wound so that their cross is its
vertex normals' side, area; word 3 its triangle, word 11 its material, its
radiance 0 and word 15 -1: no material evaluation, its glow's draw) and its
job (lt/lt2_bake_glow_draw.comp's four words): its mesh, its triangle, its
glows' first word in the hit table this frame and their count. The count of
them all: past most, only the first most are written */
int xgpu_vulkan_rt_store_still_glows(float (*out)[16], uint32_t (*jobs)[4], int most)
{
	uint32_t index;
	int found = 0;

	if (!rt.ready || !rt.hit_words)
		return 0;
	for (index = 0; index < rt.given_count; index++)
	{
		const struct xgpu_world_ao_instance *given = &rt.given[index];
		const uint32_t *record;
		uint32_t count, corners, attributes, materials, positions, t;

		if (given->kind != XGPU_WORLD_AO_INSTANCE_GLOW || !(given->pad & XGPU_WORLD_AO_INSTANCE_STILL_GLOW) ||
			given->mesh >= XGPU_STREAM_WORLD_AO_MESHES || !rt.meshes[given->mesh] || !rt.meshes[given->mesh]->indexed ||
			!rt.glow_count[index])
			continue;
		record = rt.hit_words + RT_HIT_MESH + given->mesh * 4u;
		count = rt.meshes[given->mesh]->count;
		corners = record[0];
		attributes = record[1];
		materials = record[2];
		if (!attributes)
			continue;
		positions = materials + (count + 1u) / 2u;
		for (t = 0; t < count; t++)
		{
			uint32_t material = (rt.hit_words[materials + t / 2u] >> ((t & 1u) * 16u)) & 0xFFFFu, c;
			float p[3][3], e1[3], e2[3], cross[3], normal[3] = { 0.0f, 0.0f, 0.0f }, area;
			int k;

			for (c = 0; c < 3; c++)
			{
				uint32_t v = rt.hit_words[corners + t * 3u + c];
				float n[3];

				memcpy(p[c], rt.hit_words + positions + v * 3u, sizeof(p[c]));
				rt_store_unfold(rt.hit_words[attributes + v * 6u + 2u], n);
				for (k = 0; k < 3; k++)
					normal[k] += n[k];
			}
			for (k = 0; k < 3; k++)
			{
				e1[k] = p[1][k] - p[0][k];
				e2[k] = p[2][k] - p[0][k];
			}
			cross[0] = e1[1] * e2[2] - e1[2] * e2[1];
			cross[1] = e1[2] * e2[0] - e1[0] * e2[2];
			cross[2] = e1[0] * e2[1] - e1[1] * e2[0];
			area = 0.5f * sqrtf(cross[0] * cross[0] + cross[1] * cross[1] + cross[2] * cross[2]);
			if (!(area > 0.0f) || !isfinite(area))
				continue;
			if (cross[0] * normal[0] + cross[1] * normal[1] + cross[2] * normal[2] < 0.0f)
			{
				float swap[3];

				memcpy(swap, e1, sizeof(swap));
				memcpy(e1, e2, sizeof(e1));
				memcpy(e2, swap, sizeof(e2));
			}
			if (found < most)
			{
				memset(out[found], 0, sizeof(out[found]));
				memcpy(out[found], p[0], sizeof(p[0]));
				memcpy(out[found] + 3, &t, sizeof(t));
				memcpy(out[found] + 4, e1, sizeof(e1));
				out[found][7] = area;
				memcpy(out[found] + 8, e2, sizeof(e2));
				memcpy(out[found] + 11, &material, sizeof(material));
				out[found][15] = -1.0f;
				jobs[found][0] = given->mesh;
				jobs[found][1] = t;
				jobs[found][2] = RT_HIT_GLOWS + rt.glow_copy * RT_GLOW_COPY +
					(uint32_t)rt.glow_first[index] * XGPU_WORLD_RT_GLOW_WORDS;
				jobs[found][3] = rt.glow_count[index];
			}
			found++;
		}
	}
	return found;
}

static int rt_store_self_lit(float (*out)[16], int most, int glows)
{
	const uint32_t *record;
	uint32_t count, corners, attributes, materials, positions, t;
	int found = 0;

	if (!rt.hit_words || !rt.store_mesh || !rt.meshes[rt.store_mesh])
		return 0;
	record = rt.hit_words + RT_HIT_MESH + rt.store_mesh * 4u;
	count = rt.meshes[rt.store_mesh]->count;
	corners = record[0];
	attributes = record[1];
	materials = record[2];
	positions = materials + (count + 1u) / 2u;
	for (t = 0; t < count; t++)
	{
		uint32_t material = (rt.hit_words[materials + t / 2u] >> ((t & 1u) * 16u)) & 0xFFFFu;
		const uint32_t *eval;
		float p[3][3], radiance[3], power, e1[3], e2[3], cross[3], normal[3] = { 0.0f, 0.0f, 0.0f }, area;
		uint32_t c;
		int k;

		if (material >= XGPU_WORLD_RT_MATERIALS)
			continue;
		eval = rt.hit_words + RT_HIT_EVAL + material * 32u;
		memcpy(&power, eval + 31, sizeof(power));
		memcpy(radiance, eval + 28, sizeof(radiance));
		if ((eval[1] & XGPU_WORLD_RT_EVAL_CLASS_MASK) != XGPU_WORLD_RT_EVAL_CLASS_ENVIRONMENT ||
			!(eval[1] & XGPU_WORLD_RT_EVAL_BIT_SELF_ILLUMINATION) || !isfinite(radiance[0] + radiance[1] + radiance[2]))
			continue;
		if (!(power > 0.0f) || !(radiance[0] + radiance[1] + radiance[2] > 0.0f))
		{
			if (!glows)
				continue;
			power = 0.0f;
			radiance[0] = radiance[1] = radiance[2] = 0.0f;
		}
		for (c = 0; c < 3; c++)
		{
			uint32_t v = rt.hit_words[corners + t * 3u + c];
			float n[3];

			memcpy(p[c], rt.hit_words + positions + v * 3u, sizeof(p[c]));
			rt_store_unfold(rt.hit_words[attributes + v * 6u + 2u], n);
			for (k = 0; k < 3; k++)
				normal[k] += n[k];
		}
		for (k = 0; k < 3; k++)
		{
			e1[k] = p[1][k] - p[0][k];
			e2[k] = p[2][k] - p[0][k];
		}
		cross[0] = e1[1] * e2[2] - e1[2] * e2[1];
		cross[1] = e1[2] * e2[0] - e1[0] * e2[2];
		cross[2] = e1[0] * e2[1] - e1[1] * e2[0];
		area = 0.5f * sqrtf(cross[0] * cross[0] + cross[1] * cross[1] + cross[2] * cross[2]);
		if (!(area > 0.0f) || !isfinite(area))
			continue;
		/* (lit toward its vertex normals: the edges swapped where their
		cross faces away) */
		if (cross[0] * normal[0] + cross[1] * normal[1] + cross[2] * normal[2] < 0.0f)
		{
			float swap[3];

			memcpy(swap, e1, sizeof(swap));
			memcpy(e1, e2, sizeof(e1));
			memcpy(e2, swap, sizeof(e2));
		}
		/* (past the list's room: counted, not written) */
		if (found < most)
		{
			memset(out[found], 0, sizeof(out[found]));
			memcpy(out[found], p[0], sizeof(p[0]));
			memcpy(out[found] + 4, e1, sizeof(e1));
			out[found][7] = area;
			memcpy(out[found] + 8, e2, sizeof(e2));
			memcpy(out[found] + 12, radiance, sizeof(radiance));
			memcpy(out[found] + 3, &t, sizeof(t));
			if (glows)
			{
				memcpy(out[found] + 11, &material, sizeof(material));
				out[found][15] = power;
			}
		}
		found++;
	}
	return found;
}

/* Return extra kind_word bits (LT2_BAKE_LAMP_ANIMATED | optional SWAPPED | ((t + 1) << 8))
for a BSP emitter triangle whose shader_environment self-illumination genuinely animates
over time; returns 0 for static emitters so they quad-merge and pay zero per-sample cost. */
uint32_t xgpu_vulkan_rt_animated_emitter_kind(uint32_t t, const float e1[3], const float e2[3])
{
	const uint32_t *record, *eval;
	uint32_t count, corners, materials, positions, material;
	float p[3][3], orig_e1[3], orig_e2[3], d_same, d_swap;
	int c, k, swapped;

	if (!rt.hit_words || !rt.store_mesh || !rt.meshes[rt.store_mesh])
		return 0u;
	record = rt.hit_words + RT_HIT_MESH + rt.store_mesh * 4u;
	count = rt.meshes[rt.store_mesh]->count;
	if (t >= count || (t + 1u) >= 0x00FFFFFFu || !record[1])
		return 0u;
	corners = record[0];
	materials = record[2];
	positions = materials + (count + 1u) / 2u;
	material = (rt.hit_words[materials + (t >> 1)] >> ((t & 1u) << 4)) & 0xFFFFu;
	if (material >= XGPU_WORLD_RT_MATERIALS)
		return 0u;
	eval = rt.hit_words + RT_HIT_EVAL + material * 32u;
	if ((eval[1] & XGPU_WORLD_RT_EVAL_CLASS_MASK) != XGPU_WORLD_RT_EVAL_CLASS_ENVIRONMENT ||
		!(eval[1] & XGPU_WORLD_RT_EVAL_BIT_SELF_ILLUMINATION) ||
		!(eval[1] & XGPU_WORLD_RT_EVAL_BIT_SELF_ILLUMINATION_ANIMATED))
		return 0u;
	for (c = 0; c < 3; c++)
	{
		uint32_t v = rt.hit_words[corners + t * 3u + (uint32_t)c];

		memcpy(p[c], rt.hit_words + positions + v * 3u, sizeof(p[c]));
	}
	for (k = 0; k < 3; k++)
	{
		orig_e1[k] = p[1][k] - p[0][k];
		orig_e2[k] = p[2][k] - p[0][k];
	}
	d_same = e1[0] * orig_e1[0] + e1[1] * orig_e1[1] + e1[2] * orig_e1[2] +
		e2[0] * orig_e2[0] + e2[1] * orig_e2[1] + e2[2] * orig_e2[2];
	d_swap = e1[0] * orig_e2[0] + e1[1] * orig_e2[1] + e1[2] * orig_e2[2] +
		e2[0] * orig_e1[0] + e2[1] * orig_e1[1] + e2[2] * orig_e1[2];
	swapped = d_swap > d_same;
	return 8u /* LT2_BAKE_LAMP_ANIMATED */ | (swapped ? 16u /* LT2_BAKE_LAMP_SWAPPED */ : 0u) | ((t + 1u) << 8);
}

/* Match a radiosity lt_emitter triangle (corners[9]) against the active BSP's animated
shader_environment triangles. When matched, writes the BSP triangle's canonical (p0, e1, e2)
oriented to match the emitter's emission normal and returns its animated kind_word bits. */
struct rt_anim_tri_cache
{
	uint32_t t;
	float mid[3];
	float p0[3], e1[3], e2[3];
};

uint32_t xgpu_vulkan_rt_match_animated_emitter(const float corners_in[9], float out_c0[3], float out_e1[3],
	float out_e2[3])
{
	static struct rt_anim_tri_cache *cache;
	static uint32_t cache_cap, cache_count, cache_mesh, cache_tris;
	const uint32_t *record;
	uint32_t count, i;
	float mid[3], in_e1[3], in_e2[3], in_n[3];
	int k;

	if (!rt.hit_words || !rt.store_mesh || !rt.meshes[rt.store_mesh])
		return 0u;
	record = rt.hit_words + RT_HIT_MESH + rt.store_mesh * 4u;
	count = rt.meshes[rt.store_mesh]->count;
	if (!record[1])
		return 0u;
	if (cache_mesh != rt.store_mesh || cache_tris != count)
	{
		uint32_t corners = record[0], materials = record[2], positions = materials + (count + 1u) / 2u, t;

		cache_count = 0;
		cache_mesh = rt.store_mesh;
		cache_tris = count;
		for (t = 0; t < count; t++)
		{
			uint32_t material = (rt.hit_words[materials + (t >> 1)] >> ((t & 1u) << 4)) & 0xFFFFu;
			const uint32_t *eval;
			float p[3][3];
			int c;

			if (material >= XGPU_WORLD_RT_MATERIALS || (t + 1u) >= 0x00FFFFFFu)
				continue;
			eval = rt.hit_words + RT_HIT_EVAL + material * 32u;
			if ((eval[1] & XGPU_WORLD_RT_EVAL_CLASS_MASK) != XGPU_WORLD_RT_EVAL_CLASS_ENVIRONMENT ||
				!(eval[1] & XGPU_WORLD_RT_EVAL_BIT_SELF_ILLUMINATION) ||
				!(eval[1] & XGPU_WORLD_RT_EVAL_BIT_SELF_ILLUMINATION_ANIMATED))
				continue;
			if (cache_count >= cache_cap)
			{
				uint32_t next_cap = cache_cap ? cache_cap * 2u : 256u;
				struct rt_anim_tri_cache *grown = realloc(cache, sizeof(*cache) * next_cap);

				if (!grown)
					break;
				cache = grown;
				cache_cap = next_cap;
			}
			for (c = 0; c < 3; c++)
			{
				uint32_t v = rt.hit_words[corners + t * 3u + (uint32_t)c];

				memcpy(p[c], rt.hit_words + positions + v * 3u, sizeof(p[c]));
			}
			cache[cache_count].t = t;
			for (k = 0; k < 3; k++)
			{
				cache[cache_count].p0[k] = p[0][k];
				cache[cache_count].e1[k] = p[1][k] - p[0][k];
				cache[cache_count].e2[k] = p[2][k] - p[0][k];
				cache[cache_count].mid[k] = (p[0][k] + p[1][k] + p[2][k]) * (1.0f / 3.0f);
			}
			cache_count++;
		}
	}
	if (!cache_count)
		return 0u;
	for (k = 0; k < 3; k++)
	{
		mid[k] = (corners_in[k] + corners_in[3 + k] + corners_in[6 + k]) * (1.0f / 3.0f);
		in_e1[k] = corners_in[3 + k] - corners_in[k];
		in_e2[k] = corners_in[6 + k] - corners_in[k];
	}
	in_n[0] = in_e1[1] * in_e2[2] - in_e1[2] * in_e2[1];
	in_n[1] = in_e1[2] * in_e2[0] - in_e1[0] * in_e2[2];
	in_n[2] = in_e1[0] * in_e2[1] - in_e1[1] * in_e2[0];
	for (i = 0; i < cache_count; i++)
	{
		float dx = cache[i].mid[0] - mid[0];
		float dy = cache[i].mid[1] - mid[1];
		float dz = cache[i].mid[2] - mid[2];

		if (dx * dx + dy * dy + dz * dz < 1.0e-3f)
		{
			float cn[3];
			int swapped;

			cn[0] = cache[i].e1[1] * cache[i].e2[2] - cache[i].e1[2] * cache[i].e2[1];
			cn[1] = cache[i].e1[2] * cache[i].e2[0] - cache[i].e1[0] * cache[i].e2[2];
			cn[2] = cache[i].e1[0] * cache[i].e2[1] - cache[i].e1[1] * cache[i].e2[0];
			swapped = (cn[0] * in_n[0] + cn[1] * in_n[1] + cn[2] * in_n[2]) < 0.0f;
			memcpy(out_c0, cache[i].p0, sizeof(cache[i].p0));
			if (swapped)
			{
				memcpy(out_e1, cache[i].e2, sizeof(cache[i].e2));
				memcpy(out_e2, cache[i].e1, sizeof(cache[i].e1));
			}
			else
			{
				memcpy(out_e1, cache[i].e1, sizeof(cache[i].e1));
				memcpy(out_e2, cache[i].e2, sizeof(cache[i].e2));
			}
			return 8u /* LT2_BAKE_LAMP_ANIMATED */ | (swapped ? 16u /* LT2_BAKE_LAMP_SWAPPED */ : 0u) |
				((cache[i].t + 1u) << 8);
		}
	}
	return 0u;
}

/* the lattice's texels on the triangles that meet any of the boxes (low,
high pairs, world units; each triangle's own box against them), into list
(at most most of them, in order); their count, or most + 1 where there
were more (the caller then takes them all) */
uint32_t xgpu_vulkan_rt_store_texels_in(const float (*boxes)[2][3], int count, uint32_t *list, uint32_t most)
{
	const uint32_t *record;
	uint32_t triangles, corners, materials, positions, table, t, found = 0;

	if (!rt.hit_words || !rt.store_mesh || !rt.meshes[rt.store_mesh] || count <= 0)
		return 0;
	record = rt.hit_words + RT_HIT_MESH + rt.store_mesh * 4u;
	triangles = rt.meshes[rt.store_mesh]->count;
	corners = record[0];
	materials = record[2];
	positions = materials + (triangles + 1u) / 2u;
	table = rt.hit_words[RT_STORE_HEADER];
	for (t = 0; t < triangles; t++)
	{
		uint32_t word = rt.hit_words[table + t], r = word & RT_STORE_MOST_R, c, k, points;
		float low[3], high[3];
		int box, axis, meets = 0;

		if (!r)
			continue;
		for (c = 0; c < 3; c++)
		{
			float p[3];

			memcpy(p, rt.hit_words + positions + rt.hit_words[corners + t * 3u + c] * 3u, sizeof(p));
			for (axis = 0; axis < 3; axis++)
			{
				low[axis] = c ? fminf(low[axis], p[axis]) : p[axis];
				high[axis] = c ? fmaxf(high[axis], p[axis]) : p[axis];
			}
		}
		for (box = 0; box < count && !meets; box++)
		{
			meets = 1;
			for (axis = 0; axis < 3; axis++)
				if (high[axis] < boxes[box][0][axis] || low[axis] > boxes[box][1][axis])
					meets = 0;
		}
		if (!meets)
			continue;
		points = (uint32_t)rt_store_points(r);
		for (k = 0; k < points; k++)
		{
			if (found >= most)
				return most + 1u;
			list[found++] = (word >> 10) + k;
		}
	}
	return found;
}

/* the still objects (XGPU_VULKAN_INSTANCE_STILL: rt_instance_of) and the
structure's placements (its instances but the lattice's own) as lt2's bake
sees them: each one's signature (its mesh's triangles and vertices
and its transform: not its mesh's id, the load's order) and its box (its
mesh's bounding sphere placed, grown by twice its radius and 2 world units:
the shadow, sky and bounce about it), sorted by signature, this call's and
the last's. hash: the set's (the disk cache's key); the boxes of the still
objects that came or went since the last call (a demoted one's at its
place before) into boxes, their count (most + 1: more than most). reset:
the set taken as it is, no change said. Declared in xgpu_vulkan_lt2_bake.c */
#define RT_STILL_MOST XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM
struct rt_still
{
	uint64_t signature;
	float box[2][3];
};
static struct rt_still rt_still_sets[2][RT_STILL_MOST];
static uint32_t rt_still_counts[2];
static int rt_still_now, rt_still_said;

int xgpu_vulkan_rt_store_still(uint64_t hash[2], float (*boxes)[2][3], int most, int reset);
static uint32_t rt_instance_flags(uint32_t given);
static const struct rt_held *rt_held_of(uint32_t given);

static int rt_still_order(const void *a, const void *b)
{
	uint64_t x = ((const struct rt_still *)a)->signature, y = ((const struct rt_still *)b)->signature;

	return x < y ? -1 : x > y;
}

static int rt_still_box(const struct rt_still *still, float (*boxes)[2][3], int found, int most)
{
	if (found < most)
		memcpy(boxes[found], still->box, sizeof(still->box));
	return found + 1;
}

int xgpu_vulkan_rt_store_still(uint64_t hash[2], float (*boxes)[2][3], int most, int reset)
{
	struct rt_still *now = rt_still_sets[rt_still_now ^ 1], *before = rt_still_sets[rt_still_now];
	uint32_t index, count = 0, a = 0, b = 0;
	int found = 0;

	hash[0] = 0xcbf29ce484222325ull;
	hash[1] = 0x84222325cbf29ce4ull;
	for (index = 0; index < rt.given_count && count < RT_STILL_MOST; index++)
	{
		const struct xgpu_world_ao_instance *given = &rt.given[index];
		const struct rt_mesh *mesh = given->mesh < XGPU_STREAM_WORLD_AO_MESHES ? rt.meshes[given->mesh] : NULL;
		/* (a placed object's instance where it was held, whether it stands
		there now or not: rt_held) */
		const struct rt_held *held = given->kind == XGPU_WORLD_AO_INSTANCE_OBJECT ? rt_held_of(index) : NULL;
		const float (*transform)[4] = held ? (const float (*)[4])held->transform : (const float (*)[4])given->transform;
		uint64_t signature[2] = { 0xcbf29ce484222325ull, 0x84222325cbf29ce4ull };
		uint32_t shape[2];
		float scale = 0.0f, centre[3], reach;
		int row, axis;

		/* (an object classed still, a placed object's instance held, or a
		placement of the structure: every structure instance but the
		lattice's own, the scenery the scene takes for the structure,
		world_rt.c's lightmapped placements) */
		if (!mesh || (given->kind == XGPU_WORLD_AO_INSTANCE_OBJECT ?
			!held && rt_instance_flags(index) != SCENE_INSTANCE_STILL_BIT :
			given->kind != XGPU_WORLD_AO_INSTANCE_STRUCTURE || given->mesh == rt.store_mesh))
			continue;
		shape[0] = mesh->count;
		shape[1] = mesh->vertex_count | (given->kind == XGPU_WORLD_AO_INSTANCE_STRUCTURE ? 0x80000000u : 0u);
		rt_store_hash_words(signature, shape, 2u);
		rt_store_hash_words(signature, (const uint32_t *)transform, 12u);
		for (row = 0; row < 3; row++)
		{
			float length = sqrtf(transform[0][row] * transform[0][row] +
				transform[1][row] * transform[1][row] + transform[2][row] * transform[2][row]);

			scale = length > scale ? length : scale;
			centre[row] = transform[row][0] * mesh->centre[0] + transform[row][1] * mesh->centre[1] +
				transform[row][2] * mesh->centre[2] + transform[row][3];
		}
		reach = 3.0f * mesh->radius * scale + 2.0f;
		if (!isfinite(reach))
			continue;
		/* (its lowest bit 1 for a placed object's held instance: lt2's bake
		keeps one it has baked whether it stands now or not, lt2_bake_against) */
		now[count].signature = ((signature[0] ^ (signature[1] << 1)) & ~1ull) | (held ? 1ull : 0ull);
		for (axis = 0; axis < 3; axis++)
		{
			now[count].box[0][axis] = centre[axis] - reach;
			now[count].box[1][axis] = centre[axis] + reach;
		}
		count++;
	}
	qsort(now, count, sizeof(*now), rt_still_order);
	for (index = 0; index < count; index++)
		rt_store_hash_words(hash, (const uint32_t *)&now[index].signature, 2u);
	/* (the sorted sets' difference: what came, what went) */
	while (!reset && (a < rt_still_counts[rt_still_now] || b < count))
	{
		if (b == count || (a < rt_still_counts[rt_still_now] && before[a].signature < now[b].signature))
			found = rt_still_box(&before[a++], boxes, found, most);
		else if (a == rt_still_counts[rt_still_now] || now[b].signature < before[a].signature)
			found = rt_still_box(&now[b++], boxes, found, most);
		else
		{
			a++;
			b++;
		}
	}
	if (count != rt_still_counts[rt_still_now] && rt_still_said < 8)
	{
		rt_still_said++;
		host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: %u still objects and placements in the still world", count);
	}
	rt_still_now ^= 1;
	rt_still_counts[rt_still_now] = count;
	return found > most ? most + 1 : found;
}

/* the set the last xgpu_vulkan_rt_store_still call found, sorted by
signature: its signatures and boxes (at most most of them), its count (the
disk cache keeps it beside a bake, to bake again only what differs when it
is read). Declared in xgpu_vulkan_lt2_bake.c */
int xgpu_vulkan_rt_store_still_entries(uint64_t *signatures, float (*boxes)[2][3], int most);

int xgpu_vulkan_rt_store_still_entries(uint64_t *signatures, float (*boxes)[2][3], int most)
{
	const struct rt_still *now = rt_still_sets[rt_still_now];
	int count = (int)rt_still_counts[rt_still_now], index;

	for (index = 0; index < count && index < most; index++)
	{
		signatures[index] = now[index].signature;
		memcpy(boxes[index], now[index].box, sizeof(now[index].box));
	}
	return count < most ? count : most;
}

/* count words of what the emitters' list is made from, after this
frame's others (0: no room) */
static int rt_emitter_sources_put(const void *words, uint32_t count)
{
	if (rt.emitter_sources_count + count > rt.emitter_sources_room)
	{
		uint32_t room = rt.emitter_sources_room ? rt.emitter_sources_room : 4096u;
		uint32_t *now, *made;

		while (rt.emitter_sources_count + count > room)
			room *= 2u;
		now = realloc(rt.emitter_sources_now, room * sizeof(uint32_t));
		if (now)
			rt.emitter_sources_now = now;
		made = realloc(rt.emitter_sources_made, room * sizeof(uint32_t));
		if (made)
			rt.emitter_sources_made = made;
		if (!now || !made)
			return 0;
		rt.emitter_sources_room = room;
	}
	memcpy(rt.emitter_sources_now + rt.emitter_sources_count, words, count * sizeof(uint32_t));
	rt.emitter_sources_count += count;
	return 1;
}

/* an instance's mesh, where the list can read it (NULL: not): the
structure's, an object's additive parts' (a GLOW instance's), a rigid
object's (its node's mesh) whose glow's light is not a light of its own (XGPU_WORLD_AO_INSTANCE_OWN_LIGHT: a light fixture lit
live), and a skinned object's (its pad its key, no such bit: its corners
the skinning's output this frame, its slot's, the old light tree's
tree_entry_corner) */
static const struct rt_mesh *rt_emitters_mesh(const struct xgpu_world_ao_instance *given)
{
	const struct rt_mesh *mesh;

	if (given->mesh >= XGPU_STREAM_WORLD_AO_MESHES)
		return NULL;
	if (given->kind != XGPU_WORLD_AO_INSTANCE_STRUCTURE && given->kind != XGPU_WORLD_AO_INSTANCE_OBJECT &&
		given->kind != XGPU_WORLD_AO_INSTANCE_GLOW)
		return NULL;
	mesh = rt.meshes[given->mesh];
	if (!mesh || !mesh->indexed)
		return NULL;
	/* (an object's additive parts: a rigid mesh, its glows' alone) */
	if (given->kind == XGPU_WORLD_AO_INSTANCE_GLOW)
		return mesh->skinned ? NULL : mesh;
	if (mesh->skinned)
		return given->kind == XGPU_WORLD_AO_INSTANCE_OBJECT && given->pad ? mesh : NULL;
	return given->kind == XGPU_WORLD_AO_INSTANCE_OBJECT && (given->pad & XGPU_WORLD_AO_INSTANCE_OWN_LIGHT) ? NULL : mesh;
}

/* an emitter's words in the list (the old light tree's TREE_EMITTER_WORDS):
its corners (the structure's in the world, a model's in its mesh's space),
mesh, triangle, material, owner (the instance's custom index: 0 the
structure), slot (a model's instance's among the frame's slots,
RT_NOT_BUILT the structure's), whether it is a glow's (a GLOW instance's:
its emission its glow's, the old light tree's tree_glow, and no ray meets
it), and 1 where its material has an object's entries in the list (its
range's evaluation then made every frame: the old light tree's tree_still) */
#define RT_EMITTER_WORDS 16u

/* the list's instances by mesh, then owner (the structure's 0), then
their index (rt.emitter_order: mesh, owner, index) */
static int rt_emitter_order_by(const void *a, const void *b)
{
	const uint32_t *x = a, *y = b;
	int field;

	for (field = 0; field < 3; field++)
	{
		if (x[field] != y[field])
			return x[field] < y[field] ? -1 : 1;
	}
	return 0;
}

static int rt_emitter_slots_order(const void *a, const void *b)
{
	const uint32_t *x = a, *y = b;

	if (x[0] != y[0])
		return x[0] < y[0] ? -1 : 1;
	return x[1] < y[1] ? -1 : x[1] > y[1];
}

/* a given instance's slot among the list's (-1 none) */
static int rt_emitter_slot(const struct xgpu_world_ao_instance *given)
{
	uint32_t low = 0, high = rt.emitter_slot_count, key[2];

	key[0] = given->owner;
	key[1] = given->mesh;
	while (low < high)
	{
		uint32_t middle = (low + high) / 2u;

		if (rt_emitter_slots_order(rt.emitter_slots[middle], key) < 0)
			low = middle + 1u;
		else
			high = middle;
	}
	return low < rt.emitter_slot_count && !rt_emitter_slots_order(rt.emitter_slots[low], key) ? (int)low : -1;
}

/* whether a material glows on a given object instance this frame: a model
material whose object's self-illumination colour is not black (the
instance's colours, xgpu_stream.h's _INSTANCE_COLOURS: its draw's stage 1
c0); its emission is its evaluation's, lt/material.glsl's material_model */
static int rt_emitter_glows(uint32_t given, uint32_t material)
{
	uint32_t pairs = rt.given_count * 2u, first, count, k;

	if (!rt.colours || rt.colour_count < pairs || given >= rt.given_count || material >= XGPU_WORLD_RT_MATERIALS ||
		(rt.hit_words[RT_HIT_EVAL + material * 32u + 1u] & XGPU_WORLD_RT_EVAL_CLASS_MASK) != XGPU_WORLD_RT_EVAL_CLASS_MODEL)
		return 0;
	first = rt.colours[2u * given];
	count = rt.colours[2u * given + 1u];
	for (k = 0; k < count && pairs + 3u * (first + k) + 2u < rt.colour_count; k++)
	{
		const uint32_t *entry = rt.colours + pairs + 3u * (first + k);

		if (entry[0] == material)
			return (entry[1] & 0xFFFFFFu) != 0u;
	}
	return 0;
}

/* whether a triangle's material of a given instance emits: an environment
shader's with its self-illumination map (the structure), every one of an
object's additive parts (a GLOW instance's: its glow says how much), or a
model material that glows on that object (rt_emitter_glows) */
static int rt_emitter_is(uint32_t given, uint32_t material)
{
	uint32_t bits = rt.hit_words[RT_HIT_EVAL + material * 32u + 1u];

	if (rt.given[given].kind == XGPU_WORLD_AO_INSTANCE_GLOW)
		return 1;
	if (rt.given[given].kind == XGPU_WORLD_AO_INSTANCE_STRUCTURE)
		return (bits & XGPU_WORLD_RT_EVAL_CLASS_MASK) == XGPU_WORLD_RT_EVAL_CLASS_ENVIRONMENT &&
			(bits & XGPU_WORLD_RT_EVAL_BIT_SELF_ILLUMINATION);
	return rt_emitter_glows(given, material);
}

int xgpu_vulkan_rt_material_alpha_tested(uint32_t material)
{
	if (!rt.ready || material >= XGPU_WORLD_RT_MATERIALS)
		return 1;
	return (rt.hit_words[RT_HIT_EVAL + material * 32u + 1u] & (1u << 10)) != 0u;
}

uint64_t xgpu_vulkan_rt_material_evals_serial(void)
{
	if (!rt.ready || !rt.hit_words)
		return 0;
	return rt.evals_serial;
}

int xgpu_vulkan_rt_material_eval_pbr(uint32_t material, uint32_t *out_bits, uint32_t *out_cube,
	float *out_perp_a, float *out_para_a)
{
	const uint32_t *eval;
	float perp_a = 0.0f, para_a = 0.0f;

	if (!rt.ready || !rt.hit_words || material >= XGPU_WORLD_RT_MATERIALS)
	{
		if (out_bits)
			*out_bits = 0u;
		if (out_cube)
			*out_cube = 0u;
		if (out_perp_a)
			*out_perp_a = 0.0f;
		if (out_para_a)
			*out_para_a = 0.0f;
		return 0;
	}
	eval = rt.hit_words + RT_HIT_EVAL + material * 32u;
	memcpy(&perp_a, &eval[24u], sizeof(perp_a));
	memcpy(&para_a, &eval[25u], sizeof(para_a));
	if (out_bits)
		*out_bits = eval[1u];
	if (out_cube)
		*out_cube = eval[8u];
	if (out_perp_a)
		*out_perp_a = perp_a;
	if (out_para_a)
		*out_para_a = para_a;
	return 1;
}

/* room for a list of count words that no frame the GPU has still to
finish reads (0 none). A list that outgrows its room takes new room in the
hit table, which never gives words back: room twice its last, or a quarter
more than asked, so that a list growing a little each frame (a cutscene's
objects coming in, a co-op game's: about 170 skinned a frame) takes new room
a few times, not each frame. Taken at the count alone, b30's co-op opening
grew the table by 290 MB in a minute, to 512 MB, each growth a copy of the
whole table (the 4090's swapchain stalled for 2 s, then the device was lost) */
static uint32_t rt_emitter_list_room(uint32_t count)
{
	uint64_t done = xgpu_vulkan_completed();
	int which, k;

	for (k = 1; k <= RT_EMITTER_LISTS; k++)
	{
		which = (rt.emitter_list + k) % RT_EMITTER_LISTS;
		if (rt.emitter_lists[which].used > done)
			continue;
		if (rt.emitter_lists[which].capacity < count)
		{
			uint64_t wanted = (uint64_t)count + count / 4u, twice = 2ull * rt.emitter_lists[which].capacity;
			uint32_t capacity = (uint32_t)(wanted > twice ? wanted : twice), at;

			if (capacity < 4096u)
				capacity = 4096u;
			at = rt_hit_room(capacity);
			if (!at)
				return 0;
			rt.emitter_lists[which].at = at;
			rt.emitter_lists[which].capacity = capacity;
		}
		rt.emitter_list = which;
		return rt.emitter_lists[which].at;
	}
	return 0;
}

/* the objects' emitting keys (mesh, owner, material, glow: rt.emitter_keys'
order; a GLOW instance's material RT_EMITTER_ALL, its every triangle) */
#define RT_EMITTER_ALL 0xFFFFFFFFu
/* (a source of the list that is an object's keys, not a given instance) */
#define RT_EMITTER_KEYED 0x80000000u
#define RT_EMITTER_KEYS (RT_EMITTER_SLOTS * 8u)

static int rt_emitter_keys_order(const void *a, const void *b)
{
	const uint32_t *x = a, *y = b;
	int field;

	for (field = 0; field < 3; field++)
	{
		if (x[field] != y[field])
			return x[field] < y[field] ? -1 : 1;
	}
	return 0;
}

/* whether a key is the list's (rt.emitter_keys, sorted) */
static int rt_emitter_key_listed(const uint32_t key[4])
{
	uint32_t low = 0, high = rt.emitter_key_count;

	while (low < high)
	{
		uint32_t middle = (low + high) / 2u;

		if (rt_emitter_keys_order(rt.emitter_keys[middle], key) < 0)
			low = middle + 1u;
		else
			high = middle;
	}
	return low < rt.emitter_key_count && !rt_emitter_keys_order(rt.emitter_keys[low], key);
}

/* the given instances' emitting keys this frame into keys (at most room;
their count, room + 1 past it) */
static uint32_t rt_emitter_keys_now(uint32_t (*keys)[4], uint32_t room)
{
	uint32_t index, made = 0;

	for (index = 0; index < rt.given_count; index++)
	{
		const struct xgpu_world_ao_instance *given = &rt.given[index];
		uint32_t first, number, k;

		if (given->kind == XGPU_WORLD_AO_INSTANCE_STRUCTURE || !rt_emitters_mesh(given))
			continue;
		if (given->kind == XGPU_WORLD_AO_INSTANCE_GLOW)
		{
			if (made == room)
				return room + 1u;
			keys[made][0] = given->mesh;
			keys[made][1] = given->owner;
			keys[made][2] = RT_EMITTER_ALL;
			keys[made++][3] = 1u;
			continue;
		}
		if (!rt.colours || rt.colour_count < rt.given_count * 2u)
			continue;
		first = rt.colours[2u * index];
		number = rt.colours[2u * index + 1u];
		for (k = 0; k < number; k++)
		{
			uint32_t entry = rt.given_count * 2u + 3u * (first + k);

			if (entry + 2u >= rt.colour_count || !rt_emitter_glows(index, rt.colours[entry]))
				continue;
			if (made == room)
				return room + 1u;
			keys[made][0] = given->mesh;
			keys[made][1] = given->owner;
			keys[made][2] = rt.colours[entry];
			keys[made++][3] = 0u;
		}
	}
	return made;
}

/* ---------- the list's entries made on the GPU (lt/emitters.comp)

The list's 16 words an emitter are a function of what the GPU already has:
the meshes' corners, positions and triangles' materials in the hit table,
and each source's transform, owner, slot and emitting materials. The CPU
made them by walking every triangle of every source twice (a count, then
each entry written at its material's next place: ~125k entries, 8 MB, each
time an emitting object first appears). Now it works out each source's
place for each of its materials from the meshes' material counts alone
(rt_emitter_statics, once a mesh), and the kernel writes every entry at
its source's place for its material plus its rank in its mesh (how many of
the mesh's triangles before it have its material). The CPU's counting sort
put the entry there: within a material by source (the list's order), then
by triangle; a source's triangles of one material all emit or none do (the
answer is the source's and the material's). So the list is the same, word
for word, in the same order (the corners' arithmetic is the CPU's,
lt/emitters.comp says how). The header and the materials' ranges are the
CPU's as before; the box's
words are the kernel's. Where the kernel cannot be had, the CPU makes the
list as before. */

static int rt_word_order(const void *a, const void *b)
{
	uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;

	return x < y ? -1 : x > y;
}

/* a mesh's materials and its triangles' ranks (FALSE where they cannot be
had: the CPU's making then). Once a mesh: the hit table keeps the ranks
for the map's length, as it does the mesh's own words */
static int rt_emitter_statics(uint32_t id)
{
	static uint32_t counts[XGPU_WORLD_RT_MATERIALS], touched[XGPU_WORLD_RT_MATERIALS];
	struct rt_mesh *mesh = id < XGPU_STREAM_WORLD_AO_MESHES ? rt.meshes[id] : NULL;
	uint32_t *ranks, triangle, material, materials_at, distinct = 0, at, index;

	if (!mesh || !mesh->indexed || !rt.hit_words)
		return 0;
	if (mesh->emitter_ranks)
		return mesh->emitter_ranks != RT_NO_RANKS;
	mesh->emitter_ranks = RT_NO_RANKS;
	if (!(ranks = malloc((size_t)mesh->count * 4u)))
		return 0;
	/* (as the CPU's making reads them: two to a word, the first low) */
	materials_at = rt.hit_words[RT_HIT_MESH + id * 4u + 2u];
	for (triangle = 0; triangle < mesh->count; triangle++)
	{
		material = (rt.hit_words[materials_at + (triangle >> 1)] >> ((triangle & 1u) << 4)) & 0xFFFFu;
		if (material >= XGPU_WORLD_RT_MATERIALS)
		{
			ranks[triangle] = 0u;
			continue;
		}
		if (!counts[material])
			touched[distinct++] = material;
		ranks[triangle] = counts[material]++;
	}
	/* (by material: the CPU's making's order of ranges) */
	qsort(touched, distinct, sizeof(touched[0]), rt_word_order);
	mesh->emitter_materials = malloc((distinct ? distinct : 1u) * sizeof(*mesh->emitter_materials));
	for (index = 0; index < distinct; index++)
	{
		if (mesh->emitter_materials)
		{
			mesh->emitter_materials[index][0] = touched[index];
			mesh->emitter_materials[index][1] = counts[touched[index]];
		}
		counts[touched[index]] = 0;
	}
	at = mesh->emitter_materials ? rt_hit_room(mesh->count) : 0u;
	if (at)
		rt_hit_write(at, ranks, mesh->count);
	free(ranks);
	if (!at)
	{
		free(mesh->emitter_materials);
		mesh->emitter_materials = NULL;
		return 0;
	}
	mesh->emitter_material_count = distinct;
	mesh->emitter_ranks = at;
	return 1;
}

/* the kernel's pipeline, made the first time (FALSE: none, the CPU's
making) */
static int rt_emitters_pipeline_make(void)
{
	VkShaderModule module;
	VkDescriptorSetLayoutBinding bindings[2];
	VkDescriptorSetLayoutCreateInfo layout;
	VkPushConstantRange push;
	VkPipelineLayoutCreateInfo pipeline_layout;
	VkComputePipelineCreateInfo pipeline;
	VkDescriptorPoolSize size;
	VkDescriptorPoolCreateInfo pool;
	VkDescriptorSetLayout layouts[RT_EMITTERS_SETS];
	VkDescriptorSetAllocateInfo allocate;
	const char *cpu;
	uint32_t which;

	if (rt.emitters_pipeline)
		return 1;
	if (rt.emitters_gpu_failed)
		return 0;
	rt.emitters_gpu_failed = 1;
	if ((cpu = getenv("HALO_RT_EMITTERS_CPU")) && atoi(cpu))
	{
		host_logf(HOST_LOG_INFO, "vulkan: the light tree's emitters' list made on the CPU (HALO_RT_EMITTERS_CPU)");
		return 0;
	}
	if (!rt.create_pipeline_layout || !rt.create_compute || !rt.bind_pipeline || !rt.bind_sets || !rt.dispatch ||
		!rt.push_constants || !(module = xgpu_vulkan_lt_kernel("emitters.comp")))
		goto failed;
	memset(bindings, 0, sizeof(bindings));
	for (which = 0; which < 2; which++)
	{
		bindings[which].binding = which;
		bindings[which].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		bindings[which].descriptorCount = 1;
		bindings[which].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	}
	memset(&layout, 0, sizeof(layout));
	layout.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	layout.bindingCount = 2;
	layout.pBindings = bindings;
	if (rt.create_layout(rt.device, &layout, NULL, &rt.emitters_layout) != VK_SUCCESS)
	{
		rt.emitters_layout = VK_NULL_HANDLE;
		goto failed;
	}
	memset(&push, 0, sizeof(push));
	push.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	push.size = 4;
	memset(&pipeline_layout, 0, sizeof(pipeline_layout));
	pipeline_layout.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	pipeline_layout.setLayoutCount = 1;
	pipeline_layout.pSetLayouts = &rt.emitters_layout;
	pipeline_layout.pushConstantRangeCount = 1;
	pipeline_layout.pPushConstantRanges = &push;
	if (rt.create_pipeline_layout(rt.device, &pipeline_layout, NULL, &rt.emitters_pipeline_layout) != VK_SUCCESS)
	{
		rt.emitters_pipeline_layout = VK_NULL_HANDLE;
		goto failed;
	}
	size.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	size.descriptorCount = RT_EMITTERS_SETS * 2u;
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool.maxSets = RT_EMITTERS_SETS;
	pool.poolSizeCount = 1;
	pool.pPoolSizes = &size;
	if (rt.create_pool(rt.device, &pool, NULL, &rt.emitters_pool) != VK_SUCCESS)
	{
		rt.emitters_pool = VK_NULL_HANDLE;
		goto failed;
	}
	for (which = 0; which < RT_EMITTERS_SETS; which++)
		layouts[which] = rt.emitters_layout;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocate.descriptorPool = rt.emitters_pool;
	allocate.descriptorSetCount = RT_EMITTERS_SETS;
	allocate.pSetLayouts = layouts;
	if (rt.allocate_sets(rt.device, &allocate, rt.emitters_sets) != VK_SUCCESS)
		goto failed;
	memset(&pipeline, 0, sizeof(pipeline));
	pipeline.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
	pipeline.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	pipeline.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	pipeline.stage.module = module;
	pipeline.stage.pName = "main";
	pipeline.layout = rt.emitters_pipeline_layout;
	if (rt.create_compute(rt.device, xgpu_vulkan_pipeline_cache(), 1, &pipeline, NULL, &rt.emitters_pipeline) != VK_SUCCESS)
	{
		rt.emitters_pipeline = VK_NULL_HANDLE;
		goto failed;
	}
	xgpu_vulkan_pipeline_cache_grew(1);
	memset(rt.emitters_set_used, 0, sizeof(rt.emitters_set_used));
	rt.emitters_gpu_failed = 0;
	return 1;
failed:
	host_logf(HOST_LOG_WARN, "vulkan: the light tree's emitters' list cannot be made on the GPU: made on the CPU");
	return 0;
}

/* a set of the kernel's that no work still to run reads (-1 none: every
one this frame's), the oldest waited for where none is free */
static int rt_emitters_set(void)
{
	uint64_t serial = xgpu_vulkan_serial(), done = xgpu_vulkan_completed(), oldest = UINT64_MAX;
	int which, set = -1;

	for (which = 0; which < RT_EMITTERS_SETS; which++)
	{
		if (rt.emitters_set_used[which] < serial && rt.emitters_set_used[which] <= done)
			return which;
		if (rt.emitters_set_used[which] < oldest)
		{
			oldest = rt.emitters_set_used[which];
			set = which;
		}
	}
	if (set < 0 || oldest >= serial)
		return -1;
	xgpu_vulkan_wait(oldest);
	return set;
}

/* the kernel's making of a list (jobs, its sources' triangles) into the
hit table, recorded in the early commands (before every pass of the frame
that reads the list): the entries and the box's least and most, then the
box's extent, then the list read by everything after */
static void rt_emitters_record(int set, const struct rt_buffer *jobs, uint32_t triangles)
{
	VkDescriptorBufferInfo buffers[2];
	VkWriteDescriptorSet writes[2];
	VkMemoryBarrier barrier;
	VkCommandBuffer commands;
	uint32_t mode, groups, index;

	memset(buffers, 0, sizeof(buffers));
	buffers[0].buffer = rt.hit_buffer.buffer;
	buffers[0].range = VK_WHOLE_SIZE;
	buffers[1].buffer = jobs->buffer;
	buffers[1].range = VK_WHOLE_SIZE;
	memset(writes, 0, sizeof(writes));
	for (index = 0; index < 2; index++)
	{
		writes[index].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[index].dstSet = rt.emitters_sets[set];
		writes[index].dstBinding = index;
		writes[index].descriptorCount = 1;
		writes[index].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		writes[index].pBufferInfo = &buffers[index];
	}
	rt.update_sets(rt.device, 2, writes, 0, NULL);
	rt.emitters_set_used[set] = xgpu_vulkan_serial();
	commands = xgpu_vulkan_early_commands();
	xgpu_vulkan_work_timed(commands, "light tree emitters", 0);
	rt.bind_pipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, rt.emitters_pipeline);
	rt.bind_sets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, rt.emitters_pipeline_layout, 0, 1, &rt.emitters_sets[set], 0,
		NULL);
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	groups = (triangles + 63u) / 64u;
	mode = 0;
	rt.push_constants(commands, rt.emitters_pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &mode);
	rt.dispatch(commands, groups < RT_EMITTERS_GROUPS ? groups : RT_EMITTERS_GROUPS, 1, 1);
	/* (the box's least and most, all the groups', before its extent) */
	barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
	rt.barrier(commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &barrier, 0,
		NULL, 0, NULL);
	mode = 1;
	rt.push_constants(commands, rt.emitters_pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &mode);
	rt.dispatch(commands, 1, 1, 1);
	/* (the list written before every reader, and before a later making's
	writes to the same words) */
	barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	rt.barrier(commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &barrier, 0,
		NULL, 0, NULL);
	xgpu_vulkan_work_timed(commands, NULL, 1);
}

/* (whether a list is being made (xgpu_vulkan_rt_emitters): the last one's
entries are not made again while it is, a larger hit table noted instead,
and made again only where no list comes of it) */
static int rt_emitters_making, rt_emitters_again_due;

/* the current list's entries made again (a new, larger hit table: its
CPU's copy has none of the GPU's words), into the new buffer, by the same
jobs; its room marked as read this frame, so no later list takes it until
the GPU is past this making */
static void rt_emitters_gpu_again(void)
{
	int set;

	if (!rt.emitters_gpu || !rt.emitters_jobs.buffer)
		return;
	if (rt_emitters_making)
	{
		rt_emitters_again_due = 1;
		return;
	}
	set = rt_emitters_set();
	if (set < 0)
	{
		/* (none: the list made again at its next asking) */
		host_logf(HOST_LOG_WARN, "vulkan: the emitters' list could not be made again in the larger hit table");
		rt.emitters_gpu = 0;
		rt.emitter_sources_made_count = 0;
		return;
	}
	rt_emitters_record(set, &rt.emitters_jobs, rt.emitters_jobs_triangles);
	rt.emitter_lists[rt.emitter_list].used = xgpu_vulkan_serial();
}

/* (the kernel's state for one source of the list's order: its emitting
materials' answers (by stamp), as the CPU's making finds them) */
static uint32_t rt_emitters_stamp, rt_emitters_asked[XGPU_WORLD_RT_MATERIALS],
	rt_emitters_answer[XGPU_WORLD_RT_MATERIALS];

/* source k (rt.emitter_order's) begun: its glow and slot (RT_NOT_BUILT the
structure's), and whether every material of it emits (a GLOW instance's) */
static void rt_emitters_source(uint32_t k, uint32_t *glow, uint32_t *slot, uint32_t *all)
{
	uint32_t source = rt.emitter_order[k][2], mesh_id = rt.emitter_order[k][0], owner = rt.emitter_order[k][1], key;
	uint32_t pair[2] = { owner, mesh_id }, low_s = 0, high_s = rt.emitter_slot_count;

	if (!++rt_emitters_stamp)
	{
		memset(rt_emitters_asked, 0, sizeof(rt_emitters_asked));
		rt_emitters_stamp = 1;
	}
	*glow = *all = 0;
	*slot = RT_NOT_BUILT;
	if (!(source & RT_EMITTER_KEYED))
		return;
	for (key = source & ~RT_EMITTER_KEYED; key < rt.emitter_key_count && rt.emitter_keys[key][0] == mesh_id &&
		rt.emitter_keys[key][1] == owner; key++)
	{
		if (rt.emitter_keys[key][2] == RT_EMITTER_ALL)
			*all = 1;
		else if (rt.emitter_keys[key][2] < XGPU_WORLD_RT_MATERIALS)
		{
			rt_emitters_asked[rt.emitter_keys[key][2]] = rt_emitters_stamp;
			rt_emitters_answer[rt.emitter_keys[key][2]] = 1u;
		}
		*glow |= rt.emitter_keys[key][3];
	}
	while (low_s < high_s)
	{
		uint32_t middle = (low_s + high_s) / 2u;

		if (rt_emitter_slots_order(rt.emitter_slots[middle], pair) < 0)
			low_s = middle + 1u;
		else
			high_s = middle;
	}
	*slot = low_s;
}

/* whether material emits on source k (begun by rt_emitters_source) */
static uint32_t rt_emitters_emits(uint32_t k, uint32_t material, uint32_t all)
{
	uint32_t source = rt.emitter_order[k][2];

	if (rt_emitters_asked[material] != rt_emitters_stamp)
	{
		rt_emitters_asked[material] = rt_emitters_stamp;
		rt_emitters_answer[material] = source & RT_EMITTER_KEYED ? all : (uint32_t)rt_emitter_is(source, material);
	}
	return rt_emitters_answer[material];
}

/* a float's bits in an order that keeps the floats' (lt/emitters.comp's
ordered) */
static uint32_t rt_emitters_ordered(float value)
{
	uint32_t bits;

	memcpy(&bits, &value, sizeof(bits));
	return bits & 0x80000000u ? ~bits : bits | 0x80000000u;
}

/* the list of the ordered sources (rt.emitter_order's) made on the GPU:
1 made (its word, entries and objects' entries out), 0 not (no room
taken: the CPU's making then), -1 no room for it */
static int rt_emitters_gpu_make(uint32_t ordered, uint32_t *made_at, uint32_t *made_count, uint32_t *made_objects)
{
	static uint32_t counts[XGPU_WORLD_RT_MATERIALS], objects[XGPU_WORLD_RT_MATERIALS], places[XGPU_WORLD_RT_MATERIALS];
	struct rt_buffer jobs;
	uint32_t k, index, material, total = 0, triangles = 0, pairs = 0, ranges = 0, first = 0, list, keyed_total = 0;
	uint32_t glow, slot, all, header[8], *words, *range_words, job_words;
	int set = 0;

	if (!rt.hit_buffer.buffer || !rt_emitters_pipeline_make())
		return 0;
	/* (each source's mesh's materials and ranks: these may take room) */
	for (k = 0; k < ordered; k++)
		if (!rt_emitter_statics(rt.emitter_order[k][0]))
			return 0;
	/* (counted, as the CPU's first pass counts them: each material's
	entries, and its objects') */
	memset(counts, 0, sizeof(counts));
	memset(objects, 0, sizeof(objects));
	for (k = 0; k < ordered; k++)
	{
		const struct rt_mesh *mesh = rt.meshes[rt.emitter_order[k][0]];
		uint32_t keyed = (rt.emitter_order[k][2] & RT_EMITTER_KEYED) != 0u;

		rt_emitters_source(k, &glow, &slot, &all);
		for (index = 0; index < mesh->emitter_material_count; index++)
		{
			material = mesh->emitter_materials[index][0];
			if (!rt_emitters_emits(k, material, all))
				continue;
			counts[material] += mesh->emitter_materials[index][1];
			objects[material] += keyed ? mesh->emitter_materials[index][1] : 0u;
			total += mesh->emitter_materials[index][1];
			keyed_total += keyed ? mesh->emitter_materials[index][1] : 0u;
			pairs++;
		}
		triangles += mesh->count;
	}
	/* (the kernel's jobs (made here, then copied into their buffer, which
	is written only) and a set for it, before the list's room is taken:
	nothing fails past it) */
	memset(&jobs, 0, sizeof(jobs));
	job_words = 8u + 32u * ordered + 4u * pairs;
	words = total ? calloc(job_words, 4u) : NULL;
	if (total && (!words || !rt_buffer_make((VkDeviceSize)job_words * 4u, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, RT_HOST,
		&jobs)))
	{
		free(words);
		return 0;
	}
	if (total && (set = rt_emitters_set()) < 0)
	{
		free(words);
		rt_buffer_free(&jobs);
		return 0;
	}
	list = rt_emitter_list_room(8u + total * RT_EMITTER_WORDS + 3u * total);
	if (!list)
	{
		free(words);
		rt_buffer_free(&jobs);
		return -1;
	}
	/* (each material's first place, and its range after the entries, as
	the CPU's: the old light tree's TREE_MATERIALS) */
	range_words = malloc((size_t)(total ? total : 1u) * 3u * 4u);
	for (material = 0; material < XGPU_WORLD_RT_MATERIALS; material++)
	{
		places[material] = first;
		if (!counts[material])
			continue;
		if (range_words)
		{
			range_words[ranges * 3u] = material;
			range_words[ranges * 3u + 1u] = first;
			range_words[ranges * 3u + 2u] = counts[material];
		}
		else
		{
			uint32_t range[3] = { material, first, counts[material] };

			rt_hit_write(list + 8u + total * RT_EMITTER_WORDS + ranges * 3u, range, 3);
		}
		ranges++;
		first += counts[material];
	}
	if (range_words && ranges)
		rt_hit_write(list + 8u + total * RT_EMITTER_WORDS, range_words, 3u * ranges);
	free(range_words);
	/* (the header: the count, the box's least and most corners where the
	kernel's atomics start from (the CPU's 1e30 and -1e30: its least and
	its extent the kernel's), the ranges' count; no entries, the CPU's
	zeros) */
	header[0] = total;
	for (index = 0; index < 3; index++)
	{
		header[1 + index] = total ? rt_emitters_ordered(1.0e30f) : 0u;
		header[4 + index] = total ? rt_emitters_ordered(-1.0e30f) : 0u;
	}
	header[7] = ranges;
	rt_hit_write(list, header, 8);
	*made_at = list;
	*made_count = total;
	*made_objects = keyed_total;
	if (rt.emitters_jobs.buffer)
		rt_garbage_add(&rt.emitters_jobs, VK_NULL_HANDLE);
	memset(&rt.emitters_jobs, 0, sizeof(rt.emitters_jobs));
	rt.emitters_gpu = 0;
	/* (nothing for the GPU to write) */
	if (!total)
		return 1;
	/* (the jobs: the sources in the list's order, each material's place at
	each source as the CPU's second pass takes them) */
	words[0] = list;
	words[1] = ordered;
	words[2] = triangles;
	words[3] = total;
	pairs = 0;
	triangles = 0;
	for (k = 0; k < ordered; k++)
	{
		uint32_t mesh_id = rt.emitter_order[k][0], given = rt.emitter_order[k][2], *source = words + 8u + 32u * k;
		const struct rt_mesh *mesh = rt.meshes[mesh_id];
		const uint32_t *record = rt.hit_words + RT_HIT_MESH + mesh_id * 4u;

		rt_emitters_source(k, &glow, &slot, &all);
		source[0] = triangles;
		source[1] = mesh->count;
		source[2] = mesh_id;
		source[3] = rt.emitter_order[k][1];
		source[4] = slot;
		source[5] = glow;
		source[6] = given & RT_EMITTER_KEYED ? 0u : 1u;
		source[7] = record[0];
		source[8] = record[2];
		source[9] = record[2] + (mesh->count + 1u) / 2u;
		source[10] = mesh->emitter_ranks;
		source[11] = pairs;
		if (!(given & RT_EMITTER_KEYED))
			memcpy(source + 16, rt.given[given].transform, sizeof(rt.given[given].transform));
		for (index = 0; index < mesh->emitter_material_count; index++)
		{
			uint32_t *pair = words + 8u + 32u * ordered + 4u * pairs;

			material = mesh->emitter_materials[index][0];
			if (!rt_emitters_emits(k, material, all))
				continue;
			pair[0] = material;
			pair[1] = places[material];
			pair[2] = objects[material] != 0u;
			pair[3] = 0u;
			places[material] += mesh->emitter_materials[index][1];
			pairs++;
		}
		source[12] = pairs - source[11];
		triangles += mesh->count;
	}
	memcpy(jobs.mapped, words, (size_t)job_words * 4u);
	free(words);
	rt_emitters_record(set, &jobs, triangles);
	rt.emitters_jobs = jobs;
	rt.emitters_jobs_triangles = triangles;
	rt.emitters_gpu = 1;
	return 1;
}

uint32_t xgpu_vulkan_rt_emitters(uint32_t *at, uint32_t *count)
{
	static uint32_t now[RT_EMITTER_KEYS][4];
	/* (the last frame's keys found all listed, and the version of the list's
	they were found in: the same keys in the same list need no search) */
	static uint32_t listed[RT_EMITTER_KEYS][4], listed_count, listed_version;
	static int listed_valid;
	uint32_t index, total = 0, list = 0, written = 0, header[8], keys_now, k, objects_written = 0;
	float low[3] = { 1.0e30f, 1.0e30f, 1.0e30f }, high[3] = { -1.0e30f, -1.0e30f, -1.0e30f }, size[3];
	int pass, axis, fresh, same, gpu;

	*at = *count = 0;
	if (!rt.ready || !rt.hit_words)
		return 0;
	if (!rt.emitter_keys && !(rt.emitter_keys = malloc(sizeof(*rt.emitter_keys) * RT_EMITTER_KEYS)))
		return 0;
	/* (what the list is made from, and made again when it changes: the
	structure's instances, their meshes had or not, the materials'
	evaluations and the meshes; and each object's emitting materials (its
	keys: not where it is, a model's corners its mesh's, placed each frame by
	its slot, xgpu_vulkan_rt_emitter_slots_at). Those of the structure and
	the serials as words, compared with the ones the list was made from:
	same, where they are all the same) */
	rt.emitter_sources_count = 0;
	for (index = 0; index < rt.given_count; index++)
	{
		const struct xgpu_world_ao_instance *given = &rt.given[index];
		uint32_t words[14];

		if (given->kind != XGPU_WORLD_AO_INSTANCE_STRUCTURE)
			continue;
		memcpy(words, given->transform, sizeof(given->transform));
		words[12] = given->mesh;
		words[13] = rt_emitters_mesh(given) != NULL;
		if (!rt_emitter_sources_put(words, 14u))
			return 0;
	}
	if (!rt_emitter_sources_put(&rt.evals_serial, 2u) || !rt_emitter_sources_put(&rt.meshes_serial, 2u))
		return 0;
	same = rt.emitters_generation && rt.emitter_sources_made_count == rt.emitter_sources_count &&
		!memcmp(rt.emitter_sources_now, rt.emitter_sources_made, rt.emitter_sources_count * sizeof(uint32_t));
	keys_now = rt_emitter_keys_now(now, RT_EMITTER_KEYS);
	/* (made again only where the structure, the materials or the meshes
	changed, or an object has an emitting material the list has not: an
	object that leaves, or whose material stops glowing, keeps its entries,
	which light nothing while it is not in the scene (its slot not built,
	tree_entry_here) or its colour is black (its emission 0: its leaf's power
	0, tree_leaf), so the list is not made again as objects come and go) */
	fresh = !same || keys_now > RT_EMITTER_KEYS;
	if (!fresh && !(listed_valid && listed_version == rt.emitter_keys_version && listed_count == keys_now &&
		!memcmp(listed, now, (size_t)keys_now * sizeof(now[0]))))
	{
		for (k = 0; !fresh && k < keys_now; k++)
			fresh = !rt_emitter_key_listed(now[k]);
		if (!fresh)
		{
			memcpy(listed, now, (size_t)keys_now * sizeof(now[0]));
			listed_count = keys_now;
			listed_version = rt.emitter_keys_version;
			listed_valid = 1;
		}
	}
	if (!fresh)
	{
		rt.emitter_lists[rt.emitter_list].used = xgpu_vulkan_serial();
		*at = rt.emitters_at;
		*count = rt.emitters_count;
		return rt.emitters_generation;
	}
	/* (the list's keys: this frame's, and the list's own kept where the
	meshes are the same (same) and they are not more than this
	frame's (so the kept keys of objects gone stay fewer than the list's
	live ones)) */
	{
		uint32_t kept = 0, merged = 0;

		if (keys_now > RT_EMITTER_KEYS)
			keys_now = 0;
		qsort(now, keys_now, sizeof(now[0]), rt_emitter_keys_order);
		if (same)
		{
			for (k = 0; k < rt.emitter_key_count; k++)
			{
				uint32_t low_k = 0, high_k = keys_now;

				while (low_k < high_k)
				{
					uint32_t middle = (low_k + high_k) / 2u;

					if (rt_emitter_keys_order(now[middle], rt.emitter_keys[k]) < 0)
						low_k = middle + 1u;
					else
						high_k = middle;
				}
				if (!(low_k < keys_now && !rt_emitter_keys_order(now[low_k], rt.emitter_keys[k])))
					kept++;
			}
		}
		if (kept > keys_now || !same)
			rt.emitter_key_count = 0;
		/* (the union, by merging the two sorted lists) */
		{
			static uint32_t merged_keys[RT_EMITTER_KEYS][4];
			uint32_t a = 0, b = 0;

			while ((a < keys_now || b < rt.emitter_key_count) && merged < RT_EMITTER_KEYS)
			{
				int order = a == keys_now ? 1 : b == rt.emitter_key_count ? -1 :
					rt_emitter_keys_order(now[a], rt.emitter_keys[b]);

				if (order <= 0)
				{
					memcpy(merged_keys[merged++], now[a++], sizeof(merged_keys[0]));
					b += order == 0;
				}
				else
					memcpy(merged_keys[merged++], rt.emitter_keys[b++], sizeof(merged_keys[0]));
			}
			memcpy(rt.emitter_keys, merged_keys, (size_t)merged * sizeof(merged_keys[0]));
			rt.emitter_key_count = merged;
			rt.emitter_keys_version++;
		}
	}
	/* (counted, then written straight into place, a material's together: 8 words, then RT_EMITTER_WORDS an
	emitter, then each material's range (material, first, count; header word 7 their number), the old light tree's
	form: every triangle of the structure whose material's evaluation can emit, an environment shader's with its
	self-illumination, and every triangle of an object's emitting material (its keys); the objects' slots, an
	(owner, mesh) pair each, by owner and mesh. Within a material by mesh, owner and triangle (tree_emitter_of's
	order): the sources (the structure's instances and the objects' keys' (mesh, owner) pairs) taken by mesh and
	owner, each one's triangles in order, each entry written at its material's next place (a counting sort: no
	sort of the list, whose entries are 64 bytes each)) */
	if (!rt.emitter_slots && !(rt.emitter_slots = malloc(sizeof(*rt.emitter_slots) * RT_EMITTER_SLOTS)))
		return 0;
	if (!rt.emitter_order && !(rt.emitter_order = malloc(sizeof(*rt.emitter_order) * RT_EMITTER_SLOTS * 2u)))
		return 0;
	rt.emitter_slot_count = 0;
	{
		static uint32_t counts[XGPU_WORLD_RT_MATERIALS], places[XGPU_WORLD_RT_MATERIALS],
			objects[XGPU_WORLD_RT_MATERIALS];
		static uint32_t asked[XGPU_WORLD_RT_MATERIALS], answer[XGPU_WORLD_RT_MATERIALS], stamp;
		uint32_t ordered = 0, material, ranges = 0;

		/* (the sources: a structure instance (mesh, 0, its index, none);
		an object's keys' pair (mesh, owner, its first key, RT_EMITTER_ALL
		past the given ones)) */
		for (index = 0; index < rt.given_count && ordered < RT_EMITTER_SLOTS * 2u; index++)
		{
			if (rt.given[index].kind != XGPU_WORLD_AO_INSTANCE_STRUCTURE || !rt_emitters_mesh(&rt.given[index]))
				continue;
			rt.emitter_order[ordered][0] = rt.given[index].mesh;
			rt.emitter_order[ordered][1] = 0u;
			rt.emitter_order[ordered++][2] = index;
		}
		for (k = 0; k < rt.emitter_key_count && ordered < RT_EMITTER_SLOTS * 2u; k++)
		{
			const struct rt_mesh *mesh = rt.emitter_keys[k][0] < XGPU_STREAM_WORLD_AO_MESHES ?
				rt.meshes[rt.emitter_keys[k][0]] : NULL;

			if (k && rt.emitter_keys[k][0] == rt.emitter_keys[k - 1u][0] &&
				rt.emitter_keys[k][1] == rt.emitter_keys[k - 1u][1])
				continue;
			if (!mesh || !mesh->indexed)
				continue;
			/* (an object's slot, once; none past the slots' room) */
			if (rt.emitter_slot_count == RT_EMITTER_SLOTS)
				break;
			rt.emitter_slots[rt.emitter_slot_count][0] = rt.emitter_keys[k][1];
			rt.emitter_slots[rt.emitter_slot_count++][1] = rt.emitter_keys[k][0];
			rt.emitter_order[ordered][0] = rt.emitter_keys[k][0];
			rt.emitter_order[ordered][1] = rt.emitter_keys[k][1];
			rt.emitter_order[ordered++][2] = RT_EMITTER_KEYED | k;
		}
		qsort(rt.emitter_order, ordered, sizeof(*rt.emitter_order), rt_emitter_order_by);
		qsort(rt.emitter_slots, rt.emitter_slot_count, sizeof(*rt.emitter_slots), rt_emitter_slots_order);
		/* (its entries made on the GPU where they can be, the same list:
		rt_emitters_gpu_make; else by the CPU, below) */
		rt_emitters_making = 1;
		gpu = rt_emitters_gpu_make(ordered, &list, &written, &objects_written);
		memset(counts, 0, sizeof(counts));
		memset(objects, 0, sizeof(objects));
		for (pass = 0; pass < 2 && !gpu; pass++)
		{
			for (k = 0; k < ordered; k++)
			{
				uint32_t source = rt.emitter_order[k][2], keyed = (source & RT_EMITTER_KEYED) != 0u;
				uint32_t mesh_id = rt.emitter_order[k][0], owner = rt.emitter_order[k][1], glow = 0;
				const struct xgpu_world_ao_instance *given = keyed ? NULL : &rt.given[source];
				const struct rt_mesh *mesh = rt.meshes[mesh_id];
				const uint32_t *record = rt.hit_words + RT_HIT_MESH + mesh_id * 4u;
				uint32_t triangle, positions = record[2] + (mesh->count + 1u) / 2u, all = 0, key, slot = RT_NOT_BUILT;

				/* (this source's emitting materials: the structure's
				evaluations', an object's keys') */
				if (!++stamp)
				{
					memset(asked, 0, sizeof(asked));
					stamp = 1;
				}
				if (keyed)
				{
					uint32_t pair[2] = { owner, mesh_id }, low_s = 0, high_s = rt.emitter_slot_count;

					for (key = source & ~RT_EMITTER_KEYED; key < rt.emitter_key_count &&
						rt.emitter_keys[key][0] == mesh_id && rt.emitter_keys[key][1] == owner; key++)
					{
						if (rt.emitter_keys[key][2] == RT_EMITTER_ALL)
							all = 1;
						else if (rt.emitter_keys[key][2] < XGPU_WORLD_RT_MATERIALS)
						{
							asked[rt.emitter_keys[key][2]] = stamp;
							answer[rt.emitter_keys[key][2]] = 1u;
						}
						glow |= rt.emitter_keys[key][3];
					}
					while (low_s < high_s)
					{
						uint32_t middle = (low_s + high_s) / 2u;

						if (rt_emitter_slots_order(rt.emitter_slots[middle], pair) < 0)
							low_s = middle + 1u;
						else
							high_s = middle;
					}
					slot = low_s;
				}
				for (triangle = 0; triangle < mesh->count; triangle++)
				{
					uint32_t words[RT_EMITTER_WORDS], corner;

					material = (rt.hit_words[record[2] + (triangle >> 1)] >> ((triangle & 1u) << 4)) & 0xFFFFu;
					if (material >= XGPU_WORLD_RT_MATERIALS)
						continue;
					if (asked[material] != stamp)
					{
						asked[material] = stamp;
						answer[material] = keyed ? all : (uint32_t)rt_emitter_is(source, material);
					}
					if (!answer[material])
						continue;
					if (!pass)
					{
						counts[material]++;
						objects[material] += keyed;
						total++;
						continue;
					}
					for (corner = 0; corner < 3; corner++)
					{
						float local[3];
						uint32_t vertex = rt.hit_words[record[0] + triangle * 3u + corner];

						memcpy(local, rt.hit_words + positions + vertex * 3u, sizeof(local));
						if (given)
						{
							float world[3];

							/* (the list's box: where the structure is) */
							for (axis = 0; axis < 3; axis++)
							{
								world[axis] = given->transform[axis][0] * local[0] +
									given->transform[axis][1] * local[1] + given->transform[axis][2] * local[2] +
									given->transform[axis][3];
								low[axis] = world[axis] < low[axis] ? world[axis] : low[axis];
								high[axis] = world[axis] > high[axis] ? world[axis] : high[axis];
							}
							memcpy(words + corner * 3u, world, sizeof(world));
						}
						else
							memcpy(words + corner * 3u, local, sizeof(local));
					}
					words[9] = mesh_id;
					words[10] = triangle;
					words[11] = material;
					words[12] = owner;
					words[13] = slot;
					words[14] = glow;
					words[15] = objects[material] != 0u;
					if (places[material] < total)
					{
						rt_hit_write(list + 8u + places[material]++ * RT_EMITTER_WORDS, words, RT_EMITTER_WORDS);
						objects_written += keyed;
					}
					written++;
				}
			}
			if (!pass)
			{
				uint32_t first = 0;

				list = rt_emitter_list_room(8u + total * RT_EMITTER_WORDS + 3u * total);
				if (!list)
				{
					gpu = -1;
					break;
				}
				/* (each material's first place, and its range after the
				entries: the shader's normalization, the old light tree's
				TREE_MATERIALS) */
				for (material = 0; material < XGPU_WORLD_RT_MATERIALS; material++)
				{
					uint32_t range[3];

					places[material] = first;
					if (!counts[material])
						continue;
					range[0] = material;
					range[1] = first;
					range[2] = counts[material];
					rt_hit_write(list + 8u + total * RT_EMITTER_WORDS + ranges * 3u, range, 3);
					ranges++;
					first += counts[material];
				}
			}
		}
		header[7] = ranges;
	}
	/* (no list made (no room): the last one kept, its entries made again
	where the hit table grew meanwhile) */
	rt_emitters_making = 0;
	if (gpu < 0)
	{
		if (rt_emitters_again_due)
		{
			rt_emitters_again_due = 0;
			rt_emitters_gpu_again();
		}
		return 0;
	}
	rt_emitters_again_due = 0;
	if (!gpu)
	{
		/* (the CPU's: its entries in the hit table's copy too, no jobs to
		make them again from) */
		if (rt.emitters_jobs.buffer)
			rt_garbage_add(&rt.emitters_jobs, VK_NULL_HANDLE);
		memset(&rt.emitters_jobs, 0, sizeof(rt.emitters_jobs));
		rt.emitters_gpu = 0;
		written = written < total ? written : total;
		for (axis = 0; axis < 3; axis++)
		{
			size[axis] = written ? high[axis] - low[axis] : 0.0f;
			if (!written)
				low[axis] = 0.0f;
		}
		header[0] = written;
		memcpy(header + 1, low, sizeof(low));
		memcpy(header + 4, size, sizeof(size));
		rt_hit_write(list, header, 8);
	}
	rt.emitters_at = list;
	rt.emitters_count = written;
	memcpy(rt.emitter_sources_made, rt.emitter_sources_now, rt.emitter_sources_count * sizeof(uint32_t));
	rt.emitter_sources_made_count = rt.emitter_sources_count;
	(void)objects_written;
	rt.emitter_lists[rt.emitter_list].used = xgpu_vulkan_serial();
	if (!++rt.emitters_generation)
		rt.emitters_generation = 1;
	*at = list;
	*count = written;
	return rt.emitters_generation;
}
/* ---------- the still objects' glows (lt2's bake's lamps, lane C)

An object classed still (XGPU_WORLD_RT_FACT_STILL, not demoted: it never
moves) whose glow does not change gives its glow's light once, in the bake
(xgpu_vulkan_lt2_bake.c's lt2_bake_object_glows), with every bounce and the
still world's shadows, at no cost a frame; lane D's glows (8 a frame,
xgpu_vulkan_rt_glowing) are for the rest. Its glowing triangles: a rigid
instance's model materials that glow on it (rt_emitter_glows) and its GLOW
instances' additive parts (their glows' materials); a GLOW instance is its
object's, still where that object's own instance is. A glow that changes
(its self-illumination colour, or its glow's draw but its maps' place and
frame: a blinker, a fading screen) is seen to change and is lane D's from
then on, for the map. One that leaves the still set (moved, destroyed, a
glow that changes) leaves the list, and the bake bakes again where its
light reached (the bake's boxes) */
#define RT_GLOW_OBJECTS 8192u
static struct
{
	uint32_t object, hash;
	uint8_t changing;
} rt_glow_seen[RT_GLOW_OBJECTS];
static uint32_t rt_glows_baked[RT_GLOW_OBJECTS], rt_glows_baked_count;
static uint32_t rt_glow_still_objects[XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM];

static int rt_emitter_glows(uint32_t given, uint32_t material);

static int rt_glow_u32_order(const void *a, const void *b)
{
	uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;

	return x < y ? -1 : x > y;
}

static int rt_glow_u32_in(const uint32_t *sorted, uint32_t count, uint32_t value)
{
	uint32_t low = 0, high = count;

	while (low < high)
	{
		uint32_t middle = (low + high) / 2u;

		if (sorted[middle] < value)
			low = middle + 1u;
		else
			high = middle;
	}
	return low < count && sorted[low] == value;
}

/* (an object's part's glow's hash now (key: its object and mesh), against
the one first seen: changing once it differs, for the map; 1 changing) */
static int rt_glow_changing(uint32_t object, uint32_t hash)
{
	uint32_t slot = (object * 2654435761u) & (RT_GLOW_OBJECTS - 1u), k;

	for (k = 0; k < RT_GLOW_OBJECTS; k++, slot = (slot + 1u) & (RT_GLOW_OBJECTS - 1u))
	{
		if (!rt_glow_seen[slot].object)
		{
			rt_glow_seen[slot].object = object;
			rt_glow_seen[slot].hash = hash;
			return 0;
		}
		if (rt_glow_seen[slot].object == object)
		{
			if (!rt_glow_seen[slot].changing && rt_glow_seen[slot].hash != hash)
				host_logf(HOST_LOG_INFO, "vulkan: rt glows: an object's glow (key %08x) seen to change: lane D's "
					"from now, not the still world's (its hash %08x, first %08x)", object, hash, rt_glow_seen[slot].hash);
			rt_glow_seen[slot].changing |= rt_glow_seen[slot].hash != hash;
			return rt_glow_seen[slot].changing;
		}
	}
	return 1;
}

static uint32_t rt_glow_hash(uint32_t hash, const uint32_t *words, uint32_t count)
{
	uint32_t k;

	for (k = 0; k < count; k++)
		hash = (hash ^ words[k]) * 16777619u;
	return hash;
}

/* a given instance's glow's hash (its glowing materials' colours, or its
glows' draw but their maps' slots and place); 0 where it glows not */
static uint32_t rt_glow_instance_hash(uint32_t index)
{
	const struct xgpu_world_ao_instance *given = &rt.given[index];
	uint32_t hash = 2166136261u, k, glowing = 0;

	if (given->kind == XGPU_WORLD_AO_INSTANCE_GLOW)
	{
		for (k = 0; k < rt.glow_count[index]; k++)
		{
			const uint32_t *glow = rt.hit_words + RT_HIT_GLOWS + rt.glow_copy * RT_GLOW_COPY +
				((uint32_t)rt.glow_first[index] + k) * XGPU_WORLD_RT_GLOW_WORDS;

			hash = rt_glow_hash(hash, glow + 1, 55u);
			glowing = 1;
		}
		return glowing ? hash | 1u : 0u;
	}
	if (!rt.colours || rt.colour_count < rt.given_count * 2u)
		return 0;
	for (k = 0; k < rt.colours[2u * index + 1u]; k++)
	{
		uint32_t word = rt.given_count * 2u + 3u * (rt.colours[2u * index] + k);

		if (word + 2u >= rt.colour_count || !rt_emitter_glows(index, rt.colours[word]))
			continue;
		hash = rt_glow_hash(hash, rt.colours + word, 3u);
		glowing = 1;
	}
	return glowing ? hash | 1u : 0u;
}

/* whether a given instance is one whose glow the bake may take: a rigid
object's (not one lit as a light fixture, OWN_LIGHT; a placement the scene
takes for the structure, world_rt.c's lightmapped placements, too: its
facts name its object) or a GLOW instance, built, of an object classed
still (stills: the sorted still objects) */
static int rt_glow_still_instance(uint32_t index, const uint32_t *stills, uint32_t still_count)
{
	const struct xgpu_world_ao_instance *given = &rt.given[index];
	const struct rt_mesh *mesh;

	if (!rt.facts_known || (given->kind != XGPU_WORLD_AO_INSTANCE_OBJECT && given->kind != XGPU_WORLD_AO_INSTANCE_GLOW &&
		(given->kind != XGPU_WORLD_AO_INSTANCE_STRUCTURE || given->mesh == rt.store_mesh)))
		return 0;
	if (given->mesh >= XGPU_STREAM_WORLD_AO_MESHES || !(mesh = rt.meshes[given->mesh]) || !mesh->indexed ||
		mesh->skinned || rt.built_of[index] == RT_NOT_BUILT)
		return 0;
	if (given->kind == XGPU_WORLD_AO_INSTANCE_OBJECT && (given->pad & XGPU_WORLD_AO_INSTANCE_OWN_LIGHT))
		return 0;
	return rt.facts[index][0] != 0xFFFFFFFFu && rt_glow_u32_in(stills, still_count, rt.facts[index][0]);
}

/* the still objects now (classed still, not placed, not demoted; an
object's instance or a lightmapped placement's), sorted */
static uint32_t rt_glow_stills(void)
{
	uint32_t index, count = 0;

	for (index = 0; rt.facts_known && index < rt.given_count; index++)
	{
		if ((rt.given[index].kind == XGPU_WORLD_AO_INSTANCE_OBJECT ||
				rt.given[index].kind == XGPU_WORLD_AO_INSTANCE_STRUCTURE) &&
			(rt.facts[index][1] & (XGPU_WORLD_RT_FACT_STILL | XGPU_WORLD_RT_FACT_PLACED)) == XGPU_WORLD_RT_FACT_STILL &&
			rt_instance_flags(index) == SCENE_INSTANCE_STILL_BIT && rt.facts[index][0] != 0xFFFFFFFFu)
			rt_glow_still_objects[count++] = rt.facts[index][0];
	}
	qsort(rt_glow_still_objects, count, sizeof(uint32_t), rt_glow_u32_order);
	return count;
}

/* the still objects' glowing triangles now, as lt2's bake takes them: each
16 words, its first corner in the world (0-2), its mesh (3), its edges
(4-6, 8-10: wound toward its vertex normals) and area (7), its triangle
(11), its instance's built id this frame (12), its GLOW instance's glows'
first word in the hit table (13; 0xFFFFFFFF a model material's), its
material | its glows' count << 16 | two-sided << 31 (14) and its object's
handle (15). At most most written; the count of them all (out NULL:
counted alone). hash: the list's (its objects, meshes and places: what it
would be now) */
int xgpu_vulkan_rt_store_object_glows(float (*out)[16], int most, uint64_t hash[2]);

int xgpu_vulkan_rt_store_object_glows(float (*out)[16], int most, uint64_t hash[2])
{
	uint32_t still_count, index;
	int found = 0;

	hash[0] = 0xcbf29ce484222325ull;
	hash[1] = 0x84222325cbf29ce4ull;
	if (!rt.ready || !rt.hit_words)
		return 0;
	still_count = rt_glow_stills();
	for (index = 0; index < rt.given_count; index++)
	{
		const struct xgpu_world_ao_instance *given = &rt.given[index];
		const uint32_t *record;
		uint32_t glow_hash, triangles, corners, attributes, materials, positions, t, glows_at = 0xFFFFFFFFu, words[16];

		if (!rt_glow_still_instance(index, rt_glow_still_objects, still_count) ||
			!(glow_hash = rt_glow_instance_hash(index)) || rt_glow_changing(rt.facts[index][0] * 31u + given->mesh + 1u, glow_hash))
			continue;
		words[0] = rt.facts[index][0];
		words[1] = given->mesh;
		words[2] = given->kind;
		memcpy(words + 3, given->transform, sizeof(given->transform));
		rt_store_hash_words(hash, words, 15u);
		if (given->kind == XGPU_WORLD_AO_INSTANCE_GLOW)
			glows_at = RT_HIT_GLOWS + rt.glow_copy * RT_GLOW_COPY + (uint32_t)rt.glow_first[index] * XGPU_WORLD_RT_GLOW_WORDS;
		record = rt.hit_words + RT_HIT_MESH + given->mesh * 4u;
		triangles = rt.meshes[given->mesh]->count;
		corners = record[0];
		attributes = record[1];
		materials = record[2];
		positions = materials + (triangles + 1u) / 2u;
		for (t = 0; t < triangles; t++)
		{
			uint32_t material = (rt.hit_words[materials + t / 2u] >> ((t & 1u) * 16u)) & 0xFFFFu, c, two_sided, g;
			float p[3][3], normal[3] = { 0.0f, 0.0f, 0.0f }, e1[3], e2[3], cross[3], area;
			int k, glowing = 0;

			if (material >= XGPU_WORLD_RT_MATERIALS)
				continue;
			if (given->kind == XGPU_WORLD_AO_INSTANCE_GLOW)
			{
				for (g = 0; g < rt.glow_count[index] && !glowing; g++)
					glowing = rt.hit_words[glows_at + g * XGPU_WORLD_RT_GLOW_WORDS + 1u] == material;
				two_sided = 1u;
			}
			else
			{
				glowing = rt_emitter_glows(index, material);
				two_sided = (rt.hit_words[RT_HIT_MATERIAL + material * 16u + 2u] & 2u) != 0u;
			}
			if (!glowing)
				continue;
			/* (counted alone: no list) */
			if (!out)
			{
				found++;
				continue;
			}
			for (c = 0; c < 3; c++)
			{
				uint32_t v = rt.hit_words[corners + t * 3u + c];
				float local[3], n[3], m[3];

				memcpy(local, rt.hit_words + positions + v * 3u, sizeof(local));
				rt_store_unfold(rt.hit_words[attributes + v * 6u + 2u], n);
				for (k = 0; k < 3; k++)
				{
					p[c][k] = given->transform[k][0] * local[0] + given->transform[k][1] * local[1] +
						given->transform[k][2] * local[2] + given->transform[k][3];
					m[k] = given->transform[k][0] * n[0] + given->transform[k][1] * n[1] + given->transform[k][2] * n[2];
					normal[k] += m[k];
				}
			}
			for (k = 0; k < 3; k++)
			{
				e1[k] = p[1][k] - p[0][k];
				e2[k] = p[2][k] - p[0][k];
			}
			cross[0] = e1[1] * e2[2] - e1[2] * e2[1];
			cross[1] = e1[2] * e2[0] - e1[0] * e2[2];
			cross[2] = e1[0] * e2[1] - e1[1] * e2[0];
			area = 0.5f * sqrtf(cross[0] * cross[0] + cross[1] * cross[1] + cross[2] * cross[2]);
			if (!(area > 0.0f) || !isfinite(area))
				continue;
			if (cross[0] * normal[0] + cross[1] * normal[1] + cross[2] * normal[2] < 0.0f)
			{
				float swap[3];

				memcpy(swap, e1, sizeof(swap));
				memcpy(e1, e2, sizeof(e1));
				memcpy(e2, swap, sizeof(e2));
			}
			if (found < most)
			{
				uint32_t w;

				memcpy(out[found], p[0], sizeof(p[0]));
				memcpy(out[found] + 3, &given->mesh, sizeof(uint32_t));
				memcpy(out[found] + 4, e1, sizeof(e1));
				out[found][7] = area;
				memcpy(out[found] + 8, e2, sizeof(e2));
				memcpy(out[found] + 11, &t, sizeof(t));
				memcpy(out[found] + 12, &rt.built_of[index], sizeof(uint32_t));
				memcpy(out[found] + 13, &glows_at, sizeof(uint32_t));
				w = material | ((uint32_t)rt.glow_count[index] << 16) | (two_sided << 31);
				if (given->kind != XGPU_WORLD_AO_INSTANCE_GLOW)
					w = material | (two_sided << 31);
				memcpy(out[found] + 14, &w, sizeof(w));
				memcpy(out[found] + 15, &rt.facts[index][0], sizeof(uint32_t));
			}
			found++;
		}
	}
	return found;
}

/* the objects whose glows the bake holds now (handles, count of them):
lane D's glows leave them out while they stay still (xgpu_vulkan_rt_
glowing); none forgets them, and the glows seen to change (a map's) */
void xgpu_vulkan_rt_store_object_glows_baked(const uint32_t *objects, int count);

void xgpu_vulkan_rt_store_object_glows_baked(const uint32_t *objects, int count)
{
	if (!objects)
		memset(rt_glow_seen, 0, sizeof(rt_glow_seen));
	rt_glows_baked_count = 0;
	for (; objects && count > 0 && rt_glows_baked_count < RT_GLOW_OBJECTS; count--)
		rt_glows_baked[rt_glows_baked_count++] = *objects++;
	qsort(rt_glows_baked, rt_glows_baked_count, sizeof(uint32_t), rt_glow_u32_order);
}

static void rt_store_hash_u64(uint64_t hash[2], uint64_t value)
{
	uint32_t words[2] = { (uint32_t)value, (uint32_t)(value >> 32) };

	rt_store_hash_words(hash, words, 2u);
}

/* Hash all canonical fields of an additive xgpu_world_rt_glow record, excluding
runtime instance, material, and raw slot IDs, and mixing each map's texture
content hash. */
static void rt_store_hash_glow_canonical(uint64_t hash[2], const struct xgpu_world_rt_glow *glow,
	uint64_t (*slot_hash)(uint32_t))
{
	uint32_t head[54], xform[32], k;

	head[0] = glow->combiner_count;
	head[1] = glow->final_abcd;
	head[2] = glow->final_efg;
	head[3] = glow->map_count;
	head[4] = glow->map_flags;
	memcpy(&head[5], &glow->fade, sizeof(uint32_t));
	memcpy(&head[6], glow->rgb_inputs, sizeof(glow->rgb_inputs));
	memcpy(&head[14], glow->rgb_outputs, sizeof(glow->rgb_outputs));
	memcpy(&head[22], glow->alpha_inputs, sizeof(glow->alpha_inputs));
	memcpy(&head[30], glow->alpha_outputs, sizeof(glow->alpha_outputs));
	memcpy(&head[38], glow->c0, sizeof(glow->c0));
	memcpy(&head[46], glow->c1, sizeof(glow->c1));
	rt_store_hash_words(hash, head, 54u);
	memcpy(xform, glow->transforms, sizeof(xform));
	rt_store_hash_words(hash, xform, 32u);
	for (k = 0; k < glow->map_count && k < 4u; k++)
		rt_store_hash_u64(hash, slot_hash ? slot_hash(glow->slots[k]) : 0ull);
}

void xgpu_vulkan_rt_store_material_glow_hash(uint32_t material, uint64_t hash[2], uint64_t (*slot_hash)(uint32_t));
void xgpu_vulkan_rt_store_material_glow_hash(uint32_t material, uint64_t hash[2], uint64_t (*slot_hash)(uint32_t))
{
	uint32_t map, frame_at;

	if (!rt.ready || !rt.hit_words || material >= XGPU_WORLD_RT_MATERIALS)
		return;
	for (map = 0; map < 6u; map++)
		rt_store_hash_u64(hash, slot_hash ? slot_hash(rt.eval_slots[material][map]) : 0ull);
	frame_at = RT_HIT_EVAL_FRAME + rt.eval_frame * XGPU_WORLD_RT_MATERIALS * 8u + material * 8u;
	if (frame_at + 7u < rt.hit_capacity)
	{
		if ((rt.hit_words[frame_at + 6u] >> 24) == 0xFFu)
			rt_store_hash_words(hash, rt.hit_words + frame_at + 6u, 2u);
		else
			rt_store_hash_words(hash, rt.hit_words + frame_at + 3u, 3u);
	}
}

/* Canonical 128-bit content hash computed lazily from hit_words on first
glow-cache lookup (zero synchronous cost on BSP/non-glowing mesh uploads). */
static void rt_mesh_content_hash(uint32_t id, struct rt_mesh *mesh)
{
	static uint16_t ordinal[XGPU_WORLD_RT_MATERIALS];
	static uint16_t touched[XGPU_WORLD_RT_MATERIALS];
	const uint32_t *record, *indices, *attributes, *mat_words, *positions;
	uint32_t triangle_count, vertex_count, touched_count = 0, index;

	if (!mesh || mesh->content_hash_valid || !mesh->indexed || !rt.hit_words)
		return;
	record = rt.hit_words + RT_HIT_MESH + id * 4u;
	triangle_count = mesh->count;
	vertex_count = mesh->vertex_count;
	indices = rt.hit_words + record[0];
	attributes = rt.hit_words + record[1];
	mat_words = rt.hit_words + record[2];
	positions = mat_words + (triangle_count + 1u) / 2u;
	mesh->content_hash[0] = 0xcbf29ce484222325ull;
	mesh->content_hash[1] = 0x84222325cbf29ce4ull;
	rt_store_hash_words(mesh->content_hash, &triangle_count, 1u);
	rt_store_hash_words(mesh->content_hash, &vertex_count, 1u);
	rt_store_hash_words(mesh->content_hash, indices, triangle_count * 3u);
	for (index = 0; index < triangle_count; index++)
	{
		uint16_t m = (uint16_t)((mat_words[index >> 1] >> ((index & 1u) * 16u)) & 0xFFFFu);
		uint32_t ord;

		if (m >= XGPU_WORLD_RT_MATERIALS)
			m = 0;
		if (!ordinal[m])
		{
			ordinal[m] = (uint16_t)(touched_count + 1u);
			touched[touched_count++] = m;
		}
		ord = (uint32_t)(ordinal[m] - 1u);
		rt_store_hash_words(mesh->content_hash, &ord, 1u);
	}
	for (index = 0; index < touched_count; index++)
		ordinal[touched[index]] = 0;
	rt_store_hash_words(mesh->content_hash, positions, vertex_count * 3u);
	for (index = 0; index < vertex_count; index++)
		rt_store_hash_words(mesh->content_hash, attributes + index * 6u, 2u);
	mesh->content_hash_valid = 1;
}

void xgpu_vulkan_rt_store_glow_draw_hash(uint32_t mesh_id, uint32_t triangle, uint32_t glows_at, uint32_t glow_count,
	uint32_t material, uint64_t hash[2], uint64_t (*slot_hash)(uint32_t));
void xgpu_vulkan_rt_store_glow_draw_hash(uint32_t mesh_id, uint32_t triangle, uint32_t glows_at, uint32_t glow_count,
	uint32_t material, uint64_t hash[2], uint64_t (*slot_hash)(uint32_t))
{
	uint32_t g, found = 0;

	if (!rt.ready || !rt.hit_words)
		return;
	if (mesh_id < XGPU_STREAM_WORLD_AO_MESHES && rt.meshes[mesh_id])
	{
		rt_mesh_content_hash(mesh_id, rt.meshes[mesh_id]);
		rt_store_hash_u64(hash, rt.meshes[mesh_id]->content_hash[0]);
		rt_store_hash_u64(hash, rt.meshes[mesh_id]->content_hash[1]);
	}
	rt_store_hash_words(hash, &triangle, 1u);
	if (glow_count > 64u)
		glow_count = 64u;
	for (g = 0; g < glow_count; g++)
	{
		uint32_t at = glows_at + g * XGPU_WORLD_RT_GLOW_WORDS;

		if (at + XGPU_WORLD_RT_GLOW_WORDS > rt.hit_capacity)
			break;
		if (rt.hit_words[at + 1u] == material)
		{
			struct xgpu_world_rt_glow glow;

			memcpy(&glow, rt.hit_words + at, sizeof(glow));
			rt_store_hash_glow_canonical(hash, &glow, slot_hash);
			found = 1;
			break;
		}
	}
	rt_store_hash_words(hash, &found, 1u);
}

int xgpu_vulkan_rt_store_object_glow_key(uint32_t mesh_id, uint32_t material, uint32_t built_id, uint32_t glows_at,
	uint32_t glow_count, const uint64_t shader_hash[2], uint64_t (*slot_hash)(uint32_t), uint64_t app_key[2]);
int xgpu_vulkan_rt_store_object_glow_key(uint32_t mesh_id, uint32_t material, uint32_t built_id, uint32_t glows_at,
	uint32_t glow_count, const uint64_t shader_hash[2], uint64_t (*slot_hash)(uint32_t), uint64_t app_key[2])
{
	uint32_t kind = glows_at != 0xFFFFFFFFu ? 1u : 0u;
	struct rt_mesh *mesh;

	app_key[0] = 0xcbf29ce484222325ull;
	app_key[1] = 0x84222325cbf29ce4ull;
	if (!rt.ready || !rt.hit_words || mesh_id >= XGPU_STREAM_WORLD_AO_MESHES || !(mesh = rt.meshes[mesh_id]) ||
		!mesh->indexed || material >= XGPU_WORLD_RT_MATERIALS)
		return 0;
	rt_mesh_content_hash(mesh_id, mesh);
	rt_store_hash_u64(app_key, shader_hash[0]);
	rt_store_hash_u64(app_key, shader_hash[1]);
	rt_store_hash_words(app_key, &kind, 1u);
	rt_store_hash_u64(app_key, mesh->content_hash[0]);
	rt_store_hash_u64(app_key, mesh->content_hash[1]);
	if (!kind)
	{
		const uint32_t *words = rt.hit_words + RT_HIT_MATERIAL + material * 16u;
		uint32_t colours[2] = { 0u, 0xFFFFFFFFu };
		uint32_t map, instances_at = rt.current >= 0 ? rt.instances_at : 0u;

		rt_store_hash_words(app_key, words + 2u, 2u);
		rt_store_hash_words(app_key, words + 5u, 2u);
		rt_store_hash_words(app_key, words + 15u, 1u);
		words = rt.hit_words + RT_HIT_EVAL + material * 32u;
		/* (skip word 0: load-order index, and words 2..9: raw texture slot IDs) */
		rt_store_hash_words(app_key, words + 1u, 1u);
		rt_store_hash_words(app_key, words + 10u, 22u);
		for (map = 0; map < 3u; map++)
			rt_store_hash_u64(app_key, slot_hash ? slot_hash(rt.eval_slots[material][map]) : 0ull);
		if (instances_at && built_id < SCENE_INSTANCES_MOST &&
			instances_at + 2u * built_id + 1u < rt.hit_capacity)
		{
			uint32_t first = rt.hit_words[instances_at + 2u * built_id];
			uint32_t cnt = rt.hit_words[instances_at + 2u * built_id + 1u];
			uint32_t k;

			for (k = 0; k < cnt; k++)
			{
				uint32_t entry = instances_at + 2u * SCENE_INSTANCES_MOST + 3u * (first + k);

				if (entry + 2u >= rt.hit_capacity)
					break;
				if (rt.hit_words[entry] == material)
				{
					colours[0] = rt.hit_words[entry + 1u];
					colours[1] = rt.hit_words[entry + 2u];
					break;
				}
			}
		}
		rt_store_hash_words(app_key, colours, 2u);
	}
	else
	{
		uint32_t g, found = 0;

		if (glow_count > 64u)
			glow_count = 64u;
		for (g = 0; g < glow_count; g++)
		{
			uint32_t at = glows_at + g * XGPU_WORLD_RT_GLOW_WORDS;

			if (at + XGPU_WORLD_RT_GLOW_WORDS > rt.hit_capacity)
				break;
			if (rt.hit_words[at + 1u] == material)
			{
				struct xgpu_world_rt_glow glow;

				memcpy(&glow, rt.hit_words + at, sizeof(glow));
				rt_store_hash_glow_canonical(app_key, &glow, slot_hash);
				found = 1;
				break;
			}
		}
		rt_store_hash_words(app_key, &found, 1u);
	}
	return 1;
}


/* the emitters' list's slots' words this frame (xgpu_vulkan_rt_emitter_slots_at's,
rt.emitter_slot_count of them, RT_EMITTER_SLOT_WORDS each) */
static void rt_emitter_slot_words(uint32_t *words)
{
	uint32_t index;

	/* (each slot's instance this frame: its transform and its built id;
	RT_NOT_BUILT where it is not built, which lights nothing) */
	for (index = 0; index < rt.emitter_slot_count; index++)
	{
		memset(words + index * RT_EMITTER_SLOT_WORDS, 0, RT_EMITTER_SLOT_WORDS * 4u);
		words[index * RT_EMITTER_SLOT_WORDS + 12u] = RT_NOT_BUILT;
		words[index * RT_EMITTER_SLOT_WORDS + 13u] = RT_NOT_BUILT;
	}
	for (index = 0; index < rt.given_count; index++)
	{
		const struct xgpu_world_ao_instance *given = &rt.given[index];
		int slot;

		if (given->kind == XGPU_WORLD_AO_INSTANCE_STRUCTURE || !rt_emitters_mesh(given) ||
			(slot = rt_emitter_slot(given)) < 0)
			continue;
		memcpy(words + (uint32_t)slot * RT_EMITTER_SLOT_WORDS, given->transform, sizeof(given->transform));
		words[(uint32_t)slot * RT_EMITTER_SLOT_WORDS + 12u] = rt.built_of[index];
		/* (a GLOW instance's: its glows' first word and count, none: no light) */
		if (given->kind == XGPU_WORLD_AO_INSTANCE_GLOW)
		{
			words[(uint32_t)slot * RT_EMITTER_SLOT_WORDS + 14u] = RT_HIT_GLOWS + rt.glow_copy * RT_GLOW_COPY +
				(uint32_t)rt.glow_first[index] * XGPU_WORLD_RT_GLOW_WORDS;
			words[(uint32_t)slot * RT_EMITTER_SLOT_WORDS + 15u] = rt.glow_count[index];
		}
		/* (a skinned one's: its positions' word in the skinning's output,
		its instance's space; not yet skinned, not built: no light) */
		if (rt.meshes[given->mesh]->skinned)
		{
			const struct rt_skinned *object = rt_skinned_find(given->pad);

			if (object && object->mesh == given->mesh && object->built && object->out_at != RT_NO_OUT &&
				rt.outs[rt.outs_parity].buffer)
				words[(uint32_t)slot * RT_EMITTER_SLOT_WORDS + 13u] = object->out_at;
			else
				words[(uint32_t)slot * RT_EMITTER_SLOT_WORDS + 12u] = RT_NOT_BUILT;
		}
	}
}

static uint32_t rt_glow_rigid_hash(uint32_t owner, const float transform[3][4])
{
	uint32_t words[12], h = owner * 0x9e3779b1u ^ 0x85ebca6bu;
	int i;

	memcpy(words, transform, sizeof(words));
	for (i = 0; i < 12; i++)
		h = (h ^ words[i]) * 0x9e3779b1u;
	h ^= h >> 16;
	h *= 0x7feb352du;
	h ^= h >> 15;
	return h;
}

static uint32_t rt_glow_skinned_hash(uint32_t owner, uint32_t fact0)
{
	uint32_t h = owner * 0x9e3779b1u ^ fact0 * 0x85ebca6bu;

	h ^= h >> 16;
	h *= 0x7feb352du;
	h ^= h >> 15;
	return h;
}

void xgpu_vulkan_rt_set_eye(const float eye[3])
{
	if (!eye || !isfinite(eye[0]) || !isfinite(eye[1]) || !isfinite(eye[2]))
		return;
	rt.eye[0] = eye[0];
	rt.eye[1] = eye[1];
	rt.eye[2] = eye[2];
	rt.eye_valid = 1;
}

void xgpu_vulkan_rt_set_camera(const float camera[4][4])
{
	float rr, dd, aa, off_x, off_y, ax[3], rx_len, ry_len, ax_len;
	int k;

	if (!camera)
		return;
	xgpu_vulkan_rt_set_eye(camera[0]);
	for (k = 0; k < 4; k++)
	{
		if (!isfinite(camera[k][0]) || !isfinite(camera[k][1]) || !isfinite(camera[k][2]))
			return;
	}
	rr = camera[2][0] * camera[2][0] + camera[2][1] * camera[2][1] + camera[2][2] * camera[2][2];
	dd = camera[3][0] * camera[3][0] + camera[3][1] * camera[3][1] + camera[3][2] * camera[3][2];
	if (!(rr > 1.0e-12f) || !(dd > 1.0e-12f))
		return;
	off_x = (camera[1][0] * camera[2][0] + camera[1][1] * camera[2][1] + camera[1][2] * camera[2][2]) / rr;
	off_y = (camera[1][0] * camera[3][0] + camera[1][1] * camera[3][1] + camera[1][2] * camera[3][2]) / dd;
	for (k = 0; k < 3; k++)
		ax[k] = camera[1][k] - off_x * camera[2][k] - off_y * camera[3][k];
	aa = ax[0] * ax[0] + ax[1] * ax[1] + ax[2] * ax[2];
	if (!(aa > 1.0e-12f))
		return;
	ax_len = sqrtf(aa);
	rx_len = sqrtf(rr);
	ry_len = sqrtf(dd);
	for (k = 0; k < 3; k++)
	{
		rt.cam_eye[k] = camera[0][k];
		rt.cam_fwd[k] = ax[k] / ax_len;
		rt.cam_rx[k] = camera[2][k] / rx_len;
		rt.cam_ry[k] = camera[3][k] / ry_len;
	}
	rt.cam_tan_x = (rx_len / ax_len) * 1.15f;
	rt.cam_tan_y = (ry_len / ax_len) * 1.15f;
	rt.cam_off_x = off_x * (rx_len / ax_len);
	rt.cam_off_y = off_y * (ry_len / ax_len);
	rt.cam_sec_x = sqrtf(1.0f + rt.cam_tan_x * rt.cam_tan_x);
	rt.cam_sec_y = sqrtf(1.0f + rt.cam_tan_y * rt.cam_tan_y);
	rt.camera_valid = 1;
}

static int rt_object_in_frustum(const struct rt_mesh *mesh, const float transform[3][4])
{
	float world_c[3], w[3], z, x, y, r, s0, s1, s2, smax, z_pos;
	int k;

	if (!rt.camera_valid)
		return 1;
	for (k = 0; k < 3; k++)
	{
		world_c[k] = transform[k][0] * mesh->centre[0] + transform[k][1] * mesh->centre[1] +
			transform[k][2] * mesh->centre[2] + transform[k][3];
		w[k] = world_c[k] - rt.cam_eye[k];
	}
	s0 = transform[0][0] * transform[0][0] + transform[1][0] * transform[1][0] + transform[2][0] * transform[2][0];
	s1 = transform[0][1] * transform[0][1] + transform[1][1] * transform[1][1] + transform[2][1] * transform[2][1];
	s2 = transform[0][2] * transform[0][2] + transform[1][2] * transform[1][2] + transform[2][2] * transform[2][2];
	smax = s0 > s1 ? (s0 > s2 ? s0 : s2) : (s1 > s2 ? s1 : s2);
	/* (generous 1.5x radius margin + 0.5 WU slack for animated limbs) */
	r = mesh->radius * sqrtf(smax > 1.0f ? smax : 1.0f) * 1.5f + 0.5f;
	z = w[0] * rt.cam_fwd[0] + w[1] * rt.cam_fwd[1] + w[2] * rt.cam_fwd[2];
	if (z < -r)
		return 0;
	z_pos = z > 0.0f ? z : 0.0f;
	x = (w[0] * rt.cam_rx[0] + w[1] * rt.cam_rx[1] + w[2] * rt.cam_rx[2]) - rt.cam_off_x * z_pos;
	if (fabsf(x) > z_pos * rt.cam_tan_x + r * rt.cam_sec_x)
		return 0;
	y = (w[0] * rt.cam_ry[0] + w[1] * rt.cam_ry[1] + w[2] * rt.cam_ry[2]) - rt.cam_off_y * z_pos;
	if (fabsf(y) > z_pos * rt.cam_tan_y + r * rt.cam_sec_y)
		return 0;
	return 1;
}

int xgpu_vulkan_rt_glowing(const float eye[3], uint32_t (*jobs)[XGPU_VULKAN_RT_GLOW_JOB_WORDS], int most)
{
	static float distances[XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM];
	static uint32_t *rigid_ht, *skinned_ht;
	static uint32_t ht_alloc;
	uint32_t ht_cap = 0, ht_mask = 0;
	int ht_built = 0, ht_ok = 0;
	uint32_t index;
	int count = 0, k;

	uint32_t still_count;

	xgpu_vulkan_rt_set_eye(eye);
	if (!rt.ready || !rt.hit_words || most <= 0)
		return 0;
	still_count = rt_glows_baked_count ? rt_glow_stills() : 0u;
	for (index = 0; index < rt.given_count; index++)
	{
		const struct xgpu_world_ao_instance *given = &rt.given[index];
		const struct rt_mesh *mesh;
		uint32_t job[XGPU_VULKAN_RT_GLOW_JOB_WORDS], first, number, entry;
		float d2 = 0.0f;

		/* (a rigid object's, a held weapon's or the body seen from in first
		person, one casting no shadow, or a GLOW instance, built this frame;
		not a light fixture lit live, whose light is its own (rt_emitters_mesh's
		rule); not a skinned one, whose corners are the skinning's output, nor
		the first-person weapon, which is its view's alone: its object, held,
		is in the world too) */
		if (given->kind != XGPU_WORLD_AO_INSTANCE_OBJECT && given->kind != XGPU_WORLD_AO_INSTANCE_PLAYER &&
			given->kind != XGPU_WORLD_AO_INSTANCE_SHADOWLESS && given->kind != XGPU_WORLD_AO_INSTANCE_GLOW)
			continue;
		if (given->mesh >= XGPU_STREAM_WORLD_AO_MESHES || !(mesh = rt.meshes[given->mesh]) || !mesh->indexed ||
			mesh->skinned || rt.built_of[index] == RT_NOT_BUILT)
			continue;
		if (given->kind != XGPU_WORLD_AO_INSTANCE_GLOW && (given->pad & XGPU_WORLD_AO_INSTANCE_OWN_LIGHT))
			continue;
		/* (not the structure's own glows: lt2's bake lights them, still) */
		if (given->kind == XGPU_WORLD_AO_INSTANCE_GLOW && (given->pad & XGPU_WORLD_AO_INSTANCE_STILL_GLOW))
			continue;
		/* (a still object's whose glow the bake holds: the bake's light,
		xgpu_vulkan_rt_store_object_glows; one demoted is lane D's at once) */
		if (rt_glows_baked_count && rt.facts_known && rt.facts[index][0] != 0xFFFFFFFFu &&
			rt_glow_u32_in(rt_glows_baked, rt_glows_baked_count, rt.facts[index][0]) &&
			rt_glow_still_instance(index, rt_glow_still_objects, still_count))
			continue;
		memset(job, 0, sizeof(job));
		memcpy(job, given->transform, sizeof(given->transform));
		job[12] = given->mesh;
		job[13] = given->owner;
		job[14] = rt.built_of[index];
		for (k = 0; k < 3; k++)
			d2 += (given->transform[k][3] - eye[k]) * (given->transform[k][3] - eye[k]);
		job[18] = 0xFFFFFFFFu;
		job[19] = (given->kind == XGPU_WORLD_AO_INSTANCE_PLAYER || given->owner >= 0xFFFFF0u) ? 0x80000000u : 0u;
		if (given->kind == XGPU_WORLD_AO_INSTANCE_GLOW)
		{
			uint32_t other;

			if (!rt.glow_count[index])
				continue;
			job[15] = XGPU_VULKAN_RT_GLOW_ALL;
			/* Lazily build O(1) carrier lookup hash tables on the first GLOW
			instance of the frame so carrier resolution is O(N) total instead of O(N^2). */
			if (!ht_built)
			{
				ht_built = 1;
				ht_cap = 256u;
				while (ht_cap < rt.given_count * 2u)
					ht_cap *= 2u;
				if (ht_cap > ht_alloc)
				{
					uint32_t *new_rigid = malloc(ht_cap * sizeof(uint32_t));
					uint32_t *new_skinned = malloc(ht_cap * sizeof(uint32_t));

					if (new_rigid && new_skinned)
					{
						free(rigid_ht);
						free(skinned_ht);
						rigid_ht = new_rigid;
						skinned_ht = new_skinned;
						ht_alloc = ht_cap;
					}
					else
					{
						free(new_rigid);
						free(new_skinned);
					}
				}
				if (rigid_ht && skinned_ht && ht_cap <= ht_alloc)
				{
					ht_mask = ht_cap - 1u;
					memset(rigid_ht, 0, ht_cap * sizeof(uint32_t));
					memset(skinned_ht, 0, ht_cap * sizeof(uint32_t));
					for (other = 0; other < rt.given_count; other++)
					{
						const struct xgpu_world_ao_instance *part = &rt.given[other];
						const struct rt_mesh *pmesh;

						if (rt.built_of[other] == RT_NOT_BUILT || part->mesh >= XGPU_STREAM_WORLD_AO_MESHES ||
							!(pmesh = rt.meshes[part->mesh]) ||
							(part->kind != XGPU_WORLD_AO_INSTANCE_OBJECT &&
								part->kind != XGPU_WORLD_AO_INSTANCE_PLAYER &&
								part->kind != XGPU_WORLD_AO_INSTANCE_SHADOWLESS))
							continue;
						if (!pmesh->skinned)
						{
							uint32_t slot = rt_glow_rigid_hash(part->owner, part->transform) & ht_mask;

							while (rigid_ht[slot])
							{
								const struct xgpu_world_ao_instance *cur = &rt.given[rigid_ht[slot] - 1u];

								if (cur->owner == part->owner &&
									!memcmp(cur->transform, part->transform, sizeof(part->transform)))
									break;
								slot = (slot + 1u) & ht_mask;
							}
							if (!rigid_ht[slot])
								rigid_ht[slot] = other + 1u;
						}
						else if (rt.facts_known && rt.facts[other][0] != 0xFFFFFFFFu)
						{
							uint32_t fact0 = rt.facts[other][0];
							uint32_t slot = rt_glow_skinned_hash(part->owner, fact0) & ht_mask;

							while (skinned_ht[slot])
							{
								uint32_t cur_idx = skinned_ht[slot] - 1u;

								if (rt.given[cur_idx].owner == part->owner && rt.facts[cur_idx][0] == fact0)
									break;
								slot = (slot + 1u) & ht_mask;
							}
							if (!skinned_ht[slot])
								skinned_ht[slot] = other + 1u;
						}
					}
					ht_ok = 1;
				}
			}
			/* (its carrier: its object's rigid instance a ray meets on the
			node it rides, the same owner's at the same transform, the part
			its glow is drawn on; a needler's crystals' its gun's. Never a
			skinned model's one instance, which is all of the object at its
			first node: the Shade's ring rides that node, and its light's
			rays passed the whole Shade, its lowered pod and its legs, so a
			ring hidden in an empty Shade lit the legs and the pod's top
			cyan from inside) */
			if (ht_ok)
			{
				uint32_t slot = rt_glow_rigid_hash(given->owner, given->transform) & ht_mask;

				while (rigid_ht[slot])
				{
					uint32_t cur_idx = rigid_ht[slot] - 1u;
					const struct xgpu_world_ao_instance *part = &rt.given[cur_idx];

					if (part->owner == given->owner &&
						!memcmp(part->transform, given->transform, sizeof(given->transform)))
					{
						job[18] = rt.built_of[cur_idx];
						if (part->kind == XGPU_WORLD_AO_INSTANCE_PLAYER)
							job[19] |= 0x80000000u;
						break;
					}
					slot = (slot + 1u) & ht_mask;
				}
			}
			else
			{
				for (other = 0; other < rt.given_count; other++)
				{
					const struct xgpu_world_ao_instance *part = &rt.given[other];

					if (part->owner == given->owner && part != given && rt.built_of[other] != RT_NOT_BUILT &&
						part->mesh < XGPU_STREAM_WORLD_AO_MESHES && rt.meshes[part->mesh] &&
						!rt.meshes[part->mesh]->skinned &&
						(part->kind == XGPU_WORLD_AO_INSTANCE_OBJECT || part->kind == XGPU_WORLD_AO_INSTANCE_PLAYER ||
							part->kind == XGPU_WORLD_AO_INSTANCE_SHADOWLESS) &&
						!memcmp(part->transform, given->transform, sizeof(given->transform)))
					{
						job[18] = rt.built_of[other];
						if (part->kind == XGPU_WORLD_AO_INSTANCE_PLAYER)
							job[19] |= 0x80000000u;
						break;
					}
				}
			}
			/* (a held weapon whose own mesh is skinned: its SCENE_INSTANCE_OBJECT
			differs from its owner (its holder), so resolving its own skinned
			instance by object ID lets its glow rays pass the weapon itself
			without ever skipping a skinned body or vehicle like the Shade) */
			if (job[18] == 0xFFFFFFFFu && rt.facts_known && rt.facts[index][0] != 0xFFFFFFFFu &&
				((rt.facts[index][0] & 0xFFFFu) + 1u) != given->owner)
			{
				if (ht_ok)
				{
					uint32_t fact0 = rt.facts[index][0];
					uint32_t slot = rt_glow_skinned_hash(given->owner, fact0) & ht_mask;

					while (skinned_ht[slot])
					{
						uint32_t cur_idx = skinned_ht[slot] - 1u;

						if (rt.given[cur_idx].owner == given->owner && rt.facts[cur_idx][0] == fact0)
						{
							job[18] = rt.built_of[cur_idx];
							if (rt.given[cur_idx].kind == XGPU_WORLD_AO_INSTANCE_PLAYER)
								job[19] |= 0x80000000u;
							break;
						}
						slot = (slot + 1u) & ht_mask;
					}
				}
				else
				{
					for (other = 0; other < rt.given_count; other++)
					{
						const struct xgpu_world_ao_instance *part = &rt.given[other];

						if (part->owner == given->owner && part != given && rt.built_of[other] != RT_NOT_BUILT &&
							part->mesh < XGPU_STREAM_WORLD_AO_MESHES && rt.meshes[part->mesh] &&
							rt.meshes[part->mesh]->skinned &&
							(part->kind == XGPU_WORLD_AO_INSTANCE_OBJECT || part->kind == XGPU_WORLD_AO_INSTANCE_PLAYER ||
								part->kind == XGPU_WORLD_AO_INSTANCE_SHADOWLESS) &&
							rt.facts[other][0] == rt.facts[index][0])
						{
							job[18] = rt.built_of[other];
							if (part->kind == XGPU_WORLD_AO_INSTANCE_PLAYER)
								job[19] |= 0x80000000u;
							break;
						}
					}
				}
			}
			job[16] = RT_HIT_GLOWS + rt.glow_copy * RT_GLOW_COPY + (uint32_t)rt.glow_first[index] * XGPU_WORLD_RT_GLOW_WORDS;
			job[17] = rt.glow_count[index];
			job[19] = (job[19] & 0x80000000u) | (rt.glow_material[index] & 0x7FFFFFFFu);
			first = number = 0;
		}
		else
		{
			if (!rt.colours || rt.colour_count < rt.given_count * 2u)
				continue;
			first = rt.colours[2u * index];
			number = rt.colours[2u * index + 1u];
		}
		for (entry = 0; entry <= number; entry++)
		{
			int at = count, worst = -1;

			if (given->kind != XGPU_WORLD_AO_INSTANCE_GLOW)
			{
				uint32_t word = rt.given_count * 2u + 3u * (first + entry);

				if (entry == number || word + 2u >= rt.colour_count || !rt_emitter_glows(index, rt.colours[word]))
					continue;
				job[15] = rt.colours[word];
			}
			else if (entry > 0)
				break;
			/* (past the most: in the place of the farthest, where this is nearer) */
			if (count == most)
			{
				for (k = 0; k < count; k++)
					if (worst < 0 || distances[k] > distances[worst])
						worst = k;
				if (worst < 0 || distances[worst] <= d2)
					continue;
				at = worst;
			}
			else
				count++;
			memcpy(jobs[at], job, sizeof(job));
			distances[at] = d2;
		}
	}
	return count;
}

uint32_t xgpu_vulkan_rt_emitter_slots_at(void)
{
	static uint32_t words[RT_EMITTER_SLOTS * RT_EMITTER_SLOT_WORDS];
	uint32_t list, listed, block;

	if (!xgpu_vulkan_rt_emitters(&list, &listed) || rt.current < 0 || !rt.emitter_slot_count)
		return 0;
	block = RT_HIT_EMITTER_SLOTS + (uint32_t)rt.current * RT_EMITTER_SLOTS * RT_EMITTER_SLOT_WORDS;
	rt_emitter_slot_words(words);
	rt_hit_write(block, words, rt.emitter_slot_count * RT_EMITTER_SLOT_WORDS);
	return block;
}

VkDescriptorSetLayout xgpu_vulkan_rt_hit_layout(void)
{
	return rt.ready ? rt.hit_layout : VK_NULL_HANDLE;
}

static void rt_sort_u16(uint16_t *values, uint32_t count)
{
	uint32_t i;

	for (i = 1; i < count; i++)
	{
		uint16_t key = values[i];
		uint32_t j = i;

		while (j > 0 && values[j - 1u] > key)
		{
			values[j] = values[j - 1u];
			j--;
		}
		values[j] = key;
	}
}

static void rt_hit_set_bindless_seed(VkImageView stand_in, VkImageView cube_stand_in)
{
	VkDescriptorImageInfo images[RT_TEXTURE_SLOTS], gels[XGPU_VULKAN_RT_GELS];
	VkWriteDescriptorSet writes[RT_BINDLESS_SETS * 2u];
	uint32_t slot, which;

	if (!rt.update_after_bind || rt.hit_bindless_seeded || !rt.hit_pool || !stand_in || !cube_stand_in ||
		!rt.sampler || !rt.gel_sampler)
		return;
	for (slot = 0; slot < RT_TEXTURE_SLOTS; slot++)
	{
		images[slot].sampler = rt.sampler;
		images[slot].imageView = rt_slot_stand_in_view(slot, stand_in);
		images[slot].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	}
	for (slot = 0; slot < XGPU_VULKAN_RT_GELS; slot++)
	{
		gels[slot].sampler = rt.gel_sampler;
		gels[slot].imageView = cube_stand_in;
		gels[slot].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	}
	memset(writes, 0, sizeof(writes));
	for (which = 0; which < RT_BINDLESS_SETS; which++)
	{
		writes[which * 2u].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[which * 2u].dstSet = rt.hit_sets[which];
		writes[which * 2u].dstBinding = 1;
		writes[which * 2u].descriptorCount = RT_TEXTURE_SLOTS;
		writes[which * 2u].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		writes[which * 2u].pImageInfo = images;
		writes[which * 2u + 1u].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[which * 2u + 1u].dstSet = rt.hit_sets[which];
		writes[which * 2u + 1u].dstBinding = 4;
		writes[which * 2u + 1u].descriptorCount = XGPU_VULKAN_RT_GELS;
		writes[which * 2u + 1u].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		writes[which * 2u + 1u].pImageInfo = gels;
	}
	rt.update_sets(rt.device, RT_BINDLESS_SETS * 2u, writes, 0, NULL);
	rt.hit_bindless_seeded = 1;
}

static void rt_hit_set_bindless_sync_all(VkDescriptorSet dst, VkBuffer table_buf, VkBuffer skinned_buf,
	VkBuffer skinned_prev_buf, VkImageView stand_in, VkImageView cube_stand_in, int write_ssbos)
{
	VkDescriptorBufferInfo table, skinned, skinned_prev;
	VkDescriptorImageInfo images[RT_TEXTURE_SLOTS], gels[XGPU_VULKAN_RT_GELS];
	VkWriteDescriptorSet writes[5];
	uint32_t slot, count = 0;

	memset(writes, 0, sizeof(writes));
	if (write_ssbos)
	{
		memset(&table, 0, sizeof(table));
		table.buffer = table_buf;
		table.range = VK_WHOLE_SIZE;
		writes[count].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[count].dstSet = dst;
		writes[count].dstBinding = 0;
		writes[count].descriptorCount = 1;
		writes[count].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		writes[count].pBufferInfo = &table;
		count++;

		memset(&skinned, 0, sizeof(skinned));
		skinned.buffer = skinned_buf;
		skinned.range = VK_WHOLE_SIZE;
		writes[count].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[count].dstSet = dst;
		writes[count].dstBinding = 2;
		writes[count].descriptorCount = 1;
		writes[count].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		writes[count].pBufferInfo = &skinned;
		count++;

		memset(&skinned_prev, 0, sizeof(skinned_prev));
		skinned_prev.buffer = skinned_prev_buf;
		skinned_prev.range = VK_WHOLE_SIZE;
		writes[count].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[count].dstSet = dst;
		writes[count].dstBinding = 3;
		writes[count].descriptorCount = 1;
		writes[count].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		writes[count].pBufferInfo = &skinned_prev;
		count++;
	}
	for (slot = 0; slot < RT_TEXTURE_SLOTS; slot++)
	{
		images[slot].sampler = rt.sampler;
		images[slot].imageView = rt.texture_views[slot] ? rt.texture_views[slot] : rt_slot_stand_in_view(slot, stand_in);
		images[slot].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	}
	writes[count].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	writes[count].dstSet = dst;
	writes[count].dstBinding = 1;
	writes[count].descriptorCount = RT_TEXTURE_SLOTS;
	writes[count].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	writes[count].pImageInfo = images;
	count++;

	for (slot = 0; slot < XGPU_VULKAN_RT_GELS; slot++)
	{
		gels[slot].sampler = rt.gel_sampler;
		gels[slot].imageView = slot && rt.cube_views[slot] ? rt.cube_views[slot] : cube_stand_in;
		gels[slot].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	}
	writes[count].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	writes[count].dstSet = dst;
	writes[count].dstBinding = 4;
	writes[count].descriptorCount = XGPU_VULKAN_RT_GELS;
	writes[count].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	writes[count].pImageInfo = gels;
	count++;

	rt.update_sets(rt.device, count, writes, 0, NULL);
	rt.hit_bindless_sync_all = 0;
	rt_bindless_dirty_clear();
}

static void rt_hit_set_bindless_flush_dirty(VkDescriptorSet dst, VkImageView stand_in, VkImageView cube_stand_in)
{
	VkDescriptorImageInfo images[RT_TEXTURE_SLOTS], gels[XGPU_VULKAN_RT_GELS];
	VkWriteDescriptorSet writes[(RT_TEXTURE_SLOTS + 1u) / 2u + (XGPU_VULKAN_RT_GELS + 1u) / 2u];
	uint32_t write_count = 0, tex_writes_start, gel_writes_start, i, slot;

	if (rt.dirty_tex_count > 64u)
	{
		uint32_t n = 0;

		for (slot = 0; slot < RT_TEXTURE_SLOTS; slot++)
		{
			if (rt.tex_dirty[slot])
				rt.dirty_tex_slots[n++] = (uint16_t)slot;
		}
		rt.dirty_tex_count = n;
	}
	else if (rt.dirty_tex_count > 1u)
		rt_sort_u16(rt.dirty_tex_slots, rt.dirty_tex_count);

	if (rt.dirty_gel_count > 64u)
	{
		uint32_t n = 0;

		for (slot = 0; slot < XGPU_VULKAN_RT_GELS; slot++)
		{
			if (rt.gel_dirty[slot])
				rt.dirty_gel_slots[n++] = (uint16_t)slot;
		}
		rt.dirty_gel_count = n;
	}
	else if (rt.dirty_gel_count > 1u)
		rt_sort_u16(rt.dirty_gel_slots, rt.dirty_gel_count);

	tex_writes_start = write_count;
	for (i = 0; i < rt.dirty_tex_count; i++)
	{
		uint32_t s = rt.dirty_tex_slots[i];

		images[i].sampler = rt.sampler;
		images[i].imageView = rt.texture_views[s] ? rt.texture_views[s] : rt_slot_stand_in_view(s, stand_in);
		images[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		if (write_count > tex_writes_start &&
			writes[write_count - 1u].dstArrayElement + writes[write_count - 1u].descriptorCount == s)
		{
			writes[write_count - 1u].descriptorCount++;
		}
		else
		{
			VkWriteDescriptorSet *w = &writes[write_count++];

			memset(w, 0, sizeof(*w));
			w->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
			w->dstSet = dst;
			w->dstBinding = 1;
			w->dstArrayElement = s;
			w->descriptorCount = 1;
			w->descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
			w->pImageInfo = &images[i];
		}
	}

	gel_writes_start = write_count;
	for (i = 0; i < rt.dirty_gel_count; i++)
	{
		uint32_t s = rt.dirty_gel_slots[i];

		gels[i].sampler = rt.gel_sampler;
		gels[i].imageView = s && rt.cube_views[s] ? rt.cube_views[s] : cube_stand_in;
		gels[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		if (write_count > gel_writes_start &&
			writes[write_count - 1u].dstArrayElement + writes[write_count - 1u].descriptorCount == s)
		{
			writes[write_count - 1u].descriptorCount++;
		}
		else
		{
			VkWriteDescriptorSet *w = &writes[write_count++];

			memset(w, 0, sizeof(*w));
			w->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
			w->dstSet = dst;
			w->dstBinding = 4;
			w->dstArrayElement = s;
			w->descriptorCount = 1;
			w->descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
			w->pImageInfo = &gels[i];
		}
	}

	if (write_count)
		rt.update_sets(rt.device, write_count, writes, 0, NULL);
	rt_bindless_dirty_clear();
}

static VkDescriptorSet rt_hit_set_bindless(uint64_t serial, VkImageView stand_in, VkImageView cube_stand_in)
{
	uint32_t p = rt.outs_parity, prev_p = p ^ 1u;
	VkBuffer table_buf = rt.hit_buffer.buffer;
	VkDeviceSize table_size = rt.hit_buffer.size;
	VkBuffer skinned_buf = rt.outs[p].buffer ? rt.outs[p].buffer : rt.skin_stand_in.buffer;
	VkDeviceSize skinned_size = rt.outs[p].buffer ? rt.outs[p].size : rt.skin_stand_in.size;
	VkBuffer skinned_prev_buf = rt.outs[prev_p].buffer ? rt.outs[prev_p].buffer : rt.skin_stand_in.buffer;
	VkDeviceSize skinned_prev_size = rt.outs[prev_p].buffer ? rt.outs[prev_p].size : rt.skin_stand_in.size;
	int cached;
	int ssbo_changed;

	if (!rt.hit_bindless_seeded)
		rt_hit_set_bindless_seed(stand_in, cube_stand_in);

	cached = rt.hit_parity_set[p];
	ssbo_changed = cached < 0 || rt.hit_set_ssbo_gen[cached] != rt.hit_ssbo_generation ||
		table_buf != rt.hit_set_table[cached] || table_size != rt.hit_set_table_size[cached] ||
		skinned_buf != rt.hit_set_skinned[cached] || skinned_size != rt.hit_set_skinned_size[cached] ||
		skinned_prev_buf != rt.hit_set_skinned_prev[cached] || skinned_prev_size != rt.hit_set_skinned_prev_size[cached];
	if (!ssbo_changed)
	{
		int tex_stale = rt.hit_set_tex_gen[cached] != rt.hit_tex_generation;
		int needs_update = tex_stale || rt.hit_bindless_sync_all || rt.dirty_tex_count || rt.dirty_gel_count;

		if (!needs_update)
		{
			rt.hit_set_versions[cached] = rt.hit_version;
			rt.hit_set_used[cached] = serial;
			rt.hit_current = cached;
			return rt.hit_sets[cached];
		}
		if (rt.hit_set_used[cached] < serial && rt.hit_set_used[cached] <= xgpu_vulkan_completed())
		{
			if (rt.hit_bindless_sync_all || tex_stale)
				rt_hit_set_bindless_sync_all(rt.hit_sets[cached], table_buf, skinned_buf,
					skinned_prev_buf, stand_in, cube_stand_in, 0);
			else
				rt_hit_set_bindless_flush_dirty(rt.hit_sets[cached], stand_in, cube_stand_in);
			rt.hit_set_tex_gen[cached] = rt.hit_tex_generation;
			rt.hit_set_versions[cached] = rt.hit_version;
			rt.hit_set_used[cached] = serial;
			rt.hit_current = cached;
			return rt.hit_sets[cached];
		}
	}
	/* (SSBO handle/size changed, initial bind, or texture/gel slots changed while
	cached set is still in flight: rotate to a spare completed set so in-flight
	GPU warps never read a mutated descriptor table) */
	{
		uint64_t done = xgpu_vulkan_completed();
		uint32_t which;

		for (which = 0; which < RT_BINDLESS_SETS; which++)
		{
			if ((int)which != cached && (int)which != rt.hit_parity_set[prev_p] &&
				rt.hit_set_used[which] < serial && rt.hit_set_used[which] <= done)
				break;
		}
		if (which == RT_BINDLESS_SETS)
		{
			for (which = 0; which < RT_BINDLESS_SETS; which++)
			{
				if ((int)which != cached && rt.hit_set_used[which] < serial && rt.hit_set_used[which] <= done)
					break;
			}
		}
		if (which == RT_BINDLESS_SETS)
		{
			uint32_t oldest = RT_BINDLESS_SETS;

			for (which = 0; which < RT_BINDLESS_SETS; which++)
			{
				if ((int)which != cached && rt.hit_set_used[which] < serial &&
					(oldest == RT_BINDLESS_SETS || rt.hit_set_used[which] < rt.hit_set_used[oldest]))
					oldest = which;
			}
			if (oldest == RT_BINDLESS_SETS)
			{
				if (rt.hit_current < 0)
					return VK_NULL_HANDLE;
				rt.hit_set_used[rt.hit_current] = serial;
				return rt.hit_sets[rt.hit_current];
			}
			xgpu_vulkan_wait(rt.hit_set_used[oldest]);
			which = oldest;
		}
		rt_hit_set_bindless_sync_all(rt.hit_sets[which], table_buf, skinned_buf, skinned_prev_buf,
			stand_in, cube_stand_in, 1);
		rt.hit_set_table[which] = table_buf;
		rt.hit_set_table_size[which] = table_size;
		rt.hit_set_skinned[which] = skinned_buf;
		rt.hit_set_skinned_size[which] = skinned_size;
		rt.hit_set_skinned_prev[which] = skinned_prev_buf;
		rt.hit_set_skinned_prev_size[which] = skinned_prev_size;
		rt.hit_set_ssbo_gen[which] = rt.hit_ssbo_generation;
		rt.hit_set_tex_gen[which] = rt.hit_tex_generation;
		rt.hit_set_versions[which] = rt.hit_version;
		rt.hit_set_used[which] = serial;
		if (rt.hit_parity_set[prev_p] == (int)which)
			rt.hit_parity_set[prev_p] = -1;
		rt.hit_parity_set[p] = (int)which;
		rt.hit_current = (int)which;
		return rt.hit_sets[which];
	}
}

static VkDescriptorSet rt_hit_set_legacy(uint64_t serial, VkImageView stand_in, VkImageView cube_stand_in)
{
	uint32_t p = rt.outs_parity, prev_p = p ^ 1u;
	VkDescriptorBufferInfo table, skinned, skinned_prev;
	VkDescriptorImageInfo images[RT_TEXTURE_SLOTS], gels[XGPU_VULKAN_RT_GELS];
	/* (the buffers' and the gels' writes, then a run of changed texture
	slots each: at most every other slot) */
	VkWriteDescriptorSet writes[4 + (RT_TEXTURE_SLOTS + 1u) / 2u];
	uint64_t done, since;
	uint32_t which, slot, count;

	if (rt.hit_current >= 0 && rt.hit_set_versions[rt.hit_current] == rt.hit_version)
	{
		rt.hit_set_used[rt.hit_current] = serial;
		return rt.hit_sets[rt.hit_current];
	}
	/* (the GPU's progress asked of the driver only here, where a set is
	written: every draw that reads the hits asks for the set, and the set
	kept is its usual answer) */
	done = xgpu_vulkan_completed();
	/* (one no work not yet done reads; none: the oldest waited for, an
	earlier submission's, never a set kept as it was: the table it names
	may have grown since and the old one be let go of once the GPU is done
	with the submissions that read it, so a later one must not; the last,
	as it was, where every other is this submission's, whose table is let
	go of after it) */
	for (which = 0; which < RT_HIT_SETS; which++)
	{
		if ((int)which != rt.hit_current && rt.hit_set_used[which] < serial && rt.hit_set_used[which] <= done)
			break;
	}
	if (which == RT_HIT_SETS)
	{
		uint32_t oldest = RT_HIT_SETS;

		for (which = 0; which < RT_HIT_SETS; which++)
		{
			if ((int)which != rt.hit_current && rt.hit_set_used[which] < serial &&
				(oldest == RT_HIT_SETS || rt.hit_set_used[which] < rt.hit_set_used[oldest]))
				oldest = which;
		}
		if (oldest == RT_HIT_SETS)
		{
			if (rt.hit_current < 0)
				return VK_NULL_HANDLE;
			rt.hit_set_used[rt.hit_current] = serial;
			return rt.hit_sets[rt.hit_current];
		}
		xgpu_vulkan_wait(rt.hit_set_used[oldest]);
		which = oldest;
	}
	memset(&table, 0, sizeof(table));
	table.buffer = rt.hit_buffer.buffer;
	table.range = VK_WHOLE_SIZE;
	memset(writes, 0, sizeof(writes));
	writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	writes[0].dstSet = rt.hit_sets[which];
	writes[0].dstBinding = 0;
	writes[0].descriptorCount = 1;
	writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	writes[0].pBufferInfo = &table;
	/* (the gels the lights project: lt/lt2_lights.glsl's lt2_gel_cubes) */
	for (slot = 0; slot < XGPU_VULKAN_RT_GELS; slot++)
	{
		gels[slot].sampler = rt.gel_sampler;
		gels[slot].imageView = slot && rt.cube_views[slot] ? rt.cube_views[slot] : cube_stand_in;
		gels[slot].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	}
	writes[1] = writes[0];
	writes[1].dstBinding = 4;
	writes[1].descriptorCount = XGPU_VULKAN_RT_GELS;
	writes[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	writes[1].pBufferInfo = NULL;
	writes[1].pImageInfo = gels;
	/* (the skinning's output, made again larger as it must be (its
	version then the set's); until it is made, a stand-in of no object's:
	lt/hit_skinned.glsl reads it only for an instance its scene record
	names skinned) */
	memset(&skinned, 0, sizeof(skinned));
	skinned.buffer = rt.outs[p].buffer ? rt.outs[p].buffer : rt.skin_stand_in.buffer;
	skinned.range = VK_WHOLE_SIZE;
	writes[2] = writes[0];
	writes[2].dstBinding = 2;
	writes[2].pBufferInfo = &skinned;
	memset(&skinned_prev, 0, sizeof(skinned_prev));
	skinned_prev.buffer = rt.outs[prev_p].buffer ? rt.outs[prev_p].buffer : rt.skin_stand_in.buffer;
	skinned_prev.range = VK_WHOLE_SIZE;
	writes[3] = writes[0];
	writes[3].dstBinding = 3;
	writes[3].pBufferInfo = &skinned_prev;
	count = 4;
	/* (the textures' array: only the slots whose view changed since this
	set was last written, each run of them one write; a set never written
	(version 0), or written before every slot changed, all of them. The
	other bindings are a few descriptors and are written each time) */
	since = rt.hit_set_versions[which];
	for (slot = 0; slot < RT_TEXTURE_SLOTS; slot++)
	{
		images[slot].sampler = rt.sampler;
		images[slot].imageView = rt.texture_views[slot] ? rt.texture_views[slot] : rt_slot_stand_in_view(slot, stand_in);
		images[slot].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		if (since && since >= rt.textures_all_version && since >= rt.texture_versions[slot])
			continue;
		if (count > 4 && writes[count - 1].dstArrayElement + writes[count - 1].descriptorCount == slot)
		{
			writes[count - 1].descriptorCount++;
			continue;
		}
		writes[count] = writes[1];
		writes[count].dstBinding = 1;
		writes[count].dstArrayElement = slot;
		writes[count].descriptorCount = 1;
		writes[count].pImageInfo = &images[slot];
		count++;
	}
	rt.update_sets(rt.device, count, writes, 0, NULL);
	rt.hit_set_versions[which] = rt.hit_version;
	rt.hit_set_used[which] = serial;
	rt.hit_current = (int)which;
	return rt.hit_sets[which];
}

VkDescriptorSet xgpu_vulkan_rt_hit_set(void)
{
	uint64_t serial = xgpu_vulkan_serial();
	VkImageView stand_in, cube_stand_in;

	if (!rt.ready || !rt.hit_pool)
		return VK_NULL_HANDLE;
	/* (a table and the stand-in made, so a set has something to name: here,
	not only as the scene's textures are found, which a frame with no scene
	never does; without a set every draw of display.ambient_occlusion
	"world" was dropped, the level's structure with them, until a scene was
	first built) */
	if (!rt.hit_buffer.buffer && !rt_hit_room(0))
		return VK_NULL_HANDLE;
	if (!rt_stand_in_make())
		return VK_NULL_HANDLE;
	if ((!rt.outs[0].buffer || !rt.outs[1].buffer) && !rt.skin_stand_in.buffer &&
		!rt_buffer_make(256u, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 0, &rt.skin_stand_in))
		return VK_NULL_HANDLE;
	stand_in = xgpu_vulkan_image_view(rt.stand_in);
	cube_stand_in = xgpu_vulkan_image_view(rt.cube_stand_in);
	if (!stand_in || !cube_stand_in || !rt.sampler || !rt.gel_sampler)
		return VK_NULL_HANDLE;
	if (rt.update_after_bind)
		return rt_hit_set_bindless(serial, stand_in, cube_stand_in);
	return rt_hit_set_legacy(serial, stand_in, cube_stand_in);
}

/* the hit sets' layout, pool and sets (FALSE: none can be made) */
static int rt_hit_sets_make(void)
{
	VkDescriptorSetLayoutBinding bindings[5];
	VkDescriptorBindingFlags binding_flags[5];
	VkDescriptorSetLayoutBindingFlagsCreateInfo binding_flags_info;
	VkDescriptorSetLayoutCreateInfo layout;
	VkDescriptorPoolSize sizes[2];
	VkDescriptorPoolCreateInfo pool;
	VkDescriptorSetLayout layouts[RT_HIT_SETS];
	VkDescriptorSetAllocateInfo allocate;
	uint32_t which, set_count;

	if (!rt.create_layout || !rt.destroy_layout || !rt.create_pool || !rt.destroy_pool || !rt.allocate_sets ||
		!rt.update_sets)
		return 0;
	set_count = rt.update_after_bind ? RT_BINDLESS_SETS : RT_HIT_SETS;
	memset(bindings, 0, sizeof(bindings));
	bindings[0].binding = 0;
	bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	bindings[0].descriptorCount = 1;
	/* (and the opacity micromaps' kernel's: rt_omm_make; vertex stage for lt2_visbuf.vert) */
	bindings[0].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT |
		VK_SHADER_STAGE_COMPUTE_BIT | rt.stages;
	bindings[1].binding = 1;
	bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	bindings[1].descriptorCount = RT_TEXTURE_SLOTS;
	bindings[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT | rt.stages;
	/* (the gels: lt/lt2_lights.glsl's) */
	bindings[2] = bindings[1];
	bindings[2].binding = 4;
	bindings[2].descriptorCount = XGPU_VULKAN_RT_GELS;
	/* (the skinning's output: current frame skinned vertices, lt/hit_skinned.glsl;
	vertex stage for lt2_visbuf.vert) */
	bindings[3] = bindings[0];
	bindings[3].binding = 2;
	/* (previous frame skinned vertices for motion vectors: hit_skinned_prev, binding 3;
	vertex stage for Mode 0 material_skinned.vert) */
	bindings[4] = bindings[0];
	bindings[4].binding = 3;
	bindings[4].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT |
		VK_SHADER_STAGE_COMPUTE_BIT | rt.stages;
	memset(&layout, 0, sizeof(layout));
	layout.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	layout.bindingCount = 5;
	layout.pBindings = bindings;
	if (rt.update_after_bind)
	{
		binding_flags[0] = 0;
		binding_flags[1] = VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT | VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT;
		binding_flags[2] = VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT | VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT;
		binding_flags[3] = 0;
		binding_flags[4] = 0;
		memset(&binding_flags_info, 0, sizeof(binding_flags_info));
		binding_flags_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO;
		binding_flags_info.bindingCount = 5;
		binding_flags_info.pBindingFlags = binding_flags;
		layout.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
		layout.pNext = &binding_flags_info;
	}
	if (rt.create_layout(rt.device, &layout, NULL, &rt.hit_layout) != VK_SUCCESS)
	{
		rt.hit_layout = VK_NULL_HANDLE;
		return 0;
	}
	sizes[0].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	sizes[0].descriptorCount = set_count * 3u;
	sizes[1].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	sizes[1].descriptorCount = set_count * (RT_TEXTURE_SLOTS + XGPU_VULKAN_RT_GELS);
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	if (rt.update_after_bind)
		pool.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
	pool.maxSets = set_count;
	pool.poolSizeCount = 2;
	pool.pPoolSizes = sizes;
	if (rt.create_pool(rt.device, &pool, NULL, &rt.hit_pool) != VK_SUCCESS)
	{
		rt.hit_pool = VK_NULL_HANDLE;
		return 0;
	}
	for (which = 0; which < set_count; which++)
		layouts[which] = rt.hit_layout;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocate.descriptorPool = rt.hit_pool;
	allocate.descriptorSetCount = set_count;
	allocate.pSetLayouts = layouts;
	if (rt.allocate_sets(rt.device, &allocate, rt.hit_sets) != VK_SUCCESS)
	{
		rt.destroy_pool(rt.device, rt.hit_pool, NULL);
		rt.hit_pool = VK_NULL_HANDLE;
		return 0;
	}
	rt.hit_current = -1;
	rt.hit_parity_set[0] = rt.hit_parity_set[1] = -1;
	if (rt.update_after_bind)
		host_logf(HOST_LOG_INFO, "vulkan: ray-traced hit table using bindless UPDATE_AFTER_BIND descriptors");
	return 1;
}

/* ---------- the skinning */

/* the words a skin buffer of so many used needs room for more, doubled
from RT_SKIN_FIRST_WORDS (0: past most) */
static uint32_t rt_skin_words(uint32_t used, uint32_t more, uint32_t most)
{
	uint64_t words = RT_SKIN_FIRST_WORDS;

	while (words < (uint64_t)used + more)
		words *= 2u;
	return words > most ? 0 : (uint32_t)words;
}

/* the rest buffer made, or made larger, with room for more words (on growth
the old buffer's bytes are copied on the GPU in rt_skin before the compute
pass reads it, then deferred-freed via rt_garbage_add). FALSE: no room */
static int rt_rests_room(uint32_t more)
{
	uint32_t words = rt_skin_words(rt.rests_used, more, RT_SKIN_RESTS);
	struct rt_buffer grown;

	if (!words)
		return 0;
	if (rt.rests.buffer && (VkDeviceSize)words * 4u <= rt.rests.size)
		return 1;
	if (rt.rests.buffer && rt.rests_copy_count >= RT_RESTS_COPIES)
		return 0;
	if (!rt_buffer_make((VkDeviceSize)words * 4u, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
		VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, RT_HOST_NEAR, &grown))
		return 0;
	if (rt.rests.buffer)
	{
		VkDeviceSize start = rt.rests_copy_count ?
			rt.rests_copies[rt.rests_copy_count - 1].offset + rt.rests_copies[rt.rests_copy_count - 1].size : 0;
		VkDeviceSize end = (VkDeviceSize)rt.rests_used * 4u;

		if (end > start)
		{
			rt.rests_copies[rt.rests_copy_count].src = rt.rests;
			rt.rests_copies[rt.rests_copy_count].offset = start;
			rt.rests_copies[rt.rests_copy_count].size = end - start;
			rt.rests_copy_count++;
		}
		else
			rt_garbage_add(&rt.rests, VK_NULL_HANDLE);
	}
	rt.rests = grown;
	return 1;
}

/* a half float of a value of -1 to 1 (a unit vector's component), the
nearest; 0 below the halves' least normal value */
static uint32_t rt_half(float value)
{
	uint32_t bits, sign, exponent, mantissa;

	memcpy(&bits, &value, 4);
	sign = (bits >> 16) & 0x8000u;
	exponent = (bits >> 23) & 0xFFu;
	if (!(fabsf(value) >= 6.103515625e-5f))
		return sign;
	if (fabsf(value) > 65504.0f)
		return sign | 0x7BFFu;
	mantissa = bits & 0x7FFFFFu;
	/* (rounded to the nearest of 10 bits: a carry into the exponent is
	the next power of two, as it should be) */
	return sign + ((((exponent - 112u) << 10) | (mantissa >> 13)) + ((mantissa >> 12) & 1u));
}

/* a vertex's packed direction (xgpu_stream.h's struct xgpu_world_rt_vertex:
octahedral, two snorm16, x first), unit (lt/lt2_common.glsl's lt2_unfold) */
static void rt_unfold(uint32_t packed, float out[3])
{
	float e[2], z, t, length;
	int k;

	for (k = 0; k < 2; k++)
	{
		int16_t value = (int16_t)(packed >> (16 * k));

		e[k] = (float)value / 32767.0f;
		e[k] = e[k] < -1.0f ? -1.0f : e[k] > 1.0f ? 1.0f : e[k];
	}
	z = 1.0f - fabsf(e[0]) - fabsf(e[1]);
	t = z < 0.0f ? -z : 0.0f;
	out[0] = e[0] + (e[0] >= 0.0f ? -t : t);
	out[1] = e[1] + (e[1] >= 0.0f ? -t : t);
	out[2] = z;
	length = sqrtf(out[0] * out[0] + out[1] * out[1] + out[2] * out[2]);
	for (k = 0; k < 3; k++)
		out[k] = length > 0.0f ? out[k] / length : (k == 2 ? 1.0f : 0.0f);
}

/* a skinned mesh's rest vertices (position, nodes, weight, normal and
tangent: xgpu_spirv.h's XGPU_SPIRV_RT_SKIN_REST_WORDS) into the rest buffer,
its corners into a buffer of their own, its nodes' default inverses kept
(FALSE: no room) */
static int rt_skinned_mesh_keep(struct rt_mesh *mesh, const float *positions, const uint32_t *indices,
	const uint32_t *skin, const struct xgpu_world_rt_vertex *attributes, const float *inverses, uint32_t node_count)
{
	uint32_t index, done = 0;

	mesh->inverses = malloc((size_t)node_count * 48u);
	if (!mesh->inverses || !rt_rests_room(mesh->vertex_count * XGPU_SPIRV_RT_SKIN_REST_WORDS) ||
		!rt_buffer_make((VkDeviceSize)mesh->count * 12u, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR,
			RT_HOST_NEAR, &mesh->corners))
	{
		host_logf(HOST_LOG_WARN, "vulkan: the ray-traced scene's skinned meshes have no room: one left out");
		free(mesh->inverses);
		mesh->inverses = NULL;
		return 0;
	}
	memcpy(mesh->inverses, inverses, (size_t)node_count * 48u);
	mesh->node_count = node_count;
	mesh->inv_bind_at = RT_NO_OUT;
	/* (upload inverse-bind matrices ONCE into persistent GPU SSBO for rt_bone_interp.comp) */
	if (!rt.inv_binds.buffer)
	{
		(void)rt_buffer_make((VkDeviceSize)RT_INV_BIND_WORDS * 4u, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
			RT_HOST_NEAR, &rt.inv_binds);
	}
	if (rt.inv_binds.buffer && rt.inv_binds.mapped && rt.inv_binds_used + node_count * 12u <= RT_INV_BIND_WORDS)
	{
		mesh->inv_bind_at = rt.inv_binds_used;
		memcpy((uint32_t *)rt.inv_binds.mapped + mesh->inv_bind_at, inverses, (size_t)node_count * 48u);
		rt.inv_binds_used += node_count * 12u;
	}
	memcpy(mesh->corners.mapped, indices, (size_t)mesh->count * 12u);
	/* (pack into a small cached stack batch and stream sequentially into
	write-combined rest memory) */
	while (done < mesh->vertex_count)
	{
		uint32_t batch[64u * XGPU_SPIRV_RT_SKIN_REST_WORDS];
		uint32_t chunk = mesh->vertex_count - done;

		if (chunk > 64u)
			chunk = 64u;
		for (index = 0; index < chunk; index++)
		{
			uint32_t v = done + index;
			uint32_t *rest = &batch[index * XGPU_SPIRV_RT_SKIN_REST_WORDS];
			float axes[6];

			memcpy(rest, &positions[v * 3u], 12);
			rest[3] = skin[v * 2u];
			rest[4] = skin[v * 2u + 1u];
			/* (its normal and tangent as halves, nx ny, nz tx, ty tz: what the
			skinning turns, lt/hit_skinned.glsl's reading) */
			rt_unfold(attributes[v].normal, axes);
			rt_unfold(attributes[v].tangent, axes + 3);
			rest[5] = rt_half(axes[0]) | rt_half(axes[1]) << 16;
			rest[6] = rt_half(axes[2]) | rt_half(axes[3]) << 16;
			rest[7] = rt_half(axes[4]) | rt_half(axes[5]) << 16;
		}
		memcpy((uint32_t *)rt.rests.mapped + rt.rests_used + (size_t)done * XGPU_SPIRV_RT_SKIN_REST_WORDS, batch,
			(size_t)chunk * XGPU_SPIRV_RT_SKIN_REST_WORDS * 4u);
		done += chunk;
	}
	mesh->rest_at = rt.rests_used;
	rt.rests_used += mesh->vertex_count * XGPU_SPIRV_RT_SKIN_REST_WORDS;
	mesh->skinned = 1;
	mesh->built = 1;
	return 1;
}

static struct rt_skinned *rt_skinned_of(uint32_t key, uint32_t mesh_id);

/* the poses that changed (each its object's frames kept, to be skinned at
the next build: rt_skin) */
void xgpu_vulkan_rt_poses(const struct xgpu_world_rt_pose *poses, uint32_t count)
{
	uint32_t pose_index, component;

	if (!rt.ready || !poses)
		return;
	if (count > XGPU_WORLD_RT_POSES)
		count = XGPU_WORLD_RT_POSES;
	for (pose_index = 0; pose_index < count; pose_index++)
	{
		const struct xgpu_world_rt_pose *pose = &poses[pose_index];
		const struct rt_mesh *mesh = pose->mesh < XGPU_STREAM_WORLD_AO_MESHES ? rt.meshes[pose->mesh] : NULL;
		const float *values = &pose->transforms[0][0][0];
		struct rt_skinned *object;

		if (!mesh || !mesh->skinned || !pose->key || !pose->node_count || pose->node_count > XGPU_WORLD_RT_POSE_NODES ||
			pose->node_count > mesh->node_count || pose->owner >= XGPU_WORLD_AO_INSTANCE_OWNERS)
			continue;
		for (component = 0; component < pose->node_count * 12u; component++)
		{
			if (!isfinite(values[component]) || fabsf(values[component]) > 1.0e6f)
				break;
		}
		if (component < pose->node_count * 12u)
			continue;
		object = rt_skinned_of(pose->key, pose->mesh);
		if (!object)
			continue;
		memcpy(object->frames, pose->transforms, pose->node_count * 48u);
		memcpy(object->root_transform, pose->transforms[0], sizeof(object->root_transform));
		if (!object->root_valid)
		{
			memcpy(object->prev_root_transform, object->root_transform, sizeof(object->prev_root_transform));
			memcpy(object->committed_root_transform, object->root_transform, sizeof(object->committed_root_transform));
			object->root_valid = 1;
			object->prev_root_valid = 1;
		}
		object->frame_count = pose->node_count;
		object->gpu_interp = 0;
		object->due = 1;
		rt.skin_due = 1;
		rt.skin_built_serial = 0;
	}
}

/* Blend a single TRS pair + pos_offset into a row-major 3x4 affine transform
(identical to rt_bone_interp.comp lane 0, used to keep object->root_transform
current on the host for frustum checks and Stage 3 getters without GPU readback). */
static void rt_trs_to_mat3x4(const struct xgpu_world_rt_trs *a, const struct xgpu_world_rt_trs *b,
	float t, uint32_t flags, const float pos_offset[3], float out[3][4])
{
	float q[4], pos[3], sc;
	float ii, jj, kk, ij, ik, jk, wi, wj, wk;

	if ((flags & (XGPU_WORLD_RT_KEYFRAME_SNAP | XGPU_WORLD_RT_KEYFRAME_STILL)) != 0u)
	{
		memcpy(q, b->q, sizeof(q));
		pos[0] = b->pos[0] + pos_offset[0];
		pos[1] = b->pos[1] + pos_offset[1];
		pos[2] = b->pos[2] + pos_offset[2];
		sc = b->scale;
	}
	else
	{
		float qb[4], dot, len;
		int k;

		dot = a->q[0] * b->q[0] + a->q[1] * b->q[1] + a->q[2] * b->q[2] + a->q[3] * b->q[3];
		for (k = 0; k < 4; k++)
		{
			qb[k] = dot < 0.0f ? -b->q[k] : b->q[k];
			q[k] = a->q[k] + (qb[k] - a->q[k]) * t;
		}
		len = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
		if (len > 1.0e-6f)
		{
			for (k = 0; k < 4; k++)
				q[k] /= len;
		}
		else
		{
			memcpy(q, b->q, sizeof(q));
		}
		for (k = 0; k < 3; k++)
			pos[k] = a->pos[k] + (b->pos[k] - a->pos[k]) * t + pos_offset[k];
		sc = a->scale + (b->scale - a->scale) * t;
	}
	ii = q[0] * q[0];
	jj = q[1] * q[1];
	kk = q[2] * q[2];
	ij = q[0] * q[1];
	ik = q[0] * q[2];
	jk = q[1] * q[2];
	wi = q[3] * q[0];
	wj = q[3] * q[1];
	wk = q[3] * q[2];
	out[0][0] = sc * (1.0f - 2.0f * (jj + kk));
	out[0][1] = sc * (2.0f * (ij - wk));
	out[0][2] = sc * (2.0f * (ik + wj));
	out[0][3] = pos[0];
	out[1][0] = sc * (2.0f * (ij + wk));
	out[1][1] = sc * (1.0f - 2.0f * (ii + kk));
	out[1][2] = sc * (2.0f * (jk - wi));
	out[1][3] = pos[1];
	out[2][0] = sc * (2.0f * (ik - wj));
	out[2][1] = sc * (2.0f * (jk + wi));
	out[2][2] = sc * (1.0f - 2.0f * (ii + jj));
	out[2][3] = pos[2];
}

static void rt_kf_slot_free_push(uint32_t slot, uint64_t used_serial)
{
	if (slot == RT_NO_OUT || rt.kf_free_count >= RT_KF_SLOTS)
		return;
	rt.kf_free[rt.kf_free_count].slot = slot;
	rt.kf_free[rt.kf_free_count].serial = used_serial;
	rt.kf_free_count++;
}

/* Hazard-free keyframe SSBO slot acquisition: never overwrites a slot that an
in-flight GPU submission is still reading. */
static uint32_t rt_kf_slot_acquire(struct rt_skinned *object)
{
	uint64_t done = xgpu_vulkan_completed();
	uint32_t i, best;

	if (!rt.keyframes.buffer)
	{
		if (!rt_buffer_make((VkDeviceSize)RT_KF_SLOTS * RT_KF_SLOT_WORDS * 4u,
			VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, RT_HOST_NEAR, &rt.keyframes))
			return RT_NO_OUT;
	}
	/* Reuse the object's own slot in-place if the GPU is already done with it. */
	if (object->kf_slot != RT_NO_OUT && object->kf_used_serial <= done)
		return object->kf_slot;
	/* Otherwise defer-release the old slot and find a completed free slot. */
	if (object->kf_slot != RT_NO_OUT)
	{
		rt_kf_slot_free_push(object->kf_slot, object->kf_used_serial);
		object->kf_slot = RT_NO_OUT;
	}
	for (i = 0; i < rt.kf_free_count; i++)
	{
		if (rt.kf_free[i].serial <= done)
		{
			uint32_t slot = rt.kf_free[i].slot;

			rt.kf_free[i] = rt.kf_free[--rt.kf_free_count];
			object->kf_slot = slot;
			object->kf_used_serial = 0;
			return slot;
		}
	}
	if (rt.kf_slots_used < RT_KF_SLOTS)
	{
		uint32_t slot = rt.kf_slots_used++;

		object->kf_slot = slot;
		object->kf_used_serial = 0;
		return slot;
	}
	if (rt.kf_free_count > 0)
	{
		best = 0;
		for (i = 1; i < rt.kf_free_count; i++)
		{
			if (rt.kf_free[i].serial < rt.kf_free[best].serial)
				best = i;
		}
		xgpu_vulkan_wait(rt.kf_free[best].serial);
		object->kf_slot = rt.kf_free[best].slot;
		object->kf_used_serial = 0;
		rt.kf_free[best] = rt.kf_free[--rt.kf_free_count];
		return object->kf_slot;
	}
	return RT_NO_OUT;
}

void xgpu_vulkan_rt_keyframes(const struct xgpu_world_rt_keyframe_header *headers, uint32_t count,
	const struct xgpu_world_rt_trs *trs, uint32_t trs_count)
{
	uint32_t i, node, c;

	if (!rt.ready || !headers || !count)
		return;
	if (count > XGPU_WORLD_RT_POSES)
		count = XGPU_WORLD_RT_POSES;
	for (i = 0; i < count; i++)
	{
		const struct xgpu_world_rt_keyframe_header *hdr = &headers[i];
		const struct rt_mesh *mesh = hdr->mesh < XGPU_STREAM_WORLD_AO_MESHES ? rt.meshes[hdr->mesh] : NULL;
		struct rt_skinned *object;

		if (!mesh || !mesh->skinned || !hdr->key || !hdr->node_count ||
			hdr->node_count > XGPU_WORLD_RT_POSE_NODES || hdr->node_count > mesh->node_count ||
			hdr->owner >= XGPU_WORLD_AO_INSTANCE_OWNERS ||
			!isfinite(hdr->t_frac) || !isfinite(hdr->pos_offset[0]) ||
			!isfinite(hdr->pos_offset[1]) || !isfinite(hdr->pos_offset[2]))
			continue;
		object = rt_skinned_of(hdr->key, hdr->mesh);
		if (!object)
			continue;
		if (hdr->flags & XGPU_WORLD_RT_KEYFRAME_UPLOAD)
		{
			const struct xgpu_world_rt_trs *prev_src, *curr_src;
			uint32_t slot;
			float *dst;
			int bad = 0;

			if (!trs || (uint64_t)hdr->trs_offset + (uint64_t)hdr->node_count * 2u > trs_count)
				continue;
			prev_src = trs + hdr->trs_offset;
			curr_src = prev_src + hdr->node_count;
			for (node = 0; node < hdr->node_count && !bad; node++)
			{
				const float *pf = &prev_src[node].q[0];
				const float *cf = &curr_src[node].q[0];

				for (c = 0; c < 8u; c++)
				{
					if (!isfinite(pf[c]) || fabsf(pf[c]) > 1.0e6f ||
						!isfinite(cf[c]) || fabsf(cf[c]) > 1.0e6f)
					{
						bad = 1;
						break;
					}
				}
			}
			if (bad)
				continue;
			slot = rt_kf_slot_acquire(object);
			if (slot == RT_NO_OUT || !rt.keyframes.mapped)
				continue;
			dst = (float *)rt.keyframes.mapped + (size_t)slot * RT_KF_SLOT_WORDS;
			memcpy(dst, prev_src, (size_t)hdr->node_count * sizeof(*prev_src));
			memcpy(dst + XGPU_WORLD_RT_POSE_NODES * 8u, curr_src, (size_t)hdr->node_count * sizeof(*curr_src));
			object->root_prev_trs = prev_src[0];
			object->root_curr_trs = curr_src[0];
			object->kf_generation++;
		}
		if (object->kf_slot == RT_NO_OUT)
			continue;
		object->frame_count = hdr->node_count;
		object->kf_t_frac = hdr->t_frac;
		object->kf_flags = hdr->flags & ~XGPU_WORLD_RT_KEYFRAME_UPLOAD;
		object->kf_pos_offset[0] = hdr->pos_offset[0];
		object->kf_pos_offset[1] = hdr->pos_offset[1];
		object->kf_pos_offset[2] = hdr->pos_offset[2];
		rt_trs_to_mat3x4(&object->root_prev_trs, &object->root_curr_trs,
			object->kf_t_frac, object->kf_flags, object->kf_pos_offset, object->root_transform);
		if (!object->root_valid)
		{
			memcpy(object->prev_root_transform, object->root_transform, sizeof(object->prev_root_transform));
			memcpy(object->committed_root_transform, object->root_transform, sizeof(object->committed_root_transform));
			object->root_valid = 1;
			object->prev_root_valid = 1;
		}
		object->gpu_interp = 1;
		object->due = 1;
		rt.skin_due = 1;
		rt.skin_built_serial = 0;
	}
}

/* (the backend's copy of world_rt.c's world_rt_inverse and _compose, the
same arithmetic: a row-major 3x4 affine transform's inverse, FALSE where it
has none; two composed, b first) */
static int rt_inverse(const float in[3][4], float out[3][4])
{
	float determinant = in[0][0] * (in[1][1] * in[2][2] - in[1][2] * in[2][1]) -
		in[0][1] * (in[1][0] * in[2][2] - in[1][2] * in[2][0]) + in[0][2] * (in[1][0] * in[2][1] - in[1][1] * in[2][0]);
	float scale;
	int row, column;

	if (!(fabsf(determinant) > 1.0e-12f))
		return 0;
	scale = 1.0f / determinant;
	out[0][0] = (in[1][1] * in[2][2] - in[1][2] * in[2][1]) * scale;
	out[0][1] = (in[0][2] * in[2][1] - in[0][1] * in[2][2]) * scale;
	out[0][2] = (in[0][1] * in[1][2] - in[0][2] * in[1][1]) * scale;
	out[1][0] = (in[1][2] * in[2][0] - in[1][0] * in[2][2]) * scale;
	out[1][1] = (in[0][0] * in[2][2] - in[0][2] * in[2][0]) * scale;
	out[1][2] = (in[0][2] * in[1][0] - in[0][0] * in[1][2]) * scale;
	out[2][0] = (in[1][0] * in[2][1] - in[1][1] * in[2][0]) * scale;
	out[2][1] = (in[0][1] * in[2][0] - in[0][0] * in[2][1]) * scale;
	out[2][2] = (in[0][0] * in[1][1] - in[0][1] * in[1][0]) * scale;
	for (row = 0; row < 3; row++)
	{
		out[row][3] = 0.0f;
		for (column = 0; column < 3; column++)
			out[row][3] -= out[row][column] * in[column][3];
	}
	return 1;
}

static void rt_compose(const float a[3][4], const float b[3][4], float out[3][4])
{
	float result[3][4];
	int row, column;

	for (row = 0; row < 3; row++)
	{
		for (column = 0; column < 4; column++)
		{
			result[row][column] = a[row][0] * b[0][column] + a[row][1] * b[1][column] + a[row][2] * b[2][column] +
				(column == 3 ? a[row][3] : 0.0f);
		}
	}
	memcpy(out, result, sizeof(result));
}

/* a skinned object's skinning transforms from its frames: each node's
frame after its default inverse (the model's space into the world, as the
game's skinned vertex programs take its node matrices), into its first
node's space (the instance's) */
static void rt_skinning(const struct rt_mesh *mesh, const struct rt_skinned *object, float transforms[][3][4])
{
	float inverse[3][4], node[3][4];
	uint32_t index;

	if (!rt_inverse(object->frames[0], inverse))
		memset(inverse, 0, sizeof(inverse));
	for (index = 0; index < object->frame_count; index++)
	{
		rt_compose(object->frames[index], mesh->inverses[index], node);
		rt_compose(inverse, node, transforms[index]);
	}
}

/* the skinning's pipeline, set layout, pool and sets (FALSE: none: no
skinned object is traced) */
static int rt_skin_pipeline_make(void)
{
	uint32_t *words = NULL, word_count = 0;
	VkShaderModuleCreateInfo shader;
	VkShaderModule shader_module = VK_NULL_HANDLE;
	VkDescriptorSetLayoutBinding bindings[3];
	VkDescriptorSetLayoutCreateInfo layout;
	VkPipelineLayoutCreateInfo pipeline_layout;
	VkComputePipelineCreateInfo pipeline;
	VkDescriptorPoolSize size;
	VkDescriptorPoolCreateInfo pool;
	VkDescriptorSetLayout layouts[RT_SKIN_FRAMES];
	VkDescriptorSetAllocateInfo allocate;
	uint32_t which;
	int made = 0;

	if (rt.skin_pipeline)
		return 1;
	if (rt.skin_failed || !rt.create_module || !rt.destroy_module || !rt.create_pipeline_layout || !rt.create_compute ||
		!rt.bind_pipeline || !rt.bind_sets || !rt.dispatch || !xgpu_vulkan_rt_skin_shader(&words, &word_count))
	{
		rt.skin_failed = 1;
		return 0;
	}
	memset(&shader, 0, sizeof(shader));
	shader.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	shader.codeSize = word_count * 4u;
	shader.pCode = words;
	if (rt.create_module(rt.device, &shader, NULL, &shader_module) != VK_SUCCESS)
		goto done;
	memset(bindings, 0, sizeof(bindings));
	for (which = 0; which < 3; which++)
	{
		bindings[which].binding = which;
		bindings[which].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		bindings[which].descriptorCount = 1;
		bindings[which].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	}
	memset(&layout, 0, sizeof(layout));
	layout.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	layout.bindingCount = 3;
	layout.pBindings = bindings;
	if (rt.create_layout(rt.device, &layout, NULL, &rt.skin_layout) != VK_SUCCESS)
		goto done;
	memset(&pipeline_layout, 0, sizeof(pipeline_layout));
	pipeline_layout.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	pipeline_layout.setLayoutCount = 1;
	pipeline_layout.pSetLayouts = &rt.skin_layout;
	if (rt.create_pipeline_layout(rt.device, &pipeline_layout, NULL, &rt.skin_pipeline_layout) != VK_SUCCESS)
		goto done;
	memset(&pipeline, 0, sizeof(pipeline));
	pipeline.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
	pipeline.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	pipeline.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	pipeline.stage.module = shader_module;
	pipeline.stage.pName = "main";
	pipeline.layout = rt.skin_pipeline_layout;
	if (rt.create_compute(rt.device, xgpu_vulkan_pipeline_cache(), 1, &pipeline, NULL, &rt.skin_pipeline) != VK_SUCCESS)
	{
		rt.skin_pipeline = VK_NULL_HANDLE;
		goto done;
	}
	xgpu_vulkan_pipeline_cache_grew(1);
	size.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	size.descriptorCount = RT_SKIN_FRAMES * 3u;
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool.maxSets = RT_SKIN_FRAMES;
	pool.poolSizeCount = 1;
	pool.pPoolSizes = &size;
	if (rt.create_pool(rt.device, &pool, NULL, &rt.skin_pool) != VK_SUCCESS)
		goto done;
	for (which = 0; which < RT_SKIN_FRAMES; which++)
		layouts[which] = rt.skin_layout;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocate.descriptorPool = rt.skin_pool;
	allocate.descriptorSetCount = RT_SKIN_FRAMES;
	allocate.pSetLayouts = layouts;
	made = rt.allocate_sets(rt.device, &allocate, rt.skin_sets) == VK_SUCCESS;
done:
	if (shader_module)
		rt.destroy_module(rt.device, shader_module, NULL);
	free(words);
	if (!made)
	{
		rt.skin_failed = 1;
		host_logf(HOST_LOG_WARN, "vulkan: the ray-traced scene's skinning cannot be made: skinned objects left out");
		if (rt.skin_pipeline)
			rt.destroy_pipeline(rt.device, rt.skin_pipeline, NULL);
		rt.skin_pipeline = VK_NULL_HANDLE;
	}
	return made;
}

/* GPU bone interpolation compute pipeline (lt/rt_bone_interp.comp):
5 storage buffers (jobs, inv_binds, keyframes, skin_frame, root_transforms). */
static int rt_bone_interp_pipeline_make(void)
{
	VkShaderModule module;
	VkDescriptorSetLayoutBinding bindings[5];
	VkDescriptorSetLayoutCreateInfo layout;
	VkPipelineLayoutCreateInfo pipeline_layout;
	VkComputePipelineCreateInfo pipeline;
	VkDescriptorPoolSize size;
	VkDescriptorPoolCreateInfo pool;
	VkDescriptorSetLayout layouts[RT_SKIN_FRAMES];
	VkDescriptorSetAllocateInfo allocate;
	uint32_t which;
	int made = 0;

	if (rt.interp_pipeline)
		return 1;
	if (rt.interp_failed || !rt.create_layout || !rt.create_pipeline_layout || !rt.create_compute ||
		!rt.create_pool || !rt.allocate_sets || !rt.bind_pipeline || !rt.bind_sets || !rt.dispatch ||
		!(module = xgpu_vulkan_lt_kernel("rt_bone_interp.comp")))
	{
		rt.interp_failed = 1;
		return 0;
	}
	memset(bindings, 0, sizeof(bindings));
	for (which = 0; which < 5u; which++)
	{
		bindings[which].binding = which;
		bindings[which].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		bindings[which].descriptorCount = 1;
		bindings[which].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	}
	memset(&layout, 0, sizeof(layout));
	layout.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	layout.bindingCount = 5;
	layout.pBindings = bindings;
	if (rt.create_layout(rt.device, &layout, NULL, &rt.interp_layout) != VK_SUCCESS)
		goto done;
	memset(&pipeline_layout, 0, sizeof(pipeline_layout));
	pipeline_layout.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	pipeline_layout.setLayoutCount = 1;
	pipeline_layout.pSetLayouts = &rt.interp_layout;
	if (rt.create_pipeline_layout(rt.device, &pipeline_layout, NULL, &rt.interp_pipeline_layout) != VK_SUCCESS)
		goto done;
	memset(&pipeline, 0, sizeof(pipeline));
	pipeline.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
	pipeline.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	pipeline.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	pipeline.stage.module = module;
	pipeline.stage.pName = "main";
	pipeline.layout = rt.interp_pipeline_layout;
	if (rt.create_compute(rt.device, xgpu_vulkan_pipeline_cache(), 1, &pipeline, NULL, &rt.interp_pipeline) != VK_SUCCESS)
	{
		rt.interp_pipeline = VK_NULL_HANDLE;
		goto done;
	}
	xgpu_vulkan_pipeline_cache_grew(1);
	size.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	size.descriptorCount = RT_SKIN_FRAMES * 5u;
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool.maxSets = RT_SKIN_FRAMES;
	pool.poolSizeCount = 1;
	pool.pPoolSizes = &size;
	if (rt.create_pool(rt.device, &pool, NULL, &rt.interp_pool) != VK_SUCCESS)
		goto done;
	for (which = 0; which < RT_SKIN_FRAMES; which++)
		layouts[which] = rt.interp_layout;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocate.descriptorPool = rt.interp_pool;
	allocate.descriptorSetCount = RT_SKIN_FRAMES;
	allocate.pSetLayouts = layouts;
	made = rt.allocate_sets(rt.device, &allocate, rt.interp_sets) == VK_SUCCESS;
done:
	if (!made)
	{
		rt.interp_failed = 1;
		host_logf(HOST_LOG_WARN, "vulkan: GPU bone interpolation pipeline unavailable: falling back to CPU pose blending");
		if (rt.interp_pipeline)
			rt.destroy_pipeline(rt.device, rt.interp_pipeline, NULL);
		rt.interp_pipeline = VK_NULL_HANDLE;
	}
	return made;
}

static uint32_t rt_skinned_hash_slot(uint32_t key)
{
	uint32_t h = key * 0x9e3779b1u;

	h ^= h >> 16;
	return h & (RT_SKINNED_HASH - 1u);
}

static void rt_skinned_hash_insert(uint32_t key, uint32_t index)
{
	uint32_t mask = RT_SKINNED_HASH - 1u;
	uint32_t slot = rt_skinned_hash_slot(key);

	while (rt.skinned_hash[slot])
		slot = (slot + 1u) & mask;
	rt.skinned_hash[slot] = (uint16_t)(index + 1u);
}

static void rt_skinned_hash_update(uint32_t key, uint32_t old_index, uint32_t new_index)
{
	uint32_t mask = RT_SKINNED_HASH - 1u;
	uint32_t slot = rt_skinned_hash_slot(key);

	while (rt.skinned_hash[slot])
	{
		if (rt.skinned_hash[slot] == (uint16_t)(old_index + 1u))
		{
			rt.skinned_hash[slot] = (uint16_t)(new_index + 1u);
			return;
		}
		slot = (slot + 1u) & mask;
	}
}

static void rt_skinned_hash_remove(uint32_t key)
{
	uint32_t mask = RT_SKINNED_HASH - 1u;
	uint32_t slot = rt_skinned_hash_slot(key), cur, home;

	while (rt.skinned_hash[slot])
	{
		if (rt.skinned[rt.skinned_hash[slot] - 1u]->owner == key)
			break;
		slot = (slot + 1u) & mask;
	}
	if (!rt.skinned_hash[slot])
		return;
	cur = slot;
	for (;;)
	{
		cur = (cur + 1u) & mask;
		if (!rt.skinned_hash[cur])
			break;
		home = rt_skinned_hash_slot(rt.skinned[rt.skinned_hash[cur] - 1u]->owner);
		if (((cur - home) & mask) >= ((cur - slot) & mask))
		{
			rt.skinned_hash[slot] = rt.skinned_hash[cur];
			slot = cur;
		}
	}
	rt.skinned_hash[slot] = 0u;
}

/* a skinned object let go of (its structure once the GPU is past the work
recorded so far, its output's slot taken again) */
static void rt_skinned_release(uint32_t index)
{
	struct rt_skinned *object = rt.skinned[index];
	uint32_t last;

	/* (an instance naming its key names no structure now) */
	rt.instances_serial++;

	if (object->structure)
		rt_garbage_add_named(&object->own, object->structure);
	else if (object->own.buffer)
		rt_garbage_add(&object->own, VK_NULL_HANDLE);
	rt_live_bytes(0, object->bytes);
	if (object->kf_slot != RT_NO_OUT)
		rt_kf_slot_free_push(object->kf_slot, object->kf_used_serial);
	if (object->out_at != RT_NO_OUT && rt.free_out_count < RT_SKINNED)
	{
		rt.free_outs[rt.free_out_count].at = object->out_at;
		rt.free_outs[rt.free_out_count].count = object->vertex_count;
		rt.free_out_count++;
	}
	rt_skinned_hash_remove(object->owner);
	free(object);
	last = --rt.skinned_count;
	if (index != last)
	{
		rt.skinned[index] = rt.skinned[last];
		rt_skinned_hash_update(rt.skinned[index]->owner, last, index);
	}
}

/* the skinned object of a key (NULL none) */
static struct rt_skinned *rt_skinned_find(uint32_t key)
{
	uint32_t mask = RT_SKINNED_HASH - 1u;
	uint32_t slot = rt_skinned_hash_slot(key);

	while (rt.skinned_hash[slot])
	{
		struct rt_skinned *object = rt.skinned[rt.skinned_hash[slot] - 1u];

		if (object->owner == key)
			return object;
		slot = (slot + 1u) & mask;
	}
	return NULL;
}

/* the skinned object of a key with a mesh (made: NULL none can be; its
output's slot taken as it is first skinned, rt_skinned_out) */
static struct rt_skinned *rt_skinned_of(uint32_t key, uint32_t mesh_id)
{
	struct rt_skinned *object;
	uint32_t mask = RT_SKINNED_HASH - 1u;
	uint32_t slot = rt_skinned_hash_slot(key);

	while (rt.skinned_hash[slot])
	{
		uint32_t index = rt.skinned_hash[slot] - 1u;

		if (rt.skinned[index]->owner == key)
		{
			if (rt.skinned[index]->mesh == mesh_id)
				return rt.skinned[index];
			/* (another mesh's: an object of the key's index made again) */
			rt_skinned_release(index);
			break;
		}
		slot = (slot + 1u) & mask;
	}
	if (rt.skinned_count >= RT_SKINNED)
		return NULL;
	object = calloc(1, sizeof(*object));
	if (!object)
		return NULL;
	object->owner = key;
	object->mesh = mesh_id;
	object->out_at = RT_NO_OUT;
	object->kf_slot = RT_NO_OUT;
	object->in_frustum = 1;
	object->named = 1;
	rt.skinned[rt.skinned_count] = object;
	rt_skinned_hash_insert(key, rt.skinned_count);
	rt.skinned_count++;
	return object;
}

/* a skinned object's output's slot: a freed one of its size, else the next
(FALSE: none yet; the output made larger at the next build's skinning,
when it is skinned) */
static int rt_skinned_out(struct rt_skinned *object, const struct rt_mesh *mesh)
{
	uint32_t slot;

	if (object->out_at != RT_NO_OUT)
		return 1;
	for (slot = 0; slot < rt.free_out_count && rt.free_outs[slot].count != mesh->vertex_count; slot++)
		;
	if (slot < rt.free_out_count)
	{
		object->out_at = rt.free_outs[slot].at;
		rt.free_outs[slot] = rt.free_outs[--rt.free_out_count];
	}
	else if ((uint64_t)rt.outs_used + (uint64_t)mesh->vertex_count * XGPU_SPIRV_RT_SKIN_OUT_WORDS <= rt.outs[0].size / 4u)
	{
		object->out_at = rt.outs_used;
		rt.outs_used += mesh->vertex_count * XGPU_SPIRV_RT_SKIN_OUT_WORDS;
	}
	else
	{
		if (rt.outs_used + mesh->vertex_count * XGPU_SPIRV_RT_SKIN_OUT_WORDS > rt.outs_wanted)
			rt.outs_wanted = rt.outs_used + mesh->vertex_count * XGPU_SPIRV_RT_SKIN_OUT_WORDS;
		return 0;
	}
	object->vertex_count = mesh->vertex_count;
	return 1;
}

/* sleeping skinned BLAS rebuild: after enough refits (e.g. a ragdoll collapse),
once poses stop changing for RT_SKIN_SLEEP_FRAMES consecutive frames, run a
one-shot full MODE_BUILD_KHR (at most RT_SKIN_REBUILD_BUDGET per frame) */
#define RT_SKIN_SLEEP_REFITS 12u
#define RT_SKIN_SLEEP_FRAMES 8u
#define RT_SKIN_REBUILD_BUDGET 2u

/* a skinned object's structure's geometries and build (its own buffer made
the first time: building, else refitting unless full_rebuild requests a fresh
MODE_BUILD_KHR in place) */
static VkBuildAccelerationStructureFlagsKHR rt_blas_data_access_flag(void)
{
#ifdef VK_KHR_ray_tracing_position_fetch
	struct xgpu_vulkan_capabilities caps;

	xgpu_vulkan_capabilities(&caps);
	return caps.ray_tracing_position_fetch ? VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_DATA_ACCESS_BIT_KHR : 0;
#else
	return 0;
#endif
}

static void rt_skinned_geometry(const struct rt_mesh *mesh, const struct rt_skinned *object, int full_rebuild,
	VkAccelerationStructureGeometryKHR geometries[2], VkAccelerationStructureBuildRangeInfoKHR ranges[2],
	VkAccelerationStructureBuildGeometryInfoKHR *info, uint32_t primitives[2])
{
	uint32_t index, count = mesh->opaque_count < mesh->count ? 2 : 1;
	int update = object->built && !full_rebuild;

	primitives[0] = mesh->opaque_count;
	primitives[1] = mesh->count - mesh->opaque_count;
	memset(geometries, 0, sizeof(*geometries) * 2);
	memset(ranges, 0, sizeof(*ranges) * 2);
	for (index = 0; index < count; index++)
	{
		geometries[index].sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
		geometries[index].geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
		geometries[index].geometry.triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
		geometries[index].geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
		geometries[index].geometry.triangles.vertexData.deviceAddress = rt.outs[rt.outs_parity].address + (VkDeviceSize)object->out_at * 4u;
		/* (each vertex's position first, its normal and tangent after it) */
		geometries[index].geometry.triangles.vertexStride = XGPU_SPIRV_RT_SKIN_OUT_WORDS * 4u;
		geometries[index].geometry.triangles.maxVertex = mesh->vertex_count - 1;
		geometries[index].geometry.triangles.indexType = VK_INDEX_TYPE_UINT32;
		geometries[index].geometry.triangles.indexData.deviceAddress = mesh->corners.address;
		/* Wave 69: Opaque Geometry 0 never invokes any-hit shaders; omitting NO_DUPLICATE_ANY_HIT
		 * unlocks BVH spatial splits on opaque BSP & models for faster ray traversal. */
		geometries[index].flags = index == 0 ? VK_GEOMETRY_OPAQUE_BIT_KHR :
			VK_GEOMETRY_NO_DUPLICATE_ANY_HIT_INVOCATION_BIT_KHR;
		/* (its alpha-tested triangles' micromap, once made) */
		if (index == 1 && mesh->omm == RT_OMM_MADE)
			geometries[index].geometry.triangles.pNext = &mesh->micromap_link;
		ranges[index].primitiveCount = primitives[index];
		ranges[index].primitiveOffset = index ? primitives[0] * 12u : 0;
	}
	memset(info, 0, sizeof(*info));
	info->sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
	info->type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
	/* Animated skinned character BLASes are small (~500-2500 tris) and refit frequently;
	 * PREFER_FAST_BUILD avoids heavy static-world SAH cost on every update/rebuild. */
	info->flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR |
		VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR | rt_blas_data_access_flag();
	info->mode = update ? VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR :
		VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
	info->srcAccelerationStructure = update ? object->structure : VK_NULL_HANDLE;
	info->dstAccelerationStructure = object->structure;
	info->geometryCount = count;
	info->pGeometries = geometries;
}

/* (the GPU time of the last frame's skinning, once written: averaged and
logged every RT_SKIN_LOGGED frames) */
static void rt_skin_time_read(void)
{
	uint64_t stamps[2];

	if (!rt.skin_timed || xgpu_vulkan_completed() < rt.skin_timed_serial ||
		rt.query_results(rt.device, rt.skin_times, 0, 2, sizeof(stamps), stamps, sizeof(stamps[0]), VK_QUERY_RESULT_64_BIT) !=
			VK_SUCCESS)
		return;
	rt.skin_timed = 0;
	rt.skin_ms += (double)(stamps[1] - stamps[0]) * (double)rt.timestamp_period * 1.0e-6;
	if (++rt.skin_samples >= RT_SKIN_LOGGED / 4u)
	{
		host_logf(HOST_LOG_INFO, "vulkan: the ray-traced scene's skinned objects: %.1f a frame, %.1f skinned and refit, "
			"%.3f ms of GPU time a frame they are (%u kept)", (double)rt.skin_objects / (double)rt.skin_counted,
			(double)rt.skin_refits / (double)rt.skin_counted, rt.skin_ms / (double)rt.skin_samples, rt.skinned_count);
		rt.skin_ms = 0.0;
		rt.skin_samples = rt.skin_objects = rt.skin_refits = rt.skin_counted = 0;
	}
}

/* the skinned objects whose poses changed skinned (those whose skinning
transforms changed) and their structures built or refit, in the early
commands, before the scene that names them; one that finds no room yet
skinned at the next build (rt.skin_due kept) */
static int rt_skinning_same(const float a[][3][4], const float b[][3][4], uint32_t count, float rot_eps, float pos_eps)
{
	uint32_t node;
	int row, col;

	for (node = 0; node < count; node++)
	{
		for (row = 0; row < 3; row++)
		{
			for (col = 0; col < 3; col++)
			{
				if (fabsf(a[node][row][col] - b[node][row][col]) > rot_eps)
					return 0;
			}
			if (fabsf(a[node][row][3] - b[node][row][3]) > pos_eps)
				return 0;
		}
	}
	return 1;
}

static VkPipelineStageFlags rt_ser_stage_bit(void)
{
	struct xgpu_vulkan_capabilities caps;

	xgpu_vulkan_capabilities(&caps);
	return caps.ray_tracing_ser ? VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR : 0u;
}

static void rt_skin(VkCommandBuffer commands)
{
	VkAccelerationStructureBuildGeometryInfoKHR infos[XGPU_WORLD_RT_POSES];
	VkAccelerationStructureGeometryKHR geometries[XGPU_WORLD_RT_POSES][2];
	VkAccelerationStructureBuildRangeInfoKHR ranges[XGPU_WORLD_RT_POSES][2];
	const VkAccelerationStructureBuildRangeInfoKHR *range_pointers[XGPU_WORLD_RT_POSES];
	VkDeviceSize scratch_offsets[XGPU_WORLD_RT_POSES], scratch_bytes = 0;
	struct rt_skinned *job_objects[XGPU_WORLD_RT_POSES];
	int job_built[XGPU_WORLD_RT_POSES];
	uint32_t job_refits[XGPU_WORLD_RT_POSES];
	uint8_t job_needs_rebuild[XGPU_WORLD_RT_POSES];
	uint8_t job_first_frame[XGPU_WORLD_RT_POSES];
	VkBufferCopy sync_copies[RT_SKINNED], init_copies[XGPU_WORLD_RT_POSES];
	uint32_t sync_copy_count = 0, init_copy_count = 0;
	uint32_t jobs = 0, blas_jobs = 0, interp_count = 0, most = 0, matrices_at = XGPU_WORLD_RT_POSES * 4u, frame_slot, index, posed = 0;
	uint32_t *words, *interp_words = NULL;
	uint32_t parity = rt.outs_parity, prev_parity = parity ^ 1u;
	uint64_t serial = xgpu_vulkan_serial(), done = xgpu_vulkan_completed();
	struct xgpu_vulkan_capabilities skin_caps;
	uint32_t rebuild_budget;
	VkMemoryBarrier barrier;
	int timed = 0, interp_ready = 0;

	xgpu_vulkan_capabilities(&skin_caps);
	rebuild_budget = skin_caps.pt_recommended ? RT_SKIN_REBUILD_BUDGET : 1u;

	rt_skin_time_read();
	if ((!rt.skin_due && !(rt.outs_sync_serial && rt.outs_sync_serial < serial)) || !rt_skin_pipeline_make())
		return;
	rt.skin_due = 0;
	if (rt.skin_rebuild_serial != serial)
	{
		rt.skin_rebuild_serial = serial;
		rt.skin_rebuild_count = 0;
	}
	/* (double-buffered unified skinning outputs rt.outs[0..1], made or grown
	together with VERTEX_BUFFER_BIT for Stage 3 unified raster/VisBuf/PT plus
	TRANSFER bits for first-frame init & stationary buffer sync copies) */
	if (!rt.outs[0].buffer || !rt.outs[1].buffer || (VkDeviceSize)rt.outs_wanted * 4u > rt.outs[0].size)
	{
		uint32_t out_words = rt_skin_words(rt.outs_wanted, 0, RT_SKIN_OUTS);
		VkBufferUsageFlags out_usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
			VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
			VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
			VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
			VK_BUFFER_USAGE_TRANSFER_DST_BIT;
		struct rt_buffer grown0, grown1;

		memset(&grown0, 0, sizeof(grown0));
		memset(&grown1, 0, sizeof(grown1));
		if (out_words &&
			rt_buffer_make((VkDeviceSize)out_words * 4u, out_usage, 0, &grown0) &&
			rt_buffer_make((VkDeviceSize)out_words * 4u, out_usage, 0, &grown1))
		{
			if (rt.outs[0].buffer)
				rt_garbage_add(&rt.outs[0], VK_NULL_HANDLE);
			if (rt.outs[1].buffer)
				rt_garbage_add(&rt.outs[1], VK_NULL_HANDLE);
			rt.outs[0] = grown0;
			rt.outs[1] = grown1;
			rt.hit_ssbo_generation++;
			rt.hit_version++;
			for (index = 0; index < rt.skinned_count; index++)
			{
				if (rt.skinned[index]->out_at != RT_NO_OUT)
				{
					rt.skinned[index]->node_count = 0;
					rt.skinned[index]->last_kf_generation = 0;
					rt.skinned[index]->last_skin_serial = 0;
					rt.skinned[index]->out_buf_version[0] = 0;
					rt.skinned[index]->out_buf_version[1] = 0;
					rt.skinned[index]->due = 1;
				}
			}
		}
		else
		{
			if (grown0.buffer)
				rt_buffer_free(&grown0);
			if (grown1.buffer)
				rt_buffer_free(&grown1);
		}
		rt.outs_wanted = 0;
		if (!rt.outs[0].buffer || !rt.outs[1].buffer)
		{
			rt.skin_due = 1;
			return;
		}
	}
	/* (a frame's jobs and matrices no work not yet done reads; the oldest
	waited for where none is) */
	for (frame_slot = 0; frame_slot < RT_SKIN_FRAMES; frame_slot++)
	{
		if (rt.skin_frame_used[frame_slot] < serial && rt.skin_frame_used[frame_slot] <= done)
			break;
	}
	if (frame_slot == RT_SKIN_FRAMES)
	{
		frame_slot = 0;
		for (index = 1; index < RT_SKIN_FRAMES; index++)
		{
			if (rt.skin_frame_used[index] < rt.skin_frame_used[frame_slot])
				frame_slot = index;
		}
		if (rt.skin_frame_used[frame_slot] >= serial)
		{
			rt.skin_due = 1;
			return;
		}
		xgpu_vulkan_wait(rt.skin_frame_used[frame_slot]);
	}
	if (!rt.skin_frames[frame_slot].buffer && !rt_buffer_make((VkDeviceSize)RT_SKIN_FRAME_WORDS * 4u,
		VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, RT_HOST_NEAR, &rt.skin_frames[frame_slot]))
	{
		rt.skin_due = 1;
		return;
	}
	words = rt.skin_frames[frame_slot].mapped;
	/* Lazily ensure GPU bone interp pipeline & per-frame job/root buffers when keyframes exist. */
	if (rt.keyframes.buffer && rt.inv_binds.buffer && rt_bone_interp_pipeline_make())
	{
		if (!rt.interp_jobs[frame_slot].buffer)
			(void)rt_buffer_make((VkDeviceSize)XGPU_WORLD_RT_POSES * RT_INTERP_JOB_WORDS * 4u,
				VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, RT_HOST_NEAR, &rt.interp_jobs[frame_slot]);
		if (!rt.interp_roots[frame_slot].buffer)
			(void)rt_buffer_make((VkDeviceSize)XGPU_WORLD_RT_POSES * 12u * 4u,
				VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, RT_HOST_NEAR, &rt.interp_roots[frame_slot]);
		if (rt.interp_jobs[frame_slot].buffer && rt.interp_jobs[frame_slot].mapped &&
			rt.interp_roots[frame_slot].buffer)
		{
			interp_words = rt.interp_jobs[frame_slot].mapped;
			interp_ready = 1;
		}
	}
	for (index = 0; index < rt.skinned_count; index++)
	{
		struct rt_skinned *object = rt.skinned[index];
		struct rt_mesh *mesh = object->mesh < XGPU_STREAM_WORLD_AO_MESHES ? rt.meshes[object->mesh] : NULL;
		uint32_t node, primitives[2], cadence = 1u, blas_cadence = 1u;
		float transforms[XGPU_WORLD_RT_POSE_NODES][3][4];
		float rot_eps = 1.5e-3f, pos_eps = 1.0e-3f;
		VkAccelerationStructureBuildSizesInfoKHR sizes;
		int full_rebuild = 0, use_gpu_interp = 0, skinned_this_frame = 0, do_blas = 1;

		if (!mesh || !mesh->skinned || !mesh->inverses)
			continue;
		object->in_frustum = (object->first_person || !rt.camera_valid) ? 1 :
			rt_object_in_frustum(mesh, object->root_transform);
		if (!object->due && !object->needs_rebuild && !object->blas_due)
			goto check_sync_copy;
		if (!object->due && !object->blas_due)
		{
			/* (budget sleeping-BLAS full rebuilds per frame; any remaining
			stay queued via needs_rebuild for the next frame's check) */
			if (rt.skin_rebuild_count >= rebuild_budget)
				goto check_sync_copy;
			full_rebuild = 1;
		}
		if (jobs >= XGPU_WORLD_RT_POSES || matrices_at + XGPU_WORLD_RT_POSE_NODES * 12u > RT_SKIN_FRAME_WORDS)
		{
			rt.skin_due = 1;
			goto check_sync_copy;
		}
		/* Distance-adaptive skinning & BLAS refit cadence:
		 * - First-person weapon & visible actors ALWAYS run vertex skinning at cadence = 1
		 *   (~0.02 ms) so Mode 0 hardware raster single-skinning never freezes or loses motion
		 *   vectors on distant visible actors.
		 * - Distant visible actors still step down BLAS refit cadence to 2/4.
		 * - Off-screen casters use tighter cadence 2/4 for both skinning and BLAS refit. */
		if (rt.eye_valid && !object->first_person && object->frame_count > 0u)
		{
			float dx = object->root_transform[0][3] - rt.eye[0];
			float dy = object->root_transform[1][3] - rt.eye[1];
			float dz = object->root_transform[2][3] - rt.eye[2];
			float d2 = dx * dx + dy * dy + dz * dz;

			if (!object->in_frustum)
			{
				float d4 = skin_caps.pt_recommended ? 28.0f : 18.0f;
				float d2_lim = skin_caps.pt_recommended ? 12.0f : 8.0f;

				if (d2 >= d4 * d4)
				{
					rot_eps = 1.0e-2f;
					pos_eps = 8.0e-3f;
					cadence = blas_cadence = 4u;
				}
				else if (d2 >= d2_lim * d2_lim)
				{
					rot_eps = 4.0e-3f;
					pos_eps = 3.0e-3f;
					cadence = blas_cadence = 2u;
				}
			}
			else if (object->built)
			{
				if (!skin_caps.pt_recommended && d2 >= 28.0f * 28.0f)
					blas_cadence = 4u;
				else if (d2 >= (skin_caps.pt_recommended ? 36.0f * 36.0f : 14.0f * 14.0f))
					blas_cadence = 2u;
			}
		}
		do_blas = !object->built || full_rebuild || blas_cadence <= 1u ||
			(uint32_t)(object->owner & (blas_cadence - 1u)) == (uint32_t)(serial & (blas_cadence - 1u)) ||
			serial < object->last_blas_serial || (serial - object->last_blas_serial) >= (uint64_t)blas_cadence;
		if (!object->due && !full_rebuild && object->blas_due && !do_blas)
		{
			rt.skin_due = 1;
			goto check_sync_copy;
		}
		posed++;
		use_gpu_interp = object->gpu_interp && object->kf_slot != RT_NO_OUT &&
			mesh->inv_bind_at != RT_NO_OUT && interp_ready;
		if (use_gpu_interp)
		{
			int kf_same = object->built && object->out_buf_version[parity] != 0 &&
				object->kf_generation == object->last_kf_generation &&
				((object->kf_flags & (XGPU_WORLD_RT_KEYFRAME_SNAP | XGPU_WORLD_RT_KEYFRAME_STILL)) != 0u ||
				fabsf(object->kf_t_frac - object->last_kf_t_frac) < 1.0e-5f);

			if (kf_same && !(object->blas_due && do_blas))
			{
				object->due = 0;
				if (object->blas_due)
					rt.skin_due = 1;
				if (!object->needs_rebuild || rt.skin_rebuild_count >= rebuild_budget)
					goto check_sync_copy;
				full_rebuild = 1;
				do_blas = 1;
			}
			else if (object->built && !full_rebuild && cadence > 1u &&
				(uint32_t)(object->owner & (cadence - 1u)) != (uint32_t)(serial & (cadence - 1u)) &&
				serial >= object->last_skin_serial && (serial - object->last_skin_serial) < (uint64_t)cadence)
			{
				object->due = 1;
				rt.skin_due = 1;
				goto check_sync_copy;
			}
		}
		else
		{
			/* If keyframes arrived on this object but GPU interp shader/buffer is
			unavailable, blend TRS on CPU into object->frames as a graceful fallback. */
			if (object->gpu_interp && object->kf_slot != RT_NO_OUT && rt.keyframes.mapped)
			{
				const struct xgpu_world_rt_trs *slot_trs = (const struct xgpu_world_rt_trs *)
					((const uint32_t *)rt.keyframes.mapped + (size_t)object->kf_slot * RT_KF_SLOT_WORDS);

				for (node = 0; node < object->frame_count; node++)
				{
					rt_trs_to_mat3x4(&slot_trs[node], &slot_trs[XGPU_WORLD_RT_POSE_NODES + node],
						object->kf_t_frac, object->kf_flags, object->kf_pos_offset, object->frames[node]);
				}
			}
			rt_skinning(mesh, object, transforms);
			/* (in the skinning it was last skinned in within epsilon: keep object->last
			unchanged so slow drift accumulates cleanly, unless doing a one-shot
			sleeping BLAS rebuild) */
			if (object->built && object->out_buf_version[parity] != 0 &&
				object->node_count == object->frame_count &&
				rt_skinning_same(object->last, transforms, object->frame_count, rot_eps, pos_eps) &&
				!(object->blas_due && do_blas))
			{
				object->due = 0;
				if (object->blas_due)
					rt.skin_due = 1;
				if (!object->needs_rebuild || rt.skin_rebuild_count >= rebuild_budget)
					goto check_sync_copy;
				full_rebuild = 1;
				do_blas = 1;
			}
			else if (object->built && object->node_count == object->frame_count && !full_rebuild && cadence > 1u &&
				(uint32_t)(object->owner & (cadence - 1u)) != (uint32_t)(serial & (cadence - 1u)) &&
				serial >= object->last_skin_serial && (serial - object->last_skin_serial) < (uint64_t)cadence)
			{
				object->due = 1;
				rt.skin_due = 1;
				goto check_sync_copy;
			}
		}
		if (!rt_skinned_out(object, mesh))
		{
			rt.skin_due = 1;
			continue;
		}
		if (do_blas)
		{
			/* its structure, the first time (or a fresh MODE_BUILD_KHR in place) */
			rt_skinned_geometry(mesh, object, full_rebuild, geometries[blas_jobs], ranges[blas_jobs],
				&infos[blas_jobs], primitives);
			{
				int has_omm = mesh->omm == RT_OMM_MADE;

				if (object->sizes_cached && object->cached_vertex_count == mesh->vertex_count &&
					object->cached_opaque_count == mesh->opaque_count && object->cached_tri_count == mesh->count &&
					object->cached_part_count == infos[blas_jobs].geometryCount && object->cached_omm == has_omm)
				{
					sizes = object->cached_sizes;
				}
				else
				{
					memset(&sizes, 0, sizeof(sizes));
					sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
					rt.sizes(rt.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &infos[blas_jobs],
						primitives, &sizes);
					object->cached_sizes = sizes;
					object->cached_vertex_count = mesh->vertex_count;
					object->cached_opaque_count = mesh->opaque_count;
					object->cached_tri_count = mesh->count;
					object->cached_part_count = infos[blas_jobs].geometryCount;
					object->cached_omm = has_omm;
					object->sizes_cached = 1;
				}
			}
			if (!object->structure)
			{
				VkAccelerationStructureCreateInfoKHR create;
				VkAccelerationStructureDeviceAddressInfoKHR address;

				if (!rt_buffer_make(sizes.accelerationStructureSize, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, 0,
					&object->own))
					continue;
				memset(&create, 0, sizeof(create));
				create.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
				create.buffer = object->own.buffer;
				create.size = sizes.accelerationStructureSize;
				create.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
				if (rt.create(rt.device, &create, NULL, &object->structure) != VK_SUCCESS)
				{
					object->structure = VK_NULL_HANDLE;
					rt_buffer_free(&object->own);
					continue;
				}
				memset(&address, 0, sizeof(address));
				address.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
				address.accelerationStructure = object->structure;
				object->address = rt.structure_address(rt.device, &address);
				object->bytes = sizes.accelerationStructureSize;
				rt_live_bytes(object->bytes, 0);
				infos[blas_jobs].dstAccelerationStructure = object->structure;
			}
			scratch_offsets[blas_jobs] = scratch_bytes;
			scratch_bytes += (((object->built && !full_rebuild) ? sizes.updateScratchSize : sizes.buildScratchSize) +
				rt.scratch_alignment - 1) & ~(VkDeviceSize)(rt.scratch_alignment - 1);
			range_pointers[blas_jobs] = ranges[blas_jobs];
			/* (built now, refit from the next; or one-shot full rebuild on sleep) */
			infos[blas_jobs].mode = (object->built && !full_rebuild) ? VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR :
				VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
			blas_jobs++;
		}
		/* Skinning job header in skin_frames[frame_slot] (shared by both GPU-interp and CPU-posed jobs). */
		words[jobs * 4u] = mesh->rest_at;
		words[jobs * 4u + 1u] = mesh->vertex_count;
		words[jobs * 4u + 2u] = matrices_at;
		words[jobs * 4u + 3u] = object->out_at;
		if (use_gpu_interp)
		{
			uint32_t *jb = &interp_words[interp_count * RT_INTERP_JOB_WORDS];

			jb[0] = mesh->inv_bind_at;
			jb[1] = object->kf_slot * RT_KF_SLOT_WORDS;
			jb[2] = matrices_at;
			jb[3] = interp_count * 12u;
			jb[4] = object->frame_count;
			jb[5] = object->kf_flags;
			memcpy(&jb[6], &object->kf_t_frac, 4);
			memcpy(&jb[7], &object->kf_pos_offset[0], 4);
			memcpy(&jb[8], &object->kf_pos_offset[1], 4);
			memcpy(&jb[9], &object->kf_pos_offset[2], 4);
			jb[10] = 0u;
			jb[11] = 0u;
			interp_count++;
			object->kf_used_serial = serial;
			object->last_kf_generation = object->kf_generation;
			object->last_kf_t_frac = object->kf_t_frac;
			object->last_kf_flags = object->kf_flags;
			object->node_count = object->frame_count;
		}
		else
		{
			memset(&words[matrices_at], 0, XGPU_WORLD_RT_POSE_NODES * 48u);
			memcpy(&words[matrices_at], transforms, object->frame_count * 48u);
			for (node = object->frame_count; node < XGPU_WORLD_RT_POSE_NODES; node++)
				memcpy(&words[matrices_at + node * 12u], transforms[0], 48u);
			memcpy(object->last, transforms, object->frame_count * 48u);
			object->node_count = object->frame_count;
		}
		matrices_at += XGPU_WORLD_RT_POSE_NODES * 12u;
		object->last_skin_serial = serial;
		object->due = 0;
		if (mesh->vertex_count > most)
			most = mesh->vertex_count;
		job_objects[jobs] = object;
		job_built[jobs] = object->built;
		job_refits[jobs] = object->refit_count;
		job_needs_rebuild[jobs] = object->needs_rebuild;
		/* First frame of a new object (or after outs growth): copy outs[parity] -> outs[prev_parity]
		after skinning so newly created objects never emit garbage motion vectors. */
		job_first_frame[jobs] = (!object->built || object->out_buf_version[prev_parity] == 0) ? 1u : 0u;
		if (do_blas)
		{
			if (full_rebuild)
			{
				object->refit_count = 0;
				object->static_frames = 0;
				object->needs_rebuild = 0;
				rt.skin_rebuild_count++;
			}
			else if (object->built)
			{
				object->refit_count++;
				object->static_frames = 0;
				object->needs_rebuild = 0;
			}
			else
			{
				object->refit_count = 0;
				object->static_frames = 0;
				object->needs_rebuild = 0;
			}
			object->last_blas_serial = serial;
			object->blas_due = 0;
		}
		else
		{
			object->static_frames = 0;
			object->blas_due = 1;
			rt.skin_due = 1;
		}
		/* (its structure named from now on: rt_skinned_address) */
		if (!object->built)
			rt.instances_serial++;
		object->built = 1;
		object->skin_version = ++rt.skin_ver_counter;
		object->out_buf_version[parity] = object->skin_version;
		skinned_this_frame = 1;
		jobs++;

	check_sync_copy:
		/* If this object was NOT skinned this frame, ensure rt.outs[parity] holds
		its current vertices (copied from rt.outs[prev_parity] once when transitioning
		from moving to stationary, zero work on subsequent stationary frames). */
		if (!skinned_this_frame && object->built && object->out_at != RT_NO_OUT &&
			object->out_buf_version[parity] != object->skin_version &&
			object->out_buf_version[prev_parity] == object->skin_version &&
			sync_copy_count < RT_SKINNED)
		{
			sync_copies[sync_copy_count].srcOffset = (VkDeviceSize)object->out_at * 4u;
			sync_copies[sync_copy_count].dstOffset = (VkDeviceSize)object->out_at * 4u;
			sync_copies[sync_copy_count].size = (VkDeviceSize)object->vertex_count * XGPU_SPIRV_RT_SKIN_OUT_WORDS * 4u;
			sync_copy_count++;
			object->out_buf_version[parity] = object->skin_version;
		}
	}
	rt.skin_objects += posed;
	rt.skin_refits += jobs;
	rt.skin_counted++;
	/* (any newly skinned object will need a 1-shot sync on the next frame serial if it stops moving) */
	rt.outs_sync_serial = jobs > 0 ? serial : 0;
	if (!jobs && !sync_copy_count)
		return;
	if (sync_copy_count > 0)
	{
		memset(&barrier, 0, sizeof(barrier));
		barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
		barrier.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR |
			VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT;
		barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		rt.barrier(commands, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
			VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR |
			VK_PIPELINE_STAGE_VERTEX_INPUT_BIT,
			VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &barrier, 0, NULL, 0, NULL);
		rt.copy_buffer(commands, rt.outs[prev_parity].buffer, rt.outs[parity].buffer, sync_copy_count, sync_copies);
		barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR |
			VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT;
		rt.barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
			VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
			VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR | VK_PIPELINE_STAGE_VERTEX_INPUT_BIT,
			0, 1, &barrier, 0, NULL, 0, NULL);
	}
	if (!jobs)
		return;
	/* (none of them traced where its build cannot be recorded) */
	/* (the refits' scratch, made larger as it must be; its last use ordered
	before this by the barrier below, which takes in all earlier work) */
	if (blas_jobs > 0 && scratch_bytes + rt.scratch_alignment > rt.skin_scratch.size)
	{
		if (rt.skin_scratch.buffer)
			rt_garbage_add(&rt.skin_scratch, VK_NULL_HANDLE);
		if (!rt_buffer_make((scratch_bytes + rt.scratch_alignment) * 2u, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 0,
			&rt.skin_scratch))
		{
			/* (the objects built for the first time now have no structure
			to trace; the rest keep their last; all skinned again at the
			next build) */
			memset(&rt.skin_scratch, 0, sizeof(rt.skin_scratch));
			rt.instances_serial++;
			for (index = 0; index < jobs; index++)
			{
				job_objects[index]->built = job_built[index];
				job_objects[index]->refit_count = job_refits[index];
				job_objects[index]->needs_rebuild = job_needs_rebuild[index];
				job_objects[index]->node_count = 0;
				job_objects[index]->last_kf_generation = 0;
				job_objects[index]->out_buf_version[parity] = 0;
				job_objects[index]->last_skin_serial = 0;
				job_objects[index]->due = 1;
			}
			rt.skin_due = 1;
			return;
		}
	}
	for (index = 0; index < blas_jobs; index++)
	{
		infos[index].scratchData.deviceAddress = ((rt.skin_scratch.address + rt.scratch_alignment - 1) &
			~(VkDeviceAddress)(rt.scratch_alignment - 1)) + scratch_offsets[index];
	}
	if (rt.skin_times && !rt.skin_timed)
	{
		rt.reset_queries(commands, rt.skin_times, 0, 2);
		rt.timestamp(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, rt.skin_times, 0);
		timed = 1;
	}
	/* (flush any pending GPU copies from earlier rest buffer growths into
	the current rt.rests before the skinning compute pass reads it) */
	if (rt.rests_copy_count)
	{
		memset(&barrier, 0, sizeof(barrier));
		barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
		barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
		rt.barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &barrier, 0,
			NULL, 0, NULL);
		for (index = 0; index < rt.rests_copy_count; index++)
		{
			VkBufferCopy copy;

			memset(&copy, 0, sizeof(copy));
			copy.srcOffset = rt.rests_copies[index].offset;
			copy.dstOffset = rt.rests_copies[index].offset;
			copy.size = rt.rests_copies[index].size;
			rt.copy_buffer(commands, rt.rests_copies[index].src.buffer, rt.rests.buffer, 1, &copy);
			rt_garbage_add(&rt.rests_copies[index].src, VK_NULL_HANDLE);
		}
		memset(rt.rests_copies, 0, sizeof(rt.rests_copies));
		rt.rests_copy_count = 0;
		barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
		rt.barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &barrier, 0,
			NULL, 0, NULL);
	}
	/* (the output and scratch no earlier build reads or writes still, nor
	an earlier light pass's draw or kernel reads: a hit's corners,
	lt/hit_skinned.glsl) */
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR |
		VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT;
	barrier.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
	rt.barrier(commands, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
		VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_INPUT_BIT,
		VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, 0, 1, &barrier, 0, NULL,
		0, NULL);
	/* Pass 1: GPU bone interpolation (rt_bone_interp.comp) writes skin_local matrices
	directly into skin_frames[frame_slot] for all GPU-interpolated jobs. */
	if (interp_count > 0)
	{
		VkDescriptorBufferInfo ibufs[5];
		VkWriteDescriptorSet iwrite;

		memset(ibufs, 0, sizeof(ibufs));
		ibufs[0].buffer = rt.interp_jobs[frame_slot].buffer;
		ibufs[1].buffer = rt.inv_binds.buffer;
		ibufs[2].buffer = rt.keyframes.buffer;
		ibufs[3].buffer = rt.skin_frames[frame_slot].buffer;
		ibufs[4].buffer = rt.interp_roots[frame_slot].buffer;
		for (index = 0; index < 5u; index++)
			ibufs[index].range = VK_WHOLE_SIZE;
		memset(&iwrite, 0, sizeof(iwrite));
		iwrite.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		iwrite.dstSet = rt.interp_sets[frame_slot];
		iwrite.dstBinding = 0;
		iwrite.descriptorCount = 5;
		iwrite.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		iwrite.pBufferInfo = ibufs;
		rt.update_sets(rt.device, 1, &iwrite, 0, NULL);
		rt.bind_pipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, rt.interp_pipeline);
		rt.bind_sets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, rt.interp_pipeline_layout, 0, 1,
			&rt.interp_sets[frame_slot], 0, NULL);
		rt.dispatch(commands, 1, interp_count, 1);
		/* Ensure bone-interp writes to skin_frames[frame_slot] are visible to rt_skin. */
		memset(&barrier, 0, sizeof(barrier));
		barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
		barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
		barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
		rt.barrier(commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
			0, 1, &barrier, 0, NULL, 0, NULL);
	}
	/* Pass 2: Unified GPU vertex skinning (xgpu_spirv_rt_skin) into rt.outs[parity]. */
	{
		VkDescriptorBufferInfo buffers[3];
		VkWriteDescriptorSet write;

		memset(buffers, 0, sizeof(buffers));
		buffers[0].buffer = rt.rests.buffer;
		buffers[1].buffer = rt.skin_frames[frame_slot].buffer;
		buffers[2].buffer = rt.outs[parity].buffer;
		for (index = 0; index < 3; index++)
			buffers[index].range = VK_WHOLE_SIZE;
		memset(&write, 0, sizeof(write));
		write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		write.dstSet = rt.skin_sets[frame_slot];
		write.dstBinding = 0;
		write.descriptorCount = 3;
		write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		write.pBufferInfo = buffers;
		rt.update_sets(rt.device, 1, &write, 0, NULL);
	}
	rt.bind_pipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, rt.skin_pipeline);
	rt.bind_sets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, rt.skin_pipeline_layout, 0, 1, &rt.skin_sets[frame_slot], 0,
		NULL);
	rt.dispatch(commands, (most + XGPU_VULKAN_RT_SKIN_GROUP - 1) / XGPU_VULKAN_RT_SKIN_GROUP, jobs, 1);
	rt.skin_frame_used[frame_slot] = serial;
	/* (skinned before the builds, shaders, vertex input, or first-frame init copies read them) */
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR |
		VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
	rt.barrier(commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR |
		VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
		VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_INPUT_BIT |
		VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &barrier, 0, NULL, 0, NULL);
	/* Initialize rt.outs[prev_parity] for brand-new objects so frame 0 produces zero motion vectors. */
	for (index = 0; index < jobs; index++)
	{
		if (job_first_frame[index])
		{
			struct rt_skinned *object = job_objects[index];

			init_copies[init_copy_count].srcOffset = (VkDeviceSize)object->out_at * 4u;
			init_copies[init_copy_count].dstOffset = (VkDeviceSize)object->out_at * 4u;
			init_copies[init_copy_count].size = (VkDeviceSize)object->vertex_count * XGPU_SPIRV_RT_SKIN_OUT_WORDS * 4u;
			init_copy_count++;
			object->out_buf_version[prev_parity] = object->skin_version;
		}
	}
	if (init_copy_count > 0)
	{
		rt.copy_buffer(commands, rt.outs[parity].buffer, rt.outs[prev_parity].buffer, init_copy_count, init_copies);
		barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT;
		rt.barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
			VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
			VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, 0, 1, &barrier, 0, NULL, 0, NULL);
	}
	if (blas_jobs > 0)
	{
		rt.build(commands, blas_jobs, infos, range_pointers);
		/* (built before the scene that names them) */
		barrier.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
		barrier.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
		rt.barrier(commands, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
			VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
			rt_ser_stage_bit(),
			0, 1, &barrier, 0, NULL, 0, NULL);
	}
	if (timed)
	{
		rt.timestamp(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, rt.skin_times, 1);
		rt.skin_timed = 1;
		rt.skin_timed_serial = serial;
	}
}

/* a skinned instance's object's structure's address (0: none, or not yet
built): its key's (its pad), of its mesh */
static VkDeviceAddress rt_skinned_address(const struct xgpu_world_ao_instance *given)
{
	const struct rt_skinned *object = given->pad ? rt_skinned_find(given->pad) : NULL;

	return object && object->mesh == given->mesh && object->built ? object->address : 0;
}

/* a mesh's temporary build-input staging bytes: unindexed meshes copy their
triangles; indexed meshes build directly from rt.hit_buffer (0 bytes staged) */
static VkDeviceSize rt_mesh_input_bytes(const struct rt_mesh *mesh)
{
	if (mesh->indexed)
		return 0;
	return ((VkDeviceSize)mesh->count * 36u + 15u) & ~(VkDeviceSize)15u;
}

static int rt_omm_ready(const struct rt_mesh *mesh);

/* the meshes not yet built, built in one call into the early commands (a
mesh that cannot be is left out from then on). Under live gameplay
(!rt_settling), always build structure meshes immediately so level geometry
never misses a frame, and budget non-structure dynamic batches across frames. */
static void rt_meshes_build(VkCommandBuffer commands)
{
	VkAccelerationStructureBuildGeometryInfoKHR *infos = NULL;
	VkAccelerationStructureGeometryKHR *geometries = NULL;
	VkAccelerationStructureBuildRangeInfoKHR *ranges = NULL;
	const VkAccelerationStructureBuildRangeInfoKHR **range_pointers = NULL;
	struct rt_buffer vertices, scratch;
	VkDeviceSize vertex_bytes = 0, scratch_bytes = 0, *scratch_offsets = NULL, built_bytes = 0, largest_bytes = 0;
	uint32_t *selected = NULL, selected_count = 0, selected_triangles = 0;
	unsigned char required[XGPU_STREAM_WORLD_AO_MESHES];
	uint32_t id, count = 0, index, triangles = 0, largest = 0, s;
	VkMemoryBarrier barrier;
	int logged, own, alloc_ok = 0;
	uint32_t geometry_count = 0;

	if (!rt.pending)
		return;
	memset(&vertices, 0, sizeof(vertices));
	memset(&scratch, 0, sizeof(scratch));
	memset(required, 0, sizeof(required));
	if (!rt_settling)
	{
		for (index = 0; index < rt.given_count; index++)
		{
			uint32_t mid = rt.given[index].mesh;

			if (rt.given[index].kind == XGPU_WORLD_AO_INSTANCE_STRUCTURE && mid < XGPU_STREAM_WORLD_AO_MESHES)
				required[mid] = 1;
		}
	}
	selected = malloc(rt.pending * sizeof(*selected));
	if (!selected)
		goto done;
	if (rt_settling)
	{
		for (id = 1; id < XGPU_STREAM_WORLD_AO_MESHES && selected_count < rt.pending; id++)
		{
			if (rt.meshes[id] && !rt.meshes[id]->skinned && !rt.meshes[id]->built)
				selected[selected_count++] = id;
		}
	}
	else
	{
		/* Pass 1: all structure & large meshes (never defer level geometry). */
		for (id = 1; id < XGPU_STREAM_WORLD_AO_MESHES && selected_count < rt.pending; id++)
		{
			struct rt_mesh *mesh = rt.meshes[id];

			if (!mesh || mesh->skinned || mesh->built)
				continue;
			if (required[id] || mesh->count >= RT_OWN_TRIANGLES)
			{
				selected[selected_count++] = id;
				selected_triangles += mesh->count;
			}
		}
		/* Pass 2: remaining dynamic/glow/pane meshes up to live-frame budget
		(always build at least 1 mesh so progress is guaranteed). */
		for (id = 1; id < XGPU_STREAM_WORLD_AO_MESHES && selected_count < rt.pending; id++)
		{
			struct rt_mesh *mesh = rt.meshes[id];

			if (!mesh || mesh->skinned || mesh->built || required[id] || mesh->count >= RT_OWN_TRIANGLES)
				continue;
			if (selected_count > 0 && (selected_count >= 16u || selected_triangles >= 16384u))
				break;
			selected[selected_count++] = id;
			selected_triangles += mesh->count;
		}
	}
	if (!selected_count)
	{
		alloc_ok = 1;
		goto done;
	}
	/* (the meshes' structures and addresses as the instances name them) */
	rt.instances_serial++;
	infos = calloc(selected_count, sizeof(*infos));
	/* (two geometries a mesh at most: an indexed one's opaque and
	alpha-tested triangles) */
	geometries = calloc(selected_count * 2u, sizeof(*geometries));
	ranges = calloc(selected_count * 2u, sizeof(*ranges));
	range_pointers = calloc(selected_count, sizeof(*range_pointers));
	scratch_offsets = calloc(selected_count, sizeof(*scratch_offsets));
	if (!infos || !geometries || !ranges || !range_pointers || !scratch_offsets)
		goto done;
	for (s = 0; s < selected_count; s++)
		vertex_bytes += rt_mesh_input_bytes(rt.meshes[selected[s]]);
	if (vertex_bytes && !rt_buffer_make(vertex_bytes, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, 1,
		&vertices))
		goto done;
	alloc_ok = 1;
	vertex_bytes = 0;
	for (s = 0; s < selected_count; s++)
	{
		struct rt_mesh *mesh = rt.meshes[selected[s]];
		const uint32_t *record;
		VkAccelerationStructureBuildSizesInfoKHR sizes;
		VkAccelerationStructureCreateInfoKHR create;
		VkAccelerationStructureDeviceAddressInfoKHR address;
		VkAccelerationStructureGeometryKHR *geometry = &geometries[geometry_count];
		VkAccelerationStructureBuildGeometryInfoKHR *info = &infos[count];
		uint32_t primitives[2], geometry_index, mesh_geometries;

		if (!mesh || mesh->built)
			continue;
		record = mesh->indexed ? &rt.hit_words[RT_HIT_MESH + selected[s] * 4u] : NULL;
		/* (left out from now on, whether it is built or not) */
		mesh->built = 1;
		/* its geometries: a mesh of triangles' one, an indexed one's opaque
		triangles (geometry 0, opaque: never a ray's candidate) and, where
		it has them, its alpha-tested ones (geometry 1, which the pass's
		candidate loop tests), built directly from rt.hit_buffer */
		mesh_geometries = mesh->indexed && mesh->opaque_count < mesh->count ? 2 : 1;
		primitives[0] = mesh->indexed ? mesh->opaque_count : mesh->count;
		primitives[1] = mesh->count - primitives[0];
		for (geometry_index = 0; geometry_index < mesh_geometries; geometry_index++)
		{
			VkAccelerationStructureGeometryKHR *each = &geometry[geometry_index];

			each->sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
			each->geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
			each->geometry.triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
			each->geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
			each->geometry.triangles.vertexStride = 12;
			if (mesh->indexed)
			{
				each->geometry.triangles.vertexData.deviceAddress = rt.hit_buffer.address +
					(VkDeviceSize)(record[2] + (mesh->count + 1u) / 2u) * 4u;
				each->geometry.triangles.maxVertex = mesh->vertex_count - 1;
				each->geometry.triangles.indexType = VK_INDEX_TYPE_UINT32;
				each->geometry.triangles.indexData.deviceAddress = rt.hit_buffer.address +
					(VkDeviceSize)record[0] * 4u;
			}
			else
			{
				each->geometry.triangles.vertexData.deviceAddress = vertices.address + vertex_bytes;
				each->geometry.triangles.maxVertex = mesh->count * 3 - 1;
				each->geometry.triangles.indexType = VK_INDEX_TYPE_NONE_KHR;
			}
			each->flags = geometry_index == 0 ? VK_GEOMETRY_OPAQUE_BIT_KHR :
				VK_GEOMETRY_NO_DUPLICATE_ANY_HIT_INVOCATION_BIT_KHR;
			/* (its alpha-tested triangles' micromap, once made) */
			if (geometry_index == 1 && mesh->omm == RT_OMM_MADE)
				each->geometry.triangles.pNext = &mesh->micromap_link;
			ranges[geometry_count + geometry_index].primitiveCount = primitives[geometry_index];
			/* (the alpha-tested ones' corners after the opaque ones', in bytes) */
			ranges[geometry_count + geometry_index].primitiveOffset = geometry_index ? primitives[0] * 12u : 0;
		}
		if (!mesh->indexed)
		{
			memcpy((unsigned char *)vertices.mapped + vertex_bytes, mesh->triangles, (size_t)mesh->count * 36u);
			vertex_bytes += rt_mesh_input_bytes(mesh);
		}
		own = mesh->count >= RT_OWN_TRIANGLES;
		info->sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
		info->type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
		info->flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR |
			(own && rt.compacted_sizes ? VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR : 0) |
			rt_blas_data_access_flag();
		info->mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
		info->geometryCount = mesh_geometries;
		info->pGeometries = geometry;
		memset(&sizes, 0, sizeof(sizes));
		sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
		rt.sizes(rt.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, info, primitives, &sizes);
		memset(&create, 0, sizeof(create));
		create.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
		create.size = sizes.accelerationStructureSize;
		create.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
		if (own)
		{
			if (rt_buffer_make(sizes.accelerationStructureSize, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, 0,
				&mesh->own))
				create.buffer = mesh->own.buffer;
		}
		else if (!rt_storage_take(sizes.accelerationStructureSize, &create.buffer, &create.offset))
			create.buffer = VK_NULL_HANDLE;
		if (!create.buffer || rt.create(rt.device, &create, NULL, &mesh->structure) != VK_SUCCESS)
		{
			mesh->structure = VK_NULL_HANDLE;
			if (mesh->own.buffer)
				rt_buffer_free(&mesh->own);
			continue;
		}
		mesh->bytes = sizes.accelerationStructureSize;
		rt_live_bytes(mesh->bytes, 0);
		memset(&address, 0, sizeof(address));
		address.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
		address.accelerationStructure = mesh->structure;
		mesh->address = rt.structure_address(rt.device, &address);
		info->dstAccelerationStructure = mesh->structure;
		built_bytes += sizes.accelerationStructureSize;
		triangles += mesh->count;
		if (mesh->count > largest)
		{
			largest = mesh->count;
			largest_bytes = sizes.accelerationStructureSize;
		}
		scratch_offsets[count] = scratch_bytes;
		scratch_bytes += (sizes.buildScratchSize + rt.scratch_alignment - 1) & ~(VkDeviceSize)(rt.scratch_alignment - 1);
		range_pointers[count] = &ranges[geometry_count];
		geometry_count += mesh_geometries;
		count++;
	}
	if (!count)
		goto done;
	if (!rt_buffer_make(scratch_bytes + rt.scratch_alignment, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 0, &scratch))
	{
		/* (none built: their structures let go of, never named) */
		for (index = 0; index < count; index++)
		{
			for (id = 1; id < XGPU_STREAM_WORLD_AO_MESHES; id++)
			{
				if (rt.meshes[id] && rt.meshes[id]->structure == infos[index].dstAccelerationStructure)
				{
					rt_garbage_add(rt.meshes[id]->own.buffer ? &rt.meshes[id]->own : NULL, rt.meshes[id]->structure);
					memset(&rt.meshes[id]->own, 0, sizeof(rt.meshes[id]->own));
					rt.meshes[id]->structure = VK_NULL_HANDLE;
					rt_live_bytes(0, rt.meshes[id]->bytes);
				}
			}
		}
		goto done;
	}
	for (index = 0; index < count; index++)
	{
		VkDeviceAddress at = (scratch.address + rt.scratch_alignment - 1) & ~(VkDeviceAddress)(rt.scratch_alignment - 1);

		infos[index].scratchData.deviceAddress = at + scratch_offsets[index];
	}
	logged = largest >= RT_LOGGED_TRIANGLES;
	if (logged && rt.times && !rt.timed)
	{
		rt.reset_queries(commands, rt.times, 0, 2);
		rt.timestamp(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, rt.times, 0);
	}
	rt.build(commands, count, infos, range_pointers);
	rt.structure_bytes += built_bytes;
	if (logged)
	{
		if (rt.times && !rt.timed)
		{
			rt.timestamp(commands, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, rt.times, 1);
			rt.timed = 1;
			rt.timed_serial = xgpu_vulkan_serial();
		}
		host_logf(HOST_LOG_INFO, "vulkan: the ray-traced scene's meshes built: %u, %u triangles, %.2f MB of structures "
			"(the largest %u triangles, %.2f MB, %.1f B a triangle), %.2f MB of scratch; %.2f MB of meshes built so far, "
			"%.2f MB now (at most %.2f MB)", count, triangles, (double)built_bytes / 1048576.0, largest,
			(double)largest_bytes / 1048576.0, (double)largest_bytes / (double)largest, (double)scratch_bytes / 1048576.0,
			(double)rt.structure_bytes / 1048576.0, (double)rt.live_bytes / 1048576.0, (double)rt.live_most / 1048576.0);
	}
	/* (the meshes built before the scene that names them) */
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
	barrier.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
	rt.barrier(commands, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
		VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
		rt_ser_stage_bit(),
		0, 1, &barrier, 0, NULL, 0, NULL);
done:
	/* (every mesh tried: their triangles let go of, but a posed one's whose
	micromap is yet to be made, which is built again with it; recount pending
	for any meshes deferred by the live-frame budget) */
	rt.pending = 0;
	for (id = 1; id < XGPU_STREAM_WORLD_AO_MESHES; id++)
	{
		struct rt_mesh *mesh = rt.meshes[id];

		if (!mesh)
			continue;
		if (mesh->built && mesh->omm != RT_OMM_WANTED)
		{
			free(mesh->triangles);
			mesh->triangles = NULL;
		}
		else if (alloc_ok && !mesh->skinned && !mesh->built)
			rt.pending++;
	}
	if (vertices.buffer)
		rt_garbage_add(&vertices, VK_NULL_HANDLE);
	if (scratch.buffer)
		rt_garbage_add(&scratch, VK_NULL_HANDLE);
	free(selected);
	free(infos);
	free(geometries);
	free(ranges);
	free(range_pointers);
	free(scratch_offsets);
}

/* the large meshes built (their builds' barrier recorded) and not yet
compacted: their compacted sizes asked, where none are being, read a few
frames later */
static void rt_compaction_ask(VkCommandBuffer commands)
{
	VkAccelerationStructureKHR structures[RT_COMPACTED];
	uint32_t id, count = 0;

	if (!rt.compacted_sizes || rt.compacted_count)
		return;
	for (id = 1; id < XGPU_STREAM_WORLD_AO_MESHES && count < RT_COMPACTED; id++)
	{
		struct rt_mesh *mesh = rt.meshes[id];

		if (!mesh || !mesh->built || !mesh->structure || !mesh->own.buffer || mesh->compaction_asked)
			continue;
		/* Don't waste a compaction copy on a non-OMM BLAS whose OMM is ready to
		replace it on the next frame. */
		if (mesh->omm == RT_OMM_WANTED && rt.micromaps && !rt.omm_failed && rt_omm_ready(mesh))
			continue;
		mesh->compaction_asked = 1;
		mesh->compacting = count + 1;
		structures[count] = mesh->structure;
		rt.compacted_ids[count++] = id;
	}
	if (!count)
		return;
	rt.reset_queries(commands, rt.compacted_sizes, 0, count);
	rt.properties(commands, count, structures, VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR,
		rt.compacted_sizes, 0);
	rt.compacted_count = count;
	rt.compacted_serial = xgpu_vulkan_serial();
}

/* the large meshes whose compacted sizes the GPU has written, copied into
structures of those sizes (in the early commands, before the scene that
names them), the first let go of */
static void rt_meshes_compact(VkCommandBuffer commands)
{
	VkDeviceSize sizes[RT_COMPACTED];
	VkDeviceSize before = 0, after = 0;
	uint32_t index, copied = 0;

	if (rt.query_results(rt.device, rt.compacted_sizes, 0, rt.compacted_count, sizeof(sizes), sizes, sizeof(sizes[0]),
		VK_QUERY_RESULT_64_BIT) != VK_SUCCESS)
	{
		rt.compacted_count = 0;
		return;
	}
	for (index = 0; index < rt.compacted_count; index++)
	{
		uint32_t id = rt.compacted_ids[index];
		struct rt_mesh *mesh = id ? rt.meshes[id] : NULL;
		VkAccelerationStructureCreateInfoKHR create;
		VkCopyAccelerationStructureInfoKHR copy;
		VkAccelerationStructureDeviceAddressInfoKHR address;
		VkAccelerationStructureKHR compact = VK_NULL_HANDLE;
		struct rt_buffer buffer;

		if (!mesh || !mesh->structure || mesh->compacting != index + 1)
			continue;
		mesh->compacting = 0;
		if (!sizes[index] || sizes[index] >= mesh->bytes ||
			!rt_buffer_make(sizes[index], VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, 0, &buffer))
			continue;
		memset(&create, 0, sizeof(create));
		create.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
		create.buffer = buffer.buffer;
		create.size = sizes[index];
		create.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
		if (rt.create(rt.device, &create, NULL, &compact) != VK_SUCCESS)
		{
			rt_buffer_free(&buffer);
			continue;
		}
		memset(&copy, 0, sizeof(copy));
		copy.sType = VK_STRUCTURE_TYPE_COPY_ACCELERATION_STRUCTURE_INFO_KHR;
		copy.src = mesh->structure;
		copy.dst = compact;
		copy.mode = VK_COPY_ACCELERATION_STRUCTURE_MODE_COMPACT_KHR;
		rt.copy(commands, &copy);
		rt_garbage_add_named(&mesh->own, mesh->structure);
		mesh->own = buffer;
		mesh->structure = compact;
		memset(&address, 0, sizeof(address));
		address.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
		address.accelerationStructure = compact;
		mesh->address = rt.structure_address(rt.device, &address);
		before += mesh->bytes;
		after += sizes[index];
		rt_live_bytes(sizes[index], mesh->bytes);
		mesh->bytes = sizes[index];
		copied++;
	}
	rt.compacted_count = 0;
	if (copied)
	{
		VkMemoryBarrier barrier;

		memset(&barrier, 0, sizeof(barrier));
		barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
		barrier.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
		barrier.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
		rt.barrier(commands, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
			VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, 0, 1, &barrier, 0, NULL, 0, NULL);
		/* (the scene built again, naming the compacted ones) */
		rt.given_new = 1;
		rt.instances_serial++;
		host_logf(HOST_LOG_INFO, "vulkan: the ray-traced scene's meshes compacted: %u, %.2f MB to %.2f MB; %.2f MB of "
			"meshes now", copied, (double)before / 1048576.0, (double)after / 1048576.0, (double)rt.live_bytes / 1048576.0);
	}
}

/* ---------- opacity micromaps (VK_EXT_opacity_micromap)

An indexed mesh's alpha-tested triangles (its geometry 1) are candidates:
the pass reads each one's alpha map where a ray meets it (the old light pass's
candidate_taken). Where the device has opacity micromaps, once the maps of
a mesh's alpha-tested triangles are found, each triangle is cut into
micro-triangles (4^level, a micro-triangle about a texel of the map's
largest level: the triangle's area in those texels, to the device's most
levels) and each one's state found by lt/omm.comp from the very maps the
pass reads: opaque where every read inside it passes the test, transparent
where every one fails, unknown otherwise. The hardware then takes or passes
the hits on the first two with no shader, and only the unknown ones are
candidates as before: exact (omm.comp says why). A transparent material's
triangles (glass, water: tinted) stay candidates (their special index
FULLY_UNKNOWN_OPAQUE). The mesh's structure is built again naming its
micromap (a posed one's: kept positions and corners; a skinned one's
objects': built anew at their next skinning). */

static void rt_omm_free(struct rt_mesh *mesh)
{
	free(mesh->omm_uvs);
	free(mesh->omm_materials);
	mesh->omm_uvs = NULL;
	mesh->omm_materials = NULL;
	/* (held as the mesh's structure is, rt_garbage_add_named: the structure
	the current scene may still name was built with the micromap, which
	its traversals read; let go of by the serial alone, its block's range
	could be another's while that scene is drawn) */
	if (mesh->micromap || mesh->micromap_storage.buffer)
	{
		uint32_t at = rt.garbage_count;

		rt_garbage_add_named(mesh->micromap_storage.buffer ? &mesh->micromap_storage : NULL, VK_NULL_HANDLE);
		if (rt.garbage_count == at + 1)
			rt.garbage[at].micromap = mesh->micromap;
		else if (mesh->micromap)
			rt.destroy_micromap(rt.device, mesh->micromap, NULL);
	}
	if (mesh->micromap_indices.buffer)
		rt_garbage_add_named(&mesh->micromap_indices, VK_NULL_HANDLE);
	mesh->micromap = VK_NULL_HANDLE;
	memset(&mesh->micromap_storage, 0, sizeof(mesh->micromap_storage));
	memset(&mesh->micromap_indices, 0, sizeof(mesh->micromap_indices));
	mesh->omm = RT_OMM_NONE;
}

/* a material's alpha map's size (its largest level's texels, 1 by 1 where
it has none: the stand-in's); FALSE where its map is not yet found (its
slot's view the stand-in, or none) */
static int rt_omm_map_levels(uint32_t material, uint32_t *width, uint32_t *height, uint32_t *levels);
static int rt_omm_map_size(uint32_t material, uint32_t *width, uint32_t *height)
{
	uint32_t levels;

	return rt_omm_map_levels(material, width, height, &levels);
}

/* rt_omm_map_size's, and its levels (lt/omm_windows.comp's, the windows'
words of each) */
static int rt_omm_map_levels(uint32_t material, uint32_t *width, uint32_t *height, uint32_t *levels)
{
	const struct xgpu_world_rt_material *kept = &rt.materials_kept[material];
	uint32_t slot = kept->alpha_map < RT_TEXTURE_SLOTS ? kept->alpha_map : RT_TEXTURE_SLOTS - 1;
	struct xgpu_vulkan_image *image;

	*width = *height = *levels = 1;
	/* (slot 0: none, the stand-in read as it always is) */
	if (!slot)
		return 1;
	if (!rt.stand_in || !rt.texture_views[slot] || rt_is_stand_in_view(rt.texture_views[slot]))
		return 0;
	if (rt.textures[slot].source != XGPU_STREAM_SOURCE_TEXTURE && rt.textures[slot].source != XGPU_STREAM_SOURCE_IMAGE)
		return 0;
	image = xgpu_vulkan_textures_get(&rt.textures[slot]);
	if (!image || xgpu_vulkan_image_view(image) != rt.texture_views[slot])
		return 0;
	*width = xgpu_vulkan_image_description(image)->width;
	*height = xgpu_vulkan_image_description(image)->height;
	*levels = xgpu_vulkan_image_description(image)->levels ? xgpu_vulkan_image_description(image)->levels : 1;
	return 1;
}

/* whether a mesh's micromap can be made now (its alpha maps found; allowed
before the mesh's first BLAS build so rt_omm_make + rt_meshes_build produce the
OMM BLAS in a single pass, and never while compaction is under way) */
static int rt_omm_ready(const struct rt_mesh *mesh)
{
	uint32_t index, width, height;

	if (mesh->omm != RT_OMM_WANTED || (!mesh->skinned && mesh->compacting))
		return 0;
	for (index = 0; index < mesh->count - mesh->opaque_count; index++)
	{
		uint32_t material = mesh->omm_materials[index];

		/* (a part's triangles are together: its material asked once) */
		if (index && material == mesh->omm_materials[index - 1u])
			continue;
		if (!(rt.materials_kept[material].flags & XGPU_WORLD_RT_MATERIAL_TRANSPARENT) &&
			!rt_omm_map_size(material, &width, &height))
			return 0;
	}
	return 1;
}

static int rt_omm_due(void)
{
	uint32_t id;

	if (!rt.micromaps || rt.omm_failed)
		return 0;
	for (id = 1; id < XGPU_STREAM_WORLD_AO_MESHES; id++)
	{
		if (rt.meshes[id] && rt_omm_ready(rt.meshes[id]))
			return 1;
	}
	return 0;
}

/* the classifying kernel's pipeline, layout and sets (FALSE: none: no
micromap is made) */
static int rt_omm_pipeline_make(void)
{
	VkShaderModule module, windows_module;
	VkDescriptorSetLayoutBinding bindings[3];
	VkDescriptorSetLayoutCreateInfo layout;
	VkDescriptorSetLayout set_layouts[2];
	VkPipelineLayoutCreateInfo pipeline_layout;
	VkComputePipelineCreateInfo pipeline;
	VkDescriptorPoolSize size;
	VkDescriptorPoolCreateInfo pool;
	VkDescriptorSetLayout layouts[RT_OMM_SETS];
	VkDescriptorSetAllocateInfo allocate;
	uint32_t which;

	if (rt.omm_pipeline)
		return 1;
	if (rt.omm_failed || !rt.create_pipeline_layout || !rt.create_compute || !rt.bind_pipeline || !rt.bind_sets ||
		!rt.dispatch || !rt.fill || !rt.hit_layout || !(module = xgpu_vulkan_lt_kernel("omm.comp")) ||
		!(windows_module = xgpu_vulkan_lt_kernel("omm_windows.comp")))
		goto failed;
	memset(bindings, 0, sizeof(bindings));
	for (which = 0; which < 3; which++)
	{
		bindings[which].binding = which;
		bindings[which].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		bindings[which].descriptorCount = 1;
		bindings[which].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	}
	memset(&layout, 0, sizeof(layout));
	layout.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	layout.bindingCount = 3;
	layout.pBindings = bindings;
	if (rt.create_layout(rt.device, &layout, NULL, &rt.omm_layout) != VK_SUCCESS)
		goto failed;
	set_layouts[0] = rt.omm_layout;
	set_layouts[1] = rt.hit_layout;
	memset(&pipeline_layout, 0, sizeof(pipeline_layout));
	pipeline_layout.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	pipeline_layout.setLayoutCount = 2;
	pipeline_layout.pSetLayouts = set_layouts;
	if (rt.create_pipeline_layout(rt.device, &pipeline_layout, NULL, &rt.omm_pipeline_layout) != VK_SUCCESS)
		goto failed;
	memset(&pipeline, 0, sizeof(pipeline));
	pipeline.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
	pipeline.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	pipeline.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	pipeline.stage.module = module;
	pipeline.stage.pName = "main";
	pipeline.layout = rt.omm_pipeline_layout;
	if (rt.create_compute(rt.device, xgpu_vulkan_pipeline_cache(), 1, &pipeline, NULL, &rt.omm_pipeline) != VK_SUCCESS)
	{
		rt.omm_pipeline = VK_NULL_HANDLE;
		goto failed;
	}
	xgpu_vulkan_pipeline_cache_grew(1);
	/* (the windows' kernel: the same layout and sets, lt/omm_windows.comp) */
	pipeline.stage.module = windows_module;
	if (rt.create_compute(rt.device, xgpu_vulkan_pipeline_cache(), 1, &pipeline, NULL, &rt.omm_windows_pipeline) != VK_SUCCESS)
	{
		rt.omm_windows_pipeline = VK_NULL_HANDLE;
		goto failed;
	}
	xgpu_vulkan_pipeline_cache_grew(1);
	size.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	size.descriptorCount = RT_OMM_SETS * 3u;
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool.maxSets = RT_OMM_SETS;
	pool.poolSizeCount = 1;
	pool.pPoolSizes = &size;
	if (rt.create_pool(rt.device, &pool, NULL, &rt.omm_pool) != VK_SUCCESS)
		goto failed;
	for (which = 0; which < RT_OMM_SETS; which++)
		layouts[which] = rt.omm_layout;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocate.descriptorPool = rt.omm_pool;
	allocate.descriptorSetCount = RT_OMM_SETS;
	allocate.pSetLayouts = layouts;
	if (rt.allocate_sets(rt.device, &allocate, rt.omm_sets) != VK_SUCCESS)
		goto failed;
	return 1;
failed:
	rt.omm_failed = 1;
	host_logf(HOST_LOG_WARN, "vulkan: the ray-traced scene's opacity micromaps cannot be made: alpha-tested triangles "
		"read by the shaders alone");
	if (rt.omm_pipeline)
		rt.destroy_pipeline(rt.device, rt.omm_pipeline, NULL);
	rt.omm_pipeline = VK_NULL_HANDLE;
	if (rt.omm_windows_pipeline)
		rt.destroy_pipeline(rt.device, rt.omm_windows_pipeline, NULL);
	rt.omm_windows_pipeline = VK_NULL_HANDLE;
	return 0;
}

/* a triangle's subdivision level: a micro-triangle about a texel of its
map's largest level (the triangle's area in those texels; 0 where it has
none), and no more micro-triangles than its map has texels (a triangle
over the map repeated many times, a tiled grate's: its states' memory
bounded by its map's, the repeats it spans left unknown where they mix),
to the device's most */
static uint32_t rt_omm_level(const struct rt_mesh *mesh, uint32_t id, uint32_t triangle, uint32_t width, uint32_t height)
{
	const struct xgpu_world_rt_material *kept = &rt.materials_kept[mesh->omm_materials[triangle - mesh->opaque_count]];
	/* (its corners in the hit table's CPU copy: written in
	xgpu_vulkan_rt_mesh_indexed) */
	const uint32_t *corners = &(rt.hit_words + rt.hit_words[RT_HIT_MESH + id * 4u])[triangle * 3u];
	const float *a = &mesh->omm_uvs[corners[0] * 2u], *b = &mesh->omm_uvs[corners[1] * 2u];
	const float *c = &mesh->omm_uvs[corners[2] * 2u];
	double area = fabs((double)(b[0] - a[0]) * (c[1] - a[1]) - (double)(b[1] - a[1]) * (c[0] - a[0])) * 0.5 *
		fabs((double)kept->alpha_scale[0] * kept->alpha_scale[1]) * (double)width * (double)height;
	uint32_t level = 0;

	if (area > (double)width * (double)height)
		area = (double)width * (double)height;
	while (level < rt.micromap_levels && (double)(1u << (2u * level)) < area)
		level++;
	return level;
}

/* a material's windows' set (lt/omm_windows.comp's): the one of its map's
slot and alpha reference (lt/omm.comp's words of its record), made where
none is yet; its words the map's levels' texels, two bits each (FALSE: no
memory) */
static int rt_omm_set_of(uint32_t material, uint32_t width, uint32_t height, uint32_t levels, int32_t *material_set,
	uint32_t *set_material, uint32_t *set_words, uint32_t *set_count)
{
	const struct xgpu_world_rt_material *kept = &rt.materials_kept[material];
	uint32_t slot = kept->alpha_map < RT_TEXTURE_SLOTS ? kept->alpha_map : RT_TEXTURE_SLOTS - 1, index, level;
	uint64_t total = 0;

	for (index = 0; index < *set_count; index++)
	{
		const struct xgpu_world_rt_material *other = &rt.materials_kept[set_material[index]];
		uint32_t other_slot = other->alpha_map < RT_TEXTURE_SLOTS ? other->alpha_map : RT_TEXTURE_SLOTS - 1;

		if (other_slot == slot && !memcmp(&other->alpha_cutoff, &kept->alpha_cutoff, sizeof(kept->alpha_cutoff)))
		{
			material_set[material] = (int32_t)index;
			return 1;
		}
	}
	/* (mip 0 only, matching lt/omm_windows.comp and lt/omm.comp) */
	(void)levels;
	(void)level;
	total = ((uint64_t)width * height + 15u) / 16u;
	if (total > UINT32_MAX / 4u)
		return 0;
	set_material[*set_count] = material;
	set_words[*set_count] = (uint32_t)total;
	material_set[material] = (int32_t)(*set_count)++;
	return 1;
}

/* the micromaps of the meshes whose maps are found, made in the commands
(before the meshes' structures are built: a posed mesh's built again
naming it, in rt_meshes_build; a skinned one's objects' at their next
skinning) */
static void rt_omm_make(VkCommandBuffer commands)
{
	struct rt_buffer states, jobs, triangles, scratch, windows;
	VkMicromapBuildInfoEXT *infos = NULL;
	uint32_t *mesh_of = NULL, mesh_count = 0, job_count = 0, words = 0, id, index, set, row;
	/* (lt/omm_windows.comp's sets: each map and alpha reference the jobs
	use, by a material of it; each material's set) */
	uint32_t *set_material = NULL, *set_words = NULL, set_count = 0, window_words = 0, most_set_words = 0;
	int32_t *material_set = NULL;
	VkDeviceSize scratch_bytes = 0, storage_bytes = 0;
	uint64_t serial = xgpu_vulkan_serial(), done = xgpu_vulkan_completed();
	VkDescriptorSet sets[2];
	VkDescriptorBufferInfo buffers[3];
	VkWriteDescriptorSet writes[3];
	VkMemoryBarrier barrier;
	uint32_t *job_words, *job_set, triangle_at = 0, triangle_base = 0;
	VkMicromapTriangleEXT *triangle_words;

	memset(&windows, 0, sizeof(windows));
	memset(&states, 0, sizeof(states));
	memset(&jobs, 0, sizeof(jobs));
	memset(&triangles, 0, sizeof(triangles));
	memset(&scratch, 0, sizeof(scratch));
	if (!rt_omm_due() || !rt_omm_pipeline_make())
		return;
	for (set = 0; set < RT_OMM_SETS && !(rt.omm_set_used[set] < serial && rt.omm_set_used[set] <= done); set++)
		;
	if (set == RT_OMM_SETS || !(sets[1] = xgpu_vulkan_rt_hit_set()))
		return;
	sets[0] = rt.omm_sets[set];
	/* (the meshes, their jobs and their states' words counted) */
	mesh_of = calloc(XGPU_STREAM_WORLD_AO_MESHES, sizeof(*mesh_of));
	infos = calloc(XGPU_STREAM_WORLD_AO_MESHES, sizeof(*infos));
	/* (a set a material at most) */
	material_set = malloc(XGPU_WORLD_RT_MATERIALS * sizeof(*material_set));
	set_material = malloc(XGPU_WORLD_RT_MATERIALS * sizeof(*set_material));
	set_words = malloc(XGPU_WORLD_RT_MATERIALS * sizeof(*set_words));
	if (!mesh_of || !infos || !material_set || !set_material || !set_words)
		goto done;
	memset(material_set, 0xFF, XGPU_WORLD_RT_MATERIALS * sizeof(*material_set));
	/* Pass 0: prioritize unbuilt structure/BSP meshes so their OMM is built
	BEFORE rt_meshes_build() constructs their first BLAS; Pass 1: other unbuilt
	non-skinned meshes; Pass 2: already-built and skinned meshes awaiting
	deferred OMM upgrade. On live frames (!rt_settling), strictly cap non-BSP
	OMM builds to at most 1 mesh with actual OMM GPU work per frame so combat
	never stalls. */
	{
		unsigned char structure_mesh[XGPU_STREAM_WORLD_AO_MESHES];
		int pass;

		memset(structure_mesh, 0, sizeof(structure_mesh));
		if (!rt_settling)
		{
			for (index = 0; index < rt.given_count; index++)
			{
				uint32_t mid = rt.given[index].mesh;

				if (rt.given[index].kind == XGPU_WORLD_AO_INSTANCE_STRUCTURE && mid < XGPU_STREAM_WORLD_AO_MESHES)
					structure_mesh[mid] = 1;
			}
		}
		for (pass = 0; pass < 3; pass++)
		{
			if (!rt_settling && pass > 0 && (job_count >= 1024u || (job_count > 0u && mesh_count >= 2u) || mesh_count >= 4u))
				break;
			for (id = 1; id < XGPU_STREAM_WORLD_AO_MESHES; id++)
			{
				struct rt_mesh *mesh = rt.meshes[id];
				uint32_t triangle, width, height, levels;

				if (!mesh || !rt_omm_ready(mesh))
					continue;
				if (pass == 0 && (mesh->skinned || mesh->built || !structure_mesh[id]))
					continue;
				if (pass == 1 && (mesh->skinned || mesh->built || structure_mesh[id]))
					continue;
				if (pass == 2 && !mesh->skinned && !mesh->built)
					continue;
				if (!rt_settling && pass > 0 && (job_count >= 1024u || (job_count > 0u && mesh_count >= 2u) || mesh_count >= 4u))
					break;
				for (triangle = mesh->opaque_count; triangle < mesh->count; triangle++)
				{
					uint32_t material = mesh->omm_materials[triangle - mesh->opaque_count];

					if ((rt.materials_kept[material].flags & XGPU_WORLD_RT_MATERIAL_TRANSPARENT) ||
						!rt_omm_map_levels(material, &width, &height, &levels))
						continue;
					if (material_set[material] < 0 && !rt_omm_set_of(material, width, height, levels, material_set,
						set_material, set_words, &set_count))
						goto done;
					job_count++;
					words += ((1u << (2u * rt_omm_level(mesh, id, triangle, width, height))) * 2u + 31u) / 32u;
				}
				mesh_of[mesh_count++] = id;
			}
		}
	}
	for (index = 0; index < set_count; index++)
	{
		window_words += set_words[index];
		most_set_words = set_words[index] > most_set_words ? set_words[index] : most_set_words;
	}
	if (!mesh_count)
		goto done;
	/* (the states in the device's own memory, cleared there: the kernel
	ORs each micro-triangle's state into them, an atomic a write, and the
	builds read them. In the host's memory every one of those atomics
	crossed the bus, hundreds of ms of GPU time for a map's first meshes
	(b30's: 300 ms, the main menu's 22 MB of states: 540 ms) in the first
	frames of play) */
	if (job_count && (!rt_buffer_make((VkDeviceSize)words * 4u, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
		VK_BUFFER_USAGE_MICROMAP_BUILD_INPUT_READ_ONLY_BIT_EXT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, 0, &states) ||
		!rt_buffer_make(((VkDeviceSize)4u + job_count * 5u + set_count * 4u) * 4u, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 1,
			&jobs) ||
		!rt_buffer_make((VkDeviceSize)(window_words ? window_words : 1u) * 4u, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 0,
			&windows) ||
		!rt_buffer_make(((VkDeviceSize)job_count + (VkDeviceSize)(mesh_count + 1u) * RT_OMM_TRIANGLES_ALIGN) *
			sizeof(VkMicromapTriangleEXT), VK_BUFFER_USAGE_MICROMAP_BUILD_INPUT_READ_ONLY_BIT_EXT, 1, &triangles)))
		goto done;
	if (job_count)
	{
		rt.fill(commands, states.buffer, 0, VK_WHOLE_SIZE, 0);
		memset(&barrier, 0, sizeof(barrier));
		barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
		barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
		rt.barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &barrier, 0,
			NULL, 0, NULL);
	}
	job_words = jobs.mapped;
	/* (each job's set after the jobs, then the sets' records:
	lt/omm.comp's Jobs) */
	job_set = job_count ? job_words + 4u + job_count * 4u : NULL;
	if (job_count)
	{
		uint32_t first = 0;

		job_words[2] = set_count;
		job_words[3] = 4u + job_count * 5u;
		for (index = 0; index < set_count; index++)
		{
			job_words[job_words[3] + index * 4u] = set_material[index];
			job_words[job_words[3] + index * 4u + 1u] = first;
			job_words[job_words[3] + index * 4u + 2u] = set_words[index];
			job_words[job_words[3] + index * 4u + 3u] = 0;
			first += set_words[index];
		}
	}
	triangle_words = triangles.mapped;
	/* (each mesh's triangles from an entry whose address is a multiple of
	256, as a micromap's build asks (VUID-vkCmdBuildMicromapsEXT-pInfos-07515):
	the first from the buffer's first such address) */
	if (triangles.buffer)
		triangle_base = triangle_at = (uint32_t)((((triangles.address + 255u) & ~(VkDeviceAddress)255u) -
			triangles.address) / sizeof(VkMicromapTriangleEXT));
	/* (each mesh's jobs, triangles and indices; its micromap) */
	job_count = words = 0;
	for (index = 0; index < mesh_count; index++)
	{
		struct rt_mesh *mesh = rt.meshes[mesh_of[index]];
		uint32_t triangle, first = job_count, alpha = mesh->count - mesh->opaque_count, *indices, level, usages = 0;
		VkMicromapBuildSizesInfoEXT sizes;
		VkMicromapCreateInfoEXT create;
		VkMicromapBuildInfoEXT *info = &infos[index];
		uint32_t triangle_first = triangle_base + ((triangle_at - triangle_base + RT_OMM_TRIANGLES_ALIGN - 1u) &
			~(RT_OMM_TRIANGLES_ALIGN - 1u));

		memset(mesh->micromap_usages, 0, sizeof(mesh->micromap_usages));
		if (!rt_buffer_make((VkDeviceSize)alpha * 4u, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR,
			1, &mesh->micromap_indices))
			continue;
		indices = mesh->micromap_indices.mapped;
		for (triangle = mesh->opaque_count; triangle < mesh->count; triangle++)
		{
			uint32_t material = mesh->omm_materials[triangle - mesh->opaque_count], width, height;

			if ((rt.materials_kept[material].flags & XGPU_WORLD_RT_MATERIAL_TRANSPARENT) ||
				!rt_omm_map_size(material, &width, &height))
			{
				indices[triangle - mesh->opaque_count] = (uint32_t)VK_OPACITY_MICROMAP_SPECIAL_INDEX_FULLY_UNKNOWN_OPAQUE_EXT;
				continue;
			}
			level = rt_omm_level(mesh, mesh_of[index], triangle, width, height);
			job_words[(job_count + 1u) * 4u] = mesh_of[index] << 2;
			job_words[(job_count + 1u) * 4u + 1u] = triangle;
			job_words[(job_count + 1u) * 4u + 2u] = level;
			job_words[(job_count + 1u) * 4u + 3u] = words;
			job_set[job_count] = (uint32_t)material_set[material];
			triangle_words[triangle_first + job_count - first].dataOffset = words * 4u;
			triangle_words[triangle_first + job_count - first].subdivisionLevel = (uint16_t)level;
			triangle_words[triangle_first + job_count - first].format = VK_OPACITY_MICROMAP_FORMAT_4_STATE_EXT;
			indices[triangle - mesh->opaque_count] = job_count - first;
			mesh->micromap_usages[level].count++;
			job_count++;
			words += ((1u << (2u * level)) * 2u + 31u) / 32u;
		}
		triangle_at = triangle_first + job_count - first;
		for (level = 0; level < RT_OMM_LEVELS; level++)
		{
			if (!mesh->micromap_usages[level].count)
				continue;
			mesh->micromap_usages[usages].count = mesh->micromap_usages[level].count;
			mesh->micromap_usages[usages].subdivisionLevel = level;
			mesh->micromap_usages[usages].format = VK_OPACITY_MICROMAP_FORMAT_4_STATE_EXT;
			usages++;
		}
		/* (no triangle of its own: every one transparent, the indices alone) */
		if (!usages)
			continue;
		info->sType = VK_STRUCTURE_TYPE_MICROMAP_BUILD_INFO_EXT;
		info->type = VK_MICROMAP_TYPE_OPACITY_MICROMAP_EXT;
		info->flags = VK_BUILD_MICROMAP_PREFER_FAST_TRACE_BIT_EXT;
		info->mode = VK_BUILD_MICROMAP_MODE_BUILD_EXT;
		info->usageCountsCount = usages;
		info->pUsageCounts = mesh->micromap_usages;
		info->data.deviceAddress = states.address;
		info->triangleArray.deviceAddress = triangles.address + (VkDeviceAddress)triangle_first *
			sizeof(VkMicromapTriangleEXT);
		info->triangleArrayStride = sizeof(VkMicromapTriangleEXT);
		memset(&sizes, 0, sizeof(sizes));
		sizes.sType = VK_STRUCTURE_TYPE_MICROMAP_BUILD_SIZES_INFO_EXT;
		rt.micromap_sizes(rt.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, info, &sizes);
		if (!rt_buffer_make(sizes.micromapSize, VK_BUFFER_USAGE_MICROMAP_STORAGE_BIT_EXT, 0, &mesh->micromap_storage))
		{
			info->sType = 0;
			continue;
		}
		memset(&create, 0, sizeof(create));
		create.sType = VK_STRUCTURE_TYPE_MICROMAP_CREATE_INFO_EXT;
		create.buffer = mesh->micromap_storage.buffer;
		create.size = sizes.micromapSize;
		create.type = VK_MICROMAP_TYPE_OPACITY_MICROMAP_EXT;
		if (rt.create_micromap(rt.device, &create, NULL, &mesh->micromap) != VK_SUCCESS)
		{
			mesh->micromap = VK_NULL_HANDLE;
			rt_buffer_free(&mesh->micromap_storage);
			info->sType = 0;
			continue;
		}
		info->dstMicromap = mesh->micromap;
		/* (its scratch's offset, for now, in its address) */
		info->scratchData.deviceAddress = scratch_bytes;
		scratch_bytes += (sizes.buildScratchSize + rt.scratch_alignment - 1) & ~(VkDeviceSize)(rt.scratch_alignment - 1);
		storage_bytes += sizes.micromapSize;
	}
	if (scratch_bytes && !rt_buffer_make(scratch_bytes + rt.scratch_alignment, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 0,
		&scratch))
		goto done;
	/* (the states found: the kernel, a group a triangle) */
	if (job_count)
	{
		job_words[0] = job_count;
		job_words[1] = row = job_count < 65535u ? job_count : 65535u;
		memset(buffers, 0, sizeof(buffers));
		buffers[0].buffer = states.buffer;
		buffers[0].range = VK_WHOLE_SIZE;
		buffers[1].buffer = jobs.buffer;
		buffers[1].range = VK_WHOLE_SIZE;
		buffers[2].buffer = windows.buffer;
		buffers[2].range = VK_WHOLE_SIZE;
		memset(writes, 0, sizeof(writes));
		for (index = 0; index < 3; index++)
		{
			writes[index].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
			writes[index].dstSet = sets[0];
			writes[index].dstBinding = index;
			writes[index].descriptorCount = 1;
			writes[index].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
			writes[index].pBufferInfo = &buffers[index];
		}
		rt.update_sets(rt.device, 3, writes, 0, NULL);
		rt.omm_set_used[set] = serial;
		/* (the sets' windows first: lt/omm_windows.comp, an invocation a
		word, a row of groups a set) */
		rt.bind_pipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, rt.omm_windows_pipeline);
		rt.bind_sets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, rt.omm_pipeline_layout, 0, 2, sets, 0, NULL);
		rt.dispatch(commands, (most_set_words + 63u) / 64u, set_count, 1);
		memset(&barrier, 0, sizeof(barrier));
		barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
		barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
		barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
		rt.barrier(commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &barrier, 0,
			NULL, 0, NULL);
		rt.bind_pipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, rt.omm_pipeline);
		rt.dispatch(commands, row, (job_count + row - 1u) / row, 1);
		/* (the states written before the micromaps' builds read them: narrowed
		to compute -> micromap build via synchronization2 when available) */
		if (rt.barrier2)
		{
			VkMemoryBarrier2 barrier2;
			VkDependencyInfo dep;

			memset(&barrier2, 0, sizeof(barrier2));
			barrier2.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
			barrier2.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
			barrier2.srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT;
			barrier2.dstStageMask = VK_PIPELINE_STAGE_2_MICROMAP_BUILD_BIT_EXT;
			barrier2.dstAccessMask = VK_ACCESS_2_MICROMAP_READ_BIT_EXT | VK_ACCESS_2_SHADER_READ_BIT;
			memset(&dep, 0, sizeof(dep));
			dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
			dep.memoryBarrierCount = 1;
			dep.pMemoryBarriers = &barrier2;
			rt.barrier2(commands, &dep);
		}
		else
		{
			memset(&barrier, 0, sizeof(barrier));
			barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
			barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
			barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
			rt.barrier(commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &barrier, 0,
				NULL, 0, NULL);
		}
	}
	/* (the micromaps built, each its scratch, before the structures that
	name them are built) */
	{
		VkMicromapBuildInfoEXT *built = calloc(mesh_count, sizeof(*built));
		uint32_t built_count = 0;
		VkDeviceAddress at = (scratch.address + rt.scratch_alignment - 1) & ~(VkDeviceAddress)(rt.scratch_alignment - 1);

		for (index = 0; built && index < mesh_count; index++)
		{
			if (infos[index].sType != VK_STRUCTURE_TYPE_MICROMAP_BUILD_INFO_EXT)
				continue;
			built[built_count] = infos[index];
			built[built_count].scratchData.deviceAddress = at + infos[index].scratchData.deviceAddress;
			built_count++;
		}
		if (built_count)
		{
			rt.build_micromaps(commands, built_count, built);
			if (rt.barrier2)
			{
				VkMemoryBarrier2 barrier2;
				VkDependencyInfo dep;

				memset(&barrier2, 0, sizeof(barrier2));
				barrier2.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
				barrier2.srcStageMask = VK_PIPELINE_STAGE_2_MICROMAP_BUILD_BIT_EXT;
				barrier2.srcAccessMask = VK_ACCESS_2_MICROMAP_WRITE_BIT_EXT;
				barrier2.dstStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
				barrier2.dstAccessMask = VK_ACCESS_2_MICROMAP_READ_BIT_EXT |
					VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR;
				memset(&dep, 0, sizeof(dep));
				dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
				dep.memoryBarrierCount = 1;
				dep.pMemoryBarriers = &barrier2;
				rt.barrier2(commands, &dep);
			}
			else
			{
				memset(&barrier, 0, sizeof(barrier));
				barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
				barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
				barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
				rt.barrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &barrier, 0,
					NULL, 0, NULL);
			}
		}
		free(built);
	}
	/* (each mesh's structure built again naming its micromap) */
	for (index = 0; index < mesh_count; index++)
	{
		struct rt_mesh *mesh = rt.meshes[mesh_of[index]];
		uint32_t usages = infos[index].usageCountsCount, object;

		free(mesh->omm_uvs);
		free(mesh->omm_materials);
		mesh->omm_uvs = NULL;
		mesh->omm_materials = NULL;
		/* (none: its structure as it is, every alpha-tested triangle a
		candidate; a mesh of transparent ones alone among them) */
		if (!mesh->micromap_indices.buffer || !usages || !mesh->micromap)
		{
			if (mesh->micromap_indices.buffer)
				rt_garbage_add(&mesh->micromap_indices, VK_NULL_HANDLE);
			memset(&mesh->micromap_indices, 0, sizeof(mesh->micromap_indices));
			mesh->omm = RT_OMM_NONE;
			continue;
		}
		memset(&mesh->micromap_link, 0, sizeof(mesh->micromap_link));
		mesh->micromap_link.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_TRIANGLES_OPACITY_MICROMAP_EXT;
		mesh->micromap_link.indexType = VK_INDEX_TYPE_UINT32;
		mesh->micromap_link.indexBuffer.deviceAddress = mesh->micromap_indices.address;
		mesh->micromap_link.indexStride = 4;
		mesh->micromap_link.usageCountsCount = usages;
		mesh->micromap_link.pUsageCounts = mesh->micromap_usages;
		mesh->micromap_link.micromap = mesh->micromap;
		mesh->omm = RT_OMM_MADE;
		if (mesh->skinned)
		{
			for (object = 0; object < rt.skinned_count; object++)
			{
				struct rt_skinned *each = rt.skinned[object];

				if (each->mesh != mesh_of[index] || !each->structure)
					continue;
				rt_garbage_add(&each->own, each->structure);
				memset(&each->own, 0, sizeof(each->own));
				rt_live_bytes(0, each->bytes);
				each->structure = VK_NULL_HANDLE;
				each->address = 0;
				each->built = 0;
				each->refit_count = 0;
				each->static_frames = 0;
				each->needs_rebuild = 0;
				each->due = 1;
				rt.skin_due = 1;
				rt.skin_built_serial = 0;
			}
			continue;
		}
		if (mesh->structure)
		{
			rt_garbage_add(mesh->own.buffer ? &mesh->own : NULL, mesh->structure);
			memset(&mesh->own, 0, sizeof(mesh->own));
			rt_live_bytes(0, mesh->bytes);
			mesh->structure = VK_NULL_HANDLE;
			mesh->address = 0;
		}
		if (mesh->built)
		{
			mesh->built = 0;
			mesh->compaction_asked = 0;
			rt.pending++;
		}
	}
	host_logf(HOST_LOG_INFO, "vulkan: the ray-traced scene's opacity micromaps made: %u meshes, %u triangles, %.2f MB of "
		"states, %.2f MB of micromaps", mesh_count, job_count, (double)words * 4.0 / 1048576.0,
		(double)storage_bytes / 1048576.0);
	rt.given_new = 1;
	rt.instances_serial++;
done:
	if (windows.buffer)
		rt_garbage_add(&windows, VK_NULL_HANDLE);
	free(set_material);
	free(set_words);
	free(material_set);
	if (states.buffer)
		rt_garbage_add(&states, VK_NULL_HANDLE);
	if (jobs.buffer)
		rt_garbage_add(&jobs, VK_NULL_HANDLE);
	if (triangles.buffer)
		rt_garbage_add(&triangles, VK_NULL_HANDLE);
	if (scratch.buffer)
		rt_garbage_add(&scratch, VK_NULL_HANDLE);
	free(mesh_of);
	free(infos);
}

/* ---------- the scenes */

/* the moved instances noted let go of */
static void rt_moved_clear(void)
{
	uint32_t index;

	for (index = 0; index < rt.moved_count; index++)
		rt.moved_flags[rt.moved[index]] = 0;
	rt.moved_count = 0;
}

/* ---------- the scene's facts and changes (#1699: lt/scene_records.glsl,
~/dev/rt2-scene-records.md)

The game says which instances can never move (xgpu_stream.h's WORLD_AO_MESH
_INSTANCE_FACTS, from the tags: a hint), and the backend sees which moved:
the moves (an instance's index, the list otherwise as it was), and a whole
list against the last, instance by instance where both hold the same mesh,
owner, kind and object (a list's insertion shifts the rest: each of those
counted changed, none demoted). An instance classed still and seen to move
demotes its object for the map (sticky): a wrong class costs speed, never a
wrong answer. Render-only: nothing here reaches the game. */

static uint32_t rt_demoted_at(uint32_t object)
{
	return (object * 2654435761u) & (RT_DEMOTED - 1u);
}

static int rt_demoted(uint32_t object)
{
	uint32_t at;

	if (rt.demoted_count >= RT_DEMOTED / 4u * 3u)
		return 1;
	for (at = rt_demoted_at(object); rt.demoted[at]; at = (at + 1u) & (RT_DEMOTED - 1u))
	{
		if (rt.demoted[at] == object)
			return 1;
	}
	return 0;
}

/* (an object of the structure, 0xFFFFFFFF, never: the structure has no
transform but the identity) */
static void rt_demote(uint32_t object)
{
	uint32_t at;

	if (!object || object == 0xFFFFFFFFu || rt_demoted(object))
		return;
	for (at = rt_demoted_at(object); rt.demoted[at]; at = (at + 1u) & (RT_DEMOTED - 1u))
		;
	rt.demoted[at] = object;
	rt.demoted_count++;
	/* (the first few said: a scene whose still objects are demoted as it
	starts has a class or a pose that moves them, lt2's bake's to know) */
	if (rt.demoted_count <= 8u)
		host_logf(HOST_LOG_INFO, "vulkan: ray-traced scene: object 0x%08x classed still seen to move: demoted (%u)",
			object, rt.demoted_count);
	/* (full: every object demoted from then on, rt_demoted) */
	if (rt.demoted_count == RT_DEMOTED / 4u * 3u)
		host_logf(HOST_LOG_INFO, "vulkan: ray-traced scene: %u objects demoted from still: none still from now",
			rt.demoted_count);
}

/* the placed objects (XGPU_WORLD_RT_FACT_PLACED: scenery and devices standing
at their scenario placements, which the level's lightmaps were made with:
a door, a tree that sways): each of their instances held as it stood when
first given, its object's handle and its place among its object's
instances in the list the key, for the map (rt_facts_forget). The still
world's set counts the instance where it was held, whatever the object
does later (rt_store_still), so a door that opens or a tree that sways
changes nothing of the set and asks for no bake again; the instance keeps
the still world's mask bit as it moves (rt_instance_flags), never demoted.
The bake is made as a level starts, with its doors as placed (shut, as
the lightmaps hold them); lane F's rays see a door open */
static uint32_t rt_held_at(uint32_t object, uint32_t ordinal)
{
	return ((object * 2654435761u) ^ (ordinal * 40503u)) & (RT_HELD - 1u);
}

/* (the entry of an object's instance, made with this mesh and transform
where it has none: RT_HELD_NONE where the table is full) */
static uint32_t rt_held(uint32_t object, uint32_t ordinal, const struct xgpu_world_ao_instance *now)
{
	uint32_t at;

	for (at = rt_held_at(object, ordinal); rt.held[at].object; at = (at + 1u) & (RT_HELD - 1u))
	{
		if (rt.held[at].object == object && rt.held[at].ordinal == ordinal)
			return at;
	}
	if (rt.held_count >= RT_HELD / 4u * 3u)
		return RT_HELD_NONE;
	rt.held[at].object = object;
	rt.held[at].ordinal = ordinal;
	rt.held[at].mesh = now->mesh;
	memcpy(rt.held[at].transform, now->transform, sizeof(rt.held[at].transform));
	rt.held_count++;
	return at;
}

/* (a given instance's held entry: none where it is not a placed object's,
or holds another mesh than it was given now, a permutation of another
shape) */
static const struct rt_held *rt_held_of(uint32_t given)
{
	uint32_t at;

	if (!rt.facts_known || given >= rt.given_count || given >= XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM ||
		!(rt.facts[given][1] & XGPU_WORLD_RT_FACT_PLACED))
		return NULL;
	at = rt.held_of[given];
	return at < RT_HELD && rt.held[at].mesh == rt.given[given].mesh ? &rt.held[at] : NULL;
}

/* a given instance's SCENE_INSTANCE_* flags now, but MOVED (none where its
facts are not known) */
static uint32_t rt_instance_flags(uint32_t given)
{
	if (!rt.facts_known || given >= rt.given_count)
		return 0;
	/* (a placed object's: still where it is held, rt_held) */
	if (rt.facts[given][1] & XGPU_WORLD_RT_FACT_PLACED)
		return rt_held_of(given) ? SCENE_INSTANCE_STILL_BIT : 0;
	if (!(rt.facts[given][1] & XGPU_WORLD_RT_FACT_STILL))
		return 0;
	return rt.facts[given][0] != 0xFFFFFFFFu && rt_demoted(rt.facts[given][0]) ? SCENE_INSTANCE_DEMOTED_BIT :
		SCENE_INSTANCE_STILL_BIT;
}

/* a given instance changed (moved, or new to the list) since the change
record was last made; one classed still that moved demoted */
static void rt_instance_changed(uint32_t given, int moved)
{
	if (given >= XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM)
		return;
	if (moved && rt.facts_known && given < rt.given_count &&
		(rt.facts[given][1] & (XGPU_WORLD_RT_FACT_STILL | XGPU_WORLD_RT_FACT_PLACED)) == XGPU_WORLD_RT_FACT_STILL)
		rt_demote(rt.facts[given][0]);
	if (rt.changed_flags[given])
		return;
	rt.changed_flags[given] = 1;
	rt.changed[rt.changed_count++] = given;
}

static int rt_facts_room(uint32_t count)
{
	if (count <= rt.facts_capacity)
		return 1;
	{
		uint32_t (*next)[2] = realloc(rt.facts_next, (size_t)count * sizeof(*next));

		if (!next)
			return 0;
		rt.facts_next = next;
	}
	{
		uint32_t (*facts)[2] = realloc(rt.facts, (size_t)count * sizeof(*facts));

		if (!facts)
			return 0;
		rt.facts = facts;
	}
	rt.facts_capacity = count;
	return 1;
}

void xgpu_vulkan_rt_instance_facts(const uint32_t *pairs, uint32_t count)
{
	rt.facts_next_count = -1;
	if (!rt.ready || (count && !pairs) || count > XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM || !rt_facts_room(count))
		return;
	if (count)
		memcpy(rt.facts_next, pairs, (size_t)count * sizeof(*rt.facts_next));
	rt.facts_next_count = (int)count;
}

/* (xgpu_vulkan_rt_instances, before the list is taken: the given list's
facts, and each instance changed against the list before) */
static int rt_facts_said;

static void rt_instances_facts(const struct xgpu_world_ao_instance *instances, uint32_t count)
{
	int known = rt.facts_next_count >= 0 && (uint32_t)rt.facts_next_count == count && rt_facts_room(count);
	uint32_t index, ordinal;

	for (index = 0; index < count; index++)
	{
		const struct xgpu_world_ao_instance *now = &instances[index], *was = &rt.given[index];
		/* (the same instance: the same mesh, owner, kind and pad, and where
		both lists' facts are known the same object) */
		int same = index < rt.given_count && now->mesh == was->mesh && now->owner == was->owner &&
			now->kind == was->kind && now->pad == was->pad &&
			(!known || !rt.facts_known || rt.facts_next[index][0] == rt.facts[index][0]);

		if (!same)
			rt_instance_changed(index, 0);
		else if (memcmp(now->transform, was->transform, sizeof(now->transform)))
		{
			/* (the same object in both lists, known: its facts the new
			list's, so the demotion is its object's) */
			if (known && rt.facts_known && (rt.facts_next[index][1] &
				(XGPU_WORLD_RT_FACT_STILL | XGPU_WORLD_RT_FACT_PLACED)) == XGPU_WORLD_RT_FACT_STILL)
				rt_demote(rt.facts_next[index][0]);
			rt_instance_changed(index, 0);
		}
	}
	rt.changed_whole = 1;
	if (known && count)
		memcpy(rt.facts, rt.facts_next, (size_t)count * sizeof(*rt.facts));
	/* (the placed objects' instances' held entries, as this list gives
	them: an object's instances follow each other, in its nodes' order) */
	for (index = 0, ordinal = 0; index < count && index < XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM; index++)
	{
		ordinal = index > 0 && known && rt.facts_next[index][0] == rt.facts_next[index - 1u][0] ? ordinal + 1u : 0u;
		rt.held_of[index] = known && (rt.facts_next[index][1] & XGPU_WORLD_RT_FACT_PLACED) &&
			rt.facts_next[index][0] != 0xFFFFFFFFu && rt.facts_next[index][0] ?
			rt_held(rt.facts_next[index][0], ordinal, &instances[index]) : RT_HELD_NONE;
	}
	/* (a map's first lists said: whether their facts came, and how many of
	the objects they class still, which lt2's bake's still world is made of) */
	if (rt_facts_said < 3)
	{
		uint32_t objects = 0, still = 0, placed = 0;

		for (index = 0; index < count; index++)
		{
			if (instances[index].kind != XGPU_WORLD_AO_INSTANCE_OBJECT)
				continue;
			objects++;
			still += known && (rt.facts_next[index][1] & XGPU_WORLD_RT_FACT_STILL) ? 1u : 0u;
			placed += known && (rt.facts_next[index][1] & XGPU_WORLD_RT_FACT_PLACED) ? 1u : 0u;
		}
		rt_facts_said++;
		host_logf(HOST_LOG_INFO, "vulkan: ray-traced scene: a list of %u instances, %u objects; its facts %s "
			"(%d given), %u objects classed still, %u placed", count, objects, known ? "known" : "not known",
			rt.facts_next_count, still, placed);
	}
	rt.facts_known = known;
	rt.facts_next_count = -1;
}

/* (xgpu_vulkan_rt_build) the change record made from the changes noted
since it was last made: once a submission (a frame), the first build of
it; a later build of the same submission adds what came since */
static void rt_changes_publish(void)
{
	uint64_t serial = xgpu_vulkan_serial();
	struct scene_changes *changes = &rt.changes;
	uint32_t index, window;
	int count;

	if (changes->frame != serial)
	{
		/* (the last record's flags let go of) */
		for (index = 0; index < changes->moved_count; index++)
			rt.built_flags[changes->moved[index]] = 0;
		memset(changes, 0, offsetof(struct scene_changes, moved));
		changes->moved_count = changes->moved_all = 0;
		changes->frame = serial;
	}
	changes->instances_whole |= (uint32_t)rt.changed_whole;
	for (index = 0; index < rt.changed_count; index++)
	{
		uint32_t given = rt.changed[index];

		rt.changed_flags[given] = 0;
		if (rt.built_flags[given])
			continue;
		rt.built_flags[given] = 1;
		changes->moved[changes->moved_count++] = given;
	}
	rt.changed_count = 0;
	rt.changed_whole = 0;
	/* (the lights: the last list's, xgpu_vulkan_lt_lights.c's) */
	window = (uint32_t)xgpu_vulkan_lt_lights_window();
	changes->lights_count = changes->lights_all = 0;
	changes->lights_still = changes->lights_total = 0;
	changes->emitters_new = 0;
	if (window < 4u)
	{
		const uint32_t *bits = xgpu_vulkan_lt_light_changes((int)window, &count, &changes->light_frame,
			&changes->emitters_new);

		changes->lights_total = (uint32_t)count;
		for (index = 0; bits && index < (uint32_t)count; index++)
		{
			if (bits[index] & SCENE_LIGHT_STILL)
				changes->lights_still++;
			if (!(bits[index] & (SCENE_LIGHT_NEW | SCENE_LIGHT_POWER | SCENE_LIGHT_PLACE)))
				continue;
			if (changes->lights_count >= SCENE_CHANGES_LIGHTS_MOST)
			{
				changes->lights_all = 1;
				continue;
			}
			changes->lights[changes->lights_count] = index;
			changes->light_bits[changes->lights_count++] = bits[index];
		}
	}
}

const struct scene_changes *xgpu_vulkan_rt_changes(void)
{
	return rt.ready ? &rt.changes : NULL;
}

/* ---------- what "ray_traced" ambient occlusion's history starts again
about (#1429): the objects its rays can meet that moved, posed otherwise,
came or went since the frame before, each as a sphere about where it was
and one about where it is (its mesh's bounding sphere, a skinned one's at
rest given room for its pose), found by the instances' object, mesh and
kind from one frame's list to the next; xgpu_spirv.c's
world_ao_history_changed reads them */
#define RT_AO_KEYS 8192u
struct rt_ao_key
{
	uint32_t owner, mesh, kind, pad;
	float sphere[4];
	uint64_t frame;
};
static struct
{
	struct rt_ao_key keys[2][RT_AO_KEYS];
	int current, made;
	uint64_t serial;
	float spheres[XGPU_WORLD_AO_CHANGES][4];
	int count;
} rt_ao;

static uint32_t rt_ao_hash(uint32_t owner, uint32_t mesh, uint32_t kind)
{
	uint32_t h = owner * 0x9E3779B1u ^ (mesh + 0x7F4A7C15u) * 0x85EBCA77u ^ kind * 0xC2B2AE3Du;

	return (h ^ (h >> 15)) & (RT_AO_KEYS - 1u);
}

static void rt_ao_sphere(const float sphere[4], int *count)
{
	if (*count < 0)
		return;
	if (*count >= XGPU_WORLD_AO_CHANGES)
	{
		*count = -1;
		return;
	}
	memcpy(rt_ao.spheres[*count], sphere, sizeof(rt_ao.spheres[0]));
	rt_ao.spheres[*count][3] += XGPU_WORLD_AO_RAY_REACH + XGPU_WORLD_AO_RAY_BIAS;
	(*count)++;
}

int xgpu_vulkan_rt_ao_changes(const float (**spheres)[4])
{
	struct rt_ao_key *was, *now;
	uint32_t index, slot;
	int count = 0;

	*spheres = (const float (*)[4])rt_ao.spheres;
	if (!rt.ready)
		return 0;
	if (rt_ao.made && rt_ao.serial == xgpu_vulkan_serial())
		return rt_ao.count;
	was = rt_ao.keys[rt_ao.current];
	now = rt_ao.keys[rt_ao.current ^ 1];
	memset(now, 0, sizeof(rt_ao.keys[0]));
	for (index = 0; index < rt.given_count; index++)
	{
		const struct xgpu_world_ao_instance *given = &rt.given[index];
		const struct rt_mesh *mesh = given->mesh < XGPU_STREAM_WORLD_AO_MESHES ? rt.meshes[given->mesh] : NULL;
		const float (*t)[4] = given->transform;
		float sphere[4], scale = 0.0f;
		struct rt_ao_key *key;
		uint32_t axis, probe;

		/* (the objects the occlusion's rays meet, not the structure) */
		if (!mesh || !(given->kind & XGPU_SPIRV_RT_MASK_AO) || (given->kind & XGPU_WORLD_AO_INSTANCE_STRUCTURE))
			continue;
		for (axis = 0; axis < 3; axis++)
		{
			sphere[axis] = t[axis][0] * mesh->centre[0] + t[axis][1] * mesh->centre[1] + t[axis][2] * mesh->centre[2] +
				t[axis][3];
			scale = fmaxf(scale, t[0][axis] * t[0][axis] + t[1][axis] * t[1][axis] + t[2][axis] * t[2][axis]);
		}
		sphere[3] = mesh->radius * sqrtf(scale);
		if (mesh->skinned)
			sphere[3] = sphere[3] * 1.5f + 0.5f;
		/* (its key this frame; one already there, its object's other
		instance of the same mesh, a sphere about both) */
		slot = rt_ao_hash(given->owner, given->mesh, given->kind);
		for (probe = 0; probe < RT_AO_KEYS; probe++)
		{
			key = &now[(slot + probe) & (RT_AO_KEYS - 1u)];
			if (!key->frame || (key->owner == given->owner && key->mesh == given->mesh && key->kind == given->kind))
				break;
		}
		if (probe == RT_AO_KEYS)
		{
			count = -1;
			break;
		}
		if (key->frame)
		{
			float far = 0.0f;

			for (axis = 0; axis < 3; axis++)
				far += (key->sphere[axis] - sphere[axis]) * (key->sphere[axis] - sphere[axis]);
			key->sphere[3] = fmaxf(key->sphere[3], sqrtf(far) + sphere[3]);
			key->pad ^= given->pad;
			continue;
		}
		key->owner = given->owner;
		key->mesh = given->mesh;
		key->kind = given->kind;
		key->pad = given->pad;
		memcpy(key->sphere, sphere, sizeof(sphere));
		key->frame = 1;
	}
	/* (each key against the frame before's: moved more than the cascades'
	stamp (0.005 wu), posed otherwise, new; and those gone) */
	for (index = 0; rt_ao.made && count >= 0 && index < RT_AO_KEYS; index++)
	{
		const struct rt_ao_key *key = &now[index];
		const struct rt_ao_key *old = NULL;
		uint32_t probe, axis;
		float far = 0.0f;

		if (!key->frame)
			continue;
		slot = rt_ao_hash(key->owner, key->mesh, key->kind);
		for (probe = 0; probe < RT_AO_KEYS; probe++)
		{
			const struct rt_ao_key *each = &was[(slot + probe) & (RT_AO_KEYS - 1u)];

			if (!each->frame)
				break;
			if (each->owner == key->owner && each->mesh == key->mesh && each->kind == key->kind)
			{
				old = each;
				break;
			}
		}
		if (old)
		{
			for (axis = 0; axis < 3; axis++)
				far += (old->sphere[axis] - key->sphere[axis]) * (old->sphere[axis] - key->sphere[axis]);
			((struct rt_ao_key *)old)->frame = 2;
			if (far <= 0.005f * 0.005f && fabsf(old->sphere[3] - key->sphere[3]) <= 0.005f && old->pad == key->pad)
				continue;
			rt_ao_sphere(old->sphere, &count);
		}
		rt_ao_sphere(key->sphere, &count);
	}
	for (index = 0; rt_ao.made && count >= 0 && index < RT_AO_KEYS; index++)
	{
		if (was[index].frame == 1)
			rt_ao_sphere(was[index].sphere, &count);
	}
	for (index = 0; index < RT_AO_KEYS; index++)
	{
		if (now[index].frame)
			now[index].frame = 1;
	}
	rt_ao.current ^= 1;
	rt_ao.made = 1;
	rt_ao.serial = xgpu_vulkan_serial();
	rt_ao.count = count;
	return count;
}

uint32_t xgpu_vulkan_rt_instance_flags(uint32_t given, uint32_t *object)
{
	uint32_t flags;

	if (object)
		*object = rt.ready && rt.facts_known && given < rt.given_count ? rt.facts[given][0] : 0xFFFFFFFFu;
	if (!rt.ready || given >= rt.given_count)
		return 0;
	flags = rt_instance_flags(given);
	if (given < XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM && rt.built_flags[given])
		flags |= SCENE_INSTANCE_MOVED_BIT;
	return flags;
}

static uint32_t rt_prev_inst_hash(uint32_t object, uint32_t mesh, uint32_t ordinal)
{
	uint32_t h = (object * 2654435761u) ^ (mesh * 40503u) ^ (ordinal * 2246822519u);

	h ^= h >> 16;
	return h & (RT_PREV_INST_HASH - 1u);
}

static const struct rt_prev_inst *rt_prev_inst_find(const struct rt_prev_inst *table,
	uint32_t object, uint32_t mesh, uint32_t ordinal)
{
	uint32_t slot, steps;

	if (!table)
		return NULL;
	slot = rt_prev_inst_hash(object, mesh, ordinal);
	for (steps = 0; steps < RT_PREV_INST_HASH && table[slot].used; steps++)
	{
		if (table[slot].object == object && table[slot].mesh == mesh && table[slot].ordinal == ordinal)
			return &table[slot];
		slot = (slot + 1u) & (RT_PREV_INST_HASH - 1u);
	}
	return NULL;
}

static void rt_prev_inst_put(struct rt_prev_inst *table, uint32_t object, uint32_t mesh, uint32_t ordinal,
	const float transform[3][4], uint32_t skinned)
{
	uint32_t slot, steps;

	if (!table)
		return;
	slot = rt_prev_inst_hash(object, mesh, ordinal);
	for (steps = 0; steps < RT_PREV_INST_HASH; steps++)
	{
		if (!table[slot].used ||
			(table[slot].object == object && table[slot].mesh == mesh && table[slot].ordinal == ordinal))
		{
			table[slot].object = object;
			table[slot].mesh = mesh;
			table[slot].ordinal = ordinal;
			table[slot].skinned = skinned;
			memcpy(table[slot].transform, transform, sizeof(table[slot].transform));
			table[slot].used = 1;
			return;
		}
		slot = (slot + 1u) & (RT_PREV_INST_HASH - 1u);
	}
}

/* (rt_scene_make, with the light-transport pass on) the scene's copy of the
instances' records (SCENE_INSTANCE: transform, object, flags; and
SCENE_INSTANCE_PREV: previous-frame transform + skinned offset for motion
vectors), by the built instance's id. Made again with each build: its
transforms are the build's */
static void rt_scene_records(const struct rt_scene *scene)
{
	uint32_t which = (uint32_t)(scene - rt.scenes), at = SCENE_INSTANCE_AT + which * SCENE_INSTANCE_COPY, index;
	uint32_t prev_base = at + SCENE_INSTANCE_PREV_LOCAL_OFFSET;
	uint32_t rock_planes_base = RT_HIT_ROCK_PLANES + which * RT_ROCK_PLANE_COPY;
	uint32_t rock_keys[XGPU_TERRAIN_MAX_ROCKS];
	uint32_t rock_plane_count = 0u;
	uint32_t record[SCENE_INSTANCE_WORDS], prev_record[SCENE_INSTANCE_PREV_WORDS];
	uint64_t serial = xgpu_vulkan_serial();
	struct rt_prev_inst *prev_table, *curr_table;

	if (!rt.hit_words || which >= RT_SCENES)
		return;
	if (!rt.prev_inst[0])
		rt.prev_inst[0] = calloc(RT_PREV_INST_HASH, sizeof(*rt.prev_inst[0]));
	if (!rt.prev_inst[1])
		rt.prev_inst[1] = calloc(RT_PREV_INST_HASH, sizeof(*rt.prev_inst[1]));
	if (rt.prev_inst[0] && rt.prev_inst[1] && rt.prev_inst_serial != serial)
	{
		rt.prev_inst_cur ^= 1u;
		memset(rt.prev_inst[rt.prev_inst_cur], 0, RT_PREV_INST_HASH * sizeof(*rt.prev_inst[0]));
		rt.prev_inst_serial = serial;
	}
	curr_table = rt.prev_inst[rt.prev_inst_cur];
	prev_table = rt.prev_inst[rt.prev_inst_cur ^ 1u];
	{
		uint32_t bsp_mesh = rt.store_mesh ? rt.store_mesh : rt_store_structure();
		uint32_t bsp_tris = (bsp_mesh && bsp_mesh < XGPU_STREAM_WORLD_AO_MESHES && rt.meshes[bsp_mesh]) ?
			rt.meshes[bsp_mesh]->count : 0u;

		xgpu_vulkan_scenery_scene_begin(rt.hit_words, rt.hit_used, RT_HIT_MESH,
			bsp_mesh, bsp_tris, xgpu_vulkan_lt2_materials_scenery_gen());
	}
	for (index = 0; index < rt.given_count && index < XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM; index++)
	{
		uint32_t built = rt.built_of[index], obj_key, ordinal = 0u;
		const struct rt_mesh *mesh;
		const struct rt_prev_inst *prev_entry;

		if (built >= SCENE_INSTANCES_MOST)
			continue;
		mesh = rt.given[index].mesh < XGPU_STREAM_WORLD_AO_MESHES ? rt.meshes[rt.given[index].mesh] : NULL;
		memcpy(record + SCENE_INSTANCE_TRANSFORM, rt.given[index].transform, 12u * 4u);
		record[SCENE_INSTANCE_FLAGS] = xgpu_vulkan_rt_instance_flags(index, &record[SCENE_INSTANCE_OBJECT]);
		if (rt.given[index].kind == XGPU_WORLD_AO_INSTANCE_GLOW)
			record[SCENE_INSTANCE_FLAGS] |= index << SCENE_INSTANCE_GLOW_INDEX_SHIFT;
		/* (gpu-feed's: every triangle of its mesh opaque, so one geometry
		and never a candidate: an indexed mesh's opaque ones first
		(rt_mesh.opaque_count), a collision mesh's all one opaque geometry,
		as rt_meshes_build lays them out) */
		if (mesh && mesh->count && (!mesh->indexed || mesh->opaque_count == mesh->count))
			record[SCENE_INSTANCE_FLAGS] |= SCENE_INSTANCE_OPAQUE_BIT;
		if (mesh && mesh->has_two_sided)
			record[SCENE_INSTANCE_FLAGS] |= SCENE_INSTANCE_TWO_SIDED_BIT;
		{
			const float (*xf)[4] = rt.given[index].transform;
			float cx = xf[0][1] * xf[1][2] - xf[0][2] * xf[1][1];
			float cy = xf[0][2] * xf[1][0] - xf[0][0] * xf[1][2];
			float cz = xf[0][0] * xf[1][1] - xf[0][1] * xf[1][0];
			float det = cx * xf[2][0] + cy * xf[2][1] + cz * xf[2][2];

			if (det < 0.0f)
				record[SCENE_INSTANCE_FLAGS] |= SCENE_INSTANCE_NEG_DET_BIT;
		}
		record[SCENE_INSTANCE_CLUSTER] = 0xFFFFFFFFu;
		/* (a skinned object's, built: its posed vertices in the skinning's
		output, which its structure was refit from; its mesh's own in the hit
		table are at rest) */
		record[SCENE_INSTANCE_SKINNED] = 0u;
		if (mesh && mesh->skinned)
		{
			const struct rt_skinned *object = rt.given[index].pad ? rt_skinned_find(rt.given[index].pad) : NULL;

			if (object && object->mesh == rt.given[index].mesh && object->built && object->out_at != RT_NO_OUT)
				record[SCENE_INSTANCE_SKINNED] = object->out_at + 1u;
		}
		/* SCENE_INSTANCE_PREV: match by (object_key, mesh, ordinal) against previous frame.
		For first-person / non-datum instances, synthesize a stable owner key; for structure,
		prev == curr (identity). New objects initialize prev == curr so motion = 0 on frame 0. */
		memset(prev_record, 0, sizeof(prev_record));
		if (rt.given[index].kind == XGPU_WORLD_AO_INSTANCE_STRUCTURE)
		{
			memcpy(prev_record + SCENE_INSTANCE_PREV_TRANSFORM, rt.given[index].transform, 12u * 4u);
			prev_record[SCENE_INSTANCE_PREV_SKINNED] = 0u;
			prev_record[SCENE_INSTANCE_PREV_FLAGS] = SCENE_INSTANCE_PREV_VALID_BIT;
		}
		else
		{
			obj_key = record[SCENE_INSTANCE_OBJECT] != 0xFFFFFFFFu ? record[SCENE_INSTANCE_OBJECT] :
				(0x80000000u | (rt.given[index].owner & 0x7FFFFFFFu));
			/* Disambiguate multiple instances of the same (obj_key, mesh) within the frame. */
			while (curr_table && rt_prev_inst_find(curr_table, obj_key, rt.given[index].mesh, ordinal))
				ordinal++;
			prev_entry = rt_prev_inst_find(prev_table, obj_key, rt.given[index].mesh, ordinal);
			if (prev_entry)
			{
				memcpy(prev_record + SCENE_INSTANCE_PREV_TRANSFORM, prev_entry->transform, 12u * 4u);
				prev_record[SCENE_INSTANCE_PREV_SKINNED] = prev_entry->skinned;
				prev_record[SCENE_INSTANCE_PREV_FLAGS] = SCENE_INSTANCE_PREV_VALID_BIT;
			}
			else
			{
				memcpy(prev_record + SCENE_INSTANCE_PREV_TRANSFORM, rt.given[index].transform, 12u * 4u);
				prev_record[SCENE_INSTANCE_PREV_SKINNED] = record[SCENE_INSTANCE_SKINNED];
				prev_record[SCENE_INSTANCE_PREV_FLAGS] = 0u;
			}
			rt_prev_inst_put(curr_table, obj_key, rt.given[index].mesh, ordinal,
				rt.given[index].transform, record[SCENE_INSTANCE_SKINNED]);
			/* Rigid non-skinned world objects (doors, elevators, bridges, crates, parked vehicles)
			can participate in world-space SHaRC when stationary, or when a large non-rotating
			architectural machine translates smoothly (prevents 1M+ live shade_model hits on
			Forerunner elevators and doors without ghosting fast/skinned actors). */
			if (record[SCENE_INSTANCE_SKINNED] == 0u &&
				rt.given[index].kind == XGPU_WORLD_AO_INSTANCE_OBJECT &&
				!(rt.given[index].pad & XGPU_WORLD_AO_INSTANCE_GLASS) &&
				prev_entry && prev_entry->skinned == 0u)
			{
				if (!memcmp(prev_entry->transform, rt.given[index].transform, 12u * sizeof(float)))
				{
					record[SCENE_INSTANCE_FLAGS] |= (1u << 16);
				}
				else if (mesh && mesh->radius >= 2.0f)
				{
					float rot_diff = 0.0f, dx, dy, dz;
					int r, c;

					for (r = 0; r < 3; r++)
						for (c = 0; c < 3; c++)
						{
							float d = fabsf(rt.given[index].transform[r][c] - prev_entry->transform[r][c]);
							if (d > rot_diff)
								rot_diff = d;
						}
					dx = rt.given[index].transform[0][3] - prev_entry->transform[0][3];
					dy = rt.given[index].transform[1][3] - prev_entry->transform[1][3];
					dz = rt.given[index].transform[2][3] - prev_entry->transform[2][3];
					if (rot_diff < 1.0e-4f && dx * dx + dy * dy + dz * dz <= 0.12f * 0.12f)
						record[SCENE_INSTANCE_FLAGS] |= (1u << 16);
				}
			}
		}
		/* Solve/lookup rock ground-contact plane before writing SCENE_INSTANCE / SCENE_INSTANCE_PREV
		so rock instances carry SCENE_INSTANCE_ROCK_BIT and ((rock_idx + 1u) << 16) on frame 0. */
		if (record[SCENE_INSTANCE_SKINNED] == 0u && mesh && mesh->indexed && !mesh->skinned &&
			record[SCENE_INSTANCE_OBJECT] != 0xFFFFFFFFu && record[SCENE_INSTANCE_OBJECT] != 0u)
		{
			float rock_plane[4];

			xgpu_vulkan_scenery_instance(rt.hit_words, rt.hit_used, RT_HIT_MESH,
				record[SCENE_INSTANCE_OBJECT], rt.given[index].mesh, mesh->count,
				rt.given[index].transform);
			if (xgpu_vulkan_scenery_ground_plane(record[SCENE_INSTANCE_OBJECT], rock_plane))
			{
				uint32_t r = rock_plane_count, k;

				for (k = 0u; k < rock_plane_count; k++)
				{
					if (rock_keys[k] == record[SCENE_INSTANCE_OBJECT])
					{
						r = k;
						break;
					}
				}
				if (r == rock_plane_count && rock_plane_count < XGPU_TERRAIN_MAX_ROCKS)
				{
					uint32_t rp_at = rock_planes_base + r * 4u;

					rock_keys[r] = record[SCENE_INSTANCE_OBJECT];
					rock_plane_count++;
					if (memcmp(rt.hit_words + rp_at, rock_plane, sizeof(rock_plane)))
						rt_hit_write(rp_at, rock_plane, 4u);
				}
				if (r < XGPU_TERRAIN_MAX_ROCKS)
				{
					record[SCENE_INSTANCE_FLAGS] |= SCENE_INSTANCE_ROCK_BIT;
					prev_record[SCENE_INSTANCE_PREV_FLAGS] |= ((r + 1u) << SCENE_INSTANCE_PREV_ROCK_SHIFT);
				}
			}
		}
		/* (written only where it changed: the scene's copy holds what its
		last build wrote, the CPU's mirror of it the same words; a still
		object's record stays, never sent over the bus again) */
		if (memcmp(rt.hit_words + at + built * SCENE_INSTANCE_WORDS, record, sizeof(record)))
			rt_hit_write(at + built * SCENE_INSTANCE_WORDS, record, SCENE_INSTANCE_WORDS);
		{
			uint32_t given_kind = rt.given[index].kind;
			int is_glass = (rt.given[index].pad & XGPU_WORLD_AO_INSTANCE_GLASS) && !(mesh && mesh->skinned) &&
				(given_kind == XGPU_WORLD_AO_INSTANCE_STRUCTURE || given_kind == XGPU_WORLD_AO_INSTANCE_OBJECT);
			uint32_t kind_code;

			if (given_kind == XGPU_WORLD_AO_INSTANCE_PLAYER)
				kind_code = 4u;
			else if (is_glass || given_kind == XGPU_WORLD_AO_INSTANCE_GLOW ||
				given_kind == XGPU_WORLD_AO_INSTANCE_INACTIVE)
				kind_code = 3u;
			else if (given_kind == XGPU_WORLD_AO_INSTANCE_STRUCTURE)
				kind_code = 0u;
			else if (given_kind == XGPU_WORLD_AO_INSTANCE_FIRST_PERSON)
				kind_code = 2u;
			else
				kind_code = 1u;
			prev_record[SCENE_INSTANCE_PREV_MESH_KIND] = (rt.given[index].mesh & 0xFFFFu) | (kind_code << 16);
			prev_record[SCENE_INSTANCE_PREV_OWNER] = given_kind == XGPU_WORLD_AO_INSTANCE_INACTIVE ? 0u :
				rt.given[index].owner;
		}
		if (memcmp(rt.hit_words + prev_base + built * SCENE_INSTANCE_PREV_WORDS, prev_record, sizeof(prev_record)))
			rt_hit_write(prev_base + built * SCENE_INSTANCE_PREV_WORDS, prev_record, SCENE_INSTANCE_PREV_WORDS);
	}
	xgpu_vulkan_scenery_scene_end();
	{
		uint32_t bsp_seen = rt.store_mesh ? rt.store_mesh : rt_store_structure();
		if (bsp_seen)
			rt.terrain_scenery_seen_bsp = bsp_seen;
	}
	/* Layer 3: populate SCENE_INSTANCE and SCENE_INSTANCE_PREV for TLAS-instanced clutter prototypes.
	 * Guarded by per-scene clutter_records_key so steady-state refit frames skip the loop in 0.00 ms! */
	{
		uint64_t ckey[3] = { rt.clutter_version, rt.records_version, rt.hit_table_version };

		if (memcmp(rt.scenes[which].clutter_records_key, ckey, sizeof(ckey)) != 0)
		{
			for (index = 0; index < rt.clutter_built_count; index++)
			{
				uint32_t src = rt.clutter_built_src[index];
				const struct xgpu_terrain_clutter_instance *ci = &rt.clutter_insts[src];
				uint32_t built = rt.clutter_built[index];
				uint32_t mid = XGPU_TERRAIN_CLUTTER_MESH_BASE + (ci->proto_flags & 0xFFu);

				if (built >= SCENE_INSTANCES_MOST)
					continue;
				memcpy(record + SCENE_INSTANCE_TRANSFORM, ci->xform, 12u * 4u);
				record[SCENE_INSTANCE_OBJECT] = 0xFFFFFFFFu;
				record[SCENE_INSTANCE_FLAGS] = SCENE_INSTANCE_STILL_BIT | SCENE_INSTANCE_OPAQUE_BIT;
				if (mid < XGPU_STREAM_WORLD_AO_MESHES && rt.meshes[mid] && rt.meshes[mid]->has_two_sided)
					record[SCENE_INSTANCE_FLAGS] |= SCENE_INSTANCE_TWO_SIDED_BIT;
				{
					float cx = ci->xform[0][1] * ci->xform[1][2] - ci->xform[0][2] * ci->xform[1][1];
					float cy = ci->xform[0][2] * ci->xform[1][0] - ci->xform[0][0] * ci->xform[1][2];
					float cz = ci->xform[0][0] * ci->xform[1][1] - ci->xform[0][1] * ci->xform[1][0];

					if (cx * ci->xform[2][0] + cy * ci->xform[2][1] + cz * ci->xform[2][2] < 0.0f)
						record[SCENE_INSTANCE_FLAGS] |= SCENE_INSTANCE_NEG_DET_BIT;
				}
				record[SCENE_INSTANCE_CLUSTER] = ci->packed_tint;
				record[SCENE_INSTANCE_SKINNED] = 0u;
				rt_hit_write(at + built * SCENE_INSTANCE_WORDS, record, SCENE_INSTANCE_WORDS);

				memset(prev_record, 0, sizeof(prev_record));
				memcpy(prev_record + SCENE_INSTANCE_PREV_TRANSFORM, ci->xform, 12u * 4u);
				prev_record[SCENE_INSTANCE_PREV_SKINNED] = 0u;
				prev_record[SCENE_INSTANCE_PREV_FLAGS] = SCENE_INSTANCE_PREV_VALID_BIT;
				/* kind = 1 (model), owner = 0 so primary_bsp_is_backface and lt2_visbuf.frag
				 * treat CCW outward-wound rotated stones accurately without BSP backface mis-culling! */
				prev_record[SCENE_INSTANCE_PREV_MESH_KIND] = (mid & 0xFFFFu) | (1u << 16);
				prev_record[SCENE_INSTANCE_PREV_OWNER] = 0u;
				rt_hit_write(prev_base + built * SCENE_INSTANCE_PREV_WORDS, prev_record, SCENE_INSTANCE_PREV_WORDS);
			}
			memcpy(rt.scenes[which].clutter_records_key, ckey, sizeof(ckey));
		}
	}
	/* Trigger one-shot terrain rebuild next frame if grounded rock count settled after scenery pass */
	{
		static struct xgpu_scenery_rock_footprint terrain_rocks_chk[XGPU_TERRAIN_MAX_ROCKS];
		uint32_t bsp_mesh = rt.store_mesh ? rt.store_mesh : rt_store_structure();
		uint32_t rock_count = xgpu_vulkan_scenery_get_rocks(terrain_rocks_chk, XGPU_TERRAIN_MAX_ROCKS);

		if (bsp_mesh && xgpu_vulkan_terrain_needs_build(bsp_mesh, rock_count, xgpu_vulkan_lt2_materials_scenery_gen()))
			rt.given_new = 1;
	}
}

void xgpu_vulkan_rt_texture_facts(const uint32_t *pairs, uint32_t count)
{
	uint32_t index;

	if (!rt.ready || !pairs)
		return;
	for (index = 0; index < count && index < XGPU_WORLD_RT_TEXTURES; index++)
	{
		uint32_t slot = pairs[2u * index], size = pairs[2u * index + 1u];

		if (!slot || slot >= SCENE_TEXTURE_SLOTS)
			continue;
		rt.lightmap_sizes[slot] = size;
		if (rt.hit_words)
			rt_hit_write(SCENE_TEXTURE_AT + slot * SCENE_TEXTURE_WORDS + SCENE_TEXTURE_LIGHTMAP_SIZE, &size, 1);
	}
}

uint32_t xgpu_vulkan_rt_lightmap_size(uint32_t slot, uint32_t *width, uint32_t *height)
{
	uint32_t size = rt.ready && slot && slot < SCENE_TEXTURE_SLOTS ? rt.lightmap_sizes[slot] : 0u;

	if (width)
		*width = size & 0xFFFFu;
	if (height)
		*height = size >> 16;
	return size;
}

/* (a map let go of: its objects' demotions, its facts and its lightmap
pages' sizes with it) */
static void rt_facts_forget(void)
{
	static const uint32_t none[SCENE_TEXTURE_SLOTS * SCENE_TEXTURE_WORDS];

	memset(rt.demoted, 0, sizeof(rt.demoted));
	rt.demoted_count = 0;
	memset(rt.held, 0, sizeof(rt.held));
	rt.held_count = 0;
	memset(rt.lightmap_sizes, 0, sizeof(rt.lightmap_sizes));
	xgpu_vulkan_lt_lights_forget();
	/* (lt2's lights too: their still set and grid, the map's) */
	xgpu_vulkan_lt2_lights_forget();
	rt.facts_known = 0;
	rt.facts_next_count = -1;
	rt_facts_said = 0;
	if (rt.prev_inst[0])
		memset(rt.prev_inst[0], 0, RT_PREV_INST_HASH * sizeof(*rt.prev_inst[0]));
	if (rt.prev_inst[1])
		memset(rt.prev_inst[1], 0, RT_PREV_INST_HASH * sizeof(*rt.prev_inst[1]));
	rt.prev_inst_serial = 0;
	if (rt.hit_words)
		rt_hit_write(SCENE_TEXTURE_AT, none, SCENE_TEXTURE_SLOTS * SCENE_TEXTURE_WORDS);
}

void xgpu_vulkan_rt_instances(const struct xgpu_world_ao_instance *instances, uint32_t count)
{
	uint32_t index;

	if (!rt.ready)
		return;
	if (count > rt.given_capacity)
	{
		struct xgpu_world_ao_instance *grown = realloc(rt.given, count * sizeof(*grown));

		if (!grown)
			return;
		rt.given = grown;
		rt.given_capacity = count;
	}
	rt_instances_facts(instances, count);
	if (count)
		memcpy(rt.given, instances, count * sizeof(*instances));
	rt.given_count = count;
	rt.given_new = 1;
	/* (a new list: its state made again, every transform sent) */
	rt.instances_serial++;
	rt.instances_kept = 0;
	rt.transforms_whole = 1;
	rt.gpu_instances_valid = 0;
	rt_moved_clear();
	/* (the skinned objects the list no longer names let go of: the game
	sends an object's pose again as it is named again) */
	for (index = 0; index < rt.skinned_count; index++)
	{
		rt.skinned[index]->named = 0;
		rt.skinned[index]->first_person = 0;
	}
	for (index = 0; index < count; index++)
	{
		const struct rt_mesh *mesh = instances[index].mesh < XGPU_STREAM_WORLD_AO_MESHES ?
			rt.meshes[instances[index].mesh] : NULL;
		struct rt_skinned *object = mesh && mesh->skinned && instances[index].pad ?
			rt_skinned_find(instances[index].pad) : NULL;

		if (object && object->mesh == instances[index].mesh)
		{
			object->named = 1;
			if (instances[index].kind == XGPU_WORLD_AO_INSTANCE_FIRST_PERSON)
				object->first_person = 1;
		}
	}
	for (index = 0; index < rt.skinned_count;)
	{
		if (!rt.skinned[index]->named)
			rt_skinned_release(index);
		else
			index++;
	}
}

void xgpu_vulkan_rt_instance_moves(const struct xgpu_world_ao_instance_move *moves, uint32_t count)
{
	uint32_t index;

	if (!rt.ready || !moves)
		return;
	for (index = 0; index < count; index++)
	{
		uint32_t given = moves[index].index;

		if (given < rt.given_count)
		{
			if (memcmp(rt.given[given].transform, moves[index].transform, sizeof(moves[index].transform)))
				rt_instance_changed(given, 1);
			memcpy(rt.given[given].transform, moves[index].transform, sizeof(moves[index].transform));
			rt.given_new = 1;
			/* (noted once, for the next build: rt_instances_moved_only,
			rt_instances_write) */
			if (given < XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM && !rt.moved_flags[given])
			{
				rt.moved_flags[given] = 1;
				rt.moved[rt.moved_count++] = given;
			}
		}
	}
}

static VkBuildAccelerationStructureFlagsKHR rt_scene_flags(void)
{
	static int fast_trace = -1;

	if (fast_trace < 0)
	{
		const char *env = getenv("HALO_RT_TLAS_FAST_TRACE");

		/* Default dynamic TLAS to PREFER_FAST_BUILD (HALO_RT_TLAS_FAST_TRACE=1 opts into PREFER_FAST_TRACE). */
		fast_trace = (env && !strcmp(env, "1")) ? 1 : 0;
	}
	return (fast_trace ? VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR :
		VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR) |
		VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR;
}

static uint32_t rt_scene_refit_max(void)
{
	static int limit = -1;

	if (limit < 0)
	{
		const char *env = getenv("HALO_RT_TLAS_REFIT_MAX");

		limit = (env && env[0]) ? atoi(env) : 32;
		if (limit < 0)
			limit = 0;
	}
	return (uint32_t)limit;
}

static float rt_scene_refit_reach(void)
{
	static float min_reach = -1.0f;

	if (min_reach < 0.0f)
	{
		const char *env = getenv("HALO_RT_TLAS_REFIT_REACH");

		min_reach = (env && env[0]) ? (float)atof(env) : 4.0f;
		if (min_reach < 0.5f)
			min_reach = 0.5f;
	}
	return min_reach;
}

/* a scene's structure, with room for count instances (made again where it
has not, or where again: the old let go of once its work is done); 0 if it
cannot be */
static int rt_scene_room(struct rt_scene *scene, uint32_t count, int again)
{
	VkAccelerationStructureGeometryKHR geometry;
	VkAccelerationStructureBuildGeometryInfoKHR info;
	VkAccelerationStructureBuildSizesInfoKHR sizes;
	VkAccelerationStructureCreateInfoKHR create;
	VkDeviceSize scratch_bytes;
	uint32_t capacity;

	if (scene->structure && count <= scene->capacity && !again)
		return 1;
	/* (a scene made again in play is rare: said, as #1765's fault followed one) */
	if (scene->structure && !again)
		host_logf(HOST_LOG_INFO, "vulkan: the ray-traced scene's top level %d made again for %u instances (it had room "
			"for %u)", (int)(scene - rt.scenes), count, scene->capacity);
	if (scene->structure)
		rt_garbage_add(&scene->storage, scene->structure);
	if (scene->instances.buffer)
		rt_garbage_add(&scene->instances, VK_NULL_HANDLE);
	memset(&scene->storage, 0, sizeof(scene->storage));
	memset(&scene->instances, 0, sizeof(scene->instances));
	scene->structure = VK_NULL_HANDLE;
	scene->built = 0;
	for (capacity = 64; capacity < count; capacity *= 2)
		;
	memset(&geometry, 0, sizeof(geometry));
	geometry.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
	geometry.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
	geometry.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
	info.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
	info.flags = rt_scene_flags();
	info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
	info.geometryCount = 1;
	info.pGeometries = &geometry;
	memset(&sizes, 0, sizeof(sizes));
	sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
	rt.sizes(rt.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info, &capacity, &sizes);
	/* (its scratch after its structure, in the same buffer: a build's or a
	refit's, the larger) */
	scratch_bytes = sizes.buildScratchSize > sizes.updateScratchSize ? sizes.buildScratchSize : sizes.updateScratchSize;
	scene->scratch_offset = (sizes.accelerationStructureSize + rt.scratch_alignment - 1) &
		~(VkDeviceSize)(rt.scratch_alignment - 1);
	if (!rt_buffer_make(scene->scratch_offset + scratch_bytes + rt.scratch_alignment,
		VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 0, &scene->storage))
		return 0;
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
	create.buffer = scene->storage.buffer;
	create.size = sizes.accelerationStructureSize;
	create.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
	if (rt.create(rt.device, &create, NULL, &scene->structure) != VK_SUCCESS)
	{
		rt_buffer_free(&scene->storage);
		scene->structure = VK_NULL_HANDLE;
		return 0;
	}
	scene->capacity = capacity;
	return 1;
}

/* a scene's own instance buffer, allocated lazily only for CPU fallback
(!gpu: RT_HOST_NEAR) or the empty scene (host == 0: pure DEVICE_LOCAL); the
normal GPU path writes the single persistent device-local rt.gpu_instances */
static int rt_scene_instances_room(struct rt_scene *scene, uint32_t capacity, int host)
{
	VkDeviceSize bytes = (VkDeviceSize)capacity * sizeof(VkAccelerationStructureInstanceKHR);

	if (scene->instances.buffer && scene->instances.size >= bytes && (!host || scene->instances.mapped))
		return 1;
	if (scene->instances.buffer)
		rt_garbage_add(&scene->instances, VK_NULL_HANDLE);
	memset(&scene->instances, 0, sizeof(scene->instances));
	return rt_buffer_make(bytes,
		VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
		host ? RT_HOST_NEAR : 0, &scene->instances);
}

/* how many of the instances given are traced glass (XGPU_WORLD_AO_INSTANCE_
GLASS: lt2's traced glass draws nothing where none) */
uint32_t xgpu_vulkan_rt_glass_count(void)
{
	uint32_t index, count = 0;

	for (index = 0; index < rt.given_count; index++)
	{
		const struct xgpu_world_ao_instance *given = &rt.given[index];

		if ((given->pad & XGPU_WORLD_AO_INSTANCE_GLASS) && given->mesh < XGPU_STREAM_WORLD_AO_MESHES &&
			rt.meshes[given->mesh] && !rt.meshes[given->mesh]->skinned &&
			(given->kind == XGPU_WORLD_AO_INSTANCE_STRUCTURE || given->kind == XGPU_WORLD_AO_INSTANCE_OBJECT))
			count++;
	}
	return count;
}

/* Project every active traced-glass instance's world bounding sphere through the
 * LT2 camera basis into a conservative screen-space pixel bounding box clamped to
 * clamp_rect. Returns the number of glass instances potentially visible in the
 * frustum (0 lets lt2_glass.comp skip completely instead of tracing 8M full-res rays). */
uint32_t xgpu_vulkan_rt_glass_screen_bounds(const float camera[4][4], const int32_t corners[4],
	const int32_t clamp_rect[4], int32_t out_rect[4])
{
	const float *eye = camera[0], *mid = camera[1], *right = camera[2], *down = camera[3];
	float r2 = right[0] * right[0] + right[1] * right[1] + right[2] * right[2];
	float d2 = down[0] * down[0] + down[1] * down[1] + down[2] * down[2];
	float off_x, off_y, axis[3], a2, a_len;
	float min_x = 1.0e9f, min_y = 1.0e9f, max_x = -1.0e9f, max_y = -1.0e9f;
	float cw, ch;
	uint32_t index, visible = 0;

	if (!camera || !corners || !clamp_rect || !out_rect ||
		clamp_rect[2] <= clamp_rect[0] || clamp_rect[3] <= clamp_rect[1] ||
		corners[2] <= corners[0] || corners[3] <= corners[1] ||
		!(r2 > 1.0e-12f) || !(d2 > 1.0e-12f))
	{
		if (clamp_rect && out_rect)
			memcpy(out_rect, clamp_rect, 4 * sizeof(out_rect[0]));
		return xgpu_vulkan_rt_glass_count();
	}
	off_x = (mid[0] * right[0] + mid[1] * right[1] + mid[2] * right[2]) / r2;
	off_y = (mid[0] * down[0] + mid[1] * down[1] + mid[2] * down[2]) / d2;
	axis[0] = mid[0] - right[0] * off_x - down[0] * off_y;
	axis[1] = mid[1] - right[1] * off_x - down[1] * off_y;
	axis[2] = mid[2] - right[2] * off_x - down[2] * off_y;
	a2 = axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2];
	if (!(a2 > 1.0e-12f))
	{
		memcpy(out_rect, clamp_rect, 4 * sizeof(out_rect[0]));
		return xgpu_vulkan_rt_glass_count();
	}
	a_len = sqrtf(a2);
	cw = (float)(corners[2] - corners[0]);
	ch = (float)(corners[3] - corners[1]);

	for (index = 0; index < rt.given_count; index++)
	{
		const struct xgpu_world_ao_instance *given = &rt.given[index];
		const struct rt_mesh *mesh;
		float cx, cy, cz, scale = 0.0f, rad;
		float wx, wy, wz, dist_axis;
		int c, ci;

		if (!((given->pad & XGPU_WORLD_AO_INSTANCE_GLASS) && given->mesh < XGPU_STREAM_WORLD_AO_MESHES &&
			(mesh = rt.meshes[given->mesh]) != NULL && !mesh->skinned &&
			(given->kind == XGPU_WORLD_AO_INSTANCE_STRUCTURE || given->kind == XGPU_WORLD_AO_INSTANCE_OBJECT)))
			continue;
		for (c = 0; c < 3; c++)
		{
			float col2 = given->transform[0][c] * given->transform[0][c] +
				given->transform[1][c] * given->transform[1][c] +
				given->transform[2][c] * given->transform[2][c];
			if (col2 > scale)
				scale = col2;
		}
		rad = mesh->radius * sqrtf(scale > 0.0f ? scale : 1.0f) + 0.1f;
		cx = given->transform[0][0] * mesh->centre[0] + given->transform[0][1] * mesh->centre[1] +
			given->transform[0][2] * mesh->centre[2] + given->transform[0][3];
		cy = given->transform[1][0] * mesh->centre[0] + given->transform[1][1] * mesh->centre[1] +
			given->transform[1][2] * mesh->centre[2] + given->transform[1][3];
		cz = given->transform[2][0] * mesh->centre[0] + given->transform[2][1] * mesh->centre[1] +
			given->transform[2][2] * mesh->centre[2] + given->transform[2][3];
		wx = cx - eye[0];
		wy = cy - eye[1];
		wz = cz - eye[2];
		dist_axis = (wx * axis[0] + wy * axis[1] + wz * axis[2]) / a_len;
		/* Completely behind camera plane: cannot be hit by any forward eye ray. */
		if (dist_axis + rad <= 0.0f)
			continue;
		/* Sphere straddles camera near plane: conservatively keep full viewport. */
		if (dist_axis - rad <= 0.05f)
		{
			memcpy(out_rect, clamp_rect, 4 * sizeof(out_rect[0]));
			return visible + 1u;
		}
		/* Project all 8 corners of the conservative world AABB around the sphere. */
		{
			float bx0 = 1.0e9f, by0 = 1.0e9f, bx1 = -1.0e9f, by1 = -1.0e9f;

			for (ci = 0; ci < 8; ci++)
			{
				float px = wx + ((ci & 1) ? rad : -rad);
				float py = wy + ((ci & 2) ? rad : -rad);
				float pz = wz + ((ci & 4) ? rad : -rad);
				float along = (px * axis[0] + py * axis[1] + pz * axis[2]) / a2;
				float sx, sy;

				if (along <= 0.005f)
				{
					memcpy(out_rect, clamp_rect, 4 * sizeof(out_rect[0]));
					return visible + 1u;
				}
				sx = (px * right[0] + py * right[1] + pz * right[2]) / (r2 * along) - off_x;
				sy = (px * down[0] + py * down[1] + pz * down[2]) / (d2 * along) - off_y;
				if (sx < bx0) bx0 = sx;
				if (sx > bx1) bx1 = sx;
				if (sy < by0) by0 = sy;
				if (sy > by1) by1 = sy;
			}
			if (bx1 < -1.05f || bx0 > 1.05f || by1 < -1.05f || by0 > 1.05f)
				continue;
			visible++;
			if (bx0 < min_x) min_x = bx0;
			if (bx1 > max_x) max_x = bx1;
			if (by0 < min_y) min_y = by0;
			if (by1 > max_y) max_y = by1;
		}
	}
	if (!visible)
	{
		out_rect[0] = out_rect[1] = out_rect[2] = out_rect[3] = 0;
		return 0;
	}
	out_rect[0] = (int32_t)floorf((float)corners[0] + (min_x + 1.0f) * 0.5f * cw) - 8;
	out_rect[1] = (int32_t)floorf((float)corners[1] + (min_y + 1.0f) * 0.5f * ch) - 8;
	out_rect[2] = (int32_t)ceilf((float)corners[0] + (max_x + 1.0f) * 0.5f * cw) + 8;
	out_rect[3] = (int32_t)ceilf((float)corners[1] + (max_y + 1.0f) * 0.5f * ch) + 8;
	if (out_rect[0] < clamp_rect[0]) out_rect[0] = clamp_rect[0];
	if (out_rect[1] < clamp_rect[1]) out_rect[1] = clamp_rect[1];
	if (out_rect[2] > clamp_rect[2]) out_rect[2] = clamp_rect[2];
	if (out_rect[3] > clamp_rect[3]) out_rect[3] = clamp_rect[3];
	if (out_rect[2] <= out_rect[0] || out_rect[3] <= out_rect[1])
		return 0;
	return visible;
}

/* Wave 66A: Project each visible breakable-glass instance into a tight 2x2-aligned
 * screen rect and merge overlapping or close (<= 32 px gap) rects to a fixed point,
 * yielding up to max_rects strictly disjoint rects (zero pixel overlap so nobarrier
 * parallel dispatches never race on screen RMW). Falls back to 1 full clamp_rect if
 * any glass sphere straddles the camera near plane. */
static void glass_rects_merge_pass(int32_t (*rects)[4], uint32_t *count, int32_t pad)
{
	int merged = 1;

	while (merged)
	{
		uint32_t i, j;

		merged = 0;
		for (i = 0; i < *count && !merged; i++)
		{
			for (j = i + 1u; j < *count; j++)
			{
				if (rects[i][0] <= rects[j][2] + pad && rects[i][2] + pad >= rects[j][0] &&
					rects[i][1] <= rects[j][3] + pad && rects[i][3] + pad >= rects[j][1])
				{
					if (rects[j][0] < rects[i][0]) rects[i][0] = rects[j][0];
					if (rects[j][1] < rects[i][1]) rects[i][1] = rects[j][1];
					if (rects[j][2] > rects[i][2]) rects[i][2] = rects[j][2];
					if (rects[j][3] > rects[i][3]) rects[i][3] = rects[j][3];
					(*count)--;
					if (j < *count)
						memcpy(rects[j], rects[*count], sizeof(rects[0]));
					merged = 1;
					break;
				}
			}
		}
	}
}

uint32_t xgpu_vulkan_rt_glass_screen_rects(const float camera[4][4], const int32_t corners[4],
	const int32_t clamp_rect[4], int32_t (*out_rects)[4], uint32_t max_rects, uint32_t *out_rect_count)
{
	const float *eye, *mid, *right, *down;
	float r2, d2, off_x, off_y, axis[3], a2, a_len, cw, ch;
	uint32_t index, visible = 0, count = 0;
	const int32_t merge_pad = 32;

	if (out_rect_count)
		*out_rect_count = 0;
	if (!out_rects || !max_rects || !out_rect_count)
		return 0;
	if (!camera || !corners || !clamp_rect ||
		clamp_rect[2] <= clamp_rect[0] || clamp_rect[3] <= clamp_rect[1] ||
		corners[2] <= corners[0] || corners[3] <= corners[1])
	{
		uint32_t n = xgpu_vulkan_rt_glass_count();

		if (n && clamp_rect)
		{
			memcpy(out_rects[0], clamp_rect, sizeof(out_rects[0]));
			*out_rect_count = 1u;
		}
		return n;
	}
	eye = camera[0];
	mid = camera[1];
	right = camera[2];
	down = camera[3];
	r2 = right[0] * right[0] + right[1] * right[1] + right[2] * right[2];
	d2 = down[0] * down[0] + down[1] * down[1] + down[2] * down[2];
	if (!(r2 > 1.0e-12f) || !(d2 > 1.0e-12f))
	{
		uint32_t n = xgpu_vulkan_rt_glass_count();

		if (n)
		{
			memcpy(out_rects[0], clamp_rect, sizeof(out_rects[0]));
			*out_rect_count = 1u;
		}
		return n;
	}
	off_x = (mid[0] * right[0] + mid[1] * right[1] + mid[2] * right[2]) / r2;
	off_y = (mid[0] * down[0] + mid[1] * down[1] + mid[2] * down[2]) / d2;
	axis[0] = mid[0] - right[0] * off_x - down[0] * off_y;
	axis[1] = mid[1] - right[1] * off_x - down[1] * off_y;
	axis[2] = mid[2] - right[2] * off_x - down[2] * off_y;
	a2 = axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2];
	if (!(a2 > 1.0e-12f))
	{
		uint32_t n = xgpu_vulkan_rt_glass_count();

		if (n)
		{
			memcpy(out_rects[0], clamp_rect, sizeof(out_rects[0]));
			*out_rect_count = 1u;
		}
		return n;
	}
	a_len = sqrtf(a2);
	cw = (float)(corners[2] - corners[0]);
	ch = (float)(corners[3] - corners[1]);

	for (index = 0; index < rt.given_count; index++)
	{
		const struct xgpu_world_ao_instance *given = &rt.given[index];
		const struct rt_mesh *mesh;
		float cx, cy, cz, scale = 0.0f, rad;
		float wx, wy, wz, dist_axis;
		float bx0 = 1.0e9f, by0 = 1.0e9f, bx1 = -1.0e9f, by1 = -1.0e9f;
		int32_t r[4];
		int c, ci;

		if (!((given->pad & XGPU_WORLD_AO_INSTANCE_GLASS) && given->mesh < XGPU_STREAM_WORLD_AO_MESHES &&
			(mesh = rt.meshes[given->mesh]) != NULL && !mesh->skinned &&
			(given->kind == XGPU_WORLD_AO_INSTANCE_STRUCTURE || given->kind == XGPU_WORLD_AO_INSTANCE_OBJECT)))
			continue;
		for (c = 0; c < 3; c++)
		{
			float col2 = given->transform[0][c] * given->transform[0][c] +
				given->transform[1][c] * given->transform[1][c] +
				given->transform[2][c] * given->transform[2][c];
			if (col2 > scale)
				scale = col2;
		}
		rad = mesh->radius * sqrtf(scale > 0.0f ? scale : 1.0f) + 0.1f;
		cx = given->transform[0][0] * mesh->centre[0] + given->transform[0][1] * mesh->centre[1] +
			given->transform[0][2] * mesh->centre[2] + given->transform[0][3];
		cy = given->transform[1][0] * mesh->centre[0] + given->transform[1][1] * mesh->centre[1] +
			given->transform[1][2] * mesh->centre[2] + given->transform[1][3];
		cz = given->transform[2][0] * mesh->centre[0] + given->transform[2][1] * mesh->centre[1] +
			given->transform[2][2] * mesh->centre[2] + given->transform[2][3];
		wx = cx - eye[0];
		wy = cy - eye[1];
		wz = cz - eye[2];
		dist_axis = (wx * axis[0] + wy * axis[1] + wz * axis[2]) / a_len;
		if (dist_axis + rad <= 0.0f)
			continue;
		if (dist_axis - rad <= 0.05f)
		{
			memcpy(out_rects[0], clamp_rect, sizeof(out_rects[0]));
			*out_rect_count = 1u;
			return visible + 1u;
		}
		for (ci = 0; ci < 8; ci++)
		{
			float px = wx + ((ci & 1) ? rad : -rad);
			float py = wy + ((ci & 2) ? rad : -rad);
			float pz = wz + ((ci & 4) ? rad : -rad);
			float along = (px * axis[0] + py * axis[1] + pz * axis[2]) / a2;
			float sx, sy;

			if (along <= 0.005f)
			{
				memcpy(out_rects[0], clamp_rect, sizeof(out_rects[0]));
				*out_rect_count = 1u;
				return visible + 1u;
			}
			sx = (px * right[0] + py * right[1] + pz * right[2]) / (r2 * along) - off_x;
			sy = (px * down[0] + py * down[1] + pz * down[2]) / (d2 * along) - off_y;
			if (sx < bx0) bx0 = sx;
			if (sx > bx1) bx1 = sx;
			if (sy < by0) by0 = sy;
			if (sy > by1) by1 = sy;
		}
		if (bx1 < -1.05f || bx0 > 1.05f || by1 < -1.05f || by0 > 1.05f)
			continue;
		r[0] = (int32_t)floorf((float)corners[0] + (bx0 + 1.0f) * 0.5f * cw) - 8;
		r[1] = (int32_t)floorf((float)corners[1] + (by0 + 1.0f) * 0.5f * ch) - 8;
		r[2] = (int32_t)ceilf((float)corners[0] + (bx1 + 1.0f) * 0.5f * cw) + 8;
		r[3] = (int32_t)ceilf((float)corners[1] + (by1 + 1.0f) * 0.5f * ch) + 8;
		if (r[0] < clamp_rect[0]) r[0] = clamp_rect[0];
		if (r[1] < clamp_rect[1]) r[1] = clamp_rect[1];
		if (r[2] > clamp_rect[2]) r[2] = clamp_rect[2];
		if (r[3] > clamp_rect[3]) r[3] = clamp_rect[3];
		/* Align to 2x2 pixel blocks relative to clamp_rect origin so 2x2 quads align cleanly. */
		r[0] = clamp_rect[0] + ((r[0] - clamp_rect[0]) & ~1);
		r[1] = clamp_rect[1] + ((r[1] - clamp_rect[1]) & ~1);
		r[2] = clamp_rect[0] + (((r[2] - clamp_rect[0]) + 1) & ~1);
		r[3] = clamp_rect[1] + (((r[3] - clamp_rect[1]) + 1) & ~1);
		if (r[2] > clamp_rect[2]) r[2] = clamp_rect[2];
		if (r[3] > clamp_rect[3]) r[3] = clamp_rect[3];
		if (r[2] <= r[0] || r[3] <= r[1])
			continue;
		visible++;
		/* Merge into an overlapping/close existing rect, or append (merging cheapest pair if full). */
		if (count < max_rects)
		{
			memcpy(out_rects[count++], r, sizeof(r));
			glass_rects_merge_pass(out_rects, &count, merge_pad);
		}
		else
		{
			uint32_t best_i = 0, i;
			int64_t best_waste = INT64_MAX;

			for (i = 0; i < count; i++)
			{
				int32_t u0 = r[0] < out_rects[i][0] ? r[0] : out_rects[i][0];
				int32_t u1 = r[1] < out_rects[i][1] ? r[1] : out_rects[i][1];
				int32_t u2 = r[2] > out_rects[i][2] ? r[2] : out_rects[i][2];
				int32_t u3 = r[3] > out_rects[i][3] ? r[3] : out_rects[i][3];
				int64_t ua = (int64_t)(u2 - u0) * (int64_t)(u3 - u1);
				int64_t ea = (int64_t)(out_rects[i][2] - out_rects[i][0]) *
					(int64_t)(out_rects[i][3] - out_rects[i][1]);
				int64_t waste = ua - ea;

				if (waste < best_waste)
				{
					best_waste = waste;
					best_i = i;
				}
			}
			if (r[0] < out_rects[best_i][0]) out_rects[best_i][0] = r[0];
			if (r[1] < out_rects[best_i][1]) out_rects[best_i][1] = r[1];
			if (r[2] > out_rects[best_i][2]) out_rects[best_i][2] = r[2];
			if (r[3] > out_rects[best_i][3]) out_rects[best_i][3] = r[3];
			glass_rects_merge_pass(out_rects, &count, merge_pad);
		}
	}
	*out_rect_count = count;
	return visible;
}

/* an instance as the device takes it (0: left out) */
static int rt_instance_of(const struct xgpu_world_ao_instance *given, VkAccelerationStructureInstanceKHR *instance)
{
	const struct rt_mesh *mesh = given->mesh < XGPU_STREAM_WORLD_AO_MESHES ? rt.meshes[given->mesh] : NULL;
	VkDeviceAddress address;
	int row, column;

	/* (inactive tombstone slot: mask 0 with a permanent rigid non-zero BLAS so
	TLAS MODE_UPDATE_KHR never sees 0 <-> non-0 BLAS transitions or freed skinned BLASes) */
	if (given->kind == XGPU_WORLD_AO_INSTANCE_INACTIVE)
	{
		if (!mesh || mesh->skinned || !mesh->structure || !mesh->address)
			return 0;
		memset(instance, 0, sizeof(*instance));
		for (row = 0; row < 3; row++)
		{
			for (column = 0; column < 4; column++)
			{
				float value = given->transform[row][column];

				if (!isfinite(value) || fabsf(value) > 1.0e6f)
					return 0;
				instance->transform.matrix[row][column] = value;
			}
		}
		instance->instanceCustomIndex = 0;
		instance->mask = 0;
		instance->instanceShaderBindingTableRecordOffset = given->mesh;
		instance->flags = 0;
		instance->accelerationStructureReference = mesh->address;
		return 1;
	}
	if (!mesh || given->owner >= XGPU_WORLD_AO_INSTANCE_OWNERS ||
		(given->kind != XGPU_WORLD_AO_INSTANCE_STRUCTURE && given->kind != XGPU_WORLD_AO_INSTANCE_OBJECT &&
			given->kind != XGPU_WORLD_AO_INSTANCE_FIRST_PERSON && given->kind != XGPU_WORLD_AO_INSTANCE_PLAYER &&
			given->kind != XGPU_WORLD_AO_INSTANCE_SHADOWLESS && given->kind != XGPU_WORLD_AO_INSTANCE_GLOW))
		return 0;
	/* (a skinned mesh's: its object's, skinned and refit this frame; a
	posed one's alone) */
	address = mesh->skinned ? (given->pad ? rt_skinned_address(given) : 0) : mesh->structure ? mesh->address : 0;
	if (!address)
		return 0;
	memset(instance, 0, sizeof(*instance));
	for (row = 0; row < 3; row++)
	{
		for (column = 0; column < 4; column++)
		{
			float value = given->transform[row][column];

			if (!isfinite(value) || fabsf(value) > 1.0e6f)
				return 0;
			instance->transform.matrix[row][column] = value;
		}
	}
	instance->instanceCustomIndex = given->owner;
	instance->mask = given->kind;
	/* (an object classed still and never seen to move: the still world's
	bit too, lt2's bake's, XGPU_VULKAN_INSTANCE_STILL) */
	if (given->kind == XGPU_WORLD_AO_INSTANCE_OBJECT && given >= rt.given && given < rt.given + rt.given_count &&
		rt_instance_flags((uint32_t)(given - rt.given)) == SCENE_INSTANCE_STILL_BIT)
		instance->mask |= XGPU_VULKAN_INSTANCE_STILL;
	/* (any other object's: one that can move, XGPU_VULKAN_INSTANCE_MOVING) */
	else if (given->kind == XGPU_WORLD_AO_INSTANCE_OBJECT)
		instance->mask |= XGPU_VULKAN_INSTANCE_MOVING;
	/* (traced glass: the shadowless objects' bit, which nothing sends any
	more, its own, lt/lt2_glass.comp's mask; a rigid mesh's alone, a skinned
	one's pad being its pose's key) */
	if ((given->pad & XGPU_WORLD_AO_INSTANCE_GLASS) && !mesh->skinned &&
		(given->kind == XGPU_WORLD_AO_INSTANCE_STRUCTURE || given->kind == XGPU_WORLD_AO_INSTANCE_OBJECT))
		instance->mask |= XGPU_WORLD_AO_INSTANCE_SHADOWLESS;
	/* (its mesh, for the hit table: ray queries have no other use for it) */
	instance->instanceShaderBindingTableRecordOffset = given->mesh;
	/* (the structure's opaque geometry stops a ray at once, its
	alpha-tested one is a candidate: the meshes' geometries say which. An
	object's the same with the light-transport pass on, whose queries
	leave a pixel's own object out exactly without its candidates: where
	the hit a ray commits is one of the objects it leaves out, it is walked
	again in this scene with every triangle a candidate
	(gl_RayFlagsNoOpaqueEXT: the old light pass's visible_through, the old light pass's
	trace, lt2_common.glsl's LT2_SKIP_WALK; xgpu_spirv.c's
	lt_forward_visible): one scene, no twin of it. The other passes'
	queries (the ray-traced shadows, occlusion, bounce: none of them drawn
	with it on) leave theirs out by candidates alone, so with it off every
	object triangle is one) */
	instance->flags = given->kind == XGPU_WORLD_AO_INSTANCE_STRUCTURE ?
		VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR :
		(rt.objects_opaque ? 0 : VK_GEOMETRY_INSTANCE_FORCE_NO_OPAQUE_BIT_KHR) |
		(rt.flip ? VK_GEOMETRY_INSTANCE_TRIANGLE_FLIP_FACING_BIT_KHR : 0);
	instance->accelerationStructureReference = address;
	return 1;
}

/* a scene's instances built into its structure, in the commands; or,
from (not NULL), its structure refit from from's, whose instances were
the same but for their transforms (and their structures' contents: a
skinned object's refit), as rt_scene_refits found */
static void rt_scene_build(VkCommandBuffer commands, struct rt_scene *scene, uint32_t count, const struct rt_scene *from,
	VkDeviceAddress instances_address)
{
	VkAccelerationStructureGeometryKHR geometry;
	VkAccelerationStructureBuildGeometryInfoKHR info;
	VkAccelerationStructureBuildRangeInfoKHR range;
	const VkAccelerationStructureBuildRangeInfoKHR *ranges = &range;
	VkMemoryBarrier barrier;

	memset(&geometry, 0, sizeof(geometry));
	geometry.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
	geometry.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
	geometry.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
	geometry.geometry.instances.data.deviceAddress = instances_address;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
	info.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
	info.flags = rt_scene_flags();
	info.mode = from ? VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR : VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
	info.srcAccelerationStructure = from ? from->structure : VK_NULL_HANDLE;
	info.geometryCount = 1;
	info.pGeometries = &geometry;
	info.dstAccelerationStructure = scene->structure;
	info.scratchData.deviceAddress = ((scene->storage.address + rt.scratch_alignment - 1) &
		~(VkDeviceAddress)(rt.scratch_alignment - 1)) + scene->scratch_offset;
	memset(&range, 0, sizeof(range));
	range.primitiveCount = count;
	rt.build(commands, 1, &info, &ranges);
	/* (built before the pass's ray queries read it) */
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
	barrier.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
	rt.barrier(commands, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
		VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
		VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR |
		rt_ser_stage_bit(),
		0, 1, &barrier, 0, NULL, 0, NULL);
	scene->built = 1;
	scene->count = count;
}

/* a built instance's world bounding sphere: its mesh's, by its transform
(the radius by its longest axis: a rigid transform's scale) */
static void rt_instance_sphere(const VkAccelerationStructureInstanceKHR *instance, float sphere[4])
{
	const struct rt_mesh *mesh = rt.meshes[instance->instanceShaderBindingTableRecordOffset];
	const float (*matrix)[4] = instance->transform.matrix;
	float scale = 0.0f;
	int row, column;

	for (row = 0; row < 3; row++)
	{
		sphere[row] = matrix[row][0] * mesh->centre[0] + matrix[row][1] * mesh->centre[1] +
			matrix[row][2] * mesh->centre[2] + matrix[row][3];
	}
	for (column = 0; column < 3; column++)
	{
		scale = fmaxf(scale, matrix[0][column] * matrix[0][column] + matrix[1][column] * matrix[1][column] +
			matrix[2][column] * matrix[2][column]);
	}
	sphere[3] = mesh->radius * sqrtf(scale);
}

/* whether this build's instances (rt.instances_now, count) may refit the
scene last built (its index plus one: rt.refit_scene) rather than build a
new tree: the same instances in the same order, each the same in all but
its transform (its structure the same one: a skinned object's refit
changes only its contents), and none moved out of the space it held at the
last full build (its bounding sphere then and now no longer overlapping:
the tree's grouping of it no longer holds, and a refit's boxes would span
both places). A refit's hits are the same geometry's: the same triangles,
the same transforms, the same flags and masks */
static int rt_scene_refits(uint32_t count)
{
	/* (an instance's transform first, then the rest) */
	const size_t past = sizeof(VkTransformMatrixKHR);
	const struct rt_scene *from;
	uint32_t index, activated = 0;

	if (!rt.refit_scene || !count || count != rt.instances_last_count || rt.refit_streak >= rt_scene_refit_max())
		return 0;
	from = &rt.scenes[rt.refit_scene - 1];
	if (!from->built || !from->structure || from->count != count)
		return 0;
	for (index = 0; index < count; index++)
	{
		const VkAccelerationStructureInstanceKHR *now = &rt.instances_now[index], *last = &rt.instances_last[index];
		float sphere[4], x, y, z, reach;

		/* Vulkan MODE_UPDATE_KHR requires identical BLAS reference and flags per slot */
		if (!now->accelerationStructureReference ||
			now->accelerationStructureReference != last->accelerationStructureReference ||
			now->flags != last->flags)
			return 0;
		/* valid tombstone: zero-scale collapsed point cannot bloat BVH */
		if (now->mask == 0u)
			continue;
		/* newly activated tombstone slot: allow up to 24 per frame (refit_streak >= 64u rebuilds cleanly);
		seed built_spheres[index] to its spawn sphere so subsequent small moves refit too */
		if (last->mask == 0u)
		{
			if (++activated > 24u)
				return 0;
			rt_instance_sphere(now, rt.built_spheres[index]);
			continue;
		}
		if (memcmp((const char *)now + past, (const char *)last + past, sizeof(*now) - past))
			return 0;
		if (!memcmp(&now->transform, &last->transform, sizeof(now->transform)))
			continue;
		rt_instance_sphere(now, sphere);
		x = sphere[0] - rt.built_spheres[index][0];
		y = sphere[1] - rt.built_spheres[index][1];
		z = sphere[2] - rt.built_spheres[index][2];
		reach = sphere[3] + rt.built_spheres[index][3];
		if (reach < rt_scene_refit_reach())
			reach = rt_scene_refit_reach();
		if (x * x + y * y + z * z > reach * reach)
			return 0;
	}
	return 1;
}

/* whether this build's instances may refit the scene last built, where
only transforms moved since it (rt_instances_moved_only): rt_scene_refits'
answer, from the moved instances alone. The others are as instances_last
holds them (the same state: instances_serial; the same transform: none
moved), so they pass its test as they did; each moved one's transform is
compared with its last, and where it differs, tested against its sphere at
the last full build as rt_scene_refits tests it. instances_last takes the
moved transforms (it is this build's instances then, as the swap makes it
after a build of its own) */
static int rt_scene_refits_moved(uint32_t count)
{
	const struct rt_scene *from = rt.refit_scene ? &rt.scenes[rt.refit_scene - 1] : NULL;
	int refits = from && count && count == rt.instances_last_count && from->built && from->structure &&
		from->count == count && rt.refit_streak < rt_scene_refit_max();
	uint32_t index;

	for (index = 0; index < rt.moved_count; index++)
	{
		uint32_t built = rt.built_of[rt.moved[index]];
		VkAccelerationStructureInstanceKHR *last;
		float sphere[4], x, y, z, reach;

		if (built == RT_NOT_BUILT)
			continue;
		last = &rt.instances_last[built];
		/* (rt_instance_of's transform: each value as given, checked finite
		by rt_instances_moved_only) */
		if (!memcmp(&last->transform, rt.given[rt.moved[index]].transform, sizeof(last->transform)))
			continue;
		memcpy(&last->transform, rt.given[rt.moved[index]].transform, sizeof(last->transform));
		if (!refits || last->mask == 0u)
			continue;
		rt_instance_sphere(last, sphere);
		x = sphere[0] - rt.built_spheres[built][0];
		y = sphere[1] - rt.built_spheres[built][1];
		z = sphere[2] - rt.built_spheres[built][2];
		reach = sphere[3] + rt.built_spheres[built][3];
		if (reach < rt_scene_refit_reach())
			reach = rt_scene_refit_reach();
		if (x * x + y * y + z * z > reach * reach)
			refits = 0;
	}
	return refits;
}

/* ---------- the instances written on the GPU (lt/instances.comp)

The scenes' instance buffers are written by a compute pass in the build's
commands rather than by the CPU, which sends only what changed: the given
instances' transforms that moved (scattered into the transforms kept on
the GPU) and, only where an instance's state other than its transform
changed (rt.instances_serial, the meshes' serial, a list given, a moved
instance's own state), the records: rt_instance_of's words for each built
instance but its transform, made on the CPU as before (the same function,
the same order, so the same instances, built ids and custom indices). The
pass copies words (never floats), so each instance is bit for bit what the
CPU wrote. Where the pipelines cannot be made (or the list is longer than
the kept transforms hold) the CPU writes them, as before */

/* the pipelines, their sets and the kept transforms, made at the first
use (0: none, the CPU writes the instances) */
static int rt_instances_pipeline_make(void)
{
	VkShaderModule module;
	VkDescriptorSetLayoutBinding bindings[RT_INSTANCES_BUFFERS];
	VkDescriptorSetLayoutCreateInfo layout;
	VkPipelineLayoutCreateInfo pipeline_layout;
	VkComputePipelineCreateInfo pipeline;
	VkSpecializationMapEntry entry;
	VkSpecializationInfo specialization;
	VkDescriptorPoolSize size;
	VkDescriptorPoolCreateInfo pool;
	VkDescriptorSetLayout layouts[RT_SCENES];
	VkDescriptorSetAllocateInfo allocate;
	uint32_t which, mode;

	if (rt.instances_made)
		return 1;
	if (rt.instances_failed || !rt.create_layout || !rt.create_pool || !rt.allocate_sets || !rt.update_sets ||
		!rt.create_pipeline_layout || !rt.create_compute || !rt.bind_pipeline || !rt.bind_sets || !rt.dispatch ||
		!(module = xgpu_vulkan_lt_kernel("instances.comp")))
		goto failed;
	memset(bindings, 0, sizeof(bindings));
	for (which = 0; which < RT_INSTANCES_BUFFERS; which++)
	{
		bindings[which].binding = which;
		bindings[which].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		bindings[which].descriptorCount = 1;
		bindings[which].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	}
	memset(&layout, 0, sizeof(layout));
	layout.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	layout.bindingCount = RT_INSTANCES_BUFFERS;
	layout.pBindings = bindings;
	if (rt.create_layout(rt.device, &layout, NULL, &rt.instances_layout) != VK_SUCCESS)
	{
		rt.instances_layout = VK_NULL_HANDLE;
		goto failed;
	}
	memset(&pipeline_layout, 0, sizeof(pipeline_layout));
	pipeline_layout.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	pipeline_layout.setLayoutCount = 1;
	pipeline_layout.pSetLayouts = &rt.instances_layout;
	if (rt.create_pipeline_layout(rt.device, &pipeline_layout, NULL, &rt.instances_pipeline_layout) != VK_SUCCESS)
	{
		rt.instances_pipeline_layout = VK_NULL_HANDLE;
		goto failed;
	}
	/* (the kernel's MODE: 0 the build's instances, 1 the moves) */
	entry.constantID = 0;
	entry.offset = 0;
	entry.size = sizeof(mode);
	memset(&specialization, 0, sizeof(specialization));
	specialization.mapEntryCount = 1;
	specialization.pMapEntries = &entry;
	specialization.dataSize = sizeof(mode);
	specialization.pData = &mode;
	for (mode = 0; mode < 2; mode++)
	{
		memset(&pipeline, 0, sizeof(pipeline));
		pipeline.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
		pipeline.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		pipeline.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
		pipeline.stage.module = module;
		pipeline.stage.pName = "main";
		pipeline.stage.pSpecializationInfo = &specialization;
		pipeline.layout = rt.instances_pipeline_layout;
		if (rt.create_compute(rt.device, xgpu_vulkan_pipeline_cache(), 1, &pipeline, NULL, &rt.instances_pipelines[mode]) != VK_SUCCESS)
		{
			rt.instances_pipelines[mode] = VK_NULL_HANDLE;
			goto failed;
		}
		xgpu_vulkan_pipeline_cache_grew(1);
	}
	size.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	size.descriptorCount = RT_SCENES * RT_INSTANCES_BUFFERS;
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool.maxSets = RT_SCENES;
	pool.poolSizeCount = 1;
	pool.pPoolSizes = &size;
	if (rt.create_pool(rt.device, &pool, NULL, &rt.instances_pool) != VK_SUCCESS)
	{
		rt.instances_pool = VK_NULL_HANDLE;
		goto failed;
	}
	for (which = 0; which < RT_SCENES; which++)
		layouts[which] = rt.instances_layout;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocate.descriptorPool = rt.instances_pool;
	allocate.descriptorSetCount = RT_SCENES;
	allocate.pSetLayouts = layouts;
	if (rt.allocate_sets(rt.device, &allocate, rt.instances_sets) != VK_SUCCESS)
		goto failed;
	if (!rt_buffer_make((VkDeviceSize)SCENE_INSTANCES_MOST * 48u, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 0,
		&rt.transforms))
		goto failed;
	if (!rt_buffer_make((VkDeviceSize)SCENE_INSTANCES_MOST * sizeof(VkAccelerationStructureInstanceKHR),
		VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 0,
		&rt.gpu_instances))
		goto failed;
	rt.instances_made = 1;
	rt.transforms_whole = 1;
	rt.gpu_instances_valid = 0;
	return 1;
failed:
	rt.instances_failed = 1;
	host_logf(HOST_LOG_WARN, "vulkan: the ray-traced scene's instances cannot be written on the GPU: written on the CPU");
	rt_buffer_free(&rt.transforms);
	rt_buffer_free(&rt.gpu_instances);
	for (mode = 0; mode < 2; mode++)
	{
		if (rt.instances_pipelines[mode])
			rt.destroy_pipeline(rt.device, rt.instances_pipelines[mode], NULL);
		rt.instances_pipelines[mode] = VK_NULL_HANDLE;
	}
	return 0;
}

/* whether this build's instances differ from the last build's only in
the transforms of the instances moved since (rt.moved): the last build's
made so, kept (rt.instances_kept), no state of theirs changed since its
records were made (rt.instances_serial, the meshes'), and each moved one
rt_instance_of's as it was in all but its transform (left out or not as
it was, its words past the transform the same: its transform is checked
there). Then the records, built ids and colours stand, and only the moved
transforms are sent */
static int rt_instances_moved_only(void)
{
	/* (an instance's transform first, then the rest) */
	const size_t past = sizeof(VkTransformMatrixKHR);
	uint32_t index;

	if (!rt.instances_kept || rt.instances_seen != rt.instances_serial || rt.meshes_seen != rt.meshes_serial ||
		rt.given_count > rt.instances_room)
		return 0;
	for (index = 0; index < rt.moved_count; index++)
	{
		uint32_t given = rt.moved[index], built = rt.built_of[given];
		VkAccelerationStructureInstanceKHR each;
		int kept = rt_instance_of(&rt.given[given], &each);

		if (kept != (built != RT_NOT_BUILT))
			return 0;
		if (kept && (built >= rt.instances_last_count ||
			memcmp((const char *)&each + past, (const char *)&rt.instances_last[built] + past, sizeof(each) - past)))
			return 0;
	}
	return 1;
}

/* the records from this build's instances (rt.instances_now, count; each
given one's built id in rt.built_of): RT_RECORD_WORDS a built instance,
its given index, then its words past the transform (custom index | mask <<
24, offset | flags << 24, the structure's address, low then high) */
static void rt_instances_records(uint32_t count)
{
	uint32_t index;

	for (index = 0; index < rt.given_count; index++)
	{
		uint32_t built = rt.built_of[index], *record;

		if (built == RT_NOT_BUILT || built >= count)
			continue;
		record = &rt.records[(size_t)built * RT_RECORD_WORDS];
		record[0] = index;
		memcpy(&record[1], (const uint32_t *)&rt.instances_now[built] + 12, 16);
	}
	for (index = 0; index < rt.clutter_built_count; index++)
	{
		uint32_t built = rt.clutter_built[index], *record;

		if (built >= count)
			continue;
		record = &rt.records[(size_t)built * RT_RECORD_WORDS];
		record[0] = SCENE_INSTANCES_MOST - 1u - index;
		memcpy(&record[1], (const uint32_t *)&rt.instances_now[built] + 12, 16);
	}
}

/* the scene's instances (count) written by the pass, in the commands,
before their builds read them: the moves (every given instance's
transform where rt.transforms_whole) scattered
into the kept transforms, then each built instance from its record and its
given instance's transform. The scene's upload (no work not yet done reads
it: its scene's) holds the pass's words, the records (written again only
where it holds others) and the moves. 0: none written (no room) */
static int rt_instances_write(VkCommandBuffer commands, struct rt_scene *scene, uint32_t count, int moved_only)
{
	uint32_t which = (uint32_t)(scene - rt.scenes);
	int patch_only = moved_only && !rt.transforms_whole && rt.gpu_instances_valid;
	uint32_t moves = rt.transforms_whole ? (rt.given_count + rt.clutter_built_count) : rt.moved_count;
	uint32_t moves_at = 4u + scene->capacity * RT_RECORD_WORDS, index, *words;
	uint32_t moves_cap = moves > scene->capacity ? moves : scene->capacity;
	VkDeviceSize bytes = ((VkDeviceSize)moves_at + (VkDeviceSize)moves_cap * RT_MOVE_WORDS) * 4u;
	VkDescriptorBufferInfo buffers[RT_INSTANCES_BUFFERS];
	VkWriteDescriptorSet write;
	VkMemoryBarrier barrier;

	/* (steady-state frame with no moved transforms and persistent device-local
	rt.gpu_instances already populated—or empty build with nothing to write:
	zero upload, zero compute dispatch, zero compute barriers needed) */
	if (!moves && (patch_only || !count))
		return 1;
	if (scene->upload.size < bytes)
	{
		if (scene->upload.buffer)
			rt_garbage_add(&scene->upload, VK_NULL_HANDLE);
		memset(&scene->upload, 0, sizeof(scene->upload));
		scene->instances_bound[0] = VK_NULL_HANDLE;
		scene->records_version = 0;
		if (!rt_buffer_make(bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, RT_HOST_NEAR, &scene->upload))
			return 0;
	}
	/* (written in order, never read: RT_HOST_NEAR) */
	words = scene->upload.mapped;
	words[0] = moves;
	words[1] = count;
	/* (word 2 reserved: once the twin's) */
	words[2] = 0;
	words[3] = moves_at;
	if (!patch_only && scene->records_version != rt.records_version)
	{
		memcpy(&words[4], rt.records, (size_t)count * RT_RECORD_WORDS * 4u);
		scene->records_version = rt.records_version;
	}
	for (index = 0; index < moves; index++)
	{
		if (rt.transforms_whole && index >= rt.given_count)
		{
			uint32_t ci = index - rt.given_count;
			uint32_t src = rt.clutter_built_src[ci];
			uint32_t given = SCENE_INSTANCES_MOST - 1u - ci;

			words[moves_at + index * RT_MOVE_WORDS] = given;
			words[moves_at + index * RT_MOVE_WORDS + 1u] = RT_NOT_BUILT;
			memcpy(&words[moves_at + index * RT_MOVE_WORDS + 2u], rt.clutter_insts[src].xform, 48);
		}
		else
		{
			uint32_t given = rt.transforms_whole ? index : rt.moved[index];
			uint32_t built = RT_NOT_BUILT;

			if (patch_only && rt.built_of[given] < count)
				built = rt.built_of[given];
			words[moves_at + index * RT_MOVE_WORDS] = given;
			words[moves_at + index * RT_MOVE_WORDS + 1u] = built;
			memcpy(&words[moves_at + index * RT_MOVE_WORDS + 2u], rt.given[given].transform, 48);
		}
	}
	if (scene->instances_bound[0] != scene->upload.buffer ||
		scene->instances_bound[1] != rt.transforms.buffer ||
		scene->instances_bound[2] != rt.gpu_instances.buffer)
	{
		memset(buffers, 0, sizeof(buffers));
		buffers[0].buffer = scene->upload.buffer;
		buffers[1].buffer = rt.transforms.buffer;
		buffers[2].buffer = rt.gpu_instances.buffer;
		for (index = 0; index < RT_INSTANCES_BUFFERS; index++)
			buffers[index].range = VK_WHOLE_SIZE;
		memset(&write, 0, sizeof(write));
		write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		write.dstSet = rt.instances_sets[which];
		write.dstBinding = 0;
		write.descriptorCount = RT_INSTANCES_BUFFERS;
		write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		write.pBufferInfo = buffers;
		rt.update_sets(rt.device, 1, &write, 0, NULL);
		scene->instances_bound[0] = scene->upload.buffer;
		scene->instances_bound[1] = rt.transforms.buffer;
		scene->instances_bound[2] = rt.gpu_instances.buffer;
	}
	/* (the kept transforms and persistent device-local instance buffer: no
	earlier compute pass writes or TLAS build reads still in flight) */
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
	rt.barrier(commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
		VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &barrier, 0, NULL, 0, NULL);
	rt.bind_sets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, rt.instances_pipeline_layout, 0, 1,
		&rt.instances_sets[which], 0, NULL);
	if (moves)
	{
		rt.bind_pipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, rt.instances_pipelines[1]);
		rt.dispatch(commands, (moves + 63u) / 64u, 1, 1);
		/* (in full mode, moved transforms must be visible before MODE 0 reads them) */
		if (!patch_only && count)
		{
			barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
			barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
			rt.barrier(commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &barrier, 0,
				NULL, 0, NULL);
		}
	}
	if (!patch_only && count)
	{
		rt.bind_pipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, rt.instances_pipelines[0]);
		rt.dispatch(commands, (count + 63u) / 64u, 1, 1);
	}
	/* (written before the builds read them: an instance buffer is a
	build's input, read as a shader's) */
	barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
	rt.barrier(commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, 0, 1,
		&barrier, 0, NULL, 0, NULL);
	return 1;
}

/* a build that made no scene: the next one's state made again, its
transforms all sent */
static void rt_instances_lost(void)
{
	rt.instances_kept = 0;
	rt.transforms_whole = 1;
	rt.gpu_instances_valid = 0;
	rt_moved_clear();
}

/* the empty scene, made and built once (0 if it cannot be) */
static int rt_empty_scene(void)
{
	if (rt.empty.built)
		return 1;
	if (!rt.empty.structure && !rt_scene_room(&rt.empty, 0, 0))
		return 0;
	if (!rt_scene_instances_room(&rt.empty, rt.empty.capacity, 0))
		return 0;
	rt_scene_build(xgpu_vulkan_early_commands(), &rt.empty, 0, NULL, rt.empty.instances.address);
	return 1;
}

/* the frame's instances' colours (xgpu_stream.h's WORLD_AO_MESH
_INSTANCE_COLOURS), kept until the scene is built (their pairs counted by
the instances given after them: rt_scene_colours_begin checks them) */
void xgpu_vulkan_rt_instance_colours(const uint32_t *words, uint32_t count)
{
	rt.colours_version++;
	rt.colour_count = 0;
	if (!words || count > RT_INSTANCE_WORDS)
		return;
	if (!rt.colours && !(rt.colours = malloc((size_t)RT_INSTANCE_WORDS * 4u)))
		return;
	memcpy(rt.colours, words, (size_t)count * 4u);
	rt.colour_count = count;
}

/* where the current scene's instances' colours start in the hit table
(words: XGPU_SPIRV_RT_HIT_INSTANCES's copy; 0 none) */
uint32_t xgpu_vulkan_rt_instances_at(void)
{
	return rt.current >= 0 ? rt.instances_at : 0u;
}

/* (the scene's copy: its entries the given's, checked whole (a pair for
each instance given, the rest whole entries, each material in range: else
none of them), then its pairs written as its instances are kept, by the
built instance's id: rt_scene_colour) */
static uint32_t rt_scene_colours_begin(uint32_t which)
{
	uint32_t at = RT_HIT_INSTANCES + which * RT_INSTANCE_WORDS, pairs = rt.given_count * 2u, entries, index;
	int good = rt.hit_words && rt.colour_count >= pairs && (rt.colour_count - pairs) % 3u == 0u;

	entries = good ? (rt.colour_count - pairs) / 3u : 0u;
	for (index = 0; good && index < rt.given_count; index++)
		good = rt.colours[2u * index] <= entries && rt.colours[2u * index + 1u] <= entries - rt.colours[2u * index];
	for (index = 0; good && index < entries; index++)
		good = rt.colours[pairs + 3u * index] < XGPU_WORLD_RT_MATERIALS;
	if (!good)
		rt.colour_count = 0;
	else if (entries)
		rt_hit_write(at + 2u * SCENE_INSTANCES_MOST, rt.colours + pairs, 3u * entries);
	return at;
}

static void rt_scene_colour(uint32_t at, uint32_t given, uint32_t built)
{
	static const uint32_t none[2];

	if (!rt.hit_words || built >= SCENE_INSTANCES_MOST)
		return;
	rt_hit_write(at + 2u * built, rt.colour_count ? rt.colours + 2u * given : none, 2);
}

/* the scene's copy of the instances' colours in the hit table, written
where it holds others (the colours given, the built ids (the records'
version: each build that made them again) or the hit table changed since
it was last written: the same words otherwise) */
static void rt_scene_colours(const struct rt_scene *scene)
{
	uint32_t which = (uint32_t)(scene - rt.scenes), at, index;
	uint64_t key[3];

	key[0] = rt.colours_version;
	key[1] = rt.records_version;
	key[2] = rt.hit_table_version;
	if (!memcmp(rt.scenes[which].colours_key, key, sizeof(key)))
		return;
	at = rt_scene_colours_begin(which);
	for (index = 0; index < rt.given_count; index++)
	{
		if (rt.built_of[index] != RT_NOT_BUILT)
			rt_scene_colour(at, index, rt.built_of[index]);
	}
	for (index = 0; index < rt.clutter_built_count; index++)
	{
		static const uint32_t none[2] = { 0u, 0u };
		uint32_t built = rt.clutter_built[index];

		if (rt.hit_words && built < SCENE_INSTANCES_MOST)
			rt_hit_write(at + 2u * built, none, 2);
	}
	memcpy(rt.scenes[which].colours_key, key, sizeof(key));
}

/* this build's scene (count instances: rt.instances_now's where the CPU
writes them, or the GPU's from the records and the kept transforms),
refit from from where it may be; 0 if none could be made */
static int rt_scene_make(VkCommandBuffer commands, uint64_t serial, uint32_t count, const struct rt_scene *from, int gpu,
	int moved_only)
{
	struct rt_scene *scene = NULL;
	VkAccelerationStructureInstanceKHR *swap;
	VkDeviceAddress instances_address;
	uint64_t done;
	uint32_t index;
	int which;

	/* (a scene no work recorded so far reads, the GPU done with it; the
	oldest waited for where none is) */
	done = xgpu_vulkan_completed();
	for (which = 0; which < RT_SCENES && !scene; which++)
	{
		if (rt.scenes[which].used < serial && rt.scenes[which].used <= done)
			scene = &rt.scenes[which];
	}
	if (!scene)
	{
		struct rt_scene *oldest = &rt.scenes[0];

		for (which = 1; which < RT_SCENES; which++)
		{
			if (rt.scenes[which].used < oldest->used)
				oldest = &rt.scenes[which];
		}
		if (oldest->used >= serial)
			return 0;
		xgpu_vulkan_wait(oldest->used);
		scene = oldest;
	}
	{
		uint32_t room_need = rt.given_count + rt.clutter_built_count;
		if (room_need < count)
			room_need = count;
		if (room_need > SCENE_INSTANCES_MOST)
			room_need = SCENE_INSTANCES_MOST;
		if (!rt_scene_room(scene, room_need, rt.remake_every && ++rt.remakes % rt.remake_every == 0))
		{
			if (!rt.failed_said)
				host_logf(HOST_LOG_WARN, "vulkan: display.ambient_occlusion \"ray_traced\"'s scene cannot be made: drawn as \"world\"");
			rt.failed_said = 1;
			return 0;
		}
	}
	/* (refit into a scene with room for the tree refit: the same one,
	unless it was made again, or another as large) */
	if (from && (scene == from ? !scene->built : scene->capacity < from->capacity))
		from = NULL;
	/* the instances: the persistent device-local buffer written on the GPU, or
	a host-visible fallback buffer written here */
	if (gpu)
	{
		if (!rt_instances_write(commands, scene, count, moved_only))
			return 0;
		instances_address = rt.gpu_instances.address;
	}
	else
	{
		if (!rt_scene_instances_room(scene, scene->capacity, 1))
			return 0;
		memcpy(scene->instances.mapped, rt.instances_now, (size_t)count * sizeof(*rt.instances_now));
		instances_address = scene->instances.address;
	}
	rt_scene_colours(scene);
	if (rt.objects_opaque)
		rt_scene_records(scene);
	rt_scene_build(commands, scene, count, from, instances_address);
	scene->used = serial;
	/* (a refit's source is read by this submission's build too: not made
	again before it is done, as a scene the passes read is not. Its last
	pass's read may be an earlier submission's) */
	if (from)
		rt.scenes[from - rt.scenes].used = serial;
	rt.scene_builds += !from;
	rt.scene_refits += from != NULL;
	rt.refit_streak = from ? rt.refit_streak + 1u : 0u;
	rt.current = (int)(scene - rt.scenes);
	/* (the next build may refit it, with these instances: instances_last,
	which a build of moves alone has made so already) */
	if (!moved_only)
	{
		swap = rt.instances_last;
		rt.instances_last = rt.instances_now;
		rt.instances_now = swap;
		rt.instances_last_count = count;
	}
	/* (a new tree: its instances' spheres, which the refits after it keep
	to) */
	if (!from)
	{
		for (index = 0; index < count; index++)
			rt_instance_sphere(&rt.instances_last[index], rt.built_spheres[index]);
	}
	rt.refit_scene = rt.current + 1;
	rt.instances_at = RT_HIT_INSTANCES + (uint32_t)rt.current * RT_INSTANCE_WORDS;
	rt.scene_generation++;
	return 1;
}

/* the scene's own kernels' pipelines (the instances' writer, the light
tree's emitters' list, the skinning, the micromaps' states), made at a map's
preparation, beside its draws' (xgpu_vulkan_lt_prepare): asked for at first
use they were compiled on the render thread in the first frames of play,
10 to 26 ms each with no cache. Each made once; one that cannot be made is
left as it was, its work done as it is without it */
void xgpu_vulkan_rt_prepare(void)
{
	if (!rt.ready)
		return;
	(void)rt_instances_pipeline_make();
	xgpu_vulkan_preparation_serve();
	(void)rt_emitters_pipeline_make();
	xgpu_vulkan_preparation_serve();
	(void)rt_skin_pipeline_make();
	xgpu_vulkan_preparation_serve();
	(void)rt_bone_interp_pipeline_make();
	xgpu_vulkan_preparation_serve();
	if (rt.micromaps)
	{
		(void)rt_omm_pipeline_make();
		xgpu_vulkan_preparation_serve();
	}
}

/* what is left to make before the scene stops changing by itself: meshes
to build, micromaps whose maps are found, large meshes not yet compacted
(rt_settle's measure of its progress) */
static uint64_t rt_settle_left(void)
{
	uint64_t left = (uint64_t)rt.pending + rt.compacted_count;
	uint32_t id;

	for (id = 1; id < XGPU_STREAM_WORLD_AO_MESHES; id++)
	{
		const struct rt_mesh *mesh = rt.meshes[id];

		if (!mesh)
			continue;
		if (rt.micromaps && !rt.omm_failed && rt_omm_ready(mesh))
			left++;
		if (mesh->built && mesh->structure && mesh->own.buffer && !mesh->compaction_asked && rt.compacted_sizes)
			left++;
	}
	return left;
}

/* the scene made whole while the loading screen is still up (the game's
first picture of a map, its meshes and maps given: xgpu_vulkan_rt_loading):
every material's alpha map found (the other slots as in play), every micromap whose maps are found made, every
mesh built and compacted, each round submitted and waited for, until a
round leaves nothing or changes nothing. In play the same work came over
the first frames (16 slots found a frame, a mesh's micromap once its maps
were, then its structure built again and compacted), hundreds of ms of
GPU time in the frames after the load */
static void rt_settle(void)
{
	uint64_t left = rt_settle_left(), now;
	double started = host_load_trace_clock(CLOCK_MONOTONIC);
	uint32_t rounds = 0;

	if (!rt.ready)
		return;
	rt_settling = 1;
	for (;;)
	{
		VkCommandBuffer commands;

		rt.textures_serial = 0;
		rt_textures_find();
		left = rt_settle_left();
		if (!left)
			break;
		commands = xgpu_vulkan_early_commands();
		if (rt.compacted_count && xgpu_vulkan_completed() >= rt.compacted_serial)
			rt_meshes_compact(commands);
		rt_omm_make(commands);
		rt_meshes_build(commands);
		rt_compaction_ask(commands);
		xgpu_vulkan_wait(xgpu_vulkan_fence());
		rt_garbage_collect();
		rounds++;
		now = rt_settle_left();
		if (now >= left && !rt.compacted_count)
			break;
	}
	rt_settling = 0;
	if (rounds)
		host_logf(HOST_LOG_INFO, "vulkan: the ray-traced scene settled under the loading screen in %u rounds, %.0f ms "
			"(%llu left)", rounds, (host_load_trace_clock(CLOCK_MONOTONIC) - started) * 1000.0,
			(unsigned long long)rt_settle_left());
}

void xgpu_vulkan_rt_loading(int active, int ready)
{
	static int settled;

	if (!active)
		settled = 0;
	else if (ready && !settled)
	{
		settled = 1;
		rt_settle();
	}
}

/* ---------- Layer 1 & Layer 3: Host BSP terrain subdivision/displacement & 3D micro-clutter */

static uint32_t rt_terrain_alloc_words_cb(uint32_t count, void *ctx)
{
	(void)ctx;
	return rt_hit_room(count);
}

static void rt_terrain_write_words_cb(uint32_t at, const void *words, uint32_t count, void *ctx)
{
	(void)ctx;
	rt_hit_write(at, words, count);
}

static void rt_terrain_release_clutter_meshes(void)
{
	uint32_t p;

	for (p = 0u; p < XGPU_TERRAIN_CLUTTER_PROTO_COUNT; p++)
	{
		uint32_t mid = XGPU_TERRAIN_CLUTTER_MESH_BASE + p;
		if (mid < XGPU_STREAM_WORLD_AO_MESHES && rt.meshes[mid])
			xgpu_vulkan_rt_mesh_release(mid);
	}
	rt.clutter_inst_count = 0u;
	rt.clutter_built_count = 0u;
	rt.clutter_trail_active_word = 0u;
	rt.clutter_inst_gen++;
	rt.clutter_protos_uploaded = 0;
}

static int rt_terrain_guest_readable(uint32_t address, uint32_t size)
{
	uint64_t page = host_page_size();
	uint64_t first = address & ~(page - 1u);
	uint64_t last = ((uint64_t)address + size + page - 1u) & ~(page - 1u);

	if (!address || !size || last > 0xffffffffu)
		return 0;
#ifdef HALO_GUEST_BASE
	{
		uint32_t start, end;
		return host_memory_readable_extent(address, size, (uint32_t)first, (uint32_t)last, &start, &end) != 0;
	}
#else
	if ((uint64_t)address >= HALO_GUEST_WINDOW_BASE &&
		(uint64_t)address + size <= (uint64_t)HALO_GUEST_WINDOW_BASE + HALO_GUEST_WINDOW_SIZE)
		return 1;
	return host_low_owns(host_address((uint32_t)first), (size_t)(last - first)) != 0;
#endif
}

/* Lazily decode ground materials' stage0 base textures into CPU RGBA once per map so clutter placement
 * reads Halo's exact dirt-vs-grass alpha mask (e.g. bloodgulch_ground) and local ground RGB tint. */
static void rt_terrain_decode_base_textures(void)
{
	uint16_t mats[16];
	uint32_t count, i;

	if (!rt.hit_words)
		return;
	count = xgpu_vulkan_terrain_missing_base_mats(mats, 16u);
	for (i = 0u; i < count; i++)
	{
		uint16_t mat = mats[i];
		uint32_t slot, ev_bits;
		const struct xgpu_stream_texture_stage *stage;
		int has_blend_a;

		if (mat >= XGPU_WORLD_RT_MATERIALS)
			continue;
		slot = rt.eval_slots[mat][XGPU_WORLD_RT_EVAL_MAP_BASE];
		if (!slot || slot >= RT_TEXTURE_SLOTS)
			continue;
		stage = &rt.textures[slot];
		if (stage->source == XGPU_STREAM_SOURCE_NONE)
			continue;
		ev_bits = rt.hit_words[RT_HIT_EVAL + (uint32_t)mat * 32u + 1u];
		has_blend_a = (ev_bits & 48u) != 0u ? 1 : 0;

		if (stage->source == XGPU_STREAM_SOURCE_TEXTURE)
		{
			const uint32_t *header;
			uint32_t data, format_word = stage->resource_format, size_word = stage->resource_size;
			uint32_t address;
			struct xgpu_texture_description desc;
			unsigned long level = 0ul, w, h, level_off, level_sz, px_count, p;
			int palettized;
			const D3DCOLOR *palette = NULL;
			DWORD *bgra;
			uint8_t *rgba;

			if (!stage->resource || !rt_terrain_guest_readable(stage->resource, 5u * sizeof(uint32_t)))
				continue;
			header = (const uint32_t *)host_pointer(stage->resource);
			if (!header)
				continue;
			data = header[1];
			xgpu_texture_describe(format_word, size_word, &desc);
			if (desc.cube_map || desc.depth > 1ul || !xgpu_texture_size_supported(&desc))
				continue;
			while (level + 1ul < desc.levels &&
				(xgpu_texture_level_dimension(desc.width, level) > 512ul ||
				 xgpu_texture_level_dimension(desc.height, level) > 512ul))
				level++;
			w = xgpu_texture_level_dimension(desc.width, level);
			h = xgpu_texture_level_dimension(desc.height, level);
			if (!w || !h || w > 512ul || h > 512ul)
				continue;
			level_off = xgpu_texture_level_offset(&desc, level);
			level_sz = xgpu_texture_level_size(&desc, level);
			address = HALO_GUEST_WINDOW_BASE | data;
			if (!level_sz || (uint64_t)address + level_off + level_sz >
				(uint64_t)HALO_GUEST_WINDOW_BASE + HALO_GUEST_WINDOW_SIZE)
				continue;

			palettized = ((format_word & D3DFORMAT_FORMAT_MASK) >> D3DFORMAT_FORMAT_SHIFT) == 0x0bu;
			if (palettized && stage->palette && rt_terrain_guest_readable(stage->palette, 256u * sizeof(D3DCOLOR)))
				palette = (const D3DCOLOR *)host_pointer(stage->palette);

			px_count = w * h;
			bgra = (DWORD *)malloc(px_count * sizeof(DWORD));
			rgba = (uint8_t *)malloc(px_count * 4u);
			if (bgra && rgba)
			{
				const unsigned char *src = (const unsigned char *)host_pointer(address + (uint32_t)level_off);
				int decoded = 0;

				if (src)
				{
					if (desc.compressed)
					{
						xgpu_texture_decode_dxt(&desc, level, src, bgra);
						decoded = 1;
					}
					else if (xgpu_texture_decode_level(&desc, level, src, palette, bgra))
					{
						decoded = 1;
					}
				}
				if (decoded)
				{
					uint8_t a_min = 255u, a_max = 0u;
					unsigned long grass_px = 0ul;

					for (p = 0ul; p < px_count; p++)
					{
						DWORD v = bgra[p];
						uint8_t a = (uint8_t)((v >> 24) & 0xFFu);
						rgba[p * 4u + 0u] = (uint8_t)((v >> 16) & 0xFFu);
						rgba[p * 4u + 1u] = (uint8_t)((v >> 8) & 0xFFu);
						rgba[p * 4u + 2u] = (uint8_t)(v & 0xFFu);
						rgba[p * 4u + 3u] = a;
						if (a < a_min) a_min = a;
						if (a > a_max) a_max = a;
						if (a < 180u) grass_px++;
					}
					host_logf(HOST_LOG_INFO,
						"vulkan: terrain base tex decoded mat=%u slot=%u %lux%lu blend=%d a=[%u..%u] grass_px=%.1f%%",
						mat, slot, w, h, has_blend_a, a_min, a_max,
						px_count ? (100.0 * (double)grass_px / (double)px_count) : 0.0);
					xgpu_vulkan_terrain_set_base_tex(mat, rgba, (uint32_t)w, (uint32_t)h, has_blend_a);
				}
			}
			free(bgra);
			free(rgba);
		}
		else if (stage->source == XGPU_STREAM_SOURCE_IMAGE &&
			stage->resource_format != XGPU_STREAM_IMAGE_TEXELS &&
			stage->width > 0u && stage->height > 0u && stage->width <= 1024u && stage->height <= 1024u)
		{
			uint64_t bytes = (uint64_t)stage->width * (uint64_t)stage->height * 4u;
			if (stage->data && bytes <= 0xffffffffu && rt_terrain_guest_readable(stage->data, (uint32_t)bytes))
			{
				const uint8_t *src = (const uint8_t *)host_pointer(stage->data);
				if (src)
				{
					host_logf(HOST_LOG_INFO,
						"vulkan: terrain base img decoded mat=%u slot=%u %ux%u blend=%d",
						mat, slot, stage->width, stage->height, has_blend_a);
					xgpu_vulkan_terrain_set_base_tex(mat, src, stage->width, stage->height, has_blend_a);
				}
			}
		}
	}
}

static void rt_terrain_upload_clutter_materials(uint32_t biome)
{
	uint32_t hit_mats[XGPU_TERRAIN_CLUTTER_MAT_COUNT][16];
	uint32_t hit_evals[XGPU_TERRAIN_CLUTTER_MAT_COUNT][32];
	uint32_t pt_mats[XGPU_TERRAIN_CLUTTER_MAT_COUNT][16];
	struct xgpu_vulkan_buffer *mat_buf;
	uint32_t k;

	if (!rt.hit_words)
		return;
	xgpu_vulkan_terrain_clutter_material_defs(biome, hit_mats, hit_evals, pt_mats);
	for (k = 0u; k < XGPU_TERRAIN_CLUTTER_MAT_COUNT; k++)
	{
		uint32_t mid = XGPU_TERRAIN_CLUTTER_MAT_BASE + k;
		struct xgpu_world_rt_material_eval ev_def;
		struct xgpu_pbr_material pbr;
		float rough = 0.5f, refl = 0.04f;
		float r, g, b;
		uint32_t surf, flags;

		if (mid >= XGPU_WORLD_RT_MATERIALS)
			continue;
		rt.hit_materials[mid] = 1u;
		rt_hit_write(RT_HIT_MATERIAL + mid * 16u, hit_mats[k], 16u);
		memcpy(&rt.materials_kept[mid], hit_mats[k], sizeof(rt.materials_kept[mid]));
		rt_hit_write(RT_HIT_EVAL + mid * 32u, hit_evals[k], 32u);

		memcpy(&ev_def, hit_evals[k], sizeof(ev_def));
		memcpy(&rough, &pt_mats[k][1], sizeof(rough));
		memcpy(&refl, &pt_mats[k][5], sizeof(refl));
		r = powf((float)((ev_def.material_color >> 16u) & 0xFFu) * (1.0f / 255.0f), 2.2f);
		g = powf((float)((ev_def.material_color >> 8u) & 0xFFu) * (1.0f / 255.0f), 2.2f);
		b = powf((float)(ev_def.material_color & 0xFFu) * (1.0f / 255.0f), 2.2f);

		memset(&pbr, 0, sizeof(pbr));
		surf = (mid == XGPU_TERRAIN_CLUTTER_MAT_GRASS) ? PBR_SURF_FOLIAGE_THIN : PBR_SURF_OPAQUE;
		flags = PBR_MAT_VALID | PBR_MAT_INSTANCE_TINT | PBR_MAT_HAS_SPECULAR |
			PBR_MAT_HAS_CURATED_ROUGH | PBR_MAT_HAS_CURATED_REFL | PBR_MAT_CAN_SHARC_CACHE;
		if (mid == XGPU_TERRAIN_CLUTTER_MAT_GRASS)
			flags |= PBR_MAT_FOLIAGE | PBR_MAT_TWO_SIDED;
		pbr.header =
			((PBR_DOMAIN_CLUTTER & PBR_HDR_DOMAIN_MASK) << PBR_HDR_DOMAIN_SHIFT) |
			((surf & PBR_HDR_SURF_MASK) << PBR_HDR_SURF_SHIFT);
		pbr.flags = flags;
		pbr.f0_perp_rg = rt_half(refl) | (rt_half(refl) << 16u);
		pbr.f0_perp_b_rough = rt_half(refl) | (rt_half(rough) << 16u);
		pbr.f0_para_rg = rt_half(refl) | (rt_half(refl) << 16u);
		pbr.f0_para_b_cube_r = rt_half(refl) | (rt_half(0.0f) << 16u);
		pbr.curated_rr = rt_half(rough) | (rt_half(refl) << 16u);
		pbr.base_tint_rg = rt_half(r) | (rt_half(g) << 16u);
		pbr.base_tint_b_ior = rt_half(b) | (rt_half(1.5f) << 16u);
		pbr.uv_scale_0[0] = pbr.uv_scale_0[1] = 1.0f;
		pbr.uv_scale_1[0] = pbr.uv_scale_1[1] = 1.0f;
		pbr.uv_scale_2[0] = pbr.uv_scale_2[1] = 1.0f;
		pbr.uv_scale_3[0] = pbr.uv_scale_3[1] = 1.0f;
		pbr.uv_scale_4 = 1.0f;
		pbr.emit_rad_b_scale = rt_half(0.0f) | (rt_half(1.0f) << 16u);
		pbr.relief_ao_cutoff = rt_half(0.0f) | (rt_half(127.0f / 255.0f) << 16u);
		pbr.coat_bump_scale = rt_half(0.0f) | (rt_half(1.0f) << 16u);
		xgpu_vulkan_lt2_materials_set_synthetic(mid, &pbr);
	}
	mat_buf = xgpu_vulkan_lt2_materials_buffer();
	if (mat_buf)
	{
		xgpu_vulkan_buffer_write(mat_buf, (VkDeviceSize)XGPU_TERRAIN_CLUTTER_MAT_BASE * 16u * 4u,
			pt_mats, sizeof(pt_mats), 0);
	}
	rt.clutter_mat_biome = biome;
	rt.clutter_mat_uploaded = 1;
}

/* Build & upload all 12 static micro-clutter prototypes ONCE per BSP into HitTable for Mode 0
 * hardware-instanced G-buffer rasterization (NOT added to RT BLAS/TLAS -> zero BLAS build/VRAM
 * overhead and zero grass BLAS traversal cost on secondary/shadow rays!). */
static int rt_terrain_upload_prototypes(uint32_t biome)
{
	struct xgpu_terrain_clutter_chunk_mesh protos[XGPU_TERRAIN_CLUTTER_PROTO_COUNT];
	uint32_t p, total_tris = 0u, total_verts = 0u, total_words = 0u;

	if (!rt.ready || !rt.hit_words)
		return 0;
	if (!xgpu_terrain_build_prototypes(biome, protos))
		return 0;

	rt_terrain_release_clutter_meshes();

	for (p = 0u; p < XGPU_TERRAIN_CLUTTER_PROTO_COUNT; p++)
	{
		const struct xgpu_terrain_clutter_chunk_mesh *chunk = &protos[p];
		uint32_t mesh_id = XGPU_TERRAIN_CLUTTER_MESH_BASE + p;
		uint32_t tri_count, vert_count, mat_words, words_need;
		uint32_t corners_at, attrs_at, mats_at, pos_at;
		struct xgpu_terrain_clutter_proto_draw pdraw;

		if (!chunk->tri_count || !chunk->vertex_count || mesh_id >= XGPU_STREAM_WORLD_AO_MESHES)
			continue;
		tri_count = chunk->tri_count;
		vert_count = chunk->vertex_count;
		mat_words = (tri_count + 1u) / 2u;
		words_need = tri_count * 3u + vert_count * 6u + mat_words + vert_count * 3u;
		corners_at = rt_hit_room(words_need);
		if (!corners_at)
			break;

		attrs_at = corners_at + tri_count * 3u;
		mats_at = attrs_at + vert_count * 6u;
		pos_at = mats_at + mat_words;

		rt_hit_write(corners_at, chunk->indices, tri_count * 3u);
		rt_hit_write(attrs_at, chunk->attrs, vert_count * 6u);
		rt_hit_write(mats_at, chunk->tri_materials, tri_count / 2u);
		if (tri_count & 1u)
		{
			uint32_t last = chunk->tri_materials[tri_count - 1u];
			rt_hit_write(mats_at + tri_count / 2u, &last, 1u);
		}
		rt_hit_write(pos_at, chunk->positions, vert_count * 3u);

		memset(&pdraw, 0, sizeof(pdraw));
		pdraw.mesh_id = mesh_id;
		pdraw.corners_word = corners_at;
		pdraw.positions_word = pos_at;
		pdraw.attributes_word = attrs_at;
		pdraw.materials_word = mats_at;
		pdraw.tri_count = tri_count;
		pdraw.local_radius = chunk->radius;
		xgpu_vulkan_terrain_publish_proto(p, &pdraw, biome);

		total_tris += tri_count;
		total_verts += vert_count;
		total_words += words_need;
	}

	xgpu_terrain_prototypes_free(protos);
	rt.clutter_proto_biome = biome;
	rt.clutter_protos_uploaded = 1;
	host_logf(HOST_LOG_INFO,
		"vulkan: terrain clutter prototypes built once (raster-only, biome=%u): %u protos, %u tris, %u verts, %.2f MB HitTable",
		biome, XGPU_TERRAIN_CLUTTER_PROTO_COUNT, total_tris, total_verts,
		(double)total_words * 4.0 / (1024.0 * 1024.0));
	return 1;
}

/* Live per-frame camera eye & up to 4 dynamic grass-bending spheres populated from Phase 1A's
 * ground-truth physics feed (xgpu_vulkan_sim_world_get: exact FOOT, WHEEL, HOVER_JET, CHASSIS,
 * BLAST positions), with a safe dynamic-BLAS fallback when sim_count == 0 (legacy replays). */
void xgpu_vulkan_rt_clutter_frame_info(float out_eye[3], float out_bend_spheres[4][4])
{
	struct xgpu_world_rt_sim_agent sim_agents[XGPU_WORLD_RT_SIM_AGENTS];
	uint32_t sim_count;

	if (out_eye)
		memset(out_eye, 0, sizeof(float) * 3u);
	if (out_bend_spheres)
		memset(out_bend_spheres, 0, sizeof(float) * 16u);
	if (!rt.ready || !rt.eye_valid)
		return;
	if (out_eye)
	{
		out_eye[0] = rt.eye[0];
		out_eye[1] = rt.eye[1];
		out_eye[2] = rt.eye[2];
	}
	if (!out_bend_spheres)
		return;

	sim_count = xgpu_vulkan_sim_world_get(sim_agents, XGPU_WORLD_RT_SIM_AGENTS);
	if (sim_count > 0u)
	{
		struct
		{
			float score;
			float sphere[4];
		} chosen[4];
		uint32_t chosen_count = 0u, i, k;

		for (i = 0u; i < sim_count; i++)
		{
			const struct xgpu_world_rt_sim_agent *a = &sim_agents[i];
			float cx, cy, cz, bend_r, dx, dy, dist2, score;
			int grounded = (a->flags & XGPU_WORLD_RT_SIM_AGENT_FLAG_GROUNDED) != 0u;

			if (a->kind == XGPU_WORLD_RT_SIM_AGENT_PROJECTILE)
				continue;
			if (a->kind == XGPU_WORLD_RT_SIM_AGENT_FOOT ||
				a->kind == XGPU_WORLD_RT_SIM_AGENT_WHEEL ||
				a->kind == XGPU_WORLD_RT_SIM_AGENT_CHASSIS)
			{
				if (!grounded && a->height > 0.60f)
					continue;
			}
			else if (a->kind == XGPU_WORLD_RT_SIM_AGENT_HOVER_JET)
			{
				if (a->height > 2.40f)
					continue;
			}
			else if (a->kind != XGPU_WORLD_RT_SIM_AGENT_BLAST)
			{
				continue;
			}

			cx = a->pos[0];
			cy = a->pos[1];
			cz = a->pos[2];
			if (a->kind == XGPU_WORLD_RT_SIM_AGENT_HOVER_JET && a->height > 0.0f)
				cz -= (a->height < 2.2f ? a->height : 2.2f);
			if (!isfinite(cx) || !isfinite(cy) || !isfinite(cz))
				continue;

			dx = cx - rt.eye[0];
			dy = cy - rt.eye[1];
			dist2 = dx * dx + dy * dy;
			if (dist2 > 18.0f * 18.0f || fabsf(cz - rt.eye[2]) > 5.0f)
				continue;

			bend_r = a->radius > 0.14f ? a->radius : 0.28f;
			if (a->kind == XGPU_WORLD_RT_SIM_AGENT_FOOT)
			{
				bend_r *= 1.35f;
				if (bend_r < 0.28f) bend_r = 0.28f;
				if (bend_r > 0.55f) bend_r = 0.55f;
			}
			else if (a->kind == XGPU_WORLD_RT_SIM_AGENT_WHEEL)
			{
				bend_r *= 1.30f;
				if (bend_r < 0.28f) bend_r = 0.28f;
				if (bend_r > 0.58f) bend_r = 0.58f;
			}
			else if (a->kind == XGPU_WORLD_RT_SIM_AGENT_HOVER_JET)
			{
				bend_r *= 1.35f;
				if (bend_r < 0.80f) bend_r = 0.80f;
				if (bend_r > 1.80f) bend_r = 1.80f;
			}
			else if (a->kind == XGPU_WORLD_RT_SIM_AGENT_CHASSIS)
			{
				bend_r *= 1.05f;
				if (bend_r < 0.50f) bend_r = 0.50f;
				if (bend_r > 1.50f) bend_r = 1.50f;
			}
			else /* BLAST */
			{
				bend_r *= 1.15f;
				if (bend_r < 1.00f) bend_r = 1.00f;
				if (bend_r > 3.20f) bend_r = 3.20f;
			}

			/* Rank closer ground-contact agents first; slight bias toward direct wheels/hover jets/local player */
			score = dist2;
			if (a->kind == XGPU_WORLD_RT_SIM_AGENT_CHASSIS)
				score += 0.60f;
			else if ((a->flags & XGPU_WORLD_RT_SIM_AGENT_FLAG_LOCAL_PLAYER) != 0u)
				score *= 0.65f;

			/* Deduplicate tightly overlapping spheres (e.g. chassis over wheel/foot): keep larger radius */
			for (k = 0u; k < chosen_count; k++)
			{
				float ex = cx - chosen[k].sphere[0];
				float ey = cy - chosen[k].sphere[1];
				float ez = cz - chosen[k].sphere[2];
				if (ex * ex + ey * ey + ez * ez < 0.22f * 0.22f)
				{
					if (bend_r > chosen[k].sphere[3])
					{
						chosen[k].sphere[0] = cx;
						chosen[k].sphere[1] = cy;
						chosen[k].sphere[2] = cz;
						chosen[k].sphere[3] = bend_r;
						if (score < chosen[k].score)
							chosen[k].score = score;
					}
					break;
				}
			}
			if (k < chosen_count)
				continue;

			if (chosen_count < 4u)
			{
				k = chosen_count++;
			}
			else
			{
				uint32_t worst = 0u;
				for (k = 1u; k < 4u; k++)
				{
					if (chosen[k].score > chosen[worst].score)
						worst = k;
				}
				if (score >= chosen[worst].score)
					continue;
				k = worst;
			}
			chosen[k].score = score;
			chosen[k].sphere[0] = cx;
			chosen[k].sphere[1] = cy;
			chosen[k].sphere[2] = cz;
			chosen[k].sphere[3] = bend_r;
		}
		for (k = 0u; k < chosen_count; k++)
			memcpy(out_bend_spheres[k], chosen[k].sphere, sizeof(float) * 4u);
		return;
	}

	/* Safe fallback when sim_world has 0 agents (legacy recordings without XGPU_WORLD_AO_MESH_SIM_AGENTS) */
	{
		struct
		{
			uint32_t key;
			float dist2;
			float sphere[4];
		} best[3];
		uint32_t best_count = 0u, index, k;

		/* Sphere 0: Player boots (Chief eye is ~0.62 wu above ground) */
		out_bend_spheres[0][0] = rt.eye[0];
		out_bend_spheres[0][1] = rt.eye[1];
		out_bend_spheres[0][2] = rt.eye[2] - 0.55f;
		out_bend_spheres[0][3] = 0.42f;

		/* Spheres 1..3: Up to 3 nearest dynamic vehicles/bipeds within 16 wu (~49m) */
		for (index = 0u; index < rt.given_count && index < XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM; index++)
		{
			const struct xgpu_world_ao_instance *given = &rt.given[index];
			const struct rt_mesh *mesh;
			int is_dynamic = 0;
			float col2_max = 0.0f, rad, bend_r, cx, cy, cz, dx, dy, dist2;
			uint32_t key;
			int c;

			if (given->kind != XGPU_WORLD_AO_INSTANCE_OBJECT && given->kind != XGPU_WORLD_AO_INSTANCE_PLAYER)
				continue;
			if (given->pad & XGPU_WORLD_AO_INSTANCE_GLASS)
				continue;
			if (given->mesh >= XGPU_STREAM_WORLD_AO_MESHES)
				continue;
			mesh = rt.meshes[given->mesh];
			if (!mesh || !(mesh->radius > 0.05f))
				continue;

			if (mesh->skinned || given->kind == XGPU_WORLD_AO_INSTANCE_PLAYER || rt.built_flags[index] != 0u)
				is_dynamic = 1;
			else if (rt.facts_known && rt.facts && index < rt.facts_capacity &&
				!(rt.facts[index][1] & XGPU_WORLD_RT_FACT_STILL))
				is_dynamic = 1;
			if (!is_dynamic)
				continue;

			for (c = 0; c < 3; c++)
			{
				float col2 = given->transform[0][c] * given->transform[0][c] +
					given->transform[1][c] * given->transform[1][c] +
					given->transform[2][c] * given->transform[2][c];
				if (col2 > col2_max)
					col2_max = col2;
			}
			rad = mesh->radius * sqrtf(col2_max > 1.0e-6f ? col2_max : 1.0f);
			if (rad < 0.18f || rad > 2.20f)
				continue;

			cx = given->transform[0][0] * mesh->centre[0] + given->transform[0][1] * mesh->centre[1] +
				given->transform[0][2] * mesh->centre[2] + given->transform[0][3];
			cy = given->transform[1][0] * mesh->centre[0] + given->transform[1][1] * mesh->centre[1] +
				given->transform[1][2] * mesh->centre[2] + given->transform[1][3];
			cz = given->transform[2][0] * mesh->centre[0] + given->transform[2][1] * mesh->centre[1] +
				given->transform[2][2] * mesh->centre[2] + given->transform[2][3];
			if (!isfinite(cx) || !isfinite(cy) || !isfinite(cz))
				continue;

			dx = cx - rt.eye[0];
			dy = cy - rt.eye[1];
			dist2 = dx * dx + dy * dy;
			if (dist2 > 16.0f * 16.0f || fabsf(cz - rt.eye[2]) > 4.5f)
				continue;
			/* Skip local player's own small shadow body (already covered by Sphere 0),
			 * while keeping larger vehicles (e.g. Warthog the player is driving!). */
			if (dist2 < 0.35f * 0.35f && rad < 0.55f)
				continue;

			bend_r = rad * 0.95f;
			if (bend_r < 0.32f) bend_r = 0.32f;
			if (bend_r > 1.35f) bend_r = 1.35f;
			cz -= rad * 0.35f;

			key = (rt.facts_known && rt.facts && index < rt.facts_capacity && rt.facts[index][0] != 0xFFFFFFFFu) ?
				rt.facts[index][0] : (0x80000000u | (given->owner & 0xFFFFu));

			/* Deduplicate multi-part objects (e.g. Warthog wheels/turret/chassis): keep largest part */
			for (k = 0u; k < best_count; k++)
			{
				if (best[k].key == key)
				{
					if (bend_r > best[k].sphere[3])
					{
						best[k].dist2 = dist2;
						best[k].sphere[0] = cx;
						best[k].sphere[1] = cy;
						best[k].sphere[2] = cz;
						best[k].sphere[3] = bend_r;
					}
					break;
				}
			}
			if (k < best_count)
				continue;

			if (best_count < 3u)
			{
				k = best_count++;
			}
			else
			{
				uint32_t worst = 0u;
				for (k = 1u; k < 3u; k++)
				{
					if (best[k].dist2 > best[worst].dist2)
						worst = k;
				}
				if (dist2 >= best[worst].dist2)
					continue;
				k = worst;
			}
			best[k].key = key;
			best[k].dist2 = dist2;
			best[k].sphere[0] = cx;
			best[k].sphere[1] = cy;
			best[k].sphere[2] = cz;
			best[k].sphere[3] = bend_r;
		}

		for (k = 0u; k < best_count; k++)
			memcpy(out_bend_spheres[1u + k], best[k].sphere, sizeof(float) * 4u);
	}
}

/* Persistent world-space grass trail stamp ring populated from Phase 1A's ground-truth physics feed
 * (xgpu_vulkan_sim_world_get: Warthog 4 tires, Ghost hover-jets, Spartan boots, grenade blasts).
 * Evaluated 1x per clutter instance on CPU with AABB early-out (< 0.03 ms CPU) and written into a
 * compact triple-buffered HitTable word array so terrain_clutter.vert does 1 single L1-cached fetch
 * instead of a 64-iteration loop per vertex, with zero VkPipelineLayout changes! */
static uint32_t rt_clutter_collect_trails(float out_pos[XGPU_TERRAIN_CLUTTER_TRAIL_MAX][4],
	float out_dir[XGPU_TERRAIN_CLUTTER_TRAIL_MAX][4])
{
	struct clutter_trail_stamp
	{
		float x, y, z, radius;
		float dx, dy, init_strength, radial;
		double birth_time, lifetime;
	};
	static struct clutter_trail_stamp stamps[XGPU_TERRAIN_CLUTTER_TRAIL_MAX];
	static uint32_t stamp_count = 0u;
	static uint32_t last_map_gen = 0u;
	static float last_eye[3] = { 0.0f, 0.0f, 0.0f };
	static int last_eye_valid = 0;
	static uint64_t last_frame = 0u;
	struct xgpu_world_rt_sim_agent sim_agents[XGPU_WORLD_RT_SIM_AGENTS];
	uint32_t sim_count, i, w, out_n = 0u;
	uint32_t map_gen = xgpu_vulkan_lt2_materials_scenery_gen();
	uint64_t frame_num = xgpu_vulkan_frame_number();
	double now = host_load_trace_clock(CLOCK_MONOTONIC);

	if (!out_pos || !out_dir)
		return 0u;
	if (!rt.ready || !rt.eye_valid)
	{
		stamp_count = 0u;
		last_eye_valid = 0;
		return 0u;
	}
	if (map_gen != last_map_gen)
	{
		stamp_count = 0u;
		last_map_gen = map_gen;
		last_eye_valid = 0;
	}
	if (last_eye_valid)
	{
		float ex = rt.eye[0] - last_eye[0];
		float ey = rt.eye[1] - last_eye[1];
		float ez = rt.eye[2] - last_eye[2];
		if (ex * ex + ey * ey + ez * ez > 28.0f * 28.0f)
			stamp_count = 0u;
	}
	last_eye[0] = rt.eye[0];
	last_eye[1] = rt.eye[1];
	last_eye[2] = rt.eye[2];
	last_eye_valid = 1;

	/* Expire old/distant stamps and ingest new ground-truth physics agents at most once per frame */
	if (frame_num != last_frame)
	{
		last_frame = frame_num;
		for (i = 0u, w = 0u; i < stamp_count; i++)
		{
			double age = now - stamps[i].birth_time;
			float dx = stamps[i].x - rt.eye[0];
			float dy = stamps[i].y - rt.eye[1];

			if (age < 0.0 || age >= stamps[i].lifetime || dx * dx + dy * dy > 24.0f * 24.0f)
				continue;
			if (w != i)
				stamps[w] = stamps[i];
			w++;
		}
		stamp_count = w;

		sim_count = xgpu_vulkan_sim_world_get(sim_agents, XGPU_WORLD_RT_SIM_AGENTS);
		for (i = 0u; i < sim_count; i++)
		{
			const struct xgpu_world_rt_sim_agent *a = &sim_agents[i];
			float px, py, pz, r, strength, vx, vy, spd, dir_x, dir_y, radial, min_sep;
			double life;
			int grounded = (a->flags & XGPU_WORLD_RT_SIM_AGENT_FLAG_GROUNDED) != 0u;
			uint32_t j;
			int merged = 0;

			if (a->kind == XGPU_WORLD_RT_SIM_AGENT_PROJECTILE)
				continue;
			if (a->kind == XGPU_WORLD_RT_SIM_AGENT_FOOT)
			{
				if (!grounded && a->height > 0.45f)
					continue;
				r = a->radius > 0.14f ? a->radius * 1.40f : 0.34f;
				if (r < 0.28f) r = 0.28f;
				if (r > 0.55f) r = 0.55f;
				strength = 0.72f;
				life = 14.0;
				min_sep = 0.42f;
			}
			else if (a->kind == XGPU_WORLD_RT_SIM_AGENT_WHEEL)
			{
				if (!grounded && a->height > 0.45f)
					continue;
				r = a->radius > 0.14f ? a->radius * 1.35f : 0.38f;
				if (r < 0.30f) r = 0.30f;
				if (r > 0.62f) r = 0.62f;
				strength = 0.92f;
				life = 22.0;
				min_sep = 0.46f;
			}
			else if (a->kind == XGPU_WORLD_RT_SIM_AGENT_HOVER_JET)
			{
				if (a->height > 2.20f)
					continue;
				r = a->radius > 0.30f ? a->radius * 1.35f : 0.95f;
				if (r < 0.75f) r = 0.75f;
				if (r > 1.75f) r = 1.75f;
				strength = 0.95f * (1.0f - (a->height > 0.0f ? a->height / 2.60f : 0.0f));
				life = 18.0;
				min_sep = 0.78f;
			}
			else if (a->kind == XGPU_WORLD_RT_SIM_AGENT_BLAST)
			{
				r = a->radius > 0.60f ? a->radius * 1.15f : 1.60f;
				if (r < 1.00f) r = 1.00f;
				if (r > 3.20f) r = 3.20f;
				strength = 1.00f;
				life = 24.0;
				min_sep = 1.25f;
			}
			else
			{
				continue;
			}

			px = a->pos[0];
			py = a->pos[1];
			pz = a->pos[2];
			if (a->kind == XGPU_WORLD_RT_SIM_AGENT_HOVER_JET && a->height > 0.0f)
				pz -= (a->height < 2.2f ? a->height : 2.2f);
			if (!isfinite(px) || !isfinite(py) || !isfinite(pz))
				continue;
			if ((px - rt.eye[0]) * (px - rt.eye[0]) + (py - rt.eye[1]) * (py - rt.eye[1]) > 22.0f * 22.0f)
				continue;

			vx = isfinite(a->vel[0]) ? a->vel[0] : 0.0f;
			vy = isfinite(a->vel[1]) ? a->vel[1] : 0.0f;
			spd = sqrtf(vx * vx + vy * vy);
			if (a->kind == XGPU_WORLD_RT_SIM_AGENT_BLAST || spd < 0.25f)
			{
				dir_x = 0.0f;
				dir_y = 0.0f;
				radial = 1.0f;
			}
			else
			{
				dir_x = vx / spd;
				dir_y = vy / spd;
				radial = 0.0f;
			}

			/* Refresh an overlapping recent stamp instead of flooding the 64-entry ring while idling */
			for (j = 0u; j < stamp_count; j++)
			{
				float dx = px - stamps[j].x;
				float dy = py - stamps[j].y;
				float dz = pz - stamps[j].z;

				if (dx * dx + dy * dy < min_sep * min_sep && fabsf(dz) < 1.2f)
				{
					stamps[j].birth_time = now;
					if (r > stamps[j].radius)
						stamps[j].radius = r;
					if (strength > stamps[j].init_strength)
						stamps[j].init_strength = strength;
					if (radial < 0.5f)
					{
						stamps[j].dx = dir_x;
						stamps[j].dy = dir_y;
						stamps[j].radial = 0.0f;
					}
					merged = 1;
					break;
				}
			}
			if (merged)
				continue;

			if (stamp_count < XGPU_TERRAIN_CLUTTER_TRAIL_MAX)
			{
				j = stamp_count++;
			}
			else
			{
				/* Evict oldest stamp */
				uint32_t oldest = 0u;
				for (j = 1u; j < stamp_count; j++)
				{
					if (stamps[j].birth_time < stamps[oldest].birth_time)
						oldest = j;
				}
				j = oldest;
			}
			stamps[j].x = px;
			stamps[j].y = py;
			stamps[j].z = pz;
			stamps[j].radius = r;
			stamps[j].dx = dir_x;
			stamps[j].dy = dir_y;
			stamps[j].init_strength = strength;
			stamps[j].radial = radial;
			stamps[j].birth_time = now;
			stamps[j].lifetime = life;
		}
	}

	for (i = 0u; i < stamp_count && out_n < XGPU_TERRAIN_CLUTTER_TRAIL_MAX; i++)
	{
		double age = now - stamps[i].birth_time;
		float fade = 1.0f - (float)(age / stamps[i].lifetime);
		float s;

		if (fade <= 0.01f)
			continue;
		if (fade > 1.0f)
			fade = 1.0f;
		s = stamps[i].init_strength * fade * fade;
		if (s <= 0.01f)
			continue;
		out_pos[out_n][0] = stamps[i].x;
		out_pos[out_n][1] = stamps[i].y;
		out_pos[out_n][2] = stamps[i].z;
		out_pos[out_n][3] = stamps[i].radius;
		out_dir[out_n][0] = stamps[i].dx;
		out_dir[out_n][1] = stamps[i].dy;
		out_dir[out_n][2] = s;
		out_dir[out_n][3] = stamps[i].radial;
		out_n++;
	}
	return out_n;
}

static void rt_terrain_update_clutter_trails(uint64_t serial, int force_write)
{
	static uint64_t last_bake_frame = 0u;
	static uint64_t last_bake_inst_gen = 0u;
	float trail_pos[XGPU_TERRAIN_CLUTTER_TRAIL_MAX][4];
	float trail_dir[XGPU_TERRAIN_CLUTTER_TRAIL_MAX][4];
	uint32_t out_n, i, ti, next_tp, trail_base;
	uint64_t frame_num = xgpu_vulkan_frame_number();
	float min_x, max_x, min_y, max_y;

	if (!rt.clutter_inst_count || !rt.clutter_trail_hit_base[0])
	{
		rt.clutter_trail_active_word = 0u;
		return;
	}
	if (!force_write && frame_num == last_bake_frame && rt.clutter_inst_gen == last_bake_inst_gen)
	{
		if (rt.clutter_trail_active_word)
			rt.clutter_trail_hit_serial[rt.clutter_trail_hit_parity] = serial;
		return;
	}

	out_n = rt_clutter_collect_trails(trail_pos, trail_dir);
	last_bake_frame = frame_num;
	last_bake_inst_gen = rt.clutter_inst_gen;
	if (!out_n)
	{
		rt.clutter_trail_active_word = 0u;
		return;
	}

	min_x = trail_pos[0][0] - trail_pos[0][3];
	max_x = trail_pos[0][0] + trail_pos[0][3];
	min_y = trail_pos[0][1] - trail_pos[0][3];
	max_y = trail_pos[0][1] + trail_pos[0][3];
	for (ti = 1u; ti < out_n; ti++)
	{
		float x = trail_pos[ti][0], y = trail_pos[ti][1], r = trail_pos[ti][3];
		if (x - r < min_x) min_x = x - r;
		if (x + r > max_x) max_x = x + r;
		if (y - r < min_y) min_y = y - r;
		if (y + r > max_y) max_y = y + r;
	}

	for (i = 0u; i < rt.clutter_inst_count; i++)
	{
		const struct xgpu_terrain_clutter_instance *ci = &rt.clutter_insts[i];
		uint32_t proto_id = ci->proto_flags & 0xFFu;
		float ix, iy, iz, sim_bend_x, sim_bend_y, sim_flatten;

		if (proto_id >= 6u)
		{
			rt.clutter_trail_words[i] = 0u;
			continue;
		}
		ix = ci->xform[0][3];
		iy = ci->xform[1][3];
		if (ix < min_x || ix > max_x || iy < min_y || iy > max_y)
		{
			rt.clutter_trail_words[i] = 0u;
			continue;
		}
		iz = ci->xform[2][3];
		sim_bend_x = 0.0f;
		sim_bend_y = 0.0f;
		sim_flatten = 0.0f;
		for (ti = 0u; ti < out_n; ti++)
		{
			float dvx = ix - trail_pos[ti][0];
			float dvy = iy - trail_pos[ti][1];
			float r = trail_pos[ti][3];
			float d2 = dvx * dvx + dvy * dvy;

			if (d2 < r * r && fabsf(iz - trail_pos[ti][2]) < 1.35f)
			{
				float d = sqrtf(d2);
				float inv_r = r > 1.0e-4f ? (1.0f / r) : 1.0e4f;
				float w = 1.0f - d * inv_r;
				w = w * w * (3.0f - 2.0f * w) * trail_dir[ti][2];
				if (w > 1.0e-4f)
				{
					float out_x = (d > 1.0e-4f) ? (dvx / d) : 1.0f;
					float out_y = (d > 1.0e-4f) ? (dvy / d) : 0.0f;
					float bdir_x, bdir_y;

					if (w > sim_flatten)
						sim_flatten = w;
					if (trail_dir[ti][3] > 0.5f)
					{
						bdir_x = out_x;
						bdir_y = out_y;
					}
					else
					{
						float tx = trail_dir[ti][0] + 0.35f * out_x + 1.0e-5f;
						float ty = trail_dir[ti][1] + 0.35f * out_y;
						float tlen = sqrtf(tx * tx + ty * ty);
						if (tlen > 1.0e-6f)
						{
							bdir_x = tx / tlen;
							bdir_y = ty / tlen;
						}
						else
						{
							bdir_x = out_x;
							bdir_y = out_y;
						}
					}
					sim_bend_x += bdir_x * w;
					sim_bend_y += bdir_y * w;
				}
			}
		}
		if (sim_flatten > 1.0e-3f || (sim_bend_x * sim_bend_x + sim_bend_y * sim_bend_y) > 1.0e-6f)
		{
			float blen = sqrtf(sim_bend_x * sim_bend_x + sim_bend_y * sim_bend_y);
			int32_t qx, qy;
			uint32_t qf;

			if (sim_flatten > 1.0f)
				sim_flatten = 1.0f;
			if (blen > 1.0f)
			{
				sim_bend_x /= blen;
				sim_bend_y /= blen;
			}
			qx = (int32_t)lrintf(sim_bend_x * 127.0f);
			qy = (int32_t)lrintf(sim_bend_y * 127.0f);
			if (qx < -127) qx = -127; else if (qx > 127) qx = 127;
			if (qy < -127) qy = -127; else if (qy > 127) qy = 127;
			qf = (uint32_t)lrintf(sim_flatten * 255.0f);
			if (qf > 255u)
				qf = 255u;
			rt.clutter_trail_words[i] = ((uint32_t)(uint8_t)(int8_t)qx) |
				(((uint32_t)(uint8_t)(int8_t)qy) << 8u) | (qf << 16u);
		}
		else
		{
			rt.clutter_trail_words[i] = 0u;
		}
	}

	next_tp = (rt.clutter_trail_hit_parity + 1u) % 3u;
	if (rt.clutter_trail_hit_serial[next_tp] > xgpu_vulkan_completed())
		xgpu_vulkan_wait(rt.clutter_trail_hit_serial[next_tp]);
	trail_base = rt.clutter_trail_hit_base[next_tp];
	rt_hit_write(trail_base, rt.clutter_trail_words, rt.clutter_inst_count);
	rt.clutter_trail_hit_parity = next_tp;
	rt.clutter_trail_hit_serial[next_tp] = serial;
	rt.clutter_trail_active_word = trail_base;
}

uint32_t xgpu_vulkan_rt_clutter_trail_word(void)
{
	return rt.clutter_trail_active_word;
}

/* Refresh rasterized clutter placements ONLY when player moves > 1.60 wu (~4.9m) from anchor
 * or on initial BSP / stage0 base-texture load. Clutter is 100% G-buffer rasterized (NOT in the
 * RT TLAS) so anchor shifts incur ZERO TLAS rebuilds! */
static void rt_terrain_update_clutter(void)
{
	static const float default_fwd[3] = { 1.0f, 0.0f, 0.0f };
	static uint64_t last_gpu_trail_frame = 0u;
	static uint64_t last_gpu_trail_ssbo_gen = 0u;
	uint32_t proto_first[XGPU_TERRAIN_CLUTTER_PROTO_COUNT];
	uint32_t proto_count[XGPU_TERRAIN_CLUTTER_PROTO_COUNT];
	const float *cam_fwd;
	uint32_t biome = XGPU_SCENERY_ROCK_BEACH;
	uint32_t inst_count = 0u, next_parity, base_word;
	uint64_t serial = xgpu_vulkan_serial();
	int scattered = 0;

	if (!rt.ready || !rt.hit_words || !rt.eye_valid || !xgpu_vulkan_terrain_clutter_ready(&biome))
		return;
	if (!rt.clutter_mat_uploaded || rt.clutter_mat_biome != biome)
		rt_terrain_upload_clutter_materials(biome);
	if (!rt.clutter_protos_uploaded || rt.clutter_proto_biome != biome)
	{
		if (!rt_terrain_upload_prototypes(biome))
			return;
	}

	rt_terrain_decode_base_textures();

	/* Allocate double-buffered instance slice + triple-buffered per-instance trail words once
	 * before GPU/CPU scatter so rt.hit_buffer.buffer is stable for the dispatch. */
	if (!rt.clutter_inst_hit_base[0])
	{
		const uint32_t slice_words = XGPU_TERRAIN_CLUTTER_MAX_INSTANCES * XGPU_TERRAIN_CLUTTER_INST_WORDS;
		const uint32_t trail_words = XGPU_TERRAIN_CLUTTER_MAX_INSTANCES;
		uint32_t alloc_at = rt_hit_room(slice_words * 2u + trail_words * 3u);
		if (!alloc_at)
			return;
		rt.clutter_inst_hit_base[0] = alloc_at;
		rt.clutter_inst_hit_base[1] = alloc_at + slice_words;
		rt.clutter_inst_hit_parity = 0u;
		rt.clutter_inst_hit_serial[0] = 0u;
		rt.clutter_inst_hit_serial[1] = 0u;
		rt.clutter_trail_hit_base[0] = alloc_at + slice_words * 2u;
		rt.clutter_trail_hit_base[1] = alloc_at + slice_words * 2u + trail_words;
		rt.clutter_trail_hit_base[2] = alloc_at + slice_words * 2u + trail_words * 2u;
		rt.clutter_trail_hit_parity = 0u;
		rt.clutter_trail_hit_serial[0] = 0u;
		rt.clutter_trail_hit_serial[1] = 0u;
		rt.clutter_trail_hit_serial[2] = 0u;
		rt.clutter_trail_active_word = 0u;
	}

	/* Wave 4C: GPU-driven scatter & persistent trail pass directly into HitTable (0.00 ms CPU scatter,
	 * zero staging upload, zero CPU-GPU wait). Falls back cleanly to CPU scatter if disabled/unavailable. */
	if (xgpu_vulkan_terrain_clutter_gpu_scatter_enabled() && rt.hit_buffer.buffer)
	{
		float trail_pos[XGPU_TERRAIN_CLUTTER_TRAIL_MAX][4];
		float trail_dir[XGPU_TERRAIN_CLUTTER_TRAIL_MAX][4];
		struct xgpu_terrain_clutter_gpu_scatter_params gp;
		uint64_t frame_num = xgpu_vulkan_frame_number();
		uint32_t trail_count = rt_clutter_collect_trails(trail_pos, trail_dir);
		uint32_t next_tp = (rt.clutter_trail_hit_parity + 1u) % 3u;
		int gpu_scattered = 0, gpu_trails = 0;

		next_parity = rt.clutter_inst_hit_parity ^ 1u;
		memset(&gp, 0, sizeof(gp));
		gp.hit_buffer_vk_ptr = &rt.hit_buffer.buffer;
		gp.hit_ssbo_gen = rt.hit_ssbo_generation;
		gp.eye = rt.eye;
		gp.inst_base_word_next = rt.clutter_inst_hit_base[next_parity];
		gp.inst_base_word_active = rt.clutter_inst_count ? rt.clutter_inst_hit_base[rt.clutter_inst_hit_parity] : 0u;
		gp.trail_base_word_next = rt.clutter_trail_hit_base[next_tp];
		gp.trail_pos = trail_count ? trail_pos : NULL;
		gp.trail_dir = trail_count ? trail_dir : NULL;
		gp.trail_count = trail_count;
		gp.update_trails = (trail_count > 0u &&
			(frame_num != last_gpu_trail_frame || rt.hit_ssbo_generation != last_gpu_trail_ssbo_gen)) ? 1 : 0;

		if (xgpu_vulkan_terrain_gpu_scatter_step(&gp, &gpu_scattered, &gpu_trails, proto_first, proto_count))
		{
			if (gpu_scattered)
			{
				uint32_t g_n = proto_count[0] + proto_count[1] + proto_count[2] + proto_count[3] +
					proto_count[4] + proto_count[5];
				uint32_t s_n = proto_count[6] + proto_count[7] + proto_count[8] + proto_count[9];
				uint32_t sh_n = proto_count[10] + proto_count[11];

				base_word = rt.clutter_inst_hit_base[next_parity];
				rt.clutter_inst_hit_parity = next_parity;
				rt.clutter_inst_hit_serial[next_parity] = serial;
				rt.clutter_inst_count = XGPU_TERRAIN_CLUTTER_MAX_INSTANCES;
				rt.clutter_inst_gen++;
				xgpu_vulkan_terrain_publish_instances(base_word, proto_first, proto_count,
					XGPU_TERRAIN_CLUTTER_MAX_INSTANCES, biome);
				host_logf(HOST_LOG_INFO,
					"vulkan: terrain clutter gpu scatter biome=%u cap=%u (grass=%u stone=%u shell=%u) eye=(%.2f,%.2f,%.2f)",
					biome, XGPU_TERRAIN_CLUTTER_MAX_INSTANCES, g_n, s_n, sh_n,
					(double)rt.eye[0], (double)rt.eye[1], (double)rt.eye[2]);
			}
			else if (rt.clutter_inst_hit_base[rt.clutter_inst_hit_parity])
			{
				rt.clutter_inst_hit_serial[rt.clutter_inst_hit_parity] = serial;
			}

			if (gpu_trails)
			{
				rt.clutter_trail_hit_parity = next_tp;
				rt.clutter_trail_hit_serial[next_tp] = serial;
				rt.clutter_trail_active_word = rt.clutter_trail_hit_base[next_tp];
				last_gpu_trail_frame = frame_num;
				last_gpu_trail_ssbo_gen = rt.hit_ssbo_generation;
			}
			else if (trail_count == 0u)
			{
				rt.clutter_trail_active_word = 0u;
			}
			else if (rt.clutter_trail_active_word)
			{
				rt.clutter_trail_hit_serial[rt.clutter_trail_hit_parity] = serial;
			}
			return;
		}
	}

	cam_fwd = rt.camera_valid ? rt.cam_fwd : default_fwd;
	if (!xgpu_vulkan_terrain_update_instances(rt.eye, cam_fwd, rt.clutter_insts,
		XGPU_TERRAIN_CLUTTER_MAX_INSTANCES, &inst_count, proto_first, proto_count))
	{
		/* Steady-state 0.00 ms fast path: keep current active instance slice marked in-use */
		if (rt.clutter_inst_hit_base[rt.clutter_inst_hit_parity])
			rt.clutter_inst_hit_serial[rt.clutter_inst_hit_parity] = serial;
		rt_terrain_update_clutter_trails(serial, 0);
		return;
	}

	next_parity = rt.clutter_inst_hit_parity ^ 1u;
	if (rt.clutter_inst_hit_serial[next_parity] > xgpu_vulkan_completed())
		xgpu_vulkan_wait(rt.clutter_inst_hit_serial[next_parity]);
	base_word = rt.clutter_inst_hit_base[next_parity];
	if (inst_count > 0u)
	{
		rt_hit_write(base_word, rt.clutter_insts, inst_count * XGPU_TERRAIN_CLUTTER_INST_WORDS);
	}
	rt.clutter_inst_hit_parity = next_parity;
	rt.clutter_inst_hit_serial[next_parity] = serial;
	rt.clutter_inst_count = inst_count;
	rt.clutter_inst_gen++;
	scattered = 1;

	xgpu_vulkan_terrain_publish_instances(base_word, proto_first, proto_count, inst_count, biome);
	rt_terrain_update_clutter_trails(serial, scattered);
	{
		uint32_t g_n = proto_count[0] + proto_count[1] + proto_count[2] + proto_count[3] + proto_count[4] + proto_count[5];
		uint32_t s_n = proto_count[6] + proto_count[7] + proto_count[8] + proto_count[9];
		uint32_t sh_n = proto_count[10] + proto_count[11];
		uint32_t st_tint = s_n ? rt.clutter_insts[proto_first[6] + (proto_count[6] ? 0u : proto_count[7] ? proto_first[7] - proto_first[6] : 0u)].packed_tint : 0u;
		host_logf(HOST_LOG_INFO,
			"vulkan: terrain clutter scatter biome=%u total=%u (grass=%u stone=%u shell=%u) st_tint=0x%08x eye=(%.2f,%.2f,%.2f)",
			biome, inst_count, g_n, s_n, sh_n, st_tint,
			(double)rt.eye[0], (double)rt.eye[1], (double)rt.eye[2]);
	}
}

static void rt_terrain_apply_if_needed(void)
{
	static struct xgpu_scenery_rock_footprint rocks_tmp[XGPU_TERRAIN_MAX_ROCKS];
	uint32_t bsp_id, rock_count, mat_gen, biome = XGPU_SCENERY_ROCK_BEACH;
	struct rt_mesh *mesh;
	struct xgpu_terrain_mesh_output bsp_out;
	uint32_t corners_at, attrs_at, mats_at, pos_at, face_at, clusters_at = 0u;
	uint32_t mat_words, record[4], scene_mesh[SCENE_MESH_WORDS], i;
	float centre_err, radius_ceil;

	if (!rt.ready || !rt.hit_words || !xgpu_vulkan_terrain_enabled())
		return;
	bsp_id = rt.store_mesh ? rt.store_mesh : rt_store_structure();
	if (!bsp_id || bsp_id >= XGPU_STREAM_WORLD_AO_MESHES)
		return;
	mesh = rt.meshes[bsp_id];
	if (!mesh || !mesh->indexed || mesh->skinned || !mesh->count)
		return;

	/* Snapshot pristine BSP once (no-op on subsequent calls for the same BSP) */
	xgpu_vulkan_terrain_capture_bsp(bsp_id,
		rt.hit_words[RT_HIT_MESH + bsp_id * 4u],
		mesh->count, rt.hit_words, rt.hit_used, RT_HIT_MESH,
		rt.hit_words[SCENE_MESH_AT + bsp_id * SCENE_MESH_WORDS + SCENE_MESH_CLUSTERS]);

	mat_gen = xgpu_vulkan_lt2_materials_scenery_gen();
	/* Ensure grounded rocks have been scanned for this BSP BEFORE initial subdivision,
	 * eliminating the redundant double BSP build (rocks=0 -> rocks=13) hitch on first spawn! */
	if (rt.terrain_scenery_seen_bsp != bsp_id)
	{
		if (!rt.given_count || !rt.facts_known || !rt.facts)
			return;
		xgpu_vulkan_scenery_scene_begin(rt.hit_words, rt.hit_used, RT_HIT_MESH,
			bsp_id, mesh->count, mat_gen);
		for (i = 0u; i < rt.given_count && i < rt.facts_capacity &&
			i < XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM; i++)
		{
			const struct rt_mesh *im = rt.given[i].mesh < XGPU_STREAM_WORLD_AO_MESHES ?
				rt.meshes[rt.given[i].mesh] : NULL;
			uint32_t obj_key = rt.facts[i][0];

			if (im && im->indexed && !im->skinned &&
				obj_key != 0xFFFFFFFFu && obj_key != 0u)
			{
				xgpu_vulkan_scenery_instance(rt.hit_words, rt.hit_used, RT_HIT_MESH,
					obj_key, rt.given[i].mesh, im->count, rt.given[i].transform);
			}
		}
		xgpu_vulkan_scenery_scene_end();
		rt.terrain_scenery_seen_bsp = bsp_id;
	}

	rock_count = xgpu_vulkan_scenery_get_rocks(rocks_tmp, XGPU_TERRAIN_MAX_ROCKS);
	if (!xgpu_vulkan_terrain_needs_build(bsp_id, rock_count, mat_gen))
		return;

	memset(&bsp_out, 0, sizeof(bsp_out));
	if (!xgpu_vulkan_terrain_build(bsp_id, mat_gen, &bsp_out, NULL, &biome))
	{
		xgpu_terrain_mesh_output_free(&bsp_out);
		return;
	}

	mat_words = (bsp_out.tri_count + 1u) / 2u;
	corners_at = rt_hit_room(bsp_out.tri_count * 3u + bsp_out.vertex_count * 6u +
		mat_words + bsp_out.vertex_count * 3u + bsp_out.tri_count);
	if (!corners_at)
	{
		xgpu_terrain_mesh_output_free(&bsp_out);
		return;
	}
	attrs_at = corners_at + bsp_out.tri_count * 3u;
	mats_at = attrs_at + bsp_out.vertex_count * 6u;
	pos_at = mats_at + mat_words;
	face_at = pos_at + bsp_out.vertex_count * 3u;

	rt_hit_write(corners_at, bsp_out.indices, bsp_out.tri_count * 3u);
	rt_hit_write(attrs_at, bsp_out.attrs, bsp_out.vertex_count * 6u);
	rt_hit_write(mats_at, bsp_out.tri_materials, bsp_out.tri_count / 2u);
	if (bsp_out.tri_count & 1u)
	{
		uint32_t last = bsp_out.tri_materials[bsp_out.tri_count - 1u];
		rt_hit_write(mats_at + bsp_out.tri_count / 2u, &last, 1u);
	}
	rt_hit_write(pos_at, bsp_out.positions, bsp_out.vertex_count * 3u);
	rt_hit_write(face_at, bsp_out.face_normals, bsp_out.tri_count);

	if (bsp_out.tri_clusters)
	{
		clusters_at = rt_hit_room(mat_words);
		if (clusters_at)
		{
			rt_hit_write(clusters_at, bsp_out.tri_clusters, bsp_out.tri_count / 2u);
			if (bsp_out.tri_count & 1u)
			{
				uint32_t last = bsp_out.tri_clusters[bsp_out.tri_count - 1u];
				rt_hit_write(clusters_at + bsp_out.tri_count / 2u, &last, 1u);
			}
		}
	}

	record[0] = corners_at;
	record[1] = attrs_at;
	record[2] = mats_at;
	record[3] = bsp_out.opaque_count;
	rt_hit_write(RT_HIT_MESH + bsp_id * 4u, record, 4u);

	rt_mesh_bounds(mesh, bsp_out.positions, bsp_out.vertex_count);
	centre_err = (fabsf(mesh->centre[0]) + fabsf(mesh->centre[1]) + fabsf(mesh->centre[2])) * 0.0005f;
	radius_ceil = mesh->radius * 1.02f + 0.05f + centre_err;
	scene_mesh[SCENE_MESH_CLUSTERS] = clusters_at;
	scene_mesh[SCENE_MESH_TRI_COUNT] = bsp_out.tri_count;
	scene_mesh[SCENE_MESH_BOUNDS_XY] = rt_half(mesh->centre[0]) | (rt_half(mesh->centre[1]) << 16);
	scene_mesh[SCENE_MESH_BOUNDS_ZR] = rt_half(mesh->centre[2]) | (rt_half(radius_ceil) << 16);
	rt_hit_write(SCENE_MESH_AT + bsp_id * SCENE_MESH_WORDS, scene_mesh, SCENE_MESH_WORDS);

	/* Retire old BSP BLAS cleanly via garbage collector and trigger rebuild in this frame */
	for (i = 0u; i < rt.compacted_count; i++)
	{
		if (rt.compacted_ids[i] == bsp_id)
			rt.compacted_ids[i] = 0u;
	}
	if (mesh->structure)
	{
		rt_garbage_add_named(mesh->own.buffer ? &mesh->own : NULL, mesh->structure);
		rt_live_bytes(0, mesh->bytes);
		mesh->structure = VK_NULL_HANDLE;
		mesh->address = 0;
		memset(&mesh->own, 0, sizeof(mesh->own));
		mesh->bytes = 0;
		mesh->compaction_asked = 0;
		mesh->compacting = 0;
	}
	mesh->count = bsp_out.tri_count;
	mesh->vertex_count = bsp_out.vertex_count;
	mesh->opaque_count = bsp_out.opaque_count;
	free(mesh->emitter_materials);
	mesh->emitter_materials = NULL;
	mesh->emitter_material_count = 0;
	mesh->emitter_ranks = 0;
	if (mesh->built)
	{
		mesh->built = 0;
		rt.pending++;
	}

	/* Invalidate lt2 bake lattice header without wiping scenery's solved rock footprints */
	if (rt.store_mesh == bsp_id)
	{
		static const uint32_t none[4] = { 0u, 0u, 0u, 0u };
		if (rt.hit_words && rt.hit_buffer.mapped && rt.hit_used >= RT_HIT_DATA)
			rt_store_header_write(0u, none, 4u);
		rt.store_mesh = rt.store_texels = rt.store_most = 0u;
	}

	/* Publish canonical terrain shader groups for Mode 0 vertex-pull draw */
	xgpu_vulkan_terrain_publish_bsp(bsp_id, &bsp_out, corners_at, pos_at, attrs_at,
		rt_terrain_alloc_words_cb, rt_terrain_write_words_cb, NULL);

	/* Build & upload 12 static shared BLAS prototypes ONCE per BSP + clutter materials */
	rt_terrain_upload_clutter_materials(biome);
	xgpu_vulkan_terrain_publish_instances(0u, NULL, NULL, 0u, biome);
	if (xgpu_vulkan_terrain_clutter_enabled())
	{
		if (!rt.clutter_protos_uploaded || rt.clutter_proto_biome != biome)
			(void)rt_terrain_upload_prototypes(biome);
	}
	else
		rt_terrain_release_clutter_meshes();

	rt.meshes_serial++;
	rt.hit_table_version++;
	rt.hit_version++;
	rt.given_new = 1;
	rt.refit_scene = 0;
	rt.refit_streak = 0;
	rt_instances_lost();

	xgpu_terrain_mesh_output_free(&bsp_out);
}

int xgpu_vulkan_rt_build(void)
{
	uint64_t serial = xgpu_vulkan_serial();
	VkCommandBuffer commands;
	const struct rt_scene *from;
	uint32_t index, count = 0;
	int gpu, moved_only;

	if (!rt.ready)
		return 0;
	rt_changes_publish();
	rt_build_time_read();
	rt_textures_find();
	if (rt.compacted_count && xgpu_vulkan_completed() >= rt.compacted_serial)
		rt_meshes_compact(xgpu_vulkan_early_commands());
	/* Layer 1 & Layer 3: subdivide/displace walkable BSP & refresh instanced clutter (>1.60 wu anchor shift) */
	rt_terrain_apply_if_needed();
	rt_terrain_update_clutter();
	/* (the objects' opacity as the light-transport pass is on or off: the
	scene built again where it changed) */
	if (rt.objects_opaque != (xgpu_vulkan_lt_mode() != 0))
	{
		rt.objects_opaque = xgpu_vulkan_lt_mode() != 0;
		rt.given_new = 1;
		rt.instances_serial++;
	}
	/* (once per frame serial: detect skinned objects that stopped updating
	after many refits—e.g. settled ragdolls—and queue a one-shot full BLAS
	rebuild to restore tight SAH bounds) */
	if (rt.skinned_count && rt.skin_sleep_serial != serial)
	{
		rt.skin_sleep_serial = serial;
		for (index = 0; index < rt.skinned_count; index++)
		{
			struct rt_skinned *object = rt.skinned[index];

			if (!object->built || object->due || object->refit_count < RT_SKIN_SLEEP_REFITS)
				continue;
			if (object->needs_rebuild)
			{
				rt.skin_due = 1;
				continue;
			}
			if (++object->static_frames >= RT_SKIN_SLEEP_FRAMES)
			{
				object->needs_rebuild = 1;
				rt.skin_due = 1;
			}
		}
	}
	/* (nothing moved, no mesh to build, no pose to skin, no double-buffered
	skinning output sync needed, no micromap to make: the scene as it is) */
	{
		int skin_needed = rt.skin_due && rt.skin_built_serial != serial;
		int sync_needed = rt.outs_sync_serial != 0 && rt.outs_sync_serial < serial;

		if (!rt.given_new && !rt.pending && !skin_needed && !sync_needed && !rt_omm_due())
			return rt.current >= 0;
		/* Advance double-buffered skinning output parity at most once per frame serial
		when skinning or stationary buffer catch-up will run this frame. */
		if (rt.outs[0].buffer && rt.outs[1].buffer && rt.outs_parity_serial != serial &&
			(skin_needed || sync_needed))
		{
			rt.outs_parity ^= 1u;
			rt.outs_parity_serial = serial;
			/* Wave 67: Keep hit_ssbo_generation & hit_table_version untouched on parity flip
			 * so bindless reuses hit_parity_set[p] (0 vkUpdateDescriptorSets) and rt_scene_colours
			 * stays cached. Legacy path still tracks hit_version. */
			rt.hit_version++;
		}
	}
	/* (its memory, every RT_MEMORY_LOGGED frames' instances, with meshes) */
	if (rt.live_bytes && ++rt.memory_frames >= RT_MEMORY_LOGGED)
	{
		rt.memory_frames = 0;
		rt_memory_log("now");
		host_logf(HOST_LOG_INFO, "vulkan: the ray-traced scene's tree: %u built, %u refit", rt.scene_builds,
			rt.scene_refits);
		rt.scene_builds = rt.scene_refits = 0;
	}
	rt_garbage_collect();
	commands = xgpu_vulkan_early_commands();
	/* (each timed as its own where the frame is timed for a caller:
	xgpu_vulkan_work_timed) */
	xgpu_vulkan_work_timed(commands, "AS opacity micromaps", 0);
	rt_omm_make(commands);
	xgpu_vulkan_work_timed(commands, NULL, 1);
	xgpu_vulkan_work_timed(commands, "AS meshes", 0);
	rt_meshes_build(commands);
	rt_compaction_ask(commands);
	xgpu_vulkan_work_timed(commands, NULL, 1);
	xgpu_vulkan_work_timed(commands, "AS skinning", 0);
	rt_skin(commands);
	rt.skin_built_serial = serial;
	xgpu_vulkan_work_timed(commands, NULL, 1);
	rt.given_new = 0;
	rt.current = -1;
	rt.root_latch_frame = UINT64_MAX;
	rt.scene_generation++;
	xgpu_vulkan_world_ao_touch();
	if (!rt.given_count)
	{
		rt.refit_scene = 0;
		rt_instances_lost();
		return 0;
	}
	/* the instances written on the GPU where they can be (the kept
	transforms hold the list); then, where only transforms moved since the
	last build, nothing but the moved ones looked at */
	gpu = rt.given_count <= SCENE_INSTANCES_MOST && rt_instances_pipeline_make();
	moved_only = gpu && rt_instances_moved_only();
	if (moved_only)
	{
		count = rt.instances_last_count;
		from = rt_scene_refits_moved(count) ? &rt.scenes[rt.refit_scene - 1] : NULL;
	}
	else
	{
		uint32_t room_need = rt.given_count;

		/* (the instances, host copies, made larger as the list is) */
		if (room_need > rt.instances_room)
		{
			VkAccelerationStructureInstanceKHR *now = malloc(room_need * sizeof(*now)),
				*last = malloc(room_need * sizeof(*last));
			float (*spheres)[4] = malloc(room_need * sizeof(*spheres));
			uint32_t *records = malloc((size_t)room_need * RT_RECORD_WORDS * 4u);

			if (!now || !last || !spheres || !records)
			{
				free(now);
				free(last);
				free(spheres);
				free(records);
				rt.refit_scene = 0;
				rt_instances_lost();
				return 0;
			}
			free(rt.instances_now);
			free(rt.instances_last);
			free(rt.built_spheres);
			free(rt.records);
			rt.instances_now = now;
			rt.instances_last = last;
			rt.built_spheres = spheres;
			rt.records = records;
			rt.instances_room = room_need;
			/* (the last's gone: a new tree) */
			rt.refit_scene = 0;
		}
		/* the instances as the device takes them, and whether they refit
		the scene last built */
		for (index = 0; index < rt.given_count; index++)
		{
			rt.built_of[index] = RT_NOT_BUILT;
			if (!rt_instance_of(&rt.given[index], &rt.instances_now[count]))
				continue;
			rt.built_of[index] = count;
			count++;
		}
		/* Layer 3 micro-clutter (grass/pebbles/shells) is 100% rasterized in the PT-native
		 * G-buffer and intentionally excluded from the RT TLAS (eliminates per-anchor TLAS
		 * rebuilds, static-height headlight shadow pop-in, and grass BLAS ray traversal). */
		rt.clutter_built_count = 0u;
		from = rt_scene_refits(count) ? &rt.scenes[rt.refit_scene - 1] : NULL;
		/* (the records as of this state: the built ids are new) */
		rt.records_version++;
		rt.instances_seen = rt.instances_serial;
		rt.meshes_seen = rt.meshes_serial;
		if (gpu)
			rt_instances_records(count);
	}
	rt.refit_scene = 0;
	xgpu_vulkan_work_timed(commands, "AS scene", 0);
	if (!rt_scene_make(commands, serial, count, from, gpu, moved_only))
	{
		xgpu_vulkan_work_timed(commands, NULL, 1);
		rt_instances_lost();
		return 0;
	}
	xgpu_vulkan_work_timed(commands, NULL, 1);
	/* (the next build may send the moves since alone) */
	rt_moved_clear();
	rt.instances_kept = gpu;
	rt.transforms_whole = !gpu;
	rt.gpu_instances_valid = gpu;
	return 1;
}

VkAccelerationStructureKHR xgpu_vulkan_rt_scene(void)
{
	struct rt_scene *scene;

	if (!rt.ready)
		return VK_NULL_HANDLE;
	scene = rt.current >= 0 ? &rt.scenes[rt.current] : &rt.empty;
	if (scene == &rt.empty && !rt_empty_scene())
		return VK_NULL_HANDLE;
	scene->used = xgpu_vulkan_serial();
	return scene->structure;
}

VkDeviceAddress xgpu_vulkan_rt_structure_address(VkAccelerationStructureKHR structure)
{
	VkAccelerationStructureDeviceAddressInfoKHR address;

	if (!rt.ready || !structure)
		return 0;
	memset(&address, 0, sizeof(address));
	address.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
	address.accelerationStructure = structure;
	return rt.structure_address(rt.device, &address);
}

VkAccelerationStructureKHR xgpu_vulkan_rt_scene_candidates(void)
{
	/* (one scene: the walks leave an object out with gl_RayFlagsNoOpaqueEXT
	in it, no twin of it; its binding the scene's) */
	return xgpu_vulkan_rt_scene();
}

int xgpu_vulkan_rt_ready(void)
{
	return rt.ready;
}

int xgpu_vulkan_rt_skinned_buffers(struct xgpu_vulkan_rt_skinned_buffers *out)
{
	uint32_t p, prev_p;

	if (!out)
		return 0;
	memset(out, 0, sizeof(*out));
	if (!rt.ready || !rt.outs[0].buffer || !rt.outs[1].buffer)
		return 0;
	p = rt.outs_parity;
	prev_p = p ^ 1u;
	out->current = rt.outs[p].buffer;
	out->previous = rt.outs[prev_p].buffer;
	out->current_size = rt.outs[p].size;
	out->previous_size = rt.outs[prev_p].size;
	out->parity = p;
	return 1;
}

int xgpu_vulkan_rt_skinned_object(uint32_t key, struct xgpu_vulkan_rt_skinned_object *out)
{
	const struct rt_skinned *object;
	uint32_t prev_p;

	if (!out)
		return 0;
	memset(out, 0, sizeof(*out));
	if (!rt.ready || !key)
		return 0;
	object = rt_skinned_find(key);
	if (!object || !object->built || object->out_at == RT_NO_OUT)
		return 0;
	prev_p = rt.outs_parity ^ 1u;
	out->key = object->owner;
	out->mesh = object->mesh;
	out->out_at = object->out_at;
	out->vertex_count = object->vertex_count;
	out->in_frustum = object->in_frustum;
	out->prev_valid = object->out_buf_version[prev_p] != 0 ? 1 : 0;
	memcpy(out->root_transform, object->root_transform, sizeof(out->root_transform));
	return 1;
}

void xgpu_vulkan_rt_skinned_parts(uint32_t id, const struct xgpu_world_rt_skinned_part *parts, uint32_t count)
{
	struct rt_mesh *mesh;
	struct xgpu_world_rt_skinned_part *copy;

	if (!rt.ready || !id || id >= XGPU_STREAM_WORLD_AO_MESHES || !parts || !count)
		return;
	mesh = rt.meshes[id];
	if (!mesh || !mesh->skinned)
		return;
	if (count > XGPU_WORLD_RT_SKINNED_PARTS_MAX)
		count = XGPU_WORLD_RT_SKINNED_PARTS_MAX;
	copy = malloc((size_t)count * sizeof(*copy));
	if (!copy)
		return;
	memcpy(copy, parts, (size_t)count * sizeof(*copy));
	free(mesh->parts);
	mesh->parts = copy;
	mesh->part_count = count;
}

void xgpu_vulkan_rt_latch_roots(uint64_t frame_id)
{
	uint32_t index;

	if (!rt.ready || rt.root_latch_frame == frame_id)
		return;
	rt.root_latch_frame = frame_id;
	for (index = 0; index < rt.skinned_count; index++)
	{
		struct rt_skinned *object = rt.skinned[index];

		if (!object->root_valid)
			continue;
		memcpy(object->prev_root_transform, object->committed_root_transform, sizeof(object->prev_root_transform));
		memcpy(object->committed_root_transform, object->root_transform, sizeof(object->committed_root_transform));
		object->prev_root_valid = 1;
	}
}

int xgpu_vulkan_rt_skinned_part_offset(uint32_t key, uint32_t vb_id,
	struct xgpu_vulkan_rt_skinned_part_info *out)
{
	const struct rt_skinned *object;
	const struct rt_mesh *mesh;
	uint32_t i, parity, prev_p;

	if (!out || !rt.ready || !key || !vb_id || !rt.outs[0].buffer || !rt.outs[1].buffer)
		return 0;
	object = rt_skinned_find(key);
	if (!object || !object->built || object->due || object->out_at == RT_NO_OUT || !object->root_valid ||
		object->mesh >= XGPU_STREAM_WORLD_AO_MESHES)
		return 0;
	parity = rt.outs_parity;
	prev_p = parity ^ 1u;
	if (object->out_buf_version[parity] == 0)
		return 0;
	mesh = rt.meshes[object->mesh];
	if (!mesh || !mesh->skinned || !mesh->parts || !mesh->part_count)
		return 0;
	for (i = 0; i < mesh->part_count; i++)
	{
		const struct xgpu_world_rt_skinned_part *part = &mesh->parts[i];

		if (part->vb_id == vb_id && part->vertex_count > 0 &&
			(uint64_t)part->first_vertex + part->vertex_count <= object->vertex_count)
		{
			out->skin_base_word = object->out_at + part->first_vertex * XGPU_SPIRV_RT_SKIN_OUT_WORDS;
			out->vertex_count = part->vertex_count;
			out->prev_valid = (object->prev_root_valid && object->out_buf_version[prev_p] != 0) ? 1 : 0;
			memcpy(out->curr_root_transform, object->root_transform, sizeof(out->curr_root_transform));
			memcpy(out->prev_root_transform,
				out->prev_valid ? object->prev_root_transform : object->root_transform,
				sizeof(out->prev_root_transform));
			return 1;
		}
	}
	return 0;
}

/* ---------- the start and end */

int xgpu_vulkan_rt_create(const struct xgpu_vulkan_rt_device *device)
{
	memset(&rt, 0, sizeof(rt));
	rt.device = device->device;
	rt.memory = device->memory;
	rt.stages = device->stages;
	rt.scratch_alignment = device->scratch_alignment ? device->scratch_alignment : 256u;
	rt.current = -1;
	rt.root_latch_frame = UINT64_MAX;
	rt.flip = getenv("HALO_VULKAN_RT_FLIP") && atoi(getenv("HALO_VULKAN_RT_FLIP")) != 0;
	rt.strict_memory = getenv("HALO_RT_STRICT_MEMORY") && atoi(getenv("HALO_RT_STRICT_MEMORY")) != 0;
	rt.remake_every = getenv("HALO_RT_SCENE_REMAKE") && atoi(getenv("HALO_RT_SCENE_REMAKE")) > 0 ?
		(uint32_t)atoi(getenv("HALO_RT_SCENE_REMAKE")) : 0u;
	if (rt.strict_memory || rt.remake_every)
		host_logf(HOST_LOG_WARN, "vulkan: the ray-traced scene's stress (#1765): %s, %s",
			rt.strict_memory ? "every buffer's memory its own (HALO_RT_STRICT_MEMORY)" : "buffers in blocks",
			rt.remake_every ? "scenes made again (HALO_RT_SCENE_REMAKE)" : "scenes made again as they grow");
#define LOAD(name, field) rt.field = (PFN_##name)device->get_device_proc_addr(device->device, #name);
	LOAD(vkCreateAccelerationStructureKHR, create)
	LOAD(vkDestroyAccelerationStructureKHR, destroy)
	LOAD(vkGetAccelerationStructureBuildSizesKHR, sizes)
	LOAD(vkCmdBuildAccelerationStructuresKHR, build)
	LOAD(vkGetAccelerationStructureDeviceAddressKHR, structure_address)
	LOAD(vkGetBufferDeviceAddress, buffer_address)
	LOAD(vkCreateBuffer, create_buffer)
	LOAD(vkDestroyBuffer, destroy_buffer)
	LOAD(vkGetBufferMemoryRequirements, requirements)
	LOAD(vkAllocateMemory, allocate)
	LOAD(vkFreeMemory, free_memory)
	LOAD(vkBindBufferMemory, bind)
	LOAD(vkMapMemory, map)
	LOAD(vkCmdPipelineBarrier, barrier)
	LOAD(vkCmdPipelineBarrier2, barrier2)
	LOAD(vkCmdFillBuffer, fill)
	LOAD(vkCmdCopyBuffer, copy_buffer)
	LOAD(vkCreateQueryPool, create_queries)
	LOAD(vkDestroyQueryPool, destroy_queries)
	LOAD(vkCmdResetQueryPool, reset_queries)
	LOAD(vkCmdWriteTimestamp, timestamp)
	LOAD(vkGetQueryPoolResults, query_results)
	LOAD(vkCmdWriteAccelerationStructuresPropertiesKHR, properties)
	LOAD(vkCmdCopyAccelerationStructureKHR, copy)
	LOAD(vkCreateDescriptorSetLayout, create_layout)
	LOAD(vkDestroyDescriptorSetLayout, destroy_layout)
	LOAD(vkCreateDescriptorPool, create_pool)
	LOAD(vkDestroyDescriptorPool, destroy_pool)
	LOAD(vkAllocateDescriptorSets, allocate_sets)
	LOAD(vkUpdateDescriptorSets, update_sets)
	LOAD(vkCreateShaderModule, create_module)
	LOAD(vkDestroyShaderModule, destroy_module)
	LOAD(vkCreatePipelineLayout, create_pipeline_layout)
	LOAD(vkDestroyPipelineLayout, destroy_pipeline_layout)
	LOAD(vkCreateComputePipelines, create_compute)
	LOAD(vkDestroyPipeline, destroy_pipeline)
	LOAD(vkCmdBindPipeline, bind_pipeline)
	LOAD(vkCmdBindDescriptorSets, bind_sets)
	LOAD(vkCmdDispatch, dispatch)
	LOAD(vkCmdPushConstants, push_constants)
	if (device->micromaps)
	{
		LOAD(vkCreateMicromapEXT, create_micromap)
		LOAD(vkDestroyMicromapEXT, destroy_micromap)
		LOAD(vkCmdBuildMicromapsEXT, build_micromaps)
		LOAD(vkGetMicromapBuildSizesEXT, micromap_sizes)
	}
#undef LOAD
	rt.micromaps = device->micromaps && rt.create_micromap && rt.destroy_micromap && rt.build_micromaps &&
		rt.micromap_sizes;
	rt.micromap_levels = device->micromap_levels < RT_OMM_LEVELS - 1 ? device->micromap_levels : RT_OMM_LEVELS - 1;
	/* Cap default subdivision at level 7 (16,384 micro-triangles / 4 KB max per triangle)
	 * to keep Ada/Blackwell OMM builds fast and L2-cache-resident on large MCC foliage cards;
	 * HALO_VULKAN_OMM_MAX_LEVEL overrides up to the device maximum. */
	{
		const char *env = getenv("HALO_VULKAN_OMM_MAX_LEVEL");
		uint32_t cap = env && *env ? (uint32_t)atoi(env) : 7u;

		if (cap < rt.micromap_levels)
			rt.micromap_levels = cap;
	}
	rt.ready = rt.create && rt.destroy && rt.sizes && rt.build && rt.structure_address && rt.buffer_address &&
		rt.create_buffer && rt.destroy_buffer && rt.requirements && rt.allocate && rt.free_memory && rt.bind && rt.map &&
		rt.barrier && rt.copy_buffer;
	/* (the builds' GPU time, where the queue has timestamps) */
	rt.timestamp_period = device->timestamp_period;
	if (rt.ready && rt.timestamp_period > 0.0f && rt.create_queries && rt.destroy_queries && rt.reset_queries &&
		rt.timestamp && rt.query_results)
	{
		VkQueryPoolCreateInfo create;

		memset(&create, 0, sizeof(create));
		create.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
		create.queryType = VK_QUERY_TYPE_TIMESTAMP;
		create.queryCount = 2;
		if (rt.create_queries(rt.device, &create, NULL, &rt.times) != VK_SUCCESS)
			rt.times = VK_NULL_HANDLE;
		if (rt.create_queries(rt.device, &create, NULL, &rt.skin_times) != VK_SUCCESS)
			rt.skin_times = VK_NULL_HANDLE;
	}
	/* (what a hit reads: without its sets, no ray queries, as the shaders
	that trace bind them) */
	rt.update_after_bind = xgpu_vulkan_update_after_bind();
	rt.hit_current = -1;
	rt.hit_parity_set[0] = rt.hit_parity_set[1] = -1;
	if (rt.ready && !rt_hit_sets_make())
		rt.ready = 0;
	/* (the large meshes' compaction) */
	if (rt.ready && rt.properties && rt.copy && rt.create_queries && rt.reset_queries && rt.query_results)
	{
		VkQueryPoolCreateInfo create;

		memset(&create, 0, sizeof(create));
		create.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
		create.queryType = VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR;
		create.queryCount = RT_COMPACTED;
		if (rt.create_queries(rt.device, &create, NULL, &rt.compacted_sizes) != VK_SUCCESS)
			rt.compacted_sizes = VK_NULL_HANDLE;
	}
	return rt.ready;
}

void xgpu_vulkan_rt_destroy(void)
{
	int which;

	if (!rt.ready)
		return;
	rt_meshes_release();
	for (which = 0; which < RT_SCENES; which++)
	{
		if (rt.scenes[which].structure)
			rt.destroy(rt.device, rt.scenes[which].structure, NULL);
		rt_buffer_free(&rt.scenes[which].storage);
		rt_buffer_free(&rt.scenes[which].instances);
		rt_buffer_free(&rt.scenes[which].upload);
	}
	if (rt.empty.structure)
		rt.destroy(rt.device, rt.empty.structure, NULL);
	rt_buffer_free(&rt.empty.storage);
	rt_buffer_free(&rt.empty.instances);
	/* (the caller has waited for the device) */
	while (rt.garbage_count)
	{
		struct rt_garbage *item = &rt.garbage[--rt.garbage_count];

		if (item->structure)
			rt.destroy(rt.device, item->structure, NULL);
		rt_buffer_free(&item->buffer);
	}
	if (rt.times)
		rt.destroy_queries(rt.device, rt.times, NULL);
	if (rt.compacted_sizes)
		rt.destroy_queries(rt.device, rt.compacted_sizes, NULL);
	rt_buffer_free(&rt.hit_buffer);
	if (!rt.hit_uma_direct)
		free(rt.hit_words);
	rt.hit_words = NULL;
	rt.hit_uma_direct = 0;
	while (rt.skinned_count)
	{
		struct rt_skinned *object = rt.skinned[--rt.skinned_count];

		if (object->structure)
			rt.destroy(rt.device, object->structure, NULL);
		rt_buffer_free(&object->own);
		free(object);
	}
	memset(rt.skinned_hash, 0, sizeof(rt.skinned_hash));
	for (which = 0; which < (int)RT_SKIN_FRAMES; which++)
	{
		rt_buffer_free(&rt.skin_frames[which]);
		rt_buffer_free(&rt.interp_jobs[which]);
		rt_buffer_free(&rt.interp_roots[which]);
	}
	rt_buffer_free(&rt.rests);
	rt_buffer_free(&rt.outs[0]);
	rt_buffer_free(&rt.outs[1]);
	rt_buffer_free(&rt.inv_binds);
	rt_buffer_free(&rt.keyframes);
	rt_buffer_free(&rt.skin_stand_in);
	rt_buffer_free(&rt.skin_scratch);
	if (rt.interp_pipeline)
		rt.destroy_pipeline(rt.device, rt.interp_pipeline, NULL);
	if (rt.interp_pipeline_layout)
		rt.destroy_pipeline_layout(rt.device, rt.interp_pipeline_layout, NULL);
	if (rt.interp_pool)
		rt.destroy_pool(rt.device, rt.interp_pool, NULL);
	if (rt.interp_layout)
		rt.destroy_layout(rt.device, rt.interp_layout, NULL);
	free(rt.prev_inst[0]);
	free(rt.prev_inst[1]);
	if (rt.skin_times)
		rt.destroy_queries(rt.device, rt.skin_times, NULL);
	if (rt.omm_pipeline)
		rt.destroy_pipeline(rt.device, rt.omm_pipeline, NULL);
	if (rt.omm_windows_pipeline)
		rt.destroy_pipeline(rt.device, rt.omm_windows_pipeline, NULL);
	if (rt.omm_pipeline_layout)
		rt.destroy_pipeline_layout(rt.device, rt.omm_pipeline_layout, NULL);
	if (rt.omm_pool)
		rt.destroy_pool(rt.device, rt.omm_pool, NULL);
	if (rt.omm_layout)
		rt.destroy_layout(rt.device, rt.omm_layout, NULL);
	rt_buffer_free(&rt.emitters_jobs);
	if (rt.emitters_pipeline)
		rt.destroy_pipeline(rt.device, rt.emitters_pipeline, NULL);
	if (rt.emitters_pipeline_layout)
		rt.destroy_pipeline_layout(rt.device, rt.emitters_pipeline_layout, NULL);
	if (rt.emitters_pool)
		rt.destroy_pool(rt.device, rt.emitters_pool, NULL);
	if (rt.emitters_layout)
		rt.destroy_layout(rt.device, rt.emitters_layout, NULL);
	if (rt.skin_pipeline)
		rt.destroy_pipeline(rt.device, rt.skin_pipeline, NULL);
	if (rt.skin_pipeline_layout)
		rt.destroy_pipeline_layout(rt.device, rt.skin_pipeline_layout, NULL);
	if (rt.skin_pool)
		rt.destroy_pool(rt.device, rt.skin_pool, NULL);
	if (rt.skin_layout)
		rt.destroy_layout(rt.device, rt.skin_layout, NULL);
	for (which = 0; which < 2; which++)
	{
		if (rt.instances_pipelines[which])
			rt.destroy_pipeline(rt.device, rt.instances_pipelines[which], NULL);
	}
	if (rt.instances_pipeline_layout)
		rt.destroy_pipeline_layout(rt.device, rt.instances_pipeline_layout, NULL);
	if (rt.instances_pool)
		rt.destroy_pool(rt.device, rt.instances_pool, NULL);
	if (rt.instances_layout)
		rt.destroy_layout(rt.device, rt.instances_layout, NULL);
	rt_buffer_free(&rt.transforms);
	rt_buffer_free(&rt.gpu_instances);
	if (rt.stand_in)
		xgpu_vulkan_image_destroy(rt.stand_in);
	if (rt.stand_in_black)
		xgpu_vulkan_image_destroy(rt.stand_in_black);
	if (rt.stand_in_flat_normal)
		xgpu_vulkan_image_destroy(rt.stand_in_flat_normal);
	if (rt.cube_stand_in)
		xgpu_vulkan_image_destroy(rt.cube_stand_in);
	if (rt.hit_pool)
		rt.destroy_pool(rt.device, rt.hit_pool, NULL);
	if (rt.hit_layout)
		rt.destroy_layout(rt.device, rt.hit_layout, NULL);
	free(rt.garbage);
	/* (the blocks, every buffer in them let go of above) */
	while (rt.blocks)
		rt_block_free(rt.blocks);
	free(rt.given);
	free(rt.instances_now);
	free(rt.instances_last);
	free(rt.built_spheres);
	free(rt.records);
	memset(&rt, 0, sizeof(rt));
}
