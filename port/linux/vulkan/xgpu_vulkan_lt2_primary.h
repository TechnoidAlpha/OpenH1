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
	int pt_native;
};

int xgpu_vulkan_lt2_primary_draw(const struct xgpu_vulkan_lt2_primary_params *params);

#endif
