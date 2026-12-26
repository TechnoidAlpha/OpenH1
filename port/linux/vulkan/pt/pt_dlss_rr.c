/*
PT_DLSS_RR.C

DLSS-RR Guide Wiring, Window-1 Prepass Async Overlap & Frame Compose:
  - Window 1 (XGPU_VULKAN_ASYNC_STAGE_PREPASS): batched lt2_lights_grid + lt2_lights_glow +
    lt2_weather_roof alongside AS scene build on vk.async_queue overlapping Mode 2 VisBuf
    (xgpu_vulkan_lt2_prepass_async_prepare/wait/cancel)
  - Window 2 (XGPU_VULKAN_ASYNC_STAGE_POST): delegated to pt_async_graph.{h,c}
  - Weather wet-albedo and PBR blood decal pre-shading G-buffer modifiers
    (lt2_weather_wet_albedo, lt2_pbr_blood_apply)
  - Standalone DLSS-RR guide packing fallback (pt_pack_rr_guides)
  - Full LT2/PT frame draw, pure linear HDR & DLSS-RR wiring, temporal resolve/photo mean,
    fog_screen composition, hybrid exposure meter, and Window-2 arming (pt_rr_draw)
*/

#include "pt_internal.h"
#include "pt_async_graph.h"
#include "pt_config.h"
#include "xgpu_vulkan_lt2_visibility.h"
#include "xgpu_vulkan_lt2_primary.h"
#include "xgpu_vulkan_dlss.h"
#include "xgpu_vulkan_exposure.h"
#include "xgpu_vulkan_pt_resolve.h"
#include "xgpu_vulkan_pt_mean.h"
#include "xgpu_vulkan_lt.h"
#include "xgpu_vulkan_lt_sky_atmo.h"
#include "host.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Window 1 (Prepass/VisBuf overlap) LT2 batch job state. */
static struct xgpu_vulkan_lt2_frame lt2_prepass_frame;
static struct lt2_internal lt2_prepass_internal;
static struct xgpu_vulkan_lt2_common lt2_prepass_common;
static struct
{
	struct xgpu_vulkan_lt2_lights_prepass_job lights;
	int k_grid;
	int k_glow;
	int k_weather_roof;
	int has_weather_roof;
	float weather_ox, weather_oy, weather_cam_z;
	struct lt2_async_set_ref set_ref;
	int recorded;
} lt2_prepass_job = {
	.k_grid = -1,
	.k_glow = -1,
	.k_weather_roof = -1,
	.set_ref = { .persistent_index = -1, .kept_index = -1, .pool_index = -1 },
};

static void lt2_prepass_async_record(VkCommandBuffer acmd, void *ctx)
{
	VkDescriptorSet sets[2];
	VkMemoryBarrier barrier;
	uint32_t dynamic;

	(void)ctx;
	lt2_prepass_job.recorded = 0;
	if (!lt2_core_ensure_uniforms(&lt2_prepass_frame))
		return;
	sets[0] = lt2_core_set_ex(&lt2_prepass_frame, &lt2_prepass_job.set_ref);
	sets[1] = xgpu_vulkan_rt_hit_set();
	if (!sets[0] || !sets[1])
	{
		lt2_core_async_set_release(&lt2_prepass_job.set_ref, xgpu_vulkan_serial());
		return;
	}
	dynamic = (uint32_t)lt2_prepass_internal.uniforms.offset;

	/* 1. lt2_lights_grid.comp (fills LT2_LISTS_SLOT[0] = 1, writes LT2_IMAGE_OWN_LIGHTS & LT2_LISTS_SLOT) */
	if (lt2_prepass_job.lights.has_grid && lt2_prepass_job.k_grid >= 0 && lt2_prepass_job.lights.lists_buf)
	{
		VkBuffer lists_handle = xgpu_vulkan_buffer_handle(lt2_prepass_job.lights.lists_buf);
		struct
		{
			int32_t origin_count[4];
			uint32_t flags_cap[4];
		} grid_own;

		if (lists_handle)
		{
			lt2_state.vkCmdFillBuffer(acmd, lists_handle,
				(VkDeviceSize)xgpu_vulkan_buffer_offset(lt2_prepass_job.lights.lists_buf), 4, 1u);
			memset(&barrier, 0, sizeof(barrier));
			barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
			barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
			barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
			lt2_state.vkCmdPipelineBarrier(acmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
				0, 1, &barrier, 0, NULL, 0, NULL);
			memcpy(grid_own.origin_count, lt2_prepass_job.lights.grid_origin_count, sizeof(grid_own.origin_count));
			memcpy(grid_own.flags_cap, lt2_prepass_job.lights.grid_flags_cap, sizeof(grid_own.flags_cap));
			lt2_state.vkCmdBindPipeline(acmd, VK_PIPELINE_BIND_POINT_COMPUTE, lt2_state.kernels[lt2_prepass_job.k_grid].pipeline);
			lt2_state.vkCmdBindDescriptorSets(acmd, VK_PIPELINE_BIND_POINT_COMPUTE, lt2_state.pipeline_layout, 0, 2, sets, 1, &dynamic);
			lt2_state.vkCmdPushConstants(acmd, lt2_state.pipeline_layout, lt2_state.push_stages, 0,
				(uint32_t)sizeof(grid_own), &grid_own);
			lt2_state.vkCmdDispatch(acmd,
				lt2_prepass_job.lights.grid_groups[0] ? lt2_prepass_job.lights.grid_groups[0] : 1u,
				lt2_prepass_job.lights.grid_groups[1] ? lt2_prepass_job.lights.grid_groups[1] : 1u,
				lt2_prepass_job.lights.grid_groups[2] ? lt2_prepass_job.lights.grid_groups[2] : 1u);
		}
	}

	/* 2. lt2_lights_glow.comp (disjoint buffer LT2_GLOW_SLOT; overlaps lights_grid on GPU CUs) */
	if (lt2_prepass_job.lights.has_glow && lt2_prepass_job.k_glow >= 0)
	{
		lt2_state.vkCmdBindPipeline(acmd, VK_PIPELINE_BIND_POINT_COMPUTE, lt2_state.kernels[lt2_prepass_job.k_glow].pipeline);
		lt2_state.vkCmdBindDescriptorSets(acmd, VK_PIPELINE_BIND_POINT_COMPUTE, lt2_state.pipeline_layout, 0, 2, sets, 1, &dynamic);
		lt2_state.vkCmdPushConstants(acmd, lt2_state.pipeline_layout, lt2_state.push_stages, 0,
			(uint32_t)sizeof(lt2_prepass_job.lights.glow_own), lt2_prepass_job.lights.glow_own);
		lt2_state.vkCmdDispatch(acmd,
			lt2_prepass_job.lights.glow_groups[0] ? lt2_prepass_job.lights.glow_groups[0] : 1u,
			lt2_prepass_job.lights.glow_groups[1] ? lt2_prepass_job.lights.glow_groups[1] : 1u,
			lt2_prepass_job.lights.glow_groups[2] ? lt2_prepass_job.lights.glow_groups[2] : 1u);
	}

	/* 3. lt2_weather_roof.comp (reads newly built TLAS barriered by as_scene; writes LT2_IMAGE_WEATHER_ROOF) */
	if (lt2_prepass_job.has_weather_roof && lt2_prepass_job.k_weather_roof >= 0)
	{
		lt2_state.vkCmdBindPipeline(acmd, VK_PIPELINE_BIND_POINT_COMPUTE, lt2_state.kernels[lt2_prepass_job.k_weather_roof].pipeline);
		lt2_state.vkCmdBindDescriptorSets(acmd, VK_PIPELINE_BIND_POINT_COMPUTE, lt2_state.pipeline_layout, 0, 2, sets, 1, &dynamic);
		lt2_state.vkCmdDispatch(acmd, 32u, 32u, 1u);
	}
	lt2_prepass_job.recorded = 1;
}

static void lt2_prepass_async_finish(uint64_t async_serial, void *ctx)
{
	(void)ctx;
	if (async_serial && lt2_prepass_job.recorded)
	{
		lt2_core_async_set_mark_buffers(&lt2_prepass_job.set_ref, async_serial);
		xgpu_vulkan_lt2_lights_prepass_finish(async_serial, &lt2_prepass_job.lights);
		if (lt2_prepass_job.has_weather_roof)
		{
			lt2_state.prepass_weather_frame = xgpu_vulkan_frame_number();
			lt2_state.prepass_weather_ox = lt2_prepass_job.weather_ox;
			lt2_state.prepass_weather_oy = lt2_prepass_job.weather_oy;
			lt2_state.prepass_weather_cam_z = lt2_prepass_job.weather_cam_z;
		}
		return;
	}
	lt2_core_async_set_release(&lt2_prepass_job.set_ref, xgpu_vulkan_serial());
	xgpu_vulkan_lt2_lights_prepass_finish(0, &lt2_prepass_job.lights);
	lt2_state.prepass_weather_frame = UINT64_MAX;
}

static void lt2_prepass_async_acquire(uint64_t async_serial, void *ctx)
{
	(void)async_serial;
	(void)ctx;
	lt2_core_async_set_release(&lt2_prepass_job.set_ref, xgpu_vulkan_serial());
}

