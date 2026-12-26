/*
XGPU_VULKAN_RT.H

Stage 2 / Stage 3 Vulkan ray-tracing interfaces exported by xgpu_vulkan_rt.c:
- GPU bone interpolation keyframe ingestion (XGPU_STREAM_WORLD_RT_KEYFRAMES)
- Camera frustum feed for frustum-aware skinning cadence
- Unified double-buffered skinned vertex buffer & per-object getters for
  Stage 3 (Primary-Ray PT / VisBuf / Unified GPU skinning)
*/

#ifndef XGPU_VULKAN_RT_H
#define XGPU_VULKAN_RT_H

#include <stdint.h>
#include <vulkan/vulkan.h>

struct xgpu_world_rt_keyframe_header;
struct xgpu_world_rt_trs;
struct xgpu_world_rt_skinned_part;
struct xgpu_vulkan_image;

#define XGPU_VULKAN_RT_HOST_TEX_COLOR  1u
#define XGPU_VULKAN_RT_HOST_TEX_MASK   2u
#define XGPU_VULKAN_RT_HOST_TEX_NORMAL 4u

/* Dedicated TLAS instance mask bit for separated transmissive glass/water triangles in
 * Wavefront PT (shares bit 7 with XGPU_VULKAN_INSTANCE_MOVING only across disjoint modes:
 * lt2_movers never runs in Wavefront PT, and Hybrid/Classic keep glass on its original mask). */
#define XGPU_VULKAN_INSTANCE_GLASS_TRANS 128u

/* Register a skinned mesh's D3D8 vertex buffer -> concatenated vertex slice
part table (XGPU_WORLD_AO_MESH_SKINNED_PARTS). */
void xgpu_vulkan_rt_skinned_parts(uint32_t id, const struct xgpu_world_rt_skinned_part *parts, uint32_t count);

/* Latch previous-frame root transforms for all skinned objects once per game
frame before xgpu_vulkan_rt_build() so Mode 0 single-skinning emits exact
motion vectors for both moving and newly stopped actors. */
void xgpu_vulkan_rt_latch_roots(uint64_t frame_id);

/* Ingest 30 Hz TRS keyframes + per-frame interpolation headers from the stream. */
void xgpu_vulkan_rt_keyframes(const struct xgpu_world_rt_keyframe_header *headers, uint32_t count,
	const struct xgpu_world_rt_trs *trs, uint32_t trs_count);

/* Pass the active camera basis (struct xgpu_world_ao_pass.camera[4][4]:
camera[0] = eye, [1] = middle ray, [2] = screen x unit, [3] = screen y unit)
for frustum-aware skinning cadence and eye distance checks. */
void xgpu_vulkan_rt_set_camera(const float camera[4][4]);

/* Double-buffered unified GPU skinning output buffers (VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR).
current holds this frame's skinned vertices; previous holds the previous frame's
skinned vertices at the exact same word offset (out_at). Returns 1 if ready, 0 otherwise. */
struct xgpu_vulkan_rt_skinned_buffers
{
	VkBuffer current;
	VkBuffer previous;
	VkDeviceSize current_size;
	VkDeviceSize previous_size;
	uint32_t parity;
};
int xgpu_vulkan_rt_skinned_buffers(struct xgpu_vulkan_rt_skinned_buffers *out);

/* Query a skinned object's output offset, vertex count, frustum state, and root
transform by its stream key (datum handle or first-person owner). Returns 1 if
found and built, 0 otherwise. */
struct xgpu_vulkan_rt_skinned_object
{
	uint32_t key;
	uint32_t mesh;
	uint32_t out_at;
	uint32_t vertex_count;
	int in_frustum;
	int prev_valid;
	float root_transform[3][4];
};
int xgpu_vulkan_rt_skinned_object(uint32_t key, struct xgpu_vulkan_rt_skinned_object *out);

/* Query a skinned object's part slice in hit_skinned / hit_skinned_prev by its
32-bit object key and D3D8 vertex buffer mirror ID (vb_id). Returns 1 if ready
and matched, 0 otherwise (falling back cleanly to the Xbox vertex shader). */
struct xgpu_vulkan_rt_skinned_part_info
{
	uint32_t skin_base_word;
	uint32_t vertex_count;
	int prev_valid;
	float curr_root_transform[3][4];
	float prev_root_transform[3][4];
};
int xgpu_vulkan_rt_skinned_part_offset(uint32_t key, uint32_t vb_id,
	struct xgpu_vulkan_rt_skinned_part_info *out);

/* 1 if RT is ready and the active scene contains a structure BSP mesh (same
check as xgpu_vulkan_rt_store_metadata_only), 0 otherwise (e.g. ui.map). */
int xgpu_vulkan_rt_has_structure(void);

/* 1 if VK_EXT_opacity_micromap is enabled and active on the RT device. */
int xgpu_vulkan_rt_micromaps_active(void);

/* Active structure BSP mesh ID (0 if RT is not ready or no structure mesh is loaded). */
uint32_t xgpu_vulkan_rt_structure_mesh(void);

/* Active separated transmissive-glass TLAS instance count in the current scene copy (0 if none). */
uint32_t xgpu_vulkan_rt_glass_trans_count(void);

/* Built instance count in the active RT scene copy (0 if none built). */
uint32_t xgpu_vulkan_rt_built_instance_count(void);

/* Word offset of the active scene copy's rock ground-plane table in HitTable
(up to XGPU_TERRAIN_MAX_ROCKS entries of 4 floats {dz/dx, dz/dy, z0, valid},
indexed by ((SCENE_INSTANCE_PREV_FLAGS >> 16) - 1) when SCENE_INSTANCE_ROCK_BIT
is set). Returns 0 if RT is not ready or no scene copy is built. */
uint32_t xgpu_vulkan_rt_rock_planes_word(void);

/* 1 if the BSP/model eval record has EVAL_ALPHA_TESTED (bit 10) set (or RT not ready). */
int xgpu_vulkan_rt_material_alpha_tested(uint32_t material);

/* Monotonic serial incremented whenever any HIT_EVALS material record changes (0 if RT not ready). */
uint64_t xgpu_vulkan_rt_material_evals_serial(void);

/* Read-only snapshot of a material's HIT_EVALS PBR fields (class/bits, cube texture slot,
 * specular_brightness/perp_a, lightmap_brightness_scale/para_a). Returns 1 if RT is ready and
 * material is in range, else 0 (writing zeros). */
int xgpu_vulkan_rt_material_eval_pbr(uint32_t material, uint32_t *out_bits, uint32_t *out_cube,
	float *out_perp_a, float *out_para_a);

/* Register a host-owned 2D VkImage (e.g. Track 4 surface synth normal/ORM map) into the
 * dedicated host-managed top bindless range [640..1023] of hit_textures[], deduplicated by
 * image pointer. Returns the allocated slot in [640..1023], or 0 if RT is not ready / full. */
uint16_t xgpu_vulkan_rt_register_host_image(struct xgpu_vulkan_image *img, uint32_t usage);

/* Unregister a previously registered host-owned image from hit_textures[] before destroying it. */
void xgpu_vulkan_rt_unregister_host_image(const struct xgpu_vulkan_image *img);

/* Collect unique material IDs referenced by currently active first-person
 * (XGPU_WORLD_AO_INSTANCE_FIRST_PERSON) scene instances into out_mats[0..max_mats-1].
 * Safe before the first RT scene build (returns 0 cleanly). */
uint32_t xgpu_vulkan_rt_fp_active_materials(uint16_t *out_mats, uint32_t max_mats);

#endif
