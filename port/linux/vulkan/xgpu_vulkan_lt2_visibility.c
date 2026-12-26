/*
XGPU_VULKAN_LT2_VISIBILITY.C

lt2's visibility tests counted by rays. With the ray-traced lighting a
glow's or a lens flare's occlusion test is not drawn: the game sends it as
rays from the eye to its rectangle's points (xgpu_stream.h's
VISIBILITY_RAYS, rasterizer_widget_port_occlusion_rays), and the renderer
counts the rays nothing stops into the test's word of the visibility
counts, which the game reads back as a drawn test's count. The old pass
traced them with its light tree's kernel, after its own light was drawn;
lt2 draws none of that, so without this every test counted 0 and every
such glow was hidden.

The frame's tests are kept as they come (each its word taken then:
xgpu_vulkan_visibility_counter_take) and traced together at the frame's end
(or when VISIBILITY_MOST wait), by one dispatch of
lt/lt2_visibility_rays.comp: a work group's row a test, a thread a ray,
through the frame's scene, with the slots and uniforms of the lt2 frame
drawn last in the submission (kept as lane I's draw entry runs; the kernel
reads the scene and its own two buffers), with lt2's shadow walk
(lt2_direct.glsl's lt2_through): opaque and alpha-tested surfaces hide the
point, transparent ones do not, the eye's own body and weapon are left out.
One dispatch, not one a test: a lamp-lit room's frame has tens of flares,
and a test's own dispatch cost about 10 microseconds and broke the game's
render pass. The tests are in a buffer of the host's (three in turn), put in
lane I's second buffer slot for the dispatch alone (the effects' spheres',
put back after: xgpu_vulkan_lt2_effects_slots); the counts' buffer
(xgpu_vulkan_visibility_counts) in its fourth.
*/

#include "xgpu_vulkan_lt2.h"
#include "xgpu_vulkan_lt2_effects.h"
#include "xgpu_vulkan_lt2_visibility.h"
#include "xgpu_vulkan_lt_lights.h"
#include "xgpu_vulkan_dlss.h"
#include "pt_internal.h"
#include "pt_async_graph.h"
#include "host.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VISIBILITY_TESTS (LT2_BUFFER_OWN_EFFECTS + 1)
#define VISIBILITY_COUNTS (LT2_BUFFER_OWN_EFFECTS + 3)
#define VISIBILITY_GROUP 64u
/* the tests a dispatch traces (more waiting: the dispatch is made then),
and the buffers of them in turn */
#define VISIBILITY_MOST 256u
#define VISIBILITY_BUFFERS 3
#define PT_BLOOM_MIPS 5
#define PT_BLOOM_SLOT_BASE (LT2_IMAGE_OWN_EFFECTS + 2)
#define LT2_WEATHER_HALF_SLOT (LT2_IMAGE_OWN_VOLUME + 4)
#define LT2_BLASTS_BYTES (16u + XGPU_WORLD_RT_BLASTS * (uint32_t)sizeof(struct xgpu_world_rt_blast))
#define LT2_VOL_EFFECTS_BYTES (16u + XGPU_WORLD_RT_VOL_EFFECTS * (uint32_t)sizeof(struct xgpu_world_rt_vol_effect))
#define LT2_BLOOD_DECALS_BYTES (16u + XGPU_WORLD_RT_BLOOD_DECALS * (uint32_t)sizeof(struct xgpu_world_rt_blood_decal))

/* a test as lt2_visibility_rays.comp reads it: the eye and the rectangle's
width, its first point and the counts' word, a pixel's step across and the
height, a pixel's step down */
struct visibility_test
{
	float eye[3];
	uint32_t width;
	float corner[3];
	uint32_t counter;
	float across[3];
	uint32_t height;
	float down[3];
	uint32_t pad;
};

static struct
{
	struct xgpu_vulkan_lt2_frame kept;
	float kept_camera[4][4];
	int kept_camera_valid;
	uint64_t kept_serial, kept_frame;
	int kept_valid, said;
	/* (HALO_LT2_VISIBILITY_LOG=1: each test logged; 0 not read yet) */
	int log;
	/* the tests waiting, and the most rays one of them has */
	struct visibility_test tests[VISIBILITY_MOST];
	uint32_t count, most;
	struct xgpu_vulkan_buffer *buffers[VISIBILITY_BUFFERS];
	uint64_t used[VISIBILITY_BUFFERS];
	/* persistent 64-byte sun-flare visibility & temporal-smoothing buffer */
	struct xgpu_vulkan_buffer *sun_buffer;
	uint64_t sun_frame;
	int sun_enabled, sun_reset, sun_said;
	/* 5-mip native-res linear-HDR optical emissive bloom pyramid */
	struct xgpu_vulkan_image *bloom_mips[PT_BLOOM_MIPS];
	uint32_t bloom_w[PT_BLOOM_MIPS], bloom_h[PT_BLOOM_MIPS];
	int bloom_enabled, bloom_said;
	/* Wave 61B: producer-folded bloom mip 0 (Tier 1) & pre-upscale FSR source (Tier 2) */
	struct xgpu_vulkan_image *bloom_producer;
	uint32_t bloom_producer_w, bloom_producer_h;
	int bloom_fold_enabled;
	unsigned bloom_fold_seen;
	int bloom_mip0_valid;
	int bloom_mip0_direct;
	int bloom_mip0_written_tracked;
	uint64_t bloom_mip0_frame;
	struct xgpu_vulkan_image *bloom_mip0_image;
	uint32_t bloom_mip0_w, bloom_mip0_h;
	struct xgpu_vulkan_image *bloom_mip0_target;
	uint32_t bloom_mip0_target_written;
	int bloom_pre_upscale_valid;
	uint64_t bloom_pre_upscale_frame;
	struct xgpu_vulkan_image *bloom_pre_upscale_src;
	int32_t bloom_pre_upscale_rect[4];
	struct xgpu_vulkan_image *bloom_pre_upscale_dst;
	uint32_t bloom_pre_upscale_dst_written;
	/* procedural 3D volumetric explosions & refractive shockwaves */
	struct xgpu_world_rt_blast blasts[XGPU_WORLD_RT_BLASTS];
	uint32_t blast_count;
	struct xgpu_vulkan_buffer *blasts_buffer;
	int blasts_enabled, blasts_said;
	/* unified GPU 3D emissive & volumetric effect primitives (LT2_BUFFER_VOL_EFFECTS, slot 24) */
	struct xgpu_world_rt_vol_effect vol_effects[XGPU_WORLD_RT_VOL_EFFECTS];
	uint32_t vol_effect_count;
	struct xgpu_vulkan_buffer *vol_effects_buffer;
	uint64_t vol_effects_uploaded_frame;
	int vol_effects_dirty;
	int vol_effects_enabled, vol_effects_said;
	/* world-space path-traced PBR fluid blood decals (LT2_BUFFER_BLOOD_DECALS, slot 26) */
	struct xgpu_world_rt_blood_decal blood_decals[XGPU_WORLD_RT_BLOOD_DECALS];
	uint32_t blood_decal_count;
	struct xgpu_vulkan_buffer *blood_decals_buffer;
	uint64_t blood_decals_uploaded_frame;
	int blood_decals_dirty;
	int blood_decals_enabled;
	/* half-res volumetric weather Pillar 2 scratch (RGBA16F, CONCURRENT, slot LT2_WEATHER_HALF_SLOT) */
	struct xgpu_vulkan_image *weather_half;
	unsigned weather_half_seen;
	int weather_half_enabled, weather_half_said;
	/* separate half-res volumetric blasts scratch (RGBA16F, CONCURRENT) */
	struct xgpu_vulkan_image *blasts_half;
	/* cached output viewport rect from last sun_flare_hdr() for Window 2 half-res precursor sizing */
	int32_t last_rect[4];
	int last_rect_valid;
	/* Window 2 async post-RR precursor state (verified strictly in sun_flare_hdr()) */
	uint64_t async_sun_vis_frame;
	int async_sun_vis_valid;
	int async_sun_vis_reset_pending;
	uint64_t async_weather_frame;
	int async_weather_valid;
	int32_t async_weather_rect[4];
	uint32_t async_weather_half_w, async_weather_half_h;
	uint64_t async_blasts_frame;
	int async_blasts_valid;
	int32_t async_blasts_rect[4];
	int32_t async_blasts_half_rect[4];
	uint32_t async_blasts_half_w, async_blasts_half_h;
	uint32_t async_blasts_count;
	int async_blasts_linear;
} visibility;

void xgpu_vulkan_lt2_blasts_set(const void *data, uint32_t count)
{
	if (count > XGPU_WORLD_RT_BLASTS)
		count = XGPU_WORLD_RT_BLASTS;
	if (!data)
		count = 0;
	if (count)
		memcpy(visibility.blasts, data, count * (uint32_t)sizeof(struct xgpu_world_rt_blast));
	visibility.blast_count = count;
}

uint32_t xgpu_vulkan_lt2_blasts_get(struct xgpu_world_rt_blast *out)
{
	uint32_t count = visibility.blast_count;

	if (count > XGPU_WORLD_RT_BLASTS)
		count = XGPU_WORLD_RT_BLASTS;
	if (out && count)
		memcpy(out, visibility.blasts, count * (uint32_t)sizeof(struct xgpu_world_rt_blast));
	return count;
}

void xgpu_vulkan_lt2_blasts_shutdown(void)
{
	if (visibility.blasts_buffer)
	{
		xgpu_vulkan_lt2_buffer_free(visibility.blasts_buffer);
		visibility.blasts_buffer = NULL;
	}
	if (visibility.weather_half)
	{
		xgpu_vulkan_lt2_image_free(visibility.weather_half);
		visibility.weather_half = NULL;
	}
	if (visibility.blasts_half)
	{
		xgpu_vulkan_lt2_image_free(visibility.blasts_half);
		visibility.blasts_half = NULL;
	}
	if (visibility.bloom_producer)
	{
		xgpu_vulkan_lt2_image_free(visibility.bloom_producer);
		visibility.bloom_producer = NULL;
	}
	visibility.bloom_producer_w = 0u;
	visibility.bloom_producer_h = 0u;
	xgpu_vulkan_lt2_bloom_invalidate_mip0();
	visibility.blast_count = 0;
	visibility.last_rect_valid = 0;
	visibility.async_sun_vis_valid = 0;
	visibility.async_sun_vis_reset_pending = 0;
	visibility.async_weather_valid = 0;
	visibility.async_blasts_valid = 0;
}

static int bloom_host_enabled(void)
{
	if (!visibility.bloom_enabled)
	{
		const char *env = getenv("HALO_PT_BLOOM");
		const char *ref = getenv("HALO_PT_REFERENCE");

		visibility.bloom_enabled = ((!env || env[0] != '0') && (!ref || atoi(ref) == 0)) ? 1 : -1;
	}
	return visibility.bloom_enabled > 0;
}

static int bloom_fold_host_enabled(void)
{
	if (xgpu_vulkan_lt2_settings_fresh(&visibility.bloom_fold_seen) || !visibility.bloom_fold_enabled)
	{
		const char *env = getenv("HALO_PT_BLOOM_FOLD");

		visibility.bloom_fold_enabled = (!env || env[0] != '0') ? 1 : -1;
	}
	return visibility.bloom_fold_enabled > 0;
}

void xgpu_vulkan_lt2_bloom_invalidate_mip0(void)
{
	visibility.bloom_mip0_valid = 0;
	visibility.bloom_mip0_direct = 0;
	visibility.bloom_mip0_written_tracked = 0;
	visibility.bloom_mip0_image = NULL;
	visibility.bloom_mip0_target = NULL;
	visibility.bloom_mip0_w = 0u;
	visibility.bloom_mip0_h = 0u;
	visibility.bloom_pre_upscale_valid = 0;
	visibility.bloom_pre_upscale_src = NULL;
	visibility.bloom_pre_upscale_dst = NULL;
}

struct xgpu_vulkan_image *xgpu_vulkan_lt2_bloom_prepare_for_compose(
	const struct xgpu_vulkan_lt2_frame *frame,
	struct xgpu_vulkan_image *compose_into,
	uint32_t *out_flags,
	int *out_slot)
{
	const struct xgpu_vulkan_image_description *cd;
	struct xgpu_vulkan_capabilities caps;
	struct xgpu_vulkan_image *target_img;
	uint8_t bloom_fmt;
	uint32_t rect_w, rect_h, prod_w, prod_h;
	int sg32_ok, upscaling_expected, use_4x4, direct;

	if (out_flags)
		*out_flags = 0u;
	if (out_slot)
		*out_slot = PT_BLOOM_SLOT_BASE;
	visibility.bloom_mip0_valid = 0;
	visibility.bloom_mip0_direct = 0;
	visibility.bloom_mip0_written_tracked = 0;
	visibility.bloom_mip0_image = NULL;
	visibility.bloom_mip0_target = NULL;
	if (!frame || !compose_into || frame->scale != 1)
		return NULL;
	if (!xgpu_vulkan_pt_on() || !xgpu_vulkan_lt2_bake_lattice() ||
		!bloom_host_enabled() || !bloom_fold_host_enabled())
		return NULL;
	cd = xgpu_vulkan_image_description(compose_into);
	if (!cd || cd->format != XGPU_VULKAN_FORMAT_RGBA16F || !xgpu_vulkan_image_storage(compose_into))
		return NULL;
	if (frame->rectangle[2] <= frame->rectangle[0] || frame->rectangle[3] <= frame->rectangle[1])
		return NULL;
	rect_w = (uint32_t)(frame->rectangle[2] - frame->rectangle[0]);
	rect_h = (uint32_t)(frame->rectangle[3] - frame->rectangle[1]);
	if (rect_w < 32u || rect_h < 32u)
		return NULL;

	xgpu_vulkan_capabilities(&caps);
	bloom_fmt = caps.r11g11b10f_material ? XGPU_VULKAN_FORMAT_R11G11B10F : XGPU_VULKAN_FORMAT_RGBA16F;
	/* 4x4 register reduction requires gl_SubgroupSize >= 32 (AMD Wave32/64 & NVIDIA Warp32);
	 * 2x2 works universally on gl_SubgroupSize >= 16. */
	sg32_ok = xgpu_vulkan_prefer_wave32() || caps.dlss_gpu || caps.ray_query_proceed_first;
	upscaling_expected = lt2_state.upscaler_recent > 0;
	if (visibility.last_rect_valid)
	{
		uint32_t disp_w = (uint32_t)(visibility.last_rect[2] - visibility.last_rect[0]);
		uint32_t disp_h = (uint32_t)(visibility.last_rect[3] - visibility.last_rect[1]);

		if (disp_w == rect_w && disp_h == rect_h)
			upscaling_expected = 0;
		else if (disp_w > rect_w || disp_h > rect_h)
			upscaling_expected = 1;
	}
	if (!upscaling_expected && rect_w >= 1600u && rect_h >= 900u && sg32_ok)
	{
		use_4x4 = 1;
		prod_w = (rect_w + 3u) / 4u;
		prod_h = (rect_h + 3u) / 4u;
	}
	else
	{
		use_4x4 = 0;
		prod_w = (rect_w + 1u) / 2u;
		prod_h = (rect_h + 1u) / 2u;
	}

	/* Write directly into bloom_mips[0] when last_rect is known and dimensions match
	 * sun_flare_hdr()'s exact mip-0 size (native 1080p/1440p/4K/720p, or 1080p->4K FSR);
	 * otherwise write into persistent bloom_producer (e.g. 640x360 for 720p->1080p FSR)
	 * so bloom_mips[0..4] never resize or pop radius when combat triggers fallback. */
	direct = 0;
	if (visibility.last_rect_valid)
	{
		uint32_t ew = (uint32_t)(visibility.last_rect[2] - visibility.last_rect[0]);
		uint32_t eh = (uint32_t)(visibility.last_rect[3] - visibility.last_rect[1]);

		if (ew >= 1600u && eh >= 900u)
		{
			ew = (ew + 1u) / 2u;
			eh = (eh + 1u) / 2u;
		}
		ew = ew > 1u ? (ew + 1u) / 2u : 1u;
		eh = eh > 1u ? (eh + 1u) / 2u : 1u;
		if (prod_w == ew && prod_h == eh)
			direct = 1;
	}
	if (direct)
	{
		visibility.bloom_mips[0] = xgpu_vulkan_lt2_image(visibility.bloom_mips[0], bloom_fmt, prod_w, prod_h);
		visibility.bloom_w[0] = prod_w;
		visibility.bloom_h[0] = prod_h;
		target_img = visibility.bloom_mips[0];
	}
	else
	{
		visibility.bloom_producer = xgpu_vulkan_lt2_image(visibility.bloom_producer, bloom_fmt, prod_w, prod_h);
		visibility.bloom_producer_w = prod_w;
		visibility.bloom_producer_h = prod_h;
		target_img = visibility.bloom_producer;
	}
	if (!target_img || !xgpu_vulkan_image_storage(target_img))
		return NULL;

	visibility.bloom_mip0_image = target_img;
	visibility.bloom_mip0_w = prod_w;
	visibility.bloom_mip0_h = prod_h;
	visibility.bloom_mip0_direct = direct;
	if (out_flags)
		*out_flags = LT2_BLOOM_COMPOSE_FLAG_MIP0 | (use_4x4 ? LT2_BLOOM_COMPOSE_FLAG_4X4 : 0u);
	if (out_slot)
		*out_slot = PT_BLOOM_SLOT_BASE;
	return target_img;
}

