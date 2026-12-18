/*
PT_REGISTRY.C

Single-source declarative pipeline registry for Path Tracing, Wavefront PT,
glass/water reflections, volumetric air, and support compute kernels.
*/

#include "pt_registry.h"
#include "xgpu_vulkan_lt2.h"
#include "host.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const struct pt_kernel_desc pt_kernel_table[PT_KERNEL_COUNT] =
{
	/* Wavefront PT DI, shade, trace, resolve, and support */
	{
		PT_K_WF_DI_UNIFIED,
		"lt2_pt_wf_di_unified.comp",
		PT_KF_WAVE32 | PT_KF_SPECIALIZED,
		{
			0x0u, 0x2u, 0x4u, 0x8u, 0xau, 0xcu,
			0x1u, 0x3u, 0x5u, 0x9u, 0xbu, 0xdu
		},
		12
	},
	{
		PT_K_WF_REGIR_BUILD,
		"lt2_pt_regir_build.comp",
		PT_KF_WAVE32,
		{ 0u },
		0
	},
	{
		PT_K_WF_DI_SHADE_UNIFIED,
		"lt2_pt_wf_di_shade_unified.comp",
		PT_KF_WAVE32,
		{ 0u },
		0
	},
	{
		PT_K_WF_DI_SHADE_UNIFIED_DECOUPLED,
		"lt2_pt_wf_di_shade_unified_decoupled.comp",
		PT_KF_WAVE32 | PT_KF_SPECIALIZED,
		{
			0x0u, 0x1u, 0x2u, 0x3u, 0x10u, 0x11u, 0x12u, 0x13u,
			0x8u, 0x9u, 0xau, 0xbu, 0x18u, 0x19u, 0x1au, 0x1bu,
			0x4u, 0x5u, 0x6u, 0x7u, 0x14u, 0x15u, 0x16u, 0x17u,
			0xcu, 0xdu, 0xeu, 0xfu, 0x1cu, 0x1du, 0x1eu, 0x1fu
		},
		32
	},
	{
		PT_K_WF_DI_VIS,
		"lt2_pt_wf_di_vis.comp",
		PT_KF_WAVE32,
		{ 0u },
		0
	},
	{
		PT_K_WF_BOUNCE_RAYGEN,
		"lt2_pt_wf_bounce_raygen.comp",
		PT_KF_WAVE32 | PT_KF_SPECIALIZED,
		{ 0x0u, 0x1u, 0x2u, 0x3u, 0x4u, 0x5u, 0x6u, 0x7u },
		8
	},
	{
		PT_K_WF_DI_FUSED_DECOUPLED,
		"lt2_pt_wf_di_fused_decoupled.comp",
		PT_KF_WAVE32 | PT_KF_SPECIALIZED,
		{
			0x0u, 0x2u, 0x3u, 0x10u, 0x12u, 0x13u,
			0x20u, 0x22u, 0x23u, 0x30u, 0x32u, 0x33u,
			0x40u, 0x42u, 0x43u, 0x50u, 0x52u, 0x53u,
			0x60u, 0x62u, 0x63u, 0x70u, 0x72u, 0x73u,
			0xbu, 0x1bu, 0x2bu, 0x3bu,
			0x4bu, 0x5bu, 0x6bu, 0x7bu
		},
		32
	},
	{
		PT_K_WF_DI_FUSED,
		NULL, /* retired: superseded by PT_K_WF_DI_FUSED_DECOUPLED */
		PT_KF_NONE,
		{ 0u },
		0
	},
	{
		PT_K_LAMP_GRID,
		"lt2_pt_lamp_grid.comp",
		PT_KF_NONE,
		{ 0u },
		0
	},
	{
		PT_K_WF_SORT_PREFIX,
		"lt2_pt_wf_sort_prefix.comp",
		PT_KF_NONE,
		{ 0u },
		0
	},
	{
		PT_K_WF_SORT_SCATTER,
		"lt2_pt_wf_sort_scatter.comp",
		PT_KF_NONE,
		{ 0u },
		0
	},
	{
		PT_K_WF_TRACE,
		"lt2_pt_wf_trace.comp",
		PT_KF_WAVE32,
		{ 0u },
		0
	},
	{
		PT_K_WF_TRACE_POSFETCH,
		"lt2_pt_wf_trace_posfetch.comp",
		PT_KF_WAVE32,
		{ 0u },
		0
	},
	{
		PT_K_WF_SHADE_BSP,
		"lt2_pt_wf_shade_bsp.comp",
		PT_KF_WAVE32 | PT_KF_SPECIALIZED,
		{ 0x0u, 0x1u, 0x2u, 0x3u },
		4
	},
	{
		PT_K_WF_SHADE_MODEL,
		"lt2_pt_wf_shade_model.comp",
		PT_KF_WAVE32 | PT_KF_SPECIALIZED,
		{ 0x0u, 0x1u, 0x2u, 0x3u },
		4
	},
	{
		PT_K_WF_COMBINE,
		"lt2_pt_wf_combine.comp",
		PT_KF_NONE,
		{ 0u },
		0
	},
	{
		PT_K_WF_COMPOSE_RR,
		"lt2_pt_wf_compose_rr.comp",
		PT_KF_NONE,
		{ 0u },
		0
	},
	{
		PT_K_WF_REUSE,
		"lt2_pt_wf_reuse.comp",
		PT_KF_NONE,
		{ 0u },
		0
	},
	{
		PT_K_WF_RESOLVE_RR,
		"lt2_pt_wf_resolve_rr.comp",
		PT_KF_WAVE32 | PT_KF_SPECIALIZED,
		{ 0x0u, 0x1u, 0x2u, 0x3u },
		4
	},
	{
		PT_K_WF_HALF_RESOLVE,
		"lt2_pt_wf_half_resolve.comp",
		PT_KF_NONE,
		{ 0u },
		0
	},
	{
		PT_K_WF_HALF_VIS,
		"lt2_pt_wf_half_vis.comp",
		PT_KF_WAVE32,
		{ 0u },
		0
	},
	{
		PT_K_SHARC_RESOLVE,
		"lt2_pt_sharc_resolve.comp",
		PT_KF_NONE,
		{ 0u },
		0
	},

	/* Photo Mode / Reference unbiased PT kernel */
	{
		PT_K_PT,
		"lt2_pt.comp",
		PT_KF_NONE,
		{ 0u },
		0
	},

	/* PT resolve, ReBLUR denoiser & guides */
	{
		PT_K_RESOLVE_QUAD,
		"lt2_pt_resolve_quad.comp",
		PT_KF_NONE,
		{ 0u },
		0
	},
	{
		PT_K_RESOLVE,
		"lt2_pt_resolve.comp",
		PT_KF_WAVE32 | PT_KF_SPECIALIZED,
		{ 0x7u, 0x3u, 0x1u, 0x0u },
		4
	},
	{
		PT_K_REBLUR_TEMPORAL,
		"lt2_pt_reblur_temporal.comp",
		PT_KF_WAVE32 | PT_KF_SPECIALIZED,
		{ 0x0u, 0x1u, 0x2u, 0x3u },
		4
	},
	{
		PT_K_REBLUR_ATROUS,
		"lt2_pt_reblur_atrous.comp",
		PT_KF_WAVE32 | PT_KF_SPECIALIZED,
		{ 0x0u, 0x1u, 0x2u, 0x3u, 0x4u, 0x5u },
		6
	},
	{
		PT_K_MEAN,
		"lt2_pt_mean.comp",
		PT_KF_NONE,
		{ 0u },
		0
	},
	{
		PT_K_GUIDES,
		"lt2_pt_guides.comp",
		PT_KF_NONE,
		{ 0u },
		0
	},
	{
		PT_K_REFLECT_CUBE_MEAN,
		"lt2_reflect_cube_mean.comp",
		PT_KF_NONE,
		{ 0u },
		0
	},

	/* Glass & water reflections */
	{
		PT_K_REFLECT_GLASS,
		"lt2_reflect_glass.comp",
		PT_KF_WAVE32 | PT_KF_SPECIALIZED,
		{ 0x0u, 0x1u, 0x2u, 0x3u, 0x4u, 0x5u },
		6
	},
	{
		PT_K_REFLECT_GLASS_TRACE,
		"lt2_reflect_glass_trace.comp",
		PT_KF_WAVE32,
		{ 0u },
		0
	},
	{
		PT_K_REFLECT_GLASS_SHADE_BSP,
		"lt2_reflect_glass_shade_bsp.comp",
		PT_KF_WAVE32,
		{ 0u },
		0
	},
	{
		PT_K_REFLECT_GLASS_SHADE_MODEL,
		"lt2_reflect_glass_shade_model.comp",
		PT_KF_WAVE32,
		{ 0u },
		0
	},
	{
		PT_K_REFLECT_GLASS_RESOLVE,
		"lt2_reflect_glass_resolve.comp",
		PT_KF_WAVE32,
		{ 0u },
		0
	},
	{
		PT_K_REFLECT_GLASS_ANCHOR,
		"lt2_reflect_glass_anchor.comp",
		PT_KF_NONE,
		{ 0u },
		0
	},
	{
		PT_K_GLASS,
		"lt2_glass.comp",
		PT_KF_WAVE32,
		{ 0u },
		0
	},
	{
		PT_K_GLASS_TRACE,
		"lt2_glass_trace.comp",
		PT_KF_WAVE32,
		{ 0u },
		0
	},
	{
		PT_K_REFLECT_WATER,
		"lt2_reflect_water.comp",
		PT_KF_SPECIALIZED,
		{ 0x0u, 0x1u, 0x2u, 0x3u, 0x4u, 0x5u, 0x6u, 0x7u },
		8
	},
	{
		PT_K_REFLECT_WATER_TRACE,
		"lt2_reflect_water_trace.comp",
		PT_KF_WAVE32 | PT_KF_SPECIALIZED,
		{ 0x1u, 0x3u, 0x5u, 0x7u },
		4
	},
	{
		PT_K_REFLECT_WATER_SHADE,
		"lt2_reflect_water_shade.comp",
		PT_KF_WAVE32,
		{ 0u },
		0
	},
	{
		PT_K_REFLECT_WATER_SHADE_BSP,
		"lt2_reflect_water_shade_bsp.comp",
		PT_KF_WAVE32,
		{ 0u },
		0
	},
	{
		PT_K_REFLECT_WATER_SHADE_MODEL,
		"lt2_reflect_water_shade_model.comp",
		PT_KF_WAVE32,
		{ 0u },
		0
	},
	{
		PT_K_WATER_UNDER,
		"lt2_pt_water_under.comp",
		PT_KF_WAVE32,
		{ 0u },
		0
	},

	/* Volumetric air & volume sun */
	{
		PT_K_LIGHTS_AIR_MARK,
		"lt2_lights_air_mark.comp",
		PT_KF_NONE,
		{ 0u },
		0
	},
	{
		PT_K_LIGHTS_AIR_CARRY,
		"lt2_lights_air_carry.comp",
		PT_KF_SPECIALIZED,
		{ 0x0u, 0x2u, 0x8u, 0xau },
		4
	},
	{
		PT_K_LIGHTS_AIR,
		"lt2_lights_air.comp",
		PT_KF_WAVE32 | PT_KF_SPECIALIZED,
		{
			0x1u, 0x3u, 0x5u, 0x7u, 0x9u, 0xbu, 0xdu, 0xfu,
			0x0u, 0x2u, 0x4u, 0x6u, 0x8u, 0xau, 0xcu, 0xeu
		},
		16
	},
	{
		PT_K_VOLUME_SUN,
		"lt2_volume_sun.comp",
		PT_KF_WAVE32,
		{ 0u },
		0
	},

	/* Frame & scale */
	{
		PT_K_FINAL,
		"lt2_final.comp",
		PT_KF_NONE,
		{ 0u },
		0
	},
	{
		PT_K_SCALE_DOWN,
		"lt2_scale_down.comp",
		PT_KF_NONE,
		{ 0u },
		0
	},
	{
		PT_K_SCALE_SNAP,
		"lt2_scale_snap.comp",
		PT_KF_NONE,
		{ 0u },
		0
	}
};

