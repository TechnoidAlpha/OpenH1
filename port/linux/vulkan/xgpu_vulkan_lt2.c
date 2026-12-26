/*
XGPU_VULKAN_LT2.C

The new ray-traced lighting pipeline's frame and its kernels' dispatch
(xgpu_vulkan_lt2.h, docs/lt2.md): the frame lane's. Its kernels are compute
kernels with a pipeline layout of their own (lt/lt2_common.glsl), not draws of
the game's draw path: every image and buffer by its slot, written as storage,
the counts of a sparse pass's launch the GPU's own (an indirect dispatch).

MODULE LAYOUT (3 translation units sharing pt/pt_internal.h):
  - xgpu_vulkan_lt2.c   Core lane/frame/image/buffer infrastructure, shared state,
                        settings & public getters, pipeline layout, kernel compiler
                        & reload/prepare batch, descriptor set cache/persistent sets,
                        command section & dispatch/fill/copy/write primitives,
                        frame timing & wavefront queue bounds, public prepare/draw APIs.
  - pt/pt_wavefront.c   Live Wavefront PT orchestration: PT-native diagnostic view
                        readback, model cube roughness, Hardware SER 2-bounce GI
                        pipeline/SBT/dispatch, temporal continuity, wavefront image
                        allocation, probe & sun-visibility readback, ReSTIR DI/GI/
                        Glossy, SHaRC, ReGIR, and wavefront stripe/resolve scheduler.
  - pt/pt_dlss_rr.c     DLSS-RR & upscaler guide wiring, async compute overlap
                        (weather roof, volumetric air, SHaRC/ReGIR post-batch),
                        weather wet-albedo & PBR blood modifiers, exposure & fog_screen,
                        and full frame temporal denoise / compose orchestration (pt_rr_draw).
*/

#define LT2_CORE_TU 1
#define LT2_KERNELS_MOST 320

#include "pt/pt_internal.h"
#include "pt/pt_config.h"
#include "pt/pt_denoise.h"
#include "pt/pt_registry.h"
#include "pt/pt_transient_pool.h"
#include "xgpu_vulkan_dlss.h"
#include "xgpu_vulkan_exposure.h"
#include "xgpu_vulkan_pt_mean.h"
#include "xgpu_vulkan_lt.h"
#include "xgpu_vulkan_lt_sky_atmo.h"
#include "host.h"
#include "host_render_stream.h"

#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "lt/lt2_blue_noise.inc"
#define LT2_GRAPH_DEFINE_TABLE 1
#include "lt/xgpu_vulkan_lt_graph.inc"

_Static_assert(sizeof(struct xgpu_world_ao_pass) == 15 * 16, "the world AO pass as lt2_common.glsl's rows");
_Static_assert(sizeof(struct xgpu_vulkan_lt2_common) == (15 + 6 + LT2_LANES + 4) * 16, "the uniforms as lt2_common.glsl's");

struct lt2_state lt2_state = {
	.whole_frames = LT2_WHOLE_NONE_HELD,
	.prepass_weather_frame = UINT64_MAX,
};

struct lt2_pt_state lt2_pt;
struct lt2_pt_native_view lt2_pt_native_view;
struct lt2_photo_mode_state lt2_photo_mode;

const struct pt_camera_continuity *pt_camera_continuity_current(void)
{
	return &lt2_state.camera;
}

static void lt2_cache_forget(void);
static void lt2_section_close(void);

extern void xgpu_vulkan_pipeline_cache_rdlock(void);
extern void xgpu_vulkan_pipeline_cache_rdunlock(void);
extern int pt_wf_ser_prepare_start(void);
extern int pt_wf_ser_prepare_finish(int wait);
extern void pt_wf_ser_prepare_pending(uint32_t *done, uint32_t *total);

static int lt2_ctz64(uint64_t v)
{
#if defined(__GNUC__) || defined(__clang__)
	return __builtin_ctzll(v);
#else
	int n = 0;

	while ((v & 1ull) == 0ull)
	{
		v >>= 1u;
		n++;
	}
	return n;
#endif
}

static int lt2_ctz32(uint32_t v)
{
#if defined(__GNUC__) || defined(__clang__)
	return __builtin_ctz(v);
#else
	int n = 0;

	while ((v & 1u) == 0u)
	{
		v >>= 1u;
		n++;
	}
	return n;
#endif
}

static void lt2_derived_barriers_refresh(void)
{
	static unsigned seen;

	if (xgpu_vulkan_lt2_settings_fresh(&seen))
	{
		const char *env = getenv("HALO_PT_DERIVED_BARRIERS");
		const char *log_env = getenv("HALO_VK_LOG_BARRIERS");

		lt2_state.derived_barriers_on = !env || atoi(env) != 0;
		lt2_state.log_barriers_on = log_env && atoi(log_env) != 0;
		lt2_state.logged_barriers_once = 0;
	}
}

static const struct lt2_graph_hazard *lt2_graph_hazard_bsearch(const char *key)
{
	size_t lo = 0u, hi = (size_t)LT2_GRAPH_HAZARD_COUNT;

	while (lo < hi)
	{
		size_t mid = lo + (hi - lo) / 2u;
		int cmp = strcmp(lt2_graph_hazards[mid].kernel, key);

		if (cmp == 0)
			return &lt2_graph_hazards[mid];
		if (cmp < 0)
			lo = mid + 1u;
		else
			hi = mid;
	}
	return NULL;
}

static const struct lt2_graph_hazard *lt2_graph_hazard_lookup(const char *kernel)
{
	const struct lt2_graph_hazard *exact;
	const char *at;

	if (!kernel || !kernel[0])
		return NULL;
	exact = lt2_graph_hazard_bsearch(kernel);
	if (exact)
		return exact;
	at = strchr(kernel, '@');
	if (at)
	{
		char base[128];
		size_t len = (size_t)(at - kernel);

		if (len >= sizeof(base))
			len = sizeof(base) - 1u;
		memcpy(base, kernel, len);
		base[len] = '\0';
		return lt2_graph_hazard_bsearch(base);
	}
	return NULL;
}

static const struct lt2_graph_hazard *lt2_kernel_hazard(int k)
{
	if (k < 0 || k >= LT2_KERNELS_MOST || !lt2_state.kernels[k].source)
		return NULL;
	if (!lt2_state.kernels[k].hazard_resolved)
	{
		lt2_state.kernels[k].hazard = lt2_graph_hazard_lookup(lt2_state.kernels[k].source);
		lt2_state.kernels[k].hazard_resolved = 1;
	}
	return lt2_state.kernels[k].hazard;
}

static void lt2_hazard_reset_all(void)
{
	lt2_state.dirty_img_w[0] = 0ull;
	lt2_state.dirty_img_w[1] = 0ull;
	lt2_state.dirty_img_r[0] = 0ull;
	lt2_state.dirty_img_r[1] = 0ull;
	lt2_state.dirty_buf_w = 0u;
	lt2_state.dirty_buf_r = 0u;
	lt2_state.dirty_indirect_buf_w = 0u;
	lt2_state.pending_indirect_stages = 0;
	lt2_state.pending_indirect_access = 0;
	lt2_state.dirty_unknown = 0;
}

static void lt2_hazard_reset_compute(int cleared_indirect)
{
	lt2_state.dirty_img_w[0] = 0ull;
	lt2_state.dirty_img_w[1] = 0ull;
	lt2_state.dirty_img_r[0] = 0ull;
	lt2_state.dirty_img_r[1] = 0ull;
	lt2_state.dirty_buf_w = 0u;
	lt2_state.dirty_buf_r = 0u;
	lt2_state.dirty_unknown = 0;
	if (cleared_indirect)
	{
		lt2_state.dirty_indirect_buf_w = 0u;
		lt2_state.pending_indirect_stages = 0;
		lt2_state.pending_indirect_access = 0;
	}
}

void lt2_core_hazard_mark_all_dirty(void)
{
	lt2_state.dirty_unknown = 1;
	lt2_state.dirty_indirect_buf_w = ~0u;
	lt2_state.pending_indirect_stages |= lt2_state.pending_src_stages;
	lt2_state.pending_indirect_access |= lt2_state.pending_src_access;
}

static int lt2_hazard_img_ptr_matches(const struct lt2_internal *internal, uint64_t dirty_lo, uint64_t dirty_hi,
	uint64_t acc_lo, uint64_t acc_hi)
{
	int word;
	uint64_t dirty_words[2];
	uint64_t acc_words[2];

	dirty_words[0] = dirty_lo;
	dirty_words[1] = dirty_hi;
	acc_words[0] = acc_lo;
	acc_words[1] = acc_hi;
	for (word = 0; word < 2; word++)
	{
		uint64_t dm = dirty_words[word];

		while (dm)
		{
			int bit = lt2_ctz64(dm);
			int s = (word << 6) + bit;
			const struct xgpu_vulkan_image *dp;

			dm &= dm - 1ull;
			if (s >= LT2_IMAGES)
				break;
			dp = lt2_state.dirty_img_ptr[s];
			if (!dp)
				continue;
			{
				int aw;

				for (aw = 0; aw < 2; aw++)
				{
					uint64_t am = acc_words[aw];

					while (am)
					{
						int abit = lt2_ctz64(am);
						int t = (aw << 6) + abit;

						am &= am - 1ull;
						if (t >= LT2_IMAGES)
							break;
						if (internal->images[t] == dp)
							return 1;
					}
				}
			}
		}
	}
	return 0;
}

static int lt2_hazard_buf_ptr_matches(const struct lt2_internal *internal, uint32_t dirty_mask, uint32_t acc_mask)
{
	uint32_t dm = dirty_mask;

	while (dm)
	{
		int s = lt2_ctz32(dm);
		const struct xgpu_vulkan_buffer *dp;

		dm &= dm - 1u;
		if (s >= LT2_BUFFERS)
			break;
		dp = lt2_state.dirty_buf_ptr[s];
		if (!dp)
			continue;
		{
			uint32_t am = acc_mask;

			while (am)
			{
				int t = lt2_ctz32(am);

				am &= am - 1u;
				if (t >= LT2_BUFFERS)
					break;
				if (internal->buffers[t] == dp)
					return 1;
			}
		}
	}
	return 0;
}

static int lt2_hazard_single_buf_ptr_dirty(const struct xgpu_vulkan_buffer *buf)
{
	uint32_t dm = lt2_state.dirty_buf_w | lt2_state.dirty_buf_r;

	if (!buf)
		return 0;
	while (dm)
	{
		int s = lt2_ctz32(dm);

		dm &= dm - 1u;
		if (s >= LT2_BUFFERS)
			break;
		if (lt2_state.dirty_buf_ptr[s] == buf)
			return 1;
	}
	return 0;
}

static void lt2_hazard_record_ptrs(const struct lt2_internal *internal, uint64_t img_lo, uint64_t img_hi, uint32_t buf_mask)
{
	uint64_t prev_img[2];
	uint64_t cur_img[2];
	uint32_t prev_buf = lt2_state.dirty_buf_w | lt2_state.dirty_buf_r;
	int word;

	prev_img[0] = lt2_state.dirty_img_w[0] | lt2_state.dirty_img_r[0];
	prev_img[1] = lt2_state.dirty_img_w[1] | lt2_state.dirty_img_r[1];
	cur_img[0] = img_lo;
	cur_img[1] = img_hi;
	for (word = 0; word < 2; word++)
	{
		uint64_t m = cur_img[word];

		if (m == ~0ull)
			continue;
		while (m)
		{
			int bit = lt2_ctz64(m);
			int s = (word << 6) + bit;

			m &= m - 1ull;
			if (s >= LT2_IMAGES)
				break;
			if ((prev_img[word] & (1ull << (unsigned)bit)) != 0ull &&
				lt2_state.dirty_img_ptr[s] && lt2_state.dirty_img_ptr[s] != internal->images[s])
				lt2_state.dirty_unknown = 1;
			lt2_state.dirty_img_ptr[s] = internal->images[s];
		}
	}
	if (buf_mask != ~0u)
	{
		uint32_t bm = buf_mask;

		while (bm)
		{
			int s = lt2_ctz32(bm);

			bm &= bm - 1u;
			if (s >= LT2_BUFFERS)
				break;
			if ((prev_buf & (1u << (unsigned)s)) != 0u &&
				lt2_state.dirty_buf_ptr[s] && lt2_state.dirty_buf_ptr[s] != internal->buffers[s])
				lt2_state.dirty_unknown = 1;
			lt2_state.dirty_buf_ptr[s] = internal->buffers[s];
		}
	}
}

int xgpu_vulkan_lt2_settings_fresh(unsigned *seen)
{
	unsigned now = xgpu_vulkan_lt_settings_generation();

	if (*seen == now)
		return 0;
	*seen = now;
	return 1;
}

void xgpu_vulkan_lt2_photo_mode(uint32_t active, uint32_t sample_index, uint32_t bounces, uint32_t flags)
{
	if (!active)
	{
		if (lt2_photo_mode.active)
			xgpu_vulkan_pt_mean_photo_free();
		memset(&lt2_photo_mode, 0, sizeof(lt2_photo_mode));
		return;
	}
	lt2_photo_mode.active = 1u;
	lt2_photo_mode.sample_index = sample_index;
	lt2_photo_mode.bounces = bounces < 1u ? 1u : bounces > 8u ? 8u : bounces;
	lt2_photo_mode.flags = flags;
}

int xgpu_vulkan_lt2_photo_mode_active(void)
{
	return lt2_photo_mode.active != 0u;
}

_Static_assert((int)PT_SECONDARY_OFF == (int)PT_CFG_SECONDARY_OFF &&
	(int)PT_SECONDARY_GUIDED == (int)PT_CFG_SECONDARY_GUIDED &&
	(int)PT_SECONDARY_CONTROL == (int)PT_CFG_SECONDARY_CONTROL &&
	(int)PT_SECONDARY_BUDGET == (int)PT_CFG_SECONDARY_BUDGET,
	"pt_secondary_mode matches pt_cfg_secondary_mode");