void xgpu_vulkan_lt2_bloom_mark_mip0_ready(
	struct xgpu_vulkan_image *compose_into,
	const int32_t rect[4],
	struct xgpu_vulkan_image *bloom_image)
{
	(void)rect;
	if (!compose_into || !bloom_image || bloom_image != visibility.bloom_mip0_image)
	{
		visibility.bloom_mip0_valid = 0;
		return;
	}
	visibility.bloom_mip0_valid = 1;
	visibility.bloom_mip0_written_tracked = 0;
	visibility.bloom_mip0_frame = xgpu_vulkan_frame_number();
	visibility.bloom_mip0_target = compose_into;
	visibility.bloom_mip0_target_written = 0u;
}

void xgpu_vulkan_lt2_bloom_sync_target(struct xgpu_vulkan_image *target, uint32_t written)
{
	if (!target || !visibility.bloom_mip0_valid || visibility.bloom_mip0_written_tracked)
		return;
	if (visibility.bloom_mip0_frame != xgpu_vulkan_frame_number() ||
		visibility.bloom_mip0_target != target)
		return;
	visibility.bloom_mip0_target_written = written;
	visibility.bloom_mip0_written_tracked = 1;
}

void xgpu_vulkan_lt2_bloom_on_upscale(
	struct xgpu_vulkan_image *src,
	uint32_t src_written,
	const int32_t src_rect[4],
	int src_linear,
	struct xgpu_vulkan_image *dst,
	uint32_t dst_written,
	int dst_linear)
{
	uint64_t fnum = xgpu_vulkan_frame_number();
	int tier1_clean = 0;

	visibility.bloom_pre_upscale_valid = 0;
	visibility.bloom_pre_upscale_src = NULL;
	visibility.bloom_pre_upscale_dst = NULL;

	if (visibility.bloom_mip0_valid && visibility.bloom_mip0_written_tracked &&
		visibility.bloom_mip0_frame == fnum && visibility.bloom_mip0_target == src &&
		visibility.bloom_mip0_target_written == src_written && src_linear && dst_linear && dst)
	{
		/* Zero draws modified src between ReBLUR compose and FSR upscale:
		 * preserve Tier 1 producer-folded bloom across the upscale! */
		visibility.bloom_mip0_target = dst;
		visibility.bloom_mip0_target_written = dst_written;
		tier1_clean = 1;
	}
	else
	{
		visibility.bloom_mip0_valid = 0;
		visibility.bloom_mip0_written_tracked = 0;
	}

	if (!tier1_clean && src && dst && src != dst && src_linear && dst_linear && src_rect &&
		src_rect[2] > src_rect[0] && src_rect[3] > src_rect[1] && bloom_fold_host_enabled())
	{
		const struct xgpu_vulkan_image_description *sd = xgpu_vulkan_image_description(src);

		if (sd && sd->samples <= 1u && sd->format == XGPU_VULKAN_FORMAT_RGBA16F)
		{
			visibility.bloom_pre_upscale_valid = 1;
			visibility.bloom_pre_upscale_frame = fnum;
			visibility.bloom_pre_upscale_src = src;
			memcpy(visibility.bloom_pre_upscale_rect, src_rect, sizeof(visibility.bloom_pre_upscale_rect));
			visibility.bloom_pre_upscale_dst = dst;
			visibility.bloom_pre_upscale_dst_written = dst_written;
		}
	}
}

void xgpu_vulkan_lt2_bloom_validate_target(struct xgpu_vulkan_image *target, uint32_t written)
{
	uint64_t fnum = xgpu_vulkan_frame_number();

	if (visibility.bloom_mip0_valid)
	{
		if (!visibility.bloom_mip0_written_tracked || visibility.bloom_mip0_frame != fnum ||
			visibility.bloom_mip0_target != target || visibility.bloom_mip0_target_written != written)
		{
			visibility.bloom_mip0_valid = 0;
			visibility.bloom_mip0_written_tracked = 0;
		}
	}
	if (visibility.bloom_pre_upscale_valid)
	{
		if (visibility.bloom_pre_upscale_frame != fnum ||
			visibility.bloom_pre_upscale_dst != target ||
			visibility.bloom_pre_upscale_dst_written != written)
		{
			visibility.bloom_pre_upscale_valid = 0;
			visibility.bloom_pre_upscale_src = NULL;
			visibility.bloom_pre_upscale_dst = NULL;
		}
	}
}

static int vol_effects_host_enabled(void)
{
	if (!visibility.vol_effects_enabled)
	{
		const char *env = getenv("HALO_RT_VOL_EFFECTS");

		visibility.vol_effects_enabled = (!env || env[0] != '0') ? 1 : -1;
	}
	return visibility.vol_effects_enabled > 0;
}

void xgpu_vulkan_lt2_vol_effects_set(const void *data, uint32_t count)
{
	if (count > XGPU_WORLD_RT_VOL_EFFECTS)
		count = XGPU_WORLD_RT_VOL_EFFECTS;
	if (!data)
		count = 0;
	if (count)
		memcpy(visibility.vol_effects, data, count * (uint32_t)sizeof(struct xgpu_world_rt_vol_effect));
	visibility.vol_effect_count = count;
	visibility.vol_effects_dirty = 1;
}

uint32_t xgpu_vulkan_lt2_vol_effects_bind(struct xgpu_vulkan_lt2_frame *frame)
{
	static uint8_t packed[LT2_VOL_EFFECTS_BYTES];
	uint32_t count;

	if (!frame)
		return 0u;
	if (!vol_effects_host_enabled() || visibility.vol_effect_count == 0u)
	{
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_VOL_EFFECTS, NULL);
		return 0u;
	}
	count = visibility.vol_effect_count;
	if (count > XGPU_WORLD_RT_VOL_EFFECTS)
		count = XGPU_WORLD_RT_VOL_EFFECTS;
	if (!visibility.vol_effects_buffer)
		visibility.vol_effects_buffer = xgpu_vulkan_buffer_create(LT2_VOL_EFFECTS_BYTES);
	if (!visibility.vol_effects_buffer)
	{
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_VOL_EFFECTS, NULL);
		return 0u;
	}
	if (visibility.vol_effects_dirty || visibility.vol_effects_uploaded_frame != xgpu_vulkan_frame_number())
	{
		uint32_t header[4] = { count, 0u, 0u, 0u };
		uint32_t bytes = 16u + count * (uint32_t)sizeof(struct xgpu_world_rt_vol_effect);

		memcpy(packed, header, sizeof(header));
		memcpy(packed + 16u, visibility.vol_effects, count * (uint32_t)sizeof(struct xgpu_world_rt_vol_effect));
		xgpu_vulkan_buffer_write(visibility.vol_effects_buffer, 0, packed, bytes, 1);
		visibility.vol_effects_dirty = 0;
		visibility.vol_effects_uploaded_frame = xgpu_vulkan_frame_number();
	}
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_VOL_EFFECTS, visibility.vol_effects_buffer);
	return count;
}

void xgpu_vulkan_lt2_vol_effects_shutdown(void)
{
	if (visibility.vol_effects_buffer)
	{
		xgpu_vulkan_lt2_buffer_free(visibility.vol_effects_buffer);
		visibility.vol_effects_buffer = NULL;
	}
	visibility.vol_effect_count = 0;
	visibility.vol_effects_dirty = 0;
}

static int blood_decals_host_enabled(void)
{
	if (!visibility.blood_decals_enabled)
	{
		const char *env = getenv("HALO_PBR_BLOOD");

		visibility.blood_decals_enabled = (!env || env[0] != '0') ? 1 : -1;
	}
	return visibility.blood_decals_enabled > 0;
}

void xgpu_vulkan_lt2_blood_decals_set(const void *data, uint32_t count)
{
	if (count > XGPU_WORLD_RT_BLOOD_DECALS)
		count = XGPU_WORLD_RT_BLOOD_DECALS;
	if (!data)
		count = 0;
	if (count)
		memcpy(visibility.blood_decals, data, count * (uint32_t)sizeof(struct xgpu_world_rt_blood_decal));
	visibility.blood_decal_count = count;
	visibility.blood_decals_dirty = 1;
}

int xgpu_vulkan_lt2_blood_active(void)
{
	return blood_decals_host_enabled() && visibility.blood_decal_count > 0u;
}

/* BLOOD_SCREEN_RECT_BEGIN */
static void blood_cross3(const float a[3], const float b[3], float out[3])
{
	out[0] = a[1] * b[2] - a[2] * b[1];
	out[1] = a[2] * b[0] - a[0] * b[2];
	out[2] = a[0] * b[1] - a[1] * b[0];
}

