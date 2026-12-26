/*
XGPU_VULKAN_TERRAIN.H

Host-side crack-free BSP terrain subdivision & world-space biome displacement
(Layer 1) plus deterministic chunked 3D opaque micro-clutter: pebbles, shells,
scree, and tapered grass tufts (Layer 3).
*/

#ifndef __HALO_LINUX_XGPU_VULKAN_TERRAIN_H
#define __HALO_LINUX_XGPU_VULKAN_TERRAIN_H

#include <stddef.h>
#include <stdint.h>

#include "xgpu_vulkan_scenery.h"

/* Forward contract shared with xgpu_vulkan_scenery.h (guarded so updating
 * xgpu_vulkan_scenery.h never causes a duplicate declaration). */
#ifndef XGPU_SCENERY_FAMILY_TERRAIN
#define XGPU_SCENERY_FAMILY_TERRAIN 5u

struct xgpu_scenery_rock_footprint
{
	float cx, cy, cz;
	float radius;
	float plane[4];
};

uint32_t xgpu_vulkan_scenery_get_rocks(struct xgpu_scenery_rock_footprint *out, uint32_t max_out);
#endif

/* Reserved RT mesh and material slots for TLAS-instanced 3D micro-clutter prototypes */
#define XGPU_TERRAIN_CLUTTER_MESH_BASE     4080u
#define XGPU_TERRAIN_CLUTTER_PROTO_COUNT   12u
#define XGPU_TERRAIN_CLUTTER_MAX_INSTANCES 65536u
#define XGPU_TERRAIN_CLUTTER_INST_WORDS    16u
#define XGPU_TERRAIN_CLUTTER_MAX_CHUNKS    16u
#define XGPU_TERRAIN_CLUTTER_MAT_BASE      4080u
#define XGPU_TERRAIN_CLUTTER_MAT_COUNT     4u
#define XGPU_TERRAIN_CLUTTER_MAT_PEBBLE    4080u
#define XGPU_TERRAIN_CLUTTER_MAT_SHELL     4081u
#define XGPU_TERRAIN_CLUTTER_MAT_GRASS     4082u
#define XGPU_TERRAIN_CLUTTER_MAT_SCREE     4083u

/* Spatial ground grid cell size (world units) for O(1) instance placement */
#define XGPU_TERRAIN_CLUTTER_GRID_CELL     1.10f
/* Tight anchor hysteresis (1.60 wu ~ 4.88m XY, 5.00 wu Z): guarantees R_SCATTER - HYST > R_ZERO
 * for every hierarchical tier so no instance ever enters/exits inside its visible grow > 0 disk. */
#define XGPU_TERRAIN_CLUTTER_ANCHOR_HYST_CWU         160
#define XGPU_TERRAIN_CLUTTER_ANCHOR_HYST             (XGPU_TERRAIN_CLUTTER_ANCHOR_HYST_CWU / 100.0f)
#define XGPU_TERRAIN_CLUTTER_ANCHOR_HYST_Z           5.00f

/* Unified world-locked hierarchical foliage/stone tiers (stored in proto_flags bits 8..9):
 *   Grass (proto_id < 6):  0 = coarse LOD0/LOD1/LOD2, 1 = fine LOD0, 2 = ultra-near 0.06 wu micro-ring
 *   Stones (proto_id >= 6): 1 = hero coarse, 2 = fine near, 3 = medium coarse scree */
#define XGPU_TERRAIN_CLUTTER_TIER_COARSE_GRASS     0u
#define XGPU_TERRAIN_CLUTTER_TIER_FINE_GRASS       1u
#define XGPU_TERRAIN_CLUTTER_TIER_ULTRA_NEAR_GRASS 2u
#define XGPU_TERRAIN_CLUTTER_TIER_FINE_STONE       2u
#define XGPU_TERRAIN_CLUTTER_TIER_COARSE_SCREE     3u

