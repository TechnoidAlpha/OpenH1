#ifndef XGPU_VULKAN_LT2_PRIMARY_H
#define XGPU_VULKAN_LT2_PRIMARY_H

#include <stdint.h>

struct xgpu_vulkan_image;
struct xgpu_world_ao_pass;

/* 0 = raster (default), 1 = HALO_PT_PRIMARY_RAYS=1, 2 = HALO_PT_VISBUF=1 */
int xgpu_vulkan_lt2_primary_mode(void);
void xgpu_vulkan_lt2_primary_prepare(void);
void xgpu_vulkan_lt2_primary_shutdown(void);

struct xgpu_vulkan_lt2_primary_params
{
	const struct xgpu_world_ao_pass *pass;
	struct xgpu_vulkan_image *depth;
	struct xgpu_vulkan_image *diffuse;
	struct xgpu_vulkan_image *specular;
	struct xgpu_vulkan_image *emission;
	struct xgpu_vulkan_image *inputs;
	struct xgpu_vulkan_image *guides;
	float world_depth_line[2];
	float world_depth_range[2];
	float world_to_clip[4][4];
	float prev_world_to_clip[4][4];
	float fp_camera[4][4];
	float fp_world_to_clip[4][4];
	float fp_prev_world_to_clip[4][4];
	float fp_depth_range[2];
	float viewport[4];
	int32_t rectangle[4];
	uint32_t structure_mesh;
	int prev_valid;
	int fp_valid;
	int fp_prev_valid;
	int fp_d3d8_drawn;
};

int xgpu_vulkan_lt2_primary_draw(const struct xgpu_vulkan_lt2_primary_params *params);

/* Wave 60A/61A: Direct canonical guide outputs emitted during Mode 2 VisBuf shade
 * (eliminating redundant G-buffer -> guide materialization and unifying previous-frame
 * geometric surface history onto 8 B/px REBLUR_GUIDE across AMD ReBLUR and NVIDIA DLSS-RR). */
struct xgpu_vulkan_image *xgpu_vulkan_lt2_primary_reblur_guide(uint32_t width, uint32_t height,
	const int32_t rectangle[4], uint64_t frame_number);
struct xgpu_vulkan_image *xgpu_vulkan_lt2_primary_reblur_guide_prev(uint32_t width, uint32_t height,
	const int32_t rectangle[4], uint64_t frame_number);
int xgpu_vulkan_lt2_primary_rr_guides_ready(uint32_t width, uint32_t height,
	const int32_t rectangle[4], uint64_t frame_number);
int pt_wf_rr_guides_for_primary(uint32_t width, uint32_t height, const int32_t corners[4],
	struct xgpu_vulkan_image *diffuse_alias, struct xgpu_vulkan_image *out_imgs[4], uint32_t *out_flags);

/* Wave 75C: Direct Mode 2 VisBuf RG16F motion vectors (eliminates XGPU_MOTION_RESOLVE pass). */
int xgpu_vulkan_lt2_primary_motion_ready(uint32_t width, uint32_t height,
	const int32_t rectangle[4], uint64_t frame_number);
struct xgpu_vulkan_image *vkstream_motion_for_primary(uint32_t width, uint32_t height);

struct xgpu_vulkan_lt2_camo_refined_draw
{
	uint32_t corners_at;
	uint32_t skinned_at;
	uint32_t triangle_count;
	float root_transform[3][4];
	float tint[3];
	float intensity;
	float refract_scale;
	float distance_falloff;
	int edge_density_tint;
};

int xgpu_vulkan_lt2_pt_camo_draw_refined(struct xgpu_vulkan_image *layer,
	struct xgpu_vulkan_image *depth, const int32_t viewport[4], const int32_t scissor[4],
	int clear_layer, const struct xgpu_vulkan_lt2_camo_refined_draw *draws, uint32_t draw_count);

#endif