const struct pt_kernel_desc *pt_kernel_desc_get(enum pt_kernel_id id)
{
	if ((int)id < 0 || (int)id >= (int)PT_KERNEL_COUNT || !pt_kernel_table[(int)id].base_name)
		return NULL;
	return &pt_kernel_table[(int)id];
}

const char *pt_kernel_key(enum pt_kernel_id id, uint32_t spec, char *buf, size_t buf_size)
{
	const struct pt_kernel_desc *desc = pt_kernel_desc_get(id);

	if (!desc || !buf || !buf_size)
		return "";
	if (!(desc->flags & PT_KF_SPECIALIZED))
	{
		snprintf(buf, buf_size, "%s", desc->base_name);
		return buf;
	}
#ifndef HALO_RELEASE
	{
		int i, found = 0;

		for (i = 0; i < desc->prep_spec_count; i++)
		{
			if (desc->prep_specs[i] == spec)
			{
				found = 1;
				break;
			}
		}
		if (!found)
			host_logf(HOST_LOG_WARN, "vulkan: pt_registry: un-prepared spec 0x%x requested for %s",
				spec, desc->base_name);
	}
#endif
	snprintf(buf, buf_size, "%s@%x", desc->base_name, spec);
	return buf;
}

int pt_kernel_wants_wave32(const char *base_name)
{
	int i;

	if (!base_name)
		return 0;
	for (i = 0; i < (int)PT_KERNEL_COUNT; i++)
	{
		if (pt_kernel_table[i].base_name && !strcmp(pt_kernel_table[i].base_name, base_name))
			return (pt_kernel_table[i].flags & PT_KF_WAVE32) != 0u;
	}
	return 0;
}

