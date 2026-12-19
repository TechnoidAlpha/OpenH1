/*
XGPU_VULKAN_LT_SKY_ATMO.C

Track 2: Hybrid Physical Atmosphere & Volumetric Cloud Skybox + Unified PT Sky Radiance.

Pipeline per frame when active:
  Phase 1 (xgpu_vulkan_lt_sky_atmo_prepare_luts, before PT trace & volume grid):
    1. Upload 128-byte struct xgpu_world_rt_sky_atmo into LT2_BUFFER_SKY_ATMO (slot 25).
    2. If sky_gen or scattering params changed:
         - lt2_sky_atmo_transmittance.comp (256x64 RGBA16F -> LT2_IMAGE_SKY_TRANSMITTANCE)
         - lt2_sky_atmo_multiscatter.comp  (32x32  RGBA16F -> LT2_IMAGE_SKY_MULTISCATTER)
         (0.00 ms steady-state!)
    3. If sky_gen or sun/mood params changed:
         - lt2_sky_atmo_view.comp          (256x128 RGBA16F -> LT2_IMAGE_SKY_VIEW, ~0.03 ms)
    4. If sky_gen / raw sky capture changed, cut, or every 8 frames with drifting clouds:
         - lt2_sky_atmo_env.comp           (1024x1024 -> LT2_IMAGE_SKY_MIP + LT2_IMAGE_SKY)
         - hardware mip chain + SH/alias table rebuild on sky_gen/capture change.
  Phase 2 (xgpu_vulkan_lt_sky_atmo_compose, before PT/LT2 compose):
    5. lt2_sky_clouds.comp (half-res RGBA16F -> LT2_IMAGE_SKY_CLOUDS; shared-memory indoor skip)
    6. lt2_sky_compose.comp (full-res sky pixels -> LT2_IMAGE_COMPOSE_OUT:
         Hillaire sky + solar disk + preserved celestials behind T_atmo +
         volumetric clouds in front of celestials + preserved foreground scenery).
*/

#include "xgpu_vulkan_lt_sky_atmo.h"
#include "xgpu_vulkan_lt.h"
#include "xgpu_vulkan_lt2.h"
#include "host.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define SKY_ATMO_TRANS_W 256u
#define SKY_ATMO_TRANS_H 64u
#define SKY_ATMO_MS_W 32u
#define SKY_ATMO_MS_H 32u
#define SKY_ATMO_VIEW_W 256u
#define SKY_ATMO_VIEW_H 128u
#define SKY_ATMO_ENV_SIZE 1024u
#define SKY_ATMO_CLOUD_NOISE_SIZE 512u

static struct
{
	struct xgpu_world_rt_sky_atmo params;
	struct xgpu_world_rt_sky_atmo baked_params;
	int active;
	int env_override; /* 0 = unchecked, 1 = enabled, -1 = disabled by HALO_RT_PHYSICAL_SKY=0 */
	unsigned generation;
	unsigned reloads;
	int lut_valid;
	int view_valid;
	int cloud_noise_valid;
	int clouds_parity;
	int clouds_hist_valid;
	uint32_t clouds_w;
	uint32_t clouds_h;
	uint64_t env_capture_gen;
	uint32_t env_sky_gen;
	uint64_t env_last_frame;
	uint64_t frame_counter;
	int env_tables_valid;
	int logged;

	struct xgpu_vulkan_buffer *buf;
	struct xgpu_vulkan_image *transmittance;
	struct xgpu_vulkan_image *multiscatter;
	struct xgpu_vulkan_image *sky_view;
	struct xgpu_vulkan_image *clouds[2];
	struct xgpu_vulkan_image *cloud_noise;

	/* Frame-scoped pointers owned by xgpu_vulkan_stream.c (not freed here) */
	struct xgpu_vulkan_image *celestial;
	struct xgpu_vulkan_image *scenery;
	int has_celestial;
	int has_scenery;
} atmo;

