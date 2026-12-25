/*
PT_WF_RESOURCES.C

Wavefront PT Persistent & Transient Resources, Continuity & Readbacks:
  - Model reflection cube roughness measurement (pt_wf_model_cubes)
  - Temporal continuity tracking for secondary feedback and ReSTIR DI/GI/Glossy
    (pt_wf_feedback_*, pt_wf_frame_continues, pt_wf_di_*)
  - Wavefront persistent image allocation & half-res/checker/quad/RR target wiring
    (pt_wf_use_half_res_buf, pt_wf_ensure_images, wf_half_mat)
  - Transient wavefront scratch SSBO arena sizing & hot lamp packing
    (xgpu_vulkan_lt2_reflect_wf_slots, pt_wf_ensure_hot_lamps,
    pt_wf_ensure_transient_buffers)
  - Non-blocking stats, debug probe & sun-visibility ring readbacks
    (pt_wf_copy_range, pt_wf_stats_poll_and_capture, pt_wf_probe_read,
    pt_wf_sun_vis_poll, pt_wf_sun_vis_capture)
*/

#include "pt_wf_internal.h"
#include "pt_config.h"
#include "pt_denoise.h"
#include "pt_transient_pool.h"
#include "xgpu_vulkan_dlss.h"
#include "xgpu_vulkan_loading.h"
#include "xgpu_vulkan_lt2_primary.h"
#include "xgpu_vulkan_rt.h"
#include "host.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Wave 74C: Frame-local wavefront mode flags cached by pt_wf_ensure_images() for
 * pt_wf_ensure_transient_buffers(), plus actual allocated slot capacity of
 * wf_model_meta / wf_results (which remain sized to scratch_rays even when SER
 * inline raygen compacts wf_rays down to reflect_wf_min_slots). */
static int pt_wf_last_rr;
static int pt_wf_last_fuse_rr;
static int pt_wf_last_use_gi;
static int pt_wf_last_use_spec;
static int pt_wf_last_half_res;
static uint32_t pt_wf_results_cap;

static int pt_wf_res_ser_inline_raygen_enabled(void)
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

static int pt_wf_fuse_compose_ready(const struct xgpu_vulkan_lt2_frame *frame)
{
	const struct pt_config *cfg = pt_config_get();

	if (cfg->fused_compose && lt2_pt.compose_into && xgpu_vulkan_image_storage(lt2_pt.compose_into) &&
		frame->scale == 1 && !cfg->highlight_view)
	{
		const struct xgpu_vulkan_image_description *cd = xgpu_vulkan_image_description(lt2_pt.compose_into);

		if (cd && cd->width == frame->full_width && cd->height == frame->full_height)
			return 1;
	}
	return 0;
}

/* The model shaders give reflecting guns and scenery a mirror lookup into a
painted cube. Measure each cube's angular blur once when its image arrives,
independently of the lightmap bake. The path evaluates the actual scene with
this roughness at both primary and indirect hits. */
int pt_wf_model_cubes(struct xgpu_vulkan_lt2_frame *frame)
{
	const int buffer = LT2_BUFFER_OWN_REFLECT + 1;
	int written = LT2_WRITES_BUFFER(buffer);
	const uint32_t groups[3] = { 1, 1, 1 };
	uint32_t slot;

	if (!lt2_pt.cube_roughness)
	{
		lt2_pt.cube_roughness = xgpu_vulkan_lt2_buffer(2u * XGPU_WORLD_RT_TEXTURES * sizeof(uint32_t));
		if (!lt2_pt.cube_roughness)
			return 0;
		xgpu_vulkan_lt2_set_buffer(frame, buffer, lt2_pt.cube_roughness);
		xgpu_vulkan_lt2_fill(frame, buffer, 0, 2u * XGPU_WORLD_RT_TEXTURES * sizeof(uint32_t), 0);
		xgpu_vulkan_pt_cubes_set(lt2_pt.cube_roughness);
	}
	xgpu_vulkan_lt2_set_buffer(frame, buffer, lt2_pt.cube_roughness);
	for (slot = 1; slot < XGPU_WORLD_RT_TEXTURES; slot++)
	{
		uint64_t version = xgpu_vulkan_rt_cube_version(slot);
		uint32_t cube[4] = { slot, 1, 0, 0 };

		if (version == lt2_pt.cube_version[slot])
			continue;
		if (!version)
		{
			xgpu_vulkan_lt2_fill(frame, buffer, slot * sizeof(uint32_t), sizeof(uint32_t), 0);
			xgpu_vulkan_lt2_fill(frame, buffer, (XGPU_WORLD_RT_TEXTURES + slot) * sizeof(uint32_t), sizeof(uint32_t), 0);
		}
		else if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_reflect_cube_mean.comp", groups, cube, sizeof(cube), &written, 1))
			return 0;
		lt2_pt.cube_version[slot] = version;
	}
	return 1;
}

int pt_wf_feedback_continues(const struct xgpu_vulkan_lt2_frame *frame, uint64_t number, uint64_t generation)
{
	return lt2_pt.feedback_valid && generation && generation == lt2_pt.feedback_generation && !frame->cut &&
		number == lt2_pt.feedback_frame + 1 && lt2_pt.feedback_width == frame->full_width &&
		lt2_pt.feedback_height == frame->full_height && lt2_pt.feedback_scale == frame->scale &&
		!memcmp(lt2_pt.feedback_corners, frame->pass->corners, sizeof(lt2_pt.feedback_corners)) &&
		!memcmp(lt2_pt.feedback_corners, frame->pass->previous_corners, sizeof(lt2_pt.feedback_corners)) &&
		!memcmp(lt2_pt.feedback_camera, frame->pass->previous, sizeof(lt2_pt.feedback_camera));
}

void pt_wf_feedback_remember(const struct xgpu_vulkan_lt2_frame *frame, uint64_t number, uint64_t generation)
{
	lt2_pt.feedback_frame = number;
	lt2_pt.feedback_generation = generation;
	lt2_pt.feedback_width = frame->full_width;
	lt2_pt.feedback_height = frame->full_height;
	lt2_pt.feedback_scale = frame->scale;
	memcpy(lt2_pt.feedback_corners, frame->pass->corners, sizeof(lt2_pt.feedback_corners));
	memcpy(lt2_pt.feedback_camera, frame->pass->camera, sizeof(lt2_pt.feedback_camera));
}

int pt_wf_frame_continues(const struct xgpu_vulkan_lt2_frame *frame, uint64_t number)
{
	return lt2_pt.di_valid && !frame->cut && number == lt2_pt.di_frame + 1 && lt2_pt.di_width == frame->full_width &&
		lt2_pt.di_height == frame->full_height && lt2_pt.di_scale == frame->scale &&
		!memcmp(lt2_pt.di_corners, frame->pass->corners, sizeof(lt2_pt.di_corners)) &&
		!memcmp(lt2_pt.di_corners, frame->pass->previous_corners, sizeof(lt2_pt.di_corners)) &&
		!memcmp(lt2_pt.di_camera, frame->pass->previous, sizeof(lt2_pt.di_camera));
}

int pt_wf_di_continues(const struct xgpu_vulkan_lt2_frame *frame, uint64_t number, uint64_t generation)
{
	return pt_wf_frame_continues(frame, number) && generation == lt2_pt.di_generation;
}

void pt_wf_di_remember(const struct xgpu_vulkan_lt2_frame *frame, uint64_t number, uint64_t generation)
{
	lt2_pt.di_frame = number;
	lt2_pt.di_generation = generation;
	lt2_pt.di_width = frame->full_width;
	lt2_pt.di_height = frame->full_height;
	lt2_pt.di_scale = frame->scale;
	memcpy(lt2_pt.di_corners, frame->pass->corners, sizeof(lt2_pt.di_corners));
	memcpy(lt2_pt.di_camera, frame->pass->camera, sizeof(lt2_pt.di_camera));
}

int pt_wf_use_half_res_buf(const struct xgpu_vulkan_lt2_frame *frame, int rr)
{
	uint32_t rect_w, rect_h, spp, stripe_h;

	if (rr || !lt2_pt.fused_resolve_on || !lt2_pt.unified_di_on || lt2_photo_mode.active || lt2_pt.reference ||
		frame->scale != 1 || lt2_pt.probe_xy || (!lt2_pt.restir_gi_on && !lt2_pt.restir_spec_on))
		return 0;
	rect_w = (uint32_t)(frame->rectangle[2] - frame->rectangle[0]);
	rect_h = (uint32_t)(frame->rectangle[3] - frame->rectangle[1]);
	if (!rect_w || !rect_h)
		return 0;
	spp = lt2_pt.samples ? (uint32_t)lt2_pt.samples : (lt2_pt.restir_spec_on ? 2u : 3u);
	stripe_h = lt2_core_wf_stripe_height(rect_w, rect_h, spp, lt2_pt.ray_sort_on,
		lt2_pt.wf_stripe_explicit ? lt2_pt.wf_stripe_rows : 0u, lt2_state.max_storage_buffer_range, lt2_state.local_vram);
	return stripe_h >= rect_h;
}

/* Wave 40A: Compact half-res material image (RG32_UINT, 8 B/px = 4.15 MB @ 1080p vs
 * 33.18 MB full-res WF_IMG_PT_MAT: 8x footprint shrink for L2/MALL-resident half_resolve). */
