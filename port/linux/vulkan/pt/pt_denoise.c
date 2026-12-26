/*
PT_DENOISE.C

Host driver for the native FP16 ReBLUR temporal + multi-pass A-Trous denoiser
(lt2_pt_reblur_temporal.comp + lt2_pt_reblur_atrous.comp@0/@1).
Strict C89 (-std=gnu89).
*/

#include "pt_denoise.h"
#include "pt_internal.h"
#include "pt_slots.h"
#include "pt_transient_pool.h"
#include "pt_wf_internal.h"
#include "xgpu_vulkan_dlss.h"
#include "xgpu_vulkan_fsr.h"
#include "xgpu_vulkan_loading.h"
#include "xgpu_vulkan_lt2.h"
#include "xgpu_vulkan_lt2_primary.h"
#include "xgpu_vulkan_lt2_visibility.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define REBLUR_FLAG_HALF_ENV (1u << 5u)
#define REBLUR_TEMPORAL_SPEC_PREBUILT_GUIDE 4u

struct pt_reblur_own
{
	uint32_t seed[4];
	int32_t full_corners[4];
	int32_t band[4]; /* [0]=band_y0 (8-px aligned rel rect.y), [1]=band_y1 (excl), [2]=floatBits(render_scale), [3]=0 */
};

static void pt_denoise_unbind_temps(struct xgpu_vulkan_lt2_frame *frame, int unbind_decal,
	int unbind_compose, int bloom_slot)
{
	xgpu_vulkan_lt2_set_image(frame, PT_IMG_REBLUR_DIFF_PREV, NULL);
	xgpu_vulkan_lt2_set_image(frame, PT_IMG_REBLUR_SPEC_PREV, NULL);
	xgpu_vulkan_lt2_set_image(frame, PT_IMG_REBLUR_MOM_PREV, NULL);
	xgpu_vulkan_lt2_set_image(frame, PT_IMG_REBLUR_LEN_PREV, NULL);
	xgpu_vulkan_lt2_set_image(frame, PT_IMG_REBLUR_DIFF_CURR, NULL);
	xgpu_vulkan_lt2_set_image(frame, PT_IMG_REBLUR_SPEC_CURR, NULL);
	xgpu_vulkan_lt2_set_image(frame, PT_IMG_REBLUR_MOM_CURR, NULL);
	xgpu_vulkan_lt2_set_image(frame, PT_IMG_REBLUR_LEN_CURR, NULL);
	xgpu_vulkan_lt2_set_image(frame, PT_IMG_ATROUS_DIFF_OUT, NULL);
	xgpu_vulkan_lt2_set_image(frame, PT_IMG_ATROUS_SPEC_OUT, NULL);
	xgpu_vulkan_lt2_set_image(frame, PT_IMG_ATROUS_VAR_IN, NULL);
	xgpu_vulkan_lt2_set_image(frame, PT_IMG_ATROUS_VAR_OUT, NULL);
	xgpu_vulkan_lt2_set_image(frame, PT_IMG_REBLUR_GUIDE, NULL);
	if (unbind_decal)
		xgpu_vulkan_lt2_set_image(frame, PT_IMG_DECAL_LIGHT, NULL);
	if (unbind_compose)
		xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_COMPOSE_OUT, NULL);
	if (bloom_slot >= 0)
		xgpu_vulkan_lt2_set_image(frame, bloom_slot, NULL);
}

int pt_denoise_enabled(void)
{
	static unsigned gen;
	static int cached = 1;
	const char *env;

	if (xgpu_vulkan_lt2_settings_fresh(&gen))
	{
		env = getenv("HALO_PT_REBLUR");
		cached = (env && strcmp(env, "0") == 0) ? 0 : 1;
	}
	return cached;
}

static int pt_denoise_adaptive_enabled(void)
{
	static unsigned gen;
	static int cached = 1;
	const char *env;

	if (xgpu_vulkan_lt2_settings_fresh(&gen))
	{
		env = getenv("HALO_REBLUR_ADAPTIVE");
		cached = (env && strcmp(env, "0") == 0) ? 0 : 1;
	}
	return cached;
}

static int pt_denoise_pass_count(uint32_t frame_width, int pt_recommended)
{
	static unsigned gen;
	static int env_override = -1;
	const char *env;

	if (xgpu_vulkan_lt2_settings_fresh(&gen) || env_override < 0)
	{
		env = getenv("HALO_REBLUR_PASSES");
		if (!env || !env[0])
			env = getenv("HALO_PT_REBLUR_PASSES");
		if (env && strcmp(env, "2") == 0)
			env_override = 2;
		else if (env && strcmp(env, "3") == 0)
			env_override = 3;
		else if (env && strcmp(env, "4") == 0)
			env_override = 4;
		else
			env_override = 0;
	}
	if (env_override > 0)
		return env_override;
	if (!pt_recommended && frame_width <= 960u)
		return 2;
	/* 4-pass {1, 3, 5, 7} all-odd A-Trous schedule on all desktop/iGPU targets (> 960 px)
	 * so step-5 closes the 2x2 quad_di gap and eliminates persistent dark-floor boil
	 * (HALO_REBLUR_PASSES=3 forces 3-pass {1, 3, 7} for A/B verification). */
	return 4;
}

static int pt_str_contains_ci(const char *haystack, const char *needle)
{
	size_t i;

	if (!haystack || !needle || !needle[0])
		return 0;
	for (; *haystack; ++haystack)
	{
		for (i = 0; needle[i]; ++i)
		{
			unsigned char a = (unsigned char)haystack[i];
			unsigned char b = (unsigned char)needle[i];

			if (!a)
				return 0;
			if (a >= 'a' && a <= 'z')
				a = (unsigned char)(a - ('a' - 'A'));
			if (b >= 'a' && b <= 'z')
				b = (unsigned char)(b - ('a' - 'A'));
			if (a != b)
				break;
		}
		if (!needle[i])
			return 1;
	}
	return 0;
}