int xgpu_vulkan_pt_on(void)
{
	static unsigned seen;

	if (xgpu_vulkan_lt2_settings_fresh(&seen))
	{
		const struct pt_config *cfg;
		int new_light_cdf;

		pt_config_init();
		cfg = pt_config_get();
		lt2_pt.enabled = cfg->pt_enabled;
		lt2_pt.logged_width = 0;
		lt2_pt.reference = cfg->reference;
		lt2_pt.rr = lt2_pt.enabled && !lt2_pt.reference && cfg->rr;
		lt2_pt.secondary_mode = PT_SECONDARY_OFF;
		lt2_pt.secondary_force = 0;
		if (lt2_pt.enabled && !lt2_pt.reference)
		{
			lt2_pt.secondary_mode = cfg->secondary_mode;
			lt2_pt.secondary_force = cfg->secondary_force;
		}
		lt2_pt.secondary_candidates = cfg->secondary_candidates;
		if (lt2_pt.secondary_mode != PT_SECONDARY_GUIDED && lt2_pt.secondary_mode != PT_SECONDARY_CONTROL)
		{
			xgpu_vulkan_lt2_buffer_free(lt2_pt.secondary_read);
			xgpu_vulkan_lt2_buffer_free(lt2_pt.secondary_write);
			lt2_pt.secondary_read = lt2_pt.secondary_write = NULL;
		}
		lt2_pt.feedback_valid = 0;
		lt2_pt.replay_views = cfg->replay_views;
		lt2_pt.bounces = cfg->bounces;
		/* Zero selects the playable per-material path budget. A reference
		always uses a fixed count, one unless the caller supplies it. */
		lt2_pt.samples = (!lt2_pt.reference && cfg->spp_auto) ? 0 : cfg->spp;
		lt2_pt.wavefront = lt2_pt.enabled && !lt2_pt.reference && lt2_pt.bounces == 1 && lt2_pt.samples <= 3;
		lt2_pt.sharc_on = lt2_pt.wavefront && cfg->sharc;
		/* Default ReSTIR GI + Glossy OFF across both DLSS-RR and ReBLUR: unified pure
		 * 1-spp full-res DI + STBN + SHaRC bounce eliminates half-res ReSTIR crawling
		 * clouds and muddy floor specular (4.1-4.3x lower crawl on AMD, matching RTX 4090).
		 * Explicit HALO_PT_RESTIR_GI=1 / HALO_PT_RESTIR_SPEC=1 still opt back in. */
		lt2_pt.restir_gi_explicit = cfg->restir_gi >= 0 ? 1 : 0;
		lt2_pt.restir_spec_explicit = cfg->restir_spec >= 0 ? 1 : 0;
		lt2_pt.restir_gi_on = lt2_pt.wavefront && cfg->restir_gi > 0;
		lt2_pt.restir_spec_on = lt2_pt.wavefront && cfg->restir_spec > 0;
		new_light_cdf = cfg->light_cdf;
		if (new_light_cdf != lt2_pt.light_cdf_on)
		{
			lt2_pt.lamp_grid_valid = lt2_pt.lamp_grid_slice = 0;
			lt2_pt.lamp_grid_c0_valid = lt2_pt.lamp_grid_c0_building = lt2_pt.lamp_grid_c0_slice = lt2_pt.lamp_grid_c0_slot = 0;
			lt2_pt.lamp_grid_fast = 0;
			lt2_pt.lamp_grid_generation = 0;
		}
		lt2_pt.light_cdf_on = new_light_cdf;
		/* Global 128-bin ray sort is opt-in (HALO_PT_RAY_SORT=1): live 4K A/B showed
		keeping the 8x8 tile LDS Compute-SER (spatial origin locality + zero extra passes)
		wins on both c10 (8.48 vs 8.55 ms GPU, +5.6 FPS 1% low) and c40 (8.22 vs 8.25 ms). */
		lt2_pt.ray_sort_on = lt2_pt.wavefront && cfg->ray_sort;
		lt2_pt.rough_spec_fold_on = lt2_pt.wavefront && cfg->rough_spec_fold;
		lt2_pt.unified_di_on = lt2_pt.wavefront;
		lt2_pt.fused_resolve_on = lt2_pt.wavefront && cfg->fused_resolve;
		lt2_pt.checker_di_on = lt2_pt.wavefront && lt2_pt.unified_di_on && cfg->checker_di;
		/* DLSS-RR 2x1 checkerboard DI:
		 *   -1 = auto (OFF on discrete RT GPUs so DLSS 4.5 RR receives clean full-res
		 *              per-pixel DI/sun/bounce without 2x1 correlated bars or shadow-edge
		 *              neighbor averaging; ON on integrated GPUs where render budget is tight),
		 *    1 = force on (for A/B comparison), 0 = force off. */
		lt2_pt.rr_checker_di_on = cfg->rr_checker_di;
		/* Wave 65 / Beta 2: 2x2 rotating-quad unified (W/2 x H/2) lighting grid:
		 *   -1 = auto (0.50 spp checker_di on discrete RT GPUs for crisp native quality;
		 *              0.25 spp quad_di on integrated/mobile GPUs when >= 1600x900),
		 *    1 = force on, 0 = off. */
		lt2_pt.quad_di_on = cfg->quad_di;
		lt2_pt.clean_guides_on = cfg->clean_guides;
		/* Wave 17A: Roughness-gated (<0.25) specular/glossy 2nd bounce (default ON = 1;
		 * 0 reverts to 1-bounce + SHaRC). Legacy full diffuse+glossy SER bounce 2 is
		 * opt-in via HALO_PT_SER_BOUNCE2=1 so rough diffuse hits terminate into SHaRC. */
		lt2_pt.spec_multibounce_on = lt2_pt.wavefront && cfg->spec_multibounce;
		lt2_pt.ser_bounce2_on = lt2_pt.wavefront && cfg->ser_bounce2;
		/* Wave 18B: Path-Space ReSTIR PT shift-mapped spatiotemporal reuse (default ON = 1;
		 * 0 reverts to legacy ReSTIR GI/Glossy). Explicit HALO_PT_RESTIR_PT=1 also opts in on DLSS-RR. */
		lt2_pt.restir_pt_explicit = cfg->restir_pt == 1 ? 1 : 0;
		lt2_pt.restir_pt_on = lt2_pt.wavefront && cfg->restir_pt != 0;
		/* Wave 18B: Secondary-Vertex ReGIR light-grid sampling (default ON = 1;
		 * 0 reverts secondary bounce static-lamp draws to Light BVH / near-grid / CDF). */
		lt2_pt.secondary_regir_on = lt2_pt.wavefront && cfg->secondary_regir;
		/* Wave 17A: Fused zero-RT DI + 1.5 KB LDS spatial reuse + overlapped di_vis ||
		 * bounce_raygen defaults ON for AMD wave32 GPUs (where it wins clearly) and OFF
		 * on NVIDIA Ada/Blackwell (where split di_unified + di_shade_unified_decoupled has
		 * higher occupancy and saves ~0.21 ms on 4K DLSS-RR). HALO_PT_DI_FUSED=1/0 overrides. */
		lt2_pt.di_fused_on = lt2_pt.wavefront && lt2_pt.unified_di_on &&
			(cfg->di_fused >= 0 ? cfg->di_fused : xgpu_vulkan_prefer_wave32());
		/* Standalone lt2_pt_wf_di_vis.comp beats unified SER DI-vis on c40 and keeps
		 * bounce.rgen's launch width tightly bound to total_rays (and Phase 0 specialized
		 * out at pipeline creation). Opt-in via HALO_PT_SER_DI_UNIFIED=1. */
		lt2_pt.ser_di_unified_on = lt2_pt.wavefront && lt2_pt.unified_di_on && cfg->ser_di_unified;
		lt2_pt.stats_on = cfg->stats;
		lt2_pt.spec_max_m = cfg->spec_max_m;
		if (!lt2_pt.ray_sort_on)
		{
			xgpu_vulkan_lt2_buffer_free(lt2_pt.wf_ray_order);
			lt2_pt.wf_ray_order = NULL;
			lt2_pt.wf_ray_order_rays = 0;
		}
		lt2_pt.probe_xy = cfg->probe_xy;
		lt2_pt.regir_on = cfg->regir;
		lt2_pt.wf_stripe_explicit = cfg->wf_stripe_explicit;
		lt2_pt.wf_stripe_rows = cfg->wf_stripe_rows;
		lt2_pt.wavefront_logged = 0;
		lt2_pt.di_valid = lt2_pt.sharc_valid = lt2_pt.gi_valid = lt2_pt.spec_valid = 0;
		if (!lt2_pt.restir_gi_on)
		{
			int k;

			for (k = 0; k < 2; k++)
			{
				xgpu_vulkan_lt2_image_free(lt2_pt.gi_res_pos[k]);
				lt2_pt.gi_res_pos[k] = NULL;
			}
		}
		if (!lt2_pt.restir_spec_on)
		{
			int k;

			for (k = 0; k < 2; k++)
			{
				xgpu_vulkan_lt2_image_free(lt2_pt.spec_res_pos[k]);
				xgpu_vulkan_lt2_image_free(lt2_pt.spec_res_rad[k]);
				lt2_pt.spec_res_pos[k] = lt2_pt.spec_res_rad[k] = NULL;
			}
		}
		if (!lt2_pt.wavefront)
		{
			int k;

			for (k = 0; k < 2; k++)
			{
				xgpu_vulkan_lt2_image_free(lt2_pt.di_res[k]);
				xgpu_vulkan_lt2_image_free(lt2_pt.di_surf[k]);
				xgpu_vulkan_lt2_image_free(lt2_pt.half_surf[k]);
				lt2_pt.di_res[k] = lt2_pt.di_surf[k] = lt2_pt.half_surf[k] = NULL;
			}
			memset(&lt2_pt_native_view, 0, sizeof(lt2_pt_native_view));
			pt_transient_pool_unreserve(PT_TRANSIENT_DI_RES_TEMP);
			pt_transient_pool_unreserve(PT_TRANSIENT_WF_PRIM_RAD);
			pt_transient_pool_unreserve(PT_TRANSIENT_WF_HALF_MAT);
			pt_transient_pool_unreserve(PT_TRANSIENT_WF_INDIRECT_HALF);
			pt_transient_pool_unreserve(PT_TRANSIENT_RR_PRE_TRANSP);
			lt2_pt.di_res_temp = lt2_pt.wf_prim_rad = lt2_pt.wf_indirect_half = lt2_pt.rr_pre_transp = NULL;
			for (k = 0; k < 4; ++k)
			{
				xgpu_vulkan_lt2_buffer_free(lt2_pt.probe[k]);
				lt2_pt.probe[k] = NULL;
				lt2_pt.probe_serial[k] = 0;
				xgpu_vulkan_lt2_buffer_free(lt2_pt.vis_rb[k]);
				lt2_pt.vis_rb[k] = NULL;
				lt2_pt.vis_rb_serial[k] = 0;
				lt2_pt.vis_rb_probed[k] = 0;
				xgpu_vulkan_lt2_buffer_free(lt2_pt.stats_rb[k]);
				lt2_pt.stats_rb[k] = NULL;
				lt2_pt.stats_rb_serial[k] = 0;
			}
			lt2_pt.stats_frame_count = 0;
			memset(lt2_pt.stats_accum, 0, sizeof(lt2_pt.stats_accum));
			lt2_pt.sun_absent_frames = 0;
			lt2_pt.sun_absent_this_frame = 0;
			lt2_pt.sun_probe_frame = 0;
			xgpu_vulkan_lt2_buffer_free(lt2_pt.wf_counts);
			xgpu_vulkan_lt2_buffer_free(lt2_pt.wf_pixel_map);
			xgpu_vulkan_lt2_buffer_free(lt2_pt.wf_rays);
			xgpu_vulkan_lt2_buffer_free(lt2_pt.wf_ray_order);
			xgpu_vulkan_lt2_buffer_free(lt2_pt.wf_hits);
			xgpu_vulkan_lt2_buffer_free(lt2_pt.wf_model_meta);
			xgpu_vulkan_lt2_buffer_free(lt2_pt.wf_results);
			xgpu_vulkan_lt2_buffer_free(lt2_pt.sharc);
			xgpu_vulkan_lt2_buffer_free(lt2_pt.lamp_grid);
			xgpu_vulkan_lt2_buffer_free(lt2_pt.regir);
			xgpu_vulkan_lt2_buffer_free(lt2_pt.regir_cell_pvs);
			xgpu_vulkan_lt2_buffer_free(lt2_pt.regir_vis[0]);
			xgpu_vulkan_lt2_buffer_free(lt2_pt.regir_vis[1]);
			xgpu_vulkan_lt2_buffer_free(lt2_pt.hot_lamps);
			lt2_pt.wf_counts = lt2_pt.wf_pixel_map = lt2_pt.wf_rays = lt2_pt.wf_ray_order = lt2_pt.wf_hits = lt2_pt.wf_model_meta =
				lt2_pt.wf_results = lt2_pt.sharc = lt2_pt.lamp_grid = lt2_pt.regir = lt2_pt.regir_cell_pvs = lt2_pt.hot_lamps = NULL;
			lt2_pt.hot_lamps_src = NULL;
			lt2_pt.hot_lamps_valid = 0;
			lt2_pt.hot_lamps_cap = lt2_pt.hot_lamps_count = 0;
			lt2_pt.hot_lamps_generation = 0;
			lt2_pt.regir_vis[0] = lt2_pt.regir_vis[1] = lt2_pt.regir_async_vis_buf = NULL;
			lt2_pt.regir_vis_parity = lt2_pt.regir_vis_valid = lt2_pt.regir_vis_window_frames = lt2_pt.regir_pvs_valid = 0;
			lt2_pt.regir_async_has_pvs = 0;
			lt2_pt.regir_async_pvs_gen = lt2_pt.regir_pvs_gen = 0;
			lt2_pt.wf_stripe_pixels = lt2_pt.wf_stripe_rays = lt2_pt.wf_stripe_hits = lt2_pt.wf_ray_order_rays = 0;
			lt2_pt.di_valid = lt2_pt.sharc_valid = lt2_pt.lamp_grid_valid = lt2_pt.lamp_grid_slice = 0;
			lt2_pt.lamp_grid_c0_valid = lt2_pt.lamp_grid_c0_building = lt2_pt.lamp_grid_c0_slice = lt2_pt.lamp_grid_c0_slot = 0;
			lt2_pt.lamp_grid_fast = lt2_pt.sharc_adapt_frames = 0;
			lt2_pt.sharc_async_pending = lt2_pt.regir_async_pending = 0;
			lt2_pt.regir_async_in_flight = lt2_pt.regir_async_ready = 0;
			lt2_pt.regir_inline_valid = lt2_pt.regir_inline_age = 0;
			lt2_pt.lamp_grid_c0_center[0] = lt2_pt.lamp_grid_c0_center[1] = lt2_pt.lamp_grid_c0_center[2] = 0.0f;
			lt2_pt.lamp_grid_c0_build_min[0] = lt2_pt.lamp_grid_c0_build_min[1] = lt2_pt.lamp_grid_c0_build_min[2] = 0.0f;
			lt2_pt.lamp_grid_generation = 0;
		}
		if (lt2_pt.enabled && !lt2_pt.samples)
			host_logf(HOST_LOG_INFO, "vulkan: source-lit path tracing enabled, automatic 1/2/3 samples, %d bounce(s), playable%s",
				lt2_pt.bounces, lt2_pt.wavefront ? " (wavefront + ReSTIR DI)" : "");
		else if (lt2_pt.enabled)
			host_logf(HOST_LOG_INFO, "vulkan: source-lit path tracing enabled, %d sample(s), %d bounce(s), %s%s",
				lt2_pt.samples, lt2_pt.bounces, lt2_pt.reference ? "raw reference" : "playable",
				lt2_pt.wavefront ? " (wavefront + ReSTIR DI)" : "");
	}
	return lt2_pt.enabled && xgpu_vulkan_lt_mode() != 0;
}

int xgpu_vulkan_pt_sources_only(void)
{
	return xgpu_vulkan_pt_on() && !lt2_pt.replay_views;
}

int xgpu_vulkan_pt_wavefront(void)
{
	return xgpu_vulkan_pt_on() && lt2_pt.wavefront;
}

int xgpu_vulkan_lt2_pt_native_gbuffer_wanted(void)
{
	/* Unify all scale==1 Path Tracing (Fast Wavefront PT, Photo Mode Unbiased, and
	 * HALO_PT_REFERENCE=1) onto the canonical VisBuf + pt_eval_canonical_pbr G-buffer
	 * so Fast PT and Unbiased PT evaluate the exact same surface BRDF, differing only
	 * in light transport and denoising. */
	return xgpu_vulkan_pt_on() && pt_config_get()->lt2_scale <= 1;
}

int xgpu_vulkan_lt2_pt_native_gbuffer(void)
{
	return xgpu_vulkan_lt2_pt_native_gbuffer_wanted() && xgpu_vulkan_lt2_bake_lattice() != 0;
}

uint32_t xgpu_vulkan_lt2_pt_native_flags(void)
{
	uint32_t flags = 0u;

	if (!lt2_pt.reference)
		flags |= 1u; /* playable */
	if (lt2_pt.rough_spec_fold_on)
		flags |= 2u; /* rough_spec_fold */
	return flags;
}

struct xgpu_vulkan_buffer *xgpu_vulkan_lt2_pt_lamp_grid(void)
{
	struct xgpu_vulkan_buffer *bvh = xgpu_vulkan_lt2_bake_lamp_bvh();

	if (bvh)
		return bvh;
	return (lt2_pt.lamp_grid && (lt2_pt.lamp_grid_valid || lt2_pt.lamp_grid_c0_valid) &&
		lt2_pt.lamp_grid_generation == xgpu_vulkan_lt2_bake_grid_generation()) ? lt2_pt.lamp_grid : NULL;
}

struct xgpu_vulkan_buffer *xgpu_vulkan_lt2_pt_regir(void)
{
	return (lt2_pt.regir_on && lt2_pt.regir) ? lt2_pt.regir : NULL;
}

struct xgpu_vulkan_buffer *xgpu_vulkan_lt2_pt_wf_counts(void)
{
	return (lt2_pt.wf_ran_this_frame && lt2_pt.wf_counts) ? lt2_pt.wf_counts : NULL;
}

int xgpu_vulkan_lt2_pt_wf_scratch(struct xgpu_vulkan_buffer **counts,
	struct xgpu_vulkan_buffer **rays, struct xgpu_vulkan_buffer **hits, uint32_t *max_rays)
{
	if (!lt2_pt.wf_ran_this_frame || !lt2_pt.wf_counts || !lt2_pt.wf_rays || !lt2_pt.wf_hits || !lt2_pt.wf_stripe_rays)
		return 0;
	if (counts)
		*counts = lt2_pt.wf_counts;
	if (rays)
		*rays = lt2_pt.wf_rays;
	if (hits)
		*hits = lt2_pt.wf_hits;
	if (max_rays)
		*max_rays = lt2_pt.wf_stripe_rays;
	return 1;
}

void xgpu_vulkan_lt2_compose_target(struct xgpu_vulkan_image *into, int clear)
{
	lt2_pt.compose_into = into;
	lt2_pt.compose_clear = clear != 0;
}

void xgpu_vulkan_lt2_keep_spec_half(int keep)
{
	lt2_pt.keep_spec_half = keep != 0;
}

int xgpu_vulkan_lt2_composed_inline(void)
{
	return lt2_pt.composed_in_lt2;
}

int xgpu_vulkan_lt2_pt_linear_hdr(void)
{
	return lt2_pt.linear_hdr_this_frame;
}

int xgpu_vulkan_lt2_pt_unbiased(void)
{
	return lt2_pt.reference || lt2_photo_mode.active;
}

int xgpu_vulkan_lt2_pt_spec_half_unwritten(void)
{
	return lt2_pt.spec_half_unwritten;
}

struct xgpu_vulkan_image *xgpu_vulkan_lt2_pt_rr_diffuse(void)
{
	return lt2_pt.rr_guides_ready_this_frame ? lt2_pt.rr_guides[1] : NULL;
}

struct xgpu_vulkan_image *xgpu_vulkan_lt2_pt_rr_specular(void)
{
	return lt2_pt.rr_guides_ready_this_frame ? lt2_pt.rr_guides[2] : NULL;
}

static struct xgpu_vulkan_image *pt_decal_light;

void xgpu_vulkan_lt2_set_decal_light(struct xgpu_vulkan_image *decal_light)
{
	pt_decal_light = decal_light;
}

struct xgpu_vulkan_image *xgpu_vulkan_lt2_decal_light(void)
{
	return pt_decal_light;
}

int xgpu_vulkan_lt2_on(void)
{
	static unsigned seen;

	int on = xgpu_vulkan_lt_mode() != 0;

	/* (the ray-traced lighting is lt2: on while the game sends its light
	lists, xgpu_vulkan_lt_mode; the view read again each time the settings
	change, and said with the lighting's turning on) */
	if (xgpu_vulkan_lt2_settings_fresh(&seen) || on != lt2_state.on)
	{
		const struct pt_config *cfg = pt_config_get();
		static const char *const views[] = { "none", "vis", "still", "direct", "movers", "reflect", "lights", "volume",
			"upsample", "pose" };

		lt2_state.on = on;
		lt2_state.view = cfg->lt2_view;
		lt2_state.cycle_hold = cfg->lt2_cycle_hold;
		if (lt2_state.on)
			host_logf(HOST_LOG_INFO, "vulkan: the ray-traced lighting (lt2)%s%s%s", lt2_state.view ? ", view " : "",
				lt2_state.view ? views[lt2_state.view] : "", lt2_state.cycle_hold ? ", every view in turn" : "");
	}
	return lt2_state.on;
}

int xgpu_vulkan_lt2_view(void)
{
	(void)xgpu_vulkan_lt2_on();
	if (lt2_state.cycle_hold)
		return (int)((lt2_state.cycle_frames / lt2_state.cycle_hold) % (LT2_VIEW_VOLUME + 1));
	return lt2_state.view;
}

void xgpu_vulkan_lt2_weather_set(const struct xgpu_world_rt_weather *weather)
{
	if (!weather)
	{
		memset(&lt2_state.weather, 0, sizeof(lt2_state.weather));
		lt2_state.weather_active = 0;
		lt2_state.sky_pvs_culled = 0;
		return;
	}
	lt2_state.sky_pvs_culled = ((weather->flags & XGPU_WORLD_RT_WEATHER_FLAG_SKY_VALID) != 0u) &&
		((weather->flags & XGPU_WORLD_RT_WEATHER_FLAG_SKY_VISIBLE) == 0u);
	if (weather->kind == XGPU_WORLD_RT_WEATHER_NONE)
	{
		memset(&lt2_state.weather, 0, sizeof(lt2_state.weather));
		lt2_state.weather.flags = weather->flags;
		lt2_state.weather_active = 0;
		return;
	}
	lt2_state.weather = *weather;
	lt2_state.weather_active = 1;
}

int xgpu_vulkan_lt2_weather_kind(void)
{
	return (lt2_state.weather_active && !lt2_state.sky_pvs_culled) ? (int)lt2_state.weather.kind : 0;
}

int xgpu_vulkan_lt2_sky_pvs_culled(void)
{
	return lt2_state.sky_pvs_culled;
}

int xgpu_vulkan_lt2_sun_absent(void)
{
	return lt2_pt.sun_absent_this_frame;
}

/* ---------- the layout, made once */