int pt_wf_half_mat_ready(void)
{
	struct xgpu_vulkan_image *half_mat = pt_transient_pool_get_image(PT_TRANSIENT_WF_HALF_MAT);

	return half_mat && xgpu_vulkan_image_storage(half_mat);
}

/* Ensure and bind all persistent wavefront PT images. Idempotent when called early in lt2_draw()
 * before the first compute dispatch opens lt2_section(), eliminating mid-frame section reopens. */
int pt_wf_ensure_images(struct xgpu_vulkan_lt2_frame *frame, int rr,
	int *out_fuse_rr, int *out_use_gi, int *out_use_spec, int *out_half_res)
{
	const int img_res_prev = LT2_IMAGE_OWN_DIRECT + 0;
	const int img_res_curr = LT2_IMAGE_OWN_DIRECT + 1;
	const int img_surf_prev = LT2_IMAGE_OWN_DIRECT + 2;
	const int img_surf_curr = LT2_IMAGE_OWN_DIRECT + 3;
	const int img_pt_mat = LT2_IMAGE_OWN_DIRECT + 4;
	const int img_prim_rad = LT2_IMAGE_OWN_DIRECT + 5;
	const int img_pre_transp = LT2_IMAGE_OWN_DIRECT + 6;
	const int img_res_temp = LT2_IMAGE_OWN_DIRECT + 7;
	const int img_half_reproj = LT2_IMAGE_OWN_MOVERS + 0;
	const int img_half_surf_curr = LT2_IMAGE_OWN_MOVERS + 1;
	const int img_gi_res_pos_prev = LT2_IMAGE_OWN_MOVERS + 2;
	const int img_indirect_half = LT2_IMAGE_OWN_MOVERS + 3;
	const int img_gi_res_pos_curr = LT2_IMAGE_OWN_MOVERS + 4;
	const int img_spec_res_pos_prev = LT2_IMAGE_OWN_STILL + 4;
	const int img_spec_res_rad_prev = LT2_IMAGE_OWN_STILL + 5;
	const int img_spec_res_pos_curr = LT2_IMAGE_OWN_STILL + 6;
	const int img_spec_res_rad_curr = LT2_IMAGE_OWN_STILL + 7;
	int prev_idx = lt2_pt.di_parity, curr_idx = lt2_pt.di_parity ^ 1;
	int half_res = pt_wf_use_half_res_buf(frame, rr);
	struct xgpu_vulkan_capabilities caps;
	int rr_checker_di, checker_di, quad_di;
	uint32_t res_w, res_h, di_w, di_h;
	uint32_t half_w, half_h, rect_w, rect_h, spp_est, stripe_h_est;
	uint8_t di_res_fmt = XGPU_VULKAN_FORMAT_RG32_UINT;
	uint64_t frame_number = xgpu_vulkan_frame_number();
	struct xgpu_vulkan_image *guide_curr = NULL, *guide_prev = NULL;
	int need_gbuf_storage, want_gi, want_spec, stripe_full, need_di_res_temp;
	int fuse_compose_ready, single_surf_ok;
	int fuse_rr = 0, use_gi = 0, use_spec = 0, k;

	xgpu_vulkan_capabilities(&caps);
	/* Native 4K DLSS-RR decoupled Checker DI: auto-enabled at >= 4M px when adaptive_rate != 0
	 * (strict 1.00-spp reference via HALO_PT_ADAPTIVE_RATE=0 or HALO_PT_RR_CHECKER_DI=0 keeps
	 * full-res DI). Bounce SER stays full-resolution for 100% sharp specular, 1P weapons, moving
	 * objects, foliage, edges, and disocclusions, while static diffuse GI runs adaptive 0.25 spp. */
	{
		int adaptive_cfg = pt_config_get()->adaptive_rate;
		int native_4k_auto_chk = (uint64_t)frame->width * (uint64_t)frame->height >= 4000000ull &&
			adaptive_cfg != 0 && lt2_pt.samples == 0;
		int compose_rr_path = rr || (!half_res && !lt2_pt.restir_gi_on && !lt2_pt.restir_spec_on);

		rr_checker_di = compose_rr_path && lt2_pt.fused_resolve_on && lt2_pt.unified_di_on && lt2_pt.checker_di_on &&
			!lt2_photo_mode.active && !lt2_pt.reference && frame->scale == 1 && !lt2_pt.probe_xy &&
			xgpu_vulkan_lt2_pt_native_gbuffer() &&
			(lt2_pt.rr_checker_di_on > 0 ||
			 (lt2_pt.rr_checker_di_on < 0 && (!caps.pt_recommended || (rr && native_4k_auto_chk))));
	}
	checker_di = (half_res || rr_checker_di) && lt2_pt.checker_di_on;
	quad_di = half_res && checker_di && !lt2_photo_mode.active && xgpu_vulkan_lt2_pt_native_gbuffer() &&
		(lt2_pt.quad_di_on > 0 || (lt2_pt.quad_di_on < 0 && !caps.pt_recommended));
	res_w = half_res ? (frame->width + 1u) / 2u : frame->width;
	res_h = half_res ? (frame->height + 1u) / 2u : frame->height;
	di_w = (checker_di || quad_di) ? (frame->width + 1u) / 2u : frame->width;
	di_h = quad_di ? (frame->height + 1u) / 2u : frame->height;

	if (lt2_pt.di_half_res != half_res)
	{
		lt2_pt.gi_valid = 0;
		lt2_pt.spec_valid = 0;
		lt2_pt.di_half_res = half_res;
	}
	if (lt2_pt.di_checker != checker_di || lt2_pt.di_quad != quad_di)
	{
		lt2_pt.di_valid = 0;
		lt2_pt.di_checker = checker_di;
		lt2_pt.di_quad = quad_di;
	}

	half_w = (frame->width + 1u) / 2u;
	half_h = (frame->height + 1u) / 2u;
	need_gbuf_storage = xgpu_vulkan_lt2_rain_active() || xgpu_vulkan_lt2_primary_mode() > 0;
	want_gi = lt2_pt.restir_gi_on && (!rr || lt2_pt.restir_gi_explicit || lt2_pt.restir_pt_explicit);
	want_spec = lt2_pt.restir_spec_on && (!rr || lt2_pt.restir_spec_explicit || lt2_pt.restir_pt_explicit);
	rect_w = frame->rectangle[2] > frame->rectangle[0] ? (uint32_t)(frame->rectangle[2] - frame->rectangle[0]) : 0u;
	rect_h = frame->rectangle[3] > frame->rectangle[1] ? (uint32_t)(frame->rectangle[3] - frame->rectangle[1]) : 0u;
	spp_est = lt2_pt.samples ? (uint32_t)lt2_pt.samples : ((rr || want_spec) ? 2u : 3u);
	stripe_h_est = (rect_w && rect_h) ? lt2_core_wf_stripe_height(rect_w, rect_h, spp_est, lt2_pt.ray_sort_on,
		lt2_pt.wf_stripe_explicit ? lt2_pt.wf_stripe_rows : 0u, lt2_state.max_storage_buffer_range, lt2_state.local_vram) : 0u;
	stripe_full = rect_h > 0u && stripe_h_est >= rect_h;
	need_di_res_temp = !(lt2_pt.di_fused_on && lt2_pt.unified_di_on && !lt2_pt.probe_xy && stripe_full);
	fuse_compose_ready = pt_wf_fuse_compose_ready(frame);
	if (frame->scale == 1)
	{
		guide_curr = xgpu_vulkan_lt2_primary_reblur_guide(frame->width, frame->height, frame->rectangle, frame_number);
		if (!frame->cut)
		{
			guide_prev = xgpu_vulkan_lt2_primary_reblur_guide_prev(frame->width, frame->height, frame->rectangle, frame_number);
			if (guide_prev && guide_prev == guide_curr)
				guide_prev = NULL;
		}
	}
	if (rr && frame->scale == 1)
	{
		static const int rr_slots[3] = {
			LT2_IMAGE_PT_RR_NORMAL, LT2_IMAGE_PT_RR_DIFFUSE,
			LT2_IMAGE_PT_RR_SPECULAR
		};
		int ok = 1;

		for (k = 0; k < 3; ++k)
		{
			/* Wave 70: RR_DIFFUSE and RR_SPECULAR store [0,1] albedos -> RGBA8 halves VRAM
			 * (-63 MiB @ 4K) and saves 16-20 B/px bandwidth across di_unified, rr_transfer, and NGX.
			 * When clean_guides_on is active and FULL_DIFFUSE_ALBEDO is already a full-res RGBA8
			 * storage+target image, alias RR_DIFFUSE directly to FULL_DIFFUSE_ALBEDO (-33 MiB VRAM,
			 * -33.2 MB/frame DRAM write in VisBuf shade & blood). */
			uint8_t rr_fmt = (k == 0) ? XGPU_VULKAN_FORMAT_RGBA16F : XGPU_VULKAN_FORMAT_RGBA8;

			if (k == 1)
			{
				struct lt2_internal *in = (struct lt2_internal *)frame->internal;
				struct xgpu_vulkan_image *alb_alias = (lt2_pt.clean_guides_on && in)
					? in->images[LT2_IMAGE_FULL_DIFFUSE_ALBEDO] : NULL;
				const struct xgpu_vulkan_image_description *ad = alb_alias
					? xgpu_vulkan_image_description(alb_alias) : NULL;

				if (ad && ad->format == XGPU_VULKAN_FORMAT_RGBA8 &&
					ad->width == frame->full_width && ad->height == frame->full_height &&
					(ad->usage & XGPU_VULKAN_USAGE_TARGET) != 0 && xgpu_vulkan_image_storage(alb_alias))
				{
					lt2_pt.rr_guides[1] = alb_alias;
					lt2_pt.rr_diffuse_aliased = 1;
				}
				else
				{
					lt2_pt.rr_diffuse_owned = lt2_core_rr_target_image(lt2_pt.rr_diffuse_owned, rr_fmt,
						frame->full_width, frame->full_height);
					lt2_pt.rr_guides[1] = lt2_pt.rr_diffuse_owned;
					lt2_pt.rr_diffuse_aliased = 0;
				}
			}
			else
			{
				lt2_pt.rr_guides[k] = (k == 2) ?
					lt2_core_rr_target_image(lt2_pt.rr_guides[k], rr_fmt, frame->full_width, frame->full_height) :
					xgpu_vulkan_lt2_image(lt2_pt.rr_guides[k], rr_fmt, frame->full_width, frame->full_height);
			}
			if (!lt2_pt.rr_guides[k] || !xgpu_vulkan_image_storage(lt2_pt.rr_guides[k]))
			{
				ok = 0;
				break;
			}
			xgpu_vulkan_lt2_set_image(frame, rr_slots[k], lt2_pt.rr_guides[k]);
		}
		for (k = 0; ok && k < 2; ++k)
		{
			lt2_pt.rr_distance[k] = xgpu_vulkan_lt2_image(lt2_pt.rr_distance[k], XGPU_VULKAN_FORMAT_R16F,
				frame->full_width, frame->full_height);
			if (!lt2_pt.rr_distance[k] || !xgpu_vulkan_image_storage(lt2_pt.rr_distance[k]))
				ok = 0;
		}
		if (ok)
		{
			lt2_pt.rr_depth = xgpu_vulkan_lt2_image(lt2_pt.rr_depth, XGPU_VULKAN_FORMAT_R32F,
				frame->full_width, frame->full_height);
			if (!lt2_pt.rr_depth || !xgpu_vulkan_image_storage(lt2_pt.rr_depth))
				ok = 0;
		}
		if (ok)
		{
			lt2_pt.rr_guides[3] = lt2_pt.rr_distance[curr_idx];
			xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_PT_RR_DISTANCE, lt2_pt.rr_distance[curr_idx]);
			xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_PT_RR_DEPTH, lt2_pt.rr_depth);
		}
		fuse_rr = ok;
	}

	/* Wave 74C: In Pure PT Mode 2 when canonical 8 B/px REBLUR_GUIDE is emitted and every
	 * active shader reads REBLUR_GUIDE_PREV (DI, half_resolve, compose_rr, reblur_temporal,
	 * and air_mark via LT2_IMAGE_PREVIOUS_INPUTS), di_surf[prev_idx] has ZERO readers.
	 * On a continuous non-cut transition frame where guide_prev is not yet populated, keep
	 * both di_surf slots for 1 frame so temporal history falls back seamlessly. */
	single_surf_ok = guide_curr != NULL &&
		(!pt_wf_frame_continues(frame, frame_number) || guide_prev != NULL) &&
		lt2_pt.fused_resolve_on && lt2_pt.unified_di_on && !lt2_pt.probe_xy && stripe_full &&
		(rr ? (fuse_rr && fuse_compose_ready && !want_gi && !want_spec) :
			(pt_denoise_enabled() && (!half_res || lt2_pt.di_fused_on)));

	for (k = 0; k < 2; k++)
	{
		lt2_pt.di_res[k] = xgpu_vulkan_lt2_image(lt2_pt.di_res[k], di_res_fmt, di_w, di_h);
		if (!lt2_pt.di_res[k] || !xgpu_vulkan_image_storage(lt2_pt.di_res[k]))
			return 0;
	}
	if (single_surf_ok)
	{
		if (!lt2_pt.di_surf[curr_idx] && lt2_pt.di_surf[prev_idx])
		{
			lt2_pt.di_surf[curr_idx] = lt2_pt.di_surf[prev_idx];
			lt2_pt.di_surf[prev_idx] = NULL;
		}
		else if (lt2_pt.di_surf[curr_idx] && lt2_pt.di_surf[prev_idx])
		{
			xgpu_vulkan_lt2_image_free(lt2_pt.di_surf[prev_idx]);
			lt2_pt.di_surf[prev_idx] = NULL;
		}
		lt2_pt.di_surf[curr_idx] = lt2_core_pt_gbuf_image(lt2_pt.di_surf[curr_idx], frame->width, frame->height, 1, need_gbuf_storage);
		if (!lt2_pt.di_surf[curr_idx] || (need_gbuf_storage && !xgpu_vulkan_image_storage(lt2_pt.di_surf[curr_idx])))
			return 0;
	}
	else
	{
		for (k = 0; k < 2; k++)
		{
			lt2_pt.di_surf[k] = lt2_core_pt_gbuf_image(lt2_pt.di_surf[k], frame->width, frame->height, 1, need_gbuf_storage);
			if (!lt2_pt.di_surf[k] || (need_gbuf_storage && !xgpu_vulkan_image_storage(lt2_pt.di_surf[k])))
				return 0;
		}
	}
	if (half_res)
	{
		/* Wave 61A: half_surf[0] is the single non-ping-ponged current half-res surface
		 * (HALF_SURF_PREV deleted); half_surf[1] holds self-contained 8 B/anchor RG32_UINT
		 * WF_IMG_HALF_REPROJ (2x smaller than deleted 16 B/anchor HALF_SURF_PREV and carries
		 * prev_depth_f16 + prev_face_oct16 so wf_half_resolve reads zero full-res REBLUR_GUIDE_PREV). */
		lt2_pt.half_surf[0] = xgpu_vulkan_lt2_image(lt2_pt.half_surf[0], XGPU_VULKAN_FORMAT_RGBA32_UINT, half_w, half_h);
		lt2_pt.half_surf[1] = xgpu_vulkan_lt2_image(lt2_pt.half_surf[1], XGPU_VULKAN_FORMAT_RG32_UINT, half_w, half_h);
		if (!lt2_pt.half_surf[0] || !xgpu_vulkan_image_storage(lt2_pt.half_surf[0]) ||
			!lt2_pt.half_surf[1] || !xgpu_vulkan_image_storage(lt2_pt.half_surf[1]))
			return 0;
	}
	lt2_pt.wf_mat = lt2_core_pt_gbuf_image(lt2_pt.wf_mat, frame->width, frame->height, 0, need_gbuf_storage);
	if (!lt2_pt.wf_mat || (need_gbuf_storage && !xgpu_vulkan_image_storage(lt2_pt.wf_mat)))
		return 0;
	xgpu_vulkan_lt2_set_image(frame, img_res_prev, lt2_pt.di_res[prev_idx]);
	xgpu_vulkan_lt2_set_image(frame, img_res_curr, lt2_pt.di_res[curr_idx]);
	xgpu_vulkan_lt2_set_image(frame, img_surf_prev, single_surf_ok ? NULL : lt2_pt.di_surf[prev_idx]);
	xgpu_vulkan_lt2_set_image(frame, img_surf_curr, lt2_pt.di_surf[curr_idx]);
	/* Wave 74C: Bind canonical 8 B/px REBLUR_GUIDE_PREV to LT2_IMAGE_PREVIOUS_INPUTS so both
	 * inline and Window-2 async lt2_lights_air_mark.comp read 8 B/px instead of 16 B/px. */
	if (frame->scale == 1)
		xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_PREVIOUS_INPUTS,
			guide_prev ? guide_prev : ((!frame->cut && !single_surf_ok) ? lt2_pt.di_surf[prev_idx] : NULL));
	xgpu_vulkan_lt2_set_image(frame, img_half_reproj, half_res ? lt2_pt.half_surf[1] : NULL);
	xgpu_vulkan_lt2_set_image(frame, img_half_surf_curr, half_res ? lt2_pt.half_surf[0] : NULL);
	xgpu_vulkan_lt2_set_image(frame, img_pt_mat, lt2_pt.wf_mat);

	/* Wave 46A / 74C: Reserve ALL active transient scratch images (wavefront + ReBLUR A-Trous)
	 * up front so pt_transient_pool_realise() builds ONE unified physical alias heap at the
	 * start of the frame and never rebuilds mid-frame while live descriptors reference it.
	 *   - DI_RES_TEMP:      [0, 1] (Stage 1A -> Stage 1B di_shade; omitted when di_fused_on runs)
	 *   - WF_PRIM_RAD:      [1, 2] (di_shade/di_fused -> resolve / reblur_temporal; dead before A-Trous)
	 *   - WF_HALF_MAT:      [1, 2] (di_fused -> bounce_raygen & half_resolve; dead before A-Trous)
	 *   - WF_INDIRECT_HALF: [2, 2] (half_resolve -> reblur_temporal; aliases DI_RES_TEMP & A-Trous)
	 *   - RR_PRE_TRANSP:    [2, 4] (resolve_rr reads wf_prim_rad & writes rr_pre_transp -> DLSS-RR;
	 *                               never aliases wf_prim_rad, aliases DI_RES_TEMP cleanly) */
	if (need_di_res_temp)
		pt_transient_pool_reserve(PT_TRANSIENT_DI_RES_TEMP, di_res_fmt, di_w, di_h,
			PT_PHASE_DI_REUSE, PT_PHASE_DI_SHADE_TO_RESOLVE);
	else
		pt_transient_pool_unreserve(PT_TRANSIENT_DI_RES_TEMP);
	pt_transient_pool_reserve(PT_TRANSIENT_WF_PRIM_RAD, XGPU_VULKAN_FORMAT_RG32_UINT, di_w, di_h,
		PT_PHASE_DI_SHADE_TO_RESOLVE, PT_PHASE_BOUNCE_TO_TEMPORAL);
	if (fuse_rr)
		pt_transient_pool_reserve(PT_TRANSIENT_RR_PRE_TRANSP, XGPU_VULKAN_FORMAT_RGBA8,
			frame->full_width, frame->full_height,
			PT_PHASE_BOUNCE_TO_TEMPORAL, PT_PHASE_POST_RESOLVE_RR);
	else
		pt_transient_pool_unreserve(PT_TRANSIENT_RR_PRE_TRANSP);
	if (half_res)
		pt_transient_pool_reserve(PT_TRANSIENT_WF_INDIRECT_HALF, XGPU_VULKAN_FORMAT_RG32_UINT, res_w, res_h,
			PT_PHASE_BOUNCE_TO_TEMPORAL, PT_PHASE_BOUNCE_TO_TEMPORAL);
	else
		pt_transient_pool_unreserve(PT_TRANSIENT_WF_INDIRECT_HALF);
	if (half_res && lt2_pt.di_fused_on)
		pt_transient_pool_reserve(PT_TRANSIENT_WF_HALF_MAT, XGPU_VULKAN_FORMAT_RG32_UINT, res_w, res_h,
			PT_PHASE_DI_SHADE_TO_RESOLVE, PT_PHASE_BOUNCE_TO_TEMPORAL);
	else
		pt_transient_pool_unreserve(PT_TRANSIENT_WF_HALF_MAT);
	pt_denoise_reserve_transients(frame, rr);
	if (!pt_transient_pool_realise())
		return 0;

	lt2_pt.wf_prim_rad = pt_transient_pool_get_image(PT_TRANSIENT_WF_PRIM_RAD);
	if (!lt2_pt.wf_prim_rad || !xgpu_vulkan_image_storage(lt2_pt.wf_prim_rad))
		return 0;
	if (need_di_res_temp)
	{
		lt2_pt.di_res_temp = pt_transient_pool_get_image(PT_TRANSIENT_DI_RES_TEMP);
		if (!lt2_pt.di_res_temp || !xgpu_vulkan_image_storage(lt2_pt.di_res_temp))
			return 0;
		xgpu_vulkan_lt2_set_image(frame, img_res_temp, lt2_pt.di_res_temp);
	}
	else
	{
		lt2_pt.di_res_temp = NULL;
		xgpu_vulkan_lt2_set_image(frame, img_res_temp, NULL);
	}
	xgpu_vulkan_lt2_set_image(frame, img_prim_rad, lt2_pt.wf_prim_rad);

	if (fuse_rr)
	{
		lt2_pt.rr_pre_transp = pt_transient_pool_get_image(PT_TRANSIENT_RR_PRE_TRANSP);
		if (lt2_pt.rr_pre_transp && xgpu_vulkan_image_storage(lt2_pt.rr_pre_transp))
			xgpu_vulkan_lt2_set_image(frame, img_pre_transp, lt2_pt.rr_pre_transp);
		else
		{
			lt2_pt.rr_pre_transp = NULL;
			xgpu_vulkan_lt2_set_image(frame, img_pre_transp, NULL);
		}
	}
	else
	{
		lt2_pt.rr_pre_transp = NULL;
		xgpu_vulkan_lt2_set_image(frame, img_pre_transp, NULL);
	}
	/* Trace and shade seed CURR in place. Combine reads only its own pixel
	before replacing that seed. PREV stays read-only until the frame ends. */
	if (half_res)
	{
		lt2_pt.wf_indirect_half = pt_transient_pool_get_image(PT_TRANSIENT_WF_INDIRECT_HALF);
		if (lt2_pt.wf_indirect_half && xgpu_vulkan_image_storage(lt2_pt.wf_indirect_half))
			xgpu_vulkan_lt2_set_image(frame, img_indirect_half, lt2_pt.wf_indirect_half);
		else
		{
			half_res = 0;
			res_w = frame->width;
			res_h = frame->height;
			lt2_pt.gi_valid = 0;
			lt2_pt.spec_valid = 0;
			lt2_pt.di_half_res = 0;
		}
	}
	else
		lt2_pt.wf_indirect_half = NULL;
	if (half_res && lt2_pt.di_fused_on)
	{
		struct xgpu_vulkan_image *half_mat = pt_transient_pool_get_image(PT_TRANSIENT_WF_HALF_MAT);

		xgpu_vulkan_lt2_set_image(frame, WF_IMG_HALF_MAT,
			(half_mat && xgpu_vulkan_image_storage(half_mat)) ? half_mat : NULL);
	}
	else
		xgpu_vulkan_lt2_set_image(frame, WF_IMG_HALF_MAT, NULL);
	if (lt2_pt.restir_gi_on && (!rr || lt2_pt.restir_gi_explicit || lt2_pt.restir_pt_explicit))
	{
		int gi_ok = 1;

		for (k = 0; gi_ok && k < 2; k++)
		{
			lt2_pt.gi_res_pos[k] = xgpu_vulkan_lt2_image(lt2_pt.gi_res_pos[k], XGPU_VULKAN_FORMAT_RGBA32_UINT, res_w, res_h);
			if (!lt2_pt.gi_res_pos[k] || !xgpu_vulkan_image_storage(lt2_pt.gi_res_pos[k]))
				gi_ok = 0;
		}
		if (gi_ok)
		{
			xgpu_vulkan_lt2_set_image(frame, img_gi_res_pos_prev, lt2_pt.gi_res_pos[prev_idx]);
			xgpu_vulkan_lt2_set_image(frame, img_gi_res_pos_curr, lt2_pt.gi_res_pos[curr_idx]);
			use_gi = 1;
		}
		else
			lt2_pt.gi_valid = 0;
	}
	if (lt2_pt.restir_spec_on && (!rr || lt2_pt.restir_spec_explicit || lt2_pt.restir_pt_explicit))
	{
		int spec_ok = 1;

		for (k = 0; spec_ok && k < 2; k++)
		{
			lt2_pt.spec_res_pos[k] = xgpu_vulkan_lt2_image(lt2_pt.spec_res_pos[k], XGPU_VULKAN_FORMAT_RGBA32_UINT, res_w, res_h);
			lt2_pt.spec_res_rad[k] = xgpu_vulkan_lt2_image(lt2_pt.spec_res_rad[k], XGPU_VULKAN_FORMAT_RG32_UINT, res_w, res_h);
			if (!lt2_pt.spec_res_pos[k] || !lt2_pt.spec_res_rad[k] || !xgpu_vulkan_image_storage(lt2_pt.spec_res_pos[k]) ||
				!xgpu_vulkan_image_storage(lt2_pt.spec_res_rad[k]))
				spec_ok = 0;
		}
		if (spec_ok)
		{
			xgpu_vulkan_lt2_set_image(frame, img_spec_res_pos_prev, lt2_pt.spec_res_pos[prev_idx]);
			xgpu_vulkan_lt2_set_image(frame, img_spec_res_rad_prev, lt2_pt.spec_res_rad[prev_idx]);
			xgpu_vulkan_lt2_set_image(frame, img_spec_res_pos_curr, lt2_pt.spec_res_pos[curr_idx]);
			xgpu_vulkan_lt2_set_image(frame, img_spec_res_rad_curr, lt2_pt.spec_res_rad[curr_idx]);
			use_spec = 1;
		}
		else
			lt2_pt.spec_valid = 0;
	}
	if (fuse_rr && !use_spec)
		xgpu_vulkan_lt2_set_image(frame, img_spec_res_pos_prev, lt2_pt.rr_distance[prev_idx]);
	pt_wf_last_rr = rr;
	pt_wf_last_fuse_rr = fuse_rr;
	pt_wf_last_use_gi = use_gi;
	pt_wf_last_use_spec = use_spec;
	pt_wf_last_half_res = half_res;
	if (out_fuse_rr)
		*out_fuse_rr = fuse_rr;
	if (out_use_gi)
		*out_use_gi = use_gi;
	if (out_use_spec)
		*out_use_spec = use_spec;
	if (out_half_res)
		*out_half_res = half_res;
	return 1;
}