void xgpu_vulkan_lt2_prepass_async_prepare(const struct xgpu_world_ao_pass *pass,
	const unsigned char *cells, const struct xgpu_dynamic_lights_block *block)
{
	int have_lights = 0, have_weather = 0;

	if (!pass || !xgpu_vulkan_async_stage_armed(XGPU_VULKAN_ASYNC_STAGE_PREPASS) ||
		!xgpu_vulkan_async_images_available() || !lt2_core_make() || xgpu_vulkan_lt2_bake_holding())
		return;
	/* Ensure prior frame's Window 2 (which may read lt2d.lights/grid/lists in sharc_resolve)
	 * has completed before Window 1 uploads emitters/grid or dispatches lt2_lights_grid.comp. */
	pt_async_graph_wait_stage(PT_ASYNC_CONSUMER_PREPASS | PT_ASYNC_CONSUMER_PT, 0);
	memset(&lt2_prepass_frame, 0, sizeof(lt2_prepass_frame));
	memset(&lt2_prepass_internal, 0, sizeof(lt2_prepass_internal));
	memset(&lt2_prepass_common, 0, sizeof(lt2_prepass_common));
	memset(&lt2_prepass_job, 0, sizeof(lt2_prepass_job));
	lt2_prepass_job.k_grid = -1;
	lt2_prepass_job.k_glow = -1;
	lt2_prepass_job.k_weather_roof = -1;
	lt2_prepass_job.lights.glow_turn_index = -1;
	lt2_prepass_job.set_ref.persistent_index = -1;
	lt2_prepass_job.set_ref.kept_index = -1;
	lt2_prepass_job.set_ref.pool_index = -1;

	lt2_prepass_internal.key_dirty = 1;
	lt2_prepass_frame.internal = &lt2_prepass_internal;
	lt2_prepass_frame.common = &lt2_prepass_common;
	lt2_prepass_frame.pass = pass;
	lt2_prepass_frame.cells = cells;
	lt2_prepass_frame.block = block;
	lt2_prepass_frame.cut = 0;
	lt2_prepass_frame.delta = lt2_state.prev_time_delta > 0.0f ? lt2_state.prev_time_delta : (1.0f / 60.0f);

	lt2_prepass_common.pass = *pass;
	lt2_prepass_common.owners[1] = xgpu_vulkan_rt_eval_frame_at();
	lt2_prepass_common.owners[2] = xgpu_vulkan_rt_instances_at();
	lt2_prepass_common.scene[0] = xgpu_vulkan_rt_scene_records_at();
	lt2_prepass_common.scene[1] = xgpu_vulkan_rt_scene_copy();
	xgpu_vulkan_rt_glow_draws(&lt2_prepass_common.scene[2], &lt2_prepass_common.scene[3]);
	lt2_prepass_common.time[1] = lt2_prepass_frame.delta;

	if (xgpu_vulkan_lt2_lights_prepass_prepare(&lt2_prepass_frame, &lt2_prepass_job.lights))
	{
		if (lt2_prepass_job.lights.has_grid)
		{
			lt2_prepass_job.k_grid = lt2_core_kernel_index("lt2_lights_grid.comp", 1);
			if (lt2_prepass_job.k_grid < 0)
			{
				xgpu_vulkan_lt2_lights_prepass_finish(0, &lt2_prepass_job.lights);
				memset(&lt2_prepass_job.lights, 0, sizeof(lt2_prepass_job.lights));
				lt2_prepass_job.lights.glow_turn_index = -1;
			}
		}
		if (lt2_prepass_job.lights.has_glow)
		{
			lt2_prepass_job.k_glow = lt2_core_kernel_index("lt2_lights_glow.comp", 1);
			if (lt2_prepass_job.k_glow < 0)
			{
				xgpu_vulkan_lt2_lights_prepass_finish(0, &lt2_prepass_job.lights);
				memset(&lt2_prepass_job.lights, 0, sizeof(lt2_prepass_job.lights));
				lt2_prepass_job.lights.glow_turn_index = -1;
			}
		}
		have_lights = (lt2_prepass_job.lights.has_grid && lt2_prepass_job.k_grid >= 0) ||
			(lt2_prepass_job.lights.has_glow && lt2_prepass_job.k_glow >= 0);
	}

	if (lt2_state.weather_active && !lt2_state.sky_pvs_culled && xgpu_vulkan_lt2_bake_lattice())
	{
		int k_roof = lt2_core_kernel_index("lt2_weather_roof.comp", 1);

		if (k_roof >= 0)
		{
			const float extent = 80.0f;
			const float texel_step = extent / 256.0f;
			float ox = floorf((pass->camera[0][0] - 0.5f * extent) / texel_step) * texel_step;
			float oy = floorf((pass->camera[0][1] - 0.5f * extent) / texel_step) * texel_step;

			lt2_state.weather_visor_env = pt_config_get()->visor_drops ? 1 : -1;
			xgpu_vulkan_image_async_hint(1);
			lt2_state.weather_roof = xgpu_vulkan_lt2_image(lt2_state.weather_roof, XGPU_VULKAN_FORMAT_RGBA32F, 256u, 256u);
			xgpu_vulkan_image_async_hint(0);
			if (lt2_state.weather_roof)
			{
				xgpu_vulkan_lt2_set_image(&lt2_prepass_frame, LT2_IMAGE_WEATHER_ROOF, lt2_state.weather_roof);
				lt2_prepass_common.weather_params[0] = (float)lt2_state.weather.kind;
				lt2_prepass_common.weather_params[1] = lt2_state.weather.precip_intensity;
				lt2_prepass_common.weather_params[2] = lt2_state.weather.surface_intensity;
				lt2_prepass_common.weather_params[3] = lt2_state.weather.fall_speed > 0.5f ? lt2_state.weather.fall_speed :
					(lt2_state.weather.kind == XGPU_WORLD_RT_WEATHER_RAIN ? 16.0f : 2.5f);
				lt2_prepass_common.weather_wind[0] = lt2_state.weather.wind[0];
				lt2_prepass_common.weather_wind[1] = lt2_state.weather.wind[1];
				lt2_prepass_common.weather_wind[2] = lt2_state.weather.wind[2];
				lt2_prepass_common.weather_wind[3] = lt2_state.weather.flake_size;
				lt2_prepass_common.weather_roof[0] = ox;
				lt2_prepass_common.weather_roof[1] = oy;
				lt2_prepass_common.weather_roof[2] = 1.0f / extent;
				lt2_prepass_common.weather_roof[3] = lt2_state.weather.ripple_rate;
				lt2_prepass_common.weather_tint[0] = lt2_state.weather.tint[0];
				lt2_prepass_common.weather_tint[1] = lt2_state.weather.tint[1];
				lt2_prepass_common.weather_tint[2] = lt2_state.weather.tint[2];
				lt2_prepass_common.weather_tint[3] = (lt2_state.weather_visor_env > 0 &&
					(lt2_state.weather.flags & XGPU_WORLD_RT_WEATHER_FLAG_VISOR) != 0u) ? 1.0f : 0.0f;
				lt2_prepass_job.k_weather_roof = k_roof;
				lt2_prepass_job.has_weather_roof = 1;
				lt2_prepass_job.weather_ox = ox;
				lt2_prepass_job.weather_oy = oy;
				lt2_prepass_job.weather_cam_z = pass->camera[0][2];
				have_weather = 1;
			}
		}
	}

	if (!have_lights && !have_weather)
	{
		xgpu_vulkan_lt2_section_end();
		return;
	}
	/* Transition any newly created CONCURRENT images (lt2d.lights, lt2d.grid, lt2.weather_roof)
	 * to VK_IMAGE_LAYOUT_GENERAL on G1 and close lt2_section before the stage kick flushes G1. */
	(void)lt2_core_section(&lt2_prepass_frame, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
		VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT, 0u);
	xgpu_vulkan_lt2_section_end();
	lt2_prepass_internal.uniforms_ok = 1;
	lt2_prepass_internal.uniforms_serial = 0;
	lt2_prepass_frame.pass = NULL;
	if (!xgpu_vulkan_async_stage_add_job(XGPU_VULKAN_ASYNC_STAGE_PREPASS,
		have_weather ? "lights_grid+glow+weather_roof" : "lights_grid+glow",
		lt2_prepass_async_record, NULL, lt2_prepass_async_finish,
		lt2_prepass_async_acquire, &lt2_prepass_job))
	{
		xgpu_vulkan_lt2_lights_prepass_finish(0, &lt2_prepass_job.lights);
	}
}

void xgpu_vulkan_lt2_prepass_async_wait(void)
{
	if (!xgpu_vulkan_async_stage_in_flight(XGPU_VULKAN_ASYNC_STAGE_PREPASS))
		return;
	xgpu_vulkan_lt2_section_end();
	xgpu_vulkan_async_stage_wait(XGPU_VULKAN_ASYNC_STAGE_PREPASS,
		VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR |
		VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR, 1);
}

void xgpu_vulkan_lt2_prepass_async_cancel(void)
{
	xgpu_vulkan_async_stage_cancel(XGPU_VULKAN_ASYNC_STAGE_PREPASS);
}

static void lt2_weather_wet_albedo(struct xgpu_vulkan_lt2_frame *frame, const struct xgpu_world_ao_pass *pass,
	int *pending, int pt_native_gbuf)
{
	struct
	{
		int32_t rect[4];
		int32_t corners[4];
		uint32_t flags[4];
	} wet_own;
	uint32_t wet_groups[3];
	int wet_written[3] = { LT2_IMAGE_FULL_DIFFUSE_ALBEDO, LT2_IMAGE_FULL_INPUTS, LT2_IMAGE_FULL_GUIDES };

	if (!pending || !*pending)
		return;
	*pending = 0;
	if (!pt_native_gbuf)
		return;
	/* Wave 67: On the 1 transition frame where rain starts after PREPASS_BEGIN allocated
	 * non-storage dry G-buffers, skip wet_albedo; next frame's PREPASS_BEGIN recreates with STORAGE_BIT. */
	{
		struct lt2_internal *in = frame->internal;

		if (!in || !in->images[LT2_IMAGE_FULL_DIFFUSE_ALBEDO] ||
			!xgpu_vulkan_image_storage(in->images[LT2_IMAGE_FULL_DIFFUSE_ALBEDO]) ||
			!in->images[LT2_IMAGE_FULL_INPUTS] ||
			!xgpu_vulkan_image_storage(in->images[LT2_IMAGE_FULL_INPUTS]) ||
			!in->images[LT2_IMAGE_FULL_GUIDES] ||
			!xgpu_vulkan_image_storage(in->images[LT2_IMAGE_FULL_GUIDES]))
			return;
	}
	memset(&wet_own, 0, sizeof(wet_own));
	memcpy(wet_own.rect, frame->full_rectangle, sizeof(wet_own.rect));
	memcpy(wet_own.corners, pass->corners, sizeof(wet_own.corners));
	wet_own.flags[0] = 1u | (xgpu_vulkan_lt2_pt_native_flags() << 1);
	wet_groups[0] = (uint32_t)(frame->full_rectangle[2] - frame->full_rectangle[0] + 7) / 8u;
	wet_groups[1] = (uint32_t)(frame->full_rectangle[3] - frame->full_rectangle[1] + 7) / 8u;
	wet_groups[2] = 1u;
	(void)xgpu_vulkan_lt2_dispatch(frame, "lt2_weather_wet_albedo.comp", wet_groups, &wet_own,
		sizeof(wet_own), wet_written, 3);
}

