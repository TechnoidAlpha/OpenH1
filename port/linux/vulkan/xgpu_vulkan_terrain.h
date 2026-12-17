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

/* Reserved RT mesh and material slots for 3D micro-clutter */
#define XGPU_TERRAIN_CLUTTER_MESH_BASE   4080u
#define XGPU_TERRAIN_CLUTTER_MAX_CHUNKS  16u
#define XGPU_TERRAIN_CLUTTER_MAT_BASE    4080u
#define XGPU_TERRAIN_CLUTTER_MAT_COUNT   4u
#define XGPU_TERRAIN_CLUTTER_MAT_PEBBLE  4080u
#define XGPU_TERRAIN_CLUTTER_MAT_SHELL   4081u
#define XGPU_TERRAIN_CLUTTER_MAT_GRASS   4082u
#define XGPU_TERRAIN_CLUTTER_MAT_SCREE   4083u

/* Camera-centered 4x4 world-space tiled streaming clutter ring parameters */
#define XGPU_TERRAIN_CLUTTER_TILE_SIZE   2.5f   /* ~7.5m per tile -> 4x4 ring covers 10x10 wu (~30m x 30m) */
#define XGPU_TERRAIN_CLUTTER_TILE_TRIS   4096u  /* strict per-tile triangle ceiling */
#define XGPU_TERRAIN_CLUTTER_TILE_VERTS  6144u  /* strict per-tile vertex ceiling */
#define XGPU_TERRAIN_CLUTTER_BLOCK_WORDS \
	(XGPU_TERRAIN_CLUTTER_TILE_TRIS * 3u + XGPU_TERRAIN_CLUTTER_TILE_VERTS * 6u + \
	 (XGPU_TERRAIN_CLUTTER_TILE_TRIS + 1u) / 2u + XGPU_TERRAIN_CLUTTER_TILE_VERTS * 3u + \
	 XGPU_TERRAIN_CLUTTER_TILE_TRIS)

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
	float target_edge;                           /* <= 0 uses default 0.75 wu */
	uint32_t max_ground_tris;                    /* 0 uses default 140000 */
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

struct xgpu_terrain_clutter_slot_update
{
	uint32_t slot;
	int32_t tile_x, tile_y;
	struct xgpu_terrain_clutter_chunk_mesh mesh;
};

/* Pure C core algorithms (available in standalone tests and host builds) */
float xgpu_terrain_eval_displacement(float x, float y, float z, uint32_t biome,
	const struct xgpu_scenery_rock_footprint *rocks, uint32_t rock_count);

int xgpu_terrain_subdivide_and_displace(const struct xgpu_terrain_mesh_input *in,
	struct xgpu_terrain_mesh_output *out);
void xgpu_terrain_mesh_output_free(struct xgpu_terrain_mesh_output *out);

int xgpu_terrain_generate_clutter(const struct xgpu_terrain_mesh_output *bsp,
	const char *const *material_names, uint32_t biome,
	const struct xgpu_scenery_rock_footprint *rocks, uint32_t rock_count,
	uint32_t max_total_tris, struct xgpu_terrain_clutter_output *out);
void xgpu_terrain_clutter_output_free(struct xgpu_terrain_clutter_output *out);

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

/* Mode 0 clutter chunk draw metadata (HitTable word offsets + bounding sphere) */
struct xgpu_terrain_clutter_draw
{
	uint32_t mesh_id;
	uint32_t corners_word;
	uint32_t positions_word;
	uint32_t attributes_word;
	uint32_t materials_word;
	uint32_t tri_count;
	float centre[3];
	float radius;
};

/* Feature switches (HALO_SCENERY_TERRAIN, HALO_SCENERY_CLUTTER; default ON unless "0") */
int xgpu_vulkan_terrain_enabled(void);
int xgpu_vulkan_terrain_clutter_enabled(void);

/* Reset cached pristine BSP, displaced groups, and clutter metadata on map/mesh release. */
void xgpu_vulkan_terrain_reset(void);

/* Pristine BSP snapshot & change tracking (called by xgpu_vulkan_rt.c) */
void xgpu_vulkan_terrain_capture_bsp(uint32_t bsp_id, uint32_t orig_corners_at, uint32_t orig_tri_count,
	const uint32_t *hit_words, uint32_t hit_used, uint32_t hit_mesh_base, uint32_t clusters_at);

/* Returns 1 if BSP subdivision/displacement + clutter should run now for (bsp_id, rock_count). */
int xgpu_vulkan_terrain_needs_build(uint32_t bsp_id, uint32_t rock_count, uint32_t mat_gen);