/* Wave 60A: Prepare DLSS-RR guide images before Mode 2 VisBuf shade so pt_eval_surface.glsl
 * writes PT_RR_NORMAL / PT_RR_DIFFUSE / PT_RR_SPECULAR / PT_RR_DEPTH directly while diffuse,
 * emission, f0/f90, normal, and depth are live in registers (eliminating wf_di_unified's
 * 20 B/px guide write + 8 B/px albedo/emission re-read on NVIDIA RTX 4090). */
int pt_wf_rr_guides_for_primary(uint32_t width, uint32_t height, const int32_t corners[4],
	struct xgpu_vulkan_image *diffuse_alias, struct xgpu_vulkan_image *out_imgs[4], uint32_t *out_flags)
{
	int k;
	int use_restir_spec;
	int alias_diff = 0;

	if (!out_imgs || !width || !height || !corners)
		return 0;
	if (!lt2_pt.enabled || !lt2_pt.rr || !lt2_pt.wavefront || lt2_pt.reference ||
		lt2_photo_mode.active || lt2_pt.bounces != 1 || lt2_pt.samples > 3)
		return 0;
	if (!xgpu_vulkan_lt2_pt_native_gbuffer() || !xgpu_vulkan_lt2_bake_lattice())
		return 0;
	if (!xgpu_vulkan_dlss_pt_enabled(corners, width, height))
		return 0;