static void sky_atmo_check_env(void)
{
	if (!atmo.env_override)
	{
		const char *env = getenv("HALO_RT_PHYSICAL_SKY");
		atmo.env_override = (env && env[0] == '0') ? -1 : 1;
	}
}

static void sky_atmo_reset_gpu(void)
{
	xgpu_vulkan_lt2_buffer_free(atmo.buf);
	xgpu_vulkan_lt2_image_free(atmo.transmittance);
	xgpu_vulkan_lt2_image_free(atmo.multiscatter);
	xgpu_vulkan_lt2_image_free(atmo.sky_view);
	xgpu_vulkan_lt2_image_free(atmo.clouds[0]);
	xgpu_vulkan_lt2_image_free(atmo.clouds[1]);
	xgpu_vulkan_lt2_image_free(atmo.cloud_noise);
	atmo.buf = NULL;
	atmo.transmittance = NULL;
	atmo.multiscatter = NULL;
	atmo.sky_view = NULL;
	atmo.clouds[0] = NULL;
	atmo.clouds[1] = NULL;
	atmo.cloud_noise = NULL;
	atmo.lut_valid = 0;
	atmo.view_valid = 0;
	atmo.cloud_noise_valid = 0;
	atmo.clouds_parity = 0;
	atmo.clouds_hist_valid = 0;
	atmo.clouds_w = 0;
	atmo.clouds_h = 0;
	atmo.env_tables_valid = 0;
	atmo.env_capture_gen = 0;
	atmo.env_sky_gen = 0;
}

static int sky_atmo_medium_changed(const struct xgpu_world_rt_sky_atmo *a,
	const struct xgpu_world_rt_sky_atmo *b)
{
	return a->sky_gen != b->sky_gen ||
		fabsf(a->rayleigh_scale - b->rayleigh_scale) > 1.0e-4f ||
		fabsf(a->mie_scale - b->mie_scale) > 1.0e-4f ||
		fabsf(a->ozone_scale - b->ozone_scale) > 1.0e-4f;
}

static int sky_atmo_view_changed(const struct xgpu_world_rt_sky_atmo *a,
	const struct xgpu_world_rt_sky_atmo *b)
{
	return a->enabled_flags != b->enabled_flags ||
		a->sky_gen != b->sky_gen ||
		fabsf(a->night_factor - b->night_factor) > 1.0e-4f ||
		fabsf(a->sun_dir[0] - b->sun_dir[0]) > 1.0e-4f ||
		fabsf(a->sun_dir[1] - b->sun_dir[1]) > 1.0e-4f ||
		fabsf(a->sun_dir[2] - b->sun_dir[2]) > 1.0e-4f ||
		fabsf(a->sun_color[0] - b->sun_color[0]) > 1.0e-4f ||
		fabsf(a->sun_color[1] - b->sun_color[1]) > 1.0e-4f ||
		fabsf(a->sun_color[2] - b->sun_color[2]) > 1.0e-4f ||
		fabsf(a->ambient_tint[0] - b->ambient_tint[0]) > 1.0e-4f ||
		fabsf(a->ambient_tint[1] - b->ambient_tint[1]) > 1.0e-4f ||
		fabsf(a->ambient_tint[2] - b->ambient_tint[2]) > 1.0e-4f ||
		fabsf(a->ambient_power - b->ambient_power) > 1.0e-4f ||
		fabsf(a->horizon_fog_color[0] - b->horizon_fog_color[0]) > 1.0e-4f ||
		fabsf(a->horizon_fog_color[1] - b->horizon_fog_color[1]) > 1.0e-4f ||
		fabsf(a->horizon_fog_color[2] - b->horizon_fog_color[2]) > 1.0e-4f ||
		fabsf(a->fog_density - b->fog_density) > 1.0e-4f ||
		fabsf(a->mie_g - b->mie_g) > 1.0e-4f;
}