/* Mathematically pop-free radial distances (world units; 1 wu = 3.048m):
 *   R_SCATTER > R_ZERO + ANCHOR_HYST (1.60) (and GPU_HYST 0.85 + VEL_LEAD 1.20 < SCATTER_MARGIN 2.40)
 *   for every tier -> 0% pop-free guaranteed!
 *   Wave 57A View-Weighted 64K 4-Tier Grass Blade Carpet (raster-only VisBuf, zero RT TLAS bloat):
 *     - Ultra-Near Micro-Ring (protos 0, 1, tier 2): MICRO_STEP = 0.06 wu (18.3 cm), 0..3.0 wu (0..9.1 m)
 *       with 360-deg safety inner halo (0..2.2 wu) + 203-deg forward cone (funded by trimming behind-camera)
 *     - LOD0 Fine Near Carpet (protos 0, 1): STEP = 0.10 wu (30.5 cm), 0..9.2 wu (0..28 m)
 *     - LOD1 Mid Seamless Carpet (proto 2): 2x2 checkerboard (0.283 wu = 86 cm), 5.6..22.5 wu (17..68.6 m)
 *     - LOD2 Far Macro Meadow Mats (proto 3): 4x4 checkerboard (0.566 wu = 1.72 m), 16.0..48.0 wu (49..146 m)
 *     - Protos 4..5 retired (CLUTTER_ARCH_NONE; Bungie's authored bush/pine scenery provides larger flora)
 *     - Stones/Cobbles/Wrack/Talus (protos 6..11): 0..15.2 wu. */