	for (k = 0; k < 3; ++k)
	{
		uint8_t rr_fmt = (k == 0) ? XGPU_VULKAN_FORMAT_RGBA16F : XGPU_VULKAN_FORMAT_RGBA8;

		if (k == 1)
		{
			const struct xgpu_vulkan_image_description *ad = (lt2_pt.clean_guides_on && diffuse_alias)
				? xgpu_vulkan_image_description(diffuse_alias) : NULL;

			if (ad && ad->format == XGPU_VULKAN_FORMAT_RGBA8 &&
				ad->width == width && ad->height == height &&
				(ad->usage & XGPU_VULKAN_USAGE_TARGET) != 0 && xgpu_vulkan_image_storage(diffuse_alias))
			{
				lt2_pt.rr_guides[1] = diffuse_alias;
				lt2_pt.rr_diffuse_aliased = 1;
				alias_diff = 1;
			}
			else
			{
				lt2_pt.rr_diffuse_owned = lt2_core_rr_target_image(lt2_pt.rr_diffuse_owned, rr_fmt, width, height);
				lt2_pt.rr_guides[1] = lt2_pt.rr_diffuse_owned;
				lt2_pt.rr_diffuse_aliased = 0;
			}
		}
		else
		{
			lt2_pt.rr_guides[k] = (k == 2) ?
				lt2_core_rr_target_image(lt2_pt.rr_guides[k], rr_fmt, width, height) :
				xgpu_vulkan_lt2_image(lt2_pt.rr_guides[k], rr_fmt, width, height);
		}
		if (!lt2_pt.rr_guides[k] || !xgpu_vulkan_image_storage(lt2_pt.rr_guides[k]))
			return 0;
		out_imgs[k] = lt2_pt.rr_guides[k];
	}
	lt2_pt.rr_depth = xgpu_vulkan_lt2_image(lt2_pt.rr_depth, XGPU_VULKAN_FORMAT_R32F, width, height);
	if (!lt2_pt.rr_depth || !xgpu_vulkan_image_storage(lt2_pt.rr_depth))
		return 0;
	out_imgs[3] = lt2_pt.rr_depth;
	use_restir_spec = lt2_pt.restir_spec_on && (lt2_pt.restir_spec_explicit || lt2_pt.restir_pt_explicit);
	if (out_flags)
		*out_flags = (lt2_pt.clean_guides_on ? 1u : 0u) | (use_restir_spec ? 2u : 0u) | (alias_diff ? 4u : 0u);
	return 1;
}

