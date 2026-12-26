/*
PT_WAVEFRONT.C

Live Wavefront Path Tracing Top-Level Orchestrator:
  - PT-native G-buffer diagnostic view readback (pt_view_half_to_float,
    xgpu_vulkan_lt2_pt_native_view_read)
  - SHaRC world-space irradiance cache clear/adapt & resolve scheduling
    (pt_wf_sharc_prepare, pt_wf_sharc_resolve)
  - Per-stripe secondary bounce dispatch: split bounce_raygen, Hardware SER
    or compute ray-sort + trace + concurrent BSP/model shading + combine
    (pt_wf_dispatch_bounce_stripe)
  - Stage 4 resolve & compose: deferred volumetric air/grid/floor fog,
    half-res ReSTIR-GI/Glossy + visibility, or full-res resolve/compose-RR
    (pt_wf_dispatch_resolve)
  - Top-level Wavefront PT frame scheduler (pt_wf_trace)
*/

#include "pt_wf_internal.h"
#include "pt_config.h"
#include "pt_denoise.h"
#include "pt_registry.h"
#include "pt_transient_pool.h"
#include "xgpu_vulkan_dlss.h"
#include "xgpu_vulkan_lt.h"
#include "xgpu_vulkan_lt2_primary.h"
#include "xgpu_vulkan_rt.h"
#include "host.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef WF_READ_FLAG_SER_INLINE_RAYGEN
#define WF_READ_FLAG_SER_INLINE_RAYGEN 2048
#endif
#ifndef WF_READ_FLAG_SER_GLASS_CULL
#define WF_READ_FLAG_SER_GLASS_CULL    4096
#endif
#ifndef WF_READ_FLAG_CAM_POSE_STILL
#define WF_READ_FLAG_CAM_POSE_STILL    8192
#endif
#ifndef WF_READ_FLAG_ADAPTIVE_BOUNCE
#define WF_READ_FLAG_ADAPTIVE_BOUNCE   16384
#endif
#ifndef WF_READ_FLAG_ADAPTIVE_QUAD
#define WF_READ_FLAG_ADAPTIVE_QUAD     32768
#endif
#ifndef WF_READ_FLAG_SER_DECOUPLE_P1
#define WF_READ_FLAG_SER_DECOUPLE_P1   65536
#endif

extern void xgpu_vulkan_lt2_volume_set_sky_drawn(int drawn);

static int pt_wf_ser_inline_raygen_enabled(void)
{
	static unsigned seen;
	static int cached = 1;

	if (xgpu_vulkan_lt2_settings_fresh(&seen))
	{
		const char *v = getenv("HALO_PT_SER_INLINE_RAYGEN");
		cached = (!v || !*v || atoi(v) != 0) ? 1 : 0;
	}
	return cached;
}

static int pt_wf_ser_glass_cull_enabled(void)
{
	static unsigned seen;
	static int cached = 0;

	if (xgpu_vulkan_lt2_settings_fresh(&seen))
	{
		const char *v = getenv("HALO_PT_SER_GLASS_CULL");
		cached = (v && *v && atoi(v) != 0) ? 1 : 0;
	}
	return cached;
}

static float pt_view_half_to_float(uint16_t h)
{
	int sign = (h >> 15) & 1;
	int exp = (h >> 10) & 31;
	int frac = h & 1023;
	float v;

	if (exp == 0)
		v = ldexpf((float)frac, -24);
	else if (exp == 31)
		return 0.0f;
	else
		v = ldexpf((float)(1024 + frac), exp - 25);
	return sign ? -v : v;
}

/* Decode halo_replay material diagnostic views (3..8) directly from PT-native G-buffer
(DI_SURF + PT_MAT + albedo + emission), eliminating any need for HALO_PT_NATIVE_GBUF=0. */
int xgpu_vulkan_lt2_pt_native_view_read(int which, float **values, uint32_t *width, uint32_t *height)
{
	struct xgpu_vulkan_image *image;
	uint32_t *surf = NULL, *mat = NULL, *words = NULL;
	uint16_t *halves = NULL;
	size_t i, count;

	*values = NULL;
	if (which < 3 || which > 8 || !xgpu_vulkan_lt2_pt_native_gbuffer())
		return 0;
	if (which == 6 || which == 8)
	{
		int format;

		image = which == 6 ? lt2_pt_native_view.albedo : lt2_pt_native_view.emission;
		if (!image)
			return 0;
		*width = xgpu_vulkan_image_description(image)->width;
		*height = xgpu_vulkan_image_description(image)->height;
		count = (size_t)*width * *height;
		format = xgpu_vulkan_image_description(image)->format;
		if (format == XGPU_VULKAN_FORMAT_RGBA16F)
		{
			if (xgpu_vulkan_read_halves(image, 0, &halves) != 1)
				return 0;
		}
		else if (format == XGPU_VULKAN_FORMAT_RGB10A2 || format == XGPU_VULKAN_FORMAT_RGBA8 ||
			format == XGPU_VULKAN_FORMAT_R11G11B10F)
		{
			words = malloc(count * sizeof(*words));
			if (!words || !xgpu_vulkan_read_pixels(image, 0, words, *width * 4, 0))
			{
				free(words);
				return 0;
			}
		}
		else
			return 0;
		*values = calloc(count, 4 * sizeof(float));
		if (*values)
			for (i = 0; i < count; i++)
			{
				float *out = *values + i * 4;

				if (halves)
				{
					int j;
					for (j = 0; j < 4; j++)
						out[j] = pt_view_half_to_float(halves[i * 4 + j]);
				}
				else if (format == XGPU_VULKAN_FORMAT_R11G11B10F)
				{
					uint32_t v = words[i];
					out[0] = pt_view_half_to_float((uint16_t)((v & 2047u) << 4));
					out[1] = pt_view_half_to_float((uint16_t)(((v >> 11) & 2047u) << 4));
					out[2] = pt_view_half_to_float((uint16_t)((v >> 22) << 5));
				}
				else
				{
					uint32_t v = words[i];
					int bits = format == XGPU_VULKAN_FORMAT_RGBA8 ? 8 : 10;
					uint32_t mask = (1u << bits) - 1u;
					int j;

					for (j = 0; j < 3; j++)
						out[j] = (float)((v >> (bits * j)) & mask) / mask;
					out[3] = (float)(v >> (bits * 3)) / (0xffffffffu >> (bits * 3));
				}
			}
		free(words);
		free(halves);
		return *values != NULL;
	}
	if (!lt2_pt_native_view.surf)
		return 0;
	*width = xgpu_vulkan_image_description(lt2_pt_native_view.surf)->width;
	*height = xgpu_vulkan_image_description(lt2_pt_native_view.surf)->height;
	count = (size_t)*width * *height;
	if (xgpu_vulkan_read_words(lt2_pt_native_view.surf, 0, &surf) != 1)
		return 0;
	if (which != 5 && lt2_pt_native_view.mat &&
		xgpu_vulkan_image_description(lt2_pt_native_view.mat)->width == *width &&
		xgpu_vulkan_image_description(lt2_pt_native_view.mat)->height == *height)
		(void)xgpu_vulkan_read_words(lt2_pt_native_view.mat, 0, &mat);
	*values = calloc(count, 4 * sizeof(float));
	if (*values)
		for (i = 0; i < count; i++)
		{
			float *out = *values + i * 4;
			uint32_t sx = surf[i * 4 + 0], sy = surf[i * 4 + 1], sz = surf[i * 4 + 2];

			if (which == 5)
			{
				out[0] = (float)(int16_t)sx / 32767.0f;
				out[1] = (float)(int16_t)(sx >> 16) / 32767.0f;
				memcpy(out + 2, &sz, sizeof(float));
			}
			else if (sz == 0u)
				continue;
			else if (which == 3)
			{
				int has_mat = (sy & 0x20u) != 0u && mat != NULL;

				out[0] = (float)(sy & 0x1Fu);
				out[1] = (float)((sy >> 7u) & 0xFFu) / 255.0f;
				if (has_mat)
				{
					float m = (float)(mat[i * 4 + 2] & 1023u) / 1023.0f;
					out[2] = m * m;
				}
				else
					out[2] = -1.0f;
				out[3] = (sy & 0x40u) ? 1.0f : 0.0f;
			}
			else if (which == 4)
			{
				if ((sy & 0x20u) != 0u && mat != NULL)
				{
					out[0] = (float)(int16_t)mat[i * 4] / 32767.0f;
					out[1] = (float)(int16_t)(mat[i * 4] >> 16) / 32767.0f;
				}
				else
				{
					int8_t bx = (int8_t)((sy >> 16u) & 0xFFu);
					int8_t by = (int8_t)((sy >> 24u) & 0xFFu);

					out[0] = bx < -127 ? -1.0f : (float)bx / 127.0f;
					out[1] = by < -127 ? -1.0f : (float)by / 127.0f;
				}
			}
			else if (which == 7 && (sy & 0x20u) != 0u && mat != NULL)
			{
				uint32_t f0w = mat[i * 4 + 1];
				float r = (float)(f0w & 1023u) / 1023.0f;
				float g = (float)((f0w >> 10u) & 1023u) / 1023.0f;
				float b = (float)((f0w >> 20u) & 1023u) / 1023.0f;

				out[0] = r * r;
				out[1] = g * g;
				out[2] = b * b;
				out[3] = (out[0] > 0.0f || out[1] > 0.0f || out[2] > 0.0f) ? 1.0f : 0.0f;
			}
		}
	free(surf);
	free(mat);
	return *values != NULL;
}