#define XGPU_TERRAIN_CLUTTER_MICRO_STEP               0.06f
#define XGPU_TERRAIN_CLUTTER_R_MICRO_SCATTER          4.25f
#define XGPU_TERRAIN_CLUTTER_GRASS_STEP               0.10f
#define XGPU_TERRAIN_CLUTTER_R_NEAR_HERO             11.60f
#define XGPU_TERRAIN_CLUTTER_R_LOD1_IN_SCATTER_CWU    320
#define XGPU_TERRAIN_CLUTTER_R_LOD1_IN_ZERO_CWU       560
#define XGPU_TERRAIN_CLUTTER_R_MACRO_IN_SCATTER_CWU  1300
#define XGPU_TERRAIN_CLUTTER_R_MACRO_IN_ZERO_CWU     1600
#define XGPU_TERRAIN_CLUTTER_R_OUTER_SCATTER_CWU     2700
#define XGPU_TERRAIN_CLUTTER_R_OUTER_ZERO_CWU        2460
#define XGPU_TERRAIN_CLUTTER_R_INNER_SCATTER_CWU     2490
#define XGPU_TERRAIN_CLUTTER_R_INNER_ZERO_CWU        2250
#define XGPU_TERRAIN_CLUTTER_R_STONE_SCATTER_CWU      950
#define XGPU_TERRAIN_CLUTTER_R_STONE_ZERO_CWU         760
#define XGPU_TERRAIN_CLUTTER_R_SCREE_SCATTER_CWU     1350
#define XGPU_TERRAIN_CLUTTER_R_SCREE_ZERO_CWU        1150
#define XGPU_TERRAIN_CLUTTER_R_HERO_STONE_SCATTER_CWU 1750
#define XGPU_TERRAIN_CLUTTER_R_LOD1_IN_SCATTER       (XGPU_TERRAIN_CLUTTER_R_LOD1_IN_SCATTER_CWU / 100.0f)
#define XGPU_TERRAIN_CLUTTER_R_LOD1_IN_ZERO          (XGPU_TERRAIN_CLUTTER_R_LOD1_IN_ZERO_CWU / 100.0f)
#define XGPU_TERRAIN_CLUTTER_R_LOD1_IN_FULL           8.40f
#define XGPU_TERRAIN_CLUTTER_R_MACRO_IN_SCATTER      (XGPU_TERRAIN_CLUTTER_R_MACRO_IN_SCATTER_CWU / 100.0f)
#define XGPU_TERRAIN_CLUTTER_R_MACRO_IN_ZERO         (XGPU_TERRAIN_CLUTTER_R_MACRO_IN_ZERO_CWU / 100.0f)
#define XGPU_TERRAIN_CLUTTER_R_MACRO_IN_FULL         21.50f
#define XGPU_TERRAIN_CLUTTER_R_OUTER_SCATTER         (XGPU_TERRAIN_CLUTTER_R_OUTER_SCATTER_CWU / 100.0f)
#define XGPU_TERRAIN_CLUTTER_R_OUTER_ZERO            (XGPU_TERRAIN_CLUTTER_R_OUTER_ZERO_CWU / 100.0f)
#define XGPU_TERRAIN_CLUTTER_R_OUTER_FULL            18.00f
#define XGPU_TERRAIN_CLUTTER_R_INNER_SCATTER         (XGPU_TERRAIN_CLUTTER_R_INNER_SCATTER_CWU / 100.0f)
#define XGPU_TERRAIN_CLUTTER_R_INNER_ZERO            (XGPU_TERRAIN_CLUTTER_R_INNER_ZERO_CWU / 100.0f)
#define XGPU_TERRAIN_CLUTTER_R_INNER_FULL            15.00f
#define XGPU_TERRAIN_CLUTTER_R_STONE_SCATTER         (XGPU_TERRAIN_CLUTTER_R_STONE_SCATTER_CWU / 100.0f)
#define XGPU_TERRAIN_CLUTTER_R_STONE_ZERO            (XGPU_TERRAIN_CLUTTER_R_STONE_ZERO_CWU / 100.0f)
#define XGPU_TERRAIN_CLUTTER_R_STONE_FULL             5.00f
#define XGPU_TERRAIN_CLUTTER_R_SCREE_SCATTER         (XGPU_TERRAIN_CLUTTER_R_SCREE_SCATTER_CWU / 100.0f)
#define XGPU_TERRAIN_CLUTTER_R_SCREE_ZERO            (XGPU_TERRAIN_CLUTTER_R_SCREE_ZERO_CWU / 100.0f)
#define XGPU_TERRAIN_CLUTTER_R_SCREE_FULL             7.80f
#define XGPU_TERRAIN_CLUTTER_R_HERO_STONE_SCATTER    (XGPU_TERRAIN_CLUTTER_R_HERO_STONE_SCATTER_CWU / 100.0f)

#define XGPU_TERRAIN_MAX_GROUPS          64u
#define XGPU_TERRAIN_MAX_ROCKS           512u

/* Matches xgpu_stream.h's struct xgpu_world_rt_vertex (24 bytes, 6 words) */
struct xgpu_terrain_rt_vertex
{
	float uv[2];
	uint32_t normal;
	uint32_t tangent;
	uint32_t lightmap_uv;
	uint32_t flags;
};

/* Standalone-safe input/output structures for crack-free red-green subdivision
 * and world-space biome displacement (tested directly by test_terrain_subdiv.c). */
struct xgpu_terrain_mesh_input
{
	const float *positions;                      /* vertex_count * 3 floats */
	const struct xgpu_terrain_rt_vertex *attrs;  /* vertex_count entries */
	uint32_t vertex_count;
	const uint32_t *indices;                     /* tri_count * 3 uint32s */
	const uint16_t *tri_materials;               /* tri_count uint16s */
	const uint16_t *tri_clusters;                /* optional tri_count uint16s (NULL if none) */
	uint32_t tri_count;
	uint32_t opaque_count;
	const uint8_t *mat_is_ground;                /* [4096] 1 if walkable ground shader */
	uint32_t biome;                              /* XGPU_SCENERY_ROCK_* (0..4) */
	const struct xgpu_scenery_rock_footprint *rocks;
	uint32_t rock_count;
	float target_edge;                           /* <= 0 uses default (0.48 wu beach / 0.75 wu other) */
	uint32_t max_ground_tris;                    /* 0 uses default 140000 */
	int has_water_z;                             /* non-zero if water_z is valid for shoreline pinning */
	float water_z;                               /* waterline elevation in world units */
};