/* Debug shader overrides write one path record after the counters.
Read only completed submissions. A busy ring drops the probe, never
a render frame. The normal kernels have no instrumentation. */
int pt_wf_copy_range(struct xgpu_vulkan_lt2_frame *frame, struct xgpu_vulkan_buffer *from,
	uint32_t src_offset, struct xgpu_vulkan_buffer *to, uint32_t size)
{
	VkCommandBuffer commands;
	VkBufferCopy copy;

	if (!from || !to || !size || !lt2_core_make())
		return 0;
	commands = lt2_core_section(frame, VK_PIPELINE_STAGE_TRANSFER_BIT,
		VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, 0u);
	lt2_state.section_kernel = "a stats copy";
	memset(&copy, 0, sizeof(copy));
	copy.srcOffset = (VkDeviceSize)xgpu_vulkan_buffer_offset(from) + src_offset;
	copy.dstOffset = (VkDeviceSize)xgpu_vulkan_buffer_offset(to);
	copy.size = size;
	lt2_state.vkCmdCopyBuffer(commands, xgpu_vulkan_buffer_handle(from), xgpu_vulkan_buffer_handle(to), 1, &copy);
	lt2_state.pending_src_stages |= VK_PIPELINE_STAGE_TRANSFER_BIT;
	lt2_state.pending_src_access |= VK_ACCESS_TRANSFER_WRITE_BIT;
	lt2_core_hazard_mark_all_dirty();
	return 1;
}

/* HALO_PT_STATS=1 non-blocking 64-byte ring readback of WF_BUF_COUNTS[288..303]:
 * prints a crisp one-line per-frame average every 30 frames with zero GPU stalls. */
void pt_wf_stats_poll_and_capture(struct xgpu_vulkan_lt2_frame *frame)
{
	uint64_t done = xgpu_vulkan_completed();
	int k, avail = -1;

	for (k = 0; k < 4; ++k)
	{
		if (lt2_pt.stats_rb_serial[k] > done)
			continue;
		if (lt2_pt.stats_rb_serial[k] && lt2_pt.stats_rb[k])
		{
			const uint32_t *d = xgpu_vulkan_buffer_contents(lt2_pt.stats_rb[k]);

			if (d)
			{
				uint32_t i;

				for (i = 0; i < 16u; ++i)
					lt2_pt.stats_accum[i] += d[i];
				lt2_pt.stats_frame_count++;
				if (lt2_pt.stats_frame_count >= 30u)
				{
					double inv = 1.0 / (double)lt2_pt.stats_frame_count;
					double b1 = (double)lt2_pt.stats_accum[0] * inv;
					double inv_b1 = b1 > 0.0 ? (100.0 / b1) : 0.0;

					host_logf(HOST_LOG_INFO,
						"vulkan: pt_stats: b1=%.0f (sky=%.0f %.1f%% sharc=%.0f %.1f%% gsharc=%.0f %.1f%% back=%.0f) "
						"rchit(diff=%.0f spec=%.0f b2=%.0f) b2(sharc_only=%.0f glossy=%.0f) anyhit=%.0f (glass=%.0f)",
						b1,
						(double)lt2_pt.stats_accum[1] * inv, (double)lt2_pt.stats_accum[1] * inv * inv_b1,
						(double)lt2_pt.stats_accum[2] * inv, (double)lt2_pt.stats_accum[2] * inv * inv_b1,
						(double)lt2_pt.stats_accum[3] * inv, (double)lt2_pt.stats_accum[3] * inv * inv_b1,
						(double)lt2_pt.stats_accum[11] * inv,
						(double)lt2_pt.stats_accum[4] * inv, (double)lt2_pt.stats_accum[5] * inv,
						(double)lt2_pt.stats_accum[8] * inv,
						(double)lt2_pt.stats_accum[6] * inv, (double)lt2_pt.stats_accum[7] * inv,
						(double)lt2_pt.stats_accum[9] * inv, (double)lt2_pt.stats_accum[10] * inv);
					lt2_pt.stats_frame_count = 0u;
					memset(lt2_pt.stats_accum, 0, sizeof(lt2_pt.stats_accum));
				}
			}
			lt2_pt.stats_rb_serial[k] = 0;
		}
		if (avail < 0)
			avail = k;
	}
	if (avail < 0)
		return;
	if (!lt2_pt.stats_rb[avail])
		lt2_pt.stats_rb[avail] = xgpu_vulkan_buffer_create(PT_WF_STATS_BYTES);
	if (lt2_pt.stats_rb[avail] && pt_wf_copy_range(frame, lt2_pt.wf_counts, PT_WF_STATS_OFFSET, lt2_pt.stats_rb[avail], PT_WF_STATS_BYTES))
		lt2_pt.stats_rb_serial[avail] = xgpu_vulkan_serial();
}

void pt_wf_probe_read(struct xgpu_vulkan_lt2_frame *frame)
{
	uint64_t done = xgpu_vulkan_completed();
	uint32_t bytes = PT_WF_COUNT_BYTES + PT_WF_PROBE_BYTES;
	int k, available = -1;

	for (k = 0; k < 4; ++k)
	{
		if (lt2_pt.probe_serial[k] > done)
			continue;
		if (lt2_pt.probe_serial[k])
		{
			const uint32_t *data = xgpu_vulkan_buffer_contents(lt2_pt.probe[k]);

			if (data && data[PT_WF_COUNT_BYTES / 4] == 0x50545746u)
			{
				char line[PT_WF_PROBE_BYTES / 4 * 9 + 1];
				int at = 0;
				uint32_t i;

				for (i = PT_WF_COUNT_BYTES / 4; i < bytes / 4; ++i)
					at += snprintf(line + at, sizeof(line) - (size_t)at, " %08x", data[i]);
				host_logf(HOST_LOG_INFO, "vulkan: PT probe%s", line);
			}
			lt2_pt.probe_serial[k] = 0;
		}
		available = k;
	}
	if (available < 0)
		return;
	if (!lt2_pt.probe[available])
		lt2_pt.probe[available] = xgpu_vulkan_buffer_create(bytes);
	if (xgpu_vulkan_lt2_copy(frame, lt2_pt.wf_counts, lt2_pt.probe[available], bytes))
		lt2_pt.probe_serial[available] = xgpu_vulkan_serial();
}