static int pt_wf_sharc_prepare(struct xgpu_vulkan_lt2_frame *frame, uint64_t generation)
{
	uint32_t sharc_groups[3] = { 262144u / 64u, 1u, 1u };
	uint32_t sharc_params[4] = { 1u, 64u, 180u, 0u };
	int writes_sharc[1] = { LT2_WRITES_BUFFER(PT_WF_SLOT_SHARC) };
	uint32_t bsp_mesh = frame->common->lane[LT2_LANE_STILL][2];
	int bsp_changed = bsp_mesh != lt2_pt.sharc_mesh;
	int hard_clear = !lt2_pt.sharc_valid || frame->cut;

	/* Rebuilt fixture rows change the incident light even within a BSP.
	 * Keep overlapping cells but give new samples the same short history
	 * as a continuous BSP transition. */
	if (!hard_clear && generation && generation != lt2_pt.sharc_generation)
	{
		lt2_pt.sharc_generation = generation;
		lt2_pt.sharc_adapt_frames = 8;
	}
	if (!hard_clear && bsp_changed)
	{
		/* SHaRC is keyed purely by world-space (x, y, z, normal, lod): on a
		continuous walk-through BSP switch, preserve the overlap corridor's
		bounce radiance and fast-adapt over 8 frames instead of hard-blacking
		the entire cache; only hard-clear if the camera actually jumped. */
		float jx = frame->pass->camera[0][0] - frame->pass->previous[0][0];
		float jy = frame->pass->camera[0][1] - frame->pass->previous[0][1];
		float jz = frame->pass->camera[0][2] - frame->pass->previous[0][2];

		if (jx * jx + jy * jy + jz * jz > 25.0f)
			hard_clear = 1;
		else
		{
			lt2_pt.sharc_generation = generation;
			lt2_pt.sharc_mesh = bsp_mesh;
			lt2_pt.sharc_adapt_frames = 8;
		}
	}
	if (hard_clear)
	{
		if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_pt_sharc_resolve.comp", sharc_groups, sharc_params,
			sizeof(sharc_params), writes_sharc, 1))
			return 0;
		lt2_pt.sharc_valid = 1;
		lt2_pt.sharc_generation = generation;
		lt2_pt.sharc_mesh = bsp_mesh;
		lt2_pt.sharc_adapt_frames = 0;
	}
	return 1;
}

static int pt_wf_sharc_resolve(struct xgpu_vulkan_lt2_frame *frame, int rr, const int *air_kicked)
{
	uint32_t sharc_groups[3] = { 262144u / 64u, 1u, 1u };
	uint32_t sharc_params[4] = { 0u, 64u, 180u, 0u };
	int writes_sharc[1] = { LT2_WRITES_BUFFER(PT_WF_SLOT_SHARC) };

	if (lt2_pt.sharc_adapt_frames > 0)
	{
		sharc_params[1] = 8u;
		sharc_params[2] = 16u;
		lt2_pt.sharc_adapt_frames--;
	}
	else
	{
		sharc_params[1] = 64u;
		sharc_params[2] = 180u;
	}
	/* Hide sharc_resolve (+ next-frame regir_build) in Window 2 behind DLSS-RR / FSR
	 * even when volumetric air is skipped (dry indoor c40) or ran inline (fast turns).
	 * On native non-upscaled frames without async air, keep sharc_resolve inline so we
	 * never split the graphics queue mid-frame for 0.04 ms. */
	if (pt_async_post_allowed() &&
		((air_kicked && *air_kicked == 3) || rr || lt2_state.upscaler_recent > 0))
	{
		memcpy(lt2_pt.sharc_async_params, sharc_params, sizeof(sharc_params));
		lt2_pt.sharc_async_pending = 1;
		return 1;
	}
	return xgpu_vulkan_lt2_dispatch(frame, "lt2_pt_sharc_resolve.comp", sharc_groups, sharc_params,
		sizeof(sharc_params), writes_sharc, 1);
}