struct xgpu_terrain_mesh_output
{
	float *positions;
	struct xgpu_terrain_rt_vertex *attrs;
	uint8_t *vert_pinned;                        /* 1 if vertex was pinned (disp == 0) */
	uint32_t vertex_count;
	uint32_t *indices;
	uint16_t *tri_materials;
	uint16_t *tri_clusters;                      /* non-NULL iff input->tri_clusters != NULL */
	uint32_t *face_normals;                      /* tri_count oct16 face normals */
	uint8_t *tri_is_ground;                      /* tri_count: 1 if subdivided walkable ground */
	uint32_t tri_count;
	uint32_t opaque_count;
	uint32_t ground_tri_count;
	float used_target_edge;
};

struct xgpu_terrain_clutter_chunk_mesh
{
	float *positions;
	struct xgpu_terrain_rt_vertex *attrs;
	uint32_t *indices;
	uint16_t *tri_materials;
	uint32_t *face_normals;
	uint32_t vertex_count;
	uint32_t tri_count;
	float centre[3];
	float radius;
};

struct xgpu_terrain_clutter_output
{
	struct xgpu_terrain_clutter_chunk_mesh chunks[XGPU_TERRAIN_CLUTTER_MAX_CHUNKS];
	uint32_t chunk_count;
	uint32_t total_tris;
};

/* Compact 64-byte (16-word) GPU/CPU instanced clutter placement record:
 *   words 0..11: rigid uniform-scale rotation matrix (s * R) row-major 3x4
 *   word  12:    packed_tint RGBA8 unorm (rgb * 2.0 = linear tint multiplier, a = straw/dust weight)
 *   word  13:    proto_flags (bits 0..7 = proto_id 0..11, bits 8..9 = tier 0..3, bits 10..15 = lod_q)
 *   word  14:    optional 1-based BSP cluster ID (0 = unset / GPU-scattered; > 0 = cluster_id + 1)
 *   word  15:    packed underlying terrain soil_lin (sqrt RGB8) + context weight A8 (wetness/frost/moss) */
struct xgpu_terrain_clutter_instance
{
	float xform[3][4];
	uint32_t packed_tint;
	uint32_t proto_flags;
	uint32_t pad[2];
};

/* Pure C core algorithms (available in standalone tests and host builds) */
float xgpu_terrain_eval_displacement(float x, float y, float z, uint32_t biome,
	const struct xgpu_scenery_rock_footprint *rocks, uint32_t rock_count);

/* Per-surface adaptive prototype budget allocator (strictly sums to XGPU_TERRAIN_CLUTTER_MAX_INSTANCES).
 * grass_ratio in [0..1] is the measured walkable ground grass fraction (or < 0 for biome default). */
void xgpu_terrain_compute_proto_budgets(uint32_t biome, float grass_ratio,
	uint32_t out_first[XGPU_TERRAIN_CLUTTER_PROTO_COUNT],
	uint32_t out_cap[XGPU_TERRAIN_CLUTTER_PROTO_COUNT]);

int xgpu_terrain_subdivide_and_displace(const struct xgpu_terrain_mesh_input *in,
	struct xgpu_terrain_mesh_output *out);
void xgpu_terrain_mesh_output_free(struct xgpu_terrain_mesh_output *out);

