/*
PT_CONFIG.H

Unified declarative configuration table for Path Tracing and LT2 environment
overrides. Replaces ad-hoc getenv() calls duplicated across pt_registry.c,
xgpu_vulkan_lt2.c, xgpu_vulkan_lt2_wavefront.inc, and xgpu_vulkan_lt2_dlss_rr.inc.

Values are parsed once on first access and refreshed automatically whenever
xgpu_vulkan_lt_settings_generation() advances (e.g. replay rt_set or live
agent_link tuning), with zero per-frame getenv() calls on the hot render path.
*/

#ifndef PT_CONFIG_H
#define PT_CONFIG_H

#include <stdint.h>

enum pt_cfg_secondary_mode
{
	PT_CFG_SECONDARY_OFF = 0,
	PT_CFG_SECONDARY_GUIDED = 1,
	PT_CFG_SECONDARY_CONTROL = 2,
	PT_CFG_SECONDARY_BUDGET = 3
};

struct pt_config
{
	/* Core PT switches */
	int pt_enabled;                  /* HALO_PT (default 1; "0" disables) */
	int reference;                   /* HALO_PT_REFERENCE (default 0; "1" enables) */
	int rr;                          /* HALO_PT_RR (default 1; "0" disables) */
	int bounces;                     /* HALO_PT_BOUNCES (default 1, clamped 1..8) */
	int spp_auto;                    /* HALO_PT_SPP unset or "auto" (default 1) */
	int spp;                         /* HALO_PT_SPP fixed sample count (default 1, clamped 1..16) */

	/* Secondary emitter guiding */
	int secondary_mode;              /* HALO_PT_SECONDARY (enum pt_cfg_secondary_mode; default GUIDED) */
	int secondary_force;             /* HALO_PT_SECONDARY == "force" (default 0) */
	int secondary_candidates;        /* HALO_PT_SECONDARY_CANDIDATES (default 4, clamped 1..8) */

	/* Wavefront PT feature toggles */
	int sharc;                       /* HALO_PT_SHARC (default 1; "0" disables) */
	int restir_gi;                   /* HALO_PT_RESTIR_GI (-1 auto, 0 off, 1 on) */
	int restir_spec;                 /* HALO_PT_RESTIR_SPEC (-1 auto, 0 off, 1 on) */
	int restir_pt;                   /* HALO_PT_RESTIR_PT (-1 auto, 0 off, 1 on) */
	int secondary_regir;             /* HALO_PT_SECONDARY_REGIR (default 1; "0" disables) */
	int regir;                       /* HALO_PT_REGIR (default 1; atoi == 0 disables) */
	int lamp_bvh;                    /* HALO_PT_LAMP_BVH (default 1; "0" disables) */
	int light_cdf;                   /* HALO_LT2_LIGHT_CDF (default 1; "0" disables) */
	int ray_sort;                    /* HALO_PT_RAY_SORT (default 0; "1" enables) */
	int rough_spec_fold;             /* HALO_PT_ROUGH_SPEC_FOLD (default 1; "0" disables) */
	int fused_resolve;               /* HALO_PT_FUSED_RESOLVE (default 1; "0" disables) */
	int fused_compose;               /* HALO_PT_FUSED_COMPOSE (default 1; "0" disables) */
	int di_fused;                    /* HALO_PT_DI_FUSED / HALO_PT_FUSED_DECOUPLED (-1 auto, 0 off, 1 on) */
	int amd_inline_di_vis;           /* HALO_PT_AMD_INLINE_DI_VIS (-1 auto, 0 off, 1 on) */
	int checker_di;                  /* HALO_PT_CHECKER_DI (default 1; "0" disables) */
	int rr_checker_di;               /* HALO_PT_RR_CHECKER_DI (-1 auto, 0 off, 1 on) */
	int quad_di;                     /* HALO_PT_QUAD_DI (-1 auto, 0 off, 1 on) */
	int clean_guides;                /* HALO_PT_RR_CLEAN_GUIDES (default 1; "0" disables) */
	int spec_multibounce;            /* HALO_PT_SPEC_MULTIBOUNCE (default 1; "0" disables) */
	int ser_bounce2;                 /* HALO_PT_SER_BOUNCE2 (default 0; "1" enables) */
	int ser_di_unified;              /* HALO_PT_SER_DI_UNIFIED (default 0; "1" enables) */
	int ser_split_sbt;               /* HALO_PT_SER_SPLIT_SBT (default 1; "0" disables) */
	int ser_no_inline_mb;            /* HALO_PT_SER_NO_INLINE_MB (default 0; "1" enables) */
	int ser_water;                   /* HALO_PT_SER_WATER (default 1; atoi == 0 disables) */
	int ser_glass;                   /* HALO_PT_SER_GLASS (default 1; int) */
	int adaptive_rate;               /* HALO_PT_ADAPTIVE_RATE (-1 auto, 0 off, 1 0.5spp, 2 0.25/0.5spp) */
	int reblur;                      /* HALO_PT_REBLUR (default 1; "0" disables) */
	int reblur_passes;               /* HALO_REBLUR_PASSES / HALO_PT_REBLUR_PASSES (default 0) */
	int integrated_tier;             /* HALO_PT_INTEGRATED_TIER (-1 unset/auto, 0 off, 1 on) */
	int stats;                       /* HALO_PT_STATS (default 0; "1" enables) */
	int material_mode;               /* HALO_PT_MATERIAL_MODE (default 0, clamped 0..2) */
	uint32_t spec_max_m;             /* HALO_PT_SPEC_MAX_M (default 12, clamped 1..30) */
	int wf_stripe_explicit;          /* HALO_PT_WAVEFRONT_STRIPE non-empty (default 0) */
	uint32_t wf_stripe_rows;         /* HALO_PT_WAVEFRONT_STRIPE aligned to 8 (default 360, 64..2160) */
	uint32_t probe_xy;               /* HALO_PT_PROBE "x,y" -> 0x80000000|(y<<16)|x (default 0) */