void xgpu_vulkan_lt_sky_atmo_set(const struct xgpu_world_rt_sky_atmo *params)
{
	sky_atmo_check_env();
	if (!params || (params->enabled_flags & XGPU_WORLD_RT_SKY_ATMO_FLAG_ON) == 0u || atmo.env_override < 0)
	{
		memset(&atmo.params, 0, sizeof(atmo.params));
		atmo.active = 0;
		atmo.has_celestial = 0;
		atmo.has_scenery = 0;
		atmo.logged = 0;
		return;
	}
	if (!atmo.active || sky_atmo_medium_changed(params, &atmo.baked_params))
	{
		atmo.lut_valid = 0;
		atmo.view_valid = 0;
		atmo.env_tables_valid = 0;
		atmo.clouds_hist_valid = 0;
	}
	else if (sky_atmo_view_changed(params, &atmo.baked_params))
	{
		atmo.view_valid = 0;
		atmo.env_tables_valid = 0;
		atmo.clouds_hist_valid = 0;
	}
	atmo.params = *params;
	atmo.active = 1;
	if (!atmo.logged)
	{
		atmo.logged = 1;
		host_logf(HOST_LOG_INFO,
			"vulkan: physical sky atmosphere active (flags=0x%x gen=%u night=%.2f clouds=%.2f sun=(%.2f,%.2f,%.2f))",
			(unsigned)params->enabled_flags, (unsigned)params->sky_gen, params->night_factor,
			params->cloud_coverage, params->sun_dir[0], params->sun_dir[1], params->sun_dir[2]);
	}
}

int xgpu_vulkan_lt_sky_atmo_active(void)
{
	sky_atmo_check_env();
	return atmo.active && atmo.env_override > 0;
}

float xgpu_vulkan_lt_sky_atmo_night_factor(void)
{
	return xgpu_vulkan_lt_sky_atmo_active() ? atmo.params.night_factor : 1.0f;
}

void xgpu_vulkan_lt_sky_atmo_set_layers(struct xgpu_vulkan_image *celestial,
	struct xgpu_vulkan_image *scenery, int has_celestial, int has_scenery)
{
	atmo.celestial = celestial;
	atmo.scenery = scenery;
	atmo.has_celestial = has_celestial ? 1 : 0;
	atmo.has_scenery = has_scenery ? 1 : 0;
}

void xgpu_vulkan_lt_sky_atmo_prepare(void)
{
	xgpu_vulkan_lt2_kernel_prepare("lt2_sky_atmo_transmittance.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_sky_atmo_multiscatter.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_sky_atmo_cloud_noise.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_sky_atmo_view.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_sky_clouds.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_sky_compose.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_sky_atmo_env.comp");
}