/* Build all 12 data-driven local-space BLAS prototypes for the active outdoor biome:
 *   BEACH:    0..1 fine coastal dune grass, 2 mid carpet, 3 far macro-tuft, 4..5 empty, 6..7 cobbles, 10..11 wrack
 *   DESERT:   0..1 fine meadow grass, 2 mid carpet, 3 far macro-tuft, 4..11 empty
 *   FOREST:   0..1 fine highland grass, 2 mid carpet, 3 far macro-tuft, 4..5 empty, 6..11 mossy stones
 *   SNOW:     0..9 empty (0 grass), 10..11 frost slate
 *   VOLCANIC: 0..5 empty (0 grass), 6..11 fractured basalt/obsidian shards */
int xgpu_terrain_build_prototypes(uint32_t biome,
	struct xgpu_terrain_clutter_chunk_mesh out_protos[XGPU_TERRAIN_CLUTTER_PROTO_COUNT]);
void xgpu_terrain_prototypes_free(
	struct xgpu_terrain_clutter_chunk_mesh protos[XGPU_TERRAIN_CLUTTER_PROTO_COUNT]);

int xgpu_terrain_generate_clutter(const struct xgpu_terrain_mesh_output *bsp,
	const char *const *material_names, uint32_t biome,
	const struct xgpu_scenery_rock_footprint *rocks, uint32_t rock_count,
	uint32_t max_total_tris, struct xgpu_terrain_clutter_output *out);
void xgpu_terrain_clutter_output_free(struct xgpu_terrain_clutter_output *out);

#ifdef XGPU_TERRAIN_STANDALONE
/* Standalone verification helpers: evaluate exact grass_mask on a single stage0 RGBA8 texel and
 * run the exact production scatterer around (eye, cam_fwd) with optional stage0 base texture. */
float xgpu_terrain_standalone_sample_grass_mask(uint32_t biome, int is_grass_name, int has_blend_a,
	uint8_t r, uint8_t g, uint8_t b, uint8_t a);

uint32_t xgpu_terrain_standalone_scatter_with_tex(const struct xgpu_terrain_mesh_output *bsp,
	const char *const *material_names, uint32_t biome,
	const struct xgpu_scenery_rock_footprint *rocks, uint32_t rock_count,
	uint16_t tex_mat, const uint8_t *tex_rgba, uint32_t tex_w, uint32_t tex_h, int tex_has_blend_a,
	const float eye[3], const float cam_fwd[3],
	struct xgpu_terrain_clutter_instance *out_insts, uint32_t max_insts,
	uint32_t out_proto_first[XGPU_TERRAIN_CLUTTER_PROTO_COUNT],
	uint32_t out_proto_count[XGPU_TERRAIN_CLUTTER_PROTO_COUNT]);

uint32_t xgpu_terrain_standalone_scatter(const struct xgpu_terrain_mesh_output *bsp,
	const char *const *material_names, uint32_t biome,
	const struct xgpu_scenery_rock_footprint *rocks, uint32_t rock_count,
	const float eye[3], const float cam_fwd[3],
	struct xgpu_terrain_clutter_instance *out_insts, uint32_t max_insts,
	uint32_t out_proto_first[XGPU_TERRAIN_CLUTTER_PROTO_COUNT],
	uint32_t out_proto_count[XGPU_TERRAIN_CLUTTER_PROTO_COUNT]);
#endif

#ifndef XGPU_TERRAIN_STANDALONE

/* Mode 0 displaced terrain shader group draw metadata (HitTable word offsets) */
struct xgpu_terrain_draw_group
{
	uint32_t corners_word;
	uint32_t positions_word;
	uint32_t attributes_word;
	uint32_t vertex_count;     /* tri_count * 3 for non-indexed vkCmdDraw */
	uint32_t max_vertex_index; /* bsp vertex_count - 1 */
};

/* Mode 0 instanced clutter prototype draw metadata (12 shared BLAS prototypes) */
struct xgpu_terrain_clutter_proto_draw
{
	uint32_t mesh_id;
	uint32_t corners_word;
	uint32_t positions_word;
	uint32_t attributes_word;
	uint32_t materials_word;
	uint32_t tri_count;
	uint32_t first_inst;
	uint32_t inst_count;
	float local_radius;
};