static void lt2_pbr_blood_apply(struct xgpu_vulkan_lt2_frame *frame, const struct xgpu_world_ao_pass *pass,
	int pt_native_gbuf)
{
	struct
	{
		int32_t rect[4];
		int32_t corners[4];
		uint32_t flags[4];
	} blood_own;
	int32_t blood_rect[4];
	uint32_t blood_groups[3];
	int blood_written[8];
	int blood_wc = 0;
	uint32_t count;
	struct lt2_internal *in;
	struct xgpu_vulkan_image *reblur_guide = NULL;
	uint64_t frame_num;
	int have_em, have_reblur_guide = 0, have_rr_guides = 0;
	int use_restir_spec;

	if (!pt_native_gbuf)
		return;
	/* Wave 47C: CPU frustum cull & tight 8x8-aligned screen-space tile-rect dispatch.
	 * Skips lt2_pbr_blood.comp completely (0.000 ms, 0 MB DRAM) when all decals are
	 * off-screen and restricts DI_SURF/ALBEDO scans strictly to covered tiles otherwise. */
	if (!xgpu_vulkan_lt2_blood_decals_screen_rect(pass->camera, pass->corners,
		frame->full_rectangle, blood_rect))
		return;
	count = xgpu_vulkan_lt2_blood_decals_bind(frame);
	if (count == 0u)
		return;
	in = frame->internal;
	if (!in || !in->images[LT2_IMAGE_FULL_DIFFUSE_ALBEDO] ||
		!xgpu_vulkan_image_storage(in->images[LT2_IMAGE_FULL_DIFFUSE_ALBEDO]) ||
		!in->images[LT2_IMAGE_FULL_INPUTS] ||
		!xgpu_vulkan_image_storage(in->images[LT2_IMAGE_FULL_INPUTS]) ||
		!in->images[LT2_IMAGE_FULL_GUIDES] ||
		!xgpu_vulkan_image_storage(in->images[LT2_IMAGE_FULL_GUIDES]))
		return;
	have_em = in->images[LT2_IMAGE_FULL_EMISSION] &&
		xgpu_vulkan_image_storage(in->images[LT2_IMAGE_FULL_EMISSION]);
	frame_num = xgpu_vulkan_frame_number();
	/* Wave 63A: Patch direct canonical REBLUR_GUIDE and/or DLSS-RR guides in place on
	 * blood-covered pixels so Mode 2 VisBuf/Clutter direct guide emission stays active
	 * during combat without any screen-wide fallback. */
	if (frame->scale == 1)
	{
		reblur_guide = xgpu_vulkan_lt2_primary_reblur_guide(
			frame->width, frame->height, frame->rectangle, frame_num);
		if (reblur_guide && xgpu_vulkan_image_storage(reblur_guide))
		{
			xgpu_vulkan_lt2_set_image(frame, PT_IMG_REBLUR_GUIDE, reblur_guide);
			have_reblur_guide = 1;
		}
		if (xgpu_vulkan_lt2_primary_rr_guides_ready(
				frame->full_width, frame->full_height, frame->rectangle, frame_num) &&
			in->images[LT2_IMAGE_PT_RR_NORMAL] && xgpu_vulkan_image_storage(in->images[LT2_IMAGE_PT_RR_NORMAL]) &&
			in->images[LT2_IMAGE_PT_RR_DIFFUSE] && xgpu_vulkan_image_storage(in->images[LT2_IMAGE_PT_RR_DIFFUSE]) &&
			in->images[LT2_IMAGE_PT_RR_SPECULAR] && xgpu_vulkan_image_storage(in->images[LT2_IMAGE_PT_RR_SPECULAR]))
		{
			have_rr_guides = 1;
		}
	}
	int rr_alias_diff = have_rr_guides &&
		in->images[LT2_IMAGE_PT_RR_DIFFUSE] == in->images[LT2_IMAGE_FULL_DIFFUSE_ALBEDO];
	use_restir_spec = lt2_pt.restir_spec_on && (lt2_pt.restir_spec_explicit || lt2_pt.restir_pt_explicit);
	memset(&blood_own, 0, sizeof(blood_own));
	memcpy(blood_own.rect, blood_rect, sizeof(blood_own.rect));
	memcpy(blood_own.corners, pass->corners, sizeof(blood_own.corners));
	blood_own.flags[0] = 1u |
		(xgpu_vulkan_lt2_pt_native_flags() << 1) |
		(have_em ? 16u : 0u) |
		(have_reblur_guide ? 32u : 0u) |
		(have_rr_guides ? 64u : 0u) |
		((have_rr_guides && lt2_pt.clean_guides_on) ? 128u : 0u) |
		((have_rr_guides && use_restir_spec) ? 256u : 0u) |
		(rr_alias_diff ? 512u : 0u);
	blood_own.flags[1] = count;
	blood_groups[0] = (uint32_t)(blood_rect[2] - blood_rect[0] + 7) / 8u;
	blood_groups[1] = (uint32_t)(blood_rect[3] - blood_rect[1] + 7) / 8u;
	blood_groups[2] = 1u;
	blood_written[blood_wc++] = LT2_IMAGE_FULL_DIFFUSE_ALBEDO;
	if (have_em)
		blood_written[blood_wc++] = LT2_IMAGE_FULL_EMISSION;
	blood_written[blood_wc++] = LT2_IMAGE_FULL_INPUTS;
	blood_written[blood_wc++] = LT2_IMAGE_FULL_GUIDES;
	if (have_reblur_guide)
		blood_written[blood_wc++] = PT_IMG_REBLUR_GUIDE;
	if (have_rr_guides)
	{
		blood_written[blood_wc++] = LT2_IMAGE_PT_RR_NORMAL;
		blood_written[blood_wc++] = LT2_IMAGE_PT_RR_DIFFUSE;
		blood_written[blood_wc++] = LT2_IMAGE_PT_RR_SPECULAR;
	}
	(void)xgpu_vulkan_lt2_dispatch(frame, "lt2_pbr_blood.comp", blood_groups, &blood_own,
		sizeof(blood_own), blood_written, blood_wc);
	if (have_reblur_guide)
		xgpu_vulkan_lt2_set_image(frame, PT_IMG_REBLUR_GUIDE, NULL);
}

struct xgpu_vulkan_buffer *xgpu_vulkan_lt2_pt_sharc(void)
{
	return (lt2_pt.sharc_on && lt2_pt.sharc_valid && lt2_pt.sharc) ? lt2_pt.sharc : NULL;
}

struct xgpu_vulkan_buffer *xgpu_vulkan_lt2_pt_wf_vis_counts(struct xgpu_vulkan_lt2_frame *frame)
{
	struct lt2_internal *in = frame ? frame->internal : NULL;

	if (!lt2_pt.wavefront || !lt2_pt.wf_counts)
		return NULL;
	if (lt2_pt.wf_ran_this_frame ||
		(in && in->buffers[LT2_BUFFER_OWN_DIRECT + 0] == lt2_pt.wf_counts))
		return lt2_pt.wf_counts;
	return NULL;
}

void xgpu_vulkan_lt2_upscaler_seen(void)
{
	lt2_state.upscaler_recent = 4;
}

/* the eye's exposure buffer (lt/lt2_final.comp's LT2_EXPOSURE_BINS: 2
parities x 64 bins x 2 words, then the exposure) */
#define LT2_EXPOSURE_BYTES ((2u * 64u * 2u + 4u) * 4u)

/* At the raster size used by NGX, including where lt2 shaded fewer texels.
   A failed allocation or dispatch leaves the normal playable resolve selected. */
static int pt_pack_rr_guides(struct xgpu_vulkan_lt2_frame *frame, int read_flags)
{
	const struct pt_camera_continuity *cam_cont = pt_camera_continuity_current();
	struct xgpu_vulkan_dlss_pt_frame guides = { 0 };
	struct { int32_t full[4], corners[4], read[4]; } params = { 0 };
	int writes[] = { LT2_IMAGE_PT_RR_NORMAL, LT2_IMAGE_PT_RR_DIFFUSE, LT2_IMAGE_PT_RR_SPECULAR,
		LT2_IMAGE_PT_RR_DISTANCE, LT2_IMAGE_FINAL, LT2_IMAGE_META };
	uint32_t groups[3];
	int i;

	for (i = 0; i < 4; ++i)
	{
		uint8_t format = writes[i] == LT2_IMAGE_PT_RR_DISTANCE ? XGPU_VULKAN_FORMAT_R16F :
			XGPU_VULKAN_FORMAT_RGBA16F;
		if (i == 1)
		{
			lt2_pt.rr_diffuse_owned = lt2_core_rr_target_image(lt2_pt.rr_diffuse_owned, format,
				frame->full_width, frame->full_height);
			lt2_pt.rr_guides[1] = lt2_pt.rr_diffuse_owned;
			lt2_pt.rr_diffuse_aliased = 0;
		}
		else
		{
			lt2_pt.rr_guides[i] = (i == 2) ?
				lt2_core_rr_target_image(lt2_pt.rr_guides[i], format, frame->full_width, frame->full_height) :
				xgpu_vulkan_lt2_image(lt2_pt.rr_guides[i], format, frame->full_width, frame->full_height);
		}
		if (!lt2_pt.rr_guides[i] || !xgpu_vulkan_image_storage(lt2_pt.rr_guides[i]))
			return 0;
		xgpu_vulkan_lt2_set_image(frame, writes[i], lt2_pt.rr_guides[i]);
	}
	memcpy(params.full, frame->full_rectangle, sizeof(params.full));
	memcpy(params.corners, frame->pass->corners, sizeof(params.corners));
	params.read[0] = frame->scale;
	params.read[1] = read_flags | 16; /* LT2_READ_PT_RR */
	groups[0] = (uint32_t)(params.full[2] - params.full[0] + 7) / 8;
	groups[1] = (uint32_t)(params.full[3] - params.full[1] + 7) / 8;
	groups[2] = 1;
	if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_pt_guides.comp", groups, &params, sizeof(params), writes, 6))
		return 0;
	guides.normal_roughness = lt2_pt.rr_guides[0];
	guides.diffuse_albedo = lt2_pt.rr_guides[1];
	guides.specular_albedo = lt2_pt.rr_guides[2];
	guides.hit_distance = lt2_pt.rr_guides[3];
	guides.linear_output = 2;
	memcpy(guides.camera, frame->pass->camera, sizeof(guides.camera));
	memcpy(guides.rectangle, params.full, sizeof(guides.rectangle));
	guides.reset = frame->cut || (cam_cont && cam_cont->initialized &&
		(cam_cont->cut_reason & (PT_CAM_CUT_FIRST | PT_CAM_CUT_JUMP | PT_CAM_CUT_ROTATION |
			PT_CAM_CUT_PROJECTION | PT_CAM_CUT_MODE)) != 0u);
	xgpu_vulkan_dlss_pt_frame(&guides);
	lt2_pt.rr_guides_ready_this_frame = 1;
	return 1;
}

