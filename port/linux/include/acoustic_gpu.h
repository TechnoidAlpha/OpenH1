/*
ACOUSTIC_GPU.H

Shared fixed-size ABI between the ILP32 guest (acoustic_game.c) and the 64-bit
Vulkan host (host_vulkan.c / xgpu_vulkan_acoustic.c) for GPU-accelerated
Vulkan RT acoustic probe baking (lt/lt2_acoustic_bake.comp).

Non-Vulkan builds (macOS, iOS, headless harness) inline acoustic_gpu_bake() to
return 0 so the caller falls back seamlessly to the CPU baker.
*/

#ifndef ACOUSTIC_GPU_H
#define ACOUSTIC_GPU_H

#include <stdint.h>

/* Matches struct acoustic_triangle (port/linux/src/acoustic.h): 52 bytes. */
struct acoustic_gpu_triangle
{
	float a[3], b[3], c[3], normal[3];
	uint32_t material;
};

/* One probe spot to trace: 16 bytes (index seeds both quick and full rays). */
struct acoustic_gpu_spot
{
	float point[3];
	uint32_t index;
};

/* Global acoustic trace parameters: 48 bytes.
   air[3] is ISO 9613-1 air absorption in dB per metre by band (low, mid, high).
   quick_rays > 0 enables the two-phase open-sky early exit (128 rays -> 512 rays);
   quick_rays == 0 skips the quick cull (e.g. cluster-room bakes at full_rays). */
struct acoustic_gpu_params
{
	float far_distance, metres, speed;
	float air[3];
	uint32_t bounces, quick_rays, full_rays;
	uint32_t pad[3];
};

/* Matches struct acoustic_room (port/linux/src/acoustic.h) field-for-field: 84 bytes. */
struct acoustic_gpu_room
{
	float decay[3];
	float absorption[3];
	float mean_free_path;
	float open;
	int32_t rays;
	float volume;
	float absorption_area;
	float edt[3];
	float c50[3];
	float heard_area;
	float opening[3];
};

/* Packed 32-bit guest addresses passed across host_vulkan_acoustic_bake so the
   host import takes a single pointer argument (tools/check_host_imports.py). */
struct acoustic_gpu_request
{
	uint32_t triangles;
	uint32_t tri_count;
	uint32_t spots;
	uint32_t spot_count;
	uint32_t params;
	uint32_t rooms_out;
	uint32_t status_out;
	uint32_t stop_flag;
};

#if defined(HALO_VULKAN) && defined(HALO_GUEST)
int host_vulkan_acoustic_bake(const void *request);
#endif

/* Returns 1 if all spots were traced on the GPU (rooms_out and status_out filled:
   0 = open sky, 1 = no room, 2 = in solid, 3 = room kept), or 0 to fall back to
   CPU baking (or if stop_flag was raised). */
#if !defined(HALO_VULKAN) || defined(HALO_GUEST)
static __inline__ int acoustic_gpu_bake(
	const struct acoustic_gpu_triangle *triangles, unsigned int tri_count,
	const struct acoustic_gpu_spot *spots, unsigned int spot_count,
	const struct acoustic_gpu_params *params,
	void *rooms_out, unsigned char *status_out,
	const volatile int *stop_flag)
{
#if defined(HALO_VULKAN) && defined(HALO_GUEST)
	struct acoustic_gpu_request req;

	req.triangles = (uint32_t)(uintptr_t)triangles;
	req.tri_count = (uint32_t)tri_count;
	req.spots = (uint32_t)(uintptr_t)spots;
	req.spot_count = (uint32_t)spot_count;
	req.params = (uint32_t)(uintptr_t)params;
	req.rooms_out = (uint32_t)(uintptr_t)rooms_out;
	req.status_out = (uint32_t)(uintptr_t)status_out;
	req.stop_flag = (uint32_t)(uintptr_t)stop_flag;
	return host_vulkan_acoustic_bake(&req);
#else
	(void)triangles;
	(void)tri_count;
	(void)spots;
	(void)spot_count;
	(void)params;
	(void)rooms_out;
	(void)status_out;
	(void)stop_flag;
	return 0;
#endif
}
#endif

#endif /* ACOUSTIC_GPU_H */