/* Build displaced BSP + clutter from the cached pristine BSP and current grounded rocks.
 * Returns 1 if displaced BSP (out_bsp) was produced; out_clutter may have chunk_count == 0. */
int xgpu_vulkan_terrain_build(uint32_t bsp_id, uint32_t mat_gen,
	struct xgpu_terrain_mesh_output *out_bsp,
	struct xgpu_terrain_clutter_output *out_clutter,
	uint32_t *out_biome);

/* Register uploaded displaced BSP HitTable offsets and build canonical shader groups
 * (allocates flat corner indices via alloc_hit_words/write_hit_words callbacks). */
void xgpu_vulkan_terrain_publish_bsp(uint32_t bsp_id, const struct xgpu_terrain_mesh_output *bsp,
	uint32_t bsp_corners_word, uint32_t bsp_positions_word, uint32_t bsp_attributes_word,
	uint32_t (*alloc_hit_words)(uint32_t count, void *ctx),
	void (*write_hit_words)(uint32_t at, const void *words, uint32_t count, void *ctx),
	void *ctx);

/* Register uploaded clutter chunk HitTable offsets for Mode 0 rasterization. */
void xgpu_vulkan_terrain_publish_clutter(const struct xgpu_terrain_clutter_draw *chunks,
	uint32_t count, uint32_t biome);

/* Update a single streaming clutter ring slot [0..XGPU_TERRAIN_CLUTTER_MAX_CHUNKS-1] for Mode 0 rasterization
 * (pass draw == NULL to clear the slot to empty). */
void xgpu_vulkan_terrain_publish_clutter_slot(uint32_t slot,
	const struct xgpu_terrain_clutter_draw *draw, uint32_t biome);

/* Camera-tracked 4x4 world-space tiled clutter ring (called each frame by xgpu_vulkan_rt.c).
 * Returns 1 if the ground spatial index is ready and clutter is enabled. */
int xgpu_vulkan_terrain_ring_ready(uint32_t *out_biome);

/* Returns up to max_out ground material indices whose stage0 base map has not been supplied yet. */
uint32_t xgpu_vulkan_terrain_missing_base_mats(uint16_t *out_mats, uint32_t max_out);

/* Supply a decoded CPU sRGB RGBA8 copy of a ground material's stage0 base map so clutter placement
 * uses Halo's exact dirt-vs-grass alpha mask (has_blend_a != 0) and exact local soil RGB tint. */
void xgpu_vulkan_terrain_set_base_tex(uint16_t mat, const uint8_t *rgba,
	uint32_t width, uint32_t height, int has_blend_a);

/* Advance the 4x4 camera-centered clutter ring by at most max_updates tiles (0.0 ms when camera stays
 * in the same tile and all 16 slots are built). Returns number of updated slots written to out_updates. */
uint32_t xgpu_vulkan_terrain_ring_step(const float eye[3], uint32_t max_updates,
	struct xgpu_terrain_clutter_slot_update *out_updates);

/* Mark a slot unbuilt so the next frame retries it (e.g. if GPU ring pool blocks are temporarily in flight). */
void xgpu_vulkan_terrain_ring_defer_slot(uint32_t slot);

void xgpu_vulkan_terrain_slot_update_free(struct xgpu_terrain_clutter_slot_update *upd);

/* Mode 0 query: returns terrain shader group index [0..XGPU_TERRAIN_MAX_GROUPS-1] or -1 if not displaced terrain. */
int xgpu_vulkan_terrain_group_for_material(uint32_t material_index, struct xgpu_terrain_draw_group *out);

/* Mode 0 query: returns active clutter chunk list for rendering before PREPASS_END. */
uint32_t xgpu_vulkan_terrain_clutter_chunks(const struct xgpu_terrain_clutter_draw **out_chunks,
	uint32_t *out_biome);

/* Fill reserved clutter material entries (4080..4083) for RT HIT_MATERIALS, HIT_EVALS, and PT_MAT buffer. */
void xgpu_vulkan_terrain_clutter_material_defs(uint32_t biome,
	uint32_t out_hit_materials[XGPU_TERRAIN_CLUTTER_MAT_COUNT][16],
	uint32_t out_hit_evals[XGPU_TERRAIN_CLUTTER_MAT_COUNT][32],
	uint32_t out_pt_mat_words[XGPU_TERRAIN_CLUTTER_MAT_COUNT][16]);

#endif /* !XGPU_TERRAIN_STANDALONE */

#endif /* __HALO_LINUX_XGPU_VULKAN_TERRAIN_H */
