#include "xgpu_vulkan_pt_resolve.h"
#include "xgpu_vulkan_lt2.h"
#include "pt/pt_denoise.h"

#include <string.h>

/* PT temporal history + pre-PT decal light live in dedicated non-colliding
slots (89..93, pt/pt_slots.h) so they never alias LT2_IMAGE_META (18) or
LT2_IMAGE_PT_RR_DEPTH (19). */
#ifndef PT_IMG_LIGHT_BEFORE
#define PT_IMG_LIGHT_BEFORE 89
#define PT_IMG_SURFACE_BEFORE 90
#define PT_IMG_LIGHT_NOW 91
#define PT_IMG_SURFACE_NOW 92
#define PT_IMG_DECAL_LIGHT 93
#endif
#ifndef PT_FLAG_DECAL_LIGHT
#define PT_FLAG_DECAL_LIGHT (1u << 25u)
#endif

struct xgpu_vulkan_image *xgpu_vulkan_pt_resolve(struct xgpu_vulkan_lt2_frame *frame, struct xgpu_vulkan_image *raw,
	struct xgpu_vulkan_image *compose_into, int compose_clear, int compose_air, const int32_t full_corners[4],
	int wf_surf, uint32_t wf_max_rays, int *composed_out)
{
	static struct xgpu_vulkan_image *light[2], *surface[2];
	static uint32_t width, height, parity;
	static int32_t rectangle[4];
	static unsigned generation;
	static uint64_t last;
	static int valid, last_wf_surf;
	uint64_t number = xgpu_vulkan_frame_number();
	uint32_t next = parity ^ 1u;
	int spec_wf = wf_surf & 0xFF;
	uint32_t checker_phase = (uint32_t)((wf_surf >> 8) & 3) << 20u;
	uint32_t reuse = valid && !frame->cut && number == last + 1 && width == frame->width && height == frame->height &&
		spec_wf == last_wf_surf && !memcmp(rectangle, frame->rectangle, sizeof(rectangle));
	struct
	{
		uint32_t seed[4];
		int32_t full_corners[4];
	} own;
	int written[3] = { PT_IMG_LIGHT_NOW, PT_IMG_SURFACE_NOW, LT2_IMAGE_COMPOSE_OUT };
	int written_count = 2;
	int fuse_compose = 0;
	int interleaved_light = 0;
	int r11_light = 0;
	struct xgpu_vulkan_image *decal_light = NULL;
	const char *kernel = spec_wf >= 15 ? "lt2_pt_resolve_quad.comp" :
		(spec_wf >= 7 ? "lt2_pt_resolve.comp@7" :
		(spec_wf >= 3 ? "lt2_pt_resolve.comp@3" :
		(spec_wf ? "lt2_pt_resolve.comp@1" : "lt2_pt_resolve.comp@0")));
	uint32_t groups[] = {
		(uint32_t)(frame->rectangle[2] - frame->rectangle[0] + 7) / 8,
		(uint32_t)(frame->rectangle[3] - frame->rectangle[1] + 7) / 8, 1
	};

	if (pt_denoise_enabled() && spec_wf > 0)
	{
		struct xgpu_vulkan_image *denoised = pt_denoise_run(frame, raw, compose_into, compose_clear, compose_air,
			full_corners, wf_surf, wf_max_rays, composed_out);

		if (denoised)
			return denoised;
	}
	{
		struct xgpu_vulkan_capabilities caps;

		xgpu_vulkan_capabilities(&caps);
		r11_light = wf_surf && caps.r11g11b10f_material;
	}
	if (compose_into && xgpu_vulkan_image_storage(compose_into) && frame->scale == 1)
	{
		const struct xgpu_vulkan_image_description *cd = xgpu_vulkan_image_description(compose_into);

		if (cd && cd->width == frame->full_width && cd->height == frame->full_height)
			fuse_compose = 1;
	}
	/* Wave 73: In quad_di + fused compose mode, horizontally interleave diffuse at (2*x, y)
	 * and specular at (2*x+1, y) inside 2*W x H R11G11B10F: hardware TMU/ROP pack/unpack
	 * (zero software RGB9E5 ALU) AND adjacent 4-byte texels share the exact same 64B cache line! */
	interleaved_light = (spec_wf >= 15 && fuse_compose);
	if (composed_out)
		*composed_out = 0;
	if (xgpu_vulkan_lt2_settings_fresh(&generation))
		reuse = 0;
	valid = 0;
	light[next] = xgpu_vulkan_lt2_image(light[next],
		r11_light ? XGPU_VULKAN_FORMAT_R11G11B10F : XGPU_VULKAN_FORMAT_RGBA16F,
		2 * frame->width, frame->height + (interleaved_light ? 0u : 1u));
	if (reuse && light[parity])
	{
		const struct xgpu_vulkan_image_description *pd = xgpu_vulkan_image_description(light[parity]);
		uint32_t want_h = frame->height + (interleaved_light ? 0u : 1u);

		if (!pd || pd->height != want_h)
			reuse = 0;
	}
	/* Wave 60: In Wavefront PT mode, reuse WF_IMG_DI_SURF_CURR/PREV already in VRAM and store only
	 * the 1-byte R8_UINT history frame counter here (2x smaller than R16F, 16x smaller than RGBA32UI). */
	surface[next] = xgpu_vulkan_lt2_image(surface[next],
		wf_surf ? XGPU_VULKAN_FORMAT_R8_UINT : XGPU_VULKAN_FORMAT_RGBA32_UINT, frame->width, frame->height);
	if (!light[next] || !surface[next])
		return NULL;
	memset(&own, 0, sizeof(own));
	own.seed[0] = reuse;
	own.seed[1] = wf_max_rays;
	own.seed[2] = (uint32_t)frame->rectangle[1];
	own.seed[3] = checker_phase | (interleaved_light ? 262144u : 0u);
	if (full_corners)
		memcpy(own.full_corners, full_corners, sizeof(own.full_corners));
	if (fuse_compose)
	{
		decal_light = xgpu_vulkan_lt2_decal_light();
		own.seed[3] |= 32768u | (compose_clear ? 65536u : 0u) | (compose_air ? 131072u : 0u) |
			(decal_light ? PT_FLAG_DECAL_LIGHT : 0u);
		if (decal_light)
			xgpu_vulkan_lt2_set_image(frame, PT_IMG_DECAL_LIGHT, decal_light);
		xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_COMPOSE_OUT, compose_into);
		written_count = 3;
	}
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_FINAL, raw);
	xgpu_vulkan_lt2_set_image(frame, PT_IMG_LIGHT_BEFORE, reuse ? light[parity] : NULL);
	xgpu_vulkan_lt2_set_image(frame, PT_IMG_SURFACE_BEFORE, reuse ? surface[parity] : NULL);
	xgpu_vulkan_lt2_set_image(frame, PT_IMG_LIGHT_NOW, light[next]);
	xgpu_vulkan_lt2_set_image(frame, PT_IMG_SURFACE_NOW, surface[next]);
	if (!xgpu_vulkan_lt2_dispatch(frame, kernel, groups, &own, sizeof(own), written, written_count))
	{
		if (decal_light)
			xgpu_vulkan_lt2_set_image(frame, PT_IMG_DECAL_LIGHT, NULL);
		if (fuse_compose)
			xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_COMPOSE_OUT, NULL);
		return NULL;
	}
	if (decal_light)
		xgpu_vulkan_lt2_set_image(frame, PT_IMG_DECAL_LIGHT, NULL);
	if (fuse_compose)
	{
		xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_COMPOSE_OUT, NULL);
		if (composed_out)
			*composed_out = 1;
	}
	parity = next;
	width = frame->width;
	height = frame->height;
	memcpy(rectangle, frame->rectangle, sizeof(rectangle));
	last = number;
	last_wf_surf = spec_wf;
	valid = 1;
	return light[parity];
}