static uint64_t pt_denoise_band_budget_bytes(const struct xgpu_vulkan_capabilities *caps, int pass_count)
{
	const char *dev = (caps && caps->device[0]) ? caps->device : "";

	/* Discrete RT GPUs (RTX >= 8 GB, RX 7700/7800/7900, RX 9000): 36-96 MB L2 / Infinity Cache.
	 * Keep 4-pass (!zero_overlap_atrous) at 32 MiB so cross-band halo recomputation stays <= 8%;
	 * 3-pass wave32 (zero_overlap_atrous == 1, 0% duplicate work) targets 28 MiB. */
	if (caps && caps->pt_recommended)
		return (pass_count >= 4) ? (32ull << 20) : (28ull << 20);

	/* Discrete AMD RDNA 2/3 cards outside pt_recommended (RX 6600-6950 / RX 7600 / W6x00)
	 * carry 32-128 MB Infinity Cache. */
	if (xgpu_vulkan_prefer_wave32() &&
		(pt_str_contains_ci(dev, "RX ") || pt_str_contains_ci(dev, "NAVI") ||
		 pt_str_contains_ci(dev, "GFX1030") || pt_str_contains_ci(dev, "GFX1031") ||
		 pt_str_contains_ci(dev, "GFX1032") || pt_str_contains_ci(dev, "GFX1102")))
		return 28ull << 20;

	/* Large-MALL iGPU: AMD Strix Halo (Radeon 8060S/8050S/8040S, GFX1151, 32 MB MALL).
	 * Target 24 MiB (with explicit wavefront halo rows subtracted) so Temporal prev reads +
	 * 42 B/px live ReBLUR buffers + compose albedo/emission fit cleanly inside 32 MB MALL
	 * (720p -> 2, 1707x960 -> 3, 1080p -> 4, 1440p -> 7, 4K -> 16). */
	if (pt_str_contains_ci(dev, "8060S") || pt_str_contains_ci(dev, "8050S") ||
		pt_str_contains_ci(dev, "8040S") || pt_str_contains_ci(dev, "GFX1151") ||
		pt_str_contains_ci(dev, "STRIX HALO"))
		return 24ull << 20;

	/* Small-L2 integrated / handheld / mobile GPUs (Steam Deck Van Gogh 4 MB L2,
	 * Z1E / 780M / 890M / 680M 2-4 MB L2, Lunar Lake / Adreno, or 6 GB 3-4 MB L2 dGPUs):
	 * Target 3 MiB per band (clamped to >= 64 rows/band) so the active working set stays
	 * inside 4 MB L2 instead of spilling 70-94 MB/fr to LPDDR5. */
	return 3ull << 20;
}

static int pt_denoise_band_count(uint32_t frame_width, uint32_t frame_height,
	int pass_count, const struct xgpu_vulkan_capabilities *caps)
{
	static unsigned gen;
	static int env_override = -1;
	const char *env;
	uint64_t budget_bytes;
	uint64_t c_bpp;
	uint64_t bytes_per_px;
	uint64_t row_bytes;
	uint64_t halo_rows;
	uint64_t budget_rows;
	uint64_t usable_rows;
	uint64_t bands;
	int max_bands;

	if (xgpu_vulkan_lt2_settings_fresh(&gen) || env_override < 0)
	{
		env = getenv("HALO_REBLUR_BANDS");
		if (env && env[0])
		{
			int v = atoi(env);

			if (v <= 1)
				env_override = 1;
			else if (v > 16)
				env_override = 16;
			else
				env_override = v;
		}
		else
			env_override = 0;
	}
	if (frame_width == 0u || frame_height < 128u)
		return 1;
	if (env_override > 0)
		return env_override;

	/* Wave 49A + 60A + 75B: Cache-budget-driven horizontal wavefront banding.
	 * Live per-band working set across Temporal -> A-Trous:
	 *   - 2-pass {1,3}:     reblur_diff/spec (2*c) + mom (4) + len (2) + guide (8)
	 *                       + atrous_0 (2*c+2) = 4*c + 16  (32 B/px with R11G11B10F)
	 *   - 3/4-pass {1,3,7}: + atrous_1 (2*c+2) = 6*c + 18  (42 B/px with R11G11B10F)
	 * Subtract Band-0 wavefront shift halo (16/24/32 rows for 2/3/4 passes) so every
	 * band stays resident inside the GPU's L2 / MALL / Infinity Cache. */
	budget_bytes = pt_denoise_band_budget_bytes(caps, pass_count);
	c_bpp = (caps && caps->r11g11b10f_material) ? 4ull : 8ull;
	bytes_per_px = (pass_count >= 3) ? (6ull * c_bpp + 18ull) : (4ull * c_bpp + 16ull);
	row_bytes = (uint64_t)frame_width * bytes_per_px;
	if (row_bytes == 0ull)
		return 1;

	halo_rows = (pass_count <= 2) ? 16ull : ((pass_count == 3) ? 24ull : 32ull);
	budget_rows = budget_bytes / row_bytes;
	if (budget_rows > halo_rows + 64ull)
		usable_rows = budget_rows - halo_rows;
	else
		usable_rows = 64ull;

	bands = ((uint64_t)frame_height + usable_rows - 1ull) / usable_rows;
	max_bands = (pass_count >= 4) ? 8 : 16;
	if ((uint64_t)(frame_height / 64u) < (uint64_t)max_bands)
		max_bands = (int)(frame_height / 64u);
	if (max_bands < 1)
		max_bands = 1;
	if (bands < 1ull)
		bands = 1ull;
	else if (bands > (uint64_t)max_bands)
		bands = (uint64_t)max_bands;
	return (int)bands;
}

static uint8_t denoise_len_fmt = XGPU_VULKAN_FORMAT_RG8;
static uint8_t denoise_reactive_fmt = XGPU_VULKAN_FORMAT_COVERAGE;

