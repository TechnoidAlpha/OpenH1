/*
PT_REGISTRY.C

Single-source declarative pipeline registry for Path Tracing, Wavefront PT,
glass/water reflections, volumetric air, and support compute kernels.
*/

#include "pt_registry.h"
#include "pt_config.h"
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
		PT_KF_SPECIALIZED,
		{
			0x0u, 0x2u, 0x4u, 0x8u, 0xau, 0xcu,
			0x1u, 0x3u, 0x5u, 0x9u, 0xbu, 0xdu
		},
		12
	},
	{
		PT_K_WF_REGIR_BUILD,
		"lt2_pt_regir_build.comp",
		PT_KF_NONE,
		{ 0u },
		0
	},
	{
		PT_K_WF_HOT_LAMPS_PACK,
		"lt2_pt_hot_lamps_pack.comp",
		PT_KF_NONE,
		{ 0u },
		0
	},
	{
		PT_K_WF_DI_SHADE_UNIFIED,
		"lt2_pt_wf_di_shade_unified.comp",
		PT_KF_NONE,
		{ 0u },
		0
	},
	{
		PT_K_WF_DI_SHADE_UNIFIED_DECOUPLED,
		"lt2_pt_wf_di_shade_unified_decoupled.comp",
		PT_KF_SPECIALIZED,
		{
			0x0u, 0x1u, 0x2u, 0x3u, 0x10u, 0x11u, 0x12u, 0x13u,
			0x8u, 0x9u, 0xau, 0xbu, 0x18u, 0x19u, 0x1au, 0x1bu,
			0x2au, 0x2bu, 0x3au, 0x3bu,
			0x4u, 0x5u, 0x6u, 0x7u, 0x14u, 0x15u, 0x16u, 0x17u,
			0xcu, 0xdu, 0xeu, 0xfu, 0x1cu, 0x1du, 0x1eu, 0x1fu
		},
		36
	},
	{
		PT_K_WF_DI_VIS,
		"lt2_pt_wf_di_vis.comp",
		PT_KF_SPECIALIZED,
		{ 0x0u, 0x1u, 0x2u, 0x3u, 0x4u, 0x5u, 0x6u, 0x7u },
		8
	},
	{
		PT_K_WF_BOUNCE_RAYGEN,
		"lt2_pt_wf_bounce_raygen.comp",
		PT_KF_SPECIALIZED,
		{ 0x0u, 0x1u, 0x2u, 0x3u, 0x4u, 0x5u, 0x6u, 0x7u },
		8
	},
	{
		PT_K_WF_DI_FUSED_DECOUPLED,
		"lt2_pt_wf_di_fused_decoupled.comp",
		PT_KF_SPECIALIZED,
		{
			0x0u, 0x2u, 0x6u, 0x10u, 0x12u, 0x16u,
			0x20u, 0x22u, 0x26u, 0x30u, 0x32u, 0x36u,
			0x40u, 0x42u, 0x46u, 0x50u, 0x52u, 0x56u,
			0x60u, 0x62u, 0x66u, 0x70u, 0x72u, 0x76u,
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
		PT_KF_NONE,
		{ 0u },
		0
	},
	{
		PT_K_WF_TRACE_POSFETCH,
		"lt2_pt_wf_trace_posfetch.comp",
		PT_KF_NONE,
		{ 0u },
		0
	},
	{
		PT_K_WF_SHADE_BSP,
		"lt2_pt_wf_shade_bsp.comp",
		PT_KF_SPECIALIZED,
		{ 0x0u, 0x1u, 0x2u, 0x3u },
		4
	},
	{
		PT_K_WF_SHADE_MODEL,
		"lt2_pt_wf_shade_model.comp",
		PT_KF_SPECIALIZED,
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
		PT_KF_SPECIALIZED,
		{ 0x0u, 0x1u, 0x2u, 0x3u },
		4
	},
	{
		PT_K_WF_HALF_RESOLVE,
		"lt2_pt_wf_half_resolve.comp",
		PT_KF_SPECIALIZED,
		{ 0x0u, 0x2u, 0x3u, 0x6u, 0x7u },
		5
	},
	{
		PT_K_WF_HALF_VIS,
		"lt2_pt_wf_half_vis.comp",
		PT_KF_NONE,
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
		PT_KF_SPECIALIZED,
		{ 0x7u, 0x3u, 0x1u, 0x0u },
		4
	},
	{
		PT_K_REBLUR_TEMPORAL,
		"lt2_pt_reblur_temporal.comp",
		PT_KF_SPECIALIZED,
		{ 0x0u, 0x1u, 0x2u, 0x3u },
		4
	},
	{
		PT_K_REBLUR_ATROUS,
		"lt2_pt_reblur_atrous.comp",
		PT_KF_SPECIALIZED,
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
		PT_KF_SPECIALIZED,
		{ 0x0u, 0x1u, 0x2u, 0x3u, 0x4u, 0x5u },
		6
	},
	{
		PT_K_REFLECT_GLASS_TRACE,
		"lt2_reflect_glass_trace.comp",
		PT_KF_NONE,
		{ 0u },
		0
	},
	{
		PT_K_REFLECT_GLASS_SHADE_BSP,
		"lt2_reflect_glass_shade_bsp.comp",
		PT_KF_NONE,
		{ 0u },
		0
	},
	{
		PT_K_REFLECT_GLASS_SHADE_MODEL,
		"lt2_reflect_glass_shade_model.comp",
		PT_KF_NONE,
		{ 0u },
		0
	},
	{
		PT_K_REFLECT_GLASS_RESOLVE,
		"lt2_reflect_glass_resolve.comp",
		PT_KF_NONE,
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
		PT_KF_NONE,
		{ 0u },
		0
	},
	{
		PT_K_GLASS_TRACE,
		"lt2_glass_trace.comp",
		PT_KF_NONE,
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
		PT_KF_SPECIALIZED,
		{ 0x1u, 0x3u, 0x5u, 0x7u },
		4
	},
	{
		PT_K_REFLECT_WATER_SHADE,
		"lt2_reflect_water_shade.comp",
		PT_KF_NONE,
		{ 0u },
		0
	},
	{
		PT_K_REFLECT_WATER_SHADE_BSP,
		"lt2_reflect_water_shade_bsp.comp",
		PT_KF_NONE,
		{ 0u },
		0
	},
	{
		PT_K_REFLECT_WATER_SHADE_MODEL,
		"lt2_reflect_water_shade_model.comp",
		PT_KF_NONE,
		{ 0u },
		0
	},
	{
		PT_K_WATER_UNDER,
		"lt2_pt_water_under.comp",
		PT_KF_NONE,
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
		PT_KF_SPECIALIZED,
		{
			0x1u, 0x3u, 0x5u, 0x7u, 0x9u, 0xbu, 0xdu, 0xfu,
			0x0u, 0x2u, 0x4u, 0x6u, 0x8u, 0xau, 0xcu, 0xeu
		},
		16
	},
	{
		PT_K_VOLUME_SUN,
		"lt2_volume_sun.comp",
		PT_KF_NONE,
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

static int pt_name_is_compute(const char *base_name)
{
	size_t len;

	if (!base_name)
		return 0;
	len = strlen(base_name);
	return len > 5u && !strcmp(base_name + len - 5u, ".comp");
}

/* Explicit Wave64 denylist for non-table compute kernels whose algorithm relies
 * on Wave64 (e.g. gl_NumSubgroups == 1u zero-LDS / zero-barrier fast path).
 * Registered pt_kernel_table entries opt out via PT_KF_WAVE64. */
static const char *const pt_wave64_denylist[] =
{
	"lt2_visbuf_classify.comp",
	/* Wave 48C silicon-measured on RDNA 3.5: low-VGPR bandwidth/sky passes where Wave64
	 * (Occ=24..32) beats Wave32 (Occ=16): sky_clouds (+0.057 ms), sun_flare (+0.040 ms),
	 * bloom_down (+0.026 ms), sky_compose (+0.026 ms). */
	"lt2_sky_clouds.comp",
	"lt2_pt_sun_flare.comp",
	"lt2_pt_bloom_down.comp",
	"lt2_sky_compose.comp"
};

int pt_kernel_wants_wave32(const char *base_name)
{
	int i;

	if (!pt_name_is_compute(base_name))
		return 0;
	for (i = 0; i < (int)(sizeof(pt_wave64_denylist) / sizeof(pt_wave64_denylist[0])); i++)
	{
		if (!strcmp(pt_wave64_denylist[i], base_name))
			return 0;
	}
	for (i = 0; i < (int)PT_KERNEL_COUNT; i++)
	{
		if (pt_kernel_table[i].base_name && !strcmp(pt_kernel_table[i].base_name, base_name))
			return (pt_kernel_table[i].flags & PT_KF_WAVE64) == 0u;
	}
	/* Wave 48C: All .comp compute kernels default to Wave32 on RDNA 3/3.5
	 * (unlocking VOPD dual-issue, eliminating SGPR spills, and halving divergence
	 * across bloom, clouds, blood, sun_flare, volume_grid, weather, and support passes). */
	return 1;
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

static void pt_prepare_specs_or(enum pt_kernel_id id, const uint32_t *specs, int count, uint32_t or_mask)
{
	int i;

	for (i = 0; i < count; i++)
		pt_prepare_spec(id, specs[i] | or_mask);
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

static int pt_prep_skipped;
static int pt_prep_mode_valid;
static int pt_prep_pt_on;
static int pt_prep_wavefront;
static int pt_prep_sources_only;
static int pt_prep_ser_ready;

int pt_registry_last_skipped(void)
{
	return pt_prep_skipped;
}

static void pt_registry_prepare_glass_for(int pt_on, int wavefront, int sources_only, int ser_ready, int count_skips)
{
	int live_mode2 = pt_on && wavefront && sources_only;

	if (!live_mode2)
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
		return;
	}
	{
		const struct pt_config *cfg = pt_config_get();
		int ser_water_on = ser_ready && cfg->ser_water;
		int ser_glass_mode = ser_ready ? cfg->ser_glass : 0;
		int wf_reflect_on = cfg->wf_reflect;
		int glass_block_one = cfg->glass_block <= 1;
		int skipped = 0;

		/* Forward glass monolithic fallback (lt2_reflect_glass.comp):
		 * block is always 1x1 unless HALO_LT2_GLASS_BLOCK > 1 (skip @0, @2, @4);
		 * own_glass=1 (@3) routes to wavefront glass (or SER when mode >= 2);
		 * unanchored mirror (@1) routes to SER when ser_glass_mode != 0. */
		if (glass_block_one)
		{
			skipped += 3;
			if (!ser_glass_mode)
				pt_prepare_spec(PT_K_REFLECT_GLASS, 0x1u);
			else
				skipped++;
			if (!wf_reflect_on && ser_glass_mode < 2)
				pt_prepare_spec(PT_K_REFLECT_GLASS, 0x3u);
			else
				skipped++;
			pt_prepare_spec(PT_K_REFLECT_GLASS, 0x5u);
		}
		else
		{
			pt_prepare_all_specs(PT_K_REFLECT_GLASS);
		}
		/* Sparse forward glass uses compute wavefront unless HALO_PT_SER_GLASS >= 2. */
		if (ser_glass_mode >= 2)
		{
			skipped += 3;
		}
		else
		{
			pt_prepare_one(PT_K_REFLECT_GLASS_TRACE);
			pt_prepare_one(PT_K_REFLECT_GLASS_SHADE_BSP);
			pt_prepare_one(PT_K_REFLECT_GLASS_SHADE_MODEL);
		}
		pt_prepare_one(PT_K_REFLECT_GLASS_RESOLVE);
		pt_prepare_one(PT_K_REFLECT_GLASS_ANCHOR);
		/* Breakable glass panes/shards: deterministic wavefront compute (lt2_glass_trace.comp)
		 * runs whenever wf_reflect_on && ser_glass_mode < 2 (default ser_glass=1);
		 * Hardware SER replaces both compute kernels only for ser_glass_mode >= 2 (or wf_reflect=0). */
		if (ser_glass_mode >= 2)
		{
			skipped += 2;
		}
		else if (wf_reflect_on)
		{
			skipped += 1;
			pt_prepare_one(PT_K_GLASS_TRACE);
		}
		else if (ser_glass_mode != 0)
		{
			skipped += 2;
		}
		else
		{
			pt_prepare_one(PT_K_GLASS);
			pt_prepare_one(PT_K_GLASS_TRACE);
		}
		/* Water reflections: SER replaces all 14 compute water kernels;
		 * non-SER wavefront replaces the 8 monolithic lt2_reflect_water.comp specs. */
		if (ser_water_on)
		{
			skipped += 14;
		}
		else if (wf_reflect_on)
		{
			skipped += 8;
			pt_prepare_all_specs(PT_K_REFLECT_WATER_TRACE);
			pt_prepare_one(PT_K_REFLECT_WATER_SHADE_BSP);
			pt_prepare_one(PT_K_REFLECT_WATER_SHADE_MODEL);
		}
		else
		{
			pt_prepare_all_specs(PT_K_REFLECT_WATER);
			pt_prepare_all_specs(PT_K_REFLECT_WATER_TRACE);
			pt_prepare_one(PT_K_REFLECT_WATER_SHADE_BSP);
			pt_prepare_one(PT_K_REFLECT_WATER_SHADE_MODEL);
		}
		pt_prepare_one(PT_K_WATER_UNDER);
		if (count_skips)
			pt_prep_skipped += skipped;
	}
}

void pt_registry_prepare_glass(void)
{
	if (pt_prep_mode_valid)
		pt_registry_prepare_glass_for(pt_prep_pt_on, pt_prep_wavefront, pt_prep_sources_only, pt_prep_ser_ready, 0);
	else
		pt_registry_prepare_glass_for(0, 0, 0, 0, 0);
}

void pt_registry_prepare(int pt_on, int wavefront, int rr_capable, int prefer_wave32,
	int ray_sort, int fused_di, int restir_gi_or_spec, int sharc, int sources_only, int ser_ready)
{
	static const uint32_t di_unified_base[6] = { 0x0u, 0x2u, 0x4u, 0x8u, 0xau, 0xcu };
	static const uint32_t di_unified_base_regir[4] = { 0x0u, 0x4u, 0x8u, 0xcu };
	static const uint32_t di_unified_base_noregir[4] = { 0x0u, 0x2u, 0x8u, 0xau };
	static const uint32_t di_unified_rr[6] = { 0x1u, 0x3u, 0x5u, 0x9u, 0xbu, 0xdu };
	static const uint32_t di_unified_rr_regir[4] = { 0x1u, 0x5u, 0x9u, 0xdu };
	static const uint32_t di_unified_rr_noregir[4] = { 0x1u, 0x3u, 0x9u, 0xbu };
	static const uint32_t di_unified_rr_prim[6] = { 0x10u, 0x12u, 0x14u, 0x18u, 0x1au, 0x1cu };
	static const uint32_t di_unified_rr_prim_regir[4] = { 0x10u, 0x14u, 0x18u, 0x1cu };
	static const uint32_t di_unified_rr_prim_noregir[4] = { 0x10u, 0x12u, 0x18u, 0x1au };
	static const uint32_t crr_dyn[8] = { 0x0u, 0x2u, 0x4u, 0x6u, 0x10u, 0x12u, 0x14u, 0x16u };
	static const uint32_t sun_flare_specs[8] = { 0x1u, 0x3u, 0x5u, 0x7u, 0x9u, 0xbu, 0xdu, 0xfu };
	static const uint32_t shade_dec_base_fused[4] = { 0x2u, 0x3u, 0x12u, 0x13u };
	static const uint32_t shade_dec_base_split[4] = { 0x0u, 0x1u, 0x10u, 0x11u };
	static const uint32_t shade_dec_rr_fused[4] = { 0xau, 0xbu, 0x1au, 0x1bu };
	static const uint32_t shade_dec_rr_split[4] = { 0x8u, 0x9u, 0x18u, 0x19u };
	static const uint32_t fused_dec_base[16] = {
		0x0u, 0x2u, 0x10u, 0x12u,
		0x20u, 0x22u, 0x30u, 0x32u,
		0x40u, 0x42u, 0x50u, 0x52u,
		0x60u, 0x62u, 0x70u, 0x72u
	};
	static const uint32_t fused_dec_base_fused[8] = {
		0x2u, 0x12u, 0x22u, 0x32u,
		0x42u, 0x52u, 0x62u, 0x72u
	};
	static const uint32_t fused_dec_base_fused_noregir[4] = {
		0x2u, 0x12u, 0x42u, 0x52u
	};
	static const uint32_t fused_dec_base_inline[8] = {
		0x6u, 0x16u, 0x26u, 0x36u,
		0x46u, 0x56u, 0x66u, 0x76u
	};
	static const uint32_t fused_dec_base_inline_noregir[4] = {
		0x6u, 0x16u, 0x46u, 0x56u
	};
	static const uint32_t fused_dec_rr[8] = {
		0xbu, 0x1bu, 0x2bu, 0x3bu,
		0x4bu, 0x5bu, 0x6bu, 0x7bu
	};
	static const uint32_t fused_dec_rr_noregir[4] = {
		0xbu, 0x1bu, 0x4bu, 0x5bu
	};
	static const uint32_t di_vis_fused_specs[4] = { 0x4u, 0x5u, 0x6u, 0x7u };
	static const uint32_t di_vis_split_specs[4] = { 0x0u, 0x1u, 0x2u, 0x3u };
	static const uint32_t resolve_rr_specs[2] = { 0x1u, 0x3u };
	static const uint32_t half_resolve_live[4] = { 0x2u, 0x3u, 0x6u, 0x7u };
	static const uint32_t reblur_temporal_half[2] = { 0x2u, 0x3u };
	static const uint32_t reblur_atrous_4pass[4] = { 0x0u, 0x1u, 0x2u, 0x4u };
	static const uint32_t reblur_atrous_3pass[3] = { 0x0u, 0x2u, 0x5u };
	static const uint32_t reblur_atrous_2pass[2] = { 0x1u, 0x2u };
	static const uint32_t air_pt_specs[8] = { 0x1u, 0x3u, 0x5u, 0x7u, 0x9u, 0xbu, 0xdu, 0xfu };
	static const uint32_t air_hybrid_specs[8] = { 0x0u, 0x2u, 0x4u, 0x6u, 0x8u, 0xau, 0xcu, 0xeu };
	const struct pt_config *cfg = pt_config_get();
	int scale_one = cfg->lt2_scale <= 1;
	int live_mode2 = pt_on && wavefront && sources_only;

	pt_prep_skipped = 0;
	(void)restir_gi_or_spec;
	pt_prep_mode_valid = 1;
	pt_prep_pt_on = pt_on;
	pt_prep_wavefront = wavefront;
	pt_prep_sources_only = sources_only;
	pt_prep_ser_ready = ser_ready;

	if (!sources_only)
		pt_prepare_one(PT_K_FINAL);
	else
		pt_prep_skipped++;

	if (pt_on)
	{
		pt_prepare_one(PT_K_REFLECT_CUBE_MEAN);
		if (wavefront)
		{
			int fused_dec_on = cfg->di_fused >= 0 ? cfg->di_fused : (fused_di || prefer_wave32);
			int fused_resolve_on = cfg->fused_resolve;
			int ser_di_unified_on = ser_ready && cfg->ser_di_unified;
			int inline_di_vis_on = fused_dec_on && !ser_di_unified_on && fused_resolve_on && !rr_capable &&
				(cfg->amd_inline_di_vis >= 0 ? cfg->amd_inline_di_vis : xgpu_vulkan_prefer_wave32());
			int restir_explicit = (cfg->restir_gi == 1) || (cfg->restir_spec == 1);
			/* ReSTIR GI/Spec default off across both DLSS-RR and ReBLUR unless explicitly
			 * overridden (xgpu_vulkan_lt2.c); pure 1-spp STBN + SHaRC feeds compose_rr. */
			int restir_active = restir_explicit;
			int sort_active = ray_sort && !ser_ready;
			int lamp_bvh_on = cfg->lamp_bvh;
			int regir_on = cfg->regir;
			int checker_di_on = cfg->checker_di;
			int reblur_on = cfg->reblur;
			int reblur_passes = cfg->reblur_passes;
			int rr_checker_on = 0;
			int ser_inline_on = 0;

			{
				struct xgpu_vulkan_capabilities ser_caps;
				const char *inline_env = getenv("HALO_PT_SER_INLINE_RAYGEN");

				xgpu_vulkan_capabilities(&ser_caps);
				rr_checker_on = (rr_capable || !restir_active) && checker_di_on &&
					(cfg->rr_checker_di >= 0 ? cfg->rr_checker_di : !ser_caps.pt_recommended);
				ser_inline_on = ser_ready && rr_capable && fused_resolve_on && !restir_active &&
					!rr_checker_on && !sort_active && !ser_di_unified_on && cfg->spp_auto &&
					(!inline_env || !*inline_env || atoi(inline_env) != 0);
			}

			/* Split DI (di_unified + di_shade_unified_decoupled) is bypassed in live Mode-2 PT
			 * whenever fused decoupled DI is active (AMD default); keep only shade_dec@0 for
			 * ui.map's no-lattice skybox parameter row. Lazy compile still covers runtime toggles. */
			if (live_mode2 && fused_dec_on)
			{
				pt_prep_skipped += 12; /* all PT_K_WF_DI_UNIFIED specs */
			}
			else if (rr_capable)
			{
				if (live_mode2)
				{
					const uint32_t *rr_s = regir_on ? di_unified_rr_regir : di_unified_rr_noregir;
					const uint32_t *prim_s = regir_on ? di_unified_rr_prim_regir : di_unified_rr_prim_noregir;

					/* Prewarm both GUIDE_PREV (0x20) and VisBuf primary-RR-guide (0x10 vs 0x01)
					 * variants for sunlit & sunless frames (e.g. @3c outdoors and @34 indoors)
					 * so walking into an indoor corridor never hits libnvidia-gpucomp.so. */
					pt_prepare_specs(PT_K_WF_DI_UNIFIED, rr_s, 4);
					pt_prepare_specs(PT_K_WF_DI_UNIFIED, prim_s, 4);
					pt_prepare_specs_or(PT_K_WF_DI_UNIFIED, rr_s, 4, 0x20u);
					pt_prepare_specs_or(PT_K_WF_DI_UNIFIED, prim_s, 4, 0x20u);
					pt_prep_skipped += 8;
				}
				else
				{
					pt_prepare_specs(PT_K_WF_DI_UNIFIED, di_unified_rr, 6);
					pt_prepare_specs_or(PT_K_WF_DI_UNIFIED, di_unified_rr, 6, 0x20u);
					pt_prepare_specs_or(PT_K_WF_DI_UNIFIED, di_unified_rr_prim, 6, 0x20u);
					pt_prep_skipped += 6;
				}
			}
			else
			{
				if (live_mode2)
				{
					const uint32_t *base_s = regir_on ? di_unified_base_regir : di_unified_base_noregir;

					pt_prepare_specs(PT_K_WF_DI_UNIFIED, base_s, 4);
					pt_prepare_specs_or(PT_K_WF_DI_UNIFIED, base_s, 4, 0x20u);
					pt_prep_skipped += 8;
				}
				else
				{
					pt_prepare_specs(PT_K_WF_DI_UNIFIED, di_unified_base, 6);
					pt_prepare_specs_or(PT_K_WF_DI_UNIFIED, di_unified_base, 6, 0x20u);
					pt_prep_skipped += 6;
				}
			}

			if (!live_mode2 || regir_on)
				pt_prepare_one(PT_K_WF_REGIR_BUILD);
			else
				pt_prep_skipped++;
			pt_prepare_one(PT_K_WF_HOT_LAMPS_PACK);

			/* ui.map (no-lattice skybox) always dispatches shade_dec@0 to write the
			 * 9-texel PT default-light parameter row; keep @0 prepared for zero menu stall. */
			if (live_mode2 && fused_dec_on)
			{
				pt_prepare_spec(PT_K_WF_DI_SHADE_UNIFIED_DECOUPLED, 0x0u);
				pt_prep_skipped += 4;
			}
			else
			{
				const uint32_t *shade_s;

				if (rr_capable || fused_resolve_on)
					pt_prepare_spec(PT_K_WF_DI_SHADE_UNIFIED_DECOUPLED, 0x0u);
				if (rr_capable)
					shade_s = fused_resolve_on ? shade_dec_rr_fused : shade_dec_rr_split;
				else
					shade_s = fused_resolve_on ? shade_dec_base_fused : shade_dec_base_split;
				if (rr_capable && fused_resolve_on && ser_inline_on)
				{
					/* Ada SER inline raygen dispatches SPEC_NO_BOUNCE (@2a/@2b/@3a/@3b) and
					 * never runs bounce raygen or compaction inside shade_unified_decoupled. */
					pt_prepare_specs_or(PT_K_WF_DI_SHADE_UNIFIED_DECOUPLED, shade_s, 4, 0x20u);
					pt_prep_skipped += 4;
				}
				else
				{
					pt_prepare_specs(PT_K_WF_DI_SHADE_UNIFIED_DECOUPLED, shade_s, 4);
					if (sort_active)
						pt_prepare_specs_or(PT_K_WF_DI_SHADE_UNIFIED_DECOUPLED, shade_s, 4, 0x4u);
				}
				pt_prep_skipped += 4; /* opposite RR/non-RR set deferred */
			}
			/* split_bounce (PT_K_WF_BOUNCE_RAYGEN) is only dispatched when fused_dec_on. */
			if (fused_dec_on)
			{
				uint32_t bounce_spec = (fused_resolve_on ? 1u : 0u) | (rr_capable ? 4u : 0u);

				pt_prepare_spec(PT_K_WF_BOUNCE_RAYGEN, bounce_spec);
				if (!rr_capable)
					pt_prepare_spec(PT_K_WF_BOUNCE_RAYGEN, bounce_spec | 8u);
				if (sort_active)
					pt_prepare_spec(PT_K_WF_BOUNCE_RAYGEN, bounce_spec | 2u);
				else
					pt_prep_skipped++;
			}
			else
			{
				pt_prep_skipped++;
			}
			if (fused_dec_on)
			{
				if (rr_capable)
				{
					if (live_mode2 && !regir_on)
					{
						pt_prepare_specs(PT_K_WF_DI_FUSED_DECOUPLED, fused_dec_rr_noregir, 4);
						pt_prepare_specs_or(PT_K_WF_DI_FUSED_DECOUPLED, fused_dec_rr_noregir, 4, 0x80u);
						pt_prep_skipped += 4;
					}
					else
					{
						pt_prepare_specs(PT_K_WF_DI_FUSED_DECOUPLED, fused_dec_rr, 8);
						if (live_mode2)
							pt_prepare_specs_or(PT_K_WF_DI_FUSED_DECOUPLED, fused_dec_rr, 8, 0x80u);
					}
				}
				else if (fused_resolve_on)
				{
					const uint32_t *specs8 = inline_di_vis_on ? fused_dec_base_inline : fused_dec_base_fused;
					const uint32_t *specs4 = inline_di_vis_on ? fused_dec_base_inline_noregir :
						fused_dec_base_fused_noregir;

					if (live_mode2 && !regir_on)
					{
						pt_prepare_specs(PT_K_WF_DI_FUSED_DECOUPLED, specs4, 4);
						pt_prepare_specs_or(PT_K_WF_DI_FUSED_DECOUPLED, specs4, 4, 0x80u);
						pt_prep_skipped += 4;
					}
					else
					{
						pt_prepare_specs(PT_K_WF_DI_FUSED_DECOUPLED, specs8, 8);
						if (live_mode2)
							pt_prepare_specs_or(PT_K_WF_DI_FUSED_DECOUPLED, specs8, 8, 0x80u);
					}
				}
				else
					pt_prepare_specs(PT_K_WF_DI_FUSED_DECOUPLED, fused_dec_base, 16);
			}
			else
			{
				pt_prep_skipped += rr_capable ? 8 : (fused_resolve_on ? 8 : 16);
			}
			if (!live_mode2 || (!inline_di_vis_on && !ser_di_unified_on))
			{
				pt_prepare_specs(PT_K_WF_DI_VIS,
					fused_resolve_on ? di_vis_fused_specs : di_vis_split_specs, 4);
				pt_prep_skipped += 4;
			}
			else
				pt_prep_skipped += 8;
			/* World-space lamp grid is only dispatched when HALO_PT_LAMP_BVH=0 (fallback);
			 * skip eager startup compile when Lamp BVH is enabled (default ON). */
			if (!lamp_bvh_on)
				pt_prepare_one(PT_K_LAMP_GRID);
			else
				pt_prep_skipped++;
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
				else
				{
					pt_prep_skipped += 2;
				}
				xgpu_vulkan_capabilities(&caps);
				pt_prepare_one(caps.ray_tracing_position_fetch ? PT_K_WF_TRACE_POSFETCH : PT_K_WF_TRACE);
				pt_prep_skipped++; /* alternate trace/posfetch */
				pt_prepare_all_specs(PT_K_WF_SHADE_BSP);
				pt_prepare_all_specs(PT_K_WF_SHADE_MODEL);
			}
			else
			{
				pt_prep_skipped += 11; /* sort x2 + trace + shade_bsp x4 + shade_model x4 */
			}
			if (!fused_resolve_on)
			{
				pt_prepare_one(PT_K_WF_COMBINE);
				if (restir_active)
					pt_prepare_one(PT_K_WF_REUSE);
				else
					pt_prep_skipped++;
			}
			else
			{
				pt_prep_skipped += 2; /* combine + reuse */
				if (!restir_active)
				{
					uint32_t crr_base = (rr_checker_on ? 1u : 0u) | (ser_inline_on ? 8u : 0u);

					pt_prepare_one(PT_K_WF_COMPOSE_RR);
					/* Prewarm specialized lt2_pt_wf_compose_rr.comp@<hex> variants (volume_sun,
					 * volume_grid, decal_light, GUIDE_PREV, DIRECT_SER) so entering an indoor
					 * corridor (@4e -> @4c) never stalls in libnvidia-gpucomp.so. */
					pt_prepare_specs_or(PT_K_WF_COMPOSE_RR, crr_dyn, 8, crr_base | 0x40u);
					pt_prepare_specs_or(PT_K_WF_COMPOSE_RR, crr_dyn, 8, crr_base);
					pt_prep_skipped += 4; /* resolve_rr + half_resolve + half_vis */
				}
				else if (rr_capable)
				{
					pt_prepare_specs(PT_K_WF_RESOLVE_RR, resolve_rr_specs, 2);
					pt_prep_skipped += 3; /* compose_rr + half_resolve + half_vis */
				}
				else
				{
					if (!live_mode2 || !scale_one)
						pt_prepare_spec(PT_K_WF_RESOLVE_RR, 0x0u);
					else
						pt_prep_skipped++;
					if (live_mode2 && scale_one)
					{
						pt_prepare_specs(PT_K_WF_HALF_RESOLVE, half_resolve_live, 4);
						pt_prepare_specs_or(PT_K_WF_HALF_RESOLVE, half_resolve_live, 4, 0x8u);
						pt_prep_skipped++;
					}
					else
					{
						pt_prepare_all_specs(PT_K_WF_HALF_RESOLVE);
					}
					pt_prepare_one(PT_K_WF_HALF_VIS);
					pt_prep_skipped++; /* compose_rr */
				}
			}
			if (ser_ready)
			{
				const char *gc_env = getenv("HALO_PT_SER_GLASS_CULL");

				if (gc_env && *gc_env && atoi(gc_env) != 0)
					pt_prepare_spec(PT_K_WF_COMPOSE_RR, 0x20u);
			}
			{
				int fi;
				char flare_key[48];

				for (fi = 0; fi < 8; fi++)
				{
					snprintf(flare_key, sizeof(flare_key), "lt2_pt_sun_flare.comp@%x", sun_flare_specs[fi]);
					xgpu_vulkan_lt2_kernel_prepare(flare_key);
				}
			}
			if (sharc)
				pt_prepare_one(PT_K_SHARC_RESOLVE);
			else
				pt_prep_skipped++;
			/* Local denoiser (ReBLUR) and fallback resolve are bypassed while DLSS-RR is active;
			 * under AMD/non-RR with ReBLUR active (default ON), legacy resolve_quad/resolve are
			 * bypassed and only active ReBLUR temporal/atrous specializations are needed. */
			if (!rr_capable)
			{
				if (!live_mode2 || !reblur_on)
				{
					pt_prepare_one(PT_K_RESOLVE_QUAD);
					pt_prepare_all_specs(PT_K_RESOLVE);
				}
				else
				{
					pt_prep_skipped += 5;
				}
				if (live_mode2 && reblur_on && fused_resolve_on && restir_active && checker_di_on && scale_one)
				{
					pt_prepare_specs(PT_K_REBLUR_TEMPORAL, reblur_temporal_half, 2);
					pt_prep_skipped += 2;
				}
				else
				{
					pt_prepare_all_specs(PT_K_REBLUR_TEMPORAL);
				}
				if (live_mode2 && reblur_on)
				{
					struct xgpu_vulkan_capabilities reblur_caps;
					int auto_3pass;

					xgpu_vulkan_capabilities(&reblur_caps);
					auto_3pass = (!reblur_caps.pt_recommended || xgpu_vulkan_prefer_wave32());
					if (reblur_passes == 2)
					{
						pt_prepare_specs(PT_K_REBLUR_ATROUS, reblur_atrous_2pass, 2);
						pt_prep_skipped += 4;
					}
					else if (reblur_passes == 3 || (reblur_passes == 0 && auto_3pass))
					{
						pt_prepare_specs(PT_K_REBLUR_ATROUS, reblur_atrous_3pass, 3);
						pt_prep_skipped += 3;
					}
					else
					{
						pt_prepare_specs(PT_K_REBLUR_ATROUS, reblur_atrous_4pass, 4);
						pt_prep_skipped += 2;
					}
				}
				else
				{
					pt_prepare_all_specs(PT_K_REBLUR_ATROUS);
				}
				pt_prep_skipped++; /* PT_K_GUIDES */
			}
			else
			{
				pt_prep_skipped += 15; /* resolve_quad + resolve x4 + reblur_temporal x4 + reblur_atrous x6 */
				/* In live Mode-2 PT at scale == 1 with fused resolve, RR guides are emitted
				 * directly inside DI (fuse_rr_guides); defer standalone lt2_pt_guides.comp. */
				if (!live_mode2 || !scale_one || !fused_resolve_on)
					pt_prepare_one(PT_K_GUIDES);
				else
					pt_prep_skipped++;
			}
			pt_prep_skipped++; /* PT_K_PT (photo/reference) */
		}
		else
		{
			pt_prepare_one(PT_K_PT);
			if (!rr_capable)
			{
				pt_prepare_one(PT_K_RESOLVE_QUAD);
				pt_prepare_all_specs(PT_K_RESOLVE);
				pt_prepare_all_specs(PT_K_REBLUR_TEMPORAL);
				pt_prepare_all_specs(PT_K_REBLUR_ATROUS);
			}
			else
			{
				pt_prepare_one(PT_K_GUIDES);
			}
		}
	}

	/* Air, scale, and glass/water reflections */
	if (!live_mode2)
		pt_prepare_one(PT_K_MEAN);
	else
		pt_prep_skipped++;
	pt_prepare_one(PT_K_LIGHTS_AIR_MARK);
	pt_prepare_all_specs(PT_K_LIGHTS_AIR_CARRY);
	pt_prepare_specs(PT_K_LIGHTS_AIR, air_pt_specs, 8);
	if (!sources_only)
		pt_prepare_specs(PT_K_LIGHTS_AIR, air_hybrid_specs, 8);
	else
		pt_prep_skipped += 8;
	/* Live wavefront PT at scale == 1 never dispatches scale_down / scale_snap;
	 * skip eager startup compile unless HALO_LT2_SCALE > 1 or non-PT/non-wavefront mode
	 * (lazy compilation still handles any runtime override). */
	if (!(live_mode2 && scale_one))
	{
		pt_prepare_one(PT_K_SCALE_DOWN);
		pt_prepare_one(PT_K_SCALE_SNAP);
	}
	else
	{
		pt_prep_skipped += 2;
	}
	pt_registry_prepare_glass_for(pt_on, wavefront, sources_only, ser_ready, 1);
}