/* Wave 50: Non-blocking 64-byte ring readback of wf_counts[13] (saw_sun) so indoor views
 * whose BSP PVS leaks a sky cluster (e.g. c40 hallway) specialize di_shade_unified to
 * SPEC_HAS_SUN=0 (@12 instead of @13) and skip lt2_volume_sun, probing every 8 moving /
 * 32 still frames for instant outdoor transition response with zero GPU stalls. */
void pt_wf_sun_vis_poll(const struct xgpu_vulkan_lt2_frame *frame, int frame_history, uint32_t stripe_h,
	uint32_t rect_h, int *out_sun_probe)
{
	uint64_t done = xgpu_vulkan_completed();
	int k, has_sun = xgpu_vulkan_lt2_lights_sun_count() > 0 && !xgpu_vulkan_lt2_sky_pvs_culled();
	int cam_moved = 0;

	for (k = 0; k < 4; ++k)
	{
		if (!lt2_pt.vis_rb_serial[k] || lt2_pt.vis_rb_serial[k] > done)
			continue;
		if (lt2_pt.vis_rb_probed[k] && lt2_pt.vis_rb[k])
		{
			const uint32_t *data = xgpu_vulkan_buffer_contents(lt2_pt.vis_rb[k]);

			if (data)
			{
				if (data[12] != 0u || data[13] != 0u)
					lt2_pt.sun_absent_frames = 0;
				else if (lt2_pt.sun_absent_frames < 100)
					lt2_pt.sun_absent_frames++;
			}
		}
		lt2_pt.vis_rb_serial[k] = 0;
		lt2_pt.vis_rb_probed[k] = 0;
	}
	if (!has_sun || !frame_history || stripe_h < rect_h)
	{
		lt2_pt.sun_absent_frames = 0;
		lt2_pt.sun_absent_this_frame = 0;
		if (out_sun_probe)
			*out_sun_probe = has_sun && stripe_h >= rect_h;
		return;
	}
	if (frame->pass)
	{
		float dx = frame->pass->camera[0][0] - lt2_pt.sun_cam_prev[0];
		float dy = frame->pass->camera[0][1] - lt2_pt.sun_cam_prev[1];
		float dz = frame->pass->camera[0][2] - lt2_pt.sun_cam_prev[2];
		float fwd[3] = {
			frame->pass->camera[1][0] + 0.5f * frame->pass->camera[2][0] + 0.5f * frame->pass->camera[3][0],
			frame->pass->camera[1][1] + 0.5f * frame->pass->camera[2][1] + 0.5f * frame->pass->camera[3][1],
			frame->pass->camera[1][2] + 0.5f * frame->pass->camera[2][2] + 0.5f * frame->pass->camera[3][2]
		};
		float flen = sqrtf(fwd[0] * fwd[0] + fwd[1] * fwd[1] + fwd[2] * fwd[2]);

		if (flen > 1.0e-6f)
		{
			float inv = 1.0f / flen;
			float dot_f = (fwd[0] * lt2_pt.sun_fwd_prev[0] + fwd[1] * lt2_pt.sun_fwd_prev[1] + fwd[2] * lt2_pt.sun_fwd_prev[2]) * inv;

			if (dx * dx + dy * dy + dz * dz > 1.0e-4f || dot_f < 0.9995f)
				cam_moved = 1;
			lt2_pt.sun_fwd_prev[0] = fwd[0] * inv;
			lt2_pt.sun_fwd_prev[1] = fwd[1] * inv;
			lt2_pt.sun_fwd_prev[2] = fwd[2] * inv;
		}
		lt2_pt.sun_cam_prev[0] = frame->pass->camera[0][0];
		lt2_pt.sun_cam_prev[1] = frame->pass->camera[0][1];
		lt2_pt.sun_cam_prev[2] = frame->pass->camera[0][2];
	}
	{
		uint32_t mask = cam_moved ? 3u : 31u;
		int want_probe = (lt2_pt.sun_absent_frames < 3) || ((lt2_pt.sun_probe_frame & mask) == 0u);

		lt2_pt.sun_probe_frame++;
		lt2_pt.sun_absent_this_frame = !want_probe;
		if (out_sun_probe)
			*out_sun_probe = want_probe;
	}
}

void pt_wf_sun_vis_capture(struct xgpu_vulkan_lt2_frame *frame)
{
	uint64_t done = xgpu_vulkan_completed();
	int k, avail = -1;

	for (k = 0; k < 4; ++k)
	{
		if (lt2_pt.vis_rb_serial[k] == 0 || lt2_pt.vis_rb_serial[k] <= done)
		{
			avail = k;
			break;
		}
	}
	if (avail < 0)
		return;
	if (!lt2_pt.vis_rb[avail])
		lt2_pt.vis_rb[avail] = xgpu_vulkan_buffer_create(64u);
	if (lt2_pt.vis_rb[avail] && xgpu_vulkan_lt2_copy(frame, lt2_pt.wf_counts, lt2_pt.vis_rb[avail], 64u))
	{
		lt2_pt.vis_rb_serial[avail] = xgpu_vulkan_serial();
		lt2_pt.vis_rb_probed[avail] = 1;
	}
}

/* Available 56 B compaction slots (32 B in wf_rays + 24 B in wf_hits) in the
 * shared transient wavefront scratch arena reused by post-PT glass/water
 * reflection passes once primary PT finishes; decoupled from primary DI's
 * quad/checkerboard shrink factor. */
uint32_t xgpu_vulkan_lt2_reflect_wf_slots(void)
{
	uint32_t slots;

	if (!lt2_pt.wf_ran_this_frame || !lt2_pt.wf_counts || !lt2_pt.wf_rays || !lt2_pt.wf_hits)
		return 0u;
	slots = lt2_pt.wf_stripe_rays;
	if (lt2_pt.wf_stripe_hits < slots)
		slots = lt2_pt.wf_stripe_hits;
	return slots;
}

/* Pack cold 64-byte misaligned static lamps (LT2_BUFFER_OWN_STILL + 1) into the
 * 32-byte sector-aligned hot DI lamp table (LT2_BUFFER_HOT_LAMPS) once per BSP
 * generation (0.00 ms steady-state per frame). */
void pt_wf_ensure_hot_lamps(struct xgpu_vulkan_lt2_frame *frame)
{
	struct xgpu_vulkan_buffer *lamps = xgpu_vulkan_lt2_bake_lamps();
	uint32_t count = xgpu_vulkan_lt2_bake_lamp_count();
	uint64_t gen = xgpu_vulkan_lt2_bake_lamps_generation();

	if (!frame || !lamps || !count)
	{
		lt2_pt.hot_lamps_valid = 0;
		lt2_pt.hot_lamps_src = NULL;
		if (frame)
			xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_HOT_LAMPS, NULL);
		return;
	}
	if (count > 0xFFFEu)
		count = 0xFFFEu;
	if (!lt2_pt.hot_lamps || lt2_pt.hot_lamps_cap < count)
	{
		uint32_t cap = (count + 255u) & ~255u;
		uint32_t bytes;
		struct xgpu_vulkan_buffer *buf;

		if (cap < 1024u)
			cap = 1024u;
		if (cap > 0xFFFEu)
			cap = 0xFFFEu;
		bytes = (LT2_HOT_LAMP_HEADER_WORDS + cap * LT2_HOT_LAMP_STRIDE_WORDS) * (uint32_t)sizeof(uint32_t);
		xgpu_vulkan_buffer_async_hint(1);
		buf = xgpu_vulkan_lt2_buffer(bytes);
		xgpu_vulkan_buffer_async_hint(0);
		if (buf)
		{
			xgpu_vulkan_lt2_buffer_free(lt2_pt.hot_lamps);
			lt2_pt.hot_lamps = buf;
			lt2_pt.hot_lamps_cap = cap;
			lt2_pt.hot_lamps_valid = 0;
		}
	}
	if (!lt2_pt.hot_lamps || lt2_pt.hot_lamps_cap < count)
	{
		lt2_pt.hot_lamps_valid = 0;
		lt2_pt.hot_lamps_src = NULL;
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_HOT_LAMPS, NULL);
		return;
	}
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_HOT_LAMPS, lt2_pt.hot_lamps);
	if (!lt2_pt.hot_lamps_valid || lt2_pt.hot_lamps_generation != gen ||
		lt2_pt.hot_lamps_count != count || lt2_pt.hot_lamps_src != lamps)
	{
		struct lt2_internal *internal = frame->internal;
		uint32_t groups[3] = { (count + 63u) / 64u, 1u, 1u };
		uint32_t params[4] = { lt2_pt.hot_lamps_cap, 0u, 0u, 0u };
		int writes[1] = { LT2_WRITES_BUFFER(LT2_BUFFER_HOT_LAMPS) };

		if (internal && internal->buffers[LT2_BUFFER_OWN_STILL + 1] != lamps)
			xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 1, lamps);
		if (xgpu_vulkan_lt2_dispatch(frame, "lt2_pt_hot_lamps_pack.comp", groups, params, sizeof(params),
			writes, 1))
		{
			lt2_pt.hot_lamps_valid = 1;
			lt2_pt.hot_lamps_generation = gen;
			lt2_pt.hot_lamps_count = count;
			lt2_pt.hot_lamps_src = lamps;
		}
		else
		{
			lt2_pt.hot_lamps_valid = 0;
			lt2_pt.hot_lamps_src = NULL;
			xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_HOT_LAMPS, NULL);
		}
	}
}