static float blood_dot3(const float a[3], const float b[3])
{
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static int blood_has_valid_decal(const struct xgpu_world_rt_blood_decal *decals, uint32_t count)
{
	uint32_t i;

	for (i = 0u; i < count; i++)
	{
		const struct xgpu_world_rt_blood_decal *d = &decals[i];

		if (d->radius > 1.0e-4f && d->slab_depth > 1.0e-4f &&
			d->pos[0] == d->pos[0] && d->pos[1] == d->pos[1] && d->pos[2] == d->pos[2])
			return 1;
	}
	return 0;
}

/* Compute a conservative 8x8-aligned screen-space tile rectangle inside full_rect
 * covering all active world-space blood decals in decals[0..count-1].
 * Uses the exact inverse of the camera pinhole basis M = [right, down, middle]
 * (matching camera_ray() in lt/camera.glsl and Stage 0/1 bounds in lt/lt2_pbr_blood.comp)
 * and exact tangent-plane sphere projection so orthogonal, off-center jittered,
 * asymmetric-FOV, and skewed frustums never pop or clip. */
int xgpu_vulkan_lt2_blood_screen_rect(const float camera[4][4], const int32_t corners[4],
	const int32_t full_rect[4], const struct xgpu_world_rt_blood_decal *decals, uint32_t count,
	int32_t out_rect[4])
{
	const float *eye;
	const float *middle;
	const float *right;
	const float *down;
	float vp_w, vp_h;
	float nx_raw[3], ny_raw[3], nz_raw[3], det, inv_det;
	float nx[3], ny[3], nz[3], nz2, nz_len;
	float nx_dot_nz, ny_dot_nz;
	float cx[3], cy[3], cx2, cy2;
	float ndc_x0, ndc_x1, ndc_y0, ndc_y1;
	int32_t bx0, by0, bx1, by1;
	int any_visible = 0;
	uint32_t i;

	if (!camera || !corners || !full_rect || !decals || !out_rect || count == 0u)
		return 0;
	vp_w = (float)(corners[2] - corners[0]);
	vp_h = (float)(corners[3] - corners[1]);
	if (!(vp_w > 0.0f) || !(vp_h > 0.0f) ||
		full_rect[2] <= full_rect[0] || full_rect[3] <= full_rect[1])
		return 0;

	eye = camera[0];
	middle = camera[1];
	right = camera[2];
	down = camera[3];

	/* Exact inverse rows of M = [right, down, middle]:
	 *   u = dot(w, nx), v = dot(w, ny), d = dot(w, nz)
	 *   sx = u / d, sy = v / d for w = d * (middle + sx * right + sy * down). */
	blood_cross3(down, middle, nx_raw);
	blood_cross3(middle, right, ny_raw);
	blood_cross3(right, down, nz_raw);
	det = blood_dot3(right, nx_raw);
	if (!(fabsf(det) > 1.0e-12f))
	{
		if (!blood_has_valid_decal(decals, count))
			return 0;
		memcpy(out_rect, full_rect, 4u * sizeof(int32_t));
		return 1;
	}
	inv_det = 1.0f / det;
	nx[0] = nx_raw[0] * inv_det;
	nx[1] = nx_raw[1] * inv_det;
	nx[2] = nx_raw[2] * inv_det;
	ny[0] = ny_raw[0] * inv_det;
	ny[1] = ny_raw[1] * inv_det;
	ny[2] = ny_raw[2] * inv_det;
	nz[0] = nz_raw[0] * inv_det;
	nz[1] = nz_raw[1] * inv_det;
	nz[2] = nz_raw[2] * inv_det;

	nz2 = blood_dot3(nz, nz);
	if (!(nz2 > 1.0e-24f))
	{
		if (!blood_has_valid_decal(decals, count))
			return 0;
		memcpy(out_rect, full_rect, 4u * sizeof(int32_t));
		return 1;
	}
	nz_len = sqrtf(nz2);
	nx_dot_nz = blood_dot3(nx, nz);
	ny_dot_nz = blood_dot3(ny, nz);
	blood_cross3(nx, nz, cx);
	blood_cross3(ny, nz, cy);
	cx2 = blood_dot3(cx, cx);
	cy2 = blood_dot3(cy, cy);

	ndc_x0 = (float)(full_rect[0] - corners[0]) * 2.0f / vp_w - 1.0f;
	ndc_x1 = (float)(full_rect[2] - corners[0]) * 2.0f / vp_w - 1.0f;
	ndc_y0 = (float)(full_rect[1] - corners[1]) * 2.0f / vp_h - 1.0f;
	ndc_y1 = (float)(full_rect[3] - corners[1]) * 2.0f / vp_h - 1.0f;

	bx0 = full_rect[2];
	by0 = full_rect[3];
	bx1 = full_rect[0];
	by1 = full_rect[1];

	for (i = 0u; i < count; i++)
	{
		const struct xgpu_world_rt_blood_decal *d = &decals[i];
		float aspect, r_bound, r2, w[3];
		float u, v, d_val, r_nz, a_coef, inv_a;
		float kx[3], ky[3], bx_coef, by_coef, dx_disc, dy_disc, rx, ry;
		float sx_min, sx_max, sy_min, sy_max;
		int32_t x0, y0, x1, y1;

		if (!(d->radius > 1.0e-4f) || !(d->slab_depth > 1.0e-4f))
			continue;
		if (!(d->pos[0] == d->pos[0] && d->pos[1] == d->pos[1] && d->pos[2] == d->pos[2]))
			continue;
		aspect = (d->aspect == d->aspect && d->aspect > 1.0f) ? d->aspect : 1.0f;
		/* Matches lt2_pbr_blood.comp Stage 0 r_bound (strictly >= Stage 1 sqrt(r_max^2 + slab^2)). */
		r_bound = d->radius * aspect * 1.35f + d->slab_depth + 0.05f;
		if (!(r_bound > 0.0f) || !(r_bound < 1.0e30f))
		{
			memcpy(out_rect, full_rect, 4u * sizeof(int32_t));
			return 1;
		}

		w[0] = d->pos[0] - eye[0];
		w[1] = d->pos[1] - eye[1];
		w[2] = d->pos[2] - eye[2];
		d_val = blood_dot3(w, nz);
		r_nz = r_bound * nz_len;

		/* Entirely behind the camera plane: no forward ray can hit the bounding sphere. */
		if (d_val + r_nz <= 0.0f)
			continue;
		/* Camera inside or grazing the sphere's near plane: conservatively dispatch full rect. */
		if (d_val <= r_nz * 1.01f + 0.02f * nz_len)
		{
			memcpy(out_rect, full_rect, 4u * sizeof(int32_t));
			return 1;
		}

		u = blood_dot3(w, nx);
		v = blood_dot3(w, ny);
		r2 = r_bound * r_bound;
		a_coef = d_val * d_val - r2 * nz2;
		if (!(a_coef > 1.0e-12f))
		{
			memcpy(out_rect, full_rect, 4u * sizeof(int32_t));
			return 1;
		}
		inv_a = 1.0f / a_coef;

		/* Exact tangent-plane roots of |dot(w, n - c*nz)| = R * |n - c*nz| with
		 * algebraically cancelled discriminant D = R^2 * (|d*n - u*nz|^2 - R^2 * |n x nz|^2). */
		kx[0] = d_val * nx[0] - u * nz[0];
		kx[1] = d_val * nx[1] - u * nz[1];
		kx[2] = d_val * nx[2] - u * nz[2];
		dx_disc = r2 * (blood_dot3(kx, kx) - r2 * cx2);
		bx_coef = u * d_val - r2 * nx_dot_nz;
		rx = sqrtf(dx_disc > 0.0f ? dx_disc : 0.0f);
		sx_min = (bx_coef - rx) * inv_a;
		sx_max = (bx_coef + rx) * inv_a;

		ky[0] = d_val * ny[0] - v * nz[0];
		ky[1] = d_val * ny[1] - v * nz[1];
		ky[2] = d_val * ny[2] - v * nz[2];
		dy_disc = r2 * (blood_dot3(ky, ky) - r2 * cy2);
		by_coef = v * d_val - r2 * ny_dot_nz;
		ry = sqrtf(dy_disc > 0.0f ? dy_disc : 0.0f);
		sy_min = (by_coef - ry) * inv_a;
		sy_max = (by_coef + ry) * inv_a;

		if (sx_max < ndc_x0 || sx_min > ndc_x1 || sy_max < ndc_y0 || sy_min > ndc_y1)
			continue;
		if (sx_min < ndc_x0) sx_min = ndc_x0;
		if (sx_max > ndc_x1) sx_max = ndc_x1;
		if (sy_min < ndc_y0) sy_min = ndc_y0;
		if (sy_max > ndc_y1) sy_max = ndc_y1;

		x0 = corners[0] + (int32_t)floorf((sx_min + 1.0f) * 0.5f * vp_w) - 1;
		y0 = corners[1] + (int32_t)floorf((sy_min + 1.0f) * 0.5f * vp_h) - 1;
		x1 = corners[0] + (int32_t)ceilf((sx_max + 1.0f) * 0.5f * vp_w) + 1;
		y1 = corners[1] + (int32_t)ceilf((sy_max + 1.0f) * 0.5f * vp_h) + 1;

		if (x0 < full_rect[0]) x0 = full_rect[0];
		if (y0 < full_rect[1]) y0 = full_rect[1];
		if (x1 > full_rect[2]) x1 = full_rect[2];
		if (y1 > full_rect[3]) y1 = full_rect[3];
		if (x1 <= x0 || y1 <= y0)
			continue;

		if (!any_visible)
		{
			bx0 = x0;
			by0 = y0;
			bx1 = x1;
			by1 = y1;
			any_visible = 1;
		}
		else
		{
			if (x0 < bx0) bx0 = x0;
			if (y0 < by0) by0 = y0;
			if (x1 > bx1) bx1 = x1;
			if (y1 > by1) by1 = y1;
		}
	}

	if (!any_visible || bx1 <= bx0 || by1 <= by0)
		return 0;

	/* Snap outward to 8x8 tile boundaries relative to full_rect origin so every
	 * dispatched workgroup keeps identical tile-cone alignment to full-screen dispatch. */
	bx0 = full_rect[0] + ((bx0 - full_rect[0]) & ~7);
	by0 = full_rect[1] + ((by0 - full_rect[1]) & ~7);
	bx1 = full_rect[0] + (((bx1 - full_rect[0]) + 7) & ~7);
	by1 = full_rect[1] + (((by1 - full_rect[1]) + 7) & ~7);
	if (bx1 > full_rect[2]) bx1 = full_rect[2];
	if (by1 > full_rect[3]) by1 = full_rect[3];
	out_rect[0] = bx0;
	out_rect[1] = by0;
	out_rect[2] = bx1;
	out_rect[3] = by1;
	return 1;
}
/* BLOOD_SCREEN_RECT_END */

int xgpu_vulkan_lt2_blood_decals_screen_rect(const float camera[4][4], const int32_t corners[4],
	const int32_t full_rect[4], int32_t out_rect[4])
{
	uint32_t count;

	if (!blood_decals_host_enabled() || visibility.blood_decal_count == 0u)
		return 0;
	count = visibility.blood_decal_count;
	if (count > XGPU_WORLD_RT_BLOOD_DECALS)
		count = XGPU_WORLD_RT_BLOOD_DECALS;
	return xgpu_vulkan_lt2_blood_screen_rect(camera, corners, full_rect,
		visibility.blood_decals, count, out_rect);
}

uint32_t xgpu_vulkan_lt2_blood_decals_bind(struct xgpu_vulkan_lt2_frame *frame)
{
	static uint8_t packed[LT2_BLOOD_DECALS_BYTES];
	uint32_t count;

	if (!frame)
		return 0u;
	if (!blood_decals_host_enabled() || visibility.blood_decal_count == 0u)
	{
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_BLOOD_DECALS, NULL);
		return 0u;
	}
	count = visibility.blood_decal_count;
	if (count > XGPU_WORLD_RT_BLOOD_DECALS)
		count = XGPU_WORLD_RT_BLOOD_DECALS;
	if (!visibility.blood_decals_buffer)
		visibility.blood_decals_buffer = xgpu_vulkan_buffer_create(LT2_BLOOD_DECALS_BYTES);
	if (!visibility.blood_decals_buffer)
	{
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_BLOOD_DECALS, NULL);
		return 0u;
	}
	if (visibility.blood_decals_dirty || visibility.blood_decals_uploaded_frame != xgpu_vulkan_frame_number())
	{
		uint32_t header[4] = { count, 0u, 0u, 0u };
		uint32_t bytes = 16u + count * (uint32_t)sizeof(struct xgpu_world_rt_blood_decal);

		memcpy(packed, header, sizeof(header));
		memcpy(packed + 16u, visibility.blood_decals, count * (uint32_t)sizeof(struct xgpu_world_rt_blood_decal));
		xgpu_vulkan_buffer_write(visibility.blood_decals_buffer, 0, packed, bytes, 1);
		visibility.blood_decals_dirty = 0;
		visibility.blood_decals_uploaded_frame = xgpu_vulkan_frame_number();
	}
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_BLOOD_DECALS, visibility.blood_decals_buffer);
	return count;
}

void xgpu_vulkan_lt2_blood_decals_shutdown(void)
{
	if (visibility.blood_decals_buffer)
	{
		xgpu_vulkan_lt2_buffer_free(visibility.blood_decals_buffer);
		visibility.blood_decals_buffer = NULL;
	}
	visibility.blood_decal_count = 0;
	visibility.blood_decals_dirty = 0;
}

void xgpu_vulkan_lt2_visibility_keep(const struct xgpu_vulkan_lt2_frame *frame)
{
	visibility.kept = *frame;
	visibility.kept_camera_valid = frame->pass != NULL;
	if (frame->pass)
		memcpy(visibility.kept_camera, frame->pass->camera, sizeof(visibility.kept_camera));
	visibility.kept_serial = xgpu_vulkan_serial();
	visibility.kept_frame = xgpu_vulkan_frame_number();
	visibility.kept_valid = 1;
	if (frame->cut)
		visibility.sun_reset = 1;
}

static int visibility_ready(void)
{
	return visibility.kept_valid && visibility.kept_frame == xgpu_vulkan_frame_number() &&
		xgpu_vulkan_visibility_counts();
}

int xgpu_vulkan_lt2_visibility_rays(const struct xgpu_stream_visibility_rays *rays, uint32_t counter)
{
	struct visibility_test *test;
	uint32_t items = rays->width * rays->height;
	int flushed = 0;

	if (!visibility.log)
		visibility.log = getenv("HALO_LT2_VISIBILITY_LOG") && atoi(getenv("HALO_LT2_VISIBILITY_LOG")) > 0 ? 1 : -1;
	if (visibility.log > 0)
		host_logf(HOST_LOG_INFO, "vulkan: lt2 visibility: slot %u test %u, %ux%u rays from %.2f %.2f %.2f to %.2f %.2f "
			"%.2f (kept %d, its submission %s)", rays->slot, rays->test, rays->width, rays->height, rays->eye[0],
			rays->eye[1], rays->eye[2], rays->corner[0], rays->corner[1], rays->corner[2], visibility.kept_valid,
			visibility.kept_frame == xgpu_vulkan_frame_number() ? "this frame" : "another");
	/* (none to trace them with: the test counts 0) */
	if (!items || !visibility_ready())
		return 0;
	if (visibility.count >= VISIBILITY_MOST)
		flushed = xgpu_vulkan_lt2_visibility_flush();
	test = &visibility.tests[visibility.count++];
	memcpy(test->eye, rays->eye, sizeof(test->eye));
	test->width = rays->width;
	memcpy(test->corner, rays->corner, sizeof(test->corner));
	test->counter = counter;
	memcpy(test->across, rays->across, sizeof(test->across));
	test->height = rays->height;
	memcpy(test->down, rays->down, sizeof(test->down));
	test->pad = 0;
	if (items > visibility.most)
		visibility.most = items;
	return flushed;
}

int xgpu_vulkan_lt2_visibility_flush(void)
{
	struct xgpu_vulkan_buffer *buffer = NULL;
	uint64_t completed = xgpu_vulkan_completed();
	uint32_t groups[3], own[4];
	int written = LT2_WRITES_BUFFER(VISIBILITY_COUNTS), drawn = 0, k;

	if (!visibility.count)
		return 0;
	/* (a buffer of the tests no work still reads) */
	for (k = 0; k < VISIBILITY_BUFFERS && !buffer; k++)
	{
		if (!visibility.buffers[k])
			visibility.buffers[k] = xgpu_vulkan_buffer_create(VISIBILITY_MOST * sizeof(struct visibility_test));
		if (visibility.buffers[k] && visibility.used[k] <= completed)
		{
			buffer = visibility.buffers[k];
			visibility.used[k] = xgpu_vulkan_serial();
		}
	}
	if (buffer && visibility_ready())
	{
		xgpu_vulkan_buffer_write(buffer, 0, visibility.tests, visibility.count * (uint32_t)sizeof(visibility.tests[0]),
			1);
		groups[0] = (visibility.most + VISIBILITY_GROUP - 1u) / VISIBILITY_GROUP;
		groups[1] = visibility.count;
		groups[2] = 1;
		memset(own, 0, sizeof(own));
		own[0] = visibility.count;
		xgpu_vulkan_pass_owner("LT2");
		xgpu_vulkan_lt2_set_buffer(&visibility.kept, VISIBILITY_TESTS, buffer);
		xgpu_vulkan_lt2_set_buffer(&visibility.kept, VISIBILITY_COUNTS, xgpu_vulkan_visibility_counts());
		drawn = xgpu_vulkan_lt2_dispatch(&visibility.kept, "lt2_visibility_rays.comp", groups, own, sizeof(own),
			&written, 1);
		/* (the effects' slots as their frame set them) */
		xgpu_vulkan_lt2_effects_slots(&visibility.kept);
		xgpu_vulkan_pass_owner(NULL);
		if (drawn && !visibility.said)
			host_logf(HOST_LOG_INFO, "vulkan: lt2: the glows' and lens flares' occlusion tests traced by lt2's walk");
		visibility.said |= drawn;
	}
	/* (those not traced count 0: their glows hidden) */
	visibility.count = visibility.most = 0;
	return drawn;
}