static int pt_wf_dispatch_bounce_stripe(struct xgpu_vulkan_lt2_frame *frame,
	const struct pt_wf_di_ctx *di, const struct pt_wf_transient_layout *layout,
	uint32_t y0, uint32_t y1, const uint32_t raygen_groups[3], const uint32_t combine_groups[3],
	const int *writes_bounce, int bounce_wc, const int *writes_trace, int trace_wc,
	const struct pt_wf_args *wf)
{
	int writes_shade_bsp[7];
	int writes_shade_model[6];
	int writes_combine[7];
	int bsp_wc = 1, model_wc = 1, combine_wc = 2;

	writes_shade_bsp[0] = LT2_WRITES_BUFFER(PT_WF_SLOT_RESULTS);
	writes_shade_model[0] = LT2_WRITES_BUFFER(PT_WF_SLOT_RESULTS);
	if (layout->use_sharc)
	{
		writes_shade_bsp[bsp_wc++] = LT2_WRITES_BUFFER(PT_WF_SLOT_SHARC);
		writes_shade_model[model_wc++] = LT2_WRITES_BUFFER(PT_WF_SLOT_SHARC);
	}
	if (layout->use_secondary && !layout->sec_budget)
		writes_shade_bsp[bsp_wc++] = LT2_WRITES_BUFFER(LT2_BUFFER_PT_SECONDARY_WRITE);
	if (di->use_restir_gi)
	{
		writes_shade_bsp[bsp_wc++] = PT_WF_IMG_GI_RES_POS_CURR;
		writes_shade_model[model_wc++] = PT_WF_IMG_GI_RES_POS_CURR;
	}
	if (di->use_restir_spec)
	{
		writes_shade_bsp[bsp_wc++] = PT_WF_IMG_SPEC_RES_POS_CURR;
		writes_shade_bsp[bsp_wc++] = PT_WF_IMG_SPEC_RES_RAD_CURR;
		writes_shade_model[model_wc++] = PT_WF_IMG_SPEC_RES_POS_CURR;
		writes_shade_model[model_wc++] = PT_WF_IMG_SPEC_RES_RAD_CURR;
	}
	writes_combine[0] = LT2_IMAGE_FINAL;
	writes_combine[1] = LT2_IMAGE_META;
	if (di->fuse_rr_guides)
		writes_combine[combine_wc++] = LT2_IMAGE_PT_RR_DISTANCE;
	if (di->use_restir_gi)
		writes_combine[combine_wc++] = PT_WF_IMG_GI_RES_POS_CURR;
	if (di->use_restir_spec)
	{
		writes_combine[combine_wc++] = PT_WF_IMG_SPEC_RES_POS_CURR;
		writes_combine[combine_wc++] = PT_WF_IMG_SPEC_RES_RAD_CURR;
	}
	if (!lt2_core_fill(frame, PT_WF_SLOT_COUNTS, 0, layout->use_ray_sort ? 576u : 64u, 0, NULL))
		return 0;
	if (layout->use_ser && (wf->read[3] & (WF_READ_FLAG_SER_INLINE_RAYGEN | WF_READ_FLAG_ADAPTIVE_BOUNCE)) ==
		(WF_READ_FLAG_SER_INLINE_RAYGEN | WF_READ_FLAG_ADAPTIVE_BOUNCE) &&
		!lt2_core_fill(frame, PT_WF_SLOT_COUNTS, 60u * 4u, 32u, 0, NULL))
		return 0;
	if (!pt_wf_di_dispatch_stripe(frame, di, raygen_groups, wf))
		return 0;
	if (di->split_bounce && (wf->read[3] & WF_READ_FLAG_SER_INLINE_RAYGEN) == 0)
	{
		char bounce_key[64];
		uint32_t bounce_groups[3];
		uint32_t bounce_spec = (di->use_fused_resolve ? 1u : 0u) |
			(layout->use_ray_sort ? 2u : 0u) |
			(di->rr ? 4u : 0u) |
			((di->use_quad_di && di->use_half_mat) ? 8u : 0u);
		const char *bounce_kernel;

		if (di->use_quad_di && di->use_half_mat)
		{
			snprintf(bounce_key, sizeof(bounce_key), "lt2_pt_wf_bounce_raygen.comp@%x", bounce_spec);
			bounce_kernel = bounce_key;
		}
		else
		{
			bounce_kernel = pt_kernel_key(PT_K_WF_BOUNCE_RAYGEN, bounce_spec,
				bounce_key, sizeof(bounce_key));
		}

		if (!di->rr && di->half_res_buf && di->use_checker_di && !di->use_quad_di)
		{
			uint32_t stripe_rows = y1 - y0;
			uint32_t even_wg_y = (((stripe_rows + 1u) / 2u) + 7u) / 8u;
			uint32_t odd_wg_y = ((stripe_rows / 2u) + 7u) / 8u;

			bounce_groups[0] = raygen_groups[0];
			bounce_groups[1] = even_wg_y + odd_wg_y;
			bounce_groups[2] = 1u;
		}
		else
		{
			bounce_groups[0] = raygen_groups[0];
			bounce_groups[1] = raygen_groups[1];
			bounce_groups[2] = 1u;
		}
		/* When standalone di_vis ran, overlap bounce_raygen concurrently with zero
		 * barrier; when di_vis is fused into SER or inline in di_fused_decoupled,
		 * wait on di_fused_decoupled's hints & half_surf writes. */
		if (di->use_ser_di_unified || di->use_inline_di_vis)
		{
			if (!xgpu_vulkan_lt2_dispatch(frame, bounce_kernel,
				bounce_groups, wf, sizeof(*wf), writes_bounce, bounce_wc))
				return 0;
		}
		else if (!xgpu_vulkan_lt2_dispatch_nobarrier(frame, bounce_kernel,
			bounce_groups, wf, sizeof(*wf), writes_bounce, bounce_wc))
			return 0;
	}
	if (layout->use_ser)
	{
		struct pt_wf_args wf_ser = *wf;

		/* Wave 49B: 1-workgroup exact GPU Glass AABB scanner into WF_BUF_COUNTS[16..58]
		 * (unused in SER because ray_sort is off). Reads immutable HitTable and writes
		 * strictly disjoint words from di_vis, so nobarrier overlaps cleanly with di_vis. */
		if ((wf_ser.read[3] & WF_READ_FLAG_SER_GLASS_CULL) != 0)
		{
			uint32_t glass_groups[3] = { 1u, 1u, 1u };
			int writes_glass[1] = { LT2_WRITES_BUFFER(PT_WF_SLOT_COUNTS) };
			struct pt_wf_args wf_glass = *wf;

			wf_glass.wf[0] = xgpu_vulkan_rt_built_instance_count();
			if (!xgpu_vulkan_lt2_dispatch_nobarrier(frame, "lt2_pt_wf_compose_rr.comp@20",
				glass_groups, &wf_glass, sizeof(wf_glass), writes_glass, 1))
				wf_ser.read[3] &= ~WF_READ_FLAG_SER_GLASS_CULL;
		}
		if (lt2_pt.ser_bounce2_on)
			wf_ser.seed[3] |= SER_OWN_FLAG_BOUNCE2;
		if (lt2_pt.spec_multibounce_on)
			wf_ser.seed[3] |= SER_OWN_FLAG_SPEC_MULTIBOUNCE;
		wf_ser.wf[3] = layout->hits_cap;
		{
			const char *dec_env = getenv("HALO_PT_SER_DECOUPLE_P1");
			int use_decouple_p1 = (dec_env == NULL || dec_env[0] != '0') &&
				((wf_ser.read[3] & (WF_READ_FLAG_SER_INLINE_RAYGEN | WF_READ_FLAG_ADAPTIVE_BOUNCE)) ==
				 (WF_READ_FLAG_SER_INLINE_RAYGEN | WF_READ_FLAG_ADAPTIVE_BOUNCE)) &&
				!lt2_pt.ser_bounce2_on && !di->use_ser_di_unified && pt_ser_split_p2_ready();

			if (use_decouple_p1)
			{
				char t1_key[64], s1_bsp_key[64], s1_diff_key[64], s1_model_key[64], s1_mdiff_key[64];
				uint32_t t1_spec = (xgpu_vulkan_rt_glass_trans_count() > 0u ? 1u : 0u) |
					((frame->common && (frame->common->scene[3] > 0u ||
					  frame->common->lane[LT2_LANE_EFFECTS][0] != 0u)) ? 2u : 0u) |
					((lt2_pt.stats_on && !lt2_pt.probe_xy) ? 4u : 0u);
				uint32_t s1_spec = ((xgpu_vulkan_lt2_lights_sun_count() > 0 && !xgpu_vulkan_lt2_sky_pvs_culled()) ? 1u : 0u) |
					(xgpu_vulkan_lt2_lights_changing_count() > 0 ? 2u : 0u) |
					((lt2_pt.stats_on && !lt2_pt.probe_xy) ? 4u : 0u);
				int writes_t1[3] = {
					LT2_WRITES_BUFFER(PT_WF_SLOT_COUNTS),
					LT2_WRITES_BUFFER(PT_WF_SLOT_HITS),
					LT2_WRITES_BUFFER(PT_WF_SLOT_RESULTS)
				};
				int writes_s1[4] = {
					LT2_WRITES_BUFFER(PT_WF_SLOT_COUNTS),
					LT2_WRITES_BUFFER(PT_WF_SLOT_HITS),
					LT2_WRITES_BUFFER(PT_WF_SLOT_RESULTS),
					LT2_WRITES_BUFFER(PT_WF_SLOT_SHARC)
				};
				int s1_wc = layout->use_sharc ? 4 : 3;

				snprintf(t1_key, sizeof(t1_key), "lt2_pt_ser_trace1.comp@%x", t1_spec);
				snprintf(s1_bsp_key, sizeof(s1_bsp_key), "lt2_pt_ser_shade1_bsp.comp@%x", s1_spec);
				snprintf(s1_diff_key, sizeof(s1_diff_key), "lt2_pt_ser_shade1_bsp_diff.comp@%x", s1_spec);
				snprintf(s1_model_key, sizeof(s1_model_key), "lt2_pt_ser_shade1_model.comp@%x", s1_spec);
				snprintf(s1_mdiff_key, sizeof(s1_mdiff_key), "lt2_pt_ser_shade1_model_diff.comp@%x", s1_spec);
				wf_ser.read[3] |= WF_READ_FLAG_SER_DECOUPLE_P1;

				if (!xgpu_vulkan_lt2_dispatch_indirect(frame, t1_key, PT_WF_SLOT_COUNTS, 0,
						&wf_ser, sizeof(wf_ser), writes_t1, 3) ||
					!xgpu_vulkan_lt2_dispatch_indirect(frame, s1_bsp_key, PT_WF_SLOT_COUNTS, 16,
						&wf_ser, sizeof(wf_ser), writes_s1, s1_wc) ||
					!xgpu_vulkan_lt2_dispatch_indirect_nobarrier(frame, s1_diff_key, PT_WF_SLOT_COUNTS, 60u * 4u,
						&wf_ser, sizeof(wf_ser), writes_s1, s1_wc) ||
					!xgpu_vulkan_lt2_dispatch_indirect_nobarrier(frame, s1_model_key, PT_WF_SLOT_COUNTS, 32,
						&wf_ser, sizeof(wf_ser), writes_s1, s1_wc) ||
					!xgpu_vulkan_lt2_dispatch_indirect_nobarrier(frame, s1_mdiff_key, PT_WF_SLOT_COUNTS, 64u * 4u,
						&wf_ser, sizeof(wf_ser), writes_s1, s1_wc) ||
					!pt_ser_dispatch_bounce2_only(frame, PT_WF_SLOT_COUNTS, &wf_ser, sizeof(wf_ser)))
					return 0;
			}
			else if (!pt_ser_dispatch_bounce(frame, PT_WF_SLOT_COUNTS, di->use_ser_di_unified ? 281u : 3u,
				&wf_ser, sizeof(wf_ser)))
				return 0;
		}
	}
	else
	{
		if (layout->use_ray_sort)
		{
			uint32_t sort_prefix_groups[3] = { 1u, 1u, 1u };
			int writes_sort_prefix[1] = { LT2_WRITES_BUFFER(PT_WF_SLOT_COUNTS) };
			int writes_sort_scatter[2] = { LT2_WRITES_BUFFER(PT_WF_SLOT_COUNTS), LT2_WRITES_BUFFER(PT_WF_SLOT_RAY_ORDER) };

			if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_pt_wf_sort_prefix.comp", sort_prefix_groups, wf, sizeof(*wf),
				writes_sort_prefix, 1))
				return 0;
			if (!xgpu_vulkan_lt2_dispatch_indirect(frame, "lt2_pt_wf_sort_scatter.comp", PT_WF_SLOT_COUNTS, 0, wf, sizeof(*wf),
				writes_sort_scatter, 2))
				return 0;
		}
		{
			struct xgpu_vulkan_capabilities caps;
			const char *trace_kernel;

			xgpu_vulkan_capabilities(&caps);
			trace_kernel = caps.ray_tracing_position_fetch
				? "lt2_pt_wf_trace_posfetch.comp" : "lt2_pt_wf_trace.comp";
			if (!xgpu_vulkan_lt2_dispatch_indirect(frame, trace_kernel, PT_WF_SLOT_COUNTS, 0, wf, sizeof(*wf),
				writes_trace, trace_wc))
				return 0;
		}
		{
			char bsp_key[64], model_key[64];
			uint32_t sec_spec = ((xgpu_vulkan_lt2_lights_sun_count() > 0 && !xgpu_vulkan_lt2_sky_pvs_culled()) ? 1u : 0u) |
				(xgpu_vulkan_lt2_lights_changing_count() > 0 ? 2u : 0u);

			if (!xgpu_vulkan_lt2_dispatch_indirect(frame,
				pt_kernel_key(PT_K_WF_SHADE_BSP, sec_spec, bsp_key, sizeof(bsp_key)),
				PT_WF_SLOT_COUNTS, 16, wf, sizeof(*wf), writes_shade_bsp, bsp_wc))
				return 0;
			/* BSP and model hits have strictly disjoint ray_idx / pixel writes (and atomic SHaRC):
			 * overlap shade_model concurrently with shade_bsp with zero barrier between them. */
			if (!xgpu_vulkan_lt2_dispatch_indirect_nobarrier(frame,
				pt_kernel_key(PT_K_WF_SHADE_MODEL, sec_spec, model_key, sizeof(model_key)),
				PT_WF_SLOT_COUNTS, 32, wf, sizeof(*wf), writes_shade_model, model_wc))
				return 0;
		}
	}
	if (!di->use_fused_resolve && !xgpu_vulkan_lt2_dispatch(frame, "lt2_pt_wf_combine.comp", combine_groups, wf,
		sizeof(*wf), writes_combine, combine_wc))
		return 0;
	return 1;
}