/* Size, allocate, and bind the transient wavefront SSBO queues, ray-sort order,
 * SHaRC table, lamp grid/BVH, secondary feedback tables, and hot lamps table. */
int pt_wf_ensure_transient_buffers(struct xgpu_vulkan_lt2_frame *frame,
	uint32_t rect_w, uint32_t rect_h, uint32_t stripe_h, uint32_t spp,
	int use_checker_di, int use_quad_di, uint64_t number, uint64_t generation,
	struct pt_wf_transient_layout *out)
{
	uint32_t di_pixels, stripe_pixels, max_rays, reflect_wf_min_slots, scratch_rays, hits_cap;
	uint32_t pmap_cap, rays_cap;
	int rr, fuse_compose_ready, use_fused_resolve, use_fused_decoupled_di;
	int use_inline_di_vis, use_ser_inline_raygen;

	memset(out, 0, sizeof(*out));
	if (!lt2_pt.wf_model_meta || !lt2_pt.wf_results)
		pt_wf_results_cap = 0u;
	/* Wave 67 / Beta 2: Size transient wavefront SSBOs tightly to the active DI/raygen grid.
	 * - 2x2 rotating-quad mode (quad_di): wf_pmap_index() compacts PIXEL_MAP to (half_w * half_h)
	 *   and bounce/di_vis/half_vis job queues need at most (half_w * half_h * max(2, spp)) entries.
	 * - 2x1 checkerboard mode (checker_di, non-quad): wf_pmap_index() stays full-res (rect_w * stripe_h),
	 *   while active threads are di_pixels = ((rect_w + 1) / 2) * stripe_h.
	 * - WF_BUF_HITS (24 B/ray) carries compacted DI visibility rays (sun + static lamp + up to 4
	 *   changing lights = up to 7 rays/px in 25-player outdoor firefights), so size hits_cap
	 *   independently to 4-5x di_pixels (25-bit ray_base up to 33.5M rays) while keeping WF_BUF_RAYS,
	 *   WF_BUF_RESULTS, WF_BUF_MODEL_META, and SoA plane strides at compact max_rays. */
	if (use_quad_di)
	{
		uint32_t qw = (rect_w + 1u) / 2u;
		uint32_t qh = (rect_h + 1u) / 2u;
		uint32_t qspp = spp < 2u ? 2u : spp;

		di_pixels = qw * qh;
		stripe_pixels = di_pixels;
		max_rays = di_pixels * qspp;
	}
	else if (use_checker_di)
	{
		uint32_t cw = (rect_w + 1u) / 2u;
		uint32_t cspp = spp < 2u ? 2u : spp;

		di_pixels = cw * stripe_h;
		stripe_pixels = rect_w * stripe_h;
		max_rays = di_pixels * cspp;
	}
	else
	{
		uint32_t fspp = (lt2_pt.unified_di_on && spp < 2u) ? 2u : spp;

		di_pixels = rect_w * stripe_h;
		stripe_pixels = di_pixels;
		max_rays = di_pixels * fspp;
	}
	/* Decouple reflection wavefront scratch capacity from primary DI's quad/checkerboard
	 * shrink factor: post-PT glass and water passes reuse wf_rays (32 B/slot) and
	 * wf_hits (24 B/slot) for 2x2-block hit compaction at the current output window
	 * resolution once primary PT completes. Primary PT keeps its compact SoA stride
	 * (max_rays) while the backing transient arena is sized to max(max_rays,
	 * reflect_wf_min_slots). */
	{
		uint32_t out_w = frame->full_width, out_h = frame->full_height;
		uint32_t rr_w = 0u, rr_h = 0u, sw_w = 0u, sw_h = 0u;
		uint64_t out_quads, reflect_slots64;
		uint64_t max_ray_cap = lt2_state.max_storage_buffer_range / PT_WF_RAY_BYTES;

		xgpu_vulkan_dlss_rr_output_size(&rr_w, &rr_h);
		if (rr_w > out_w)
			out_w = rr_w;
		if (rr_h > out_h)
			out_h = rr_h;
		(void)xgpu_vulkan_loading_caption_size(&sw_w, &sw_h);
		if (sw_w > out_w && sw_w <= 16384u)
			out_w = sw_w;
		if (sw_h > out_h && sw_h <= 16384u)
			out_h = sw_h;
		if (!rr_w && !sw_w && lt2_state.upscaler_recent > 0)
		{
			out_w = frame->full_width * 2u;
			out_h = frame->full_height * 2u;
		}
		out_quads = (uint64_t)((out_w + 1u) / 2u) * (uint64_t)((out_h + 1u) / 2u);
		reflect_slots64 = out_quads;
		if (reflect_slots64 < 131072ull)
			reflect_slots64 = 131072ull;
		if (reflect_slots64 > 1048576ull)
			reflect_slots64 = 1048576ull;
		if (reflect_slots64 > PT_WF_MAX_RAYS)
			reflect_slots64 = PT_WF_MAX_RAYS;
		if (max_ray_cap > 0u && reflect_slots64 > max_ray_cap)
			reflect_slots64 = max_ray_cap;
		reflect_wf_min_slots = (uint32_t)reflect_slots64;
		scratch_rays = max_rays < reflect_wf_min_slots ? reflect_wf_min_slots : max_rays;
	}
	/* Wave 74C: Resolve Hardware SER readiness (joining any background async SER compile
	 * via pt_wf_ser_ensure) BEFORE sizing transient SSBOs so compact SER inline-raygen
	 * sizing only activates when SER bounce is compiled & published, and grows cleanly on
	 * demand if SER is disabled or a non-inline wavefront mode activates. */
	out->use_ser = pt_wf_ser_ensure();
	out->use_ser_di_unified = out->use_ser && lt2_pt.ser_di_unified_on && pt_ser_di_unified_ready() &&
		lt2_pt.unified_di_on && !lt2_pt.probe_xy;
	rr = pt_wf_last_rr;
	fuse_compose_ready = pt_wf_fuse_compose_ready(frame);
	use_fused_resolve = lt2_pt.fused_resolve_on && lt2_pt.unified_di_on && stripe_h >= rect_h &&
		(!rr || (pt_wf_last_fuse_rr && fuse_compose_ready));
	use_fused_decoupled_di = lt2_pt.di_fused_on && lt2_pt.unified_di_on && stripe_h >= rect_h &&
		!lt2_pt.probe_xy;
	use_inline_di_vis = use_fused_decoupled_di && !out->use_ser_di_unified && use_fused_resolve &&
		!rr && pt_wf_amd_inline_di_vis_enabled();
	use_ser_inline_raygen = out->use_ser && rr && use_fused_resolve &&
		!pt_wf_last_use_gi && !pt_wf_last_use_spec &&
		(!use_checker_di || pt_config_get()->adaptive_rate != 0) &&
		!use_quad_di && !pt_wf_last_half_res &&
		!out->use_ser_di_unified && lt2_pt.unified_di_on &&
		!lt2_pt.probe_xy && lt2_pt.samples == 0 && pt_wf_res_ser_inline_raygen_enabled();
	/* When decoupled Checker DI pairs with SER inline raygen, bounce results still index the
	 * full-res screen (plus 2-sample 1P weapons) so WF_BUF_RESULTS keeps full 2x stripe_pixels. */
	if (use_ser_inline_raygen && use_checker_di)
	{
		uint32_t fspp = spp < 2u ? 2u : spp;
		uint32_t full_max = stripe_pixels * fspp;

		if (full_max > max_rays)
			max_rays = full_max;
		if (max_rays > scratch_rays)
			scratch_rays = max_rays;
	}
	if (use_inline_di_vis)
	{
		/* Wave 74C: AMD inline DI visibility traces shadow rays inside
		 * lt2_pt_wf_di_fused_decoupled.comp and never writes WF_BUF_HITS. */
		hits_cap = scratch_rays;
	}
	else
	{
		uint32_t di_vis_mult = (lt2_state.local_vram >= (12ull << 30)) ? 5u : 4u;
		uint64_t hits_cap64 = (uint64_t)di_pixels * di_vis_mult;
		uint64_t max_hit_cap = lt2_state.max_storage_buffer_range / PT_WF_HIT_BYTES;

		if (hits_cap64 < scratch_rays)
			hits_cap64 = scratch_rays;
		if (hits_cap64 > 0x01FFFFFFull)
			hits_cap64 = 0x01FFFFFFull;
		if (max_hit_cap > 0u && hits_cap64 > max_hit_cap)
			hits_cap64 = max_hit_cap;
		hits_cap = (uint32_t)hits_cap64;
	}
	/* Wave 74C: Under Hardware SER inline raygen, lt2_pt_ser_bounce.rgen generates primary
	 * bounce rays directly from DI_SURF + PT_MAT. Reserve a compact 4-uint/8x8-tile bitmap in
	 * wf_pixel_map (~2 MiB at 4K) and 1 uint32/pixel active-ray worklist capacity in wf_rays
	 * (32 B/slot = 8 pixels/slot) for compacted-worklist adaptive sub-1-SPP indirect SER. */
	if (use_ser_inline_raygen)
	{
		uint32_t tile_words = (((rect_w + 7u) / 8u) * ((rect_h + 7u) / 8u)) * 4u;
		uint32_t worklist_slots = (stripe_pixels + 7u) / 8u;

		pmap_cap = tile_words > 16u ? tile_words : 16u;
		rays_cap = reflect_wf_min_slots > worklist_slots ? reflect_wf_min_slots : worklist_slots;
	}
	else
	{
		pmap_cap = stripe_pixels;
		rays_cap = scratch_rays;
	}
	if (!lt2_pt.wf_counts)
	{
		/* 16 header words (64 B) + 128 histogram words + 128 scatter offset words = 1088 B (rounded to 1152 B). */
		xgpu_vulkan_buffer_async_hint(1);
		lt2_pt.wf_counts = xgpu_vulkan_lt2_buffer(PT_WF_COUNT_BYTES + PT_WF_PROBE_BYTES);
		xgpu_vulkan_buffer_async_hint(0);
		if (!lt2_pt.wf_counts)
			return 0;
	}
	if (!lt2_pt.wf_pixel_map || lt2_pt.wf_stripe_pixels < pmap_cap ||
		lt2_pt.wf_stripe_pixels >= pmap_cap * 2u)
	{
		struct xgpu_vulkan_buffer *pm = xgpu_vulkan_lt2_buffer((uint64_t)pmap_cap * 4u);

		if (!pm)
			return 0;
		xgpu_vulkan_lt2_buffer_free(lt2_pt.wf_pixel_map);
		lt2_pt.wf_pixel_map = pm;
		lt2_pt.wf_stripe_pixels = pmap_cap;
	}
	if (!lt2_pt.wf_rays || lt2_pt.wf_stripe_rays < rays_cap ||
		lt2_pt.wf_stripe_rays >= rays_cap * 2u)
	{
		struct xgpu_vulkan_buffer *ry = xgpu_vulkan_lt2_buffer((uint64_t)rays_cap * PT_WF_RAY_BYTES);

		if (!ry)
			return 0;
		xgpu_vulkan_lt2_buffer_free(lt2_pt.wf_rays);
		lt2_pt.wf_rays = ry;
		lt2_pt.wf_stripe_rays = rays_cap;
	}
	if (!lt2_pt.wf_hits || lt2_pt.wf_stripe_hits < hits_cap ||
		lt2_pt.wf_stripe_hits >= hits_cap * 2u)
	{
		struct xgpu_vulkan_buffer *hb = xgpu_vulkan_lt2_buffer((uint64_t)hits_cap * PT_WF_HIT_BYTES);

		if (!hb)
			return 0;
		xgpu_vulkan_lt2_buffer_free(lt2_pt.wf_hits);
		lt2_pt.wf_hits = hb;
		lt2_pt.wf_stripe_hits = hits_cap;
	}
	if (!lt2_pt.wf_model_meta || !lt2_pt.wf_results || pt_wf_results_cap < scratch_rays ||
		pt_wf_results_cap >= scratch_rays * 2u)
	{
		struct xgpu_vulkan_buffer *hm = xgpu_vulkan_lt2_buffer((uint64_t)scratch_rays * PT_WF_MODEL_BYTES);
		struct xgpu_vulkan_buffer *rs = xgpu_vulkan_lt2_buffer((uint64_t)scratch_rays * PT_WF_RESULT_BYTES);

		if (!hm || !rs)
		{
			xgpu_vulkan_lt2_buffer_free(hm);
			xgpu_vulkan_lt2_buffer_free(rs);
			return 0;
		}
		xgpu_vulkan_lt2_buffer_free(lt2_pt.wf_model_meta);
		xgpu_vulkan_lt2_buffer_free(lt2_pt.wf_results);
		lt2_pt.wf_model_meta = hm;
		lt2_pt.wf_results = rs;
		pt_wf_results_cap = scratch_rays;
	}
	out->di_pixels = di_pixels;
	out->stripe_pixels = stripe_pixels;
	out->max_rays = max_rays;
	out->hits_cap = hits_cap;
	if (!out->use_ser && lt2_pt.ray_sort_on)
	{
		if (!lt2_pt.wf_ray_order || lt2_pt.wf_ray_order_rays < max_rays ||
			lt2_pt.wf_ray_order_rays >= max_rays * 2u)
		{
			struct xgpu_vulkan_buffer *ro = xgpu_vulkan_lt2_buffer(max_rays * 4u);

			if (ro)
			{
				xgpu_vulkan_lt2_buffer_free(lt2_pt.wf_ray_order);
				lt2_pt.wf_ray_order = ro;
				lt2_pt.wf_ray_order_rays = max_rays;
			}
		}
		if (lt2_pt.wf_ray_order && lt2_pt.wf_ray_order_rays >= max_rays)
		{
			xgpu_vulkan_lt2_set_buffer(frame, PT_WF_SLOT_RAY_ORDER, lt2_pt.wf_ray_order);
			out->use_ray_sort = 1;
		}
	}
	if (lt2_pt.sharc_on)
	{
		if (!lt2_pt.sharc)
		{
			xgpu_vulkan_buffer_async_hint(1);
			lt2_pt.sharc = xgpu_vulkan_lt2_buffer(262144u * 32u);
			xgpu_vulkan_buffer_async_hint(0);
		}
		if (lt2_pt.sharc)
		{
			xgpu_vulkan_lt2_set_buffer(frame, PT_WF_SLOT_SHARC, lt2_pt.sharc);
			out->use_sharc = 1;
		}
	}
	{
		struct xgpu_vulkan_buffer *lamp_bvh = xgpu_vulkan_lt2_bake_lamp_bvh();

		if (lamp_bvh)
		{
			xgpu_vulkan_lt2_set_buffer(frame, PT_WF_SLOT_LAMP_GRID, lamp_bvh);
			out->use_lamp_grid = 1;
			out->use_lamp_bvh = 1;
		}
		else
		{
			if (!lt2_pt.lamp_grid)
			{
				xgpu_vulkan_buffer_async_hint(1);
				lt2_pt.lamp_grid = xgpu_vulkan_lt2_buffer((16u + (64u * 64u * 32u + 2u * 32u * 32u * 16u) * 64u) * 4u);
				xgpu_vulkan_buffer_async_hint(0);
			}
			if (lt2_pt.lamp_grid)
			{
				xgpu_vulkan_lt2_set_buffer(frame, PT_WF_SLOT_LAMP_GRID, lt2_pt.lamp_grid);
				out->use_lamp_grid = 1;
			}
		}
	}
	{
		int bypass_secondary = out->use_lamp_grid && out->use_sharc && lt2_pt.secondary_mode == PT_SECONDARY_GUIDED &&
			!lt2_pt.secondary_force;

		if (bypass_secondary)
		{
			xgpu_vulkan_lt2_buffer_free(lt2_pt.secondary_read);
			xgpu_vulkan_lt2_buffer_free(lt2_pt.secondary_write);
			lt2_pt.secondary_read = lt2_pt.secondary_write = NULL;
		}
		else if (lt2_pt.secondary_mode && !frame->pass->corners[0] && !frame->pass->corners[1] &&
			frame->pass->corners[2] == (int32_t)frame->full_width && frame->pass->corners[3] == (int32_t)frame->full_height)
		{
			out->sec_budget = lt2_pt.secondary_mode == PT_SECONDARY_BUDGET;
			out->sec_history = pt_wf_feedback_continues(frame, number, generation);
			if (!out->sec_budget)
			{
				if (!lt2_pt.secondary_read)
					lt2_pt.secondary_read = xgpu_vulkan_lt2_buffer(PT_SECONDARY_BYTES);
				if (!lt2_pt.secondary_write)
					lt2_pt.secondary_write = xgpu_vulkan_lt2_buffer(PT_SECONDARY_BYTES);
				if (lt2_pt.secondary_read && lt2_pt.secondary_write)
				{
					xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_PT_SECONDARY_READ, lt2_pt.secondary_read);
					xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_PT_SECONDARY_WRITE, lt2_pt.secondary_write);
					if (lt2_core_fill(frame, LT2_BUFFER_PT_SECONDARY_WRITE, 0, PT_SECONDARY_BYTES, 0, "PT secondary table clear"))
						out->use_secondary = 1;
				}
			}
			else
				out->use_secondary = 1;
		}
	}
	xgpu_vulkan_lt2_set_buffer(frame, PT_WF_SLOT_COUNTS, lt2_pt.wf_counts);
	xgpu_vulkan_lt2_set_buffer(frame, PT_WF_SLOT_PIXEL_MAP, lt2_pt.wf_pixel_map);
	xgpu_vulkan_lt2_set_buffer(frame, PT_WF_SLOT_RAYS, lt2_pt.wf_rays);
	xgpu_vulkan_lt2_set_buffer(frame, PT_WF_SLOT_HITS, lt2_pt.wf_hits);
	xgpu_vulkan_lt2_set_buffer(frame, PT_WF_SLOT_MODEL_META, lt2_pt.wf_model_meta);
	xgpu_vulkan_lt2_set_buffer(frame, PT_WF_SLOT_RESULTS, lt2_pt.wf_results);
	pt_wf_ensure_hot_lamps(frame);
	return 1;
}