void pt_denoise_reserve_transients(const struct xgpu_vulkan_lt2_frame *frame, int rr)
{
	struct xgpu_vulkan_capabilities caps;
	uint8_t r11_fmt;
	uint32_t atrous_first_phase;
	int pass_count;

	if (rr || !pt_denoise_enabled() || !frame || !frame->width || !frame->height)
	{
		pt_transient_pool_unreserve(PT_TRANSIENT_ATROUS_DIFF_0);
		pt_transient_pool_unreserve(PT_TRANSIENT_ATROUS_DIFF_1);
		pt_transient_pool_unreserve(PT_TRANSIENT_ATROUS_SPEC_0);
		pt_transient_pool_unreserve(PT_TRANSIENT_ATROUS_SPEC_1);
		pt_transient_pool_unreserve(PT_TRANSIENT_ATROUS_VAR_0);
		pt_transient_pool_unreserve(PT_TRANSIENT_ATROUS_VAR_1);
		return;
	}
	xgpu_vulkan_capabilities(&caps);
	r11_fmt = caps.r11g11b10f_material ? XGPU_VULKAN_FORMAT_R11G11B10F : XGPU_VULKAN_FORMAT_RGBA16F;
	pass_count = pt_denoise_pass_count(frame->width, caps.pt_recommended);
	/* Wave 49A: When banded scheduling interleaves temporal (Phase 2) and A-Trous
	 * (Phase 3) band-by-band, A-Trous scratch images must NOT alias Phase-2 inputs
	 * (wf_prim_rad / wf_half_mat / wf_indirect_half) that later bands' temporal
	 * dispatches still read; they still alias Phase 0..1 DI_RES_TEMP cleanly. */
	atrous_first_phase = (pt_denoise_band_count(frame->width, frame->height, pass_count, &caps) > 1)
		? PT_PHASE_BOUNCE_TO_TEMPORAL : PT_PHASE_DENOISE_ATROUS;
	pt_transient_pool_reserve(PT_TRANSIENT_ATROUS_DIFF_0, r11_fmt, frame->width, frame->height,
		atrous_first_phase, PT_PHASE_DENOISE_ATROUS);
	pt_transient_pool_reserve(PT_TRANSIENT_ATROUS_SPEC_0, r11_fmt, frame->width, frame->height,
		atrous_first_phase, PT_PHASE_DENOISE_ATROUS);
	/* Wave 42A + 48C: Compact 2 B/px RG8 log2-std variance. Pass 0 reads variance directly
	 * from MALL-hot reblur_mom[next].ga, so BOTH atrous_var[0] and atrous_var[1] live strictly
	 * inside [atrous_first_phase, PT_PHASE_DENOISE_ATROUS]. */
	pt_transient_pool_reserve(PT_TRANSIENT_ATROUS_VAR_0, denoise_len_fmt, frame->width, frame->height,
		atrous_first_phase, PT_PHASE_DENOISE_ATROUS);
	/* Wave 74B: 2-pass ReBLUR (<=960w / Steam Deck) only writes atrous_*[0] (acquire_n = 3)
	 * and never acquires or touches atrous_*[1]; skip reserving 10 B/px of dead scratch VRAM. */
	if (pass_count >= 3)
	{
		pt_transient_pool_reserve(PT_TRANSIENT_ATROUS_DIFF_1, r11_fmt, frame->width, frame->height,
			atrous_first_phase, PT_PHASE_DENOISE_ATROUS);
		pt_transient_pool_reserve(PT_TRANSIENT_ATROUS_SPEC_1, r11_fmt, frame->width, frame->height,
			atrous_first_phase, PT_PHASE_DENOISE_ATROUS);
		pt_transient_pool_reserve(PT_TRANSIENT_ATROUS_VAR_1, denoise_len_fmt, frame->width, frame->height,
			atrous_first_phase, PT_PHASE_DENOISE_ATROUS);
	}
	else
	{
		pt_transient_pool_unreserve(PT_TRANSIENT_ATROUS_DIFF_1);
		pt_transient_pool_unreserve(PT_TRANSIENT_ATROUS_SPEC_1);
		pt_transient_pool_unreserve(PT_TRANSIENT_ATROUS_VAR_1);
	}
}

static struct xgpu_vulkan_image *denoise_owned_geom_prev;
static uint64_t denoise_owned_geom_frame;
static uint32_t denoise_owned_geom_w, denoise_owned_geom_h;
static int32_t denoise_owned_geom_rect[4];

struct xgpu_vulkan_image *pt_denoise_prev_guide(uint32_t width, uint32_t height,
	const int32_t rectangle[4], uint64_t frame_number)
{
	if (!denoise_owned_geom_prev || !rectangle || frame_number == 0)
		return NULL;
	if (denoise_owned_geom_frame + 1 != frame_number ||
		denoise_owned_geom_w != width || denoise_owned_geom_h != height)
		return NULL;
	if (rectangle[0] < denoise_owned_geom_rect[0] || rectangle[1] < denoise_owned_geom_rect[1] ||
		rectangle[2] > denoise_owned_geom_rect[2] || rectangle[3] > denoise_owned_geom_rect[3])
		return NULL;
	return denoise_owned_geom_prev;
}