static int pt_wf_dispatch_resolve(struct xgpu_vulkan_lt2_frame *frame, const struct pt_wf_di_ctx *di,
	const struct pt_wf_transient_layout *layout, const uint32_t groups[3], uint32_t rect_w, uint32_t rect_h,
	int fuse_compose_ready, int use_half_resolve, int *air_kicked, struct pt_wf_args *wf)
{
	int writes_reuse[14];
	char resolve_rr_key[64];
	int reuse_wc = 1, fuse_compose = di->rr && fuse_compose_ready;
	uint32_t res_spec = (di->fuse_rr_guides ? 1u : 0u) | (fuse_compose ? 2u : 0u);
	const char *resolve_kernel = di->use_fused_resolve ?
		((di->use_restir_gi || di->use_restir_spec)
			? pt_kernel_key(PT_K_WF_RESOLVE_RR, res_spec, resolve_rr_key, sizeof(resolve_rr_key))
			: "lt2_pt_wf_compose_rr.comp") :
		"lt2_pt_wf_reuse.comp";

	/* Run deferred volumetric air + volume grid/sun BEFORE reuse/resolve so fused PT compose
	 * reads this frame's live fog grid & sun-in-fog directly and eliminates AO compose.
	 * Skip lt2_lights_air completely when no fog, weather, or lit transparents consume it;
	 * otherwise overlap it on async compute with DLSS-RR or FSR 4 when active. */
	if (air_kicked && *air_kicked < 2)
	{
		if (!xgpu_vulkan_lt2_lights_air_needed(frame))
			*air_kicked = 2;
		else if (xgpu_vulkan_lt2_lights_air_use_async(frame))
			*air_kicked = 3;
		else
		{
			xgpu_vulkan_lt2_lights_air(frame);
			*air_kicked = 2;
		}
		xgpu_vulkan_lt2_volume_set_sky_drawn(!lt2_pt.compose_clear);
		lt2_state.volume = xgpu_vulkan_lt2_bake_lattice() ? xgpu_vulkan_lt2_volume_draw(frame) : 0;
		if (!lt2_state.volume)
			xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_OWN_VOLUME + 0, NULL);
		lt2_state.light_read.reads[7] = xgpu_vulkan_lt2_volume_sun();
		lt2_state.prev_volume_sun = lt2_state.light_read.reads[7] != NULL;
	}

	/* Pre-DLSS-RR stochastic volumetric floor fog path tracer (lt2_pt_volume.comp):
	 * 0.00 ms no-op on non-planar maps; writes (S, T) to LT2_IMAGE_PT_VOLUME before compose. */
	(void)xgpu_vulkan_lt2_pt_volume_draw(frame, layout->use_sharc && lt2_pt.sharc != NULL);

	/* Keep the independent temporal reservoirs for the next frame. Feeding
	 * spatial winners back counts copies of the same path as new samples. */
	if (use_half_resolve)
	{
		uint32_t half_groups[3] = {
			((rect_w + 1u) / 2u + 7u) / 8u,
			((rect_h + 1u) / 2u + 7u) / 8u,
			1u
		};
		int writes_half_vis[1] = { LT2_IMAGE_OWN_MOVERS + 3 };
		char half_key[64];
		int half_cam_still = !memcmp(frame->pass->camera, frame->pass->previous, sizeof(frame->pass->camera)) &&
			!memcmp(frame->pass->corners, frame->pass->previous_corners, sizeof(frame->pass->corners));
		int half_pose_still = half_cam_still ||
			(pt_camera_unjittered_equal(frame->pass->camera, frame->pass->previous) &&
			 !memcmp(frame->pass->corners, frame->pass->previous_corners, sizeof(frame->pass->corners)));
		uint32_t half_spec = (wf->seed[3] & 1u)
			? ((di->use_quad_di ? 1u : 0u) | 2u | (half_cam_still ? 4u : 0u))
			: 0u;
		const char *half_kernel;

		if (half_pose_still)
			wf->read[3] |= WF_READ_FLAG_CAM_POSE_STILL;
		else
			wf->read[3] &= ~WF_READ_FLAG_CAM_POSE_STILL;

		if (!(di->use_half_mat && di->use_half_reproj && di->use_guide_prev))
		{
			snprintf(half_key, sizeof(half_key), "lt2_pt_wf_half_resolve.comp@%x", half_spec | 8u);
			half_kernel = half_key;
		}
		else
		{
			half_kernel = pt_kernel_key(PT_K_WF_HALF_RESOLVE, half_spec, half_key, sizeof(half_key));
		}

		if (!lt2_core_fill(frame, PT_WF_SLOT_COUNTS, 0, 16u, 0, NULL))
			return 0;
		reuse_wc = 0;
		writes_reuse[reuse_wc++] = LT2_IMAGE_OWN_MOVERS + 3; /* WF_IMG_INDIRECT_HALF */
		writes_reuse[reuse_wc++] = LT2_IMAGE_META;
		writes_reuse[reuse_wc++] = LT2_WRITES_BUFFER(PT_WF_SLOT_COUNTS);
		writes_reuse[reuse_wc++] = LT2_WRITES_BUFFER(PT_WF_SLOT_RAYS);
		writes_reuse[reuse_wc++] = LT2_WRITES_BUFFER(PT_WF_SLOT_HITS);
		if (di->use_restir_gi)
			writes_reuse[reuse_wc++] = PT_WF_IMG_GI_RES_POS_CURR;
		if (di->use_restir_spec)
		{
			writes_reuse[reuse_wc++] = PT_WF_IMG_SPEC_RES_POS_CURR;
			writes_reuse[reuse_wc++] = PT_WF_IMG_SPEC_RES_RAD_CURR;
		}
		wf->wf[3] = lt2_pt.spec_max_m;
		pt_transient_pool_acquire(frame, PT_TRANSIENT_WF_INDIRECT_HALF);
		if (!xgpu_vulkan_lt2_dispatch(frame, half_kernel,
			half_groups, wf, sizeof(*wf), writes_reuse, reuse_wc) ||
			!xgpu_vulkan_lt2_dispatch_indirect(frame, "lt2_pt_wf_half_vis.comp",
				PT_WF_SLOT_COUNTS, 0, wf, sizeof(*wf), writes_half_vis, 1))
		{
			lt2_pt.gi_valid = 0;
			lt2_pt.spec_valid = 0;
			return 0;
		}
		lt2_pt.wf_half_resolve_this_frame = 1;
		lt2_pt.wf_checker_this_frame = di->use_checker_di;
		lt2_pt.wf_quad_this_frame = di->use_quad_di;
		lt2_pt.wf_checker_seed = wf->seed[0];
		lt2_pt.wf_half_max_rays = layout->max_rays;
	}
	else
	{
		writes_reuse[0] = LT2_IMAGE_FINAL;
		if (di->use_fused_resolve)
		{
			writes_reuse[reuse_wc++] = LT2_IMAGE_META;
			if (di->use_restir_gi)
				writes_reuse[reuse_wc++] = PT_WF_IMG_GI_RES_POS_CURR;
			if (di->use_restir_spec)
			{
				writes_reuse[reuse_wc++] = PT_WF_IMG_SPEC_RES_POS_CURR;
				writes_reuse[reuse_wc++] = PT_WF_IMG_SPEC_RES_RAD_CURR;
			}
		}
		if (di->fuse_rr_guides)
			writes_reuse[reuse_wc++] = LT2_IMAGE_PT_RR_DISTANCE;
		if (fuse_compose)
		{
			xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_COMPOSE_OUT, lt2_pt.compose_into);
			writes_reuse[reuse_wc++] = LT2_IMAGE_COMPOSE_OUT;
			wf->seed[3] |= 32768u; /* WF_FLAG_COMPOSE_OUT */
			if (lt2_pt.compose_clear)
				wf->seed[3] |= 65536u; /* WF_FLAG_COMPOSE_CLEAR */
			if (lt2_state.light_read.reads[7])
				wf->seed[3] |= 131072u; /* WF_FLAG_COMPOSE_AIR */
			if (di->fuse_rr_guides && lt2_pt.rr_pre_transp)
			{
				writes_reuse[reuse_wc++] = PT_WF_IMG_PRE_TRANSP;
				wf->seed[3] |= 524288u; /* WF_FLAG_PRE_TRANSP */
			}
			if (lt2_pt.keep_spec_half)
				wf->seed[3] |= PT_FLAG_KEEP_SPEC_HALF;
			if (xgpu_vulkan_lt2_decal_light())
			{
				xgpu_vulkan_lt2_set_image(frame, PT_IMG_DECAL_LIGHT, xgpu_vulkan_lt2_decal_light());
				wf->seed[3] |= PT_FLAG_DECAL_LIGHT;
			}
		}
		if (di->use_fused_resolve && !di->use_restir_gi && !di->use_restir_spec)
		{
			uint32_t crr_spec =
				(di->use_checker_di ? 1u : 0u) |
				(lt2_state.light_read.reads[7] ? 2u : 0u) |
				((lt2_state.volume || xgpu_vulkan_lt2_pt_volume_drawn()) ? 4u : 0u) |
				(((wf->read[3] & WF_READ_FLAG_SER_INLINE_RAYGEN) != 0) ? 8u : 0u) |
				((fuse_compose && xgpu_vulkan_lt2_decal_light()) ? 16u : 0u) |
				(di->use_guide_prev ? 64u : 0u);

			snprintf(resolve_rr_key, sizeof(resolve_rr_key), "lt2_pt_wf_compose_rr.comp@%x", crr_spec);
			resolve_kernel = resolve_rr_key;
		}
		if (di->use_fused_resolve)
			wf->wf[3] = lt2_pt.spec_max_m;
		if (fuse_compose && di->fuse_rr_guides && lt2_pt.rr_pre_transp)
			pt_transient_pool_acquire(frame, PT_TRANSIENT_RR_PRE_TRANSP);
		if (!xgpu_vulkan_lt2_dispatch(frame, resolve_kernel,
			groups, wf, sizeof(*wf), writes_reuse, reuse_wc))
		{
			if (fuse_compose)
				xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_COMPOSE_OUT, NULL);
			lt2_pt.gi_valid = 0;
			lt2_pt.spec_valid = 0;
			return 0;
		}
		if (fuse_compose)
		{
			xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_COMPOSE_OUT, NULL);
			lt2_pt.composed_in_lt2 = 1;
			lt2_pt.spec_half_unwritten = lt2_pt.keep_spec_half ? 0 : 1;
		}
	}
	lt2_pt.gi_valid = di->use_restir_gi;
	lt2_pt.spec_valid = di->use_restir_spec;
	return 1;
}