/* Feature switches (HALO_SCENERY_TERRAIN, HALO_SCENERY_CLUTTER, HALO_SCENERY_CLUTTER_GPU_SCATTER,
 * HALO_CLUTTER_GPU_CULL; all default ON unless "0") */
int xgpu_vulkan_terrain_enabled(void);
int xgpu_vulkan_terrain_clutter_enabled(void);
int xgpu_vulkan_terrain_clutter_gpu_scatter_enabled(void);
int xgpu_vulkan_terrain_clutter_gpu_cull_enabled(void);

/* Returns 1 if any clutter-eligible BSP ground cluster is potentially visible from eye[3]
 * (or if PVS/cluster data is unavailable — conservative fallback). Returns 0 when BSP PVS
 * proves zero clutter can be seen from eye[3] (e.g., deep inside indoor tunnels). */
int xgpu_vulkan_terrain_clutter_pvs_visible(const float eye[3]);

/* Reset cached pristine BSP, displaced groups, and clutter metadata on map/mesh release. */
void xgpu_vulkan_terrain_reset(void);

/* Lightweight BSP-switch reset within the same map: stashes the outgoing subdivided BSP's
 * ground grid & shader groups into the per-BSP cache and preserves map-wide decoded base
 * textures and static clutter prototypes so returning to a visited BSP takes 0 ms with zero
 * double-subdivision or HitTable leaks. */
void xgpu_vulkan_terrain_bsp_switch(void);

/* If bsp_id was already subdivided in this map (matching corners_at and mat_gen), restore its
 * cached ground spatial grid and shader groups in O(1) and return 1 (writing *out_biome). */
int xgpu_vulkan_terrain_try_restore_bsp(uint32_t bsp_id, uint32_t corners_at, uint32_t mat_gen,
	uint32_t *out_biome);

/* Pristine BSP snapshot & change tracking (called by xgpu_vulkan_rt.c) */
void xgpu_vulkan_terrain_capture_bsp(uint32_t bsp_id, uint32_t orig_corners_at, uint32_t orig_tri_count,
	const uint32_t *hit_words, uint32_t hit_used, uint32_t hit_mesh_base, uint32_t clusters_at);

/* Returns 1 if BSP subdivision/displacement should run now for (bsp_id, rock_count, mat_gen). */
int xgpu_vulkan_terrain_needs_build(uint32_t bsp_id, uint32_t rock_count, uint32_t mat_gen);
/* Whether a shader's name is one the terrain is built from: its ground, or
   the water whose level it finds (xgpu_vulkan_terrain_build). */
int xgpu_vulkan_terrain_shader_shapes(const char *name);

/* Build displaced BSP and ground spatial index from cached pristine BSP and grounded rocks. */
int xgpu_vulkan_terrain_build(uint32_t bsp_id, uint32_t mat_gen,
	struct xgpu_terrain_mesh_output *out_bsp,
	struct xgpu_terrain_clutter_output *out_clutter,
	uint32_t *out_biome);

/* Register uploaded displaced BSP HitTable offsets and build canonical shader groups. */
void xgpu_vulkan_terrain_publish_bsp(uint32_t bsp_id, const struct xgpu_terrain_mesh_output *bsp,
	uint32_t bsp_corners_word, uint32_t bsp_positions_word, uint32_t bsp_attributes_word,
	uint32_t (*alloc_hit_words)(uint32_t count, void *ctx),
	void (*write_hit_words)(uint32_t at, const void *words, uint32_t count, void *ctx),
	void *ctx);

/* Register an uploaded BLAS prototype's HitTable word offsets (proto_id 0..11). */
void xgpu_vulkan_terrain_publish_proto(uint32_t proto_id,
	const struct xgpu_terrain_clutter_proto_draw *draw, uint32_t biome);