void xgpu_vulkan_lt_sky_atmo_prepare_luts(struct xgpu_vulkan_lt2_frame *frame)
{
	unsigned gen = xgpu_vulkan_lt_kernels_generation();
	unsigned reloads = xgpu_vulkan_lt_shaders_reloads();
	struct xgpu_world_rt_sky_atmo uploaded;
	int need_lut, need_view, need_env, need_tables;
	uint64_t cap_gen;

	if (!frame)
		return;
	if (atmo.generation != gen)
	{
		sky_atmo_reset_gpu();
		atmo.generation = gen;
	}
	if (atmo.reloads != reloads)
	{
		atmo.reloads = reloads;
		atmo.lut_valid = 0;
		atmo.view_valid = 0;
		atmo.cloud_noise_valid = 0;
		atmo.clouds_hist_valid = 0;
		atmo.env_tables_valid = 0;
	}
	if (!xgpu_vulkan_lt_sky_atmo_active())
	{
		/* Leave LT2_BUFFER_SKY_ATMO unbound (stand-in zeros) so classic passthrough costs 0 */
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_SKY_ATMO, NULL);
		return;
	}

	if (!atmo.buf)
		atmo.buf = xgpu_vulkan_lt2_buffer((uint32_t)sizeof(struct xgpu_world_rt_sky_atmo));
	atmo.transmittance = xgpu_vulkan_lt2_image(atmo.transmittance, XGPU_VULKAN_FORMAT_RGBA16F,
		SKY_ATMO_TRANS_W, SKY_ATMO_TRANS_H);
	atmo.multiscatter = xgpu_vulkan_lt2_image(atmo.multiscatter, XGPU_VULKAN_FORMAT_RGBA16F,
		SKY_ATMO_MS_W, SKY_ATMO_MS_H);
	atmo.sky_view = xgpu_vulkan_lt2_image(atmo.sky_view, XGPU_VULKAN_FORMAT_RGBA16F,
		SKY_ATMO_VIEW_W, SKY_ATMO_VIEW_H);
	xgpu_vulkan_image_async_hint(1);
	atmo.cloud_noise = xgpu_vulkan_lt2_image(atmo.cloud_noise, XGPU_VULKAN_FORMAT_RGBA8,
		SKY_ATMO_CLOUD_NOISE_SIZE, SKY_ATMO_CLOUD_NOISE_SIZE);
	xgpu_vulkan_image_async_hint(0);
	if (!atmo.buf || !atmo.transmittance || !atmo.multiscatter || !atmo.sky_view || !atmo.cloud_noise)
	{
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_SKY_ATMO, NULL);
		return;
	}

	/* Upload smooth monotonic display-rate time for zero-stutter cloud drift */
	uploaded = atmo.params;
	uploaded.time_sec = frame->seconds;
	if (!xgpu_vulkan_lt2_buffer_write(frame, atmo.buf, 0, &uploaded, (uint32_t)sizeof(uploaded)))
	{
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_SKY_ATMO, NULL);
		return;
	}

	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_SKY_ATMO, atmo.buf);
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_SKY_TRANSMITTANCE, atmo.transmittance);
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_SKY_MULTISCATTER, atmo.multiscatter);
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_SKY_VIEW, atmo.sky_view);
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_SKY_CLOUD_NOISE, atmo.cloud_noise);

	if (!atmo.cloud_noise_valid)
	{
		uint32_t cn_groups[3] = {
			(SKY_ATMO_CLOUD_NOISE_SIZE + 7u) / 8u,
			(SKY_ATMO_CLOUD_NOISE_SIZE + 7u) / 8u, 1u
		};
		int w_cn = LT2_IMAGE_SKY_CLOUD_NOISE;

		if (xgpu_vulkan_lt2_dispatch(frame, "lt2_sky_atmo_cloud_noise.comp", cn_groups, NULL, 0, &w_cn, 1))
			atmo.cloud_noise_valid = 1;
	}

	need_lut = !atmo.lut_valid || sky_atmo_medium_changed(&atmo.params, &atmo.baked_params);
	need_view = need_lut || !atmo.view_valid || sky_atmo_view_changed(&atmo.params, &atmo.baked_params);

	if (need_lut)
	{
		uint32_t t_groups[3] = { (SKY_ATMO_TRANS_W + 7u) / 8u, (SKY_ATMO_TRANS_H + 7u) / 8u, 1u };
		uint32_t m_groups[3] = { (SKY_ATMO_MS_W + 7u) / 8u, (SKY_ATMO_MS_H + 7u) / 8u, 1u };
		int w_trans = LT2_IMAGE_SKY_TRANSMITTANCE;
		int w_ms = LT2_IMAGE_SKY_MULTISCATTER;

		if (xgpu_vulkan_lt2_dispatch(frame, "lt2_sky_atmo_transmittance.comp", t_groups, NULL, 0, &w_trans, 1) &&
			xgpu_vulkan_lt2_dispatch(frame, "lt2_sky_atmo_multiscatter.comp", m_groups, NULL, 0, &w_ms, 1))
			atmo.lut_valid = 1;
	}

	if (atmo.lut_valid && need_view)
	{
		uint32_t v_groups[3] = { (SKY_ATMO_VIEW_W + 7u) / 8u, (SKY_ATMO_VIEW_H + 7u) / 8u, 1u };
		int w_view = LT2_IMAGE_SKY_VIEW;

		if (xgpu_vulkan_lt2_dispatch(frame, "lt2_sky_atmo_view.comp", v_groups, NULL, 0, &w_view, 1))
		{
			atmo.view_valid = 1;
			atmo.baked_params = atmo.params;
		}
	}

	/* Refresh unified octahedral radiance map (LT2_IMAGE_SKY_MIP + LT2_IMAGE_SKY)
	   for water, glass, metallic PT reflections & diffuse GI bounce. */
	atmo.frame_counter++;
	cap_gen = xgpu_vulkan_lt_sky_capture_generation();
	need_tables = !atmo.env_tables_valid || need_view || atmo.env_sky_gen != atmo.params.sky_gen ||
		atmo.env_capture_gen != cap_gen || frame->cut;
	need_env = need_tables ||
		((atmo.params.enabled_flags & XGPU_WORLD_RT_SKY_ATMO_FLAG_CLOUDS) != 0u &&
		 (atmo.frame_counter - atmo.env_last_frame) >= 8u);

	if (atmo.view_valid && xgpu_vulkan_lt_sky_ensure_images())
	{
		struct xgpu_vulkan_image *sky_map = xgpu_vulkan_lt_sky_image();
		struct xgpu_vulkan_image *sky_mip = xgpu_vulkan_lt_sky_mip_image();
		struct xgpu_vulkan_image *env_raw = xgpu_vulkan_lt_sky_env_raw_image();

		if (sky_map)
			xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_SKY, sky_map);
		if (sky_mip)
			xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_SKY_MIP, sky_mip);
		if (env_raw)
			xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_SKY_ENV_RAW, env_raw);

		if (need_env && sky_mip)
		{
			uint32_t e_groups[3] = { (SKY_ATMO_ENV_SIZE + 7u) / 8u, (SKY_ATMO_ENV_SIZE + 7u) / 8u, 1u };
			uint32_t own[4] = { (env_raw ? 1u : 0u) | (sky_map ? 2u : 0u), 0u, 0u, 0u };
			int written[2] = { LT2_IMAGE_SKY_MIP, LT2_IMAGE_SKY };
			int wc = sky_map ? 2 : 1;

			if (xgpu_vulkan_lt2_dispatch(frame, "lt2_sky_atmo_env.comp", e_groups, own, sizeof(own), written, wc))
			{
				atmo.env_last_frame = atmo.frame_counter;
				atmo.env_capture_gen = cap_gen;
				atmo.env_sky_gen = atmo.params.sky_gen;
				/* Flush compute writes before hardware mip blit & optional SH/table rebuild */
				xgpu_vulkan_lt2_section_end();
				xgpu_vulkan_image_make_levels(sky_mip, 1);
				if (need_tables && sky_map)
				{
					xgpu_vulkan_lt_sky_rebuild_tables(1);
					atmo.env_tables_valid = 1;
				}
			}
		}
	}
}