/* Evaluate direct candidates across the frame, then process horizontal
stripes through direct shading and bounce generation, trace, concurrent
BSP/model shading and temporal combine. Spatial reuse runs once after
all stripes have produced current-frame reservoirs. */
int pt_wf_trace(struct xgpu_vulkan_lt2_frame *frame, const uint32_t groups[3], int rr,
	const struct pt_trace_args *base, int *rr_guides_done, int *air_kicked)
{
	uint32_t rect_w = (uint32_t)(frame->rectangle[2] - frame->rectangle[0]);
	uint32_t rect_h = (uint32_t)(frame->rectangle[3] - frame->rectangle[1]);
	uint32_t stripe_h, spp, y0;
	uint64_t number = xgpu_vulkan_frame_number(), generation = xgpu_vulkan_lt2_bake_lamps_generation();
	int frame_history = pt_wf_di_continues(frame, number, generation);
	int di_history = generation && frame_history;
	int curr_idx = lt2_pt.di_parity ^ 1;
	int fuse_rr_guides = 0, use_restir_gi = 0, gi_history = 0, use_restir_spec = 0, spec_history = 0;
	int fuse_compose_ready = 0, use_fused_resolve = 0, half_res_buf = 0, use_half_resolve = 0;
	int use_checker_di = 0, use_quad_di = 0, sun_probe_this_frame = 0;
	struct pt_wf_transient_layout layout;
	struct pt_wf_di_ctx di;
	struct pt_wf_args wf;
	int writes_bounce[8];
	int writes_trace[8];
	int bounce_wc = 0, trace_wc = 4;

	if (rr_guides_done)
		*rr_guides_done = 0;
	lt2_pt.wf_half_resolve_this_frame = 0;
	lt2_pt.wf_checker_this_frame = 0;
	lt2_pt.wf_quad_this_frame = 0;
	lt2_pt.wf_interleaved_this_frame = 0;
	lt2_pt.wf_half_max_rays = 0;

	if (!lt2_pt.wavefront || lt2_pt.reference || lt2_pt.bounces != 1 || lt2_pt.samples > 3)
		return 0;
	if (!rect_w || !rect_h)
		return 0;
	if (!pt_wf_ensure_images(frame, rr, &fuse_rr_guides, &use_restir_gi, &use_restir_spec, &half_res_buf))
		return 0;
	if (frame->inputs != lt2_pt.di_surf[curr_idx] ||
		xgpu_vulkan_lt_guides_image() != lt2_pt.wf_mat || !lt2_pt.di_surf[curr_idx])
		return 0;
	if (use_restir_gi)
		gi_history = lt2_pt.gi_valid && frame_history;
	if (use_restir_spec)
		spec_history = lt2_pt.spec_valid && frame_history;

	/* Playable auto-SPP emits at most 1 ray/px on world surfaces (2 on glossy/mirror or
	   first-person weapon pixels), so a 2-spp queue fits 3840x2160 (16.59M rays) inside
	   the 24-bit pixel-map offset as a single unstriped pass with fused resolve. Explicit
	   pt.samples and photo/reference mode keep their exact count. */
	spp = lt2_pt.samples ? (uint32_t)lt2_pt.samples :
		((rr || use_restir_spec || (!lt2_photo_mode.active && !lt2_pt.reference)) ? 2u : 3u);
	stripe_h = lt2_core_wf_stripe_height(rect_w, rect_h, spp, lt2_pt.ray_sort_on,
		lt2_pt.wf_stripe_explicit ? lt2_pt.wf_stripe_rows : 0u, lt2_state.max_storage_buffer_range, lt2_state.local_vram);
	if (!stripe_h)
		return 0;
	{
		const struct pt_config *cfg = pt_config_get();

		if (cfg->fused_compose && lt2_pt.compose_into && xgpu_vulkan_image_storage(lt2_pt.compose_into) &&
			frame->scale == 1 && !cfg->highlight_view)
		{
			const struct xgpu_vulkan_image_description *cd = xgpu_vulkan_image_description(lt2_pt.compose_into);

			if (cd && cd->width == frame->full_width && cd->height == frame->full_height)
				fuse_compose_ready = 1;
		}
	}
	use_fused_resolve = lt2_pt.fused_resolve_on && lt2_pt.unified_di_on && stripe_h >= rect_h &&
		(!rr || (fuse_rr_guides && fuse_compose_ready));
	use_half_resolve = half_res_buf && use_fused_resolve && (use_restir_gi || use_restir_spec);
	use_checker_di = (use_half_resolve || (use_fused_resolve && !use_restir_gi && !use_restir_spec)) &&
		lt2_pt.checker_di_on && lt2_pt.di_checker;
	use_quad_di = use_half_resolve && use_checker_di && lt2_pt.di_quad;

	if (!pt_wf_ensure_transient_buffers(frame, rect_w, rect_h, stripe_h, spp,
		use_checker_di, use_quad_di, number, generation, &layout))
		return 0;

	pt_wf_sun_vis_poll(frame, frame_history, stripe_h, rect_h, &sun_probe_this_frame);

	memset(&di, 0, sizeof(di));
	di.rr = rr;
	di.half_res_buf = half_res_buf;
	di.fuse_rr_guides = fuse_rr_guides;
	di.use_restir_gi = use_restir_gi;
	di.use_restir_spec = use_restir_spec;
	di.use_fused_resolve = use_fused_resolve;
	di.use_checker_di = use_checker_di;
	di.use_quad_di = use_quad_di;
	di.use_ray_sort = layout.use_ray_sort;
	di.use_lamp_bvh = layout.use_lamp_bvh;
	di.use_secondary = layout.use_secondary;
	di.use_ser_di_unified = layout.use_ser_di_unified;
	di.frame_history = frame_history;
	di.generation = generation;
	di.has_sun_early = xgpu_vulkan_lt2_lights_sun_count() > 0 && !xgpu_vulkan_lt2_sky_pvs_culled() &&
		!lt2_pt.sun_absent_this_frame;
	/* Wave 17A: Run single-pass fused zero-RT DI + 1.5 KB LDS spatial reuse + overlapped
	 * di_vis || bounce_raygen on ALL GPUs (NVIDIA DLSS-RR + AMD RDNA) to eliminate the
	 * intermediate WF_IMG_DI_RES_TEMP VRAM round-trip and 3-pass split overhead.
	 * Gated by HALO_PT_DI_FUSED (default ON = 1; 0 reverts to 3-pass split DI). */
	di.use_fused_decoupled_di = lt2_pt.di_fused_on && lt2_pt.unified_di_on && stripe_h >= rect_h && !lt2_pt.probe_xy &&
		(base->read[1] & 32) == 0;
	di.use_inline_di_vis = di.use_fused_decoupled_di && !di.use_ser_di_unified && use_fused_resolve &&
		!rr && pt_wf_amd_inline_di_vis_enabled();
	di.split_bounce = lt2_pt.unified_di_on && di.use_fused_decoupled_di;

	memset(&wf, 0, sizeof(wf));
	memcpy(wf.seed, base->seed, sizeof(wf.seed));
	memcpy(wf.full_corners, base->full_corners, sizeof(wf.full_corners));
	memcpy(wf.read, base->read, sizeof(wf.read));
	wf.seed[3] |= (rr ? 4u : 0u) | (di_history ? 8u : 0u) | (layout.use_secondary ? 16u : 0u) |
		(layout.use_sharc ? 32u : 0u) | (fuse_rr_guides ? 64u : 0u) | (layout.use_lamp_grid ? 128u : 0u) |
		(use_restir_gi ? 256u : 0u) | (gi_history ? 512u : 0u) |
		(use_restir_spec ? 1024u : 0u) | (spec_history ? 2048u : 0u) |
		(lt2_pt.light_cdf_on ? 4096u : 0u) | (layout.use_ray_sort ? 8192u : 0u) |
		(lt2_pt.rough_spec_fold_on ? 16384u : 0u) | (use_fused_resolve ? 262144u : 0u) |
		(lt2_pt.clean_guides_on ? 1048576u : 0u) | (use_half_resolve ? 2097152u : 0u) |
		(use_checker_di ? 4194304u : 0u) | 8388608u |
		(use_quad_di ? 16777216u : 0u) | (xgpu_vulkan_lt2_decal_light() ? PT_FLAG_DECAL_LIGHT : 0u);
	{
		struct xgpu_vulkan_capabilities tier_caps;
		int tier_override = pt_config_get()->integrated_tier;
		int integrated_tier;

		xgpu_vulkan_capabilities(&tier_caps);
		integrated_tier = tier_override >= 0 ? tier_override : !tier_caps.pt_recommended;
		if (integrated_tier)
			wf.seed[3] |= PT_FLAG_INTEGRATED_TIER;
	}
	if (fuse_rr_guides)
		wf.read[1] |= 16; /* LT2_READ_PT_RR */
	/* PT_IMG_LIGHT_NOW always uses the canonical contiguous layout:
	 * [0..W-1] diffuse irradiance and [W..2*W-1] specular radiance.
	 * Never emit PT_READ_FLAG_INTERLEAVED (pt_denoise, compose_pt.frag,
	 * lt2_light_read.glsl, and xgpu_spirv.c:rt_bounce_add all read contiguous coords). */
	di.use_half_mat = use_half_resolve && di.use_fused_decoupled_di && pt_wf_half_mat_ready();
	/* Wave 61A: Bind canonical 8 B/px previous-frame REBLUR_GUIDE (slot 89) for single-surface
	 * history across Stage 1A DI, Stage 4 half_resolve, and DLSS-RR compose_rr. */
	{
		struct xgpu_vulkan_image *guide_curr_prim = (frame->scale == 1)
			? xgpu_vulkan_lt2_primary_reblur_guide(frame->width, frame->height, frame->rectangle, number)
			: NULL;
		struct xgpu_vulkan_image *guide_prev = NULL;

		if (frame_history && frame->scale == 1)
		{
			guide_prev = xgpu_vulkan_lt2_primary_reblur_guide_prev(
				frame->width, frame->height, frame->rectangle, number);
			if (!guide_prev && !rr)
				guide_prev = pt_denoise_prev_guide(frame->width, frame->height, frame->rectangle, number);
			if (guide_prev && guide_prev == guide_curr_prim)
				guide_prev = NULL;
		}
		xgpu_vulkan_lt2_set_image(frame, PT_IMG_REBLUR_GUIDE_PREV, guide_prev);
		di.use_guide_prev = frame_history ? (guide_prev != NULL) : (guide_curr_prim != NULL || (!rr && pt_denoise_enabled()));
		di.use_half_reproj = half_res_buf && di.use_guide_prev;
	}
	{
		int adaptive_cfg = pt_config_get()->adaptive_rate;
		int use_ser_inline_raygen = layout.use_ser && rr && use_fused_resolve &&
			!use_restir_gi && !use_restir_spec &&
			(!use_checker_di || adaptive_cfg != 0) &&
			!use_quad_di && !half_res_buf &&
			!layout.use_ray_sort && !di.use_ser_di_unified && lt2_pt.unified_di_on &&
			(base->read[1] & 32) == 0 &&
			!lt2_pt.probe_xy && lt2_pt.samples == 0 && pt_wf_ser_inline_raygen_enabled();
		int use_ser_glass_cull = layout.use_ser && !layout.use_ray_sort &&
			xgpu_vulkan_rt_glass_trans_count() > 0u && pt_wf_ser_glass_cull_enabled();
		int adaptive_mode = 0;

		if ((wf.seed[3] & 1u) != 0u && (use_ser_inline_raygen ||
			(!use_restir_gi && !use_restir_spec && use_fused_resolve &&
			 !use_checker_di && !use_quad_di && !half_res_buf &&
			 !lt2_pt.probe_xy && lt2_pt.samples == 0)))
		{
			if (adaptive_cfg >= 0)
				adaptive_mode = adaptive_cfg;
			else if (use_ser_inline_raygen && use_checker_di)
				adaptive_mode = 2;
			else if (!use_ser_inline_raygen && (uint64_t)rect_w * (uint64_t)rect_h >= 800000u)
				adaptive_mode = 1;
		}

		wf.read[2] = layout.use_secondary ? lt2_pt.secondary_candidates : 4;
		wf.read[3] = (!layout.use_secondary ? 0 : layout.sec_budget ? 4 :
			((layout.sec_history ? 2 : 0) | (lt2_pt.secondary_mode == PT_SECONDARY_GUIDED))) |
			(lt2_pt.restir_pt_on ? WF_READ_FLAG_RESTIR_PT : 0) |
			(di.use_ser_di_unified ? WF_READ_FLAG_SER_DI_UNIFIED : 0) |
			((lt2_pt.stats_on && !lt2_pt.probe_xy) ? WF_READ_FLAG_PT_STATS : 0) |
			(di.use_half_mat ? WF_READ_FLAG_HALF_MAT : 0) |
			(use_ser_inline_raygen ? WF_READ_FLAG_SER_INLINE_RAYGEN : 0) |
			(use_ser_glass_cull ? WF_READ_FLAG_SER_GLASS_CULL : 0) |
			(adaptive_mode >= 1 ? WF_READ_FLAG_ADAPTIVE_BOUNCE : 0) |
			(adaptive_mode >= 2 ? WF_READ_FLAG_ADAPTIVE_QUAD : 0);
	}

	pt_wf_di_init_writes(&di);

	writes_bounce[0] = LT2_WRITES_BUFFER(PT_WF_SLOT_COUNTS);
	writes_bounce[1] = LT2_WRITES_BUFFER(PT_WF_SLOT_PIXEL_MAP);
	writes_bounce[2] = LT2_WRITES_BUFFER(PT_WF_SLOT_RAYS);
	bounce_wc = 3;
	if (use_restir_gi)
		writes_bounce[bounce_wc++] = PT_WF_IMG_GI_RES_POS_CURR;
	if (use_restir_spec)
		writes_bounce[bounce_wc++] = PT_WF_IMG_SPEC_RES_POS_CURR;

	writes_trace[0] = LT2_WRITES_BUFFER(PT_WF_SLOT_COUNTS);
	writes_trace[1] = LT2_WRITES_BUFFER(PT_WF_SLOT_HITS);
	writes_trace[2] = LT2_WRITES_BUFFER(PT_WF_SLOT_MODEL_META);
	writes_trace[3] = LT2_WRITES_BUFFER(PT_WF_SLOT_RESULTS);
	if (use_restir_gi)
		writes_trace[trace_wc++] = PT_WF_IMG_GI_RES_POS_CURR;
	if (use_restir_spec)
	{
		writes_trace[trace_wc++] = PT_WF_IMG_SPEC_RES_POS_CURR;
		writes_trace[trace_wc++] = PT_WF_IMG_SPEC_RES_RAD_CURR;
	}

	if (layout.use_lamp_grid && !layout.use_lamp_bvh && !pt_wf_di_update_lamp_grid(frame, &wf))
	{
		xgpu_vulkan_lt2_set_image(frame, PT_IMG_REBLUR_GUIDE_PREV, NULL);
		return 0;
	}
	if (layout.use_sharc && !pt_wf_sharc_prepare(frame, generation))
	{
		xgpu_vulkan_lt2_set_image(frame, PT_IMG_REBLUR_GUIDE_PREV, NULL);
		return 0;
	}

	pt_wf_di_prepare_regir(frame, &di, &wf);

	/* Do NOT overlap volumetric air with Wavefront PT (both hammer RT Cores + TLAS L2):
	 * air runs either via 1-frame reprojected DLSS-RR async compute (overlapped with Tensor
	 * Cores) or inline right before lt2_pt_wf_reuse.comp. */
	if (!pt_wf_di_dispatch_stage1a(frame, &di, groups, rect_w, rect_h, layout.hits_cap, &wf))
	{
		xgpu_vulkan_lt2_set_image(frame, PT_IMG_REBLUR_GUIDE_PREV, NULL);
		return 0;
	}

	/* Acquire Phase 1 transient scratch targets ONCE per frame before stripe 0 writes them. */
	{
		uint32_t phase1_ids[2];
		uint32_t phase1_n = 0u;

		phase1_ids[phase1_n++] = PT_TRANSIENT_WF_PRIM_RAD;
		if (di.use_half_mat)
			phase1_ids[phase1_n++] = PT_TRANSIENT_WF_HALF_MAT;
		pt_transient_pool_acquire_many(frame, phase1_ids, phase1_n);
	}

	for (y0 = (uint32_t)frame->rectangle[1]; y0 < (uint32_t)frame->rectangle[3]; y0 += stripe_h)
	{
		uint32_t y1 = y0 + stripe_h;
		uint32_t raygen_groups[3], combine_groups[3];

		if (y1 > (uint32_t)frame->rectangle[3])
			y1 = (uint32_t)frame->rectangle[3];
		raygen_groups[0] = use_checker_di ? (((rect_w + 1u) / 2u + 7u) / 8u) : groups[0];
		raygen_groups[1] = use_quad_di ? (((y1 - y0 + 1u) / 2u + 7u) / 8u) : ((y1 - y0 + 7u) / 8u);
		raygen_groups[2] = 1u;
		combine_groups[0] = (rect_w + 15u) / 16u;
		combine_groups[1] = (y1 - y0 + 7u) / 8u;
		combine_groups[2] = 1u;
		wf.wf[0] = y0;
		wf.wf[1] = y1;
		wf.wf[2] = layout.max_rays;
		if (!pt_wf_dispatch_bounce_stripe(frame, &di, &layout, y0, y1, raygen_groups, combine_groups,
			writes_bounce, bounce_wc, writes_trace, trace_wc, &wf))
		{
			xgpu_vulkan_lt2_set_image(frame, PT_IMG_REBLUR_GUIDE_PREV, NULL);
			return 0;
		}
	}
	if (sun_probe_this_frame && !lt2_pt.sun_absent_this_frame)
		pt_wf_sun_vis_capture(frame);
	if (lt2_pt.stats_on && !lt2_pt.probe_xy)
		pt_wf_stats_poll_and_capture(frame);

	if (use_restir_gi || use_restir_spec || use_fused_resolve)
	{
		if (!pt_wf_dispatch_resolve(frame, &di, &layout, groups, rect_w, rect_h,
			fuse_compose_ready, use_half_resolve, air_kicked, &wf))
		{
			xgpu_vulkan_lt2_set_image(frame, PT_IMG_REBLUR_GUIDE_PREV, NULL);
			return 0;
		}
	}
	else
	{
		lt2_pt.gi_valid = 0;
		lt2_pt.spec_valid = 0;
	}
	xgpu_vulkan_lt2_set_image(frame, PT_IMG_REBLUR_GUIDE_PREV, NULL);
	if (lt2_pt.probe_xy)
		pt_wf_probe_read(frame);
	lt2_pt.sharc_async_pending = 0;
	if (layout.use_sharc && !pt_wf_sharc_resolve(frame, rr, air_kicked))
		return 0;

	lt2_pt.di_parity = curr_idx;
	lt2_pt.di_valid = 1;
	lt2_pt.wf_ran_this_frame = 1;
	pt_wf_di_finish_regir_vis(&di);
	pt_wf_di_remember(frame, number, generation);
	if (layout.use_secondary)
	{
		if (!layout.sec_budget)
		{
			struct xgpu_vulkan_buffer *previous = lt2_pt.secondary_read;

			lt2_pt.secondary_read = lt2_pt.secondary_write;
			lt2_pt.secondary_write = previous;
		}
		lt2_pt.feedback_valid = 1;
		pt_wf_feedback_remember(frame, number, generation);
	}
	if (fuse_rr_guides)
	{
		struct xgpu_vulkan_dlss_pt_frame guides = { 0 };

		guides.normal_roughness = lt2_pt.rr_guides[0];
		guides.diffuse_albedo = lt2_pt.rr_guides[1];
		guides.specular_albedo = lt2_pt.rr_guides[2];
		guides.hit_distance = lt2_pt.rr_guides[3];
		guides.linear_depth = lt2_pt.rr_depth;
		guides.pre_transp = lt2_pt.composed_in_lt2 ? lt2_pt.rr_pre_transp : NULL;
		guides.linear_output = 2;
		memcpy(guides.camera, frame->pass->camera, sizeof(guides.camera));
		memcpy(guides.rectangle, frame->full_rectangle, sizeof(guides.rectangle));
		guides.reset = frame->cut;
		xgpu_vulkan_dlss_pt_frame(&guides);
		lt2_pt.rr_guides_ready_this_frame = 1;
		if (rr_guides_done)
			*rr_guides_done = 1;
	}
	if (!lt2_pt.wavefront_logged)
	{
		uint64_t wf_bytes = lt2_core_wf_queue_bytes(lt2_pt.wf_stripe_pixels, lt2_pt.wf_stripe_rays, layout.use_ray_sort) +
			(lt2_pt.wf_stripe_hits > lt2_pt.wf_stripe_rays ?
				(uint64_t)(lt2_pt.wf_stripe_hits - lt2_pt.wf_stripe_rays) * PT_WF_HIT_BYTES : 0u);
		host_logf(HOST_LOG_INFO, "vulkan: PT wavefront pipeline active (%s%s%s%s + %s%u-row%s, %.1f MiB queues, %s, %s%s%s%s%s)",
			di.use_inline_di_vis ? "Fused ReSTIR DI (inline vis)" :
			(di.use_fused_decoupled_di ? "Fused ReSTIR DI" : "Unified ReSTIR DI"),
			use_restir_gi ? " + ReSTIR GI" : "", use_restir_spec ? " + ReSTIR Glossy" : "",
			(lt2_pt.restir_pt_on && (use_restir_gi || use_restir_spec)) ? " [ReSTIR PT]" : "",
			stripe_h >= rect_h ? "single full-frame " : "", stripe_h,
			stripe_h >= rect_h ? " stripe" : " stripes",
			(double)wf_bytes / (1024.0 * 1024.0), layout.use_ray_sort ? "128-bin ray sort" : "8 ray buckets",
			rr ? "RR" : "local resolve", layout.use_secondary ? ", secondary guided" : "",
			(di.use_regir && lt2_pt.secondary_regir_on) ? ", Sec-ReGIR" : "", layout.use_sharc ? ", SHaRC" : "",
			layout.use_ser ? ((wf.read[3] & WF_READ_FLAG_SER_INLINE_RAYGEN) ? ", SER inline-rgen" : ", SER queue-rgen") : "");
		lt2_pt.wavefront_logged = 1;
	}
	return 1;
}