/* Publish the active HitTable instance buffer base word and contiguous per-prototype ranges. */
void xgpu_vulkan_terrain_publish_instances(uint32_t inst_base_word,
	const uint32_t proto_first[XGPU_TERRAIN_CLUTTER_PROTO_COUNT],
	const uint32_t proto_count[XGPU_TERRAIN_CLUTTER_PROTO_COUNT],
	uint32_t total_insts, uint32_t biome);

/* Returns 1 if the ground spatial index is ready and clutter is enabled. */
int xgpu_vulkan_terrain_clutter_ready(uint32_t *out_biome);

/* Returns up to max_out ground material indices whose stage0 base map has not been supplied yet. */
uint32_t xgpu_vulkan_terrain_missing_base_mats(uint16_t *out_mats, uint32_t max_out);

/* Supply a decoded CPU sRGB RGBA8 copy of a ground material's stage0 base map so clutter placement
 * uses Halo's exact dirt-vs-grass alpha mask (has_blend_a != 0) and exact local soil RGB tint. */
void xgpu_vulkan_terrain_set_base_tex(uint16_t mat, const uint8_t *rgba,
	uint32_t width, uint32_t height, int has_blend_a);

/* Recompute instanced clutter placement ONLY when player moves > 1.60 wu from last anchor
 * (or on initial BSP/base-tex load). Returns 1 if out_insts was updated, 0 on steady-state 0.00ms fast path. */
int xgpu_vulkan_terrain_update_instances(const float eye[3], const float cam_fwd[3],
	struct xgpu_terrain_clutter_instance *out_insts, uint32_t max_insts,
	uint32_t *out_count,
	uint32_t out_proto_first[XGPU_TERRAIN_CLUTTER_PROTO_COUNT],
	uint32_t out_proto_count[XGPU_TERRAIN_CLUTTER_PROTO_COUNT]);

/* Wave 4C: GPU-driven clutter scatter & persistent trail evaluation (lt/lt2_clutter_scatter.comp).
 * Uploads immutable ground spatial grid + decoded stage0 base textures into device-local SSBOs once
 * per BSP / base-tex load, then scatters directly into HitTable's double-buffered instance slice on GPU
 * whenever eye moves > 1.60 wu (0.00 ms CPU scatter, zero staging copies, zero CPU-GPU sync). */
struct xgpu_terrain_clutter_gpu_scatter_params
{
	const void *hit_buffer_vk_ptr;     /* const VkBuffer * (&rt.hit_buffer.buffer) */
	uint64_t hit_ssbo_gen;             /* rt.hit_ssbo_generation (triggers re-scatter on HitTable grow) */
	const float *eye;                  /* float[3] live camera eye */
	uint32_t inst_base_word_next;      /* HitTable word offset for next double-buffered scatter */
	uint32_t inst_base_word_active;    /* currently active HitTable word offset (for trail-only update) */
	uint32_t trail_base_word_next;     /* HitTable word offset for next triple-buffered trail bake */
	const float (*trail_pos)[4];       /* optional [trail_count][4] {x, y, z, radius} */
	const float (*trail_dir)[4];       /* optional [trail_count][4] {dx, dy, strength, radial} */
	uint32_t trail_count;              /* 0..XGPU_TERRAIN_CLUTTER_TRAIL_MAX */
	int update_trails;                 /* non-zero to evaluate trails into trail_base_word_next */
};

/* Returns 1 if GPU scatter path handled this frame (*out_scattered = 1 if scatter dispatched,
 * *out_trails_written = 1 if GPU trail pass dispatched, out_proto_first/count filled on scatter),
 * or 0 if GPU scatter is disabled/unavailable (caller falls back to CPU scatter + trails). */
int xgpu_vulkan_terrain_gpu_scatter_step(const struct xgpu_terrain_clutter_gpu_scatter_params *params,
	int *out_scattered, int *out_trails_written,
	uint32_t out_proto_first[XGPU_TERRAIN_CLUTTER_PROTO_COUNT],
	uint32_t out_proto_count[XGPU_TERRAIN_CLUTTER_PROTO_COUNT]);