	/* Shared LT2 / Vulkan host overrides */
	int lt2_scale;                   /* HALO_LT2_SCALE (default 0 = auto, clamped 0..4) */
	int lt2_view;                    /* HALO_LT2_VIEW (LT2_VIEW_*, default 0) */
	unsigned lt2_cycle_hold;         /* HALO_LT2_VIEW=cycle[:N] (default 0) */
	int replay_views;                /* HALO_LT2_VIEWS (default 0, clamped 0..1) */
	int wf_reflect;                  /* HALO_LT2_WF_REFLECT (default 1; atoi == 0 disables) */
	int glass_block;                 /* HALO_LT2_GLASS_BLOCK (default 0; int) */
	int persistent_desc;             /* HALO_LT2_PERSISTENT_DESC (default 1; "0" disables) */
	int compile_threads;             /* HALO_VULKAN_COMPILE_THREADS (default 0 = auto) */
	int highlight_view;              /* HALO_LT2_HIGHLIGHT_VIEW (default 0; atoi) */
	int visor_drops;                 /* HALO_RT_VISOR_DROPS (default 1; leading '0' disables) */
	float reflect_preview;           /* HALO_LT2_REFLECT_PREVIEW (default 1.0f; > 0) */
	float still_shine;               /* HALO_LT2_STILL_SHINE ("white"->1.0f, "all"->2.0f, else 0.0f) */
	int reference_flashlight_bounce; /* HALO_LT2_REFERENCE_FLASHLIGHT_BOUNCE (default 0; "1" enables) */
	int lt2_reference_bounces;       /* HALO_LT2_REFERENCE (default 0; atoi) */
	double frame_seconds;            /* HALO_LT2_FRAME_SECONDS (default 0.0; > 0) */
};

/* Lazily parse (or refresh on settings generation) and return the active PT config. */
const struct pt_config *pt_config_get(void);

/* Ensure PT config is initialized and log any active non-default overrides once. */
void pt_config_init(void);

/* Log active non-default environment overrides once at startup. */
void pt_config_log_once(void);

#endif /* PT_CONFIG_H */