/* Filter out expired/invalid blasts and vertical Forerunner beam-emitter AOE damage
 * columns (e.g. a30 beam hit stacks climbing +Z at identical x, y, radius, duration)
 * once on CPU before screen-rect projection and GPU buffer upload, eliminating the
 * O(N^2) per-tile GPU check and preventing beam stacks from inflating dispatch rects. */
static uint32_t blasts_filter_active(const struct xgpu_world_rt_blast *src, uint32_t count,
	struct xgpu_world_rt_blast *dst)
{
	uint32_t out_count = 0u, i, j;

	if (!src || !dst || count == 0u)
		return 0u;
	if (count > XGPU_WORLD_RT_BLASTS)
		count = XGPU_WORLD_RT_BLASTS;
	for (i = 0u; i < count; i++)
	{
		const struct xgpu_world_rt_blast *b = &src[i];
		int is_beam_col = 0;

		if (!(b->duration > 1.0e-3f) || !(b->age >= 0.0f) || !(b->age < b->duration) || !(b->radius > 1.0e-3f))
			continue;
		if (!(b->pos[0] == b->pos[0] && b->pos[1] == b->pos[1] && b->pos[2] == b->pos[2]))
			continue;
		if (b->kind == XGPU_WORLD_RT_BLAST_FIRE && count >= 2u)
		{
			uint32_t col_matches = 0u;

			for (j = 0u; j < count; j++)
			{
				const struct xgpu_world_rt_blast *o;
				float dx, dy, dz, da;

				if (j == i)
					continue;
				o = &src[j];
				if (o->kind != XGPU_WORLD_RT_BLAST_FIRE || !(o->duration > 1.0e-3f) ||
					!(o->age >= 0.0f) || !(o->age < o->duration))
					continue;
				if (fabsf(o->radius - b->radius) > 0.015f || fabsf(o->duration - b->duration) > 0.015f)
					continue;
				dx = o->pos[0] - b->pos[0];
				dy = o->pos[1] - b->pos[1];
				if (dx * dx + dy * dy > 0.65f * 0.65f)
					continue;
				dz = o->pos[2] - b->pos[2];
				if (fabsf(dz) > 1.0f)
				{
					col_matches++;
					da = b->age - o->age;
					if (fabsf(da) > 0.01f && dz * da > 0.0f && fabsf(dz) > 4.0f * fabsf(da))
					{
						is_beam_col = 1;
						break;
					}
				}
			}
			if (col_matches >= 2u)
				is_beam_col = 1;
		}
		if (is_beam_col)
			continue;
		dst[out_count++] = *b;
	}
	return out_count;
}

/* Project active volumetric blast spheres into a conservative clamped screen-space
 * union bounding box within rect (matching camera_screen in lt/camera.glsl and
 * blast_geometry in lt/lt2_volumetric_blasts.comp). Returns 1 if any blast overlaps
 * the screen, 0 if all blasts are expired or completely off-screen. */
static int blasts_screen_rect(const float camera[4][4], const int32_t rect[4],
	const struct xgpu_world_rt_blast *blasts, uint32_t count, int32_t out_rect[4])
{
	const float *eye = camera[0];
	const float *middle = camera[1];
	const float *right = camera[2];
	const float *down = camera[3];
	float r2 = right[0] * right[0] + right[1] * right[1] + right[2] * right[2];
	float d2 = down[0] * down[0] + down[1] * down[1] + down[2] * down[2];
	float off_x, off_y, axis[3], a2, a_len, r_len, d_len, fx, fy;
	float vp_w = (float)(rect[2] - rect[0]);
	float vp_h = (float)(rect[3] - rect[1]);
	int32_t bx0 = rect[2], by0 = rect[3], bx1 = rect[0], by1 = rect[1];
	int any_visible = 0;
	uint32_t i;

	if (count == 0u || !(vp_w > 0.0f) || !(vp_h > 0.0f))
		return 0;
	if (!(r2 > 1.0e-12f) || !(d2 > 1.0e-12f))
	{
		memcpy(out_rect, rect, 4u * sizeof(int32_t));
		return 1;
	}
	off_x = (middle[0] * right[0] + middle[1] * right[1] + middle[2] * right[2]) / r2;
	off_y = (middle[0] * down[0] + middle[1] * down[1] + middle[2] * down[2]) / d2;
	axis[0] = middle[0] - right[0] * off_x - down[0] * off_y;
	axis[1] = middle[1] - right[1] * off_x - down[1] * off_y;
	axis[2] = middle[2] - right[2] * off_x - down[2] * off_y;
	a2 = axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2];
	if (!(a2 > 1.0e-12f))
	{
		memcpy(out_rect, rect, 4u * sizeof(int32_t));
		return 1;
	}
	a_len = sqrtf(a2);
	r_len = sqrtf(r2);
	d_len = sqrtf(d2);
	fx = a_len / r_len;
	fy = a_len / d_len;

	for (i = 0u; i < count; i++)
	{
		const struct xgpu_world_rt_blast *b = &blasts[i];
		float u, rise_rate, expand_hi, rise_z, r_fire, r_bound, r_vis;
		float wx, wy, wz, xc, yc, zc;
		float sx_min, sx_max, sy_min, sy_max;
		int32_t x0, y0, x1, y1;

		if (!(b->duration > 1.0e-3f) || !(b->age >= 0.0f) || !(b->age < b->duration) || !(b->radius > 1.0e-3f))
			continue;
		if (!(b->pos[0] == b->pos[0] && b->pos[1] == b->pos[1] && b->pos[2] == b->pos[2]))
			continue;
		u = b->age / b->duration;
		if (u < 0.0f)
			u = 0.0f;
		else if (u > 1.0f)
			u = 1.0f;

		rise_rate = 0.78f;
		expand_hi = 1.24f;
		if (b->kind == XGPU_WORLD_RT_BLAST_VEHICLE)
		{
			rise_rate = 1.05f;
			expand_hi = 1.38f;
		}
		else if (b->kind == XGPU_WORLD_RT_BLAST_PLASMA)
		{
			rise_rate = 0.28f;
			expand_hi = 1.12f;
		}
		else if (b->kind == XGPU_WORLD_RT_BLAST_FUEL_ROD)
		{
			rise_rate = 0.48f;
			expand_hi = 1.18f;
		}
		else if (b->kind == XGPU_WORLD_RT_BLAST_WRAITH)
		{
			rise_rate = 0.56f;
			expand_hi = 1.30f;
		}
		else if (b->kind == XGPU_WORLD_RT_BLAST_NEEDLER)
		{
			rise_rate = 0.22f;
			expand_hi = 1.05f;
		}
		else if (b->kind == XGPU_WORLD_RT_BLAST_FRAG)
		{
			rise_rate = 0.62f;
			expand_hi = 1.30f;
		}
		rise_z = b->radius * rise_rate * powf(u, 0.82f);
		r_fire = b->radius * (0.28f + (expand_hi - 0.28f) * powf(u, 0.34f));
		/* r_bound already includes the shader's outer plume (1.34*r_fire + 0.15*radius);
		 * add a tight 4% + 0.08 wu safety margin (plus +-2px & 8px tile alignment below). */
		r_bound = r_fire * 1.34f + 0.15f * b->radius;
		r_vis = r_bound * 1.04f + 0.08f;

		wx = b->pos[0] - eye[0];
		wy = b->pos[1] - eye[1];
		wz = b->pos[2] + rise_z - eye[2];
		zc = (wx * axis[0] + wy * axis[1] + wz * axis[2]) / a_len;
		/* Completely behind the camera plane: no forward view ray can hit the sphere. */
		if (zc + r_vis <= 0.0f)
			continue;
		/* Encloses or crosses near/behind the camera: conservatively dispatch full window. */
		if (zc <= r_vis + 0.1f)
		{
			memcpy(out_rect, rect, 4u * sizeof(int32_t));
			return 1;
		}
		xc = (wx * right[0] + wy * right[1] + wz * right[2]) / r_len;
		yc = (wx * down[0] + wy * down[1] + wz * down[2]) / d_len;

		/* Exact 2D perspective tangent bounds for the sphere in (X, Z) and (Y, Z). */
		{
			float lx2 = xc * xc + zc * zc;
			float tx = sqrtf(fmaxf(lx2 - r_vis * r_vis, 0.0f));
			float z_lo = tx * zc + r_vis * xc;
			float z_hi = tx * zc - r_vis * xc;

			sx_min = z_lo > 1.0e-6f ? ((tx * xc - r_vis * zc) / z_lo) * fx - off_x : -1.0f;
			sx_max = z_hi > 1.0e-6f ? ((tx * xc + r_vis * zc) / z_hi) * fx - off_x : 1.0f;
		}
		{
			float ly2 = yc * yc + zc * zc;
			float ty = sqrtf(fmaxf(ly2 - r_vis * r_vis, 0.0f));
			float z_lo = ty * zc + r_vis * yc;
			float z_hi = ty * zc - r_vis * yc;

			sy_min = z_lo > 1.0e-6f ? ((ty * yc - r_vis * zc) / z_lo) * fy - off_y : -1.0f;
			sy_max = z_hi > 1.0e-6f ? ((ty * yc + r_vis * zc) / z_hi) * fy - off_y : 1.0f;
		}

		if (sx_max < -1.0f || sx_min > 1.0f || sy_max < -1.0f || sy_min > 1.0f)
			continue;
		sx_min = fmaxf(sx_min, -1.0f);
		sx_max = fminf(sx_max, 1.0f);
		sy_min = fmaxf(sy_min, -1.0f);
		sy_max = fminf(sy_max, 1.0f);

		x0 = rect[0] + (int32_t)floorf((sx_min + 1.0f) * 0.5f * vp_w) - 2;
		y0 = rect[1] + (int32_t)floorf((sy_min + 1.0f) * 0.5f * vp_h) - 2;
		x1 = rect[0] + (int32_t)ceilf((sx_max + 1.0f) * 0.5f * vp_w) + 2;
		y1 = rect[1] + (int32_t)ceilf((sy_max + 1.0f) * 0.5f * vp_h) + 2;

		if (x0 < rect[0]) x0 = rect[0];
		if (y0 < rect[1]) y0 = rect[1];
		if (x1 > rect[2]) x1 = rect[2];
		if (y1 > rect[3]) y1 = rect[3];
		if (x1 <= x0 || y1 <= y0)
			continue;

		if (!any_visible)
		{
			bx0 = x0;
			by0 = y0;
			bx1 = x1;
			by1 = y1;
			any_visible = 1;
		}
		else
		{
			if (x0 < bx0) bx0 = x0;
			if (y0 < by0) by0 = y0;
			if (x1 > bx1) bx1 = x1;
			if (y1 > by1) by1 = y1;
		}
	}

	if (!any_visible || bx1 <= bx0 || by1 <= by0)
		return 0;

	/* Align origin down to an 8-pixel tile boundary inside rect. */
	bx0 = rect[0] + ((bx0 - rect[0]) & ~7);
	by0 = rect[1] + ((by0 - rect[1]) & ~7);
	out_rect[0] = bx0;
	out_rect[1] = by0;
	out_rect[2] = bx1;
	out_rect[3] = by1;
	return 1;
}

/* CPU counterpart of lt2_pt_sun_vis.comp's sun selection and camera_screen() check.
 * Returns 0 when no narrow lens-flare-tagged sun exists in the active sky or when that
 * sun is behind the camera / past the shader's on_screen fade boundary (along <= 0.05
 * or edge_dist >= 2.1), letting sun_flare_hdr() skip lt2_pt_sun_vis.comp and dispatch
 * the already-prepared lean bloom+tonemap-only variant (bit 2 OFF, e.g. @b instead of @f). */
static int sun_flare_sun_visible_to_camera(const float camera[4][4], int camera_valid)
{
	int window = xgpu_vulkan_lt_lights_window();
	int listed = 0, i, suns = 0;
	const struct xgpu_stream_lt_light *list;
	const struct xgpu_stream_lt_light *best = NULL;
	float best_lum = 0.0f;

	if (window < 0)
		return 1;
	list = xgpu_vulkan_lt_lights(window, &listed, NULL);
	if (!list || listed <= 0)
		return 1;
	for (i = 0; i < listed && suns < 8; i++)
	{
		const struct xgpu_stream_lt_light *light = &list[i];
		int sky_stand_in;

		if (light->kind != XGPU_LT_LIGHT_DIRECTIONAL ||
			!(light->flags & XGPU_LT_LIGHT_LIGHTMAP_DIRECT))
			continue;
		sky_stand_in = (light->flags & XGPU_LT_LIGHT_REAL_SKY) &&
			((light->flags & XGPU_LT_LIGHT_SKY_DOME) || light->angular_diameter >= 0.34732052f);
		if (sky_stand_in)
			continue;
		suns++;
		if ((light->flags & XGPU_LT_LIGHT_SUN_FLARE) == 0u)
			continue;
		if (light->angular_diameter < 0.34f)
		{
			float lum = 0.2126f * light->power[0] + 0.7152f * light->power[1] + 0.0722f * light->power[2];

			if (lum > best_lum)
			{
				best_lum = lum;
				best = light;
			}
		}
	}
	if (!best || best_lum <= 1.0e-5f)
		return 0;
	if (!camera_valid || !camera)
		return 1;
	{
		const float *middle = camera[1];
		const float *right = camera[2];
		const float *down = camera[3];
		float r2 = right[0] * right[0] + right[1] * right[1] + right[2] * right[2];
		float d2 = down[0] * down[0] + down[1] * down[1] + down[2] * down[2];
		float f2 = best->forward[0] * best->forward[0] + best->forward[1] * best->forward[1] +
			best->forward[2] * best->forward[2];
		float inv_f, sd[3], off_x, off_y, axis[3], a2, along, sx, sy, edge_dist;

		if (!(r2 > 1.0e-12f) || !(d2 > 1.0e-12f) || !(f2 > 1.0e-12f))
			return 1;
		inv_f = 1.0f / sqrtf(f2);
		sd[0] = best->forward[0] * inv_f;
		sd[1] = best->forward[1] * inv_f;
		sd[2] = best->forward[2] * inv_f;
		off_x = (middle[0] * right[0] + middle[1] * right[1] + middle[2] * right[2]) / r2;
		off_y = (middle[0] * down[0] + middle[1] * down[1] + middle[2] * down[2]) / d2;
		axis[0] = middle[0] - right[0] * off_x - down[0] * off_y;
		axis[1] = middle[1] - right[1] * off_x - down[1] * off_y;
		axis[2] = middle[2] - right[2] * off_x - down[2] * off_y;
		a2 = axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2];
		if (!(a2 > 1.0e-12f))
			return 1;
		along = (sd[0] * axis[0] + sd[1] * axis[1] + sd[2] * axis[2]) / a2;
		if (!(along > 0.045f))
			return 0;
		sx = (sd[0] * right[0] + sd[1] * right[1] + sd[2] * right[2]) / (r2 * along) - off_x;
		sy = (sd[0] * down[0] + sd[1] * down[1] + sd[2] * down[2]) / (d2 * along) - off_y;
		edge_dist = fabsf(sx) > fabsf(sy) ? fabsf(sx) : fabsf(sy);
		if (edge_dist >= 2.15f)
			return 0;
	}
	return 1;
}