int lt2_core_make(void)
{
	struct xgpu_vulkan_fsr_device device;
	VkDescriptorSetLayoutBinding bindings[9];
	VkDescriptorSetLayoutCreateInfo layout_info;
	VkDescriptorSetLayout layouts[2];
	VkPipelineLayoutCreateInfo pipeline_info;
	VkPushConstantRange push;
	VkSamplerCreateInfo sampler_info;
	struct xgpu_vulkan_image_description description;
	int k;

	if (lt2_state.made || lt2_state.failed)
		return lt2_state.made;
	lt2_state.failed = 1;
	xgpu_vulkan_lt2_device(&device);
	lt2_state.device = device.device;
	lt2_state.cache = device.cache;
	lt2_state.local_vram = 0;
	lt2_state.max_storage_buffer_range = device.max_storage_buffer_range;
	for (k = 0; k < (int)device.memory.memoryHeapCount; k++)
	{
		if (device.memory.memoryHeaps[k].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
			lt2_state.local_vram += device.memory.memoryHeaps[k].size;
	}
#define X(name) lt2_state.name = (PFN_##name)device.get_device_proc_addr(device.device, #name); if (!lt2_state.name) return 0;
	LT2_FUNCTIONS(X)
#undef X
	lt2_state.push_stages = VK_SHADER_STAGE_COMPUTE_BIT;
#if defined(VK_KHR_ray_tracing_pipeline) && defined(VK_NV_ray_tracing_invocation_reorder)
	{
		struct xgpu_vulkan_capabilities caps;

		xgpu_vulkan_capabilities(&caps);
		if (caps.ray_tracing_ser)
		{
			lt2_state.vkCreateRayTracingPipelinesKHR = (PFN_vkCreateRayTracingPipelinesKHR)
				device.get_device_proc_addr(device.device, "vkCreateRayTracingPipelinesKHR");
			lt2_state.vkGetRayTracingShaderGroupHandlesKHR = (PFN_vkGetRayTracingShaderGroupHandlesKHR)
				device.get_device_proc_addr(device.device, "vkGetRayTracingShaderGroupHandlesKHR");
			lt2_state.vkCmdTraceRaysIndirectKHR = (PFN_vkCmdTraceRaysIndirectKHR)
				device.get_device_proc_addr(device.device, "vkCmdTraceRaysIndirectKHR");
			if (lt2_state.vkCreateRayTracingPipelinesKHR && lt2_state.vkGetRayTracingShaderGroupHandlesKHR &&
				lt2_state.vkCmdTraceRaysIndirectKHR)
				lt2_state.push_stages |= VK_SHADER_STAGE_RAYGEN_BIT_KHR | VK_SHADER_STAGE_ANY_HIT_BIT_KHR |
					VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR | VK_SHADER_STAGE_MISS_BIT_KHR;
		}
	}
#endif
	if (!xgpu_vulkan_rt_hit_layout())
		return 0;
	memset(bindings, 0, sizeof(bindings));
	for (k = 0; k < 9; k++)
	{
		bindings[k].binding = (uint32_t)k;
		bindings[k].descriptorCount = 1;
		bindings[k].stageFlags = lt2_state.push_stages;
	}
	/* (the uniforms at a dynamic offset: a set kept for its slots serves
	every frame's uniforms) */
	bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
	bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
	bindings[2].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
	bindings[2].descriptorCount = LT2_IMAGES;
	bindings[3].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
	bindings[3].descriptorCount = LT2_IMAGES;
	bindings[4].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
	bindings[4].descriptorCount = LT2_IMAGES;
	bindings[5].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
	bindings[5].descriptorCount = LT2_IMAGES;
	bindings[6].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	bindings[6].descriptorCount = LT2_BUFFERS;
	bindings[7].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
	bindings[8].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
	memset(&layout_info, 0, sizeof(layout_info));
	layout_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	layout_info.bindingCount = 9;
	layout_info.pBindings = bindings;
	if (lt2_state.vkCreateDescriptorSetLayout(lt2_state.device, &layout_info, NULL, &lt2_state.layout) != VK_SUCCESS)
		return 0;
	layouts[0] = lt2_state.layout;
	layouts[1] = xgpu_vulkan_rt_hit_layout();
	memset(&push, 0, sizeof(push));
	push.stageFlags = lt2_state.push_stages;
	push.size = LT2_OWN_BYTES;
	memset(&pipeline_info, 0, sizeof(pipeline_info));
	pipeline_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	pipeline_info.setLayoutCount = 2;
	pipeline_info.pSetLayouts = layouts;
	pipeline_info.pushConstantRangeCount = 1;
	pipeline_info.pPushConstantRanges = &push;
	if (lt2_state.vkCreatePipelineLayout(lt2_state.device, &pipeline_info, NULL, &lt2_state.pipeline_layout) != VK_SUCCESS)
		return 0;
	memset(&sampler_info, 0, sizeof(sampler_info));
	sampler_info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
	sampler_info.magFilter = sampler_info.minFilter = VK_FILTER_LINEAR;
	sampler_info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
	sampler_info.addressModeU = sampler_info.addressModeV = sampler_info.addressModeW =
		VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampler_info.maxLod = 16.0f;
	if (lt2_state.vkCreateSampler(lt2_state.device, &sampler_info, NULL, &lt2_state.sampler) != VK_SUCCESS)
		return 0;
	for (k = 0; k < LT2_POOLS; k++)
	{
		VkDescriptorPoolSize sizes[5];
		VkDescriptorPoolCreateInfo pool_info;

		sizes[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
		sizes[0].descriptorCount = LT2_POOL_SETS;
		sizes[1].type = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
		sizes[1].descriptorCount = LT2_POOL_SETS * 2;
		sizes[2].type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
		sizes[2].descriptorCount = LT2_POOL_SETS * LT2_IMAGES * 2;
		sizes[3].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
		sizes[3].descriptorCount = LT2_POOL_SETS * LT2_IMAGES * 2;
		sizes[4].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		sizes[4].descriptorCount = LT2_POOL_SETS * LT2_BUFFERS;
		memset(&pool_info, 0, sizeof(pool_info));
		pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
		pool_info.maxSets = LT2_POOL_SETS;
		pool_info.poolSizeCount = 5;
		pool_info.pPoolSizes = sizes;
		/* (the sampler's) */
		{
			VkDescriptorPoolSize all[6];

			memcpy(all, sizes, sizeof(sizes));
			all[5].type = VK_DESCRIPTOR_TYPE_SAMPLER;
			all[5].descriptorCount = LT2_POOL_SETS;
			pool_info.poolSizeCount = 6;
			pool_info.pPoolSizes = all;
			if (lt2_state.vkCreateDescriptorPool(lt2_state.device, &pool_info, NULL, &lt2_state.pools[k]) != VK_SUCCESS)
				return 0;
		}
	}
	/* (the kept sets' pool: sized to LT2_CACHE, falling back to 512 on small devices) */
	{
		int cap;

		lt2_state.cache_cap = 0;
		for (cap = LT2_CACHE; cap >= 512 && !lt2_state.cache_cap; cap = (cap == 512) ? 0 : 512)
		{
			VkDescriptorPoolSize sizes[6];
			VkDescriptorPoolCreateInfo pool_info;

			sizes[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
			sizes[0].descriptorCount = (uint32_t)cap;
			sizes[1].type = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
			sizes[1].descriptorCount = (uint32_t)cap * 2u;
			sizes[2].type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
			sizes[2].descriptorCount = (uint32_t)cap * LT2_IMAGES * 2u;
			sizes[3].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
			sizes[3].descriptorCount = (uint32_t)cap * LT2_IMAGES * 2u;
			sizes[4].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
			sizes[4].descriptorCount = (uint32_t)cap * LT2_BUFFERS;
			sizes[5].type = VK_DESCRIPTOR_TYPE_SAMPLER;
			sizes[5].descriptorCount = (uint32_t)cap;
			memset(&pool_info, 0, sizeof(pool_info));
			pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
			pool_info.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
			pool_info.maxSets = (uint32_t)cap;
			pool_info.poolSizeCount = 6;
			pool_info.pPoolSizes = sizes;
			if (lt2_state.vkCreateDescriptorPool(lt2_state.device, &pool_info, NULL, &lt2_state.cache_pool) == VK_SUCCESS)
				lt2_state.cache_cap = cap;
		}
		if (!lt2_state.cache_cap)
			return 0;
	}
	/* (persistent descriptor sets updated in place via targeted slot diffs when idle;
	avoids full 381-descriptor rewrites and transient pool churn across all GPUs) */
	{
		lt2_state.persistent_enabled = 0;
		if (pt_config_get()->persistent_desc)
		{
			VkDescriptorPoolSize sizes[6];
			VkDescriptorPoolCreateInfo pool_info;

			sizes[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
			sizes[0].descriptorCount = LT2_PERSISTENT_SETS;
			sizes[1].type = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
			sizes[1].descriptorCount = LT2_PERSISTENT_SETS * 2u;
			sizes[2].type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
			sizes[2].descriptorCount = LT2_PERSISTENT_SETS * LT2_IMAGES * 2u;
			sizes[3].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
			sizes[3].descriptorCount = LT2_PERSISTENT_SETS * LT2_IMAGES * 2u;
			sizes[4].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
			sizes[4].descriptorCount = LT2_PERSISTENT_SETS * LT2_BUFFERS;
			sizes[5].type = VK_DESCRIPTOR_TYPE_SAMPLER;
			sizes[5].descriptorCount = LT2_PERSISTENT_SETS;
			memset(&pool_info, 0, sizeof(pool_info));
			pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
			pool_info.maxSets = LT2_PERSISTENT_SETS;
			pool_info.poolSizeCount = 6;
			pool_info.pPoolSizes = sizes;
			if (lt2_state.vkCreateDescriptorPool(lt2_state.device, &pool_info, NULL, &lt2_state.persistent_pool) == VK_SUCCESS)
			{
				VkDescriptorSetLayout set_layouts[LT2_PERSISTENT_SETS];
				VkDescriptorSet sets[LT2_PERSISTENT_SETS];
				VkDescriptorSetAllocateInfo alloc;

				for (k = 0; k < LT2_PERSISTENT_SETS; k++)
					set_layouts[k] = lt2_state.layout;
				memset(&alloc, 0, sizeof(alloc));
				alloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
				alloc.descriptorPool = lt2_state.persistent_pool;
				alloc.descriptorSetCount = LT2_PERSISTENT_SETS;
				alloc.pSetLayouts = set_layouts;
				if (lt2_state.vkAllocateDescriptorSets(lt2_state.device, &alloc, sets) == VK_SUCCESS)
				{
					for (k = 0; k < LT2_PERSISTENT_SETS; k++)
					{
						memset(&lt2_state.persistent[k], 0, sizeof(lt2_state.persistent[k]));
						lt2_state.persistent[k].set = sets[k];
					}
					lt2_state.persistent_enabled = 1;
				}
			}
		}
	}
	/* (the stand-ins: 1x1, zeros, sampled and storage) */
	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COMPUTE;
	description.width = description.height = 1;
	description.depth_or_layers = description.levels = 1;
	description.format = XGPU_VULKAN_FORMAT_RGBA16F;
	xgpu_vulkan_image_async_hint(1);
	lt2_state.blank_float = xgpu_vulkan_image_create(&description);
	description.format = XGPU_VULKAN_FORMAT_RGBA32_UINT;
	lt2_state.blank_uint = xgpu_vulkan_image_create(&description);
	xgpu_vulkan_image_async_hint(0);
	xgpu_vulkan_buffer_async_hint(1);
	lt2_state.blank_buffer = xgpu_vulkan_buffer_create_device(256);
	lt2_state.uniforms_buf = xgpu_vulkan_buffer_create_dynamic((uint32_t)sizeof(struct xgpu_vulkan_lt2_common),
		VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
	lt2_state.uniforms_handle = lt2_state.uniforms_buf && xgpu_vulkan_buffer_is_direct(lt2_state.uniforms_buf) ?
		xgpu_vulkan_buffer_handle(lt2_state.uniforms_buf) : VK_NULL_HANDLE;
	xgpu_vulkan_buffer_async_hint(0);
	/* 64x128 RGBA8 Ulichney Void-and-Cluster spatial blue noise (8 independent channels);
	 * CONCURRENT when async compute images are available so Window-2 volumetric_blasts reads it directly. */
	description.width = 64;
	description.height = 128;
	description.format = XGPU_VULKAN_FORMAT_RGBA8;
	xgpu_vulkan_image_async_hint(1);
	lt2_state.blue_noise = xgpu_vulkan_image_create(&description);
	xgpu_vulkan_image_async_hint(0);
	if (!lt2_state.blank_float || !lt2_state.blank_uint || !lt2_state.blank_buffer || !lt2_state.blue_noise)
		return 0;
	xgpu_vulkan_image_upload(lt2_state.blue_noise, 0, 0, 0, 0, 0, 64, 128, 1, lt2_blue_noise_rgba8, 64 * 4, 64 * 128 * 4);
	lt2_state.failed = 0;
	lt2_state.made = 1;
	return 1;
}

/* whether an image's texels are unsigned integers (the uint arrays') */
static int lt2_uint(const struct xgpu_vulkan_image *image)
{
	VkFormat format = xgpu_vulkan_image_format(image);

	return format == VK_FORMAT_R32G32B32A32_UINT || format == VK_FORMAT_R32G32_UINT || format == VK_FORMAT_R32_UINT ||
		format == VK_FORMAT_R16G16B16A16_UINT || format == VK_FORMAT_R8G8B8A8_UINT || format == VK_FORMAT_R8_UINT;
}

/* ---------- kernels */

/* kernel k's pipeline made from module: a stamp given where it was made
from another before (a reload's words drawn from now) */
static void lt2_kernel_drawn(int k, VkShaderModule module)
{
	if (lt2_state.kernels[k].drawn && lt2_state.kernels[k].drawn != module)
		lt2_state.kernels[k].stamp = ++lt2_state.stamps;
	lt2_state.kernels[k].drawn = module;
	if (xgpu_vulkan_pipeline_stats_on())
		xgpu_vulkan_pipeline_stats_log(lt2_state.kernels[k].pipeline, lt2_state.kernels[k].source);
}

unsigned xgpu_vulkan_lt2_kernels_stamp(const char *const *sources, int count)
{
	unsigned most = 0;
	int k, s;

	for (s = 0; s < count; s++)
		for (k = 0; k < LT2_KERNELS_MOST && lt2_state.kernels[k].source; k++)
			if (!strcmp(lt2_state.kernels[k].source, sources[s]) && lt2_state.kernels[k].stamp > most)
				most = lt2_state.kernels[k].stamp;
	return most;
}

/* a map's preparation's kernels being made on threads of their own
(xgpu_vulkan_lt2_kernel_prepare, below) */
#define LT2_PREPARE_THREADS_MOST 24
static struct
{
	int batching;
	int kernels[LT2_KERNELS_MOST];
	int count;
	int skipped;
	int next, done, stop;
	/* (threads started and not yet joined; 1 while they make the batch) */
	int running;
	pthread_t threads[LT2_PREPARE_THREADS_MOST];
	VkPipelineCache worker_caches[LT2_PREPARE_THREADS_MOST];
	unsigned char worker_dirty[LT2_PREPARE_THREADS_MOST];
	int started;
	struct timespec began;
	int said_classic;
} lt2_prepare_batch;
/* (by kernel: in the batch the threads are making) */
static unsigned char lt2_prepare_queued[LT2_KERNELS_MOST];

/* Parse optional "@<hex>" specialization suffix on a kernel key (e.g. "lt2_pt_wf_di_unified.comp@2")
 * so multiple specialized VkPipelines share one compiled SPIR-V VkShaderModule with dead branches
 * eliminated at driver compile time. */
static int lt2_kernel_parse_spec(const char *key, char *base, size_t base_cap, uint32_t *spec_flags)
{
	const char *at = key ? strchr(key, '@') : NULL;
	size_t len;

	if (spec_flags)
		*spec_flags = 0u;
	if (!at)
	{
		if (base && base_cap)
			snprintf(base, base_cap, "%s", key ? key : "");
		return 0;
	}
	len = (size_t)(at - key);
	if (base && base_cap)
	{
		if (len >= base_cap)
			len = base_cap - 1u;
		memcpy(base, key, len);
		base[len] = '\0';
	}
	if (spec_flags)
		*spec_flags = (uint32_t)strtoul(at + 1, NULL, 16);
	return 1;
}

/* On AMD RDNA (Vulkan 1.3 subgroupSizeControl), request Wave32 on divergent ray-query
 * and BVH-traversal compute shaders to halve ray-tail divergence stalls and improve VGPR
 * occupancy in LPDDR5X (can be disabled via HALO_VK_WAVE32=0 for A/B testing). */
static void lt2_stage_wave32_setup(const char *base_name, VkPipelineShaderStageCreateInfo *stage,
	VkPipelineShaderStageRequiredSubgroupSizeCreateInfo *sg_info)
{
	if (!xgpu_vulkan_prefer_wave32() || !base_name || !stage || !sg_info)
		return;
	if (pt_kernel_wants_wave32(base_name))
	{
		memset(sg_info, 0, sizeof(*sg_info));
		sg_info->sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO;
		sg_info->requiredSubgroupSize = 32u;
		sg_info->pNext = (void *)stage->pNext;
		stage->pNext = sg_info;
	}
}

int lt2_core_kernel_index(const char *kernel, int make)
{
	int k;

	for (k = 0; k < LT2_KERNELS_MOST && lt2_state.kernels[k].source; k++)
		if (!strcmp(lt2_state.kernels[k].source, kernel))
			break;
	if (k == LT2_KERNELS_MOST)
		return -1;
	if (!lt2_state.kernels[k].source)
	{
		if (!make)
			return -1;
		snprintf(lt2_state.kernels[k].source_storage, sizeof(lt2_state.kernels[k].source_storage), "%s", kernel);
		lt2_state.kernels[k].source = lt2_state.kernels[k].source_storage;
	}
	/* (one the preparation's threads are making: none until they are done,
	never made again here meanwhile: lt2_prepare_batch) */
	if (lt2_prepare_queued[k] && __atomic_load_n(&lt2_prepare_batch.running, __ATOMIC_ACQUIRE))
		return -1;
	if (!lt2_state.kernels[k].pipeline && make && lt2_core_make())
	{
		VkComputePipelineCreateInfo info;
		VkPipelineShaderStageRequiredSubgroupSizeCreateInfo sg_info;
		VkSpecializationMapEntry spec_entry;
		VkSpecializationInfo spec_info;
		char base_name[128];
		uint32_t spec_flags = 0u;
		int has_spec = lt2_kernel_parse_spec(kernel, base_name, sizeof(base_name), &spec_flags);

		lt2_state.kernels[k].module = xgpu_vulkan_lt2_kernel(base_name);
		if (!lt2_state.kernels[k].module)
		{
			host_logf(HOST_LOG_WARN, "vulkan: lt2: no kernel %s", kernel);
			return -1;
		}
		memset(&info, 0, sizeof(info));
		info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
		if (xgpu_vulkan_pipeline_stats_on())
			info.flags |= VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
		info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
		info.stage.module = lt2_state.kernels[k].module;
		info.stage.pName = "main";
		lt2_stage_wave32_setup(base_name, &info.stage, &sg_info);
		if (has_spec)
		{
			memset(&spec_entry, 0, sizeof(spec_entry));
			memset(&spec_info, 0, sizeof(spec_info));
			spec_entry.constantID = 0u;
			spec_entry.offset = 0u;
			spec_entry.size = sizeof(spec_flags);
			spec_info.mapEntryCount = 1u;
			spec_info.pMapEntries = &spec_entry;
			spec_info.dataSize = sizeof(spec_flags);
			spec_info.pData = &spec_flags;
			info.stage.pSpecializationInfo = &spec_info;
		}
		info.layout = lt2_state.pipeline_layout;
		{
			VkPipelineCache c = xgpu_vulkan_pipeline_stats_on() ? VK_NULL_HANDLE : lt2_state.cache;
			VkResult res;

			if (c)
				xgpu_vulkan_pipeline_cache_rdlock();
			res = lt2_state.vkCreateComputePipelines(lt2_state.device, c,
				1, &info, NULL, &lt2_state.kernels[k].pipeline);
			if (c)
				xgpu_vulkan_pipeline_cache_rdunlock();
			if (res != VK_SUCCESS)
			{
				/* (a reload's file whose pipeline cannot be made: the build's
				own kernel kept) */
				VkShaderModule built_in = xgpu_vulkan_lt2_kernel_built_in(base_name);
				VkResult fallback_res = VK_ERROR_UNKNOWN;

				lt2_state.kernels[k].pipeline = VK_NULL_HANDLE;
				info.stage.module = built_in;
				if (built_in && built_in != lt2_state.kernels[k].module)
				{
					if (c)
						xgpu_vulkan_pipeline_cache_rdlock();
					fallback_res = lt2_state.vkCreateComputePipelines(lt2_state.device, c,
						1, &info, NULL, &lt2_state.kernels[k].pipeline);
					if (c)
						xgpu_vulkan_pipeline_cache_rdunlock();
				}
				if (fallback_res == VK_SUCCESS)
				{
					host_logf(HOST_LOG_WARN, "vulkan: lt2: kernel %s: the reload's pipeline not made: built in", kernel);
					lt2_state.kernels[k].module = built_in;
					lt2_kernel_drawn(k, built_in);
					return k;
				}
				host_logf(HOST_LOG_WARN, "vulkan: lt2: kernel %s: its pipeline not made", kernel);
				lt2_state.kernels[k].pipeline = VK_NULL_HANDLE;
				return -1;
			}
		}
		lt2_kernel_drawn(k, lt2_state.kernels[k].module);
	}
	return lt2_state.kernels[k].pipeline ? k : -1;
}

/* the thread of a reload's pipelines (lt2.making): each made from its new
module; a pipeline cache is safe to share across threads (the render thread's
are made in it meanwhile) */
static void *lt2_kernels_making(void *unused)
{
	int k;

	(void)unused;
	for (k = 0; k < lt2_state.making_count; k++)
	{
		VkComputePipelineCreateInfo info;
		VkPipelineShaderStageRequiredSubgroupSizeCreateInfo sg_info;
		VkSpecializationMapEntry spec_entry;
		VkSpecializationInfo spec_info;
		char base_name[128];
		uint32_t spec_flags = 0u;
		int idx = lt2_state.making[k].index;
		int has_spec = lt2_kernel_parse_spec(lt2_state.kernels[idx].source, base_name, sizeof(base_name), &spec_flags);

		memset(&info, 0, sizeof(info));
		info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
		if (xgpu_vulkan_pipeline_stats_on())
			info.flags |= VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
		info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
		info.stage.module = lt2_state.making[k].module;
		info.stage.pName = "main";
		lt2_stage_wave32_setup(base_name, &info.stage, &sg_info);
		if (has_spec)
		{
			memset(&spec_entry, 0, sizeof(spec_entry));
			memset(&spec_info, 0, sizeof(spec_info));
			spec_entry.constantID = 0u;
			spec_entry.offset = 0u;
			spec_entry.size = sizeof(spec_flags);
			spec_info.mapEntryCount = 1u;
			spec_info.pMapEntries = &spec_entry;
			spec_info.dataSize = sizeof(spec_flags);
			spec_info.pData = &spec_flags;
			info.stage.pSpecializationInfo = &spec_info;
		}
		info.layout = lt2_state.pipeline_layout;
		{
			VkPipelineCache c = xgpu_vulkan_pipeline_stats_on() ? VK_NULL_HANDLE : lt2_state.cache;
			VkResult res;

			if (c)
				xgpu_vulkan_pipeline_cache_rdlock();
			res = lt2_state.vkCreateComputePipelines(lt2_state.device, c,
				1, &info, NULL, &lt2_state.making[k].pipeline);
			if (c)
				xgpu_vulkan_pipeline_cache_rdunlock();
			if (res != VK_SUCCESS)
				lt2_state.making[k].pipeline = VK_NULL_HANDLE;
		}
	}
	__atomic_store_n(&lt2_state.making_done, 1, __ATOMIC_RELEASE);
	return NULL;
}

/* a reload's pipelines made (lt2.making) taken in the ones before's place,
those let go of; one line says how many and how long they took apart */
static void lt2_kernels_taken(void)
{
	struct timespec now;
	int k, made = 0;

	lt2_state.making_running = 0;
	for (k = 0; k < lt2_state.making_count; k++)
	{
		int index = lt2_state.making[k].index;

		if (!lt2_state.making[k].pipeline)
		{
			host_logf(HOST_LOG_WARN, "vulkan: lt2: kernel %s: the reload's pipeline not made: the one before kept",
				lt2_state.kernels[index].source);
			continue;
		}
		if (lt2_state.kernels[index].pipeline && lt2_state.dropped_count < (int)(sizeof(lt2_state.dropped) / sizeof(lt2_state.dropped[0])))
		{
			lt2_state.dropped[lt2_state.dropped_count].pipeline = lt2_state.kernels[index].pipeline;
			lt2_state.dropped[lt2_state.dropped_count].serial = xgpu_vulkan_serial();
			lt2_state.dropped_count++;
		}
		lt2_state.kernels[index].pipeline = lt2_state.making[k].pipeline;
		lt2_state.kernels[index].module = lt2_state.making[k].module;
		lt2_kernel_drawn(index, lt2_state.making[k].module);
		made++;
	}
	clock_gettime(CLOCK_MONOTONIC, &now);
	host_logf(HOST_LOG_INFO, "vulkan: lt2: the reload's kernels drawn from this frame: %d of %d changed made "
		"(%.0f ms apart, the ones before drawn meanwhile)", made, lt2_state.making_count,
		(double)(now.tv_sec - lt2_state.making_start.tv_sec) * 1000.0 +
		(double)(now.tv_nsec - lt2_state.making_start.tv_nsec) / 1.0e6);
	lt2_state.making_count = 0;
}

/* a reload's (xgpu_vulkan_lt_shaders_reloads, debug.agent_link's "reload"):
the kernels whose words changed made again from the reload's files apart, on
a thread (lt2_kernels_making), the ones before drawn until all are made; one
not yet made at all is made from the files at its first dispatch; and the
pipelines let go of destroyed once the GPU is done with them */
static void lt2_kernels_reload(void)
{
	uint64_t completed = xgpu_vulkan_completed();
	unsigned reloads = xgpu_vulkan_lt_shaders_reloads();
	int k, kept = 0;

	for (k = 0; k < lt2_state.dropped_count; k++)
	{
		if (lt2_state.dropped[k].serial <= completed && lt2_state.vkDestroyPipeline)
			lt2_state.vkDestroyPipeline(lt2_state.device, lt2_state.dropped[k].pipeline, NULL);
		else
			lt2_state.dropped[kept++] = lt2_state.dropped[k];
	}
	lt2_state.dropped_count = kept;
	if (lt2_state.making_running)
	{
		if (!__atomic_load_n(&lt2_state.making_done, __ATOMIC_ACQUIRE))
			return;
		pthread_join(lt2_state.making_thread, NULL);
		lt2_kernels_taken();
	}
	/* (a reload while one is being made: taken once that one is) */
	if (lt2_state.reloads_seen == reloads)
		return;
	/* (and while a map's preparation's kernels are made on their threads
	(lt2_prepare_batch): taken once they are, so a thread never makes a
	pipeline from a module this reload let go of, nor one left with no module
	named (its stamp then given from none, the reload's kernel never made) */
	if (__atomic_load_n(&lt2_prepare_batch.running, __ATOMIC_ACQUIRE))
		return;
	lt2_state.reloads_seen = reloads;
	lt2_state.making_count = 0;
	for (k = 0; k < LT2_KERNELS_MOST && lt2_state.kernels[k].source; k++)
	{
		VkShaderModule module;

		if (!lt2_state.kernels[k].pipeline)
		{
			/* (none made yet: made from the reload's at its first dispatch) */
			lt2_state.kernels[k].module = VK_NULL_HANDLE;
			continue;
		}
		/* (one whose words are the same kept: a module is the same for the
		same words, xgpu_vulkan_shader) */
		{
			char base_name[128];

			(void)lt2_kernel_parse_spec(lt2_state.kernels[k].source, base_name, sizeof(base_name), NULL);
			module = xgpu_vulkan_lt2_kernel(base_name);
		}
		if (!module || module == lt2_state.kernels[k].module)
			continue;
		lt2_state.making[lt2_state.making_count].index = k;
		lt2_state.making[lt2_state.making_count].module = module;
		lt2_state.making[lt2_state.making_count].pipeline = VK_NULL_HANDLE;
		lt2_state.making_count++;
	}
	if (!lt2_state.making_count)
		return;
	clock_gettime(CLOCK_MONOTONIC, &lt2_state.making_start);
	lt2_state.making_done = 0;
	if (pthread_create(&lt2_state.making_thread, NULL, lt2_kernels_making, NULL) == 0)
	{
		lt2_state.making_running = 1;
		return;
	}
	/* (no thread: made here, this frame) */
	(void)lt2_kernels_making(NULL);
	lt2_kernels_taken();
}

/* A map's preparation's kernels (xgpu_vulkan_lt2_prepare), made on threads
of their own, which no load waits for. Each kernel's pipeline was made where
it was asked for, one after another on the stream's thread, with nothing
drawn meanwhile: lt2's kernels are large (ray queries, the bake's and the
reflections' walks), and where the driver compiles them slowly and the caches
hold none of them (a first start, or the first after an update changed them:
RADV on a Steam Deck), the menu waited on them in turn, the loading screen
stopped. Now the kernels' modules are made on the stream's thread (lt_named
is not shared) and their pipelines on one fewer threads than the processors
(LT2_PREPARE_THREADS_MOST at most), and the map plays meanwhile: lt2 draws
nothing until all are made (xgpu_vulkan_lt2_draw returns 0: the game's own
lighting, as with lt2 off), then draws as before. A pipeline cache is shared
across threads (Vulkan synchronizes one not made externally synchronized); a
kernel whose pipeline a thread could not make is made again in turn as before
(its built-in one, or its warning). A preparation while the threads still
make the one before's waits for them first, drawing the loading screen
(xgpu_vulkan_preparation_serve); the backend's shutdown stops them between
kernels (xgpu_vulkan_lt2_kernels_stop) before the cache is saved. */
static void *lt2_prepare_worker(void *argument)
{
	int slot = (int)(intptr_t)argument;
	VkPipelineCache worker_cache = slot >= 0 && slot < LT2_PREPARE_THREADS_MOST ?
		lt2_prepare_batch.worker_caches[slot] : VK_NULL_HANDLE;
	int capture_stats = xgpu_vulkan_pipeline_stats_on();
	int probe_shared = !capture_stats && worker_cache != VK_NULL_HANDLE && xgpu_vulkan_pipeline_cache_probe_ok();

	for (;;)
	{
		int index;
		VkComputePipelineCreateInfo info;
		VkPipeline pipeline = VK_NULL_HANDLE;
		VkPipelineCache compile_cache;
		int k;

		if (__atomic_load_n(&lt2_prepare_batch.stop, __ATOMIC_ACQUIRE))
			break;
		index = __atomic_fetch_add(&lt2_prepare_batch.next, 1, __ATOMIC_ACQ_REL);
		if (index >= lt2_prepare_batch.count)
			break;
		k = lt2_prepare_batch.kernels[index];
		memset(&info, 0, sizeof(info));
		info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
		if (capture_stats)
			info.flags |= VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
		info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
		info.stage.module = lt2_state.kernels[k].module;
		info.stage.pName = "main";
		{
			VkPipelineShaderStageRequiredSubgroupSizeCreateInfo sg_info;
			VkSpecializationMapEntry spec_entry;
			VkSpecializationInfo spec_info;
			char base_name[128];
			uint32_t spec_flags = 0u;
			int has_spec = lt2_kernel_parse_spec(lt2_state.kernels[k].source, base_name, sizeof(base_name), &spec_flags);

			lt2_stage_wave32_setup(base_name, &info.stage, &sg_info);

			if (has_spec)
			{
				memset(&spec_entry, 0, sizeof(spec_entry));
				memset(&spec_info, 0, sizeof(spec_info));
				spec_entry.constantID = 0u;
				spec_entry.offset = 0u;
				spec_entry.size = sizeof(spec_flags);
				spec_info.mapEntryCount = 1u;
				spec_info.pMapEntries = &spec_entry;
				spec_info.dataSize = sizeof(spec_flags);
				spec_info.pData = &spec_flags;
				info.stage.pSpecializationInfo = &spec_info;
			}
			info.layout = lt2_state.pipeline_layout;
			if (probe_shared && lt2_state.cache)
			{
				VkComputePipelineCreateInfo probe = info;

				probe.flags |= VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
				xgpu_vulkan_pipeline_cache_rdlock();
				if (lt2_state.vkCreateComputePipelines(lt2_state.device, lt2_state.cache, 1, &probe, NULL, &pipeline) != VK_SUCCESS)
					pipeline = VK_NULL_HANDLE;
				xgpu_vulkan_pipeline_cache_rdunlock();
			}
			if (pipeline == VK_NULL_HANDLE)
			{
				compile_cache = capture_stats ? VK_NULL_HANDLE : (worker_cache ? worker_cache : lt2_state.cache);
				if (compile_cache == lt2_state.cache && lt2_state.cache)
				{
					xgpu_vulkan_pipeline_cache_rdlock();
					if (lt2_state.vkCreateComputePipelines(lt2_state.device, compile_cache, 1, &info, NULL, &pipeline) != VK_SUCCESS)
						pipeline = VK_NULL_HANDLE;
					xgpu_vulkan_pipeline_cache_rdunlock();
				}
				else
				{
					if (lt2_state.vkCreateComputePipelines(lt2_state.device, compile_cache, 1, &info, NULL, &pipeline) != VK_SUCCESS)
						pipeline = VK_NULL_HANDLE;
					else if (compile_cache == worker_cache && worker_cache && slot >= 0 && slot < LT2_PREPARE_THREADS_MOST)
						lt2_prepare_batch.worker_dirty[slot] = 1;
				}
			}
		}
		/* (each kernel a thread's alone; read once all are done) */
		lt2_state.kernels[k].pipeline = pipeline;
		__atomic_add_fetch(&lt2_prepare_batch.done, 1, __ATOMIC_ACQ_REL);
	}
	return NULL;
}

/* the batch's threads started, its kernels left to them */
static void lt2_prepare_batch_start(void)
{
	long processors = sysconf(_SC_NPROCESSORS_ONLN);
	int override = pt_config_get()->compile_threads;
	/* Reserve half of logical cores for concurrent graphics GPL compilation
	 * so LT2 compute/RT and graphics compilers stay within <= nproc threads. */
	int wanted = processors > 1 ? (int)(processors / 2) : 1;
	uint32_t ser_done = 0, ser_total = 0;
	int slot, attr_ok;
	pthread_attr_t attr;

	if (!lt2_prepare_batch.count)
		return;
	if (override > 0)
		wanted = override;
	else
	{
		pt_wf_ser_prepare_pending(&ser_done, &ser_total);
		if (ser_total > 0 && wanted > 1)
			wanted--;
	}
	if (wanted < 1)
		wanted = 1;
	if (wanted > LT2_PREPARE_THREADS_MOST)
		wanted = LT2_PREPARE_THREADS_MOST;
	if (wanted > lt2_prepare_batch.count)
		wanted = lt2_prepare_batch.count;
	clock_gettime(CLOCK_MONOTONIC, &lt2_prepare_batch.began);
	lt2_prepare_batch.next = lt2_prepare_batch.done = lt2_prepare_batch.stop = 0;
	lt2_prepare_batch.started = 0;
	lt2_prepare_batch.said_classic = 0;
	memset(lt2_prepare_batch.worker_caches, 0, sizeof(lt2_prepare_batch.worker_caches));
	memset(lt2_prepare_batch.worker_dirty, 0, sizeof(lt2_prepare_batch.worker_dirty));
	for (slot = 0; slot < wanted; slot++)
		lt2_prepare_batch.worker_caches[slot] = xgpu_vulkan_worker_cache_make();
	attr_ok = pthread_attr_init(&attr) == 0;
	if (attr_ok)
	{
#ifdef HALO_ANDROID
		(void)pthread_attr_setstacksize(&attr, 2u << 20);
#else
		(void)pthread_attr_setstacksize(&attr, 4u << 20);
#endif
	}
	__atomic_store_n(&lt2_prepare_batch.running, 1, __ATOMIC_RELEASE);
	while (lt2_prepare_batch.started < wanted &&
		pthread_create(&lt2_prepare_batch.threads[lt2_prepare_batch.started], attr_ok ? &attr : NULL,
			lt2_prepare_worker, (void *)(intptr_t)lt2_prepare_batch.started) == 0)
	{
		lt2_prepare_batch.started++;
	}
	if (attr_ok)
		pthread_attr_destroy(&attr);
	/* (no thread: made here, as before) */
	if (!lt2_prepare_batch.started)
		(void)lt2_prepare_worker((void *)(intptr_t)0);
}

void xgpu_vulkan_lt2_prepare_progress(uint32_t *done, uint32_t *total)
{
	uint32_t ser_done = 0, ser_total = 0;

	if (done)
		*done = 0;
	if (total)
		*total = 0;
	if (__atomic_load_n(&lt2_prepare_batch.running, __ATOMIC_ACQUIRE) && lt2_prepare_batch.count)
	{
		if (done)
		{
			int finished = __atomic_load_n(&lt2_prepare_batch.done, __ATOMIC_ACQUIRE);

			*done = (uint32_t)(finished < 0 ? 0 : finished > lt2_prepare_batch.count ? lt2_prepare_batch.count : finished);
		}
		if (total)
			*total = (uint32_t)lt2_prepare_batch.count;
	}
	pt_wf_ser_prepare_pending(&ser_done, &ser_total);
	if (ser_total)
	{
		if (done)
			*done += ser_done;
		if (total)
			*total += ser_total;
	}
}

/* whether the batch's threads are done (joined, and their kernels taken, if
so); wait: until they are, drawing the loading screen meanwhile */
static int lt2_prepare_batch_finish(int wait)
{
	struct timespec now;
	int k, made, threads;
	VkPipelineCache dirty[LT2_PREPARE_THREADS_MOST];
	uint32_t dirty_count = 0;

	if (!__atomic_load_n(&lt2_prepare_batch.running, __ATOMIC_ACQUIRE) && !lt2_prepare_batch.count)
		return pt_wf_ser_prepare_finish(wait);
	while (__atomic_load_n(&lt2_prepare_batch.done, __ATOMIC_ACQUIRE) < lt2_prepare_batch.count &&
		!__atomic_load_n(&lt2_prepare_batch.stop, __ATOMIC_ACQUIRE))
	{
		struct timespec pause = { 0, 2000000 };

		if (!wait)
			return 0;
		xgpu_vulkan_preparation_serve();
		nanosleep(&pause, NULL);
	}
	if (!wait && !pt_wf_ser_prepare_finish(0))
		return 0;
	for (k = 0; k < lt2_prepare_batch.started; k++)
		pthread_join(lt2_prepare_batch.threads[k], NULL);
	threads = lt2_prepare_batch.started;
	lt2_prepare_batch.started = 0;
	__atomic_store_n(&lt2_prepare_batch.running, 0, __ATOMIC_RELEASE);
	for (k = 0; k < LT2_PREPARE_THREADS_MOST; k++)
	{
		if (lt2_prepare_batch.worker_dirty[k] && lt2_prepare_batch.worker_caches[k])
			dirty[dirty_count++] = lt2_prepare_batch.worker_caches[k];
	}
	if (dirty_count)
		xgpu_vulkan_worker_caches_merge(dirty, dirty_count);
	for (k = 0; k < LT2_PREPARE_THREADS_MOST; k++)
	{
		if (lt2_prepare_batch.worker_caches[k])
		{
			xgpu_vulkan_worker_cache_destroy(lt2_prepare_batch.worker_caches[k]);
			lt2_prepare_batch.worker_caches[k] = VK_NULL_HANDLE;
		}
		lt2_prepare_batch.worker_dirty[k] = 0;
	}
	/* Join and publish async Hardware SER RT pipelines (merges worker cache
	   and records pipeline cache growth before the save below). */
	(void)pt_wf_ser_prepare_finish(1);
	made = 0;
	for (k = 0; k < lt2_prepare_batch.count; k++)
	{
		int index = lt2_prepare_batch.kernels[k];

		lt2_prepare_queued[index] = 0;
		/* (its stamp given here, on the stream's thread, as where a pipeline
		is made in turn: lt2_kernel_drawn) */
		if (lt2_state.kernels[index].pipeline != VK_NULL_HANDLE)
		{
			lt2_kernel_drawn(index, lt2_state.kernels[index].module);
			made++;
		}
	}
	clock_gettime(CLOCK_MONOTONIC, &now);
	if (lt2_prepare_batch.skipped > 0)
	{
		host_logf(HOST_LOG_INFO, "vulkan: lt2: %d of %d kernels made in %.2f s on %d threads (skipped %d inactive)%s",
			made, lt2_prepare_batch.count, (double)(now.tv_sec - lt2_prepare_batch.began.tv_sec) +
			(double)(now.tv_nsec - lt2_prepare_batch.began.tv_nsec) / 1.0e9,
			threads ? threads : 1, lt2_prepare_batch.skipped,
			lt2_prepare_batch.stop ? " (stopped)" : wait ? "" : ", lt2 drawn from now");
	}
	else
	{
		host_logf(HOST_LOG_INFO, "vulkan: lt2: %d of %d kernels made in %.2f s on %d threads%s", made,
			lt2_prepare_batch.count, (double)(now.tv_sec - lt2_prepare_batch.began.tv_sec) +
			(double)(now.tv_nsec - lt2_prepare_batch.began.tv_nsec) / 1.0e9,
			threads ? threads : 1,
			lt2_prepare_batch.stop ? " (stopped)" : wait ? "" : ", lt2 drawn from now");
	}
	/* (the pipeline cache's next save writes them: a map's preparation's, which
	saves only where pipelines are new, and the exit's) */
	xgpu_vulkan_pipeline_cache_grew((unsigned)made);
	/* (one not made: in turn, as before, its built-in one tried and its warning
	said; none while stopping) */
	if (!lt2_prepare_batch.stop)
		for (k = 0; k < lt2_prepare_batch.count; k++)
			if (!lt2_state.kernels[lt2_prepare_batch.kernels[k]].pipeline)
				(void)lt2_core_kernel_index(lt2_state.kernels[lt2_prepare_batch.kernels[k]].source, 1);
	lt2_prepare_batch.count = 0;
	lt2_prepare_batch.skipped = 0;
	/* (and saved now, once: a game the system ends before its next save, or
	without a clean exit, keeps them) */
	if (!lt2_prepare_batch.stop && made)
		xgpu_vulkan_pipeline_cache_save_async();
	return 1;
}

void xgpu_vulkan_lt2_primary_shutdown(void);
void xgpu_vulkan_lt2_materials_shutdown(void);

void xgpu_vulkan_lt2_kernels_stop(void)
{
	xgpu_vulkan_pt_mean_photo_free();
	xgpu_vulkan_lt2_blasts_shutdown();
	xgpu_vulkan_lt2_vol_effects_shutdown();
	xgpu_vulkan_lt2_blood_decals_shutdown();
	xgpu_vulkan_lt2_fog_sim_shutdown();
	xgpu_vulkan_lt2_surface_sim_shutdown();
	xgpu_vulkan_lt_sky_atmo_shutdown();
	xgpu_vulkan_acoustic_shutdown();
	xgpu_vulkan_lt2_primary_shutdown();
	xgpu_vulkan_lt2_materials_shutdown();
	pt_transient_pool_shutdown();
	lt2_pt.di_res_temp = lt2_pt.wf_prim_rad = lt2_pt.wf_indirect_half = lt2_pt.rr_pre_transp = NULL;
	if (__atomic_load_n(&lt2_prepare_batch.running, __ATOMIC_ACQUIRE))
	{
		__atomic_store_n(&lt2_prepare_batch.stop, 1, __ATOMIC_RELEASE);
		(void)lt2_prepare_batch_finish(1);
	}
	else
		(void)pt_wf_ser_prepare_finish(1);
}

void xgpu_vulkan_lt2_kernel_prepare(const char *kernel)
{
	int k;

	if (!lt2_prepare_batch.batching || !lt2_core_make())
	{
		(void)lt2_core_kernel_index(kernel, 1);
		return;
	}
	/* (a map's preparation's: its module now, its pipeline with the batch's) */
	for (k = 0; k < LT2_KERNELS_MOST && lt2_state.kernels[k].source; k++)
		if (!strcmp(lt2_state.kernels[k].source, kernel))
			break;
	if (k == LT2_KERNELS_MOST)
		return;
	if (!lt2_state.kernels[k].source)
	{
		snprintf(lt2_state.kernels[k].source_storage, sizeof(lt2_state.kernels[k].source_storage), "%s", kernel);
		lt2_state.kernels[k].source = lt2_state.kernels[k].source_storage;
	}
	if (lt2_state.kernels[k].pipeline)
		return;
	{
		int queued;

		for (queued = 0; queued < lt2_prepare_batch.count; queued++)
			if (lt2_prepare_batch.kernels[queued] == k)
				return;
	}
	{
		char base_name[128];

		(void)lt2_kernel_parse_spec(kernel, base_name, sizeof(base_name), NULL);
		lt2_state.kernels[k].module = xgpu_vulkan_lt2_kernel(base_name);
	}
	if (!lt2_state.kernels[k].module)
	{
		host_logf(HOST_LOG_WARN, "vulkan: lt2: no kernel %s", kernel);
		return;
	}
	lt2_prepare_batch.kernels[lt2_prepare_batch.count++] = k;
	lt2_prepare_queued[k] = 1;
}

void xgpu_vulkan_lt2_set_image(struct xgpu_vulkan_lt2_frame *frame, int slot, struct xgpu_vulkan_image *image)
{
	struct lt2_internal *internal = frame->internal;

	if (internal && slot >= 0 && slot < LT2_IMAGES && internal->images[slot] != image)
	{
		internal->images[slot] = image;
		internal->key_dirty = 1;
	}
}

void xgpu_vulkan_lt2_set_effects_structure(struct xgpu_vulkan_lt2_frame *frame, VkAccelerationStructureKHR structure)
{
	if (frame->effects != structure)
	{
		struct lt2_internal *internal = frame->internal;

		frame->effects = structure;
		if (internal)
			internal->key_dirty = 1;
	}
}

void xgpu_vulkan_lt2_set_buffer(struct xgpu_vulkan_lt2_frame *frame, int slot, struct xgpu_vulkan_buffer *buffer)
{
	struct lt2_internal *internal = frame->internal;

	if (internal && slot >= 0 && slot < LT2_BUFFERS &&
		(internal->buffers[slot] != buffer || (buffer && xgpu_vulkan_buffer_is_direct(buffer))))
	{
		internal->buffers[slot] = buffer;
		internal->key_dirty = 1;
	}
}

struct xgpu_vulkan_image *xgpu_vulkan_lt2_image(struct xgpu_vulkan_image *image, uint8_t format, uint32_t width,
	uint32_t height)
{
	struct xgpu_vulkan_image_description description;

	if (image)
	{
		const struct xgpu_vulkan_image_description *had = xgpu_vulkan_image_description(image);

		if (had->width == width && had->height == height && had->format == format)
			return image;
		/* (its view may be another image's later: no kept set names it) */
		lt2_cache_forget();
		lt2_section_close();
		xgpu_vulkan_image_destroy(image);
	}
	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.format = format;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COMPUTE;
	description.width = width;
	description.height = height;
	description.depth_or_layers = description.levels = 1;
	return xgpu_vulkan_image_create(&description);
}

/* DLSS-RR albedo guide images (diffuse & specular) that compute writes in lt2_draw()
 * and deferred-decal compose (xgpu_vulkan_lt_compose decals_alone=1) updates as MRT
 * color attachments so DLSS-RR never demodulates post-decal radiance against stale
 * pre-decal floor albedos. */
struct xgpu_vulkan_image *lt2_core_rr_target_image(struct xgpu_vulkan_image *image, uint8_t format, uint32_t width,
	uint32_t height)
{
	struct xgpu_vulkan_image_description description;

	if (image)
	{
		const struct xgpu_vulkan_image_description *had = xgpu_vulkan_image_description(image);

		if (had->width == width && had->height == height && had->format == format &&
			(had->usage & XGPU_VULKAN_USAGE_TARGET) != 0)
			return image;
		lt2_cache_forget();
		lt2_section_close();
		xgpu_vulkan_image_destroy(image);
	}
	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.format = format;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COMPUTE | XGPU_VULKAN_USAGE_TARGET;
	description.width = width;
	description.height = height;
	description.depth_or_layers = description.levels = 1;
	return xgpu_vulkan_image_create(&description);
}

int xgpu_vulkan_lt2_rain_active(void)
{
	return lt2_state.weather.kind == 1;
}

struct xgpu_vulkan_image *lt2_core_pt_gbuf_image(struct xgpu_vulkan_image *image, uint32_t width, uint32_t height,
	int async_hint, int need_storage)
{
	struct xgpu_vulkan_image_description description;
	struct xgpu_vulkan_image *made;

	if (image)
	{
		const struct xgpu_vulkan_image_description *had = xgpu_vulkan_image_description(image);

		if (had->width == width && had->height == height && had->format == XGPU_VULKAN_FORMAT_RGBA32_UINT &&
			(xgpu_vulkan_image_storage(image) != 0) == (need_storage != 0))
			return image;
		lt2_cache_forget();
		lt2_section_close();
		xgpu_vulkan_image_destroy(image);
	}
	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.format = XGPU_VULKAN_FORMAT_RGBA32_UINT;
	/* Wave 67: Omit STORAGE_BIT on dry-map PT-native raster G-buffers to restore hardware DCC/FBC. */
	description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_TARGET |
		(need_storage ? XGPU_VULKAN_USAGE_COMPUTE : 0);
	description.width = width;
	description.height = height;
	description.depth_or_layers = description.levels = 1;
	if (async_hint)
		xgpu_vulkan_image_async_hint(1);
	made = xgpu_vulkan_image_create(&description);
	if (async_hint)
		xgpu_vulkan_image_async_hint(0);
	return made;
}

int xgpu_vulkan_lt2_pt_native_targets(uint32_t width, uint32_t height,
	struct xgpu_vulkan_image **out_surf, struct xgpu_vulkan_image **out_mat)
{
	int k, prev_idx = lt2_pt.di_parity, curr_idx = lt2_pt.di_parity ^ 1;
	int need_storage = xgpu_vulkan_lt2_rain_active() || xgpu_vulkan_lt2_primary_mode() > 0;
	/* Wave 74C: In dry Mode 2 VisBuf Pure PT with fused resolve + ReBLUR/DLSS-RR,
	 * every temporal reader consumes canonical 8 B/px REBLUR_GUIDE_PREV instead of
	 * 16 B/px di_surf[prev_idx]. Keep a single physical di_surf image (reused across
	 * parity flips; safely synchronized by xgpu_vulkan_lt2_air_async_wait_prepass()
	 * at PREPASS_BEGIN) and avoid allocating the dead 2nd RGBA32_UINT target. If a
	 * fallback frame previously allocated both slots, leave prev_idx alone here to
	 * prevent alloc/free thrashing; pt_wf_ensure_images() reclaims it once Mode 2's
	 * reblur_guide is proven active for the frame. */
	int single_surf_want = xgpu_vulkan_lt2_primary_mode() == 2 &&
		!xgpu_vulkan_lt2_rain_active() &&
		lt2_pt.fused_resolve_on &&
		(lt2_pt.rr || pt_denoise_enabled());

	if (!xgpu_vulkan_lt2_pt_native_gbuffer() || !width || !height)
		return 0;
	if (single_surf_want && !lt2_pt.di_surf[curr_idx])
	{
		if (lt2_pt.di_surf[prev_idx])
		{
			lt2_pt.di_surf[curr_idx] = lt2_pt.di_surf[prev_idx];
			lt2_pt.di_surf[prev_idx] = NULL;
		}
		lt2_pt.di_surf[curr_idx] = lt2_core_pt_gbuf_image(lt2_pt.di_surf[curr_idx], width, height, 1, need_storage);
		if (!lt2_pt.di_surf[curr_idx] || (need_storage && !xgpu_vulkan_image_storage(lt2_pt.di_surf[curr_idx])))
			return 0;
	}
	else if (single_surf_want && !lt2_pt.di_surf[prev_idx])
	{
		lt2_pt.di_surf[curr_idx] = lt2_core_pt_gbuf_image(lt2_pt.di_surf[curr_idx], width, height, 1, need_storage);
		if (!lt2_pt.di_surf[curr_idx] || (need_storage && !xgpu_vulkan_image_storage(lt2_pt.di_surf[curr_idx])))
			return 0;
	}
	else
	{
		for (k = 0; k < 2; k++)
		{
			lt2_pt.di_surf[k] = lt2_core_pt_gbuf_image(lt2_pt.di_surf[k], width, height, 1, need_storage);
			if (!lt2_pt.di_surf[k] || (need_storage && !xgpu_vulkan_image_storage(lt2_pt.di_surf[k])))
				return 0;
		}
	}
	lt2_pt.wf_mat = lt2_core_pt_gbuf_image(lt2_pt.wf_mat, width, height, 0, need_storage);
	if (!lt2_pt.wf_mat || (need_storage && !xgpu_vulkan_image_storage(lt2_pt.wf_mat)))
		return 0;
	*out_surf = lt2_pt.di_surf[curr_idx];
	*out_mat = lt2_pt.wf_mat;
	return 1;
}

struct xgpu_vulkan_buffer *xgpu_vulkan_lt2_buffer(uint32_t size)
{
	return xgpu_vulkan_buffer_create_device(size);
}

void xgpu_vulkan_lt2_image_free(struct xgpu_vulkan_image *image)
{
	if (!image)
		return;
	/* (its view may be another image's later: no kept set names it) */
	lt2_cache_forget();
	lt2_section_close();
	xgpu_vulkan_image_destroy(image);
}

void xgpu_vulkan_lt2_alias_acquire_batch(struct xgpu_vulkan_lt2_frame *frame,
	struct xgpu_vulkan_image *const *images, uint32_t count)
{
	VkCommandBuffer commands;
	uint32_t i;
	int any_aliased = 0;

	if (!frame || !images || !count || !lt2_core_make())
		return;
	for (i = 0; i < count; i++)
	{
		if (images[i] && xgpu_vulkan_image_is_aliased(images[i]))
		{
			any_aliased = 1;
			break;
		}
	}
	if (!any_aliased)
		return;
	/* Open or reuse the active LT2 compute command section without emitting a
	   redundant memory barrier ahead of the aliasing image barrier(s), while
	   leaving pending_src_stages intact for non-aliased buffers/images. */
	commands = lt2_core_section(frame,
		VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
		VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
		LT2_DISPATCH_NO_BARRIER);
	if (!commands)
		return;
	xgpu_vulkan_image_alias_acquire_batch(commands, images, count);
}

void xgpu_vulkan_lt2_alias_acquire(struct xgpu_vulkan_lt2_frame *frame, struct xgpu_vulkan_image *image)
{
	if (!image)
		return;
	xgpu_vulkan_lt2_alias_acquire_batch(frame, &image, 1);
}

void xgpu_vulkan_lt2_buffer_free(struct xgpu_vulkan_buffer *buffer)
{
	if (!buffer)
		return;
	/* (its handle may be another buffer's later: no kept set names it) */
	lt2_cache_forget();
	xgpu_vulkan_buffer_destroy(buffer);
}

/* the slots' key: every image's view, size and kinds, every buffer, the
uniforms' buffer and the scene (fast 64-bit word mixing) */
static uint64_t lt2_key_add(uint64_t key, uint64_t value)
{
	key ^= value + 0x9e3779b97f4a7c15ull + (key << 6) + (key >> 2);
	key *= 0xbf58476d1ce4e5b9ull;
	key ^= key >> 31;
	return key;
}

static uint64_t lt2_key(const struct lt2_internal *internal, VkAccelerationStructureKHR structure,
	VkAccelerationStructureKHR effects)
{
	uint64_t key = 0xcbf29ce484222325ull;
	int k;

	for (k = 0; k < LT2_IMAGES; k++)
	{
		const struct xgpu_vulkan_image *image = internal->images[k];
		const struct xgpu_vulkan_image_description *d = image ? xgpu_vulkan_image_description(image) : NULL;

		key = lt2_key_add(key, image ? (uint64_t)(uintptr_t)xgpu_vulkan_image_view(image) : 0);
		key = lt2_key_add(key, d ? (uint64_t)d->width | (uint64_t)d->height << 20 | (uint64_t)d->format << 40 |
			(uint64_t)xgpu_vulkan_image_storage(image) << 48 : 0);
	}
	for (k = 0; k < LT2_BUFFERS; k++)
	{
		struct xgpu_vulkan_buffer *b = internal->buffers[k];

		key = lt2_key_add(key, b ? (uint64_t)(uintptr_t)xgpu_vulkan_buffer_handle(b) : 0);
		if (b && xgpu_vulkan_buffer_is_direct(b))
			key = lt2_key_add(key, (uint64_t)xgpu_vulkan_buffer_offset(b) + 1ull);
	}
	key = lt2_key_add(key, (uint64_t)(uintptr_t)internal->uniforms.buffer);
	key = lt2_key_add(key, (uint64_t)(uintptr_t)structure);
	key = lt2_key_add(key, (uint64_t)(uintptr_t)effects);
	return key ? key : 1;
}

static uint32_t lt2_kept_hash_slot(uint64_t key)
{
	uint64_t h = key ^ (key >> 32);

	return (uint32_t)h & (LT2_CACHE_HASH - 1u);
}

static void lt2_kept_hash_insert(uint64_t key, int index)
{
	uint32_t mask = LT2_CACHE_HASH - 1u;
	uint32_t slot = lt2_kept_hash_slot(key);

	while (lt2_state.kept_hash[slot])
		slot = (slot + 1u) & mask;
	lt2_state.kept_hash[slot] = (uint16_t)(index + 1);
}

static void lt2_kept_hash_remove(uint64_t key, int index)
{
	uint32_t mask = LT2_CACHE_HASH - 1u;
	uint32_t slot = lt2_kept_hash_slot(key), cur, home;

	while (lt2_state.kept_hash[slot])
	{
		if (lt2_state.kept_hash[slot] == (uint16_t)(index + 1))
			break;
		slot = (slot + 1u) & mask;
	}
	if (!lt2_state.kept_hash[slot])
		return;
	cur = slot;
	for (;;)
	{
		cur = (cur + 1u) & mask;
		if (!lt2_state.kept_hash[cur])
			break;
		home = lt2_kept_hash_slot(lt2_state.kept[lt2_state.kept_hash[cur] - 1].key);
		if (((cur - home) & mask) >= ((cur - slot) & mask))
		{
			lt2_state.kept_hash[slot] = lt2_state.kept_hash[cur];
			slot = cur;
		}
	}
	lt2_state.kept_hash[slot] = 0u;
}

/* every kept set forgotten (an image of lt2's let go: its view may be
another's later); each reused once the GPU is done with it, in lt2_set */
static void lt2_cache_forget(void)
{
	int k, cap = lt2_state.cache_cap ? lt2_state.cache_cap : LT2_CACHE;

	lt2_state.cache_epoch++;
	for (k = 0; k < LT2_PERSISTENT_SETS; k++)
	{
		lt2_state.persistent[k].key = 0;
		lt2_state.persistent[k].initialized = 0;
	}
	for (k = 0; k < cap; k++)
		lt2_state.kept[k].key = 0;
	memset(lt2_state.kept_hash, 0, sizeof(lt2_state.kept_hash));
	lt2_state.bound_valid = 0;
	lt2_state.bound_set0 = VK_NULL_HANDLE;
	if (!lt2_photo_mode.active)
		xgpu_vulkan_pt_mean_photo_free();
}

static int lt2_named(const struct xgpu_vulkan_image *image);

void xgpu_vulkan_lt2_cache_forget(void)
{
	if (lt2_state.made)
		lt2_cache_forget();
}

void xgpu_vulkan_lt2_image_destroyed(const struct xgpu_vulkan_image *image)
{
	if (image && pt_decal_light == image)
		pt_decal_light = NULL;
	if (!lt2_state.made)
		return;
	lt2_cache_forget();
	if (lt2_state.open && image && lt2_named(image))
		lt2_section_close();
}

static void lt2_set_write(struct xgpu_vulkan_lt2_frame *frame, VkDescriptorSet set, VkAccelerationStructureKHR structure);
static VkDescriptorSet lt2_set_once_ex(struct xgpu_vulkan_lt2_frame *frame, VkAccelerationStructureKHR structure,
	struct lt2_async_set_ref *async_ref);

static void lt2_buffers_touch_and_pin(const struct lt2_internal *internal, struct lt2_async_set_ref *async_ref)
{
	int k;

	if (!internal)
		return;
	for (k = 0; k < LT2_BUFFERS; k++)
	{
		struct xgpu_vulkan_buffer *b = internal->buffers[k];

		if (!b || !xgpu_vulkan_buffer_is_direct(b))
			continue;
		(void)xgpu_vulkan_buffer_handle(b);
		if (async_ref && async_ref->pinned_count < LT2_BUFFERS + 1u)
		{
			uint32_t slot = 0;

			if (xgpu_vulkan_buffer_pin_offset(b, (VkDeviceSize)xgpu_vulkan_buffer_offset(b), &slot))
			{
				async_ref->pinned_buffers[async_ref->pinned_count] = b;
				async_ref->pinned_slots[async_ref->pinned_count] = slot;
				async_ref->pinned_count++;
			}
		}
	}
	if (lt2_state.uniforms_buf && lt2_state.uniforms_handle &&
		internal->uniforms.buffer == lt2_state.uniforms_handle)
	{
		(void)xgpu_vulkan_buffer_handle(lt2_state.uniforms_buf);
		if (async_ref && async_ref->pinned_count < LT2_BUFFERS + 1u)
		{
			uint32_t slot = 0;

			if (xgpu_vulkan_buffer_pin_offset(lt2_state.uniforms_buf, internal->uniforms.offset, &slot))
			{
				async_ref->pinned_buffers[async_ref->pinned_count] = lt2_state.uniforms_buf;
				async_ref->pinned_slots[async_ref->pinned_count] = slot;
				async_ref->pinned_count++;
			}
		}
	}
}

void lt2_core_async_set_mark_buffers(const struct lt2_async_set_ref *ref, uint64_t async_serial)
{
	uint32_t i;

	if (!ref || !async_serial)
		return;
	for (i = 0; i < ref->pinned_count; i++)
		xgpu_vulkan_buffer_mark_async(ref->pinned_buffers[i], async_serial);
}

void lt2_core_async_set_release(struct lt2_async_set_ref *ref, uint64_t serial)
{
	uint32_t i;

	if (!ref)
		return;
	for (i = 0; i < ref->pinned_count; i++)
		xgpu_vulkan_buffer_unpin_slot(ref->pinned_buffers[i], ref->pinned_slots[i], serial);
	ref->pinned_count = 0;
	if (ref->persistent_index >= 0 && ref->persistent_index < LT2_PERSISTENT_SETS)
	{
		if (lt2_state.persistent[ref->persistent_index].pinned > 0)
			lt2_state.persistent[ref->persistent_index].pinned--;
		if (lt2_state.persistent[ref->persistent_index].used < serial)
			lt2_state.persistent[ref->persistent_index].used = serial;
	}
	if (ref->kept_index >= 0 && ref->kept_index < LT2_CACHE)
	{
		if (lt2_state.kept[ref->kept_index].pinned > 0)
			lt2_state.kept[ref->kept_index].pinned--;
		if (lt2_state.kept[ref->kept_index].used < serial)
			lt2_state.kept[ref->kept_index].used = serial;
	}
	if (ref->pool_index >= 0 && ref->pool_index < LT2_POOLS)
	{
		if (lt2_state.pool_pinned[ref->pool_index] > 0)
			lt2_state.pool_pinned[ref->pool_index]--;
		if (lt2_state.pool_used[ref->pool_index] < serial)
			lt2_state.pool_used[ref->pool_index] = serial;
	}
	ref->persistent_index = -1;
	ref->kept_index = -1;
	ref->pool_index = -1;
}

/* update an idle persistent descriptor set in place, writing only changed slots
(or initializing all 9 bindings once on first use) */
static void lt2_set_persistent_write(struct xgpu_vulkan_lt2_frame *frame, int index,
	VkAccelerationStructureKHR structure, const VkDeviceAddress addresses[2])
{
	struct lt2_internal *internal = frame->internal;
	static VkDescriptorImageInfo images[4][LT2_IMAGES];
	static VkDescriptorBufferInfo buffers[LT2_BUFFERS];
	static VkWriteDescriptorSet writes[320];
	VkDescriptorBufferInfo uniforms;
	VkWriteDescriptorSetAccelerationStructureKHR structure_write, effects_write;
	VkAccelerationStructureKHR effects = frame->effects ? frame->effects : structure;
	uint32_t write_count = 0;
	int k, b;

	for (k = 0; k < LT2_IMAGES; k++)
	{
		struct xgpu_vulkan_image *image = internal->images[k];
		int is_uint = image && lt2_uint(image), storage = image && xgpu_vulkan_image_storage(image);

		images[0][k].sampler = images[1][k].sampler = images[2][k].sampler = images[3][k].sampler = VK_NULL_HANDLE;
		images[0][k].imageLayout = images[1][k].imageLayout = images[2][k].imageLayout = images[3][k].imageLayout =
			VK_IMAGE_LAYOUT_GENERAL;
		images[0][k].imageView = xgpu_vulkan_image_view(image && !is_uint ? image : lt2_state.blank_float);
		images[1][k].imageView = xgpu_vulkan_image_view(image && is_uint ? image : lt2_state.blank_uint);
		images[2][k].imageView = xgpu_vulkan_image_view(image && !is_uint && storage ? image : lt2_state.blank_float);
		images[3][k].imageView = xgpu_vulkan_image_view(image && is_uint && storage ? image : lt2_state.blank_uint);
	}
	for (k = 0; k < LT2_BUFFERS; k++)
		(void)xgpu_vulkan_buffer_descriptor(internal->buffers[k] ? internal->buffers[k] : lt2_state.blank_buffer, &buffers[k]);
	if (!lt2_state.persistent[index].initialized)
	{
		lt2_set_write(frame, lt2_state.persistent[index].set, structure);
		for (b = 0; b < 4; b++)
			for (k = 0; k < LT2_IMAGES; k++)
				lt2_state.persistent[index].views[b][k] = images[b][k].imageView;
		for (k = 0; k < LT2_BUFFERS; k++)
		{
			lt2_state.persistent[index].buffers[k] = buffers[k].buffer;
			lt2_state.persistent[index].buffer_offsets[k] = buffers[k].offset;
		}
		lt2_state.persistent[index].ubo_buffer = internal->uniforms.buffer;
		lt2_state.persistent[index].structure = structure;
		lt2_state.persistent[index].effects = effects;
		memcpy(lt2_state.persistent[index].addresses, addresses, sizeof(lt2_state.persistent[index].addresses));
		lt2_state.persistent[index].initialized = 1;
		return;
	}
	if (lt2_state.persistent[index].ubo_buffer != internal->uniforms.buffer)
	{
		VkWriteDescriptorSet *w = &writes[write_count++];

		uniforms.buffer = internal->uniforms.buffer;
		uniforms.offset = 0;
		uniforms.range = sizeof(struct xgpu_vulkan_lt2_common);
		memset(w, 0, sizeof(*w));
		w->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		w->dstSet = lt2_state.persistent[index].set;
		w->dstBinding = 0;
		w->descriptorCount = 1;
		w->descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
		w->pBufferInfo = &uniforms;
		lt2_state.persistent[index].ubo_buffer = internal->uniforms.buffer;
	}
	if (lt2_state.persistent[index].structure != structure || lt2_state.persistent[index].addresses[0] != addresses[0])
	{
		VkWriteDescriptorSet *w = &writes[write_count++];

		memset(&structure_write, 0, sizeof(structure_write));
		structure_write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
		structure_write.accelerationStructureCount = 1;
		structure_write.pAccelerationStructures = &structure;
		memset(w, 0, sizeof(*w));
		w->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		w->dstSet = lt2_state.persistent[index].set;
		w->dstBinding = 1;
		w->descriptorCount = 1;
		w->descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
		w->pNext = &structure_write;
		lt2_state.persistent[index].structure = structure;
		lt2_state.persistent[index].addresses[0] = addresses[0];
	}
	for (b = 0; b < 4; b++)
	{
		int start = -1;

		for (k = 0; k <= LT2_IMAGES; k++)
		{
			int changed = k < LT2_IMAGES && images[b][k].imageView != lt2_state.persistent[index].views[b][k];

			if (changed)
			{
				lt2_state.persistent[index].views[b][k] = images[b][k].imageView;
				if (start < 0)
					start = k;
			}
			else if (start >= 0)
			{
				VkWriteDescriptorSet *w = &writes[write_count++];

				memset(w, 0, sizeof(*w));
				w->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
				w->dstSet = lt2_state.persistent[index].set;
				w->dstBinding = (uint32_t)(2 + b);
				w->dstArrayElement = (uint32_t)start;
				w->descriptorCount = (uint32_t)(k - start);
				w->descriptorType = b < 2 ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
				w->pImageInfo = &images[b][start];
				start = -1;
			}
		}
	}
	{
		int start = -1;

		for (k = 0; k <= LT2_BUFFERS; k++)
		{
			int changed = k < LT2_BUFFERS &&
				(buffers[k].buffer != lt2_state.persistent[index].buffers[k] ||
				buffers[k].offset != lt2_state.persistent[index].buffer_offsets[k]);

			if (changed)
			{
				lt2_state.persistent[index].buffers[k] = buffers[k].buffer;
				lt2_state.persistent[index].buffer_offsets[k] = buffers[k].offset;
				if (start < 0)
					start = k;
			}
			else if (start >= 0)
			{
				VkWriteDescriptorSet *w = &writes[write_count++];

				memset(w, 0, sizeof(*w));
				w->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
				w->dstSet = lt2_state.persistent[index].set;
				w->dstBinding = 6;
				w->dstArrayElement = (uint32_t)start;
				w->descriptorCount = (uint32_t)(k - start);
				w->descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
				w->pBufferInfo = &buffers[start];
				start = -1;
			}
		}
	}
	if (lt2_state.persistent[index].effects != effects || lt2_state.persistent[index].addresses[1] != addresses[1])
	{
		VkWriteDescriptorSet *w = &writes[write_count++];

		memset(&effects_write, 0, sizeof(effects_write));
		effects_write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
		effects_write.accelerationStructureCount = 1;
		effects_write.pAccelerationStructures = &effects;
		memset(w, 0, sizeof(*w));
		w->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		w->dstSet = lt2_state.persistent[index].set;
		w->dstBinding = 8;
		w->descriptorCount = 1;
		w->descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
		w->pNext = &effects_write;
		lt2_state.persistent[index].effects = effects;
		lt2_state.persistent[index].addresses[1] = addresses[1];
	}
	if (write_count > 0)
		lt2_state.vkUpdateDescriptorSets(lt2_state.device, write_count, writes, 0, NULL);
}

/* the dispatch's set 0 for the frame's slots: the one kept for them, else
made or reused in place (kept where there is room). When async_ref is non-NULL,
the returned set (or transient pool) is pinned until lt2_async_set_release(). */
VkDescriptorSet lt2_core_set_ex(struct xgpu_vulkan_lt2_frame *frame, struct lt2_async_set_ref *async_ref)
{
	struct lt2_internal *internal = frame->internal;
	VkAccelerationStructureKHR structure = xgpu_vulkan_rt_scene();
	uint64_t key, completed = xgpu_vulkan_completed(), serial = xgpu_vulkan_serial();
	VkDeviceAddress addresses[2];
	uint32_t mask = LT2_CACHE_HASH - 1u, slot;
	int k, victim = -1, cap = lt2_state.cache_cap;

	if (async_ref)
	{
		async_ref->persistent_index = -1;
		async_ref->kept_index = -1;
		async_ref->pool_index = -1;
		async_ref->pinned_count = 0;
	}
	if (!structure || !internal->uniforms_ok)
		return VK_NULL_HANDLE;
	if (!internal->key_dirty && internal->cached_key_epoch == lt2_state.cache_epoch &&
		internal->cached_key_structure == structure && internal->cached_key_effects == frame->effects &&
		internal->cached_key_uniforms == internal->uniforms.buffer)
	{
		key = internal->cached_key;
	}
	else
	{
		key = lt2_key(internal, structure, frame->effects);
		internal->cached_key = key;
		internal->cached_key_epoch = lt2_state.cache_epoch;
		internal->cached_key_structure = structure;
		internal->cached_key_effects = frame->effects;
		internal->cached_key_uniforms = internal->uniforms.buffer;
		internal->key_dirty = 0;
	}
	if (internal->cached_structure != structure)
	{
		internal->cached_structure = structure;
		internal->cached_structure_address = xgpu_vulkan_rt_structure_address(structure);
	}
	addresses[0] = internal->cached_structure_address;
	if (!frame->effects)
		addresses[1] = addresses[0];
	else
	{
		if (internal->cached_effects != frame->effects)
		{
			internal->cached_effects = frame->effects;
			internal->cached_effects_address = xgpu_vulkan_rt_structure_address(frame->effects);
		}
		addresses[1] = internal->cached_effects_address;
	}
	if (lt2_state.persistent_enabled)
	{
		int p_victim = -1;

		for (k = 0; k < LT2_PERSISTENT_SETS; k++)
		{
			if (!lt2_state.persistent[k].set)
				continue;
			if (lt2_state.persistent[k].initialized && lt2_state.persistent[k].key == key)
			{
				if (memcmp(lt2_state.persistent[k].addresses, addresses, sizeof(addresses)))
				{
					if (lt2_state.stale_sets++ < 8)
						host_logf(HOST_LOG_INFO, "vulkan: lt2: a kept set named a structure let go of, its handle "
							"another's now: written again (%u so far)", lt2_state.stale_sets);
					lt2_state.persistent[k].key = 0;
					lt2_state.persistent[k].initialized = 0;
					continue;
				}
				if (lt2_state.persistent[k].used < serial)
					lt2_state.persistent[k].used = serial;
				if (async_ref)
				{
					lt2_state.persistent[k].pinned++;
					async_ref->persistent_index = k;
				}
				lt2_buffers_touch_and_pin(internal, async_ref);
				return lt2_state.persistent[k].set;
			}
			if (lt2_state.persistent[k].pinned || lt2_state.persistent[k].used > completed || lt2_state.persistent[k].used == serial)
				continue;
			if (p_victim < 0 ||
				(!lt2_state.persistent[k].initialized && lt2_state.persistent[p_victim].initialized) ||
				(lt2_state.persistent[k].initialized == lt2_state.persistent[p_victim].initialized &&
					((!lt2_state.persistent[k].key && lt2_state.persistent[p_victim].key) ||
					((!lt2_state.persistent[k].key) == (!lt2_state.persistent[p_victim].key) &&
						lt2_state.persistent[k].used < lt2_state.persistent[p_victim].used))))
				p_victim = k;
		}
		if (p_victim >= 0)
		{
			lt2_set_persistent_write(frame, p_victim, structure, addresses);
			lt2_state.persistent[p_victim].key = key;
			lt2_state.persistent[p_victim].used = serial;
			if (async_ref)
			{
				lt2_state.persistent[p_victim].pinned++;
				async_ref->persistent_index = p_victim;
			}
			lt2_buffers_touch_and_pin(internal, async_ref);
			return lt2_state.persistent[p_victim].set;
		}
	}
	slot = lt2_kept_hash_slot(key);
	while (lt2_state.kept_hash[slot])
	{
		k = (int)lt2_state.kept_hash[slot] - 1;
		if (lt2_state.kept[k].key == key && lt2_state.kept[k].set)
		{
			/* (a set written for a structure let go of since, whose handle
			another has now: the key holds handles, and a scene's top level
			made again (rt_scene_room) may come back with one let go of. Its
			descriptor holds the old structure's address, which its walk read
			freed: #1765's page fault. Forgotten, reused once the GPU is done
			with it, and one written for the structure now) */
			if (memcmp(lt2_state.kept[k].addresses, addresses, sizeof(addresses)))
			{
				if (lt2_state.stale_sets++ < 8)
					host_logf(HOST_LOG_INFO, "vulkan: lt2: a kept set named a structure let go of, its handle "
						"another's now: written again (%u so far)", lt2_state.stale_sets);
				lt2_kept_hash_remove(key, k);
				lt2_state.kept[k].key = 0;
				break;
			}
			if (lt2_state.kept[k].used < serial)
				lt2_state.kept[k].used = serial;
			if (async_ref)
			{
				lt2_state.kept[k].pinned++;
				async_ref->kept_index = k;
			}
			lt2_buffers_touch_and_pin(internal, async_ref);
			return lt2_state.kept[k].set;
		}
		slot = (slot + 1u) & mask;
	}
	/* (room: an empty entry, else an invalidated entry or the true least
	recently used entry the GPU is done with, reused in place) */
	if (lt2_state.kept_count < cap && !lt2_state.kept[lt2_state.kept_count].set)
		victim = lt2_state.kept_count++;
	else
	{
		for (k = 0; k < cap; k++)
		{
			if (!lt2_state.kept[k].set)
			{
				victim = k;
				break;
			}
			if (lt2_state.kept[k].pinned || lt2_state.kept[k].used > completed || lt2_state.kept[k].used == serial)
				continue;
			if (victim < 0 || (!lt2_state.kept[k].key && lt2_state.kept[victim].key) ||
				((!lt2_state.kept[k].key) == (!lt2_state.kept[victim].key) && lt2_state.kept[k].used < lt2_state.kept[victim].used))
				victim = k;
		}
	}
	if (victim >= 0)
	{
		if (lt2_state.kept[victim].key)
		{
			lt2_kept_hash_remove(lt2_state.kept[victim].key, victim);
			lt2_state.kept[victim].key = 0;
		}
		if (!lt2_state.kept[victim].set)
		{
			VkDescriptorSetAllocateInfo allocate;

			memset(&allocate, 0, sizeof(allocate));
			allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
			allocate.descriptorPool = lt2_state.cache_pool;
			allocate.descriptorSetCount = 1;
			allocate.pSetLayouts = &lt2_state.layout;
			if (lt2_state.vkAllocateDescriptorSets(lt2_state.device, &allocate, &lt2_state.kept[victim].set) != VK_SUCCESS)
				lt2_state.kept[victim].set = VK_NULL_HANDLE;
		}
		if (lt2_state.kept[victim].set)
		{
			lt2_set_write(frame, lt2_state.kept[victim].set, structure);
			lt2_state.kept[victim].key = key;
			lt2_state.kept[victim].used = serial;
			if (async_ref)
			{
				lt2_state.kept[victim].pinned++;
				async_ref->kept_index = victim;
			}
			memcpy(lt2_state.kept[victim].addresses, addresses, sizeof(addresses));
			lt2_kept_hash_insert(key, victim);
			lt2_buffers_touch_and_pin(internal, async_ref);
			return lt2_state.kept[victim].set;
		}
	}
	{
		VkDescriptorSet once = lt2_set_once_ex(frame, structure, async_ref);

		if (once)
			lt2_buffers_touch_and_pin(internal, async_ref);
		return once;
	}
}

VkDescriptorSet lt2_core_set(struct xgpu_vulkan_lt2_frame *frame)
{
	return lt2_core_set_ex(frame, NULL);
}

/* a set for this submission alone, from the pools in turn (the kept sets
all in use) */
static VkDescriptorSet lt2_set_once_ex(struct xgpu_vulkan_lt2_frame *frame, VkAccelerationStructureKHR structure,
	struct lt2_async_set_ref *async_ref)
{
	VkDescriptorSetAllocateInfo allocate;
	VkDescriptorSet set;
	uint64_t serial = xgpu_vulkan_serial();

	/* (a pool the GPU is done with, reset as it is taken) */
	if (lt2_state.pool_pinned[lt2_state.pool] || lt2_state.pool_used[lt2_state.pool] != serial)
	{
		uint64_t completed = xgpu_vulkan_completed();
		int tries, found = -1;

		for (tries = 1; tries <= LT2_POOLS; tries++)
		{
			int cand = (lt2_state.pool + tries) % LT2_POOLS;

			if (!lt2_state.pool_pinned[cand] && (!lt2_state.pool_used[cand] || completed >= lt2_state.pool_used[cand]))
			{
				found = cand;
				break;
			}
		}
		if (found < 0)
			return VK_NULL_HANDLE;
		lt2_state.pool = found;
		lt2_state.vkResetDescriptorPool(lt2_state.device, lt2_state.pools[lt2_state.pool], 0);
		lt2_state.pool_used[lt2_state.pool] = serial;
	}
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocate.descriptorPool = lt2_state.pools[lt2_state.pool];
	allocate.descriptorSetCount = 1;
	allocate.pSetLayouts = &lt2_state.layout;
	/* (a full pool: the next one the GPU is done with, its sets this
	submission's from now; none free, the dispatch not drawn, said once) */
	if (lt2_state.vkAllocateDescriptorSets(lt2_state.device, &allocate, &set) != VK_SUCCESS)
	{
		uint64_t completed = xgpu_vulkan_completed();
		int tries, found = -1;

		for (tries = 1; tries < LT2_POOLS; tries++)
		{
			int cand = (lt2_state.pool + tries) % LT2_POOLS;

			if (!lt2_state.pool_pinned[cand] && (!lt2_state.pool_used[cand] || completed >= lt2_state.pool_used[cand]))
			{
				found = cand;
				break;
			}
		}
		if (found < 0)
		{
			if (!lt2_state.said_full)
				host_logf(HOST_LOG_WARN, "vulkan: lt2: every descriptor pool in use: a dispatch not drawn");
			lt2_state.said_full = 1;
			return VK_NULL_HANDLE;
		}
		lt2_state.pool = found;
		lt2_state.vkResetDescriptorPool(lt2_state.device, lt2_state.pools[lt2_state.pool], 0);
		lt2_state.pool_used[lt2_state.pool] = serial;
		allocate.descriptorPool = lt2_state.pools[lt2_state.pool];
		if (lt2_state.vkAllocateDescriptorSets(lt2_state.device, &allocate, &set) != VK_SUCCESS)
			return VK_NULL_HANDLE;
	}
	lt2_set_write(frame, set, structure);
	if (async_ref)
	{
		lt2_state.pool_pinned[lt2_state.pool]++;
		async_ref->pool_index = lt2_state.pool;
	}
	return set;
}

/* the set's descriptors: every slot (a stand-in where empty or of the other
kind), the uniforms (offset 0: the dispatch's own offset is dynamic), the
scene, the sampler */
static void lt2_set_write(struct xgpu_vulkan_lt2_frame *frame, VkDescriptorSet set, VkAccelerationStructureKHR structure)
{
	struct lt2_internal *internal = frame->internal;
	static VkDescriptorImageInfo images[4][LT2_IMAGES];
	static VkDescriptorBufferInfo buffers[LT2_BUFFERS];
	VkDescriptorBufferInfo uniforms;
	VkDescriptorImageInfo sampler;
	VkWriteDescriptorSetAccelerationStructureKHR structure_write, effects_write;
	VkAccelerationStructureKHR effects = frame->effects ? frame->effects : structure;
	VkWriteDescriptorSet writes[9];
	int k;

	for (k = 0; k < LT2_IMAGES; k++)
	{
		struct xgpu_vulkan_image *image = internal->images[k];
		int is_uint = image && lt2_uint(image), storage = image && xgpu_vulkan_image_storage(image);

		images[0][k].sampler = images[1][k].sampler = images[2][k].sampler = images[3][k].sampler = VK_NULL_HANDLE;
		images[0][k].imageLayout = images[1][k].imageLayout = images[2][k].imageLayout = images[3][k].imageLayout =
			VK_IMAGE_LAYOUT_GENERAL;
		images[0][k].imageView = xgpu_vulkan_image_view(image && !is_uint ? image : lt2_state.blank_float);
		images[1][k].imageView = xgpu_vulkan_image_view(image && is_uint ? image : lt2_state.blank_uint);
		images[2][k].imageView = xgpu_vulkan_image_view(image && !is_uint && storage ? image : lt2_state.blank_float);
		images[3][k].imageView = xgpu_vulkan_image_view(image && is_uint && storage ? image : lt2_state.blank_uint);
	}
	for (k = 0; k < LT2_BUFFERS; k++)
		(void)xgpu_vulkan_buffer_descriptor(internal->buffers[k] ? internal->buffers[k] : lt2_state.blank_buffer, &buffers[k]);
	uniforms.buffer = internal->uniforms.buffer;
	uniforms.offset = 0;
	uniforms.range = sizeof(struct xgpu_vulkan_lt2_common);
	sampler.sampler = lt2_state.sampler;
	sampler.imageView = VK_NULL_HANDLE;
	sampler.imageLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	memset(&structure_write, 0, sizeof(structure_write));
	structure_write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
	structure_write.accelerationStructureCount = 1;
	structure_write.pAccelerationStructures = &structure;
	effects_write = structure_write;
	effects_write.pAccelerationStructures = &effects;
	memset(writes, 0, sizeof(writes));
	for (k = 0; k < 9; k++)
	{
		writes[k].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[k].dstSet = set;
		writes[k].dstBinding = (uint32_t)k;
		writes[k].descriptorCount = 1;
	}
	writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
	writes[0].pBufferInfo = &uniforms;
	writes[1].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
	writes[1].pNext = &structure_write;
	for (k = 0; k < 4; k++)
	{
		writes[2 + k].descriptorType = k < 2 ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
		writes[2 + k].descriptorCount = LT2_IMAGES;
		writes[2 + k].pImageInfo = images[k];
	}
	writes[6].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	writes[6].descriptorCount = LT2_BUFFERS;
	writes[6].pBufferInfo = buffers;
	writes[7].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
	writes[7].pImageInfo = &sampler;
	/* (the effects' structure, lane I's: the scene's where there is none) */
	writes[8].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
	writes[8].pNext = &effects_write;
	lt2_state.vkUpdateDescriptorSets(lt2_state.device, 9, writes, 0, NULL);
}


/* ---------- the frame's dispatches in one piece of outside work

The backend's outside work (xgpu_vulkan_outside_begin and _end) puts a full
barrier before and after each piece. lt2's dispatches mostly follow one
another (vis, then still, direct, final), so they run as one piece: its
images named to the backend once, a narrow barrier (compute and transfer
writes before compute, indirect and transfer reads after) between them, each
timed under its kernel's name. The piece is begun again (its full barriers)
only where a slot holds an image it did not name, about once a lane a frame,
and ended at the frame's end (lt2_section_close). */

static void lt2_section_close(void)
{
	if (!lt2_state.open)
		return;
	/* (not where the piece's commands were submitted since it began: an
	upload a lane made while it was open (an image's, a buffer's) can submit
	where the upload ring is short, and its command buffer is then another
	submission's, no longer recording (VUID-vkCmdPipelineBarrier-
	commandBuffer-recording: the end's barrier recorded into it). The
	submission ended the piece: the next begins with its full barrier) */
	if (lt2_state.section_serial == xgpu_vulkan_serial())
	{
		/* (but not into a pass begun since in the same command buffer (a
		draw after a dispatch made between draws, the piece not ended there:
		xgpu_vulkan_lt2_section_end): a dynamic rendering instance, where a
		barrier of every stage is undefined (VUID-vkCmdPipelineBarrier-
		srcStageMask-09556, an NVIDIA GPU's device lost). Said once: a caller
		that should end its piece) */
		if (!xgpu_vulkan_inside_pass(lt2_state.section))
			xgpu_vulkan_outside_end(lt2_state.section);
		else if (!lt2_state.said_unended)
		{
			lt2_state.said_unended = 1;
			host_logf(HOST_LOG_WARN, "vulkan: lt2: a piece of dispatches left open into a pass begun since, its last "
				"%s: its end's barrier not recorded there", lt2_state.section_kernel ? lt2_state.section_kernel : "(none)");
		}
	}
	lt2_state.open = 0;
	lt2_state.named_count = 0;
	lt2_state.pending_src_stages = 0;
	lt2_state.pending_src_access = 0;
	lt2_hazard_reset_all();
	lt2_state.bound_valid = 0;
	lt2_state.bound_set0 = VK_NULL_HANDLE;
	lt2_state.bound_set1 = VK_NULL_HANDLE;
	lt2_state.bound_dynamic = 0;
	xgpu_vulkan_outside_close_before_pass(NULL);
}

void xgpu_vulkan_lt2_section_end(void)
{
	lt2_section_close();
}

static int lt2_named(const struct xgpu_vulkan_image *image)
{
	int k;

	for (k = 0; k < lt2_state.named_count; k++)
		if (lt2_state.named[k] == image)
			return 1;
	return 0;
}

/* the piece's commands for the next work, recording only the narrow stage/access
barrier needed for pending producers (or none when LT2_DISPATCH_NO_BARRIER is set) */
VkCommandBuffer lt2_core_section(struct xgpu_vulkan_lt2_frame *frame,
	VkPipelineStageFlags dst_stages, VkAccessFlags dst_access, uint32_t flags)
{
	struct lt2_internal *internal = frame->internal;
	struct xgpu_vulkan_image *read[LT2_IMAGES], *wrote[LT2_IMAGES];
	uint32_t reads = 0, writes = 0;
	/* (the piece still the backend's outside work: nothing recorded through
	it since, no pass begun; else begun again) */
	int k, all = lt2_state.open && lt2_state.section_serial == xgpu_vulkan_serial() && xgpu_vulkan_outside_current(lt2_state.section);

	for (k = 0; all && k < LT2_IMAGES; k++)
		if (internal->images[k] && !lt2_named(internal->images[k]))
			all = 0;
	if (all)
	{
		VkPipelineStageFlags src_stages = lt2_state.pending_src_stages;
		VkAccessFlags src_access = lt2_state.pending_src_access;

		if (dst_stages & VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT)
		{
			src_stages |= lt2_state.pending_indirect_stages;
			src_access |= lt2_state.pending_indirect_access;
		}
		if (!(flags & LT2_DISPATCH_NO_BARRIER) && src_stages != 0)
		{
			VkMemoryBarrier barrier;

			memset(&barrier, 0, sizeof(barrier));
			barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
			barrier.srcAccessMask = src_access;
			barrier.dstAccessMask = dst_access;
			lt2_state.vkCmdPipelineBarrier(lt2_state.section, src_stages, dst_stages,
				0, 1, &barrier, 0, NULL, 0, NULL);
			if (dst_stages & VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT)
			{
				lt2_state.pending_src_stages = 0;
				lt2_state.pending_src_access = 0;
				lt2_hazard_reset_compute((dst_stages & VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT) != 0);
			}
			else
			{
				lt2_state.pending_src_stages &= ~VK_PIPELINE_STAGE_TRANSFER_BIT;
				lt2_state.pending_src_access &= ~VK_ACCESS_TRANSFER_WRITE_BIT;
			}
		}
		return lt2_state.section;
	}
	lt2_section_close();
	/* (every slot's image named: read, and written where lt2 may write it,
	a storage image) */
	for (k = 0; k < LT2_IMAGES; k++)
		if (internal->images[k] && !lt2_named(internal->images[k]))
		{
			lt2_state.named[lt2_state.named_count++] = internal->images[k];
			read[reads++] = internal->images[k];
			if (xgpu_vulkan_image_storage(internal->images[k]))
				wrote[writes++] = internal->images[k];
		}
	xgpu_vulkan_outside_kernel(NULL);
	lt2_state.section = xgpu_vulkan_outside_begin(read, reads, wrote, writes);
	lt2_state.section_serial = xgpu_vulkan_serial();
	lt2_state.open = 1;
	lt2_state.pending_src_stages = 0;
	lt2_state.pending_src_access = 0;
	lt2_hazard_reset_all();
	lt2_state.bound_valid = 0;
	lt2_state.bound_set0 = VK_NULL_HANDLE;
	lt2_state.bound_set1 = VK_NULL_HANDLE;
	lt2_state.bound_dynamic = 0;
	/* (ended before the next pass begins, wherever the dispatches' caller
	leaves it open: no pass inside it, none after it without its barrier) */
	xgpu_vulkan_outside_close_before_pass(lt2_section_close);
	return lt2_state.section;
}

int lt2_core_ensure_uniforms(struct xgpu_vulkan_lt2_frame *frame)
{
	struct lt2_internal *internal = frame ? frame->internal : NULL;

	if (!internal || !internal->uniforms_ok)
		return 0;
	if (internal->uniforms_serial != xgpu_vulkan_serial() && frame->common)
	{
		VkBuffer prev_buf = internal->uniforms.buffer;
		uint32_t slot_offset = 0;
		unsigned char *bytes = lt2_state.uniforms_buf ?
			xgpu_vulkan_buffer_map_direct(lt2_state.uniforms_buf, (uint32_t)sizeof(*frame->common), &slot_offset) : NULL;

		if (bytes)
		{
			memcpy(bytes, frame->common, sizeof(*frame->common));
			internal->uniforms.buffer = xgpu_vulkan_buffer_handle(lt2_state.uniforms_buf);
			internal->uniforms.offset = slot_offset;
		}
		else
		{
			bytes = xgpu_vulkan_upload(sizeof(*frame->common), 256, &internal->uniforms);
			if (!bytes)
				return 0;
			memcpy(bytes, frame->common, sizeof(*frame->common));
		}
		internal->uniforms_serial = xgpu_vulkan_serial();
		if (internal->uniforms.buffer != prev_buf)
			internal->key_dirty = 1;
	}
	return 1;
}

static int lt2_dispatch_any(struct xgpu_vulkan_lt2_frame *frame, const char *kernel, const uint32_t groups[3],
	int buffer_slot, uint32_t offset, const void *own, size_t own_bytes, const int *written, int written_count,
	uint32_t flags)
{
	struct lt2_internal *internal = frame->internal;
	int k = lt2_core_kernel_index(kernel, 1), w, dispatched = 0;
	const struct lt2_graph_hazard *hz;
	uint64_t img_r[2] = { 0ull, 0ull };
	uint64_t img_w[2] = { 0ull, 0ull };
	uint32_t buf_r = 0u, buf_w = 0u;
	uint8_t dyn_flags = 0u;
	int unknown_kernel = 0;
	uint32_t dispatch_flags = flags;
	VkDescriptorSet sets[2];
	VkCommandBuffer commands;
	VkPipelineStageFlags dst_stages;
	VkAccessFlags dst_access;
	uint32_t dynamic;

	if (k < 0 || !internal || own_bytes > LT2_OWN_BYTES)
		return 0;
	lt2_derived_barriers_refresh();
	/* Re-upload frame->common into the current submission's transient ring whenever
	 * a submission boundary (e.g. DLSS-RR or an upload flush) happened since the last
	 * upload so post-RR dispatches never read a stale ring offset. */
	if (internal->uniforms_ok && !lt2_core_ensure_uniforms(frame))
		return 0;
	/* (a slot it writes whose image is no storage image: its writes go to
	the stand-in, lost; said once a slot, as an AMD GPU's black world was
	not: its images made without storage, xgpu_vulkan.h's
	XGPU_VULKAN_USAGE_COMPUTE) */
	hz = lt2_kernel_hazard(k);
	if (hz)
	{
		img_r[0] = hz->img_r[0];
		img_r[1] = hz->img_r[1];
		img_w[0] = hz->img_w[0];
		img_w[1] = hz->img_w[1];
		buf_r = hz->buf_r;
		buf_w = hz->buf_w;
		dyn_flags = hz->dynamic_slots;
	}
	else
		unknown_kernel = 1;
	for (w = 0; written && w < written_count; w++)
	{
		int slot = written[w];

		if (slot >= 0 && slot < LT2_IMAGES)
		{
			img_w[slot >> 6] |= 1ull << (unsigned)(slot & 63);
			if (internal->images[slot] &&
				!xgpu_vulkan_image_storage(internal->images[slot]) &&
				!(lt2_state.said_unwritable[slot / 32] & (1u << (slot % 32))))
			{
				lt2_state.said_unwritable[slot / 32] |= 1u << (slot % 32);
				host_logf(HOST_LOG_WARN, "vulkan: lt2: %s writes slot %d, whose image is no storage image: its writes lost",
					kernel, slot);
			}
		}
		else if (slot >= 256 && (slot - 256) < LT2_BUFFERS)
			buf_w |= 1u << (unsigned)(slot - 256);
	}
	if (!groups && buffer_slot >= 0 && buffer_slot < LT2_BUFFERS)
		buf_r |= 1u << (unsigned)buffer_slot;
	if (dyn_flags != 0u)
	{
		if (dyn_flags & LT2_GRAPH_DYN_IMG_R)
			img_r[0] = img_r[1] = ~0ull;
		if (dyn_flags & LT2_GRAPH_DYN_IMG_W)
			img_w[0] = img_w[1] = ~0ull;
		if (dyn_flags & LT2_GRAPH_DYN_BUF_R)
			buf_r = ~0u;
		if (dyn_flags & LT2_GRAPH_DYN_BUF_W)
			buf_w = ~0u;
	}
	if (unknown_kernel)
	{
		img_r[0] = img_r[1] = img_w[0] = img_w[1] = ~0ull;
		buf_r = buf_w = ~0u;
	}
	sets[0] = lt2_core_set(frame);
	sets[1] = xgpu_vulkan_rt_hit_set();
	if (!sets[0] || !sets[1])
		return 0;
	dst_stages = groups ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT :
		(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT);
	dst_access = groups ? (VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT) :
		(VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
	/* Wave 62A: Derived exact barrier check (RAW + WAW + WAR + dynamic + indirect + cross-slot alias). */
	{
		int section_open = lt2_state.open && lt2_state.section_serial == xgpu_vulkan_serial() &&
			xgpu_vulkan_outside_current(lt2_state.section);
		int has_pending = section_open && (lt2_state.pending_src_stages != 0 ||
			(!groups && lt2_state.pending_indirect_stages != 0));
		int derived_on = lt2_state.derived_barriers_on && lt2_state.reloads_seen == 0u;

		if (has_pending)
		{
			uint64_t img_rw0 = img_r[0] | img_w[0];
			uint64_t img_rw1 = img_r[1] | img_w[1];
			uint32_t buf_rw = buf_r | buf_w;
			int need_indirect = (!groups && buffer_slot >= 0 && buffer_slot < LT2_BUFFERS) &&
				((lt2_state.dirty_indirect_buf_w & (1u << (unsigned)buffer_slot)) != 0u);
			int hazard = unknown_kernel || dyn_flags != 0u || lt2_state.dirty_unknown || need_indirect ||
				((lt2_state.dirty_img_w[0] & img_rw0) != 0ull) ||
				((lt2_state.dirty_img_w[1] & img_rw1) != 0ull) ||
				((lt2_state.dirty_img_r[0] & img_w[0]) != 0ull) ||
				((lt2_state.dirty_img_r[1] & img_w[1]) != 0ull) ||
				((lt2_state.dirty_buf_w & buf_rw) != 0u) ||
				((lt2_state.dirty_buf_r & buf_w) != 0u);

			if (!hazard)
			{
				if (lt2_hazard_img_ptr_matches(internal, lt2_state.dirty_img_w[0], lt2_state.dirty_img_w[1],
						img_rw0, img_rw1) ||
					lt2_hazard_img_ptr_matches(internal, lt2_state.dirty_img_r[0], lt2_state.dirty_img_r[1],
						img_w[0], img_w[1]) ||
					lt2_hazard_buf_ptr_matches(internal, lt2_state.dirty_buf_w, buf_rw) ||
					lt2_hazard_buf_ptr_matches(internal, lt2_state.dirty_buf_r, buf_w))
					hazard = 1;
			}
			lt2_state.frame_barriers_checked++;
			if (flags & LT2_DISPATCH_NO_BARRIER)
			{
				dispatch_flags = LT2_DISPATCH_NO_BARRIER;
				if (!hazard && derived_on)
					lt2_state.frame_barriers_elided_derived++;
				else
					lt2_state.frame_barriers_elided_explicit++;
			}
			else if (derived_on && !hazard)
			{
				dispatch_flags = LT2_DISPATCH_NO_BARRIER;
				lt2_state.frame_barriers_elided_derived++;
				if (lt2_state.log_barriers_on && !lt2_state.logged_barriers_once)
					host_logf(HOST_LOG_INFO, "vulkan: lt2: barrier ELIDED %s -> %s",
						lt2_state.section_kernel ? lt2_state.section_kernel : "(start)", kernel);
			}
			else
			{
				dispatch_flags = 0u;
				lt2_state.frame_barriers_emitted++;
				if (lt2_state.log_barriers_on && !lt2_state.logged_barriers_once)
					host_logf(HOST_LOG_INFO, "vulkan: lt2: barrier EMITTED %s -> %s (dyn=%u unk=%d ind=%d)",
						lt2_state.section_kernel ? lt2_state.section_kernel : "(start)", kernel,
						(unsigned)dyn_flags, unknown_kernel, need_indirect);
			}
		}
	}
	commands = lt2_core_section(frame, dst_stages, dst_access, dispatch_flags);
	lt2_state.section_kernel = kernel;
	/* (the effects' structure in the set: its slot read by this submission) */
	xgpu_vulkan_lt2_effects_used(frame->effects);
	dynamic = (uint32_t)internal->uniforms.offset;
	xgpu_vulkan_work_timed(commands, kernel, 0);
	lt2_state.vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, lt2_state.kernels[k].pipeline);
	if (!lt2_state.bound_valid || lt2_state.bound_set0 != sets[0] || lt2_state.bound_set1 != sets[1] || lt2_state.bound_dynamic != dynamic)
	{
		lt2_state.vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, lt2_state.pipeline_layout, 0, 2, sets, 1, &dynamic);
		lt2_state.bound_set0 = sets[0];
		lt2_state.bound_set1 = sets[1];
		lt2_state.bound_dynamic = dynamic;
		lt2_state.bound_valid = 1;
	}
	if (own && own_bytes)
		lt2_state.vkCmdPushConstants(commands, lt2_state.pipeline_layout, lt2_state.push_stages, 0, (uint32_t)own_bytes, own);
	if (groups)
	{
		lt2_state.vkCmdDispatch(commands, groups[0] ? groups[0] : 1, groups[1] ? groups[1] : 1, groups[2] ? groups[2] : 1);
		dispatched = 1;
	}
	else
	{
		struct xgpu_vulkan_buffer *buffer = buffer_slot >= 0 && buffer_slot < LT2_BUFFERS ?
			internal->buffers[buffer_slot] : NULL;

		if (buffer)
		{
			lt2_state.vkCmdDispatchIndirect(commands, xgpu_vulkan_buffer_handle(buffer),
				(VkDeviceSize)xgpu_vulkan_buffer_offset(buffer) + offset);
			dispatched = 1;
		}
	}
	if (dispatched)
	{
		lt2_hazard_record_ptrs(internal, img_r[0] | img_w[0], img_r[1] | img_w[1], buf_r | buf_w);
		lt2_state.dirty_img_w[0] |= img_w[0];
		lt2_state.dirty_img_w[1] |= img_w[1];
		lt2_state.dirty_img_r[0] |= img_r[0];
		lt2_state.dirty_img_r[1] |= img_r[1];
		lt2_state.dirty_buf_w |= buf_w;
		lt2_state.dirty_buf_r |= buf_r;
		if (buf_w != 0u || unknown_kernel || (dyn_flags & LT2_GRAPH_DYN_BUF_W))
		{
			lt2_state.dirty_indirect_buf_w |= (unknown_kernel || (dyn_flags & LT2_GRAPH_DYN_BUF_W)) ? ~0u : buf_w;
			lt2_state.pending_indirect_stages |= VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
			lt2_state.pending_indirect_access |= VK_ACCESS_SHADER_WRITE_BIT;
		}
		if (unknown_kernel || (dyn_flags & (LT2_GRAPH_DYN_IMG_W | LT2_GRAPH_DYN_BUF_W)))
			lt2_state.dirty_unknown = 1;
		lt2_state.pending_src_stages |= VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
		lt2_state.pending_src_access |= VK_ACCESS_SHADER_WRITE_BIT;
	}
	xgpu_vulkan_work_timed(commands, NULL, 1);
	return 1;
}

int xgpu_vulkan_lt2_dispatch(struct xgpu_vulkan_lt2_frame *frame, const char *kernel, const uint32_t groups[3],
	const void *own, size_t own_bytes, const int *written, int written_count)
{
	return groups && lt2_dispatch_any(frame, kernel, groups, -1, 0, own, own_bytes, written, written_count, 0u);
}

int xgpu_vulkan_lt2_dispatch_indirect(struct xgpu_vulkan_lt2_frame *frame, const char *kernel, int buffer_slot,
	uint32_t offset, const void *own, size_t own_bytes, const int *written, int written_count)
{
	return lt2_dispatch_any(frame, kernel, NULL, buffer_slot, offset, own, own_bytes, written, written_count, 0u);
}

int xgpu_vulkan_lt2_dispatch_nobarrier(struct xgpu_vulkan_lt2_frame *frame, const char *kernel,
	const uint32_t groups[3], const void *own, size_t own_bytes, const int *written, int written_count)
{
	return groups && lt2_dispatch_any(frame, kernel, groups, -1, 0, own, own_bytes, written, written_count,
		LT2_DISPATCH_NO_BARRIER);
}

int xgpu_vulkan_lt2_dispatch_indirect_nobarrier(struct xgpu_vulkan_lt2_frame *frame, const char *kernel,
	int buffer_slot, uint32_t offset, const void *own, size_t own_bytes, const int *written, int written_count)
{
	return lt2_dispatch_any(frame, kernel, NULL, buffer_slot, offset, own, own_bytes, written, written_count,
		LT2_DISPATCH_NO_BARRIER);
}

int lt2_core_fill(struct xgpu_vulkan_lt2_frame *frame, int buffer_slot, uint32_t offset, uint32_t size,
	uint32_t value, const char *timer)
{
	struct lt2_internal *internal = frame->internal;
	struct xgpu_vulkan_buffer *buffer = internal && buffer_slot >= 0 && buffer_slot < LT2_BUFFERS ?
		internal->buffers[buffer_slot] : NULL;
	VkBuffer handle;
	VkCommandBuffer commands;

	if (!buffer || !lt2_core_make() || !(handle = xgpu_vulkan_buffer_handle(buffer)))
		return 0;
	/* (in the frame's piece, its barrier before the work after it) */
	{
		uint32_t fill_flags = 0u;

		lt2_derived_barriers_refresh();
		if (lt2_state.derived_barriers_on && lt2_state.reloads_seen == 0u && !lt2_state.dirty_unknown)
		{
			uint32_t bit = 1u << (unsigned)buffer_slot;

			if (((lt2_state.dirty_buf_w | lt2_state.dirty_buf_r) & bit) == 0u &&
				!lt2_hazard_single_buf_ptr_dirty(buffer))
				fill_flags = LT2_DISPATCH_NO_BARRIER;
		}
		commands = lt2_core_section(frame, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, fill_flags);
	}
	if (!commands)
		return 0;
	lt2_state.section_kernel = timer ? timer : "a buffer's fill";
	if (timer)
		xgpu_vulkan_work_timed(commands, timer, 0);
	lt2_state.vkCmdFillBuffer(commands, handle, (VkDeviceSize)xgpu_vulkan_buffer_offset(buffer) + offset,
		size ? size : VK_WHOLE_SIZE, value);
	{
		uint32_t bit = 1u << (unsigned)buffer_slot;

		if (((lt2_state.dirty_buf_w | lt2_state.dirty_buf_r) & bit) != 0u &&
			lt2_state.dirty_buf_ptr[buffer_slot] && lt2_state.dirty_buf_ptr[buffer_slot] != buffer)
			lt2_state.dirty_unknown = 1;
		lt2_state.dirty_buf_ptr[buffer_slot] = buffer;
		lt2_state.dirty_buf_w |= bit;
		lt2_state.dirty_indirect_buf_w |= bit;
		lt2_state.pending_indirect_stages |= VK_PIPELINE_STAGE_TRANSFER_BIT;
		lt2_state.pending_indirect_access |= VK_ACCESS_TRANSFER_WRITE_BIT;
	}
	lt2_state.pending_src_stages |= VK_PIPELINE_STAGE_TRANSFER_BIT;
	lt2_state.pending_src_access |= VK_ACCESS_TRANSFER_WRITE_BIT;
	if (timer)
		xgpu_vulkan_work_timed(commands, NULL, 1);
	return 1;
}

void xgpu_vulkan_lt2_fill(struct xgpu_vulkan_lt2_frame *frame, int buffer_slot, uint32_t offset, uint32_t size,
	uint32_t value)
{
	(void)lt2_core_fill(frame, buffer_slot, offset, size, value, NULL);
}

int xgpu_vulkan_lt2_copy(struct xgpu_vulkan_lt2_frame *frame, struct xgpu_vulkan_buffer *from,
	struct xgpu_vulkan_buffer *to, uint32_t size)
{
	VkCommandBuffer commands;
	VkBufferCopy copy;

	if (!from || !to || !size || !lt2_core_make())
		return 0;
	/* (in the frame's piece, its barrier before the work after it) */
	commands = lt2_core_section(frame, VK_PIPELINE_STAGE_TRANSFER_BIT,
		VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, 0u);
	lt2_state.section_kernel = "a buffer's copy";
	memset(&copy, 0, sizeof(copy));
	copy.srcOffset = (VkDeviceSize)xgpu_vulkan_buffer_offset(from);
	copy.dstOffset = (VkDeviceSize)xgpu_vulkan_buffer_offset(to);
	copy.size = size;
	lt2_state.vkCmdCopyBuffer(commands, xgpu_vulkan_buffer_handle(from), xgpu_vulkan_buffer_handle(to), 1, &copy);
	lt2_state.pending_src_stages |= VK_PIPELINE_STAGE_TRANSFER_BIT;
	lt2_state.pending_src_access |= VK_ACCESS_TRANSFER_WRITE_BIT;
	lt2_core_hazard_mark_all_dirty();
	return 1;
}

int xgpu_vulkan_lt2_buffer_write(struct xgpu_vulkan_lt2_frame *frame, struct xgpu_vulkan_buffer *buffer,
	uint32_t offset, const void *bytes, uint32_t size)
{
	struct xgpu_vulkan_range range;
	VkCommandBuffer commands;
	VkBufferCopy copy;
	VkBuffer dst;
	void *staging;

	if (!size)
		return 1;
	if (!frame || !buffer || !bytes || !lt2_core_make())
		return 0;
	if (xgpu_vulkan_buffer_is_direct(buffer))
	{
		uint32_t prev_off = xgpu_vulkan_buffer_offset(buffer);

		if (!xgpu_vulkan_buffer_dynamic_upload(buffer, offset, bytes, size))
			return 0;
		if (xgpu_vulkan_buffer_offset(buffer) != prev_off && frame->internal)
		{
			struct lt2_internal *internal = frame->internal;

			internal->key_dirty = 1;
		}
		return 1;
	}
	if (xgpu_vulkan_buffer_write_direct_idle(buffer, offset, bytes, size))
		return 1;
	if (!(dst = xgpu_vulkan_buffer_handle(buffer)))
		return 0;
	staging = xgpu_vulkan_upload(size, 16u, &range);
	if (!staging)
		return 0;
	memcpy(staging, bytes, size);
	commands = lt2_core_section(frame, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, 0u);
	if (!commands)
		return 0;
	lt2_state.section_kernel = "a buffer's upload";
	copy.srcOffset = range.offset;
	copy.dstOffset = offset;
	copy.size = size;
	lt2_state.vkCmdCopyBuffer(commands, range.buffer, dst, 1, &copy);
	lt2_state.pending_src_stages |= VK_PIPELINE_STAGE_TRANSFER_BIT;
	lt2_state.pending_src_access |= VK_ACCESS_TRANSFER_WRITE_BIT;
	lt2_core_hazard_mark_all_dirty();
	return 1;
}

/* Source-lit PT traces at the raster resolution. The hybrid lanes use
their own pixel budget. An explicit divisor takes priority for either. */
int lt2_core_scale_for(uint32_t width, uint32_t height, int path_traced)
{
	int given = pt_config_get()->lt2_scale;
	int scale = 1;

	if (given)
		return given;
	if (path_traced)
		return 1;
	while (scale < 4 && (uint64_t)(width / (uint32_t)scale) * (height / (uint32_t)scale) > LT2_SCALE_PIXELS)
		scale++;
	return scale;
}

/* a window's corners at the lighting's resolution: the low ones down, the
high ones up, within its size */
void lt2_core_scale_corners(const int32_t from[4], int scale, uint32_t width, uint32_t height, int32_t to[4])
{
	int axis;

	for (axis = 0; axis < 2; axis++)
	{
		int32_t extent = (int32_t)(axis ? height : width);
		int32_t low = from[axis] < 0 ? 0 : from[axis] / scale;
		int32_t high = from[axis + 2] < 0 ? 0 : (from[axis + 2] + scale - 1) / scale;

		to[axis] = low > extent ? extent : low;
		to[axis + 2] = high > extent ? extent : high;
	}
}

/* (debug, HALO_LT2_FRAME_SECONDS=<seconds>: lt2's clock steps that many
seconds a frame, not the wall clock's: its frames' seconds and delta and the
auto exposure's adaptation, so that a run at debug.frame_time and a replay of
it draw the same frames whatever their speed: tools/lt2_classic_drift.py's
replay mode. Unset, the wall clock, as players have it) */
static double lt2_step = -1.0, lt2_stepped;

double xgpu_vulkan_lt2_clock(void)
{
	struct timespec now;

	if (lt2_step < 0.0)
		lt2_step = pt_config_get()->frame_seconds;
	if (lt2_step > 0.0)
		return lt2_stepped;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (double)now.tv_sec + (double)now.tv_nsec * 1.0e-9;
}

int xgpu_vulkan_lt2_clock_stepped(void)
{
	(void)xgpu_vulkan_lt2_clock();
	return lt2_step > 0.0;
}

/* lt2's frame clock, and whether it is the game's: with
HALO_LT2_FRAME_SECONDS its steps; else the frames' own clock (the stream's
FRAME_END: the sum of the frames' times as the game ran them, debug.frame
_time's where it is fixed, the computer's in play), which a recording
carries, so that the eye's adaptation and the bake's waits go by the time
the frames show, not by when this thread got to them (a picture saved, a
hitch of the renderer's), and a replay draws the frames the game drew,
whatever its own speed; a stream before it, the game's input times
(FRAME_END's too); the wall clock only before the game has ended a frame.
(A frame's own FRAME_END comes after its draws: its time is the last
frame's, a frame behind, as every frame's is) */
double lt2_core_seconds(int *game)
{
	uint64_t clock, input;

	*game = 2;
	/* (a step a frame drawn, from one step past nothing) */
	if (xgpu_vulkan_lt2_clock_stepped())
	{
		lt2_stepped += lt2_step;
		return xgpu_vulkan_lt2_clock();
	}
	clock = host_render_stream_frame_clock();
	if (clock)
		return (double)(clock - 1u) * 1.0e-6;
	*game = 1;
	input = host_render_stream_frame_input();
	if (input)
		return (double)input * 1.0e-9;
	*game = 0;
	return xgpu_vulkan_lt2_clock();
}

/* Each ray produces at most one hit. BSP and model hits grow from opposite
ends of a single six-plane buffer, with one extra model metadata word.
Keep in sync with wf_hit_write in lt2_pt_wf_common.glsl. */
enum
{
	PT_WF_RAY_BYTES = 32,
	PT_WF_HIT_BYTES = 24,
	PT_WF_MODEL_BYTES = 4,
	PT_WF_RESULT_BYTES = 8,
	PT_WF_MAX_RAYS = 0x00ffffff
};

static uint64_t pt_wf_queue_bytes(uint64_t pixels, uint64_t rays, int sorted)
{
	return pixels * 4u + rays * (PT_WF_RAY_BYTES + PT_WF_HIT_BYTES + PT_WF_MODEL_BYTES +
		PT_WF_RESULT_BYTES + (sorted ? 4u : 0u));
}

/* Size for every permitted draw, even a view filled by three-ray surfaces.
A pixel's first ray fits in 24 bits. The largest individual descriptor is
the ray queue. Tile to both limits even when an explicit height was given. */
static uint32_t pt_wf_stripe_height(uint32_t width, uint32_t height, uint32_t spp, int sorted,
	uint32_t requested, uint32_t max_range, uint64_t local_vram)
{
	uint64_t row_rays = (uint64_t)width * spp;
	uint64_t row_bytes = pt_wf_queue_bytes(width, row_rays, sorted);
	uint64_t capacity = max_range / PT_WF_RAY_BYTES;
	uint64_t rows = ((uint64_t)height + 7u) & ~7ull;
	uint64_t budget = local_vram / 12u;

	if (!row_rays || !height)
		return 0;
	if (capacity > PT_WF_MAX_RAYS)
		capacity = PT_WF_MAX_RAYS;
	if (rows > capacity / row_rays)
		rows = capacity / row_rays;
	if (requested)
	{
		if (rows > requested)
			rows = requested;
	}
	else
	{
		/* Bound transient memory to at most 1/12 of local VRAM (capped at 1280 MiB,
		   or 512 MiB if local VRAM is unknown), allowing a single full-frame 4K stripe
		   (~1107 MiB at playable 2-spp cap) on >=16 GiB GPUs so fused resolve stays
		   active at native 4K while safely tiling smaller GPUs and 3-spp reference runs. */
		if (!budget)
			budget = 512ull << 20;
		else if (budget > (1280ull << 20))
			budget = 1280ull << 20;
		if (rows > budget / row_bytes)
			rows = budget / row_bytes;
	}
	return (uint32_t)(rows & ~7ull);
}

/* Ensure and bind all persistent wavefront PT images in pt/pt_wavefront.c;
 * export queue-bound helpers to sibling PT translation units while keeping the
 * static definitions above intact for tools/test_pt_stripes.py. */
uint64_t lt2_core_wf_queue_bytes(uint64_t pixels, uint64_t rays, int sorted)
{
	return pt_wf_queue_bytes(pixels, rays, sorted);
}

uint32_t lt2_core_wf_stripe_height(uint32_t width, uint32_t height, uint32_t spp, int sorted,
	uint32_t requested, uint32_t max_range, uint64_t local_vram)
{
	return pt_wf_stripe_height(width, height, spp, sorted, requested, max_range, local_vram);
}

/* ---------- the frame */

extern int pt_registry_last_skipped(void);

void xgpu_vulkan_lt2_prepare(void)
{
	int pt_on, sources_only, rr_capable, ser_expected;

	if (!xgpu_vulkan_lt2_on())
		return;
	/* (the kernels asked for below made together on threads: lt2_prepare_batch;
	the batch before's done first) */
	(void)lt2_prepare_batch_finish(1);
	lt2_prepare_batch.batching = 1;
	lt2_prepare_batch.count = 0;
	lt2_prepare_batch.skipped = 0;
	pt_on = xgpu_vulkan_pt_on();
	sources_only = xgpu_vulkan_pt_sources_only();
	rr_capable = lt2_pt.rr && xgpu_vulkan_dlss_rr_available();
	/* Launch hardware SER RT pipeline compilation asynchronously (loading shader
	   modules on the render thread first) before pt_registry_prepare() so:
	   1) SER-bypassed compute bounce/sort/reflect shaders are not compiled, and
	   2) vkCreateRayTracingPipelinesKHR overlaps with lt2_prepare_batch + GPL
	      graphics compilers instead of stalling the render thread synchronously. */
	if (pt_on && lt2_pt.wavefront && lt2_core_make())
		ser_expected = pt_wf_ser_prepare_start();
	else
		ser_expected = lt2_state.ser_ready;
	pt_registry_prepare(pt_on, lt2_pt.wavefront, rr_capable, lt2_pt.di_fused_on,
		lt2_pt.ray_sort_on, lt2_pt.di_fused_on, lt2_pt.restir_gi_on || lt2_pt.restir_spec_on, lt2_pt.sharc_on,
		sources_only, ser_expected);
	lt2_prepare_batch.skipped = pt_registry_last_skipped();
	xgpu_vulkan_lt2_lights_prepare();
	xgpu_vulkan_lt2_volume_prepare();
	xgpu_vulkan_lt2_kernel_prepare("lt2_fog_screen.comp");
	xgpu_vulkan_lt2_effects_prepare();
	xgpu_vulkan_lt_sky_atmo_prepare();
	/* Live wavefront PT at scale == 1 skips lt2_vis.comp completely (uses VisBuf /
	   Light BVH instead); defer lt2_vis.comp to lazy on-demand compile if the user
	   ever enters Photo / Reference / scale > 1 / Hybrid mode. */
	{
		int scale_one = pt_config_get()->lt2_scale <= 1;

		if (!(sources_only && lt2_pt.wavefront && !lt2_pt.reference && lt2_pt.bounces == 1 && lt2_pt.samples <= 3 && scale_one))
			xgpu_vulkan_lt2_vis_prepare();
		else
			lt2_prepare_batch.skipped++;
	}
	xgpu_vulkan_lt2_bake_prepare();
	if (!sources_only)
	{
		xgpu_vulkan_lt2_reflect_prepare();
	}
	else
		xgpu_vulkan_lt2_reflect_prepare_glass();
	lt2_prepare_batch.batching = 0;
	lt2_prepare_batch_start();
	/* Prepare non-LT2-batch pipelines upfront so gameplay never stalls on first use. */
	if (rr_capable)
		(void)xgpu_vulkan_dlss_rr_prepare();
	xgpu_vulkan_exposure_prepare();
}

int xgpu_vulkan_lt2_draw(struct xgpu_vulkan_image *inputs, const struct xgpu_world_ao_pass *pass,
	const unsigned char *cells, const struct xgpu_dynamic_lights_block *block)
{
	int drawn;

	/* (its kernels' times under one owner: "LT2 lt2_x.comp") */
	xgpu_vulkan_pass_owner("LT2");
	xgpu_vulkan_dlss_pt_frame(NULL);
	lt2_state.held = 0;
	/* (the auto exposure meters only the pixels the pre-pass drew a surface at: the sky left out) */
	if (inputs)
		xgpu_vulkan_exposure_surfaces(inputs);
	/* Interactive draws can use the game's lighting during preparation.
	A replay or fixed-step capture cannot skip the first material pass
	because a compute compiler finished later on this run. */
	if (!lt2_prepare_batch_finish(xgpu_vulkan_pipelines_must_wait() || xgpu_vulkan_pt_on()))
	{
		if (!lt2_prepare_batch.said_classic)
			host_logf(HOST_LOG_INFO, "vulkan: lt2: drawn with the game's own lighting until its %d kernels are made",
				lt2_prepare_batch.count);
		lt2_prepare_batch.said_classic = 1;
		lt2_state.light_read_valid = 0;
		xgpu_vulkan_lt2_read_set(NULL);
		lt2_section_close();
		xgpu_vulkan_pass_owner("AO");
		return 0;
	}
	/* (a reload's kernels: made again from its files from this frame) */
	lt2_kernels_reload();
	/* Update canonical per-frame camera continuity once at the top of the LT2 frame. */
	if (inputs && pass)
	{
		const struct xgpu_vulkan_image_description *in_size = xgpu_vulkan_image_description(inputs);
		uint32_t cur_w = in_size ? in_size->width : 0u;
		uint32_t cur_h = in_size ? in_size->height : 0u;
		int res_changed = lt2_state.camera.initialized &&
			(cur_w != lt2_state.camera_last_width || cur_h != lt2_state.camera_last_height);
		int photo_changed = lt2_state.camera.initialized &&
			(lt2_photo_mode.active != lt2_state.camera_last_photo_active);
		uint64_t bsp_gen = xgpu_vulkan_lt2_bake_lamps_generation();
		int scene_reset = xgpu_vulkan_lt2_bake_holding();
		int has_previous = pass->history[0] > 0.0f;

		pt_camera_continuity_update(&lt2_state.camera,
			pass->camera, pass->previous,
			pass->corners, pass->previous_corners,
			bsp_gen, scene_reset, photo_changed, res_changed, has_previous);
		lt2_state.camera_last_width = cur_w;
		lt2_state.camera_last_height = cur_h;
		lt2_state.camera_last_photo_active = lt2_photo_mode.active;
	}
	/* (the readers' light named only where this frame drew it: its images
	let go of in the occlusion set where it did not) */
	lt2_derived_barriers_refresh();
	lt2_state.frame_barriers_checked = 0u;
	lt2_state.frame_barriers_emitted = 0u;
	lt2_state.frame_barriers_elided_derived = 0u;
	lt2_state.frame_barriers_elided_explicit = 0u;
	lt2_state.light_read_valid = 0;
	pt_transient_pool_begin_frame();
	drawn = pt_rr_draw(inputs, pass, cells, block);
	if (drawn && lt2_state.frame_barriers_checked > 0u &&
		(lt2_state.log_barriers_on || (!lt2_state.logged_barriers_once && lt2_state.drawn_frames >= 16u)))
	{
		host_logf(HOST_LOG_INFO,
			"vulkan: lt2: derived barriers %s (checked=%u emitted=%u elided_derived=%u elided_explicit=%u)",
			(lt2_state.derived_barriers_on && lt2_state.reloads_seen == 0u) ? "on" : "off",
			lt2_state.frame_barriers_checked, lt2_state.frame_barriers_emitted,
			lt2_state.frame_barriers_elided_derived, lt2_state.frame_barriers_elided_explicit);
		lt2_state.logged_barriers_once = 1;
	}
	if (!drawn || !lt2_state.light_read_valid)
	{
		lt2_state.light_read_valid = 0;
		xgpu_vulkan_lt2_read_set(NULL);
	}
	if (lt2_state.cycle_hold)
	{
		if (lt2_state.cycle_frames % lt2_state.cycle_hold == 0)
			host_logf(HOST_LOG_INFO, "vulkan: lt2: view %d from lt2's frame %lu", xgpu_vulkan_lt2_view(),
				lt2_state.cycle_frames);
		lt2_state.cycle_frames++;
	}

	/* Ensure any pending Window 1 prepass async work is synchronized before returning
	 * (in case lt2_draw returned early). Window 2 POST async work (lights_air + sharc + regir)
	 * is intentionally NOT waited here: it kicks right before DLSS-RR / FSR 4 and waits at the
	 * next frame's PREPASS_BEGIN (or before PT compute if buffer-only). */
	xgpu_vulkan_lt2_prepass_async_wait();
	/* (the frame's piece of outside work ended: the draws after it wait for
	it, its full barrier) */
	lt2_section_close();
	/* (the pre-pass's end's own owner again: its caller's, xgpu_vulkan_stream.c's PASS_OWNER_AO) */
	xgpu_vulkan_pass_owner("AO");
	return drawn;
}

int xgpu_vulkan_lt2_held(void)
{
	return lt2_state.on && lt2_state.held;
}

uint32_t xgpu_vulkan_lt2_whole_frames(void)
{
	return lt2_state.whole_frames;
}

uint64_t xgpu_vulkan_lt2_drawn_frames(void)
{
	return lt2_state.drawn_frames;
}

/* whether this frame made lane V's fog grid (the light grid with its fog
layers, bound for the compose and the transparents); 0 none (no fog, or lt2
off) */
int xgpu_vulkan_lt2_volume_drawn(void)
{
	return lt2_state.on && lt2_state.volume;
}

int xgpu_vulkan_lt2_light_read(struct xgpu_vulkan_lt2_light_read *read)
{
	memset(read, 0, sizeof(*read));
	if (!lt2_state.on || !lt2_state.light_read_valid)
		return 0;
	*read = lt2_state.light_read;
	return read->light != NULL;
}