static void pt_prepare_one(enum pt_kernel_id id)
{
	const struct pt_kernel_desc *desc = pt_kernel_desc_get(id);

	if (desc)
		xgpu_vulkan_lt2_kernel_prepare(desc->base_name);
}

static void pt_prepare_spec(enum pt_kernel_id id, uint32_t spec)
{
	const struct pt_kernel_desc *desc = pt_kernel_desc_get(id);
	char key[128];

	if (!desc)
		return;
	snprintf(key, sizeof(key), "%s@%x", desc->base_name, spec);
	xgpu_vulkan_lt2_kernel_prepare(key);
}

static void pt_prepare_specs(enum pt_kernel_id id, const uint32_t *specs, int count)
{
	int i;

	for (i = 0; i < count; i++)
		pt_prepare_spec(id, specs[i]);
}

static void pt_prepare_all_specs(enum pt_kernel_id id)
{
	const struct pt_kernel_desc *desc = pt_kernel_desc_get(id);

	if (!desc)
		return;
	if (!(desc->flags & PT_KF_SPECIALIZED) || desc->prep_spec_count <= 0)
	{
		xgpu_vulkan_lt2_kernel_prepare(desc->base_name);
		return;
	}
	pt_prepare_specs(id, desc->prep_specs, desc->prep_spec_count);
}