void xgpu_vulkan_lt_sky_atmo_compose(struct xgpu_vulkan_lt2_frame *frame,
	struct xgpu_vulkan_image *compose_into, int clear_sky,
	const int32_t full_corners[4], int rr_target)
{
	int32_t fw, fh;
	uint32_t cw, ch;
	int clouds_on;

	if (!frame || !xgpu_vulkan_lt_sky_atmo_active() || !atmo.view_valid || clear_sky)
		return;
	if (!compose_into || !xgpu_vulkan_image_storage(compose_into) || !full_corners)
		return;
	fw = full_corners[2] - full_corners[0];
	fh = full_corners[3] - full_corners[1];
	if (fw <= 0 || fh <= 0)
		return;

	cw = (uint32_t)((fw + 1) / 2);
	ch = (uint32_t)((fh + 1) / 2);
	clouds_on = (atmo.params.enabled_flags & XGPU_WORLD_RT_SKY_ATMO_FLAG_CLOUDS) != 0u;

	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_COMPOSE_OUT, compose_into);
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_SKY_CELESTIAL, atmo.has_celestial ? atmo.celestial : NULL);
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_SKY_SCENERY, atmo.has_scenery ? atmo.scenery : NULL);

	if (clouds_on)
	{
		int cur = atmo.clouds_parity & 1;
		int prev = cur ^ 1;
		int hist_ok = atmo.clouds_hist_valid && !frame->cut && atmo.clouds_w == cw && atmo.clouds_h == ch;

		atmo.clouds[0] = xgpu_vulkan_lt2_image(atmo.clouds[0], XGPU_VULKAN_FORMAT_RGBA16F, cw, ch);
		atmo.clouds[1] = xgpu_vulkan_lt2_image(atmo.clouds[1], XGPU_VULKAN_FORMAT_RGBA16F, cw, ch);
		if (atmo.clouds[0] && atmo.clouds[1])
		{
			struct
			{
				int32_t full_corners[4];
				int32_t cloud_size[4];
			} cloud_own;
			uint32_t c_groups[3] = { (cw + 7u) / 8u, (ch + 7u) / 8u, 1u };
			int w_cloud = LT2_IMAGE_SKY_CLOUDS;

			xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_SKY_CLOUDS, atmo.clouds[cur]);
			xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_SKY_CLOUDS_HIST, hist_ok ? atmo.clouds[prev] : NULL);
			memcpy(cloud_own.full_corners, full_corners, sizeof(cloud_own.full_corners));
			cloud_own.cloud_size[0] = (int32_t)cw;
			cloud_own.cloud_size[1] = (int32_t)ch;
			cloud_own.cloud_size[2] = (int32_t)(atmo.frame_counter & 0x7fffffffu);
			cloud_own.cloud_size[3] = hist_ok ? 1 : 0;
			if (xgpu_vulkan_lt2_dispatch(frame, "lt2_sky_clouds.comp", c_groups,
				&cloud_own, sizeof(cloud_own), &w_cloud, 1))
			{
				atmo.clouds_parity = prev;
				atmo.clouds_w = cw;
				atmo.clouds_h = ch;
				atmo.clouds_hist_valid = 1;
			}
			else
				atmo.clouds_hist_valid = 0;
		}
		else
		{
			clouds_on = 0;
			atmo.clouds_hist_valid = 0;
		}
	}
	else
		atmo.clouds_hist_valid = 0;

	{
		struct
		{
			int32_t full_corners[4];
			int32_t cloud_size[4];
			uint32_t flags[4];
		} comp_own;
		uint32_t p_groups[3] = { ((uint32_t)fw + 7u) / 8u, ((uint32_t)fh + 7u) / 8u, 1u };
		int w_out = LT2_IMAGE_COMPOSE_OUT;

		memcpy(comp_own.full_corners, full_corners, sizeof(comp_own.full_corners));
		comp_own.cloud_size[0] = (int32_t)cw;
		comp_own.cloud_size[1] = (int32_t)ch;
		comp_own.cloud_size[2] = 0;
		comp_own.cloud_size[3] = 0;
		comp_own.flags[0] = (atmo.has_celestial && atmo.celestial ? 1u : 0u) |
			(atmo.has_scenery && atmo.scenery ? 2u : 0u) |
			(clouds_on ? 4u : 0u) |
			(rr_target ? 8u : 0u);
		comp_own.flags[1] = comp_own.flags[2] = comp_own.flags[3] = 0u;

		(void)xgpu_vulkan_lt2_dispatch(frame, "lt2_sky_compose.comp", p_groups,
			&comp_own, sizeof(comp_own), &w_out, 1);
	}
}

void xgpu_vulkan_lt_sky_atmo_shutdown(void)
{
	sky_atmo_reset_gpu();
	memset(&atmo.params, 0, sizeof(atmo.params));
	memset(&atmo.baked_params, 0, sizeof(atmo.baked_params));
	atmo.active = 0;
	atmo.celestial = NULL;
	atmo.scenery = NULL;
	atmo.has_celestial = 0;
	atmo.has_scenery = 0;
	atmo.logged = 0;
}