/* Wave 73B: Gate indoor precipitation (both Window-2 async half-res lt2_weather_precip.comp
 * and native lt2_weather_precip_upsample.comp) when Halo's BSP PVS leaks a sky/weather
 * cluster into an enclosed indoor room (e.g. c40 BSP 2 c40_door_red / c40_hall):
 *   - weather.wind[2] < -0.5 encodes camera_cluster_indoors (no weather palette on camera's
 *     own cluster or inside a weather-blocking polyhedron, visor already disabled).
 *   - lt2_pt.sun_absent_frames >= 3 confirms zero primary sky pixels (wf_counts[12] == 0)
 *     AND zero sunlit exterior pixels (wf_counts[13] == 0) for >= 3 consecutive frames.
 * Outdoors (wind[2] >= -0.5) is NEVER gated (day, night, overcast, shade); sunless maps
 * keep sun_absent_frames == 0; indoor doorways seeing any sky or sunlit snow reset
 * sun_absent_frames to 0 immediately via pt_wf_sun_vis_poll(). */
static int weather_precip_active(int pt_mode)
{
	if (xgpu_vulkan_lt2_weather_kind() == 0 || xgpu_vulkan_lt2_sky_pvs_culled())
		return 0;
	if (pt_mode && lt2_pt.wavefront &&
		lt2_state.weather.wind[2] < -0.5f &&
		lt2_pt.sun_absent_frames >= 3)
		return 0;
	return 1;
}

static struct xgpu_vulkan_buffer *visibility_ensure_sun_buffer(void)
{
	if (!visibility.sun_buffer)
	{
		static const uint32_t zeros[16];

		xgpu_vulkan_buffer_async_hint(1);
		visibility.sun_buffer = xgpu_vulkan_lt2_buffer((uint32_t)sizeof(zeros));
		xgpu_vulkan_buffer_async_hint(0);
		if (visibility.sun_buffer)
		{
			xgpu_vulkan_buffer_write(visibility.sun_buffer, 0, zeros, (uint32_t)sizeof(zeros), 1);
			visibility.sun_reset = 1;
		}
	}
	return visibility.sun_buffer;
}

static struct xgpu_vulkan_buffer *visibility_ensure_blasts_buffer(void)
{
	if (!visibility.blasts_buffer)
	{
		xgpu_vulkan_buffer_async_hint(1);
		visibility.blasts_buffer = xgpu_vulkan_lt2_buffer(LT2_BLASTS_BYTES);
		xgpu_vulkan_buffer_async_hint(0);
	}
	return visibility.blasts_buffer;
}

int xgpu_vulkan_lt2_visibility_post_async_prepare(struct xgpu_vulkan_lt2_frame *frame,
	int pt_mode, int linear_hdr, struct lt2_post_precursors *out)
{
	int weather_on, blasts_on;

	if (!out)
		return 0;
	memset(out, 0, sizeof(*out));
	visibility.async_sun_vis_valid = 0;
	visibility.async_sun_vis_reset_pending = 0;
	visibility.async_weather_valid = 0;
	visibility.async_blasts_valid = 0;
	if (!frame || !frame->internal || !xgpu_vulkan_lt2_bake_lattice())
		return 0;

	/* 1. lt2_pt_sun_vis.comp (64-ray Vogel-spiral sun disk visibility, 1 workgroup):
	 * depends only on pass.camera, LT2_IMAGE_LIGHTS (CONCURRENT), TLAS, and CONCURRENT sun_buffer.
	 * Wave 49A / 71: Skip completely on indoor/sunless rooms (sky PVS culled, sun_absent, or zero
	 * flare-tagged suns) and whenever the sun lies behind the camera / outside the screen fade margin. */
	if (pt_mode)
	{
		int has_sun = xgpu_vulkan_lt2_lights_sun_count() > 0 && !xgpu_vulkan_lt2_sky_pvs_culled() &&
			!xgpu_vulkan_lt2_sun_absent() &&
			sun_flare_sun_visible_to_camera(frame->pass ? frame->pass->camera : NULL, frame->pass != NULL);

		if (!visibility.sun_enabled)
		{
			const char *env = getenv("HALO_PT_SUN_FLARE");
			visibility.sun_enabled = (!env || env[0] != '0') ? 1 : -1;
		}
		if (!has_sun)
			visibility.sun_reset = 1;
		else if (visibility.sun_enabled > 0)
		{
			struct xgpu_vulkan_buffer *sun_buf = visibility_ensure_sun_buffer();

			if (sun_buf)
			{
				out->has_sun_vis = 1;
				out->sun_vis_own[0] = visibility.sun_reset ? 1u : 0u;
				out->sun_buffer = sun_buf;
				visibility.async_sun_vis_reset_pending = visibility.sun_reset;
			}
		}
	}

	/* 2 & 3. Half-res volumetric precipitation & half-res volumetric blasts:
	 * require a cached display output rect (verified exact in sun_flare_hdr()). */
	if (visibility.last_rect_valid)
	{
		uint32_t vp_w = (uint32_t)(visibility.last_rect[2] - visibility.last_rect[0]);
		uint32_t vp_h = (uint32_t)(visibility.last_rect[3] - visibility.last_rect[1]);

		if ((uint64_t)vp_w * vp_h > 1280u * 720u && vp_w >= 2u && vp_h >= 2u)
		{
			uint32_t half_w = (vp_w + 1u) / 2u;
			uint32_t half_h = (vp_h + 1u) / 2u;

			weather_on = weather_precip_active(pt_mode) && lt2_state.weather_roof != NULL;
			if (weather_on)
			{
				if (xgpu_vulkan_lt2_settings_fresh(&visibility.weather_half_seen))
				{
					const char *env = getenv("HALO_LT2_WEATHER_HALF_RES");
					visibility.weather_half_enabled = (!env || env[0] != '0') ? 1 : -1;
				}
				if (visibility.weather_half_enabled > 0)
				{
					xgpu_vulkan_image_async_hint(1);
					visibility.weather_half = xgpu_vulkan_lt2_image(visibility.weather_half,
						XGPU_VULKAN_FORMAT_RGBA16F, half_w, half_h);
					xgpu_vulkan_image_async_hint(0);
					if (visibility.weather_half)
					{
						out->has_weather = 1;
						out->weather_half = visibility.weather_half;
						memcpy(out->weather_own.corners, visibility.last_rect, sizeof(out->weather_own.corners));
						memcpy(out->weather_own.inputs_rect, frame->full_rectangle, sizeof(out->weather_own.inputs_rect));
						out->weather_own.params[0] = 1u;
						out->weather_own.params[1] = half_w;
						out->weather_own.params[2] = half_h;
						out->weather_own.params[3] = linear_hdr ? 1u : 0u;
						out->weather_groups[0] = (half_w + 7u) / 8u;
						out->weather_groups[1] = (half_h + 7u) / 8u;
						out->weather_groups[2] = 1u;
						memcpy(visibility.async_weather_rect, visibility.last_rect, sizeof(visibility.async_weather_rect));
						visibility.async_weather_half_w = half_w;
						visibility.async_weather_half_h = half_h;
					}
				}
			}

			if (!visibility.blasts_enabled)
			{
				const char *env = getenv("HALO_RT_VOLUMETRIC_BLASTS");
				visibility.blasts_enabled = (!env || env[0] != '0') ? 1 : -1;
			}
			blasts_on = visibility.blasts_enabled > 0 && visibility.blast_count > 0u;
			if (blasts_on)
			{
				const char *blast_half_env = getenv("HALO_LT2_BLASTS_HALF_RES");

				if (!blast_half_env || blast_half_env[0] != '0')
				{
					struct xgpu_world_rt_blast filtered[XGPU_WORLD_RT_BLASTS];
					int32_t blasts_rect[4], blasts_half_rect[4];
					uint32_t count = blasts_filter_active(visibility.blasts, visibility.blast_count, filtered);
					int vis_ok = count > 0u;

					if (vis_ok && visibility.kept_camera_valid)
						vis_ok = blasts_screen_rect(visibility.kept_camera, visibility.last_rect,
							filtered, count, blasts_rect);
					else if (vis_ok)
						memcpy(blasts_rect, visibility.last_rect, sizeof(blasts_rect));
					if (vis_ok)
					{
						blasts_half_rect[0] = (blasts_rect[0] - visibility.last_rect[0]) / 2;
						if (blasts_half_rect[0] > 0)
							blasts_half_rect[0]--;
						blasts_half_rect[1] = (blasts_rect[1] - visibility.last_rect[1]) / 2;
						if (blasts_half_rect[1] > 0)
							blasts_half_rect[1]--;
						blasts_half_rect[2] = (blasts_rect[2] - visibility.last_rect[0] + 1) / 2 + 1;
						if (blasts_half_rect[2] > (int32_t)half_w)
							blasts_half_rect[2] = (int32_t)half_w;
						blasts_half_rect[3] = (blasts_rect[3] - visibility.last_rect[1] + 1) / 2 + 1;
						if (blasts_half_rect[3] > (int32_t)half_h)
							blasts_half_rect[3] = (int32_t)half_h;
						if (blasts_half_rect[2] > blasts_half_rect[0] &&
							blasts_half_rect[3] > blasts_half_rect[1])
						{
							struct xgpu_vulkan_buffer *blasts_buf = visibility_ensure_blasts_buffer();

							xgpu_vulkan_image_async_hint(1);
							visibility.blasts_half = xgpu_vulkan_lt2_image(visibility.blasts_half,
								XGPU_VULKAN_FORMAT_RGBA16F, half_w, half_h);
							xgpu_vulkan_image_async_hint(0);
							if (blasts_buf && visibility.blasts_half)
							{
								uint8_t packed[LT2_BLASTS_BYTES];
								uint32_t header[4];
								uint32_t bytes;

								header[0] = count;
								header[1] = (linear_hdr ? 1u : 0u) | 2u;
								header[2] = half_w;
								header[3] = half_h;
								memcpy(packed, header, sizeof(header));
								memcpy(packed + 16u, filtered,
									count * (uint32_t)sizeof(struct xgpu_world_rt_blast));
								bytes = 16u + count * (uint32_t)sizeof(struct xgpu_world_rt_blast);
								xgpu_vulkan_lt2_section_end();
								xgpu_vulkan_buffer_write(blasts_buf, 0, packed, bytes, 1);

								out->has_blasts = 1;
								out->blasts_buffer = blasts_buf;
								out->blasts_half = visibility.blasts_half;
								memcpy(out->blasts_own.corners, visibility.last_rect, sizeof(out->blasts_own.corners));
								memcpy(out->blasts_own.inputs_rect, frame->full_rectangle, sizeof(out->blasts_own.inputs_rect));
								memcpy(out->blasts_own.dispatch_rect, blasts_half_rect, sizeof(out->blasts_own.dispatch_rect));
								out->blasts_groups[0] = (uint32_t)(blasts_half_rect[2] - blasts_half_rect[0] + 7) / 8u;
								out->blasts_groups[1] = (uint32_t)(blasts_half_rect[3] - blasts_half_rect[1] + 7) / 8u;
								out->blasts_groups[2] = 1u;

								memcpy(visibility.async_blasts_rect, visibility.last_rect, sizeof(visibility.async_blasts_rect));
								memcpy(visibility.async_blasts_half_rect, blasts_half_rect, sizeof(visibility.async_blasts_half_rect));
								visibility.async_blasts_half_w = half_w;
								visibility.async_blasts_half_h = half_h;
								visibility.async_blasts_count = count;
								visibility.async_blasts_linear = linear_hdr ? 1 : 0;
							}
						}
					}
				}
			}
		}
	}

	return out->has_sun_vis || out->has_weather || out->has_blasts;
}

void xgpu_vulkan_lt2_visibility_post_async_finish(uint64_t async_serial,
	int sun_vis_done, int weather_done, int blasts_done)
{
	uint64_t frame_num = xgpu_vulkan_frame_number();

	if (!async_serial)
	{
		visibility.async_sun_vis_valid = 0;
		visibility.async_sun_vis_reset_pending = 0;
		visibility.async_weather_valid = 0;
		visibility.async_blasts_valid = 0;
		return;
	}
	if (sun_vis_done)
	{
		visibility.async_sun_vis_frame = frame_num;
		visibility.async_sun_vis_valid = 1;
		if (visibility.async_sun_vis_reset_pending)
			visibility.sun_reset = 0;
	}
	visibility.async_sun_vis_reset_pending = 0;
	if (weather_done)
	{
		visibility.async_weather_frame = frame_num;
		visibility.async_weather_valid = 1;
	}
	if (blasts_done)
	{
		visibility.async_blasts_frame = frame_num;
		visibility.async_blasts_valid = 1;
	}
}

void xgpu_vulkan_lt2_visibility_post_async_cancel(void)
{
	visibility.async_sun_vis_valid = 0;
	visibility.async_sun_vis_reset_pending = 0;
	visibility.async_weather_valid = 0;
	visibility.async_blasts_valid = 0;
}