void pt_registry_prepare_glass(void)
{
	pt_prepare_all_specs(PT_K_REFLECT_GLASS);
	pt_prepare_one(PT_K_REFLECT_GLASS_TRACE);
	pt_prepare_one(PT_K_REFLECT_GLASS_SHADE_BSP);
	pt_prepare_one(PT_K_REFLECT_GLASS_SHADE_MODEL);
	pt_prepare_one(PT_K_REFLECT_GLASS_RESOLVE);
	pt_prepare_one(PT_K_REFLECT_GLASS_ANCHOR);
	pt_prepare_one(PT_K_GLASS);
	pt_prepare_one(PT_K_GLASS_TRACE);
	pt_prepare_all_specs(PT_K_REFLECT_WATER);
	pt_prepare_all_specs(PT_K_REFLECT_WATER_TRACE);
	pt_prepare_one(PT_K_REFLECT_WATER_SHADE_BSP);
	pt_prepare_one(PT_K_REFLECT_WATER_SHADE_MODEL);
	pt_prepare_one(PT_K_WATER_UNDER);
}

void pt_registry_prepare(int pt_on, int wavefront, int rr_capable, int prefer_wave32,
	int ray_sort, int fused_di, int restir_gi_or_spec, int sharc, int sources_only, int ser_ready)
{
	static const uint32_t di_unified_base[6] = { 0x0u, 0x2u, 0x4u, 0x8u, 0xau, 0xcu };
	static const uint32_t di_unified_rr[6] = { 0x1u, 0x3u, 0x5u, 0x9u, 0xbu, 0xdu };
	static const uint32_t shade_dec_base_fused[4] = { 0x2u, 0x3u, 0x12u, 0x13u };
	static const uint32_t shade_dec_base_split[4] = { 0x0u, 0x1u, 0x10u, 0x11u };
	static const uint32_t shade_dec_rr_fused[4] = { 0xau, 0xbu, 0x1au, 0x1bu };
	static const uint32_t shade_dec_rr_split[4] = { 0x8u, 0x9u, 0x18u, 0x19u };
	static const uint32_t fused_dec_base[24] = {
		0x0u, 0x2u, 0x3u, 0x10u, 0x12u, 0x13u,
		0x20u, 0x22u, 0x23u, 0x30u, 0x32u, 0x33u,
		0x40u, 0x42u, 0x43u, 0x50u, 0x52u, 0x53u,
		0x60u, 0x62u, 0x63u, 0x70u, 0x72u, 0x73u
	};
	static const uint32_t fused_dec_base_fused[8] = {
		0x2u, 0x12u, 0x22u, 0x32u,
		0x42u, 0x52u, 0x62u, 0x72u
	};
	static const uint32_t fused_dec_rr[8] = {
		0xbu, 0x1bu, 0x2bu, 0x3bu,
		0x4bu, 0x5bu, 0x6bu, 0x7bu
	};
	static const uint32_t resolve_rr_specs[2] = { 0x1u, 0x3u };
	static const uint32_t air_pt_specs[8] = { 0x1u, 0x3u, 0x5u, 0x7u, 0x9u, 0xbu, 0xdu, 0xfu };
	static const uint32_t air_hybrid_specs[8] = { 0x0u, 0x2u, 0x4u, 0x6u, 0x8u, 0xau, 0xcu, 0xeu };

	(void)fused_di;
	if (!sources_only)
		pt_prepare_one(PT_K_FINAL);

	if (pt_on)
	{
		pt_prepare_one(PT_K_REFLECT_CUBE_MEAN);
		if (wavefront)
		{
			const char *env_fused_dec = getenv("HALO_PT_FUSED_DECOUPLED");
			const char *env_fused_res = getenv("HALO_PT_FUSED_RESOLVE");
			const char *env_restir_gi = getenv("HALO_PT_RESTIR_GI");
			const char *env_restir_spec = getenv("HALO_PT_RESTIR_SPEC");
			const char *env_lamp_bvh = getenv("HALO_PT_LAMP_BVH");
			int fused_dec_on = (!env_fused_dec || !*env_fused_dec) ? prefer_wave32 :
				(strcmp(env_fused_dec, "0") != 0);
			int fused_resolve_on = !(env_fused_res && !strcmp(env_fused_res, "0"));
			int restir_explicit = (env_restir_gi && *env_restir_gi && strcmp(env_restir_gi, "0") != 0) ||
				(env_restir_spec && *env_restir_spec && strcmp(env_restir_spec, "0") != 0);
			/* Under DLSS-RR, ReSTIR GI/Spec default off unless explicitly overridden
			 * (xgpu_vulkan_lt2.c:4160, 4179); pure 1-spp STBN + SHaRC feeds compose_rr. */
			int restir_active = restir_gi_or_spec && (!rr_capable || restir_explicit);
			int sort_active = ray_sort && !ser_ready;
			int lamp_bvh_on = !(env_lamp_bvh && !strcmp(env_lamp_bvh, "0"));

			/* When DLSS-RR is active, defer non-RR variants to lazy on-demand
			 * compilation so runtime DLSS-RR <-> SMAA toggles still work without
			 * burning cold-boot shader compile time. */
			if (rr_capable)
				pt_prepare_specs(PT_K_WF_DI_UNIFIED, di_unified_rr, 6);
			else
				pt_prepare_specs(PT_K_WF_DI_UNIFIED, di_unified_base, 6);
			pt_prepare_one(PT_K_WF_REGIR_BUILD);
			/* ui.map (no-lattice skybox) always dispatches shade_dec@0 to write the
			 * 9-texel PT default-light parameter row; keep @0 prepared for zero menu stall. */
			if (rr_capable || fused_resolve_on)
				pt_prepare_spec(PT_K_WF_DI_SHADE_UNIFIED_DECOUPLED, 0x0u);
			if (rr_capable)
			{
				pt_prepare_specs(PT_K_WF_DI_SHADE_UNIFIED_DECOUPLED,
					fused_resolve_on ? shade_dec_rr_fused : shade_dec_rr_split, 4);
			}
			else
			{
				pt_prepare_specs(PT_K_WF_DI_SHADE_UNIFIED_DECOUPLED,
					fused_resolve_on ? shade_dec_base_fused : shade_dec_base_split, 4);
			}
			/* split_bounce (PT_K_WF_BOUNCE_RAYGEN) is only dispatched when fused_dec_on. */
			if (fused_dec_on)
			{
				uint32_t bounce_spec = (fused_resolve_on ? 1u : 0u) | (rr_capable ? 4u : 0u);

				pt_prepare_spec(PT_K_WF_BOUNCE_RAYGEN, bounce_spec);
				if (sort_active)
					pt_prepare_spec(PT_K_WF_BOUNCE_RAYGEN, bounce_spec | 2u);
			}
			if (fused_dec_on)
			{
				if (rr_capable)
					pt_prepare_specs(PT_K_WF_DI_FUSED_DECOUPLED, fused_dec_rr, 8);
				else if (fused_resolve_on)
					pt_prepare_specs(PT_K_WF_DI_FUSED_DECOUPLED, fused_dec_base_fused, 8);
				else
					pt_prepare_specs(PT_K_WF_DI_FUSED_DECOUPLED, fused_dec_base, 24);
			}
			pt_prepare_one(PT_K_WF_DI_VIS);
			/* World-space lamp grid is only dispatched when HALO_PT_LAMP_BVH=0 (fallback);
			 * skip eager startup compile when Lamp BVH is enabled (default ON). */
			if (!lamp_bvh_on)
				pt_prepare_one(PT_K_LAMP_GRID);
			/* When hardware SER is ready, bounce traversal and BSP/model shading run in
			 * the SER RT pipeline; skip the heavy compute bounce fallback shaders. */
			if (!ser_ready)
			{
				struct xgpu_vulkan_capabilities caps;

				if (sort_active)
				{
					pt_prepare_one(PT_K_WF_SORT_PREFIX);
					pt_prepare_one(PT_K_WF_SORT_SCATTER);
				}
				xgpu_vulkan_capabilities(&caps);
				pt_prepare_one(caps.ray_tracing_position_fetch ? PT_K_WF_TRACE_POSFETCH : PT_K_WF_TRACE);
				pt_prepare_all_specs(PT_K_WF_SHADE_BSP);
				pt_prepare_all_specs(PT_K_WF_SHADE_MODEL);
			}
			if (!fused_resolve_on)
			{
				pt_prepare_one(PT_K_WF_COMBINE);
				if (restir_active)
					pt_prepare_one(PT_K_WF_REUSE);
			}
			else
			{
				if (!restir_active)
					pt_prepare_one(PT_K_WF_COMPOSE_RR);
				else if (rr_capable)
					pt_prepare_specs(PT_K_WF_RESOLVE_RR, resolve_rr_specs, 2);
				else
				{
					pt_prepare_spec(PT_K_WF_RESOLVE_RR, 0x0u);
					pt_prepare_one(PT_K_WF_HALF_RESOLVE);
					pt_prepare_one(PT_K_WF_HALF_VIS);
				}
			}
			if (sharc)
				pt_prepare_one(PT_K_SHARC_RESOLVE);
		}
		else
		{
			pt_prepare_one(PT_K_PT);
		}
		/* Local denoiser (ReBLUR) and fallback resolve are bypassed while DLSS-RR is active;
		 * defer them to lazy on-demand compilation if DLSS-RR is toggled off at runtime. */
		if (!rr_capable)
		{
			pt_prepare_one(PT_K_RESOLVE_QUAD);
			pt_prepare_all_specs(PT_K_RESOLVE);
			pt_prepare_all_specs(PT_K_REBLUR_TEMPORAL);
			pt_prepare_all_specs(PT_K_REBLUR_ATROUS);
		}
		if (rr_capable)
			pt_prepare_one(PT_K_GUIDES);
	}

	/* Air, scale, and glass/water reflections */
	pt_prepare_one(PT_K_MEAN);
	pt_prepare_one(PT_K_LIGHTS_AIR_MARK);
	pt_prepare_all_specs(PT_K_LIGHTS_AIR_CARRY);
	pt_prepare_specs(PT_K_LIGHTS_AIR, air_pt_specs, 8);
	if (!sources_only)
		pt_prepare_specs(PT_K_LIGHTS_AIR, air_hybrid_specs, 8);
	/* Live wavefront PT at scale == 1 never dispatches scale_down / scale_snap;
	 * skip eager startup compile unless HALO_LT2_SCALE > 1 or non-PT/non-wavefront mode
	 * (lazy compilation still handles any runtime override). */
	{
		const char *scale_env = getenv("HALO_LT2_SCALE");
		int scale_one = !scale_env || !*scale_env || atoi(scale_env) <= 1;

		if (!(pt_on && wavefront && sources_only && scale_one))
		{
			pt_prepare_one(PT_K_SCALE_DOWN);
			pt_prepare_one(PT_K_SCALE_SNAP);
		}
	}
	pt_registry_prepare_glass();
}
