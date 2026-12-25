/*
WORLD_RT.C

display.ambient_occlusion "ray_traced"'s scene (world_rt.h, docs/world-ao.md
"Hardware ray queries"): the meshes the GPU's ray queries trace through,
made as the objects that need them are first drawn, and each frame's
instances of them, handed to the renderer (halo_world_ao_mesh, _instances:
port/linux/src/d3d8_device.c). The game is read through world_rt_source_*
(world_rt_game.c) and the proxies' instances and nodes
(world_proxies_source.h), as drawn: render_interpolation.c's pose.

A mesh is made once a map: each BSP's when it is first drawn (kept by its
index, so that a switch back to one makes nothing again: a10's start goes
0, 7, 0), a definition's nodes' when it is first drawn, the box once. They
are let go of when the map unloads. HALO_WORLD_AO_COUNTS logs, every 600
frames, the instances a frame and the meshes made.

With the ray-traced lighting (debug.rt_render_geometry "auto", the default,
and display.ray_traced_lighting; docs/rt-plan/1-geometry.md; "on" whatever
the budget and the lighting, "off" never) the scene is traced as drawn, and the
collision meshes are the fallback alone: until a render mesh is made, and
past the GPU's budget (halo_world_rt_budget: the render meshes' and the
posed skinned objects' bytes, estimated at WORLD_RT_TRIANGLE_BYTES a
triangle; logged once a map), where a definition's or the level's
collision meshes stand in for what is left. The structure is traced as
drawn: its render mesh, made as its BSP is first drawn (the map's
preparation, under the loading screen, where the renderer makes its
structure and micromap before play), its collision mesh only where the
render mesh cannot be made or is past the budget. That mesh is
indexed, its opaque triangles then its alpha-tested ones (whose rays test
their alpha maps), with what a ray's hit reads (halo_world_rt_mesh): each
vertex's coordinates, normal and tangent, each triangle's material, and the
map's materials, each sent once, whose maps are named by the map's
textures' slots (each found until it is loaded, then again only after the
texture cache lets a texture go: its texture's header, sent as it changes,
halo_world_rt_textures).

Each frame only what changed is handed to the renderer
(~/dev/rt2-material-pass.md, M9): the whole instance list where its set
changed, else the moved instances' transforms alone, else nothing (the
renderer builds its scene again only then); a skinned object's pose (its
nodes' frames as drawn, the renderer composing its skinning) only as its
nodes move; the instances' colours only as they change.
*/

#include "world_ao.h"
#include "world_proxies_source.h"
#include "world_rt.h"
#if defined(HALO_GUEST) && !defined(HARNESS_H)
#include "render_workers.h"
#endif

#ifndef HARNESS_H
#define XGPU_WORLD_RT_KEYFRAME_UPLOAD 1u
#define XGPU_WORLD_RT_KEYFRAME_SNAP 2u
#define XGPU_WORLD_RT_KEYFRAME_STILL 4u
struct xgpu_world_rt_trs
{
	float q[4];
	float pos[3];
	float scale;
};
struct xgpu_world_rt_keyframe_header
{
	unsigned int key;
	unsigned int mesh;
	unsigned int owner;
	unsigned int node_count;
	float t_frac;
	unsigned int flags;
	float pos_offset[3];
	unsigned int trs_offset;
};
void xgpu_backend_world_rt_keyframes(struct xgpu_world_rt_keyframe_header const *headers, unsigned long count,
	struct xgpu_world_rt_trs const *trs, unsigned long trs_count);
int render_interpolation_object_rt_keyframes(
	long object_index,
	short expected_nodes,
	unsigned long last_sent_tick,
	int force_upload,
	unsigned long *out_tick,
	float *out_t_frac,
	unsigned int *out_flags,
	float out_pos_offset[3],
	float out_root_transform[3][4],
	int *out_uploaded,
	float (*out_prev_trs)[8],
	float (*out_curr_trs)[8],
	unsigned char const *extra_nodes,
	int extra_count,
	float (*extra_out)[3][4]);

struct world_rt_kf_sent
{
	unsigned int key;
	unsigned int mesh;
	unsigned int node_count;
	unsigned long tick;
	float last_t_frac;
	unsigned int last_flags;
	float last_pos_offset[3];
	unsigned char is_camo;
};
static unsigned int world_rt_blood_tracks_update(
	struct world_rt_blood_decal *decals,
	unsigned int base_count,
	unsigned int maximum,
	int blood_on);
static void world_rt_blood_tracks_reset(void);
static long world_rt_game_ticks_now(void);
static long world_rt_object_next_id(void);
static void const *world_rt_current_bsp_ptr(void);
static int world_rt_bsp_has_water(void);
static void world_rt_bsp_water_reset(void);
#endif

/* (port/linux/game/lt_lights.c: the ray-traced lighting on) */
int lt_lights_pass_on(void);
/* (port/linux/game/world_proxies_game.c: a static placement the lightmaps hold, world_proxies.h) */
int world_proxies_source_lightmapped(long id);
/* (port/linux/game/dynamic_lights.c: a light fixture whose light is lit live, a spot of its own) */
int dynamic_lights_fixture_lit(long id);

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *config_string(const char *name);
/* (xgpu_stream_encode.c) the ray-traced scene's render geometry's budget
for this GPU, in MB (0: the backend has none) */
unsigned long halo_world_rt_budget(void);
/* (lt2_material_names.c, lt2_material_names.h) lt2's material table: each
material's shader named for the renderer */
void lt2_material_names_forget(void);
void lt2_material_named(long index, long shader_index);
void lt2_material_names_send(void);
void platform_log(const char *format, ...);
/* (xbox_kernel.c) the monotonic clock */
unsigned long long platform_shared_clock_microseconds(void);

/* ---------- constants */

enum
{
	/* the definitions kept (a table of them by tag index and detail, open
	addressing: a power of two) */
	WORLD_RT_DEFINITIONS = 2048,
	/* the most objects of a frame read (world_scene.h's
	WORLD_SCENE_MAXIMUM_INSTANCES) */
	WORLD_RT_OBJECTS = 4096,
	/* the objects the last frame's scene held with their own meshes, by
	their datum's absolute index (world_rt_object_traced) */
	WORLD_RT_TRACED = 8192,
	/* the BSPs whose meshes are kept by index (a scenario's most:
	scenario_definitions.h's MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO) */
	WORLD_RT_BSPS = 32,
	/* a BSP's breakable panes taken (breakable_surfaces.h's
	MAXIMUM_BREAKABLE_SURFACES_PER_MAP) */
	WORLD_RT_PANES = 256,
	/* the most shards of broken panes taken a frame (the instances' room
	bounds them first) */
	WORLD_RT_SHARDS = 4096,
	/* the shards' meshes of a BSP at most (its glasses times Halo's shard
	sprites: b40's one glass and four sprites) */
	WORLD_RT_SHARD_MESHES = 64,
	/* an object that casts no shadow and is of the sky's size (its bounding
	sphere's radius past this: b30's ring overhead), whose glows light
	nothing (world_rt_frame) */
	WORLD_RT_SKY_RADIUS = 512,
	/* open-addressed hash table mapping shader tag -> model_materials list */
	WORLD_RT_SHADER_HT_SIZE = 4096,
	/* open-addressed cache mapping object definition -> model-eval shaders */
	WORLD_RT_DEF_COLOUR_HT_SIZE = 1024,
	/* direct-mapped transform cache for single-node still rigid objects */
	WORLD_RT_STILL_XFORMS = 2048,
	/* per-frame object deduplication table for parallel instance colours */
	WORLD_RT_COLOUR_OBJ_HT_SIZE = 8192,
	/* parallel node transform job kinds */
	WORLD_RT_JOB_BOX = 0,
	WORLD_RT_JOB_RIGID = 1,
	WORLD_RT_JOB_SKINNED = 2
};

/* an object's glow (display.ray_traced_lighting) is the backend's light
tree's: its self-illuminated parts, rigid or skinned, each node's mesh's
emitting triangles (the old light tree); its additive parts (transparent
shaders drawn adding over it: a Pelican's bay lights) GLOW instances of
emitter-only meshes, each of a node's triangles of one material, lit by the
frame's glows (their shaders' draws as the object draws them now,
halo_world_rt_glows: the old light tree's tree_glow). No object lamps are
made here (world_rt_lamps: none) */
/* (the shaders without an evaluation a map keeps apart: world_rt_material_of) */
#define WORLD_RT_UNEVALUATED 256
/* (xgpu_stream.h's XGPU_WORLD_AO_INSTANCE_OWN_LIGHT: a rigid instance's pad) */
#define WORLD_RT_INSTANCE_OWN_LIGHT (1u << 31)
/* (xgpu_stream.h's XGPU_WORLD_AO_INSTANCE_GLASS, pad: a structure's or a
rigid object's) ray-traced glass, lt2's traced glass's alone to draw
(world_rt_panes_add, the fragments), no raster glass drawn for it */
#define WORLD_RT_INSTANCE_GLASS (1u << 30)
/* (xgpu_stream.h's XGPU_WORLD_AO_INSTANCE_INACTIVE: tombstone slot, mask 0) */
#define WORLD_RT_INACTIVE 0u
/* open-addressed hash table capacity for stable-slot remapping (power of two) */
#define WORLD_RT_STABLE_HT (WORLD_RT_INSTANCES * 2)

/* the least volume a mesh is turned by: a closed node's is far more */
#define WORLD_RT_ORIENT_LEAST 1.0e-6f

/* ---------- structures */

/* a material of the map: its shader, its lightmap page, the scale its
alpha map is sampled at (a model's) */
struct world_rt_material_key
{
	long shader;
	struct world_rt_source_map lightmap;
	float alpha_scale[2];
	/* (its structure material's permutation: the bitmaps its maps take,
	the evaluation's) */
	long permutation;
	/* (an environment shader drawn on a model: its own material) */
	long as_model;
};

/* a texture's slot: its map (bitmap NONE: an image's), and the header the
renderer was last given (NULL none); an image's serial as last given, and
whether the image is gone (deleted: the slot emptied for good, its number
another image's once made again) */
struct world_rt_slot
{
	struct world_rt_source_map map;
	unsigned int image;
	void const *header;
	unsigned long serial;
	int sent, gone;
	/* a cube map's (a light's gel: world_rt_gel_slot) */
	int cube;
	/* a material's alpha map (its texture read now at a map's load, for
	its micromaps: world_rt_preload) */
	int alpha;
	/* a material's lightmap page, and whether its size went to the renderer
	(world_rt_lightmap_sizes) */
	int lightmap, size_sent;
	/* a glow or self-illuminated/model eval map: loaded blocking once at
	load time so off-camera emitters never starve glow measurements */
	unsigned char eager:1, tried:1;
};
/* (a map's slot whose texture was found loaded is found again only after
the texture cache lets a texture go: world_rt_textures_frame) */

/* a definition's meshes: one for each node with collision geometry (0
none), or the box where none has */
struct world_rt_definition
{
	long definition; /* its tag index; -1 an empty entry */
	/* (as drawn) the detail its model's mesh is of (world_rt_source_detail:
	an entry each detail drawn); 0 otherwise */
	short detail;
	unsigned char render_geometry;
	short node_count;
	short boxed;
	/* (as drawn) its meshes are its model's as drawn; or
	skinned, its one skinned mesh (meshes[0]), whose nodes' default
	inverses the renderer has with it */
	short drawn, skinned;
	float sphere[4];
	unsigned short meshes[WORLD_RT_NODES];
	/* (as drawn) its triangles; and (skinned, past the budget) its
	collision meshes, made the first time one is wanted */
	long triangles;
	short collision_made;
	unsigned short collision[WORLD_RT_NODES];
	/* (its collision meshes) each node's of its other permutations (a
	region's other pieces: a Jackal's shield off), permutation 1 first, 0
	none; and whether any node has them */
	unsigned short permuted[WORLD_RT_NODES][WORLD_RT_PERMUTATIONS - 1];
	short any_permuted;
	/* (as drawn) its additive parts' meshes, the GLOW instances' (heap,
	glow_count of them) */
	struct world_rt_glow_mesh *glows;
	long glow_count;
};

/* an additive part's mesh of a definition: its node (its triangles in
that node's space) and region (-1 any), its mesh's id, its material (the
map's) and shader, and its maps' texture slots */
struct world_rt_glow_mesh
{
	short node, region;
	unsigned short mesh;
	long material, shader;
	unsigned int slots[4];
};

/* a structure glow: an additive material of a BSP's (a transparent generic
or chicago shader drawn adding that lets all light through, so the traced
mesh leaves it out: b40's energy column, its strips' cards), its GLOW
mesh's id and its glow as the structure draws it, still (world_rt_source_
glow_still: its instance set each frame) */
struct world_rt_structure_glow
{
	unsigned long mesh;
	struct world_rt_glow glow;
};

struct world_rt_def_colour_entry
{
	long definition;
	short count;
	long shaders[64];
	long heads[64];
};

#ifndef HARNESS_H
struct world_rt_still_xform
{
	long id;
	float transform[3][4];
};
#endif

#if defined(HALO_GUEST) && !defined(HARNESS_H)
struct world_rt_node_job
{
	long object_id;
	struct world_rt_definition const *definition;
	long first_inst;
	long inst_count;
	long pose_idx;
	short node_count;
	unsigned char kind;
	unsigned char fallback;
};

struct world_rt_colour_shader_out
{
	long head;
	unsigned int si;
	unsigned int cc;
};

struct world_rt_colour_unique
{
	long object;
	long definition;
	struct world_rt_def_colour_entry const *def_entry;
	long first_instance;
	unsigned char has_glow;
	short pair_count;
	struct world_rt_colour_shader_out pairs[64];
};
#endif

struct world_rt_eval_find_entry
{
	void const *shader;
	short permutation;
	short as_model;
	unsigned long material;
};

#define WORLD_RT_EVAL_FIND_BUCKETS 8192u

/* ---------- globals */

static struct
{
	/* the meshes given ids (from 1), and whether any was sent since the map
	loaded */
	unsigned long next_mesh;
	int sent;
	/* the structure's mesh traced (0 none) and its BSP (-1 none), the box's;
	(as drawn) whether its render mesh is to be made, the
	collision mesh's triangles; and each BSP's meshes made, by its index
	(its collision mesh let go of once its render mesh is made) */
	unsigned long structure, box;
	short bsp_index;
	int render_due;
	/* the map's object types' meshes made (world_rt_preload: once a map),
	and their alpha maps read now while it runs */
	int preloaded, preloading;
	long collision_count;
	struct
	{
		unsigned long collision, render;
		/* (as drawn) its breakable panes' meshes (0: none), made with its
		render mesh; an instance each while its pane is whole */
		unsigned long panes[WORLD_RT_PANES];
		/* (and each one's glass, its first material's shader: NONE none) */
		long pane_shaders[WORLD_RT_PANES];
		short pane_count;
		/* (as drawn) its shards' meshes, each a glass's (a pane's shader)
		with one of Halo's shard sprites (world_rt_shards_add), made as
		they first fly and kept with the panes'; how many */
		struct
		{
			long shader;
			struct world_rt_shard_sprite sprite;
			unsigned long mesh;
		} shard_meshes[WORLD_RT_SHARD_MESHES];
		short shard_mesh_count;
		/* (as drawn) its glows: the additive surfaces its render mesh
		leaves out, a GLOW mesh each material, made with its render mesh
		(world_rt_structure_glows_make) */
		struct world_rt_structure_glow *glows;
		long glow_count;
	} bsps[WORLD_RT_BSPS];
	/* (as drawn) the four cached 3D ejected bullet/shell casing meshes
	(AR 7.62mm, Pistol .50 AE, Shotgun 8-gauge, Warthog .50 BMG), made lazily
	the first time each weapon ejects a casing and reset on map unload */
	unsigned long casing_meshes[WORLD_RT_CASING_KINDS];
	long casing_mesh_defs[WORLD_RT_CASING_KINDS];
	/* (as drawn) the map's materials (their keys; how many) and textures'
	slots (from 1: each its map or image, and the header last sent), the
	mesh being sent (its data), and the textures' slots to send */
	struct world_rt_material_key *materials;
	long material_count;
	/* the engine's one material evaluation (~/dev/rt2-material-pass.md):
	the evaluations made and not yet sent, and each evaluated material's
	shader (NONE: none), whose animated values are sent each frame */
	struct world_rt_material_eval *evals;
	long eval_count;
	/* (the shaders drawn whose material has no evaluation: not tried again
this map, world_rt_material_of) */
	struct { void const *shader; short permutation; int as_model; } unevaluated[WORLD_RT_UNEVALUATED];
	int unevaluated_count;
	int bsp_eval_failed;
	/* each evaluated material's class as a draw evaluates it (a model's:
	the record's XGPU_WORLD_RT_EVAL_CLASS_MODEL, 1; else 0), by index; the
	frame's instances' objects and definitions (-1 none: the structure,
	the first-person view's) as they are added (adding_*: the object
	being added), and the frame's instances' colours
	(world_rt_instance_colours: words) */
	unsigned char *eval_model;
	long adding_object, adding_definition;
	long (*instance_objects)[2];
	unsigned int *colour_words;
	int colours_full_logged;
	long *model_materials, model_material_count;
	long *shader_ht_key, *shader_ht_head, *shader_ht_tail, *shader_mat_next;
	long shader_ht_material_count;
	struct world_rt_def_colour_entry *def_colour_cache;
#if defined(HALO_GUEST) && !defined(HARNESS_H)
	struct world_rt_material_frame *eval_tmp;
	unsigned char *eval_valid;
	struct world_rt_node_job *node_jobs;
	unsigned char *inst_node;
	unsigned char *pose_diff_state;
	int pose_diff_ready;
	struct world_rt_colour_unique *colour_unique;
	long colour_unique_capacity;
	short *colour_inst_unique;
	long *colour_obj_ht_key;
	short *colour_obj_ht_val;
	unsigned int *colour_obj_ht_touched;
	int colour_obj_ht_inited;
#endif
	long *eval_shaders;
	struct world_rt_eval_find_entry *eval_find_hash;
	struct world_rt_material_frame *eval_frames;
	struct world_rt_material_frame *eval_sent_frames;
	long *eval_active;
	long eval_active_count;
	long eval_sent_count;
	int eval_frame_sent;
	double eval_last_game_time;
	long eval_last_material_count;
	struct world_rt_slot *slots;
	long slot_count;
	int textures_dirty;
	int lightmap_sizes_pending;
	int alpha_flush_pending;
	unsigned char *blob;
	unsigned long blob_capacity;
	/* the frame the instances were last handed for */
	unsigned long frame;
	int framed;
	/* (on the heap, made once: the guest's image holds no more) */
	struct world_rt_definition *definitions;
	struct world_ao_instance *instances;
	struct world_rt_pose *poses;
	struct world_proxies_source_instance *objects;
	struct world_proxies_frame frames[WORLD_RT_NODES];
	/* (an object's collision permutation of each node now) */
	signed char permutations[WORLD_RT_NODES];
	float *triangles;
	long triangle_capacity;
	int full_logged;
	/* debug.rt_render_geometry, this frame: whether the scene is as drawn,
	and whether the budget holds it ("auto"); the budget (bytes, 0 not yet
	asked), the render meshes' bytes held (estimated), the skinned objects'
	posed this frame, and whether it was logged as past */
	int render_geometry, budgeted;
	int render_geometry_ready, last_render_geometry;
	unsigned long long budget, render_bytes, skinned_bytes;
	int past_logged;
	/* (said: the objects traced as their own permutations; the last said) */
	int permuted_said;
	long permuted_last;
	/* (why the last definition_render made no mesh as drawn, and how many
	such definitions were said: world_rt_definition's log) */
	char const *render_why;
	int undrawn_said;
	/* (measuring: HALO_WORLD_AO_COUNTS) whether the first-person body's
	pose moved, frames posed and moved, the last pose's first transforms */
	long player_posed, player_moved;
	float player_last[4][3][4];
	/* the objects the last frame's scene held with meshes of their own
	(as drawn or their collision meshes, not an item's box), by their
	datum's absolute index: its id and that frame (world_rt_object_traced) */
	unsigned long traced_id[WORLD_RT_TRACED], traced_frame[WORLD_RT_TRACED];
	/* the objects whose glow the light tree takes this frame, by the same
	index (world_rt_object_glows), and whether each of the frame's
	instances can carry such a glow (world_rt_instance_colours: an object's
	own, its glow not a light of its own) */
	unsigned long glow_id[WORLD_RT_TRACED], glow_frame[WORLD_RT_TRACED];
	unsigned char *instance_glows;
	/* the frame's glows (halo_world_rt_glows: each GLOW instance's) and
	those last sent, their counts, and whether any were */
	struct world_rt_glow *glows, *sent_glows;
	long glow_count, sent_glow_count;
	int glows_sent;
	/* (measuring: HALO_WORLD_AO_COUNTS) */
	int counts_wanted;
	long count_frames, count_instances, count_triangles;
	/* what the renderer was last handed (M9: only what changed is sent):
	the instances (and whether any were), the moves of this frame, the
	poses (by key: the last frame's, which this frame's swap with) and
	those changed this frame, the instances' colours' words (and whether
	any were); and the texture cache's evictions when the slots were last
	found (each map slot found once loaded, again only after one) */
	struct world_ao_instance *sent_instances;
	long sent_count;
	int instances_sent;
	/* (and with the ray-traced lighting, each instance's facts, the frame's
	and those last sent with the whole list: world_rt_instance_facts) */
	unsigned int (*facts)[2], (*sent_facts)[2];
	int facts_valid;
	struct world_ao_instance_move *moves;
	struct world_rt_pose *sent_poses, *pose_changes;
	unsigned char *pose_camo, *sent_pose_camo;
	long sent_pose_count;
#ifndef HARNESS_H
	int gpu_bone_interp;
	struct xgpu_world_rt_keyframe_header *kf_headers;
	struct xgpu_world_rt_trs *kf_trs;
	struct world_rt_kf_sent *kf_sent, *kf_next;
	unsigned char *kf_inst_node;
	long kf_sent_count;
	int blood_env_cached;
	int blood_tick_valid;
	long blood_last_tick;
	int blood_last_on;
	void const *sky_atmo_cached_bsp;
	int sky_atmo_cached_pass;
	int sky_atmo_cached_valid;
	unsigned int sky_atmo_cached_sun_gen;
	unsigned int sent_sky_atmo_sun_gen;
	struct world_rt_still_xform *still_xforms;
	long still_xform_last_next_id;
#endif
	unsigned int *sent_colours;
	unsigned long sent_colour_count;
	int colours_sent;
	unsigned long texture_evictions;
	unsigned int sent_water_wake_count;
	int sent_weather;
	unsigned int sent_weather_kind;
	unsigned int sent_weather_flags;
	unsigned int sent_blast_count;
	unsigned int sent_vol_effect_count;
	unsigned int sent_blood_decal_count;
	int sent_sky_atmo;
	unsigned int sent_sky_atmo_gen;
	unsigned int sent_sky_atmo_flags;
	/* persistent stable-slot TLAS remapping (tombstones preserve slot indices
	across spawns and despawns so Vulkan can refit instead of rebuilding) */
	struct world_ao_instance *stable_instances;
	long (*stable_objects)[2];
	unsigned char *stable_glows;
	uint64_t *stable_keys;
	float (*stable_pos)[3];
	uint64_t *stable_raw_keys;
	uint32_t *stable_remap;
	uint64_t *stable_ht_keys;
	uint32_t *stable_ht_slots;
	uint32_t *stable_ht_touched;
	int stable_ht_inited;
	unsigned char *stable_slot_used;
	uint32_t *stable_unmatched;
	long stable_count, stable_static_end, stable_age, stable_active_count;
	int stable_identity_packed;
	unsigned int stable_tomb_mesh;
} world_rt = { 1, 0, 0, 0, -1 };

/* ---------- the arithmetic (world_rt.h) */

unsigned long world_rt_owner(long object_index)
{
	return object_index == -1 ? 0 : (unsigned long)(object_index & 0xFFFF) + 1;
}

float world_rt_orient(float *triangles, long count, float least)
{
	double volume = 0.0;
	long index;
	int k;

	/* (six times the volume: each triangle's tetrahedron with the origin) */
	for (index = 0; index < count; index++)
	{
		float const *a = triangles + index * 9, *b = a + 3, *c = a + 6;

		volume += (double)a[0] * ((double)b[1] * c[2] - (double)b[2] * c[1]) +
			(double)a[1] * ((double)b[2] * c[0] - (double)b[0] * c[2]) +
			(double)a[2] * ((double)b[0] * c[1] - (double)b[1] * c[0]);
	}
	volume /= 6.0;
	if (volume < -(double)least)
	{
		for (index = 0; index < count; index++)
		{
			float *b = triangles + index * 9 + 3, *c = b + 3;

			for (k = 0; k < 3; k++)
			{
				float swap = b[k];

				b[k] = c[k];
				c[k] = swap;
			}
		}
		volume = -volume;
	}
	return (float)volume;
}

void world_rt_box(float triangles[12 * 9])
{
	/* each face's corners counterclockwise seen from outside, as two
	triangles: its axis, its side, and its two other axes in turn */
	static const signed char faces[6][4][3] =
	{
		{ { 1, -1, -1 }, { 1, 1, -1 }, { 1, 1, 1 }, { 1, -1, 1 } },
		{ { -1, -1, -1 }, { -1, -1, 1 }, { -1, 1, 1 }, { -1, 1, -1 } },
		{ { -1, 1, -1 }, { -1, 1, 1 }, { 1, 1, 1 }, { 1, 1, -1 } },
		{ { -1, -1, -1 }, { 1, -1, -1 }, { 1, -1, 1 }, { -1, -1, 1 } },
		{ { -1, -1, 1 }, { 1, -1, 1 }, { 1, 1, 1 }, { -1, 1, 1 } },
		{ { -1, -1, -1 }, { -1, 1, -1 }, { 1, 1, -1 }, { 1, -1, -1 } },
	};
	static const int corners[2][3] = { { 0, 1, 2 }, { 0, 2, 3 } };
	int face, half, corner, k;

	for (face = 0; face < 6; face++)
	{
		for (half = 0; half < 2; half++)
		{
			for (corner = 0; corner < 3; corner++)
			{
				for (k = 0; k < 3; k++)
					triangles[((face * 2 + half) * 3 + corner) * 3 + k] = (float)faces[face][corners[half][corner]][k];
			}
		}
	}
}

void world_rt_transform(struct world_proxies_frame const *frame, float transform[3][4])
{
	int row, column;

	for (row = 0; row < 3; row++)
	{
		for (column = 0; column < 3; column++)
			transform[row][column] = frame->axes[column][row];
		transform[row][3] = frame->position[row];
	}
}

unsigned long world_rt_octahedral(float const vector[3])
{
	float length = fabsf(vector[0]) + fabsf(vector[1]) + fabsf(vector[2]), x, y;
	long packed[2];
	int k;

	if (!(length > 0.0f))
		return 0;
	x = vector[0] / length;
	y = vector[1] / length;
	/* (the lower half folded over the diagonals) */
	if (vector[2] < 0.0f)
	{
		float folded_x = (1.0f - fabsf(y)) * (x >= 0.0f ? 1.0f : -1.0f);

		y = (1.0f - fabsf(x)) * (y >= 0.0f ? 1.0f : -1.0f);
		x = folded_x;
	}
	for (k = 0; k < 2; k++)
	{
		float value = k ? y : x;

		value = value < -1.0f ? -1.0f : value > 1.0f ? 1.0f : value;
		packed[k] = (long)floorf(value * 32767.0f + 0.5f);
	}
	return ((unsigned long)packed[0] & 0xFFFFUL) | (((unsigned long)packed[1] & 0xFFFFUL) << 16);
}

/* a vertex's incident radiosity in its flags' high bits (xgpu_stream.h's
XGPU_WORLD_RT_VERTEX_INCIDENT_*): its length squared, the lightmap pass's
v0.a (its vertex shader's dp3 of the vector with itself, rasterizer_xbox_
vertex_shaders_data.inc's program 16), clamped as a vertex colour is, in
eight bits; its direction octahedral, eleven bits an axis. 0 none */
static unsigned int world_rt_incident_bits(float const incident[3])
{
	float squared = incident[0] * incident[0] + incident[1] * incident[1] + incident[2] * incident[2];
	unsigned long folded;
	unsigned int bits, k;

	if (!(squared > 0.0f) || !(squared < 1.0e6f))
		return 0;
	squared = squared > 1.0f ? 1.0f : squared;
	bits = (unsigned int)floorf(squared * 255.0f + 0.5f) << 1;
	folded = world_rt_octahedral(incident);
	for (k = 0; k < 2; k++)
	{
		float value = (float)(short)(unsigned short)((folded >> (16 * k)) & 0xFFFFUL) / 32767.0f;

		value = value < -1.0f ? -1.0f : value > 1.0f ? 1.0f : value;
		bits |= (unsigned int)floorf((value * 0.5f + 0.5f) * 2047.0f + 0.5f) << (9 + 11 * k);
	}
	return bits;
}

int world_rt_inverse(float const in[3][4], float out[3][4])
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

void world_rt_compose(float const a[3][4], float const b[3][4], float out[3][4])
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

int world_rt_blended(struct world_rt_source_vertex const *vertices, long count)
{
	long index;

	for (index = 0; index < count; index++)
	{
		if (vertices[index].nodes[0] != vertices[index].nodes[1] && vertices[index].weight > 0.02f &&
			vertices[index].weight < 0.98f)
			return 1;
	}
	return 0;
}

void world_rt_box_transform(struct world_proxies_frame const *frame, float const sphere[4], float transform[3][4])
{
	float half = sphere[3] * WORLD_RT_BOX_SHARE;
	int row, column;

	for (row = 0; row < 3; row++)
	{
		float position = frame->position[row];

		for (column = 0; column < 3; column++)
		{
			transform[row][column] = frame->axes[column][row] * half;
			position += frame->axes[column][row] * sphere[column];
		}
		transform[row][3] = position;
	}
}

/* ---------- the meshes */

/* room for count triangles (FALSE: none) */
static int world_rt_room(long count)
{
	float *grown;

	if (count <= world_rt.triangle_capacity)
		return 1;
	grown = realloc(world_rt.triangles, (size_t)count * 9 * sizeof(float));
	if (!grown)
		return 0;
	world_rt.triangles = grown;
	world_rt.triangle_capacity = count;
	return 1;
}

/* debug.rt_render_geometry: as drawn where "on", and where "auto" with the
ray-traced lighting (display.ray_traced_lighting: lt_lights.h), within the
budget; else (an older true or false is read as on or off: port_config.c)
the collision geometry, as before it */
static void world_rt_render_mode(void)
{
	const char *mode = config_string("debug.rt_render_geometry");
	int new_render_geometry = !strcmp(mode, "on") || (!strcmp(mode, "auto") && lt_lights_pass_on());

	world_rt.render_geometry = new_render_geometry;
	world_rt.budgeted = world_rt.render_geometry && strcmp(mode, "on") != 0;
	if (world_rt.render_geometry_ready && world_rt.render_geometry != world_rt.last_render_geometry)
	{
		/* Mode transition (Classic <-> Path Tracing): invalidate all incremental
		frame diffing and stable-instance caches so the host receives a complete,
		consistent scene for the new geometry mode. Definitions are keyed by
		(definition, detail, render_geometry) so prior render meshes stay resident
		across rapid A/B toggles without ever serving stale collision-only entries. */
		world_rt.instances_sent = 0;
		world_rt.colours_sent = 0;
		world_rt.glows_sent = 0;
		world_rt.facts_valid = 0;
		world_rt.eval_frame_sent = 0;
		world_rt.sent_count = 0;
		world_rt.sent_pose_count = 0;
		world_rt.sent_colour_count = 0;
		world_rt.sent_glow_count = 0;
		world_rt.stable_count = 0;
		world_rt.stable_static_end = 0;
		world_rt.stable_age = 0;
		world_rt.stable_active_count = 0;
		world_rt.stable_identity_packed = 0;
		world_rt.stable_tomb_mesh = 0;
#if defined(HALO_GUEST) && !defined(HARNESS_H)
		world_rt.pose_diff_ready = 0;
#endif
#ifndef HARNESS_H
		world_rt.kf_sent_count = 0;
		if (world_rt.still_xforms)
		{
			long sx;

			for (sx = 0; sx < WORLD_RT_STILL_XFORMS; sx++)
				world_rt.still_xforms[sx].id = -1;
		}
#endif
	}
	world_rt.last_render_geometry = world_rt.render_geometry;
	world_rt.render_geometry_ready = 1;
	if (!world_rt.budget)
	{
		char const *given = getenv("HALO_RT_GEOMETRY_BUDGET_MB");
		unsigned long megabytes = given && atol(given) > 0 ? (unsigned long)atol(given) : halo_world_rt_budget();

		world_rt.budget = (unsigned long long)(megabytes ? megabytes : WORLD_RT_BUDGET_DEFAULT) << 20;
	}
}

/* whether triangles more as drawn fit the budget: the meshes kept (the
level's and definitions', made once) first, a skinned object posed this
frame in what they leave; past it logged once a map */
static int world_rt_render_fits(long triangles, int skinned)
{
	unsigned long long wanted = (unsigned long long)(triangles > 0 ? triangles : 0) * WORLD_RT_TRIANGLE_BYTES;

	if (!world_rt.budgeted || world_rt.render_bytes + (skinned ? world_rt.skinned_bytes : 0) + wanted <= world_rt.budget)
		return 1;
	if (!world_rt.past_logged)
		platform_log("world ao: the ray-traced scene as drawn is past this GPU's budget (%.0f MB; %.1f MB held, %.1f MB "
			"posed, %ld triangles more): the rest traced as collision geometry", (double)(world_rt.budget >> 20),
			(double)world_rt.render_bytes / 1048576.0, (double)world_rt.skinned_bytes / 1048576.0, triangles);
	world_rt.past_logged = 1;
	return 0;
}

/* a new mesh's id (0: the ids are spent) */
static unsigned long world_rt_id_take(void)
{
	if (world_rt.next_mesh > WORLD_RT_MESHES)
	{
		if (!world_rt.full_logged)
			platform_log("world ao: the ray-traced scene has its %d meshes: the objects drawn later have none",
				WORLD_RT_MESHES);
		world_rt.full_logged = 1;
		return 0;
	}
	world_rt.sent = 1;
	return world_rt.next_mesh++;
}

/* a mesh of count triangles (world_rt.triangles) sent under a new id (0:
the ids are spent, or none) */
static unsigned long world_rt_mesh_send(long count)
{
	unsigned long id;

	if (count <= 0 || count > WORLD_RT_MESH_TRIANGLES)
		return 0;
	if (world_rt.next_mesh > WORLD_RT_MESHES)
	{
		if (!world_rt.full_logged)
			platform_log("world ao: the ray-traced scene has its %d meshes: the objects drawn later have none",
				WORLD_RT_MESHES);
		world_rt.full_logged = 1;
		return 0;
	}
	id = world_rt.next_mesh++;
	halo_world_ao_mesh(id, (unsigned long)count, world_rt.triangles);
	world_rt.sent = 1;
	world_rt.count_triangles += count;
	return id;
}

static void world_rt_structure_render(void);

/* the structure's mesh: another BSP's as it is first drawn, its own kept
since where it has been drawn before */
static void world_rt_structure(void)
{
	short bsp_index = world_rt_source_bsp();
	long count;

	if (bsp_index == world_rt.bsp_index)
	{
		if (world_rt.render_due)
			world_rt_structure_render();
		else if (world_rt.render_geometry && bsp_index >= 0 && bsp_index < WORLD_RT_BSPS &&
			world_rt.structure != world_rt.bsps[bsp_index].render)
		{
			world_rt.stable_count = 0;
			world_rt.stable_static_end = 0;
			world_rt.stable_age = 0;
			world_rt.stable_active_count = 0;
			world_rt.stable_identity_packed = 0;
			world_rt.stable_tomb_mesh = 0;
			if (world_rt.bsps[bsp_index].render)
				world_rt.structure = world_rt.bsps[bsp_index].render;
			else
				world_rt_structure_render();
		}
		return;
	}
	world_rt.bsp_index = bsp_index;
	world_rt.structure = 0;
	world_rt.collision_count = 0;
	world_rt.render_due = 0;
	world_rt.stable_count = 0;
	world_rt.stable_static_end = 0;
	world_rt.stable_age = 0;
	world_rt.stable_active_count = 0;
	world_rt.stable_identity_packed = 0;
	world_rt.stable_tomb_mesh = 0;
	if (bsp_index < 0 || bsp_index >= WORLD_RT_BSPS)
		return;
	/* (its render mesh, made before; else made now, as the BSP loads, so
	that its structure, micromap and compaction are made under the
	loading screen, never in the first frames of play: the collision mesh
	only where it cannot be, or past the budget) */
	if (world_rt.render_geometry)
	{
		if (world_rt.bsps[bsp_index].render)
		{
			world_rt.structure = world_rt.bsps[bsp_index].render;
			platform_log("world ao: the ray-traced scene's structure, BSP %d: its render mesh kept", (int)bsp_index);
			return;
		}
		world_rt_structure_render();
		if (world_rt.structure)
			return;
	}
	/* (its collision mesh, made before) */
	if (world_rt.bsps[bsp_index].collision)
	{
		world_rt.structure = world_rt.bsps[bsp_index].collision;
		platform_log("world ao: the ray-traced scene's structure, BSP %d: its mesh kept", (int)bsp_index);
		return;
	}
	count = world_rt_source_structure(bsp_index, NULL, 0);
	if (count > WORLD_RT_MESH_TRIANGLES || !world_rt_room(count))
		return;
	count = world_rt_source_structure(bsp_index, world_rt.triangles, count);
	world_rt.structure = world_rt.bsps[bsp_index].collision = world_rt_mesh_send(count);
	world_rt.collision_count = count;
	platform_log("world ao: the ray-traced scene's structure, BSP %d: %ld triangles", (int)bsp_index, count);
}

/* ---------- the meshes as drawn */

/* a map's or an image's texture slot (0: none, or none is left); critical
(alpha cutouts like tree leaves) may use the final 32 reserved slots so
multi-BSP lightmaps/detail/eval maps can never starve cutout alpha masks */
static unsigned int world_rt_slot_ex(struct world_rt_source_map const *map, unsigned int image, int critical)
{
	long index, limit = critical ? WORLD_RT_GUEST_TEXTURES : (WORLD_RT_GUEST_TEXTURES - 32);

	if ((!map || map->bitmap == -1) && !image)
		return 0;
	if (!world_rt.slots)
	{
		world_rt.slots = calloc(WORLD_RT_GUEST_TEXTURES, sizeof(*world_rt.slots));
		if (!world_rt.slots)
			return 0;
		world_rt.slot_count = 1;
	}
	for (index = 1; index < world_rt.slot_count; index++)
	{
		struct world_rt_slot const *slot = &world_rt.slots[index];

		if (image ? slot->image == image && !slot->gone :
			!slot->cube && slot->map.bitmap == map->bitmap && slot->map.index == map->index)
			return (unsigned int)index;
	}
	if (world_rt.slot_count >= limit)
		return 0;
	memset(&world_rt.slots[index], 0, sizeof(world_rt.slots[index]));
	world_rt.slots[index].map.bitmap = -1;
	if (image)
		world_rt.slots[index].image = image;
	else
		world_rt.slots[index].map = *map;
	world_rt.slot_count++;
	world_rt.textures_dirty = 1;
	return (unsigned int)index;
}

static unsigned int world_rt_slot(struct world_rt_source_map const *map, unsigned int image)
{
	return world_rt_slot_ex(map, image, 0);
}

/* the textures' slots whose headers changed (or were never sent) sent, each
frame: a map's texture as the renderer has it now (loaded once asked for:
world_rt_source_texture; once found loaded, its header holds until the
texture cache lets a texture go, world_rt_source_texture_evictions, and it
is found again only then), an image's as its serial changes, and an
image's slot emptied as the image is deleted (its pixels are freed a few
frames later: the renderer reads a slot's texture every frame, so it must
be told before then) */
static void world_rt_lightmap_sizes(void);

static void world_rt_textures_frame(void)
{
	struct world_rt_texture changed[WORLD_RT_GUEST_TEXTURES];
	unsigned long count = 0, evictions = world_rt_source_texture_evictions();
	int evicted = evictions != world_rt.texture_evictions, eager_now = 0;
	int any_unresolved = 0;
	long index;

	world_rt.texture_evictions = evictions;
	if (!evicted && !world_rt.textures_dirty)
	{
		if (world_rt.lightmap_sizes_pending)
			world_rt_lightmap_sizes();
		return;
	}
	for (index = 1; world_rt.slots && index < world_rt.slot_count; index++)
	{
		struct world_rt_slot *slot = &world_rt.slots[index];
		void const *header;
		unsigned long serial;

		if (slot->gone || (!slot->image && slot->sent && slot->header && !evicted))
			continue;
		if (slot->image)
			header = NULL;
		else if (slot->cube)
			header = world_rt_source_cube_texture(&slot->map);
		else if (slot->alpha && !slot->header && !slot->tried)
		{
			/* Always load alpha maps synchronously so host OMM builds run before
			the mesh's first BLAS build (avoids double-building BSP BLAS). */
			slot->tried = 1;
			header = world_rt_source_texture_now(&slot->map);
		}
		else if (slot->eager && !slot->header && !slot->tried)
		{
			/* Under the loading screen preload all eager glow/model textures;
			during live play (e.g. mid-level BSP switch) budget blocking loads
			so a BSP switch does not stall on dozens of synchronous reads. */
			if (world_rt.preloading || eager_now < 4)
			{
				slot->tried = 1;
				eager_now++;
				header = world_rt_source_texture_now(&slot->map);
			}
			else
				header = world_rt_source_texture(&slot->map);
		}
		else
			header = world_rt_source_texture(&slot->map);
		serial = slot->image ? world_rt_source_image(slot->image) : 0;
		if (slot->sent && header == slot->header && serial == slot->serial)
		{
			if (!slot->gone && (slot->image || !slot->header))
				any_unresolved = 1;
			continue;
		}
		slot->sent = 1;
		slot->header = header;
		slot->serial = serial;
		changed[count].slot = (unsigned long)index;
		changed[count].header = header;
		/* (none: the slot emptied) */
		changed[count].image = serial ? slot->image : 0;
		if (slot->image && !serial)
			slot->gone = 1;
		if (!slot->gone && (slot->image || !slot->header))
			any_unresolved = 1;
		count++;
	}
	world_rt.textures_dirty = any_unresolved;
	if (count)
		halo_world_rt_textures(changed, count);
	if (world_rt.lightmap_sizes_pending)
		world_rt_lightmap_sizes();
}

/* flush newly added alpha-tested texture slots after the object loop so newly
spawned meshes deliver their alpha cutout map on Frame N before the host's
first BLAS build (avoiding a throwaway non-OMM BLAS + destroy + rebuild on
Frame N+1) */
static void world_rt_alpha_textures_flush(void)
{
	struct world_rt_texture changed[WORLD_RT_GUEST_TEXTURES];
	unsigned long count = 0;
	long index;

	if (!world_rt.alpha_flush_pending || !world_rt.slots)
		return;
	world_rt.alpha_flush_pending = 0;
	for (index = 1; index < world_rt.slot_count; index++)
	{
		struct world_rt_slot *slot = &world_rt.slots[index];
		void const *header;

		if (slot->gone || slot->image || slot->cube || !slot->alpha || slot->header || slot->tried)
			continue;
		slot->tried = 1;
		header = world_rt_source_texture_now(&slot->map);
		if (slot->sent && header == slot->header && slot->serial == 0)
			continue;
		slot->sent = 1;
		slot->header = header;
		slot->serial = 0;
		changed[count].slot = (unsigned long)index;
		changed[count].header = header;
		changed[count].image = 0;
		count++;
	}
	if (count)
		halo_world_rt_textures(changed, count);
}

/* (world_rt_textures_frame) with the ray-traced lighting, the lightmap
pages' sizes the renderer has not had (#1699; xgpu_stream.h's WORLD_AO_MESH
_TEXTURE_FACTS): each material's lightmap slot's, from its bitmap tag, once a
map; their texels are never loaded with the pass on, so their headers never
come (the live bake sizes its store by Bungie's lightmap density) */
static void world_rt_lightmap_sizes(void)
{
	unsigned int pairs[WORLD_RT_GUEST_TEXTURES][2];
	unsigned long count = 0;
	long index;

	if (!world_rt.lightmap_sizes_pending || !lt_lights_pass_on())
		return;
	world_rt.lightmap_sizes_pending = 0;
	for (index = 1; world_rt.slots && index < world_rt.slot_count; index++)
	{
		struct world_rt_slot *slot = &world_rt.slots[index];
		unsigned long size;

		if (!slot->lightmap || slot->size_sent || slot->cube || slot->image)
			continue;
		slot->size_sent = 1;
		size = world_rt_source_lightmap_size(&slot->map);
		if (!size)
			continue;
		pairs[count][0] = (unsigned int)index;
		pairs[count][1] = (unsigned int)size;
		count++;
	}
	if (count)
		halo_world_rt_facts(WORLD_RT_FACTS_TEXTURES, &pairs[0][0], count);
}

unsigned int world_rt_gel_slot(long bitmap_group)
{
	long index;

	if (bitmap_group == -1)
		return 0;
	if (!world_rt.slots)
	{
		world_rt.slots = calloc(WORLD_RT_GUEST_TEXTURES, sizeof(*world_rt.slots));
		if (!world_rt.slots)
			return 0;
		world_rt.slot_count = 1;
	}
	for (index = 1; index < world_rt.slot_count; index++)
	{
		if (world_rt.slots[index].cube && world_rt.slots[index].map.bitmap == bitmap_group)
			return (unsigned int)index;
	}
	if (world_rt.slot_count >= WORLD_RT_GUEST_TEXTURES)
		return 0;
	memset(&world_rt.slots[index], 0, sizeof(world_rt.slots[index]));
	world_rt.slots[index].map.bitmap = bitmap_group;
	world_rt.slots[index].map.index = 0;
	world_rt.slots[index].cube = 1;
	world_rt.slot_count++;
	world_rt.textures_dirty = 1;
	/* (its header sent now, before the light list that names it) */
	world_rt_textures_frame();
	return (unsigned int)index;
}

/* the engine's one material evaluation of a material just made (index
the map's), its maps' textures' slots its own, kept to send
(world_rt_material_evals_frame); none where its shader has none yet */
static void world_rt_material_eval_made(long index, struct world_rt_source_material const *source)
{
	struct world_rt_source_eval eval;
	int map;

	if (!world_rt.eval_shaders)
	{
		world_rt.eval_shaders = malloc(sizeof(*world_rt.eval_shaders) * WORLD_RT_MATERIALS);
		world_rt.eval_find_hash = calloc(WORLD_RT_EVAL_FIND_BUCKETS, sizeof(*world_rt.eval_find_hash));
		world_rt.evals = malloc(sizeof(*world_rt.evals) * WORLD_RT_MATERIALS);
		world_rt.eval_frames = malloc(sizeof(*world_rt.eval_frames) * WORLD_RT_MATERIALS);
		world_rt.eval_sent_frames = malloc(sizeof(*world_rt.eval_sent_frames) * WORLD_RT_MATERIALS);
		world_rt.eval_active = malloc(sizeof(*world_rt.eval_active) * WORLD_RT_MATERIALS);
		if (!world_rt.eval_shaders || !world_rt.evals || !world_rt.eval_frames ||
			!world_rt.eval_sent_frames || !world_rt.eval_active)
		{
			free(world_rt.eval_shaders);
			free(world_rt.eval_find_hash);
			free(world_rt.evals);
			free(world_rt.eval_frames);
			free(world_rt.eval_sent_frames);
			free(world_rt.eval_active);
			world_rt.eval_shaders = NULL;
			world_rt.eval_find_hash = NULL;
			world_rt.evals = NULL;
			world_rt.eval_frames = NULL;
			world_rt.eval_sent_frames = NULL;
			world_rt.eval_active = NULL;
			return;
		}
		for (map = 0; map < WORLD_RT_MATERIALS; map++)
			world_rt.eval_shaders[map] = -1;
		world_rt.eval_count = 0;
		world_rt.eval_active_count = 0;
		world_rt.eval_sent_count = 0;
		world_rt.eval_frame_sent = 0;
		world_rt.eval_last_material_count = -1;
		/* (the map's first: the names of the map before forgotten) */
		lt2_material_names_forget();
	}
	if (index < 0 || index >= WORLD_RT_MATERIALS || world_rt.eval_count >= WORLD_RT_MATERIALS)
	{
		if (source->kind == 3 /* _world_rt_shader_type_environment */ && !source->as_model)
			world_rt.bsp_eval_failed = 1;
		return;
	}
	if (!world_rt_source_material_eval(source->shader, source->permutation, source->as_model, &eval))
	{
		if (source->kind == 3 /* _world_rt_shader_type_environment */ && !source->as_model)
			world_rt.bsp_eval_failed = 1;
		/* (named all the same: a glow's material, a transparent shader's
		with no evaluation, is the material table's too, its emission_scale
		read by the bake's and the objects' glows) */
		lt2_material_named(index, source->shader);
		return;
	}
	eval.record.index = (unsigned int)index;
	/* (the cube map's, XGPU_WORLD_RT_EVAL_MAP_CUBE: a cube's slot, as a
	gel's) */
	for (map = 0; map < WORLD_RT_EVAL_MAPS; map++)
	{
		unsigned int slot = eval.maps[map].bitmap == -1 ? 0 : map == 6 ? world_rt_gel_slot(eval.maps[map].bitmap) :
			world_rt_slot(&eval.maps[map], 0);

		eval.record.slots[map] = slot;
		if (slot && world_rt.slots)
		{
			if (((eval.record.class_bits & 15u) == 2u /* XGPU_WORLD_RT_EVAL_CLASS_MODEL */ && map < 3) ||
				((eval.record.class_bits & (1u << 12) /* XGPU_WORLD_RT_EVAL_BIT_SELF_ILLUMINATION */) && map < 6))
				world_rt.slots[slot].eager = 1;
		}
	}
	world_rt.evals[world_rt.eval_count++] = eval.record;
	world_rt.eval_shaders[index] = source->shader;
	if (world_rt.eval_active && world_rt.eval_active_count < WORLD_RT_MATERIALS &&
		((eval.record.class_bits & 15u) == 1u || (eval.record.class_bits & (1u << 20)) != 0u))
		world_rt.eval_active[world_rt.eval_active_count++] = index;
	if (world_rt.eval_find_hash)
	{
		void const *shader_addr = world_rt_source_shader_address(source->shader);

		if (shader_addr)
		{
			unsigned int slot = (unsigned int)((((uintptr_t)shader_addr >> 4) ^
				((uintptr_t)(unsigned short)source->permutation << 17) ^
				((uintptr_t)(source->as_model ? 1u : 0u) << 31)) * 2654435761u) &
				(WORLD_RT_EVAL_FIND_BUCKETS - 1u);
			unsigned int step;

			for (step = 0; step < WORLD_RT_EVAL_FIND_BUCKETS; step++)
			{
				struct world_rt_eval_find_entry *entry = &world_rt.eval_find_hash[slot];

				if (!entry->shader)
				{
					entry->shader = shader_addr;
					entry->permutation = source->permutation;
					entry->as_model = source->as_model;
					entry->material = (unsigned long)index + 1;
					break;
				}
				if (entry->shader == shader_addr && entry->permutation == source->permutation &&
					entry->as_model == source->as_model)
				{
					/* Preserve lowest index matching the original linear scan */
					if ((unsigned long)index + 1 < entry->material)
						entry->material = (unsigned long)index + 1;
					break;
				}
				slot = (slot + 1u) & (WORLD_RT_EVAL_FIND_BUCKETS - 1u);
			}
		}
	}
	lt2_material_named(index, source->shader);
	if (!world_rt.eval_model)
		world_rt.eval_model = calloc(WORLD_RT_MATERIALS, 1);
	if (world_rt.eval_model)
		world_rt.eval_model[index] = (eval.record.class_bits & 15u) == 2u /* XGPU_WORLD_RT_EVAL_CLASS_MODEL */;
}

/* the material pass (~/dev/rt2-material-pass.md, M1b): on with the
ray-traced lighting's pass where the scene has evaluated materials */
int world_rt_material_pass_on(void)
{
	return world_rt.eval_shaders && lt_lights_pass_on();
}

/* whether the single-walk world_ao pre-pass can skip the classic
structure_render_lightmaps() BSP walk entirely: on when the material pass
replaces lightmaps (xgpu_vulkan_stream.c's material_replacing()), no check or
override env disables replacement, every BSP environment shader evaluated,
and the single-walk pre-pass is active */
int world_rt_skip_prepass_lightmaps(void)
{
	static int env_allowed = -1;

	if (!world_rt_material_pass_on() || world_rt.bsp_eval_failed)
		return 0;
	if (env_allowed < 0)
	{
		char const *check = getenv("HALO_LT_MATERIAL_CHECK");
		char const *replace = getenv("HALO_LT_MATERIAL_REPLACE");
		char const *lights = getenv("HALO_LT_LIGHTS");
		char const *fast = getenv("HALO_PT_FAST_PATH");
		char const *skip = getenv("HALO_LT2_SKIP_CLASSIC_PASSES");
		char const *send = getenv("HALO_LT_SEND_COMPOSED");

		env_allowed = !(check && atoi(check) == 1) &&
			!(replace && *replace && atoi(replace) == 0) &&
			!(lights && *lights) &&
			!(fast && *fast && atoi(fast) == 0) &&
			!(skip && *skip && atoi(skip) == 0) &&
			!(send && atoi(send) == 1);
	}
	if (!env_allowed)
		return 0;
#ifndef HARNESS_H
	return world_ao_prepass_walked() != 0;
#else
	return 0;
#endif
}

static long world_rt_material(struct world_rt_source_material const *source, struct world_rt_source_map const *lightmap,
	struct world_rt_material *made, int *new_one);
static void world_rt_textures_frame(void);

/* the evaluations made since last sent, sent now, their maps' textures'
slots before them. A draw names its material only once the renderer has
its record (the backend reads the material's class and maps at the draw),
so a material made in the middle of a frame (a shader first drawn then: a
stream's first frame has many) is sent before the draw that names it, not
with the next frame's */
static void world_rt_material_evals_send(void)
{
	if (!world_rt.eval_shaders)
		return;
	lt2_material_names_send();
	if (!world_rt.eval_count)
		return;
	world_rt_textures_frame();
	halo_world_rt_material_evals(world_rt.evals, (unsigned long)world_rt.eval_count);
	world_rt.eval_count = 0;
}

static unsigned long world_rt_material_found(void const *shader, short permutation, int as_model);

/* a draw's material for the material pass: the first evaluated material of
its shader (its definition's address) and permutation, plus one; made now
where there is none (a shader drawn that none of the scene's meshes has:
another region permutation's or level of detail's, its evaluation sent at
once, before the draw naming it; its record never a hit's); 0 where the
shader has no evaluation (its class not one the evaluation has: none tried
again this map, world_rt.unevaluated). as_model: an environment shader
drawn on a model (rasterizer_xbox_models.c's one-pass draw), its own
material */
static unsigned long world_rt_material_find(void const *shader, short permutation, int as_model)
{
	unsigned long material = world_rt_material_found(shader, permutation, as_model);

	/* (its record, and any other not sent yet, before the draw naming it) */
	if (material)
		world_rt_material_evals_send();
	return material;
}

static unsigned long world_rt_material_found(void const *shader, short permutation, int as_model)
{
	struct world_rt_source_material source;
	struct world_rt_source_map none;
	struct world_rt_material made;
	long index, shader_index;
	int new_one, tried;

	if (!world_rt.eval_shaders || !shader)
		return 0;
	if (world_rt.eval_find_hash)
	{
		unsigned int slot = (unsigned int)((((uintptr_t)shader >> 4) ^
			((uintptr_t)(unsigned short)permutation << 17) ^
			((uintptr_t)(as_model ? 1u : 0u) << 31)) * 2654435761u) &
			(WORLD_RT_EVAL_FIND_BUCKETS - 1u);
		unsigned int step;

		for (step = 0; step < WORLD_RT_EVAL_FIND_BUCKETS; step++)
		{
			struct world_rt_eval_find_entry const *entry = &world_rt.eval_find_hash[slot];

			if (!entry->shader)
				break;
			if (entry->shader == shader && entry->permutation == permutation &&
				entry->as_model == as_model)
				return entry->material;
			slot = (slot + 1u) & (WORLD_RT_EVAL_FIND_BUCKETS - 1u);
		}
	}
	else
	{
		for (index = 0; index < world_rt.material_count && index < WORLD_RT_MATERIALS; index++)
		{
			if (world_rt.eval_shaders[index] != -1 && world_rt.materials[index].permutation == permutation &&
				world_rt.materials[index].as_model == as_model &&
				world_rt_source_shader_address(world_rt.eval_shaders[index]) == shader)
				return (unsigned long)index + 1;
		}
	}
	for (tried = 0; tried < world_rt.unevaluated_count; tried++)
	{
		if (world_rt.unevaluated[tried].shader == shader && world_rt.unevaluated[tried].permutation == permutation &&
			world_rt.unevaluated[tried].as_model == as_model)
			return 0;
	}
	shader_index = world_rt_source_shader_index(shader);
	index = -1;
	if (shader_index != -1)
	{
		world_rt_source_material_of_shader(shader_index, &source);
		source.permutation = permutation;
		source.as_model = (short)as_model;
		memset(&none, 0, sizeof(none));
		none.bitmap = -1;
		index = world_rt_material(&source, &none, &made, &new_one);
	}
	if (index >= 0 && index < WORLD_RT_MATERIALS && world_rt.eval_shaders[index] != -1)
		return (unsigned long)index + 1;
	if (world_rt.unevaluated_count < WORLD_RT_UNEVALUATED)
	{
		/* (named once a map: the draws the material pass leaves to their
		twins) */
		platform_log("material pass: no material for shader %s (type %d), permutation %d%s: its draws keep their "
			"twins", shader_index != -1 ? world_rt_source_name(shader_index) : "(not a loaded shader)",
			shader_index != -1 ? world_rt_source_shader_type(shader_index) : -1, (int)permutation,
			as_model ? ", drawn on a model" : "");
		world_rt.unevaluated[world_rt.unevaluated_count].shader = shader;
		world_rt.unevaluated[world_rt.unevaluated_count].permutation = permutation;
		world_rt.unevaluated[world_rt.unevaluated_count].as_model = as_model;
		world_rt.unevaluated_count++;
	}
	return 0;
}

unsigned long world_rt_material_of(void const *shader, short permutation)
{
	return world_rt_material_find(shader, permutation, 0);
}

unsigned long world_rt_material_of_model(void const *shader, short permutation)
{
	return world_rt_material_find(shader, permutation, 1);
}

/* a draw's shader (its definition's address) as its tag's index (NONE
none), which a map's preparation's record keeps (d3d8_device.c's
draw_inputs: an address is not the same in another run). Each one found
kept by its address (a table probed from the address's slot), and checked
again as it is taken: one an earlier map left is found again in its
place. Every model's draw names its shader, whatever the setting: a search
of the tags only the first time */
#define WORLD_RT_SHADERS_FOUND 2048
#define WORLD_RT_SHADERS_PROBED 16

long world_rt_material_shader(void const *shader)
{
	static struct
	{
		void const *shader;
		long tag;
	} found[WORLD_RT_SHADERS_FOUND];
	unsigned long home, slot, step, free_slot = WORLD_RT_SHADERS_FOUND;

	if (!shader)
		return -1;
	home = (unsigned long)(((uintptr_t)shader >> 4) * 2654435761u) % WORLD_RT_SHADERS_FOUND;
	for (step = 0; step < WORLD_RT_SHADERS_PROBED; step++)
	{
		slot = (home + step) % WORLD_RT_SHADERS_FOUND;
		if (found[slot].shader && world_rt_source_shader_address(found[slot].tag) == found[slot].shader)
		{
			if (found[slot].shader == shader)
				return found[slot].tag;
		}
		else if (free_slot == WORLD_RT_SHADERS_FOUND)
		{
			free_slot = slot;
		}
	}
	slot = free_slot != WORLD_RT_SHADERS_FOUND ? free_slot : home;
	found[slot].shader = shader;
	found[slot].tag = world_rt_source_shader_index(shader);
	if (found[slot].tag == -1)
		found[slot].shader = NULL;
	return found[slot].tag;
}

/* ...and a draw's material for the material pass, by its shader's tag
index (world_rt_material_shader's), its permutation and whether it is an
environment shader drawn on a model: world_rt_material_of's (or _of_model's),
0 none, and none where the pass is off (d3d8_device.c, as a draw names its
material and as a record plays) */
unsigned long world_rt_material_named(long shader, short permutation, int as_model)
{
	void const *address;

	if (shader == -1 || !world_rt_material_pass_on())
		return 0;
	address = world_rt_source_shader_address(shader);
	return address ? world_rt_material_find(address, permutation, as_model) : 0;
}

#if defined(HALO_GUEST) && !defined(HARNESS_H)
struct world_rt_material_eval_ctx
{
	double game_time;
};

static void world_rt_material_eval_worker(void *context, long begin, long end, int worker_index)
{
	struct world_rt_material_eval_ctx const *ctx = (struct world_rt_material_eval_ctx const *)context;
	long pos;

	(void)worker_index;
	for (pos = begin; pos < end; pos++)
	{
		long index = world_rt.eval_active[pos];

		if (world_rt.eval_shaders[index] == -1)
		{
			world_rt.eval_valid[pos] = 0;
			continue;
		}
		world_rt.eval_tmp[pos].index = (unsigned int)index;
		world_rt.eval_valid[pos] = (unsigned char)(world_rt_source_material_frame(
			world_rt.eval_shaders[index], ctx->game_time, &world_rt.eval_tmp[pos]) ? 1 : 0);
	}
}
#endif

/* the evaluations made since last sent, and every evaluated material's
animated values at the frame's game time (the draws' own:
world_rt_source_game_time) */
static void world_rt_material_evals_frame(void)
{
	long pos, count = 0;
	long active_count;
	double game_time;

	if (!world_rt.eval_shaders || !world_rt.eval_active)
		return;
	world_rt_material_evals_send();
	active_count = world_rt.eval_active_count;
	game_time = world_rt_source_game_time();
	if (world_rt.eval_frame_sent && world_rt.material_count == world_rt.eval_last_material_count &&
		(active_count == 0 || game_time == world_rt.eval_last_game_time))
		return;
#if defined(HALO_GUEST) && !defined(HARNESS_H)
	if (active_count >= 128 && render_workers_count() > 1)
	{
		if (!world_rt.eval_tmp)
			world_rt.eval_tmp = malloc(sizeof(*world_rt.eval_tmp) * WORLD_RT_MATERIALS);
		if (!world_rt.eval_valid)
			world_rt.eval_valid = malloc(WORLD_RT_MATERIALS);
		if (world_rt.eval_tmp && world_rt.eval_valid)
		{
			struct world_rt_material_eval_ctx ctx;

			ctx.game_time = game_time;
			render_workers_parallel_for(active_count, 32, world_rt_material_eval_worker, &ctx);
			for (pos = 0; pos < active_count; pos++)
			{
				if (world_rt.eval_valid[pos])
					world_rt.eval_frames[count++] = world_rt.eval_tmp[pos];
			}
			goto diff_and_send;
		}
	}
#endif
	for (pos = 0; pos < active_count; pos++)
	{
		long index = world_rt.eval_active[pos];

		if (world_rt.eval_shaders[index] == -1)
			continue;
		world_rt.eval_frames[count].index = (unsigned int)index;
		if (world_rt_source_material_frame(world_rt.eval_shaders[index], game_time,
			&world_rt.eval_frames[count]))
			count++;
	}
#if defined(HALO_GUEST) && !defined(HARNESS_H)
diff_and_send:
#endif
	if (world_rt.eval_frame_sent && world_rt.eval_sent_frames && count == world_rt.eval_sent_count &&
		(count == 0 || !memcmp(world_rt.eval_frames, world_rt.eval_sent_frames,
			sizeof(*world_rt.eval_frames) * (size_t)count)))
	{
		world_rt.eval_last_game_time = game_time;
		world_rt.eval_last_material_count = world_rt.material_count;
		return;
	}
	halo_world_rt_material_frame(world_rt.eval_frames, (unsigned long)count);
	if (world_rt.eval_sent_frames && count > 0)
		memcpy(world_rt.eval_sent_frames, world_rt.eval_frames, sizeof(*world_rt.eval_frames) * (size_t)count);
	world_rt.eval_sent_count = count;
	world_rt.eval_frame_sent = 1;
	world_rt.eval_last_game_time = game_time;
	world_rt.eval_last_material_count = world_rt.material_count;
}

/* a mesh's material's index among the map's (made the first time: its
record into *made, *new set; -1 none is left) */
static long world_rt_material(struct world_rt_source_material const *source, struct world_rt_source_map const *lightmap,
	struct world_rt_material *made, int *new_one)
{
	struct world_rt_material_key key;
	long index;

	*new_one = 0;
	memset(&key, 0, sizeof(key));
	key.shader = source->shader;
	key.lightmap = *lightmap;
	key.alpha_scale[0] = source->alpha_scale[0];
	key.alpha_scale[1] = source->alpha_scale[1];
	key.permutation = source->permutation;
	key.as_model = source->as_model;
	if (!world_rt.materials)
	{
		world_rt.materials = malloc(sizeof(*world_rt.materials) * WORLD_RT_MATERIALS);
		if (!world_rt.materials)
			return -1;
	}
	for (index = 0; index < world_rt.material_count; index++)
	{
		if (!memcmp(&world_rt.materials[index], &key, sizeof(key)))
			return index;
	}
	if (world_rt.material_count >= WORLD_RT_MATERIALS)
		return -1;
	world_rt.materials[index] = key;
	world_rt.material_count++;
	memset(made, 0, sizeof(*made));
	made->index = (unsigned int)index;
	made->kind = (unsigned int)source->kind;
	made->flags = (unsigned int)source->flags;
	made->alpha_cutoff = source->alpha_cutoff;
	made->alpha_map = source->alpha_map >= 0 && source->alpha_map < WORLD_RT_MAPS ?
		world_rt_slot_ex(&source->maps[source->alpha_map], 0, 1) : 0;
	if (made->alpha_map && world_rt.slots)
	{
		world_rt.slots[made->alpha_map].alpha = 1;
		world_rt.alpha_flush_pending = 1;
		world_rt.textures_dirty = 1;
	}
	made->alpha_scale[0] = source->alpha_scale[0];
	made->alpha_scale[1] = source->alpha_scale[1];
	made->base_map = world_rt_slot(&source->maps[WORLD_RT_MAP_BASE], 0);
	made->detail_map = world_rt_slot(&source->maps[WORLD_RT_MAP_DETAIL], 0);
	made->detail_scale = source->detail_scale;
	made->multipurpose_map = world_rt_slot(&source->maps[WORLD_RT_MAP_MULTIPURPOSE], 0);
	made->bump_map = world_rt_slot(&source->maps[WORLD_RT_MAP_BUMP], 0);
	made->normal_map = world_rt_slot(NULL, source->normal_image);
	made->orm_map = world_rt_slot(NULL, source->orm_image);
	made->lightmap = world_rt_slot(lightmap, 0);
	if (made->lightmap && world_rt.slots)
	{
		world_rt.slots[made->lightmap].lightmap = 1;
		world_rt.lightmap_sizes_pending = 1;
	}
	/* (a traced transparent one's word its transmission: xgpu_stream.h's
	XGPU_WORLD_RT_TRANSMISSION_*; it has no self-illumination) */
	made->self_illumination = (source->flags & WORLD_RT_MATERIAL_TRANSPARENT) && source->transmission ?
		source->transmission : source->self_illumination;
	world_rt_material_eval_made(index, source);
	*new_one = 1;
	return index;
}

/* (zero-copy handoff threshold: blobs at or above 64 KB allocate directly
through the command stream's aside allocator and transfer ownership without
copying into the 32 MB ring) */
#define WORLD_RT_OWNED_THRESHOLD (64UL * 1024UL)

static void world_rt_mesh_discard(unsigned char *owned)
{
#ifndef HARNESS_H
	if (owned)
		halo_world_ao_mesh_indexed_owned(0, owned, 0);
#else
	(void)owned;
#endif
}

static void world_rt_mesh_submit(unsigned long id, unsigned char *owned, unsigned long size)
{
#ifndef HARNESS_H
	if (owned)
	{
		halo_world_ao_mesh_indexed_owned(id, owned, size);
		return;
	}
#else
	(void)owned;
#endif
	halo_world_rt_mesh(id, world_rt.blob, size);
}

/* a mesh as drawn laid out as the renderer takes it (into an owned aside
buffer when owned_out is non-NULL and size >= WORLD_RT_OWNED_THRESHOLD, else
world_rt.blob), its materials the map's; when node_from_bind is non-NULL,
appends a versioned struct world_rt_rigid_ext carrying the exact row-major
3x4 bind-to-node transform used for the rigid split; its size (0: none, no room) */
static unsigned long world_rt_blob_build_ex(struct world_rt_source_mesh const *mesh, unsigned char **owned_out,
	float const (*node_from_bind)[4])
{
	unsigned long size, corners_at, vertices_at, materials_at, made_at, ext_size, out_size;
	struct world_rt_mesh_header *header;
	unsigned short *triangle_materials;
	struct world_rt_material *made;
	unsigned char *buffer = NULL;
	unsigned char *owned = NULL;
	long *indices = NULL, index;
	long count = 0;

	if (owned_out)
		*owned_out = NULL;
	if (mesh->vertex_count <= 0 || mesh->triangle_count <= 0)
		return 0;
	ext_size = node_from_bind ? (unsigned long)sizeof(struct world_rt_rigid_ext) : 0UL;
	corners_at = sizeof(*header) + (unsigned long)mesh->vertex_count * 12;
	vertices_at = corners_at + (unsigned long)mesh->triangle_count * 12;
	materials_at = vertices_at + (unsigned long)mesh->vertex_count * sizeof(struct world_rt_vertex);
	made_at = materials_at + (((unsigned long)mesh->triangle_count * 2 + 3) & ~3UL);
	size = made_at + (unsigned long)mesh->material_count * sizeof(struct world_rt_material) + ext_size;
#ifndef HARNESS_H
	if (owned_out && size >= WORLD_RT_OWNED_THRESHOLD)
	{
		owned = halo_world_ao_mesh_alloc(size);
		if (owned)
			buffer = owned;
	}
#endif
	if (!buffer)
	{
		if (size > world_rt.blob_capacity)
		{
			unsigned char *grown = realloc(world_rt.blob, size);

			if (!grown)
				return 0;
			world_rt.blob = grown;
			world_rt.blob_capacity = size;
		}
		buffer = world_rt.blob;
	}
	indices = malloc(sizeof(*indices) * (size_t)(mesh->material_count > 0 ? mesh->material_count : 1));
	if (!indices)
	{
		world_rt_mesh_discard(owned);
		return 0;
	}
	memset(buffer, 0, size);
	header = (struct world_rt_mesh_header *)buffer;
	triangle_materials = (unsigned short *)(buffer + materials_at);
	made = (struct world_rt_material *)(buffer + made_at);
	/* its materials the map's, those new to it carried */
	for (index = 0; index < mesh->material_count; index++)
	{
		struct world_rt_source_map const *lightmap = &mesh->materials[index].maps[WORLD_RT_MAP_LIGHTMAP];
		int new_one;

		indices[index] = world_rt_material(&mesh->materials[index], lightmap, &made[count], &new_one);
		count += new_one;
	}
	for (index = 0; index < mesh->vertex_count; index++)
	{
		struct world_rt_source_vertex const *in = &mesh->vertices[index];
		struct world_rt_vertex *out = (struct world_rt_vertex *)(buffer + vertices_at) + index;
		float cross[3];

		memcpy(buffer + sizeof(*header) + index * 12, in->position, 12);
		out->uv[0] = in->uv[0];
		out->uv[1] = in->uv[1];
		out->normal = (unsigned int)world_rt_octahedral(in->normal);
		out->tangent = (unsigned int)world_rt_octahedral(in->tangent);
		out->lightmap_uv = ((unsigned int)(unsigned short)in->lightmap_uv[0]) |
			((unsigned int)(unsigned short)in->lightmap_uv[1] << 16);
		cross[0] = in->normal[1] * in->tangent[2] - in->normal[2] * in->tangent[1];
		cross[1] = in->normal[2] * in->tangent[0] - in->normal[0] * in->tangent[2];
		cross[2] = in->normal[0] * in->tangent[1] - in->normal[1] * in->tangent[0];
		out->flags = cross[0] * in->binormal[0] + cross[1] * in->binormal[1] + cross[2] * in->binormal[2] < 0.0f ? 1u : 0u;
		out->flags |= world_rt_incident_bits(in->incident);
	}
	for (index = 0; index < mesh->triangle_count; index++)
	{
		unsigned int corners[3];
		long material = mesh->triangle_materials[index] < mesh->material_count ?
			indices[mesh->triangle_materials[index]] : -1;
		int corner;

		for (corner = 0; corner < 3; corner++)
			corners[corner] = (unsigned int)mesh->triangles[index][corner];
		memcpy(buffer + corners_at + index * 12, corners, 12);
		/* (none left: the map's first, which the cutoff then tests) */
		triangle_materials[index] = (unsigned short)(material >= 0 ? material : 0);
	}
	free(indices);
	header->vertex_count = (unsigned int)mesh->vertex_count;
	header->triangle_count = (unsigned int)mesh->triangle_count;
	header->opaque_count = (unsigned int)mesh->opaque_count;
	header->material_count = (unsigned int)count;
	out_size = made_at + (unsigned long)count * sizeof(struct world_rt_material);
	if (node_from_bind)
	{
		struct world_rt_rigid_ext ext;
		int row;

		memset(&ext, 0, sizeof(ext));
		ext.magic = WORLD_RT_RIGID_EXT_MAGIC;
		ext.version = WORLD_RT_RIGID_EXT_VERSION;
		ext.byte_length = (unsigned int)sizeof(ext);
		ext.flags = WORLD_RT_RIGID_EXT_HAS_NODE_FROM_BIND;
		for (row = 0; row < 3; row++)
		{
			ext.node_from_bind[row * 4 + 0] = node_from_bind[row][0];
			ext.node_from_bind[row * 4 + 1] = node_from_bind[row][1];
			ext.node_from_bind[row * 4 + 2] = node_from_bind[row][2];
			ext.node_from_bind[row * 4 + 3] = node_from_bind[row][3];
		}
		memcpy(buffer + out_size, &ext, sizeof(ext));
		out_size += (unsigned long)sizeof(ext);
	}
	if (owned_out)
		*owned_out = owned;
	/* (the new materials alone: the size less the rest) */
	return out_size;
}

static unsigned long world_rt_blob_build(struct world_rt_source_mesh const *mesh, unsigned char **owned_out)
{
	return world_rt_blob_build_ex(mesh, owned_out, NULL);
}

static unsigned long world_rt_blob(struct world_rt_source_mesh const *mesh)
{
	return world_rt_blob_build(mesh, NULL);
}

/* a source mesh's arrays for its counts (FALSE: no room); and let go of */
static int world_rt_source_mesh_make(struct world_rt_source_mesh *mesh)
{
	mesh->vertices = malloc(sizeof(*mesh->vertices) * (size_t)mesh->vertex_count);
	mesh->triangles = malloc(sizeof(*mesh->triangles) * (size_t)mesh->triangle_count);
	mesh->triangle_materials = malloc(sizeof(*mesh->triangle_materials) * (size_t)mesh->triangle_count);
	mesh->materials = malloc(sizeof(*mesh->materials) * (size_t)(mesh->material_count > 0 ? mesh->material_count : 1));
	mesh->parts = mesh->part_count > 0 ? calloc((size_t)mesh->part_count, sizeof(*mesh->parts)) : NULL;
	return mesh->vertices && mesh->triangles && mesh->triangle_materials && mesh->materials &&
		(mesh->part_count <= 0 || mesh->parts != NULL);
}

static void world_rt_source_mesh_free(struct world_rt_source_mesh *mesh)
{
	free(mesh->vertices);
	free(mesh->triangles);
	free(mesh->triangle_materials);
	free(mesh->materials);
	free(mesh->parts);
	memset(mesh, 0, sizeof(*mesh));
}

/* (as drawn) a BSP's breakable panes' meshes (the glass a shot breaks), as
its render mesh is made: each pane's materials a mesh of its own, out of
the structure's (world_rt_source_structure_mesh leaves them out), so the
pane is in the scene while it is whole and leaves it the frame it breaks
(world_rt_panes_add): no ray passes a pane that is gone, nor misses one that
stands. Each is a placement of the structure to lt2's bake (a structure
instance not the lattice's): one that breaks is baked again where it stood */
static void world_rt_panes_render(short bsp_index)
{
	short pane, count = world_rt_source_pane_count(bsp_index), made = 0;
	long triangles = 0;

	world_rt.bsps[bsp_index].pane_count = 0;
	for (pane = 0; pane < count && pane < WORLD_RT_PANES; pane++)
	{
		struct world_rt_source_mesh mesh;
		unsigned char *owned = NULL;
		long expected, got;
		unsigned long size, id;

		world_rt.bsps[bsp_index].panes[pane] = 0;
		memset(&mesh, 0, sizeof(mesh));
		expected = world_rt_source_pane_mesh(bsp_index, pane, &mesh);
		if (expected <= 0 || expected > WORLD_RT_MESH_TRIANGLES || !world_rt_source_mesh_make(&mesh) ||
			!world_rt_render_fits(expected, 0))
		{
			world_rt_source_mesh_free(&mesh);
			continue;
		}
		got = world_rt_source_pane_mesh(bsp_index, pane, &mesh);
		size = got == expected ? world_rt_blob_build(&mesh, &owned) : 0;
		id = size ? world_rt_id_take() : 0;
		if (id)
		{
			world_rt_mesh_submit(id, owned, size);
			world_rt.count_triangles += got;
			world_rt.render_bytes += (unsigned long long)got * WORLD_RT_TRIANGLE_BYTES;
			world_rt.bsps[bsp_index].panes[pane] = id;
			triangles += got;
			made++;
		}
		else
		{
			world_rt_mesh_discard(owned);
		}
		/* (its glass: its shards' meshes', world_rt_shards_add) */
		world_rt.bsps[bsp_index].pane_shaders[pane] = id && mesh.material_count > 0 ? mesh.materials[0].shader : -1;
		world_rt_source_mesh_free(&mesh);
	}
	world_rt.bsps[bsp_index].pane_count = count < WORLD_RT_PANES ? count : WORLD_RT_PANES;
	if (count > 0)
		platform_log("world ao: the ray-traced scene's structure, BSP %d: %d breakable panes, %d traced (%ld triangles)",
			(int)bsp_index, (int)count, (int)made, triangles);
}

static struct world_ao_instance *world_rt_instance_add(long *count, unsigned long mesh, unsigned long owner,
	unsigned int kind);

/* (as drawn) each whole breakable pane of the structure's BSP, an instance
of its mesh where it stands (world_rt_panes_render) */
static void world_rt_panes_add(long *count)
{
	static const float identity[3][4] = { { 1.0f, 0.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f, 0.0f },
		{ 0.0f, 0.0f, 1.0f, 0.0f } };
	short bsp_index = world_rt.bsp_index, pane;

	if (bsp_index < 0 || bsp_index >= WORLD_RT_BSPS || world_rt.structure != world_rt.bsps[bsp_index].render)
		return;
	for (pane = 0; pane < world_rt.bsps[bsp_index].pane_count; pane++)
	{
		struct world_ao_instance *instance;

		if (!world_rt.bsps[bsp_index].panes[pane] || !world_rt_source_pane_whole(pane))
			continue;
		instance = world_rt_instance_add(count, world_rt.bsps[bsp_index].panes[pane], 0, WORLD_RT_STRUCTURE);
		if (instance)
		{
			memcpy(instance->transform, identity, sizeof(identity));
			instance->pad = WORLD_RT_INSTANCE_GLASS;
		}
	}
}

int lt_lights_pass_on(void);

/* whether a breakable pane of the loaded BSP is the ray-traced glass's (its
mesh made, with the ray-traced lighting on), which the game then draws no
raster glass for (structure_render.c) */
int world_rt_pane_traced(short pane)
{
	short bsp_index = world_rt.bsp_index;

	return lt_lights_pass_on() && bsp_index >= 0 && bsp_index < WORLD_RT_BSPS &&
		world_rt.structure == world_rt.bsps[bsp_index].render && pane >= 0 &&
		pane < world_rt.bsps[bsp_index].pane_count && world_rt.bsps[bsp_index].panes[pane] != 0;
}

static void world_rt_unit(float vector[3]);

/* a shard's mesh (world_rt_shards_add): of the pane's glass, with the
sprite its shape (world_rt_source_shard_mesh), made the first time a shard
of that glass and sprite flies (0: none, no room) */
static int world_rt_shard_sprite_same(struct world_rt_shard_sprite const *a, struct world_rt_shard_sprite const *b)
{
	return a->bitmap == b->bitmap && a->bitmap_index == b->bitmap_index && a->bounds[0] == b->bounds[0] &&
		a->bounds[1] == b->bounds[1] && a->bounds[2] == b->bounds[2] && a->bounds[3] == b->bounds[3] &&
		a->registration[0] == b->registration[0] && a->registration[1] == b->registration[1];
}

static unsigned long world_rt_shard_mesh(short bsp_index, short pane, struct world_rt_shard_sprite const *sprite)
{
	long shader = world_rt.bsps[bsp_index].pane_shaders[pane];
	short at, count = world_rt.bsps[bsp_index].shard_mesh_count;
	struct world_rt_source_mesh mesh;
	unsigned long id = 0, size;

	for (at = 0; at < count; at++)
	{
		if (world_rt.bsps[bsp_index].shard_meshes[at].shader == shader &&
			world_rt_shard_sprite_same(&world_rt.bsps[bsp_index].shard_meshes[at].sprite, sprite))
			return world_rt.bsps[bsp_index].shard_meshes[at].mesh;
	}
	if (count >= WORLD_RT_SHARD_MESHES)
		return 0;
	memset(&mesh, 0, sizeof(mesh));
	if (world_rt_source_shard_mesh(bsp_index, pane, sprite, &mesh) > 0 && world_rt_source_mesh_make(&mesh) &&
		world_rt_source_shard_mesh(bsp_index, pane, sprite, &mesh) > 0 && (size = world_rt_blob(&mesh)) != 0 &&
		(id = world_rt_id_take()) != 0)
	{
		halo_world_rt_mesh(id, world_rt.blob, size);
		world_rt.count_triangles += mesh.triangle_count;
		world_rt.render_bytes += (unsigned long long)mesh.triangle_count * WORLD_RT_TRIANGLE_BYTES;
	}
	world_rt_source_mesh_free(&mesh);
	/* (kept, none or not: one that cannot be made is not tried again) */
	world_rt.bsps[bsp_index].shard_meshes[count].shader = shader;
	world_rt.bsps[bsp_index].shard_meshes[count].sprite = *sprite;
	world_rt.bsps[bsp_index].shard_meshes[count].mesh = id;
	world_rt.bsps[bsp_index].shard_mesh_count = count + 1;
	return id;
}

/* (as drawn) the shards of the broken panes flying now: Halo's own (the
particles of a breakable surface's effect, world_rt_source_shards: their
count, sizes, shapes, flight, spin and life the game's), each an instance
of its glass's mesh of its sprite (world_rt_shard_mesh) placed as the game
draws the sprite, an object that moves with the glass bit
(WORLD_RT_INSTANCE_GLASS): lt2's traced glass draws it (its shape the
sprite's alpha), the shadows and reflections pass through it tinted as
through the pane, until the particle dies. Its glass the nearest broken
pane's (the shards fly from their own). The game draws no raster sprite
for them (world_rt_particle_traced) */
static void world_rt_shards_add(long *count)
{
	static struct world_rt_shard shards[WORLD_RT_SHARDS];
	short bsp_index = world_rt.bsp_index, pane, broken[WORLD_RT_PANES];
	float centres[WORLD_RT_PANES][3];
	long shard_count, index, broken_count = 0;

	if (bsp_index < 0 || bsp_index >= WORLD_RT_BSPS || world_rt.structure != world_rt.bsps[bsp_index].render)
		return;
	for (pane = 0; pane < world_rt.bsps[bsp_index].pane_count; pane++)
	{
		if (world_rt.bsps[bsp_index].panes[pane] && world_rt.bsps[bsp_index].pane_shaders[pane] != -1 &&
			!world_rt_source_pane_whole(pane) && world_rt_source_pane_centre(bsp_index, pane, centres[broken_count]))
			broken[broken_count++] = pane;
	}
	if (!broken_count)
		return;
	shard_count = world_rt_source_shards(shards, WORLD_RT_SHARDS);
	for (index = 0; index < shard_count && *count < WORLD_RT_INSTANCES; index++)
	{
		struct world_rt_shard const *shard = &shards[index];
		struct world_ao_instance *instance;
		float n[3], best = -1.0f;
		unsigned long mesh;
		long nearest = 0, at;
		int axis;

		if (!isfinite(shard->position[0] + shard->position[1] + shard->position[2]))
			continue;
		for (at = 0; at < broken_count; at++)
		{
			float d = 0.0f;

			for (axis = 0; axis < 3; axis++)
				d += (shard->position[axis] - centres[at][axis]) * (shard->position[axis] - centres[at][axis]);
			if (best < 0.0f || d < best)
			{
				best = d;
				nearest = at;
			}
		}
		/* (its plane's normal: the sprite's x across its y, unit) */
		n[0] = shard->axes[0][1] * shard->axes[1][2] - shard->axes[0][2] * shard->axes[1][1];
		n[1] = shard->axes[0][2] * shard->axes[1][0] - shard->axes[0][0] * shard->axes[1][2];
		n[2] = shard->axes[0][0] * shard->axes[1][1] - shard->axes[0][1] * shard->axes[1][0];
		if (!(n[0] * n[0] + n[1] * n[1] + n[2] * n[2] > 1.0e-12f))
			continue;
		world_rt_unit(n);
		mesh = world_rt_shard_mesh(bsp_index, broken[nearest], &shard->sprite);
		if (!mesh)
			continue;
		instance = world_rt_instance_add(count, mesh, 0, WORLD_RT_OBJECT);
		if (!instance)
			break;
		instance->pad = WORLD_RT_INSTANCE_GLASS;
		for (axis = 0; axis < 3; axis++)
		{
			instance->transform[axis][0] = shard->axes[0][axis];
			instance->transform[axis][1] = shard->axes[1][axis];
			instance->transform[axis][2] = n[axis];
			instance->transform[axis][3] = shard->position[axis];
		}
	}
}

/* whether pure path tracing with 3D ejected bullet casings is active
(HALO_PT != "0" and HALO_PT_CASINGS != "0") */
static int world_rt_pt_casings_on(void)
{
	char const *mode;

	if (!lt_lights_pass_on() || !world_rt.render_geometry)
		return 0;
	mode = getenv("HALO_PT");
	if (mode && strcmp(mode, "0") == 0)
		return 0;
	mode = getenv("HALO_PT_CASINGS");
	if (mode && strcmp(mode, "0") == 0)
		return 0;
	return 1;
}

/* (render_particles.c, world_rt_game.c) a breakable pane's shard particle
or an ejected bullet casing in PT mode: not drawn as a 2D sprite (traced as
real 3D geometry by world_rt_shards_add / world_rt_casings_add) */
int world_rt_particle_traced(long definition_index, long object_index)
{
	short bsp_index = world_rt.bsp_index;

	if (object_index == -1 && lt_lights_pass_on() && bsp_index >= 0 && bsp_index < WORLD_RT_BSPS &&
		world_rt.structure == world_rt.bsps[bsp_index].render && world_rt.bsps[bsp_index].pane_count > 0 &&
		world_rt_source_shard_particle(definition_index))
		return 1;
	if (world_rt_pt_casings_on() && world_rt_source_casing_kind(definition_index) != WORLD_RT_CASING_NONE)
		return 1;
	return 0;
}

/* ---------- 3D lathed metallic bullet & shotgun casings (Wave 35 Item F) */

enum
{
	WORLD_RT_CASINGS = 64,
	WORLD_RT_CASING_SEGS = 10
};

struct world_rt_casing_ring
{
	float z;
	float r;
	float nz;
	float nr;
};

static void world_rt_casing_add_band(struct world_rt_source_mesh *mesh,
	struct world_rt_casing_ring const *a, struct world_rt_casing_ring const *b,
	unsigned short mat_index, int flip)
{
	int seg;
	long base = mesh->vertex_count;
	float pi2 = 6.28318530717958647692f;

	for (seg = 0; seg < WORLD_RT_CASING_SEGS; seg++)
	{
		float ang = pi2 * (float)seg / (float)WORLD_RT_CASING_SEGS;
		float c = cosf(ang), s = sinf(ang);
		float tx = -s, ty = c;
		struct world_rt_source_vertex *va = &mesh->vertices[mesh->vertex_count++];
		struct world_rt_source_vertex *vb = &mesh->vertices[mesh->vertex_count++];
		float na_len, nb_len;

		memset(va, 0, sizeof(*va));
		memset(vb, 0, sizeof(*vb));
		va->position[0] = a->r * c; va->position[1] = a->r * s; va->position[2] = a->z;
		vb->position[0] = b->r * c; vb->position[1] = b->r * s; vb->position[2] = b->z;

		na_len = sqrtf(a->nr * a->nr + a->nz * a->nz);
		if (!(na_len > 1.0e-6f)) na_len = 1.0f;
		va->normal[0] = (a->nr / na_len) * c;
		va->normal[1] = (a->nr / na_len) * s;
		va->normal[2] = a->nz / na_len;
		va->tangent[0] = tx; va->tangent[1] = ty; va->tangent[2] = 0.0f;
		va->binormal[0] = va->normal[1] * 0.0f - va->normal[2] * ty;
		va->binormal[1] = va->normal[2] * tx - va->normal[0] * 0.0f;
		va->binormal[2] = va->normal[0] * ty - va->normal[1] * tx;
		va->uv[0] = (float)seg / (float)WORLD_RT_CASING_SEGS;
		va->uv[1] = 0.25f;

		nb_len = sqrtf(b->nr * b->nr + b->nz * b->nz);
		if (!(nb_len > 1.0e-6f)) nb_len = 1.0f;
		vb->normal[0] = (b->nr / nb_len) * c;
		vb->normal[1] = (b->nr / nb_len) * s;
		vb->normal[2] = b->nz / nb_len;
		vb->tangent[0] = tx; vb->tangent[1] = ty; vb->tangent[2] = 0.0f;
		vb->binormal[0] = vb->normal[1] * 0.0f - vb->normal[2] * ty;
		vb->binormal[1] = vb->normal[2] * tx - vb->normal[0] * 0.0f;
		vb->binormal[2] = vb->normal[0] * ty - vb->normal[1] * tx;
		vb->uv[0] = (float)seg / (float)WORLD_RT_CASING_SEGS;
		vb->uv[1] = 0.75f;
	}
	for (seg = 0; seg < WORLD_RT_CASING_SEGS; seg++)
	{
		int next = (seg + 1) % WORLD_RT_CASING_SEGS;
		unsigned long a0 = (unsigned long)(base + seg * 2);
		unsigned long b0 = a0 + 1u;
		unsigned long a1 = (unsigned long)(base + next * 2);
		unsigned long b1 = a1 + 1u;
		unsigned long *t0 = mesh->triangles[mesh->triangle_count];
		unsigned long *t1 = mesh->triangles[mesh->triangle_count + 1];

		/* Halo model triangle winding is 3D-CW (becoming CCW in Vulkan screen space
		after vk_rows[1] Y-flip, matching PRIM_VISBUF_OPAQUE_MODEL frontFace=CCW). */
		if (!flip)
		{
			t0[0] = a0; t0[1] = b1; t0[2] = a1;
			t1[0] = a0; t1[1] = b0; t1[2] = b1;
		}
		else
		{
			t0[0] = a0; t0[1] = a1; t0[2] = b1;
			t1[0] = a0; t1[1] = b1; t1[2] = b0;
		}
		mesh->triangle_materials[mesh->triangle_count++] = mat_index;
		mesh->triangle_materials[mesh->triangle_count++] = mat_index;
	}
}

static void world_rt_casing_add_disc(struct world_rt_source_mesh *mesh,
	float z, float r, float nz, unsigned short mat_index)
{
	int seg;
	long center_idx = mesh->vertex_count;
	long ring_base;
	float pi2 = 6.28318530717958647692f;
	struct world_rt_source_vertex *vc = &mesh->vertices[mesh->vertex_count++];

	memset(vc, 0, sizeof(*vc));
	vc->position[2] = z;
	vc->normal[2] = nz;
	vc->tangent[0] = 1.0f;
	vc->binormal[1] = nz >= 0.0f ? 1.0f : -1.0f;
	vc->uv[0] = 0.5f;
	vc->uv[1] = 0.5f;

	ring_base = mesh->vertex_count;
	for (seg = 0; seg < WORLD_RT_CASING_SEGS; seg++)
	{
		float ang = pi2 * (float)seg / (float)WORLD_RT_CASING_SEGS;
		float c = cosf(ang), s = sinf(ang);
		struct world_rt_source_vertex *vr = &mesh->vertices[mesh->vertex_count++];

		memset(vr, 0, sizeof(*vr));
		vr->position[0] = r * c; vr->position[1] = r * s; vr->position[2] = z;
		vr->normal[2] = nz;
		vr->tangent[0] = 1.0f;
		vr->binormal[1] = nz >= 0.0f ? 1.0f : -1.0f;
		vr->uv[0] = 0.5f + 0.4f * c;
		vr->uv[1] = 0.5f + 0.4f * s;
	}
	for (seg = 0; seg < WORLD_RT_CASING_SEGS; seg++)
	{
		int next = (seg + 1) % WORLD_RT_CASING_SEGS;
		unsigned long *t = mesh->triangles[mesh->triangle_count];

		t[0] = (unsigned long)center_idx;
		if (nz >= 0.0f)
		{
			t[1] = (unsigned long)(ring_base + next);
			t[2] = (unsigned long)(ring_base + seg);
		}
		else
		{
			t[1] = (unsigned long)(ring_base + seg);
			t[2] = (unsigned long)(ring_base + next);
		}
		mesh->triangle_materials[mesh->triangle_count++] = mat_index;
	}
}

static void world_rt_casing_init_material(struct world_rt_source_material *m,
	long definition_index, short permutation, float style_code)
{
	int map;

	memset(m, 0, sizeof(*m));
	m->shader = definition_index;
	m->kind = 4; /* _world_rt_shader_type_model */
	m->flags = 0;
	m->alpha_map = -1;
	m->alpha_scale[0] = 1.0f;
	m->alpha_scale[1] = 1.0f;
	m->detail_scale = style_code;
	m->permutation = permutation;
	m->region = -1;
	for (map = 0; map < WORLD_RT_MAPS; map++)
		m->maps[map].bitmap = -1;
}

/* Build and cache one of the four 3D ejected casing meshes in map world units
(centered at origin along +Z, base at -L/2, open mouth at +L/2). */
static unsigned long world_rt_casing_mesh(int kind, long definition_index)
{
	int slot = kind - 1;
	struct world_rt_source_mesh mesh;
	unsigned long id = 0, size;
	float L, R, R_rim, R_grv, R_neck, R_bore;
	float z0, z1, z_rim, z_grv0, z_grv1, z_sh0, z_sh1, z_bore;
	struct world_rt_casing_ring r0, r1;
	unsigned short mat_brass = 0, mat_body = 0, mat_soot = 1, mat_primer = 2;

	if (slot < 0 || slot >= WORLD_RT_CASING_KINDS || definition_index == -1)
		return 0;
	if (world_rt.casing_meshes[slot] && world_rt.casing_mesh_defs[slot] == definition_index)
		return world_rt.casing_meshes[slot];

	memset(&mesh, 0, sizeof(mesh));
	mesh.vertex_count = 320;
	mesh.triangle_count = 260;
	mesh.material_count = (kind == WORLD_RT_CASING_SHOTGUN) ? 4 : 3;
	if (!world_rt_source_mesh_make(&mesh))
		return 0;

	if (kind == WORLD_RT_CASING_SHOTGUN)
	{
		mat_brass = 0;
		mat_body = 1;
		mat_soot = 2;
		mat_primer = 3;
		world_rt_casing_init_material(&mesh.materials[0], definition_index, 0, 1.0f); /* brass head */
		world_rt_casing_init_material(&mesh.materials[1], definition_index, 1, 2.0f); /* crimson polymer hull */
		world_rt_casing_init_material(&mesh.materials[2], definition_index, 2, 3.0f); /* dark soot bore */
		world_rt_casing_init_material(&mesh.materials[3], definition_index, 3, 4.0f); /* nickel primer */
	}
	else
	{
		mat_brass = 0;
		mat_body = 0;
		mat_soot = 1;
		mat_primer = 2;
		world_rt_casing_init_material(&mesh.materials[0], definition_index, 0, 1.0f); /* spun cartridge brass */
		world_rt_casing_init_material(&mesh.materials[1], definition_index, 2, 3.0f); /* dark soot bore */
		world_rt_casing_init_material(&mesh.materials[2], definition_index, 3, 4.0f); /* nickel primer */
	}

	/* Authentic Halo-scaled dimensions in world units (1 wu = 3.048 m). */
	if (kind == WORLD_RT_CASING_PISTOL)
	{
		L = 0.015f; R = 0.0030f; R_rim = 0.0031f; R_grv = 0.00255f; R_neck = 0.00295f;
	}
	else if (kind == WORLD_RT_CASING_SHOTGUN)
	{
		L = 0.030f; R = 0.0042f; R_rim = 0.0049f; R_grv = 0.0044f; R_neck = 0.0042f;
	}
	else if (kind == WORLD_RT_CASING_WARTHOG)
	{
		L = 0.039f; R = 0.0041f; R_rim = 0.0042f; R_grv = 0.0034f; R_neck = 0.0028f;
	}
	else /* WORLD_RT_CASING_AR: 7.62x51mm bottlenecked rifle brass */
	{
		L = 0.021f; R = 0.0025f; R_rim = 0.0026f; R_grv = 0.0021f; R_neck = 0.00175f;
	}
	R_bore = R_neck * 0.78f;
	z0 = -0.5f * L;
	z1 = 0.5f * L;
	z_rim = z0 + 0.07f * L;
	z_grv0 = z0 + 0.09f * L;
	z_grv1 = z0 + 0.14f * L;
	z_bore = z1 - 0.18f * L;

	mesh.vertex_count = 0;
	mesh.triangle_count = 0;

	/* Base: recessed nickel-silver primer center + outer brass head ring */
	world_rt_casing_add_disc(&mesh, z0, R_rim * 0.45f, -1.0f, mat_primer);
	r0.z = z0; r0.r = R_rim * 0.45f; r0.nz = -1.0f; r0.nr = 0.0f;
	r1.z = z0; r1.r = R_rim;         r1.nz = -1.0f; r1.nr = 0.0f;
	world_rt_casing_add_band(&mesh, &r0, &r1, mat_brass, 1);

	if (kind == WORLD_RT_CASING_SHOTGUN)
	{
		float z_brass_top = z0 + 0.30f * L;

		/* Flanged rim + high-brass head */
		r0.z = z0;          r0.r = R_rim; r0.nz = 0.0f; r0.nr = 1.0f;
		r1.z = z_rim;       r1.r = R_rim; r1.nz = 0.0f; r1.nr = 1.0f;
		world_rt_casing_add_band(&mesh, &r0, &r1, mat_brass, 0);
		r0.z = z_rim;       r0.r = R_rim; r0.nz = 1.0f; r0.nr = 0.0f;
		r1.z = z_rim;       r1.r = R_grv; r1.nz = 1.0f; r1.nr = 0.0f;
		world_rt_casing_add_band(&mesh, &r0, &r1, mat_brass, 1);
		r0.z = z_rim;       r0.r = R_grv; r0.nz = 0.0f; r0.nr = 1.0f;
		r1.z = z_brass_top; r1.r = R_grv; r1.nz = 0.0f; r1.nr = 1.0f;
		world_rt_casing_add_band(&mesh, &r0, &r1, mat_brass, 0);
		/* Step into crimson polymer hull */
		r0.z = z_brass_top; r0.r = R_grv; r0.nz = 0.6f; r0.nr = 0.8f;
		r1.z = z_brass_top + 0.02f * L; r1.r = R; r1.nz = 0.0f; r1.nr = 1.0f;
		world_rt_casing_add_band(&mesh, &r0, &r1, mat_body, 0);
		r0.z = z_brass_top + 0.02f * L; r0.r = R; r0.nz = 0.0f; r0.nr = 1.0f;
		r1.z = z1;          r1.r = R_neck; r1.nz = 0.0f; r1.nr = 1.0f;
		world_rt_casing_add_band(&mesh, &r0, &r1, mat_body, 0);
	}
	else if (kind == WORLD_RT_CASING_PISTOL)
	{
		/* Rim + extractor groove + straight-walled brass cylinder */
		r0.z = z0;     r0.r = R_rim; r0.nz = 0.0f; r0.nr = 1.0f;
		r1.z = z_rim;  r1.r = R_rim; r1.nz = 0.0f; r1.nr = 1.0f;
		world_rt_casing_add_band(&mesh, &r0, &r1, mat_brass, 0);
		r0.z = z_rim;  r0.r = R_rim; r0.nz = 0.5f; r0.nr = 0.86f;
		r1.z = z_grv0; r1.r = R_grv; r1.nz = 0.0f; r1.nr = 1.0f;
		world_rt_casing_add_band(&mesh, &r0, &r1, mat_brass, 0);
		r0.z = z_grv0; r0.r = R_grv; r0.nz = 0.0f; r0.nr = 1.0f;
		r1.z = z_grv1; r1.r = R;     r1.nz = -0.35f; r1.nr = 0.94f;
		world_rt_casing_add_band(&mesh, &r0, &r1, mat_brass, 0);
		r0.z = z_grv1; r0.r = R;      r0.nz = 0.0f; r0.nr = 1.0f;
		r1.z = z1;     r1.r = R_neck; r1.nz = 0.0f; r1.nr = 1.0f;
		world_rt_casing_add_band(&mesh, &r0, &r1, mat_brass, 0);
	}
	else
	{
		/* Bottlenecked rifle brass (AR 7.62x51mm & Warthog 12.7x99mm) */
		z_sh0 = z0 + 0.68f * L;
		z_sh1 = z0 + 0.80f * L;

		r0.z = z0;     r0.r = R_rim; r0.nz = 0.0f; r0.nr = 1.0f;
		r1.z = z_rim;  r1.r = R_rim; r1.nz = 0.0f; r1.nr = 1.0f;
		world_rt_casing_add_band(&mesh, &r0, &r1, mat_brass, 0);
		r0.z = z_rim;  r0.r = R_rim; r0.nz = 0.5f; r0.nr = 0.86f;
		r1.z = z_grv0; r1.r = R_grv; r1.nz = 0.0f; r1.nr = 1.0f;
		world_rt_casing_add_band(&mesh, &r0, &r1, mat_brass, 0);
		r0.z = z_grv0; r0.r = R_grv; r0.nz = 0.0f; r0.nr = 1.0f;
		r1.z = z_grv1; r1.r = R;     r1.nz = -0.35f; r1.nr = 0.94f;
		world_rt_casing_add_band(&mesh, &r0, &r1, mat_brass, 0);
		r0.z = z_grv1; r0.r = R;     r0.nz = 0.0f; r0.nr = 1.0f;
		r1.z = z_sh0;  r1.r = R * 0.94f; r1.nz = 0.05f; r1.nr = 0.998f;
		world_rt_casing_add_band(&mesh, &r0, &r1, mat_brass, 0);
		/* Bottleneck shoulder taper */
		r0.z = z_sh0;  r0.r = R * 0.94f; r0.nz = 0.45f; r0.nr = 0.89f;
		r1.z = z_sh1;  r1.r = R_neck;    r1.nz = 0.45f; r1.nr = 0.89f;
		world_rt_casing_add_band(&mesh, &r0, &r1, mat_brass, 0);
		/* Neck */
		r0.z = z_sh1;  r0.r = R_neck; r0.nz = 0.0f; r0.nr = 1.0f;
		r1.z = z1;     r1.r = R_neck; r1.nz = 0.0f; r1.nr = 1.0f;
		world_rt_casing_add_band(&mesh, &r0, &r1, mat_brass, 0);
	}

	/* Chamfered open mouth lip + recessed dark gunpowder-soot inner bore */
	r0.z = z1;     r0.r = R_neck; r0.nz = 1.0f; r0.nr = 0.0f;
	r1.z = z1;     r1.r = R_bore; r1.nz = 1.0f; r1.nr = 0.0f;
	world_rt_casing_add_band(&mesh, &r0, &r1, mat_body, 1);
	r0.z = z1;     r0.r = R_bore; r0.nz = 0.0f; r0.nr = -1.0f;
	r1.z = z_bore; r1.r = R_bore; r1.nz = 0.0f; r1.nr = -1.0f;
	world_rt_casing_add_band(&mesh, &r0, &r1, mat_soot, 1);
	world_rt_casing_add_disc(&mesh, z_bore, R_bore, 1.0f, mat_soot);

	mesh.opaque_count = mesh.triangle_count;
	if ((size = world_rt_blob(&mesh)) != 0 && (id = world_rt_id_take()) != 0)
	{
		halo_world_rt_mesh(id, world_rt.blob, size);
		world_rt.count_triangles += mesh.triangle_count;
		world_rt.render_bytes += (unsigned long long)mesh.triangle_count * WORLD_RT_TRIANGLE_BYTES;
	}
	world_rt_source_mesh_free(&mesh);
	world_rt.casing_meshes[slot] = id;
	world_rt.casing_mesh_defs[slot] = definition_index;
	return id;
}

static void world_rt_casings_add(long *count)
{
	static struct world_rt_casing casings[WORLD_RT_CASINGS];
	long casing_count, index;

	if (!world_rt_pt_casings_on())
		return;
	casing_count = world_rt_source_casings(casings, WORLD_RT_CASINGS);
	for (index = 0; index < casing_count && *count < WORLD_RT_INSTANCES; index++)
	{
		struct world_rt_casing const *c = &casings[index];
		struct world_ao_instance *instance;
		unsigned long mesh;
		float scale, lift_z = 0.0f;
		float m[3][3];
		int axis;

		if (!isfinite(c->position[0] + c->position[1] + c->position[2]))
			continue;
		mesh = world_rt_casing_mesh(c->kind, c->definition_index);
		if (!mesh)
			continue;
		/* Mesh dimensions are already in authentic Halo world units (1 wu = 3.048 m);
		c->radius is Halo's 2D sprite half-size (~0.015..0.0325 wu), not a unitless scale.
		Keep 1.0x for handheld brass/shells and 1.20x for Warthog .50 BMG belt casings
		so they read cleanly from the 3rd-person gunner camera. */
		scale = (c->kind == WORLD_RT_CASING_WARTHOG) ? 1.20f : 1.0f;

		if (c->at_rest)
		{
			/* Settled on ground: lie flat horizontally on the cylinder side. */
			float yaw = (float)(c->seed & 1023u) * (6.2831853f / 1024.0f) + c->rotation;
			float cy = cosf(yaw), sy = sinf(yaw);
			float r_rest = (c->kind == WORLD_RT_CASING_SHOTGUN) ? 0.0044f :
				(c->kind == WORLD_RT_CASING_WARTHOG) ? 0.0041f :
				(c->kind == WORLD_RT_CASING_PISTOL) ? 0.0030f : 0.0025f;

			/* local Z -> horizontal (cy, sy, 0); local X -> (-sy, cy, 0); local Y -> (0, 0, 1) */
			m[0][0] = -sy; m[0][1] = 0.0f; m[0][2] = cy;
			m[1][0] = cy;  m[1][1] = 0.0f; m[1][2] = sy;
			m[2][0] = 0.0f; m[2][1] = 1.0f; m[2][2] = 0.0f;
			lift_z = r_rest * scale;
		}
		else
		{
			/* Mid-air 3D tumble: deterministic per-casing axis + end-over-end spin + precession. */
			float a1 = (float)(c->seed & 1023u) * (6.2831853f / 1024.0f) + c->rotation * 1.15f + c->age * 9.0f;
			float a2 = (float)((c->seed >> 10) & 1023u) * (6.2831853f / 1024.0f) + c->rotation * 0.63f + c->age * 5.5f;
			float a3 = (float)((c->seed >> 20) & 1023u) * (6.2831853f / 1024.0f) + c->age * 3.0f;
			float c1 = cosf(a1), s1 = sinf(a1);
			float c2 = cosf(a2), s2 = sinf(a2);
			float c3 = cosf(a3), s3 = sinf(a3);

			/* R = Rz(a3) * Ry(a2) * Rx(a1) */
			m[0][0] = c3 * c2;
			m[0][1] = c3 * s2 * s1 - s3 * c1;
			m[0][2] = c3 * s2 * c1 + s3 * s1;
			m[1][0] = s3 * c2;
			m[1][1] = s3 * s2 * s1 + c3 * c1;
			m[1][2] = s3 * s2 * c1 - c3 * s1;
			m[2][0] = -s2;
			m[2][1] = c2 * s1;
			m[2][2] = c2 * c1;
		}

		instance = world_rt_instance_add(count, mesh, 0, WORLD_RT_OBJECT);
		if (!instance)
			break;
		for (axis = 0; axis < 3; axis++)
		{
			instance->transform[axis][0] = m[axis][0] * scale;
			instance->transform[axis][1] = m[axis][1] * scale;
			instance->transform[axis][2] = m[axis][2] * scale;
			instance->transform[axis][3] = c->position[axis] + (axis == 2 ? lift_z : 0.0f);
		}
	}
}

/* Additive BSP strips are separate, non-intersectable GLOW instances.
 * Keep that routing. Append only the opaque housing to the render
 * BSP. Keep every source triangle on the separate glow stream. */
struct w14_fixture
{
	long faces[16], metal;
	int count, split;
	float axis[3][3], center[3], radius[3];
	struct world_rt_source_vertex v[4];
	float n[3];
	int cov;
};
static int w14_contains(char const *s, char const *word)
{
	char const *a, *b;
	int c;
	if (!s)
		return 0;
	for (; *s; s++)
	{
		for (a = s, b = word; *a && *b; a++, b++)
		{
			c = *a;
			if (c >= 'A' && c <= 'Z')
				c += 32;
			if (c != *b)
				break;
		}
		if (!*b)
			return 1;
	}
	return 0;
}
static int w14_light_class(char const *s)
{
	if (!s || w14_contains(s, "_inv") || w14_contains(s, "glow") || w14_contains(s, " off") ||
		w14_contains(s, "fake"))
		return -1;
	if (w14_contains(s, "covenant light "))
		return (w14_contains(s, "bright white") || w14_contains(s, "40 white") ||
				w14_contains(s, "dim blue") || w14_contains(s, "dim white"))
				   ? 1
				   : -1;
	if (w14_contains(s, "light bright overhead") || w14_contains(s, "light bright white") ||
		w14_contains(s, "light pin bright") || w14_contains(s, "light dim blue") ||
		w14_contains(s, "light dim white") || w14_contains(s, "c20 light "))
		return 0;
	return -1;
}
static float w14_vdot(float const *a, float const *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static int w14_cross_unit(float *n, float const *a, float const *b)
{
	int i;
	float len;
	for (i = 0; i < 3; i++)
		n[i] = a[(i + 1) % 3] * b[(i + 2) % 3] - a[(i + 2) % 3] * b[(i + 1) % 3];
	len = sqrtf(w14_vdot(n, n));
	if (!(len > 1e-10f))
		return 0;
	for (i = 0; i < 3; i++)
		n[i] /= len;
	return 1;
}
static int w14_glow_pair(struct world_rt_source_mesh const *g, long a, long b, struct w14_fixture *p)
{
	unsigned long const *t = g->triangles[a], *u = g->triangles[b];
	float x[3], y[3], lx, ly;
	int i, j, r, s, k;
	for (i = 0; i < 3; i++)
		for (j = 0; j < 3; j++)
		{
			if (t[i] != u[(j + 1) % 3] || t[(i + 1) % 3] != u[j])
				continue;
			p->v[0] = g->vertices[t[i]];
			p->v[1] = g->vertices[u[(j + 2) % 3]];
			p->v[2] = g->vertices[t[(i + 1) % 3]];
			p->v[3] = g->vertices[t[(i + 2) % 3]];
			for (k = 0; k < 3; k++)
			{
				x[k] = p->v[1].position[k] - p->v[0].position[k];
				y[k] = p->v[3].position[k] - p->v[0].position[k];
				if (fabsf(x[k] + y[k] - (p->v[2].position[k] - p->v[0].position[k])) > 0.0008f)
					return 0;
			}
			lx = sqrtf(w14_vdot(x, x));
			ly = sqrtf(w14_vdot(y, y));
			if (lx < .016f || ly < .016f || lx > 4 || ly > 4 || fabsf(w14_vdot(x, y)) > .12f * lx * ly ||
				!w14_cross_unit(p->n, x, y))
				return 0;
			if (w14_vdot(p->n, p->v[0].normal) < .2f)
			{
				struct world_rt_source_vertex tmp = p->v[1];
				p->v[1] = p->v[3];
				p->v[3] = tmp;
				for (k = 0; k < 3; k++)
					p->n[k] = -p->n[k];
			}
			if (p->n[2] > .54f)
				return 0;
			for (r = 0; r < 4; r++)
				for (s = 0; s < 3; s++)
					if (!((p->v[r].position[s] >= -10000.f) && (p->v[r].position[s] <= 10000.f)))
						return 0;
			p->faces[0] = a;
			p->faces[1] = b;
			return 1;
		}
	return 0;
}
/* Match independent index/UV charts in world space. The hash only selects
 * candidates. Require both endpoints, material and plane to agree. */
struct w16_face
{
	long face;
	int parent, next, links[3], mate[3], bad;
	float n[3];
};
static void w16_delta(float *v, const float *a, const float *b)
{
	int k;
	for (k = 0; k < 3; k++)
		v[k] = a[k] - b[k];
}
static int w16_close(const float *a, const float *b)
{
	float d[3];
	w16_delta(d, a, b);
	return w14_vdot(d, d) <= 1.e-8f;
}
static int w16_root(struct w16_face *f, int i)
{
	while (i != f[i].parent)
	{
		f[i].parent = f[f[i].parent].parent;
		i = f[i].parent;
	}
	return i;
}
static float const *w16_point(struct world_rt_source_mesh const *g, long face, int j)
{
	return g->vertices[g->triangles[face][j % 3]].position;
}
static int w16_normal(struct world_rt_source_mesh const *g, struct w16_face *f)
{
	float a[3], b[3];
	int j, k;
	for (j = 0; j < 3; j++)
		for (k = 0; k < 3; k++)
		{
			float x = w16_point(g, f->face, j)[k];
			if (!(x >= -10000.f && x <= 10000.f))
				return 0;
		}
	w16_delta(a, w16_point(g, f->face, 1), w16_point(g, f->face, 0));
	w16_delta(b, w16_point(g, f->face, 2), w16_point(g, f->face, 0));
	if (!w14_cross_unit(f->n, a, b))
		return 0;
	if (w14_vdot(f->n, g->vertices[g->triangles[f->face][0]].normal) < 0)
		for (k = 0; k < 3; k++)
			f->n[k] = -f->n[k];
	for (j = 0; j < 3; j++)
		if (!(w14_vdot(f->n, g->vertices[g->triangles[f->face][j]].normal) > .2f))
			return 0;
	return f->n[2] <= .54f;
}
static int w16_coplanar(struct world_rt_source_mesh const *g, struct w16_face const *a,
						struct w16_face const *b)
{
	int j;
	float v[3];
	if (w14_vdot(a->n, b->n) < .999f)
		return 0;
	for (j = 0; j < 3; j++)
	{
		w16_delta(v, w16_point(g, b->face, j), w16_point(g, a->face, 0));
		if (fabsf(w14_vdot(a->n, v)) > .001f)
			return 0;
	}
	return 1;
}
static void w16_join(struct world_rt_source_mesh const *g, struct w16_face *f, int i, int *head,
					 unsigned size)
{
	int j, h, k, r, s, t, u;
	for (j = 0; j < 3; j++)
	{
		const float *a = w16_point(g, f[i].face, j), *b = w16_point(g, f[i].face, j + 1);
		double key = 0;
		for (k = 0; k < 3; k++)
			key += ((double)a[k] + b[k]) * (k + 1);
		h = 100000000 + (int)(key * 500.);
		for (k = -1; k <= 1; k++)
		{
			for (r = head[(unsigned)(h + k) % size]; r >= 0; r = f[r / 3].links[r % 3])
			{
				const float *x = w16_point(g, f[r / 3].face, r % 3),
							*y = w16_point(g, f[r / 3].face, r % 3 + 1);
				s = r / 3;
				if (s == i || g->triangle_materials[f[s].face] != g->triangle_materials[f[i].face])
					continue;
				if (!((w16_close(a, y) && w16_close(b, x)) || (w16_close(a, x) && w16_close(b, y))))
					continue;
				if (!w16_coplanar(g, f + i, f + s) || !w16_coplanar(g, f + s, f + i))
					continue;
				t = w16_root(f, i);
				u = w16_root(f, s);
				if (t != u)
					f[u].parent = t;
				if (f[s].mate[r % 3] || f[i].mate[j] || w16_close(a, x))
					f[s].bad = f[i].bad = 1;
				f[s].mate[r % 3] = f[i].mate[j] = 1;
			}
		}
		f[i].links[j] = head[(unsigned)h % size];
		head[(unsigned)h % size] = 3 * i + j;
	}
}
/* Orient the box along an actual exterior edge. Every unpaired edge must
 * lie on one of the four sides. Area alone would admit tiny missing corners. */
static int w16_rectangle(struct world_rt_source_mesh const *g, struct w16_face const *f, int first,
						 struct w14_fixture *p)
{
	float axis[2][3], v[3], lo[2] = {0}, hi[2] = {0}, span[2], xy[48][2], best = 0, area = 0;
	const float *origin = w16_point(g, f[first].face, 0);
	int i, j, k, l, r = 0, corner[4] = {-1, -1, -1, -1}, edge[48], bits[48];
	p->count = 0;
	for (i = first; i >= 0; i = f[i].next)
	{
		if (f[i].bad || p->count == 16 || !w16_coplanar(g, f + first, f + i))
			return 0;
		p->faces[p->count++] = f[i].face;
		for (j = 0; j < 3; j++)
			if (!f[i].mate[j])
			{
				w16_delta(v, w16_point(g, f[i].face, j + 1), w16_point(g, f[i].face, j));
				if (w14_vdot(v, v) > best)
				{
					best = w14_vdot(v, v);
					memcpy(axis[0], v, sizeof(v));
				}
			}
	}
	if (p->count < 2 || best < 1.e-10f)
		return 0;
	if (p->count == 2 && w14_glow_pair(g, p->faces[0], p->faces[1], p))
		return w14_vdot(f[first].n, p->n) > .999f;
	memcpy(p->n, f[first].n, sizeof(p->n));
	if (!w14_cross_unit(axis[1], p->n, axis[0]) || !w14_cross_unit(axis[0], axis[1], p->n))
		return 0;
	for (i = first; i >= 0; i = f[i].next)
	{
		float a, b, c, d;
		for (j = 0; j < 3; j++, r++)
		{
			w16_delta(v, w16_point(g, f[i].face, j), origin);
			edge[r] = !f[i].mate[j];
			for (k = 0; k < 2; k++)
			{
				float q = xy[r][k] = w14_vdot(v, axis[k]);
				if (q < lo[k])
					lo[k] = q;
				if (q > hi[k])
					hi[k] = q;
			}
		}
		a = xy[r - 2][0] - xy[r - 3][0];
		b = xy[r - 2][1] - xy[r - 3][1];
		c = xy[r - 1][0] - xy[r - 3][0];
		d = xy[r - 1][1] - xy[r - 3][1];
		area += .5f * fabsf(a * d - b * c);
	}
	for (k = 0; k < 2; k++)
	{
		span[k] = hi[k] - lo[k];
		if (!(span[k] > .016f && span[k] <= 4.f))
			return 0;
	}
	area /= span[0] * span[1];
	if (!(area >= .96f && area <= 1.02f))
		return 0;
	for (i = 0; i < r; i++)
	{
		bits[i] = 0;
		for (k = 0; k < 2; k++)
		{
			if (xy[i][k] - lo[k] <= .0001f)
				bits[i] |= 1 << (2 * k);
			if (hi[k] - xy[i][k] <= .0001f)
				bits[i] |= 2 << (2 * k);
		}
		if ((bits[i] & 3) && (bits[i] & 12))
		{
			j = (bits[i] & 8) ? 3 : 0;
			if (bits[i] & 2)
				j ^= 1;
			corner[j] = i;
		}
	}
	for (i = 0; i < r; i++)
		if (edge[i] && !(bits[i] & bits[i % 3 == 2 ? i - 2 : i + 1]))
			return 0;
	for (i = 0; i < 4; i++)
	{
		j = corner[i];
		if (j < 0)
			return 0;
		p->v[i] = g->vertices[g->triangles[p->faces[j / 3]][j % 3]];
		for (k = 0; k < 3; k++)
		{
			p->v[i].position[k] = origin[k];
			for (l = 0; l < 2; l++)
				p->v[i].position[k] += axis[l][k] * ((bits[j] & (2 << (2 * l))) ? hi[l] : lo[l]);
		}
	}
	p->split = 1;
	return 1;
}
/* Exact retail paths only. The tag cache uses backslashes. */
static int w17_match(char const *s, char const *key, int prefix)
{
	int a;
	if (!s)
		return 0;
	while (*key)
	{
		a = *s++;
		if (a == '\\')
			a = '/';
		if (a >= 'A' && a <= 'Z')
			a += 'a' - 'A';
		if (a != *key++)
			return 0;
	}
	return prefix || !*s;
}
static int w17_panel_class(char const *s)
{
	if (w17_match(s, "levels/a10/shaders/flourescent", 0) ||
		w17_match(s, "levels/a10/shaders/flourescent flicker", 0) ||
		w17_match(s, "levels/d40/shaders/d40_flourescent", 0) ||
		w17_match(s, "levels/a10/shaders/halogen on", 0))
		return 2;
	if (w17_match(s, "levels/b40/shaders/b40_light_blueb", 0) ||
		w17_match(s, "levels/b40/shaders/b40_pitlights", 0) ||
		w17_match(s, "levels/b40/shaders/b40_flashlight", 0))
		return 0;
	return -1;
}
static int w17_strip(char const *s)
{
	static char const *const paths[] = {
		"levels/b40/shaders/b40_light_blue",	   "levels/b40/shaders/b40_light_yellow",
		"levels/b40/shaders/b40_light_100blue",	   "levels/b40/shaders/b40_light_200blue",
		"levels/b40/shaders/b40_light_25orange",   "levels/b40/shaders/b40_light_15orange",
		"levels/b40/shaders/b40_light_25green",	   "levels/b40/shaders/b40_light_25red",
		"levels/c10/shaders/c10light 25paleblue",  "levels/c10/shaders/c10light 50paleblue",
		"levels/c10/shaders/c10light 100paleblue", "levels/c10/shaders/c10light 150paleblue",
		"levels/c10/shaders/c10light 1blue"};
	unsigned i;
	for (i = 0; i < sizeof(paths) / sizeof(paths[0]); i++)
		if (w17_match(s, paths[i], 0))
			return 1;
	return 0;
}
/* Don't wrap a faceted tube, a sloped end cap or a skewed two-face decal. */
static int w17_flat(struct world_rt_source_mesh const *g, struct w14_fixture const *p)
{
	float a[3], b[3];
	int i, j;
	w16_delta(a, p->v[1].position, p->v[0].position);
	w16_delta(b, p->v[3].position, p->v[0].position);
	if (fabsf(w14_vdot(a, b)) > .005f * sqrtf(w14_vdot(a, a) * w14_vdot(b, b)))
		return 0;
	for (i = 0; i < p->count; i++)
		for (j = 0; j < 3; j++)
		{
			struct world_rt_source_vertex const *v = g->vertices + g->triangles[p->faces[i]][j];
			if (!(w14_vdot(v->normal, p->n) > .98f))
				return 0;
			w16_delta(a, v->position, p->v[0].position);
			if (fabsf(w14_vdot(a, p->n)) > .0001f)
				return 0;
		}
	return 1;
}
static void w17_profile(int c, float *width, float *height)
{
	*width = c == 2 ? .008f : c == 1 ? .0095f : .011f;
	*height = c == 2 ? .0055f : c == 1 ? .0075f : .0095f;
}
/* Conservative oriented bounds include the whole skirt and crown. A
 * separating face plane is sufficient to prove the housings disjoint. */
static int w16_box(struct w14_fixture *p)
{
	float a[3], len, min_side = 4.f, w, h;
	int i, j;
	for (i = 0; i < 2; i++)
	{
		w16_delta(a, p->v[i ? 3 : 1].position, p->v[0].position);
		len = sqrtf(w14_vdot(a, a));
		if (!(len > .016f))
			return 0;
		if (len < min_side)
			min_side = len;
		for (j = 0; j < 3; j++)
			p->axis[i][j] = a[j] / len;
	}
	if (!w14_cross_unit(p->axis[2], p->axis[0], p->axis[1]) ||
		!w14_cross_unit(p->axis[1], p->axis[2], p->axis[0]))
		return 0;
	w17_profile(p->cov, &w, &h);
	if (w > .16f * min_side)
		w = .16f * min_side;
	if (h > .14f * min_side)
		h = .14f * min_side;
	for (j = 0; j < 3; j++)
	{
		p->center[j] = .5f * (p->v[0].position[j] + p->v[2].position[j] + (h - .001f) * p->n[j]);
		p->radius[j] = j == 2 ? .5f * (h + .001f) : 0;
	}
	for (i = 0; i < 4; i++)
	{
		w16_delta(a, p->v[i].position, p->center);
		for (j = 0; j < 3; j++)
		{
			float d = fabsf(w14_vdot(a, p->axis[j])) + (j == 2 ? .001f : 1.13f * w);
			if (d > p->radius[j])
				p->radius[j] = d;
		}
	}
	return 1;
}
static int w16_separated(struct w14_fixture const *a, struct w14_fixture const *b)
{
	float v[3], d;
	int i, j;
	w16_delta(v, a->center, b->center);
	for (i = 0; i < 3; i++)
	{
		d = a->radius[i];
		for (j = 0; j < 3; j++)
			d += b->radius[j] * fabsf(w14_vdot(a->axis[i], b->axis[j]));
		if (fabsf(w14_vdot(v, a->axis[i])) > d)
			return 1;
	}
	return 0;
}
static long w16_panels(struct world_rt_source_mesh const *g, int const *type, long const *metal,
					   struct w14_fixture **out, struct w14_fixture const *prior, long previous, int opaque)
{
	struct w16_face *f;
	struct w14_fixture *list;
	int *head, i, j, count = 0, n = 0, capacity;
	for (i = 0; i < g->triangle_count; i++)
		if (type[g->triangle_materials[i]] >= 0)
			count++;
	if (count < 2)
		return 0;
	f = calloc(count, sizeof(*f));
	head = malloc(3 * count * sizeof(*head));
	capacity = count / 2;
	if (capacity > WORLD_RT_MESH_TRIANGLES / 64)
		capacity = WORLD_RT_MESH_TRIANGLES / 64 + 1;
	list = *out = calloc(capacity, sizeof(*list));
	if (!f || !head || !list)
		goto done;
	for (i = 0; i < 3 * count; i++)
		head[i] = -1;
	for (i = 0, j = 0; i < g->triangle_count; i++)
		if (type[g->triangle_materials[i]] >= 0)
		{
			f[j].face = i;
			f[j].parent = j;
			if (w16_normal(g, f + j))
				w16_join(g, f, j, head, 3 * count);
			else
				f[j].bad = 1;
			j++;
		}
	for (i = 0; i < count; i++)
		head[i] = -1;
	for (i = count - 1; i >= 0; i--)
	{
		j = w16_root(f, i);
		f[i].next = head[j];
		head[j] = i;
	}
	for (i = 0; i < count && n < capacity; i++)
		if (head[i] >= 0)
		{
			struct w14_fixture *p = list + n;
			p->split = 0;
			if (!w16_rectangle(g, f, head[i], p))
				continue;
			p->cov = type[g->triangle_materials[p->faces[0]]];
			p->metal = metal[p->cov];
			if ((opaque || w17_strip(world_rt_source_name(
							   g->materials[g->triangle_materials[p->faces[0]]].shader))) &&
				!w17_flat(g, p))
				continue;
			if (!w16_box(p))
				continue;
			for (j = 0; j < previous; j++)
				if (!w16_separated(p, prior + j) && !w16_separated(prior + j, p))
					break;
			if (j != previous)
				continue;
			for (j = 0; j < n; j++)
				if (!w16_separated(p, list + j) && !w16_separated(list + j, p))
					break;
			if (j == n)
				n++;
		}
done:
	free(head);
	free(f);
	return n;
}
/* Project each chart independently onto the same aperture. Resolve welded
 * positions before interpolation, retaining the source chart's own UVs. */
static int w16_seat(struct w14_fixture const *p, struct world_rt_source_mesh *g,
					struct world_rt_source_vertex const *ring, float const *ux, float const *uy, float lx,
					float ly)
{
	float src[48][3], dst[48][3], v[3], u, w, n[3], a[3], b[3];
	int i, j, k;
	for (i = 0; i < 3 * p->count; i++)
	{
		struct world_rt_source_vertex *q = g->vertices + g->triangles[p->faces[i / 3]][i % 3];
		memcpy(src[i], q->position, sizeof(v));
		for (j = 0; j < i; j++)
			if (w16_close(src[j], src[i]))
				break;
		if (j < i)
			memcpy(dst[i], dst[j], sizeof(v));
		else
		{
			w16_delta(v, src[i], p->v[0].position);
			u = w14_vdot(v, ux);
			w = w14_vdot(v, uy);
			u = u <= .00011f ? 0 : u >= lx - .00011f ? 1 : u / lx;
			w = w <= .00011f ? 0 : w >= ly - .00011f ? 1 : w / ly;
			for (k = 0; k < 3; k++)
			{
				float low = (1 - u) * ring[0].position[k] + u * ring[1].position[k];
				float high = (1 - u) * ring[3].position[k] + u * ring[2].position[k];
				dst[i][k] = (1 - w) * low + w * high + .0008f * p->n[k];
			}
		}
		memcpy(q->position, dst[i], sizeof(v));
		if (i % 3 == 2)
		{
			w16_delta(a, src[i - 1], src[i - 2]);
			w16_delta(b, src[i], src[i - 2]);
			if (!w14_cross_unit(n, a, b))
				return 0;
			w16_delta(a, dst[i - 1], dst[i - 2]);
			w16_delta(b, dst[i], dst[i - 2]);
			if (!w14_cross_unit(v, a, b) || w14_vdot(v, n) < .999f)
				return 0;
		}
	}
	return 1;
}

/* Build a physical outward-mounted (+n) beveled metallic bezel housing proud of the
 * wall around each additive Forerunner/Covenant light strip, with uniform physical
 * wall thickness around all 4 sides and the RT emitter recessed cleanly inside the rim. */
static int w14_frame(struct w14_fixture const *p, struct world_rt_source_mesh *m,
					 struct world_rt_source_mesh *g, long base, long tri)
{
	static float const out_mul[3][5] = {
		{1.00f, 0.58f, 0.16f, -0.08f, -0.18f},
		{1.00f, 0.62f, 0.18f, -0.06f, -0.16f},
		{1.00f, 0.72f, 0.20f, -0.04f, -0.14f}
	};
	static float const h_mul[3][5] = {
		{0.00f, 0.76f, 1.00f, 0.70f, 0.00f},
		{0.00f, 0.68f, 1.00f, 0.66f, 0.00f},
		{0.00f, 0.88f, 1.00f, 0.84f, 0.00f}
	};
	static float const sx[4] = {-1.0f, 1.0f, 1.0f, -1.0f};
	static float const sy[4] = {-1.0f, -1.0f, 1.0f, 1.0f};
	struct world_rt_source_vertex ring[5][4], *v, *q;
	float ex[3], ey[3], ux[3], uy[3], lx, ly, min_side, bezel_w, bezel_h;
	float side[3], in[3], n[3], t[3], b[3], len, om, hn, frac_x, frac_y;
	int i, j, k, h, z, idx, corner;
	long f;

	for (k = 0; k < 3; k++)
	{
		ex[k] = p->v[1].position[k] - p->v[0].position[k];
		ey[k] = p->v[3].position[k] - p->v[0].position[k];
	}
	lx = sqrtf(w14_vdot(ex, ex));
	ly = sqrtf(w14_vdot(ey, ey));
	if (!(lx > 0.016f) || !(ly > 0.016f))
		return 0;
	for (k = 0; k < 3; k++)
	{
		ux[k] = ex[k] / lx;
		uy[k] = ey[k] / ly;
	}
	min_side = lx < ly ? lx : ly;
	w17_profile(p->cov, &bezel_w, &bezel_h);
	if (bezel_w > 0.16f * min_side)
		bezel_w = 0.16f * min_side;
	if (bezel_h > 0.14f * min_side)
		bezel_h = 0.14f * min_side;

	for (j = 0; j < 5; j++)
	{
		om = out_mul[p->cov][j] * bezel_w;
		if (j == 0)
			hn = -0.0010f; /* tuck 3mm into wall so skirt never floats */
		else if (j == 4)
			hn = g ? 0.0004f : -0.0002f; /* close the lip against unchanged opaque panels */
		else
			hn = h_mul[p->cov][j] * bezel_h;
		frac_x = om < 0.0f ? (-om / lx) : 0.0f;
		frac_y = om < 0.0f ? (-om / ly) : 0.0f;
		for (i = 0; i < 4; i++)
		{
			v = &ring[j][i];
			*v = p->v[i];
			for (k = 0; k < 3; k++)
			{
				v->normal[k] = p->n[k];
				v->position[k] = p->v[i].position[k] +
					om * (sx[i] * ux[k] + sy[i] * uy[k]) +
					hn * p->n[k];
			}
			for (k = 0; k < 2; k++)
			{
				float uv_mid = 0.5f * (p->v[0].uv[k] + p->v[2].uv[k]);
				float lm_mid = 0.5f * (float)(p->v[0].lightmap_uv[k] + p->v[2].lightmap_uv[k]);
				float frac = 0.5f * (frac_x + frac_y);
				v->uv[k] += frac * (uv_mid - v->uv[k]);
				v->lightmap_uv[k] = (short)((float)v->lightmap_uv[k] + frac * (lm_mid - (float)v->lightmap_uv[k]));
			}
		}
	}

	for (i = 0; i < 4; i++)
		for (j = 0; j < 4; j++)
		{
			h = (i + 1) % 4;
			for (k = 0; k < 3; k++)
			{
				side[k] = ring[j][h].position[k] - ring[j][i].position[k];
				in[k] = ring[j + 1][i].position[k] - ring[j][i].position[k];
			}
			if (!w14_cross_unit(n, side, in) || fabsf(w14_vdot(n, p->n)) < .001f)
				return 0;
			len = sqrtf(w14_vdot(side, side));
			if (!(len > 1e-6f))
				return 0;
			for (k = 0; k < 3; k++)
				t[k] = side[k] / len;
			if (!w14_cross_unit(b, n, t))
				return 0;
			if (w14_vdot(n, p->n) < 0)
				for (k = 0; k < 3; k++)
					n[k] = -n[k];
			for (z = 0; z < 4; z++)
			{
				corner = (z == 1 || z == 2) ? h : i;
				idx = j + (z >= 2);
				v = m->vertices + base + z;
				*v = ring[idx][corner];
				for (k = 0; k < 3; k++)
				{
					v->normal[k] = n[k];
					v->tangent[k] = t[k];
					v->binormal[k] = b[k];
				}
				v->uv[0] = corner == i ? 0 : len * 2.5f;
				v->uv[1] = (float)idx * 0.12f;
			}
			for (z = 0; z < 2; z++)
			{
				m->triangles[tri][0] = base;
				m->triangles[tri][1] = base + 1 + z;
				m->triangles[tri][2] = base + 2 + z;
				m->triangle_materials[tri] = (unsigned short)p->metal;
				world_rt_face_out(m->vertices, m->triangles[tri]);
				tri++;
			}
			base += 4;
		}

	if (!g)
		return 1; /* retain the opaque emitter and its baked lightmap */

	/* Seat the additive RT emitter cleanly inside Ring 4 (+3.6mm proud of wall,
	 * recessed ~2.5cm deep inside the raised metallic bezel with zero backing occlusion). */
	if (p->split)
		return w16_seat(p, g, ring[4], ux, uy, lx, ly);
	for (j = 0; j < 2; j++)
	{
		f = p->faces[j];
		for (z = 0; z < 3; z++)
		{
			q = &g->vertices[g->triangles[f][z]];
			for (i = 0; i < 4; i++)
				if (q->position[0] == p->v[i].position[0] && q->position[1] == p->v[i].position[1] &&
					q->position[2] == p->v[i].position[2])
					break;
			if (i == 4)
				return 0;
			*q = ring[4][i];
			for (k = 0; k < 3; k++)
				q->position[k] += 0.0008f * p->n[k];
		}
	}
	return 1;
}
static int w14_recess_glows(struct world_rt_source_mesh *mesh, struct world_rt_source_mesh *g)
{
	struct world_rt_source_mesh m = {0}, dup = {0};
	struct w14_fixture *list = NULL, *panels = NULL;
	long opaque_count = 0, glow_count;
	int b40 = 0, has_panels = 0, steel_rank = 0;
	struct world_rt_source_mesh solid = *mesh;
	long metal[3] = {-1, -1, -1}, i, j, n = 0, op = mesh->opaque_count, nt = mesh->triangle_count,
		 nv = mesh->vertex_count, add;
	int *type = NULL, c, ok = 0;
	char const *s;
	struct world_rt_glow probe;
	struct world_rt_source_map maps[4];
	if (!op || g->triangle_count > WORLD_RT_MESH_TRIANGLES || mesh->part_count || g->part_count)
		return 0;
	type = malloc(sizeof(*type) *
				  (mesh->material_count > g->material_count ? mesh->material_count : g->material_count));
	if (!type)
		goto done;
	for (i = 0; i < mesh->material_count; i++)
	{
		s = world_rt_source_name(mesh->materials[i].shader);
		/* Rank the few known bulkhead materials once per chart. */
		type[i] = w17_match(s, "levels/a10/shaders/steel", 0)
					  ? 2
					  : (w17_match(s, "levels/d40/shaders/large lt steel", 0) ||
						 w17_match(s, "levels/d40/shaders/lt steel", 0) ||
						 w17_match(s, "levels/a10/shaders/burn steel", 0));
		if (!(mesh->materials[i].flags & 7) && w17_match(s, "levels/b40/shaders/b40_", 1))
			b40 = 1;
		if (!(mesh->materials[i].flags & 7) && w17_panel_class(s) >= 0)
			has_panels = 1;
	}
	for (i = 0; i < op; i++)
	{
		j = mesh->triangle_materials[i];
		if (mesh->materials[j].flags & 7)
			continue;
		s = world_rt_source_name(mesh->materials[j].shader);
		if (type[j] > steel_rank)
		{
			steel_rank = type[j];
			metal[2] = j;
		}
		if (!w14_contains(s, "metal") || w14_contains(s, "floor") || w14_contains(s, "glass") ||
			w14_contains(s, "grate"))
			continue;
		c = w14_contains(s, "covenant metal");
		if (metal[c] < 0)
			metal[c] = j;
	}
	for (i = 0; i < g->material_count; i++)
	{
		s = world_rt_source_name(g->materials[i].shader);
		c = b40 && w17_strip(s) ? 0 : w14_light_class(s);
		memset(&probe, 0, sizeof(probe));
		type[i] = c >= 0 && metal[c] >= 0 &&
						  world_rt_source_glow_still(g->materials[i].shader, NULL, &probe, maps)
					  ? c
					  : -1;
	}
	glow_count = w16_panels(g, type, metal, &list, NULL, 0, 0);
	if (has_panels)
	{
		solid.triangle_count = op;
		for (i = 0; i < mesh->material_count; i++)
		{
			c = w17_panel_class(world_rt_source_name(mesh->materials[i].shader));
			type[i] = c >= 0 && metal[c] >= 0 && !(mesh->materials[i].flags & 7) ? c : -1;
		}
		opaque_count = w16_panels(&solid, type, metal, &panels, list, glow_count, 1);
	}
	n = glow_count + opaque_count;
	add = 32 * n;
	if (!n || nt + add > WORLD_RT_MESH_TRIANGLES || nv + 64 * n > WORLD_RT_MESH_TRIANGLES ||
		!world_rt_render_fits(nt + add, 0))
		goto done;
	m = *mesh;
	m.vertex_count = nv + 64 * n;
	m.triangle_count = nt + add;
	m.opaque_count = op + add;

	if (!world_rt_source_mesh_make(&m))
		goto done;

	memcpy(m.vertices, mesh->vertices, nv * sizeof(*m.vertices));
	memcpy(m.materials, mesh->materials, m.material_count * sizeof(*m.materials));
	if (glow_count)
	{
		dup = *g;
		dup.vertex_count = g->triangle_count * 3;
		if (!world_rt_source_mesh_make(&dup))
			goto done;
		memcpy(dup.materials, g->materials, g->material_count * sizeof(*g->materials));
		memcpy(dup.triangle_materials, g->triangle_materials,
			   g->triangle_count * sizeof(*g->triangle_materials));
		for (i = 0; i < g->triangle_count; i++)
			for (j = 0; j < 3; j++)
			{
				dup.triangles[i][j] = 3 * i + j;
				dup.vertices[3 * i + j] = g->vertices[g->triangles[i][j]];
			}
	}
	for (i = 0; i < nt; i++)
	{
		j = i < op ? i : i + add;
		memcpy(m.triangles[j], mesh->triangles[i], sizeof(*m.triangles));
		m.triangle_materials[j] = mesh->triangle_materials[i];
	}
	for (i = 0; i < glow_count; i++)
		if (!w14_frame(&list[i], &m, &dup, nv + 64 * i, op + 32 * i))
			goto done;
	for (i = 0; i < opaque_count; i++)
	{
		j = i + glow_count;
		if (!w14_frame(&panels[i], &m, NULL, nv + 64 * j, op + 32 * j))
			goto done;
	}
	world_rt_source_mesh_free(mesh);
	*mesh = m;
	if (glow_count)
	{
		world_rt_source_mesh_free(g);
		*g = dup;
	}
	ok = 1;
done:
	if (!ok)
	{
		world_rt_source_mesh_free(&m);
		world_rt_source_mesh_free(&dup);
	}
	free(panels);
	free(list);
	free(type);
	return ok;
}

/* (as drawn) a BSP's glows (world_rt_structure_glow): each additive
material its render mesh leaves out a GLOW mesh of its own, emitters alone
(no ray meets them), its triangles in the world, turned to face as their
normals do (one side: the side the bake's lamps light), its glow as the
structure draws it, still; the frame's instances carry them
(world_rt_structure_glows_add) and lt2's bake lights them
(xgpu_vulkan_lt2_bake.c's lt2_bake_glows). A material whose draw the
evaluation cannot run (world_rt_source_glow) has none */
static void world_rt_structure_glows_make(short bsp_index, struct world_rt_source_mesh *ready)
{
	struct world_rt_source_mesh glows, part;
	long material, triangle, made_count = 0, triangles = 0;

	memset(&glows, 0, sizeof(glows));
	memset(&part, 0, sizeof(part));
	if (bsp_index < 0 || bsp_index >= WORLD_RT_BSPS || world_rt.bsps[bsp_index].glows)
		return;
	if (ready->vertices)
	{
		glows = *ready;
		memset(ready, 0, sizeof(*ready));
	}
	else if (world_rt_source_structure_glows(bsp_index, &glows) <= 0 || !world_rt_source_mesh_make(&glows) ||
		world_rt_source_structure_glows(bsp_index, &glows) <= 0)
		goto done;
	part.vertex_count = glows.triangle_count * 3;
	part.triangle_count = glows.triangle_count;
	part.material_count = 1;
	if (!world_rt_source_mesh_make(&part))
		goto done;
	world_rt.bsps[bsp_index].glows = calloc((size_t)glows.material_count, sizeof(*world_rt.bsps[bsp_index].glows));
	if (!world_rt.bsps[bsp_index].glows)
		goto done;
	for (material = 0; material < glows.material_count; material++)
	{
		struct world_rt_source_material const *source = &glows.materials[material];
		struct world_rt_structure_glow *out = &world_rt.bsps[bsp_index].glows[made_count];
		struct world_rt_source_map maps[4];
		struct world_rt_material made;
		unsigned char *owned = NULL;
		unsigned long id, size;
		long found;
		int map, new_one;

		memset(&out->glow, 0, sizeof(out->glow));
		if (!world_rt_source_glow_still(source->shader, NULL, &out->glow, maps))
			continue;
		part.vertex_count = part.triangle_count = 0;
		for (triangle = 0; triangle < glows.triangle_count; triangle++)
		{
			int corner;

			if (glows.triangle_materials[triangle] != material)
				continue;
			for (corner = 0; corner < 3; corner++)
			{
				part.vertices[part.vertex_count] = glows.vertices[glows.triangles[triangle][corner]];
				part.triangles[part.triangle_count][corner] = (unsigned long)part.vertex_count++;
			}
			world_rt_face_out(part.vertices, part.triangles[part.triangle_count]);
			part.triangle_materials[part.triangle_count++] = 0;
		}
		if (!part.triangle_count)
			continue;
		/* (every triangle the first geometry's: no ray tests it) */
		part.opaque_count = part.triangle_count;
		part.material_count = 1;
		part.materials[0] = *source;
		size = world_rt_blob_build(&part, &owned);
		found = size ? world_rt_material(source, &source->maps[WORLD_RT_MAP_LIGHTMAP], &made, &new_one) : -1;
		id = found >= 0 ? world_rt_id_take() : 0;
		if (!id)
		{
			world_rt_mesh_discard(owned);
			continue;
		}
		world_rt_mesh_submit(id, owned, size);
		world_rt.count_triangles += part.triangle_count;
		world_rt.render_bytes += (unsigned long long)part.triangle_count * WORLD_RT_TRIANGLE_BYTES;
		out->mesh = id;
		out->glow.material = (unsigned int)found;
		for (map = 0; map < 4; map++)
		{
			out->glow.slots[map] = maps[map].bitmap != -1 ? world_rt_slot(&maps[map], 0) : 0;
			if (out->glow.slots[map] && world_rt.slots)
				world_rt.slots[out->glow.slots[map]].eager = 1;
		}
		triangles += part.triangle_count;
		made_count++;
	}
	world_rt.bsps[bsp_index].glow_count = made_count;
	platform_log("world ao: the ray-traced scene's structure, BSP %d: %ld glow meshes (%ld additive triangles)",
		(int)bsp_index, made_count, triangles);
done:
	world_rt_source_mesh_free(&glows);
	world_rt_source_mesh_free(&part);
}

static struct world_ao_instance *world_rt_instance_add(long *count, unsigned long mesh, unsigned long owner,
	unsigned int kind);

/* the frame's structure glows: a GLOW instance of each of the BSP's glow
meshes, at the identity, owner 0, its pad's STILL_GLOW bit, with its
glow (the first of the frame's: the glows go in their instances' order) */
static void world_rt_structure_glows_add(long *count)
{
	static const float identity[3][4] = { { 1.0f, 0.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f, 0.0f },
		{ 0.0f, 0.0f, 1.0f, 0.0f } };
	short bsp_index = world_rt.bsp_index;
	long index;

	if (bsp_index < 0 || bsp_index >= WORLD_RT_BSPS || !world_rt.structure ||
		world_rt.structure != world_rt.bsps[bsp_index].render)
		return;
	if (!world_rt.glows)
		world_rt.glows = malloc(sizeof(*world_rt.glows) * WORLD_RT_GLOWS);
	if (!world_rt.glows)
		return;
	for (index = 0; index < world_rt.bsps[bsp_index].glow_count && world_rt.glow_count < WORLD_RT_GLOWS; index++)
	{
		struct world_rt_structure_glow const *glow = &world_rt.bsps[bsp_index].glows[index];
		struct world_ao_instance *instance = world_rt_instance_add(count, glow->mesh, 0, WORLD_RT_GLOW);

		if (!instance)
			return;
		memcpy(instance->transform, identity, sizeof(identity));
		instance->pad = WORLD_RT_INSTANCE_STILL_GLOW;
		world_rt.glows[world_rt.glow_count] = glow->glow;
		world_rt.glows[world_rt.glow_count].instance = (unsigned int)(*count - 1);
		world_rt.glow_count++;
	}
}

/* (as drawn) a BSP's render mesh (its opaque triangles, then its alpha-tested
ones and the transparent ones that let less than all light through; the other
transparent ones counted and left out), plus its breakable panes and glows.
With set_active = 0 (initial map preload of inactive campaign BSPs), populates
world_rt.bsps[bsp_index] without overwriting world_rt.structure or
world_rt.bsp_index. Returns the triangle count uploaded, or 0 if skipped. */
static int world_rt_structure_render_bsp(short bsp_index, int set_active)
{
	struct world_rt_source_mesh mesh, ready = {0};
	char const *global = getenv("HALO_BSP_REFINE"), *v2 = getenv("HALO_BSP_REFINE_V2");
	unsigned char *owned = NULL;
	long count, expected;
	unsigned long id, size;
	unsigned long long started = platform_shared_clock_microseconds();

	if (bsp_index < 0 || bsp_index >= WORLD_RT_BSPS)
		return 0;
	memset(&mesh, 0, sizeof(mesh));
	expected = world_rt_source_structure_mesh(bsp_index, &mesh);
	if (expected <= 0 || expected > WORLD_RT_MESH_TRIANGLES || !world_rt_source_mesh_make(&mesh))
	{
		world_rt_source_mesh_free(&mesh);
		return 0;
	}
	/* (past the budget: its collision mesh kept) */
	if (!world_rt_render_fits(expected, 0))
	{
		world_rt_source_mesh_free(&mesh);
		return 0;
	}
	count = world_rt_source_structure_mesh(bsp_index, &mesh);
	if (count == expected && (!global || (strcmp(global, "0") && strcmp(global, "off") && strcmp(global, "false"))) &&
		(!v2 || strcmp(v2, "0")) && !world_rt.bsps[bsp_index].glows)
	{
		/* The UNSC corridors also have BSPs without additive glows. */
		if (world_rt_source_structure_glows(bsp_index, &ready) <= 0 ||
			!world_rt_source_mesh_make(&ready) || world_rt_source_structure_glows(bsp_index, &ready) <= 0)
			world_rt_source_mesh_free(&ready);
		if (w14_recess_glows(&mesh, &ready))
			count = expected = mesh.triangle_count;
	}
	size = count == expected ? world_rt_blob_build(&mesh, &owned) : 0;
	id = size ? world_rt_id_take() : 0;
	if (!id)
	{
		world_rt_mesh_discard(owned);
		world_rt_source_mesh_free(&ready);
		world_rt_source_mesh_free(&mesh);
		return 0;
	}
	world_rt_mesh_submit(id, owned, size);
	world_rt.count_triangles += count;
	world_rt.render_bytes += (unsigned long long)count * WORLD_RT_TRIANGLE_BYTES;
	/* (in its collision mesh's place, which is let go of) */
	world_rt.bsps[bsp_index].render = id;
	if (set_active)
		world_rt.structure = id;
	if (world_rt.bsps[bsp_index].collision)
		halo_world_ao_mesh_release(world_rt.bsps[bsp_index].collision);
	world_rt.bsps[bsp_index].collision = 0;
	world_rt_panes_render(bsp_index);
	world_rt_structure_glows_make(bsp_index, &ready);
	world_rt_source_mesh_free(&ready);
	platform_log("world ao: the ray-traced scene's structure, BSP %d, as drawn: %ld "
		"triangles (collision %ld), %ld of them alpha-tested or transparent, %ld transparent left out; %ld vertices, %ld materials "
		"(%ld of the map's), %ld textures; %.0f KB, read in %.2f ms", (int)bsp_index, count,
		set_active ? world_rt.collision_count : 0L,
		count - mesh.opaque_count, mesh.left_out, mesh.vertex_count, mesh.material_count, world_rt.material_count,
		world_rt.slot_count > 0 ? world_rt.slot_count - 1 : 0, (double)size / 1024.0,
		(double)(platform_shared_clock_microseconds() - started) / 1000.0);
	world_rt_source_mesh_free(&mesh);
	return (int)count;
}

/* (as drawn) the active structure's render mesh in its collision mesh's place */
static void world_rt_structure_render(void)
{
	world_rt.render_due = 0;
	(void)world_rt_structure_render_bsp(world_rt.bsp_index, 1);
}

/* a point (or, rotation alone, a direction) by a row-major 3x4 */
static void world_rt_transformed(float const transform[3][4], float const in[3], int point, float out[3])
{
	int row;

	for (row = 0; row < 3; row++)
	{
		out[row] = transform[row][0] * in[0] + transform[row][1] * in[1] + transform[row][2] * in[2] +
			(point ? transform[row][3] : 0.0f);
	}
}

static void world_rt_unit(float vector[3])
{
	float length = sqrtf(vector[0] * vector[0] + vector[1] * vector[1] + vector[2] * vector[2]);

	if (length > 0.0f)
	{
		vector[0] /= length;
		vector[1] /= length;
		vector[2] /= length;
	}
}

int world_rt_triangle_node(struct world_rt_source_vertex const *a, struct world_rt_source_vertex const *b,
	struct world_rt_source_vertex const *c)
{
	struct world_rt_source_vertex const *corners[3];
	int major[3], corner;

	corners[0] = a;
	corners[1] = b;
	corners[2] = c;
	for (corner = 0; corner < 3; corner++)
		major[corner] = corners[corner]->weight >= 0.5f ? corners[corner]->nodes[0] : corners[corner]->nodes[1];
	/* (two corners' node, else the first's) */
	return major[1] == major[2] ? major[1] : major[0];
}

void world_rt_face_out(struct world_rt_source_vertex const *vertices, unsigned long triangle[3])
{
	float const *a = vertices[triangle[0]].position, *b = vertices[triangle[1]].position, *c = vertices[triangle[2]].position;
	float u[3], v[3], facing = 0.0f;
	int k;

	for (k = 0; k < 3; k++)
	{
		u[k] = b[k] - a[k];
		v[k] = c[k] - a[k];
	}
	for (k = 0; k < 3; k++)
	{
		float cross = u[(k + 1) % 3] * v[(k + 2) % 3] - u[(k + 2) % 3] * v[(k + 1) % 3];

		facing += cross * (vertices[triangle[0]].normal[k] + vertices[triangle[1]].normal[k] +
			vertices[triangle[2]].normal[k]);
	}
	if (facing < 0.0f)
	{
		unsigned long swap = triangle[1];

		triangle[1] = triangle[2];
		triangle[2] = swap;
	}
}

/* (as drawn) a skinned definition's mesh: its model's
whole, in its model's space, turned to face as its normals do, with each
vertex's nodes and weight after it, then its nodes' count and default
inverses, with which the renderer poses its objects from their nodes'
frames (halo_world_rt_skinned_mesh). Its triangles (0 none) */
#ifndef HARNESS_H
extern int world_rt_source_detail_lod_tier(long definition, short detail);
extern char const *world_rt_source_model_name(long definition);
extern int world_rt_source_is_fp_model(long definition);
#endif

static unsigned int world_rt_tag_hash_folded(char const *name)
{
	unsigned int h = 2166136261u;

	if (!name)
		return 0u;
	while (*name)
	{
		unsigned char c = (unsigned char)*name++;

		if (c == '\\')
			c = '/';
		else if (c >= 'A' && c <= 'Z')
			c = (unsigned char)(c - 'A' + 'a');
		h ^= (unsigned int)c;
		h *= 16777619u;
	}
	return h;
}

static void world_rt_header_stamp_meta(struct world_rt_mesh_header *header, long definition, short detail,
	int skinned, int node_index, unsigned int whole_tris, unsigned int whole_nodes, int has_rigid_ext)
{
	int lod_tier = 0;
	int is_fp = 0;
	char const *model_name = NULL;
	unsigned int tag_hash = 0u;
	unsigned int node_bits;

	if (!header)
		return;
#ifndef HARNESS_H
	lod_tier = world_rt_source_detail_lod_tier(definition, detail);
	model_name = world_rt_source_model_name(definition);
	is_fp = world_rt_source_is_fp_model(definition);
#else
	(void)definition;
	(void)detail;
#endif
	if (lod_tier < 0)
		lod_tier = 0;
	if (lod_tier > 14)
		lod_tier = 14;
	if (model_name && model_name[0])
		tag_hash = world_rt_tag_hash_folded(model_name);
	node_bits = (node_index >= 0 && node_index < 1023) ? (unsigned int)node_index : 0x3FFu;
	/* Backward-compatible metadata in reserved pad[4] (0x5732 = "W2" magic;
	 * old .rt2 recordings have pad[0..3] == 0). Bit 17 of pad[3] indicates
	 * a versioned trailing struct world_rt_rigid_ext on rigid uploads. */
	header->pad[0] = (WORLD_RT_MESH_META_MAGIC << 16) | (((unsigned int)lod_tier & 0xFu) << 12) |
		((skinned ? 2u : 1u) << 10) | node_bits;
	header->pad[1] = whole_tris;
	header->pad[2] = tag_hash;
	header->pad[3] = (whole_nodes & 0xFFFFu) |
		(is_fp ? WORLD_RT_MESH_META_FLAG_FP : 0u) |
		(has_rigid_ext ? WORLD_RT_MESH_META_FLAG_RIGID_EXT : 0u);
}

static long world_rt_definition_skinned(long definition, struct world_rt_source_mesh *mesh, float (*inverses)[3][4],
	struct world_rt_definition *entry)
{
	unsigned long size, id, skin_size = (unsigned long)mesh->vertex_count * 8 + 4 +
		(unsigned long)entry->node_count * sizeof(*inverses);
	unsigned int node_count = (unsigned int)entry->node_count;
	unsigned char *grown;
	long index;

	for (index = 0; index < mesh->triangle_count; index++)
		world_rt_face_out(mesh->vertices, mesh->triangles[index]);
	size = world_rt_blob(mesh);
	if (!size)
		return 0;
	world_rt_header_stamp_meta((struct world_rt_mesh_header *)world_rt.blob, definition, entry->detail,
		1, -1, (unsigned int)mesh->triangle_count, (unsigned int)entry->node_count, 0);
	if (size + skin_size > world_rt.blob_capacity)
	{
		grown = realloc(world_rt.blob, size + skin_size);
		if (!grown)
			return 0;
		world_rt.blob = grown;
		world_rt.blob_capacity = size + skin_size;
	}
	for (index = 0; index < mesh->vertex_count; index++)
	{
		struct world_rt_source_vertex const *vertex = &mesh->vertices[index];
		unsigned int nodes = (unsigned int)(vertex->nodes[0] < entry->node_count ? vertex->nodes[0] : 0) |
			(unsigned int)(vertex->nodes[1] < entry->node_count ? vertex->nodes[1] : 0) << 8;

		memcpy(world_rt.blob + size + index * 8, &nodes, 4);
		memcpy(world_rt.blob + size + index * 8 + 4, &vertex->weight, 4);
	}
	memcpy(world_rt.blob + size + (unsigned long)mesh->vertex_count * 8, &node_count, 4);
	memcpy(world_rt.blob + size + (unsigned long)mesh->vertex_count * 8 + 4, inverses,
		(size_t)node_count * sizeof(*inverses));
	id = node_count > 0 && node_count <= WORLD_RT_NODES ? world_rt_id_take() : 0;
	if (!id)
		return 0;
	halo_world_rt_skinned_mesh(id, world_rt.blob, size + skin_size);
#ifndef HARNESS_H
	if (mesh->parts && mesh->part_count > 0)
		halo_world_rt_skinned_parts(id, mesh->parts, (unsigned long)mesh->part_count);
#endif
	world_rt.count_triangles += mesh->triangle_count;
	entry->meshes[0] = (unsigned short)id;
	entry->skinned = 1;
	entry->drawn = 1;
	entry->triangles = mesh->triangle_count;
	return mesh->triangle_count;
}

/* ---------- object lamps: none (an object's glow is the light tree's) */

unsigned char const *world_rt_lamp_sides(void)
{
	static const unsigned char none[1];

	return none;
}

long world_rt_lamps(float const (**corners)[9], float const (**radiance)[3], unsigned long const **owners)
{
	*corners = NULL;
	*radiance = NULL;
	*owners = NULL;
	return 0;
}

/* ---------- glows (display.ray_traced_lighting: the light tree's emitters
of an object's additive parts, GLOW instances) */

static struct world_ao_instance *world_rt_instance_add(long *count, unsigned long mesh, unsigned long owner,
	unsigned int kind);

/* (as drawn) a definition's additive parts' meshes (world_rt_source_model_
glows), emitters alone: each node's triangles of one material (on their
corners' major node, in its space by its default inverse, as its render
mesh's are; a skinned model's alike, its glow a rigid part of the node it
follows), turned to face as their normals do; a material drawn from both
sides twice, the second facing the other way (the light tree's emitters
light their front side). A material whose draw the light tree cannot run
(world_rt_source_glow) has none */
static void world_rt_definition_glows(long definition, struct world_rt_definition *entry, float (*inverses)[3][4])
{
	struct world_rt_source_mesh glows, part;
	signed char *nodes = NULL;
	long *stamps = NULL, *remap = NULL, triangle, material;

	memset(&glows, 0, sizeof(glows));
	memset(&part, 0, sizeof(part));
	if (world_rt_source_model_glows(definition, entry->detail, &glows) <= 0 || !world_rt_source_mesh_make(&glows) ||
		world_rt_source_model_glows(definition, entry->detail, &glows) <= 0)
		goto done;
	/* (room for each triangle twice: a two-sided one's other side, its
	corners its own) */
	part.vertex_count = 2 * glows.triangle_count * 3;
	part.triangle_count = 2 * glows.triangle_count;
	part.material_count = 1;
	nodes = malloc((size_t)glows.triangle_count);
	stamps = malloc(sizeof(*stamps) * (size_t)glows.vertex_count);
	remap = malloc(sizeof(*remap) * (size_t)glows.vertex_count);
	if (!nodes || !stamps || !remap || !world_rt_source_mesh_make(&part))
		goto done;
	for (triangle = 0; triangle < glows.triangle_count; triangle++)
	{
		int node = world_rt_triangle_node(&glows.vertices[glows.triangles[triangle][0]],
			&glows.vertices[glows.triangles[triangle][1]], &glows.vertices[glows.triangles[triangle][2]]);

		nodes[triangle] = (signed char)(node >= 0 && node < entry->node_count ? node : 0);
	}
	for (material = 0; material < glows.material_count; material++)
	{
		struct world_rt_source_material const *source = &glows.materials[material];
		struct world_rt_source_map maps[4];
		struct world_rt_glow probe;
		int two_sided = (source->flags & WORLD_RT_MATERIAL_TWO_SIDED) != 0, map;
		short node_index;

		if (!world_rt_source_glow(source->shader, NULL, &probe, maps))
			continue;
		for (node_index = 0; node_index < entry->node_count; node_index++)
		{
			struct world_rt_glow_mesh *grown;
			struct world_rt_material made;
			unsigned char *owned = NULL;
			unsigned long id, size;
			long found;
			int side, new_one;

			part.vertex_count = part.triangle_count = 0;
			memset(stamps, 0xFF, sizeof(*stamps) * (size_t)glows.vertex_count);
			for (side = 0; side < 1 + two_sided; side++)
			{
				for (triangle = 0; triangle < glows.triangle_count; triangle++)
				{
					int corner;

					if (glows.triangle_materials[triangle] != material || nodes[triangle] != node_index)
						continue;
					for (corner = 0; corner < 3; corner++)
					{
						unsigned long vertex = glows.triangles[triangle][corner];
						struct world_rt_source_vertex *out = &part.vertices[part.vertex_count];

						if (!side && stamps[vertex] == node_index)
						{
							part.triangles[part.triangle_count][corner] = (unsigned long)remap[vertex];
							continue;
						}
						*out = glows.vertices[vertex];
						world_rt_transformed(inverses[node_index], glows.vertices[vertex].position, 1, out->position);
						world_rt_transformed(inverses[node_index], glows.vertices[vertex].normal, 0, out->normal);
						world_rt_transformed(inverses[node_index], glows.vertices[vertex].tangent, 0, out->tangent);
						world_rt_transformed(inverses[node_index], glows.vertices[vertex].binormal, 0, out->binormal);
						world_rt_unit(out->normal);
						world_rt_unit(out->tangent);
						world_rt_unit(out->binormal);
						/* (the other side's: its normal turned) */
						if (side)
						{
							out->normal[0] = -out->normal[0];
							out->normal[1] = -out->normal[1];
							out->normal[2] = -out->normal[2];
						}
						else
						{
							stamps[vertex] = node_index;
							remap[vertex] = part.vertex_count;
						}
						part.triangles[part.triangle_count][corner] = (unsigned long)part.vertex_count++;
					}
					world_rt_face_out(part.vertices, part.triangles[part.triangle_count]);
					part.triangle_materials[part.triangle_count++] = 0;
				}
			}
			if (!part.triangle_count)
				continue;
			/* (every triangle the first geometry's: no ray tests it) */
			part.opaque_count = part.triangle_count;
			part.material_count = 1;
			part.materials[0] = *source;
			size = world_rt_blob_build(&part, &owned);
			found = size ? world_rt_material(source, &source->maps[WORLD_RT_MAP_LIGHTMAP], &made, &new_one) : -1;
			id = found >= 0 ? world_rt_id_take() : 0;
			if (!id)
			{
				world_rt_mesh_discard(owned);
				continue;
			}
			grown = realloc(entry->glows, sizeof(*entry->glows) * (size_t)(entry->glow_count + 1));
			if (!grown)
			{
				world_rt_mesh_discard(owned);
				continue;
			}
			world_rt_mesh_submit(id, owned, size);
			world_rt.count_triangles += part.triangle_count;
			world_rt.render_bytes += (unsigned long long)part.triangle_count * WORLD_RT_TRIANGLE_BYTES;
			entry->glows = grown;
			grown = &entry->glows[entry->glow_count++];
			grown->node = node_index;
			grown->region = source->region;
			grown->mesh = (unsigned short)id;
			grown->material = found;
			grown->shader = source->shader;
			for (map = 0; map < 4; map++)
			{
				grown->slots[map] = maps[map].bitmap != -1 ? world_rt_slot(&maps[map], 0) : 0;
				if (grown->slots[map] && world_rt.slots)
					world_rt.slots[grown->slots[map]].eager = 1;
			}
		}
	}
	if (entry->glow_count > 0)
		platform_log("world ao: the ray-traced scene's %s: %ld glow meshes", world_rt_source_name(definition),
			entry->glow_count);
done:
	world_rt_source_mesh_free(&glows);
	world_rt_source_mesh_free(&part);
	free(nodes);
	free(stamps);
	free(remap);
}

/* an object's glows this frame: a GLOW instance of each of its additive
parts' meshes on its node as drawn (its region standing, at the
permutation it was made of), with its glow as the object draws it now
(world_rt_source_glow); the object then glows (world_rt_object_glows) */
static void world_rt_glows_add(struct world_rt_definition const *definition, long object_id, unsigned long owner,
	short node_count, long *count, unsigned char *inst_node)
{
	struct world_rt_source_shading shading;
	int shaded = world_rt_source_shading(object_id, &shading);
	unsigned long slot = (unsigned long)object_id & 0xffffu;
	long index;

	if (!world_rt.glows)
		world_rt.glows = malloc(sizeof(*world_rt.glows) * WORLD_RT_GLOWS);
	if (!world_rt.glows)
		return;
	for (index = 0; index < definition->glow_count; index++)
	{
		struct world_rt_glow_mesh const *mesh = &definition->glows[index];
		struct world_rt_glow *glow = &world_rt.glows[world_rt.glow_count];
		struct world_rt_source_map maps[4];
		struct world_ao_instance *instance;

		if (mesh->node >= node_count || world_rt.glow_count >= WORLD_RT_GLOWS)
			continue;
		if (shaded && mesh->region >= 0 && mesh->region < 8 &&
			((shading.destroyed & (1u << mesh->region)) || (signed char)shading.permutations[mesh->region] < 0))
			continue;
		memset(glow, 0, sizeof(*glow));
		if (!world_rt_source_glow(mesh->shader, shaded ? &shading : NULL, glow, maps))
			continue;
		instance = world_rt_instance_add(count, mesh->mesh, owner, WORLD_RT_GLOW);
		if (!instance)
			return;
		if (inst_node)
			inst_node[*count - 1] = (unsigned char)mesh->node;
		else
			world_rt_transform(&world_rt.frames[mesh->node], instance->transform);
		glow->instance = (unsigned int)(*count - 1);
		glow->material = (unsigned int)mesh->material;
		memcpy(glow->slots, mesh->slots, sizeof(glow->slots));
		world_rt.glow_count++;
		if (slot < WORLD_RT_TRACED)
		{
			world_rt.glow_id[slot] = (unsigned long)object_id;
			world_rt.glow_frame[slot] = world_rt.frame;
		}
	}
}

/* the frame's glows handed to the renderer as they change (the renderer
keeps the last) */
static void world_rt_glows_send(void)
{
	if (!world_rt.sent_glows)
		world_rt.sent_glows = malloc(sizeof(*world_rt.sent_glows) * WORLD_RT_GLOWS);
	if (world_rt.sent_glows && world_rt.glows_sent && world_rt.glow_count == world_rt.sent_glow_count &&
		(!world_rt.glow_count || !memcmp(world_rt.glows, world_rt.sent_glows,
			sizeof(*world_rt.glows) * (size_t)world_rt.glow_count)))
		return;
	if (world_rt.glow_count)
		halo_world_rt_glows(world_rt.glows, (unsigned long)world_rt.glow_count);
	world_rt.glows_sent = world_rt.sent_glows != NULL;
	if (world_rt.sent_glows && world_rt.glow_count)
		memcpy(world_rt.sent_glows, world_rt.glows, sizeof(*world_rt.glows) * (size_t)world_rt.glow_count);
	world_rt.sent_glow_count = world_rt.glow_count;
}

/* (as drawn) a definition's model's render mesh as drawn,
split by node: each triangle on its corners' major node (two corners', else
the first's; a joint's blended corners held so), its vertices in that
node's space (its default inverse), turned to face as its normals do, a
mesh for each node that has some (entry's meshes). Its triangles made (0:
none, its collision meshes then) */
static long world_rt_definition_render(long definition, struct world_rt_definition *entry)
{
	struct world_rt_source_mesh mesh, part;
	float (*inverses)[3][4] = NULL;
	signed char *nodes = NULL;
	long *stamps = NULL, *remap = NULL, expected, count, triangle, made = 0;
	short node_index;

	memset(&mesh, 0, sizeof(mesh));
	memset(&part, 0, sizeof(part));
	world_rt.render_why = "its model gives no render mesh";
	expected = world_rt_source_model_mesh(definition, entry->detail, &mesh, NULL);
	if (expected > WORLD_RT_MESH_TRIANGLES)
		world_rt.render_why = "its render mesh has too many triangles";
	if (expected <= 0 || expected > WORLD_RT_MESH_TRIANGLES || !world_rt_source_mesh_make(&mesh))
	{
		/* (a model drawn by its additive parts alone, no surface of its own
		to trace: its glows all the same, on its nodes. a30's beam emitter
		is its beam and nothing else, and lit nothing) */
		if (expected == 0 && (inverses = malloc(sizeof(*inverses) * WORLD_RT_NODES)) != NULL)
		{
			world_rt_source_model_mesh(definition, entry->detail, &mesh, inverses);
			world_rt_definition_glows(definition, entry, inverses);
		}
		goto done;
	}
	world_rt.render_why = "its render mesh not read whole";
	inverses = malloc(sizeof(*inverses) * WORLD_RT_NODES);
	count = inverses ? world_rt_source_model_mesh(definition, entry->detail, &mesh, inverses) : 0;
	/* (past the budget: its collision meshes; a skinned one's own is
	counted as each object of it is posed) */
	if (count == expected)
		world_rt.render_why = "past the budget";
	if (count != expected || (!world_rt_blended(mesh.vertices, mesh.vertex_count) && !world_rt_render_fits(count, 0)))
		goto done;
	world_rt.render_why = "no node's triangles made";
	part.vertex_count = mesh.vertex_count;
	part.triangle_count = mesh.triangle_count;
	part.material_count = mesh.material_count;
	nodes = malloc((size_t)mesh.triangle_count);
	stamps = malloc(sizeof(*stamps) * (size_t)mesh.vertex_count);
	remap = malloc(sizeof(*remap) * (size_t)mesh.vertex_count);
	if (!nodes || !stamps || !remap || !world_rt_source_mesh_make(&part))
		goto done;
	free(part.materials);
	part.materials = mesh.materials;
	/* (its additive transparent parts, the GLOW instances' meshes) */
	world_rt_definition_glows(definition, entry, inverses);
	/* (a model whose joints blend two nodes: one skinned mesh, posed and
	refit for each object; its self-illuminated parts the light tree's
	emitters, read from its skinning as each object of it is posed) */
	if (world_rt_blended(mesh.vertices, mesh.vertex_count))
	{
		made = world_rt_definition_skinned(definition, &mesh, inverses, entry);
		goto done;
	}
	for (triangle = 0; triangle < mesh.triangle_count; triangle++)
	{
		int node = world_rt_triangle_node(&mesh.vertices[mesh.triangles[triangle][0]],
			&mesh.vertices[mesh.triangles[triangle][1]], &mesh.vertices[mesh.triangles[triangle][2]]);

		nodes[triangle] = (signed char)(node >= 0 && node < entry->node_count ? node : 0);
	}
	memset(stamps, 0xFF, sizeof(*stamps) * (size_t)mesh.vertex_count);
	for (node_index = 0; node_index < entry->node_count; node_index++)
	{
		unsigned char *owned = NULL;
		unsigned long id, size;

		part.vertex_count = part.triangle_count = part.opaque_count = 0;
		part.material_count = mesh.material_count;
		for (triangle = 0; triangle < mesh.triangle_count; triangle++)
		{
			int corner;

			if (nodes[triangle] != node_index)
				continue;
			for (corner = 0; corner < 3; corner++)
			{
				unsigned long vertex = mesh.triangles[triangle][corner];

				if (stamps[vertex] != node_index)
				{
					struct world_rt_source_vertex *out = &part.vertices[part.vertex_count];

					*out = mesh.vertices[vertex];
					world_rt_transformed(inverses[node_index], mesh.vertices[vertex].position, 1, out->position);
					world_rt_transformed(inverses[node_index], mesh.vertices[vertex].normal, 0, out->normal);
					world_rt_transformed(inverses[node_index], mesh.vertices[vertex].tangent, 0, out->tangent);
					world_rt_transformed(inverses[node_index], mesh.vertices[vertex].binormal, 0, out->binormal);
					world_rt_unit(out->normal);
					world_rt_unit(out->tangent);
					world_rt_unit(out->binormal);
					stamps[vertex] = node_index;
					remap[vertex] = part.vertex_count++;
				}
				part.triangles[part.triangle_count][corner] = (unsigned long)remap[vertex];
			}
			world_rt_face_out(part.vertices, part.triangles[part.triangle_count]);
			part.triangle_materials[part.triangle_count] = mesh.triangle_materials[triangle];
			part.opaque_count += triangle < mesh.opaque_count;
			part.triangle_count++;
		}
		if (!part.triangle_count)
			continue;
		size = world_rt_blob_build_ex(&part, &owned, inverses[node_index]);
		id = size ? world_rt_id_take() : 0;
		if (!id)
		{
			world_rt_mesh_discard(owned);
			continue;
		}
		world_rt_header_stamp_meta((struct world_rt_mesh_header *)(owned ? owned : world_rt.blob),
			definition, entry->detail, 0, (int)node_index,
			(unsigned int)mesh.triangle_count, (unsigned int)entry->node_count, 1);
		world_rt_mesh_submit(id, owned, size);
		world_rt.count_triangles += part.triangle_count;
		entry->meshes[node_index] = (unsigned short)id;
		made += part.triangle_count;
	}
	entry->drawn = made > 0;
	entry->triangles = made;
	world_rt.render_bytes += (unsigned long long)made * WORLD_RT_TRIANGLE_BYTES;
done:
	if (part.materials == mesh.materials)
		part.materials = NULL;
	world_rt_source_mesh_free(&part);
	world_rt_source_mesh_free(&mesh);
	free(inverses);
	free(nodes);
	free(stamps);
	free(remap);
	return made;
}

/* a definition's nodes' collision meshes into meshes (0 none), and with
permuted each node's other permutations' (a region's other pieces: the
object has one of them at a time, as its collision tests take it,
world_proxies_source_permutations; *any_permuted whether any node has
them); their triangles (the first permutation's) */
static long world_rt_collision_meshes(long definition, short node_count, unsigned short *meshes,
	unsigned short (*permuted)[WORLD_RT_PERMUTATIONS - 1], short *any_permuted)
{
	short node_index;
	long triangles = 0;

	for (node_index = 0; node_index < node_count; node_index++)
	{
		short permutations = permuted ? world_rt_source_node_permutations(definition, node_index) : 1, permutation;

		for (permutation = 0; permutation < permutations && permutation < WORLD_RT_PERMUTATIONS; permutation++)
		{
			long count = world_rt_source_node(definition, node_index, permutation, NULL, 0);
			unsigned short mesh;

			if (count <= 0 || count > WORLD_RT_MESH_TRIANGLES || !world_rt_room(count))
				continue;
			count = world_rt_source_node(definition, node_index, permutation, world_rt.triangles, count);
			world_rt_orient(world_rt.triangles, count, WORLD_RT_ORIENT_LEAST);
			mesh = (unsigned short)world_rt_mesh_send(count);
			if (permutation == 0)
			{
				meshes[node_index] = mesh;
				triangles += mesh ? count : 0;
			}
			else
			{
				permuted[node_index][permutation - 1] = mesh;
				*any_permuted = 1;
			}
		}
	}
	return triangles;
}

/* a definition's meshes at a detail (world_rt_source_detail's; as drawn
alone: the collision meshes have none), made as it is first drawn at it
(NULL: none can be kept) */
static struct world_rt_definition *world_rt_definition(long definition, short detail)
{
	unsigned long slot;
	struct world_rt_definition *entry;
	long probes;
	int any = 0, item = 0;
	long triangles = 0;

	if (!world_rt.definitions)
	{
		world_rt.definitions = malloc(sizeof(*world_rt.definitions) * WORLD_RT_DEFINITIONS);
		if (!world_rt.definitions)
			return NULL;
		for (probes = 0; probes < WORLD_RT_DEFINITIONS; probes++)
			world_rt.definitions[probes].definition = -1;
	}
	if (!world_rt.render_geometry)
		detail = 0;
	{
		unsigned char mode = world_rt.render_geometry ? 1u : 0u;

		slot = (((unsigned long)definition + (unsigned long)detail * 40503UL +
			(unsigned long)mode * 1315423911UL) * 2654435761UL) & (WORLD_RT_DEFINITIONS - 1);
		for (probes = 0; probes < WORLD_RT_DEFINITIONS; probes++, slot = (slot + 1) & (WORLD_RT_DEFINITIONS - 1))
		{
			entry = &world_rt.definitions[slot];
			if (entry->definition == definition && entry->detail == detail && entry->render_geometry == mode)
				return entry;
			if (entry->definition == -1)
				break;
		}
		if (probes == WORLD_RT_DEFINITIONS)
			return NULL;
		memset(entry, 0, sizeof(*entry));
		entry->definition = definition;
		entry->detail = detail;
		entry->render_geometry = mode;
	}
	entry->node_count = world_rt_source_definition(definition, entry->sphere, &item);
	if (entry->node_count > WORLD_RT_NODES)
		entry->node_count = WORLD_RT_NODES;
	/* (as drawn: its model's render mesh, a mesh for each node; its
	collision meshes where it has none, or past the budget) */
	world_rt.render_why = NULL;
	if (entry->node_count > 0 && world_rt.render_geometry)
		triangles = world_rt_definition_render(definition, entry);
	any = triangles > 0;
	if (!any)
		triangles = world_rt_collision_meshes(definition, entry->node_count, entry->meshes, entry->permuted,
			&entry->any_permuted);
	any = triangles > 0;
	/* (none: an item's model's render mesh as drawn, a grenade's say: the
	box about its bounding sphere, far larger than a grenade, cast a square
	shadow about each one lying on the ground) */
	if (!any && item && entry->node_count > 0 && !world_rt.render_geometry)
	{
		triangles = world_rt_definition_render(definition, entry);
		any = triangles > 0;
	}
	/* (still none: its box about its bounding sphere, on its first node) */
	if (!any && item && entry->node_count > 0 && entry->sphere[3] > 0.0f && entry->sphere[3] <= WORLD_RT_BOX_LARGEST)
	{
		if (!world_rt.box && world_rt_room(12))
		{
			world_rt_box(world_rt.triangles);
			world_rt.box = world_rt_mesh_send(12);
		}
		entry->boxed = world_rt.box != 0;
	}
	/* (one drawn but made of its collision geometry or a box, said: the
	light pass's surfaces (lt2's vis, its bake's hits) have no record of
	those, so its pixels go unlit there; why, as definition_render found) */
	if (world_rt.render_geometry && entry->node_count > 0 && !entry->drawn && world_rt.undrawn_said < 64)
	{
		world_rt.undrawn_said++;
		platform_log("world ao: the ray-traced scene's %s (detail %d): no mesh as drawn (%s): %s",
			world_rt_source_name(definition), (int)detail, world_rt.render_why ? world_rt.render_why : "not asked",
			entry->boxed ? "its box" : any ? "its collision geometry" : "nothing");
	}
	/* (measuring) */
	if (world_rt.counts_wanted > 0)
		platform_log("world ao: the ray-traced scene's %s: %d nodes, %ld triangles%s%s", world_rt_source_name(definition),
			(int)entry->node_count, triangles, entry->boxed ? ", its box" : "", entry->drawn ? ", as drawn" : "");
	return entry;
}

/* ---------- the frame */

static struct world_ao_instance *world_rt_instance_add(long *count, unsigned long mesh, unsigned long owner,
	unsigned int kind)
{
	struct world_ao_instance *instance;

	if (*count >= WORLD_RT_INSTANCES)
		return NULL;
	if (world_rt.instance_objects)
	{
		world_rt.instance_objects[*count][0] = world_rt.adding_object;
		world_rt.instance_objects[*count][1] = world_rt.adding_definition;
	}
	if (world_rt.instance_glows)
		world_rt.instance_glows[*count] = 0;
	instance = &world_rt.instances[(*count)++];
	memset(instance, 0, sizeof(*instance));
	instance->mesh = (unsigned int)mesh;
	instance->owner = (unsigned int)owner;
	instance->kind = kind;
	return instance;
}

/* (measuring) the first-person body's pose: logged every 600 frames, how
often its nodes moved (they are the game's own, posed whether drawn or not) */
static void world_rt_player_posed(struct world_rt_pose const *pose)
{
	unsigned int nodes = pose->node_count < 4 ? pose->node_count : 4;

	if (world_rt.counts_wanted <= 0)
		return;
	world_rt.player_posed++;
	if (memcmp(world_rt.player_last, pose->transforms, nodes * sizeof(pose->transforms[0])))
		world_rt.player_moved++;
	memcpy(world_rt.player_last, pose->transforms, nodes * sizeof(pose->transforms[0]));
	if (world_rt.player_posed >= 600)
	{
		platform_log("world ao: the ray-traced scene's first-person body: posed %ld frames, its nodes moved in %ld",
			world_rt.player_posed, world_rt.player_moved);
		world_rt.player_posed = world_rt.player_moved = 0;
	}
}

/* a skinned object's pose: its nodes' frames as drawn (the renderer makes
the skinning transforms from them and its mesh's default inverses) */
static void world_rt_pose(struct world_rt_definition const *definition, unsigned long owner, unsigned long key,
	struct world_rt_pose *pose)
{
	short node_index;

	memset(pose, 0, 16);
	pose->mesh = definition->meshes[0];
	pose->owner = (unsigned int)owner;
	pose->node_count = (unsigned int)definition->node_count;
	pose->key = (unsigned int)key;
	for (node_index = 0; node_index < definition->node_count; node_index++)
		world_rt_transform(&world_rt.frames[node_index], pose->transforms[node_index]);
}

static unsigned int world_rt_shader_hash(long shader)
{
	unsigned int x = (unsigned int)shader;

	x ^= x >> 16;
	x *= 0x45d9f3bu;
	x ^= x >> 16;
	return x & (WORLD_RT_SHADER_HT_SIZE - 1);
}

static long world_rt_shader_ht_find(long shader)
{
	unsigned int slot = world_rt_shader_hash(shader);
	unsigned int probe;

	for (probe = 0; probe < WORLD_RT_SHADER_HT_SIZE; probe++)
	{
		unsigned int idx = (slot + probe) & (WORLD_RT_SHADER_HT_SIZE - 1);
		long key = world_rt.shader_ht_key[idx];

		if (key == shader)
			return world_rt.shader_ht_head[idx];
		if (key == -1)
			return -1;
	}
	return -1;
}

static struct world_rt_def_colour_entry const *world_rt_def_colour_lookup(long definition)
{
	unsigned int slot, probe;
	struct world_rt_def_colour_entry *entry;
	long raw_shaders[64], raw_count, s;

	if (!world_rt.def_colour_cache || definition == -1)
		return NULL;
	slot = ((unsigned int)definition * 2654435761u) & (WORLD_RT_DEF_COLOUR_HT_SIZE - 1u);
	for (probe = 0; probe < WORLD_RT_DEF_COLOUR_HT_SIZE; probe++)
	{
		unsigned int idx = (slot + probe) & (WORLD_RT_DEF_COLOUR_HT_SIZE - 1u);

		entry = &world_rt.def_colour_cache[idx];
		if (entry->definition == definition)
			return entry;
		if (entry->definition == -1)
		{
			entry->definition = definition;
			entry->count = 0;
			raw_count = world_rt_source_definition_shaders(definition, raw_shaders,
				(long)(sizeof(raw_shaders) / sizeof(raw_shaders[0])));
			for (s = 0; s < raw_count && entry->count < 64; s++)
			{
				long head = world_rt_shader_ht_find(raw_shaders[s]);

				if (head < 0)
					continue;
				entry->shaders[entry->count] = raw_shaders[s];
				entry->heads[entry->count] = head;
				entry->count++;
			}
			return entry;
		}
	}
	return NULL;
}

#if defined(HALO_GUEST) && !defined(HARNESS_H)
struct world_rt_colour_ctx
{
	double game_time;
};

static unsigned int world_rt_object_hash(long object)
{
	unsigned int x = (unsigned int)object;

	x ^= x >> 16;
	x *= 0x45d9f3bu;
	x ^= x >> 16;
	return x & (WORLD_RT_COLOUR_OBJ_HT_SIZE - 1);
}

static void world_rt_colour_worker(void *context, long begin, long end, int worker_index)
{
	struct world_rt_colour_ctx const *ctx = (struct world_rt_colour_ctx const *)context;
	long u;

	(void)worker_index;
	for (u = begin; u < end; u++)
	{
		struct world_rt_colour_unique *entry = &world_rt.colour_unique[u];
		struct world_rt_def_colour_entry const *def_entry = entry->def_entry;
		struct world_rt_source_shading shading;
		struct world_rt_source_shading const *shading_ptr = NULL;
		int shading_queried = 0;
		long shader;
		short pairs = 0;

		if (def_entry)
		{
			if (def_entry->count > 0)
			{
				shading_ptr = world_rt_source_shading(entry->object, &shading) ? &shading : NULL;
				shading_queried = 1;
			}
			for (shader = 0; shader < def_entry->count; shader++)
			{
				unsigned int si, cc;

				if (!world_rt_source_model_colours_with_shading(entry->object, def_entry->shaders[shader],
						ctx->game_time, shading_ptr, &si, &cc))
					continue;
				entry->pairs[pairs].head = def_entry->heads[shader];
				entry->pairs[pairs].si = si;
				entry->pairs[pairs].cc = cc;
				pairs++;
			}
		}
		else
		{
			long shaders[64];
			long shader_count = world_rt_source_definition_shaders(entry->definition, shaders,
				(long)(sizeof(shaders) / sizeof(shaders[0])));

			for (shader = 0; shader < shader_count; shader++)
			{
				long head = world_rt_shader_ht_find(shaders[shader]);
				unsigned int si, cc;

				if (head < 0)
					continue;
				if (!shading_queried)
				{
					shading_ptr = world_rt_source_shading(entry->object, &shading) ? &shading : NULL;
					shading_queried = 1;
				}
				if (!world_rt_source_model_colours_with_shading(entry->object, shaders[shader],
						ctx->game_time, shading_ptr, &si, &cc))
					continue;
				entry->pairs[pairs].head = head;
				entry->pairs[pairs].si = si;
				entry->pairs[pairs].cc = cc;
				pairs++;
			}
		}
		entry->pair_count = pairs;
	}
}
#endif

/* the frame's instances' colours (world_rt.h's halo_world_rt_instance_
colours): for each instance of an object drawn as its own meshes, each
model material of its model's shaders with the colours a draw of it takes
for that object now, so that a ray's hit on it evaluates it as drawn */
static void world_rt_instance_colours(long count)
{
	unsigned int *words;
	unsigned long total;
	long index, entries = 0, room = WORLD_RT_INSTANCE_COLOUR_ENTRIES, shaders[64], material, listed;
	double game_time = world_rt_source_game_time();
	int did_parallel = 0;

	if (!world_rt.eval_model || !world_rt.instance_objects || !world_rt.eval_shaders)
		return;
	if (!world_rt.colour_words)
		world_rt.colour_words = malloc(sizeof(unsigned int) * (size_t)(2 * WORLD_RT_INSTANCES + 3 * room));
	words = world_rt.colour_words;
	if (!words)
		return;
	/* (the map's model materials: rebuild O(1) shader map & definition cache
	only when material_count changes) */
	if (!world_rt.model_materials)
		world_rt.model_materials = malloc(sizeof(*world_rt.model_materials) * WORLD_RT_MATERIALS);
	if (!world_rt.shader_ht_key)
	{
		world_rt.shader_ht_key = malloc(sizeof(*world_rt.shader_ht_key) * WORLD_RT_SHADER_HT_SIZE);
		world_rt.shader_ht_material_count = -1;
	}
	if (!world_rt.shader_ht_head)
		world_rt.shader_ht_head = malloc(sizeof(*world_rt.shader_ht_head) * WORLD_RT_SHADER_HT_SIZE);
	if (!world_rt.shader_ht_tail)
		world_rt.shader_ht_tail = malloc(sizeof(*world_rt.shader_ht_tail) * WORLD_RT_SHADER_HT_SIZE);
	if (!world_rt.shader_mat_next)
		world_rt.shader_mat_next = malloc(sizeof(*world_rt.shader_mat_next) * WORLD_RT_MATERIALS);
	if (!world_rt.def_colour_cache)
	{
		world_rt.def_colour_cache = malloc(sizeof(*world_rt.def_colour_cache) * WORLD_RT_DEF_COLOUR_HT_SIZE);
		if (world_rt.def_colour_cache)
			world_rt.shader_ht_material_count = -1;
	}
	if (!world_rt.model_materials || !world_rt.shader_ht_key || !world_rt.shader_ht_head ||
		!world_rt.shader_ht_tail || !world_rt.shader_mat_next)
		return;
	if (world_rt.shader_ht_material_count != world_rt.material_count)
	{
		memset(world_rt.shader_ht_key, 0xff, sizeof(*world_rt.shader_ht_key) * WORLD_RT_SHADER_HT_SIZE);
		world_rt.model_material_count = 0;
		for (material = 0; material < world_rt.material_count && material < WORLD_RT_MATERIALS; material++)
		{
			if (world_rt.eval_model[material] && world_rt.eval_shaders[material] != -1)
			{
				long listed_idx = world_rt.model_material_count++;
				long shader_id = world_rt.eval_shaders[material];
				unsigned int slot = world_rt_shader_hash(shader_id);
				unsigned int probe;

				world_rt.model_materials[listed_idx] = material;
				world_rt.shader_mat_next[listed_idx] = -1;
				for (probe = 0; probe < WORLD_RT_SHADER_HT_SIZE; probe++)
				{
					unsigned int idx = (slot + probe) & (WORLD_RT_SHADER_HT_SIZE - 1);

					if (world_rt.shader_ht_key[idx] == -1)
					{
						world_rt.shader_ht_key[idx] = shader_id;
						world_rt.shader_ht_head[idx] = listed_idx;
						world_rt.shader_ht_tail[idx] = listed_idx;
						break;
					}
					if (world_rt.shader_ht_key[idx] == shader_id)
					{
						world_rt.shader_mat_next[world_rt.shader_ht_tail[idx]] = listed_idx;
						world_rt.shader_ht_tail[idx] = listed_idx;
						break;
					}
				}
			}
		}
		if (world_rt.def_colour_cache)
		{
			long d;

			for (d = 0; d < WORLD_RT_DEF_COLOUR_HT_SIZE; d++)
				world_rt.def_colour_cache[d].definition = -1;
		}
		world_rt.shader_ht_material_count = world_rt.material_count;
	}
	if (world_rt.model_material_count == 0)
	{
		if (count > 0)
			memset(words, 0, sizeof(unsigned int) * (size_t)(2 * count));
		did_parallel = 1;
	}
#if defined(HALO_GUEST) && !defined(HARNESS_H)
	if (!did_parallel && count >= 32 && render_workers_count() > 1)
	{
		if (!world_rt.colour_inst_unique)
			world_rt.colour_inst_unique = malloc(sizeof(*world_rt.colour_inst_unique) * WORLD_RT_INSTANCES);
		if (!world_rt.colour_obj_ht_key)
		{
			world_rt.colour_obj_ht_key = malloc(sizeof(*world_rt.colour_obj_ht_key) * WORLD_RT_COLOUR_OBJ_HT_SIZE);
			world_rt.colour_obj_ht_inited = 0;
		}
		if (!world_rt.colour_obj_ht_val)
			world_rt.colour_obj_ht_val = malloc(sizeof(*world_rt.colour_obj_ht_val) * WORLD_RT_COLOUR_OBJ_HT_SIZE);
		if (!world_rt.colour_obj_ht_touched)
			world_rt.colour_obj_ht_touched = malloc(sizeof(*world_rt.colour_obj_ht_touched) * WORLD_RT_INSTANCES);
		if (world_rt.colour_inst_unique && world_rt.colour_obj_ht_key &&
			world_rt.colour_obj_ht_val && world_rt.colour_obj_ht_touched)
		{
			long unique_count = 0, touched_count = 0, t;
			int ok = 1;

			if (!world_rt.colour_obj_ht_inited)
			{
				memset(world_rt.colour_obj_ht_key, 0xff,
					sizeof(*world_rt.colour_obj_ht_key) * WORLD_RT_COLOUR_OBJ_HT_SIZE);
				world_rt.colour_obj_ht_inited = 1;
			}
			for (index = 0; index < count; index++)
			{
				long object = world_rt.instance_objects[index][0];
				long definition = world_rt.instance_objects[index][1];
				struct world_rt_def_colour_entry const *def_entry;
				unsigned int slot, probe;
				short found_u = -1;

				if (index > 0 && object != -1 && object == world_rt.instance_objects[index - 1][0])
				{
					world_rt.colour_inst_unique[index] = -2;
					continue;
				}
				if (object == -1 || definition == -1)
				{
					world_rt.colour_inst_unique[index] = -1;
					continue;
				}
				def_entry = world_rt_def_colour_lookup(definition);
				if (def_entry && def_entry->count == 0)
				{
					world_rt.colour_inst_unique[index] = -1;
					continue;
				}
				slot = world_rt_object_hash(object);
				for (probe = 0; probe < WORLD_RT_COLOUR_OBJ_HT_SIZE; probe++)
				{
					unsigned int idx = (slot + probe) & (WORLD_RT_COLOUR_OBJ_HT_SIZE - 1);
					long key = world_rt.colour_obj_ht_key[idx];

					if (key == object)
					{
						found_u = world_rt.colour_obj_ht_val[idx];
						if (world_rt.instance_glows && world_rt.instance_glows[index])
							world_rt.colour_unique[found_u].has_glow = 1;
						break;
					}
					if (key == -1)
					{
						if (unique_count >= world_rt.colour_unique_capacity)
						{
							long next_cap = world_rt.colour_unique_capacity ? world_rt.colour_unique_capacity * 2 : 512;
							struct world_rt_colour_unique *grown;

							if (next_cap > WORLD_RT_INSTANCES)
								next_cap = WORLD_RT_INSTANCES;
							grown = realloc(world_rt.colour_unique, sizeof(*grown) * (size_t)next_cap);
							if (!grown)
							{
								ok = 0;
								break;
							}
							world_rt.colour_unique = grown;
							world_rt.colour_unique_capacity = next_cap;
						}
						found_u = (short)unique_count++;
						world_rt.colour_obj_ht_key[idx] = object;
						world_rt.colour_obj_ht_val[idx] = found_u;
						world_rt.colour_obj_ht_touched[touched_count++] = idx;
						world_rt.colour_unique[found_u].object = object;
						world_rt.colour_unique[found_u].definition = definition;
						world_rt.colour_unique[found_u].def_entry = def_entry;
						world_rt.colour_unique[found_u].first_instance = index;
						world_rt.colour_unique[found_u].has_glow =
							(unsigned char)(world_rt.instance_glows && world_rt.instance_glows[index] ? 1 : 0);
						world_rt.colour_unique[found_u].pair_count = 0;
						break;
					}
				}
				if (!ok)
					break;
				world_rt.colour_inst_unique[index] = found_u;
			}
			for (t = 0; t < touched_count; t++)
				world_rt.colour_obj_ht_key[world_rt.colour_obj_ht_touched[t]] = -1;
			if (ok && unique_count == 0)
			{
				if (count > 0)
					memset(words, 0, sizeof(unsigned int) * (size_t)(2 * count));
				did_parallel = 1;
			}
			else if (ok && unique_count >= 32)
			{
				struct world_rt_colour_ctx ctx;

				ctx.game_time = game_time;
				render_workers_parallel_for(unique_count, 16, world_rt_colour_worker, &ctx);
				for (index = 0; index < count; index++)
				{
					short u = world_rt.colour_inst_unique[index];
					long first = entries;

					if (u == -2)
					{
						words[2 * index] = words[2 * index - 2];
						words[2 * index + 1] = words[2 * index - 1];
						continue;
					}
					if (u >= 0)
					{
						struct world_rt_colour_unique const *entry = &world_rt.colour_unique[u];
						long object = entry->object;
						int glow_ok = world_rt.instance_glows && world_rt.instance_glows[index] &&
							((unsigned long)object & 0xffffu) < WORLD_RT_TRACED;
						short p;

						for (p = 0; p < entry->pair_count; p++)
						{
							unsigned int si = entry->pairs[p].si;
							unsigned int cc = entry->pairs[p].cc;

							for (listed = entry->pairs[p].head; listed != -1; listed = world_rt.shader_mat_next[listed])
							{
								material = world_rt.model_materials[listed];
								if (entries >= room)
								{
									if (!world_rt.colours_full_logged)
										platform_log("world ao: the ray-traced scene's instances' colours fill their %ld entries: "
											"the rest of the frame's left out", room);
									world_rt.colours_full_logged = 1;
									break;
								}
								words[2 * count + 3 * entries] = (unsigned int)material;
								words[2 * count + 3 * entries + 1] = si;
								words[2 * count + 3 * entries + 2] = cc;
								entries++;
								if ((si & 0xFFFFFFu) && glow_ok)
								{
									world_rt.glow_id[(unsigned long)object & 0xffffu] = (unsigned long)object;
									world_rt.glow_frame[(unsigned long)object & 0xffffu] = world_rt.frame;
								}
							}
						}
					}
					words[2 * index] = (unsigned int)first;
					words[2 * index + 1] = (unsigned int)(entries - first);
				}
				did_parallel = 1;
			}
		}
	}
#endif
	if (!did_parallel)
	for (index = 0; index < count; index++)
	{
		long object = world_rt.instance_objects[index][0], definition = world_rt.instance_objects[index][1];
		struct world_rt_def_colour_entry const *def_entry;
		struct world_rt_source_shading shading;
		struct world_rt_source_shading const *shading_ptr = NULL;
		int shading_queried = 0;
		long shader_count, shader, first = entries;

		/* (an object's later node's instance: its first's entries) */
		if (index > 0 && object != -1 && object == world_rt.instance_objects[index - 1][0])
		{
			words[2 * index] = words[2 * index - 2];
			words[2 * index + 1] = words[2 * index - 1];
			continue;
		}
		def_entry = (object != -1 && definition != -1) ? world_rt_def_colour_lookup(definition) : NULL;
		if (def_entry)
		{
			if (def_entry->count > 0)
			{
				shading_ptr = world_rt_source_shading(object, &shading) ? &shading : NULL;
				shading_queried = 1;
			}
			for (shader = 0; shader < def_entry->count; shader++)
			{
				unsigned int si, cc;

				if (!world_rt_source_model_colours_with_shading(object, def_entry->shaders[shader],
						game_time, shading_ptr, &si, &cc))
					continue;
				for (listed = def_entry->heads[shader]; listed != -1; listed = world_rt.shader_mat_next[listed])
				{
					material = world_rt.model_materials[listed];
					if (entries >= room)
					{
						if (!world_rt.colours_full_logged)
							platform_log("world ao: the ray-traced scene's instances' colours fill their %ld entries: "
								"the rest of the frame's left out", room);
						world_rt.colours_full_logged = 1;
						break;
					}
					words[2 * count + 3 * entries] = (unsigned int)material;
					words[2 * count + 3 * entries + 1] = si;
					words[2 * count + 3 * entries + 2] = cc;
					entries++;
					/* (a model material that glows on it now: the light tree's
					emitter, xgpu_vulkan_rt.c's rt_emitter_glows, the same test) */
					if ((si & 0xFFFFFFu) && world_rt.instance_glows && world_rt.instance_glows[index] &&
						((unsigned long)object & 0xffffu) < WORLD_RT_TRACED)
					{
						world_rt.glow_id[(unsigned long)object & 0xffffu] = (unsigned long)object;
						world_rt.glow_frame[(unsigned long)object & 0xffffu] = world_rt.frame;
					}
				}
			}
		}
		else if (object != -1 && definition != -1)
		{
			shader_count = world_rt_source_definition_shaders(definition, shaders,
				(long)(sizeof(shaders) / sizeof(shaders[0])));
			for (shader = 0; shader < shader_count; shader++)
			{
				long head = world_rt_shader_ht_find(shaders[shader]);
				unsigned int si, cc;

				if (head < 0)
					continue;
				if (!shading_queried)
				{
					shading_ptr = world_rt_source_shading(object, &shading) ? &shading : NULL;
					shading_queried = 1;
				}
				if (!world_rt_source_model_colours_with_shading(object, shaders[shader],
						game_time, shading_ptr, &si, &cc))
					continue;
				for (listed = head; listed != -1; listed = world_rt.shader_mat_next[listed])
				{
					material = world_rt.model_materials[listed];
					if (entries >= room)
					{
						if (!world_rt.colours_full_logged)
							platform_log("world ao: the ray-traced scene's instances' colours fill their %ld entries: "
								"the rest of the frame's left out", room);
						world_rt.colours_full_logged = 1;
						break;
					}
					words[2 * count + 3 * entries] = (unsigned int)material;
					words[2 * count + 3 * entries + 1] = si;
					words[2 * count + 3 * entries + 2] = cc;
					entries++;
					/* (a model material that glows on it now: the light tree's
					emitter, xgpu_vulkan_rt.c's rt_emitter_glows, the same test) */
					if ((si & 0xFFFFFFu) && world_rt.instance_glows && world_rt.instance_glows[index] &&
						((unsigned long)object & 0xffffu) < WORLD_RT_TRACED)
					{
						world_rt.glow_id[(unsigned long)object & 0xffffu] = (unsigned long)object;
						world_rt.glow_frame[(unsigned long)object & 0xffffu] = world_rt.frame;
					}
				}
			}
		}
		words[2 * index] = (unsigned int)first;
		words[2 * index + 1] = (unsigned int)(entries - first);
	}
	/* (handed only as they change: the renderer keeps the last) */
	total = (unsigned long)(2 * count + 3 * entries);
	if (!world_rt.sent_colours)
		world_rt.sent_colours = malloc(sizeof(unsigned int) * (size_t)(2 * WORLD_RT_INSTANCES + 3 * room));
	if (world_rt.sent_colours && world_rt.colours_sent && total == world_rt.sent_colour_count &&
		!memcmp(words, world_rt.sent_colours, total * sizeof(*words)))
		return;
	halo_world_rt_instance_colours(words, total);
	world_rt.colours_sent = world_rt.sent_colours != NULL;
	if (world_rt.sent_colours)
		memcpy(world_rt.sent_colours, words, total * sizeof(*words));
	world_rt.sent_colour_count = total;
}

/* max component delta ignored when diffing skinned poses (suppresses sub-mm
ragdoll micro-shiver without blocking real motion) */
#define WORLD_RT_POSE_EPSILON 5.0e-4f

/* whether a skinned pose's transforms agree with what was last handed (exact
bit-identical match when exact != 0, e.g. first-person viewmodels and hands
where sub-mm breathing motion spans multiple pixels; within
WORLD_RT_POSE_EPSILON otherwise, copying the sent transforms back into current
so slow motion accumulates without drifting) */
static int world_rt_pose_same(float const (*sent)[3][4], float (*current)[3][4], unsigned int node_count, int exact)
{
	float const *a = &sent[0][0][0];
	float *b = &current[0][0][0];
	unsigned int count = node_count * 12u, i;

	if (!memcmp(a, b, (size_t)count * sizeof(float)))
		return 1;
	if (exact)
		return 0;
	for (i = 0; i < count; i++)
	{
		if (!(fabsf(a[i] - b[i]) < WORLD_RT_POSE_EPSILON))
			return 0;
	}
	memcpy(b, a, (size_t)count * sizeof(float));
	return 1;
}

/* the frame's poses handed to the renderer: those whose nodes moved since
they were last handed (or new), by key; the last frame's then this one's */
static void world_rt_poses_send(long pose_count)
{
	struct world_rt_pose *swap;
	unsigned char *camo_swap;
	long index, last, other, changes = 0;

	if (!world_rt.sent_poses)
		world_rt.sent_poses = malloc(sizeof(*world_rt.sent_poses) * WORLD_RT_POSES);
	if (!world_rt.pose_changes)
		world_rt.pose_changes = malloc(sizeof(*world_rt.pose_changes) * WORLD_RT_POSES);
	if (!world_rt.sent_pose_camo)
	{
		world_rt.sent_pose_camo = malloc(WORLD_RT_POSES);
		if (world_rt.sent_pose_camo)
			memset(world_rt.sent_pose_camo, 0, WORLD_RT_POSES);
	}
	if (!world_rt.sent_poses || !world_rt.pose_changes)
		return;
	for (index = 0; index < pose_count; index++)
	{
		struct world_rt_pose const *pose = &world_rt.poses[index];
		int camo_changed = 0;

		/* (its last: at the same place, as a frame's objects mostly are, else
		found) */
		last = -1;
#if defined(HALO_GUEST) && !defined(HARNESS_H)
		if (world_rt.pose_diff_ready && world_rt.pose_diff_state && world_rt.pose_diff_state[index] == 1)
			continue;
		if (!(world_rt.pose_diff_ready && world_rt.pose_diff_state && world_rt.pose_diff_state[index] == 2))
#endif
		{
			if (index < world_rt.sent_pose_count && world_rt.sent_poses[index].key == pose->key)
				last = index;
			for (other = 0; last < 0 && other < world_rt.sent_pose_count; other++)
			{
				if (world_rt.sent_poses[other].key == pose->key)
					last = other;
			}
		}
		if (last >= 0 && world_rt.sent_pose_camo && world_rt.pose_camo &&
			world_rt.sent_pose_camo[last] != world_rt.pose_camo[index])
			camo_changed = 1;
		if (last >= 0 && !camo_changed && world_rt.sent_poses[last].mesh == pose->mesh &&
			world_rt.sent_poses[last].owner == pose->owner &&
			world_rt.sent_poses[last].node_count == pose->node_count &&
			world_rt_pose_same(world_rt.sent_poses[last].transforms, world_rt.poses[index].transforms,
				pose->node_count, pose->owner >= WORLD_RT_FIRST_PERSON_OWNER))
			continue;
		memcpy(&world_rt.pose_changes[changes], pose, 16 + pose->node_count * sizeof(pose->transforms[0]));
		memset(world_rt.pose_changes[changes].transforms[pose->node_count], 0,
			(WORLD_RT_NODES - pose->node_count) * sizeof(pose->transforms[0]));
		changes++;
	}
	if (changes)
		halo_world_rt_poses(world_rt.pose_changes, (unsigned long)changes);
	swap = world_rt.sent_poses;
	world_rt.sent_poses = world_rt.poses;
	world_rt.poses = swap;
	camo_swap = world_rt.sent_pose_camo;
	world_rt.sent_pose_camo = world_rt.pose_camo;
	world_rt.pose_camo = camo_swap;
	world_rt.sent_pose_count = pose_count;
}

/* each instance's facts for the renderer (#1699; xgpu_stream.h's WORLD_AO_MESH
_INSTANCE_FACTS), with the ray-traced lighting: its object's handle (0xFFFFFFFF
the structure, a first-person model), whether it can never move (the
structure; an object world_rt_source_still says so) and whether it is one
the level's lightmaps were made with (an object world_rt_source_placed
says so, which may move: lt2's bake keeps it as placed). Whether they are
made */
static int world_rt_instance_facts(long count)
{
	long index;
	int reuse = world_rt.instances_sent && world_rt.facts_valid && count == world_rt.sent_count &&
		world_rt.sent_instances != NULL;

	if (!lt_lights_pass_on() || !world_rt.instance_objects)
		return 0;
	if (!world_rt.facts)
		world_rt.facts = malloc(sizeof(*world_rt.facts) * WORLD_RT_INSTANCES);
	if (!world_rt.sent_facts)
	{
		world_rt.sent_facts = malloc(sizeof(*world_rt.sent_facts) * WORLD_RT_INSTANCES);
		reuse = 0;
	}
	if (!world_rt.facts || !world_rt.sent_facts)
		return 0;
	for (index = 0; index < count; index++)
	{
		long object = world_rt.instance_objects[index][0];
		unsigned int obj_u32 = object == -1 ? 0xFFFFFFFFu : (unsigned int)object;
		unsigned int kind = world_rt.instances[index].kind;
		int still;

		world_rt.facts[index][0] = obj_u32;
		if (reuse && world_rt.sent_facts[index][0] == obj_u32 &&
			world_rt.sent_instances[index].kind == kind)
		{
			world_rt.facts[index][1] = world_rt.sent_facts[index][1];
			continue;
		}
		still = kind == WORLD_RT_STRUCTURE && object == -1 ? 1 :
			kind == WORLD_RT_FIRST_PERSON || kind == WORLD_RT_PLAYER || kind == WORLD_RT_GLOW ||
			kind == WORLD_RT_CAMO || kind == WORLD_RT_INACTIVE ? 0 :
			world_rt_source_still(object);
		world_rt.facts[index][1] = (still ? WORLD_RT_FACT_STILL : 0u) |
			(kind == WORLD_RT_OBJECT && world_rt_source_placed(object) ? WORLD_RT_FACT_PLACED : 0u);
	}
	return 1;
}

/* the frame's instances handed to the renderer: the whole list where its
set changed (an instance's mesh, owner, kind or pad, or their count) or,
with the ray-traced lighting, its instances' facts did (each whole list
after its facts), else the moved ones' transforms alone, else nothing (the
renderer's scene stands) */
static void world_rt_instances_send(long count)
{
	long index, moves = 0;
	int whole = !world_rt.instances_sent || count != world_rt.sent_count;
	int facts = world_rt_instance_facts(count);

	if (!world_rt.sent_instances)
		world_rt.sent_instances = malloc(sizeof(*world_rt.sent_instances) * WORLD_RT_INSTANCES);
	if (!world_rt.moves)
		world_rt.moves = malloc(sizeof(*world_rt.moves) * WORLD_RT_INSTANCES);
	if (!world_rt.sent_instances || !world_rt.moves)
	{
		halo_world_ao_instances(world_rt.instances, (unsigned long)count);
		world_rt.instances_sent = 0;
		world_rt.facts_valid = 0;
		return;
	}
	for (index = 0; index < count && !whole; index++)
	{
		struct world_ao_instance const *now = &world_rt.instances[index], *was = &world_rt.sent_instances[index];

		whole = now->mesh != was->mesh || now->owner != was->owner || now->kind != was->kind || now->pad != was->pad;
	}
	/* (an instance's facts changed: an object of another handle, the same
	mesh and owner (a slot's datum made again), sends the whole list too) */
	if (facts && !whole)
		whole = !!memcmp(world_rt.facts, world_rt.sent_facts, sizeof(*world_rt.facts) * (size_t)count);
	if (whole)
	{
		/* (the facts before the list they are of) */
		if (facts)
		{
			halo_world_rt_facts(WORLD_RT_FACTS_INSTANCES, &world_rt.facts[0][0], (unsigned long)count);
			memcpy(world_rt.sent_facts, world_rt.facts, sizeof(*world_rt.facts) * (size_t)count);
			world_rt.facts_valid = 1;
		}
		else
		{
			world_rt.facts_valid = 0;
		}
		halo_world_ao_instances(world_rt.instances, (unsigned long)count);
		memcpy(world_rt.sent_instances, world_rt.instances, sizeof(*world_rt.instances) * (size_t)count);
		world_rt.sent_count = count;
		world_rt.instances_sent = 1;
	}
	else
	{
		for (index = 0; index < count; index++)
		{
			if (!memcmp(world_rt.instances[index].transform, world_rt.sent_instances[index].transform,
				sizeof(world_rt.instances[index].transform)))
				continue;
			memcpy(world_rt.moves[moves].transform, world_rt.instances[index].transform,
				sizeof(world_rt.moves[moves].transform));
			memcpy(world_rt.sent_instances[index].transform, world_rt.instances[index].transform,
				sizeof(world_rt.sent_instances[index].transform));
			world_rt.moves[moves].index = (unsigned int)index;
			memset(world_rt.moves[moves].pad, 0, sizeof(world_rt.moves[moves].pad));
			moves++;
		}
		if (moves)
			halo_world_rt_instance_moves(world_rt.moves, (unsigned long)moves);
	}
}

/* ---------- the map's object types at its load

Every object definition of the map, at each detail its model draws geometry
of its own (world_rt_source_details), made as the map loads (its first
frame, its preparation's, under the loading screen) rather than as each is
first drawn: their meshes, micromaps and structures are made before play
(the renderer's settling, xgpu_vulkan_rt_loading), and their alpha maps
read now for those micromaps. Only where all of it fits what the scene
holds (its meshes' ids, the definitions' table, the materials, the
textures' slots, the GPU's budget for meshes as drawn), counted from the
definitions' own meshes first; else none, each made as drawn, as before,
so that the map's later BSPs and the objects drawn keep their room. */

/* (world_rt_preload's count) the maps and images a mesh's materials would
take that no slot has yet, and the materials no key has, each once */
struct world_rt_preload_count
{
	struct world_rt_source_map *maps;
	unsigned int *images;
	struct world_rt_material_key *keys;
	long map_count, image_count, key_count;
};

static int world_rt_preload_map(struct world_rt_preload_count *counted, struct world_rt_source_map const *map,
	unsigned int image)
{
	long index;

	if ((!map || map->bitmap == -1) && !image)
		return 1;
	for (index = 1; world_rt.slots && index < world_rt.slot_count; index++)
	{
		struct world_rt_slot const *slot = &world_rt.slots[index];

		if (image ? slot->image == image && !slot->gone :
			!slot->cube && slot->map.bitmap == map->bitmap && slot->map.index == map->index)
			return 1;
	}
	if (image)
	{
		for (index = 0; index < counted->image_count; index++)
			if (counted->images[index] == image)
				return 1;
		if (counted->image_count >= WORLD_RT_GUEST_TEXTURES)
			return 0;
		counted->images[counted->image_count++] = image;
		return 1;
	}
	for (index = 0; index < counted->map_count; index++)
		if (counted->maps[index].bitmap == map->bitmap && counted->maps[index].index == map->index)
			return 1;
	if (counted->map_count >= WORLD_RT_GUEST_TEXTURES)
		return 0;
	counted->maps[counted->map_count++] = *map;
	return 1;
}

/* (world_rt_material's key, a model's: no lightmap) each of a mesh's
materials no key has, and its maps, counted */
static int world_rt_preload_materials(struct world_rt_preload_count *counted, struct world_rt_source_mesh const *mesh)
{
	long material, index;
	int map;

	for (material = 0; material < mesh->material_count; material++)
	{
		struct world_rt_source_material const *source = &mesh->materials[material];
		struct world_rt_material_key key;

		memset(&key, 0, sizeof(key));
		key.shader = source->shader;
		key.lightmap.bitmap = -1;
		key.alpha_scale[0] = source->alpha_scale[0];
		key.alpha_scale[1] = source->alpha_scale[1];
		key.permutation = source->permutation;
		key.as_model = source->as_model;
		for (index = 0; world_rt.materials && index < world_rt.material_count; index++)
			if (memcmp(&key, &world_rt.materials[index], sizeof(key)) == 0)
				break;
		if (world_rt.materials && index < world_rt.material_count)
			continue;
		for (index = 0; index < counted->key_count; index++)
			if (!memcmp(&counted->keys[index], &key, sizeof(key)))
				break;
		if (index < counted->key_count)
			continue;
		if (counted->key_count >= WORLD_RT_MATERIALS)
			return 0;
		counted->keys[counted->key_count++] = key;
		if (source->alpha_map >= 0 && source->alpha_map < WORLD_RT_MAPS &&
			!world_rt_preload_map(counted, &source->maps[source->alpha_map], 0))
			return 0;
		for (map = 0; map < WORLD_RT_MAPS; map++)
			if (!world_rt_preload_map(counted, &source->maps[map], 0))
				return 0;
		if (!world_rt_preload_map(counted, NULL, source->normal_image) ||
			!world_rt_preload_map(counted, NULL, source->orm_image))
			return 0;
	}
	return 1;
}

/* (world_rt_definition's table) whether a definition's detail has its entry */
static int world_rt_definition_kept(long definition, short detail)
{
	unsigned char mode = world_rt.render_geometry ? 1u : 0u;
	unsigned long slot = (((unsigned long)definition + (unsigned long)detail * 40503UL +
		(unsigned long)mode * 1315423911UL) * 2654435761UL) & (WORLD_RT_DEFINITIONS - 1);
	long probes;

	for (probes = 0; world_rt.definitions && probes < WORLD_RT_DEFINITIONS;
		probes++, slot = (slot + 1) & (WORLD_RT_DEFINITIONS - 1))
	{
		if (world_rt.definitions[slot].definition == -1)
			return 0;
		if (world_rt.definitions[slot].definition == definition && world_rt.definitions[slot].detail == detail &&
			world_rt.definitions[slot].render_geometry == mode)
			return 1;
	}
	return 0;
}

static void world_rt_preload(void)
{
	struct world_rt_preload_count counted;
	long *definitions = NULL, count, index, entries = 0, kept = 0, triangles = 0, made = 0, skipped = 0;
	long new_materials = 0, new_textures = 0;
	unsigned char *has_alpha = NULL;
	short details[WORLD_RT_DETAILS], detail_count, detail;
	int pass;
	unsigned long long started = platform_shared_clock_microseconds();

	world_rt.preloaded = 1;
	if (!world_rt.render_geometry)
		return;
	/* (the placed objects' choices of permutations: each one's mesh made
	here with the rest) */
	world_rt_source_permutations_gather();
	memset(&counted, 0, sizeof(counted));
	count = world_rt_source_definitions(NULL, 0);
	definitions = count > 0 ? malloc(sizeof(*definitions) * (size_t)count) : NULL;
	has_alpha = count > 0 ? calloc((size_t)count, 1) : NULL;
	counted.maps = malloc(sizeof(*counted.maps) * WORLD_RT_GUEST_TEXTURES);
	counted.images = malloc(sizeof(*counted.images) * WORLD_RT_GUEST_TEXTURES);
	counted.keys = malloc(sizeof(*counted.keys) * WORLD_RT_MATERIALS);
	if (!definitions || !has_alpha || !counted.maps || !counted.images || !counted.keys)
		goto done;
	count = world_rt_source_definitions(definitions, count);
	if (world_rt.definitions)
		for (index = 0; index < WORLD_RT_DEFINITIONS; index++)
			kept += world_rt.definitions[index].definition != -1;
	/* (identify definitions with alpha-tested materials so they preload first
	and never trigger mid-combat OMM builds) */
	for (index = 0; index < count; index++)
	{
		float sphere[4];
		int item;
		short nodes = world_rt_source_definition(definitions[index], sphere, &item);

		if (nodes <= 0)
			continue;
		detail_count = world_rt_source_details(definitions[index], details, WORLD_RT_DETAILS);
		for (detail = 0; detail < detail_count && !has_alpha[index]; detail++)
		{
			struct world_rt_source_mesh mesh;
			long expected, m;

			if (world_rt_definition_kept(definitions[index], details[detail]))
				continue;
			memset(&mesh, 0, sizeof(mesh));
			expected = world_rt_source_model_mesh(definitions[index], details[detail], &mesh, NULL);
			if (expected <= 0 || expected > WORLD_RT_MESH_TRIANGLES)
				continue;
			if (world_rt_source_mesh_make(&mesh) &&
				world_rt_source_model_mesh(definitions[index], details[detail], &mesh, NULL) == expected)
			{
				for (m = 0; m < mesh.material_count; m++)
				{
					if (mesh.materials[m].alpha_map >= 0 &&
						!(mesh.materials[m].flags & WORLD_RT_MATERIAL_TRANSPARENT))
					{
						has_alpha[index] = 1;
						break;
					}
				}
			}
			world_rt_source_mesh_free(&mesh);
		}
	}
	/* (best-effort per definition: preload alpha-tested definitions first
	(pass 0), then the rest (pass 1), skipping only individual details that
	would exceed the scene's headroom rather than aborting all preloading) */
	world_rt.preloading = 1;
	for (pass = 0; pass < 2; pass++)
	{
		long tex_limit = pass == 0 ? WORLD_RT_GUEST_TEXTURES - 32 : WORLD_RT_GUEST_TEXTURES - 48;

		for (index = 0; index < count; index++)
		{
			float sphere[4];
			int item;
			short nodes;

			if ((pass == 0) != (has_alpha[index] != 0))
				continue;
			if (kept + 1 >= WORLD_RT_DEFINITIONS - 32 || (long)world_rt.next_mesh >= WORLD_RT_MESHES - 128)
				break;
			nodes = world_rt_source_definition(definitions[index], sphere, &item);
			if (nodes <= 0)
				continue;
			detail_count = world_rt_source_details(definitions[index], details, WORLD_RT_DETAILS);
			for (detail = 0; detail < detail_count; detail++)
			{
				struct world_rt_source_mesh mesh;
				long expected, est_meshes, slots_now;
				int fits;

				if (world_rt_definition_kept(definitions[index], details[detail]))
					continue;
				memset(&mesh, 0, sizeof(mesh));
				expected = world_rt_source_model_mesh(definitions[index], details[detail], &mesh, NULL);
				if (expected <= 0 || expected > WORLD_RT_MESH_TRIANGLES)
					continue;
				entries++;
				counted.key_count = 0;
				counted.map_count = 0;
				counted.image_count = 0;
				fits = world_rt_source_mesh_make(&mesh) &&
					world_rt_source_model_mesh(definitions[index], details[detail], &mesh, NULL) == expected &&
					world_rt_preload_materials(&counted, &mesh);
				est_meshes = fits ? (world_rt_blended(mesh.vertices, mesh.vertex_count) ?
					(1 + (long)nodes) : ((long)nodes * 2)) : 0;
				world_rt_source_mesh_free(&mesh);
				slots_now = world_rt.slot_count > 0 ? world_rt.slot_count : 1;
				if (!fits || kept + 1 >= WORLD_RT_DEFINITIONS - 32 ||
					(long)world_rt.next_mesh + est_meshes > WORLD_RT_MESHES - 128 ||
					world_rt.material_count + counted.key_count > WORLD_RT_MATERIALS - 128 ||
					slots_now + counted.map_count + counted.image_count > tex_limit ||
					(world_rt.budgeted &&
						world_rt.render_bytes + (unsigned long long)expected * WORLD_RT_TRIANGLE_BYTES > world_rt.budget))
				{
					skipped++;
					continue;
				}
				if (world_rt_definition(definitions[index], details[detail]))
				{
					made++;
					kept++;
					triangles += expected;
					new_materials += counted.key_count;
					new_textures += counted.map_count + counted.image_count;
				}
			}
		}
	}
	platform_log("world ao: the ray-traced scene's object types made as the map loads: %ld definitions' details made, "
		"%ld skipped of %ld (%ld triangles, %ld materials and %ld textures new), %.0f ms", made, skipped, entries,
		triangles, new_materials, new_textures,
		(double)(platform_shared_clock_microseconds() - started) / 1000.0);
done:
	free(has_alpha);
	free(definitions);
	free(counted.maps);
	free(counted.images);
	free(counted.keys);
}

/* pre-upload every inactive campaign BSP's render mesh, panes and glows during
initial map load (while world_rt.preloading == 1, right before
world_rt_textures_frame() so all pre-uploaded BSPs' alpha cutout textures get
slot->alpha = 1 and load synchronously before rt_settle()), giving 0 ms
mid-level BSP transitions; guarded by HALO_RT_PRELOAD_BSPS (default 1, "0"
disables) and safe headroom reserves so models and alpha slots are never
starved */
static void world_rt_preload_bsps(void)
{
#ifdef HARNESS_H
	return;
#else
	char const *env = getenv("HALO_RT_PRELOAD_BSPS");
	short bsp_count, b;
	int uploaded = 0;
	unsigned long total_triangles = 0;
	unsigned long long started;

	if (!world_rt.render_geometry)
		return;
	if (env && !strcmp(env, "0"))
		return;
	bsp_count = world_rt_source_bsp_count();
	if (bsp_count > WORLD_RT_BSPS)
		bsp_count = WORLD_RT_BSPS;
	if (bsp_count <= 1)
		return;
	started = platform_shared_clock_microseconds();
	world_rt.preloading = 1;
	for (b = 0; b < bsp_count; b++)
	{
		struct world_rt_source_mesh glow_probe;
		long slots_used = world_rt.slot_count > 0 ? world_rt.slot_count : 1;
		short pane_count;
		long glow_count;
		int tris;

		if (b == world_rt.bsp_index || world_rt.bsps[b].render != 0)
			continue;
		if (slots_used > WORLD_RT_GUEST_TEXTURES - 64 || world_rt.material_count > WORLD_RT_MATERIALS - 256)
			break;
		pane_count = world_rt_source_pane_count(b);
		if (pane_count < 0)
			pane_count = 0;
		if (pane_count > WORLD_RT_PANES)
			pane_count = WORLD_RT_PANES;
		memset(&glow_probe, 0, sizeof(glow_probe));
		world_rt_source_structure_glows(b, &glow_probe);
		glow_count = glow_probe.material_count > 0 ? glow_probe.material_count : 0;
		if ((long)world_rt.next_mesh + 1 + (long)pane_count + glow_count > WORLD_RT_MESHES - 128)
			continue;
		tris = world_rt_structure_render_bsp(b, 0);
		if (tris > 0)
		{
			uploaded++;
			total_triangles += (unsigned long)tris;
		}
	}
	if (uploaded > 0)
	{
		platform_log("world_rt: pre-uploaded %d inactive BSPs (%lu triangles) in %.1f ms",
			uploaded, total_triangles,
			(double)(platform_shared_clock_microseconds() - started) / 1000.0);
	}
#endif
}

#ifndef HARNESS_H
static uint32_t world_rt_key_hash(uint64_t key)
{
	uint64_t m1 = ((uint64_t)0xff51afd7u << 32) | (uint64_t)0xed558ccdu;
	uint64_t m2 = ((uint64_t)0xc4ceb9feu << 32) | (uint64_t)0x1a85ec53u;

	key ^= key >> 33;
	key *= m1;
	key ^= key >> 33;
	key *= m2;
	key ^= key >> 33;
	return (uint32_t)key;
}
#endif

/* persistent stable-slot TLAS instance remapping: keeps static structure,
pane, shard and structure-glow instances at 0..static_end-1 verbatim, maps
each dynamic instance to its previous slot by deterministic 64-bit key, turns
missing slots into zero-scale tombstones (WORLD_RT_INACTIVE with a permanent
rigid BLAS), and assigns new instances into already-free tombstone slots.
Compacts fresh every 24 frames, when static_end or the static prefix changes,
when tomb_mesh changes, or when free tombstone slots are exhausted. Remaps and
insertion-sorts world_rt.glows by ascending instance index. */
static long world_rt_stable_remap(long raw_count, long static_end)
{
#ifdef HARNESS_H
	(void)static_end;
	return raw_count;
#else
	unsigned int tomb_mesh = (unsigned int)(world_rt.structure ? world_rt.structure : world_rt.box);
	uint64_t *raw_keys, *ht_keys;
	uint32_t *remap, *ht_slots, *ht_touched, *unmatched;
	unsigned char *slot_used;
	struct world_ao_instance *out_inst;
	long (*out_obj)[2];
	unsigned char *out_glow;
	long i, slot, pad, unmatched_count, u, touched, t;
	int compact;

	if (!tomb_mesh || raw_count <= 0)
	{
		world_rt.stable_count = 0;
		world_rt.stable_static_end = 0;
		world_rt.stable_age = 0;
		world_rt.stable_active_count = 0;
		world_rt.stable_identity_packed = 0;
		world_rt.stable_tomb_mesh = 0;
		return raw_count;
	}
	if (static_end < 0)
		static_end = 0;
	if (static_end > raw_count)
		static_end = raw_count;
	if (!world_rt.stable_instances)
		world_rt.stable_instances = malloc(sizeof(*world_rt.stable_instances) * WORLD_RT_INSTANCES);
	if (!world_rt.stable_objects)
		world_rt.stable_objects = malloc(sizeof(*world_rt.stable_objects) * WORLD_RT_INSTANCES);
	if (!world_rt.stable_glows)
		world_rt.stable_glows = malloc(WORLD_RT_INSTANCES);
	if (!world_rt.stable_keys)
		world_rt.stable_keys = malloc(sizeof(*world_rt.stable_keys) * WORLD_RT_INSTANCES);
	if (!world_rt.stable_pos)
		world_rt.stable_pos = malloc(sizeof(*world_rt.stable_pos) * WORLD_RT_INSTANCES);
	if (!world_rt.stable_raw_keys)
		world_rt.stable_raw_keys = malloc(sizeof(*world_rt.stable_raw_keys) * WORLD_RT_INSTANCES);
	if (!world_rt.stable_remap)
		world_rt.stable_remap = malloc(sizeof(*world_rt.stable_remap) * WORLD_RT_INSTANCES);
	if (!world_rt.stable_ht_keys)
	{
		world_rt.stable_ht_keys = malloc(sizeof(*world_rt.stable_ht_keys) * WORLD_RT_STABLE_HT);
		world_rt.stable_ht_inited = 0;
	}
	if (!world_rt.stable_ht_slots)
		world_rt.stable_ht_slots = malloc(sizeof(*world_rt.stable_ht_slots) * WORLD_RT_STABLE_HT);
	if (!world_rt.stable_ht_touched)
		world_rt.stable_ht_touched = malloc(sizeof(*world_rt.stable_ht_touched) * WORLD_RT_INSTANCES);
	if (!world_rt.stable_slot_used)
		world_rt.stable_slot_used = malloc(WORLD_RT_INSTANCES);
	if (!world_rt.stable_unmatched)
		world_rt.stable_unmatched = malloc(sizeof(*world_rt.stable_unmatched) * WORLD_RT_INSTANCES);
	if (!world_rt.stable_instances || !world_rt.stable_objects || !world_rt.stable_glows ||
		!world_rt.stable_keys || !world_rt.stable_pos || !world_rt.stable_raw_keys ||
		!world_rt.stable_remap || !world_rt.stable_ht_keys || !world_rt.stable_ht_slots ||
		!world_rt.stable_ht_touched || !world_rt.stable_slot_used || !world_rt.stable_unmatched)
	{
		world_rt.stable_count = 0;
		world_rt.stable_static_end = 0;
		world_rt.stable_age = 0;
		world_rt.stable_active_count = 0;
		world_rt.stable_identity_packed = 0;
		world_rt.stable_tomb_mesh = 0;
		return raw_count;
	}
	raw_keys = world_rt.stable_raw_keys;
	remap = world_rt.stable_remap;
	ht_keys = world_rt.stable_ht_keys;
	ht_slots = world_rt.stable_ht_slots;
	ht_touched = world_rt.stable_ht_touched;
	slot_used = world_rt.stable_slot_used;
	unmatched = world_rt.stable_unmatched;
	out_inst = world_rt.stable_instances;
	out_obj = world_rt.stable_objects;
	out_glow = world_rt.stable_glows;
	if (!world_rt.stable_ht_inited)
	{
		memset(ht_keys, 0, sizeof(*ht_keys) * WORLD_RT_STABLE_HT);
		world_rt.stable_ht_inited = 1;
	}
	/* encode static prefix keys so any static structure/pane/shard/glow change forces compaction */
	for (i = 0; i < static_end; i++)
	{
		struct world_ao_instance const *inst = &world_rt.instances[i];
		uint64_t pad_hi = (uint64_t)((inst->pad >> 24) & 0xFFu);

		raw_keys[i] = ((uint64_t)1u << 62) |
			((uint64_t)(inst->mesh & 0xFFFFu) << 32) |
			((uint64_t)(inst->kind & 0xFFu) << 24) |
			(pad_hi << 16) |
			(uint64_t)(inst->owner & 0xFFFFu);
	}
	/* build unique non-zero 64-bit keys for every active dynamic instance */
	touched = 0;
	for (i = static_end; i < raw_count; i++)
	{
		struct world_ao_instance const *inst = &world_rt.instances[i];
		long obj = world_rt.instance_objects ? world_rt.instance_objects[i][0] : -1;
		uint32_t ns, id_lo, dup = 0;
		uint64_t key;

		if (inst->kind == WORLD_RT_FIRST_PERSON)
		{
			ns = 1u;
			id_lo = inst->owner;
		}
		else if (obj != -1)
		{
			ns = 2u;
			id_lo = (uint32_t)obj;
		}
		else
		{
			ns = 3u;
			id_lo = inst->owner;
		}
		for (;;)
		{
			uint32_t h;

			key = ((uint64_t)ns << 62) |
				((uint64_t)(dup & 0x7FFu) << 51) |
				((uint64_t)(inst->kind & 0x7Fu) << 44) |
				((uint64_t)(inst->mesh & 0xFFFu) << 32) |
				(uint64_t)id_lo;
			h = world_rt_key_hash(key) & (WORLD_RT_STABLE_HT - 1u);
			while (ht_keys[h] != 0 && ht_keys[h] != key)
				h = (h + 1u) & (WORLD_RT_STABLE_HT - 1u);
			if (ht_keys[h] == 0)
			{
				ht_keys[h] = key;
				ht_touched[touched++] = h;
				break;
			}
			dup++;
		}
		raw_keys[i] = key;
	}
	for (t = 0; t < touched; t++)
		ht_keys[ht_touched[t]] = 0;
	compact = !world_rt.stable_count ||
		static_end != world_rt.stable_static_end ||
		world_rt.stable_age >= 24 ||
		raw_count > world_rt.stable_count ||
		tomb_mesh != world_rt.stable_tomb_mesh;
	if (!compact)
	{
		for (i = 0; i < static_end; i++)
		{
			if (raw_keys[i] != world_rt.stable_keys[i])
			{
				compact = 1;
				break;
			}
		}
	}
	if (!compact)
	{
		/* O(N) identity fast path: active instances are already in exact slots 0..raw_count-1
		(true on ~99% of frames including all interpolated sub-tick frames). */
		if (world_rt.stable_identity_packed && raw_count == world_rt.stable_active_count &&
			(raw_count == static_end ||
				!memcmp(raw_keys + static_end, world_rt.stable_keys + static_end,
					sizeof(*raw_keys) * (size_t)(raw_count - static_end))))
		{
			for (i = 0; i < raw_count; i++)
			{
				world_rt.stable_pos[i][0] = isfinite(world_rt.instances[i].transform[0][3]) ? world_rt.instances[i].transform[0][3] : 0.0f;
				world_rt.stable_pos[i][1] = isfinite(world_rt.instances[i].transform[1][3]) ? world_rt.instances[i].transform[1][3] : 0.0f;
				world_rt.stable_pos[i][2] = isfinite(world_rt.instances[i].transform[2][3]) ? world_rt.instances[i].transform[2][3] : 0.0f;
			}
			for (slot = raw_count; slot < world_rt.stable_count; slot++)
			{
				memset(&world_rt.instances[slot], 0, sizeof(world_rt.instances[slot]));
				world_rt.instances[slot].transform[0][3] = world_rt.stable_pos[slot][0];
				world_rt.instances[slot].transform[1][3] = world_rt.stable_pos[slot][1];
				world_rt.instances[slot].transform[2][3] = world_rt.stable_pos[slot][2];
				world_rt.instances[slot].mesh = tomb_mesh;
				world_rt.instances[slot].owner = 0u;
				world_rt.instances[slot].kind = WORLD_RT_INACTIVE;
				world_rt.instances[slot].pad = 0u;
				if (world_rt.instance_objects)
				{
					world_rt.instance_objects[slot][0] = -1;
					world_rt.instance_objects[slot][1] = -1;
				}
				if (world_rt.instance_glows)
					world_rt.instance_glows[slot] = 0;
			}
			world_rt.stable_age++;
			return world_rt.stable_count;
		}
		touched = 0;
		for (slot = static_end; slot < world_rt.stable_count; slot++)
		{
			uint64_t k = world_rt.stable_keys[slot];
			uint32_t h;

			if (!k)
				continue;
			h = world_rt_key_hash(k) & (WORLD_RT_STABLE_HT - 1u);
			while (ht_keys[h] != 0)
				h = (h + 1u) & (WORLD_RT_STABLE_HT - 1u);
			ht_keys[h] = k;
			ht_slots[h] = (uint32_t)slot;
			ht_touched[touched++] = h;
		}
		memset(slot_used, 0, (size_t)world_rt.stable_count);
		if (static_end > 0)
		{
			memcpy(out_inst, world_rt.instances, sizeof(*out_inst) * (size_t)static_end);
			if (world_rt.instance_objects)
				memcpy(out_obj, world_rt.instance_objects, sizeof(*out_obj) * (size_t)static_end);
			if (world_rt.instance_glows)
				memcpy(out_glow, world_rt.instance_glows, (size_t)static_end);
			for (i = 0; i < static_end; i++)
			{
				remap[i] = (uint32_t)i;
				slot_used[i] = 1;
			}
		}
		unmatched_count = 0;
		for (i = static_end; i < raw_count; i++)
		{
			uint64_t k = raw_keys[i];
			uint32_t h = world_rt_key_hash(k) & (WORLD_RT_STABLE_HT - 1u);
			long found = -1;

			while (ht_keys[h] != 0)
			{
				if (ht_keys[h] == k)
				{
					found = (long)ht_slots[h];
					break;
				}
				h = (h + 1u) & (WORLD_RT_STABLE_HT - 1u);
			}
			if (found >= static_end && found < world_rt.stable_count && !slot_used[found])
			{
				slot_used[found] = 1;
				remap[i] = (uint32_t)found;
				out_inst[found] = world_rt.instances[i];
				if (world_rt.instance_objects)
				{
					out_obj[found][0] = world_rt.instance_objects[i][0];
					out_obj[found][1] = world_rt.instance_objects[i][1];
				}
				if (world_rt.instance_glows)
					out_glow[found] = world_rt.instance_glows[i];
			}
			else
			{
				unmatched[unmatched_count++] = (uint32_t)i;
			}
		}
		for (t = 0; t < touched; t++)
			ht_keys[ht_touched[t]] = 0;
		/* place new instances only into already-free tombstone slots (stable_keys == 0)
		so Vulkan sees clean 0 -> active transitions rather than active -> different-active */
		u = 0;
		for (slot = static_end; slot < world_rt.stable_count && u < unmatched_count; slot++)
		{
			uint32_t raw_i;

			if (slot_used[slot] || world_rt.stable_keys[slot] != 0)
				continue;
			raw_i = unmatched[u++];
			slot_used[slot] = 1;
			remap[raw_i] = (uint32_t)slot;
			out_inst[slot] = world_rt.instances[raw_i];
			if (world_rt.instance_objects)
			{
				out_obj[slot][0] = world_rt.instance_objects[raw_i][0];
				out_obj[slot][1] = world_rt.instance_objects[raw_i][1];
			}
			if (world_rt.instance_glows)
				out_glow[slot] = world_rt.instance_glows[raw_i];
		}
		if (u < unmatched_count)
			goto compact;
		/* fill every unmatched slot as a zero-scale rigid tombstone at its last translation */
		for (slot = static_end; slot < world_rt.stable_count; slot++)
		{
			if (slot_used[slot])
				continue;
			memset(&out_inst[slot], 0, sizeof(out_inst[slot]));
			out_inst[slot].transform[0][3] = world_rt.stable_pos[slot][0];
			out_inst[slot].transform[1][3] = world_rt.stable_pos[slot][1];
			out_inst[slot].transform[2][3] = world_rt.stable_pos[slot][2];
			out_inst[slot].mesh = tomb_mesh;
			out_inst[slot].owner = 0u;
			out_inst[slot].kind = WORLD_RT_INACTIVE;
			out_inst[slot].pad = 0u;
			if (world_rt.instance_objects)
			{
				out_obj[slot][0] = -1;
				out_obj[slot][1] = -1;
			}
			if (world_rt.instance_glows)
				out_glow[slot] = 0;
			world_rt.stable_keys[slot] = 0;
		}
		/* commit keys and last positions for all active slots */
		for (i = 0; i < raw_count; i++)
		{
			slot = (long)remap[i];
			world_rt.stable_keys[slot] = raw_keys[i];
			world_rt.stable_pos[slot][0] = isfinite(out_inst[slot].transform[0][3]) ? out_inst[slot].transform[0][3] : 0.0f;
			world_rt.stable_pos[slot][1] = isfinite(out_inst[slot].transform[1][3]) ? out_inst[slot].transform[1][3] : 0.0f;
			world_rt.stable_pos[slot][2] = isfinite(out_inst[slot].transform[2][3]) ? out_inst[slot].transform[2][3] : 0.0f;
		}
		/* swap remapped arrays into world_rt */
		world_rt.stable_instances = world_rt.instances;
		world_rt.instances = out_inst;
		if (world_rt.instance_objects)
		{
			world_rt.stable_objects = world_rt.instance_objects;
			world_rt.instance_objects = out_obj;
		}
		if (world_rt.instance_glows)
		{
			world_rt.stable_glows = world_rt.instance_glows;
			world_rt.instance_glows = out_glow;
		}
		world_rt.stable_age++;
		world_rt.stable_active_count = raw_count;
		world_rt.stable_identity_packed = 0;
		/* remap glows and insertion-sort by instance ascending (required by
		xgpu_vulkan_rt_glows and lt2_pt_wf_trace.comp binary search) */
		if (world_rt.glows && world_rt.glow_count > 0)
		{
			long g;

			for (g = 0; g < world_rt.glow_count; g++)
			{
				if ((long)world_rt.glows[g].instance < raw_count)
					world_rt.glows[g].instance = remap[world_rt.glows[g].instance];
			}
			for (g = 1; g < world_rt.glow_count; g++)
			{
				struct world_rt_glow key_glow = world_rt.glows[g];
				long j = g - 1;

				while (j >= 0 && world_rt.glows[j].instance > key_glow.instance)
				{
					world_rt.glows[j + 1] = world_rt.glows[j];
					j--;
				}
				world_rt.glows[j + 1] = key_glow;
			}
		}
		return world_rt.stable_count;
	}
compact:
	{
		long target = ((raw_count + 64 + 63) / 64) * 64;

		if (target > WORLD_RT_INSTANCES)
			target = WORLD_RT_INSTANCES;
		pad = target - raw_count;
		if (pad < 0)
			pad = 0;
	}
	for (i = 0; i < raw_count; i++)
	{
		world_rt.stable_keys[i] = raw_keys[i];
		world_rt.stable_pos[i][0] = isfinite(world_rt.instances[i].transform[0][3]) ? world_rt.instances[i].transform[0][3] : 0.0f;
		world_rt.stable_pos[i][1] = isfinite(world_rt.instances[i].transform[1][3]) ? world_rt.instances[i].transform[1][3] : 0.0f;
		world_rt.stable_pos[i][2] = isfinite(world_rt.instances[i].transform[2][3]) ? world_rt.instances[i].transform[2][3] : 0.0f;
	}
	for (i = raw_count; i < raw_count + pad; i++)
	{
		memset(&world_rt.instances[i], 0, sizeof(world_rt.instances[i]));
		world_rt.instances[i].mesh = tomb_mesh;
		world_rt.instances[i].owner = 0u;
		world_rt.instances[i].kind = WORLD_RT_INACTIVE;
		world_rt.instances[i].pad = 0u;
		if (world_rt.instance_objects)
		{
			world_rt.instance_objects[i][0] = -1;
			world_rt.instance_objects[i][1] = -1;
		}
		if (world_rt.instance_glows)
			world_rt.instance_glows[i] = 0;
		world_rt.stable_keys[i] = 0;
		world_rt.stable_pos[i][0] = 0.0f;
		world_rt.stable_pos[i][1] = 0.0f;
		world_rt.stable_pos[i][2] = 0.0f;
	}
	world_rt.stable_count = raw_count + pad;
	world_rt.stable_static_end = static_end;
	world_rt.stable_age = 0;
	world_rt.stable_active_count = raw_count;
	world_rt.stable_identity_packed = 1;
	world_rt.stable_tomb_mesh = tomb_mesh;
	return world_rt.stable_count;
#endif
}

#if defined(HALO_GUEST) && !defined(HARNESS_H)
static void world_rt_box_transform_from_mat(float const mat[3][4], float const sphere[4], float transform[3][4])
{
	float half = sphere[3] * WORLD_RT_BOX_SHARE;
	int row, column;

	for (row = 0; row < 3; row++)
	{
		float position = mat[row][3];

		for (column = 0; column < 3; column++)
		{
			transform[row][column] = mat[row][column] * half;
			position += mat[row][column] * sphere[column];
		}
		transform[row][3] = position;
	}
}

static void world_rt_node_jobs_worker(void *context, long begin, long end, int worker_index)
{
	long j;

	(void)context;
	(void)worker_index;
	for (j = begin; j < end; j++)
	{
		struct world_rt_node_job *job = &world_rt.node_jobs[j];
		float transforms[WORLD_RT_NODES][3][4];
		short got = world_proxies_source_node_transforms_ro(job->object_id, transforms, job->node_count);

		if (got < job->node_count)
		{
			job->fallback = 1;
			continue;
		}
		if (job->kind == WORLD_RT_JOB_BOX)
		{
			world_rt_box_transform_from_mat(transforms[0], job->definition->sphere,
				world_rt.instances[job->first_inst].transform);
		}
		else if (job->kind == WORLD_RT_JOB_SKINNED && job->pose_idx >= 0)
		{
			long pose_idx = job->pose_idx;
			struct world_rt_pose *pose = &world_rt.poses[pose_idx];
			long k, last = -1;

			memcpy(world_rt.instances[job->first_inst].transform, transforms[0], sizeof(transforms[0]));
			memcpy(pose->transforms, transforms, (size_t)pose->node_count * sizeof(transforms[0]));
			for (k = 1; k < job->inst_count; k++)
			{
				unsigned char node = world_rt.inst_node[job->first_inst + k];

				memcpy(world_rt.instances[job->first_inst + k].transform, transforms[node],
					sizeof(transforms[0]));
			}
			if (world_rt.sent_poses && world_rt.sent_pose_count > 0)
			{
				long other;

				if (pose_idx < world_rt.sent_pose_count && world_rt.sent_poses[pose_idx].key == pose->key)
					last = pose_idx;
				for (other = 0; last < 0 && other < world_rt.sent_pose_count; other++)
				{
					if (world_rt.sent_poses[other].key == pose->key)
						last = other;
				}
			}
			if (last >= 0 &&
				(!world_rt.sent_pose_camo || !world_rt.pose_camo ||
					world_rt.sent_pose_camo[last] == world_rt.pose_camo[pose_idx]) &&
				world_rt.sent_poses[last].mesh == pose->mesh &&
				world_rt.sent_poses[last].owner == pose->owner &&
				world_rt.sent_poses[last].node_count == pose->node_count &&
				world_rt_pose_same(world_rt.sent_poses[last].transforms, pose->transforms,
					pose->node_count, pose->owner >= WORLD_RT_FIRST_PERSON_OWNER))
			{
				world_rt.pose_diff_state[pose_idx] = 1;
			}
			else
			{
				world_rt.pose_diff_state[pose_idx] = 2;
			}
		}
		else
		{
			long k;

			for (k = 0; k < job->inst_count; k++)
			{
				unsigned char node = world_rt.inst_node[job->first_inst + k];

				memcpy(world_rt.instances[job->first_inst + k].transform, transforms[node],
					sizeof(transforms[0]));
			}
		}
	}
}
#endif

void world_rt_frame(unsigned long frame)
{
	long object_count, object_index, count = 0, static_end = 0, pose_count = 0;
#if defined(HALO_GUEST) && !defined(HARNESS_H)
	int use_parallel = 0;
	long job_count = 0;
	long player_pose_idx = -1;
#endif
#ifndef HARNESS_H
	int gpu_interp_on = 0;
	long kf_count = 0, kf_trs_count = 0, kf_next_count = 0;
#endif

	if (world_rt.framed && world_rt.frame == frame)
		return;
	world_rt.framed = 1;
	world_rt.frame = frame;
	if (!world_rt.counts_wanted)
		world_rt.counts_wanted = getenv("HALO_WORLD_AO_COUNTS") ? 1 : -1;
#ifndef HARNESS_H
	if (!world_rt.gpu_bone_interp)
	{
		char const *env = getenv("HALO_GPU_BONE_INTERP");

		world_rt.gpu_bone_interp = (env && *env && atoi(env) == 0) ? -1 : 1;
	}
	if (world_rt.gpu_bone_interp > 0)
	{
		if (!world_rt.kf_headers)
			world_rt.kf_headers = malloc(sizeof(*world_rt.kf_headers) * WORLD_RT_POSES);
		if (!world_rt.kf_trs)
			world_rt.kf_trs = malloc(sizeof(*world_rt.kf_trs) * WORLD_RT_POSES * WORLD_RT_NODES * 2);
		if (!world_rt.kf_sent)
			world_rt.kf_sent = malloc(sizeof(*world_rt.kf_sent) * WORLD_RT_POSES);
		if (!world_rt.kf_next)
			world_rt.kf_next = malloc(sizeof(*world_rt.kf_next) * WORLD_RT_POSES);
		if (!world_rt.kf_inst_node)
			world_rt.kf_inst_node = malloc(WORLD_RT_INSTANCES);
		if (world_rt.kf_headers && world_rt.kf_trs && world_rt.kf_sent &&
			world_rt.kf_next && world_rt.kf_inst_node)
			gpu_interp_on = 1;
	}
#endif
	world_rt_render_mode();
	world_rt.skinned_bytes = 0;
	if (!world_rt.instances)
		world_rt.instances = malloc(sizeof(*world_rt.instances) * WORLD_RT_INSTANCES);
	if (!world_rt.poses)
		world_rt.poses = malloc(sizeof(*world_rt.poses) * WORLD_RT_POSES);
	if (!world_rt.pose_camo)
	{
		world_rt.pose_camo = malloc(WORLD_RT_POSES);
		if (world_rt.pose_camo)
			memset(world_rt.pose_camo, 0, WORLD_RT_POSES);
	}
	if (!world_rt.objects)
		world_rt.objects = malloc(sizeof(*world_rt.objects) * WORLD_RT_OBJECTS);
	if (!world_rt.instance_objects)
		world_rt.instance_objects = malloc(sizeof(*world_rt.instance_objects) * WORLD_RT_INSTANCES);
	if (!world_rt.instance_glows)
		world_rt.instance_glows = malloc(WORLD_RT_INSTANCES);
	if (!world_rt.instances || !world_rt.objects || !world_rt.poses)
		return;
#if defined(HALO_GUEST) && !defined(HARNESS_H)
	world_rt.pose_diff_ready = 0;
	if (render_workers_count() > 1)
	{
		if (!world_rt.node_jobs)
			world_rt.node_jobs = malloc(sizeof(*world_rt.node_jobs) * WORLD_RT_OBJECTS);
		if (!world_rt.inst_node)
			world_rt.inst_node = malloc(WORLD_RT_INSTANCES);
		if (!world_rt.pose_diff_state)
			world_rt.pose_diff_state = malloc(WORLD_RT_POSES);
		if (world_rt.node_jobs && world_rt.inst_node && world_rt.pose_diff_state)
			use_parallel = 1;
	}
#endif
	world_rt.adding_object = world_rt.adding_definition = -1;
	world_rt.glow_count = 0;
	world_rt_source_still_check();
#ifndef HARNESS_H
	{
		long next_id = world_rt_object_next_id();

		if (world_rt.still_xform_last_next_id >= 0 && next_id >= 0 &&
			next_id < world_rt.still_xform_last_next_id)
		{
			if (world_rt.still_xforms)
			{
				long sx;

				for (sx = 0; sx < WORLD_RT_STILL_XFORMS; sx++)
					world_rt.still_xforms[sx].id = -1;
			}
			world_rt.facts_valid = 0;
		}
		world_rt.still_xform_last_next_id = next_id;
	}
#endif
	world_rt_structure();
	/* (the map's inactive campaign BSPs and object types', once, as it loads;
	their alpha maps read with this frame's textures before rt_settle()) */
	if (!world_rt.preloaded && world_rt.render_geometry)
	{
		world_rt_preload_bsps();
		world_rt_preload();
	}
	world_rt_textures_frame();
	world_rt.preloading = 0;
	if (world_rt.structure)
	{
		static const float identity[3][4] = { { 1.0f, 0.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f, 0.0f },
			{ 0.0f, 0.0f, 1.0f, 0.0f } };
		struct world_ao_instance *instance = world_rt_instance_add(&count, world_rt.structure, 0, WORLD_RT_STRUCTURE);

		if (instance)
			memcpy(instance->transform, identity, sizeof(identity));
	}
	world_rt_panes_add(&count);
	world_rt_shards_add(&count);
	world_rt_casings_add(&count);
	/* (its glows, the structure's additive surfaces: lt2's bake's) */
	world_rt_structure_glows_add(&count);
	static_end = count;
	/* (the objects; the static scenery the field and its pages hold, a
	tree or a rock, as the structure is: owner 0, so it stops a ray and
	occludes nothing, its occlusion the field's, not counted twice, yet a
	shadow's ray stops at it. A held weapon or equipment is its holder's
	own: its holder's owner, so the hands holding it are not shaded by it
	nor it by them, and its holder's kind (the viewer's own body's, which
	the eye's rays leave out). The first-person weapon and hands, drawn in
	a view of their own, come after) */
	object_count = world_proxies_source_instances(world_rt.objects, WORLD_RT_OBJECTS);
	{
		int lt_pass = lt_lights_pass_on();
#ifndef HARNESS_H
		int can_cache_still = world_rt_game_ticks_now() >= 1;
#endif

	for (object_index = 0; object_index < object_count && count < WORLD_RT_INSTANCES; object_index++)
	{
		struct world_proxies_source_instance const *object = &world_rt.objects[object_index];
		struct world_rt_definition const *definition;
		/* (and with the ray-traced lighting, a static placement whatever the
		field, which display.ambient_occlusion "off" has none of: the
		lightmaps hold its sun shadow as the structure's, so the pass's sun
		rays take it for the structure, never for a dynamic object whose
		shadow the lightmap lacks (the old light pass's sun_share: the sun's share
		taken off a lightmap already dark there, below 0 in a channel) */
		int structure = object->baked || (lt_pass && world_proxies_source_lightmapped(object->id));
		unsigned long owner = structure ? 0 : world_rt_owner(object->held ? object->holder : object->id);
		/* (the body a local player sees from in first person: its own mask,
		as drawn; a fully active-camouflaged unit in PT mode is posed via
		WORLD_RT_CAMO so active-camo refraction renders its canonical refined
		skinned mesh without entering opaque VisBuf or TLAS) */
		unsigned int kind = object->camouflaged >= 2 ? WORLD_RT_CAMO :
			structure ? WORLD_RT_STRUCTURE : object->first_person && world_rt.render_geometry ?
			WORLD_RT_PLAYER : WORLD_RT_OBJECT;

		short node_count, node_index, permutation_count;
		int fixture_lit, sky;
		int deferred_nodes = 0;
#if defined(HALO_GUEST) && !defined(HARNESS_H)
		long first_inst;
#endif

		if (object->camouflaged && !world_rt.render_geometry)
			continue;

		/* (as drawn: at the detail it is drawn at, render_model's; but with
		the ray-traced lighting an object of its still world (one the
		lightmaps were made with, taken for the structure or placed, or one
		that can never move) at its most detailed, whatever the view: the
		world lt2's bake sees and its still set are not the camera's. As
		drawn, a tree's level changed as the player turned or walked, its
		mesh no longer the one held (xgpu_vulkan_rt.c's rt_held) and a
		boulder's another in the set, and lt2 baked their boxes again over
		and over as the level played: a30's first two minutes, 16 times) */
		{
			short code = !world_rt.render_geometry ? 0 :
				lt_pass && (structure || object->still || world_rt_source_placed(object->id)) ?
				world_rt_source_detail_most(object->definition, object->id) :
				world_rt_source_detail(object->definition, object->id);

			definition = world_rt_definition(object->definition, code);
			/* (said: an object of its own permutations' mesh, how it went in;
			a few, once each) */
			if (code >= WORLD_RT_DETAILS / WORLD_RT_DETAIL_PERMUTATIONS && world_rt.permuted_said < 16 &&
				world_rt.permuted_last != object->id)
			{
				world_rt.permuted_said++;
				world_rt.permuted_last = object->id;
				platform_log("world rt: object %08lx (%s) traced as its own permutations (detail code %d), as %s",
					(unsigned long)object->id, world_rt_source_name(object->definition), (int)code,
					kind == WORLD_RT_STRUCTURE ? "the structure (owner 0)" : "an object");
			}
		}
		if (!definition || definition->node_count <= 0)
			continue;
		if (kind == WORLD_RT_CAMO && !definition->skinned)
			continue;
		/* port: an object whose definition says it casts no shadow (b30's
		ring overhead, foliage and trees outside the lightmap's placements)
		casts the ray-traced sun's all the same, the maintainer's choice: the
		flag left such a shadow to the lightmap, which held it only where it
		lightmapped them; lt2 traces the sun (WORLD_RT_SHADOWLESS no longer
		given) */
		/* (its glows: none of one that casts no shadow and is of the sky's
		size, b30's ring overhead, as before every object cast the traced
		sun's shadow; one that casts no shadow otherwise glows as any other,
		a50's Covenant field generators' shields) */
		sky = object->shadowless && definition->sphere[3] > WORLD_RT_SKY_RADIUS;
		world_rt.adding_object = object->id;
		world_rt.adding_definition = definition->drawn ? object->definition : -1;
#ifndef HARNESS_H
		/* Fast path for single-node still rigid objects (rocks, trees, bushes,
		scenery props): reuse cached 3x4 transform without per-120Hz object lookup
		or worker job dispatch. */
		if (object->still && !definition->boxed && !definition->skinned &&
			definition->node_count == 1 && definition->meshes[0] &&
			definition->glow_count == 0 && !definition->any_permuted)
		{
			unsigned long sx_slot = (unsigned long)object->id & (WORLD_RT_STILL_XFORMS - 1u);
			struct world_rt_still_xform *sx_entry = NULL;

			if (!world_rt.still_xforms)
			{
				world_rt.still_xforms = malloc(sizeof(*world_rt.still_xforms) * WORLD_RT_STILL_XFORMS);
				if (world_rt.still_xforms)
				{
					long sx;

					for (sx = 0; sx < WORLD_RT_STILL_XFORMS; sx++)
						world_rt.still_xforms[sx].id = -1;
				}
			}
			if (world_rt.still_xforms)
			{
				if (world_rt.still_xforms[sx_slot].id == object->id)
					sx_entry = &world_rt.still_xforms[sx_slot];
				else if (can_cache_still)
				{
					float mat[1][3][4];

					if (world_proxies_source_node_transforms_ro(object->id, mat, 1) >= 1)
					{
						sx_entry = &world_rt.still_xforms[sx_slot];
						sx_entry->id = object->id;
						memcpy(sx_entry->transform, mat[0], sizeof(sx_entry->transform));
					}
				}
			}
			if (sx_entry)
			{
				struct world_ao_instance *instance;

				if (kind != WORLD_RT_STRUCTURE)
				{
					unsigned long tslot = (unsigned long)object->id & 0xffffu;

					if (tslot < WORLD_RT_TRACED)
					{
						world_rt.traced_id[tslot] = (unsigned long)object->id;
						world_rt.traced_frame[tslot] = frame;
					}
				}
				fixture_lit = (lt_pass && !object->held && !object->first_person) ?
					dynamic_lights_fixture_lit(object->id) : 0;
				instance = world_rt_instance_add(&count, definition->meshes[0], owner, kind);
				if (instance)
				{
					memcpy(instance->transform, sx_entry->transform, sizeof(instance->transform));
					if (fixture_lit)
						instance->pad = WORLD_RT_INSTANCE_OWN_LIGHT;
					else if (world_rt.instance_glows && kind == WORLD_RT_OBJECT && !sky &&
						definition->drawn)
						world_rt.instance_glows[count - 1] = 1;
				}
				continue;
			}
		}
#endif
#if defined(HALO_GUEST) && !defined(HARNESS_H)
		if (use_parallel)
		{
			node_count = world_proxies_source_node_count(object->id);
			if (node_count > WORLD_RT_NODES)
				node_count = WORLD_RT_NODES;
		}
		else
#endif
#ifndef HARNESS_H
		if (gpu_interp_on && definition->skinned)
		{
			node_count = world_proxies_source_node_count(object->id);
			if (node_count > WORLD_RT_NODES)
				node_count = WORLD_RT_NODES;
			deferred_nodes = 1;
		}
		else
#endif
			node_count = world_proxies_source_nodes(object->id, world_rt.frames, WORLD_RT_NODES);
		if (node_count <= 0)
			continue;
		/* (its sun shadow the light-transport pass's: lt_lights.c's
		lt_lights_sun_shadow; not a box's, which has no shape of it) */
		if (!definition->boxed && kind != WORLD_RT_STRUCTURE)
		{
			unsigned long slot = (unsigned long)object->id & 0xffffu;
			int meshes = definition->skinned;

			for (node_index = 0; node_index < definition->node_count && !meshes; node_index++)
				meshes = definition->meshes[node_index] || definition->collision[node_index];
			if (meshes && slot < WORLD_RT_TRACED)
			{
				world_rt.traced_id[slot] = (unsigned long)object->id;
				world_rt.traced_frame[slot] = frame;
			}
		}
		if (definition->boxed)
		{
			struct world_ao_instance *instance = world_rt_instance_add(&count, world_rt.box, owner, kind);

			if (instance)
			{
#if defined(HALO_GUEST) && !defined(HARNESS_H)
				if (use_parallel)
				{
					struct world_rt_node_job *job = &world_rt.node_jobs[job_count++];

					job->object_id = object->id;
					job->definition = definition;
					job->first_inst = count - 1;
					job->inst_count = 1;
					job->pose_idx = -1;
					job->node_count = 1;
					job->kind = WORLD_RT_JOB_BOX;
					job->fallback = 0;
				}
				else
#endif
					world_rt_box_transform(&world_rt.frames[0], definition->sphere, instance->transform);
			}
			continue;
		}
		/* (skinned: one instance on its first node, posed; past the budget,
		its collision meshes on its nodes) */
		if (definition->skinned && !world_rt_render_fits(definition->triangles, 1))
		{
			struct world_rt_definition *fallback = (struct world_rt_definition *)definition;

			if (kind == WORLD_RT_CAMO)
				continue;

			if (deferred_nodes)
			{
				node_count = world_proxies_source_nodes(object->id, world_rt.frames, WORLD_RT_NODES);
				deferred_nodes = 0;
				if (node_count <= 0)
					continue;
			}
#if defined(HALO_GUEST) && !defined(HARNESS_H)
			first_inst = count;
#endif
			if (!fallback->collision_made)
				world_rt_collision_meshes(fallback->definition, fallback->node_count, fallback->collision, NULL, NULL);
			fallback->collision_made = 1;
			for (node_index = 0; node_index < node_count && node_index < definition->node_count; node_index++)
			{
				struct world_ao_instance *instance;

				if (!definition->collision[node_index])
					continue;
				instance = world_rt_instance_add(&count, definition->collision[node_index], owner, kind);
				if (instance)
				{
#if defined(HALO_GUEST) && !defined(HARNESS_H)
					if (use_parallel)
						world_rt.inst_node[count - 1] = (unsigned char)node_index;
					else
#endif
						world_rt_transform(&world_rt.frames[node_index], instance->transform);
				}
			}
#if defined(HALO_GUEST) && !defined(HARNESS_H)
			if (use_parallel && count > first_inst)
			{
				struct world_rt_node_job *job = &world_rt.node_jobs[job_count++];

				job->object_id = object->id;
				job->definition = definition;
				job->first_inst = first_inst;
				job->inst_count = count - first_inst;
				job->pose_idx = -1;
				job->node_count = node_count < definition->node_count ? node_count : definition->node_count;
				job->kind = WORLD_RT_JOB_RIGID;
				job->fallback = 0;
			}
#endif
			continue;
		}
		if (definition->skinned)
		{
			struct world_ao_instance *instance;
			long skinned_first_inst = count;

			if (node_count < definition->node_count)
				continue;
#ifndef HARNESS_H
			if (gpu_interp_on && !(kind == WORLD_RT_PLAYER && !object->held) &&
				kf_next_count < WORLD_RT_POSES && definition->node_count <= WORLD_RT_NODES)
			{
				unsigned int obj_key = (unsigned int)object->id;
				unsigned char is_camo = (kind == WORLD_RT_CAMO) ? 1u : 0u;
				struct world_rt_kf_sent const *prev_kf = NULL;
				unsigned long tick = 0, last_tick = 0;
				float t_frac = 1.0f;
				unsigned int kf_flags = 0;
				float pos_offset[3];
				int uploaded = 0, force_upload = 1, extra_count = 0, k;
				unsigned char extra_nodes[64];
				float extra_out[64][3][4];
				long search;

				instance = world_rt_instance_add(&count, definition->meshes[0], owner, kind);
				if (instance)
				{
					long glow_save = world_rt.glow_count;

					if (kind != WORLD_RT_CAMO && definition->glow_count > 0 && !sky && lt_pass &&
						!dynamic_lights_fixture_lit(object->id))
						world_rt_glows_add(definition, object->id, owner, node_count, &count,
							world_rt.kf_inst_node);
					extra_count = (int)(count - (skinned_first_inst + 1));
					if (extra_count > 64)
						extra_count = 64;
					for (k = 0; k < extra_count; k++)
						extra_nodes[k] = world_rt.kf_inst_node[skinned_first_inst + 1 + k];
					if (kf_next_count < world_rt.kf_sent_count &&
						world_rt.kf_sent[kf_next_count].key == obj_key)
						prev_kf = &world_rt.kf_sent[kf_next_count];
					for (search = 0; !prev_kf && search < world_rt.kf_sent_count; search++)
					{
						if (world_rt.kf_sent[search].key == obj_key)
							prev_kf = &world_rt.kf_sent[search];
					}
					/* Force a keyframe upload across WORLD_RT_CAMO <-> opaque transitions
					so a stationary skinned object (e.g. parked Warthog after driver exits
					in Stalker) immediately re-skins and builds its opaque BLAS instead of
					staying stuck at built == 0 and disappearing from VisBuf/TLAS. */
					if (prev_kf && prev_kf->mesh == definition->meshes[0] &&
						prev_kf->node_count == (unsigned int)definition->node_count &&
						prev_kf->is_camo == is_camo)
					{
						force_upload = 0;
						last_tick = prev_kf->tick;
					}
					if ((count - (skinned_first_inst + 1)) <= 64 &&
						kf_trs_count + 2 * definition->node_count <= WORLD_RT_POSES * WORLD_RT_NODES * 2 &&
						render_interpolation_object_rt_keyframes(
							object->id, definition->node_count, last_tick, force_upload,
							&tick, &t_frac, &kf_flags, pos_offset, instance->transform,
							&uploaded,
							(float (*)[8])&world_rt.kf_trs[kf_trs_count],
							(float (*)[8])&world_rt.kf_trs[kf_trs_count + definition->node_count],
							extra_nodes, extra_count, extra_out))
					{
						int changed;
						struct world_rt_kf_sent *next_entry = &world_rt.kf_next[kf_next_count++];

						world_rt.skinned_bytes += (unsigned long long)definition->triangles * WORLD_RT_TRIANGLE_BYTES;
						instance->pad = obj_key;
						if (world_rt.instance_glows && kind == WORLD_RT_OBJECT && !sky && definition->drawn)
							world_rt.instance_glows[skinned_first_inst] = 1;
						for (k = 0; k < extra_count; k++)
							memcpy(world_rt.instances[skinned_first_inst + 1 + k].transform,
								extra_out[k], sizeof(extra_out[k]));
						changed = uploaded || force_upload || !prev_kf ||
							fabsf(t_frac - prev_kf->last_t_frac) > 1e-6f ||
							kf_flags != prev_kf->last_flags ||
							fabsf(pos_offset[0] - prev_kf->last_pos_offset[0]) > 1e-6f ||
							fabsf(pos_offset[1] - prev_kf->last_pos_offset[1]) > 1e-6f ||
							fabsf(pos_offset[2] - prev_kf->last_pos_offset[2]) > 1e-6f;
						if (changed && kf_count < WORLD_RT_POSES)
						{
							struct xgpu_world_rt_keyframe_header *hdr = &world_rt.kf_headers[kf_count++];

							hdr->key = obj_key;
							hdr->mesh = definition->meshes[0];
							hdr->owner = (unsigned int)owner;
							hdr->node_count = (unsigned int)definition->node_count;
							hdr->t_frac = t_frac;
							hdr->flags = kf_flags | (uploaded ? XGPU_WORLD_RT_KEYFRAME_UPLOAD : 0u);
							hdr->pos_offset[0] = pos_offset[0];
							hdr->pos_offset[1] = pos_offset[1];
							hdr->pos_offset[2] = pos_offset[2];
							hdr->trs_offset = uploaded ? (unsigned int)kf_trs_count : 0u;
							if (uploaded)
								kf_trs_count += 2 * definition->node_count;
						}
						next_entry->key = obj_key;
						next_entry->mesh = definition->meshes[0];
						next_entry->node_count = (unsigned int)definition->node_count;
						next_entry->tick = tick;
						next_entry->last_t_frac = t_frac;
						next_entry->last_flags = kf_flags;
						next_entry->last_pos_offset[0] = pos_offset[0];
						next_entry->last_pos_offset[1] = pos_offset[1];
						next_entry->last_pos_offset[2] = pos_offset[2];
						next_entry->is_camo = is_camo;
						continue;
					}
					/* GPU bone interpolation declined (ragdoll / framed substep / non-rotation / inactive):
					roll back tentative instance & glows and fall through to CPU XGPU_STREAM_WORLD_RT_POSES. */
					count = skinned_first_inst;
					world_rt.glow_count = glow_save;
				}
			}
#endif
#if defined(HALO_GUEST) && !defined(HARNESS_H)
			/* When use_parallel skipped world_proxies_source_nodes() above, the local
			 * player body (WORLD_RT_PLAYER && !object->held) still takes the synchronous
			 * CPU skinning path below and must populate world_rt.frames[] for this tick
			 * instead of skinning from stale frames left over by a previous pose/vehicle. */
			if (use_parallel && kind == WORLD_RT_PLAYER && !object->held)
				deferred_nodes = 1;
#endif
			if (deferred_nodes)
			{
				node_count = world_proxies_source_nodes(object->id, world_rt.frames, WORLD_RT_NODES);
				deferred_nodes = 0;
				if (node_count < definition->node_count)
					continue;
			}
			if (pose_count >= WORLD_RT_POSES)
				continue;
			world_rt.skinned_bytes += (unsigned long long)definition->triangles * WORLD_RT_TRIANGLE_BYTES;
#if defined(HALO_GUEST) && !defined(HARNESS_H)
			first_inst = count;
#endif
			instance = world_rt_instance_add(&count, definition->meshes[0], owner, kind);
			if (!instance)
				continue;
#if defined(HALO_GUEST) && !defined(HARNESS_H)
			if (use_parallel && !(kind == WORLD_RT_PLAYER && !object->held))
			{
				struct world_rt_pose *pose = &world_rt.poses[pose_count];

				memset(pose, 0, 16);
				pose->mesh = definition->meshes[0];
				pose->owner = (unsigned int)owner;
				pose->node_count = (unsigned int)definition->node_count;
				pose->key = (unsigned int)object->id;
				world_rt.inst_node[first_inst] = 0;
				world_rt.pose_diff_state[pose_count] = 0;
				if (world_rt.pose_camo)
					world_rt.pose_camo[pose_count] = (kind == WORLD_RT_CAMO) ? 1u : 0u;
				pose_count++;
			}
			else
#endif
			{
				world_rt_transform(&world_rt.frames[0], instance->transform);
				if (world_rt.pose_camo)
					world_rt.pose_camo[pose_count] = (kind == WORLD_RT_CAMO) ? 1u : 0u;
				world_rt_pose(definition, owner, (unsigned long)object->id, &world_rt.poses[pose_count++]);
			}
			instance->pad = (unsigned int)object->id;
			/* (its glowing parts the light tree's emitters, read from its
			skinning: xgpu_vulkan_rt.c's rt_emitters_mesh) */
			if (world_rt.instance_glows && kind == WORLD_RT_OBJECT && !sky &&
				definition->drawn)
				world_rt.instance_glows[count - 1] = 1;
			/* (its additive parts' glows, on their nodes as posed; none of a
			light fixture lit live: its light is its spot, its lens's glow that
			light seen. port: a held weapon's too, lt2's light of its own,
			xgpu_vulkan_rt_glowing) */
			if (kind != WORLD_RT_CAMO && definition->glow_count > 0 && !sky && lt_pass &&
				!dynamic_lights_fixture_lit(object->id))
				world_rt_glows_add(definition, object->id, owner, node_count, &count,
#if defined(HALO_GUEST) && !defined(HARNESS_H)
					(use_parallel && !(kind == WORLD_RT_PLAYER && !object->held)) ? world_rt.inst_node : NULL
#else
					NULL
#endif
					);
			/* (measuring: whether the first-person body's nodes move) */
#if defined(HALO_GUEST) && !defined(HARNESS_H)
			if (use_parallel && !(kind == WORLD_RT_PLAYER && !object->held))
			{
				struct world_rt_node_job *job = &world_rt.node_jobs[job_count++];

				job->object_id = object->id;
				job->definition = definition;
				job->first_inst = first_inst;
				job->inst_count = count - first_inst;
				job->pose_idx = pose_count - 1;
				job->node_count = node_count;
				job->kind = WORLD_RT_JOB_SKINNED;
				job->fallback = 0;
				if (kind == WORLD_RT_PLAYER)
					player_pose_idx = pose_count - 1;
			}
			else
#endif
			if (kind == WORLD_RT_PLAYER)
			{
				world_rt_player_posed(&world_rt.poses[pose_count - 1]);
#ifndef HARNESS_H
				/* Native Mode 2 VisBuf first-person legs: emit a companion
				skinned instance posed with first_person_legs_node_matrices()
				(head & arms folded into neck/shoulders) using WORLD_RT_SHADOWLESS
				(TLAS mask 0 on host, VisBuf kind_code 1, LT2_OWNER_PLAYER_LEGS_BIT)
				so Master Chief's legs render with full Chief R15 PBR & DLSS-RR
				without self-occluding against the WORLD_RT_PLAYER shadow body. */
				if (!object->held && world_rt.render_geometry && pose_count < WORLD_RT_POSES &&
					count < WORLD_RT_INSTANCES)
				{
					struct world_proxies_frame legs_frames[WORLD_RT_NODES];
					short legs_nodes = world_proxies_source_first_person_legs_nodes(
						object->id, legs_frames, WORLD_RT_NODES);

					if (legs_nodes >= definition->node_count)
					{
						struct world_ao_instance *legs_inst = world_rt_instance_add(
							&count, definition->meshes[0], owner, WORLD_RT_SHADOWLESS);

						if (legs_inst)
						{
							unsigned int legs_key = (unsigned int)object->id ^ 0x40000000u;
							struct world_rt_pose *legs_pose = &world_rt.poses[pose_count];
							short ni;

							if (!legs_key)
								legs_key = 0x40000001u;
							world_rt_transform(&legs_frames[0], legs_inst->transform);
							legs_inst->pad = legs_key;
							memset(legs_pose, 0, 16);
							legs_pose->mesh = definition->meshes[0];
							legs_pose->owner = (unsigned int)owner;
							legs_pose->node_count = (unsigned int)definition->node_count;
							legs_pose->key = legs_key;
							for (ni = 0; ni < definition->node_count; ni++)
								world_rt_transform(&legs_frames[ni], legs_pose->transforms[ni]);
							if (world_rt.pose_camo)
								world_rt.pose_camo[pose_count] = 0u;
							pose_count++;
							world_rt.skinned_bytes += (unsigned long long)definition->triangles *
								WORLD_RT_TRIANGLE_BYTES;
						}
					}
				}
#endif
			}
			continue;
		}
		/* (each node's collision mesh of the permutation the object has now:
		a dead Jackal's shield is off, its frame alone left, #1311) */
#if defined(HALO_GUEST) && !defined(HARNESS_H)
		first_inst = count;
#endif
		fixture_lit = (lt_pass && !object->held && !object->first_person) ?
			dynamic_lights_fixture_lit(object->id) : 0;
		permutation_count = definition->any_permuted ?
			world_proxies_source_permutations(object->id, world_rt.permutations, WORLD_RT_NODES) : 0;
		for (node_index = 0; node_index < node_count && node_index < definition->node_count; node_index++)
		{
			struct world_ao_instance *instance;
			int permutation = node_index < permutation_count ? world_rt.permutations[node_index] : 0;
			unsigned short mesh = permutation == 0 ? definition->meshes[node_index] :
				permutation > 0 && permutation < WORLD_RT_PERMUTATIONS ?
					definition->permuted[node_index][permutation - 1] : 0;

			if (!mesh)
				continue;
			instance = world_rt_instance_add(&count, mesh, owner, kind);
			if (instance)
			{
#if defined(HALO_GUEST) && !defined(HARNESS_H)
				if (use_parallel)
					world_rt.inst_node[count - 1] = (unsigned char)node_index;
				else
#endif
					world_rt_transform(&world_rt.frames[node_index], instance->transform);
				/* (a light fixture lit live: its glow's light is its spot,
				not the light tree's) */
				if (fixture_lit)
					instance->pad = WORLD_RT_INSTANCE_OWN_LIGHT;
				/* (else its glowing parts the light tree's emitters, as its
				node's render mesh: xgpu_vulkan_rt.c's rt_emitters_mesh) */
				else if (world_rt.instance_glows && kind == WORLD_RT_OBJECT && !sky &&
					definition->drawn)
					world_rt.instance_glows[count - 1] = 1;
			}
		}
		/* (its additive parts' glows, on their nodes, moved with it; as
		above, none of a light fixture lit live. A held weapon's too: lt2
		takes each glowing object as a light of its own, a needler's in its
		holder's hand lighting the ground about it (xgpu_vulkan_rt.c's
		xgpu_vulkan_rt_glowing), its holder left unlit by it (its owner) */
		if (definition->glow_count > 0 && !sky && !fixture_lit && lt_pass)
			world_rt_glows_add(definition, object->id, owner, node_count, &count,
#if defined(HALO_GUEST) && !defined(HARNESS_H)
				use_parallel ? world_rt.inst_node : NULL
#else
				NULL
#endif
				);
#if defined(HALO_GUEST) && !defined(HARNESS_H)
		if (use_parallel && count > first_inst)
		{
			struct world_rt_node_job *job = &world_rt.node_jobs[job_count++];

			job->object_id = object->id;
			job->definition = definition;
			job->first_inst = first_inst;
			job->inst_count = count - first_inst;
			job->pose_idx = -1;
			job->node_count = node_count;
			job->kind = WORLD_RT_JOB_RIGID;
			job->fallback = 0;
		}
#endif
	}
	}
	world_rt.adding_object = world_rt.adding_definition = -1;
#if defined(HALO_GUEST) && !defined(HARNESS_H)
	if (use_parallel && job_count > 0)
	{
		long j;

		if (job_count >= 16)
			render_workers_parallel_for(job_count, 8, world_rt_node_jobs_worker, NULL);
		else
			world_rt_node_jobs_worker(NULL, 0, job_count, 0);
		world_rt.pose_diff_ready = 1;
		for (j = 0; j < job_count; j++)
		{
			struct world_rt_node_job const *job = &world_rt.node_jobs[j];
			short got;
			long k;

			if (!job->fallback)
				continue;
			got = world_proxies_source_nodes(job->object_id, world_rt.frames, WORLD_RT_NODES);
			if (got <= 0)
				continue;
			if (job->kind == WORLD_RT_JOB_BOX)
			{
				world_rt_box_transform(&world_rt.frames[0], job->definition->sphere,
					world_rt.instances[job->first_inst].transform);
			}
			else if (job->kind == WORLD_RT_JOB_SKINNED && job->pose_idx >= 0)
			{
				struct world_rt_pose *pose = &world_rt.poses[job->pose_idx];
				short n;

				world_rt_transform(&world_rt.frames[0], world_rt.instances[job->first_inst].transform);
				for (n = 0; n < (short)pose->node_count && n < got; n++)
					world_rt_transform(&world_rt.frames[n], pose->transforms[n]);
				for (k = 1; k < job->inst_count; k++)
				{
					unsigned char node = world_rt.inst_node[job->first_inst + k];

					if (node < got)
						world_rt_transform(&world_rt.frames[node],
							world_rt.instances[job->first_inst + k].transform);
				}
				world_rt.pose_diff_state[job->pose_idx] = 0;
			}
			else
			{
				for (k = 0; k < job->inst_count; k++)
				{
					unsigned char node = world_rt.inst_node[job->first_inst + k];

					if (node < got)
						world_rt_transform(&world_rt.frames[node],
							world_rt.instances[job->first_inst + k].transform);
				}
			}
		}
		if (player_pose_idx >= 0)
			world_rt_player_posed(&world_rt.poses[player_pose_idx]);
	}
#endif
	/* (as drawn) the first-person weapon and hands as last drawn, their own
	mask's, on their nodes */
	if (world_rt.render_geometry)
	{
		int which;

		for (which = 0; which < 2 && count < WORLD_RT_INSTANCES; which++)
		{
			long model, unit;
			short node_count = world_rt_source_first_person(which, &model, &unit, world_rt.frames, WORLD_RT_NODES);
			struct world_rt_definition const *definition = node_count > 0 ?
				world_rt_definition(model, world_rt_source_detail(model, -1)) : NULL;
			unsigned long owner = WORLD_RT_FIRST_PERSON_OWNER + (unsigned long)which;
			short node_index;

			if (!definition || !definition->drawn || node_count < definition->node_count)
				continue;
			if (definition->skinned)
			{
				struct world_ao_instance *instance;

				if (pose_count >= WORLD_RT_POSES)
					continue;
				instance = world_rt_instance_add(&count, definition->meshes[0], owner, WORLD_RT_FIRST_PERSON);
				if (!instance)
					continue;
				world_rt_transform(&world_rt.frames[0], instance->transform);
				if (world_rt.pose_camo)
					world_rt.pose_camo[pose_count] = 0u;
				world_rt_pose(definition, owner, owner, &world_rt.poses[pose_count++]);
#if defined(HALO_GUEST) && !defined(HARNESS_H)
				if (world_rt.pose_diff_state)
					world_rt.pose_diff_state[pose_count - 1] = 0;
#endif
				instance->pad = (unsigned int)owner;
				continue;
			}
			for (node_index = 0; node_index < definition->node_count; node_index++)
			{
				struct world_ao_instance *instance;

				if (!definition->meshes[node_index])
					continue;
				instance = world_rt_instance_add(&count, definition->meshes[node_index], owner, WORLD_RT_FIRST_PERSON);
				if (instance)
					world_rt_transform(&world_rt.frames[node_index], instance->transform);
			}
		}
		world_rt_source_first_person_next();
	}
	world_rt_alpha_textures_flush();
	/* Send material names & evals BEFORE poses/keyframes so host pending mesh
	refinement (warthog_r8, chief_mp_r15, etc.) resolves before any rt.skinned[]
	instance binds to an unrefined mesh ID on frame 0. */
	world_rt_material_evals_frame();
	world_rt_poses_send(pose_count);
#ifndef HARNESS_H
	if (gpu_interp_on)
	{
		struct world_rt_kf_sent *kf_swap;

		if (kf_count > 0)
			xgpu_backend_world_rt_keyframes(world_rt.kf_headers, (unsigned long)kf_count,
				kf_trs_count > 0 ? world_rt.kf_trs : NULL, (unsigned long)kf_trs_count);
		kf_swap = world_rt.kf_sent;
		world_rt.kf_sent = world_rt.kf_next;
		world_rt.kf_next = kf_swap;
		world_rt.kf_sent_count = kf_next_count;
	}
	else
	{
		world_rt.kf_sent_count = 0;
	}
#endif
	count = world_rt_stable_remap(count, static_end);
	world_rt_instance_colours(count);
	world_rt_glows_send();
	world_rt_instances_send(count);
#ifndef HARNESS_H
	if (world_rt_bsp_has_water() || world_rt.sent_water_wake_count > 0)
	{
		struct world_rt_water_wake wakes[WORLD_RT_WATER_WAKES];
		unsigned int wake_count = world_rt_source_water_wakes(wakes, WORLD_RT_WATER_WAKES);

		if (wake_count > 0 || world_rt.sent_water_wake_count > 0)
		{
			halo_world_rt_water_wakes(wake_count ? wakes : NULL, wake_count);
			world_rt.sent_water_wake_count = wake_count;
		}
	}
	{
		struct world_rt_weather weather_state;

		if (world_rt_source_weather(&weather_state) &&
			(weather_state.kind != WORLD_RT_WEATHER_NONE ||
			 !world_rt.sent_weather ||
			 world_rt.sent_weather_kind != weather_state.kind ||
			 world_rt.sent_weather_flags != weather_state.flags))
		{
			halo_world_rt_weather(&weather_state);
			world_rt.sent_weather = 1;
			world_rt.sent_weather_kind = weather_state.kind;
			world_rt.sent_weather_flags = weather_state.flags;
		}
	}
	{
		struct world_rt_blast blasts[WORLD_RT_BLASTS];
		unsigned int blast_count = world_rt_source_blasts(blasts, WORLD_RT_BLASTS);

		if (blast_count > 0 || world_rt.sent_blast_count > 0)
		{
			halo_world_rt_blasts(blast_count ? blasts : NULL, blast_count);
			world_rt.sent_blast_count = blast_count;
		}
	}
	{
		static struct world_rt_vol_effect vol_effects[WORLD_RT_VOL_EFFECTS];
		unsigned int vol_count = world_rt_source_vol_effects(vol_effects, WORLD_RT_VOL_EFFECTS);

		if (vol_count > 0 || world_rt.sent_vol_effect_count > 0)
		{
			halo_world_rt_vol_effects(vol_count ? vol_effects : NULL, vol_count);
			world_rt.sent_vol_effect_count = vol_count;
		}
	}
	{
		extern unsigned int rasterizer_decals_port_collect_blood_pbr(void *out_decals, unsigned int maximum, int enable);
		static struct world_rt_blood_decal blood_decals[WORLD_RT_BLOOD_DECALS];
		int blood_on;
		long now_ticks;

		if (!world_rt.blood_env_cached)
		{
			char const *blood_env = getenv("HALO_PBR_BLOOD");

			world_rt.blood_env_cached = (!blood_env || !*blood_env || atoi(blood_env) != 0) ? 1 : -1;
		}
		blood_on = lt_lights_pass_on() && world_rt.blood_env_cached > 0;
		now_ticks = world_rt_game_ticks_now();
		/* Combat blood decals and bloody footprint/tire tracks depend purely on
		30 Hz game ticks (game_time_get()); host visibility.blood_decals persists
		across intermediate 120-240 Hz render frames. */
		if (!world_rt.blood_tick_valid || now_ticks != world_rt.blood_last_tick ||
			blood_on != world_rt.blood_last_on)
		{
			unsigned int combat_max = WORLD_RT_BLOOD_DECALS > 256u ? (WORLD_RT_BLOOD_DECALS - 256u) : WORLD_RT_BLOOD_DECALS;
			unsigned int blood_count = rasterizer_decals_port_collect_blood_pbr(
				blood_decals, combat_max, blood_on);

			blood_count = world_rt_blood_tracks_update(
				blood_decals, blood_count, WORLD_RT_BLOOD_DECALS, blood_on);
			if (blood_count > 0 || world_rt.sent_blood_decal_count > 0)
			{
				halo_world_rt_blood_decals(blood_count ? blood_decals : NULL, blood_count);
				world_rt.sent_blood_decal_count = blood_count;
			}
			world_rt.blood_tick_valid = 1;
			world_rt.blood_last_tick = now_ticks;
			world_rt.blood_last_on = blood_on;
		}
	}
	{
		extern int sky_planets_build_atmo(struct world_rt_sky_atmo *out);
		extern unsigned int time_of_day_sky_gen(void);
		void const *cur_bsp = world_rt_current_bsp_ptr();
		int cur_pass = lt_lights_pass_on() != 0;
		unsigned int cur_sun_gen = time_of_day_sky_gen();

		if (!world_rt.sky_atmo_cached_valid ||
			world_rt.sky_atmo_cached_bsp != cur_bsp ||
			world_rt.sky_atmo_cached_pass != cur_pass ||
			world_rt.sky_atmo_cached_sun_gen != cur_sun_gen)
		{
			struct world_rt_sky_atmo sky_atmo;
			int sky_atmo_ok = sky_planets_build_atmo(&sky_atmo);

			world_rt.sky_atmo_cached_bsp = cur_bsp;
			world_rt.sky_atmo_cached_pass = cur_pass;
			world_rt.sky_atmo_cached_sun_gen = cur_sun_gen;
			world_rt.sky_atmo_cached_valid = 1;
			if (sky_atmo_ok)
			{
				if (!world_rt.sent_sky_atmo ||
					world_rt.sent_sky_atmo_gen != sky_atmo.sky_gen ||
					world_rt.sent_sky_atmo_flags != sky_atmo.enabled_flags ||
					world_rt.sent_sky_atmo_sun_gen != cur_sun_gen)
				{
					halo_world_rt_sky_atmo(&sky_atmo);
					world_rt.sent_sky_atmo = 1;
					world_rt.sent_sky_atmo_gen = sky_atmo.sky_gen;
					world_rt.sent_sky_atmo_flags = sky_atmo.enabled_flags;
					world_rt.sent_sky_atmo_sun_gen = cur_sun_gen;
				}
			}
			else if (world_rt.sent_sky_atmo)
			{
				halo_world_rt_sky_atmo(NULL);
				world_rt.sent_sky_atmo = 0;
				world_rt.sent_sky_atmo_gen = 0u;
				world_rt.sent_sky_atmo_flags = 0u;
				world_rt.sent_sky_atmo_sun_gen = 0u;
			}
		}
	}
#endif
	/* (measuring) */
	if (world_rt.counts_wanted > 0)
	{
		world_rt.count_instances += count;
		if (++world_rt.count_frames >= 600)
		{
			printf("world ao: the ray-traced scene's %.1f instances a frame; %lu meshes made, %ld triangles\n",
				(double)world_rt.count_instances / 600.0, world_rt.next_mesh - 1, world_rt.count_triangles);
			printf("world ao: glows this frame %ld\n", world_rt.glow_count);
			fflush(stdout);
			world_rt.count_frames = world_rt.count_instances = 0;
		}
	}
}

int world_rt_object_traced(long object_index)
{
	unsigned long slot = (unsigned long)object_index & 0xffffu;

	return world_rt.framed && object_index != -1 && slot < WORLD_RT_TRACED &&
		world_rt.traced_id[slot] == (unsigned long)object_index && world_rt.traced_frame[slot] == world_rt.frame;
}

int world_rt_object_glows(long object_index)
{
	unsigned long slot = (unsigned long)object_index & 0xffffu;
	long index;

	if (!world_rt.framed || object_index == -1)
		return 0;
	if (slot < WORLD_RT_TRACED && world_rt.glow_id[slot] == (unsigned long)object_index &&
		world_rt.glow_frame[slot] == world_rt.frame)
		return 1;
	return 0;
}

void world_rt_map_unloaded(void)
{
	world_rt_source_first_person_forget();
	world_rt.undrawn_said = 0;
	/* (the scene and its textures' slots let go of: the slots name the map's
	textures and images, whose memory goes with the map) */
	if (world_rt.sent || world_rt.slot_count)
		halo_world_ao_mesh(0, 0, NULL);
	world_rt.sent = 0;
	world_rt.next_mesh = 1;
	world_rt.structure = world_rt.box = 0;
	world_rt.bsp_index = -1;
	world_rt.render_due = 0;
	world_rt.preloaded = world_rt.preloading = 0;
	world_rt.render_geometry_ready = 0;
	world_rt.last_render_geometry = 0;
	{
		int bsp_index;

		for (bsp_index = 0; bsp_index < WORLD_RT_BSPS; bsp_index++)
			free(world_rt.bsps[bsp_index].glows);
	}
	memset(world_rt.bsps, 0, sizeof(world_rt.bsps));
	memset(world_rt.casing_meshes, 0, sizeof(world_rt.casing_meshes));
	memset(world_rt.casing_mesh_defs, 0, sizeof(world_rt.casing_mesh_defs));
	free(world_rt.materials);
	world_rt.materials = NULL;
	world_rt.material_count = 0;
	free(world_rt.evals);
	free(world_rt.eval_shaders);
	free(world_rt.eval_find_hash);
	free(world_rt.eval_frames);
	free(world_rt.eval_sent_frames);
	free(world_rt.eval_active);
	world_rt.evals = NULL;
	world_rt.eval_shaders = NULL;
	world_rt.eval_find_hash = NULL;
	world_rt.eval_frames = NULL;
	world_rt.eval_sent_frames = NULL;
	world_rt.eval_active = NULL;
	world_rt.eval_count = 0;
	world_rt.eval_active_count = 0;
	world_rt.eval_sent_count = 0;
	world_rt.eval_frame_sent = 0;
	world_rt.eval_last_material_count = -1;
	world_rt.shader_ht_material_count = -1;
	free(world_rt.eval_model);
	world_rt.eval_model = NULL;
	world_rt.unevaluated_count = 0;
	world_rt.bsp_eval_failed = 0;
	free(world_rt.slots);
	world_rt.slots = NULL;
	world_rt.slot_count = 0;
	world_rt.textures_dirty = 0;
	world_rt.lightmap_sizes_pending = 0;
	world_rt.alpha_flush_pending = 0;
	free(world_rt.blob);
	world_rt.blob = NULL;
	world_rt.blob_capacity = 0;
	world_rt.framed = 0;
	world_rt.instances_sent = world_rt.colours_sent = 0;
	world_rt.facts_valid = 0;
	world_rt.sent_count = world_rt.sent_pose_count = 0;
#ifndef HARNESS_H
	world_rt.kf_sent_count = 0;
	world_rt.blood_tick_valid = 0;
	world_rt.sky_atmo_cached_valid = 0;
	world_rt.sky_atmo_cached_bsp = NULL;
	world_rt.still_xform_last_next_id = -1;
	if (world_rt.still_xforms)
	{
		long sx;

		for (sx = 0; sx < WORLD_RT_STILL_XFORMS; sx++)
			world_rt.still_xforms[sx].id = -1;
	}
	world_rt_bsp_water_reset();
#endif
	world_rt.sent_colour_count = 0;
#if defined(HALO_GUEST) && !defined(HARNESS_H)
	world_rt.pose_diff_ready = 0;
#endif
	world_rt.stable_count = 0;
	world_rt.stable_static_end = 0;
	world_rt.stable_age = 0;
	world_rt.stable_active_count = 0;
	world_rt.stable_identity_packed = 0;
	world_rt.stable_tomb_mesh = 0;
	/* (the objects' classes are the map's: a handle may be another's in the next) */
	world_rt_source_still_forget();
	world_rt_source_permutations_forget();
	world_rt.full_logged = 0;
	world_rt.count_triangles = 0;
	world_rt.render_bytes = world_rt.skinned_bytes = 0;
	world_rt.past_logged = 0;
	world_rt.permuted_said = 0;
	world_rt.permuted_last = -1;
	if (world_rt.definitions)
	{
		long index;

		for (index = 0; index < WORLD_RT_DEFINITIONS; index++)
		{
			if (world_rt.definitions[index].definition != -1)
				free(world_rt.definitions[index].glows);
		}
	}
	free(world_rt.definitions);
	world_rt.definitions = NULL;
	world_rt.glow_count = world_rt.sent_glow_count = 0;
	world_rt.glows_sent = 0;
	free(world_rt.triangles);
	world_rt.triangles = NULL;
	world_rt.triangle_capacity = 0;
#ifndef HARNESS_H
	world_rt_source_water_wakes_reset();
	if (world_rt.sent_water_wake_count > 0)
	{
		halo_world_rt_water_wakes(NULL, 0);
		world_rt.sent_water_wake_count = 0;
	}
	if (world_rt.sent_weather)
	{
		halo_world_rt_weather(NULL);
		world_rt.sent_weather = 0;
		world_rt.sent_weather_kind = WORLD_RT_WEATHER_NONE;
		world_rt.sent_weather_flags = 0u;
	}
	world_rt_source_blasts_reset();
	if (world_rt.sent_blast_count > 0)
	{
		halo_world_rt_blasts(NULL, 0);
		world_rt.sent_blast_count = 0;
	}
	world_rt_source_vol_effects_reset();
	if (world_rt.sent_vol_effect_count > 0)
	{
		halo_world_rt_vol_effects(NULL, 0);
		world_rt.sent_vol_effect_count = 0;
	}
	{
		extern unsigned int rasterizer_decals_port_collect_blood_pbr(void *out_decals, unsigned int maximum, int enable);

		rasterizer_decals_port_collect_blood_pbr(NULL, 0u, 0);
		world_rt_blood_tracks_reset();
	}
	if (world_rt.sent_blood_decal_count > 0)
	{
		halo_world_rt_blood_decals(NULL, 0);
		world_rt.sent_blood_decal_count = 0;
	}
	if (world_rt.sent_sky_atmo)
	{
		halo_world_rt_sky_atmo(NULL);
		world_rt.sent_sky_atmo = 0;
		world_rt.sent_sky_atmo_gen = 0u;
		world_rt.sent_sky_atmo_flags = 0u;
	}
#endif
}

#ifndef HARNESS_H
/* =========================================================================
World-space PBR bloody footprints & Warthog/Scorpion bloody tire tracks.
Tracks live biped boot wetness and independent 4-wheel/tread wetness when
moving through combat blood puddles, emitting persistent world-space decals
into a 256-slot FIFO ring buffer appended after combat blood puddles (up to
WORLD_RT_BLOOD_DECALS = 512).
========================================================================= */
#include "cseries.h"
#include "math/real_math.h"
#include "objects/object_definitions.h"
#include "objects/object_types.h"
#include "objects/objects.h"
#include "units/bipeds.h"
#include "units/biped_definitions.h"
#include "units/vehicles.h"
#include "game/players.h"
#include "game/game.h"
#include "scenario/scenario.h"
#include "scenario/fog_definitions.h"
#include "structures/structures.h"
#include "structures/structure_bsp_definitions.h"
#include "tag_files/tag_groups.h"
#include "render/render.h"

extern boolean tag_index_is_group(long tag_index, long group_tag);

static struct
{
	void const *bsp;
	void const *tag_instances;
	long tag_count;
	int has_water;
} world_rt_water_cache;

static void world_rt_bsp_water_reset(void)
{
	world_rt_water_cache.bsp = NULL;
	world_rt_water_cache.tag_instances = NULL;
	world_rt_water_cache.tag_count = 0;
	world_rt_water_cache.has_water = 0;
}

static long world_rt_game_ticks_now(void)
{
	return game_time_get();
}

static long world_rt_object_next_id(void)
{
	return (object_header_data && object_header_data->valid) ?
		(long)(unsigned short)object_header_data->next_identifier : -1;
}

static void const *world_rt_current_bsp_ptr(void)
{
	return (void const *)global_structure_bsp_get();
}

/* Check once per BSP load whether the BSP has any water fog volume or any
shader_transparent_water ('swat') tag in the map. Dry maps (Blood Gulch,
Pillar of Autumn, etc.) early-out of world_rt_source_water_wakes() in O(1)
instead of walking all 2048 object slots on every 120 Hz frame. */
static int world_rt_bsp_has_water(void)
{
	struct structure_bsp const *bsp = global_structure_bsp_get();
	long index;

	if (!bsp)
		return 0;
	if (world_rt_water_cache.bsp == (void const *)bsp &&
		world_rt_water_cache.tag_instances == (void const *)global_tag_instances &&
		world_rt_water_cache.tag_count == global_tag_count)
		return world_rt_water_cache.has_water;
	world_rt_water_cache.bsp = (void const *)bsp;
	world_rt_water_cache.tag_instances = (void const *)global_tag_instances;
	world_rt_water_cache.tag_count = global_tag_count;
	world_rt_water_cache.has_water = 0;
	for (index = 0; bsp->clusters.address && index < bsp->clusters.count; index++)
	{
		struct structure_cluster const *cluster =
			TAG_BLOCK_GET_ELEMENT(&bsp->clusters, index, struct structure_cluster);
		short fog_ref = cluster->fog_reference;
		short fog_palette_index;
		long fog_index;

		if (fog_ref == NONE)
			continue;
		if (TEST_FLAG((word)fog_ref, 15))
		{
			short plane_idx = (short)(fog_ref & SHORT_MAX);

			if (plane_idx < 0 || plane_idx >= bsp->fog_planes.count || !bsp->fog_planes.address)
				continue;
			fog_palette_index = TAG_BLOCK_GET_ELEMENT(&bsp->fog_planes, plane_idx,
				struct structure_fog_plane)->region_index;
		}
		else
		{
			fog_palette_index = (short)(fog_ref & SHORT_MAX);
		}
		fog_index = scenario_fog_region_get_fog_index(fog_palette_index);
		if (fog_index != NONE)
		{
			struct fog_definition const *fog = fog_definition_get(fog_index);

			if (fog && TEST_FLAG(fog->flags, 0))
			{
				world_rt_water_cache.has_water = 1;
				return 1;
			}
		}
	}
	if (global_tag_instances && global_tag_count > 0)
	{
		for (index = 0; index < global_tag_count; index++)
		{
			if (global_tag_instances[index].group_tag == 'swat' &&
				global_tag_instances[index].base_address)
			{
				world_rt_water_cache.has_water = 1;
				return 1;
			}
		}
	}
	return 0;
}

#define BLOOD_TRACK_RING_MAX 128u
#define BLOOD_TRACK_ACTORS_MAX 32u
#define BLOOD_TRACK_LIFETIME_SEC 90.0f
#define BLOOD_TRACK_FADE_START_SEC 40.0f
#define BLOOD_TRACK_SOAK_MAX_AGE_SEC 90.0f
#define BLOOD_TRACK_RANGE_SQ (40.0f * 40.0f)

struct blood_track_slot
{
	struct world_rt_blood_decal decal;
	float base_intensity;
	int active;
};

struct blood_track_actor
{
	long object_index;
	int is_vehicle; /* 0 = biped, 1 = warthog, 2 = scorpion */
	unsigned long last_frame;
	/* biped state */
	float prev_pos[3];
	int prev_valid;
	float wetness;
	unsigned int species;
	float dist_accum;
	unsigned int step_parity;
	float puddle_normal[3];
	/* vehicle 4-wheel / tread pod state */
	float wheel_prev[4][3];
	float wheel_anchor[4][3];
	int wheel_prev_valid[4];
	int wheel_anchor_valid[4];
	float wheel_wet[4];
	unsigned int wheel_species[4];
	float wheel_phase[4];
};

static struct blood_track_slot blood_track_ring[BLOOD_TRACK_RING_MAX];
static unsigned int blood_track_head;
static unsigned int blood_track_seq;
static struct blood_track_actor blood_track_actors[BLOOD_TRACK_ACTORS_MAX];
static unsigned long blood_track_frame;
static long blood_track_last_ticks;
static int blood_track_ticks_valid;
static int blood_track_inited;

static int blood_track_stristr(char const *hay, char const *needle)
{
	char const *h;
	char const *n;
	unsigned char hc, nc;

	if (!hay || !needle || !*needle)
		return 0;
	for (; *hay; hay++)
	{
		h = hay;
		n = needle;
		while (*h && *n)
		{
			hc = (unsigned char)*h;
			nc = (unsigned char)*n;
			if (hc >= 'A' && hc <= 'Z')
				hc = (unsigned char)(hc - 'A' + 'a');
			if (nc >= 'A' && nc <= 'Z')
				nc = (unsigned char)(nc - 'A' + 'a');
			if (hc != nc)
				break;
			h++;
			n++;
		}
		if (!*n)
			return 1;
	}
	return 0;
}

static int blood_track_classify_vehicle(char const *name)
{
	if (!name || !*name)
		return 0;
	if (blood_track_stristr(name, "warthog") || blood_track_stristr(name, "rwarthog"))
		return 1;
	if (blood_track_stristr(name, "scorpion"))
		return 2;
	return 0;
}

static int blood_track_biped_has_boots(char const *name)
{
	if (!name || !*name)
		return 0;
	if (blood_track_stristr(name, "cyborg") ||
		blood_track_stristr(name, "marine") ||
		blood_track_stristr(name, "crew") ||
		blood_track_stristr(name, "captain") ||
		blood_track_stristr(name, "spartan") ||
		blood_track_stristr(name, "odst") ||
		blood_track_stristr(name, "pilot"))
		return 1;
	return 0;
}

#define BLOOD_TRACK_VCLASS_CACHE 32
static struct
{
	void const *scenario;
	int count;
	long def[BLOOD_TRACK_VCLASS_CACHE];
	signed char vclass[BLOOD_TRACK_VCLASS_CACHE];
} blood_track_vclass_cache;

static struct
{
	void const *scenario;
	int count;
	long def[BLOOD_TRACK_VCLASS_CACHE];
	signed char has_boots[BLOOD_TRACK_VCLASS_CACHE];
} blood_track_biped_cache;

static int blood_track_biped_has_boots_def(long definition_index)
{
	void const *scenario;
	int i, has_boots;

	if (definition_index == NONE)
		return 0;
	scenario = global_scenario_try_and_get();
	if (blood_track_biped_cache.scenario != scenario)
	{
		blood_track_biped_cache.scenario = scenario;
		blood_track_biped_cache.count = 0;
	}
	for (i = 0; i < blood_track_biped_cache.count; i++)
	{
		if (blood_track_biped_cache.def[i] == definition_index)
			return (int)blood_track_biped_cache.has_boots[i];
	}
	has_boots = blood_track_biped_has_boots(tag_get_name(definition_index));
	if (blood_track_biped_cache.count < BLOOD_TRACK_VCLASS_CACHE)
	{
		i = blood_track_biped_cache.count++;
		blood_track_biped_cache.def[i] = definition_index;
		blood_track_biped_cache.has_boots[i] = (signed char)has_boots;
	}
	return has_boots;
}

static int blood_track_classify_vehicle_def(long definition_index)
{
	void const *scenario;
	int i, vclass;

	if (definition_index == NONE)
		return 0;
	scenario = global_scenario_try_and_get();
	if (blood_track_vclass_cache.scenario != scenario)
	{
		blood_track_vclass_cache.scenario = scenario;
		blood_track_vclass_cache.count = 0;
	}
	for (i = 0; i < blood_track_vclass_cache.count; i++)
	{
		if (blood_track_vclass_cache.def[i] == definition_index)
			return (int)blood_track_vclass_cache.vclass[i];
	}
	vclass = blood_track_classify_vehicle(tag_get_name(definition_index));
	if (blood_track_vclass_cache.count < BLOOD_TRACK_VCLASS_CACHE)
	{
		i = blood_track_vclass_cache.count++;
		blood_track_vclass_cache.def[i] = definition_index;
		blood_track_vclass_cache.vclass[i] = (signed char)vclass;
	}
	return vclass;
}

static void world_rt_blood_tracks_reset(void)
{
	unsigned int i;

	memset(blood_track_ring, 0, sizeof(blood_track_ring));
	memset(blood_track_actors, 0, sizeof(blood_track_actors));
	for (i = 0u; i < BLOOD_TRACK_ACTORS_MAX; i++)
		blood_track_actors[i].object_index = NONE;
	blood_track_head = 0u;
	blood_track_seq = 1u;
	blood_track_frame = 0ul;
	blood_track_last_ticks = 0l;
	blood_track_ticks_valid = 0;
	blood_track_inited = 1;
	blood_track_vclass_cache.scenario = NULL;
	blood_track_vclass_cache.count = 0;
	blood_track_biped_cache.scenario = NULL;
	blood_track_biped_cache.count = 0;
}

static int blood_track_actor_is_wet(struct blood_track_actor const *a)
{
	int w;

	if (!a || a->object_index == NONE)
		return 0;
	if (!a->is_vehicle)
		return a->wetness > 0.08f ? 1 : 0;
	for (w = 0; w < 4; w++)
	{
		if (a->wheel_wet[w] > 0.08f)
			return 1;
	}
	return 0;
}

static struct blood_track_actor *blood_track_actor_find(long object_index, int create)
{
	unsigned int i;
	unsigned int free_slot = BLOOD_TRACK_ACTORS_MAX;
	unsigned int stale_slot = BLOOD_TRACK_ACTORS_MAX;
	unsigned int dry_slot = BLOOD_TRACK_ACTORS_MAX;
	unsigned int oldest_slot = 0u;
	unsigned long dry_age = 0ul;
	unsigned long oldest_age = 0ul;
	unsigned int chosen;

	for (i = 0u; i < BLOOD_TRACK_ACTORS_MAX; i++)
	{
		if (blood_track_actors[i].object_index == object_index)
			return &blood_track_actors[i];
		if (blood_track_actors[i].object_index == NONE)
		{
			if (free_slot == BLOOD_TRACK_ACTORS_MAX)
				free_slot = i;
		}
		else if (create)
		{
			unsigned long age = blood_track_frame - blood_track_actors[i].last_frame;
			if (age > 30ul && stale_slot == BLOOD_TRACK_ACTORS_MAX)
				stale_slot = i;
			if (!blood_track_actor_is_wet(&blood_track_actors[i]) &&
				(dry_slot == BLOOD_TRACK_ACTORS_MAX || age > dry_age))
			{
				dry_slot = i;
				dry_age = age;
			}
			if (age >= oldest_age)
			{
				oldest_age = age;
				oldest_slot = i;
			}
		}
	}
	if (!create)
		return NULL;

	if (free_slot < BLOOD_TRACK_ACTORS_MAX)
		chosen = free_slot;
	else if (stale_slot < BLOOD_TRACK_ACTORS_MAX)
		chosen = stale_slot;
	else if (dry_slot < BLOOD_TRACK_ACTORS_MAX)
		chosen = dry_slot;
	else
		chosen = oldest_slot;

	memset(&blood_track_actors[chosen], 0, sizeof(blood_track_actors[chosen]));
	blood_track_actors[chosen].object_index = object_index;
	blood_track_actors[chosen].last_frame = blood_track_frame;
	blood_track_actors[chosen].puddle_normal[0] = 0.0f;
	blood_track_actors[chosen].puddle_normal[1] = 0.0f;
	blood_track_actors[chosen].puddle_normal[2] = 1.0f;
	return &blood_track_actors[chosen];
}

static int blood_track_find_puddle(
	struct world_rt_blood_decal const *decals,
	unsigned int base_count,
	float px, float py, float pz,
	float r_scale, float pad_r, float z_tol,
	unsigned int *out_species,
	float out_normal[3],
	int *out_dense_center,
	float *out_freshness)
{
	unsigned int i;
	int found = 0;
	int dense = 0;
	float best_d2 = 1.0e20f;
	float best_freshness = 0.0f;
	unsigned int best_species = 0u;
	float best_nx = 0.0f, best_ny = 0.0f, best_nz = 1.0f;

	for (i = 0u; i < base_count; i++)
	{
		struct world_rt_blood_decal const *d = &decals[i];
		float nz_abs, dz, dx, dy, d2, eff_r, soak_r, dense_r, fresh;

		if ((d->species_flags & (WORLD_RT_BLOOD_FLAG_BOOTPRINT | WORLD_RT_BLOOD_FLAG_TIRE)) != 0u)
			continue;
		if (d->intensity <= 0.16f || d->age_sec >= BLOOD_TRACK_SOAK_MAX_AGE_SEC)
			continue;
		nz_abs = fabsf(d->normal[2]);
		if (nz_abs <= 0.55f)
			continue;
		dz = fabsf(pz - d->pos[2]);
		if (dz >= z_tol)
			continue;
		eff_r = d->radius * (d->aspect > 1.0f ? d->aspect : 1.0f);
		soak_r = eff_r * r_scale + pad_r;
		dx = px - d->pos[0];
		dy = py - d->pos[1];
		d2 = dx * dx + dy * dy;
		if (d2 >= soak_r * soak_r)
			continue;

		dense_r = eff_r * 0.30f;
		if (d2 < dense_r * dense_r)
			dense = 1;
		if (!found || d2 < best_d2)
		{
			float nx = d->normal[0];
			float ny = d->normal[1];
			float nz = d->normal[2];
			if (nz < 0.0f)
			{
				nx = -nx;
				ny = -ny;
				nz = -nz;
			}
			fresh = 1.0f - (d->age_sec / BLOOD_TRACK_SOAK_MAX_AGE_SEC);
			if (fresh < 0.55f)
				fresh = 0.55f;
			else if (fresh > 1.0f)
				fresh = 1.0f;
			found = 1;
			best_d2 = d2;
			best_freshness = fresh;
			best_species = d->species_flags & 255u;
			best_nx = nx;
			best_ny = ny;
			best_nz = nz;
		}
	}

	if (found)
	{
		if (out_species)
			*out_species = best_species;
		if (out_normal)
		{
			out_normal[0] = best_nx;
			out_normal[1] = best_ny;
			out_normal[2] = best_nz;
		}
		if (out_freshness)
			*out_freshness = best_freshness;
	}
	if (out_dense_center)
		*out_dense_center = dense;
	return found;
}

static void blood_track_emit(
	float px, float py, float pz,
	float nx, float ny, float nz,
	float tx, float ty, float tz,
	float radius, float aspect, float slab_depth,
	float intensity, unsigned int species_flags, unsigned int seed)
{
	struct blood_track_slot *slot;
	float nlen, tlen, dot_tn;

	if (intensity <= 0.02f || radius <= 1.0e-4f)
		return;
	if (!isfinite(px + py + pz + nx + ny + nz + tx + ty + tz))
		return;

	nlen = sqrtf(nx * nx + ny * ny + nz * nz);
	if (nlen > 1.0e-5f)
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
	if (nz < 0.0f)
	{
		nx = -nx;
		ny = -ny;
		nz = -nz;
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
	else
	{
		tx = 1.0f;
		ty = 0.0f;
		tz = 0.0f;
	}

	slot = &blood_track_ring[blood_track_head];
	blood_track_head = (blood_track_head + 1u) % BLOOD_TRACK_RING_MAX;

	slot->decal.pos[0] = px;
	slot->decal.pos[1] = py;
	slot->decal.pos[2] = pz;
	slot->decal.radius = radius;
	slot->decal.normal[0] = nx;
	slot->decal.normal[1] = ny;
	slot->decal.normal[2] = nz;
	slot->decal.age_sec = 0.0f;
	slot->decal.tangent[0] = tx;
	slot->decal.tangent[1] = ty;
	slot->decal.tangent[2] = tz;
	slot->decal.aspect = aspect;
	slot->decal.species_flags = species_flags;
	slot->decal.seed = seed;
	slot->decal.intensity = intensity;
	slot->decal.slab_depth = slab_depth;
	slot->base_intensity = intensity;
	slot->active = 1;
}

static unsigned int world_rt_blood_tracks_update(
	struct world_rt_blood_decal *decals,
	unsigned int base_count,
	unsigned int maximum,
	int blood_on)
{
	long now_ticks;
	float dt_sec = 0.0f;
	unsigned int i, out_count;
	int any_wet_actors = 0;

	if (!blood_track_inited)
		world_rt_blood_tracks_reset();

	if (!blood_on || !decals || maximum == 0u)
	{
		world_rt_blood_tracks_reset();
		return 0u;
	}

	if (!global_structure_bsp_get() || !object_header_data || !object_header_data->valid)
	{
		world_rt_blood_tracks_reset();
		return base_count < maximum ? base_count : maximum;
	}

	now_ticks = game_time_get();
	if (blood_track_ticks_valid)
	{
		if (now_ticks < blood_track_last_ticks)
		{
			/* Checkpoint revert or map restart without unload */
			world_rt_blood_tracks_reset();
		}
		else
		{
			dt_sec = (float)(now_ticks - blood_track_last_ticks) * (1.0f / 30.0f);
			if (dt_sec > 2.0f)
				dt_sec = 0.0f;
		}
	}
	blood_track_last_ticks = now_ticks;
	blood_track_ticks_valid = 1;

	/* Age & gently fade persistent track decals */
	if (dt_sec > 0.0f)
	{
		for (i = 0u; i < BLOOD_TRACK_RING_MAX; i++)
		{
			struct blood_track_slot *s = &blood_track_ring[i];

			if (!s->active)
				continue;
			s->decal.age_sec += dt_sec;
			if (s->decal.age_sec >= BLOOD_TRACK_LIFETIME_SEC)
			{
				s->active = 0;
				continue;
			}
			if (s->decal.age_sec > BLOOD_TRACK_FADE_START_SEC)
			{
				float fade = 1.0f - (s->decal.age_sec - BLOOD_TRACK_FADE_START_SEC) *
					(1.0f / (BLOOD_TRACK_LIFETIME_SEC - BLOOD_TRACK_FADE_START_SEC));
				if (fade < 0.0f)
					fade = 0.0f;
				s->decal.intensity = s->base_intensity * fade;
			}
			else
			{
				s->decal.intensity = s->base_intensity;
			}
		}
	}

	for (i = 0u; i < BLOOD_TRACK_ACTORS_MAX; i++)
	{
		if (blood_track_actor_is_wet(&blood_track_actors[i]))
		{
			any_wet_actors = 1;
			break;
		}
	}

	/* Run physics wetness & track emitter once per 30 Hz game tick */
	if (dt_sec > 0.0f && (base_count > 0u || any_wet_actors))
	{
		float eye[3];
		long local_unit = NONE;
		long local_vehicle = NONE;
		struct object_iterator iterator;
		struct object_datum *obj;

		blood_track_frame++;
		eye[0] = render.camera.position.x;
		eye[1] = render.camera.position.y;
		eye[2] = render.camera.position.z;

		if (isfinite(eye[0] + eye[1] + eye[2]))
		{
			/* Identify local player biped and seated vehicle */
			{
				short lp = render.local_player_index;
				long player_idx;

				if (lp < 0 || lp >= MAXIMUM_LOCAL_PLAYERS)
					lp = 0;
				player_idx = local_player_get_player_index(lp);
				if (player_idx != NONE)
				{
					struct player_datum const *player = player_try_and_get(player_idx);
					if (player && player->unit_index != NONE)
					{
						struct object_datum const *uobj = object_try_and_get(player->unit_index);
						local_unit = player->unit_index;
						if (uobj && uobj->object.parent_object_index != NONE)
							local_vehicle = object_get_ultimate_parent(local_unit);
					}
				}
			}

			object_iterator_new(&iterator, _object_mask_biped | _object_mask_vehicle, 0);
			while ((obj = (struct object_datum *)object_iterator_next(&iterator)) != NULL)
			{
				real_point3d pos;
				float dx_e, dy_e, dz_e, dist_sq;
				short type;

				if (obj->object.parent_object_index != NONE || obj->object.location.cluster_index == NONE)
					continue;
				if (TEST_FLAG(obj->object.flags, _object_outside_of_map_bit))
					continue;

				pos = obj->object.position;
				if (!isfinite(pos.x + pos.y + pos.z))
					continue;
				dx_e = pos.x - eye[0];
				dy_e = pos.y - eye[1];
				dz_e = pos.z - eye[2];
				dist_sq = dx_e * dx_e + dy_e * dy_e + dz_e * dz_e;

				type = obj->object.type;
				if (type == _object_type_biped)
				{
					struct biped_datum const *biped = (struct biped_datum const *)obj;
					struct biped_definition const *bdef = NULL;
					struct blood_track_actor *actor;
					int is_local = (local_unit != NONE && iterator.index == local_unit);
					int flying = 0;
					int grounded;
					int in_puddle = 0;
					int in_dense_center = 0;
					unsigned int p_species = 0u;
					float p_norm[3];
					float p_freshness = 1.0f;
					float boot_r = 0.062f;

					if (TEST_FLAG(obj->object.damage_flags, _object_dead_bit))
						continue;
					if (!is_local)
					{
						if (dist_sq > BLOOD_TRACK_RANGE_SQ)
							continue;
						if (TEST_FLAG(obj->object.flags, _object_invisible_bit))
							continue;
						if (!blood_track_biped_has_boots_def(obj->definition_index))
							continue;
					}

					if (obj->definition_index != NONE &&
						tag_index_is_group(obj->definition_index, BIPED_DEFINITION_TAG))
					{
						bdef = biped_definition_get(obj->definition_index);
					}
					if (bdef)
					{
						if (bdef->biped.collision_radius > 0.0f)
						{
							boot_r = 0.062f * (bdef->biped.collision_radius * 4.0f);
							if (boot_r < 0.050f)
								boot_r = 0.050f;
							else if (boot_r > 0.078f)
								boot_r = 0.078f;
						}
						if (TEST_FLAG(bdef->biped.flags, _biped_pill_centered_at_origin_bit))
							pos.z -= bdef->biped.collision_radius;
						if (TEST_FLAG(bdef->biped.flags, _biped_flying_bit))
							flying = 1;
					}

					grounded = flying
						? (TEST_FLAG(obj->object.flags, _object_on_ground_bit) ? 1 : 0)
						: (!TEST_FLAG(biped->biped.flags, _biped_airborne_bit) ? 1 : 0);

					actor = blood_track_actor_find(iterator.index, 0);
					if (grounded && base_count > 0u)
					{
						in_puddle = blood_track_find_puddle(
							decals, base_count,
							pos.x, pos.y, pos.z,
							0.62f, 0.04f, 0.35f,
							&p_species, p_norm, &in_dense_center, &p_freshness);
						if (in_puddle)
						{
							actor = blood_track_actor_find(iterator.index, 1);
							if (actor)
							{
								float target_wet = 1.0f * p_freshness;
								actor->is_vehicle = 0;
								if (target_wet > actor->wetness)
									actor->wetness = target_wet;
								actor->species = p_species;
								actor->puddle_normal[0] = p_norm[0];
								actor->puddle_normal[1] = p_norm[1];
								actor->puddle_normal[2] = p_norm[2];
								if (in_dense_center)
									actor->dist_accum = 0.24f;
							}
						}
					}

					if (!actor)
						continue;
					actor->last_frame = blood_track_frame;

					if (!grounded)
					{
						actor->prev_valid = 0;
						continue;
					}
					if (!actor->prev_valid)
					{
						actor->prev_pos[0] = pos.x;
						actor->prev_pos[1] = pos.y;
						actor->prev_pos[2] = pos.z;
						actor->prev_valid = 1;
						actor->dist_accum = 0.24f;
						actor->step_parity = (unsigned int)(iterator.index & 1l);
						continue;
					}

					{
						float dx = pos.x - actor->prev_pos[0];
						float dy = pos.y - actor->prev_pos[1];
						float dz = pos.z - actor->prev_pos[2];
						float hdist = sqrtf(dx * dx + dy * dy);

						actor->prev_pos[0] = pos.x;
						actor->prev_pos[1] = pos.y;
						actor->prev_pos[2] = pos.z;

						if (hdist > 1.5f || fabsf(dz) > 0.45f)
						{
							actor->dist_accum = 0.0f;
							continue;
						}
						if (actor->wetness > 0.08f && hdist > 0.004f)
						{
							float stride = (biped->biped.crouch > 0.5f) ? 0.34f : 0.42f;

							actor->dist_accum += hdist;
							if (actor->dist_accum >= stride && !in_dense_center)
							{
								float tx = dx / hdist;
								float ty = dy / hdist;
								float lx = -ty;
								float ly = tx;
								float side = (actor->step_parity & 1u) ? -1.0f : 1.0f;
								float nx = actor->puddle_normal[0];
								float ny = actor->puddle_normal[1];
								float nz = actor->puddle_normal[2];
								unsigned int flags;
								unsigned int seed;

								/* Adapt footprint normal to terrain slope from step delta */
								if (fabsf(dz) < 0.45f * hdist)
								{
									float slope = -dz / hdist;
									nx = tx * slope;
									ny = ty * slope;
									nz = 1.0f;
								}
								flags = (actor->species & 255u) | WORLD_RT_BLOOD_FLAG_BOOTPRINT;
								if (actor->step_parity & 1u)
									flags |= WORLD_RT_BLOOD_FLAG_BOOT_RIGHT;
								seed = ((unsigned int)iterator.index * 2654435761u) ^
									((++blood_track_seq) * 2246822519u);

								blood_track_emit(
									pos.x + lx * (0.055f * side),
									pos.y + ly * (0.055f * side),
									pos.z,
									nx, ny, nz,
									tx, ty, 0.0f,
									boot_r, 1.0f, 0.22f,
									actor->wetness * 0.92f,
									flags, seed);

								actor->step_parity ^= 1u;
								actor->dist_accum -= stride;
								if (actor->dist_accum > stride)
									actor->dist_accum = 0.0f;
								/* Gradual exponential fade: 5-6 crisp steps out of a combat blood puddle */
								actor->wetness *= 0.74f;
								if (actor->wetness <= 0.08f)
									actor->wetness = 0.0f;
							}
						}
					}
				}
				else if (type == _object_type_vehicle)
				{
					/* Exact Halo CE physics_definition tire/tread ground contact offsets (bloodgulch.map):
					 * Warthog tires: front (+0.67, +/-0.38, z=0), rear (-0.63, +/-0.38, z=0)
					 * Scorpion treads: front (+0.76, +/-0.78, z=0), rear (-0.84, +/-0.87, z=0) */
					static const float hog_wf[4] = { 0.67f, 0.67f, -0.63f, -0.63f };
					static const float hog_wl[4] = { 0.38f, -0.38f, 0.38f, -0.38f };
					static const float tank_wf[4] = { 0.76f, 0.76f, -0.84f, -0.84f };
					static const float tank_wl[4] = { 0.78f, -0.78f, 0.87f, -0.87f };
					float const *wf;
					float const *wl;
					float up_off, tire_r, tire_aspect, step_len, slab, decay;
					int is_local_veh = (local_vehicle != NONE && iterator.index == local_vehicle);
					int vclass;
					real_vector3d fwd = obj->object.forward;
					real_vector3d up_in = obj->object.up;
					real_vector3d left, up;
					float flen, llen, ulen;
					int wheels_down;
					struct blood_track_actor *actor;
					int w;

					if (!is_local_veh)
					{
						if (dist_sq > BLOOD_TRACK_RANGE_SQ)
							continue;
						if (TEST_FLAG(obj->object.flags, _object_invisible_bit))
							continue;
					}

					vclass = blood_track_classify_vehicle_def(obj->definition_index);
					if (vclass == 0)
						continue;

					/* Orthonormal chassis basis (forward, left, up) */
					flen = sqrtf(fwd.i * fwd.i + fwd.j * fwd.j + fwd.k * fwd.k);
					if (flen > 1.0e-4f)
					{
						fwd.i /= flen;
						fwd.j /= flen;
						fwd.k /= flen;
					}
					else
					{
						fwd.i = 1.0f;
						fwd.j = 0.0f;
						fwd.k = 0.0f;
					}
					left.i = up_in.j * fwd.k - up_in.k * fwd.j;
					left.j = up_in.k * fwd.i - up_in.i * fwd.k;
					left.k = up_in.i * fwd.j - up_in.j * fwd.i;
					llen = sqrtf(left.i * left.i + left.j * left.j + left.k * left.k);
					if (llen > 1.0e-4f)
					{
						left.i /= llen;
						left.j /= llen;
						left.k /= llen;
					}
					else
					{
						float hlen = sqrtf(fwd.i * fwd.i + fwd.j * fwd.j);
						if (hlen > 1.0e-4f)
						{
							left.i = -fwd.j / hlen;
							left.j = fwd.i / hlen;
							left.k = 0.0f;
						}
						else
						{
							left.i = 0.0f;
							left.j = 1.0f;
							left.k = 0.0f;
						}
					}
					up.i = fwd.j * left.k - fwd.k * left.j;
					up.j = fwd.k * left.i - fwd.i * left.k;
					up.k = fwd.i * left.j - fwd.j * left.i;
					ulen = sqrtf(up.i * up.i + up.j * up.j + up.k * up.k);
					if (ulen > 1.0e-4f)
					{
						up.i /= ulen;
						up.j /= ulen;
						up.k /= ulen;
					}
					else
					{
						up.i = 0.0f;
						up.j = 0.0f;
						up.k = 1.0f;
					}

					wheels_down = (TEST_FLAG(obj->object.flags, _object_on_ground_bit) && up.k > 0.25f) ? 1 : 0;
					if (vclass == 1)
					{
						wf = hog_wf;
						wl = hog_wl;
						up_off = 0.0f;
						tire_r = 0.064f;
						tire_aspect = 1.95f;
						step_len = 0.16f;
						slab = 0.22f;
						decay = 0.91f;
					}
					else
					{
						wf = tank_wf;
						wl = tank_wl;
						up_off = 0.0f;
						tire_r = 0.110f;
						tire_aspect = 1.65f;
						step_len = 0.22f;
						slab = 0.24f;
						decay = 0.92f;
					}

					actor = blood_track_actor_find(iterator.index, 0);
					for (w = 0; w < 4; w++)
					{
						float wx = pos.x + wf[w] * fwd.i + wl[w] * left.i + up_off * up.i;
						float wy = pos.y + wf[w] * fwd.j + wl[w] * left.j + up_off * up.j;
						float wz = pos.z + wf[w] * fwd.k + wl[w] * left.k + up_off * up.k;
						unsigned int p_species = 0u;
						int hit_puddle = 0;

						if (wheels_down && base_count > 0u)
						{
							/* Match lt2_pbr_blood.comp's true visible puddle radius (~0.54 * eff_r) */
							hit_puddle = blood_track_find_puddle(
								decals, base_count,
								wx, wy, wz,
								0.54f, 0.03f, 0.34f,
								&p_species, NULL, NULL, NULL);
							/* Anti-tunneling midpoint soak check for fast vehicles */
							if (!hit_puddle && actor && actor->wheel_prev_valid[w])
							{
								float mx = 0.5f * (wx + actor->wheel_prev[w][0]);
								float my = 0.5f * (wy + actor->wheel_prev[w][1]);
								float mz = 0.5f * (wz + actor->wheel_prev[w][2]);
								hit_puddle = blood_track_find_puddle(
									decals, base_count,
									mx, my, mz,
									0.54f, 0.03f, 0.34f,
									&p_species, NULL, NULL, NULL);
							}
							if (hit_puddle)
							{
								actor = blood_track_actor_find(iterator.index, 1);
								if (actor)
								{
									actor->is_vehicle = vclass;
									actor->wheel_wet[w] = 1.0f;
									actor->wheel_species[w] = p_species;
								}
							}
						}

						if (!actor)
							continue;
						actor->last_frame = blood_track_frame;

						if (!wheels_down)
						{
							actor->wheel_prev_valid[w] = 0;
							actor->wheel_anchor_valid[w] = 0;
							continue;
						}
						if (!actor->wheel_prev_valid[w])
						{
							actor->wheel_prev[w][0] = wx;
							actor->wheel_prev[w][1] = wy;
							actor->wheel_prev[w][2] = wz;
							actor->wheel_prev_valid[w] = 1;
							actor->wheel_anchor[w][0] = wx;
							actor->wheel_anchor[w][1] = wy;
							actor->wheel_anchor[w][2] = wz;
							actor->wheel_anchor_valid[w] = 1;
							actor->wheel_phase[w] = (float)w * 0.37f * tire_r;
							/* Emit immediate puddle-exit anchor tread so track emerges right from puddle */
							if (hit_puddle && actor->wheel_wet[w] > 0.08f)
							{
								float nx = up.k > 0.55f ? up.i : 0.0f;
								float ny = up.k > 0.55f ? up.j : 0.0f;
								float nz = up.k > 0.55f ? up.k : 1.0f;
								unsigned int wheel_id = (((unsigned int)iterator.index * 5u + (unsigned int)w) & 255u) << 16u;
								unsigned int phase_u = (unsigned int)((actor->wheel_phase[w] / tire_r) * 1024.0f) & 65535u;
								blood_track_emit(
									wx, wy, wz,
									nx, ny, nz,
									fwd.i, fwd.j, fwd.k,
									tire_r, tire_aspect, slab,
									actor->wheel_wet[w] * 0.78f,
									(actor->wheel_species[w] & 255u) | WORLD_RT_BLOOD_FLAG_TIRE,
									wheel_id | phase_u);
							}
							continue;
						}

						{
							float fdx = wx - actor->wheel_prev[w][0];
							float fdy = wy - actor->wheel_prev[w][1];
							float fdz = wz - actor->wheel_prev[w][2];
							float fhdist = sqrtf(fdx * fdx + fdy * fdy);

							actor->wheel_prev[w][0] = wx;
							actor->wheel_prev[w][1] = wy;
							actor->wheel_prev[w][2] = wz;

							if (fhdist > 2.5f || fabsf(fdz) > 0.55f)
							{
								actor->wheel_anchor[w][0] = wx;
								actor->wheel_anchor[w][1] = wy;
								actor->wheel_anchor[w][2] = wz;
								actor->wheel_anchor_valid[w] = 1;
								continue;
							}

							if (!actor->wheel_anchor_valid[w])
							{
								actor->wheel_anchor[w][0] = wx;
								actor->wheel_anchor[w][1] = wy;
								actor->wheel_anchor[w][2] = wz;
								actor->wheel_anchor_valid[w] = 1;
								continue;
							}

							if (actor->wheel_wet[w] > 0.08f)
							{
								float adx = wx - actor->wheel_anchor[w][0];
								float ady = wy - actor->wheel_anchor[w][1];
								float adz = wz - actor->wheel_anchor[w][2];
								float seg_dist = sqrtf(adx * adx + ady * ady + adz * adz);

								if (seg_dist >= step_len)
								{
									int n_steps = (int)(seg_dist / step_len);
									int s;
									float sub_len;
									float tx = adx / seg_dist;
									float ty = ady / seg_dist;
									float tz = adz / seg_dist;
									float nx = up.k > 0.55f ? up.i : 0.0f;
									float ny = up.k > 0.55f ? up.j : 0.0f;
									float nz = up.k > 0.55f ? up.k : 1.0f;
									unsigned int wheel_id = (((unsigned int)iterator.index * 5u + (unsigned int)w) & 255u) << 16u;

									if (n_steps < 1)
										n_steps = 1;
									if (n_steps > 4)
										n_steps = 4;
									sub_len = seg_dist / (float)n_steps;

									for (s = 0; s < n_steps && actor->wheel_wet[w] > 0.08f; s++)
									{
										float frac = ((float)s + 0.5f) / (float)n_steps;
										float cx = actor->wheel_anchor[w][0] + adx * frac;
										float cy = actor->wheel_anchor[w][1] + ady * frac;
										float cz = actor->wheel_anchor[w][2] + adz * frac;
										float mid_phase_r = (actor->wheel_phase[w] + 0.5f * sub_len) / tire_r;
										unsigned int phase_u;
										unsigned int seed;

										mid_phase_r -= 64.0f * floorf(mid_phase_r * (1.0f / 64.0f));
										if (mid_phase_r < 0.0f)
											mid_phase_r += 64.0f;
										phase_u = (unsigned int)(mid_phase_r * 1024.0f) & 65535u;
										seed = wheel_id | phase_u;

										blood_track_emit(
											cx, cy, cz,
											nx, ny, nz,
											tx, ty, tz,
											tire_r, tire_aspect, slab,
											actor->wheel_wet[w] * 0.78f,
											(actor->wheel_species[w] & 255u) | WORLD_RT_BLOOD_FLAG_TIRE,
											seed);

										actor->wheel_phase[w] += sub_len;
										if (actor->wheel_phase[w] >= 64.0f * tire_r)
											actor->wheel_phase[w] -= 64.0f * tire_r * floorf(actor->wheel_phase[w] / (64.0f * tire_r));
										actor->wheel_wet[w] *= decay;
									}
									if (actor->wheel_wet[w] <= 0.08f)
										actor->wheel_wet[w] = 0.0f;
									actor->wheel_anchor[w][0] = wx;
									actor->wheel_anchor[w][1] = wy;
									actor->wheel_anchor[w][2] = wz;
								}
							}
							else
							{
								actor->wheel_anchor[w][0] = wx;
								actor->wheel_anchor[w][1] = wy;
								actor->wheel_anchor[w][2] = wz;
							}
						}
					}
				}
			}

			/* Release stale or long-dry actor slots */
			for (i = 0u; i < BLOOD_TRACK_ACTORS_MAX; i++)
			{
				if (blood_track_actors[i].object_index == NONE)
					continue;
				if ((blood_track_frame - blood_track_actors[i].last_frame) > 180ul ||
					(!blood_track_actor_is_wet(&blood_track_actors[i]) &&
					 (blood_track_frame - blood_track_actors[i].last_frame) > 30ul))
				{
					blood_track_actors[i].object_index = NONE;
				}
			}
		}
	}

	/* Append active persistent tracks after combat blood puddles */
	out_count = base_count < maximum ? base_count : maximum;
	for (i = 0u; i < BLOOD_TRACK_RING_MAX && out_count < maximum; i++)
	{
		unsigned int idx = (blood_track_head + i) % BLOOD_TRACK_RING_MAX;
		struct blood_track_slot const *s = &blood_track_ring[idx];

		if (!s->active || s->decal.intensity <= 0.015f)
			continue;
		decals[out_count++] = s->decal;
	}
	return out_count;
}
#endif