int pt_rr_draw(struct xgpu_vulkan_image *inputs, const struct xgpu_world_ao_pass *pass,
	const unsigned char *cells, const struct xgpu_dynamic_lights_block *block)
{
	static struct lt2_internal internal;
	static struct xgpu_vulkan_lt2_common common;
	static double start, before;
	static int before_game = -1;
	int game;
	struct xgpu_vulkan_lt2_frame frame;
	struct xgpu_vulkan_image *materials[3];
	const struct xgpu_vulkan_image_description *size;
	unsigned char *bytes;
	double now;
	uint32_t groups[3];
	int photo_active = lt2_photo_mode.active != 0u;
	int photo_accum = photo_active && lt2_photo_mode.sample_index > 0u &&
		(xgpu_vulkan_pt_on() || xgpu_vulkan_lt2_bake_lattice() != 0);
	int axis, written, cut, sky_whole, have_materials, path_traced = xgpu_vulkan_pt_on() || photo_accum;

	if (!inputs || !pass || !lt2_core_make())
		return 0;
	xgpu_vulkan_rt_set_eye(pass->camera[0]);
	if (!xgpu_vulkan_rt_prepass_scene_current() && !xgpu_vulkan_rt_build())
	{
		xgpu_vulkan_lt2_prepass_async_wait();
		if (!lt2_state.said_none)
			host_logf(HOST_LOG_WARN, "vulkan: lt2: no scene built: no light");
		lt2_state.said_none = 1;
		return 0;
	}
	{
		const struct pt_camera_continuity *cam_cont = pt_camera_continuity_current();

		cut = (pass->history[0] == 0.0f) ||
			(cam_cont && cam_cont->initialized &&
			 (cam_cont->cut_reason & (PT_CAM_CUT_FIRST | PT_CAM_CUT_JUMP | PT_CAM_CUT_ROTATION |
				PT_CAM_CUT_PROJECTION | PT_CAM_CUT_MODE)) != 0u);
	}
	sky_whole = xgpu_vulkan_lt_sky_frame(1, cut);
	/* Flush overlapped graphics work (G2: Mode 2 VisBuf + decals + sky_frame) and wait on
	 * Window 1 async compute (A1: AS scene + lights_grid + lights_glow + weather_roof) for G3. */
	xgpu_vulkan_lt2_prepass_async_wait();
	size = xgpu_vulkan_image_description(inputs);
	memset(&frame, 0, sizeof(frame));
	memset(&internal, 0, sizeof(internal));
	internal.key_dirty = 1;
	frame.internal = &internal;
	frame.common = &common;
	frame.inputs = inputs;
	frame.pass = pass;
	frame.cells = cells;
	frame.block = block;
	frame.full_width = size->width;
	frame.full_height = size->height;
	for (axis = 0; axis < 2; axis++)
	{
		int32_t extent = (int32_t)(axis ? size->height : size->width);
		int32_t low = pass->corners[axis] < 0 ? 0 : pass->corners[axis] > extent ? extent : pass->corners[axis];
		int32_t high = pass->corners[axis + 2] < low ? low : pass->corners[axis + 2] > extent ? extent :
			pass->corners[axis + 2];

		frame.full_rectangle[axis] = low;
		frame.full_rectangle[axis + 2] = high;
	}
	if (frame.full_rectangle[2] <= frame.full_rectangle[0] || frame.full_rectangle[3] <= frame.full_rectangle[1])
		return 0;
	/* (the lighting's resolution: the output's over the scale, its corners
	the output's over it, the low ones down and the high ones up) */
	frame.scale = photo_accum ? 1 : lt2_core_scale_for(frame.full_width, frame.full_height, path_traced);
	frame.width = (frame.full_width + (uint32_t)frame.scale - 1) / (uint32_t)frame.scale;
	frame.height = (frame.full_height + (uint32_t)frame.scale - 1) / (uint32_t)frame.scale;
	lt2_core_scale_corners(frame.full_rectangle, frame.scale, frame.width, frame.height, frame.rectangle);
	now = lt2_core_seconds(&game);
	/* (the clock never goes back: from lt2's first frame, not each cut's.
	Where it changes clocks (the wall's to the game's once the game has
	ended a frame, or a replay's recording begun again) no time passes:
	its seconds go on from where they were) */
	if (!start)
		start = before = now;
	else if (game != before_game || now < before)
	{
		start += now - before;
		before = now;
	}
	before_game = game;
	frame.seconds = (float)(now - start);
	frame.delta = (float)(now - before);
	lt2_state.prev_time_delta = frame.delta;
	before = now;
	frame.cut = cut;
	/* (the exposure snaps on a cut, not adapting across it) */
	if (cut)
		xgpu_vulkan_exposure_cut();
	have_materials = xgpu_vulkan_stream_material_targets(materials);
	if (have_materials)
		memcpy(frame.materials, materials, sizeof(materials));

	/* the common uniforms; each lane's row in its _begin */
	memset(&common, 0, sizeof(common));
	common.pass = *pass;
	lt2_core_scale_corners(pass->corners, frame.scale, frame.width, frame.height, common.pass.corners);
	lt2_core_scale_corners(pass->previous_corners, frame.scale, frame.width, frame.height, common.pass.previous_corners);
	common.size[0] = (int32_t)frame.width;
	common.size[1] = (int32_t)frame.height;
	common.size[2] = xgpu_vulkan_lt2_view();
	common.size[3] = cut;
	memcpy(common.rectangle, frame.rectangle, sizeof(common.rectangle));
	common.owners[1] = xgpu_vulkan_rt_eval_frame_at();
	common.owners[2] = xgpu_vulkan_rt_instances_at();
	/* (owners[3], the old pass's emitters' slots, 0: no lt2 kernel reads the
	light tree's emitters' list, and asking for its slots made the list each
	frame, every object's glowing triangles ever seen in the level kept in it,
	each larger list new room in the hit table, which never gives words back:
	b30's co-op opening grew the table to 512 MB in a minute, each growth a
	copy of the whole table, before the 4090's device was lost) */
	common.owners[3] = 0u;
	common.scene[0] = xgpu_vulkan_rt_scene_records_at();
	common.scene[1] = xgpu_vulkan_rt_scene_copy();
	xgpu_vulkan_rt_glow_draws(&common.scene[2], &common.scene[3]);
	common.time[0] = frame.seconds;
	common.time[1] = frame.delta;
	common.sky[0] = (uint32_t)sky_whole;
	/* (the output's images: the lanes' own where the scale is 1, else the
	scale-down's sources) */
	internal.images[LT2_IMAGE_FULL_INPUTS] = inputs;
	internal.images[LT2_IMAGE_FULL_GUIDES] = xgpu_vulkan_lt_guides_image();
	internal.images[LT2_IMAGE_FULL_DIFFUSE_ALBEDO] = frame.materials[0];
	internal.images[LT2_IMAGE_FULL_SPECULAR_ALBEDO] = frame.materials[1];
	internal.images[LT2_IMAGE_FULL_EMISSION] = frame.materials[2];
	internal.images[LT2_IMAGE_BLUE_NOISE] = lt2_state.blue_noise;
	if (frame.scale == 1)
	{
		internal.images[LT2_IMAGE_INPUTS] = internal.images[LT2_IMAGE_FULL_INPUTS];
		internal.images[LT2_IMAGE_GUIDES] = internal.images[LT2_IMAGE_FULL_GUIDES];
		internal.images[LT2_IMAGE_DIFFUSE_ALBEDO] = internal.images[LT2_IMAGE_FULL_DIFFUSE_ALBEDO];
		internal.images[LT2_IMAGE_SPECULAR_ALBEDO] = internal.images[LT2_IMAGE_FULL_SPECULAR_ALBEDO];
		internal.images[LT2_IMAGE_EMISSION] = internal.images[LT2_IMAGE_FULL_EMISSION];
		if (inputs && inputs == lt2_pt.di_surf[lt2_pt.di_parity ^ 1] && lt2_pt.di_surf[lt2_pt.di_parity] && !cut)
			internal.images[LT2_IMAGE_PREVIOUS_INPUTS] = lt2_pt.di_surf[lt2_pt.di_parity];
	}
	else
	{
		xgpu_vulkan_image_async_hint(1);
		lt2_state.low[0] = xgpu_vulkan_lt2_image(lt2_state.low[0], XGPU_VULKAN_FORMAT_RGBA32_UINT, frame.width, frame.height);
		xgpu_vulkan_image_async_hint(0);
		lt2_state.low[1] = xgpu_vulkan_lt2_image(lt2_state.low[1], XGPU_VULKAN_FORMAT_RGBA32_UINT, frame.width, frame.height);
		/* (of the material pass's targets the specular albedo alone: no
		lane reads the diffuse albedo or the emission at the lighting's
		resolution (the compose reads them at the output's), so they are
		not copied there, their slots empty: a reader reads the stand-in's
		zeros. A lane that comes to need them asks for them here) */
		lt2_state.low[3] = xgpu_vulkan_lt2_image(lt2_state.low[3], XGPU_VULKAN_FORMAT_RGBA16F, frame.width, frame.height);
		if (!lt2_state.low[0] || !lt2_state.low[1] || !lt2_state.low[3])
			return 0;
		internal.images[LT2_IMAGE_INPUTS] = lt2_state.low[0];
		internal.images[LT2_IMAGE_GUIDES] = lt2_state.low[1];
		internal.images[LT2_IMAGE_DIFFUSE_ALBEDO] = NULL;
		internal.images[LT2_IMAGE_SPECULAR_ALBEDO] = lt2_state.low[3];
		internal.images[LT2_IMAGE_EMISSION] = NULL;
		frame.inputs = lt2_state.low[0];
		frame.materials[0] = frame.materials[2] = NULL;
		frame.materials[1] = lt2_state.low[3];
	}
	xgpu_vulkan_lt2_effects_begin_for(&frame, 1);
	if (xgpu_vulkan_lt2_vol_effects_bind(&frame) > 0u)
		common.lane[LT2_LANE_EFFECTS][0] |= 0x80000000u;
	xgpu_vulkan_lt2_vis_begin(&frame);
	/* Static lamp proposals index the current frame's fixture rows. */
	xgpu_vulkan_lt2_lights_begin(&frame);
	xgpu_vulkan_lt2_bake_begin(&frame);
	/* On a continuous walk-through BSP switch (not a camera cut), hold exposure
	adaptation for 8 frames so exposure never chases a transient lighting/SHaRC
	dip and then flashes bright as the new BSP settles. */
	{
		uint32_t bsp_mesh = common.lane[LT2_LANE_STILL][2];
		uint64_t lamp_gen = xgpu_vulkan_lt2_bake_lamps_generation();

		if (cut)
			lt2_state.bsp_exposure_hold = 0;
		else if ((lt2_state.last_bsp_mesh && bsp_mesh && bsp_mesh != lt2_state.last_bsp_mesh) ||
			(lt2_state.last_lamp_gen && lamp_gen && lamp_gen != lt2_state.last_lamp_gen))
		{
			lt2_state.bsp_exposure_hold = 8;
			pt_camera_continuity_note_bsp_switch(&lt2_state.camera, lamp_gen);
		}
		if (bsp_mesh)
			lt2_state.last_bsp_mesh = bsp_mesh;
		if (lamp_gen)
			lt2_state.last_lamp_gen = lamp_gen;
		if (lt2_state.bsp_exposure_hold > 0)
		{
			common.time[1] = 0.0f;
			lt2_state.bsp_exposure_hold--;
		}
	}
	xgpu_vulkan_lt2_reflect_begin(&frame);
	/* Unified RT weather uniforms & 256x256 wind-aligned roof height map (active only on lattice maps
	 * when sky is not PVS-culled; skips lt2_weather_roof + wet_albedo completely indoors on c40/b40). */
	if (lt2_state.weather_active && !lt2_state.sky_pvs_culled && xgpu_vulkan_lt2_bake_lattice())
	{
		const float extent = 80.0f;
		const float texel_step = extent / 256.0f;
		float ox = floorf((pass->camera[0][0] - 0.5f * extent) / texel_step) * texel_step;
		float oy = floorf((pass->camera[0][1] - 0.5f * extent) / texel_step) * texel_step;

		lt2_state.weather_visor_env = pt_config_get()->visor_drops ? 1 : -1;
		xgpu_vulkan_image_async_hint(1);
		lt2_state.weather_roof = xgpu_vulkan_lt2_image(lt2_state.weather_roof, XGPU_VULKAN_FORMAT_RGBA32F, 256u, 256u);
		xgpu_vulkan_image_async_hint(0);
		if (lt2_state.weather_roof)
		{
			xgpu_vulkan_lt2_set_image(&frame, LT2_IMAGE_WEATHER_ROOF, lt2_state.weather_roof);
			common.weather_params[0] = (float)lt2_state.weather.kind;
			common.weather_params[1] = lt2_state.weather.precip_intensity;
			common.weather_params[2] = lt2_state.weather.surface_intensity;
			common.weather_params[3] = lt2_state.weather.fall_speed > 0.5f ? lt2_state.weather.fall_speed :
				(lt2_state.weather.kind == XGPU_WORLD_RT_WEATHER_RAIN ? 16.0f : 2.5f);
			common.weather_wind[0] = lt2_state.weather.wind[0];
			common.weather_wind[1] = lt2_state.weather.wind[1];
			common.weather_wind[2] = lt2_state.weather.wind[2];
			common.weather_wind[3] = lt2_state.weather.flake_size;
			common.weather_roof[0] = ox;
			common.weather_roof[1] = oy;
			common.weather_roof[2] = 1.0f / extent;
			common.weather_roof[3] = lt2_state.weather.ripple_rate;
			common.weather_tint[0] = lt2_state.weather.tint[0];
			common.weather_tint[1] = lt2_state.weather.tint[1];
			common.weather_tint[2] = lt2_state.weather.tint[2];
			common.weather_tint[3] = (lt2_state.weather_visor_env > 0 &&
				(lt2_state.weather.flags & XGPU_WORLD_RT_WEATHER_FLAG_VISOR) != 0u) ? 1.0f : 0.0f;
		}
	}
	if (path_traced && !photo_accum && lt2_pt.wavefront && lt2_pt.sharc_on && !lt2_pt.reference && lt2_pt.bounces == 1 && frame.scale == 1 &&
		lt2_pt.samples <= 3)
	{
		if (!lt2_pt.sharc)
		{
			xgpu_vulkan_buffer_async_hint(1);
			lt2_pt.sharc = xgpu_vulkan_lt2_buffer(262144u * 32u);
			xgpu_vulkan_buffer_async_hint(0);
		}
		if (lt2_pt.sharc)
			common.lane[LT2_LANE_REFLECT][2] |= LT2_REFLECT_PT_SHARC;
	}
	/* (the uniforms uploaded once, after every lane's row) */
	bytes = xgpu_vulkan_upload(sizeof(common), 256, &internal.uniforms);
	if (!bytes)
		return 0;
	memcpy(bytes, &common, sizeof(common));
	internal.uniforms_serial = xgpu_vulkan_serial();
	internal.uniforms_ok = 1;
	/* (the loading screen holding for the bake, its frames unseen: only what
	the bake reads, lane D's lights (their rows, no air) and the bake's own
	slice, no other lane and no light drawn; the game's own lighting then,
	unseen, xgpu_vulkan_lt2_bake.c's hold) */
	if (xgpu_vulkan_lt2_bake_holding())
	{
		lt2_state.held = 1;
		lt2_state.whole_frames = 0;
		xgpu_vulkan_lt2_lights_draw(&frame);
		xgpu_vulkan_lt2_still_draw(&frame, 0);
		if (path_traced)
		{
			int need_near = !(lt2_pt.wavefront && !lt2_pt.reference && !photo_accum && lt2_pt.bounces == 1 && frame.scale == 1 &&
				lt2_pt.samples <= 3);
			(void)xgpu_vulkan_lt2_pt_sources_draw(&frame, need_near);
		}
		return 0;
	}
	if (path_traced && !have_materials)
	{
		if (!lt2_pt.no_materials)
			host_logf(HOST_LOG_INFO, "vulkan: source-lit path tracing skipped: no opaque material targets for this window");
		lt2_pt.no_materials = 1;
		return 0;
	}
	lt2_pt.no_materials = 0;
	lt2_pt.wf_ran_this_frame = 0;
	lt2_pt.wf_interleaved_this_frame = 0;
	lt2_pt.composed_in_lt2 = 0;
	lt2_pt.linear_hdr_this_frame = 0;
	lt2_pt.spec_half_unwritten = 0;
	lt2_pt.rr_guides_ready_this_frame = 0;
	lt2_state.drawn_frames++;
	if (lt2_state.upscaler_recent > 0)
		lt2_state.upscaler_recent--;
	{
		/* Defer air grid after wavefront PT (or onto async compute when enabled) so it always
		 * reads this frame's updated lamp_grid and wavefront sky/sun visibility flags. */
		int air_deferred = path_traced && xgpu_vulkan_lt2_bake_lattice();
		int pt_rr = path_traced && lt2_pt.rr && !photo_active &&
			xgpu_vulkan_dlss_pt_enabled(pass->corners, frame.full_width, frame.full_height);
		int pt_linear_hdr = 0;
		int wf_rr_guides = 0;

		/* Wait for prior frame's buffer-only async compute (sharc_resolve + regir_build)
		 * right before PT compute dispatches (with COMPUTE_SHADER_BIT), letting it overlap
		 * post-FX, HUD, Present, and this frame's entire raster G-buffer prepass + AS build! */
		xgpu_vulkan_lt2_air_async_wait();
		/* Pre-allocate and pre-bind known frame images before the first compute dispatch
		 * opens lt2_section(), eliminating mid-frame ALL_COMMANDS section close/reopen stalls. */
		if (path_traced && !photo_accum && lt2_pt.wavefront && !lt2_pt.reference && lt2_pt.bounces == 1 &&
			lt2_pt.samples <= 3 && xgpu_vulkan_lt2_bake_lattice())
			(void)pt_wf_ensure_images(&frame, pt_rr, &wf_rr_guides, NULL, NULL, NULL);
		{
			struct xgpu_vulkan_capabilities caps;
			int rr_r11_final = 0;
			int skip_final;
			int rr_single_width = 0;
			uint8_t final_format;
			uint32_t final_w, final_h;

			xgpu_vulkan_capabilities(&caps);
			rr_r11_final = pt_rr && lt2_pt.compose_into &&
				caps.r11g11b10f_material;
			final_format = (path_traced && !photo_accum && !lt2_pt.reference) ?
				(rr_r11_final ? XGPU_VULKAN_FORMAT_R11G11B10F : XGPU_VULKAN_FORMAT_RGBA16F) :
				XGPU_VULKAN_FORMAT_RGBA32F;
			/* Wave 67: When wavefront PT uses fused_resolve + half_res_buf (QUAD_DI=1),
			 * nothing reads or writes LT2_IMAGE_FINAL; allocate a 1x1 placeholder instead of
			 * 126.6 MiB (4K) / 56.3 MiB (1440p) of dead RGBA16F VRAM. */
			skip_final = path_traced && !photo_accum && !lt2_pt.reference && !pt_rr && lt2_pt.wavefront &&
				lt2_pt.fused_resolve_on && lt2_pt.bounces == 1 &&
				lt2_pt.samples <= 3 && xgpu_vulkan_lt2_bake_lattice() && pt_wf_use_half_res_buf(&frame, 0);
			/* Wave 74B: Under DLSS-RR fused compose, lt2_pt.spec_half_unwritten = 1 leaves
			 * [W..2*W-1] completely unwritten and unread (both compose_rr and resolve_rr gate
			 * spec_px writes on !compose_out, rt_bounce_add reads [0..W-1] only, and
			 * compose_pt.frag skips [W..2*W-1] via no_spec_half). Allocate single-width
			 * W x (H+1), halving lt2_state.final VRAM (-31.7 MiB @ 4K, -14.1 MiB @ 1440p). */
			if (!skip_final && !lt2_pt.keep_spec_half && path_traced && !photo_accum && !lt2_pt.reference && pt_rr && wf_rr_guides &&
				lt2_pt.wavefront && lt2_pt.fused_resolve_on && lt2_pt.unified_di_on &&
				lt2_pt.bounces == 1 && lt2_pt.samples <= 3 && frame.scale == 1 && frame.width >= 9u &&
				xgpu_vulkan_lt2_bake_lattice() &&
				frame.inputs == lt2_pt.di_surf[lt2_pt.di_parity ^ 1] &&
				xgpu_vulkan_lt_guides_image() == lt2_pt.wf_mat && lt2_pt.di_surf[lt2_pt.di_parity ^ 1])
			{
				const struct pt_config *cfg = pt_config_get();

				if (cfg->fused_compose && !cfg->highlight_view && lt2_pt.compose_into &&
					xgpu_vulkan_image_storage(lt2_pt.compose_into))
				{
					const struct xgpu_vulkan_image_description *cd = xgpu_vulkan_image_description(lt2_pt.compose_into);
					uint32_t rect_w = (uint32_t)(frame.rectangle[2] - frame.rectangle[0]);
					uint32_t rect_h = (uint32_t)(frame.rectangle[3] - frame.rectangle[1]);
					uint32_t spp = lt2_pt.samples ? (uint32_t)lt2_pt.samples : 2u;
					uint32_t stripe_h = (rect_w && rect_h) ? lt2_core_wf_stripe_height(rect_w, rect_h, spp,
						lt2_pt.ray_sort_on, lt2_pt.wf_stripe_explicit ? lt2_pt.wf_stripe_rows : 0u,
						lt2_state.max_storage_buffer_range, lt2_state.local_vram) : 0u;

					if (cd && cd->width == frame.full_width && cd->height == frame.full_height &&
						stripe_h >= rect_h)
						rr_single_width = 1;
				}
			}

			final_w = skip_final ? 1u : (rr_single_width ? frame.width : frame.width * 2u);
			final_h = skip_final ? 1u : (frame.height + 1u);
			lt2_state.final = xgpu_vulkan_lt2_image(lt2_state.final, final_format, final_w, final_h);
			lt2_state.meta = xgpu_vulkan_lt2_image(lt2_state.meta, XGPU_VULKAN_FORMAT_RGBA32F, 16u, 1u);
		}
		if (!lt2_state.final || !lt2_state.meta)
			return 0;
		xgpu_vulkan_lt2_set_image(&frame, LT2_IMAGE_FINAL, lt2_state.final);
		xgpu_vulkan_lt2_set_image(&frame, LT2_IMAGE_META, lt2_state.meta);
		/* Pure linear HDR end-to-end for all lattice PT frames (DLSS-RR, FSR, ReBLUR, native resolve):
		 * Wavefront PT / compose_pt -> pure linear HDR -> RT glass/water & linear 3D transparents ->
		 * single clean tonemap. Encoded in common.sky[1] (bit 0 = pt_linear, bit 1 = sky_already_linear)
		 * before lt2_sky_compose and wavefront compose execute. */
		if (path_traced && xgpu_vulkan_lt2_bake_lattice() &&
			(!lt2_pt.compose_into || xgpu_vulkan_image_format(lt2_pt.compose_into) == VK_FORMAT_R16G16B16A16_SFLOAT))
		{
			pt_linear_hdr = 1;
			common.sky[1] = 1u | (xgpu_vulkan_lt_sky_atmo_active() ? 2u : 0u);
			memcpy(bytes, &common, sizeof(common));
		}
		if (lt2_pt.compose_into && xgpu_vulkan_image_storage(lt2_pt.compose_into))
			xgpu_vulkan_lt2_set_image(&frame, LT2_IMAGE_COMPOSE_OUT, lt2_pt.compose_into);
		if (xgpu_vulkan_lt2_decal_light())
			xgpu_vulkan_lt2_set_image(&frame, PT_IMG_DECAL_LIGHT, xgpu_vulkan_lt2_decal_light());
		xgpu_vulkan_lt2_lights_air_prebind(&frame);
		xgpu_vulkan_lt2_volume_prebind(&frame);
		groups[0] = (uint32_t)(frame.rectangle[2] - frame.rectangle[0] + 7) / 8;
		groups[1] = (uint32_t)(frame.rectangle[3] - frame.rectangle[1] + 7) / 8;
		groups[2] = 1;
		/* Pre-PT G-buffer modulation: apply PBR wet blood puddles & tracks into full-res
		 * ALBEDO / EMISSION / INPUTS (di_surf) / GUIDES (wf_mat) BEFORE scale-down, DI,
		 * specular bounce, and DLSS-RR guide generation so wet pools reflect corpses, sky,
		 * weapons, and gunfire through the real path tracer. */
		int pt_native_gbuf = inputs && inputs == lt2_pt.di_surf[lt2_pt.di_parity ^ 1] &&
			internal.images[LT2_IMAGE_FULL_GUIDES] == lt2_pt.wf_mat;
		lt2_pbr_blood_apply(&frame, pass, pt_native_gbuf);
		/* (the scale's: the lanes' inputs at the lighting's resolution) */
		if (frame.scale > 1)
		{
			int32_t full_corners[4];
			int down[3] = { LT2_IMAGE_INPUTS, LT2_IMAGE_GUIDES, LT2_IMAGE_SPECULAR_ALBEDO };

			memcpy(full_corners, pass->corners, sizeof(full_corners));
			if (!xgpu_vulkan_lt2_dispatch(&frame, "lt2_scale_down.comp", groups, full_corners, sizeof(full_corners), down,
				3))
				return 0;
		}

		/* the lanes in order: each puts its image in its slot (the effects'
		structure first, which the reflections read). Pure wavefront PT at scale == 1
		replaces LT2_IMAGE_VIS with a 1-time 3D static-lamp grid, skipping the 8.3M
		eye ray queries of lt2_vis.comp completely. */
		xgpu_vulkan_lt2_effects_draw(&frame);
		if (common.weather_params[0] > 0.5f && lt2_state.weather_roof)
		{
			int roof_done = !cut && lt2_state.prepass_weather_frame == xgpu_vulkan_frame_number() &&
				lt2_state.prepass_weather_ox == common.weather_roof[0] &&
				lt2_state.prepass_weather_oy == common.weather_roof[1] &&
				lt2_state.prepass_weather_cam_z == pass->camera[0][2];
			int wet_now = common.weather_params[0] < 1.5f && have_materials &&
				internal.images[LT2_IMAGE_FULL_DIFFUSE_ALBEDO] != NULL;

			if (!roof_done)
			{
				uint32_t roof_groups[3] = { 32u, 32u, 1u };
				int roof_written = LT2_IMAGE_WEATHER_ROOF;

				(void)xgpu_vulkan_lt2_dispatch(&frame, "lt2_weather_roof.comp", roof_groups, NULL, 0, &roof_written, 1);
			}
			lt2_weather_wet_albedo(&frame, pass, &wet_now, pt_native_gbuf);
		}
		if (!(path_traced && frame.scale == 1 && (pt_native_gbuf ||
			(!photo_accum && lt2_pt.wavefront && !lt2_pt.reference && lt2_pt.bounces == 1 && lt2_pt.samples <= 3))))
			xgpu_vulkan_lt2_vis_draw(&frame);
		/* (the scale's: each lighting texel's distance made its own ray's to
		the vis's triangle's plane, so every lane's point from it lies on its
		triangle: lt/lt2_scale_snap.comp; the scale-down's could not, before the
		vis) */
		if (frame.scale > 1 && frame.vis)
		{
			int snapped = LT2_IMAGE_INPUTS;

			(void)xgpu_vulkan_lt2_dispatch(&frame, "lt2_scale_snap.comp", groups, NULL, 0, &snapped, 1);
		}
		/* SOTA Interactive 3D Volumetric Floor Fog: 0.00 ms on non-planar maps,
		runs before air/volume/compose so froxel lighting and compose share live 3D density. */
		(void)xgpu_vulkan_lt2_fog_sim_step(&frame);
		/* Unified GPU Surface Interaction Clipmaps (Grass/Snow trails + 2D Wave-Equation Water):
		0.00 ms & 0 VRAM when unused; runs before PT shading & water reflection/underwater passes. */
		(void)xgpu_vulkan_lt2_surface_sim_step(&frame);
		if (air_deferred)
			xgpu_vulkan_lt2_lights_draw_deferred(&frame);
		else
			xgpu_vulkan_lt2_lights_draw(&frame);
		/* Refresh visibility.kept now that LT2_IMAGE_LIGHTS is bound, so post-DLSS
		 * procedural PT sun flare visibility queries read the live sun records. */
		xgpu_vulkan_lt2_visibility_keep(&frame);
		/* Track 2 Phase 1: upload LT2_BUFFER_SKY_ATMO, update Hillaire LUTs when dirty,
		 * and refresh unified LT2_IMAGE_SKY_MIP + LT2_IMAGE_SKY before PT / reflections / volume. */
		xgpu_vulkan_lt_sky_atmo_prepare_luts(&frame);
		/* Track 2 Phase 2: raymarch volumetric clouds (indoor-skipped) and composite
		 * layered physical sky into LT2_IMAGE_COMPOSE_OUT before PT/LT2 compose & sky beams. */
		if (xgpu_vulkan_lt2_bake_lattice())
			xgpu_vulkan_lt_sky_atmo_compose(&frame, lt2_pt.compose_into, lt2_pt.compose_clear, pass->corners, pt_rr);
		xgpu_vulkan_lt2_still_draw(&frame, !path_traced || lt2_pt.replay_views);
		if (path_traced)
		{
			int need_near = !(frame.scale == 1 && (pt_native_gbuf ||
				(lt2_pt.wavefront && !lt2_pt.reference && !photo_accum && lt2_pt.bounces == 1 && lt2_pt.samples <= 3)));
			if (!xgpu_vulkan_lt2_pt_sources_draw(&frame, need_near))
				return 0;
			/* When air is not deferred onto async compute, draw volume here in the
			 * original order; when air_deferred is active, volume runs right after
			 * PT trace finishes and waits on air_async_serial. */
			if (!air_deferred)
				lt2_state.volume = xgpu_vulkan_lt2_bake_lattice() ? xgpu_vulkan_lt2_volume_draw(&frame) : 0;
		}
		else
		{
			/* (the lit air) */
			lt2_state.volume = xgpu_vulkan_lt2_volume_draw(&frame);
			xgpu_vulkan_lt2_reflect_draw(&frame);
			xgpu_vulkan_lt2_effects_debug(&frame);
		}

		/* the light its readers read (lt/lt2_light_read.glsl), at the
		lighting's resolution at every scale: no light image at the output's.
		Its last row the readers' parameters, lt2_final's; the images they read
		with it in the occlusion set (xgpu_vulkan_lt2_read_set): the lighting's
		and the output's inputs and guides, lane H's reflect image and mirrors
		(at the output's resolution, where it traced them), lane F's suns at the
		output's (where on), lane V's sun in the fog at the lighting's (where
		drawn: upsampled with the light) */
		lt2_state.light_read_valid = 0;
		xgpu_vulkan_lt2_set_image(&frame, LT2_IMAGE_FINAL, lt2_state.final);
		xgpu_vulkan_lt2_set_image(&frame, LT2_IMAGE_META, lt2_state.meta);
		written = LT2_IMAGE_FINAL;
		lt2_state.light_read.light = lt2_state.final;
		lt2_state.light_read.reads[4] = NULL;
		lt2_state.light_read.reads[5] = NULL;
		lt2_state.light_read.reads[6] = NULL;
		lt2_state.light_read.reads[7] = NULL;
		if (path_traced && !xgpu_vulkan_lt2_bake_lattice())
		{
			/* No-lattice skybox map (e.g. ui.map): write only the 9-texel parameter row with
			 * LT2_READ_PT | LT2_READ_PT_DEFAULT_LIGHT so compose.frag uses classic model_still_light()
			 * without running Wavefront PT reflections or DLSS Ray Reconstruction over the menu. */
			struct pt_wf_args wf_default = { 0 };
			uint32_t one[3] = { 1u, 1u, 1u };
			int default_writes[2] = { LT2_IMAGE_FINAL, LT2_IMAGE_META };

			memcpy(wf_default.full_corners, pass->corners, sizeof(wf_default.full_corners));
			wf_default.read[0] = frame.scale;
			wf_default.read[1] = 8 | 32; /* LT2_READ_PT | LT2_READ_PT_DEFAULT_LIGHT */
			if (!xgpu_vulkan_lt2_dispatch(&frame, "lt2_pt_wf_di_shade_unified_decoupled.comp@0", one, &wf_default,
				sizeof(wf_default), default_writes, 2))
				return 0;
		}
		else if (path_traced)
		{
			struct pt_trace_args args = { 0 };
			struct xgpu_vulkan_image *resolved = NULL;
			int rr = pt_rr;
			int rr_guides_done = 0, air_kicked = 0;

			args.seed[0] = lt2_pt.number++;
			if (photo_accum)
			{
				args.seed[1] = lt2_photo_mode.bounces;
				args.seed[2] = 1u;
				/* Unbiased full light enumeration, fixed 1 spp, reference roughness=1.0;
				 * bit 2 decodes the canonical PT-native VisBuf G-buffer & secondary PBR. */
				args.seed[3] = pt_native_gbuf ? 4u : 0u;
			}
			else
			{
				args.seed[1] = (uint32_t)lt2_pt.bounces;
				args.seed[2] = lt2_pt.samples ? (uint32_t)lt2_pt.samples : 1u;
				/* lt2_pt.comp: bit 0 keeps the resolve's roughness, bit 1
				classifies the primary surface for the automatic path budget,
				bit 2 decodes the canonical PT-native VisBuf G-buffer & secondary PBR. */
				args.seed[3] = (lt2_pt.reference ? 0u : 1u) | (lt2_pt.samples ? 0u : 2u) |
					(pt_native_gbuf ? 4u : 0u);
			}
			if (!pt_wf_model_cubes(&frame))
				return 0;
			memcpy(args.full_corners, pass->corners, sizeof(args.full_corners));
			args.read[0] = frame.scale;
			if (!air_deferred)
			{
				lt2_state.light_read.reads[7] = xgpu_vulkan_lt2_volume_sun();
				args.read[1] = 8 | (lt2_state.light_read.reads[7] ? 4 : 0); /* LT2_READ_PT, LT2_READ_AIR */
				lt2_state.prev_volume_sun = lt2_state.light_read.reads[7] != NULL;
			}
			else
				args.read[1] = 8 | (lt2_state.prev_volume_sun ? 4 : 0);
			if (photo_accum || !pt_wf_trace(&frame, groups, rr, &args, &rr_guides_done, air_deferred ? &air_kicked : NULL))
			{
				int pt_writes[2] = { LT2_IMAGE_FINAL, LT2_IMAGE_META };
				const struct xgpu_vulkan_image_description *fd = xgpu_vulkan_image_description(lt2_state.final);

				if (!photo_accum)
					rr = 0;
				/* Ensure full 2*W x (H+1) LT2_IMAGE_FINAL before falling back to lt2_pt.comp
				 * if Wavefront PT unexpectedly failed after allocating 1x1 or single-width final. */
				if (!fd || fd->width < frame.width * 2u || fd->height < frame.height + 1u)
				{
					uint8_t fb_fmt = (!photo_accum && !lt2_pt.reference) ?
						XGPU_VULKAN_FORMAT_RGBA16F : XGPU_VULKAN_FORMAT_RGBA32F;

					lt2_state.final = xgpu_vulkan_lt2_image(lt2_state.final, fb_fmt,
						frame.width * 2u, frame.height + 1u);
					if (!lt2_state.final)
						return 0;
					xgpu_vulkan_lt2_set_image(&frame, LT2_IMAGE_FINAL, lt2_state.final);
					lt2_state.light_read.light = lt2_state.final;
				}
				if (!xgpu_vulkan_lt2_dispatch(&frame, "lt2_pt.comp", groups, &args, sizeof(args), pt_writes, 2))
				{
					host_logf(HOST_LOG_WARN, "vulkan: source-lit path tracing dispatch failed");
					return 0;
				}
			}
			if (lt2_pt.wf_interleaved_this_frame)
				args.read[1] |= (int32_t)PT_READ_FLAG_INTERLEAVED;
			if (air_deferred)
			{
				int actual_read1;

				if (air_kicked < 2)
				{
					if (xgpu_vulkan_lt2_lights_air_needed(&frame))
						xgpu_vulkan_lt2_lights_air(&frame);
					lt2_state.volume = xgpu_vulkan_lt2_bake_lattice() ? xgpu_vulkan_lt2_volume_draw(&frame) : 0;
					lt2_state.light_read.reads[7] = xgpu_vulkan_lt2_volume_sun();
					lt2_state.prev_volume_sun = lt2_state.light_read.reads[7] != NULL;
				}
				actual_read1 = 8 | (lt2_state.light_read.reads[7] ? 4 : 0) |
					(lt2_pt.wf_interleaved_this_frame ? (int)PT_READ_FLAG_INTERLEAVED : 0);
				if ((actual_read1 & 4) != (args.read[1] & 4))
				{
					float param2[4];

					param2[0] = (float)frame.width;
					param2[1] = (float)args.read[0];
					param2[2] = (float)(actual_read1 | (rr_guides_done ? 16 : 0));
					param2[3] = 0.0f;
					args.read[1] = actual_read1;
					xgpu_vulkan_lt2_section_end();
					xgpu_vulkan_image_upload(lt2_state.meta, 0, 0, 2, 0, 0, 1, 1, 1, param2,
						sizeof(param2), sizeof(param2));
					if (xgpu_vulkan_image_description(lt2_state.final)->format == XGPU_VULKAN_FORMAT_RGBA32F)
						xgpu_vulkan_image_upload(lt2_state.final, 0, 0, 2, frame.height, 0, 1, 1, 1, param2,
							sizeof(param2), sizeof(param2));
				}
			}
			if (!xgpu_vulkan_lt2_pt_volume_drawn())
				(void)xgpu_vulkan_lt2_pt_volume_draw(&frame, lt2_pt.sharc_valid && lt2_pt.sharc != NULL);
			lt2_state.light_read.reads[6] = xgpu_vulkan_lt2_pt_volume_image();
			if (lt2_pt.logged_width != frame.width || lt2_pt.logged_height != frame.height ||
				lt2_pt.logged_full_width != frame.full_width || lt2_pt.logged_full_height != frame.full_height)
			{
				host_logf(HOST_LOG_INFO, "vulkan: source-lit path tracing dispatched at %ux%u (%u%s spp, %u bounces), render %ux%u",
					frame.width, frame.height, args.seed[2], lt2_pt.samples ? "" : "/2/3", args.seed[1],
					frame.full_width, frame.full_height);
				lt2_pt.logged_width = frame.width;
				lt2_pt.logged_height = frame.height;
				lt2_pt.logged_full_width = frame.full_width;
				lt2_pt.logged_full_height = frame.full_height;
			}
			if (photo_accum)
				resolved = xgpu_vulkan_pt_mean_photo(&frame, lt2_state.final, lt2_photo_mode.sample_index);
			else if (lt2_pt.reference)
				resolved = xgpu_vulkan_pt_mean(&frame, lt2_state.final);
			else if (!rr || (!rr_guides_done && !pt_pack_rr_guides(&frame, args.read[1])))
			{
				struct xgpu_vulkan_image *resolve_compose = !lt2_pt.composed_in_lt2 ? lt2_pt.compose_into : NULL;
				int resolve_composed = 0;

				resolved = xgpu_vulkan_pt_resolve(&frame, lt2_state.final, resolve_compose, lt2_pt.compose_clear,
					lt2_state.light_read.reads[7] != NULL, pass->corners,
					lt2_pt.wf_quad_this_frame ? (15 | ((int)(lt2_pt.wf_checker_seed & 3u) << 8)) :
					(lt2_pt.wf_checker_this_frame ? (7 | ((int)(lt2_pt.wf_checker_seed & 1u) << 8)) :
					(lt2_pt.wf_half_resolve_this_frame ? 3 : (lt2_pt.wf_ran_this_frame && lt2_pt.fused_resolve_on ? 1 : 0))),
					lt2_pt.wf_half_max_rays, &resolve_composed);
				if (resolve_composed)
					lt2_pt.composed_in_lt2 = 1;
			}
			lt2_pt.linear_hdr_this_frame = pt_linear_hdr;
			if (lt2_pt.linear_hdr_this_frame && !lt2_pt.rr_guides_ready_this_frame)
			{
				struct xgpu_vulkan_dlss_pt_frame lin_only = { 0 };

				lin_only.linear_output = 2;
				xgpu_vulkan_dlss_pt_frame(&lin_only);
			}
			/* Apply Halo's multi-layer fog_screen (b30 interior, c10, c40, chillout) directly onto
			 * LT2_IMAGE_COMPOSE_OUT so fog_screen maps stay 100% on the fast fused Wavefront PT +
			 * SER + Pure Linear HDR + DLSS-RR path without falling back to pruned kernels. */
			{
				struct xgpu_vulkan_lt_fog_screen fs;

				if (lt2_pt.composed_in_lt2 && lt2_pt.compose_into && xgpu_vulkan_image_storage(lt2_pt.compose_into) &&
					xgpu_vulkan_lt_get_fog_screen(&fs))
				{
					struct
					{
						float t0[4][4];
						float t1[4][4];
					} fs_own;
					uint32_t fs_flags = (lt2_pt.linear_hdr_this_frame ? 1u : 0u) |
						(rr && !resolved ? 2u : 0u);
					uint32_t fs_groups[3];
					int fs_written = LT2_IMAGE_COMPOSE_OUT;
					int layer;

					memset(&fs_own, 0, sizeof(fs_own));
					for (layer = 0; layer < 4; layer++)
					{
						float cr = fs.colours[layer][0] < 0.0f ? 0.0f : fs.colours[layer][0] > 1.0f ? 1.0f : fs.colours[layer][0];
						float cg = fs.colours[layer][1] < 0.0f ? 0.0f : fs.colours[layer][1] > 1.0f ? 1.0f : fs.colours[layer][1];
						float cb = fs.colours[layer][2] < 0.0f ? 0.0f : fs.colours[layer][2] > 1.0f ? 1.0f : fs.colours[layer][2];
						uint32_t col_pk = ((uint32_t)(cr * 255.0f + 0.5f) & 0xffu) |
							(((uint32_t)(cg * 255.0f + 0.5f) & 0xffu) << 8u) |
							(((uint32_t)(cb * 255.0f + 0.5f) & 0xffu) << 16u);

						fs_own.t0[layer][0] = fs.transforms[layer][0][0];
						fs_own.t0[layer][1] = fs.transforms[layer][0][1];
						fs_own.t0[layer][2] = fs.transforms[layer][0][3];
						fs_own.t0[layer][3] = fs.transforms[layer][1][0];
						fs_own.t1[layer][0] = fs.transforms[layer][1][1];
						fs_own.t1[layer][1] = fs.transforms[layer][1][3];
						memcpy(&fs_own.t1[layer][2], &col_pk, sizeof(col_pk));
					}
					fs_own.t1[0][3] = fs.layers;
					fs_own.t1[1][3] = fs.fans;
					memcpy(&fs_own.t1[2][3], &fs_flags, sizeof(fs_flags));
					fs_own.t1[3][3] = 1.0f;
					fs_groups[0] = (uint32_t)(frame.full_rectangle[2] - frame.full_rectangle[0] + 7) / 8u;
					fs_groups[1] = (uint32_t)(frame.full_rectangle[3] - frame.full_rectangle[1] + 7) / 8u;
					fs_groups[2] = 1u;
					xgpu_vulkan_lt2_set_image(&frame, LT2_IMAGE_COMPOSE_OUT, lt2_pt.compose_into);
					(void)xgpu_vulkan_lt2_dispatch(&frame, "lt2_fog_screen.comp", fs_groups,
						&fs_own, sizeof(fs_own), &fs_written, 1);
					xgpu_vulkan_lt2_set_image(&frame, LT2_IMAGE_COMPOSE_OUT, NULL);
					xgpu_vulkan_lt2_bloom_invalidate_mip0();
				}
			}
			if (resolved)
				lt2_state.light_read.light = resolved;
			/* Keep the PT frame active for forward RT water and RT glass reflections
			(lt2_reflect_water.comp, lt2_reflect_glass.comp, lt2_glass.comp).
			pt_mode 3 = pure linear HDR end-to-end. */
			xgpu_vulkan_lt2_reflect_keep(&frame, 3);
			/* Arm Window 2 (XGPU_VULKAN_ASYNC_STAGE_POST) via pt_async_graph to kick optional
			 * lights_air + post-RR precursors (sun_vis, half-res weather_precip with live sky,
			 * half-res volumetric_blasts with live blue_noise) + sharc_resolve + next-frame
			 * regir_build onto vk.async_queue right before DLSS-RR / FSR (or inline sharc fallback). */
			{
				int upscaler_active = rr || lt2_state.upscaler_recent > 0;
				int want_air_async = (air_kicked == 3) && pt_async_graph_air_allowed();

				(void)pt_async_graph_arm(&frame, pass, want_air_async, upscaler_active);
			}
		}
		else
		{
			/* (the eye's exposure: 64 bins of two words for each parity, then the
			exposure, zero at first: lt/lt2_final.comp) */
			if (!lt2_state.exposure)
			{
				lt2_state.exposure = xgpu_vulkan_lt2_buffer(LT2_EXPOSURE_BYTES);
				if (!lt2_state.exposure)
					return 0;
				xgpu_vulkan_lt2_set_buffer(&frame, LT2_BUFFER_EXPOSURE, lt2_state.exposure);
				xgpu_vulkan_lt2_fill(&frame, LT2_BUFFER_EXPOSURE, 0, LT2_EXPOSURE_BYTES, 0u);
			}
			xgpu_vulkan_lt2_set_buffer(&frame, LT2_BUFFER_EXPOSURE, lt2_state.exposure);
			{
				struct xgpu_vulkan_image *suns = NULL;
				struct xgpu_vulkan_image *mirrors = frame.scale > 1 ? internal.images[LT2_IMAGE_OWN_REFLECT + 3] : NULL;
				struct xgpu_vulkan_image *air = xgpu_vulkan_lt2_volume_sun();
				struct
				{
					/* x: HALO_LT2_REFLECT_PREVIEW; y: HALO_LT2_STILL_SHINE */
					float preview[4];
					/* the output's window corners; x the scale, y the readers'
					flags (lt2_light_read.glsl's LT2_READ_*) */
					int32_t full_corners[4];
					int32_t read[4];
				} own;
				/* (HALO_LT2_REFLECT_PREVIEW=k and HALO_LT2_STILL_SHINE=white|all via pt_config) */
				const struct pt_config *cfg = pt_config_get();

				memset(&own, 0, sizeof(own));
				own.preview[0] = cfg->reflect_preview;
				own.preview[1] = cfg->still_shine;
				memcpy(own.full_corners, pass->corners, sizeof(own.full_corners));
				own.read[0] = frame.scale;
				own.read[1] = (mirrors ? 1 : 0) | (suns ? 2 : 0) | (air ? 4 : 0);
				own.read[2] = (int32_t)(lt2_state.exposure_frames++ & 1u);
				{
					int writes[3] = { LT2_IMAGE_FINAL, LT2_IMAGE_META, LT2_WRITES_BUFFER(LT2_BUFFER_EXPOSURE) };

					if (!xgpu_vulkan_lt2_dispatch(&frame, "lt2_final.comp", groups, &own, sizeof(own), writes, 3))
						return 0;
				}
				lt2_state.light_read.reads[4] = internal.images[LT2_IMAGE_REFLECT];
				lt2_state.light_read.reads[5] = mirrors;
				lt2_state.light_read.reads[6] = suns;
				lt2_state.light_read.reads[7] = air;
			}
		}
	}
	lt2_state.light_read.reads[0] = internal.images[LT2_IMAGE_INPUTS];
	lt2_state.light_read.reads[1] = internal.images[LT2_IMAGE_GUIDES];
	lt2_state.light_read.reads[2] = internal.images[LT2_IMAGE_FULL_INPUTS];
	lt2_state.light_read.reads[3] = internal.images[LT2_IMAGE_FULL_GUIDES];
	lt2_state.light_read.reads[8] = lt2_state.meta;
	lt2_state.light_read_valid = 1;
	xgpu_vulkan_lt2_read_set(lt2_state.light_read.reads);
	lt2_pt.compose_into = NULL;
	lt2_pt.compose_clear = 0;

	/* (HALO_LT2_REFERENCE=<bounces>, the replay's reference,
	tools/lt2_reference.py: lt/lt2_reference.comp's path-traced sample of
	the light, every light by its own ray and every bounce to the number
	given, no bake, written over lt2_final's, a new sample each frame: the
	views' sum over a held frame's plays is the converged light) */
	{
		static int bounces, flashlight_bounce;
		static unsigned bounces_seen;
		static uint32_t number;
		struct
		{
			/* x the frame's number, y the bounces, z the flashlight's first diffuse bounce alone */
			uint32_t seed[4];
		} reference;

		if (xgpu_vulkan_lt2_settings_fresh(&bounces_seen))
		{
			const struct pt_config *cfg = pt_config_get();

			flashlight_bounce = cfg->reference_flashlight_bounce;
			bounces = cfg->lt2_reference_bounces;
			if (bounces > 0)
				host_logf(HOST_LOG_INFO, "vulkan: lt2: the reference, %d bounces%s, in the light's place "
					"(HALO_LT2_REFERENCE)", flashlight_bounce ? 1 : bounces,
					flashlight_bounce ? " (flashlight diffuse alone)" : "");
		}
		if (!path_traced && bounces > 0)
		{
			memset(&reference, 0, sizeof(reference));
			reference.seed[0] = number++;
			reference.seed[1] = (uint32_t)bounces;
			reference.seed[2] = (uint32_t)flashlight_bounce;
			if (!xgpu_vulkan_lt2_dispatch(&frame, "lt2_reference.comp", groups, &reference, sizeof(reference),
				&written, 1))
			{
				host_logf(HOST_LOG_WARN, "vulkan: lt2: reference dispatch failed");
				return 0;
			}
		}
	}
	/* (the replay's views: the light at the lighting's resolution) */
	xgpu_vulkan_lt2_view_keep(&frame, lt2_state.final);
	lt2_pt_native_view.surf = internal.images[LT2_IMAGE_FULL_INPUTS];
	lt2_pt_native_view.mat = internal.images[LT2_IMAGE_FULL_GUIDES];
	lt2_pt_native_view.albedo = internal.images[LT2_IMAGE_FULL_DIFFUSE_ALBEDO];
	lt2_pt_native_view.emission = internal.images[LT2_IMAGE_FULL_EMISSION];
	xgpu_vulkan_rt_bounce_set(lt2_state.light_read.light);
	if (lt2_state.whole_frames < LT2_WHOLE_NONE_HELD)
		lt2_state.whole_frames++;
	if (!lt2_state.said_drawn)
		host_logf(HOST_LOG_INFO, "vulkan: lt2: the light drawn (%ux%u, lit at %ux%u: scale %d)", frame.full_width,
			frame.full_height, frame.width, frame.height, frame.scale);
	lt2_state.said_drawn = 1;
	return 1;
}