/* Live per-frame camera eye & up to 4 dynamic grass-bending spheres (player boots + up to 3 nearest
 * moving vehicles/bipeds) populated by xgpu_vulkan_rt.c for terrain_clutter.vert. */
#define XGPU_TERRAIN_CLUTTER_TRAIL_MAX 64u
void xgpu_vulkan_rt_clutter_frame_info(float out_eye[3], float out_bend_spheres[4][4]);
/* Persistent world-space grass trail stamps (Warthog tire ruts, Ghost hover-jets, boots, blasts)
 * pre-evaluated 1x per clutter instance on CPU into a triple-buffered HitTable word array
 * (zero per-vertex stamp loop, zero VkPipelineLayout changes). Returns HitTable base word or 0. */
uint32_t xgpu_vulkan_rt_clutter_trail_word(void);

/* Mode 0 query: returns terrain shader group index [0..XGPU_TERRAIN_MAX_GROUPS-1] or -1 if not displaced terrain. */
int xgpu_vulkan_terrain_group_for_material(uint32_t material_index, struct xgpu_terrain_draw_group *out);

/* Mode 0 query: returns 12 prototype draw descriptors + active instance HitTable word offset. */
uint32_t xgpu_vulkan_terrain_clutter_protos(const struct xgpu_terrain_clutter_proto_draw **out_protos,
	uint32_t *out_inst_base_word, uint32_t *out_biome);

/* Mode 2 (HALO_PT_VISBUF=1) D3D8-free GPU-indirect clutter pass (sibling pass before Sky) */
struct xgpu_vulkan_image;
struct xgpu_terrain_clutter_mode2_params
{
	void *cmd;                         /* VkCommandBuffer */
	struct xgpu_vulkan_image *depth;
	struct xgpu_vulkan_image *diffuse;
	struct xgpu_vulkan_image *emission;
	struct xgpu_vulkan_image *inputs;
	struct xgpu_vulkan_image *guides;
	float world_to_clip[4][4];
	float prev_world_to_clip[4][4];
	float frustum[6][4];
	float cam_eye[3];
	float viewport[4];
	int32_t rectangle[4];
	int prev_valid;
	int inputs_depth_valid;            /* non-zero when params->inputs already holds current-frame opaque depth */
	/* Wave 60A/75C: Optional canonical guide & direct motion storage images (written in-register
	 * alongside MRT G-buffer): guide_flags bit 0 = write reblur_guide, bit 1 = write rr_guides[0..3],
	 * bit 2 = clean_guides, bit 3 = restir_spec_on, bit 4 = write motion (RG16F). */
	struct xgpu_vulkan_image *reblur_guide;
	struct xgpu_vulkan_image *rr_guides[4];
	struct xgpu_vulkan_image *motion;
	uint32_t guide_flags;
};

int xgpu_vulkan_terrain_clutter_draw_mode2(const struct xgpu_terrain_clutter_mode2_params *params);
void xgpu_vulkan_terrain_clutter_prepare(int primary_mode);
void xgpu_vulkan_terrain_clutter_mode2_shutdown(void);

/* Fill reserved clutter material entries (4080..4083) for RT HIT_MATERIALS, HIT_EVALS, and PT_MAT buffer. */
void xgpu_vulkan_terrain_clutter_material_defs(uint32_t biome,
	uint32_t out_hit_materials[XGPU_TERRAIN_CLUTTER_MAT_COUNT][16],
	uint32_t out_hit_evals[XGPU_TERRAIN_CLUTTER_MAT_COUNT][32],
	uint32_t out_pt_mat_words[XGPU_TERRAIN_CLUTTER_MAT_COUNT][16]);

#endif /* !XGPU_TERRAIN_STANDALONE */

#endif /* __HALO_LINUX_XGPU_VULKAN_TERRAIN_H */