int xgpu_vulkan_lt2_sun_flare_hdr(struct xgpu_vulkan_image *target, const int32_t corners[4],
	const float hdr[4], float paper_nits, int *tone_mapped)
{
	const struct xgpu_vulkan_image_description *desc;
	int32_t rect[4], blasts_rect[4];
	uint32_t vis_groups[3] = { 1u, 1u, 1u };
	uint32_t flare_groups[3];
	uint32_t vis_own[4];
	struct
	{
		int32_t corners[4];
		uint32_t flags[4];
		float hdr[4];
		float paper[4];
	} flare_own;
	int vis_written = LT2_WRITES_BUFFER(VISIBILITY_COUNTS);
	int flare_written = LT2_IMAGE_OWN_EFFECTS + 1;
	int pt_mode = xgpu_vulkan_pt_on();
	int has_sun = pt_mode && xgpu_vulkan_lt2_lights_sun_count() > 0 && !xgpu_vulkan_lt2_sky_pvs_culled() &&
		!xgpu_vulkan_lt2_sun_absent() &&
		sun_flare_sun_visible_to_camera(visibility.kept_camera, visibility.kept_camera_valid);
	int weather_on = weather_precip_active(pt_mode);
	int weather_half_ready = 0;
	uint32_t vp_w, vp_h, weather_half_w = 0u, weather_half_h = 0u;
	int blasts_on = 0, blasts_ready = 0, blasts_half_ready = 0, blasts_ok = 0;
	int blasts_half_async_done = 0;
	struct xgpu_world_rt_blast blasts_filtered[XGPU_WORLD_RT_BLASTS];
	uint32_t blasts_filtered_count = 0u;
	int vol_effects_on = 0, vol_effects_ready = 0, vol_effects_ok = 0;
	int32_t blasts_half_rect[4] = { 0, 0, 0, 0 };
	int sun_ok = 0, bloom_ok = 0, weather_ok = 0, ok = 0, k;
	int linear_mode = 0, pure_linear = 0;
	int linear_target = 0, src_is_rr = 0, tone_map_on = 0;
	struct xgpu_vulkan_image *linear_source = NULL, *linear_albedo = NULL;

	if (tone_mapped)
		*tone_mapped = 0;

	/* Match by frame number rather than submission serial because DLSS RR submits a
	 * command buffer right before stream_tone_map(), incrementing xgpu_vulkan_serial(). */
	if (!target || !corners || !visibility.kept_valid || visibility.kept_frame != xgpu_vulkan_frame_number())
		return 0;
	if (!xgpu_vulkan_lt2_bake_lattice())
		return 0;
	if (visibility.sun_frame == xgpu_vulkan_frame_number())
		return 0;
	if (!visibility.blasts_enabled)
	{
		const char *env = getenv("HALO_RT_VOLUMETRIC_BLASTS");
		visibility.blasts_enabled = (!env || env[0] != '0') ? 1 : -1;
	}
	blasts_on = visibility.blasts_enabled > 0 && visibility.blast_count > 0u;
	vol_effects_on = vol_effects_host_enabled() && visibility.vol_effect_count > 0u;
	if (pt_mode)
	{
		if (!visibility.sun_enabled)
		{
			const char *env = getenv("HALO_PT_SUN_FLARE");
			visibility.sun_enabled = (!env || env[0] != '0') ? 1 : -1;
		}
		(void)bloom_host_enabled();
	}
	desc = xgpu_vulkan_image_description(target);
	if (!desc || !desc->width || !desc->height || !xgpu_vulkan_image_storage(target))
		return 0;
	rect[0] = corners[0] < 0 ? 0 : corners[0] > (int32_t)desc->width ? (int32_t)desc->width : corners[0];
	rect[1] = corners[1] < 0 ? 0 : corners[1] > (int32_t)desc->height ? (int32_t)desc->height : corners[1];
	rect[2] = corners[2] < rect[0] ? rect[0] : corners[2] > (int32_t)desc->width ? (int32_t)desc->width : corners[2];
	rect[3] = corners[3] < rect[1] ? rect[1] : corners[3] > (int32_t)desc->height ? (int32_t)desc->height : corners[3];
	if (rect[2] <= rect[0] || rect[3] <= rect[1])
		return 0;
	memcpy(visibility.last_rect, rect, sizeof(visibility.last_rect));
	visibility.last_rect_valid = 1;
	if (hdr && desc->format == XGPU_VULKAN_FORMAT_RGBA16F)
	{
		const char *tm_env = getenv("HALO_PT_FUSED_TONE_MAP");
		tone_map_on = !(tm_env && tm_env[0] == '0');
	}
	linear_mode = xgpu_vulkan_dlss_rr_take_linear(target, &linear_source, &linear_albedo);
	pure_linear = linear_mode == 2;
	linear_target = linear_mode != 0;
	if (pt_mode && !has_sun)
		visibility.sun_reset = 1;
	if (!linear_target && !tone_map_on && !weather_on && !blasts_on && !vol_effects_on &&
		(!pt_mode || ((!has_sun || visibility.sun_enabled < 0) && visibility.bloom_enabled < 0)))
		return 0;
	src_is_rr = linear_target && linear_source != NULL;
	vp_w = (uint32_t)(rect[2] - rect[0]);
	vp_h = (uint32_t)(rect[3] - rect[1]);

	/* Wait for Window 2 post-RR precursors (sun_vis / half-res weather / half-res blasts)
	 * overlapped behind DLSS-RR / FSR before reading their CONCURRENT outputs. Flushes any
	 * open overlapped DLSS-RR / FSR command buffer first so the timeline wait attaches only
	 * to this consumer batch (already signaled -> 0.00 ms stall). */
	pt_async_graph_wait_stage(PT_ASYNC_CONSUMER_PRECURSORS, 1);

	/* Half-res Pillar 2 volumetric precipitation (default ON above 720p; HALO_LT2_WEATHER_HALF_RES=0 disables)
	 * and separate half-res volumetric blasts scratch (both CONCURRENT so they can run in parallel in Window 2). */
	if (weather_on || blasts_on)
	{
		if (weather_on && xgpu_vulkan_lt2_settings_fresh(&visibility.weather_half_seen))
		{
			const char *env = getenv("HALO_LT2_WEATHER_HALF_RES");
			visibility.weather_half_enabled = (!env || env[0] != '0') ? 1 : -1;
		}
		if ((uint64_t)vp_w * vp_h > 1280u * 720u && vp_w >= 2u && vp_h >= 2u)
		{
			const char *blast_half_env = getenv("HALO_LT2_BLASTS_HALF_RES");
			int want_weather_half = weather_on && visibility.weather_half_enabled > 0;
			int want_blasts_half = blasts_on && (!blast_half_env || blast_half_env[0] != '0');

			if (want_weather_half || want_blasts_half)
			{
				weather_half_w = (vp_w + 1u) / 2u;
				weather_half_h = (vp_h + 1u) / 2u;
				if (want_weather_half)
				{
					xgpu_vulkan_image_async_hint(1);
					visibility.weather_half = xgpu_vulkan_lt2_image(visibility.weather_half,
						XGPU_VULKAN_FORMAT_RGBA16F, weather_half_w, weather_half_h);
					xgpu_vulkan_image_async_hint(0);
					if (visibility.weather_half)
						weather_half_ready = 1;
				}
				if (want_blasts_half)
				{
					xgpu_vulkan_image_async_hint(1);
					visibility.blasts_half = xgpu_vulkan_lt2_image(visibility.blasts_half,
						XGPU_VULKAN_FORMAT_RGBA16F, weather_half_w, weather_half_h);
					xgpu_vulkan_image_async_hint(0);
					if (visibility.blasts_half)
						blasts_half_ready = 1;
				}
			}
		}
	}

	/* Prepare 5-mip bloom pyramid images if bloom is enabled (PT mode). */
	if (pt_mode && visibility.bloom_enabled > 0)
	{
		uint32_t w = (uint32_t)(rect[2] - rect[0]);
		uint32_t h = (uint32_t)(rect[3] - rect[1]);
		int ready = (w >= 4u && h >= 4u);

		/* At >= 900p internal render (1707x960 FSR Quality for 1440p, 1920x1080 DLSS for 4K,
		 * native 1440p, native 4K), start mip 0 at quarter-res (427x240..960x540) with an
		 * exact 4-tap 4x4 Karis downsample in lt2_pt_bloom_down.comp, cutting bloom BW 4x. */
		if (w >= 1600u && h >= 900u)
		{
			w = (w + 1u) / 2u;
			h = (h + 1u) / 2u;
		}
		{
			struct xgpu_vulkan_capabilities caps;
			uint8_t bloom_fmt;

			xgpu_vulkan_capabilities(&caps);
			bloom_fmt = caps.r11g11b10f_material ? XGPU_VULKAN_FORMAT_R11G11B10F : XGPU_VULKAN_FORMAT_RGBA16F;
			for (k = 0; k < PT_BLOOM_MIPS && ready; k++)
			{
				struct xgpu_vulkan_image *prev_mip = visibility.bloom_mips[k];

				w = w > 1u ? (w + 1u) / 2u : 1u;
				h = h > 1u ? (h + 1u) / 2u : 1u;
				if (k == 0 && visibility.bloom_mip0_direct &&
					(visibility.bloom_mip0_w != w || visibility.bloom_mip0_h != h))
				{
					visibility.bloom_mip0_valid = 0;
					visibility.bloom_mip0_image = NULL;
				}
				visibility.bloom_mips[k] = xgpu_vulkan_lt2_image(visibility.bloom_mips[k],
					bloom_fmt, w, h);
				visibility.bloom_w[k] = w;
				visibility.bloom_h[k] = h;
				if (k == 0 && visibility.bloom_mip0_direct && visibility.bloom_mips[0] != prev_mip)
				{
					visibility.bloom_mip0_valid = 0;
					visibility.bloom_mip0_image = NULL;
				}
				if (!visibility.bloom_mips[k])
					ready = 0;
			}
		}
		bloom_ok = ready;
	}

	if (has_sun && visibility.sun_enabled > 0)
		(void)visibility_ensure_sun_buffer();

	if (blasts_on)
	{
		blasts_filtered_count = blasts_filter_active(visibility.blasts, visibility.blast_count, blasts_filtered);
		if (blasts_filtered_count == 0u)
			blasts_on = 0;
		else if (visibility.kept_camera_valid)
		{
			if (!blasts_screen_rect(visibility.kept_camera, rect, blasts_filtered, blasts_filtered_count, blasts_rect))
				blasts_on = 0;
		}
		else
			memcpy(blasts_rect, rect, sizeof(blasts_rect));
	}
	if (blasts_on)
	{
		(void)visibility_ensure_blasts_buffer();
		if (visibility.blasts_buffer)
		{
			uint32_t count = blasts_filtered_count;
			if (blasts_half_ready)
			{
				blasts_half_rect[0] = (blasts_rect[0] - rect[0]) / 2;
				if (blasts_half_rect[0] > 0)
					blasts_half_rect[0]--;
				blasts_half_rect[1] = (blasts_rect[1] - rect[1]) / 2;
				if (blasts_half_rect[1] > 0)
					blasts_half_rect[1]--;
				blasts_half_rect[2] = (blasts_rect[2] - rect[0] + 1) / 2 + 1;
				if (blasts_half_rect[2] > (int32_t)weather_half_w)
					blasts_half_rect[2] = (int32_t)weather_half_w;
				blasts_half_rect[3] = (blasts_rect[3] - rect[1] + 1) / 2 + 1;
				if (blasts_half_rect[3] > (int32_t)weather_half_h)
					blasts_half_rect[3] = (int32_t)weather_half_h;
				blasts_half_async_done = visibility.async_blasts_valid &&
					visibility.async_blasts_frame == xgpu_vulkan_frame_number() &&
					memcmp(rect, visibility.async_blasts_rect, sizeof(rect)) == 0 &&
					memcmp(blasts_half_rect, visibility.async_blasts_half_rect, sizeof(blasts_half_rect)) == 0 &&
					weather_half_w == visibility.async_blasts_half_w &&
					weather_half_h == visibility.async_blasts_half_h &&
					count == visibility.async_blasts_count;
			}
			if (blasts_half_async_done)
			{
				if (visibility.async_blasts_linear != (linear_target ? 1 : 0))
				{
					uint32_t header[4] = { count, (linear_target ? 1u : 0u) | 2u, weather_half_w, weather_half_h };
					xgpu_vulkan_buffer_write(visibility.blasts_buffer, 0, header, (uint32_t)sizeof(header), 1);
				}
			}
			else
			{
				uint8_t packed[LT2_BLASTS_BYTES];
				uint32_t header[4];
				uint32_t bytes;

				header[0] = count;
				header[1] = (linear_target ? 1u : 0u) | (blasts_half_ready ? 2u : 0u);
				header[2] = blasts_half_ready ? weather_half_w : 0u;
				header[3] = blasts_half_ready ? weather_half_h : 0u;
				memcpy(packed, header, sizeof(header));
				memcpy(packed + 16u, blasts_filtered, count * (uint32_t)sizeof(struct xgpu_world_rt_blast));
				bytes = 16u + count * (uint32_t)sizeof(struct xgpu_world_rt_blast);
				xgpu_vulkan_buffer_write(visibility.blasts_buffer, 0, packed, bytes, 1);
			}
			blasts_ready = 1;
		}
	}

	if (vol_effects_on && xgpu_vulkan_lt2_vol_effects_bind(&visibility.kept) > 0u)
		vol_effects_ready = 1;

	/* If volumetric blasts or vol effects run without a full-screen weather pass first, copy the untouched
	 * linear RR image into target so they can composite in linear HDR. */
	if ((blasts_ready || vol_effects_ready) && src_is_rr && !weather_on)
	{
		xgpu_vulkan_image_copy_rectangle(linear_source, 0, target, rect);
		src_is_rr = 0;
	}
	/* Wave 61B: Check Tier 1 (producer-folded bloom mip 0) and Tier 2 (pre-upscale render-res
	 * linear HDR source for FSR) up front so any alternate source binds to slot
	 * LT2_IMAGE_OWN_EFFECTS + 7 before opening the post-process compute section. */
	{
		uint64_t fnum = xgpu_vulkan_frame_number();
		int can_fast_bloom = bloom_ok && linear_target && !src_is_rr &&
			!weather_on && !blasts_ready && !vol_effects_ready && bloom_fold_host_enabled();
		struct xgpu_vulkan_image *bloom_alt_src = NULL;

		if (can_fast_bloom)
		{
			if (visibility.bloom_mip0_valid && visibility.bloom_mip0_written_tracked &&
				visibility.bloom_mip0_frame == fnum && visibility.bloom_mip0_target == target &&
				visibility.bloom_mip0_image != NULL)
			{
				if (!visibility.bloom_mip0_direct &&
					visibility.bloom_mip0_image == visibility.bloom_producer &&
					visibility.bloom_mip0_w >= visibility.bloom_w[0] &&
					visibility.bloom_mip0_h >= visibility.bloom_h[0])
					bloom_alt_src = visibility.bloom_producer;
			}
			else if (visibility.bloom_pre_upscale_valid &&
				visibility.bloom_pre_upscale_frame == fnum &&
				visibility.bloom_pre_upscale_dst == target &&
				visibility.bloom_pre_upscale_src != NULL &&
				visibility.bloom_pre_upscale_src != target)
			{
				uint32_t pu_w = (uint32_t)(visibility.bloom_pre_upscale_rect[2] - visibility.bloom_pre_upscale_rect[0]);
				uint32_t pu_h = (uint32_t)(visibility.bloom_pre_upscale_rect[3] - visibility.bloom_pre_upscale_rect[1]);

				if (pu_w >= visibility.bloom_w[0] && pu_h >= visibility.bloom_h[0] &&
					(pu_w < vp_w || pu_h < vp_h))
					bloom_alt_src = visibility.bloom_pre_upscale_src;
			}
		}
		xgpu_vulkan_pass_owner("LT2");
		/* Bind target, blasts buffer (slot 0, free in sun_flare), half-res weather scratch, and all 5 bloom mips
		 * up front so the entire post-process runs in one LT2 descriptor set & compute section. */
		xgpu_vulkan_lt2_set_image(&visibility.kept, LT2_IMAGE_OWN_EFFECTS + 1, target);
		if (src_is_rr)
			xgpu_vulkan_lt2_set_image(&visibility.kept, LT2_IMAGE_OWN_EFFECTS + 7, linear_source);
		else if (bloom_alt_src)
			xgpu_vulkan_lt2_set_image(&visibility.kept, LT2_IMAGE_OWN_EFFECTS + 7, bloom_alt_src);
	}
	if (linear_target && linear_albedo)
		xgpu_vulkan_lt2_set_image(&visibility.kept, LT2_IMAGE_PT_RR_DIFFUSE, linear_albedo);
	if (weather_half_ready)
		xgpu_vulkan_lt2_set_image(&visibility.kept, LT2_WEATHER_HALF_SLOT, visibility.weather_half);
	else if (blasts_half_ready)
		xgpu_vulkan_lt2_set_image(&visibility.kept, LT2_WEATHER_HALF_SLOT, visibility.blasts_half);
	if (blasts_ready)
		xgpu_vulkan_lt2_set_buffer(&visibility.kept, LT2_BUFFER_FRAME, visibility.blasts_buffer);
	if (bloom_ok)
	{
		for (k = 0; k < PT_BLOOM_MIPS; k++)
			xgpu_vulkan_lt2_set_image(&visibility.kept, PT_BLOOM_SLOT_BASE + k, visibility.bloom_mips[k]);
	}
	/* Unified RT weather precipitation, splashes/sparkle, and Spartan visor droplets:
	 * runs right BEFORE bloom for both PT and Hybrid LT2. Above 720p (unless HALO_LT2_WEATHER_HALF_RES=0),
	 * Pillar 2 volumetric rain/snow runs at half-res into LT2_WEATHER_HALF_SLOT and is depth-aware
	 * bilateral upsampled at native res alongside crisp native Pillar 3 glints/splashes & Pillar 4 visor beads. */
	if (weather_on)
	{
		struct
		{
			int32_t corners[4];
			int32_t inputs_rect[4];
			uint32_t params[4];
		} precip_own;
		uint32_t precip_groups[3];

		memcpy(precip_own.corners, rect, sizeof(rect));
		memcpy(precip_own.inputs_rect, visibility.kept.full_rectangle, sizeof(precip_own.inputs_rect));
		memset(precip_own.params, 0, sizeof(precip_own.params));
		precip_own.params[3] = (linear_target ? 1u : 0u) | (src_is_rr ? 2u : 0u);

		if (weather_half_ready)
		{
			int half_written = LT2_WEATHER_HALF_SLOT;
			int target_written = LT2_IMAGE_OWN_EFFECTS + 1;
			int weather_half_async_done = visibility.async_weather_valid &&
				visibility.async_weather_frame == xgpu_vulkan_frame_number() &&
				memcmp(rect, visibility.async_weather_rect, sizeof(rect)) == 0 &&
				weather_half_w == visibility.async_weather_half_w &&
				weather_half_h == visibility.async_weather_half_h;
			int half_ok;

			precip_own.params[0] = 1u;
			precip_own.params[1] = weather_half_w;
			precip_own.params[2] = weather_half_h;
			if (weather_half_async_done)
				half_ok = 1;
			else
			{
				precip_groups[0] = (weather_half_w + 7u) / 8u;
				precip_groups[1] = (weather_half_h + 7u) / 8u;
				precip_groups[2] = 1u;
				half_ok = xgpu_vulkan_lt2_dispatch(&visibility.kept, "lt2_weather_precip.comp", precip_groups,
					&precip_own, sizeof(precip_own), &half_written, 1);
			}
			if (half_ok)
			{
				precip_groups[0] = (vp_w + 7u) / 8u;
				precip_groups[1] = (vp_h + 7u) / 8u;
				precip_groups[2] = 1u;
				weather_ok = xgpu_vulkan_lt2_dispatch(&visibility.kept, "lt2_weather_precip_upsample.comp",
					precip_groups, &precip_own, sizeof(precip_own), &target_written, 1);
			}
			if (!weather_ok)
				weather_half_ready = 0;
		}
		if (!weather_half_ready)
		{
			int precip_written = LT2_IMAGE_OWN_EFFECTS + 1;

			precip_own.params[0] = 0u;
			precip_own.params[1] = 0u;
			precip_own.params[2] = 0u;
			precip_groups[0] = (vp_w + 7u) / 8u;
			precip_groups[1] = (vp_h + 7u) / 8u;
			precip_groups[2] = 1u;
			weather_ok = xgpu_vulkan_lt2_dispatch(&visibility.kept, "lt2_weather_precip.comp", precip_groups,
				&precip_own, sizeof(precip_own), &precip_written, 1);
		}
		if (weather_ok)
		{
			ok = 1;
			src_is_rr = 0;
		}
	}
	/* Procedural 3D raymarched volumetric explosions & refractive shockwaves:
	 * runs right after weather and BEFORE bloom so glowing fireball cores & shockwave rims
	 * feed naturally into the 5-mip optical HDR bloom pyramid (0 GPU cost when blast_count == 0). */
	if (blasts_ready)
	{
		struct
		{
			int32_t corners[4];
			int32_t inputs_rect[4];
			int32_t dispatch_rect[4];
		} blasts_own;
		uint32_t blasts_groups[3];

		memcpy(blasts_own.corners, rect, sizeof(rect));
		memcpy(blasts_own.inputs_rect, visibility.kept.full_rectangle, sizeof(blasts_own.inputs_rect));
		if (blasts_half_ready && blasts_half_rect[2] > blasts_half_rect[0] && blasts_half_rect[3] > blasts_half_rect[1])
		{
			int half_written = LT2_WEATHER_HALF_SLOT;
			int target_written = LT2_IMAGE_OWN_EFFECTS + 1;
			int half_ok;

			xgpu_vulkan_lt2_set_image(&visibility.kept, LT2_WEATHER_HALF_SLOT, visibility.blasts_half);
			if (blasts_half_async_done)
				half_ok = 1;
			else
			{
				memcpy(blasts_own.dispatch_rect, blasts_half_rect, sizeof(blasts_half_rect));
				blasts_groups[0] = (uint32_t)(blasts_half_rect[2] - blasts_half_rect[0] + 7) / 8u;
				blasts_groups[1] = (uint32_t)(blasts_half_rect[3] - blasts_half_rect[1] + 7) / 8u;
				blasts_groups[2] = 1u;
				half_ok = xgpu_vulkan_lt2_dispatch(&visibility.kept, "lt2_volumetric_blasts.comp", blasts_groups,
					&blasts_own, sizeof(blasts_own), &half_written, 1);
			}
			if (half_ok)
			{
				memcpy(blasts_own.dispatch_rect, blasts_rect, sizeof(blasts_rect));
				blasts_groups[0] = (uint32_t)(blasts_rect[2] - blasts_rect[0] + 7) / 8u;
				blasts_groups[1] = (uint32_t)(blasts_rect[3] - blasts_rect[1] + 7) / 8u;
				blasts_groups[2] = 1u;
				blasts_ok = xgpu_vulkan_lt2_dispatch(&visibility.kept, "lt2_volumetric_blasts_upsample.comp",
					blasts_groups, &blasts_own, sizeof(blasts_own), &target_written, 1);
			}
		}
		else
		{
			int blasts_written = LT2_IMAGE_OWN_EFFECTS + 1;

			memcpy(blasts_own.dispatch_rect, blasts_rect, sizeof(blasts_rect));
			blasts_groups[0] = (uint32_t)(blasts_rect[2] - blasts_rect[0] + 7) / 8u;
			blasts_groups[1] = (uint32_t)(blasts_rect[3] - blasts_rect[1] + 7) / 8u;
			blasts_groups[2] = 1u;
			blasts_ok = xgpu_vulkan_lt2_dispatch(&visibility.kept, "lt2_volumetric_blasts.comp", blasts_groups,
				&blasts_own, sizeof(blasts_own), &blasts_written, 1);
		}
		if (blasts_ok)
			ok = 1;
	}
	/* Unified GPU 3D emissive & volumetric effects (plasma orbs/bolts, beams/tracers,
	 * volumetric smoke contrails, and procedural 3D electric arcs): runs at native resolution
	 * right after blasts and BEFORE bloom so incandescent cores feed directly into optical HDR
	 * bloom with zero DLSS-RR/FSR4 smearing (0 GPU cost when vol_effect_count == 0). */
	if (vol_effects_ready)
	{
		struct
		{
			int32_t corners[4];
			int32_t inputs_rect[4];
			uint32_t params[4];
		} vol_own;
		uint32_t vol_groups[3];
		int vol_written = LT2_IMAGE_OWN_EFFECTS + 1;
		int32_t in_w = visibility.kept.full_rectangle[2] - visibility.kept.full_rectangle[0];
		int32_t in_h = visibility.kept.full_rectangle[3] - visibility.kept.full_rectangle[1];
		int upscaled = in_w > 0 && in_h > 0 && ((uint32_t)in_w != vp_w || (uint32_t)in_h != vp_h);
		float jitter_ndc[2] = { 0.0f, 0.0f };

		/* Post-RR / post-FSR upscaled output (e.g. 4K target over 1080p/1440p render-res
		 * LT2_IMAGE_FULL_INPUTS): pass the render pass's exact NDC jitter offset from
		 * kept_camera so lt2_volumetric_effects.comp dejitters both its depth taps and
		 * its 3D camera rays to match the unjittered output. Native 1:1 stays exact. */
		if (upscaled && visibility.kept_camera_valid)
		{
			const float *middle = visibility.kept_camera[1];
			const float *right = visibility.kept_camera[2];
			const float *down = visibility.kept_camera[3];
			float r2 = right[0] * right[0] + right[1] * right[1] + right[2] * right[2];
			float d2 = down[0] * down[0] + down[1] * down[1] + down[2] * down[2];
			float max_jx = 2.0f / (float)in_w;
			float max_jy = 2.0f / (float)in_h;
			float jx = r2 > 1.0e-12f ?
				-(middle[0] * right[0] + middle[1] * right[1] + middle[2] * right[2]) / r2 : 0.0f;
			float jy = d2 > 1.0e-12f ?
				-(middle[0] * down[0] + middle[1] * down[1] + middle[2] * down[2]) / d2 : 0.0f;

			if (jx == jx && fabsf(jx) <= max_jx)
				jitter_ndc[0] = jx;
			if (jy == jy && fabsf(jy) <= max_jy)
				jitter_ndc[1] = jy;
		}
		memcpy(vol_own.corners, rect, sizeof(rect));
		memcpy(vol_own.inputs_rect, visibility.kept.full_rectangle, sizeof(vol_own.inputs_rect));
		memset(vol_own.params, 0, sizeof(vol_own.params));
		vol_own.params[0] = (linear_target ? 1u : 0u) | (upscaled ? 2u : 0u);
		memcpy(&vol_own.params[1], &jitter_ndc[0], sizeof(float));
		memcpy(&vol_own.params[2], &jitter_ndc[1], sizeof(float));
		vol_groups[0] = (vp_w + 7u) / 8u;
		vol_groups[1] = (vp_h + 7u) / 8u;
		vol_groups[2] = 1u;
		vol_effects_ok = xgpu_vulkan_lt2_dispatch(&visibility.kept, "lt2_volumetric_effects.comp", vol_groups,
			&vol_own, sizeof(vol_own), &vol_written, 1);
		if (vol_effects_ok)
			ok = 1;
	}
	if (has_sun && visibility.sun_enabled > 0 && visibility.sun_buffer)
	{
		xgpu_vulkan_lt2_set_buffer(&visibility.kept, VISIBILITY_COUNTS, visibility.sun_buffer);
		if (visibility.async_sun_vis_valid && visibility.async_sun_vis_frame == xgpu_vulkan_frame_number())
			sun_ok = 1;
		else
		{
			memset(vis_own, 0, sizeof(vis_own));
			vis_own[0] = visibility.sun_reset ? 1u : 0u;
			visibility.sun_reset = 0;
			sun_ok = xgpu_vulkan_lt2_dispatch(&visibility.kept, "lt2_pt_sun_vis.comp", vis_groups,
				vis_own, sizeof(vis_own), &vis_written, 1);
		}
	}
	visibility.async_sun_vis_valid = 0;
	visibility.async_weather_valid = 0;
	visibility.async_blasts_valid = 0;

	if (bloom_ok)
	{
		int spd_ok = PT_BLOOM_MIPS == 5 && visibility.bloom_w[0] >= 16u && visibility.bloom_h[0] >= 16u &&
			visibility.bloom_w[1] == ((visibility.bloom_w[0] + 1u) >> 1) && visibility.bloom_h[1] == ((visibility.bloom_h[0] + 1u) >> 1) &&
			visibility.bloom_w[2] == ((visibility.bloom_w[1] + 1u) >> 1) && visibility.bloom_h[2] == ((visibility.bloom_h[1] + 1u) >> 1) &&
			visibility.bloom_w[3] == ((visibility.bloom_w[2] + 1u) >> 1) && visibility.bloom_h[3] == ((visibility.bloom_h[2] + 1u) >> 1) &&
			visibility.bloom_w[4] == ((visibility.bloom_w[3] + 1u) >> 1) && visibility.bloom_h[4] == ((visibility.bloom_h[3] + 1u) >> 1);
		int post_fx_modified = weather_ok || blasts_ok || vol_effects_ok;
		int use_folded_mip0 = 0;
		int use_folded_prefilter = 0;
		int use_pre_upscale = 0;

		if (spd_ok && linear_target && !src_is_rr && !post_fx_modified && bloom_fold_host_enabled())
		{
			uint64_t fnum = xgpu_vulkan_frame_number();

			if (visibility.bloom_mip0_valid && visibility.bloom_mip0_written_tracked &&
				visibility.bloom_mip0_frame == fnum && visibility.bloom_mip0_target == target &&
				visibility.bloom_mip0_image != NULL)
			{
				if (visibility.bloom_mip0_direct &&
					visibility.bloom_mip0_image == visibility.bloom_mips[0] &&
					visibility.bloom_mip0_w == visibility.bloom_w[0] &&
					visibility.bloom_mip0_h == visibility.bloom_h[0])
				{
					use_folded_mip0 = 1;
				}
				else if (!visibility.bloom_mip0_direct &&
					visibility.bloom_mip0_image == visibility.bloom_producer &&
					visibility.bloom_mip0_w >= visibility.bloom_w[0] &&
					visibility.bloom_mip0_h >= visibility.bloom_h[0])
				{
					use_folded_prefilter = 1;
				}
			}
			else if (visibility.bloom_pre_upscale_valid &&
				visibility.bloom_pre_upscale_frame == fnum &&
				visibility.bloom_pre_upscale_dst == target &&
				visibility.bloom_pre_upscale_src != NULL &&
				visibility.bloom_pre_upscale_src != target)
			{
				uint32_t pu_w = (uint32_t)(visibility.bloom_pre_upscale_rect[2] - visibility.bloom_pre_upscale_rect[0]);
				uint32_t pu_h = (uint32_t)(visibility.bloom_pre_upscale_rect[3] - visibility.bloom_pre_upscale_rect[1]);

				if (pu_w >= visibility.bloom_w[0] && pu_h >= visibility.bloom_h[0] &&
					(pu_w < vp_w || pu_h < vp_h))
					use_pre_upscale = 1;
			}
		}

		if (spd_ok)
		{
			struct
			{
				int32_t src_rect[4];
				int32_t dst_size[4];
				uint32_t params[4];
			} down_own;
			uint32_t groups[3];
			int written[5] = {
				PT_BLOOM_SLOT_BASE + 0, PT_BLOOM_SLOT_BASE + 1, PT_BLOOM_SLOT_BASE + 2,
				PT_BLOOM_SLOT_BASE + 3, PT_BLOOM_SLOT_BASE + 4
			};
			const char *bloom_key;
			int written_offset = 0;
			int written_count = 5;

			memset(&down_own, 0, sizeof(down_own));
			down_own.dst_size[0] = (int32_t)visibility.bloom_w[0];
			down_own.dst_size[1] = (int32_t)visibility.bloom_h[0];
			down_own.params[2] = (uint32_t)PT_BLOOM_SLOT_BASE;
			down_own.params[3] = linear_target ? 1u : 0u;

			if (use_folded_mip0)
			{
				/* Tier 1 direct: ReBLUR final pass already wrote bloom_mips[0]; read mip 0
				 * via 4-byte texelFetch and emit mips 1..4 only (zero full-res HDR read). */
				bloom_key = "lt2_pt_bloom_down.comp@3";
				down_own.params[0] = 3u;
				down_own.params[1] = (uint32_t)PT_BLOOM_SLOT_BASE;
				written_offset = 1;
				written_count = 4;
			}
			else if (use_folded_prefilter)
			{
				/* Tier 1 resampled (e.g. 720p+FSR): resample pre-filtered bloom_producer
				 * (640x360 R11G11B10F) into mip 0..4 in one SPD pass (zero full-res HDR read). */
				xgpu_vulkan_lt2_set_image(&visibility.kept, LT2_IMAGE_OWN_EFFECTS + 7, visibility.bloom_producer);
				bloom_key = "lt2_pt_bloom_down.comp@4";
				down_own.src_rect[2] = (int32_t)visibility.bloom_mip0_w;
				down_own.src_rect[3] = (int32_t)visibility.bloom_mip0_h;
				down_own.params[0] = 4u;
				down_own.params[1] = (uint32_t)(LT2_IMAGE_OWN_EFFECTS + 7);
			}
			else if (use_pre_upscale)
			{
				/* Tier 2 (FSR frames with forward transparents/water/glass/shields): read
				 * MALL-hot render-res linear-HDR target instead of 2.25x larger display target. */
				xgpu_vulkan_lt2_set_image(&visibility.kept, LT2_IMAGE_OWN_EFFECTS + 7, visibility.bloom_pre_upscale_src);
				bloom_key = "lt2_pt_bloom_down.comp@2";
				memcpy(down_own.src_rect, visibility.bloom_pre_upscale_rect, sizeof(down_own.src_rect));
				down_own.params[0] = 2u;
				down_own.params[1] = (uint32_t)(LT2_IMAGE_OWN_EFFECTS + 7);
			}
			else
			{
				/* Tier 3 fallback: full display-resolution Karis SPD (explosions/blasts/
				 * vol_effects/weather, native transparents, or NVIDIA DLSS-RR). */
				bloom_key = linear_target
					? (src_is_rr ? "lt2_pt_bloom_down.comp@2" : "lt2_pt_bloom_down.comp@1")
					: "lt2_pt_bloom_down.comp";
				memcpy(down_own.src_rect, rect, sizeof(rect));
				down_own.params[0] = 2u;
				down_own.params[1] = (uint32_t)(src_is_rr ? (LT2_IMAGE_OWN_EFFECTS + 7) : (LT2_IMAGE_OWN_EFFECTS + 1));
			}

			groups[0] = (visibility.bloom_w[0] + 15u) / 16u;
			groups[1] = (visibility.bloom_h[0] + 15u) / 16u;
			groups[2] = 1u;
			bloom_ok = xgpu_vulkan_lt2_dispatch(&visibility.kept, bloom_key, groups,
				&down_own, sizeof(down_own), written + written_offset, written_count);
		}
		else
		for (k = 0; k < PT_BLOOM_MIPS && bloom_ok; k++)
		{
			struct
			{
				int32_t src_rect[4];
				int32_t dst_size[4];
				uint32_t params[4];
			} down_own;
			uint32_t groups[3];
			int written = PT_BLOOM_SLOT_BASE + k;

			memset(&down_own, 0, sizeof(down_own));
			if (k == 0)
				memcpy(down_own.src_rect, rect, sizeof(rect));
			else
			{
				down_own.src_rect[2] = (int32_t)visibility.bloom_w[k - 1];
				down_own.src_rect[3] = (int32_t)visibility.bloom_h[k - 1];
			}
			down_own.dst_size[0] = (int32_t)visibility.bloom_w[k];
			down_own.dst_size[1] = (int32_t)visibility.bloom_h[k];
			down_own.params[0] = k == 0 ? 1u : 0u;
			down_own.params[1] = k == 0 ?
				(uint32_t)(src_is_rr ? (LT2_IMAGE_OWN_EFFECTS + 7) : (LT2_IMAGE_OWN_EFFECTS + 1)) :
				(uint32_t)(PT_BLOOM_SLOT_BASE + k - 1);
			down_own.params[2] = (uint32_t)(PT_BLOOM_SLOT_BASE + k);
			down_own.params[3] = (k == 0 && linear_target) ? 1u : 0u;
			groups[0] = (visibility.bloom_w[k] + 15u) / 16u;
			groups[1] = (visibility.bloom_h[k] + 15u) / 16u;
			groups[2] = 1u;
			bloom_ok = xgpu_vulkan_lt2_dispatch(&visibility.kept, "lt2_pt_bloom_down.comp", groups,
				&down_own, sizeof(down_own), &written, 1);
		}
		if (spd_ok && visibility.bloom_w[2] >= 16u && visibility.bloom_h[2] >= 16u &&
			visibility.bloom_w[4] >= 1u && visibility.bloom_h[4] >= 1u)
		{
			/* Wave 47C: Fused 2-level LDS 4-tap bilinear tent upsample:
			 * Pass 1 (k = 2): mip 4 -> mip 3 (in LDS) -> mip 2
			 * Pass 2 (k = 0): mip 2 -> mip 1 (in LDS) -> mip 0
			 * Cuts upsample dispatches & GPU pipeline barriers from 4 -> 2 (-50%),
			 * eliminates mip 3 & mip 1 VRAM write+read round-trips, and cuts TMU
			 * texture fetches by 79.5% vs 4x 9-tap tent. */
			for (k = PT_BLOOM_MIPS - 3; k >= 0 && bloom_ok; k -= 2)
			{
				struct
				{
					int32_t dst_size[4];
					uint32_t params[4];
				} up_own;
				uint32_t groups[3];
				int written = PT_BLOOM_SLOT_BASE + k;

				memset(&up_own, 0, sizeof(up_own));
				up_own.dst_size[0] = (int32_t)visibility.bloom_w[k];
				up_own.dst_size[1] = (int32_t)visibility.bloom_h[k];
				up_own.dst_size[2] = (int32_t)visibility.bloom_w[k + 1];
				up_own.dst_size[3] = (int32_t)visibility.bloom_h[k + 1];
				up_own.params[0] = (uint32_t)k;
				up_own.params[1] = (uint32_t)(PT_BLOOM_SLOT_BASE + k + 2);
				up_own.params[2] = (uint32_t)(PT_BLOOM_SLOT_BASE + k);
				up_own.params[3] = 1u;
				groups[0] = (visibility.bloom_w[k] + 15u) / 16u;
				groups[1] = (visibility.bloom_h[k] + 15u) / 16u;
				groups[2] = 1u;
				bloom_ok = xgpu_vulkan_lt2_dispatch(&visibility.kept, "lt2_pt_bloom_up.comp", groups,
					&up_own, sizeof(up_own), &written, 1);
			}
		}
		else
		for (k = PT_BLOOM_MIPS - 2; k >= 0 && bloom_ok; k--)
		{
			struct
			{
				int32_t dst_size[4];
				uint32_t params[4];
			} up_own;
			uint32_t groups[3];
			int written = PT_BLOOM_SLOT_BASE + k;

			memset(&up_own, 0, sizeof(up_own));
			up_own.dst_size[0] = (int32_t)visibility.bloom_w[k];
			up_own.dst_size[1] = (int32_t)visibility.bloom_h[k];
			up_own.params[0] = (uint32_t)k;
			up_own.params[1] = (uint32_t)(PT_BLOOM_SLOT_BASE + k + 1);
			up_own.params[2] = (uint32_t)(PT_BLOOM_SLOT_BASE + k);
			up_own.params[3] = 0u;
			groups[0] = (visibility.bloom_w[k] + 15u) / 16u;
			groups[1] = (visibility.bloom_h[k] + 15u) / 16u;
			groups[2] = 1u;
			bloom_ok = xgpu_vulkan_lt2_dispatch(&visibility.kept, "lt2_pt_bloom_up.comp", groups,
				&up_own, sizeof(up_own), &written, 1);
		}
	}

	if (sun_ok || bloom_ok || linear_target || tone_map_on)
	{
		int flare_dispatched;
		int sdr_neutral = pure_linear && !src_is_rr && tone_map_on && hdr &&
			hdr[0] > 1.5f && !(hdr[1] * paper_nits >= 250.0f);
		uint32_t flare_spec = 1u |
			(sdr_neutral ? 2u : 0u) |
			(sun_ok ? 4u : 0u) |
			(bloom_ok ? 8u : 0u);
		char flare_key[48];

		snprintf(flare_key, sizeof(flare_key), "lt2_pt_sun_flare.comp@%x", flare_spec);
		memset(&flare_own, 0, sizeof(flare_own));
		memcpy(flare_own.corners, rect, sizeof(rect));
		flare_own.flags[0] = bloom_ok ? 1u : 0u;
		flare_own.flags[1] = sun_ok ? 1u : 0u;
		flare_own.flags[2] = (linear_target ? 1u : 0u) | (src_is_rr ? 2u : 0u) |
			(tone_map_on ? 4u : 0u) | (pure_linear ? 8u : 0u);
		if (tone_map_on)
		{
			memcpy(flare_own.hdr, hdr, sizeof(flare_own.hdr));
			flare_own.paper[0] = paper_nits;
			flare_own.paper[1] = 1.0f;
		}
		flare_groups[0] = (uint32_t)(rect[2] - rect[0] + 7) / 8u;
		flare_groups[1] = (uint32_t)(rect[3] - rect[1] + 7) / 8u;
		flare_groups[2] = 1u;
		flare_dispatched = xgpu_vulkan_lt2_dispatch(&visibility.kept, flare_key, flare_groups,
			&flare_own, sizeof(flare_own), &flare_written, 1);
		ok |= flare_dispatched;
		if (flare_dispatched && tone_map_on && tone_mapped)
			*tone_mapped = 1;
	}
	xgpu_vulkan_lt2_section_end();
	xgpu_vulkan_lt2_set_image(&visibility.kept, LT2_IMAGE_OWN_EFFECTS + 1, NULL);
	xgpu_vulkan_lt2_set_image(&visibility.kept, LT2_IMAGE_OWN_EFFECTS + 7, NULL);
	xgpu_vulkan_lt2_set_image(&visibility.kept, LT2_WEATHER_HALF_SLOT, NULL);
	if (blasts_ready)
		xgpu_vulkan_lt2_set_buffer(&visibility.kept, LT2_BUFFER_FRAME, NULL);
	for (k = 0; k < PT_BLOOM_MIPS; k++)
		xgpu_vulkan_lt2_set_image(&visibility.kept, PT_BLOOM_SLOT_BASE + k, NULL);
	xgpu_vulkan_lt2_effects_slots(&visibility.kept);
	xgpu_vulkan_pass_owner(NULL);
	xgpu_vulkan_lt2_bloom_invalidate_mip0();
	if (ok)
	{
		visibility.sun_frame = xgpu_vulkan_frame_number();
		if (sun_ok && !visibility.sun_said)
		{
			visibility.sun_said = 1;
			host_logf(HOST_LOG_INFO, "vulkan: lt2: procedural HDR optical sun corona & lens flare active");
		}
		if (bloom_ok && !visibility.bloom_said)
		{
			visibility.bloom_said = 1;
			host_logf(HOST_LOG_INFO, "vulkan: lt2: native-res linear-HDR optical emissive bloom pyramid active (%d mips)",
				PT_BLOOM_MIPS);
		}
		if (weather_ok && weather_half_ready && !visibility.weather_half_said)
		{
			visibility.weather_half_said = 1;
			host_logf(HOST_LOG_INFO, "vulkan: lt2: half-resolution depth-aware bilateral volumetric weather active "
				"(%ux%u -> %ux%u)", weather_half_w, weather_half_h, vp_w, vp_h);
		}
		if (blasts_ok && !visibility.blasts_said)
		{
			visibility.blasts_said = 1;
			host_logf(HOST_LOG_INFO, "vulkan: lt2: procedural 3D volumetric explosions & refractive shockwaves active");
		}
		if (vol_effects_ok && !visibility.vol_effects_said)
		{
			visibility.vol_effects_said = 1;
			host_logf(HOST_LOG_INFO, "vulkan: lt2: unified GPU 3D emissive & volumetric effects active");
		}
	}
	return ok;
}

int xgpu_vulkan_lt2_sun_flare(struct xgpu_vulkan_image *target, const int32_t corners[4])
{
	return xgpu_vulkan_lt2_sun_flare_hdr(target, corners, NULL, 0.0f, NULL);
}