struct xgpu_vulkan_image *pt_denoise_run(
	struct xgpu_vulkan_lt2_frame *frame,
	struct xgpu_vulkan_image *raw,
	struct xgpu_vulkan_image *compose_into,
	int compose_clear,
	int compose_air,
	const int32_t full_corners[4],
	int wf_surf,
	uint32_t wf_max_rays,
	int *composed_out)
{
	static struct xgpu_vulkan_image *reblur_diff[2];
	static struct xgpu_vulkan_image *reblur_stab_d[2];
	static struct xgpu_vulkan_image *reblur_stab_s[2];
	static struct xgpu_vulkan_image *reblur_spec[2];
	static struct xgpu_vulkan_image *reblur_mom[2];
	static struct xgpu_vulkan_image *reblur_len[2];
	static struct xgpu_vulkan_image *reblur_geom[2];
	static struct xgpu_vulkan_image *reblur_geom_last;
	static struct xgpu_vulkan_image *reblur_reactive;
	static struct xgpu_vulkan_image *reblur_half_env;
	static struct xgpu_vulkan_image *light_out;
	static uint32_t width, height, parity;
	static int32_t rectangle[4];
	static unsigned generation;
	static uint64_t last;
	static int valid, last_wf_surf;

	struct xgpu_vulkan_image *atrous_diff[2];
	struct xgpu_vulkan_image *atrous_spec[2];
	struct xgpu_vulkan_image *atrous_var[2];

	uint64_t number;
	uint32_t next;
	int spec_wf;
	uint32_t checker_phase;
	uint32_t mode_flags;
	uint32_t reuse;
	const struct pt_camera_continuity *cam_cont;
	int cam_cut;
	struct pt_reblur_own own;
	struct xgpu_vulkan_capabilities caps;
	uint8_t r11_fmt;
	int fuse_compose;
	int interleaved_light;
	int want_reactive;
	int emit_reactive;
	int want_half_env;
	int emit_half_env;
	int pass_count;
	int band_count;
	int zero_overlap_atrous;
	int b;
	int in_idx;
	int var_in_idx;
	int i;
	int32_t rect_y0, rect_y1, rect_h;
	uint32_t total_wg_y;
	int32_t pass_halo[4];
	int32_t temp_shift;
	float render_scale = 1.0f;
	int32_t render_scale_bits = 0;
	struct xgpu_vulkan_image *decal_light;
	struct xgpu_vulkan_image *bloom_out = NULL;
	uint32_t bloom_flags = 0u;
	int bloom_slot = -1;
	struct xgpu_vulkan_image *prebuilt_guide = NULL;
	struct xgpu_vulkan_image *guide_curr;
	int use_prebuilt_guide = 0;
	uint32_t groups[3];
	uint32_t temporal_mode;
	uint32_t temporal_spec;
	char temporal_key[48];
	char atrous_key[48];
	const uint32_t steps_3[3] = { 1u, 3u, 7u };
	/* Pillar 5: All-odd 4-pass schedule {1, 3, 5, 7} (Pass 2 uses exact radius-5 rotated
	 * cross (+-4,+-3)/(+-3,+-4) where |dx|+|dy|=7 is odd) so EVERY A-Trous pass couples
	 * across 2x1 checkerboard parity instead of 0% cross-parity coupling on {2, 4, 8}. */
	const uint32_t steps_4[4] = { 1u, 3u, 5u, 7u };
	const uint32_t *steps;
	int written_p1[7];
	int written_p1_count;
	const int written_mid[3] = {
		PT_IMG_ATROUS_DIFF_OUT,
		PT_IMG_ATROUS_SPEC_OUT,
		PT_IMG_ATROUS_VAR_OUT
	};
	int written_last[5];
	int written_last_count;

	if (composed_out)
		*composed_out = 0;
	if (!frame)
		return NULL;

	spec_wf = wf_surf & 0xFF;
	if (spec_wf == 0)
		return NULL;

	number = xgpu_vulkan_frame_number();
	next = parity ^ 1u;
	checker_phase = (uint32_t)((wf_surf >> 8) & 3) << REBLUR_PHASE_SHIFT;

	mode_flags = REBLUR_FLAG_WF_SURF;
	if (!pt_denoise_adaptive_enabled())
		mode_flags |= REBLUR_FLAG_NO_FAST;
	if (spec_wf >= 15)
	{
		mode_flags |= REBLUR_FLAG_QUAD_DI | REBLUR_FLAG_HALF_UP;
		temporal_mode = REBLUR_TEMPORAL_MODE_QUAD;
	}
	else if (spec_wf >= 7)
	{
		mode_flags |= REBLUR_FLAG_CHECKER_DI | REBLUR_FLAG_HALF_UP;
		temporal_mode = REBLUR_TEMPORAL_MODE_CHECKER;
	}
	else if (spec_wf >= 3)
	{
		mode_flags |= REBLUR_FLAG_HALF_UP;
		temporal_mode = REBLUR_TEMPORAL_MODE_HALF;
	}
	else
		temporal_mode = REBLUR_TEMPORAL_MODE_FULL;

	if (frame->scale == 1 &&
		(temporal_mode == REBLUR_TEMPORAL_MODE_QUAD ||
		 temporal_mode == REBLUR_TEMPORAL_MODE_CHECKER ||
		 temporal_mode == REBLUR_TEMPORAL_MODE_FULL) &&
		!xgpu_vulkan_lt2_rain_active())
	{
		/* Wave 63A: lt2_pbr_blood.comp patches canonical 8 B/px REBLUR_GUIDE on blood-covered
		 * pixels, keeping reblur_temporal@7 (quad), @6 (checker), and @4 (full) SPEC_PREBUILT_GUIDE active. */
		prebuilt_guide = xgpu_vulkan_lt2_primary_reblur_guide(
			frame->width, frame->height, frame->rectangle, number);
		if (prebuilt_guide && prebuilt_guide != reblur_geom_last)
			use_prebuilt_guide = 1;
	}
	temporal_spec = temporal_mode | (use_prebuilt_guide ? REBLUR_TEMPORAL_SPEC_PREBUILT_GUIDE : 0u);
	snprintf(temporal_key, sizeof(temporal_key), "lt2_pt_reblur_temporal.comp@%x", temporal_spec);

	cam_cont = pt_camera_continuity_current();
	cam_cut = frame->cut || (cam_cont && cam_cont->initialized && cam_cont->is_cut);
	if ((cam_cont && cam_cont->initialized && cam_cont->is_still) ||
		(frame->pass && pt_camera_unjittered_equal(frame->pass->camera, frame->pass->previous) &&
		 !memcmp(frame->pass->corners, frame->pass->previous_corners, sizeof(frame->pass->corners))))
		mode_flags |= REBLUR_FLAG_CAM_POSE_STILL;
	reuse = (uint32_t)(valid && !cam_cut && number == last + 1 &&
		width == frame->width && height == frame->height &&
		spec_wf == last_wf_surf &&
		!memcmp(rectangle, frame->rectangle, sizeof(rectangle)) &&
		reblur_diff[parity] != NULL && reblur_spec[parity] != NULL &&
		reblur_mom[parity] != NULL && reblur_len[parity] != NULL &&
		reblur_geom_last != NULL);

	if (xgpu_vulkan_lt2_settings_fresh(&generation))
		reuse = 0u;
	valid = 0;

	xgpu_vulkan_capabilities(&caps);
	r11_fmt = caps.r11g11b10f_material ? XGPU_VULKAN_FORMAT_R11G11B10F : XGPU_VULKAN_FORMAT_RGBA16F;

	fuse_compose = 0;
	if (compose_into && xgpu_vulkan_image_storage(compose_into) && frame->scale == 1)
	{
		const struct xgpu_vulkan_image_description *cd = xgpu_vulkan_image_description(compose_into);

		if (cd && cd->width == frame->full_width && cd->height == frame->full_height)
			fuse_compose = 1;
	}
	/* Wave 74B: Under fused compose (fuse_compose == 1), PT_IMG_LIGHT_NOW holds single-width
	 * W x H diffuse light only (for forward rt_bounce_add draws) with lt2_pt.spec_half_unwritten = 1,
	 * matching NVIDIA DLSS-RR and eliminating 4 B/px of dead right-half writes + half VRAM.
	 * When !fuse_compose, keep canonical 2*W x (H+1) ([0..W-1] diffuse, [W..2*W-1] specular). */
	interleaved_light = 0;

	reblur_diff[next] = xgpu_vulkan_lt2_image(reblur_diff[next], r11_fmt, frame->width, frame->height);
	reblur_stab_d[next] = xgpu_vulkan_lt2_image(reblur_stab_d[next], r11_fmt, frame->width, frame->height);
	reblur_stab_s[next] = xgpu_vulkan_lt2_image(reblur_stab_s[next], r11_fmt, frame->width, frame->height);
	reblur_spec[next] = xgpu_vulkan_lt2_image(reblur_spec[next], r11_fmt, frame->width, frame->height);
	/* Wave 42A: Compact 4 B/px RGBA8 log2-encoded moments (halves 33.2 MB -> 16.6 MB DRAM/frame
	 * while preserving hardware linear filtering and <0.31x sigma_lag precision across [0,1024]). */
	reblur_mom[next] = xgpu_vulkan_lt2_image(reblur_mom[next], XGPU_VULKAN_FORMAT_RGBA8, frame->width, frame->height);
	reblur_len[next] = xgpu_vulkan_lt2_image(reblur_len[next], denoise_len_fmt, frame->width, frame->height);
	if (denoise_len_fmt == XGPU_VULKAN_FORMAT_RG8 && reblur_len[next] && !xgpu_vulkan_image_storage(reblur_len[next]))
	{
		denoise_len_fmt = XGPU_VULKAN_FORMAT_RGBA8;
		reblur_len[next] = xgpu_vulkan_lt2_image(reblur_len[next], denoise_len_fmt, frame->width, frame->height);
	}
	/* Wave 46A: Allocate A-Trous scratch images from the unified physical memory-aliasing pool.
	 * Lifetime audit (lt2_pt_reblur_temporal.comp + lt2_pt_reblur_atrous.comp):
	 *   - atrous_var[0] is written in Pass 1 (temporal, while wf_prim_rad & wf_indirect_half are
	 *     still live) and read/written across A-Trous -> [PT_PHASE_BOUNCE_TO_TEMPORAL, PT_PHASE_DENOISE_ATROUS].
	 *   - atrous_diff[0/1], atrous_spec[0/1], atrous_var[1] are untouched until A-Trous Pass 0
	 *     -> [PT_PHASE_DENOISE_ATROUS, PT_PHASE_DENOISE_ATROUS].
	 *   - Steady-state no-op when pt_wf_ensure_images() pre-reserved these 6 slots at frame start. */
	pt_denoise_reserve_transients(frame, 0);
	if (!pt_transient_pool_realise())
		return NULL;
	atrous_diff[0] = pt_transient_pool_get_image(PT_TRANSIENT_ATROUS_DIFF_0);
	atrous_diff[1] = pt_transient_pool_get_image(PT_TRANSIENT_ATROUS_DIFF_1);
	atrous_spec[0] = pt_transient_pool_get_image(PT_TRANSIENT_ATROUS_SPEC_0);
	atrous_spec[1] = pt_transient_pool_get_image(PT_TRANSIENT_ATROUS_SPEC_1);
	atrous_var[0] = pt_transient_pool_get_image(PT_TRANSIENT_ATROUS_VAR_0);
	atrous_var[1] = pt_transient_pool_get_image(PT_TRANSIENT_ATROUS_VAR_1);
	if (use_prebuilt_guide)
		guide_curr = prebuilt_guide;
	else
	{
		reblur_geom[next] = xgpu_vulkan_lt2_image(reblur_geom[next], XGPU_VULKAN_FORMAT_RG32_UINT, frame->width, frame->height);
		guide_curr = reblur_geom[next];
	}
	/* FSR 3.1 is removed and FSR 4's neural network runs without a heuristic reactive mask
	 * (feeding ReBLUR's lag_d/lag_s mask causes FSR 4 to drop temporal stability on dynamic
	 * lights, shadows, and moving characters). Skip allocating and writing reblur_reactive. */
	want_reactive = 0;
	if (want_reactive)
	{
		reblur_reactive = xgpu_vulkan_lt2_image(reblur_reactive, denoise_reactive_fmt, frame->width, frame->height);
		if (denoise_reactive_fmt == XGPU_VULKAN_FORMAT_COVERAGE && reblur_reactive &&
			!xgpu_vulkan_image_storage(reblur_reactive))
		{
			denoise_reactive_fmt = XGPU_VULKAN_FORMAT_R16F;
			reblur_reactive = xgpu_vulkan_lt2_image(reblur_reactive, denoise_reactive_fmt, frame->width, frame->height);
		}
	}
	emit_reactive = (want_reactive && reblur_reactive != NULL && xgpu_vulkan_image_storage(reblur_reactive));
	/* Full-res EnvBRDF re-modulation preserves crisp per-pixel bump Fresnel and metallic
	 * panel/bevel masks on glossy world floors (matte dielectrics r >= 0.35 and rough metals
	 * r >= 0.55 are already folded into diffuse so only glossy pixels fetch WF_IMG_PT_MAT). */
	want_half_env = 0;
	if (want_half_env)
		reblur_half_env = xgpu_vulkan_lt2_image(reblur_half_env, XGPU_VULKAN_FORMAT_RG32_UINT,
			(frame->width + 1u) / 2u, (frame->height + 1u) / 2u);
	emit_half_env = (want_half_env && reblur_half_env != NULL && xgpu_vulkan_image_storage(reblur_half_env));
	{
		int single_width_light = fuse_compose && !lt2_pt.keep_spec_half;

		light_out = xgpu_vulkan_lt2_image(light_out, r11_fmt,
			single_width_light ? frame->width : (2u * frame->width),
			(single_width_light || interleaved_light) ? frame->height : (frame->height + 1u));
	}

	pass_count = pt_denoise_pass_count(frame->width, caps.pt_recommended);
	if (!reblur_diff[next] || !reblur_stab_d[next] || !reblur_stab_s[next] || !reblur_spec[next] || !reblur_mom[next] || !reblur_len[next] ||
		!atrous_diff[0] || !atrous_spec[0] || !atrous_var[0] ||
		(pass_count >= 3 && (!atrous_diff[1] || !atrous_spec[1] || !atrous_var[1])) ||
		!guide_curr || !light_out)
		return NULL;

	rect_y0 = frame->rectangle[1];
	rect_y1 = frame->rectangle[3];
	rect_h = rect_y1 - rect_y0;
	if (rect_h <= 0 || frame->rectangle[2] <= frame->rectangle[0])
		return NULL;

	steps = (pass_count == 4) ? steps_4 : steps_3;
	band_count = pt_denoise_band_count(frame->width, frame->height, pass_count, &caps);
	if (rect_h < 128)
		band_count = 1;
	else if (band_count > rect_h / 64)
		band_count = rect_h / 64;
	if (band_count < 1)
		band_count = 1;

	/* Wave 49A: Compute exact 8-px aligned backward halo shifts for banded scheduling.
	 * - For pass_count <= 3 ({1,3} and {1,3,7}), every pass writes to a disjoint buffer
	 *   (temporal -> reblur_*[next], pass 0 -> atrous_*[0], pass 1 -> atrous_*[1], final -> light_out):
	 *   Shifted Zero-Overlap Wavefront Banding computes EVERY pixel of EVERY pass ONCE (0% duplicate work!).
	 * - For pass_count == 4 ({1,3,5,7}), Pass 2 overwrites atrous_*[0], so passes 0..2 use symmetric
	 *   8-px aligned overlap halos while Temporal STILL uses Shifted Zero-Overlap (0% duplicate temporal work!).
	 *   Every band's [band_y0, band_y1) is aligned to 8-px WG rows relative to rect_y0 so SPEC_STEP1_LDS
	 *   and quad_di half_env 4x4 tiles are 100% bit-exact with zero seams. */
	zero_overlap_atrous = (pass_count <= 3);
	memset(pass_halo, 0, sizeof(pass_halo));
	temp_shift = 0;
	if (band_count > 1)
	{
		pass_halo[pass_count - 1] = 0;
		for (i = pass_count - 2; i >= 0; --i)
			pass_halo[i] = (pass_halo[i + 1] + (int32_t)steps[i + 1] + 7) & ~7;
		temp_shift = (pass_halo[0] + (int32_t)steps[0] + 7) & ~7;
	}

	groups[0] = (uint32_t)(frame->rectangle[2] - frame->rectangle[0] + 7) / 8u;
	total_wg_y = (uint32_t)(rect_h + 7) / 8u;
	groups[2] = 1u;

	memset(&own, 0, sizeof(own));
	if (full_corners)
		memcpy(own.full_corners, full_corners, sizeof(own.full_corners));

	/* Wave 67C: Canonical display-to-internal render_scale packed as float bits in own.band[2]
	 * (zero extra push-constant bytes; 1.0f at native/offscreen or when pillarboxed/letterboxed 1:1). */
	{
		uint32_t disp_w = 0u, disp_h = 0u;
		uint32_t rr_w = 0u, rr_h = 0u;

		(void)xgpu_vulkan_loading_caption_size(&disp_w, &disp_h);
		if (disp_w > 16384u || disp_h > 16384u)
		{
			disp_w = 0u;
			disp_h = 0u;
		}
		xgpu_vulkan_dlss_rr_output_size(&rr_w, &rr_h);
		if (rr_w > disp_w && rr_w <= 16384u && rr_h > 0u && rr_h <= 16384u)
		{
			disp_w = rr_w;
			disp_h = rr_h;
		}
		if (disp_w > 0u && frame->full_width > 0u && frame->full_width < disp_w &&
			(disp_h == 0u || frame->full_height < disp_h))
		{
			float sx = (float)frame->full_width / (float)disp_w;
			float sy = (disp_h > 0u && frame->full_height > 0u)
				? ((float)frame->full_height / (float)disp_h) : sx;

			render_scale = (sx > sy) ? sx : sy;
			if (render_scale < 0.25f)
				render_scale = 0.25f;
			else if (render_scale > 1.0f)
				render_scale = 1.0f;
		}
		else
			render_scale = 1.0f;
		memcpy(&render_scale_bits, &render_scale, sizeof(render_scale_bits));
	}

	written_p1_count = 0;
	written_p1[written_p1_count++] = PT_IMG_REBLUR_DIFF_CURR;
	written_p1[written_p1_count++] = PT_IMG_REBLUR_SPEC_CURR;
	written_p1[written_p1_count++] = PT_IMG_REBLUR_MOM_CURR;
	written_p1[written_p1_count++] = PT_IMG_REBLUR_LEN_CURR;
	if (!use_prebuilt_guide)
		written_p1[written_p1_count++] = PT_IMG_REBLUR_GUIDE;
	if (emit_half_env)
		written_p1[written_p1_count++] = PT_IMG_ATROUS_SPEC_OUT;
	if (emit_reactive)
		written_p1[written_p1_count++] = PT_IMG_ATROUS_DIFF_OUT;

	decal_light = fuse_compose ? xgpu_vulkan_lt2_decal_light() : NULL;
	if (fuse_compose)
		bloom_out = xgpu_vulkan_lt2_bloom_prepare_for_compose(frame, compose_into, &bloom_flags, &bloom_slot);
	if (bloom_out && bloom_slot >= 0)
		xgpu_vulkan_lt2_set_image(frame, bloom_slot, bloom_out);

	/* When band_count > 1, acquire all A-Trous aliased scratch images ONCE before the band loop.
	 * pt_denoise_reserve_transients() reserves [PT_PHASE_BOUNCE_TO_TEMPORAL, PT_PHASE_DENOISE_ATROUS]
	 * so they only alias Phase 0..1 DI_RES_TEMP (never Phase-2 wf_prim_rad / wf_half_mat /
	 * wf_indirect_half). When band_count == 1, acquire after Temporal (exact Wave 48 Phase-3 alias). */
	if (band_count > 1)
	{
		static const uint32_t atrous_acquire_ids[6] = {
			PT_TRANSIENT_ATROUS_DIFF_0,
			PT_TRANSIENT_ATROUS_SPEC_0,
			PT_TRANSIENT_ATROUS_VAR_0,
			PT_TRANSIENT_ATROUS_DIFF_1,
			PT_TRANSIENT_ATROUS_SPEC_1,
			PT_TRANSIENT_ATROUS_VAR_1
		};
		uint32_t acquire_n = (pass_count >= 3) ? 6u : 3u;

		pt_transient_pool_acquire_many(frame, atrous_acquire_ids, acquire_n);
	}

	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_FINAL, raw);
	xgpu_vulkan_lt2_set_image(frame, PT_IMG_REBLUR_LEN_CURR, reblur_len[next]);
	xgpu_vulkan_lt2_set_image(frame, PT_IMG_REBLUR_GUIDE, guide_curr);

	for (b = 0; b < band_count; ++b)
	{
		uint32_t wg_y0 = (uint32_t)(((uint64_t)b * total_wg_y) / (uint64_t)band_count);
		uint32_t wg_y1 = (uint32_t)(((uint64_t)(b + 1) * total_wg_y) / (uint64_t)band_count);
		int32_t y0 = rect_y0 + (int32_t)(wg_y0 * 8u);
		int32_t y1 = (b == band_count - 1) ? rect_y1 : (rect_y0 + (int32_t)(wg_y1 * 8u));
		int32_t ty0, ty1;

		if (y1 > rect_y1)
			y1 = rect_y1;
		if (y0 >= y1)
			continue;

		if (b > 0)
		{
			/* Restore consistent slot state before Band b Temporal so every band hits
			 * the exact same cached persistent descriptor set as Band 0. */
			xgpu_vulkan_lt2_set_image(frame, PT_IMG_LIGHT_NOW, NULL);
			if (decal_light)
				xgpu_vulkan_lt2_set_image(frame, PT_IMG_DECAL_LIGHT, NULL);
			if (fuse_compose)
				xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_COMPOSE_OUT, NULL);
		}

		if (band_count == 1)
		{
			ty0 = rect_y0;
			ty1 = rect_y1;
		}
		else
		{
			ty0 = (b == 0) ? rect_y0 : (y0 + temp_shift);
			ty1 = (b == band_count - 1) ? rect_y1 : (y1 + temp_shift);
			if (ty0 > rect_y1)
				ty0 = rect_y1;
			if (ty1 > rect_y1)
				ty1 = rect_y1;
		}

		/* Pass 1: Temporal accumulation, virtual specular reprojection, antilag, variance & 8B/px guide.
		 * Variance is read directly from reblur_mom[next].ga by Pass 0 (zero ATROUS_VAR_OUT write). */
		if (ty0 < ty1)
		{
			own.seed[0] = reuse;
			own.seed[1] = wf_max_rays;
			own.seed[2] = (uint32_t)rect_y0;
			own.seed[3] = mode_flags | checker_phase |
				(emit_reactive ? REBLUR_FLAG_REACTIVE_OUT : 0u) |
				(emit_half_env ? REBLUR_FLAG_HALF_ENV : 0u);
			own.band[0] = ty0;
			own.band[1] = ty1;
			own.band[2] = render_scale_bits;
			own.band[3] = (int32_t)(number >> 2u);
			groups[1] = (uint32_t)(ty1 - ty0 + 7) / 8u;

			xgpu_vulkan_lt2_set_image(frame, PT_IMG_REBLUR_DIFF_PREV, reuse ? reblur_diff[parity] : NULL);
			xgpu_vulkan_lt2_set_image(frame, PT_IMG_REBLUR_SPEC_PREV, reuse ? reblur_spec[parity] : NULL);
			xgpu_vulkan_lt2_set_image(frame, PT_IMG_REBLUR_MOM_PREV, reuse ? reblur_mom[parity] : NULL);
			xgpu_vulkan_lt2_set_image(frame, PT_IMG_REBLUR_LEN_PREV, reuse ? reblur_len[parity] : NULL);
			xgpu_vulkan_lt2_set_image(frame, PT_IMG_REBLUR_DIFF_CURR, reblur_diff[next]);
			xgpu_vulkan_lt2_set_image(frame, PT_IMG_REBLUR_SPEC_CURR, reblur_spec[next]);
			xgpu_vulkan_lt2_set_image(frame, PT_IMG_REBLUR_MOM_CURR, reblur_mom[next]);
			xgpu_vulkan_lt2_set_image(frame, PT_IMG_REBLUR_GUIDE_PREV, reuse ? reblur_geom_last : NULL);
			xgpu_vulkan_lt2_set_image(frame, PT_IMG_ATROUS_VAR_OUT, NULL);
			xgpu_vulkan_lt2_set_image(frame, PT_IMG_ATROUS_DIFF_OUT, emit_reactive ? reblur_reactive : NULL);
			xgpu_vulkan_lt2_set_image(frame, PT_IMG_ATROUS_SPEC_OUT, emit_half_env ? reblur_half_env : NULL);

			if (!xgpu_vulkan_lt2_dispatch(frame, temporal_key, groups,
				&own, sizeof(own), written_p1, written_p1_count))
			{
				pt_denoise_unbind_temps(frame, 0, 0, bloom_slot);
				return NULL;
			}

			/* Unbind write-only Pass-1 persistent color/moment slots, Pass-1 reactive/half_env, & Pass-1-only
			 * prev guide before A-Trous ping-pong; keep PT_IMG_REBLUR_LEN_CURR and PT_IMG_REBLUR_GUIDE bound. */
			xgpu_vulkan_lt2_set_image(frame, PT_IMG_ATROUS_DIFF_OUT, NULL);
			xgpu_vulkan_lt2_set_image(frame, PT_IMG_ATROUS_SPEC_OUT, NULL);
			xgpu_vulkan_lt2_set_image(frame, PT_IMG_REBLUR_DIFF_CURR, NULL);
			xgpu_vulkan_lt2_set_image(frame, PT_IMG_REBLUR_SPEC_CURR, NULL);
			xgpu_vulkan_lt2_set_image(frame, PT_IMG_REBLUR_MOM_CURR, NULL);
			xgpu_vulkan_lt2_set_image(frame, PT_IMG_REBLUR_MOM_PREV, NULL);
			xgpu_vulkan_lt2_set_image(frame, PT_IMG_REBLUR_LEN_PREV, NULL);
			xgpu_vulkan_lt2_set_image(frame, PT_IMG_REBLUR_GUIDE_PREV, NULL);
		}

		if (band_count == 1)
		{
			static const uint32_t atrous_acquire_ids[6] = {
				PT_TRANSIENT_ATROUS_DIFF_0,
				PT_TRANSIENT_ATROUS_SPEC_0,
				PT_TRANSIENT_ATROUS_VAR_0,
				PT_TRANSIENT_ATROUS_DIFF_1,
				PT_TRANSIENT_ATROUS_SPEC_1,
				PT_TRANSIENT_ATROUS_VAR_1
			};
			uint32_t acquire_n = (pass_count >= 3) ? 6u : 3u;

			pt_transient_pool_acquire_many(frame, atrous_acquire_ids, acquire_n);
		}

		/* Passes 2..N: Multi-pass A-Trous spatial denoising (+ fused compose on final pass)
		 * on this band while temporal & intermediate outputs stay resident in 32 MB MALL. */
		in_idx = 1;
		var_in_idx = 1;

		for (i = 0; i < pass_count; ++i)
		{
			int is_last = (i == pass_count - 1);
			int out_idx = in_idx ^ 1;
			int var_out_idx = var_in_idx ^ 1;
			int32_t py0, py1;

			if (band_count == 1)
			{
				py0 = rect_y0;
				py1 = rect_y1;
			}
			else if (is_last)
			{
				py0 = y0;
				py1 = y1;
			}
			else if (zero_overlap_atrous)
			{
				py0 = (b == 0) ? rect_y0 : (y0 + pass_halo[i]);
				py1 = (b == band_count - 1) ? rect_y1 : (y1 + pass_halo[i]);
				if (py0 > rect_y1)
					py0 = rect_y1;
				if (py1 > rect_y1)
					py1 = rect_y1;
			}
			else
			{
				py0 = y0 - pass_halo[i];
				py1 = y1 + pass_halo[i];
				if (py0 < rect_y0)
					py0 = rect_y0;
				if (py1 > rect_y1)
					py1 = rect_y1;
			}

			if (py0 >= py1)
			{
				if (!is_last)
				{
					in_idx = out_idx;
					var_in_idx = var_out_idx;
				}
				continue;
			}

			xgpu_vulkan_lt2_set_image(frame, PT_IMG_REBLUR_DIFF_PREV,
				(i == 0) ? reblur_diff[next] : atrous_diff[in_idx]);
			xgpu_vulkan_lt2_set_image(frame, PT_IMG_REBLUR_SPEC_PREV,
				(i == 0) ? reblur_spec[next] : atrous_spec[in_idx]);
			xgpu_vulkan_lt2_set_image(frame, PT_IMG_ATROUS_VAR_IN,
				(i == 0) ? reblur_mom[next] : atrous_var[var_in_idx]);

			own.seed[0] = (uint32_t)i;
			own.seed[1] = (uint32_t)pass_count;
			own.seed[2] = steps[i];
			own.band[0] = py0;
			own.band[1] = py1;
			own.band[2] = render_scale_bits;
			own.band[3] = 0;
			groups[1] = (uint32_t)(py1 - py0 + 7) / 8u;

			if (!is_last)
			{
				uint32_t spec = (i == 0) ? REBLUR_SPEC_STEP1_LDS : ((i == 2) ? REBLUR_SPEC_WIDE_DIAG : 0u);

				snprintf(atrous_key, sizeof(atrous_key), "lt2_pt_reblur_atrous.comp@%x", spec);
				own.seed[3] = mode_flags;
				xgpu_vulkan_lt2_set_image(frame, PT_IMG_ATROUS_DIFF_OUT, atrous_diff[out_idx]);
				xgpu_vulkan_lt2_set_image(frame, PT_IMG_ATROUS_SPEC_OUT, atrous_spec[out_idx]);
				xgpu_vulkan_lt2_set_image(frame, PT_IMG_ATROUS_VAR_OUT, atrous_var[var_out_idx]);
				if (!xgpu_vulkan_lt2_dispatch(frame, atrous_key, groups,
					&own, sizeof(own), written_mid, 3))
				{
					pt_denoise_unbind_temps(frame, 0, 0, bloom_slot);
					return NULL;
				}
				in_idx = out_idx;
				var_in_idx = var_out_idx;
			}
			else
			{
				uint32_t spec = REBLUR_SPEC_FINAL_COMPOSE |
					((i == 0) ? REBLUR_SPEC_STEP1_LDS : ((i == 2) ? REBLUR_SPEC_WIDE_DIAG : 0u));

				snprintf(atrous_key, sizeof(atrous_key), "lt2_pt_reblur_atrous.comp@%x", spec);
				{
					int stab_reuse = (reuse && reblur_stab_d[parity] != NULL &&
						reblur_stab_s[parity] != NULL && reblur_geom_last != NULL);

					xgpu_vulkan_lt2_set_image(frame, PT_IMG_ATROUS_DIFF_OUT, reblur_stab_d[next]);
					xgpu_vulkan_lt2_set_image(frame, PT_IMG_REBLUR_SPEC_CURR, reblur_stab_s[next]);
					xgpu_vulkan_lt2_set_image(frame, PT_IMG_REBLUR_MOM_PREV, stab_reuse ? reblur_stab_d[parity] : NULL);
					xgpu_vulkan_lt2_set_image(frame, PT_IMG_REBLUR_DIFF_CURR, stab_reuse ? reblur_stab_s[parity] : NULL);
					/* Use free slot 97 (LEN_PREV) for prev guide; slot 89 (GUIDE_PREV) aliases ATROUS_VAR_IN. */
					xgpu_vulkan_lt2_set_image(frame, PT_IMG_REBLUR_LEN_PREV, stab_reuse ? reblur_geom_last : NULL);
					xgpu_vulkan_lt2_set_image(frame, PT_IMG_ATROUS_SPEC_OUT, emit_half_env ? reblur_half_env : NULL);
					xgpu_vulkan_lt2_set_image(frame, PT_IMG_ATROUS_VAR_OUT, NULL);
					xgpu_vulkan_lt2_set_image(frame, PT_IMG_LIGHT_NOW, light_out);

					own.seed[3] = mode_flags |
						(interleaved_light ? REBLUR_FLAG_INTERLEAVED : 0u) |
						(emit_half_env ? REBLUR_FLAG_HALF_ENV : 0u) |
						(stab_reuse ? REBLUR_FLAG_POST_STAB : 0u);
					written_last[0] = PT_IMG_LIGHT_NOW;
					written_last[1] = PT_IMG_ATROUS_DIFF_OUT;
					written_last[2] = PT_IMG_REBLUR_SPEC_CURR;
					written_last_count = 3;
				}

				if (fuse_compose)
				{
					own.seed[3] |= REBLUR_FLAG_COMPOSE_OUT |
						(compose_clear ? REBLUR_FLAG_COMPOSE_CLEAR : 0u) |
						(compose_air ? REBLUR_FLAG_COMPOSE_AIR : 0u) |
						(decal_light ? PT_FLAG_DECAL_LIGHT : 0u) |
						(lt2_pt.keep_spec_half ? PT_FLAG_KEEP_SPEC_HALF : 0u);
					if (decal_light)
						xgpu_vulkan_lt2_set_image(frame, PT_IMG_DECAL_LIGHT, decal_light);
					xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_COMPOSE_OUT, compose_into);
					written_last[written_last_count++] = LT2_IMAGE_COMPOSE_OUT;
					if (bloom_out && bloom_slot >= 0)
					{
						own.seed[3] |= bloom_flags;
						written_last[written_last_count++] = bloom_slot;
					}
				}

				if (!xgpu_vulkan_lt2_dispatch(frame, atrous_key, groups,
					&own, sizeof(own), written_last, written_last_count))
				{
					pt_denoise_unbind_temps(frame, decal_light != NULL, fuse_compose, bloom_slot);
					return NULL;
				}
			}
		}
	}

	pt_denoise_unbind_temps(frame, decal_light != NULL, fuse_compose, bloom_slot);
	if (fuse_compose && bloom_out)
		xgpu_vulkan_lt2_bloom_mark_mip0_ready(compose_into, frame->rectangle, bloom_out);
	if (emit_reactive)
		xgpu_vulkan_fsr_lighting_reactive(reblur_reactive, frame->rectangle);
	if (fuse_compose)
	{
		lt2_pt.spec_half_unwritten = lt2_pt.keep_spec_half ? 0 : 1;
		if (composed_out)
			*composed_out = 1;
	}

	parity = next;
	reblur_geom_last = guide_curr;
	if (!use_prebuilt_guide)
	{
		denoise_owned_geom_prev = guide_curr;
		denoise_owned_geom_frame = number;
		denoise_owned_geom_w = frame->width;
		denoise_owned_geom_h = frame->height;
		memcpy(denoise_owned_geom_rect, frame->rectangle, sizeof(denoise_owned_geom_rect));
	}
	else
	{
		denoise_owned_geom_prev = NULL;
	}
	width = frame->width;
	height = frame->height;
	memcpy(rectangle, frame->rectangle, sizeof(rectangle));
	last = number;
	last_wf_surf = spec_wf;
	valid = 1;
	return light_out;
}
